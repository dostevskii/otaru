#pragma once
// What the GPU thread draws from ViewMarks (plan 11 task 9, P11-R13, P11-R14), pure so that it is tested without a window.
#include <cstdint>

#include "app/schedule.hpp"
#include "display/canvas.hpp"

namespace otaru::app {

// Packed B8G8R8A8, premultiplied: rgb 0xRRGGBB at `alpha`.
uint32_t premultiplied(uint32_t rgb, double alpha);

// The guide lines and the aspect mask of m for a displayed image of img_w x img_h (the clipping cover and the split are the
// draw's); the lines go inside the aspect frame when there is one. Nothing: CanvasMarks{}.
// Crop mode (m.crop, plan 15c task 4): instead the crop box's lines (crop_segments, `unit` frame px per device px, the guide's colour
// opaque), outside the box darkened (black at 0.6) and the picture turned (m.crop->turn); no aspect frame.
// The Guided tool (m.guides, plan 21 task 5): the guides' lines and handles (guide_segments) and the guide being drawn, opaque; no mask, no turn.
display::CanvasMarks guide_marks(const ViewMarks& m, int img_w, int img_h, double unit = 1);

// What the render thread's draw() takes from ViewMarks (plan 24 task 7 F1): guide_marks, and while m.mask_marks is set no composition
// guide lines, its segments (handles, cursor) after the others in the guide's colour at full opacity (more than kMaxSegments in all:
// the extra mask segments are dropped, the draw never throws), and its overlay fields when mask_marks->overlay and mask_view (the
// shown pipeline's m buffer, view_w x view_h floats) is not null. handles false (the embedded JPEG: no handles are drawn on it): no
// segments. mask_view's pointer is only stored in the result.
display::CanvasMarks view_marks(const ViewMarks& m, int img_w, int img_h, double unit, const gpu::Buffer* mask_view = nullptr,
                                int view_w = 0, int view_h = 0, bool handles = true);

// P11-R16: how the before / after split is drawn on a canvas of cw device columns whose view is {scale, ox}: the split is
// the photo's middle column, sx = floor((img_w / 2 - ox) / scale). sx <= 0: the whole canvas is the shown picture, no line.
// sx >= cw: the whole canvas is the before picture, no line, no clipping cover. Else the before picture over [0, sx), the
// shown one over [sx, cw), the white line at sx.
struct SplitPlan {
    int split_x = -1;      // the white line's column; -1: none
    int left_end = 0;      // the before picture over [0, left_end); 0: not drawn
    int right_start = 0;   // the shown picture over [right_start, cw); cw: not drawn
    bool cover = true;     // the clipping cover is drawn
};
SplitPlan split_plan(double img_w, double scale, double ox, int cw);

// Where a view draws a picture of img_w x img_h: fitted (the inset free) or zoomed
display::CanvasView view_of(const ViewState& v, int img_w, int img_h, int canvas_w, int canvas_h, display::FitInset inset);
// Image Wipe: the view of B (bw x bh) beside v's A (aw x ah): fitted for itself, or at the same zoom with the same share of it in the middle
ViewState wipe_view(ViewState v, int aw, int ah, int bw, int bh);
// The canvas pixels the line goes over: the box round both pictures
display::CanvasRect wipe_area(const ViewState& v, int aw, int ah, int bw, int bh, int canvas_w, int canvas_h, display::FitInset inset);
// pos after a drag of (dx, dy) device px: the line goes with the hand, round and round (0..2)
double wipe_drag(const Wipe& w, double dx, double dy, const display::CanvasRect& area);
// CanvasMarks::wipe of B's draw over A's
std::array<float, 3> wipe_share(const Wipe& w, const display::CanvasRect& area);

}  // namespace otaru::app
