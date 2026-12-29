#pragma once
// The self-tests' --data-dir guard (plan 9 P9-R16, pre-flight F1; task 4 fix round 1). Qt Core only, no window.
// Paths are compared made absolute and lexically normal ('..' resolved as Windows itself resolves it), without regard
// to case or separator. libstdc++'s canonical() follows no junction or symbolic link on Windows, so a link is refused
// instead of resolved.
#include <filesystem>
#include <string>
#include <vector>

namespace otaru::app {

// The first folder at or above `from` that holds CMakeCache.txt (build\release for build\release\bin); empty when none.
std::filesystem::path find_build_root(const std::filesystem::path& from);
std::filesystem::path build_root();   // find_build_root(the exe's folder); needs a QCoreApplication

// Empty: d may be a self-test's data folder; else why not (English). Refused when the build root is empty, a drive's
// root or fewer than 3 folders below one; when d is not inside it (the root itself counts as inside); when d or any
// existing folder between it and the root is a symbolic link or a junction; when d is the same as, inside or holds
// the app's own data folder (app_config_path()'s) or an argument (a photo, a folder, --out, --report).
std::string data_dir_refusal(const std::filesystem::path& d, const std::filesystem::path& build_root,
                             const std::vector<std::filesystem::path>& args);
// P9-R26: data_dir_refusal(d, build_root, args), and when that takes d, "not a catalog folder (*.otaru)" unless d's
// last name ends in ".otaru" (any case): a self-test's data folder is a test catalog.
std::string catalog_dir_refusal(const std::filesystem::path& d, const std::filesystem::path& build_root,
                                const std::vector<std::filesystem::path>& args);
// A test catalog's own files and nothing else (P9-R26): the files directly in <d>\edits and <d>\previews whose names
// start with 16 lower-case hex digits and a dot (records, thumbnails, locks, QSaveFile and WIC temp files), never in a
// subfolder, then each of those two folders when it is empty; the files directly in <d>\library named photos.json or
// steps.json, or either followed by a dot (plan 14), then that folder when it is empty; the files directly in <d> named catalog.json or
// catalog.lock, or either followed by a dot (QSaveFile's temp file, QLockFile's .rmlock); then <d> when it is empty.
// Checked where it is used: a folder is gone through (and removed) only when it is a real directory (no link) and
// data_dir_refusal(that folder, build_root, {}) is empty, and an entry is deleted only when it is a plain regular file,
// no link. Never throws.
void clean_data_dir(const std::filesystem::path& d, const std::filesystem::path& build_root);

}  // namespace otaru::app
