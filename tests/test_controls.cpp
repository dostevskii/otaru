// controls: the adjustment panel's table (spec 12.2 order), slider mapping and value access (plan 6 task 9, P6-R13;
// plan 7 task 5). Pure.
#include <QtCore/qnamespace.h>

#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/controls.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/white_balance.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr Vec2 kAsShot{0.3380, 0.3510};   // a camera's as-shot light near 5200 K, slightly above the locus

bool digest_ok(const RenderSettings& s, std::string_view what) {
    try {
        digest(s, data_dir());
        return true;
    } catch (const std::exception& e) {
        std::cerr << what << ": " << e.what() << '\n';
        return false;
    }
}

void test_table() {
    // Spec 12.2 order: each section's title and its controls' ids.
    const std::vector<std::pair<Str, std::vector<std::string_view>>> want = {
        {Str::SecCrop, {"crop_angle"}},   // plan 15c task 5: right after the Histogram
        {Str::SecLens,   // plan 20 task 5: right after Crop & Rotate; plan 20b task 5: and the Manual fold's nine rows
         {"lens_profile", "lens_ca", "lens_distortion", "lens_vignetting", "lens_manual_distortion", "defringe_purple", "defringe_purple_lo", "defringe_purple_hi",
          "defringe_green", "defringe_green_lo", "defringe_green_hi", "lens_manual_vignetting", "lens_manual_midpoint"}},
        {Str::SecTransform,   // plan 21 task 4 (P21-R15): right after Lens Corrections
         {"transform_upright", "transform_vertical", "transform_horizontal", "transform_rotate", "transform_aspect", "transform_scale", "transform_x_offset",
          "transform_y_offset", "transform_constrain"}},
        {Str::SecExposure, {"exposure_ev", "film_exposure_ev", "camera_filter"}},   // P8-R24: no auto exposure; P13-R10: the camera filter
        {Str::SecWhiteBalance, {"wb_temperature_k", "wb_tint", "wb_temp_rel", "wb_tint_rel", "wb_preset"}},   // plan 17 task 5 (P17-R7): the relative rows of a picture file
        {Str::SecCalibration,   // plan 18 (P18-R11): right after White Balance
         {"scene_shadows_tint", "scene_red_hue", "scene_red_saturation", "scene_green_hue", "scene_green_saturation",
          "scene_blue_hue", "scene_blue_saturation"}},
        {Str::SecSceneCurve, {"scene_curve"}},   // P11-R6
        {Str::SecLightLeak, {"leak_active", "leak_kind", "leak_amount", "leak_size", "leak_new"}},   // plan 15 (P15-R5, R6): before the film
        {Str::SecDateStamp, {"stamp_active", "stamp_camera", "stamp_format", "stamp_corner", "stamp_size", "stamp_ev"}},
        {Str::SecFilmPrint,   // P11-R10, P11-R23: active and amount, then the 20 of the DIR advanced fold
         {"film", "film_development_time", "print", "print_development_time", "paper_grade", "scan_film", "dir_couplers_active", "dir_couplers_amount", "dir_inhibition_samelayer",
          "dir_inhibition_interlayer", "dir_gamma_samelayer_r", "dir_gamma_samelayer_g", "dir_gamma_samelayer_b",
          "dir_gamma_r_to_g", "dir_gamma_r_to_b", "dir_gamma_g_to_r", "dir_gamma_g_to_b", "dir_gamma_b_to_r",
          "dir_gamma_b_to_g", "dir_langmuir_donor_k_r", "dir_langmuir_donor_k_g", "dir_langmuir_donor_k_b",
          "dir_langmuir_receiver_k_r", "dir_langmuir_receiver_k_g", "dir_langmuir_receiver_k_b", "dir_diffusion_size_um",
          "dir_diffusion_tail_um", "dir_diffusion_tail_weight"}},
        {Str::SecPrint, {"print_exposure", "y_filter_shift", "m_filter_shift"}},
        {Str::SecGrain,   // plan 18 (P18-R11): the Noise Reduction rows after Blur
         {"grain_active", "grain_rms_scale", "grain_uniformity_offset", "grain_blur", "scene_nr_luminance",
          "scene_nr_luminance_detail", "scene_nr_luminance_contrast", "scene_nr_color", "scene_nr_color_detail",
          "scene_nr_color_smoothness"}},
        {Str::SecMist, {"mist_active", "mist_family", "mist_strength", "mist_spatial_scale", "mist_halo_warmth"}},
        {Str::SecHalation, {"halation_active", "halation_amount", "halation_spatial_scale", "film_format_mm"}},
        {Str::SecBasic,   // P12-R8: Brightness, Contrast, Highlights, Shadows, Whites, Blacks, Texture, Clarity, Vibrance, Saturation
         {"edit_brightness", "edit_contrast", "edit_highlights", "edit_shadows", "edit_whites", "edit_blacks",
          "edit_texture", "edit_clarity", "scene_dehaze", "edit_vibrance", "edit_saturation"}},   // plan 18: Dehaze between Clarity and Vibrance
        {Str::SecToneCurve, {"tone_curve"}},
        {Str::SecColorMixer,   // P12-R8: the HSL tabs' 24 fields, tab by tab (Hue, Saturation, Luminance), eight colours each
         {"edit_hsl_red_hue", "edit_hsl_orange_hue", "edit_hsl_yellow_hue", "edit_hsl_green_hue", "edit_hsl_aqua_hue",
          "edit_hsl_blue_hue", "edit_hsl_purple_hue", "edit_hsl_magenta_hue", "edit_hsl_red_saturation",
          "edit_hsl_orange_saturation", "edit_hsl_yellow_saturation", "edit_hsl_green_saturation",
          "edit_hsl_aqua_saturation", "edit_hsl_blue_saturation", "edit_hsl_purple_saturation",
          "edit_hsl_magenta_saturation", "edit_hsl_red_luminance", "edit_hsl_orange_luminance",
          "edit_hsl_yellow_luminance", "edit_hsl_green_luminance", "edit_hsl_aqua_luminance", "edit_hsl_blue_luminance",
          "edit_hsl_purple_luminance", "edit_hsl_magenta_luminance"}},
        {Str::SecColorGrading,   // P12-R10: each wheel then its Luminance (shadows, midtones, highlights, global), Blending, Balance
         {"edit_grade_shadows", "edit_grade_shadows_luminance", "edit_grade_midtones", "edit_grade_midtones_luminance",
          "edit_grade_highlights", "edit_grade_highlights_luminance", "edit_grade_global", "edit_grade_global_luminance",
          "edit_blending", "edit_balance"}},
        {Str::SecDetail, {"sharpen_amount", "sharpen_radius", "sharpen_detail", "sharpen_masking"}},   // plan 19: after Color Grading, before Border
        {Str::SecBorder, {"border_style", "border_width"}}};   // plan 15: the last section
    std::vector<std::pair<Str, std::vector<std::string_view>>> got;
    for (const Section& s : panel_sections()) {
        got.push_back({s.title, {}});
        for (const Control& c : s.controls) got.back().second.push_back(c.id);
    }
    CHECK(got == want);
    size_t advanced = 0;   // P11-R23: exactly the DIR values but active and amount, all after the section's others
    for (const Section& s : panel_sections())
        for (size_t i = 0; i < s.controls.size(); ++i) {
            const Control& c = s.controls[i];
            if (!c.advanced) continue;
            ++advanced;
            CHECK(c.id.starts_with("dir_") && c.type == ControlType::Slider && s.title == Str::SecFilmPrint);
            CHECK(i + 1 == s.controls.size() || s.controls[i + 1].advanced);
        }
    CHECK_EQ(advanced, size_t{20});
    CHECK(tr(Str::SecFilmPrint, Lang::En) == L"Film & paper" && tr(Str::SecFilmPrint, Lang::Ko) == L"필름·인화지");
    CHECK(tr(Str::SecPrint, Lang::En) == L"Print" && tr(Str::SecPrint, Lang::Ko) == L"인화");
    CHECK(tr(Str::SecHalation, Lang::En) == L"Halation & other");
    CHECK(tr(Str::SecHalation, Lang::Ko) == L"할레이션·기타");
    CHECK(find_control("wb_tint") != nullptr && find_control("wb_tint")->id == "wb_tint");
    CHECK(find_control("nope") == nullptr);
}

// Every slider's min, max and def, one at a time (the mist on), pass digest(); every def is RenderSettings{}'s value.
void test_ranges_and_defaults() {
    const RenderSettings d;
    RenderSettings custom_wb;   // get_value reads the stored WB fields only when wb_custom is on
    custom_wb.wb_custom = true;
    for (const Section& sec : panel_sections()) {
        for (const Control& c : sec.controls) {
            if (c.type == ControlType::Slider || c.type == ControlType::Toggle) {
                for (const double v : {c.min, c.max, c.def}) {
                    RenderSettings s;
                    s.mist.active = true;
                    set_value(s, c.id, v, kAsShot);
                    CHECK(digest_ok(s, std::string(c.id) + " = " + std::to_string(v)));
                    // plan 20b: a hue end stops short of the other end (test_lens_manual); only the values that clamp are skipped
                    const Defringe& df = d.lens.defringe;
                    const bool purple = c.id.starts_with("defringe_purple"), green = c.id.starts_with("defringe_green");
                    if (c.id.ends_with("_lo") && (purple || green) && v > (purple ? df.purple_hi : df.green_hi) - kDefringeHueGap) continue;
                    if (c.id.ends_with("_hi") && (purple || green) && v < (purple ? df.purple_lo : df.green_lo) + kDefringeHueGap) continue;
                    CHECK_NEAR(get_value(s, c.id, kAsShot), v, 1e-12);
                }
            }
            if (c.type == ControlType::Buttons || c.type == ControlType::Curve || c.type == ControlType::Wheels ||
                c.id == "film" || c.id == "print" || c.id == "camera_filter")   // camera_filter: tested with the filters, below
                continue;
            const bool wb = c.id.starts_with("wb_") && !c.id.ends_with("_rel");   // the relative rows read 0 at the as-shot light
            CHECK_EQ(get_value(wb ? custom_wb : d, c.id, kAsShot), c.def);
            CHECK(c.min <= c.def && c.def <= c.max);
        }
    }
    for (const double mm : kFilmFormats) {
        RenderSettings s;
        set_value(s, "film_format_mm", mm, kAsShot);
        CHECK_EQ(s.film_format_mm, mm);
        CHECK(digest_ok(s, "film_format_mm"));
    }
    for (size_t i = 0; i < std::size(kCameraFilters); ++i) {   // P13-R10: the index of kCameraFilters, every filter digests
        RenderSettings s;
        set_value(s, "camera_filter", double(i), kAsShot);
        CHECK(s.camera_filter == kCameraFilters[i] && digest_ok(s, "camera_filter"));
    }
    for (size_t i = 0; i < std::size(kMistFamilies); ++i) {
        RenderSettings s;
        s.mist.active = true;
        set_value(s, "mist_family", double(i), kAsShot);
        CHECK(s.mist.family == kMistFamilies[i]);
        CHECK_EQ(get_value(s, "mist_family", kAsShot), double(i));
        CHECK(digest_ok(s, "mist_family"));
    }
    {   // an unknown type reads as the first (the info line's "Preparing mist" name relies on it, P8-R31 review M4)
        RenderSettings s;
        s.mist.family = "unknown";
        CHECK_EQ(get_value(s, "mist_family", kAsShot), 0.0);
    }
}

