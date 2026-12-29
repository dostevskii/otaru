// app_watermark (plan 16b task 3, P16b-R14..R19): the PNG reader's refusals, the colour handling into each export space, the
// resample, the placement and the over blend. Qt reads the PNG; no window, no GPU. Test PNGs are made here, under the working
// folder (never a user's file).
#include <QColor>
#include <QColorSpace>
#include <QRgba64>
#include <QImage>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "app/watermark.hpp"
#include "engine/baked.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

fs::path folder() {
    const fs::path d = fs::current_path() / "app_watermark_test";
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

bool save(const QImage& img, const fs::path& p) { return img.save(QString::fromStdWString(p.wstring()), "PNG"); }

WatermarkPng solid(int w, int h, int r, int g, int b, int a) {
    WatermarkPng p;
    p.w = w, p.h = h;
    for (int i = 0; i < w * h; ++i) p.rgba.insert(p.rgba.end(), {uint8_t(r), uint8_t(g), uint8_t(b), uint8_t(a)});
    return p;
}

const float* at(const WatermarkLayer& l, int x, int y) { return &l.rgba[(size_t(y - l.y) * l.w + size_t(x - l.x)) * 4]; }

}  // namespace

int main() {
    const fs::path dir = folder();
    // --- the reader's refusals (R14: a PNG, or an error)
    CHECK(!load_watermark_png(dir / "missing.png"));
    {
        std::ofstream(dir / "text.png") << "this is not a PNG";
        CHECK(!load_watermark_png(dir / "text.png"));
        QImage jpg(8, 8, QImage::Format_RGB32);
        jpg.fill(Qt::red);
        CHECK(jpg.save(QString::fromStdWString((dir / "jpeg_named.png").wstring()), "JPG") || true);   // a JPEG under a .png name
        if (fs::exists(dir / "jpeg_named.png")) CHECK(!load_watermark_png(dir / "jpeg_named.png"));
        std::ofstream(dir / "empty.png").close();
        CHECK(!load_watermark_png(dir / "empty.png"));
        QImage wide(kWatermarkPngMaxSide + 1, 1, QImage::Format_ARGB32);
        wide.fill(Qt::white);
        CHECK(save(wide, dir / "wide.png"));
        CHECK(!load_watermark_png(dir / "wide.png"));   // a side over the limit: refused from the header
        QImage big(4100, 4100, QImage::Format_ARGB32);   // > 4096 x 4096 px, a solid colour (a small file)
        big.fill(Qt::white);
        CHECK(save(big, dir / "big.png"));
        CHECK(!load_watermark_png(dir / "big.png"));
        CHECK(!load_watermark_png(dir));                 // a folder
    }
    // --- what it reads: RGBA straight, greyscale and palette PNGs as RGBA
    {
        QImage rgba(2, 1, QImage::Format_ARGB32);   // straight alpha
        rgba.setPixel(0, 0, qRgba(200, 100, 50, 128));
        rgba.setPixel(1, 0, qRgba(0, 255, 0, 255));
        CHECK(save(rgba, dir / "rgba.png"));
        const auto p = load_watermark_png(dir / "rgba.png");
        CHECK(p && p->w == 2 && p->h == 1 && p->rgba.size() == 8);
        if (p) {
            CHECK(p->rgba[0] == 200 && p->rgba[1] == 100 && p->rgba[2] == 50 && p->rgba[3] == 128);   // not premultiplied
            CHECK(p->rgba[4] == 0 && p->rgba[5] == 255 && p->rgba[6] == 0 && p->rgba[7] == 255);
        }
        QImage grey(3, 2, QImage::Format_Grayscale8);
        grey.fill(QColor(90, 90, 90));
        CHECK(save(grey, dir / "grey.png"));
        const auto g = load_watermark_png(dir / "grey.png");
        CHECK(g && g->w == 3 && g->h == 2 && g->rgba[0] == 90 && g->rgba[1] == 90 && g->rgba[2] == 90 && g->rgba[3] == 255);
        QImage pal(2, 2, QImage::Format_Indexed8);
        pal.setColorTable({qRgb(255, 0, 0), qRgb(0, 0, 255)});
        pal.fill(1);
        CHECK(save(pal, dir / "pal.png"));
        const auto q = load_watermark_png(dir / "pal.png");
        CHECK(q && q->rgba[0] == 0 && q->rgba[2] == 255 && q->rgba[3] == 255);
    }

    // --- an embedded Display P3 profile is converted to sRGB (the codes (200, 100, 50) of P3 are (215, 93, 31) in sRGB: computed apart from Qt, from
    //     the P3 and sRGB primaries); and a 16-bit PNG reads as 8-bit RGBA (the high byte)
    {
        QImage p3(2, 2, QImage::Format_RGB32);
        p3.setColorSpace(QColorSpace(QColorSpace::DisplayP3));
        p3.fill(qRgb(200, 100, 50));
        CHECK(save(p3, dir / "p3.png"));
        const auto p = load_watermark_png(dir / "p3.png");
        CHECK(p && p->w == 2 && p->h == 2);
        if (p) {
            CHECK(std::abs(int(p->rgba[0]) - 215) <= 3 && std::abs(int(p->rgba[1]) - 93) <= 3 && std::abs(int(p->rgba[2]) - 31) <= 3);   // converted
            CHECK(std::abs(int(p->rgba[0]) - 200) > 8);   // and not the raw codes
        }
        QImage plain(2, 2, QImage::Format_RGB32);   // no profile: sRGB, the codes as they are
        plain.fill(qRgb(200, 100, 50));
        CHECK(save(plain, dir / "plain.png"));
        const auto q = load_watermark_png(dir / "plain.png");
        CHECK(q && q->rgba[0] == 200 && q->rgba[1] == 100 && q->rgba[2] == 50);

        QImage deep(2, 1, QImage::Format_RGBA64);
        auto* px = reinterpret_cast<QRgba64*>(deep.scanLine(0));
        px[0] = QRgba64::fromRgba64(0x8000, 0x4000, 0xFFFF, 0x4000);
        px[1] = QRgba64::fromRgba64(0x0000, 0xFFFF, 0x1234, 0xFFFF);
        CHECK(save(deep, dir / "deep.png"));
        {   // the file really is 16 bits a channel (the IHDR bit depth byte, offset 24)
            std::ifstream f(dir / "deep.png", std::ios::binary);
            char hdr[26] = {};
            f.read(hdr, 26);
            CHECK(f.gcount() == 26 && hdr[24] == 16);
        }
        const auto d = load_watermark_png(dir / "deep.png");
        CHECK(d && d->w == 2 && d->h == 1 && d->rgba.size() == 8);
        if (d) {
            CHECK(std::abs(int(d->rgba[0]) - 128) <= 1 && std::abs(int(d->rgba[1]) - 64) <= 1 && d->rgba[2] == 255 && std::abs(int(d->rgba[3]) - 64) <= 1);
            CHECK(d->rgba[4] == 0 && d->rgba[5] == 255 && std::abs(int(d->rgba[6]) - 0x12) <= 1 && d->rgba[7] == 255);
        }
    }

    const Baked baked = load_baked(data_root());
    const PxSize frame{200, 100};
    ExportWatermark wm;
    wm.pos = WmPos::TopLeft;
    wm.x = wm.y = 0;
    wm.size = 0;   // the PNG's own px

    // --- colour (R19): sRGB code -> linear -> the output space's primaries -> its transfer function; alpha kept
    {
        const WatermarkLayer white = make_watermark_layer(solid(32, 16, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK(white.w == 32 && white.h == 16 && white.frame_w == 200 && white.frame_h == 100);
        for (int c = 0; c < 4; ++c) CHECK_NEAR(at(white, 5, 5)[c], 1.0, 1e-6);
        const WatermarkLayer grey = make_watermark_layer(solid(32, 16, 128, 128, 128, 255), wm, frame, baked, ExportSpace::sRGB);
        for (int c = 0; c < 3; ++c) CHECK_NEAR(at(grey, 3, 3)[c], 128 / 255.0, 2e-4);   // sRGB -> sRGB: the same code
        for (const ExportSpace sp : {ExportSpace::DisplayP3, ExportSpace::AdobeRGB, ExportSpace::ProPhotoRGB}) {
            const WatermarkLayer l = make_watermark_layer(solid(32, 16, 255, 255, 255, 255), wm, frame, baked, sp);
            for (int c = 0; c < 3; ++c) CHECK_NEAR(at(l, 1, 1)[c], 1.0, 2e-3);   // white stays white (the white points agree)
            const WatermarkLayer n = make_watermark_layer(solid(32, 16, 128, 128, 128, 255), wm, frame, baked, sp);
            CHECK_NEAR(at(n, 1, 1)[0], at(n, 1, 1)[1], 2e-3);                      // grey stays neutral
            CHECK_NEAR(at(n, 1, 1)[1], at(n, 1, 1)[2], 2e-3);
        }
        // sRGB red in Display P3 is (0.9175, 0.2003, 0.1386) in the P3 code values (the same transfer curve)
        const WatermarkLayer red = make_watermark_layer(solid(32, 16, 255, 0, 0, 255), wm, frame, baked, ExportSpace::DisplayP3);
        CHECK_NEAR(at(red, 1, 1)[0], 0.9175, 3e-3);
        CHECK_NEAR(at(red, 1, 1)[1], 0.2003, 3e-3);
        CHECK_NEAR(at(red, 1, 1)[2], 0.1386, 3e-3);
        const WatermarkLayer red_srgb = make_watermark_layer(solid(32, 16, 255, 0, 0, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK_NEAR(at(red_srgb, 1, 1)[0], 1.0, 1e-6);
        CHECK_NEAR(at(red_srgb, 1, 1)[1], 0.0, 1e-6);
        // an sRGB colour outside a smaller space (sRGB green in Adobe RGB is inside; sRGB's blue-ish in ProPhoto too): clipped to 0..1
        for (const float v : make_watermark_layer(solid(8, 8, 0, 255, 0, 255), wm, frame, baked, ExportSpace::AdobeRGB).rgba)
            CHECK(v >= 0 && v <= 1);
    }
    // --- alpha and opacity (R18): a = PNG alpha * opacity
    {
        const WatermarkPng half = solid(16, 16, 255, 255, 255, 128);
        const WatermarkLayer l = make_watermark_layer(half, wm, frame, baked, ExportSpace::sRGB);
        CHECK_NEAR(at(l, 2, 2)[3], 128 / 255.0, 1e-6);
        CHECK_NEAR(at(l, 2, 2)[0], 1.0, 1e-5);   // the colour is straight, not multiplied by a
        wm.opacity = 50;
        const WatermarkLayer h = make_watermark_layer(half, wm, frame, baked, ExportSpace::sRGB);
        CHECK_NEAR(at(h, 2, 2)[3], 0.5 * 128 / 255.0, 1e-6);
        wm.opacity = 0;
        CHECK(make_watermark_layer(half, wm, frame, baked, ExportSpace::sRGB).w == 0);   // nothing to draw
        wm.opacity = 100;
    }
    // --- resize: linear light, premultiplied; a size ratio of the short side; no dark fringe at a transparent edge
    {
        wm.size = 0.2;   // 20 px of the short side 100
        const WatermarkLayer l = make_watermark_layer(solid(64, 32, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK(l.w == 20 && l.h == 10);
        for (const float v : l.rgba) CHECK_NEAR(v, 1.0, 1e-5);
        WatermarkPng edge = solid(64, 64, 255, 255, 255, 255);   // left half opaque white, right half transparent BLACK
        for (int y = 0; y < 64; ++y)
            for (int x = 32; x < 64; ++x) {
                uint8_t* p = &edge.rgba[(size_t(y) * 64 + size_t(x)) * 4];
                p[0] = p[1] = p[2] = p[3] = 0;
            }
        wm.size = 0.3;   // 30 px: a downscale
        const WatermarkLayer e = make_watermark_layer(edge, wm, frame, baked, ExportSpace::sRGB);
        bool partial = false;
        for (int x = 0; x < e.w; ++x) {
            const float* p = at(e, x, 5);
            if (p[3] > 0.01f) CHECK_NEAR(p[0], 1.0, 1e-4);   // wherever there is coverage the colour is white
            if (p[3] > 0.01f && p[3] < 0.99f) partial = true;
        }
        CHECK(partial);   // the edge really is soft
        wm.size = 0;
    }
    // --- the resample is in LINEAR light: a black / white checker (columns) of 1 px, made 4x smaller, averages to linear 0.5, which is the sRGB code 0.735
    //     (a gamma-space average would be 0.5)
    {
        WatermarkPng chk = solid(64, 32, 0, 0, 0, 255);
        for (int y = 0; y < 32; ++y)
            for (int x = 1; x < 64; x += 2) {
                uint8_t* p = &chk.rgba[(size_t(y) * 64 + size_t(x)) * 4];
                p[0] = p[1] = p[2] = 255;
            }
        ExportWatermark w2;
        w2.pos = WmPos::TopLeft, w2.x = w2.y = 0, w2.size = 0.16;   // 16 px of the short side 100: 4 source columns per output pixel
        const WatermarkLayer l = make_watermark_layer(chk, w2, frame, baked, ExportSpace::sRGB);
        CHECK(l.w == 16 && l.h == 8);
        for (int x = 4; x < 12; ++x) {
            const float v = at(l, x, 4)[1];
            CHECK_NEAR(v, 0.735, 0.03);   // not 0.5
            CHECK(std::abs(v - 0.5) > 0.2);
        }
    }
    // --- placement (R15, R16) and the clip to the frame
    {
        wm.pos = WmPos::BottomRight;
        wm.x = 0.05, wm.y = 0.1;   // 10 px of 200, 10 px of 100
        const WatermarkLayer l = make_watermark_layer(solid(40, 20, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK(l.x == 150 && l.y == 70 && l.w == 40 && l.h == 20);
        wm.pos = WmPos::BottomCentre;
        const WatermarkLayer c = make_watermark_layer(solid(40, 20, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK(c.x == 80 && c.y == 70);
        wm.pos = WmPos::TopRight;
        wm.x = 1, wm.y = 0;   // pushed entirely off the left edge: 200 - 40 - 200 = -40 .. 0: nothing left
        CHECK(make_watermark_layer(solid(40, 20, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB).w == 0);
        wm.x = 0.9;           // 180 px from the right: x = -20 .. 20: clipped to 20 px
        const WatermarkLayer cl = make_watermark_layer(solid(40, 20, 255, 255, 255, 255), wm, frame, baked, ExportSpace::sRGB);
        CHECK(cl.x == 0 && cl.w == 20 && cl.h == 20);
        wm.pos = WmPos::TopLeft;
        wm.x = wm.y = 0;
    }
    // --- the over blend in the file's encoded values; exposure cannot reach it (frame 64 x 64, the mark 20 x 20 at the top left)
    {
        const PxSize f64{64, 64};
        const WatermarkLayer l = make_watermark_layer(solid(20, 20, 255, 255, 255, 128), wm, f64, baked, ExportSpace::sRGB);
        CHECK(l.w == 20 && l.h == 20);
        std::vector<float> bg(64 * 64 * 3, 0.2f), bright(64 * 64 * 3, 0.9f);
        composite_watermark(bg, 64, 64, l);
        composite_watermark(bright, 64, 64, l);
        const float a = 128 / 255.f;
        CHECK_NEAR(bg[0], 1 * a + 0.2f * (1 - a), 1e-6);                   // out = mark * a + out * (1 - a)
        CHECK_NEAR(bright[0], 1 * a + 0.9f * (1 - a), 1e-6);
        const size_t outside = (size_t(30) * 64 + 30) * 3;
        CHECK(bg[outside] == 0.2f && bright[outside] == 0.9f);             // outside the mark: untouched
        const WatermarkLayer solid_l = make_watermark_layer(solid(20, 20, 200, 30, 90, 255), wm, f64, baked, ExportSpace::sRGB);
        std::vector<float> under_a(64 * 64 * 3, 0.0f), under_b(64 * 64 * 3, 0.77f);   // two very different exposures behind it
        composite_watermark(under_a, 64, 64, solid_l);
        composite_watermark(under_b, 64, 64, solid_l);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x)
                for (int c = 0; c < 3; ++c) CHECK(under_a[(size_t(y) * 64 + x) * 3 + c] == under_b[(size_t(y) * 64 + x) * 3 + c]);   // a = 1: identical
        CHECK_NEAR(under_a[0], 200 / 255.0, 1e-5);   // sRGB into sRGB keeps the code
        std::vector<float> none(64 * 64 * 3, 0.3f);
        composite_watermark(none, 64, 64, WatermarkLayer{64, 64, 0, 0, 0, 0, {}});   // empty layer: nothing
        CHECK(none[0] == 0.3f);
        bool threw = false;
        try {
            composite_watermark(none, 64, 64, make_watermark_layer(solid(20, 20, 255, 255, 255, 255), wm, {128, 128}, baked, ExportSpace::sRGB));
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);   // a layer made for another file size is refused
    }
    return check_result();
}
