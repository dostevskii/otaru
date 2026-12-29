#include "app/options.hpp"

#include <charconv>
#include <stdexcept>
#include <string>
#include <system_error>

#include "app/strings.hpp"

namespace otaru::app {

Options parse_options(int argc, wchar_t** argv) {
    Options o;
    int i = 1;
    auto value = [&](const std::wstring& flag) -> std::wstring {
        if (i + 1 >= argc) throw std::invalid_argument(narrow(flag) + ": value missing");
        return argv[++i];
    };
    auto is_flag = [&](int k) { return k < argc && std::wstring(argv[k]).rfind(L"--", 0) == 0; };
    auto whole = [&](const std::wstring& flag, int lo, int hi) {   // a whole number in [lo, hi]
        const std::string v = narrow(value(flag));
        int n = 0;
        const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
        if (ec != std::errc() || end != v.data() + v.size() || n < lo || n > hi)
            throw std::invalid_argument(narrow(flag) + ": expected a whole number from " + std::to_string(lo) + " to " +
                                        std::to_string(hi) + ", got " + v);
        return n;
    };
    for (; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--validate") {
            o.validate = true;
        } else if (a == L"--gates") {
            o.gates = true;
        } else if (a == L"--frame-limit") {
            o.frame_limit = whole(a, 1, 10000);
        } else if (a == L"--at-100") {
            o.at_100 = true;
        } else if (a == L"--record-frames") {
            o.record_frames = true;
        } else if (a == L"--card") {
            o.card = true;
        } else if (a == L"--wait-cards") {
            o.wait_cards = true;
        } else if (a == L"--selftest-shell") {
            o.selftest = "shell";
        } else if (a == L"--selftest-open") {
            o.selftest = "open";
            o.photo = value(a);
            if (i + 1 < argc && !is_flag(i + 1)) o.photo2 = argv[++i];
        } else if (a == L"--selftest-drag") {
            o.selftest = "drag";
            o.field = narrow(value(a));
            o.photo = value(a);
        } else if (a == L"--selftest-undo") {
            o.selftest = "undo";
            o.photo = value(a);
        } else if (a == L"--selftest-zoom") {
            o.selftest = "zoom";
            o.photo = value(a);
        } else if (a == L"--selftest-mist") {
            o.selftest = "mist";
            o.photo = value(a);
        } else if (a == L"--selftest-cards") {
            o.selftest = "cards";
            o.photo = value(a);
        } else if (a == L"--selftest-export") {
            o.selftest = "export";
            o.photo = value(a);
        } else if (a == L"--selftest-thumbfill") {
            o.selftest = "thumbfill";   // grid thumbnail measurement (owner 2026-12-07): a folder of DNGs without a preview
            o.photo = value(a);
        } else if (a == L"--selftest-folder") {
            o.selftest = "folder";
            o.photo = value(a);
        } else if (a == L"--selftest-library") {
            o.selftest = "library";   // plan 14 task 7: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-film-thumbs") {
            o.selftest = "film_thumbs";   // plan 14b task 8: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-lib14c") {
            o.selftest = "lib14c";   // plan 14c task 9: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-preset-preview") {
            o.selftest = "preset_preview";   // plan 34 task 2: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-ai") {
            o.selftest = "ai";   // plan 33 task 4: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-vcopy") {
            o.selftest = "vcopy";   // plan 16 task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-remove") {
            o.selftest = "remove";   // owner 2026-12-14, Remove from Catalog: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-relink" || a == L"--selftest-relink-design") {
            o.selftest = a == L"--selftest-relink" ? "relink" : "relink_design";   // plan 28 task 3: its CC0 folder; -design (task 5) adds --pictures <dir>
            o.photo = value(a);
        } else if (a == L"--selftest-search" || a == L"--selftest-search-design") {
            o.selftest = a == L"--selftest-search" ? "search" : "search_design";   // plan 26 task 4: its CC0 folder; -design (task 5) adds --pictures <dir>
            o.photo = value(a);
        } else if (a == L"--selftest-import" || a == L"--selftest-import-design") {
            o.selftest = a == L"--selftest-import" ? "import" : "import_design";   // plan 27 task 4: its CC0 folder; -design adds --pictures <dir>
            o.photo = value(a);
        } else if (a == L"--selftest-metadata" || a == L"--selftest-metadata-design") {
            o.selftest = a == L"--selftest-metadata" ? "metadata" : "metadata_design";   // plan 25 task 4: its CC0 folder; -design adds --pictures <dir>
            o.photo = value(a);
        } else if (a == L"--selftest-wbpick") {
            o.selftest = "wbpick";   // plan 16 task 6: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-m7j") {
            o.selftest = "m7j";   // plan 15 task 8: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-crop") {
            o.selftest = "crop";   // plan 15c task 5: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-ux3") {
            o.selftest = "ux3";   // plan 22 task 6: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-masks" || a == L"--selftest-masks-design" || a == L"--selftest-mask-brush") {
            // plan 24 task 8: its CC0 folder; task 11: --selftest-mask-brush, the long stroke's undo (gui_mask_brush)
            o.selftest = a == L"--selftest-masks" ? "masks" : a == L"--selftest-mask-brush" ? "mask_brush" : "masks_design";
            o.photo = value(a);
        } else if (a == L"--selftest-scene") {
            o.selftest = "scene";   // plan 18 task 5: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-sharpen") {
            o.selftest = "sharpen";   // plan 19 task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-lens") {
            o.selftest = "lens";   // plan 20 task 4: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-lens20b") {
            o.selftest = "lens20b";   // plan 20b task 5: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-lensjump") {
            o.selftest = "lensjump";   // plan 22d: its photos, the positional arguments after it
        } else if (a == L"--selftest-transform") {
            o.selftest = "transform";   // plan 21 task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-upright") {
            o.selftest = "upright";   // plan 21b task 5: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-m7b2") {
            o.selftest = "m7b2";   // plan 17 task 5: its image_decode folder, the CC0 folder and the image samples: the positional arguments after it
        } else if (a == L"--selftest-m7k2") {
            o.selftest = "m7k2";   // plan 16b task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-export-dialog") {
            o.selftest = "export_dialog";   // plan 30 task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-export-batch") {
            o.selftest = "export_batch";   // plan 31 task 4: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-start") {
            o.selftest = "start";   // plan 16b task 4b: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-compare") {
            o.selftest = "compare";   // plan 15b task 3: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--selftest-rating") {
            o.selftest = "rating";   // plan 14b task 8: its CC0 folder
            o.photo = value(a);
        } else if (a == L"--folder") {
            o.folder = value(a);
        } else if (a == L"--measure") {
            o.measure = true;
        } else if (a == L"--selftest-catalog") {
            o.selftest = "catalog";
            o.photo = value(a);
        } else if (a == L"--current") {
            o.current = value(a);
        } else if (a == L"--selftest-browse") {
            o.selftest = "browse";   // its photos: the positional arguments after it (below)
        } else if (a == L"--selftest-edits") {
            o.selftest = "edits";   // its three photos: the positional arguments after it, as browse's
        } else if (a == L"--selftest-curves") {
            o.selftest = "curves";   // its photos: the positional arguments after it, as edits' (one or two)
        } else if (a == L"--selftest-edit") {
            o.selftest = "edit";   // its photos: the positional arguments after it, as curves' (one or two)
        } else if (a == L"--selftest-bw") {
            o.selftest = "bw";   // its photos: the positional arguments after it, as edit's (one or two)
        } else if (a == L"--selftest-bw-more") {
            o.selftest = "bw_more";   // its photos: the positional arguments after it, as bw's (one or two)
        } else if (a == L"--scene-engaged") {
            o.scene_engaged = true;
        } else if (a == L"--scroll-to") {
            o.scroll_to = narrow(value(a));
        } else if (a == L"--film-card") {
            o.film_card = narrow(value(a));
        } else if (a == L"--curve-mode") {
            const std::wstring v = value(a);
            if (v != L"point" && v != L"parametric")
                throw std::invalid_argument("--curve-mode: expected point or parametric, got " + narrow(v));
            o.curve_mode = narrow(v);
        } else if (a == L"--selftest-overlays") {
            o.selftest = "overlays";   // its two photos: the positional arguments after it, as browse's (plan 11 task 10)
        } else if (a == L"--selftest-ae") {
            o.selftest = "ae";   // its three photos, as edits'
        } else if (a == L"--selftest-none") {
            o.selftest = "none";   // its two photos, as edits'
        } else if (a == L"--auto-exposure") {
            const std::wstring v = value(a);
            if (v != L"on" && v != L"off")
                throw std::invalid_argument("--auto-exposure: expected on or off, got " + narrow(v));
            o.auto_exposure = v == L"on";
        } else if (a == L"--data-dir") {
            o.data_dir = value(a);
        } else if (a == L"--out") {
            o.out = value(a);
        } else if (a == L"--pictures") {
            o.pictures = value(a);
        } else if (a == L"--report") {
            o.report = value(a);
        } else if (a == L"--settings") {
            o.settings = value(a);
        } else if (a == L"--lang") {
            const std::wstring v = value(a);
            if (v != L"en" && v != L"ko") throw std::invalid_argument("--lang: expected en or ko, got " + narrow(v));
            o.lang = v == L"ko" ? Lang::Ko : Lang::En;
        } else if (a == L"--output-gamut") {
            const std::string v = narrow(value(a));
            if (v != "oklch" && v != "cam16_classic")
                throw std::invalid_argument("--output-gamut: expected oklch or cam16_classic, got " + v);
            o.output_gamut = output_gamut_from(v);
        } else if (a == L"--tiff") {
            o.tiff = true;
        } else if (a == L"--scope") {
            const std::wstring v = value(a);
            if (v != L"histogram" && v != L"waveform" && v != L"vectorscope")
                throw std::invalid_argument("--scope: expected histogram, waveform or vectorscope, got " + narrow(v));
            o.scope = narrow(v);
        } else if (a == L"--wave-scale") {
            const std::wstring v = value(a);
            if (v != L"10bit" && v != L"percent")
                throw std::invalid_argument("--wave-scale: expected 10bit or percent, got " + narrow(v));
            o.wave_scale = narrow(v);
        } else if (a == L"--theme") {
            const std::wstring v = value(a);
            if (v != L"dark_gray" && v != L"light_gray")
                throw std::invalid_argument("--theme: expected dark_gray or light_gray, got " + narrow(v));
            o.theme = narrow(v);
        } else if (a == L"--info-overlay") {
            const std::wstring v = value(a);
            if (v != L"off" && v != L"info1" && v != L"info2")
                throw std::invalid_argument("--info-overlay: expected off, info1 or info2, got " + narrow(v));
            o.info_overlay = narrow(v);
        } else if (a == L"--guide") {
            const std::string v = narrow(value(a));
            if (v != "off" && v != "thirds" && v != "golden_ratio" && v != "golden_spiral" && v != "diagonal" &&
                v != "harmonic" && v != "grid" && v != "centre")
                throw std::invalid_argument("--guide: expected off, thirds, golden_ratio, golden_spiral, diagonal, harmonic, "
                                            "grid or centre, got " + v);
            o.guide = v;
        } else if (a == L"--guide-turn") {
            o.guide_turn = whole(a, 0, 7);
        } else if (a == L"--aspect") {
            const std::string v = narrow(value(a));
            double r = 0;
            const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), r);
            if (ec != std::errc() || end != v.data() + v.size() || !(r >= 1 && r <= 4))
                throw std::invalid_argument("--aspect: expected a ratio from 1 to 4, got " + v);
            o.aspect = r;
        } else if (a == L"--marks-first") {
            o.marks_first = true;
        } else if (a == L"--no-clip-ends") {
            o.no_clip_ends = true;
        } else if (a == L"--without-film") {
            o.without_film = true;
        } else if (a == L"--negative") {
            o.negative = true;
        } else if (a == L"--mid-switch") {
            o.mid_switch = true;
        } else if (a == L"--clipping") {
            o.clipping = true;
        } else if (a == L"--split") {
            o.split = true;
        } else if (a == L"--perf") {
            o.perf = value(a);   // plan 31 task 6: --selftest-export-batch measures over this FX3 folder
        } else if (a == L"--row") {
            o.row = narrow(value(a));   // with --perf: one of the two GPU memory rows alone
        } else if (a == L"--count") {
            o.count = whole(a, 1, 100000);
        } else if (a == L"--mask") {
            o.mask = whole(a, 1, 8);
        } else if (a == L"--crop-mode") {
            o.crop_mode = true;
        } else if (a == L"--right-width") {
            o.right_width = whole(a, theme::kRightPanelWidth, theme::kRightPanelMax);
        } else if (a == L"--scope-plot") {
            o.scope_plot = whole(a, theme::kScopePlot, theme::kScopePlotMax);
        } else if (a.rfind(L"--", 0) == 0) {
            throw std::invalid_argument("unknown flag: " + narrow(a));
        } else if (o.selftest == "browse" || o.selftest == "edits" || o.selftest == "ae" || o.selftest == "overlays" ||
                   o.selftest == "curves" || o.selftest == "edit" || o.selftest == "bw" || o.selftest == "bw_more" || o.selftest == "none" || o.selftest == "m7b2" ||
                   o.selftest == "transform" || o.selftest == "upright" || o.selftest == "lens20b" || o.selftest == "lensjump") {   // plan 21 task 4: gui_transform's picture file (plan 21b task 5: gui_upright's), after the CC0 folder
            o.photos.push_back(a);
        } else if (o.photo.empty()) {
            o.photo = a;
        } else {
            throw std::invalid_argument("unexpected argument: " + narrow(a));
        }
    }
    if ((o.selftest == "browse" || o.selftest == "edits" || o.selftest == "ae" || o.selftest == "curves" ||
         o.selftest == "overlays" || o.selftest == "edit" || o.selftest == "bw" || o.selftest == "bw_more" || o.selftest == "none" || o.selftest == "m7b2" ||
         o.selftest == "lensjump") &&
        o.photos.empty())
        throw std::invalid_argument("--selftest-" + o.selftest + ": photo missing");
    return o;
}

}  // namespace otaru::app
