#pragma once
// Plan 31 task 2: the one way pixels become a file (Ctrl+E and an export of many photos): the resize, the watermark, the same-name rule asked
// again, the write and the swap, a cancel that leaves nothing half done. Any thread; no window, no GPU.
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "app/export_meta.hpp"
#include "app/export_ui.hpp"
#include "app/watermark.hpp"
#include "engine/baked.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

struct ExportDone {
    std::filesystem::path path;
    std::wstring error;      // empty: written (or cancelled); else the status line to show
    bool skipped = false;    // plan 30 R6: Skip of a file that was there: nothing written (error holds ErrorExportExists); path is the one that exists
    bool cancelled = false;  // plan 31 R13: stopped: no new file stays and an old one is untouched (error is empty)
    bool rendered = false;   // the export settings were rendered (the last full render was not reused)
    OutputGamut gamut = OutputGamut::Oklch;   // the output gamut its pixels were rendered in (P10-R2)
    double gpu_ms = 0;       // job taken -> pixels on the host
    double write_ms = 0;     // the writer thread's part
    double total_ms = 0;     // the job's event (the post) -> written or failed
};

struct ExportPixels {
    std::unique_ptr<float[]> rgb;            // w * h * 3, encoded in the file's colour space (file_space of the settings)
    int w = 0, h = 0;
    bool sized = false;                      // already the photo's size in the file (Keep grain size)
    size_t cap = 0;                          // floats allocated in rgb (0: w * h * 3): room to lay the photo into its border in place
    BorderSettings border;                   // plan 35: the film border write_export lays the photo into, and the film it is of
    std::string film;
};

struct ExportWrite {
    ExportPixels px;
    ExportSettings settings;                 // format, bits (file_bits), quality, resize, colour space (file_space)
    ExportMetaOut meta;
    ExportWatermark watermark;
    std::shared_ptr<const WatermarkPng> watermark_png;                       // null: no watermark
    std::function<CollisionTarget(const std::filesystem::path&)> target;     // the same-name rule, asked right before the write; may throw
    std::function<bool(const std::filesystem::path&)> is_original;           // may be empty; asked before the write and before the swap
    std::function<bool()> cancelled;                                         // may be empty; asked before the write and before the file stands
};

// Writes w.px to done.path as w.target decides it. Fills done.path (what was really written or would have been), skipped, cancelled, error and
// write_ms. Never throws. An existing file is replaced only through "<path>.otaru-replace" and replace_file (P8-R33); a photo of the library
// (is_original) never. Cancelled: no new file stays, an old file is untouched. The pixels are freed before it returns.
void write_export(ExportWrite&& w, const Baked& baked, ExportDone& done);

}  // namespace otaru::app
