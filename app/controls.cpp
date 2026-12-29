#include "app/controls.hpp"

#include <QtCore/qnamespace.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <exception>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/copy_settings.hpp"
#include "app/curve_edit.hpp"
#include "app/grade_math.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/profile.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

namespace {

// The plain number fields, by id; S is RenderSettings or const RenderSettings.
template <class S>
auto number_field(S& s, std::string_view id) -> decltype(&s.exposure_ev) {
    if (id == "exposure_ev") return &s.exposure_ev;
    if (id == "crop_angle") return &s.geometry.angle;   // plan 15c: MainWindow turns the angle into the whole geometry (with_angle)
    if (id == "lens_distortion") return &s.lens.distortion;   // plan 20 (P20-R14)
    if (id == "lens_vignetting") return &s.lens.vignetting;
    if (id == "lens_manual_distortion") return &s.lens.manual_distortion;   // plan 20b (P20b-R12): the Manual rows
    if (id == "lens_manual_vignetting") return &s.lens.manual_vignetting;
    if (id == "lens_manual_midpoint") return &s.lens.manual_midpoint;
    if (id == "defringe_purple") return &s.lens.defringe.purple;
    if (id == "defringe_purple_lo") return &s.lens.defringe.purple_lo;
    if (id == "defringe_purple_hi") return &s.lens.defringe.purple_hi;
    if (id == "defringe_green") return &s.lens.defringe.green;
    if (id == "defringe_green_lo") return &s.lens.defringe.green_lo;
    if (id == "defringe_green_hi") return &s.lens.defringe.green_hi;
    if (id == "transform_vertical") return &s.transform.vertical;   // plan 21 (P21-R15)
    if (id == "transform_horizontal") return &s.transform.horizontal;
    if (id == "transform_rotate") return &s.transform.rotate;
    if (id == "transform_aspect") return &s.transform.aspect;
    if (id == "transform_scale") return &s.transform.scale;
    if (id == "transform_x_offset") return &s.transform.x_offset;
    if (id == "transform_y_offset") return &s.transform.y_offset;
    if (id == "film_exposure_ev") return &s.film_exposure_ev;
    if (id == "dir_couplers_amount") return &s.dir_couplers_amount;
    if (id == "dir_inhibition_samelayer") return &s.dir_inhibition_samelayer;
    if (id == "dir_inhibition_interlayer") return &s.dir_inhibition_interlayer;
    if (id == "dir_langmuir_donor_k_r") return &s.dir_langmuir_donor_k_r;
    if (id == "dir_langmuir_donor_k_g") return &s.dir_langmuir_donor_k_g;
    if (id == "dir_langmuir_donor_k_b") return &s.dir_langmuir_donor_k_b;
    if (id == "dir_langmuir_receiver_k_r") return &s.dir_langmuir_receiver_k_r;
    if (id == "dir_langmuir_receiver_k_g") return &s.dir_langmuir_receiver_k_g;
    if (id == "dir_langmuir_receiver_k_b") return &s.dir_langmuir_receiver_k_b;
    if (id == "dir_diffusion_size_um") return &s.dir_diffusion_size_um;
    if (id == "dir_diffusion_tail_um") return &s.dir_diffusion_tail_um;
    if (id == "dir_diffusion_tail_weight") return &s.dir_diffusion_tail_weight;
    if (id == "print_exposure") return &s.print_exposure;
    if (id == "y_filter_shift") return &s.y_filter_shift;
    if (id == "m_filter_shift") return &s.m_filter_shift;
    if (id == "film_format_mm") return &s.film_format_mm;
    if (id == "grain_rms_scale") return &s.grain_rms_scale;
    if (id == "grain_uniformity_offset") return &s.grain_uniformity_offset;
    if (id == "grain_blur") return &s.grain_blur;
    if (id == "mist_strength") return &s.mist.strength;
    if (id == "mist_spatial_scale") return &s.mist.spatial_scale;
    if (id == "mist_halo_warmth") return &s.mist.halo_warmth;
    if (id == "halation_amount") return &s.halation_amount;
    if (id == "halation_spatial_scale") return &s.halation_spatial_scale;
    // plan 15 (P15-R5): the marks keys, "marks.leak.amount" as "leak_amount"
    if (id == "leak_amount") return &s.marks.leak.amount;
    if (id == "leak_size") return &s.marks.leak.size;
    if (id == "stamp_size") return &s.marks.stamp.size;
    if (id == "stamp_ev") return &s.marks.stamp.ev;
    if (id == "border_width") return &s.marks.border.width;
    if (id.starts_with("edit_")) return edit_number(s.edit, id.substr(5));   // P12-R8: the edit layer's own table
    if (id.starts_with("scene_"))   // plan 18 (P18-R11): "scene_" + the SceneAdjust key; scene_curve has none
        if (auto* p = scene_number(s.scene, id.substr(6))) return p;
    if (id.starts_with("sharpen_"))   // plan 19 (P19-R12): "sharpen_" + the Sharpen key
        if (auto* p = sharpen_number(s.sharpen, id.substr(8))) return p;
    return nullptr;
}

template <class S>
auto bool_field(S& s, std::string_view id) -> decltype(&s.scan_film) {
    if (id == "scan_film") return &s.scan_film;
    if (id == "lens_profile") return &s.lens.profile;
    if (id == "lens_ca") return &s.lens.ca;
    if (id == "transform_constrain") return &s.transform.constrain;
    if (id == "dir_couplers_active") return &s.dir_couplers_active;
    if (id == "grain_active") return &s.grain_active;
    if (id == "mist_active") return &s.mist.active;
    if (id == "halation_active") return &s.halation_active;
    if (id == "leak_active") return &s.marks.leak.active;
    if (id == "stamp_active") return &s.marks.stamp.active;
    return nullptr;
}

// The index of a DIR gamma id in kDirGammaSettings, else -1.
int gamma_index(std::string_view id) {
    for (size_t i = 0; i < std::size(kDirGammaSettings); ++i)
        if (id == kDirGammaSettings[i].first) return int(i);
    return -1;
}

// The gamma's preset for s's film (dir_gamma_preset, digest's profile cache); a film that is not bundled shows the
// class default (it renders nothing: digest refuses it).
double gamma_preset(const RenderSettings& s, int i) {
    DirGammas g;
    try {
        g = s.film.empty() ? dir_gamma_preset(ProfileInfo{}) : dir_gamma_preset(s.film, data_dir());   // film None: the class default, no throw
    } catch (const std::exception&) {
        g = dir_gamma_preset(ProfileInfo{});
    }
    return dir_gamma(std::as_const(g), size_t(i));
}

// The wheel controls' names, in the wheel order of grade_math.hpp.
constexpr std::string_view kWheelNames[kWheelCount] = {"shadows", "midtones", "highlights", "global"};
GradeWheel EditLayer::*const kWheelMembers[kWheelCount] = {&EditLayer::grade_shadows, &EditLayer::grade_midtones,
                                                           &EditLayer::grade_highlights, &EditLayer::grade_global};

// The index of v in a choice's names, 0 for a name that is not there (as the other choices)
template <size_t N>
double index_in(const std::string_view (&names)[N], const std::string& v) {
    const auto it = std::find(std::begin(names), std::end(names), v);
    return it == std::end(names) ? 0 : double(it - std::begin(names));
}

[[noreturn]] void no_number(std::string_view id) {
    throw std::invalid_argument("control '" + std::string(id) + "' has no number value");
}

}  // namespace

RenderSettings app_default_settings() {
    RenderSettings s;
    s.auto_exposure = false;   // P8-R24: photos open at 0 EV, no metering
    s.film = "";               // film None (P-N1): a photo opens as itself; the engine and CLI default stays Portra
    return s;
}

// Ranges and steps: spektrafilm GUI param_manifest.py (3bb2c2d) where it gives them; the report of task 9 lists the
// source of every number. The manifest's min 0 of print_exposure is excluded by digest(), so the first value of the
// manifest's step grid above 0 is the min. The grain amount and uniformity are plan 10's P10-R3 (a multiple of the
// film's RMS, an offset from the film's uniformity); the grain blur keeps the GUI's step, its default is 28bf883's.
namespace {
// P12-R9: the Color Mixer's 24 sliders, tab by tab (hsl_field's order), each labelled with its colour; ranges and defaults
// are edit_numbers()'s (a test holds them equal)
Section color_mixer_section() {
    constexpr Str colours[8] = {Str::HslRed,  Str::HslOrange, Str::HslYellow, Str::HslGreen,
                                Str::HslAqua, Str::HslBlue,   Str::HslPurple, Str::HslMagenta};
    Section s{Str::SecColorMixer, {}};
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row)
            s.controls.push_back({hsl_field(tab, row), colours[row], ControlType::Slider, -100, 100, 1, 0});
    return s;
}

