#pragma once
// The film thumbnails' manager (plan 14b task 2, P14b-R2, R4, R5): for the photos it is asked about, only the edited ones
// (settings_of non-null) get a film picture, from the folder store if it is there, else rendered on the GPU - from the open
// photo's input (no decode) or from a reduced CPU decode - one render at a time, and put into the ThumbCache's film layer.
// UI-thread API and two decode workers (QThread, lowest priority); no window, no GPU (the hooks do those). Only one full
// decode runs at a time (plan 17c); a store or memory hit does not wait for it (a worker finding the decode taken serves the next photo).
//
// Threads of the hooks: settings_of, ae, may_run, open_photo and decode_reduced are called on a worker thread (the owner
// keeps what they read safe for that), and so are render_open and render_reduced (a post may meter the reduced input, a CPU
// step, so they never run on the UI thread); every hook must return at once except decode_reduced (a CPU decode). No hook
// may block on the UI thread (post with Qt::QueuedConnection).
//
// One Thumb job is in flight at most. Its answer (on_thumb) may never come (the schedule drops an open photo's Thumb when
// a newer Load arrives, and replaces a Thumb by a newer one): the manager never waits for it forever. open_changed() puts a
// lost open-route job back in the queue at once, and a job without an answer after `lost_after` is posted again.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app/film_store.hpp"
#include "app/render_thread.hpp"
#include "app/thumbs.hpp"

class QThread;

namespace otaru::app {

// P14b-R5(d) plus the folder index read of plan 14c: nothing new starts for the film thumbnails while any of these holds.
struct FilmGate {
    bool slider_held, drag_waiting, export_waiting, load_waiting, library_busy, index_busy, catalog_switching;
};
bool film_gate_open(const FilmGate& g);   // true only when every field is false

class FilmThumbs {
public:
    struct Hooks {
        // The photo's current settings; nullopt: no record / not edited (no film picture; an old one is dropped).
        std::function<std::optional<RenderSettings>(const PhotoRef&)> settings_of;
        std::function<bool()> ae;        // P14b-R4: the app's auto exposure switch
        std::function<OutputGamut()> gamut;   // the output gamut (in the film key, final review I2); unset: Oklch
        std::function<bool()> may_run;   // P14b-R5(d): false: nothing new starts (what has started finishes)
        // Post the Thumb job. The settings have auto_exposure == the switch and ae_ev == 0 (thumb_exposure); ae: the switch on and the photo
        // automatic (plan 25c, byte 1): the hook sets ae_ev (the open photo's value, or meter_ae of the reduced input); the job's thumb_key is `key`. Returns false when it posted nothing
        // (not now: the open photo moved on, the gate shut): the job goes back in the queue and the photo is not failed. A throw fails it.
        std::function<bool(const PhotoRef&, const RenderSettings&, bool ae, uint64_t key)> render_open;
        std::function<bool(const PhotoRef&, const RenderSettings&, bool ae, uint64_t key, std::shared_ptr<const LoadedPhoto> reduced)>
            render_reduced;
        // decode_as_shot + reduce_aces(kLongSide); nullptr: it failed. A CPU worker, one photo's pixels at a time.
        // The photo's geometry (the crop gets the long side), lens amounts and transform (plan 20 final suites: a photo the lens acts on is warped, then reduced: LoadedPhoto::warped; plan 21: a transform too).
        std::function<std::shared_ptr<const LoadedPhoto>(const PhotoRef&, const Geometry&, const LensCorrection&, const Transform&)> decode_reduced;
        std::function<std::optional<PhotoRef>()> open_photo;   // the photo on screen: its Thumb goes the open route
    };
    static constexpr int kDecodeWorkers = 2;
    // Plan 17c (owner 2026-12-06): one full decode at a time (decode_mu_). A 51 MP decode peaks at about 685 MiB; two at once
    // doubled it. The two workers stay so that a store or memory hit never waits behind a decode. half_size is not used
    // (P14b-R3: another input than the open photo's).
    static constexpr size_t kMaxReady = 4;   // decoded jobs waiting for the GPU (each holds a reduced picture)