void test_white_balance() {
    const CctDuv as_shot = xy_to_cct_duv(kAsShot);
    RenderSettings s;
    CHECK_EQ(get_value(s, "wb_temperature_k", kAsShot), as_shot.cct);
    CHECK_EQ(get_value(s, "wb_tint", kAsShot), as_shot.duv * kTintScale);
    set_value(s, "wb_temperature_k", 5000, kAsShot);
    CHECK(s.wb_custom);
    CHECK_EQ(s.wb_temperature_k, 5000.0);
    CHECK_NEAR(s.wb_tint, as_shot.duv * kTintScale, 1e-12);   // the tint stays at the as-shot one
    apply_wb_preset(s, WbPreset::AsShot);
    CHECK(!s.wb_custom);
    CHECK(s == RenderSettings{});
    set_value(s, "wb_tint", 20, kAsShot);
    CHECK(s.wb_custom);
    CHECK_EQ(s.wb_tint, 20.0);
    CHECK_NEAR(s.wb_temperature_k, as_shot.cct, 1e-9);
    for (const auto& [p, xy] : {std::pair{WbPreset::Daylight, kDaylightXy}, std::pair{WbPreset::Tungsten, kTungstenXy}}) {
        RenderSettings t;
        apply_wb_preset(t, p);
        CHECK(t.wb_custom);
        const Vec2 back = cct_duv_to_xy(t.wb_temperature_k, t.wb_tint / kTintScale);
        CHECK_NEAR(back[0], xy[0], 1e-6);
        CHECK_NEAR(back[1], xy[1], 1e-6);
        CHECK(digest_ok(t, "wb preset"));
    }
    // An as-shot light beyond the slider range is clamped into it when the WB is moved.
    RenderSettings beyond;
    set_value(beyond, "wb_tint", 0, cct_duv_to_xy(15000, 0));
    CHECK(beyond.wb_temperature_k == 12000.0);
}

// wb_pick_clamps (plan 16a task 5, P16-R10): the eyedropper's light on the sliders, clamped and said so
void test_wb_pick() {
    RenderSettings s;
    CHECK(apply_wb_pick(s, CctDuv{1800, 130 / kTintScale}));
    CHECK(s.wb_custom);
    CHECK_EQ(s.wb_temperature_k, 2000.0);
    CHECK_EQ(s.wb_tint, 100.0);
    CHECK_EQ(get_value(s, "wb_temperature_k", kAsShot), 2000.0);
    CHECK_EQ(get_value(s, "wb_tint", kAsShot), 100.0);
    CHECK(digest_ok(s, "wb pick clamped"));
    RenderSettings t;
    CHECK(!apply_wb_pick(t, CctDuv{5000, 10 / kTintScale}));
    CHECK(t.wb_custom);
    CHECK_EQ(t.wb_temperature_k, 5000.0);
    CHECK_NEAR(t.wb_tint, 10.0, 1e-12);
    CHECK_EQ(get_value(t, "wb_temperature_k", kAsShot), 5000.0);
    CHECK_EQ(get_value(t, "wb_tint", kAsShot), t.wb_tint);
    RenderSettings u;
    CHECK(apply_wb_pick(u, CctDuv{15000, -0.04}));   // the other ends
    CHECK_EQ(u.wb_temperature_k, 12000.0);
    CHECK_EQ(u.wb_tint, -100.0);
}

// plan 17 task 5 (P17-R7): the relative white balance of a picture file, -100..+100 mired from the file's white, stored as K and tint
void test_relative_wb() {
    constexpr Vec2 kD65 = kDaylightXy;
    const CctDuv base = xy_to_cct_duv(kD65);
    const double m_b = 1e6 / base.cct;
    {   // relwb_zero_identity: (0, 0) is "as shot" whatever the settings were
        RenderSettings s;
        s.wb_custom = true, s.wb_temperature_k = 3000, s.wb_tint = 77;
        set_relative_wb(s, {0, 0}, kD65);
        const RenderSettings d;
        CHECK(!s.wb_custom && s.wb_temperature_k == d.wb_temperature_k && s.wb_tint == d.wb_tint);
        CHECK(relative_wb(s, kD65).temp == 0 && relative_wb(s, kD65).tint == 0);
    }
    {   // relwb_formula
        RenderSettings s;
        set_relative_wb(s, {20, 0}, kD65);
        CHECK(s.wb_custom);
        CHECK_NEAR(s.wb_temperature_k, 1e6 / (m_b - 20), 1e-9);
        set_relative_wb(s, {0, 10}, kD65);
        CHECK_NEAR(s.wb_tint, kTintScale * base.duv + 10, 1e-9);
        set_relative_wb(s, {-35, 12}, kD65);
        const RelWb back = relative_wb(s, kD65);
        CHECK_NEAR(back.temp, -35, 1e-9);
        CHECK_NEAR(back.tint, 12, 1e-9);
        CHECK(digest_ok(s, "relwb formula"));
    }
    {   // relwb_direction: + is a higher K, as on a RAW
        RenderSettings s;
        set_relative_wb(s, {20, 0}, kD65);
        CHECK(s.wb_temperature_k > base.cct);
    }
    {   // relwb_clamp: past the K range the stored value is the end and the shown value is the true one
        RenderSettings s;
        const Vec2 d9000 = cct_duv_to_xy(9000, 0);
        set_relative_wb(s, {100, 0}, d9000);   // 1e6 / (111 - 100) is far past 25000
        CHECK_EQ(s.wb_temperature_k, 25000.0);
        CHECK(relative_wb(s, d9000).temp < 100);
        RenderSettings t;
        const Vec2 d2000 = cct_duv_to_xy(2000, 0);
        set_relative_wb(t, {-100, 0}, d2000);   // 1e6 / 600 = 1666.7 < 1667
        CHECK_EQ(t.wb_temperature_k, 1667.0);
        CHECK(relative_wb(t, d2000).temp > -100);
    }
    {   // relwb_controls
        set_language(Lang::En);
        RenderSettings s;
        const ProfileChoices none;
        CHECK(find_control("wb_temp_rel") && find_control("wb_tint_rel"));
        set_value(s, "wb_temp_rel", 20, kD65);
        CHECK(s.wb_custom);
        CHECK_NEAR(get_value(s, "wb_temp_rel", kD65), 20, 1e-9);
        const std::wstring label = step_label("wb_temp_rel", s, kD65, none);
        CHECK(label.find(L"Temperature") != std::wstring::npos && label.find(L"20") != std::wstring::npos);
        set_value(s, "wb_temp_rel", 0, kD65);
        CHECK(!s.wb_custom);
        set_value(s, "wb_tint_rel", 5, kD65);
        set_value(s, "wb_temp_rel", 0, kD65);
        CHECK(s.wb_custom);
        reset_value(s, "wb_tint_rel", kD65);
        CHECK(!s.wb_custom && get_value(s, "wb_tint_rel", kD65) == 0);
        set_value(s, "wb_temp_rel", 150, kD65);   // the box is clamped to the slider
        CHECK_NEAR(get_value(s, "wb_temp_rel", kD65), 100, 1e-9);
    }
    {   // relwb_zero_nond65 (task 5 review M1): any base, tint +5 then back to 0 is exactly "as shot" (the 1e6 / (1e6 / K) round trip leaves ~1e-14)
        for (int k = 0; k < 800; ++k)
            for (const double duv : {-0.012, 0.0, 0.0071}) {
                const Vec2 base = cct_duv_to_xy(2000 + 17.3 * k, duv);
                RenderSettings s;
                set_value(s, "wb_tint_rel", 5, base);
                CHECK(s.wb_custom);
                set_value(s, "wb_tint_rel", 0, base);
                CHECK(!s.wb_custom);
                set_value(s, "wb_temp_rel", 7, base);
                set_value(s, "wb_temp_rel", 0, base);
                CHECK(!s.wb_custom);
            }
    }
    {   // relwb_pasted: a Tungsten from a RAW reads as its true value; a tint change keeps its K
        RenderSettings s;
        apply_wb_preset(s, WbPreset::Tungsten);
        const double temp = get_value(s, "wb_temp_rel", kD65);
        CHECK(temp > -198 && temp < -195);
        const double k = s.wb_temperature_k;
        set_value(s, "wb_tint_rel", 5, kD65);
        CHECK_EQ(s.wb_temperature_k, k);
    }
    {   // wb_pick_relative
        RenderSettings s;
        CHECK(!apply_wb_pick(s, CctDuv{5500, 0}, kD65));
        CHECK_NEAR(get_value(s, "wb_temp_rel", kD65), m_b - 1e6 / 5500, 1e-9);
        RenderSettings t;
        CHECK(apply_wb_pick(t, CctDuv{2850, 0}, kD65));
        CHECK_NEAR(get_value(t, "wb_temp_rel", kD65), -100, 1e-9);
        RenderSettings u;
        CHECK(apply_wb_pick(u, CctDuv{6500, 0.05}, kD65));   // 3000 * (0.05 - duv(D65)) is about +140: past +100
        CHECK_NEAR(get_value(u, "wb_tint_rel", kD65), 100, 1e-9);
        RenderSettings v, w;   // without a relative base: as before
        CHECK(!apply_wb_pick(v, CctDuv{5000, 0}));
        CHECK(!apply_wb_pick(w, CctDuv{5000, 0}, std::nullopt) && v == w);
    }
}

void test_slider_mapping() {
    for (const Section& sec : panel_sections()) {
        for (const Control& c : sec.controls) {
            if (c.type != ControlType::Slider) continue;
            CHECK_EQ(slider_value(c, 0), c.min);
            CHECK_EQ(slider_value(c, 1), c.max);
            CHECK_EQ(slider_t(c, c.min), 0.0);
            CHECK_EQ(slider_t(c, c.max), 1.0);
            const int n = int(std::lround((c.max - c.min) / c.step));
            for (const int k : {0, 1, n / 3, n / 2, n - 1, n}) {
                const double p = std::pow(10.0, step_decimals(c.step));
                const double v = std::round((c.min + k * c.step) * p) / p;   // on the step grid
                if (slider_value(c, slider_t(c, v)) != v)
                    std::cerr << c.id << ": " << v << " -> " << slider_value(c, slider_t(c, v)) << '\n';
                CHECK_EQ(slider_value(c, slider_t(c, v)), v);
            }
        }
    }
    const Control& k = *find_control("wb_temperature_k");
    CHECK(k.scale == Scale::Mired);
    const double mid = 1e6 / ((1e6 / 2000 + 1e6 / 12000) / 2);   // 3428.57 K
    CHECK_NEAR(slider_value(k, 0.5), mid, k.step / 2);
    CHECK_EQ(slider_value(k, 0.5), 3430.0);
    CHECK_EQ(step_decimals(0.05), 2);
    CHECK_EQ(step_decimals(0.125), 3);
    CHECK_EQ(step_decimals(10), 0);
}

