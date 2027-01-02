// app_collections (plan 14c task 3, P14c-R0, R5, R6, R7): collections.json, the CollectionStore, the membership groups (undo_collection_group,
// redo_collection_group) and the list steps (new, rename, delete: apply_collection_list_step) that undo and redo go through. Pure, no window.
// argv[1] is a scratch folder under the build folder: no catalog, preset file or photo folder of the user's is touched.
#include <QByteArray>
#include <QFile>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/collections.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/library_steps.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"
#include "tests/held.hpp"
#include "tests/os.hpp"

using namespace otaru;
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
    return d / "collections.json";
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void spit(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary);
    out << text;
}

template <class E, class F>
bool throws_as(F f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}

fs::path P(size_t i) { return fs::path(here(L"C:\\otaru-col-test\\folder")) / (L"Photo_" + std::to_wstring(i) + L".ARW"); }
PhotoRef R(size_t i) { return {P(i), 24'000'000 + i, 1'700'000'000'000 + int64_t(i)}; }
std::vector<fs::path> paths(std::initializer_list<size_t> v) {
    std::vector<fs::path> out;
    for (const size_t i : v) out.push_back(P(i));
    return out;
}
std::vector<PhotoRef> refs(std::initializer_list<size_t> v) {
    std::vector<PhotoRef> out;
    for (const size_t i : v) out.push_back(R(i));
    return out;
}

// a path whose write fails: a folder takes the file's place (QSaveFile cannot rename over it)
void make_unwritable(const fs::path& f) {
    std::error_code ec;
    fs::remove(f, ec);
    fs::create_directory(f);
}

// --- the file ---
void test_file() {
    const fs::path f = fresh("file");
    {
        CollectionStore st(f);
        CHECK(!fs::exists(f) && st.list().empty() && st.writable() && !st.read_error());   // opening writes nothing
        CHECK(st.create(L"Tokyo") == 1);
        const json j = json::parse(slurp(f));
        CHECK(j.at("version") == 1 && j.at("next_id") == 2 && j.at("collections").size() == 1);
        CHECK(j.at("collections")[0] == json({{"id", 1}, {"name", "Tokyo"}, {"photos", json::array()}}));
        CHECK(st.create(L"Kyoto") == 2);
        st.remove(2);
        CHECK(st.create(L"Osaka") == 3);   // ids are never reused
    }
    CollectionStore again(f);
    CHECK(again.list().size() == 2 && again.list()[0].id == 1 && again.list()[1].id == 3 && again.list()[1].name == L"Osaka");
    CHECK(again.next_id() == 4);
    again.remove(3);
    again.remove(1);
    CHECK(CollectionStore(f).create(L"X") == 4);   // next_id survives an empty list
    // a name with a Korean text and the member paths round-trip as UTF-8
    const fs::path k = fresh("file_korean");
    CollectionStore st(k);
    st.create(L"여행 사진", {fs::path(here(L"C:\\사진\\한글_1.ARW"))});
    const CollectionStore back(k);
    CHECK(back.list().size() == 1 && back.list()[0].name == L"여행 사진" && back.list()[0].photos.size() == 1 &&
          back.list()[0].photos[0] == fs::path(here(L"C:\\사진\\한글_1.ARW")));
}

void test_add_take() {
    CollectionStore st(fresh("add_take"));
    const uint64_t id = st.create(L"A");
    CHECK(st.add(id, paths({1, 2, 3})) == paths({1, 2, 3}));
    CHECK(st.add(id, paths({2, 4})) == paths({4}));   // 2 is a member
    CHECK(st.take(id, {P(1), P(99)}) == paths({1}));   // 99 is not
    CHECK(st.add(id, paths({5, 5, 6})) == paths({5, 6}));   // a path twice is once
    CHECK(st.find(id)->photos == paths({2, 3, 4, 5, 6}));   // insertion order
    CHECK(st.add(id, paths({2})).empty() && st.take(id, paths({77})).empty());
    CHECK(throws_as<std::out_of_range>([&] { st.add(99, paths({1})); }));
    CHECK(throws_as<std::out_of_range>([&] { st.take(99, paths({1})); }));
    CHECK(throws_as<std::out_of_range>([&] { st.rename(99, L"x"); }));
    CHECK(throws_as<std::out_of_range>([&] { st.remove(99); }));
    // nothing changed: nothing written
    const fs::path f = fresh("add_take_nowrite");
    CollectionStore s2(f);
    const uint64_t b = s2.create(L"B", {P(1)});
    fs::remove(f);
    CHECK(s2.add(b, paths({1})).empty() && !fs::exists(f));
    CHECK(s2.take(b, paths({9})).empty() && !fs::exists(f));
}

void test_photos_of() {
    CollectionStore st(fresh("photos_of"));
    const uint64_t id = st.create(L"A");
    st.add(id, paths({3, 1, 7}));   // order of the collection: 3, 1, 7
    const std::vector<PhotoRef> catalog = refs({1, 2, 3});
    CHECK(st.photos_of(id, catalog) == refs({1, 3}));   // the catalog's order drives; 7 is not in it
    CHECK(st.find(id)->photos == paths({3, 1, 7}));     // and stays a member
    CHECK(st.photos_of(99, catalog).empty());
}

// plan 16 task 1 (P16-R2): a member is the file (its path) or a virtual copy (member_path: "<path>|<n>"); photos_of tells them apart
void test_copy_member() {
    CollectionStore st(fresh("copy_member"));
    PhotoRef c3 = R(2), c4 = R(2);
    c3.copy = 3;
    c4.copy = 4;
    const std::vector<PhotoRef> catalog = {R(1), R(2), c3, R(3)};
    const uint64_t only_copy = st.create(L"Copy only");
    CHECK(st.add(only_copy, {member_path(c3)}) == std::vector<fs::path>{member_path(c3)});
    CHECK(st.photos_of(only_copy, catalog) == std::vector<PhotoRef>{c3});   // the copy only, not its original
    const uint64_t only_master = st.create(L"Master only");
    st.add(only_master, paths({2}));
    CHECK(st.photos_of(only_master, catalog) == std::vector<PhotoRef>{R(2)});   // an original pulls no copy in
    const uint64_t both = st.create(L"Both");
    st.add(both, {member_path(c4), P(2), member_path(c3)});   // c4 is not in the catalog: skipped, and it stays a member
    CHECK(st.photos_of(both, catalog) == (std::vector<PhotoRef>{R(2), c3}));
    CHECK(st.find(both)->photos.size() == 3);
    CHECK(st.take(both, {member_path(c3)}) == std::vector<fs::path>{member_path(c3)});   // the copy leaves, the original stays
    CHECK(st.photos_of(both, catalog) == std::vector<PhotoRef>{R(2)});
    CHECK(CollectionStore(fresh("copy_member")).list().empty());   // (fresh() made the folder anew: a different store)
}