// P12-R10: each wheel then its Luminance (in the wheel order), then Blending and Balance; the panel puts the wheels and their
// Luminance rows in the 3-Way / single-wheel block and the last two under it
Section color_grading_section() {
    constexpr Str names[kWheelCount] = {Str::GradeShadows, Str::GradeMidtones, Str::GradeHighlights, Str::GradeGlobal};
    constexpr std::string_view wheels[kWheelCount] = {"edit_grade_shadows", "edit_grade_midtones", "edit_grade_highlights",
                                                      "edit_grade_global"};
    constexpr std::string_view lums[kWheelCount] = {"edit_grade_shadows_luminance", "edit_grade_midtones_luminance",
                                                    "edit_grade_highlights_luminance", "edit_grade_global_luminance"};
    Section s{Str::SecColorGrading, {}};
    for (int w = 0; w < kWheelCount; ++w) {
        s.controls.push_back({wheels[w], names[w], ControlType::Wheels});
        s.controls.push_back({lums[w], Str::HslLuminance, ControlType::Slider, -1, 1, 0.01, 0});
    }
    s.controls.push_back({"edit_blending", Str::GradeBlending, ControlType::Slider, 0, 100, 1, 50});
    s.controls.push_back({"edit_balance", Str::GradeBalance, ControlType::Slider, -100, 100, 1, 0});
    return s;
}

// plan 18 task 5 (P18-R11): one of the scene adjustments' fourteen sliders; id is "scene_" + the key, and the range and default are
// scene_numbers()'s (no hand-written number to part from the table)
Control scene_slider(std::string_view id, Str label) {
    for (const SceneNumber& n : scene_numbers())
        if (n.key == id.substr(6)) return {id, label, ControlType::Slider, n.min, n.max, 1, n.def};
    throw std::logic_error("no scene number '" + std::string(id) + "'");
}

// plan 19 task 3 (P19-R12): one of the sharpening's four sliders; id is "sharpen_" + the key, range and default from sharpen_numbers()
Control sharpen_slider(std::string_view id, Str label, double step) {
    for (const SceneNumber& n : sharpen_numbers())
        if (n.key == id.substr(8)) return {id, label, ControlType::Slider, n.min, n.max, step, n.def};
    throw std::logic_error("no sharpen number '" + std::string(id) + "'");
}

// the History name of a Calibration or Noise Reduction row (P18-R11); the rows' own labels are too short for a History row ("Hue" of which colour)
Str scene_step_name(std::string_view id) {
    constexpr std::pair<std::string_view, Str> names[] = {
        {"scene_red_hue", Str::StepCalRedHue},       {"scene_red_saturation", Str::StepCalRedSat},
        {"scene_green_hue", Str::StepCalGreenHue},   {"scene_green_saturation", Str::StepCalGreenSat},
        {"scene_blue_hue", Str::StepCalBlueHue},     {"scene_blue_saturation", Str::StepCalBlueSat},
        {"scene_nr_luminance", Str::StepNrLuminance}, {"scene_nr_luminance_detail", Str::StepNrLumDetail},
        {"scene_nr_luminance_contrast", Str::StepNrLumContrast}, {"scene_nr_color", Str::StepNrColor},
        {"scene_nr_color_detail", Str::StepNrColorDetail}, {"scene_nr_color_smoothness", Str::StepNrColorSmooth},
        {"sharpen_amount", Str::StepSharpAmount}, {"sharpen_radius", Str::StepSharpRadius},   // plan 19 (P19-R12)
        {"sharpen_detail", Str::StepSharpDetail}, {"sharpen_masking", Str::StepSharpMasking},
        // plan 20b (P20b-R12): the Manual rows ("Defringe Purple Hue 60": a hue end's step names the pair, not the end)
        {"lens_manual_distortion", Str::StepManualDistortion}, {"defringe_purple", Str::StepDefringePurpleAmount},
        {"defringe_purple_lo", Str::StepDefringePurpleHue}, {"defringe_purple_hi", Str::StepDefringePurpleHue},
        {"defringe_green", Str::StepDefringeGreenAmount}, {"defringe_green_lo", Str::StepDefringeGreenHue},
        {"defringe_green_hi", Str::StepDefringeGreenHue}, {"lens_manual_vignetting", Str::StepLensVigAmount},
        {"lens_manual_midpoint", Str::StepLensVigMidpoint}};
    for (const auto& [key, name] : names)
        if (key == id) return name;
    return Str::Count;
}

// P12-R7: Point Color's six sliders, the selected point's fields (not in a section: the Panel gives them to the Color Mixer's
// Point Color block, as the curve editor holds its own region sliders); ranges are the PointColor fields' (-100..100 moves,
// 0..100 ranges, default 50)
const Control kPointControls[6] = {
    {"edit_point_hue", Str::HslHue, ControlType::Slider, -100, 100, 1, 0},
    {"edit_point_saturation", Str::HslSaturation, ControlType::Slider, -100, 100, 1, 0},
    {"edit_point_luminance", Str::HslLuminance, ControlType::Slider, -100, 100, 1, 0},
    {"edit_point_hue_range", Str::PointHueRange, ControlType::Slider, 0, 100, 1, 50},
    {"edit_point_saturation_range", Str::PointSatRange, ControlType::Slider, 0, 100, 1, 50},
    {"edit_point_luminance_range", Str::PointLumRange, ControlType::Slider, 0, 100, 1, 50},
};
double PointColor::*const kPointMembers[6] = {&PointColor::hue,       &PointColor::saturation,       &PointColor::luminance,
                                              &PointColor::hue_range, &PointColor::saturation_range, &PointColor::luminance_range};

int point_slot(std::string_view id) {
    for (int k = 0; k < 6; ++k)
        if (kPointControls[k].id == id) return k;
    return -1;
}

// "edit_point_hue#1" -> ("edit_point_hue", 1); no "#": the id alone and -1
std::pair<std::string_view, int> split_point_id(std::string_view id) {
    const size_t at = id.rfind('#');
    if (at == std::string_view::npos) return {id, -1};
    int n = 0;
    for (const char c : id.substr(at + 1)) n = n * 10 + (c - '0');
    return {id.substr(0, at), n};
}
}  // namespace

const Control* point_control(std::string_view id) {
    const int k = point_slot(id);
    return k < 0 ? nullptr : &kPointControls[k];
}

double get_point_value(const RenderSettings& s, int point, std::string_view id) {
    const int k = point_slot(id);
    if (k < 0) throw std::invalid_argument("control '" + std::string(id) + "' is not a Point Color slider");
    return s.edit.points.at(size_t(point)).*kPointMembers[k];
}

void set_point_value(RenderSettings& s, int point, std::string_view id, double v) {
    const int k = point_slot(id);
    if (k < 0) throw std::invalid_argument("control '" + std::string(id) + "' is not a Point Color slider");
    s.edit.points.at(size_t(point)).*kPointMembers[k] = std::clamp(v, kPointControls[k].min, kPointControls[k].max);
}

std::string point_step_id(std::string_view id, int point) { return std::string(id) + "#" + std::to_string(point); }

const Control& mask_amount_control() {
    static const Control c{"mask_amount", Str::MaskAmount, ControlType::Slider, 0, 100, 1, 100, Scale::Linear, Str::UnitPercent};
    return c;
}

const Control& mask_moire_control() {
    static const Control c{"mask_moire", Str::MaskMoire, ControlType::Slider, 0, 100, 1, 0, Scale::Linear};
    return c;
}

const Control& mask_exposure_control() {
    static const Control c{"mask_exposure", Str::MaskExposure, ControlType::Slider, -4, 4, 0.01, 0, Scale::Linear, Str::UnitEv};
    return c;
}

const Control& mask_feather_control() {
    static const Control c{"mask_feather", Str::MaskFeather, ControlType::Slider, 0, 100, 1, 50, Scale::Linear, Str::UnitPercent};
    return c;
}

const std::array<Control, 4>& brush_controls() {
    static const std::array<Control, 4> c{{
        {"brush_size", Str::BrushSize, ControlType::Slider, 0.002, 0.5, 0.001, 0.05, Scale::Linear, Str::UnitPercent, 0, false, 100},
        {"brush_feather", Str::MaskFeather, ControlType::Slider, 0, 100, 1, 50, Scale::Linear, Str::UnitPercent},
        {"brush_flow", Str::BrushFlow, ControlType::Slider, 0, 100, 1, 100, Scale::Linear, Str::UnitPercent},
        {"brush_density", Str::BrushDensity, ControlType::Slider, 0, 100, 1, 100, Scale::Linear, Str::UnitPercent},
    }};
    return c;
}

