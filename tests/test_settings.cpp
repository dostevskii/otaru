#include "check.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/settings.hpp"
#include "engine/settings_json.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <cmath>

namespace fs = std::filesystem;

static void write_text(const fs::path& p, const std::string& text) {
    std::ofstream out(p);
    out << text;
}

// what() of the std::runtime_error that fn throws; a marker when it throws something else or nothing.
static std::string runtime_error_of(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const std::runtime_error& e) {
        return e.what();
    } catch (...) {
        return "<not a std::runtime_error>";
    }
    return "<no exception>";
}

// Every channel of a CurveSet away from the default: points on four of them, a parametric amount on all five (k varies
// the values so two sets differ).
static otaru::CurveSet curves_away(double k) {
    otaru::CurveSet c;
    for (const auto ch : otaru::kCurveChannels) {
        const double i = double(int(ch)) / 10 + k / 100;
        if (ch != otaru::CurveChannel::Blue) c[ch].points = {{0.05, 0}, {0.3 + i, 0.4 - i / 2}, {0.95 - i / 4, 1}};
        c[ch].parametric = {10 + i, -20, 30.5, -40 + k, 0.2, 0.45 + i / 10, 0.8};
    }
    return c;
}

// render_settings_json / render_settings_from (plan 9 task 7, P9-R17): every field both ways, doubles bit for bit
// (through the text a record file holds, too); each key alone is read; errors name `where`.
static void check_settings_json() {
    otaru::RenderSettings s;   // every field away from its default
    s.film = "kodak_ektar_100";
    s.print = "kodak_2383";
    s.scan_film = true;
    s.invert = true;   // plan 29 task 4
    s.auto_exposure = false;
    s.ae_ev = 0.7;
    s.exposure_ev = 1.0 / 3.0;
    s.film_exposure_ev = -0.1;
    s.film_development_time = 9.0;   // P13-R3: null is unset (the profile's middle time)
    s.print_development_time = 7.0;
    s.camera_filter = "hoya_x1";   // P13-R4
    s.paper_grade = "00";   // P13b-R7
    s.dir_couplers_active = false;   // P11-R23: the 22 DIR keys
    s.dir_couplers_amount = 0.5;
    s.dir_inhibition_samelayer = 0.8;
    s.dir_inhibition_interlayer = 1.4;
    s.dir_gamma_samelayer_r = 0.11;
    s.dir_gamma_samelayer_g = 0.12;
    s.dir_gamma_samelayer_b = 0.13;
    s.dir_gamma_r_to_g = 0.14;
    s.dir_gamma_r_to_b = 0.15;
    s.dir_gamma_g_to_r = 0.16;
    s.dir_gamma_g_to_b = 0.17;
    s.dir_gamma_b_to_r = 0.18;
    s.dir_gamma_b_to_g = 0.0;   // set to 0 is not unset
    s.dir_langmuir_donor_k_r = 0.2;
    s.dir_langmuir_donor_k_g = 0.3;
    s.dir_langmuir_donor_k_b = 0.4;
    s.dir_langmuir_receiver_k_r = 0.5;
    s.dir_langmuir_receiver_k_g = 0.6;
    s.dir_langmuir_receiver_k_b = 1e6;
    s.dir_diffusion_size_um = 40;
    s.dir_diffusion_tail_um = 150;
    s.dir_diffusion_tail_weight = 0.1;
    s.print_exposure = 1.2345678901234567;
    s.y_filter_shift = -3.3;
    s.m_filter_shift = 2.2;
    s.output_space = "Display P3";
    s.spatial_effects = false;
    s.film_format_mm = 60.5;
    s.halation_active = false;
    s.halation_amount = 0.123;
    s.halation_spatial_scale = 2.5;
    s.boost_ev = 0.7;
    s.boost_range = 0.45;
    s.protect_ev = 3.1;
    s.lens_blur_um = 1e-7;
    s.mist = {true, "cinebloom", 1.1, 0.3, -0.2};
    s.enlarger_mist = {true, "pro_mist", 0.2, 3.3, 0.9};
    s.scanner_lens_blur = 0.33;
    s.unsharp_sigma = 1.7;
    s.unsharp_amount = 0.2;
    s.stochastic_effects = false;
    s.grain_seed = 4294967295u;
    s.grain_active = false;
    s.grain_rms_scale = 1.7;
    s.grain_uniformity_offset = -0.04;
    s.grain_blur = 0.6;
    s.grain_blur_dye_clouds_um = 1.5;
    s.glare_active = false;
    s.glare_percent = 0.031;
    s.glare_roughness = 0.71;
    s.glare_blur = 0.51;
    s.wb_custom = true;
    s.wb_temperature_k = 5432.1;
    s.wb_tint = -12.5;
    s.scene_curve = curves_away(0);
    s.tone_curve = curves_away(1);
    s.edit.contrast = 12;   // P12-R2: the edit layer is one key, its own test is check_edit_json
    s.marks = {{"film35", 0.1}, {true, "dd_mm_yy", "af600_qd", "flip", 2, 5}, {true, "bands", 2.5, 1.5, 77}};   // P15-R5: one key, its own test is check_marks_json
    s.geometry.angle = 3.5;   // plan 15c: one key, its own test is check_geometry_json
    s.scene.dehaze = 20;      // plan 18: one key, its own test is test_scene_adjust
    s.sharpen.amount = 20;    // plan 19: one key, its own test is test_scene_adjust
    s.lens.distortion = 60;   // plan 20: one key, its own test is check_lens_json
    s.transform.vertical = -20;   // plan 21: one key, its own test is check_transform_json

    const otaru::RenderSettings d;
    const auto j = otaru::render_settings_json(s);
    const auto j0 = otaru::render_settings_json(d);
    CHECK_EQ(j.size(), size_t{83});   // the fields of RenderSettings (each MistSettings field once per mist); plan 21: transform; plan 29: invert
    CHECK_EQ(j0.size(), size_t{83});
    CHECK(j0.at("dir_gamma_r_to_b").is_null() && j.at("dir_gamma_b_to_g") == 0.0);   // unset: null (P11-R23)
    CHECK(j0.at("film_development_time").is_null() && j0.at("print_development_time").is_null());   // P13-R3
    for (const auto& [k, v] : j.items()) {
        if (!j0.contains(k) || v == j0.at(k)) std::cerr << "not away from its default: " << k << "\n";
        CHECK(j0.contains(k) && v != j0.at(k));
    }
    CHECK(otaru::render_settings_from(j, "t") == s);
    CHECK(otaru::render_settings_from(j0, "t") == d);
    // Through text, as a record file holds it: the same shortest digits again means the same bits.
    const auto back = otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t");
    CHECK(back == s);
    CHECK_EQ(otaru::render_settings_json(back).dump(), j.dump());
    // Each key alone: the defaults' value reads as the defaults, s's value moves them.
    for (const auto& [k, v] : j0.items()) {
        nlohmann::json one = nlohmann::json::object();
        one[k] = v;
        CHECK(otaru::render_settings_from(one, "t") == d);
        one[k] = j.at(k);
        CHECK(otaru::render_settings_from(one, "t") != d);
    }
    // The same rules as load_render_settings; the errors name `where`.
    const auto from_error = [](const nlohmann::json& bad) {
        return runtime_error_of([&] { otaru::render_settings_from(bad, "step 7"); });
    };
    const auto names = [](const std::string& msg, const std::string& part) { return msg.find(part) != std::string::npos; };
    const auto unknown = from_error(nlohmann::json{{"flim", "x"}});
    CHECK(names(unknown, "step 7") && names(unknown, "unknown render setting 'flim'"));
    const auto type = from_error(nlohmann::json{{"scan_film", 1}});
    CHECK(names(type, "step 7") && names(type, "'scan_film'"));
    CHECK(names(from_error(nlohmann::json{{"grain_seed", -1}}), "'grain_seed'"));
    CHECK(names(from_error(nlohmann::json{{"dir_gamma_g_to_r", "x"}}), "'dir_gamma_g_to_r'"));
    CHECK(names(from_error(nlohmann::json{{"dir_couplers_active", 1}}), "'dir_couplers_active'"));
    // old_keys (plan 10 task 5, Review Focus 5): the two grain keys of record version 1 are unknown now.
    CHECK(names(from_error(nlohmann::json{{"grain_particle_area_um2", 0.2}}), "'grain_particle_area_um2'"));
    CHECK(names(from_error(nlohmann::json{{"grain_uniformity", {0.97, 0.99, 0.97}}}), "'grain_uniformity'"));
    CHECK(names(from_error(nlohmann::json::array()), "step 7"));
    CHECK(names(from_error(nlohmann::json()), "step 7"));
}

// The two curves (plan 11 task 1, P11-R5): {"rgb": C, "luma": C, "red": C, "green": C, "blue": C}, C = {"points",
// "highlights", "lights", "darks", "shadows", "splits"}, every key required, an unknown key refused, check_curves's
// rules; digest checks them with the other ranges.
static void check_curves_json() {
    // curves_json: every channel of both curves away from the default, both ways, through text too
    otaru::RenderSettings s;
    s.scene_curve = curves_away(2);
    s.tone_curve = curves_away(3);
    const auto j = otaru::render_settings_json(s);
    CHECK(otaru::render_settings_from(j, "t") == s);
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    const auto& red = s.tone_curve.red;   // the shape of P11-R5
    const auto& rp = red.parametric;
    CHECK(j.at("tone_curve").at("red") ==
          (nlohmann::json{{"points", {{red.points[0][0], red.points[0][1]}, {red.points[1][0], red.points[1][1]},
                                      {red.points[2][0], red.points[2][1]}}},
                          {"highlights", rp.highlights}, {"lights", rp.lights}, {"darks", rp.darks}, {"shadows", rp.shadows},
                          {"splits", {rp.shadow_split, rp.midtone_split, rp.highlight_split}}}));
    CHECK_EQ(j.at("scene_curve").size(), size_t{5});
    // curves_bad
    const auto from_error = [](const nlohmann::json& bad) {
        return runtime_error_of([&] { otaru::render_settings_from(bad, "step 7"); });
    };
    const auto names = [](const std::string& msg, const std::string& part) { return msg.find(part) != std::string::npos; };
    const nlohmann::json good = otaru::render_settings_json(otaru::RenderSettings{}).at("tone_curve");
    nlohmann::json one_point = good;
    one_point["rgb"]["points"] = nlohmann::json::array({nlohmann::json::array({0, 0})});
    const auto m1 = from_error(nlohmann::json{{"tone_curve", one_point}});
    CHECK(names(m1, "step 7") && names(m1, "tone_curve.rgb"));
    nlohmann::json no_luma = good;
    no_luma.erase("luma");
    CHECK(names(from_error(nlohmann::json{{"tone_curve", no_luma}}), "luma"));
    nlohmann::json gamma = good;
    gamma["gamma"] = good["rgb"];
    CHECK(names(from_error(nlohmann::json{{"scene_curve", gamma}}), "gamma"));
    nlohmann::json c_gamma = good;
    c_gamma["red"]["gamma"] = 1;
    CHECK(names(from_error(nlohmann::json{{"scene_curve", c_gamma}}), "gamma"));
    for (const char* k : {"points", "highlights", "lights", "darks", "shadows", "splits"}) {
        nlohmann::json missing = good;
        missing["green"].erase(k);
        const auto m = from_error(nlohmann::json{{"tone_curve", missing}});
        CHECK(names(m, "tone_curve.green") && names(m, k));
    }
    for (const auto& [key, v] : {std::pair<const char*, nlohmann::json>{"points", nlohmann::json::array({nlohmann::json::array({0, 0, 0}), nlohmann::json::array({1, 1})})},
                                 {"points", nlohmann::json::array({nlohmann::json::array({0, "x"}), nlohmann::json::array({1, 1})})},
                                 {"points", 5},
                                 {"splits", nlohmann::json::array({0.25, 0.5})},
                                 {"splits", nlohmann::json::array({0.25, 0.5, 0.75, 0.9})},
                                 {"highlights", "x"}}) {
        nlohmann::json wrong = good;
        wrong["blue"][key] = v;
        CHECK(names(from_error(nlohmann::json{{"tone_curve", wrong}}), "tone_curve"));
    }
    CHECK(names(from_error(nlohmann::json{{"tone_curve", 5}}), "tone_curve"));
    // digest_curves
    otaru::RenderSettings bad;
    bad.scene_curve.red.points = {{0, 0}, {0.5, 1.2}, {1, 1}};
    std::string what = "<no exception>";
    try {
        otaru::digest(bad, otaru::data_dir());
    } catch (const std::exception& e) {
        what = e.what();
    }
    CHECK(what.starts_with("scene_curve.red"));
    otaru::RenderSettings good_curves;
    good_curves.scene_curve = curves_away(0);
    good_curves.tone_curve = curves_away(1);
    CHECK(otaru::digest(good_curves, otaru::data_dir()).s == good_curves);
}