// P10-R3: the grain controls are plain numbers, the amount a multiple of the film's RMS, the uniformity an offset from
// the film's; a value beyond the control (a migrated record's -0.69, F16) is clamped only when the control sets it.
void test_uniformity() {
    RenderSettings s;
    set_value(s, "grain_uniformity_offset", 0.02, kAsShot);
    CHECK_EQ(s.grain_uniformity_offset, 0.02);
    set_value(s, "grain_uniformity_offset", -0.7, kAsShot);  CHECK_EQ(s.grain_uniformity_offset, -0.5);   // clamped to the control
    set_value(s, "grain_rms_scale", 2.5, kAsShot);
    CHECK_EQ(s.grain_rms_scale, 2.5);
    s.grain_uniformity_offset = -0.69;
    CHECK_EQ(get_value(s, "grain_uniformity_offset", kAsShot), -0.69);
    CHECK_EQ(slider_t(*find_control("grain_uniformity_offset"), -0.69), 0.0);   // the slider shows its end
    // A key step (Task 5 review): a value past the end in the key's direction stays; toward the range it lands on it.
    const Control& u = *find_control("grain_uniformity_offset");
    CHECK_EQ(key_step(u, -0.69, -1), -0.69);
    CHECK_EQ(key_step(u, -0.69, -10), -0.69);
    CHECK_EQ(key_step(u, -0.69, 1), -0.5);
    CHECK_EQ(key_step(u, 0.3, 1), 0.3);
    CHECK_EQ(key_step(u, 0.3, -1), 0.05);
    CHECK_EQ(key_step(u, 0.02, -1), 0.01);
    CHECK_EQ(key_step(u, -0.5, -1), -0.5);
    CHECK_EQ(key_step(u, 0.05, 10), 0.05);
    // Plan 22 R96-2: the steps of a value box scrub, and with key_step.
    CHECK_EQ(scrub_steps(0, false), 0);
    CHECK_EQ(scrub_steps(3.4, false), 3);
    CHECK_EQ(scrub_steps(-3.6, false), -4);
    CHECK_EQ(scrub_steps(2, true), 20);
    CHECK_EQ(scrub_steps(0.04, true), 0);
    CHECK_EQ(scrub_steps(0.05, true), 1);   // a half goes away from zero
    const Control& ev = *find_control("exposure_ev");
    CHECK_EQ(key_step(ev, 0.0, scrub_steps(20, false)), 1.0);   // +20 steps of 0.05
    CHECK_EQ(key_step(ev, ev.max, scrub_steps(50, true)), ev.max);   // stops at the end
    CHECK_EQ(key_step(ev, ev.min, scrub_steps(-50, true)), ev.min);
    const Control& wb = *find_control("wb_temperature_k");   // Mired: finite and in range
    for (const double dx : {-300.0, -1.0, 1.0, 300.0}) {
        const double v = key_step(wb, 5500, scrub_steps(dx, true));
        CHECK(std::isfinite(v) && v >= wb.min && v <= wb.max);
    }
    // Plan 22 R97-3: the steps a +/- key moves; ten only for a keypad key with Shift.
    CHECK_EQ(nudge_steps(Qt::Key_Plus, false, false), 1);
    CHECK_EQ(nudge_steps(Qt::Key_Equal, false, false), 1);
    CHECK_EQ(nudge_steps(Qt::Key_Minus, false, false), -1);
    CHECK_EQ(nudge_steps(Qt::Key_Underscore, false, false), -1);
    CHECK_EQ(nudge_steps(Qt::Key_Plus, true, false), 1);
    CHECK_EQ(nudge_steps(Qt::Key_Plus, true, true), 10);
    CHECK_EQ(nudge_steps(Qt::Key_Minus, true, true), -10);
    CHECK_EQ(nudge_steps(Qt::Key_Plus, false, true), 1);   // Shift+= on the main keys: no way to tell it from +
    CHECK_EQ(nudge_steps(Qt::Key_Equal, true, true), 10);
    CHECK_EQ(nudge_steps(Qt::Key_A, false, false), 0);
    CHECK_EQ(nudge_steps(Qt::Key_A, true, true), 0);
}

