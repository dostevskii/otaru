// app_metadata_store (plan 25 task 1, P25-R1, R2): metadata.json, the MetadataStore and the value rules (normalize, keywords). Pure, no window.
// argv[1] is a scratch folder under the build folder: no catalog, preset file or photo folder of the user's is touched.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/metadata_store.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path g_dir;

fs::path fresh(const char* name) {
    const fs::path d = g_dir / name;
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d / "metadata.json";
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void spit(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary);
    out << text;
}

using Kw = std::vector<std::wstring>;
fs::path P(size_t i) { return fs::path(here(L"C:\\otaru-meta-test\\folder")) / (L"Photo_" + std::to_wstring(i) + L".ARW"); }
PhotoMetadata M(Kw k, const std::wstring& title = {}) {
    PhotoMetadata m;
    m.keywords = std::move(k);
    m.fields[size_t(MetaField::Title)] = title;
    return m;
}
using Changes = std::vector<std::pair<fs::path, PhotoMetadata>>;

void test_round_trip() {
    const fs::path f = fresh("round_trip");
    PhotoMetadata full;
    full.keywords = {L"Kyoto", L"Japan > Kyoto", L"\u30B5\u30AF\u30E9"};
    for (size_t i = 0; i < kMetaFieldCount; ++i) full.fields[i] = L"field " + std::to_wstring(i) + L" \uD55C\uAE00";
    {
        MetadataStore st(f);
        st.set(Changes{{P(1), full}, {P(2), M({L"only"})}, {P(3), PhotoMetadata{}}});
        CHECK(st.all().size() == 2 && st.get(P(1)) == full);
    }
    const MetadataStore back(f);
    CHECK(back.writable() && !back.read_error() && back.all().size() == 2);
    CHECK(back.get(P(1)) == full && back.get(P(2)) == M({L"only"}) && back.get(P(3)).empty() && back.get(P(99)).empty());
    CHECK(back.get(here(L"c:/otaru-meta-test/folder/Photo_1.ARW")) == full);   // another spelling: drive letter case and /
    const json j = json::parse(slurp(f));
    CHECK(j.at("version") == 1 && j.at("photos").size() == 2);
    const json& one = j.at("photos").at(here("C:\\otaru-meta-test\\folder\\Photo_2.ARW"));
    CHECK(one == json{{"k", json::array({"only"})}});   // no empty field, no empty photo
    CHECK(metadata_json(PhotoMetadata{}) == "{}");
    CHECK(metadata_from_json(metadata_json(full)) == std::optional<PhotoMetadata>(full));
    CHECK(!metadata_from_json("[1]") && !metadata_from_json("not json") && !metadata_from_json("{\"k\":\"x\"}") &&
          !metadata_from_json("{\"title\":3}") && !metadata_from_json("{\"k\":[1]}"));
    CHECK(metadata_from_json("{}")->empty() && metadata_from_json("{\"title\":\" a\\tb \"}")->fields[0] == L"a b");
    CHECK(std::string(meta_field_key(MetaField::Title)) == "title" && std::string(meta_field_key(MetaField::Country)) == "country");
}

