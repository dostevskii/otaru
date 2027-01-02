#pragma once
// The catalog (plan 9 task 6b, P9-R26; spec 6 item 61, 13 "카탈로그"): one folder <name>.otaru holding catalog.json
// {"version":2,"name":"<name>","recent_folders":["<path>",…],"output_gamut":"oklch"|"cam16_classic"} (the last only
// once chosen, P10-R2; keys this OTARU does not know are written back as read), library\photos.json (the photo
// list, P14-R5: {"version":1,"photos":[{"p":"<path>","s":size,"m":mtime_ms}]}, sorted, no path twice; plan 16: version 2 when it holds a
// virtual copy, an entry then may hold "c", the copy number >= 1, and a (path, copy) is once), library\filters.json
// (plan 14b: the filters, P14b-R11), library\view.json (plan 14c: the sorts) and library\index\ (the folder index), edits\ (the
// per-photo records, Task 7) and previews\ (the thumbnails' disk cache, P9-R8), and catalog.lock while it is open.
// Version 1 catalog.json files (plan 9..13: no photo list) open as they are and are never written by opening; any
// write of catalog.json writes version 2. The photos stay where they are. A catalog name OTARU picks itself is English only, '_' for spaces (the
// owner, 2026-11-19); a name the user types is kept as typed. Qt Core only, no window.
#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/library.hpp"      // PhotoRef
#include "app/photo_filter.hpp"   // FilterBook
#include "app/photo_sort.hpp"     // SortBook
#include "engine/settings.hpp"   // OutputGamut

class QLockFile;

namespace otaru::app {

inline constexpr int kCatalogVersion = 2;
inline constexpr size_t kRecentCatalogs = 10;   // File › Open Recent Catalog keeps this many (app.json)
inline constexpr size_t kRecentFolders = 10;    // P9-R6: File › Recent Folders keeps this many (the catalog's)

enum class CatalogFault { Missing, Locked, Unreadable, Newer, NotCatalog };

struct CatalogError : std::runtime_error {   // what(): one English line (test lines); the screen's text by fault
    CatalogFault fault;
    CatalogError(CatalogFault f, const std::string& why) : std::runtime_error(why), fault(f) {}
};

// <documents>\OTARU\OTARU_Catalog.otaru; empty when documents is
std::filesystem::path default_catalog_path(const std::filesystem::path& documents);
bool is_catalog_name(const std::filesystem::path& p);   // its last name ends in ".otaru", any case
std::filesystem::path catalog_path_from(const std::filesystem::path& picked);   // normal_path, ".otaru" added if not

struct CatalogRelink {   // plan 28: one catalog entry's new values (Catalog::relink)
    PhotoRef from, to;
    bool merge = false;   // R7: drop the listed `to` master entry first
};

class Catalog {
public:
    // Opens normal_path(dir), in this order: not a catalog name -> NotCatalog. Missing -> with create the folder is
    // made (and its parents), else Missing (a folder that cannot be made: Missing). Not a folder -> NotCatalog. The
    // lock (QLockFile catalog.lock, never stale by age: only when the process holding it is gone): held elsewhere ->
    // Locked, another failure -> Unreadable. No catalog.json: written new only with create and nothing but
    // catalog.lock in the folder, else NotCatalog with create, Missing without (a new one that cannot be written:
    // Unreadable). Read: not a JSON object, "version" not a whole number >= 1 -> Unreadable; "version" >
    // kCatalogVersion -> Newer; then "name" present but not a string, "recent_folders" present but not an array of
    // strings, "output_gamut" present but not a string -> Unreadable ("output_gamut" missing, or a string that is
    // neither "oklch" nor "cam16_classic": Oklch, the file left as read); then library\photos.json when it is there
    // (missing = no photos; not the shape above -> Unreadable, the file untouched). Opening writes nothing to a catalog.json that
    // is there. On a failure the lock is let go and only what this call made goes (catalog.lock, the
    // folder when it made it and it is empty); nothing else is written or deleted. A catalog opens as itself with
    // create too. Throws CatalogError (bad_alloc).
    static std::unique_ptr<Catalog> open(const std::filesystem::path& dir, bool create);
    // Plan 33 task 1: the same read for another program (otaru-mcp) while a window has the catalog open: no lock taken or looked at, nothing made,
    // nothing written. Throws as open(dir, false) does, never Locked. A file that a save is replacing at that moment is waited for (kSavePatience);
    // catalog.json and photos.json are each read whole and let go at once, but are not of one moment. Whatever writes or changes the list through
    // this object (and its list_copy) is std::logic_error, the memory values as they were; that means save_as too.
    static std::unique_ptr<Catalog> open_read_only(const std::filesystem::path& dir);
    bool created() const { return created_; }   // this open wrote catalog.json: the catalog is new, not one that was there (plan 32)
    ~Catalog();   // lets the lock go
    Catalog(const Catalog&) = delete;
    Catalog& operator=(const Catalog&) = delete;

