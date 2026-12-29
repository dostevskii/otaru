#include "app/collections.hpp"

#include <algorithm>
#include <cwctype>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <QByteArray>
#include <QFile>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr int kVersion = 1;       // the file without a smart collection: today's bytes
constexpr int kSmartVersion = 2;  // plan 26 (R8): the file holds a smart collection; a newer one than this is read only

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

std::wstring trimmed(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace(wint_t(s[a]))) ++a;
    while (b > a && std::iswspace(wint_t(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

QString folded(const std::wstring& s) { return QString::fromStdWString(s).toCaseFolded(); }
bool name_ok(const std::wstring& n) { return !n.empty() && n.size() <= CollectionStore::kMaxName; }

// The paths in one shape, none twice (first wins), in the order given.
std::vector<fs::path> normalized(const std::vector<fs::path>& v) {
    std::vector<fs::path> out;
    std::unordered_set<std::wstring> seen;
    for (const fs::path& p : v) {
        fs::path n = normal_path(p);
        if (seen.insert(n.native()).second) out.push_back(std::move(n));
    }
    return out;
}

Json entry_json(const Collection& c, bool with_photos = true) {
    Json photos = Json::array();
    if (with_photos)
        for (const fs::path& p : c.photos) photos.push_back(narrow(p.wstring()));
    Json j{{"id", c.id}, {"name", narrow(c.name)}, {"photos", photos}};
    if (c.smart) j["smart"] = Json::parse(smart_rules_json(*c.smart));
    return j;
}

// One entry of the file (or of a step's "x"); false when it is unusable. "photos" may be missing (a rename's).
bool entry_from(const Json& e, Collection& out) {
    if (!e.is_object()) return false;
    const auto id = e.find("id"), name = e.find("name"), photos = e.find("photos");
    if (id == e.end() || !id->is_number_unsigned() || id->get<uint64_t>() == 0) return false;
    if (name == e.end() || !name->is_string()) return false;
    Collection c;
    c.id = id->get<uint64_t>();
    c.name = trimmed(widen(name->get<std::string>()));
    if (!name_ok(c.name)) return false;
    if (photos != e.end()) {
        if (!photos->is_array()) return false;
        std::vector<fs::path> raw;
        for (const Json& p : *photos)
            if (p.is_string()) raw.push_back(fs::path(widen(p.get<std::string>())));
        try {
            c.photos = normalized(raw);
        } catch (const std::exception&) {
            return false;
        }
    }
    if (const auto s = e.find("smart"); s != e.end()) {   // plan 26: rules that cannot be read make the entry a broken one
        c.smart = smart_rules_from_json(s->dump());
        if (!c.smart) return false;
        c.photos.clear();
    }
    out = std::move(c);
    return true;
}

void check_rules(const SmartRules& r) {
    if (r.rules.empty() || r.rules.size() > kMaxRules || !std::ranges::all_of(r.rules, rule_valid))
        throw std::invalid_argument("a smart collection holds 1 to 20 valid rules");
}

bool taken(const std::vector<Collection>& list, const std::wstring& name, uint64_t except_id) {
    const QString f = folded(name);
    return std::ranges::any_of(list, [&](const Collection& c) { return c.id != except_id && folded(c.name) == f; });
}

}  // namespace

CollectionStore::CollectionStore(fs::path file) : file_(std::move(file)) {
    if (file_.empty()) return;
    QFile in(qpath(file_));
    if (!in.exists()) return;   // missing: none; a write would make it
    if (!in.open(QIODevice::ReadOnly)) {
        read_error_ = true;
        writable_ = false;   // there but not openable (held, no access): never overwritten
        return;
    }
    const QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) {
        read_error_ = true;
        writable_ = false;
        return;
    }
    Json j;
    try {
        j = Json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}));
    } catch (const std::exception&) {
        read_error_ = true;   // broken: none, the file untouched until the first write
        return;
    }
    const auto items = j.is_object() ? j.find("collections") : j.end();
    if (!j.is_object() || items == j.end() || !items->is_array()) {
        read_error_ = true;
        return;
    }
    const auto version = j.find("version");
    if (version != j.end() && version->is_number_integer() && version->get<long long>() > kSmartVersion) writable_ = false;
    std::set<uint64_t> seen;
    for (const Json& e : *items) {
        Collection c;
        if (entry_from(e, c) && seen.insert(c.id).second) {
            next_id_ = std::max(next_id_, c.id + 1);
            list_.push_back(std::move(c));
        }
    }
    if (const auto n = j.find("next_id"); n != j.end() && n->is_number_unsigned()) next_id_ = std::max(next_id_, n->get<uint64_t>());
}

