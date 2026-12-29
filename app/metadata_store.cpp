#include "app/metadata_store.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

#include <QByteArray>
#include <QChar>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/library.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr int kVersion = 1;
constexpr const char* kFieldKeys[kMetaFieldCount] = {"title",       "caption", "creator", "copyright",
                                                     "sublocation", "city",    "state",   "country"};

QString folded(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())).toCaseFolded(); }

// Control characters to spaces, the ends trimmed.
std::wstring clean(std::wstring_view in) {
    std::wstring s(in);
    for (wchar_t& c : s)
        if (c < 0x20 || c == 0x7f) c = L' ';
    return QString::fromStdWString(s).trimmed().toStdWString();   // Qt's notion of space: also U+3000 and U+00A0, whatever the C locale
}

// At most `max` UTF-16 units without splitting a surrogate pair, the new end trimmed.
std::wstring cut(std::wstring s, size_t max) {
    if (s.size() <= max) return s;
    size_t n = max;
    if (n > 0 && s[n - 1] >= 0xD800 && s[n - 1] <= 0xDBFF) --n;
    s.resize(n);
    while (!s.empty() && QChar(char16_t(s.back())).isSpace()) s.pop_back();
    return s;
}

// Each through normalize_keyword, none dropped twice (case folded, the first spelling stays), 500 at most.
std::vector<std::wstring> unique_keywords(const std::vector<std::wstring>& in) {
    std::vector<std::wstring> out;
    std::set<QString> seen;
    for (const std::wstring& k : in) {
        std::wstring n = normalize_keyword(k);
        if (n.empty() || out.size() >= MetadataStore::kMaxKeywords) continue;
        if (seen.insert(folded(n)).second) out.push_back(std::move(n));
    }
    return out;
}

size_t field_max(size_t i) { return i == size_t(MetaField::Caption) ? MetadataStore::kMaxCaption : MetadataStore::kMaxField; }

// The photo object from R1; nullopt on a wrong type.
std::optional<PhotoMetadata> from_object(const Json& j) {
    if (!j.is_object()) return std::nullopt;
    PhotoMetadata m;
    if (const auto k = j.find("k"); k != j.end()) {
        if (!k->is_array()) return std::nullopt;
        for (const Json& e : *k) {
            if (!e.is_string()) return std::nullopt;
            m.keywords.push_back(widen(e.get<std::string>()));
        }
    }
    for (size_t i = 0; i < kMetaFieldCount; ++i)
        if (const auto f = j.find(kFieldKeys[i]); f != j.end()) {
            if (!f->is_string()) return std::nullopt;
            m.fields[i] = widen(f->get<std::string>());
        }
    return normalize(std::move(m));
}

Json to_object(const PhotoMetadata& m) {
    Json j = Json::object();
    if (!m.keywords.empty()) {
        Json k = Json::array();
        for (const std::wstring& w : m.keywords) k.push_back(narrow(w));
        j["k"] = std::move(k);
    }
    for (size_t i = 0; i < kMetaFieldCount; ++i)
        if (!m.fields[i].empty()) j[kFieldKeys[i]] = narrow(m.fields[i]);
    return j;
}

}  // namespace

const char* meta_field_key(MetaField f) { return kFieldKeys[size_t(f)]; }

bool PhotoMetadata::empty() const {
    return keywords.empty() && std::ranges::all_of(fields, [](const std::wstring& s) { return s.empty(); });
}

std::wstring normalize_keyword(std::wstring_view in) {
    std::wstring s(in);
    std::ranges::replace(s, L',', L' ');
    s = clean(s);
    while (!s.empty() && s.back() == L'*') {
        s.pop_back();
        s = clean(s);
    }
    std::wstring out;
    size_t from = 0;
    for (;;) {
        const size_t gt = s.find(L'>', from);
        const std::wstring part = clean(std::wstring_view(s).substr(from, gt == std::wstring::npos ? gt : gt - from));
        if (part.empty()) return {};
        if (!out.empty()) out += L" > ";
        out += part;
        if (gt == std::wstring::npos) break;
        from = gt + 1;
    }
    return out.size() > MetadataStore::kMaxKeyword ? std::wstring() : out;
}

PhotoMetadata normalize(PhotoMetadata m) {
    m.keywords = unique_keywords(m.keywords);
    for (size_t i = 0; i < kMetaFieldCount; ++i) m.fields[i] = cut(clean(m.fields[i]), field_max(i));
    return m;
}

std::vector<std::wstring> parse_keywords(std::wstring_view text) {
    std::vector<std::wstring> parts;
    size_t from = 0;
    for (;;) {
        const size_t comma = text.find(L',', from);
        parts.emplace_back(text.substr(from, comma == std::wstring_view::npos ? comma : comma - from));
        if (comma == std::wstring_view::npos) break;
        from = comma + 1;
    }
    return unique_keywords(parts);
}

std::vector<std::wstring> add_keywords(const std::vector<std::wstring>& have, const std::vector<std::wstring>& add) {
    std::vector<std::wstring> all = have;
    all.insert(all.end(), add.begin(), add.end());
    return unique_keywords(all);
}

