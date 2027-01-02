#include "display/canvas.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>

namespace otaru::display {

namespace {

// canvas.comp push constants (std430): outside and edge after the matrix rows (offsets 112, 116).
struct CanvasPush {
    uint32_t src_w, src_h, canvas_w, canvas_h;
    float sx, sy, scale, ox;
    float oy;
    uint32_t kind, flip, lut_n, bg;
    float img_w, img_h, corner_px;
    float m[3][4];
    uint32_t outside, edge;
    uint32_t x0, x1;
};
static_assert(sizeof(CanvasPush) == 128 && offsetof(CanvasPush, m) == 64 && offsetof(CanvasPush, outside) == 112);

// canvas.comp's marks buffer: kMarkHead words (18..23: the turn, P15c-R5; 24..29: the mask overlay, plan 24), then 4 floats a segment
// (see the shader's binding 5).
constexpr size_t kMarkHead = 32;
uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }

std::vector<uint32_t> mark_words(const CanvasMarks& m) {
    if (m.segments.size() > kMaxSegments) throw std::invalid_argument("Canvas::draw: more than kMaxSegments segments");
    std::vector<uint32_t> w(kMarkHead + 4 * m.segments.size(), 0);
    w[0] = uint32_t(m.segments.size());
    w[1] = (m.mask ? 1u : 0u) | (m.clip ? 2u : 0u) | (m.split_x >= 0 ? 4u : 0u) | (m.turn ? 8u : 0u) | (m.overlay_m ? 16u : 0u) | (m.wipe ? 32u : 0u);
    w[2] = m.mask_colour, w[3] = m.guide_colour, w[4] = m.clip_low, w[5] = m.clip_high;
    w[6] = m.split_x >= 0 ? uint32_t(m.split_x) : 0u;
    if (m.mask)
        for (size_t i = 0; i < 4; ++i) w[8 + i] = bits(float((*m.mask)[i]));
    if (m.clip)
        for (size_t i = 0; i < 6; ++i) w[12 + i] = bits((*m.clip)[i]);
    if (m.turn) {
        const CanvasTurn& t = *m.turn;
        const double v[6] = {t.cos, t.sin, t.ax, t.ay, t.cx, t.cy};
        for (size_t i = 0; i < 6; ++i) w[18 + i] = bits(float(v[i]));
    }
    if (m.overlay_m) {
        w[24] = uint32_t(m.overlay_w), w[25] = uint32_t(m.overlay_h);
        for (size_t i = 0; i < 3; ++i) w[26 + i] = bits(m.overlay_rgb[i]);
        w[29] = bits(m.overlay_opacity);
    }
    if (m.wipe) w[7] = bits((*m.wipe)[0]), w[30] = bits((*m.wipe)[1]), w[31] = bits((*m.wipe)[2]);
    for (size_t i = 0; i < m.segments.size(); ++i)
        for (size_t k = 0; k < 4; ++k) w[kMarkHead + 4 * i + k] = bits(m.segments[i][k]);
    return w;
}

uint32_t groups(int n) { return uint32_t((n + 15) / 16); }   // 16x16 workgroups

}  // namespace

CanvasView fit_view(int img_w, int img_h, int canvas_w, int canvas_h, FitInset in) {
    const int inset = std::clamp(in.px, 0, std::max(0, (std::min(canvas_w, canvas_h) - kCanvasMinSide) / 2));
    CanvasView v;
    v.scale = std::max(img_w * (1 + 2 * in.mx) / (canvas_w - 2 * inset), img_h * (1 + 2 * in.my) / (canvas_h - 2 * inset));
    v.ox = (img_w - canvas_w * v.scale) / 2;
    v.oy = (img_h - canvas_h * v.scale) / 2;
    return v;
}

CanvasView one_to_one_view(int img_w, int img_h, int canvas_w, int canvas_h, double centre_x, double centre_y,
                           double zoom) {
    const auto origin = [zoom](int img, int canvas, double centre) {
        const double span = canvas / zoom;   // image px across the canvas
        return img <= span ? (img - span) / 2 : std::clamp(centre - span / 2, 0.0, img - span);
    };
    return {1.0 / zoom, origin(img_w, canvas_w, centre_x), origin(img_h, canvas_h, centre_y)};
}