// P12-R2: the edit layer inside the settings: every key both ways, the default when "edit" is absent, a bad value named,
// digest refuses an out-of-range one.
static void check_edit_json() {
    otaru::RenderSettings s;
    s.edit.contrast = -12;
    s.edit.hsl[5].saturation = 33.5;
    s.edit.grade_highlights = {210, 0.4, -0.25};
    s.edit.blending = 80;
    s.edit.points.push_back({{0.5, 0.25, 0.125}, 5, 6, 7, 20, 30, 40});
    auto j = otaru::render_settings_json(s);
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    CHECK_EQ(j.at("edit").at("contrast").get<double>(), -12.0);
    auto no_edit = j;
    no_edit.erase("edit");
    CHECK(otaru::render_settings_from(no_edit, "t").edit == otaru::EditLayer{});
    j["edit"]["blacks"] = 51;
    CHECK(runtime_error_of([&] { otaru::render_settings_from(j, "t"); }).find("edit.blacks") != std::string::npos);
    s.edit.blacks = 51;
    std::string what;
    try {
        otaru::digest(s, otaru::data_dir());
    } catch (const std::invalid_argument& e) {
        what = e.what();
    }
    CHECK(what.rfind("edit.blacks", 0) == 0);
}

// P15-R5: the film marks inside the settings: all twelve keys written, the round trip, the default when "marks" is absent, a
// missing / unknown / mistyped key refused (naming the key), digest refuses a name or a number out of range.
static void check_marks_json() {
    otaru::RenderSettings s;
    s.marks = {{"white", 0.07}, {true, "yyyy_mm_dd", "bigmini_f", "flip", 1.5, 6}, {true, "window", 3, 2, 4294967295u}};
    auto j = otaru::render_settings_json(s);
    const auto& m = j.at("marks");
    CHECK(m.at("border").size() == 2 && m.at("stamp").size() == 6 && m.at("leak").size() == 5);
    CHECK_EQ(m.at("leak").at("seed").get<uint32_t>(), 4294967295u);
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    auto none = j;
    none.erase("marks");
    CHECK(otaru::render_settings_from(none, "t").marks == otaru::FilmMarks{});
    const auto what = [&](const std::function<void(nlohmann::json&)>& edit) {
        auto b = j;
        edit(b);
        return runtime_error_of([&] { otaru::render_settings_from(b, "t"); });
    };
    CHECK(what([](nlohmann::json& b) { b["marks"]["leak"].erase("seed"); }).find("marks.leak: no \"seed\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["marks"]["stamp"]["x"] = 1; }).find("marks.stamp: unknown key \"x\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["marks"]["border"]["width"] = "wide"; }).find("marks.border.width") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["marks"]["leak"]["seed"] = -1; }).find("marks.leak.seed") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["marks"]["stamp"]["ev"] = 9; }).find("marks.stamp.ev") != std::string::npos);
    s.marks.border.style = "gold";
    std::string err;
    try {
        otaru::digest(s, otaru::data_dir());
    } catch (const std::invalid_argument& e) {
        err = e.what();
    }
    CHECK(err.rfind("marks.border.style", 0) == 0);
}

// settings_geometry_json (plan 15c task 2, P15c-R3): the "geometry" object, every key required inside it; a missing object is Geometry{}.
static void check_geometry_json() {
    otaru::RenderSettings s;
    s.geometry = {3, true, -12.25, 0.4, 0.55, 0.5, 0.75};
    auto j = otaru::render_settings_json(s);
    const auto& g = j.at("geometry");
    CHECK(g.size() == 7 && g.at("turn") == 3 && g.at("mirror") == true && g.at("angle") == -12.25 && g.at("h") == 0.75);
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    auto none = j;
    none.erase("geometry");
    CHECK(otaru::render_settings_from(none, "t").geometry == otaru::Geometry{});
    const auto what = [&](const std::function<void(nlohmann::json&)>& edit) {
        auto b = j;
        edit(b);
        return runtime_error_of([&] { otaru::render_settings_from(b, "t"); });
    };
    for (const char* key : {"turn", "mirror", "angle", "cx", "cy", "w", "h"})   // a key missing is refused
        CHECK(what([&](nlohmann::json& b) { b["geometry"].erase(key); }).find(std::string("geometry: no \"") + key + "\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["geometry"]["x"] = 1; }).find("geometry: unknown key \"x\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["geometry"]["turn"] = 1.5; }).find("geometry.turn") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["geometry"]["mirror"] = 1; }).find("geometry.mirror") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["geometry"]["angle"] = "x"; }).find("geometry.angle") != std::string::npos);
    // the seven range cases, from the reader and from digest, each naming its key
    using G = otaru::Geometry;
    const std::vector<std::pair<std::string, G>> bad = {
        {"turn", {4, false, 0, 0.5, 0.5, 1, 1}},  {"angle", {0, false, 45.5, 0.5, 0.5, 1, 1}}, {"cx", {0, false, 0, 1.5, 0.5, 1, 1}},
        {"cy", {0, false, 0, 0.5, -0.1, 1, 1}},   {"w", {0, false, 0, 0.5, 0.5, 0, 1}},        {"h", {0, false, 0, 0.5, 0.5, 1, 1.5}},
        {"turn", {-1, false, 0, 0.5, 0.5, 1, 1}}};
    for (const auto& [key, g2] : bad) {
        otaru::RenderSettings b;
        b.geometry = g2;
        CHECK(runtime_error_of([&] { otaru::render_settings_from(otaru::render_settings_json(b), "t"); }).find("geometry." + key) != std::string::npos);
        std::string err;
        try {
            otaru::digest(b, otaru::data_dir());
        } catch (const std::invalid_argument& e) {
            err = e.what();
        }
        CHECK(err.rfind("geometry." + key, 0) == 0);
    }
    otaru::RenderSettings nan_s;
    nan_s.geometry.angle = std::nan("");
    std::string err;
    try {
        otaru::digest(nan_s, otaru::data_dir());
    } catch (const std::invalid_argument& e) {
        err = e.what();
    }
    CHECK(err.rfind("geometry.angle", 0) == 0);
}

// plan 20 task 1 (P20-R2): the lens correction as the settings' "lens" object
static void check_lens_json() {
    using otaru::LensCorrection;
    const LensCorrection l{false, false, 60.5, 140};   // lens_json: the round trip is the same
    const auto lj = otaru::lens_json(l);
    CHECK(lj.size() == 13 && lj.at("profile") == false && lj.at("ca") == false && lj.at("distortion") == 60.5 && lj.at("vignetting") == 140.0);
    CHECK(otaru::lens_from(lj, "t") == l);
    CHECK(otaru::lens_from(nlohmann::json::parse(lj.dump()), "t") == l);
    CHECK(otaru::lens_from(otaru::lens_json(LensCorrection{}), "t") == LensCorrection{});

    // the settings' JSON has the key, a missing object is the default (on)
    otaru::RenderSettings s;
    s.lens = l;
    auto j = otaru::render_settings_json(s);
    CHECK(otaru::render_settings_json(otaru::RenderSettings{}).contains("lens"));
    CHECK(otaru::render_settings_json(otaru::RenderSettings{}).at("lens") == otaru::lens_json(LensCorrection{}));
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    auto none = j;
    none.erase("lens");
    CHECK(otaru::render_settings_from(none, "t").lens == LensCorrection{} && otaru::render_settings_from(none, "t").lens.profile);

    // every key required; unknown keys, wrong types and out-of-range numbers name the key
    const auto what = [&](const std::function<void(nlohmann::json&)>& edit) {
        auto b = j;
        edit(b);
        return runtime_error_of([&] { otaru::render_settings_from(b, "t"); });
    };
    for (const char* key : {"profile", "ca", "distortion", "vignetting"})
        CHECK(what([&](nlohmann::json& b) { b["lens"].erase(key); }).find(std::string("lens: no \"") + key + "\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"].erase("ca"); }).find("lens: no \"ca\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["x"] = 1; }).find("lens: unknown key \"x\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["distortion"] = "x"; }).find("lens.distortion") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["vignetting"] = "100"; }).find("lens.vignetting") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["profile"] = 1; }).find("lens.profile") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["ca"] = "true"; }).find("lens.ca") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["distortion"] = 201; }).find("lens.distortion") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"]["vignetting"] = -1; }).find("lens.vignetting") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["lens"] = nlohmann::json::array(); }).find("lens: not an object") != std::string::npos);
    for (const double ok : {0.0, 200.0}) {   // the ends are good
        LensCorrection e;
        e.distortion = e.vignetting = ok;
        otaru::check_lens(e);
        CHECK(otaru::lens_from(otaru::lens_json(e), "t") == e);
    }

    // digest() refuses a non-finite or out-of-range number with std::invalid_argument("lens.<key>: ...")
    for (const char* key : {"distortion", "vignetting"})
        for (const double bad : std::vector<double>{std::nan(""), -0.5, 200.5, HUGE_VAL}) {
            otaru::RenderSettings b;
            (std::string(key) == "distortion" ? b.lens.distortion : b.lens.vignetting) = bad;
            std::string err;
            try {
                otaru::digest(b, otaru::data_dir());
            } catch (const std::invalid_argument& e) {
                err = e.what();
            }
            CHECK(err.rfind(std::string("lens.") + key + ": ", 0) == 0);
        }

    // effective(): a switch that is off idles the rest
    CHECK((LensCorrection{false, false, 30, 0}.effective() == LensCorrection{.profile = false}));
    CHECK(!LensCorrection{false, true, 100, 100}.effective().profile && LensCorrection{false, true, 100, 100}.effective().ca);
    const LensCorrection on{true, false, 30, 0};
    CHECK(on.effective() == on);
    CHECK(LensCorrection{}.effective() == LensCorrection{});
}

// plan 20b task 1 (P20b-R2): the nine Manual and Defringe keys. lens_json_manual, lens_missing_manual, the ranges, digest()
static void check_lens_manual_json() {
    using otaru::LensCorrection;
    LensCorrection l;   // every new field off its default
    l.manual_distortion = -30.5, l.manual_vignetting = 45, l.manual_midpoint = 80;
    l.defringe = {8, 20, 55, 12.5, 35, 65};
    const auto lj = otaru::lens_json(l);   // lens_json_manual: thirteen keys, always; the round trip is the same
    CHECK(lj.size() == 13);
    for (const char* k : {"manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple", "defringe_purple_lo", "defringe_purple_hi",
                          "defringe_green", "defringe_green_lo", "defringe_green_hi"})
        CHECK(lj.contains(k));
    CHECK(otaru::lens_json(LensCorrection{}).size() == 13);
    CHECK(lj.at("defringe_purple_lo") == 20.0 && lj.at("defringe_green_hi") == 65.0 && lj.at("manual_distortion") == -30.5);
    CHECK(otaru::lens_from(lj, "t") == l);
    CHECK(otaru::lens_from(nlohmann::json::parse(lj.dump()), "t") == l);
    otaru::RenderSettings s;
    s.lens = l;
    CHECK(otaru::render_settings_from(nlohmann::json::parse(otaru::render_settings_json(s).dump()), "t") == s);

    // lens_missing_manual: the four keys of plan 20 (tests/settings/lens_crop.json is the file of that kind) read, the new values neutral
    const nlohmann::json four = {{"profile", false}, {"ca", true}, {"distortion", 70}, {"vignetting", 130}};
    const LensCorrection r = otaru::lens_from(four, "t");
    CHECK(!r.profile && r.distortion == 70 && r.vignetting == 130);
    CHECK(r.manual_distortion == 0 && r.manual_vignetting == 0 && r.manual_midpoint == 50 && r.defringe == otaru::Defringe{} && !r.manual_acts());
    auto four_in = otaru::render_settings_json(otaru::RenderSettings{});
    four_in["lens"] = four;
    CHECK(otaru::render_settings_from(four_in, "t").lens == r);
    // neutral_json: the four plan 20 values of the default
    const auto nj = otaru::lens_json(LensCorrection{});
    CHECK(nj.at("profile") == true && nj.at("ca") == true && nj.at("distortion") == 100.0 && nj.at("vignetting") == 100.0);

    // out of range, not a number, the hue gap: runtime_error naming the key; an unknown key stays an error
    const auto what = [&](const std::function<void(nlohmann::json&)>& edit) {
        auto b = otaru::lens_json(LensCorrection{});
        edit(b);
        return runtime_error_of([&] { otaru::lens_from(b, "t"); });
    };
    const struct { const char* key; double bad; } bads[] = {
        {"manual_distortion", -101}, {"manual_distortion", 101}, {"manual_vignetting", -101}, {"manual_vignetting", 101}, {"manual_midpoint", -1},
        {"manual_midpoint", 101}, {"defringe_purple", 21}, {"defringe_purple", -1}, {"defringe_green", 21}, {"defringe_purple_lo", -1},
        {"defringe_purple_hi", 101}, {"defringe_green_lo", -1}, {"defringe_green_hi", 101}};
    for (const auto& b : bads)
        CHECK(what([&](nlohmann::json& j) { j[b.key] = b.bad; }).find(std::string("lens.") + b.key) != std::string::npos);
    CHECK(what([](nlohmann::json& j) { j["defringe_purple_lo"] = 65; j["defringe_purple_hi"] = 70; }).find("lens.defringe_purple_lo") != std::string::npos);
    CHECK(what([](nlohmann::json& j) { j["defringe_green_lo"] = 55; j["defringe_green_hi"] = 60; }).find("lens.defringe_green_lo") != std::string::npos);
    CHECK(what([](nlohmann::json& j) { j["manual_distortion"] = "x"; }).find("lens.manual_distortion") != std::string::npos);
    CHECK(what([](nlohmann::json& j) { j["defringe_green"] = true; }).find("lens.defringe_green") != std::string::npos);
    CHECK(what([](nlohmann::json& j) { j["manual_foo"] = 1; }).find("unknown key \"manual_foo\"") != std::string::npos);
    {   // the gap itself and the ends are good
        LensCorrection e;
        e.defringe.purple_lo = 60, e.defringe.purple_hi = 70;   // lo == hi - gap
        e.manual_distortion = -100, e.manual_vignetting = 100, e.manual_midpoint = 100, e.defringe.purple = 20, e.defringe.green = 20;
        otaru::check_lens(e);
        CHECK(otaru::lens_from(otaru::lens_json(e), "t") == e);
    }

    // digest() refuses the same with std::invalid_argument("lens.<key>: ...")
    const auto digest_what = [&](const std::function<void(LensCorrection&)>& edit) {
        otaru::RenderSettings b;
        edit(b.lens);
        std::string err;
        try {
            otaru::digest(b, otaru::data_dir());
        } catch (const std::invalid_argument& e) {
            err = e.what();
        }
        return err;
    };
    CHECK(digest_what([](LensCorrection& x) { x.manual_midpoint = 101; }).rfind("lens.manual_midpoint: ", 0) == 0);
    CHECK(digest_what([](LensCorrection& x) { x.manual_distortion = std::nan(""); }).rfind("lens.manual_distortion: ", 0) == 0);
    CHECK(digest_what([](LensCorrection& x) { x.defringe.green = 20.5; }).rfind("lens.defringe_green: ", 0) == 0);
    CHECK(digest_what([](LensCorrection& x) { x.defringe.green_lo = 55; }).rfind("lens.defringe_green_lo: ", 0) == 0);
}

