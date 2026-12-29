#pragma once
// The panel's settings by name, for an AI program (plan 33: otaru-mcp lists and reads them, the app changes them): which ones it may change, the
// changes checked as a whole and made as the panel makes them, and the lists as JSON. Pure: no window, no file.
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"

namespace otaru::app {

inline constexpr size_t kMaxChanges = 64;   // R9

// A slider's number, a switch's bool, a choice's name (list_settings); film_format_mm is a choice of numbers.
struct SettingChange {
    std::string id;
    std::variant<double, bool, std::string> value;
};
std::vector<SettingChange> setting_changes(const nlohmann::json& object);   // {id: value, ...}; null, a list or an object: a text that no setting takes
struct ChangedSettings {
    RenderSettings settings;             // the settings after every change; the given ones when problems is not empty
    std::vector<std::string> problems;   // one English line for each change that is refused (R9)
    bool exposure = false;               // exposure_ev was among them (R17): the caller turns the photo's auto exposure off (photo_auto_after)
};

// R8: the sliders, switches and choices of panel_sections() without the crop's, the transform's and the guides'.
bool may_change(const Control& c);
// All or nothing (R9). The range is the slider's, c.min..c.max: the open range of the DIR rows' value boxes (box_max) is for a hand that types it.
// The film first, then the paper (each puts other values back), then the rest in the order given; as in the panel, a defringe hue end stops short of
// the other end.
ChangedSettings change_settings(const RenderSettings& from, const std::vector<SettingChange>& changes, Vec2 as_shot_xy, const ProfileChoices& profiles);
// The may_change controls' values by id. White balance as shot: its numbers with as_shot_xy, else "as shot"; the two relative rows (picture files) need
// as_shot_xy and are left out without it when the white balance is not as shot. No film: "none".
nlohmann::json settings_json(const RenderSettings& s, std::optional<Vec2> as_shot_xy);
// [{"section", "settings": [{"id", "name", "type": "number"|"boolean"|"choice", "min", "max", "step", "unit", "default", "choices"}]}], the names in
// English whatever the app's language; the choices of film and print as {"id", "name"}.
nlohmann::json setting_list_json(const ProfileChoices& profiles);

}  // namespace otaru::app
