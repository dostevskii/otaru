#include "app/presets.hpp"

#include <algorithm>
#include <cwctype>
#include <optional>
#include <set>
#include <stdexcept>

#include <QByteArray>
#include <QFile>
#include <QRandomGenerator>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr int kVersion = 1;

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

std::wstring trimmed(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace(wint_t(s[a]))) ++a;
    while (b > a && std::iswspace(wint_t(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

QString folded(const std::wstring& s) { return QString::fromStdWString(s).toCaseFolded(); }

// P15c-R9: a preset neither holds nor applies the crop (Lightroom); a "crop" id read from presets.json is left out like an unknown one.
// P24-R9: nor the masks (their coordinates are the photo's own, and their strokes are not a preset's to hold).
// Plan 29 task 1: and the parts of the Exposure and White Balance groups.
constexpr CopyMask kPresetGroups = ((CopyMask(1) << (kCopyGroups + kCopyParts)) - 1) & ~(CopyMask(1) << unsigned(CopyGroup::Crop)) &
                                   ~(CopyMask(1) << unsigned(CopyGroup::Masks));

std::wstring note_text(const std::wstring& s) {
    std::wstring n = trimmed(s);
    if (n.size() > PresetStore::kMaxNote) {
        n.resize(PresetStore::kMaxNote);
        if (n.back() >= 0xD800 && n.back() < 0xDC00) n.pop_back();   // never half a surrogate pair
    }
    return n;
}

bool name_ok(const std::wstring& n) { return !n.empty() && n.size() <= PresetStore::kMaxName; }

// The keys of the groups in m, as copy_group_keys writes them, and of its parts (copy_part_keys).
std::set<std::string> keys_of(CopyMask m) {
    std::set<std::string> k;
    for (size_t g = 0; g < kCopyGroups; ++g)
        if ((m >> g) & 1u)
            for (const std::string& key : copy_group_keys(CopyGroup(g))) k.insert(key);
    for (size_t j = 0; j < kCopyParts; ++j)
        if (m & part_bit(CopyPart(j)))
            for (const std::string& key : copy_part_keys(CopyPart(j))) k.insert(key);
    return k;
}

// `full` (a render_settings_json) cut down to the keys of the groups in m.
Json restricted(const Json& full, CopyMask m) {
    Json out = Json::object();
    for (const std::string& key : keys_of(m)) {
        const Json* from = &full;
        Json* to = &out;
        for (const std::string& part : copy_key_path(key)) {   // "edit.x" and "marks.g.x" are members of their objects
            from = &from->at(part);
            to = &(*to)[part];
        }
        *to = *from;
    }
    return out;
}

// `from` cut down the same way, keeping only keys that are in m's groups (unknown ones and other groups' are skipped).
Json known_part(const Json& from, CopyMask m) {
    Json out = Json::object();
    for (const std::string& key : keys_of(m)) {
        const Json* at = &from;
        const std::vector<std::string> path = copy_key_path(key);
        for (const std::string& part : path) {
            if (!at->is_object()) { at = nullptr; break; }
            const auto it = at->find(part);
            if (it == at->end()) { at = nullptr; break; }
            at = &*it;
        }
        if (!at) continue;
        Json* to = &out;
        for (const std::string& part : path) to = &(*to)[part];
        *to = *at;
    }
    return out;
}

RenderSettings overlay(const Json& settings) {
    Json j = render_settings_json(app_default_settings());
    for (const auto& [k, v] : settings.items()) {   // a preset holds only its groups' keys: "edit", "scene" and "marks" merge, the marks one level deeper
        if (k == "edit") {
            for (const auto& [ek, ev] : v.items()) j["edit"][ek] = ev;
        } else if (k == "scene") {   // plan 18 (P18-R10): the Calibration, Basic and Grain groups each hold part of it; a key an old preset lacks stays the default
            for (const auto& [sk, sv] : v.items()) j["scene"][sk] = sv;
        } else if (k == "marks") {
            for (const auto& [g, o] : v.items())
                for (const auto& [mk, mv] : o.items()) j["marks"][g][mk] = mv;
        } else {
            j[k] = v;
        }
    }
    return render_settings_from(j, "preset");
}

Json entry_json(const Preset& p) {
    Json j{{"id", p.id}, {"name", narrow(p.name)}, {"groups", ids_of(p.groups)}, {"settings", Json::parse(p.settings_json)}};
    if (p.rating) j["rating"] = p.rating;
    if (!p.note.empty()) j["note"] = narrow(p.note);
    return j;
}

// One entry of the file (or of a step's "x"); false when it is unusable. Unknown group ids and unknown keys are left out.
bool entry_from(const Json& e, Preset& out) {
    if (!e.is_object()) return false;
    const auto id = e.find("id"), name = e.find("name"), groups = e.find("groups"), settings = e.find("settings");
    if (id == e.end() || !id->is_string() || id->get<std::string>().empty()) return false;
    if (name == e.end() || !name->is_string() || groups == e.end() || !groups->is_array()) return false;
    if (settings == e.end() || !settings->is_object()) return false;
    std::vector<std::string> ids;
    for (const Json& g : *groups)
        if (g.is_string()) ids.push_back(g.get<std::string>());
    Preset p;
    p.id = id->get<std::string>();
    p.name = trimmed(widen(name->get<std::string>()));
    p.groups = mask_of(ids) & kPresetGroups;
    if (!name_ok(p.name) || p.groups == 0) return false;
    const Json kept = known_part(*settings, p.groups);
    try {
        overlay(kept);   // a value the settings refuse drops the preset alone
    } catch (const std::exception&) {
        return false;
    }
    p.settings_json = kept.dump();
    if (const auto r = e.find("rating"); r != e.end() && r->is_number_integer())   // unusable ones are left out, the preset stays
        if (const auto n = r->get<long long>(); n >= 1 && n <= 5) p.rating = int(n);
    if (const auto n = e.find("note"); n != e.end() && n->is_string()) p.note = note_text(widen(n->get<std::string>()));
    out = std::move(p);
    return true;
}

bool taken(const PresetStore& s, const std::wstring& name, const std::string& except_id) {
    const QString f = folded(name);
    return std::ranges::any_of(s.list(), [&](const Preset& p) { return p.id != except_id && folded(p.name) == f; });
}

}  // namespace

PresetStore::PresetStore(fs::path file) : file_(std::move(file)) {
    if (file_.empty()) return;
    QFile in(qpath(file_));
    if (!in.exists()) return;   // missing: none; a write would make it
    const auto unreadable = [&] { read_error_ = true; writable_ = false; };   // there but not readable (held, no access): never overwritten
    if (!in.open(QIODevice::ReadOnly)) {
        unreadable();
        return;
    }
    const QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) {
        unreadable();
        return;
    }
    Json j;
    try {
        j = Json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}));
    } catch (const std::exception&) {
        return;   // broken: none, the file untouched until the first write
    }
    if (!j.is_object()) return;
    const auto presets = j.find("presets");
    if (presets == j.end() || !presets->is_array()) return;
    const auto version = j.find("version");
    if (version != j.end() && version->is_number_integer() && version->get<long long>() > kVersion) writable_ = false;
    std::set<std::string> seen;
    for (const Json& e : *presets) {
        Preset p;
        if (entry_from(e, p) && seen.insert(p.id).second) list_.push_back(std::move(p));
    }
}

