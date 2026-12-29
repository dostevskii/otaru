#include "app/data_guard.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QString>

#include <algorithm>
#include <cwctype>
#include <exception>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"   // is_catalog_name
#include "app/library.hpp"
#include "engine/paths.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

// Absolute and lexically normal; libstdc++ follows no junction or symbolic link here (see the header).
fs::path normal(const fs::path& p, std::error_code& ec) { return fs::weakly_canonical(p, ec).lexically_normal(); }

// Lower case, '\' separators, one '\' at the end ("c:\a\b\"): a prefix is the same folder or one it holds.
std::wstring folder_key(const fs::path& p) {
    std::wstring s = p.native();
    for (wchar_t& c : s) c = c == L'/' ? L'\\' : fold_case(c);
    if (!s.ends_with(L'\\')) s += L'\\';
    return s;
}

// How the folder keyed k stands to the one keyed other: "is", "is inside", "holds"; nullptr for none of them.
const char* relation(const std::wstring& k, const std::wstring& other) {
    return k == other ? "is" : k.starts_with(other) ? "is inside" : other.starts_with(k) ? "holds" : nullptr;
}

// A symbolic link or a junction (libstdc++'s symlink_status reports no junction as a link here).
bool linked(const fs::path& p) {
    const QFileInfo fi(qpath(p));
    return fi.isSymLink() || fi.isJunction();
}

bool real_dir(const fs::path& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() == fs::file_type::directory && !linked(p);
}

}  // namespace

fs::path find_build_root(const fs::path& from) {
    std::error_code ec;
    for (fs::path p = fs::absolute(from, ec).lexically_normal(); !ec && !p.empty(); p = p.parent_path()) {
        std::error_code missing;   // libstdc++ sets it for a plain "not found" too
        if (fs::is_regular_file(p / L"CMakeCache.txt", missing)) return p;
        if (p == p.parent_path()) break;   // the drive's root
    }
    return {};
}

fs::path build_root() { return find_build_root(QCoreApplication::applicationDirPath().toStdWString()); }

std::string data_dir_refusal(const fs::path& d, const fs::path& build_root, const std::vector<fs::path>& args) {
    if (build_root.empty()) return "no build tree: no CMakeCache.txt at or above the exe's folder";
    std::error_code ec;
    const fs::path root = normal(build_root, ec);
    if (ec) return "the build tree " + utf8_of(build_root.native()) + " cannot be resolved: " + ec.message();
    const fs::path below = root.relative_path();
    if (std::count_if(below.begin(), below.end(), [](const fs::path& e) { return !e.empty(); }) < 3)
        return "the build tree " + utf8_of(root.native()) + " is a drive's root or too near one";
    const fs::path dir = normal(d, ec);
    if (ec) return utf8_of(d.native()) + " cannot be resolved: " + ec.message();
    const std::wstring k = folder_key(dir), root_key = folder_key(root);
    if (!k.starts_with(root_key)) return utf8_of(dir.native()) + " is not inside the build tree " + utf8_of(root.native());
    for (fs::path p = dir; folder_key(p).size() > root_key.size(); p = p.parent_path())
        if (linked(p)) return utf8_of(p.native()) + " is a symbolic link or a junction";
    fs::path app;
    try {
        app = normal(app_config_path().parent_path(), ec);
    } catch (const std::exception& e) {
        return std::string("the app's data folder is unknown: ") + e.what();
    }
    if (ec) return "the app's data folder cannot be resolved: " + ec.message();
    if (const char* r = relation(k, folder_key(app))) return utf8_of(dir.native()) + " " + r + " the app's data folder " + utf8_of(app.native());
    for (const fs::path& a : args) {
        const fs::path arg = normal(a, ec);
        if (ec) return "the argument " + utf8_of(a.native()) + " cannot be resolved: " + ec.message();
        if (const char* r = relation(k, folder_key(arg))) return utf8_of(dir.native()) + " " + r + " the argument " + utf8_of(arg.native());
    }
    return {};
}

std::string catalog_dir_refusal(const fs::path& d, const fs::path& build_root, const std::vector<fs::path>& args) {
    if (std::string why = data_dir_refusal(d, build_root, args); !why.empty()) return why;
    return is_catalog_name(d) ? std::string() : utf8_of(d.native()) + " is not a catalog folder (*.otaru)";
}

