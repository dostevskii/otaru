#include "app/library_steps.hpp"

#include <QFile>
#include <QIODevice>
#include <QString>

#include <algorithm>
#include <limits>
#include <string_view>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

[[noreturn]] void bad(const fs::path& file, const std::string& why) {
    throw std::runtime_error(narrow(file.wstring()) + ": " + why);
}

const Json& need(const Json& o, const char* key, const fs::path& file) {
    if (!o.is_object()) bad(file, "not an object");
    const auto it = o.find(key);
    if (it == o.end()) bad(file, std::string("no \"") + key + "\"");
    return *it;
}

void only(const Json& o, std::initializer_list<const char*> keys, const fs::path& file) {
    if (!o.is_object()) bad(file, "not an object");
    for (const auto& [k, v] : o.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* x) { return k == x; }))
            bad(file, "unknown key \"" + k + "\"");
}

std::vector<PhotoRef> photos_from(const Json& photos, const fs::path& file) {
    if (!photos.is_array()) bad(file, "a group's \"photos\" is not a list");
    std::vector<PhotoRef> out;
    std::unordered_set<std::wstring> seen;
    for (const Json& p : photos) {
        only(p, {"p", "s", "m", "c"}, file);
        const Json& path = need(p, "p", file);
        const Json& size = need(p, "s", file);
        const Json& mtime = need(p, "m", file);
        if (!path.is_string()) bad(file, "a photo's \"p\" is not text");
        if (!size.is_number_unsigned()) bad(file, "a photo's \"s\" is not a whole number >= 0");
        if (!mtime.is_number_integer() ||
            (mtime.is_number_unsigned() && mtime.get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max())))
            bad(file, "a photo's \"m\" is not a whole number");
        PhotoRef ref{fs::path(widen(path.get_ref<const std::string&>())), size.get<uint64_t>(), mtime.get<int64_t>()};
        if (const auto c = p.find("c"); c != p.end()) {   // plan 16 (P16-R8): a virtual copy's number
            if (!c->is_number_unsigned() || c->get<uint64_t>() == 0 || c->get<uint64_t>() > std::numeric_limits<uint32_t>::max())
                bad(file, "a photo's \"c\" is not a whole number >= 1");
            ref.copy = uint32_t(c->get<uint64_t>());
        }
        if (!seen.insert(member_path(ref).native()).second) bad(file, "a group lists a photo twice");
        out.push_back(std::move(ref));
    }
    return out;
}

// The part of a group that versions 1 and 2 of steps.json share: its id and its kind.
LibraryGroup group_head(const Json& g, const fs::path& file) {
    LibraryGroup out;
    const Json& id = need(g, "id", file);
    if (!id.is_number_unsigned() || id.get<uint64_t>() == 0) bad(file, "a group's \"id\" is not a whole number >= 1");
    out.id = id.get<uint64_t>();
    const Json& kind = need(g, "kind", file);
    if (!kind.is_string()) bad(file, "a group's \"kind\" is not text");
    out.kind = kind.get<std::string>();
    // "meta": plan 14b task 5, a photo info change to several photos; plan 14c: the others; plan 15c: "orient"; plan 16: "virtual_copy"
    // plan 25: "metadata"; plan 26: "smart_list"
    if (out.kind != "paste" && out.kind != "meta" && out.kind != "preset" && out.kind != "reset" && out.kind != "collection" &&
        out.kind != "preset_list" && out.kind != "collection_list" && out.kind != "orient" && out.kind != "virtual_copy" && out.kind != "metadata" && out.kind != "smart_list")
        bad(file, "a group's \"kind\" is \"" + out.kind +
                      "\", this OTARU knows \"paste\", \"meta\", \"preset\", \"reset\", \"collection\", \"preset_list\", \"collection_list\", \"orient\", \"virtual_copy\", \"metadata\" and \"smart_list\"");
    return out;
}

Json photos_json(const std::vector<PhotoRef>& photos) {
    Json a = Json::array();
    for (const PhotoRef& p : photos) {
        Json e{{"p", narrow(p.path.wstring())}, {"s", p.size}, {"m", p.mtime_ms}};
        if (p.copy) e["c"] = p.copy;   // plan 16: only a virtual copy has it
        a.push_back(std::move(e));
    }
    return a;
}

