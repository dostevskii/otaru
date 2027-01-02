#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/code_value.hpp"
#include "engine/lens.hpp"

namespace otaru::raw {

struct RawError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// width/height already account for the EXIF rotation (flip & 4 swaps them).
struct RawInfo {
    std::string make, model;
    int width = 0, height = 0;
    int flip = 0;
    // plan 15c task 3 (P15c-R6): the shape the camera cut, long : short (>= 1), from LibRaw's sizes.raw_aspect (a value of 99 or more
    // is the ratio times 1000), else raw_inset_crops[0]'s cwidth : cheight; 0: neither is set
    double as_shot_aspect = 0;
    // plan 17d (P17d-R7): the bytes one channel sample takes when held: 2 for a RAW's codes and a 16-bit picture, 1 for an 8-bit picture
    int sample_bytes = 2;
    bool xtrans = false;   // plan 31 task 3: Fujifilm's 6 x 6 pattern (LibRaw's filters 9), whose demosaic takes many times a Bayer one's time
};

// One TIFF/EXIF entry copied verbatim from the file.
struct ExifTag {
    bool ifd0 = false;          // true: IFD0, false: EXIF IFD
    uint16_t id = 0, type = 0;  // TIFF type: 2 ASCII, 3 SHORT, 4 LONG, 5 RATIONAL, 10 SRATIONAL ...
    uint32_t count = 0;
    std::vector<uint8_t> raw;   // value bytes in the file's byte order
    bool little_endian = true;
    bool gps = false;           // P30-R10: an entry of the GPS IFD (ifd0 false then)
};
// Allow-listed tags only (date, camera, lens, exposure), in list order, first occurrence each.
// Serial numbers, owner, copyright, GPS and MakerNote are never captured here (P30-R10: the two serial numbers and the GPS IFD go to
// LinearImage::held, a list of their own that only an export reads).
using ExifTags = std::vector<ExifTag>;

// Interleaved RGB, ACES2065-1 linear (plan 17c, P17c-R3; plan 17d, P17d-R3).
struct LinearImage {
    int width = 0, height = 0;
    // Exactly one of codes8, codes and rgb holds width*height*3 values, interleaved RGB, ACES2065-1 linear through `picture` or code_value.
    std::vector<uint16_t> codes;         // a RAW (picture null: code_value), or a 16-bit picture file's own codes (through picture)
    std::vector<uint8_t> codes8;         // an 8-bit picture file's own codes (through picture), plan 17d
    std::vector<float> rgb;              // floats: a reduced picture (app::reduce_aces) or a test's; no decode gives them (plan 17d)
    std::shared_ptr<const PictureTransform> picture;   // set for a picture file's codes, null otherwise
    std::optional<std::array<double, 9>> toned;   // set: the light is neutral::light of a finished picture's values, and this is its file's linear RGB ->
                                                  // ACES2065-1 (row-major); film None undoes both, so it shows the file as it is
    std::array<double, 2> as_shot_xy{};  // CIE xy of the light the as-shot decode renders neutral
    ExifTags exif;                       // captured during the same open as the decode
    ExifTags held;                       // P30-R10: GPS IFD entries (gps true) and 0xA431 / 0xA435, first occurrence, <= 4096 bytes; only an export reads them
    std::shared_ptr<const LensProfile> lens;   // plan 20: the file's own profile (decode_as_shot); null: none. reduce_aces keeps it.
    int flip = 0;                        // the turn already applied, as RawInfo::flip (the date stamp follows how the camera was held)
    size_t pixel_bytes() const { return codes.size() * sizeof(uint16_t) + codes8.size() + rgb.size() * sizeof(float); }
};
// fn(Samples<float>) of rgb, fn(Samples<uint16_t>{codes, picture.get()}), or fn(Samples<uint8_t>{codes8, picture.get()}) - whichever holds
// the pixels (plan 17d)
template <class Fn>
decltype(auto) with_samples(const LinearImage& img, Fn&& fn) {
    if (!img.codes8.empty()) return fn(Samples<uint8_t>{std::span<const uint8_t>(img.codes8), img.picture.get()});
    if (!img.codes.empty()) return fn(Samples<uint16_t>{std::span<const uint16_t>(img.codes), img.picture.get()});
    return fn(Samples<float>{std::span<const float>(img.rgb), nullptr});
}
// rgb, code_value of every RAW code, or to_aces_into of every picture code (every core): the floats decode_as_shot gave up to plan 17c,
// bit for bit (P17c-R7, P17d-R6)
std::vector<float> aces_floats(const LinearImage& img);

// A decoded JPEG. read_preview: the largest embedded JPEG, NOT turned (flip = the RAW's). read_thumbnail: reduced and
// turned upright (flip 0). read_jpeg: the file as it is (flip 0).
struct Preview {
    int width = 0, height = 0;
    int flip = 0;               // LibRaw flip, 0-7: 3 = 180 deg, 5 = 90 deg counter-clockwise, 6 = 90 deg clockwise;
                                // 1, 2, 4 and 7 are mirrored (bit 4 swaps the axes, 2 mirrors the rows, 1 the columns)
    std::vector<uint8_t> bgra;  // width*height*4, B,G,R,A; A = 255; sRGB-encoded
    int jpeg_width = 0, jpeg_height = 0;  // the decoded JPEG's own size, before any reduction or turn
};

// A Preview turned upright by its flip (flip 0 after), as LibRaw's flip_index (plan 15c task 3: public, the loader turns the
// embedded JPEG before the geometry).
Preview upright(Preview p);

std::string libraw_version();
// LinearImage::as_shot_xy from LibRaw's colour data, never NaN: cam_xyz (XYZ -> camera; all zero when LibRaw's table has
// no matrix for the camera, e.g. an iPhone DNG), mul (the multipliers the decode applies: cam_mul, or after LibRaw's
// auto white balance its pre_mul), rgb_cam (camera -> linear sRGB, what the decode uses), daylight (the multipliers that
// render D65 neutral: pre_mul before processing) and dng (dng_version != 0).
// The decode's own matrix first: for a DNG (its own ColorMatrix is in rgb_cam alone) xy of
// sRGB->XYZ * rgb_cam * (daylight / mul), for any other file (rgb_cam made from cam_xyz) of inv(cam_xyz) * (1 / mul);
// the other when that one gives none; without either (or without positive multipliers), D65, the decode's own white.
// A result counts only with x, y > 0 and x + y < 1.
std::array<double, 2> as_shot_xy(const float cam_xyz[4][3], const float mul[4], const float rgb_cam[3][4], const float daylight[4],
                                 bool dng);
RawInfo read_info(const std::filesystem::path& file);    // LibRaw open_file: reads the headers, not the whole file
LinearImage decode_as_shot(const std::filesystem::path& file);
// Plan 17b review (I1), tests only: when set, decode_as_shot (a RAW) calls it once LibRaw's 16-bit codes are in the output
// buffer, just before LibRaw is freed; the codes are the output, nothing widens them here. raw_data_held: LibRaw's unpacked raw data
// (rawdata.raw_alloc, 2 bytes a pixel) is still allocated there; it must not be. Not thread-safe; nullptr: not called.
inline void (*decode_widen_hook_for_test)(bool raw_data_held) = nullptr;
// Tests only (P30-R10): LibRaw's EXIF callback on one entry (tag as LibRaw gives it: 0x50002 for the GPS IFD's id 2, (1 << 20) | id for IFD0, the
// plain id for the EXIF IFD), the value being `value`'s bytes; what it put in the two lists a decode fills (LinearImage::exif and ::held).
struct CapturedEntry {
    ExifTags exif, held;
};
CapturedEntry exif_entry_for_test(int tag, int type, int count, std::span<const uint8_t> value, bool little_endian);
// The headers and the allow-listed EXIF of a RAW (what read_info and decode_as_shot's exif hold), without unpack or decode;
// RawError as read_info (plan 14c task 5, P14c-R10).
struct RawHeader {
    RawInfo info;
    ExifTags exif;
};
RawHeader read_header(const std::filesystem::path& file);
// Plan 29 task 1: decode_as_shot's as_shot_xy from the headers alone (LibRaw open_file, no unpack; a picture: read_image_white), for a photo
// that is not open (a paste of one white-balance row). The same value for a RAW with camera multipliers; RawError as read_info.
std::array<double, 2> read_as_shot_xy(const std::filesystem::path& file);
Preview read_preview(const std::filesystem::path& file);  // the largest JPEG; RawError when there is no JPEG thumbnail. When the JPEG is
                                                          // there but cannot be decoded: LibRaw's half-size decode, flip 0 (fix round 1)
// Plan 22d (F1): an embedded JPEG covers the camera's crop (LibRaw's raw_inset_crops[0] less the margins: left, top, cw x ch of the
// frame_w x frame_h frame, all before the flip), not the whole frame. jpeg_place gives the jw x jh JPEG's place on a picture of the frame's
// shape: w = round(jw frame_w / cw), h = round(jh frame_h / ch), the JPEG's top left at x = round(left jw / cw), y = round(top jh / ch).
// w 0 (as today: the JPEG stretched over the frame) when the crop is missing (cw or ch <= 0, 0xffff), leaves the frame, is the whole
// frame, or its shape is not the JPEG's within 0.5 %.
struct JpegPlace {
    int w = 0, h = 0, x = 0, y = 0;
    friend bool operator==(const JpegPlace&, const JpegPlace&) = default;
};
JpegPlace jpeg_place(int frame_w, int frame_h, int left, int top, int cw, int ch, int jw, int jh);
// The margins of a w x h B,G,R,A picture whose jw x jh JPEG stands at (pl.x, pl.y) filled with its edge pixels (rows: the JPEG's first
// and last; columns: each row's first and last JPEG pixel)
void fill_margins(std::vector<uint8_t>& bgra, const JpegPlace& pl, int jw, int jh);

// The smallest embedded JPEG whose long side is at least long_side and whose shape is the RAW's (aspect within 0.3 %),
// else the largest, decoded with its long side reduced to at most long_side (the WIC JPEG decoder's DCT scaling; when
// that is still larger, IWICBitmapScaler HighQualityCubic to exactly round(side * long_side / long side)), then turned
// upright by the RAW's flip; flip = 0. If that smaller JPEG cannot be decoded, the largest is used. RawError (as
// read_preview) when there is no JPEG thumbnail. read_preview and read_thumbnail refuse (RawError "JPEG too large") a
// JPEG whose real size is over 200 MP or whose long side is over twice the RAW's, before decoding any pixels.
// Plan 17 task 1 (P17-R9): when there is no usable JPEG (none, thumb_needs_raw, or both fail to decode) the thumbnail is made
// from LibRaw's half-size decode (sRGB, 8 bit, the camera's white balance) reduced to the same long side, flip 0; RawError
// only when that decode fails too.
// portrait_wide: an upright portrait gets portrait_long_side(..., long_side) instead: long_side px wide, not high.
Preview read_thumbnail(const std::filesystem::path& file, int long_side, bool portrait_wide = false);
// The long side of a w x h (upright) picture whose width is to be `side`: side for a landscape or square one, side * h / w for a portrait,
// at most 2.5 * side (the masonry's narrowest cell, theme::kMasonryNarrow).
int portrait_long_side(int w, int h, int side);
// Plan 17d task 1 (public for its tests): LibRaw's half-size decode (P17-R9): sRGB 8 bit with the camera's white balance, flip 0;
// long_side > 0 reduces it to that long side (HighQualityCubic, never enlarged), 0 keeps it. What read_thumbnail and read_preview
// fall back to. RawError when it fails.
Preview decode_half(const std::filesystem::path& file, int long_side);
// Plan 17d, tests only: when set, decode_half calls it at each stage ("unpacked", "processed", "copied", "freed" (task 5), "done").
// Not thread-safe; nullptr: not called.
inline void (*decode_half_hook_for_test)(const char* stage) = nullptr;

// True when the chosen embedded JPEG is too small for a thumbnail of long side n: jpeg_long < min(n, 512) / 2 (a real number);
// jpeg_long < 0 (no JPEG) too.
bool thumb_needs_raw(int jpeg_long, int n);
// The file as it is, flip 0; RawError when it cannot be read or is over 200 MP. Its own EXIF orientation is not applied.
Preview read_jpeg(const std::filesystem::path& file);

// Plan 17 task 3 (P17-R2): the extension decides the way. True for .jpg .jpeg .tif .tiff .png .heic .heif (any case): read_info,
// read_header, read_preview, read_thumbnail and decode_as_shot then go through WIC (raw/image_decode.hpp), not LibRaw.
bool is_image_file(const std::filesystem::path& file);

// A decompression bomb is refused before any pixels are read: at most this many pixels, in a RAW's JPEG and in an image file (P17-R4).
constexpr uint64_t kMaxJpegPixels = 200'000'000;

// An image file (WIC decoder from the file name) reduced as read_thumbnail reduces a JPEG: long_side > 0 reduces the frame (the
// decoder's DCT scaling when it has one, then HighQualityCubic), 0 keeps its size; BGRA, NOT turned, flip 0. image_decode.cpp
// has refused what it must (container, CMYK, float, over 200 MP) before it calls this.
Preview decode_image_reduced(const std::filesystem::path& file, int long_side);

// Holds this thread's COM apartment (COINIT_APARTMENTTHREADED) for its lifetime (F24): one at the start of a worker
// thread makes the per-call COM set-up of the JPEG decode and wic::write_file cheap. Does nothing when the thread
// already has COM in another mode.
struct ComApartment {
    ComApartment();
    ~ComApartment();
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

private:
    [[maybe_unused]] bool owned_ = false;   // Windows only
};

}  // namespace otaru::raw
