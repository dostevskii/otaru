#pragma once
// Plan 17 task 3 (P17-R2..R10): JPEG, TIFF, PNG and HEIC through WIC. Windows only (raw/image_meta has the portable part).
#include "raw/image_meta.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace otaru::raw {

struct ImageCodes {
    int width = 0, height = 0;    // upright
    int bits = 8;                 // 8 or 16 (P17-R4)
    std::vector<uint16_t> rgb;    // width * height * 3, upright; the file's own codes (0..255 when bits is 8)
    std::vector<uint8_t> rgb8;    // plan 17d: decode_image's 8-bit codes as they are (rgb empty then); decode_image_codes never fills it
    std::vector<uint8_t> icc;     // the embedded profile; empty: none
    ExifBlock exif;               // P17-R8
    int flip = 0;                 // the turn applied: flip_from_orientation(exif.orientation); HEIC 0 (P17-R5)
};
// RawError (file name first) for every refusal of P17-R3 (CMYK, a file that is not its extension's format), R4 (floating point,
// over 200 MP) and R10 (no HEIC decoder).
ImageCodes decode_image_codes(const std::filesystem::path& file);
// The codes and their transform to ACES2065-1 (P17-R3; plan 17d, P17d-R6): codes8 (8-bit) or codes (16-bit) and picture, rgb empty;
// as_shot_xy = the profile's white; exif.tags. RawError for a profile that is refused. linear_from_codes copies the codes (otaru-cli --codes: the file's
// colours alone, for the oracle),
// decode_image moves them (an 8-bit file's straight from WIC as uint8: 3 bytes a pixel, 6 for 16-bit, never floats).
LinearImage linear_from_codes(const std::filesystem::path& file, const ImageCodes& codes);
// decode_image also undoes the camera's tone curve (neutral::light in the transform's tables, toned set), so a film takes the picture as it
// takes a RAW. A profile whose curves are linear says the file is light already: left alone, toned empty.
LinearImage decode_image(const std::filesystem::path& file);
RawHeader read_image_header(const std::filesystem::path& file);     // frame size turned by flip, flip, sample_bytes, EXIF; no pixels decoded
// Plan 29 task 1: decode_image's as_shot_xy (the profile's white) with no pixels decoded; RawError as decode_image for a refused profile.
std::array<double, 2> read_image_white(const std::filesystem::path& file);
Preview read_image_preview(const std::filesystem::path& file);      // P17-R9: JPEG only (else RawError "no preview"), long side <= 2048, not turned, flip set
Preview read_image_thumbnail(const std::filesystem::path& file, int long_side, bool portrait_wide = false);   // P17-R9: reduced, upright, flip 0
// The RawError text for a failed WIC call: 0x88982F50 (WINCODEC_ERR_COMPONENTNOTFOUND) and MF_E_TOPO_CODEC_NOT_FOUND on a .heic/.heif
// give P17-R10's sentence, anything else "<file>: <what> (HRESULT 0x%08lX)".
std::string hr_message(const std::filesystem::path& file, const char* what, long hr);

}  // namespace otaru::raw
