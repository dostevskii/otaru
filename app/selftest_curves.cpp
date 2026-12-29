#include <QAction>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/curve_editor.hpp"
#include "app/edits.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/widgets.hpp"
#include "engine/curves.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

bool close_to(Vec2 a, Vec2 b, double e = 1e-6) { return std::abs(a[0] - b[0]) < e && std::abs(a[1] - b[1]) < e; }

}  // namespace

// --selftest-curves <photo> [<photo2>] --data-dir <d> (plan 11 task 5: P11-R6, P11-R2; the owner's "undo is the most
// important feature"): the app as in normal use over a test catalog, Qt events sent to the real curve editors. For the
// Tone Curve and then the Scene Curve (the RGB tab unless said), each gesture checks the step it makes and the settings
// (S[k]: the window's settings after step k, S[0] the open's):
// - add: a press on the identity curve at x 0.5 and its let-go: one step, "Tone Curve" / "Scene Curve" (control id
//   tone_curve_rgb), three points, the curve itself unchanged;
// - drag: the point pressed and moved in ten moves: no step while it moves, a Drag frame shows each move's curve (the
//   frame's settings equal the window's), the let-go makes one step and a Release frame with the same settings;
// - out: the point dragged 0.3 below the plot: removed, one step; end: the white point dragged to (1.5, -0.5) is kept and
//   clamped (one step, two points), then back to (1, 1) (one step); double: a point made (one step), a double-click on
//   it removes it (one step), a double-click on an end changes nothing;
// - region: the Parametric mode (no step); Highlights' thumb dragged: one step; its Up key three times 100 ms apart: one
//   step (merged), three amounts more; split: the midtone handle dragged: one step, the split moved;
// - red: back to Point, the R tab (no step), a point added: one step "Tone Curve Red" (tone_curve_red) and in Korean the
//   name's words; reset: the ↺ button: one step, R is the identity and RGB keeps what it had;
// - then Ctrl+Z to the start: after each, the history position, the window's settings and the Release frame's equal S[k]
//   and the panel shows them (shows(), both editors' curves); Ctrl+Y to the end the same; the History rows' texts are
//   step_label of each step, and the red step's is "Tone Curve Red";
// - backdrops: the tone plot holds a histogram that is not empty, the scene plot a distribution (made once the section
//   was pressed in) that is not empty and moves when the scene curve does;
// - extremes: the plots driven to the corners (ends, interior points past the removal margin, splits, region sliders at
//   both ends of their tracks, 40 more presses): both curves pass check_curves and the record on disk reads;
// - wb_rows (Task 9b): once open, the as-shot light is finite, both WB rows are on and Temperature shows what a History
//   step names (the CC0 folder's first photo is the iPhone DNG, whose matrix LibRaw's table lacks; the visit's is the A7M4);
// - visit: the other photo (a right key, its WB rows as wb_rows) and back: the settings as left; restart: the window
//   closed and a new one on the same catalog: its settings, steps and position are the same, the curves shown by the editors;
// - config: the user's app.json, edits\, thumbs, catalogs, and the photos' folder untouched.
// Exit 0 when every check passes, else 1. The line names a failed part.
int selftest_curves(const Options& o) {
    if (o.data_dir.empty() || o.photos.empty()) {
        print_line("selftest-curves: usage error: --selftest-curves <photo> [<photo2>] --data-dir <d>", o.report);
        return 1;
    }
    const fs::path d = normal_path(o.data_dir);
    std::vector<fs::path> photos = o.photos;
    if (photos.size() == 1) {   // a second photo from the same folder, for the visit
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
    const auto deadline = Clock::now() + std::chrono::seconds(170);
    std::string line = "selftest-curves:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;   // declared before the windows: their hook writes it
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // the Scene Curve is a film row (film None opens the app now)
        if (!n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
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
    // A Drag frame of this photo, job posted at or after t, drawn with exactly the settings s
    const auto drag_frame_of = [&](Clock::time_point t, const RenderSettings& s) {
        const uint64_t g = w->generation();
        return pump_until(
            [&] {
                return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) {
                    return f.generation == g && f.kind == JobKind::Drag && f.event >= t && f.settings == s;
                });
            },
            Clock::now() + std::chrono::seconds(8));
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
    const auto editor = [&](bool scene) { return w->adjustments().curve_editor(scene ? "scene_curve" : "tone_curve"); };
    const auto curves_of = [&](const RenderSettings& s, bool scene) -> const CurveSet& {
        return scene ? s.scene_curve : s.tone_curve;
    };
    // Panel::shows: every row, the two WB rows and both curve editors included
    const auto panel_shows = [&](const RenderSettings& s) { return w->adjustments().shows(s); };
    // Task 9b: the photo's as-shot light reached the panel finite, both WB rows are on, and the Temperature row shows the
    // value a History step of these settings names (step_label)
    const auto wb_shown = [&] {
        const Panel& p = w->adjustments();
        const std::optional<Vec2> xy = p.photo();
        const Control& c = *find_control("wb_temperature_k");
        const SliderRow* k = p.slider(c.id);
        return xy && std::isfinite((*xy)[0]) && std::isfinite((*xy)[1]) && k->isEnabled() &&
               p.slider("wb_tint")->isEnabled() && std::isfinite(k->value()) && p.shows(w->settings()) &&
               step_label(c.id, w->settings(), *xy, p.profiles()).ends_with(value_text(c, k->value()));
    };
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };

    const std::string up = start(/*first=*/true);
    if (!up.empty()) {
        print_line("selftest-curves: " + up, o.report);
        w.reset();
        return 1;
    }
    w->open_files(photos);
    if (w->source().photos.empty() || !loaded()) {
        print_line("selftest-curves: the photo did not open", o.report);
        w->close();
        return 2;
    }
    const PhotoRef A = w->source().photos[0];
    const bool visit = w->source().photos.size() >= 2;
    check("wb_rows", wb_shown());

    std::vector<RenderSettings> S{w->settings()};   // S[k]: the settings after step k
    std::vector<std::string> ids;                   // the step's control id
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    // After a gesture: the history grew by `added` steps (all with this id), S and ids follow, the window's settings are the
    // newest S, and the editor shows them
    const auto stepped = [&](const char* part, size_t added, const std::string& id) {
        const History& h = w->history();
        bool ok = h.steps() == S.size() - 1 + added && h.position() == h.steps() && w->settings() != S.back();
        for (size_t k = 0; ok && k < added; ++k)
            ok = h.step(S.size() - 1 + k).control == id;
        for (size_t k = 0; k < added; ++k) {
            RenderSettings e = h.step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(id);
        }
        const bool same = w->settings() == S.back(), shown = panel_shows(S.back());
        ok = ok && same && shown;
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} same={} shown={} panel={} tone={} scene={}]", part, h.steps(), h.position(), S.size(), same, shown, w->adjustments().settings() == S.back(), editor(false)->curves() == S.back().tone_curve, editor(true)->curves() == S.back().scene_curve);
        return note(part, ok);
    };
    // The same, but nothing was made
    const auto unchanged = [&](const char* part) {
        return note(part, w->history().steps() == S.size() - 1 && w->history().position() == S.size() - 1 &&
                              w->settings() == S.back());
    };
    const auto click = [&](CurveEditor* e, Vec2 u) {   // a press and its let-go on the plot at u (unit square)
        send(e, mouse(e, QEvent::MouseButtonPress, e->to_widget(u)));
        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget(u)));
    };
    // A drag from `from` through n moves to `to`; the checks are noted under `part`
    const auto drag = [&](CurveEditor* e, Vec2 from, Vec2 to, const char* part, int n = 10) {
        const size_t pos = w->history().position();
        const auto t = Clock::now();
        send(e, mouse(e, QEvent::MouseButtonPress, e->to_widget(from)));
        for (int i = 1; i <= n; ++i) {
            const Vec2 u{from[0] + (to[0] - from[0]) * i / n, from[1] + (to[1] - from[1]) * i / n};
            send(e, mouse(e, QEvent::MouseMove, e->to_widget(u)));
            settle(12);
        }
        const bool moved = w->settings() != S.back();
        const bool preview = drag_frame_of(t, w->settings());
        const bool held = w->history().position() == pos && e->dragging() && w->adjustments().dragging();
        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget(to)));
        const std::optional<FrameTimes> rel = release_after(t);
        note(part, moved && preview && held && !e->dragging() && rel && rel->settings == w->settings());
    };

    // ---- the two sections
    for (const bool scene : {false, true}) {
        CurveEditor* e = editor(scene);
        const std::string rgb = std::string(curve_control_id(scene, CurveChannel::Rgb));
        const std::wstring title = std::wstring(tr(scene ? Str::SecSceneCurve : Str::SecToneCurve));
        const std::string tag = scene ? "scene_" : "tone_";
        why.clear();
        w->adjustments().ensureWidgetVisible(e);
        if (scene) {   // review I1: a tab click alone makes no preview and no backdrop; the first press does, on the AE thread
            why.clear();
            for (const int tab : {1, 0}) {
                send(e, mouse(e, QEvent::MouseButtonPress, e->tab_rect(tab).center()));
                send(e, mouse(e, QEvent::MouseButtonRelease, e->tab_rect(tab).center()));
            }
            settle(300);
            note("tab_only", !w->ae_preview() && e->backdrop().empty() && w->loader()->ae_previews() == 0);
            check("scene_idle", why.empty(), why);
        }
        why.clear();
        // add
        auto t = Clock::now();
        const RenderSettings before = w->settings();
        click(e, {0.5, 0.5});
        release_after(t);
        stepped("step", 1, rgb);
        note("points", curves_of(w->settings(), scene).rgb.points.size() == 3 &&
                           close_to(curves_of(w->settings(), scene).rgb.points[1], {0.5, 0.5}) &&
                           evaluate(curves_of(w->settings(), scene).rgb, 0.3) == evaluate(curves_of(before, scene).rgb, 0.3));
        note("name", step_label(rgb, w->settings(), Vec2{}, w->adjustments().profiles()) == title);
        if (scene) {   // the loader's AE thread made the preview (nothing on the UI thread), and the plot shows it
            note("preview", pump_until([&] { return w->ae_preview() != nullptr && !e->backdrop().empty(); },
                                       Clock::now() + std::chrono::seconds(8)) &&
                                w->loader()->ae_previews() == 1);
        }
        check(tag + "add", why.empty(), why);
        // drag
        why.clear();
        drag(e, {0.5, 0.5}, {0.5, 0.7}, "drag");
        stepped("step", 1, rgb);
        note("moved", close_to(curves_of(w->settings(), scene).rgb.points[1], {0.5, 0.7}));
        check(tag + "drag", why.empty(), why);
        // out
        why.clear();
        drag(e, {0.5, 0.7}, {0.5, -0.3}, "drag");
        stepped("step", 1, rgb);
        note("removed", curves_of(w->settings(), scene).rgb.points.size() == 2);
        check(tag + "out", why.empty(), why);
        // end
        why.clear();
        drag(e, {1, 1}, {1.5, -0.5}, "drag");
        stepped("step", 1, rgb);
        note("kept", curves_of(w->settings(), scene).rgb.points.size() == 2 &&
                         close_to(curves_of(w->settings(), scene).rgb.points[1], {1, 0}));
        drag(e, {1, 0}, {1, 1}, "back");
        stepped("step2", 1, rgb);
        note("back", curves_of(w->settings(), scene).rgb.identity());
        check(tag + "end", why.empty(), why);
        // double
        why.clear();
        t = Clock::now();
        click(e, {0.3, 0.3});
        release_after(t);
        stepped("made", 1, rgb);
        t = Clock::now();
        send(e, mouse(e, QEvent::MouseButtonPress, e->to_widget({0.3, 0.3})));
        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget({0.3, 0.3})));
        send(e, mouse(e, QEvent::MouseButtonDblClick, e->to_widget({0.3, 0.3})));
        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget({0.3, 0.3})));
        release_after(t);
        stepped("removed", 1, rgb);
        note("two", curves_of(w->settings(), scene).rgb.points.size() == 2);
        send(e, mouse(e, QEvent::MouseButtonDblClick, e->to_widget({1, 1})));
        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget({1, 1})));
        settle(200);
        unchanged("end_kept");
        check(tag + "double", why.empty(), why);
        // region, split
        why.clear();
        e->set_parametric(true);
        settle(50);
        unchanged("mode_no_step");
        SliderRow* hl = e->region_slider(0);
        {
            const size_t pos = w->history().position();
            t = Clock::now();
            send(hl, mouse(hl, QEvent::MouseButtonPress, hl->point_at(0.5)));
            for (int i = 1; i <= 6; ++i) {
                send(hl, mouse(hl, QEvent::MouseMove, hl->point_at(0.5 - 0.05 * i)));
                settle(12);
            }
            const bool held = w->history().position() == pos && w->adjustments().dragging();
            send(hl, mouse(hl, QEvent::MouseButtonRelease, hl->point_at(0.2)));
            release_after(t);
            note("region_held", held);
        }
        stepped("region", 1, rgb);
        const double amount = curves_of(w->settings(), scene).rgb.parametric.highlights;
        note("amount", amount < 0 && amount >= -100);
        t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(hl, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("keys", 1, rgb);
        note("keys_moved", curves_of(w->settings(), scene).rgb.parametric.highlights == amount + 3);
        check(tag + "region", why.empty(), why);
        why.clear();
        t = Clock::now();
        {
            const QPointF h = e->split_handle(1);
            const Vec2 from = e->to_unit({h.x(), h.y() - 3});
            drag(e, from, {0.62, from[1]}, "drag");
        }
        stepped("split", 1, rgb);
        const double split = curves_of(w->settings(), scene).rgb.parametric.midtone_split;
        note("moved", split > 0.55 && split < 0.7);
        check(tag + "split", why.empty(), why);
        // red
        why.clear();
        e->set_parametric(false);
        send(e, mouse(e, QEvent::MouseButtonPress, e->tab_rect(2).center()));
        send(e, mouse(e, QEvent::MouseButtonRelease, e->tab_rect(2).center()));
        note("tab", e->channel() == CurveChannel::Red);
        unchanged("tab_no_step");
        t = Clock::now();
        click(e, {0.5, 0.5});
        release_after(t);
        const std::string red = std::string(curve_control_id(scene, CurveChannel::Red));
        stepped("step", 1, red);
        note("red_point", curves_of(w->settings(), scene).red.points.size() == 3 &&
                              curves_of(w->settings(), scene).blue.identity());
        note("name", step_label(red, w->settings(), Vec2{}, w->adjustments().profiles()) == title + L" Red");
        check(tag + "red", why.empty(), why);
        // reset
        why.clear();
        const ChannelCurve rgb_before = curves_of(w->settings(), scene).rgb;
        t = Clock::now();
        static_cast<QToolButton*>(e->reset_button())->click();
        release_after(t);
        stepped("step", 1, red);
        note("identity", curves_of(w->settings(), scene).red.identity() &&
                             curves_of(w->settings(), scene).rgb == rgb_before);
        // plan 14c (P14c-R8): the section's own ↺ (left of the channel's) is on after the edits and puts the whole curve set back, one step "<section>_reset"
        QWidget* section = w->adjustments().reset_widget(scene ? "scene_curve" : "tone_curve");
        note("section_on", section && section->isEnabled());
        t = Clock::now();
        if (section) static_cast<QToolButton*>(section)->click();
        release_after(t);
        stepped("section", 1, scene ? "scene_curve_reset" : "tone_curve_reset");
        note("section_identity", curves_of(w->settings(), scene) == CurveSet{} && !section->isEnabled());
        e->set_channel(CurveChannel::Rgb);
        check(tag + "reset", why.empty(), why);
    }

    // ---- undo to the start, redo to the end
    const size_t n = S.size() - 1;
    why.clear();
    note("steps", n == 26 && w->history().position() == n);
    for (size_t k = n; k-- > 0;) {
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        note("undo", w->history().position() == k && w->settings() == S[k] && w->adjustments().settings() == S[k] &&
                         panel_shows(S[k]) && f && f->settings == S[k]);
        if (!why.empty()) break;
    }
    check("undo_all", why.empty(), why);
    why.clear();
    for (size_t k = 1; k <= n; ++k) {
        const auto t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        note("redo", w->history().position() == k && w->settings() == S[k] && w->adjustments().settings() == S[k] &&
                         panel_shows(S[k]) && f && f->settings == S[k]);
        if (!why.empty()) break;
    }
    check("redo_all", why.empty(), why);
    why.clear();
    {
        const HistoryList* rows = w->history_list();
        const Vec2 xy = w->adjustments().photo().value_or(Vec2{});
        bool same = rows->rows() == n + 1 && rows->current() == n;
        for (size_t k = 0; same && k < n; ++k)
            same = rows->text(k + 1) == step_label(ids[k], S[k + 1], xy, w->adjustments().profiles());
        note("rows", same);
        note("red_row", rows->text(11) == L"Tone Curve Red" && rows->text(24) == L"Scene Curve Red");
        // the same step ids in Korean
        set_language(Lang::Ko);
        note("ko", step_label("tone_curve_red", S[11], xy, w->adjustments().profiles()) == L"톤 곡선 빨강" &&
                       step_label("scene_curve_rgb", S[1], xy, w->adjustments().profiles()) == L"장면 곡선");
        set_language(Lang::En);
        check("rows", why.empty(), why);
    }

    // ---- the backdrops
    why.clear();
    {
        const CurveEditor* tone = editor(false);
        const CurveEditor* scene = editor(true);
        const auto filled = [](const CurveEditor* e) {
            return e->backdrop().size() >= 2 &&
                   std::any_of(e->backdrop().begin(), e->backdrop().end(), [](float v) { return v > 0.05f; });
        };
        note("tone", pump_until([&] { return filled(tone); }, Clock::now() + std::chrono::seconds(8)));
        note("scene", filled(scene));
        const std::vector<float> before = scene->backdrop();
        CurveEditor* se = editor(true);
        se->set_channel(CurveChannel::Rgb);
        click(se, {0.5, 0.5});   // (a press on the plot: a point more, then the scene curve lifted a stop by dragging it)
        drag(se, {0.5, 0.5}, {0.5, 0.75}, "lift");
        settle(100);
        note("scene_moves", scene->backdrop() != before);
        check("backdrops", why.empty(), why);
    }
    // ---- extremes
    why.clear();
    {
        for (const bool scene : {false, true}) {
            CurveEditor* e = editor(scene);
            e->set_channel(CurveChannel::Rgb);
            e->set_parametric(false);
            const std::vector<Vec2> corners = {{0, 0}, {1, 1}, {0, 1}, {1, 0}};
            for (int round = 0; round < 3; ++round) {
                for (const Vec2 c : corners) {   // an end to each corner and past it (x moves, never the point's gaps)
                    const Vec2 outs = {c[0] ? 1.6 : -0.6, c[1] ? 1.6 : -0.6};
                    for (size_t i : {size_t(0), e->curves().rgb.points.size() - 1}) {
                        const Vec2 p = e->curves().rgb.points[i];
                        send(e, mouse(e, QEvent::MouseButtonPress, e->to_widget(p)));
                        send(e, mouse(e, QEvent::MouseMove, e->to_widget(outs)));
                        send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget(outs)));
                    }
                }
                for (int k = 1; k <= 40; ++k) {   // presses along the curve, then every interior point to a neighbour
                    const double x = k / 41.0;
                    click(e, {x, evaluate_points(e->curves().rgb.points, x)});
                }
                for (size_t i = 1; i + 1 < e->curves().rgb.points.size(); ++i) {
                    const Vec2 p = e->curves().rgb.points[i], q = e->curves().rgb.points[i - 1];
                    send(e, mouse(e, QEvent::MouseButtonPress, e->to_widget(p)));
                    send(e, mouse(e, QEvent::MouseMove, e->to_widget({q[0], q[1]})));
                    send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget(q)));
                }
            }
            e->set_parametric(true);
            for (int k = 0; k < 3; ++k) {   // each split handle far left, then far right
                for (const double x : {-1.0, 2.0}) {
                    const QPointF h = e->split_handle(k);
                    send(e, mouse(e, QEvent::MouseButtonPress, QPointF(h.x(), h.y() - 3)));
                    send(e, mouse(e, QEvent::MouseMove, e->to_widget({x, 0})));
                    send(e, mouse(e, QEvent::MouseButtonRelease, e->to_widget({x, 0})));
                }
            }
            for (int r = 0; r < 4; ++r) {   // each region slider to both ends of its track and past
                SliderRow* s = e->region_slider(r);
                for (const double t : {-0.5, 1.5}) {
                    send(s, mouse(s, QEvent::MouseButtonPress, s->point_at(0.5)));
                    send(s, mouse(s, QEvent::MouseMove, s->point_at(t)));
                    send(s, mouse(s, QEvent::MouseButtonRelease, s->point_at(t)));
                }
            }
            e->set_parametric(false);
        }
        settle(300);
        const RenderSettings s = w->settings();
        bool ok = true;
        try {
            check_curves(s.scene_curve, "scene_curve");
            check_curves(s.tone_curve, "tone_curve");
        } catch (const std::exception& ex) {
            ok = false;
            why += std::string("check_curves: ") + ex.what();
        }
        if (EditStore* store = w->edits()) {   // the record on disk reads back, whatever the pointer did
            store->flush();
            try {
                const std::optional<PhotoRecord> r = EditStore(d / L"edits").load(A);
                note("record", r && r->steps.size() == w->history().steps() && r->position == w->history().position());
            } catch (const RecordError& ex) {
                note("record", false);
                why += std::string(" ") + ex.what();
            }
        }
        check("extremes", ok && why.empty(), why);
    }
    const RenderSettings final_settings = w->settings();
    const History& hist = w->history();
    std::vector<RenderSettings> final_steps;
    std::vector<std::string> final_controls;
    for (size_t k = 0; k < hist.steps(); ++k) {
        final_steps.push_back(hist.step(k).settings);
        final_controls.push_back(hist.step(k).control);
    }
    const size_t final_pos = hist.position();

    // ---- visit
    why.clear();
    if (visit) {
        press(Qt::Key_Right);
        note("other", at(1) && loaded());
        note("other_wb", wb_shown());
        settle(300);
        press(Qt::Key_Left);
        note("back", at(0) && loaded());
        settle(300);
        note("same", w->settings() == final_settings && w->history().position() == final_pos &&
                         panel_shows(final_settings));
    } else {
        note("no_second_photo", false);
    }
    check("visit", why.empty(), why);

    // ---- restart
    why.clear();
    {
        w->on_frame = {};
        w->close();
        note("closed", w->closed() && !w->catalog());
        const std::string again = start(/*first=*/false);
        note("start", again.empty());
        if (again.empty()) {
            w->open_files(photos);
            note("opened", at(0) && loaded());
            const History& h2 = w->history();
            bool same = h2.steps() == final_steps.size() && h2.position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = h2.step(k).settings == final_steps[k] && h2.step(k).control == final_controls[k];
            note("history", same);
            note("settings", w->settings() == final_settings && panel_shows(final_settings));
            note("editors", editor(false)->curves() == final_settings.tone_curve &&
                                editor(true)->curves() == final_settings.scene_curve);
            // Ctrl+Z once more still works on the restored history
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            RenderSettings back = final_steps[final_pos - 2];
            back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
            note("undo_after", w->history().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
        }
        check("restart", why.empty(), why);
    }
    why.clear();
    note("close", [&] {
        w->on_frame = {};
        w->close();
        return w->closed();
    }());
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before && why.empty(), why);
    check("steps26", n == 26);   // 13 steps a plot: the section ↺ is one more
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
