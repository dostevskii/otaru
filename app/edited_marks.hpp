#pragma once
// The strip's "edited" badge (plan 14 task 4, P14-R9): which photos have a record whose current settings differ from the
// defaults, read by one worker thread so a strip of thousands never reads records on the UI thread. Plan 14b task 6 (P14b-R12):
// the same read gives the photo's info (rating, flag, color label) for the line under each cell.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/edits.hpp"
#include "app/library.hpp"

class QThread;

namespace otaru::app {

// A record's current settings (its start at position 0) differ from app_default_settings() once grain_seed, auto_exposure
// and ae_ev (per-photo values) are set to the current settings' own; compared as render_settings_json dumps, so a setting
// added later counts without a change here.
bool is_edited(const PhotoRecord& r);
// The photo's info at the record's position (start_meta at 0, else the step's); PhotoMeta{} for a position past the steps.
PhotoMeta current_meta(const PhotoRecord& r);
// The film (stock id) of the record's current settings; app_default_settings().film for a position past the steps.
std::string current_film(const PhotoRecord& r);

// UI-thread API, one worker thread; ~EditedMarks stops it (the remaining keys are skipped) and waits for it (a QThread: see the constructor). Declare it after the
// EditStore it reads: members are destroyed in reverse order, so the worker ends before the store does.
class EditedMarks {
public:
    // on_ready: called on the worker thread, once per key it read (not for a key set() already answered), outside the lock;
    // it must return at once and touch no widget (the caller marshals to the UI thread).
    EditedMarks(EditStore& store, std::function<void(const std::string& key)> on_ready);
    ~EditedMarks();
    EditedMarks(const EditedMarks&) = delete;
    EditedMarks& operator=(const EditedMarks&) = delete;

    std::optional<bool> get(const std::string& key) const;   // nullopt: not known yet
    // The photo's info: nullopt until a read or set_meta gave it; a photo with no record has PhotoMeta{} (a broken record gives
    // nothing, as get(): the next want() reads it again).
    std::optional<PhotoMeta> meta(const std::string& key) const;
    // Plan 26 (P26-R7): the photo's current film (stock id, "" = Film None) as the same read or set() gave it; nullopt until then. A photo with no record has
    // app_default_settings().film.
    std::optional<std::string> film(const std::string& key) const;
    void want(const std::vector<PhotoRef>& visible);          // the unknown ones are read; a photo with no record, or a broken one, is false
    // Every photo of `source` not known yet, read after the ones want() asked for (a lower priority), in the source's order; a key
    // asked for twice is read once. The photos of an earlier want_all not read yet are dropped (a new source). Left running when
    // the caller scrolls: want() goes first again.
    void want_all(const std::vector<PhotoRef>& source);
    void set(const std::string& key, bool edited, const std::string& film);   // this app's own save, paste or undo: known at once, wins over a read in flight
    void set_meta(const std::string& key, const PhotoMeta& m);   // the same for the info; leaves the edited mark alone
    size_t known() const;                                     // the photos whose record was read (or whose mark set() gave)
    void clear();                                             // a new catalog or store: everything forgotten, reads in flight dropped

private:
    void run();

    EditStore& store_;
    const std::function<void(const std::string&)> on_ready_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    struct Entry {   // a read fills what set() / set_meta() did not
        std::optional<bool> edited;
        std::optional<PhotoMeta> meta;
        std::optional<std::string> film;
    };
    std::unordered_map<std::string, Entry> known_;
    std::set<std::string> queued_;           // keys in todo_ or being read
    std::deque<PhotoRef> todo_;
    std::deque<PhotoRef> later_;             // want_all's: read once todo_ is empty
    std::set<std::string> later_keys_;       // the keys of later_
    uint64_t generation_ = 0;                // clear() counts it up; a read of an older one is dropped
    bool stop_ = false;
    std::unique_ptr<QThread> thread_;        // last: started once everything above exists
};

}  // namespace otaru::app
