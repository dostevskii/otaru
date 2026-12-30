#include "raw/image_decode.hpp"

#include "engine/paths.hpp"
#include "raw/image_exif_find.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

namespace otaru::raw {
namespace {

[[noreturn]] void fail(const std::filesystem::path& file, const std::string& what) { throw RawError(utf8_of(file.native()) + ": " + what); }

std::string lower_ext(const std::filesystem::path& file) {
    std::string e = utf8_of(file.extension().native());
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

struct Release {
    void operator()(IUnknown* p) const { p->Release(); }
};
template <class T>
using Com = std::unique_ptr<T, Release>;

void hc(const std::filesystem::path& file, HRESULT hr, const char* what) {
    if (FAILED(hr)) throw RawError(hr_message(file, what, hr));
}

}  // namespace

// ---- the EXIF block, found by hand (P17-R8): positioned reads of the ranges that are needed, never a memory map -------------------

namespace detail {
namespace {

using Bytes = std::span<const uint8_t>;

bool in_range(const ByteSource& s, uint64_t off, uint64_t len) { return off <= s.size() && len <= s.size() - off; }
bool get(const ByteSource& s, uint64_t off, uint64_t len, ByteVec& out) {
    out.clear();
    if (!in_range(s, off, len)) return false;
    out.resize(size_t(len));
    if (len) s.read(off, size_t(len), out.data());
    return true;
}
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// Big-endian reads that stop (ok = false, zeros) at the end of the data.
struct Cursor {
    Bytes d;
    size_t at;
    bool ok = true;
    uint64_t uint(int width) {
        if (width < 0 || width > 8 || d.size() - std::min(at, d.size()) < size_t(width)) return ok = false, 0;
        uint64_t v = 0;
        for (int i = 0; i < width; ++i) v = (v << 8) | d[at++];
        return v;
    }
};

constexpr uint32_t fourcc(const char (&s)[5]) { return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]); }

struct Box {
    uint32_t type = 0;
    size_t data = 0, end = 0;   // the payload
};
// The next box of [at, end) (at moves past it); false at the end or on a box that does not fit.
bool next_box(Bytes d, size_t& at, size_t end, Box& b) {
    if (end > d.size() || at > end || end - at < 8) return false;
    Cursor c{d, at};
    uint64_t size = c.uint(4);
    const uint32_t type = uint32_t(c.uint(4));
    if (size == 1) size = c.uint(8);
    else if (size == 0) size = end - at;
    const size_t header = c.at - at;
    if (!c.ok || size < header || size > end - at) return false;
    b = {type, c.at, at + size_t(size)};
    at += size_t(size);
    return true;
}
bool find_box(Bytes d, size_t lo, size_t hi, uint32_t type, Box& out) {
    Box b;
    for (size_t at = lo; next_box(d, at, hi, b);)
        if (b.type == type) return out = b, true;
    return false;
}

}  // namespace

ByteVec jpeg_exif_block(const ByteSource& s) {
    ByteVec h;
    if (!get(s, 0, 2, h) || h[0] != 0xFF || h[1] != 0xD8) return {};
    uint64_t i = 2;
    for (int n = 0; n < 256; ++n) {   // the segments before the picture
        ByteVec m;
        if (!get(s, i, 4, m) || m[0] != 0xFF) return {};
        const uint8_t marker = m[1];
        if (marker == 0xFF) { ++i; continue; }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) { i += 2; continue; }
        if (marker == 0xDA || marker == 0xD9) return {};   // the picture starts: no EXIF before it
        const uint64_t len = uint64_t(m[2]) << 8 | m[3];
        if (len < 2 || !in_range(s, i + 2, len)) return {};
        ByteVec id;
        if (marker == 0xE1 && len >= 8 && get(s, i + 4, 6, id) && std::memcmp(id.data(), "Exif\0\0", 6) == 0) {
            ByteVec block;
            get(s, i + 10, len - 8, block);
            return block;
        }
        i += 2 + len;
    }
    return {};
}

