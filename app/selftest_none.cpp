#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QImage>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "app/card_strip.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/render_thread.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// One full render the GPU thread read back: its kind and a hash of its floats (not the 400 MB).
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;   // FNV-1a over the floats' bytes
    size_t pixels = 0;
};

Full summarise(JobKind kind, std::span<const float> px) {
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    return {kind, h, px.size() / 3};
}

// The version 5 record a plan 13 app wrote for Portra 400 and one exposure step (film None is format 6: "film": "" is refused in 1..5)
std::string v5_text(const PhotoRef& p) {
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 5});
    j["version"] = 5;
    j["start"] = render_settings_json(RenderSettings{});
    j["start"].erase("paper_grade");   // plan 13b: a key of format 7, refused in 1..6
    j["start"].erase("marks");         // plan 15: a key of format 10, refused in 1..9
    j["start"].erase("geometry");      // plan 15c: a key of format 11, refused in 1..10
    j["start"].erase("scene");         // plan 18: a key of format 13, refused in 1..12
    j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    j["start"].erase("invert");      // plan 29: a key of format 22, refused in 1..21
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

// --selftest-none <a> <b> --data-dir <d> (film-none plan task 5: P-N1, P-N3, P-N5, P-N7, P-N8, Review Focus 1, 2, 4, 5; the owner's "undo is the
// most important feature"), a and b CC0 photos (read-only), <d> a test catalog (run_selftest cleans it, start and end). The window is
// MainWindow(false) over a fresh catalog with NO start_on_film: the photo opens as the app opens it. S[k] is the window's settings after step k.
// - open: a opens on film None (settings == app_default_settings() with a's grain seed, its Load frame's too); the info line "No Film" and
//   no paper, the film box on None, the paper card row hidden, every film-only row disabled and the Scene Curve body disabled and painted
//   dimmed, the always-on rows enabled, `\` off;
// - edit: exposure_ev and Contrast dragged: two steps, the Release frames differ from the open's;
// - portra: the Portra 400 card: one step "film", its Endura paper, the info line the names, the paper cards shown, the film rows
//   enabled, the Scene Curve painted undimmed, a picture other than the film-less one, `\` on the toolbar enabled;
// - bypass: `\` pressed: the full render is the film-less picture of the step before (hash equal to the Contrast step's), no step made;
//   pressed again: the Portra picture back (hash equal); press_ms and letgo_ms: the View frames' job taken -> presented;
// - none: the None card: one step, the film-less picture (hash equal to the Contrast step's), `\` off again;
// - reset: the right card's Reset: one step "reset", app_default_settings() with the photo's grain seed and auto exposure, the open's
//   picture (hash equal to the Load frame's);
// - undo_redo: Ctrl+Z to the start and Ctrl+Y to the end: each position's settings are the window's, the panel's and the Release frame's,
//   and its picture the same bytes the way down and the way up (and the forward ones);
// - restart: b's version 5 record (Portra 400, one step) written before b is opened: b opens on Portra with that step, its file the same
//   bytes after the open and after the close; the window closed and a new one on the same catalog: a's History and canvas hash the same,
//   Ctrl+Z still works;
// - peek_undo (final review I1): in the new window, a back to its Portra step (the Navigator picture and scope counts of that
//   plain Release kept); b: the readers of a plain Ctrl+Z to its start; then `\` held, Ctrl+Z, let go: the readers while held and
//   after the let-go are those (the scopes and the Navigator show the film render, never the `\` picture);
// - peek_button: the top bar's `\` on at b, a opened (Left) with it on, then off: a's readers at its Load and after the off are its
//   plain Release's;
// - peek_drag (I2, M4): `\` on, the exposure slider held at 0.35: the canvas is the film-less preview; `\` off mid-drag gives the
//   film preview, on again the same film-less one; let go; None picked from the film box with `\` on (one step, `\` off); the
//   slider held at the same value: the canvas is the `\` drag canvas;
// - config: the user's app.json, edits\, thumbs, catalogs and the photos' folder untouched.
// Exit 0 when every check passes, else 1. The line names a failed part.
int selftest_none(const Options& o) {
    if (o.data_dir.empty() || o.photos.size() != 2) {
        print_line("selftest-none: usage error: --selftest-none <a> <b> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path d = normal_path(o.data_dir);
    const fs::path photo_dir = normal_path(o.photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(240);
    std::string line = "selftest-none:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << " [progress]\n";
    };

    std::mutex mu;                 // guards fulls (the GPU thread writes it)
    std::deque<Full> fulls;        // every full render read back, in order
    std::vector<FrameTimes> seen;  // declared before the windows: their hooks write it
    std::optional<NavImage> nav;   // the Navigator's latest picture, and how many came
    size_t navs = 0;
    std::optional<ScopeData> scope;   // the scopes' latest counts, and how many came
    size_t scopes = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);   // no start_on_film: the app as it opens
        if (!n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->on_navigator = [&](const NavImage& v) {
            nav = v;
            ++navs;
        };
        n->on_scope = [&](const ScopeData& v) {
            scope = v;
            ++scopes;
        };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px);
            std::lock_guard lk(mu);
            fulls.push_back(f);
        };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto nfull = [&] {
        std::lock_guard lk(mu);
        return fulls.size();
    };
    // The first full render of kind k at index >= from, waited for
    const auto next_full = [&](size_t from, JobKind k) -> std::optional<Full> {
        const auto find = [&]() -> std::optional<Full> {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].kind == k) return fulls[i];
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(20));
        return find();
    };
    const auto first_frame = [&](uint64_t g, JobKind k) -> std::optional<FrameTimes> {
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == k) return f;
        return std::nullopt;
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load).has_value() && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(30));
    };
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(10));
        settle(120);
        return find();
    };
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QWidget* f = w->focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(w.get());
        QKeyEvent over(QEvent::ShortcutOverride, k, m);
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) {
            QKeyEvent down(QEvent::KeyPress, k, m), up(QEvent::KeyRelease, k, m);
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
            return;
        }
        const QKeySequence seq(QKeyCombination(m, Qt::Key(k)));
        for (QAction* a : w->findChildren<QAction*>())
            if (a->isEnabled() && a->shortcuts().contains(seq)) return a->trigger();
    };
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };
    const auto reset_button = [&]() -> WideButton* {
        WideButton* found = nullptr;
        for (QToolButton* b : w->findChildren<QToolButton*>())
            if (auto* wb = dynamic_cast<WideButton*>(b)) found = wb;
        return found;
    };

    if (const std::string up = start(/*first=*/true); !up.empty()) {
        print_line("selftest-none: " + up, o.report);
        w.reset();
        return 1;
    }
    w->open_files(o.photos);
    if (w->source().photos.size() != 2 || !loaded()) {
        print_line("selftest-none: the photos did not open", o.report);
        w->close();
        return 2;
    }
    const PhotoRef A = w->source().photos[0], B = w->source().photos[1];
    const fs::path b_file = w->edits()->dir() / (photo_key(B) + ".json");
    const std::string b_text = v5_text(B);   // the old record, written before b is ever opened
    {
        std::error_code ec;
        fs::create_directories(w->edits()->dir(), ec);
        std::ofstream(b_file, std::ios::binary) << b_text;
    }
    const std::optional<Full> load0 = next_full(0, JobKind::Load);
    settle(300);

    Panel& panel = w->adjustments();
    const History& hist = w->history();
    std::vector<RenderSettings> S{w->settings()};
    std::vector<std::string> ids;
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    // After a gesture: one step more with this id, S and ids follow, the window's settings are the newest S, the panel shows them
    const auto stepped = [&](const char* part, const std::string& id) {
        bool ok = hist.steps() == S.size() && hist.position() == hist.steps() && hist.step(S.size() - 1).control == id;
        if (hist.steps() >= S.size()) {
            RenderSettings e = hist.step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(id);
        }
        ok = ok && w->settings() == S.back() && panel.shows(S.back());
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} id={}]", part, hist.steps(), hist.position(), S.size(),
                               hist.steps() ? hist.step(hist.steps() - 1).control : "-");
        return note(part, ok);
    };
    const auto drag_row = [&](SliderRow* r, double to_t, int n = 8) {
        const double t0 = slider_t(r->control(), r->value());
        const auto t = Clock::now();
        send(r, mouse(r, QEvent::MouseButtonPress, r->point_at(t0)));
        for (int i = 1; i <= n; ++i) {
            send(r, mouse(r, QEvent::MouseMove, r->point_at(t0 + (to_t - t0) * i / n)));
            settle(10);
        }
        send(r, mouse(r, QEvent::MouseButtonRelease, r->point_at(to_t)));
        release_after(t);
    };
    const auto click_at = [&](QWidget* to, QPointF p) {
        send(to, mouse(to, QEvent::MouseButtonPress, p));
        send(to, mouse(to, QEvent::MouseButtonRelease, p));
    };
    const auto click_card = [&](CardStrip* row, const std::string& stock) {   // scrolled to first, as a person would
        const std::optional<size_t> i = row->index_of(stock);
        if (!i) return false;
        row->set_scroll(std::max(0, int(row->card_rect(*i).left() + row->scroll() - theme::kPanelPad)));
        click_at(row, row->card_rect(*i).center());
        return true;
    };
    // A gesture, then the full render it made (the Release), waited for
    const auto gesture = [&](const auto& fn) -> std::optional<Full> {
        const size_t f0 = nfull();
        const auto t = Clock::now();
        fn();
        release_after(t);
        return next_full(f0, JobKind::Release);
    };
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    // The canvas as shown (fit view, through the monitor LUT), as a hash; waits (up to `wait_s`) until it is `want` when given:
    // `\` at rest is a View job whose full render the canvas shows, with no on_full_pixels of its own
    const auto canvas_hash = [&](std::optional<uint64_t> want = std::nullopt, int wait_s = 12) -> uint64_t {
        wait_zoom_text_gone(*w);
        uint64_t last = 0;
        const auto stop = Clock::now() + std::chrono::seconds(wait_s);
        do {
            std::optional<NavImage> pic;
            w->capture_canvas([&](const NavImage& v) { pic = v; });
            pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
            last = 1469598103934665603ull;
            if (pic)
                for (const uint32_t px : pic->bgra)
                    for (int k = 0; k < 4; ++k) last = (last ^ ((px >> (8 * k)) & 0xff)) * 1099511628211ull;
            if (!want || last == *want) break;
            settle(250);
        } while (Clock::now() < stop);
        return last;
    };
    std::string pos_why;
    const auto at_position = [&](size_t k, const std::optional<FrameTimes>& f) {
        const bool pos = hist.position() == k, win = k < S.size() && w->settings() == S[k],
                   pan = k < S.size() && panel.settings() == S[k], shown = k < S.size() && panel.shows(S[k]),
                   frame = f && k < S.size() && f->settings == S[k];
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why += std::format("[at{}:pos={}/{} win={} panel={} shown={} frame={}]", k, hist.position(), pos, win, pan, shown, frame);
        return ok;
    };
    // Ctrl+Z / Ctrl+Y to position k; the Release's hash in `bytes`
    const auto move = [&](Qt::Key key, size_t to, std::optional<Full>& bytes) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(key, Qt::ControlModifier);
        const bool ok = at_position(to, release_after(t));
        bytes = next_full(f0, JobKind::Release);
        return ok;
    };

    const std::string portra = "kodak_portra_400";
    CardStrip* const film_row = panel.film_cards();
    CardStrip* const paper_row = panel.paper_cards();
    auto* film_box = qobject_cast<QComboBox*>(panel.control_widget("film"));
    CurveEditor* const scene_curve = panel.curve_editor("scene_curve");
    SliderRow* const exposure = panel.slider("exposure_ev");
    SliderRow* const contrast = panel.slider("edit_contrast");
    if (!film_row || !paper_row || !film_box || !scene_curve || !exposure || !contrast || !reset_button()) {
        print_line("selftest-none: the controls are not on the panel", o.report);
        w->close();
        return 1;
    }
    const auto film_index = [&](const std::string& stock) {
        const std::vector<ProfileChoice>& films = panel.profiles().films;
        for (size_t i = 0; i < films.size(); ++i)
            if (films[i].stock == stock) return int(i) + 1;
        return -1;
    };
    const char* const film_only[] = {"film_exposure_ev", "camera_filter", "scene_curve", "film_development_time", "print",
                                     "print_development_time", "scan_film", "dir_couplers_active", "dir_couplers_amount",
                                     "dir_gamma_r_to_g", "dir_diffusion_size_um", "print_exposure", "y_filter_shift",
                                     "grain_active", "grain_rms_scale", "mist_active", "mist_strength", "halation_active",
                                     "halation_amount", "film_format_mm"};
    const char* const always[] = {"film", "exposure_ev", "edit_brightness", "edit_contrast", "tone_curve", "edit_hsl_red_hue",
                                  "edit_grade_shadows", "wb_temperature_k"};
    const auto rows_state = [&](bool film) {   // the film-only rows follow the film, the others are always on
        std::string bad;
        for (const char* id : film_only) {
            QWidget* r = panel.control_widget(id);
            if (!r || r->isEnabled() != film) bad += std::string(id) + " ";
        }
        for (const char* id : always) {
            QWidget* r = panel.control_widget(id);
            if (!r || !r->isEnabled()) bad += std::string(id) + "(off) ";
        }
        if (paper_row->isHidden() == film) bad += "paper_cards ";
        return bad;
    };
    const auto scene_image = [&] {
        panel.ensureWidgetVisible(scene_curve);
        settle(100);
        return scene_curve->grab().toImage();
    };

    // ---- open: the app's first picture, no film
    {
        why.clear();
        const std::optional<FrameTimes> load = first_frame(w->generation(), JobKind::Load);
        RenderSettings want = app_default_settings();
        want.grain_seed = grain_seed_of(A);
        want.marks.leak.seed = leak_seed_of(A);
        note("settings", S[0] == want && !S[0].has_film() && load && load->settings == want && hist.steps() == 0);
        const InfoSentence sent = w->info_line()->sentence();
        note("info", sent.film == std::wstring(tr(Str::InfoNoFilm)) && sent.paper.empty() && tr(Str::InfoNoFilm, Lang::En) == L"No Film");
        note("film_box", film_box->currentIndex() == 0 && film_box->itemText(0) == qs(tr(Str::FilmNone)) && panel.shows(S[0]));
        note("film_card", film_row->current().empty() && film_row->index_of("") && *film_row->index_of("") == 0);
        const std::string rows = rows_state(false);
        note("rows", rows.empty());
        if (!rows.empty()) why += "[" + rows + "]";
        note("scene_curve_off", !scene_curve->isEnabled());   // its body (the section's film_bodies_ entry) is disabled with film None
        note("tone_curve_on", panel.curve_editor("tone_curve") && panel.curve_editor("tone_curve")->isEnabled());
        note("bypass_off", !w->action(Act::WithoutFilm)->isEnabled() && !w->action(Act::WithoutFilm)->isChecked());
        note("reset_on", reset_button()->isEnabled());
        check("open", why.empty(), why);
    }
    const QImage scene_none = scene_image();
    const uint64_t c0 = canvas_hash();   // the open's canvas

    // ---- edit: exposure and Contrast, a step each
    why.clear();
    std::optional<Full> h1, h2;
    uint64_t c2 = 0;
    {
        h1 = gesture([&] { drag_row(exposure, 0.7); });
        stepped("exposure", "exposure_ev");
        h2 = gesture([&] { drag_row(contrast, 0.7); });
        stepped("contrast", "edit_contrast");
        c2 = canvas_hash();
        note("pictures", load0 && h1 && h2 && h1->hash != load0->hash && h2->hash != h1->hash && h2->pixels == load0->pixels);
        note("still_none", !w->settings().has_film() && !w->action(Act::WithoutFilm)->isEnabled());
        check("edit", why.empty(), why);
    }

    // ---- portra: the Portra 400 card, one step
    why.clear();
    std::optional<Full> h3;
    uint64_t c3 = 0;
    {
        panel.ensureWidgetVisible(film_row);   // scrolled into view as a person would
        settle(100);
        h3 = gesture([&] { click_card(film_row, portra); });
        stepped("portra", "film");
        c3 = canvas_hash();
        const RenderSettings& s = S.back();
        const std::vector<ProfileChoice>& films = panel.profiles().films;
        std::string paper_stock;
        for (const ProfileChoice& f : films)
            if (f.stock == portra) paper_stock = f.target_print;
        note("film", s.film == portra && !paper_stock.empty() && s.print == paper_stock);
        const InfoSentence sent = w->info_line()->sentence();
        note("info", sent.film == stock_name(films, portra) && sent.paper == stock_name(panel.profiles().prints, s.print));
        note("box", film_box->currentIndex() == film_index(portra) && film_row->current() == portra);
        const std::string rows = rows_state(true);
        note("rows", rows.empty());
        if (!rows.empty()) why += "[" + rows + "]";
        note("scene_curve_on", scene_curve->isEnabled());
        note("bypass_on", w->action(Act::WithoutFilm)->isEnabled() && !w->action(Act::WithoutFilm)->isChecked());
        note("picture", h3 && h2 && h3->hash != h2->hash && h3->pixels == h2->pixels);
        check("portra", why.empty(), why);
    }
    {
        // the Scene Curve is painted dimmed with no film (the same widget, the same curve): its picture differs from the enabled one
        const QImage scene_film = scene_image();
        check("scene_curve_dim", scene_none.size() == scene_film.size() && !scene_none.isNull() && scene_none != scene_film);
    }

    // The first View frame started at or after t: its job taken -> presented (`\` pressed or let go: the full render it makes)
    const auto view_ms = [&](Clock::time_point t) {
        for (const FrameTimes& f : seen)
            if (f.kind == JobKind::View && f.start >= t) return ms_of(f.presented - f.start);
        return -1.0;
    };

    // ---- bypass: `\` on the Portra step is the film-less picture of the Contrast step
    why.clear();
    {
        QAction* wf = w->action(Act::WithoutFilm);
        const size_t steps_before = hist.steps();
        const auto t_on = Clock::now();
        wf->trigger();
        const uint64_t on = canvas_hash(c2);
        note("on", wf->isChecked() && on == c2 && c2 != c3);
        note("no_step", hist.steps() == steps_before && hist.position() == steps_before && w->settings() == S.back());
        const auto t_off = Clock::now();
        wf->trigger();
        const uint64_t off = canvas_hash(c3);
        note("off", !wf->isChecked() && off == c3);
        line += std::format(" press_ms={:.1f} letgo_ms={:.1f}", view_ms(t_on), view_ms(t_off));
        note("no_step_off", hist.steps() == steps_before && w->settings() == S.back());
        check("bypass", why.empty(), why);
    }

    // ---- none: the None card, one step, the film-less picture of the Contrast step
    why.clear();
    std::optional<Full> h4;
    {
        h4 = gesture([&] { click_card(film_row, ""); });
        stepped("none", "film");
        note("settings", !S.back().has_film() && !S.back().scan_film && S.back().exposure_ev == S[2].exposure_ev);
        note("picture", h4 && h2 && h4->hash == h2->hash && h4->pixels == h2->pixels);
        note("canvas", canvas_hash(c2) == c2);
        const std::string rows = rows_state(false);
        note("rows", rows.empty());
        note("bypass_off", !w->action(Act::WithoutFilm)->isEnabled());
        const InfoSentence sent = w->info_line()->sentence();
        note("info", sent.film == std::wstring(tr(Str::InfoNoFilm)) && sent.paper.empty());
        check("none", why.empty(), why);
    }

    // ---- reset: one step, the app's first values, the open's picture
    why.clear();
    std::optional<Full> h5;
    {
        h5 = gesture([&] { click_at(reset_button(), QPointF(reset_button()->width() / 2.0, reset_button()->height() / 2.0)); });
        stepped("reset", "reset");
        RenderSettings want = app_default_settings();
        want.grain_seed = S[0].grain_seed;
        want.marks.leak.seed = S[0].marks.leak.seed;
        want.auto_exposure = S[0].auto_exposure;
        note("values", S.back() == want && step_label("reset", S.back(), Vec2{}, panel.profiles()) == std::wstring(tr(Str::ResetPhoto)));
        note("picture", h5 && load0 && h5->hash == load0->hash && h5->pixels == load0->pixels);
        note("canvas", canvas_hash(c0) == c0);
        check("reset", why.empty(), why);
    }

    // ---- undo_redo: to the start and back, each position's settings and Release picture
    why.clear();
    {
        const size_t n = hist.steps();
        std::map<size_t, uint64_t> down, up;
        down[n] = h5 ? h5->hash : 0;
        for (size_t k = n; k-- > 0;) {
            std::optional<Full> f;
            note("undo", move(Qt::Key_Z, k, f));
            down[k] = f ? f->hash : 0;
            if (!why.empty()) break;
        }
        for (size_t k = 1; k <= n && why.empty(); ++k) {
            std::optional<Full> f;
            note("redo", move(Qt::Key_Y, k, f));
            up[k] = f ? f->hash : 0;
        }
        bool same = n == 5 && why.empty();
        for (size_t k = 1; same && k <= n; ++k) same = down[k] != 0 && down[k] == up[k];
        note("bytes_same", same);
        note("anchors", load0 && h1 && h2 && h3 && h4 && h5 && down[0] == load0->hash && down[1] == h1->hash && down[2] == h2->hash &&
                            down[3] == h3->hash && down[4] == h4->hash && down[5] == h5->hash);
        if (!pos_why.empty()) why += pos_why;
        check("undo_redo", why.empty(), why);
    }

    // ---- restart: b's format 5 record, then a closed and opened again
    why.clear();
    {
        press(Qt::Key_Right);
        note("b_opened", at(1) && loaded());
        settle(300);
        const RenderSettings& sb = w->settings();
        note("b_portra", sb.film == RenderSettings{}.film && sb.has_film() && hist.steps() == 1 && hist.position() == 1 &&
                             hist.step(0).control == "exposure_ev" && sb.exposure_ev == 0.3 && panel.shows(sb));
        note("b_rows", rows_state(true).empty() && w->action(Act::WithoutFilm)->isEnabled());
        w->edits()->flush();
        settle(300);
        note("b_unchanged_open", file_bytes(b_file) == b_text);
        press(Qt::Key_Left);
        note("a_back", at(0) && loaded());
        settle(300);
    }
    const RenderSettings final_settings = w->settings();
    const size_t final_pos = hist.position();
    std::vector<RenderSettings> final_steps;
    std::vector<std::string> final_controls;
    for (size_t k = 0; k < hist.steps(); ++k) {
        final_steps.push_back(hist.step(k).settings);
        final_controls.push_back(hist.step(k).control);
    }
    const std::optional<Full> before_close = [&]() -> std::optional<Full> {   // a's Load, restored by Left, the last one
        std::lock_guard lk(mu);
        for (size_t i = fulls.size(); i-- > 0;)
            if (fulls[i].kind == JobKind::Load) return fulls[i];
        return std::nullopt;
    }();
    note("a_kept", final_pos == 5 && final_settings == S[5] && final_steps.size() == 5);
    w->on_frame = {};
    w->close();
    note("closed", w->closed() && !w->catalog());
    note("b_unchanged_close", file_bytes(b_file) == b_text);
    const size_t fulls_at_close = nfull();
    const std::string again = start(/*first=*/false);
    note("start", again.empty());
    if (again.empty()) {
        w->open_files(o.photos);
        note("opened", at(0) && loaded());
        const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load);
        const History& h2n = w->history();
        bool same = h2n.steps() == final_steps.size() && h2n.position() == final_pos;
        for (size_t k = 0; same && k < final_steps.size(); ++k)
            same = h2n.step(k).settings == final_steps[k] && h2n.step(k).control == final_controls[k];
        note("history", same);
        note("settings", w->settings() == final_settings && w->adjustments().shows(final_settings) && !w->settings().has_film());
        note("canvas", before_close && after_open && before_close->hash == after_open->hash && before_close->pixels == after_open->pixels);
        settle(300);
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        RenderSettings back = final_steps[final_pos - 2];
        back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
        note("undo_after", w->history().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
    }
    check("restart", why.empty(), why);

    // ---- final review I1, I2, M4 (the second window; a at its None step 4, b at its Portra step 1). The scopes and the
    // Navigator show the film render, never the `\` picture, and after `\` is let go they are the plain render's again.
    using Readers = std::pair<NavImage, ScopeData>;
    // The Navigator picture and the scope counts that came after (navs0, scopes0), both waited for
    const auto readers_after = [&](size_t navs0, size_t scopes0) -> std::optional<Readers> {
        pump_until([&] { return navs > navs0 && scopes > scopes0; }, Clock::now() + std::chrono::seconds(20));
        settle(300);
        if (navs <= navs0 || scopes <= scopes0 || !nav || !scope) return std::nullopt;
        return Readers{*nav, *scope};
    };
    const auto same_readers = [](const std::optional<Readers>& a, const std::optional<Readers>& b) {
        return a && b && a->first.width > 0 && a->first.width == b->first.width && a->first.height == b->first.height &&
               a->first.bgra == b->first.bgra && !a->second.counts.empty() && a->second.pass == b->second.pass &&
               a->second.sw == b->second.sw && a->second.sh == b->second.sh && a->second.counts == b->second.counts;
    };
    // Ctrl+Z / Ctrl+Y (as `move` without its position checks): the readers that came with the Release
    const auto step_key = [&](Qt::Key key) {
        unfocus();
        const size_t n0 = navs, s0 = scopes;
        const auto t = Clock::now();
        press(key, Qt::ControlModifier);
        release_after(t);
        return readers_after(n0, s0);
    };
    const auto backslash = [&](QEvent::Type type) {
        QKeyEvent k(type, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
        QCoreApplication::sendEvent(w.get(), &k);
    };
    std::optional<Readers> r_a;   // a's Portra step (3), a plain Release
    why.clear();
    if (again.empty()) {
        // `\` held, Ctrl+Z (a Release while held), let go: then the readers are those of the plain Release of that step
        r_a = step_key(Qt::Key_Z);
        note("a_portra", w->history().position() == 3 && w->settings() == S[3] && r_a.has_value());
        press(Qt::Key_Right);
        note("b_opened", at(1) && loaded());
        settle(300);
        const std::optional<Readers> r0 = step_key(Qt::Key_Z);   // b's start (Portra), plain
        note("b_start", w->history().position() == 0 && w->settings().has_film() && r0.has_value());
        step_key(Qt::Key_Y);
        backslash(QEvent::KeyPress);
        settle(300);
        const bool held = w->view().bypass;
        const std::optional<Readers> r_held = step_key(Qt::Key_Z);
        const size_t n0 = navs, s0 = scopes;
        backslash(QEvent::KeyRelease);
        const std::optional<Readers> r_let_go = readers_after(n0, s0);
        note("held", held && w->history().position() == 0);
        note("held_film", same_readers(r_held, r0));   // while held, the film render's (spec 9장)
        note("let_go", !w->view().bypass && same_readers(r_let_go, r0));
    }
    check("peek_undo", why.empty(), why);

    why.clear();
    if (again.empty()) {
        // the top bar's `\` on at b, a opened with it on, then off: a's readers are its plain Release's
        QAction* wf = w->action(Act::WithoutFilm);
        wf->trigger();
        settle(300);
        size_t n0 = navs;
        press(Qt::Key_Left);
        note("a_opened", at(0) && loaded());   // the Load's readers come before its frame (counted before the `\` picture)
        settle(500);
        const std::optional<Readers> r_load = navs > n0 && nav && scope ? std::optional<Readers>(Readers{*nav, *scope}) : std::nullopt;
        note("still_on", wf->isChecked() && w->view().bypass && w->settings() == S[3]);
        note("load_film", same_readers(r_load, r_a));
        n0 = navs;
        const size_t s0 = scopes;
        wf->trigger();
        note("off", !wf->isChecked() && same_readers(readers_after(n0, s0), r_a));
    }
    check("peek_button", why.empty(), why);

    why.clear();
    if (again.empty()) {
        // a drag with `\` on shows the film-less preview: the same canvas as the drag of the same value with film None
        Panel& p2 = w->adjustments();
        SliderRow* const ex = p2.slider("exposure_ev");
        auto* box = qobject_cast<QComboBox*>(p2.control_widget("film"));
        QAction* wf = w->action(Act::WithoutFilm);
        // pressed on the dot, moved through `path` (t of the bar), held
        const auto hold = [&](const std::vector<double>& path) {
            double from = slider_t(ex->control(), ex->value());
            send(ex, mouse(ex, QEvent::MouseButtonPress, ex->point_at(from)));
            for (const double t : path) {
                for (int i = 1; i <= 6; ++i) {
                    send(ex, mouse(ex, QEvent::MouseMove, ex->point_at(from + (t - from) * i / 6)));
                    settle(10);
                }
                from = t;
            }
            settle(300);
        };
        const auto let_go = [&](double t) {
            const auto at_t = Clock::now();
            send(ex, mouse(ex, QEvent::MouseButtonRelease, ex->point_at(t)));
            release_after(at_t);
        };
        const double t1 = 0.35;
        uint64_t x = 0, z = 0, x2 = 0, y = 0;
        double ev_x = 0, ev_y = 1;
        if (ex && box && w->settings().has_film()) {
            wf->trigger();
            settle(300);
            hold({t1});
            ev_x = w->settings().exposure_ev;
            x = canvas_hash();   // `\` on: the drag's preview
            wf->trigger();       // off mid-drag: the film preview
            z = canvas_hash();
            wf->trigger();       // on again
            x2 = canvas_hash();
            note("drag_on", wf->isChecked() && w->view().bypass);
            let_go(t1);
            // None picked while `\` is on (M4: its View after the settings' jobs): `\` off, one step
            const size_t steps0 = w->history().steps();
            const auto t = Clock::now();
            box->setCurrentIndex(0);
            box->activated(0);
            release_after(t);
            settle(300);
            note("none", !w->settings().has_film() && !wf->isChecked() && !wf->isEnabled() && w->history().steps() == steps0 + 1);
            hold({t1 + 0.05, t1});   // the same value, film None
            ev_y = w->settings().exposure_ev;
            y = canvas_hash();
            let_go(t1);
        } else {
            note("controls", false);
        }
        note("same_value", ev_x == ev_y);
        note("drag_is_none", x != 0 && x == y);
        note("film_differs", z != 0 && z != x);
        note("on_again", x2 == x);
        line += std::format(" drag_peek={:016x}", x);
    }
    check("peek_drag", why.empty(), why);

    why.clear();
    note("close", [&] {
        w->on_frame = {};
        w->close();
        return w->closed();
    }());
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before && why.empty(), why);
    if (load0) line += std::format(" open_hash={:016x}", load0->hash);
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