fs::path group_file(const fs::path& steps_json, uint64_t id) {
    return steps_json.parent_path() / L"steps" / (std::to_wstring(id) + L".json");
}

// save_file: all or nothing.
void save_text(const fs::path& file, const std::string& text, std::chrono::milliseconds patience = kSavePatience) {
    if (const Saved s = save_file(file, text, patience); !s.ok()) bad(file, s.why);
}

}  // namespace

bool group_changes_look(std::string_view kind) {
    return kind != "meta" && kind != "collection" && kind != "preset_list" && kind != "collection_list" && kind != "metadata" && kind != "smart_list";
}

LibraryJournal::LibraryJournal(fs::path file) : file_(std::move(file)) {
    if (file_.empty()) return;
    QFile in(qpath(file_));
    if (!in.open(QIODevice::ReadOnly)) {
        if (!in.exists()) return;   // no journal yet
        bad(file_, "cannot be opened: " + in.errorString().toStdString());
    }
    const QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) bad(file_, "cannot be read: " + in.errorString().toStdString());
    Json j;
    try {
        j = Json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}));
    } catch (const std::exception& e) {
        bad(file_, e.what());
    }
    if (!j.is_object()) bad(file_, "not an object");
    const Json& version = need(j, "version", file_);
    if (!version.is_number_integer() || (version != 1 && version != 2))
        bad(file_, "version " + version.dump() + ", this OTARU reads versions 1 and 2");
    const bool v2 = version == 2;
    if (v2) only(j, {"version", "position", "next_id", "groups"}, file_);
    else only(j, {"version", "position", "groups"}, file_);
    const Json& pos = need(j, "position", file_);
    const Json& groups = need(j, "groups", file_);
    if (!pos.is_number_unsigned()) bad(file_, "\"position\" is not a whole number >= 0");
    if (!groups.is_array()) bad(file_, "\"groups\" is not a list");
    if (groups.size() > kMaxGroups) bad(file_, std::to_string(groups.size()) + " groups, more than " + std::to_string(kMaxGroups));
    for (const Json& g : groups) {
        LibraryGroup out;
        if (v2) {
            only(g, {"id", "kind", "count", "x"}, file_);
            out = group_head(g, file_);
            if (const auto x = g.find("x"); x != g.end()) {
                if (x->is_object()) out.extra = x->dump();
                else unreadable_.insert(out.id);   // not an object: this group cannot be walked; the rest of the journal is fine
            }
            const Json& count = need(g, "count", file_);
            if (!count.is_number_unsigned()) bad(file_, "a group's \"count\" is not a whole number >= 0");
            out.count = size_t(count.get<uint64_t>());
        } else {   // version 1: the photos are inside; held in memory until the first write puts them in their file
            only(g, {"id", "kind", "photos"}, file_);
            out = group_head(g, file_);
            std::vector<PhotoRef> photos = photos_from(need(g, "photos", file_), file_);
            out.count = photos.size();
            unwritten_[out.id] = Unwritten{std::move(photos), {}};
        }
        if (!groups_.empty() && groups_.back().id >= out.id) bad(file_, "the group ids do not increase");
        groups_.push_back(std::move(out));
    }
    if (pos.get<uint64_t>() > groups_.size()) bad(file_, "\"position\" is past the last group");
    pos_ = size_t(pos.get<uint64_t>());
    if (!groups_.empty()) next_id_ = groups_.back().id + 1;
    if (v2) {
        const Json& next = need(j, "next_id", file_);
        if (!next.is_number_unsigned() || next.get<uint64_t>() < next_id_) bad(file_, "\"next_id\" is not above the groups' ids");
        next_id_ = next.get<uint64_t>();
    }
}

uint64_t LibraryJournal::reserve_id() {
    scan_orphans();   // before the number is taken: it must be above the files a crash left
    const uint64_t id = next_id_++;
    write();
    return id;
}

