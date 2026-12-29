#pragma once
// The loader (plan 6 task 8, P6-R11; plan 9 P9-R12, read-ahead). Three threads: the preview thread reads a photo's
// raw::read_info and read_preview, the decode thread its decode_as_shot, the AE thread meters (P11-R8, R9). They work
// on the hold: the photo opened and its neighbours (the way of the last step first), nothing else. For the photo
// opened: once read, its oriented size to on_size (P8-R9) and its embedded JPEG posted as a Preview job (shown first);
// once decoded, the as-shot light and the decode to on_photo and a Load job carrying the open's settings. A photo the
// hold has whole goes out at once, in that order, from one thread. The neighbours' previews are read right after the
// opened photo's; their decodes wait for shown() of the open (its film render ran, F4), each only while the decoded
// pixels held stay within kHoldBytes (else that neighbour keeps its preview only). An open replaces the request: a
// running read or decode finishes, and its result is kept when that photo is in the new hold, else dropped.
// Auto exposure (P11-R7..R9; the default, off, costs nothing): an ae_preview is made only for an open whose settings
// have auto_exposure on and, with ae_ahead, for the neighbours' decodes (read ahead, off the open's path); it is kept
// with its decode (gone with it). An open with meter_ae meters the photo for the open's film (meter_ae, the
// RenderThread's Baked and data_dir()): with a preview held, at once (the Load's settings.ae_ev); else (or when that
// throws) the Load goes out with Job::ae_ev and the AE thread makes the preview and meters while the GPU thread uploads
// the input; on_ae (the preview and the EV, or failed) comes after on_photo and before the Load's frame. Any other open
// with auto_exposure on gets its preview after its Load: the one held at once, else made by the AE thread (no
// metering, no wait), through on_ae without an EV. A photo
// without an embedded JPEG just has no Preview; a read or decode error goes to on_error, and the next open reads that
// photo again; any other step that throws (out of memory) fails the opened photo through on_error, never the thread.
// The hold is keyed by path: a RAW written over on disk shows its old decode until it leaves the hold.
// Plan 22 (R95-7): an open with a StandardWanted first reads the saved Standard Preview of the photo (the store, outside the lock,
// after read_info; once per open, also for a photo the hold read already). One of its tag within 2 px of the Fit rectangle the canvas
// gives the photo now is posted as the Preview (flip 0, already upright and cropped: no upright or geometry) instead of the embedded
// JPEG, which is then not read; a photo read that way that is opened again without a match reads its embedded JPEG then. Not counted in
// kHoldBytes (one Fit picture, kept only until it is posted). No match, no store, or a failed read: the embedded JPEG as before.
// Plan 22d (owner 2026-12-15): the embedded JPEG is read on the frame it covers (raw::read_preview_placed, F1); one the camera did not
// correct (raw::jpeg_uncorrected) goes out through the open's lens map (no vignetting), geometry and transform (lens_preview, F2); a photo
// the hold has decoded already posts no embedded JPEG: its Load is its first picture (F3).
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/info.hpp"
#include "app/render_thread.hpp"
#include "app/standard_store.hpp"
#include "engine/autoexposure.hpp"
#include "engine/lens.hpp"

