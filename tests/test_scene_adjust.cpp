// test_scene_adjust: the pre-film scene adjustments' model (plan 18 task 1, P18-R2): its one number table, identity and effective(),
// the JSON and the settings' "scene" key; Calibration's math (plan 18 task 2, P18-R4): the AP1 primaries, calibration_matrix and
// apply_calibration (the Shadows Tint); the noise reduction's parameters (task 3); Dehaze's radius and haze light (task 4, P18-R6);
// Sharpen's table, effective(), JSON and settings key (plan 19 task 1, P19-R2).
// The sharpening's CPU reference (plan 19 task 2, P19-R4): sharpen_params, apply_sharpen_cpu's flat picture, overshoot, mask, colour and
// negative values.
// Defringe's CPU reference (plan 20b task 4, P20b-R11): luminance kept, flat areas and colours outside the bands keep their bits, the
// purple and green bands, grey edges, the band's hue range.
// The moire's CPU reference (plan 25b task 2, P25b-R4, R5): a grating's colour removed and the w = 0 half kept, the luminance kept at
// a red | blue edge, preview against original, the skips.
// CPU, no GPU.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/paths.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings.hpp"
#include "engine/settings_json.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace otaru;
using Json = nlohmann::json;

// what() of the exception of type E that fn throws; a marker when it throws something else or nothing.
template <class E>
std::string what_of(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const E& e) {
        return e.what();
    } catch (...) {
        return "<other exception>";
    }
    return "<no exception>";
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

void numbers() {
    const char* order[] = {"shadows_tint", "red_hue", "red_saturation", "green_hue", "green_saturation", "blue_hue", "blue_saturation",
                           "dehaze", "nr_luminance", "nr_luminance_detail", "nr_luminance_contrast", "nr_color", "nr_color_detail",
                           "nr_color_smoothness"};
    const auto t = scene_numbers();
    CHECK(t.size() == 14);
    for (size_t i = 0; i < t.size() && i < 14; ++i) {
        CHECK(t[i].key == order[i]);
        const double* v = scene_number(SceneAdjust{}, t[i].key);
        CHECK(v != nullptr && *v == t[i].def);
        const bool nr = t[i].key.starts_with("nr_");
        CHECK(t[i].min == (nr ? 0 : -100) && t[i].max == 100);
    }
    SceneAdjust a;
    CHECK(scene_number(a, "nope") == nullptr && scene_number(SceneAdjust{}, "") == nullptr);
    *scene_number(a, "dehaze") = 12;
    CHECK(a.dehaze == 12);   // the slot is the member
}

void identity() {
    CHECK(SceneAdjust{}.identity() && SceneAdjust{}.calibration_identity() && !SceneAdjust{}.spatial_on());
    SceneAdjust a;
    a.nr_luminance_detail = 80;   // idle: no amount
    CHECK(a.identity() && !(a == SceneAdjust{}));
    a.nr_luminance = 1;
    CHECK(!a.identity() && a.nr_on() && a.spatial_on());
    SceneAdjust b;
    b.nr_luminance_detail = 80, b.nr_luminance_contrast = 30, b.nr_color_detail = 10, b.nr_color_smoothness = 90;
    const SceneAdjust e = b.effective();
    CHECK(e == SceneAdjust{});   // both amounts 0: all four back to their defaults
    CHECK(e.nr_luminance_detail == 50 && e.nr_luminance_contrast == 0 && e.nr_color_detail == 50 && e.nr_color_smoothness == 50);
    b.nr_color = 5;   // the colour pair is live now, the luminance pair still idle
    const SceneAdjust f = b.effective();
    CHECK(f.nr_color_detail == 10 && f.nr_color_smoothness == 90 && f.nr_luminance_detail == 50 && f.nr_luminance_contrast == 0);
    SceneAdjust h;
    h.dehaze = -1;
    CHECK(h.spatial_on() && !h.nr_on() && !h.identity() && h.calibration_identity());
    SceneAdjust c;
    c.shadows_tint = 1;
    CHECK(!c.calibration_identity() && !c.identity() && !c.spatial_on());
    for (const SceneNumber& n : scene_numbers()) {   // each of the seven calibration fields alone breaks calibration_identity
        SceneAdjust s;
        *scene_number(s, n.key) = 1;
        const bool cal = !n.key.starts_with("nr_") && n.key != "dehaze";
        CHECK(s.calibration_identity() == !cal);
    }
}

void json() {
    SceneAdjust a;
    double v = -97;
    for (const SceneNumber& n : scene_numbers()) *scene_number(a, n.key) = n.min < 0 ? (v += 13.5) : (v = 42) / 2;   // every field away from its default
    const Json j = scene_adjust_json(a);
    CHECK(j.size() == 14);
    CHECK(scene_adjust_from(j, "t") == a);
    CHECK(scene_adjust_from(Json::parse(j.dump()), "t") == a);   // through the text a record holds
    CHECK(scene_adjust_json(SceneAdjust{}).dump() == scene_adjust_json(scene_adjust_from(scene_adjust_json(SceneAdjust{}), "t")).dump());
    Json lost = j;
    lost.erase("dehaze");
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(lost, "t"); }), "scene: no \"dehaze\""));
    Json extra = j;
    extra["x"] = 1;
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(extra, "t"); }), "unknown key \"x\""));
    Json text = j;
    text["dehaze"] = "5";
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(text, "t"); }), "scene.dehaze"));
    Json big = j;
    big["dehaze"] = 101;
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(big, "t"); }), "scene.dehaze"));
    Json neg = j;
    neg["nr_color"] = -1;
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(neg, "t"); }), "scene.nr_color"));
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(Json::array(), "t"); }), "not an object"));
    CHECK(has(what_of<std::runtime_error>([&] { scene_adjust_from(Json::object(), "where"); }), "where: scene: no "));
}

void check_values() {
    for (const SceneNumber& n : scene_numbers()) {
        SceneAdjust a;
        *scene_number(a, n.key) = n.min, check_scene_adjust(a);
        *scene_number(a, n.key) = n.max, check_scene_adjust(a);
        *scene_number(a, n.key) = n.max + 0.5;
        CHECK(has(what_of<std::invalid_argument>([&] { check_scene_adjust(a); }), "scene." + std::string(n.key) + ": "));
        *scene_number(a, n.key) = n.min - 0.5;
        CHECK(has(what_of<std::invalid_argument>([&] { check_scene_adjust(a); }), "scene." + std::string(n.key) + ": "));
        *scene_number(a, n.key) = std::numeric_limits<double>::quiet_NaN();
        CHECK(has(what_of<std::invalid_argument>([&] { check_scene_adjust(a); }), "scene." + std::string(n.key) + ": not a finite"));
    }
}