const Preset* PresetStore::find(const std::string& id) const {
    const auto it = std::ranges::find(list_, id, &Preset::id);
    return it == list_.end() ? nullptr : &*it;
}

std::wstring PresetStore::unique_name(std::wstring name, const std::string& except_id) const {
    name = trimmed(name);
    if (!name_ok(name)) throw std::invalid_argument("a preset's name is 1 to 64 characters");
    if (!taken(*this, name, except_id)) return name;
    for (int n = 2;; ++n) {
        const std::wstring candidate = name + L" (" + std::to_wstring(n) + L")";
        if (!taken(*this, candidate, except_id)) return candidate;
    }
}

void PresetStore::write() {
    if (file_.empty()) return;
    Json arr = Json::array();
    for (const Preset& p : list_) arr.push_back(entry_json(p));
    const std::string text = Json{{"version", kVersion}, {"presets", arr}}.dump() + "\n";
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    if (const Saved s = save_file(file_, text); !s.ok()) throw std::runtime_error("cannot write the presets file: " + s.why);
}

// The list changed: written; when that fails the list goes back to `before` and the error goes on.
void PresetStore::commit(const std::vector<Preset>& before) {
    try {
        write();
    } catch (...) {
        list_ = before;
        throw;
    }
}

const Preset& PresetStore::add(std::wstring name, CopyMask groups, const RenderSettings& from) {
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    name = unique_name(std::move(name), {});
    groups = normalized(groups & kPresetGroups);
    if (groups == 0) throw std::invalid_argument("a preset carries at least one group");
    Preset p;
    do {
        p.id = QString::number(QRandomGenerator::global()->generate64(), 16).rightJustified(16, QLatin1Char('0')).toStdString();
    } while (find(p.id));
    p.name = std::move(name);
    p.groups = groups;
    p.settings_json = restricted(render_settings_json(from), groups).dump();   // never grain_seed or the leak seed: no group holds them
    const std::vector<Preset> before = list_;
    list_.push_back(std::move(p));
    commit(before);
    return list_.back();
}

