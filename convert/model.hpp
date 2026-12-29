#pragma once
// Plan 32: what a source catalog (a .lrcat, a folder of XMP files) is read into, and how the converter's passes report a failure, a cancel and
// their progress. Pure data; the readers make it, resolve.hpp looks for the files, write_catalog.hpp makes the OTARU catalog.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/library.hpp"          // network_path
#include "app/metadata_store.hpp"   // PhotoMetadata
#include "app/photo_filter.hpp"     // SmartRules
#include "app/photo_meta.hpp"
#include "app/strings.hpp"

namespace otaru::convert {

using app::network_path;   // refused, or left to be picked anew, before any file call

struct SourceRoot {
    std::wstring original;                 // as the source spells it
    std::filesystem::path folder;          // where it is looked for; empty: no Windows path or a network path, the user must pick (R6)
};
struct SourcePhoto {
    int64_t id = 0, master = 0;            // master 0: the file itself; else the id of the photo this is a virtual copy of
    size_t root = 0;
    std::wstring relative;                 // below the root, '/' or '\', with the file name
    app::PhotoMeta meta;
    app::PhotoMetadata metadata;           // as read, not normalized; keywords as "a > b" (a '>' inside a name already a space)
};
struct SourceCollection {
    std::vector<std::wstring> sets;        // outermost first
    std::wstring name;
    std::vector<int64_t> photos;           // ids, the source's order
    std::optional<app::SmartRules> smart;
};
struct SourceCatalog {
    std::vector<SourceRoot> roots;
    std::vector<SourcePhoto> photos;       // photo files only (is_photo_file); a master before its copies
    std::vector<SourceCollection> collections;
    std::filesystem::path source_folder;   // never written to: the .lrcat's folder, or the XMP folder
};

struct ConvertError : std::runtime_error {
    app::Str text;          // what to say
    std::wstring detail;    // the path or the reason
    ConvertError(app::Str t, std::wstring d) : std::runtime_error(app::narrow(d)), text(t), detail(std::move(d)) {}
};
struct Cancelled {};                       // thrown when stop was set
using Progress = std::function<void(app::Str stage, size_t done, size_t total)>;   // on the calling thread

// One step of a pass: the progress told, then a cancel looked for.
inline void step(const Progress& progress, const std::atomic<bool>& stop, app::Str stage, size_t done, size_t total) {
    if (progress) progress(stage, done, total);
    if (stop) throw Cancelled{};
}

}  // namespace otaru::convert