void settings() {
    const RenderSettings d;
    const Json j = render_settings_json(d);
    CHECK(j.contains("scene") && j.at("scene") == scene_adjust_json(SceneAdjust{}));
    Json without = j;
    without.erase("scene");
    CHECK(render_settings_from(without, "t").scene == SceneAdjust{});
    RenderSettings s;
    s.scene.red_hue = 20;
    s.scene.nr_luminance = 30;
    s.scene.nr_luminance_detail = 70;
    CHECK(render_settings_from(render_settings_json(s), "t") == s);
    CHECK(render_settings_from(render_settings_json(s), "t").scene == s.scene);
    RenderSettings bad;
    bad.scene.nr_color = 150;
    CHECK(has(what_of<std::invalid_argument>([&] { digest(bad, data_dir()); }), "scene.nr_color: "));
    const std::string w = what_of<std::invalid_argument>([&] { digest(bad, data_dir()); });
    CHECK(w.starts_with("scene.nr_color: "));
    CHECK(digest(s, data_dir()).s == s);   // a good scene digests
}


// plan 19 task 1 (P19-R2): Sharpen's model

void sharpen_numbers_table() {
    const char* order[] = {"amount", "radius", "detail", "masking"};
    const double lo[] = {0, 0.5, 0, 0}, hi[] = {150, 3.0, 100, 100};
    const auto t = sharpen_numbers();
    CHECK(t.size() == 4);
    for (size_t i = 0; i < t.size() && i < 4; ++i) {
        CHECK(t[i].key == order[i]);
        const double* v = sharpen_number(Sharpen{}, t[i].key);
        CHECK(v != nullptr && *v == t[i].def);   // the def is the struct's own default
        CHECK(t[i].min == lo[i] && t[i].max == hi[i]);
    }
    Sharpen s;
    CHECK(sharpen_number(s, "nope") == nullptr && sharpen_number(Sharpen{}, "") == nullptr);
    *sharpen_number(s, "masking") = 12;
    CHECK(s.masking == 12);   // the slot is the member
}

void sharpen_effective() {
    CHECK(!Sharpen{}.on());
    const Sharpen idle{0, 2.5, 80, 40};
    CHECK(!idle.on() && idle.effective() == Sharpen{} && !(idle == Sharpen{}));
    const Sharpen one{1, 2.5, 80, 40};
    CHECK(one.on() && one.effective() == one);
}

void sharpen_json_roundtrip() {
    const Sharpen s{40, 2.25, 60, 35};
    const Json j = sharpen_json(s);
    CHECK(j.size() == 4 && j.at("amount") == 40.0 && j.at("radius") == 2.25);
    CHECK(sharpen_from(j, "t") == s);
    CHECK(sharpen_from(Json::parse(j.dump()), "t") == s);
    Json lost = j;
    lost.erase("radius");
    CHECK(has(what_of<std::runtime_error>([&] { sharpen_from(lost, "t"); }), "sharpen: no \"radius\""));
    Json extra = j;
    extra["x"] = 1;
    CHECK(has(what_of<std::runtime_error>([&] { sharpen_from(extra, "t"); }), "unknown key \"x\""));
    Json text = j;
    text["radius"] = "2";
    CHECK(has(what_of<std::runtime_error>([&] { sharpen_from(text, "t"); }), "sharpen.radius"));
    Json big = j;
    big["radius"] = 3.5;
    CHECK(has(what_of<std::runtime_error>([&] { sharpen_from(big, "t"); }), "sharpen.radius"));
    CHECK(has(what_of<std::runtime_error>([&] { sharpen_from(Json::array(), "t"); }), "not an object"));
    for (const SceneNumber& n : sharpen_numbers()) {
        Sharpen a;
        *sharpen_number(a, n.key) = n.min, check_sharpen(a);
        *sharpen_number(a, n.key) = n.max, check_sharpen(a);
        *sharpen_number(a, n.key) = n.max + 0.5;
        CHECK(has(what_of<std::invalid_argument>([&] { check_sharpen(a); }), "sharpen." + std::string(n.key) + ": "));
        *sharpen_number(a, n.key) = n.min - 0.5;
        CHECK(has(what_of<std::invalid_argument>([&] { check_sharpen(a); }), "sharpen." + std::string(n.key) + ": "));
        *sharpen_number(a, n.key) = std::numeric_limits<double>::quiet_NaN();
        CHECK(has(what_of<std::invalid_argument>([&] { check_sharpen(a); }), "sharpen." + std::string(n.key) + ": not a finite"));
    }
}

void sharpen_settings() {
    const Json j = render_settings_json(RenderSettings{});
    CHECK(j.contains("sharpen") && j.at("sharpen") == sharpen_json(Sharpen{}));
    Json without = j;
    without.erase("sharpen");
    CHECK(render_settings_from(without, "t").sharpen == Sharpen{});
    RenderSettings s;
    s.sharpen = {40, 2, 60, 30};
    CHECK(render_settings_from(render_settings_json(s), "t").sharpen == s.sharpen);
    RenderSettings bad;
    bad.sharpen.amount = 151;
    CHECK(what_of<std::invalid_argument>([&] { digest(bad, data_dir()); }).starts_with("sharpen.amount: "));
    CHECK(digest(s, data_dir()).s == s);   // a good sharpening digests
}

// plan 18 task 2: Calibration (P18-R4)

const Mat3 kIdentity{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
const char* const kHueSat[] = {"red_hue", "red_saturation", "green_hue", "green_saturation", "blue_hue", "blue_saturation"};

// AP1 (ACEScg) RGB <-> AP0 (ACES2065-1), one white
Mat3 ap1_to_ap0(const Baked& b) { return inverse(b.aces.rgb_to_xyz) * rgb_to_xyz(kAp1Red, kAp1Green, kAp1Blue, b.aces.whitepoint); }

SceneAdjust with(const char* key, double v) {
    SceneAdjust a;
    *scene_number(a, key) = v;
    return a;
}

// apply_calibration(a, C, b, .) of an AP1 colour, back in AP1
Vec3 calibrated_ap1(const SceneAdjust& a, const Baked& b, Vec3 ap1) {
    const Mat3 to0 = ap1_to_ap0(b);
    return inverse(to0) * apply_calibration(a, calibration_matrix(a, b), b, to0 * ap1);
}

void ap1_matrix(const Baked& b) {
    // ACES AP1 -> XYZ (ACES TB-2014-004)
    const double ref[3][3] = {{0.6624541811, 0.1340042065, 0.1561876870},
                              {0.2722287168, 0.6740817658, 0.0536895174},
                              {-0.0055746495, 0.0040607335, 1.0103391003}};
    const Mat3 m = rgb_to_xyz(kAp1Red, kAp1Green, kAp1Blue, b.aces.whitepoint);
    double worst = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) worst = std::max(worst, std::abs(m.m[i][j] - ref[i][j]));
    std::printf("ap1_matrix: white (%.5f, %.5f), max |diff| %.3g\n", b.aces.whitepoint[0], b.aces.whitepoint[1], worst);
    CHECK(worst <= 1e-7);
}

