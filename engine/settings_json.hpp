#pragma once
// RenderSettings <-> a JSON object (plan 9 P9-R17). The only engine header that includes nlohmann/json.hpp: only the
// files that need the JSON include it (settings.cpp, app/edits.cpp, tests), so settings.hpp stays light.
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/settings.hpp"

namespace otaru {

// The readers' common checks, defined in settings.cpp. o has exactly `keys`; else std::runtime_error("<at>: no \"k\"" or
// "<at>: unknown key \"k\"").
void exact_keys(const nlohmann::json& o, const std::vector<std::string_view>& keys, const std::string& at);
// o[key], which must be there; std::runtime_error("<at>.<key>: not a number") for another type.
double number_at(const nlohmann::json& o, std::string_view key, const std::string& at);

// An EditLayer as the settings' "edit" object (P12-R2): {"contrast": n, ..., "hsl_red_hue": n, ..., "grade_shadows_hue": n,
// ..., "blending": n, "balance": n, "points": [...]}, a point {"rgb": [r, g, b], "hue", "saturation", "luminance",
// "hue_range", "saturation_range", "luminance_range"}.
nlohmann::json edit_layer_json(const EditLayer& e);
// Every key required. std::runtime_error("<where>: edit...") for a missing or unknown key, a wrong type, a value
// check_edit_layer refuses, or more than kMaxPoints points.
EditLayer edit_layer_from(const nlohmann::json& j, const std::string& where);

// FilmMarks as the settings' "marks" object (P15-R5): {"border": {"style", "width"}, "stamp": {"active", "format", "corner",
// "size", "ev"}, "leak": {"active", "kind", "amount", "size", "seed"}}.
nlohmann::json film_marks_json(const FilmMarks& m);
// Every key required, at both levels; the seed an integer 0..2^32-1. std::runtime_error("<where>: marks...") for a missing or
// unknown key, a wrong type, or a value check_film_marks refuses.
FilmMarks film_marks_from(const nlohmann::json& j, const std::string& where);

// Geometry as the settings' "geometry" object (plan 15c, P15c-R3): {"turn", "mirror", "angle", "cx", "cy", "w", "h"}.
nlohmann::json geometry_json(const Geometry& g);
// Every key required. std::runtime_error("<where>: geometry...") for a missing or unknown key, a wrong type or a value check_geometry refuses.
Geometry geometry_from(const nlohmann::json& j, const std::string& where);

// SceneAdjust as the settings' "scene" object (plan 18, P18-R2): the 14 keys of scene_numbers().
nlohmann::json scene_adjust_json(const SceneAdjust& a);
// Every key required. std::runtime_error("<where>: scene...") for a missing or unknown key, a wrong type or a value
// check_scene_adjust refuses.
SceneAdjust scene_adjust_from(const nlohmann::json& j, const std::string& where);

// Sharpen as the settings' "sharpen" object (plan 19, P19-R2): {"amount": n, "radius": n, "detail": n, "masking": n}.
nlohmann::json sharpen_json(const Sharpen& s);
// Every key required. std::runtime_error("<where>: sharpen...") for a missing or unknown key, a wrong type or a value
// check_sharpen refuses.
Sharpen sharpen_from(const nlohmann::json& j, const std::string& where);

// LensCorrection as the settings' "lens" object (plan 20, P20-R2): {"profile": b, "ca": b, "distortion": n, "vignetting": n}; plan 20b (P20b-R2) adds
// the flat keys manual_distortion, manual_vignetting, manual_midpoint, defringe_purple(_lo, _hi), defringe_green(_lo, _hi): all thirteen are always written.
nlohmann::json lens_json(const LensCorrection& l);
// The four plan 20 keys are required, the nine plan 20b keys may be missing (neutral). std::runtime_error("<where>: lens...") for a missing or
// unknown key, a wrong type or a value check_lens refuses.
LensCorrection lens_from(const nlohmann::json& j, const std::string& where);

// Transform as the settings' "transform" object (plan 21, P21-R2): {"upright": "off"|"guided", "guides": [[x0, y0, x1, y1], ...], "vertical", "horizontal",
// "rotate", "aspect", "scale", "x_offset", "y_offset": n, "constrain": b}.
nlohmann::json transform_json(const Transform& t);
// Every key required. std::runtime_error("<where>: transform...") for a missing or unknown key, a wrong type or a value
// check_transform refuses.
Transform transform_from(const nlohmann::json& j, const std::string& where);

// A CurveSet as P11-R5's JSON: {"rgb": C, "luma": C, "red": C, "green": C, "blue": C}, C = {"points": [[x, y], ...], "highlights", "lights",
// "darks", "shadows", "splits": [s1, s2, s3]}. The reader needs every key, then check_curves; errors name "<where>: <key>.<channel>".
nlohmann::json curve_set_json(const CurveSet& s);
CurveSet curve_set_from(const nlohmann::json& j, const std::string& where, const std::string& key);

// The masks as the settings' "masks" list (plan 24, P24-R7): [{"id", "name", "show", "amount", "edit" (edit_layer_json), "tone_curve"
// (curve_set_json), "parts": [{"id", "kind": "brush"|"linear"|"radial", "join": "add"|"subtract"|"intersect", "invert", "a": [x, y], "b": [x, y],
// "centre": [x, y], "rx", "ry", "angle", "feather", "strokes": [{"r", "feather", "flow", "density", "erase", "pts"}]}]}]. "pts": the points as
// SpektraLab packs them, x then y, uint16 little-endian, base64 with padding.
nlohmann::json masks_json(const std::vector<Mask>& masks);
// Every key required, at every level. std::runtime_error("masks...") for a missing or unknown key, a wrong type, an unknown kind or join,
// "pts" that is not base64 of whole points (or not as masks_json writes it), a mask's edit with points (P24-R2), or a list check_masks refuses.
std::vector<Mask> masks_from_json(const nlohmann::json& j);
// A record step's "masks" in its "d" (P24-R7, B2, B3): null when now == before (no key); [] when now is empty; else {"order": [mask id, ...],
// "m": {"<id>": changed}}, changed = the keys of a mask that differ from its key in before (a new mask: from Mask{}'s), "parts" as {"order":
// [part id, ...], "p": {"<id>": changed}} the same way, a part's "strokes" as {"add": [the new strokes]} when before's strokes begin its list,
// else the whole list. A mask or part with no changed key is not in "m" or "p".
nlohmann::json masks_step_json(const std::vector<Mask>& before, const std::vector<Mask>& now);
// The masks after a step: d (as masks_step_json writes it, or a whole list) over before. A mask or part not in "m" or "p", and the strokes "add"
// goes after, are before's: the same StrokeRef pointers. std::runtime_error("<where>: masks...") as masks_from_json, and for an id in "m" or
// "p" that is not in its "order".
std::vector<Mask> masks_step_from(const std::vector<Mask>& before, const nlohmann::json& d, const std::string& where);

// Every field under load_render_settings's key (the field names; the mists as mist_* and enlarger_mist_*).
nlohmann::json render_settings_json(const RenderSettings& s);
// load_render_settings's rules: keys = field names, missing keys keep their defaults (inside a curve object every key is
// required, P11-R5; likewise inside "edit", P12-R2), an unknown key, a value of the wrong type or a grain_seed that is not an integer 0..2^32-1 throws
// std::runtime_error("<where>: ...").
RenderSettings render_settings_from(const nlohmann::json& j, const std::string& where);

}  // namespace otaru
