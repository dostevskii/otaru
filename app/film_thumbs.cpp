#include "app/film_thumbs.hpp"

#include <QThread>

#include <algorithm>
#include <exception>
#include <limits>
#include <utility>

#include "app/film_key.hpp"
#include "app/library.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

bool film_gate_open(const FilmGate& g) {
    return !(g.slider_held || g.drag_waiting || g.export_waiting || g.load_waiting || g.library_busy || g.index_busy || g.catalog_switching);
}

namespace {
using namespace std::chrono_literals;
constexpr auto kTick = 50ms;   // a waiting worker looks again (may_run, a lost answer) this often while there is work
}  // namespace

FilmThumbs::FilmThumbs(ThumbCache& cache, FilmStore& store, Hooks hooks, std::chrono::milliseconds lost_after)
    : cache_(cache), store_(store), hooks_(std::move(hooks)), lost_after_(lost_after) {
    for (int i = 0; i < kDecodeWorkers; ++i) {
        // Nothing leaves a lambda Qt calls: a throw ends only that worker.
        threads_.emplace_back(QThread::create([this] {
            try {
                run();
            } catch (...) {
            }
        }));
        threads_.back()->start(QThread::LowestPriority);
    }
}

FilmThumbs::~FilmThumbs() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : threads_) t->wait();
}

size_t FilmThumbs::pending() const {
    std::lock_guard lk(mu_);
    return items_.size() + busy_.size() + ready_.size() + (in_flight_ ? 1 : 0);
}

bool FilmThumbs::stale(const std::string& pkey, uint64_t rev) const {
    std::lock_guard lk(mu_);
    const auto it = rev_.find(pkey);
    return (it == rev_.end() ? 0 : it->second) != rev;
}

void FilmThumbs::want(const std::vector<PhotoRef>& photos) {
    std::vector<Item> all;
    std::vector<bool> shown;   // already has its film picture (looked up outside mu_)
    all.reserve(photos.size());
    for (const auto& p : photos) {
        all.push_back(Item{p, photo_key(p)});
        shown.push_back(cache_.has_film(all.back().pkey));
    }
    {
        std::lock_guard lk(mu_);
        rank_.clear();
        for (size_t i = 0; i < all.size(); ++i) rank_.emplace(all[i].pkey, i);
        // a decoded job whose photo left the wish is dropped; its dirty mark stays (only a landed picture clears it), so the photo is
        // asked again when it returns
        std::erase_if(ready_, [&](const Ready& r) { return !rank_.contains(r.item.pkey); });
        std::set<std::string> held;
        for (const auto& r : ready_) held.insert(r.item.pkey);
        if (in_flight_) held.insert(in_flight_->job.item.pkey);
        std::deque<Item> next;
        for (size_t i = 0; i < all.size(); ++i) {
            const std::string& k = all[i].pkey;
            const auto cur = current_.find(k);
            if (failed_.contains(k) || unedited_.contains(k) || busy_.contains(k) || held.contains(k)) continue;
            if (shown[i] && cur != current_.end() && !dirty_.contains(k)) continue;   // changed() says when its key moves
            if (held.insert(k).second) next.push_back(std::move(all[i]));
        }
        items_.swap(next);
    }
    cv_.notify_all();
}

void FilmThumbs::changed(const std::vector<PhotoRef>& photos) {
    {
        std::lock_guard lk(mu_);
        std::vector<Item> add;
        std::set<std::string> keys;   // one pass over the queues, however many photos (a group of thousands)
        for (const auto& p : photos) {
            Item it{p, photo_key(p)};
            ++rev_[it.pkey];
            failed_.erase(it.pkey);
            unedited_.erase(it.pkey);
            dirty_.insert(it.pkey);
            // a worker on it requeues it when it finishes (finish()); an answer in flight is dropped when it arrives
            if (keys.insert(it.pkey).second && !busy_.contains(it.pkey)) add.push_back(std::move(it));
        }
        std::erase_if(items_, [&](const Item& x) { return keys.contains(x.pkey); });
        std::erase_if(ready_, [&](const Ready& r) { return keys.contains(r.item.pkey); });
        for (auto i = add.rbegin(); i != add.rend(); ++i) items_.push_front(std::move(*i));
    }
    cv_.notify_all();
}