void cal_identity(const Baked& b) {
    CHECK(calibration_matrix(SceneAdjust{}, b) == kIdentity);
    CHECK(calibration_matrix(with("shadows_tint", 30), b) == kIdentity);   // the tint is not in the matrix
    CHECK(calibration_matrix(with("dehaze", 30), b) == kIdentity && calibration_matrix(with("nr_luminance", 30), b) == kIdentity);
    for (const char* k : kHueSat) CHECK(!(calibration_matrix(with(k, 1), b) == kIdentity));
}

// each hue / saturation at +-100 keeps a grey grey (the WB eyedropper need not go through Calibration, P18-R3)
void cal_grey(const Baked& b) {
    const Mat3 to0 = ap1_to_ap0(b);
    double worst = 0;
    for (const char* k : kHueSat)
        for (const double v : {-100.0, 100.0}) {
            const SceneAdjust a = with(k, v);
            const Mat3 c = calibration_matrix(a, b);
            for (const double g : {0.01, 0.18, 4.0}) {
                const Vec3 x = to0 * Vec3{g, g, g};
                const Vec3 r = apply_calibration(a, c, b, x);
                const double scale = std::max({std::abs(x[0]), std::abs(x[1]), std::abs(x[2])});
                for (int i = 0; i < 3; ++i) worst = std::max(worst, std::abs(r[size_t(i)] - x[size_t(i)]) / scale);
            }
        }
    std::printf("cal_grey: max rel %.3g\n", worst);
    CHECK(worst <= 1e-12);
}

void cal_hue_direction(const Baked& b) {
    const auto ratio = [&](const char* key, double v, Vec3 ap1, int num, int den) {
        const Vec3 r = calibrated_ap1(with(key, v), b, ap1);
        return r[size_t(num)] / r[size_t(den)];
    };
    const Vec3 red{1, 0, 0}, green{0, 1, 0}, blue{0, 0, 1};
    // with no change the ratios are the colour's (0); a turned primary gains the neighbour it turns to
    const double rp_g = ratio("red_hue", 100, red, 1, 0), rp_b = ratio("red_hue", 100, red, 2, 0);
    const double rm_b = ratio("red_hue", -100, red, 2, 0);
    const double gp_b = ratio("green_hue", 100, green, 2, 1), bp_r = ratio("blue_hue", 100, blue, 0, 2);
    std::printf("cal_hue_direction: red +100 G/R %.4f B/R %.4f, red -100 B/R %.4f, green +100 B/G %.4f, blue +100 R/B %.4f\n", rp_g,
                rp_b, rm_b, gp_b, bp_r);
    CHECK(rp_g > 0.01 && rp_b <= 1e-12);
    CHECK(rm_b > 0.01);
    CHECK(gp_b > 0.01);
    CHECK(bp_r > 0.01);
}

void cal_saturation(const Baked& b) {
    const Vec2 w = b.aces.whitepoint;
    const auto dist = [&](const SceneAdjust& a, Vec3 ap1) {   // xy distance of the calibrated colour from the white
        const Vec2 xy = XYZ_to_xy(b.aces.rgb_to_xyz * (ap1_to_ap0(b) * calibrated_ap1(a, b, ap1)));
        return std::hypot(xy[0] - w[0], xy[1] - w[1]);
    };
    const struct {
        const char* key;
        Vec3 ap1;
    } cases[] = {{"red_saturation", {1, 0.5, 0.5}}, {"green_saturation", {0.5, 1, 0.5}}, {"blue_saturation", {0.5, 0.5, 1}}};
    for (const auto& c : cases) {
        const double d0 = dist(SceneAdjust{}, c.ap1), dp = dist(with(c.key, 100), c.ap1), dm = dist(with(c.key, -100), c.ap1);
        std::printf("cal_saturation: %s xy distance -100 %.4f, 0 %.4f, +100 %.4f\n", c.key, dm, d0, dp);
        CHECK(dp > d0 * 1.05 && dm < d0 * 0.95);
    }
}

void cal_tint(const Baked& b) {
    const Vec3 y_row{b.aces.rgb_to_xyz.m[1][0], b.aces.rgb_to_xyz.m[1][1], b.aces.rgb_to_xyz.m[1][2]};
    const auto grey = [&](double y) {   // an AP0 grey of luminance y
        const double k = y / (y_row[0] + y_row[1] + y_row[2]);
        return Vec3{k, k, k};
    };
    for (const double t : {100.0, -100.0}) {
        const SceneAdjust a = with("shadows_tint", t);
        const Vec3 dark = apply_calibration(a, calibration_matrix(a, b), b, grey(0.005));
        const Vec3 bright = apply_calibration(a, calibration_matrix(a, b), b, grey(1));
        const double ld = std::log2(dark[1] / dark[0]), lb = std::log2(bright[1] / bright[0]);
        std::printf("cal_tint: t %+.0f log2(G/R) at Y 0.005 %+.4f, at Y 1 %+.4f\n", t, ld, lb);
        CHECK(t > 0 ? ld <= -0.85 : ld >= 0.85);
        CHECK(std::abs(lb) <= 0.05 && (lb < 0) == (t > 0));
        CHECK(dark[0] == dark[2] && bright[0] == bright[2]);
    }
}

