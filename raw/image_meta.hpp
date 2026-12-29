#pragma once
// Plan 17 task 2: the portable part of reading image files (no Windows API): EXIF orientation, the TIFF/EXIF block on the
// allow-list, and an ICC matrix/TRC (or Gray) profile to ACES2065-1.
#include "engine/code_value.hpp"
#include "raw/image_exif_find.hpp"
#include "raw/raw_decode.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace otaru::raw {

using M3 = std::array<double, 9>;   // row-major 3x3

int flip_from_orientation(int orientation);   // P17-R5: {1:0, 2:1, 3:3, 4:2, 5:4, 6:6, 7:7, 8:5}, anything else 0

// The pixels turned by a LibRaw flip, as upright(Preview) does (4 swaps the axes, then 2 mirrors the rows, 1 the columns).
template <class T>
std::vector<T> flip_pixels(const std::vector<T>& src, int w, int h, int channels, int flip) {
    if ((flip & 7) == 0) return src;
    const int dw = (flip & 4) ? h : w, dh = (flip & 4) ? w : h;
    std::vector<T> d(src.size());
    for (int row = 0; row < dh; ++row)
        for (int col = 0; col < dw; ++col) {
            int r = row, c = col;
            if (flip & 4) std::swap(r, c);
            if (flip & 2) r = h - 1 - r;
            if (flip & 1) c = w - 1 - c;
            for (int k = 0; k < channels; ++k)
                d[(size_t(row) * dw + col) * channels + k] = src[(size_t(r) * w + c) * channels + k];
        }
    return d;
}

size_t type_size(int type);                  // bytes per value of a TIFF type (moved from raw_decode.cpp, unchanged)
bool exif_allowed(bool ifd0, uint16_t id);   // the kCopy allow-list (moved here, unchanged)
// P30-R10: the two serial numbers that are read into `held`, not `tags` (!ifd0 && (id == 0xA431 || id == 0xA435)); the GPS IFD's entries are `held` too.
bool held_tag(bool ifd0, uint16_t id);
void sort_by_allow_list(ExifTags& tags);     // moved here, unchanged

struct ExifBlock {                           // P17-R8
    ExifTags tags;                           // allow-listed, kCopy order, first occurrence, values <= 4096 bytes
    ExifTags held;                           // P30-R10: the GPS IFD's entries (gps true) and EXIF 0xA431 / 0xA435, in the order read, first occurrence, <= 4096 bytes
    int orientation = 0;                     // IFD0 0x0112; 0: none
    uint16_t colour_space = 0;               // EXIF 0xA001; 0: none
    bool interop_r03 = false;                // Interop IFD (0xA005) index 0x0001 == "R03"
};
// A TIFF/EXIF block starting at its "II*\0" / "MM\0*" header. Never throws: a fault keeps what was read before it; IFD loops
// are cut (offsets seen); out-of-range offsets skipped. Only IFD0, the EXIF IFD, the Interop IFD and (for `held`) the GPS IFD are read (never IFD1).
ExifBlock parse_exif(std::span<const uint8_t> tiff);
ExifBlock parse_exif_from(const detail::ByteSource& tiff);   // the same through positioned, bounded reads (a TIFF file: never read whole)

struct InputTransform : PictureTransform {   // P17-R3, R4, R6 (lut: code -> linear, 2^bits entries per channel; to_aces: linear RGB ->
                                            // ACES2065-1; both in the base since plan 17d)
    int bits = 8;                           // 8 or 16
    std::array<double, 2> white_xy{};       // the file's own white: LinearImage::as_shot_xy
};
// icc empty: Adobe RGB (1998) when colour_space == 2 or interop_r03, else sRGB. std::invalid_argument
// "unsupported colour profile: CMYK" | "...: LUT-based" | "...: Lab" | "...: malformed" otherwise refused.
// RGB matrix/TRC: to_aces = XYZ_to_AP0 . CAT02(file white -> ACES white) . A . C, C the colorant columns (PCS D50), A = inv(chad),
// else Bradford(D50 -> wtpt), else identity; the file white = A . D50. Gray (kTRC): R = G = B, to_aces identity.
InputTransform input_transform(std::span<const uint8_t> icc, int bits, uint16_t colour_space, bool interop_r03);
// The tables through neutral::light: the camera's tone curve undone, so the picture is light as a RAW's. false, nothing changed: every curve
// is linear (the file says it holds light already).
bool undo_tone(PictureTransform& t);
std::vector<float> to_aces(std::span<const uint16_t> codes, const InputTransform& t);   // codes w*h*3 -> floats w*h*3
// Plan 17d (P17d-R4, R5): the floats of pixels [first, first + count) of a picture's codes (all its pixels, 3 codes each) into out
// (count * 3), on `threads` threads (0: every core): picture_value of each sample. to_aces is this over every pixel, one thread.
// T uint8_t or uint16_t.
template <class T>
void to_aces_into(std::span<const T> codes, const PictureTransform& t, size_t first, size_t count, float* out, int threads = 0);

// The constants (colour-science 0.4.7): MATRIX_XYZ_TO_AP0, CAT_CAT02, the ACES white (0.32168, 0.33767), Bradford
extern const M3 kXyzToAp0, kCat02, kBradford;

}  // namespace otaru::raw
