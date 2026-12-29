#pragma once
// The adjustment panel's controls (plan 6 task 9, P6-R13; plan 7 task 5): the table in spec 12.2 order, the slider
// mapping and the value of a control in RenderSettings. Pure: no window; Panel and SliderRow (Qt) build on these.
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/strings.hpp"
#include "engine/colormath.hpp"
#include "engine/profile.hpp"
#include "engine/settings.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

enum class ControlType { Slider, Toggle, Choice, Buttons, Curve, Wheels };   // Curve: the curve editor (P11-R6), a CurveSet; Wheels: one colour wheel (P12-R10), a GradeWheel
enum class Scale { Linear, Mired };   // Mired: the slider moves linearly in 1e6 / value (colour temperature)

struct Control {
    std::string_view id;       // the settings field name (mist_* as in the settings JSON); "wb_preset" for the buttons
    Str label;                 // shown through tr(): the language can change while the panel is open
    ControlType type;
    double min = 0, max = 1, step = 0.01, def = 0;   // def = RenderSettings{}'s value
    Scale scale = Scale::Linear;
    std::optional<Str> unit = std::nullopt;   // after the number in the readout (P8-R6: not in the name); nullopt: no unit
    // P11-R23 (upstream's open ranges): the value box takes up to this (1,000,000) while the track draws min..max only,
    // a value past max sitting at the track's end; 0: max.
    double box_max = 0;
    bool advanced = false;   // in the "DIR advanced" fold after the section's other rows, folded at first (P11-R23)
    double shown = 1;        // the readout and the typed number are the value times this (the border width 0.05 reads "5.0 %")
    // P16b-R23: the slider is drawn mirrored (right = a lower value) and its Up / Down keys step the other way; the value, its range
    // and every record are unchanged (Print exposure: right = a brighter print).
    bool inverted = false;
};
struct Section {
    Str title;
    std::vector<Control> controls;
};

// P8-R35: what a photo starts from when nothing carries over, and the window's first settings: spektrafilm's defaults
// (RenderSettings{}) with the app's auto exposure off (P8-R24).
RenderSettings app_default_settings();

const std::vector<Section>& panel_sections();   // spec 12.2 order
const Control* find_control(std::string_view id);   // nullptr for an unknown id
// P-N3, plan 15: the sections whose body is grey (takes no input, values kept) while film None: those that only mean something with a film.
// The Light Leak and the Date Stamp are light on the film (P15-R7); the Border is not (it covers the finished picture).
bool section_needs_film(Str title);

// One change the panel reports with the new settings (P7-R10).
struct Change {
    std::string_view control;   // the control id; "wb_preset" for the three buttons
    bool dragging = false;      // a slider is held: preview only, no history step
    bool nudge = false;         // a key nudge: merges in the history (P7-R10)
    bool reset = false;         // P25c-R6: a slider row's reset (its ↺ or double-click), only then; it makes the Exposure automatic again
    bool exposure = false;      // plan 33 (R17): an "ai_change" with exposure_ev in it: the Exposure is set by hand, as its slider's own change does
};

// Choice values. film_format_mm: the millimetres; mist_family: the index into kMistFamilies. The film and print
// choices hold profile names: Panel sets them directly (they have no number).
inline constexpr double kFilmFormats[] = {8, 16, 35, 60, 120};
inline constexpr std::string_view kMistFamilies[] = {"black_pro_mist", "pro_mist", "glimmerglass", "cinebloom"};
enum class WbPreset { AsShot, Daylight, Tungsten };   // the white-balance buttons, left to right
// Plan 15 task 6 (P15-R5): the marks sections' choices as the settings hold them; a choice control's value is the index (leak_kind,
// stamp_camera, stamp_format, stamp_corner, border_style). Their Str names run in the same order (leak_kind_name ...).
inline constexpr std::string_view kLeakKinds[] = {"auto", "roll_end", "bands", "wash", "holes", "edge", "streaks", "window", "front"};
inline constexpr std::string_view kStampFormats[] = {"yy_mm_dd", "dd_mm_yy", "yyyy_mm_dd"};
inline constexpr std::string_view kStampCameras[] = {"contax_t2", "bigmini_f", "af600_qd", "natura_classica"};
inline constexpr std::string_view kStampCorners[] = {"camera", "br", "bl", "tr", "tl"};
inline constexpr std::string_view kBorderStyles[] = {"none", "black", "white", "film35", "film", "film120", "slide"};
// The "New Leak" button (control id "leak_new"): the photo's leak seed becomes another one, derived from the old (fnv1a64 of its
// bytes), so a redo and a second machine agree; nothing else changes.
void new_leak(RenderSettings& s);