// plan 21 task 1 (P21-R2): the transform as the settings' "transform" object
static void check_transform_json() {
    using otaru::GuideLine;
    using otaru::Transform;
    using otaru::Upright;
    Transform all;   // every field off its default, four guides
    all.upright = Upright::Guided;
    all.guides = {{{0.1, 0.2}, {0.3, 0.9}}, {{0.7, 0.1}, {0.8, 0.8}}, {{0, 0}, {1, 1}}, {{0.5, 0.25}, {0.5, 0.75}}};
    all.vertical = -20.5;
    all.horizontal = 33;
    all.rotate = -2.5;
    all.aspect = 40;
    all.scale = 120;
    all.x_offset = -10;
    all.y_offset = 15;
    all.constrain = true;
    const auto tj = otaru::transform_json(all);
    CHECK(tj.size() == 11 && tj.at("solved") == nlohmann::json::array({0, 0, 0, 0}) && tj.at("upright") == "guided" && tj.at("guides").size() == 4 && tj.at("guides").at(0) == nlohmann::json::array({0.1, 0.2, 0.3, 0.9}) &&
          tj.at("vertical") == -20.5 && tj.at("scale") == 120.0 && tj.at("constrain") == true);
    CHECK(otaru::transform_from(tj, "t") == all);
    CHECK(otaru::transform_from(nlohmann::json::parse(tj.dump()), "t") == all);
    CHECK(otaru::transform_from(otaru::transform_json(Transform{}), "t") == Transform{});
    CHECK(otaru::transform_json(Transform{}).at("upright") == "off" && otaru::transform_json(Transform{}).at("guides").empty());

    // the settings' JSON has the key; a missing object is the default
    otaru::RenderSettings s;
    s.transform = all;
    auto j = otaru::render_settings_json(s);
    CHECK(otaru::render_settings_json(otaru::RenderSettings{}).contains("transform"));
    CHECK(otaru::render_settings_json(otaru::RenderSettings{}).at("transform") == otaru::transform_json(Transform{}));
    CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
    auto none = j;
    none.erase("transform");
    CHECK(otaru::render_settings_from(none, "t").transform == Transform{});

    // every key required; unknown keys, wrong types and out-of-range numbers name the key
    const auto what = [&](const std::function<void(nlohmann::json&)>& edit) {
        auto b = j;
        edit(b);
        return runtime_error_of([&] { otaru::render_settings_from(b, "t"); });
    };
    for (const char* key : {"upright", "guides", "vertical", "horizontal", "rotate", "aspect", "scale", "x_offset", "y_offset", "constrain"})
        CHECK(what([&](nlohmann::json& b) { b["transform"].erase(key); }).find(std::string("transform: no \"") + key + "\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"].erase("aspect"); }).find("transform: no \"aspect\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["x"] = 1; }).find("transform: unknown key \"x\"") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["upright"] = "sideways"; }).find("transform.upright") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["upright"] = 1; }).find("transform.upright") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"].push_back(nlohmann::json::array({0.1, 0.1, 0.2, 0.2})); }).find("transform.guides") != std::string::npos);   // a fifth
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"][0][0] = 1.2; }).find("transform.guides") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"][0][3] = -0.01; }).find("transform.guides") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"][0] = nlohmann::json::array({0.1, 0.2}); }).find("transform.guides") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"][0][1] = "0.5"; }).find("transform.guides") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["guides"] = 3; }).find("transform.guides") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["rotate"] = 10.5; }).find("transform.rotate") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["scale"] = 49; }).find("transform.scale") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["scale"] = 150.5; }).find("transform.scale") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["vertical"] = "20"; }).find("transform.vertical") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["x_offset"] = 101; }).find("transform.x_offset") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"]["constrain"] = 1; }).find("transform.constrain") != std::string::npos);
    CHECK(what([](nlohmann::json& b) { b["transform"] = nlohmann::json::array(); }).find("transform: not an object") != std::string::npos);
    for (const double ok : {-100.0, 100.0}) {   // the ends are good
        Transform e;
        e.vertical = e.horizontal = e.aspect = e.x_offset = e.y_offset = ok;
        e.rotate = ok / 10;
        e.scale = 100 + ok / 2;
        otaru::check_transform(e);
        CHECK(otaru::transform_from(otaru::transform_json(e), "t") == e);
    }

    // plan 21b task 1 (P21b-R2): the six upright modes and "solved"
    {
        const otaru::UprightSolve x{1.5, 0.1, -0.05, 0.2};
        for (const Upright u : {Upright::Off, Upright::Auto, Upright::Guided, Upright::Level, Upright::Vertical, Upright::Full}) {
            Transform t;
            t.upright = u;
            t.solved = x;
            const auto tjson = otaru::transform_json(t);
            CHECK(tjson.contains("solved") && tjson.at("solved") == nlohmann::json::array({1.5, 0.1, -0.05, 0.2}));
            CHECK(otaru::transform_from(tjson, "t") == t && otaru::transform_from(nlohmann::json::parse(tjson.dump()), "t").solved == x);
        }
        const char* names[] = {"off", "auto", "guided", "level", "vertical", "full"};
        for (int i = 0; i < 6; ++i) {
            Transform t;
            t.upright = Upright(i);
            CHECK(otaru::transform_json(t).at("upright") == names[i]);
        }
        // solved_missing: the key may be missing (plan 21's files, presets, version-16 records) and reads as {}
        auto no_solved = otaru::transform_json(all);
        no_solved.erase("solved");
        const Transform read = otaru::transform_from(no_solved, "t");
        CHECK(read.solved == otaru::UprightSolve{});
        CHECK(read == all);
        // a bad "solved" names transform.solved
        const nlohmann::json bad[] = {nlohmann::json::array({0, 0, 0}), nlohmann::json::array({0, "a", 0, 0}), nlohmann::json::array({0, 0.95, 0, 0}),
                                      nlohmann::json::array({46, 0, 0, 0}), nlohmann::json::array({0, 0, 11, 0}), 3};
        for (const auto& b : bad)
            CHECK(what([&](nlohmann::json& bj) { bj["transform"]["solved"] = b; }).find("transform.solved") != std::string::npos);
        // digest() refuses solved.k = 0.96
        otaru::RenderSettings bs;
        bs.transform.solved.k = 0.96;
        std::string err;
        try {
            otaru::digest(bs, otaru::data_dir());
        } catch (const std::invalid_argument& e) {
            err = e.what();
        }
        CHECK(err.rfind("transform.solved: ", 0) == 0);
        // effective_solved: only a found mode keeps its solved; guides only Guided
        for (const Upright u : {Upright::Auto, Upright::Level, Upright::Vertical, Upright::Full}) {
            Transform t;
            t.upright = u;
            t.solved = x;
            CHECK(otaru::found_mode(u) && t.effective().solved == x);
        }
        for (const Upright u : {Upright::Off, Upright::Guided}) {
            Transform t;
            t.upright = u;
            t.solved = x;
            CHECK(!otaru::found_mode(u) && t.effective().solved == otaru::UprightSolve{});
        }
        Transform vg;
        vg.upright = Upright::Vertical;
        vg.guides = all.guides;
        CHECK(vg.effective().guides.empty());
    }

    // digest() refuses a non-finite or out-of-range number with std::invalid_argument("transform.<key>: ...")
    struct Field {
        const char* key;
        double Transform::*field;
        double over;
    };
    for (const Field f : {Field{"vertical", &Transform::vertical, 100.5}, Field{"horizontal", &Transform::horizontal, 100.5},
                          Field{"rotate", &Transform::rotate, 10.5}, Field{"aspect", &Transform::aspect, -101}, Field{"scale", &Transform::scale, 49},
                          Field{"x_offset", &Transform::x_offset, 101}, Field{"y_offset", &Transform::y_offset, -101}})
        for (const double bad : {std::nan(""), f.over, HUGE_VAL}) {
            otaru::RenderSettings b;
            b.transform.*f.field = bad;
            std::string err;
            try {
                otaru::digest(b, otaru::data_dir());
            } catch (const std::invalid_argument& e) {
                err = e.what();
            }
            CHECK(err.rfind(std::string("transform.") + f.key + ": ", 0) == 0);
        }

    // effective() and acts(): constrain dropped, and Off drops the guides; any value, or Guided with two usable guides, acts (plan 21 task 2)
    Transform idle;
    idle.guides = all.guides;
    idle.constrain = true;
    CHECK(idle.effective() == Transform{} && !idle.acts() && !Transform{}.acts());
    idle.vertical = 1;
    CHECK(idle.acts() && idle.effective().vertical == 1 && idle.effective().guides.empty() && !idle.effective().constrain);
    Transform all_eff = all;
    all_eff.constrain = false;
    CHECK(all.acts() && all.effective() == all_eff);
    Transform g;
    g.upright = Upright::Guided;
    CHECK(!g.acts() && g.effective() == g);   // no guides: U is the identity
    g.guides = {all.guides[0], all.guides[1]};
    CHECK(g.acts() && g.effective() == g);
}