void test_keyword_rules() {
    const Kw want = {L"kyoto", L"Japan > Kyoto", L"Temple"};
    CHECK(parse_keywords(L" kyoto , Kyoto,, Japan >  Kyoto ,a>,Temple*") == want);
    CHECK(normalize_keyword(std::wstring(100, L'x')).size() == 100 && normalize_keyword(std::wstring(101, L'x')).empty());
    CHECK(parse_keywords(std::wstring(101, L'x')).empty());
    CHECK(normalize_keyword(L"a\tb\n") == L"a b" && normalize_keyword(L"a,b") == L"a b" && normalize_keyword(L"*").empty() &&
          normalize_keyword(L" > a").empty() && normalize_keyword(L"a > > b").empty());
    Kw many;
    for (int i = 0; i < 600; ++i) many.push_back(L"k" + std::to_wstring(i));
    const Kw added = add_keywords({}, many);
    CHECK(added.size() == 500 && added[0] == L"k0" && added[499] == L"k499");   // the 501st is not put in
    CHECK(add_keywords(added, {L"K0", L"new"}) == added);   // full: no more
    CHECK(add_keywords({L"Kyoto"}, {L" kyoto ", L"Osaka"}) == (Kw{L"Kyoto", L"Osaka"}));
    CHECK(remove_keywords({L"Kyoto"}, {L"KYOTO"}).empty());
    CHECK(remove_keywords({L"Kyoto", L"Osaka"}, {L" osaka*"}) == (Kw{L"Kyoto"}));
    CHECK(same_keyword(L"Kyoto", L"KYOTO") && !same_keyword(L"Kyoto", L"Kyoto2") && same_keyword(L"\u00C9cole", L"\u00E9COLE"));
    const PhotoMetadata n = normalize(M({L"kyoto", L" Kyoto ", L"Osaka"}));
    CHECK(n.keywords == (Kw{L"kyoto", L"Osaka"}));   // the same one once, the first spelling
}

void test_fields_rules() {
    PhotoMetadata m;
    m.fields[size_t(MetaField::Title)] = L"  a\r\nb\tc  ";
    m.fields[size_t(MetaField::City)] = std::wstring(257, L'c');
    m.fields[size_t(MetaField::Caption)] = std::wstring(2001, L'p');
    m.fields[size_t(MetaField::Country)] = std::wstring(256, L'k');
    const PhotoMetadata n = normalize(m);
    CHECK(n.fields[size_t(MetaField::Title)] == L"a  b c");
    CHECK(n.fields[size_t(MetaField::City)].size() == 256 && n.fields[size_t(MetaField::Caption)].size() == 2000 &&
          n.fields[size_t(MetaField::Country)].size() == 256);
    PhotoMetadata sp;   // a cut never ends in a space or inside a surrogate pair
    sp.fields[size_t(MetaField::Title)] = std::wstring(255, L'a') + L"\U0001F600";
#ifdef _WIN32   // UTF-16's pairs; a Mac's wchar_t holds the whole letter
    CHECK(normalize(sp).fields[0] == std::wstring(255, L'a'));
#endif
    PhotoMetadata ws;
    ws.fields[size_t(MetaField::Title)] = std::wstring(255, L'a') + L"  b";
    CHECK(normalize(ws).fields[0] == std::wstring(255, L'a'));
    CHECK(normalize(normalize(m)) == n);   // idempotent
    MetadataStore mem{fs::path()};         // memory only: the same rules, no file
    mem.set(Changes{{P(1), m}});
    CHECK(mem.get(P(1)) == n && mem.writable());
}

void test_missing_file() {
    const fs::path f = fresh("missing");
    MetadataStore st(f);
    CHECK(st.all().empty() && st.writable() && !st.read_error() && !fs::exists(f));   // opening writes nothing
    st.set(Changes{});
    st.set(Changes{{P(1), PhotoMetadata{}}});
    CHECK(!fs::exists(f));   // nothing changed: nothing written
    st.set(Changes{{P(1), M({L"a"})}});
    CHECK(fs::exists(f));
}

void test_broken_read_only() {
    const char* bad[] = {"this is not json", "{\"version\":1,\"photos\":[]}", "{\"version\":1,\"photos\":{\"C:\\\\a\\\\1.ARW\":{\"k\":\"x\"}}}",
                         "[1,2]", "{\"version\":1}", "{\"version\":1,\"photos\":{\"C:\\\\a\\\\1.ARW\":{\"title\":3}}}", ""};
    int n = 0;
    for (const char* text : bad) {
        const fs::path f = fresh("broken");
        spit(f, text);
        MetadataStore st(f);
        CHECK(st.read_error() && !st.writable() && st.all().empty());
        bool threw = false;
        try {
            st.set(Changes{{P(1), M({L"a"})}});
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && slurp(f) == text && st.all().empty());   // the person's text is never overwritten
        ++n;
    }
    CHECK(n == 7);
}