void test_names() {
    CollectionStore st(fresh("names"));
    CHECK(st.create(L"  Tokyo  ") == 1 && st.list()[0].name == L"Tokyo");
    CHECK(st.create(L"tokyo") == 2 && st.list()[1].name == L"tokyo (2)");   // case ignored
    CHECK(st.create(L"Tokyo") == 3 && st.list()[2].name == L"Tokyo (3)");
    CHECK(throws_as<std::invalid_argument>([&] { st.create(L"   "); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.create(std::wstring(65, L'x')); }));
    CHECK(st.create(std::wstring(64, L'x')) == 4);
    st.rename(2, L"Kyoto");
    CHECK(st.find(2)->name == L"Kyoto");
    st.rename(2, L"TOKYO");   // to an existing one
    CHECK(st.find(2)->name == L"TOKYO (2)");
    st.rename(1, L"Tokyo");   // its own name does not count as taken
    CHECK(st.find(1)->name == L"Tokyo");
    CHECK(throws_as<std::invalid_argument>([&] { st.rename(1, L""); }) && st.find(1)->name == L"Tokyo");
}

// A collections.json that is there but cannot be opened (final review I1): none shown, read only, and no write can overwrite it.
void test_unreadable() {
    const fs::path f = fresh("unreadable");
    const std::string text = R"({"version":1,"next_id":2,"collections":[{"id":1,"name":"Mine","photos":["C:\\a\\1.ARW"]}]})";
    spit(f, text);
    {
        const Held held(f);
        CHECK(held.held());
        CollectionStore st(f);
        CHECK(st.list().empty() && st.read_error() && !st.writable());
        CHECK(throws_as<std::runtime_error>([&] { st.create(L"New"); }));
    }
    CHECK(slurp(f) == text);   // nothing was written over it
    CollectionStore later(f);
    CHECK(!later.read_error() && later.writable() && later.list().size() == 1 && later.list()[0].name == L"Mine");
}

void test_broken_newer() {
    const fs::path f = fresh("broken");
    spit(f, "garbage {");
    {
        CollectionStore st(f);
        CHECK(st.list().empty() && st.read_error() && st.writable());
        CHECK(slurp(f) == "garbage {");   // opened, untouched
        CHECK(st.create(L"A") == 1);      // the first write replaces it with a good file
    }
    CHECK(!CollectionStore(f).read_error() && CollectionStore(f).list().size() == 1);
    for (const char* text : {"[1,2]", R"({"version":1})", R"({"version":1,"collections":5})"}) {
        spit(f, text);
        const CollectionStore st(f);
        CHECK(st.list().empty() && st.read_error());
    }
    const std::string newer = R"({"version":3,"next_id":5,"collections":[{"id":4,"name":"New","photos":["C:\\a\\1.ARW"]}],"future":true})";
    spit(f, newer);
    {
        CollectionStore st(f);
        CHECK(!st.writable() && !st.read_error() && st.list().size() == 1 && st.list()[0].name == L"New");
        CHECK(throws_as<std::runtime_error>([&] { st.create(L"B"); }));
        CHECK(throws_as<std::runtime_error>([&] { st.rename(4, L"B"); }));
        CHECK(throws_as<std::runtime_error>([&] { st.remove(4); }));
        CHECK(throws_as<std::runtime_error>([&] { st.add(4, paths({1})); }));
        CHECK(throws_as<std::runtime_error>([&] { st.take(4, paths({1})); }));
        Collection c;
        c.id = 9;
        c.name = L"Z";
        CHECK(throws_as<std::runtime_error>([&] { st.restore(c, 0); }));
        CHECK(st.list().size() == 1);
    }
    CHECK(slurp(f) == newer);
    fs::remove(f);   // missing: no error
    CHECK(!CollectionStore(f).read_error() && CollectionStore(f).list().empty());
    // entries that cannot be used are left out, the rest lives; a next_id below the ids is raised
    spit(f, R"({"version":1,"next_id":1,"collections":[{"id":3,"name":"A","photos":[]},{"id":0,"name":"Z"},{"id":3,"name":"Dup","photos":[]},{"id":"x"},{"id":5,"name":"","photos":[]}]})");
    CollectionStore st(f);
    CHECK(st.list().size() == 1 && st.list()[0].id == 3 && st.next_id() == 4);
}

void test_paths() {
    CollectionStore st(fresh("paths"));
    const uint64_t id = st.create(L"A");
    CHECK(st.add(id, {fs::path(here(L"C:\\otaru-col-test\\folder\\Photo_1.ARW"))}).size() == 1);
    CHECK(st.add(id, {fs::path(here(L"c:/otaru-col-test/folder/Photo_1.ARW"))}).empty());      // the drive letter's case, forward slashes
    CHECK(st.add(id, {fs::path(here(L"C:\\otaru-col-test\\x\\..\\folder\\Photo_1.ARW"))}).empty());
    CHECK(st.take(id, {fs::path(here(L"c:/otaru-col-test/folder/Photo_1.ARW"))}).size() == 1 && st.find(id)->photos.empty());
}

void test_size() {
    const fs::path f = fresh("size");
    CollectionStore st(f);
    const uint64_t id = st.create(L"Big");
    std::vector<fs::path> many;
    for (size_t i = 0; i < 3708; ++i) many.push_back(fs::path(here(L"D:\\Photos\\2026\\Trip\\DSC")) / (std::to_wstring(100000 + i) + L".ARW"));
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(st.add(id, many).size() == 3708);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const auto bytes = fs::file_size(f);
    std::cout << "size: 3,708 paths, file " << bytes << " bytes, add " << ms << " ms\n";
    CHECK(bytes < 300 * 1024);
    CHECK(ms < 50);
    CHECK(CollectionStore(f).list()[0].photos.size() == 3708);
}