uint64_t LibraryJournal::add(uint64_t id, std::string kind, std::vector<PhotoRef> photos, std::string extra, std::vector<std::string> data) {
    if (!data.empty()) {   // checked first too; kept as the compact text a group file gives back
        if (data.size() != photos.size()) throw std::invalid_argument("LibraryJournal::add: \"data\" is not as long as the photos");
        for (std::string& d : data) {
            bool object = false;
            try {
                const Json j = Json::parse(d);
                if ((object = j.is_object())) d = j.dump();
            } catch (const std::exception&) {
            }
            if (!object) throw std::invalid_argument("LibraryJournal::add: a \"data\" element is not a JSON object");
        }
    }
    if (!extra.empty()) {   // checked first: a bad "x" changes nothing
        bool object = false;
        try {
            object = Json::parse(extra).is_object();
        } catch (const std::exception&) {
        }
        if (!object) throw std::invalid_argument("LibraryJournal::add: \"x\" is not a JSON object");
    }
    if (id == 0 || (pos_ > 0 && groups_[pos_ - 1].id >= id)) throw std::invalid_argument("LibraryJournal::add: the id is not above the last group's");
    next_id_ = std::max(next_id_, id + 1);
    const auto forget = [&](size_t from, size_t to) {   // groups_[from, to) go; their files after the next write
        for (size_t i = from; i < to; ++i) {
            dropped_.push_back(groups_[i].id);
            unwritten_.erase(groups_[i].id);
            unreadable_.erase(groups_[i].id);
        }
    };
    forget(pos_, groups_.size());   // the undone groups go
    groups_.resize(pos_);           // (LibraryGroup is default-constructible)
    LibraryGroup g;
    g.id = id;
    g.kind = std::move(kind);
    g.count = photos.size();
    g.extra = std::move(extra);
    groups_.push_back(std::move(g));
    unwritten_[groups_.back().id] = Unwritten{std::move(photos), std::move(data)};
    size_t total = 0, first = 0;
    for (const LibraryGroup& x : groups_) total += x.count;
    // the oldest are forgotten: past kMaxGroups, and past kMaxPhotos (the newest group stays, however large)
    while (groups_.size() - first > 1 && (groups_.size() - first > kMaxGroups || total > kMaxPhotos)) total -= groups_[first++].count;
    forget(0, first);
    groups_.erase(groups_.begin(), groups_.begin() + std::ptrdiff_t(first));
    pos_ = groups_.size();
    write();
    return id;
}

const LibraryGroup* LibraryJournal::find(uint64_t id) const {
    const auto it = std::find_if(groups_.begin(), groups_.end(), [&](const LibraryGroup& g) { return g.id == id; });
    return it == groups_.end() ? nullptr : &*it;
}

const LibraryGroup* LibraryJournal::to_undo() const { return pos_ == 0 ? nullptr : &groups_[pos_ - 1]; }
const LibraryGroup* LibraryJournal::to_redo() const { return pos_ == groups_.size() ? nullptr : &groups_[pos_]; }

std::optional<std::vector<PhotoRef>> LibraryJournal::photos_of(uint64_t id) const {
    auto g = read_group(id);
    if (!g) return std::nullopt;
    return std::move(g->photos);
}

std::optional<std::vector<std::string>> LibraryJournal::data_of(uint64_t id) const {
    auto g = read_group(id);
    if (!g) return std::nullopt;
    return std::move(g->data);
}

std::optional<LibraryJournal::Unwritten> LibraryJournal::read_group(uint64_t id) const {
    const LibraryGroup* g = find(id);
    if (!g || unreadable_.count(id)) return std::nullopt;
    if (const auto it = unwritten_.find(id); it != unwritten_.end()) return it->second;
    if (file_.empty()) return std::nullopt;
    const fs::path file = group_file(file_, id);
    try {
        QFile in(qpath(file));
        if (!in.open(QIODevice::ReadOnly)) return std::nullopt;
        const QByteArray bytes = in.readAll();
        if (in.error() != QFileDevice::NoError) return std::nullopt;
        const Json j = Json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}));
        only(j, {"version", "id", "photos", "data"}, file);
        const Json& version = need(j, "version", file);
        const Json& own = need(j, "id", file);
        if (!version.is_number_integer() || version != 1 || !own.is_number_unsigned() || own.get<uint64_t>() != id) return std::nullopt;
        Unwritten out;
        out.photos = photos_from(need(j, "photos", file), file);
        if (out.photos.size() != g->count) return std::nullopt;
        if (const auto d = j.find("data"); d != j.end()) {   // plan 25: one object per photo
            if (!d->is_array() || d->size() != out.photos.size()) return std::nullopt;
            for (const Json& e : *d) {
                if (!e.is_object()) return std::nullopt;
                out.data.push_back(e.dump());
            }
        }
        return out;
    } catch (const std::exception&) {   // broken JSON, a wrong shape
        return std::nullopt;
    }
}