void test_newer_version() {
    const fs::path f = fresh("newer");
    const std::string text = here("{\"version\":2,\"photos\":{\"C:\\\\a\\\\1.ARW\":{\"k\":[\"Kyoto\"],\"title\":\"T\",\"future\":1}}}");
    spit(f, text);
    MetadataStore st(f);
    CHECK(!st.writable() && !st.read_error() && st.get(here(L"C:\\a\\1.ARW")) == M({L"Kyoto"}, L"T"));
    bool threw = false;
    try {
        st.set(Changes{{P(1), M({L"a"})}});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw && slurp(f) == text);
}

// task 2 fix 1: a "version" that is not an integer, or is above 1 (also past long long), is read only; a non-integer one is also a read error
void test_version_values() {
    struct Case {
        const char* version;
        bool read_error;
    };
    const Case cases[] = {{"2.0", true},   {"\"2\"", true},   {"18446744073709551615", false}, {"9223372036854775808", false},
                          {"2", false},    {"true", true},    {"null", true},                   {"1.0", true}};
    for (const Case& c : cases) {
        const fs::path f = fresh("version_values");
        const std::string text = here(std::string("{\"version\":") + c.version + ",\"photos\":{\"C:\\\\a\\\\1.ARW\":{\"k\":[\"Kyoto\"]}}}");
        spit(f, text);
        MetadataStore st(f);
        CHECK(!st.writable() && st.read_error() == c.read_error && st.get(here(L"C:\\a\\1.ARW")) == M({L"Kyoto"}));   // the values are still read
        bool threw = false;
        try {
            st.set(Changes{{P(1), M({L"a"})}});
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && slurp(f) == text);
    }
    for (const char* ok : {"1", "0", "-3"}) {   // an integer up to 1 stays writable (Task 1)
        const fs::path f = fresh("version_ok");
        spit(f, std::string("{\"version\":") + ok + ",\"photos\":{}}");
        const MetadataStore st(f);
        CHECK(st.writable() && !st.read_error());
    }
}

// task 2 fix 2: U+3000 and U+00A0 are spaces for the trim, in fields and in keyword parts
void test_wide_spaces() {
    CHECK(normalize_keyword(L"\u3000\u4EAC\u90FD\u00A0") == L"\u4EAC\u90FD");
    CHECK(normalize_keyword(L"\u3000Japan\u00A0>\u3000Kyoto\u3000") == L"Japan > Kyoto");
    CHECK(same_keyword(normalize_keyword(L"\u3000\u4EAC\u90FD\u00A0"), L"\u4EAC\u90FD"));
    CHECK(parse_keywords(L"\u3000\u4EAC\u90FD\u00A0, \u4EAC\u90FD") == (Kw{L"\u4EAC\u90FD"}));
    PhotoMetadata m;
    m.fields[size_t(MetaField::Title)] = L"\u3000a\u00A0";
    CHECK(normalize(m).fields[0] == L"a");
    PhotoMetadata cut;   // a cut that ends in a wide space is trimmed too
    cut.fields[size_t(MetaField::Title)] = std::wstring(255, L'a') + L"\u3000b";
    CHECK(normalize(cut).fields[0] == std::wstring(255, L'a'));
}

MetadataStore mem_store(const std::vector<std::pair<size_t, Kw>>& photos) {
    MetadataStore st{fs::path()};
    Changes c;
    for (const auto& [i, k] : photos) c.push_back({P(i), M(k)});
    st.set(c);
    return st;
}
std::vector<fs::path> files(std::initializer_list<size_t> ids) {
    std::vector<fs::path> v;
    for (const size_t i : ids) v.push_back(P(i));
    return v;
}

