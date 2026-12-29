#include <QAction>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QMessageBox>
#include <QKeySequence>
#include <QLineEdit>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/guides.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/marks.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/scopes.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "display/canvas.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Shot = NavImage;   // a canvas as presented: width x height device px, 0xAARRGGBB words

struct DevBox {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // [x0, x1) x [y0, y1)
};

struct Diff {
    double mean = 0;     // the mean absolute channel difference (codes)
    double p99 = 0;      // the 99th percentile of it
    double signed_mean = 0;   // the mean signed channel difference (a minus c, codes): 0 when no brightness bias
    size_t differing = 0;   // pixels with any channel different
    size_t pixels = 0;
};

// The channels of two shots over `b` (R, G, B: the alpha byte is 255 on both)
Diff diff_of(const Shot& a, const Shot& c, const DevBox& b) {
    Diff d;
    if (a.width != c.width || a.height != c.height || a.width == 0) return d;
    std::array<size_t, 256> hist{};
    double sum = 0, ssum = 0;
    size_t n = 0;
    for (int y = std::max(0, b.y0); y < std::min(a.height, b.y1); ++y)
        for (int x = std::max(0, b.x0); x < std::min(a.width, b.x1); ++x) {
            const uint32_t p = a.bgra[size_t(y) * a.width + x], q = c.bgra[size_t(y) * a.width + x];
            bool any = false;
            for (const int shift : {0, 8, 16}) {
                const int sv = int((p >> shift) & 255) - int((q >> shift) & 255);
                const int v = std::abs(sv);
                ++hist[size_t(v)];
                sum += v;
                ssum += sv;
                ++n;
                any = any || v != 0;
            }
            d.differing += any;
            ++d.pixels;
        }
    d.mean = n ? sum / double(n) : 0;
    d.signed_mean = n ? ssum / double(n) : 0;
    size_t seen = 0;
    for (size_t v = 0; v < hist.size(); ++v) {
        seen += hist[v];
        if (n && double(seen) >= 0.99 * double(n)) {
            d.p99 = double(v);
            break;
        }
    }
    return d;
}

bool same_pixels(const Shot& a, const Shot& c, const DevBox& b) {
    const Diff d = diff_of(a, c, b);
    return d.pixels > 0 && d.differing == 0;
}

std::string pixels_text(const Diff& d) {
    char t[96];
    std::snprintf(t, sizeof t, "mean=%.2f,p99=%.0f,signed=%.2f,differing=%zu/%zu", d.mean, d.p99, d.signed_mean, d.differing, d.pixels);
    return t;
}

}  // namespace

