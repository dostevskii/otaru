#include <QAction>
#include <QDropEvent>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QList>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QUrl>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/canvas_widget.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "engine/paths.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// A key as Qt's shortcut path sends it: a ShortcutOverride to the window's focus widget, its key press when that takes
// it, else the window's action with that key fires (F7; Qt fires no shortcut of a window that is not active).
// repeat: an auto-repeated press.
void press_key(MainWindow& w, QKeyCombination k, bool repeat = false) {
    QWidget* to = w.focusWidget() ? w.focusWidget() : static_cast<QWidget*>(&w);
    QKeyEvent over(QEvent::ShortcutOverride, k.key(), k.keyboardModifiers(), QString(), repeat);
    over.ignore();
    QCoreApplication::sendEvent(to, &over);
    if (over.isAccepted()) {
        QKeyEvent down(QEvent::KeyPress, k.key(), k.keyboardModifiers(), QString(), repeat),
            up(QEvent::KeyRelease, k.key(), k.keyboardModifiers(), QString(), repeat);
        QCoreApplication::sendEvent(to, &down);
        QCoreApplication::sendEvent(to, &up);
        return;
    }
    for (size_t a = 0; a <= size_t(Act::About); ++a)   // the menus' too (G, D, Ctrl+Z: P9-R15)
        if (w.action(Act(a))->isEnabled() && w.action(Act(a))->shortcuts().contains(QKeySequence(k)))
            w.action(Act(a))->trigger();
}

// Plan 17c task 1: three photos of one camera. The first is opened, Right opens the middle one, and once the loader's
// decode count has stood still for 3 s the hold is measured: how many photos it keeps, their bytes against kHoldBytes,
// and the process peaks. Nothing else is judged, so the "before" of the memory work is the same line after it.
int browse_hold(const Options& o) {
    const auto deadline = Clock::now() + std::chrono::seconds(200);
    struct Seen {
        FrameTimes f;
    };
    std::vector<Seen> seen;   // declared before the window: its hook writes it
    MainWindow w(/*activate=*/false);
    if (!w.open_catalog(o.data_dir, true)) {
        print_line("selftest-browse: catalog: " + narrow(w.catalog_problem()), o.report);
        return 1;
    }
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-browse: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    const RealMouseGuard guard(&w);
    w.on_frame = [&](const FrameTimes& f) { seen.push_back({f}); };
    w.show();
    cover_work_area(w);
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    const auto loaded = [&](uint64_t g) {   // g's Load frame came within 60 s
        return pump_until(
            [&] {
                return std::any_of(seen.begin(), seen.end(),
                                   [&](const Seen& s) { return s.f.generation == g && s.f.kind == JobKind::Load; });
            },
            Clock::now() + std::chrono::seconds(60));
    };
    const Clock::time_point t_open = Clock::now();
    w.open_files(o.photos);
    const uint64_t g0 = w.generation();
    bool ok = ready && w.source().photos.size() == 3 && w.current() == 0 && loaded(g0);
    double open_film_ms = -1;
    for (const Seen& s : seen)
        if (s.f.generation == g0 && s.f.kind == JobKind::Load) open_film_ms = ms_of(s.f.presented - t_open);
    press_key(w, QKeyCombination(Qt::Key_Right));
    const uint64_t g1 = w.generation();
    ok = ok && g1 != g0 && w.current() == 1 && loaded(g1);
    uint64_t last = w.loader()->decodes();   // the decode count unchanged for 3 s (limit 60 s)
    Clock::time_point since = Clock::now();
    const Clock::time_point limit = since + std::chrono::seconds(60);
    while (Clock::now() - since < std::chrono::seconds(3) && Clock::now() < limit) {
        settle(100);
        if (const uint64_t d = w.loader()->decodes(); d != last) {
            last = d;
            since = Clock::now();
        }
    }
    const bool still = Clock::now() - since >= std::chrono::seconds(3);
    const size_t held = w.loader()->held().size(), bytes = w.loader()->held_bytes();
    constexpr double kMiB = 1024.0 * 1024.0;
    ok = ok && still && bytes <= Loader::kHoldBytes && w.current() == 1;
    const std::string line = std::format(
        "selftest-browse: hold held={} held_bytes_mib={:.1f} hold_limit_mib={:.1f} open_film_ms={:.1f} "
        "peak_working_set_mib={:.1f} peak_commit_mib={:.1f}{}",
        held, double(bytes) / kMiB, double(Loader::kHoldBytes) / kMiB, open_film_ms, peak_working_set_mib(),
        peak_commit_mib(), ok ? "" : " WRONG");
    w.close();
    print_line(line, o.report);
    return ok ? 0 : 1;
}

