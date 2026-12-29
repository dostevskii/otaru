#pragma once
#include "engine/colormath.hpp"
#include "engine/curves.hpp"
#include "engine/edit_layer.hpp"
#include "engine/film_marks.hpp"
#include "engine/geometry.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/lens.hpp"
#include "engine/mask.hpp"
#include "engine/transform.hpp"
#include "engine/profile.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace otaru {

struct MistSettings {                        // spektrafilm DiffusionFilterParams (research B.3)
    bool active = false;
    std::string family = "black_pro_mist";   // black_pro_mist | pro_mist | glimmerglass | cinebloom
    double strength = 0.5;
    double spatial_scale = 1.0;
    double halo_warmth = 0.0;
    friend bool operator==(const MistSettings&, const MistSettings&) = default;
};

struct RenderSettings {
    std::string film = "kodak_portra_400";
    std::string print = "kodak_portra_endura";
    bool scan_film = false;          // scan the film directly (slides). The CLI sets it when the film is positive (as the GUI does)
    // Plan 29 task 4: the Paper "Invert" - with scan_film on a negative film the scan is inverted (precompute_invert); ignored for a
    // positive film and without scan_film. The app pairs it with scan_film (scan_pick, film_pick). JSON "invert"; a missing key is off
    // (a record of before plan 29 renders its negative scan as it did).
    bool invert = false;
    bool auto_exposure = true;
    double ae_ev = 0.0;   // the photo's stored auto exposure, EV (P11-R7): the gain uses it when auto_exposure; |ae_ev| <= 20
    double exposure_ev = 0.0;        // spec ch. 7 "exposure": scene light gain before the film (added to the auto-exposure value)
    double film_exposure_ev = 0.0;   // camera.exposure_compensation_ev ("film exposure (advanced)")
    // film_render / print_render .chemistry.development_time (P13-R3), minutes: a BW profile's nearest development-time
    // column (select_development_time); nullopt (JSON null or no key) the profile's default_development_time column (HP5: 6.5), else its middle one. A colour profile has none and ignores it.
    std::optional<double> film_development_time, print_development_time;
    // The Multigrade grade (P13b-R7): one of kPaperGrades. On a paper with a grade table (paper_grades) digest prints with
    // the grade's filter pack and print exposure; any other paper ignores it.
    std::string paper_grade = "2";
    // camera.color_filter (P13-R4): one of kCameraFilters (engine/camera_filter.hpp); its transmittance multiplies the
    // film sensitivity. "none": no filter, nothing multiplied.
    std::string camera_filter = "none";
    // film_render.dir_couplers, all 22 DirCouplersParams values (params_schema.py:135-148@28bf883; P11-R23). The nine
    // gammas are the film's couplers.toml preset (_apply_couplers_preset) while unset (nullopt; JSON null or no key);
    // choosing a film or a paper unsets them again (reset_dir_gammas), as spektrafilm's GUI applies the preset then.
    bool dir_couplers_active = true;
    double dir_couplers_amount = 1.0;
    double dir_inhibition_samelayer = 1.0, dir_inhibition_interlayer = 1.0;
    std::optional<double> dir_gamma_samelayer_r, dir_gamma_samelayer_g, dir_gamma_samelayer_b;
    std::optional<double> dir_gamma_r_to_g, dir_gamma_r_to_b, dir_gamma_g_to_r, dir_gamma_g_to_b, dir_gamma_b_to_r,
        dir_gamma_b_to_g;
    double dir_langmuir_donor_k_r = 1.0, dir_langmuir_donor_k_g = 1.0, dir_langmuir_donor_k_b = 1.0;
    double dir_langmuir_receiver_k_r = 1.0, dir_langmuir_receiver_k_g = 1.0, dir_langmuir_receiver_k_b = 1.0;
    double dir_diffusion_size_um = 20.0, dir_diffusion_tail_um = 200.0, dir_diffusion_tail_weight = 0.03;
    double print_exposure = 1.0;     // enlarger.print_exposure
    double y_filter_shift = 0.0;     // enlarger.y_filter_shift
    double m_filter_shift = 0.0;     // enlarger.m_filter_shift
    std::string output_space = "sRGB";   // io.output_color_space. A name missing from Baked::outputs is rejected at configure
    // Spatial effects (research A.2, A.3); defaults = spektrafilm library defaults.
    bool spatial_effects = true;        // false = debug.deactivate_spatial_effects
    double film_format_mm = 35.0;       // camera.film_format_mm
    bool halation_active = true;        // halation.active
    double halation_amount = 1.0, halation_spatial_scale = 1.0;
    double boost_ev = 0.0, boost_range = 0.3, protect_ev = 4.0;   // halation.boost_ev / boost_range / protect_ev
    double lens_blur_um = 0.0;          // camera.lens_blur_um
    MistSettings mist;                  // camera.diffusion_filter;   JSON keys mist_active, mist_family, mist_strength, mist_spatial_scale, mist_halo_warmth
    MistSettings enlarger_mist;         // enlarger.diffusion_filter; JSON keys enlarger_mist_active, ... (same suffixes)
    double scanner_lens_blur = 0.0;     // scanner.lens_blur, pixels
    double unsharp_sigma = 0.7, unsharp_amount = 0.7;   // scanner.unsharp_mask = (sigma px, amount)
    // Stochastic effects (research A.2, A.3; P4-R1, P4-R3, P4-R5); defaults = spektrafilm library defaults.
    bool stochastic_effects = true;     // false = debug.deactivate_stochastic_effects
    uint32_t grain_seed = 0;            // Philox key; JSON: integer 0..2^32-1. Not a spektrafilm parameter. Keys BOTH grain (draw slots 0-8) and glare (slot 9)
    bool grain_active = true;           // film_render.grain.active
    double grain_rms_scale = 1.0;           // x the film preset's rms_granularity; (0, 10] (P10-R3)
    double grain_uniformity_offset = 0.0;   // + the film preset's uniformity, each channel clipped to [0, 1]; [-1, 1]
    double grain_blur = 0.89;           // px
    double grain_blur_dye_clouds_um = 2.0;
    bool glare_active = true;           // print_render.glare.active
    double glare_percent = 0.03, glare_roughness = 0.7, glare_blur = 0.5;   // glare_blur in px
    // White balance (plan 6, P6-R8). wb_custom == false: as shot, nothing is multiplied. Otherwise the target light is
    // cct_duv_to_xy(wb_temperature_k, wb_tint / kTintScale) and the as-shot light must be given to the Pipeline.
    bool wb_custom = false;
    double wb_temperature_k = 6500, wb_tint = 0;
    // The two curves (plan 11, P11-R2); JSON: {"rgb": C, "luma": C, "red": C, "green": C, "blue": C}, C = {"points":
    // [[x, y], ...], "highlights", "lights", "darks", "shadows", "splits": [s1, s2, s3]}, every key required (P11-R5).
    CurveSet scene_curve;   // before the film (P11-R3)
    CurveSet tone_curve;    // after encode (P11-R4)
    // The post-print edit layer (plan 12, P12-R2); JSON: the "edit" object of edit_layer_json, every key required inside it.
    EditLayer edit;
    // The film's marks (plan 15, P15-R5): border, date stamp, light leak; JSON: the "marks" object of film_marks_json, every key
    // required inside it. The engine ignores it until the passes come (plan 15 tasks 4, 5).
    FilmMarks marks;
    // Crop and rotate (plan 15c, P15c-R3), applied to the host input before the film; JSON: the "geometry" object of geometry_json, every key
    // required inside it; a missing object is Geometry{}. Never in presets, not in a LUT (lut_settings).
    Geometry geometry;
    // The pre-film scene adjustments (plan 18, P18-R2): Calibration, Dehaze, Noise Reduction; JSON: the "scene" object of
    // scene_adjust_json, every key required inside it; a missing object is SceneAdjust{}. Not in a LUT (lut_settings).
    SceneAdjust scene;
    Sharpen sharpen;   // plan 19 (P19-R2): JSON "sharpen"; a missing object is Sharpen{}. Not in a LUT.
    LensCorrection lens;   // plan 20 (P20-R2): JSON "lens"; a missing object is LensCorrection{} (on). Not in a LUT.
    Transform transform;   // plan 21 (P21-R2): JSON "transform"; a missing object is Transform{}. Not in a LUT.
    // Masks (plan 24, P24-R2): JSON "masks", masks_json's list; a missing key is the empty list, and the empty list writes no key (P24-R7).
    std::vector<Mask> masks;
    // Film None (film-none plan, P-N1): film == "" renders with no film chain, through the default tone curve (P-N6).
    bool has_film() const { return !film.empty(); }
    friend bool operator==(const RenderSettings&, const RenderSettings&) = default;
};
// P12-R7 (final review I1): s with what runs after the Point Color stage turned off - the colour balance wheels, Texture, Clarity
// and the Tone Curve - so a pixel read from its render is the colour the next point compares. The points stay: a new point
// compares what the ones before it left. Plan 24 (P24-R10): the masks are dropped too.
inline RenderSettings pick_probe(RenderSettings s) {
    s.masks.clear();   // plan 24 (P24-R10): the eyedroppers read the global picture
    s.tone_curve = {};
    s.edit.texture = s.edit.clarity = 0;
    for (GradeWheel* w : {&s.edit.grade_global, &s.edit.grade_shadows, &s.edit.grade_midtones, &s.edit.grade_highlights})
        w->saturation = w->luminance = 0;
    return s;
}
// The DIR coupler gammas of couplers.toml (P10-R12): same layer (R, G, B) and the interlayer pairs (donor -> the two
// other receivers, in R, G, B order).
struct DirGammas {
    Vec3 samelayer;
    Vec2 r_to_gb, g_to_rb, b_to_rg;
};
// The nine gamma settings (P11-R23) in DirGammas order: same layer R, G, B; R -> G, B; G -> R, B; B -> R, G.
inline constexpr std::pair<const char*, std::optional<double> RenderSettings::*> kDirGammaSettings[] = {
    {"dir_gamma_samelayer_r", &RenderSettings::dir_gamma_samelayer_r},
    {"dir_gamma_samelayer_g", &RenderSettings::dir_gamma_samelayer_g},
    {"dir_gamma_samelayer_b", &RenderSettings::dir_gamma_samelayer_b},
    {"dir_gamma_r_to_g", &RenderSettings::dir_gamma_r_to_g},
    {"dir_gamma_r_to_b", &RenderSettings::dir_gamma_r_to_b},
    {"dir_gamma_g_to_r", &RenderSettings::dir_gamma_g_to_r},
    {"dir_gamma_g_to_b", &RenderSettings::dir_gamma_g_to_b},
    {"dir_gamma_b_to_r", &RenderSettings::dir_gamma_b_to_r},
    {"dir_gamma_b_to_g", &RenderSettings::dir_gamma_b_to_g},
};
template <class G>   // DirGammas or const DirGammas: the i-th of kDirGammaSettings' order
auto& dir_gamma(G& g, size_t i) {
    return i < 3 ? g.samelayer[i] : i < 5 ? g.r_to_gb[i - 3] : i < 7 ? g.g_to_rb[i - 5] : g.b_to_rg[i - 7];
}
// The nine DIR gammas unset: the film's preset again (P11-R23), in the same edit as a film or paper choice.
void reset_dir_gammas(RenderSettings& s);

