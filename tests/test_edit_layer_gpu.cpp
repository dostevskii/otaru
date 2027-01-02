// edit_layer_gpu (plan 12 task 2, P12-R3, P12-R4): the edit layer's pointwise pass on the GPU against the CPU reference
// apply_edit_pointwise, on a fixed synthetic 64x48 scene built in ProPhoto (grey steps over +-6 stops, red, green and
// blue bands with 3 % of the other two channels, one zero pixel, one very bright pixel, a high-key region) and converted
// to ACES2065-1 in double. An identity edit layer adds no pass, tap or timing. Oracle-free.
// Task 4 (P12-R6): Texture and Clarity (edit_detail.comp) against apply_edit_detail_cpu on the same scene, odd and tiny
// sizes through the whole chain, and the new GPU buffers of a 6000x4000 pipeline.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/edit_layer.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 64, kH = 48;

std::vector<float> scene_aces(const Baked& baked) {
    const Mat3 to_aces = inverse(baked.aces_to_prophoto);
    std::vector<float> v(size_t(kW) * kH * 3);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            Vec3 pp;
            if (y < 14) {   // grey steps, -6 .. +6 stops about 0.184
                const double g = 0.184 * std::exp2(-6.0 + 12.0 * x / (kW - 1));
                pp = {g, g, g};
            } else if (y < 38) {   // primary bands, -5 .. +4 stops
                const double l = 0.184 * std::exp2(-5.0 + 9.0 * x / (kW - 1));
                const int band = std::min((y - 14) / 8, 2);
                pp = {0.03 * l, 0.03 * l, 0.03 * l};
                pp[size_t(band)] = l;
            } else {   // high key: bright pastel, 0.5 .. 6 times mid grey with a little colour
                const double g = 0.5 * std::exp2(3.6 * x / (kW - 1));
                pp = {g, g * 0.92, g * 0.85};
            }
            if (y == 0 && x == 0) pp = {0, 0, 0};
            if (y == 0 && x == kW - 1) pp = {64, 64, 64};
            const Vec3 a = to_aces * pp;
            for (int c = 0; c < 3; ++c) v[(size_t(y) * kW + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}

// A soft, nearly grey ProPhoto ramp (0.03 .. 0.33) at any size, in ACES2065-1: encoded values inside [0, 1] without edits.
std::vector<float> ramp_aces(const Baked& baked, int w, int h) {
    const Mat3 to_aces = inverse(baked.aces_to_prophoto);
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double g = 0.03 + 0.15 * ((x + 0.5) / w + (y + 0.5) / h);
            const Vec3 a = to_aces * Vec3{g, 0.97 * g, 0.94 * g};
            for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}

// One row blurred as the GPU blurs it, in double: blur_fir.comp for sigma < 3 (reflected edges), else blur_iir.comp's
// cascade (causal from x[0], then anti-causal from y[n-1]).
std::vector<double> gpu_blur_row(const std::vector<double>& y, double sigma) {
    const long n = long(y.size());
    std::vector<double> o(y.size());
    if (sigma < 3) {
        const std::vector<double> k = fir_kernel(sigma);
        const long r = long(k.size() / 2);
        for (long x = 0; x < n; ++x)
            for (long j = -r; j <= r; ++j) {
                const long i = (x + j < 0 ? -(x + j) - 1 : x + j) % (2 * n);
                o[size_t(x)] += k[size_t(j + r)] * y[size_t(i < n ? i : 2 * n - 1 - i)];
            }
        return o;
    }
    const IirCascade c = iir_cascade(sigma);
    const double A = 1 - c.p, G = 1 - c.c1 - c.c2, C2 = c.c2;
    double u1 = y[0], w1 = u1, w2 = u1;
    const auto step = [&](double x) {
        const double u = u1 + A * (x - u1), w = w1 + G * (u - w1) - C2 * (w1 - w2);
        u1 = u;
        w2 = w1;
        w1 = w;
        return w;
    };
    for (long i = 0; i < n; ++i) o[size_t(i)] = step(y[size_t(i)]);
    u1 = w2 = w1;
    for (long i = n - 1; i >= 0; --i) o[size_t(i)] = step(o[size_t(i)]);
    return o;
}

// edit_detail on one row of a picture whose columns are constant (the vertical blur then changes nothing), modelled in
// double with the GPU's blurs: the IIR model of the pass, against which the GPU must agree to float rounding.
std::vector<double> detail_row_model(std::vector<double> c, int w, int h, const EditLayer& e) {
    const auto luma = [](const double* p) { return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; };
    for (double& v : c) v = std::isnan(v) ? 0.0 : std::clamp(v, 0.0, 1.0);
    const auto pass = [&](double sigma, double a, bool clarity) {
        std::vector<double> y(static_cast<size_t>(w));
        for (int x = 0; x < w; ++x) y[size_t(x)] = luma(&c[size_t(x) * 3]);
        const std::vector<double> yb = gpu_blur_row(y, sigma);
        for (int x = 0; x < w; ++x) {
            const double l = y[size_t(x)];
            if (l > 1e-4) {
                const double f = (l + a * (l - yb[size_t(x)]) * (clarity ? 4 * l * (1 - l) : 1.0)) / l;
                for (int k = 0; k < 3; ++k) c[size_t(x) * 3 + k] *= f;
            }
            for (int k = 0; k < 3; ++k) c[size_t(x) * 3 + k] = std::clamp(c[size_t(x) * 3 + k], 0.0, 1.0);
        }
    };
    if (e.texture != 0) pass(texture_sigma(w, h), e.texture / 100, false);
    if (e.clarity != 0) pass(clarity_sigma(w, h), e.clarity / 100 * 0.8, true);
    return c;
}

bool has_timing(const Pipeline::Result& r, const char* name) {
    return std::any_of(r.timings_ms.begin(), r.timings_ms.end(), [&](const auto& t) { return t.first == name; });
}

double max_abs(const std::vector<float>& a, const std::vector<float>& b) {
    double m = 0;
    for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::abs(double(a[i]) - double(b[i])));
    return m;
}

// The reference edit of every pixel of `pre`.
std::vector<float> reference(const std::vector<float>& pre, const EditLayer& e, double mid) {
    std::vector<float> ref(pre.size());
    for (size_t i = 0; i < pre.size(); i += 3) {
        const Vec3 o = apply_edit_pointwise({pre[i], pre[i + 1], pre[i + 2]}, e, mid);
        for (size_t c = 0; c < 3; ++c) ref[i + c] = float(o[c]);
    }
    return ref;
}

bool all_in_unit(const std::vector<float>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x) && x >= 0.f && x <= 1.f; });
}

