#pragma once
// A JPEG read row by row with libjpeg-turbo, from memory or from its file (macOS, Linux): raw_pictures_posix.cpp (previews) and
// image_frame_mac.cpp (the whole picture). As WIC, which is libjpeg too, it takes a file cut in its pixels (gray from there on) and
// refuses one cut in its headers.
#include "raw/image_exif_find.hpp"

#include <cstdio>   // jpeglib.h needs FILE

#include <jpeglib.h>

#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace otaru::raw {

class JpegIn {
public:
    JpegIn(const std::filesystem::path& file, const void* data, size_t n);   // data nullptr: the file itself. Reads the headers; RawError.
    JpegIn(const JpegIn&) = delete;
    JpegIn& operator=(const JpegIn&) = delete;

    uint32_t width() const { return s_.c.image_width; }
    uint32_t height() const { return s_.c.image_height; }
    bool cmyk() const { return s_.c.num_components == 4; }
    detail::ByteVec icc();   // the APP2 profile; empty: none

    // Rows of (width / denom, rounded up) x (height / denom, rounded up) pixels in `space` (JCS_RGB, JCS_EXT_BGRA); denom 1, 2, 4 or 8
    void start(J_COLOR_SPACE space, int denom = 1);
    void next_row(uint8_t* row);

private:
    struct State {
        jpeg_decompress_struct c{};
        jpeg_error_mgr errors{};
        jpeg_progress_mgr progress{};
        jmp_buf back;
        char text[JMSG_LENGTH_MAX] = "";
        std::FILE* in = nullptr;
        ~State() {
            jpeg_destroy_decompress(&c);
            if (in) std::fclose(in);
        }
    };
    template <class F>
    void guarded(F fn);
    std::filesystem::path file_;
    bool memory_;
    State s_;
};

}  // namespace otaru::raw
