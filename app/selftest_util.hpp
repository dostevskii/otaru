#pragma once
// What the self-tests (P7-R11, P8-R13) share: waiting while Qt works, the window over the work area, the ink of drawn
// text, medians, Qt mouse and key events, an event filter as a function, a guard against the real mouse and a timed
// script of posted events.
// Each self-test is in its own app/selftest_<mode>.cpp; run_selftest (selftest.cpp) picks one. UI thread only.
#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QImage>
#include <QByteArray>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QRect>
#include <QString>
#include <QTimer>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "app/data_guard.hpp"   // P9-R16 (F1): build_root, data_dir_refusal, clean_data_dir
#include "app/info.hpp"
#include "app/options.hpp"
#include "app/schedule.hpp"   // ViewMarks
#include "app/thumb_layout.hpp"
#include "engine/settings.hpp"

class QAction;
class QMenu;
class QWidget;

namespace otaru::app {

class MainWindow;
class SliderRow;
class ThumbStrip;
struct Control;
struct NavImage;

using Clock = std::chrono::steady_clock;

// The app's start settings (app_default_settings: film None) with Portra 400 chosen: for the self-tests whose subject is the film
// render (drags on film controls, cards, `\`, AE per film) and that carry their start into the photo. They keep testing what
// they tested when the app opened on Portra.
inline RenderSettings portra_start(RenderSettings s) {
    s.film = "kodak_portra_400";
    return s;
}
// Carry Settings on and the Portra start kept for the photo about to open (before open_*: no photo yet, only kept). Carry has to be
// on for the start to reach the open (a fresh photo takes app_default_settings otherwise); in the tests that did not carry before, a
// photo switch inside them now carries edits where it reset.
void start_on_film(MainWindow& w);

double ms_of(Clock::duration d);

// Processes Qt events until done() or the deadline; false at the deadline. The timer wakes the wait at least every
// 10 ms, so done() also sees what other threads set (RenderThread::ready()).
template <class Done>
bool pump_until(Done done, Clock::time_point deadline) {
    QTimer tick;
    tick.start(10);
    while (!done()) {
        if (Clock::now() >= deadline) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
    }
    return true;
}

void settle(int ms);   // processes Qt events for ms milliseconds (pump_until with nothing to wait for)
// P11-R17: the zoom text over the canvas's middle stays 1.0 s after the view's zoom changes: a self-test that reads canvas pixels
// (a picture, a pixel comparison, a nearest-neighbour count) waits for it to go first.
void wait_zoom_text_gone(MainWindow& w);

// --info-overlay's mode (P8-R29): selftest_open and selftest_drag set it before they open the photo (pre-flight 3 F45).
InfoOverlay info_overlay_option(const Options& o);
// --guide, --guide-turn, --aspect, --clipping, --split (plan 11 task 9): the marks to draw over the photo once it is shown.
ViewMarks marks_option(const Options& o);

// Over the screen's work area, as a maximised window (research D5.2), still not activated. Call after show(): the
// frame is known then.
void cover_work_area(MainWindow& w);

// The window as it draws itself (P8-R11): render() over the theme's background into an image at dpr (any screen's);
// the canvas's place (Qt does not draw the native canvas) as the canvas pass draws it with no photo (canvas_outside()
// past the card's top arcs, the card's top, left and right edges, panel), or `canvas` (its device px, the presented
// frame's) when given; nothing there while the canvas is hidden (P9-R15: the grid shows in the card).
// Never the desktop.
QImage window_image(MainWindow& w, double dpr, const NavImage* canvas = nullptr);
// A box of widget `from` (logical px) in a picture of its window at dpr (device px, rounded)
QRect device_box(const QWidget* from, const Box& box, double dpr);
// P9-R14, P9-R15: cell i of `s` is drawn as the current one in `img` (a window_image of its window): selectionFrame
// within 2 device px inside the middle of each side
bool cell_framed(const QImage& img, const ThumbStrip& s, size_t i);

// P8-R26: text's ink as drawn.
struct Ink {
    QRgb colour = 0;   // the mean of the 10 % ink pixels that differ most from the ground
    int rows = 0;      // the device rows holding any ink
    // Σ over the ink pixels of their largest channel difference from the ground: the ink's coverage summed, in levels
    // of the ground → ink step (Task 15 fix round 1: the weight shows here, not in colour or rows)
    double amount = 0;
    int width = 0;   // from the first device column holding ink to the last (Task 15b fix round 1: the tracking)
    // rows to a fraction of a row: Σ over the rows holding ink of the row's largest difference from the ground, over the
    // largest of any row (2026-11-19: a partly covered edge row counts as part of a row)
    double height = 0;
};
// Ink in `box` (device px) of `img`: the pixels differing from `ground` by more than 12 in any channel.
Ink ink_of(const QImage& img, const QRect& box, QRgb ground);

double median_of(std::vector<double> v);              // the upper median, as otaru-cli bench; -1 when empty
double percentile(std::vector<double> v, double p);   // nearest rank (0.5 < p <= 1), as otaru-cli bench; -1 when empty
std::string u8(const std::filesystem::path& p);
QString qs(std::wstring_view s);

// A left-button mouse event at p on w: the button held unless a release, no button changing on a move.
QMouseEvent* mouse(QWidget* w, QEvent::Type type, QPointF p);
QMouseEvent* hover(QWidget* w, QPointF p);   // a MouseMove with no button held
QKeyEvent* key(int k);   // a KeyPress, no modifier

// An event filter as a function (no moc).
struct Filter : QObject {
    std::function<bool(QEvent*)> f;
    bool eventFilter(QObject*, QEvent* e) override { return f(e); }
};

// F22: whether the user's app.json, edits\ and cache\thumbs\ (under %LOCALAPPDATA%\OTARU), and (P9-R26)
// <Documents>\OTARU and the default catalog's catalog.json exist and when each was last written: a self-test must leave
// all five as they were.
using ConfigStamp = std::array<std::pair<bool, std::filesystem::file_time_type>, 5>;
ConfigStamp config_stamp();
// F22: a folder's files and subfolders as QDir lists them, hidden and system ones too: name, size, modified (ms, UTC)
// (subfolders since Task 10 fix round 1, M4: one made or removed counts as written)
std::vector<std::tuple<std::wstring, qint64, qint64>> listing(const std::filesystem::path& dir);

// While it lives (a qApp event filter): a spontaneous mouse press, release, double-click, move, wheel or context menu
// event (Qt makes one from a right click whatever this filter did with the click; pre-flight F28) for any widget whose
// window() is `window` (the real cursor over the test window) is dropped and counted; posted ones pass.
class RealMouseGuard {
public:
    explicit RealMouseGuard(QWidget* window);
    ~RealMouseGuard();
    size_t ignored() const;

private:
    struct Drop : QObject {
        QWidget* window = nullptr;
        size_t ignored = 0;
        bool eventFilter(QObject* o, QEvent* e) override;
    } drop_;
};

// One Qt event of a script: posted to `to` after_ms after the previous post.
struct Post {
    QWidget* to;
    QEvent* event;   // made on the UI thread; owned by Qt once posted
    int after_ms = 0;
};

// P7-R11: a test thread posts the script at its times (the clock watched, no timer period) while this thread processes
// events; stamps (when given, resized to the script) gets each event's post time. True once all were delivered, false
// at the deadline.
bool drive(const std::vector<Post>& script, Clock::time_point deadline,
           std::vector<Clock::time_point>* stamps = nullptr);
// plan 14b task 8 (shared by selftest_film.cpp and selftest_rating.cpp): a key as Qt's shortcut path sends it (a ShortcutOverride to the
// focus widget, its key press when that takes it, else the window's enabled action with that shortcut is triggered: an Act, else any
// other action of the window, the Library > Filter menu's Ctrl+L)
void send_key(MainWindow& w, QKeyCombination k);
// A left press and release on cell i of the strip or grid, with the modifiers held
void click_cell_of(ThumbStrip* s, size_t i, Qt::KeyboardModifiers m = Qt::NoModifier);
// The menu of `root` titled `title` (any depth), the action of `menu` (any depth) with that text; null when none
QMenu* menu_titled(QWidget& root, const QString& title);
QAction* action_texted(QMenu* menu, const QString& text);
// SHA-256 of every file under `dir` (recursive), by its path relative to `dir`; empty for a folder that is not there
std::map<std::wstring, QByteArray> file_hashes(const std::filesystem::path& dir);
// P7-R11's slider drag (selftest_drag's; selftest_browse's drag_prefetch, plan 9 task 10): press on the thumb, a 1.0 s
// drag (125 moves), release; three 0.3 s drags (38 moves) pressed 5, 20 and 40 ms after a release; one event per 8 ms.
// Every move goes 0.016 of the track, 25 moves per leg of a triangle that stays on one side of the start. `types` gets
// each event's type, in order (read after the events are gone).
std::vector<Post> slider_script(SliderRow* row, const Control& c, std::vector<QEvent::Type>& types);

int selftest_open(const Options& o);     // selftest_open.cpp
int selftest_shell(const Options& o);    // selftest_shell.cpp
int selftest_drag(const Options& o);     // selftest_drag.cpp
int selftest_undo(const Options& o);     // selftest_undo.cpp
int selftest_export(const Options& o);   // selftest_export.cpp
int selftest_zoom(const Options& o);     // selftest_zoom.cpp
int selftest_mist(const Options& o);     // selftest_mist.cpp
int selftest_browse(const Options& o);   // selftest_browse.cpp
int selftest_folder(const Options& o);   // selftest_folder.cpp
int selftest_thumbfill(const Options& o);   // selftest_thumbfill.cpp (grid thumbnail measurement)
int selftest_catalog(const Options& o);   // selftest_catalog.cpp
int selftest_edits(const Options& o);     // selftest_edits.cpp
int selftest_ae(const Options& o);        // selftest_ae.cpp
int selftest_curves(const Options& o);    // selftest_curves.cpp
int selftest_edit(const Options& o);      // selftest_edit.cpp
int selftest_bw(const Options& o);        // selftest_bw.cpp
int selftest_bw_more(const Options& o);   // selftest_bw_more.cpp
int selftest_cards(const Options& o);     // selftest_cards.cpp
int selftest_overlays(const Options& o);   // selftest_overlays.cpp
int selftest_none(const Options& o);       // selftest_none.cpp
int selftest_library(const Options& o);    // selftest_library.cpp
int selftest_film_thumbs(const Options& o);   // selftest_film.cpp (plan 14b task 8)
int selftest_rating(const Options& o);        // selftest_rating.cpp (plan 14b task 8)
int selftest_lib14c(const Options& o);        // selftest_lib14c.cpp (plan 14c task 9)
int selftest_vcopy(const Options& o);         // selftest_vcopy.cpp (plan 16 task 3)
int selftest_remove(const Options& o);        // selftest_remove.cpp (owner 2026-12-14, Remove from Catalog)
int selftest_relink(const Options& o);        // selftest_relink.cpp (plan 28 task 3): --selftest-relink <CC0 folder> --data-dir <d>
int selftest_search(const Options& o);        // selftest_search.cpp (plan 26 task 4): --selftest-search <CC0 folder> --data-dir <d>
int selftest_import(const Options& o);        // selftest_import.cpp (plan 27 task 4): --selftest-import <CC0 folder> --data-dir <d>; --selftest-import-design adds --pictures <dir>
int selftest_metadata(const Options& o);      // selftest_metadata.cpp (plan 25 task 4): --selftest-metadata <CC0 folder> --data-dir <d>; --selftest-metadata-design adds --pictures <dir>
int selftest_wbpick(const Options& o);        // selftest_wbpick.cpp (plan 16 task 6)
int selftest_crop(const Options& o);          // selftest_crop.cpp (plan 15c task 5)
int selftest_ux3(const Options& o);           // selftest_ux3.cpp (plan 22 task 6): --selftest-ux3 <CC0 folder> --data-dir <d> [--pictures <dir>]
int selftest_masks(const Options& o);         // selftest_masks.cpp (plan 24 task 8): --selftest-masks <CC0 folder> --data-dir <d>; --selftest-masks-design adds --pictures <dir>
int selftest_scene(const Options& o);         // selftest_scene.cpp (plan 18 task 5): --selftest-scene <CC0 folder> --data-dir <d>
int selftest_sharpen(const Options& o);       // selftest_sharpen.cpp (plan 19 task 3): --selftest-sharpen <CC0 folder> --data-dir <d>
int selftest_lens(const Options& o);          // selftest_lens.cpp (plan 20 task 4): --selftest-lens <CC0 folder> --data-dir <d>
int selftest_lens20b(const Options& o);       // selftest_lens20b.cpp (plan 20b task 5): --selftest-lens20b <CC0 folder> --data-dir <d> [<a picture file>]
int selftest_lensjump(const Options& o);      // selftest_lensjump.cpp (plan 22d): --selftest-lensjump <photos...> --data-dir <d>
int selftest_transform(const Options& o);    // selftest_transform.cpp (plan 21 task 3): --selftest-transform <CC0 folder> --data-dir <d> [--settings <json>]
int selftest_upright(const Options& o);       // selftest_upright.cpp (plan 21b task 5): --selftest-upright <CC0 folder> --data-dir <d> [<a picture file>]
int selftest_start(const Options& o);          // selftest_start.cpp (plan 16b task 4b)
int selftest_m7k2(const Options& o);          // selftest_m7k2.cpp (plan 16b task 3)
int selftest_export_dialog(const Options& o); // selftest_export_dialog.cpp (plan 30 task 3): --selftest-export-dialog <CC0 folder> --data-dir <d>
int selftest_export_batch(const Options& o);  // selftest_export_batch.cpp (plan 31 task 4): --selftest-export-batch <CC0 folder> --data-dir <d>
int selftest_m7b2(const Options& o);          // selftest_m7b2.cpp (plan 17 task 5)
int selftest_m7j(const Options& o);           // selftest_m7j.cpp (plan 15 task 8)
int selftest_compare(const Options& o);       // selftest_compare.cpp (plan 15b task 3)
int selftest_preset_preview(const Options& o);   // selftest_preview.cpp (plan 34 task 2)
int selftest_ai(const Options& o);            // selftest_ai.cpp (plan 33 task 4)

// While it lives nothing can be put in the place of a file in `folder`: on a Mac, where a file held open can be replaced. On Windows the open file does it.
struct NoReplace {
    std::filesystem::path folder;
    explicit NoReplace(std::filesystem::path f) : folder(std::move(f)) { set(std::filesystem::perm_options::remove); }
    ~NoReplace() { set(std::filesystem::perm_options::add); }
    void set(std::filesystem::perm_options how) {
        if (kMac) std::filesystem::permissions(folder, std::filesystem::perms::owner_write, how);
    }
};

}  // namespace otaru::app
