#include "app/copy_settings.hpp"

#include <algorithm>
#include <array>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"
#include "engine/edit_layer.hpp"
#include "engine/geometry.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace {

struct GroupInfo {
    std::string_view id;
    Str title;
    CopyBundle bundle;
};
// In CopyGroup order, which is the panel's section order (controls.cpp panel_sections()) and 7장's bundle order.
constexpr std::array<GroupInfo, kCopyGroups> kInfo = {{
    {"exposure", Str::SecExposure, CopyBundle::BeforeFilm},
    {"white_balance", Str::SecWhiteBalance, CopyBundle::BeforeFilm},
    {"scene_curve", Str::SecSceneCurve, CopyBundle::BeforeFilm},
    {"film_paper", Str::SecFilmPrint, CopyBundle::FilmPrint},
    {"print", Str::SecPrint, CopyBundle::FilmPrint},
    {"grain", Str::SecGrain, CopyBundle::FilmPrint},
    {"mist", Str::SecMist, CopyBundle::FilmPrint},
    {"halation", Str::SecHalation, CopyBundle::FilmPrint},
    {"basic", Str::SecBasic, CopyBundle::AfterPrint},
    {"tone_curve", Str::SecToneCurve, CopyBundle::AfterPrint},
    {"color_mixer", Str::SecColorMixer, CopyBundle::AfterPrint},
    {"color_grading", Str::SecColorGrading, CopyBundle::AfterPrint},
    {"border", Str::SecBorder, CopyBundle::AfterPrint},   // plan 15 (P15-R6): the border covers the finished picture
    {"date_stamp", Str::SecDateStamp, CopyBundle::BeforeFilm},   // the stamp and the leak are light before the film
    {"light_leak", Str::SecLightLeak, CopyBundle::BeforeFilm},
    {"crop", Str::SecCrop, CopyBundle::BeforeFilm},   // plan 15c (P15c-R9): the crop is applied before the film
    {"calibration", Str::SecCalibration, CopyBundle::BeforeFilm},   // plan 18 (P18-R10): the camera calibration, before the film (a look group)
    {"detail", Str::SecDetail, CopyBundle::AfterPrint},             // plan 19 (P19-R11): the sharpening, last of the after-print boxes
    {"lens", Str::SecLens, CopyBundle::BeforeFilm},                 // plan 20 (P20-R11): the lens correction, applied before the film; a photo's own like the crop
    {"transform", Str::SecTransform, CopyBundle::BeforeFilm},       // plan 21 (P21-R13): the transform, applied before the film; a photo's own like the crop
    {"masks", Str::MasksHead, CopyBundle::AfterPrint},              // plan 24 (P24-R9): the masks' coordinates are the photo's own like the crop; applied after the print
}};

using Keys = std::vector<std::string>;

Keys with_prefix(const char* prefix, std::initializer_list<const char*> names) {
    Keys k;
    for (const char* n : names) k.push_back(std::string(prefix) + n);
    return k;
}

Keys mist_keys(const std::string& prefix) {
    Keys k;
    for (const char* n : {"active", "family", "strength", "spatial_scale", "halo_warmth"}) k.push_back(prefix + n);
    return k;
}

Keys color_mixer_keys() {
    Keys k;
    for (const std::string_view colour : kHslNames)
        for (const char* axis : {"hue", "saturation", "luminance"}) k.push_back("edit.hsl_" + std::string(colour) + "_" + axis);
    k.push_back("edit.points");   // Point Color is part of the Color Mixer section
    return k;
}

Keys color_grading_keys() {
    Keys k;
    for (const char* wheel : {"global", "shadows", "midtones", "highlights"})
        for (const char* axis : {"hue", "saturation", "luminance"}) k.push_back(std::string("edit.grade_") + wheel + "_" + axis);
    k.push_back("edit.blending");
    k.push_back("edit.balance");
    return k;
}

