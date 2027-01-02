#pragma once
// What the tests ask of WIC on Windows, on a Mac from ImageIO, with none of OTARU's own code: a written file's codes and density, and files of
// kinds the exporter does not write
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <type_traits>
#include <vector>

namespace picture {

struct Release {
    void operator()(CFTypeRef p) const { CFRelease(p); }
};
template <class T>
using Cf = std::unique_ptr<std::remove_pointer_t<T>, Release>;   // what a Create or Copy function gave

inline Cf<CFURLRef> url(const std::filesystem::path& p) {
    return Cf<CFURLRef>(CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(p.c_str()), CFIndex(p.string().size()), false));
}

struct Codes {   // tightly packed as WIC gives them: 8 bits B G R, 16 bits R G B in the machine's order
    int w = 0, h = 0, bits = 0;   // 0: not read
    double dpi = 0;
    std::vector<uint8_t> px;
};
inline Codes read(const std::filesystem::path& file) {
    const Cf<CGImageSourceRef> src(CGImageSourceCreateWithURL(url(file).get(), nullptr));
    const Cf<CGImageRef> image(src ? CGImageSourceCreateImageAtIndex(src.get(), 0, nullptr) : nullptr);
    const Cf<CFDictionaryRef> says(src ? CGImageSourceCopyPropertiesAtIndex(src.get(), 0, nullptr) : nullptr);
    const Cf<CFDataRef> data(image ? CGDataProviderCopyData(CGImageGetDataProvider(image.get())) : nullptr);
    if (!data || !says) return {};
    const size_t each = CGImageGetBitsPerComponent(image.get()) / 8, step = CGImageGetBitsPerPixel(image.get()) / 8, row = CGImageGetBytesPerRow(image.get());
    const CGImageByteOrderInfo order = CGImageGetByteOrderInfo(image.get());
    const bool swapped = each == 2 && order != kCGImageByteOrder16Little;   // else the high byte is first
    if ((each != 1 && each != 2) || step < 3 * each || order == kCGImageByteOrder32Little || order == kCGImageByteOrder32Big) return {};
    Codes c;
    c.w = int(CGImageGetWidth(image.get())), c.h = int(CGImageGetHeight(image.get())), c.bits = int(each * 8);
    if (const void* n = CFDictionaryGetValue(says.get(), kCGImagePropertyDPIWidth)) CFNumberGetValue(CFNumberRef(n), kCFNumberDoubleType, &c.dpi);
    c.px.reserve(size_t(c.w) * size_t(c.h) * 3 * each);
    for (int y = 0; y < c.h; ++y)
        for (int x = 0; x < c.w; ++x) {
            const uint8_t* p = CFDataGetBytePtr(data.get()) + size_t(y) * row + size_t(x) * step;
            if (each == 1) c.px.insert(c.px.end(), {p[2], p[1], p[0]});
            else for (size_t i = 0; i < 6; ++i) c.px.push_back(p[swapped ? i ^ 1 : i]);
        }
    return c;
}

// A picture of these codes in a file of the kind `type` ("public.png"). palette: 0xRRGGBB, the codes are its indices. false: not written.
inline bool write(const std::filesystem::path& file, CFStringRef type, int w, int h, size_t bits, size_t channels, size_t row, CGBitmapInfo info,
                  const std::vector<uint8_t>& px, const std::vector<uint32_t>* palette = nullptr) {
    Cf<CGColorSpaceRef> space(channels == 1 ? CGColorSpaceCreateDeviceGray() : (info & kCGBitmapAlphaInfoMask) == kCGImageAlphaNone && channels == 4
                                                                                  ? CGColorSpaceCreateDeviceCMYK() : CGColorSpaceCreateDeviceRGB());
    if (palette) {
        std::vector<uint8_t> table;
        for (uint32_t c : *palette) table.insert(table.end(), {uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)});
        const Cf<CGColorSpaceRef> rgb(CGColorSpaceCreateDeviceRGB());
        space.reset(CGColorSpaceCreateIndexed(rgb.get(), palette->size() - 1, table.data()));
    }
    const Cf<CFDataRef> data(CFDataCreate(nullptr, px.data(), CFIndex(px.size())));
    const Cf<CGDataProviderRef> from(CGDataProviderCreateWithCFData(data.get()));
    const Cf<CGImageRef> image(CGImageCreate(size_t(w), size_t(h), bits, bits * channels, row, space.get(), info, from.get(), nullptr, false, kCGRenderingIntentDefault));
    const Cf<CGImageDestinationRef> to(CGImageDestinationCreateWithURL(url(file).get(), type, 1, nullptr));
    if (!image || !to) return false;
    CGImageDestinationAddImage(to.get(), image.get(), nullptr);
    return CGImageDestinationFinalize(to.get());
}

}  // namespace picture
