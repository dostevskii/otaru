#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QScrollBar>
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
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/color_wheel.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/edits.hpp"
#include "app/history.hpp"
#include "app/hsl_panel.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/point_color_panel.hpp"
#include "app/scopes.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/edit_layer.hpp"
#include "engine/precompute/scanning.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// One full render the GPU thread read back (RenderThread::on_full_pixels): what the checks need of it, not the 400 MB.
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;       // FNV-1a over the floats' bytes
    double mean = 0;         // as the writers clip it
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
    for (size_t i = 0; i + 2 < px.size(); i += 3 * 64) f.sample.insert(f.sample.end(), px.begin() + i, px.begin() + i + 3);
    return f;
}

double mean_of(const NavImage& n) {   // the mean of B, G, R over the picture, 0..1
    if (n.bgra.empty()) return 0;
    double s = 0;
    for (const uint32_t p : n.bgra) s += double(p & 0xff) + double((p >> 8) & 0xff) + double((p >> 16) & 0xff);
    return s / (3.0 * 255.0 * double(n.bgra.size()));
}

uint64_t hash_of(const NavImage& n) {
    uint64_t h = 1469598103934665603ull;
    for (const uint32_t p : n.bgra)
        for (int k = 0; k < 4; ++k) h = (h ^ ((p >> (8 * k)) & 0xff)) * 1099511628211ull;
    return h;
}

}  // namespace

