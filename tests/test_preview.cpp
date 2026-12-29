// test_preview: two resolutions (P5-R6, P5-R7).
// No arguments (oracle-free): preview_size, the GPU area downscale (engine/downscale.hpp) against a CPU double area
// average, and Pipeline::set_input_downscaled on the bitexact scene: the preview renders its own pixel size with the
// pixel-unit scanner parameters divided by k, and a preview and a full pipeline mixed on one context keep their caches
// apart.
// `photos <raw_dir> <out_dir>` (LABELS slow): per photo, stochastic effects off and default settings, the preview
// rgb_out at long sides 3000 and 2400 and its reference (the full render's rgb_out made linear, area-averaged in double
// and encoded again) as npy files for tools/oracle/compare_rgb.py; with the grain on (glare off), the noise of three
// flat crops at 3000 against the area-averaged noise of the full render (research Q8.1), a regression guard (Ruling
// T10-4, re-baselined 2026-11-20 for the 28bf883 grain): per channel sigma ratio in [0.78, 1.15], lag-1
// autocorrelation difference (x and y) in [-0.05, +0.18]. The
// same crops at 2400 are printed only. The grain-on crops at 3000 (preview, area-averaged full render) are written for
// the eye check. Then each photo's app-default look (look_render) to the same folder.
// `look <out_dir> <raw>...` (look_cc0, LABELS slow): look_render for each RAW (P10-R10).
#include "check.hpp"
#include "scene.hpp"
#include "engine/autoexposure.hpp"
#include "engine/baked.hpp"
#include "engine/downscale.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "export/png.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

using namespace otaru;

using Fn = double (*)(double);

// Exact area average in double, separable (rows first), as the research's p5bench: output o of n -> m samples covers
// [o f, (o + 1) f) with f = n / m, input i weighs its overlap / f. f maps the input values, g the outputs (none: identity).
std::vector<float> area_cpu(std::span<const float> in, int w, int h, int w2, int h2, Fn f = nullptr, Fn g = nullptr) {
    struct Taps {
        std::vector<int> start;
        std::vector<std::vector<double>> w;
    };
    const auto taps = [](int n, int m) {
        Taps t;
        const double f = double(n) / m;
        for (int o = 0; o < m; ++o) {
            const double a = o * f, b = (o + 1) * f;
            const int i0 = int(std::floor(a)), i1 = std::min(n, int(std::ceil(b)));
            std::vector<double> w;
            for (int i = i0; i < i1; ++i) w.push_back((std::min(b, double(i + 1)) - std::max(a, double(i))) / f);
            t.start.push_back(i0);
            t.w.push_back(std::move(w));
        }
        return t;
    };
    const Taps tx = taps(w, w2), ty = taps(h, h2);
    std::vector<double> tmp(size_t(w2) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int ox = 0; ox < w2; ++ox)
            for (int c = 0; c < 3; ++c) {
                double s = 0;
                for (size_t k = 0; k < tx.w[size_t(ox)].size(); ++k) {
                    const double v = in[(size_t(y) * size_t(w) + size_t(tx.start[size_t(ox)]) + k) * 3 + size_t(c)];
                    s += tx.w[size_t(ox)][k] * (f ? f(v) : v);
                }
                tmp[(size_t(y) * size_t(w2) + size_t(ox)) * 3 + size_t(c)] = s;
            }
    std::vector<float> out(size_t(w2) * size_t(h2) * 3);
    for (int oy = 0; oy < h2; ++oy)
        for (int x = 0; x < w2; ++x)
            for (int c = 0; c < 3; ++c) {
                double s = 0;
                for (size_t k = 0; k < ty.w[size_t(oy)].size(); ++k)
                    s += ty.w[size_t(oy)][k] * tmp[((size_t(ty.start[size_t(oy)]) + k) * size_t(w2) + size_t(x)) * 3 + size_t(c)];
                out[(size_t(oy) * size_t(w2) + size_t(x)) * 3 + size_t(c)] = float(g ? g(s) : s);
            }
    return out;
}

