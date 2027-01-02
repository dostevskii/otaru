#include "export/image_writer.hpp"

#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "export/image_writer_os.hpp"
#include "export/xmp.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace otaru {
namespace {

// Never written, even when the caller passes them (Global Constraints, privacy: the original's GPS pointer, unique id, owner name,
// MakerNote). Artist, Copyright and the two serial numbers are written when the caller passes them (P30-R11; what to pass is export_meta's
// decision, plan 30 task 3). GPS values come only as `gps` entries, which go to the GPS IFD and are not checked against this list.
struct PrivateTag {
    bool ifd0;
    uint16_t id;
};
constexpr PrivateTag kPrivateTags[] = {{true, 0x8825},    // GPSInfo
                                       {false, 0xA420},   // ImageUniqueID
                                       {false, 0xA430},   // CameraOwnerName
                                       {false, 0x927C}};  // MakerNote

raw::ExifTag ascii_tag(bool ifd0, uint16_t id, const char* s) {
    const size_t n = std::strlen(s) + 1;
    return {.ifd0 = ifd0, .id = id, .type = 2, .count = uint32_t(n), .raw = std::vector<uint8_t>(s, s + n)};
}

}  // namespace

namespace wic {

uint32_t exif_uint(const raw::ExifTag& t, size_t off, size_t bytes) {
    uint32_t v = 0;
    for (size_t i = 0; i < bytes; ++i) v |= uint32_t(t.raw[off + i]) << (8 * (t.little_endian ? i : bytes - 1 - i));
    return v;
}

raw::ExifTags exif_to_write(const raw::ExifTags& tags, int width, int height) {
    raw::ExifTags out;
    for (const raw::ExifTag& t : tags) {
        if (!t.gps && std::any_of(std::begin(kPrivateTags), std::end(kPrivateTags),
                                  [&](const PrivateTag& p) { return p.ifd0 == t.ifd0 && p.id == t.id; }))
            continue;
        size_t unit = 0;   // bytes per value
        switch (t.type) {
        case 1:
            if (!t.gps) continue;   // BYTE: GPSVersionID, GPSAltitudeRef only
            unit = 1;
            break;
        case 2: unit = 1; break;
        case 3: unit = 2; break;
        case 4: unit = 4; break;
        case 5: case 10: unit = 8; break;
        default: continue;   // not one of the whitelist's types
        }
        if (t.count == 0 || t.raw.size() < size_t(t.count) * unit) continue;
        if (t.type == 4 && t.count > 1) continue;   // no whitelist tag is a LONG array
        out.push_back(t);
        if (t.type == 2) {
            std::vector<uint8_t>& raw = out.back().raw;
            raw.erase(std::find(raw.begin(), raw.end(), 0), raw.end());
            raw.push_back(0);
            out.back().count = uint32_t(raw.size());
        }
    }
    // written by OTARU: the pixels are rotated, in the export's colour space, and have its own size and software
    const auto number = [](bool ifd0, uint16_t id, uint16_t type, uint32_t v) {
        raw::ExifTag t{.ifd0 = ifd0, .id = id, .type = type, .count = 1, .little_endian = true};
        for (int i = 0; i < (type == 3 ? 2 : 4); ++i) t.raw.push_back(uint8_t(v >> (8 * i)));
        return t;
    };
    out.push_back(number(true, 0x0112, 3, 1));   // Orientation
    out.push_back(ascii_tag(true, 0x0131, "OTARU"));   // Software
    char now[20];
    const std::time_t tt = std::time(nullptr);
    std::strftime(now, sizeof now, "%Y:%m:%d %H:%M:%S", std::localtime(&tt));
    out.push_back(ascii_tag(true, 0x0132, now));   // DateTime (file change)
    out.push_back(number(false, 0xA002, 4, uint32_t(width)));    // PixelXDimension
    out.push_back(number(false, 0xA003, 4, uint32_t(height)));   // PixelYDimension
    return out;
}

}  // namespace wic

