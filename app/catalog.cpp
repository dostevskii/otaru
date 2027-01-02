#include "app/catalog.hpp"

#include <QLockFile>
#include <QString>

#include <algorithm>
#include <cwctype>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/library.hpp"   // normal_path
#include "app/film_store.hpp"
#include "app/qt_text.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;   // keys in the order read: a person's edits stay where they were

namespace {

constexpr std::wstring_view kSuffix = L".otaru";


// save_file: a crash leaves the old file or the new one, never half of one. Empty on success, else why.
std::string write_atomic(const fs::path& file, const std::string& text) { return save_file(file, text).why; }

// a is b or inside b (case ignored, as Windows compares)
bool same_or_inside(const fs::path& a, const fs::path& b) {
    const std::wstring x = fold_case(wide(a)), y = fold_case(wide(b));
    return x == y || (x.size() > y.size() && x.starts_with(y) && x[y.size()] == fs::path::preferred_separator);
}

}  // namespace

std::vector<std::wstring> Catalog::network_places() const {
    std::vector<std::wstring> out;
    std::unordered_set<std::wstring> seen;
    const auto add = [&](const fs::path& p) {
        if (std::wstring place = network_place(p); !place.empty() && seen.insert(fold_case(place)).second) out.push_back(std::move(place));
    };
    for (const PhotoRef& p : photos_) add(p.path);
    for (const fs::path& p : recent_) add(p);
    const auto walk = [&](const auto& self, const nlohmann::json& j) -> void {   // any text that reads as such a path, wherever it stands
        if (j.is_string()) add(widen(j.get_ref<const std::string&>()));
        if (!j.is_structured()) return;
        for (const auto& [key, v] : j.items()) {
            if (j.is_object()) add(widen(key));
            self(self, v);
        }
    };
    std::string unread;   // a file that cannot be read puts nothing back either
    for (const fs::path& dir : {library_dir(), library_dir() / L"steps"}) {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (fold_case(wide(it->path().extension())) != L".json") continue;
            const auto text = read_file(it->path(), unread);
            // a JSON text that starts with a slash of either kind is always written "\ or "/ : the large files of a catalog without one are not parsed
            if (!text || (text->find("\"\\") == std::string::npos && text->find("\"/") == std::string::npos)) continue;
            if (const auto j = nlohmann::json::parse(shallow_json(*text), nullptr, false); !j.is_discarded()) walk(walk, j);
        }
    }
    return out;
}

fs::path default_catalog_path(const fs::path& documents) {
    return documents.empty() ? fs::path() : documents / L"OTARU" / L"OTARU_Catalog.otaru";
}

