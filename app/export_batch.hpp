#pragma once
// Plan 31 task 1: the plan of an export of many photos - each photo's settings (R4), its name (R5), the same-name rules (R6) and the memory charge
// (R10). Pure: no window, no GPU; files are looked at and records read, nothing is written.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/edits.hpp"
#include "app/export_ui.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/metadata_store.hpp"
#include "app/platform.hpp"   // PcMemory
#include "engine/settings.hpp"

namespace otaru::app {

struct BatchPhoto {                          // what the window hands over, in run order
    PhotoRef photo;
    std::optional<RenderSettings> shown;     // the open photo's settings as on screen; nullopt: from its record
    PhotoMetadata metadata;
};
struct BatchItem {
    PhotoRef photo;
    RenderSettings settings;                 // as the photo's open would render it (auto_exposure = the app's switch)
    bool meter = false;                      // ae_ev is to be metered from the decode (never saved)
    PhotoMetadata metadata;
    std::filesystem::path path;              // where it goes; unique in the run once names are decided
    bool clash = false;                      // `path` is on the disk already, and no photo before it in the run wants that name
    Collision decided = Collision::NewName;  // never Ask; NewName too when another name was given, or an Overwrite found nothing at `path`
    std::wstring failed;                     // not empty: not exported, and why
};
struct BatchSources {                        // called on the preparing thread only
    std::function<std::optional<PhotoRecord>(const PhotoRef&)> record;   // may throw RecordError
    std::function<ExifSummary(const PhotoRef&)> exif;                    // read_header's; called only when the template has {date}
    bool auto_exposure = false;                                          // the app's switch
};
// The settings an open of `ref` would show: its record's current ones, or (no record) the defaults with the photo's own seeds, automatic.
RenderSettings batch_settings(const std::optional<PhotoRecord>& r, const PhotoRef& ref, bool auto_exposure, bool& meter);
// The names taken in one run, case folded. claim(): the path to use for `wanted`: a name of this run is never given twice (always the next -2,
// -3 ...), an existing file goes by `decided`. A name of the run spelled another way (a mapped drive, a junction, a "\.\") is the run's name too,
// once its folder is there: found by the file name and fs::equivalent of the folders. Any thread.
class RunNames {
public:
    // is_original: BatchRun's (any thread), never MainWindow::is_original (the UI thread's)
    explicit RunNames(std::function<bool(const std::filesystem::path&)> is_original);
    CollisionTarget claim(const std::filesystem::path& wanted, Collision decided);    // Ask: std::invalid_argument
    CollisionTarget reclaim(const std::filesystem::path& mine, Collision decided);    // on the writer: `mine` was claimed by the caller
    bool is_original(const std::filesystem::path& p) const;                           // the predicate given (false when none)

private:
    CollisionTarget take(const std::filesystem::path& wanted, Collision decided, const std::wstring& own);   // own: the caller's folded name, or ""
    const std::function<bool(const std::filesystem::path&)> is_original_;
    std::mutex mu_;                               // guards names_, files_
    std::unordered_set<std::wstring> names_;      // the whole paths given, case folded
    std::unordered_multimap<std::wstring, std::filesystem::path> files_;   // the same paths by their file name, case folded
};
// One item per photo: files looked at, records read, wanted paths made, `clash` set. progress (done) after each photo; stop ends early (the
// photos not reached are not in the answer: the run is being cancelled).
std::vector<BatchItem> prepare_batch(const std::vector<BatchPhoto>&, const ExportSettings&, const BatchSources&,
                                     const std::atomic<bool>& stop, const std::function<void(size_t)>& progress);
// Every `path` claimed in run order (decided set in each item). Skip of a clash: `skip` true in the answer, the item keeps its path. A failed item
// claims nothing; an item whose name cannot be had gets `failed`.
std::vector<bool> decide_names(std::vector<BatchItem>&, RunNames&);   // true: skipped
bool decide_name(BatchItem&, RunNames&);                              // one item of it (a run stops between two)
// R10: the bytes one photo holds from its decode to its file: w x h decoded, render its render's size (geometry_size: cropped, turned), out the
// file's (as render: not resized).
uint64_t batch_charge(int w, int h, PxSize render, std::pair<int, int> out);
// Task 5 (owner 2026-12-22): a run uses what the PC has and never freezes it. The numbers were measured on 24 hardware threads, 32 GB and a
// 12 GB GPU.
// Decoders, by hardware threads (0: not known): all but two, 2 to 8. A decode takes 2 to 5 times as long as its render: with 8 the render thread has
// work nearly all the time up to 33 MP, and 10 gave nothing more. Above that (and X-Trans: 11 times) this PC's free memory is what limits
int batch_decoders(unsigned threads);
// Writers: 2 keep up with JPEG and TIFF; a PNG's compression takes as long as a decode: as many as decoders
int batch_writers(ImageFormat format, int decoders);
// The bytes a run's photos may take from now on. Left to Windows, the other programs and the photo being edited: of the RAM an eighth, at least
// 2 GiB; of the commit limit (RAM + page file; GPU memory counts there too) 2 GiB: past it every program's allocations fail.
// gpu_to_come: what the run's pipeline has not taken yet of it (batch_gpu_bytes)
uint64_t batch_memory_room(const PcMemory& now, uint64_t gpu_to_come);
// A new photo, of `most` at one time (each worker's and the one on the GPU). room: batch_memory_room's, asked again for each photo. held_bytes are
// counted though part of them is gone from `room` already: the rest is still to come. held_photos == 0: always
bool batch_admits(uint64_t held_bytes, int held_photos, uint64_t charge, int most, uint64_t room);
// R9: the most GPU memory OTARU may use while a run has a pipeline of its own; past it that pipeline is let go. Two limits, each with a part left free
// (at least kGpuHeadroom); the smaller one holds.
// budget (Context::memory_budget's), less a quarter: it does not go down by what other programs hold (11,316 of 12,288 MiB with 2,258 in use by the
// desktop), and this PC nearly froze when OTARU used 9.2 GB. card, less what the others hold (gpu::Context::card; nullopt: not known) and a sixth of the rest: on
// this PC alone the two are about the same
uint64_t batch_gpu_limit(uint64_t budget, uint64_t card, std::optional<uint64_t> others);
// The most GPU bytes a photo of `pixels` (its cropped input) takes with s: batch_render's bytes_per_px + 10 %. Measured: with two mists and everything
// else on (masks, Dehaze, noise reduction, sharpening, Clarity) 168 B a pixel + 360 MB, without a mist 139 B a pixel + 160 MB, with none of them 120 B
// a pixel. The file's size does not matter: enlarging is done on the CPU
uint64_t batch_gpu_bytes(uint64_t pixels, const RenderSettings& s);
// R15: a run's seconds without those the screen's jobs held it back: the time since the last sample counts as the last sample said.
class BusyClock {
public:
    explicit BusyClock(std::chrono::steady_clock::time_point start) : last_(start) {}
    void sample(std::chrono::steady_clock::time_point now, bool held_back) {
        if (!held_) seconds_ += std::chrono::duration<double>(now - last_).count();
        last_ = now, held_ = held_back;
    }
    double seconds() const { return seconds_; }

private:
    std::chrono::steady_clock::time_point last_;
    bool held_ = false;
    double seconds_ = 0;
};
std::optional<double> batch_seconds_left(size_t done, size_t total, double busy_seconds);   // nullopt under 5 photos done

}  // namespace otaru::app