std::wstring mask_display_name(const Mask& m, size_t position) {
    if (!m.name.empty()) return widen(m.name);
    std::wstring t(tr(Str::MaskNumbered));
    const size_t at = t.find(L"%1");
    return at == std::wstring::npos ? t : t.replace(at, 2, std::to_wstring(position + 1));
}

bool can_add_point(const RenderSettings& s) { return s.edit.points.size() < kMaxPoints; }

PointPick add_point(RenderSettings& s, Vec3 rgb) {
    for (double& v : rgb) v = std::clamp(v, 0.0, 1.0);   // an unedited render can lie outside 0..1 (Task 5)
    if (!can_add_point(s)) return PointPick::Full;
    if (!is_pickable(rgb)) return PointPick::NotColored;
    PointColor p;
    p.rgb = rgb;
    s.edit.points.push_back(p);
    return PointPick::Added;
}

void remove_point(RenderSettings& s, int point) {
    if (point < 0 || size_t(point) >= s.edit.points.size()) throw std::out_of_range("remove_point: no such point");
    s.edit.points.erase(s.edit.points.begin() + point);
}

int clamp_selected(int selected, size_t count) {
    return count == 0 ? -1 : std::clamp(selected, 0, int(count) - 1);
}

const std::vector<Section>& panel_sections() {
    using enum ControlType;
    constexpr double kOpen = 1e6;   // P11-R23: upstream's value box top (widget_editors.py:170@28bf883)
    static const std::vector<Section> sections = {
        {Str::SecCrop, {{"crop_angle", Str::CropAngle, Slider, -45, 45, 0.01, 0, Scale::Linear, Str::UnitDeg}}},   // plan 15c: right after the Histogram
        {Str::SecLens,   // plan 20 (P20-R14): right after Crop & Rotate; the info line (the photo's profile) is the Panel's
         {
             {"lens_profile", Str::LensProfile, Toggle, 0, 1, 1, 1},
             {"lens_ca", Str::LensCa, Toggle, 0, 1, 1, 1},
             {"lens_distortion", Str::LensDistortion, Slider, 0, 200, 1, 100},
             {"lens_vignetting", Str::LensVignetting, Slider, 0, 200, 1, 100},
             // plan 20b (P20b-R12): the Manual fold (the Panel's, folded at first), Lightroom's Manual tab order; ranges are the plan's table
             {"lens_manual_distortion", Str::LensDistortion, Slider, -100, 100, 1, 0},
             {"defringe_purple", Str::DefringePurpleAmount, Slider, 0, 20, 1, 0},
             {"defringe_purple_lo", Str::DefringePurpleHueLo, Slider, 0, 100, 1, 30},
             {"defringe_purple_hi", Str::DefringePurpleHueHi, Slider, 0, 100, 1, 70},
             {"defringe_green", Str::DefringeGreenAmount, Slider, 0, 20, 1, 0},
             {"defringe_green_lo", Str::DefringeGreenHueLo, Slider, 0, 100, 1, 40},
             {"defringe_green_hi", Str::DefringeGreenHueHi, Slider, 0, 100, 1, 60},
             {"lens_manual_vignetting", Str::LensVigAmount, Slider, -100, 100, 1, 0},
             {"lens_manual_midpoint", Str::LensVigMidpoint, Slider, 0, 100, 1, 50},
         }},
        {Str::SecTransform,   // plan 21 (P21-R15): right after Lens Corrections; Upright's chips are Off, Auto, Guided, Level, Vertical, Full (plan 21b: get_value int(upright), 0..5)
         {
             {"transform_upright", Str::TfUpright, Buttons, 0, 5, 1, 0},
             {"transform_vertical", Str::TfVertical, Slider, -100, 100, 1, 0},
             {"transform_horizontal", Str::TfHorizontal, Slider, -100, 100, 1, 0},
             {"transform_rotate", Str::TfRotate, Slider, -10, 10, 0.1, 0},
             {"transform_aspect", Str::TfAspect, Slider, -100, 100, 1, 0},
             {"transform_scale", Str::TfScale, Slider, 50, 150, 1, 100},
             {"transform_x_offset", Str::TfXOffset, Slider, -100, 100, 1, 0},
             {"transform_y_offset", Str::TfYOffset, Slider, -100, 100, 1, 0},
             {"transform_constrain", Str::TfConstrain, Toggle, 0, 1, 1, 0},
         }},
        {Str::SecExposure,
         {
             {"exposure_ev", Str::ExposureEv, Slider, -5, 5, 0.05, 0, Scale::Linear, Str::UnitEv},
             {"film_exposure_ev", Str::FilmExposureEv, Slider, -20, 20, 0.25, 0, Scale::Linear, Str::UnitEv},
             {"camera_filter", Str::CameraFilter, Choice, 0, 5, 1, 0},   // P13-R10: kCameraFilters' index; the filter is before the film
         }},
        {Str::SecWhiteBalance,
         {
             {"wb_temperature_k", Str::WbTemperature, Slider, 2000, 12000, 10, 6500, Scale::Mired, Str::UnitK},
             {"wb_tint", Str::WbTint, Slider, -100, 100, 1, 0},
             {"wb_temp_rel", Str::WbTemperature, Slider, -100, 100, 1, 0},   // plan 17 (P17-R7): a picture file's rows instead of the two above
             {"wb_tint_rel", Str::WbTint, Slider, -100, 100, 1, 0},
             {"wb_preset", Str::WbPresets, Buttons, 0, 2, 1, 0},
         }},
        {Str::SecCalibration,   // plan 18 (P18-R11): right after White Balance; the rows' ranges are scene_numbers()'s
         {
             scene_slider("scene_shadows_tint", Str::CalShadowsTint),
             scene_slider("scene_red_hue", Str::CalRedHue),
             scene_slider("scene_red_saturation", Str::CalRedSat),
             scene_slider("scene_green_hue", Str::CalGreenHue),
             scene_slider("scene_green_saturation", Str::CalGreenSat),
             scene_slider("scene_blue_hue", Str::CalBlueHue),
             scene_slider("scene_blue_saturation", Str::CalBlueSat),
         }},
        {Str::SecSceneCurve, {{"scene_curve", Str::SecSceneCurve, Curve}}},   // P11-R6: before the film
        // plan 15 (P15-R5, R6): the light that falls on the film, in the order it passes: the leak, then the stamp; ranges are P15-R5's
        {Str::SecLightLeak,
         {
             {"leak_active", Str::On, Toggle, 0, 1, 1, 0},
             {"leak_kind", Str::LeakKind, Choice, 0, 8, 1, 0},
             {"leak_amount", Str::LeakAmount, Slider, 0, 4, 0.05, 1},
             {"leak_size", Str::LeakSize, Slider, 0.3, 3, 0.05, 1},
             {"leak_new", Str::LeakNew, Buttons, 0, 0, 1, 0},
         }},
        {Str::SecDateStamp,
         {
             {"stamp_active", Str::On, Toggle, 0, 1, 1, 0},
             {"stamp_camera", Str::StampCamera, Choice, 0, 3, 1, 0},
             {"stamp_format", Str::StampFormat, Choice, 0, 2, 1, 0},
             {"stamp_corner", Str::StampCorner, Choice, 0, 4, 1, 0},
             {"stamp_size", Str::StampSize, Slider, 0.5, 3, 0.05, 1},
             {"stamp_ev", Str::StampBrightness, Slider, -2, 8, 0.25, 2.5, Scale::Linear, Str::UnitEv},
         }},
        {Str::SecFilmPrint,
         {
             {"film", Str::Film, Choice},
             {"film_development_time", Str::FilmDevelopment, Buttons, 0, 0, 1, 0},   // P13-R10: chips; their values are the profile's times
             {"print", Str::Print, Choice},
             {"print_development_time", Str::PrintDevelopment, Buttons, 0, 0, 1, 0},
             {"paper_grade", Str::PaperGrade, Buttons, 0, 6, 1, 3},   // P13b-R13: chips 00..5, the value is kPaperGrades' index; "2" is 3
             {"scan_film", Str::ScanFilm, Toggle, 0, 1, 1, 0},
             // P11-R23: film_render.dir_couplers as spektrafilm's GUI (params_manifest.py:146-230@28bf883): active
             // and amount always shown, the other 20 in the "DIR advanced" fold. Steps and lower bounds are upstream's,
             // no upper bound (the value box takes 1,000,000; the tail weight 0..1); the tracks draw the useful part
             // (P11-R23: amount and inhibitions 0..2, gammas 0..1, Langmuir 0.1..5, diffusion 0..100 um, tail 0..1000
             // um). The gammas' def is the default film's preset (Portra 400: defaults.color.negative).
             {"dir_couplers_active", Str::DirActive, Toggle, 0, 1, 1, 1},
             {"dir_couplers_amount", Str::DirCouplers, Slider, 0, 2, 0.05, 1, Scale::Linear, std::nullopt, kOpen},
             {"dir_inhibition_samelayer", Str::DirSameLayer, Slider, 0, 2, 0.05, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_inhibition_interlayer", Str::DirInterlayer, Slider, 0, 2, 0.05, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_samelayer_r", Str::DirGammaR, Slider, 0, 1, 0.02, 0.5159, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_samelayer_g", Str::DirGammaG, Slider, 0, 1, 0.02, 0.5934, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_samelayer_b", Str::DirGammaB, Slider, 0, 1, 0.02, 0.2829, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_r_to_g", Str::DirGammaRG, Slider, 0, 1, 0.02, 0.4032, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_r_to_b", Str::DirGammaRB, Slider, 0, 1, 0.02, 0.2488, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_g_to_r", Str::DirGammaGR, Slider, 0, 1, 0.02, 0.2227, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_g_to_b", Str::DirGammaGB, Slider, 0, 1, 0.02, 0.4340, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_b_to_r", Str::DirGammaBR, Slider, 0, 1, 0.02, 0.1829, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_gamma_b_to_g", Str::DirGammaBG, Slider, 0, 1, 0.02, 0.1799, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_donor_k_r", Str::DirDonorR, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_donor_k_g", Str::DirDonorG, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_donor_k_b", Str::DirDonorB, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_receiver_k_r", Str::DirReceiverR, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_receiver_k_g", Str::DirReceiverG, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_langmuir_receiver_k_b", Str::DirReceiverB, Slider, 0.1, 5, 0.1, 1, Scale::Linear, std::nullopt, kOpen, true},
             {"dir_diffusion_size_um", Str::DirDiffusion, Slider, 0, 100, 5, 20, Scale::Linear, Str::UnitUm, kOpen, true},
             {"dir_diffusion_tail_um", Str::DirTail, Slider, 0, 1000, 10, 200, Scale::Linear, Str::UnitUm, kOpen, true},
             {"dir_diffusion_tail_weight", Str::DirTailWeight, Slider, 0, 1, 0.01, 0.03, Scale::Linear, std::nullopt, 0, true},
         }},
        {Str::SecPrint,
         {
             {"print_exposure", Str::PrintExposure, Slider, 0.02, 2, 0.02, 1, Scale::Linear, std::nullopt, 0, false, 1, true},
             {"y_filter_shift", Str::YFilter, Slider, -200, 200, 1, 0},
             {"m_filter_shift", Str::MFilter, Slider, -200, 200, 1, 0},
         }},
        {Str::SecGrain,
         {
             {"grain_active", Str::On, Toggle, 0, 1, 1, 1},
             {"grain_rms_scale", Str::GrainAmount, Slider, 0.25, 4, 0.05, 1},
             {"grain_uniformity_offset", Str::GrainUniformity, Slider, -0.5, 0.05, 0.01, 0},
             {"grain_blur", Str::GrainBlur, Slider, 0, 2, 0.05, 0.89, Scale::Linear, Str::UnitPx},
             // plan 18 (P18-R11): Noise Reduction, in the Panel's own fold under Blur; live with film None (the panel greys only the grain rows)
             scene_slider("scene_nr_luminance", Str::NrLuminance),
             scene_slider("scene_nr_luminance_detail", Str::NrDetail),
             scene_slider("scene_nr_luminance_contrast", Str::NrContrast),
             scene_slider("scene_nr_color", Str::NrColor),
             scene_slider("scene_nr_color_detail", Str::NrDetail),
             scene_slider("scene_nr_color_smoothness", Str::NrSmoothness),
         }},
        {Str::SecMist,
         {
             {"mist_active", Str::On, Toggle, 0, 1, 1, 0},
             {"mist_family", Str::MistFamily, Choice, 0, 3, 1, 0},
             {"mist_strength", Str::MistStrength, Slider, 0, 2, 0.125, 0.5},
             {"mist_spatial_scale", Str::MistSize, Slider, 0, 4, 0.1, 1},
             {"mist_halo_warmth", Str::MistWarmth, Slider, -1.5, 1.5, 0.05, 0},
         }},
        {Str::SecHalation,
         {
             {"halation_active", Str::On, Toggle, 0, 1, 1, 1},
             {"halation_amount", Str::HalationAmount, Slider, 0, 4, 0.05, 1},
             {"halation_spatial_scale", Str::HalationSize, Slider, 0, 4, 0.1, 1},
             {"film_format_mm", Str::FilmFormat, Choice, 8, 120, 1, 35},
         }},
        // P12-R8: the edit layer's Basic section, after Halation & other and before the Tone Curve; ranges and defaults are
        // edit_numbers()'s (a test holds them equal), no unit, step 1
        {Str::SecBasic,
         {
             {"edit_brightness", Str::EditBrightness, Slider, -50, 50, 1, 0},
             {"edit_contrast", Str::EditContrast, Slider, -50, 50, 1, 0},
             {"edit_highlights", Str::EditHighlights, Slider, -100, 100, 1, 0},
             {"edit_shadows", Str::EditShadows, Slider, -100, 100, 1, 0},
             {"edit_whites", Str::EditWhites, Slider, -50, 50, 1, 0},
             {"edit_blacks", Str::EditBlacks, Slider, -50, 50, 1, 0},
             {"edit_texture", Str::EditTexture, Slider, -100, 100, 1, 0},
             {"edit_clarity", Str::EditClarity, Slider, -100, 100, 1, 0},
             scene_slider("scene_dehaze", Str::EditDehaze),   // plan 18: pre-film in the engine, in Basic where Lightroom has it
             {"edit_vibrance", Str::EditVibrance, Slider, -100, 100, 1, 0},
             {"edit_saturation", Str::EditSaturation, Slider, -100, 100, 1, 0},
         }},
        {Str::SecToneCurve, {{"tone_curve", Str::SecToneCurve, Curve}}},   // P11-R6: the Tone Curve follows Basic
        color_mixer_section(),
        color_grading_section(),   // P12-R10
        {Str::SecDetail,           // plan 19 (P19-R12): after Color Grading, before the Border; live with film None
         {
             sharpen_slider("sharpen_amount", Str::SharpAmount, 1),
             sharpen_slider("sharpen_radius", Str::SharpRadius, 0.1),
             sharpen_slider("sharpen_detail", Str::NrDetail, 1),
             sharpen_slider("sharpen_masking", Str::SharpMasking, 1),
         }},
        {Str::SecBorder,           // plan 15: the last section, over the finished picture
         {
             {"border_style", Str::BorderStyle, Choice, 0, 6, 1, 0},
             {"border_width", Str::BorderWidth, Slider, 0.01, 0.15, 0.005, 0.05, Scale::Linear, Str::UnitPercent, 0, false, 100},
         }},
    };
    return sections;
}

