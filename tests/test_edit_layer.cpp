// edit_layer (plan 12 task 1, P12-R2): the edit layer's model, its one number table, JSON and checks. CPU only.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "check.hpp"
#include "engine/blur.hpp"
#include "engine/edit_layer.hpp"
#include "engine/settings.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/settings_json.hpp"

using namespace otaru;
using Json = nlohmann::json;

namespace {

// what() of the exception of type E that fn throws; a marker otherwise.
template <class E>
std::string thrown(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const E& e) {
        return e.what();
    } catch (...) {
        return "<other exception>";
    }
    return "<no exception>";
}

// Every number off its default (a different value per key, inside its range), two points.
EditLayer everything_away() {
    EditLayer e;
    int i = 1;
    for (const EditNumber& n : edit_numbers()) {
        const double v = n.min + (n.max - n.min) * (0.1 + 0.8 * ((i++ * 37) % 100) / 100.0);
        *edit_number(e, n.key) = v == n.def ? n.def + 1 : v;
    }
    e.points.push_back({{0.8, 0.4, 0.1}, 10, -20, 30, 40, 50, 60});
    e.points.push_back({{0.1, 0.2, 0.3}, -100, 100, 0, 0, 100, 25});
    return e;
}

void test_defaults() {
    const EditLayer e;
    CHECK(e.identity());
    CHECK_EQ(e.blending, 50.0);
    CHECK_EQ(e.balance, 0.0);
    size_t n = 0;
    for (const EditNumber& t : edit_numbers()) {
        const double* v = edit_number(e, t.key);
        CHECK(v != nullptr);
        if (v) CHECK_EQ(*v, t.def);
        CHECK(t.min <= t.def && t.def <= t.max);
        ++n;
    }
    CHECK_EQ(n, size_t(10 + 24 + 12 + 2));
    CHECK(edit_number(e, "no_such_key") == nullptr);
    CHECK(edit_number(e, "points") == nullptr);
    EditLayer m;
    *edit_number(m, "hsl_aqua_luminance") = 7;
    CHECK_EQ(m.hsl[4].luminance, 7.0);
    *edit_number(m, "grade_midtones_saturation") = 0.5;
    CHECK_EQ(m.grade_midtones.saturation, 0.5);
}

void test_identity_parts() {
    EditLayer e;
    e.contrast = 1;
    CHECK(!e.basic_identity() && !e.pointwise_identity() && e.detail_identity() && !e.identity());
    e = {};
    e.texture = 1;
    CHECK(!e.detail_identity() && e.pointwise_identity() && !e.identity());
    e = {};
    e.grade_shadows.hue = 200;
    CHECK(e.grading_identity() && e.identity());
    e.grade_shadows.saturation = 0.1;
    CHECK(!e.grading_identity() && !e.pointwise_identity());
    e = {};
    e.blending = 80;
    e.balance = -30;
    CHECK(e.identity());
    e = {};
    e.hsl[3].hue = 5;
    CHECK(!e.hsl_identity() && !e.identity());
    e = {};
    e.points.push_back({});
    CHECK(!e.points_identity() && !e.identity());
}

void test_json_roundtrip() {
    const EditLayer e = everything_away();
    const Json j = edit_layer_json(e);
    CHECK(edit_layer_from(j, "t") == e);
    CHECK(edit_layer_from(Json::parse(j.dump()), "t") == e);   // through text too
    CHECK_EQ(j.size(), size_t(49));
    CHECK(j.at("points").size() == 2 && j.at("points")[0].at("rgb").size() == 3);
    CHECK(edit_layer_from(edit_layer_json(EditLayer{}), "t") == EditLayer{});
}

void test_json_refuses() {
    const Json good = edit_layer_json(everything_away());
    const auto err = [&](const std::function<void(Json&)>& change) {
        Json j = good;
        change(j);
        return thrown<std::runtime_error>([&] { edit_layer_from(j, "where"); });
    };
    const auto starts = [](const std::string& s, const std::string& with) { return s.find(with) != std::string::npos; };
    CHECK(starts(err([](Json& j) { j.erase("contrast"); }), "where: edit: no \"contrast\""));
    CHECK(starts(err([](Json& j) { j.erase("points"); }), "no \"points\""));
    CHECK(starts(err([](Json& j) { j["flim"] = 1; }), "unknown key \"flim\""));
    CHECK(starts(err([](Json& j) { j["contrast"] = "x"; }), "contrast: not a number"));
    CHECK(starts(err([](Json& j) { j["contrast"] = 51; }), "edit.contrast"));
    CHECK(starts(err([](Json& j) { j["hsl_red_hue"] = std::numeric_limits<double>::quiet_NaN(); }), "edit.hsl_red_hue"));
    CHECK(starts(err([](Json& j) { j["points"] = 3; }), "points: not a list"));
    CHECK(starts(err([&](Json& j) { j["points"] = Json::array(); for (int i = 0; i < 9; ++i) j["points"].push_back(good.at("points")[0]); }), "points: more than 8"));
    CHECK(starts(err([](Json& j) { j["points"][0].erase("rgb"); }), "points[0]: no \"rgb\""));
    CHECK(starts(err([](Json& j) { j["points"][1]["extra"] = 1; }), "points[1]: unknown key"));
    CHECK(starts(err([](Json& j) { j["points"][0]["rgb"] = Json::array({0.1, 0.2}); }), "points[0].rgb"));
    CHECK(starts(err([](Json& j) { j["points"][0]["rgb"] = Json::array({0.1, 0.2, 1.5}); }), "edit.points[0].rgb"));
    CHECK(starts(err([](Json& j) { j["points"][0]["hue_range"] = 101; }), "edit.points[0].hue_range"));
    CHECK(starts(err([](Json& j) { j["points"][0]["hue"] = "x"; }), "points[0].hue: not a number"));
    // eight points are fine
    Json eight = good;
    eight["points"] = Json::array();
    for (int i = 0; i < 8; ++i) eight["points"].push_back(good.at("points")[0]);
    CHECK_EQ(edit_layer_from(eight, "t").points.size(), size_t(8));
}