// The paper grades in their order (P13b-R7; no half grades).
inline constexpr std::string_view kPaperGrades[] = {"00", "0", "1", "2", "3", "4", "5"};
// The grades of paper's table in data_dir.parent_path()/"spektralab"/"paper_grades.json" (kPaperGrades order, cached
// with digest's files); empty for a paper without a table or when the file is missing.
std::vector<std::string> paper_grades(const std::filesystem::path& data_dir, std::string_view paper);

// Keys = field names. Missing keys keep their defaults (inside a curve object every key is required); an unknown key (or a grain_seed that is not an integer 0..2^32-1) throws std::runtime_error.
RenderSettings load_render_settings(const std::filesystem::path& json);

// The open catalog's output gamut (P10-R2); not a RenderSettings field. Oklch: 28bf883's default; Cam16Classic: the
// CAM16-UCS stage of 3bb2c2d, unchanged.
enum class OutputGamut { Oklch, Cam16Classic };
OutputGamut output_gamut_from(std::string_view name);   // "oklch" | "cam16_classic"; else std::invalid_argument
std::string_view output_gamut_name(OutputGamut g);

// Spatial parameters as spektrafilm digest_params leaves them (um, px). With spatial_effects=false they equal
// what deactivate_spatial_effects produces (research A.1): sigmas 0, halation and mists off; the boost stays.
struct SpatialDigest {
    double film_format_mm = 35;
    bool halation_active = false;
    double scatter_amount = 1, scatter_spatial_scale = 1;
    Vec3 scatter_core_um{}, scatter_tail_um{}, scatter_tail_weight{};
    double halation_amount = 1, halation_spatial_scale = 1;
    Vec3 halation_strength{}, halation_first_sigma_um{};
    int halation_n_bounces = 3;
    double halation_bounce_decay = 0.5;
    bool halation_renormalize = true;
    double boost_ev = 0, boost_range = 0.3, protect_ev = 4, lens_blur_um = 0;
    double dir_diffusion_size_um = 0, dir_diffusion_tail_um = 200, dir_diffusion_tail_weight = 0.03;   // params_schema.py:146-148@28bf883
    MistSettings mist, enlarger_mist;
    double scanner_lens_blur = 0, unsharp_sigma = 0, unsharp_amount = 0;
    friend bool operator==(const SpatialDigest&, const SpatialDigest&) = default;
};