bool section_needs_film(Str t) {
    return t == Str::SecSceneCurve || t == Str::SecPrint || t == Str::SecGrain || t == Str::SecMist || t == Str::SecHalation ||
           t == Str::SecLightLeak || t == Str::SecDateStamp;
}

const Control* find_control(std::string_view id) {
    for (const Section& s : panel_sections())
        for (const Control& c : s.controls)
            if (c.id == id) return &c;
    return point_control(id);
}

int step_decimals(double step) {
    int d = 0;
    for (double p = 1; d < 3 && std::abs(step * p - std::round(step * p)) > 1e-9; p *= 10) ++d;
    return d;
}

std::wstring value_text(const Control& c, double v) {
    const int d = step_decimals(c.step * c.shown);
    v *= c.shown;
    if (std::abs(v) < 0.5 * std::pow(10.0, -d)) v = 0;   // never "-0.00"
    wchar_t number[64];
    std::swprintf(number, std::size(number), c.min < 0 && v > 0 ? L"%+.*f" : L"%.*f", d, v);
    return number + (c.unit ? std::wstring(tr(*c.unit)) : std::wstring());
}

std::wstring box_text(const Control& c, double v) {
    Control bare = c;
    bare.unit = std::nullopt;
    std::wstring text = value_text(bare, v);
    if (c.unit == Str::UnitK) {   // the table's " K" without its space
        const std::wstring_view k = tr(Str::UnitK);
        text += k.substr(k.find_first_not_of(L' '));
    }
    return text;
}

