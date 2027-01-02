#pragma once
// What image_decode.cpp leaves to the system: a file read by position, and a picture file's first frame.
// image_frame_win.cpp: WIC; image_frame_mac.cpp: libjpeg-turbo (JPEG) and ImageIO (PNG, TIFF, HEIC)
#include "engine/paths.hpp"
#include "raw/image_exif_find.hpp"
#include "raw/raw_decode.hpp"

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace otaru::raw {

[[noreturn]] inline void fail(const std::filesystem::path& file, const std::string& what) { throw RawError(utf8_of(file.native()) + ": " + what); }

inline std::string lower_ext(const std::filesystem::path& file) {
    std::string e = utf8_of(file.extension().native());
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

// The file read with positioned, bounded reads. A short read or a failed one (a card pulled, a file that shrank) is a RawError, as is an
// empty file. Every read counts in detail::g_file_bytes_read.
std::unique_ptr<detail::ByteSource> open_source(const std::filesystem::path& file);

struct SystemFrame;
struct Frame {
    std::shared_ptr<SystemFrame> system;
    uint32_t width = 0, height = 0;   // a HEIC's are upright (irot, imir), any other's as stored
    int bits = 8;                     // per channel for the decode, 8 or 16
};
// The first frame (HEIC: the primary image), refused when the file is not its extension's format, over 200 MP (before any pixel is
// read), CMYK or floating point.
void open_frame(const std::filesystem::path& file, Frame& f);
std::vector<uint8_t> frame_icc(const Frame& f);   // the embedded profile's bytes; empty: none
// The file's own codes, width * height * 3, never colour converted; alpha dropped. One of the two is filled: rgb8 (bits 8; rgb for a
// 16-bit gray on Windows too) or rgb (bits 16).
void frame_codes(const std::filesystem::path& file, const Frame& f, std::vector<uint8_t>& rgb8, std::vector<uint16_t>& rgb);

}  // namespace otaru::raw
