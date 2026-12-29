#pragma once
// Composition guides and aspect-ratio frames (plan 11 task 9, P11-R14), pure geometry in image pixels: the canvas
// pass draws the segments (display::CanvasMarks) and darkens outside the aspect rectangle. The M7d2 crop tool gives
// guide_segments its crop rectangle.
#include <vector>

namespace otaru::app {

enum class Guide { Off, Thirds, GoldenRatio, GoldenSpiral, Diagonal, Harmonic, Grid, Centre };

struct Rect {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    friend bool operator==(const Rect&, const Rect&) = default;
};
struct Segment {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

inline constexpr int kSpiralArcs = 8;
inline constexpr int kSpiralArcSteps[kSpiralArcs] = {24, 18, 14, 12, 10, 8, 6, 4};   // segments of each arc, more on the bigger ones
inline constexpr int kSpiralSegmentsPerCopy = 96;                                    // their sum
// the arcs twice, the rectangle's 4 sides, the 8 squares' dividing lines: 204, which with the crop box's 52 lines is the 256 a draw takes
inline constexpr int kSpiralSegments = 2 * kSpiralSegmentsPerCopy + 4 + kSpiralArcs;

// The guide's lines inside r (image px; y down). turn 0..7: the golden spiral's flips (turn % 4: 1 top and bottom swapped, 2 left and
// right, 3 both; 4..7: the same four in the other orientation), the harmonic triangles' diagonal (turn % 2: 0 top-left to
// bottom-right, 1 top-right to bottom-left); no other guide has one. cells (Grid, 2..16): cells - 1 lines each way. Off: none.
// At most 256 segments. unit: image px per device px (the spiral's arcs only).
//  - Thirds: x and y at 1/3 and 2/3. GoldenRatio: at 1 / phi^2 = 0.381966 and 1 / phi = 0.618034.
//  - GoldenSpiral: the quarter circles of the first 8 squares cut off a phi rectangle (left, top, right, bottom, ...), twice (the
//    second polyline one unit inside the first: the spiral twice as thick as a line), then the rectangle's sides and each square's
//    dividing line (plan 34). The rectangle stands 1 : phi when r is higher than wide, else lies phi : 1 (turn 4..7: the other
//    way), scaled alike both ways to the largest fit inside r and centred (plan 25a, P25a-R2; Lightroom stretches it). Lying,
//    turn 0 starts at its bottom-left corner; standing is that mirrored in the main diagonal (x and y swapped).
//  - Diagonal: from each corner at 45 degrees for min(w, h) (Lightroom). Harmonic: the diagonal and the perpendiculars
//    to it from the two other corners. Centre: a horizontal and a vertical line through
//    the middle, edge to edge (plan 25a, P25a-R3).
std::vector<Segment> guide_segments(Guide g, int turn, int cells, const Rect& r, double unit = 1);

// O (plan 34): the next guide, Off after the last; the golden spiral comes three times (turn 0, top and bottom swapped, left and
// right swapped). A spiral turned past those by Shift+O goes on to the next guide.
void next_overlay(Guide& g, int& turn);

// The centred rectangle of ratio (long : short, turned to the photo's orientation; at least 1) in a w x h photo: bars
// above and below a landscape photo that is less wide than the ratio, beside a portrait one less tall, else beside /
// above and below the other way (1:1 on a 3:2 photo takes the sides).
Rect aspect_rect(double ratio, double w, double h);

// The View menu's choices (P11-R14; plan 11 task 10), in menu order; app.json stores exactly these values (anything else is
// the default: 4 cells, 75 % mask, 50 % lines, White). The grid's cells are guide_segments' 2..16 (Shift+O steps through them, then back).
inline constexpr int kGridCells[] = {4, 6, 8, 12};
// long : short; 1.33 .. 2.40, 1:1, 4:5 (5 : 4), 3:2
inline constexpr double kAspects[] = {1.33, 1.66, 1.78, 1.85, 2.00, 2.35, 2.39, 2.40, 1.0, 1.25, 1.5};
inline constexpr double kAspectOpacities[] = {0.5, 0.75, 0.9, 1.0};   // the mask's
inline constexpr double kGuideOpacities[] = {0.25, 0.5, 0.75, 1.0};   // the lines'
inline constexpr unsigned kGuideColours[] = {0xFFFFFF, 0x808080, 0x000000, 0xFF0000, 0xFFFF00, 0x00FFFF};   // White ..

}  // namespace otaru::app
