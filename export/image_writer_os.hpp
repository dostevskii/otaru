#pragma once
// What image_writer.cpp leaves to the system: image_writer_win.cpp (WIC); image_writer_posix.cpp (libjpeg-turbo, zlib, a TIFF by hand) with
// place_file_mac.cpp. The three functions of wic:: for the tests (read_text, read_list, read_icc): image_writer_win.cpp, image_read_posix.cpp
#include "export/image_writer.hpp"

namespace otaru::wic {

// `bytes` bytes of the tag's value at `off`, in the value's own byte order
uint32_t exif_uint(const raw::ExifTag& t, size_t off, size_t bytes);
// The tags a file gets, in order: those of `tags` that may be written (types 2, 3, 4, 5, 10, and 1 for GPS; raw holds the whole value; an
// ASCII ends at its first 0), then the five OTARU writes itself, which replace any of the same id.
raw::ExifTags exif_to_write(const raw::ExifTags& tags, int width, int height);

// A new file `file` with the picture, its profile, EXIF, dpi and a TIFF's XMP (a JPEG's and a PNG's is spliced in after). `label`: "PNG", "JPEG"
// or "TIFF". std::runtime_error "<label> write failed: ..."; what was written stays for the caller to remove.
void encode_file(const std::filesystem::path& file, const void* pixels, size_t bytes, int width, int height, const Options& o, const char* label);
// The file renamed, on the disk when this returns; a file already at `to` is never replaced (std::runtime_error)
void move_into_place(const std::filesystem::path& from, const std::filesystem::path& to, const char* label);

}  // namespace otaru::wic
