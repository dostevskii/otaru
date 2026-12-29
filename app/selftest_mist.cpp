#include <QCursor>
#include <QGuiApplication>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "engine/mist.hpp"
#include "engine/pipeline.hpp"

namespace otaru::app {

// --selftest-mist <photo> (P8-R31, owner feedback 13-3, 13-4): the app as in normal use, shown without activation over
// the screen's work area, a RealMouseGuard on it (ignored: the real cursor's events dropped, not a check). Once the
// photo's film render (Load) is on screen, a test thread posts Qt events to the panel's widgets and the canvas (drive).
// A 5 ms precise QTimer on the UI thread stamps its ticks from before the first type change.
// - base: a press and let-go on the mist_active check box (Black Pro-Mist on); its Release frame (mist on, that type).
// - switch: three Down keys on the mist_family box 80 ms apart (Pro-Mist, Glimmerglass, CineBloom). ui_gap_ms: the
//   longest time between two ticks from the first key to the CineBloom Release frame's present. full_types: the types
//   of the Release frames shown from the first key until 300 ms after that frame. switch_ms: the last key -> that
//   frame's present; release_ms: its rendered - start. busy: at the first Drag frame of the last key the override
//   cursor is Qt::BusyCursor and the info line's change reads InfoPreparingMist · CineBloom; at the CineBloom Release
//   frame there is no override cursor, the state reads Developed and there is no change.
// - zoom: one Up key (Glimmerglass); once its first Drag frame is shown, at kReleaseDelay + 50 ms after the key (its
//   Release is running by then, pre-flight 3 F40), a press and let-go on the canvas centre (no move). wait_busy: right
//   after the let-go the override cursor is Qt::BusyCursor and the change reads InfoPreparingMist · Glimmerglass; at
//   the Glimmerglass Release frame there is no override cursor and no change. zoom_ms (a record): the let-go -> the
//   first View frame posted after it presented, 100 % then; zoom_waited: that View frame came after the Glimmerglass
//   Release frame (the click waited for the full render); zoom_release_ms: that Release's rendered - start; up_drag_ms
//   (the Up key's Drag frame, presented - start), click_at_ms (the key -> the let-go), release_at_ms (the key -> that
//   Release's start).
// - back (P8-R31 A, a record): 300 ms later one Down key (CineBloom again, the type before Glimmerglass). back_ms: the
//   key -> its CineBloom Release frame presented; back_release_ms: that frame's rendered - start (the cost of a type
//   whose full-size spectra are no longer kept).
// - minimise (final fix 2, M1): 300 ms later one Up key (Glimmerglass), and at once the window is minimised as the
//   taskbar does it (show_minimised: never activated): its View runs before the Release, due kReleaseDelay after the
//   key, so that Release presents nothing. (A Release already running when the window is minimised still presents:
//   the canvas is a child window whose swapchain keeps its extent, and the minimised View runs after it.) Once the
//   frame log holds that Release, the override cursor goes within 1 s while still minimised (RenderEvents::unshown,
//   else WRONG(busy_while_minimised)); then the window is restored. At the first View frame after the restore there is
//   no override cursor, the state reads Developed and there is no change (no InfoPreparingMist piece).
//   WRONG(not_busy): the cursor was not busy at the minimise; WRONG(release_presented): that Release was presented all
//   the same (the step tested nothing).
// - kernel_ms (a record): on this thread, mist_kernel of CineBloom's full-size key (the CineBloom frame's size,
//   pixel_size_um(35, W, H), default mist settings with family cinebloom, active), the CPU part of release_ms.
// - memory: device_peak_mib (the highest sum of live Device buffers, inside jobs too) and budget_usage_mib
//   (RenderThread::GpuStats), peak_working_set_mib.
// - narrow (a record): change_drawn, the busy change drawn on the info line at the work area's width; at 1100 x 700 the
//   same sentence set again: narrow_change (12.6's drop order leaves the change off first).
// Exit 0 when busy, full_types is cinebloom alone, wait_busy, the back frame came, minimise, ui_gap_ms <= 100 and
// device_peak_mib <= 9216 (P8-R31 revised: a 33 MP photo's full-size CineBloom leaves 3 GiB of a 12 GiB card to other
// programs, no paging); 2 when the photo cannot be loaded; else 1.
int selftest_mist(const Options& o) {
    const auto deadline = Clock::now() + std::chrono::seconds(110);
    constexpr auto kWait = std::chrono::seconds(40);   // one full render, its kernel included (a 33 MP CineBloom)
    constexpr auto kSecond = std::chrono::seconds(1);  // a queued event's way to the UI thread, with room
    struct Seen {   // a frame of the current photo as on_frame saw it
        FrameTimes f;
        bool busy_cursor = false, any_cursor = false;   // QGuiApplication::overrideCursor() then
        InfoSentence s;                                 // the info line's sentence then
        bool zoomed = false;                            // view().one_to_one then
    };
    // What the window's callbacks write: declared first, so they outlive the window.
    std::vector<Seen> seen;
    std::vector<Clock::time_point> ticks;
    std::wstring error;
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // the Mist section is a film section (film None opens the app now)
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-mist: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    RealMouseGuard guard(&w);
    const auto cursor = [] {   // (busy, any)
        const QCursor* c = QGuiApplication::overrideCursor();
        return std::pair{c && c->shape() == Qt::BusyCursor, c != nullptr};
    };
    w.on_frame = [&](const FrameTimes& f) {
        if (f.generation != w.generation()) return;
        const auto [busy, any] = cursor();
        seen.push_back({f, busy, any, w.info_line()->sentence(), w.view().one_to_one});
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    w.show();
    cover_work_area(w);
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    w.open_photo(o.photo);
    const auto loaded = [&] {
        return std::ranges::any_of(seen, [](const Seen& s) { return s.f.kind == JobKind::Load; });
    };
    if (!ready || !pump_until([&] { return loaded() || !error.empty(); }, deadline)) {
        print_line(!error.empty() ? "selftest-mist: load error: " + narrow(error)
                                  : "selftest-mist: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }

    // The first frame from `from` on that pred takes, once shown (a copy: seen grows); nullopt at the wait's end.
    const auto wait_for = [&](size_t from, auto pred) -> std::optional<Seen> {
        const auto find = [&]() -> const Seen* {
            for (size_t i = from; i < seen.size(); ++i)
                if (pred(seen[i])) return &seen[i];
            return nullptr;
        };
        pump_until([&] { return find() != nullptr; }, std::min(deadline, Clock::now() + kWait));
        const Seen* s = find();
        return s ? std::optional<Seen>(*s) : std::nullopt;
    };
    const auto full_of = [](const char* type, Clock::time_point after) {   // a Release frame of that type, mist on
        return [type, after](const Seen& s) {
            return s.f.kind == JobKind::Release && s.f.event >= after && s.f.settings.mist.active &&
                   s.f.settings.mist.family == type;
        };
    };
    const auto preparing = [](Str type) {
        return std::wstring(tr(Str::InfoPreparingMist)) + L" \u00B7 " + std::wstring(tr(type));
    };
    // At the type's Release frame: no override cursor, Developed, no change.
    const auto ended = [](const Seen& s) {
        return !s.any_cursor && s.s.state == tr(Str::InfoDeveloped) && s.s.change.empty();
    };
    Panel& panel = w.adjustments();
    QWidget* active = panel.control_widget("mist_active");
    QWidget* family = panel.control_widget("mist_family");
    panel.ensureWidgetVisible(family);
    CanvasWidget* canvas = w.canvas();
    std::vector<Clock::time_point> st;
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QObject::connect(&tick, &QTimer::timeout, [&ticks] { ticks.push_back(Clock::now()); });
    tick.start(5);

    // base: Black Pro-Mist on (P9-R25: the Mist header's switch, pressed on its capsule's middle).
    const QPointF on(theme::kSwitchWidth / 2, active->height() / 2.0);
    drive({{active, mouse(active, QEvent::MouseButtonPress, on)}, {active, mouse(active, QEvent::MouseButtonRelease, on), 8}},
          deadline, &st);
    const bool base = wait_for(0, full_of("black_pro_mist", st.front())).has_value();
    settle(300);

    // switch: Pro-Mist, Glimmerglass, CineBloom.
    size_t mark = seen.size();
    drive({{family, key(Qt::Key_Down), 0}, {family, key(Qt::Key_Down), 80}, {family, key(Qt::Key_Down), 80}}, deadline,
          &st);
    const Clock::time_point first_key = st.front(), last_key = st.back();
    const std::optional<Seen> cine = wait_for(mark, full_of("cinebloom", last_key));
    settle(300);
    std::string full_types;
    for (size_t i = mark; i < seen.size(); ++i)
        if (seen[i].f.kind == JobKind::Release && seen[i].f.event >= first_key)
            full_types += (full_types.empty() ? "" : ",") + seen[i].f.settings.mist.family;
    double ui_gap = -1;
    if (cine)
        for (size_t i = 1; i < ticks.size(); ++i)
            if (ticks[i] > first_key && ticks[i - 1] < cine->f.presented)
                ui_gap = std::max(ui_gap, ms_of(std::min(ticks[i], cine->f.presented) - std::max(ticks[i - 1], first_key)));
    const std::optional<Seen> busy_frame =
        wait_for(mark, [&](const Seen& s) { return s.f.kind == JobKind::Drag && s.f.event >= last_key; });
    std::string busy = "ok";
    if (!busy_frame) busy = "WRONG(no_drag_frame)";
    else if (!busy_frame->busy_cursor) busy = "WRONG(cursor)";
    else if (busy_frame->s.change != preparing(Str::MistCineBloom)) busy = "WRONG(text)";
    else if (!cine) busy = "WRONG(no_full_frame)";
    else if (!ended(*cine)) busy = cine->any_cursor ? "WRONG(cursor_after)" : "WRONG(text_after)";

    // zoom: Glimmerglass, then a click while its Release runs.
    mark = seen.size();
    drive({{family, key(Qt::Key_Up), 0}}, deadline, &st);
    const Clock::time_point up = st.front();
    const std::optional<Seen> up_drag =
        wait_for(mark, [&](const Seen& s) { return s.f.kind == JobKind::Drag && s.f.event >= up; });
    const bool drag_seen = up_drag.has_value();
    pump_until([] { return false; }, std::min(deadline, up + kReleaseDelay + std::chrono::milliseconds(50)));
    const QPointF centre(canvas->width() / 2.0, canvas->height() / 2.0);
    drive({{canvas, mouse(canvas, QEvent::MouseButtonPress, centre)},
           {canvas, mouse(canvas, QEvent::MouseButtonRelease, centre), 0}},
          deadline, &st);
    const bool busy_at_click = cursor().first && w.info_line()->sentence().change == preparing(Str::MistGlimmerglass);
    const Clock::time_point let_go = st.back();
    const std::optional<Seen> view =
        wait_for(mark, [&](const Seen& s) { return s.f.kind == JobKind::View && s.f.event >= let_go; });
    const std::optional<Seen> glim = wait_for(mark, full_of("glimmerglass", up));
    tick.stop();
    const double zoom_ms = view && view->zoomed ? ms_of(view->f.presented - let_go) : -1;
    std::string wait_busy = "ok";
    if (!drag_seen) wait_busy = "WRONG(no_drag_frame)";
    else if (!busy_at_click) wait_busy = "WRONG(not_busy_at_click)";
    else if (!glim) wait_busy = "WRONG(no_full_frame)";
    else if (!ended(*glim)) wait_busy = glim->any_cursor ? "WRONG(cursor_after)" : "WRONG(text_after)";
    const char* waited = !view || !glim ? "n/a" : view->f.presented > glim->f.presented ? "yes" : "no";
    // where the zoom wait goes (records): the Up key's Drag frame, then from the key to the let-go and to the Release
    const double up_drag_ms = up_drag ? ms_of(up_drag->f.presented - up_drag->f.start) : -1;
    const double click_at_ms = ms_of(let_go - up), release_at_ms = glim ? ms_of(glim->f.start - up) : -1;

    // back: CineBloom again.
    settle(300);
    mark = seen.size();
    drive({{family, key(Qt::Key_Down), 0}}, deadline, &st);
    const Clock::time_point down = st.front();
    const std::optional<Seen> back = wait_for(mark, full_of("cinebloom", down));

    // minimise (M1): Glimmerglass, minimised before its Release starts, restored once that Release is logged.
    settle(300);
    mark = seen.size();
    drive({{family, key(Qt::Key_Up), 0}}, deadline, &st);
    const Clock::time_point up_key = st.back();
    const bool busy_at_minimise = cursor().first;
    const auto native = uintptr_t(w.winId());
    show_minimised(native, true);
    const bool logged = pump_until(
        [&] {
            return std::ranges::any_of(w.renderer()->frames(), [&](const FrameTimes& f) {
                return f.kind == JobKind::Release && f.event >= up_key && f.settings.mist.family == "glimmerglass";
            });
        },
        std::min(deadline, Clock::now() + kWait));
    // its unshown event (M1) ends the busy state while the window is still minimised
    const bool cleared = pump_until([&] { return !cursor().second; }, std::min(deadline, Clock::now() + kSecond));
    const Clock::time_point restored = Clock::now();
    show_minimised(native, false);
    const std::optional<Seen> after =
        wait_for(mark, [&](const Seen& s) { return s.f.kind == JobKind::View && s.f.event >= restored; });
    const bool presented =
        std::any_of(seen.begin() + std::ptrdiff_t(mark), seen.end(), full_of("glimmerglass", up_key));
    std::string minimise = "ok";
    if (!busy_at_minimise) minimise = "WRONG(not_busy)";
    else if (!logged) minimise = "WRONG(no_release)";
    else if (presented) minimise = "WRONG(release_presented)";
    else if (!cleared) minimise = "WRONG(busy_while_minimised)";
    else if (!after) minimise = "WRONG(no_view_frame)";
    else if (!ended(*after)) minimise = after->any_cursor ? "WRONG(cursor_after)" : "WRONG(text_after)";

    // kernel_ms (a record): the CPU kernel of CineBloom at this photo's full size.
    double kernel_ms = -1;
    if (cine) {
        MistSettings m;
        m.active = true;
        m.family = "cinebloom";
        const int W = cine->f.width, H = cine->f.height;
        const auto t0 = Clock::now();
        mist_kernel(m, pixel_size_um(35, W, H), W, H);
        kernel_ms = ms_of(Clock::now() - t0);
    }

    // narrow (a record): the busy sentence's change on the info line, at this width and at 1100 x 700.
    const auto change_drawn = [&] {
        if (!busy_frame || busy_frame->s.change.empty()) return std::string("none");
        w.info_line()->set_sentence(busy_frame->s);
        const auto d = w.info_line()->drawn();
        const bool drawn =
            std::ranges::any_of(d, [&](const InfoLine::DrawnPiece& p) { return p.text == busy_frame->s.change; });
        return std::string(drawn ? "drawn" : "dropped");
    };
    const std::string wide = change_drawn();
    w.resize(1100, 700);
    settle(200);
    const std::string narrow_change = change_drawn();

    const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
    const bool fits = stats.device_peak_mib <= 9216;
    const bool pass = base && busy == "ok" && full_types == "cinebloom" && wait_busy == "ok" && back &&
                      minimise == "ok" && ui_gap >= 0 && ui_gap <= 100 && fits;
    std::string fail;
    if (!base) fail += " WRONG(base: no Black Pro-Mist full render)";
    if (full_types != "cinebloom") fail += " WRONG(full_types)";
    if (ui_gap < 0 || ui_gap > 100) fail += " WRONG(ui_gap_ms over 100)";
    if (!back) fail += " WRONG(back: no CineBloom full render)";
    if (!fits) fail += " WRONG(device_peak_mib over 9216)";
    char line[1024];
    std::snprintf(line, sizeof line,
                  "selftest-mist: %s photo=%s size=%dx%d switch_ms=%.1f release_ms=%.1f full_types=%s ui_gap_ms=%.1f "
                  "busy=%s wait_busy=%s minimise=%s zoom_ms=%.1f zoom_waited=%s zoom_release_ms=%.1f (up_drag_ms %.1f, "
                  "click_at_ms %.1f, release_at_ms %.1f) back_ms=%.1f back_release_ms=%.1f kernel_ms=%.1f "
                  "device_peak_mib=%.1f budget_usage_mib=%.1f peak_working_set_mib=%.1f change_drawn=%s "
                  "narrow_change=%s ignored=%zu%s",
                  pass ? "ok" : "failed", u8(o.photo.filename()).c_str(), cine ? cine->f.width : 0,
                  cine ? cine->f.height : 0, cine ? ms_of(cine->f.presented - last_key) : -1.0,
                  cine ? ms_of(cine->f.rendered - cine->f.start) : -1.0, full_types.empty() ? "none" : full_types.c_str(),
                  ui_gap, busy.c_str(), wait_busy.c_str(), minimise.c_str(), zoom_ms, waited,
                  glim ? ms_of(glim->f.rendered - glim->f.start) : -1.0, up_drag_ms, click_at_ms, release_at_ms,
                  back ? ms_of(back->f.presented - down) : -1.0, back ? ms_of(back->f.rendered - back->f.start) : -1.0,
                  kernel_ms, stats.device_peak_mib, stats.budget_usage_mib, peak_working_set_mib(), wide.c_str(),
                  narrow_change.c_str(), guard.ignored(), fail.c_str());
    print_line(line, o.report);
    w.close();
    return pass ? 0 : 1;
}

}  // namespace otaru::app
