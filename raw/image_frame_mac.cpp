#include "raw/image_frame.hpp"

#include "raw/image_meta.hpp"
#include "raw/jpeg_read.hpp"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <future>
#include <thread>
#include <type_traits>

namespace otaru::raw {
namespace {

struct Release {
    void operator()(const void* p) const { CFRelease(p); }
};
template <class Ref>
using Cf = std::unique_ptr<std::remove_pointer_t<Ref>, Release>;

std::string text(CFTypeRef s) {
    char b[64] = "";
    if (s && CFGetTypeID(s) == CFStringGetTypeID()) CFStringGetCString(CFStringRef(s), b, sizeof b, kCFStringEncodingUTF8);
    return b;
}
int number(CFDictionaryRef d, CFStringRef key) {   // 0: none
    int v = 0;
    const CFTypeRef n = CFDictionaryGetValue(d, key);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(CFNumberRef(n), kCFNumberIntType, &v);
    if (n && CFGetTypeID(n) == CFBooleanGetTypeID()) v = CFBooleanGetValue(CFBooleanRef(n));
    return v;
}

// ---- what ImageIO does not say: the bytes of the embedded profile, a TIFF's sample format -----------------------------------------------

constexpr uint64_t kMaxIcc = 16u << 20;

detail::ByteVec png_icc(const detail::ByteSource& s) {
    uint8_t h[8];
    for (uint64_t at = 8; at + 12 <= s.size();) {
        s.read(at, 8, h);
        const uint64_t n = uint32_t(h[0]) << 24 | uint32_t(h[1]) << 16 | uint32_t(h[2]) << 8 | h[3];
        if (n > s.size() - at - 12 || std::memcmp(h + 4, "IDAT", 4) == 0) break;
        if (std::memcmp(h + 4, "iCCP", 4) == 0 && n <= kMaxIcc) {   // name, 0, method 0, zlib data
            detail::ByteVec c(static_cast<size_t>(n)), out;
            s.read(at + 8, c.size(), c.data());
            const size_t name = size_t(std::find(c.begin(), c.end(), 0) - c.begin());
            if (name + 2 >= c.size()) break;
            z_stream z{};
            z.next_in = c.data() + name + 2, z.avail_in = uInt(c.size() - name - 2);
            if (inflateInit(&z) != Z_OK) break;
            int r = Z_OK;
            while (r == Z_OK && out.size() < kMaxIcc) {
                out.resize(out.size() + 65536);
                z.next_out = out.data() + out.size() - 65536, z.avail_out = 65536;
                r = inflate(&z, Z_NO_FLUSH);
            }
            out.resize(size_t(z.total_out));
            inflateEnd(&z);
            return r == Z_STREAM_END ? out : detail::ByteVec{0};   // a damaged profile: refused as malformed, never read as sRGB
        }
        at += 12 + n;
    }
    return {};
}

// The bytes of an IFD0 value, in the file's order; empty: none. numbers: a value of SHORTs or LONGs as numbers, too.
detail::ByteVec tiff_value(const detail::ByteSource& s, uint16_t id, std::vector<uint32_t>* numbers = nullptr) {
    uint8_t h[12];
    if (s.size() < 8) return {};
    s.read(0, 8, h);
    const bool le = h[0] == 'I';
    const auto uint = [&](const uint8_t* p, size_t n) {
        uint32_t v = 0;
        for (size_t i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * (le ? i : n - 1 - i));
        return v;
    };
    uint64_t at = uint(h + 4, 4);
    if (at + 2 > s.size()) return {};
    s.read(at, 2, h);
    int entries = int(uint(h, 2));
    for (at += 2; entries-- > 0 && at + 12 <= s.size(); at += 12) {
        s.read(at, 12, h);
        if (uint(h, 2) != id) continue;
        const uint32_t type = uint(h + 2, 2);
        const uint64_t n = uint64_t(uint(h + 4, 4)) * type_size(int(type)), from = n <= 4 ? at + 8 : uint(h + 8, 4);
        if (n > kMaxIcc || from + n > s.size()) return {};
        detail::ByteVec v(static_cast<size_t>(n));
        if (n) s.read(from, v.size(), v.data());
        const size_t each = type == 3 ? 2 : 4;
        if (numbers && (type == 3 || type == 4))
            for (size_t i = 0; i < v.size(); i += each) numbers->push_back(uint(&v[i], each));
        return v;
    }
    return {};
}
std::vector<uint32_t> tiff_numbers(const detail::ByteSource& s, uint16_t id) {
    std::vector<uint32_t> v;
    tiff_value(s, id, &v);
    return v;
}

// An uncompressed RGB TIFF in strips is read here: ImageIO reads the whole file for its size alone, and holds it and the picture twice beside
// the codes (a 50 MP one of 16 bits: 900 MB).
struct PlainTiff {
    uint32_t w = 0, h = 0, bits = 0;   // 0: another kind, or strips that do not fit, which ImageIO judges
    uint64_t rows = 0;                 // of a strip
    std::vector<uint32_t> at;          // where the strips begin
    uint64_t row() const { return uint64_t(w) * 3 * (bits / 8); }
    uint64_t size(size_t i) const { return row() * std::min<uint64_t>(rows, h - rows * i); }
};
PlainTiff plain_tiff(const detail::ByteSource& s) {
    using Numbers = std::vector<uint32_t>;
    const auto is = [&](uint16_t id, const Numbers& want, bool absent = false) {
        const Numbers v = tiff_numbers(s, id);
        return v == want || (absent && v.empty());
    };
    char magic[4] = {};
    s.read(0, size_t(std::min<uint64_t>(4, s.size())), reinterpret_cast<uint8_t*>(magic));
    if (std::memcmp(magic, "II*\0", 4) != 0 && std::memcmp(magic, "MM\0*", 4) != 0) return {};
    const Numbers w = tiff_numbers(s, 256), h = tiff_numbers(s, 257), bits = tiff_numbers(s, 258), per = tiff_numbers(s, 278), n = tiff_numbers(s, 279);
    if (w.size() != 1 || h.size() != 1 || (bits != Numbers{8, 8, 8} && bits != Numbers{16, 16, 16}) || !is(259, {1}, true) || !is(262, {2}) ||
        !is(266, {1}, true) || !is(277, {3}) || !is(284, {1}, true) || !(is(339, {1}, true) || is(339, {1, 1, 1})) || w[0] == 0 || h[0] == 0 ||
        uint64_t(w[0]) * h[0] > kMaxJpegPixels)
        return {};
    PlainTiff t{w[0], h[0], bits[0], per.size() == 1 && per[0] > 0 ? std::min(per[0], h[0]) : h[0], tiff_numbers(s, 273)};
    if (t.at.size() != (t.h + t.rows - 1) / t.rows || n.size() != t.at.size()) return {};
    for (size_t i = 0; i < n.size(); ++i)
        if (n[i] < t.size(i) || t.at[i] + t.size(i) > s.size()) return {};
    return t;
}
template <class T>
void read_plain(const detail::ByteSource& s, const PlainTiff& t, std::vector<T>& out) {
    out.resize(size_t(t.w) * t.h * 3);
    for (size_t i = 0; i < t.at.size(); ++i) s.read(t.at[i], size_t(t.size(i)), reinterpret_cast<uint8_t*>(out.data()) + t.row() * t.rows * i);
    uint8_t order = 0;
    s.read(0, 1, &order);
    if constexpr (sizeof(T) == 2)
        if (order == 'M')
            for (T& v : out) v = T(v << 8 | v >> 8);
}

}  // namespace

struct SystemFrame {
    std::unique_ptr<JpegIn> jpeg;   // a JPEG
    std::unique_ptr<detail::ByteSource> file;
    PlainTiff plain;                // bits > 0: such a TIFF; else the members below
    std::string error;              // the file's read error, met inside ImageIO
    Cf<CGImageSourceRef> source;
    size_t index = 0;
    bool png = false, tiff = false;
    int flip = 0;                   // HEIC: irot and imir, which ImageIO reports and does not apply
};

void open_frame(const std::filesystem::path& file, Frame& out) {
    out.system = std::make_shared<SystemFrame>();
    SystemFrame& f = *out.system;
    const std::string e = lower_ext(file);
    const bool jpeg = e == ".jpg" || e == ".jpeg";
    f.tiff = e == ".tif" || e == ".tiff", f.png = e == ".png";
    const auto other = [&] {
        fail(file, std::string("not a ") + (jpeg ? "JPEG" : f.tiff ? "TIFF" : f.png ? "PNG" : "HEIC") + " image (the content is another format)");
    };
    f.file = open_source(file);
    int depth = 8, floating = 0;
    std::string model = "RGB";
    if (jpeg) {
        uint8_t soi[2] = {};
        f.file->read(0, std::min<size_t>(2, size_t(f.file->size())), soi);
        if (soi[0] != 0xFF || soi[1] != 0xD8) other();
        f.jpeg = std::make_unique<JpegIn>(file, nullptr, 0);
        out.width = f.jpeg->width(), out.height = f.jpeg->height();
        if (f.jpeg->cmyk()) model = "CMYK";
    } else if (f.tiff && (f.plain = plain_tiff(*f.file)).bits) {
        out.width = f.plain.w, out.height = f.plain.h, depth = int(f.plain.bits);
    } else {
        // read by position, not mapped: a pulled card is an error, not a crash
        CGDataProviderDirectCallbacks calls{};
        calls.getBytesAtPosition = [](void* info, void* to, off_t at, size_t n) -> size_t {
            SystemFrame& s = *static_cast<SystemFrame*>(info);
            if (at < 0 || uint64_t(at) >= s.file->size()) return 0;
            n = size_t(std::min<uint64_t>(n, s.file->size() - uint64_t(at)));
            try {
                s.file->read(uint64_t(at), n, static_cast<uint8_t*>(to));
            } catch (const std::exception& x) {
                s.error = x.what();
                return 0;
            }
            return n;
        };
        const Cf<CGDataProviderRef> provider(CGDataProviderCreateDirect(&f, off_t(f.file->size()), &calls));
        if (provider) f.source.reset(CGImageSourceCreateWithDataProvider(provider.get(), nullptr));
        const std::string type = text(f.source ? CGImageSourceGetType(f.source.get()) : nullptr);
        if (!type.empty() && !(f.png ? type == "public.png" : f.tiff ? type == "public.tiff" : type.starts_with("public.hei"))) other();
        Cf<CFDictionaryRef> props;
        if (!type.empty()) {
            f.index = f.png || f.tiff ? 0 : CGImageSourceGetPrimaryImageIndex(f.source.get());
            props.reset(CGImageSourceCopyPropertiesAtIndex(f.source.get(), f.index, nullptr));
        }
        if (!f.error.empty()) throw RawError(f.error);
        const int w = props ? number(props.get(), kCGImagePropertyPixelWidth) : 0, h = props ? number(props.get(), kCGImagePropertyPixelHeight) : 0;
        if (w <= 0 || h <= 0) fail(file, "the picture cannot be read (damaged?)");
        out.width = uint32_t(w), out.height = uint32_t(h);
        depth = number(props.get(), kCGImagePropertyDepth), floating = number(props.get(), kCGImagePropertyIsFloat);
        model = text(CFDictionaryGetValue(props.get(), kCGImagePropertyColorModel));
        if (!f.png && !f.tiff) {
            f.flip = flip_from_orientation(number(props.get(), kCGImagePropertyOrientation));
            if (f.flip & 4) std::swap(out.width, out.height);
        }
    }
    if (uint64_t(out.width) * out.height > kMaxJpegPixels) fail(file, "image too large: " + std::to_string(out.width) + "x" + std::to_string(out.height));
    if (model == "CMYK") fail(file, "CMYK images are not supported");
    if (floating || depth > 16) fail(file, "floating-point images are not supported");   // 32-bit integers too, as on Windows
    if (model != "RGB" && model != "Gray") fail(file, "unsupported colour profile: " + model);
    if (f.tiff)
        for (const uint32_t format : tiff_numbers(*f.file, 339))   // SampleFormat: 1 is unsigned
            if (format > 1) fail(file, "signed images are not supported");
    out.bits = depth > 8 && (f.png || f.tiff) ? 16 : 8;   // a 10-bit HEIC is given as 8 bits, as on Windows
}

std::vector<uint8_t> frame_icc(const Frame& opened) {
    SystemFrame& f = *opened.system;
    if (f.jpeg) return f.jpeg->icc();
    if (f.png) return png_icc(*f.file);
    if (f.tiff) return tiff_value(*f.file, 34675);
    const Cf<CGImageRef> image(CGImageSourceCreateImageAtIndex(f.source.get(), f.index, nullptr));   // no pixels yet
    const Cf<CFDataRef> icc(image && CGImageGetColorSpace(image.get()) ? CGColorSpaceCopyICCData(CGImageGetColorSpace(image.get())) : nullptr);
    if (!icc) return {};
    return {CFDataGetBytePtr(icc.get()), CFDataGetBytePtr(icc.get()) + CFDataGetLength(icc.get())};
}

namespace {

// ImageIO's pixels -> codes: `channels` samples of T a pixel, the colour ones from `first` on in steps of `step`
struct Layout {
    size_t w = 0, h = 0, stride = 0;
    int channels = 0, colours = 0, first = 0, step = 1, alpha = -1;   // alpha >= 0: the colours are multiplied by it
    bool swapped = false, inverted = false;
};
template <class T>
void unpack(const uint8_t* data, const Layout& l, std::vector<T>& out) {
    constexpr uint32_t top = T(~T(0));
    out.reserve(l.w * l.h * 3);
    for (size_t y = 0; y < l.h; ++y) {
        const uint8_t* row = data + y * l.stride;
        const auto sample = [&](size_t x, int c) {
            T v;
            std::memcpy(&v, row + (x * size_t(l.channels) + size_t(c)) * sizeof(T), sizeof(T));
            if constexpr (sizeof(T) == 2)
                if (l.swapped) v = T(v << 8 | v >> 8);
            return uint32_t(v);
        };
        for (size_t x = 0; x < l.w; ++x)
            for (int c = 0; c < 3; ++c) {
                uint32_t v = sample(x, l.first + (l.colours == 3 ? c : 0) * l.step);
                if (l.inverted) v = top - v;
                if (l.alpha >= 0) {
                    const uint32_t a = sample(x, l.alpha);
                    v = a ? std::min(top, uint32_t((uint64_t(v) * top + a / 2) / a)) : 0;
                }
                out.push_back(T(v));
            }
    }
}

}  // namespace

void frame_codes(const std::filesystem::path& file, const Frame& opened, std::vector<uint8_t>& rgb8, std::vector<uint16_t>& rgb) {
    SystemFrame& f = *opened.system;
    const size_t w = f.flip & 4 ? opened.height : opened.width, h = f.flip & 4 ? opened.width : opened.height;   // as stored
    if (f.jpeg) {
        f.jpeg->start(JCS_RGB);
        rgb8.resize(w * h * 3);
        for (size_t y = 0; y < h; ++y) f.jpeg->next_row(&rgb8[y * w * 3]);
        return;
    }
    if (f.plain.bits) return f.plain.bits == 16 ? read_plain(*f.file, f.plain, rgb) : read_plain(*f.file, f.plain, rgb8);
    const auto damaged = [&] {
        if (!f.error.empty()) throw RawError(f.error);
        fail(file, "the picture cannot be decoded (damaged?)");
    };
    const void* keys[] = {kCGImageSourceShouldCache};
    const void* values[] = {kCFBooleanFalse};
    const Cf<CFDictionaryRef> options(CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    const std::shared_ptr<CGImage> image(CGImageSourceCreateImageAtIndex(f.source.get(), f.index, options.get()), [](CGImageRef i) { CGImageRelease(i); });
    if (!image || CGImageGetWidth(image.get()) != w || CGImageGetHeight(image.get()) != h) damaged();
    // the codes as stored: no colour conversion
    std::packaged_task<Cf<CFDataRef>()> copy(
        [image, held = opened.system] { return Cf<CFDataRef>(CGDataProviderCopyData(CGImageGetDataProvider(image.get()))); });
    auto copied = copy.get_future();
    if (f.png || f.tiff) {
        copy();
    } else {   // a HEIC is decoded in a process of the system, which for some damaged files never answers: its thread is left behind
        std::thread(std::move(copy)).detach();
        if (copied.wait_for(std::chrono::seconds(30)) != std::future_status::ready) fail(file, "the picture cannot be decoded (no answer from the system)");
    }
    const Cf<CFDataRef> pixels = copied.get();
    Layout l;
    l.w = w, l.h = h, l.stride = CGImageGetBytesPerRow(image.get());
    const size_t bits = CGImageGetBitsPerComponent(image.get()), bpp = CGImageGetBitsPerPixel(image.get());
    if (!pixels || !f.error.empty() || l.stride < w * bpp / 8 || size_t(CFDataGetLength(pixels.get())) < l.stride * (h - 1) + w * bpp / 8) damaged();
    const uint8_t* data = CFDataGetBytePtr(pixels.get());
    const CGBitmapInfo info = CGImageGetBitmapInfo(image.get());
    const uint32_t alpha = info & kCGBitmapAlphaInfoMask, order = info & kCGBitmapByteOrderMask, packed = info & kCGImagePixelFormatMask;
    const CGColorSpaceRef space = CGImageGetColorSpace(image.get());
    const CGColorSpaceModel model = space ? CGColorSpaceGetModel(space) : kCGColorSpaceModelUnknown;
    if (const CGFloat* d = CGImageGetDecode(image.get())) l.inverted = d[0] > d[1];   // a TIFF whose 0 is white
    l.channels = int(bpp / bits), l.colours = model == kCGColorSpaceModelRGB ? 3 : 1;
    const bool alpha_first = alpha == kCGImageAlphaPremultipliedFirst || alpha == kCGImageAlphaFirst || alpha == kCGImageAlphaNoneSkipFirst;
    const bool reversed = bits == 8 && order == kCGBitmapByteOrder32Little;   // B, G, R, A in memory
    l.first = reversed ? (alpha_first ? 2 : 3) : alpha_first, l.step = reversed ? -1 : 1;
    if (alpha == kCGImageAlphaPremultipliedLast || alpha == kCGImageAlphaPremultipliedFirst) l.alpha = alpha_first != reversed ? 0 : l.channels - 1;
    l.swapped = order != kCGBitmapByteOrder16Little;   // 16 bits: big endian unless it says so
    const bool known = order == kCGBitmapByteOrderDefault || (bits == 16 ? order == kCGBitmapByteOrder16Little || order == kCGBitmapByteOrder16Big
                                                                         : reversed || order == kCGBitmapByteOrder32Big);
    const bool plain = known && packed == kCGImagePixelFormatPacked && l.channels <= 4 && (reversed ? l.channels == 4 : l.first + l.colours <= l.channels);
    const auto unknown = [&] {
        fail(file, "pixels of an unknown layout (" + std::to_string(bits) + "/" + std::to_string(bpp) + " bits, " + std::to_string(info) + ")");
    };
    if (model == kCGColorSpaceModelIndexed) {
        const size_t n = CGColorSpaceGetColorTableCount(space);
        if (bits != 8 || bpp != 8 || n == 0 || n > 256 || CGColorSpaceGetNumberOfComponents(CGColorSpaceGetBaseColorSpace(space)) != 3) unknown();
        uint8_t table[256 * 3] = {};
        CGColorSpaceGetColorTable(space, table);
        if (f.tiff) {   // its 16-bit entries (all the reds, the greens, the blues): ImageIO rounds v / 256, which is one off in the upper half
            const std::vector<uint32_t> map = tiff_numbers(*f.file, 320);
            const size_t each = map.size() / 3;
            for (size_t i = 0; i < std::min(n, each); ++i)
                for (size_t c = 0; c < 3; ++c) table[i * 3 + c] = uint8_t(map[c * each + i] >> 8);
        }
        rgb8.reserve(w * h * 3);
        for (size_t y = 0; y < h; ++y)
            for (size_t x = 0; x < w; ++x) {
                const uint8_t* c = table + size_t(data[y * l.stride + x]) * 3;
                rgb8.insert(rgb8.end(), c, c + 3);
            }
    } else if (model != kCGColorSpaceModelRGB && model != kCGColorSpaceModelMonochrome) {
        unknown();
    } else if (opened.bits == 16 && bits == 16 && plain) {
        unpack(data, l, rgb);
    } else if (opened.bits == 8 && bits == 8 && plain) {
        unpack(data, l, rgb8);
    } else if (opened.bits == 8 && packed == kCGImagePixelFormatRGB101010 && bpp == 32 && order == kCGBitmapByteOrder32Little && alpha_first) {
        rgb8.reserve(w * h * 3);
        for (size_t y = 0; y < h; ++y)
            for (size_t x = 0; x < w; ++x) {
                uint32_t v;
                std::memcpy(&v, data + y * l.stride + x * 4, 4);
                for (int shift = 20; shift >= 0; shift -= 10) rgb8.push_back(uint8_t(((v >> shift & 1023) * 255 + 511) / 1023));
            }
    } else {
        unknown();
    }
    if (f.flip) rgb8 = flip_pixels(rgb8, int(w), int(h), 3, f.flip);
}

}  // namespace otaru::raw