// --- the strong guarantee: a write that fails changes nothing, ids too ---
void test_write_failure() {
    const fs::path d = g_dir / "failure";
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    spit(d / "afile", "x");   // a file where the folder should be: the write cannot succeed
    {
        CollectionStore st(d / "afile" / "collections.json");
        CHECK(throws_as<std::runtime_error>([&] { st.create(L"A", paths({1})); }));
        CHECK(st.list().empty() && st.next_id() == 1);
    }
    const fs::path f = fresh("failure2");
    CollectionStore st(f);
    const uint64_t a = st.create(L"A", paths({1, 2}));
    const uint64_t b = st.create(L"B", paths({3}));
    const Collection snapshot_a = *st.find(a);
    const std::vector<Collection> before = st.list();
    const uint64_t next = st.next_id();
    make_unwritable(f);
    CHECK(throws_as<std::runtime_error>([&] { st.create(L"C", paths({4})); }));
    CHECK(st.list() == before && st.next_id() == next);
    CHECK(throws_as<std::runtime_error>([&] { st.rename(a, L"Z"); }));
    CHECK(st.list() == before);
    CHECK(throws_as<std::runtime_error>([&] { st.remove(b); }));
    CHECK(st.list() == before);
    Collection ghost = snapshot_a;
    ghost.id = 50;
    CHECK(throws_as<std::runtime_error>([&] { st.restore(ghost, 0); }));
    CHECK(st.list() == before && st.next_id() == next);   // restore of a high id did not raise next_id
    CHECK(throws_as<std::runtime_error>([&] { st.add(a, paths({7, 8})); }));
    CHECK(st.list() == before);
    CHECK(throws_as<std::runtime_error>([&] { st.take(a, paths({1})); }));
    CHECK(st.list() == before);
    // the failed create did not use an id: once the file can be written again the next one is `next`
    fs::remove(f);
    CHECK(st.create(L"C") == next);
}

// --- P14c-R0: the list steps ---
Collection make(CollectionStore& st, const wchar_t* name, std::initializer_list<size_t> members) {
    return *st.find(st.create(name, paths(members)));
}

void test_step_new() {
    for (const bool with_photos : {false, true}) {
        const fs::path f = fresh(with_photos ? "step_new_photos" : "step_new");
        CollectionStore st(f);
        make(st, L"A", {1});
        const Collection c = with_photos ? make(st, L"B", {5, 3, 4}) : make(st, L"B", {});
        const std::string x = collection_step_x("new", c, 1);
        CHECK(collection_step_op(x) == "new");
        const uint64_t next = st.next_id();
        CHECK(apply_collection_list_step(st, x, true));   // undo: the collection goes
        CHECK(st.list().size() == 1 && st.find(c.id) == nullptr);
        CHECK(CollectionStore(f).list().size() == 1);
        CHECK(st.next_id() == next);   // its id is never reused
        CHECK(st.create(L"C") == next);
        st.remove(next);
        CHECK(apply_collection_list_step(st, x, false));   // redo: the same id, name and members, at its place
        CHECK(st.list().size() == 2 && st.list()[1] == c);
        CHECK(CollectionStore(f).list()[1] == c);
    }
}

void test_step_delete() {
    const fs::path f = fresh("step_delete");
    CollectionStore st(f);
    make(st, L"A", {1});
    const Collection mid = make(st, L"B", {9, 2, 7, 4});   // an order that is nobody's sort order
    make(st, L"C", {2});
    const std::vector<Collection> before = st.list();
    const std::string x = collection_step_x("delete", mid, 1);
    st.remove(mid.id);
    CHECK(apply_collection_list_step(st, x, true));   // undo: back, the same id, name, members and order, at its place
    CHECK(st.list() == before && st.list()[1].photos == paths({9, 2, 7, 4}));
    CHECK(CollectionStore(f).list() == before);
    CHECK(apply_collection_list_step(st, x, false));   // redo: gone again
    CHECK(st.list().size() == 2 && st.find(mid.id) == nullptr);
    CHECK(apply_collection_list_step(st, x, true) && st.list() == before);
}

void test_step_rename() {
    const fs::path f = fresh("step_rename");
    CollectionStore st(f);
    const Collection a = make(st, L"A", {1});
    st.rename(a.id, L"Alpha");
    const Collection now = *st.find(a.id);
    const std::string x = collection_step_x("rename", now, 0, L"A");
    CHECK(json::parse(x).at("collection").at("photos").empty());   // a rename carries no members
    CHECK(apply_collection_list_step(st, x, true) && st.find(a.id)->name == L"A");
    CHECK(st.find(a.id)->photos == paths({1}));   // the members are the store's
    CHECK(apply_collection_list_step(st, x, false) && st.find(a.id)->name == L"Alpha");
    CHECK(CollectionStore(f).find(a.id)->name == L"Alpha");
}

void test_step_skipped() {
    const fs::path f = fresh("step_skipped");
    CollectionStore st(f);
    const Collection a = make(st, L"A", {1});
    const Collection b = make(st, L"B", {2});
    const std::string new_b = collection_step_x("new", b, 1);
    const std::string del_a = collection_step_x("delete", a, 0);
    // undo of a new whose collection is gone; redo of a new whose id is there; and the delete's two
    st.remove(b.id);
    CHECK(!apply_collection_list_step(st, new_b, true) && st.list().size() == 1);
    st.restore(b, 1);
    CHECK(!apply_collection_list_step(st, new_b, false) && st.list().size() == 2);
    CHECK(!apply_collection_list_step(st, del_a, true) && st.list().size() == 2);   // undo of a delete: its id is there
    st.remove(a.id);
    CHECK(!apply_collection_list_step(st, del_a, false) && st.list().size() == 1);   // redo of a delete: it is gone
    st.restore(a, 0);
    // a rename: renamed since, the other name taken
    st.rename(a.id, L"Alpha");
    const std::string ren = collection_step_x("rename", *st.find(a.id), 0, L"A");
    st.rename(a.id, L"Alpha2");
    CHECK(!apply_collection_list_step(st, ren, true) && st.find(a.id)->name == L"Alpha2");
    st.rename(a.id, L"Alpha");
    st.rename(b.id, L"A");   // the old name is taken now
    CHECK(!apply_collection_list_step(st, ren, true) && st.find(a.id)->name == L"Alpha");
    const std::vector<Collection> kept = st.list();
    // not ours
    for (const char* bad : {"", "x", "[]", R"({"op":"new"})", R"({"op":"zap","index":0,"collection":{"id":1,"name":"A"}})",
                            R"({"op":"new","index":-1,"collection":{"id":1,"name":"A"}})", R"({"op":"rename","index":0,"collection":{"id":1,"name":"A"}})"}) {
        CHECK(!apply_collection_list_step(st, bad, true) && !apply_collection_list_step(st, bad, false));
    }
    CHECK(st.list() == kept);
    // a write that fails: skipped, rolled back, the text given
    make_unwritable(f);
    std::string why;
    const std::string del_b = collection_step_x("delete", *st.find(b.id), 1);
    CHECK(!apply_collection_list_step(st, del_b, false, &why) && !why.empty() && st.list() == kept);
    why.clear();
    CHECK(!apply_collection_list_step(st, new_b, false, &why) && st.list() == kept);   // (its id is there: skipped before the write)
    // a read-only store
    const fs::path nf = fresh("step_newer");
    spit(nf, R"({"version":3,"collections":[{"id":1,"name":"A","photos":[]}]})");
    CollectionStore newer(nf);
    CHECK(!apply_collection_list_step(newer, collection_step_x("delete", a, 0), false) && newer.list().size() == 1);
}

