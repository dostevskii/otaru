#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QAbstractButton>
#include <QComboBox>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <utility>
#include <string>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/canvas_widget.hpp"
#include "app/card_strip.hpp"
#include "app/catalog.hpp"
#include "app/color_wheel.hpp"
#include "app/controls.hpp"
#include "app/curve_edit.hpp"
#include "app/curve_editor.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "engine/edit_layer.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// One full render the GPU thread read back: what the checks need of it, not the 400 MB.
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;       // FNV-1a over the floats' bytes
    double mean = 0;         // as the writers clip it
    double neutral = 0;      // the largest |R-G| or |G-B| of the sampled pixels
    size_t pixels = 0;
    std::vector<float> sample;   // every 64th pixel, R G B
};

Full summarise(JobKind kind, std::span<const float> px) {
    Full f;
    f.kind = kind;
    f.pixels = px.size() / 3;
    uint64_t h = 1469598103934665603ull;
    double sum = 0;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
        sum += v > 0 ? std::min(v, 1.0f) : 0.0f;
    }
    f.hash = h;
    f.mean = px.empty() ? 0 : sum / double(px.size());
    for (size_t i = 0; i + 2 < px.size(); i += 3 * 64) {
        f.sample.insert(f.sample.end(), px.begin() + i, px.begin() + i + 3);
        f.neutral = std::max({f.neutral, std::abs(double(px[i]) - double(px[i + 1])), std::abs(double(px[i + 1]) - double(px[i + 2]))});
    }
    return f;
}

// The version 4 record a plan 12 app wrote for a colour film and one exposure step (the keys of plan 13 are not in it)
std::string v4_text(const PhotoRef& p) {
    nlohmann::json start = render_settings_json(RenderSettings{});
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time", "paper_grade", "marks", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) start.erase(k);   // paper_grade: plan 13b, format 7; marks: plan 15, format 10; lens: plan 20, format 15
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 4});
    j["version"] = 4;
    j["start"] = std::move(start);
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

