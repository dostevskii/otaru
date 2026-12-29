#include <QAction>
#include <QApplication>
#include <QFont>
#include <QFontMetricsF>
#include <QScrollBar>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numeric>
#include <optional>
#include <regex>
#include <string>
#include <vector>

#include "app/card_strip.hpp"
#include "app/canvas_widget.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/scopes.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/settings.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// --selftest-open <photo> [<photo2>]: the app as in normal use, shown without activation over the screen's work area.
// Once the GPU thread is ready it opens the photo (and photo2 10 ms later) and waits until the film render of the
// last-opened photo is on screen; with photo2 it then waits 300 ms more. Times are from the last open. The last frame
// presented must fill the canvas: its swapchain extent within 1 px of the canvas widget's device size. The Navigator
// (P7-R14; Task 6 fix rounds 1, 2): its box is kNavigatorAspect of its width, and the NavImage sent after that film
// render fits the widget's own device size (min(256, its side) x dpr each way, unrounded), within 1 px of it on one
// axis, and keeps the photo's aspect within 1 px (nav=WxH); at 100 % around the image centre a left-button press
// and a move of round(max(10, d + 1) x dpr) device px to the right on the canvas, past the click's drag threshold
// (d = QApplication::startDragDistance() logical px, threshold=d; P8-R9), lower centre_x by that many image px after
// the View frame (pan, Review Focus 2; down and centre_y for a photo narrower than the canvas);
// fitted again, a press on the Navigator at point_at(0.25, 0.25), then a drag on to point_at(0.45, 0.6), each draw a
// View frame and leave view() at centre_on(that point x the photo's size) on the canvas's device size (nav_click).
// The info line (P8-R8, info): at the film render its sentence has the exposure (each piece "1/n s" or "t s", "f/n",
// "ISO n"), the state Developed without the accent, the film and paper settings by their short names; at a preview
// shown before it, Developing with the accent. info_centre (P8-R27): then the line names no file (the window title
// does) and its resting group, from the first piece's x to the paper's end, is centred on the line within 1 logical px.
// The scopes card (P8-R15; --scope histogram, the default):
// within 5 s of the film render a Histogram count of the photo comes (on_scope), of ceil(W/s) x ceil(H/s) samples
// (W x H the film render's, s its scope_stride), each of its four rows summing to them, and the card holds it; when a
// preview was shown first, the photo's first count was an empty one (preview_empty, else n/a). The camera row
// (camera): ISO, shutter, aperture, focal length in that order, each in its form, those but the focal length the info
// line's exposure pieces (focal=none when the file has none). wave: presses on the card's switches (Waveform, then
// Luma, Parade, Histogram) each bring their count (every plane summing to the samples), no history step. fold: a press
// on the head's chevron folds the card (43 high); a Fit's View frame then brings no count for 1 s; a second press
// unfolds it to its height before (145 with --scope-plot 81, P8-R30: 64 + the plot) and a count comes. --scope
// waveform: the card shows the RGB waveform from the start and those checks are n/a; --wave-scale percent draws its
// percent scale from the start (P8-R23, for the pictures). ae (P8-R24): the app has no auto exposure: once the photo is
// open the window's settings and its film render's (the Load frame's) have auto_exposure off and exposure_ev 0
// (ae=off). overlay (P8-R29) and overlay_open (final fix 2, M3; it opens the photo once more): see there;
// --info-overlay off|info1|info2 is set before the open and again for the
// picture; --right-width and --scope-plot size the right card and the scopes card's plot once the window covers the
// work area (P8-R30). clip_ends (P8-R32, owner check S1; histogram first): see there; with --out it also saves
// <out>-clip at exposure +5 EV. --out <png> (P8-R11): Fit, its View frame presented, the current scope's count on the
// card, then a View frame's canvas read back (capture_canvas) into window_image at the window's pixel ratio
// (window=saved).
// Then it resizes the window to 1100x700, lets the canvas's resizeEvent post its View, checks the info line there
// (info_narrow, P8-R27: no two drawn pieces overlap, the last ends inside kInfoPad, and the pieces kept are the
// sentence's less the first k of the drop order: the change, the exposure from its last, the paper, the film, the
// state; as it rests and with an exposure_ev change set on it; narrow_drop=<k resting>/<k with the change>) and closes
// the window at once (a View in flight). Passes when the last full render presented is the last-opened photo's at its
// RAW size, the extent matched, the Navigator and info checks held, the resize reached the canvas, and the close
// finished (both threads gone) within 5 s. Exit 0; 2 when that photo cannot be loaded and the app closed it again (the
// last frame presented is the background of its Load without a photo, the Navigator got 0x0, the title is "OTARU", no
// photo is open), with the line printed only after the window is closed; 1 on a 60 s timeout or a wrong result.
int selftest_open(const Options& o) {
    const auto t_start = Clock::now();
    const auto deadline = t_start + std::chrono::seconds(60);
    // What the window's callbacks write: declared first, so they outlive the window.
    std::optional<FrameTimes> preview, film, last_full, last, cleared;
    std::optional<NavImage> nav;   // the current photo's, sent after its film render (or its Load without a photo)
    std::optional<NavImage> nav_load;   // the first of those: the film render's (the Load's) Navigator picture
    size_t navs = 0;                    // how many of those came
    std::optional<NavImage> picture;                   // the canvas read back for --out
    std::optional<NavImage> shot;                      // the canvas read back for the overlay check (P8-R29)
    std::optional<InfoSentence> at_preview, at_film;   // the info line's sentence at those frames
    Clock::time_point last_view{};
    bool before_seen = false;   // a frame of the current photo rendered the split's "before" picture (plan 11 task 9)
    std::wstring error;
    bool resized = false;   // the canvas hook's: a redraw at another size than before the resize
    struct Seen {           // a count on_scope brought (P8-R15), its rows' (planes') sums
        display::ScopePass pass;
        uint32_t samples;
        std::vector<uint64_t> sums;
    };
    std::vector<Seen> scopes;   // the newest generation's, in arrival order
    uint64_t scopes_of = 0;
    struct Released {   // P8-R32: a Release frame of the current photo and the triangles the card drew from its count
        FrameTimes f;
        std::optional<Clipping> clip;
        ScopeData data;   // that count
    };
    std::vector<Released> releases;
    bool reopening = false;   // overlay_open (or clip_ends) has opened the photo again
    bool watching = false;               // overlay_open: every frame presented goes to opened_frames
    std::vector<FrameTimes> opened_frames;
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // this test relies on carrying; its info line names a film (film None opens the app now)
    const auto close = [&] {   // as the user closes it; returns the ms until the window and both threads are gone
        const auto t = Clock::now();
        w.close();
        return ms_of(Clock::now() - t);
    };
    const bool histogram_first = o.scope != "waveform";
    w.set_scope(histogram_first ? ScopeKind::Histogram : ScopeKind::Waveform, WaveMode::Rgb,
                o.wave_scale == "percent" ? WaveScale::Percent : WaveScale::TenBit);   // P8-R23: --wave-scale
    w.set_info_overlay(info_overlay_option(o));   // P8-R29: --info-overlay (pre-flight 3 F45)
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-open: " + narrow(w.status()), o.report);
        close();
        return 1;
    }

    w.on_frame = [&](const FrameTimes& f) {
        if (watching) opened_frames.push_back(f);
        last = f;
        if (f.kind == JobKind::Load || f.kind == JobKind::Release) last_full = f;
        if (f.generation != w.generation()) return;
        if (f.before_rendered) before_seen = true;
        if (f.kind == JobKind::Release) releases.push_back({f, {}, {}});
        if (f.kind == JobKind::Preview && !preview) {
            preview = f;
            if (!film) at_preview = w.info_line()->sentence();
        }
        if (f.kind == JobKind::Load && !reopening) {   // clip_ends's second open of the photo is not the film render
            film = f;
            at_film = w.info_line()->sentence();
        }
        if (f.kind == JobKind::Load && f.width == 0 && f.height == 0) cleared = f;   // a Load without a photo
        if (f.kind == JobKind::View) last_view = std::max(last_view, f.event);
    };
    w.on_navigator = [&](const NavImage& n) {
        if (!film || n.generation != w.generation()) return;
        nav = n;
        if (!nav_load) nav_load = n;
        ++navs;
    };
    w.on_scope = [&](const ScopeData& d) {
        if (d.generation != scopes_of) scopes.clear(), scopes_of = d.generation;
        using display::ScopePass;
        const size_t rows = d.pass == ScopePass::Histogram ? 4 : d.pass == ScopePass::WaveLuma ? 1 : 3;
        Seen s{d.pass, d.samples, {}};
        for (size_t r = 0; r < rows && !d.counts.empty(); ++r) {
            const auto from = d.counts.begin() + std::ptrdiff_t(r * d.counts.size() / rows);
            s.sums.push_back(std::accumulate(from, from + std::ptrdiff_t(d.counts.size() / rows), uint64_t(0)));
        }
        scopes.push_back(std::move(s));
        // The GPU thread sends a job's frame before its count: this count is the last Release's (the card holds it)
        if (!releases.empty() && !releases.back().clip) {
            releases.back().clip = w.scope_card()->clip();
            releases.back().data = d;
        }
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };

    w.show();
    cover_work_area(w);
    // P8-R30, pre-flight 3 F45: --right-width and --scope-plot (12.1's 318 and 81 without them), for the pictures.
    w.set_right_width(o.right_width);
    w.scope_card()->set_plot_height(o.scope_plot);

    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    const auto t_ready = Clock::now();
    std::filesystem::path photo = o.photo;
    if (!o.settings.empty()) {   // plan 11 task 5: the picture's settings (curves), as --selftest-drag's: kept until the open
        RenderSettings start = load_render_settings(o.settings);
        start.auto_exposure = false;   // P8-R24
        w.settings_changed(start, Change{});
    }
    w.open_photo(photo);
    auto t_open = Clock::now();
    if (ready && !o.photo2.empty()) {
        pump_until([] { return false; }, t_open + std::chrono::milliseconds(10));
        photo = o.photo2;
        w.open_photo(photo);
        t_open = Clock::now();
    }
    const bool shown = ready && pump_until([&] { return film || !error.empty(); }, deadline);
    if (shown && error.empty() && !o.photo2.empty()) settle(300);

    const auto name_of = [&](uint64_t generation) {   // the last open is the current generation, the one before it photo
        const auto s = (generation == w.generation() ? photo : o.photo).filename().u8string();
        return std::string(s.begin(), s.end());
    };
    const auto ms = [&](Clock::time_point t) { return ms_of(t - t_open); };
    char line[2048];
    if (!error.empty()) {
        // The photo is closed again: its Load without a photo shows the background (the last frame presented), the
        // title is the app's name, there is no photo. The line is printed once the window and both threads are gone.
        pump_until([&] { return cleared && nav; }, std::min(deadline, Clock::now() + std::chrono::seconds(5)));
        const bool canvas_ok =
            cleared && last && last->width == 0 && last->height == 0 && nav && nav->width == 0 && nav->height == 0;
        const bool title_ok = w.windowTitle().toStdWString() == tr(Str::AppName), photo_ok = w.photo().empty();
        std::snprintf(line, sizeof line, "selftest-open: load error: %s (photo=%s) canvas=%s title=%s open_photo=%s",
                      narrow(error).c_str(), name_of(w.generation()).c_str(), canvas_ok ? "background" : "WRONG",
                      title_ok ? "OTARU" : "WRONG", photo_ok ? "none" : "WRONG");
        close();
        print_line(std::string(line) + " window=closed", o.report);
        return canvas_ok && title_ok && photo_ok ? 2 : 1;
    } else if (!shown) {
        std::snprintf(line, sizeof line, "selftest-open: photo=%s timeout: gpu_ready=%s preview=%s film=none status=%s",
                      name_of(w.generation()).c_str(), ready ? "yes" : "no", preview ? "shown" : "none",
                      narrow(w.status()).c_str());
        print_line(line, o.report);
        close();
        return 1;
    }
    const raw::RawInfo info = raw::read_info(photo);
    const bool ok =
        last_full->generation == w.generation() && last_full->width == info.width && last_full->height == info.height;
    const bool ae_off = !w.settings().auto_exposure && !film->settings.auto_exposure && film->settings.exposure_ev == 0;
    char preview_ms[32] = "none";
    if (preview) std::snprintf(preview_ms, sizeof preview_ms, "%.1f", ms(preview->presented));
    // The last frame before the resize: the swapchain is the canvas widget at device pixels (P7-R2).
    const int extent_w = last->canvas_w, extent_h = last->canvas_h;
    const QSize widget = w.canvas()->device_size();
    const double dpr = w.canvas()->devicePixelRatioF();
    const bool extent_ok = std::abs(extent_w - widget.width()) <= 1 && std::abs(extent_h - widget.height()) <= 1;

    // P8-R15: a count of pass p with samples after the first `from` of this generation's, within 5 s.
    const auto count_after = [&](size_t from, display::ScopePass p) {
        std::optional<Seen> got;
        pump_until(
            [&] {
                for (size_t i = from; i < scopes.size() && !got; ++i)
                    if (scopes[i].pass == p && scopes[i].samples > 0) got = scopes[i];
                return got.has_value();
            },
            Clock::now() + std::chrono::seconds(5));
        return got;
    };
    const int stride = display::scope_stride(film->width, film->height);
    const uint32_t samples =
        uint32_t(((film->width + stride - 1) / stride) * ((film->height + stride - 1) / stride));
    const auto whole = [&](const std::optional<Seen>& s, size_t rows) {   // every row (plane) holds every sample
        return s && s->samples == samples && s->sums.size() == rows &&
               std::all_of(s->sums.begin(), s->sums.end(), [&](uint64_t n) { return n == samples; });
    };
    std::string scope_res = "n/a", preview_res = "n/a";
    if (histogram_first) {
        const std::optional<Seen> h = count_after(0, display::ScopePass::Histogram);
        scope_res = whole(h, 4) && w.scope_card()->data().samples == samples ? "ok" : "WRONG";
        if (preview && preview->generation == w.generation())
            preview_res = !scopes.empty() && scopes.front().samples == 0 ? "ok" : "WRONG";
    }

    // P7-R14: the Navigator's image of the film render, a drag on the canvas at 100 %, a press on the Navigator.
    pump_until([&] { return nav.has_value(); }, Clock::now() + std::chrono::seconds(5));
    Navigator* navigator = w.navigator();
    const double nav_dpr = navigator->devicePixelRatioF();
    const double box_w = std::min(256, navigator->width()) * nav_dpr;
    const double box_h = std::min(256, navigator->height()) * nav_dpr;
    const bool nav_ok = nav && navigator->height() == std::lround(navigator->width() / theme::kNavigatorAspect) &&
                        nav->width <= box_w && nav->height <= box_h &&
                        (box_w - nav->width < 1 || box_h - nav->height < 1) &&
                        std::abs(double(nav->width) * info.height - double(nav->height) * info.width) <=
                            std::max(info.width, info.height);   // the short side within 1 px of the photo's aspect
    const auto send = [](QWidget* to, QEvent::Type type, QPointF p) {
        const std::unique_ptr<QEvent> e(mouse(to, type, p));
        QCoreApplication::sendEvent(to, e.get());
    };
    const auto view_after = [&](Clock::time_point t) {   // a View frame posted at t or later is presented
        return pump_until([&] { return last_view >= t; }, Clock::now() + std::chrono::seconds(5));
    };
    // 100 % around the image centre (no clamp within 10 px); the move goes right, or down for a photo narrower than the
    // canvas (a portrait: centred across, nothing to pan).
    w.action(Act::ActualSize)->trigger();
    const bool across = info.width > widget.width();
    const int threshold = QApplication::startDragDistance();
    const double moved = std::round(std::max(10, threshold + 1) * dpr);   // device px = image px at 100 %
    const auto centre = [&] { return across ? w.view().centre_x : w.view().centre_y; };
    const double centre0 = centre();
    const QPointF p0(w.canvas()->width() / 2.0, w.canvas()->height() / 2.0);
    const QPointF p1 = p0 + (across ? QPointF(moved / dpr, 0) : QPointF(0, moved / dpr));
    auto t = Clock::now();
    send(w.canvas(), QEvent::MouseButtonPress, p0);
    send(w.canvas(), QEvent::MouseMove, p1);
    send(w.canvas(), QEvent::MouseButtonRelease, p1);
    const bool pan_ok = view_after(t) && std::abs(centre0 - centre() - moved) <= 1e-6;
    w.action(Act::Fit)->trigger();
    const QSize device = w.canvas()->device_size();
    const auto centred_on = [&](double fx, double fy) {   // view() is 100 % around that point of the image
        const ViewState want = centre_on(ViewState{}, fx * info.width, fy * info.height, info.width, info.height,
                                         device.width(), device.height());
        return w.view().one_to_one && std::abs(w.view().centre_x - want.centre_x) <= 1e-6 &&
               std::abs(w.view().centre_y - want.centre_y) <= 1e-6;
    };
    t = Clock::now();
    send(navigator, QEvent::MouseButtonPress, navigator->point_at(0.25, 0.25));
    bool click_ok = view_after(t) && centred_on(0.25, 0.25);
    // Dragged on to a point whose view is clamped on no axis (the 0.25 one is, on a full-screen canvas): a mapping
    // that misses where the picture sits in the widget shows here.
    t = Clock::now();
    send(navigator, QEvent::MouseMove, navigator->point_at(0.45, 0.6));
    click_ok = click_ok && view_after(t) && centred_on(0.45, 0.6);

    // P8-R8: the sentence the film render left, and the one a preview shown before it left. The stocks by SpektraLab's
    // short names (fix round 1).
    const auto short_name = [](const std::string& stock) { return std::wstring(short_stock_name(stock)); };
    const std::wregex exposure(LR"(1/\d+ s|\d+(\.\d)? s|f/\d+(\.\d)?|ISO \d+)");
    const RenderSettings& rs = w.settings();
    const bool info_ok =
        at_film && !at_film->exposure.empty() &&
        std::all_of(at_film->exposure.begin(), at_film->exposure.end(),
                    [&](const std::wstring& p) { return std::regex_match(p, exposure); }) &&
        at_film->state == tr(Str::InfoDeveloped) && !at_film->busy &&
        (rs.has_film() ? !short_name(rs.film).empty() && at_film->film == short_name(rs.film) &&
                             at_film->paper == (rs.scan_film ? std::wstring(tr(Str::InfoScanned)) : short_name(rs.print))
                       : at_film->film == tr(Str::InfoNoFilm) && at_film->paper.empty()) &&   // film None (--settings with "film": ""): "No Film", no paper
        (!at_preview || (at_preview->state == tr(Str::InfoDeveloping) && at_preview->busy));
    // info_centre (P8-R27, owner feedback 13-10): after the film render the line names no file (the window title does)
    // and its resting group, from the first piece's x to the paper's end (the state's box in it), is centred on the
    // line within 1 logical px.
    const QFontMetricsF info_font(style::font(theme::kInfoFont));
    const auto end_of = [&](const InfoLine::DrawnPiece& p) {
        return p.x + info_font.horizontalAdvance(QString::fromStdWString(p.text));
    };
    const InfoLine* info_line = w.info_line();
    const std::vector<InfoLine::DrawnPiece> rest = info_line->drawn();
    const std::wstring file = photo.filename().wstring();
    const bool info_centre = !rest.empty() &&
                             rest.back().text == (rs.has_film() ? info_line->sentence().paper : info_line->sentence().film) &&
                             info_line->shown().find(file) == std::wstring::npos &&
                             w.windowTitle().toStdWString().find(file) != std::wstring::npos &&
                             std::abs((rest.front().x + end_of(rest.back())) / 2 - info_line->width() / 2.0) <= 1;
    // P8-R15: the camera row, the switches and the fold (histogram first only).
    ScopeCard* card = w.scope_card();
    std::string camera_res = "n/a", wave_res = "n/a", fold_res = "n/a", focal_res;
    if (histogram_first) {
        const std::vector<std::wstring> camera = card->camera_text();
        const std::wregex kinds[] = {std::wregex(LR"(ISO \d+)"), std::wregex(LR"(1/\d+ s|\d+(\.\d)? s)"),
                                     std::wregex(LR"(f/\d+(\.\d)?)"), std::wregex(LR"(\d+(\.\d)? mm)")};
        bool ordered = !camera.empty(), focal = false;
        int before = -1;
        std::vector<std::wstring> exposure, info = w.info_line()->sentence().exposure;
        for (const std::wstring& piece : camera) {
            int k = 0;
            while (k < 4 && !std::regex_match(piece, kinds[k])) ++k;
            ordered = ordered && k < 4 && k > before;
            before = k;
            if (k == 3) focal = true;
            else exposure.push_back(piece);
        }
        std::sort(exposure.begin(), exposure.end());
        std::sort(info.begin(), info.end());
        camera_res = ordered && exposure == info ? "ok" : "WRONG";
        if (!focal) focal_res = " focal=none";

        const size_t steps = w.history().steps();
        const auto press = [&](QWidget* to, QPointF p) {   // and let go; returns how many counts came before
            const size_t from = scopes.size();
            send(to, QEvent::MouseButtonPress, p);
            send(to, QEvent::MouseButtonRelease, p);
            return from;
        };
        Segmented *kinds_switch = card->scope_switch(), *modes = card->wave_switch();
        size_t from = press(kinds_switch, kinds_switch->cell(1).center());
        bool counted = card->scope() == ScopeKind::Waveform && card->wave_mode() == WaveMode::Rgb &&
                       whole(count_after(from, display::ScopePass::WaveRgb), 3);
        from = press(modes, modes->cell(0).center());
        counted = counted && card->wave_mode() == WaveMode::Luma &&
                  whole(count_after(from, display::ScopePass::WaveLuma), 1);
        from = press(modes, modes->cell(2).center());
        counted = counted && card->wave_mode() == WaveMode::Parade &&
                  whole(count_after(from, display::ScopePass::WaveRgb), 3);
        from = press(kinds_switch, kinds_switch->cell(0).center());
        counted = counted && card->scope() == ScopeKind::Histogram &&
                  whole(count_after(from, display::ScopePass::Histogram), 4);
        wave_res = counted && w.history().steps() == steps ? "ok" : "WRONG";

        const QPointF chevron(card->head_rect().left() + theme::kScopeChevron / 2.0, card->head_rect().center().y());
        const int open = card->height();   // 145, or taller with --scope-plot (P8-R30)
        from = press(card, chevron);
        bool folded = card->folded() && card->height() == 43;
        t = Clock::now();
        w.action(Act::Fit)->trigger();
        folded = folded && view_after(t);
        settle(1000);
        folded = folded && scopes.size() == from;
        from = press(card, chevron);
        fold_res = folded && !card->folded() && card->height() == open &&
                           open == 2 * theme::kScopeMarginY + theme::kScopeHead + o.scope_plot + theme::kScopeFooter &&
                           whole(count_after(from, display::ScopePass::Histogram), 4)
                       ? "ok"
                       : "WRONG";
    }
    // P8-R29 (overlay; owner 2026-11-17: Lightroom's white text with a shadow, no box, at the canvas's top-left):
    // fitted, the overlay off first (whatever --info-overlay started with), the canvas A. I (the action): Info 1, and
    // in the next View frame B every pixel outside the overlay picture, placed with its text block round(24 x dpr)
    // (P9-R24: 24 logical px again, P8-R36 had 24 / 1.5) from the canvas's top-left corner, is A's; the block's left
    // edge half way between the first two lines is A's (no box); and white ink (every channel >= 250 where A's is
    // not) covers at least 50 px (ink=). At 100 % the same: the
    // picture placed from the canvas corner, not the photo's. I again: Info 2; a Release with the same settings (no
    // step) runs a Navigator pass, whose picture equals the Load's (no overlay). I again: off, every pixel A's. No step
    // throughout. The lines of Info 1 and Info 2 go on the line.
    w.action(Act::Fit)->trigger();
    const size_t steps_before = w.history().steps();
    const auto grab = [&] {   // a View frame's canvas
        wait_zoom_text_gone(w);   // the fit above names its zoom for a second
        shot.reset();
        w.capture_canvas([&shot](const NavImage& n) { shot = n; });
        pump_until([&] { return shot.has_value(); }, Clock::now() + std::chrono::seconds(5));
        return shot;
    };
    const auto lines_of = [&](InfoOverlay m) {   // what send_overlay draws for mode m
        const QSize s = w.photo_size();
        return overlay_lines(m, photo.filename().wstring(), s.width(), s.height(), w.exif());
    };
    const auto lines_text = [&](InfoOverlay m) {
        std::string text;
        for (const std::wstring& l : lines_of(m)) text += (text.empty() ? "" : "|") + narrow(l);
        return text;
    };
    // B is A with Info 1's picture placed from the canvas corner (send_overlay's place); ink: B's white pixels in it
    // where A's are not.
    const auto placed = [&](const std::optional<NavImage>& under, const std::optional<NavImage>& with, int& ink) {
        const QImage pic = style::overlay_image(lines_of(InfoOverlay::Info1), dpr);
        // The text block's top-left: kOverlayMargin logical px (P9-R24), written without kTypeScale.
        const int at = int(std::lround(theme::kOverlayMargin * dpr));
        const int x0 = at + pic.offset().x(), y0 = at + pic.offset().y(), x1 = x0 + pic.width(), y1 = y0 + pic.height();
        if (!under || !with || pic.isNull() || under->width != with->width || under->height != with->height ||
            x0 < 0 || y0 < 0 || x1 > under->width || y1 > under->height)
            return false;
        const auto px = [](const NavImage& n, int x, int y) { return n.bgra[size_t(y) * size_t(n.width) + size_t(x)]; };
        const auto least = [](uint32_t c) { return std::min({c & 255, (c >> 8) & 255, (c >> 16) & 255}); };
        ink = 0;
        for (int y = 0; y < under->height; ++y)
            for (int x = 0; x < under->width; ++x) {
                const uint32_t u = px(*under, x, y), v = px(*with, x, y);
                if (x < x0 || x >= x1 || y < y0 || y >= y1) {
                    if (u != v) return false;
                } else if (least(v) >= 250 && least(u) < 250) {
                    ++ink;
                }
            }
        const int gap = at + int(std::lround((1.2 * theme::kOverlayNameFont + theme::kOverlayLineTop[1]) / 2 * dpr));
        return px(*under, at, gap) == px(*with, at, gap);   // no box between the first two lines
    };
    w.set_info_overlay(InfoOverlay::Off);
    const std::optional<NavImage> a = grab();
    w.action(Act::InfoOverlay)->trigger();
    bool overlay_ok = w.info_overlay() == InfoOverlay::Info1;
    const std::optional<NavImage> b = grab();
    int ink = 0, ink_100 = 0;
    overlay_ok = overlay_ok && placed(a, b, ink) && ink >= 50;
    w.action(Act::ActualSize)->trigger();   // at 100 %, Info 1 on (B), then off (A)
    const std::optional<NavImage> b_100 = grab();
    w.set_info_overlay(InfoOverlay::Off);
    const std::optional<NavImage> a_100 = grab();
    overlay_ok = overlay_ok && placed(a_100, b_100, ink_100);
    w.set_info_overlay(InfoOverlay::Info1);
    w.action(Act::Fit)->trigger();
    const std::string info1_text = lines_text(InfoOverlay::Info1);
    w.action(Act::InfoOverlay)->trigger();
    overlay_ok = overlay_ok && w.info_overlay() == InfoOverlay::Info2;
    const size_t navs_before = navs;
    // plan 25c (P25c-R4): the exposure's own Release would make the photo set by hand, one step; the print exposure's same-settings Release makes none
    w.settings_changed(w.settings(), Change{"print_exposure", false, false});
    overlay_ok = overlay_ok &&
                 pump_until([&] { return navs > navs_before; }, Clock::now() + std::chrono::seconds(10)) &&
                 nav_load && nav->width == nav_load->width && nav->height == nav_load->height &&
                 nav->bgra == nav_load->bgra;
    const std::string info2_text = lines_text(InfoOverlay::Info2);
    w.action(Act::InfoOverlay)->trigger();
    const std::optional<NavImage> c = grab();
    overlay_ok = overlay_ok && w.info_overlay() == InfoOverlay::Off && a && c && c->bgra == a->bgra &&
                 w.history().steps() == steps_before;
    // overlay_open (final fix 2, M3): Info 1 on, the photo opened again (a new generation). The frames presented from
    // the open until the new photo's first picture (its Preview or Load frame) still draw the photo before, and none
    // carries the new photo's overlay (FrameTimes::overlay); that first picture carries it. Its Load waited for, so the
    // parts after run on it as before. old=: how many frames came before it (at least the open's View).
    w.set_info_overlay(InfoOverlay::Info1);
    reopening = true;   // its Load is not the film render judged above
    watching = true;
    w.open_photo(photo);
    const uint64_t reopened = w.generation();
    const auto new_frame = [&](const FrameTimes& f, bool load) {
        return f.generation == reopened && (f.kind == JobKind::Load || (!load && f.kind == JobKind::Preview));
    };
    const auto loaded = [&] {
        return std::ranges::any_of(opened_frames, [&](const FrameTimes& f) { return new_frame(f, true); });
    };
    pump_until(loaded, Clock::now() + std::chrono::seconds(20));
    watching = false;
    const auto first_new =
        std::ranges::find_if(opened_frames, [&](const FrameTimes& f) { return new_frame(f, false); });
    const auto old_frames = size_t(first_new - opened_frames.begin());
    std::string overlay_open = "ok";
    if (first_new == opened_frames.end()) overlay_open = "WRONG(no_new_frame)";
    else if (old_frames == 0) overlay_open = "WRONG(no_old_frame)";
    else if (std::any_of(opened_frames.begin(), first_new, [&](const FrameTimes& f) { return f.overlay == reopened; }))
        overlay_open = "WRONG(new_name_on_old)";
    else if (first_new->overlay != reopened) overlay_open = "WRONG(first_without)";
    w.set_info_overlay(info_overlay_option(o));   // the --out picture shows what --info-overlay asked for

    // P8-R32 (owner check S1, clip_ends; histogram first only): settings_changed Releases, each judged by its own count
    // (the card's clip() as that count arrives): exposure +5 EV and film exposure +5 EV light all three highlights
    // (plus10); exposure +5 EV alone, the owner's case, some (plus5; with --out the window picture <out>-clip then);
    // exposure -5 EV and film exposure -10 EV all three shadows (minus15); back at 0 EV both are only recorded (zero).
    // Then S1's own pair, Portra 800 -> Ultra Endura, at +5 EV lights some highlights (s1) and darkened as minus15
    // all three shadows (s1_minus15), and the settings go back.
    // ends_ms (pre-flight 3 F59), from the frame log: each of those Releases measured its ends (> 0; the median of
    // the four exposure ones, and s1's, the ends Pipeline's first precompute of that film: ends_film_ms); every Drag
    // frame between them 0. Then the photo opened again under custom WB measures its ends again (reopen_ends_ms > 0).
    // Recorded: the shares at each end of zero, plus5 and minus15 (zero_pct ...: R, G, B shadow/highlight %).
    std::string clip_res = "n/a", clip_line;
    if (histogram_first && !o.no_clip_ends) {
        const auto t_clip = Clock::now();
        const RenderSettings start = w.settings();
        const auto release = [&](const RenderSettings& s, std::string_view control) -> std::optional<Released> {
            const size_t from = releases.size();
            w.settings_changed(s, Change{control});
            if (!pump_until([&] { return releases.size() > from && releases[from].clip; },
                            Clock::now() + std::chrono::seconds(10)) ||
                releases[from].f.settings != s)
                return std::nullopt;
            return releases[from];
        };
        const auto bits = [](const std::optional<Released>& r, bool shadows) {
            return r ? int(shadows ? r->clip->shadows : r->clip->highlights) : -1;
        };
        RenderSettings s = start;
        s.exposure_ev = 5, s.film_exposure_ev = 5;
        const std::optional<Released> plus10 = release(s, "exposure_ev");
        s.film_exposure_ev = 0;
        const std::optional<Released> plus5 = release(s, "film_exposure_ev");
        bool clip_saved = true;
        if (!o.out.empty()) {
            std::filesystem::path clip_png = o.out;
            clip_png.replace_filename(o.out.stem().wstring() + L"-clip" + o.out.extension().wstring());
            std::optional<NavImage> pic;
            wait_zoom_text_gone(w);
            w.capture_canvas([&pic](const NavImage& n) { pic = n; });
            clip_saved = pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(5)) &&
                         window_image(w, w.devicePixelRatioF(), &*pic)
                             .save(QString::fromStdWString(clip_png.wstring()));
        }
        s.exposure_ev = -5, s.film_exposure_ev = -10;
        const std::optional<Released> minus15 = release(s, "exposure_ev");
        s.exposure_ev = 0, s.film_exposure_ev = 0;
        const std::optional<Released> zero = release(s, "exposure_ev");
        s.film = "kodak_portra_800", s.print = "kodak_ultra_endura", s.exposure_ev = 5;
        const std::optional<Released> s1 = release(s, "film");
        s.exposure_ev = -5, s.film_exposure_ev = -10;   // S1's pair darkened as minus15 (Task 20 fix round 1)
        const std::optional<Released> s1_minus15 = release(s, "exposure_ev");
        const std::optional<Released> back = release(start, "film");
        // The frame log has a job once its count and Navigator pass are done: wait for the last Release there.
        const auto logged = [&](const std::optional<Released>& r) -> std::optional<FrameTimes> {
            for (const FrameTimes& f : w.renderer()->frames())
                if (r && f.kind == JobKind::Release && f.event == r->f.event) return f;
            return std::nullopt;
        };
        pump_until([&] { return !back || logged(back); }, Clock::now() + std::chrono::seconds(5));
        std::vector<double> exposure_ms;
        bool measured = true;
        for (const auto* r : {&plus10, &plus5, &minus15, &zero}) {
            const std::optional<FrameTimes> f = logged(*r);
            measured = measured && f && f->ends_ms > 0;
            if (f) exposure_ms.push_back(f->ends_ms);
        }
        const std::optional<FrameTimes> film_f = logged(s1);
        measured = measured && film_f && film_f->ends_ms > 0;
        bool drags_zero = true;
        for (const FrameTimes& f : w.renderer()->frames())
            if (f.kind == JobKind::Drag && f.start >= t_clip) drags_zero = drags_zero && f.ends_ms == 0;
        // Task 20 follow-up: a new photo measures its ends again, its settings unchanged (under custom WB its as-shot
        // light enters the ends render): custom WB 3200 K, the photo opened once more, its Load (frame log) has
        // ends_ms > 0; then the start settings again.
        RenderSettings wb = start;
        wb.wb_custom = true, wb.wb_temperature_k = 3200;
        const bool wb_set = release(wb, "wb_temperature_k").has_value();
        reopening = true;
        w.open_photo(photo);
        const uint64_t again = w.generation();
        std::optional<FrameTimes> load;
        pump_until(
            [&] {
                for (const FrameTimes& f : w.renderer()->frames())
                    if (f.kind == JobKind::Load && f.generation == again) load = f;
                return load.has_value();
            },
            Clock::now() + std::chrono::seconds(20));
        const bool remeasured = wb_set && load && load->settings == wb && load->ends_ms > 0;
        const bool restored = release(start, "wb_temperature_k").has_value();
        const bool ok = bits(plus10, false) == 7 && bits(plus5, false) > 0 && bits(minus15, true) == 7 && zero &&
                        bits(s1, false) > 0 && bits(s1_minus15, true) == 7 && back && clip_saved && measured &&
                        drags_zero && remeasured && restored;
        clip_res = ok ? "ok" : "WRONG";
        // The shares (% of the samples) at the black / white end of R, G, B: the numbers behind the triangles
        const auto pct = [](const std::optional<Released>& r) {
            if (!r || r->data.samples == 0) return std::string("none");
            const ClipCounts n = clip_counts(r->data);
            const double s = r->data.samples / 100.0;
            char t[128];
            std::snprintf(t, sizeof t, "%.4f/%.4f,%.4f/%.4f,%.4f/%.4f", n.shadows[0] / s, n.highlights[0] / s,
                          n.shadows[1] / s, n.highlights[1] / s, n.shadows[2] / s, n.highlights[2] / s);
            return std::string(t);
        };
        char text[768];
        std::snprintf(text, sizeof text,
                      " plus10=%d plus5=%d minus15=%d zero=%d/%d ends_ms=%.1f ends_film_ms=%.1f s1=%d "
                      "s1_minus15=%d reopen_ends_ms=%.1f zero_pct=%s plus5_pct=%s minus15_pct=%s s1_minus15_pct=%s"
                      "%s%s%s%s",
                      bits(plus10, false), bits(plus5, false), bits(minus15, true), bits(zero, true),
                      bits(zero, false), median_of(exposure_ms), film_f ? film_f->ends_ms : -1.0, bits(s1, false),
                      bits(s1_minus15, true), load ? load->ends_ms : -1.0, pct(zero).c_str(), pct(plus5).c_str(),
                      pct(minus15).c_str(), pct(s1_minus15).c_str(),
                      measured ? "" : " ends=WRONG(not_measured)", drags_zero ? "" : " drag_ends=WRONG",
                      clip_saved ? "" : " clip_picture=WRONG",
                      remeasured && restored ? "" : " reopen=WRONG(not_measured_again)");
        clip_line = text;
    }

    // P8-R11: the fitted window picture, with the canvas as a View frame presented it, once the card holds the
    // current scope's count (P8-R15).
    bool window_ok = true, cards_ok = true, marks_ok = true;
    if (!o.out.empty()) {
        if (const ViewMarks marks = marks_option(o); marks != ViewMarks{}) {   // plan 11 task 9: --guide, --aspect, --clipping, --split
            const Clock::time_point t_marks = Clock::now();
            w.set_view_marks(marks);
            // the View with them is on screen, with the split also the frame that rendered its "before" (no fixed wait)
            marks_ok = pump_until([&] { return marks.split ? before_seen : last_view >= t_marks; },
                                   Clock::now() + std::chrono::seconds(30));
        }
        for (const char* id : {"scene_curve", "tone_curve"})   // plan 11 task 5: the curve sections as asked for
            if (CurveEditor* ed = w.adjustments().curve_editor(id)) ed->set_parametric(o.curve_mode == "parametric");
        if (!o.scroll_to.empty()) {
            Panel& panel = w.adjustments();
            settle(100);   // the sections' new height
            if (const QWidget* target = panel.control_widget(o.scroll_to))
                panel.verticalScrollBar()->setValue(target->mapTo(panel.widget(), QPoint(0, 0)).y() - theme::kSectionHead - 4);
            settle(100);
        }
        if (o.wait_cards) {   // P11-R12: the picture only once every card has its picture (the window asks for them)
            Panel& cards_panel = w.adjustments();
            if (o.scroll_to.empty()) cards_panel.ensureWidgetVisible(cards_panel.film_cards());
            if (CardStrip* strip = cards_panel.film_cards(); strip && !o.film_card.empty())   // plan 15d task 3: the strip at that card
                if (const std::optional<size_t> i = strip->index_of(o.film_card))
                    strip->set_scroll(std::max(0, int(strip->card_rect(*i).left() + strip->scroll() - theme::kPanelPad)));
            cards_ok = pump_until([&] { return w.cards_complete(); }, Clock::now() + std::chrono::seconds(120));
            settle(100);
        }
        if (o.without_film && w.action(Act::WithoutFilm)->isEnabled()) {   // film-none plan task 5: the `\` button on for the picture
            w.action(Act::WithoutFilm)->trigger();
            settle(1500);
        }
        if (o.negative && w.action(Act::Negative)->isEnabled()) {   // plan 16b task 5: the Show Negative button on for the picture
            w.action(Act::Negative)->trigger();
            settle(1500);
        }
        const display::ScopePass now = scope_pass(card->scope(), card->wave_mode());
        window_ok = marks_ok && cards_ok && pump_until([&] { return card->data().pass == now && card->data().samples > 0; },
                               Clock::now() + std::chrono::seconds(5));
        t = Clock::now();
        w.action(Act::Fit)->trigger();
        window_ok = window_ok && view_after(t);
        if (window_ok) {
            wait_zoom_text_gone(w);
            w.capture_canvas([&picture](const NavImage& n) { picture = n; });
            window_ok =
                pump_until([&] { return picture.has_value(); }, Clock::now() + std::chrono::seconds(5)) &&
                window_image(w, w.devicePixelRatioF(), &*picture).save(QString::fromStdWString(o.out.wstring()));
        }
    }

    // Close while a View is in flight: the canvas's resizeEvent posts it and the GPU thread starts on it (swapchain
    // recreate) at once. The resize must have reached the canvas (else no View was in flight) and the close must have
    // finished within kCloseLimit.
    constexpr double kCloseLimit = 5000;
    CanvasWidget* canvas = w.canvas();
    canvas->on_redraw = [&resized, redraw = canvas->on_redraw, canvas, before = canvas->size()] {
        redraw();
        resized = resized || canvas->size() != before;
    };
    w.resize(1100, 700);
    pump_until([&] { return resized; }, Clock::now() + std::chrono::seconds(5));
    // info_narrow (P8-R27, pre-flight F42): in the narrow window no two drawn pieces overlap and the last ends inside
    // kInfoPad; the pieces kept are the sentence's less the first k of the drop order (the change, the exposure from
    // its last, the paper, the film, the state), as the line rests and with a change set on it as a Drag frame sets it.
    QFont tabular = style::font(theme::kInfoFont);   // the change's (InfoLine: tabular figures)
    tabular.setFeature(QFont::Tag("tnum"), 1);
    const QFontMetricsF figures(tabular);
    const auto laid_out = [&](const InfoSentence& s) {   // the drop order's k, or -1
        const std::vector<InfoLine::DrawnPiece> d = info_line->drawn();
        double before = -1e9;
        for (const InfoLine::DrawnPiece& p : d) {
            if (p.x < before) return -1;
            before = p.text == s.change ? p.x + figures.horizontalAdvance(QString::fromStdWString(p.text)) : end_of(p);
            if (p.text == s.state) before += theme::kInfoDot + theme::kInfoDotGap;
        }
        if (before > info_line->width() - theme::kInfoPad) return -1;
        std::vector<std::wstring> order;
        if (!s.change.empty()) order.push_back(s.change);
        order.insert(order.end(), s.exposure.rbegin(), s.exposure.rend());
        for (const std::wstring* p : {&s.paper, &s.film, &s.state})
            if (!p->empty()) order.push_back(*p);
        std::vector<std::wstring> drawn;
        for (const InfoLine::DrawnPiece& p : d) drawn.push_back(p.text);
        for (size_t k = 0; k <= order.size(); ++k) {
            const auto dropped = order.begin() + std::ptrdiff_t(k);
            std::vector<std::wstring> kept;
            for (const InfoPiece& p : info_pieces(s))
                if (std::find(order.begin(), dropped, p.text) == dropped) kept.push_back(p.text);
            if (kept == drawn) return int(k);
        }
        return -1;
    };
    const InfoSentence resting = info_line->sentence();
    InfoSentence busy = resting;
    busy.busy = true;
    busy.state = tr(Str::InfoDeveloping);
    busy.change = step_label("exposure_ev", w.settings(), Vec2{}, w.adjustments().profiles());
    const int k_rest = laid_out(resting);
    w.info_line()->set_sentence(busy);
    const int k_busy = laid_out(busy);
    w.info_line()->set_sentence(resting);
    const std::string narrow_line = narrow(info_line->shown());
    const bool narrow_ok = k_rest >= 0 && k_busy >= 0;
    // P8-R17 (pre-flight F35): the run is in the theme --theme asked for, and Settings › Theme has it ticked.
    const bool light = o.theme == "light_gray";
    const bool theme_ok =
        style::current_theme() == (light ? theme::ThemeName::LightGray : theme::ThemeName::DarkGray) &&
        w.action(light ? Act::ThemeLightGray : Act::ThemeDarkGray)->isChecked();
    const double close_ms = close();
    const bool close_ok = w.closed() && close_ms <= kCloseLimit;
    std::snprintf(line, sizeof line,
                  "selftest-open: photo=%s size=%dx%d preview_ms=%s film_ms=%.1f ready_ms=%.1f opened=%d "
                  "close_ms=%.1f extent=%dx%d widget=%dx%d dpr=%.2f threshold=%d nav=%dx%d%s nav_click=%s pan=%s "
                  "info=%s info_centre=%s info_narrow=%s narrow_drop=%d/%d ae=%s scope=%s preview_empty=%s "
                  "camera=%s%s wave=%s fold=%s clip_ends=%s%s theme=%s%s overlay=%s ink=%d/%d overlay_open=%s "
                  "old=%zu info1=\"%s\" info2=\"%s\"%s%s%s%s%s peak_working_set_mib=%.1f peak_commit_mib=%.1f",
                  name_of(last_full->generation).c_str(), last_full->width, last_full->height, preview_ms,
                  ms(film->presented), ms_of(t_ready - t_start), o.photo2.empty() ? 1 : 2, close_ms, extent_w, extent_h,
                  widget.width(), widget.height(), dpr, threshold, nav ? nav->width : -1, nav ? nav->height : -1,
                  nav_ok ? "" : "(WRONG)", click_ok ? "ok" : "WRONG", pan_ok ? "ok" : "WRONG",
                  info_ok ? "ok" : "WRONG", info_centre ? "ok" : "WRONG",
                  narrow_ok ? "ok" : ("WRONG(" + narrow_line + ")").c_str(), k_rest, k_busy,
                  ae_off ? "off" : "WRONG", scope_res.c_str(), preview_res.c_str(), camera_res.c_str(),
                  focal_res.c_str(), wave_res.c_str(), fold_res.c_str(), clip_res.c_str(), clip_line.c_str(),
                  o.theme.c_str(), theme_ok ? "" : "(WRONG)",
                  overlay_ok ? "ok" : "WRONG", ink, ink_100, overlay_open.c_str(), old_frames, info1_text.c_str(),
                  info2_text.c_str(),
                  o.out.empty() ? "" : window_ok ? " window=saved" : " window=WRONG",
                  ok ? "" : " WRONG (expected the last-opened photo at its RAW size)",
                  resized ? "" : " WRONG (the resize before the close never reached the canvas)",
                  close_ok ? "" : " WRONG (close took longer than 5 s)", extent_ok ? "" : " WRONG (extent)",
                  peak_working_set_mib(), peak_commit_mib());
    print_line(line, o.report);
    const bool scopes_ok = !histogram_first || (scope_res == "ok" && preview_res != "WRONG" && camera_res == "ok" &&
                                                wave_res == "ok" && fold_res == "ok" && (clip_res == "ok" || o.no_clip_ends));
    return ok && resized && close_ok && extent_ok && nav_ok && click_ok && pan_ok && info_ok && info_centre &&
                   narrow_ok && ae_off && window_ok && scopes_ok && theme_ok && overlay_ok && overlay_open == "ok"
               ? 0
               : 1;
}

}  // namespace otaru::app
