#include "app/thumbs.hpp"

#include <QThread>

#include <chrono>
#include <exception>
#include <system_error>
#include <utility>

#include "app/film_store.hpp"
#include "app/strings.hpp"
#include "export/image_writer.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {
namespace {

Thumb thumb_of(raw::Preview p) {
    Thumb t;
    t.width = p.width;
    t.height = p.height;
    t.bgra = std::move(p.bgra);
    return t;
}

// Best effort: a failed write (folder, disk full, the file already there, a stale WIC temp) leaves the memory copy only.
void write_jpeg(const std::filesystem::path& file, const Thumb& t) {
    try {
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        write_thumb_jpeg(file, t);
    } catch (const std::exception&) {
    }
}

}  // namespace

void write_thumb_jpeg(const std::filesystem::path& file, const Thumb& t) {
    std::vector<uint8_t> bgr(t.bgra.size() / 4 * 3);
    for (size_t i = 0, n = bgr.size() / 3; i < n; ++i)
        for (int c = 0; c < 3; ++c) bgr[i * 3 + c] = t.bgra[i * 4 + c];
    wic::Options o;
    o.container = wic::Container::Jpeg;
    o.quality = ThumbCache::kJpegQuality;
    wic::write_file(file, bgr.data(), bgr.size(), t.width, t.height, o);
}

int ThumbCache::long_side(int upright_w, int upright_h) { return raw::portrait_long_side(upright_w, upright_h, kLongSide); }

Thumb read_thumb_jpeg(const std::filesystem::path& file) { return thumb_of(raw::read_jpeg(file)); }

ThumbCache::ThumbCache(std::filesystem::path dir, KeyFn on_ready, Make make, size_t memory_bytes, int workers,
                       KeyFn on_start, size_t film_bytes, uint64_t disk_limit)
    : dir_(std::move(dir)), on_ready_(std::move(on_ready)), on_start_(std::move(on_start)), make_(std::move(make)),
      capacity_(memory_bytes), film_capacity_(film_bytes), disk_limit_(disk_limit) {
    for (int i = 0; i < workers; ++i) {
        // Nothing leaves a lambda Qt calls. run() catches each photo's throws; one while taking a job (bad_alloc) ends
        // only that worker.
        threads_.emplace_back(QThread::create([this] {
            try {
                run();
            } catch (...) {
            }
        }));
        threads_.back()->start(QThread::LowPriority);
    }
}

ThumbCache::~ThumbCache() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;   // a worker takes nothing more from wanted_
    }
    cv_.notify_all();
    for (auto& t : threads_) t->wait();
}

void ThumbCache::want(std::vector<PhotoRef> photos) {
    std::vector<std::string> keys;
    keys.reserve(photos.size());
    for (const auto& p : photos) keys.push_back(photo_key(p));   // outside the lock
    {
        std::lock_guard lk(mu_);
        std::deque<Job> next;
        std::unordered_set<std::string> seen;
        for (size_t i = 0; i < photos.size(); ++i)
            if (!memory_.contains(keys[i]) && !running_.contains(keys[i]) && seen.insert(keys[i]).second)
                next.push_back(Job{std::move(photos[i]), std::move(keys[i])});
        wanted_.swap(next);
    }
    cv_.notify_all();
}

std::shared_ptr<const Thumb> ThumbCache::get(const std::string& key) {
    std::lock_guard lk(mu_);
    if (const auto f = film_.find(key); f != film_.end()) {
        film_lru_.splice(film_lru_.begin(), film_lru_, f->second.pos);
        return f->second.thumb;
    }
    const auto it = memory_.find(key);
    if (it == memory_.end()) return nullptr;
    lru_.splice(lru_.begin(), lru_, it->second.pos);
    return it->second.thumb;
}

size_t ThumbCache::memory_bytes() const {
    std::lock_guard lk(mu_);
    return bytes_;
}

size_t ThumbCache::film_bytes() const {
    std::lock_guard lk(mu_);
    return film_bytes_;
}

bool ThumbCache::has_film(const std::string& photo_key) const {
    std::lock_guard lk(mu_);
    return film_.contains(photo_key);
}

// The oldest film pictures out while over the capacity, the newest always stays; their keys go to `dropped`.
void ThumbCache::evict_film_locked(std::vector<std::string>& dropped) {
    while (film_bytes_ > film_capacity_ && film_lru_.size() > 1) {
        const auto old = film_.find(film_lru_.back());
        film_bytes_ -= old->second.thumb->bgra.size();
        dropped.push_back(film_lru_.back());
        film_.erase(old);
        film_lru_.pop_back();
    }
}

