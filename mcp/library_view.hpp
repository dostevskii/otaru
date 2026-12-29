#pragma once
// A catalog as otaru-mcp reads it while the app may be writing it (plan 33): never a lock, never a write. Every call to refresh() looks at the files'
// times and sizes and reads again only what changed; each file is read whole and let go at once. Used from one thread.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/folder_index.hpp"
#include "app/metadata_store.hpp"
#include "app/photo_filter.hpp"

namespace otaru::mcp {

class LibraryView {
public:
    explicit LibraryView(std::filesystem::path catalog) : dir_(std::move(catalog)) {}   // nothing is read yet

    void refresh();   // first in every call. app::CatalogError when the catalog cannot be read; what was read before is dropped then

    const std::vector<app::PhotoRef>& photos() const { return catalog_->photos(); }
    const app::PhotoRef* find(const std::string& id) const;   // R5: photo_key's text; nullptr for any other text
    // The photo's record now; nullopt: never edited. app::RecordError when it is there and cannot be read.
    std::optional<app::PhotoRecord> record(const app::PhotoRef& p) { return edits_->load(p); }
    std::optional<app::IndexEntry> index(const app::PhotoRef& p) const { return index_->get(p); }
    // The title, the caption and the keywords; the other fields are always empty (R7), so nothing here can send them, nor find a photo by them.
    // Both: app::CatalogError when metadata.json is there and cannot be read, never empty texts; the next refresh() reads it again.
    app::PhotoMetadata metadata(const app::PhotoRef& p) const;
    // All of the fields: for an exported file, never for an answer.
    const app::PhotoMetadata& file_metadata(const app::PhotoRef& p) const;
    const app::Catalog& catalog() const { return *catalog_; }

    // Reads every record state() would read, on several threads; state() alone gives the same answers, one record at a time. progress(done, todo) comes
    // from the caller's thread, about ten times a second. stop: ends after the records being read, and what was read is kept. Returns todo.
    size_t read_records(const std::atomic<bool>& stop, const std::function<void(size_t done, size_t todo)>& progress);

    // What the filter is asked about a photo; each part is read only when it is asked for. A record that cannot be read counts as never edited, as in
    // the app, and is tried again after the next refresh().
    app::PhotoState state(const app::PhotoRef& p, bool with_record, bool with_text, bool with_index);

private:
    struct Stamp {   // a file as the folder lists it; {-1, -1}: not there
        int64_t size = -1, time = -1;
        friend bool operator==(const Stamp&, const Stamp&) = default;
    };
    using Stamps = std::unordered_map<std::string, Stamp>;
    struct Facts {   // of a record: what state() needs of it
        Stamp stamp;
        app::PhotoMeta meta;
        bool edited = false;
        std::string film;
        bool unread = false;   // not there any more, or not readable: refresh() forgets it
    };
    Facts read_facts(const app::PhotoRef& p, const std::string& id, const Stamp& stamp) const;   // from several threads at once
    static Stamp stamp_of(const std::filesystem::path& file);
    static Stamps stamps_in(const std::filesystem::path& folder);   // the .json files, by name

    const std::filesystem::path dir_;
    std::unique_ptr<app::Catalog> catalog_;
    Stamp catalog_stamp_, photos_stamp_, metadata_stamp_;
    std::unordered_map<std::string, size_t> by_id_;   // into photos()
    std::unique_ptr<app::EditStore> edits_;
    Stamps records_;                                  // edits\ as the last refresh() found it
    std::unordered_map<std::string, Facts> facts_;    // by id; good while its stamp is records_'
    std::unique_ptr<app::FolderIndex> index_;
    Stamps shards_;
    std::unique_ptr<app::MetadataStore> metadata_;
    std::unordered_map<std::wstring, app::SearchFacts> search_;   // by path; nodes do not move
};

}  // namespace otaru::mcp