void test_check_ranges() {
    for (const EditNumber& n : edit_numbers()) {
        const double eps = (n.max - n.min) * 1e-6;
        for (const double inside : {n.min, n.max, n.min + eps, n.max - eps}) {
            EditLayer e;
            *edit_number(e, n.key) = inside;
            CHECK_EQ(thrown<std::invalid_argument>([&] { check_edit_layer(e, "edit"); }), "<no exception>");
        }
        for (const double outside : {n.min - eps, n.max + eps, std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::infinity()}) {
            EditLayer e;
            *edit_number(e, n.key) = outside;
            const std::string w = thrown<std::invalid_argument>([&] { check_edit_layer(e, "edit"); });
            CHECK(w.rfind("edit." + std::string(n.key) + ": ", 0) == 0);
        }
    }
    EditLayer e;
    e.points.assign(9, PointColor{});
    CHECK(thrown<std::invalid_argument>([&] { check_edit_layer(e, "edit"); }).rfind("edit.points", 0) == 0);
    e.points.assign(1, PointColor{});
    e.points[0].rgb[1] = -0.01;
    CHECK(thrown<std::invalid_argument>([&] { check_edit_layer(e, "edit"); }).rfind("edit.points[0].rgb", 0) == 0);
}

void test_settings_json() {
    RenderSettings s;
    const Json j = render_settings_json(s);
    CHECK(j.contains("edit"));
    for (const EditNumber& n : edit_numbers()) CHECK(j.at("edit").contains(std::string(n.key)));
    CHECK(render_settings_from(j, "t") == s);
    s.edit = everything_away();
    const Json j2 = render_settings_json(s);
    CHECK(render_settings_from(Json::parse(j2.dump()), "t") == s);
    // a settings object without "edit" reads it as the default; a bad "edit" names it
    Json no_edit = j2;
    no_edit.erase("edit");
    CHECK(render_settings_from(no_edit, "t").edit == EditLayer{});
    Json bad = j2;
    bad["edit"]["contrast"] = 99;
    CHECK(thrown<std::runtime_error>([&] { render_settings_from(bad, "t"); }).find("edit.contrast") != std::string::npos);
}

// plan 12 task 2 (P12-R3, P12-R4): the CPU reference of the pointwise pass, in double.
const double kSpaces[] = {0.4614, 0.4585, 0.3857};

void test_mid_grey() {
    CHECK_NEAR(edit_mid_grey(TransferFunction::sRGB), 0.4614, 5e-5);
    CHECK_NEAR(edit_mid_grey(TransferFunction::AdobeRGB), 0.4585, 5e-5);
    CHECK_NEAR(edit_mid_grey(TransferFunction::ProPhotoRGB), 0.3857, 5e-5);
}

// the mid grey of each output space for the tests below
double space(size_t i) { return kSpaces[i]; }

void test_contrast_pivot_per_space() {
    for (size_t i = 0; i < 3; ++i) {
        const double m = space(i);
        EditLayer e;
        e.contrast = 40;
        const Vec3 o = apply_edit_pointwise({m, m, m}, e, m);
        for (const double v : o) CHECK(std::abs(v - m) <= 1e-12);
        const Vec3 up = apply_edit_pointwise({m + 0.1, m, m - 0.1}, e, m);   // away from the pivot on either side
        CHECK(up[0] > m + 0.1 && up[2] < m - 0.1);
    }
}

void test_brightness_gamma() {
    EditLayer e;
    e.brightness = 25;
    const Vec3 o = apply_edit_pointwise({0.5, 0.5, 0.5}, e, 0.4614);
    for (const double v : o) CHECK(std::abs(v - std::pow(0.5, 1 / 1.2)) <= 1e-12);
}

void test_whites_blacks() {
    EditLayer e;
    e.whites = 50;
    const Vec3 half = apply_edit_pointwise({0.5, 0.5, 0.5}, e, 0.4614);
    CHECK_EQ(half[0], 1.0);   // 0.5 / 0.5 = 1
    CHECK_NEAR(apply_edit_pointwise({0.25, 0.25, 0.25}, e, 0.4614)[0], 0.5, 1e-12);
    e = {};
    e.blacks = 50;
    CHECK_NEAR(apply_edit_pointwise({0, 0, 0}, e, 0.4614)[0], 0.5 / 1.5, 1e-12);
}

void test_highlights_shadows() {
    EditLayer e;
    e.shadows = 100;
    CHECK(apply_edit_pointwise({0.1, 0.1, 0.1}, e, 0.4614)[0] > 0.1);
    const Vec3 white = apply_edit_pointwise({1, 1, 1}, e, 0.4614);
    CHECK_EQ(white[0], 1.0);
    e = {};
    e.highlights = -100;
    CHECK(apply_edit_pointwise({0.9, 0.9, 0.9}, e, 0.4614)[0] < 0.9);
    const Vec3 black = apply_edit_pointwise({0, 0, 0}, e, 0.4614);
    CHECK_EQ(black[0], 0.0);
}