// --- plan 26 task 2 (R8, R9): smart collections ---
SmartRules rules_a() {   // two rules, any
    SmartRules r;
    r.any = true;
    SmartRule k = default_rule(RuleField::Keyword);
    k.text = L"Kyoto";
    SmartRule s = default_rule(RuleField::Rating);
    s.op = RuleOp::AtLeast;
    s.number = 3;
    r.rules = {k, s};
    return r;
}

SmartRules rules_b() {
    SmartRules r;
    SmartRule f = default_rule(RuleField::Flag);
    f.op = RuleOp::Is;
    f.number = int(Flag::Pick);
    r.rules = {f};
    return r;
}

void test_smart_round_trip() {
    const fs::path f = fresh("smart_round_trip");
    uint64_t smart_id = 0;
    {
        CollectionStore st(f);
        st.create(L"Plain", paths({1, 2}));
        smart_id = st.create_smart(L"Smart", rules_a());
        CHECK(st.is_smart(smart_id) && !st.is_smart(1) && !st.is_smart(99));
        CHECK(st.find(smart_id)->photos.empty() && st.find(smart_id)->smart == rules_a());
    }
    const CollectionStore back(f);
    CHECK(back.list().size() == 2 && back.writable() && !back.read_error());
    CHECK(back.list()[0].photos == paths({1, 2}) && !back.list()[0].smart);
    CHECK(back.list()[1].id == smart_id && back.list()[1].name == L"Smart" && back.list()[1].photos.empty() && back.list()[1].smart == rules_a());
    CHECK(back.next_id() == 3);
    const json j = json::parse(slurp(f));
    CHECK(j.at("version") == 2 && j.at("collections")[1].at("photos").empty() && j.at("collections")[1].contains("smart") &&
          !j.at("collections")[0].contains("smart"));
}

void test_collections_version() {   // Review Focus 4: no smart collection = today's bytes
    const fs::path f = fresh("collections_version");
    CollectionStore st(f);
    st.create(L"Tokyo");
    CHECK(slurp(f) == "{\"collections\":[{\"id\":1,\"name\":\"Tokyo\",\"photos\":[]}],\"next_id\":2,\"version\":1}\n");
    const uint64_t s = st.create_smart(L"S", rules_b());
    CHECK(json::parse(slurp(f)).at("version") == 2);
    st.set_smart(s, L"S", rules_a());
    CHECK(json::parse(slurp(f)).at("version") == 2);
    st.remove(s);
    CHECK(slurp(f) == "{\"collections\":[{\"id\":1,\"name\":\"Tokyo\",\"photos\":[]}],\"next_id\":3,\"version\":1}\n");
}

void test_newer_read_only() {
    const fs::path f = fresh("newer_read_only");
    const std::string text = R"({"version":3,"next_id":3,"collections":[{"id":1,"name":"P","photos":["C:\\a\\1.ARW"]},{"id":2,"name":"S","photos":[],"smart":)" +
                             smart_rules_json(rules_a()) + R"(}],"future":1})";
    spit(f, text);
    CollectionStore st(f);
    CHECK(!st.writable() && !st.read_error() && st.list().size() == 2 && st.list()[1].smart == rules_a() && st.list()[0].photos.size() == 1);
    CHECK(throws_as<std::runtime_error>([&] { st.create_smart(L"N", rules_b()); }));
    CHECK(throws_as<std::runtime_error>([&] { st.set_smart(2, L"N", rules_b()); }));
    CHECK(st.list().size() == 2 && slurp(f) == text);
    // version 2 is this OTARU's own: writable
    spit(f, R"({"version":2,"next_id":2,"collections":[{"id":1,"name":"S","photos":[],"smart":)" + smart_rules_json(rules_b()) + "}]}");
    CHECK(CollectionStore(f).writable());
}

void test_broken_smart_skipped() {
    const fs::path f = fresh("broken_smart");
    const std::string good = smart_rules_json(rules_a());
    spit(f, R"({"version":2,"next_id":6,"collections":[)"
            R"({"id":1,"name":"P","photos":[]},)"
            R"({"id":2,"name":"Unknown field","photos":[],"smart":{"any":false,"rules":[{"f":"gps","op":"contains","v":"x"}]}},)"
            R"({"id":3,"name":"Not an object","photos":[],"smart":5},)"
            R"({"id":4,"name":"One bad rule","photos":[],"smart":{"any":false,"rules":[{"f":"keyword","op":"contains","v":"ok"},{"f":"rating","op":"ge","n":9}]}},)"
            R"({"id":5,"name":"Good","photos":[],"smart":)" + good + "}]}");
    const CollectionStore st(f);
    CHECK(st.list().size() == 2 && st.list()[0].id == 1 && st.list()[1].id == 5 && st.list()[1].smart == rules_a() && st.next_id() == 6);
}

void test_smart_photos_cleared() {   // plan 26 task 3 (carried): a smart entry's "photos" are not kept by the reader
    const fs::path f = fresh("smart_photos_cleared");
    spit(f, R"({"version":2,"next_id":2,"collections":[{"id":1,"name":"S","photos":["C:\\a\\1.ARW"],"smart":)" + smart_rules_json(rules_a()) + "}]}");
    const CollectionStore st(f);
    CHECK(st.list().size() == 1 && st.list()[0].photos.empty() && st.list()[0].smart == rules_a());
}

void test_restore_checks_rules() {   // plan 26 task 3 (carried): restore() holds a smart entry to check_rules too
    const fs::path f = fresh("restore_rules");
    CollectionStore st(f);
    st.create(L"P");
    const std::string bytes = slurp(f);
    const std::vector<Collection> list = st.list();
    Collection c;
    c.id = 5;
    c.name = L"S";
    c.smart = SmartRules{};   // no rule at all
    CHECK(throws_as<std::invalid_argument>([&] { st.restore(c, 1); }));
    c.smart = rules_a();
    c.smart->rules[0].text.clear();   // an empty text is no rule
    CHECK(throws_as<std::invalid_argument>([&] { st.restore(c, 1); }));
    CHECK(st.list() == list && slurp(f) == bytes && st.next_id() == 2);
    c.smart = rules_a();
    st.restore(c, 1);
    CHECK(st.list().size() == 2 && st.find(5) && st.find(5)->smart == rules_a());
}

