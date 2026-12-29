#pragma once
// plan 28 task 1 (R2, R4..R7, R20): the relink model. Which catalog photos are missing, the capped folder scan, the "same photo" comparison
// (capture time, camera, size; never the file's size or time), the pairing of missing photos with found files and the folder pairing.
// Photo files are only ever looked at (status, listing, header read); nothing here writes, renames or deletes one.
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/folder_index.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/metadata_store.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

inline constexpr size_t kRelinkScanMax = 200'000;   // R4: entries (files and folders) one scan looks at

// R2. The master paths (p.path.native() as given: the catalog's are normal_path already) of `photos` whose file is not there now; a copy shares its master's. A root (X:\ or \\server\share\)
// that is not there makes every path under it missing with one question. stop: checked between paths (what is known so far is returned).
std::unordered_set<std::wstring> missing_paths(const std::vector<PhotoRef>& photos, const std::atomic<bool>& stop);
bool root_present(const std::filesystem::path& p);   // p's root is there (one std::filesystem::exists of it)

// R4: plan 27's folder walk (hidden / system left out, photo files only), never into a symlink or junction folder, stopping after max_entries entries
// (*capped set then). In sort_by_folder_then_name order. Lists folders only; never opens a file or stats one: each PhotoRef is the path only
// (size 0, mtime 0; plan_relink and pair_folder fill them for the files they pick). std::runtime_error: root cannot be listed.
std::vector<PhotoRef> scan_photos(const std::filesystem::path& root, bool subfolders, const std::atomic<bool>& stop,
                                  size_t max_entries = kRelinkScanMax, bool* capped = nullptr,
                                  std::vector<std::filesystem::path>* not_entered = nullptr);   // scan_tree's

// R5. The reader every relink header read goes through: MainWindow::index_reader when set, else raw::read_header.
using HeaderReader = std::function<raw::RawHeader(const std::filesystem::path&)>;
std::optional<IndexEntry> read_entry(const PhotoRef& file, const HeaderReader&);   // nullopt: the header cannot be read
bool usable(const IndexEntry& missing);                                            // R5: taken_ms() != -1 (an entry with no time cannot link by itself)
bool same_shot(const IndexEntry& missing, const IndexEntry& file);                 // R5: taken_ms (not -1), make, model, width, height all equal
// R8 3: the fields that differ, for Locate's box ("" when none), one line each: "taken 2026-12-20 14:03:11.382 / 14:05:02.100",
// "camera ILCE-7M4 / ILCE-1", "size 7008×4672 / 6000×4000". Only fields the missing photo has stored count. A file entry of nullopt = every
// stored field "unknown".
std::vector<std::wstring> shot_differences(const IndexEntry& missing, const std::optional<IndexEntry>& file);

struct MissingPhoto {
    PhotoRef photo;                    // a master, as the catalog lists it (the old size and mtime)
    std::optional<IndexEntry> entry;   // R5: FolderIndex::get(photo)
};
struct RelinkCandidate {
    PhotoRef file;                     // a file found (a master); size 0 and mtime 0 (scan_photos) are filled by photo_ref when it is picked
    bool in_catalog = false;           // R7: the catalog lists it
    bool untouched = false;            // R7: no record (edits, rating), no metadata, no collection, no copies (the window works it out)
};
struct RelinkMatch {
    PhotoRef from, to;                 // masters
    bool merge = false;                // R7: `to` is an untouched catalog photo
};
struct RelinkPlan {
    std::vector<RelinkMatch> found;        // one to one, catalog order of `from`
    std::vector<PhotoRef> ambiguous;       // R6: two or more files are the same shot, or a file two missing photos chose
    std::vector<PhotoRef> differs;         // R6: files of that name, none the same shot
    std::vector<PhotoRef> needs_locate;    // R5: no index entry, or no capture time in it
    std::vector<PhotoRef> blocked;         // R7: the one file is a catalog photo with edits, a rating or keywords of its own
    std::vector<PhotoRef> not_found;
};
// R5..R7. Names compared whole (with the extension), case ignored. A header is read only for a candidate whose name matches a usable missing photo,
// once per candidate. stop: checked between missing photos (the ones not reached are in no list).
RelinkPlan plan_relink(const std::vector<MissingPhoto>& missing, const std::vector<RelinkCandidate>& candidates, const HeaderReader&,
                       const std::atomic<bool>& stop);
// R20. For each missing photo under old_folder (and its subfolders): new_folder / relative path; status() once, then read_entry + same_shot.
// No folder listing. mark: R7's marks for a path that exists (the window's relink_candidates for one file). tick (may be empty): once per missing photo
// examined (the window's "Checking… N / M").
RelinkPlan pair_folder(const std::filesystem::path& old_folder, const std::filesystem::path& new_folder, const std::vector<MissingPhoto>& missing,
                       const HeaderReader&, const std::function<RelinkCandidate(const PhotoRef&)>& mark, const std::function<void()>& tick = {});
// R8: the deepest folder of p's parents that exists; empty when not even p's root is there.
std::filesystem::path nearest_existing_folder(const std::filesystem::path& p);