void test_saturation_vibrance() {
    EditLayer e;
    e.saturation = -100;
    for (const Vec3 c : {Vec3{0.8, 0.3, 0.1}, Vec3{0.1, 0.9, 0.4}, Vec3{0.02, 0.01, 0.9}}) {
        const Vec3 o = apply_edit_pointwise(c, e, 0.4614);
        CHECK(std::abs(o[0] - o[1]) <= 1e-6 && std::abs(o[1] - o[2]) <= 1e-6);
    }
    e = {};
    e.vibrance = 100;
    for (const double g : {0.0, 0.1, 0.3333333333333333, 0.5, 0.7, 1.0}) {   // greys bit for bit
        const Vec3 o = apply_edit_pointwise({g, g, g}, e, 0.4614);
        CHECK(std::memcmp(o.data(), Vec3{g, g, g}.data(), sizeof(Vec3)) == 0);
    }
    // a muted colour gains more than a saturated one (vibrance spares what is saturated)
    const auto chroma = [](const Vec3& c) { return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}); };
    const Vec3 muted{0.5, 0.45, 0.4}, vivid{0.9, 0.2, 0.1};
    CHECK(chroma(apply_edit_pointwise(muted, e, 0.4614)) / chroma(muted) >
          chroma(apply_edit_pointwise(vivid, e, 0.4614)) / chroma(vivid));
}

void test_extreme() {
    EditLayer e;
    e.contrast = 50;
    e.whites = 50;
    e.highlights = 100;
    e.saturation = 100;
    e.vibrance = 100;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const Vec3 c : {Vec3{0, 0, 0}, Vec3{1, 1, 1}, Vec3{0.99, 0.2, 0.01}, Vec3{0.95, 0.95, 0.9}, Vec3{-0.2, 0.5, 1.4},
                         Vec3{nan, 0.5, 0.5}}) {
        const Vec3 o = apply_edit_pointwise(c, e, 0.4614);
        for (const double v : o) CHECK(std::isfinite(v) && v >= 0 && v <= 1);
    }
}

constexpr double kMid = 0.4614;
constexpr double kPi = 3.14159265358979323846;

