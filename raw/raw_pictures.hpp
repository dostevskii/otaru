#pragma once
// The picture work that raw_decode.cpp leaves to the system: raw_pictures_win.cpp (WIC), raw_pictures_posix.cpp
#include "raw/raw_decode.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <vector>

namespace otaru::raw {

// A file can declare a small JPEG and hold a huge one (a decompression bomb): the JPEG's real size is checked before any
// pixels are decoded. At most this many pixels, and inside a RAW a long side at most twice the RAW's.
// (kMaxJpegPixels is in raw_decode.hpp)

// JPEG bytes -> 32bppBGRA, copied out, NOT rotated (WIC's rotator on a frame takes 60 s). max_side > 0: a longer side
// is refused, as is a JPEG over kMaxJpegPixels (RawError "JPEG too large"). long_side > 0 reduces the image so its long
// side is at most long_side: the decoder's own DCT scaling to the smallest size it gives that is not below the target,
// then HighQualityCubic to exactly the target when that is still larger.
// data == nullptr (plan 17 task 3): the image file itself, through WIC's file decoder (any format; the size cap says "image too
// large", a failed call is image_decode's hr_message).
// cover (plan 22d, F1): the camera crop the JPEG covers (frame_w x frame_h, left, top, w x h): its pixels are written straight into a
// picture of the frame's shape at jpeg_place's offset (no copy), the margins filled after
struct Cover {
    int frame_w = 0, frame_h = 0, left = 0, top = 0, w = 0, h = 0;
};
Preview decode_jpeg(const std::filesystem::path& file, const void* data, size_t n, int long_side = 0, int max_side = 0,
                    const Cover* cover = nullptr);

// A w x h BGRA picture (fill writes it: the first row's address and the row's bytes) reduced to tw x th, HighQualityCubic
std::vector<uint8_t> reduce_bgra(const std::filesystem::path& file, int w, int h, const std::function<void(uint8_t* dst, size_t stride)>& fill,
                                 int tw, int th);

}  // namespace otaru::raw