Keys join(Keys a, const Keys& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// The table: the group a key belongs to is the panel section whose control edits it. Keys without a control sit with the
// section they belong to by what they do (a comment on each). Detail (sharpening) is added when the Detail section (sharpening,
// M7h) exists; until then texture and clarity are in Basic, where their sliders are.
const std::array<Keys, kCopyGroups>& table() {
    static const std::array<Keys, kCopyGroups> t = [] {
        std::array<Keys, kCopyGroups> t;
        // plan 25c (P25c-R10, owner 3a): the photo's auto state and its metered value move with the slider's value
        t[size_t(CopyGroup::Exposure)] = {"exposure_ev", "film_exposure_ev", "camera_filter", "auto_exposure", "ae_ev"};
        t[size_t(CopyGroup::WhiteBalance)] = {"wb_custom", "wb_temperature_k", "wb_tint"};   // wb_custom: set by the two sliders
        t[size_t(CopyGroup::SceneCurve)] = {"scene_curve"};
        t[size_t(CopyGroup::FilmPaper)] = {"film", "print", "scan_film", "invert", "film_development_time", "print_development_time",
                                           "paper_grade", "dir_couplers_active", "dir_couplers_amount",
                                           "dir_inhibition_samelayer", "dir_inhibition_interlayer", "dir_langmuir_donor_k_r",
                                           "dir_langmuir_donor_k_g", "dir_langmuir_donor_k_b", "dir_langmuir_receiver_k_r",
                                           "dir_langmuir_receiver_k_g", "dir_langmuir_receiver_k_b", "dir_diffusion_size_um",
                                           "dir_diffusion_tail_um", "dir_diffusion_tail_weight"};
        for (const auto& [key, field] : kDirGammaSettings) t[size_t(CopyGroup::FilmPaper)].push_back(key);
        // no control: output_space is the print's output encoding (Print), glare is the print's (Print)
        t[size_t(CopyGroup::Print)] = {"print_exposure", "y_filter_shift", "m_filter_shift", "output_space", "glare_active",
                                       "glare_percent", "glare_roughness", "glare_blur"};
        // no control: stochastic_effects is the grain's switch, grain_blur_dye_clouds_um the grain's
        t[size_t(CopyGroup::Grain)] = {"grain_active", "grain_rms_scale", "grain_uniformity_offset", "grain_blur",
                                       "grain_blur_dye_clouds_um", "stochastic_effects"};
        t[size_t(CopyGroup::Grain)] = join(t[size_t(CopyGroup::Grain)],   // plan 18 (P18-R10): the noise reduction rows sit in the Grain section
                                           with_prefix("scene.", {"nr_luminance", "nr_luminance_detail", "nr_luminance_contrast", "nr_color",
                                                                  "nr_color_detail", "nr_color_smoothness"}));
        t[size_t(CopyGroup::Mist)] = join(mist_keys("mist_"), mist_keys("enlarger_mist_"));   // enlarger_mist_*: no control
        // film_format_mm has its control here; no control: the halation boost / protect, lens blur, scanner blur and unsharp
        // mask and the spatial-effects switch are this section's other spatial effects
        t[size_t(CopyGroup::Halation)] = {"halation_active", "halation_amount", "halation_spatial_scale", "film_format_mm",
                                          "boost_ev", "boost_range", "protect_ev", "lens_blur_um", "scanner_lens_blur",
                                          "unsharp_sigma", "unsharp_amount", "spatial_effects"};
        t[size_t(CopyGroup::Basic)] = with_prefix("edit.", {"brightness", "contrast", "highlights", "shadows", "whites", "blacks",
                                                            "texture", "clarity", "vibrance", "saturation"});
        t[size_t(CopyGroup::Basic)].push_back("scene.dehaze");   // plan 18 (P18-R10): Dehaze sits in the Basic section
        t[size_t(CopyGroup::ToneCurve)] = {"tone_curve"};
        t[size_t(CopyGroup::ColorMixer)] = color_mixer_keys();
        t[size_t(CopyGroup::ColorGrading)] = color_grading_keys();
        t[size_t(CopyGroup::Border)] = {"marks.border.style", "marks.border.width"};
        t[size_t(CopyGroup::DateStamp)] = with_prefix("marks.stamp.", {"active", "format", "camera", "corner", "size", "ev"});
        t[size_t(CopyGroup::LightLeak)] = with_prefix("marks.leak.", {"active", "kind", "amount", "size"});   // never marks.leak.seed
        t[size_t(CopyGroup::Crop)] = with_prefix("geometry.", {"turn", "mirror", "angle", "cx", "cy", "w", "h"});
        t[size_t(CopyGroup::Calibration)] = with_prefix("scene.", {"shadows_tint", "red_hue", "red_saturation", "green_hue",
                                                                   "green_saturation", "blue_hue", "blue_saturation"});
        t[size_t(CopyGroup::Detail)] = with_prefix("sharpen.", {"amount", "radius", "detail", "masking"});
        t[size_t(CopyGroup::Lens)] = with_prefix("lens.", {"profile", "ca", "distortion", "vignetting", "manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple",
                                                       "defringe_purple_lo", "defringe_purple_hi", "defringe_green", "defringe_green_lo", "defringe_green_hi"});
        t[size_t(CopyGroup::Transform)] = with_prefix("transform.", {"upright", "guides", "solved", "vertical", "horizontal", "rotate", "aspect", "scale", "x_offset", "y_offset", "constrain"});
        t[size_t(CopyGroup::Masks)] = {"masks"};
        return t;
    }();
    return t;
}

constexpr CopyMask bit(CopyGroup g) { return CopyMask(1) << unsigned(g); }

struct PartInfo {
    std::string_view id;
    Str title;
    CopyGroup group;
};
constexpr std::array<PartInfo, kCopyParts> kParts = {{
    {"exposure_auto", Str::CopyPartAuto, CopyGroup::Exposure},
    {"exposure_value", Str::CopyPartExposure, CopyGroup::Exposure},
    {"film_exposure", Str::FilmExposureEv, CopyGroup::Exposure},
    {"wb_temperature", Str::WbTemperature, CopyGroup::WhiteBalance},
    {"wb_tint", Str::WbTint, CopyGroup::WhiteBalance},
}};

CopyMask parts_of(CopyGroup g) {
    CopyMask m = 0;
    for (size_t j = 0; j < kCopyParts; ++j)
        if (kParts[j].group == g) m |= part_bit(CopyPart(j));
    return m;
}
}  // namespace