double luma_of(const Vec3& c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
bool same_bits(const Vec3& a, const Vec3& b) { return std::memcmp(a.data(), b.data(), sizeof(Vec3)) == 0; }
double hue_of(const Vec3& c) {   // degrees 0..360, red 0, green 120, blue 240
    const double l = luma_of(c);
    const double x = (c[0] - l) - 0.5 * ((c[1] - l) + (c[2] - l)), y = 0.8660254037844386 * (c[1] - c[2]);
    double h = std::atan2(y, x) * 180 / kPi;
    return h < 0 ? h + 360 : h;
}
double chroma_of(const Vec3& c) {
    const double l = luma_of(c);
    const double x = (c[0] - l) - 0.5 * ((c[1] - l) + (c[2] - l)), y = 0.8660254037844386 * (c[1] - c[2]);
    return std::hypot(x, y);
}
// The pixel of luma l, chroma ch and hue h degrees (Layer2Kernel.swift l2FromChroma).
Vec3 pixel_at(double l, double ch, double h) {
    const double px = ch * std::cos(h * kPi / 180), py = ch * std::sin(h * kPi / 180);
    const double q = py / 0.8660254037844386, s = -2.0 * 0.2126 * px - (0.7152 - 0.0722) * q;
    return {l + px + 0.5 * s, l + 0.5 * (s + q), l + 0.5 * (s - q)};
}
double smooth01(double t) { return t * t * (3 - 2 * t); }

void test_hsl_one_color() {
    EditLayer e;
    e.hsl[0].saturation = -100;   // red
    const Vec3 green{0, 1, 0};
    CHECK(same_bits(apply_edit_pointwise(green, e, kMid), green));
    for (const double g : {0.0, 0.1, 0.3333333333333333, 0.5, 0.9, 1.0}) {
        const Vec3 grey{g, g, g};
        CHECK(same_bits(apply_edit_pointwise(grey, e, kMid), grey));
    }
    const Vec3 red{0.9, 0.2, 0.2};
    CHECK(chroma_of(apply_edit_pointwise(red, e, kMid)) < 1e-12);   // a pure red band, scale 0
}

void test_hsl_hue_turn() {
    EditLayer e;
    e.hsl[0].hue = 100;
    const Vec3 in = pixel_at(0.4, 0.2, 0);
    const Vec3 out = apply_edit_pointwise(in, e, kMid);
    CHECK_NEAR(hue_of(out), 30.0, 1e-6);
    CHECK_NEAR(chroma_of(out), chroma_of(in), 1e-6);
    CHECK_NEAR(luma_of(out), luma_of(in), 1e-12);
}

void test_hsl_gray_bit() {
    EditLayer e;
    for (size_t i = 0; i < 8; ++i) e.hsl[i] = {double(10 * i) - 30, 60 - double(15 * i), double(7 * i) - 20};
    for (const double g : {0.0, 0.1, 0.3333333333333333, 0.5, 0.7, 1.0}) {
        const Vec3 grey{g, g, g};
        CHECK(same_bits(apply_edit_pointwise(grey, e, kMid), grey));
    }
}

void test_hsl_between() {
    EditLayer e;
    e.hsl[0] = {40, 20, -30};   // red
    e.hsl[1] = {-60, 50, 70};   // orange
    const double l = 0.45, ch = 0.15;
    const Vec3 in = pixel_at(l, ch, 15);
    const Vec3 out = apply_edit_pointwise(in, e, kMid);
    // l2Hsl by hand: t = smoothstep(15 / 30) = 0.5 between red (0 degrees) and orange (30)
    const double t = smooth01(0.5);
    const double turn = (40 + (-60 - 40) * t) * 30 * kPi / 180 / 100;
    const double scale = std::max(1 + (0.20 + (0.50 - 0.20) * t), 0.0);
    const double lift = -0.30 + (0.70 + 0.30) * t;
    const double ch_in = chroma_of(in);
    const double sm = smooth01(std::clamp(ch_in / 0.2, 0.0, 1.0));
    const Vec3 want_unlifted = pixel_at(luma_of(in), ch_in * scale, 15 + turn * 180 / kPi);
    for (size_t i = 0; i < 3; ++i) CHECK_NEAR(out[i], want_unlifted[i] * (1 + 0.5 * lift * sm), 1e-12);
}

void test_grade_shadow_only() {
    EditLayer e;
    e.grade_shadows = {30, 1, 0};
    const Vec3 white{1, 1, 1};
    CHECK(same_bits(apply_edit_pointwise(white, e, kMid), white));
    const Vec3 black = apply_edit_pointwise({0, 0, 0}, e, kMid);   // + 0.25 (cos 30, cos(30 - 120), cos(30 + 120)), then [0, 1]
    CHECK_NEAR(black[0], 0.25 * std::cos(30 * kPi / 180), 1e-12);
    CHECK_NEAR(black[1], std::max(0.25 * std::cos(-90 * kPi / 180), 0.0), 1e-12);
    CHECK_EQ(black[2], 0.0);   // 0.25 cos 150 < 0
}

void test_grade_default_equals_spektralab() {
    for (const double ls : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        const auto w = grade_weights(ls, 50);
        const double wS = (1 - ls) * (1 - ls), wH = ls * ls;
        CHECK_NEAR(w[0], wS, 1e-12);
        CHECK_NEAR(w[2], wH, 1e-12);
        CHECK_NEAR(w[1], std::max(1 - wS - wH, 0.0), 1e-12);
    }
}

void test_blending_monotone() {
    double prev = -1;
    for (const double b : {0.0, 25.0, 50.0, 75.0, 100.0}) {
        const auto w = grade_weights(0.5, b);
        CHECK(w[0] + w[2] > prev);
        prev = w[0] + w[2];
    }
    CHECK(balance_pivot(kMid, 100) < kMid);
    CHECK(balance_pivot(kMid, -100) > kMid);
    CHECK_EQ(balance_pivot(kMid, 0), kMid);
    // balance moves the tone position of a pixel at mid grey off 0.5: + raises wH and lowers wS, - the reverse
    const auto ls_at = [](double l, double p) { return l <= p ? 0.5 * l / p : 0.5 + 0.5 * (l - p) / (1 - p); };
    const auto w0 = grade_weights(ls_at(kMid, balance_pivot(kMid, 0)), 50);
    const auto wp = grade_weights(ls_at(kMid, balance_pivot(kMid, 100)), 50);
    const auto wm = grade_weights(ls_at(kMid, balance_pivot(kMid, -100)), 50);
    CHECK(wp[2] > w0[2] && wp[0] < w0[0]);
    CHECK(wm[2] < w0[2] && wm[0] > w0[0]);
    // and end to end: a mid grey pixel under the highlights wheel gains more at balance +100, less at -100
    EditLayer e;
    e.grade_highlights = {0, 1, 0};
    const Vec3 g{kMid, kMid, kMid};
    const double gain0 = apply_edit_pointwise(g, e, kMid)[0];
    e.balance = 100;
    const double gainp = apply_edit_pointwise(g, e, kMid)[0];
    e.balance = -100;
    const double gainm = apply_edit_pointwise(g, e, kMid)[0];
    CHECK(gainp > gain0 && gain0 > gainm);
}

void test_hue_only_identity() {
    EditLayer e;
    e.grade_midtones = {200, 0, 0};
    e.blending = 80;
    e.balance = 30;
    CHECK(e.grading_identity());
    for (const Vec3 c : {Vec3{0, 0, 0}, Vec3{1, 1, 1}, Vec3{0.3, 0.6, 0.1}, Vec3{0.9, 0.2, 0.5}})
        CHECK(same_bits(apply_edit_pointwise(c, e, kMid), c));
}

void test_extreme_hsl_grade() {
    for (const double sign : {-1.0, 1.0}) {
        EditLayer e;
        for (HslBand& b : e.hsl) b = {100 * sign, 100 * sign, 100 * sign};
        for (GradeWheel* w : {&e.grade_global, &e.grade_shadows, &e.grade_midtones, &e.grade_highlights}) *w = {70, 1, sign};
        const double nan = std::numeric_limits<double>::quiet_NaN();
        for (const Vec3 c : {Vec3{0, 0, 0}, Vec3{1, 1, 1}, Vec3{0.99, 0.2, 0.01}, Vec3{0.02, 0.01, 0.9}, Vec3{0.5, 0.5, 0.5},
                             Vec3{-0.2, 0.5, 1.4}, Vec3{nan, 0.5, 0.5}}) {
            const Vec3 o = apply_edit_pointwise(c, e, kMid);
            for (const double v : o) CHECK(std::isfinite(v) && v >= 0 && v <= 1);
        }
    }
}

void test_uniforms_hsl_grade() {
    EditLayer e;
    e.hsl[2] = {50, -20, 80};
    e.grade_shadows = {30, 1, 0.4};
    e.blending = 30;
    e.balance = -40;
    const EditUniforms u = make_edit_uniforms(e, kMid);
    CHECK_EQ(u.hsl_active, 1.0f);
    CHECK_EQ(u.grade_active, 1.0f);
    CHECK_EQ(u.hsl_hue[2], float(50 * 30 * kPi / 180 / 100));
    CHECK_EQ(u.hsl_sat[2], -0.2f);
    CHECK_EQ(u.hsl_lum[2], 0.8f);
    CHECK_EQ(u.wheel[4], float(0.25 * std::cos(30 * kPi / 180)));   // shadows' red offset
    CHECK_EQ(u.wheel[7], 0.1f);                                     // 0.25 * luminance
    CHECK_EQ(u.blend_exp, float(std::exp2((150 - 30) / 100.0)));
    CHECK_EQ(u.balance_pivot, float(balance_pivot(kMid, -40)));
    const EditUniforms z = make_edit_uniforms(EditLayer{}, kMid);
    CHECK(z.hsl_active == 0 && z.grade_active == 0);
}

void test_uniforms() {
    EditLayer e;
    e.contrast = 20;
    e.brightness = -10;
    e.highlights = 30;
    e.shadows = -40;
    e.whites = 50;
    e.blacks = 25;
    e.saturation = -50;
    e.vibrance = 60;
    const EditUniforms u = make_edit_uniforms(e, 0.4614);
    CHECK_EQ(u.contrast, 0.2f);
    CHECK_EQ(u.brightness, -0.1f);
    CHECK_EQ(u.highlights, 0.3f);
    CHECK_EQ(u.shadows, -0.4f);
    CHECK_EQ(u.white_point, 0.5f);
    CHECK_EQ(u.black_point, -0.25f);   // -blacks / 100
    CHECK_EQ(u.saturation, 0.5f);
    CHECK_EQ(u.vibrance, 0.6f);
    CHECK_EQ(u.mid_grey, 0.4614f);
    CHECK_EQ(sizeof(EditUniforms), size_t(152 * 4));
    const EditUniforms z = make_edit_uniforms(EditLayer{}, 0.5);
    CHECK(z.contrast == 0 && z.black_point == 0 && z.saturation == 1 && z.hsl_active == 0 && z.point_count == 0);
}

// ---- Texture and Clarity (plan 12 task 4, P12-R6) ----
using Image = std::vector<float>;

Image grey_image(int w, int h, const std::function<double(int, int)>& f) {
    Image v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(f(x, y));
    return v;
}
Image detail(Image v, int w, int h, const EditLayer& e) {
    apply_edit_detail_cpu(v, w, h, e);
    return v;
}
double max_diff(const Image& a, const Image& b) {
    double m = 0;
    for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::abs(double(a[i]) - double(b[i])));
    return m;
}
int reflect(int i, int n) {   // blur_fir.comp: half-sample symmetric
    const int j = (i < 0 ? -i - 1 : i) % (2 * n);
    return j < n ? j : 2 * n - 1 - j;
}