    const std::filesystem::path& dir() const { return dir_; }
    std::filesystem::path edits_dir() const { return dir_ / L"edits"; }        // Task 7, 8
    std::filesystem::path library_dir() const { return dir_ / L"library"; }   // P14-R5: photos.json
    std::filesystem::path previews_dir() const { return dir_ / L"previews"; }  // the thumbnails' disk cache (P9-R8)
    // previews_dir()\sub for a cache that deletes there, or "" (no disk cache) when one of the two is a link: a catalog somebody sent could point it
    // at the user's own pictures.
    std::filesystem::path cache_dir(const wchar_t* sub = L"") const;
    // plan 14c task 3: the collections (CollectionStore's file). Not named by catalog.json; an open writes nothing; save_as copies it when it is there.
    std::filesystem::path collections_file() const { return dir_ / L"collections.json"; }
    // plan 25 task 1: the keywords and Metadata fields (MetadataStore's file); inside library\, so save_as already copies it.
    std::filesystem::path metadata_file() const { return library_dir() / L"metadata.json"; }
    // Every network_place its files name, each once (the case aside): the photos, the recent folders, and what every .json file of library\ and library\steps\ could
    // put back into the list. Reads those files; looks at no path.
    std::vector<std::wstring> network_places() const;
    std::wstring name() const;   // the folder's name without ".otaru" (the screen's name)
    const std::vector<std::filesystem::path>& recent_folders() const { return recent_; }   // newest first, at most 10
    // The memory value, then catalog.json written again at once through QSaveFile (a temp file renamed over it), its
    // other keys as read. std::runtime_error when it cannot be written (the memory value changed all the same).
    void set_recent_folders(std::vector<std::filesystem::path> v);
    // P10-R2: the output gamut every render of this catalog uses (Settings › Output gamut); not an undo step, not in
    // the per-photo records.
    OutputGamut output_gamut() const { return gamut_; }
    // The memory value, then catalog.json written again at once through QSaveFile, its other keys as read
    // (set_recent_folders' way). std::runtime_error when it cannot be written (the memory value changed all the same).
    void set_output_gamut(OutputGamut g);

    // Spec 6 item 76: a step was made in this catalog while Auto Exposure was on ("edited_with_ae": true in catalog.json,
    // never written false). Turning Auto Exposure off warns while it is set. set_edited_with_ae writes it at once (the
    // other keys as read); nothing when it is set already. std::runtime_error when it cannot be written (the memory
    // value changed all the same). Not undone by undoing the steps: it says "ever".
    bool edited_with_ae() const { return edited_with_ae_; }
    void set_edited_with_ae();