    FilmThumbs(ThumbCache& cache, FilmStore& store, Hooks hooks,
               std::chrono::milliseconds lost_after = std::chrono::seconds(30));
    ~FilmThumbs();   // stops the workers (what is decoding finishes), waits; later answers are dropped
    FilmThumbs(const FilmThumbs&) = delete;
    FilmThumbs& operator=(const FilmThumbs&) = delete;

    // UI thread. Most wanted first; replaces the list: what has not started is dropped (a decoded one still wanted stays), what
    // is rendering finishes. Photos with a failed attempt are left out until changed().
    void want(const std::vector<PhotoRef>& photos);
    // UI thread. Settings, the edited state or the ae switch of these photos changed: their key is looked up again first;
    // the old picture stays until the new one arrives; not edited any more: drop_film (the file stays on disk).
    void changed(const std::vector<PhotoRef>& photos);
    // UI thread. The open photo changed: a Thumb of the old one in flight is lost (the schedule drops it); it is queued again.
    void open_changed();
    // UI thread. The ae switch or the output gamut moved: the key of every picture it holds (memory, a decoded or in-flight job) is
    // another one, whatever the source: all of them are looked up again, the old pictures stay until the new ones arrive.
    void all_changed();
    // UI thread: the GPU thread's answer. The picture goes to the store and (unless its photo changed meanwhile) the cache.
    // The next job is posted by a worker (within kTick), so the render hooks never run on the UI thread.
    void on_thumb(const ThumbImage& t);
    size_t pending() const;   // waiting + being decoded + decoded and waiting + in flight (self-tests)

private:
    struct Item {
        PhotoRef photo;
        std::string pkey;
    };
    struct Ready {   // decoded (or the open photo) and waiting for the GPU
        Item item;
        RenderSettings settings;
        bool ae = false, open = false;
        uint64_t key = 0, rev = 0;
        std::shared_ptr<const LoadedPhoto> reduced;
    };
    struct InFlight {
        Ready job;   // kept (reduced picture included) so a lost answer is posted again without a new decode
        std::chrono::steady_clock::time_point since;
    };
    void run();
    bool process(const Item& it, uint64_t rev, bool wanted);   // a worker, no lock held; true: put back, the decode lock was taken
    void finish(const Item& it, uint64_t rev, bool failed, std::optional<Ready> job = {});
    bool stale(const std::string& pkey, uint64_t rev) const;
    void landed(const std::string& pkey, uint64_t rev);   // a picture with the current key is in the cache: the dirty mark goes (unless changed() came since)
    void dispatch();   // posts the next render when none is in flight and may_run; posts a lost one again

    ThumbCache& cache_;
    FilmStore& store_;
    const Hooks hooks_;
    const std::chrono::milliseconds lost_after_;
    mutable std::mutex mu_;
    std::mutex decode_mu_;   // held across decode_reduced: one decode at a time (try-locked with no other lock held but mu_; never waited for)
    std::condition_variable cv_;
    std::deque<Item> items_;                    // waiting for a worker, most wanted first
    std::set<std::string> busy_;                // being processed by a worker
    std::vector<Ready> ready_;                  // decoded (or the open photo), waiting for the GPU; the best rank goes first
    std::map<std::string, size_t> rank_;        // photo key -> position in the last want()
    std::optional<InFlight> in_flight_;
    std::map<std::string, uint64_t> rev_;       // counted up by changed(): work of an older one is dropped
    std::map<std::string, uint64_t> current_;   // photo key -> the key of the film picture put in the cache
    std::set<std::string> failed_;
    std::set<std::string> dirty_;               // changed() and not looked up since: want() asks again even if a picture is shown
    std::set<std::string> unedited_;           // found not edited (settings_of null): want() does not ask again until changed()
    uint64_t writes_ = 0;                       // pictures written to the store (on_thumb)
    bool prune_due_ = false;                    // kPruneEvery writes passed: a worker prunes (never the UI thread)
    bool stop_ = false;
    std::vector<std::unique_ptr<QThread>> threads_;   // last: started once everything above exists
};

}  // namespace otaru::app
