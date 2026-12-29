#include "convert/smart.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>

#include "app/strings.hpp"

namespace otaru::convert {

using app::RuleField;
using app::RuleOp;
using app::Str;

namespace {

constexpr size_t kMaxText = 1024 * 1024;
constexpr int kMaxDepth = 16;

struct Table;
struct Value {
    enum class Kind { Number, Text, Other, Table } kind = Kind::Other;   // Other: true, false, nil
    double number = 0;
    std::string text;
    std::shared_ptr<Table> table;
};
struct Table {
    std::map<std::string, Value> named;
    std::vector<Value> items;
};

// `name = { ... }`: tables of numbers, strings, true / false / nil and tables, by name or in order. Anything else (a call, an operator, a comment, a
// long string, a [key]) ends the reading: nullptr.
class Parser {
public:
    explicit Parser(std::string_view text) : s_(text) {}

    std::shared_ptr<Table> read() {
        if (s_.size() > kMaxText || word().empty() || !take('=') || !take('{')) return nullptr;
        std::shared_ptr<Table> top = table(1);
        skip();
        return at_ == s_.size() ? top : nullptr;
    }

private:
    void skip() {
        while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\r' || s_[at_] == '\n')) ++at_;
    }
    bool take(char c) {
        skip();
        if (at_ >= s_.size() || s_[at_] != c) return false;
        ++at_;
        return true;
    }
    static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
    static bool digit(char c) { return c >= '0' && c <= '9'; }
    std::string word() {
        skip();
        const size_t from = at_;
        if (at_ < s_.size() && letter(s_[at_]))
            while (at_ < s_.size() && (letter(s_[at_]) || digit(s_[at_]))) ++at_;
        return std::string(s_.substr(from, at_ - from));
    }
    // the reader is past the '{'
    std::shared_ptr<Table> table(int depth) {
        if (depth > kMaxDepth) return nullptr;
        auto t = std::make_shared<Table>();
        while (!take('}')) {
            const size_t from = at_;
            std::string name = word();
            if (name.empty() || !take('=')) {   // an item, not a name
                name.clear();
                at_ = from;
            }
            std::optional<Value> v = value(depth);
            if (!v) return nullptr;
            if (name.empty()) t->items.push_back(std::move(*v));
            else if (!t->named.emplace(std::move(name), std::move(*v)).second) return nullptr;   // the same name twice
            if (!take(',') && !take(';')) return take('}') ? t : nullptr;
        }
        return t;
    }
    std::optional<Value> value(int depth) {
        Value v;
        skip();
        if (at_ >= s_.size()) return std::nullopt;
        const char c = s_[at_];
        if (c == '{') {
            ++at_;
            v.kind = Value::Kind::Table;
            v.table = table(depth + 1);
            if (!v.table) return std::nullopt;
        } else if (c == '"' || c == '\'') {
            v.kind = Value::Kind::Text;
            for (++at_; at_ < s_.size() && s_[at_] != c; ++at_) {
                if (s_[at_] == '\n') return std::nullopt;
                if (s_[at_] == '\\' && ++at_ >= s_.size()) return std::nullopt;   // the character itself: only for names and comparisons
                v.text += s_[at_];
            }
            if (at_ >= s_.size()) return std::nullopt;
            ++at_;
        } else if (digit(c) || c == '-') {
            const size_t from = at_++;
            while (at_ < s_.size() && (digit(s_[at_]) || s_[at_] == '.')) ++at_;
            const std::string n(s_.substr(from, at_ - from));
            char* end = nullptr;
            v.kind = Value::Kind::Number;
            v.number = std::strtod(n.c_str(), &end);   // the C locale's '.': the app never sets another for numbers
            if (end != n.c_str() + n.size()) return std::nullopt;
        } else if (const std::string w = word(); w != "true" && w != "false" && w != "nil") {
            return std::nullopt;
        }
        return v;
    }

