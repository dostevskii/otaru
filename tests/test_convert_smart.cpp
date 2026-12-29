// convert_smart (plan 32 task 4, R11): Lightroom smart collection texts into OTARU's rules. No files, no window.
#include <string>
#include <vector>

#include "app/strings.hpp"
#include "convert/smart.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using namespace otaru::convert;

namespace {

std::string table(const std::string& rules, const std::string& combine = "intersect") {
    return "s = {\n" + rules + "\n\tcombine = \"" + combine + "\",\n}\n";
}
const std::string kRating = R"({ criteria = "rating", operation = ">=", value = 5, },)";
const std::string kRed = R"({ criteria = "labelColor", operation = "==", value = 1, },)";
const std::string kDays = R"({ criteria = "captureTime", operation = "inLast", value = 2, value_units = "days", },)";
const std::string kNoKeywords = R"({ criteria = "keywords", operation = "empty", value = "", },)";

bool skipped(const std::string& text, const wchar_t* why = nullptr) {
    const SmartOutcome o = smart_from_lua(text);
    if (o.rules || o.why.empty() || o.approximate) return false;
    return !why || o.why.find(why) != std::wstring::npos;
}

void known_rules() {
    const std::vector<std::pair<std::string, SmartRule>> known{
        {kRating, {RuleField::Rating, RuleOp::AtLeast, L"", 5}},
        {kRed, {RuleField::Label, RuleOp::Is, L"", int(Label::Red)}},
        {kDays, {RuleField::CaptureDate, RuleOp::InLastDays, L"", 2}},
        {kNoKeywords, {RuleField::Keyword, RuleOp::IsEmpty}}};
    std::string all;
    std::vector<SmartRule> expected;
    for (const auto& [text, rule] : known) {
        const SmartOutcome o = smart_from_lua(table(text));
        CHECK(o.rules && o.rules->rules == std::vector<SmartRule>{rule} && !o.rules->any && !o.approximate && o.why.empty());
        CHECK(rule_valid(rule));
        all += text;
        expected.push_back(rule);
    }
    const SmartOutcome o = smart_from_lua(table(all));
    CHECK(o.rules && o.rules->rules == expected);
    CHECK(o.rules && smart_rules_from_json(smart_rules_json(*o.rules)) == *o.rules);   // what the store writes reads back
}

void one_unknown_skips_all() {
    CHECK(skipped(table(kRating + kRed + R"({ criteria = "fileFormat", operation = "==", value = "VIDEO", },)"), L"fileFormat"));
    CHECK(skipped(table(R"({ criteria = "rating", operation = "<=", value = 2, },)"), L"rating <="));
    CHECK(skipped(table(R"({ criteria = "labelColor", operation = "==", value = 2, },)"), L"labelColor"));
    CHECK(skipped(table(R"({ criteria = "rating", operation = ">=", value = 6, },)"), L"rating"));
    CHECK(skipped(table(R"({ criteria = "rating", operation = ">=", value = 2.5, },)"), L"rating"));
    CHECK(skipped(table(R"({ criteria = "rating", operation = ">=", value = 2, value2 = 4, },)"), L"rating"));
    CHECK(skipped(table(R"({ criteria = "keywords", operation = "words", value = "sea", },)"), L"keywords words"));
    CHECK(skipped(table(R"({ criteria = "captureTime", operation = "inLast", value = 1, value_units = "years", },)"), L"captureTime"));
    CHECK(skipped(table(R"({ criteria = "captureTime", operation = "inLast", value = 0, value_units = "days", },)"), L"captureTime"));
    CHECK(skipped(table("")));   // no rule
    CHECK(skipped("s = { " + kRating + " }"));   // no combine
    CHECK(skipped("s = { " + kRating + " combine = \"intersect\", other = 1, }", L"other"));
}

void nested_skipped() {
    const std::string nested = "{ " + kRating + " combine = \"union\", },";
    CHECK(skipped(table(kRed + nested)));
    CHECK(smart_from_lua(table(kRed + nested)).why == std::wstring(tr(Str::SmartWhyNested)));
}

void over_20_skipped() {
    std::string rules;
    for (int i = 0; i < 20; ++i) rules += kRating;
    CHECK(smart_from_lua(table(rules)).rules.has_value());
    CHECK(smart_from_lua(table(rules + kRating)).why == std::wstring(tr(Str::SmartWhyTooMany)));
}

void months_approximate() {
    const auto months = [](int n) {
        return smart_from_lua(table(R"({ criteria = "captureTime", operation = "inLast", value = )" + std::to_string(n) + R"(, value_units = "months", },)"));
    };
    const SmartOutcome one = months(1);
    CHECK(one.rules && one.rules->rules == std::vector<SmartRule>{{RuleField::CaptureDate, RuleOp::InLastDays, L"", 30}});
    CHECK(one.approximate && one.why.find(L"30") != std::wstring::npos);
    CHECK(months(3).rules && months(3).rules->rules[0].number == 90);
    CHECK(!months(2000).rules);
}

void union_unknown() { CHECK(skipped(table(kRating, "union"), L"union")); }

void broken_lua() {
    const std::string deep = "s = " + std::string(17, '{') + std::string(17, '}');
    std::string huge = table(kRating);
    huge += std::string(1024 * 1024, ' ');
    for (const std::string& text : {std::string(), std::string("s = {"), std::string("s = { { criteria = \"rating\", }, "), deep, huge,
                                    std::string("s = { combine = os.execute(\"calc\"), }"), std::string("os.execute(\"calc\")"),
                                    table(kRating) + "os.execute(\"calc\")", std::string("s = { \"unterminated"), std::string("s = { [1] = 2 }"),
                                    std::string("s = 5"), std::string(100000, '{'), std::string("s = { criteria = \"a\", criteria = \"b\" }"),
                                    std::string("\x00\xff\xfe", 3)})
        CHECK(skipped(text));
}

}  // namespace

int main() {
    for (auto* test : {known_rules, one_unknown_skips_all, nested_skipped, over_20_skipped, months_approximate, union_unknown, broken_lua}) test();
    return check_result();
}