void test_smart_refuses_members() {
    const fs::path f = fresh("smart_refuses");
    CollectionStore st(f);
    st.create(L"Plain", paths({1}));
    const uint64_t s = st.create_smart(L"S", rules_a());
    const std::string bytes = slurp(f);
    const std::vector<Collection> list = st.list();
    CHECK(throws_as<std::invalid_argument>([&] { st.add(s, paths({1, 2})); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.take(s, paths({1})); }));
    CHECK(st.list() == list && slurp(f) == bytes);
    CHECK(throws_as<std::out_of_range>([&] { st.add(99, paths({1})); }));
}

void test_photos_of_smart() {
    CollectionStore st(fresh("photos_of_smart"));
    const uint64_t s = st.create_smart(L"S", rules_a());
    const std::vector<PhotoRef> catalog = refs({3, 1, 2});
    CHECK(st.photos_of(s, catalog) == catalog);
}

void test_names_shared() {
    CollectionStore st(fresh("names_shared"));
    st.create(L"Kyoto");
    const uint64_t s = st.create_smart(L"kyoto", rules_a());
    CHECK(st.find(s)->name == L"kyoto (2)");
    const uint64_t t = st.create_smart(L"Other", rules_b());
    st.set_smart(t, L"KYOTO", rules_b());
    CHECK(st.find(t)->name == L"KYOTO (3)");
    st.set_smart(s, L"kyoto (2)", rules_b());   // its own name is not a clash
    CHECK(st.find(s)->name == L"kyoto (2)" && st.find(s)->smart == rules_b());
    st.create(L"Plain 2");
    const uint64_t plain = st.create(L"Zed");
    CHECK(st.find(plain) && st.create_smart(L"zed", rules_a()) > plain && st.list().back().name == L"zed (2)");
}

// A taken name near the limit: its number goes in place of its end, so the next open does not refuse the entry (it was dropped without a word).
void test_long_name_twice() {
    const fs::path f = fresh("long_name");
    const std::wstring full(CollectionStore::kMaxName, L'x');
    const std::wstring pair = std::wstring(59, L'y') + L"\U0001F4F7" + L"yyy";   // 64 units, a surrogate pair where the cut falls
    CollectionStore st(f);
    for (size_t i = 1; i <= 11; ++i) st.create(full, paths({i}));
    st.create(pair);
    st.create_smart(pair, rules_a());
    CHECK(st.list()[1].name == std::wstring(60, L'x') + L" (2)");
    CHECK(st.list()[10].name == std::wstring(59, L'x') + L" (11)");
#ifdef _WIN32
    CHECK(st.list()[12].name == std::wstring(59, L'y') + L" (2)");   // never half a pair
#else
    CHECK(st.list()[12].name == std::wstring(59, L'y') + L"\U0001F4F7" + L" (2)");   // one unit there: the cut falls after it
#endif
    st.rename(3, full);
    CHECK(st.find(3)->name == std::wstring(60, L'x') + L" (3)");
    const CollectionStore again(f);
    CHECK(again.list().size() == 13);
    CHECK(again.list() == st.list());
    CHECK(CollectionStore::cut_name(full) == full && CollectionStore::cut_name(pair) == pair);
    CHECK(CollectionStore::cut_name(full + L"x") == full);
#ifdef _WIN32
    CHECK(CollectionStore::cut_name(std::wstring(63, L'y') + L"\U0001F4F7") == std::wstring(63, L'y'));
#else
    CHECK(CollectionStore::cut_name(std::wstring(63, L'y') + L"\U0001F4F7") == std::wstring(63, L'y') + L"\U0001F4F7");   // 64 units there
#endif
}

void test_bad_rules() {
    const fs::path f = fresh("bad_rules");
    CollectionStore st(f);
    const uint64_t plain = st.create(L"P");
    const uint64_t s = st.create_smart(L"S", rules_a());
    const std::string bytes = slurp(f);
    const std::vector<Collection> list = st.list();
    const uint64_t next = st.next_id();
    SmartRules none;
    SmartRules many;
    for (size_t i = 0; i < kMaxRules + 1; ++i) many.rules.push_back(rules_b().rules[0]);
    SmartRules full = many;
    full.rules.pop_back();
    SmartRules unusable = rules_a();
    unusable.rules[0].text.clear();   // an empty text is not a rule
    SmartRules bad_flag = rules_b();
    bad_flag.rules[0].number = 9;
    const auto unchanged = [&] { return st.list() == list && st.next_id() == next && slurp(f) == bytes; };
    for (const SmartRules* r : {&none, &many, &unusable, &bad_flag}) {
        CHECK(throws_as<std::invalid_argument>([&] { st.create_smart(L"X", *r); }));
        CHECK(throws_as<std::invalid_argument>([&] { st.set_smart(s, L"X", *r); }));
        CHECK(unchanged());
    }
    CHECK(throws_as<std::invalid_argument>([&] { st.set_smart(plain, L"X", rules_a()); }));   // a plain collection
    CHECK(throws_as<std::out_of_range>([&] { st.set_smart(99, L"X", rules_a()); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.create_smart(L"  ", rules_a()); }));      // a bad name
    CHECK(throws_as<std::invalid_argument>([&] { st.set_smart(s, L"", rules_a()); }));
    CHECK(unchanged());
    CHECK(st.create_smart(L"Twenty", full) == next);   // 20 rules is the most
}

void test_smart_write_fail() {
    const fs::path f = fresh("smart_write_fail");
    CollectionStore st(f);
    const uint64_t s = st.create_smart(L"S", rules_a());
    const std::vector<Collection> list = st.list();
    const uint64_t next = st.next_id();
    make_unwritable(f);
    CHECK(throws_as<std::runtime_error>([&] { st.create_smart(L"N", rules_b()); }));
    CHECK(st.list() == list && st.next_id() == next);
    CHECK(throws_as<std::runtime_error>([&] { st.set_smart(s, L"N", rules_b()); }));
    CHECK(st.list() == list && st.next_id() == next);
}

void test_smart_steps() {
    const fs::path f = fresh("smart_steps");
    CollectionStore st(f);
    make(st, L"A", {1});
    const uint64_t id = st.create_smart(L"S", rules_a());
    make(st, L"C", {2});
    const Collection first = *st.find(id);
    const std::string xn = smart_step_x("new", first, 1);
    CHECK(smart_step_op(xn) == "new");
    // new: undo removes it, redo puts the same one back at its place
    CHECK(apply_smart_list_step(st, xn, true) && !st.find(id) && st.list().size() == 2);
    CHECK(CollectionStore(f).list().size() == 2);
    CHECK(apply_smart_list_step(st, xn, false) && st.list().size() == 3 && st.list()[1] == first);
    CHECK(CollectionStore(f).list()[1] == first);
    // edit (name and rules): undo = the value before, redo = the value after
    st.set_smart(id, L"S2", rules_b());
    const Collection after = *st.find(id);
    const std::string xe = smart_step_x("edit", after, 1, &first);
    CHECK(smart_step_op(xe) == "edit");
    CHECK(apply_smart_list_step(st, xe, true) && *st.find(id) == first && CollectionStore(f).list()[1] == first);
    CHECK(apply_smart_list_step(st, xe, false) && *st.find(id) == after && CollectionStore(f).list()[1] == after);
    // delete: undo brings it back at its place, redo removes it
    const std::vector<Collection> all = st.list();
    const std::string xd = smart_step_x("delete", after, 1);
    CHECK(smart_step_op(xd) == "delete");
    st.remove(id);
    CHECK(apply_smart_list_step(st, xd, true) && st.list() == all && CollectionStore(f).list() == all);
    CHECK(apply_smart_list_step(st, xd, false) && !st.find(id) && st.list().size() == 2);
    CHECK(smart_step_op("") == "" && smart_step_op(R"({"op":"rename"})") == "" && smart_step_op("nonsense") == "");
}