ByteVec png_exif_block(const ByteSource& s) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    ByteVec h;
    if (!get(s, 0, 8, h) || std::memcmp(h.data(), sig, 8) != 0) return {};
    uint64_t i = 8;
    for (int n = 0; n < 100000; ++n) {
        ByteVec c;
        if (!get(s, i, 8, c)) return {};
        const uint64_t len = be32(c.data());
        const uint32_t type = be32(c.data() + 4);
        if (!in_range(s, i + 8, len + 4)) return {};   // the data and the CRC must be in the file
        if (type == fourcc("eXIf")) {
            ByteVec block;
            if (len <= (1u << 20)) get(s, i + 8, len, block);
            return block;
        }
        if (type == fourcc("IEND")) return {};
        i += 12 + len;
    }
    return {};
}

ByteVec heic_exif_block(const ByteSource& s) {
    // the top-level box "meta"
    uint64_t at = 0, meta_off = 0, meta_len = 0;
    bool found = false;
    for (int n = 0; n < 1000 && !found; ++n) {
        ByteVec h;
        if (!get(s, at, 8, h)) break;
        uint64_t size = be32(h.data());
        const uint32_t type = be32(h.data() + 4);
        uint64_t header = 8;
        if (size == 1) {
            ByteVec x;
            if (!get(s, at + 8, 8, x)) break;
            size = uint64_t(be32(x.data())) << 32 | be32(x.data() + 4);
            header = 16;
        } else if (size == 0) {
            size = s.size() - at;
        }
        if (size < header || !in_range(s, at, size)) break;
        if (type == fourcc("meta")) meta_off = at + header, meta_len = size - header, found = true;
        at += size;
    }
    if (!found || meta_len < 4 || meta_len > (8u << 20)) return {};
    ByteVec m;
    if (!get(s, meta_off, meta_len, m)) return {};
    const Bytes d = m;
    Box iinf, iloc;
    const size_t lo = 4;   // a full box: version and flags
    if (!find_box(d, lo, d.size(), fourcc("iinf"), iinf) || !find_box(d, lo, d.size(), fourcc("iloc"), iloc)) return {};
    uint64_t exif_id = ~uint64_t(0);
    {
        Cursor c{d, iinf.data};
        const int version = int(c.uint(1));
        c.uint(3);
        c.uint(version == 0 ? 2 : 4);   // entry count (the boxes below decide, each takes >= 8 bytes)
        Box b;
        for (size_t pos = c.at; c.ok && next_box(d, pos, iinf.end, b);) {
            if (b.type != fourcc("infe")) continue;
            Cursor e{d, b.data};
            const int v = int(e.uint(1));
            e.uint(3);
            if (v < 2) continue;
            const uint64_t id = e.uint(v == 2 ? 2 : 4);
            e.uint(2);   // protection index
            if (e.ok && uint32_t(e.uint(4)) == fourcc("Exif")) exif_id = id;
        }
    }
    if (exif_id == ~uint64_t(0)) return {};
    Cursor c{d, iloc.data};
    const int version = int(c.uint(1));
    c.uint(3);
    const int sizes = int(c.uint(1)), sizes2 = int(c.uint(1));
    const int offset_size = sizes >> 4, length_size = sizes & 15, base_size = sizes2 >> 4,
              index_size = version == 1 || version == 2 ? sizes2 & 15 : 0;
    if (!c.ok || c.at > iloc.end || offset_size > 8 || length_size > 8 || base_size > 8 || index_size > 8) return {};
    const uint64_t items = version < 2 ? c.uint(2) : c.uint(4);
    // every item takes at least this many bytes of the box, every extent its three fields: a count that cannot fit is malformed
    const uint64_t item_min = (version < 2 ? 2 : 4) + (version == 1 || version == 2 ? 2 : 0) + 2 + uint64_t(base_size) + 2;
    if (!c.ok || c.at > iloc.end || items > (iloc.end - c.at) / item_min) return {};
    for (uint64_t k = 0; k < items && c.ok; ++k) {
        const uint64_t id = version < 2 ? c.uint(2) : c.uint(4);
        const int method = version == 1 || version == 2 ? int(c.uint(2) & 15) : 0;
        c.uint(2);   // data reference index
        const uint64_t base = c.uint(base_size);
        const uint64_t extents = c.uint(2);
        const uint64_t extent_size = uint64_t(index_size) + offset_size + length_size;
        if (!c.ok || c.at > iloc.end || (extent_size == 0 && extents > 1) || (extent_size > 0 && extents > (iloc.end - c.at) / extent_size))
            return {};
        for (uint64_t x = 0; x < extents && c.ok; ++x) {
            c.uint(index_size);
            const uint64_t off = c.uint(offset_size), len = c.uint(length_size);
            if (!c.ok || id != exif_id || method != 0 || x != 0) continue;
            if (base > ~uint64_t(0) - off) return {};
            const uint64_t start = base + off;
            if (len < 4 || len > (4u << 20) || !in_range(s, start, len)) return {};
            ByteVec lead;
            get(s, start, 4, lead);
            const uint64_t skip = be32(lead.data());   // the bytes between this field and the TIFF header
            if (skip > len - 4) return {};
            ByteVec block;
            get(s, start + 4 + skip, len - 4 - skip, block);
            return block;
        }
    }
    return {};
}

}  // namespace detail

