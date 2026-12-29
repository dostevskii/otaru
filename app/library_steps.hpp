#pragma once
// Library steps (plan 14 task 3, P14-R3, P14-R4, P14-R12): one paste to several photos is one step on each photo's own
// record (HistoryStep::lib = the group's id) plus one entry in the catalog's journal library\steps.json. The group is
// undone and redone through the photos' own histories, so an undone value is bit-identical to what it was, and a photo
// touched since (its top step is not the group's) is skipped and keeps its settings. Qt Core only (the journal's file);
// no window, no nlohmann in this header.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/collections.hpp"
#include "app/copy_settings.hpp"
#include "app/edits.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/metadata_store.hpp"
#include "app/photo_meta.hpp"
#include "engine/geometry.hpp"

namespace otaru::app {

// What a photo with no record starts from, wherever it is opened, exported or changed: the app's defaults, automatic exposure (P25c-R9), its own seeds.
RenderSettings new_photo_settings(const PhotoRef& p);

struct LibraryGroup {
    uint64_t id = 0;   // >= 1, what the photos' steps carry in `lib`
    // "paste", "meta"; plan 14c: "preset" (Apply Preset, a paste of the preset's settings), "reset" (Reset Settings), "collection" (membership of a
    // collection: the photos in `photos`, the rest in `extra`), "preset_list" and "collection_list" (the lists' own new/rename/delete, P14c-R0: no photos); plan 15c (P15c-R9): "orient" (Rotate / Flip on
    // two or more photos); plan 16 (P16-R8): "virtual_copy" (the photos are the copies; x = {"op":"create"|"remove"} and "c" the collection the copies joined);
    // plan 25 (P25-R3): "metadata" (keywords or one text field of the catalog's metadata store; x = {"what":...}; the group's per-photo "data" holds each photo's before and after);
    // plan 26 (P26-R9): "smart_list" (the smart collections' own new/edit/delete, no photos; x = {"op","index","collection","before"}, see collections.hpp)
    std::string kind;
    std::vector<PhotoRef> photos;   // empty in what the journal returns (LibraryJournal::photos_of reads them); the caller fills a copy
    size_t count = 0;               // the photos' number, as the journal knows it also when the group's file cannot be read
    std::string extra = {};         // plan 14c: the group's optional "x" as read (a compact JSON object), "" when none
};

// Plan 14c (14b final review M3): whether undoing or redoing a group of this kind changes what the film thumbnails show (the pictures must be
// asked again). "paste", "preset", "reset" and "orient" (plan 15c) do; "meta" (rating, flag, label), "collection" (membership), "metadata" (plan 25), "smart_list" (plan 26) and the two list kinds do not. "" and
// a kind this OTARU does not know: true (asking again is the safe side).
bool group_changes_look(std::string_view kind);

// <catalog>\library\steps.json (version 2, P14b-R8) = {"version":2,"position":n,"next_id":m,"groups":[{"id","kind","count"["x"]}]},
// "x" (plan 14c, P14c-R6) a small object of the group's own, e.g. {"c":3,"op":"add"}; the group files are as before; the groups oldest first; groups [0, position) are applied, the rest undone. A group's photos are in their own file,
// library\steps\<id>.json = {"version":1,"id":n,"photos":[{"p","s","m"}]}, read only when asked for (photos_of). A version 1
// file (plan 14: the groups with their photos inside) is read as it is, never written by a mere open, and becomes version 2
// at the first write (the group files first, steps.json last). An empty file path keeps it in memory only.
class LibraryJournal {
public:
    static constexpr size_t kMaxGroups = 100;
    static constexpr size_t kMaxPhotos = 100'000;   // the photos of all groups together; past it the oldest groups are forgotten
    // A missing file = an empty journal. std::runtime_error when it is there but cannot be read or understood (the file is
    // never written then, so it is kept as it is).
    explicit LibraryJournal(std::filesystem::path file);
    // The id reserve_id() gives next: above every id this journal has held (also those dropped and reserved), so one never repeats.
    uint64_t next_id() const { return next_id_; }
    // Plan 14c (14b final review M1): called at the START of a library op. Takes the next number and writes steps.json at once (a few dozen bytes
    // to a few KB), so a crash or a throw in the op never lets the number be used twice. std::runtime_error when the write fails: the number
    // is taken in memory all the same. The first write after an open (this one, a moved(), an add()) also removes the group files nothing lists.
    uint64_t reserve_id();
    // Drops the undone groups, appends the group `id` (from reserve_id()), position = size; the oldest go past kMaxGroups and kMaxPhotos (their
    // files deleted). `extra`: "" or a compact JSON object text kept on the entry as "x" (std::invalid_argument when it is none, nothing
    // changes). The group's file, then steps.json, are written at once (QSaveFile); std::runtime_error when that fails, the memory then holds
    // the change. std::invalid_argument also when `id` is not above the last kept group's. Returns `id`.
    // Plan 25 (P25-R3): `data` is empty or has one element per photo (std::invalid_argument otherwise, nothing changes); each element is a JSON object
    // text. It goes in the group's file as "data":[...] and is kept with the photos when the group is only in memory.
    uint64_t add(uint64_t id, std::string kind, std::vector<PhotoRef> photos, std::string extra = {}, std::vector<std::string> data = {});
    const LibraryGroup* find(uint64_t id) const;   // nullptr: dropped or never added; its `photos` are empty
    const LibraryGroup* to_undo() const;           // the newest group at or before position(); nullptr at 0
    const LibraryGroup* to_redo() const;           // the group after position(); nullptr when nothing is undone
    // The group's photos, in the order they were added; nullopt: the group is not here, or its file is missing or broken
    // (the caller counts the group as skipped, LibraryGroup::count photos). Also nullopt for a group whose "x" was not an object: that group is
    // unreadable, skipped when walked, the rest of the journal lives (plan 14c).
    std::optional<std::vector<PhotoRef>> photos_of(uint64_t id) const;
    // The group's "data" (compact JSON object texts, as many as photos; an empty vector for a group that has none), under photos_of's rules.
    std::optional<std::vector<std::string>> data_of(uint64_t id) const;
    // position += d (-1 after an undo, +1 after a redo), written (steps.json only). std::out_of_range when it would leave [0, size()].
    void moved(int d);
    // Plan 28 R10 (N1): every photo entry (p, s, m, c) of every group equal to a pair's first becomes its second; only the group files that changed
    // are written (QSaveFile each; steps.json is not, the position does not move). Groups held in memory change too; in a file-backed journal
    // that ends with write() (their group files, then steps.json, version 2). Again-safe. An entry whose
    // second the group lists already is left as it is (a group never lists a photo twice). Final review I1: a "collection_list" group's "x" keeps the
    // collection's members (New / Delete bring it back with them): a member equal to a pair's first member text becomes the second's, and steps.json
    // is written then. Returns the photo entries changed (not the members). std::runtime_error when a write fails (the memory holds the change; the
    // intent finishes it).
    size_t rekey(const std::vector<std::pair<PhotoRef, PhotoRef>>& pairs);
    // Final review I2: every virtual copy (copy != 0) a "virtual_copy" group lists, once each; groups that cannot be read are left out. A copy taken
    // out of the catalog's list comes back only through one of these groups (an undo of its "remove", a redo of its "create").
    std::vector<PhotoRef> journal_copies() const;
    size_t position() const { return pos_; }
    size_t size() const { return groups_.size(); }

private:
    void write();   // std::runtime_error
    // Once per journal object, before its first write: the numeric steps\<n>.json files that no group lists are noted in orphans_ (write() deletes
    // them after steps.json) and next_id_ goes above them. A mere open writes nothing, so it does not look.
    void scan_orphans();