// masks_roundtrip (plan 24 task 3, P24-R7): every kind of part, the points as base64 (SpektraLab's: x then y, uint16 little-endian), the list
// read back == and its points bit for bit; the settings' "masks": an empty list writes no key (the bytes of before plan 24) and a missing key is the
// empty list; what the reader refuses.
static void check_masks_roundtrip() {
    using namespace otaru;
    using json = nlohmann::json;
    Mask m;
    m.id = 3;
    m.name = "하늘 sky";
    m.show = false;
    m.amount = 62.5;
    m.edit.contrast = 20;
    m.edit.clarity = -15.25;
    m.tone_curve = curves_away(3);
    MaskPart lin;
    lin.id = 4;
    lin.kind = PartKind::linear;
    lin.join = Join::subtract;
    lin.invert = true;
    lin.a = {0.1, 0.2};
    lin.b = {0.7, 0.9};
    MaskPart rad;
    rad.id = 5;
    rad.kind = PartKind::radial;
    rad.join = Join::intersect;
    rad.centre = {0.3, 0.6};
    rad.rx = 0.1;
    rad.ry = 0.35;
    rad.angle = -30;
    rad.feather = 0.8;
    MaskPart brush;
    brush.id = 6;
    Stroke a;
    a.r = 0.02;
    a.feather = 30;
    a.flow = 70;
    a.density = 80;
    a.pts = {pack_point({0, 0}), pack_point({1, 1}), pack_point({0.123456, 0.654321}), {65535, 1}, {256, 255}, {1, 2}};
    Stroke e;
    e.erase = true;
    e.pts = {{1, 2}};   // one point: 01 00 02 00
    Stroke none;        // no points: ""
    none.pts.clear();
    brush.strokes = {StrokeRef(a), StrokeRef(e), StrokeRef(none)};
    m.parts = {lin, rad, brush};
    Mask plain;   // the defaults, no parts
    plain.id = 9;
    const std::vector<Mask> masks{m, plain};

    const json j = masks_json(masks);
    CHECK(j.is_array() && j.size() == 2);
    CHECK(j[0].size() == 7 && j[0].at("id") == 3 && j[0].at("name") == "하늘 sky" && j[0].at("show") == false && j[0].at("amount") == 62.5);
    CHECK(j[0].at("edit") == edit_layer_json(m.edit) && j[0].at("tone_curve") == curve_set_json(m.tone_curve));
    CHECK(j[1].at("parts") == json::array() && j[1].at("edit") == edit_layer_json(EditLayer{}));
    const json& parts = j[0].at("parts");
    CHECK(parts.size() == 3);
    for (const json& p : parts) CHECK(p.size() == 12);   // every key of every kind
    CHECK(parts[0].at("kind") == "linear" && parts[0].at("join") == "subtract" && parts[0].at("invert") == true &&
          parts[0].at("a") == json::array({0.1, 0.2}) && parts[0].at("b") == json::array({0.7, 0.9}) && parts[0].at("strokes") == json::array());
    CHECK(parts[1].at("kind") == "radial" && parts[1].at("join") == "intersect" && parts[1].at("centre") == json::array({0.3, 0.6}) &&
          parts[1].at("rx") == 0.1 && parts[1].at("ry") == 0.35 && parts[1].at("angle") == -30.0 && parts[1].at("feather") == 0.8);
    CHECK(parts[2].at("kind") == "brush" && parts[2].at("join") == "add" && parts[2].at("strokes").size() == 3);
    const json& s0 = parts[2].at("strokes")[0];
    CHECK(s0.size() == 6 && s0.at("r") == 0.02 && s0.at("feather") == 30.0 && s0.at("flow") == 70.0 && s0.at("density") == 80.0 &&
          s0.at("erase") == false && s0.at("pts").is_string() && s0.at("pts").get<std::string>().size() == 32);   // 24 bytes
    CHECK(parts[2].at("strokes")[1].at("pts") == "AQACAA==" && parts[2].at("strokes")[1].at("erase") == true);
    CHECK(parts[2].at("strokes")[2].at("pts") == "");

    for (const json& in : {j, json::parse(j.dump())}) {
        std::vector<Mask> back;
        try {
            back = masks_from_json(in);
        } catch (const std::exception& x) {
            std::cerr << "masks_from_json threw: " << x.what() << std::endl;
        }
        CHECK(back == masks);
        CHECK(back.size() == 2 && back[0].parts.size() == 3 && back[0].parts[2].strokes.size() == 3 &&
              back[0].parts[2].strokes[0]->pts == a.pts && back[0].parts[2].strokes[1]->pts == e.pts && back[0].parts[2].strokes[2]->pts.empty());
        CHECK(back.size() == 2 && back[0].tone_curve == m.tone_curve && back[0].name == m.name);
    }
    CHECK(masks_from_json(json::array()).empty());
    CHECK(masks_json({}) == json::array());

    // the settings' key: none for the empty list (render_settings_json's bytes as before plan 24), the list otherwise; a missing key is []
    RenderSettings s;
    CHECK(!render_settings_json(s).contains("masks") && render_settings_json(s).dump().find("masks") == std::string::npos);
    s.masks = masks;
    const json sj = render_settings_json(s);
    CHECK(sj.contains("masks") && sj.at("masks") == j);
    CHECK(render_settings_from(json::parse(sj.dump()), "t") == s);
    json none_key = sj;
    none_key.erase("masks");
    CHECK(render_settings_from(none_key, "t").masks.empty());
    CHECK(render_settings_from(none_key, "t") == RenderSettings{});
    json empty_list = sj;
    empty_list["masks"] = json::array();
    CHECK(render_settings_from(empty_list, "t").masks.empty());

    // refused: each names "masks"; through render_settings_from it names `where` too
    const auto refused = [&](const std::function<void(json&)>& f) {
        json x = j;
        f(x);
        const std::string err = runtime_error_of([&] { masks_from_json(x); });
        const bool ok = err.rfind("masks", 0) == 0;
        if (!ok) std::cerr << "masks refusal: " << err << std::endl;
        return ok;
    };
    CHECK(refused([](json& x) { x = json::object(); }));
    CHECK(refused([](json& x) { x[0].erase("amount"); }));
    CHECK(refused([](json& x) { x[0]["colour"] = 1; }));
    CHECK(refused([](json& x) { x[0]["show"] = 1; }));
    CHECK(refused([](json& x) { x[0]["id"] = 1.5; }));
    CHECK(refused([](json& x) { x[0]["name"] = 7; }));
    CHECK(refused([](json& x) { x[0]["parts"][0].erase("feather"); }));
    CHECK(refused([](json& x) { x[0]["parts"][0]["kind"] = "lasso"; }));
    CHECK(refused([](json& x) { x[0]["parts"][0]["join"] = "xor"; }));
    CHECK(refused([](json& x) { x[0]["parts"][0]["a"] = json::array({0.1}); }));
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0].erase("density"); }));
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["pts"] = "AQACAA"; }));     // no padding
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["pts"] = "AQAC"; }));       // three bytes: not a whole point
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["pts"] = "AQACAA*="; }));   // not base64
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["pts"] = "AQACAB=="; }));   // not as masks_json writes it
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["pts"] = 5; }));
    CHECK(refused([](json& x) {   // P24-R2: a mask's edit has no points
        EditLayer with_point;
        with_point.points.push_back(PointColor{});
        x[0]["edit"] = edit_layer_json(with_point);
    }));
    CHECK(refused([](json& x) { x[0]["edit"].erase("contrast"); }));
    CHECK(refused([](json& x) { x[0]["tone_curve"].erase("rgb"); }));
    CHECK(refused([](json& x) { x[1]["id"] = 3; }));                      // a mask id twice
    CHECK(refused([](json& x) { x[0]["parts"][1]["id"] = 4; }));          // a part id twice
    CHECK(refused([](json& x) {                                           // 9 masks
        for (int i = 0; i < 7; ++i) {
            json c = x[1];
            c["id"] = 100 + i;
            x.push_back(c);
        }
    }));
    CHECK(refused([](json& x) {   // 17 parts
        json p = x[0]["parts"][0];
        x[0]["parts"] = json::array();
        for (int i = 0; i < 17; ++i) {
            p["id"] = 200 + i;
            x[0]["parts"].push_back(p);
        }
    }));
    {
        json x = j;   // 8 masks and 16 parts are fine
        for (int i = 0; i < 6; ++i) {
            json c = x[1];
            c["id"] = 100 + i;
            x.push_back(c);
        }
        json p = x[0]["parts"][0];
        x[0]["parts"] = json::array();
        for (int i = 0; i < 16; ++i) {
            p["id"] = 200 + i;
            x[0]["parts"].push_back(p);
        }
        CHECK(runtime_error_of([&] { masks_from_json(x); }) == "<no exception>");
    }
    {
        json bad = sj;
        bad["masks"][0].erase("amount");
        const std::string err = runtime_error_of([&] { render_settings_from(bad, "where.json"); });
        CHECK(err.rfind("where.json: ", 0) == 0 && err.find("masks") != std::string::npos);
    }
    // value ranges through JSON (each edge in mask_units)
    CHECK(refused([](json& x) { x[0]["amount"] = 100.5; }));
    CHECK(refused([](json& x) { x[0]["parts"][1]["rx"] = 0; }));
    CHECK(refused([](json& x) { x[0]["parts"][1]["feather"] = 1.5; }));
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["r"] = 0.6; }));
    CHECK(refused([](json& x) { x[0]["parts"][2]["strokes"][0]["flow"] = -1; }));
    {   // digest() refuses a mask value out of range with std::invalid_argument("masks...")
        RenderSettings b;
        b.masks = render_settings_from(sj, "t").masks;
        b.masks[0].amount = 101;
        std::string err;
        try {
            digest(b, data_dir());
        } catch (const std::invalid_argument& e) {
            err = e.what();
        }
        CHECK(err.rfind("masks", 0) == 0);
    }
    // plan 25b (P25b-R11): a mask's "moire" is written only when it is not 0 (so j above, all moire 0, has none) and read back ==;
    // a missing key is 0; out of range or not a number is refused
    {
        CHECK(!j[0].contains("moire") && !j[1].contains("moire"));
        Mask mo = plain;
        mo.id = 11;
        mo.moire = 40;
        const std::vector<Mask> with{m, plain, mo};
        const json wj = masks_json(with);
        std::cout << "masks_roundtrip: moire 40 written as " << (wj[2].contains("moire") ? wj[2].at("moire").dump() : "(none)") << std::endl;
        CHECK(wj.size() == 3 && !wj[0].contains("moire") && !wj[1].contains("moire") && wj[2].size() == 8 && wj[2].at("moire") == 40.0);
        std::vector<Mask> back;
        try {
            back = masks_from_json(json::parse(wj.dump()));
        } catch (const std::exception& x) {
            std::cerr << "masks_from_json (moire) threw: " << x.what() << std::endl;
        }
        CHECK(back == with && back.size() == 3 && back[2].moire == 40 && back[0].moire == 0);
        RenderSettings ws;
        ws.masks = with;
        CHECK(render_settings_from(json::parse(render_settings_json(ws).dump()), "t") == ws);
        const auto moire_refused = [&](const json& v) {
            json x = wj;
            x[2]["moire"] = v;
            const std::string err = runtime_error_of([&] { masks_from_json(x); });
            if (err.rfind("masks", 0) != 0) std::cerr << "moire refusal: " << err << std::endl;
            return err.rfind("masks", 0) == 0;
        };
        CHECK(moire_refused(-1) && moire_refused(100.5) && moire_refused("40") && moire_refused(nullptr));
        json zero = wj;
        zero[2]["moire"] = 0;   // a 0 written by hand reads as 0
        CHECK(runtime_error_of([&] { masks_from_json(zero); }) == "<no exception>" && masks_from_json(zero)[2].moire == 0);
    }
}

// OTARU's digest in the shape of tools/oracle/dump_precompute.py's digest.json: the keys OTARU knows.
static nlohmann::json digest_json(const otaru::Digested& d) {
    using nlohmann::json;
    const auto mist = [](const otaru::MistSettings& m) {
        return json{{"active", m.active}, {"family", m.family}, {"strength", m.strength},
                    {"spatial_scale", m.spatial_scale}, {"halo_warmth", m.halo_warmth}};
    };
    const auto& sp = d.spatial;
    const auto& st = d.stochastic;
    return json{
        {"gamma_samelayer", d.gamma_samelayer}, {"gamma_r_to_gb", d.gamma_r_to_gb}, {"gamma_g_to_rb", d.gamma_g_to_rb},
        {"gamma_b_to_rg", d.gamma_b_to_rg}, {"dir_amount", d.dir_amount}, {"inhibition_samelayer", d.inhibition_samelayer},
        {"inhibition_interlayer", d.inhibition_interlayer}, {"langmuir_donor_k", d.langmuir_donor_k},
        {"langmuir_receiver_k", d.langmuir_receiver_k}, {"c_filter_neutral", d.c_filter_neutral},
        {"m_filter_neutral", d.m_filter_neutral}, {"y_filter_neutral", d.y_filter_neutral},
        {"enlarger_illuminant", d.enlarger_illuminant},
        {"print_exposure_compensation", d.print_exposure_compensation},
        {"normalize_print_exposure", d.normalize_print_exposure}, {"preflash_exposure", d.preflash_exposure},
        {"spatial",
         json{{"film_format_mm", sp.film_format_mm}, {"halation_active", sp.halation_active},
              {"scatter_amount", sp.scatter_amount}, {"scatter_spatial_scale", sp.scatter_spatial_scale},
              {"scatter_core_um", sp.scatter_core_um}, {"scatter_tail_um", sp.scatter_tail_um},
              {"scatter_tail_weight", sp.scatter_tail_weight}, {"halation_amount", sp.halation_amount},
              {"halation_spatial_scale", sp.halation_spatial_scale}, {"halation_strength", sp.halation_strength},
              {"halation_first_sigma_um", sp.halation_first_sigma_um}, {"halation_n_bounces", sp.halation_n_bounces},
              {"halation_bounce_decay", sp.halation_bounce_decay}, {"halation_renormalize", sp.halation_renormalize},
              {"boost_ev", sp.boost_ev}, {"boost_range", sp.boost_range}, {"protect_ev", sp.protect_ev},
              {"lens_blur_um", sp.lens_blur_um}, {"dir_diffusion_size_um", sp.dir_diffusion_size_um},
              {"dir_diffusion_tail_um", sp.dir_diffusion_tail_um},
              {"dir_diffusion_tail_weight", sp.dir_diffusion_tail_weight}, {"mist", mist(sp.mist)},
              {"enlarger_mist", mist(sp.enlarger_mist)}, {"scanner_lens_blur", sp.scanner_lens_blur},
              {"unsharp_sigma", sp.unsharp_sigma}, {"unsharp_amount", sp.unsharp_amount}}},
        {"stochastic",
         json{{"grain_active", st.grain_active}, {"seed", st.seed}, {"rms_granularity", st.rms_granularity},
              {"density_min", st.density_min}, {"uniformity", st.uniformity},
              {"particle_scale_sublayers", st.particle_scale_sublayers}, {"blur", st.blur},
              {"blur_dye_clouds_um", st.blur_dye_clouds_um}, {"mult_usm_sigma", st.mult_usm_sigma},
              {"mult_usm_amount", st.mult_usm_amount}, {"glare_active", st.glare_active},
              {"glare_percent", st.glare_percent}, {"glare_roughness", st.glare_roughness},
              {"glare_blur", st.glare_blur}}},
    };
}

