// film_light_gpu (plan 15 task 4, P15-R7): the light before the film (film_light.comp: the light leak and the date stamp
// added to the linear film raw after the highlight boost) on the GPU against a CPU reference in double, on the bitexact
// scene at 64x48 (and 48x64, 16x12). The marks off add no pass, tap or dispatch; the light is scene referred (it brightens
// with the exposure in every gain branch) and K1 is not restarted by an exposure change. Oracle-free.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/film_leak.hpp"
#include "engine/film_light.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "engine/white_balance.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 64, kH = 48;
const std::string kText = "'26 11 29";

struct Run {
    Pipeline::Result r;
    bool light_label = false;   // a "film_light" scope in the GPU profile
    bool expose_label = false;
    uint64_t dispatches = 0;
};

const std::vector<float>& tap(const Run& x, const char* name) {
    static const std::vector<float> none;
    const auto it = x.r.taps.find(name);
    if (it == x.r.taps.end()) {
        std::cerr << "no tap " << name << "\n";
        CHECK(false);
        return none;
    }
    return it->second;
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

std::vector<float> mirrored(const std::vector<float>& img, int w, int h) {
    std::vector<float> m(img.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) m[(size_t(y) * w + x) * 3 + c] = img[(size_t(y) * w + (w - 1 - x)) * 3 + c];
    return m;
}

// The light of the settings at gain 1 (raw units; the date's share over `gain`: it does not follow the exposure), H*W*3 in double: film_light.comp's formula with the CPU functions.
std::vector<double> light_field(const RenderSettings& s, const std::string& text, const Vec3& rgb, const Vec3& led, int w, int h, int turn = 0, double gain = 1) {
    std::vector<double> L(size_t(w) * h * 3, 0.0);
    if (s.marks.leak.active) {
        const LeakField f = leak_field(s.marks.leak, double(w) / h, s.film_format_mm, turn);
        const Vec3 back = leak_back_rgb(digest(s, data_dir()).film, s.marks.leak);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const double ax = std::clamp((x + 0.5) / w * f.w - 0.5, 0.0, f.w - 1.0), ay = std::clamp((y + 0.5) / h * f.h - 0.5, 0.0, f.h - 1.0);
                const int x0 = int(ax), y0 = int(ay), x1 = std::min(x0 + 1, f.w - 1), y1 = std::min(y0 + 1, f.h - 1);
                for (int k = 0; k < 2; ++k) {
                    const auto at = [&](int i, int j) { return double(f.ev[(size_t(j) * f.w + i) * 2 + k]); };
                    const double ev = std::lerp(std::lerp(at(x0, y0), at(x1, y0), ax - x0), std::lerp(at(x0, y1), at(x1, y1), ax - x0), ay - y0);
                    if (ev <= kLeakDark) continue;
                    for (int c = 0; c < 3; ++c) L[(size_t(y) * w + x) * 3 + c] += rgb[size_t(c)] * (k ? back[size_t(c)] : 1) * std::exp2(ev) * s.marks.leak.amount;
                }
            }
    }
    if (s.marks.stamp.active && !text.empty()) {
        const StampCamera& cam = stamp_camera(s.marks.stamp.camera);
        const StampMask m = turned(stamp_mask(cam, text, stamp_digit_height(cam, w, h, s.marks.stamp.size)), turn);
        const auto [ox, oy] = stamp_origin(Rect{0, 0, w, h}, m, cam, turn);
        for (int my = 0; my < m.h; ++my)
            for (int mx = 0; mx < m.w; ++mx) {
                const int x = ox + mx, y = oy + my;
                if (x < 0 || y < 0 || x >= w || y >= h) continue;
                const double a = m.a[size_t(my) * m.w + mx];
                for (int c = 0; c < 3; ++c) L[(size_t(y) * w + x) * 3 + c] += led[size_t(c)] * std::exp2(s.marks.stamp.ev) * a / gain;
            }
    }
    return L;
}

// max over elements of |got - ref| / max(|ref|, 1e-6), ref = base + L * g
double rel_err(const std::vector<float>& got, const std::vector<float>& base, const std::vector<double>& L, double g) {
    double e = 0;
    for (size_t i = 0; i < got.size() && i < base.size(); ++i) {
        const double ref = double(base[i]) + L[i] * g;
        e = std::max(e, std::abs(double(got[i]) - ref) / std::max(std::abs(ref), 1e-6));
    }
    return e;
}

