#pragma once
// Plan 31 task 3: an export of many photos while it runs (R10, R11, R13, R14): decoders, the GPU thread's Batch jobs, writers, one memory
// limit over the three, all by what the PC has (task 5: batch_decoders, batch_writers, batch_memory_room). No window, no GPU of its own: the
// render thread is behind BatchHooks.
//
// The rules it holds:
// - every photo ends in exactly one count: written + skipped + failed.size() + not_done == total;
// - a photo's charge (batch_charge) is taken before its decode, in run order, and given back when the last thing that holds it is gone: its
//   file written, an error, or a Batch job that was destroyed unrun. So a dropped job never holds a run up;
// - the PC's free memory is asked for each photo: short of it no new one starts until one is written; with none in flight one always does;
// - a Batch job that is destroyed without an answer while nobody has cancelled means that no GPU is there any more: the run stops (GpuEnded);
// - the names are decided on a run's own thread (decide_name, every photo before the first decode) and asked again right before each write;
// - after cancel() no new decode starts, waiting jobs are dropped, a file being written is taken back (write_export).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/export_batch.hpp"
#include "app/export_ui.hpp"
#include "app/schedule.hpp"
#include "app/watermark.hpp"
#include "engine/baked.hpp"
#include "raw/raw_decode.hpp"

class QThread;

namespace otaru::app {

inline constexpr uint64_t kDiskFullBytes = uint64_t(64) << 20;    // R14: a failed write with less than this free stops the run
// ... or, for a TIFF or PNG, with less than its w x h pixels take uncompressed: its half file is gone by then, so that much was not there
uint64_t disk_full_bytes(const ExportSettings& es, int w, int h);
// OpenMP threads of one decoder: one; an X-Trans file a quarter of the PC's, 1 to 8 (15 s on one thread). The pixels are the same on any number
int batch_decode_threads(bool xtrans, unsigned hardware_threads);
// `folder` (full_path's) without its "." and ".."
std::filesystem::path plain_folder(const std::filesystem::path& folder);

enum class BatchStop : uint8_t { Finished, Cancelled, DiskFull, GpuEnded };   // GpuEnded: a job went unanswered, nobody had cancelled
struct BatchFailure {
    PhotoRef photo;
    std::wstring why;
};
struct BatchResult {
    BatchStop stop = BatchStop::Finished;    // Finished too when a cancel came after the last photo
    size_t total = 0, written = 0, skipped = 0, not_done = 0;   // written + skipped + failed.size() + not_done == total
    std::vector<BatchFailure> failed;        // in run order
    std::filesystem::path first;             // the first photo's file that was written (run order); empty: none
    std::vector<std::filesystem::path> files;   // plan 33: one for each item, in run order: its file; empty: not written
    double ms = 0;
};
struct BatchProgress {
    size_t done = 0, total = 0;              // done: written, skipped or failed
    std::filesystem::path file;              // the photo a decoder took last
    std::optional<double> seconds_left;      // nullopt: not known yet (batch_seconds_left; skipped photos and the time held back do not count)
    bool waiting = false;                    // the screen's jobs hold the run back
};
struct BatchHooks {   // called with no lock held (memory apart)
    std::function<std::shared_ptr<const LoadedPhoto>(const PhotoRef&)> decode;      // a decoder; may throw. Empty: raw::decode_as_shot
    std::function<raw::RawInfo(const PhotoRef&)> info;                              // a decoder; may throw. Empty: raw::read_info
    std::function<void(Job&&)> post;                                                // a decoder. The app: RenderThread::post
    std::function<void()> drop;                                                     // a writer, once, when nothing is posted any more. The app: RenderThread::drop_batches
    std::function<bool()> editing;                                                  // progress()'s thread. True: the screen's jobs hold the run back. May be empty
    std::function<uint64_t(const std::filesystem::path&)> free_space;               // any worker: the bytes free where that folder is. Empty: std::filesystem::space
    unsigned cores = 0;                                                             // tests; 0: the PC's hardware threads
    std::function<PcMemory()> memory;                                               // a decoder, with the lock held: returns at once. Empty: pc_memory
    std::function<void(const std::filesystem::path&)> on_written;                   // a writer; tests: may delete the file. May be empty
    std::function<void()> on_done;                                                  // a writer, once, result() is set; it must not destroy the run. May be empty
};

class BatchRun {
public:
    // Starts at once. items: prepare_batch's (names not decided yet, no Collision::Ask). gamut: the open catalog's when Export was pressed.
    // baked and what the hooks reach must outlive the run: destroy it before the RenderThread. is_original (any thread, asked live: at the claim,
    // before the write and before the swap): true when the copy of OriginalPaths made at the start OR the live one has the path - the copy alone
    // misses a photo added during the run, the live one alone those of a catalog closed meanwhile. Never MainWindow::is_original (the UI thread's).
    BatchRun(std::vector<BatchItem> items, const ExportSettings& es, const ExportWatermark& watermark, std::shared_ptr<const WatermarkPng> watermark_png,
             OutputGamut gamut, const Baked& baked, std::function<bool(const std::filesystem::path&)> is_original, BatchHooks hooks);
    ~BatchRun();                             // cancel() and join: waits for a running decode, GPU job and write
    BatchRun(const BatchRun&) = delete;
    BatchRun& operator=(const BatchRun&) = delete;
    void cancel();                           // any thread; returns at once
    BatchProgress progress() const;          // any thread; asked regularly (the window's timer), so that the time held back is seen
    std::optional<BatchResult> result() const;   // set once every photo's work is over and drop has returned
    uint64_t peak_charge() const;            // tests: the most bytes charged at one time

private:
    struct State;
    struct Ticket;
    std::shared_ptr<State> s_;               // the workers' and the tickets' too: a job destroyed late finds it
    std::vector<std::unique_ptr<QThread>> threads_;
};

}  // namespace otaru::app