const Collection* CollectionStore::find(uint64_t id) const {
    const auto it = std::ranges::find(list_, id, &Collection::id);
    return it == list_.end() ? nullptr : &*it;
}

Collection* CollectionStore::mut(uint64_t id) {
    const auto it = std::ranges::find(list_, id, &Collection::id);
    return it == list_.end() ? nullptr : &*it;
}

void CollectionStore::require_writable() const {
    if (!writable_) throw std::runtime_error("the collections file is a newer OTARU's and is only read");
}

std::wstring CollectionStore::cut_name(std::wstring name, size_t max) {
    if (name.size() <= max) return name;
    name.resize(max);
    if (!name.empty() && name.back() >= 0xD800 && name.back() <= 0xDBFF) name.pop_back();
    return name;
}

std::wstring CollectionStore::unique_name(std::wstring name, uint64_t except_id) const {
    name = trimmed(name);
    if (!name_ok(name)) throw std::invalid_argument("a collection's name is 1 to 64 characters");
    if (!taken(list_, name, except_id)) return name;
    for (int n = 2;; ++n) {
        const std::wstring number = L" (" + std::to_wstring(n) + L")";
        const std::wstring front = cut_name(name, kMaxName - number.size());   // over the limit the next load would drop the entry (name_ok)
        if (!taken(list_, front + number, except_id)) return front + number;
    }
}

void CollectionStore::write() {
    if (file_.empty()) return;
    Json arr = Json::array();
    for (const Collection& c : list_) arr.push_back(entry_json(c));
    const bool smart = std::ranges::any_of(list_, [](const Collection& c) { return c.smart.has_value(); });   // R8: version 2 only while one is there
    const std::string text = Json{{"version", smart ? kSmartVersion : kVersion}, {"next_id", next_id_}, {"collections", arr}}.dump() + "\n";
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    if (const Saved s = save_file(file_, text); !s.ok()) throw std::runtime_error("cannot write the collections file: " + s.why);
}

void CollectionStore::commit(const State& before) {
    try {
        write();
    } catch (...) {
        list_ = before.list;
        next_id_ = before.next_id;
        throw;
    }
}

uint64_t CollectionStore::create(std::wstring name, const std::vector<fs::path>& photos) {
    require_writable();
    name = unique_name(std::move(name), 0);
    const State before{list_, next_id_};
    Collection c;
    c.id = next_id_++;
    c.name = std::move(name);
    c.photos = normalized(photos);
    list_.push_back(std::move(c));
    commit(before);
    return list_.back().id;
}

uint64_t CollectionStore::create_smart(std::wstring name, SmartRules rules) {
    require_writable();
    check_rules(rules);
    name = unique_name(std::move(name), 0);
    const State before{list_, next_id_};
    Collection c;
    c.id = next_id_++;
    c.name = std::move(name);
    c.smart = std::move(rules);
    list_.push_back(std::move(c));
    commit(before);
    return list_.back().id;
}

void CollectionStore::set_smart(uint64_t id, std::wstring name, SmartRules rules) {
    Collection* c = mut(id);
    if (!c) throw std::out_of_range("no such collection");
    if (!c->smart) throw std::invalid_argument("not a smart collection");
    require_writable();
    check_rules(rules);
    const State before{list_, next_id_};
    c->name = unique_name(std::move(name), id);
    c->smart = std::move(rules);
    commit(before);
}

bool CollectionStore::is_smart(uint64_t id) const {
    const Collection* c = find(id);
    return c && c->smart;
}

void CollectionStore::rename(uint64_t id, std::wstring name) {
    Collection* c = mut(id);
    if (!c) throw std::out_of_range("no such collection");
    require_writable();
    const State before{list_, next_id_};
    c->name = unique_name(std::move(name), id);
    commit(before);
}