void test_smart_steps_skip() {
    const fs::path f = fresh("smart_steps_skip");
    CollectionStore st(f);
    const uint64_t id = st.create_smart(L"S", rules_a());
    const Collection first = *st.find(id);
    st.set_smart(id, L"S2", rules_b());
    const Collection second = *st.find(id);
    const std::string xe = smart_step_x("edit", second, 0, &first);
    const std::string xn = smart_step_x("new", first, 0);
    // edited again after the step: its undo is skipped and the value stays
    st.set_smart(id, L"S3", rules_a());
    const std::vector<Collection> kept = st.list();
    CHECK(!apply_smart_list_step(st, xe, true) && st.list() == kept);
    CHECK(!apply_smart_list_step(st, xn, true) && st.list() == kept);   // a new whose smart collection is not as the step left it
    CHECK(!apply_smart_list_step(st, xn, false) && st.list() == kept);  // redo of a new whose id is there
    // edit undo whose old name is taken now
    st.set_smart(id, L"S2", rules_b());
    st.create(L"S");
    CHECK(!apply_smart_list_step(st, xe, true) && st.find(id)->name == L"S2");
    // gone already: undo of a new, redo of an edit, undo of a delete whose id is there
    const std::string xd = smart_step_x("delete", *st.find(id), 0);
    st.remove(id);
    const std::vector<Collection> gone = st.list();
    CHECK(!apply_smart_list_step(st, xn, true) && !apply_smart_list_step(st, xe, false) && !apply_smart_list_step(st, xd, false) && st.list() == gone);
    // not ours
    for (const char* bad : {"", "x", "[]", R"({"op":"new"})", R"({"op":"zap","index":0,"collection":{"id":1,"name":"A"}})",
                            R"({"op":"new","index":0,"collection":{"id":1,"name":"A","photos":[]}})",   // no smart in it
                            R"({"op":"edit","index":0,"collection":{"id":1,"name":"A","photos":[]}})"}) {
        CHECK(!apply_smart_list_step(st, bad, true) && !apply_smart_list_step(st, bad, false));
    }
    CHECK(st.list() == gone);
    // a write that fails: skipped, rolled back, the text given
    std::string why;
    st.restore(first, 0);
    const std::vector<Collection> live = st.list();
    make_unwritable(f);
    CHECK(!apply_smart_list_step(st, smart_step_x("delete", first, 0), false, &why) && !why.empty() && st.list() == live);
    // a read-only store: every step is skipped
    const fs::path nf = fresh("smart_steps_newer");
    spit(nf, R"({"version":3,"collections":[{"id":1,"name":"A","photos":[],"smart":)" + smart_rules_json(rules_a()) + "}]}");
    CollectionStore newer(nf);
    const Collection c = *newer.find(1);
    Collection c2 = c;
    c2.name = L"B";
    for (const bool undo : {true, false})
        CHECK(!apply_smart_list_step(newer, smart_step_x("new", c, 0), undo) && !apply_smart_list_step(newer, smart_step_x("delete", c, 0), undo) &&
              !apply_smart_list_step(newer, smart_step_x("edit", c2, 0, &c), undo) && newer.list().size() == 1 && *newer.find(1) == c);
}

// --- the membership groups ---
LibraryGroup group(uint64_t id, const char* op, std::vector<PhotoRef> photos) {
    LibraryGroup g;
    g.id = id;
    g.kind = "collection";
    g.count = photos.size();
    g.extra = collection_membership_x(id, op);
    g.photos = std::move(photos);
    return g;
}
LibraryGroup group_of(uint64_t collection, const char* op, std::vector<PhotoRef> photos) {
    LibraryGroup g = group(7, op, std::move(photos));
    g.extra = collection_membership_x(collection, op);
    return g;
}

void test_membership() {
    CollectionStore st(fresh("membership"));
    const uint64_t id = st.create(L"A");
    const std::vector<PhotoRef> ph = refs({1, 2, 3});
    st.add(id, paths({1, 2, 3}));
    const LibraryGroup add = group_of(id, "add", ph);
    GroupResult r = undo_collection_group(st, add, ph);   // an add undone: the photos leave
    CHECK(r.changed == 3 && r.skipped == 0 && r.unchanged == 0 && st.find(id)->photos.empty());
    r = redo_collection_group(st, add, ph);
    CHECK(r.changed == 3 && r.skipped == 0 && st.find(id)->photos == paths({1, 2, 3}));
    // a take: undone puts them back, redone takes them out
    const LibraryGroup take = group_of(id, "take", ph);
    r = redo_collection_group(st, take, ph);
    CHECK(r.changed == 3 && st.find(id)->photos.empty());
    r = undo_collection_group(st, take, ph);
    CHECK(r.changed == 3 && st.find(id)->photos == paths({1, 2, 3}));
    // changed by hand since: one photo is not as the step leaves it -> unchanged, the rest moves
    st.take(id, paths({2}));
    r = undo_collection_group(st, add, ph);
    CHECK(r.changed == 2 && r.unchanged == 1 && r.skipped == 0 && st.find(id)->photos.empty());
    // the collection is gone: skipped = the group's photos, nothing thrown, nothing changed
    CollectionStore other(fresh("membership_gone"));
    other.create(L"Z", paths({1}));
    const std::vector<Collection> kept = other.list();
    r = undo_collection_group(other, group_of(99, "add", ph), ph);
    CHECK(r.changed == 0 && r.skipped == 3 && other.list() == kept);
    r = redo_collection_group(other, group_of(99, "add", ph), ph);
    CHECK(r.changed == 0 && r.skipped == 3 && other.list() == kept);
    // a group whose x cannot be read, or whose photos cannot: skipped (count when there are no photos)
    for (const char* bad : {"", "7", R"({"c":1})", R"({"c":1,"op":"swap"})", R"({"c":"1","op":"add"})"}) {
        LibraryGroup g = group_of(1, "add", ph);
        g.extra = bad;
        r = undo_collection_group(other, g, ph);
        CHECK(r.changed == 0 && r.skipped == 3 && other.list() == kept);
    }
    LibraryGroup nophotos = group_of(1, "add", ph);   // the group's file is missing: its count is all there is
    r = undo_collection_group(other, nophotos, {});
    CHECK(r.changed == 0 && r.skipped == 3 && other.list() == kept);
    // a write that fails: skipped, rolled back, the text given
    const fs::path f = fresh("membership_fail");
    CollectionStore w(f);
    const uint64_t wid = w.create(L"W", paths({1, 2, 3}));
    make_unwritable(f);
    std::string why;
    r = undo_collection_group(w, group_of(wid, "add", ph), ph, &why);
    CHECK(r.changed == 0 && r.skipped == 3 && !why.empty() && w.find(wid)->photos == paths({1, 2, 3}));
    // a read-only store
    const fs::path nf = fresh("membership_newer");
    spit(nf, here(R"({"version":3,"collections":[{"id":1,"name":"A","photos":["C:\\otaru-col-test\\folder\\Photo_1.ARW"]}]})"));
    CollectionStore newer(nf);
    r = undo_collection_group(newer, group_of(1, "add", refs({1})), refs({1}));
    CHECK(r.changed == 0 && r.skipped == 1 && newer.list()[0].photos.size() == 1);
}

