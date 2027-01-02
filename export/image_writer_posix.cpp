// JPEG through libjpeg-turbo, PNG through zlib, TIFF by hand (macOS, Linux): the same kinds of file WIC writes on Windows
#include "export/image_writer_os.hpp"

#include <cstdio>   // jpeglib.h needs FILE

#include <jpeglib.h>
#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace otaru::wic {
namespace {

[[noreturn]] void fail(const char* label, const std::string& what) { throw std::runtime_error(std::string(label) + " write failed: " + what); }

struct Out {   // a new file; every failed write throws
    const char* label;
    std::FILE* f;
    Out(const fs::path& file, const char* l) : label(l), f(std::fopen(file.c_str(), "wbx")) {
        if (!f) fail(label, std::string("open output file: ") + std::strerror(errno));
    }
    ~Out() {
        if (f) std::fclose(f);
    }
    Out(const Out&) = delete;
    Out& operator=(const Out&) = delete;
    void put(const void* p, size_t n) {
        if (std::fwrite(p, 1, n, f) != n) fail(label, std::strerror(errno));
    }
    void put(const std::string& s) { put(s.data(), s.size()); }
    void close() {
        if (std::fclose(std::exchange(f, nullptr)) != 0) fail(label, std::strerror(errno));
    }
};

// ---- IFDs, little endian -----------------------------------------------------------------------------------------------------------

std::string le(uint32_t v, int bytes) {
    std::string s;
    for (int i = 0; i < bytes; ++i) s += char(uint8_t(v >> (8 * i)));
    return s;
}
struct Entry {
    uint16_t type;
    uint32_t count;
    std::string value;
};
using Ifd = std::map<uint16_t, Entry>;   // in the order TIFF asks for; a later tag replaces an earlier one
Entry shorts(std::initializer_list<uint32_t> v) {
    std::string s;
    for (uint32_t x : v) s += le(x, 2);
    return {3, uint32_t(v.size()), s};
}
Entry long1(uint32_t v) { return {4, 1, le(v, 4)}; }
Entry bytes_of(uint16_t type, const void* p, size_t n) { return {type, uint32_t(n), std::string(static_cast<const char*>(p), n)}; }

size_t size_of(const Ifd& ifd) {
    size_t n = 2 + 12 * ifd.size() + 4;
    for (const auto& [id, e] : ifd) n += e.value.size() > 4 ? (e.value.size() + 1) & ~size_t(1) : 0;
    return n;
}
// The IFD as it stands at `at` of its block, its long values right after it, no next IFD
std::string bytes_at(const Ifd& ifd, size_t at) {
    std::string head = le(uint32_t(ifd.size()), 2), tail;
    at += 2 + 12 * ifd.size() + 4;
    for (const auto& [id, e] : ifd) {
        head += le(id, 2) + le(e.type, 2) + le(e.count, 4);
        if (e.value.size() <= 4) {
            head += e.value + std::string(4 - e.value.size(), '\0');
        } else {
            head += le(uint32_t(at + tail.size()), 4);
            tail += e.value;
            if (tail.size() & 1) tail += '\0';
        }
    }
    return head + le(0, 4) + tail;
}

struct Meta {
    Ifd ifd0, exif, gps;
    // "II*\0", IFD0, the EXIF IFD, the GPS IFD
    std::string block() {
        const auto lay = [&] {
            size_t at = 8 + size_of(ifd0);
            if (!exif.empty()) ifd0[0x8769] = long1(uint32_t(at)), at += size_of(exif);
            if (!gps.empty()) ifd0[0x8825] = long1(uint32_t(at));
        };
        lay(), lay();   // the first adds the two pointers, the second knows their room
        std::string s = "II" + le(42, 2) + le(8, 4);
        for (const Ifd* i : {&ifd0, &exif, &gps})
            if (!i->empty()) s += bytes_at(*i, s.size());
        return s;
    }
};
Meta meta_of(const raw::ExifTags& tags, int width, int height) {
    Meta m;
    for (const raw::ExifTag& t : exif_to_write(tags, width, height)) {
        const int unit = t.type == 3 ? 2 : t.type == 4 || t.type == 5 || t.type == 10 ? 4 : 1;
        const size_t units = size_t(t.count) * (t.type == 5 || t.type == 10 ? 2 : 1);
        Entry e{t.type, t.count, {}};
        for (size_t i = 0; i < units; ++i) e.value += le(exif_uint(t, i * size_t(unit), size_t(unit)), unit);
        (t.gps ? m.gps : t.ifd0 ? m.ifd0 : m.exif)[t.id] = std::move(e);
    }
    return m;
}

// ---- JPEG: 4:4:4, the standard Huffman tables, JFIF, EXIF (APP1), profile (APP2) ----------------------------------------------------------

void write_jpeg(Out& out, const uint8_t* bgr, int width, int height, const Options& o) {
    std::string exif;
    if (o.exif) {
        exif = std::string("Exif\0", 6) + meta_of(*o.exif, width, height).block();
        if (exif.size() > 65533) fail(out.label, "the EXIF block is over 64 KB");
    }
    struct State {
        jpeg_compress_struct c{};
        jpeg_error_mgr errors{};
        jmp_buf back;
        char text[JMSG_LENGTH_MAX] = "";
        ~State() { jpeg_destroy_compress(&c); }
    } s;
    s.c.err = jpeg_std_error(&s.errors);
    s.c.client_data = &s;
    s.errors.error_exit = [](j_common_ptr c) {
        State& st = *static_cast<State*>(c->client_data);
        c->err->format_message(c, st.text);
        _longjmp(st.back, 1);
    };
    if (_setjmp(s.back)) fail(out.label, s.text);   // nothing with a destructor is made below
    jpeg_create_compress(&s.c);
    jpeg_stdio_dest(&s.c, out.f);
    s.c.image_width = JDIMENSION(width), s.c.image_height = JDIMENSION(height);
    s.c.input_components = 3, s.c.in_color_space = JCS_EXT_BGR;
    jpeg_set_defaults(&s.c);
    jpeg_set_quality(&s.c, o.quality, TRUE);
    s.c.comp_info[0].h_samp_factor = s.c.comp_info[0].v_samp_factor = 1;   // 4:4:4
    if (o.dpi > 0) s.c.density_unit = 1, s.c.X_density = s.c.Y_density = UINT16(o.dpi);
    jpeg_start_compress(&s.c, TRUE);
    if (!exif.empty()) jpeg_write_marker(&s.c, JPEG_APP0 + 1, reinterpret_cast<const JOCTET*>(exif.data()), unsigned(exif.size()));
    if (o.icc && !o.icc->empty()) jpeg_write_icc_profile(&s.c, o.icc->data(), unsigned(o.icc->size()));
    while (s.c.next_scanline < s.c.image_height) {
        JSAMPROW row = const_cast<JSAMPROW>(bgr + size_t(s.c.next_scanline) * size_t(width) * 3);
        jpeg_write_scanlines(&s.c, &row, 1);
    }
    jpeg_finish_compress(&s.c);
}

// ---- PNG -------------------------------------------------------------------------------------------------------------------------------

std::string be4(uint32_t v) { return {char(uint8_t(v >> 24)), char(uint8_t(v >> 16)), char(uint8_t(v >> 8)), char(uint8_t(v))}; }

void chunk(Out& out, const char (&type)[5], const void* data, size_t n) {
    uLong crc = crc32(0, reinterpret_cast<const Bytef*>(type), 4);
    if (n) crc = crc32(crc, static_cast<const Bytef*>(data), uInt(n));
    out.put(be4(uint32_t(n)) + type);
    out.put(data, n);
    out.put(be4(uint32_t(crc)));
}
void chunk(Out& out, const char (&type)[5], const std::string& s) { chunk(out, type, s.data(), s.size()); }

struct Packed {
    std::vector<uint8_t> bytes;   // a piece of the raw deflate stream; empty: zlib failed
    uLong sum = 0;                // the Adler-32 of the `from` bytes it holds
    size_t from = 0;
};
// The rows [y0, y1) of a picture of h rows of `row` bytes, each through the PNG filter whose bytes are the smallest (PNG's own advice): 0 as it
// is, 1 less the pixel to the left, 2 above, 3 their mean, 4 Paeth. `bpp` zeros stand before each row.
Packed pack_rows(const uint8_t* px, size_t row, int bits, int y0, int y1, int h) {
    const size_t bpp = bits == 16 ? 6 : 3;
    std::vector<uint8_t> now(bpp + row), above(bpp + row), tried(1 + row), best(1 + row), lines;
    lines.reserve((1 + row) * size_t(y1 - y0));
    for (int y = std::max(0, y0 - 1); y < y1; ++y, now.swap(above)) {
        const uint8_t* s = px + size_t(y) * row;
        uint8_t* c = now.data() + bpp;
        if (bits == 16)
            for (size_t i = 0; i < row; i += 2) c[i] = s[i + 1], c[i + 1] = s[i];   // big endian
        else
            for (size_t i = 0; i < row; i += 3) c[i] = s[i + 2], c[i + 1] = s[i + 1], c[i + 2] = s[i];
        if (y < y0) continue;   // only the row above the first
        const uint8_t *a = c - bpp, *b = above.data() + bpp, *ab = above.data();
        uint64_t least = ~uint64_t(0);
        for (int filter = 0; filter < 5; ++filter) {
            uint8_t* t = tried.data() + 1;
            tried[0] = uint8_t(filter);
            switch (filter) {
            case 0: std::memcpy(t, c, row); break;
            case 1: for (size_t i = 0; i < row; ++i) t[i] = uint8_t(c[i] - a[i]); break;
            case 2: for (size_t i = 0; i < row; ++i) t[i] = uint8_t(c[i] - b[i]); break;
            case 3: for (size_t i = 0; i < row; ++i) t[i] = uint8_t(c[i] - ((a[i] + b[i]) >> 1)); break;
            default:
                for (size_t i = 0; i < row; ++i) {
                    const int pa = std::abs(b[i] - ab[i]), pb = std::abs(a[i] - ab[i]), pc = std::abs(a[i] + b[i] - 2 * ab[i]);
                    t[i] = uint8_t(c[i] - (pa <= pb && pa <= pc ? a[i] : pb <= pc ? b[i] : ab[i]));
                }
            }
            uint64_t sum = 0;
            for (size_t i = 0; i < row; ++i) sum += uint32_t(std::abs(int8_t(t[i])));
            if (sum < least) least = sum, best.swap(tried);
        }
        lines.insert(lines.end(), best.begin(), best.end());
    }
    Packed p;
    p.from = lines.size(), p.sum = adler32(adler32(0, nullptr, 0), lines.data(), uInt(lines.size()));
    z_stream z{};
    if (deflateInit2(&z, 6, Z_DEFLATED, -15, 9, Z_RLE) != Z_OK) return p;   // a photo with grain repeats little: smaller than a search for matches, 8 times as fast
    p.bytes.resize(deflateBound(&z, uLong(lines.size())) + 16);
    z.next_in = lines.data(), z.avail_in = uInt(lines.size());
    z.next_out = p.bytes.data(), z.avail_out = uInt(p.bytes.size());
    const int r = deflate(&z, y1 == h ? Z_FINISH : Z_SYNC_FLUSH);   // a flush ends the piece on a byte, so the next can follow
    p.bytes.resize(r == (y1 == h ? Z_STREAM_END : Z_OK) && z.avail_in == 0 && z.avail_out > 0 ? p.bytes.size() - z.avail_out : 0);
    deflateEnd(&z);
    return p;
}

void write_png(Out& out, const uint8_t* px, int width, int height, const Options& o) {
    const size_t row = size_t(width) * (o.bits == 16 ? 6 : 3);
    out.put("\x89PNG\r\n\x1A\n", 8);
    chunk(out, "IHDR", be4(uint32_t(width)) + be4(uint32_t(height)) + char(o.bits) + std::string("\2\0\0\0", 4));   // RGB, not interlaced
    if (o.icc && !o.icc->empty()) {
        uLongf n = compressBound(uLong(o.icc->size()));
        std::string z(n, '\0');
        if (compress2(reinterpret_cast<Bytef*>(z.data()), &n, o.icc->data(), uLong(o.icc->size()), 9) != Z_OK) fail(out.label, "the profile");
        chunk(out, "iCCP", std::string("ICC Profile\0", 13) + z.substr(0, n));
    } else {
        chunk(out, "sRGB", std::string(1, '\0'));
        chunk(out, "gAMA", be4(45455));
    }
    if (o.dpi > 0) {
        const std::string per_metre = be4(uint32_t(std::lround(o.dpi / 0.0254)));
        chunk(out, "pHYs", per_metre + per_metre + '\1');
    }
    // one zlib stream of blocks of rows of about 1 MB, packed on all cores and written in order
    const int rows = int(std::clamp<size_t>((size_t(1) << 20) / (row + 1), 1, size_t(height)));
    const size_t cores = std::max(1u, std::thread::hardware_concurrency());
    std::deque<std::future<Packed>> work;
    uLong sum = adler32(0, nullptr, 0);
    chunk(out, "IDAT", "\x78\x9C", 2);
    for (int y = 0; y < height || !work.empty();) {
        for (; y < height && work.size() < cores; y += rows)
            work.push_back(std::async(std::launch::async, pack_rows, px, row, o.bits, y, std::min(y + rows, height), height));
        const Packed p = work.front().get();
        work.pop_front();
        if (p.bytes.empty()) fail(out.label, "zlib");
        sum = adler32_combine(sum, p.sum, z_off_t(p.from));
        chunk(out, "IDAT", p.bytes.data(), p.bytes.size());
    }
    chunk(out, "IDAT", be4(uint32_t(sum)));
    chunk(out, "IEND", nullptr, 0);
}

// ---- TIFF: little endian, uncompressed RGB in strips of about 64 KB ---------------------------------------------------------------------

void write_tiff(Out& out, const uint8_t* px, int width, int height, const Options& o) {
    const uint64_t row = uint64_t(width) * (o.bits == 16 ? 6 : 3);
    const uint32_t bits = uint32_t(o.bits), rows = uint32_t(std::clamp<uint64_t>(65536 / row, 1, uint64_t(height))), strips = (uint32_t(height) + rows - 1) / rows;
    Meta m;
    if (o.exif) m = meta_of(*o.exif, width, height);
    const uint32_t dpi = o.dpi > 0 ? uint32_t(o.dpi) : 96;
    const Entry res{5, 1, le(dpi, 4) + le(1, 4)};
    m.ifd0[256] = long1(uint32_t(width)), m.ifd0[257] = long1(uint32_t(height)), m.ifd0[258] = shorts({bits, bits, bits});
    m.ifd0[259] = shorts({1}), m.ifd0[262] = shorts({2}), m.ifd0[277] = shorts({3}), m.ifd0[278] = long1(rows), m.ifd0[284] = shorts({1});
    m.ifd0[282] = m.ifd0[283] = res, m.ifd0[296] = shorts({2});
    if (o.icc && !o.icc->empty()) m.ifd0[34675] = bytes_of(7, o.icc->data(), o.icc->size());
    if (o.xmp && !o.xmp->empty()) m.ifd0[700] = bytes_of(1, o.xmp->data(), o.xmp->size());
    Entry offsets{4, strips, std::string(size_t(strips) * 4, '\0')}, counts = offsets;
    m.ifd0[273] = offsets, m.ifd0[279] = counts;
    const size_t from = (m.block().size() + 15) & ~size_t(15);   // the pixels follow the tags, whose size is known now
    if (from + row * uint64_t(height) > 0xFFFFFFFFu) fail(out.label, "the picture is over 4 GB");
    offsets.value.clear(), counts.value.clear();
    for (uint32_t i = 0; i < strips; ++i) {
        const uint64_t at = row * rows * i;
        offsets.value += le(uint32_t(from + at), 4), counts.value += le(uint32_t(std::min<uint64_t>(row * rows, row * uint64_t(height) - at)), 4);
    }
    m.ifd0[273] = std::move(offsets), m.ifd0[279] = std::move(counts);
    std::string head = m.block();
    head.resize(from, '\0');
    out.put(head);
    if (o.bits == 16) return out.put(px, size_t(row) * size_t(height));   // the codes are little endian already
    std::vector<uint8_t> rgb(static_cast<size_t>(row));
    for (int y = 0; y < height; ++y) {
        const uint8_t* s = px + size_t(y) * size_t(row);
        for (size_t i = 0; i < rgb.size(); i += 3) rgb[i] = s[i + 2], rgb[i + 1] = s[i + 1], rgb[i + 2] = s[i];
        out.put(rgb.data(), rgb.size());
    }
}

}  // namespace

void encode_file(const fs::path& file, const void* pixels, size_t, int width, int height, const Options& o, const char* label) {
    Out out(file, label);
    const uint8_t* px = static_cast<const uint8_t*>(pixels);
    if (o.container == Container::Jpeg) write_jpeg(out, px, width, height, o);
    else if (o.container == Container::Png) write_png(out, px, width, height, o);
    else write_tiff(out, px, width, height, o);
    out.close();
}

}  // namespace otaru::wic