void test_detail_sigmas() {
    CHECK_NEAR(texture_sigma(6000, 4000), 9.0, 1e-12);
    CHECK_NEAR(clarity_sigma(4000, 6000), 72.0, 1e-12);
    CHECK_EQ(texture_sigma(400, 300), 1.0);   // 0.6 px: the 1 px floor
    CHECK_EQ(clarity_sigma(64, 48), 1.0);
}

// flat_unchanged: a constant picture, texture +100 and clarity +100 -> bit-identical (d = 0)
void test_flat_unchanged() {
    Image in(32 * 24 * 3);
    for (size_t i = 0; i < in.size(); i += 3) in[i] = 0.4f, in[i + 1] = 0.55f, in[i + 2] = 0.3f;
    EditLayer e;
    e.texture = 100;
    e.clarity = 100;
    const Image out = detail(in, 32, 24, e);
    CHECK(std::memcmp(out.data(), in.data(), in.size() * sizeof(float)) == 0);
}

// step_edge_gain: 0.3 | 0.6, texture +100: just right of the edge rises, just left falls, far pixels unchanged; -100 flips
void test_step_edge_gain() {
    const int w = 64, h = 16;
    const Image in = grey_image(w, h, [](int x, int) { return x < 32 ? 0.3 : 0.6; });
    for (const double sign : {1.0, -1.0}) {
        EditLayer e;
        e.texture = 100 * sign;
        const Image out = detail(in, w, h, e);
        const auto at = [&](int x) { return double(out[(size_t(8) * w + x) * 3 + 1]); };
        std::printf("step_edge_gain %+.0f: left %+.4f right %+.4f\n", 100 * sign, at(31) - 0.3, at(32) - 0.6);
        CHECK(sign * (at(32) - 0.6) > 1e-3);
        CHECK(sign * (at(31) - 0.3) < -1e-3);
        double far = 0;   // sigma 1 px, radius 3: the edge reaches x = 29 .. 34
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (x < 27 || x > 36)
                    for (int c = 0; c < 3; ++c) {
                        const size_t i = (size_t(y) * w + x) * 3 + c;
                        far = std::max(far, std::abs(double(out[i]) - in[i]));
                    }
        CHECK(far <= 1e-6);
    }
}

