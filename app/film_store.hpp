#pragma once
// The film thumbnails' disk folder (plan 14b task 2, P14b-R6): <catalog>\previews\film\<first 2 hex>\<16 hex>.jpg, JPEG 85
// at ThumbCache::kLongSide, written through a temp name and a rename, pruned to 3/4 of 500 MiB oldest-used first.
// Qt-free, no window. Threads: every function may be called from any thread (writes are atomic renames).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string_view>

#include "app/thumbs.hpp"

namespace otaru::app {

// The prune both disk caches use: the files of `dir` (and below it when `recursive`) with this extension (".jpg") are summed; over
// limit_bytes the least recently used (oldest last-write time) are deleted until the sum is <= 3/4 of the limit. Returns the bytes
// after (0 for a folder that is not there). Other files and folders are never touched. Any thread.
// A symbolic link or a junction. The caches' walks never enter one: a catalog somebody sent could lead them to the user's own files.
bool is_link(const std::filesystem::path& p);
uint64_t prune_cache(const std::filesystem::path& dir, bool recursive, uint64_t limit_bytes, std::string_view extension);

class FilmStore {   // the folder is made at the first write and may not exist; an empty path is a store that never has anything
public:
    static constexpr uint64_t kLimitBytes = 500ull << 20;   // P14b-R6
    static constexpr int kPruneEvery = 200;                 // writes between two prunes
    using Clock = std::filesystem::file_time_type::clock;
    // limit / now: tests (a small limit; a clock for the once-a-day "last used" touch).
    explicit FilmStore(std::filesystem::path dir, uint64_t limit = kLimitBytes, std::function<Clock::time_point()> now = {});

    // nullopt: not there or unreadable (a broken file is deleted). A hit older than a day (by the file's last-write time,
    // which stands for "last used") is touched, so a read keeps the file from being pruned.
    std::optional<Thumb> read(uint64_t key);
    // JPEG written to a temp name in the folder and renamed over the file. std::runtime_error on any failure (the caller
    // keeps the picture in memory); no temp file is left. prune() every kPruneEvery writes, unless !auto_prune (the caller
    // prunes on a thread of its own: FilmThumbs does, so the UI thread never walks the folder).
    void write(uint64_t key, const Thumb& t, bool auto_prune = true);
    // Over the limit: the least recently used files are deleted until the sum is <= 3/4 of the limit. Returns the bytes after
    // (0 for a folder that is not there).
    uint64_t prune();
    uint64_t bytes() const;   // the sum of the files' sizes (walks the folder)
    std::filesystem::path path_of(uint64_t key) const;

private:
    const std::filesystem::path dir_;
    const uint64_t limit_;
    const std::function<Clock::time_point()> now_;
    std::atomic<int> writes_{0};
    std::mutex prune_mu_;
};

}  // namespace otaru::app