void PresetStore::rename(const std::string& id, std::wstring name) {
    const auto it = std::ranges::find(list_, id, &Preset::id);
    if (it == list_.end()) throw std::out_of_range("no such preset");
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    const std::vector<Preset> before = list_;
    it->name = unique_name(std::move(name), id);
    commit(before);
}

void PresetStore::remove(const std::string& id) {
    const auto it = std::ranges::find(list_, id, &Preset::id);
    if (it == list_.end()) throw std::out_of_range("no such preset");
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    const std::vector<Preset> before = list_;
    list_.erase(it);
    commit(before);
}

size_t PresetStore::index_of(const std::string& id) const { return size_t(std::ranges::find(list_, id, &Preset::id) - list_.begin()); }

Preset& PresetStore::changing(const std::string& id) {
    const auto it = std::ranges::find(list_, id, &Preset::id);
    if (it == list_.end()) throw std::out_of_range("no such preset");
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    return *it;
}

void PresetStore::move(const std::string& id, size_t to) {
    const Preset p = changing(id);
    const std::vector<Preset> before = list_;
    std::erase_if(list_, [&](const Preset& q) { return q.id == id; });
    list_.insert(list_.begin() + std::ptrdiff_t(std::min(to, list_.size())), p);
    commit(before);
}

void PresetStore::set_rating(const std::string& id, int rating) {
    Preset& p = changing(id);
    if (rating < 0 || rating > 5) throw std::invalid_argument("a rating is 0 to 5");
    const std::vector<Preset> before = list_;
    p.rating = rating;
    commit(before);
}

void PresetStore::set_note(const std::string& id, std::wstring note) {
    Preset& p = changing(id);
    const std::vector<Preset> before = list_;
    p.note = note_text(note);
    commit(before);
}

void PresetStore::set_settings(const std::string& id, const std::string& settings_json) {
    const auto it = std::ranges::find(list_, id, &Preset::id);
    if (it == list_.end()) throw std::out_of_range("no such preset");
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    if (!Json::parse(settings_json, nullptr, false).is_object()) throw std::invalid_argument("a preset's settings are a JSON object");
    const std::vector<Preset> before = list_;
    it->settings_json = settings_json;
    commit(before);
}

void PresetStore::update(const std::string& id, const RenderSettings& from) {
    const Preset* p = find(id);
    if (!p) throw std::out_of_range("no such preset");
    set_settings(id, restricted(render_settings_json(from), p->groups).dump());   // never grain_seed or the leak seed: no group holds them
}

void PresetStore::restore(const Preset& p, size_t index) {
    if (!writable_) throw std::runtime_error("the presets file is a newer OTARU's and is only read");
    if (find(p.id)) throw std::invalid_argument("that preset is already in the list");
    const std::vector<Preset> before = list_;
    list_.insert(list_.begin() + std::min(index, list_.size()), p);
    commit(before);
}

RenderSettings PresetStore::source_of(const Preset& p) const {
    const Json j = Json::parse(p.settings_json);
    RenderSettings s = overlay(j);
    // a preset saved before plan 25c has "exposure_ev" and no "auto_exposure": record rule R12 (0 is automatic), final review I2
    if (j.contains("exposure_ev") && !j.contains("auto_exposure")) s.auto_exposure = s.exposure_ev == 0;
    return s;
}

