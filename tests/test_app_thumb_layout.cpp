// app_thumb_layout: the film strip's and the grid's cell maths (plan 9 task 5, P9-R14, P9-R15). Pure, logical px.
#include <optional>
#include <utility>

#include "app/theme.hpp"
#include "app/thumb_layout.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

int main() {
    // P14b-R13: a cell is `cell` wide and `cell` + kCellFooter high (the picture's square, then the footer line)
    constexpr int F = theme::kCellFooter, kPitch = 112 + F + 2;   // the grid's row pitch
    // The brief's checks: a strip of 3,708 cells 127 high, 2,000 wide.
    const auto s = grid_layout(3708, 2000, 127, 0, true);   // strip: cell = view_h
    CHECK(s.cell == 127 && s.content_w == 3708 * 129 - 2);
    CHECK(visible_cells(s, 0, 2000, 127) == std::pair<size_t, size_t>(0, 16));
    CHECK(visible_cells(s, s.content_w - 2000, 2000, 127).second == 3708);
    CHECK(!cell_at(s, 0, 127, 10) && cell_at(s, 0, 129, 10) == 1u);   // x 127..128 is the gap
    CHECK(scroll_showing(s, 20, 0, 2000, 127) == 21 * 129 - 2 - 2000);
    CHECK(scroll_showing(s, 0, 500, 2000, 127) == 0);
    const auto g = grid_layout(10, 600, 400, 112, false);
    CHECK(g.cols == 5 && g.rows == 2 && g.content_h == 2 * kPitch - 2);
    CHECK(cell_box(g, 7) == Box{2 * 114, kPitch, 112, 112 + F});
    CHECK(fit_in(Box{0, 0, 127, 127}, 7, 404, 270) == Box{7, 25, 113, 76});
    CHECK(grid_layout(0, 600, 400, 112, false).content_h == 0 &&
          visible_cells(grid_layout(0, 600, 400, 112, true), 0, 600, 400).second == 0);

    // P14-R9: the edited badge lies inside its cell's frame, kBadgeInset from the bottom right, for every cell size
    for (int c = 64; c <= 256; ++c) {
        const Box cell{10, 20, c, c}, b = badge_box(cell);
        CHECK(b.w == theme::kBadge && b.h == theme::kBadge);
        CHECK(b.x + b.w == cell.x + cell.w - theme::kBadgeInset && b.y + b.h == cell.y + cell.h - theme::kBadgeInset);
        CHECK(b.x >= cell.x + theme::kCellFrame && b.y >= cell.y + theme::kCellFrame);
    }

    // P14b-R13: the footer line lies inside the cell's frame under the picture's square, clear of the picture and the badge, for every
    // size (the strip's pictures and the grid's 112); the cell is exactly kCellFooter higher than the picture's square
    CHECK(F > 0);
    for (int c = 64; c <= 256; ++c) {
        for (const bool strip : {true, false}) {
            const GridLayout l = strip ? grid_layout(5, 4000, c, 0, true) : grid_layout(5, 4000, 4000, c, false);
            CHECK(l.cell == c);
            const Box cell = cell_box(l, 2);
            CHECK(cell.w == c && cell.h == c + F);
            const Box f = footer_box(cell), b = badge_box(cell), pic = fit_in({cell.x, cell.y, c, c}, theme::kCellPad, 3, 2);
            CHECK(f.w > 0 && f.h > 0);
            CHECK(f.x >= cell.x + theme::kCellFrame && f.x + f.w <= cell.x + cell.w - theme::kCellFrame);
            CHECK(f.y >= cell.y + c && f.y + f.h <= cell.y + cell.h - theme::kCellFrame);   // under the square, inside the frame
            CHECK(f.y >= pic.y + pic.h);                                                       // under the picture
            CHECK(b.y + b.h <= f.y && b.y + b.h <= cell.y + c);
            // five stars end before the label dot (a gap between), the dot and the flag inside the footer, the stars inside it
            const int star = footer_star_size(f.w), dot = footer_dot_x(f);
            CHECK(star >= 1 && star <= theme::kFooterStar);
            CHECK(f.x + theme::kFooterPad + 5 * star + 4 * theme::kFooterStarGap + theme::kFooterGap <= dot);
            CHECK(dot >= f.x && dot + theme::kLabelDot + theme::kFooterGap + theme::kFooterFlag + theme::kFooterPad == f.x + f.w);                                // the badge stays on the picture's side
        }
    }
    // plan 16 final review F4: the copy's folded corner (kCopyCurl square at the picture's lower left) lies in its picture and clear of the badge, the
    // footer and the cell's frame, for every cell size and picture shape
    CHECK(theme::kCopyCurl == 14);
    const auto meets = [](const Box& a, const Box& b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; };
    for (int c = 64; c <= 256; ++c)
        for (const bool strip : {true, false})
            for (const auto [pw, ph] : {std::pair{3, 2}, {2, 3}, {1, 1}, {16, 9}, {9, 16}, {4, 5}}) {
                const GridLayout l = strip ? grid_layout(5, 4000, c, 0, true) : grid_layout(5, 4000, 4000, c, false);
                const Box cell = cell_box(l, 2), pic = fit_in({cell.x, cell.y, c, c}, theme::kCellPad, pw, ph);
                const Box curl{pic.x, pic.y + pic.h - theme::kCopyCurl, theme::kCopyCurl, theme::kCopyCurl};
                CHECK(pic.w >= theme::kCopyCurl && pic.h >= theme::kCopyCurl);
                CHECK(!meets(curl, badge_box(cell)) && !meets(curl, footer_box(cell)));
                CHECK(curl.x >= cell.x + theme::kCellFrame && curl.y + curl.h <= cell.y + c - theme::kCellFrame);
            }
    const Box tall{10, 20, 160, 160 + F};
    CHECK(badge_box(tall).y + theme::kBadge + theme::kBadgeInset == 20 + 160);   // the square's bottom, not the cell's
    CHECK(grid_layout(3708, 2000, 115, 0, true).content_h == 115 + F);

    // More of the same rules.
    CHECK(theme::kCellGap == 2);
    CHECK(s.rows == 1 && s.content_h == 127 + F && cell_box(s, 3) == Box{3 * 129, 0, 127, 127 + F});
    CHECK(visible_cells(s, 127, 2000, 127).first == 1 && visible_cells(s, 126, 2000, 127).first == 0);   // gap: off
    CHECK(visible_cells(s, 128, 2000, 127).first == 1);
    CHECK(cell_at(s, 300, 0, 0) == 2u && !cell_at(s, 0, 10, 127 + F) && !cell_at(s, 0, -1, 10));   // 300 / 129 = 2
    CHECK(!cell_at(s, s.content_w - 2000, 2001, 10));   // past the last cell
    CHECK(scroll_showing(s, 3707, 0, 2000, 127) == s.content_w - 2000);   // the end, not past it
    CHECK(scroll_showing(s, 5, 0, 2000, 127) == 0);                       // already whole: no move
    CHECK(scroll_showing(s, 15, 0, 2000, 127) == 16 * 129 - 2 - 2000);    // partly shown: the least move
    const auto few = grid_layout(3, 2000, 127, 0, true);                  // shorter than the view: never scrolls
    CHECK(few.content_w == 3 * 129 - 2 && scroll_showing(few, 2, 0, 2000, 127) == 0 &&
          visible_cells(few, 0, 2000, 127) == std::pair<size_t, size_t>(0, 3));
    CHECK(grid_layout(0, 2000, 127, 0, true).content_w == 0 && !cell_at(grid_layout(0, 2000, 127, 0, true), 0, 0, 0));
    // The grid: left-aligned, scrolled down; a short last row.
    CHECK(g.content_w == 5 * 114 - 2 && grid_layout(1, 600, 400, 112, false).cols == 5);
    CHECK(grid_layout(10, 100, 400, 112, false).cols == 1);   // narrower than a cell: one column
    CHECK(grid_layout(10, 112, 400, 112, false).cols == 1 && grid_layout(10, 226, 400, 112, false).cols == 2);
    CHECK(visible_cells(g, 0, 600, 100) == std::pair<size_t, size_t>(0, 5));
    CHECK(visible_cells(g, kPitch, 600, 100) == std::pair<size_t, size_t>(5, 10));
    CHECK(visible_cells(g, 50, 600, 100) == std::pair<size_t, size_t>(0, 10));
    CHECK(cell_at(g, kPitch, 10, 10) == 5u && !cell_at(g, 0, 10, 112 + F) && !cell_at(g, 0, 112, 10));
    CHECK(cell_at(g, 0, 10, 112) == 0u && cell_at(g, 0, 10, 112 + F - 1) == 0u);   // the footer is the cell's
    CHECK(!cell_at(g, 0, 5 * 114 + 10, 10));   // right of the last column
    CHECK(!cell_at(grid_layout(7, 600, 400, 112, false), 0, 2 * 114 + 10, kPitch + 10));   // the short row's hole
    CHECK(scroll_showing(g, 7, 0, 600, 200) == kPitch + 112 + F - 200 && scroll_showing(g, 0, 20, 600, 200) == 0);
    CHECK(scroll_showing(g, 7, 0, 600, 100) == kPitch);   // a cell taller than the view: its start
    // fit_in: the long side fills the inside, centred, the half px left over dropped.
    CHECK(fit_in(Box{10, 20, 127, 127}, 7, 270, 404) == Box{10 + 7 + 18, 20 + 7, 76, 113});
    CHECK(fit_in(Box{0, 0, 127, 127}, 7, 3, 2) == Box{7, 26, 113, 75});
    CHECK(fit_in(Box{0, 0, 112, 112}, 7, 100, 100) == Box{7, 7, 98, 98});
    CHECK(fit_in(Box{0, 0, 127, 127}, 7, 0, 10).w == 0);
    // plan 14c task 6 (P14c-R13): the grid's cell size at its two ends and held to them
    CHECK(theme::kGridCellMin == 64 && theme::kGridCellMax == 256 && theme::kGridCell >= 64 && theme::kGridCell <= 256);
    CHECK(clamp_grid_cell(63) == 64 && clamp_grid_cell(64) == 64 && clamp_grid_cell(256) == 256 && clamp_grid_cell(300) == 256 &&
          clamp_grid_cell(-5) == 64 && clamp_grid_cell(112) == 112);
    for (const int c : {64, 256}) {
        const int view_w = 1000;
        const GridLayout l = grid_layout(500, view_w, 600, c, false);
        CHECK(l.cell == c && l.cols == (view_w + theme::kCellGap) / (c + theme::kCellGap) && l.rows == (500 + l.cols - 1) / l.cols);
        CHECK(l.content_h == l.rows * (c + F + theme::kCellGap) - theme::kCellGap);
        const Box cell = cell_box(l, 1), f = footer_box(cell), b = badge_box(cell);
        const int star = footer_star_size(f.w);
        CHECK(star >= 1 && star <= theme::kFooterStar);   // never zero, never over the label dot
        CHECK(f.x + theme::kFooterPad + 5 * star + 4 * theme::kFooterStarGap + theme::kFooterGap <= footer_dot_x(f));
        CHECK(b.x >= cell.x && b.x + b.w <= cell.x + cell.w && b.y >= cell.y && b.y + b.h <= cell.y + c);   // inside the picture square
    }
    CHECK(footer_star_size(64 - 2 * theme::kCellFrame) < footer_star_size(256 - 2 * theme::kCellFrame));
    return check_result();
}