double slider_value(const Control& c, double t) {
    t = std::clamp(t, 0.0, 1.0);
    double v = c.min + t * (c.max - c.min);
    if (c.scale == Scale::Mired) {
        const double m0 = 1e6 / c.min, m1 = 1e6 / c.max;
        v = 1e6 / (m0 + t * (m1 - m0));
    }
    const double p = std::pow(10.0, step_decimals(c.step));
    const double snapped = c.min + std::round((v - c.min) / c.step) * c.step;
    return std::clamp(std::round(snapped * p) / p, c.min, c.max);
}

double slider_t(const Control& c, double value) {
    const double v = std::clamp(value, c.min, c.max);
    if (c.scale == Scale::Mired) return (1e6 / c.min - 1e6 / v) / (1e6 / c.min - 1e6 / c.max);
    return (v - c.min) / (c.max - c.min);
}

double key_step(const Control& c, double v, int steps) {
    if ((steps < 0 && v < c.min) || (steps > 0 && v > c.max)) return v;
    return slider_value(c, slider_t(c, v + steps * c.step));   // on the step grid, in range
}

int scrub_steps(double dx, bool shift) { return int(std::lround(dx * (shift ? 10 : 1))); }

int nudge_steps(int key, bool keypad, bool shift) {
    const int n = keypad && shift ? 10 : 1;
    switch (key) {
        case Qt::Key_Plus:
        case Qt::Key_Equal: return n;
        case Qt::Key_Minus:
        case Qt::Key_Underscore: return -n;
        default: return 0;
    }
}

double value_top(const Control& c) { return std::max(c.max, c.box_max); }

double typed_value(const Control& c, double x) {
    if (x <= c.max || value_top(c) <= c.max) return slider_value(c, slider_t(c, x));
    const double p = std::pow(10.0, step_decimals(c.step));
    const double snapped = c.min + std::round((x - c.min) / c.step) * c.step;
    return std::clamp(std::round(snapped * p) / p, c.min, value_top(c));
}

double rest_value(const RenderSettings& s, const Control& c) {
    const int g = gamma_index(c.id);
    return g >= 0 ? gamma_preset(s, g) : c.def;
}

void reset_value(RenderSettings& s, std::string_view id, Vec2 as_shot_xy) {
    if (const int g = gamma_index(id); g >= 0) {
        s.*(kDirGammaSettings[size_t(g)].second) = std::nullopt;
        return;
    }
    const Control* c = find_control(id);
    if (!c) no_number(id);
    set_value(s, id, c->def, as_shot_xy);
}

double get_value(const RenderSettings& s, std::string_view id, Vec2 as_shot_xy) {
    if (id == "exposure_ev") return s.exposure_ev + (s.auto_exposure ? s.ae_ev : 0);   // P25c-R3: the exposure shown
    if (const double* f = number_field(s, id)) return *f;
    if (const int g = gamma_index(id); g >= 0) {
        const std::optional<double>& v = s.*(kDirGammaSettings[size_t(g)].second);
        return v ? *v : gamma_preset(s, g);
    }
    if (const bool* b = bool_field(s, id)) return *b ? 1 : 0;
    if (id == "wb_temp_rel" || id == "wb_tint_rel") {
        const RelWb r = relative_wb(s, as_shot_xy);
        return id == "wb_tint_rel" ? r.tint : r.temp;
    }
    if (id == "wb_temperature_k" || id == "wb_tint") {
        if (s.wb_custom) return id == "wb_tint" ? s.wb_tint : s.wb_temperature_k;
        const CctDuv c = xy_to_cct_duv(as_shot_xy);
        return id == "wb_tint" ? c.duv * kTintScale : c.cct;
    }
    if (id == "mist_family") {
        const auto it = std::find(std::begin(kMistFamilies), std::end(kMistFamilies), s.mist.family);
        return it == std::end(kMistFamilies) ? 0 : double(it - std::begin(kMistFamilies));
    }
    if (id == "camera_filter") {
        const auto it = std::find(std::begin(kCameraFilters), std::end(kCameraFilters), s.camera_filter);
        return it == std::end(kCameraFilters) ? 0 : double(it - std::begin(kCameraFilters));
    }
    if (id == "paper_grade") {
        const auto it = std::find(std::begin(kPaperGrades), std::end(kPaperGrades), s.paper_grade);
        return it == std::end(kPaperGrades) ? 3 : double(it - std::begin(kPaperGrades));
    }
    if (id == "transform_upright") return double(int(s.transform.upright));
    if (id == "leak_kind") return index_in(kLeakKinds, s.marks.leak.kind);
    if (id == "stamp_format") return index_in(kStampFormats, s.marks.stamp.format);
    if (id == "stamp_camera") return index_in(kStampCameras, s.marks.stamp.camera);
    if (id == "stamp_corner") return index_in(kStampCorners, s.marks.stamp.corner);
    if (id == "border_style") return index_in(kBorderStyles, s.marks.border.style);
    no_number(id);
}

void set_value(RenderSettings& s, std::string_view id, double v, Vec2 as_shot_xy) {
    const Control* c = find_control(id);
    if (!c || c->id == "film" || c->id == "print" || (c->type == ControlType::Buttons && c->id != "paper_grade" && c->id != "transform_upright") ||
        c->type == ControlType::Curve || c->type == ControlType::Wheels)
        no_number(id);
    v = std::clamp(v, c->min, value_top(*c));
    if (double* f = number_field(s, id)) {
        *f = v;
        if (id == "exposure_ev") s.ae_ev = 0;   // P25c-R3: the value alone is the exposure from now on
        Defringe& d = s.lens.defringe;   // plan 20b (P20b-R2): a hue end stops kDefringeHueGap short of the other end
        if (id == "defringe_purple_lo") d.purple_lo = std::min(d.purple_lo, d.purple_hi - kDefringeHueGap);
        if (id == "defringe_purple_hi") d.purple_hi = std::max(d.purple_hi, d.purple_lo + kDefringeHueGap);
        if (id == "defringe_green_lo") d.green_lo = std::min(d.green_lo, d.green_hi - kDefringeHueGap);
        if (id == "defringe_green_hi") d.green_hi = std::max(d.green_hi, d.green_lo + kDefringeHueGap);
    } else if (const int g = gamma_index(id); g >= 0) {
        s.*(kDirGammaSettings[size_t(g)].second) = v;
    } else if (bool* b = bool_field(s, id)) {
        *b = v >= 0.5;
    } else if (id == "wb_temp_rel" || id == "wb_tint_rel") {
        RelWb r = relative_wb(s, as_shot_xy);
        const bool was = s.wb_custom;
        const double k = s.wb_temperature_k, tint = s.wb_tint;
        (id == "wb_tint_rel" ? r.tint : r.temp) = v;
        set_relative_wb(s, r, as_shot_xy);
        if (was && s.wb_custom) (id == "wb_tint_rel" ? s.wb_temperature_k : s.wb_tint) = id == "wb_tint_rel" ? k : tint;   // the other row keeps its stored value exactly
    } else if (id == "wb_temperature_k" || id == "wb_tint") {
        if (!s.wb_custom) {   // start from the as-shot light (P6-R8)
            const Control& k = *find_control("wb_temperature_k");
            const Control& t = *find_control("wb_tint");
            s.wb_temperature_k = std::clamp(get_value(s, k.id, as_shot_xy), k.min, k.max);
            s.wb_tint = std::clamp(get_value(s, t.id, as_shot_xy), t.min, t.max);
            s.wb_custom = true;
        }
        (id == "wb_tint" ? s.wb_tint : s.wb_temperature_k) = v;
    } else if (id == "transform_upright") {
        s.transform.upright = Upright(std::clamp(int(std::lround(v)), 0, 5));   // plan 21b: the chip's index is int(Upright)
    } else if (id == "mist_family") {
        s.mist.family = std::string(kMistFamilies[std::lround(v)]);
    } else if (id == "camera_filter") {
        s.camera_filter = std::string(kCameraFilters[std::lround(v)]);
    } else if (id == "paper_grade") {
        s.paper_grade = std::string(kPaperGrades[std::lround(v)]);
    } else if (id == "leak_kind") {
        s.marks.leak.kind = std::string(kLeakKinds[std::lround(v)]);
    } else if (id == "stamp_format") {
        s.marks.stamp.format = std::string(kStampFormats[std::lround(v)]);
    } else if (id == "stamp_camera") {
        s.marks.stamp.camera = std::string(kStampCameras[std::lround(v)]);
    } else if (id == "stamp_corner") {
        s.marks.stamp.corner = std::string(kStampCorners[std::lround(v)]);
    } else if (id == "border_style") {
        s.marks.border.style = std::string(kBorderStyles[std::lround(v)]);
    }
}