void ThumbCache::put_film(const std::string& photo_key, std::shared_ptr<const Thumb> t) {
    if (!t) return;
    std::vector<std::string> changed{photo_key};
    {
        std::lock_guard lk(mu_);
        if (const auto old = film_.find(photo_key); old != film_.end()) {
            film_bytes_ -= old->second.thumb->bgra.size();
            film_lru_.erase(old->second.pos);
            film_.erase(old);
        }
        film_bytes_ += t->bgra.size();
        film_lru_.push_front(photo_key);
        film_.emplace(photo_key, Entry{std::move(t), film_lru_.begin()});
        evict_film_locked(changed);
    }
    if (on_ready_)
        for (const auto& k : changed) on_ready_(k);
}

void ThumbCache::drop_film(const std::string& photo_key) {
    {
        std::lock_guard lk(mu_);
        const auto it = film_.find(photo_key);
        if (it == film_.end()) return;
        film_bytes_ -= it->second.thumb->bgra.size();
        film_lru_.erase(it->second.pos);
        film_.erase(it);
    }
    if (on_ready_) on_ready_(photo_key);
}

void ThumbCache::run() {
    const raw::ComApartment com;   // F24: one apartment for every decode and write on this thread
    for (;;) {
        Job j;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !wanted_.empty(); });
            if (stop_) return;
            j = std::move(wanted_.front());
            wanted_.pop_front();
            running_.insert(j.key);
        }
        try {
            if (on_start_) on_start_(j.key);
            auto t = std::make_shared<const Thumb>(make_one(j));
            const size_t n = t->bgra.size();
            {
                std::lock_guard lk(mu_);
                running_.erase(j.key);
                if (stop_) return;
                // want() never queues a key in memory or running, so the key is new here.
                lru_.push_front(j.key);
                try {
                    memory_.emplace(j.key, Entry{std::move(t), lru_.begin()});
                } catch (...) {
                    lru_.pop_front();   // lru_ and memory_ keep the same keys
                    throw;
                }
                bytes_ += n;
                while (bytes_ > capacity_ && lru_.size() > 1) {   // the newest always stays
                    const auto old = memory_.find(lru_.back());
                    bytes_ -= old->second.thumb->bgra.size();
                    memory_.erase(old);
                    lru_.pop_back();
                }
            }
            if (on_ready_) on_ready_(j.key);
        } catch (...) {
            // A callback or the bookkeeping threw (bad_alloc): the photo is no longer running, so a later want() asks
            // for it again; the worker goes on.
            std::lock_guard lk(mu_);
            running_.erase(j.key);
        }
    }
}

// The disk copy if there is one and it reads, else made (and written when it was not on disk). Any std::exception
// (RawError, bad_alloc, ...) becomes the error: nothing leaves the worker.
Thumb ThumbCache::make_one(const Job& j) const {
    const std::filesystem::path file = dir_.empty() ? std::filesystem::path() : dir_ / (j.key + ".jpg");
    std::error_code ec;
    bool on_disk = !file.empty() && std::filesystem::exists(file, ec);
    try {
        if (on_disk) {
            try {
                Thumb t = read_thumb_jpeg(file);
                if (outdated(t)) {   // on_disk stays true when it cannot be removed: then memory only, as F24
                    on_disk = !std::filesystem::remove(file, ec);
                    throw std::runtime_error("outdated");
                }
                std::error_code e;   // a hit older than a day is touched (its last-write time is "last used"): a read keeps it from the prune
                const auto now = std::filesystem::file_time_type::clock::now();
                const auto used = std::filesystem::last_write_time(file, e);
                if (!e && now - used > std::chrono::hours(24)) std::filesystem::last_write_time(file, now, e);
                return t;
            } catch (const std::exception&) {
                // F24: an unreadable cached file is made again, memory only; the file stays as it is (an outdated one is replaced)
            }
        }
        Thumb t = make_ ? make_(j.photo) : thumb_of(raw::read_thumbnail(j.photo.path, kLongSide, true));
        if (!file.empty() && !on_disk && t.error.empty()) {
            write_jpeg(file, t);
            // a worker thread, never the UI's; the film folder is a subfolder, so the top level only
            if (disk_writes_.fetch_add(1) % kPruneEvery == kPruneEvery - 1) prune_cache(dir_, false, disk_limit_, ".jpg");
        }
        return t;
    } catch (const std::exception& e) {
        Thumb t;
        t.error = widen(e.what());
        return t;
    }
}

}  // namespace otaru::app