void test_rows_tree() {
    const MetadataStore st = mem_store({{1, {L"Japan > Kyoto"}}, {2, {L"Kyoto"}}, {3, {L"Japan > Tokyo"}}, {9, {L"Elsewhere"}}});
    const auto rows = keyword_rows(st, files({1, 2, 3}), {});   // photo 9 is not in the catalog: not counted
    CHECK(rows.size() == 4);
    if (rows.size() != 4) return;
    CHECK(rows[0].keyword.empty() && rows[0].label == L"Japan" && rows[0].depth == 0 && rows[0].count == 0 && rows[0].check == KeywordRow::Check::None);
    CHECK(rows[1].keyword == L"Japan > Kyoto" && rows[1].label == L"Kyoto" && rows[1].depth == 1 && rows[1].count == 1);
    CHECK(rows[2].keyword == L"Japan > Tokyo" && rows[2].label == L"Tokyo" && rows[2].depth == 1 && rows[2].count == 1);
    CHECK(rows[3].keyword == L"Kyoto" && rows[3].label == L"Kyoto" && rows[3].depth == 0 && rows[3].count == 1);
    CHECK(keyword_rows(st, {}, {}).empty());
    // a parent that is a keyword too has its own count
    const MetadataStore st2 = mem_store({{1, {L"Japan", L"Japan > Kyoto"}}, {2, {L"Japan > Kyoto"}}});
    const auto r2 = keyword_rows(st2, files({1, 2}), {});
    CHECK(r2.size() == 2 && r2[0].keyword == L"Japan" && r2[0].count == 1 && r2[1].count == 2 && r2[1].depth == 1);
    // a photo and its copy are one file: the same path listed twice counts once
    const auto r3 = keyword_rows(st2, files({1, 1, 2}), {});
    CHECK(r3.size() == 2 && r3[0].count == 1 && r3[1].count == 2);
}

void test_rows_sibling_order() {   // a child never lands after a sibling whose name starts with the parent's ("Kyoto 2026" sorts above ">" in the full text)
    const MetadataStore st = mem_store({{1, {L"Kyoto"}}, {2, {L"Kyoto 2026"}}, {3, {L"Kyoto > Temples"}}, {4, {L"kyoto(x)"}}});
    const auto rows = keyword_rows(st, files({1, 2, 3, 4}), {});
    CHECK(rows.size() == 4);
    if (rows.size() != 4) return;
    CHECK(rows[0].label == L"Kyoto" && rows[0].depth == 0 && rows[0].keyword == L"Kyoto");
    CHECK(rows[1].label == L"Temples" && rows[1].depth == 1);
    CHECK(rows[2].label == L"Kyoto 2026" && rows[2].depth == 0);
    CHECK(rows[3].label == L"kyoto(x)" && rows[3].depth == 0);
}

void test_rows_case() {
    const MetadataStore st = mem_store({{1, {L"kyoto"}}, {2, {L"Kyoto"}}});
    const auto rows = keyword_rows(st, files({1, 2}), {});
    CHECK(rows.size() == 1 && rows[0].count == 2 && rows[0].keyword == L"kyoto");   // the first spelling seen
}

void test_rows_check() {
    const MetadataStore st = mem_store({{1, {L"A", L"B"}}, {2, {L"A"}}, {3, {}}});
    const std::vector<PhotoMetadata> two = {st.get(P(1)), st.get(P(2))};
    const auto rows = keyword_rows(st, files({1, 2, 3}), two);
    CHECK(rows.size() == 2 && rows[0].keyword == L"A" && rows[0].check == KeywordRow::Check::All);
    CHECK(rows[1].keyword == L"B" && rows[1].check == KeywordRow::Check::Some);
    const auto none = keyword_rows(st, files({1, 2}), {st.get(P(3))});
    CHECK(none[0].check == KeywordRow::Check::None && none[1].check == KeywordRow::Check::None);
    const auto upper = keyword_rows(st, files({1}), {M({L"a"})});   // the check is case blind too
    CHECK(upper[0].check == KeywordRow::Check::All);
}