std::string list_step_x(const char* op, const Preset& p, size_t index, const std::wstring& old_name, const std::string& old_settings_json) {
    Json x = {{"op", op}, {"index", index}, {"preset", entry_json(p)}};
    if (!old_name.empty()) x["old_name"] = narrow(old_name);
    if (!old_settings_json.empty()) x["old_settings"] = Json::parse(old_settings_json);
    return x.dump();
}

std::string list_step_x(const char* op, const Preset& p, size_t index, const Preset& before, size_t old_index) {
    Json x = {{"op", op}, {"index", index}, {"preset", entry_json(p)}};
    const std::string o = op;
    if (o == "move") x["old_index"] = old_index;
    if (o == "rating") x["old_rating"] = before.rating;
    if (o == "note") x["old_note"] = narrow(before.note);
    return x.dump();
}

std::string list_step_op(const std::string& xs) {
    try {
        const Json x = Json::parse(xs);
        if (x.is_object() && x.contains("op") && x.at("op").is_string()) {
            const std::string op = x.at("op").get<std::string>();
            if (op == "new" || op == "rename" || op == "delete" || op == "update" || op == "move" || op == "rating" || op == "note") return op;
        }
    } catch (const std::exception&) {
    }
    return {};
}

bool apply_list_step(PresetStore& store, const std::string& xs, bool undo, std::string* write_error) {
    if (!store.writable()) return false;
    Preset p;
    std::string op;
    size_t index = 0;
    std::wstring old_name;
    std::string old_settings;
    std::optional<size_t> old_index;
    std::optional<int> old_rating;
    std::optional<std::wstring> old_note;
    try {
        const Json x = Json::parse(xs);
        if (!x.is_object() || !x.contains("op") || !x.at("op").is_string() || !x.contains("index") || !x.at("index").is_number_unsigned() ||
            !x.contains("preset") || !entry_from(x.at("preset"), p))
            return false;
        op = x.at("op").get<std::string>();
        index = x.at("index").get<size_t>();
        if (const auto o = x.find("old_name"); o != x.end() && o->is_string()) old_name = trimmed(widen(o->get<std::string>()));
        if (const auto o = x.find("old_settings"); o != x.end() && o->is_object()) old_settings = o->dump();
        if (const auto o = x.find("old_index"); o != x.end() && o->is_number_unsigned()) old_index = o->get<size_t>();
        if (const auto o = x.find("old_rating"); o != x.end() && o->is_number_integer()) old_rating = o->get<int>();
        if (const auto o = x.find("old_note"); o != x.end() && o->is_string()) old_note = note_text(widen(o->get<std::string>()));
    } catch (const std::exception&) {
        return false;
    }
    try {
        const Preset* cur = store.find(p.id);
        if (op == "new" || op == "delete") {
            if (undo == (op == "new")) {   // new undone, delete redone: the preset goes
                if (!cur) return false;
                store.remove(p.id);
            } else {                       // delete undone, new redone: it comes back as it was
                if (cur) return false;
                store.restore(p, index);
            }
            return true;
        }
        if (op == "update") {
            if (old_settings.empty()) return false;
            const std::string& from = undo ? p.settings_json : old_settings;   // the settings the step expects now
            const std::string& to = undo ? old_settings : p.settings_json;
            if (!cur || cur->settings_json != from) return false;
            store.set_settings(p.id, to);
            return true;
        }
        if (op == "move") {
            if (!cur || !old_index || store.index_of(p.id) != (undo ? index : *old_index)) return false;
            store.move(p.id, undo ? *old_index : index);
            return true;
        }
        if (op == "rating") {
            if (!cur || !old_rating || cur->rating != (undo ? p.rating : *old_rating)) return false;
            store.set_rating(p.id, undo ? *old_rating : p.rating);
            return true;
        }
        if (op == "note") {
            if (!cur || !old_note || cur->note != (undo ? p.note : *old_note)) return false;
            store.set_note(p.id, undo ? *old_note : p.note);
            return true;
        }
        if (op != "rename" || !name_ok(old_name)) return false;
        const std::wstring& from = undo ? p.name : old_name;   // the name the step expects now
        const std::wstring& to = undo ? old_name : p.name;
        if (!cur || cur->name != from || taken(store, to, p.id)) return false;
        store.rename(p.id, to);
        return true;
    } catch (const std::runtime_error& e) {   // the file could not be written: the store rolled back, the step is skipped
        if (write_error) *write_error = e.what();
        return false;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace otaru::app
