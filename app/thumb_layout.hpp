#pragma once
// The film strip's and the grid's cells (plan 9 task 5, P9-R14, P9-R15; spec 8: the cell maths apart from the
// widget). Pure, logical px; theme::kCellGap between cells. The strip is one row scrolled across, its cells as high
// as the view; the grid is rows of `cell`, left-aligned, scrolled down. `scroll` is along that axis.
#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace otaru::app {

struct Box {
    int x = 0, y = 0, w = 0, h = 0;
    friend bool operator==(const Box&, const Box&) = default;
};

// count: the cells (beyond the brief's fields: the grid's last row may be short)
struct GridLayout {
    bool strip = true;
    int cell = 0, cols = 1, rows = 0, content_w = 0, content_h = 0;
    size_t count = 0;
    // the masonry grid only (else empty): each cell, and the lowest bottom of the cells up to it
    std::vector<Box> boxes;
    std::vector<int> low;
    std::vector<int> top;   // the shortest column when each cell was placed: only grows, and no cell starts above its own
};

// P14b-R13: a cell is `cell` wide and `cell` + theme::kCellFooter high (its picture's square, then the footer line).
// strip: one row, cell = view_h (the caller takes the footer off its height first), content_w = n (cell + gap) - gap (0 for
// none), content_h = cell + footer. grid: cols = max(1, (view_w + gap) / (cell + gap)), rows = ceil(n / cols),
// content_h = rows (cell + footer + gap) - gap.
GridLayout grid_layout(size_t n, int view_w, int view_h, int cell, bool strip);
// The masonry grid (owner 2026-12-29, 12-30): as many columns at least `cell` wide as the view holds, stretched to fill it, theme::kMasonryGap
// left of and above each; a cell is its picture alone, as high as its shape makes it (masonry_height). `aspects` is width / height of each
// upright picture (0: not known yet, 3:2), held to kMasonryNarrow .. kMasonryWide (a longer one is fitted in its cell). GridLayout::cell is
// the column's width then.
// A cell goes to the leftmost column no more than cell / 8 longer than the shortest.
inline constexpr float kMasonryNarrow = 0.4f, kMasonryWide = 4.0f;
int masonry_height(float aspect, int w);
GridLayout masonry_layout(std::span<const float> aspects, int view_w, int cell);
Box cell_box(const GridLayout& g, size_t i);   // in the content (scroll 0)
// The cell the Up (dir -1) or Down (+1) key goes to from i: the next one in its column; none at the column's end
std::optional<size_t> cell_beside(const GridLayout& g, size_t i, int dir);
Box picture_area(Box cell);   // the cell less its footer: the picture's square (not the masonry grid's, which has none)
// [first, end): the cells any part of which is in the view (the masonry grid: and those between them)
std::pair<size_t, size_t> visible_cells(const GridLayout& g, int scroll, int view_w, int view_h);
// The cell under a point of the view; none in a gap or past the end
std::optional<size_t> cell_at(const GridLayout& g, int scroll, int x, int y);
// The scroll nearest `scroll` that shows cell i whole, within [0, the end]
int scroll_showing(const GridLayout& g, size_t i, int scroll, int view_w, int view_h);
// P14-R9: the edited badge's square (theme::kBadge across), theme::kBadgeInset from the bottom right of the cell's picture
// square (its first cell.w rows; P14b-R13: not of the footer under it)
Box badge_box(Box cell);
// plan 28 R3: the missing badge's square, the same size, theme::kBadgeInset from the top right of the cell (the edited badge is at the bottom right)
Box missing_badge_box(Box cell);
// P14b-R13: the stars' size (px across, at most theme::kFooterStar) for a footer `footer_w` wide: five of them, kFooterStarGap
// apart, from kFooterPad end before the label dot's place (the dot, the flag and their gaps from the right), never over it
int footer_star_size(int footer_w);
// where the label dot's left edge is in a footer of footer_box() `f` (the flag's place and a gap are right of it)
int footer_dot_x(Box f);
// P14b-R13: the footer line, under the picture's square and inside the cell's frame (theme::kCellFrame)
Box footer_box(Box cell);
// plan 14c task 6: a grid cell's size held to theme::kGridCellMin .. kGridCellMax
int clamp_grid_cell(int px);
// w x h fitted inside `cell` less pad on each side, centred, whole px (lround; the half px left over dropped)
Box fit_in(Box cell, int pad, int w, int h);

}  // namespace otaru::app