// negative_blurs: texture -100 on a one-pixel grey checker -> the Gaussian-blurred input (a direct 2-D sum here)
void test_negative_blurs() {
    const int w = 16, h = 12;
    const Image in = grey_image(w, h, [](int x, int y) { return (x + y) % 2 ? 0.7 : 0.2; });
    EditLayer e;
    e.texture = -100;
    const Image out = detail(in, w, h, e);
    const std::vector<double> k = fir_kernel(texture_sigma(w, h));
    const int r = int(k.size() / 2);
    double worst = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double s = 0;
            for (int i = -r; i <= r; ++i)
                for (int j = -r; j <= r; ++j)
                    s += k[size_t(i + r)] * k[size_t(j + r)] * in[(size_t(reflect(y + i, h)) * w + reflect(x + j, w)) * 3];
            for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(out[(size_t(y) * w + x) * 3 + c] - s));
        }
    std::printf("negative_blurs: max |d| %.3g (limit 2e-6)\n", worst);
    CHECK(worst <= 2e-6);
}

// clarity_midtone: an edge in the shadows (0.05 | 0.10) moves much less than the same edge in the midtones (0.45 | 0.50)
void test_clarity_midtone() {
    const auto change = [](double lo, double hi) {
        const Image in = grey_image(64, 16, [&](int x, int) { return x < 32 ? lo : hi; });
        EditLayer e;
        e.clarity = 100;
        return max_diff(detail(in, 64, 16, e), in);
    };
    const double shadow = change(0.05, 0.10), mid = change(0.45, 0.50);
    std::printf("clarity_midtone: shadow %.4g, midtone %.4g, ratio %.3f (w = 4Y(1-Y): 0.36 / 1.00)\n", shadow, mid,
                shadow / mid);
    CHECK(mid > 1e-3);
    CHECK(shadow < 0.4 * mid);
}

// size_invariant: 512x341 and its 4x (nearest) upsample, clarity +60; the large result box-averaged back differs <= 0.01
void test_size_invariant() {
    const int w = 512, h = 341, f = 4, W = w * f, H = h * f;
    const auto value = [](int x, int y, int c) {   // shapes ~40 px across, a ramp and some colour
        const double u = (x + 0.5) / 512, v = (y + 0.5) / 341;
        const double b = 0.15 + 0.35 * u + (std::sin(2 * kPi * 6 * u) * std::sin(2 * kPi * 4 * v) > 0 ? 0.3 : 0.0);
        return c == 0 ? b : c == 1 ? 0.9 * b : 0.7 * b + 0.1;
    };
    Image small(size_t(w) * h * 3), large(size_t(W) * H * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) small[(size_t(y) * w + x) * 3 + c] = float(value(x, y, c));
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c) large[(size_t(y) * W + x) * 3 + c] = small[(size_t(y / f) * w + x / f) * 3 + c];
    EditLayer e;
    e.clarity = 60;
    const Image so = detail(small, w, h, e), lo = detail(large, W, H, e);
    double sum = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) {
                double a = 0;
                for (int j = 0; j < f; ++j)
                    for (int i = 0; i < f; ++i) a += lo[(size_t(y * f + j) * W + x * f + i) * 3 + c];
                sum += std::abs(a / (f * f) - so[(size_t(y) * w + x) * 3 + c]);
            }
    const double mean = sum / double(small.size()), moved = max_diff(so, small);
    std::printf("size_invariant: mean |d| %.4g (limit 0.01); clarity moved the small picture by up to %.4g\n", mean, moved);
    CHECK(moved > 1e-2);
    CHECK(mean <= 0.01);
}

// tiny_sizes (CPU): no crash, channels in [0, 1]; below 8 px on the long side nothing changes
void test_tiny_sizes_cpu() {
    const std::pair<int, int> sizes[] = {{1, 1}, {2, 1}, {1, 7}, {7, 1}, {8, 1}, {3, 400}};
    for (const auto& [w, h] : sizes) {
        const Image in = grey_image(w, h, [&](int x, int y) { return 0.1 + 0.8 * ((x * 7 + y * 3) % 5) / 4.0; });
        EditLayer e;
        e.texture = 100;
        e.clarity = 100;
        const Image out = detail(in, w, h, e);
        CHECK(std::all_of(out.begin(), out.end(), [](float v) { return std::isfinite(v) && v >= 0 && v <= 1; }));
        if (std::max(w, h) < 8) CHECK(std::memcmp(out.data(), in.data(), in.size() * sizeof(float)) == 0);
        else CHECK(max_diff(out, in) > 1e-3);
    }
    Image wrong(5);
    const std::string why = thrown<std::invalid_argument>([&] { apply_edit_detail_cpu(wrong, 2, 1, EditLayer{}); });
    CHECK(why != "<no exception>" && why != "<other exception>");
}

}  // namespace