std::vector<std::wstring> remove_keywords(const std::vector<std::wstring>& have, const std::vector<std::wstring>& gone) {
    std::set<QString> drop;
    for (const std::wstring& g : gone)
        if (const std::wstring n = normalize_keyword(g); !n.empty()) drop.insert(folded(n));
    std::vector<std::wstring> out;
    for (const std::wstring& k : have)
        if (!drop.contains(folded(k))) out.push_back(k);
    return out;
}

bool same_keyword(std::wstring_view a, std::wstring_view b) { return folded(a) == folded(b); }

std::string metadata_json(const PhotoMetadata& m) { return to_object(m).dump(); }

std::optional<PhotoMetadata> metadata_from_json(std::string_view text) {
    const Json j = Json::parse(text.begin(), text.end(), nullptr, false);
    if (j.is_discarded()) return std::nullopt;
    return from_object(j);
}

std::vector<KeywordRow> keyword_tree(const MetadataStore& store, const std::vector<fs::path>& catalog_files) {
    struct Node {
        std::wstring full, label;
        int depth = 0;
        bool keyword = false;
        size_t count = 0;
    };
    // by the case-folded parts, compared part by part: a parent is right before its children, and a sibling such as "Kyoto 2026" never comes between them
    std::map<std::vector<QString>, Node> nodes;
    std::set<std::wstring> seen;
    for (const fs::path& file : catalog_files) {
        if (!seen.insert(normal_path(file).native()).second) continue;   // a file once, whatever its spelling
        for (const std::wstring& kw : store.get(file).keywords) {
            std::wstring prefix;
            std::vector<QString> key;
            size_t from = 0;
            for (int depth = 0;; ++depth) {
                const size_t gt = kw.find(L" > ", from);
                const bool last = gt == std::wstring::npos;
                const std::wstring part = kw.substr(from, last ? gt : gt - from);
                if (depth > 0) prefix += L" > ";
                prefix += part;
                key.push_back(folded(part));
                Node& n = nodes.try_emplace(key).first->second;
                if (n.full.empty()) n = Node{prefix, part, depth, false, 0};
                if (last) {
                    n.keyword = true;
                    ++n.count;
                    break;
                }
                from = gt + 3;
            }
        }
    }
    std::vector<KeywordRow> rows;
    for (const auto& [parts, n] : nodes) {
        KeywordRow r;
        r.keyword = n.keyword ? n.full : std::wstring();
        r.label = n.label;
        r.depth = n.depth;
        r.count = n.count;
        rows.push_back(std::move(r));
    }
    return rows;
}

void keyword_checks(std::vector<KeywordRow>& rows, const std::vector<PhotoMetadata>& targets) {
    std::vector<std::set<QString>> have;
    for (const PhotoMetadata& t : targets) {
        have.emplace_back();
        for (const std::wstring& k : t.keywords) have.back().insert(folded(k));
    }
    for (KeywordRow& r : rows) {
        r.check = KeywordRow::Check::None;
        if (r.keyword.empty() || have.empty()) continue;
        const QString key = folded(r.keyword);
        const size_t on = size_t(std::ranges::count_if(have, [&](const std::set<QString>& h) { return h.contains(key); }));
        r.check = on == have.size() ? KeywordRow::Check::All : on > 0 ? KeywordRow::Check::Some : KeywordRow::Check::None;
    }
}

std::vector<KeywordRow> keyword_rows(const MetadataStore& store, const std::vector<fs::path>& catalog_files, const std::vector<PhotoMetadata>& targets) {
    std::vector<KeywordRow> rows = keyword_tree(store, catalog_files);
    keyword_checks(rows, targets);
    return rows;
}

std::wstring MetadataView::keyword_text() const {
    std::wstring out;
    for (size_t i = 0; i < keywords.size(); ++i) {
        if (i) out += L", ";
        out += keywords[i];
        if (!on_all[i]) out += L'*';
    }
    return out;
}

MetadataView metadata_view(const std::vector<PhotoMetadata>& targets) {
    MetadataView v;
    v.targets = targets.size();
    std::map<QString, size_t> index;   // case-folded keyword -> its place in v.keywords
    std::vector<size_t> number;        // how many targets have it
    for (const PhotoMetadata& t : targets)
        for (const std::wstring& k : t.keywords) {
            const auto [it, added] = index.try_emplace(folded(k), v.keywords.size());
            if (added) {
                v.keywords.push_back(k);
                number.push_back(0);
            }
            ++number[it->second];   // a photo's keywords are unique case blind (normalize), so once per target
        }
    for (const size_t n : number) v.on_all.push_back(n == targets.size());
    for (size_t f = 0; f < kMetaFieldCount; ++f) {
        if (targets.empty()) v.fields[f] = std::wstring();
        else if (std::ranges::all_of(targets, [&](const PhotoMetadata& t) { return t.fields[f] == targets[0].fields[f]; })) v.fields[f] = targets[0].fields[f];
    }
    return v;
}