    // P14-R5: the catalog's photos in sort_by_folder_then_name order, no path twice.
    const std::vector<PhotoRef>& photos() const { return photos_; }
    // Adds the photos (a path already there once only; a different size/time replaces the value). Returns how many are
    // new. When anything changed: the memory list, then catalog.json (version 2) and library\photos.json written at
    // once, in that order; nothing changed writes nothing. std::runtime_error when a write fails (the memory list
    // changed all the same).
    size_t add_photos(const std::vector<PhotoRef>& v);
    // old_ref's (path, copy) in the list -> its value becomes `now` (add_photos' write); false when it is not there.
    bool replace_photo(const PhotoRef& old_ref, const PhotoRef& now);
    // Plan 16 (P16-R3): photos.json version 2 = entries may hold "c" (a whole number >= 1); it is written as version 2 only while the
    // list holds a copy, else as version 1 (a catalog without copies keeps its bytes). A master whose size or time changes (add_photos,
    // replace_photo) gives the same values to every copy of its path.
    // Takes the given virtual copies out of the list: returns how many were there. std::invalid_argument for a photo with copy == 0
    // (the file itself is never removed), nothing changed then. add_photos' write when any was found.
    size_t remove_photos(const std::vector<PhotoRef>& copies);
    // Owner 2026-12-14, Remove from Catalog: the same for any photo of the list, a master too (its copies are the caller's to give: they stay if not named). The
    // photo files are never touched; the records stay. add_photos' write when any was found.
    size_t remove_listed(const std::vector<PhotoRef>& v);
    // Plan 28 (R10): each pair's `from` entry (path, copy) gets `to`'s values; a merge pair first drops the listed `to` master entry. One photos.json
    // write (add_photos' write, nothing when nothing changed); sorted as always. Again-safe (no `from` entry = done, the merge too). A plain pair
    // whose `to` entry is listed already is left out (a replay after `from` was listed again).
    void relink(const std::vector<CatalogRelink>& v);
    // Plan 28 fix round 1 (C1): a copy of the folder, json and list with no lock, for a worker's relink (the window's own object is not touched meanwhile);
    // adopt_list takes the copy's list back (it holds what the worker wrote to disk).
    std::unique_ptr<Catalog> list_copy() const;
    void adopt_list(Catalog&& from);
    // Plan 14b task 7 (P14b-R11): library\filters.json, the filter of each source and the Lock Filter switch ({"version":1,
    // "lock":…,"by_source":{…}}; see FilterBook). Missing or not readable: no filters, and the open never fails for it; values
    // this OTARU does not know are skipped; a newer version's file is read and never written. set_filters: the memory value,
    // then the file at once through QSaveFile (nothing written for a newer file); std::runtime_error when it cannot be
    // written (the memory value changed all the same). Not an undo step. save_as copies the file with library\.
    const FilterBook& filters() const { return filters_; }
    void set_filters(FilterBook b);
    bool filters_writable() const { return !filters_newer_; }
    // Plan 14c task 5 (P14c-R11): library\view.json, the sort of each source ({"version":1,"by_source":{…}}; see SortBook). Missing or
    // not readable: the defaults, and an open writes nothing and never fails for it; a newer version's file is read and never
    // written. set_view: the memory value, then the file at once through QSaveFile (std::runtime_error when it cannot be written,
    // the memory value changed all the same). Not an undo step. save_as copies the file with its library folder.
    const SortBook& view() const { return view_; }
    void set_view(SortBook b);
    // plan 14c task 5: the folder index's shards (FolderIndex's folder); made when the first shard is written, copied by save_as with the rest of library
    std::filesystem::path index_dir() const { return library_dir() / L"index"; }

    // P14-R6: a copy of this catalog at normal_path(dir): catalog.json ("name" = the new folder's name, version 2, the
    // other keys as they are), library\* and edits\*.json; not previews\, not catalog.lock. Only when dir is a
    // catalog name, does not exist or is an empty folder, and is neither this catalog's folder nor inside it. The
    // source is not changed and stays open. std::runtime_error when refused or a copy fails; then what this call made
    // is gone again (its new folders, or the copies in the empty folder). The caller flushes the EditStore first.
    void save_as(const std::filesystem::path& dir) const;

private:
    Catalog() = default;
    static std::unique_ptr<Catalog> open_as(const std::filesystem::path& dir, bool create, bool read_only);
    void must_be_writable() const;   // std::logic_error in a read-only one; first in every function that writes or changes a value
    bool read_only_ = false;
    std::filesystem::path dir_;
    std::unique_ptr<QLockFile> lock_;
    bool created_ = false;
    std::string json_;   // catalog.json's object as read or made, compact: its other keys go back as they were
    std::vector<std::filesystem::path> recent_;
    std::vector<PhotoRef> photos_;
    void write_photos();   // catalog.json (version 2), then library\photos.json
    void write_catalog_json(const std::string& text);   // text + newline through QSaveFile; throws runtime_error
    OutputGamut gamut_ = OutputGamut::Oklch;
    bool edited_with_ae_ = false;
    FilterBook filters_;
    SortBook view_;
    bool view_newer_ = false;      // library\view.json is a newer OTARU's: read, never written
    bool filters_newer_ = false;   // library\filters.json is a newer OTARU's: read, never written
};

}  // namespace otaru::app