// ---- Point Color (plan 12 task 5, P12-R7) ----
// A pick at luma 0.45, chroma 0.15, hue 0 (red); the ranges at 50 give half-widths of 15 degrees, 0.15 of the chroma and 0.15 of luma.
const PointColor kRedPick{pixel_at(0.45, 0.15, 0), 0, 0, 0, 50, 50, 50};
// that colour moved by dh degrees of hue, to chroma_ratio times its chroma, and dl of luma
Vec3 moved_from_pick(double dh, double chroma_ratio, double dl) { return pixel_at(0.45 + dl, 0.15 * chroma_ratio, dh); }

void test_weight_picked_is_one() {
    for (const Vec3 rgb : {Vec3{0.8, 0.3, 0.2}, Vec3{0.2, 0.7, 0.3}, Vec3{0.1, 0.2, 0.9}, Vec3{0.9, 0.85, 0.2}}) {
        for (const double range : {0.0, 10.0, 50.0, 100.0}) {
            PointColor p;
            p.rgb = rgb;
            p.hue_range = p.saturation_range = p.luminance_range = range;
            CHECK_NEAR(point_weight(p, rgb), 1.0, 1e-12);
        }
    }
    for (const double g : {0.0, 0.3, 0.7, 1.0}) {   // greys have no hue
        CHECK_EQ(point_weight(kRedPick, Vec3{g, g, g}), 0.0);
        PointColor gp = kRedPick;
        gp.rgb = {g, g, g};
        CHECK_EQ(point_weight(gp, kRedPick.rgb), 0.0);   // a grey pick covers nothing
    }
}

void test_weight_axes() {
    // inside a: 1; outside 2a: 0; between: falling, smoothstep's middle at 1.5 a
    CHECK_NEAR(point_weight(kRedPick, moved_from_pick(14, 1, 0)), 1.0, 1e-9);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(31, 1, 0)), 0.0);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(-31, 1, 0)), 0.0);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(180, 1, 0)), 0.0);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(0, 1.31, 0)), 0.0);   // 0.31 of the chroma > 2 * 0.15
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(0, 0.69, 0)), 0.0);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(0, 1, 0.31)), 0.0);
    CHECK_EQ(point_weight(kRedPick, moved_from_pick(0, 1, -0.31)), 0.0);
    double last = 1;
    for (double dh = 15; dh <= 30; dh += 1.5) {
        const double w = point_weight(kRedPick, moved_from_pick(dh, 1, 0));
        CHECK(w <= last + 1e-12);
        if (dh > 15 && dh < 30) CHECK(w > 0 && w < 1);
        last = w;
    }
    CHECK_NEAR(point_weight(kRedPick, moved_from_pick(22.5, 1, 0)), 0.5, 1e-9);
    PointColor wide = kRedPick;   // range 100: 30 degrees
    wide.hue_range = 100;
    CHECK_NEAR(point_weight(wide, moved_from_pick(29, 1, 0)), 1.0, 1e-9);
    CHECK_EQ(point_weight(wide, moved_from_pick(61, 1, 0)), 0.0);
    PointColor tight = kRedPick;   // range 0: the picked colour alone
    tight.hue_range = 0;
    CHECK_EQ(point_weight(tight, moved_from_pick(0.5, 1, 0)), 0.0);
    PointColor seam = kRedPick;    // across 360 degrees
    seam.rgb = pixel_at(0.45, 0.15, 350);
    CHECK_NEAR(point_weight(seam, pixel_at(0.45, 0.15, 5)), 1.0, 1e-9);
}

void test_outside_range_bit() {
    PointColor p = kRedPick;
    p.hue = 80, p.saturation = 60, p.luminance = 50;
    EditLayer e;
    e.points = {p};
    for (const Vec3 px : {moved_from_pick(31, 1, 0), moved_from_pick(0, 1.31, 0), moved_from_pick(0, 1, 0.31),
                          Vec3{0.3, 0.3, 0.3}, Vec3{0.1, 0.3, 0.9}})
        CHECK(same_bits(apply_edit_pointwise(px, e, kMid), apply_edit_pointwise(px, EditLayer{}, kMid)));
}

void test_move_only_inside() {
    PointColor p = kRedPick;
    p.hue = 100;
    EditLayer e;
    e.points = {p};
    const Vec3 out = apply_edit_pointwise(p.rgb, e, kMid);
    CHECK_NEAR(hue_of(out), 30.0, 1e-6);
    CHECK_NEAR(chroma_of(out), 0.15, 1e-9);
    CHECK_NEAR(luma_of(out), 0.45, 1e-12);
    const Vec3 blue = pixel_at(0.3, 0.2, 240);
    CHECK(same_bits(apply_edit_pointwise(blue, e, kMid), blue));
    PointColor q = kRedPick;   // saturation and luminance by the HSL rule, times the weight (1 at the pick)
    q.saturation = -50, q.luminance = 40;
    e.points = {q};
    const Vec3 o2 = apply_edit_pointwise(q.rgb, e, kMid);
    const double f = 1 + 0.5 * 0.4 * (0.75 * 0.75 * (3 - 2 * 0.75));   // luminance's gain at chroma 0.15: smooth(0.15 / 0.2)
    CHECK_NEAR(luma_of(o2), 0.45 * f, 1e-12);
    CHECK_NEAR(chroma_of(o2), 0.15 * 0.5 * f, 1e-9);
}