void CollectionStore::remove(uint64_t id) {
    const auto it = std::ranges::find(list_, id, &Collection::id);
    if (it == list_.end()) throw std::out_of_range("no such collection");
    require_writable();
    const State before{list_, next_id_};
    list_.erase(it);
    commit(before);
}

void CollectionStore::restore(const Collection& c, size_t index) {
    require_writable();
    if (c.smart) check_rules(*c.smart);
    if (find(c.id)) throw std::invalid_argument("that collection is already in the list");
    const State before{list_, next_id_};
    list_.insert(list_.begin() + std::min(index, list_.size()), c);
    next_id_ = std::max(next_id_, c.id + 1);
    commit(before);
}

std::vector<fs::path> CollectionStore::add(uint64_t id, const std::vector<fs::path>& now) {
    Collection* c = mut(id);
    if (!c) throw std::out_of_range("no such collection");
    if (c->smart) throw std::invalid_argument("a smart collection holds no photos by hand");
    require_writable();
    std::unordered_set<std::wstring> members;
    for (const fs::path& p : c->photos) members.insert(p.native());
    std::vector<fs::path> added;
    for (fs::path& p : normalized(now))
        if (members.insert(p.native()).second) added.push_back(std::move(p));
    if (added.empty()) return added;
    const State before{list_, next_id_};
    c->photos.insert(c->photos.end(), added.begin(), added.end());
    commit(before);
    return added;
}

std::vector<fs::path> CollectionStore::take(uint64_t id, const std::vector<fs::path>& now) {
    Collection* c = mut(id);
    if (!c) throw std::out_of_range("no such collection");
    if (c->smart) throw std::invalid_argument("a smart collection holds no photos by hand");
    require_writable();
    std::unordered_set<std::wstring> members;
    for (const fs::path& p : c->photos) members.insert(p.native());
    std::vector<fs::path> taken_out;
    std::unordered_set<std::wstring> gone;
    for (fs::path& p : normalized(now))
        if (members.contains(p.native())) {
            gone.insert(p.native());
            taken_out.push_back(std::move(p));
        }
    if (taken_out.empty()) return taken_out;
    const State before{list_, next_id_};
    std::erase_if(c->photos, [&](const fs::path& p) { return gone.contains(p.native()); });
    commit(before);
    return taken_out;
}

std::vector<PhotoRef> CollectionStore::photos_of(uint64_t id, const std::vector<PhotoRef>& catalog) const {
    std::vector<PhotoRef> out;
    const Collection* c = find(id);
    if (!c) return out;
    if (c->smart) return catalog;   // the candidates; the window's base step applies the rules
    std::unordered_set<std::wstring> members;
    for (const fs::path& p : c->photos) members.insert(p.native());
    for (const PhotoRef& r : catalog)
        if (members.contains(member_path(r).native())) out.push_back(r);   // plan 16: a copy is its own member
    return out;
}

void CollectionStore::rekey(const std::vector<std::pair<fs::path, fs::path>>& members) {
    std::unordered_map<std::wstring, fs::path> to;   // normal first -> normal second
    for (const auto& [a, b] : members) to.emplace(normal_path(a).native(), normal_path(b));
    std::vector<Collection> next = list_;
    for (Collection& c : next) {
        if (c.smart) continue;
        std::unordered_set<std::wstring> held;
        for (const fs::path& p : c.photos) held.insert(p.native());
        for (fs::path& p : c.photos)
            if (const auto it = to.find(p.native()); it != to.end() && it->second.native() != p.native()) {
                if (held.contains(it->second.native())) throw std::logic_error("collection " + std::to_string(c.id) + " holds both " + narrow(p.wstring()) + " and " + narrow(it->second.wstring()));
                p = it->second;
            }
    }
    if (next == list_) return;
    require_writable();
    const State before{list_, next_id_};
    list_ = std::move(next);
    commit(before);
}

std::string collection_step_x(const char* op, const Collection& c, size_t index, const std::wstring& old_name) {
    Json x = {{"op", op}, {"index", index}, {"collection", entry_json(c, std::string_view(op) != "rename")}};
    if (!old_name.empty()) x["old_name"] = narrow(old_name);
    return x.dump();
}

std::string collection_step_op(const std::string& xs) {
    try {
        const Json x = Json::parse(xs);
        if (x.is_object() && x.contains("op") && x.at("op").is_string()) {
            const std::string op = x.at("op").get<std::string>();
            if (op == "new" || op == "rename" || op == "delete") return op;
        }
    } catch (const std::exception&) {
    }
    return {};
}

