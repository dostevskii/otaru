#pragma once
// The copy groups (plan 14 task 2, P14-R2, P14-R3): which settings keys Ctrl+C / Ctrl+V move. One group per panel section
// that exists (controls.cpp panel_sections(); the three marks groups get theirs with plan 15 task 6; the Crop group's section comes with plan 15c task 5), twenty of them; a group is a list of keys of render_settings_json (a key of
// the "edit" object is written "edit.<key>", the geometry's "geometry.<key>", the scene's "scene.<key>", the sharpening's "sharpen.<key>", the lens correction's "lens.<key>", the transform's "transform.<key>"). The table is in copy_settings.cpp and the coverage test holds it complete:
// every key is in exactly one group or in never-copied. Pure: no Qt, no window (nlohmann only in the .cpp).
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/strings.hpp"
#include "engine/colormath.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

enum class CopyGroup { Exposure, WhiteBalance, SceneCurve, FilmPaper, Print, Grain, Mist, Halation, Basic, ToneCurve,
                       ColorMixer, ColorGrading, Border, DateStamp, LightLeak,   // plan 15 (P15-R6): these three, after the old bits
                       Crop,                                                      // plan 15c (P15c-R9): the geometry, never in a preset
                       Calibration,                                               // plan 18 (P18-R10): bit 16, kept last so the older bits stay
                       Detail,                                                    // plan 19 (P19-R11): bit 17, AfterPrint
                       Lens,                                                      // plan 20 (P20-R11): bit 18, BeforeFilm, per photo (not in look_mask)
                       Transform,                                                 // plan 21 (P21-R13): bit 19, BeforeFilm, per photo (not in look_mask)
                       Masks };                                                   // plan 24 (P24-R9): bit 20, AfterPrint, per photo (not in look_mask, never in a preset)
inline constexpr size_t kCopyGroups = 21;
using CopyMask = uint32_t;   // bit i = CopyGroup(i); bit kCopyGroups + j = CopyPart(j)
enum class CopyBundle { BeforeFilm, FilmPrint, AfterPrint };

// Plan 29 task 1 (owner decision 1): the parts of the Exposure and White Balance groups the Copy Settings window (and Save as Preset) checks one by
// one. A group's bit is the whole group (every part); a part's bit counts only while its group's bit is off. The groups, the section ↺,
// non_default_groups and look_mask stay by group. normalized() is the one shape that is saved: a group with all its parts is its bit alone.
enum class CopyPart { ExposureAuto, ExposureValue, FilmExposure, WbTemperature, WbTint };
inline constexpr size_t kCopyParts = 5;
constexpr CopyMask part_bit(CopyPart p) { return CopyMask(1) << (kCopyGroups + unsigned(p)); }
CopyGroup group_of(CopyPart p);                  // Exposure for the first three, WhiteBalance for the last two
std::string_view copy_part_id(CopyPart p);       // "exposure_auto", "exposure_value", "film_exposure", "wb_temperature", "wb_tint" (app.json, presets.json)
Str copy_part_title(CopyPart p);
// The keys a preset holds for the part: auto = auto_exposure, ae_ev and (read only, what ae_ev was metered through) film, camera_filter; exposure value = exposure_ev, camera_filter and (to read the exposure the panel showed)
// auto_exposure, ae_ev; film exposure = film_exposure_ev; temperature = wb_custom, wb_temperature_k; tint = wb_custom, wb_tint.
const std::vector<std::string>& copy_part_keys(CopyPart p);
CopyMask normalized(CopyMask m);                 // a group's bit clears its parts' bits; all of a group's parts become the group's bit

CopyBundle bundle_of(CopyGroup g);               // 7장: before the film / film and print / after the print
std::string_view copy_group_id(CopyGroup g);     // "exposure", "white_balance", "scene_curve", "film_paper", ... (app.json)
std::optional<CopyGroup> copy_group_from_id(std::string_view id);   // groups only (a part id is no section)
Str copy_group_title(CopyGroup g);               // the section's Str (Str::SecExposure ...), the same words as the panel
CopyMask look_mask();                            // SceneCurve + Calibration + FilmPrint bundle + AfterPrint bundle (not Crop, not Lens, not Transform, not Masks)
CopyMask mask_of(const std::vector<std::string>& ids);   // group and part ids, unknown ids skipped; normalized ("exposure" is all three parts)
std::vector<std::string> ids_of(CopyMask m);             // normalized(m): its groups in CopyGroup order, then its parts in CopyPart order

