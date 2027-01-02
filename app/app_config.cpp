#include "app/app_config.hpp"

#include <algorithm>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

#include <QStandardPaths>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/catalog.hpp"   // kRecentCatalogs
#include "app/export_presets.hpp"   // export_settings_json, export_settings_from_json
#include "app/save_file.hpp"
#include "app/view.hpp"   // kZoomLevels
#include "engine/paths.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kScopes[] = {"histogram", "waveform", "vectorscope"};   // in ScopeKind order
constexpr const char* kWaveModes[] = {"luma", "rgb", "parade"};   // in WaveMode order
constexpr const char* kWaveScales[] = {"10bit", "percent"};       // in WaveScale order
constexpr const char* kThemes[] = {"dark_gray", "light_gray"};    // in ThemeName order
constexpr const char* kSurrounds[] = {"black", "white", "dark_gray", "medium_gray", "light_gray"};   // Surround order
constexpr const char* kOverlays[] = {"off", "info1", "info2"};   // in InfoOverlay order
constexpr int kOldRightWidth = 360;   // the right card's default and narrowest before P9-R25

// The index of the string value of j's `key` in names; -1 when missing, not a string or unknown.
template <size_t N>
int choice(const nlohmann::json& j, const char* key, const char* const (&names)[N]) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return -1;
    for (size_t i = 0; i < N; ++i)
        if (*it == names[i]) return int(i);
    return -1;
}

constexpr const char* kGuides[] = {"off", "thirds", "golden_ratio", "golden_spiral", "diagonal", "harmonic", "grid", "centre"};
constexpr const char* kCropAspectNames[] = {"original", "as_shot", "1x1", "4x5", "5x7", "2x3", "16x9", "custom"};
constexpr const char* kGuideColourNames[] = {"white", "gray", "black", "red", "yellow", "cyan"};   // kGuideColours' order
static_assert(std::size(kGuides) == size_t(Guide::Centre) + 1 && std::size(kGuideColourNames) == std::size(kGuideColours));

// The index of the number j[key] in table (a value the menu offers, exactly); -1 when missing, not a number or not there.
template <class T, size_t N>
int pick(const nlohmann::json& j, const char* key, const T (&table)[N]) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return -1;
    for (size_t i = 0; i < N; ++i)
        if (it->get<double>() == double(table[i])) return int(i);
    return -1;
}
constexpr const char* kWmPositions[] = {"tl", "tr", "bl", "br", "bc"};   // in WmPos order
constexpr const char* kBrushUses[] = {"a", "b", "erase"};             // in BrushUse order
// j[key] as a number lo..hi; else `keep`.
double ranged(const nlohmann::json& j, const char* key, double lo, double hi, double keep) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return keep;
    const double v = it->get<double>();
    return v >= lo && v <= hi ? v : keep;
}
}  // namespace

fs::path app_config_path() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty()) throw std::runtime_error("the application data folder was not found");
    return fs::path(base.toStdWString()) / L"OTARU" / L"app.json";
}