// A broken profile is left out and named; the profiles after it still load (Task 9 review).
void test_profile_choices() {
    namespace fs = std::filesystem;
    const fs::path dir = exe_dir() / "test_controls_profiles";   // under the build tree
    fs::remove_all(dir);
    fs::create_directories(dir);
    for (const std::string s : {"kodak_portra_400", "kodak_2383", "fujifilm_provia_100f"})
        fs::copy_file(data_dir() / "profiles" / (s + ".json"), dir / (s + ".json"));
    std::ofstream(dir / "aaa_broken.json") << "{ not json";   // sorts first
    const ProfileChoices c = read_profile_choices(dir);
    CHECK(c.failed == std::vector<std::string>{"aaa_broken"});
    CHECK_EQ(c.films.size(), size_t(2));
    CHECK_EQ(c.prints.size(), size_t(1));
    if (c.films.size() == 2 && c.prints.size() == 1) {
        CHECK(c.films[0].stock == "fujifilm_provia_100f" && c.films[0].positive);
        CHECK(c.films[0].name == "Fujifilm Provia 100F");
        CHECK(c.films[1].stock == "kodak_portra_400" && !c.films[1].positive);
        CHECK(c.prints[0].stock == "kodak_2383");   // stage "printing" although its support is "film"
    }
    bool threw = false;
    try {
        read_profile_choices(dir / "missing");
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
    fs::remove_all(dir);
    // The bundled data: spektrafilm's FilmStocks (20), PrintPapers (8) and the three BW profiles (Tri-X, Double-X film; 2302 print film), nothing broken.
    const ProfileChoices all = read_profile_choices(data_dir() / "profiles");
    CHECK_EQ(all.films.size(), size_t(22));
    CHECK_EQ(all.prints.size(), size_t(9));
    CHECK(all.failed.empty());
    // P11-R11, R12: the profile's info for the card shelves and the recommended paper
    for (const ProfileChoice& f : all.films)
        if (f.stock == "kodak_vision3_250d")
            CHECK(f.type == "negative" && f.support == "film" && f.use == "cine" && f.target_print == "kodak_2383");
    for (const ProfileChoice& f : all.films)
        if (f.stock == "fujifilm_provia_100f") CHECK(f.type == "positive" && f.target_print.empty());
    for (const ProfileChoice& f : all.prints)
        if (f.stock == "kodak_portra_endura") CHECK(f.support == "paper" && f.use == "still");
}

// P11-R12: a film chosen (the Film box and the film cards): film, scan_film = its positive, print = its target_print
// when that is in the print list (the profile's, not SpektraLab's exceptions), the DIR gammas unset; nothing else.
void test_film_pick() {
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    const auto film = [&](std::string_view stock) {
        for (const ProfileChoice& f : p.films)
            if (f.stock == stock) return f;
        return ProfileChoice{};
    };
    RenderSettings s = app_default_settings();
    s.print = "kodak_2393";
    s.scan_film = true;
    s.exposure_ev = 0.3;
    s.dir_gamma_r_to_g = 0.5;
    const RenderSettings portra = film_pick(s, film("kodak_portra_400"), p);
    // plan 29 task 4: Scan film only stays on (the negative then scans with the Paper Invert)
    CHECK(portra.film == "kodak_portra_400" && portra.print == "kodak_portra_endura" && portra.scan_film && portra.invert);
    CHECK(!portra.dir_gamma_r_to_g);
    RenderSettings rest = portra;   // everything else as it was
    rest.film = s.film, rest.print = s.print, rest.invert = s.invert, rest.dir_gamma_r_to_g = s.dir_gamma_r_to_g;
    CHECK(rest == s);
    RenderSettings printing = s;
    printing.scan_film = false;
    CHECK(!film_pick(printing, film("kodak_portra_400"), p).scan_film && !film_pick(printing, film("kodak_portra_400"), p).invert);
    CHECK(film_pick(s, film("kodak_gold_200"), p).print == "kodak_portra_endura");   // not SpektraLab's Supra
    CHECK(film_pick(s, film("kodak_vision3_250d"), p).print == "kodak_2383");
    const RenderSettings provia = film_pick(s, film("fujifilm_provia_100f"), p);
    CHECK(provia.film == "fujifilm_provia_100f" && provia.scan_film && !provia.invert && provia.print == "kodak_2393");
    ProfileChoices few = p;   // a target_print that is not in the list: the print stays
    std::erase_if(few.prints, [](const ProfileChoice& c) { return c.stock == "kodak_portra_endura"; });
    CHECK(film_pick(s, film("kodak_portra_400"), few).print == "kodak_2393");
    CHECK(digest_ok(portra, "film_pick portra") && digest_ok(provia, "film_pick provia"));
}

// Plan 29 task 4: the Scan film only switch (scan_pick) pairs the Paper Invert with a negative; a film chosen keeps the switch on.
void test_scan_invert() {
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    const auto film = [&](std::string_view stock) {
        for (const ProfileChoice& f : p.films)
            if (f.stock == stock) return f;
        return ProfileChoice{};
    };
    RenderSettings s = film_pick(app_default_settings(), film("kodak_portra_400"), p);
    CHECK(!s.scan_film && !s.invert && s.print == "kodak_portra_endura");
    // scan_pick: on pairs Invert with the negative, off prints the paper of before again; nothing else changes
    const RenderSettings on = scan_pick(s, true, p);
    CHECK(on.scan_film && on.invert && on.print == s.print);
    RenderSettings rest = on;
    rest.scan_film = s.scan_film, rest.invert = s.invert;
    CHECK(rest == s);
    CHECK(scan_pick(on, false, p) == s);
    // scan_keeps_on_film_change: a negative to another negative with the switch on: on, Invert; a B&W negative too
    const RenderSettings gold = film_pick(on, film("kodak_gold_200"), p);
    std::printf("scan_keeps_on_film_change: gold scan %d invert %d print %s\n", int(gold.scan_film), int(gold.invert), gold.print.c_str());
    CHECK(gold.film == "kodak_gold_200" && gold.scan_film && gold.invert);
    const RenderSettings doublex = film_pick(gold, film("kodak_doublex"), p);
    CHECK(doublex.film == "kodak_doublex" && doublex.scan_film && doublex.invert);
    // slide_not_inverted: a slide scans without Invert, with the switch turned by hand too
    const RenderSettings provia = film_pick(gold, film("fujifilm_provia_100f"), p);
    CHECK(provia.scan_film && !provia.invert);
    CHECK(!scan_pick(scan_pick(provia, false, p), true, p).invert && scan_pick(scan_pick(provia, false, p), true, p).scan_film);
    // slide_to_negative_inverts: from the slide (the switch on by itself) to a negative: still on, Invert
    const RenderSettings back = film_pick(provia, film("kodak_portra_400"), p);
    std::printf("slide_to_negative_inverts: scan %d invert %d\n", int(back.scan_film), int(back.invert));
    CHECK(back.scan_film && back.invert);
    // film None turns both off; a film not in the list is not inverted
    const RenderSettings none = film_pick(on, ProfileChoice{}, p);
    CHECK(!none.scan_film && !none.invert);
    RenderSettings unknown = s;
    unknown.film = "not_a_film";
    CHECK(scan_pick(unknown, true, p).scan_film && !scan_pick(unknown, true, p).invert);
    CHECK(negative_film(s, p) && negative_film(doublex, p) && !negative_film(provia, p) && !negative_film(unknown, p) && !negative_film(none, p));
    RenderSettings old_scan = s;   // an older record's plain negative scan
    old_scan.scan_film = true;
    CHECK(!shows_scan(on) && shows_scan(provia) && !shows_scan(s) && shows_scan(old_scan));
    CHECK(digest_ok(on, "scan_pick portra") && digest_ok(back, "slide_to_negative"));
}

// P11-R12: the card shelves from the bundled profiles' type, use and support.
void test_card_shelves() {
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    const auto film = [&](std::string_view stock) {
        for (const ProfileChoice& f : p.films)
            if (f.stock == stock) return f;
        return ProfileChoice{};
    };
    const auto paper = [&](std::string_view stock) {
        for (const ProfileChoice& f : p.prints)
            if (f.stock == stock) return f;
        return ProfileChoice{};
    };
    CHECK(film_shelf(film("kodak_portra_400")) == Str::ShelfNegative && film_shelf(film("kodak_gold_200")) == Str::ShelfNegative);
    CHECK(film_shelf(film("fujifilm_provia_100f")) == Str::ShelfSlide && film_shelf(film("kodak_kodachrome_64")) == Str::ShelfSlide);
    CHECK(film_shelf(film("kodak_vision3_250d")) == Str::ShelfCine && film_shelf(film("kodak_verita_200d")) == Str::ShelfCine);
    CHECK(paper_shelf(paper("kodak_portra_endura")) == Str::ShelfPaper &&
          paper_shelf(paper("fujifilm_crystal_archive_typeii")) == Str::ShelfPaper);
    CHECK(paper_shelf(paper("kodak_2383")) == Str::ShelfPrintFilm && paper_shelf(paper("kodak_2393")) == Str::ShelfPrintFilm);
    CHECK(Str::ShelfNegative < Str::ShelfSlide && Str::ShelfSlide < Str::ShelfCine && Str::ShelfPaper < Str::ShelfPrintFilm);
    size_t n = 0;   // every film and paper has a shelf, and the shelves of the films come in four
    for (const ProfileChoice& f : p.films)
        n += film_shelf(f) == Str::ShelfNegative || film_shelf(f) == Str::ShelfSlide || film_shelf(f) == Str::ShelfCine ||
             film_shelf(f) == Str::ShelfBw;   // P13-R6
    CHECK(n == p.films.size() && p.films.size() == 22 && p.prints.size() == 9);
}

// P11-R6: the curve sections have no number; their ten step ids are named by step_label (the title, then the channel).
void test_curve_controls() {
    const RenderSettings s;
    const ProfileChoices none;
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const bool en = l == Lang::En;
        CHECK(step_label("tone_curve_rgb", s, kAsShot, none) == (en ? L"Tone Curve" : L"톤 곡선"));
        CHECK(step_label("tone_curve_red", s, kAsShot, none) == (en ? L"Tone Curve Red" : L"톤 곡선 빨강"));
        CHECK(step_label("scene_curve_luma", s, kAsShot, none) == (en ? L"Scene Curve Luma" : L"장면 곡선 휘도"));
        CHECK(step_label("scene_curve_green", s, kAsShot, none) == (en ? L"Scene Curve Green" : L"장면 곡선 초록"));
        CHECK(step_label("scene_curve_blue", s, kAsShot, none) == (en ? L"Scene Curve Blue" : L"장면 곡선 파랑"));
    }
    set_language(Lang::En);
    for (const char* id : {"tone_curve", "scene_curve"}) {
        CHECK(find_control(id) && find_control(id)->type == ControlType::Curve);
        bool threw = false;
        try {
            get_value(s, id, kAsShot);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
        RenderSettings t = s;
        threw = false;
        try {
            set_value(t, id, 1, kAsShot);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw && t == s);
    }
}

// P8-R6: the units leave the names for the value box; value_text is the readout (step decimals, "+" on a signed range
// above zero, never "-0.00", the unit).
void test_units() {
    const std::vector<std::pair<std::string_view, Str>> want = {{"exposure_ev", Str::UnitEv},
                                                                {"film_exposure_ev", Str::UnitEv},
                                                                {"wb_temperature_k", Str::UnitK},
                                                                {"grain_blur", Str::UnitPx},
                                                                {"dir_diffusion_size_um", Str::UnitUm},
                                                                {"dir_diffusion_tail_um", Str::UnitUm},
                                                                {"stamp_ev", Str::UnitEv},               // plan 15
                                                                {"border_width", Str::UnitPercent},
                                                                {"crop_angle", Str::UnitDeg}};   // plan 15c task 5
    size_t with_unit = 0;
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls) {
            if (!c.unit) continue;
            ++with_unit;
            bool listed = false;
            for (const auto& [id, unit] : want) listed = listed || (c.id == id && *c.unit == unit);
            CHECK(listed);
        }
    CHECK_EQ(with_unit, want.size());
    for (const Lang l : {Lang::En, Lang::Ko}) {
        CHECK(tr(Str::UnitEv, l) == L" EV" && tr(Str::UnitK, l) == L" K" && tr(Str::UnitPx, l) == L" px" &&
              tr(Str::UnitUm, l) == L" \u00b5m");
        for (const Section& sec : panel_sections())
            for (const Control& c : sec.controls)
                for (const std::wstring_view u : {L"(EV)", L"(K)", L"(µm²)", L"(px)"})
                    CHECK(tr(c.label, l).find(u) == std::wstring_view::npos);
    }
    CHECK(tr(Str::ExposureEv, Lang::En) == L"Exposure" && tr(Str::ExposureEv, Lang::Ko) == L"노출");
    CHECK(tr(Str::WbTemperature, Lang::En) == L"Temperature" && tr(Str::WbTemperature, Lang::Ko) == L"색온도");
    CHECK(tr(Str::GrainAmount, Lang::En) == L"Amount" && tr(Str::GrainAmount, Lang::Ko) == L"양");
    CHECK(tr(Str::GrainUniformity, Lang::En) == L"Uniformity" && tr(Str::GrainUniformity, Lang::Ko) == L"균일도");
    CHECK(tr(Str::GrainBlur, Lang::En) == L"Blur" && tr(Str::GrainBlur, Lang::Ko) == L"블러");
    // Fix round 1: "(advanced)" left the name for the small line under it (SpektraLab's `sub`).
    CHECK(tr(Str::FilmExposureEv, Lang::En) == L"Film exposure" && tr(Str::FilmExposureEv, Lang::Ko) == L"필름 노출");
    CHECK(tr(Str::Advanced, Lang::En) == L"advanced" && tr(Str::Advanced, Lang::Ko) == L"고급");
    set_language(Lang::En);
    const auto text = [](std::string_view id, double v) { return value_text(*find_control(id), v); };
    CHECK(text("exposure_ev", 0.3) == L"+0.30 EV");
    CHECK(text("exposure_ev", -0.001) == L"0.00 EV");
    CHECK(text("exposure_ev", -1.25) == L"-1.25 EV");
    CHECK(text("wb_tint", 0) == L"0");
    CHECK(text("wb_tint", 16) == L"+16");
    CHECK(text("wb_temperature_k", 5500) == L"5500 K");
    CHECK(text("grain_blur", 0.65) == L"0.65 px");
    CHECK(text("grain_blur", 0.89) == L"0.89 px");
    CHECK(text("grain_rms_scale", 1.5) == L"1.50");               // no unit, step 0.05
    CHECK(text("grain_uniformity_offset", 0.02) == L"+0.02");     // signed range
    CHECK(text("grain_uniformity_offset", -0.69) == L"-0.69");    // beyond the slider: the real value (F16)
    CHECK(text("mist_strength", 0.5) == L"0.500");
    CHECK(text("stamp_ev", 3.5) == L"+3.50 EV" && text("stamp_ev", -2) == L"-2.00 EV");   // plan 15: a signed range
    CHECK(text("border_width", 0.05) == L"5.0 %" && text("border_width", 0.125) == L"12.5 %");   // the width shown in percent
    CHECK(text("leak_amount", 1.5) == L"1.50" && text("stamp_size", 0.5) == L"0.50");
    // P9-R25 (owner 2026-11-18): the value box shows the number alone, the colour temperature with a K right after it;
    // History keeps value_text. The same in Korean.
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const auto box = [](std::string_view id, double v) { return box_text(*find_control(id), v); };
        CHECK(box("exposure_ev", 0.3) == L"+0.30");
        CHECK(box("exposure_ev", -0.001) == L"0.00");
        CHECK(box("wb_temperature_k", 5700) == L"5700K");
        CHECK(box("wb_tint", -10) == L"-10");
        CHECK(box("grain_blur", 0.65) == L"0.65");
        CHECK(box("grain_rms_scale", 1) == L"1.00");
        CHECK(box("grain_uniformity_offset", 0) == L"0.00");
        CHECK(box("mist_strength", 0.5) == L"0.500");
    }
    set_language(Lang::En);
}

