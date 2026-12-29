#pragma once
// The film border (plan 35): a picture with a transparent opening, drawn around a photo - never a change of the photo. CPU only,
// QImage only (otaru-mcp exports too, with no QGuiApplication). Styles (BorderSettings): black, white, film (a scanned rough
// edge and a paper mat), film35 (a 35 mm strip), film120 (medium format) and slide (a
// white plastic slide mount), all three drawn.
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/film_marks.hpp"

namespace otaru::app {

struct BorderMargins {
    int x = 0, y = 0;   // px left and right, top and bottom
    friend bool operator==(const BorderMargins&, const BorderMargins&) = default;
};
// What draw_border puts round a w x h photo of this film ({0, 0} for none).
BorderMargins border_margins(int w, int h, const BorderSettings& b, std::string_view film_id);
// The size of the photo inside a finished picture whose long side is out_long, at w x h's shape (a side may be 1 px off it, so
// that the finished long side is out_long). One case cannot be exact: film35 round a photo squarer than about 11:8, where the
// finished long side is the film's width, growing 1 or 3 px at a time (film120: only round a square; the slide mount, a square itself: now and then); then it is the nearest
// size below (1 or 2 px short).
std::pair<int, int> bordered_photo_size(int w, int h, int out_long, const BorderSettings& b, std::string_view film_id);

// The slide mount in its square picture: its side and its corners' radius, as shares of the picture's side; around it is the ground.
inline constexpr float kMountShare = 50.f / 55, kMountCornerShare = 2.f / 55;

// The colour of the style "white" (and the slide mount's ground) or "black", sRGB (draw_border's)
std::array<uint8_t, 3> flat_border_colour(bool black);

struct BorderPicture {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;   // 8-bit, straight alpha, sRGB-encoded; alpha 0 in the opening, 255 everywhere outside the photo
};
// black_ground: the slide mount lies on black, not on the light ground
BorderPicture draw_border(int photo_w, int photo_h, const BorderSettings& b, std::string_view film_id, int threads = 0, bool black_ground = false);

// The words the drawn strip prints for a film, on 35 mm or 120 film ("" for a film not in the table: the generic strip).
std::string edge_name(std::string_view film_id, bool film120 = false);

}  // namespace otaru::app
