#include "app/setting_changes.hpp"

#include <algorithm>
#include <format>
#include <span>
#include <utility>

#include "engine/camera_filter.hpp"   // kCameraFilters

namespace otaru::app {

using Json = nlohmann::json;

namespace {

constexpr const char* kAsShot = "as shot";

bool is_profile(const Control& c) { return c.id == "film" || c.id == "print"; }
bool is_wb(const Control& c) { return c.id == "wb_temperature_k" || c.id == "wb_tint" || c.id == "wb_temp_rel" || c.id == "wb_tint_rel"; }

// The names of a choice, in the order of its value; empty for film, print and film_format_mm.
std::span<const std::string_view> names_of(const Control& c) {
    if (c.id == "camera_filter") return kCameraFilters;
    if (c.id == "mist_family") return kMistFamilies;
    if (c.id == "leak_kind") return kLeakKinds;
    if (c.id == "stamp_format") return kStampFormats;
    if (c.id == "stamp_camera") return kStampCameras;
    if (c.id == "stamp_corner") return kStampCorners;
    if (c.id == "border_style") return kBorderStyles;
    return {};
}

template <class List>
std::string joined(const List& list) {
    std::string s;
    for (const auto& v : list) s += std::format("{}{}", s.empty() ? "" : ", ", v);
    return s;
}

const ProfileChoice* profile_of(const Control& c, const std::string& stock, const ProfileChoices& p) {
    static const ProfileChoice none;   // P-N1: film None
    if (c.id == "film" && stock == "none") return &none;
    const std::vector<ProfileChoice>& list = c.id == "film" ? p.films : p.prints;
    const auto it = std::ranges::find(list, stock, &ProfileChoice::stock);
    return it == list.end() ? nullptr : &*it;
}

// The number set_value takes for a change of c (not film or print); else why it is refused.
std::pair<double, std::string> number_of(const Control& c, const SettingChange& change) {
    const double* number = std::get_if<double>(&change.value);
    if (c.type == ControlType::Toggle) {
        const bool* on = std::get_if<bool>(&change.value);
        return on ? std::pair(*on ? 1.0 : 0.0, std::string()) : std::pair(0.0, std::string("must be true or false"));
    }
    if (c.type == ControlType::Slider) {
        if (!number) return {0, "must be a number"};
        if (!(*number >= c.min && *number <= c.max)) return {0, std::format("allowed {:g} to {:g}", c.min, c.max)};   // a NaN too
        return {*number, {}};
    }
    if (c.id == "film_format_mm") {
        if (number && std::ranges::find(kFilmFormats, *number) != std::end(kFilmFormats)) return {*number, {}};
        return {0, "allowed " + joined(kFilmFormats)};
    }
    const std::span<const std::string_view> names = names_of(c);
    const std::string* name = std::get_if<std::string>(&change.value);
    const auto it = name ? std::ranges::find(names, *name) : names.end();
    if (it == names.end()) return {0, "allowed " + joined(names)};
    return {double(it - names.begin()), {}};
}

}  // namespace

bool may_change(const Control& c) {
    if (c.type != ControlType::Slider && c.type != ControlType::Toggle && c.type != ControlType::Choice) return false;
    return !c.id.starts_with("crop_") && !c.id.starts_with("transform_") && !c.id.starts_with("guide_");
}

std::vector<SettingChange> setting_changes(const Json& object) {
    std::vector<SettingChange> changes;
    for (const auto& [id, v] : object.items()) {
        SettingChange c{id, std::string()};
        if (v.is_number()) c.value = v.get<double>();
        else if (v.is_boolean()) c.value = v.get<bool>();
        else if (v.is_string()) c.value = v.get<std::string>();
        changes.push_back(std::move(c));
    }
    return changes;
}

ChangedSettings change_settings(const RenderSettings& from, const std::vector<SettingChange>& changes, Vec2 as_shot_xy, const ProfileChoices& profiles) {
    ChangedSettings out{from, {}, false};
    if (changes.size() > kMaxChanges) {
        out.problems.push_back(std::format("at most {} changes at a time", kMaxChanges));
        return out;
    }
    const ProfileChoice *film = nullptr, *paper = nullptr;
    std::vector<std::pair<const Control*, double>> values;
    for (const SettingChange& change : changes) {
        const auto refuse = [&](const std::string& why) { out.problems.push_back(change.id.substr(0, 60) + ": " + why); };
        const Control* c = nullptr;
        for (const Section& section : panel_sections())   // not find_control: it also knows rows of no section
            for (const Control& row : section.controls)
                if (row.id == change.id) c = &row;
        if (!c) {
            refuse("no such setting; see list_settings");
        } else if (!may_change(*c)) {
            refuse("cannot be changed here; see list_settings");
        } else if (is_profile(*c)) {
            const std::string* stock = std::get_if<std::string>(&change.value);
            const ProfileChoice* p = stock ? profile_of(*c, *stock, profiles) : nullptr;
            if (!p) refuse(c->id == "film" ? "no such film; see list_settings" : "no such paper; see list_settings");
            (c->id == "film" ? film : paper) = p;
        } else if (auto [v, why] = number_of(*c, change); why.empty()) {
            values.emplace_back(c, v);
        } else {
            refuse(why);
        }
    }
    if (!out.problems.empty()) return out;

    RenderSettings& s = out.settings;
    if (film) s = film_pick(s, *film, profiles);
    if (paper) s = paper_pick(s, *paper, profiles);
    for (int pass = 0; pass < 2; ++pass)   // twice: a defringe hue end is held back by the other end's old value the first time
        for (const auto& [c, v] : values) {
            if (c->id == "scan_film") s = scan_pick(s, v != 0, profiles);   // the Paper Invert with it, as the panel's switch
            else set_value(s, c->id, v, as_shot_xy);
            if (c->id == "exposure_ev") out.exposure = true;
        }
    return out;
}

Json settings_json(const RenderSettings& s, std::optional<Vec2> as_shot_xy) {
    Json out = Json::object();
    for (const Section& section : panel_sections())
        for (const Control& c : section.controls) {
            if (!may_change(c)) continue;
            Json& value = out[std::string(c.id)];
            if (is_profile(c)) {
                const std::string& stock = c.id == "film" ? s.film : s.print;
                value = stock.empty() ? "none" : stock;
                continue;
            }
            if (is_wb(c) && !as_shot_xy) {
                if (!s.wb_custom) {
                    value = kAsShot;
                    continue;
                }
                if (c.id.ends_with("_rel")) {
                    out.erase(std::string(c.id));
                    continue;
                }
            }
            const double v = get_value(s, c.id, as_shot_xy.value_or(Vec2{}));
            if (c.type == ControlType::Toggle) value = v != 0;
            else if (const auto names = names_of(c); !names.empty()) value = std::string(names[size_t(v)]);
            else value = v;
        }
    return out;
}

Json setting_list_json(const ProfileChoices& profiles) {
    const auto english = [](Str id) { return narrow(tr(id, Lang::En)); };
    const Json defaults = settings_json(app_default_settings(), std::nullopt);
    Json sections = Json::array();
    for (const Section& section : panel_sections()) {
        Json settings = Json::array();
        for (const Control& c : section.controls) {
            if (!may_change(c)) continue;
            const std::string id(c.id);
            Json row = {{"id", id}, {"name", english(c.label)}, {"default", defaults.at(id)}};
            if (c.type == ControlType::Slider) {
                row["type"] = "number";
                row["min"] = c.min;
                row["max"] = c.max;
                row["step"] = c.step;
                if (c.unit && c.shown == 1) {   // the border width is a ratio that the panel shows in percent
                    const std::string unit = english(*c.unit);   // " EV": as it follows a number
                    row["unit"] = unit.substr(unit.find_first_not_of(' '));
                }
            } else if (c.type == ControlType::Toggle) {
                row["type"] = "boolean";
            } else {
                row["type"] = "choice";
                Json& choices = row["choices"] = Json::array();
                if (c.id == "film") choices.push_back({{"id", "none"}, {"name", english(Str::FilmNone)}});
                if (is_profile(c))
                    for (const ProfileChoice& p : c.id == "film" ? profiles.films : profiles.prints)
                        choices.push_back({{"id", p.stock}, {"name", narrow(stock_name({p}, p.stock))}});
                else if (c.id == "film_format_mm")
                    for (const double mm : kFilmFormats) choices.push_back(mm);
                else
                    for (const std::string_view name : names_of(c)) choices.push_back(std::string(name));
            }
            settings.push_back(std::move(row));
        }
        if (!settings.empty()) sections.push_back({{"section", english(section.title)}, {"settings", std::move(settings)}});
    }
    return sections;
}

}  // namespace otaru::app
