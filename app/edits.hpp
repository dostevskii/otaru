#pragma once
// The per-photo records (plan 9 task 7, P9-R9, P9-R11; spec 7 "편집 기록 저장", 13): each photo's settings and undo
// history in <open catalog>\edits\<photo_key>.json (P9-R26), written by one write thread through QSaveFile. The flow
// (read, take the record's lock, refuse when another instance changed it, atomic save, a format version) follows
// SpektraLab's EditStore, written new. Qt Core only, no window, no nlohmann (that is edits_json.hpp, F16).
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "app/history.hpp"
#include "app/library.hpp"
#include "app/save_file.hpp"

class QThread;

namespace otaru::app {

// Version 2 (plan 10, P10-R5): the grain keys of P10-R3. Version 3 (plan 11, P11-R5): the same shape, more settings
// keys (scene_curve, tone_curve; later ae_ev and the 22 DIR coupler keys, P11-R23), a missing one its default (the DIR
// gammas: unset, the film's preset). A version-1 (plan 9) or
// version-2, -3 or -4 file is read and moved in memory only; it is written as version 5 when the photo's record is next saved,
// under the same lock and rev rules. Version 4 (plan 12, P12-R2): the "edit" key (the post-print edit layer), a missing
// one its default; a step's "d" holds only its changed keys. Version 5 (plan 13, P13-R9): the keys camera_filter, film_development_time and print_development_time (a
// missing one "none", null, null); one of them in a version-4 or older record is a RecordError. In any version a start without auto_exposure reads it off (P11-R21).
// Version 6 (film None, P-N2): no new key; "film": "" (no film) is allowed, and in a version 1 to 5 record it is a RecordError. Version 5 records
// read unchanged and are written as version 6 when next saved. Version 7 (plan 13b, P13b-R13): the key paper_grade (a missing one "2"); it in a
// version-6 or older record is a RecordError. Version 6 records read unchanged and are written as version 7 when next saved.
// Version 8 (plan 14, P14-R4): a step's key "lib" (a whole number >= 1, the library step it belongs to; a missing one 0, an ordinary
// step); it in a version-7 or older record is a RecordError. Version 7 records read unchanged and are written as version 8 when next saved.
// Version 9 (plan 14b, P14b-R9): the photo's info (rating, flag, color label): "meta" in the start and "m" in a step, each [rating, flag, label]
// as whole numbers, written only when not the default / when it differs from the step before; either key in a version-8 or older record is a
// RecordError. Version 8 records read unchanged and are written as version 9 when next saved.
// Version 10 (plan 15, P15-R5): the key "marks" (the film border, date stamp and light leak: {"border": {...}, "stamp": {...}, "leak": {...}},
// every key required inside it, a missing one the default); a step's "d" holds only the changed marks keys, two levels deep (the group,
// then the key); "marks" in a version-9 or older record is a RecordError. Version 9 records read unchanged and are written as version 10 when
// next saved.
// Version 11 (plan 15c, P15c-R3): the key "geometry" (crop and rotate: {"turn", "mirror", "angle", "cx", "cy", "w", "h"}, every key required
// inside it, a missing one the default); a step's "d" holds only the changed geometry keys, one level deep (as "edit"); "geometry" in a
// version-10 or older record is a RecordError. Version 10 records read unchanged and are written as version 11 when next saved.
// Version 12 (plan 16, P16-R5): the key "copy" (a whole number >= 1, the virtual copy's number), written for a copy's record only (an original's
// record is the same bytes as before but for the version); "copy" in a version-11 or older record is a RecordError. Version 11 records read unchanged
// and are written as version 12 when next saved. A record of another copy (or of the file itself) is another photo's.
// Version 13 (plan 18, P18-R9): the key "scene" (the pre-film scene adjustments: Calibration, Dehaze, Noise Reduction, the 14 keys of
// scene_numbers(), every key required inside it, a missing one the default); a step's "d" holds only the changed scene keys, one level
// deep (as "edit"); "scene" in a version-12 or older record is a RecordError. Version 12 records read unchanged and are written as
// version 13 when next saved.
// Version 14 (plan 19, P19-R2): the key "sharpen" (Lightroom's Detail sharpening: {"amount", "radius", "detail", "masking"}, every key required
// inside it, a missing one the default); a step's "d" holds only the changed sharpen keys, one level deep (as "edit"); "sharpen" in a version-13
// or older record is a RecordError. Version 13 records read unchanged and are written as version 14 when next saved.
// Version 15 (plan 20, P20-R8): the key "lens" (Lightroom's Lens Corrections > Profile: {"profile": b, "ca": b, "distortion", "vignetting"}, every key
// required inside it, a missing one the default: on); a step's "d" holds only the changed lens keys, one level deep (as "edit"); "lens" in a version-14
// or older record is a RecordError. Version 14 and older records read unchanged, with the lens on (P20-R8), and are written as version 15 when next saved.
// Version 16 (plan 21, P21-R2): the key "transform" (Lightroom's Transform: {"upright": "off"|"guided", "guides": [[x0, y0, x1, y1], ...], "vertical", "horizontal",
// "rotate", "aspect", "scale", "x_offset", "y_offset", "constrain"}, every key required inside it, a missing one the default: no transform); a step's "d" holds only
// the changed transform keys, one level deep (as "edit"; the guides as a whole list); "transform" in a version-15 or older record is a RecordError.
// Version 15 and older records read unchanged, with no transform, and are written as version 16 when next saved.
// Version 17 (plan 21b, P21b-R8): inside "transform", the key "solved" ([theta, k, ph, pv], the found Upright mode's values; always written, a missing one reads
// as zeros) and the upright values "auto", "level", "vertical", "full" (the Upright step's "d" is {"transform": {"upright": ..., "solved": [...], (the reset sliders)}});
// "transform.solved" or such an upright value in a version-16 or older record is a RecordError. Version 16 and older records read unchanged and are written as
// version 17 when next saved.
// Version 18 (plan 20b, P20b-R3): inside "lens", the nine keys manual_distortion, manual_vignetting, manual_midpoint, defringe_purple, defringe_purple_lo,
// defringe_purple_hi, defringe_green, defringe_green_lo, defringe_green_hi (always written, a missing one reads as the neutral value); any of them in a
// version-17 or older record is a RecordError. Version 17 and older records read unchanged and are written as version 18 when next saved.
// Version 19 (plan 24, P24-R7): the key "masks" (masks_json's list, the stroke points as base64), written only when there is a mask: no key is no
// mask, in the start and in the steps alike. A step's "d" holds only the masks that changed: {"order": [mask id, ...], "m": {"<id>": the mask's changed
// keys (a new mask's against Mask{})}}, its "parts" the same way ({"order": [...], "p": {"<id>": ...}}), a part's strokes as {"add": [the new strokes]}
// when the step before's strokes begin the list (else the whole list); the step that deletes the last mask holds "masks": []. Read onto the step
// before's masks, a stroke kept is the same object (History shares it). "masks" in a version-18 or older record is a RecordError. Version 18 and
// older records read unchanged and are written as version 19 when next saved.
// Version 20 (plan 25b, P25b-R11): inside a mask, the key "moire" (0..100), written only when it is not 0: no key is 0, so a record whose masks
// have no moire is the bytes of version 19 but for the version. A step's "d" holds it among the mask's changed keys whenever it changed, back to 0
// too ({"masks": {"order": [...], "m": {"<id>": {"moire": 0}}}}). "moire" in a version-19 or older record (in the start or any step's "d") is a
// RecordError. Version 19 and older records read unchanged, with moire 0, and are written as version 20 when next saved.
// Version 21 (plan 25c, P25c-R2, R12): no new key; "auto_exposure" is the photo's own auto state (was: the switch when the step was made). Every
// item (the start and each step, its "d" applied) holds: automatic -> exposure_ev 0 (the metered value is ae_ev, 0 until metered); set by hand ->
// ae_ev 0. A version-21 record breaking it is a RecordError. A version-20 or older record is moved item by item (x = exposure_ev, a = ae_ev,
// fact = the old auto_exposure, a start without it false): x == 0 -> automatic, ae_ev a (the old picture under either switch); x != 0 -> set by hand,
// ae_ev 0, exposure_ev clamp(x + a, -20, 20) when fact else x (the picture seen when the step was made). Written as version 21 when next saved.
// Version 22 (plan 29), new keys each refused in a version-21 or older record (in the start or any step's "d": RecordError), version 21 and older
// records read unchanged and are written as version 22 when next saved:
// - task 4: "invert" (the Paper Invert, a bool), written in the start only when on: no key is off (the negative scan of before), so a record that
//   never used it is the bytes of version 21 but for the version; a step's "d" holds it whenever it changed, back to false too.
// - task 5b: inside a mask, "exposure" (its Exposure before the film, -4..4 EV), written only when it is not 0 (as "moire"): no key is 0; a
//   step's "d" holds it among the mask's changed keys whenever it changed, back to 0 too.
// Version 23: no new key. A picture file (raw::is_image_file) is opened as a RAW's light since (its tone curve undone), so the values metered before
// do not fit it: every automatic item of a version-22 or older record of one reads ae_ev 0 and is metered again (with the Auto Exposure switch on). A RAW's record reads unchanged.
// Version 24 (owner 2026-12-29): inside "marks", the stamp's key "camera" and its corner "camera" (always written; a record without the key reads as
// the default camera, its corner "br" as "camera", its ev 3.5 as 2.5). Written as version 24 when next saved.
inline constexpr int kRecordVersion = 24;
// P25c-R2 (plan 25c task 2): s made to hold the invariant above, the one repair of every writer (apply_paste, EditStore::save): automatic with an exposure
// is set by hand at clamp(exposure_ev + ae_ev, -20, 20) (the exposure it showed under the switch on, as version 20's move); set by hand drops its
// ae_ev. true when s was changed; each change is counted (auto_invariant_repairs: the window never makes one, the self-tests check it).
bool hold_auto_invariant(RenderSettings& s);
uint64_t auto_invariant_repairs();   // hold_auto_invariant's repairs so far in this process
// on_error's text ends with exactly this when a write was refused because the record file changed or vanished outside
// this store (another OTARU window, a sync tool, a hand); Task 8 shows tr(EditsOtherWindow) then. Any other text is a
// failure to show as it is.
inline constexpr std::wstring_view kEditsOtherWindow = L"another OTARU window changed them";

// A record file that is there but cannot be read (F9): broken, another version, another photo's, an unknown settings
// key, a value of the wrong type, more than History::kMaxSteps steps.
struct RecordError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct PhotoRecord {
    PhotoRef photo;
    RenderSettings start;
    std::deque<HistoryStep> steps;   // `at` is {} (History::restore does not look at it)
    size_t position = 0;
    bool folded = false;
    uint64_t rev = 0;   // the file's write count when read from the file; save() does not look at it
    PhotoMeta start_meta{}; // the photo's info before the oldest step kept (P14b-R9); each step holds its own after it
};

class EditStore {
public:
    // dir: the open catalog's edits_dir() (Task 6b, P9-R26); made at the first write, its parent never. The write thread
    // starts here. before_commit: called on the write thread right before it replaces a file (tests only, F2).
    explicit EditStore(std::filesystem::path dir, std::function<void()> before_commit = {});
    ~EditStore();   // flush(), then the write thread ends
    EditStore(const EditStore&) = delete;
    EditStore& operator=(const EditStore&) = delete;

