#include "app/photo_filter.hpp"

#include <QDate>
#include <QString>

#include <algorithm>
#include <array>
#include <climits>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "app/info.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"

namespace otaru::app {

namespace {

using Json = nlohmann::ordered_json;   // the keys in the order written: version first

constexpr std::array<std::string_view, 3> kFlagNames = {"none", "pick", "reject"};                          // Flag's order
constexpr std::array<std::string_view, 6> kLabelNames = {"none", "red", "yellow", "green", "blue", "purple"};   // Label's order
constexpr std::array<std::string_view, 3> kOpNames = {"ge", "le", "eq"};                                    // RatingOp's order
constexpr std::array<std::string_view, 20> kRuleFieldNames = {"file_name", "keyword", "any_text", "title", "caption", "creator", "copyright", "sublocation",
                                                              "city", "state", "country", "date", "camera", "lens", "rating", "flag", "label", "edited",
                                                              "file_type", "film"};                           // RuleField's order
constexpr std::array<std::string_view, 11> kRuleOpNames = {"contains", "not_contains", "is", "is_not", "empty", "ge", "le", "last_days", "before", "after",
                                                           "between"};                                        // RuleOp's order
constexpr int32_t kEpochJulianDay = 2440588;   // QDate(1970, 1, 1).toJulianDay()

// tr(id) with %1, %2 filled
std::wstring say(Str id, const std::wstring& a, const std::wstring& b = {}) {
    const std::wstring_view t = tr(id);
    QString q = QString::fromWCharArray(t.data(), qsizetype(t.size())).arg(QString::fromStdWString(a));
    if (!b.empty()) q = q.arg(QString::fromStdWString(b));
    return q.toStdWString();
}

QString qs(std::wstring_view w) { return QString::fromWCharArray(w.data(), qsizetype(w.size())); }

bool is_control(wchar_t c) { return c < 0x20 || c == 0x7F; }

bool is_space(wchar_t c) { return c == L' ' || c == 0x3000 || c == 0xA0; }   // plan 26 final review: a Japanese IME's wide space, a pasted no-break space

// The words as typed: control characters to spaces, split at spaces (U+0020, U+3000, U+00A0)
std::vector<std::wstring> split_words(std::wstring_view text) {
    std::vector<std::wstring> words;
    std::wstring cur;
    for (const wchar_t c : text) {
        if (is_space(c) || is_control(c)) {
            if (!cur.empty()) words.push_back(std::move(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) words.push_back(std::move(cur));
    return words;
}

bool has_words(std::wstring_view text) {
    return std::ranges::any_of(text, [](wchar_t c) { return !is_space(c) && !is_control(c); });
}

template <size_t N>
std::optional<size_t> index_of(const std::array<std::string_view, N>& names, const Json& j) {
    if (!j.is_string()) return std::nullopt;
    const std::string& s = j.get_ref<const std::string&>();
    for (size_t i = 0; i < N; ++i)
        if (names[i] == s) return i;
    return std::nullopt;
}

Json filter_json(const PhotoFilter& f) {
    Json j = {{"enabled", f.enabled}, {"op", std::string(kOpNames[size_t(f.op)])}, {"rating", f.rating}};
    Json flags = Json::array(), labels = Json::array();
    for (const Flag x : f.flags) flags.push_back(std::string(kFlagNames[size_t(x)]));
    for (const Label x : f.labels) labels.push_back(std::string(kLabelNames[size_t(x)]));
    j["flags"] = std::move(flags);
    j["labels"] = std::move(labels);
    if (f.edited) j["edited"] = *f.edited;
    if (!f.text.empty()) j["text"] = narrow(f.text);
    if (!f.keywords.empty()) {
        Json kws = Json::array();
        for (const std::wstring& k : f.keywords) kws.push_back(narrow(k));
        j["keywords"] = std::move(kws);
    }
    return j;
}

// What j holds that this OTARU knows; a value it does not know is left at its default (or, in a list, skipped)
PhotoFilter filter_from(const Json& j) {
    PhotoFilter f;
    if (const auto it = j.find("enabled"); it != j.end() && it->is_boolean()) f.enabled = it->get<bool>();
    if (const auto it = j.find("op"); it != j.end())
        if (const auto i = index_of(kOpNames, *it)) f.op = RatingOp(*i);
    if (const auto it = j.find("rating"); it != j.end() && it->is_number_integer() && *it >= 0 && *it <= 5)
        f.rating = it->get<int>();
    if (const auto it = j.find("flags"); it != j.end() && it->is_array())
        for (const Json& e : *it)
            if (const auto i = index_of(kFlagNames, e)) f.flags.insert(Flag(*i));
    if (const auto it = j.find("labels"); it != j.end() && it->is_array())
        for (const Json& e : *it)
            if (const auto i = index_of(kLabelNames, e)) f.labels.insert(Label(*i));
    if (const auto it = j.find("edited"); it != j.end() && it->is_boolean()) f.edited = it->get<bool>();
    if (const auto it = j.find("text"); it != j.end() && it->is_string()) f.text = filter_text(widen(it->get<std::string>()));
    if (const auto it = j.find("keywords"); it != j.end() && it->is_array())
        for (const Json& e : *it) {
            if (!e.is_string()) continue;
            std::wstring k = normalize_keyword(widen(e.get<std::string>()));
            if (!k.empty() && std::ranges::none_of(f.keywords, [&](const std::wstring& have) { return same_keyword(have, k); })) f.keywords.push_back(std::move(k));
        }
    return f;
}

// ---- the filter's text and keyword conditions, prepared once per list ----

struct PreparedFilter {
    std::vector<std::wstring> words, keywords;   // case-folded
};

PreparedFilter prepare(const PhotoFilter& f) {
    PreparedFilter p;
    p.words = search_words(f.text);
    for (const std::wstring& k : f.keywords) p.keywords.push_back(fold(k));
    return p;
}

bool state_matches(const PhotoFilter& f, const PreparedFilter& p, const PhotoState& s) {
    if (!f.matches(s.meta, s.edited)) return false;
    if (!p.words.empty()) {
        if (!s.search) return false;
        for (const std::wstring& w : p.words)
            if (s.search->all.find(w) == std::wstring::npos) return false;
    }
    if (!p.keywords.empty()) {
        if (!s.search) return false;
        const bool one = std::ranges::any_of(s.search->keywords, [&](const std::wstring& have) { return std::ranges::find(p.keywords, have) != p.keywords.end(); });
        if (!one) return false;
    }
    return true;
}

// ---- the smart rules ----

enum class Kind { Text, Keyword, Date, Rating, Flag, Label, Edited, FileType, Film };
Kind kind_of(RuleField f) {
    switch (f) {
        case RuleField::Keyword: return Kind::Keyword;
        case RuleField::CaptureDate: return Kind::Date;
        case RuleField::Rating: return Kind::Rating;
        case RuleField::Flag: return Kind::Flag;
        case RuleField::Label: return Kind::Label;
        case RuleField::Edited: return Kind::Edited;
        case RuleField::FileType: return Kind::FileType;
        case RuleField::Film: return Kind::Film;
        default: return Kind::Text;
    }
}

enum class Value { None, Text, Number, Flag, Label, Day, Between };
Value value_of(const SmartRule& r) {   // the pair is in the table
    if (r.op == RuleOp::IsEmpty) return Value::None;
    switch (kind_of(r.field)) {
        case Kind::Flag: return Value::Flag;
        case Kind::Label: return Value::Label;
        case Kind::Rating:
        case Kind::Edited: return Value::Number;
        case Kind::Date: return r.op == RuleOp::InLastDays ? Value::Number : r.op == RuleOp::Between ? Value::Between : Value::Day;
        default: return Value::Text;
    }
}

int32_t first_day() { return int32_t(QDate(1, 1, 1).toJulianDay() - kEpochJulianDay); }       // years 0001..9999: day_text and parse_day agree
int32_t last_day() { return int32_t(QDate(9999, 12, 31).toJulianDay() - kEpochJulianDay); }

struct PreparedRule {
    std::wstring text;   // folded (the film's id as it is)
    std::string film;
};

std::vector<PreparedRule> prepare(const SmartRules& rs) {
    std::vector<PreparedRule> v;
    v.reserve(rs.rules.size());
    for (const SmartRule& r : rs.rules) {
        if (r.field == RuleField::Film) v.push_back({{}, narrow(r.text)});
        else v.push_back({fold(r.text), {}});
    }
    return v;
}

bool text_hit(RuleOp op, const std::wstring& have, const std::wstring& want) {
    switch (op) {
        case RuleOp::Contains: return have.find(want) != std::wstring::npos;
        case RuleOp::NotContains: return have.find(want) == std::wstring::npos;
        case RuleOp::Is: return have == want;
        case RuleOp::IsNot: return have != want;
        default: return have.empty();   // IsEmpty
    }
}

bool rule_hit(const SmartRule& r, const PreparedRule& p, const PhotoState& s, int32_t today) {
    static const SearchFacts kNone;
    const SearchFacts& f = s.search ? *s.search : kNone;
    switch (kind_of(r.field)) {
        case Kind::Keyword: {
            const auto any_of_kw = [&](auto pred) { return std::ranges::any_of(f.keywords, pred); };
            switch (r.op) {
                case RuleOp::Contains: return any_of_kw([&](const std::wstring& k) { return k.find(p.text) != std::wstring::npos; });
                case RuleOp::NotContains: return !any_of_kw([&](const std::wstring& k) { return k.find(p.text) != std::wstring::npos; });
                case RuleOp::Is: return any_of_kw([&](const std::wstring& k) { return k == p.text; });
                case RuleOp::IsNot: return !any_of_kw([&](const std::wstring& k) { return k == p.text; });
                default: return f.keywords.empty();
            }
        }
        case Kind::Date: {
            if (!s.index) return false;
            const int64_t ms = s.index->taken_ms();
            if (ms < 0) return false;
            const int32_t d = day_of(ms);
            switch (r.op) {
                case RuleOp::InLastDays: return d <= today && d >= today - (r.number - 1);
                case RuleOp::Before: return d < r.day;
                case RuleOp::After: return d > r.day;
                default: return d >= std::min(r.day, r.day2) && d <= std::max(r.day, r.day2);   // Between, either way round
            }
        }
        case Kind::Rating: return r.op == RuleOp::AtLeast ? s.meta.rating >= r.number : r.op == RuleOp::AtMost ? s.meta.rating <= r.number : s.meta.rating == r.number;
        case Kind::Flag: return (int(s.meta.flag) == r.number) == (r.op == RuleOp::Is);
        case Kind::Label: return (int(s.meta.label) == r.number) == (r.op == RuleOp::Is);
        case Kind::Edited: return s.edited == (r.number != 0);
        case Kind::FileType: return text_hit(r.op, f.type, p.text);
        case Kind::Film: return (s.film == p.film) == (r.op == RuleOp::Is);
        case Kind::Text: break;
    }
    switch (r.field) {
        case RuleField::FileName: return text_hit(r.op, f.name, p.text);
        case RuleField::AnyText: return text_hit(r.op, f.all, p.text);
        case RuleField::Camera: return text_hit(r.op, s.index ? fold(camera_text(*s.index)) : std::wstring(), p.text);
        case RuleField::Lens: return text_hit(r.op, s.index ? fold(exif_summary_of(*s.index).lens) : std::wstring(), p.text);
        default: return text_hit(r.op, f.fields[size_t(r.field) - size_t(RuleField::Title)], p.text);   // Title .. Country
    }
}

bool rules_hit(const SmartRules& rs, const std::vector<PreparedRule>& prep, const PhotoState& s, int32_t today) {
    if (rs.rules.empty()) return false;
    for (size_t i = 0; i < rs.rules.size(); ++i)
        if (rule_hit(rs.rules[i], prep[i], s, today) == rs.any) return rs.any;   // any: the first hit; all: the first miss
    return !rs.any;
}

bool read_int(const Json& j, int& out) {
    if (!j.is_number_integer()) return false;
    if (j.is_number_unsigned()) {
        if (j.get<uint64_t>() > uint64_t(INT_MAX)) return false;
        out = int(j.get<uint64_t>());
        return true;
    }
    const int64_t v = j.get<int64_t>();
    if (v < INT_MIN || v > INT_MAX) return false;
    out = int(v);
    return true;
}

std::optional<SmartRule> rule_from(const Json& j) {
    if (!j.is_object()) return std::nullopt;
    const auto f = j.find("f"), op = j.find("op");
    if (f == j.end() || op == j.end()) return std::nullopt;
    const auto fi = index_of(kRuleFieldNames, *f);
    const auto oi = index_of(kRuleOpNames, *op);
    if (!fi || !oi) return std::nullopt;
    SmartRule r;
    r.field = RuleField(*fi);
    r.op = RuleOp(*oi);
    const auto day = [&](const char* key, int32_t& out) {
        const auto it = j.find(key);
        if (it == j.end() || !it->is_string()) return false;
        const std::optional<int32_t> d = parse_day(it->get_ref<const std::string&>());
        if (d) out = *d;
        return d.has_value();
    };
    switch (value_of(r)) {
        case Value::None: break;
        case Value::Text: {
            const auto it = j.find("v");
            if (it == j.end() || !it->is_string()) return std::nullopt;
            r.text = widen(it->get<std::string>());
            break;
        }
        case Value::Number: {
            const auto it = j.find("n");
            if (it == j.end() || !read_int(*it, r.number)) return std::nullopt;
            break;
        }
        case Value::Flag:
        case Value::Label: {
            const auto it = j.find("v");
            const auto i = it == j.end() ? std::nullopt : value_of(r) == Value::Flag ? index_of(kFlagNames, *it) : index_of(kLabelNames, *it);
            if (!i) return std::nullopt;
            r.number = int(*i);
            break;
        }
        case Value::Day:
            if (!day("d", r.day)) return std::nullopt;
            break;
        case Value::Between:
            if (!day("d", r.day) || !day("d2", r.day2)) return std::nullopt;
            break;
    }
    if (!rule_valid(r)) return std::nullopt;
    return r;
}

}  // namespace

std::wstring fold(std::wstring_view s) { return qs(s).toCaseFolded().toStdWString(); }

std::wstring filter_text(std::wstring_view t) {
    std::wstring out(t.substr(0, 256));
    if (t.size() > 256 && (out.back() & 0xFC00) == 0xD800) out.pop_back();   // not between the halves of a surrogate pair
    for (wchar_t& c : out)
        if (is_control(c)) c = L' ';
    return out;
}

std::vector<std::wstring> search_words(std::wstring_view text) {
    std::vector<std::wstring> words = split_words(text);
    for (std::wstring& w : words) w = fold(w);
    return words;
}

SearchFacts search_facts(const std::filesystem::path& file, const PhotoMetadata& m) {
    SearchFacts f;
    f.name = fold(file.filename().wstring());
    std::wstring ext = file.extension().wstring();
    if (!ext.empty()) ext.erase(0, 1);
    f.type = fold(ext);
    f.all = f.name;
    for (const std::wstring& k : m.keywords) {
        f.keywords.push_back(fold(k));
        f.all += L'\n' + f.keywords.back();
    }
    for (size_t i = 0; i < kMetaFieldCount; ++i) {
        f.fields[i] = fold(m.fields[i]);
        if (!f.fields[i].empty()) f.all += L'\n' + f.fields[i];
    }
    return f;
}

bool PhotoFilter::any() const {
    return !flags.empty() || rating_set() || !labels.empty() || edited.has_value() || !keywords.empty() || has_words(text);
}

bool PhotoFilter::matches(const PhotoMeta& m, bool edited_now) const {
    if (!flags.empty() && !flags.contains(m.flag)) return false;
    if (rating_set()) {
        const bool ok = op == RatingOp::AtLeast ? m.rating >= rating : op == RatingOp::AtMost ? m.rating <= rating : m.rating == rating;
        if (!ok) return false;
    }
    if (!labels.empty() && !labels.contains(m.label)) return false;
    return !edited || *edited == edited_now;
}

bool PhotoFilter::matches(const PhotoState& s) const { return state_matches(*this, prepare(*this), s); }

std::wstring PhotoFilter::describe() const {
    std::wstring out;
    const auto add = [&out](const std::wstring& piece) { out += (out.empty() ? L"" : L", ") + piece; };
    if (rating_set()) {
        static constexpr const wchar_t* kOps[] = {L"≥", L"≤", L"="};
        add(std::wstring(L"★") + kOps[size_t(op)] + std::to_wstring(rating));
    }
    for (const Flag x : {Flag::Pick, Flag::None, Flag::Reject})   // Lightroom's order: Flagged, Unflagged, Rejected
        if (flags.contains(x)) add(std::wstring(tr(x == Flag::Pick ? Str::ActFlagPick : x == Flag::None ? Str::ActFlagNone : Str::ActFlagReject)));
    for (const Label x : {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None})
        if (labels.contains(x)) add(std::wstring(tr(x == Label::None ? Str::ActLabelNone : Str(int(Str::ActLabelRed) + int(x) - 1))));
    if (edited) add(std::wstring(tr(*edited ? Str::FilterEdited : Str::FilterUnedited)));
    if (has_words(text)) {
        std::wstring words;
        for (const std::wstring& w : split_words(text)) words += (words.empty() ? L"" : L" ") + w;
        add(std::wstring(tr(Str::FilterText)) + L": \"" + words + L"\"");
    }
    if (!keywords.empty()) {
        std::wstring list;
        for (const std::wstring& k : keywords) list += (list.empty() ? L"" : L", ") + k;
        add(std::wstring(tr(Str::FilterKeywords)) + L": " + list);
    }
    return out;
}

bool SmartRules::matches(const PhotoState& s, int32_t today) const { return rules_hit(*this, prepare(*this), s, today); }

bool SmartRules::needs_index() const {
    return std::ranges::any_of(rules, [](const SmartRule& r) { return r.field == RuleField::CaptureDate || r.field == RuleField::Camera || r.field == RuleField::Lens; });
}

std::vector<RuleOp> rule_ops(RuleField f) {
    using O = RuleOp;
    switch (f) {
        case RuleField::FileName: return {O::Contains, O::NotContains, O::Is};
        case RuleField::Keyword: return {O::Contains, O::NotContains, O::Is, O::IsNot, O::IsEmpty};
        case RuleField::AnyText: return {O::Contains, O::NotContains};
        case RuleField::Title:
        case RuleField::Caption:
        case RuleField::Creator:
        case RuleField::Copyright:
        case RuleField::Sublocation:
        case RuleField::City:
        case RuleField::State:
        case RuleField::Country:
        case RuleField::Camera:
        case RuleField::Lens: return {O::Contains, O::NotContains, O::Is, O::IsEmpty};
        case RuleField::CaptureDate: return {O::InLastDays, O::Before, O::After, O::Between};
        case RuleField::Rating: return {O::AtLeast, O::AtMost, O::Is};
        case RuleField::Flag:
        case RuleField::Label:
        case RuleField::FileType:
        case RuleField::Film: return {O::Is, O::IsNot};
        case RuleField::Edited: return {O::Is};
    }
    return {};
}

SmartRule default_rule(RuleField f) {
    SmartRule r;
    r.field = f;
    const std::vector<RuleOp> ops = rule_ops(f);
    if (!ops.empty()) r.op = ops.front();
    return r;
}

bool rule_valid(const SmartRule& r) {
    const std::vector<RuleOp> ops = rule_ops(r.field);
    if (std::ranges::find(ops, r.op) == ops.end()) return false;
    const auto day_ok = [](int32_t d) { return d >= first_day() && d <= last_day(); };
    switch (kind_of(r.field)) {
        case Kind::Rating: return r.number >= 0 && r.number <= 5;
        case Kind::Flag: return r.number >= 0 && r.number <= int(Flag::Reject);
        case Kind::Label: return r.number >= 0 && r.number <= int(Label::Purple);
        case Kind::Edited: return r.number == 0 || r.number == 1;
        case Kind::Film: return true;   // "" is Film None
        case Kind::Date:
            switch (r.op) {
                case RuleOp::InLastDays: return r.number >= 1 && r.number <= 36500;
                case RuleOp::Between: return day_ok(r.day) && day_ok(r.day2);
                default: return day_ok(r.day);
            }
        default: return r.op == RuleOp::IsEmpty || !r.text.empty();   // the text kinds, the keyword and the file type
    }
}

std::string smart_rules_json(const SmartRules& rs) {
    Json rules = Json::array();
    for (const SmartRule& r : rs.rules) {
        if (!rule_valid(r)) throw std::invalid_argument("a smart rule that cannot be valid is never written");   // also keeps the name tables in range
        Json o = {{"f", std::string(kRuleFieldNames[size_t(r.field)])}, {"op", std::string(kRuleOpNames[size_t(r.op)])}};
        switch (value_of(r)) {
            case Value::None: break;
            case Value::Text: o["v"] = narrow(r.text); break;
            case Value::Number: o["n"] = r.number; break;
            case Value::Flag: o["v"] = std::string(kFlagNames[size_t(r.number)]); break;
            case Value::Label: o["v"] = std::string(kLabelNames[size_t(r.number)]); break;
            case Value::Day: o["d"] = day_text(r.day); break;
            case Value::Between:
                o["d"] = day_text(r.day);
                o["d2"] = day_text(r.day2);
                break;
        }
        rules.push_back(std::move(o));
    }
    return Json{{"any", rs.any}, {"rules", std::move(rules)}}.dump();
}

std::optional<SmartRules> smart_rules_from_json(std::string_view text) {
    const Json j = Json::parse(text.begin(), text.end(), nullptr, false);
    if (!j.is_object()) return std::nullopt;
    const auto any = j.find("any"), rules = j.find("rules");
    if (any == j.end() || !any->is_boolean() || rules == j.end() || !rules->is_array() || rules->empty() || rules->size() > kMaxRules) return std::nullopt;
    SmartRules out;
    out.any = any->get<bool>();
    for (const Json& e : *rules) {
        std::optional<SmartRule> r = rule_from(e);
        if (!r) return std::nullopt;   // a rule that is dropped would widen an "all" set
        out.rules.push_back(std::move(*r));
    }
    return out;
}

std::optional<int32_t> parse_day(std::string_view s) {
    if (s.size() != 10) return std::nullopt;
    const QDate d = QDate::fromString(QString::fromUtf8(s.data(), qsizetype(s.size())), QStringLiteral("yyyy-MM-dd"));
    if (!d.isValid() || d.toString(QStringLiteral("yyyy-MM-dd")).toStdString() != s) return std::nullopt;   // "2026-1-5" and the like are not the shape
    return int32_t(d.toJulianDay() - kEpochJulianDay);
}

std::string day_text(int32_t day) { return QDate::fromJulianDay(qint64(day) + kEpochJulianDay).toString(QStringLiteral("yyyy-MM-dd")).toStdString(); }

int32_t day_of(int64_t taken_ms) { return int32_t(taken_ms / 86'400'000); }

FilterResult filter_indices(const std::vector<PhotoRef>& all, const PhotoFilter& filter,
                            const std::function<PhotoState(const PhotoRef&)>& state_of, const std::optional<PhotoRef>& keep,
                            const SmartRules* base, int32_t today) {
    FilterResult r;
    r.total = all.size();
    r.active = filter.active();
    const PreparedFilter pf = r.active ? prepare(filter) : PreparedFilter{};
    const std::vector<PreparedRule> pb = base ? prepare(*base) : std::vector<PreparedRule>{};
    const std::wstring keep_path = keep ? member_path(*keep).native() : std::wstring();
    bool kept = false;
    for (size_t i = 0; i < all.size(); ++i) {
        const PhotoState s = state_of(all[i]);
        if (s.known) ++r.known;
        const bool member = !base || rules_hit(*base, pb, s, today);
        if (member) ++r.members;
        if (member && (!r.active || state_matches(filter, pf, s))) {
            r.indices.push_back(i);
            ++r.matched;
        } else if (keep && !kept && member_path(all[i]).native() == keep_path) {
            r.indices.push_back(i);
            kept = true;
        }
    }
    return r;
}

std::vector<std::wstring> filtered_count_pieces(const FilterResult& r, const PhotoFilter& filter) {
    if (!r.active) return {say(r.members == 1 ? Str::StripPhoto : Str::StripPhotos, count_text(r.members))};
    std::vector<std::wstring> v = {say(r.members == 1 ? Str::StripHeadFilteredOne : Str::StripHeadFiltered, count_text(r.matched), count_text(r.members)),
                                   say(Str::StripFilter, filter.describe())};
    if (r.reading()) {
        const std::wstring_view t = tr(Str::StripReading);
        v.push_back(QString::fromWCharArray(t.data(), qsizetype(t.size()))
                        .arg(QString::fromStdWString(count_text(r.known)), QString::fromStdWString(count_text(r.total)))
                        .toStdWString());
    }
    return v;
}

std::wstring filtered_count_text(const FilterResult& r, const PhotoFilter& filter) {
    std::wstring out;
    for (const std::wstring& piece : filtered_count_pieces(r, filter)) out += (out.empty() ? L"" : L" · ") + piece;
    return out;
}

CarriedSelection carry_selection(const std::vector<PhotoRef>& old_list, const std::vector<PhotoRef>& new_list,
                                 const std::vector<size_t>& selected, std::optional<size_t> anchor) {
    std::unordered_map<std::wstring, size_t> at;
    at.reserve(new_list.size());
    for (size_t i = 0; i < new_list.size(); ++i) at.emplace(member_path(new_list[i]).native(), i);
    const auto now = [&](size_t i) -> std::optional<size_t> {
        if (i >= old_list.size()) return std::nullopt;
        const auto it = at.find(member_path(old_list[i]).native());
        return it == at.end() ? std::nullopt : std::optional<size_t>(it->second);
    };
    CarriedSelection r;
    for (const size_t i : selected)
        if (const auto j = now(i)) r.indices.push_back(*j);
    std::ranges::sort(r.indices);
    if (anchor) r.anchor = now(*anchor);
    return r;
}

void FilterBook::set_lock(bool on, const std::string& key, const PhotoFilter& shown) {
    lock = on;
    if (!on && !key.empty()) remember(key, shown);
}

std::string collection_source_key(uint64_t id) { return "c:" + std::to_string(id); }

bool is_collection_source_key(const std::string& key) {
    return key.size() > 2 && key.starts_with("c:") && std::ranges::all_of(key.begin() + 2, key.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
}

PhotoFilter FilterBook::for_source(const std::string& key, const PhotoFilter& live) const {
    if (lock) return live;
    const auto it = by_source.find(key);
    return it == by_source.end() ? PhotoFilter{} : it->second;
}

void FilterBook::remember(const std::string& key, const PhotoFilter& f) {
    if (f.any()) by_source[key] = f;
    else by_source.erase(key);
}

FilterBook::Read FilterBook::parse(std::string_view text, FilterBook& out) {
    out = {};
    const Json j = Json::parse(shallow_json(text), nullptr, false);   // invalid: discarded, not an object
    const auto version = j.is_object() ? j.find("version") : j.end();
    if (!j.is_object() || version == j.end() || !version->is_number_integer() || *version < 1) return Read::Broken;
    if (const auto it = j.find("lock"); it != j.end() && it->is_boolean()) out.lock = it->get<bool>();
    if (const auto it = j.find("by_source"); it != j.end() && it->is_object())
        for (const auto& [key, value] : it->items())
            if (value.is_object())
                if (PhotoFilter f = filter_from(value); f.any()) out.by_source[key] = std::move(f);
    return *version > kFiltersVersion ? Read::Newer : Read::Ok;
}

std::string FilterBook::dump() const {
    Json sources = Json::object();
    bool searched = false;   // a text or keywords: only this OTARU's version 2 knows them (R4)
    for (const auto& [key, f] : by_source) {
        sources[key] = filter_json(f);
        searched = searched || !f.text.empty() || !f.keywords.empty();
    }
    return Json{{"version", searched ? kFiltersVersion : 1}, {"lock", lock}, {"by_source", std::move(sources)}}.dump();
}

}  // namespace otaru::app