namespace {

// The file read with positioned, bounded reads. A short read or a failed one (a card pulled, a file that shrank) is a RawError.
struct FileSource : detail::ByteSource {
    HANDLE file = INVALID_HANDLE_VALUE;
    uint64_t n = 0;
    std::filesystem::path path;
    explicit FileSource(const std::filesystem::path& p) : path(p) {
        file = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail(p, "cannot open file (error " + std::to_string(GetLastError()) + ")");
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size)) fail(p, "read error");
        if (size.QuadPart == 0) fail(p, "empty file");
        n = uint64_t(size.QuadPart);
    }
    ~FileSource() override {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;
    uint64_t size() const override { return n; }
    void read(uint64_t offset, size_t length, uint8_t* out) const override {
        detail::g_file_bytes_read += length;
        for (size_t done = 0; done < length;) {
            const DWORD want = DWORD(std::min<size_t>(length - done, 1u << 30));
            OVERLAPPED ov{};
            const uint64_t at = offset + done;
            ov.Offset = DWORD(at & 0xFFFFFFFFu), ov.OffsetHigh = DWORD(at >> 32);
            DWORD got = 0;
            if (!ReadFile(file, out + done, want, &got, &ov) || got == 0) fail(path, "read error (the file changed or cannot be read)");
            done += got;
        }
    }
};

// The EXIF of the file. A TIFF is the block itself: parse_exif reads only the IFDs and the values it needs.
ExifBlock read_exif_block(const std::filesystem::path& file) {
    const FileSource src(file);
    const std::string e = lower_ext(file);
    if (e == ".jpg" || e == ".jpeg") return parse_exif(detail::jpeg_exif_block(src));
    if (e == ".png") return parse_exif(detail::png_exif_block(src));
    if (e == ".heic" || e == ".heif") return parse_exif(detail::heic_exif_block(src));
    return parse_exif_from(src);
}

// ---- WIC --------------------------------------------------------------------------------------------------------------------

struct Frame {
    ComApartment com;
    Com<IWICImagingFactory> factory;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    UINT width = 0, height = 0;
    int bits = 8;   // per channel of the file's pixel format, 8 or 16 for the decode
    GUID format{};  // the frame's own pixel format
};