// P8-R7: History's step names, "<name> <value>" with the value as the panel shows it; wb_preset_at (F17).
void test_step_labels() {
    CHECK(tr(Str::SecHistory, Lang::En) == L"History" && tr(Str::SecHistory, Lang::Ko) == L"작업 내역");
    CHECK(tr(Str::HistoryStart, Lang::En) == L"Opened" && tr(Str::HistoryStart, Lang::Ko) == L"열었을 때");
    CHECK(tr(Str::HistoryEarlier, Lang::En) == L"Earlier" && tr(Str::HistoryEarlier, Lang::Ko) == L"이전");
    CHECK(tr(Str::Off, Lang::En) == L"Off" && tr(Str::Off, Lang::Ko) == L"끄기");
    ProfileChoices profiles;
    profiles.films.push_back({"kodak_portra_400", "Kodak Portra 400"});
    profiles.films.push_back({"no_short_name", "Some Film 100"});   // a stock without a short name: its profile name
    const auto label = [&](std::string_view id, const RenderSettings& s) {
        return step_label(id, s, kAsShot, profiles);
    };
    set_language(Lang::En);
    RenderSettings s;
    s.auto_exposure = false;   // P25c-R6: set by hand (an automatic one is "Exposure Auto", exposure_label)
    s.exposure_ev = 0.3;
    CHECK(label("exposure_ev", s) == L"Exposure +0.30 EV");
    s = {};
    s.wb_custom = true;
    s.wb_temperature_k = 5500;
    CHECK(label("wb_temperature_k", s) == L"Temperature 5500 K");
    CHECK(!wb_preset_at(s));
    s.wb_tint = 5;
    CHECK(label("wb_tint", s) == L"Tint +5");
    s = {};
    CHECK(wb_preset_at(s) == WbPreset::AsShot);
    s.grain_active = false;
    CHECK(label("grain_active", s) == L"Grain Off");
    s = {};
    CHECK(step_label("grain_rms_scale", s, kAsShot, {}) == L"Grain Amount 1.00");
    s.grain_uniformity_offset = -0.03;
    CHECK(label("grain_uniformity_offset", s) == L"Grain Uniformity -0.03");
    s.scan_film = true;   // a toggle not named "On": its name, then On (P8-R24: auto_exposure was this case)
    CHECK(label("scan_film", s) == L"Scan film only On");
    {   // P11-R10, P11-R23: the DIR amount, track 0..2 step 0.05, box to 1,000,000, default 1 (upstream's amount);
        // the switch; an advanced row: "DIR " and its name (the gamma unset: its film's preset, 0.5159 -> 0.52)
        RenderSettings dir;
        dir.dir_couplers_amount = 0.5;
        CHECK(step_label("dir_couplers_amount", dir, kAsShot, profiles) == L"DIR Couplers 0.50");
        CHECK(tr(Str::DirCouplers, Lang::En) == L"DIR Couplers" && tr(Str::DirCouplers, Lang::Ko) == L"DIR 커플러");
        const Control& c = *find_control("dir_couplers_amount");
        CHECK(c.type == ControlType::Slider && c.min == 0 && c.max == 2 && c.step == 0.05 && c.def == 1 &&
              value_top(c) == 1e6 && !c.advanced);
        dir.dir_couplers_active = false;
        CHECK(step_label("dir_couplers_active", dir, kAsShot, profiles) == L"DIR couplers active Off");
        CHECK(step_label("dir_gamma_samelayer_r", dir, kAsShot, profiles) == L"DIR Gamma R 0.52");
        dir.dir_diffusion_size_um = 40;
        CHECK(step_label("dir_diffusion_size_um", dir, kAsShot, profiles) == L"DIR Diffusion 40 \u00b5m");
        set_language(Lang::Ko);
        dir.dir_gamma_r_to_b = 0.3;
        CHECK(step_label("dir_gamma_r_to_b", dir, kAsShot, profiles) == L"DIR 감마 R\u2192B 0.30");
        CHECK(step_label("dir_langmuir_receiver_k_g", dir, kAsShot, profiles) == L"DIR 받는 쪽 k G 1.0");
        set_language(Lang::En);
    }
    s.mist.strength = 0.5;
    CHECK(label("mist_strength", s) == L"Mist Strength " + value_text(*find_control("mist_strength"), 0.5));
    s.mist.family = std::string(kMistFamilies[3]);
    CHECK(label("mist_family", s) == L"Mist Type CineBloom");
    s.film_format_mm = 120;
    CHECK(label("film_format_mm", s) == L"Format 120 mm");   // fix round 1: no section title (self-explanatory)
    CHECK(mm_text(35) == L"35 mm" && mm_text(120) == L"120 mm");
    s.film = "kodak_portra_400";   // fix round 1: the short names, as the info line
    CHECK(label("film", s) == L"Film Portra 400");
    s.print = "kodak_portra_endura";
    CHECK(label("print", s) == L"Paper Portra Endura");
    s.film = "no_short_name";
    CHECK(label("film", s) == L"Film Some Film 100");
    s.film = "not_listed";
    CHECK(label("film", s) == L"Film not_listed");
    RenderSettings daylight;
    apply_wb_preset(daylight, WbPreset::Daylight);
    CHECK(wb_preset_at(daylight) == WbPreset::Daylight);
    CHECK(label("wb_preset", daylight) == L"White balance Daylight");
    set_language(Lang::Ko);
    s = {};
    s.auto_exposure = false;
    s.exposure_ev = 0.3;
    CHECK(label("exposure_ev", s) == L"노출 +0.30 EV");
    s.film_format_mm = 35;
    CHECK(label("film_format_mm", s) == L"필름 포맷 35 mm");
    CHECK(label("grain_rms_scale", s) == L"그레인 양 1.00");
    s.dir_couplers_amount = 1.1;
    CHECK(label("dir_couplers_amount", s) == L"DIR 커플러 1.10");
    set_language(Lang::En);
}

// P11-R23: the DIR values. A gamma unset reads its film's preset (and rests there), set it reads itself, the reset
// unsets it; a film choice's reset_dir_gammas unsets the gammas and keeps the amount and inhibitions; the value box takes
// what the track does not (1,000,000 at most; the tail weight 0..1), the track sits at its end.
void test_dir() {
    RenderSettings s;
    CHECK_EQ(get_value(s, "dir_gamma_samelayer_r", kAsShot), 0.5159);   // Portra 400: defaults.color.negative
    s.film = "fujifilm_velvia_100";
    CHECK_EQ(get_value(s, "dir_gamma_samelayer_r", kAsShot), 0.2398);   // velvia's row
    CHECK_EQ(get_value(s, "dir_gamma_b_to_g", kAsShot), 0.1413);
    const Control& g = *find_control("dir_gamma_samelayer_r");
    CHECK_EQ(rest_value(s, g), 0.2398);
    CHECK_EQ(rest_value(s, *find_control("dir_couplers_amount")), 1.0);
    set_value(s, "dir_gamma_samelayer_r", 0.3, kAsShot);
    CHECK(s.dir_gamma_samelayer_r == 0.3 && !s.dir_gamma_samelayer_g);
    CHECK_EQ(get_value(s, "dir_gamma_samelayer_r", kAsShot), 0.3);
    set_value(s, "dir_couplers_amount", 1.5, kAsShot);
    set_value(s, "dir_inhibition_interlayer", 1.4, kAsShot);
    RenderSettings chosen = s;   // the panel's film choice (Panel: film, scan_film, reset_dir_gammas)
    chosen.film = "kodak_portra_400";
    reset_dir_gammas(chosen);
    CHECK(!chosen.dir_gamma_samelayer_r && chosen.dir_couplers_amount == 1.5 && chosen.dir_inhibition_interlayer == 1.4);
    CHECK_EQ(get_value(chosen, "dir_gamma_samelayer_r", kAsShot), 0.5159);
    reset_value(s, "dir_gamma_samelayer_r", kAsShot);
    CHECK(!s.dir_gamma_samelayer_r);
    reset_value(s, "dir_couplers_amount", kAsShot);
    CHECK_EQ(s.dir_couplers_amount, 1.0);
    // past the track: set_value and the typed value go to 1,000,000; the track's dot at its end
    set_value(s, "dir_couplers_amount", 2e6, kAsShot);
    CHECK_EQ(s.dir_couplers_amount, 1e6);
    CHECK_EQ(typed_value(g, 1.5), 1.5);
    CHECK_EQ(typed_value(g, 1.234), 1.24);   // on the 0.02 grid
    CHECK_EQ(typed_value(g, 5e6), 1e6);
    CHECK_EQ(typed_value(g, 0.5), slider_value(g, slider_t(g, 0.5)));
    CHECK_EQ(typed_value(g, -1), 0.0);
    CHECK_EQ(slider_t(g, 1.5), 1.0);
    const Control& w = *find_control("dir_diffusion_tail_weight");
    CHECK_EQ(value_top(w), 1.0);
    CHECK_EQ(typed_value(w, 1.5), 1.0);
    const Control& k = *find_control("dir_langmuir_donor_k_r");
    CHECK_EQ(typed_value(k, 0.01), 0.1);   // upstream's lower bound
    CHECK_EQ(typed_value(k, 12.34), 12.3);
    CHECK_EQ(key_step(g, 1.5, 1), 1.5);   // past the end in the key's direction: stays
    CHECK_EQ(key_step(g, 1.5, -1), 1.0);  // toward the track: lands on its end
    s.film = "not_bundled";   // digest refuses it; the panel shows the class default
    s.dir_gamma_samelayer_r.reset();
    CHECK_EQ(get_value(s, "dir_gamma_samelayer_r", kAsShot), 0.5159);
}

// P8-R35: the app's defaults are spektrafilm's with only the app's auto exposure off (P8-R24) and, film None (P-N1), no film;
// the engine's own default stays Portra 400.
void test_app_defaults() {
    RenderSettings want;
    CHECK(want.auto_exposure && want.film == "kodak_portra_400" && want.has_film());   // so the differences are those two
    want.auto_exposure = false;
    want.film = "";
    CHECK(app_default_settings() == want);
    CHECK(!app_default_settings().has_film() && app_default_settings().print == RenderSettings{}.print);
}

// P-N1: film None is film_pick with ProfileChoice{}: film "", scan_film false, both times and the DIR gammas unset, the print
// kept; from None a film pick behaves as before (a B&W film on the colour paper puts kodak_2302 there).
void test_film_pick_none() {
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    const auto film = [&](std::string_view stock) {
        for (const ProfileChoice& f : p.films)
            if (f.stock == stock) return f;
        return ProfileChoice{};
    };
    RenderSettings s = app_default_settings();
    s = film_pick(s, film("fujifilm_provia_100f"), p);
    s.film_development_time = 9;
    s.print_development_time = 8;
    s.dir_gamma_r_to_g = 0.5;
    s.exposure_ev = 0.3;
    CHECK(s.has_film() && s.scan_film);
    const RenderSettings none = film_pick(s, ProfileChoice{}, p);
    CHECK(!none.has_film() && none.film.empty() && !none.scan_film);
    CHECK(!none.film_development_time && !none.print_development_time && !none.dir_gamma_r_to_g);
    CHECK(none.print == s.print && none.exposure_ev == 0.3);   // the paper and every other value stay
    CHECK(film_pick(app_default_settings(), ProfileChoice{}, p) == app_default_settings());   // None from None: nothing changes
    const RenderSettings bw = film_pick(app_default_settings(), film("kodak_doublex"), p);   // None -> a B&W film: paper 2302
    CHECK(bw.film == "kodak_doublex" && bw.print == "kodak_2302");
    CHECK(step_label("film", none, kAsShot, p) == std::wstring(tr(Str::Film)) + L" " + std::wstring(tr(Str::FilmNone)));
}

// plan 18 task 5 (P18-R11): the scene adjustments' fourteen rows. The table is scene_numbers(); the places are the brief's; the History names
// are the P18-R11 table's.
const Section* section_of(Str title) {
    for (const Section& s : panel_sections())
        if (s.title == title) return &s;
    return nullptr;
}

