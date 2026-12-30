#pragma once
// The thumbnail cache (plan 9 task 3, P9-R8): a memory LRU of upright BGRA thumbnails, a JPEG disk cache
// <dir>\<photo_key>.jpg (pruned to kDiskLimitBytes every kPruneEvery writes, plan 14c task 8), and low-priority worker threads fed by a wish list (the visible cells first).
// No folder is made ahead: only what is wanted. Qt Core only, no window.
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/library.hpp"

class QThread;

namespace otaru::app {

struct Thumb {   // an upright picture or the reason there is none
    int width = 0, height = 0;
    std::vector<uint8_t> bgra;   // width*height*4, B,G,R,A, sRGB
    std::wstring error;          // empty when there is a picture
};

// The picture <-> JPEG 85 on disk (the thumbnail cache's and the film folder's files). Both throw (std::exception) on a failure;
// the folder of `file` must exist, `file` must not (wic::write_file's rule). Not on a COM apartment: each call sets COM up.
void write_thumb_jpeg(const std::filesystem::path& file, const Thumb& t);
Thumb read_thumb_jpeg(const std::filesystem::path& file);

class ThumbCache {
public:
    // kWorkers: four half-size or JPEG decodes at once. Owner 2026-12-07, measured on 20 DNGs without a preview (05e49e1): one at a
    // time saved 27-30 % of the peak but filled 3.2x slower, so four stay and plan 17d slimmed each half-size decode instead (measured
    // 201.8 MiB at 51 MP, raw::decode_half; the target was 300 MB).
    static constexpr int kLongSide = 404, kWorkers = 4, kJpegQuality = 85;
    // A thumbnail's long side: kLongSide, but a portrait is kLongSide wide (owner 2026-12-30: sharp in the masonry's columns)
    static int long_side(int upright_w, int upright_h);
    // A portrait from before that, kLongSide high: read from disk it counts as not there and is made again
    static bool outdated(const Thumb& t) { return t.height == kLongSide && t.width < t.height; }
    static constexpr size_t kMemoryBytes = size_t(256) << 20;
    static constexpr size_t kFilmMemoryBytes = size_t(128) << 20;   // the film layer's own LRU (P14b-R6)
    static constexpr uint64_t kDiskLimitBytes = 300ull << 20;       // P14c-R15: the embedded pictures' folder (not previews\film)
    static constexpr int kPruneEvery = 200;                         // disk writes between two prunes
    // On the worker threads, several at once. Empty: raw::read_thumbnail(path, kLongSide, true); a throw becomes the error.
    using Make = std::function<Thumb(const PhotoRef&)>;
    using KeyFn = std::function<void(const std::string&)>;

    // dir: the disk cache, made at the first write; empty: memory only. on_ready(key): on a worker thread, once per
    // finished photo (picture or error), must return at once. on_start(key): on a worker thread as a photo starts
    // (self-tests only, F10). Both may be called until the destructor returns, never after. A callback never blocks
    // on the UI thread (no Qt::BlockingQueuedConnection; post with Qt::QueuedConnection): ~ThumbCache may run on the UI
    // thread and waits for the workers. If a callback throws, the worker goes on; a photo whose on_start threw is
    // not made (a later want makes it). put_film / drop_film (and a film picture pushed out of its LRU) also call on_ready(key), on the
    // calling thread (the UI thread's, or the film worker's).
    ThumbCache(std::filesystem::path dir, KeyFn on_ready, Make make = {}, size_t memory_bytes = kMemoryBytes,
               int workers = kWorkers, KeyFn on_start = {}, size_t film_bytes = kFilmMemoryBytes,
               uint64_t disk_limit = kDiskLimitBytes);
    ~ThumbCache();   // drops what has not started, lets the running ones finish (no on_ready), joins
    ThumbCache(const ThumbCache&) = delete;
    ThumbCache& operator=(const ThumbCache&) = delete;

    // UI thread. Most wanted first; replaces the previous list. Photos in memory or being made are left out.
    void want(std::vector<PhotoRef> photos);
    // The film picture when there is one (P14b-R2), else the embedded one; nullptr until made; marks it most recently used.
    // The thumbnail stays valid after the cache is gone.
    std::shared_ptr<const Thumb> get(const std::string& key);
    size_t memory_bytes() const;   // the BGRA bytes held (the embedded layer's)
    // The film layer (P14b-R2, R6): a second LRU of its own (film_bytes; the newest always stays; never touches the embedded
    // layer). put_film replaces the photo's film picture, drop_film removes it (get() gives the embedded one again).
    // on_ready(key) after each change, outside the lock.
    void put_film(const std::string& photo_key, std::shared_ptr<const Thumb> t);
    void drop_film(const std::string& photo_key);
    bool has_film(const std::string& photo_key) const;
    size_t film_bytes() const;   // the BGRA bytes held by the film layer

private:
    struct Job {
        PhotoRef photo;
        std::string key;
    };
    struct Entry {
        std::shared_ptr<const Thumb> thumb;
        std::list<std::string>::iterator pos;   // in lru_
    };
    void run();
    void evict_film_locked(std::vector<std::string>& dropped);
    Thumb make_one(const Job& j) const;

    const std::filesystem::path dir_;
    const KeyFn on_ready_, on_start_;
    const Make make_;
    const size_t capacity_, film_capacity_;
    const uint64_t disk_limit_;
    mutable std::atomic<int> disk_writes_{0};   // a worker prunes <dir> (top level, .jpg only) at every kPruneEvery-th write
    mutable std::mutex mu_;   // guards everything below but threads_
    std::condition_variable cv_;
    std::deque<Job> wanted_;
    std::unordered_set<std::string> running_;
    std::list<std::string> lru_;   // most recently used first
    std::unordered_map<std::string, Entry> memory_;
    size_t bytes_ = 0;
    std::list<std::string> film_lru_;   // the film layer, most recently used first
    std::unordered_map<std::string, Entry> film_;   // Entry::pos is in film_lru_
    size_t film_bytes_ = 0;
    bool stop_ = false;
    std::vector<std::unique_ptr<QThread>> threads_;   // last: started once everything above exists
};

}  // namespace otaru::app
