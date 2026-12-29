#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "app/strings.hpp"
#include "app/theme.hpp"
#include "engine/settings.hpp"   // OutputGamut

namespace otaru::app {

struct Options {
    std::filesystem::path photo;          // optional first positional argument; --selftest-folder's folder
    std::filesystem::path photo2;         // --selftest-open's optional second photo, opened 10 ms after the first
    // --selftest-browse's and --selftest-edits': every positional argument after the mode
    std::vector<std::filesystem::path> photos;
    // --data-dir <d>: a self-test's data folder (P9-R16), a test catalog <name>.otaru (P9-R26), refused by run_selftest
    // unless under the build tree (F1)
    std::filesystem::path data_dir;
    // "", "shell", "open", "drag", "export", "undo", "zoom", "mist", "browse", "folder", "catalog", "edits", "ae", "curves",
    // "cards", "bw", "bw_more", "library", "film_thumbs", "rating", "lib14c", "vcopy", "remove", "wbpick", "m7j", "crop", "compare", "preset_preview", "ai"
    std::string selftest;
    std::string field;                    // --selftest-drag <field>
    // --out <file>: --selftest-export's file, or the window picture (PNG) of --selftest-open, -zoom, -shell and
    // -folder, or --selftest-catalog's File menu picture; --report <file>
    std::filesystem::path out, report;
    // --pictures <dir>: --selftest-lib14c makes its five window pictures of this --lang and --theme there (plan 14c task 9); --selftest-library makes its twelve window pictures there (copy, strip, catalog) instead of testing
    // (plan 14 task 7); the names carry --lang and --theme
    std::filesystem::path pictures;
    // --folder <dir> and --measure (plan 14b task 8): --selftest-film-thumbs measures on this folder (read only: the owner's 3,708 photos, a
    // registered test) instead of running its checks on the CC0 photos
    std::filesystem::path folder;
    bool measure = false;
    std::filesystem::path settings;       // --settings <json>: --selftest-drag's and --selftest-open's starting settings
    std::filesystem::path current;        // --current <file name>: --selftest-folder's photo for the picture (F20)
    // --perf <FX3 folder> [--count <n>]: --selftest-export-batch measures instead of checking (plan 31 task 6); with a count, one run of n entries
    std::filesystem::path perf;
    int count = 0;
    std::string row;   // --row beside-33mp | mixed | 50mp-mists: with --perf, that GPU memory row alone (a process of its own: its peaks are its own); --count: its entries
    bool validate = false;                // --validate
    // --gates: --selftest-browse and --selftest-folder judge P9-R19's speed, RAM and GPU targets by the exit code, and
    // --selftest-drag its GPU memory (budget_usage_mib <= 6,400); without it they are recorded only (plan 9 task 10)
    bool gates = false;
    // --record-frames: --selftest-drag records the frame median against 33 ms without failing on it (the mist drags,
    // record-only since M7b1); its other checks still decide (plan 9 task 10)
    bool record_frames = false;
    // --frame-limit <ms>: --selftest-drag's limit for the frame median (33); the drags slowed by the exact picture (owner 2026-12-29) have their own
    int frame_limit = 33;
    // --at-100: --selftest-drag in the 100 % view: every Drag frame must be the full render's size
    bool at_100 = false;
    // --card: --selftest-drag renders one card of the photo's settings before the drag (P11-R11: the card pipeline's
    // GPU memory in budget_usage_mib, plan 11 task 7)
    bool card = false;
    // --wait-cards: --selftest-open takes its window picture (--out) only once every film and paper card of the open photo
    // has its picture (P11-R12, plan 11 task 8); a timeout fails the window picture
    bool wait_cards = false;
    // --output-gamut oklch|cam16_classic: a self-test's gamut for this run, over the catalog's, never saved (P10-R2,
    // P10-R18; applied by --selftest-drag)
    std::optional<OutputGamut> output_gamut;
    // --auto-exposure on|off: a self-test's Settings › Auto Exposure at its start (off without it; never
    // app.json's, P11-R7); applied by --selftest-browse and --selftest-ae
    bool auto_exposure = false;
    std::optional<Lang> lang;             // --lang en|ko: the screen language, over app.json's; a self-test without it is English
    bool tiff = false;                    // --tiff: --selftest-export writes TIFF 16 instead of JPEG 95
    std::string scope = "histogram";      // --scope histogram|waveform|vectorscope: the scopes card's first scope (self-tests)
    std::string wave_scale = "10bit";     // --wave-scale 10bit|percent: the waveform's first scale (self-tests, P8-R23)
    std::string theme = "dark_gray";      // --theme dark_gray|light_gray: the theme to start in (self-tests, P8-R17)
    std::string info_overlay = "off";     // --info-overlay off|info1|info2: the I overlay (-open, -drag; P8-R29)
    // --guide off|thirds|golden_ratio|golden_spiral|diagonal|harmonic|grid|centre, --guide-turn 0..7, --aspect <long : short,
    // 1 to 4>, --clipping, --split: what is drawn over the photo once it is shown (-open, -drag; plan 11 task 9, P11-R13..R16;
    // the View menu and app.json come in task 10)
    std::string guide = "off";
    // --marks-first: --selftest-drag turns the marks on before the photo is opened (else once it is shown); --mid-switch: it
    // switches the output gamut once in the middle of the drag (the split's before key changes; a canvas resize cannot do it
    // on a small screen: the preview stays 3000 px)
    bool marks_first = false, mid_switch = false;
    bool negative = false;       // --negative (plan 16b task 5): --selftest-open presses the Show Negative (N) button before its --out picture
    bool without_film = false;   // --without-film (film-none plan task 5): --selftest-open presses the `\` button before its --out picture
    bool no_clip_ends = false;   // --no-clip-ends (plan 13 task 6): --selftest-open skips its clip_ends part (no History steps from it), for the window pictures
    int guide_turn = 0;
    double aspect = 0;
    bool clipping = false, split = false;
    int mask = 0;             // --mask <n> (plan 24 task 9): --selftest-drag with a "mask_edit_<key>" field selects the n-th mask (1 from the first; 0: the first) of --settings before the drag
    bool crop_mode = false;   // --crop-mode (plan 15c task 6): --selftest-drag turns crop mode on before the drag and counts the View frames; it ends with a timed leave
    // --right-width 318..720, --scope-plot 81..324: the right card's width and the scopes card's plot (-open, P8-R30)
    int right_width = theme::kRightPanelWidth, scope_plot = theme::kScopePlot;
    // --scroll-to <control id> and --curve-mode point|parametric: --selftest-open's window picture shows the panel scrolled to
    // that section ("scene_curve", "tone_curve"; plan 11 task 5) with the curve editors in that mode
    std::string scroll_to, curve_mode = "point";
    // --film-card <stock> (plan 15d task 3): --selftest-open's --out picture with --wait-cards scrolls the film card strip to that card
    std::string film_card;
    // --scene-engaged: --selftest-browse starts as if the owner had pressed in the Scene Curve plot (each photo then gets its
    // preview from the loader's AE thread for the distribution; plan 11 task 5 review I1, the G1 comparison)
    bool scene_engaged = false;
};

// argv[0] is the program name (as from CommandLineToArgvW). Throws std::invalid_argument for an unknown flag or a
// missing value.
// otaru [photo] [--validate]
//   [--lang en|ko] --selftest-shell [--out <png>] | --selftest-open <photo> [<photo2>] [--out <png>]
//   | --selftest-drag <field> <photo> [--settings <json>] [--record-frames] [--gates] (<field>: a slider, or "tone_curve")
//     [--output-gamut oklch|cam16_classic] (P10-R18)
//   | --selftest-export <photo> --out <file> [--tiff]
//   | --selftest-undo <photo> | --selftest-zoom <photo> [--out <png>] | --selftest-mist <photo> (P8-R31)
//   | --selftest-browse <photo>... --data-dir <d> [--gates] (P9-R6, P9-R7, P9-R19)
//   | --selftest-folder <dir> [--out <png>] [--current <file name>] [--gates] (P9-R14, P9-R19)
//   | --selftest-catalog <photo> --data-dir <d> [--out <png>] (P9-R26) | --selftest-library <CC0 folder> --data-dir <d> [--pictures <dir>] (P14)
//   | --selftest-film-thumbs <CC0 folder> --data-dir <d> [--folder <dir> --measure] [--pictures <dir>] | --selftest-rating <CC0 folder> --data-dir <d>
//     [--pictures <dir>] (plan 14b task 8) | --selftest-lib14c <CC0 folder> --data-dir <d> [--folder <dir> --measure] [--pictures <dir>] (plan 14c task 9)
//   | --selftest-m7j <CC0 folder> --data-dir <d> [--folder <dir> --measure] [--pictures <dir>] (plan 15 task 8)
//   | --selftest-compare <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 15b task 3)
//   | --selftest-preset-preview <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 34 task 2)
//   | --selftest-ai <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 33 task 4)
//   | --selftest-edits <a> <b> <c> --data-dir <d> (P9-R10, P9-R11)
//   | --selftest-curves <photo> --data-dir <d> (P11-R6) | --selftest-bw <photo> [<photo2>] --data-dir <d> (P13-R7) | --selftest-bw-more <photo> [<photo2>] --data-dir <d> (P13b)
//   | --selftest-ae <a> <b> <c> --data-dir <d> (P11-R7, P11-R9) | --selftest-cards <photo> (P11-R11; --selftest-drag
//   takes [--card] too); every self-test takes [--report f], [--auto-exposure
//   on|off],
//   [--data-dir d], [--scope histogram|waveform|vectorscope], [--wave-scale 10bit|percent], [--theme dark_gray|light_gray] and
//   [--info-overlay off|info1|info2], [--guide <name>] [--guide-turn n] [--aspect r] [--clipping] [--split] (-open, -drag);
//   [--right-width 318..720] and [--scope-plot 81..324] (whole numbers) are parsed
//   for any of them but applied by --selftest-open alone (P8-R30, the window pictures)
Options parse_options(int argc, wchar_t** argv);

}  // namespace otaru::app