void new_leak(RenderSettings& s) {
    const uint32_t seed = s.marks.leak.seed;
    s.marks.leak.seed = uint32_t(fnv1a64({reinterpret_cast<const char*>(&seed), sizeof seed}));
}

void reset_section(RenderSettings& s, std::string_view section) {
    const std::optional<CopyGroup> g = copy_group_from_id(section);
    if (!g) throw std::invalid_argument("no section '" + std::string(section) + "' to reset");
    s = paste_settings(s, app_default_settings(), mask_of({std::string(section)}));   // the group's keys back to the defaults (the Mixer's points and the wheels with them), seed kept
}

int grade_wheel_index(std::string_view id) {
    if (!id.starts_with("edit_grade_")) return -1;
    std::string_view rest = id.substr(11);
    if (rest.ends_with("_luminance")) rest.remove_suffix(10);
    for (int w = 0; w < kWheelCount; ++w)
        if (rest == kWheelNames[w]) return w;
    return -1;
}

const GradeWheel& get_wheel(const RenderSettings& s, std::string_view id) {
    const Control* c = find_control(id);
    if (!c || c->type != ControlType::Wheels)
        throw std::invalid_argument("control '" + std::string(id) + "' is not a wheel");
    return s.edit.*kWheelMembers[grade_wheel_index(id)];
}

void set_wheel(RenderSettings& s, std::string_view id, const GradeWheel& w) {
    (void)get_wheel(s, id);   // the checks
    GradeWheel& to = s.edit.*kWheelMembers[grade_wheel_index(id)];
    to.hue = std::clamp(w.hue, 0.0, 360.0);
    to.saturation = std::clamp(w.saturation, 0.0, 1.0);
    to.luminance = std::clamp(w.luminance, -1.0, 1.0);
}

void apply_wb_preset(RenderSettings& s, WbPreset p) {
    if (p == WbPreset::AsShot) {
        const RenderSettings d;
        s.wb_custom = d.wb_custom;
        s.wb_temperature_k = d.wb_temperature_k;
        s.wb_tint = d.wb_tint;
        return;
    }
    const CctDuv c = xy_to_cct_duv(p == WbPreset::Daylight ? kDaylightXy : kTungstenXy);
    s.wb_custom = true;
    s.wb_temperature_k = c.cct;
    s.wb_tint = c.duv * kTintScale;
}

RelWb relative_wb(const RenderSettings& s, Vec2 base) {
    if (!s.wb_custom) return {};
    const CctDuv c = xy_to_cct_duv(base);
    return {1e6 / c.cct - 1e6 / s.wb_temperature_k, s.wb_tint - kTintScale * c.duv};
}

void set_relative_wb(RenderSettings& s, RelWb r, Vec2 base) {
    if (std::abs(r.temp) < 1e-9 && std::abs(r.tint) < 1e-9) return apply_wb_preset(s, WbPreset::AsShot);   // the float round trip of a non-D65 base leaves ~1e-14, not 0
    const CctDuv c = xy_to_cct_duv(base);
    const double mired = 1e6 / c.cct - r.temp;   // <= 40 is past 25000 K (and a negative one is no light)
    s.wb_custom = true;
    s.wb_temperature_k = mired <= 1e6 / 25000 ? 25000.0 : std::clamp(1e6 / mired, 1667.0, 25000.0);
    s.wb_tint = std::clamp(kTintScale * c.duv + r.tint, -150.0, 150.0);
}

bool apply_wb_pick(RenderSettings& s, const CctDuv& target, std::optional<Vec2> relative_base) {
    if (relative_base) {
        const Control& rt = *find_control("wb_temp_rel");
        const CctDuv c = xy_to_cct_duv(*relative_base);
        const RelWb want{1e6 / c.cct - 1e6 / target.cct, (target.duv - c.duv) * kTintScale};
        const RelWb r{std::clamp(want.temp, rt.min, rt.max), std::clamp(want.tint, rt.min, rt.max)};
        set_relative_wb(s, r, *relative_base);
        return r.temp != want.temp || r.tint != want.tint;
    }
    const Control& k = *find_control("wb_temperature_k");
    const Control& t = *find_control("wb_tint");
    const double tint = target.duv * kTintScale;
    s.wb_custom = true;
    s.wb_temperature_k = std::clamp(target.cct, k.min, k.max);
    s.wb_tint = std::clamp(tint, t.min, t.max);
    return s.wb_temperature_k != target.cct || s.wb_tint != tint;
}

std::optional<WbPreset> wb_preset_at(const RenderSettings& s) {
    for (const WbPreset p : {WbPreset::AsShot, WbPreset::Daylight, WbPreset::Tungsten}) {
        RenderSettings t = s;
        apply_wb_preset(t, p);
        if (t == s) return p;
    }
    return std::nullopt;
}

ProfileChoices read_profile_choices(const std::vector<ListedProfile>& listed, const std::filesystem::path& data_dir) {
    ProfileChoices c;
    for (const ListedProfile& l : listed) {
        try {
            const Profile profile = load_profile(l.dir, l.stock);
            const ProfileInfo& info = profile.info;
            const bool print = info.stage == "printing";
            ProfileChoice choice{l.stock, info.name, info.type == "positive", info.type, info.support, info.use,
                                 info.target_print, info.channel_model, profile.data.development_time};
            choice.source = l.source;
            choice.default_development_time = profile.data.default_development_time;
            if (print) choice.grades = paper_grades(data_dir, l.stock);
            (print ? c.prints : c.films).push_back(std::move(choice));
        } catch (const std::exception&) {
            c.failed.push_back(l.stock);
        }
    }
    return c;
}

ProfileChoices read_profile_choices(const std::filesystem::path& profiles_dir) {
    std::vector<ListedProfile> listed;
    for (std::string& stock : list_profiles(profiles_dir)) listed.push_back({std::move(stock), profiles_dir, "spektrafilm"});
    return read_profile_choices(listed, profiles_dir.parent_path());
}

std::string bw_paper_for(const ProfileChoice& film, const ProfileChoices& p) {
    const auto listed = [&](std::string_view stock) {
        return !stock.empty() && std::any_of(p.prints.begin(), p.prints.end(), [&](const ProfileChoice& c) { return c.stock == stock; });
    };
    if (film.target_print != kBwExperimentalPaper && listed(film.target_print)) return film.target_print;   // P15d-R10
    if (film.channel_model != "bw") return {};
    const std::string_view paper = film.use == "still" ? kBwStillPaper : film.use == "cine" ? kBwPaper : std::string_view();
    return listed(paper) ? std::string(paper) : std::string();
}

RenderSettings film_pick(RenderSettings s, const ProfileChoice& film, const ProfileChoices& p) {
    s.film = film.stock;
    s.scan_film = film.positive || (s.scan_film && !film.stock.empty());   // plan 29 task 4: Scan film only stays on
    s.invert = s.scan_film && !film.positive;
    const std::string was = s.print;
    const std::string paper = bw_paper_for(film, p);
    if (!paper.empty() && paper == film.target_print) {
        s.print = paper;
    } else if (!paper.empty()) {   // P13b-R11: a B&W film without a listed target on a colour paper: its recommended B&W paper (a B&W paper stays)
        const auto now = std::find_if(p.prints.begin(), p.prints.end(), [&](const ProfileChoice& c) { return c.stock == s.print; });
        if (now != p.prints.end() && now->channel_model != "bw") s.print = paper;
    }
    if (s.print != was) s.paper_grade = "2";   // P13b-R7: a new paper starts at grade 2
    s.film_development_time = s.print_development_time = std::nullopt;   // the new stocks' middle times (P13-R3)
    reset_dir_gammas(s);
    return s;
}

RenderSettings paper_pick(RenderSettings s, const ProfileChoice& paper, const ProfileChoices& p) {
    // plan 29 task 4: a paper chosen while a negative is scanned (Invert, or an older record's plain scan) prints again
    if (s.scan_film && negative_film(s, p)) s = scan_pick(s, false, p);
    s.print = paper.stock;
    s.print_development_time = std::nullopt;   // the paper's middle time (P13-R3)
    s.paper_grade = "2";                       // a new paper starts at grade 2 (P13b-R7)
    reset_dir_gammas(s);
    return s;
}

bool negative_film(const RenderSettings& s, const ProfileChoices& p) {
    const auto film = std::find_if(p.films.begin(), p.films.end(), [&](const ProfileChoice& c) { return c.stock == s.film; });
    return film != p.films.end() && !film->positive;
}

RenderSettings scan_pick(RenderSettings s, bool on, const ProfileChoices& p) {
    s.scan_film = on;
    s.invert = on && negative_film(s, p);
    return s;
}