AppConfig load_app_config(const fs::path& file) {
    AppConfig c;
    std::string why;
    const std::optional<std::string> text = read_file(file, why);
    if (!text) return c;
    const nlohmann::json j = nlohmann::json::parse(*text, nullptr, false);  // no exception: invalid -> discarded
    if (!j.is_object()) return c;
    if (const auto it = j.find("language"); it != j.end() && it->is_string() && *it == "ko") c.language = Lang::Ko;
    if (const auto it = j.find("window_geometry"); it != j.end() && it->is_string()) c.window_geometry = it->get<std::string>();
    if (const auto it = j.find("left_panel"); it != j.end() && it->is_boolean()) c.left_panel = it->get<bool>();
    if (const auto it = j.find("right_panel"); it != j.end() && it->is_boolean()) c.right_panel = it->get<bool>();
    if (const int i = choice(j, "scope", kScopes); i >= 0) c.scope = ScopeKind(i);
    if (const int i = choice(j, "waveform", kWaveModes); i >= 0) c.waveform = WaveMode(i);
    if (const int i = choice(j, "waveform_scale", kWaveScales); i >= 0) c.wave_scale = WaveScale(i);
    if (const int i = choice(j, "theme", kThemes); i >= 0) c.theme = theme::ThemeName(i);
    if (const int i = choice(j, "surround_dark_gray", kSurrounds); i >= 0) c.surround_dark_gray = theme::Surround(i);
    if (const int i = choice(j, "surround_light_gray", kSurrounds); i >= 0) c.surround_light_gray = theme::Surround(i);
    if (const auto it = j.find("click_zoom"); it != j.end() && it->is_number_integer()) c.click_zoom = zoom_level(it->get<int>()).value_or(1);
    if (const int i = choice(j, "info_overlay", kOverlays); i >= 0) c.info_overlay = InfoOverlay(i);
    // P9-R25 (the Figma spec's question 11, ruled): kOldRightWidth, the default before, is read as unset, so the card
    // opens at the new kRightPanelWidth. ponytail: by value, no version key; a card dragged to exactly 360 since also
    // opens at 318 next time. Add a key if that ever matters.
    if (const auto it = j.find("right_width"); it != j.end() && it->is_number_integer() &&
                                               *it >= theme::kRightPanelWidth && *it <= theme::kRightPanelMax &&
                                               *it != kOldRightWidth)
        c.right_width = it->get<int>();
    if (const auto it = j.find("scope_plot");
        it != j.end() && it->is_number_integer() && *it >= theme::kScopePlot && *it <= theme::kScopePlotMax)
        c.scope_plot = it->get<int>();
    if (const auto it = j.find("carry_settings"); it != j.end() && it->is_boolean()) c.carry_settings = it->get<bool>();
    if (const auto it = j.find("auto_exposure"); it != j.end() && it->is_boolean()) c.auto_exposure = it->get<bool>();
    if (const auto it = j.find("ai_control"); it != j.end() && it->is_boolean()) c.ai_control = it->get<bool>();
    if (const auto it = j.find("network_places"); it != j.end() && it->is_array())
        for (const nlohmann::json& e : *it)
            if (e.is_string() && e != "") c.network_places.push_back(widen(e.get<std::string>()));
    if (const auto it = j.find("ai_all_catalogs"); it != j.end() && it->is_boolean()) c.ai_all_catalogs = it->get<bool>();
    if (const auto it = j.find("ai_catalogs"); it != j.end() && it->is_array())
        for (const nlohmann::json& e : *it)
            if (e.is_string() && e != "") c.ai_catalogs.push_back(widen(e.get<std::string>()));
    if (const int i = choice(j, "guide", kGuides); i >= 0) c.guide = Guide(i);
    if (const auto it = j.find("guide_turn");
        it != j.end() && it->is_number_integer() && *it >= 0 && *it <= 7)
        c.guide_turn = it->get<int>();
    if (const int i = pick(j, "grid_cells", kGridCells); i >= 0) c.grid_cells = kGridCells[i];
    if (const auto it = j.find("aspect"); it != j.end() && it->is_number() && it->get<double>() == 0) c.aspect = 0;
    else if (const int i = pick(j, "aspect", kAspects); i >= 0) c.aspect = kAspects[i];
    if (const int i = pick(j, "aspect_opacity", kAspectOpacities); i >= 0) c.aspect_opacity = kAspectOpacities[i];
    if (const int i = choice(j, "guide_colour", kGuideColourNames); i >= 0) c.guide_colour = kGuideColours[i];
    if (const int i = pick(j, "guide_opacity", kGuideOpacities); i >= 0) c.guide_opacity = kGuideOpacities[i];
    if (const auto it = j.find("last_catalog"); it != j.end() && it->is_string())
        c.last_catalog = widen(it->get<std::string>());
    if (const auto it = j.find("recent_catalogs"); it != j.end() && it->is_array())
        for (const nlohmann::json& e : *it)
            if (e.is_string() && e != "" && c.recent_catalogs.size() < kRecentCatalogs)
                c.recent_catalogs.push_back(widen(e.get<std::string>()));
    if (const auto it = j.find("filmstrip"); it != j.end() && it->is_boolean()) c.filmstrip = it->get<bool>();
    if (const auto it = j.find("copy_sections"); it != j.end() && it->is_array()) {
        std::vector<std::string> ids;
        for (const nlohmann::json& e : *it)
            if (e.is_string()) ids.push_back(e.get<std::string>());
        if (it->empty()) c.copy_mask = 0;   // saved as [] (nothing checked): loaded as nothing, not the look bundle
        else if (const CopyMask m = mask_of(ids)) c.copy_mask = m;   // no known id: the look bundle
    }
    if (const auto it = j.find("grid_cell");
        it != j.end() && it->is_number_integer() && *it >= theme::kGridCellMin && *it <= theme::kGridCellMax)
        c.grid_cell = it->get<int>();
    if (const auto it = j.find("grid_masonry"); it != j.end() && it->is_boolean()) c.grid_masonry = it->get<bool>();
    if (const int i = choice(j, "crop_aspect", kCropAspectNames); i >= 0) c.crop_aspect = AspectPreset(i);
    if (const auto it = j.find("crop_lock"); it != j.end() && it->is_boolean()) c.crop_lock = it->get<bool>();
    if (const auto it = j.find("mask_overlay"); it != j.end() && it->is_boolean()) c.mask_overlay = it->get<bool>();
    if (const auto it = j.find("brush_sets"); it != j.end() && it->is_object()) {   // plan 24 task 11: each key on its own, numbers held to their ranges
        for (size_t i = 0; i < std::size(kBrushUses); ++i) {
            const auto s = it->find(kBrushUses[i]);
            if (s == it->end() || !s->is_object()) continue;
            BrushSet& b = c.brush_sets.sets[i];
            const std::pair<const char*, double*> keys[] = {{"size", &b.size}, {"feather", &b.feather}, {"flow", &b.flow}, {"density", &b.density}};
            for (const auto& [key, into] : keys)
                if (const auto v = s->find(key); v != s->end() && v->is_number()) *into = v->get<double>();
            b = b.clamped();
        }
        if (const int i = choice(*it, "use", kBrushUses); i >= 0) c.brush_sets.use = BrushUse(i);
    }
    if (const auto it = j.find("import"); it != j.end() && it->is_object()) {   // plan 27 task 2 (R12): each key on its own
        ImportOptions& m = c.import;
        if (const auto v = it->find("mode"); v != it->end() && v->is_string() && (*v == "copy" || *v == "add"))
            m.mode = *v == "add" ? ImportMode::Add : ImportMode::Copy;
        if (const auto v = it->find("source"); v != it->end() && v->is_string()) m.source = widen(v->get<std::string>());
        if (const auto v = it->find("subfolders"); v != it->end() && v->is_boolean()) m.subfolders = v->get<bool>();
        if (const auto v = it->find("dest"); v != it->end() && v->is_string()) m.dest = widen(v->get<std::string>());
        if (const auto v = it->find("organize"); v != it->end() && v->is_string() && (*v == "date" || *v == "folder"))
            m.organize = *v == "folder" ? Organize::OneFolder : Organize::ByDate;
    }
    if (const auto it = j.find("crop_custom"); it != j.end() && it->is_object()) {
        const auto num = [&](const char* k, double& into) {
            const auto v = it->find(k);
            if (v != it->end() && v->is_number() && v->get<double>() >= 0.01 && v->get<double>() <= 100) into = v->get<double>();
        };
        num("w", c.crop_custom_w);
        num("h", c.crop_custom_h);
    }
    if (const auto it = j.find("lut_size"); it != j.end() && it->is_number_integer() && (*it == 17 || *it == 33 || *it == 65))
        c.lut_size = it->get<int>();
    const auto lut_space = [&](const char* key, bool output, LutSpace& into) {
        const auto it = j.find(key);
        if (it == j.end() || !it->is_string()) return;
        try {
            const LutSpace v = lut_space_from(it->get<std::string>());
            if (!output || v != LutSpace::DwgIntermediate) into = v;   // the log space is an input only
        } catch (const std::invalid_argument&) {   // another name: the default
        }
    };
    lut_space("lut_input_space", false, c.lut_input);
    lut_space("lut_output_space", true, c.lut_output);
    // plan 30 task 1 (R13): "export" holds the export dialog's settings. Without it (a file from before) the six keys it replaced are read, each as it was,
    // through the same reader: they are handed over as the object's keys.
    if (const auto it = j.find("export"); it != j.end() && it->is_object()) {
        c.export_settings = export_settings_from_json(it->dump());
        // plan 31 task 7: beside the preset settings' keys, so that export_settings_json (a preset's too) never holds it
        if (const auto b = it->find("background"); b != it->end() && b->is_boolean()) c.export_settings.background = b->get<bool>();
    } else {
        nlohmann::json old = nlohmann::json::object();
        const std::pair<const char*, const char*> moved[] = {{"export_template", "template"},
                                                              {"export_color_space", "color_space"},
                                                              {"export_resize", "resize"},
                                                              {"export_keep_grain_size", "keep_grain"},
                                                              {"export_default_path", "default_path"},
                                                              {"export_open_folder", "open_after"}};
        for (const auto& [from, to] : moved)
            if (const auto v = j.find(from); v != j.end()) old[to] = *v;
        c.export_settings = export_settings_from_json(old.dump());
    }
    if (const auto it = j.find("confirm_remove_from_catalog"); it != j.end() && it->is_boolean()) c.confirm_remove_from_catalog = it->get<bool>();
    if (const auto it = j.find("presets_height"); it != j.end() && it->is_number_integer() && *it >= 1 && *it <= 100000) c.presets_height = it->get<int>();
    if (const auto it = j.find("standard_limit_gib"); it != j.end() && it->is_number_integer())
        c.standard_limit_gib = int(std::clamp<double>(it->get<double>(), AppConfig::kStandardLimitMinGib, AppConfig::kStandardLimitMaxGib));
    if (const auto it = j.find("last_photos"); it != j.end() && it->is_object())
        for (const auto& [catalog, e] : it->items()) {
            const auto path = e.is_object() ? e.find("path") : e.end();
            if (!e.is_object() || path == e.end() || !path->is_string() || *path == "") continue;
            const auto copy = e.find("copy");
            if (copy != e.end() && !(copy->is_number_integer() && *copy >= 0)) continue;
            c.last_photos[catalog] = {widen(path->get<std::string>()), copy == e.end() ? 0u : copy->get<uint32_t>()};
        }
    if (const auto it = j.find("export_watermark"); it != j.end() && it->is_object()) {
        const nlohmann::json& m = *it;
        ExportWatermark& e = c.export_watermark;
        if (const auto v = m.find("image"); v != m.end() && v->is_string()) e.image = widen(v->get<std::string>());
        if (const int i = choice(m, "pos", kWmPositions); i >= 0) e.pos = WmPos(i);
        e.x = ranged(m, "x", 0, 1, e.x), e.y = ranged(m, "y", 0, 1, e.y);
        e.size = ranged(m, "size", 0, kWatermarkSizeMax, e.size);
        if (const auto v = m.find("opacity"); v != m.end() && v->is_number_integer() && *v >= 0 && *v <= 100) e.opacity = v->get<int>();
        if (const auto v = m.find("on"); v != m.end() && v->is_boolean()) e.on = v->get<bool>();
    }
    return c;
}