void FilmThumbs::all_changed() {
    {
        std::lock_guard lk(mu_);
        std::set<std::string> keys;
        std::vector<Item> add;   // the jobs on their way: queued again (an answer in flight is dropped when it arrives, as in changed())
        for (const auto& [k, v] : current_) keys.insert(k);
        keys.insert(busy_.begin(), busy_.end());   // a worker on one finishes with the old key: finish() sees the new rev and requeues it
        for (auto& r : ready_) {
            keys.insert(r.item.pkey);
            add.push_back(std::move(r.item));
        }
        ready_.clear();
        if (in_flight_) {
            keys.insert(in_flight_->job.item.pkey);
            add.push_back(in_flight_->job.item);
        }
        for (const auto& k : keys) {
            ++rev_[k];
            dirty_.insert(k);
        }
        std::set<std::string> queued;
        for (const auto& it : add) queued.insert(it.pkey);
        std::erase_if(items_, [&](const Item& x) { return queued.contains(x.pkey); });
        for (auto i = add.rbegin(); i != add.rend(); ++i)
            if (!busy_.contains(i->pkey)) items_.push_front(std::move(*i));   // a worker on it requeues it (finish())
    }
    cv_.notify_all();
}

void FilmThumbs::landed(const std::string& pkey, uint64_t rev) {
    std::lock_guard lk(mu_);
    const auto r = rev_.find(pkey);
    if ((r == rev_.end() ? 0 : r->second) == rev) dirty_.erase(pkey);
}

void FilmThumbs::open_changed() {
    {
        std::lock_guard lk(mu_);
        if (in_flight_ && in_flight_->job.open) {   // the schedule dropped it
            items_.push_front(in_flight_->job.item);
            in_flight_.reset();
        }
    }
    cv_.notify_all();
}

void FilmThumbs::on_thumb(const ThumbImage& t) {
    InFlight f;
    bool old = false;
    {
        std::lock_guard lk(mu_);
        if (!in_flight_ || in_flight_->job.key != t.key) return;   // not the one waited for: a late answer of a job posted again
        f = std::move(*in_flight_);
        in_flight_.reset();
        const auto r = rev_.find(f.job.item.pkey);
        old = (r == rev_.end() ? 0 : r->second) != f.job.rev;   // changed() came after this was posted
        if (!old && (t.failed || t.width <= 0 || t.height <= 0 || t.bgra.size() != size_t(t.width) * size_t(t.height) * 4))
            failed_.insert(f.job.item.pkey);
    }
    if (!t.failed && t.width > 0 && t.height > 0 && t.bgra.size() == size_t(t.width) * size_t(t.height) * 4) {
        Thumb th;
        th.width = t.width;
        th.height = t.height;
        th.bgra = t.bgra;
        try {
            store_.write(t.key, th, false);
            std::lock_guard lk(mu_);
            if (++writes_ % FilmStore::kPruneEvery == 0) prune_due_ = true;   // a worker walks the folder, not this thread
        } catch (const std::exception&) {   // the picture stays in memory
        }
        if (!old) {
            cache_.put_film(f.job.item.pkey, std::make_shared<const Thumb>(std::move(th)));
            {
                std::lock_guard lk(mu_);
                current_[f.job.item.pkey] = t.key;
            }
            landed(f.job.item.pkey, f.job.rev);
        }
    }
    cv_.notify_all();   // a worker posts the next job (and prunes when it is due): the hooks never run on this thread
}