// sRGB decode and encode, odd extension for negative values: -f(-v).
double eotf(double v) {
    const double a = std::abs(v);
    return std::copysign(a <= 0.04045 ? a / 12.92 : std::pow((a + 0.055) / 1.055, 2.4), v);
}
double oetf(double v) {
    const double a = std::abs(v);
    return std::copysign(a <= 0.0031308 ? a * 12.92 : 1.055 * std::pow(a, 1 / 2.4) - 0.055, v);
}

// in (H*W*3) through Downscale on the GPU, read back.
std::vector<float> gpu_down(gpu::Context& ctx, Downscale& ds, std::span<const float> in, int w, int h, int w2, int h2) {
    gpu::Buffer stage(ctx, in.size_bytes());
    std::memcpy(stage.data(), in.data(), in.size_bytes());
    gpu::Buffer din(ctx, in.size_bytes(), gpu::Memory::Device);
    const size_t n = size_t(w2) * size_t(h2) * 3;
    gpu::Buffer dout(ctx, n * sizeof(float), gpu::Memory::Device), back(ctx, n * sizeof(float));
    gpu::copy_buffer(ctx, stage, din, in.size_bytes());
    ds.apply(din, w, h, dout, w2, h2);
    gpu::copy_buffer(ctx, dout, back, n * sizeof(float));
    const auto* p = static_cast<const float*>(back.data());
    return std::vector<float>(p, p + n);
}

double max_rel(std::span<const float> a, std::span<const float> b) {
    double m = 0;
    for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::abs(double(a[i]) - double(b[i])) / std::abs(double(b[i])));
    return m;
}