// Stochastic parameters as spektrafilm digest_params leaves them (research A.1). stochastic_effects=false switches
// grain and glare off; spatial_effects=false zeroes the three blurs and the unsharp mask and keeps the noise. The grain
// statistics are the film's grain.toml preset (P10-R12), then the RMS times grain_rms_scale and the uniformity plus
// grain_uniformity_offset (P10-R3, P10-R8).
struct StochasticDigest {
    bool grain_active = false;
    uint32_t seed = 0;
    Vec3 rms_granularity{6, 8, 10}, density_min{0.03, 0.03, 0.03}, uniformity{0.97, 0.97, 0.97};   // GrainParams defaults
    Vec3 particle_scale_sublayers{1.0, 0.5, 0.25};
    double blur = 0, blur_dye_clouds_um = 0;
    double mult_usm_sigma = 0.7, mult_usm_amount = 0;   // 1.5 with spatial_effects, 0 without (digest_params)
    bool glare_active = false;
    double glare_percent = 0.03, glare_roughness = 0.7, glare_blur = 0;
    friend bool operator==(const StochasticDigest&, const StochasticDigest&) = default;
};

// _apply_couplers_preset (runtime/params_builder.py:263-300@28bf883) for a film: the class default
// (defaults.<color|bw>.<positive|negative>), for a colour cine negative the cine table (reference illuminant starting
// with "T" or "t": tungsten, else daylight), then the stock's table.
DirGammas dir_gamma_preset(const ProfileInfo& film);
// The same for a bundled film by name, through digest()'s profile cache; std::runtime_error for an unknown profile.
DirGammas dir_gamma_preset(const std::string& film, const std::filesystem::path& data_dir);