// plan 28 task 2 (R10, R11, R13): the key change. Only the catalog changes: records, journal group files, metadata, collections, Previous Import,
// the photo list, the intent file and the cache files under previews\. No photo file is opened for writing, moved, renamed or deleted.
struct RelinkPair {
    PhotoRef from, to;                 // one catalog entry: a master or copy n on both sides (same copy number)
    bool merge = false;                // R7, on the master's pair only
};
// R10: each match's master pair, then a pair for every copy of `from` in the catalog list (copy order).
std::vector<RelinkPair> with_copy_pairs(const std::vector<RelinkMatch>&, const std::vector<PhotoRef>& catalog);
struct RelinkStores {
    Catalog& catalog;
    EditStore& edits;
    LibraryJournal& journal;
    MetadataStore& metadata;
    CollectionStore& collections;
    std::filesystem::path intent;      // <catalog>\library\relink.json
    std::filesystem::path last_import; // <catalog>\library\last_import.json
};
// C13: why a master (and its copies) is not relinked; Task 3 turns it into text through strings.*.
enum class RelinkSkipWhy {
    FromNotListed,          // the catalog does not list `from` (as given)
    FromRecordUnreadable,   // from's record is there but cannot be read: it would stop the key change half way
    FromStoreReadOnly,      // re-review New 3: from's keywords/Metadata or a plain collection's membership sit in a file a newer OTARU wrote (read only)
    ToListed,               // the catalog lists `to` already (a merge: more than the untouched master entry)
    ToHasRecord,            // `to` has a record (or one that cannot be read)
    ToHasMetadata,          // `to`'s path holds keywords or Metadata fields
    ToInCollection,         // `to` is a member of a collection
    ToGone,                 // the found file is not there any more
    ToInBatch,              // an earlier pair of the same batch has this `to`, any pair has it as `from`, or an earlier pair has this `from`
};
struct RelinkSkip { PhotoRef from; RelinkSkipWhy why; };
struct RelinkCheck { std::vector<RelinkPair> go; std::vector<RelinkSkip> skipped; };   // a master skipped takes its copies with it
// R11 step 0. Final review I2: a copy pair whose `from` the list does not hold is dropped (never a verdict on its master); for each master that goes, every
// copy of it that a virtual_copy group lists and the list does not (a removed copy) is added to `go`, onto a free key (no record, not listed, no member).
RelinkCheck check_relink(const std::vector<RelinkPair>&, RelinkStores&);
struct RelinkHooks { std::function<void(int stage)> after_stage; };   // tests: throws after stage 1..5 to act as a crash
// R11 steps 1..6. No journal group is added (R12). std::runtime_error (std::logic_error, RecordError): a stage failed; the intent stays and
// finish_relink completes it. An intent already there is finished first (never overwritten), and `go` is checked again after it (pairs that
// no longer pass are left out); when that finish throws or leaves the intent alone (unreadable, newer), this throws with nothing changed.
void relink_catalog(const std::vector<RelinkPair>& go, RelinkStores&, const RelinkHooks& = {});
// R11 on open: nullopt = no intent file; else "" when it was finished (the file removed), or the reason it was left alone (unreadable, newer: the
// catalog untouched). A stage that fails throws as in relink_catalog (the intent stays). hooks.after_stage: 2..5, as relink_catalog's (tests).
std::optional<std::wstring> finish_relink(RelinkStores&, const RelinkHooks& = {});
// R13: each (old, new) inside `previews` renamed (C6: new's folder made first); a missing old, an existing new or a path outside `previews` is
// skipped. Returns how many moved. Never throws.
size_t rename_caches(const std::filesystem::path& previews, const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& moves);

// plan 28 task 3 (R13, N4, N6): the cache files of a pair inside `previews`, old -> new names; nothing is touched. Empty when the pair's size or mtime differ
// (the file may have other content). The grid thumbnail (previews\<photo_key>.jpg) always; the film thumbnail and the saved Standard Preview only when
// `record` is set (N4): the film one under film_key(photo_id, record's current settings, ae byte of `auto_exposure`, engine_stamp, gamut), the Standard
// files of the old photo whose tag is standard_tag(old id, the same settings with auto_exposure, gamut, engine_stamp) (named like the old one after the id).
std::vector<std::pair<std::filesystem::path, std::filesystem::path>> cache_moves(const RelinkPair&, const std::filesystem::path& previews,
                                                                                 const std::optional<PhotoRecord>& record, bool auto_exposure,
                                                                                 OutputGamut gamut, std::string_view engine_stamp);

// plan 28 (R15), plan 32 task 2: files another program changed (or that came back): the records follow their new size and time, for any number of files.
struct FollowResult {
    size_t changed = 0;                // files whose size or time is another one than the list's (the two below among them)
    std::vector<PhotoRef> kept_old;    // photos as listed (a master or a copy), whose new key already has a record: neither moved (R15), the list takes the new values
    std::vector<PhotoRef> stays;       // masters as listed, whose file did not follow because of a failure: the list must keep the values of it and its copies, the next open tries again
    std::string failed;                // the first failure's text; the other files still go on
};
// `now`: files as the disk has them (masters; a copy among them is not looked at). Each listed photo of the same path with another size or time: its record
// and its copies' records go to the new key, then the journal's entries of those that moved or had no record. The list itself is the caller's to change,
// after this. Again-safe. Never throws for a record or a journal file. A file whose values are the same costs one lookup.
// A photo whose new key has a record is left out alone (kept_old), a record that cannot be read too; the file's others move. Any other failure (a lock, a
// full disk) is tried once more; then the file's moved records go back and it is in `stays`. When one cannot go back either, the file is in `stays` all the
// same, that record at its new key: out of view only until the next open, which finds it there and moves the rest; the new values in the list would leave
// what did not move behind the old key for good.
// next (may be empty): asked before each changed file with its listed photos' count (it and its copies); false = stop: this file and the rest are in `stays`.
FollowResult follow_changed_files(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& listed, EditStore&, LibraryJournal*,
                                  const std::function<bool(size_t photos)>& next = {});
size_t changed_photos(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& listed);   // how many listed photos (copies too) follow_changed_files would look at

}  // namespace otaru::app