void test_scene_table() {
    size_t rows = 0;
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls) {
            if (!c.id.starts_with("scene_") || c.type != ControlType::Slider) continue;
            ++rows;
            const double* mine = scene_number(SceneAdjust{}, c.id.substr(6));
            CHECK(mine != nullptr);
            bool found = false;
            for (const SceneNumber& n : scene_numbers())
                if (n.key == c.id.substr(6)) {
                    found = true;
                    CHECK(c.min == n.min && c.max == n.max && c.def == n.def);
                    CHECK(c.step == 1 && c.scale == Scale::Linear && !c.unit.has_value());
                }
            CHECK(found);
        }
    CHECK_EQ(rows, size_t{14});
}

void test_scene_places() {
    const std::vector<Section>& all = panel_sections();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == Str::SecCalibration) {
            CHECK(i > 0 && all[i - 1].title == Str::SecWhiteBalance);
            CHECK(i + 1 < all.size() && all[i + 1].title == Str::SecSceneCurve);
        }
    const Section* cal = section_of(Str::SecCalibration);
    CHECK(cal != nullptr);
    if (cal) {
        std::vector<std::string_view> ids;
        for (const Control& c : cal->controls) ids.push_back(c.id);
        CHECK(ids == (std::vector<std::string_view>{"scene_shadows_tint", "scene_red_hue", "scene_red_saturation", "scene_green_hue",
                                                    "scene_green_saturation", "scene_blue_hue", "scene_blue_saturation"}));
    }
    const Section* basic = section_of(Str::SecBasic);
    CHECK(basic != nullptr);
    if (basic)
        for (size_t i = 0; i < basic->controls.size(); ++i)
            if (basic->controls[i].id == "scene_dehaze") {
                CHECK(i > 0 && basic->controls[i - 1].id == "edit_clarity");
                CHECK(i + 1 < basic->controls.size() && basic->controls[i + 1].id == "edit_vibrance");
            }
    const Section* grain = section_of(Str::SecGrain);
    CHECK(grain != nullptr);
    if (grain) {
        size_t at = 0;
        while (at < grain->controls.size() && grain->controls[at].id != "grain_blur") ++at;
        const std::vector<std::string_view> nr = {"scene_nr_luminance", "scene_nr_luminance_detail", "scene_nr_luminance_contrast",
                                                  "scene_nr_color",     "scene_nr_color_detail",     "scene_nr_color_smoothness"};
        CHECK(at + nr.size() + 1 == grain->controls.size());
        for (size_t k = 0; k < nr.size() && at + 1 + k < grain->controls.size(); ++k) CHECK(grain->controls[at + 1 + k].id == nr[k]);
    }
    CHECK(section_needs_film(Str::SecGrain) && !section_needs_film(Str::SecCalibration) && !section_needs_film(Str::SecBasic));   // Grain: the panel greys only its grain rows
    CHECK(tr(Str::SecCalibration, Lang::En) == L"Calibration" && tr(Str::NoiseReduction, Lang::En) == L"Noise Reduction");
    CHECK(tr(Str::NoiseReduction, Lang::Ko) == L"노이즈 감소" && tr(Str::EditDehaze, Lang::Ko) == L"디헤이즈");
}

void test_scene_values() {
    RenderSettings s;
    set_value(s, "scene_red_hue", 150, kAsShot);
    CHECK_EQ(s.scene.red_hue, 100.0);
    CHECK_EQ(get_value(s, "scene_red_hue", kAsShot), 100.0);
    reset_value(s, "scene_red_hue", kAsShot);
    CHECK_EQ(s.scene.red_hue, 0.0);
    set_value(s, "scene_nr_luminance_detail", 80, kAsShot);
    CHECK_EQ(s.scene.nr_luminance_detail, 80.0);
    reset_value(s, "scene_nr_luminance_detail", kAsShot);
    CHECK_EQ(s.scene.nr_luminance_detail, 50.0);
    CHECK(s == RenderSettings{});
    for (const SceneNumber& n : scene_numbers()) {   // every key reads and writes its own field
        RenderSettings t;
        set_value(t, "scene_" + std::string(n.key), n.max, kAsShot);
        CHECK_EQ(*scene_number(t.scene, n.key), n.max);
        CHECK_EQ(get_value(t, "scene_" + std::string(n.key), kAsShot), n.max);
    }
    bool threw = false;
    try {
        get_value(s, "scene_curve", kAsShot);   // the Scene Curve is a curve, no number
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_scene_labels() {
    RenderSettings s;
    s.scene.red_hue = 10;
    s.scene.shadows_tint = 20;
    s.scene.dehaze = 25;
    s.scene.nr_luminance_detail = 60;
    s.scene.nr_color_smoothness = 50;
    s.scene.nr_luminance = 40;
    s.scene.nr_luminance_contrast = 30;
    s.scene.nr_color = 25;
    s.scene.nr_color_detail = 45;
    s.scene.green_saturation = -15;
    const auto label = [&](std::string_view id) { return step_label(id, s, kAsShot, {}); };
    set_language(Lang::En);
    CHECK(label("scene_red_hue") == L"Red Primary Hue +10");
    CHECK(label("scene_green_saturation") == L"Green Primary Saturation -15");
    CHECK(label("scene_blue_hue") == L"Blue Primary Hue 0");
    CHECK(label("scene_shadows_tint") == L"Shadows Tint +20");
    CHECK(label("scene_dehaze") == L"Dehaze +25");
    CHECK(label("scene_nr_luminance") == L"Luminance NR 40");
    CHECK(label("scene_nr_luminance_detail") == L"Luminance NR Detail 60");
    CHECK(label("scene_nr_luminance_contrast") == L"Luminance NR Contrast 30");
    CHECK(label("scene_nr_color") == L"Color NR 25");
    CHECK(label("scene_nr_color_detail") == L"Color NR Detail 45");
    CHECK(label("scene_nr_color_smoothness") == L"Color NR Smoothness 50");
    CHECK(label("calibration_reset") == L"Calibration Reset");
    set_language(Lang::Ko);
    CHECK(label("scene_red_hue") == L"빨강 원색 색상 +10");
    CHECK(label("scene_dehaze") == L"디헤이즈 +25");
    CHECK(label("scene_nr_luminance_detail") == L"광도 NR 세부 60");
    CHECK(label("scene_nr_color_smoothness") == L"색상 NR 매끄러움 50");
    CHECK(label("scene_shadows_tint") == L"섀도 틴트 +20");
    CHECK(label("calibration_reset") == L"카메라 보정 되돌림");
    set_language(Lang::En);
    for (const Lang l : {Lang::En, Lang::Ko})   // every row has words in both languages
        for (const Section& sec : panel_sections())
            for (const Control& c : sec.controls)
                if (c.id.starts_with("scene_") && c.type == ControlType::Slider) CHECK(!tr(c.label, l).empty());
}

void test_scene_section_reset() {
    RenderSettings s;
    s.grain_seed = 77;
    for (const SceneNumber& n : scene_numbers()) *scene_number(s.scene, n.key) = n.max;
    s.edit.clarity = 30;
    const RenderSettings all = s;
    RenderSettings c = all;
    reset_section(c, "calibration");
    SceneAdjust want = all.scene;
    for (const std::string_view k : {"shadows_tint", "red_hue", "red_saturation", "green_hue", "green_saturation", "blue_hue", "blue_saturation"})
        *scene_number(want, k) = *scene_number(SceneAdjust{}, k);
    CHECK(c.scene == want && c.edit == all.edit);
    RenderSettings b = all;
    reset_section(b, "basic");
    want = all.scene;
    want.dehaze = 0;
    CHECK(b.scene == want && b.edit.clarity == 0);
    RenderSettings g = all;
    reset_section(g, "grain");
    want = all.scene;
    for (const SceneNumber& n : scene_numbers())
        if (n.key.starts_with("nr_")) *scene_number(want, n.key) = n.def;
    CHECK(g.scene == want && g.grain_seed == 77);
}

// plan 19 task 3 (P19-R12): the Detail section's rows are sharpen_numbers()'s, steps 1, 0.1, 1, 1
void test_sharpen_table() {
    constexpr double steps[] = {1, 0.1, 1, 1};
    size_t rows = 0;
    for (const SceneNumber& n : sharpen_numbers()) {
        const std::string id = "sharpen_" + std::string(n.key);
        const Control* c = find_control(id);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(c->type == ControlType::Slider && c->min == n.min && c->max == n.max && c->def == n.def);
        CHECK(c->step == steps[rows] && c->scale == Scale::Linear && !c->unit.has_value());
        ++rows;
    }
    CHECK_EQ(rows, size_t{4});
}

void test_sharpen_place() {
    const std::vector<Section>& all = panel_sections();
    size_t at = all.size();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == Str::SecDetail) at = i;
    CHECK(at > 0 && at + 1 < all.size());
    if (at > 0 && at + 1 < all.size()) {
        CHECK(all[at - 1].title == Str::SecColorGrading && all[at + 1].title == Str::SecBorder);
        std::vector<std::string_view> ids;
        for (const Control& c : all[at].controls) ids.push_back(c.id);
        CHECK(ids == (std::vector<std::string_view>{"sharpen_amount", "sharpen_radius", "sharpen_detail", "sharpen_masking"}));
    }
    CHECK(!section_needs_film(Str::SecDetail));
}

void test_sharpen_values() {
    RenderSettings s;
    set_value(s, "sharpen_amount", 200, kAsShot);
    CHECK_EQ(s.sharpen.amount, 150.0);
    set_value(s, "sharpen_radius", 0.1, kAsShot);
    CHECK_EQ(s.sharpen.radius, 0.5);
    set_value(s, "sharpen_detail", 60, kAsShot);
    set_value(s, "sharpen_masking", 40, kAsShot);
    CHECK_EQ(get_value(s, "sharpen_detail", kAsShot), 60.0);
    CHECK_EQ(get_value(s, "sharpen_masking", kAsShot), 40.0);
    for (const char* id : {"sharpen_amount", "sharpen_radius", "sharpen_detail", "sharpen_masking"}) reset_value(s, id, kAsShot);
    CHECK(s == RenderSettings{});
    for (const SceneNumber& n : sharpen_numbers()) {   // every key reads and writes its own field and digests
        RenderSettings t;
        set_value(t, "sharpen_" + std::string(n.key), n.max, kAsShot);
        CHECK_EQ(*sharpen_number(t.sharpen, n.key), n.max);
        CHECK(digest_ok(t, std::string(n.key)));
    }
}

void test_sharpen_labels() {
    RenderSettings s;
    s.sharpen = Sharpen{40, 1.5, 25, 30};
    const auto label = [&](std::string_view id) { return step_label(id, s, kAsShot, {}); };
    set_language(Lang::En);
    CHECK(label("sharpen_amount") == L"Sharpening Amount 40");
    CHECK(label("sharpen_radius") == L"Sharpening Radius 1.5");
    CHECK(label("sharpen_detail") == L"Sharpening Detail 25");
    CHECK(label("sharpen_masking") == L"Sharpening Masking 30");
    CHECK(label("detail_reset") == L"Detail Reset");
    set_language(Lang::Ko);
    CHECK(label("sharpen_amount") == L"샤프닝 양 40");
    CHECK(label("sharpen_radius") == L"샤프닝 반경 1.5");
    CHECK(label("sharpen_detail") == L"샤프닝 세부 25");
    CHECK(label("sharpen_masking") == L"샤프닝 마스킹 30");
    CHECK(label("detail_reset") == L"디테일 되돌림");
    set_language(Lang::En);
    for (const Lang l : {Lang::En, Lang::Ko})
        for (const Str t : {Str::SecDetail, Str::SharpAmount, Str::SharpRadius, Str::SharpMasking, Str::NrDetail})
            CHECK(!tr(t, l).empty());
}

void test_sharpen_section_reset() {
    RenderSettings s;
    s.grain_seed = 77;
    s.sharpen = Sharpen{150, 3.0, 80, 60};
    s.scene.red_hue = 30;
    s.edit.clarity = 30;
    const RenderSettings before = s;
    reset_section(s, "detail");
    CHECK(s.sharpen == Sharpen{});
    CHECK(s.scene == before.scene && s.edit == before.edit && s.grain_seed == 77);
}

// plan 20 task 5 (P20-R14): the Lens Corrections rows: two switches (on) and two sliders 0..200, step 1, 100
void test_lens_table() {
    for (const char* id : {"lens_distortion", "lens_vignetting"}) {
        const Control* c = find_control(id);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(c->type == ControlType::Slider && c->min == 0 && c->max == 200 && c->step == 1 && c->def == 100);
        CHECK(c->scale == Scale::Linear && !c->unit.has_value());
    }
    for (const char* id : {"lens_profile", "lens_ca"}) {
        const Control* c = find_control(id);
        CHECK(c != nullptr);
        if (c) CHECK(c->type == ControlType::Toggle && c->def == 1 && c->min == 0 && c->max == 1);
    }
}

void test_lens_place() {
    const std::vector<Section>& all = panel_sections();
    size_t at = all.size();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == Str::SecLens) at = i;
    CHECK(at > 0 && at < all.size());
    if (at > 0 && at < all.size()) {
        CHECK(all[at - 1].title == Str::SecCrop);
        std::vector<std::string_view> ids;
        for (const Control& c : all[at].controls) ids.push_back(c.id);
        CHECK(ids == (std::vector<std::string_view>{"lens_profile", "lens_ca", "lens_distortion", "lens_vignetting", "lens_manual_distortion", "defringe_purple",
                                                    "defringe_purple_lo", "defringe_purple_hi", "defringe_green", "defringe_green_lo", "defringe_green_hi",
                                                    "lens_manual_vignetting", "lens_manual_midpoint"}));
    }
    CHECK(!section_needs_film(Str::SecLens));
}