// The file opened as WIC's decoder, its first frame (HEIC: the primary image), refused when it is not its extension's format, over
// 200 MP (before any pixel is read), CMYK or floating/fixed point.
void open_frame(const std::filesystem::path& file, Frame& f) {
    {
        IWICImagingFactory* p = nullptr;
        hc(file, CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&p)), "WIC factory");
        f.factory.reset(p);
    }
    {
        IWICBitmapDecoder* p = nullptr;
        hc(file, f.factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &p),
           "CreateDecoderFromFilename");
        f.decoder.reset(p);
    }
    GUID container{};
    hc(file, f.decoder->GetContainerFormat(&container), "GetContainerFormat");
    const std::string e = lower_ext(file);
    const bool jpeg = e == ".jpg" || e == ".jpeg", tiff = e == ".tif" || e == ".tiff", png = e == ".png";
    const GUID& want = jpeg ? GUID_ContainerFormatJpeg : tiff ? GUID_ContainerFormatTiff : png ? GUID_ContainerFormatPng : GUID_ContainerFormatHeif;
    if (!IsEqualGUID(container, want))   // the extension decides (P17-R2); the decoder WIC picked is for something else
        fail(file, std::string("not a ") + (jpeg ? "JPEG" : tiff ? "TIFF" : png ? "PNG" : "HEIC") + " image (the content is another format)");
    {
        IWICBitmapFrameDecode* p = nullptr;
        hc(file, f.decoder->GetFrame(0, &p), "GetFrame");
        f.frame.reset(p);
    }
    hc(file, f.frame->GetSize(&f.width, &f.height), "GetSize");
    if (uint64_t(f.width) * f.height > kMaxJpegPixels) fail(file, "image too large: " + std::to_string(f.width) + "x" + std::to_string(f.height));
    WICPixelFormatGUID fmt{};
    hc(file, f.frame->GetPixelFormat(&fmt), "GetPixelFormat");
    f.format = fmt;
    for (const GUID* cmyk : {&GUID_WICPixelFormat32bppCMYK, &GUID_WICPixelFormat64bppCMYK, &GUID_WICPixelFormat40bppCMYKAlpha, &GUID_WICPixelFormat80bppCMYKAlpha})
        if (IsEqualGUID(fmt, *cmyk)) fail(file, "CMYK images are not supported");
    Com<IWICComponentInfo> info;
    {
        IWICComponentInfo* p = nullptr;
        hc(file, f.factory->CreateComponentInfo(fmt, &p), "CreateComponentInfo");
        info.reset(p);
    }
    Com<IWICPixelFormatInfo2> pf;
    {
        IWICPixelFormatInfo2* p = nullptr;
        hc(file, info->QueryInterface(IID_PPV_ARGS(&p)), "pixel format info");
        pf.reset(p);
    }
    WICPixelFormatNumericRepresentation rep{};
    hc(file, pf->GetNumericRepresentation(&rep), "GetNumericRepresentation");
    if (rep == WICPixelFormatNumericRepresentationFloat || rep == WICPixelFormatNumericRepresentationFixed)
        fail(file, "floating-point images are not supported");
    // bits per channel: the width of the first channel's mask (a 32bppBGR has 8 bits per channel, not 32 / 3)
    BYTE mask[16] = {};
    UINT got = 0;
    int bits = 0;
    if (SUCCEEDED(pf->GetChannelMask(0, sizeof mask, mask, &got)))
        for (UINT i = 0; i < std::min<UINT>(got, sizeof mask); ++i) bits += std::popcount(unsigned(mask[i]));
    if (bits == 0) {
        UINT bpp = 0, channels = 0;
        pf->GetBitsPerPixel(&bpp), pf->GetChannelCount(&channels);
        bits = channels ? int(bpp / channels) : 8;
    }
    f.bits = bits > 8 ? 16 : 8;
}

std::vector<uint8_t> frame_icc(const Frame& f) {
    UINT n = 0;
    if (FAILED(f.frame->GetColorContexts(0, nullptr, &n)) || n == 0) return {};
    n = std::min<UINT>(n, 16);   // the first of them
    std::vector<Com<IWICColorContext>> own;
    std::vector<IWICColorContext*> list;
    for (UINT i = 0; i < n; ++i) {
        IWICColorContext* c = nullptr;
        if (FAILED(f.factory->CreateColorContext(&c))) return {};
        own.emplace_back(c);
        list.push_back(c);
    }
    UINT actual = 0;
    if (FAILED(f.frame->GetColorContexts(n, list.data(), &actual))) return {};
    for (UINT i = 0; i < std::min(n, actual); ++i) {
        WICColorContextType type{};
        UINT size = 0;
        if (FAILED(list[i]->GetType(&type)) || type != WICColorContextProfile || FAILED(list[i]->GetProfileBytes(0, nullptr, &size)) || size == 0)
            continue;
        std::vector<uint8_t> icc(size);
        if (SUCCEEDED(list[i]->GetProfileBytes(size, icc.data(), &size))) return icc;
    }
    return {};
}