CopyGroup group_of(CopyPart p) { return kParts[size_t(p)].group; }
std::string_view copy_part_id(CopyPart p) { return kParts[size_t(p)].id; }
Str copy_part_title(CopyPart p) { return kParts[size_t(p)].title; }

const std::vector<std::string>& copy_part_keys(CopyPart p) {
    static const std::array<std::vector<std::string>, kCopyParts> k = {{
        {"auto_exposure", "ae_ev", "film", "camera_filter"},   // the last two only read: what ae_ev was metered through (never pasted by this part)
        {"exposure_ev", "camera_filter", "auto_exposure", "ae_ev"},   // the last two: the exposure the source showed
        {"film_exposure_ev"},
        {"wb_custom", "wb_temperature_k"},   // wb_custom: whether the row was As Shot
        {"wb_custom", "wb_tint"},
    }};
    return k[size_t(p)];
}

CopyMask normalized(CopyMask m) {
    for (const CopyGroup g : {CopyGroup::Exposure, CopyGroup::WhiteBalance}) {
        const CopyMask parts = parts_of(g);
        if ((m & parts) == parts) m |= bit(g);
        if (m & bit(g)) m &= ~parts;
    }
    return m;
}

CopyBundle bundle_of(CopyGroup g) { return kInfo[size_t(g)].bundle; }
std::string_view copy_group_id(CopyGroup g) { return kInfo[size_t(g)].id; }
Str copy_group_title(CopyGroup g) { return kInfo[size_t(g)].title; }

std::optional<CopyGroup> copy_group_from_id(std::string_view id) {
    for (size_t i = 0; i < kCopyGroups; ++i)
        if (kInfo[i].id == id) return CopyGroup(i);
    return std::nullopt;
}