    std::string_view s_;
    size_t at_ = 0;
};

SmartOutcome skip(std::wstring why) { return {std::nullopt, std::move(why), false}; }
SmartOutcome skip(Str why) { return skip(std::wstring(app::tr(why))); }
std::wstring shown(const std::string& s) { return app::widen(s.substr(0, 60)); }

// A whole number from low to high, else nullopt
std::optional<int> whole(const Value* v, int low, int high) {
    if (!v || v->kind != Value::Kind::Number || v->number != std::floor(v->number) || v->number < low || v->number > high) return std::nullopt;
    return int(v->number);
}

}  // namespace

SmartOutcome smart_from_lua(std::string_view content) {
    const std::shared_ptr<Table> top = Parser(content).read();
    if (!top) return skip(Str::SmartWhyUnreadable);
    const auto combine = top->named.find("combine");
    if (combine == top->named.end() || combine->second.text != "intersect")   // the only one seen
        return skip(L"combine " + (combine == top->named.end() ? std::wstring(L"?") : shown(combine->second.text)));
    for (const auto& [name, value] : top->named)
        if (name != "combine") return skip(shown(name));
    if (top->items.empty()) return skip(Str::SmartWhyNoRule);
    if (top->items.size() > app::kMaxRules) return skip(Str::SmartWhyTooMany);

    app::SmartRules rules;
    SmartOutcome out;
    for (const Value& item : top->items) {
        if (item.kind != Value::Kind::Table) return skip(Str::SmartWhyUnreadable);
        const Table& t = *item.table;
        if (t.named.contains("combine") || !t.items.empty()) return skip(Str::SmartWhyNested);
        const auto field = [&](const char* name) -> const Value* {
            const auto at = t.named.find(name);
            return at == t.named.end() ? nullptr : &at->second;
        };
        const auto text = [&](const char* name) { return field(name) ? field(name)->text : std::string(); };
        const std::string criteria = text("criteria"), operation = text("operation"), units = text("value_units");
        const std::wstring condition = shown(criteria) + L" " + shown(operation);
        for (const auto& [name, value] : t.named)   // a key that is not understood may narrow the rule
            if (name != "criteria" && name != "operation" && name != "value" && !(name == "value_units" && criteria == "captureTime"))
                return skip(condition + L" (" + shown(name) + L")");
        const Value* value = field("value");
        app::SmartRule r;
        if (criteria == "rating" && operation == ">=") {
            const auto n = whole(value, 0, 5);
            if (!n) return skip(condition);
            r = {RuleField::Rating, RuleOp::AtLeast, L"", *n};
        } else if (criteria == "labelColor" && operation == "==" && whole(value, 1, 1)) {   // 1 is red; the other numbers were not seen
            r = {RuleField::Label, RuleOp::Is, L"", int(app::Label::Red)};
        } else if (criteria == "captureTime" && operation == "inLast" && units == "days") {
            const auto n = whole(value, 1, 36500);
            if (!n) return skip(condition);
            r = {RuleField::CaptureDate, RuleOp::InLastDays, L"", *n};
        } else if (criteria == "captureTime" && operation == "inLast" && units == "months") {
            const auto n = whole(value, 1, 36500 / 30);
            if (!n) return skip(condition);
            r = {RuleField::CaptureDate, RuleOp::InLastDays, L"", *n * 30};
            std::wstring why(app::tr(Str::SmartWhyMonths));
            why.replace(why.find(L"%1"), 2, std::to_wstring(*n));
            why.replace(why.find(L"%2"), 2, std::to_wstring(*n * 30));
            out.why += (out.why.empty() ? L"" : L", ") + why;
            out.approximate = true;
        } else if (criteria == "keywords" && operation == "empty" && (!value || (value->kind == Value::Kind::Text && value->text.empty()))) {
            r = {RuleField::Keyword, RuleOp::IsEmpty};
        } else {
            return skip(condition);
        }
        rules.rules.push_back(std::move(r));
    }
    out.rules = std::move(rules);
    return out;
}

}  // namespace otaru::convert
