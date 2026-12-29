#pragma once
// plan 27 task 2 (R3..R6, R8, R11): the import model. Scans a card or folder (or takes the files picked in the Explorer dialog), decides
// per photo what happens (New, InDestination, InCatalog, Duplicate), where a copy goes (date folders, -2 / -3 on a name clash) and runs
// the copy one verified photo at a time with stop and cancel. The source is only read (R2); import is not an undo step (A1).
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/library.hpp"
#include "app/platform.hpp"   // CopyHooks

namespace otaru::app {

enum class ImportMode : uint8_t { Copy, Add };
enum class Organize : uint8_t { ByDate, OneFolder };
struct ImportOptions {
    ImportMode mode = ImportMode::Copy;
    std::filesystem::path source;
    bool subfolders = true;
    std::filesystem::path dest;
    Organize organize = Organize::OneFolder;   // owner H3 2026-12-20: into the selected folder, a saved choice wins
    friend bool operator==(const ImportOptions&, const ImportOptions&) = default;
};
enum class ItemState : uint8_t { New, InDestination, InCatalog, Duplicate };
struct ImportItem {
    PhotoRef src;                  // photo_ref of the source file
    int64_t taken_ms = -1;         // R4; -1: none (or not read)
    int32_t day = 0;               // day_of(taken_ms), else the local date of src.mtime_ms
    ItemState state = ItemState::New;
    std::filesystem::path target;  // Copy: where it goes (R4, R5); InDestination: the file there; Add: src.path
};

// R3. Photo files under root (all levels when subfolders), hidden / system files and folders left out; stop: checked between entries
// (the list so far is returned). std::runtime_error: root cannot be listed.
std::vector<PhotoRef> scan_source(const std::filesystem::path& root, bool subfolders, const std::atomic<bool>& stop);
// plan 28 (R4): the walk behind scan_source and relink's scan_photos. Never into a symlink or junction folder; stops after max_entries entries
// (files and folders; *capped set then). with_stat false: each PhotoRef is the path only (size 0, mtime 0), no stat per file.
// not_entered gets the folders the walk did not go into (plan 32: a junction, a link, one it may not list).
std::vector<PhotoRef> scan_tree(const std::filesystem::path& root, bool subfolders, const std::atomic<bool>& stop, size_t max_entries,
                                bool* capped, bool with_stat, std::vector<std::filesystem::path>* not_entered = nullptr);
// R3. The files picked in the Explorer dialog: photo_ref of each photo (is_photo_file), in the given order; *skipped gets the count
// of the others (not photos, or gone / unreadable since the pick).
std::vector<PhotoRef> picked_photos(const std::vector<std::filesystem::path>& picked, size_t* skipped);
std::optional<int64_t> capture_ms(const std::filesystem::path& file);   // R4: read_header -> exif_summary.taken -> IndexEntry::taken_ms; nullopt: none or unreadable
bool same_photo(const PhotoRef& a, const PhotoRef& b);                  // R6
std::filesystem::path date_folder(int32_t day);                         // L"2026\\2026-12-20"
// R5: wanted when free (not on disk, not in taken), else <stem>-2<ext>, -3 ... up to -kFreeNameMax, then std::runtime_error. The disk compare ignores case (NTFS);
// `taken` is called as it is: a caller that must ignore case folds in its own function. An empty `taken` is none. Defined in free_name.cpp.
constexpr int kFreeNameMax = 9999;
std::filesystem::path free_name(const std::filesystem::path& wanted, const std::function<bool(const std::filesystem::path&)>& taken);
// R4..R6: one item per photo, in (day, taken_ms, name) order. catalog: the catalog's list (copies are ignored). taken: capture_ms in the app,
// a fake in tests; asked once per photo, only for Copy + ByDate (day is the mtime's local date otherwise).
std::vector<ImportItem> plan_import(const std::vector<PhotoRef>& found, const ImportOptions&, const std::vector<PhotoRef>& catalog,
                                    const std::function<std::optional<int64_t>(const std::filesystem::path&)>& taken);
uint64_t bytes_to_copy(const std::vector<ImportItem>&);   // New in Copy mode (a New item whose target is not its own source)
struct ImportProgress { size_t done = 0, total = 0; uint64_t bytes_done = 0, bytes_total = 0; std::filesystem::path file; };
enum class ImportStop : uint8_t { Finished, Cancelled, SourceGone, DiskFull };
struct ImportFailure { std::filesystem::path file; std::wstring why; };
struct ImportResult {
    ImportStop stop = ImportStop::Finished;
    std::vector<PhotoRef> ready;   // photo_ref of every file now in place for the catalog: copied, InDestination, Add's New; item order
    size_t copied = 0, reused = 0, not_done = 0;   // reused: InDestination; not_done: the item in progress + the New never reached, after a stop
    std::vector<ImportFailure> failed;
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> renamed;   // R5: (source, copy) where the copy got -2, -3 ...
    std::vector<std::filesystem::path> temp_left;   // the .otaru-part files that could not be deleted (CopyResult::temp_left), for the end notice
    uint64_t bytes = 0;
    double ms = 0;
};
// R8. progress after each chunk and each item; it returns false to cancel. hooks.fault / tamper reach copy_verified (tests); hooks.on_chunk,
// when set, is called too (a false from either cancels).
ImportResult run_import(const std::vector<ImportItem>& items, const ImportOptions&, const std::function<bool(const ImportProgress&)>& progress,
                        const CopyHooks& hooks = {});
// R11: library\last_import.json. read: missing, unreadable or a newer version -> empty. write: QSaveFile, std::runtime_error.
std::vector<std::filesystem::path> read_last_import(const std::filesystem::path& file);
void write_last_import(const std::filesystem::path& file, const std::vector<PhotoRef>& photos);
// plan 28 (R10): library\last_import.json's member paths, each pair's first (any spelling) -> its second, in place; written only when one changed.
// A missing / unreadable / newer file is left alone. std::runtime_error: the write.
void rekey_last_import(const std::filesystem::path& file, const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& members);

}  // namespace otaru::app
