#include "app/selftest.hpp"

#include <cstdio>
#include <exception>
#include <fstream>
#include <vector>

#include "app/catalog.hpp"
#include "app/platform.hpp"
#include "app/selftest_util.hpp"

namespace otaru::app {

void print_line(const std::string& line, const std::filesystem::path& report) {
    const std::string text = line + "\n";
    std::fputs(text.c_str(), stdout);
    std::fflush(stdout);
    if (!report.empty()) std::ofstream(report, std::ios::binary) << text;
}

int run_selftest(const Options& o) {
    int (*const test)(const Options&) = o.selftest == "open"     ? selftest_open
                                         : o.selftest == "shell"  ? selftest_shell
                                         : o.selftest == "drag"   ? selftest_drag
                                         : o.selftest == "undo"   ? selftest_undo
                                         : o.selftest == "export" ? selftest_export
                                         : o.selftest == "zoom"   ? selftest_zoom
                                         : o.selftest == "mist"   ? selftest_mist
                                         : o.selftest == "browse" ? selftest_browse
                                         : o.selftest == "thumbfill" ? selftest_thumbfill
                                         : o.selftest == "folder"  ? selftest_folder
                                         : o.selftest == "catalog" ? selftest_catalog
                                         : o.selftest == "edits"   ? selftest_edits
                                         : o.selftest == "ae"      ? selftest_ae
                                         : o.selftest == "curves"  ? selftest_curves
                                         : o.selftest == "edit"    ? selftest_edit
                                         : o.selftest == "bw"      ? selftest_bw
                                         : o.selftest == "bw_more" ? selftest_bw_more
                                         : o.selftest == "cards"   ? selftest_cards
                                         : o.selftest == "overlays" ? selftest_overlays
                                         : o.selftest == "none"    ? selftest_none
                                         : o.selftest == "library" ? selftest_library
                                         : o.selftest == "film_thumbs" ? selftest_film_thumbs
                                         : o.selftest == "rating"  ? selftest_rating
                                         : o.selftest == "lib14c"  ? selftest_lib14c
                                         : o.selftest == "preset_preview" ? selftest_preset_preview
                                         : o.selftest == "ai"      ? selftest_ai
                                         : o.selftest == "vcopy"   ? selftest_vcopy
                                         : o.selftest == "remove"  ? selftest_remove
                                         : o.selftest == "relink" || o.selftest == "relink_design" ? selftest_relink
                                         : o.selftest == "search" || o.selftest == "search_design" ? selftest_search
                                         : o.selftest == "import" || o.selftest == "import_design" ? selftest_import
                                         : o.selftest == "metadata" || o.selftest == "metadata_design" ? selftest_metadata
                                         : o.selftest == "wbpick"  ? selftest_wbpick
                                         : o.selftest == "m7j"     ? selftest_m7j
                                         : o.selftest == "crop"    ? selftest_crop
                                         : o.selftest == "ux3"     ? selftest_ux3
                                         : o.selftest == "masks" || o.selftest == "masks_design" || o.selftest == "mask_brush" ? selftest_masks
                                         : o.selftest == "scene"   ? selftest_scene
                                         : o.selftest == "sharpen" ? selftest_sharpen
                                         : o.selftest == "lens"    ? selftest_lens
                                         : o.selftest == "lens20b" ? selftest_lens20b
                                         : o.selftest == "lensjump" ? selftest_lensjump
                                         : o.selftest == "transform" ? selftest_transform
                                         : o.selftest == "upright" ? selftest_upright
                                         : o.selftest == "m7k2"    ? selftest_m7k2
                                         : o.selftest == "export_dialog" ? selftest_export_dialog
                                         : o.selftest == "export_batch" ? selftest_export_batch
                                         : o.selftest == "m7b2"    ? selftest_m7b2
                                         : o.selftest == "start"   ? selftest_start
                                         : o.selftest == "compare" ? selftest_compare
                                                                   : nullptr;
    if (!test) {
        print_line("selftest-" + o.selftest + ": not available in this build", o.report);
        return 1;
    }
    try {
        // P9-R16 (F1): a data folder anywhere but under the build tree (the folder holding CMakeCache.txt above the
        // exe), through a link, near the app's own data or near a photo, folder, --out or --report argument is refused
        // before any window, lock or file read; an accepted one holds only what clean_data_dir deletes, start and end.
        // P9-R26: it is a test catalog (*.otaru), and the user's default catalog counts as an argument.
        const std::filesystem::path root = build_root();
        if (!o.data_dir.empty()) {
            std::vector<std::filesystem::path> args = o.photos;
            for (const std::filesystem::path& p :
                 {o.photo, o.photo2, o.out, o.report, o.folder, default_catalog_path(documents_folder())})
                if (!p.empty()) args.push_back(p);
            if (const std::string why = catalog_dir_refusal(o.data_dir, root, args); !why.empty()) {
                print_line("selftest-" + o.selftest + ": data-dir refused: " + why, o.report);
                return 1;
            }
        }
        if (!claim_selftest_lock()) {   // before any window, Vulkan or RAW work
            print_line("selftest-" + o.selftest + ": busy: another OTARU self-test is running", o.report);
            return 3;
        }
        if (!o.data_dir.empty()) clean_data_dir(o.data_dir, root);
        const int result = test(o);
        if (!o.data_dir.empty()) clean_data_dir(o.data_dir, root);
        return result;
    } catch (const std::exception& e) {
        print_line("selftest-" + o.selftest + ": error: " + e.what(), o.report);
        return 1;
    }
}

}  // namespace otaru::app
