#include <QAction>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QMenu>
#include <QKeySequence>
#include <QScrollBar>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <map>
#include <unordered_map>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/style.hpp"
#include "app/thumb_strip.hpp"
#include "app/thumbs.hpp"
#include "display/display_color.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

// --selftest-folder <dir> --data-dir <d> [--out <png>] [--current <file name>] (plan 9 task 5: P9-R14, F10, F11, F20,
// F22, F26), <dir> being the CC0 samples (read-only), <d> a test catalog (P9-R26). The window is 1,100 x 700 with both
// panels from the start; its thumbnail cache is <d>\previews, cold (run_selftest cleaned it). The test's own files go
// under <d>\scratch and are deleted at the end by their exact names (a folder only when empty). Checks, in order:
// - list: open_folder's time (list_ms, recorded), the strip's head "<folder> · <N> photos · <first> (1/<N>)";
// - visible_first (F10; Task 6 fix round 1): the starts held from before the open, so each of the kWorkers workers
//   takes one key and waits in on_thumb_start (no further start can happen): those kWorkers keys are all visible
//   cells' (kWorkers <= K, the visible cells, < N); then the starts let go;
// - thumbs: every cell drawn with its thumbnail or "No preview" within 10 s of the open (the counts on the line);
// - thumb_lut (P9-R28, Task 7b fix round 1): the first visible picture cell's middle pixel a, as the window draws it;
//   the strip given an inverting LUT (identity_lut(2) with every rgb 1 - v: tetrahedral is exact) draws 255 - a in
//   each channel within 1, then none again draws a exactly, and the cache's bytes for that photo are unchanged;
// - strip: the current cell's frame in selectionFrame on each side within 2 device px of its edge, none on the next
//   cell; a press on cell 2 opens it; Right to the last photo shows its cell whole (the strip scrolled); a wheel notch
//   up scrolls it back, one down to the end again;
// - switch_folder (F11, F26): the catalog closed (a new cache in memory only) while four thumbnails are held at their
//   start (the rest queued), a folder holding a text x.ARW opened, the four let go: every thumbnail started after the
//   open and every key handed to the strip after it is x.ARW's, and its cell shows "No preview" ink;
// - f6: F6 hides the strip, the canvas kStripHeight + kCardGap taller; F6 shows it again; Shift+Tab hides the left and
//   right cards and the strip, again shows all three. A key goes Qt's shortcut way: a ShortcutOverride to the focus
//   widget, else the action with that key fires (Qt fires no shortcut in a window that is not active);
// - ui_gap_ms: from opening the folder again (its thumbnails made again) through ten jumps of the strip to its end,
//   100 ms apart, the longest gap of a 10 ms timer <= 100 ms;
// - grid_rows (P9-R15, F13): G at 1,100 x 700 with the left card shown: the canvas hidden, the middle card 508 wide (Info card at the right),
//   4 columns of kGridCell, ceil(N / 7) rows; a press on cell 2 opens it, framed there (not 3), the strip's current
//   too; Down a row (9), Down again nothing past the last row (9), Up a row (2); E, the folder opened again, G: the
//   grid shown at the same size draws its cells from the cache within 2 s (shown_again). The columns and the card's
//   width on the line;
// - grid_lut (P9-R28 on the grid, Task 7b review M4): thumb_lut's check on the grid's first whole picture cell;
// - grid_scroll (P9-R15; Task 5 review: the grid keeps ~600 cells): over the work area, a folder of at least 1,200
//   photos (the CC0 samples, with manifest.json: <d>\scratch\big of hard links to its photos named 0001_<name> ...,
//   deleted at the end by their exact names, the folder not written, neither folder a link (data_dir_refusal); any
//   other folder itself), both strips through a 65-node LUT from the open on (review I1: the real app on a monitor with
//   a profile), its grid jumped to its end in 20 steps 100 ms apart, its last screen drawn within 10 s (fill_ms); Home
//   and End twice, 300 ms apart (jump_gap_ms); with the screen drawn again, another 65-node LUT set on the grid: in that
//   event the first cell in view drawn again but not every cell kept, later all (lut_event = drawn then / later); then
//   none on both. The longest gap of a 10 ms timer through all of it <= 100 ms (ui_gap_ms); each part's recorded
//   (scroll_gap_ms, jump_gap_ms, lut_gap_ms), and the thumbnails handed to the window in the longest (gap_readies,
//   plan 9 task 10); ready_first: in that LUT event a thumbnail finished for the last visible cell (thumb_ready) is
//   drawn within 3 fill runs, ahead of the kept cells waiting (plan 9 task 10). With --out, the grid's
//   picture beside it (X-grid.png; refused like --out when it exists): --current's photo past the folder's middle
//   current and in view, every cell in view drawn, its Load run (unshown); then the folder opened again in Develop;
// - config: the user's app.json, edits\, cache\thumbs\ and default catalog untouched; written: the folder's listing the
//   same (F22).
// --out (F20; an existing file is refused before anything): the window over the work area, --current's photo (by file
// name; the first without it) opened, its film render and every cell drawn, fitted, the window picture saved (the
// grid's picture: grid_scroll).
// The owner's folders (plan 9 task 10, P9-R19, P9-R21: a <dir> without manifest.json, read only) take another script
// over the work area, both strips through a 65-node LUT from the start (the monitor's on this PC), the UI thread's
// longest gap of a 10 ms timer watched by phase from the open through the warm open:
// - list (count and the folder's files recorded, F29), visible_first as above;
// - first_page: the strip's cells in view drawn (first_page_ms: from the open, visible_first's start hold taken out),
//   the first photo's preview and film render (first_preview_ms / first_film_ms), the catalog's previews\ empty (cold);
// - strip_end: the strip to its end in 20 jumps, 100 ms apart, its last screen drawn;
// - grid_scroll as above (G first; 40 jumps; the folder itself, already open); then Develop;
// - steps: Right ten times, 600 ms apart: each step's preview and film render (step_preview_ms / step_film_ms, the
//   medians and how many came); hold: Right auto-repeated every 33 ms for 1 s, the last photo's film render after the
//   let-go (hold_film_ms) and the decodes recorded;
// - warm: the folder opened again: list_ms, first_page_ms, first_preview_ms, first_film_ms (warm);
// - ui_gap_ms <= 100 (the phases' gaps recorded); then, recorded only: previews_mib (the catalog's previews\: its files
//   and size), all_thumbs_ms (the catalog closed, a memory-only cache wished every photo at once: until each came; the
//   app itself makes only the cells in view and a screen either side, P9-R8) with each extension's pictures and
//   errors; with --gates, peak_working_set_mib <= 4,096 and budget_usage_mib <= 6,144 (P9-R19); then, recorded only,
//   other_open: the first photo of another extension than the first photo's opened (its film render or its load
//   error; K:'s DNGs); config and written as above.
// Exit 0 when every check passes, else 1.
int selftest_folder(const Options& o) {
    if (o.data_dir.empty()) {   // the cache and the test's files go under it: never the working folder
        print_line("selftest-folder: --data-dir missing", o.report);
        return 1;
    }
    // P9-R15: the grid's picture beside --out, X-grid.png
    const fs::path grid_out =
        o.out.empty() ? fs::path() : o.out.parent_path() / (o.out.stem().wstring() + L"-grid" + o.out.extension().wstring());
    for (const fs::path& p : {o.out, grid_out})
        if (!p.empty() && fs::exists(p)) {
            print_line("selftest-folder: --out exists: " + u8(p), o.report);
            return 1;
        }
    const fs::path folder = normal_path(o.photo);
    const bool cc0 = fs::exists(folder / L"manifest.json");   // the CC0 samples (as tests/CMakeLists.txt finds them)
    const auto listed_before = listing(folder);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(160);
    std::string line = "selftest-folder:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& detail = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : "=WRONG") + (detail.empty() ? "" : "(" + detail + ")");
        all = all && ok;
    };

    // The thumbnails' starts, on the worker threads. While `hold` a start waits in it until let go (5 s at most).
    struct Starts {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<std::string> keys;
        Clock::time_point first{};   // the first start
        bool hold = false;
    } starts;
    const auto started = [&] {
        std::lock_guard lk(starts.mu);
        return starts.keys;
    };
    const auto hold = [&](bool on) {
        {
            std::lock_guard lk(starts.mu);
            starts.hold = on;
        }
        starts.cv.notify_all();
    };
    std::vector<std::string> handed;   // the keys the window handed to the strip (F11)
    uint64_t loaded = 0;               // the newest generation whose film render was presented
    Clock::time_point last_view{};
    const fs::path scratch = o.data_dir / L"scratch", x_dir = scratch / L"x", x_file = x_dir / L"x.ARW";

    MainWindow w(/*activate=*/false);   // after what its hooks touch: the cache's threads may call them until it goes
    w.on_thumb_start = [&starts](const std::string& key) {
        std::unique_lock lk(starts.mu);
        if (starts.keys.empty()) starts.first = Clock::now();
        starts.keys.push_back(key);
        starts.cv.wait_for(lk, std::chrono::seconds(5), [&] { return !starts.hold; });
    };
    w.on_thumb_ready = [&](const std::string& key) { handed.push_back(key); };
    w.on_frame = [&](const FrameTimes& f) {
        if (f.kind == JobKind::Load && f.width > 0) loaded = std::max(loaded, f.generation);
        if (f.kind == JobKind::View) last_view = std::max(last_view, f.event);
    };
    if (!w.open_catalog(o.data_dir, true)) {   // P9-R26: its thumbnails in <d>\previews
        print_line("selftest-folder: catalog: " + narrow(w.catalog_problem()), o.report);
        return 1;
    }
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-folder: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    const RealMouseGuard guard(&w);
    if (cc0) w.resize(theme::kMinWidth, theme::kMinHeight);
    w.show();
    if (!cc0) cover_work_area(w);   // the owner's folders: his window over the work area
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    settle(200);   // laid out (the CC0 samples at 1,100 x 700)
    ThumbStrip* strip = w.filmstrip();
    ThumbStrip* grid = w.grid();
    // The monitor's LUT on this PC (P9-R28, Task 9 review I1): grid_scroll's; the owner's folders from the start
    const auto monitor_lut = std::make_shared<const display::DisplayLut>(display::identity_lut(65));
    if (!cc0) {
        grid->set_lut(monitor_lut);
        strip->set_lut(monitor_lut);
    }
    const auto filled = [&] {
        for (size_t i = 0; i < w.source().photos.size(); ++i)
            if (strip->cell(i) == ThumbStrip::Cell::Waiting) return false;
        return true;
    };
    const auto press = [&](QKeyCombination k, bool repeat = false) {   // repeat: an auto-repeated press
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
        for (size_t a = 0; a <= size_t(Act::About); ++a)
            if (w.action(Act(a))->isEnabled() && w.action(Act(a))->shortcuts().contains(QKeySequence(k)))
                w.action(Act(a))->trigger();
    };
    // A cell's place in the window picture (device px); `box` in the strip
    const auto device_rect = [&](const Box& box, double dpr) { return device_box(strip, box, dpr); };
    // Every cell of s in view drawn with its thumbnail or "No preview" (P9-R15: they are scaled a few at a time)
    const auto screen_filled = [&](const ThumbStrip* s) {
        const auto [a, b] = visible_cells(s->layout(), s->scroll(), s->width(), s->height());
        for (size_t i = a; i < b; ++i)
            if (s->cell(i) == ThumbStrip::Cell::Waiting) return false;
        return a < b;
    };
    // thumb_lut, grid_lut (P9-R28): the first cell of s wholly in view with a picture: its middle pixel a, as the
    // window draws it; s given an inverting LUT (identity_lut(2) with every rgb 1 - v: tetrahedral is exact) draws 255 - a
    // in each channel within 1, then none again draws a exactly, and the cache's bytes for that photo are unchanged.
    // Setting it asks the cache again (fix round 1, M1: on_wish). Empty when so, else what differed. The cells are scaled
    // again a few at a time (P9-R15): waited for.
    const auto lut_check = [&](ThumbStrip* s) -> std::string {
        std::string why;
        size_t i = 0;
        const auto whole = [&](size_t k) {
            const Box c = s->cell_rect(k);
            return c.x >= 0 && c.y >= 0 && c.x + c.w <= s->width() && c.y + c.h <= s->height();
        };
        const size_t count = w.source().photos.size();
        while (i < count && !(s->cell(i) == ThumbStrip::Cell::Picture && whole(i))) ++i;
        if (i == count) return "no_picture";
        const std::string key = photo_key(w.source().photos[i]);
        const std::shared_ptr<const Thumb> t = s->cache().get(key);
        const std::vector<uint8_t> bytes = t ? t->bgra : std::vector<uint8_t>{};
        const auto centre = [&] {   // the cell's middle pixel as the window draws it, once it is drawn again
            pump_until([&] { return s->cell(i) == ThumbStrip::Cell::Picture; }, Clock::now() + std::chrono::seconds(5));
            const QImage img = window_image(w, w.devicePixelRatioF());
            return img.pixel(device_box(s, s->cell_rect(i), img.devicePixelRatio()).center()) & 0xFFFFFFu;
        };
        const uint32_t a = centre();
        auto inverting = std::make_shared<display::DisplayLut>(display::identity_lut(2));
        for (size_t k = 0; k < inverting->rgba.size(); ++k)
            if (k % 4 != 3) inverting->rgba[k] = 1 - inverting->rgba[k];
        const std::function<void()> wish = s->on_wish;   // fix round 1 (M1): a new LUT asks the cache again
        size_t wishes = 0;
        s->on_wish = [&] {
            ++wishes;
            if (wish) wish();
        };
        s->set_lut(inverting);
        s->on_wish = wish;
        if (wishes == 0) why += "no_wish";
        const uint32_t b = centre();
        s->set_lut(nullptr);
        const uint32_t c = centre();
        bool inverted = true;
        for (const int sh : {16, 8, 0})
            inverted = inverted && std::abs(int((b >> sh) & 255u) - (255 - int((a >> sh) & 255u))) <= 1;
        const std::shared_ptr<const Thumb> again = s->cache().get(key);
        const auto hex = [](uint32_t v) { return QColor(QRgb(v)).name().toStdString(); };
        if (!inverted) why += std::string(why.empty() ? "" : ",") + "inverted=" + hex(b) + "/from" + hex(a);
        if (c != a) why += std::string(why.empty() ? "" : ",") + "back=" + hex(c) + "/was" + hex(a);
        if (!t || !again || again->bgra != bytes) why += std::string(why.empty() ? "" : ",") + "cache";
        return why;
    };

    // The owner's folders: what is recorded after the checks; generation g's first frame of kind k shown, ms after
    // `from` (the frame log; -1: none); the UI thread's longest gap by phase (a 10 ms timer, from the open)
    std::string records;
    const auto shown_ms = [&](uint64_t g, JobKind k, Clock::time_point from) {
        for (const FrameTimes& f : w.renderer()->frames())
            if (f.generation == g && f.kind == k && f.presented != Clock::time_point{})
                return ms_of(f.presented - from);
        return -1.0;
    };
    const auto text = [](double ms) { return ms < 0 ? std::string("none") : std::format("{:.1f}", ms); };
    // g's film render shown within 60 s of `from`, and in the frame log (it goes there after the frame event)
    const auto film_shown = [&](uint64_t g, Clock::time_point from) {
        return pump_until([&] { return loaded >= g; }, from + std::chrono::seconds(60)) &&
               pump_until([&] { return shown_ms(g, JobKind::Load, from) >= 0; },
                          Clock::now() + std::chrono::seconds(2));
    };
    std::vector<std::pair<std::string, double>> phases{{"open", 0.0}};
    Clock::time_point beat = Clock::now();
    QTimer beats;
    beats.setTimerType(Qt::PreciseTimer);
    QObject::connect(&beats, &QTimer::timeout, [&] {
        const Clock::time_point now = Clock::now();
        phases.back().second = std::max(phases.back().second, ms_of(now - beat));
        beat = now;
    });
    if (!cc0) beats.start(10);

    // list
    hold(true);   // visible_first: the first kWorkers starts wait in on_thumb_start
    const Clock::time_point opened = Clock::now();
    w.open_folder(folder);
    const double list_ms = ms_of(Clock::now() - opened);
    const size_t n = w.source().photos.size();
    const uint64_t g_open = w.generation();
    if (!cc0) records += std::format(" count={} files={}", n, listed_before.size());   // F29: recorded, not a gate
    {
        const QString sep = QStringLiteral(" · "), count = QString::fromStdWString(count_text(n));
        const QString want = QString::fromStdWString(folder.filename().wstring()) + sep +
                             qtr(Str::StripPhotos).arg(count) + sep +
                             QString::fromStdWString(n ? w.source().photos[0].path.filename().wstring() : L"") +
                             QStringLiteral(" (1/") + count + u')';
        char ms[32];
        std::snprintf(ms, sizeof ms, "list_ms=%.1f", list_ms);
        check("list", ready && (cc0 ? n == 12 : n > 0) && QString::fromStdWString(w.strip_card()->head()) == want,
              std::string(ms) + ",n=" + std::to_string(n));
    }

    // visible_first (F10). A worker reports its start after it lets the cache's lock go, so the order of the reports
    // is not the order the keys were taken in (Task 5 review); held, each worker has taken exactly one key, the first
    // kWorkers of the wish, as a set (Task 6 fix round 1).
    Clock::time_point released{};
    {
        const std::vector<std::string> visible = strip->visible_keys();
        const size_t k = visible.size();
        const bool came = pump_until([&] { return started().size() >= ThumbCache::kWorkers; },
                                     Clock::now() + std::chrono::seconds(10));
        settle(50);   // a fifth start would have come by now
        const std::vector<std::string> s = started();
        hold(false);
        released = Clock::now();
        const bool all_visible = std::all_of(s.begin(), s.end(), [&](const std::string& key) {
            return std::find(visible.begin(), visible.end(), key) != visible.end();
        });
        check("visible_first",
              came && s.size() == ThumbCache::kWorkers && all_visible && k >= ThumbCache::kWorkers && k < n,
              "K=" + std::to_string(k) + ",starts=" + std::to_string(s.size()));
    }

    // first_page (the owner's folders, cold): the strip's cells in view drawn, less visible_first's start hold (the
    // workers waited from the first start to the release); the first photo's preview and film render
    if (!cc0) {
        const bool drawn = pump_until([&] { return screen_filled(strip); }, opened + std::chrono::seconds(60));
        const Clock::time_point at = Clock::now();
        const bool film = film_shown(g_open, opened);
        Clock::time_point first;
        {
            std::lock_guard lk(starts.mu);
            first = starts.first;
        }
        const double held = first != Clock::time_point{} && released > first ? ms_of(released - first) : 0.0;
        records += std::format(" list_ms={:.1f} first_page_ms={:.0f} start_hold_ms={:.0f} first_preview_ms={} "
                               "first_film_ms={}",
                               list_ms, ms_of(at - opened) - held, held,
                               text(shown_ms(g_open, JobKind::Preview, opened)),
                               text(shown_ms(g_open, JobKind::Load, opened)));
        check("first_page", drawn && film);
    }

    // thumbs
    if (cc0) {
        const bool all_drawn = pump_until(filled, opened + std::chrono::seconds(10));
        size_t pictures = 0, none = 0;
        for (size_t i = 0; i < n; ++i) {
            pictures += strip->cell(i) == ThumbStrip::Cell::Picture;
            none += strip->cell(i) == ThumbStrip::Cell::NoPreview;
        }
        char ms[32];
        std::snprintf(ms, sizeof ms, "%.0f", ms_of(Clock::now() - opened));
        check("thumbs", all_drawn && pictures + none == n,
              "pictures=" + std::to_string(pictures) + ",no_preview=" + std::to_string(none) + ",ms=" + ms);
    }

    // thumb_lut (P9-R28, Task 7b fix round 1 M1)
    if (cc0) {
        const std::string why = lut_check(strip);
        check("thumb_lut", why.empty(), why);
    }

    // strip
    if (cc0) {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const auto framed = [&](const QImage& img, size_t i) { return cell_framed(img, *strip, i); };
        const QImage img = window_image(w, w.devicePixelRatioF());
        note("frame", w.current() == 0 && framed(img, 0) && !framed(img, 1));
        const Box c = strip->cell_rect(2);
        const QPointF centre(c.x + c.w / 2.0, c.y + c.h / 2.0);
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(strip, t, centre));
            QCoreApplication::sendEvent(strip, e.get());
        }
        note("press", w.current() == 2 && w.photo() == w.source().photos[2].path &&
                          framed(window_image(w, w.devicePixelRatioF()), 2));
        for (size_t i = w.current(); i + 1 < n; ++i) press(Qt::Key_Right);
        const Box last = strip->cell_rect(n - 1);
        note("end", w.current() == n - 1 && strip->scroll() > 0 && last.x >= 0 && last.x + last.w <= strip->width());
        // The wheel scrolls the strip across: a notch up goes back, a notch down to the end again
        const auto wheel = [&](int dy) {
            const QPointF at(strip->width() / 2.0, strip->height() / 2.0);
            QWheelEvent e(at, strip->mapToGlobal(at), QPoint(), QPoint(0, dy), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(strip, &e);
            return strip->scroll();
        };
        const int end = strip->scroll(), up = wheel(120), down = wheel(-120);
        note("wheel", up < end && down == end);
        check("strip", why.empty(), why);
    }

    // strip_bar, context_menu, copy_path (owner 2026-11-26, spec 6.70 1 and 3): the strip's bar kStripScrollBar thick and
    // shown (the strip overflows at 1,100 wide), no visible cell under it, the right panel's bar still kScrollBar; a
    // right press on cell 1 (the strip scrolled back) makes it the current photo and hands popup_menu (a recorder here)
    // the cell's menu: Export…, Show in Explorer, a rule, Copy File Path, in this language; one on the gap between two
    // cells nothing; Copy File Path puts the photo's native path on the clipboard. Show in Explorer is not triggered
    // (it would open a real window).
    if (cc0) {
        QScrollBar* bar = strip->scroll_bar();
        bar->setValue(0);
        settle(100);
        const auto under_bar = [&](const ThumbStrip* t) {
            const auto [a, b] = visible_cells(t->layout(), t->scroll(), t->width(), t->height());
            for (size_t i = a; i < b; ++i) {
                const Box c = t->cell_rect(i);
                if (QRect(c.x, c.y, c.w, c.h).intersects(t->scroll_bar()->geometry())) return true;
            }
            return false;
        };
        const int panel_bar = w.adjustments().verticalScrollBar()->width();
        check("strip_bar", bar->isVisible() && bar->maximum() > 0 && bar->height() == theme::kStripScrollBar &&
                               !under_bar(strip) && panel_bar == theme::kScrollBar,
              std::format("bar_h={},panel_bar={}", bar->height(), panel_bar));

        std::vector<std::pair<QMenu*, QPoint>> popups;
        w.popup_menu = [&popups](QMenu& m, QPoint g) { popups.emplace_back(&m, g); };
        const auto right_press = [&](const QPointF& at) {
            QMouseEvent e(QEvent::MouseButtonPress, at, strip->mapToGlobal(at), Qt::RightButton, Qt::RightButton,
                          Qt::NoModifier);
            QCoreApplication::sendEvent(strip, &e);
        };
        const Box c1 = strip->cell_rect(1);
        const size_t before = w.current();
        right_press(QPointF(c1.x + c1.w + theme::kCellGap / 2.0, c1.y + c1.h / 2.0));   // the gap after cell 1
        const bool none = popups.empty() && w.current() == before;
        right_press(QPointF(c1.x + c1.w / 2.0, c1.y + c1.h / 2.0));
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        note("gap", none);
        note("current", w.current() == 1 && strip->current() == 1u);
        note("popup", popups.size() == 1);
        const QList<QAction*> items = popups.size() == 1 ? popups[0].first->actions() : QList<QAction*>();
        // plan 14c task 3: a rule and the Add to Collection submenu after Copy File Path
        // plan 16 task 3: a rule and Create / Remove Virtual Copy after it; 2026-12-14: and Remove from Catalog
        // plan 28 task 5: Locate… after Show in Explorer (on for a missing photo only, so off here)
        note("items", items.size() == 11 && items[0] == w.action(Act::Export) && items[1] == w.action(Act::ShowInExplorer) &&
                          items[2]->text() == qtr(Str::ActLocate) && !items[2]->isEnabled() &&
                          items[3]->isSeparator() && !items[4]->isSeparator() && items[5]->isSeparator() && items[6]->menu() &&
                          items[6]->text() == qtr(Str::MenuAddToCollection) && items[7]->isSeparator() &&
                          items[8] == w.action(Act::CreateVirtualCopy) && items[9] == w.action(Act::RemoveVirtualCopy) && items[10] == w.action(Act::RemoveFromCatalog));
        if (items.size() == 11) {
            note("texts", items[0]->text() == qtr(Str::ActExport) && items[1]->text() == qtr(Str::ThumbShowInExplorer) &&
                              items[4]->text() == qtr(Str::ThumbCopyPath));
            note("export_keys", items[0]->shortcuts() == QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_E)});
            note("explorer_enabled", items[1]->isEnabled());
            const QString want = QDir::toNativeSeparators(QString::fromStdWString(w.source().photos[1].path.wstring()));
            QGuiApplication::clipboard()->clear();
            items[4]->trigger();
            check("copy_path", QGuiApplication::clipboard()->text() == want, want.toStdString());
        } else {
            check("copy_path", false, "no menu");
        }
        w.popup_menu = nullptr;
        check("context_menu", why.empty(), why);
    }

    // switch_folder (F11, F26)
    if (cc0) {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        fs::create_directories(x_dir);
        std::ofstream(x_file, std::ios::binary) << "This is a text file, not a RAW.\n";
        hold(true);
        const size_t before = started().size();
        w.close_catalog();   // memory only, empty: the folder's thumbnails are made again
        note("held", pump_until([&] { return started().size() >= before + ThumbCache::kWorkers; },
                                Clock::now() + std::chrono::seconds(10)));
        settle(50);
        const size_t mark = started().size();
        note("four", mark == before + ThumbCache::kWorkers);
        handed.clear();
        w.open_folder(x_dir);
        hold(false);
        const std::string x_key = w.source().photos.size() == 1 ? photo_key(w.source().photos[0]) : std::string();
        note("x_opened", !x_key.empty());
        note("no_preview", pump_until([&] { return strip->cell(0) == ThumbStrip::Cell::NoPreview; },
                                      Clock::now() + std::chrono::seconds(10)));
        settle(500);   // the four let go finish and come to the window
        const std::vector<std::string> after = started();
        note("starts", after.size() > mark && std::all_of(after.begin() + ptrdiff_t(mark), after.end(),
                                                          [&](const std::string& k) { return k == x_key; }));
        note("handed", !handed.empty() &&
                           std::all_of(handed.begin(), handed.end(), [&](const std::string& k) { return k == x_key; }));
        const QImage img = window_image(w, w.devicePixelRatioF());
        const Box c0 = strip->cell_rect(0);   // P14b-R13: the picture's square, the footer is under it
        const QRect plot = device_rect(fit_in({c0.x, c0.y, c0.w, c0.w}, theme::kCellPad, 3, 2), img.devicePixelRatio());
        note("ink", ink_of(img, plot.adjusted(1, 1, -1, -1), QColor(QRgb(style::ui().plot)).rgb()).rows > 0);
        check("switch_folder", why.empty(), why);
    }

    // f6
    if (cc0) {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const int h0 = w.canvas()->height();
        press(Qt::Key_F6);
        settle(100);
        note("hide", !strip->isVisible() && !w.action(Act::Filmstrip)->isChecked() &&
                         w.canvas()->height() == h0 + theme::kStripHeight + theme::kCardGap);
        press(Qt::Key_F6);
        settle(100);
        note("show", strip->isVisible() && w.action(Act::Filmstrip)->isChecked() && w.canvas()->height() == h0);
        press(Qt::SHIFT | Qt::Key_Tab);
        settle(100);
        note("all_hide", !w.left_panel()->isVisible() && !w.right_panel()->isVisible() && !strip->isVisible());
        press(Qt::SHIFT | Qt::Key_Tab);
        settle(100);
        note("all_show", w.left_panel()->isVisible() && w.right_panel()->isVisible() && strip->isVisible() &&
                             w.canvas()->height() == h0);
        check("f6", why.empty(), why + (why.empty() ? "" : ",h0=" + std::to_string(h0)));
    }

    // ui_gap_ms
    if (cc0) {
        double gap = 0;
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            gap = std::max(gap, ms_of(now - last));
            last = now;
        });
        tick.start(10);
        w.open_folder(folder);
        QScrollBar* bar = strip->scroll_bar();
        for (int k = 1; k <= 10; ++k) {
            settle(100);
            bar->setValue(bar->maximum() * k / 10);
        }
        settle(100);
        tick.stop();
        char ms[32];
        std::snprintf(ms, sizeof ms, "%.1f", gap);
        check("ui_gap_ms", gap <= 100 && bar->value() == bar->maximum() && bar->maximum() > 0, ms);
    }

    // strip_end (the owner's folders): the strip to its end in 20 jumps, 100 ms apart, its last screen drawn
    if (!cc0) {
        phases.emplace_back("strip", 0.0);
        QScrollBar* bar = strip->scroll_bar();
        for (int k = 1; k <= 20; ++k) {
            settle(100);
            bar->setValue(bar->maximum() * k / 20);
        }
        const Clock::time_point at_end = Clock::now();
        const bool drawn = pump_until([&] { return screen_filled(strip); }, at_end + std::chrono::seconds(10));
        check("strip_end", drawn && bar->maximum() > 0 && bar->value() == bar->maximum(),
              std::format("fill_ms={:.0f}", ms_of(Clock::now() - at_end)));
    }

    // grid_rows (P9-R15, F13)
    if (cc0) {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        w.set_mode(Mode::Grid);   // Library's (G keeps the side the user is on)
        settle(100);
        const GridLayout& g = grid->layout();
        const size_t cols = size_t(std::max(1, g.cols));
        note("layout", w.mode() == Mode::Grid && w.left_panel()->isVisible() && !w.canvas()->isVisible() &&
                           w.middle_card()->width() == 508 && g.cols == 4 &&   // plan 14c task 7: Library's right card (Info, 318 wide) shows in Grid (the card is narrower than before)
                            g.cell == theme::kGridCell &&
                           size_t(g.rows) == (n + cols - 1) / cols);
        const Box c = grid->cell_rect(2);
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(grid, t, QPointF(c.x + c.w / 2.0, c.y + c.h / 2.0)));
            QCoreApplication::sendEvent(grid, e.get());
        }
        const QImage img = window_image(w, w.devicePixelRatioF());
        note("press", w.current() == 2 && grid->current() == 2u && strip->current() == 2u &&
                          cell_framed(img, *grid, 2) && !cell_framed(img, *grid, 3));
        // Down a row while there is one below, else nothing (12 photos: 9, then 9 again); Up a row
        const size_t down = 2 + cols < n ? 2 + cols : 2, again = down + cols < n ? down + cols : down;
        press(Qt::Key_Down);
        note("down", w.current() == down && grid->current() == down);
        press(Qt::Key_Down);
        note("end", w.current() == again);
        press(Qt::Key_Up);
        note("up", w.current() == (again >= cols ? again - cols : again));
        const std::string laid = "cols=" + std::to_string(g.cols) + ",card=" + std::to_string(w.middle_card()->width());
        // E, the folder opened again (the hidden grid's pictures dropped, none made while it is hidden), G: shown at the
        // same size (the right card hidden in both: no resize), its cells drawn from the cache within 2 s (showEvent)
        const QSize size = grid->size();
        press(Qt::Key_E);
        w.open_folder(folder);
        settle(100);
        press(Qt::Key_G);
        note("shown_again", grid->size() == size && pump_until([&] { return screen_filled(grid); },
                                                                Clock::now() + std::chrono::seconds(2)));
        check("grid_rows", why.empty(), why + (why.empty() ? "" : ",") + laid);
    }

    // grid_lut (P9-R28 on the grid, Task 7b review M4): thumb_lut's check on the grid's cells
    if (cc0) {
        pump_until([&] { return screen_filled(grid); }, Clock::now() + std::chrono::seconds(10));
        const std::string why = lut_check(grid);
        check("grid_lut", why.empty(), why);
    }

    // grid_scroll (P9-R15; Task 5 review: the grid keeps ~600 cells, so their pictures are scaled a few ms at a time)
    std::vector<fs::path> links;   // made here, deleted at the end by their exact names
    const fs::path big_dir = scratch / L"big";
    {
        constexpr size_t kBig = 1200;
        const int jumps = cc0 ? 20 : 40;   // the owner's folders: 40 (plan 9 task 10)
        if (!cc0) {
            phases.emplace_back("grid", 0.0);
            w.set_mode(Mode::Grid);
        }
        cover_work_area(w);
        settle(300);
        std::string why;
        fs::path big = folder;
        // Only the CC0 samples (manifest.json, as tests/CMakeLists.txt finds them) get hard links, 0001_<name> ...: the
        // folder itself is not written. <d>\scratch and big are no link (data_dir_refusal: a junction or symbolic link
        // there, or on the way up to the build root, is refused before anything is made in it and again after).
        if (cc0 && n > 0) {
            const std::vector<PhotoRef> photos = w.source().photos;
            const auto refused = [&] { return data_dir_refusal(big_dir, build_root(), {folder}); };
            std::error_code ec;
            std::string no = refused();
            if (no.empty()) fs::create_directories(big_dir, ec);
            if (no.empty()) no = refused();
            for (size_t k = 1; no.empty() && k <= (kBig + n - 1) / n && !ec; ++k)
                for (const PhotoRef& p : photos) {
                    const fs::path link = big_dir / std::format(L"{:04}_{}", k, p.path.filename().wstring());
                    if (!fs::exists(link)) fs::create_hard_link(p.path, link, ec);   // else a run that died left it
                    if (ec) break;
                    links.push_back(link);
                }
            if (!no.empty()) why = "links:" + no;
            else if (ec) why = "links:" + ec.message();
            else big = big_dir;
        }
        // P9-R28 (review I1): the real app has the monitor's LUT on this PC, so every cell is scaled through one from
        // here to the end (both strips: the grid and the film strip). The owner's folders: set from the start, the
        // folder already open
        if (cc0) {
            grid->set_lut(monitor_lut);
            strip->set_lut(monitor_lut);
            w.open_folder(big);
        }
        const size_t m = w.source().photos.size();
        QScrollBar* bar = grid->scroll_bar();
        // The longest gap in each part: the jumps to the end and the fill, Home / End, the LUT events (plan 9 task 10:
        // where a gap is); and how many thumbnails were handed to the window within the longest gap
        double gap = 0, part_gap[3] = {0, 0, 0};
        int part = 0;
        size_t readies = 0, handed_then = handed.size();
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            const double ms = ms_of(now - last);
            if (ms > gap) readies = handed.size() - handed_then;
            gap = std::max(gap, ms);
            part_gap[part] = std::max(part_gap[part], ms);
            last = now;
            handed_then = handed.size();
        });
        tick.start(10);
        for (int k = 1; k <= jumps; ++k) {   // to the end in 20 (40) jumps, 100 ms apart
            settle(100);
            bar->setValue(bar->maximum() * k / jumps);
        }
        const Clock::time_point at_end = Clock::now();
        const bool filled = pump_until([&] { return screen_filled(grid); }, at_end + std::chrono::seconds(10));
        const double fill_ms = ms_of(Clock::now() - at_end);
        // Home and End twice, 300 ms apart: the cells kept there that the cache holds are scaled again; then another
        // monitor LUT (65 nodes, as build_display_lut's) and none on both: every kept cell scaled again
        part = 1;
        for (int r = 0; r < 2; ++r) {
            bar->setValue(0);
            settle(300);
            bar->setValue(bar->maximum());
            settle(300);
        }
        // Set with every cell in view drawn: in that same event the first cell in view is drawn again (the visible
        // first) but not every cell kept (a few ms of them per event); later all of them
        const bool refilled = pump_until([&] { return screen_filled(grid); }, Clock::now() + std::chrono::seconds(10));
        const auto drawn = [&] {
            size_t k = 0;
            for (size_t i = 0; i < m; ++i) k += grid->cell(i) != ThumbStrip::Cell::Waiting;
            return k;
        };
        const size_t first = visible_cells(grid->layout(), grid->scroll(), grid->width(), grid->height()).first;
        part = 2;
        grid->set_lut(std::make_shared<const display::DisplayLut>(display::identity_lut(65)));
        const bool first_now = grid->cell(first) != ThumbStrip::Cell::Waiting;
        const size_t now = drawn();
        // ready_first (plan 9 task 10): a thumbnail finished for a visible cell while the LUT's kept cells wait in the
        // fill goes ahead of them: the last visible cell, not drawn again yet, drawn within 3 fill runs of its
        // thumb_ready (behind the others it would take about one run per 15 cells)
        const size_t last_cell =
            visible_cells(grid->layout(), grid->scroll(), grid->width(), grid->height()).second - 1;
        const bool not_yet = grid->cell(last_cell) == ThumbStrip::Cell::Waiting;
        const size_t runs = grid->fills();
        grid->thumb_ready(photo_key(w.source().photos[last_cell]));
        const bool came = pump_until([&] { return grid->cell(last_cell) != ThumbStrip::Cell::Waiting; },
                                     Clock::now() + std::chrono::seconds(5));
        const size_t ready_runs = grid->fills() - runs;
        settle(500);
        const size_t later = drawn();
        if (cc0) {   // the owner's folders keep a monitor's LUT
            grid->set_lut(nullptr);
            strip->set_lut(nullptr);
        }
        settle(500);
        tick.stop();
        const bool ends = bar->maximum() > 0 && bar->value() == bar->maximum();
        const bool bounded = refilled && first_now && now < later;
        check("grid_scroll", why.empty() && m >= kBig && filled && ends && gap <= 100 && bounded,
              std::format("{}lut=on,ui_gap_ms={:.1f},fill_ms={:.0f},scroll_gap_ms={:.1f},jump_gap_ms={:.1f},"
                          "lut_gap_ms={:.1f},gap_readies={},n={},lut_event={}/{}{}{}{}{}",
                          why.empty() ? "" : why + ",", gap, fill_ms, part_gap[0], part_gap[1], part_gap[2], readies,
                          m, now, later,
                          first_now ? "" : ",not_visible_first", filled ? "" : ",not_filled", ends ? "" : ",not_end",
                          refilled ? "" : ",not_refilled"));
        check("ready_first", not_yet && came && ready_runs <= 3,
              std::format("cell={},waiting={},drawn={},fill_runs={}", last_cell, not_yet, came, ready_runs));
        {   // spec 6.70 1: the grid's bar, as the strip's, along its right
            QScrollBar* gb = grid->scroll_bar();
            const auto [ga, gz] = visible_cells(grid->layout(), grid->scroll(), grid->width(), grid->height());
            bool under = false;
            for (size_t i = ga; i < gz; ++i) {
                const Box c = grid->cell_rect(i);
                under = under || QRect(c.x, c.y, c.w, c.h).intersects(gb->geometry());
            }
            check("grid_bar", gb->isVisible() && gb->maximum() > 0 && gb->width() == theme::kStripScrollBar && !under,
                  std::format("bar_w={}", gb->width()));
        }
        // --out: the grid's picture, X-grid.png, with --current's photo past the middle of that folder current, in view
        if (!o.out.empty()) {
            size_t pick = m / 2;
            for (size_t i = m / 2; i < m; ++i)
                if (!o.current.empty() &&
                    w.source().photos[i].path.filename().wstring().ends_with(o.current.filename().wstring())) {
                    pick = i;
                    break;
                }
            w.show_index(pick);
            const uint64_t g = w.generation();
            const auto load_logged = [&] {   // unshown in the grid: in the frame log only
                const std::vector<FrameTimes> log = w.renderer()->frames();
                return std::any_of(log.begin(), log.end(),
                                   [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; });
            };
            bool ok = pump_until(load_logged, Clock::now() + std::chrono::seconds(60)) &&
                      pump_until([&] { return screen_filled(grid); }, Clock::now() + std::chrono::seconds(10));
            settle(300);   // the Navigator's picture of it
            ok = ok && window_image(w, w.devicePixelRatioF()).save(QString::fromStdWString(grid_out.wstring()));
            check("grid_window", ok, ok ? "saved" : "");
        }
        if (cc0) w.open_folder(folder);   // the folder again, in Develop, for --out's window picture
        w.action(Act::Develop)->trigger();
    }

    // The owner's folders (plan 9 task 10): steps, hold, warm, then (recorded only) previews and all thumbnails
    if (!cc0) {
        // steps: Right ten times, 600 ms apart, in Develop
        phases.emplace_back("steps", 0.0);
        settle(600);
        const size_t from = w.current();
        std::vector<std::pair<uint64_t, Clock::time_point>> pressed;
        for (int k = 0; k < 10; ++k) {
            const Clock::time_point t = Clock::now();
            press(Qt::Key_Right);
            pressed.emplace_back(w.generation(), t);
            settle(600);
        }
        std::vector<double> previews, films;
        for (const auto& [g, t] : pressed) {
            if (const double p = shown_ms(g, JobKind::Preview, t); p >= 0) previews.push_back(p);
            if (const double f = shown_ms(g, JobKind::Load, t); f >= 0) films.push_back(f);
        }
        check("steps", w.current() == from + 10, std::format("{}->{}", from, w.current()));
        records += std::format(" step_preview_ms={} (max {}, {}/10) step_film_ms={} (max {}, {}/10)",
                               text(median_of(previews)), text(percentile(previews, 1.0)), previews.size(),
                               text(median_of(films)), text(percentile(films, 1.0)), films.size());

        // hold: Right auto-repeated every 33 ms for 1 s; the last photo's film render after the let-go
        phases.emplace_back("hold", 0.0);
        const size_t at = w.current();
        const uint64_t d = w.loader()->decodes();
        for (int k = 0; k < 30; ++k) {
            press(Qt::Key_Right, k > 0);
            settle(33);
        }
        const Clock::time_point let_go = Clock::now();
        const uint64_t g = w.generation();
        const bool came = pump_until([&] { return loaded >= g; }, let_go + std::chrono::seconds(10));
        settle(1000);   // its neighbours read
        check("hold", came && w.current() == at + 30, std::format("{}->{}", at, w.current()));
        records += std::format(" hold_film_ms={} hold_decodes={}", text(shown_ms(g, JobKind::Load, let_go)),
                               w.loader()->decodes() - d);

        // warm: the folder opened again (its thumbnails made: the catalog's previews\ and the memory cache)
        phases.emplace_back("warm", 0.0);
        const Clock::time_point again = Clock::now();
        w.open_folder(folder);
        const double list_warm = ms_of(Clock::now() - again);
        const uint64_t g_warm = w.generation();
        const bool drawn = pump_until([&] { return screen_filled(strip); }, again + std::chrono::seconds(30));
        const double page_warm = ms_of(Clock::now() - again);
        const bool film = film_shown(g_warm, again);
        check("warm", drawn && film && w.current() == 0);
        records += std::format(" warm: list_ms={:.1f} first_page_ms={:.0f} first_preview_ms={} first_film_ms={}",
                               list_warm, page_warm, text(shown_ms(g_warm, JobKind::Preview, again)),
                               text(shown_ms(g_warm, JobKind::Load, again)));
        settle(1000);   // its neighbours read
        beats.stop();

        // ui_gap_ms (P9-R19): the longest gap from the open through the warm open, by phase
        double gap = 0;
        std::string by;
        for (const auto& [name, ms] : phases) {
            gap = std::max(gap, ms);
            by += std::format("{}{} {:.1f}", by.empty() ? "" : ", ", name, ms);
        }
        check("ui_gap_ms", gap <= 100, std::format("{:.1f}", gap));
        records += std::format(" ui_gap_ms={:.1f} ({})", gap, by);

        // previews_mib (recorded, P9-R8's estimate 75-150 MB for 3,708): the catalog's previews\ now
        {
            uintmax_t bytes = 0;
            size_t files = 0;
            std::error_code ec;
            for (const fs::directory_entry& e : fs::directory_iterator(w.catalog()->previews_dir(), ec))
                if (e.is_regular_file(ec)) {
                    bytes += e.file_size(ec);
                    ++files;
                }
            records += std::format(" previews_mib={:.1f} previews_files={}", double(bytes) / 1048576.0, files);
        }

        // all_thumbs_ms (recorded): the catalog closed (its cache memory only, empty), every photo wished at once,
        // until each came (a picture or its error)
        {
            w.close_catalog();
            settle(500);   // the strip's own wish
            ThumbCache& cache = strip->cache();
            const std::vector<PhotoRef> photos = w.source().photos;
            // Each photo's outcome by extension (plan 9 task 10: K:'s DNGs): a picture or its error, read as it came
            std::unordered_map<std::string, std::string> ext_of;
            std::map<std::string, std::pair<size_t, size_t>> outcome;   // extension -> pictures, errors
            for (const PhotoRef& p : photos) {
                std::string e = u8(p.path.extension());
                for (char& ch : e) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                ext_of[photo_key(p)] = e;
            }
            std::unordered_set<std::string> done;
            const auto take = [&](const std::string& key, const std::shared_ptr<const Thumb>& t) {
                if (!t || !done.insert(key).second) return;
                auto& [pictures, errors] = outcome[ext_of[key]];
                ++(t->error.empty() ? pictures : errors);
            };
            for (const PhotoRef& p : photos) take(photo_key(p), cache.get(photo_key(p)));
            size_t next = handed.size();
            const Clock::time_point t = Clock::now();
            cache.want(photos);
            const bool every = pump_until(
                [&] {
                    for (; next < handed.size(); ++next) take(handed[next], cache.get(handed[next]));
                    return done.size() >= photos.size();
                },
                t + std::chrono::seconds(300));
            records += std::format(" all_thumbs_ms={:.0f} ({} of {}; pictures/errors by extension:",
                                   ms_of(Clock::now() - t), done.size(), photos.size());
            for (const auto& [e, pe] : outcome) records += std::format(" {} {}/{}", e, pe.first, pe.second);
            records += ")";
            check("all_thumbs", every);
        }

        const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
        const double ws = peak_working_set_mib();
        records += std::format(" device_peak_mib={:.1f} budget_usage_mib={:.1f} peak_working_set_mib={:.1f}",
                               stats.device_peak_mib, stats.budget_usage_mib, ws);
        if (o.gates) {   // P9-R19
            check("peak_working_set_mib", ws >= 0 && ws <= 4096, std::format("{:.1f}", ws));
            check("budget_usage_mib", stats.budget_usage_mib >= 0 && stats.budget_usage_mib <= 6144,   // -1: none
                  std::format("{:.1f}", stats.budget_usage_mib));
        }

        // other_open (recorded, after the peaks; plan 9 task 10: K:'s DNGs): the first photo whose extension is not the
        // first photo's opened: its film render shown (ms) or its load error
        const auto lower_ext = [](const fs::path& p) {
            std::wstring e = p.extension().wstring();
            for (wchar_t& ch : e) ch = wchar_t(std::towlower(ch));
            return e;
        };
        const std::vector<PhotoRef>& photos = w.source().photos;
        for (size_t i = 0; i < photos.size(); ++i)
            if (lower_ext(photos[i].path) != lower_ext(photos[0].path)) {
                const Clock::time_point t = Clock::now();
                w.show_index(i);
                const uint64_t g = w.generation();
                const bool shown = pump_until(
                    [&] { return loaded >= g || w.status().starts_with(tr(Str::ErrorLoad)); },
                    t + std::chrono::seconds(60));
                settle(200);   // the frame log
                const double film = shown_ms(g, JobKind::Load, t);
                records += std::format(" other_open={}:{}", u8(photos[i].path.extension()),
                                       film >= 0 ? std::format("film_ms={:.1f}", film)
                                       : shown  ? "error(" + narrow(w.status()) + ")"
                                                : std::string("timeout"));
                break;
            }
    }

    // --out (F20)
    if (!o.out.empty()) {
        cover_work_area(w);
        settle(300);
        size_t pick = 0;
        for (size_t i = 0; i < n; ++i)
            if (!o.current.empty() && w.source().photos[i].path.filename() == o.current.filename()) pick = i;
        w.show_index(pick);
        const uint64_t g = w.generation();
        bool ok = pump_until([&] { return loaded >= g; }, Clock::now() + std::chrono::seconds(60)) &&
                  pump_until(filled, Clock::now() + std::chrono::seconds(10));
        const Clock::time_point t = Clock::now();
        w.action(Act::Fit)->trigger();
        ok = ok && pump_until([&] { return last_view >= t; }, Clock::now() + std::chrono::seconds(5));
        std::optional<NavImage> picture;
        if (ok) {
            wait_zoom_text_gone(w);
            w.capture_canvas([&picture](const NavImage& image) { picture = image; });
            ok = pump_until([&] { return picture.has_value(); }, Clock::now() + std::chrono::seconds(5)) &&
                 window_image(w, w.devicePixelRatioF(), &*picture).save(QString::fromStdWString(o.out.wstring()));
        }
        check("window", ok, ok ? "saved" : "");
    }

    hold(false);
    w.close();
    std::error_code ec;
    if (data_dir_refusal(big_dir, build_root(), {folder}).empty())   // still no link: the links in it go
        for (const fs::path& p : links) fs::remove(p, ec);
    for (const fs::path& p : {big_dir, x_file, x_dir, scratch}) fs::remove(p, ec);   // a folder only when empty
    check("config", config_stamp() == stamp_before);
    const bool written = listing(folder) != listed_before;
    line += written ? " written=WRONG" : " written=0";
    all = all && !written;
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