// The owner's four photos (plan 9 task 10, P9-R19; see selftest_browse's head)
int browse_speed(const Options& o) {
    if (o.photos.size() != 4) {
        print_line("selftest-browse: usage error: the speed script takes four photos", o.report);
        return 1;
    }
    const auto stamp_before = config_stamp();
    std::vector<fs::path> folders;   // the photos' folders, listed before and after (written=0, F22)
    for (const fs::path& p : o.photos)
        if (const fs::path f = normal_path(p).parent_path();
            std::find(folders.begin(), folders.end(), f) == folders.end())
            folders.push_back(f);
    std::vector<decltype(listing(fs::path()))> listed_before;
    for (const fs::path& f : folders) listed_before.push_back(listing(f));
    const auto deadline = Clock::now() + std::chrono::seconds(200);
    std::string line = "selftest-browse:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    struct Seen {   // a presented frame and the loader's decode count as it came
        FrameTimes f;
        uint64_t decodes = 0;
    };
    std::vector<Seen> seen;   // declared before the window: its hooks write it
    MainWindow w(/*activate=*/false);
    w.set_carry_settings(true);   // off at first (owner 2026-11-26, spec 6.70 3): this test carries
    if (!w.open_catalog(o.data_dir, true)) {   // P9-R26: a test catalog; the strip's thumbnails in <d>\previews
        print_line("selftest-browse: catalog: " + narrow(w.catalog_problem()), o.report);
        return 1;
    }
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-browse: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    const RealMouseGuard guard(&w);
    w.on_frame = [&](const FrameTimes& f) { seen.push_back({f, w.loader() ? w.loader()->decodes() : 0}); };
    w.show();
    cover_work_area(w);   // the owner's window, as the drag tests
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);

    const auto frame = [&](uint64_t g, JobKind k) -> std::optional<Seen> {   // generation g's first frame of kind k
        for (const Seen& s : seen)
            if (s.f.generation == g && s.f.kind == k) return s;
        return std::nullopt;
    };
    const auto loaded = [&](uint64_t g) {   // g's Load frame came within 30 s
        return pump_until([&] { return frame(g, JobKind::Load).has_value(); },
                          Clock::now() + std::chrono::seconds(30));
    };
    const auto holds = [&](size_t i) {
        const std::vector<fs::path> h = w.loader()->held();
        return std::find(h.begin(), h.end(), w.source().photos[i].path) != h.end();
    };
    const auto settled = [&] {   // every neighbour of the current photo held: no decode left to run
        const size_t i = w.current(), n = w.source().photos.size();
        return (i == 0 || holds(i - 1)) && (i + 1 >= n || holds(i + 1));
    };
    const auto ms_after = [](Clock::time_point from, const std::optional<Seen>& s) {   // -1: none
        return s ? ms_of(s->f.presented - from) : -1.0;
    };
    const auto decodes_at = [](const std::optional<Seen>& s) { return s ? s->decodes : ~uint64_t(0); };
    const auto text = [](double ms) { return ms < 0 ? std::string("none") : std::format("{:.1f}", ms); };

    // The UI thread's longest gap from the open to the end (10 ms timer); and when photo `watch` was first held
    double gap = 0;
    Clock::time_point last = Clock::now();
    size_t watch = ~size_t(0);
    std::optional<Clock::time_point> held_at;
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QObject::connect(&tick, &QTimer::timeout, [&] {
        const Clock::time_point now = Clock::now();
        gap = std::max(gap, ms_of(now - last));
        last = now;
        if (watch < w.source().photos.size() && !held_at && holds(watch)) held_at = now;
    });
    tick.start(10);

    // open: the first photo's film render and its neighbour read
    const Clock::time_point t_open = Clock::now();
    w.open_files(o.photos);   // natural order: ctest gives them by name
    const uint64_t g0 = w.generation();
    const bool opened = ready && w.source().photos.size() == 4 && w.current() == 0 && loaded(g0);
    records += " open_preview_ms=" + text(ms_after(t_open, frame(g0, JobKind::Preview))) +
               " open_film_ms=" + text(ms_after(t_open, frame(g0, JobKind::Load)));
    check("open", opened);

    // next (P9-R19): Right 1, 2, 3, Left 2, each with the current photo's neighbours read; the decode count kept up to
    // the Load frame (the photo came from the hold), its Preview shown before it
    std::vector<double> previews, films;
    std::string why;
    struct Step {
        Qt::Key key;
        size_t to;
    };
    for (const Step s :
         {Step{Qt::Key_Right, 1}, Step{Qt::Key_Right, 2}, Step{Qt::Key_Right, 3}, Step{Qt::Key_Left, 2}}) {
        const bool read = pump_until(settled, Clock::now() + std::chrono::seconds(30));
        settle(200);
        const uint64_t d = w.loader()->decodes();
        const Clock::time_point t = Clock::now();
        press_key(w, s.key);
        const uint64_t g = w.generation();
        const bool came = loaded(g);
        const std::optional<Seen> preview = frame(g, JobKind::Preview), load = frame(g, JobKind::Load);
        previews.push_back(ms_after(t, preview));
        films.push_back(ms_after(t, load));
        // plan 22d (F3): the photo held decoded: no Preview frame, its Load is its first picture
        if (!(read && came && w.current() == s.to && !preview && decodes_at(load) == d))
            why += std::format("{}{}:read={},decodes={}->{}", why.empty() ? "" : ",", s.to, read, d, decodes_at(load));
    }
    check("read_ahead", why.empty(), why);
    std::string ps, fs_;
    for (size_t k = 0; k < previews.size(); ++k) {
        ps += (k ? "/" : "") + text(previews[k]);
        fs_ += (k ? "/" : "") + text(films[k]);
    }
    records += " next_preview_ms=" + ps + " next_film_ms=" + fs_;
    if (o.gates) {   // P9-R19: every step's film <= 300.0 ms (the plan judges the 3-run median); plan 22d (F3): no preview, the film first
        const bool fast = std::all_of(films.begin(), films.end(), [](double v) { return v >= 0 && v <= 300.0; });
        check("next", fast, ps + "|" + fs_);
    }

    // cold: from 2 (1 and 3 held) a press on cell 0, not held: one decode, its own, up to its Load frame
    {
        const bool read = pump_until(settled, Clock::now() + std::chrono::seconds(30));
        settle(200);
        const uint64_t d = w.loader()->decodes();
        ThumbStrip* strip = w.filmstrip();
        const Box c = strip->cell_rect(0);
        const Clock::time_point t = Clock::now();
        for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(strip, type, QPointF(c.x + c.w / 2.0, c.y + c.h / 2.0)));
            QCoreApplication::sendEvent(strip, e.get());
        }
        const uint64_t g = w.generation();
        const bool came = loaded(g);
        const std::optional<Seen> load = frame(g, JobKind::Load);
        check("cold", read && came && w.current() == 0 && decodes_at(load) == d + 1,
              std::format("read={},decodes={}->{}", read, d, decodes_at(load)));
        records += " cold_preview_ms=" + text(ms_after(t, frame(g, JobKind::Preview))) +
                   " cold_film_ms=" + text(ms_after(t, load));
    }

    // drag_prefetch (F25): at 0 with 1 held, Right; once 1's film render is shown and its neighbour 2's decode has
    // begun, at once selftest_drag's exposure drag (slider_script): the Drag frames' median (start -> present)
    {
        Panel& panel = w.adjustments();
        const Control* c = find_control("exposure_ev");
        SliderRow* row = panel.slider(c->id);
        panel.ensureWidgetVisible(row);
        const bool read = pump_until(settled, Clock::now() + std::chrono::seconds(30));
        settle(200);
        press_key(w, Qt::Key_Right);
        const uint64_t g = w.generation();
        const bool came = loaded(g);
        const uint64_t d = decodes_at(frame(g, JobKind::Load));
        const bool began = came && pump_until([&] { return w.loader()->decodes() > d; },
                                              Clock::now() + std::chrono::seconds(5));
        watch = 2;
        const bool early = !holds(2);   // the decode still running as the drag starts
        std::vector<QEvent::Type> types;
        const std::vector<Post> script = slider_script(row, *c, types);
        std::vector<Clock::time_point> stamps;
        const bool driven = drive(script, Clock::now() + std::chrono::seconds(20), &stamps);
        settle(400);
        std::vector<double> frame_ms, during;   // all Drag frames; those begun before 2 was held
        for (const FrameTimes& f : w.renderer()->frames())
            if (f.generation == g && f.kind == JobKind::Drag && f.presented != Clock::time_point{} &&
                !stamps.empty() && f.start >= stamps.front()) {
                frame_ms.push_back(ms_of(f.presented - f.start));
                if (held_at && f.start < *held_at) during.push_back(frame_ms.back());
            }
        const double median = median_of(frame_ms);
        check("drag", read && came && began && early && driven && !frame_ms.empty() && w.current() == 1,
              std::format("read={},came={},began={},early={},driven={}", read, came, began, early, driven));
        records += std::format(" drag_prefetch_ms={:.2f} (p90 {:.2f}, frames {}, during_decode {:.2f} x{}, "
                               "decode_into_drag_ms={})",
                               median, percentile(frame_ms, 0.9), frame_ms.size(), median_of(during), during.size(),
                               text(held_at && !stamps.empty() ? ms_of(*held_at - stamps.front()) : -1.0));
        if (o.gates) check("drag_prefetch", median >= 0 && median <= 33.0, std::format("{:.2f}", median));
    }

    tick.stop();
    check("ui_gap_ms", gap <= 100, std::format("{:.1f}", gap));
    const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
    const QSize canvas = w.canvas()->device_size();
    records += std::format(" ui_gap_ms={:.1f} canvas={}x{} device_peak_mib={:.1f} budget_usage_mib={:.1f} "
                           "peak_working_set_mib={:.1f}",
                           gap, canvas.width(), canvas.height(), stats.device_peak_mib, stats.budget_usage_mib,
                           peak_working_set_mib());
    w.close();
    check("config", config_stamp() == stamp_before);
    bool written = false;
    for (size_t k = 0; k < folders.size(); ++k) written = written || listing(folders[k]) != listed_before[k];
    line += written ? " written=WRONG" : " written=0";
    all = all && !written;
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace

