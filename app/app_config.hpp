#pragma once
// The app's own saved choices (plan 6 task 12, P6-R15; plan 7 P7-R7, P7-R15; P8-R15): %LOCALAPPDATA%\OTARU\app.json,
// {"language":"en"|"ko","window_geometry":"<base64>","left_panel":bool,"right_panel":bool,
//  "scope":"histogram"|"waveform","waveform":"luma"|"rgb"|"parade","waveform_scale":"10bit"|"percent",
//  "theme":"dark_gray"|"light_gray",
//  "surround_dark_gray":<surround>,"surround_light_gray":<surround>,"click_zoom":<a percent of kZoomLevels>,
//  "info_overlay":"off"|"info1"|"info2","right_width":318..720,"scope_plot":81..324,"export":{...},
//  "carry_settings":bool,"last_catalog":"<path>","recent_catalogs":["<path>",...],"filmstrip":bool,
//  "auto_exposure":bool, and the seven overlay
//  keys below}, a surround being
//  "black"|"white"|"dark_gray"|"medium_gray"|"light_gray". P9-R26: the recent folders live in the open catalog; an old
//  file's "recent_folders" is neither read nor written back.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "app/crop_tool.hpp"
#include "app/export_ui.hpp"
#include "app/guides.hpp"
#include "app/import_copy.hpp"   // ImportOptions
#include "app/library.hpp"   // LastPhoto
#include "app/mask_tool.hpp"   // BrushSets
#include "app/info.hpp"
#include "app/scopes.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/copy_settings.hpp"   // after the vulkan.h chain above: strings.hpp must come after windows.h (its ReplaceText vs the macro)