bool apply_collection_list_step(CollectionStore& store, const std::string& xs, bool undo, std::string* write_error) {
    if (!store.writable()) return false;
    Collection c;
    std::string op;
    size_t index = 0;
    std::wstring old_name;
    try {
        const Json x = Json::parse(xs);
        if (!x.is_object() || !x.contains("op") || !x.at("op").is_string() || !x.contains("index") || !x.at("index").is_number_unsigned() ||
            !x.contains("collection") || !entry_from(x.at("collection"), c))
            return false;
        op = x.at("op").get<std::string>();
        index = x.at("index").get<size_t>();
        if (const auto o = x.find("old_name"); o != x.end() && o->is_string()) old_name = trimmed(widen(o->get<std::string>()));
    } catch (const std::exception&) {
        return false;
    }
    try {
        const Collection* cur = store.find(c.id);
        if (op == "new" || op == "delete") {
            if (undo == (op == "new")) {   // new undone, delete redone: the collection goes
                if (!cur) return false;
                store.remove(c.id);
            } else {                       // delete undone, new redone: it comes back as it was (members and order too)
                if (cur) return false;
                store.restore(c, index);
            }
            return true;
        }
        if (op != "rename" || !name_ok(old_name)) return false;
        const std::wstring& from = undo ? c.name : old_name;   // the name the step expects now
        const std::wstring& to = undo ? old_name : c.name;
        if (!cur || cur->name != from || taken(store.list(), to, c.id)) return false;
        store.rename(c.id, to);
        return true;
    } catch (const std::runtime_error& e) {   // the file could not be written: the store rolled back, the step is skipped
        if (write_error) *write_error = e.what();
        return false;
    } catch (const std::exception&) {
        return false;
    }
}

std::string smart_step_x(const char* op, const Collection& c, size_t index, const Collection* before) {
    Json x = {{"op", op}, {"index", index}, {"collection", entry_json(c)}};
    if (before) x["before"] = entry_json(*before);
    return x.dump();
}

std::string smart_step_op(const std::string& xs) {
    try {
        const Json x = Json::parse(xs);
        if (x.is_object() && x.contains("op") && x.at("op").is_string()) {
            const std::string op = x.at("op").get<std::string>();
            if (op == "new" || op == "edit" || op == "delete") return op;
        }
    } catch (const std::exception&) {
    }
    return {};
}

bool apply_smart_list_step(CollectionStore& store, const std::string& xs, bool undo, std::string* write_error) {
    if (!store.writable()) return false;
    Collection c, old;   // c: the entry as the step carries it; old: an edit's entry before
    std::string op;
    size_t index = 0;
    try {
        const Json x = Json::parse(xs);
        if (!x.is_object() || !x.contains("op") || !x.at("op").is_string() || !x.contains("index") || !x.at("index").is_number_unsigned() ||
            !x.contains("collection") || !entry_from(x.at("collection"), c) || !c.smart)
            return false;
        op = x.at("op").get<std::string>();
        index = x.at("index").get<size_t>();
        if (op == "edit") {
            if (!x.contains("before") || !entry_from(x.at("before"), old) || !old.smart || old.id != c.id) return false;
        } else if (op != "new" && op != "delete") {
            return false;
        }
    } catch (const std::exception&) {
        return false;
    }
    try {
        const Collection* cur = store.find(c.id);
        if (op == "edit") {
            const Collection& from = undo ? c : old;   // what the store holds now, if the step is to apply
            const Collection& to = undo ? old : c;
            if (!cur || !(*cur == from) || taken(store.list(), to.name, c.id)) return false;
            store.set_smart(c.id, to.name, *to.smart);
        } else if (undo == (op == "new")) {   // new undone, delete redone: it goes (a new only when it is as the step left it)
            if (!cur || (op == "new" && !(*cur == c))) return false;
            store.remove(c.id);
        } else {                              // delete undone, new redone: it comes back at its place
            if (cur) return false;
            store.restore(c, index);
        }
        return true;
    } catch (const std::runtime_error& e) {   // the file could not be written: the store rolled back, the step is skipped
        if (write_error) *write_error = e.what();
        return false;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace otaru::app