// The file's EXIF read, then the frame opened (so the refusals come from open_frame as before).
ExifBlock open_with_exif(const std::filesystem::path& file, Frame& f) {
    ExifBlock exif = read_exif_block(file);
    open_frame(file, f);
    return exif;
}

int flip_of(const std::filesystem::path& file, const ExifBlock& exif) {
    const std::string e = lower_ext(file);
    return e == ".heic" || e == ".heif" ? 0 : flip_from_orientation(exif.orientation);   // HEIF turns by irot / imir, not EXIF (P17-R5)
}

std::string ascii(const ExifTags& tags, uint16_t id) {
    for (const ExifTag& t : tags)
        if (t.ifd0 && t.id == id && t.type == 2) {
            std::string s(t.raw.begin(), t.raw.end());
            s.resize(std::strlen(s.c_str()));
            return s;
        }
    return {};
}

}  // namespace

std::string hr_message(const std::filesystem::path& file, const char* what, long hr) {
    const auto u = static_cast<unsigned long>(hr);
    const std::string e = lower_ext(file);
    if ((u == 0x88982F50ul || u == 0xC00D5212ul) && (e == ".heic" || e == ".heif"))
        return utf8_of(file.native()) + ": HEIC needs the HEIF Image Extensions and HEVC Video Extensions from the Microsoft Store";
    char buf[48];
    std::snprintf(buf, sizeof buf, " (HRESULT 0x%08lX)", u);
    return utf8_of(file.native()) + ": " + what + buf;
}