Str film_shelf(const ProfileChoice& film) {
    return film.channel_model == "bw" ? Str::ShelfBw
           : film.positive            ? Str::ShelfSlide
           : film.use == "cine"       ? Str::ShelfCine
                                      : Str::ShelfNegative;
}

Str paper_shelf(const ProfileChoice& print) {
    return print.channel_model == "bw" ? Str::ShelfBw : print.support == "film" ? Str::ShelfPrintFilm : Str::ShelfPaper;
}

int development_index(const std::vector<double>& times, std::optional<double> minutes, std::optional<double> default_minutes) {
    if (times.empty()) return -1;
    if (!minutes) minutes = default_minutes;   // P13b-R4: the profile's own default column, else the middle one
    if (!minutes) return int((times.size() - 1) / 2);
    int best = 0;
    for (size_t i = 1; i < times.size(); ++i)
        if (std::abs(times[i] - *minutes) < std::abs(times[size_t(best)] - *minutes)) best = int(i);   // a tie keeps the earlier column
    return best;
}

const std::vector<double>& development_times(const ProfileChoices& p, const RenderSettings& s, bool film) {
    static const std::vector<double> none;
    const std::vector<ProfileChoice>& list = film ? p.films : p.prints;
    const std::string& stock = film ? s.film : s.print;
    const auto it = std::find_if(list.begin(), list.end(), [&](const ProfileChoice& c) { return c.stock == stock; });
    return it == list.end() ? none : it->development_times;
}

std::optional<double> default_development_time(const ProfileChoices& p, const RenderSettings& s, bool film) {
    const std::vector<ProfileChoice>& list = film ? p.films : p.prints;
    const std::string& stock = film ? s.film : s.print;
    const auto it = std::find_if(list.begin(), list.end(), [&](const ProfileChoice& c) { return c.stock == stock; });
    return it == list.end() ? std::nullopt : it->default_development_time;
}

const std::vector<std::string>& paper_grade_chips(const ProfileChoices& p, const RenderSettings& s) {
    static const std::vector<std::string> none;
    const auto it = std::find_if(p.prints.begin(), p.prints.end(), [&](const ProfileChoice& c) { return c.stock == s.print; });
    return it == p.prints.end() ? none : it->grades;
}

std::wstring minutes_text(double minutes) {
    wchar_t number[32];
    std::swprintf(number, std::size(number), L"%g", minutes);
    return number;
}

std::wstring stock_name(const std::vector<ProfileChoice>& list, const std::string& stock) {
    if (const std::wstring_view s = short_stock_name(stock); !s.empty()) return std::wstring(s);
    for (const ProfileChoice& p : list)
        if (p.stock == stock) return widen(p.name);
    return widen(stock);
}

std::wstring mm_text(double mm) {
    wchar_t number[32];
    std::swprintf(number, std::size(number), L"%g", mm);
    return number + std::wstring(tr(Str::UnitMm));
}

Str upright_str(Upright u) {
    constexpr Str names[] = {Str::TfUprightOff, Str::TfUprightAuto, Str::TfUprightGuided, Str::TfUprightLevel, Str::TfUprightVertical, Str::TfUprightFull};
    return names[std::clamp(int(u), 0, 5)];
}

static std::wstring row_name(const Section& sec, const Control& c) {   // a panel row as its History step names it
    const std::wstring title(tr(sec.title));
    // Grain, Mist and Halation & other name their controls generically ("Size", "Amount", "On").
    const bool generic = (sec.title == Str::SecGrain || sec.title == Str::SecMist || sec.title == Str::SecHalation ||
                          sec.title == Str::SecLightLeak || sec.title == Str::SecDateStamp || sec.title == Str::SecBorder) &&
                         c.id != "film_format_mm" && c.id != "border_style";   // the style is the border's one word
    // P12-R9: the mixer's rows are named by their colour; the History name adds "HSL" and the tab.
    const std::wstring hsl = sec.title != Str::SecColorMixer ? std::wstring()
                             : std::wstring(tr(Str::Hsl)) + L" " + std::wstring(tr(c.label)) + L" " +
                                   std::wstring(tr(Str(int(Str::HslHue) + int(&c - sec.controls.data()) / 8)));
    // P12-R10: a wheel is named "Color Grading Shadows", its Luminance "Shadows Luminance +0.20" (task 10: with the section's
    // words too, "Color Grading Highlights Luminance +1.00" did not fit a History row, row_labels)
    const int wheel = sec.title == Str::SecColorGrading ? grade_wheel_index(c.id) : -1;
    const std::wstring grade = wheel < 0 ? std::wstring()
                               : c.type == ControlType::Wheels
                                   ? title + L" " + std::wstring(tr(grade_wheel_name(wheel)))
                                   : std::wstring(tr(grade_wheel_name(wheel))) + L" " + std::wstring(tr(c.label));
    return !hsl.empty()     ? hsl
           : !grade.empty() ? grade
           : c.label == Str::On || c.id == "border_style" ? title
           : generic          ? title + L" " + std::wstring(tr(c.label))
           : c.advanced       ? L"DIR " + std::wstring(tr(c.label))
                              : std::wstring(tr(c.label));
}

std::wstring setting_name(std::string_view control) {
    if (const Str step = scene_step_name(control); step != Str::Count) return std::wstring(tr(step));
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls)
            if (c.id == control) return row_name(sec, c);
    return widen(control);
}

