#include "app/watermark.hpp"

#include <QColorSpace>
#include <QImage>
#include <QImageReader>
#include <QString>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "engine/colormath.hpp"
#include "engine/lut_bake.hpp"

namespace otaru::app {

std::optional<WatermarkPng> load_watermark_png(const std::filesystem::path& file) {
    QImageReader r(QString::fromStdWString(file.wstring()), "png");   // the format is forced: a JPEG renamed .png is refused
    r.setAutoTransform(false);
    if (!r.canRead()) return std::nullopt;
    const QSize sz = r.size();
    if (sz.width() < 1 || sz.height() < 1 || sz.width() > kWatermarkPngMaxSide || sz.height() > kWatermarkPngMaxSide ||
        1LL * sz.width() * sz.height() > kWatermarkPngMaxPixels)
        return std::nullopt;
    QImage img = r.read();
    if (img.isNull()) return std::nullopt;
    if (img.colorSpace().isValid() && img.colorSpace() != QColorSpace(QColorSpace::SRgb)) img.convertToColorSpace(QColorSpace::SRgb);
    img = img.convertToFormat(QImage::Format_RGBA8888);   // straight alpha
    if (img.isNull()) return std::nullopt;
    WatermarkPng p;
    p.w = img.width(), p.h = img.height();
    p.rgba.resize(size_t(p.w) * p.h * 4);
    for (int y = 0; y < p.h; ++y) std::copy_n(img.constScanLine(y), size_t(p.w) * 4, p.rgba.begin() + ptrdiff_t(y) * p.w * 4);
    return p;
}

namespace {

LutSpace lut_space_of(ExportSpace s) {
    switch (s) {
        case ExportSpace::sRGB: return LutSpace::Srgb;
        case ExportSpace::DisplayP3: return LutSpace::DisplayP3;
        case ExportSpace::AdobeRGB: return LutSpace::AdobeRgb;
        case ExportSpace::ProPhotoRGB: return LutSpace::ProPhoto;
        case ExportSpace::Rec709G24: return LutSpace::Rec709G24;
    }
    throw std::invalid_argument("not an export space");
}

// One axis of the tent resample: for output i, the source taps and their weights (summing to 1).
struct Taps {
    std::vector<int> first, count;
    std::vector<size_t> at;   // where output i's weights start in w
    std::vector<float> w;   // count[i] weights each, back to back
};
Taps make_taps(int src, int dst) {
    Taps t;
    const double scale = double(src) / dst, support = std::max(1.0, scale);
    for (int i = 0; i < dst; ++i) {
        const double c = (i + 0.5) * scale;
        const int lo = std::max(0, int(std::floor(c - support))), hi = std::min(src - 1, int(std::ceil(c + support)));
        t.first.push_back(lo);
        t.at.push_back(t.w.size());
        double sum = 0;
        const size_t at = t.w.size();
        for (int j = lo; j <= hi; ++j) {
            const double v = std::max(0.0, 1.0 - std::abs(j + 0.5 - c) / support);
            t.w.push_back(float(v));
            sum += v;
        }
        if (sum <= 0) {   // no tap inside the tent (cannot happen for support >= 1, kept for the edge)
            t.w.resize(at);
            t.w.push_back(1.f);
            t.first.back() = std::clamp(int(c), 0, src - 1);
            sum = 1;
        }
        for (size_t k = at; k < t.w.size(); ++k) t.w[k] = float(t.w[k] / sum);
        t.count.push_back(int(t.w.size() - at));
    }
    return t;
}

const std::vector<float>& srgb_to_linear() {
    static const std::vector<float> lut = [] {
        std::vector<float> l(256);
        for (int i = 0; i < 256; ++i) l[size_t(i)] = float(lut_decode(LutSpace::Srgb, i / 255.0));
        return l;
    }();
    return lut;
}

}  // namespace

SpaceConversion::SpaceConversion(ExportSpace space, const Baked& baked) : space_(space), out_(lut_space_of(space)) {
    const ColourSpace from = lut_colour_space(LutSpace::Srgb, baked), to = lut_colour_space(out_, baked);
    // into sRGB no conversion at all (the baked 4-decimal matrices do not multiply to exactly 1)
    m_ = space == ExportSpace::sRGB
             ? Mat3{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}}
             : to.xyz_to_rgb * von_kries(baked.cat02, xy_to_XYZ(from.whitepoint), xy_to_XYZ(to.whitepoint)) * from.rgb_to_xyz;
}

std::array<float, 3> SpaceConversion::encode(const Vec3& linear_srgb) const {
    const Vec3 lin = m_ * linear_srgb;
    std::array<float, 3> o{};
    for (int c = 0; c < 3; ++c) o[size_t(c)] = float(lut_encode(out_, std::clamp(lin[size_t(c)], 0.0, 1.0)));
    return o;
}