int unit() {
    CHECK((preview_size(4256, 2848, 3000) == std::pair{3000, 2008}));
    CHECK((preview_size(2848, 4256, 3000) == std::pair{2008, 3000}));
    CHECK((preview_size(1024, 683, 4000) == std::pair{1024, 683}));
    CHECK((preview_size(7, 1, 3) == std::pair{3, 1}));   // the short side never rounds to 0
    bool threw = false;
    try {
        preview_size(10, 10, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    gpu::Context ctx(true);
    {
        Downscale ds(ctx);
        {   // a constant stays constant
            const std::vector<float> in(size_t(517) * 301 * 3, 0.37f);
            const std::vector<float> out = gpu_down(ctx, ds, in, 517, 301, 400, 233);
            double m = 0;
            for (float v : out) m = std::max(m, std::abs(double(v) - 0.37) / 0.37);
            std::printf("constant 517x301 -> 400x233: max relative deviation %.3g\n", m);
            CHECK(m <= 1e-6);
        }
        {   // factor 2: the 2x2 mean
            const int w = 512, h = 342;
            const std::vector<float> in = scene(w, h);
            const std::vector<float> out = gpu_down(ctx, ds, in, w, h, w / 2, h / 2);
            std::vector<float> ref(out.size());
            for (int y = 0; y < h / 2; ++y)
                for (int x = 0; x < w / 2; ++x)
                    for (int c = 0; c < 3; ++c) {
                        double s = 0;
                        for (int dy = 0; dy < 2; ++dy)
                            for (int dx = 0; dx < 2; ++dx) s += in[(size_t(2 * y + dy) * w + size_t(2 * x + dx)) * 3 + size_t(c)];
                        ref[(size_t(y) * size_t(w / 2) + size_t(x)) * 3 + size_t(c)] = float(s / 4);
                    }
            const double m = max_rel(out, ref);
            std::printf("factor 2, 512x342 -> 256x171: max relative difference to the 2x2 mean %.3g\n", m);
            CHECK(m <= 1e-6);
        }
        {   // 4256 -> 3000: the total times the area ratio is kept
            const int w = 4256, h = 2848;
            const auto [w2, h2] = preview_size(w, h, 3000);
            const std::vector<float> in = scene(w, h);
            const std::vector<float> out = gpu_down(ctx, ds, in, w, h, w2, h2);
            double si = 0, so = 0;
            for (float v : in) si += v;
            for (float v : out) so += v;
            const double want = si * (double(w2) * h2) / (double(w) * h);
            const double rel = std::abs(so - want) / want;
            std::printf("4256x2848 -> %dx%d: sum %.9g, input sum x area ratio %.9g, relative %.3g\n", w2, h2, so, want, rel);
            CHECK(rel <= 1e-5);
        }
        {   // against the CPU double area average, per pixel
            const std::vector<float> in = scene(517, 301);
            const double m = max_rel(gpu_down(ctx, ds, in, 517, 301, 400, 233), area_cpu(in, 517, 301, 400, 233));
            std::printf("517x301 -> 400x233 vs CPU double: max relative difference %.3g\n", m);
            CHECK(m <= 1e-5);
        }

        // Pipelines on the bitexact scene (1024x683 at the original pixel size: 35 mm over 4256 px would be smaller;
        // here every pixel size comes from the pipeline's own size).
        constexpr int kW = 1024, kH = 683, kL = 600;   // preview 600x400, k = 1024 / 600
        constexpr double kAe = 0.4;
        const Baked baked = load_baked(data_root());
        const std::vector<float> a = scene(kW, kH);
        std::vector<float> b = a;   // another photo of the same size
        for (float& v : b) v *= 0.5f;
        RenderSettings s;
        s.scanner_lens_blur = 1.5;   // both pixel-unit scanner parameters on
        s.ae_ev = kAe;               // the photo's stored AE
        const auto read = [](Pipeline& p) {
            std::vector<float> o(size_t(p.width()) * size_t(p.height()) * 3);
            p.read_output(o);
            return o;
        };
        // reference of a preview: a fresh Pipeline given the GPU-downscaled input on the host, the scanner parameters
        // divided by k and the pixel size of its own size (the default)
        const auto reference = [&](const std::vector<float>& in, int long_side) {
            const auto [w2, h2] = preview_size(kW, kH, long_side);
            const double k = double(kW) / w2;
            RenderSettings sk = s;
            sk.unsharp_sigma /= k;
            sk.scanner_lens_blur /= k;
            Pipeline p(ctx, baked);
            p.configure(sk);
            p.set_input(gpu_down(ctx, ds, in, kW, kH, w2, h2), w2, h2);
            p.render_gpu();
            return fnv1a64(read(p));
        };

        Pipeline full(ctx, baked), pv(ctx, baked);
        full.configure(s);
        pv.configure(s);
        threw = false;
        try {
            pv.set_input_downscaled(full, kL);   // full has no input yet
        } catch (const std::logic_error&) {
            threw = true;
        }
        CHECK(threw);
        full.set_input(a, kW, kH);
        full.render_gpu();
        const uint64_t full_a = fnv1a64(read(full));
        threw = false;
        try {
            full.set_input_downscaled(full, kL);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);

        // a long side >= the input's gives the full size and k = 1: the same bits as the full render
        pv.set_input_downscaled(full, 2000);
        CHECK(pv.width() == kW && pv.height() == kH);
        pv.render_gpu();
        CHECK(fnv1a64(read(pv)) == full_a);

        // the preview: own size, ae_ev from full, scanner parameters / k; the downscale goes into the render's submit
        const uint64_t sub0 = ctx.counters().submits;
        pv.set_input_downscaled(full, kL);
        CHECK(pv.width() == kL && pv.height() == 400);
        threw = false;
        try {
            pv.output();   // set_input_downscaled clears the last result (Ruling T4-2)
        } catch (const std::logic_error&) {
            threw = true;
        }
        CHECK(threw);
        pv.render_gpu();
        CHECK_EQ(ctx.counters().submits - sub0, uint64_t(1));   // P5-R2
        const uint64_t pv_a = fnv1a64(read(pv));
        const uint64_t ref_a = reference(a, kL);
        std::printf("preview %dx%d: hash %016llx reference %016llx\n", pv.width(), pv.height(),
                    static_cast<unsigned long long>(pv_a), static_cast<unsigned long long>(ref_a));
        CHECK(pv_a == ref_a);

        // a refused set_input_downscaled leaves the preview as it was: size, last output, input and caches
        const auto keeps = [&](const char* what, const char* msg, const std::function<void()>& call) {
            std::string err;
            try {
                call();
            } catch (const std::invalid_argument& e) {
                err = e.what();
            }
            std::printf("%s: %s\n", what, err.empty() ? "no throw" : err.c_str());
            CHECK(!err.empty() && err.find(msg) != std::string::npos);
            CHECK(pv.width() == kL && pv.height() == 400);
            CHECK(fnv1a64(read(pv)) == pv_a);   // output() still holds the last render
            pv.render_gpu();
            CHECK(fnv1a64(read(pv)) == pv_a);   // and the next render is the same image
        };
        keeps("long_side 0", "long_side", [&] { pv.set_input_downscaled(full, 0); });
        {
            gpu::Context other_ctx(false);
            Pipeline other(other_ctx, baked);
            keeps("src on another context", "gpu::Context", [&] { pv.set_input_downscaled(other, kL); });
        }
        {   // 70000 x 1 -> 65536 x 1: 70000 * 65536 >= 2^32, refused by Downscale::reserve before the preview changes
            Pipeline wide(ctx, baked);
            wide.set_input(std::vector<float>(size_t(70000) * 3, 0.18f), 70000, 1);
            keeps("width * w2 >= 2^32", "2^32", [&] { pv.set_input_downscaled(wide, 65536); });
        }

        // mixed on one context (Review Focus 1): a new photo in full, then a new downscale; the preview's stage caches
        // must not survive it, and the full pipeline keeps its own
        s.exposure_ev = 0.3;   // a K1 change on both
        full.configure(s);
        pv.configure(s);
        pv.render_gpu();
        const uint64_t pv_a2 = fnv1a64(read(pv));
        CHECK(pv_a2 == reference(a, kL));
        full.set_input(b, kW, kH);
        full.render_gpu();
        const uint64_t full_b = fnv1a64(read(full));
        pv.set_input_downscaled(full, kL);
        pv.render_gpu();
        const uint64_t pv_b = fnv1a64(read(pv));
        CHECK(pv_b == reference(b, kL));
        CHECK(pv_b != pv_a2);
        pv.set_input_downscaled(full, 800);   // another preview size
        pv.render_gpu();
        CHECK(fnv1a64(read(pv)) == reference(b, 800));
        ctx.set_profiling(true);
        ctx.take_profile();
        full.render_gpu();   // same settings and input: from its K2, which the preview's work did not touch
        bool upstream = false;   // expose or develop ran
        for (const auto& r : ctx.take_profile())
            upstream = upstream || r.label.starts_with("expose/") || r.label.starts_with("develop/");
        ctx.set_profiling(false);
        CHECK(!upstream);
        CHECK(fnv1a64(read(full)) == full_b);
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
    return check_result();
}

struct NoiseStats {
    double sd[3];               // per channel
    double lag_x[3], lag_y[3];  // lag-1 autocorrelation per channel
    double lag_x_mean() const { return (lag_x[0] + lag_x[1] + lag_x[2]) / 3; }
    double lag_y_mean() const { return (lag_y[0] + lag_y[1] + lag_y[2]) / 3; }
};

// a10_grain.py stats() on the crop [y0, y0 + ch) x [x0, x0 + cw) of an image of width w, 4 border pixels left out.
NoiseStats noise_stats(const std::vector<float>& img, int w, int y0, int x0, int ch, int cw) {
    constexpr int kB = 4;
    const int h = ch - 2 * kB, wd = cw - 2 * kB;
    NoiseStats r{};
    for (int c = 0; c < 3; ++c) {
        std::vector<double> n(size_t(h) * size_t(wd));
        double mean = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < wd; ++x)
                mean += n[size_t(y) * size_t(wd) + size_t(x)] = img[(size_t(y0 + kB + y) * size_t(w) + size_t(x0 + kB + x)) * 3 + size_t(c)];
        mean /= double(n.size());
        double ss = 0, sx = 0, sy = 0;
        for (double& v : n) v -= mean;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < wd; ++x) {
                const double v = n[size_t(y) * size_t(wd) + size_t(x)];
                ss += v * v;
                if (x + 1 < wd) sx += v * n[size_t(y) * size_t(wd) + size_t(x + 1)];
                if (y + 1 < h) sy += v * n[size_t(y + 1) * size_t(wd) + size_t(x)];
            }
        r.sd[c] = std::sqrt(ss / double(n.size()));
        r.lag_x[c] = sx / ss;
        r.lag_y[c] = sy / ss;
    }
    return r;
}

fs::path from_u8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// App-default look (P10-R10): RenderSettings{} with auto_exposure = false (app_default_settings). Writes
// <out>/<stem>_look.npy (float32 HxWx3 rgb_out, stochastic_effects false) and <out>/<stem>_look_grain.png (write_png8,
// stochastic on, grain_seed 0). Returns false (and prints "look <file>: cannot open: <why>") when the RAW cannot be
// decoded.
bool look_render(gpu::Context& ctx, const Baked& baked, const fs::path& raw, const fs::path& out_dir) {
    raw::LinearImage img;
    try {
        img = raw::decode_as_shot(raw);
    } catch (const raw::RawError& e) {
        std::printf("look %s: cannot open: %s\n", reinterpret_cast<const char*>(raw.u8string().c_str()), e.what());
        return false;
    }
    const int w = img.width, h = img.height;
    const std::u8string stem = raw.stem().u8string();
    RenderSettings s;
    s.auto_exposure = false;
    Pipeline p(ctx, baked);
    std::vector<float> out(size_t(w) * size_t(h) * 3);
    s.stochastic_effects = false;
    p.configure(s);
    p.set_input(raw::aces_floats(img), w, h);
    p.render_gpu();
    p.read_output(out);
    fs::create_directories(out_dir);
    write_npy(out_dir / (stem + u8"_look.npy"), {size_t(h), size_t(w), 3}, out);
    s.stochastic_effects = true;   // grain_seed 0 (the default)
    p.configure(s);
    p.render_gpu();
    p.read_output(out);
    const fs::path png = out_dir / (stem + u8"_look_grain.png");
    fs::remove(png);   // write_png8 refuses an existing file
    write_png8(png, out, w, h);
    std::printf("look %s %dx%d: wrote %s_look.npy and _look_grain.png\n", reinterpret_cast<const char*>(raw.u8string().c_str()),
                w, h, reinterpret_cast<const char*>(stem.c_str()));
    std::fflush(stdout);
    return true;
}

// look <out_dir> <raw>...: exit 0 when at least one look was written, else 1.
int look(const fs::path& out_dir, const std::vector<fs::path>& raws) {
    gpu::Context ctx(false);
    const Baked baked = load_baked(data_root());
    int written = 0;
    for (const fs::path& r : raws) written += look_render(ctx, baked, r, out_dir) ? 1 : 0;
    std::printf("look: %d of %zu written\n", written, raws.size());
    return written > 0 ? 0 : 1;
}

// photos: the previews, their references and the looks (preview_photos, the fixture of preview_compare_*). grain: only
// the grain guard of three flat crops and its eye-check crops (preview_grain_photos; split off in plan 10 task 5 so that
// the stochastic-off previews stay checked while the grain moves, the render_ae_* pattern).
int photos(const fs::path& raw_dir, const fs::path& out_dir, bool grain) {
    struct Crop {
        const char* stem;
        int y, x;   // research Q8.1, full-size coordinates, 512 x 512
    };
    constexpr Crop kCrops[] = {{"_DSC3615", 0, 3200}, {"_DSC5615", 2560, 256}, {"_DSC3772", 3712, 0}};
    fs::create_directories(out_dir);
    gpu::Context ctx(false);
    const Baked baked = load_baked(data_root());
    Pipeline full(ctx, baked), pv(ctx, baked);   // kept across the photos, like the app
    const auto read = [](Pipeline& p) {
        std::vector<float> o(size_t(p.width()) * size_t(p.height()) * 3);
        p.read_output(o);
        return o;
    };
    const auto write = [&](const std::string& name, Pipeline& p, const std::vector<float>& v) {
        write_npy(out_dir / from_u8(name), {size_t(p.height()), size_t(p.width()), 3}, v);
    };
    for (const char* stem : {"_DSC3615", "_DSC5615", "_DSC3772", "_DSC7166"}) {
        const raw::LinearImage img = raw::decode_as_shot(raw_dir / from_u8(std::string(stem) + ".ARW"));
        const int w = img.width, h = img.height;
        RenderSettings s;
        s.stochastic_effects = false;
        full.configure(s);
        pv.configure(s);
        const std::vector<float> imgf = raw::aces_floats(img);
        s.ae_ev = auto_exposure_ev(imgf, w, h, baked.aces_to_prophoto, full.filming());   // its stored AE
        full.configure(s);
        pv.configure(s);
        full.set_input(imgf, w, h);
        full.render_gpu();
        const std::vector<float> fo = read(full);
        for (int L : {3000, 2400}) {
            if (grain) break;
            pv.set_input_downscaled(full, L);
            pv.render_gpu();
            write(std::string(stem) + "_preview" + std::to_string(L) + ".npy", pv, read(pv));
            write(std::string(stem) + "_ref" + std::to_string(L) + ".npy", pv,
                  area_cpu(fo, w, h, pv.width(), pv.height(), eotf, oetf));
            std::printf("%s %dx%d -> %dx%d ae %.6f: wrote preview and reference\n", stem, w, h, pv.width(), pv.height(), s.ae_ev);
            std::fflush(stdout);
        }

        const Crop* crop = nullptr;
        for (const Crop& c : kCrops)
            if (std::string(c.stem) == stem) crop = &c;
        if (!crop || !grain) continue;
        // grain on, glare off (research Q8.1); noise = grain on - grain off, encoded sRGB
        RenderSettings g;
        g.ae_ev = s.ae_ev;   // the photo's stored AE (P11-R8 moved it from set_input into the settings)
        g.glare_active = false;
        RenderSettings n = g;
        n.grain_active = false;
        full.configure(g);
        full.render_gpu();
        const std::vector<float> full_g = read(full);
        std::vector<float> noise_full = full_g;
        full.configure(n);
        full.render_gpu();
        {
            const std::vector<float> off = read(full);
            for (size_t i = 0; i < off.size(); ++i) noise_full[i] -= off[i];
        }
        for (int L : {3000, 2400}) {   // the guard at 3000 (P5-R7); 2400 for information
            pv.set_input_downscaled(full, L);
            pv.configure(g);
            pv.render_gpu();
            const std::vector<float> pv_g = read(pv);
            std::vector<float> noise_pv = pv_g;
            pv.configure(n);
            pv.render_gpu();
            {
                const std::vector<float> off = read(pv);
                for (size_t i = 0; i < off.size(); ++i) noise_pv[i] -= off[i];
            }
            const int w2 = pv.width(), h2 = pv.height();
            const std::vector<float> released = area_cpu(noise_full, w, h, w2, h2);   // encoded values, as the research
            const double sc = double(w2) / w;
            const int y0 = int(std::lround(crop->y * sc)), x0 = int(std::lround(crop->x * sc));
            const int ch = std::min(int(std::lround(512 * sc)), h2 - y0), cw = std::min(int(std::lround(512 * sc)), w2 - x0);
            const NoiseStats p = noise_stats(noise_pv, w2, y0, x0, ch, cw);
            const NoiseStats r = noise_stats(released, w2, y0, x0, ch, cw);
            const bool judged = L == 3000;
            std::printf("%s grain at %d%s, crop (%d, %d) %dx%d:\n", stem, L, judged ? "" : " (information only)", y0, x0, cw, ch);
            for (int c = 0; c < 3; ++c) {
                const double ratio = p.sd[c] / r.sd[c];
                std::printf("  channel %d: sigma preview %.5f released %.5f ratio %.4f; lag-1 x %.4f (released %.4f, %+.4f) "
                            "y %.4f (released %.4f, %+.4f)\n",
                            c, p.sd[c], r.sd[c], ratio, p.lag_x[c], r.lag_x[c], p.lag_x[c] - r.lag_x[c], p.lag_y[c],
                            r.lag_y[c], p.lag_y[c] - r.lag_y[c]);
                // Regression guard, not parity (Ruling T10-4; plan 5 measured 0.863-0.895 and +0.051..+0.087 with
                // limits 0.80..1.00 and -0.05..+0.12). Re-baselined by the controller's ruling of 2026-11-20 (plan 10
                // task 6) to ratio 0.78..1.15 and lag-1 -0.05..+0.18 on these measurements of the 28bf883 grain (blur
                // 0.89 px and multiplicative unsharp sigma 0.7 px, both in the preview's own pixels): ratios _DSC3615
                // 0.839 / 0.853 / 0.889, _DSC5615 0.807-0.811, _DSC3772 0.894 / 0.955 / 1.106; lag-1 differences
                // _DSC3615 up to +0.137, _DSC5615 +0.153..+0.160, _DSC3772 <= +0.060 and down to -0.041 (B, lag-y:
                // 0.009 inside the lower bound). Reason: the new 28bf883 grain
                // model (finer particles, multiplicative USM) changes the preview/full relation; the preview is shown
                // only during a drag; release shows the exact full-resolution render (T10-4); size-specific grain
                // correction (Q8.2) is the lever if the owner finds drag grain confusing. (Both sigmas / k were tried
                // and made the preview grain stronger than the export: ratios 1.10-1.21, lag-1 down to -0.149.)
                if (judged) {
                    CHECK(ratio >= 0.78 && ratio <= 1.15);
                    for (double d : {p.lag_x[c] - r.lag_x[c], p.lag_y[c] - r.lag_y[c]}) CHECK(d >= -0.05 && d <= 0.18);
                }
            }
            std::printf("  lag-1 mean over channels: x %.4f (released %.4f, diff %+.4f) y %.4f (released %.4f, diff %+.4f)\n",
                        p.lag_x_mean(), r.lag_x_mean(), p.lag_x_mean() - r.lag_x_mean(), p.lag_y_mean(), r.lag_y_mean(),
                        p.lag_y_mean() - r.lag_y_mean());
            std::fflush(stdout);
            if (judged) {   // the grain-on crops for the eye check
                const auto cut = [&](const std::vector<float>& img) {
                    std::vector<float> o;
                    for (int y = y0; y < y0 + ch; ++y)
                        o.insert(o.end(), img.begin() + std::ptrdiff_t((size_t(y) * size_t(w2) + size_t(x0)) * 3),
                                 img.begin() + std::ptrdiff_t((size_t(y) * size_t(w2) + size_t(x0 + cw)) * 3));
                    return o;
                };
                const std::vector<size_t> shape{size_t(ch), size_t(cw), 3};
                write_npy(out_dir / from_u8(std::string(stem) + "_grain3000_preview_crop.npy"), shape, cut(pv_g));
                write_npy(out_dir / from_u8(std::string(stem) + "_grain3000_released_crop.npy"), shape,
                          cut(area_cpu(full_g, w, h, w2, h2)));
            }
        }
    }
    for (const char* stem : {"_DSC3615", "_DSC5615", "_DSC3772", "_DSC7166"})   // the app-default looks (P10-R10)
        if (!grain) CHECK(look_render(ctx, baked, raw_dir / from_u8(std::string(stem) + ".ARW"), out_dir));
    return check_result();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) return unit();
        if (argc == 4 && (std::string(argv[1]) == "photos" || std::string(argv[1]) == "photos-grain"))
            return photos(argv[2], argv[3], std::string(argv[1]) == "photos-grain");
        if (argc >= 4 && std::string(argv[1]) == "look") return look(argv[2], std::vector<fs::path>(argv + 3, argv + argc));
        std::cerr << "usage: test_preview [photos | photos-grain <raw_dir> <out_dir> | look <out_dir> <raw>...]\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
}
