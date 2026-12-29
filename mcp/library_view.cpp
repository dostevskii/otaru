#include "mcp/library_view.hpp"

#include <QDateTime>
#include <QDirIterator>
#include <QFileInfo>
#include <QThread>
#include <QTimeZone>

#include <algorithm>
#include <exception>
#include <iostream>
#include <mutex>
#include <thread>

#include "app/controls.hpp"      // app_default_settings
#include "app/edited_marks.hpp"  // is_edited, current_meta, current_film
#include "app/edits_json.hpp"    // record_from
#include "app/save_file.hpp"     // read_file

namespace otaru::mcp {

namespace fs = std::filesystem;
using namespace app;

namespace {
QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }
}  // namespace

LibraryView::Stamp LibraryView::stamp_of(const fs::path& file) {
    const QFileInfo f(qpath(file));
    return f.exists() ? Stamp{f.size(), f.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()} : Stamp{};
}

LibraryView::Stamps LibraryView::stamps_in(const fs::path& folder) {   // one listing: the size and time come with each name, no file is opened
    Stamps v;
    for (QDirIterator it(qpath(folder), {QStringLiteral("*.json")}, QDir::Files); it.hasNext();) {
        const QFileInfo f = it.nextFileInfo();
        v.emplace(f.completeBaseName().toStdString(), Stamp{f.size(), f.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()});
    }
    return v;
}

void LibraryView::refresh() {
    // Each stamp is taken before its file is read: a save in between makes the next refresh() read it again.
    const Stamp list = stamp_of(dir_ / L"library" / L"photos.json"), top = stamp_of(dir_ / L"catalog.json");
    if (!catalog_ || list != photos_stamp_ || top != catalog_stamp_) {
        catalog_.reset();
        catalog_ = Catalog::open_read_only(dir_);
        catalog_stamp_ = top;
        photos_stamp_ = list;
        by_id_.clear();
        by_id_.reserve(photos().size());
        for (size_t i = 0; i < photos().size(); ++i) by_id_.emplace(photo_key(photos()[i]), i);
        if (!edits_) edits_ = std::make_unique<EditStore>(catalog_->edits_dir());   // makes its folder only with a first save, and none is made here
    }
    if (const Stamp s = stamp_of(catalog_->metadata_file()); !metadata_ || metadata_->read_error() || s != metadata_stamp_) {   // not read the last time: again
        metadata_ = std::make_unique<MetadataStore>(catalog_->metadata_file());
        metadata_stamp_ = s;
        search_.clear();
    }
    if (Stamps s = stamps_in(catalog_->index_dir()); !index_ || s != shards_) {
        index_ = std::make_unique<FolderIndex>(catalog_->index_dir());   // reads a folder's shard when it is asked about; want(), which writes, is never called
        shards_ = std::move(s);
    }
    records_ = stamps_in(catalog_->edits_dir());
    std::erase_if(facts_, [](const auto& f) { return f.second.unread; });
}

const PhotoRef* LibraryView::find(const std::string& id) const {
    const auto it = by_id_.find(id);
    return it == by_id_.end() ? nullptr : &photos()[it->second];
}

const PhotoMetadata& LibraryView::file_metadata(const PhotoRef& p) const {
    if (metadata_->read_error()) throw CatalogError(CatalogFault::Unreadable, "metadata.json cannot be read");
    return metadata_->get(p.path);
}

PhotoMetadata LibraryView::metadata(const PhotoRef& p) const {
    const PhotoMetadata& all = file_metadata(p);
    PhotoMetadata m;
    m.keywords = all.keywords;
    for (const MetaField f : {MetaField::Title, MetaField::Caption}) m.fields[size_t(f)] = all.fields[size_t(f)];
    return m;
}

// What EditStore::load gives (read_record in edits.cpp), but on several threads at once, and only one of them parses: the C library's strtod, which the
// parser calls for each number, holds one lock for the whole process, and 16 threads in it are far slower than one. The parse is a tenth of the work.
LibraryView::Facts LibraryView::read_facts(const PhotoRef& p, const std::string& id, const Stamp& stamp) const {
    std::string why;
    try {
        if (const std::optional<std::string> text = read_file(catalog_->edits_dir() / (id + ".json"), why)) {
            static std::mutex parser;
            nlohmann::json j;
            {
                const std::lock_guard lock(parser);
                j = nlohmann::json::parse(shallow_json(*text));
            }
            const PhotoRecord r = record_from(j);
            const PhotoRef& q = r.photo;
            if (q.size == p.size && q.mtime_ms == p.mtime_ms && q.copy == p.copy && photo_key(q) == id) return {stamp, current_meta(r), is_edited(r), current_film(r)};
            why = "the record of another photo";
        }
    } catch (const nlohmann::json::exception& e) {
        why = e.what();
    } catch (const RecordError& e) {
        why = e.what();
    }
    if (!why.empty()) std::cerr << "otaru-mcp: " + id + ".json: " + why + "\n";   // in one piece: several threads. Empty: gone since the listing
    return {stamp, {}, false, app_default_settings().film, true};
}

size_t LibraryView::read_records(const std::atomic<bool>& stop, const std::function<void(size_t, size_t)>& progress) {
    struct Work {
        const PhotoRef* photo;
        const std::string* id;
        Stamp stamp;
        Facts* facts;   // a node of facts_: it does not move, and only one thread has it
    };
    std::vector<Work> todo;
    for (const auto& [id, i] : by_id_)
        if (const auto now = records_.find(id); now != records_.end())
            if (Facts& f = facts_[id]; f.stamp != now->second) todo.push_back({&photos()[i], &id, now->second, &f});

    std::atomic<size_t> next{0}, done{0};
    std::mutex m;
    std::exception_ptr failed;   // the first one
    std::atomic<bool> give_up{false};
    const auto work = [&] {
        try {
            for (size_t i; !stop && !give_up && (i = next++) < todo.size(); ++done) *todo[i].facts = read_facts(*todo[i].photo, *todo[i].id, todo[i].stamp);
        } catch (...) {
            const std::lock_guard lock(m);
            if (!failed) failed = std::current_exception();
            give_up = true;
        }
    };
    const size_t threads = size_t(std::clamp(int(std::thread::hardware_concurrency()) - 2, 1, 16));
    std::vector<std::unique_ptr<QThread>> pool;
    for (size_t t = 0; t < std::min(threads, todo.size()); ++t) {
        pool.emplace_back(QThread::create(work));
        pool.back()->start();
    }
    for (const auto& t : pool)
        while (!t->wait(100)) progress(done, todo.size());
    if (failed) std::rethrow_exception(failed);
    return todo.size();
}

PhotoState LibraryView::state(const PhotoRef& p, bool with_record, bool with_text, bool with_index) {
    PhotoState s;
    s.film = app_default_settings().film;
    if (with_record) {
        const std::string id = photo_key(p);
        if (const auto now = records_.find(id); now != records_.end()) {
            Facts& f = facts_[id];
            if (f.stamp != now->second) f = read_facts(p, id, now->second);
            s.meta = f.meta;
            s.edited = f.edited;
            s.film = f.film;
        }
    }
    if (with_text) {
        auto it = search_.find(p.path.native());
        if (it == search_.end()) it = search_.emplace(p.path.native(), search_facts(p.path, metadata(p))).first;
        s.search = &it->second;
    }
    if (with_index) s.index = index_->get(p);
    return s;
}

}  // namespace otaru::mcp