void test_two_points_order() {
    PointColor a = kRedPick, b = kRedPick;
    b.rgb = pixel_at(0.45, 0.15, 120);   // green
    a.hue = 60;
    b.saturation = 50;
    EditLayer ab, ba, only_a, only_b;
    ab.points = {a, b};
    ba.points = {b, a};
    only_a.points = {a};
    only_b.points = {b};
    const Vec3 red = a.rgb, green = b.rgb;   // each covered by one point only
    CHECK(same_bits(apply_edit_pointwise(red, ab, kMid), apply_edit_pointwise(red, ba, kMid)));
    CHECK(same_bits(apply_edit_pointwise(green, ab, kMid), apply_edit_pointwise(green, ba, kMid)));
    CHECK(same_bits(apply_edit_pointwise(red, ab, kMid), apply_edit_pointwise(red, only_a, kMid)));
    CHECK(same_bits(apply_edit_pointwise(green, ab, kMid), apply_edit_pointwise(green, only_b, kMid)));
    // both cover a colour: the second sees the first's result
    PointColor c = kRedPick, d = kRedPick;
    c.hue = 30;
    d.rgb = pixel_at(0.45, 0.15, 10);
    d.hue = 30;
    EditLayer cd, one, two;
    cd.points = {c, d};
    one.points = {c};
    two.points = {d};
    const Vec3 px = pixel_at(0.45, 0.15, 5);
    CHECK(same_bits(apply_edit_pointwise(px, cd, kMid), apply_edit_pointwise(apply_edit_pointwise(px, one, kMid), two, kMid)));
}

void test_eight_points_max() {
    EditLayer e;
    for (size_t i = 0; i < kMaxPoints; ++i) {
        PointColor p = kRedPick;
        p.rgb = pixel_at(0.45, 0.15, 45.0 * double(i));
        p.hue_range = 20;
        p.hue = 20;
        e.points.push_back(p);
    }
    CHECK_EQ(e.points.size(), kMaxPoints);
    for (const PointColor& p : e.points) {
        EditLayer one;
        one.points = {p};
        CHECK(!same_bits(apply_edit_pointwise(p.rgb, one, kMid), p.rgb));
        CHECK(same_bits(apply_edit_pointwise(p.rgb, e, kMid), apply_edit_pointwise(p.rgb, one, kMid)));   // the others do not reach it
    }
    Json j = edit_layer_json(e);
    j["points"].push_back(j["points"][0]);
    CHECK(thrown<std::runtime_error>([&] { edit_layer_from(j, "x"); }).find("more than 8") != std::string::npos);
}

void test_pickable() {
    // chroma as l2Chroma: (0.41, 0.40, 0.40) has luma 0.402126 and a chroma vector (0.01, 0): chroma 0.01 < 0.02
    CHECK(!is_pickable({0.4, 0.4, 0.4}));
    CHECK(!is_pickable({0.41, 0.40, 0.40}));
    CHECK(is_pickable({0.8, 0.3, 0.2}));
    CHECK(is_pickable(pixel_at(0.5, 0.0201, 90)));
    CHECK(!is_pickable(pixel_at(0.5, 0.0199, 90)));
}

void test_uniforms_points() {
    EditLayer e;
    CHECK_EQ(make_edit_uniforms(e, kMid).point_count, 0.0f);
    PointColor p = kRedPick;
    p.rgb = pixel_at(0.5, 0.1, 200);
    p.hue = 100, p.saturation = -40, p.luminance = 20, p.hue_range = 100, p.saturation_range = 25, p.luminance_range = 0;
    e.points = {kRedPick, p};
    const EditUniforms u = make_edit_uniforms(e, kMid);
    CHECK_EQ(u.point_count, 2.0f);
    const float* q = u.points + 12;
    CHECK_EQ(q[0], float(p.rgb[0]));
    CHECK_EQ(q[3], float(100 * 30 * kPi / 180 / 100));
    CHECK_EQ(q[4], -0.4f);
    CHECK_EQ(q[5], 0.2f);
    CHECK_EQ(q[6], 30.0f);              // hue_range 100: a = 30 degrees
    CHECK_EQ(q[7], float(0.15 * 0.5));  // saturation_range 25: a = 0.075
    CHECK_EQ(q[8], 0.0f);
    CHECK_NEAR(q[9], hue_of(p.rgb), 1e-4);
    CHECK_NEAR(q[10], chroma_of(p.rgb), 1e-6);
    CHECK_NEAR(q[11], luma_of(p.rgb), 1e-6);
}

int main() {
    test_weight_picked_is_one();
    test_weight_axes();
    test_outside_range_bit();
    test_move_only_inside();
    test_two_points_order();
    test_eight_points_max();
    test_pickable();
    test_uniforms_points();
    test_detail_sigmas();
    test_flat_unchanged();
    test_step_edge_gain();
    test_negative_blurs();
    test_clarity_midtone();
    test_size_invariant();
    test_tiny_sizes_cpu();
    test_mid_grey();
    test_contrast_pivot_per_space();
    test_brightness_gamma();
    test_whites_blacks();
    test_highlights_shadows();
    test_saturation_vibrance();
    test_extreme();
    test_uniforms();
    test_hsl_one_color();
    test_hsl_hue_turn();
    test_hsl_gray_bit();
    test_hsl_between();
    test_grade_shadow_only();
    test_grade_default_equals_spektralab();
    test_blending_monotone();
    test_hue_only_identity();
    test_extreme_hsl_grade();
    test_uniforms_hsl_grade();
    test_defaults();
    test_identity_parts();
    test_json_roundtrip();
    test_json_refuses();
    test_check_ranges();
    test_settings_json();
    return check_result();
}