std::wstring step_label(std::string_view control, const RenderSettings& s, Vec2 as_shot_xy,
                        const ProfileChoices& profiles) {
    if (control == "reset") return std::wstring(tr(Str::ResetPhoto));   // Task 4 (P-N8)
    if (control == "paste_settings") return std::wstring(tr(Str::StepPaste));   // plan 14 (P14-R3)
    if (control == "apply_preset" || control.starts_with("apply_preset#")) {   // plan 14c (P14c-R4); plan 34: with the preset's name
        std::wstring label(tr(Str::StepApplyPreset));
        if (const size_t at = control.find('#'); at != std::string_view::npos) label += L": " + widen(control.substr(at + 1));
        return label;
    }
    if (control == "reset_settings") return std::wstring(tr(Str::StepResetSettings));
    if (control == "carry_settings") return std::wstring(tr(Str::StepCarry));   // plan 29 task 2
    if (control == "ai_change") return std::wstring(tr(Str::StepAiChange));   // plan 33 (R17)
    if (control == "virtual_copy") return std::wstring(tr(Str::StepVirtualCopy));   // plan 16 (P16-R6)
    if (control == "wb_pick") return std::wstring(tr(Str::WbSelector));   // plan 16 (P16-R11): the eyedropper's one step
    if (control == "new_preset") return std::wstring(tr(Str::StepNewPreset));   // plan 14c (P14c-R0): the preset list's steps
    if (control == "rename_preset") return std::wstring(tr(Str::StepRenamePreset));
    if (control == "delete_preset") return std::wstring(tr(Str::StepDeletePreset));
    if (control == "leak_new") return std::wstring(tr(Str::LeakNew));   // plan 15 (P15-R5): the button's step
    // plan 15c (P15c-R7): the Crop & Rotate steps; "crop_reset" is the group's ↺ below
    if (control == "crop") return std::wstring(tr(Str::StepCrop));
    if (control == "crop_angle") return std::wstring(tr(Str::StepCropAngle));
    if (control == "crop_aspect") return std::wstring(tr(Str::StepCropAspect));
    if (control == "rotate_left") return std::wstring(tr(Str::StepRotateLeft));
    if (control == "rotate_right") return std::wstring(tr(Str::StepRotateRight));
    if (control == "flip_horizontal") return std::wstring(tr(Str::StepFlipHorizontal));
    if (control == "flip_vertical") return std::wstring(tr(Str::StepFlipVertical));
    if (control == "crop_cancel") return std::wstring(tr(Str::StepCropCancel));
    if (control == "guide_add") return std::wstring(tr(Str::StepGuideAdd));   // plan 21 (P21-R15): the Guided tool's steps
    if (control == "guide_move") return std::wstring(tr(Str::StepGuideMove));
    if (control == "guide_remove") return std::wstring(tr(Str::StepGuideRemove));
    // plan 24 (P24-R8): the mask steps. "mask_show#<id>" is Show Mask / Hide Mask by that mask's state after the step.
    if (control == "mask_brush") return std::wstring(tr(Str::StepMaskBrush));
    if (control == "mask_erase") return std::wstring(tr(Str::StepMaskErase));
    if (control == "mask_linear") return std::wstring(tr(Str::MaskLinear));
    if (control == "mask_radial") return std::wstring(tr(Str::MaskRadial));
    if (control == "mask_move") return std::wstring(tr(Str::StepMaskMove));
    if (control == "mask_delete") return std::wstring(tr(Str::StepMaskDelete));
    if (control == "mask_part_delete") return std::wstring(tr(Str::StepMaskPartDelete));
    if (control == "mask_duplicate") return std::wstring(tr(Str::StepMaskDuplicate));
    if (control == "mask_invert") return std::wstring(tr(Str::StepMaskInvert));
    if (control == "mask_rename") return std::wstring(tr(Str::StepMaskRename));
    if (control.starts_with("mask_show")) {
        const size_t hash = control.find('#');
        const int id = hash == std::string_view::npos ? -1 : std::atoi(std::string(control.substr(hash + 1)).c_str());
        const auto it = std::find_if(s.masks.begin(), s.masks.end(), [id](const Mask& m) { return m.id == id; });
        return std::wstring(tr(it != s.masks.end() && !it->show ? Str::StepMaskHide : Str::StepMaskShow));
    }
    // plan 24 task 9 (P24-R8): "mask_reset#2" is "Mask 2 Reset", "mask_edit_contrast#2" "Mask 2 Contrast +20": the mask's name, then the global control's
    // own step name read from the mask's values (a tone curve channel and every edit-layer id, so the names are the global ones)
    if (control.starts_with("mask_reset#") || control.starts_with("mask_edit_")) {
        const size_t hash = control.rfind('#');
        const int id = hash == std::string_view::npos ? -1 : std::atoi(std::string(control.substr(hash + 1)).c_str());
        const auto it = std::find_if(s.masks.begin(), s.masks.end(), [id](const Mask& m) { return m.id == id; });
        if (it == s.masks.end()) return widen(control);
        const std::wstring name = mask_display_name(*it, size_t(it - s.masks.begin()));
        if (control.starts_with("mask_reset#")) return name + L" " + std::wstring(tr(Str::ResetPhoto));   // "Reset" / "초기화" (R8)
        const std::string key(control.substr(10, hash - 10));
        if (key == "amount") return name + L" " + std::wstring(tr(Str::MaskAmount)) + L" " + value_text(mask_amount_control(), it->amount);
        if (key == "moire") return name + L" " + std::wstring(tr(Str::MaskMoire)) + L" " + value_text(mask_moire_control(), it->moire);
        if (key == "exposure") return name + L" " + std::wstring(tr(Str::MaskExposure)) + L" " + value_text(mask_exposure_control(), it->exposure_ev);
        RenderSettings own;   // the mask's values in the places the global controls read
        own.edit = it->edit;
        own.tone_curve = it->tone_curve;
        return name + L" " + step_label(key.starts_with("tone_curve") ? key : "edit_" + key, own, as_shot_xy, profiles);
    }
    if (control == "rating") return std::wstring(tr(Str::StepRating));   // plan 14b (P14b-R9)
    if (control == "flag") return std::wstring(tr(Str::StepFlag));
    if (control == "label") return std::wstring(tr(Str::StepLabel));
    if (control.ends_with("_reset"))   // plan 14c (P14c-R8): "<group id>_reset", one per copy group (Basic's, Color Mixer's and Color Grading's were the first three)
        if (const std::optional<CopyGroup> g = copy_group_from_id(control.substr(0, control.size() - 6)))
            return std::wstring(tr(copy_group_title(*g))) + L" " + std::wstring(tr(Str::SectionReset));
    if (control == "edit_point_add" || control == "edit_point_remove")   // P12-R8: "Point Color Add", "Point Color Remove"
        return std::wstring(tr(Str::SecPointColor)) + L" " + std::wstring(tr(control == "edit_point_add" ? Str::PointAdd : Str::PointRemove));
    if (const auto [base, point] = split_point_id(control); point >= 0) {   // P12-R8: "Point Color Hue +10", "... Hue Range 60"
        if (const Control* c = point_control(base)) {
            const std::wstring name = std::wstring(tr(Str::SecPointColor)) + L" " + std::wstring(tr(c->label));
            return size_t(point) < s.edit.points.size() ? name + L" " + value_text(*c, get_point_value(s, point, base)) : name;
        }
    }
    if (const std::optional<CurveId> curve = curve_id_of(control)) {   // P11-R6: the channel's own id, "Tone Curve Red"
        const std::wstring title(tr(curve->scene ? Str::SecSceneCurve : Str::SecToneCurve));
        switch (curve->channel) {
            case CurveChannel::Rgb: return title;
            case CurveChannel::Luma: return title + L" " + std::wstring(tr(Str::CurveLuma));
            case CurveChannel::Red: return title + L" " + std::wstring(tr(Str::CurveRed));
            case CurveChannel::Green: return title + L" " + std::wstring(tr(Str::CurveGreen));
            case CurveChannel::Blue: return title + L" " + std::wstring(tr(Str::CurveBlue));
        }
    }
    if (control == "exposure_ev" && s.auto_exposure)   // plan 25c (P25c-R6): an automatic exposure step, "Exposure Auto"
        return std::wstring(tr(Str::ExposureEv)) + L" " + std::wstring(tr(Str::ExposureAuto));
    if (const Str step = scene_step_name(control); step != Str::Count) {   // plan 18 (P18-R11): "Red Primary Hue +10", "Luminance NR Detail 60"
        const Control& c = *find_control(control);
        return std::wstring(tr(step)) + L" " + value_text(c, get_value(s, control, as_shot_xy));
    }
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls) {
            if (c.id != control) continue;
            const std::wstring title(tr(sec.title));
            if (c.id == "wb_preset") {
                const std::optional<WbPreset> p = wb_preset_at(s);
                return p ? title + L" " + std::wstring(tr(wb_preset_name(int(*p)))) : title;
            }
            if (c.id == "paper_grade") return std::wstring(tr(c.label)) + L" " + widen(s.paper_grade);   // P13b-R13: "Paper Grade 3"
            if (c.id == "stamp_camera") {   // "Date Stamp NATURA CLASSICA": with "Camera" and the maker it does not fit a History row (row_labels)
                const std::wstring_view camera = tr(stamp_camera_name(int(get_value(s, c.id, as_shot_xy))));
                return title + L" " + std::wstring(camera.substr(camera.find(L' ') + 1));
            }
            if (c.id == "transform_upright")   // plan 21 (P21-R15), 21b: "Upright Guided", "Upright Vertical"
                return std::wstring(tr(c.label)) + L" " + std::wstring(tr(upright_str(s.transform.upright)));
            if (c.type == ControlType::Buttons) {   // P13-R10: "Film Development 9 min", the chip's time (the middle one while unset)
                const bool film = c.id == "film_development_time";
                const std::vector<double>& times = development_times(profiles, s, film);
                const int i = development_index(times, film ? s.film_development_time : s.print_development_time,
                                                default_development_time(profiles, s, film));
                return i < 0 ? std::wstring(tr(c.label))
                             : std::wstring(tr(c.label)) + L" " + minutes_text(times[size_t(i)]) + std::wstring(tr(Str::UnitMin));
            }
            const std::wstring name = row_name(sec, c);
            std::wstring value;
            if (c.type == ControlType::Slider) {
                value = value_text(c, get_value(s, c.id, as_shot_xy));
            } else if (c.type == ControlType::Toggle) {
                value = tr(get_value(s, c.id, as_shot_xy) >= 0.5 ? Str::On : Str::Off);
            } else if (c.type == ControlType::Wheels) {
                // no value: a wheel's hue and saturation are the gesture
            } else if (c.id == "film" || c.id == "print") {
                const std::string& stock = c.id == "film" ? s.film : s.print;
                value = stock.empty() ? std::wstring(tr(Str::FilmNone))   // film None (P-N7): "Film None"
                                      : stock_name(c.id == "film" ? profiles.films : profiles.prints, stock);
            } else if (c.id == "camera_filter") {
                value = tr(camera_filter_name(int(std::lround(get_value(s, c.id, as_shot_xy)))));
            } else if (c.id == "mist_family") {
                value = tr(mist_family_name(int(std::lround(get_value(s, c.id, as_shot_xy)))));
            } else if (c.id == "film_format_mm") {
                value = mm_text(s.film_format_mm);
            } else if (c.id == "leak_kind") {
                value = tr(leak_kind_name(int(get_value(s, c.id, as_shot_xy))));
            } else if (c.id == "stamp_format") {
                value = tr(stamp_format_name(int(get_value(s, c.id, as_shot_xy))));
            } else if (c.id == "stamp_corner") {
                value = tr(stamp_corner_name(int(get_value(s, c.id, as_shot_xy))));
            } else if (c.id == "border_style") {
                value = tr(border_style_name(int(get_value(s, c.id, as_shot_xy))));
            }
            return value.empty() ? name : name + L" " + value;
        }
    return widen(control);
}

}  // namespace otaru::app