// The group's keys: top-level keys of the settings JSON, "edit.<key>" for the members of its "edit" object and
// "marks.<group>.<key>" for the members of the groups of its "marks" object (P15-R5), "geometry.<key>" for the Crop group's (P15c-R3), "scene.<key>" for the Calibration, Basic (dehaze) and Grain (noise reduction) groups (P18-R10), "sharpen.<key>" for the Detail group (P19-R11), "lens.<key>" for the Lens group (P20-R11), "transform.<key>" for the Transform group (P21-R13).
// The Masks group (P24-R9) is the one key "masks": paste_settings and non_default_groups work on RenderSettings::masks (no JSON of the strokes); a settings JSON without "masks" is the empty list.
const std::vector<std::string>& copy_group_keys(CopyGroup g);
// A key of copy_group_keys as its path in the settings JSON: "edit.x" is {"edit", "x"}, "marks.leak.seed" is {"marks", "leak", "seed"}.
std::vector<std::string> copy_key_path(std::string_view key);
// The keys no group moves: grain_seed, marks.leak.seed (a photo's own). Plan 25c (P25c-R10): auto_exposure and ae_ev are the Exposure group's.
const std::vector<std::string>& copy_never_keys();

// target with the checked groups' keys replaced by source's; never the copy_never_keys (kept from target).
// Plan 21 (P21-R7, R13): with `photo` (the target's upright size) and the Transform group in m, a Constrain Crop that is on in the target before or in
// the pasted transform fits the result's crop to the pasted transform (constrain_crop), in the same step. Without a size (a photo of the library that is
// not open) the crop is left as pasted.
// Plan 25c (P25c-R10), plan 29: without the Auto part (or the Exposure group), when the film or the camera filter changed and the result is automatic,
// its ae_ev is 0 (metered again); nothing else of the exposure is touched.
// Plan 29 task 1, the parts alone (the group's bit off; Auto and Exposure value together move their four keys as the group does):
// - Auto: the source automatic makes the result automatic (exposure_ev 0) with the source's ae_ev, 0 when the result's camera filter is not the
//   source's (it was metered through another filter); the source set by hand makes an automatic result set by hand at the exposure it showed.
// - Exposure value: the camera filter and the exposure the source showed (exposure_ev + its ae_ev when automatic), set by hand (as the slider).
// - Film exposure: film_exposure_ev.
// - Temperature or Tint alone: that row's value; the other row keeps the value the panel showed, so a result off As Shot takes the as-shot value
//   of the other row from `as_shot` (the target's as-shot light, controls' set_value), and a row pasted from an As Shot source is the target's
//   own as-shot value. When `as_shot` is needed (paste_needs_as_shot) and not given, the white balance is left as it was.
RenderSettings paste_settings(const RenderSettings& target, const RenderSettings& source, CopyMask m, std::optional<PxSize> photo = std::nullopt,
                              std::optional<Vec2> as_shot = std::nullopt);
// True when paste_settings(target, source, m) reads the target's as-shot light: one white-balance row alone, one side As Shot and the other not.
bool paste_needs_as_shot(const RenderSettings& target, const RenderSettings& source, CopyMask m);

// Plan 14c (P14c-R8): the groups in which some key of `s` differs from `defaults`' (the section ↺ is on for exactly these); one JSON compare of each.
// ae_ev is not compared (plan 25c: the metered value is no value set by hand). auto_exposure is (plan 25c task 2, P25c-R6): the panel passes the
// photo's own auto state against defaults that are automatic, so the Exposure ↺ is on for a photo set by hand, even at 0 EV (its ↺ makes it automatic).
CopyMask non_default_groups(const RenderSettings& s, const RenderSettings& defaults);

}  // namespace otaru::app