CanvasRect image_rect(const CanvasView& v, int img_w, int img_h, int canvas_w, int canvas_h) {
    if (canvas_w <= 0 || canvas_h <= 0 || !std::isfinite(v.scale) || !(v.scale > 0)) return {};   // a 0x0 canvas's fit_view: no pixels
    // the first pixel whose centre o + (i + 0.5) * scale is >= 0, and the first whose centre is >= the image's end
    const auto first = [&](double o, double at, int n) { return std::clamp(int(std::ceil((at - o) / v.scale - 0.5)), 0, std::max(0, n)); };
    const int x0 = first(v.ox, 0, canvas_w), x1 = first(v.ox, img_w, canvas_w);
    const int y0 = first(v.oy, 0, canvas_h), y1 = first(v.oy, img_h, canvas_h);
    return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

Canvas::Canvas(gpu::Context& ctx)
    : ctx_(ctx), kernel_(ctx, gpu::shader_path("canvas"), 7, sizeof(CanvasPush)),
      pixels_(std::make_unique<gpu::Buffer>(ctx, 4, gpu::Memory::Device)),
      no_overlay_(std::make_unique<gpu::Buffer>(ctx, 16, gpu::Memory::Host)),
      marks_(std::make_unique<gpu::Buffer>(ctx, (kMarkHead + 4 * kMaxSegments) * sizeof(uint32_t), gpu::Memory::Host)),
      no_marks_(std::make_unique<gpu::Buffer>(ctx, kMarkHead * sizeof(uint32_t), gpu::Memory::Host)),
      marks_words_(kMarkHead, 0) {
    std::memset(no_overlay_->data(), 0, 16);
    std::memset(marks_->data(), 0, marks_->size());
    std::memset(no_marks_->data(), 0, no_marks_->size());
    set_lut(identity_lut(2));
}

Canvas::~Canvas() = default;

std::vector<uint32_t> pack_overlays(std::span<const OverlayPicture> pictures) {
    std::vector<const OverlayPicture*> used;
    for (const OverlayPicture& p : pictures)
        if (p.w > 0 && p.h > 0 && used.size() < kMaxOverlays) used.push_back(&p);
    std::vector<uint32_t> out(1 + 5 * used.size(), 0);
    out[0] = uint32_t(used.size());
    for (size_t i = 0; i < used.size(); ++i) {
        const OverlayPicture& p = *used[i];
        const size_t n = size_t(p.w) * size_t(p.h);
        if (p.bgra.size() < n) throw std::invalid_argument("pack_overlays: a picture has fewer pixels than w * h");
        const uint32_t head[5] = {uint32_t(p.x), uint32_t(p.y), uint32_t(p.w), uint32_t(p.h), uint32_t(out.size()) * 2 + (p.lut ? 1 : 0)};
        std::copy(head, head + 5, out.begin() + ptrdiff_t(1 + 5 * i));
        out.insert(out.end(), p.bgra.begin(), p.bgra.begin() + ptrdiff_t(n));
    }
    return out;
}

void Canvas::set_lut(const DisplayLut& lut) {
    if (lut.n < 2 || lut.rgba.size() != size_t(lut.n) * lut.n * lut.n * 4)
        throw std::invalid_argument("Canvas::set_lut: need n >= 2 and n^3 RGBA nodes");
    ctx_.flush();   // a pass recorded earlier may still read the old LUT
    const VkDeviceSize bytes = lut.rgba.size() * sizeof(float);
    gpu::Buffer staging(ctx_, bytes, gpu::Memory::Host);
    std::memcpy(staging.data(), lut.rgba.data(), bytes);
    lut_ = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    gpu::copy_buffer(ctx_, staging, *lut_, bytes);
    ctx_.flush();   // the staging buffer goes out of scope
    lut_n_ = uint32_t(lut.n);
}

void Canvas::draw(const gpu::Buffer& src, CanvasSource kind, int src_w, int src_h, int flip, const Mat3& m,
                  const CanvasView& view, int img_w, int img_h, int canvas_w, int canvas_h, const CanvasCard& card,
                  const gpu::Buffer* overlay, const CanvasMarks& marks) {
    if (src_w <= 0 || src_h <= 0 || img_w <= 0 || img_h <= 0 || canvas_w <= 0 || canvas_h <= 0)
        throw std::invalid_argument("Canvas::draw: sizes must be positive");
    if (!(view.scale > 0)) throw std::invalid_argument("Canvas::draw: view.scale must be positive");
    if (flip != 0 && flip != 3 && flip != 5 && flip != 6) throw std::invalid_argument("Canvas::draw: flip must be 0, 3, 5 or 6");
    const VkDeviceSize px = kind == CanvasSource::Bgra8 ? 4 : 12;
    if (src.size() < VkDeviceSize(src_w) * VkDeviceSize(src_h) * px)
        throw std::invalid_argument("Canvas::draw: source buffer smaller than its size");
    if (marks.overlay_m && (marks.overlay_w <= 0 || marks.overlay_h <= 0 ||
                            marks.overlay_m->size() < VkDeviceSize(marks.overlay_w) * VkDeviceSize(marks.overlay_h) * 4))
        throw std::invalid_argument("Canvas::draw: overlay_m smaller than overlay_w x overlay_h floats");

    const VkDeviceSize need = VkDeviceSize(canvas_w) * VkDeviceSize(canvas_h) * 4;
    if (pixels_->size() < need) {
        pixels_.reset();   // free the smaller one before allocating
        pixels_ = std::make_unique<gpu::Buffer>(ctx_, need, gpu::Memory::Device);
    }

    const bool turned = flip == 5 || flip == 6;
    CanvasPush push{};
    push.src_w = uint32_t(src_w), push.src_h = uint32_t(src_h), push.canvas_w = uint32_t(canvas_w), push.canvas_h = uint32_t(canvas_h);
    push.sx = float((turned ? src_h : src_w) / double(img_w));
    push.sy = float((turned ? src_w : src_h) / double(img_h));
    push.scale = float(view.scale), push.ox = float(view.ox), push.oy = float(view.oy);
    push.kind = uint32_t(kind), push.flip = uint32_t(flip), push.lut_n = lut_n_, push.bg = card.background;
    push.corner_px = card.corner_px, push.outside = card.outside, push.edge = card.edge;
    // kCanvasMinSide: every footprint centre then lies outside a 0x0 image, so the shader writes the background alone.
    const bool tiny = canvas_w < kCanvasMinSide || canvas_h < kCanvasMinSide;
    push.img_w = tiny ? 0.f : float(img_w), push.img_h = tiny ? 0.f : float(img_h);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) push.m[r][c] = float(m.m[r][c]);
    push.x0 = uint32_t(std::clamp(marks.x0, 0, canvas_w)), push.x1 = uint32_t(std::clamp(marks.x1, 0, canvas_w));
    std::vector<uint32_t> words = mark_words(marks);   // throws before anything is recorded
    // CanvasMarks{} (the Navigator's and the cards' draws) binds a zero buffer: the screen's marks are not rewritten after them
    const bool none = std::all_of(words.begin(), words.end(), [](uint32_t v) { return v == 0; });
    if (!none && words != marks_words_) {
        ctx_.flush();   // a pass recorded earlier may still read the old marks
        std::memcpy(marks_->data(), words.data(), words.size() * sizeof(uint32_t));
        marks_words_ = std::move(words);
    }

    gpu::Buffer* bufs[] = {const_cast<gpu::Buffer*>(&src), const_cast<gpu::Buffer*>(&src), lut_.get(), pixels_.get(),
                           const_cast<gpu::Buffer*>(overlay ? overlay : no_overlay_.get()),   // readonly in the shader
                           none ? no_marks_.get() : marks_.get(),
                           const_cast<gpu::Buffer*>(marks.overlay_m ? marks.overlay_m : &src)};   // read only when flag 16 is set
    kernel_.dispatch(bufs, &push, groups(canvas_w), groups(canvas_h));
}

}  // namespace otaru::display