    std::filesystem::path file_;
    std::vector<LibraryGroup> groups_;                      // photos empty
    struct Unwritten {
        std::vector<PhotoRef> photos;
        std::vector<std::string> data;
    };
    // The group's file read and checked (photos, and data when it has any); nullopt: not here, missing or broken.
    std::optional<Unwritten> read_group(uint64_t id) const;
    std::map<uint64_t, Unwritten> unwritten_;               // groups whose file is not on disk: read from version 1, a failed write, or memory only
    std::vector<uint64_t> dropped_;                         // groups gone from steps.json whose files are still to delete
    std::vector<uint64_t> orphans_;                         // plan 14c: group files no group lists, to delete at the first write
    std::set<uint64_t> unreadable_;                         // plan 14c: groups whose "x" was no object
    bool scanned_ = false;
    bool unsaved_ = false;                                  // final review I1: a rekey's change only the memory holds (write() clears it)
    size_t pos_ = 0;
    uint64_t next_id_ = 1;
};

// How a group's code reaches a photo's record: the open photo's one is made by MainWindow (History in, History out), the
// others' by access_of(EditStore).
struct RecordAccess {
    std::function<std::optional<PhotoRecord>(const PhotoRef&)> load;   // may throw (RecordError); nullopt: no record
    std::function<void(PhotoRecord)> save;
};
RecordAccess access_of(EditStore& s);

struct GroupResult {
    size_t changed = 0, skipped = 0, unchanged = 0;
    std::vector<PhotoRef> photos;   // apply_paste: the photos that got a step, in target order (the journal group's photos); undo_group and redo_group: the photos whose position moved
};

// What a library op does with the records it is given (apply_paste, undo_group, redo_group wrapped over their targets); run on
// the UI thread (a small group) or on LibraryWorker's thread (P14b-R7).
using LibraryOp = std::function<GroupResult(RecordAccess&)>;

// Each target's settings with paste_settings(.., source, mask) applied as ONE step `control` ("paste_settings"; plan 14c: "apply_preset#<name>" and
// "reset_settings", the same function with another History name) with `lib` (History::commit: redo dropped, the 1,000-step fold). A target equal after pasting is `unchanged` and gets no step; a target whose
// record cannot be read is `skipped` (and not touched); `fresh(ref)` is the start of a photo without a record. The caller
// makes the journal group of result.photos (reserve_id() before, add() after) when changed > 0.
// Plan 21: size_of(target) is the target's upright photo size when it is known, for paste_settings' Constrain Crop; empty or nullopt: unknown. It is called only for a paste with the Transform group where a Constrain Crop is on (target's or source's).
// Plan 25c (P25c-R2): the step always holds the invariant: a pasted result automatic with an exposure is set by hand at exposure_ev + ae_ev (clamped to
// +-20), one set by hand has ae_ev 0 (a source breaking it, e.g. a hand-edited preset, would otherwise give a version-21 record that cannot be read).
// Plan 29 task 1: as_shot_of(target) is the target's as-shot light when it is known (paste_settings' one white-balance row); empty or nullopt: unknown
// (that photo's white balance is left as it was). It is called only when paste_needs_as_shot.
GroupResult apply_paste(RecordAccess&, const std::vector<PhotoRef>& targets, const RenderSettings& source, CopyMask mask,
                        uint64_t lib, const std::function<RenderSettings(const PhotoRef&)>& fresh,
                        std::chrono::steady_clock::time_point now, std::string_view control = "paste_settings",
                        const std::function<std::optional<PxSize>(const PhotoRef&)>& size_of = {},
                        const std::function<std::optional<Vec2>(const PhotoRef&)>& as_shot_of = {});
// Plan 34 task 2: what that step makes of `current` (target p's): the one function of the paste and of the preset preview, so both show the same picture.
RenderSettings pasted_look(const RenderSettings& current, const RenderSettings& source, CopyMask mask, const PhotoRef& p,
                           const std::function<std::optional<PxSize>(const PhotoRef&)>& size_of = {},
                           const std::function<std::optional<Vec2>(const PhotoRef&)>& as_shot_of = {});
// Plan 15c task 5 (P15c-R9): each target's geometry turned by `op` (rotate_left ... flip_vertical of engine/geometry.hpp) as ONE step `control` ("rotate_right" ...) with `lib`;
// the counts and the skipped rules are apply_paste's.
// Plan 21 (P21-R6): the picture follows a turn or a flip, so the transform is moved with the geometry by the same step (rotate_left ... flip_vertical of both headers).
struct Orient {
    Geometry (*g)(const Geometry&) = nullptr;
    Transform (*t)(const Transform&) = nullptr;
};
GroupResult apply_orient(RecordAccess&, const std::vector<PhotoRef>& targets, const Orient& op, uint64_t lib,
                         const std::function<RenderSettings(const PhotoRef&)>& fresh, std::chrono::steady_clock::time_point now, std::string_view control);
// The same for the photo info (P14b-R9): each target's meta with `change` applied (photo_meta.hpp apply, so a label asked for that the
// photo has clears it) as ONE step control_of(change) with `lib`, its settings exactly the step before's (History::commit_meta). A target
// that would not change is `unchanged` and gets no step; one whose record cannot be read is `skipped`. The journal group is the caller's, as
// with apply_paste; undo_group and redo_group take it back unchanged.
GroupResult apply_meta(RecordAccess&, const std::vector<PhotoRef>& targets, const MetaChange&, uint64_t lib,
                       const std::function<RenderSettings(const PhotoRef&)>& fresh, std::chrono::steady_clock::time_point now);
// position - 1 on each photo whose steps[position - 1].lib == group.id; the others (touched since, no record, unreadable,
// the step folded away) are skipped and keep their settings.
GroupResult undo_group(RecordAccess&, const LibraryGroup&);
// position + 1 on each photo whose steps[position].lib == group.id; the others are skipped.
GroupResult redo_group(RecordAccess&, const LibraryGroup&);

// Plan 14c task 3 (P14c-R6): the membership group of a collection (kind "collection", the group's x = {"c":<id>,"op":"add"|"take"}, its photos the ones that
// really changed). Undo of an "add" takes them out again, of a "take" puts them back; redo the other way. No record is read or written (UI thread, no film
// change). changed = the photos moved, unchanged = those already as the step leaves them (changed since); skipped = ALL the group's photos (`group_photos`,
// else group.count) when the collection is gone, the group's x cannot be read, the store is read only, or the write failed (the store rolled back; its text
// is in *write_error when given). The journal's position moves either way (the caller). A photo that Catalog::add_photos put in the catalog before the
// membership change stays in the catalog on undo: that is the catalog's import, not part of the step.
GroupResult undo_collection_group(CollectionStore&, const LibraryGroup&, const std::vector<PhotoRef>& group_photos, std::string* write_error = nullptr);
GroupResult redo_collection_group(CollectionStore&, const LibraryGroup&, const std::vector<PhotoRef>& group_photos, std::string* write_error = nullptr);
// The "x" of a membership group: {"c":id,"op":"add"|"take"}.
std::string collection_membership_x(uint64_t collection_id, const char* op);

// Plan 25 task 2 (P25-R3): a "metadata" group. Its step data is {"b":<value before>,"a":<value after>} per photo (a photo object of metadata.json; "{}" = empty),
// its "x" is {"what":"keywords"|"title"|...|"country"}.
std::string metadata_step_data(const PhotoMetadata& before, const PhotoMetadata& after);
std::string metadata_group_x(MetaField);
std::string metadata_group_x_keywords();
std::string metadata_group_what(const std::string& x);   // "keywords", "title", ... or "" when x is none of them
// Undo (or redo): each photo whose value now is the step's after (before, for a redo) gets the other one = changed; one that already has the other = unchanged;
// any other (edited after the step, or this photo's data cannot be read) = skipped and left as it is. One store write for all. Everything is skipped (the store
// untouched) when `data` is not as long as `photos`, when the store is not writable, or when the write failed (the store rolled back; its text is in *write_error when
// given). result.photos = the photos changed. The journal's position moves either way (the caller). No record is read or written.
GroupResult walk_metadata_group(MetadataStore&, const std::vector<PhotoRef>& photos, const std::vector<std::string>& data, bool undo, std::string* write_error = nullptr);

// Plan 16 task 2 (P16-R4, R6, R8): virtual copies. source: a master or a copy; copy: the new copy (master_of(source) with its number).
struct CopyPair {
    PhotoRef source, copy;
};
// Each pair's copy gets a NEW record (not History::commit, which drops an unchanged step): photo = copy; start and start_meta = the source's current
// settings and info (its record at its position; no record: fresh(source) and PhotoMeta{}); steps = ONE HistoryStep{control "virtual_copy", the same
// settings, the same info, lib}; position 1. A copy that has a record already (or one that cannot be read) is `skipped`, untouched. changed = records
// written; result.photos = their copies in pair order. The journal group (kind "virtual_copy") is the caller's.
GroupResult apply_virtual_copy(RecordAccess&, const std::vector<CopyPair>& pairs, uint64_t lib,
                               const std::function<RenderSettings(const PhotoRef&)>& fresh, std::chrono::steady_clock::time_point now);
// The smallest n >= 1 with master_of(master) + n neither in `taken` nor with a record (has_record; true also for an unreadable one): a number once used is never reused.
uint32_t free_copy_number(const PhotoRef& master, const std::vector<PhotoRef>& taken, const std::function<bool(const PhotoRef&)>& has_record);
std::string copy_group_x(const char* op, uint64_t collection = 0);   // {"op":"create"|"remove"} (+ "c":id when not 0)
std::string copy_group_op(const std::string& x);                       // "create", "remove" or ""

// The record of a History (steps' `at` cleared); the inverse is History::restore.
PhotoRecord record_of(const History&, const PhotoRef&, uint64_t rev);

}  // namespace otaru::app