namespace otaru::app {

// The key of a catalog in AppConfig::last_photos: its folder path as JSON UTF-8.
std::string last_photo_key(const std::filesystem::path& catalog);

struct AppConfig {
    Lang language = Lang::En;
    std::string window_geometry;   // QWidget::saveGeometry() as base64; empty: first run (maximised, P7-R15)
    bool left_panel = true, right_panel = true;
    ScopeKind scope = ScopeKind::Histogram;   // the scopes card (P8-R15)
    WaveMode waveform = WaveMode::Rgb;
    WaveScale wave_scale = WaveScale::TenBit;   // P8-R23
    theme::ThemeName theme = theme::ThemeName::DarkGray;   // P8-R17
    // P8-R19: each theme's canvas surround, first its own name's grey
    theme::Surround surround_dark_gray = theme::default_surround(theme::ThemeName::DarkGray),
                    surround_light_gray = theme::default_surround(theme::ThemeName::LightGray);
    double click_zoom = 1;   // P8-R28, spec item 154: the zoom a click on the fitted photo goes to, one of kZoomLevels; JSON its percent
    InfoOverlay info_overlay = InfoOverlay::Off;   // P8-R29: the I overlay
    // P8-R30: the right card's width (kRightPanelWidth .. kRightPanelMax) and the scopes card's plot (kScopePlot ..
    // kScopePlotMax), dragged
    int right_width = theme::kRightPanelWidth, scope_plot = theme::kScopePlot;
    bool carry_settings = false;   // P8-R35: Settings › Carry Settings to Next Photo; off at first (owner 2026-11-26, spec 6.70 3)
    // P9-R26: the catalog open at the last close (or open), empty for none (the default catalog then); and File › Open
    // Recent Catalog, newest first. JSON UTF-8 strings: a last_catalog that is not one is none; the first
    // kRecentCatalogs non-empty strings of recent_catalogs are read (others left out).
    std::filesystem::path last_catalog;
    std::vector<std::filesystem::path> recent_catalogs;
    bool filmstrip = true;   // P9-R14: the film strip shown (F6, Shift+Tab), kept at the close
    bool auto_exposure = false;   // P11-R7: Settings › Auto Exposure; saved when chosen
    // P11-R14 (plan 11 task 10): the viewer overlays, each saved when chosen: "guide" (off, thirds, golden_ratio,
    // golden_spiral, diagonal, harmonic, grid, centre), "guide_turn" 0..7, "grid_cells" (kGridCells), "aspect" (0 off, else
    // one of kAspects), "aspect_opacity" (kAspectOpacities), "guide_colour" (white, gray, black, red, yellow, cyan; kGuideColours'
    // order, held here as 0xRRGGBB), "guide_opacity" (kGuideOpacities). A value that is not offered, or of another type, is
    // the one below. The clipping cover and the before / after split are not saved (P11-R15, P11-R16).
    Guide guide = Guide::Off;
    int guide_turn = 0, grid_cells = kGridCells[0];
    double aspect = 0, aspect_opacity = kAspectOpacities[1];
    unsigned guide_colour = kGuideColours[0];
    double guide_opacity = kGuideOpacities[1];
    // P14-R2: the groups checked in the Copy Settings window, saved when Copy is pressed. JSON "copy_sections": group ids; missing,
    // not an array or no known id (an empty array too): the look bundle; unknown ids are left out.
    CopyMask copy_mask = look_mask();
    // plan 14c task 6 (P14c-R13): the grid's cell size, saved when the slider is let go. JSON "grid_cell": a whole number in kGridCellMin ..
    // kGridCellMax; anything else is kGridCell.
    int grid_cell = theme::kGridCell;
    bool grid_masonry = false;   // owner 2026-12-29: the masonry grid in place of the square cells. JSON "grid_masonry"
    // plan 15 task 3 (P15-R3, P15-R12): the LUT window's last choices, saved when Export is pressed. JSON "lut_size" 17 | 33 | 65,
    // "lut_input_space" and "lut_output_space" a lut_space_name (the output not dwg_intermediate); anything else is the default.
    int lut_size = 33;
    LutSpace lut_input = LutSpace::Srgb, lut_output = LutSpace::Srgb;
    // plan 30 task 1 (R13): the export dialog's settings, saved when Export is pressed: the file name template (P8-R34), the colour space (P10-R23), Resize to
    // Fit (plan 15b task 2), Keep grain size (owner 2026-12-04), Default path and "open the folder" (plan 29 task 3), and the rest of ExportSettings. JSON
    // "export": export_settings_json's object (app/export_presets.hpp), each key on its own, a missing, ill-typed or out-of-range key is its first value.
    // Without an "export" object the six keys of before are read instead ("export_template", "export_color_space", "export_resize",
    // "export_keep_grain_size", "export_default_path", "export_open_folder"; each as it was); they are never written.
    ExportSettings export_settings;
    // plan 15c task 5 (P15c-R6): the Crop & Rotate section's view settings, saved when chosen (not photo settings, no undo step). JSON "crop_aspect"
    // (kCropAspectNames: original, as_shot, 1x1, 4x5, 5x7, 2x3, 16x9, custom), "crop_lock" (bool, on at first), "crop_custom" {"w","h"} numbers
    // 0.01..100; anything else is the default (original, on, 3 : 2).
    AspectPreset crop_aspect = AspectPreset::Original;
    bool crop_lock = true;
    double crop_custom_w = 3, crop_custom_h = 2;
    // plan 16b task 3 (P16b-R14..R18): the watermark, saved when Export is pressed. JSON "export_watermark": {"image":"<path>",
    // "pos":"tl"|"tr"|"bl"|"br"|"bc","x": 0..1,"y": 0..1,"size": 0..10,"opacity": a whole number 0..100}; same rules per key.
    ExportWatermark export_watermark;
    // plan 16b task 4d (P16b-R24, owner "마지막에 보던 사진으로 열리길"): each catalog's last viewed photo, so a start opens it. JSON "last_photos":
    // {"<catalog path>": {"path":"<file>","copy": a whole number >= 0}}; an entry that is not an object, has no non-empty string path or has a
    // copy that is not a whole number >= 0 is left out (a missing copy is 0).
    std::map<std::string, LastPhoto> last_photos;    friend bool operator==(const AppConfig&, const AppConfig&) = default;
    // owner 2026-12-14: Remove from Catalog asks first; its box's "Don't show again", saved when OK is pressed. JSON "confirm_remove_from_catalog" (bool; anything else: true).
    bool confirm_remove_from_catalog = true;
    // owner 2026-12-14: the height of the left panel's Presets rows, set by dragging the line under them, saved when the drag ends. JSON "presets_height"
    // (a whole number >= 1, logical px; 0, absent, negative or anything else: 0 = automatic, as many rows as there are up to five).
    int presets_height = 0;
    // plan 22c task 2 (R3, R4): Settings › Saved previews limit, in GiB, set when the slider is let go. JSON "standard_limit_gib": a whole number, held to
    // kStandardLimitMinGib .. kStandardLimitMaxGib (0 is 1, 99 is 20); anything else is 10.
    static constexpr int kStandardLimitMinGib = 1, kStandardLimitMaxGib = 20;
    int standard_limit_gib = 10;
    // plan 24 task 8 (P24-R13): Show Overlay / O in Masking mode, the red overlay kept on. JSON "mask_overlay" (bool; anything else: false).
    bool mask_overlay = false;
    // plan 24 task 11 (P24-R12): the brush's three sets and the chip in use, saved when changed (not photo settings, no step). JSON "brush_sets":
    // {"a"|"b"|"erase": {"size","feather","flow","density"}, "use": "a"|"b"|"erase"}; each key on its own: a number out of range is held to it
    // (BrushSet::clamped), anything else keeps the default.
    BrushSets brush_sets;
    // plan 27 task 2 (R12): the Import window's last choices, saved when an import run ends (MainWindow::finish_import; also a stopped or cancelled one). JSON "import": {"mode":"copy"|"add","source":"<folder>",
    // "subfolders":bool,"dest":"<folder>","organize":"date"|"folder"}; each key on its own, a wrong value is that key's default (copy, empty, true, empty, folder).
    ImportOptions import;
    bool ai_control = false;   // plan 33 (R14): Settings › Allow AI Control, "ai_control"; saved when chosen
    // The network locations (network_place) of the photos in the catalogs opened on this PC: a catalog that names another one is opened only after
    // a yes, for a look at a \\server path can send the Windows sign-in there. JSON "network_places":["\\\\server\\share",...]; never kept in a catalog.
    std::vector<std::wstring> network_places;
    // Which catalogs otaru-mcp may show to an AI program (owner 2027-01-01): Settings › Catalogs AI Can See, saved when chosen; otaru-mcp reads it at every
    // call. Every catalog, those opened later too; or the chosen ones: none at first. JSON "ai_all_catalogs", "ai_catalogs":["<path>",...], both kept.
    bool ai_all_catalogs = false;
    std::vector<std::filesystem::path> ai_catalogs;
};

// The catalogs opened on this PC, as c names them: the last one, the recent ones, those with a last photo and the ones an AI program may see; each once,
// as normal_path gives it. A network folder is left out before any look at it.
std::vector<std::filesystem::path> opened_catalogs(const AppConfig& c);
bool ai_may_see(const AppConfig& c, const std::filesystem::path& catalog);   // upper and lower case are the same

// QStandardPaths::GenericDataLocation \ OTARU \ app.json. Throws std::runtime_error when that folder is unknown.
std::filesystem::path app_config_path();
// A missing, unreadable or invalid file (or one that is not an object) gives the defaults; each key on its own: a
// missing or ill-typed key (or an unknown language, scope, waveform mode or scale, theme, surround or info overlay; a
// click_zoom that is no level of kZoomLevels; a right_width or scope_plot that is not a whole number in its range;
// recent_catalogs that is not an array; an "export" key that is wrong) keeps its default. P9-R25: a right_width of 360 (the old default) too.
AppConfig load_app_config(const std::filesystem::path& file);
// Creates the folder; QSaveFile writes a temp file and renames it over `file` (atomic). Throws std::runtime_error.
void save_app_config(const std::filesystem::path& file, const AppConfig& c);

}  // namespace otaru::app