void LibraryJournal::moved(int d) {
    const long long to = (long long)(pos_) + d;
    if (to < 0 || to > (long long)(groups_.size())) throw std::out_of_range("LibraryJournal::moved");
    pos_ = size_t(to);
    write();
}

size_t LibraryJournal::rekey(const std::vector<std::pair<PhotoRef, PhotoRef>>& pairs) {
    std::unordered_map<std::wstring, const std::pair<PhotoRef, PhotoRef>*> by_member;   // member_path(first) -> its pair
    std::unordered_map<std::wstring, std::wstring> member_to;                          // I1: normal member text of first -> of second
    for (const auto& pr : pairs) {
        by_member.emplace(member_path(pr.first).native(), &pr);
        const std::wstring a = normal_path(member_path(pr.first)).native(), b = normal_path(member_path(pr.second)).native();
        if (a != b) member_to.emplace(a, b);   // R15 (the same path, another size and time): the member stays
    }
    size_t changed = 0;
    std::string failed;
    bool held = false;   // a changed group that lives in memory only (a version-1 steps.json, an earlier failed write)
    bool x_changed = false;   // I1: a collection_list group's members: steps.json is written at the end
    for (LibraryGroup& g : groups_) {
        if (g.kind == "collection_list" && !g.extra.empty() && !member_to.empty()) {
            Json x = Json::parse(g.extra);   // an object (checked when it was added or read)
            const auto c = x.find("collection");
            Json* ps = nullptr;
            if (c != x.end() && c->is_object())
                if (const auto it = c->find("photos"); it != c->end()) ps = &*it;
            if (ps && ps->is_array()) {
                bool here = false;
                for (Json& p : *ps) {
                    if (!p.is_string()) continue;
                    try {
                        const auto it = member_to.find(normal_path(fs::path(widen(p.get<std::string>()))).native());
                        if (it == member_to.end()) continue;
                        p = narrow(it->second);   // a member listed twice now is read once (entry_from keeps the first)
                        here = true;
                    } catch (const std::exception&) {   // a text that is no path: left as it is
                    }
                }
                if (here) {
                    g.extra = x.dump();
                    x_changed = true;
                }
            }
        }
        std::optional<Unwritten> u = read_group(g.id);
        if (!u) continue;   // missing, broken or unreadable: left as it is
        std::unordered_set<std::wstring> listed;
        for (const PhotoRef& p : u->photos) listed.insert(member_path(p).native());
        size_t here = 0;
        for (PhotoRef& p : u->photos) {
            const auto it = by_member.find(member_path(p).native());
            if (it == by_member.end() || !(p == it->second->first)) continue;
            const PhotoRef& to = it->second->second;
            // plan 28 R15: the same file with another size and time is the same member (the path), not a second photo
            if (member_path(to).native() != member_path(p).native() && !listed.insert(member_path(to).native()).second) continue;
            p = to;
            ++here;
        }
        if (!here) continue;
        changed += here;
        if (const auto mem = unwritten_.find(g.id); mem != unwritten_.end() || file_.empty()) {
            unwritten_[g.id] = std::move(*u);   // a file-backed journal writes it below, before the intent can go
            held = held || !file_.empty();
            continue;
        }
        Json file{{"version", 1}, {"id", g.id}, {"photos", photos_json(u->photos)}};
        if (!u->data.empty()) {
            Json data = Json::array();
            for (const std::string& d : u->data) data.push_back(Json::parse(d));
            file["data"] = std::move(data);
        }
        try {
            // up to kMaxGroups files: the first whose waits did not help is the last one waited for
            save_text(group_file(file_, g.id), file.dump(), failed.empty() ? kSavePatience : std::chrono::milliseconds(0));
        } catch (const std::runtime_error& e) {
            if (failed.empty()) failed = e.what();
            unwritten_[g.id] = std::move(*u);   // the memory holds the change
        }
    }
    // a change the memory holds and the disk not yet (held groups, a collection_list "x", a group file that failed): written now, or by the next
    // rekey (the replay of the intent) even when that one finds nothing left to change
    if (held || x_changed || !failed.empty()) unsaved_ = true;
    if (!failed.empty()) throw std::runtime_error(failed);
    if (unsaved_ && !file_.empty()) write();   // throws when it cannot write: the intent stays
    return changed;
}