bool is_catalog_name(const fs::path& p) {
    const std::wstring n = p.filename().wstring();
    return n.size() >= kSuffix.size() &&
           std::equal(kSuffix.begin(), kSuffix.end(), n.end() - ptrdiff_t(kSuffix.size()),
                      [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
}

fs::path catalog_path_from(const fs::path& picked) {
    fs::path p = normal_path(picked);
    if (!is_catalog_name(p)) p += std::wstring(kSuffix);
    return p;
}

fs::path Catalog::cache_dir(const wchar_t* sub) const {
    const fs::path all = previews_dir(), one = *sub ? all / sub : all;
    return is_link(all) || is_link(one) ? fs::path() : one;
}

std::unique_ptr<Catalog> Catalog::open(const fs::path& dir, bool create) { return open_as(dir, create, false); }

std::unique_ptr<Catalog> Catalog::open_read_only(const fs::path& dir) { return open_as(dir, false, true); }

std::unique_ptr<Catalog> Catalog::open_as(const fs::path& dir, bool create, bool read_only) {
    fs::path d;
    try {
        d = normal_path(dir);
    } catch (const std::exception& e) {
        throw CatalogError(CatalogFault::Missing, narrow(dir.wstring()) + " cannot be resolved: " + e.what());
    }
    const std::string at = narrow(d.wstring());
    if (!is_catalog_name(d)) throw CatalogError(CatalogFault::NotCatalog, "not a catalog name (*.otaru): " + at);
    std::error_code ec;
    const fs::file_status st = fs::status(d, ec);   // a drive that is not there: not found (or none)
    bool made = false;
    if (!fs::exists(st)) {
        if (!create) throw CatalogError(CatalogFault::Missing, "no catalog at " + at);
        fs::create_directories(d, ec);
        if (ec) throw CatalogError(CatalogFault::Missing, "cannot make " + at + ": " + ec.message());
        made = true;
    } else if (!fs::is_directory(st)) {
        throw CatalogError(CatalogFault::NotCatalog, "not a folder: " + at);
    }

    std::unique_ptr<Catalog> c(new Catalog);
    c->dir_ = d;
    c->read_only_ = read_only;
    // On a failure: the lock let go (its file removed), the folder removed when this call made it and it is empty.
    const auto fail = [&](CatalogFault f, const std::string& why) {
        c.reset();
        std::error_code ignored;
        if (made) fs::remove(d, ignored);
        throw CatalogError(f, why + ": " + at);
    };
    if (!read_only) {
        c->lock_ = std::make_unique<QLockFile>(qpath(d / L"catalog.lock"));
        c->lock_->setStaleLockTime(0);   // never stale by age; Qt removes it when the process holding it is gone
        if (!c->lock_->tryLock(0))
            fail(c->lock_->error() == QLockFile::LockFailedError ? CatalogFault::Locked : CatalogFault::Unreadable,
                 "catalog locked or not lockable");
    }

    const fs::path file = d / L"catalog.json";
    if (!fs::exists(fs::status(file, ec))) {
        if (!create) fail(CatalogFault::Missing, "no catalog.json");
        bool empty = true;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
            empty = empty && it->path().filename() == L"catalog.lock";
        if (ec || !empty) fail(CatalogFault::NotCatalog, "neither empty nor a catalog");
        Json j;
        j["version"] = kCatalogVersion;
        j["name"] = narrow(c->name());
        j["recent_folders"] = Json::array();
        c->json_ = j.dump();
        if (const std::string why = write_atomic(file, c->json_ + "\n"); !why.empty())
            fail(CatalogFault::Unreadable, "cannot write catalog.json (" + why + ")");
        c->created_ = true;
        return c;
    }
    std::string unread;   // why a file could not be read
    const std::optional<std::string> text = read_file(file, unread);
    if (!text) fail(CatalogFault::Unreadable, "cannot read catalog.json");
    const Json j = Json::parse(shallow_json(*text), nullptr, false);   // invalid: discarded, not an object
    if (!j.is_object()) fail(CatalogFault::Unreadable, "catalog.json is not a JSON object");
    const auto version = j.find("version");
    if (version == j.end() || !version->is_number_integer() || *version < 1)
        fail(CatalogFault::Unreadable, "catalog.json has no whole version >= 1");
    if (*version > kCatalogVersion) fail(CatalogFault::Newer, "catalog.json made by a newer OTARU");
    if (const auto name = j.find("name"); name != j.end() && !name->is_string())
        fail(CatalogFault::Unreadable, "catalog.json's name is not a string");
    if (const auto list = j.find("recent_folders"); list != j.end()) {
        if (!list->is_array()) fail(CatalogFault::Unreadable, "catalog.json's recent_folders is not an array");
        for (const Json& e : *list) {
            if (!e.is_string()) fail(CatalogFault::Unreadable, "catalog.json's recent_folders holds a non-string");
            if (c->recent_.size() < kRecentFolders) c->recent_.push_back(widen(e.get<std::string>()));
        }
    }
    if (const auto gamut = j.find("output_gamut"); gamut != j.end()) {   // P10-R2
        if (!gamut->is_string()) fail(CatalogFault::Unreadable, "catalog.json's output_gamut is not a string");
        try {
            c->gamut_ = output_gamut_from(gamut->get<std::string>());
        } catch (const std::invalid_argument&) {   // a newer OTARU's: Oklch here, the file left as it is
        }
    }
    if (const auto ae = j.find("edited_with_ae"); ae != j.end()) {   // spec 6 item 76
        if (!ae->is_boolean()) fail(CatalogFault::Unreadable, "catalog.json's edited_with_ae is not true or false");
        c->edited_with_ae_ = ae->get<bool>();
    }
    c->json_ = j.dump();

    const fs::path photos_file = d / L"library" / L"photos.json";   // P14-R5
    const std::optional<std::string> ptext = read_file(photos_file, unread);
    if (ptext || !unread.empty()) {   // neither: no such file
        if (!ptext) fail(CatalogFault::Unreadable, "cannot read library\\photos.json");
        const Json pj = Json::parse(shallow_json(*ptext), nullptr, false);
        const auto pv = pj.is_object() ? pj.find("version") : pj.end();
        const auto list = pj.is_object() ? pj.find("photos") : pj.end();
        if (pv != pj.end() && pv->is_number_integer() && *pv > 2)
            fail(CatalogFault::Newer, "library\\photos.json made by a newer OTARU");
        if (pv == pj.end() || !pv->is_number_integer() || *pv < 1 || list == pj.end() || !list->is_array())
            fail(CatalogFault::Unreadable, "library\\photos.json is not {\"version\":1 or 2,\"photos\":[...]}");
        std::unordered_set<std::wstring> seen;
        for (const Json& e : *list) {
            const auto pp = e.is_object() ? e.find("p") : e.end();
            const auto ps = e.is_object() ? e.find("s") : e.end();
            const auto pm = e.is_object() ? e.find("m") : e.end();
            const auto pc = e.is_object() ? e.find("c") : e.end();   // plan 16: a virtual copy's number, version 2 only
            if (pp == e.end() || !pp->is_string() || ps == e.end() || !ps->is_number_unsigned() || pm == e.end() ||
                !pm->is_number_integer())
                fail(CatalogFault::Unreadable, "library\\photos.json holds a photo that is not {p, s, m}");
            if (pc != e.end() && (*pv < 2 || !pc->is_number_unsigned() || pc->get<uint64_t>() < 1 ||
                                  pc->get<uint64_t>() > std::numeric_limits<uint32_t>::max()))
                fail(CatalogFault::Unreadable, "library\\photos.json holds a \"c\" that is not a whole number >= 1 in a version 2 list");
            PhotoRef r{widen(pp->get<std::string>()), ps->get<uint64_t>(), pm->get<int64_t>()};
            if (pc != e.end()) r.copy = pc->get<uint32_t>();
            try {
                r.path = normal_path(r.path);   // as add_photos' refs are: one photo is one key, however the file spelled it
            } catch (const std::exception&) {
                fail(CatalogFault::Unreadable, "library\\photos.json holds a path that cannot be resolved");
            }
            if (seen.insert(wide(member_path(r))).second) c->photos_.push_back(std::move(r));
        }
        sort_by_folder_then_name(c->photos_);
    }
    if (const auto ftext = read_file(d / L"library" / L"filters.json", unread))   // P14b-R11: never a reason not to open
        c->filters_newer_ = FilterBook::parse(*ftext, c->filters_) == FilterBook::Read::Newer;
    if (const auto vtext = read_file(d / L"library" / L"view.json", unread))   // plan 14c: the same, never a reason not to open
        c->view_newer_ = SortBook::parse(*vtext, c->view_) == SortBook::Read::Newer;
    return c;
}

Catalog::~Catalog() = default;   // QLockFile's destructor lets the lock go

std::wstring Catalog::name() const {
    const std::wstring n = dir_.filename().wstring();
    return n.substr(0, n.size() - kSuffix.size());
}

void Catalog::must_be_writable() const {
    if (read_only_) throw std::logic_error("the catalog is open read-only");
}

// Any write of catalog.json writes version 2 (a version 1 file upgrades here), its other keys as read.
void Catalog::write_catalog_json(const std::string& text) {
    if (text == json_) return;   // every list write sets the version again: the same file, so no second atomic save
    const fs::path file = dir_ / L"catalog.json";
    if (const std::string why = write_atomic(file, text + "\n"); !why.empty())
        throw std::runtime_error("cannot write " + narrow(file.wstring()) + ": " + why);
    json_ = text;
}

void Catalog::set_recent_folders(std::vector<fs::path> v) {
    must_be_writable();
    recent_ = std::move(v);
    Json j = Json::parse(json_);   // ours: always an object
    j["version"] = kCatalogVersion;
    j["recent_folders"] = Json::array();
    for (const fs::path& p : recent_) j["recent_folders"].push_back(narrow(p.wstring()));
    write_catalog_json(j.dump());
}

void Catalog::set_output_gamut(OutputGamut g) {
    must_be_writable();
    gamut_ = g;
    Json j = Json::parse(json_);   // ours: always an object
    j["version"] = kCatalogVersion;
    j["output_gamut"] = std::string(output_gamut_name(g));
    write_catalog_json(j.dump());
}

void Catalog::set_edited_with_ae() {
    must_be_writable();
    if (edited_with_ae_) return;
    edited_with_ae_ = true;
    Json j = Json::parse(json_);   // ours: always an object
    j["version"] = kCatalogVersion;
    j["edited_with_ae"] = true;
    write_catalog_json(j.dump());
}

size_t Catalog::add_photos(const std::vector<PhotoRef>& v) {
    must_be_writable();
    std::unordered_map<std::wstring, size_t> at;   // (path, copy) -> index in photos_
    at.reserve(photos_.size() + v.size());
    for (size_t i = 0; i < photos_.size(); ++i) at.emplace(wide(member_path(photos_[i])), i);
    size_t added = 0;
    bool changed = false;
    const bool copies = std::ranges::any_of(photos_, [](const PhotoRef& p) { return p.copy != 0; });
    std::unordered_map<std::wstring, const PhotoRef*> masters;   // plan 16: a master's values -> its copies have them (one an undo listed again with older ones too)
    for (const PhotoRef& r : v) {
        if (copies && r.copy == 0) masters[wide(r.path)] = &r;
        const auto [it, fresh] = at.emplace(wide(member_path(r)), photos_.size());
        if (fresh) {
            photos_.push_back(r);
            ++added;
            changed = true;
        } else if (!(photos_[it->second] == r)) {
            photos_[it->second] = r;
            changed = true;
        }
    }
    if (!masters.empty())
        for (PhotoRef& p : photos_)
            if (p.copy != 0)
                if (const auto it = masters.find(wide(p.path));
                    it != masters.end() && (p.size != it->second->size || p.mtime_ms != it->second->mtime_ms)) {
                    p.size = it->second->size;
                    p.mtime_ms = it->second->mtime_ms;
                    changed = true;
                }
    if (!changed) return 0;
    sort_by_folder_then_name(photos_);
    write_photos();
    return added;
}

size_t Catalog::remove_photos(const std::vector<PhotoRef>& copies) {
    for (const PhotoRef& r : copies)
        if (r.copy == 0) throw std::invalid_argument("remove_photos: the file itself cannot be removed, only a virtual copy");
    return remove_listed(copies);
}

size_t Catalog::remove_listed(const std::vector<PhotoRef>& v) {
    must_be_writable();
    std::unordered_set<std::wstring> gone;
    for (const PhotoRef& r : v) gone.insert(wide(member_path(r)));
    const size_t was = photos_.size();
    std::erase_if(photos_, [&](const PhotoRef& p) { return gone.contains(wide(member_path(p))); });
    if (photos_.size() == was) return 0;
    write_photos();
    return was - photos_.size();
}

std::unique_ptr<Catalog> Catalog::list_copy() const {
    std::unique_ptr<Catalog> c(new Catalog());
    c->read_only_ = read_only_;
    c->dir_ = dir_;
    c->json_ = json_;
    c->photos_ = photos_;
    return c;
}

void Catalog::adopt_list(Catalog&& from) {
    must_be_writable();
    photos_ = std::move(from.photos_);   // json_ stays: every write sets its version again
}

void Catalog::relink(const std::vector<CatalogRelink>& v) {
    must_be_writable();
    std::unordered_map<std::wstring, size_t> at;   // (path, copy) -> index in photos_
    at.reserve(photos_.size());
    for (size_t i = 0; i < photos_.size(); ++i) at.emplace(wide(member_path(photos_[i])), i);
    std::vector<bool> gone(photos_.size());
    bool changed = false;
    for (const CatalogRelink& c : v) {
        const auto f = at.find(wide(member_path(c.from)));
        if (f == at.end() || gone[f->second]) continue;   // done before (a merge too: its `to` entry is the relinked one now)
        if (c.merge) {
            if (const auto t = at.find(wide(member_path(master_of(c.to)))); t != at.end() && t->second != f->second) gone[t->second] = true;
        } else if (const auto t = at.find(wide(member_path(c.to))); t != at.end() && !gone[t->second] && t->second != f->second) {
            continue;   // `to` is listed already (a replay after `from` was listed again): never one photo twice
        }
        photos_[f->second] = c.to;
        changed = true;
    }
    if (!changed) return;
    std::vector<PhotoRef> kept;
    for (size_t i = 0; i < photos_.size(); ++i)
        if (!gone[i]) kept.push_back(std::move(photos_[i]));
    photos_ = std::move(kept);
    sort_by_folder_then_name(photos_);
    write_photos();
}

// catalog.json (version 2) first, then library\photos.json: version 2 with "c" only while the list holds a copy, else version 1
// (a list without copies is the bytes it always was).
void Catalog::write_photos() {
    Json j = Json::parse(json_);
    j["version"] = kCatalogVersion;
    write_catalog_json(j.dump());
    Json list = Json::array();
    bool copies = false;
    for (const PhotoRef& r : photos_) {
        Json e = {{"p", narrow(r.path.wstring())}, {"s", r.size}, {"m", r.mtime_ms}};
        if (r.copy != 0) {
            e["c"] = r.copy;
            copies = true;
        }
        list.push_back(std::move(e));
    }
    Json out = {{"version", copies ? 2 : 1}, {"photos", std::move(list)}};
    std::error_code ec;
    fs::create_directories(library_dir(), ec);
    const fs::path file = library_dir() / L"photos.json";
    if (const std::string why = write_atomic(file, out.dump() + "\n"); !why.empty())
        throw std::runtime_error("cannot write " + narrow(file.wstring()) + ": " + why);
}

void Catalog::set_filters(FilterBook b) {
    must_be_writable();
    filters_ = std::move(b);
    if (filters_newer_) return;   // a newer OTARU's file stays as it is
    std::error_code ec;
    fs::create_directories(library_dir(), ec);
    const fs::path file = library_dir() / L"filters.json";
    if (const std::string why = write_atomic(file, filters_.dump() + "\n"); !why.empty())
        throw std::runtime_error("cannot write " + narrow(file.wstring()) + ": " + why);
}

void Catalog::set_view(SortBook b) {
    must_be_writable();
    view_ = std::move(b);
    if (view_newer_) return;   // a newer OTARU's file stays as it is
    std::error_code ec;
    fs::create_directories(library_dir(), ec);
    const fs::path file = library_dir() / L"view.json";
    if (const std::string why = write_atomic(file, view_.dump() + "\n"); !why.empty())
        throw std::runtime_error("cannot write " + narrow(file.wstring()) + ": " + why);
}

bool Catalog::replace_photo(const PhotoRef& old_ref, const PhotoRef& now) {
    must_be_writable();
    const auto it = std::ranges::find_if(photos_, [&](const PhotoRef& p) { return p.path == old_ref.path && p.copy == old_ref.copy; });
    if (it == photos_.end()) return false;
    if (*it == now) {
        add_photos({now});   // its copies, when one has other values; else nothing is written
        return true;
    }
    photos_.erase(it);
    if (old_ref.copy == 0)   // plan 16: the copies of the file follow its new size and time
        for (PhotoRef& p : photos_)
            if (p.copy != 0 && p.path == old_ref.path) p.size = now.size, p.mtime_ms = now.mtime_ms;
    add_photos({now});
    return true;
}

void Catalog::save_as(const fs::path& dir) const {
    must_be_writable();   // it copies files that a window may be saving
    const fs::path d = normal_path(dir);
    const std::string at = narrow(d.wstring());
    if (!is_catalog_name(d)) throw std::runtime_error("not a catalog name (*.otaru): " + at);
    if (same_or_inside(d, dir_)) throw std::runtime_error("the new catalog is this catalog or inside it: " + at);
    // fs::exists(p, ec) is false on any status error, which would read "absent" for a folder that is there (final review
    // M6): an error other than not-found stops the Save As before anything is made.
    const auto exists = [&at](const fs::path& p) {
        std::error_code e;
        const fs::file_status st = fs::status(p, e);
        if (!fs::status_known(st)) throw std::runtime_error("cannot examine " + narrow(p.wstring()) + " for " + at + ": " + e.message());
        return fs::exists(st);
    };
    std::error_code ec;
    const bool existed = exists(d);
    if (existed) {
        if (!fs::is_directory(d, ec)) throw std::runtime_error("not a folder: " + at);
        if (!fs::is_empty(d, ec)) throw std::runtime_error("not empty: " + at);
    }
    // What this call makes: the topmost folder it creates, or (an existing empty folder) what it puts in it.
    fs::path top = d;
    if (!existed)
        while (top.has_parent_path() && top.parent_path() != top && !exists(top.parent_path()))
            top = top.parent_path();
    // The copy undone; the errors it meets are returned (empty: all gone), not swallowed.
    const auto undo = [&]() -> std::string {
        std::error_code e;
        std::string left;
        const auto note = [&](const fs::path& p) {
            if (e) left += "; could not remove " + narrow(p.wstring()) + ": " + e.message();
            e.clear();
        };
        if (!existed) {
            fs::remove_all(top, e);
            note(top);
        } else {
            std::vector<fs::path> children;
            for (fs::directory_iterator it(d, e), end; !e && it != end; it.increment(e)) children.push_back(it->path());
            note(d);
            for (const fs::path& c : children) {
                fs::remove_all(c, e);
                note(c);
            }
        }
        return left;
    };
    try {
        if (!existed) {
            fs::create_directories(d);   // throws: a parent that is a file, a drive that is not there
        }
        Json j = Json::parse(json_);
        j["version"] = kCatalogVersion;
        j["name"] = narrow(d.filename().wstring().substr(0, d.filename().wstring().size() - kSuffix.size()));
        const fs::path file = d / L"catalog.json";
        if (const std::string why = write_atomic(file, j.dump() + "\n"); !why.empty())
            throw std::runtime_error("cannot write " + narrow(file.wstring()) + ": " + why);
        if (exists(library_dir())) fs::copy(library_dir(), d / L"library", fs::copy_options::recursive);   // its subfolders too
        if (exists(collections_file())) fs::copy_file(collections_file(), d / L"collections.json");   // plan 14c task 3
        if (exists(edits_dir())) {   // the records: the .json files only
            fs::create_directory(d / L"edits");
            for (const fs::directory_entry& en : fs::directory_iterator(edits_dir()))
                if (en.path().extension() == L".json")
                    fs::copy_file(en.path(), d / L"edits" / en.path().filename());   // a folder named x.json throws: refused
        }
    } catch (const std::exception& e) {
        const std::string left = undo();
        throw std::runtime_error("cannot save the catalog as " + at + ": " + e.what() + left);
    }
}

}  // namespace otaru::app