CopyMask look_mask() {
    CopyMask m = 0;
    for (size_t i = 0; i < kCopyGroups; ++i)   // not the exposure and white balance (a photo's own) nor the stamp and the leak (P15-R6) nor the crop (P15c-R9) nor the lens correction (P20-R11) nor the transform (P21-R13): a photo's own, as the crop
        if (const CopyGroup g = CopyGroup(i); g != CopyGroup::Exposure && g != CopyGroup::WhiteBalance && g != CopyGroup::DateStamp && g != CopyGroup::LightLeak &&
                                              g != CopyGroup::Crop && g != CopyGroup::Lens && g != CopyGroup::Transform && g != CopyGroup::Masks)   // nor the masks (P24-R9)
            m |= bit(g);
    return m;
}

CopyMask mask_of(const std::vector<std::string>& ids) {
    CopyMask m = 0;
    for (const std::string& id : ids) {
        if (const auto g = copy_group_from_id(id)) m |= bit(*g);
        for (size_t j = 0; j < kCopyParts; ++j)
            if (kParts[j].id == id) m |= part_bit(CopyPart(j));
    }
    return normalized(m);
}

std::vector<std::string> ids_of(CopyMask m) {
    m = normalized(m);
    std::vector<std::string> ids;
    for (size_t i = 0; i < kCopyGroups; ++i)
        if (m & bit(CopyGroup(i))) ids.emplace_back(kInfo[i].id);
    for (size_t j = 0; j < kCopyParts; ++j)
        if (m & part_bit(CopyPart(j))) ids.emplace_back(kParts[j].id);
    return ids;
}

const std::vector<std::string>& copy_group_keys(CopyGroup g) { return table()[size_t(g)]; }

const std::vector<std::string>& copy_never_keys() {
    static const std::vector<std::string> k = {"grain_seed", "marks.leak.seed"};
    return k;
}

std::vector<std::string> copy_key_path(std::string_view key) {
    std::vector<std::string> path;
    for (size_t from = 0, dot; from <= key.size(); from = dot + 1) {
        dot = std::min(key.find('.', from), key.size());
        path.emplace_back(key.substr(from, dot - from));
    }
    return path;
}

namespace {
RenderSettings without_masks(RenderSettings s) {
    s.masks.clear();
    return s;
}

const nlohmann::json& at_key(const nlohmann::json& j, const std::string& key) {
    const nlohmann::json* x = &j;
    for (const std::string& part : copy_key_path(key)) x = &x->at(part);
    return *x;
}
}  // namespace

namespace {
bool has_part(CopyMask m, CopyPart p) { return (m & bit(group_of(p))) || (m & part_bit(p)); }

// One white-balance row alone (plan 29 task 1): `id` is "wb_temperature_k" or "wb_tint". The other row keeps what the panel showed.
void paste_wb_row(RenderSettings& r, const RenderSettings& source, std::string_view id, std::optional<Vec2> as_shot) {
    if (!source.wb_custom && !r.wb_custom) return;   // As Shot on both: nothing to change
    const double& from = id == "wb_tint" ? source.wb_tint : source.wb_temperature_k;
    if (source.wb_custom && r.wb_custom) {
        (id == "wb_tint" ? r.wb_tint : r.wb_temperature_k) = from;
        return;
    }
    if (!as_shot) return;   // the target's as-shot light unknown: left as it was (paste_needs_as_shot)
    if (source.wb_custom) {   // off As Shot as the panel's row does it: the other row from the as-shot light
        set_value(r, id, from, *as_shot);
        return;
    }
    RenderSettings shot = r;   // an As Shot row pasted: the target's own as-shot value of that row
    shot.wb_custom = false;
    set_value(r, id, get_value(shot, id, *as_shot), *as_shot);
}
}  // namespace

bool paste_needs_as_shot(const RenderSettings& target, const RenderSettings& source, CopyMask m) {
    return has_part(m, CopyPart::WbTemperature) != has_part(m, CopyPart::WbTint) && target.wb_custom != source.wb_custom;
}