// spektrafilm digest_params (research A.1): the neutral print filter database, the DIR coupler gammas of
// _apply_couplers_preset, the grain preset of _apply_grain_preset and the spatial parameters (halation preset included).
struct Digested {
    RenderSettings s;
    std::filesystem::path filters_dir;          // the data dir's filters folder (precompute_filming reads the camera filter)
    Profile film, print;
    bool dir_active = true;                     // DIR: s.dir_couplers_active (off: develop without the couplers)
    Vec3 gamma_samelayer;                       // the film's preset (dir_gamma_preset), each set setting over it
    Vec2 gamma_r_to_gb, gamma_g_to_rb, gamma_b_to_rg;
    double dir_amount = 1.0, inhibition_samelayer = 1.0, inhibition_interlayer = 1.0;   // the settings (P11-R23)
    Vec3 langmuir_donor_k{1, 1, 1}, langmuir_receiver_k{1, 1, 1};
    double c_filter_neutral = 0, m_filter_neutral = 0, y_filter_neutral = 0;   // neutral_print_filters.json[print][TH-KG3][film]
    std::string enlarger_illuminant = "TH-KG3";
    bool print_exposure_compensation = true, normalize_print_exposure = true;
    double preflash_exposure = 0.0;
    SpatialDigest spatial;
    StochasticDigest stochastic;
};
// First throws std::invalid_argument naming the field for a non-finite or out-of-range value: |exposure_ev| <= 20, |ae_ev| <= 20,
// |film_exposure_ev| <= 20, 0 < print_exposure <= 100, |y_filter_shift| <= 200, |m_filter_shift| <= 200 (P2-R15), and the spatial ranges of P3-R6
// (film_format_mm 8..120, halation_amount / halation_spatial_scale / boost_ev / mist spatial_scale 0..10, boost_range 0..1,
// protect_ev 0..20, lens_blur_um 0..1000, mist strength 0..2, halo_warmth +-1.5, scanner_lens_blur / unsharp_sigma 0..50,
// unsharp_amount 0..10). The stochastic ranges of P4 and P10-R3: grain_rms_scale (0, 10],
// grain_uniformity_offset -1..1, grain_blur 0..10, grain_blur_dye_clouds_um 0..50, glare_percent / glare_roughness 0..1,
// glare_blur 0..10. The DIR couplers (P11-R23, upstream's params_manifest.py lower bounds, its GUI spin boxes' top
// 1,000,000): amount, the two inhibitions, a set gamma, diffusion_size_um and diffusion_tail_um 0..1e6, the Langmuir k
// 0.1..1e6, diffusion_tail_weight 0..1. The white balance (P6-R8; checked also with wb_custom off): wb_temperature_k 1667..25000,
// |wb_tint| <= 150. A set development time (P13-R3): 0 < t <= 120. paper_grade one of kPaperGrades (P13b-R7). The two curves: check_curves (std::invalid_argument "scene_curve.<channel>: ...",
// "tone_curve.<channel>: ..."). The edit layer: check_edit_layer (std::invalid_argument "edit.<key>: ..."). An unknown mist family throws std::runtime_error.
// The profiles are those of the three folders of list_all_profiles(data_dir) (P13b-R3; an unknown name throws
// std::runtime_error("unknown profile '<x>'"), a name in two folders list_all_profiles's error).
// The profile list, the parsed profiles (curves refreshed from the model, refresh_curves_from_model, P10-R13) and
// neutral_print_filters.json (spektrafilm's, then data/negs/filters' and data/otaru/filters' for the pairs it lacks, P15d-R7) are cached for the whole process, keyed by path (mutex-protected): the data files are
// assumed not to change while the process runs. A pair missing from the database prints with filters (0, 50, 50).
// A print with a grade table (paper_grades, P13b-R7) prints with its grade's pack instead, (0, m, y), and s.print_exposure
// times the grade's print exposure (in Digested::s; the user's filter shifts still add on top).
// A BW film or print (P13-R2, R3) is a copy of the cached profile folded to its development time
// (select_development_time), made three equal lanes (bw_lanes) and refreshed from the model, more than three
// sub-layers merged to three (merge_sublayers, P13b-R5: the grain's {n,3,3}; the curve unchanged); a BW film's per-channel
// presets (grain statistics, halation and scatter, the DIR same-layer gamma and Langmuir k) take their first value in
// each lane and the DIR interlayer gammas are 0 (upstream's one channel, match_channels / gamma_samelayer_rgb[:1]).
// Film None (!s.has_film(), P-N1): the checks above all run, then no profile or database is read and the rest of
// Digested keeps its defaults (spatial and stochastic effects off: no scanner blur or unsharp mask in encode).
Digested digest(const RenderSettings& s, const std::filesystem::path& data_dir);   // data_dir = .../data/spektrafilm

}  // namespace otaru