// --selftest-edit <photo> [<photo2>] [--data-dir <d>] (plan 12 task 10: P12-R8, P12-R14, Review Focus 4; the owner's "undo is
// the most important feature"): the app as in normal use, Qt events sent to the real edit-layer widgets of the right panel; with
// --data-dir over a test catalog (the restart part). One thing at a time; S[k] is the window's settings after step k, S[0] the
// open's, and every step checks the History (count, control id) and the panel (shows):
// - basic: the Contrast thumb dragged: one step "edit_contrast", the picture's mid grey (the output space's) held while the
//   rest moves (the full render's pixels read back); Highlights' Up key three times 100 ms apart: one step (merged); Whites typed
//   into its value box: one step; the Basic ↺ is dim at the start and on after; clicked: one step "basic_reset", Basic back to
//   its defaults, ↺ dim, Ctrl+Z restores the settings bit for bit; ↺ pressed while a slider is held, and while a value box is
//   open: no step lost or made twice (exactly one "basic_reset" among the new steps, the settings the panel's and the window's,
//   undone to where they were);
// - mixer: the HSL tab clicked (a real press and let-go on the Segmented): no step, no setting changed, the other tab's rows
//   shown; Red Hue dragged: one step; the Color Mixer ↺: one step, the hue 0, Ctrl+Z gives the hue back;
// - grading: the Shadows wheel dragged, its Luminance dragged, Blending dragged: three steps; Midtones dragged (one); a real
//   double-click on the Shadows wheel (press, let-go, double-click, let-go): one step, that wheel at 0 and Midtones untouched;
// - point: the eyedropper at a coloured pixel: one step "edit_point_add", the pixel's colour; a grey one: no step and the
//   note "Pick a colored area"; a pick while `\` is held: no step and the note "Picture changed - click again"; Esc with a
//   slider focused ends the pick, no step; the x: one step "edit_point_remove";
// - mixed: a film change (the edit kept), a Tone Curve point, Contrast, a wheel and a point added, interleaved; every step's
//   id and label; then Ctrl+Z to the start (each position's settings, the panel and the Release frame equal S[k], bit for bit)
//   and Ctrl+Y to the end the same;
// - outside_places (R-a: the Navigator, the scopes and the export show the edit; the cards, `\` and the I overlay text do not):
//   the film cards' requests carry no edit while an edit is on; the picture under `\` is the same at the start and at the end;
//   Brightness typed: the Navigator's picture, the scopes' counts and the exported file change, the export's mean equals the full
//   render's the screen shows (the file is the screen), the I overlay's lines are the same;
// - carry: Carry Settings on, the next photo starts with the edit; off, it starts from the app's defaults (no edit);
// - restart (with --data-dir): the window closed and a new one on the same catalog: the same steps, position, settings and
//   canvas bytes (the full render's hash), and Ctrl+Z once more still works;
// - identity: at the start and back there by undo, the full render's bytes are the same (its hash is on the line);
// - reset (Task 4, P-N8; first, then undone to the start): the right card's Reset is off without a photo and its text is in both language tables;
//   film, exposure, tint and Contrast changed, Reset: one step "reset" ("Reset"), the settings the app's first values with the
//   photo's own grain seed and auto exposure, `\` off and not on, Ctrl+Z the settings before, Ctrl+Y again; Reset on the first
//   values: no step; the panel scrolled to its end: the button's place and size the same; Reset while a slider is held and
//   while a value box is open: exactly one step;
// - config: the user's app.json, edits\, thumbs, catalogs and the photos' folder untouched.
// Exit 0 when every check passes, else 1. The line names a failed part.
int selftest_edit(const Options& o) {
    if (o.photos.empty()) {
        print_line("selftest-edit: usage error: --selftest-edit <photo> [<photo2>] [--data-dir <d>]", o.report);
        return 1;
    }
    const fs::path d = o.data_dir.empty() ? fs::path() : normal_path(o.data_dir);
    std::vector<fs::path> photos = o.photos;
    if (photos.size() == 1) {   // a second photo from the same folder, for carry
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
    const fs::path export_dir = !d.empty() ? d.parent_path() : fs::path(build_root());
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(280);
    std::string line = "selftest-edit:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::mutex mu;                     // guards fulls and the two request counters (the GPU thread writes them)
    std::deque<Full> fulls;            // every full render read back, in order
    std::vector<FrameTimes> seen;      // declared before the windows: their hooks write it
    size_t card_requests = 0;
    bool card_with_edit = false;
    std::optional<NavImage> nav;       // the Navigator's latest picture
    size_t navs = 0;
    std::optional<ScopeData> scope;    // the scopes' latest counts
    size_t scopes = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // carry is tested; the `\` and the film rows need a film (film None opens the app now)
        if (!d.empty() && !n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px);
            std::lock_guard lk(mu);
            fulls.push_back(std::move(f));
        };
        n->on_card_request = [&](bool, const std::string&, const RenderSettings& s) {
            std::lock_guard lk(mu);
            ++card_requests;
            if (!(s.edit == EditLayer{})) card_with_edit = true;
        };
        n->on_navigator = [&](const NavImage& v) {
            nav = v;
            ++navs;
        };
        n->on_scope = [&](const ScopeData& s) {
            scope = s;
            ++scopes;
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
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(15));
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
    const auto panel_shows = [&](const RenderSettings& s) { return w->adjustments().shows(s); };
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };
    const auto reset_button = [&]() -> WideButton* {   // Task 4: the right card's Reset
        WideButton* found = nullptr;
        for (QToolButton* b : w->findChildren<QToolButton*>())
            if (auto* wb = dynamic_cast<WideButton*>(b)) found = wb;
        return found;
    };

    const std::string up = start(/*first=*/true);
    if (!up.empty()) {
        print_line("selftest-edit: " + up, o.report);
        w.reset();
        return 1;
    }
    const bool reset_off_before = reset_button() && !reset_button()->isEnabled();   // no photo yet
    w->open_files(photos);
    if (w->source().photos.empty() || !loaded()) {
        print_line("selftest-edit: the photo did not open", o.report);
        w->close();
        return 2;
    }
    const PhotoRef A = w->source().photos[0];
    const bool two = w->source().photos.size() >= 2;
    const std::optional<Full> load0 = next_full(0, JobKind::Load);
    settle(300);

    Panel& panel = w->adjustments();
    std::vector<RenderSettings> S{w->settings()};   // S[k]: the settings after step k
    std::vector<std::string> ids;                   // the step's control id
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    // After a gesture: the history grew by `added` steps (all with this id), S and ids follow, the window's settings are the
    // newest S, and the panel shows them
    const auto stepped = [&](const char* part, size_t added, const std::string& id) {
        const History& h = w->history();
        bool ok = h.steps() == S.size() - 1 + added && h.position() == h.steps() && w->settings() != S.back();
        for (size_t k = 0; ok && k < added; ++k) ok = h.step(S.size() - 1 + k).control == id;
        for (size_t k = 0; k < added && S.size() - 1 + k < h.steps(); ++k) {
            RenderSettings e = h.step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(id);
        }
        const bool same = w->settings() == S.back(), shown = panel_shows(S.back());
        ok = ok && same && shown;
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} same={} shown={} id={}]", part, h.steps(), h.position(), S.size(), same,
                               shown, h.steps() ? h.step(h.steps() - 1).control : "-");
        return note(part, ok);
    };
    // Nothing was made, nothing changed
    const auto unchanged = [&](const char* part) {
        return note(part, w->history().steps() == S.size() - 1 && w->history().position() == S.size() - 1 &&
                              w->settings() == S.back() && panel_shows(S.back()));
    };
    // A slider thumb pressed where it is, moved in n steps to t and let go: true when it was held while it moved
    const auto drag_row = [&](SliderRow* r, double to_t, int n = 8) {
        const double t0 = slider_t(r->control(), r->value());
        const auto t = Clock::now();
        send(r, mouse(r, QEvent::MouseButtonPress, r->point_at(t0)));
        for (int i = 1; i <= n; ++i) {
            send(r, mouse(r, QEvent::MouseMove, r->point_at(t0 + (to_t - t0) * i / n)));
            settle(10);
        }
        const bool held = r->held() && panel.dragging();
        send(r, mouse(r, QEvent::MouseButtonRelease, r->point_at(to_t)));
        release_after(t);
        return held;
    };
    // A value typed into a slider's box and Enter
    const auto type_value = [&](SliderRow* r, const QString& text, bool enter = true) {
        const QPointF p = r->value_rect().center();
        send(r, mouse(r, QEvent::MouseButtonPress, p));
        send(r, mouse(r, QEvent::MouseButtonRelease, p));
        QLineEdit* ed = r->editor();
        if (!ed) return false;
        ed->insert(text);
        if (enter) {
            QKeyEvent down(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier), up(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
            QCoreApplication::sendEvent(ed, &down);
            QCoreApplication::sendEvent(ed, &up);
        }
        return true;
    };
    // A wheel's handle pressed at `from`, moved to `to` in n steps and let go
    const auto drag_wheel = [&](ColorWheel* wh, GradeWheel from, GradeWheel to, int n = 8) {
        const auto at_of = [&](double u) {
            const GradeWheel g{from.hue + (to.hue - from.hue) * u, from.saturation + (to.saturation - from.saturation) * u, 0};
            return handle_of(g, wh->centre(), wh->radius());
        };
        const auto t = Clock::now();
        send(wh, mouse(wh, QEvent::MouseButtonPress, at_of(0)));
        for (int i = 1; i <= n; ++i) {
            send(wh, mouse(wh, QEvent::MouseMove, at_of(double(i) / n)));
            settle(10);
        }
        const bool held = wh->dragging() && panel.dragging();
        send(wh, mouse(wh, QEvent::MouseButtonRelease, at_of(1)));
        release_after(t);
        return held;
    };
    const auto click_at = [&](QWidget* to, QPointF p) {
        send(to, mouse(to, QEvent::MouseButtonPress, p));
        send(to, mouse(to, QEvent::MouseButtonRelease, p));
    };
    // After an undo or a redo to position k
    std::string pos_why;   // what the last at_position found wrong
    const auto at_position = [&](size_t k, const std::optional<FrameTimes>& f) {
        const bool pos = w->history().position() == k, win = k < S.size() && w->settings() == S[k],
                   pan = k < S.size() && panel.settings() == S[k], shown = k < S.size() && panel_shows(S[k]),
                   frame = f && k < S.size() && f->settings == S[k];
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why = std::format("at{}:pos={}/{} win={} panel={} shown={} frame={}", k, w->history().position(), pos, win, pan, shown, frame);
        return ok;
    };
    // Ctrl+Z / Ctrl+Y in a text box are the box's own (QLineEdit accepts the shortcut override): the focus is taken off a leftover
    // editor first, as a person clicking the window would
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    const auto undo = [&](size_t to) {
        unfocus();
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        return at_position(to, release_after(t));
    };
    const auto redo = [&](size_t to) {
        unfocus();
        const auto t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        return at_position(to, release_after(t));
    };
    // Back at the end of the history after a part that undid some steps: Ctrl+Y to the end, S and ids from the history
    const auto resync = [&] {
        unfocus();
        while (w->history().position() < w->history().steps()) {
            const auto t = Clock::now();
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(t);
        }
        const History& h = w->history();
        S.resize(1);   // S[0] is the open's
        ids.clear();
        for (size_t k = 0; k < h.steps(); ++k) {
            RenderSettings e = h.step(k).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(h.step(k).control);
        }
    };
    SliderRow* contrast = panel.slider("edit_contrast");
    SliderRow* highlights = panel.slider("edit_highlights");
    SliderRow* whites = panel.slider("edit_whites");
    SliderRow* brightness = panel.slider("edit_brightness");
    // the three headers' ↺ in panel order: Basic, Color Mixer, Color Grading (plan 14c: the other nine sections have theirs too)
    std::vector<QToolButton*> resets;
    for (const char* id : {"basic", "color_mixer", "color_grading"})
        if (auto* b = qobject_cast<QToolButton*>(panel.reset_widget(id))) resets.push_back(b);
    if (!contrast || !highlights || !whites || !brightness || resets.size() != 3) {
        print_line("selftest-edit: the edit sections are not on the panel", o.report);
        w->close();
        return 1;
    }
    const History& hist = w->history();
    const double mid_grey = edit_mid_grey(TransferFunction::sRGB);

    // ---- reset (Task 4, P-N8): film, exposure, white balance and Basic changed, then the right card's Reset; first of all (the window is at
    // the open's settings); at the end undone to position 0, its steps a redo tail that the first step of the parts below drops
    why.clear();
    {
        WideButton* btn = reset_button();
        note("reset_off_without_photo", reset_off_before);
        note("reset_button", btn && btn->isEnabled() && btn->defaultAction()->iconText() == QString::fromWCharArray(tr(Str::ResetPhoto).data()) &&
                                 tr(Str::ResetPhoto, Lang::En) == L"Reset" && tr(Str::ResetPhoto, Lang::Ko) == L"초기화");
        note("reset_film_on", w->settings().has_film() && w->action(Act::WithoutFilm)->isEnabled());
        S.resize(1);
        ids.clear();
        SliderRow* exposure = panel.slider("exposure_ev");
        SliderRow* tint = panel.slider("wb_tint");
        if (!btn || !exposure || !tint) {
            note("reset_widgets", false);
        } else {
            const auto expected = [&](const RenderSettings& from) {
                RenderSettings d = app_default_settings();
                d.grain_seed = from.grain_seed;
                d.marks.leak.seed = from.marks.leak.seed;
                d.auto_exposure = from.auto_exposure;
                return d;
            };
            const auto edit_all = [&] {   // exposure, tint and Contrast moved: three steps
                drag_row(exposure, 0.7);
                stepped("reset_exposure", 1, "exposure_ev");
                drag_row(tint, 0.3);
                stepped("reset_tint", 1, "wb_tint");
                drag_row(contrast, 0.8);
                stepped("reset_contrast", 1, "edit_contrast");
            };
            edit_all();
            const RenderSettings before = w->settings();
            note("reset_edited", before.has_film() && before.exposure_ev != 0 && before.wb_custom && before.edit.contrast != 0);
            // the plain Reset: one step "reset", the first values (the photo's own grain seed and auto exposure), `\` off and not on
            // (film None), the name; Ctrl+Z the settings just before, Ctrl+Y again
            const size_t n0 = hist.steps();
            auto t = Clock::now();
            btn->click();
            release_after(t);
            stepped("reset", 1, "reset");
            note("reset_values", w->settings() == expected(before) && w->settings().grain_seed == before.grain_seed &&
                                     w->settings().auto_exposure == before.auto_exposure && !w->settings().has_film());
            note("reset_bypass_off", !w->action(Act::WithoutFilm)->isEnabled() && !w->action(Act::WithoutFilm)->isChecked());
            note("reset_name", step_label("reset", w->settings(), Vec2{}, panel.profiles()) == L"Reset" &&
                                   w->history_list()->text(n0 + 1) == L"Reset");
            note("reset_undo", undo(n0) && w->settings() == before && w->action(Act::WithoutFilm)->isEnabled());
            note("reset_redo", redo(n0 + 1) && w->settings() == expected(before));
            // from the first values: no step
            btn->click();
            settle(300);
            unchanged("reset_again_no_step");
            // the panel scrolled to its end: the button stays where it was (it is not in the panel)
            QScrollBar* bar = panel.verticalScrollBar();
            const QPoint at0 = btn->mapTo(w.get(), QPoint(0, 0));
            const QSize size0 = btn->size();
            bar->setValue(bar->maximum());
            settle(100);
            const bool scrolled = bar->maximum() > 0 && bar->value() == bar->maximum();
            note("reset_fixed", btn->mapTo(w.get(), QPoint(0, 0)) == at0 && btn->size() == size0 && btn->isVisible());
            line += std::format(" reset_scroll_max={}/{}", bar->maximum(), scrolled);
            bar->setValue(0);
            // a slider held: the press on Contrast's thumb and a move, then Reset, then the let-go: exactly one "reset" step
            edit_all();
            {
                const RenderSettings s_held = w->settings();
                const size_t n_held = hist.steps();
                const double t0 = slider_t(contrast->control(), contrast->value());
                const auto tt = Clock::now();
                send(contrast, mouse(contrast, QEvent::MouseButtonPress, contrast->point_at(t0)));
                send(contrast, mouse(contrast, QEvent::MouseMove, contrast->point_at(t0 - 0.1)));
                send(contrast, mouse(contrast, QEvent::MouseMove, contrast->point_at(t0 - 0.2)));
                settle(30);
                const bool held = contrast->held() && hist.steps() == n_held;
                btn->click();
                send(contrast, mouse(contrast, QEvent::MouseButtonRelease, contrast->point_at(t0 - 0.2)));
                release_after(tt);
                settle(200);
                size_t made = 0;
                for (size_t k = n_held; k < hist.steps(); ++k) made += hist.step(k).control == "reset";
                const size_t added = hist.steps() - n_held;
                line += std::format(" reset_held=+{}steps", added);
                note("reset_while_held", held && added == 1 && made == 1 && hist.position() == hist.steps() &&
                                             w->settings() == panel.settings() && w->settings() == expected(s_held) &&
                                             panel_shows(w->settings()) && !panel.dragging() && !contrast->held());
                unfocus();
                const auto t2 = Clock::now();
                press(Qt::Key_Z, Qt::ControlModifier);
                release_after(t2);
                note("reset_held_undo", hist.position() == n_held && w->settings() == s_held);
                resync();
            }
            // a value box open (a number typed, not committed): the box closes, the typed number is not applied, one step
            {
                const RenderSettings s_box = w->settings();   // the first values again
                auto t3 = Clock::now();
                type_value(whites, "15");
                release_after(t3);
                stepped("reset_whites", 1, "edit_whites");
                const RenderSettings s_whites = w->settings();
                const size_t n_box = hist.steps();
                t3 = Clock::now();
                note("reset_box_open", type_value(whites, "-25", /*enter=*/false) && whites->editor());
                btn->click();
                release_after(t3);
                settle(200);
                note("reset_while_box", !whites->editor() && hist.steps() == n_box + 1 && hist.step(n_box).control == "reset" &&
                                            hist.position() == hist.steps() && w->settings() == s_box && panel_shows(w->settings()));
                unfocus();
                const auto t4 = Clock::now();
                press(Qt::Key_Z, Qt::ControlModifier);
                release_after(t4);
                note("reset_box_undo", hist.position() == n_box && w->settings() == s_whites);
                resync();
            }
        }
    }
    while (hist.position() > 0) {   // back to the open's settings, the steps made a redo tail
        unfocus();
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        release_after(t);
    }
    note("reset_back_to_start", w->settings() == S[0] && panel_shows(S[0]));
    S.resize(1);
    ids.clear();
    check("reset", why.empty(), why);
    // ---- basic
    why.clear();
    note("start_dim", !resets[0]->isEnabled() && !resets[1]->isEnabled() && !resets[2]->isEnabled());
    {
        const size_t full0 = nfull();
        note("held", drag_row(contrast, 0.8));
        stepped("contrast", 1, "edit_contrast");
        const double v = w->settings().edit.contrast;
        note("contrast_moved", v > 20);
        note("contrast_name", step_label("edit_contrast", w->settings(), Vec2{}, panel.profiles()) == L"Contrast " + value_text(contrast->control(), v));
        // the mid grey of the output space holds while the rest of the picture moves (P12-R4)
        const std::optional<Full> after = next_full(full0, JobKind::Release);
        if (!load0 || !after || after->sample.size() != load0->sample.size()) {
            note("mid_grey_render", false);
        } else {
            size_t best = 0;
            double best_dev = 9;
            double moved = 0;
            for (size_t i = 0; i + 2 < load0->sample.size(); i += 3) {
                double dev = 0;
                for (int c = 0; c < 3; ++c) dev = std::max(dev, std::abs(double(load0->sample[i + size_t(c)]) - mid_grey));
                if (dev < best_dev) best_dev = dev, best = i;
                for (int c = 0; c < 3; ++c) moved += std::abs(double(after->sample[i + size_t(c)]) - double(load0->sample[i + size_t(c)]));
            }
            moved /= double(load0->sample.size());
            const double k = 1 + 1.2 * v / 100;
            double shift = 0;
            for (int c = 0; c < 3; ++c) shift = std::max(shift, std::abs(double(after->sample[best + size_t(c)]) - double(load0->sample[best + size_t(c)])));
            note("mid_grey_held", best_dev < 0.01 && shift <= std::abs(k - 1) * best_dev * 1.5 + 0.003);
            note("rest_moves", moved > 0.01);
            line += std::format(" mid_grey_dev={:.4f}/shift={:.4f}/moved={:.3f}", best_dev, shift, moved);
        }
        note("resets_on_off", resets[0]->isEnabled() && !resets[1]->isEnabled() && !resets[2]->isEnabled());
        // three keys 100 ms apart: one step, three units more
        const double h0 = w->settings().edit.highlights;
        auto t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(highlights, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("nudges", 1, "edit_highlights");
        note("nudged", w->settings().edit.highlights == h0 + 3);
        // a typed value
        t = Clock::now();
        note("typed_box", type_value(whites, "30"));
        release_after(t);
        stepped("whites", 1, "edit_whites");
        note("typed", w->settings().edit.whites == 30);
    }
    check("basic", why.empty(), why);
    // the ↺ while a slider is held (Basic is off its defaults): the press on Contrast's thumb and a move, then the ↺ is clicked,
    // then the slider let go. A real mouse cannot click another widget while a slider holds the press, so this is the odd
    // order only an event script makes: no step may be lost (the reset is there once) or made twice, the settings stay one
    // and the same everywhere, and every step undoes to exactly where it was
    why.clear();
    {
        const auto screen_of = [&](RenderSettings e) {   // plan 25c: the screen shows an entry under the switch (its own auto state stays in the History)
            e.auto_exposure = w->auto_exposure();
            return e;
        };
        const RenderSettings s_held = w->settings();
        const size_t n_held = hist.steps();
        const double t0 = slider_t(contrast->control(), contrast->value());
        const auto t = Clock::now();
        send(contrast, mouse(contrast, QEvent::MouseButtonPress, contrast->point_at(t0)));
        send(contrast, mouse(contrast, QEvent::MouseMove, contrast->point_at(t0 - 0.1)));
        send(contrast, mouse(contrast, QEvent::MouseMove, contrast->point_at(t0 - 0.2)));
        settle(30);
        const bool held = contrast->held() && hist.steps() == n_held;
        resets[0]->click();
        send(contrast, mouse(contrast, QEvent::MouseButtonRelease, contrast->point_at(t0 - 0.2)));
        release_after(t);
        settle(200);
        size_t resets_made = 0;
        for (size_t k = n_held; k < hist.steps(); ++k) resets_made += hist.step(k).control == "basic_reset";
        const size_t added = hist.steps() - n_held;
        bool sane = held && added >= 1 && added <= 2 && resets_made == 1 && hist.step(n_held).control == "basic_reset" &&
                    hist.position() == hist.steps() && w->settings() == panel.settings() && w->settings() == screen_of(hist.current()) &&
                    panel_shows(w->settings()) && !panel.dragging() && !contrast->held();
        for (size_t k = n_held + 1; sane && k < hist.steps(); ++k) sane = !(hist.step(k).settings == hist.step(k - 1).settings);
        line += std::format(" reset_held=+{}steps({})", added, added ? hist.step(hist.steps() - 1).control : "-");
        for (size_t k = hist.steps(); sane && k-- > n_held;) {   // undo to where it was, each position exact
            unfocus();
            const auto tt = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const auto f = release_after(tt);
            const RenderSettings want = k == n_held ? s_held : screen_of(hist.step(k - 1).settings);
            sane = hist.position() == k && w->settings() == want && panel.settings() == want && f && f->settings == want;
        }
        note("reset_while_held", sane);
        resync();
    }
    // the ↺ while a value box is open (a number typed, not committed): the box closes, the typed number is not applied, the
    // reset is one step (Basic is off its defaults again first: a ↺ with nothing to reset makes no step)
    {
        auto t0 = Clock::now();
        type_value(whites, "15");
        release_after(t0);
        stepped("whites_again", 1, "edit_whites");
        const RenderSettings s_box = w->settings();
        const size_t n_box = hist.steps();
        const auto t = Clock::now();
        note("box_open", type_value(whites, "-25", /*enter=*/false) && whites->editor());
        resets[0]->click();
        release_after(t);
        settle(200);
        const size_t added = hist.steps() - n_box;
        bool box_sane = !whites->editor() && added == 1 && hist.step(n_box).control == "basic_reset" &&
                        hist.position() == hist.steps() && w->settings() == panel.settings() && panel_shows(w->settings()) &&
                        w->settings().edit.basic_identity();
        line += std::format(" reset_box=+{}steps/editor={}/ctl={}/pos={}/ident={}", added, whites->editor() != nullptr, added ? hist.step(n_box).control : std::string("-"), hist.position() == hist.steps(), w->settings().edit.basic_identity());
        if (box_sane) {
            unfocus();
            const auto tt = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const auto f = release_after(tt);
            box_sane = hist.position() == n_box && w->settings() == s_box && panel.settings() == s_box && f && f->settings == s_box;
        }
        note("reset_while_box", box_sane);
        resync();
    }
    // the plain ↺: Whites typed (one step), the ↺ one step, Basic at its defaults and the ↺ dim, Ctrl+Z exact and the ↺ on,
    // Ctrl+Y again
    {
        auto t = Clock::now();
        type_value(whites, "20");
        release_after(t);
        stepped("whites2", 1, "edit_whites");
        const size_t n = hist.steps();
        t = Clock::now();
        resets[0]->click();
        release_after(t);
        stepped("reset", 1, "basic_reset");
        note("reset_values", w->settings().edit.basic_identity() && w->settings().edit.detail_identity() && !resets[0]->isEnabled());
        note("reset_name", step_label("basic_reset", w->settings(), Vec2{}, panel.profiles()) == L"Basic Reset");
        note("reset_undo", undo(n) && resets[0]->isEnabled());
        note("reset_redo", redo(n + 1) && !resets[0]->isEnabled());
    }
    check("basic_reset", why.empty(), why + (why.empty() ? "" : " " + pos_why));

    // ---- mixer
    why.clear();
    HslPanel* hsl = nullptr;
    for (QWidget* c : panel.findChildren<QWidget*>())
        if (auto* h = dynamic_cast<HslPanel*>(c); h && !hsl) hsl = h;   // the Panel's own, not the Masks panel's (plan 24 task 13)
    if (!hsl) {
        check("mixer", false, "no HslPanel");
    } else {
        SliderRow* red_hue = panel.slider("edit_hsl_red_hue");
        SliderRow* red_sat = panel.slider("edit_hsl_red_saturation");
        Segmented* tabs = hsl->tabs();
        unchanged("before_tab");
        click_at(tabs, tabs->cell(1).center());
        settle(100);
        note("tab_switched", hsl->tab() == 1 && red_sat->isVisible() && !red_hue->isVisible());
        unchanged("tab_no_step");
        click_at(tabs, tabs->cell(0).center());
        settle(100);
        note("tab_back", hsl->tab() == 0 && red_hue->isVisible());
        unchanged("tab_back_no_step");
        note("mixer_dim", !resets[1]->isEnabled());
        drag_row(red_hue, 0.8);
        stepped("hue", 1, "edit_hsl_red_hue");
        const double hue = w->settings().edit.hsl[0].hue;
        note("hue_moved", hue > 20 && w->settings().edit.hsl[0].saturation == 0);
        note("hue_name", step_label("edit_hsl_red_hue", w->settings(), Vec2{}, panel.profiles()) == L"HSL Red Hue " + value_text(red_hue->control(), hue));
        note("mixer_on", resets[1]->isEnabled());
        const size_t n = hist.steps();
        auto t = Clock::now();
        resets[1]->click();
        release_after(t);
        stepped("reset", 1, "color_mixer_reset");
        note("hue_zero", w->settings().edit.hsl_identity() && w->settings().edit.hsl[0].hue == 0 && !resets[1]->isEnabled());
        note("reset_undo", undo(n) && w->settings().edit.hsl[0].hue == hue && resets[1]->isEnabled());
        note("reset_redo", redo(n + 1) && !resets[1]->isEnabled());
        check("mixer", why.empty(), why);
    }

    // ---- grading
    why.clear();
    {
        ColorWheel* shadows = panel.color_wheel("edit_grade_shadows");
        ColorWheel* midtones = panel.color_wheel("edit_grade_midtones");
        SliderRow* shadows_lum = panel.slider("edit_grade_shadows_luminance");
        SliderRow* blending = panel.slider("edit_blending");
        if (!shadows || !midtones || !shadows_lum || !blending) {
            check("grading", false, "no wheel");
        } else {
            note("grading_dim", !resets[2]->isEnabled());
            note("held", drag_wheel(shadows, GradeWheel{200, 0.1, 0}, GradeWheel{200, 0.6, 0}));
            stepped("wheel", 1, "edit_grade_shadows");
            const GradeWheel g = w->settings().edit.grade_shadows;
            note("wheel_set", std::abs(g.hue - 200) < 8 && g.saturation > 0.4 && g.luminance == 0);
            note("wheel_name", step_label("edit_grade_shadows", w->settings(), Vec2{}, panel.profiles()) == L"Color Grading Shadows");
            drag_row(shadows_lum, 0.8);
            stepped("luminance", 1, "edit_grade_shadows_luminance");
            note("lum_set", w->settings().edit.grade_shadows.luminance > 0.2 && w->settings().edit.grade_shadows.hue == g.hue);
            drag_row(blending, 0.8);
            stepped("blending", 1, "edit_blending");
            note("blending_set", w->settings().edit.blending > 60);
            note("grading_on", resets[2]->isEnabled());
            drag_wheel(midtones, GradeWheel{30, 0.1, 0}, GradeWheel{30, 0.5, 0});
            stepped("midtones", 1, "edit_grade_midtones");
            const GradeWheel mid = w->settings().edit.grade_midtones;
            // a real double-click on Shadows: press, let-go, double-click, let-go
            const size_t n = hist.steps();
            const QPointF p = handle_of(GradeWheel{120, 0.3, 0}, shadows->centre(), shadows->radius());
            const auto t = Clock::now();
            send(shadows, mouse(shadows, QEvent::MouseButtonPress, p));
            send(shadows, mouse(shadows, QEvent::MouseButtonRelease, p));
            send(shadows, mouse(shadows, QEvent::MouseButtonDblClick, p));
            send(shadows, mouse(shadows, QEvent::MouseButtonRelease, p));
            release_after(t);
            stepped("double_click", 1, "edit_grade_shadows");
            note("one_step", hist.steps() == n + 1);
            note("wheel_reset", w->settings().edit.grade_shadows == GradeWheel{} && w->settings().edit.grade_midtones == mid &&
                                    w->settings().edit.blending == S[S.size() - 2].edit.blending);
            check("grading", why.empty(), why);
        }
    }

    // ---- point
    why.clear();
    {
        PointColorPanel* pc = panel.point_color();
        CanvasWidget* cv = w->canvas();
        RenderThread& rt = *w->renderer();
        if (!pc) {
            check("point", false, "no Point Color block");
        } else {
            const size_t n0 = w->settings().edit.points.size();
            const FrameTimes* shown = nullptr;
            for (const FrameTimes& f : seen)
                if (f.generation == w->generation() && f.kind == JobKind::Release && f.presented != Clock::time_point{}) shown = &f;
            const QSize s = cv->device_size();
            const int inset = int(std::lround(theme::kCanvasInset * cv->devicePixelRatioF()));
            std::optional<QPointF> colour, grey;   // canvas places (device px) that read a coloured and a grey pixel
            std::optional<Vec3> colour_rgb;
            for (int gy = 1; gy < 6 && shown; ++gy)
                for (int gx = 1; gx < 6; ++gx) {
                    const QPointF place(std::floor(s.width() * gx / 6.0), std::floor(s.height() * gy / 6.0));
                    const auto px = pick_pixel(w->view(), place.x(), place.y(), shown->width, shown->height, s.width(), s.height(), inset,
                                               shown->width, shown->height);
                    const auto rgb = px ? rt.pixel_at(w->generation(), shown->width, shown->height, px->x, px->y) : std::nullopt;
                    if (!rgb) continue;
                    Vec3 c = *rgb;
                    for (double& v : c) v = std::clamp(v, 0.0, 1.0);
                    if (is_pickable(c) && !colour) colour = place, colour_rgb = c;
                    if (!is_pickable(c) && !grey) grey = place;
                }
            const double dpr = cv->devicePixelRatioF();
            note("places", colour.has_value());
            if (colour) {
                pc->add_button()->click();
                note("pick_started", cv->picking() && pc->picking());
                click_at(cv, (*colour + QPointF(0.5, 0.5)) / dpr);
                const auto t = Clock::now();
                release_after(t);
                stepped("add", 1, "edit_point_add");
                note("added", cv->picking() == false && w->settings().edit.points.size() == n0 + 1 &&
                                  w->settings().edit.points.back().rgb == *colour_rgb && pc->selected() == int(n0));
                note("add_name", step_label("edit_point_add", w->settings(), Vec2{}, panel.profiles()) == L"Point Color Add");
            }
            if (grey) {   // a grey pick: no step, the note
                pc->add_button()->click();
                click_at(cv, (*grey + QPointF(0.5, 0.5)) / dpr);
                settle(100);
                unchanged("grey_no_step");
                note("grey_note", pc->note_shown() && pc->note() == Str::PointNotColored && !pc->picking());
            } else {
                note("grey_place", false);
            }
            if (colour) {   // a pick while `\` is held: refused, the note
                w->action(Act::WithoutFilm)->trigger();
                settle(150);
                pc->add_button()->click();
                click_at(cv, (*colour + QPointF(0.5, 0.5)) / dpr);
                settle(100);
                unchanged("held_no_step");
                note("dropped_note", pc->note_shown() && pc->note() == Str::PointDropped && !pc->picking() && !cv->picking());
                w->action(Act::WithoutFilm)->trigger();
                settle(150);
            }
            // Esc with a slider focused ends the pick, no step
            pc->add_button()->click();
            SliderRow* focus_row = panel.slider("edit_hsl_red_saturation");
            focus_row->setFocus();
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QWidget* target = w->focusWidget() ? w->focusWidget() : static_cast<QWidget*>(focus_row);
            QCoreApplication::sendEvent(target, &esc);
            note("esc_ends", !cv->picking() && !pc->picking() && !pc->note_shown());
            unchanged("esc_no_step");
            // the x removes the point: one step
            if (colour && w->settings().edit.points.size() == n0 + 1) {
                const QRectF x = pc->chips()->remove_rect(int(n0));
                const auto t = Clock::now();
                click_at(pc->chips(), x.center());
                release_after(t);
                stepped("remove", 1, "edit_point_remove");
                note("removed", w->settings().edit.points.size() == n0);
            }
            check("point", why.empty(), why);
        }
    }

    // ---- mixed: a film change, a Tone Curve point, Contrast, a wheel and a point, interleaved
    why.clear();
    {
        const size_t cards0 = [&] {
            std::lock_guard lk(mu);
            return card_requests;
        }();
        const EditLayer edit_before = w->settings().edit;
        QWidget* film = panel.control_widget("film");
        auto t = Clock::now();
        send(film, key(Qt::Key_Down));
        release_after(t);
        stepped("film", 1, "film");
        note("film_keeps_edit", w->settings().edit == edit_before && !w->settings().edit.identity());
        // the cards of the new film are asked for with no edit in their settings (an edit is on)
        note("cards_asked", pump_until([&] {
                 std::lock_guard lk(mu);
                 return card_requests > cards0;
             },
                                       Clock::now() + std::chrono::seconds(20)));
        {
            std::lock_guard lk(mu);
            note("cards_no_edit", card_requests > cards0 && !card_with_edit);
        }
        CurveEditor* tone = panel.curve_editor("tone_curve");
        t = Clock::now();
        click_at(tone, tone->to_widget({0.5, 0.5}));
        release_after(t);
        stepped("curve", 1, std::string(curve_control_id(false, CurveChannel::Rgb)));
        drag_row(contrast, 0.3);
        stepped("contrast2", 1, "edit_contrast");
        drag_wheel(panel.color_wheel("edit_grade_highlights"), GradeWheel{40, 0.1, 0}, GradeWheel{40, 0.6, 0});
        stepped("wheel2", 1, "edit_grade_highlights");
        t = Clock::now();
        const PointPick pick = panel.pick(Vec3{0.75, 0.35, 0.2});
        release_after(t);
        note("point_added", pick == PointPick::Added);
        stepped("point2", 1, "edit_point_add");
        check("mixed", why.empty(), why);
    }

    // ---- outside_places (R-a): the Navigator, the scopes and the export show the edit; the cards, `\` and the I overlay text do not
    why.clear();
    RenderSettings before_brightness;
    double screen_mean = 0;
    {
        before_brightness = w->settings();
        w->set_info_overlay(InfoOverlay::Info2);
        settle(200);
        const std::wstring name = w->photo().filename().wstring();
        const QSize ps = w->photo_size();
        const std::vector<std::wstring> lines_before = overlay_lines(InfoOverlay::Info2, name, ps.width(), ps.height(), w->exif());
        const NavImage nav_before = nav.value_or(NavImage{});
        const ScopeData scope_before = scope.value_or(ScopeData{});
        const size_t navs0 = navs, scopes0 = scopes, full0 = nfull();
        const auto t = Clock::now();
        note("brightness_box", type_value(brightness, "40"));
        release_after(t);
        stepped("brightness", 1, "edit_brightness");
        note("brightness_set", w->settings().edit.brightness == 40);
        pump_until([&] { return navs > navs0 && scopes > scopes0; }, Clock::now() + std::chrono::seconds(10));
        note("navigator_shows", nav && navs > navs0 && !nav_before.bgra.empty() && nav->width == nav_before.width &&
                                    std::abs(mean_of(*nav) - mean_of(nav_before)) * 255 > 3);
        note("scopes_show", scope && scopes > scopes0 && !scope_before.counts.empty() && scope->counts != scope_before.counts);
        const std::vector<std::wstring> lines_after = overlay_lines(InfoOverlay::Info2, name, ps.width(), ps.height(), w->exif());
        note("overlay_text", !lines_before.empty() && lines_before == lines_after);
        w->set_info_overlay(InfoOverlay::Off);
        // the export is the screen: this render's file (the full render read back is reused, 8-bit rounding and JPEG)
        const std::optional<Full> shown = next_full(full0, JobKind::Release);
        screen_mean = shown ? shown->mean : 0;
        const fs::path edited = export_dir / L"gui_edit_export_edited.jpg", plain = export_dir / L"gui_edit_export_plain.jpg";
        std::error_code ec;
        fs::remove(edited, ec);
        fs::remove(plain, ec);
        std::optional<ExportDone> done;
        w->on_export = [&](const ExportDone& e) { done = e; };
        w->export_to(edited, /*tiff=*/false, 95, w->settings());
        const bool first = pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(60));
        const bool first_ok = first && done->error.empty();
        const std::wstring err1 = first ? done->error : L"timeout";
        done.reset();
        w->export_to(plain, /*tiff=*/false, 95, before_brightness);
        const bool second = pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(60));
        const bool second_ok = second && done->error.empty();
        const std::wstring err2 = second ? done->error : L"timeout";
        const auto file_mean = [&](const fs::path& p) {   // WIC's read-back, as gui_export reads a file
            try {
                return read_export(p, /*tiff=*/false).mean;
            } catch (const std::exception&) {
                return -1.0;
            }
        };
        const double m_edited = first_ok ? file_mean(edited) : -1, m_plain = second_ok ? file_mean(plain) : -1;
        note("export_ok", first_ok && second_ok && m_edited >= 0 && m_plain >= 0);
        if (!first_ok || !second_ok) line += " export_error=[" + narrow(err1) + "]/[" + narrow(err2) + "]";
        note("export_is_screen", shown && std::abs(m_edited - screen_mean) * 255 <= 1.5);
        note("export_shows_edit", (m_edited - m_plain) * 255 > 3);
        line += std::format(" export_mean={:.4f}/plain={:.4f}/screen={:.4f}", m_edited, m_plain, screen_mean);
        fs::remove(edited, ec);
        fs::remove(plain, ec);
        w->on_export = {};
        settle(300);
        check("outside_places", why.empty(), why);
    }

    // ---- Ctrl+Z to the start, Ctrl+Y to the end; `\` shows the edits without the film, at the start and the end; at 100 % it is film None
    const size_t n = S.size() - 1;
    why.clear();
    note("steps", n >= 12 && hist.position() == n && hist.steps() == n);
    std::optional<NavImage> bypass_end, bypass_start;
    const auto bypass_picture = [&]() -> std::optional<NavImage> {
        w->action(Act::WithoutFilm)->trigger();
        settle(200);
        std::optional<NavImage> pic;
        w->capture_canvas([&](const NavImage& v) { pic = v; });
        pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
        w->action(Act::WithoutFilm)->trigger();
        settle(200);
        return pic;
    };
    wait_zoom_text_gone(*w);
    bypass_end = bypass_picture();
    for (size_t k = n; k-- > 0;) {
        note("undo", undo(k));
        if (!why.empty()) break;
    }
    check("undo_all", why.empty(), why);
    why.clear();
    wait_zoom_text_gone(*w);
    bypass_start = bypass_picture();
    for (size_t k = 1; k <= n; ++k) {
        note("redo", redo(k));
        if (!why.empty()) break;
    }
    check("redo_all", why.empty(), why);
    why.clear();
    {
        const HistoryList* rows = w->history_list();
        bool same = rows->rows() == n + 1 && rows->current() == n;
        const Vec2 xy = panel.photo().value_or(Vec2{});
        for (size_t k = 0; same && k < n; ++k) same = rows->text(k + 1) == step_label(ids[k], S[k + 1], xy, panel.profiles());
        note("rows", same);
        check("rows", why.empty(), why);
    }
    why.clear();
    {
        // P-N5: `\` is the same settings with film None, the edit layer included: the start's and the end's pictures differ
        const bool differ = bypass_start && bypass_end && bypass_start->width == bypass_end->width && bypass_start->bgra != bypass_end->bgra;
        note("bypass_edits", differ);
        // ... and it IS film None, at 100 % (full resolution): at the end step the `\` canvas is not the film canvas, and it is the
        // very canvas that choosing None with the same settings gives (hash and bytes); that step is undone again
        w->action(Act::ActualSize)->trigger();
        settle(300);
        const auto canvas_now = [&]() -> std::optional<NavImage> {
            wait_zoom_text_gone(*w);
            std::optional<NavImage> pic;
            w->capture_canvas([&](const NavImage& v) { pic = v; });
            pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return pic;
        };
        const RenderSettings with_film = w->settings();
        const std::optional<NavImage> film_pic = canvas_now();
        const std::optional<NavImage> peek_pic = bypass_picture();
        auto* film_box = qobject_cast<QComboBox*>(panel.control_widget("film"));
        std::optional<NavImage> none_pic;
        if (film_box && with_film.has_film()) {
            const auto t = Clock::now();
            film_box->setCurrentIndex(0);
            film_box->activated(0);
            release_after(t);
            settle(300);
            none_pic = canvas_now();
            note("none_chosen", !w->settings().has_film());
            const auto t2 = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(t2);
            settle(300);
            note("none_undone", w->settings() == with_film);
        } else {
            note("none_box", false);
        }
        note("bypass_not_film", film_pic && peek_pic && film_pic->width == peek_pic->width && film_pic->bgra != peek_pic->bgra);
        note("bypass_is_none", peek_pic && none_pic && peek_pic->width == none_pic->width && peek_pic->bgra == none_pic->bgra &&
                                   hash_of(*peek_pic) == hash_of(*none_pic));
        w->action(Act::Fit)->trigger();
        settle(200);
        line += std::format(" bypass_hash={:016x}", bypass_start ? hash_of(*bypass_start) : 0);
        check("bypass_no_edit", why.empty(), why);
    }

    // ---- carry
    why.clear();
    const RenderSettings final_settings = w->settings();
    const size_t final_pos = hist.position();
    if (two) {
        press(Qt::Key_Right);
        note("other", at(1) && loaded());
        settle(300);
        note("carried", w->settings().edit == final_settings.edit && !w->settings().edit.identity() && hist.steps() == 0);
        note("carried_shown", panel_shows(w->settings()));
        w->action(Act::CarrySettings)->trigger();   // off
        note("carry_off", !w->carry_settings());
        press(Qt::Key_Left);
        note("back", at(0) && loaded());
        settle(300);
        note("a_kept", w->settings() == final_settings && hist.position() == final_pos);
        press(Qt::Key_Right);
        note("other_again", at(1) && loaded());
        settle(300);
        note("defaults", w->settings().edit.identity() && hist.steps() == 0 && panel_shows(w->settings()));
        w->action(Act::CarrySettings)->trigger();   // on again
        note("carry_on", w->carry_settings());
        press(Qt::Key_Left);
        note("home", at(0) && loaded());
        settle(300);
        note("home_same", w->settings() == final_settings && hist.position() == final_pos);
    } else {
        note("no_second_photo", false);
    }
    check("carry", why.empty(), why);
    std::vector<RenderSettings> final_steps;
    std::vector<std::string> final_controls;
    for (size_t k = 0; k < hist.steps(); ++k) {
        final_steps.push_back(hist.step(k).settings);
        final_controls.push_back(hist.step(k).control);
    }
    const std::optional<Full> before_close = [&]() -> std::optional<Full> {   // the Load of A restored, the last one
        std::lock_guard lk(mu);
        for (size_t i = fulls.size(); i-- > 0;)
            if (fulls[i].kind == JobKind::Load) return fulls[i];
        return std::nullopt;
    }();

    // ---- restart
    why.clear();
    if (!d.empty()) {
        w->on_frame = {};
        w->close();
        note("closed", w->closed() && !w->catalog());
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*first=*/false);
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
            note("canvas", before_close && after_open && before_close->hash == after_open->hash && after_open->pixels == before_close->pixels);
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

    // ---- identity: the start's full render and the picture after undoing everything are the same bytes
    why.clear();
    {
        // the open's Load render (before any step) against the Release made when the history was undone to its start
        bool ok = load0.has_value();
        std::optional<Full> back;
        {
            std::lock_guard lk(mu);
            (void)back;
        }
        // A fresh undo to 0 on this window: steps are in history (restart) or not; undo all the way and read the Release
        while (w->history().position() > 0) {
            const auto t = Clock::now();
            const size_t at_full = nfull();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(t);
            if (w->history().position() == 0) back = next_full(at_full, JobKind::Release);
        }
        ok = ok && back && back->hash == load0->hash && back->pixels == load0->pixels && w->settings() == S[0];
        note("identity_hash", ok);
        line += std::format(" identity_hash={:016x}", load0 ? load0->hash : 0);
        check("identity", why.empty(), why);
    }
    why.clear();
    note("close", [&] {
        w->on_frame = {};
        w->close();
        return w->closed();
    }());
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before && why.empty(), why);
    check("steps", n >= 12, std::to_string(n));
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