std::string last_photo_key(const fs::path& catalog) { return narrow(catalog.wstring()); }

std::vector<fs::path> opened_catalogs(const AppConfig& c) {
    std::vector<fs::path> dirs{c.last_catalog}, out;
    dirs.insert(dirs.end(), c.recent_catalogs.begin(), c.recent_catalogs.end());
    for (const auto& [dir, photo] : c.last_photos) dirs.push_back(widen(dir));   // last_photo_key's text
    dirs.insert(dirs.end(), c.ai_catalogs.begin(), c.ai_catalogs.end());
    std::set<std::wstring> seen;
    for (const fs::path& d : dirs)
        if (!d.empty() && d.is_absolute() && !network_path(d))
            if (fs::path dir = normal_path(d); seen.insert(fold_case(dir.wstring())).second) out.push_back(std::move(dir));
    return out;
}

bool ai_may_see(const AppConfig& c, const fs::path& catalog) {
    const auto key = [](const fs::path& p) { return fold_case(normal_path(p).wstring()); };
    return c.ai_all_catalogs || std::any_of(c.ai_catalogs.begin(), c.ai_catalogs.end(), [&](const fs::path& p) { return !network_path(p) && key(p) == key(catalog); });
}

void save_app_config(const fs::path& file, const AppConfig& c) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) throw std::runtime_error("cannot create " + utf8_of(file.parent_path().native()) + ": " + ec.message());
    nlohmann::json j;
    j["language"] = c.language == Lang::Ko ? "ko" : "en";
    j["window_geometry"] = c.window_geometry;
    j["left_panel"] = c.left_panel;
    j["right_panel"] = c.right_panel;
    j["scope"] = kScopes[size_t(c.scope)];
    j["waveform"] = kWaveModes[size_t(c.waveform)];
    j["waveform_scale"] = kWaveScales[size_t(c.wave_scale)];
    j["theme"] = kThemes[size_t(c.theme)];
    j["surround_dark_gray"] = kSurrounds[size_t(c.surround_dark_gray)];
    j["surround_light_gray"] = kSurrounds[size_t(c.surround_light_gray)];
    j["click_zoom"] = zoom_percent(c.click_zoom);
    j["info_overlay"] = kOverlays[size_t(c.info_overlay)];
    j["right_width"] = c.right_width;
    j["scope_plot"] = c.scope_plot;
    j["carry_settings"] = c.carry_settings;
    j["auto_exposure"] = c.auto_exposure;
    j["ai_control"] = c.ai_control;
    j["network_places"] = nlohmann::json::array();
    for (const std::wstring& p : c.network_places) j["network_places"].push_back(narrow(p));
    j["ai_all_catalogs"] = c.ai_all_catalogs;
    j["ai_catalogs"] = nlohmann::json::array();
    for (const fs::path& p : c.ai_catalogs) j["ai_catalogs"].push_back(narrow(p.wstring()));
    j["guide"] = kGuides[size_t(c.guide)];
    j["guide_turn"] = c.guide_turn;
    j["grid_cells"] = c.grid_cells;
    j["aspect"] = c.aspect;
    j["aspect_opacity"] = c.aspect_opacity;
    const auto* colour = std::find(std::begin(kGuideColours), std::end(kGuideColours), c.guide_colour);
    j["guide_colour"] = kGuideColourNames[colour == std::end(kGuideColours) ? 0 : colour - std::begin(kGuideColours)];
    j["guide_opacity"] = c.guide_opacity;
    j["last_catalog"] = narrow(c.last_catalog.wstring());
    j["recent_catalogs"] = nlohmann::json::array();
    for (const fs::path& p : c.recent_catalogs) j["recent_catalogs"].push_back(narrow(p.wstring()));
    j["filmstrip"] = c.filmstrip;
    j["copy_sections"] = ids_of(c.copy_mask);
    j["grid_cell"] = c.grid_cell;
    j["grid_masonry"] = c.grid_masonry;
    j["crop_aspect"] = kCropAspectNames[size_t(c.crop_aspect)];
    j["crop_lock"] = c.crop_lock;
    j["mask_overlay"] = c.mask_overlay;
    j["brush_sets"] = {{"use", kBrushUses[size_t(c.brush_sets.use)]}};
    for (size_t i = 0; i < std::size(kBrushUses); ++i) {
        const BrushSet& b = c.brush_sets.sets[i];
        j["brush_sets"][kBrushUses[i]] = {{"size", b.size}, {"feather", b.feather}, {"flow", b.flow}, {"density", b.density}};
    }
    j["import"] = {{"mode", c.import.mode == ImportMode::Add ? "add" : "copy"},
                   {"source", narrow(c.import.source.wstring())},
                   {"subfolders", c.import.subfolders},
                   {"dest", narrow(c.import.dest.wstring())},
                   {"organize", c.import.organize == Organize::OneFolder ? "folder" : "date"}};
    j["crop_custom"] = {{"w", c.crop_custom_w}, {"h", c.crop_custom_h}};
    j["lut_size"] = c.lut_size;
    j["lut_input_space"] = lut_space_name(c.lut_input);
    j["lut_output_space"] = lut_space_name(c.lut_output);
    j["export"] = nlohmann::json::parse(export_settings_json(c.export_settings));
    j["export"]["background"] = c.export_settings.background;
    j["export_watermark"] = {{"image", narrow(c.export_watermark.image.wstring())},
                             {"pos", kWmPositions[size_t(c.export_watermark.pos)]},
                             {"x", c.export_watermark.x},
                             {"y", c.export_watermark.y},
                             {"size", c.export_watermark.size},
                             {"opacity", c.export_watermark.opacity},
                             {"on", c.export_watermark.on}};
    j["confirm_remove_from_catalog"] = c.confirm_remove_from_catalog;
    j["presets_height"] = c.presets_height;
    j["standard_limit_gib"] = c.standard_limit_gib;
    j["last_photos"] = nlohmann::json::object();
    for (const auto& [catalog, p] : c.last_photos) j["last_photos"][catalog] = {{"path", narrow(p.path.wstring())}, {"copy", p.copy}};
    const std::string text = j.dump() + "\n";
    if (const Saved s = save_file(file, text); !s.ok())
        throw std::runtime_error((s.failed == Saved::Failed::Commit ? "cannot commit " : "cannot write ") + utf8_of(file.native()));
}

}  // namespace otaru::app
