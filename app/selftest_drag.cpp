#include <QCoreApplication>
#include <QKeyEvent>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/color_wheel.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/grading_panel.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "app/main_window.hpp"
#include "app/mask_panel.hpp"
#include "app/panel.hpp"
#include "app/point_color_panel.hpp"
#include "app/platform.hpp"
#include "app/scopes.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/view.hpp"
#include "engine/edit_layer.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

namespace {

// plan 11 task 5 (P11-R6, P11-R19): slider_script's drags on a curve editor's plot instead: the first press on the identity
// curve at x 0.5 adds a point (nothing changes), then the same triangle of moves, 0.016 of the plot up and down, 25 per
// leg, stays between y 0.5 and 0.9; each later press takes that point where the drag left it.
std::vector<Post> curve_script(CurveEditor* ed, std::vector<QEvent::Type>& types) {
    std::vector<Post> script;
    double y = 0.5;
    const auto add = [&](QEvent::Type type, int wait_ms) {
        script.push_back({ed, mouse(ed, type, ed->to_widget({0.5, y})), wait_ms});
        types.push_back(type);
    };
    constexpr int kMoves[] = {125, 38, 38, 38}, kGapMs[] = {0, 5, 20, 40};
    for (int k = 0, moved = 0; k < 4; ++k) {
        add(QEvent::MouseButtonPress, kGapMs[k]);
        for (int i = 0; i < kMoves[k]; ++i, ++moved) {
            y += (moved / 25) % 2 ? -0.016 : 0.016;
            add(QEvent::MouseMove, 8);
        }
        add(QEvent::MouseButtonRelease, 8);
    }
    return script;
}

// plan 12 task 8 (P12-R10): the same triangle on a Color Grading wheel: every press, move and release goes to the wheel at the
// handle of hue 30 degrees and the saturation r, which runs 0.3 -> 0.7 -> 0.3 (0.016 a move, 25 moves a leg). The first press
// jumps the handle from the wheel's rest to r 0.3; each later press takes it where the drag left it.
std::vector<Post> wheel_script(ColorWheel* wheel, std::vector<QEvent::Type>& types) {
    std::vector<Post> script;
    double r = 0.3;
    const auto add = [&](QEvent::Type type, int wait_ms) {
        script.push_back({wheel, mouse(wheel, type, handle_of(GradeWheel{30, r, 0}, wheel->centre(), wheel->radius())), wait_ms});
        types.push_back(type);
    };
    constexpr int kMoves[] = {125, 38, 38, 38}, kGapMs[] = {0, 5, 20, 40};
    for (int k = 0, moved = 0; k < 4; ++k) {
        add(QEvent::MouseButtonPress, kGapMs[k]);
        for (int i = 0; i < kMoves[k]; ++i, ++moved) {
            r += (moved / 25) % 2 ? -0.016 : 0.016;
            add(QEvent::MouseMove, 8);
        }
        add(QEvent::MouseButtonRelease, 8);
    }
    return script;
}

// plan 13 task 6 (P13-R10): the same four bursts on a development-time chip row: a press and a let-go on a chip, then the next,
// 40 ms apart (a person's fastest clicks), the chips taken in the order 4th, 1st, 3rd, 2nd, 5th, 3rd ... so every click changes the
// time; 20 clicks, then three bursts of 6 after 5, 20 and 40 ms more. Each click is a Drag job with a Release behind it (a change
// of the time re-runs the film stage in every frame).
std::vector<Post> chip_script(const std::vector<Chip*>& chips, std::vector<QEvent::Type>& types) {
    std::vector<Post> script;
    const size_t n = chips.size();
    const size_t order[] = {n - 2, 0, n - 3, 1, n - 1, n / 2};   // n >= 5: no two in a row the same
    constexpr int kClicks[] = {20, 6, 6, 6}, kGapMs[] = {0, 5, 20, 40};
    size_t at = 0;
    for (int k = 0; k < 4; ++k)
        for (int i = 0; i < kClicks[k]; ++i, ++at) {
            Chip* c = chips[order[at % 6]];
            const QPointF mid(c->width() / 2.0, c->height() / 2.0);
            script.push_back({c, mouse(c, QEvent::MouseButtonPress, mid), i == 0 ? kGapMs[k] : 32});
            types.push_back(QEvent::MouseButtonPress);
            script.push_back({c, mouse(c, QEvent::MouseButtonRelease, mid), 8});
            types.push_back(QEvent::MouseButtonRelease);
        }
    return script;
}

}  // namespace