// --selftest-overlays <photo A> <photo B> --data-dir <d> (plan 11 task 10: P11-R14..R18; the viewer overlays the View menu, the
// keys O, Shift+O, J, Y, the scope card's triangles and the zoom text drive): the app as in normal use over a test catalog and
// a scratch app.json under the build tree, keys as Qt's shortcut map sends them (press), the canvas read back with
// capture_canvas (device px). A is the first photo (a landscape one), B the second.
// - cycle: O ten times: Off, Thirds, Golden Ratio, Golden Spiral three times (turn 0, 1, 2), Diagonal, Harmonic Triangles, Grid,
//   Center Cross, Off, the View menu's checks following; the scratch app.json holds each at once (the turn too: it stays at 2) and
//   its other overlay keys are as they were;
// - turn: Shift+O on the spiral (chosen in the menu: the turn stays 2): 3..7, 0, 1, 2; on the harmonic triangles 1, 0; on the grid cells 6, 8, 12, 4 (guide_segments
//   draws those); on the thirds nothing; app.json holds each;
// - follows: Thirds (white, 100 %) at fit, at 100 % and at 300 % panned: the captured line columns (the canvas with the guides
//   less the canvas without) are the mapped image x within 1 device px;
// - aspect: 2.39 on A: the band rows are darkened (the plain pixel x (1 - 0.75) within 2 codes), none of the thirds' lines is
//   drawn in them, the lines are inside the frame;
// - off_same: everything off again: the canvas equals the first capture byte for byte;
// - nav_export: the Navigator's picture and an exported JPEG with a guide, an aspect frame, the cover and the split on equal
//   those with them off byte for byte;
// - split_same: Y on a fresh A: exactly one frame rendered "before"; the left of the split against the same columns with Y off:
//   mean <= 6 codes, p99 <= 24 codes, |signed mean| <= 1 code (before = the start settings, no brightness bias; measured on the
//   real monitor 2.99 / 16 / -0.32: the preview-size before has its own grain pattern, P11-R16); the right half equals it;
// - split_before: two steps (exposure +1.00, film Gold 200) made with Y on: no frame renders "before" again, the left half
//   equals split_same's byte for byte, the right half differs (mean > 15);
// - split_cache: Y off and on, Ctrl+Z, Ctrl+Y, a slider release and a Drag: no frame renders "before"; Y then the next photo
//   (B): exactly one;
// - split_drag (Task 9 review): Y pressed while a Drag is held: no View, Drag frame splits or renders "before"; the Release
//   draws the split and renders "before" once;
// - split_far: at 300 % with the photo's middle right of the canvas (sx >= cw) the canvas is the before picture (no line, no
//   cover); left of it (sx <= 0) it equals the canvas with Y off; in between the line is one white column;
// - split_gamut: the output gamut changed with Y on: exactly one frame renders "before", and exactly one when it is changed back,
//   the left half then equal to split_same's again;
// - split_info: the same switch to B and back with Y with the I overlay off and on renders "before" the same number of times (1),
//   and I pressed on A with Y on renders none;
// - split_ae: a fresh photo with auto exposure on and Y: the left of the split is the metered start (against Y off: mean <= 6,
//   p99 <= 24, |signed mean| <= 1; measured 3.68 / 15 / +0.39) with a metered ae_ev that is not 0;
// - split_record: back on A (it has a record) and Y: the left half is the record's start (equals split_same's);
// - split_scope: with Y on the scope's counts, the Navigator's picture and the clipping cover on the right of the line equal Y off's;
//   `\` held: the canvas is the film-less picture of Y off's; steps and record unchanged;
// - split_memory: budget_usage_mib with Y on (recorded, not a gate);
// - clipping: exposure +5 on B and J: pixels in the scopes' red; a press on the left or right clipping triangle turns it off
//   (no pixel of that red) and J on again; during a Drag the scope's ends are the last Release's;
// - zoom: Ctrl+1: the Zoom slot says "100%" (and the canvas holds its ink at the middle) and is gone after 1.0 s (+-0.2); Ctrl+0
//   "Fit <n>%" with n the fit scale's percent; the same in the picture;
// - typing: a value box open: O, J, Y and Shift+O are typed text, nothing toggles;
// - no_steps: the history's steps and position and the record on disk are only what the edits made;
// - config: the user's app.json, edits, thumbnails and catalogs and the photos' folder untouched.
// Exit 0 when every check passes, 2 when a photo did not load, else 1.
int selftest_overlays(const Options& o) {
    if (o.data_dir.empty() || o.photos.size() < 2) {
        print_line("selftest-overlays: usage error: --selftest-overlays <photo A> <photo B> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path d = normal_path(o.data_dir);
    const fs::path cfg = d.parent_path() / "gui_overlays_app.json";   // the scratch app.json
    const fs::path jpg_off = d.parent_path() / "gui_overlays_off.jpg", jpg_on = d.parent_path() / "gui_overlays_on.jpg";
    for (const fs::path& p : {cfg, jpg_off, jpg_on}) {
        std::error_code ec;
        fs::remove(p, ec);
    }
    const fs::path photo_dir = normal_path(o.photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(170);
    std::string line = "selftest-overlays:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;   // declared before the window: its hook writes it
    std::optional<Shot> nav;        // the Navigator's newest picture of this photo
    std::optional<ScopeData> scope;
    size_t navs = 0;
    auto w = std::make_unique<MainWindow>(/*activate=*/false);
    start_on_film(*w);   // `\` shows the film off (film None opens the app now: it is disabled then)
    if (!w->open_catalog(d, true)) {
        print_line("selftest-overlays: catalog: " + narrow(w->catalog_problem()), o.report);
        return 1;
    }
    if (!w->start_rendering(o.validate)) {
        print_line("selftest-overlays: " + narrow(w->status()), o.report);
        w->close();
        return 1;
    }
    w->config_path = cfg;
    w->config_language = Lang::En;
    RealMouseGuard guard(w.get());
    w->on_frame = [&](const FrameTimes& f) { seen.push_back(f); };
    w->on_navigator = [&](const NavImage& n) {
        nav = n;
        ++navs;
    };
    w->on_scope = [&](const ScopeData& s) { scope = s; };
    ExportDone exported;
    size_t exports = 0;
    w->on_export = [&](const ExportDone& e) {
        exported = e;
        ++exports;
    };
    w->show();
    cover_work_area(*w);
    const bool ready = pump_until([&] { return w->renderer()->ready(); }, deadline);

    // ---- helpers
    const auto first_frame = [&](uint64_t g, JobKind k) -> std::optional<FrameTimes> {
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == k) return f;
        return std::nullopt;
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load).has_value() && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(40));
    };
    // Frames come until none has for 250 ms (Card jobs present nothing)
    const auto quiet = [&] {
        for (int i = 0; i < 24; ++i) {
            const size_t n = seen.size();
            settle(250);
            if (n == seen.size()) return;
        }
    };
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(30));
        quiet();
        return find();
    };
    const auto view_after = [&](Clock::time_point t) {
        return pump_until(
            [&] {
                return std::any_of(seen.begin(), seen.end(),
                                   [&](const FrameTimes& f) { return f.kind == JobKind::View && f.event >= t; });
            },
            Clock::now() + std::chrono::seconds(10));
    };
    // The zoom text is gone (it would be in the pictures of both sides of a comparison, but under a line or a frame)
    const auto no_zoom_text = [&] { return pump_until([&] { return w->zoom_text().empty(); }, Clock::now() + std::chrono::seconds(4)); };
    const auto shot = [&]() -> Shot {
        no_zoom_text();
        quiet();
        std::optional<NavImage> n;
        w->capture_canvas([&](const NavImage& v) { n = v; });
        pump_until([&] { return n.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return n ? *n : Shot{};
    };
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {   // as Qt's shortcut map: the action with that key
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
    const auto saved = [&] { return load_app_config(cfg); };
    const auto before_count = [&](size_t from) {   // frames from seen[from] on that rendered "before"
        return size_t(std::count_if(seen.begin() + std::ptrdiff_t(from), seen.end(),
                                    [](const FrameTimes& f) { return f.before_rendered; }));
    };
    const auto steps = [&] { return w->history().steps(); };
    const auto split_on = [&](bool on) {
        if (w->view_marks().split != on) press(Qt::Key_Y);
    };

    // ---- the photos
    if (!ready) {
        print_line("selftest-overlays: the GPU thread is not ready", o.report);
        w->close();
        return 1;
    }
    w->open_files({o.photos[0], o.photos[1]});
    if (w->source().photos.size() != 2 || !loaded()) {
        print_line("selftest-overlays: the photos did not open", o.report);
        w->close();
        return 2;
    }
    size_t ia = 0, ib = 1;   // the source's order: A, B by file name
    if (w->source().photos[0].path.filename() != o.photos[0].filename()) std::swap(ia, ib);
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };
    const auto go = [&](size_t i) {
        for (int k = 0; k < 4 && w->current() != i; ++k) {
            press(w->current() < i ? Qt::Key_Right : Qt::Key_Left);
            loaded();
            quiet();
        }
        return at(i);
    };
    if (!go(ia)) {
        print_line("selftest-overlays: photo A did not open", o.report);
        w->close();
        return 2;
    }
    quiet();
    const PhotoRef ref_a = w->source().photos[ia];
    const int iw = w->photo_size().width(), ih = w->photo_size().height();
    const double dpr = w->canvas()->devicePixelRatioF();
    const int inset = int(std::lround(theme::kCanvasInset * dpr));
    const auto view_of = [&]() -> display::CanvasView {   // as the GPU thread maps the photo onto the canvas
        const QSize s = w->canvas()->device_size();
        const ViewState& v = w->view();
        return v.one_to_one ? display::one_to_one_view(iw, ih, s.width(), s.height(), v.centre_x, v.centre_y, v.zoom)
                            : display::fit_view(iw, ih, s.width(), s.height(), inset);
    };
    // The photo's rectangle in the canvas, less 3 device px on every side
    const auto image_box = [&] {
        const display::CanvasView v = view_of();
        const QSize s = w->canvas()->device_size();
        return DevBox{std::max(0, int(std::ceil(-v.ox / v.scale)) + 3), std::max(0, int(std::ceil(-v.oy / v.scale)) + 3),
                   std::min(s.width(), int(std::floor((iw - v.ox) / v.scale)) - 3),
                   std::min(s.height(), int(std::floor((ih - v.oy) / v.scale)) - 3)};
    };
    const auto split_column = [&] {
        const display::CanvasView v = view_of();
        return split_plan(iw, v.scale, v.ox, w->canvas()->device_size().width()).split_x;
    };
    const ViewMarks marks0 = w->view_marks();
    check("start", marks0 == ViewMarks{} && steps() == 0);
    const Shot c0 = shot();   // A fresh, fitted, nothing on
    const size_t steps0 = steps();
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };

    // ---- cycle
    {
        why.clear();
        const std::pair<Guide, int> order[] = {{Guide::Thirds, 0},       {Guide::GoldenRatio, 0},  {Guide::GoldenSpiral, 0},
                                               {Guide::GoldenSpiral, 1}, {Guide::GoldenSpiral, 2}, {Guide::Diagonal, 2},
                                               {Guide::Harmonic, 2},     {Guide::Grid, 2},         {Guide::Centre, 2},
                                               {Guide::Off, 2}};
        const AppConfig first = saved();
        for (const auto& [guide, turn] : order) {
            press(Qt::Key_O);
            const AppConfig c = saved();
            note("marks", w->view_marks().guide == guide && w->view_marks().turn == turn);
            note("menu", w->guide_action(size_t(guide))->isChecked());
            note("saved", c.guide == guide && c.guide_turn == turn && c.grid_cells == first.grid_cells &&
                              c.aspect == first.aspect && c.aspect_opacity == first.aspect_opacity &&
                              c.guide_colour == first.guide_colour && c.guide_opacity == first.guide_opacity);
        }
        note("no_step", steps() == steps0);
        check("cycle", why.empty(), why);
    }

    // ---- turn
    {
        why.clear();
        w->guide_action(size_t(Guide::GoldenSpiral))->trigger();
        for (int k = 1; k <= 8; ++k) {
            press(Qt::Key_O, Qt::ShiftModifier);
            note("spiral", w->view_marks().turn == (2 + k) % 8 && saved().guide_turn == (2 + k) % 8);
        }
        w->guide_action(size_t(Guide::Harmonic))->trigger();
        for (const int want : {1, 0, 1, 0}) {
            press(Qt::Key_O, Qt::ShiftModifier);
            note("harmonic", w->view_marks().turn == want && saved().guide_turn == want);
        }
        w->guide_action(size_t(Guide::Grid))->trigger();
        for (const int want : {6, 8, 12, 4}) {
            press(Qt::Key_O, Qt::ShiftModifier);
            note("grid", w->view_marks().cells == want && saved().grid_cells == want &&
                             guide_segments(Guide::Grid, 0, want, Rect{0, 0, 100, 100}).size() == size_t(2 * (want - 1)));
        }
        w->guide_action(size_t(Guide::Thirds))->trigger();
        const ViewMarks m = w->view_marks();
        press(Qt::Key_O, Qt::ShiftModifier);
        note("thirds", w->view_marks() == m);
        w->guide_action(size_t(Guide::Off))->trigger();
        note("no_step", steps() == steps0);
        check("turn", why.empty(), why);
    }

    // ---- follows: Thirds, white, 100 %, at fit, at 100 % and at 300 % panned
    {
        why.clear();
        w->colour_action(0)->trigger();            // White
        w->guide_opacity_action(3)->trigger();     // 100 %
        w->guide_action(size_t(Guide::Thirds))->trigger();
        note("saved", saved().guide == Guide::Thirds && saved().guide_opacity == 1.0 && saved().guide_colour == 0xFFFFFFu);
        const auto lines_follow = [&](const char* part, const Shot& off) {
            const Shot on = shot();
            const display::CanvasView v = view_of();
            const DevBox b = image_box();
            int found = 0;
            for (const double ix : {iw / 3.0, 2.0 * iw / 3}) {
                const double xd = (ix - v.ox) / v.scale;
                if (xd < b.x0 + 4 || xd > b.x1 - 4) continue;
                double weight = 0, moment = 0;
                for (int x = int(xd) - 3; x <= int(xd) + 3; ++x) {
                    const Diff column = diff_of(on, off, DevBox{x, b.y0, x + 1, b.y1});
                    const double wgt = column.mean * double(column.pixels);
                    weight += wgt;
                    moment += wgt * (x + 0.5);
                }
                const bool ok = weight > double(b.y1 - b.y0) * 20 && std::abs(moment / weight - xd) <= 1.0;
                note(part, ok);
                if (!ok) why += std::format("[{} xd={:.2f} at={:.2f} w={:.0f}]", part, xd, weight > 0 ? moment / weight : -1, weight);
                found += ok;
            }
            return found;
        };
        // off captures with the guide off, then the on captures at the same view
        const auto pair_at = [&](const char* part) {
            w->guide_action(size_t(Guide::Off))->trigger();
            const Shot off = shot();
            w->guide_action(size_t(Guide::Thirds))->trigger();
            note(part, lines_follow(part, off) >= 1);
        };
        pair_at("fit");
        w->action(Act::ActualSize)->trigger();
        w->navigator()->on_point(1.0 / 3, 0.5);
        pair_at("x100");
        w->action(Act::Zoom300)->trigger();
        w->navigator()->on_point(2.0 / 3, 0.4);
        pair_at("x300");
        w->navigator()->on_point(1.0 / 3, 0.6);   // panned again
        pair_at("x300_panned");
        w->action(Act::Fit)->trigger();
        no_zoom_text();
        note("no_step", steps() == steps0);
        check("follows", why.empty(), why);
    }

    // ---- aspect: 2.39 on A
    {
        why.clear();
        w->guide_action(size_t(Guide::Off))->trigger();
        const Shot plain = shot();
        w->mask_opacity_action(1)->trigger();   // 75 %
        w->aspect_action(7)->trigger();         // 2.39 (the entries: Off, 1.33, 1.66, 1.78, 1.85, 2.00, 2.35, 2.39, ...)
        note("ratio", std::abs(w->view_marks().aspect - 2.39) < 1e-9 && saved().aspect == 2.39);
        w->guide_action(size_t(Guide::Thirds))->trigger();
        const Shot on = shot();
        const display::CanvasView v = view_of();
        const Rect frame = aspect_rect(2.39, iw, ih);
        const DevBox b = image_box();
        const int top_rows = int(std::floor((frame.y0 - v.oy) / v.scale)) - 2;   // image rows above the frame
        const int bottom_from = int(std::ceil((frame.y1 - v.oy) / v.scale)) + 2;
        size_t band = 0, band_wrong = 0, lines_in_band = 0;
        for (int y = b.y0; y < b.y1; ++y)
            if (y < top_rows || y >= bottom_from)
                for (int x = b.x0; x < b.x1; ++x) {
                    const uint32_t p = plain.bgra[size_t(y) * plain.width + x], g = on.bgra[size_t(y) * on.width + x];
                    ++band;
                    for (const int shift : {0, 8, 16}) {
                        const int want = int(std::lround((1 - 0.75) * ((p >> shift) & 255)));
                        const bool wrong = std::abs(int((g >> shift) & 255) - want) > 2;
                        band_wrong += wrong;
                        lines_in_band += wrong && ((g >> shift) & 255) > 128;
                    }
                }
        // inside the frame: the thirds' lines changed something there, the rest is plain
        const Diff inside = diff_of(on, plain, DevBox{b.x0, std::max(b.y0, top_rows + 5), b.x1, std::min(b.y1, bottom_from - 5)});
        note("band", band > 100 && band_wrong == 0 && lines_in_band == 0);
        note("inside", inside.differing > 20 && double(inside.differing) < 0.05 * double(inside.pixels));
        if (!why.empty()) why += std::format("[band={} wrong={} lines={} inside={}/{}]", band, band_wrong, lines_in_band, inside.differing, inside.pixels);
        w->guide_action(size_t(Guide::Off))->trigger();
        w->aspect_action(0)->trigger();
        check("aspect", why.empty(), why);
    }

    // ---- off_same
    {
        w->action(Act::Fit)->trigger();
        const Shot again = shot();
        check("off_same", w->view_marks() == [&] { ViewMarks m; m.guide_rgb = 0xFFFFFF; m.guide_opacity = 1.0;
                                                    m.aspect_opacity = 0.75; return m; }() &&
                              same_pixels(again, c0, DevBox{0, 0, c0.width, c0.height}) && again.width == c0.width,
              pixels_text(diff_of(again, c0, DevBox{0, 0, c0.width, c0.height})));
    }

    // ---- split_same: Y on a fresh A
    Shot left_same;   // the capture with Y on, fresh
    {
        why.clear();
        w->action(Act::Fit)->trigger();
        const Shot off = shot();
        const size_t mark = seen.size();
        press(Qt::Key_Y);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
        left_same = shot();
        const DevBox b = image_box();
        const int sx = split_column();
        const size_t renders = before_count(mark);
        const Diff left = diff_of(left_same, off, DevBox{b.x0, b.y0, sx - 3, b.y1});
        const Diff right = diff_of(left_same, off, DevBox{sx + 4, b.y0, b.x1, b.y1});
        note("one_render", renders == 1);
        note("left", left.pixels > 100 && left.mean <= 6.0 && left.p99 <= 24.0 && std::abs(left.signed_mean) <= 1.0);
        note("right", right.pixels > 100 && right.differing == 0);
        note("line", sx > 0 && diff_of(left_same, off, DevBox{sx, b.y0, sx + 1, b.y1}).mean > 30);
        note("no_step", steps() == steps0);
        check("split_same", why.empty(), why + (why.empty() ? "" : " " + pixels_text(left) + " renders=" + std::to_string(renders)));
        line += std::format(" same_left_mean={:.3f} same_left_p99={:.0f} same_left_signed={:.3f}", left.mean, left.p99, left.signed_mean);
    }

    // ---- nav_export: with a guide, the aspect frame, the cover and the split on
    {
        why.clear();
        const auto navigator_after = [&](size_t before) {   // a new Navigator picture of a Release with the same settings
            const Clock::time_point t = Clock::now();
            w->settings_changed(w->settings(), Change{});   // equal settings: no step, a Release
            release_after(t);
            pump_until([&] { return navs > before; }, Clock::now() + std::chrono::seconds(10));
            quiet();
            return nav ? *nav : Shot{};
        };
        const auto exported_to = [&](const fs::path& p) {
            const size_t n = exports;
            w->export_to(p, false, 90, w->settings());
            pump_until([&] { return exports > n; }, Clock::now() + std::chrono::seconds(60));
            return exports > n && exported.error.empty() && fs::exists(p);
        };
        const auto bytes_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        split_on(false);   // Y was left on by split_same: the pictures with everything off first
        const Shot nav_off = navigator_after(navs);
        note("export_off", exported_to(jpg_off));
        w->guide_action(size_t(Guide::GoldenSpiral))->trigger();
        w->aspect_action(7)->trigger();
        press(Qt::Key_J);
        press(Qt::Key_Y);
        quiet();
        note("marks_on", w->view_marks().clipping && w->view_marks().split && w->view_marks().aspect > 0);
        const Shot nav_on = navigator_after(navs);
        note("navigator", nav_off.width > 0 && same_pixels(nav_on, nav_off, DevBox{0, 0, nav_off.width, nav_off.height}));
        note("export_on", exported_to(jpg_on));
        const std::string eb = bytes_of(jpg_off), ea = bytes_of(jpg_on);
        // byte for byte, but for the digits of the file's creation time in its EXIF text (at most 14 of them, in the first 512 bytes:
        // "YYYY:MM:DD HH:MM:SS"; found by this test: one second digit differed)
        size_t first = 0, last = 0, count = 0;
        for (size_t i = 0; i < std::min(eb.size(), ea.size()); ++i)
            if (eb[i] != ea[i]) {
                if (!count) first = i;
                last = i;
                ++count;
            }
        note("jpeg", !eb.empty() && eb.size() == ea.size() && (count == 0 || (last < 512 && count <= 14)));
        if (!why.empty()) why += std::format("[jpeg sizes {} {} differing={} first={} last={}]", eb.size(), ea.size(), count, first, last);
        press(Qt::Key_J);   // the cover off, Y stays on for split_before
        w->guide_action(size_t(Guide::Off))->trigger();
        w->aspect_action(0)->trigger();
        note("no_step", steps() == steps0 && w->view_marks().split);
        check("nav_export", why.empty(), why);
    }
    // ---- split_before: two steps with Y on, then the cache
    {
        why.clear();
        const size_t mark = seen.size();
        RenderSettings s = w->settings();
        s.exposure_ev = 1.0;
        Clock::time_point t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev"});
        release_after(t);
        s.film = "kodak_gold_200";
        t = Clock::now();
        w->settings_changed(s, Change{"film"});
        release_after(t);
        note("two_steps", steps() == steps0 + 2);
        const Shot on = shot();
        const DevBox b = image_box();
        const int sx = split_column();
        note("no_render", before_count(mark) == 0);
        note("left", same_pixels(on, left_same, DevBox{b.x0, b.y0, sx - 1, b.y1}));
        const Diff right = diff_of(on, left_same, DevBox{sx + 2, b.y0, b.x1, b.y1});
        note("right", right.mean > 15);
        check("split_before", why.empty(), why + (why.empty() ? "" : " " + pixels_text(right)));
    }

    // ---- split_cache: Y off and on, Ctrl+Z, Ctrl+Y, a slider release, a Drag: none renders "before"; B and Y: one
    size_t edit_steps = 2;   // A's steps so far
    {
        why.clear();
        size_t mark = seen.size();
        press(Qt::Key_Y);
        press(Qt::Key_Y);
        quiet();
        note("y_twice", w->view_marks().split && before_count(mark) == 0);
        Clock::time_point t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        release_after(t);
        t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        release_after(t);
        note("undo_redo", steps() == steps0 + 2 && w->history().position() == steps0 + 2 && before_count(mark) == 0);
        RenderSettings s = w->settings();
        s.exposure_ev = 1.5;
        t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev"});
        release_after(t);
        ++edit_steps;
        note("release", before_count(mark) == 0);
        s.exposure_ev = 1.0;
        t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev", true});   // a Drag...
        pump_until([&] {
            return std::any_of(seen.begin() + std::ptrdiff_t(mark), seen.end(),
                               [&](const FrameTimes& f) { return f.kind == JobKind::Drag && f.event >= t; });
        }, Clock::now() + std::chrono::seconds(10));
        t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev", false});   // ... and its let-go
        release_after(t);
        ++edit_steps;
        note("drag", before_count(mark) == 0 && steps() == steps0 + edit_steps);
        // B: Y off, Right, Y: exactly one frame renders B's "before"
        split_on(false);
        quiet();
        note("to_b", go(ib));
        mark = seen.size();
        press(Qt::Key_Y);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
        quiet();
        note("b_once", before_count(mark) == 1 && w->view_marks().split);
        check("split_cache", why.empty(), why + " renders=" + std::to_string(before_count(mark)));
    }

    // ---- split_info and split_ae: on B (fresh: its start is the open's)
    {
        why.clear();
        // the I overlay off: Y off, to A and back, Y on: one render (the same switch with I on is below)
        const auto round_trip = [&](bool info) {
            split_on(false);
            quiet();
            go(ia);
            go(ib);
            const size_t mark = seen.size();
            if (info) press(Qt::Key_I);
            press(Qt::Key_Y);
            pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
            quiet();
            if (info) {
                const size_t more = seen.size();
                press(Qt::Key_I);   // I's next mode and its end: none renders "before"
                press(Qt::Key_I);
                quiet();
                note("info_cycle", before_count(more) == 0);
            }
            return before_count(mark);
        };
        const size_t off_n = round_trip(false);
        const size_t on_n = round_trip(true);
        note("same_count", off_n == on_n && off_n == 1);
        // I is on (Info 1 after the cycle above's two presses): Off now
        if (w->info_overlay() != InfoOverlay::Off) press(Qt::Key_I);
        note("info_off", w->info_overlay() == InfoOverlay::Off);
        check("split_info", why.empty(), why + std::format(" off={} on={}", off_n, on_n));
    }
    {
        why.clear();
        split_on(false);
        quiet();
        w->show_box = [](QMessageBox& m) {   // spec 6 item 76: records exist in this catalog, so the switch asks first
            for (QAbstractButton* b : m.buttons())
                if (b->text() == qs(tr(Str::TurnOn)) || b->text() == qs(tr(Str::TurnOff))) b->click();
        };
        w->action(Act::AutoExposure)->trigger();   // auto exposure on
        // plan 25c (P25c-R9, owner 2026-12-20): Carry (on in this window) hands B the History entry A is at: a hand-set exposure carries as it is, so B
        // would not be metered. A's exposure ↺ (P25c-R6) makes A automatic again, one more step of A, and B then carries an automatic entry
        // with ae_ev 0: B is metered anew for itself (not A's value)
        go(ia);
        const double a_exposure = w->settings().exposure_ev;   // put back after this part (a second step), so A's end picture is the one the parts below judge
        {
            RenderSettings automatic_again = w->settings();
            automatic_again.exposure_ev = 0;
            w->adjustments().set_settings(automatic_again);
            const Clock::time_point t = Clock::now();
            w->settings_changed(automatic_again, Change{"exposure_ev", false, false, true});
            release_after(t);
            ++edit_steps;
        }
        go(ib);   // B has no steps: no record, it carries A's automatic entry with ae_ev 0 and is metered anew
        const size_t mark = seen.size();
        const double ev = w->settings().ae_ev;
        note("fresh", w->history().steps() == 0 && w->settings().auto_exposure && std::abs(ev) > 0.01);
        if (!(w->history().steps() == 0 && w->settings().auto_exposure && std::abs(ev) > 0.01))
            why += std::format("[fresh steps={} auto={} entry_auto={} entry_ae_ev={:.3f} entry_ev={:.3f} start_auto={} record={} film={}]",
                               w->history().steps(), w->settings().auto_exposure, w->history().current().auto_exposure, w->history().current().ae_ev,
                               w->history().current().exposure_ev, w->history().start().auto_exposure,
                               w->edits() && w->edits()->load(w->source().photos[ib]).has_value(), w->history().current().film);
        w->action(Act::Fit)->trigger();
        const Shot off = shot();
        press(Qt::Key_Y);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
        const Shot on = shot();
        const DevBox b = image_box();
        const int sx = split_column();
        const Diff left = diff_of(on, off, DevBox{b.x0, b.y0, sx - 3, b.y1});
        note("left", left.pixels > 100 && left.mean <= 6.0 && left.p99 <= 24.0 && std::abs(left.signed_mean) <= 1.0);
        note("right", same_pixels(on, off, DevBox{sx + 4, b.y0, b.x1, b.y1}));
        w->action(Act::AutoExposure)->trigger();   // off again
        w->show_box = {};
        note("ae_off", !w->auto_exposure());
        check("split_ae", why.empty(), why + " " + pixels_text(left) + std::format(" ae_ev={:.3f}", ev));
        why.clear();
        go(ia);
        RenderSettings back = w->settings();
        back.exposure_ev = a_exposure;
        w->adjustments().set_settings(back);
        const Clock::time_point t = Clock::now();
        w->settings_changed(back, Change{"exposure_ev"});
        release_after(t);
        ++edit_steps;
        go(ib);   // the parts below run on B, as before
    }

    // ---- clipping on B (exposure +5), the triangles
    {
        why.clear();
        split_on(false);
        quiet();
        RenderSettings s = w->settings();
        s.exposure_ev = 5.0;
        Clock::time_point t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev"});
        release_after(t);
        const uint32_t red = 0xFF000000u | (uint32_t(style::colour(0xD9584B).rgb()) & 0xFFFFFFu);
        const auto count_red = [&](const Shot& sh) {
            return size_t(std::count(sh.bgra.begin(), sh.bgra.end(), red));
        };
        const Shot plain = shot();
        press(Qt::Key_J);
        quiet();
        const Shot on = shot();
        note("menu", w->action(Act::Clipping)->isChecked() && w->scope_card()->clipping_on() && w->view_marks().clipping);
        const size_t on_red = count_red(on);
        note("cover", on_red > 2000 && count_red(plain) < on_red / 50);
        // a press on a triangle (the scope card's plot, top corners) turns it off, another turns it on again
        ScopeCard* card = w->scope_card();
        bool pressed = false;
        for (const bool right : {true, false}) {
            const QPointF p = card->clip_triangle_point(right);
            send(card, mouse(card, QEvent::MouseButtonPress, p));
            send(card, mouse(card, QEvent::MouseButtonRelease, p));
            quiet();
            const bool off_now = !w->view_marks().clipping && !w->action(Act::Clipping)->isChecked() && !card->clipping_on();
            const Shot off = shot();
            pressed = off_now && count_red(off) < on_red / 50;
            note(right ? "right_triangle" : "left_triangle", pressed);
            press(Qt::Key_J);   // on again
            quiet();
        }
        note("on_again", w->view_marks().clipping && count_red(shot()) > 2000);
        // during a Drag the cover and the scope's ends are the last Release's
        const ScopeEnds ends = scope ? scope->ends : ScopeEnds{};
        RenderSettings dragged = w->settings();
        dragged.exposure_ev = 3.0;
        t = Clock::now();
        scope.reset();
        w->settings_changed(dragged, Change{"exposure_ev", true});
        pump_until([&] { return scope.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool drag_ends = scope && scope->ends == ends;
        const Shot during = shot();
        t = Clock::now();
        w->settings_changed(dragged, Change{"exposure_ev", false});
        release_after(t);
        note("drag_ends", drag_ends && count_red(during) >= 20);
        press(Qt::Key_J);   // off
        note("off", !w->view_marks().clipping);
        check("clipping", why.empty(), why + std::format(" red={}", on_red));
    }
    const size_t b_steps = steps();

    // ---- A again: record, Y mid-drag, the far splits, the gamut, the scope
    go(ia);
    split_on(false);
    quiet();
    {
        why.clear();
        // split_record: back on A (steps in its record), Y: the left half is the record's start
        w->action(Act::Fit)->trigger();
        const size_t mark = seen.size();
        press(Qt::Key_Y);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
        const Shot on = shot();
        const DevBox b = image_box();
        const int sx = split_column();
        note("steps", steps() == steps0 + edit_steps);
        if (steps() != steps0 + edit_steps) {
            why += std::format("[steps {} want {}:", steps(), steps0 + edit_steps);
            for (size_t k = 0; k < steps(); ++k) why += " " + w->history().step(k).control;
            why += "]";
        }
        note("once", before_count(mark) == 1);
        note("left", same_pixels(on, left_same, DevBox{b.x0, b.y0, sx - 1, b.y1}));
        check("split_record", why.empty(), why + " " + pixels_text(diff_of(on, left_same, DevBox{b.x0, b.y0, sx - 1, b.y1})));
    }
    {
        why.clear();
        // split_drag: Y while a Drag is held
        split_on(false);
        go(ib);   // the split's "before" of A is not held any more: A opens as a new generation
        go(ia);
        quiet();
        RenderSettings s = w->settings();
        s.exposure_ev += 0.5;
        size_t mark = seen.size();
        Clock::time_point t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev", true});
        pump_until([&] {
            return std::any_of(seen.begin() + std::ptrdiff_t(mark), seen.end(),
                               [&](const FrameTimes& f) { return f.kind == JobKind::Drag && f.event >= t; });
        }, Clock::now() + std::chrono::seconds(10));
        const size_t held = seen.size();
        t = Clock::now();
        press(Qt::Key_Y);
        view_after(t);
        quiet();
        note("held_none", before_count(held) == 0 &&
                              std::none_of(seen.begin() + std::ptrdiff_t(held), seen.end(),
                                           [](const FrameTimes& f) { return f.split; }));
        const size_t let_go = seen.size();
        t = Clock::now();
        w->settings_changed(s, Change{"exposure_ev", false});
        const std::optional<FrameTimes> rel = release_after(t);
        ++edit_steps;
        note("release_split", rel && rel->split && before_count(let_go) == 1);
        check("split_drag", why.empty(), why);
        (void)mark;
    }
    {
        why.clear();
        // split_far: 300 %
        w->action(Act::Zoom300)->trigger();
        const auto plain_at = [&](double fx) {   // the canvas centred on fx of the photo's width, Y off then on
            w->navigator()->on_point(fx, 0.5);
            split_on(false);
            const Shot off = shot();
            split_on(true);
            const Shot on = shot();
            return std::pair{off, on};
        };
        const QSize cs = w->canvas()->device_size();
        {   // the middle right of the canvas: the whole canvas is the before picture
            const auto [off, on] = plain_at(0.1);
            const int sx = split_column();
            const Diff d = diff_of(on, off, DevBox{4, 4, cs.width() - 4, cs.height() - 4});
            note("right_of", sx == -1 && d.mean > 15);
            if (sx != -1) why += std::format("[right sx={}]", sx);
            // no white line column anywhere inside the photo's rows
            bool white_col = false;
            for (int x = 8; x < cs.width() - 8 && !white_col; ++x) {
                size_t whites = 0;
                for (int y = 8; y < cs.height() - 8; ++y) whites += on.bgra[size_t(y) * on.width + x] == 0xFFFFFFFFu;
                white_col = whites > size_t(cs.height() - 16) * 9 / 10;
            }
            note("no_line", !white_col);
        }
        {   // the middle left of the canvas: the whole canvas is the shown picture
            const auto [off, on] = plain_at(0.9);
            note("left_of", split_column() == -1 && same_pixels(on, off, DevBox{0, 0, cs.width(), cs.height()}));
        }
        {   // the middle inside: one white column the height of the photo
            const auto [off, on] = plain_at(0.5);
            const int sx = split_column();
            size_t whites = 0;
            for (int y = 8; y < cs.height() - 8 && sx > 0; ++y) whites += on.bgra[size_t(y) * on.width + sx] == 0xFFFFFFFFu;
            note("inside", sx > 0 && sx < cs.width() && whites > size_t(cs.height() - 16) * 9 / 10);
        }
        w->action(Act::Fit)->trigger();
        split_on(false);
        check("split_far", why.empty(), why);
    }
    {
        why.clear();
        // split_gamut: Y on, the gamut changed and changed back: one render each, the left half as split_same's again
        w->action(Act::Fit)->trigger();
        split_on(true);
        quiet();
        size_t mark = seen.size();
        w->set_output_gamut(OutputGamut::Cam16Classic);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));   // a slow render: no frame for a while
        quiet();
        const size_t cam = before_count(mark);
        note("cam16_once", cam == 1);
        mark = seen.size();
        w->set_output_gamut(OutputGamut::Oklch);
        pump_until([&] { return before_count(mark) > 0; }, Clock::now() + std::chrono::seconds(30));
        quiet();
        const size_t oklch = before_count(mark);
        note("oklch_once", oklch == 1);
        const Shot on = shot();
        const DevBox b = image_box();
        note("left_again", same_pixels(on, left_same, DevBox{b.x0, b.y0, split_column() - 1, b.y1}));
        note("no_step", steps() == steps0 + edit_steps);
        check("split_gamut", why.empty(), why + std::format(" cam16={} oklch={} gamut={}", cam, oklch, int(w->output_gamut())));
    }
    {
        why.clear();
        // split_scope: Y on vs off: scope counts, the cover right of the line, the Navigator; `\` held
        w->action(Act::Fit)->trigger();
        press(Qt::Key_J);   // the cover on
        const auto state = [&](bool split) {
            split_on(split);
            const Clock::time_point t = Clock::now();
            w->settings_changed(w->settings(), Change{});   // a Release: the scope's counts and the Navigator again
            release_after(t);
            return std::tuple{scope, nav, shot()};
        };
        const auto [scope_off, nav_off, canvas_off] = state(false);
        const auto [scope_on, nav_on, canvas_on] = state(true);
        const DevBox b = image_box();
        const int sx = split_column();
        note("scope", scope_off && scope_on && scope_off->counts == scope_on->counts && scope_off->ends == scope_on->ends);
        note("navigator", nav_off && nav_on && same_pixels(*nav_on, *nav_off, DevBox{0, 0, nav_off->width, nav_off->height}));
        note("cover", same_pixels(canvas_on, canvas_off, DevBox{sx + 2, b.y0, b.x1, b.y1}));
        const size_t steps_now = steps();
        w->action(Act::WithoutFilm)->trigger();   // `\` held
        const Shot bypass_on = shot();
        w->action(Act::WithoutFilm)->trigger();
        split_on(false);
        w->action(Act::WithoutFilm)->trigger();
        settle(700);   // the `\` picture is a full render now: the capture waits for it
        const Shot bypass_off = shot();
        w->action(Act::WithoutFilm)->trigger();
        note("bypass", bypass_on.width > 0 && same_pixels(bypass_on, bypass_off, DevBox{0, 0, bypass_on.width, bypass_on.height}));
        note("no_step", steps() == steps_now);
        press(Qt::Key_J);   // off
        split_on(true);
        quiet();
        // split_memory: recorded, not a gate
        const RenderThread::GpuStats stats = w->renderer()->gpu_stats();
        line += std::format(" budget_usage_mib={:.1f}", stats.budget_usage_mib);
        check("split_scope", why.empty(), why);
        split_on(false);
    }

    // ---- zoom
    {
        why.clear();
        quiet();
        no_zoom_text();
        w->action(Act::Fit)->trigger();
        no_zoom_text();
        const display::CanvasView fit = view_of();
        const std::wstring want_fit = L"Fit " + std::to_wstring(int(std::lround(100.0 / fit.scale))) + L"%";
        const Shot base = shot();   // 100 % the other way round: the baseline of fitted without the text
        const Clock::time_point t0 = Clock::now();
        press(Qt::Key_1, Qt::ControlModifier);
        const bool says = w->zoom_text() == L"100%";
        std::optional<NavImage> with_text;
        w->capture_canvas([&](const NavImage& n) { with_text = n; });
        pump_until([&] { return with_text.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool gone = pump_until([&] { return w->zoom_text().empty(); }, Clock::now() + std::chrono::seconds(4));
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        note("text", says);
        note("gone", gone && ms >= 800 && ms <= 3500);   // never early; the upper bound only says "gone", the load of the machine moves ms
        const Shot after = shot();
        const QSize cs = w->canvas()->device_size();
        const DevBox middle{cs.width() / 4, cs.height() / 4, cs.width() * 3 / 4, cs.height() * 3 / 4};
        const Diff ink = with_text ? diff_of(*with_text, after, middle) : Diff{};
        note("ink", ink.differing > 100);
        // the text is at the canvas's middle: the differing pixels' box centre
        if (with_text) {
            int x0 = cs.width(), x1 = -1, y0 = cs.height(), y1 = -1;
            for (int y = 0; y < cs.height(); ++y)
                for (int x = 0; x < cs.width(); ++x)
                    if (with_text->bgra[size_t(y) * cs.width() + x] != after.bgra[size_t(y) * cs.width() + x])
                        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            note("centred", x1 > x0 && std::abs((x0 + x1) / 2.0 - cs.width() / 2.0) <= cs.width() * 0.05 &&
                                std::abs((y0 + y1) / 2.0 - cs.height() / 2.0) <= cs.height() * 0.05);
        }
        press(Qt::Key_0, Qt::ControlModifier);
        note("fit_text", w->zoom_text() == want_fit);
        std::optional<NavImage> fit_shot;
        w->capture_canvas([&](const NavImage& n) { fit_shot = n; });
        pump_until([&] { return fit_shot.has_value(); }, Clock::now() + std::chrono::seconds(10));
        no_zoom_text();
        const Shot fit_after = shot();
        note("fit_ink", fit_shot && diff_of(*fit_shot, fit_after, middle).differing > 100 &&
                            same_pixels(fit_after, base, DevBox{0, 0, base.width, base.height}));
        w->action(Act::Zoom300)->trigger();
        note("x300", w->zoom_text() == L"300%");
        w->action(Act::Fit)->trigger();
        no_zoom_text();
        check("zoom", why.empty(), why + std::format(" ms={:.0f} fit={}", ms, narrow(want_fit)));
    }

    // ---- typing: a value box open
    {
        why.clear();
        const ViewMarks m = w->view_marks();
        const size_t n = steps();
        SliderRow* exposure = w->adjustments().slider("exposure_ev");
        w->adjustments().ensureWidgetVisible(exposure);
        const QPointF p = exposure->value_rect().center();
        send(exposure, mouse(exposure, QEvent::MouseButtonPress, p));
        send(exposure, mouse(exposure, QEvent::MouseButtonRelease, p));
        QLineEdit* ed = exposure->editor();
        note("open", ed != nullptr);
        {   // negative control: a widget that is not a text box takes no key, so the check below can fail
            QWidget plain;
            QKeyEvent over(QEvent::ShortcutOverride, Qt::Key_O, Qt::NoModifier, QString("o"));
            over.ignore();
            QCoreApplication::sendEvent(&plain, &over);
            note("override_control", !over.isAccepted());
        }
        if (ed) {
            const struct {
                int k;
                QString text;
                Qt::KeyboardModifiers mod;
            } keys[] = {{Qt::Key_O, "o", Qt::NoModifier}, {Qt::Key_J, "j", Qt::NoModifier}, {Qt::Key_Y, "y", Qt::NoModifier},
                        {Qt::Key_O, "O", Qt::ShiftModifier}};
            for (const auto& key : keys) {
                QKeyEvent over(QEvent::ShortcutOverride, key.k, key.mod, key.text);
                over.ignore();
                QCoreApplication::sendEvent(ed, &over);
                if (!over.isAccepted()) {   // nobody took it: the action with that key would fire
                    for (QAction* a : w->findChildren<QAction*>())
                        if (a->isEnabled() && a->shortcuts().contains(QKeySequence(QKeyCombination(key.mod, Qt::Key(key.k)))))
                            a->trigger();
                    note("override", false);
                }
                QKeyEvent down(QEvent::KeyPress, key.k, key.mod, key.text), up(QEvent::KeyRelease, key.k, key.mod, key.text);
                QCoreApplication::sendEvent(ed, &down);
                QCoreApplication::sendEvent(ed, &up);
            }
            note("text", ed->text().endsWith("ojyO"));
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier), escup(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(ed, &esc);
            QCoreApplication::sendEvent(ed, &escup);
        }
        note("nothing_toggled", w->view_marks() == m && steps() == n);
        check("typing", why.empty(), why);
    }

    // ---- no_steps, config
    {
        why.clear();
        go(ia);
        quiet();
        note("steps", w->history().steps() == steps0 + edit_steps && w->history().position() == w->history().steps());
        if (EditStore* store = w->edits()) {
            store->flush();
            try {
                const std::optional<PhotoRecord> r = EditStore(d / L"edits").load(ref_a);
                note("record", r && r->steps.size() == w->history().steps() && r->position == w->history().position());
            } catch (const RecordError&) {
                note("record", false);
            }
        }
        go(ib);
        note("b_steps", w->history().steps() == b_steps);
        check("no_steps", why.empty(), why + std::format(" a={} b={}", steps0 + edit_steps, b_steps));
    }
    why.clear();
    note("close", [&] {
        w->on_frame = {};
        w->close();
        return w->closed();
    }());
    for (const fs::path& p : {cfg, jpg_off, jpg_on}) {
        std::error_code ec;
        fs::remove(p, ec);
    }
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before && why.empty(), why);
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