int step_decimals(double step);   // digits after the point a step needs (0..3): readouts and the snap use it
// The slider readout (the value box, M7b's History, P8-R6, P8-R7): v with the step's decimals, "+" above zero on a
// signed range, never "-0.00", then the unit in the current language ("+0.30 EV", "5500 K", "0").
std::wstring value_text(const Control& c, double v);
// P9-R25 (owner 2026-11-18: the value boxes without units, the colour temperature with K): value_text without the
// unit, but a UnitK control's "K" right after the number ("5700K"). History keeps value_text.
std::wstring box_text(const Control& c, double v);
// t in 0..1 -> value, linear in mired for Scale::Mired, snapped to the step grid from min (rounded to the step's
// decimals, so a grid value equals its decimal literal) and clamped to min..max.
double slider_value(const Control& c, double t);
double slider_t(const Control& c, double value);   // the inverse, 0..1 (a value outside min..max is clamped)
// A key's step of `steps` grid steps from v (Up/Down 1, PageUp/PageDown 10): slider_value(c, slider_t(c, v + steps *
// step)), except that a value already past the range end in the key's direction stays v (a migrated value, F16).
double key_step(const Control& c, double v, int steps);
// plan 22, R96-2: the steps a value box scrub of dx logical px moved: lround(dx), lround(dx * 10) with Shift
int scrub_steps(double dx, bool shift);
// plan 22, R97-3: the steps a +/- key moves: +-1; ten for a keypad key with Shift; 0 for any other key.
// key: Qt::Key (as int); keypad: Qt::KeypadModifier set; shift: Qt::ShiftModifier set.
int nudge_steps(int key, bool keypad, bool shift);
// The control's value in s; a toggle is 0 or 1. White balance: while !s.wb_custom, the as-shot light's K and tint
// (P6-R8: Robertson K, tint = kTintScale * Duv). std::invalid_argument for film, print, wb_preset or an unknown id.
// Plan 25c (P25c-R3): "exposure_ev" is the exposure the photo shows, exposure_ev + (auto_exposure ? ae_ev : 0).
double get_value(const RenderSettings& s, std::string_view id, Vec2 as_shot_xy);
// Sets the value, clamped to the control's min..value_top. wb_temperature_k / wb_tint turn wb_custom on; the other one
// then starts from the as-shot value (clamped to its slider range). "exposure_ev" also sets ae_ev to 0 (P25c-R3: the value is the exposure
// shown from the first frame; the caller sets auto_exposure, photo_auto_after).
void set_value(RenderSettings& s, std::string_view id, double v, Vec2 as_shot_xy);
// P11-R23: the nine DIR gammas (kDirGammaSettings): unset, get_value is the film's preset (dir_gamma_preset; an unknown
// film: the class default of ProfileInfo{}), which is also their rest mark (rest_value); the reset unsets them.
double value_top(const Control& c);   // max(c.max, c.box_max): where set_value and typed_value clamp
// What a typed number x becomes: in min..max as the slider would place it (slider_value(c, slider_t(c, x))); past max
// on a control whose box goes further, on the step grid from min, clamped to value_top (P11-R23).
double typed_value(const Control& c, double x);
double rest_value(const RenderSettings& s, const Control& c);   // the rest mark: c.def, a DIR gamma the film's preset
void reset_value(RenderSettings& s, std::string_view id, Vec2 as_shot_xy);   // to c.def; a DIR gamma unset
// P12-R8, plan 14c P14c-R8: a section's ↺ (a copy group id, copy_group_id: all twelve): its group's keys back to app_default_settings()
// (paste_settings with the group's mask), nothing else touched, never the grain seed (the panel reports it as one
// change, "<section>_reset"); since plan 25c the Exposure group's holds auto_exposure and ae_ev, so its reset leaves them the defaults' (off, 0)
// and the window makes the photo automatic (photo_auto_after("exposure_reset")); the Color Mixer's also empties the Point Color points, the Color Grading's puts the four wheels back to
// GradeWheel{}, Film & paper's sets film None.
// std::invalid_argument for an id that is no group.
void reset_section(RenderSettings& s, std::string_view section);
// P12-R9: the Color Mixer's 24 sliders, one per (HSL tab, colour row): tab 0 Hue, 1 Saturation, 2 Luminance; row 0..7 in
// kHslNames order. The control id, "edit_hsl_<colour>_<hue|saturation|luminance>". The section lists them tab by tab.
constexpr std::string_view hsl_field(int tab, int row) {
    constexpr std::string_view ids[3][8] = {
        {"edit_hsl_red_hue", "edit_hsl_orange_hue", "edit_hsl_yellow_hue", "edit_hsl_green_hue", "edit_hsl_aqua_hue",
         "edit_hsl_blue_hue", "edit_hsl_purple_hue", "edit_hsl_magenta_hue"},
        {"edit_hsl_red_saturation", "edit_hsl_orange_saturation", "edit_hsl_yellow_saturation",
         "edit_hsl_green_saturation", "edit_hsl_aqua_saturation", "edit_hsl_blue_saturation", "edit_hsl_purple_saturation",
         "edit_hsl_magenta_saturation"},
        {"edit_hsl_red_luminance", "edit_hsl_orange_luminance", "edit_hsl_yellow_luminance", "edit_hsl_green_luminance",
         "edit_hsl_aqua_luminance", "edit_hsl_blue_luminance", "edit_hsl_purple_luminance", "edit_hsl_magenta_luminance"}};
    return ids[tab][row];
}
// P12-R10: the Color Grading's wheels. The wheel index 0..3 (grade_math.hpp: shadows, midtones, highlights, global) of the
// control id "edit_grade_<wheel>" (a ControlType::Wheels, hue and saturation together) or "edit_grade_<wheel>_luminance"
// (its Slider); -1 for any other id. get_wheel / set_wheel read and write a wheel control's GradeWheel (set_wheel keeps it in
// its ranges); std::invalid_argument for an id that is not a wheel control. get_value / set_value refuse a wheel.
int grade_wheel_index(std::string_view id);
// The wheel's name (Shadows, Midtones, Highlights, Global): the Str table runs in the wheel order of grade_math.hpp.
inline Str grade_wheel_name(int wheel) { return Str(int(Str::GradeShadows) + wheel); }
static_assert(int(Str::GradeMidtones) - int(Str::GradeShadows) == 1 && int(Str::GradeHighlights) - int(Str::GradeShadows) == 2 &&
              int(Str::GradeGlobal) - int(Str::GradeShadows) == 3);