void clean_data_dir(const fs::path& d, const fs::path& build_root) {
    const auto hex = [](const std::wstring& name) {   // 16 lower-case hex digits, then a dot
        return name.size() > 16 && name[16] == L'.' &&
               std::all_of(name.begin(), name.begin() + 16,
                           [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'); });
    };
    const auto catalog_file = [](const std::wstring& name) {   // catalog.json, catalog.lock, plan 14c: collections.json, either + "." + anything
        for (const std::wstring_view f : {std::wstring_view(L"catalog.json"), std::wstring_view(L"catalog.lock"), std::wstring_view(L"collections.json")})
            if (name == f || (name.size() > f.size() && name.starts_with(f) && name[f.size()] == L'.')) return true;
        return false;
    };
    // The plain files directly in `folder` whose names `ours` takes, when folder is a real directory the guard takes;
    // false (nothing deleted) when it is not.
    const auto clean = [&](const fs::path& folder, const auto& ours) {
        if (!real_dir(folder) || !data_dir_refusal(folder, build_root, {}).empty()) return false;
        std::error_code ec;
        for (fs::directory_iterator it(folder, fs::directory_options::none, ec), end; !ec && it != end;
             it.increment(ec)) {   // not recursive
            std::error_code e;
            const fs::path& p = it->path();
            if (fs::symlink_status(p, e).type() == fs::file_type::regular && !linked(p) && ours(p.filename().native()))
                fs::remove(p, e);
        }
        return true;
    };
    // P14: photos.json, steps.json, P14b: filters.json, P14c: view.json, P25: metadata.json, P27: last_import.json, P28: relink.json, either + "." + anything
    const auto library_file = [](const std::wstring& name) {
        for (const std::wstring_view f : {std::wstring_view(L"photos.json"), std::wstring_view(L"steps.json"), std::wstring_view(L"filters.json"), std::wstring_view(L"view.json"),
                                          std::wstring_view(L"metadata.json"), std::wstring_view(L"last_import.json"), std::wstring_view(L"relink.json")})
            if (name == f || (name.size() > f.size() && name.starts_with(f) && name[f.size()] == L'.')) return true;
        return false;
    };
    const auto group_file = [](const std::wstring& name) {   // P14b-R8: library/steps/<digits>.json, or + "." + anything
        const size_t digits = name.find_first_not_of(L"0123456789");
        return digits != 0 && digits != std::wstring::npos && name.compare(digits, 5, L".json") == 0 &&
               (name.size() == digits + 5 || name[digits + 5] == L'.');
    };
    if (!real_dir(d)) return;
    std::error_code ec;
    // a two level folder, <2 hex>/<file>: the files the second argument takes go, the empty <2 hex> folders and the folder with them
    const auto clean_two_level = [&](const fs::path& top, const auto& ours) {
        if (!real_dir(top)) return;
        std::vector<fs::path> subs;
        for (fs::directory_iterator it(top, fs::directory_options::none, ec), end; !ec && it != end; it.increment(ec)) {
            const std::wstring name = it->path().filename().native();
            const auto h = [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'); };
            if (name.size() == 2 && h(name[0]) && h(name[1])) subs.push_back(it->path());
        }
        for (const fs::path& sub : subs)
            if (clean(sub, ours)) fs::remove(sub, ec);
        fs::remove(top, ec);
    };
    // plan 14b (P14b-R6): the film thumbnails' folder, previews/film/<2 hex>/<16 hex>.jpg
    clean_two_level(d / L"previews" / L"film", hex);
    // plan 22 (R95-3, Task 6): the saved Standard Previews, previews/standard/<2 hex>/<16 hex>_<16 hex>_<w>x<h>_<w>x<h>.jxl (plan 22c; .png before it)
    // and the writer's <16 hex>.<n>.tmp
    const auto standard_file = [&](const std::wstring& name) {
        return name.size() > 17 && (name[16] == L'_' || name[16] == L'.') && hex(name.substr(0, 16) + L".") &&
               (name.ends_with(L".jxl") || name.ends_with(L".png") || name.ends_with(L".tmp"));
    };
    clean_two_level(d / L"previews" / L"standard", standard_file);
    for (const fs::path& folder : {d / L"edits", d / L"previews"})
        if (clean(folder, hex)) fs::remove(folder, ec);   // removes a folder only when it is empty
    if (clean(d / L"library" / L"steps", group_file)) fs::remove(d / L"library" / L"steps", ec);
    if (clean(d / L"library" / L"index", hex)) fs::remove(d / L"library" / L"index", ec);   // plan 14c: the folder index's shards, <16 hex>.json
    if (clean(d / L"library", library_file)) fs::remove(d / L"library", ec);
    if (clean(d, catalog_file)) fs::remove(d, ec);
}

}  // namespace otaru::app