// plan 18 task 3: the noise reduction's parameters (P18-R5)
void nr_params_values() {
    const auto near = [](double a, double b) { return std::abs(a - b) <= 1e-12 * std::abs(b); };
    SceneAdjust a;
    a.nr_luminance = 100, a.nr_luminance_detail = 50;
    NrParams p = nr_params(a, 1);
    std::printf("nr_params: L 100 D 50: sigma %.6g eps %.6g; colour sigma %.3g\n", p.luma_sigma, p.luma_eps, p.color_sigma);
    CHECK(near(p.luma_sigma, 2.0) && near(p.luma_eps, 9e-4) && p.luma_contrast == 0);
    CHECK(p.color_sigma == 0);   // nr_color 0: off
    a.nr_luminance_detail = 0;
    CHECK(near(nr_params(a, 1).luma_eps, 4 * 9e-4));
    a.nr_luminance_detail = 100;
    CHECK(near(nr_params(a, 1).luma_eps, 0.25 * 9e-4));
    a.nr_luminance_contrast = 40;
    CHECK(near(nr_params(a, 1).luma_contrast, 0.4));
    SceneAdjust c;
    c.nr_color = 100, c.nr_color_smoothness = 100;
    p = nr_params(c, 2);
    std::printf("nr_params: C 100 S 100 k 2: sigma %.6g eps %.6g\n", p.color_sigma, p.color_eps);
    CHECK(near(p.color_sigma, 5.0) && near(p.color_eps, 0.03 * 0.03) && p.luma_sigma == 0 && p.luma_eps == 0);
    c.nr_color_detail = 0;
    CHECK(near(nr_params(c, 1).color_eps, 4 * 0.03 * 0.03));
    CHECK(near(nr_params(SceneAdjust{.nr_luminance = 60}, 3).luma_sigma, 1.4 / 3));
}

// plan 18 task 4: Dehaze's radius and haze light (P18-R6)
void haze_radius() {
    CHECK(dehaze_radius(6000, 4000) == 60 && dehaze_radius(3000, 2000) == 30);
    CHECK(dehaze_radius(40, 30) == 1 && dehaze_radius(1, 1) == 1);
}

void haze_light_sky() {
    constexpr int w = 64, h = 43;
    std::vector<float> v(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) {
                const double sky[3] = {0.75, 0.8, 0.85};
                // below the sky: 8-px colour cells, one channel 0.01, the other two 0.2..0.9
                const int cell = x / 8 + y / 8, dark = cell % 3;
                const double colour = c == dark ? 0.01 : 0.2 + 0.1 * ((cell + c) % 8);
                v[(size_t(y) * w + x) * 3 + size_t(c)] = float(y < 10 ? sky[c] : colour);
            }
    const Vec3 a = haze_light(v, w, h);
    std::printf("haze_light_sky: A (%.7f, %.7f, %.7f)\n", a[0], a[1], a[2]);
    CHECK(std::abs(a[0] - 0.75) <= 1e-6 && std::abs(a[1] - 0.8) <= 1e-6 && std::abs(a[2] - 0.85) <= 1e-6);
}

void haze_light_ties() {
    std::vector<float> v(size_t(5) * 4 * 3);
    for (size_t i = 0; i < v.size(); i += 3) v[i] = 0.3f, v[i + 1] = 0.2f, v[i + 2] = 0;   // all one colour, a 0 channel
    const Vec3 a = haze_light(v, 5, 4);
    CHECK(a[0] == double(0.3f) && a[1] == double(0.2f) && a[2] == 1e-4);
    const float one[3] = {0.5f, -0.1f, 2};   // 1 x 1, a negative channel
    const Vec3 b = haze_light(one, 1, 1);
    CHECK(b[0] == 0.5 && b[1] == 1e-4 && b[2] == 2);
    CHECK(has(what_of<std::invalid_argument>([&] { haze_light(one, 2, 1); }), "haze_light"));
    CHECK(has(what_of<std::invalid_argument>([&] { haze_light(one, 0, 1); }), "haze_light"));
}

// ---- plan 19 task 2: the sharpening's CPU reference (P19-R4) ----
bool close(double a, double b, double rel = 1e-15) { return std::abs(a - b) <= rel * std::abs(b); }

void sharp_params() {
    const SharpParams p = sharpen_params(Sharpen{60, 1.5, 25, 50}, 2);
    std::printf("sharp_params: sigma %.17g amount %.17g tau %.17g theta %.17g inv_k %.17g\n", p.sigma, p.amount, p.tau, p.theta, p.inv_k);
    CHECK(close(p.sigma, 0.75) && close(p.amount, 0.6) && close(p.tau, 0.02) && close(p.theta, 0.025) && close(p.inv_k, 0.5));
    CHECK(close(sharpen_params(Sharpen{60, 1.5, 0, 50}, 1).tau, 0.005));
    CHECK(close(sharpen_params(Sharpen{60, 1.5, 100, 50}, 1).tau, 1.28));
    CHECK(sharpen_params(Sharpen{60, 1.5, 25, 0}, 1).theta == 0);
    std::vector<float> one(3, 0.5f);
    CHECK(has(what_of<std::invalid_argument>([&] { apply_sharpen_cpu(one, 2, 1, Sharpen{60, 1, 25, 0}, 1); }), "apply_sharpen_cpu"));
}

// w x h grey: x < w / 2 lo, else hi
std::vector<float> edge_picture(int w, int h, double lo, double hi) {
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (size_t i = 0; i < v.size(); ++i) v[i] = float(int(i / 3 % size_t(w)) < w / 2 ? lo : hi);
    return v;
}

std::vector<float> sharpened(std::vector<float> v, int w, int h, const Sharpen& s, double k = 1) {
    apply_sharpen_cpu(v, w, h, s, k);
    return v;
}

void sharp_cpu_flat() {
    const std::vector<float> in(64 * 48 * 3, 0.18f), out = sharpened(in, 64, 48, Sharpen{150, 1.0, 100, 0});
    double d = 0;
    for (size_t i = 0; i < in.size(); ++i) d = std::max(d, std::abs(double(out[i]) - in[i]) / in[i]);
    std::printf("sharp_cpu_flat: max rel %.3g (limit 1e-12)\n", d);
    CHECK(d <= 1e-12);
}

// The 128 x 32 edge (x = 64, 0.05 | 0.5): the bright side's overshoot o = (max - 0.5) / 0.5, the dark side's minimum and the
// overshoot's width (columns of row 16 above 0.5 * 1.001).
struct Overshoot {
    double o, dark_min;
    int width;
};
Overshoot overshoot(const Sharpen& s) {
    constexpr int w = 128, h = 32;
    const std::vector<float> out = sharpened(edge_picture(w, h, 0.05, 0.5), w, h, s);
    Overshoot r{0, 1, 0};
    double mx = 0;
    for (size_t i = 0; i < out.size(); ++i) {
        if (int(i / 3 % w) >= w / 2) mx = std::max(mx, double(out[i]));
        else r.dark_min = std::min(r.dark_min, double(out[i]));
    }
    r.o = (mx - 0.5) / 0.5;
    for (int x = w / 2; x < w; ++x) r.width += out[(size_t(16) * w + x) * 3] > 0.5 * 1.001;
    return r;
}