void FilmThumbs::dispatch() {
    const bool ok = hooks_.may_run();   // before the lock
    Ready job;
    std::chrono::steady_clock::time_point since;
    {
        std::lock_guard lk(mu_);
        if (stop_) return;
        const auto now = std::chrono::steady_clock::now();
        since = now;
        if (in_flight_) {
            if (now - in_flight_->since < lost_after_) return;
            ready_.push_back(std::move(in_flight_->job));   // no answer for too long: posted again
            in_flight_.reset();
        }
        if (!ok) return;
        for (;;) {   // the best-ranked job whose photo did not change meanwhile
            if (ready_.empty()) return;
            const auto rank = [&](const Ready& r) {
                const auto i = rank_.find(r.item.pkey);
                return i == rank_.end() ? std::numeric_limits<size_t>::max() : i->second;
            };
            const auto best = std::min_element(ready_.begin(), ready_.end(),
                                               [&](const Ready& a, const Ready& b) { return rank(a) < rank(b); });
            job = std::move(*best);
            ready_.erase(best);
            const auto r = rev_.find(job.item.pkey);
            if ((r == rev_.end() ? 0 : r->second) == job.rev) break;
        }
        in_flight_ = InFlight{job, now};
    }
    // Only the job this call put in flight is ever cleared: open_changed() may have requeued it and another worker posted
    // another one meanwhile (same key and since mark it as ours). Called under mu_.
    const auto ours = [&] { return in_flight_ && in_flight_->job.key == job.key && in_flight_->since == since; };
    bool posted = true;
    try {
        if (job.open) {
            const auto op = hooks_.open_photo();
            if (!op || !(*op == job.item.photo)) {   // not the open photo any more: it needs its own decode
                std::lock_guard lk(mu_);
                if (ours()) {   // else open_changed() queued it already
                    in_flight_.reset();
                    items_.push_front(job.item);
                }
                cv_.notify_all();
                return;
            }
            posted = hooks_.render_open(job.item.photo, job.settings, job.ae, job.key);
        } else {
            posted = hooks_.render_reduced(job.item.photo, job.settings, job.ae, job.key, job.reduced);
        }
        if (!posted) {   // nothing was posted: the slot is not held for an answer that cannot come
            std::lock_guard lk(mu_);
            if (ours()) {
                in_flight_.reset();
                if (job.open) items_.push_front(job.item);   // looked up again (its route may differ now)
                else ready_.push_back(std::move(job));       // the decoded picture is kept
            }
            cv_.notify_all();
        }
    } catch (...) {   // the job could not be posted: this photo is failed for this run, the rest go on
        {
            std::lock_guard lk(mu_);
            if (ours()) in_flight_.reset();
            failed_.insert(job.item.pkey);
        }
        cv_.notify_all();
    }
}

void FilmThumbs::finish(const Item& it, uint64_t rev, bool failed, std::optional<Ready> job) {
    {
        std::lock_guard lk(mu_);
        busy_.erase(it.pkey);
        const auto r = rev_.find(it.pkey);
        if ((r == rev_.end() ? 0 : r->second) != rev) {   // changed() came meanwhile: look it up again
            if (!stop_) items_.push_front(it);
        } else {   // the dirty mark stays until a picture with the current key lands (landed()): a requeue must not lose it
            if (failed) failed_.insert(it.pkey);
            if (job) ready_.push_back(std::move(*job));
        }
    }
    cv_.notify_all();
}