std::array<float, 3> SpaceConversion::operator()(const uint8_t* srgb) const {
    if (space_ == ExportSpace::sRGB) return {srgb[0] / 255.f, srgb[1] / 255.f, srgb[2] / 255.f};
    const std::vector<float>& lut = srgb_to_linear();
    return encode({lut[srgb[0]], lut[srgb[1]], lut[srgb[2]]});
}

WatermarkLayer make_watermark_layer(const WatermarkPng& png, const ExportWatermark& wm, PxSize frame, const Baked& baked,
                                    ExportSpace space) {
    WatermarkLayer layer;
    layer.frame_w = frame.w, layer.frame_h = frame.h;
    const PxSize mark = watermark_px(wm.size, {png.w, png.h}, frame);
    const double opacity = std::clamp(wm.opacity, 0, 100) / 100.0;
    if (mark.w < 1 || opacity <= 0) return layer;
    const PxRect at = watermark_rect(wm, mark, frame);
    const int x0 = std::max(at.x, 0), y0 = std::max(at.y, 0), x1 = std::min(at.x + at.w, frame.w), y1 = std::min(at.y + at.h, frame.h);
    if (x1 <= x0 || y1 <= y0) return layer;

    // source: linear light, premultiplied by alpha (so the resample neither fringes nor darkens the edge)
    const std::vector<float>& lut = srgb_to_linear();
    std::vector<float> src(size_t(png.w) * png.h * 4);
    for (size_t i = 0; i < size_t(png.w) * png.h; ++i) {
        const float a = png.rgba[i * 4 + 3] / 255.f;
        for (int c = 0; c < 3; ++c) src[i * 4 + size_t(c)] = lut[png.rgba[i * 4 + size_t(c)]] * a;
        src[i * 4 + 3] = a;
    }
    const Taps tx = make_taps(png.w, mark.w), ty = make_taps(png.h, mark.h);
    std::vector<float> mid(size_t(mark.w) * png.h * 4, 0.f);   // horizontal pass
    for (int y = 0; y < png.h; ++y)
        for (int x = 0; x < mark.w; ++x) {
            float* o = &mid[(size_t(y) * mark.w + x) * 4];
            for (int k = 0; k < tx.count[size_t(x)]; ++k) {
                const float w = tx.w[tx.at[size_t(x)] + size_t(k)];
                const float* in = &src[(size_t(y) * png.w + size_t(tx.first[size_t(x)] + k)) * 4];
                for (int c = 0; c < 4; ++c) o[c] += w * in[c];
            }
        }
    // vertical pass, only for the rows that stay in the frame, then un-premultiply, the colour space and the encoding
    const SpaceConversion to(space, baked);
    layer.x = x0, layer.y = y0, layer.w = x1 - x0, layer.h = y1 - y0;
    layer.rgba.resize(size_t(layer.w) * layer.h * 4);
    std::vector<float> row(size_t(mark.w) * 4);
    for (int y = y0; y < y1; ++y) {
        const int my = y - at.y;
        std::fill(row.begin(), row.end(), 0.f);
        for (int k = 0; k < ty.count[size_t(my)]; ++k) {
            const float w = ty.w[ty.at[size_t(my)] + size_t(k)];
            const float* in = &mid[size_t(ty.first[size_t(my)] + k) * mark.w * 4];
            for (size_t i = 0; i < row.size(); ++i) row[i] += w * in[i];
        }
        for (int x = x0; x < x1; ++x) {
            const float* p = &row[size_t(x - at.x) * 4];
            float* o = &layer.rgba[(size_t(y - y0) * layer.w + size_t(x - x0)) * 4];
            double a = std::clamp(double(p[3]), 0.0, 1.0);
            if (a > 0.999999) a = 1;   // a fully opaque pixel is exactly the PNG's, whatever the filter's rounding
            if (a > 0) {
                const std::array<float, 3> v = to.encode({p[0] / a, p[1] / a, p[2] / a});
                std::copy(v.begin(), v.end(), o);
            } else {
                o[0] = o[1] = o[2] = 0;
            }
            o[3] = float(a * opacity);
        }
    }
    return layer;
}

void composite_watermark(std::span<float> rgb, int w, int h, const WatermarkLayer& layer) {
    if (layer.frame_w != w || layer.frame_h != h || rgb.size() != size_t(w) * h * 3)
        throw std::invalid_argument("composite_watermark: the layer was made for another size");
    for (int y = 0; y < layer.h; ++y)
        for (int x = 0; x < layer.w; ++x) {
            const float* m = &layer.rgba[(size_t(y) * layer.w + size_t(x)) * 4];
            float* o = &rgb[(size_t(layer.y + y) * w + size_t(layer.x + x)) * 3];
            const float a = m[3];
            if (a <= 0) continue;
            for (int c = 0; c < 3; ++c) o[c] = a >= 1 ? m[c] : m[c] * a + o[c] * (1 - a);
        }
}

}  // namespace otaru::app