void sharp_cpu_overshoot() {
    const Overshoot a40 = overshoot({40, 1.0, 100, 0}), a80 = overshoot({80, 1.0, 100, 0}), a150 = overshoot({150, 1.0, 100, 0});
    const Overshoot r05 = overshoot({100, 0.5, 100, 0}), r15 = overshoot({100, 1.5, 100, 0}), r25 = overshoot({100, 2.5, 100, 0});
    const Overshoot d0 = overshoot({100, 1.0, 0, 0}), d100 = overshoot({100, 1.0, 100, 0});
    std::printf("sharp_cpu_overshoot: o at Amount 40 %.4g 80 %.4g 150 %.4g; width at Radius 0.5 %d 1.5 %d 2.5 %d; o at Detail 0 %.4g "
                "100 %.4g\n",
                a40.o, a80.o, a150.o, r05.width, r15.width, r25.width, d0.o, d100.o);
    CHECK(0 < a40.o && a40.o < a80.o && a80.o < a150.o);
    CHECK(r05.width <= r15.width && r15.width <= r25.width && r05.width < r25.width);
    CHECK(d0.o < d100.o);
    for (const Overshoot& r : {a40, a80, a150, r05, r15, r25, d0, d100}) CHECK(r.dark_min >= 0);
}

void sharp_cpu_mask() {
    constexpr int w = 128, h = 32;
    const std::vector<float> in = edge_picture(w, h, 0.05, 0.5), out = sharpened(in, w, h, Sharpen{100, 1.0, 25, 100});
    bool far_same = true, near_moved = true;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 3;
            const bool same = std::memcmp(&in[i], &out[i], 3 * sizeof(float)) == 0;
            if (std::abs(x - 63.5) > 6) far_same = far_same && same;
            if (x == 63 || x == 64) near_moved = near_moved && !same;
        }
    // a gentle wave without edges, sqrt domain 0.3 + 0.02 sin(2 pi x / 40): its blurred gradient (<= 0.0032 / px) is below
    // Masking 100's theta / 2 = 0.025, so Masking 100 leaves it and Masking 0 (m = 1) sharpens it
    std::vector<float> wave(size_t(w) * h * 3);
    for (size_t i = 0; i < wave.size(); ++i) {
        const double s = 0.3 + 0.02 * std::sin(2 * 3.141592653589793 * double(i / 3 % w) / 40);
        wave[i] = float(s * s);
    }
    const std::vector<float> m100 = sharpened(wave, w, h, Sharpen{100, 1.0, 25, 100}), m0 = sharpened(wave, w, h, Sharpen{100, 1.0, 25, 0});
    size_t moved0 = 0;
    for (size_t i = 0; i < wave.size(); ++i) moved0 += m0[i] != wave[i];
    const bool wave_same = std::memcmp(m100.data(), wave.data(), wave.size() * sizeof(float)) == 0;
    std::printf("sharp_cpu_mask: edge far bits same %d, next to it moved %d; wave Masking 100 same %d, Masking 0 moved %zu of %zu\n",
                int(far_same), int(near_moved), int(wave_same), moved0, wave.size());
    CHECK(far_same && near_moved && wave_same && moved0 > wave.size() / 2);
}

// a band x in [48, 80) of (0.4, 0.13, 0.07) on grey 0.05: the band's pixels keep their r : g : b. The output is float, so the
// ratios hold to its rounding (two roundings of 2^-24): the brief's 1e-12 cannot hold for float values (see the task report).
void sharp_cpu_colour() {
    constexpr int w = 128, h = 16;
    std::vector<float> in = edge_picture(w, h, 0.05, 0.05);
    for (int y = 0; y < h; ++y)
        for (int x = 48; x < 80; ++x) {
            float* p = &in[(size_t(y) * w + x) * 3];
            p[0] = 0.4f, p[1] = 0.13f, p[2] = 0.07f;
        }
    const std::vector<float> out = sharpened(in, w, h, Sharpen{150, 1.0, 100, 0});
    double d = 0, moved = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 48; x < 80; ++x) {
            const size_t i = (size_t(y) * w + x) * 3;
            for (size_t c = 1; c < 3; ++c) {
                const double r_in = double(in[i + c]) / in[i], r_out = double(out[i + c]) / out[i];
                d = std::max(d, std::abs(r_out - r_in) / r_in);
            }
            moved = std::max(moved, std::abs(double(out[i]) - in[i]) / in[i]);
        }
    constexpr double kLimit = 2.5e-7;   // 2 * 2^-24 and a little
    std::printf("sharp_cpu_colour: max rel ratio change %.3g (limit %.2g), the band moved by up to %.3g\n", d, kLimit, moved);
    CHECK(d <= kLimit && moved > 1e-2);
}

void sharp_cpu_negatives() {
    constexpr int w = 64, h = 16;
    std::vector<float> in = edge_picture(w, h, 0.05, 0.5);
    for (int i = 0; i < 12; ++i) {
        float* p = &in[(size_t(4 + i % 8) * w + 28 + i) * 3];
        if (i % 2) p[0] = p[1] = p[2] = -0.02f;
        else p[0] = -0.02f, p[1] = 0.1f, p[2] = 0.05f;
    }
    const std::vector<float> out = sharpened(in, w, h, Sharpen{150, 1.0, 100, 0});
    bool finite = true, sign = true;
    for (size_t i = 0; i < in.size(); i += 3) {
        const bool all_negative = in[i] < 0 && in[i + 1] < 0 && in[i + 2] < 0;   // Y < 0: as it was
        for (size_t c = i; c < i + 3; ++c) {
            finite = finite && std::isfinite(out[c]);
            sign = sign && (out[c] == in[c] || out[c] == 0 || (out[c] < 0) == (in[c] < 0));
            if (all_negative) sign = sign && out[c] == in[c];
        }
    }
    std::printf("sharp_cpu_negatives: finite %d, signs kept %d\n", int(finite), int(sign));
    CHECK(finite && sign);
}

// final review M2: a pixel just above kSharpYMin whose neighbours have a negative Y: the luma factor f = Y' / Y (x' = x f^2) is capped at 3
void sharp_cpu_gain_cap() {
    constexpr int w = 16, h = 16;
    std::vector<float> in(size_t(w) * h * 3, -0.02f);
    float* c = &in[(size_t(8) * w + 8) * 3];
    c[0] = 4e-4f, c[1] = -3.8e-4f, c[2] = 0;   // sqrt luma 1.7e-4 > kSharpYMin
    const std::vector<float> out = sharpened(in, w, h, Sharpen{150, 1.0, 25, 0});
    const double g = std::sqrt(out[(size_t(8) * w + 8) * 3] / 4e-4);   // x' = x f^2
    std::printf("sharp_cpu_gain_cap: gain %.6g (limit 3)\n", g);
    CHECK(g > 1 && g <= 3 * (1 + 1e-6));
}