void test_view_and_diff() {
    const PhotoMetadata a = M({L"A", L"B"}, L"same"), b = M({L"A"}, L"same");
    const MetadataView v = metadata_view({a, b});
    CHECK(v.targets == 2 && v.keywords == (Kw{L"A", L"B"}) && v.on_all == (std::vector<bool>{true, false}));
    CHECK(v.keyword_text() == L"A, B*");
    CHECK(v.fields[size_t(MetaField::Title)] == std::optional<std::wstring>(L"same"));
    const MetadataView diff = metadata_view({M({}, L"x"), M({}, L"y")});
    CHECK(!diff.fields[size_t(MetaField::Title)].has_value() && diff.fields[size_t(MetaField::City)] == std::optional<std::wstring>(L""));
    CHECK(metadata_view({}).targets == 0 && metadata_view({}).keyword_text().empty());
    CHECK(metadata_view({a}).keyword_text() == L"A, B");

    const auto d = [&](const wchar_t* text) { return keyword_diff(v, text); };
    CHECK(d(L"A, B*, C").add == Kw{L"C"} && d(L"A, B*, C").remove.empty());
    CHECK(d(L"B*").add.empty() && d(L"B*").remove == Kw{L"A"});
    CHECK(d(L"A, B").add == Kw{L"B"} && d(L"A, B").remove.empty());
    CHECK(d(L"A, B*").add.empty() && d(L"A, B*").remove.empty());   // the shown text: nothing
    CHECK(d(L"a,  b*").add.empty() && d(L"a,  b*").remove.empty());   // case and spaces do not matter
    CHECK(d(L"").remove == (Kw{L"A", L"B"}) && d(L"").add.empty());
    CHECK(d(L"A, kyoto > x, Kyoto > X").add == Kw{L"kyoto > x"});   // a new one once
    CHECK(d(L"A*, B*").add.empty() && d(L"A*, B*").remove.empty());   // a star on one all have changes nothing
    const MetadataView one = metadata_view({M({L"A"}), M({L"A"})});
    CHECK(keyword_diff(one, L"A, C*").add == Kw{L"C"} && keyword_diff(one, L"A, C*").remove.empty());   // a new keyword typed with a "*": added, without it
}

// final review M1: a window keeps keyword_tree and recomputes only keyword_checks per selection; the pair is keyword_rows, after every store edit
bool same_rows(const std::vector<KeywordRow>& a, const std::vector<KeywordRow>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].keyword != b[i].keyword || a[i].label != b[i].label || a[i].depth != b[i].depth || a[i].count != b[i].count || a[i].check != b[i].check) return false;
    return true;
}

void test_rows_cached() {
    MetadataStore st = mem_store({{1, {L"Japan > Kyoto", L"Temple"}}, {2, {L"Temple"}}, {3, {}}});
    const auto f = files({1, 2, 3});
    std::vector<KeywordRow> tree = keyword_tree(st, f);
    for (const std::vector<PhotoMetadata>& sel : {std::vector<PhotoMetadata>{}, std::vector<PhotoMetadata>{st.get(P(1))}, std::vector<PhotoMetadata>{st.get(P(1)), st.get(P(2))}}) {
        std::vector<KeywordRow> cached = tree;
        keyword_checks(cached, sel);
        CHECK(same_rows(cached, keyword_rows(st, f, sel)));
        keyword_checks(cached, {});   // the checks can be taken off the same rows again
        CHECK(keyword_rows(st, f, {})[0].check == KeywordRow::Check::None && cached[0].check == KeywordRow::Check::None);
    }
    st.set(Changes{{P(3), M({L"Night", L"Temple"})}, {P(1), M({L"Temple"})}});   // a store edit: the tree is made again, and it equals the one-call rows
    tree = keyword_tree(st, f);
    const std::vector<PhotoMetadata> sel = {st.get(P(1)), st.get(P(3))};
    std::vector<KeywordRow> cached = tree;
    keyword_checks(cached, sel);
    CHECK(same_rows(cached, keyword_rows(st, f, sel)));
    CHECK(cached.size() == 2 && cached[0].keyword == L"Night" && cached[0].count == 1 && cached[0].check == KeywordRow::Check::Some);
    CHECK(cached[1].keyword == L"Temple" && cached[1].count == 3 && cached[1].check == KeywordRow::Check::All);
}

