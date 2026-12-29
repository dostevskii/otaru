#pragma once
// The folder index (plan 14c task 5, P14c-R10): the headers of the RAWs of a folder (capture time, size, camera, lens,
// exposure), read once through raw::read_header (no unpack, no decode) and kept in <catalog>\library\index\<folder hash>.json,
// one shard per folder, so a capture-time sort needs the files only the first time. An entry holds only while the photo's
// size and mtime are the ones it was indexed with. Qt Core + raw; no window.
//
// Threads: want() starts the readers (the first call, and as many as it needs); get(), progress() and busy() may be called
// from any thread and never wait for a read (they take the state's mutex for a moment only). on_progress and on_done run on a
// reader thread, outside every lock, and must only post to the UI thread. Set them before the first want() and never again.
// ~FolderIndex stops the readers after the photo each is reading, joins them, and writes what was read; it calls nothing.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/library.hpp"
#include "raw/raw_decode.hpp"

class QThread;

namespace otaru::app {

struct IndexEntry {
    PhotoRef photo;   // size and mtime as indexed
    std::string taken, subsec;   // "YYYY-MM-DD HH:MM:SS", "382"; empty: not in the file
    int flip = 0, width = 0, height = 0;
    std::string make, model, lens;
    double exposure_s = 0, f_number = 0, focal_mm = 0;
    int iso = 0;
    // -1: no time (taken empty, malformed or a clock never set); else days since 1970-01-01 * 86'400'000 + the time of day in
    // ms + the subsec's first 3 digits as ms (UTC-naive: the camera's clock as it was)
    int64_t taken_ms() const;
};

// The entry FolderIndex::work makes from a header (plan 28: moved out of work(), unchanged); relink reads candidates through it too.
IndexEntry index_entry_of(const PhotoRef& ref, const raw::RawHeader& h);

class FolderIndex {
public:
    using Reader = std::function<raw::RawHeader(const std::filesystem::path&)>;
    // dir: <catalog>\library\index (made when the first shard is written; empty: memory only). `reader` is the test's hook; the default is
    // raw::read_header. No thread runs before the first want().
    explicit FolderIndex(std::filesystem::path dir, Reader reader = nullptr);
    ~FolderIndex();
    FolderIndex(const FolderIndex&) = delete;
    FolderIndex& operator=(const FolderIndex&) = delete;

    // The entry of the photo when its folder's shard holds it with the same size and mtime (the shard is loaded from disk on
    // the first ask about a folder); else nullopt.
    std::optional<IndexEntry> get(const PhotoRef& photo) const;

    // Reads the headers of the photos not indexed yet (stale ones too). foreground: 2 threads at normal priority, else 1 at
    // lowest priority. A want while the readers are busy replaces the queue (the photo being read is finished and kept; the
    // replaced want's on_done does not run). on_progress() at most 10 times a second; on_done() once when the queue is
    // empty and the shards are written (at once, from this call, when there was nothing to read). A shard is written every
    // 500 entries and at the end. A file that cannot be read is no entry and counts as done.
    void want(const std::vector<PhotoRef>& photos, bool foreground);
    std::pair<size_t, size_t> progress() const;   // (done, total) of the current want
    bool busy() const;                            // readers are at work
    std::function<void()> on_progress, on_done;

private:
    struct Shard;
    Shard& shard_of(const std::filesystem::path& folder) const;   // m_ held
    void work();
    void flush_all();   // the dirty shards, the oldest snapshot first; never holds m_ while writing

    std::filesystem::path dir_;
    Reader reader_;
    mutable std::mutex m_;   // everything below
    mutable std::map<std::wstring, std::unique_ptr<Shard>> shards_;   // by the folder's text as the photos give it
    struct Job {
        uint64_t gen = 0;
        std::vector<PhotoRef> todo;
        size_t next = 0, done = 0;
        bool finished = true;
    } job_;
    int active_ = 0;   // reader threads that have not left their loop
    bool stopping_ = false;
    size_t since_write_ = 0;
    int64_t last_progress_ms_ = 0;
    std::vector<std::unique_ptr<QThread>> threads_;
    std::mutex write_m_;   // one shard write at a time, so a later snapshot is never overwritten by an earlier one
};

}  // namespace otaru::app