namespace otaru::app {

// plan 22 (R95-7): the saved picture the opened photo may show first; no store: today's embedded JPEG. The Fit rectangle is worked out
// by the loader from the photo's size (read_info) and the open's geometry, as the GPU thread's Snap does: image_rect(fit_view(...)).
struct StandardWanted {
    // the UI owns it; the loader holds it only while it reads (outside its lock), so a catalog switch that lets it go ends it
    std::weak_ptr<StandardStore> store;
    uint64_t photo_id = 0, tag = 0;
    int canvas_w = 0, canvas_h = 0, inset = 0;   // the canvas now (device px) and its fit inset
};

struct LoadError {   // the photo could not be decoded
    uint64_t generation = 0;
    std::wstring message;   // the decoder's text
};

struct PhotoSize {   // raw::read_info's oriented size (reported before the Preview job is posted)
    uint64_t generation = 0;
    int width = 0, height = 0;
    double as_shot_aspect = 0;   // plan 15c task 5: raw::RawInfo's (long : short, 0: none), for the crop's As Shot
};

struct PhotoInfo {   // the photo was decoded (reported before its Load job is posted)
    uint64_t generation = 0;
    Vec2 as_shot_xy{};   // for the panel's white-balance readouts (P6-R8)
    ExifSummary exif;    // the info line's exposure (P8-R8)
    std::shared_ptr<const LoadedPhoto> photo;   // the decode (P11-R8: a preview made from it when needed)
    std::optional<LensInfo> lens;               // plan 20 task 4: what the photo's own lens profile corrects (the panel's info line and greyed rows); none: no profile
};

struct AeInfo {   // P11-R8: the opened photo's preview (after its PhotoInfo)
    uint64_t generation = 0;
    std::shared_ptr<const AePreview> preview;   // null when making it failed
    // meter_ae of the preview for the open's film, as the Load renders it: an open with meter_ae (before its Load's
    // frame); none for a preview alone
    std::optional<double> ae_ev;
    bool failed = false;   // an open with meter_ae could not be metered: the Load renders its settings' ae_ev
};

class Loader {
public:
    // P9-R12, plan 17c, plan 17d (owner: every budget says why it was set): the decoded pixels the hold may keep, the opened photo's
    // included. Why: the hold is the photo opened and its two neighbours, and it must stay well inside the app's 4 GB RAM target (spec
    // chapter 4). Plan 9 (P9-R12, commit 9bcd9cb) set 1.5 GiB for three float photos (12 bytes a pixel) of up to 44.7 MP. Plan 17c holds a
    // RAW as 16-bit codes (6 bytes a pixel), so the same three photos fit in 768 MiB. Plan 17d (owner 2026-12-07) holds a picture file as
    // its own codes too: 3 bytes a pixel (8-bit) or 6 (16-bit), so three pictures of up to 89.5 MP (8-bit) or 44.7 MP (16-bit) fit. The
    // estimate before a decode is width * height * 3 * RawInfo::sample_bytes (the file's own bits, not a guess from the extension).
    static constexpr size_t kHoldBytes = size_t(768) << 20;

    // rt must outlive the Loader. on_size, on_photo, on_error, on_ae: called on a loader thread while it holds the
    // Loader's lock, as is rt.post(); each must return at once (the MainWindow queues the value to the UI thread, P7-R3)
    // and must not call the Loader.
    Loader(RenderThread& rt, std::function<void(const PhotoSize&)> on_size,
           std::function<void(const PhotoInfo&)> on_photo, std::function<void(const LoadError&)> on_error,
           std::function<void(const AeInfo&)> on_ae);
    ~Loader();   // running steps finish (their results dropped), then the threads join
    Loader(const Loader&) = delete;
    Loader& operator=(const Loader&) = delete;

