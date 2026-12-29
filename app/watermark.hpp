#pragma once
// Plan 16b task 3 (P16b-R14..R19): the export's watermark. A PNG laid over the finished picture at the file's own size, with
// the normal "over" blend in the file's encoded values: no film colour, no grain, no exposure, white balance or curve. Not a
// photo setting; it is made for one export and is in no record, canvas, thumbnail, scope or LUT. Qt only reads the PNG.
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

#include "app/export_ui.hpp"
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/lut_bake.hpp"

namespace otaru::app {

struct WatermarkPng {   // straight (not premultiplied) sRGB-encoded 8-bit RGBA
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
inline constexpr int kWatermarkPngMaxSide = 16384;
inline constexpr long long kWatermarkPngMaxPixels = 4096LL * 4096LL;
// nullopt for a missing or unreadable file, one that is not a PNG, or one whose size is absurd (a side over
// kWatermarkPngMaxSide or more than kWatermarkPngMaxPixels px: refused from the header, before decoding). A PNG with an
// embedded colour profile is converted to sRGB; without one it is sRGB. Greyscale, palette and 16-bit PNGs read as RGBA.
std::optional<WatermarkPng> load_watermark_png(const std::filesystem::path& file);

// sRGB into the file's colour space, as the mark and the film border (plan 35) are converted: sRGB code -> linear -> the space's primaries
// (white point adapted, CAT02) -> clipped to 0..1 -> the space's transfer function. Into sRGB an 8-bit code is itself.
class SpaceConversion {
public:
    SpaceConversion(ExportSpace space, const Baked& baked);
    std::array<float, 3> encode(const Vec3& linear_srgb) const;
    std::array<float, 3> operator()(const uint8_t* srgb) const;   // three sRGB-encoded codes
private:
    ExportSpace space_;
    LutSpace out_;
    Mat3 m_;
};

// The mark ready to blend: encoded in the file's colour space, straight colour, and a = PNG alpha * opacity / 100, already
// clipped to the frame. w == 0: nothing to draw.
struct WatermarkLayer {
    int frame_w = 0, frame_h = 0;   // the file's size this was made for
    int x = 0, y = 0, w = 0, h = 0;   // inside the frame
    std::vector<float> rgba;          // w * h * 4
};
// png resized (watermark_px; linear light, premultiplied, tent filter) and placed (watermark_rect) for `frame`; sRGB code -> linear
// -> the space's primaries (white point adapted, CAT02) -> clipped to 0..1 -> the space's transfer function.
WatermarkLayer make_watermark_layer(const WatermarkPng& png, const ExportWatermark& wm, PxSize frame, const Baked& baked,
                                    ExportSpace space);
// rgb: w * h * 3 floats encoded in the same space; out = mark * a + out * (1 - a). Does nothing when the layer is empty;
// std::invalid_argument when the layer was made for another frame size.
void composite_watermark(std::span<float> rgb, int w, int h, const WatermarkLayer& layer);

}  // namespace otaru::app