void test_lens_values() {
    RenderSettings s;
    set_value(s, "lens_distortion", 250, kAsShot);
    CHECK_EQ(s.lens.distortion, 200.0);
    set_value(s, "lens_vignetting", 40, kAsShot);
    CHECK_EQ(get_value(s, "lens_vignetting", kAsShot), 40.0);
    set_value(s, "lens_profile", 0, kAsShot);
    CHECK(!s.lens.profile && get_value(s, "lens_profile", kAsShot) == 0);
    set_value(s, "lens_ca", 0, kAsShot);
    CHECK(!s.lens.ca);
    for (const char* id : {"lens_profile", "lens_ca", "lens_distortion", "lens_vignetting"}) reset_value(s, id, kAsShot);
    CHECK(s == RenderSettings{});
    for (const char* id : {"lens_distortion", "lens_vignetting"}) {   // the ends digest
        RenderSettings t;
        set_value(t, id, 0, kAsShot);
        CHECK(digest_ok(t, id));
        set_value(t, id, 200, kAsShot);
        CHECK(digest_ok(t, id));
    }
}

void test_lens_labels() {
    RenderSettings s;
    s.lens.distortion = 80;
    s.lens.vignetting = 150;
    s.lens.profile = s.lens.ca = false;
    const auto label = [&](std::string_view id) { return step_label(id, s, kAsShot, {}); };
    set_language(Lang::En);
    CHECK(label("lens_distortion") == L"Distortion 80");
    CHECK(label("lens_vignetting") == L"Vignetting 150");
    CHECK(label("lens_profile") == L"Enable Profile Corrections Off");
    CHECK(label("lens_ca") == L"Remove Chromatic Aberration Off");
    CHECK(label("lens_reset") == L"Lens Corrections Reset");
    s.lens.profile = true;
    CHECK(label("lens_profile") == L"Enable Profile Corrections On");
    set_language(Lang::Ko);
    s.lens.profile = false;
    CHECK(label("lens_distortion") == L"왜곡 80");
    CHECK(label("lens_vignetting") == L"비네팅 150");
    CHECK(label("lens_profile") == L"프로필 보정 사용 끄기");
    CHECK(label("lens_ca") == L"색수차 제거 끄기");
    set_language(Lang::En);
    for (const Lang l : {Lang::En, Lang::Ko})
        for (const Str t : {Str::SecLens, Str::LensProfile, Str::LensCa, Str::LensDistortion, Str::LensVignetting, Str::LensInfoSony,
                            Str::LensInfoDng, Str::LensInfoNone})
            CHECK(!tr(t, l).empty());
    CHECK(tr(Str::LensInfoSony, Lang::En) == L"Profile: Built-in (Sony)" && tr(Str::LensInfoNone, Lang::En) == L"No profile in this file");
}

// plan 20b task 5 (P20b-R12): the Manual rows' ranges and defaults, the hue ends' stop, the History names (both languages), reset
void test_lens_manual() {
    struct Row { const char* id; double min, max, def; };
    const Row rows[] = {{"lens_manual_distortion", -100, 100, 0}, {"defringe_purple", 0, 20, 0},  {"defringe_purple_lo", 0, 100, 30},
                        {"defringe_purple_hi", 0, 100, 70},       {"defringe_green", 0, 20, 0},   {"defringe_green_lo", 0, 100, 40},
                        {"defringe_green_hi", 0, 100, 60},        {"lens_manual_vignetting", -100, 100, 0}, {"lens_manual_midpoint", 0, 100, 50}};
    for (const Row& r : rows) {
        const Control* c = find_control(r.id);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(c->type == ControlType::Slider && c->min == r.min && c->max == r.max && c->step == 1 && c->def == r.def);
        RenderSettings s;
        CHECK_EQ(get_value(s, r.id, kAsShot), r.def);
        set_value(s, r.id, r.max, kAsShot);   // the ends digest (a hue end stops short of the other)
        CHECK(digest_ok(s, r.id));
        set_value(s, r.id, r.min, kAsShot);
        CHECK(digest_ok(s, r.id));
        set_value(s, r.id, 33, kAsShot);
        reset_value(s, r.id, kAsShot);
        CHECK(s == RenderSettings{});
    }
    RenderSettings s;
    set_value(s, "defringe_purple_lo", 75, kAsShot);   // past 70 - 10: stops at 60
    CHECK_EQ(s.lens.defringe.purple_lo, 60.0);
    set_value(s, "defringe_purple_hi", 5, kAsShot);   // below 60 + 10: stops at 70
    CHECK_EQ(s.lens.defringe.purple_hi, 70.0);
    set_value(s, "defringe_green_hi", 0, kAsShot);
    CHECK_EQ(s.lens.defringe.green_hi, 50.0);
    set_value(s, "defringe_green_lo", 100, kAsShot);
    CHECK_EQ(s.lens.defringe.green_lo, 40.0);
    RenderSettings t;
    t.lens.manual_distortion = 30;
    t.lens.manual_vignetting = -20;
    t.lens.manual_midpoint = 40;
    t.lens.defringe.purple = 8;
    t.lens.defringe.purple_lo = 25;
    t.lens.defringe.purple_hi = 75;
    t.lens.defringe.green = 3;
    t.lens.defringe.green_lo = 35;
    t.lens.defringe.green_hi = 65;
    const auto label = [&](std::string_view id) { return step_label(id, t, kAsShot, {}); };
    set_language(Lang::En);
    CHECK(label("lens_manual_distortion") == L"Manual Distortion +30");
    CHECK(label("defringe_purple") == L"Defringe Purple Amount 8");
    CHECK(label("defringe_purple_lo") == L"Defringe Purple Hue 25" && label("defringe_purple_hi") == L"Defringe Purple Hue 75");
    CHECK(label("defringe_green") == L"Defringe Green Amount 3");
    CHECK(label("defringe_green_lo") == L"Defringe Green Hue 35" && label("defringe_green_hi") == L"Defringe Green Hue 65");
    CHECK(label("lens_manual_vignetting") == L"Lens Vignetting Amount -20");
    CHECK(label("lens_manual_midpoint") == L"Lens Vignetting Midpoint 40");
    set_language(Lang::Ko);
    CHECK(label("lens_manual_distortion") == L"수동 왜곡 +30");
    CHECK(label("lens_manual_midpoint") == L"렌즈 비네팅 중간점 40");
    set_language(Lang::En);
    for (const Lang l : {Lang::En, Lang::Ko})
        for (const Str n : {Str::LensManual, Str::DefringePurpleAmount, Str::DefringePurpleHueLo, Str::DefringePurpleHueHi, Str::DefringeGreenAmount,
                            Str::DefringeGreenHueLo, Str::DefringeGreenHueHi, Str::LensVigAmount, Str::LensVigMidpoint, Str::StepManualDistortion,
                            Str::StepDefringePurpleAmount, Str::StepDefringePurpleHue, Str::StepDefringeGreenAmount, Str::StepDefringeGreenHue,
                            Str::StepLensVigAmount, Str::StepLensVigMidpoint, Str::LensInfoOlympus, Str::LensInfoPanasonic, Str::LensInfoFujifilm})
            CHECK(!tr(n, l).empty());
    CHECK(tr(Str::LensInfoFujifilm, Lang::En) == L"Profile: Built-in (Fujifilm)");
    // the Manual rows are in the Lens group's reset and its copy
    RenderSettings u = t;
    reset_section(u, "lens");
    CHECK(u.lens == LensCorrection{});
}

void test_lens_section_reset() {
    RenderSettings s;
    s.grain_seed = 77;
    s.lens = LensCorrection{false, false, 30, 170};
    s.geometry.angle = 5;
    s.scene.red_hue = 30;
    const RenderSettings before = s;
    reset_section(s, "lens");
    CHECK(s.lens == LensCorrection{});
    CHECK(s.geometry == before.geometry && s.scene == before.scene && s.grain_seed == 77);
}

