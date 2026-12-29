#pragma once
// P14b-R3: a full decode reduced on the CPU to a film thumbnail's input (no Qt, no GPU).
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "engine/autoexposure.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/white_balance.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// The same area average on a bare w x h x 3 float buffer to w2 x h2 (0 < w2 <= w, 0 < h2 <= h); the export's resize
// (plan 15b task 2). std::invalid_argument for a size outside that or rgb.size() != w * h * 3.
std::vector<float> reduce_rgb(std::span<const float> rgb, int w, int h, int w2, int h2);
// The same on a RAW's codes (plan 17c, P17c-R5): reduce_rgb of the widened codes (engine/code_value.hpp), bit for bit.
std::vector<float> reduce_rgb(std::span<const uint16_t> codes, int w, int h, int w2, int h2);

// plan 16b (P16b-R20): the export's resize UP, on the finished picture: Lanczos-3 (separable, edges held, weights normalised) from w x h x 3
// to w2 x h2 (each side >= its source's, or the filter widens to the area it covers), then every sample clamped to the input's own
// [min, max] (NaN as 0), so the filter's ringing cannot leave the picture's range. std::invalid_argument for a size <= 0 or
// rgb.size() != w * h * 3.
std::vector<float> enlarge_rgb(std::span<const float> rgb, int w, int h, int w2, int h2);

// Area-averages an ACES float image (w x h x 3) to the largest size whose long side is <= long_side (never larger; the
// size of preview_size(src.width, src.height, long_side), the engine's): each output pixel the mean of the source area it
// covers, partly covered pixels weighted by the part covered (the weights of Downscale, engine/downscale.hpp), accumulated
// in double. as_shot_xy and exif are copied. long_side >= the source's long side: a copy. The source long side, which
// Pipeline::set_input_reduced takes, is max(src.width, src.height). std::invalid_argument for a width, height or long_side
// <= 0 or the values (codes or rgb) are not w * h * 3. The source's codes or rgb in; the result is ALWAYS rgb (float), codes empty;
// a source already small enough comes back widened (raw::aces_floats).
raw::LinearImage reduce_aces(const raw::LinearImage& src, int long_side);

// Plan 20 final suites (thumb_route gate 1): a lens photo's reduced picture made in route A's order, warp THEN reduce. Reducing first and
// warping the small copy loses (or aliases) the detail finer than the thumbnail's Nyquist limit, which the open photo's route keeps (it
// warps the full input, then area-averages): dE00 max 7.3 on the Sony. Warping at 2x..8x first did not reach 2.0, so this warps at the
// photo's own resolution.
// The host budget of one strip of warped rows: 64 MiB, the idea of Pipeline::kStageBytes. The warped picture itself would be a float buffer
// of the whole frame (about 395 MB for 7028 x 4688); the strips keep the reduce's peak at this plus the decode already held.
inline constexpr size_t kWarpStripBytes = size_t(64) << 20;
// lens_geometry_fill's output (geometry_size(w, h, g), through `map` and `t`; plan 21: map null is no lens, and both absent throw) area-averaged
// to w2 x h2 (0 < w2 <= its width, 0 < h2 <= its height; std::invalid_argument otherwise), a strip of at most strip_bytes (at least one row)
// of the warped rows at a time. Bit for bit what reduce_rgb(apply_lens_geometry(...), ...) gives, whatever strip_bytes: every pixel is the
// same, and each source row enters its output rows' sums in the same order.
template <class T>
std::vector<float> reduce_lens_geometry(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t, int w2, int h2,
                                        size_t strip_bytes = kWarpStripBytes);

// What a warped reduced picture was made through (LoadedPhoto::warped): a user of it must have the same geometry, lens amounts and transform.
struct Warped {
    Geometry geometry;
    LensCorrection lens;
    Transform transform;   // plan 21
    int crop_long = 0;   // the corrected frame's long side at full size (geometry_size of the photo): Pipeline::set_input_reduced's source long side
    friend bool operator==(const Warped&, const Warped&) = default;
};
struct WarpedImage {
    raw::LinearImage image;   // the corrected frame area-averaged to preview_size(geometry_size(src, g), long_side); lens null: the profile is applied
    Warped made;
};
// nullopt when !warp_acts (the lens does nothing on this photo and the transform does not act): the caller keeps reduce_aces (bit for bit
// the code of before). long_side is the CORRECTED frame's (the crop's), as Pipeline::set_input_downscaled(full, long_side) of route A.
std::optional<WarpedImage> reduce_aces_warped(const raw::LinearImage& src, int long_side, const Geometry& g, const LensCorrection& lens,
                                              const Transform& t);

// plan 21b (P21b-R4): the picture Upright's lines are found on: the lens-corrected (lens.effective()), turned frame (g's turn and mirror only: no angle,
// crop or transform) area-averaged to long side kLineLongSide (a smaller picture is not enlarged), as grey 0..255: Y of ACES AP0, over its 99th
// percentile (>= 1e-9), clamped, to the power 1/2.2. Lines found in it are shares of the turned frame, the Guided guides' coordinates.
struct GreyImage {
    std::vector<float> v;
    int width = 0, height = 0;
};
GreyImage upright_grey(const raw::LinearImage& src, const Geometry& g, const LensCorrection& lens);

// The photo's auto-exposure preview and patch mean from whichever representation it holds (plan 17c, P17c-R5).
AePreview ae_preview_of(const raw::LinearImage& img, const Mat3& aces_to_prophoto, int threads = 0);
// plan 20 task 4 (P20-R4): the same of the lens-corrected picture: the photo's profile at the amounts `lens` applied to the preview itself
// (apply_lens_geometry with no geometry, at the preview's size: the map is normalised, so it is the same frame at any size). A photo with no
// profile, or nothing to correct, gives ae_preview_of's bits.
AePreview ae_preview_of(const raw::LinearImage& img, const Mat3& aces_to_prophoto, const LensCorrection& lens, int threads = 0);
// The value AePreview::lens holds for this photo and these lens amounts: lens.effective() when the profile has something to do, else
// {profile = false}. A preview made with another key is not this photo's now (the amounts changed).
LensCorrection ae_lens_key(const raw::LinearImage& img, const LensCorrection& lens);
Vec3 patch_mean_of(const raw::LinearImage& img, Vec2 p, int radius);

// Plan 15c task 3 fix round 1 (R10): the long side to reduce a w x h photo to, so that its CROP (geometry_size of g) has the long side
// `long_side` (a thumbnail's, a Compare cell's): lround(long_side * long / crop long), at most the photo's own long side. The identity: long_side.
int reduced_long_side(int w, int h, const Geometry& g, int long_side);

// Plan 22d (F2): an embedded JPEG the camera did not correct (raw::jpeg_uncorrected), upright (flip 0) and on the frame it covers (F1),
// through the Full render's own resample: lens_geometry_fill<uint8_t> of its R,G,B codes with map (made for its size), g and t, rows split
// over the cores, each value rounded back to 8 bits; B,G,R,A, A = 255, of geometry_size(width, height, g)
raw::Preview lens_preview(const raw::Preview& upright, const LensMap& map, const Geometry& g, const Transform& t);
// Plan 22d fix (F2 cost): a B,G,R,A picture area-averaged (reduce_rgb's weights, in float, rounded to 8 bits; A = 255) to preview_size(width,
// height, long_side) and turned upright in the same pass (raw::upright's pixels, flip 0), rows over the cores. long_side <= 0 or >= its long
// side: raw::upright of a copy. The JPEG is warped at this size.
raw::Preview reduce_preview(const raw::Preview& p, int long_side);

}  // namespace otaru::app