namespace {

// The file's codes, upright. keep8 (decode_image, P17d-R6): an 8-bit file's codes go straight into rgb8 (3 bytes a pixel, no uint16
// buffer); else into rgb as decode_image_codes gives them.
ImageCodes decode_codes(const std::filesystem::path& file, bool keep8) {
    ImageCodes out;
    Frame f;
    out.exif = open_with_exif(file, f);
    out.icc = frame_icc(f);
    out.bits = f.bits;
    const size_t count = size_t(f.width) * f.height * 3;
    if (IsEqualGUID(f.format, GUID_WICPixelFormat16bppGray)) {
        // WIC's gray -> RGB converter is off by a code at small values (measured: 148 -> 147): the gray codes are copied as they are
        out.rgb.resize(count);
        std::vector<uint16_t> gray(size_t(f.width) * f.height);
        hc(file, f.frame->CopyPixels(nullptr, f.width * 2, UINT(gray.size() * 2), reinterpret_cast<BYTE*>(gray.data())), "CopyPixels");
        for (size_t i = 0; i < gray.size(); ++i) out.rgb[3 * i] = out.rgb[3 * i + 1] = out.rgb[3 * i + 2] = gray[i];
    } else {
        Com<IWICFormatConverter> conv;
        {
            IWICFormatConverter* p = nullptr;
            hc(file, f.factory->CreateFormatConverter(&p), "CreateFormatConverter");
            conv.reset(p);
        }
        // integer to integer: the codes keep their values (palette becomes the palette colour), alpha is dropped
        hc(file, conv->Initialize(f.frame.get(), f.bits == 16 ? GUID_WICPixelFormat48bppRGB : GUID_WICPixelFormat24bppRGB,
                                  WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "converter Initialize");
        if (f.bits == 16) {
            out.rgb.resize(count);
            hc(file, conv->CopyPixels(nullptr, f.width * 6, UINT(count * 2), reinterpret_cast<BYTE*>(out.rgb.data())), "CopyPixels");
        } else {
            out.rgb8.resize(count);
            hc(file, conv->CopyPixels(nullptr, f.width * 3, UINT(count), out.rgb8.data()), "CopyPixels");
        }
    }
    out.flip = flip_of(file, out.exif);
    out.width = int(f.width), out.height = int(f.height);
    if (out.flip) {
        if (!out.rgb8.empty()) out.rgb8 = flip_pixels(out.rgb8, out.width, out.height, 3, out.flip);
        else out.rgb = flip_pixels(out.rgb, out.width, out.height, 3, out.flip);
        if (out.flip & 4) std::swap(out.width, out.height);
    }
    if (!keep8 && !out.rgb8.empty()) {   // decode_image_codes: 8-bit codes as uint16 (0..255)
        out.rgb.assign(out.rgb8.begin(), out.rgb8.end());
        out.rgb8 = std::vector<uint8_t>();
    }
    return out;
}

// A LinearImage of the picture without its pixels: size, the transform (P17d-R3), as_shot_xy, the EXIF tags. RawError for a refused profile.
LinearImage picture_of(const std::filesystem::path& file, const ImageCodes& codes, bool scene) {
    InputTransform t;
    try {
        t = input_transform(codes.icc, codes.bits, codes.exif.colour_space, codes.exif.interop_r03);
    } catch (const std::invalid_argument& e) {
        fail(file, e.what());
    }
    LinearImage out;
    if (scene && undo_tone(t)) out.toned = t.to_aces;
    out.width = codes.width;
    out.height = codes.height;
    out.picture = std::make_shared<const PictureTransform>(t);
    out.as_shot_xy = t.white_xy;
    out.exif = codes.exif.tags;
    out.flip = codes.flip;
    out.held = codes.exif.held;
    return out;
}

}  // namespace

ImageCodes decode_image_codes(const std::filesystem::path& file) { return decode_codes(file, false); }

LinearImage linear_from_codes(const std::filesystem::path& file, const ImageCodes& codes) {
    LinearImage out = picture_of(file, codes, false);
    if (codes.bits == 8) out.codes8.assign(codes.rgb.begin(), codes.rgb.end());   // decode_image's shape (P17d-R6), the codes copied
    else out.codes = codes.rgb;
    return out;
}

LinearImage decode_image(const std::filesystem::path& file) {
    ImageCodes c = decode_codes(file, true);
    LinearImage out = picture_of(file, c, true);
    out.codes8 = std::move(c.rgb8);   // the codes moved, not copied (P17d-R6): 8-bit into codes8, 16-bit into codes
    out.codes = std::move(c.rgb);
    return out;
}

RawHeader read_image_header(const std::filesystem::path& file) {
    Frame f;
    ExifBlock exif = open_with_exif(file, f);
    RawHeader h;
    h.info.make = ascii(exif.tags, 0x010F);
    h.info.model = ascii(exif.tags, 0x0110);
    h.info.flip = flip_of(file, exif);
    h.info.width = int(f.width), h.info.height = int(f.height);
    h.info.sample_bytes = f.bits == 16 ? 2 : 1;   // P17d-R7: the file's own bits
    if (h.info.flip & 4) std::swap(h.info.width, h.info.height);
    h.exif = std::move(exif.tags);
    return h;
}

std::array<double, 2> read_image_white(const std::filesystem::path& file) {
    Frame f;
    const ExifBlock exif = open_with_exif(file, f);
    try {
        return input_transform(frame_icc(f), f.bits, exif.colour_space, exif.interop_r03).white_xy;   // picture_of's
    } catch (const std::invalid_argument& e) {
        fail(file, e.what());
    }
}

Preview read_image_preview(const std::filesystem::path& file) {
    const std::string e = lower_ext(file);
    if (e != ".jpg" && e != ".jpeg") fail(file, "no preview");   // reducing a TIFF, PNG or HEIC is nearly a full decode: none
    ExifBlock exif;
    { Frame f; exif = open_with_exif(file, f); }   // the refusals, before the reduction
    Preview p = decode_image_reduced(file, 2048);
    p.flip = flip_of(file, exif);
    return p;
}

Preview read_image_thumbnail(const std::filesystem::path& file, int long_side, bool portrait_wide) {
    ExifBlock exif;
    int w = 0, h = 0;
    { Frame f; exif = open_with_exif(file, f); w = int(f.width), h = int(f.height); }
    const int flip = flip_of(file, exif);
    if (flip & 4) std::swap(w, h);
    Preview p = decode_image_reduced(file, portrait_wide ? portrait_long_side(w, h, long_side) : long_side);
    p.flip = flip;
    return upright(std::move(p));
}

}  // namespace otaru::raw