    // UI thread. settings: the UI's settings at the open, carried by the Load job. neighbours: the way of the last step
    // first, then the other side; the hold keeps path and these only. meter_ae (P11-R7: a new, unedited photo with
    // auto exposure on): the Load renders with meter_ae of the photo for settings.film, which on_ae reports. ae_ahead
    // (the switch on): the neighbours' decodes make their previews too. with_preview (plan 11 task 5 review I1: the Scene
    // Curve plot's distribution): the opened photo gets its preview after its Load as an auto-exposure open's does (the
    // held one at once, else the AE thread's), whatever the settings. standard (plan 22): see the header.
    void open(const std::filesystem::path& path, uint64_t generation, const RenderSettings& settings,
              std::vector<std::filesystem::path> neighbours = {}, bool meter_ae = false, bool ae_ahead = false,
              bool with_preview = false, StandardWanted standard = {});
    // UI thread: that generation's film render (its Load) ran; its neighbours may be decoded now
    void shown(uint64_t generation);
    std::vector<std::filesystem::path> held() const;   // self-tests: the photos held decoded (with or without a preview)
    size_t held_bytes() const;                         // self-tests: the decoded pixels held, in bytes
    uint64_t decodes() const { return decodes_; }      // self-tests: decode_as_shot calls so far
    uint64_t saved_reads() const { return saved_reads_; }   // self-tests (plan 22): saved Standard Previews read (a match) so far
    LockedHook<void()> decode_hook_for_test;   // self-tests: called on the decode thread before each decode, mu_ not held
    // UI thread: the same for the photo open now (the section was pressed in after the open): the AE thread makes its
    // preview, on_ae reports it; at once when held; nothing for another generation or when a job is queued or running.
    // Final review I2: at the lens amounts `lens` (the ones the UI accepts now, not the open's): a held preview of other amounts is not
    // taken for it.
    void want_preview(uint64_t generation, const LensCorrection& lens);
    uint64_t ae_previews() const { return ae_previews_; }   // self-tests: ae_preview calls so far (P11-R8)
    // UI thread (Task 4 review M5): the opened photo's preview held, after waiting for the AE thread's job of that open
    // (queued or running); null when there is none (another open, none asked for, or it failed)
    std::shared_ptr<const AePreview> wait_preview(uint64_t generation);

private:
    struct Entry {   // a photo of the hold
        std::filesystem::path path;
        bool read = false;   // read_info and read_preview done (preview empty: no embedded JPEG, unless embedded_skipped)
        raw::RawInfo info;
        std::shared_ptr<const raw::Preview> preview;
        bool embedded_skipped = false;   // plan 22: read_preview not done (a saved picture was shown): done when it is wanted
        std::shared_ptr<const LensProfile> jpeg_lens;   // plan 22d (F2): the file's profile when its JPEG is uncorrected; else null
        std::shared_ptr<const LoadedPhoto> photo;
        std::shared_ptr<const AePreview> ae;   // P11-R8: made with the decode or for the open's metering; dropped with it
        std::wstring error;   // reading or decoding failed
        bool over = false;    // decoded, but over kHoldBytes beside this open: its preview only until the next open
    };
    struct Request {   // the photo opened: hold_[0]
        uint64_t generation = 0;
        RenderSettings settings;
        bool meter_ae = false;
        bool with_preview = false;   // its preview is wanted after its Load whatever the settings
        bool size_sent = false;   // on_size called and its Preview posted
        bool done = false;        // its Load posted or on_error called
        bool shown = false;       // shown(generation) came
        StandardWanted standard{};    // plan 22
        bool standard_tried = false;  // the store read (or none wanted): its Preview may go out
        std::shared_ptr<const raw::Preview> saved{};   // the match read, until its Preview is posted
        int saved_w = 0, saved_h = 0;                // its img_w x img_h (the Full output's size)
        bool warping = false, warped = false;        // plan 22d (F2): lens_preview running outside mu_ / done (warp null: no lens map)
        std::shared_ptr<const raw::Preview> warp{};
    };
    struct AeJob {   // the AE thread's: the opened photo's preview and (meter) its metering, the Load waiting for it
        uint64_t generation = 0;
        std::shared_ptr<const LoadedPhoto> photo;
        std::string film, camera_filter;   // what the metering is for (P13-R4: the filter is part of it)
        LensCorrection lens;               // plan 20 (P20-R4): the open's lens amounts: the preview is of the corrected picture
        bool meter = false;
        std::promise<double> ev;   // meter: its Load's Job::ae_ev; broken when dropped or failed
    };
    void read_previews();    // the preview thread
    void decode();           // the decode thread
    void meter();            // the AE thread
    // The rest under mu_:
    Entry* find(const std::filesystem::path& p);
    size_t bytes() const;    // the decoded pixels held
    Entry* next_decode();    // the opened photo once read, then (once shown) the first neighbour that fits
    void send(std::unique_lock<std::mutex>& lk);   // what the opened photo has, in order, that is not sent yet; lk let go for F2's warp only
    // A step that threw outside a photo's own read or decode: the opened photo's on_error (once); lk locked again
    void fail(std::unique_lock<std::mutex>& lk, const std::exception& e) noexcept;

    RenderThread& rt_;
    const std::function<void(const PhotoSize&)> on_size_;
    const std::function<void(const PhotoInfo&)> on_photo_;
    const std::function<void(const LoadError&)> on_error_;
    const std::function<void(const AeInfo&)> on_ae_;
    mutable std::mutex mu_;   // guards req_, hold_, stop_
    std::condition_variable cv_;
    Request req_;
    std::vector<Entry> hold_;   // the opened photo, then its neighbours in order; empty before the first open
    bool ae_ahead_ = false;     // the last open's
    std::optional<AeJob> ae_job_;   // waiting for the AE thread
    uint64_t ae_busy_ = 0;          // the generation whose job the AE thread runs; 0: none
    bool stop_ = false;
    std::atomic<uint64_t> decodes_{0}, ae_previews_{0}, saved_reads_{0};
    std::thread previews_, decoder_, meter_;   // last: they start once everything above exists
};

}  // namespace otaru::app