// ours against golden, key by key: numbers within 1e-12, strings and booleans exact, arrays element by element (the
// same length), objects both ways. Each difference prints one line ("digest key <path>: ours .. golden ..",
// "missing in golden: <path>", "extra in golden: <path>") and counts as a failed CHECK.
static void compare_digest(const std::string& path, const nlohmann::json& ours, const nlohmann::json& golden) {
    const auto at = [&](const std::string& k) { return path.empty() ? k : path + "." + k; };
    if (ours.is_object() && golden.is_object()) {
        for (const auto& [k, v] : ours.items()) {
            if (!golden.contains(k)) std::cout << "missing in golden: " << at(k) << '\n';
            CHECK(golden.contains(k));
            if (golden.contains(k)) compare_digest(at(k), v, golden.at(k));
        }
        for (const auto& [k, v] : golden.items()) {
            if (!ours.contains(k)) std::cout << "extra in golden: " << at(k) << '\n';
            CHECK(ours.contains(k));
        }
        return;
    }
    if (ours.is_array() && golden.is_array() && ours.size() == golden.size()) {
        for (size_t i = 0; i < ours.size(); ++i) compare_digest(path + "[" + std::to_string(i) + "]", ours[i], golden[i]);
        return;
    }
    const bool same = ours.is_number() && golden.is_number()
                          ? std::abs(ours.get<double>() - golden.get<double>()) <= 1e-12
                          : ours == golden;
    if (!same) std::cout << "digest key " << path << ": ours " << ours.dump() << " golden " << golden.dump() << '\n';
    CHECK(same);
}

static void compare_digest_file(const otaru::Digested& d, const fs::path& golden_json) {
    std::ifstream in(golden_json);
    CHECK(in.good());
    compare_digest("", digest_json(d), nlohmann::json::parse(in));
}

// Digested vs <case>/digest.json from tools/oracle/dump_precompute.py.
static void check_case(const fs::path& dir) {
    const auto name = dir.filename().u8string();
    std::cout << "case " << std::string(name.begin(), name.end()) << '\n';
    compare_digest_file(otaru::digest(otaru::load_render_settings(dir / "settings.json"), otaru::data_dir()),
                        dir / "digest.json");
}

static otaru::RenderSettings with_film(std::string f) {
    otaru::RenderSettings s;
    s.film = std::move(f);
    return s;
}

// Digested of the default settings with only the film changed vs <stock>.json (dump_precompute.py --films): every
// colour film stock, 20.
static void check_films(const fs::path& dir) {
    int films = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() != ".json") continue;
        const auto stock = e.path().stem().u8string();
        std::cout << "film " << std::string(stock.begin(), stock.end()) << '\n';
        const auto d = otaru::digest(with_film(std::string(stock.begin(), stock.end())), otaru::data_dir());
        compare_digest_file(d, e.path());
        otaru::precompute_develop(d);
        ++films;
    }
    std::cout << films << " film digests\n";
    CHECK_EQ(films, 22);   // 20 colour, Double-X and Tri-X (plan 13: dump_precompute.py --films writes every filming stock)
}

// P11-R23 (owner 2026-11-21, "like upstream"): no monotonic guard. Every filming profile in the data develops (digest +
// precompute_develop) at DIR amount 0 and 1, and also at 1.5, where the inversion axis of most films folds back: no
// exception, as upstream's np.interp computes there too.
static void check_dir_every_film() {
    int films = 0, folded = 0;
    for (const auto& e : fs::directory_iterator(otaru::data_dir() / "profiles")) {
        if (e.path().extension() != ".json") continue;
        std::ifstream in(e.path());
        const auto info = nlohmann::json::parse(in).at("info");
        if (info.at("stage") != "filming") continue;
        const auto u = e.path().stem().u8string();
        const std::string stock(u.begin(), u.end());
        for (double amount : {0.0, 1.0, 1.5}) {
            auto s = with_film(stock);
            s.dir_couplers_amount = amount;
            try {
                const auto dev = otaru::precompute_develop(otaru::digest(s, otaru::data_dir()));
                if (amount == 1.5) {   // the axis that folds: dc0 is not increasing in some channel
                    bool down = false;
                    for (size_t c = 0; c < 3; ++c)
                        for (size_t i = 1; i < dev.log_exposure.size(); ++i)
                            down = down || dev.dc0.at(i, c) < dev.dc0.at(i - 1, c);
                    folded += down;
                }
            } catch (const std::exception& ex) {
                std::cerr << "FAIL " << stock << " at DIR amount " << amount << ": " << ex.what() << '\n';
                CHECK(false);
            }
        }
        ++films;
    }
    std::cout << films << " films develop at DIR amount 0, 1 and 1.5; " << folded << " with a reversed dc0 at 1.5\n";
    CHECK_EQ(films, 22);   // 20 colour, Double-X and Tri-X (plan 13)
    CHECK(folded > 0);
}

// Task 6b review (minor 1): each of the 20 numeric DIR values but the tail weight at its top 1e6, alone, on every
// filming profile: precompute_develop does not throw and dc0 is finite. The one NaN upstream also makes: a positive film
// with both inhibitions 0 (c_ref = 0, so K_r = 0 and the receiver Langmuir is 0 / 0, couplers.py:96-99@28bf883).
static void check_dir_extremes() {
    using otaru::RenderSettings;
    const std::vector<std::pair<const char*, std::function<void(RenderSettings&)>>> tops{
        {"dir_couplers_amount", [](RenderSettings& s) { s.dir_couplers_amount = 1e6; }},
        {"dir_inhibition_samelayer", [](RenderSettings& s) { s.dir_inhibition_samelayer = 1e6; }},
        {"dir_inhibition_interlayer", [](RenderSettings& s) { s.dir_inhibition_interlayer = 1e6; }},
        {"dir_gamma_samelayer_r", [](RenderSettings& s) { s.dir_gamma_samelayer_r = 1e6; }},
        {"dir_gamma_samelayer_g", [](RenderSettings& s) { s.dir_gamma_samelayer_g = 1e6; }},
        {"dir_gamma_samelayer_b", [](RenderSettings& s) { s.dir_gamma_samelayer_b = 1e6; }},
        {"dir_gamma_r_to_g", [](RenderSettings& s) { s.dir_gamma_r_to_g = 1e6; }},
        {"dir_gamma_r_to_b", [](RenderSettings& s) { s.dir_gamma_r_to_b = 1e6; }},
        {"dir_gamma_g_to_r", [](RenderSettings& s) { s.dir_gamma_g_to_r = 1e6; }},
        {"dir_gamma_g_to_b", [](RenderSettings& s) { s.dir_gamma_g_to_b = 1e6; }},
        {"dir_gamma_b_to_r", [](RenderSettings& s) { s.dir_gamma_b_to_r = 1e6; }},
        {"dir_gamma_b_to_g", [](RenderSettings& s) { s.dir_gamma_b_to_g = 1e6; }},
        {"dir_langmuir_donor_k_r", [](RenderSettings& s) { s.dir_langmuir_donor_k_r = 1e6; }},
        {"dir_langmuir_donor_k_g", [](RenderSettings& s) { s.dir_langmuir_donor_k_g = 1e6; }},
        {"dir_langmuir_donor_k_b", [](RenderSettings& s) { s.dir_langmuir_donor_k_b = 1e6; }},
        {"dir_langmuir_receiver_k_r", [](RenderSettings& s) { s.dir_langmuir_receiver_k_r = 1e6; }},
        {"dir_langmuir_receiver_k_g", [](RenderSettings& s) { s.dir_langmuir_receiver_k_g = 1e6; }},
        {"dir_langmuir_receiver_k_b", [](RenderSettings& s) { s.dir_langmuir_receiver_k_b = 1e6; }},
        {"dir_diffusion_size_um", [](RenderSettings& s) { s.dir_diffusion_size_um = 1e6; }},
        {"dir_diffusion_tail_um", [](RenderSettings& s) { s.dir_diffusion_tail_um = 1e6; }},
    };
    CHECK_EQ(tops.size(), size_t{20});
    const auto finite = [](const otaru::NdArray& a) {
        return std::all_of(a.data.begin(), a.data.end(), [](double v) { return std::isfinite(v); });
    };
    int films = 0, runs = 0, positive_nan = 0;
    for (const auto& e : fs::directory_iterator(otaru::data_dir() / "profiles")) {
        if (e.path().extension() != ".json") continue;
        std::ifstream in(e.path());
        const auto info = nlohmann::json::parse(in).at("info");
        if (info.at("stage") != "filming") continue;
        const auto u = e.path().stem().u8string();
        const std::string stock(u.begin(), u.end());
        for (const auto& [name, set] : tops) {
            auto s = with_film(stock);
            set(s);
            try {
                const auto dev = otaru::precompute_develop(otaru::digest(s, otaru::data_dir()));
                if (!finite(dev.dc0)) std::cerr << "FAIL " << stock << " " << name << " = 1e6: dc0 not finite\n";
                CHECK(finite(dev.dc0));
            } catch (const std::exception& ex) {
                std::cerr << "FAIL " << stock << " " << name << " = 1e6: " << ex.what() << '\n';
                CHECK(false);
            }
            ++runs;
        }
        auto z = with_film(stock);   // both inhibitions 0
        z.dir_inhibition_samelayer = z.dir_inhibition_interlayer = 0;
        const auto dz = otaru::precompute_develop(otaru::digest(z, otaru::data_dir()));
        if (dz.positive) {
            ++positive_nan;
            CHECK(std::all_of(dz.dc0.data.begin(), dz.dc0.data.end(), [](double v) { return std::isnan(v); }));
        } else {
            CHECK(finite(dz.dc0));
        }
        ++films;
    }
    std::cout << runs << " develops at a DIR value of 1e6 on " << films << " films; " << positive_nan
              << " positive films NaN with both inhibitions 0\n";
    CHECK_EQ(films, 22);   // 20 colour, Double-X and Tri-X (plan 13)
    CHECK(positive_nan > 0);
}