// --- journal and store together: restart ---
void test_restart() {
    const fs::path dir = g_dir / "restart";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    uint64_t cid = 0;
    {
        LibraryJournal j(dir / "steps.json");
        CollectionStore st(dir / "collections.json");
        cid = st.create(L"A");
        const Collection c = *st.find(cid);
        j.add(j.reserve_id(), "collection_list", {}, collection_step_x("new", c, 0));
        const std::vector<PhotoRef> ph = refs({1, 2});
        const auto changed = st.add(cid, paths({1, 2}));
        CHECK(changed.size() == 2);
        j.add(j.reserve_id(), "collection", ph, collection_membership_x(cid, "add"));
    }
    {
        LibraryJournal j(dir / "steps.json");
        CollectionStore st(dir / "collections.json");
        const LibraryGroup* g = j.to_undo();
        CHECK(g && g->kind == "collection" && j.position() == 2);
        LibraryGroup full = *g;
        const auto photos = j.photos_of(g->id);
        CHECK(photos && photos->size() == 2);
        full.photos = *photos;
        const GroupResult r = undo_collection_group(st, full, full.photos);
        CHECK(r.changed == 2 && st.find(cid)->photos.empty());
        j.moved(-1);
        const LibraryGroup* l = j.to_undo();   // the list step is next
        CHECK(l && l->kind == "collection_list" && collection_step_op(l->extra) == "new");
        CHECK(apply_collection_list_step(st, l->extra, true) && st.list().empty());
        j.moved(-1);
        CHECK(j.to_undo() == nullptr && j.to_redo() && j.to_redo()->kind == "collection_list");
    }
    {   // a group file missing: that step is skipped, the rest lives
        LibraryJournal j(dir / "steps.json");
        CollectionStore st(dir / "collections.json");
        CHECK(st.list().empty());
        const LibraryGroup* l = j.to_redo();
        CHECK(l && apply_collection_list_step(st, l->extra, false) && st.list().size() == 1 && st.list()[0].id == cid);
        j.moved(1);
        const LibraryGroup* g = j.to_redo();
        CHECK(g && g->kind == "collection");
        fs::remove(dir / "steps" / (std::to_string(g->id) + ".json"));
        CHECK(!j.photos_of(g->id));
        LibraryGroup bare = *g;   // what MainWindow walks: no photos, only the count
        const GroupResult r = redo_collection_group(st, bare, {});
        CHECK(r.changed == 0 && r.skipped == 2 && st.find(cid)->photos.empty());
    }
}

// --- the model: random new / rename / delete / add / take, undone and redone ---
// plan 14c task 3 fix 1: the records the paste, preset and info groups work on, in memory (a RecordAccess like MainWindow's)
struct Mem {
    std::map<std::string, PhotoRecord> m;
    RecordAccess access() {
        return {[this](const PhotoRef& p) -> std::optional<PhotoRecord> {
                    const auto it = m.find(photo_key(p));
                    if (it == m.end()) return std::nullopt;
                    return it->second;
                },
                [this](PhotoRecord r) { m[photo_key(r.photo)] = std::move(r); }};
    }
};
struct Snap {
    std::vector<std::tuple<uint64_t, std::wstring, std::set<std::wstring>>> v;
    std::map<std::string, std::pair<std::string, PhotoMeta>> records;   // per photo: its current settings (JSON) and info
    friend bool operator==(const Snap&, const Snap&) = default;
};
Snap snap(const CollectionStore& s, const Mem& mem) {
    Snap out;
    for (const auto& [key, r] : mem.m) {
        const RenderSettings& cur = r.position == 0 ? r.start : r.steps[r.position - 1].settings;
        const PhotoMeta& meta = r.position == 0 ? r.start_meta : r.steps[r.position - 1].meta;
        RenderSettings start = app_default_settings();
        start.grain_seed = grain_seed_of(r.photo);
        const std::string now = render_settings_json(cur).dump();
        if (now != render_settings_json(start).dump() || !(meta == PhotoMeta{})) out.records[key] = {now, meta};   // a photo as it began is no entry (its record may not exist yet)
    }
    for (const Collection& c : s.list()) {
        std::set<std::wstring> m;
        for (const fs::path& p : c.photos) m.insert(wide(p));
        out.v.emplace_back(c.id, c.name, std::move(m));
    }
    return out;
}