// plan 20b task 4 (P20b-R11): Defringe's CPU reference, apply_defringe_cpu, on ACES made from Oklab (L, C, h)
struct Fringe {
    Mat3 to_lms;
    Vec3 luma;
    Vec3 aces(double L, double C, double h_deg) const {   // Oklab (L, C, h) -> the stage's ACES
        const double h = h_deg * std::numbers::pi / 180;
        const Vec3 lp = inverse(kOklabM2) * Vec3{L, C * std::cos(h), C * std::sin(h)};
        return inverse(to_lms) * Vec3{lp[0] * lp[0] * lp[0], lp[1] * lp[1] * lp[1], lp[2] * lp[2] * lp[2]};
    }
    double chroma(const float* x) const {   // Oklab C of an ACES pixel
        const Vec3 lms = to_lms * Vec3{x[0], x[1], x[2]};
        const Vec3 lab = kOklabM2 * Vec3{std::cbrt(lms[0]), std::cbrt(lms[1]), std::cbrt(lms[2])};
        return std::hypot(lab[1], lab[2]);
    }
    double y(const float* x) const { return luma[0] * x[0] + luma[1] * x[1] + luma[2] * x[2]; }
};

Fringe fringe(const Baked& b) { return {defringe_to_lms(b), Vec3{b.aces.rgb_to_xyz.m[1][0], b.aces.rgb_to_xyz.m[1][1], b.aces.rgb_to_xyz.m[1][2]}}; }