const GradeWheel& get_wheel(const RenderSettings& s, std::string_view id);
void set_wheel(RenderSettings& s, std::string_view id, const GradeWheel& w);
// plan 24 task 9 (P24-R8): a mask's own rows. The Amount row ("mask_amount", 0..100 %, default 100); a mask's adjustments are the global
// controls' ids and widgets bound to masks[i].edit and masks[i].tone_curve, their History id "mask_edit_<key>#<mask id>" (<key>: the
// control id without "edit_", or "amount", or the curve channel's "tone_curve_rgb"), and "mask_reset#<mask id>" for the block's ↺.
const Control& mask_amount_control();
// plan 25b task 4 (P25b-R12): the Moire row of a mask's Detail block ("mask_moire", 0..100, default 0, no unit); History key "moire"
const Control& mask_moire_control();
// plan 29 task 5b: the Exposure row at the top of a mask's block ("mask_exposure", -4..4 EV, step 0.01, default 0: Mask::exposure_ev, the light
// before the film); History key "exposure"
const Control& mask_exposure_control();
// plan 24 task 10: the selected radial part's Feather row ("mask_feather", 0..100 %, default 50 = MaskPart's 0.5); a change is the step "mask_move"
const Control& mask_feather_control();
// plan 24 task 11 (P24-R12): the brush rows "brush_size" (0.2 .. 50 % of S's long side: BrushSet::size x 100), "brush_feather", "brush_flow",
// "brush_density" (0..100 %); app settings, not photo settings: no step
const std::array<Control, 4>& brush_controls();
// A mask's name on screen: its own text, else the localised "Mask N" / "마스크 N", N = its position in the list (1 from the first).
std::wstring mask_display_name(const Mask& m, size_t position);
// P12-R7, R8: Point Color. The six sliders of the selected point, "edit_point_hue", "_saturation", "_luminance" (-100..100,
// default 0) and "_hue_range", "_saturation_range", "_luminance_range" (0..100, default 50): not in a section (the Panel hands
// them to the Point Color block, as the curve editor holds its own), but find_control finds them; nullptr for any other id.
// get_point_value / set_point_value read and write the field on points[point] (set_ clamps to the range); std::out_of_range for
// a point that is not there, std::invalid_argument for another id.
const Control* point_control(std::string_view id);
double get_point_value(const RenderSettings& s, int point, std::string_view id);
void set_point_value(RenderSettings& s, int point, std::string_view id, double v);
// The History id of a slider on one point: "edit_point_hue#1" (so a key nudge merges per point; step_label reads the value of
// that point). "edit_point_add" and "edit_point_remove" carry none.
std::string point_step_id(std::string_view id, int point);
// The eyedropper's result: a point is added when the picked output pixel (each channel clamped to 0..1 first: an unedited
// render can lie outside) is_pickable and there is room (kMaxPoints), else nothing changes. can_add_point: room for one more.
enum class PointPick { Added, NotColored, Full };
PointPick add_point(RenderSettings& s, Vec3 rgb);
bool can_add_point(const RenderSettings& s);
void remove_point(RenderSettings& s, int point);   // the others keep their order; std::out_of_range
int clamp_selected(int selected, size_t count);    // the selected point after the list changed: -1 for none, else inside
// AsShot: wb_custom off and the WB fields back to RenderSettings{}'s. Daylight / Tungsten: kDaylightXy / kTungstenXy
// as K and tint, exactly (not snapped).
void apply_wb_preset(RenderSettings& s, WbPreset p);
// The preset s is at: pressing it would change nothing (F17: Panel's chips and step_label); nullopt for none.
std::optional<WbPreset> wb_preset_at(const RenderSettings& s);
// Plan 17 task 5 (P17-R7): a picture file's (JPEG, TIFF, PNG, HEIC) relative white balance, -100..+100 mired from the file's own white
// (base = as_shot_xy), stored as K and tint as before. !s.wb_custom: {0, 0}; else {1e6 / cct(base) - 1e6 / K, wb_tint - kTintScale * duv(base)}.
struct RelWb { double temp = 0, tint = 0; };
RelWb relative_wb(const RenderSettings& s, Vec2 base);
// {0, 0}: wb_custom false, K and tint RenderSettings{}'s (an identity matrix); else K = 1e6 / (1e6 / cct(base) - r.temp) clamped to
// 1667..25000, wb_tint = kTintScale * duv(base) + r.tint clamped to +-150, wb_custom on.
void set_relative_wb(RenderSettings& s, RelWb r, Vec2 base);
// P16-R10: the WB eyedropper's light: wb_custom on, wb_temperature_k and wb_tint = the target clamped to the sliders
// (2000..12000, -100..100). true: clamped. With relative_base (a picture file): the target as relative values clamped to -100..100,
// then set_relative_wb.
bool apply_wb_pick(RenderSettings& s, const CctDuv& target, std::optional<Vec2> relative_base = std::nullopt);

