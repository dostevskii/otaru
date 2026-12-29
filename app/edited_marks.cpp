#include "app/edited_marks.hpp"

#include <QThread>

#include <algorithm>

#include "app/controls.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

bool is_edited(const PhotoRecord& r) {
    if (r.position > r.steps.size()) return false;
    const RenderSettings& cur = r.position == 0 ? r.start : r.steps[r.position - 1].settings;
    RenderSettings d = app_default_settings();
    d.grain_seed = cur.grain_seed;
    d.marks.leak.seed = cur.marks.leak.seed;   // plan 15: the light leak's seed is the photo's own too
    d.auto_exposure = cur.auto_exposure;
    d.ae_ev = cur.ae_ev;
    return render_settings_json(d).dump() != render_settings_json(cur).dump();
}

PhotoMeta current_meta(const PhotoRecord& r) {
    if (r.position > r.steps.size()) return {};
    return r.position == 0 ? r.start_meta : r.steps[r.position - 1].meta;
}

std::string current_film(const PhotoRecord& r) {
    if (r.position > r.steps.size()) return app_default_settings().film;
    return (r.position == 0 ? r.start : r.steps[r.position - 1].settings).film;
}

EditedMarks::EditedMarks(EditStore& store, std::function<void(const std::string&)> on_ready)
    : store_(store), on_ready_(std::move(on_ready)) {
    // A QThread, not a std::thread: the worker reads records through Qt (QFile), which makes a plain thread a Qt "adopted"
    // one whose end took over a second on the UI thread's join (gui_catalog busy, plan 14 task 7); EditStore does the same.
    thread_.reset(QThread::create([this] { run(); }));
    thread_->start();
}

EditedMarks::~EditedMarks() {
    {
        std::lock_guard lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_->wait();   // after the read in progress (one record), never the rest
}

std::optional<bool> EditedMarks::get(const std::string& key) const {
    std::lock_guard lock(mu_);
    const auto it = known_.find(key);
    if (it == known_.end()) return std::nullopt;
    return it->second.edited;
}

std::optional<PhotoMeta> EditedMarks::meta(const std::string& key) const {
    std::lock_guard lock(mu_);
    const auto it = known_.find(key);
    if (it == known_.end()) return std::nullopt;
    return it->second.meta;
}

std::optional<std::string> EditedMarks::film(const std::string& key) const {
    std::lock_guard lock(mu_);
    const auto it = known_.find(key);
    if (it == known_.end()) return std::nullopt;
    return it->second.film;
}

size_t EditedMarks::known() const {
    std::lock_guard lock(mu_);
    return size_t(std::ranges::count_if(known_, [](const auto& e) { return e.second.edited.has_value(); }));
}

void EditedMarks::want(const std::vector<PhotoRef>& visible) {
    std::lock_guard lock(mu_);
    bool added = false;
    for (const PhotoRef& p : visible) {
        std::string key = photo_key(p);
        if (const auto k = known_.find(key); (k != known_.end() && k->second.edited) || !queued_.insert(std::move(key)).second) continue;
        todo_.push_back(p);
        added = true;
    }
    if (added) cv_.notify_one();
}

void EditedMarks::want_all(const std::vector<PhotoRef>& source) {
    std::lock_guard lock(mu_);
    later_.clear();   // the old source's
    later_keys_.clear();
    bool added = false;
    for (const PhotoRef& p : source) {
        std::string key = photo_key(p);
        if (const auto k = known_.find(key); (k != known_.end() && k->second.edited) || queued_.contains(key) || !later_keys_.insert(std::move(key)).second)
            continue;
        later_.push_back(p);
        added = true;
    }
    if (added) cv_.notify_one();
}

void EditedMarks::set(const std::string& key, bool edited, const std::string& film) {
    std::lock_guard lock(mu_);
    Entry& e = known_[key];
    e.edited = edited;
    e.film = film;
}

void EditedMarks::set_meta(const std::string& key, const PhotoMeta& m) {
    std::lock_guard lock(mu_);
    known_[key].meta = m;
}

void EditedMarks::clear() {
    std::lock_guard lock(mu_);
    known_.clear();
    queued_.clear();
    todo_.clear();
    later_.clear();
    later_keys_.clear();
    ++generation_;
}

void EditedMarks::run() {
    std::unique_lock lock(mu_);
    for (;;) {
        cv_.wait(lock, [this] { return stop_ || !todo_.empty() || !later_.empty(); });
        if (stop_) return;
        const bool urgent = !todo_.empty();
        std::deque<PhotoRef>& from = urgent ? todo_ : later_;
        const PhotoRef p = std::move(from.front());
        from.pop_front();
        const std::string key = photo_key(p);
        if (!urgent) {   // set() may have answered since it was queued
            later_keys_.erase(key);
            if (const auto k = known_.find(key); k != known_.end() && k->second.edited) continue;
            queued_.insert(key);
        }
        const uint64_t generation = generation_;
        lock.unlock();
        bool edited = false, failed = false;
        PhotoMeta meta;
        std::string film = app_default_settings().film;
        try {
            const std::optional<PhotoRecord> r = store_.load(p);
            edited = r && is_edited(*r);
            if (r) {
                meta = current_meta(*r);
                film = current_film(*r);
            }
        } catch (...) {   // a broken record: not marked, and not remembered as "not edited" - the next want() reads it again
            failed = true;
        }
        lock.lock();
        if (generation != generation_) continue;   // clear() came meanwhile
        queued_.erase(key);
        if (failed) continue;
        Entry& e = known_[key];
        if (e.edited) continue;                    // set() answered first
        e.edited = edited;
        e.film = film;
        if (!e.meta) e.meta = meta;                // set_meta() came first: it stays
        lock.unlock();
        if (on_ready_) on_ready_(key);
        lock.lock();
    }
}

}  // namespace otaru::app
