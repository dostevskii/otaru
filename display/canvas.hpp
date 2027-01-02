#pragma once
// The canvas pass (P6-R7): resamples an image buffer into the packed pixels of the window's swapchain image, in linear
// light, through the monitor LUT. Headless: it only needs a gpu::Context.
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "display/display_color.hpp"
#include "engine/colormath.hpp"
#include "engine/gpu/vk.hpp"

namespace otaru::display {

enum class CanvasSource {
    Encoded,     // float H*W*3, sRGB-encoded (engine output())
    LinearAces,  // float H*W*3, ACES2065-1 linear; `m` maps it to linear sRGB (P6-R12)
    Bgra8        // uint32 per pixel B,G,R,A (raw::Preview), sRGB-encoded, stored unrotated; `flip` applies
};

// A view in the displayed (oriented, full-resolution) image's coordinates: canvas pixel (x, y) covers image
// [ox + x*scale, ox + (x+1)*scale) x [oy + y*scale, oy + (y+1)*scale).
struct CanvasView {
    double scale = 1, ox = 0, oy = 0;
};
// What a fitted picture keeps free: px device px on every side (P8-R4 fit inset) and, plan 35, a film border's margins around
// the image as shares of its width and height (on every side).
struct FitInset {
    int px = 0;
    double mx = 0, my = 0;
    FitInset(int px_ = 0, double mx_ = 0, double my_ = 0) : px(px_), mx(mx_), my(my_) {}
};
// The whole image (with its margins), centred and letterboxed in the canvas less inset.px on every side; the inset
// shrinks so that at least kCanvasMinSide stays inside (else one pixel could cover the whole photo).
CanvasView fit_view(int img_w, int img_h, int canvas_w, int canvas_h, FitInset inset = {});
// scale 1/zoom (zoom > 0; under 1 the image is made smaller) around (centre_x, centre_y) in image pixels, clamped so the canvas (canvas / zoom image
// px) stays inside the image (centred on an axis the image does not fill).
CanvasView one_to_one_view(int img_w, int img_h, int canvas_w, int canvas_h, double centre_x, double centre_y,
                           double zoom = 1);
// Plan 22 (R95-1): the canvas pixels a view draws from the image, those whose centre lies in [0, img_w) x [0, img_h) (canvas.comp's
// test; the rest is background): columns [x, x + w), rows [y, y + h), clamped to the canvas (w or h 0: none).
struct CanvasRect {
    int x = 0, y = 0, w = 0, h = 0;
};
CanvasRect image_rect(const CanvasView& view, int img_w, int img_h, int canvas_w, int canvas_h);
// The view of an r.w x r.h canvas that holds exactly rect r of a canvas drawn with v: its pixel (i, j) has the footprint of v's
// (r.x + i, r.y + j), so it samples the same image positions (the sub-pixel part of v's offset kept).
inline CanvasView sub_view(const CanvasView& v, const CanvasRect& r) { return {v.scale, v.ox + r.x * v.scale, v.oy + r.y * v.scale}; }

inline constexpr uint32_t kCanvasBackground = 0xFF1E1E1E;   // outside the image
// A canvas narrower or lower than this draws the background only (Canvas::draw): fitted, one pixel of it can cover up to
// the whole photo, which one shader invocation would sum (a GPU timeout).
inline constexpr int kCanvasMinSide = 16;

// The canvas's place in its card (spec 7 "영역 카드", P8-R4); colours packed B8G8R8A8 as kCanvasBackground. The card's
// top corners are rounded with radius corner_px; their arcs and the top, left and right edges are `edge`, one device
// px wide, blended over one device px. The bottom edge is not drawn (the card goes on below the canvas).
struct CanvasCard {
    uint32_t background = kCanvasBackground;   // outside the image (letterbox)
    uint32_t outside = kCanvasBackground;      // beyond the top corners' arcs
    uint32_t edge = kCanvasBackground;         // 1 device px along the top, left and right edges and both arcs
    float corner_px = 0;                       // the top corners' radius in device px; 0: square, no edge drawn
};

// What the canvas pass draws over the photo, in the displayed image's pixels (P11-R13); CanvasMarks{} draws nothing: the
// pixels are then exactly what the pass drew before marks existed. Order: the clipping cover (the right of the split
// only), the aspect mask, the guide lines, the split line, then the overlay pictures. Marks cover the photo, not the
// letterbox, and the clipping cover only an Encoded source.
inline constexpr size_t kMaxSegments = 256;
// P15c-R5 (crop mode): the picture turned under upright marks. Image point = (cx, cy) + R * (f - (ax, ay)) for frame point f,
// R = [[cos, sin], [-sin, cos]] (y down, + turns the picture clockwise; engine source_point's); marks stay in frame coordinates,
// a frame point whose image point lies outside the image is the background.
struct CanvasTurn {
    double cos = 1, sin = 0, ax = 0, ay = 0, cx = 0, cy = 0;
    friend bool operator==(const CanvasTurn&, const CanvasTurn&) = default;
};
struct CanvasMarks {
    std::optional<std::array<double, 4>> mask;   // x0, y0, x1, y1 in image px; outside darkened with mask_colour (premultiplied)
    uint32_t mask_colour = 0;
    std::vector<std::array<float, 4>> segments;  // x0, y0, x1, y1 in image px, at most kMaxSegments; a pixel is covered by
                                                 // 1 - its distance to a segment in device px (at most 1), blended
    uint32_t guide_colour = 0;                   // premultiplied B8G8R8A8
    std::optional<std::array<float, 6>> clip;    // black R, G, B, white R, G, B (encoded 0..1); Encoded sources only: a
                                                 // pixel with a channel (rounded to 0..255) >= 255 * white - 0.5 is clip_high,
                                                 // else one <= 255 * black + 0.5 is clip_low
    uint32_t clip_low = 0, clip_high = 0;        // opaque
    int x0 = 0, x1 = std::numeric_limits<int>::max();   // the device columns this draw writes, [x0, x1)
    int split_x = -1;                            // a 1-device-px white line at this column, the clip only from it on; -1: none
    std::optional<CanvasTurn> turn;              // P15c-R5: the picture turned under the marks; none: drawn as before
    // Plan 24 (P24-R13): a mask's m, overlay_w x overlay_h float32 row-major (the buffer may be larger), stretched onto the image as the
    // source is and read bilinearly at the picture's own sample point; the print colour (sRGB-encoded) goes to
    // mix(colour, overlay_rgb, overlay_opacity * m) before the monitor LUT (the other marks stay after it). nullptr: none, the
    // pixels are the pass's without it.
    const gpu::Buffer* overlay_m = nullptr;
    int overlay_w = 0, overlay_h = 0;
    std::array<float, 3> overlay_rgb{};          // sRGB-encoded 0..1
    float overlay_opacity = 0;
    // Image Wipe (owner 2027-01-01): this draw's share of the canvas pixel whose centre is (x, y) is a * x + b * y + c, held to 0..1; the rest is
    // what pixels() holds (the picture drawn just before, on a canvas of the same size). none: the whole pixel
    std::optional<std::array<float, 3>> wipe;
};

// One overlay picture: device px at (x, y) in the canvas, premultiplied B,G,R,A (w * h words); w or h 0: none.
struct OverlayPicture {
    int x = 0, y = 0, w = 0, h = 0;
    std::span<const uint32_t> bgra;
    bool lut = false;   // plan 35: sRGB colours that go through the monitor LUT as the picture's do (the film border)
};
inline constexpr size_t kMaxOverlays = 6;   // the film border's four pieces, the I info overlay and the zoom percent
// Canvas::draw's overlay buffer (binding 4) as words: the count n of the pictures with pixels (the first kMaxOverlays),
// then per picture x, y, w, h and twice the word its pixels start at (+ 1: lut), then the pictures' pixels in order. No picture: {0}.
std::vector<uint32_t> pack_overlays(std::span<const OverlayPicture> pictures);

class Canvas {
public:
    explicit Canvas(gpu::Context& ctx);
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    void set_lut(const DisplayLut& lut);   // identity_lut(2) until called; flushes the context
    // Records the pass into pixels() (canvas_w*canvas_h uint32, B8G8R8A8_UNORM byte order); not flushed.
    // src_w/src_h: the source buffer's stored size; img_w/img_h: the oriented full image the view refers to
    // (the source is stretched onto it: preview 3069x2054 or JPEG 4240x2832 onto 4256x2848). A canvas side under
    // kCanvasMinSide draws the background alone (the source is not read). card: the background and the card's top
    // corners and edges; CanvasCard{} draws exactly what the pass drew before cards existed.
    // P8-R29: `overlay` (binding 4): uint32 x, y, w, h (device px in the canvas), then w*h premultiplied B,G,R,A;
    // nullptr or w == 0: none (the pixels are draw()'s without it). Over every covered pixel after the LUT and the
    // card: out = overlay + (1 - a) * out per channel, rounded. The canvas keeps a 16-byte zero header for nullptr.
    // P11-R13: `overlay` is pack_overlays' words (up to two pictures: the I info overlay and the zoom percent), over the
    // marks. marks: see CanvasMarks; the canvas writes them to one small buffer only when they differ from the last
    // draw's (after flushing the context), so the two halves of a split share it; a draw writes only the columns
    // marks.x0 .. x1.
    // Throws std::invalid_argument for non-positive sizes, a flip other than 0/3/5/6, a source smaller than its size, or
    // more than kMaxSegments segments, or an overlay_m smaller than overlay_w x overlay_h floats (or either size non-positive).
    void draw(const gpu::Buffer& src, CanvasSource kind, int src_w, int src_h, int flip, const Mat3& m,
              const CanvasView& view, int img_w, int img_h, int canvas_w, int canvas_h, const CanvasCard& card = {},
              const gpu::Buffer* overlay = nullptr, const CanvasMarks& marks = {});
    const gpu::Buffer& pixels() const { return *pixels_; }
    gpu::Buffer& pixels() { return *pixels_; }   // a copy source (gpu::copy_buffer takes a non-const one)

private:
    gpu::Context& ctx_;
    gpu::Kernel kernel_;
    std::unique_ptr<gpu::Buffer> lut_, pixels_, no_overlay_, marks_, no_marks_;   // no_*: zero headers (marks_: the last non-empty marks)
    std::vector<uint32_t> marks_words_;                                // what marks_ holds (its used words)
    uint32_t lut_n_ = 0;
};

}  // namespace otaru::display