RenderSettings paste_settings(const RenderSettings& target, const RenderSettings& source, CopyMask m, std::optional<PxSize> photo,
                              std::optional<Vec2> as_shot) {
    // P24-R9: the masks never go through JSON here (that would write every stroke as text and build new ones): both sides are read without them
    // and r.masks is set afterwards, the strokes shared by pointer.
    nlohmann::json t = render_settings_json(without_masks(target));
    const nlohmann::json s = render_settings_json(without_masks(source));
    for (size_t i = 0; i < kCopyGroups; ++i) {
        if (!(m & bit(CopyGroup(i))) || CopyGroup(i) == CopyGroup::Masks) continue;
        for (const std::string& key : copy_group_keys(CopyGroup(i))) {
            nlohmann::json* x = &t;
            for (const std::string& part : copy_key_path(key)) x = &(*x)[part];
            *x = at_key(s, key);
        }
    }
    RenderSettings r = render_settings_from(t, "paste_settings");
    r.masks = (m & bit(CopyGroup::Masks)) ? source.masks : target.masks;
    if (photo && (m & bit(CopyGroup::Transform)) && (target.transform.constrain || r.transform.constrain))
        r.geometry = constrain_crop(r.geometry, r.transform, photo->w, photo->h);
    // Plan 29 task 1: the parts of a group whose bit is off (the group's bit moved all its keys above)
    if (!(m & bit(CopyGroup::Exposure))) {
        const bool a = m & part_bit(CopyPart::ExposureAuto), v = m & part_bit(CopyPart::ExposureValue);
        if (m & part_bit(CopyPart::FilmExposure)) r.film_exposure_ev = source.film_exposure_ev;
        if (v) r.camera_filter = source.camera_filter;
        if (a && v) {   // the group's four keys, as the group moves them
            r.auto_exposure = source.auto_exposure;
            r.exposure_ev = source.exposure_ev;
            r.ae_ev = source.ae_ev;
        } else if (v) {   // the exposure the source showed, set by hand (as the slider: P25c-R3)
            r.exposure_ev = source.exposure_ev + (source.auto_exposure ? source.ae_ev : 0);
            r.auto_exposure = false;
            r.ae_ev = 0;
        } else if (a && source.auto_exposure) {   // automatic, with the source's metered value where it was metered through the same film and filter (R10)
            r.auto_exposure = true;
            r.exposure_ev = 0;
            r.ae_ev = r.film == source.film && r.camera_filter == source.camera_filter ? source.ae_ev : 0;
        } else if (a && r.auto_exposure) {   // set by hand at the exposure it showed
            r.exposure_ev += r.ae_ev;
            r.auto_exposure = false;
            r.ae_ev = 0;
        }
    }
    if (!(m & bit(CopyGroup::WhiteBalance))) {
        const bool t = m & part_bit(CopyPart::WbTemperature), n = m & part_bit(CopyPart::WbTint);
        if (t && n) {   // both rows: the group's three keys
            r.wb_custom = source.wb_custom;
            r.wb_temperature_k = source.wb_temperature_k;
            r.wb_tint = source.wb_tint;
        } else if (t || n) {
            paste_wb_row(r, source, t ? "wb_temperature_k" : "wb_tint", as_shot);
        }
    }
    // P25c-R10 (as R7), plan 29: the Auto part not pasted, the film or the camera filter changed, the target automatic: its metered value was the old
    // film's, so it is metered again (0 until then). With the Exposure group or the Auto part the pasted value is the new film's and stays.
    if (!has_part(m, CopyPart::ExposureAuto) && r.auto_exposure && (r.film != target.film || r.camera_filter != target.camera_filter)) r.ae_ev = 0;
    return r;
}

CopyMask non_default_groups(const RenderSettings& s, const RenderSettings& defaults) {
    const nlohmann::json a = render_settings_json(without_masks(s)), d = render_settings_json(without_masks(defaults));
    CopyMask m = s.masks != defaults.masks ? bit(CopyGroup::Masks) : 0;   // strokes compare pointer first
    for (size_t i = 0; i < kCopyGroups; ++i) {
        if (CopyGroup(i) == CopyGroup::Masks) continue;
        for (const std::string& key : copy_group_keys(CopyGroup(i)))
            if (key != "ae_ev" && at_key(a, key) != at_key(d, key)) {   // plan 25c: the metered value is no value set (the auto state is: R6)
                m |= bit(CopyGroup(i));
                break;
            }
    }
    return m;
}

}  // namespace otaru::app