// The film and print choices. Profiles of stage "filming" are films, "printing" prints (as spektrafilm's FilmStocks /
// PrintPapers: Vision 2383 / 2393 are prints), each list in list_profiles order. Profiles are read one by one: a file
// load_profile rejects is left out and named in `failed`, the others still load. Throws only when the folder cannot be
// listed.
struct ProfileChoice {
    std::string stock;
    std::string name;   // info.name, UTF-8
    bool positive = false;
    // the profile's info (engine/profile.hpp) for the card shelves and the recommended paper (P11-R11, R12);
    // target_print empty: none
    std::string type{}, support{}, use{}, target_print{};   // {}: brace-made choices may leave them out
    // P13-R5, R6: "color" or "bw" (info.channel_model); a B&W profile's development times in minutes (P13-R3), a colour one has none
    std::string channel_model = "color";
    std::vector<double> development_times{};
    // P13b-R3, R4, R7: the data folder it came from ("spektrafilm", "fotufilm", "spektralab", "negs", "otaru"), a B&W profile's own default development
    // time (HP5: 6.5), a paper's grades (kPaperGrades order; empty without a grade table)
    std::string source = "spektrafilm";
    std::optional<double> default_development_time{};
    std::vector<std::string> grades{};
};
struct ProfileChoices {
    std::vector<ProfileChoice> films, prints;
    std::vector<std::string> failed;   // stocks that could not be read
};
ProfileChoices read_profile_choices(const std::filesystem::path& profiles_dir);   // one folder, source "spektrafilm"
// P13b-R3: the profiles of the three data folders (list_all_profiles); data_dir finds the paper grade tables.
ProfileChoices read_profile_choices(const std::vector<ListedProfile>& listed, const std::filesystem::path& data_dir);
// P11-R12: a film chosen (the Film box and the film cards): film = film.stock, scan_film = film.positive, print =
// film.target_print when that is in p.prints (else unchanged; SpektraLab's exceptions are not used), the DIR gammas
// unset (reset_dir_gammas, P11-R23); nothing else changes.
// P13-R5, P13b-R11: also, the paper is bw_paper_for(film): target_print when listed and not kBwExperimentalPaper (P15d-R10), else for a B&W film Multigrade IV RC
// (still) or kodak_2302 (cine); it is set when that paper is recommended and either it is the target_print or the current
// paper is a colour one (a B&W paper stays). When the paper changes, paper_grade goes back to "2" (P13b-R7). Both
// development times are unset (P13-R3). scan_film: on for a positive (Tri-X 7266 is a positive), and since plan 29 task 4 it also
// stays on when it was on (a negative then scans with the Paper Invert); invert = scan_film on a negative film.
// P-N1: film None is ProfileChoice{} (stock ""): film "", scan_film false, both times and the DIR gammas unset; print stays
// (a B&W film chosen later then gets bw_paper_for's paper, if the print is a colour one).
RenderSettings film_pick(RenderSettings s, const ProfileChoice& film, const ProfileChoices& p);
// A paper chosen (the Print box, the paper cards, an AI's change: plan 33): a scanned negative prints again, print = paper.stock, its middle time,
// grade "2", the DIR gammas unset; nothing else changes.
RenderSettings paper_pick(RenderSettings s, const ProfileChoice& paper, const ProfileChoices& p);
// Plan 29 task 4: the Scan film only switch turned to `on`: scan_film = on and the Paper Invert paired with it, invert = on for a
// negative film of p (a slide, or a film not in p, is not inverted). print is not touched: off shows the paper of before.
RenderSettings scan_pick(RenderSettings s, bool on, const ProfileChoices& p);
// s.film is a negative film of p (listed, not a slide).
bool negative_film(const RenderSettings& s, const ProfileChoices& p);
// The picture already is the scanned film itself (Scan film only without the Paper Invert): the negative view (P16b-R12) has nothing to add.
inline bool shows_scan(const RenderSettings& s) { return s.scan_film && !s.invert; }
inline constexpr std::string_view kBwPaper = "kodak_2302";                       // the cine B&W paper
inline constexpr std::string_view kBwStillPaper = "ilford_multigrade_iv_rc";    // the still B&W paper (P13b-R11)
// P15d-R10: the B&W films of Fotufilm and negs name this experimental paper as target_print; bw_paper_for treats it as not listed (no
// grade table), so the film gets kBwStillPaper as before; chosen by hand it works.
inline constexpr std::string_view kBwExperimentalPaper = "ilford_mgrc_deluxe_grade2";
// P13b-R11: the paper recommended to film: its target_print when listed, else for a B&W film kBwStillPaper (use "still") or kBwPaper
// ("cine") when listed; "" for none (a colour film without a listed target).
std::string bw_paper_for(const ProfileChoice& film, const ProfileChoices& p);
// P13-R6: the card shelves. A film: B&W (channel_model "bw") first, else Slide when positive, else Cine for use "cine", else
// Negative; a paper: B&W first, else Print Film for support "film" (Vision 2383 / 2393), else Paper. Their Str values run in shelf order, so a stable sort by shelf
// puts the shelves in order.
Str film_shelf(const ProfileChoice& film);
Str paper_shelf(const ProfileChoice& print);
// P13-R10: the development-time chips. The times of s's film (or print) in p, in minutes: empty for a stock that is not listed or a
// colour one (the row is hidden below two). development_index: the chip that is on, the profile's nearest column (a tie keeps the
// earlier one, as select_development_time) or, unset, the middle one (N-1)//2; -1 for none.
const std::vector<double>& development_times(const ProfileChoices& p, const RenderSettings& s, bool film);
int development_index(const std::vector<double>& times, std::optional<double> minutes,
                      std::optional<double> default_minutes = std::nullopt);   // unset: default_minutes' column (P13b-R4), else the middle