// paper_grade (plan 13b task 3, P13b-R7): the JSON key, digest's check, the grade's pack and print exposure on a paper with
// a grade table, nothing on the others, and paper_grades().
static void check_paper_grade() {
    using otaru::RenderSettings, otaru::digest, otaru::data_dir;
    // paper_grade_json: missing key -> "2"; "00".."5" round-trip; "6", "", "2.5" -> invalid_argument naming "paper_grade"
    CHECK_EQ(otaru::render_settings_from(nlohmann::json::object(), "t").paper_grade, std::string("2"));
    for (const std::string_view g : otaru::kPaperGrades) {
        RenderSettings s;
        s.paper_grade = std::string(g);
        const auto j = otaru::render_settings_json(s);
        CHECK(j.at("paper_grade") == std::string(g));
        CHECK(otaru::render_settings_from(nlohmann::json::parse(j.dump()), "t") == s);
        CHECK_EQ(otaru::paper_grades(data_dir(), "kodak_2302").size(), size_t{0});
    }
    for (const char* bad : {"6", "", "2.5"}) {
        RenderSettings s;
        s.paper_grade = bad;
        std::string what = "<no exception>";
        try {
            digest(s, data_dir());
        } catch (const std::invalid_argument& e) {
            what = e.what();
        } catch (...) {
            what = "<not std::invalid_argument>";
        }
        std::cout << "paper_grade '" << bad << "': " << what << "\n";
        CHECK(what.find("'paper_grade'") != std::string::npos);
    }
    // grades_list
    CHECK(otaru::paper_grades(data_dir(), "ilford_multigrade_iv_rc") ==
          (std::vector<std::string>{"00", "0", "1", "2", "3", "4", "5"}));
    // grade_applies: grade 5 on Multigrade: c 0, m / y the table's, print exposure the setting times the table's; the
    // user's y shift stays in d.s (precompute_printing adds it to the grade's y)
    std::ifstream in(data_dir().parent_path() / "spektralab" / "paper_grades.json");
    const auto table = nlohmann::json::parse(in).at("ilford_multigrade_iv_rc").at("grades");
    for (const std::string_view g : otaru::kPaperGrades) {
        RenderSettings s;
        s.film = "kodak_tri_x_400";
        s.print = "ilford_multigrade_iv_rc";
        s.paper_grade = std::string(g);
        s.print_exposure = 1.3;
        s.y_filter_shift = 10;
        const auto d = digest(s, data_dir());
        const auto& row = table.at(std::string(g));
        CHECK_EQ(d.c_filter_neutral, 0.0);
        CHECK_EQ(d.m_filter_neutral, row.at("m_filter_neutral").get<double>());
        CHECK_EQ(d.y_filter_neutral, row.at("y_filter_neutral").get<double>());
        CHECK_EQ(d.s.print_exposure, 1.3 * row.at("print_exposure").get<double>());
        CHECK_EQ(d.s.y_filter_shift, 10.0);
    }
    // grade_ignored: on kodak_portra_endura and kodak_2302 every paper_grade gives the same Digested
    for (const auto& [film, print] : {std::pair{"kodak_portra_400", "kodak_portra_endura"}, std::pair{"kodak_doublex", "kodak_2302"}}) {
        RenderSettings s;
        s.film = film;
        s.print = print;
        const auto d2 = digest(s, data_dir());
        for (const std::string_view g : otaru::kPaperGrades) {
            s.paper_grade = std::string(g);
            auto d = digest(s, data_dir());
            CHECK(d.c_filter_neutral == d2.c_filter_neutral && d.m_filter_neutral == d2.m_filter_neutral &&
                  d.y_filter_neutral == d2.y_filter_neutral);
            d.s.paper_grade = "2";
            CHECK(d.s == d2.s);   // print_exposure included
        }
    }
}