// 21 x (4 n) pixels: columns 0..9 white (1, 1, 1), column 10 a rim, 11..20 black; rim group i (rows 4i..4i+3) has the hue hues[i]
// (Oklab L 0.6, C 0.12)
constexpr int kRimW = 21;
std::vector<float> rims(const Fringe& f, const std::vector<double>& hues) {
    const int h = int(hues.size()) * 4;
    std::vector<float> v(size_t(kRimW) * h * 3, 0.0f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < kRimW; ++x) {
            const Vec3 a = x < 10 ? Vec3{1, 1, 1} : x == 10 ? f.aces(0.6, 0.12, hues[size_t(y / 4)]) : Vec3{0, 0, 0};
            for (int c = 0; c < 3; ++c) v[(size_t(y) * kRimW + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}
// rim group i's (row 4i + 1) chroma ratio after / before, and whether the whole group's rim pixels kept their bits
std::pair<double, bool> rim_change(const Fringe& f, const std::vector<float>& in, const std::vector<float>& out, int group) {
    const size_t k = (size_t(4 * group + 1) * kRimW + 10) * 3;
    bool same = true;
    for (int y = 4 * group; y < 4 * group + 4; ++y)
        same = same && std::memcmp(&in[(size_t(y) * kRimW + 10) * 3], &out[(size_t(y) * kRimW + 10) * 3], 12) == 0;
    return {f.chroma(&out[k]) / f.chroma(&in[k]), same};
}
std::vector<float> defringed(std::vector<float> v, int w, int h, const Defringe& d, const Fringe& f, int r = 2) {
    apply_defringe_cpu(v, w, h, d, r, f.to_lms, f.luma);
    return v;
}

// defringe_radius, the size check, nothing at amount 0
void defringe_basics(const Baked& b) {
    const Fringe f = fringe(b);
    CHECK(defringe_radius(1) == 2 && defringe_radius(2) == 1 && defringe_radius(4) == 1 && defringe_radius(0.5) == 4);
    std::vector<float> one(6);
    CHECK(has(what_of<std::invalid_argument>([&] { apply_defringe_cpu(one, 3, 1, Defringe{20, 30, 70, 0, 40, 60}, 2, f.to_lms, f.luma); }),
              "apply_defringe_cpu"));
    const std::vector<float> in = rims(f, {300, 150});
    const Defringe idle{0, 20, 90, 0, 10, 80};
    CHECK(defringed(in, kRimW, 8, idle, f) == in);
}

// luma_kept: a random picture (each pixel a colour in [0.2, 1]^3 times 2^U(-6, 0)), Purple 20 + Green 20: every pixel's Y within 1e-5
// (relative); some pixels changed
void luma_kept(const Baked& b) {
    const Fringe f = fringe(b);
    constexpr int w = 64, h = 64;
    std::vector<float> in(size_t(w) * h * 3);
    uint32_t s = 12345;
    const auto u = [&] { return (s = s * 1664525u + 1013904223u) / 4294967296.0; };
    for (size_t i = 0; i < in.size(); i += 3) {
        const double m = std::exp2(-6 * u());
        for (size_t c = 0; c < 3; ++c) in[i + c] = float((0.2 + 0.8 * u()) * m);
    }
    const std::vector<float> out = defringed(in, w, h, Defringe{20, 30, 70, 20, 40, 60}, f);
    double worst = 0;
    int changed = 0;
    for (size_t i = 0; i < in.size(); i += 3) {
        worst = std::max(worst, std::abs(f.y(&out[i]) - f.y(&in[i])) / std::abs(f.y(&in[i])));
        changed += std::memcmp(&in[i], &out[i], 12) != 0;
    }
    std::printf("luma_kept: Y max rel %.3g (limit 1e-5), %d of %d pixels changed\n", worst, changed, w * h);
    CHECK(worst <= 1e-5 && changed > 100);
}

// flat_kept: a flat purple plate (no edge) keeps its bits
void flat_kept(const Baked& b) {
    const Fringe f = fringe(b);
    const Vec3 p = f.aces(0.6, 0.12, 300);
    std::vector<float> in(size_t(32) * 32 * 3);
    for (size_t i = 0; i < in.size(); ++i) in[i] = float(p[i % 3]);
    const bool same = defringed(in, 32, 32, Defringe{20, 30, 70, 20, 40, 60}, f) == in;
    std::printf("flat_kept: same %d\n", int(same));
    CHECK(same);
}

// hue_band: white | rim | black, rims purple (h 300), orange (h 60), green (h 150). Purple 20: the purple rim's chroma below 0.1x, the
// orange and green rims their bits. Green 20 (40/60): only the green rim below 0.1x.
void hue_band(const Baked& b) {
    const Fringe f = fringe(b);
    const std::vector<float> in = rims(f, {300, 60, 150});
    const std::vector<float> p = defringed(in, kRimW, 12, Defringe{20, 30, 70, 0, 40, 60}, f),
                             g = defringed(in, kRimW, 12, Defringe{0, 30, 70, 20, 40, 60}, f);
    const double pp = rim_change(f, in, p, 0).first, gg = rim_change(f, in, g, 2).first;
    const bool po = rim_change(f, in, p, 1).second, pg = rim_change(f, in, p, 2).second, gp = rim_change(f, in, g, 0).second,
               go = rim_change(f, in, g, 1).second;
    std::printf("hue_band: Purple 20: purple %.3g orange same %d green same %d; Green 20: green %.3g purple same %d orange same %d\n", pp,
                int(po), int(pg), gg, int(gp), int(go));
    CHECK(pp < 0.1 && po && pg && gg < 0.1 && gp && go);
}

// grey_edge: a grey 0.9 | 0.5 rim | 0.02 edge with both amounts 20 moves no pixel by more than 1e-6 (relative)
void grey_edge(const Baked& b) {
    const Fringe f = fringe(b);
    std::vector<float> in(size_t(kRimW) * 8 * 3);
    for (size_t i = 0; i < in.size(); ++i) {
        const int x = int(i / 3 % kRimW);
        in[i] = x < 10 ? 0.9f : x == 10 ? 0.5f : 0.02f;
    }
    const std::vector<float> out = defringed(in, kRimW, 8, Defringe{20, 0, 100, 20, 0, 100}, f);
    double worst = 0;
    for (size_t i = 0; i < in.size(); ++i) worst = std::max(worst, std::abs(double(out[i]) - in[i]) / in[i]);
    std::printf("grey_edge: max rel %.3g (limit 1e-6)\n", worst);
    CHECK(worst <= 1e-6);
}

// hue_range: Purple 20 at 30/40 (274..292 deg): a rim at h 280 is pulled below 0.1x, one at h 330 keeps its bits (at 30/70 it is pulled)
void hue_range(const Baked& b) {
    const Fringe f = fringe(b);
    const std::vector<float> in = rims(f, {280, 330});
    const std::vector<float> n = defringed(in, kRimW, 8, Defringe{20, 30, 40, 0, 40, 60}, f),
                             wide = defringed(in, kRimW, 8, Defringe{20, 30, 70, 0, 40, 60}, f);
    const double r280 = rim_change(f, in, n, 0).first, w330 = rim_change(f, in, wide, 1).first;
    const bool s330 = rim_change(f, in, n, 1).second;
    std::printf("hue_range: 30/40: h 280 %.3g, h 330 same %d; 30/70: h 330 %.3g\n", r280, int(s330), w330);
    CHECK(r280 < 0.1 && s330 && w330 < 0.1);
}

// ---- plan 25b task 2 (P25b-R4, R5): the moire's CPU reference, apply_moire_cpu

Vec3 aces_luma(const Baked& b) { return {b.aces.rgb_to_xyz.m[1][0], b.aces.rgb_to_xyz.m[1][1], b.aces.rgb_to_xyz.m[1][2]}; }

// w x h with luma . x = y0 flat and the colour waving along x with `period` px: c_r = a cos, c_g = -a cos luma_r / luma_g, c_b = 0 (luma . c = 0)
std::vector<float> grating(int w, int h, double period, Vec3 luma, double y0 = 0.18, double a = 0.02) {
    std::vector<float> v(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double cs = a * std::cos(2 * std::numbers::pi * x / period);
            const double c[3] = {cs, -cs * luma[0] / luma[1], 0};
            for (int k = 0; k < 3; ++k) v[(size_t(y) * w + x) * 3 + k] = float(y0 + c[k]);
        }
    return v;
}
// sum over the rectangle [x0, x1) x [y0, y1) of |c|^2, c = x - (luma . x)(1, 1, 1)
double colour_energy(const std::vector<float>& v, int w, Vec3 luma, int x0, int x1, int y0, int y1) {
    double e = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const float* p = &v[(size_t(y) * w + x) * 3];
            const double Y = luma[0] * p[0] + luma[1] * p[1] + luma[2] * p[2];
            for (int k = 0; k < 3; ++k) e += (p[k] - Y) * (p[k] - Y);
        }
    return e;
}
std::vector<float> moired(std::vector<float> v, int w, int h, const std::vector<float>& weight, double sigma, Vec3 luma) {
    apply_moire_cpu(v, w, h, weight, sigma, luma);
    return v;
}

// moire_grating: 256 x 256, period 32 px along x (ruling: period 8 is gone at sigma 8 already, leaving only the IIR's floor to compare), w 1
// on the left half, 0 on the right. The colour energy left inside (3 sigma of moire 100 from every picture edge: the w boundary does not
// reach the left side, whose result is the blur of the whole c) after / before: moire 100 <= 0.01, moire 25 above that and < 1; the right
// half keeps its bits
void moire_grating(const Baked& b) {
    const Vec3 luma = aces_luma(b);
    constexpr int w = 256, h = 256;
    const std::vector<float> in = grating(w, h, 32, luma);
    std::vector<float> weight(size_t(w) * h, 0.0f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w / 2; ++x) weight[size_t(y) * w + x] = 1;
    const int m = int(std::ceil(3 * moire_sigma(100, 1)));   // 96
    const double e0 = colour_energy(in, w, luma, m, w / 2, m, h - m);
    double ratio[2];
    bool right_same[2];
    for (int i = 0; i < 2; ++i) {
        const std::vector<float> out = moired(in, w, h, weight, moire_sigma(i == 0 ? 100 : 25, 1), luma);
        ratio[i] = colour_energy(out, w, luma, m, w / 2, m, h - m) / e0;
        right_same[i] = true;
        for (int y = 0; y < h; ++y)
            right_same[i] = right_same[i] && std::memcmp(&in[(size_t(y) * w + w / 2) * 3], &out[(size_t(y) * w + w / 2) * 3], size_t(w / 2) * 12) == 0;
    }
    std::printf("moire_grating: inside x %d..%d y %d..%d; moire 100 (sigma %g) ratio %.3g (limit 0.01), moire 25 (sigma %g) ratio %.3g "
                "(above the first, below 1); right half same %d %d\n",
                m, w / 2 - 1, m, h - m - 1, moire_sigma(100, 1), ratio[0], moire_sigma(25, 1), ratio[1], int(right_same[0]), int(right_same[1]));
    CHECK(ratio[0] <= 0.01 && ratio[1] > ratio[0] && ratio[1] < 1 && right_same[0] && right_same[1]);
}

// moire_luma (Review Focus 5): red left, blue right (ACES linear, unequal luma), w 1 everywhere, sigma 8 (the IIR) and 2 (the FIR): every
// pixel's |delta(luma . x)| <= 1e-6 max Y, and the colours did move at the edge
void moire_luma(const Baked& b) {
    const Vec3 luma = aces_luma(b);
    constexpr int w = 64, h = 32;
    std::vector<float> in(size_t(w) * h * 3);
    for (size_t i = 0; i < in.size(); i += 3) {
        const bool left = int(i / 3 % w) < w / 2;
        const float c[3] = {left ? 0.6f : 0.08f, left ? 0.08f : 0.1f, left ? 0.05f : 0.6f};
        for (size_t k = 0; k < 3; ++k) in[i + k] = c[k];
    }
    const std::vector<float> ones(size_t(w) * h, 1.0f);
    const auto y_of = [&](const float* p) { return luma[0] * p[0] + luma[1] * p[1] + luma[2] * p[2]; };
    double ymax = 0;
    for (size_t i = 0; i < in.size(); i += 3) ymax = std::max(ymax, std::abs(y_of(&in[i])));
    bool ok = true;
    for (const double sigma : {8.0, 2.0}) {
        const std::vector<float> out = moired(in, w, h, ones, sigma, luma);
        double worst = 0;
        int changed = 0;
        for (size_t i = 0; i < in.size(); i += 3) {
            worst = std::max(worst, std::abs(y_of(&out[i]) - y_of(&in[i])));
            changed += std::memcmp(&in[i], &out[i], 12) != 0;
        }
        std::printf("moire_luma: sigma %g: max |dY| %.3g (limit %.3g = 1e-6 max Y), %d of %d pixels changed\n", sigma, worst, 1e-6 * ymax,
                    changed, w * h);
        ok = ok && worst <= 1e-6 * ymax && changed > (sigma > 4 ? w * h / 4 : h);   // sigma 2 (FIR) reaches only a few px past the edge
    }
    CHECK(ok);
}

// moire_scale (Review Focus 2): a 1024^2 grating (period 16 px) at k 1, sigma moire_sigma(60, 1), area-averaged to 256^2, against the
// same picture first averaged to 256^2 and done at k 4, sigma moire_sigma(60, 4): mean |delta| <= 0.005 [estimate]
void moire_scale(const Baked& b) {
    const Vec3 luma = aces_luma(b);
    constexpr int n = 1024, s = 256;
    const auto quarter = [&](const std::vector<float>& v) {   // 4 x 4 area average
        std::vector<float> o(size_t(s) * s * 3);
        for (int y = 0; y < s; ++y)
            for (int x = 0; x < s; ++x)
                for (int k = 0; k < 3; ++k) {
                    double sum = 0;
                    for (int j = 0; j < 4; ++j)
                        for (int i = 0; i < 4; ++i) sum += v[(size_t(4 * y + j) * n + size_t(4 * x + i)) * 3 + size_t(k)];
                    o[(size_t(y) * s + x) * 3 + size_t(k)] = float(sum / 16);
                }
        return o;
    };
    const std::vector<float> big = grating(n, n, 16, luma);
    const std::vector<float> full = quarter(moired(big, n, n, std::vector<float>(size_t(n) * n, 1.0f), moire_sigma(60, 1), luma));
    const std::vector<float> preview = moired(quarter(big), s, s, std::vector<float>(size_t(s) * s, 1.0f), moire_sigma(60, 4), luma);
    double sum = 0;
    for (size_t i = 0; i < full.size(); ++i) sum += std::abs(double(full[i]) - preview[i]);
    const double mean = sum / double(full.size());
    std::printf("moire_scale: sigma %g at k 1, %g at k 4; mean |delta| %.3g (limit 0.005)\n", moire_sigma(60, 1), moire_sigma(60, 4), mean);
    CHECK(mean <= 0.005);
}

// moire_skip: moire 0, or sigma below kMoireSigmaMin, keeps rgb's bits; moire_sigma's values; a bad size throws
void moire_skip(const Baked& b) {
    const Vec3 luma = aces_luma(b);
    constexpr int w = 32, h = 32;
    const std::vector<float> in = grating(w, h, 8, luma);
    const std::vector<float> ones(size_t(w) * h, 1.0f);
    const bool zero = moired(in, w, h, ones, moire_sigma(0, 1), luma) == in, below = moired(in, w, h, ones, kMoireSigmaMin * 0.99, luma) == in,
               at = moired(in, w, h, ones, kMoireSigmaMin, luma) != in;
    const bool sigmas = moire_sigma(0, 1) == 0 && moire_sigma(-5, 1) == 0 && moire_sigma(100, 1) == kMoireSigma &&
                        std::abs(moire_sigma(60, 4) - 4.8) < 1e-12 && std::abs(moire_sigma(25, 0.5) - 16) < 1e-12;
    std::vector<float> bad(10);
    const bool size_rgb = has(what_of<std::invalid_argument>([&] { apply_moire_cpu(bad, w, h, ones, 8, luma); }), "apply_moire_cpu");
    std::vector<float> rgb = in;
    const bool size_w = has(what_of<std::invalid_argument>([&] { apply_moire_cpu(rgb, w, h, std::span(ones).first(10), 8, luma); }), "apply_moire_cpu");
    std::printf("moire_skip: moire 0 same %d, sigma 0.495 same %d, sigma 0.5 changes %d, moire_sigma values %d, bad sizes throw %d %d\n", int(zero),
                int(below), int(at), int(sigmas), int(size_rgb), int(size_w));
    CHECK(zero && below && at && sigmas && size_rgb && size_w);
}

}  // namespace

int main() {
    numbers();
    identity();
    json();
    check_values();
    settings();
    sharpen_numbers_table();
    sharpen_effective();
    sharpen_json_roundtrip();
    sharpen_settings();
    const Baked b = load_baked(data_root());
    ap1_matrix(b);
    cal_identity(b);
    cal_grey(b);
    cal_hue_direction(b);
    cal_saturation(b);
    cal_tint(b);
    nr_params_values();
    haze_radius();
    haze_light_sky();
    haze_light_ties();
    sharp_params();
    sharp_cpu_flat();
    sharp_cpu_overshoot();
    sharp_cpu_mask();
    sharp_cpu_colour();
    sharp_cpu_negatives();
    sharp_cpu_gain_cap();
    defringe_basics(b);
    luma_kept(b);
    flat_kept(b);
    hue_band(b);
    grey_edge(b);
    hue_range(b);
    moire_grating(b);
    moire_luma(b);
    moire_scale(b);
    moire_skip(b);
    return check_result();
}
