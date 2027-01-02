#include "app/marks.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "app/crop_tool.hpp"
#include "app/guide_tool.hpp"
#include "app/guides.hpp"

namespace otaru::app {

uint32_t premultiplied(uint32_t rgb, double alpha) {
    const auto channel = [&](int shift) { return uint32_t(std::lround(double((rgb >> shift) & 255) * alpha)); };
    return uint32_t(std::lround(alpha * 255)) << 24 | channel(16) << 16 | channel(8) << 8 | channel(0);
}

display::CanvasMarks guide_marks(const ViewMarks& m, int img_w, int img_h, double unit) {
    display::CanvasMarks out;
    if (m.crop) {
        const Rect& b = m.crop->box;
        out.mask = std::array<double, 4>{b.x0, b.y0, b.x1, b.y1};
        out.mask_colour = premultiplied(0, 0.6);
        out.turn = m.crop->turn;
        for (const Segment& s : crop_segments(b, m.guide, m.turn, m.cells, m.crop->dragging, unit, m.crop->straightening))
            out.segments.push_back({float(s.x0), float(s.y0), float(s.x1), float(s.y1)});
        out.guide_colour = premultiplied(m.guide_rgb, 1.0);
        return out;
    }
    if (m.guides) {   // plan 21 task 5: the Guided tool's lines and end handles in the crop box's colour; the selected guide's handles drawn twice as wide
        const GuideMarks& g = *m.guides;
        std::vector<Segment> segs = guide_segments(g.guides, g.transform, g.tw, g.th, unit);
        if (g.selected >= 0 && size_t(g.selected) < g.guides.size()) {
            const std::vector<Segment> sel = guide_segments({g.guides[size_t(g.selected)]}, g.transform, g.tw, g.th, 2 * unit);
            segs.insert(segs.end(), sel.begin(), sel.end());
        }
        for (const Segment& s : segs) out.segments.push_back({float(s.x0), float(s.y0), float(s.x1), float(s.y1)});
        if (g.drawing) out.segments.push_back({float((*g.drawing)[0]), float((*g.drawing)[1]), float((*g.drawing)[2]), float((*g.drawing)[3])});
        out.guide_colour = premultiplied(m.guide_rgb, 1.0);
        return out;
    }
    Rect frame{0, 0, double(img_w), double(img_h)};
    if (m.aspect > 0) {
        frame = aspect_rect(m.aspect, img_w, img_h);
        out.mask = std::array<double, 4>{frame.x0, frame.y0, frame.x1, frame.y1};
        out.mask_colour = premultiplied(0, m.aspect_opacity);
    }
    for (const Segment& s : guide_segments(m.guide, m.turn, m.cells, frame, unit))
        out.segments.push_back({float(s.x0), float(s.y0), float(s.x1), float(s.y1)});
    if (!out.segments.empty()) out.guide_colour = premultiplied(m.guide_rgb, m.guide_opacity);   // else CanvasMarks{}
    return out;
}

display::CanvasMarks view_marks(const ViewMarks& m, int img_w, int img_h, double unit, const gpu::Buffer* mask_view, int view_w, int view_h, bool handles) {
    if (!m.mask_marks) return guide_marks(m, img_w, img_h, unit);
    ViewMarks vm = m;
    vm.guide = Guide::Off;   // P24-R11: no composition guide lines under the mask tool's marks
    display::CanvasMarks out = guide_marks(vm, img_w, img_h, unit);
    const std::vector<std::array<float, 4>>& segs = m.mask_marks->segments;
    if (handles && !segs.empty()) {   // the handles and cursor, opaque in the guide's colour
        if (out.segments.empty()) out.guide_colour = premultiplied(m.guide_rgb, 1.0);
        // ponytail: past kMaxSegments the rest is dropped (the draw would throw); the tools stay under it (guides 0, cursor 96, handles 84)
        const size_t room = display::kMaxSegments > out.segments.size() ? display::kMaxSegments - out.segments.size() : 0;
        out.segments.insert(out.segments.end(), segs.begin(), segs.begin() + std::min(room, segs.size()));
    }
    if (m.mask_marks->overlay && mask_view) {   // P24-R13: the selected mask's m in red over the picture
        out.overlay_m = mask_view;
        out.overlay_w = view_w, out.overlay_h = view_h;
        out.overlay_rgb = kMaskOverlayRgb, out.overlay_opacity = kMaskOverlayOpacity;
    }
    return out;
}

SplitPlan split_plan(double img_w, double scale, double ox, int cw) {
    const int sx = int(std::floor((img_w / 2.0 - ox) / scale));
    SplitPlan p;
    p.split_x = sx > 0 && sx < cw ? sx : -1;
    p.left_end = sx > 0 ? std::min(sx, cw) : 0;
    p.right_start = sx >= cw ? cw : std::max(sx, 0);
    p.cover = sx < cw;
    return p;
}

display::CanvasView view_of(const ViewState& v, int img_w, int img_h, int canvas_w, int canvas_h, display::FitInset inset) {
    return v.one_to_one ? display::one_to_one_view(img_w, img_h, canvas_w, canvas_h, v.centre_x, v.centre_y, v.zoom)
                        : display::fit_view(img_w, img_h, canvas_w, canvas_h, inset);
}

ViewState wipe_view(ViewState v, int aw, int ah, int bw, int bh) {
    v.centre_x *= double(bw) / aw, v.centre_y *= double(bh) / ah;
    return v;
}

display::CanvasRect wipe_area(const ViewState& v, int aw, int ah, int bw, int bh, int cw, int ch, display::FitInset inset) {
    const display::CanvasRect a = display::image_rect(view_of(v, aw, ah, cw, ch, inset), aw, ah, cw, ch);
    const display::CanvasRect b = display::image_rect(view_of(wipe_view(v, aw, ah, bw, bh), bw, bh, cw, ch, inset), bw, bh, cw, ch);
    const int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.w, b.x + b.w) - x, std::max(a.y + a.h, b.y + b.h) - y};
}

double wipe_drag(const Wipe& w, double dx, double dy, const display::CanvasRect& r) {
    const bool down = w.kind == WipeKind::Vertical, slant = w.kind == WipeKind::Diagonal;
    const double way = down ? dy : slant ? dx + dy : dx, length = down ? r.h : slant ? r.w + r.h : r.w;
    if (!(length > 0)) return w.pos;
    const double pos = std::fmod(w.pos + way / length, 2.0);
    return pos < 0 ? pos + 2 : pos;
}

std::array<float, 3> wipe_share(const Wipe& w, const display::CanvasRect& r) {
    const bool changed = w.pos >= 1;   // B before the line, A after it
    const double at = changed ? w.pos - 1 : w.pos;
    if (w.kind == WipeKind::Mix) return {0, 0, float(changed ? at : 1 - at)};
    // the distance past the line in device px, + 0.5: an edge one pixel soft
    double a = w.kind == WipeKind::Vertical ? 0 : 1, b = w.kind == WipeKind::Horizontal ? 0 : 1;
    const double n = std::sqrt(a * a + b * b);
    const double line = a * (r.x + at * r.w) + b * (r.y + at * r.h);   // on the area's diagonal: a * x + b * y == line
    a /= n, b /= n;
    const double side = changed ? -1 : 1;
    return {float(side * a), float(side * b), float(0.5 - side * line / n)};
}

}  // namespace otaru::app