namespace {

void check_args(const char* who, std::span<const float> rgb, int width, int height) {
    if (width <= 0 || height <= 0 || rgb.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument(std::string(who) + ": bad size");
}

// clip to 0..1 (NaN -> 0). Callers scale in double and add 0.5: round to nearest, exact ties up.
inline double clip01(float v) { return v > 0.0f ? std::min(double(v), 1.0) : 0.0; }

// ---- XMP splice (JPEG APP1, PNG iTXt): the file the encoder wrote is copied, a megabyte at a time, into a second file with the packet put in.
std::atomic<bool> g_splice_fail{false};   // wic::splice_fail_for_test

uint32_t crc32(const std::string& s) {   // PNG's CRC-32 (0xEDB88320), bit by bit: one chunk of a few KB
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s) {
        c ^= b;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
void be32(std::string& s, uint32_t v) {
    for (int sh = 24; sh >= 0; sh -= 8) s += char(uint8_t(v >> sh));
}

// The bytes to put in and where: JPEG, after SOI and every APPn segment; PNG, after the signature and IHDR.
struct Splice {
    std::string piece;
    uint64_t at = 0;
};
Splice splice_for(const fs::path& file, wic::Container c, const std::string& xmp, const char* label) {
    std::ifstream in(file, std::ios::binary);
    auto at = [&](uint64_t pos, size_t n) {
        std::string b(n, '\0');
        in.clear();
        in.seekg(std::streamoff(pos));
        in.read(b.data(), std::streamsize(n));
        if (size_t(in.gcount()) != n) throw std::runtime_error(std::string(label) + " write failed: the picture is shorter than its header");
        return b;
    };
    Splice s;
    if (c == wic::Container::Jpeg) {
        std::string soi = at(0, 2);
        if (soi != "\xFF\xD8") throw std::runtime_error("JPEG write failed: no SOI");
        s.at = 2;
        for (;;) {
            const std::string h = at(s.at, 4);
            if (uint8_t(h[0]) != 0xFF || uint8_t(h[1]) < 0xE0 || uint8_t(h[1]) > 0xEF) break;
            s.at += 2 + (uint64_t(uint8_t(h[2])) << 8 | uint8_t(h[3]));
        }
        std::string id = "http://ns.adobe.com/xap/1.0/";
        id += '\0';
        const size_t len = 2 + id.size() + xmp.size();   // the length field counts itself
        s.piece = "\xFF\xE1";
        s.piece += char(uint8_t(len >> 8));
        s.piece += char(uint8_t(len));
        s.piece += id + xmp;
    } else {
        if (at(0, 8) != std::string("\x89PNG\r\n\x1A\n", 8) || at(12, 4) != "IHDR") throw std::runtime_error("PNG write failed: no IHDR");
        s.at = 8 + 12 + 13;   // signature, then IHDR: length, type, 13 bytes, CRC
        std::string chunk = "iTXt";
        chunk += "XML:com.adobe.xmp";
        chunk += std::string(5, '\0');   // keyword end, not compressed, method, language tag (empty), translated keyword (empty)
        chunk += xmp;
        be32(s.piece, uint32_t(chunk.size() - 4));
        s.piece += chunk;
        be32(s.piece, crc32(chunk));
    }
    return s;
}

void copy_with(const fs::path& from, const fs::path& to, const Splice& s, const char* label) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) throw std::runtime_error(std::string(label) + " write failed: cannot open the XMP copy");
    std::vector<char> buf(size_t(1) << 20);
    auto copy = [&](uint64_t limit) {   // up to `limit` bytes, or to the end
        while (limit > 0 && in) {
            in.read(buf.data(), std::streamsize(std::min<uint64_t>(buf.size(), limit)));
            const auto n = in.gcount();
            out.write(buf.data(), n);
            limit -= uint64_t(n);
        }
    };
    copy(s.at);
    out.write(s.piece.data(), std::streamsize(s.piece.size()));
    if (g_splice_fail.exchange(false)) throw std::runtime_error(std::string(label) + " write failed: XMP splice (test hook)");
    copy(~uint64_t(0));
    out.flush();
    if (!out || in.bad()) throw std::runtime_error(std::string(label) + " write failed: XMP copy");
}

}  // namespace