std::vector<PhotoRef> LibraryJournal::journal_copies() const {
    std::vector<PhotoRef> out;
    std::unordered_set<std::string> seen;   // photo_key
    for (const LibraryGroup& g : groups_) {
        if (g.kind != "virtual_copy") continue;
        if (const auto u = read_group(g.id))
            for (const PhotoRef& p : u->photos)
                if (p.copy && seen.insert(photo_key(p)).second) out.push_back(p);
    }
    return out;
}

void LibraryJournal::scan_orphans() {
    if (scanned_ || file_.empty()) return;
    scanned_ = true;
    std::error_code ec;
    for (fs::directory_iterator it(file_.parent_path() / L"steps", ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& f = it->path();
        if (f.extension() != L".json") continue;
        const std::wstring stem = f.stem().wstring();
        if (stem.empty() || stem.size() > 19 || !std::all_of(stem.begin(), stem.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) continue;
        const uint64_t n = std::stoull(stem);
        if (std::to_wstring(n) != stem || find(n)) continue;   // "007.json" is not a group file of ours; a listed group's file stays
        orphans_.push_back(n);
        next_id_ = std::max(next_id_, n + 1);
    }
}

// The group files that are not there yet first, steps.json last (a crash between them leaves a file nothing lists: plan 14c, the first
// write after an open deletes it and never uses its number); the files of dropped groups go once steps.json no longer lists them.
void LibraryJournal::write() {
    if (file_.empty()) return;
    scan_orphans();
    std::error_code ec;
    const fs::path dir = file_.parent_path() / L"steps";
    if (!unwritten_.empty() && !fs::is_directory(dir, ec)) {   // not recursive: the library folder is the catalog's to make
        fs::create_directory(dir, ec);
        if (ec) bad(dir, ec.message());
    }
    std::vector<uint64_t> written;
    for (const auto& [id, group] : unwritten_) {
        Json file{{"version", 1}, {"id", id}, {"photos", photos_json(group.photos)}};
        if (!group.data.empty()) {
            Json data = Json::array();
            for (const std::string& d : group.data) data.push_back(Json::parse(d));
            file["data"] = std::move(data);
        }
        save_text(group_file(file_, id), file.dump());
        written.push_back(id);
    }
    Json groups = Json::array();
    for (const LibraryGroup& g : groups_) {
        Json entry{{"id", g.id}, {"kind", g.kind}, {"count", g.count}};
        if (!g.extra.empty()) entry["x"] = Json::parse(g.extra);
        groups.push_back(std::move(entry));
    }
    save_text(file_, Json{{"version", 2}, {"position", pos_}, {"next_id", next_id_}, {"groups", std::move(groups)}}.dump());
    for (const uint64_t id : written) unwritten_.erase(id);
    for (const uint64_t id : dropped_) fs::remove(group_file(file_, id), ec);
    dropped_.clear();
    for (const uint64_t id : orphans_) fs::remove(group_file(file_, id), ec);
    orphans_.clear();
    unsaved_ = false;
}

RecordAccess access_of(EditStore& s) {
    return {[&s](const PhotoRef& p) { return s.load(p); }, [&s](PhotoRecord r) { s.save(std::move(r)); }};
}

PhotoRecord record_of(const History& h, const PhotoRef& photo, uint64_t rev) {
    PhotoRecord r;
    r.photo = photo;
    r.start = h.start();
    for (size_t i = 0; i < h.steps(); ++i) {
        HistoryStep st = h.step(i);
        st.at = {};
        r.steps.push_back(std::move(st));
    }
    r.position = h.position();
    r.folded = h.folded();
    r.rev = rev;
    r.start_meta = h.start_meta();
    return r;
}

namespace {

// `rec`'s steps moved into a History (std::invalid_argument from restore cannot happen: a record is read within its limits).
History history_of(PhotoRecord& rec) {
    History h;
    h.restore(rec.start, std::move(rec.steps), rec.position, rec.folded, rec.start_meta);
    return h;
}

// One photo of an undo or redo: load, step if the group's step is the next one, save. false: skipped.
bool step_group(RecordAccess& acc, const PhotoRef& p, uint64_t id, bool undo) {
    std::optional<PhotoRecord> rec;
    try {
        rec = acc.load(p);
    } catch (const std::exception&) {
        return false;   // unreadable: left as it is
    }
    if (!rec) return false;
    const uint64_t rev = rec->rev;
    History h = history_of(*rec);
    if (undo) {
        if (h.position() == 0 || h.step(h.position() - 1).lib != id) return false;
        h.undo();
    } else {
        if (h.position() == h.steps() || h.step(h.position()).lib != id) return false;
        h.redo();
    }
    acc.save(record_of(h, p, rev));
    return true;
}

GroupResult walk(RecordAccess& acc, const LibraryGroup& g, bool undo) {
    GroupResult r;
    for (const PhotoRef& p : g.photos) {
        if (step_group(acc, p, g.id, undo)) ++r.changed, r.photos.push_back(p);
        else ++r.skipped;
    }
    return r;
}

}  // namespace

RenderSettings pasted_look(const RenderSettings& current, const RenderSettings& source, CopyMask mask, const PhotoRef& p,
                           const std::function<std::optional<PxSize>(const PhotoRef&)>& size_of,
                           const std::function<std::optional<Vec2>(const PhotoRef&)>& as_shot_of) {
    // plan 21 final review I2: the size is asked for only when paste_settings can use it (the Transform group and a Constrain Crop on, before or after)
    const bool fit = (mask >> unsigned(CopyGroup::Transform) & 1) && (current.transform.constrain || source.transform.constrain);
    const bool shot = as_shot_of && paste_needs_as_shot(current, source, mask);   // plan 29 task 1: asked only when one white-balance row needs it
    RenderSettings s = paste_settings(current, source, mask, fit && size_of ? size_of(p) : std::nullopt, shot ? as_shot_of(p) : std::nullopt);
    // P25c-R2: a source breaking the invariant (a hand-edited presets.json, settings in the old meaning) never reaches the record, which version 21
    // could not read back (the photo's history lost): repaired as every writer's (hold_auto_invariant)
    hold_auto_invariant(s);
    return s;
}

RenderSettings new_photo_settings(const PhotoRef& p) {
    RenderSettings s = app_default_settings();
    s.grain_seed = grain_seed_of(p);
    s.marks.leak.seed = leak_seed_of(p);
    s.auto_exposure = true;
    return s;
}

GroupResult apply_paste(RecordAccess& acc, const std::vector<PhotoRef>& targets, const RenderSettings& source, CopyMask mask,
                        uint64_t lib, const std::function<RenderSettings(const PhotoRef&)>& fresh,
                        std::chrono::steady_clock::time_point now, std::string_view control,
                        const std::function<std::optional<PxSize>(const PhotoRef&)>& size_of,
                        const std::function<std::optional<Vec2>(const PhotoRef&)>& as_shot_of) {
    GroupResult r;
    for (const PhotoRef& p : targets) {
        std::optional<PhotoRecord> rec;
        try {
            rec = acc.load(p);
        } catch (const std::exception&) {
            ++r.skipped;   // an unreadable record is never overwritten
            continue;
        }
        const uint64_t rev = rec ? rec->rev : 0;
        History h = rec ? history_of(*rec) : History(fresh(p));
        if (!h.commit(pasted_look(h.current(), source, mask, p, size_of, as_shot_of), control, now, false, lib)) {
            ++r.unchanged;
            continue;
        }
        acc.save(record_of(h, p, rev));
        ++r.changed;
        r.photos.push_back(p);
    }
    return r;
}

GroupResult apply_orient(RecordAccess& acc, const std::vector<PhotoRef>& targets, const Orient& op, uint64_t lib,
                         const std::function<RenderSettings(const PhotoRef&)>& fresh, std::chrono::steady_clock::time_point now,
                         std::string_view control) {
    GroupResult r;
    for (const PhotoRef& p : targets) {
        std::optional<PhotoRecord> rec;
        try {
            rec = acc.load(p);
        } catch (const std::exception&) {
            ++r.skipped;   // an unreadable record is never overwritten
            continue;
        }
        const uint64_t rev = rec ? rec->rev : 0;
        History h = rec ? history_of(*rec) : History(fresh(p));
        RenderSettings next = h.current();
        next.geometry = clamped_geometry(op.g(next.geometry));
        next.transform = op.t(next.transform);
        if (!h.commit(next, control, now, false, lib)) {
            ++r.unchanged;
            continue;
        }
        acc.save(record_of(h, p, rev));
        ++r.changed;
        r.photos.push_back(p);
    }
    return r;
}

GroupResult apply_meta(RecordAccess& acc, const std::vector<PhotoRef>& targets, const MetaChange& change, uint64_t lib,
                       const std::function<RenderSettings(const PhotoRef&)>& fresh,
                       std::chrono::steady_clock::time_point now) {
    GroupResult r;
    for (const PhotoRef& p : targets) {
        std::optional<PhotoRecord> rec;
        try {
            rec = acc.load(p);
        } catch (const std::exception&) {
            ++r.skipped;   // an unreadable record is never overwritten
            continue;
        }
        const uint64_t rev = rec ? rec->rev : 0;
        History h = rec ? history_of(*rec) : History(fresh(p));
        if (!h.commit_meta(apply(h.meta(), change), control_of(change), now, lib)) {
            ++r.unchanged;
            continue;
        }
        acc.save(record_of(h, p, rev));
        ++r.changed;
        r.photos.push_back(p);
    }
    return r;
}

// Plan 16 (P16-R6): each pair's copy gets a NEW record, written directly (History::commit would drop a step that changes nothing).
GroupResult apply_virtual_copy(RecordAccess& acc, const std::vector<CopyPair>& pairs, uint64_t lib,
                               const std::function<RenderSettings(const PhotoRef&)>& fresh, std::chrono::steady_clock::time_point) {
    GroupResult r;
    for (const CopyPair& pair : pairs) {
        std::optional<PhotoRecord> rec;
        try {
            if (acc.load(pair.copy)) {   // a record is never overwritten
                ++r.skipped;
                continue;
            }
            rec = acc.load(pair.source);
        } catch (const std::exception&) {
            ++r.skipped;   // an unreadable record is never overwritten
            continue;
        }
        const History h = rec ? history_of(*rec) : History(fresh(pair.source));
        PhotoRecord out;
        out.photo = pair.copy;
        out.start = h.current();
        out.start_meta = h.meta();
        HistoryStep st;
        st.control = "virtual_copy";
        st.settings = out.start;
        st.lib = lib;
        st.meta = out.start_meta;
        out.steps.push_back(std::move(st));
        out.position = 1;
        acc.save(std::move(out));
        ++r.changed;
        r.photos.push_back(pair.copy);
    }
    return r;
}

uint32_t free_copy_number(const PhotoRef& master, const std::vector<PhotoRef>& taken, const std::function<bool(const PhotoRef&)>& has_record) {
    PhotoRef c = master_of(master);
    for (uint32_t n = 1;; ++n) {
        c.copy = n;
        // identity is (path, copy): the size and time of a listed copy may be stale against the master's
        const auto same = [&](const PhotoRef& t) { return t.copy == n && t.path == c.path; };
        if (std::none_of(taken.begin(), taken.end(), same) && !has_record(c)) return n;
    }
}

std::string copy_group_x(const char* op, uint64_t collection) {
    Json x{{"op", op}};
    if (collection) x["c"] = collection;
    return x.dump();
}

std::string copy_group_op(const std::string& x) {
    try {
        const Json j = Json::parse(x);
        if (j.is_object() && j.contains("op") && j.at("op").is_string()) {
            const std::string op = j.at("op").get<std::string>();
            if (op == "create" || op == "remove") return op;
        }
    } catch (const std::exception&) {
    }
    return "";
}

GroupResult undo_group(RecordAccess& acc, const LibraryGroup& g) { return walk(acc, g, true); }
GroupResult redo_group(RecordAccess& acc, const LibraryGroup& g) { return walk(acc, g, false); }

std::string collection_membership_x(uint64_t collection_id, const char* op) { return Json{{"c", collection_id}, {"op", op}}.dump(); }

namespace {
GroupResult walk_collection(CollectionStore& store, const LibraryGroup& g, const std::vector<PhotoRef>& photos, bool undo, std::string* write_error) {
    GroupResult r;
    const size_t n = photos.empty() ? g.count : photos.size();
    r.skipped = n;   // until it worked
    uint64_t id = 0;
    bool add = false;
    try {
        const Json x = Json::parse(g.extra);
        if (!x.is_object() || !x.contains("c") || !x.at("c").is_number_unsigned() || !x.contains("op") || !x.at("op").is_string()) return r;
        id = x.at("c").get<uint64_t>();
        const std::string op = x.at("op").get<std::string>();
        if (op != "add" && op != "take") return r;
        add = (op == "add") != undo;   // an add undone and a take redone take the photos out; the others put them in
    } catch (const std::exception&) {
        return r;
    }
    if (photos.empty() || !store.writable() || !store.find(id)) return r;
    std::vector<std::filesystem::path> paths;
    for (const PhotoRef& p : photos) paths.push_back(member_path(p));   // plan 16: a copy is a member of its own
    try {
        const size_t changed = (add ? store.add(id, paths) : store.take(id, paths)).size();
        r.changed = changed;
        r.unchanged = n - changed;
        r.skipped = 0;
    } catch (const std::runtime_error& e) {   // the file could not be written: the store rolled back
        if (write_error) *write_error = e.what();
    } catch (const std::exception&) {
    }
    return r;
}
}  // namespace

std::string metadata_step_data(const PhotoMetadata& before, const PhotoMetadata& after) {
    return Json{{"b", Json::parse(metadata_json(before))}, {"a", Json::parse(metadata_json(after))}}.dump();
}

std::string metadata_group_x(MetaField f) { return Json{{"what", meta_field_key(f)}}.dump(); }
std::string metadata_group_x_keywords() { return Json{{"what", "keywords"}}.dump(); }

std::string metadata_group_what(const std::string& x) {
    try {
        const Json j = Json::parse(x);
        if (j.is_object() && j.contains("what") && j.at("what").is_string()) {
            const std::string what = j.at("what").get<std::string>();
            if (what == "keywords") return what;
            for (size_t i = 0; i < kMetaFieldCount; ++i)
                if (what == meta_field_key(MetaField(i))) return what;
        }
    } catch (const std::exception&) {
    }
    return "";
}

GroupResult walk_metadata_group(MetadataStore& store, const std::vector<PhotoRef>& photos, const std::vector<std::string>& data, bool undo,
                                std::string* write_error) {
    GroupResult r;
    r.skipped = photos.size();   // until it worked
    if (data.size() != photos.size() || !store.writable()) return r;
    std::vector<std::pair<fs::path, PhotoMetadata>> changes;
    std::vector<PhotoRef> moved;
    size_t unchanged = 0, skipped = 0;
    for (size_t i = 0; i < photos.size(); ++i) {
        std::optional<PhotoMetadata> from, to;   // what the photo must hold now, and what it gets
        try {
            const Json j = Json::parse(data[i]);
            if (j.is_object() && j.contains("b") && j.contains("a")) {
                const auto b = metadata_from_json(j.at("b").dump()), a = metadata_from_json(j.at("a").dump());
                if (b && a) {
                    from = undo ? a : b;
                    to = undo ? b : a;
                }
            }
        } catch (const std::exception&) {
        }
        const PhotoMetadata& now = store.get(photos[i].path);   // the path alone: a copy shares its master's values
        if (!from) ++skipped;
        else if (*from == *to) ++unchanged;   // a step that changed nothing: no store change
        else if (now == *from) {
            changes.push_back({photos[i].path, *to});
            moved.push_back(photos[i]);
        } else if (now == *to) ++unchanged;
        else ++skipped;
    }
    try {
        if (!changes.empty()) store.set(changes);
    } catch (const std::runtime_error& e) {   // the file could not be written: the store rolled back
        if (write_error) *write_error = e.what();
        return r;
    }
    r.changed = moved.size();
    r.unchanged = unchanged;
    r.skipped = skipped;
    r.photos = std::move(moved);
    return r;
}

GroupResult undo_collection_group(CollectionStore& s, const LibraryGroup& g, const std::vector<PhotoRef>& photos, std::string* write_error) {
    return walk_collection(s, g, photos, true, write_error);
}
GroupResult redo_collection_group(CollectionStore& s, const LibraryGroup& g, const std::vector<PhotoRef>& photos, std::string* write_error) {
    return walk_collection(s, g, photos, false, write_error);
}

}  // namespace otaru::app