// plan 21 task 4 (P21-R15): the Transform rows. transform_table: the seven sliders' range, step and default; Constrain Crop a switch, off; Upright six chips (plan 21b)
void test_transform_table() {
    struct Row { const char* id; double min, max, step, def; };
    for (const Row& r : {Row{"transform_vertical", -100, 100, 1, 0}, Row{"transform_horizontal", -100, 100, 1, 0}, Row{"transform_rotate", -10, 10, 0.1, 0},
                         Row{"transform_aspect", -100, 100, 1, 0}, Row{"transform_scale", 50, 150, 1, 100}, Row{"transform_x_offset", -100, 100, 1, 0},
                         Row{"transform_y_offset", -100, 100, 1, 0}}) {
        const Control* c = find_control(r.id);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(c->type == ControlType::Slider && c->min == r.min && c->max == r.max && c->step == r.step && c->def == r.def);
        CHECK(c->scale == Scale::Linear && !c->unit.has_value());
    }
    const Control* k = find_control("transform_constrain");
    CHECK(k && k->type == ControlType::Toggle && k->def == 0 && k->min == 0 && k->max == 1);
    const Control* u = find_control("transform_upright");
    CHECK(u && u->type == ControlType::Buttons && u->def == 0 && u->min == 0 && u->max == 5);   // Buttons 0..5 = int(Upright)
}

void test_transform_place() {
    const std::vector<Section>& all = panel_sections();
    size_t at = all.size();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == Str::SecTransform) at = i;
    CHECK(at > 0 && at < all.size());
    if (at > 0 && at < all.size()) {
        CHECK(all[at - 1].title == Str::SecLens);
        std::vector<std::string_view> ids;
        for (const Control& c : all[at].controls) ids.push_back(c.id);
        CHECK(ids == (std::vector<std::string_view>{"transform_upright", "transform_vertical", "transform_horizontal", "transform_rotate", "transform_aspect",
                                                    "transform_scale", "transform_x_offset", "transform_y_offset", "transform_constrain"}));
    }
    CHECK(!section_needs_film(Str::SecTransform));
}

void test_transform_values() {
    RenderSettings s;
    set_value(s, "transform_rotate", 12, kAsShot);
    CHECK_EQ(s.transform.rotate, 10.0);
    set_value(s, "transform_scale", 10, kAsShot);
    CHECK_EQ(s.transform.scale, 50.0);
    set_value(s, "transform_vertical", -250, kAsShot);
    CHECK_EQ(get_value(s, "transform_vertical", kAsShot), -100.0);
    set_value(s, "transform_horizontal", 30, kAsShot);
    set_value(s, "transform_aspect", -30, kAsShot);
    set_value(s, "transform_x_offset", 20, kAsShot);
    set_value(s, "transform_y_offset", -20, kAsShot);
    set_value(s, "transform_constrain", 1, kAsShot);
    set_value(s, "transform_upright", 2, kAsShot);
    CHECK(s.transform.constrain && s.transform.upright == Upright::Guided && get_value(s, "transform_upright", kAsShot) == 2);
    set_value(s, "transform_upright", 4, kAsShot);   // plan 21b: the chip's index is int(Upright)
    CHECK(s.transform.upright == Upright::Vertical && get_value(s, "transform_upright", kAsShot) == 4);
    for (int i = 0; i < 6; ++i) {
        set_value(s, "transform_upright", i, kAsShot);
        CHECK(s.transform.upright == Upright(i) && get_value(s, "transform_upright", kAsShot) == i);
    }
    set_value(s, "transform_upright", 2, kAsShot);
    CHECK(digest_ok(s, "transform all"));
    for (const char* id : {"transform_upright", "transform_vertical", "transform_horizontal", "transform_rotate", "transform_aspect", "transform_scale",
                           "transform_x_offset", "transform_y_offset", "transform_constrain"})
        reset_value(s, id, kAsShot);
    CHECK(s == RenderSettings{});
    for (const Control& c : panel_sections()[2].controls) {   // the ends digest
        if (c.type != ControlType::Slider) continue;
        for (const double v : {c.min, c.max}) {
            RenderSettings t;
            set_value(t, c.id, v, kAsShot);
            CHECK(digest_ok(t, c.id));
        }
    }
    RenderSettings off;
    set_value(off, "transform_upright", 0, kAsShot);
    CHECK(off.transform.upright == Upright::Off);
}

void test_transform_labels() {
    RenderSettings s;
    s.transform.vertical = -20;
    s.transform.rotate = 2.5;
    s.transform.scale = 110;
    s.transform.constrain = true;
    s.transform.upright = Upright::Guided;
    const auto label = [&](std::string_view id) { return step_label(id, s, kAsShot, {}); };
    set_language(Lang::En);
    CHECK(label("transform_vertical") == L"Vertical -20");
    CHECK(label("transform_rotate") == L"Rotate +2.5");   // value_text's "+" on a signed range, as every signed slider
    CHECK(label("transform_scale") == L"Scale 110");
    CHECK(label("transform_constrain") == L"Constrain Crop On");
    CHECK(label("transform_upright") == L"Upright Guided");
    CHECK(label("transform_reset") == L"Transform Reset");
    s.transform.constrain = false;
    s.transform.upright = Upright::Off;
    CHECK(label("transform_constrain") == L"Constrain Crop Off" && label("transform_upright") == L"Upright Off");
    set_language(Lang::Ko);
    s.transform.upright = Upright::Guided;
    CHECK(label("transform_vertical") == L"세로 원근 -20");
    CHECK(label("transform_rotate") == L"회전 +2.5");
    CHECK(label("transform_scale") == L"크기 110");
    CHECK(label("transform_upright") == L"업라이트 안내선");
    for (const auto& [u, ko, en] : {std::tuple{Upright::Auto, L"자동", L"Auto"}, std::tuple{Upright::Level, L"수평", L"Level"},
                                    std::tuple{Upright::Vertical, L"세로", L"Vertical"}, std::tuple{Upright::Full, L"전체", L"Full"}}) {   // plan 21b
        s.transform.upright = u;
        CHECK(label("transform_upright") == std::wstring(L"업라이트 ") + ko);
        set_language(Lang::En);
        CHECK(label("transform_upright") == std::wstring(L"Upright ") + en);
        set_language(Lang::Ko);
    }
    s.transform.upright = Upright::Guided;
    CHECK(label("transform_reset") == std::wstring(L"변형 ") + std::wstring(tr(Str::SectionReset)));
    s.transform.constrain = true;
    CHECK(label("transform_constrain") == std::wstring(L"자르기 제한 ") + std::wstring(tr(Str::On)));
    set_language(Lang::En);
    for (const Lang l : {Lang::En, Lang::Ko})
        for (const Str t : {Str::SecTransform, Str::TfUpright, Str::TfUprightOff, Str::TfUprightGuided, Str::TfUprightAuto, Str::TfUprightLevel, Str::TfUprightVertical, Str::TfUprightFull,
                            Str::TfUprightNone, Str::TfUprightWait, Str::TfVertical, Str::TfHorizontal, Str::TfRotate,
                            Str::TfAspect, Str::TfScale, Str::TfXOffset, Str::TfYOffset, Str::TfConstrain})
            CHECK(!tr(t, l).empty());
}

void test_transform_section_reset() {
    RenderSettings s;
    s.grain_seed = 77;
    s.transform.vertical = -30;
    s.transform.upright = Upright::Guided;
    s.transform.constrain = true;
    s.transform.guides = {{{0.1, 0.1}, {0.2, 0.9}}};
    s.geometry.angle = 5;
    s.lens = LensCorrection{false, false, 30, 170};
    const RenderSettings before = s;
    reset_section(s, "transform");
    CHECK(s.transform == Transform{});
    CHECK(s.geometry == before.geometry && s.lens == before.lens && s.grain_seed == 77);
}

// plan 25c (P25c-R3, Review Focus 1): the Exposure slider is the exposure the photo shows, the metered value on an automatic photo
void test_exposure_value() {
    std::cout << "exposure_value\n";
    RenderSettings s;
    s.auto_exposure = true;
    s.ae_ev = 1.25;
    s.exposure_ev = 0;
    CHECK_EQ(get_value(s, "exposure_ev", kAsShot), 1.25);
    RenderSettings off = s;
    off.auto_exposure = false;
    CHECK_EQ(get_value(off, "exposure_ev", kAsShot), 0.0);
    const Control& c = *find_control("exposure_ev");
    CHECK_EQ(key_step(c, get_value(s, "exposure_ev", kAsShot), 1), 1.3);   // one grid step from what the slider shows
    RenderSettings set = s;
    set_value(set, "exposure_ev", 0.5, kAsShot);
    CHECK(set.exposure_ev == 0.5 && set.ae_ev == 0);
    RenderSettings reset = s;
    reset.exposure_ev = 0.7;
    reset_value(reset, "exposure_ev", kAsShot);
    CHECK(reset.exposure_ev == 0 && reset.ae_ev == 0);
}

// P25c-R4, R6: the photo's auto state after a committed change
void test_auto_after() {
    std::cout << "auto_after\n";
    CHECK(photo_auto_after("exposure_ev", false, true) == false);
    CHECK(photo_auto_after("exposure_ev", true, false) == true);
    for (const bool b : {false, true}) CHECK(photo_auto_after("film", false, b) == b);
    CHECK(photo_auto_after("exposure_reset", false, false) == true);
    CHECK(photo_auto_after("reset", false, false) == true);
}

// P25c-R6: an automatic exposure step is "Exposure Auto"; one set by hand keeps its value name
void test_exposure_label() {
    std::cout << "exposure_label\n";
    const ProfileChoices none;
    RenderSettings a;
    a.auto_exposure = true;
    a.ae_ev = 0.9;
    RenderSettings u;
    u.auto_exposure = false;
    u.exposure_ev = 0.5;
    set_language(Lang::En);
    CHECK(step_label("exposure_ev", a, kAsShot, none) == L"Exposure Auto");
    CHECK(step_label("exposure_ev", u, kAsShot, none) == L"Exposure +0.50 EV");
    set_language(Lang::Ko);
    CHECK(step_label("exposure_ev", a, kAsShot, none) == L"노출 자동");
    CHECK(step_label("exposure_ev", u, kAsShot, none) == L"노출 +0.50 EV");
    set_language(Lang::En);
}

}  // namespace

int main() {
    test_exposure_value();
    test_auto_after();
    test_exposure_label();
    test_transform_table();
    test_transform_place();
    test_transform_values();
    test_transform_labels();
    test_transform_section_reset();
    test_lens_table();
    test_lens_place();
    test_lens_values();
    test_lens_labels();
    test_lens_manual();
    test_lens_section_reset();
    test_sharpen_table();
    test_sharpen_place();
    test_sharpen_values();
    test_sharpen_labels();
    test_sharpen_section_reset();
    test_scene_table();
    test_scene_places();
    test_scene_values();
    test_scene_labels();
    test_scene_section_reset();
    test_app_defaults();
    test_film_pick_none();
    test_table();
    test_ranges_and_defaults();
    test_white_balance();
    test_wb_pick();
    test_relative_wb();
    test_slider_mapping();
    test_uniformity();
    test_units();
    test_curve_controls();
    test_step_labels();
    test_dir();
    test_profile_choices();
    test_film_pick();
    test_scan_invert();
    test_card_shelves();
    return check_result();
}