namespace wic {

void require_absent(const fs::path& path) {
    if (fs::exists(path)) throw std::runtime_error("refusing to overwrite " + utf8_of(path.native()));
}

void write_file(const fs::path& path, const void* pixels, size_t bytes, int width, int height, const Options& options) {
    const char* const label = options.container == Container::Png ? "PNG" : options.container == Container::Jpeg ? "JPEG" : "TIFF";
    const bool wide = options.container != Container::Jpeg && options.bits == 16;
    if (width <= 0 || height <= 0 || bytes != size_t(width) * size_t(height) * (wide ? 6 : 3))
        throw std::invalid_argument("write_file: the pixel bytes do not match the size and bits");
    if (options.xmp && options.xmp->size() > kXmpMax) throw std::invalid_argument("write_file: the XMP packet is over kXmpMax");
    fs::path tmp = path, tmp2 = path;
    tmp += ".otaru-tmp";
    tmp2 += ".otaru-tmp2";
    const bool splice = options.xmp && !options.xmp->empty() && options.container != Container::Tiff;   // Tiff: tag 700, inside encode_file
    if (fs::exists(tmp)) throw std::runtime_error("refusing to use existing temp file " + utf8_of(tmp.native()));
    if (splice && fs::exists(tmp2)) throw std::runtime_error("refusing to use existing temp file " + utf8_of(tmp2.native()));
    try {
        encode_file(tmp, pixels, bytes, width, height, options, label);
        const fs::path* ready = &tmp;
        if (splice) {
            copy_with(tmp, tmp2, splice_for(tmp, options.container, *options.xmp, label), label);
            fs::remove(tmp);
            ready = &tmp2;
        }
        move_into_place(*ready, path, label);
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        if (splice) fs::remove(tmp2, ec);   // not a file of someone else's that happens to have this name
        throw;
    }
}

void splice_fail_for_test() { g_splice_fail = true; }

}  // namespace wic

void write_image(const fs::path& path, std::span<const float> rgb, int width, int height, const WriteSpec& spec) {
    check_args("write_image", rgb, width, height);
    const bool jpeg = spec.format == ImageFormat::Jpeg;
    if (spec.bits != 8 && (jpeg || spec.bits != 16)) throw std::invalid_argument("write_image: bits must be 8 (JPEG) or 8 | 16 (TIFF, PNG)");
    if (jpeg && (spec.quality < 1 || spec.quality > 100)) throw std::invalid_argument("write_image: quality must be 1..100");
    if (spec.space == ExportSpace::ProPhotoRGB && spec.bits != 16)   // 16-bit only (spec 13 "Export", P10-R23, P30-R7)
        throw std::invalid_argument("write_image: ProPhoto RGB needs a 16-bit file");
    if (spec.xmp.size() > kXmpMax) throw std::invalid_argument("write_image: the XMP packet is over kXmpMax");
    wic::require_absent(path);
    const auto icc = export_icc(spec.space, spec.icc_dir);
    wic::Options o;
    o.container = jpeg ? wic::Container::Jpeg : spec.format == ImageFormat::Tiff ? wic::Container::Tiff : wic::Container::Png;
    o.quality = spec.quality, o.icc = &icc, o.exif = spec.exif, o.dpi = spec.dpi, o.bits = spec.bits, o.xmp = &spec.xmp;
    if (spec.bits == 16) {
        std::vector<uint16_t> px(rgb.size());
        for (size_t i = 0; i < rgb.size(); ++i) px[i] = uint16_t(clip01(rgb[i]) * 65535.0 + 0.5);
        wic::write_file(path, px.data(), px.size() * sizeof(uint16_t), width, height, o);
    } else {
        std::vector<uint8_t> bgr(rgb.size());
        for (size_t i = 0; i < rgb.size(); i += 3)
            for (size_t c = 0; c < 3; ++c) bgr[i + 2 - c] = uint8_t(clip01(rgb[i + c]) * 255.0 + 0.5);
        wic::write_file(path, bgr.data(), bgr.size(), width, height, o);
    }
}

void write_jpeg8(const fs::path& path, std::span<const float> rgb, int width, int height, int quality,
                 const raw::ExifTags& exif, ExportSpace space, const fs::path& icc_dir, int dpi) {
    WriteSpec s;
    s.format = ImageFormat::Jpeg, s.quality = quality, s.space = space, s.icc_dir = icc_dir, s.dpi = dpi, s.exif = &exif;
    write_image(path, rgb, width, height, s);
}

void write_tiff16(const fs::path& path, std::span<const float> rgb, int width, int height, const raw::ExifTags& exif,
                  ExportSpace space, const fs::path& icc_dir, int dpi) {
    WriteSpec s;
    s.format = ImageFormat::Tiff, s.bits = 16, s.space = space, s.icc_dir = icc_dir, s.dpi = dpi, s.exif = &exif;
    write_image(path, rgb, width, height, s);
}

}  // namespace otaru
