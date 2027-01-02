#pragma once
// The photo list and photo identity (plan 9 task 1, P9-R4, P9-R5). Qt Core only, no window.
#include "engine/paths.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <string_view>
#include <vector>

namespace otaru::app {

// One photo as spec 13 identifies it: path + size + modification time (ms since 1970 UTC).
struct PhotoRef {
    std::filesystem::path path;
    uint64_t size = 0;
    int64_t mtime_ms = 0;
    uint32_t copy = 0;   // plan 16: 0 the file itself, n >= 1 its virtual copy n (the catalog's list only)
    friend bool operator==(const PhotoRef&, const PhotoRef&) = default;
};

// plan 16b task 4d (P16b-R24): the photo last viewed in a catalog, its identity as the catalog list has it: the file and the virtual copy number.
struct LastPhoto {
    std::filesystem::path path;
    uint32_t copy = 0;
    friend bool operator==(const LastPhoto&, const LastPhoto&) = default;
};

// The one shape of a user-given path (F5): absolute, lexically_normal, make_preferred (\), drive letter upper case.
// Every other part keeps the case it was given in.
// \\server\share\... keeps its server and share as given; the share itself has no '\' at its end.
std::filesystem::path normal_path(const std::filesystem::path& p);
// What must be there for p to be reached: C:\ or \\server\share\ (libstdc++'s root_path is only "\" for a share path).
std::filesystem::path disk_root(const std::filesystem::path& p);
std::wstring root_text(const std::filesystem::path& p);   // the same for a notice: "C:", "\\server\share"
// The bytes this user may still write in a folder that is there; nullopt: unknown (std::filesystem::space cannot ask a share path).
std::optional<uint64_t> free_bytes(const std::filesystem::path& folder);
// \\server\share, \\?\..., \\.\..., with '/' for any '\': a network or a device path. A look at
// it can make Windows sign in to the server, so the converter and otaru-mcp refuse it before any file call (plan 32, 33).
inline bool network_path(const std::filesystem::path& p) {
    const auto slash = [&](size_t i) { return wide(p).size() > i && (wide(p)[i] == L'/' || wide(p)[i] == L'\\'); };
    return slash(0) && slash(1);
}
// Where p would make Windows sign in: \\server\share, or a \\?\ or other odd one's folder; "" for a path on a drive.
std::wstring network_place(const std::filesystem::path& p);
// Spec 7 "input formats": the RAW extensions and .jpg .jpeg .tif .tiff .png .heic .heif (P17-R2), any case; never a Mac AppleDouble side file (a name starting with "._").
bool is_photo_file(const std::filesystem::path& p);
// s with each character case folded (not ASCII only): how OriginalPaths and an export run (plan 31) compare names.
std::wstring fold_case(std::wstring s);
wchar_t fold_case(wchar_t c);
// The folder as Windows resolves it ("\Device\HarddiskVolume3\..."): junctions, links, subst drives, 8.3 names and ".." are gone. Case folded, no "\" at the
// end; empty: it cannot be opened. std::filesystem::canonical does not follow a junction here (libstdc++). Looks at the disk (plan 33: otaru-mcp's export
// folder, and whether two programs mean the same catalog).
std::wstring real_folder(const std::filesystem::path& p);
// plan 17 task 6 fix (T6-R1): the photos the library knows (catalog and source list), by their path with the case folded, for the export's
// refusal to write over an original. Any thread: the render thread asks it again right before it writes.
class OriginalPaths {
public:
    void set(const std::vector<std::filesystem::path>& paths);   // replaces the whole set (the paths are normal_path's already)
    void add(const std::filesystem::path& p);
    // p through normal_path (. and .. resolved), case ignored; else, when p exists, an original of the same file name (case ignored) that
    // std::filesystem::equivalent says is the same file (mapped drive, UNC, subst, junction, 8.3 name; final review M1)
    bool contains(const std::filesystem::path& p) const;
private:
    mutable std::mutex mu_;
    std::unordered_multimap<std::wstring, std::filesystem::path> by_name_;   // the file name, case folded -> the path as given
};
std::wstring photo_patterns();   // is_photo_file's extensions as a file dialog's patterns: "*.arw *.srf …" (FilterPhotos)
// The photos directly in normal_path(dir) (files, not folders; hidden files left out), in natural name order (P9-R5).
// Each child = normal_path(dir) / the name the disk gave. std::runtime_error: the folder cannot be listed.
std::vector<PhotoRef> list_folder(const std::filesystem::path& dir);
// The given paths that are existing photo files, each normalised path once, in natural name order, then by folder.
std::vector<PhotoRef> list_files(const std::vector<std::filesystem::path>& files);
// P14-R5, the catalog's order: folder path (natural, case ignored), then file name (the same natural compare
// list_folder uses), then plain character order, then the copy number (plan 16). The sort keys are made once per photo.
void sort_by_folder_then_name(std::vector<PhotoRef>& v);
PhotoRef master_of(PhotoRef p);   // plan 16: copy = 0
// A collection member's text (P16-R2): the path for the file itself, path + L"|" + n for copy n ('|' is never in a Windows path)
std::filesystem::path member_path(const PhotoRef& p);
// P16-R3: `listed` (a folder's or files' list) with every photo of `catalog` that is a copy of a listed photo (same path, size,
// time) put right after its master, copies by number; the rest of `listed` as it was
std::vector<PhotoRef> with_copies(std::vector<PhotoRef> listed, const std::vector<PhotoRef>& catalog);
PhotoRef photo_ref(const std::filesystem::path& file);   // through normal_path; size 0, mtime_ms 0 when unreadable
uint64_t fnv1a64(std::string_view bytes);
// hex16(fnv1a64(<UTF-8 path> "\n" <size> "\n" <mtime_ms>)), lower case. Never throws: an unpaired surrogate in the
// path becomes U+FFFD. A virtual copy (plan 16) adds "\ncopy <n>" to that text; the seeds below never see it.
std::string photo_key(const PhotoRef& p);
uint64_t photo_id(const PhotoRef& p);   // the number photo_key writes in hex (the card cache's photo)
uint32_t grain_seed_of(const PhotoRef& p);  // uint32_t(fnv1a64(the same text))
uint32_t leak_seed_of(const PhotoRef& p);   // plan 15 (P15-R6): uint32_t(fnv1a64(the same text + "leak")): the light leak's own seed
std::wstring count_text(size_t n);          // "3,708"

// plan 27 (R7): CRC-32C (Castagnoli, reflected), SSE4.2 _mm_crc32_u64 (Windows 11 24H2 needs SSE4.2, so no fallback).
// crc32c("123456789") == 0xE3069283. Chains: crc32c(b, crc32c(a)) == crc32c(a + b).
uint32_t crc32c(std::span<const std::byte> bytes, uint32_t crc = 0);
// plan 27 (R6): fnv1a64 of the first 64 KiB then the last 64 KiB (the whole file once when it is under 128 KiB).
// std::runtime_error when unreadable.
uint64_t head_tail_hash(const std::filesystem::path& file);

}  // namespace otaru::app