std::optional<double> default_development_time(const ProfileChoices& p, const RenderSettings& s, bool film);   // s's film's (or print's)
// P13b-R13: the grade chips of s's print ("00" .. "5"); empty for a paper without a grade table (the row is hidden).
const std::vector<std::string>& paper_grade_chips(const ProfileChoices& p, const RenderSettings& s);
std::wstring minutes_text(double minutes);   // "6.5", "9": a chip's text and the number of a History name
// P8-R8: a stock as the info line and the History name it: SpektraLab's short name (short_stock_name), else its name
// in `list`, else its id.
std::wstring stock_name(const std::vector<ProfileChoice>& list, const std::string& stock);

// A film format as the panel and the History name it, in the current language: "35 mm".
std::wstring mm_text(double mm);

// P8-R7: a History step's name in the current language, "<name> <value>". The value as the panel shows it: value_text
// (unit included), a choice's name (the mist family; mm_text; a film or paper by stock_name, as the info line: Task 6
// fix round 1), On / Off. <name>: the control's label; for the controls
// of SecGrain, SecMist and SecHalation the section title, a space, then the label, except film_format_mm ("Format"
// says what it is); a toggle labelled Str::On: the section title alone; a control of the DIR advanced fold: "DIR "
// and its label (P11-R23). "wb_preset": tr(SecWhiteBalance) + " " + the
// name of wb_preset_at(s). The ten curve ids (curve_control_id): the section's title, then the channel's name unless it is
// RGB ("Tone Curve", "Tone Curve Red"; P11-R6). "basic_reset", "color_mixer_reset" and "color_grading_reset" (P12-R8): the section's title and "Reset" ("Basic Reset"). A wheel (P12-R10): "Color Grading Shadows"; its Luminance "Color Grading Shadows Luminance +0.20". The Color Mixer's
// 24 ids (P12-R9): "HSL <colour> <Hue|Saturation|Luminance> <value>" ("HSL Red Hue +20").
// P13-R10: "Camera Filter Hoya R1"; "Film Development 9 min" and "Print Development 7 min" (the chip's time, the middle one
// while unset; the label alone for a stock without times).
// Plan 14c: "apply_preset" and "reset_settings" (library steps): "Apply Preset", "Reset Settings". Plan 34: "apply_preset#<name>" (the
// preset's name in UTF-8 as it was when applied) is "Apply Preset: <name>"; the id without a name is an older record's. "new_preset", "rename_preset", "delete_preset" (the preset list's steps): "New Preset", "Rename Preset", "Delete Preset".
// Plan 15 (P15-R5): the marks sections name their rows as Grain does ("Light Leak Amount 1.50", "Date Stamp Format 'YY MM DD", "Light
// Leak On"), the border's style by the section and the value ("Border Black"), its width in percent ("Border Width 5.0 %");
// "leak_new" is "New Leak".
// Plan 25c (P25c-R6): "exposure_ev" on an automatic photo (s.auto_exposure) is "Exposure Auto"; set by hand it is named by its value as before.
// Plan 33 (R17): "ai_change" is "AI change": several settings in one step, each named on the info line when it is made.
// An unknown id is returned as it is.
std::wstring step_label(std::string_view control, const RenderSettings& s, Vec2 as_shot_xy,
                        const ProfileChoices& profiles);
std::wstring setting_name(std::string_view control);   // the <name> of a panel row without its value: "Exposure", "Grain Size"; an unknown id as it is

// plan 21b (P21b-R9): the words of an Upright mode (its chip and the History step "Upright Vertical")
Str upright_str(Upright u);

}  // namespace otaru::app