bool FilmThumbs::process(const Item& it, uint64_t rev, bool wanted) {
    std::optional<RenderSettings> cur;
    try {
        cur = hooks_.settings_of(it.photo);
    } catch (...) {
        finish(it, rev, true);
        return false;
    }
    if (!cur) {   // not edited (any more): the embedded picture again, the file stays
        if (!stale(it.pkey, rev)) {
            cache_.drop_film(it.pkey);
            std::lock_guard lk(mu_);
            current_.erase(it.pkey);
            unedited_.insert(it.pkey);   // want() leaves it alone until changed()
            dirty_.erase(it.pkey);
        }
        finish(it, rev, false);
        return false;
    }
    RenderSettings s = *cur;
    // the app's switch in the settings (plan 14b); plan 25c (P25c-R11): the hook measures ae_ev only for a photo that follows the meter (byte 1),
    // a photo set by hand renders its own exposure (byte 2)
    const int b = thumb_exposure(s, hooks_.ae());
    const bool ae = b == 1;
    const uint64_t key =
        film_key(photo_id(it.photo), s, b, engine_stamp(), hooks_.gamut ? hooks_.gamut() : OutputGamut::Oklch);
    const bool shown = cache_.has_film(it.pkey);
    bool hit = false;   // memory hit
    {
        std::lock_guard lk(mu_);
        const auto c = current_.find(it.pkey);
        hit = shown && c != current_.end() && c->second == key;
    }
    if (hit) {
        landed(it.pkey, rev);
        finish(it, rev, false);
        return false;
    }
    if (auto t = store_.read(key)) {   // disk hit
        if (!stale(it.pkey, rev)) {
            cache_.put_film(it.pkey, std::make_shared<const Thumb>(std::move(*t)));
            std::lock_guard lk(mu_);
            current_[it.pkey] = key;
        }
        landed(it.pkey, rev);
        finish(it, rev, false);
        return false;
    }
    const auto op = hooks_.open_photo();
    const bool open = op && *op == it.photo;
    std::shared_ptr<const LoadedPhoto> reduced;
    if (!open) {   // a CPU decode, reduced at once; this worker holds the one picture
        // plan 17c (P17c-R9): one full decode at a time. A worker that finds it taken does not wait (it would hold the queue
        // behind it: a store or memory hit must not wait for a decode): the photo goes to the back and the next one is served.
        std::unique_lock decode_lk(decode_mu_, std::try_to_lock);
        bool left = false;
        {
            std::lock_guard lk(mu_);
            if (stop_) {   // closing: no new decode, not a failure
                busy_.erase(it.pkey);
                return false;
            }
            left = wanted && !rank_.contains(it.pkey);
            if (!left && !decode_lk.owns_lock()) {
                busy_.erase(it.pkey);
                items_.push_back(it);   // its rev is read again when it is taken
                return true;
            }
        }
        if (left) {   // the photo was wanted when taken and left the wish list since: no decode, no failure (finish() still honours a changed())
            finish(it, rev, false);
            return false;
        }
        try {
            reduced = hooks_.decode_reduced(it.photo, s.geometry, s.lens, s.transform);
        } catch (...) {
        }
        if (!reduced) {
            finish(it, rev, true);
            return false;
        }
    }
    Ready r;
    r.item = it;
    r.settings = std::move(s);
    r.ae = ae;
    r.open = open;
    r.key = key;
    r.rev = rev;
    r.reduced = std::move(reduced);
    finish(it, rev, false, std::move(r));
    return false;
}

void FilmThumbs::run() {
    const raw::ComApartment com;   // the film folder's JPEG reads and writes on this thread
    size_t deferred = 0;           // photos in a row put back because the decode lock was taken
    for (;;) {
        const bool ok = hooks_.may_run();   // before the lock
        Item it;
        uint64_t rev = 0;
        bool have = false, prune = false, wanted = false;
        {
            std::unique_lock lk(mu_);
            if (stop_) return;
            if (prune_due_) {   // one worker takes it
                prune_due_ = false;
                prune = true;
            } else if (ok && deferred >= items_.size() && deferred > 0) {   // every photo left needs the taken decode lock
                deferred = 0;
                cv_.wait_for(lk, kTick);   // ponytail: a tick of polling while a decode runs; a notify from decode_mu_'s release if it matters
            } else if (ok && !items_.empty() && ready_.size() < kMaxReady) {
                it = std::move(items_.front());
                items_.pop_front();
                busy_.insert(it.pkey);
                wanted = rank_.contains(it.pkey);
                const auto r = rev_.find(it.pkey);
                rev = r == rev_.end() ? 0 : r->second;
                have = true;
            } else if (items_.empty() && ready_.empty() && !in_flight_) {
                cv_.wait(lk, [&] { return stop_ || prune_due_ || !items_.empty() || !ready_.empty() || in_flight_; });
            } else {
                cv_.wait_for(lk, kTick);   // may_run false, the GPU busy or the ready list full: look again soon
            }
        }
        if (prune) {
            try {
                store_.prune();
            } catch (...) {   // the folder is walked again after the next kPruneEvery writes
            }
        }
        if (have) {
            try {
                deferred = process(it, rev, wanted) ? deferred + 1 : 0;
            } catch (...) {   // bad_alloc: this photo is failed for this run
                finish(it, rev, true);
                deferred = 0;
            }
        }
        dispatch();
    }
}

}  // namespace otaru::app