    // p's record, under the store's lock: the queue first (a record waiting, being written, or whose write failed),
    // then <dir>\<photo_key>.json. nullopt when there is neither. RecordError when the file is there but cannot be read
    // (F9). Never waits for a write.
    std::optional<PhotoRecord> load(const PhotoRef& p);
    // True when any record is queued or any <key>.json is in the folder (spec 6 item 76: editing has started); stops at the
    // first one, so it costs one directory read step however many records there are. UI thread.
    bool any_record();
    // Queues r under photo_key(r.photo), replacing what of that photo is not written yet; returns at once. Plan 25c: its start and steps first made to
    // hold P25c-R2's invariant (hold_auto_invariant), so load() can always read it back.
    void save(PhotoRecord r);
    const std::filesystem::path& dir() const { return dir_; }   // the folder it writes into (self-tests)
    // Returns when every queued record is written or failed. A record whose write failed (the disk, the folder, the
    // record's lock or old file not to be had for the moment) is tried once more here; one that was refused (another
    // window, an old file this OTARU cannot read) only after the next save() of that photo.
    void flush();
    // Plan 28 (R11 step 2). from's record (the queue first, then its file; both photos' queues flushed first) written under photo_key(to) with
    // photo = to and everything else as loaded (start, steps, position, folded, start_meta; rev 0 = a new file), then <photo_key(from)>.json removed.
    // Returns false when neither has a record. Again-safe: no record of `from` and one of `to` -> true, nothing done; both with equal content -> the
    // `from` file removed. Both differing -> std::logic_error, nothing changed. RecordError: from's record cannot be read (nothing changed).
    // std::runtime_error: the write failed (`from` kept). Done under the store's lock, the new file written as save()'s are (record lock, QSaveFile).
    bool rekey(const PhotoRef& from, const PhotoRef& to);
    // On the write thread, outside the store's lock: a write failed or was refused. The text: the photo's file name,
    // ": ", then why (another OTARU window changed or removed the file (the text ends with kEditsOtherWindow), the file
    // cannot be read, the disk).
    // The record stays queued, so load() still
    // gives it. Set it before the first save(); it may be called until ~EditStore returns. It must not call flush()
    // (post to the UI thread with Qt::QueuedConnection).
    std::function<void(const std::wstring&)> on_error;

private:
    enum class State { Waiting, Failed, Refused };
    struct Entry {
        std::shared_ptr<const PhotoRecord> record;
        State state = State::Waiting;
    };
    struct Written {   // what one write did
        uint64_t rev = 0;   // the file's new rev
        std::string error;  // empty: written
        bool refused = false;
        std::chrono::milliseconds waited{0};   // for a reader, in vain
    };
    void run();
    bool waiting() const;   // an entry is Waiting; the caller holds mu_
    Written write(const std::string& key, const PhotoRecord& r, std::optional<uint64_t> known, std::chrono::milliseconds patience = kSavePatience) const;

    const std::filesystem::path dir_;
    const std::function<void()> before_commit_;
    std::mutex mu_;                          // guards everything below but thread_
    std::condition_variable cv_;             // work for the write thread; the write thread done for flush()
    std::map<std::string, Entry> queue_;     // by photo_key; an entry stays until its file is written (F2)
    std::map<std::string, uint64_t> known_;  // the rev the file has as far as this store knows; absent: no file seen.
                                             // Set by the write thread, and by load() only with nothing of that photo queued
    bool busy_ = false;                      // the write thread is between taking an entry and reporting on it
    // Plan 33 task 0: what the write thread still waits, over all records, for readers that do not let go (one record: kSavePatience at most); full
    // again once everything is written. So thousands of held records cost a flush, the close's too, 2 s more, and a relink's (a flush per photo) once.
    static constexpr std::chrono::milliseconds kFlushPatience{2000};
    std::chrono::milliseconds patience_ = kFlushPatience;   // the write thread's own
    bool stop_ = false;
    bool ended_ = false;                     // the write thread has ended
    std::unique_ptr<QThread> thread_;       // last: started once everything above exists
};

}  // namespace otaru::app
