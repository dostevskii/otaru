#pragma once
#include "export/icc.hpp"
#include "raw/raw_decode.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace otaru {

enum class ImageFormat { Jpeg, Tiff, Png };   // plan 30 task 1: the export dialog's formats

// rgb: H*W*3 float, encoded in `space` (sRGB by default). Each value is clipped to 0..1 (NaN -> 0) and rounded to the
// nearest code.
// Both writers throw std::runtime_error if `path` already exists (it is left untouched) or the write fails (also an
// unreadable profile, export_icc), and std::invalid_argument for a bad size / quality. The file is written to
// "<path>.otaru-tmp" and renamed without replacing, so a failed write never leaves a partial file.
// EXIF written: every tag of `exif` except the never-written ids of write_image (types ASCII, SHORT, LONG, RATIONAL, SRATIONAL, and BYTE
// for GPS entries; others are skipped), plus
// Orientation 1, Software "OTARU", DateTime (now, local), PixelXDimension / PixelYDimension. No EXIF ColorSpace (WIC
// drops it when an ICC profile is present). The profile export_icc(space, icc_dir) is embedded (sRGB: the generated
// icc_srgb_v2, icc_dir unused). The defaults keep every call of before P10-R23.
// COM: as write_png8 (see png.hpp).
void write_jpeg8(const std::filesystem::path& path, std::span<const float> rgb, int width, int height,
                 int quality /* 1..100 */, const raw::ExifTags& exif, ExportSpace space = ExportSpace::sRGB,
                 const std::filesystem::path& icc_dir = {},   // 4:4:4; ProPhotoRGB: std::invalid_argument, nothing written
                 int dpi = 0);   // dpi > 0: JFIF density (dots per inch); 0: the encoder's default, as before plan 15b task 2
void write_tiff16(const std::filesystem::path& path, std::span<const float> rgb, int width, int height,
                  const raw::ExifTags& exif, ExportSpace space = ExportSpace::sRGB,
                  const std::filesystem::path& icc_dir = {},   // 48bpp RGB, uncompressed
                  int dpi = 0);   // dpi > 0: XResolution / YResolution, ResolutionUnit inch; 0: the encoder's default

struct WriteSpec {
    ImageFormat format = ImageFormat::Jpeg;
    int bits = 8;                          // Tiff, Png: 8 | 16; Jpeg: 8
    int quality = 95;                      // Jpeg: 1..100
    ExportSpace space = ExportSpace::sRGB;
    std::filesystem::path icc_dir;         // export_icc's
    int dpi = 0;                           // > 0: SetResolution
    const raw::ExifTags* exif = nullptr;   // Jpeg, Tiff: the EXIF block (+ OTARU's four); nullptr: none. Png: ignored
    std::string xmp;                       // a packet (<= kXmpMax); empty: none. Jpeg APP1, Png iTXt, Tiff tag 700 (P30-R11)
};
// P30-R7, R11: every export format. 8-bit codes round to nearest (clip01 * 255 + 0.5), 16-bit as write_tiff16. std::invalid_argument: bad
// size, quality, bits, ProPhoto RGB with 8 bits, an xmp over kXmpMax; std::runtime_error: path exists (left untouched) or the write failed
// (no file left). Tags of `exif`: the same list as write_jpeg8's, but Artist, Copyright and the two serial numbers are written when the caller
// passes them (what to pass is the caller's decision, plan 30 task 3); GPS IFD entries (`gps` true) go to the GPS IFD; GPSInfo (the IFD0
// pointer), ImageUniqueID, CameraOwnerName and MakerNote are never written.
void write_image(const std::filesystem::path& path, std::span<const float> rgb, int width, int height, const WriteSpec& spec);

namespace wic {

enum class Container { Png, Jpeg, Tiff };
struct Options {
    Container container = Container::Png;
    int quality = 95;                           // JPEG, 1..100
    const std::vector<uint8_t>* icc = nullptr;  // embedded when set
    const raw::ExifTags* exif = nullptr;        // written when set (Jpeg, Tiff)
    int dpi = 0;                                // > 0: IWICBitmapFrameEncode::SetResolution(dpi, dpi); 0: not called
    int bits = 8;                               // Png, Tiff: 8 (24bpp BGR) or 16 (48bpp RGB); Jpeg ignores it
    const std::string* xmp = nullptr;           // a packet, written when set and not empty: Tiff tag 700; Jpeg, Png spliced in afterwards
};
// Throws std::runtime_error naming the file if it exists.
void require_absent(const std::filesystem::path& path);
// Shared WIC writer. pixels: 24bpp BGR (Jpeg; Tiff, Png with bits 8) or 48bpp RGB (Tiff, Png with bits 16), tightly packed. Temp file + rename without
// replacing; initialises COM for the call. Error messages start with "PNG write failed", "JPEG ..." or "TIFF ...".
// std::invalid_argument (nothing written): `bytes` is not width * height * 3 (24bpp, or Jpeg) or * 6 (bits 16, Tiff / Png), or the xmp is over kXmpMax.
void write_file(const std::filesystem::path& path, const void* pixels, size_t bytes, int width, int height,
                const Options& options);

// Tests only (P30-R11): the next XMP splice throws half way (once). The files of that write are all gone afterwards.
void splice_fail_for_test();
// Tests only (P30-R11): one metadata query of a written file read back through WIC. Text: strings as they are, integers decimal, RATIONAL
// "n/d", vectors joined with ","; a container (rdf:Alt / Bag / Seq, VT_UNKNOWN) gives its first item. nullopt: the query is not there.
std::optional<std::wstring> read_text(const std::filesystem::path& file, std::wstring_view query);
std::vector<std::wstring> read_list(const std::filesystem::path& file, std::wstring_view query);   // a Bag / Seq's items, in order
std::vector<uint8_t> read_icc(const std::filesystem::path& file);                                   // the first colour context's bytes

}  // namespace wic
}  // namespace otaru