struct Space {
    const char* name;
    TransferFunction tf;
};
constexpr Space kSpaces[] = {{"sRGB", TransferFunction::sRGB},
                             {"Adobe RGB (1998)", TransferFunction::AdobeRGB},
                             {"ProPhoto RGB", TransferFunction::ProPhotoRGB}};

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> aces = scene_aces(baked);
            Pipeline p(ctx, baked);
            RenderSettings base;
            base.auto_exposure = false;
            const auto render = [&](const RenderSettings& s, bool taps) {
                p.configure(s);
                return p.render(aces, kW, kH, taps);
            };

            // identity_bit: no pass, tap or timing for the default layer, nor for a hue alone or Blending and Balance alone
            for (int k = 0; k < 3; ++k) {
                RenderSettings s = base;
                if (k == 1) s.edit.grade_shadows.hue = 200;
                if (k == 2) s.edit.blending = 80, s.edit.balance = -30;
                const Pipeline::Result r = render(s, true);
                const bool tap = r.taps.count("rgb_pre_edit") != 0, timing = has_timing(r, "edit_layer");
                std::printf("identity_bit %d: tap %d timing %d\n", k, int(tap), int(timing));
                CHECK(!tap && !timing);
            }
            const Pipeline::Result plain = render(base, false);   // the bits an identity layer must leave
            std::vector<float> plain_clamped = plain.rgb_out;     // what a pass that changes nothing but the end clamp gives
            for (float& x : plain_clamped) x = std::clamp(x, 0.f, 1.f);

            // gpu_cpu per output space (contrast_pivot_per_space on the GPU: the space's own mid grey is the pivot)
            for (const Space& sp : kSpaces) {
                RenderSettings s = base;
                s.output_space = sp.name;
                s.edit.contrast = 20;
                s.edit.brightness = 12;
                s.edit.highlights = -35;
                s.edit.shadows = 40;
                s.edit.whites = 10;
                s.edit.blacks = 8;
                s.edit.saturation = 25;
                s.edit.vibrance = 30;
                const Pipeline::Result r = render(s, true);
                CHECK(has_timing(r, "edit_layer"));
                if (r.taps.count("rgb_pre_edit") == 0) {
                    std::cerr << "no tap rgb_pre_edit\n";
                    CHECK(false);
                    continue;
                }
                const std::vector<float> ref = reference(r.taps.at("rgb_pre_edit"), s.edit, edit_mid_grey(sp.tf));
                const double d = max_abs(r.rgb_out, ref);
                std::printf("gpu_cpu %-18s: max |d| %.3g (limit 2e-6)\n", sp.name, d);
                CHECK(d <= 2e-6);
                CHECK(max_abs(r.rgb_out, plain.rgb_out) > 1e-3);   // and the layer changed the picture
            }

            // each single adjustment against the CPU reference too (a shader that mixes two rows up fails here)
            {
                const double mid = edit_mid_grey(TransferFunction::sRGB);
                const std::pair<const char*, double EditLayer::*> singles[] = {
                    {"contrast", &EditLayer::contrast}, {"brightness", &EditLayer::brightness},
                    {"highlights", &EditLayer::highlights}, {"shadows", &EditLayer::shadows},
                    {"whites", &EditLayer::whites}, {"blacks", &EditLayer::blacks},
                    {"saturation", &EditLayer::saturation}, {"vibrance", &EditLayer::vibrance}};
                for (const auto& [name, member] : singles)
                    for (const double v : {-40.0, 45.0}) {
                        RenderSettings s = base;
                        s.edit.*member = v;
                        const Pipeline::Result r = render(s, true);
                        const double d = r.taps.count("rgb_pre_edit")
                                             ? max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, mid))
                                             : 1.0;
                        std::printf("single %-10s %+.0f: max |d| %.3g\n", name, v, d);
                        CHECK(d <= 2e-6);
                    }
            }

            // saturation_minus100: every pixel R = G = B; vibrance +100 leaves the exact greys of its input bit for bit
            {
                RenderSettings s = base;
                s.edit.saturation = -100;
                const Pipeline::Result r = render(s, false);
                double worst = 0;
                for (size_t i = 0; i < r.rgb_out.size(); i += 3)
                    worst = std::max({worst, std::abs(double(r.rgb_out[i]) - r.rgb_out[i + 1]),
                                      std::abs(double(r.rgb_out[i + 1]) - r.rgb_out[i + 2])});
                std::printf("saturation_minus100: max |R-G|, |G-B| %.3g (limit 1e-6)\n", worst);
                CHECK(worst <= 1e-6);

                // vibrance_greys: saturation -100 makes every pixel exactly grey (R = G = B in float); adding vibrance +100
                // must leave every byte of that render alone. hsl_gray_bit: so must any HSL value.
                int exact = 0;
                for (size_t i = 0; i < r.rgb_out.size(); i += 3)
                    exact += r.rgb_out[i] == r.rgb_out[i + 1] && r.rgb_out[i + 1] == r.rgb_out[i + 2];
                std::printf("vibrance_greys: %d of %d pixels exactly grey\n", exact, kW * kH);
                CHECK_EQ(exact, kW * kH);
                s.edit.vibrance = 100;
                const Pipeline::Result v = render(s, false);
                const bool v_same = v.rgb_out.size() == r.rgb_out.size() &&
                                    std::memcmp(v.rgb_out.data(), r.rgb_out.data(), r.rgb_out.size() * sizeof(float)) == 0;
                std::printf("vibrance_greys: saturation -100 + vibrance +100 byte-equal to saturation -100: %s\n",
                            v_same ? "yes" : "no");
                CHECK(v_same);
                s.edit.vibrance = 0;
                for (size_t i = 0; i < 8; ++i) s.edit.hsl[i] = {double(12 * i) - 40, 70 - double(20 * i), double(9 * i) - 30};
                const Pipeline::Result h = render(s, false);
                const bool h_same = h.rgb_out.size() == r.rgb_out.size() &&
                                    std::memcmp(h.rgb_out.data(), r.rgb_out.data(), r.rgb_out.size() * sizeof(float)) == 0;
                std::printf("hsl_gray_bit: saturation -100 + HSL on all eight bands byte-equal to saturation -100: %s\n",
                            h_same ? "yes" : "no");
                CHECK(h_same);
            }

            // hue_only_identity (GPU): a wheel's hue alone, or Blending and Balance alone, leaves rgb_out byte-equal to no edit
            for (int k = 0; k < 2; ++k) {
                RenderSettings s = base;
                if (k == 0) s.edit.grade_midtones.hue = 200;
                if (k == 1) s.edit.blending = 20, s.edit.balance = 60;
                const Pipeline::Result r = render(s, false);
                const bool same = std::memcmp(r.rgb_out.data(), plain.rgb_out.data(), plain.rgb_out.size() * sizeof(float)) == 0;
                std::printf("hue_only_identity %d: rgb_out byte-equal to no edit: %s\n", k, same ? "yes" : "no");
                CHECK(same);
            }

            // gpu_cpu: HSL on three bands plus all four wheels, Blending 30, Balance -40 (and with Basic in front)
            for (const Space& sp : kSpaces) {
                RenderSettings s = base;
                s.output_space = sp.name;
                s.edit.contrast = 15;
                s.edit.saturation = 20;
                s.edit.hsl[0] = {60, -40, 30};
                s.edit.hsl[3] = {-80, 50, -45};
                s.edit.hsl[5] = {35, 70, 60};
                s.edit.grade_global = {330, 0.2, 0.1};
                s.edit.grade_shadows = {210, 0.6, -0.3};
                s.edit.grade_midtones = {90, 0.4, 0.2};
                s.edit.grade_highlights = {30, 0.8, -0.2};
                s.edit.blending = 30;
                s.edit.balance = -40;
                const Pipeline::Result r = render(s, true);
                double d = 1;
                if (r.taps.count("rgb_pre_edit"))
                    d = max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, edit_mid_grey(sp.tf)));
                std::printf("gpu_cpu hsl+grade %-18s: max |d| %.3g (limit 2e-6; 3e-6 on a Mac)\n", sp.name, d);
                CHECK(d <= (kRecordedHere ? 2e-6 : 3e-6));   // measured 2.26e-6 on an M3 Pro
                CHECK(max_abs(r.rgb_out, plain_clamped) > 1e-3);   // more than the end clamp
            }

            // each of HSL and grading alone, and the weights' knobs, against the CPU reference
            {
                const double mid = edit_mid_grey(TransferFunction::sRGB);
                const auto against = [&](const RenderSettings& s, const char* what) {
                    const Pipeline::Result r = render(s, true);
                    const double d = r.taps.count("rgb_pre_edit")
                                         ? max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, mid))
                                         : 1.0;
                    std::printf("%-22s: max |d| %.3g\n", what, d);
                    CHECK(d <= 2e-6);
                    CHECK(max_abs(r.rgb_out, plain_clamped) > 1e-3);   // more than the end clamp
                };
                for (size_t b = 0; b < 8; ++b) {
                    RenderSettings s = base;
                    s.edit.hsl[b] = {70, 40, -50};
                    against(s, std::string("hsl " + std::string(kHslNames[b])).c_str());
                }
                for (const double bl : {0.0, 100.0})
                    for (const double ba : {-100.0, 100.0}) {
                        RenderSettings s = base;
                        s.edit.grade_shadows = {240, 0.7, 0.2};
                        s.edit.grade_highlights = {40, 0.7, -0.2};
                        s.edit.blending = bl;
                        s.edit.balance = ba;
                        against(s, ("grade blend " + std::to_string(int(bl)) + " balance " + std::to_string(int(ba))).c_str());
                    }
            }

            // extreme_hsl_grade: every band +-100, every wheel saturation 1 and luminance +-1, in every space
            for (const Space& sp : kSpaces)
                for (const double sign : {-1.0, 1.0}) {
                    RenderSettings s = base;
                    s.output_space = sp.name;
                    for (HslBand& b : s.edit.hsl) b = {100 * sign, 100 * sign, 100 * sign};
                    s.edit.grade_global = {10, 1, sign};
                    s.edit.grade_shadows = {130, 1, sign};
                    s.edit.grade_midtones = {250, 1, sign};
                    s.edit.grade_highlights = {70, 1, sign};
                    const Pipeline::Result r = render(s, true);
                    const bool ok = all_in_unit(r.rgb_out);
                    std::printf("extreme_hsl_grade %-18s %+.0f: every channel in [0, 1], finite: %s\n", sp.name, sign, ok ? "yes" : "no");
                    CHECK(ok);
                    if (r.taps.count("rgb_pre_edit")) {
                        const double d = max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, edit_mid_grey(sp.tf)));
                        CHECK(d <= 2e-6);
                    }
                }

            // extreme_*: contrast +50, whites +50, highlights +100, saturation +100, vibrance +100 together, in every space
            for (const Space& sp : kSpaces) {
                RenderSettings s = base;
                s.output_space = sp.name;
                s.edit.contrast = 50;
                s.edit.whites = 50;
                s.edit.highlights = 100;
                s.edit.saturation = 100;
                s.edit.vibrance = 100;
                const Pipeline::Result r = render(s, true);
                const bool ok = all_in_unit(r.rgb_out);
                std::printf("extreme %-18s: every channel in [0, 1], finite: %s\n", sp.name, ok ? "yes" : "no");
                CHECK(ok);
                if (r.taps.count("rgb_pre_edit")) {
                    const double d = max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, edit_mid_grey(sp.tf)));
                    CHECK(d <= 2e-6);
                }
            }

            // whites_gpu: whites +50 sends every encoded value >= 0.5 to 1
            {
                RenderSettings s = base;
                s.edit.whites = 50;
                const Pipeline::Result r = render(s, true);
                if (r.taps.count("rgb_pre_edit")) {
                    const std::vector<float>& pre = r.taps.at("rgb_pre_edit");
                    int checked = 0;
                    for (size_t i = 0; i < pre.size(); ++i)
                        if (pre[i] >= 0.5f + 1e-4f) {
                            ++checked;
                            CHECK(r.rgb_out[i] == 1.0f);
                        }
                    CHECK(checked > 0);
                }
            }

            // Point Color (plan 12 task 5, P12-R7): two picked colours of the scene's own red and green bands against the CPU
            // reference, eight points, and bit for bit outside the range of each axis alone
            {
                const double mid = edit_mid_grey(TransferFunction::sRGB);
                const auto plain_at = [&](int x, int y) {
                    const float* q = &plain.rgb_out[(size_t(y) * kW + size_t(x)) * 3];
                    return Vec3{std::clamp(q[0], 0.f, 1.f), std::clamp(q[1], 0.f, 1.f), std::clamp(q[2], 0.f, 1.f)};   // what the screen shows
                };
                const Vec3 red = plain_at(44, 16), green = plain_at(44, 24), blue = plain_at(44, 32);
                CHECK(is_pickable(red) && is_pickable(green) && is_pickable(blue));
                PointColor a;
                a.rgb = red, a.hue = 60, a.saturation = -30, a.luminance = 20;
                PointColor b;
                b.rgb = green, b.hue = -40, b.saturation = 40, b.luminance = -30, b.hue_range = 80, b.saturation_range = 90,
                b.luminance_range = 70;
                const auto against = [&](const RenderSettings& s, const char* what) {
                    const Pipeline::Result r = render(s, true);
                    const double d = r.taps.count("rgb_pre_edit")
                                         ? max_abs(r.rgb_out, reference(r.taps.at("rgb_pre_edit"), s.edit, mid))
                                         : 1.0;
                    std::printf("gpu_cpu %-24s: max |d| %.3g (limit 2e-6)\n", what, d);
                    CHECK(d <= 2e-6);
                    CHECK(max_abs(r.rgb_out, plain_clamped) > 1e-3);   // the points moved something
                    return r;
                };
                RenderSettings two = base;
                two.edit.points = {a, b};
                against(two, "point color, two points");
                RenderSettings with_all = two;   // in front of the colour balance, after Basic and HSL
                with_all.edit.contrast = 15;
                with_all.edit.hsl[0] = {30, -20, 25};
                with_all.edit.grade_shadows = {210, 0.6, -0.3};
                against(with_all, "point color after hsl, grade");
                RenderSettings eight = base;
                for (size_t i = 0; i < kMaxPoints; ++i) {
                    PointColor q = i % 2 ? a : b;
                    q.hue_range = q.saturation_range = q.luminance_range = 100;
                    q.hue = 10 + 10 * double(i);
                    q.luminance = 5 * double(i);
                    eight.edit.points.push_back(q);
                }
                against(eight, "point color, eight points");

                // outside_range_bit: pixels beyond 2a on one axis (the other two wide open) come out as the pass-through
                const auto feat = [](const Vec3& c) {
                    const double l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
                    const double x = (c[0] - l) - 0.5 * ((c[1] - l) + (c[2] - l)), y = 0.8660254037844386 * (c[1] - c[2]);
                    double h = std::atan2(y, x) * 180 / 3.14159265358979323846;
                    return std::array<double, 3>{h < 0 ? h + 360 : h, std::hypot(x, y), l};
                };
                const auto fp = feat(red);
                for (int axis = 0; axis < 3; ++axis) {
                    RenderSettings s = base;
                    PointColor q = a;
                    q.saturation = 50, q.luminance = 40;
                    q.hue_range = q.saturation_range = q.luminance_range = 100;
                    (axis == 0 ? q.hue_range : axis == 1 ? q.saturation_range : q.luminance_range) = 25;
                    s.edit.points = {q};
                    const Pipeline::Result r = render(s, true);
                    CHECK(r.taps.count("rgb_pre_edit") != 0);
                    const std::vector<float>& pre = r.taps.at("rgb_pre_edit");
                    const double half = axis == 0 ? 7.5 : 0.075;   // a = range / 50 * (15 deg, 0.15, 0.15)
                    int outside = 0, inside_moved = 0;
                    bool bits = true;
                    for (size_t i = 0; i < pre.size(); i += 3) {
                        const auto f = feat({pre[i], pre[i + 1], pre[i + 2]});
                        double d = axis == 0 ? std::abs(f[0] - fp[0]) : axis == 1 ? std::abs(f[1] - fp[1]) / fp[1] : std::abs(f[2] - fp[2]);
                        if (axis == 0 && d > 180) d = 360 - d;
                        if (f[1] < 1e-4) continue;   // a grey: its hue is rounding
                        if (d > 2 * half * 1.01 + 1e-3) {
                            ++outside;
                            for (size_t c = 0; c < 3; ++c)
                                bits = bits && r.rgb_out[i + c] == std::clamp(pre[i + c], 0.f, 1.f);
                        } else if (d < half) {
                            for (size_t c = 0; c < 3; ++c) inside_moved += std::abs(r.rgb_out[i + c] - pre[i + c]) > 1e-4f;
                        }
                    }
                    std::printf("outside_range_bit %s: %d pixels beyond 2a, bit-identical %s, %d channels moved inside a\n",
                                axis == 0 ? "hue" : axis == 1 ? "saturation" : "luminance", outside, bits ? "yes" : "no",
                                inside_moved);
                    CHECK(outside > 0);
                    CHECK(bits);
                    CHECK(inside_moved > 0);
                }
            }

            // read_pixel: one pixel of the last render_gpu's output(), the same bits as read_output; out of range throws
            {
                RenderSettings s = base;
                s.edit.contrast = 20;
                p.configure(s);
                p.set_input(aces, kW, kH);
                p.render_gpu();
                std::vector<float> out(aces.size());
                p.read_output(out);
                bool same = true;
                for (const auto& [x, y] : {std::pair{0, 0}, {kW - 1, kH - 1}, {17, 30}, {kW - 1, 0}, {0, kH - 1}}) {
                    const Vec3 v = p.read_pixel(x, y);
                    const float* q = &out[(size_t(y) * kW + size_t(x)) * 3];
                    same = same && float(v[0]) == q[0] && float(v[1]) == q[1] && float(v[2]) == q[2];
                }
                std::printf("read_pixel == read_output: %s\n", same ? "yes" : "no");
                CHECK(same);
                for (const auto& [x, y] : {std::pair{kW, 0}, {0, kH}, {-1, 0}, {0, -1}}) {
                    bool thrown = false;
                    try {
                        p.read_pixel(x, y);
                    } catch (const std::out_of_range&) {
                        thrown = true;
                    }
                    CHECK(thrown);
                }
                Pipeline fresh(ctx, baked);
                bool no_render = false;
                try {
                    fresh.read_pixel(0, 0);
                } catch (const std::logic_error&) {
                    no_render = true;
                }
                CHECK(no_render);
            }

            // pick_probe (final review I1, P12-R7): a Global wheel turns the scene's red band far past a point's range, so the colour read
            // off the settings' own render weighs ~0 at the stage the point compares; the colour read off the probe render weighs 1
            {
                RenderSettings s = base;
                s.edit.grade_global = {120, 1.0, 0};
                s.tone_curve.rgb.points = {{0, 0}, {0.5, 0.7}, {1, 1}};   // and a Tone Curve after it
                const auto read = [&](const RenderSettings& cfg) {
                    p.configure(cfg);
                    p.set_input(aces, kW, kH);
                    p.render_gpu();
                    return p.read_pixel(44, 16);
                };
                RenderSettings ungraded = base;   // what the point compares: nothing after the points
                const Vec3 stage = read(ungraded);
                const Vec3 old_pick = read(s), new_pick = read(pick_probe(s));
                PointColor old_p, new_p;
                old_p.rgb = old_pick;
                new_p.rgb = new_pick;
                const double w_old = point_weight(old_p, stage), w_new = point_weight(new_p, stage);
                std::printf("pick_probe: weight at the stage colour, own render %.3g, probe %.3g\n", w_old, w_new);
                CHECK(w_old < 0.5);
                CHECK(w_new > 0.999);
                RenderSettings with_point = s;
                new_p.luminance = 50;
                with_point.edit.points = {new_p};
                const Vec3 a = read(s), b = read(with_point);
                CHECK(std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 1e-3);   // the clicked spot changes
            }

            // render_gpu (stage cache on) equals render's rgb_out with taps (cache off), bit for bit
            {
                RenderSettings s = base;
                s.edit.contrast = 30;
                s.edit.vibrance = -20;
                s.tone_curve.rgb.points = {{0, 0.02}, {0.5, 0.55}, {1, 1}};   // and in front of the Tone Curve
                const Pipeline::Result r = render(s, true);
                p.set_input(aces, kW, kH);
                p.render_gpu();
                std::vector<float> out(aces.size());
                p.read_output(out);
                const bool same = std::memcmp(out.data(), r.rgb_out.data(), out.size() * sizeof(float)) == 0;
                std::printf("render_gpu == render bit for bit: %s\n", same ? "yes" : "no");
                CHECK(same);
                CHECK(r.taps.count("rgb_pre_tone") != 0 && r.taps.count("rgb_pre_edit") != 0);
            }

            // ---- Texture and Clarity (plan 12 task 4, P12-R6): edit_detail.comp against apply_edit_detail_cpu ----
            const auto detail_d = [&](const Pipeline::Result& r, const EditLayer& e) {
                if (r.taps.count("rgb_pre_detail") == 0) {
                    std::cerr << "no tap rgb_pre_detail\n";
                    return 1.0;
                }
                std::vector<float> ref = r.taps.at("rgb_pre_detail");
                apply_edit_detail_cpu(ref, kW, kH, e);
                return max_abs(r.rgb_out, ref);
            };

            // zero_no_pass: texture = clarity = 0 -> no rgb_pre_detail tap, no edit_detail timing (the pointwise pass runs)
            {
                RenderSettings s = base;
                s.edit.contrast = 20;
                const Pipeline::Result r = render(s, true);
                const bool tap = r.taps.count("rgb_pre_detail") != 0, timing = has_timing(r, "edit_detail");
                std::printf("zero_no_pass: tap %d timing %d, edit_layer timing %d\n", int(tap), int(timing),
                            int(has_timing(r, "edit_layer")));
                CHECK(!tap && !timing && has_timing(r, "edit_layer"));
            }

            // gpu_cpu: texture +50, clarity -30 in every space, alone (Adobe RGB's NaNs below 0 go through the NaN -> 0
            // first step) and behind the pointwise pass; then each alone
            for (const Space& sp : kSpaces)
                for (const bool pointwise : {false, true}) {
                    RenderSettings s = base;
                    s.output_space = sp.name;
                    s.edit.texture = 50;
                    s.edit.clarity = -30;
                    if (pointwise) s.edit.contrast = 15;
                    const Pipeline::Result r = render(s, true);
                    const double d = detail_d(r, s.edit);
                    std::printf("detail gpu_cpu %-18s pointwise %d: max |d| %.3g (limit 2e-6)\n", sp.name, int(pointwise), d);
                    CHECK(has_timing(r, "edit_detail"));
                    CHECK(d <= 2e-6);
                    CHECK(max_abs(r.rgb_out, plain_clamped) > 1e-3);
                }
            for (const int k : {0, 1}) {
                RenderSettings s = base;
                (k == 0 ? s.edit.texture : s.edit.clarity) = k == 0 ? -70 : 80;
                const Pipeline::Result r = render(s, true);
                const double d = detail_d(r, s.edit);
                std::printf("detail gpu_cpu %s alone: max |d| %.3g\n", k == 0 ? "texture" : "clarity", d);
                CHECK(d <= 2e-6);
                CHECK(max_abs(r.rgb_out, plain_clamped) > 1e-3);
            }

            // extreme: texture +100 and clarity +100 on the high-contrast scene -> [0, 1], no NaN / Inf, in every space
            for (const Space& sp : kSpaces) {
                RenderSettings s = base;
                s.output_space = sp.name;
                s.edit.texture = 100;
                s.edit.clarity = 100;
                const Pipeline::Result r = render(s, true);
                const bool ok = all_in_unit(r.rgb_out);
                std::printf("detail extreme %-18s: every channel in [0, 1], finite: %s\n", sp.name, ok ? "yes" : "no");
                CHECK(ok);
                CHECK(detail_d(r, s.edit) <= 2e-6);
            }
        }

        // tiny_sizes: the whole chain with texture and clarity +100 at odd sizes: no crash, no hang, channels in [0, 1];
        // 2x1 (the clipping ends' size) equal to the render without them
        {
            const Baked baked = load_baked(data_root());
            Pipeline p(ctx, baked);
            RenderSettings base;
            base.auto_exposure = false;
            RenderSettings s = base;
            s.edit.texture = 100;
            s.edit.clarity = 100;
            const std::pair<int, int> sizes[] = {{1, 1}, {2, 1}, {1, 7}, {7, 1}, {8, 1}, {3, 400}, {12000, 800}};
            for (const auto& [w, h] : sizes) {
                const std::vector<float> img = ramp_aces(baked, w, h);
                p.configure(s);
                const Pipeline::Result r = p.render(img, w, h, false);
                const bool ok = all_in_unit(r.rgb_out);
                const auto [lo, hi] = std::minmax_element(r.rgb_out.begin(), r.rgb_out.end());
                std::printf("tiny_sizes %dx%d: channels in [0, 1], finite: %s (%.4g .. %.4g), edit_detail timing %d\n", w, h,
                            ok ? "yes" : "no", *lo, *hi, int(has_timing(r, "edit_detail")));
                CHECK(ok);
                CHECK(has_timing(r, "edit_detail") == (std::max(w, h) >= 8));
                if (w == 2 && h == 1) {
                    p.configure(base);
                    const Pipeline::Result n = p.render(img, w, h, false);
                    CHECK(std::memcmp(n.rgb_out.data(), r.rgb_out.data(), r.rgb_out.size() * sizeof(float)) == 0);
                }
            }
        }

        // iir_step (fix round 1): sigma >= 3, the Young-van Vliet IIR blur every real photo uses. A vertical step (ProPhoto
        // grey 0.1 | 0.3) through the chain with spatial and stochastic effects off, so rgb_out is an exact step with flat
        // sides. 512x341: clarity sigma 6.1 (IIR), texture 1.0 (FIR); 2048x80: texture 3.1 and clarity 24.6 (both IIR).
        // (a) sign at the edge as step_edge_gain; (b) every pixel against detail_row_model (the pass with the GPU's own
        // FIR/IIR recursion in double) within 1e-5: this pins sign, gain and edge handling of the IIR path; (c) pixels
        // > 20 sigma from the edge unchanged: within 1e-6 at 512 (measured 4.2e-7); at 2048 (clarity sigma 24.6) within
        // 1e-5 (measured 4.95e-6, the same at 12 and 20 sigma): the float IIR in Blur settles up to ulp / G = 2^-24 / 0.0054
        // = 1.1e-5 away from a constant once an edge has passed through its state (G = 1 - c1 - c2 at that sigma), a
        // property of the existing Blur, not of this pass; a flat picture (no edge) stays exact; (d) GPU vs the
        // exact-Gaussian CPU reference apply_edit_detail_cpu at >= 4 sigma from the border: measured 2026-11-26 2.83e-3
        // (512, clarity +100), 1.66e-3 (512, -100/-60), 6.46e-3 (2048, +100/+100), 2.60e-3 (2048, -100/-60). That is the
        // Young-van Vliet approximation (spektrafilm's own fast_gaussian_filter), about 1-3 % of the step's change, not a
        // pass error ((b) agrees to float rounding), so (d) is bounded at 1e-2.
        {
            const Baked baked = load_baked(data_root());
            Pipeline p(ctx, baked);
            RenderSettings base;
            base.auto_exposure = false;
            base.spatial_effects = false;
            base.stochastic_effects = false;
            const Mat3 to_aces = inverse(baked.aces_to_prophoto);
            const auto step_aces = [&](int w, int h, double lo, double hi) {
                std::vector<float> v(size_t(w) * size_t(h) * 3);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const double g = x < w / 2 ? lo : hi;
                        const Vec3 a = to_aces * Vec3{g, g, g};
                        for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(a[size_t(c)]);
                    }
                return v;
            };
            struct Case {
                int w, h;
                double texture, clarity, far_limit;
            };
            const Case cases[] = {{512, 341, 0, 100, 1e-6}, {512, 341, -100, -60, 1e-6}, {2048, 80, 100, 100, 1e-5},
                                  {2048, 80, -100, -60, 1e-5}};
            for (const Case& k : cases) {
                RenderSettings s = base;
                s.edit.texture = k.texture;
                s.edit.clarity = k.clarity;
                p.configure(s);
                const Pipeline::Result r = p.render(step_aces(k.w, k.h, 0.1, 0.3), k.w, k.h, true);
                if (r.taps.count("rgb_pre_detail") == 0) {
                    std::cerr << "iir_step: no tap rgb_pre_detail\n";
                    CHECK(false);
                    continue;
                }
                const std::vector<float>& pre = r.taps.at("rgb_pre_detail");
                std::vector<float> ref = pre;
                apply_edit_detail_cpu(ref, k.w, k.h, s.edit);
                const double sig = std::max(k.texture != 0 ? texture_sigma(k.w, k.h) : 0.0,
                                            k.clarity != 0 ? clarity_sigma(k.w, k.h) : 0.0);
                const int e = k.w / 2, row = k.h / 2;
                const auto at = [&](const std::vector<float>& v, int x) { return double(v[(size_t(row) * k.w + x) * 3 + 1]); };
                const double sign = k.clarity > 0 ? 1 : -1;
                const double right = at(r.rgb_out, e) - at(pre, e), left = at(r.rgb_out, e - 1) - at(pre, e - 1);
                const std::vector<double> model = detail_row_model(
                    std::vector<double>(pre.begin() + size_t(row) * k.w * 3, pre.begin() + size_t(row + 1) * k.w * 3), k.w, k.h,
                    s.edit);
                double far = 0, vs_model = 0, vs_cpu = 0;
                for (int y = 0; y < k.h; ++y)
                    for (int x = 0; x < k.w; ++x)
                        for (int c = 0; c < 3; ++c) {
                            const size_t i = (size_t(y) * k.w + x) * 3 + c;
                            const double g = r.rgb_out[i];
                            vs_model = std::max(vs_model, std::abs(g - model[size_t(x) * 3 + c]));
                            if (std::abs(x - e + 0.5) > 20 * sig) far = std::max(far, std::abs(g - pre[i]));
                            if (x >= 4 * sig && x < k.w - 4 * sig)   // every column is constant: only x has a border
                                vs_cpu = std::max(vs_cpu, std::abs(g - ref[i]));
                        }
                std::printf("iir_step %dx%d texture %+.0f clarity %+.0f (sigma %.2f): left %+.4f right %+.4f, vs IIR model %.3g "
                            "(limit 1e-5), far %.3g (limit %.0e), vs exact Gaussian %.3g (limit 1e-2)\n",
                            k.w, k.h, k.texture, k.clarity, sig, left, right, vs_model, far, k.far_limit, vs_cpu);
                CHECK(sign * right > 1e-3);
                CHECK(sign * left < -1e-3);
                CHECK(vs_model <= 1e-5);
                CHECK(far <= k.far_limit);
                CHECK(vs_cpu <= 1e-2);
            }
            // flat: texture and clarity +100 on a flat picture move nothing beyond 1e-6 (the IIR's float rounding)
            for (const auto& [w, h] : {std::pair{512, 341}, std::pair{2048, 80}}) {
                RenderSettings s = base;
                s.edit.texture = 100;
                s.edit.clarity = 100;
                p.configure(s);
                const Pipeline::Result r = p.render(step_aces(w, h, 0.2, 0.2), w, h, true);
                const double d = r.taps.count("rgb_pre_detail") ? max_abs(r.rgb_out, r.taps.at("rgb_pre_detail")) : 1.0;
                std::printf("iir_flat %dx%d: max |out - in| %.3g (limit 1e-6)\n", w, h, d);
                CHECK(d <= 1e-6);
            }
        }

        // memory: the new GPU buffers of a 6000x4000 pipeline when texture and clarity come on (two blurs) are at most two
        // full-size RGB float buffers (P12-R6: Blur's scratch and the blurred copy)
        {
            const Baked baked = load_baked(data_root());
            const int w = 6000, h = 4000;
            Pipeline big(ctx, baked);
            RenderSettings s;
            s.auto_exposure = false;
            big.configure(s);
            big.set_input(ramp_aces(baked, w, h), w, h);
            big.render_gpu();
            const uint64_t a0 = ctx.counters().allocations, b0 = ctx.counters().device_bytes;
            s.edit.texture = 40;
            s.edit.clarity = 60;
            big.configure(s);
            big.render_gpu();
            big.render_gpu();   // a second frame allocates nothing more
            const uint64_t a1 = ctx.counters().allocations, b1 = ctx.counters().device_bytes;
            const double full = double(w) * h * 3 * sizeof(float);
            std::printf("memory 6000x4000 texture+clarity: %llu new GPU buffers, device %+.1f MiB (limit 2 x %.1f MiB)\n",
                        (unsigned long long)(a1 - a0), (double(b1) - double(b0)) / 1048576.0, full / 1048576.0);
            CHECK(a1 - a0 <= 2);
            CHECK(double(b1) - double(b0) <= 2 * full);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