int main(int argc, char** argv) {
    auto d = otaru::digest(otaru::RenderSettings{}, otaru::data_dir());   // Portra 400 -> Endura
    // film_presets: representative rows of couplers.toml (_apply_couplers_preset, params_builder.py:259-300@28bf883)
    using otaru::Vec3, otaru::digest, otaru::data_dir, otaru::RenderSettings;
    CHECK(digest(with_film("kodak_portra_400"), data_dir()).gamma_samelayer == (Vec3{0.5159, 0.5934, 0.2829}));
    CHECK(digest(with_film("kodak_vision3_500t"), data_dir()).gamma_samelayer == (Vec3{0.4601, 0.4433, 0.4414}));   // T: tungsten
    CHECK(digest(with_film("kodak_verita_200d"), data_dir()).gamma_samelayer == (Vec3{0.5456, 0.5434, 0.3766}));    // cine D55: daylight
    CHECK(digest(with_film("fujifilm_velvia_100"), data_dir()).gamma_samelayer == (Vec3{0.2398, 0.0662, 0.1440}));
    CHECK_EQ(digest(RenderSettings{}, data_dir()).spatial.dir_diffusion_tail_weight, 0.03);
    // dir_amount (P11-R10): film_render.dir_couplers.amount from the setting, 1 by default
    CHECK_EQ(d.dir_amount, 1.0);
    {
        RenderSettings s; s.dir_couplers_amount = 0.5;
        CHECK_EQ(digest(s, data_dir()).dir_amount, 0.5);
    }
    // P11-R23: the other DIR values from the settings; a set gamma over the film's preset, the others the preset;
    // reset_dir_gammas unsets all nine; dir_gamma_preset by name is digest's preset.
    {
        RenderSettings s;
        s.film = "fujifilm_velvia_100";
        s.dir_couplers_active = false;
        s.dir_inhibition_samelayer = 0.8;
        s.dir_inhibition_interlayer = 1.4;
        s.dir_gamma_samelayer_g = 0.3;
        s.dir_gamma_b_to_r = 0.0;
        s.dir_langmuir_donor_k_b = 0.25;
        s.dir_langmuir_receiver_k_r = 0.5;
        s.dir_diffusion_size_um = 40;
        s.dir_diffusion_tail_um = 150;
        s.dir_diffusion_tail_weight = 0.1;
        const auto dd = digest(s, data_dir());
        CHECK(!dd.dir_active && dd.inhibition_samelayer == 0.8 && dd.inhibition_interlayer == 1.4);
        CHECK(dd.gamma_samelayer == (Vec3{0.2398, 0.3, 0.1440}));   // velvia's row, G set
        CHECK(dd.gamma_b_to_rg == (otaru::Vec2{0.0, 0.1413}));
        CHECK(dd.gamma_r_to_gb == (otaru::Vec2{0.0707, 0.2367}));
        CHECK(dd.langmuir_donor_k == (Vec3{1, 1, 0.25}) && dd.langmuir_receiver_k == (Vec3{0.5, 1, 1}));
        CHECK(dd.spatial.dir_diffusion_size_um == 40 && dd.spatial.dir_diffusion_tail_um == 150 &&
              dd.spatial.dir_diffusion_tail_weight == 0.1);
        s.spatial_effects = false;   // deactivate_spatial_effects: the size 0, the tail kept
        CHECK(digest(s, data_dir()).spatial.dir_diffusion_size_um == 0);
        otaru::reset_dir_gammas(s);
        CHECK(!s.dir_gamma_samelayer_g && !s.dir_gamma_b_to_r && s.dir_inhibition_samelayer == 0.8);
        CHECK(digest(s, data_dir()).gamma_samelayer == (Vec3{0.2398, 0.0662, 0.1440}));
        const otaru::DirGammas p = otaru::dir_gamma_preset("kodak_vision3_500t", data_dir());
        const auto d500 = digest(with_film("kodak_vision3_500t"), data_dir());
        CHECK(p.samelayer == d500.gamma_samelayer && p.r_to_gb == d500.gamma_r_to_gb && p.g_to_rb == d500.gamma_g_to_rb &&
              p.b_to_rg == d500.gamma_b_to_rg);
        CHECK(runtime_error_of([] { otaru::dir_gamma_preset("..\\x", otaru::data_dir()); }) == "unknown profile '..\\x'");
        // active off: no correction at all (apply_density_correction_dir_couplers returns density_cmy)
        const auto off = otaru::precompute_develop(dd);
        CHECK(off.m_dir == otaru::Mat3{} && !off.donor_langmuir && !off.receiver_langmuir);
        CHECK(off.dc0.data == off.dcn.data);
    }
    CHECK_EQ(d.c_filter_neutral, 0.0);
    CHECK_EQ(d.m_filter_neutral, 51.8405);                                  // 28bf883 database (M7i research 1.1 row 11)
    CHECK_EQ(d.y_filter_neutral, 51.2543);
    // A pair missing from the database prints with (0, 50, 50) (params_builder.py:39, 50-74@28bf883).
    {
        const auto nodb = fs::temp_directory_path() / "otaru_test_settings_nodb";
        fs::remove_all(nodb);
        fs::create_directories(nodb / "profiles");
        fs::create_directories(nodb / "filters");
        for (const char* stock : {"kodak_portra_400", "kodak_portra_endura"})
            fs::copy_file(otaru::data_dir() / "profiles" / (std::string(stock) + ".json"),
                          nodb / "profiles" / (std::string(stock) + ".json"));
        write_text(nodb / "filters" / "neutral_print_filters.json", "{}");
        const auto dn = otaru::digest(otaru::RenderSettings{}, nodb);
        CHECK_EQ(dn.c_filter_neutral, 0.0);
        CHECK_EQ(dn.m_filter_neutral, 50.0);
        CHECK_EQ(dn.y_filter_neutral, 50.0);
        fs::remove_all(nodb);
    }
    CHECK_EQ(d.film.info.stock, "kodak_portra_400");
    CHECK_EQ(d.print.info.stock, "kodak_portra_endura");
    otaru::RenderSettings v; v.film = "fujifilm_velvia_100"; v.scan_film = true;
    auto dv = otaru::digest(v, otaru::data_dir());                          // positive + velvia row; scan_film changes nothing
    CHECK(dv.gamma_samelayer == (Vec3{0.2398, 0.0662, 0.1440}));
    otaru::RenderSettings pv; pv.film = "fujifilm_provia_100f";
    CHECK(otaru::digest(pv, otaru::data_dir()).gamma_b_to_rg[1] == 0.3089);        // couplers.toml provia row
    otaru::RenderSettings e; e.film = "kodak_ektachrome_100";              // positive: defaults.color.positive (= its row)
    CHECK(otaru::digest(e, otaru::data_dir()).gamma_g_to_rb[0] == 0.0496);
    // film_switch (plan 10 task 5, P10-R3, Review Focus 2): the film's grain preset (grain.toml, _apply_grain_preset,
    // params_builder.py:237-257@28bf883), its RMS times grain_rms_scale and its uniformity plus the offset, each channel
    // clipped to 0..1; a film missing from grain.toml keeps the GrainParams defaults; the multiplicative unsharp mask
    // follows the spatial switch.
    {
        RenderSettings s; s.grain_rms_scale = 1.5; s.grain_uniformity_offset = -0.03;
        s.film = "kodak_vision3_500t";
        const auto st = digest(s, data_dir()).stochastic;
        CHECK(st.rms_granularity == (Vec3{9.0 * 1.5, 13.0 * 1.5, 30.0 * 1.5}));
        CHECK_NEAR(st.uniformity[0], 0.93 - 0.03, 1e-15); CHECK_NEAR(st.uniformity[2], 0.99 - 0.03, 1e-15);
        CHECK(st.density_min == (Vec3{0.12, 0.10, 0.35}) && st.particle_scale_sublayers == (Vec3{1.0, 0.3, 0.25}));
        s.grain_uniformity_offset = 0.05;
        CHECK(digest(s, data_dir()).stochastic.uniformity[2] == 1.0);                  // 0.99 + 0.05 clipped
        s.film = "kodak_verita_200d"; s.grain_uniformity_offset = 0;                  // not in grain.toml: schema defaults
        const auto sv = digest(s, data_dir()).stochastic;
        CHECK(sv.rms_granularity == (Vec3{6 * 1.5, 8 * 1.5, 10 * 1.5}));
        CHECK(sv.particle_scale_sublayers == (Vec3{1.0, 0.5, 0.25}) && sv.uniformity == (Vec3{0.97, 0.97, 0.97}));
        s.grain_uniformity_offset = -1;                                               // clipped at 0
        CHECK(digest(s, data_dir()).stochastic.uniformity == (Vec3{0, 0, 0}));
        RenderSettings off; off.spatial_effects = false;
        CHECK_EQ(digest(off, data_dir()).stochastic.mult_usm_amount, 0.0);
        CHECK_EQ(digest(RenderSettings{}, data_dir()).stochastic.mult_usm_amount, 1.5);
        CHECK_EQ(digest(RenderSettings{}, data_dir()).stochastic.mult_usm_sigma, 0.7);
    }
    // The process-wide profile cache of digest(): each name gives its own profile, again and again.
    {
        otaru::RenderSettings g; g.film = "kodak_gold_200";
        const auto dg = otaru::digest(g, otaru::data_dir());
        const auto d2 = otaru::digest(otaru::RenderSettings{}, otaru::data_dir());
        CHECK_EQ(dg.film.info.stock, "kodak_gold_200");
        CHECK_EQ(d2.film.info.stock, "kodak_portra_400");
        CHECK(dg.film.data.log_sensitivity.data != d.film.data.log_sensitivity.data);
        CHECK(d2.film.data.log_sensitivity.data == d.film.data.log_sensitivity.data);
        CHECK(d2.print.data.density_curves.data == d.print.data.density_curves.data);
        CHECK_EQ(d2.m_filter_neutral, d.m_filter_neutral);
        CHECK_EQ(d2.y_filter_neutral, d.y_filter_neutral);
    }

    // load_render_settings: keys = field names, missing keys keep defaults, unknown keys throw.
    auto tmp = fs::temp_directory_path() / "otaru_test_settings";
    fs::create_directories(tmp);
    write_text(tmp / "empty.json", "{}");
    CHECK(otaru::load_render_settings(tmp / "empty.json") == otaru::RenderSettings{});
    write_text(tmp / "all.json", R"({"film": "kodak_ektar_100", "print": "kodak_2383", "scan_film": true,
        "auto_exposure": false, "exposure_ev": 0.5, "film_exposure_ev": 1.0, "print_exposure": 1.2,
        "y_filter_shift": 5, "m_filter_shift": -3.0, "output_space": "Display P3"})");
    auto a = otaru::load_render_settings(tmp / "all.json");
    CHECK_EQ(a.film, "kodak_ektar_100");
    CHECK_EQ(a.print, "kodak_2383");
    CHECK_EQ(a.scan_film, true);
    CHECK_EQ(a.invert, false);   // plan 29 task 4: no "invert" key is Invert off (the negative scan of before)
    CHECK_EQ(a.auto_exposure, false);
    CHECK_EQ(a.exposure_ev, 0.5);
    CHECK_EQ(a.film_exposure_ev, 1.0);
    CHECK_EQ(a.print_exposure, 1.2);
    CHECK_EQ(a.y_filter_shift, 5.0);
    CHECK_EQ(a.m_filter_shift, -3.0);
    CHECK_EQ(a.output_space, "Display P3");
    // Spatial settings: library defaults (research A.2, A.3), then every new key through the JSON.
    {
        const otaru::RenderSettings d0;
        CHECK(d0.spatial_effects && d0.halation_active);
        CHECK_EQ(d0.film_format_mm, 35.0);
        CHECK_EQ(d0.halation_amount, 1.0);
        CHECK_EQ(d0.halation_spatial_scale, 1.0);
        CHECK_EQ(d0.boost_ev, 0.0);
        CHECK_EQ(d0.boost_range, 0.3);
        CHECK_EQ(d0.protect_ev, 4.0);
        CHECK_EQ(d0.lens_blur_um, 0.0);
        CHECK(d0.mist == otaru::MistSettings{} && d0.enlarger_mist == otaru::MistSettings{});
        CHECK_EQ(d0.mist.family, "black_pro_mist");
        CHECK_EQ(d0.mist.strength, 0.5);
        CHECK_EQ(d0.scanner_lens_blur, 0.0);
        CHECK_EQ(d0.unsharp_sigma, 0.7);
        CHECK_EQ(d0.unsharp_amount, 0.7);
    }
    // Stochastic settings (P4-R1, P4-R3, P4-R5): library defaults, then every key through the JSON.
    {
        const otaru::RenderSettings d0;
        CHECK(d0.stochastic_effects && d0.grain_active && d0.glare_active);
        CHECK_EQ(d0.grain_seed, 0u);
        CHECK_EQ(d0.grain_rms_scale, 1.0);            // P10-R3: x the film's RMS
        CHECK_EQ(d0.grain_uniformity_offset, 0.0);    // + the film's uniformity
        CHECK_EQ(d0.grain_blur, 0.89);                // params_schema.py:99@28bf883
        CHECK_EQ(d0.grain_blur_dye_clouds_um, 2.0);   // params_schema.py:103@28bf883
        CHECK_EQ(d0.glare_percent, 0.03);
        CHECK_EQ(d0.glare_roughness, 0.7);
        CHECK_EQ(d0.glare_blur, 0.5);
    }
    write_text(tmp / "stochastic.json", R"({"stochastic_effects": false, "grain_seed": 4294967295, "grain_active": false,
        "grain_rms_scale": 0.5, "grain_uniformity_offset": -0.2, "grain_blur": 1.5,
        "grain_blur_dye_clouds_um": 2.5, "glare_active": false, "glare_percent": 0.1, "glare_roughness": 0.2,
        "glare_blur": 1.25})");
    {
        const auto st = otaru::load_render_settings(tmp / "stochastic.json");
        CHECK_EQ(st.stochastic_effects, false);
        CHECK_EQ(st.grain_seed, 4294967295u);
        CHECK_EQ(st.grain_active, false);
        CHECK_EQ(st.grain_rms_scale, 0.5);
        CHECK_EQ(st.grain_uniformity_offset, -0.2);
        CHECK_EQ(st.grain_blur, 1.5);
        CHECK_EQ(st.grain_blur_dye_clouds_um, 2.5);
        CHECK_EQ(st.glare_active, false);
        CHECK_EQ(st.glare_percent, 0.1);
        CHECK_EQ(st.glare_roughness, 0.2);
        CHECK_EQ(st.glare_blur, 1.25);
    }
    write_text(tmp / "spatial.json", R"({"spatial_effects": false, "film_format_mm": 60, "halation_active": false,
        "halation_amount": 2, "halation_spatial_scale": 3, "boost_ev": 1.5, "boost_range": 0.4, "protect_ev": 5,
        "lens_blur_um": 12, "mist_active": true, "mist_family": "cinebloom", "mist_strength": 1.25,
        "mist_spatial_scale": 2, "mist_halo_warmth": -0.5, "enlarger_mist_active": true,
        "enlarger_mist_family": "glimmerglass", "enlarger_mist_strength": 0.25, "enlarger_mist_spatial_scale": 4,
        "enlarger_mist_halo_warmth": 0.75, "scanner_lens_blur": 1.5, "unsharp_sigma": 1.1, "unsharp_amount": 0.9})");
    {
        const auto sp = otaru::load_render_settings(tmp / "spatial.json");
        CHECK_EQ(sp.spatial_effects, false);
        CHECK_EQ(sp.film_format_mm, 60.0);
        CHECK_EQ(sp.halation_active, false);
        CHECK_EQ(sp.halation_amount, 2.0);
        CHECK_EQ(sp.halation_spatial_scale, 3.0);
        CHECK_EQ(sp.boost_ev, 1.5);
        CHECK_EQ(sp.boost_range, 0.4);
        CHECK_EQ(sp.protect_ev, 5.0);
        CHECK_EQ(sp.lens_blur_um, 12.0);
        CHECK(sp.mist == (otaru::MistSettings{true, "cinebloom", 1.25, 2.0, -0.5}));
        CHECK(sp.enlarger_mist == (otaru::MistSettings{true, "glimmerglass", 0.25, 4.0, 0.75}));
        CHECK_EQ(sp.scanner_lens_blur, 1.5);
        CHECK_EQ(sp.unsharp_sigma, 1.1);
        CHECK_EQ(sp.unsharp_amount, 0.9);
    }
    // Bad settings files: every failure is a std::runtime_error naming the file (and the key when there is one).
    auto load_error = [&](const std::string& file, const std::string& text) {
        write_text(tmp / file, text);
        return runtime_error_of([&] { otaru::load_render_settings(tmp / file); });
    };
    auto names = [](const std::string& msg, const std::string& part) { return msg.find(part) != std::string::npos; };
    const auto unknown = load_error("unknown.json", R"({"film": "kodak_ektar_100", "flim": "x"})");
    CHECK(names(unknown, "unknown.json") && names(unknown, "unknown render setting 'flim'"));
    const auto type = load_error("type.json", R"({"scan_film": 1})");
    CHECK(names(type, "type.json") && names(type, "'scan_film'"));
    const auto bogus = load_error("bogus.json", R"({"mist_bogus": 1})");
    CHECK(names(bogus, "bogus.json") && names(bogus, "unknown render setting 'mist_bogus'"));
    CHECK(names(load_error("bogus2.json", R"({"enlarger_mist_bogus": 1})"), "unknown render setting 'enlarger_mist_bogus'"));
    for (const char* bad : {"-1", "4294967296", "1.5", "\"7\"", "true"}) {
        const auto m = load_error("seed.json", std::string(R"({"grain_seed": )") + bad + "}");
        CHECK(names(m, "seed.json") && names(m, "'grain_seed'"));
    }
    CHECK(names(load_error("uni.json", R"({"grain_uniformity": [0.97, 0.99, 0.97]})"), "unknown render setting 'grain_uniformity'"));
    CHECK(names(load_error("area.json", R"({"grain_particle_area_um2": 0.2})"), "unknown render setting 'grain_particle_area_um2'"));
    CHECK(names(load_error("null.json", "null"), "null.json"));
    CHECK(names(load_error("array.json", "[]"), "array.json"));
    CHECK(names(load_error("syntax.json", R"({"film": )"), "syntax.json"));
    fs::remove_all(tmp);
    check_settings_json();
    check_curves_json();
    check_edit_json();
    check_marks_json();
    check_geometry_json();
    check_lens_json();
    check_lens_manual_json();
    check_transform_json();
    check_masks_roundtrip();
    check_paper_grade();

    // Profile names must be bundled profiles: no paths reach the filesystem (P2-R6).
    auto digest_error = [](const std::string& film, const std::string& print) {
        otaru::RenderSettings s;
        s.film = film;
        s.print = print;
        return runtime_error_of([&] { otaru::digest(s, otaru::data_dir()); });
    };
    CHECK_EQ(digest_error("..\\..\\x", "kodak_portra_endura"), "unknown profile '..\\..\\x'");
    CHECK_EQ(digest_error("kodak_portra_400/../kodak_portra_400", "kodak_portra_endura"),
             "unknown profile 'kodak_portra_400/../kodak_portra_400'");
    CHECK_EQ(digest_error("kodak_portra_400", "no_such_paper"), "unknown profile 'no_such_paper'");

    // Non-finite and out-of-range settings: std::invalid_argument naming the field (P2-R15).
    auto range_error = [](const std::function<void(otaru::RenderSettings&)>& change) -> std::string {
        otaru::RenderSettings s;
        change(s);
        try {
            otaru::digest(s, otaru::data_dir());
        } catch (const std::invalid_argument& e) {
            return e.what();
        } catch (...) {
            return "<not a std::invalid_argument>";
        }
        return "<no exception>";
    };
    // P13-R4: camera_filter is one of kCameraFilters; any other name is an out-of-range setting
    CHECK(names(range_error([](auto& s) { s.camera_filter = "hoya_x2"; }), "'camera_filter'"));
    CHECK(names(range_error([](auto& s) { s.camera_filter = ""; }), "'camera_filter'"));
    for (const std::string_view f : otaru::kCameraFilters)
        CHECK_EQ(range_error([&](auto& s) { s.camera_filter = std::string(f); }), "<no exception>");
    CHECK(names(range_error([](auto& s) { s.film_exposure_ev = 2000; }), "'film_exposure_ev'"));
    CHECK(names(range_error([](auto& s) { s.exposure_ev = std::nan(""); }), "'exposure_ev'"));
    CHECK(names(range_error([](auto& s) { s.ae_ev = 21; }), "'ae_ev'"));   // P11-R7: |ae_ev| <= 20
    CHECK(names(range_error([](auto& s) { s.ae_ev = -21; }), "'ae_ev'"));
    CHECK_EQ(range_error([](auto& s) { s.ae_ev = -20; }), "<no exception>");
    // P11-R23: the DIR couplers take upstream's lower bounds (params_manifest.py:146-230@28bf883) and its spin boxes'
    // top 1,000,000 (Task 6b review): below the bound, above 1e6, NaN or inf is refused, the bound and 1e6 pass; the
    // tail weight is 0..1.
    {
        struct Low { const char* name; double lo; std::function<void(otaru::RenderSettings&, double)> set; };
        const std::vector<Low> lows{
            {"dir_couplers_amount", 0, [](auto& s, double v) { s.dir_couplers_amount = v; }},
            {"dir_inhibition_samelayer", 0, [](auto& s, double v) { s.dir_inhibition_samelayer = v; }},
            {"dir_inhibition_interlayer", 0, [](auto& s, double v) { s.dir_inhibition_interlayer = v; }},
            {"dir_gamma_samelayer_r", 0, [](auto& s, double v) { s.dir_gamma_samelayer_r = v; }},
            {"dir_gamma_samelayer_g", 0, [](auto& s, double v) { s.dir_gamma_samelayer_g = v; }},
            {"dir_gamma_samelayer_b", 0, [](auto& s, double v) { s.dir_gamma_samelayer_b = v; }},
            {"dir_gamma_r_to_g", 0, [](auto& s, double v) { s.dir_gamma_r_to_g = v; }},
            {"dir_gamma_r_to_b", 0, [](auto& s, double v) { s.dir_gamma_r_to_b = v; }},
            {"dir_gamma_g_to_r", 0, [](auto& s, double v) { s.dir_gamma_g_to_r = v; }},
            {"dir_gamma_g_to_b", 0, [](auto& s, double v) { s.dir_gamma_g_to_b = v; }},
            {"dir_gamma_b_to_r", 0, [](auto& s, double v) { s.dir_gamma_b_to_r = v; }},
            {"dir_gamma_b_to_g", 0, [](auto& s, double v) { s.dir_gamma_b_to_g = v; }},
            {"dir_langmuir_donor_k_r", 0.1, [](auto& s, double v) { s.dir_langmuir_donor_k_r = v; }},
            {"dir_langmuir_donor_k_g", 0.1, [](auto& s, double v) { s.dir_langmuir_donor_k_g = v; }},
            {"dir_langmuir_donor_k_b", 0.1, [](auto& s, double v) { s.dir_langmuir_donor_k_b = v; }},
            {"dir_langmuir_receiver_k_r", 0.1, [](auto& s, double v) { s.dir_langmuir_receiver_k_r = v; }},
            {"dir_langmuir_receiver_k_g", 0.1, [](auto& s, double v) { s.dir_langmuir_receiver_k_g = v; }},
            {"dir_langmuir_receiver_k_b", 0.1, [](auto& s, double v) { s.dir_langmuir_receiver_k_b = v; }},
            {"dir_diffusion_size_um", 0, [](auto& s, double v) { s.dir_diffusion_size_um = v; }},
            {"dir_diffusion_tail_um", 0, [](auto& s, double v) { s.dir_diffusion_tail_um = v; }},
        };
        CHECK_EQ(lows.size(), size_t{20});   // with active and the tail weight: the 22 values
        for (const auto& r : lows) {
            const std::string quoted = std::string("'") + r.name + "'";
            for (const double ok : {r.lo, 1e6}) CHECK_EQ(range_error([&](auto& s) { r.set(s, ok); }), "<no exception>");
            for (const double bad : {r.lo - 1e-9, 1e6 + 1e-3, std::nan(""), HUGE_VAL}) {
                const auto msg = range_error([&](auto& s) { r.set(s, bad); });
                if (!names(msg, quoted)) std::cerr << "range check missing for " << r.name << ": " << msg << "\n";
                CHECK(names(msg, quoted));
            }
        }
        for (const double ok : {0.0, 1.0})
            CHECK_EQ(range_error([&](auto& s) { s.dir_diffusion_tail_weight = ok; }), "<no exception>");
        for (const double bad : {-1e-9, 1 + 1e-9, std::nan("")})
            CHECK(names(range_error([&](auto& s) { s.dir_diffusion_tail_weight = bad; }), "'dir_diffusion_tail_weight'"));
        CHECK_EQ(range_error([](auto& s) { s.dir_couplers_active = false; }), "<no exception>");
    }
    CHECK(names(range_error([](auto& s) { s.print_exposure = 0; }), "'print_exposure'"));
    CHECK_EQ(range_error([](auto&) {}), "<no exception>");   // the defaults pass

    // P3-R6: bounds pass; beyond a bound or NaN throws std::invalid_argument naming the field.
    {
        struct Range { const char* name; double lo, hi; std::function<void(otaru::RenderSettings&, double)> set; };
        const std::vector<Range> ranges{
            {"film_format_mm", 8, 120, [](auto& s, double v) { s.film_format_mm = v; }},
            {"halation_amount", 0, 10, [](auto& s, double v) { s.halation_amount = v; }},
            {"halation_spatial_scale", 0, 10, [](auto& s, double v) { s.halation_spatial_scale = v; }},
            {"boost_ev", 0, 10, [](auto& s, double v) { s.boost_ev = v; }},
            {"boost_range", 0, 1, [](auto& s, double v) { s.boost_range = v; }},
            {"protect_ev", 0, 20, [](auto& s, double v) { s.protect_ev = v; }},
            {"lens_blur_um", 0, 1000, [](auto& s, double v) { s.lens_blur_um = v; }},
            {"mist_strength", 0, 2, [](auto& s, double v) { s.mist.strength = v; }},
            {"enlarger_mist_strength", 0, 2, [](auto& s, double v) { s.enlarger_mist.strength = v; }},
            {"mist_spatial_scale", 0, 10, [](auto& s, double v) { s.mist.spatial_scale = v; }},
            {"enlarger_mist_spatial_scale", 0, 10, [](auto& s, double v) { s.enlarger_mist.spatial_scale = v; }},
            {"mist_halo_warmth", -1.5, 1.5, [](auto& s, double v) { s.mist.halo_warmth = v; }},
            {"enlarger_mist_halo_warmth", -1.5, 1.5, [](auto& s, double v) { s.enlarger_mist.halo_warmth = v; }},
            {"scanner_lens_blur", 0, 50, [](auto& s, double v) { s.scanner_lens_blur = v; }},
            {"unsharp_sigma", 0, 50, [](auto& s, double v) { s.unsharp_sigma = v; }},
            {"unsharp_amount", 0, 10, [](auto& s, double v) { s.unsharp_amount = v; }},
        };
        // P4 and P10-R3: stochastic ranges (grain_rms_scale is open at 0).
        const std::vector<Range> stochastic_ranges{
            {"grain_uniformity_offset", -1, 1, [](auto& s, double v) { s.grain_uniformity_offset = v; }},
            {"grain_blur", 0, 10, [](auto& s, double v) { s.grain_blur = v; }},
            {"grain_blur_dye_clouds_um", 0, 50, [](auto& s, double v) { s.grain_blur_dye_clouds_um = v; }},
            {"glare_percent", 0, 1, [](auto& s, double v) { s.glare_percent = v; }},
            {"glare_roughness", 0, 1, [](auto& s, double v) { s.glare_roughness = v; }},
            {"glare_blur", 0, 10, [](auto& s, double v) { s.glare_blur = v; }},
            {"grain_rms_scale", 1e-9, 10, [](auto& s, double v) { s.grain_rms_scale = v; }},
        };
        for (const auto& r : stochastic_ranges) {
            const std::string quoted = std::string("'") + r.name + "'";
            for (const double ok : {r.lo, r.hi}) CHECK_EQ(range_error([&](auto& s) { r.set(s, ok); }), "<no exception>");
            for (const double bad : {r.lo - 1e-9, r.hi + 1e-6, std::nan(""), HUGE_VAL}) {
                if (r.lo == 1e-9 && bad == r.lo - 1e-9) continue;
                CHECK(names(range_error([&](auto& s) { r.set(s, bad); }), quoted));
            }
        }
        CHECK(names(range_error([](auto& s) { s.grain_rms_scale = 0; }), "'grain_rms_scale'"));
        CHECK(names(range_error([](auto& s) { s.grain_rms_scale = -1; }), "'grain_rms_scale'"));
        for (const auto& r : ranges) {
            const std::string quoted = std::string("'") + r.name + "'";
            for (const double ok : {r.lo, r.hi}) CHECK_EQ(range_error([&](auto& s) { r.set(s, ok); }), "<no exception>");
            for (const double bad : {r.lo - 1e-6, r.hi + 1e-6, std::nan(""), HUGE_VAL}) {
                const auto msg = range_error([&](auto& s) { r.set(s, bad); });
                if (!names(msg, quoted)) std::cerr << "range check missing for " << r.name << ": " << msg << "\n";
                CHECK(names(msg, quoted));
            }
        }
        auto family_error = [&](bool enlarger, bool active) {
            otaru::RenderSettings s;
            (enlarger ? s.enlarger_mist : s.mist) = otaru::MistSettings{active, "nope", 0.5, 1.0, 0.0};
            return runtime_error_of([&] { otaru::digest(s, otaru::data_dir()); });
        };
        CHECK_EQ(family_error(false, false), "unknown mist family 'nope'");   // checked even when off
        CHECK_EQ(family_error(true, true), "unknown mist family 'nope'");
        for (const char* fam : {"black_pro_mist", "pro_mist", "glimmerglass", "cinebloom"}) {
            otaru::RenderSettings s;
            s.mist.family = fam;
            otaru::digest(s, otaru::data_dir());
        }
    }

    // SpatialDigest without goldens: the halation preset of the film, the boost surviving "spatial off".
    {
        otaru::RenderSettings s;                                      // Portra 400: still / strong -> (0.015, 0.005, 0)
        const auto on = otaru::digest(s, otaru::data_dir()).spatial;
        CHECK(on.halation_active);
        CHECK_EQ(on.halation_strength[0], 0.015);
        CHECK_EQ(on.halation_first_sigma_um[0], 65.0);
        CHECK_EQ(on.dir_diffusion_size_um, 20.0);
        CHECK_EQ(on.unsharp_sigma, 0.7);
        s.spatial_effects = false;
        s.boost_ev = 2;
        s.mist.active = true;
        const auto off = otaru::digest(s, otaru::data_dir()).spatial;
        CHECK(!off.halation_active && !off.mist.active);
        CHECK_EQ(off.halation_first_sigma_um[0], 0.0);
        CHECK_EQ(off.scatter_core_um[1], 0.0);
        CHECK_EQ(off.halation_strength[0], 0.015);                      // not zeroed by spektrafilm
        CHECK_EQ(off.boost_ev, 2.0);
        CHECK_EQ(off.unsharp_amount, 0.0);
        CHECK_EQ(off.dir_diffusion_size_um, 0.0);
    }

    // StochasticDigest without goldens: off switch, spatial switch, the Portra 400 preset (grain.toml
    // defaults.color.negative and its row).
    {
        otaru::RenderSettings s;
        s.grain_seed = 77;
        const auto on = otaru::digest(s, otaru::data_dir()).stochastic;
        CHECK(on.grain_active && on.glare_active);
        CHECK_EQ(on.seed, 77u);
        CHECK(on.rms_granularity == (otaru::Vec3{4.5, 4.5, 4.5}));
        CHECK(on.particle_scale_sublayers == (otaru::Vec3{1.0, 0.4, 0.25}));
        CHECK(on.uniformity == (otaru::Vec3{0.97, 0.97, 0.97}));
        CHECK(on.density_min == (otaru::Vec3{0.03, 0.03, 0.03}));
        CHECK_EQ(on.blur, 0.89);
        CHECK_EQ(on.blur_dye_clouds_um, 2.0);
        CHECK_EQ(on.glare_blur, 0.5);
        s.spatial_effects = false;                                    // blurs and the unsharp mask go, noise stays
        const auto ns = otaru::digest(s, otaru::data_dir()).stochastic;
        CHECK(ns.grain_active && ns.glare_active);
        CHECK_EQ(ns.blur, 0.0);
        CHECK_EQ(ns.blur_dye_clouds_um, 0.0);
        CHECK_EQ(ns.mult_usm_amount, 0.0);
        CHECK_EQ(ns.glare_blur, 0.0);
        CHECK(ns.rms_granularity == on.rms_granularity);
        s.stochastic_effects = false;
        const auto off = otaru::digest(s, otaru::data_dir()).stochastic;
        CHECK(!off.grain_active && !off.glare_active);
    }

    // probe_no_masks (plan 24, P24-R10): the eyedroppers read the global picture, so pick_probe drops the masks (and keeps the rest)
    {
        otaru::RenderSettings s;
        otaru::Mask m;
        m.id = 1;
        m.edit.brightness = 20;
        otaru::MaskPart p;
        p.id = 2, p.kind = otaru::PartKind::radial;
        m.parts = {p};
        s.masks = {m};
        s.exposure_ev = 0.4;
        const otaru::RenderSettings probe = otaru::pick_probe(s);
        std::cout << "probe_no_masks: masks " << s.masks.size() << " -> " << probe.masks.size() << "\n";
        CHECK(probe.masks.empty() && probe.exposure_ev == 0.4);
        otaru::RenderSettings bare = s;
        bare.masks.clear();
        CHECK(probe == otaru::pick_probe(bare));
    }

    // Goldens (ARGS: tools/oracle/dump_precompute.py output folder, one sub-folder per case; then its --films folder).
    if (argc < 2) {
        std::cout << "SKIP golden digest checks: no golden folder argument (OTARU_ORACLE_PYTHON not set)\n";
        return check_result();
    }
    const fs::path goldens = argv[1];
    int cases = 0;
    for (const auto& e : fs::directory_iterator(goldens)) {
        if (!e.is_directory()) continue;
        check_case(e.path());
        ++cases;
    }
    CHECK(cases > 0);
    check_dir_every_film();
    check_dir_extremes();
    if (argc > 2) check_films(argv[2]);   // ARGS: ... <dump_precompute.py --films folder>
    // The default case differs from RenderSettings{} only in auto_exposure, spatial_effects and stochastic_effects (C++ and Python defaults agree).
    otaru::RenderSettings def; def.auto_exposure = false; def.spatial_effects = false; def.stochastic_effects = false;
    CHECK(otaru::load_render_settings(goldens / "portra400_endura" / "settings.json") == def);
    return check_result();
}