// --draw <camera> <film> <grey> <stamp ev> <text> <w> <h> <ppm>: that date on a w x h grey, to lay over a scan
int draw(gpu::Context& ctx, const Baked& baked, char** a) {
    const int w = std::stoi(a[5]), h = std::stoi(a[6]);
    RenderSettings s;
    s.auto_exposure = false;
    s.film = a[1];
    s.scan_film = s.film.find("ektachrome") != std::string::npos;
    s.marks.stamp.active = true;
    s.marks.stamp.camera = a[0];
    s.marks.stamp.ev = std::stod(a[3]);
    Pipeline p(ctx, baked);
    p.set_stamp_text(a[4]);
    p.configure(s);
    const std::vector<float> out = p.render(std::vector<float>(size_t(w) * h * 3, std::stof(a[2])), w, h).rgb_out;
    std::ofstream f(a[7], std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (const float v : out) f.put(char(std::lround(std::clamp(v, 0.f, 1.f) * 255)));
    return 0;
}

// --leaks <film> <format mm> <kind> <first seed> <count> <amount> <w> <h> <float32 rgb file or a grey> <ppm>: that many leaks, under one another
int leaks(gpu::Context& ctx, const Baked& baked, char** a) {
    const int w = std::stoi(a[6]), h = std::stoi(a[7]), count = std::stoi(a[4]);
    std::vector<float> in(size_t(w) * h * 3);
    if (std::ifstream f(a[8], std::ios::binary); f) f.read(reinterpret_cast<char*>(in.data()), std::streamsize(in.size() * sizeof(float)));
    else std::fill(in.begin(), in.end(), std::stof(a[8]));
    RenderSettings s;
    s.auto_exposure = false;
    s.film = a[0];
    s.film_format_mm = std::stod(a[1]);
    s.scan_film = s.film.find("ektachrome") != std::string::npos || s.film.find("provia") != std::string::npos;
    if (is_bw(digest(s, data_dir()).film)) s.print = "kodak_2302";
    Pipeline p(ctx, baked);
    std::ofstream f(a[9], std::ios::binary);
    f << "P6\n" << w << " " << h * count << "\n255\n";
    for (int i = 0; i < count; ++i) {
        s.marks.leak = {true, a[2], std::stod(a[5]), 1.0, uint32_t(std::stoul(a[3]) + i)};
        std::printf("%u %s\n", s.marks.leak.seed, leak_kind_of(s.marks.leak, s.film_format_mm).c_str());
        p.configure(s);
        const std::vector<float> out = p.render(in, w, h).rgb_out;
        for (const float v : out) f.put(char(std::lround(std::clamp(v, 0.f, 1.f) * 255)));
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        gpu::Context ctx(true);
        const Baked baked = load_baked(data_root());
        if (argc == 10 && std::string(argv[1]) == "--draw") return draw(ctx, baked, argv + 2);
        if (argc == 12 && std::string(argv[1]) == "--leaks") return leaks(ctx, baked, argv + 2);
        const std::vector<float> img = scene(kW, kH);
        ctx.set_profiling(true);
        const auto run = [&](Pipeline& p, const RenderSettings& s, const std::string& text, const std::vector<float>& in,
                             int w, int h, int photo_turn = 0) {
            p.set_stamp_text(text, photo_turn);
            p.configure(s);
            ctx.take_profile();
            Run x;
            const uint64_t d0 = ctx.counters().dispatches;
            x.r = p.render(in, w, h, true);
            x.dispatches = ctx.counters().dispatches - d0;
            for (const auto& rec : ctx.take_profile()) {
                x.light_label = x.light_label || rec.label.find("film_light") != std::string::npos;
                x.expose_label = x.expose_label || rec.label.starts_with("expose/");
            }
            return x;
        };
        Pipeline p(ctx, baked);
        RenderSettings base;
        base.auto_exposure = false;
        const Run plain = run(p, base, "", img, kW, kH);
        const Vec3 rgb = [&] {
            Vec3 v = film_light_rgb(p.filming(), cct_duv_to_xy(5500, 0));
            for (double& c : v) c *= film_grey_raw(p.filming());
            return v;
        }();
        const auto led_of = [&](const RenderSettings& s) {
            const StampCamera& cam = stamp_camera(s.marks.stamp.camera);
            Vec3 v = film_light_rgb(p.filming(), cam.xy);
            for (double& c : v) c *= film_grey_raw(p.filming()) * std::exp2(cam.ev);
            return v;
        };

        // identity_bit and stamp_off_text_empty: no pass, tap, profile scope or extra dispatch; rgb_out bit for bit
        {
            RenderSettings off = base;   // every other field changed, both off
            off.marks.stamp.format = "yyyy_mm_dd";
            off.marks.stamp.corner = "flip";
            off.marks.stamp.size = 3;
            off.marks.leak.amount = 4;
            off.marks.leak.seed = 77;
            RenderSettings no_text = base;
            no_text.marks.stamp.active = true;
            RenderSettings zero = base;   // plan 15 task 5 (Ruling 10): a leak of amount 0 is off (no pass, K1's key unchanged)
            zero.marks.leak = {true, "wash", 0.0, 1.0, 7};
            const Run a = run(p, off, kText, img, kW, kH), b = run(p, no_text, "", img, kW, kH), z = run(p, zero, "", img, kW, kH);
            for (const Run* x : {&plain, &a, &b, &z}) {
                std::printf("identity: light scope %d, raw_light tap %d, dispatches %llu (plain %llu), rgb_out same %d\n",
                            int(x->light_label), int(x->r.taps.count("raw_light")), (unsigned long long)x->dispatches,
                            (unsigned long long)plain.dispatches, int(same_bits(x->r.rgb_out, plain.r.rgb_out)));
                CHECK(!x->light_label && x->r.taps.count("raw_light") == 0);
                CHECK(x->dispatches == plain.dispatches);
                CHECK(same_bits(x->r.rgb_out, plain.r.rgb_out));
                CHECK(std::none_of(x->r.timings_ms.begin(), x->r.timings_ms.end(), [](const auto& t) { return t.first == "film_light"; }));
            }
        }

        // leak_matches_cpu: the start of a roll, seed 3, amount 2, at exposure +0.5 (K1 branch: to_log scales by the gain)
        {
            RenderSettings s = base;
            s.exposure_ev = 0.5;
            s.marks.leak = {true, "roll_end", 2.0, 1.0, 3};
            const Run x = run(p, s, "", img, kW, kH);
            CHECK(x.light_label && x.dispatches == plain.dispatches + 1);
            const std::vector<double> L = light_field(s, "", rgb, led_of(s), kW, kH);
            const double e = rel_err(tap(x, "raw_light"), tap(x, "raw_lens"), L, std::exp2(0.5));
            double left = 0, right = 0;
            for (int y = 0; y < kH; ++y) {
                left = std::max(left, L[(size_t(y) * kW) * 3 + 1]);
                right = std::max(right, L[(size_t(y) * kW + kW - 1) * 3 + 1]);
            }
            std::printf("leak_matches_cpu: max rel err %.3g (limit 1e-4); light G left column %.4g, right column %.3g\n", e,
                        left, right);
            CHECK(e <= 1e-4);   // 2^(stops) in float
            CHECK(std::min(left, right) < 1e-2 * std::max(left, right));   // one side burnt, the other almost dark
            CHECK(!same_bits(x.r.rgb_out, plain.r.rgb_out));
        }

        // stamp_matches_cpu, stamp_clip, portrait: the lit pixels are exactly the mask's, outside bit for bit the no-stamp
        // raw, inside the CPU reference; both places; 64x48 size 1 and 3, 16x12 size 3 (clipped), 48x64 and mirrored
        // quadrant: every lit pixel in the corner's half (the date is longer than half of these small pictures)
        const auto check_stamp = [&](const char* what, RenderSettings s, const std::vector<float>& in, int w, int h,
                                     bool quadrant = true, int photo_turn = 0) {
            Pipeline q(ctx, baked);
            const Run x = run(q, s, kText, in, w, h, photo_turn);
            const int turn = stamp_turn(s.marks.stamp, photo_turn);
            const std::vector<double> L = light_field(s, kText, rgb, led_of(s), w, h, turn);
            const std::vector<float>& lit = tap(x, "raw_light");
            const std::vector<float>& raw = tap(x, "raw_lens");
            int wrong = 0, n_lit = 0, outside_quadrant = 0;
            for (int y = 0; y < h; ++y)
                for (int xx = 0; xx < w; ++xx) {
                    const size_t i = (size_t(y) * w + xx) * 3;
                    bool want = false;   // the far glow's tail is less than a float's last bit in a bright pixel
                    for (int k = 0; k < 3; ++k) want |= float(double(raw[i + k]) + L[i + k]) != raw[i + k];
                    const bool got = lit.size() == raw.size() && std::memcmp(&lit[i], &raw[i], 12) != 0;
                    wrong += want != got;
                    if (got) {
                        ++n_lit;
                        const bool right = xx >= w / 2, bottom = y >= h / 2;
                        outside_quadrant += quadrant && (turn % 2 ? right != (turn == 3) : bottom != (turn == 0));
                    }
                }
            const double e = rel_err(lit, raw, L, 1.0);
            const bool finite = std::all_of(x.r.rgb_out.begin(), x.r.rgb_out.end(), [](float v) { return std::isfinite(v); });
            std::printf("%-26s %dx%d corner %s size %.0f: %d lit, %d wrong, %d outside the corner's quadrant, rel err %.3g, "
                        "finite %d\n",
                        what, w, h, s.marks.stamp.corner.c_str(), s.marks.stamp.size, n_lit, wrong, outside_quadrant, e,
                        int(finite));
            CHECK(n_lit > 0 && wrong == 0 && outside_quadrant == 0);
            CHECK(e <= 1e-5);
            CHECK(finite);
        };
        {
            RenderSettings s = base;
            s.marks.stamp.active = true;
            for (const char* cam : {"contax_t2", "bigmini_f", "af600_qd", "natura_classica"}) {   // each camera's own place, on both turns too
                s.marks.stamp.camera = cam;
                s.marks.stamp.size = 1;
                for (const char* c : {"camera", "flip"}) {
                    s.marks.stamp.corner = c;
                    check_stamp(cam, s, img, kW, kH);
                    check_stamp("upright", s, scene(48, 64), 48, 64, true, 3);
                }
            }
            s.marks.stamp.camera = "contax_t2";
            s.marks.stamp.corner = "camera";
            s.marks.stamp.size = 3;
            check_stamp("stamp_clip", s, img, kW, kH, false);
            s.marks.stamp.camera = "natura_classica";
            check_stamp("stamp_clip (16x12)", s, scene(16, 12), 16, 12, false);
            {   // that stamp really reaches past the picture's left edge
                const StampCamera& cam = stamp_camera("natura_classica");
                const StampMask m = stamp_mask(cam, kText, stamp_digit_height(cam, 16, 12, 3));
                CHECK(stamp_origin(Rect{0, 0, 16, 12}, m, cam, 0).first < 0);
            }
            s.marks.stamp.size = 1;
            const std::vector<float> tall = scene(48, 64);
            check_stamp("portrait", s, tall, 48, 64, true, 1);
            check_stamp("portrait mirrored", s, mirrored(tall, 48, 64), 48, 64, true, 1);
            s.marks.stamp.corner = "flip";
            check_stamp("portrait mirrored flip", s, mirrored(tall, 48, 64), 48, 64, true, 1);
        }

        // gain_scene_referred: the leak's contribution in the raw at exposure +1 is twice the one at 0, the date's the same, with boost_ev 0, with
        // boost_ev 2 (the gain in the expose matrix, to_log scale 1) and with a Scene Curve; the boost does not see it
        {
            CurveSet curve;
            curve.luma.points = {{0, 0}, {0.4, 0.5}, {1, 1}};
            for (int c6 = 0; c6 < 6; ++c6) {
                const int branch = c6 / 2, times = c6 % 2 ? 1 : 2;   // the leak, then the date
                RenderSettings s = base;
                if (times == 2) s.marks.leak = {true, "bands", 2.0, 1.5, 11};
                else s.marks.stamp.active = true;
                if (branch == 1) s.boost_ev = 2;
                if (branch == 2) s.scene_curve = curve;
                std::vector<double> contrib[2];
                for (int ev = 0; ev < 2; ++ev) {
                    s.exposure_ev = ev;
                    const Run x = run(p, s, kText, img, kW, kH);
                    const std::vector<float>& lit = tap(x, "raw_light");
                    const std::vector<float>& raw = tap(x, "raw_lens");
                    contrib[ev].resize(lit.size());
                    for (size_t i = 0; i < lit.size() && i < raw.size(); ++i) contrib[ev][i] = double(lit[i]) - raw[i];
                    const double e = rel_err(lit, raw, light_field(s, kText, rgb, led_of(s), kW, kH, 0, std::exp2(ev)), std::exp2(ev));
                    CHECK(e <= 1e-5);
                    if (branch == 1) {   // the boost's maximum is taken before the light: the raw under it as without it
                        RenderSettings dark = s;
                        dark.marks = {};
                        Pipeline q(ctx, baked);
                        CHECK(same_bits(raw, tap(run(q, dark, "", img, kW, kH), "raw_lens")));
                    }
                }
                double worst = 0, top = 0;
                for (size_t i = 0; i < contrib[0].size() && i < contrib[1].size(); ++i) {
                    worst = std::max(worst, std::abs(contrib[1][i] - times * contrib[0][i]));
                    top = std::max(top, std::abs(contrib[1][i]));
                }
                std::printf("gain_scene_referred %s: max |C(+1) - %d C(0)| / max C %.3g (limit 1e-5)\n",
                            branch == 0 ? "boost 0   " : branch == 1 ? "boost 2   " : "scene curve", times, worst / top);
                CHECK(top > 0 && worst <= 1e-5 * top);
            }
        }

        // k1_not_restarted: render_gpu with the leak on; an exposure change goes from K1 (no expose scope; with the date on it restarts), equal to a cold
        // render; a leak amount, a stamp text or a stamp corner change restarts K1
        {
            Pipeline k(ctx, baked);
            RenderSettings s = base;
            s.marks.leak = {true, "auto", 1.0, 1.0, 5};
            std::string text = kText;
            k.set_input(img, kW, kH);
            std::vector<float> out(img.size()), cold(img.size());
            const auto frame = [&](const char* what, bool want_expose) {
                k.set_stamp_text(text);
                k.configure(s);
                ctx.take_profile();
                k.render_gpu();
                bool expose = false;
                for (const auto& rec : ctx.take_profile()) expose = expose || rec.label.starts_with("expose/");
                k.read_output(out);
                Pipeline c(ctx, baked);
                c.set_stamp_text(text);
                c.configure(s);
                c.set_input(img, kW, kH);
                c.render_gpu();
                c.read_output(cold);
                std::printf("k1 %-22s expose %d (want %d), equal to a cold render %d\n", what, int(expose), int(want_expose),
                            int(same_bits(out, cold)));
                CHECK(expose == want_expose);
                CHECK(same_bits(out, cold));
            };
            frame("first", true);
            s.exposure_ev = 0.7;
            frame("exposure_ev 0.7", false);
            s.exposure_ev = -0.4;
            frame("exposure_ev -0.4", false);
            s.marks.stamp.active = true;
            frame("stamp on", true);
            s.exposure_ev = 0.1;
            frame("exposure_ev, stamp on", true);
            s.marks.leak.amount = 3;
            frame("leak amount 3", true);
            text = "'09 01 05";
            frame("stamp text", true);
            s.marks.stamp.corner = "flip";
            frame("stamp corner", true);
            s.marks.stamp.camera = "af600_qd";
            frame("stamp camera", true);
            s.marks.stamp.ev = 5;
            frame("stamp ev", true);
            s.marks.border = {"black", 0.05};   // the app draws the border around the render: K1 stays, stamp or not
            frame("border with stamp", false);
            s.marks.border.width = 0.1;
            frame("border width, stamp on", false);
            s.exposure_ev = 0.2;
            frame("exposure_ev 0.2", true);
            s.marks = {};
            frame("marks off", true);
            s.exposure_ev = 0;
            frame("marks off, exposure 0", false);
            s.marks.leak = {true, "auto", 0.0, 1.0, 5};   // plan 15 task 5 (Ruling 10): amount 0 keys K1 as the marks off
            frame("leak amount 0", false);
            s.marks.border = {"white", 0.08};
            frame("border, stamp off", false);
        }

        // mist_and_lens_pass_by (owner 2027-01-01, spec item 158): the camera mist and the lens blur do not touch the date and the leak: the raw under
        // them is the one without them, and they add exactly their own light; on drag frames a change of them keeps the mist's result (KM)
        {
            RenderSettings s = base;
            s.mist = {true, "black_pro_mist", 1.0};
            s.lens_blur_um = 30;
            RenderSettings dark = s;
            s.marks.stamp.active = true;
            s.marks.leak = {true, "bands", 1.0, 1.0, 2};
            Pipeline q(ctx, baked);
            const Run x = run(q, s, kText, img, kW, kH), d = run(q, dark, "", img, kW, kH);
            const double e = rel_err(tap(x, "raw_light"), tap(x, "raw_lens"), light_field(s, kText, rgb, led_of(s), kW, kH), 1.0);
            std::printf("mist_and_lens_pass_by: rel err %.3g (limit 1e-5)\n", e);
            CHECK(e <= 1e-5);
            CHECK(same_bits(tap(x, "raw_lens"), tap(d, "raw_lens")) && !same_bits(tap(x, "raw_lens"), tap(x, "raw_boost")));

            Pipeline k(ctx, baked);
            k.set_input(img, kW, kH);
            k.set_drag_lite(true);
            std::vector<float> out(img.size()), cold(img.size());
            const auto frame = [&](const char* what, bool want_mist) {
                const auto render = [&](Pipeline& r, std::vector<float>& to) {
                    r.set_stamp_text(kText);
                    r.configure(s);
                    ctx.take_profile();
                    r.render_gpu();
                    bool mist = false;
                    for (const auto& rec : ctx.take_profile()) mist = mist || rec.label.starts_with("expose/mist");
                    r.read_output(to);
                    return mist;
                };
                const bool mist = render(k, out);
                Pipeline c(ctx, baked);
                c.set_input(img, kW, kH);
                c.set_drag_lite(true);
                render(c, cold);
                std::printf("mist kept %-18s mist %d (want %d), equal to a cold render %d\n", what, int(mist), int(want_mist), int(same_bits(out, cold)));
                CHECK(mist == want_mist && same_bits(out, cold));
            };
            frame("first", true);
            s.marks.stamp.ev = 4;
            frame("stamp ev", false);
            s.marks.leak.amount = 2;
            frame("leak amount", false);
            s.exposure_ev = 0.5;
            frame("exposure_ev", false);
            s.marks = {};
            frame("marks off", false);
            s.mist.strength = 0.5;
            frame("mist strength", true);
        }

        // halation_carries: a lit stamp pixel spreads into its neighbours with halation on (the pass is before it), not off
        for (const bool hal : {true, false}) {
            RenderSettings s = base;
            s.halation_active = hal;
            s.marks.stamp.active = true;
            s.marks.stamp.size = 3;
            Pipeline q(ctx, baked);
            const Run on = run(q, s, kText, img, kW, kH);
            RenderSettings dark = s;
            dark.marks = {};
            const Run off = run(q, dark, "", img, kW, kH);
            const std::vector<double> L = light_field(s, kText, rgb, led_of(s), kW, kH);
            const std::vector<float>& a = tap(on, "raw_halation");
            const std::vector<float>& b = tap(off, "raw_halation");
            int spread = 0;   // values that got light from their neighbours' digits, not only their own
            for (size_t i = 0; i < L.size() && i < a.size() && i < b.size(); ++i) spread += std::abs(a[i] - b[i] - L[i]) > 1e-5 * (b[i] + L[i]);
            std::printf("halation_carries halation %d: %d values got their neighbours' light\n", int(hal), spread);
            CHECK(hal ? spread > 0 : spread == 0);
        }

        // bw_film: a BW film's light is the same on every lane (its raw is one channel upstream: lane 0); it shows
        {
            RenderSettings s = base;
            s.film = "kodak_doublex";
            s.print = "kodak_2302";
            Pipeline q(ctx, baked);
            RenderSettings dark = s;
            const Run off = run(q, dark, "", img, kW, kH);
            s.marks.stamp.active = true;
            s.marks.leak = {true, "bands", 1.0, 1.0, 2};
            const Run x = run(q, s, kText, img, kW, kH);
            const std::vector<float>& lit = tap(x, "raw_light");
            const std::vector<float>& raw = tap(x, "raw_lens");
            double lanes = 0, top = 0;
            for (size_t i = 0; i + 2 < lit.size() && i + 2 < raw.size(); i += 3) {
                const double c0 = double(lit[i]) - raw[i], c1 = double(lit[i + 1]) - raw[i + 1], c2 = double(lit[i + 2]) - raw[i + 2];
                lanes = std::max({lanes, std::abs(c0 - c1), std::abs(c1 - c2)});
                top = std::max(top, std::abs(c0));
            }
            std::printf("bw_film: lane difference of the light %.3g of %.3g, rgb_out changed %d\n", lanes, top,
                        int(!same_bits(x.r.rgb_out, off.r.rgb_out)));
            CHECK(top > 0 && lanes <= 1e-6 * top);
            CHECK(!same_bits(x.r.rgb_out, off.r.rgb_out));
        }

        // film None: the light has no film to land on; the pass is skipped and the render is film None's own
        {
            RenderSettings s = base;
            s.film = "";
            Pipeline q(ctx, baked);
            const Run n = run(q, s, "", img, kW, kH);
            s.marks.leak.active = true;
            s.marks.stamp.active = true;
            const Run x = run(q, s, kText, img, kW, kH);
            CHECK(!x.light_label && same_bits(x.r.rgb_out, n.r.rgb_out));
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