void test_rows_perf() {   // a selection change on a catalog of 3708 photos with 5 keywords each: the checks only, against the tree
    MetadataStore st{fs::path()};
    Changes all;
    std::vector<fs::path> f;
    for (size_t i = 0; i < 3708; ++i) {
        all.push_back({P(i), M({L"Japan > Kyoto", L"Temple", L"Night", L"Street", L"Film " + std::to_wstring(i % 40)})});
        f.push_back(P(i));
    }
    st.set(all);
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<KeywordRow> tree = keyword_tree(st, f);
    const auto t1 = std::chrono::steady_clock::now();
    std::vector<KeywordRow> rows = tree;
    keyword_checks(rows, {st.get(P(5))});
    const auto t2 = std::chrono::steady_clock::now();
    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::cout << "perf: selection change on 3708 photos: tree (before: every change) " << ms(t0, t1) << " ms, checks for one photo (now) " << ms(t1, t2) << " ms\n";
    CHECK(same_rows(rows, keyword_rows(st, f, {st.get(P(5))})));
}

void test_write_fail_rolls_back() {
    const fs::path f = fresh("fail");
    MetadataStore st(f);
    st.set(Changes{{P(1), M({L"before"}, L"T")}});
    std::error_code ec;
    fs::remove(f, ec);
    fs::create_directory(f);   // a folder takes the file's place: QSaveFile cannot rename over it
    bool threw = false;
    try {
        st.set(Changes{{P(1), M({L"after"})}, {P(2), M({L"new"})}});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw && st.get(P(1)) == M({L"before"}, L"T") && st.get(P(2)).empty() && st.all().size() == 1);
}

void test_perf() {
    const fs::path f = fresh("perf");
    MetadataStore st(f);
    Changes all;
    for (size_t i = 0; i < 3708; ++i) all.push_back({P(i), M({L"Japan > Kyoto", L"Temple", L"Night", L"Street", L"Film"}, L"Title " + std::to_wstring(i))});
    const auto t0 = std::chrono::steady_clock::now();
    st.set(all);
    const auto t1 = std::chrono::steady_clock::now();
    st.set(Changes{{P(5), M({L"Japan > Kyoto", L"Other"}, L"One")}});
    const auto t2 = std::chrono::steady_clock::now();
    const MetadataStore back(f);
    const auto t3 = std::chrono::steady_clock::now();
    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::cout << "perf: 3708 photos set at once " << ms(t0, t1) << " ms, one photo set " << ms(t1, t2) << " ms, open " << ms(t2, t3)
              << " ms, file " << fs::file_size(f) << " bytes\n";
    CHECK(back.all().size() == 3708 && back.get(P(5)).fields[0] == L"One");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_app_metadata_store <scratch folder under the build folder>\n";
        return 2;
    }
    g_dir = fs::absolute(argv[1]);
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    fs::create_directories(g_dir);
    test_round_trip();
    test_keyword_rules();
    test_fields_rules();
    test_missing_file();
    test_broken_read_only();
    test_newer_version();
    test_version_values();
    test_wide_spaces();
    test_rows_tree();
    test_rows_sibling_order();
    test_rows_case();
    test_rows_check();
    test_view_and_diff();
    test_rows_cached();
    test_rows_perf();
    test_write_fail_rolls_back();
    test_perf();
    return check_result();
}
