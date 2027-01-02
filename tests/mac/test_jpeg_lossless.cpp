// raw/jpeg_read.hpp: a lossless JPEG is never reduced by libjpeg, so start() refuses it instead of letting next_row write a longer row than its
// caller holds; an ordinary one is reduced.
#include "check.hpp"
#include "raw/jpeg_read.hpp"

#include <cstdlib>
#include <stdexcept>
#include <vector>

using namespace otaru::raw;

static std::vector<uint8_t> jpeg_of(bool lossless) {
    jpeg_compress_struct c{};
    jpeg_error_mgr errors{};
    c.err = jpeg_std_error(&errors);
    jpeg_create_compress(&c);
    unsigned char* mem = nullptr;
    unsigned long n = 0;
    jpeg_mem_dest(&c, &mem, &n);
    c.image_width = 101, c.image_height = 37, c.input_components = 3, c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    if (lossless) jpeg_enable_lossless(&c, 1, 0);
    jpeg_start_compress(&c, TRUE);
    std::vector<uint8_t> row(101 * 3, 128);
    JSAMPROW p = row.data();
    while (c.next_scanline < c.image_height) jpeg_write_scanlines(&c, &p, 1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    std::vector<uint8_t> out(mem, mem + n);
    std::free(mem);
    return out;
}

int main() {
    for (const bool lossless : {false, true}) {
        const std::vector<uint8_t> file = jpeg_of(lossless);
        JpegIn in("made.jpg", file.data(), file.size());
        CHECK(in.width() == 101 && in.height() == 37);
        bool refused = false;
        try {
            in.start(JCS_EXT_BGRA, 2);
            std::vector<uint8_t> row(51 * 4 + 1, 77);
            for (int y = 0; y < 19; ++y) in.next_row(row.data());
            CHECK(row.back() == 77);
        } catch (const std::runtime_error&) { refused = true; }
        CHECK(refused == lossless);
    }
    return check_result();
}
