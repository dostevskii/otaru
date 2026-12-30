#include "app/thumb_layout.hpp"

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"

namespace otaru::app {

namespace {
constexpr int kGap = theme::kCellGap;

int extent(size_t k, int cell) { return k == 0 ? 0 : int(k) * (cell + kGap) - kGap; }   // k cells in a line
int high(const GridLayout& g) { return g.cell + theme::kCellFooter; }                    // a cell's height
}  // namespace

GridLayout grid_layout(size_t n, int view_w, int view_h, int cell, bool strip) {
    GridLayout g;
    g.strip = strip;
    g.count = n;
    if (strip) {   // one row: as many columns as cells
        g.cell = view_h;
        g.cols = int(std::max<size_t>(1, n));
        g.rows = n ? 1 : 0;
        g.content_w = extent(n, g.cell);
        g.content_h = n ? high(g) : 0;
    } else {
        g.cell = cell;
        g.cols = std::max(1, (view_w + kGap) / (cell + kGap));
        g.rows = int((n + size_t(g.cols) - 1) / size_t(g.cols));
        g.content_w = extent(std::min(n, size_t(g.cols)), cell);
        g.content_h = extent(size_t(g.rows), cell + theme::kCellFooter);
    }
    return g;
}

int masonry_height(float aspect, int w) {
    return std::max(1, int(std::lround(float(w) / std::clamp(aspect > 0 ? aspect : 1.5f, kMasonryNarrow, kMasonryWide))));
}

GridLayout masonry_layout(std::span<const float> aspects, int view_w, int cell) {
    constexpr int gap = theme::kMasonryGap;
    GridLayout g;
    g.strip = false;
    g.count = aspects.size();
    g.cols = std::max(1, view_w / (cell + gap));
    g.cell = std::max(1, view_w / g.cols - gap);
    g.content_w = view_w;
    std::vector<int> bottom(size_t(g.cols), gap);   // where each column's next cell starts
    g.boxes.reserve(aspects.size());
    g.low.reserve(aspects.size());
    g.top.reserve(aspects.size());
    for (const float a : aspects) {
        const int h = masonry_height(a, g.cell);
        // the leftmost column about as short as the shortest: a few pixels do not break the order from left to right
        g.top.push_back(*std::min_element(bottom.begin(), bottom.end()));
        const auto at = std::find_if(bottom.begin(), bottom.end(), [&](int b) { return b <= g.top.back() + g.cell / 8; });
        g.boxes.push_back({int(at - bottom.begin()) * view_w / g.cols + gap, *at, g.cell, h});   // the px left over go between the columns
        g.low.push_back(std::max(g.low.empty() ? 0 : g.low.back(), *at + h));
        *at += h + gap;
    }
    g.content_h = g.low.empty() ? 0 : g.low.back() + gap;
    return g;
}

Box cell_box(const GridLayout& g, size_t i) {
    if (!g.boxes.empty()) return g.boxes[i];
    return {int(i % size_t(g.cols)) * (g.cell + kGap), int(i / size_t(g.cols)) * (high(g) + kGap), g.cell, high(g)};
}

std::optional<size_t> cell_beside(const GridLayout& g, size_t i, int dir) {
    if (i >= g.count) return std::nullopt;
    if (g.boxes.empty()) {
        const ptrdiff_t to = ptrdiff_t(i) + dir * ptrdiff_t(g.cols);
        return to < 0 || to >= ptrdiff_t(g.count) ? std::nullopt : std::optional<size_t>(size_t(to));
    }
    for (ptrdiff_t k = ptrdiff_t(i) + dir; k >= 0 && k < ptrdiff_t(g.count); k += dir)
        if (g.boxes[size_t(k)].x == g.boxes[i].x) return size_t(k);
    return std::nullopt;
}

Box picture_area(Box cell) { return {cell.x, cell.y, cell.w, cell.h - theme::kCellFooter}; }

// Along the scroll axis a line is a cell (strip) or a row (grid): [k p, k p + length) with p = length + gap; the length is the
// cell's width (strip) or height (grid).
std::pair<size_t, size_t> visible_cells(const GridLayout& g, int scroll, int view_w, int view_h) {
    const int p = (g.strip ? g.cell : high(g)) + kGap, view = g.strip ? view_w : view_h;
    if (g.count == 0 || g.cell <= 0 || view <= 0) return {0, 0};
    scroll = std::max(0, scroll);
    if (!g.boxes.empty()) {   // `low` and `top` only grow
        const size_t first = size_t(std::ranges::upper_bound(g.low, scroll) - g.low.begin());
        const size_t end = size_t(std::ranges::lower_bound(g.top, scroll + view) - g.top.begin());
        return {std::min(first, end), end};
    }
    const size_t per = g.strip ? 1 : size_t(g.cols);
    const size_t first = size_t((scroll + kGap) / p) * per, end = size_t((scroll + view + p - 1) / p) * per;
    const size_t b = std::min(g.count, end);
    return {std::min(first, b), b};
}

std::optional<size_t> cell_at(const GridLayout& g, int scroll, int x, int y) {
    if (!g.boxes.empty()) {
        const int down = y + scroll;
        const auto [a, b] = visible_cells(g, down, 1, 1);
        for (size_t i = a; down >= 0 && i < b; ++i)
            if (const Box& c = g.boxes[i]; x >= c.x && x < c.x + c.w && down >= c.y && down < c.y + c.h) return i;
        return std::nullopt;
    }
    const int pw = g.cell + kGap, ph = high(g) + kGap;
    const int cx = g.strip ? x + scroll : x, cy = g.strip ? y : y + scroll;
    if (g.count == 0 || g.cell <= 0 || cx < 0 || cy < 0 || cx % pw >= g.cell || cy % ph >= high(g)) return std::nullopt;
    const size_t col = size_t(cx / pw), row = size_t(cy / ph), i = row * size_t(g.cols) + col;
    if (col >= size_t(g.cols) || (g.strip && row > 0) || i >= g.count) return std::nullopt;
    return i;
}

int scroll_showing(const GridLayout& g, size_t i, int scroll, int view_w, int view_h) {
    const Box b = cell_box(g, i);
    const int edge = g.boxes.empty() ? 0 : theme::kMasonryGap;   // the masonry grid: with the line around it
    const int view = g.strip ? view_w : view_h, from = (g.strip ? b.x : b.y) - edge, to = from + (g.strip ? b.w : b.h) + 2 * edge;
    if (to > scroll + view) scroll = to - view;
    if (from < scroll) scroll = from;   // a cell longer than the view shows its start
    return std::clamp(scroll, 0, std::max(0, (g.strip ? g.content_w : g.content_h) - view));
}

Box badge_box(Box cell) {
    return {cell.x + cell.w - theme::kBadgeInset - theme::kBadge, cell.y + cell.h - theme::kCellFooter - theme::kBadgeInset - theme::kBadge,
            theme::kBadge, theme::kBadge};
}

Box missing_badge_box(Box cell) {
    return {cell.x + cell.w - theme::kBadgeInset - theme::kBadge, cell.y + theme::kBadgeInset, theme::kBadge, theme::kBadge};
}

int footer_dot_x(Box f) {
    return f.x + f.w - theme::kFooterPad - theme::kFooterFlag - theme::kFooterGap - theme::kLabelDot;
}

int footer_star_size(int footer_w) {
    const int avail = footer_dot_x({0, 0, footer_w, 0}) - theme::kFooterGap - theme::kFooterPad;   // from the left pad to a gap before the dot
    return std::clamp((avail - 4 * theme::kFooterStarGap) / 5, 0, theme::kFooterStar);
}

Box footer_box(Box cell) {
    return {cell.x + theme::kCellFrame, cell.y + cell.h - theme::kCellFooter, cell.w - 2 * theme::kCellFrame, theme::kCellFooter - theme::kCellFrame};
}

int clamp_grid_cell(int px) { return std::clamp(px, theme::kGridCellMin, theme::kGridCellMax); }

Box fit_in(Box cell, int pad, int w, int h) {
    const int iw = cell.w - 2 * pad, ih = cell.h - 2 * pad;
    if (w <= 0 || h <= 0 || iw <= 0 || ih <= 0) return {cell.x + pad, cell.y + pad, 0, 0};
    const double s = std::min(double(iw) / w, double(ih) / h);
    const int fw = std::min(iw, int(std::lround(w * s))), fh = std::min(ih, int(std::lround(h * s)));
    return {cell.x + pad + (iw - fw) / 2, cell.y + pad + (ih - fh) / 2, fw, fh};
}

}  // namespace otaru::app