void test_model() {
    const std::wstring pool[] = {L"Tokyo", L"tokyo", L"Kyoto", L"Osaka", L"Nara"};
    for (unsigned seed = 1; seed <= 40; ++seed) {
        std::mt19937 rng(seed);
        const auto pick = [&](size_t n) { return size_t(rng() % n); };
        CollectionStore st{fs::path{}};   // memory only (the files are the other tests')
        LibraryJournal j{fs::path{}};
        Mem mem;
        std::vector<Snap> states{snap(st, mem)};   // states[k]: the store with k groups applied
        uint64_t highest = 0;                 // an id once used is never used again
        const auto check_ids = [&] {
            for (const Collection& c : st.list()) highest = std::max(highest, c.id);
            CHECK(st.next_id() > highest);
        };
        const auto subset = [&] {
            std::vector<size_t> v;
            for (size_t i = 0; i < 8; ++i)
                if (pick(2)) v.push_back(i);
            return v;
        };
        const auto op_new = [&]() -> bool {
            std::vector<fs::path> members;
            for (const size_t i : subset()) members.push_back(P(i));
            const uint64_t id = st.create(pool[pick(5)], members);
            j.add(j.reserve_id(), "collection_list", {}, collection_step_x("new", *st.find(id), st.list().size() - 1));
            return true;
        };
        const auto op_rename = [&]() -> bool {
            if (st.list().empty()) return false;
            const Collection before = st.list()[pick(st.list().size())];
            st.rename(before.id, pool[pick(5)]);
            const Collection now = *st.find(before.id);
            if (now.name == before.name) return false;   // nothing changed: no step (as MainWindow)
            j.add(j.reserve_id(), "collection_list", {}, collection_step_x("rename", now, size_t(std::ranges::find(st.list(), now.id, &Collection::id) - st.list().begin()), before.name));
            return true;
        };
        const auto op_delete = [&]() -> bool {
            if (st.list().empty()) return false;
            const size_t at = pick(st.list().size());
            const Collection gone = st.list()[at];
            st.remove(gone.id);
            j.add(j.reserve_id(), "collection_list", {}, collection_step_x("delete", gone, at));
            return true;
        };
        const auto op_member = [&](bool add) -> bool {
            if (st.list().empty()) return false;
            const uint64_t id = st.list()[pick(st.list().size())].id;
            std::vector<fs::path> want;
            std::vector<PhotoRef> want_refs;
            for (const size_t i : subset()) {
                want.push_back(P(i));
                want_refs.push_back(R(i));
            }
            const uint64_t lib = j.reserve_id();
            const std::vector<fs::path> changed = add ? st.add(id, want) : st.take(id, want);
            if (changed.empty()) return false;   // no step for no change
            std::vector<PhotoRef> photos;
            for (const PhotoRef& r : want_refs)
                if (std::ranges::find(changed, r.path) != changed.end()) photos.push_back(r);
            j.add(lib, "collection", photos, collection_membership_x(id, add ? "add" : "take"));
            return true;
        };
        const auto fresh_of = [](const PhotoRef& p) {
            RenderSettings r = app_default_settings();
            r.grain_seed = grain_seed_of(p);
            return r;
        };
        const auto op_settings = [&](bool preset) -> bool {   // a paste or an Apply Preset of one exposure value to some photos
            std::vector<PhotoRef> targets;
            for (const size_t i : subset()) targets.push_back(R(i));
            if (targets.empty()) return false;
            RenderSettings source = app_default_settings();
            source.exposure_ev = (double(pick(5)) - 2) * 0.25;
            const uint64_t lib = j.reserve_id();
            RecordAccess acc = mem.access();
            const GroupResult r = apply_paste(acc, targets, source, (CopyMask(1) << kCopyGroups) - 1, lib, fresh_of,
                                              std::chrono::steady_clock::now(), preset ? "apply_preset" : "paste_settings");
            if (r.changed == 0) return false;
            j.add(lib, preset ? "preset" : "paste", r.photos);
            return true;
        };
        const auto op_meta = [&]() -> bool {
            std::vector<PhotoRef> targets;
            for (const size_t i : subset()) targets.push_back(R(i));
            if (targets.empty()) return false;
            const uint64_t lib = j.reserve_id();
            RecordAccess acc = mem.access();
            const GroupResult r = apply_meta(acc, targets, MetaChange{int(pick(6)), {}, {}}, lib, fresh_of, std::chrono::steady_clock::now());
            if (r.changed == 0) return false;
            j.add(lib, "meta", r.photos);
            return true;
        };
        const auto walk = [&](bool undo) {
            const LibraryGroup* g = undo ? j.to_undo() : j.to_redo();
            CHECK(g != nullptr);
            if (!g) return;
            LibraryGroup full = *g;
            if (auto p = j.photos_of(g->id)) full.photos = std::move(*p);
            if (g->kind == "collection_list") {
                CHECK(apply_collection_list_step(st, g->extra, undo));
            } else if (g->kind != "collection") {   // paste, preset, meta: through the photos' own records
                RecordAccess acc = mem.access();
                const GroupResult r = undo ? undo_group(acc, full) : redo_group(acc, full);
                CHECK(r.changed == full.photos.size() && r.skipped == 0);
            } else {
                const GroupResult r = undo ? undo_collection_group(st, full, full.photos) : redo_collection_group(st, full, full.photos);
                CHECK(r.changed == full.photos.size() && r.skipped == 0 && r.unchanged == 0);
            }
            j.moved(undo ? -1 : 1);
        };
        for (int step = 0; step < 50; ++step) {
            const size_t what = pick(10);
            if (what < 2 && j.position() > 0) {
                walk(true);
            } else if (what < 3 && j.to_redo()) {
                walk(false);
            } else {
                const size_t kind = pick(9);
                const bool made = kind == 0   ? op_new()
                                  : kind == 1 ? op_rename()
                                  : kind == 2 ? op_delete()
                                  : kind < 5  ? op_member(kind == 3)
                                  : kind < 7  ? op_settings(kind == 6)
                                              : op_meta();
                if (made) {
                    states.resize(j.position());   // the redo groups went
                    states.push_back(snap(st, mem));
                }
            }
            check_ids();
            CHECK(snap(st, mem) == states[j.position()]);
        }
        while (j.position() > 0) {   // undo all
            walk(true);
            check_ids();
            CHECK(snap(st, mem) == states[j.position()]);
        }
        CHECK(snap(st, mem) == states[0] && st.list().empty());
        while (j.to_redo()) {        // redo all
            walk(false);
            check_ids();
            CHECK(snap(st, mem) == states[j.position()]);
        }
        CHECK(snap(st, mem) == states.back());
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_app_collections <scratch folder under the build folder>\n";
        return 2;
    }
    g_dir = fs::absolute(argv[1]);
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    fs::create_directories(g_dir);
    test_file();
    test_add_take();
    test_photos_of();
    test_copy_member();
    test_names();
    test_long_name_twice();
    test_broken_newer();
    test_unreadable();
    test_paths();
    test_size();
    test_write_failure();
    test_step_new();
    test_step_delete();
    test_step_rename();
    test_step_skipped();
    test_smart_round_trip();
    test_collections_version();
    test_newer_read_only();
    test_broken_smart_skipped();
    test_smart_photos_cleared();
    test_restore_checks_rules();
    test_smart_refuses_members();
    test_photos_of_smart();
    test_names_shared();
    test_bad_rules();
    test_smart_write_fail();
    test_smart_steps();
    test_smart_steps_skip();
    test_membership();
    test_restart();
    test_model();
    return check_result();
}