// --selftest-browse <photo>... --data-dir <d> (plan 9 task 4: P9-R6, P9-R7, P9-R16, P9-R20, P9-R22, F1, F17), the
// arguments being CC0 photos and a text file named bad.ARW, <d> a test catalog (P9-R26), opened (made) first. The
// test's own files go under <d>\scratch and are deleted at the end by their exact names (a folder only when empty).
// Checks, in order:
// - guard: catalog_dir_refusal takes a new folder new.otaru under the build tree and refuses one named new (P9-R26);
//   data_dir_refusal refuses the CC0 folder (not inside the build tree), the build tree itself (it holds bad.ARW, an
//   argument) and a folder inside a folder argument; clean_data_dir deletes edits\0123456789abcdef.json,
//   previews\0123456789abcdef.jpg.otaru-tmp and catalog.json and leaves edits\notes.txt and
//   previews\sub\0123456789abcdef.jpg (links, '..', case and the app's own data: app_data_guard, fix round 1);
// - order: open_files(the arguments): bad.ARW, then the others in the order given (ctest gives them by name), named
//   after bad.ARW's folder, current 0;
// - bad: bad.ARW fails to load: the info line starts with ErrorLoad, no box (several photos); Right opens the second;
// - step: Right twice to the last, Right again changes nothing (the generation kept), Left three times to the first
//   (it fails again, no box; the title back to "OTARU"), Left again nothing (the title kept). A key goes as Qt's
//   shortcut path sends it: a ShortcutOverride to the window's focus widget, its key press when that takes it, else
//   the window's action with that key fires (F7: PrevPhoto and NextPhoto are MainWindow::addAction'ed; Qt fires
//   no shortcut of a window that is not active). A failed part is named with the current index and the focus widget;
// - read-ahead (plan 9 task 6: P9-R12, P9-R13, F3, F4, F26) on the CC0 photos 1 (Canon), 2 (Nikon) and 3 (Sony),
//   after step (at 0, the last step to the left: 1 is 0's neighbour, held once 0's background Load frame came):
//   - prefetch: Right to 1 (held), then 2 held within 10 s of 1's film render; Right: the decode count kept up to 2's
//     Load frame, and 2's first frame but View is its Load (plan 22d F3: held, no Preview). next_preview_ms / next_film_ms (from
//     the key to the frame presented) recorded;
//   - no_rerender (F3): no Drag or Release frame of 2 within 500 ms after its Load frame; and after hold (at 3), an
//     exposure step, Carry Settings off and Left to 2: its Load frame has app_default_settings() (with its own grain
//     seed, P9-R10; P11-R7: auto_exposure the switch's, ae_ev meter_ae of 2's preview for its film when on, else 0)
//     and again no Drag or Release frame of it within 500 ms (Carry Settings on again after);
//   - back: Left to 1 (held): the decode count kept up to its Load frame; prev_preview_ms / prev_film_ms recorded;
//   - early_decode: 3 held at 2 (2's neighbour, its decode over, before back: nothing in flight; fix round 1), then
//     from 1 a press on cell 3 (dropped from the hold at back): one decode, its own, up to its Load frame;
//     cold_preview_ms / cold_film_ms recorded;
//   - hold (F26): from 0, Right as auto-repeating key presses every 33 ms, 12 of them: at the end (3); the longest gap
//     of a 10 ms timer <= 100 ms; held_bytes() <= kHoldBytes at every tick; the decodes from the first press until 1 s
//     after the last photo's Load frame at most the photos passed + 2; that Load frame within 5 s of the last press;
// - single: open_photo(bad.ARW) fails with one box (a one-photo source); the strip's head says "1 photo";
// - grid (plan 9 task 9, P9-R15, F4): the arguments opened again (bad.ARW fails, its background Load presented); G:
//   Grid, Grid and Library checked, the canvas hidden, the grid shown with 112 px cells, cell 0 current and framed;
//   Right: 1, the strip's current cell too; Down and Up: nothing (four photos in one row); 1's Load runs unshown and
//   its neighbour 2 is decoded all the same (shown() from catch_up_state: nothing of 2 was held); an exposure step,
//   then Ctrl+Z: the position back, the settings as before, its Release logged; no frame presented since G; a double
//   click on cell 0: Loupe, 0 current, the canvas shown, a View frame presented; D: Develop; the switch's Library
//   half: Loupe (the last Library view); Develop again. A failed part is named;
// - drop (on the canvas): notes.txt and a folder: the folder opens (its name, its two photos); two photos and notes.txt
//   from another folder: a source of those two; notes.txt alone: StatusNoPhotos, the source and the title kept;
// - recent: with none, Recent Folders holds No Recent Folders, disabled; 11 folders (each a text x.ARW) opened in turn:
//   10 kept, newest first, listed so; the fifth opened again in upper case with '/': on top, once, as spelled now, and
//   <d>\catalog.json's recent_folders the same list (P9-R26); a restored list with '/', a '\' at the end and a case
//   duplicate: one shape, once each; a listed folder that is gone, chosen in the menu: ErrorFolder + its path on the
//   info line, the list kept; a catalog.json that cannot be written (held open without delete sharing):
//   ErrorCatalogSave on the info line after the open (fix round 1, P9-R26). A failed part is named;
// - f4 (plan 9 task 6, F4): the arguments opened again (nothing held), 2 shown: up to its Load frame one decode, its
//   own. Its neighbours are read long before its decode ends, so a neighbour decode let go at its Preview's Navigator
//   picture would begin the moment 2's decode ends, a film render before its Load frame;
// - close_busy (plan 9 task 6): then, once one of 2's neighbours is being decoded, Right and the window closed at
//   once: closed within 5 s. late (P9-R13): then, in the frame log, no generation has a Preview after its Load. The GPU
//   and memory peaks recorded;
// - config: the user's app.json, edits\, cache\thumbs\ and default catalog untouched.
// --auto-exposure on (gui_browse_cc0_ae, P11-R9 G1): the same checks with Settings › Auto Exposure on
// (each new photo metered by the loader); the line records auto_exposure=on|off. no_ae_preview (P11-R8): off, the
// loader made no ae_preview in the whole test (ae_previews recorded).
// Exit 0 when every check passes, else 1.
// The owner's photos (plan 9 task 10, P9-R19, P9-R21: four photos whose folder has no CC0 manifest.json; read only,
// the window over the work area) take the speed script instead, the UI thread's longest gap (10 ms timer) watched from
// the open to the end:
// - open: the first photo's film render (open_preview_ms / open_film_ms recorded);
// - read_ahead: Right to 1, 2, 3, Left to 2, each once the current photo's neighbours are held: the decode count kept
//   up to the new photo's Load frame, no Preview frame (plan 22d F3); next_preview_ms / next_film_ms (key -> frame presented)
//   per step (the preview none); with --gates, next: each film <= 300.0 ms;
// - cold: from 2 a press on cell 0 (not held): one decode, its own; cold_preview_ms / cold_film_ms recorded;
// - drag: from 0 Right to 1 (held); once 1's film render is shown and its neighbour 2's decode has begun, at once
//   selftest_drag's exposure drag (slider_script): drag_prefetch_ms = the Drag frames' median (start -> present),
//   recorded with those begun before 2 was held; with --gates, drag_prefetch: <= 33.0 ms;
// - ui_gap_ms <= 100; config untouched; written=0: the photos' folders listed the same before and after (F22). The GPU
//   and memory peaks recorded.
int selftest_browse(const Options& o) {
    if (o.data_dir.empty()) {   // the test's files go under it: never the working folder
        print_line("selftest-browse: --data-dir missing", o.report);
        return 1;
    }
    if (o.photos.size() == 3) return browse_hold(o);   // plan 17c task 1: the hold of three photos
    if (!fs::exists(o.photos.front().parent_path() / L"manifest.json")) return browse_speed(o);   // not the CC0 samples
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(150);
    std::string line = "selftest-browse:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    std::vector<fs::path> made;   // in the order made: deleted newest first
    const auto dir = [&](const fs::path& p) {
        fs::create_directories(p);
        made.push_back(p);
        return p;
    };
    const auto file = [&](const fs::path& p) {
        std::ofstream(p, std::ios::binary) << "This is a text file, not a RAW.\n";
        made.push_back(p);
        return p;
    };
    const auto tidy = [&] {
        std::error_code ec;
        for (auto it = made.rbegin(); it != made.rend(); ++it) fs::remove(*it, ec);   // a folder only when empty
    };

    fs::path bad, cc0;   // the argument named bad.ARW; the folder of the first other one
    for (const fs::path& p : o.photos) {
        if (p.filename() == L"bad.ARW") bad = p;
        else if (cc0.empty()) cc0 = p.parent_path();
    }

    // P9-R7: the error boxes shown, the current photo's load errors (the window's hooks write them: declared first, so
    // they outlive it)
    size_t boxes = 0, errors = 0;
    struct Seen {   // a presented frame and the loader's decode count as it came (before the window's shown(), F4)
        FrameTimes f;
        uint64_t decodes = 0;
    };
    std::vector<Seen> seen;
    MainWindow w(/*activate=*/false);
    w.set_carry_settings(true);   // off at first (owner 2026-11-26, spec 6.70 3): this test carries
    w.set_auto_exposure(o.auto_exposure);   // P11-R9 G1 (no config_path: nothing saved)
    if (o.scene_engaged)   // review I1: the Scene Curve plot pressed in
        if (CurveEditor* ed = w.adjustments().curve_editor("scene_curve")) ed->on_engage();
    // P9-R26: <d> is a test catalog, made here before the test's files go into it (a new one is made only in an empty
    // folder); the strip's thumbnails in <d>\previews (run_selftest cleans it)
    if (!w.open_catalog(o.data_dir, true)) {
        print_line("selftest-browse: catalog: " + narrow(w.catalog_problem()), o.report);
        return 1;
    }
    const fs::path scratch = dir(o.data_dir / L"scratch");

    // guard (F1; P9-R26: a test catalog's name ends in .otaru)
    {
        const fs::path root = build_root(), folder_arg = dir(scratch / L"photos");
        const bool takes = catalog_dir_refusal(scratch / L"new.otaru", root, o.photos).empty();
        const std::string outside = data_dir_refusal(cc0, root, o.photos),
                          itself = data_dir_refusal(root, root, o.photos),
                          inside = data_dir_refusal(folder_arg / L"data", root, {folder_arg}),
                          unnamed = catalog_dir_refusal(scratch / L"new", root, o.photos);
        const bool refuses = outside.find("is not inside the build tree") != std::string::npos &&
                             itself.find("holds the argument") != std::string::npos &&
                             itself.find("bad.ARW") != std::string::npos &&
                             inside.find("is inside the argument") != std::string::npos &&
                             unnamed.find("not a catalog folder (*.otaru)") != std::string::npos;
        const fs::path clean = dir(scratch / L"clean.otaru"), edits = dir(clean / L"edits"),
                       thumbs = dir(clean / L"previews"), sub = dir(thumbs / L"sub");
        const fs::path hex_json = file(edits / L"0123456789abcdef.json"), notes = file(edits / L"notes.txt"),
                       hex_tmp = file(thumbs / L"0123456789abcdef.jpg.otaru-tmp"),
                       deep = file(sub / L"0123456789abcdef.jpg"), json = file(clean / L"catalog.json");
        clean_data_dir(clean, root);
        const bool cleaned = !fs::exists(hex_json) && !fs::exists(hex_tmp) && !fs::exists(json) && fs::exists(notes) &&
                             fs::exists(deep) && fs::exists(sub);
        check("guard", takes && refuses && cleaned && !bad.empty(),
              std::string(takes ? "" : "new,") + (cleaned ? "" : "clean,") + "outside:" + outside +
                  "|itself:" + itself + "|inside:" + inside + "|unnamed:" + unnamed);
    }

    if (!w.start_rendering(o.validate)) {
        print_line("selftest-browse: " + narrow(w.status()), o.report);
        w.close();
        tidy();
        return 1;
    }
    RealMouseGuard guard(&w);
    w.show_box = [&](QMessageBox&) { ++boxes; };
    w.on_load_error = [&](const std::wstring&) { ++errors; };
    w.on_frame = [&](const FrameTimes& f) { seen.push_back({f, w.loader() ? w.loader()->decodes() : 0}); };
    w.show();
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    // plan 14 (P14-R7): this window has a catalog, so its title is "Otaru - <catalog name>" whatever photo is open (the I
    // overlay shows the file name); the index says which photo
    const QString catalog_name_title = QString::fromStdWString(catalog_title(w.catalog()->name()));
    const auto at = [&](size_t i) {
        return i < w.source().photos.size() && w.current() == i && w.windowTitle() == catalog_name_title;
    };
    const auto error_comes = [&](size_t before) { return pump_until([&] { return errors > before; }, deadline); };
    const auto press = [&](QKeyCombination k, bool repeat = false) { press_key(w, k, repeat); };

    // order
    w.open_files(o.photos);
    std::vector<std::wstring> want{L"bad.ARW"}, got;
    for (const fs::path& p : o.photos)
        if (p != bad) want.push_back(p.filename().wstring());
    for (const PhotoRef& r : w.source().photos) got.push_back(r.path.filename().wstring());
    check("order", ready && got == want && w.source().name == normal_path(bad).parent_path().filename().wstring() &&
                       at(0));

    // bad
    bool bad_ok = error_comes(0) && w.status().starts_with(tr(Str::ErrorLoad)) && w.photo().empty() && boxes == 0;
    press(Qt::Key_Right);
    check("bad", bad_ok && at(1));

    // step
    std::string step_why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok)
            step_why += std::string(step_why.empty() ? "" : ",") + part + ":" + std::to_string(w.current()) + "/" +
                        (w.focusWidget() ? w.focusWidget()->metaObject()->className() : "none");
    };
    press(Qt::Key_Right);
    note("r2", at(2));
    press(Qt::Key_Right);
    note("r3", at(3));
    uint64_t g = w.generation();
    press(Qt::Key_Right);
    note("r_end", at(3) && w.generation() == g);
    const size_t e = errors;
    for (int i = 0; i < 3; ++i) press(Qt::Key_Left);
    note("l0", at(0));
    note("l0_error", error_comes(e) && boxes == 0);
    g = w.generation();
    const QString failed_title = w.windowTitle();   // the catalog's title, as at every photo: bad.ARW failed again
    press(Qt::Key_Left);
    note("l_end", w.current() == 0 && w.generation() == g && w.windowTitle() == failed_title &&
                      failed_title == catalog_name_title && w.photo().empty());   // the catalog's title, and no photo open
    check("step", step_why.empty(), step_why);

    // read-ahead (plan 9 task 6)
    const auto frame = [&](uint64_t g, JobKind k) -> std::optional<Seen> {   // generation g's first frame of kind k
        for (const Seen& s : seen)
            if (s.f.generation == g && s.f.kind == k) return s;
        return std::nullopt;
    };
    const auto loaded = [&](uint64_t g, int seconds) {   // g's Load frame came within `seconds`
        return pump_until([&] { return frame(g, JobKind::Load).has_value(); },
                          Clock::now() + std::chrono::seconds(seconds));
    };
    const auto holds = [&](size_t i) {
        const std::vector<fs::path> h = w.loader()->held();
        return std::find(h.begin(), h.end(), w.source().photos[i].path) != h.end();
    };
    const auto ms_to = [](Clock::time_point from, const std::optional<Seen>& s) {
        return s ? std::format("{:.1f}", ms_of(s->f.presented - from)) : std::string("none");
    };
    const auto decodes_at = [](const std::optional<Seen>& s) { return s ? s->decodes : ~uint64_t(0); };
    const auto rerendered = [&](const std::optional<Seen>& load) {   // a Drag / Release of its photo <= 500 ms after
        return !load || std::any_of(seen.begin(), seen.end(), [&](const Seen& s) {
                   return s.f.generation == load->f.generation &&
                          (s.f.kind == JobKind::Drag || s.f.kind == JobKind::Release) &&
                          s.f.presented <= load->f.presented + std::chrono::milliseconds(500);
               });
    };
    std::string records;   // the times and peaks, after the checks on the line
    size_t most_held = 0;
    {
        // prefetch. At 0 (the last step went left): 1 is held once 0's (failed) film render came.
        const bool ready1 = loaded(w.generation(), 10) &&
                            pump_until([&] { return holds(1); }, Clock::now() + std::chrono::seconds(10));
        press(Qt::Key_Right);
        const bool came1 = at(1) && loaded(w.generation(), 10);
        const bool held2 = pump_until([&] { return holds(2); }, Clock::now() + std::chrono::seconds(10));
        const uint64_t d1 = w.loader()->decodes();
        const Clock::time_point t1 = Clock::now();
        press(Qt::Key_Right);
        const uint64_t g2 = w.generation();
        const bool came2 = loaded(g2, 10);
        std::vector<JobKind> kinds;   // 2's frames but View, in order
        for (const Seen& s : seen)
            if (s.f.generation == g2 && s.f.kind != JobKind::View) kinds.push_back(s.f.kind);
        const std::optional<Seen> load2 = frame(g2, JobKind::Load);
        check("prefetch",
              ready1 && came1 && held2 && came2 && at(2) && decodes_at(load2) == d1 && !kinds.empty() &&
                  kinds[0] == JobKind::Load,   // plan 22d (F3): held decoded, no Preview frame
              std::format("ready1={},held2={},decodes={}->{},frames={}", ready1 && came1, held2, d1,
                          decodes_at(load2), kinds.size()));
        records += " next_preview_ms=" + ms_to(t1, frame(g2, JobKind::Preview)) + " next_film_ms=" + ms_to(t1, load2);

        settle(600);   // no_rerender's first part, judged after hold
        const bool again2 = rerendered(load2);
        // early_decode's start: 3's read-ahead decode over, so none is in flight when cell 3 is pressed (fix round 1)
        const bool held3 = pump_until([&] { return holds(3); }, Clock::now() + std::chrono::seconds(10));

        // back
        const uint64_t d2 = w.loader()->decodes();
        const Clock::time_point t2 = Clock::now();
        press(Qt::Key_Left);
        const uint64_t g3 = w.generation();
        const bool came3 = loaded(g3, 10);
        const std::optional<Seen> load3 = frame(g3, JobKind::Load);
        check("back", came3 && at(1) && decodes_at(load3) == d2, std::format("decodes={}->{}", d2, decodes_at(load3)));
        records += " prev_preview_ms=" + ms_to(t2, frame(g3, JobKind::Preview)) + " prev_film_ms=" + ms_to(t2, load3);

        // early_decode: cell 3 pressed
        const uint64_t d3 = w.loader()->decodes();
        ThumbStrip* strip = w.filmstrip();
        const Box c = strip->cell_rect(3);
        const Clock::time_point t4 = Clock::now();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(strip, t, QPointF(c.x + c.w / 2.0, c.y + c.h / 2.0)));
            QCoreApplication::sendEvent(strip, e.get());
        }
        const uint64_t g4 = w.generation();
        const bool came4 = loaded(g4, 20);
        const std::optional<Seen> load4 = frame(g4, JobKind::Load);
        check("early_decode", held3 && came4 && at(3) && decodes_at(load4) == d3 + 1,
              std::format("held3={},decodes={}->{}", held3, d3, decodes_at(load4)));
        records += " cold_preview_ms=" + ms_to(t4, frame(g4, JobKind::Preview)) + " cold_film_ms=" + ms_to(t4, load4);

        // hold (F26)
        w.show_index(0);
        const bool at0 = loaded(w.generation(), 10);
        double gap = 0;
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            gap = std::max(gap, ms_of(now - last));
            last = now;
            most_held = std::max(most_held, w.loader()->held_bytes());
        });
        const uint64_t d5 = w.loader()->decodes();
        tick.start(10);
        for (int k = 0; k < 12; ++k) {
            press(Qt::Key_Right, k > 0);
            settle(33);
        }
        const Clock::time_point let_go = Clock::now();
        const uint64_t g5 = w.generation();
        const bool came5 =
            pump_until([&] { return frame(g5, JobKind::Load).has_value(); }, let_go + std::chrono::seconds(5));
        settle(1000);   // the last photo's neighbours decoded too
        tick.stop();
        const uint64_t decoded = w.loader()->decodes() - d5, passed = 3;
        check("hold",
              at0 && came5 && at(3) && gap <= 100 && most_held <= Loader::kHoldBytes && decoded <= passed + 2,
              std::format("gap={:.1f},held_mib={:.0f},decodes={}", gap, double(most_held) / 1048576.0, decoded));
        records += std::format(" ui_gap_ms={:.1f} held_mib={:.0f} hold_decodes={}", gap,
                               double(most_held) / 1048576.0, decoded);

        // no_rerender (F3), its second part: Carry Settings off on an edited photo
        RenderSettings edited = w.settings();
        edited.exposure_ev = 0.30;
        w.settings_changed(edited, Change{"exposure_ev"});
        w.set_carry_settings(false);
        press(Qt::Key_Left);
        const uint64_t g6 = w.generation();
        const bool came6 = loaded(g6, 10);
        settle(600);
        const std::optional<Seen> load6 = frame(g6, JobKind::Load);
        RenderSettings def = app_default_settings();   // P9-R10 (plan 9 task 8): with the photo's own grain seed
        def.grain_seed = grain_seed_of(w.source().photos[2]);
        def.marks.leak.seed = leak_seed_of(w.source().photos[2]);
        def.auto_exposure = o.auto_exposure;   // P11-R7: metered for its film when on
        if (o.auto_exposure && w.ae_preview())
            def.ae_ev = meter_ae(*w.ae_preview(), def.film, def.camera_filter, w.renderer()->baked(), data_dir());
        const bool defaults = load6 && load6->f.settings == def;
        w.set_carry_settings(true);
        check("no_rerender", came2 && !again2 && came6 && at(2) && defaults && !rerendered(load6),
              std::format("on={},off={},defaults={}", again2 ? "again" : "once", rerendered(load6) ? "again" : "once",
                          defaults));
    }

    // single
    {
        const size_t before = errors;
        w.open_photo(bad);
        const bool one = w.strip_card()->head().find(L" \u00B7 1 photo \u00B7 ") != std::wstring::npos;   // English
        check("single", error_comes(before) && boxes == 1 && w.source().photos.size() == 1 && w.current() == 0 && one,
              one ? "" : "head");
    }

    // grid (plan 9 task 9, P9-R15, F4)
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        ThumbStrip* grid = w.grid();
        const auto logged = [&](uint64_t g, JobKind k, Clock::time_point from) {   // in the frame log, shown or not
            const std::vector<FrameTimes> log = w.renderer()->frames();
            return std::any_of(log.begin(), log.end(), [&](const FrameTimes& f) {
                return f.generation == g && f.kind == k && f.event >= from;
            });
        };
        const size_t before = errors;
        w.open_files(o.photos);   // bad.ARW at 0 fails; its background Load is presented
        note("open", error_comes(before) && loaded(w.generation(), 10));
        w.set_mode(Mode::Grid);   // Library's (G keeps the side the user is on)
        settle(100);
        const size_t presented = seen.size();
        const QImage img = window_image(w, w.devicePixelRatioF());
        note("mode", w.mode() == Mode::Grid && w.action(Act::Grid)->isChecked() &&
                         w.action(Act::Library)->isChecked() && w.canvas()->isHidden() &&
                         grid->isVisible() && grid->layout().cell == theme::kGridCell && grid->current() == 0u &&
                         cell_framed(img, *grid, 0));
        press(Qt::Key_Right);
        const uint64_t g1 = w.generation();
        note("right", at(1) && grid->current() == 1u && w.filmstrip()->current() == 1u);
        press(Qt::Key_Down);   // the four photos in one row: no row below or above
        press(Qt::Key_Up);
        note("rows", at(1) && w.generation() == g1);
        // F4: 1's Load runs unshown; its film render done, shown() is called all the same, so its neighbour 2 is
        // decoded (nothing of 2 was held: single held bad.ARW alone)
        const bool load1 = pump_until([&] { return logged(g1, JobKind::Load, {}); },
                                      Clock::now() + std::chrono::seconds(20));
        note("unshown_load", load1 && pump_until([&] { return holds(2); }, Clock::now() + std::chrono::seconds(10)));
        // P14-R4 (plan 14 task 5): Ctrl+Z in the grid walks library steps only (none here, so Undo is off): the photo's own
        // step stays; the photo's undo is tested in Develop below
        const RenderSettings start = w.settings();
        RenderSettings edited = start;
        edited.exposure_ev += 0.30;
        w.settings_changed(edited, Change{"exposure_ev"});
        const size_t position = w.history().position();
        const Clock::time_point t_undo = Clock::now();
        press(Qt::CTRL | Qt::Key_Z);
        settle(100);
        note("undo", position > 0 && w.history().position() == position && w.settings() == edited &&
                         !w.action(Act::Undo)->isEnabled() && !logged(g1, JobKind::Release, t_undo));
        note("unshown", seen.size() == presented);
        {   // Ctrl+Z in Develop takes the open photo's own step back (what the grid's Ctrl+Z did before plan 14): photo 1 is
            // open and loaded here (cell 0, the loupe's, is bad.ARW)
            w.set_mode(Mode::Develop);
            const RenderSettings dev_start = w.settings();
            RenderSettings dev_edited = dev_start;
            dev_edited.exposure_ev += 0.30;
            w.settings_changed(dev_edited, Change{"exposure_ev"});
            const size_t dev_position = w.history().position();
            const Clock::time_point t_dev = Clock::now();
            press(Qt::CTRL | Qt::Key_Z);
            note("undo_develop", dev_position > 0 && w.history().position() == dev_position - 1 &&
                                     w.settings() == dev_start &&
                                     pump_until([&] { return logged(w.generation(), JobKind::Release, t_dev); },
                                                Clock::now() + std::chrono::seconds(10)));
            w.set_mode(Mode::Grid);
        }
        // a double click on cell 0: its photo in the loupe, the canvas shown again, a View frame presented
        const Clock::time_point t_open = Clock::now();
        const Box c = grid->cell_rect(0);
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease, QEvent::MouseButtonDblClick,
                                     QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(grid, t, QPointF(c.x + c.w / 2.0, c.y + c.h / 2.0)));
            QCoreApplication::sendEvent(grid, e.get());
        }
        const bool view = pump_until(
            [&] {
                return std::any_of(seen.begin() + ptrdiff_t(presented), seen.end(), [&](const Seen& x) {
                    return x.f.kind == JobKind::View && x.f.event >= t_open;
                });
            },
            Clock::now() + std::chrono::seconds(5));
        note("loupe", w.mode() == Mode::Loupe && w.current() == 0 && w.canvas()->isVisible() && !grid->isVisible() &&
                          view);
        press(Qt::Key_D);
        note("develop", w.mode() == Mode::Develop && !w.action(Act::Library)->isChecked());
        // the Library half: the last Library view, here Loupe
        ModeSwitch* modes = w.mode_switch();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(modes, t, modes->cell(0).center()));
            QCoreApplication::sendEvent(modes, e.get());
        }
        note("library", w.mode() == Mode::Loupe && w.action(Act::Library)->isChecked());
        w.action(Act::Develop)->trigger();
        check("grid", why.empty(), why);
    }

    // drop
    {
        const fs::path folder = dir(scratch / L"drop"), two = dir(scratch / L"two");
        file(folder / L"b.ARW");
        file(folder / L"a.ARW");
        const fs::path c = file(two / L"c.ARW"), d = file(two / L"d.ARW"), notes = file(two / L"notes.txt");
        const auto drop = [&](const std::vector<fs::path>& paths) {
            QList<QUrl> urls;
            for (const fs::path& p : paths) urls.push_back(QUrl::fromLocalFile(QString::fromStdWString(p.wstring())));
            QMimeData mime;
            mime.setUrls(urls);
            QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w.canvas(), &enter);
            QDropEvent dropped(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w.canvas(), &dropped);
            return enter.isAccepted() && dropped.isAccepted();
        };
        const auto names = [&] {
            std::vector<std::wstring> v;
            for (const PhotoRef& r : w.source().photos) v.push_back(r.path.filename().wstring());
            return v;
        };
        bool drop_ok = drop({notes, folder}) && w.source().name == L"drop" &&
                       names() == std::vector<std::wstring>{L"a.ARW", L"b.ARW"} && at(0);
        drop_ok = drop_ok && drop({d, notes, c}) && w.source().name == L"two" &&
                  w.source().photos.size() == 2 && w.source().photos[0].path == normal_path(c) &&
                  w.source().photos[1].path == normal_path(d) && at(0);
        const QString title = w.windowTitle();
        drop_ok = drop_ok && drop({notes}) && w.status_is(Str::StatusNoPhotos) && w.source().name == L"two" &&
                  w.source().photos.size() == 2 && w.windowTitle() == title;
        check("drop", drop_ok);
    }

    // recent
    {
        QMenu* menu = nullptr;   // File › Recent Folders
        if (QMenu* f = w.menuBar()->actions().value(0) ? w.menuBar()->actions()[0]->menu() : nullptr)
            for (QAction* a : f->actions())
                if (a->menu() && a->text() == qs(tr(Str::MenuRecent))) menu = a->menu();
        const auto listed = [&] {
            std::vector<std::wstring> v;
            for (QAction* a : menu ? menu->actions() : QList<QAction*>()) v.push_back(a->text().toStdWString());
            return v;
        };
        std::string why;   // the parts that failed
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const auto same = [](const fs::path& a, const fs::path& b) {   // as Windows compares names: case-blind
            return QString::fromStdWString(a.wstring()).compare(QString::fromStdWString(b.wstring()),
                                                                Qt::CaseInsensitive) == 0;
        };
        const auto spelled_otherwise = [](const fs::path& p) {   // upper case, '/'
            std::wstring s = p.wstring();
            for (wchar_t& c : s) c = c == L'\\' ? L'/' : wchar_t(std::towupper(c));
            return fs::path(s);
        };
        w.set_recent_folders({});
        note("empty", menu && menu->actions().size() == 1 && !menu->actions()[0]->isEnabled() &&
                          listed() == std::vector<std::wstring>{std::wstring(tr(Str::RecentEmpty))});
        const fs::path parent = dir(scratch / L"recent");
        std::vector<fs::path> folders;   // normal paths, f01 .. f11
        for (int i = 1; i <= 11; ++i) {
            const fs::path f = dir(parent / std::format(L"f{:02}", i));
            file(f / L"x.ARW");
            folders.push_back(normal_path(f));
            w.open_folder(f);
        }
        std::vector<fs::path> want_list(folders.rbegin(), folders.rend() - 1);   // f11 .. f02
        std::vector<std::wstring> want_menu;
        for (const fs::path& f : want_list) want_menu.push_back(f.wstring());
        note("ten", w.recent_folders() == want_list && listed() == want_menu);
        // f05 again, spelled in upper case with '/' (fix round 1): on top once, as it was spelled now
        w.open_folder(spelled_otherwise(folders[4]));
        const std::vector<fs::path>& r = w.recent_folders();
        note("again", r.size() == 10 && same(r.front(), folders[4]) && r.front() != folders[4] &&
                          std::count_if(r.begin(), r.end(), [&](const fs::path& p) { return same(p, folders[4]); }) ==
                              1 &&
                          listed().front() == r.front().wstring());
        // P9-R26: the open catalog keeps the list (read back with Qt's own JSON reader)
        {
            QFile json(QString::fromStdWString((o.data_dir / L"catalog.json").wstring()));
            const QJsonObject j = json.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(json.readAll()).object()
                                                                 : QJsonObject();
            std::vector<fs::path> kept;
            for (const QJsonValue v : j.value(QStringLiteral("recent_folders")).toArray())
                kept.emplace_back(v.toString().toStdWString());
            note("catalog", !kept.empty() && kept == w.recent_folders());
        }
        // app.json's list made one shape (fix round 1): '/' and a '\' at the end, the same in upper case, another
        w.set_recent_folders(
            {fs::path(folders[1].generic_wstring() + L"/"), spelled_otherwise(folders[1]), folders[2]});
        note("restore", w.recent_folders() == std::vector<fs::path>{folders[1], folders[2]});
        std::vector<fs::path> gone = {normal_path(scratch / L"gone"), folders[2]};   // the first never made
        w.set_recent_folders(gone);
        if (menu && !menu->actions().isEmpty()) menu->actions()[0]->trigger();
        note("gone", w.status() == std::wstring(tr(Str::ErrorFolder)) + gone.front().wstring() &&
                         w.recent_folders() == gone);
        // fix round 1, P9-R26: a catalog.json that cannot be written (held open without delete sharing, as by another
        // program): after the open, the info line still says so; the file as it was
        {
            const fs::path json = o.data_dir / L"catalog.json";
            std::ifstream hold(json, std::ios::binary);
            const std::string before{std::istreambuf_iterator<char>(hold), std::istreambuf_iterator<char>()};
            w.open_folder(folders[3]);
            std::ifstream after(json, std::ios::binary);
            note("save_error", w.source().name == L"f04" && w.status().starts_with(tr(Str::ErrorCatalogSave)) &&
                                   std::string{std::istreambuf_iterator<char>(after),
                                               std::istreambuf_iterator<char>()} == before);
        }
        check("recent", why.empty(), why);
    }

    // f4, close_busy and late (plan 9 task 6)
    {
        const uint64_t before = w.loader()->decodes();   // nothing held, nothing decoding (text files since single)
        w.open_files(o.photos);
        w.show_index(2);
        const uint64_t g = w.generation();
        const bool shown = loaded(g, 20);
        const uint64_t d = decodes_at(frame(g, JobKind::Load));
        check("f4", shown && d == before + 1, std::format("decodes={}->{}", before, d));
        const bool busy = shown && pump_until([&] { return w.loader()->decodes() > d; },
                                              Clock::now() + std::chrono::seconds(5));   // a neighbour's decode began
        press(Qt::Key_Right);
        const std::vector<FrameTimes> log = w.renderer()->frames();
        const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
        const uint64_t previews = w.loader()->ae_previews();   // P11-R8: every open and read-ahead of this test
        const Clock::time_point t = Clock::now();
        w.close();   // returns once both threads are gone (stop_rendering)
        const double close_ms = ms_of(Clock::now() - t);
        const bool closed = w.closed() && close_ms <= 5000;
        std::set<uint64_t> loads;   // the generations whose Load is logged so far
        bool late = false;
        for (const FrameTimes& f : log) {
            if (f.kind == JobKind::Load) loads.insert(f.generation);
            late = late || (f.kind == JobKind::Preview && loads.contains(f.generation));
        }
        check("late", !late);
        // P11-R8 (Task 4 ruling): with auto exposure off nothing makes an ae_preview, opened or read ahead
        check("no_ae_preview", o.auto_exposure || o.scene_engaged || previews == 0, std::format("{}", previews));
        records += std::format(" ae_previews={}", previews);
        check("close_busy", busy && closed, std::format("busy={},close_ms={:.0f}", busy, close_ms));
        records += std::format(" close_ms={:.0f} device_peak_mib={:.1f} budget_usage_mib={:.1f} "
                               "peak_working_set_mib={:.1f}",
                               close_ms, stats.device_peak_mib, stats.budget_usage_mib, peak_working_set_mib());
    }

    check("config", config_stamp() == stamp_before);
    tidy();
    records += o.auto_exposure ? " auto_exposure=on" : " auto_exposure=off";
    if (o.scene_engaged) records += " scene_engaged=yes";
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