KeywordDiff keyword_diff(const MetadataView& shown, std::wstring_view text) {
    KeywordDiff d;
    std::set<QString> in_text;
    size_t from = 0;
    for (;;) {
        const size_t comma = text.find(L',', from);
        const std::wstring token = clean(text.substr(from, comma == std::wstring_view::npos ? comma : comma - from));
        const bool star = !token.empty() && token.back() == L'*';
        const std::wstring kw = normalize_keyword(token);
        if (!kw.empty() && in_text.insert(folded(kw)).second) {
            const auto at = std::ranges::find_if(shown.keywords, [&](const std::wstring& k) { return same_keyword(k, kw); });
            const bool partial = at != shown.keywords.end() && !shown.on_all[size_t(at - shown.keywords.begin())];
            if (at == shown.keywords.end() || (partial && !star)) d.add.push_back(kw);
        }
        if (comma == std::wstring_view::npos) break;
        from = comma + 1;
    }
    for (const std::wstring& k : shown.keywords)
        if (!in_text.contains(folded(k))) d.remove.push_back(k);
    return d;
}

MetadataStore::MetadataStore(fs::path file) : file_(std::move(file)) {
    if (file_.empty()) return;
    std::string why;
    const std::optional<std::string> bytes = read_file(file_, why);
    if (!bytes && why.empty()) return;   // missing: empty; a write would make it
    const auto load = [&]() -> bool {
        if (!bytes) return false;
        const Json j = Json::parse(shallow_json(*bytes), nullptr, false);
        const auto photos = j.is_object() ? j.find("photos") : j.end();
        if (j.is_discarded() || !j.is_object() || photos == j.end() || !photos->is_object()) return false;
        if (const auto version = j.find("version"); version != j.end()) {   // present but not a whole number, or past 1: read only (a newer file's)
            if (!version->is_number_integer()) {
                read_error_ = true;
                writable_ = false;
            } else if (version->is_number_unsigned() ? version->get<uint64_t>() > uint64_t(kVersion) : version->get<long long>() > kVersion) {
                writable_ = false;
            }
        }
        try {
            for (const auto& [key, value] : photos->items()) {
                const std::optional<PhotoMetadata> m = from_object(value);
                if (!m) return false;
                if (!m->empty()) photos_.emplace(normal_path(fs::path(widen(key))).native(), *m);   // two spellings of one path: the first stays
            }
        } catch (const std::exception&) {
            return false;   // a key normal_path cannot take
        }
        return true;
    };
    if (!load()) {
        read_error_ = true;
        writable_ = false;   // there but unusable: its bytes stay as they are
        photos_.clear();
    }
}

const PhotoMetadata& MetadataStore::get(const fs::path& photo) const {
    static const PhotoMetadata none;
    const auto it = photos_.find(normal_path(photo).native());
    return it == photos_.end() ? none : it->second;
}

void MetadataStore::write() {
    if (file_.empty()) return;
    Json photos = Json::object();
    for (const auto& [path, m] : photos_) photos[narrow(path)] = to_object(m);
    const std::string text = Json{{"version", kVersion}, {"photos", photos}}.dump() + "\n";
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    if (const Saved s = save_file(file_, text); !s.ok()) throw std::runtime_error("cannot write the metadata file: " + s.why);
}

void MetadataStore::set(const std::vector<std::pair<fs::path, PhotoMetadata>>& changes) {
    if (!writable_) throw std::runtime_error(read_error_ ? "the metadata file cannot be read and is left as it is"
                                                         : "the metadata file is a newer OTARU's and is only read");
    // ponytail: the whole map is copied for the rollback; per-photo undo records if a 100k catalog makes it slow
    const std::map<std::wstring, PhotoMetadata> before = photos_;
    try {
        for (const auto& [photo, value] : changes) {
            PhotoMetadata m = normalize(value);
            const std::wstring key = normal_path(photo).native();
            if (m.empty()) photos_.erase(key);
            else photos_[key] = std::move(m);
        }
        if (photos_ != before) write();
    } catch (...) {
        photos_ = before;
        throw;
    }
}

void MetadataStore::rekey(const std::vector<std::pair<fs::path, fs::path>>& paths) {
    std::map<std::wstring, PhotoMetadata> next = photos_;
    for (const auto& [from, to] : paths) {
        const auto f = next.find(normal_path(from).native());
        if (f == next.end()) continue;   // nothing, or moved before
        const std::wstring key = normal_path(to).native();
        if (const auto t = next.find(key); t != next.end() && !(t->second == f->second))
            throw std::logic_error("cannot move a photo's metadata: " + narrow(key) + " holds other values");
        PhotoMetadata m = std::move(f->second);
        next.erase(f);
        next[key] = std::move(m);
    }
    if (next == photos_) return;
    if (!writable_) throw std::runtime_error(read_error_ ? "the metadata file cannot be read and is left as it is"
                                                         : "the metadata file is a newer OTARU's and is only read");
    std::swap(photos_, next);   // `next` is the rollback now
    try {
        write();
    } catch (...) {
        std::swap(photos_, next);
        throw;
    }
}

}  // namespace otaru::app