// --selftest-drag <field> <photo> [--settings <json>] (<field> may be "tone_curve": the plot's point dragged, curve_script; or a Color Grading wheel, "edit_grade_shadows": wheel_script, in
// the 3-Way view's small wheel, with grade=ok on the line: the five views changed no setting and made no step, the three wheels sat
// as 3-Way places them, and the four drags made four steps;
// P6-R2, P7-R11, P7-R12, research D5.5, Review Focus 2): the app
// as in normal use, shown without activation over the screen's work area, starting from --settings
// (app_default_settings() without it, P8-R35) with auto exposure off, as the app has none (P8-R24). Once the first film
// render is on screen and the photo's as-shot light has reached the panel (the WB rows), drive() posts Qt mouse events,
// all made beforehand on this thread, to the field's SliderRow at point_at(t), one per 8 ms, timed by watching the
// clock (yield) and stamped just before each post (steady_clock, the frame log's clock): press on the thumb, a 1.0 s
// drag (125 moves), release; three 0.3 s drags (38 moves) pressed 5, 20 and 40 ms after a release; then 400 ms rest.
// Every move goes 0.016 of the track, 25 moves per leg of a triangle that stays on one side of the start. The real
// mouse and keyboard are never touched. The slider's event filter stamps each posted event's arrival; spontaneous mouse
// events (the real cursor over it) are dropped and counted (`ignored`). From the frame log of the photo:
// - frame_ms: job start -> present returned, Drag frames (median, p90); first_frame_ms: the run's first Drag frame's (plan 12 task 10, P12-R12);
// - event_ms: each move from its stamp to the present of the first Drag/Release frame whose job was made once that
//   move had arrived (median, p90, p99, max);
// - after_release_ms: event_ms of the first move of each re-drag (5 / 20 / 40 ms);
// - last=full: the last Drag/Release frame presented is the Release that the final let-go made, and the settings its
//   full render was made with equal the panel's final settings (Review Focus 2);
// - budget_usage_mib (the highest after any job), peak_working_set_mib (-1.0 when unreadable), validation_errors;
// - scope_ms (P8-R15): the scopes card's count of each Drag frame, present returned -> counts on the host (median,
//   p90); the card shows the histogram, or the RGB waveform with --scope waveform, or the vectorscope with --scope vectorscope.
// --info-overlay info1|info2 (P8-R29): the I overlay is on from before the open, so every frame composites it.
// --output-gamut oklch|cam16_classic (P10-R18): the run's output gamut (MainWindow::set_gamut_option), named on the
// line as gamut=; without it the default, oklch.
// --card (P11-R11, plan 11 task 7): once the film render is on screen and before the drag, one Card job of the panel's
// settings (144 x 122 device px) is rendered and waited for, so budget_usage_mib holds the card pipeline too
// (card=ok on the line; WRONG when no picture came).
// --guide, --guide-turn, --aspect, --clipping, --split (plan 11 task 9, P11-R13..R16): the marks over the photo, turned on
// once the film render is on screen. With --split the line also says split=ok: the "before" picture was rendered once
// (before_renders=1, when the split was turned on), by no Drag frame (drag_before=0), and the marks made no History step.
// Exit 0 when the frame_ms median <= 33 ms (P6-R2, P7-R12) and the first Drag frame is too (P12-R12; plan 21 task 4b: a first Drag frame
// that built lens_src_ is held to 250 ms, T4, and the second to 33 ms; the line says lens_src_built); with --record-frames only recorded, plan 9 task 10: the
// mist drags), last=full (every posted event reached the slider in order), ignored <= the releases, every Drag frame
// was counted with a scope_ms median <= 1.0 ms, every Drag and Release frame drawn was rendered in the run's gamut,
// (with --validate) there is no validation error and (with --gates) budget_usage_mib <= 6,144 (P9-R19); 2 when the
// photo cannot be loaded; else 1.
int selftest_drag(const Options& o) {
    // plan 24 task 9: "mask_edit_<key>" is the selected mask's row of the global control "edit_<key>" (--mask <n>: the n-th mask of --settings, the first without it)
    // plan 25b task 4: "mask_moire" is the same run on the mask's own Moire row (no global control behind it)
    const bool mask_moire_run = o.field == "mask_moire";
    const bool mask_run = o.field.starts_with("mask_edit_") || mask_moire_run;
    const std::string control_id = mask_run && !mask_moire_run ? "edit_" + o.field.substr(10) : o.field;
    const Control* c = mask_moire_run ? &mask_moire_control() : find_control(control_id);
    // plan 24 task 10: "mask_linear" drags the 0 % end handle of the first linear part of the --mask n-th mask (Masking mode, canvas events), like "guide"
    const bool mask_linear_run = o.field == "mask_linear";
    // plan 24 task 11: "mask_brush" paints a stroke into the first brush part of the --mask n-th mask (each move a point, so a Drag frame)
    // plan 29 task 5 (decision 8): "mask_erase" rubs the lower edge (y 0.62) of a painted brush part (its strokes replaced by 40 zigzag
    // strokes, r 0.08, over y 0.15..0.5) with the default eraser; "mask_edge" paints the same with the default brush
    // plan 29 task 5 fix round 1: "mask_rub" is mask_erase's eraser in short strokes (the owner's "살살 밀면"): once the warm-up is over,
    // 16 strokes of a press, 8 moves rubbed forth and back along the edge and a let-go, 100..300 ms apart; press_ms and the Release renders on the line
    const bool mask_rub_run = o.field == "mask_rub";
    const bool mask_erase_run = o.field == "mask_erase" || mask_rub_run, mask_edge_run = o.field == "mask_edge" || mask_erase_run;
    const bool mask_brush_run = o.field == "mask_brush" || mask_edge_run;
    const bool guide_run = o.field == "guide" || mask_linear_run || mask_brush_run;   // plan 21 task 5 (T6): the Guided tool's end dragged on the canvas, not a control
    const bool view_drag = o.crop_mode || o.field == "crop_angle";   // the angle's drag frames are View frames, in crop mode or outside it (final review F3 option b)
    if (!guide_run && (!c || (c->type != ControlType::Slider && c->type != ControlType::Curve && c->type != ControlType::Wheels &&
                              o.field != "film_development_time" && o.field != "paper_grade"))) {
        print_line("selftest-drag: usage error: not a slider, a curve, a wheel, film_development_time, paper_grade or guide: " + o.field, o.report);
        return 1;
    }
    // film None opens the app now; these drags are on a film (a --settings file names its own)
    RenderSettings start = o.settings.empty() ? portra_start(app_default_settings()) : load_render_settings(o.settings);
    start.auto_exposure = false;   // P8-R24: the app has none, whatever --settings says
    const size_t mask_n = size_t(std::max(o.mask, 1));
    if ((mask_run || mask_linear_run || mask_brush_run) && ((mask_run && c->type != ControlType::Slider) || start.masks.size() < mask_n)) {
        print_line("selftest-drag: " + o.field + " needs a slider and --settings with " + std::to_string(mask_n) + " masks", o.report);
        return 1;
    }
    if (mask_edge_run)   // the painted part (an owner-like mask, plan 29 task 5)
        for (MaskPart& p : start.masks[mask_n - 1].parts) {
            if (p.kind != PartKind::brush) continue;
            p.strokes.clear();
            for (int k = 0; k < 40; ++k) {
                Stroke st;
                st.r = 0.08;
                const double y0 = 0.15 + 0.35 * k / 39;
                for (int i = 0; i < 300; ++i) {
                    const double t = i / 299.0;
                    st.pts.push_back(pack_point({0.1 + 0.8 * (k % 2 ? 1 - t : t), y0 + 0.02 * std::sin(t * 6 * std::numbers::pi)}));
                }
                p.strokes.emplace_back(std::move(st));
            }
            break;
        }
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    // What the window's queued calls and the slider's filter write: declared first, so they outlive the window.
    bool film = false;
    size_t before_renders = 0;   // frames of this photo that rendered the split's "before" picture
    std::optional<Clock::time_point> last_release;   // the job event of the latest Release presented
    std::wstring error;
    std::vector<float> full_px;   // plan 12 task 9: the last full render's pixels, for the Point Color runs (the eyedropper's read is compared with them)
    std::vector<Post> script;   // its events are owned by Qt once posted, deleted once delivered: compared, never read
    std::vector<Clock::time_point> stamps, dispatched;
    size_t ignored = 0;
    Filter arrivals;
    MainWindow w(/*activate=*/false);
    w.set_carry_settings(true);   // off at first (owner 2026-11-26, spec 6.70 3): this test relies on carrying
    if (o.output_gamut) w.set_gamut_option(*o.output_gamut);   // P10-R18: this run's gamut, never saved
    w.set_scope(o.scope == "waveform" ? ScopeKind::Waveform
                : o.scope == "vectorscope" ? ScopeKind::Vector
                                           : ScopeKind::Histogram,
                WaveMode::Rgb);
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-drag: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    w.settings_changed(start, Change{});   // no photo yet: only kept; open_photo gives them to the panel and the loader
    w.set_info_overlay(info_overlay_option(o));   // P8-R29: --info-overlay, drawn over every frame once the photo opens
    w.show();
    cover_work_area(w);

    w.on_frame = [&](const FrameTimes& f) {
        if (f.generation != w.generation()) return;
        if (f.kind == JobKind::Load) film = true;
        if (f.before_rendered) ++before_renders;
        if (f.kind == JobKind::Release || (view_drag && f.kind == JobKind::View)) last_release = f.event;   // --crop-mode: the angle drag ends on a View, not a Release
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    Panel& panel = w.adjustments();
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    const bool point_run = o.field.starts_with("edit_point");   // plan 12 task 9: the Point Color sliders: the eyedropper checks too
    if (ready && point_run)
        w.renderer()->on_full_pixels = [&](JobKind, std::span<const float> px) { full_px.assign(px.begin(), px.end()); };
    const ViewMarks marks = marks_option(o);
    if (o.marks_first && marks != ViewMarks{}) w.set_view_marks(marks);   // before the photo: its Load frame never renders "before"
    w.open_photo(o.photo);
    const bool shown = ready && pump_until([&] { return (film && panel.photo()) || !error.empty(); }, deadline);
    if (!error.empty() || !shown) {
        print_line(!error.empty() ? "selftest-drag: load error: " + narrow(error)
                                  : "selftest-drag: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }

    // plan 20 task 5: the Sony profile of the CC0 photo has no vignetting (unverified), so that row is grey and takes no mouse; a lens drag is
    // measured with a profile that has all three components shown (the panel's greys only: the render and its settings are the photo's own)
    const bool manual_run = o.field.starts_with("lens_manual_") || o.field.starts_with("defringe_");   // plan 20b: the Manual fold's rows (live with no profile: no info is given)
    if (o.field.starts_with("lens_") && !manual_run) panel.set_lens_info(LensInfo{LensSource::SonyEmbedded, true, true, true});
    if (manual_run && panel.manual_fold() && !panel.manual_fold()->open()) {   // folded at first: opened as a hand would (a click on its header)
        panel.manual_fold()->click();
        settle(100);
    }
    // plan 11 task 9: --guide, --aspect, --clipping, --split: the marks over the photo, on before the drag. The split's
    // "before" is rendered once, when it is turned on (P11-R16); it is no undo step.
    const size_t steps_before = w.history().steps();
    bool before_ok = true;
    if (marks != ViewMarks{}) {
        if (!o.marks_first) w.set_view_marks(marks);
        if (marks.split)
            before_ok = pump_until([&] { return before_renders > 0; },
                                   std::min(deadline, Clock::now() + std::chrono::seconds(10)));
        settle(300);
    }
    const bool marks_no_step = w.history().steps() == steps_before;

    bool card = !o.card;   // --card: one card rendered before the drag
    if (o.card) {
        w.on_card = [&](const CardImage& img) { card = img.width > 0; };
        Job j;
        j.kind = JobKind::Card;
        j.generation = w.generation();
        j.settings = panel.settings();
        j.card_w = 144, j.card_h = 122;
        w.renderer()->post(std::move(j));
        pump_until([&] { return card; }, std::min(deadline, Clock::now() + std::chrono::seconds(10)));
    }

    // P12-R12 (plan 12 task 10): a hand reaches the slider more than 150 ms after the film render is shown; the render thread's idle
    // warm-up of the preview pipeline (one render of the Load's settings) runs in that time, so the first Drag frame is a warm one
    // as the person's is (the drag used to start in the very next millisecond, a cold preview: first_frame_ms 37 to 41).
    if (o.at_100) {
        w.zoom_to(1);
        settle(500);
    }
    if (o.crop_mode) {   // plan 15c task 6: crop mode on before the drag (the real photo's box drawn over the turned picture); its drag frames are View frames
        w.set_crop_mode(true);
        settle(500);
    }
    // plan 21 task 5 (T6, P21-R8): the Guided tool on (Upright to Guided, one step), two nearly vertical guides drawn with real canvas events (a leaning building's two sides,
    // two steps), then the script below drags the lower end of the second one: every move is a Drag frame, the Upright solved again from the guides (task 3's approximation)
    bool guide_ok = true;
    std::string guide_note;
    size_t guide_steps0 = 0;
    std::optional<QPointF> guide_handle;   // the dragged end's place on the canvas (logical px)
    double guide_dx = 0;                   // a move's x offset: 0.0006 of the frame's width, in logical px
    if (guide_run && !mask_linear_run && !mask_brush_run) {
        const auto canvas_at = [&](double fx, double fy) {   // frame px -> the canvas's logical px (the fitted view; crop mode's frame)
            const QSize cs = w.canvas()->device_size(), f = w.shown_size();
            const double dpr = w.canvas()->devicePixelRatioF();
            const display::CanvasView v = display::fit_view(f.width(), f.height(), cs.width(), cs.height(), int(std::lround(theme::kCanvasInset * dpr)));
            return QPointF((fx - v.ox) / v.scale / dpr, (fy - v.oy) / v.scale / dpr);
        };
        const auto send_mouse = [&](QEvent::Type t, QPointF p) {
            QMouseEvent* e = mouse(w.canvas(), t, p);
            QCoreApplication::sendEvent(w.canvas(), e);
            delete e;
        };
        const auto draw = [&](double x0, double y0, double x1, double y1) {   // shares of the frame: a drag in six moves
            const QSize f = w.shown_size();
            const QPointF a = canvas_at(x0 * f.width(), y0 * f.height()), b = canvas_at(x1 * f.width(), y1 * f.height());
            send_mouse(QEvent::MouseButtonPress, a);
            for (int i = 1; i <= 6; ++i) send_mouse(QEvent::MouseMove, a + (b - a) * (i / 6.0));
            send_mouse(QEvent::MouseButtonRelease, b);
            settle(900);
        };
        guide_steps0 = w.history().steps();
        w.set_guide_mode(true);
        settle(900);
        draw(0.30, 0.20, 0.31, 0.80);
        draw(0.70, 0.20, 0.68, 0.80);
        const RenderSettings now = panel.settings();
        guide_ok = w.guide_mode() && now.transform.guides.size() == 2 && w.history().steps() == guide_steps0 + 3 &&
                   w.history().step(guide_steps0 + 2).control == "guide_add" && now.transform.acts();
        if (!guide_ok)
            guide_note = " (the tool did not take two guides: " + std::to_string(now.transform.guides.size()) + " guides, " +
                         std::to_string(w.history().steps() - guide_steps0) + " steps)";
        const PxSize f = turned_size(w.photo_size().width(), w.photo_size().height(), now.geometry);
        const Vec3 v = transform_matrix(now.transform, f.w, f.h) * Vec3{now.transform.guides.back().b[0] * f.w, now.transform.guides.back().b[1] * f.h, 1};
        guide_handle = canvas_at(v[0] / v[2], v[1] / v[2]);
        guide_dx = canvas_at(0.0006 * f.w, 0).x() - canvas_at(0, 0).x();
    }
    if (mask_run || mask_linear_run || mask_brush_run) {   // plan 24 task 9: Masking mode on, the n-th mask selected; the drag is on its row of the block (the overlay is hidden meanwhile, R13)
        w.set_mask_mode(true);
        panel.masks()->select_mask(start.masks[mask_n - 1].id);
        settle(300);
        if (mask_brush_run) {   // the brush prepared, the first brush part selected (the stroke goes into it); pressed at (0.4, 0.5) of the picture
            const Mask& m = start.masks[mask_n - 1];
            const auto part = std::find_if(m.parts.begin(), m.parts.end(), [](const MaskPart& p) { return p.kind == PartKind::brush; });
            if (part == m.parts.end()) {
                print_line("selftest-drag: mask_brush needs a brush part in mask " + std::to_string(mask_n), o.report);
                w.close();
                return 1;
            }
            panel.masks()->prepare(MaskPrep{MaskTool::Brush, false, Join::add});
            panel.masks()->select_part(m.id, part->id);
            if (mask_edge_run) {   // the eraser's (or A's) chip with its default set
                BrushSets b = panel.masks()->brush();
                b.use = mask_erase_run ? BrushUse::Erase : BrushUse::A;
                b.set(b.use) = BrushSet{};
                panel.masks()->set_brush(b);
            }
            settle(300);
            const QSize cs = w.canvas()->device_size(), f = w.shown_size();
            const double dpr = w.canvas()->devicePixelRatioF();
            const display::CanvasView v = display::fit_view(f.width(), f.height(), cs.width(), cs.height(), int(std::lround(theme::kCanvasInset * dpr)));
            const auto canvas_at = [&](Vec2 px) { return QPointF((px[0] - v.ox) / v.scale / dpr, (px[1] - v.oy) / v.scale / dpr); };
            guide_handle = canvas_at({0.4 * f.width(), (mask_edge_run ? 0.62 : 0.5) * f.height()});
            guide_dx = canvas_at({0.008 * f.width(), 0}).x() - canvas_at({0, 0}).x();   // past 0.1 r of the default 5 % brush: each move a point
        }
        if (mask_linear_run) {   // the first linear part selected: its 0 % end handle is where the script presses (the picture's px -> the canvas's logical px, the fitted view)
            const Mask& m = start.masks[mask_n - 1];
            const auto part = std::find_if(m.parts.begin(), m.parts.end(), [](const MaskPart& p) { return p.kind == PartKind::linear; });
            if (part == m.parts.end()) {
                print_line("selftest-drag: mask_linear needs a linear part in mask " + std::to_string(mask_n), o.report);
                w.close();
                return 1;
            }
            panel.masks()->select_part(m.id, part->id);
            settle(300);
            const QSize cs = w.canvas()->device_size(), f = w.shown_size();
            const double dpr = w.canvas()->devicePixelRatioF();
            const display::CanvasView v = display::fit_view(f.width(), f.height(), cs.width(), cs.height(), int(std::lround(theme::kCanvasInset * dpr)));
            const auto canvas_at = [&](Vec2 px) { return QPointF((px[0] - v.ox) / v.scale / dpr, (px[1] - v.oy) / v.scale / dpr); };
            guide_handle = canvas_at(s_to_screen(mask_map(w.settings(), w.photo_size().width(), w.photo_size().height(), f.width(), f.height()), part->b));
            guide_dx = canvas_at({0.0006 * f.width(), 0}).x() - canvas_at({0, 0}).x();
        }
    }
    settle(150);
    // The script, made on this thread (the slider's).
    SliderRow* row = guide_run ? nullptr : mask_run ? panel.masks()->slider(c->id) : panel.slider(c->id);
    CurveEditor* curve = guide_run ? nullptr : panel.curve_editor(c->id);
    ColorWheel* wheel = guide_run ? nullptr : panel.color_wheel(c->id);
    QWidget* target = guide_run ? static_cast<QWidget*>(w.canvas()) : curve ? static_cast<QWidget*>(curve) : wheel ? static_cast<QWidget*>(wheel) : static_cast<QWidget*>(row);
    std::vector<Chip*> chips;   // plan 13 task 6: film_development_time's chips (the shown ones of its row)
    if (!guide_run && (o.field == "film_development_time" || o.field == "paper_grade")) {   // plan 13b task 5: the grade chips too (Multigrade, seven chips)
        target = panel.control_widget(c->id);
        if (target)
            for (QToolButton* b : target->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                if (auto* ch = dynamic_cast<Chip*>(b); ch && !ch->isHidden()) chips.push_back(ch);
        if (chips.size() < 5) {
            print_line("selftest-drag: " + o.field + " needs a B&W film with five times or a paper with grades (--settings): " +
                           std::to_string(chips.size()) + " chips shown",
                       o.report);
            w.close();
            return 1;
        }
    }
    // plan 12 task 8: the wheel block's views are only views, and 3-Way puts the wheels where Lightroom does (the widgets' own
    // places, not the layout's numbers)
    bool grade_ok = true;
    std::string grade_note;
    const size_t grade_steps = w.history().steps();
    if (wheel) {
        GradingPanel* block = panel.grading();
        const RenderSettings shown = panel.settings();
        for (const int v : {4, 3, 2, 1, 0}) {
            block->set_view(GradeView(v));
            settle(30);
            if (v > 0 && block->layout().items.size() != 1) grade_note += " view" + std::to_string(v) + "?";
        }
        // the five cells of the view row fit the card in both languages (measured at the window's width)
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            block->retranslate();
            const int fit = block->views()->width();
            grade_note += std::string(" tabs_") + (l == Lang::En ? "en=" : "ko=") + std::to_string(fit);
            if (fit > block->width() - 2 * theme::kPanelPad) grade_note += "(TOO WIDE)";
        }
        set_language(was);
        block->retranslate();
        const ColorWheel* mid = panel.color_wheel("edit_grade_midtones");
        const ColorWheel* sh = panel.color_wheel("edit_grade_shadows");
        const ColorWheel* hi = panel.color_wheel("edit_grade_highlights");
        const bool placed = mid && sh && hi && mid->isVisible() && sh->isVisible() && hi->isVisible() &&
                            mid->geometry().center().y() < sh->geometry().center().y() &&
                            mid->geometry().center().y() < hi->geometry().center().y() &&
                            sh->geometry().center().x() < mid->geometry().center().x() &&
                            mid->geometry().center().x() < hi->geometry().center().x();
        if (!placed) grade_note += " (the three wheels are not placed as 3-Way)";
        if (panel.settings() != shown || w.history().steps() != grade_steps) grade_note += " (a view changed a setting or made a step)";
        grade_ok = grade_note.find("?") == std::string::npos && grade_note.find("(") == std::string::npos;
        panel.ensureWidgetVisible(target);
        settle(30);
    }
    if (!guide_run) panel.ensureWidgetVisible(target);
    std::vector<QEvent::Type> types;   // script[i].event's type, read after that event is gone
    // the end taken and moved along x in the slider's triangle (25 moves a leg, 125 in all), then let go
    const auto guide_script = [&] {
        std::vector<Post> sc;
        QPointF p = *guide_handle;
        const auto add = [&](QEvent::Type type, int wait_ms) {
            sc.push_back({w.canvas(), mouse(w.canvas(), type, p), wait_ms});
            types.push_back(type);
        };
        add(QEvent::MouseButtonPress, 0);
        for (int i = 0; i < 125; ++i) {
            p.setX(p.x() + ((i / 25) % 2 ? -guide_dx : guide_dx));
            add(QEvent::MouseMove, 8);
        }
        add(QEvent::MouseButtonRelease, 8);
        return sc;
    };
    const auto rub_script = [&] {   // mask_rub: 16 short strokes, each starting 2 moves further along the edge
        std::vector<Post> sc;
        constexpr int kPauseMs[] = {100, 300, 150, 250, 200, 120, 280, 180};
        QPointF p = *guide_handle;
        const double dx = 0.75 * guide_dx;   // 0.006 of the width: still a new point each move
        const auto add = [&](QEvent::Type type, int wait_ms) {
            sc.push_back({w.canvas(), mouse(w.canvas(), type, p), wait_ms});
            types.push_back(type);
        };
        for (int k = 0; k < 16; ++k) {
            p.setX(guide_handle->x() + 2 * dx * (k % 8));
            add(QEvent::MouseButtonPress, k == 0 ? 0 : kPauseMs[k % 8]);
            for (int i = 0; i < 8; ++i) {
                p.setX(p.x() + (i < 4 ? dx : -dx));
                add(QEvent::MouseMove, 8);
            }
            add(QEvent::MouseButtonRelease, 8);
        }
        return sc;
    };
    if (mask_rub_run) settle(3000);   // the post-Load warm-up render (about 1.5 s in debug) is over before the first press
    script = mask_rub_run ? rub_script()
             : guide_run ? guide_script()
             : !chips.empty() ? chip_script(chips, types)
             : curve         ? curve_script(curve, types)
             : wheel         ? wheel_script(wheel, types)
                             : slider_script(row, *c, types);
    constexpr size_t kDrags = 4;   // slider_script's presses
    const QEvent::Type counted_type = chips.empty() ? QEvent::MouseMove : QEvent::MouseButtonRelease;   // the event each frame answers

    // The slider's mouse input is the script's alone, in order; anything else is dropped and counted.
    arrivals.f = [&](QEvent* e) {
        const QEvent::Type type = e->type();
        if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove && type != QEvent::MouseButtonRelease &&
            type != QEvent::MouseButtonDblClick)
            return false;
        const size_t n = dispatched.size();
        if (!e->spontaneous() && n < script.size() && e == script[n].event) {
            dispatched.push_back(Clock::now());
            return false;
        }
        ++ignored;
        return true;
    };
    if (chips.empty()) target->installEventFilter(&arrivals);
    for (Chip* ch : chips) ch->installEventFilter(&arrivals);
    // --mid-switch: the output gamut changes once, in the middle of the drag (the first drag is ~1 s long)
    if (o.mid_switch) QTimer::singleShot(700, &w, [&] { w.set_gamut_option(OutputGamut::Cam16Classic); });
    const RenderThread::GpuStats planes0 = w.renderer()->gpu_stats();   // plan 29 task 5: the planes' dabs and rebakes of the drag
    const bool driven_ok = drive(script, deadline, &stamps);
    settle(400);
    const bool complete = dispatched.size() == script.size();
    // plan 20 task 5b: the render thread logs a frame after its present (on_frame) and the steps after it (the ends, the scopes, the
    // Navigator), so a final Release presented later than the settle above is waited for in the log too (lens drags: its full input is made
    // again, about 0.3 s)
    const auto final_logged = [&] {
        const std::vector<FrameTimes> l = w.renderer()->frames();
        return std::any_of(l.rbegin(), l.rend(), [&](const FrameTimes& f) {
            return f.generation == w.generation() && (f.kind == JobKind::Release || (view_drag && f.kind == JobKind::View)) &&
                   f.event >= dispatched.back();
        });
    };
    const bool settled = driven_ok && complete &&
                         pump_until([&] { return last_release && *last_release >= dispatched.back() && final_logged(); },
                                    std::min(deadline, Clock::now() + std::chrono::seconds(5)));

    std::vector<double> frame_ms, event_ms, after_release, scope_ms, to_job_ms, to_start_ms;
    std::vector<const FrameTimes*> drawn;   // Drag and Release frames presented during the run, in order
    const std::vector<FrameTimes> log = w.renderer()->frames();
    int releases = 0, preview_w = 0, preview_h = 0;
    size_t uncounted = 0;   // Drag frames shown without a scope count
    size_t reduced = 0;     // --at-100: Drag frames not of the full size
    size_t parts = 0;       // --at-100: Drag frames that made only what the canvas shows (FrameTimes::part)
    bool src_built = false;  // plan 21 task 4b: the first Drag frame built lens_src_ (FrameTimes::lens_src_built)
    for (const FrameTimes& f : log) {
        if (f.generation != w.generation() || f.presented == Clock::time_point{} || f.start < stamps.front()) continue;
        const bool counted_frame = f.kind == JobKind::Drag || (view_drag && f.kind == JobKind::View);   // --crop-mode: View frames are the drag's
        if (counted_frame) {
            if (frame_ms.empty()) src_built = f.lens_src_built;
            frame_ms.push_back(ms_of(f.presented - f.start));
            preview_w = f.width, preview_h = f.height;
            if (o.at_100 && QSize(f.width, f.height) != w.shown_size()) ++reduced;
            parts += f.part;
            if (f.scope == Clock::time_point{}) uncounted += !view_drag && !f.part;   // a View frame is no scope count, nor a part of the picture
            else scope_ms.push_back(ms_of(f.scope - f.presented));
        }
        if (f.kind == JobKind::Release) ++releases;
        if (counted_frame || f.kind == JobKind::Release) drawn.push_back(&f);
    }
    size_t events = 0, unanswered = 0;
    for (size_t n = 0; n < dispatched.size(); ++n) {
        if (types[n] != counted_type) continue;
        ++events;
        const auto it =
            std::find_if(drawn.begin(), drawn.end(), [&](const FrameTimes* f) { return f->event >= dispatched[n]; });
        if (it == drawn.end()) {
            ++unanswered;
            continue;
        }
        event_ms.push_back(ms_of((*it)->presented - stamps[n]));
        to_job_ms.push_back(ms_of((*it)->event - stamps[n]));   // plan 29 task 5: event_ms = to_job (the UI thread) + to_start (the render queue) + the frame
        to_start_ms.push_back(ms_of((*it)->start - (*it)->event));
        if (chips.empty() && n >= 2 && types[n - 1] == QEvent::MouseButtonPress) after_release.push_back(event_ms.back());
    }
    after_release.resize(3, -1);
    // mask_rub: each press -> the present of the first frame made after it (its first dab); each Release render's ms (start -> present) and the
    // presses that arrived while one ran (waited_ms: that press -> the Release's present)
    std::vector<double> press_ms, press_job_ms, release_ms, waited_ms, render_ms, show_ms;
    if (mask_rub_run) {
        for (size_t n = 0; n < dispatched.size(); ++n) {
            if (types[n] != QEvent::MouseButtonPress) continue;
            const auto it = std::find_if(drawn.begin(), drawn.end(), [&](const FrameTimes* f) { return f->event >= dispatched[n]; });
            if (it != drawn.end()) {
                press_ms.push_back(ms_of((*it)->presented - stamps[n]));
                press_job_ms.push_back(ms_of((*it)->event - stamps[n]));   // the UI thread's part
            }
            for (const FrameTimes* f : drawn)
                if (f->kind == JobKind::Release && f->start <= stamps[n] && stamps[n] < f->presented) waited_ms.push_back(ms_of(f->presented - stamps[n]));
        }
        for (const FrameTimes* f : drawn)
            if (f->kind == JobKind::Release) release_ms.push_back(ms_of(f->presented - f->start));
            else render_ms.push_back(ms_of(f->rendered - f->start)), show_ms.push_back(ms_of(f->presented - f->rendered));
    }
    size_t before_total = 0, drag_before = 0, load_before = 0;   // frames that rendered "before": all, and Drag frames among them
    for (const FrameTimes& f : log)
        if (f.generation == w.generation() && f.before_rendered) {
            ++before_total;
            drag_before += f.kind == JobKind::Drag;
            load_before += f.kind == JobKind::Load;   // never: the View after the Load renders it
        }
    // every Drag and Release frame of the run was drawn with the split (the "before" picture stays through the drag)
    // --mid-switch: a Drag frame in the new gamut cannot use the before picture (its key changed, and a Drag never renders
    // it): no split until the Release, which renders it again (2 renders in all)
    size_t switched_drags = 0;
    bool split_drawn = true, split_off_after = true;
    for (const FrameTimes* f : drawn) {
        const bool after = o.mid_switch && f->gamut == OutputGamut::Cam16Classic && f->kind == JobKind::Drag;
        switched_drags += after;
        if (after) split_off_after = split_off_after && !f->split;
        else split_drawn = split_drawn && f->split;
    }
    const size_t want_renders = o.mid_switch ? 2 : 1;
    const bool split_ok = !o.split || (before_ok && before_total == want_renders && drag_before == 0 && load_before == 0 && marks_no_step &&
                                       split_drawn && split_off_after && !drawn.empty() &&
                                       (!o.mid_switch || (switched_drags > 0 && drawn.back()->split)));
    const FrameTimes* last = drawn.empty() ? nullptr : drawn.back();
    const bool final_release = complete && last && (last->kind == JobKind::Release || (view_drag && last->kind == JobKind::View)) && last->event >= dispatched.back();
    const bool final_settings = final_release && last->settings == panel.settings();
    const bool last_full = final_release && final_settings;
    // plan 12 task 5 (P12-R7): the eyedropper's read of the picture on screen, after the final full render: a finite pixel
    // at the middle, nothing for another photo's generation (older or newer) or for a place outside the picture
    bool pick_ok = !settled || o.crop_mode;   // nothing to read without the final render (the run fails by `settled` already); crop mode has no Release to read
    if (settled) {
        const FrameTimes* last_shown = nullptr;
        for (const FrameTimes& f : log)
            if (f.generation == w.generation() && f.kind == JobKind::Release && f.presented != Clock::time_point{}) last_shown = &f;
        if (last_shown && last_shown->width > 0) {
            RenderThread& rt = *w.renderer();
            const int fw = last_shown->width, fh = last_shown->height;
            const auto mid = rt.pixel_at(w.generation(), fw, fh, fw / 2, fh / 2);
            pick_ok = mid && std::isfinite((*mid)[0]) && std::isfinite((*mid)[1]) && std::isfinite((*mid)[2]) &&
                      !rt.pixel_at(w.generation() + 1, fw, fh, 0, 0) && !rt.pixel_at(w.generation() - 1, fw, fh, 0, 0) &&
                      !rt.pixel_at(w.generation(), fw, fh, fw, 0) && !rt.pixel_at(w.generation(), fw, fh, 0, -1) &&
                      // the size the caller mapped against is not the render on screen (a Release swapped it): no value
                      !rt.pixel_at(w.generation(), fw + 1, fh, 0, 0) && !rt.pixel_at(w.generation(), fw, fh - 1, 0, 0) &&
                      !rt.pixel_at(w.generation(), fw / 2, fh / 2, 0, 0);
            // Task 5 review M1: the read is the same pixel as the full read-back of the render that was shown, bit for bit
            if (point_run) {
                pick_ok = pick_ok && full_px.size() == size_t(fw) * size_t(fh) * 3;
                for (const std::pair<int, int> at : {std::pair{0, 0}, {fw - 1, 0}, {0, fh - 1}, {fw - 1, fh - 1}, {fw / 2, fh / 2},
                                                     {fw / 3, fh / 5}, {fw * 4 / 5, fh * 2 / 3}}) {
                    const auto v = rt.pixel_at(w.generation(), fw, fh, at.first, at.second);
                    float got[3] = {0, 0, 0};
                    if (v) for (int c = 0; c < 3; ++c) got[c] = float((*v)[size_t(c)]);
                    const size_t i = (size_t(at.second) * size_t(fw) + size_t(at.first)) * 3;
                    pick_ok = pick_ok && v && i + 3 <= full_px.size() && std::memcmp(got, &full_px[i], sizeof got) == 0;
                }
            }
        }
    }
    // plan 12 task 9 (P12-R7): the eyedropper from the chip to the point: the chip starts the canvas's pick mode, Esc ends it with
    // no step, a click on a coloured place adds one point (one step "edit_point_add", the point holding the pixel read, selected),
    // a click on a grey one adds nothing and says so, the x removes it again (one step "edit_point_remove")
    bool point_ok = true;
    std::string point_note;
    if (point_run && settled && panel.point_color()) {
        PointColorPanel* pc = panel.point_color();
        CanvasWidget* cv = w.canvas();
        RenderThread& rt = *w.renderer();
        const History& hist = w.history();
        const size_t steps0 = hist.steps(), n0 = panel.settings().edit.points.size();
        const auto bad = [&](const char* what) {
            point_ok = false;
            point_note += std::string(" (") + what + ")";
        };
        pc->add_button()->click();
        if (!cv->picking() || !pc->picking() || cv->cursor_kind() != CanvasCursor::Cross || !pc->note_shown())
            bad("the chip did not start the pick");
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(cv, &esc);
        if (cv->picking() || pc->picking() || pc->note_shown() || hist.steps() != steps0) bad("Esc did not end the pick, or made a step");
        const FrameTimes* shown = nullptr;
        for (const FrameTimes& f : log)
            if (f.generation == w.generation() && f.kind == JobKind::Release && f.presented != Clock::time_point{}) shown = &f;
        const QSize s = cv->device_size();
        const int inset = int(std::lround(theme::kCanvasInset * cv->devicePixelRatioF()));
        std::optional<QPointF> colour, grey;   // canvas places (device px) that read a coloured and a grey pixel
        std::optional<Vec3> colour_rgb;
        for (int gy = 1; gy < 6 && shown; ++gy)
            for (int gx = 1; gx < 6; ++gx) {
                const QPointF at(std::floor(s.width() * gx / 6.0), std::floor(s.height() * gy / 6.0));   // a whole device pixel: the click's floor
                const auto px = pick_pixel(w.view(), at.x(), at.y(), shown->width, shown->height, s.width(), s.height(), inset,
                                           shown->width, shown->height);
                const auto rgb = px ? rt.pixel_at(w.generation(), shown->width, shown->height, px->x, px->y) : std::nullopt;
                if (!rgb) continue;
                Vec3 c = *rgb;
                for (double& v : c) v = std::clamp(v, 0.0, 1.0);
                if (is_pickable(c) && !colour) colour = at, colour_rgb = c;
                if (!is_pickable(c) && !grey) grey = at;
            }
        const auto click = [&](QWidget* to, QPointF logical) {
            std::unique_ptr<QMouseEvent> down(mouse(to, QEvent::MouseButtonPress, logical)), up(mouse(to, QEvent::MouseButtonRelease, logical));
            QCoreApplication::sendEvent(to, down.get());
            QCoreApplication::sendEvent(to, up.get());
        };
        const double dpr = cv->devicePixelRatioF();
        if (!colour) {
            bad("no coloured place on the picture to pick");
        } else {
            pc->add_button()->click();
            click(cv, (*colour + QPointF(0.5, 0.5)) / dpr);   // the middle of that device pixel: floor(x * dpr) is it
            const RenderSettings now = panel.settings();
            if (cv->picking() || pc->picking() || hist.steps() != steps0 + 1 || hist.step(steps0).control != "edit_point_add" ||
                now.edit.points.size() != n0 + 1 || !(now.edit.points.back().rgb == *colour_rgb) || pc->selected() != int(n0)) {
                bad(("a click on a coloured place did not add the picked point: picking=" + std::to_string(cv->picking() || pc->picking()) +
                     " steps=" + std::to_string(hist.steps() - steps0) + " control=" + (hist.steps() > steps0 ? hist.step(steps0).control : "-") +
                     " points=" + std::to_string(now.edit.points.size()) + "/" + std::to_string(n0 + 1) +
                     " rgb_same=" + std::to_string(!now.edit.points.empty() && now.edit.points.back().rgb == *colour_rgb) +
                     " selected=" + std::to_string(pc->selected()))
                        .c_str());
            } else {
                const QRectF x = pc->chips()->remove_rect(int(n0));   // the new point's x
                click(pc->chips(), x.center());
                if (hist.steps() != steps0 + 2 || hist.step(steps0 + 1).control != "edit_point_remove" ||
                    panel.settings().edit.points.size() != n0)
                    bad("the x did not remove the point in one step");
            }
        }
        if (grey) {
            const size_t steps1 = hist.steps();
            pc->add_button()->click();
            click(cv, (*grey + QPointF(0.5, 0.5)) / dpr);
            if (hist.steps() != steps1 || !pc->note_shown() || pc->note() != Str::PointNotColored) bad("a grey click did not only say so");
        }
    }
    if (wheel && w.history().steps() != grade_steps + kDrags) {   // each of the four drags is one History step
        grade_ok = false;
        grade_note += " (" + std::to_string(w.history().steps() - grade_steps) + " steps for 4 drags)";
    }
    const bool quiet = ignored <= kDrags;   // one script release per drag
    // P10-R18: every Drag and Release frame drawn in the run's output gamut (--output-gamut, else the default Oklch)
    const OutputGamut gamut = o.output_gamut.value_or(OutputGamut::Oklch);
    const auto in_run_gamut = [&](const FrameTimes* f) { return f->gamut == gamut; };
    const bool in_gamut = o.mid_switch ? w.output_gamut() == OutputGamut::Cam16Classic
                                       : w.output_gamut() == gamut && std::all_of(drawn.begin(), drawn.end(), in_run_gamut);

    const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
    const QSize canvas = w.canvas()->device_size();
    const double frame_median = median_of(frame_ms);
    const bool frames = !frame_ms.empty();   // --record-frames still needs Drag frames (Task 10 fix round 1, I1)
    const int mac_limit = qEnvironmentVariableIntValue("OTARU_FRAME_LIMIT");   // tests/CMakeLists.txt, on a Mac only
    const int frame_limit = mac_limit > 0 ? mac_limit : o.frame_limit;
    const bool fast = frame_median >= 0 && frame_median <= frame_limit;
    // P12-R12 (plan 12 task 10): the first Drag frame of a gated run is within the limit too: the preview was warmed after the Load
    // plan 21 task 4b: a first Drag frame that built lens_src_ (a photo's first transform Drag) is held to T4's 250 ms, the next one to 33 ms
    // plan 20b (P20b-R12, M2): the Manual rows' first frame on a photo with no profile is held to 200 ms
    const bool first_ok = !frames || o.record_frames || (view_drag && !o.crop_mode) ||   // crop_angle outside the mode: its first frame is the mode coming on (printed, final review F3)
                          (src_built ? frame_ms.front() <= (mac_limit > 0 ? 3 * mac_limit : manual_run ? 200 : 250) && (frame_ms.size() < 2 || frame_ms[1] <= frame_limit) : frame_ms.front() <= frame_limit);
    // P9-R19 (plan 9 task 10: two's GPU target); -1 is "not available", not a pass (fix round 1, M1)
    const bool gpu = !o.gates || (stats.budget_usage_mib >= 0 && stats.budget_usage_mib <= 6400);   // 6144 until 2026-12-29: a drag's mists are full size now (+150 to 200 MiB)
    const bool clean = !o.validate || stats.validation_errors == 0;
    const double scope_median = median_of(scope_ms);
    // 0.1.1: at 100 % a Drag makes only the part on screen: its canvas is the Release's, to the bit; a pan in the middle of a drag and a pixel read
    // outside the part see the whole render
    bool part_ok = true;
    std::string part_note;
    if (o.at_100 && settled) {
        RenderThread& rt = *w.renderer();
        std::mutex mu;
        std::optional<std::pair<FrameTimes, NavImage>> got;
        rt.on_canvas = [&](const FrameTimes& f, const NavImage& n) {
            const std::lock_guard lock(mu);
            got = std::pair{f, n};
        };
        const auto run = [&](JobKind kind, const RenderSettings& s, double centre) {
            Job j;
            j.kind = kind;
            j.generation = w.generation();
            j.settings = s;
            j.event = Clock::now();
            const auto posted = j.event;
            j.view.one_to_one = true;
            j.view.centre_x = centre * w.shown_size().width(), j.view.centre_y = centre * w.shown_size().height();
            rt.post(std::move(j));
            std::optional<std::pair<FrameTimes, NavImage>> out;
            pump_until([&] {
                const std::lock_guard lock(mu);
                if (got && got->first.kind == kind && got->first.event >= posted) out = std::move(got), got.reset();
                return out.has_value();
            }, Clock::now() + std::chrono::seconds(10));
            return out;
        };
        const auto stepped = [&](double k) {
            RenderSettings s = panel.settings();
            s.exposure_ev += 0.1 * k, s.print_exposure *= 1 + 0.05 * k;
            return s;
        };
        const auto same = [](const auto& a, const auto& b) { return a && b && !a->second.bgra.empty() && a->second.bgra == b->second.bgra; };
        const int fw = w.shown_size().width(), fh = w.shown_size().height();
        run(JobKind::View, panel.settings(), 0.5);
        const auto drag = run(JobKind::Drag, stepped(1), 0.5), let_go = run(JobKind::Release, stepped(1), 0.5);
        const bool part = drag && drag->first.part;
        const bool exact = same(drag, let_go) && !let_go->first.part;
        run(JobKind::Drag, stepped(2), 0.5);
        const auto pan = run(JobKind::View, stepped(2), 0.2), pan_after = run(JobKind::Release, stepped(2), 0.2);
        const bool panned = same(pan, pan_after) && !same(pan, let_go);
        run(JobKind::Drag, stepped(3), 0.2);
        const auto far_drag = rt.pixel_at(w.generation(), fw, fh, fw - 1, fh - 1);
        run(JobKind::Release, stepped(3), 0.2);
        const auto far_after = rt.pixel_at(w.generation(), fw, fh, fw - 1, fh - 1);
        const bool pixel = far_drag && far_after && *far_drag == *far_after;
        rt.on_canvas = {};
        const bool want_part = o.settings.empty();   // a settings file may hold what is always made whole (the enlarger mist)
        part_ok = exact && panned && pixel && (!want_part || (part && parts > 0));
        part_note = " part_frames=" + std::to_string(parts) + "/" + std::to_string(frame_ms.size()) + " part=" + (part ? "1" : "0") + " canvas=" + (exact ? "same" : "WRONG") +
                    " pan=" + (panned ? "same" : "WRONG") + " pixel=" + (pixel ? "same" : "WRONG") + (part_ok ? "" : " WRONG (the part on screen)");
    }
    const bool counted = uncounted == 0 && scope_median <= 1.0;
    std::string fail;
    if (mask_brush_run) {   // plan 29 task 5: what the brush planes stamped over the drag (the Release's render included)
        char pl[256];
        std::snprintf(pl, sizeof pl, " plane_dabs=%llu (%.2f a drag frame) plane_rebakes=%llu to_job_ms=%.2f (p90 %.2f) to_start_ms=%.2f (p90 %.2f)",
                      (unsigned long long)(stats.plane_dabs - planes0.plane_dabs),
                      frame_ms.empty() ? -1.0 : double(stats.plane_dabs - planes0.plane_dabs) / double(frame_ms.size()),
                      (unsigned long long)(stats.plane_rebakes - planes0.plane_rebakes), median_of(to_job_ms), percentile(to_job_ms, 0.9),
                      median_of(to_start_ms), percentile(to_start_ms, 0.9));
        fail += pl;
    }
    if (mask_rub_run) {
        char rb[400];
        std::snprintf(rb, sizeof rb, " press_ms=%.2f (p90 %.2f, max %.2f) press_job_ms=%.2f (max %.2f) release_ms=%.2f (p90 %.2f, n %zu) presses_waited=%zu (%.2f ms max)"
                      " drag_render_ms=%.2f drag_show_ms=%.2f",
                      median_of(press_ms), percentile(press_ms, 0.9), percentile(press_ms, 1.0), median_of(press_job_ms),
                      percentile(press_job_ms, 1.0), median_of(release_ms),
                      percentile(release_ms, 0.9), release_ms.size(), waited_ms.size(), percentile(waited_ms, 1.0), median_of(render_ms),
                      median_of(show_ms));
        fail += rb;
        fail += " presses";   // each press's ms in order, then each Release's
        for (const double v : press_ms) fail += " " + std::to_string(int(std::lround(v)));
        fail += " releases";
        for (const double v : release_ms) fail += " " + std::to_string(int(std::lround(v)));
    }
    if (uncounted) fail += " WRONG (scope missing)";
    if (scope_median > 1.0) fail += " WRONG (scope over 1.0 ms)";
    if (!complete)
        fail += " WRONG (input: " + std::to_string(dispatched.size()) + " of " + std::to_string(script.size()) +
                " events reached the slider in order)";
    if (complete && !settled) fail += " WRONG (timeout: no final full render)";
    fail += part_note;
    if (reduced) fail += " WRONG (" + std::to_string(reduced) + " drag frames not of the full size)";
    if (!frames) fail += " WRONG (no drag frames)";
    else if (!fast)
        fail += " (frame median over " + std::to_string(frame_limit) + " ms" + (o.record_frames ? ": recorded only)" : ") WRONG");
    if (src_built) {
        char built[64];
        std::snprintf(built, sizeof built, " lens_src_built second_frame_ms=%.2f", frame_ms.size() > 1 ? frame_ms[1] : -1.0);
        fail += built;
    }
    if (!first_ok)
        fail += src_built ? " WRONG (the lens_src_ frame is over 250 ms (a Manual row: 200 ms) or the next Drag frame over 33 ms, T4)"
                          : " WRONG (the first Drag frame is over 33 ms: the preview was not warm, P12-R12)";
    if (!gpu) fail += " WRONG (budget_usage_mib over 6,400 or not available)";
    if (!final_release) fail += " WRONG (the last frame is not the final full render)";
    else if (!final_settings) fail += " WRONG (the last full render's settings are not the panel's)";
    if (!pick_ok) fail += " WRONG (pixel_at: no pixel of the picture on screen, or one for a wrong generation, size or place, or not the render's own pixel)";
    if (point_run) fail += std::string(point_ok ? " point=ok" : " point=WRONG") + point_note;
    if (!quiet) fail += " WRONG (more other mouse events on the slider than releases)";
    if (!clean) fail += " WRONG (validation errors)";
    if (!in_gamut) fail += " WRONG (a frame not in the run's output gamut)";
    if (o.card) fail += card ? " card=ok" : " card=WRONG";
    if (wheel) fail += std::string(grade_ok ? " grade=ok" : " grade=WRONG") + grade_note;
    if (o.split)
        fail += std::string(split_ok ? " split=ok" : " split=WRONG") + " before_renders=" + std::to_string(before_total) +
                " drag_before=" + std::to_string(drag_before) + (marks_no_step ? "" : " (the marks made a History step)") +
                (split_drawn ? "" : " (a frame without the split)");
    if (o.crop_mode) {   // plan 15c task 6: leaving crop mode (R) -> the real-geometry full render presented
        const Clock::time_point t0 = Clock::now();
        w.set_crop_mode(false);
        const auto leave = [&]() -> const FrameTimes* {
            static std::vector<FrameTimes> seen;
            seen = w.renderer()->frames();
            for (const FrameTimes& f : seen)
                if (f.generation == w.generation() && f.kind == JobKind::Release && f.start >= t0 && f.presented != Clock::time_point{}) return &f;
            return nullptr;
        };
        pump_until([&] { return leave() != nullptr; }, std::min(deadline, Clock::now() + std::chrono::seconds(20)));
        const FrameTimes* shown_leave = leave();
        char tail[64];
        std::snprintf(tail, sizeof tail, " leave_crop_ms=%.2f", shown_leave ? ms_of(shown_leave->presented - t0) : -1.0);
        fail += tail;
    }
    char line[2048];
    std::snprintf(line, sizeof line,
                  "selftest-drag: field=%s photo=%s settings=%s gamut=%s canvas=%dx%d preview=%dx%d events=%zu "
                  "drag_frames=%zu releases=%d frame_ms=%.2f (p90 %.2f) first_frame_ms=%.2f scope=%s scope_ms=%.2f (p90 %.2f) "
                  "event_ms=%.2f (p90 %.2f, p99 %.2f, max %.2f) "
                  "after_release_ms=%.2f/%.2f/%.2f unanswered=%zu ignored=%zu last=%s budget_usage_mib=%.1f "
                  "peak_working_set_mib=%.1f validation_errors=%u%s",
                  o.field.c_str(), u8(o.photo.filename()).c_str(),
                  o.settings.empty() ? "default" : u8(o.settings.filename()).c_str(),
                  std::string(output_gamut_name(gamut)).c_str(), canvas.width(), canvas.height(),
                  preview_w, preview_h, events, frame_ms.size(), releases, frame_median, percentile(frame_ms, 0.9),
                  frame_ms.empty() ? -1.0 : frame_ms.front(),
                  o.scope == "waveform"       ? "waveform-rgb"
                  : o.scope == "vectorscope" ? "vectorscope"
                                             : "histogram",
                  scope_median, percentile(scope_ms, 0.9),
                  median_of(event_ms), percentile(event_ms, 0.9), percentile(event_ms, 0.99), percentile(event_ms, 1.0),
                  after_release[0], after_release[1], after_release[2], unanswered, ignored,
                  last_full ? "full" : "WRONG", stats.budget_usage_mib, peak_working_set_mib(), stats.validation_errors,
                  fail.c_str());
    print_line(line, o.report);
    w.close();
    return (fast || (o.record_frames && frames)) && first_ok && !reduced && part_ok && gpu && last_full && settled && clean && quiet && counted &&
                   in_gamut && pick_ok && card && split_ok && grade_ok && point_ok
               ? 0
               : 1;
}

}  // namespace otaru::app