// --selftest-bw <photo> [<photo2>] [--data-dir <d>] (plan 13 task 6: P13-R7, Review Focus 2, 3, 5; the owner's "undo is the most
// important feature"): the B&W shelf, the development-time chips and the camera filter box with Qt events on the real widgets;
// with --data-dir over a test catalog (the restart and old_record parts), with a second photo (old_record). One thing at a time;
// S[k] is the window's settings after step k, S[0] the open's, and every step checks the History (count, control id) and the panel:
// - pick_bw: the Double-X card on the B&W shelf pressed: one step "film" (film and print 2302 together, scan_film off, no times
//   set), the canvas R = G = B within 1e-3; Ctrl+Z gives film, print and scan_film back bit for bit (settings and the render's
//   bytes), Ctrl+Y the pick's bytes;
// - times: the film chips read 4 5 6.5 9 12 with the middle one marked and on; a press on 12: one step "Film Development 12 min",
//   the canvas darker; the print chips of 2302 (2 3.5 5 7 9): a press on 9: one step "Print Development 9 min"; a press on the
//   chip already on: nothing;
// - colour_hidden: Portra 400's card: both rows hidden, its Endura back, times unset; Tri-X's card: the film row hidden (one time),
//   scan_film on, 2302 under it; Double-X's again: five chips, scan_film still on with the Paper Invert (plan 29 task 4); the switch off:
//   one step, the print of 2302;
// - filter: the camera filter box set to Hoya R1: one step "Camera Filter Hoya R1", still R = G = B, a changed picture; None: one
//   step, the picture of before the round trip, byte for byte;
// - mixed: contrast, a Tone Curve point, a film time, a Color Grading Midtones wheel dragged: the wheel colours the B&W picture (not
//   R = G = B any more) and one Ctrl+Z gives R = G = B back (P13-R7); then Ctrl+Z to the start (each position's settings, the
//   panel and the Release frame equal S[k], bit for bit) and Ctrl+Y to the end the same, the rows of the History list the steps'
//   names;
// - cards: the B&W shelf's cards (Double-X, Tri-X, the 2302 paper) render grey (R = G = B within 3 8-bit levels, the monitor LUT's), the colour films'
//   cards keep their colour;
// - restart (with --data-dir): the window closed, a new one on the same catalog: the same steps, position, settings and canvas bytes
//   with a B&W film on a colour paper (the last step) as the History holds them, and Ctrl+Z once more still works;
// - old_record (with --data-dir and a second photo): a hand-made version 4 record of the second photo (colour film, one exposure
//   step) written before it is opened: it opens with that step, the new keys at their defaults, and the file's bytes are the same
//   after opening and after the window closed;
// - ae_cards (the Task 5 review's pump_cards question): auto exposure on in a window with no catalog; the film cards are metered through
//   the camera filter: after Hoya R1 each film card's ask carries meter_ae of its film through R1 (and differs from the unfiltered one),
//   and after three filters set in a row while the worker of the first is still metering (x0, ya3, x0) the cards are metered for the
//   filter then in effect, then for ya3; pick_ms is how long each pick took on the UI thread (the film's own metering is in it) and
//   pick_gap_ms the longest gap of a 1 ms timer around the picks (an AE worker running does not hold the UI thread);
// - config: the user's app.json, edits\, thumbs, catalogs and the photos' folder untouched.
// Exit 0 when every check passes, else 1. The line names a failed part.
int selftest_bw(const Options& o) {
    if (o.photos.empty()) {
        print_line("selftest-bw: usage error: --selftest-bw <photo> [<photo2>] [--data-dir <d>]", o.report);
        return 1;
    }
    const fs::path d = o.data_dir.empty() ? fs::path() : normal_path(o.data_dir);
    std::vector<fs::path> photos = o.photos;
    if (photos.size() == 1) {   // a second photo from the same folder, for old_record
        static const std::vector<std::wstring> kRaw = {L".arw", L".nef", L".cr2", L".cr3", L".raf",
                                                       L".dng", L".orf", L".rw2", L".pef", L".3fr"};
        std::vector<fs::path> others;
        std::error_code ec;
        for (const fs::directory_entry& e : fs::directory_iterator(normal_path(photos[0]).parent_path(), ec)) {
            std::wstring ext = e.path().extension().wstring();
            for (wchar_t& c : ext) c = wchar_t(std::towlower(c));
            if (e.path().filename() != photos[0].filename() && std::find(kRaw.begin(), kRaw.end(), ext) != kRaw.end())
                others.push_back(e.path());
        }
        std::sort(others.begin(), others.end());
        if (!others.empty()) photos.push_back(others.front());
    }
    const fs::path photo_dir = normal_path(photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(560);
    std::string line = "selftest-bw:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << " [progress]\n";   // a crash leaves the last part done
    };

    std::mutex mu;                     // guards fulls (the GPU thread writes it)
    std::deque<Full> fulls;            // every full render read back, in order
    std::vector<FrameTimes> seen;      // declared before the windows: their hooks write it
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first, bool catalog) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // this test relies on carrying; its colour start is a film (film None opens the app now)
        if (catalog && !d.empty() && !n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px);
            std::lock_guard lk(mu);
            fulls.push_back(std::move(f));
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
    const auto full_at = [&](size_t i) {
        std::lock_guard lk(mu);
        return fulls.at(i);
    };
    // The first full render of kind k at index >= from, waited for
    const auto next_full = [&](size_t from, JobKind k) -> std::optional<Full> {
        const auto find = [&]() -> std::optional<size_t> {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].kind == k) return i;
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(20));
        const std::optional<size_t> i = find();
        return i ? std::optional<Full>(full_at(*i)) : std::nullopt;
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
    // The newest Release frame of this photo whose job was posted at or after t, waited for
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(10));
        settle(120);   // a later Release of the same change (none expected) would show here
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

    const std::string up = start(/*first=*/true, /*catalog=*/true);
    if (!up.empty()) {
        print_line("selftest-bw: " + up, o.report);
        w.reset();
        return 1;
    }
    const bool two = photos.size() >= 2;
    w->open_files(photos);
    if (w->source().photos.empty() || !loaded()) {
        print_line("selftest-bw: the photo did not open", o.report);
        w->close();
        return 2;
    }
    // old_record's file, before the second photo is ever opened in this catalog (the edits folder is made at the first write, as
    // the store does)
    fs::path b_file;
    std::string b_text;
    if (!d.empty() && two && w->source().photos.size() >= 2 && w->edits()) {
        const PhotoRef B = w->source().photos[1];
        std::error_code ec;
        fs::create_directories(w->edits()->dir(), ec);
        b_file = w->edits()->dir() / (photo_key(B) + ".json");
        b_text = v4_text(B);
        std::ofstream(b_file, std::ios::binary) << b_text;
    }
    const std::optional<Full> load0 = next_full(0, JobKind::Load);
    settle(300);

    const auto P = [&]() -> Panel& { return w->adjustments(); };   // the window's panel now: a restart makes a new window
    const History& hist = w->history();
    std::vector<RenderSettings> S{w->settings()};   // S[k]: the window's settings after step k
    std::vector<std::string> ids;                   // the step's control id
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    const auto panel_shows = [&](const RenderSettings& s) { return w->adjustments().shows(s); };
    // After a gesture: the history grew by one step (id; empty: any), S and ids follow, the window's settings are the newest S, and the
    // panel shows them
    const auto stepped = [&](const char* part, const std::string& id) {
        const History& h = w->history();
        bool ok = h.steps() == S.size() && h.position() == h.steps() && w->settings() != S.back() && !h.step(S.size() - 1).control.empty() &&
                  (id.empty() || h.step(S.size() - 1).control == id);
        if (h.steps() >= S.size()) {
            RenderSettings e = h.step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(h.step(S.size() - 2).control);
        }
        const bool same = w->settings() == S.back(), shown = panel_shows(S.back());
        ok = ok && same && shown;
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} same={} shown={} id={}]", part, h.steps(), h.position(), S.size(), same, shown,
                               h.steps() ? h.step(h.steps() - 1).control : "-");
        return note(part, ok);
    };
    const auto unchanged = [&](const char* part) {
        return note(part, w->history().steps() == S.size() - 1 && w->history().position() == S.size() - 1 &&
                              w->settings() == S.back() && panel_shows(S.back()));
    };
    // A gesture, then the full render it made (the Release), waited for
    const auto gesture = [&](const auto& fn) -> std::optional<Full> {
        const size_t f0 = nfull();
        const auto t = Clock::now();
        fn();
        release_after(t);
        return next_full(f0, JobKind::Release);
    };
    const auto click_at = [&](QWidget* to, QPointF p) {
        send(to, mouse(to, QEvent::MouseButtonPress, p));
        send(to, mouse(to, QEvent::MouseButtonRelease, p));
    };
    const auto click_widget = [&](QWidget* to) { click_at(to, QPointF(to->width() / 2.0, to->height() / 2.0)); };
    // The card of `stock` pressed (scrolled to first, as a person would), one change
    const auto click_card = [&](CardStrip* row, const std::string& stock) {
        const std::optional<size_t> i = row->index_of(stock);
        if (!i) return false;
        row->set_scroll(std::max(0, int(row->card_rect(*i).left() + row->scroll() - theme::kPanelPad)));
        click_at(row, row->card_rect(*i).center());
        return true;
    };
    // The shown chips of a development-time row
    const auto row_chips = [&](const char* id) {
        std::vector<Chip*> shown;
        if (QWidget* r = P().control_widget(id); r && !r->isHidden())
            for (QToolButton* b : r->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                if (auto* c = dynamic_cast<Chip*>(b); c && !c->isHidden()) shown.push_back(c);
        return shown;
    };
    const auto texts_of = [](const std::vector<Chip*>& chips) {
        std::string t;
        for (const Chip* c : chips) t += (t.empty() ? "" : " ") + c->text().toStdString();
        return t;
    };
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    std::string pos_why;
    const auto at_position = [&](size_t k, const std::optional<FrameTimes>& f) {
        const bool pos = w->history().position() == k, win = k < S.size() && w->settings() == S[k],
                   pan = k < S.size() && P().settings() == S[k], shown = k < S.size() && panel_shows(S[k]),
                   frame = f && k < S.size() && f->settings == S[k];
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why = std::format("at{}:pos={}/{} win={} panel={} shown={} frame={}", k, w->history().position(), pos, win, pan, shown, frame);
        return ok;
    };
    // Ctrl+Z / Ctrl+Y to position `to`; the Release render's bytes in `bytes` when given
    const auto undo = [&](size_t to, std::optional<Full>* bytes = nullptr) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const bool ok = at_position(to, release_after(t));
        if (bytes) *bytes = next_full(f0, JobKind::Release);
        return ok;
    };
    const auto redo = [&](size_t to, std::optional<Full>* bytes = nullptr) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const bool ok = at_position(to, release_after(t));
        if (bytes) *bytes = next_full(f0, JobKind::Release);
        return ok;
    };
    const Vec2 xy = Vec2{};
    const auto label_is = [&](size_t step, const std::wstring& want) {
        return step_label(ids[step - 1], S[step], xy, P().profiles()) == want && w->history_list()->text(step) == want;
    };
    // the film's chips of a stock, as the panel's controls tell them
    const auto films = [&]() -> const std::vector<ProfileChoice>& { return P().profiles().films; };
    const auto is_bw = [&](const std::string& stock) {
        for (const ProfileChoice& f : films())
            if (f.stock == stock) return f.channel_model == "bw";
        return false;
    };

    CardStrip* const film_row = P().film_cards();
    CardStrip* const paper_row = P().paper_cards();
    if (!film_row || !paper_row || !P().control_widget("camera_filter") || !P().control_widget("film_development_time") ||
        !P().slider("edit_contrast") || !P().curve_editor("tone_curve") || !P().color_wheel("edit_grade_midtones")) {
        print_line("selftest-bw: the B&W controls are not on the panel", o.report);
        w->close();
        return 1;
    }
    P().ensureWidgetVisible(film_row);
    settle(100);
    check("start", !is_bw(S[0].film) && S[0].camera_filter == "none" && !S[0].film_development_time, S[0].film);

    // ---- pick_bw
    why.clear();
    std::optional<Full> pick_bytes;
    {
        pick_bytes = gesture([&] { note("card", click_card(film_row, "kodak_doublex")); });
        stepped("pick", "film");
        const RenderSettings& s = w->settings();
        note("doublex", s.film == "kodak_doublex" && s.print == "kodak_2302" && !s.scan_film && !s.film_development_time &&
                            !s.print_development_time && s.camera_filter == "none");
        note("neutral", pick_bytes && pick_bytes->neutral <= 1e-3);
        line += std::format(" pick_neutral={:.2e}", pick_bytes ? pick_bytes->neutral : -1.0);
        note("pick_name", w->history_list()->rows() == 2 && !w->history_list()->text(1).empty() &&
                              w->history_list()->text(1) == step_label("film", s, xy, P().profiles()));
        std::optional<Full> back;
        note("pick_undo", undo(0, &back) && w->settings() == S[0] && back && load0 && back->hash == load0->hash);
        note("pick_redo_bytes", [&] {
            std::optional<Full> again;
            return redo(1, &again) && again && pick_bytes && again->hash == pick_bytes->hash && w->settings() == S[1];
        }());
        check("pick_bw", why.empty(), why);
    }

    // ---- times
    why.clear();
    {
        std::vector<Chip*> film = row_chips("film_development_time"), print = row_chips("print_development_time");
        note("film_chips", texts_of(film) == "4 5 6.5 9 12" && film.size() == 5 && film[2]->on() && film[2]->rest() && !film[4]->on());
        note("print_chips", texts_of(print) == "2 3.5 5 7 9" && print.size() == 5 && print[2]->on() && print[2]->rest());
        const double before = pick_bytes ? pick_bytes->mean : -1;
        if (film.size() == 5) {
            const std::optional<Full> after = gesture([&] { click_widget(film[4]); });
            stepped("film_time", "film_development_time");
            note("film_time_set", w->settings().film_development_time == 12.0);
            note("film_time_name", label_is(2, L"Film Development 12 min"));
            note("darker", after && after->mean < before - 1e-3);
            note("neutral", after && after->neutral <= 1e-3);
            line += std::format(" mean_4min={:.4f} mean_12min={:.4f}", before, after ? after->mean : -1.0);
            film = row_chips("film_development_time");
            note("film_on", film.size() == 5 && film[4]->on() && !film[2]->on());
            click_widget(film[4]);   // already on: nothing
            settle(150);
            unchanged("repeat_press");
        }
        print = row_chips("print_development_time");
        if (print.size() == 5) {
            gesture([&] { click_widget(print[4]); });
            stepped("print_time", "print_development_time");
            note("print_time_set", w->settings().print_development_time == 9.0 && w->settings().film_development_time == 12.0);
            note("print_time_name", label_is(3, L"Print Development 9 min"));
        }
        check("times", why.empty(), why);
    }

    // ---- colour_hidden: a colour film, Tri-X, Double-X again
    why.clear();
    {
        gesture([&] { note("card_portra", click_card(film_row, "kodak_portra_400")); });
        stepped("portra", "film");
        note("colour_rows", row_chips("film_development_time").empty() && row_chips("print_development_time").empty());
        note("colour_pair", w->settings().film == "kodak_portra_400" && w->settings().print == "kodak_portra_endura" &&
                                !w->settings().film_development_time && !w->settings().print_development_time);
        gesture([&] { note("card_trix", click_card(film_row, "kodak_trix")); });
        stepped("trix", "film");
        note("trix_row", row_chips("film_development_time").empty() && !row_chips("print_development_time").empty());
        note("trix_scan", w->settings().film == "kodak_trix" && w->settings().scan_film && w->settings().print == "kodak_2302");
        gesture([&] { note("card_doublex", click_card(film_row, "kodak_doublex")); });
        stepped("doublex_again", "film");
        // plan 29 task 4: Scan film only stays on from the slide, the negative pairs the Paper Invert
        note("doublex_chips", row_chips("film_development_time").size() == 5 && w->settings().scan_film && w->settings().invert);
        gesture([&] {   // the switch off (one step): the print of 2302 again, as the rest of this test wants
            auto* scan = qobject_cast<QAbstractButton*>(P().control_widget("scan_film"));
            note("scan_switch", scan && scan->isChecked());
            if (scan) scan->click();
        });
        stepped("scan_off", "scan_film");
        note("doublex_print", !w->settings().scan_film && !w->settings().invert && w->settings().print == "kodak_2302");
        check("colour_hidden", why.empty(), why);
    }
    const size_t rgb_base = hist.steps();   // the step the filter round trip starts from
    std::optional<Full> base_bytes;
    {   // the Release of the last step: the newest full render of kind Release
        std::lock_guard lk(mu);
        for (size_t i = fulls.size(); i-- > 0;)
            if (fulls[i].kind == JobKind::Release) {
                base_bytes = fulls[i];
                break;
            }
    }

    // ---- filter
    why.clear();
    {
        QComboBox* box = qobject_cast<QComboBox*>(P().control_widget("camera_filter"));
        const auto pick_filter = [&](int i) {
            return gesture([&] {
                box->setCurrentIndex(i);
                emit box->activated(i);   // as a person's pick: setCurrentIndex sends none
            });
        };
        if (!box) {
            note("filter_box", false);
        } else {
            const std::optional<Full> r1 = pick_filter(5);
            stepped("hoya_r1", "camera_filter");
            note("r1_set", w->settings().camera_filter == "hoya_r1");
            note("r1_name", label_is(hist.steps(), L"Camera Filter Hoya R1"));
            note("r1_neutral", r1 && r1->neutral <= 1e-3);
            note("r1_changes", r1 && base_bytes && r1->hash != base_bytes->hash);
            const std::optional<Full> none = pick_filter(0);
            stepped("none", "camera_filter");
            note("none_set", w->settings().camera_filter == "none");
            note("round_trip_bytes", none && base_bytes && none->hash == base_bytes->hash && none->pixels == base_bytes->pixels);
            note("round_trip_settings", w->settings().film == S[rgb_base].film && w->settings() == [&] {
                RenderSettings s = S[rgb_base];
                s.camera_filter = "none";
                return s;
            }());
        }
        check("filter", why.empty(), why);
    }

    // ---- mixed: contrast, a Tone Curve point, a time, then a Color Grading wheel; the wheel tones the B&W picture, undo gives R = G = B
    why.clear();
    {
        SliderRow* contrast = P().slider("edit_contrast");
        const double t0 = slider_t(contrast->control(), contrast->value());
        const std::optional<Full> c1 = gesture([&] {
            send(contrast, mouse(contrast, QEvent::MouseButtonPress, contrast->point_at(t0)));
            for (int i = 1; i <= 8; ++i) {
                send(contrast, mouse(contrast, QEvent::MouseMove, contrast->point_at(t0 + (0.8 - t0) * i / 8)));
                settle(10);
            }
            send(contrast, mouse(contrast, QEvent::MouseButtonRelease, contrast->point_at(0.8)));
        });
        stepped("contrast", "edit_contrast");
        note("contrast_neutral", c1 && c1->neutral <= 1e-3);
        CurveEditor* tone = P().curve_editor("tone_curve");
        const std::optional<Full> c2 = gesture([&] { click_at(tone, tone->to_widget({0.5, 0.5})); });
        stepped("curve", std::string(curve_control_id(false, CurveChannel::Rgb)));
        note("curve_neutral", c2 && c2->neutral <= 1e-3);
        std::vector<Chip*> film = row_chips("film_development_time");
        if (film.size() == 5) {
            gesture([&] { click_widget(film[0]); });
            stepped("time_again", "film_development_time");
            note("time_4", w->settings().film_development_time == 4.0);
        }
        ColorWheel* wheel = P().color_wheel("edit_grade_midtones");
        const std::optional<Full> before_wheel = [&] {
            std::lock_guard lk(mu);
            std::optional<Full> last;
            for (size_t i = fulls.size(); i-- > 0 && !last;)
                if (fulls[i].kind == JobKind::Release) last = fulls[i];
            return last;
        }();
        const auto drag = [&](GradeWheel from, GradeWheel to) {
            const auto at_of = [&](double u) {
                const GradeWheel g{from.hue + (to.hue - from.hue) * u, from.saturation + (to.saturation - from.saturation) * u, 0};
                return handle_of(g, wheel->centre(), wheel->radius());
            };
            send(wheel, mouse(wheel, QEvent::MouseButtonPress, at_of(0)));
            for (int i = 1; i <= 8; ++i) {
                send(wheel, mouse(wheel, QEvent::MouseMove, at_of(double(i) / 8)));
                settle(10);
            }
            send(wheel, mouse(wheel, QEvent::MouseButtonRelease, at_of(1)));
        };
        const std::optional<Full> toned = gesture([&] { drag(GradeWheel{30, 0.1, 0}, GradeWheel{30, 0.8, 0}); });
        stepped("wheel", "edit_grade_midtones");
        note("wheel_tones", toned && toned->neutral > 5e-3 && before_wheel && before_wheel->neutral <= 1e-3);
        line += std::format(" toned_dev={:.4f}", toned ? toned->neutral : -1.0);
        std::optional<Full> untoned;
        note("wheel_undo", undo(S.size() - 2, &untoned) && untoned && untoned->neutral <= 1e-3 && before_wheel && untoned->hash == before_wheel->hash);
        std::optional<Full> retoned;
        note("wheel_redo", redo(S.size() - 1, &retoned) && retoned && toned && retoned->hash == toned->hash);
        check("wheels_tone_bw", why.empty(), why);
        // last: a colour paper under the B&W film (allowed, P13-R5): one step, the pair as it is (the restart's)
        why.clear();
        gesture([&] { note("card_paper", click_card(paper_row, "kodak_portra_endura")); });
        stepped("paper", "print");
        note("bw_on_colour", is_bw(w->settings().film) && w->settings().print == "kodak_portra_endura" && w->settings().film_development_time == 4.0 &&
                                 !w->settings().print_development_time && row_chips("print_development_time").empty());
        check("colour_paper", why.empty(), why);
    }

    // ---- Ctrl+Z to the start, Ctrl+Y to the end
    const size_t n = S.size() - 1;
    why.clear();
    note("steps", n >= 12 && hist.position() == n && hist.steps() == n);
    for (size_t k = n; k-- > 0;) {
        note("undo", undo(k));
        if (!why.empty()) break;
    }
    check("undo_all", why.empty(), why + (pos_why.empty() ? "" : " " + pos_why));
    why.clear();
    std::optional<Full> end_bytes;
    for (size_t k = 1; k <= n; ++k) {
        note("redo", redo(k, k == n ? &end_bytes : nullptr));
        if (!why.empty()) break;
    }
    check("redo_all", why.empty(), why + (pos_why.empty() ? "" : " " + pos_why));
    why.clear();
    {
        const HistoryList* rows = w->history_list();
        bool same = rows->rows() == n + 1 && rows->current() == n;
        for (size_t k = 0; same && k < n; ++k) same = rows->text(k + 1) == step_label(ids[k], S[k + 1], xy, P().profiles());
        note("rows", same);
        check("mixed_undo", why.empty(), why);
    }
    const RenderSettings final_settings = w->settings();
    const size_t final_pos = hist.position();
    std::vector<RenderSettings> final_steps;
    std::vector<std::string> final_controls;
    for (size_t k = 0; k < hist.steps(); ++k) {
        final_steps.push_back(hist.step(k).settings);
        final_controls.push_back(hist.step(k).control);
    }

    // ---- cards: the B&W shelf's cards are grey, the colour films' cards are not
    why.clear();
    {
        w->set_card_requests(true);
        P().ensureWidgetVisible(film_row);
        const bool done = pump_until([&] { return w->cards_complete(); }, std::min(deadline, Clock::now() + std::chrono::seconds(150)));
        note("cards_complete", done);
        const auto spread = [](const QImage& img) {   // the largest difference between two channels of any pixel, in levels
            int m = 0;
            for (int y = 0; y < img.height(); ++y)
                for (int x = 0; x < img.width(); ++x) {
                    const QRgb p = img.pixel(x, y);
                    m = std::max({m, std::abs(qRed(p) - qGreen(p)), std::abs(qGreen(p) - qBlue(p))});
                }
            return m;
        };
        int bw_cards = 0, bw_worst = 0, colour_cards = 0, colour_best = 0;
        for (size_t i = 0; i < film_row->size(); ++i) {
            if (!film_row->has_picture(i)) continue;
            const int m = spread(film_row->picture(i));
            if (is_bw(film_row->item(i).stock)) ++bw_cards, bw_worst = std::max(bw_worst, m);
            else if (m > 20) ++colour_cards;
            if (!is_bw(film_row->item(i).stock)) colour_best = std::max(colour_best, m);
        }
        int paper_worst = -1;
        if (const std::optional<size_t> p = paper_row->index_of("kodak_2302"); p && paper_row->has_picture(*p)) paper_worst = spread(paper_row->picture(*p));
        size_t colour_films = 0;
        for (const ProfileChoice& f : films()) colour_films += f.channel_model != "bw";
        // grey within 3 levels: a card is drawn through the monitor's LUT (P10), whose three channels are not exactly one curve; a colour
        // card's spread is tens of levels
        size_t bw_films = 0;   // plan 13b: the B&W shelf holds eight films now (Double-X, Tri-X 7266 and the six new ones)
        for (const ProfileChoice& f : films()) bw_films += f.channel_model == "bw";
        note("bw_cards_grey", bw_cards == int(bw_films) && bw_worst <= 3 && paper_worst >= 0 && paper_worst <= 3);
        note("colour_cards", colour_cards + 2 >= int(colour_films));
        line += std::format(" cards_bw={}/worst{}/paper{} cards_colour={}/best{}", bw_cards, bw_worst, paper_worst, colour_cards, colour_best);
        check("cards", why.empty(), why);
        w->set_card_requests(false);
    }

    // ---- restart, old_record
    why.clear();
    if (!d.empty()) {
        w->on_frame = {};
        w->close();
        note("closed", w->closed() && !w->catalog());
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*first=*/false, /*catalog=*/true);
        note("start", again.empty());
        if (again.empty()) {
            w->open_files(photos);
            note("opened", at(0) && loaded());
            const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load);
            const History& h2 = w->history();
            bool same = h2.steps() == final_steps.size() && h2.position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = h2.step(k).settings == final_steps[k] && h2.step(k).control == final_controls[k];
            note("history", same);
            note("settings", w->settings() == final_settings && w->adjustments().shows(final_settings));
            note("bw_film", is_bw(w->settings().film) && w->settings().print == "kodak_portra_endura" &&
                                w->settings().film_development_time == 4.0 && !w->settings().print_development_time);
            note("canvas", end_bytes && after_open && end_bytes->hash == after_open->hash && after_open->pixels == end_bytes->pixels);
            line += std::format(" canvas_hash={:016x}", after_open ? after_open->hash : 0);
            settle(300);
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            RenderSettings back = final_steps[final_pos - 2];
            back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
            note("undo_after", w->history().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
        }
    } else {
        line += " restart=skipped(no --data-dir)";
    }
    if (!d.empty()) check("restart", why.empty(), why);

    why.clear();
    if (!d.empty() && !b_file.empty() && w) {
        // the same catalog's second photo: a record of version 4
        press(Qt::Key_Right);
        note("b_opened", at(1) && loaded());
        settle(300);
        const History& hb = w->history();
        const RenderSettings& s = w->settings();
        note("b_steps", hb.steps() == 1 && hb.position() == 1 && hb.step(0).control == "exposure_ev" && s.exposure_ev == 0.3);
        note("b_colour", !is_bw(s.film) && s.camera_filter == "none" && !s.film_development_time && !s.print_development_time &&
                             s.film == RenderSettings{}.film);
        note("b_shown", w->adjustments().shows(s) && row_chips("film_development_time").empty());
        w->edits()->flush();
        settle(300);
        note("b_unchanged_open", file_bytes(b_file) == b_text);
        w->on_frame = {};
        w->close();
        note("b_closed", w->closed());
        note("b_unchanged_close", file_bytes(b_file) == b_text);
        check("old_record", why.empty(), why);
    } else if (!d.empty()) {
        check("old_record", false, "no second photo or no edits folder");
    } else {
        line += " old_record=skipped(no --data-dir)";
    }
    if (d.empty() && w) {
        w->on_frame = {};
        w->close();
    }

    // ---- ae_cards: a window with no catalog, auto exposure on, the film cards metered through a camera filter (P13-R4, Task 5 review)
    why.clear();
    {
        struct Ask {
            std::string stock;
            RenderSettings s;
        };
        std::vector<Ask> asks;   // the film cards' requests, in order; declared before the window it is written by
        const std::string e = start(/*first=*/true, /*catalog=*/false);
        if (!e.empty()) {
            check("ae_cards", false, e);
        } else {
            w->set_auto_exposure(true);
            w->on_card_request = [&](bool film, const std::string& stock, const RenderSettings& s) {
                if (film) asks.push_back({stock, s});
            };
            w->open_files({photos[0]});
            note("ae_opened", at(0) && loaded());
            Panel& p2 = w->adjustments();
            p2.ensureWidgetVisible(p2.film_cards());
            w->set_card_requests(true);
            const auto complete = [&](int seconds) {
                return pump_until([&] { return w->cards_complete(); }, std::min(deadline, Clock::now() + std::chrono::seconds(seconds)));
            };
            note("ae_cards_first", complete(150) && w->settings().auto_exposure && w->ae_preview());
            // the newest ask of each film card from index `from`
            const auto evs = [&](size_t from) {
                std::map<std::string, double> m;
                for (size_t i = from; i < asks.size(); ++i) m[asks[i].stock] = asks[i].s.ae_ev;
                return m;
            };
            // every film's newest ask from `from` was made for `filter` and carries meter_ae through it: {right, films}
            const auto metered = [&](const std::string& filter, size_t from) {
                std::map<std::string, const Ask*> last;
                for (size_t i = from; i < asks.size(); ++i) last[asks[i].stock] = &asks[i];
                size_t ok = 0;
                for (const auto& [stock, ask] : last)
                    ok += ask->s.camera_filter == filter &&
                          ask->s.ae_ev == meter_ae(*w->ae_preview(), stock, filter, w->renderer()->baked(), data_dir());
                return std::pair<size_t, size_t>{ok, last.size()};
            };
            const std::map<std::string, double> none_ev = evs(0);
            const auto m0 = metered("none", 0);
            note("ae_none", m0.second >= p2.film_cards()->size() - 1 && m0.first == m0.second);

            // the UI thread's own work while the filter changes: how long each pick takes on this thread (the film's own metering is in
            // it) and the longest gap of a 1 ms timer around the picks (the test's own verification below is kept out of it)
            std::vector<double> pick_ms;
            double pick_gap_ms = 0;
            QTimer beat;
            beat.setInterval(1);
            Clock::time_point last_tick = Clock::now();
            QObject::connect(&beat, &QTimer::timeout, [&] {
                const auto now = Clock::now();
                pick_gap_ms = std::max(pick_gap_ms, ms_of(now - last_tick));
                last_tick = now;
            });
            QComboBox* box = qobject_cast<QComboBox*>(p2.control_widget("camera_filter"));
            const auto pick_filter = [&](int i) {
                beat.start();
                last_tick = Clock::now();
                const auto t = Clock::now();
                box->setCurrentIndex(i);
                emit box->activated(i);
                pick_ms.push_back(ms_of(Clock::now() - t));
            };
            const auto wait_pumped = [&](int ms) {   // events processed for ms; the timer's gaps counted
                settle(ms);
                beat.stop();
            };
            const size_t a1 = asks.size();
            pick_filter(5);   // hoya_r1
            const bool r1_done = complete(150);
            beat.stop();
            const auto m1 = metered("hoya_r1", a1);
            size_t differs = 0;
            for (const auto& [stock, ev] : evs(a1))
                if (const auto it = none_ev.find(stock); it != none_ev.end() && it->second != ev) ++differs;
            note("ae_r1", r1_done && m1.second >= p2.film_cards()->size() - 1 && m1.first == m1.second && w->settings().camera_filter == "hoya_r1");
            note("ae_r1_differs", differs + 2 >= m1.second);
            // filters changed while the metering for the one before is running (a worker stopped half way, ya3 over x0 over ya3 ...): the
            // film cards are metered for the filter in effect at the end, whichever order, and the UI thread is never held
            const size_t a2 = asks.size();
            pick_filter(1);   // hoya_x0
            wait_pumped(int(kReleaseDelay.count()) + 5);   // the worker has just started on its films
            pick_filter(4);   // hoya_ya3
            wait_pumped(15);
            pick_filter(1);   // hoya_x0 again
            const bool x0_done = complete(150);
            beat.stop();
            const auto m2 = metered("hoya_x0", a2);
            note("ae_x0", x0_done && w->settings().camera_filter == "hoya_x0" && m2.second >= p2.film_cards()->size() - 1 && m2.first == m2.second);
            const size_t a3 = asks.size();
            pick_filter(4);
            const bool ya3_done = complete(150);
            beat.stop();
            const auto m3 = metered("hoya_ya3", a3);
            note("ae_ya3", ya3_done && w->settings().camera_filter == "hoya_ya3" && m3.second >= p2.film_cards()->size() - 1 && m3.first == m3.second);
            line += std::format(" ae_cards={}/{}(none) {}/{}(hoya_r1) {}/{}(hoya_x0) {}/{}(hoya_ya3) differs={} pick_ms={:.1f}/{:.1f}/{:.1f}/{:.1f}/{:.1f} "
                                "pick_gap_ms={:.1f}",
                                m0.first, m0.second, m1.first, m1.second, m2.first, m2.second, m3.first, m3.second, differs, pick_ms[0],
                                pick_ms[1], pick_ms[2], pick_ms[3], pick_ms[4], pick_gap_ms);
            check("ae_cards", why.empty(), why);
            w->set_card_requests(false);
            w->set_auto_exposure(false);
            w->on_frame = {};
            w->close();
        }
    }

    why.clear();
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before, "app.json, edits, thumbs, catalogs or the photos' folder changed");
    check("steps", n >= 12, std::to_string(n));
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
