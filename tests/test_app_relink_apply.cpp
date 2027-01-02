// app_relink_apply (plan 28 task 2; R10..R13, N1; Review Focus 2..5): the key change. Records, journal group files, metadata, collections,
// Previous Import and the photo list rekeyed in R11's order with the intent file, the crash at every stage finished on open, the caches renamed.
// Synthetic catalogs and photo files in a QTemporaryDir only: a test creates, renames ("moves") and removes only its own files there. The photo
// folder is compared before and after every relink (bytes, times, the file and folder list): the relink itself touches no photo file.
#include <QCoreApplication>
#include <QLockFile>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <tuple>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/import_copy.hpp"
#include "app/library_steps.hpp"
#include "app/metadata_store.hpp"
#include "app/relink.hpp"
#include "app/strings.hpp"   // narrow
#include "engine/settings_json.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
void put(const fs::path& f, const std::string& text) {
    fs::create_directories(f.parent_path());
    std::ofstream(f, std::ios::binary) << text;
}
Json json_of(const fs::path& f) { return Json::parse(bytes_of(f)); }

// Every file under d (its own lock files left out: they exist only while a store is open): relative path -> bytes
std::map<std::wstring, std::string> catalog_files(const fs::path& d) {
    std::map<std::wstring, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(d))
        if (e.is_regular_file() && e.path().extension() != L".lock") out[e.path().lexically_relative(d).wstring()] = bytes_of(e.path());
    return out;
}
// The photo folder: every entry (files and folders), a file's bytes and write time
std::map<std::wstring, std::string> photo_tree(const fs::path& d) {
    std::map<std::wstring, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(d)) {
        std::string v = "dir";
        if (e.is_regular_file()) v = bytes_of(e.path()) + "|" + std::to_string(static_cast<long long>(fs::last_write_time(e.path()).time_since_epoch().count()));
        out[e.path().lexically_relative(d).wstring()] = v;
    }
    return out;
}
void report_diff(const std::map<std::wstring, std::string>& a, const std::map<std::wstring, std::string>& b) {
    for (const auto& [k, v] : a)
        if (!b.contains(k) || b.at(k) != v) std::fprintf(stderr, "  differs: %ls\n", k.c_str());
    for (const auto& [k, v] : b)
        if (!a.contains(k)) std::fprintf(stderr, "  only after: %ls\n", k.c_str());
}

const fs::file_time_type kTime = fs::file_time_type(std::chrono::seconds(13'400'000'000LL));   // a fixed time: keys repeat across rebuilds

// A synthetic photo file with a fixed write time
PhotoRef make_photo(const fs::path& f, const std::string& content) {
    put(f, content);
    fs::last_write_time(f, kTime);
    return photo_ref(f);
}
PhotoRef copy_of(PhotoRef p, uint32_t n) {
    p.copy = n;
    return p;
}

// A record as the brief asks: three steps, a mask, rating 3, a grain seed
PhotoRecord record(const PhotoRef& p, double base = 0.1) {
    PhotoRecord r;
    r.photo = p;
    r.start.grain_seed = 987654u;
    r.start.marks.leak.seed = 4242u;
    Mask m;
    m.id = 1;
    MaskPart part;
    part.id = 11;
    part.kind = PartKind::linear;
    part.a = {0.1, 0.2};
    part.b = {0.8, 0.9};
    m.parts = {part};
    m.edit.contrast = 12;
    m.exposure_ev = 0.5;      // final review M6: plan 29's fields ride along (record_json both ways)
    r.start.invert = true;
    r.start.masks = {m};
    r.start_meta = {3, Flag::None, Label::None};
    RenderSettings s = r.start;
    s.auto_exposure = false;
    for (int i = 0; i < 3; ++i) {
        s.exposure_ev = base + 0.1 * i;
        r.steps.push_back({"exposure_ev", s, false, {}, 0, r.start_meta});
    }
    r.position = 3;
    return r;
}

RenderSettings fresh(const PhotoRef& p) {
    RenderSettings s;
    s.grain_seed = grain_seed_of(p);
    return s;
}

Json without_key_fields(Json j) {
    for (const char* k : {"path", "size", "mtime_ms", "rev"}) j.erase(k);
    return j;
}

std::string current_settings(EditStore& e, const PhotoRef& p) {
    const auto r = e.load(p);
    if (!r) return "none";
    return render_settings_json(r->position ? r->steps[r->position - 1].settings : r->start).dump();
}

// One test's catalog and photo folder at root/name; the stores open on it
struct Fx {
    fs::path base, photos, cat_dir;
    std::unique_ptr<Catalog> cat;
    std::unique_ptr<EditStore> edits;
    std::unique_ptr<LibraryJournal> journal;
    std::unique_ptr<MetadataStore> meta;
    std::unique_ptr<CollectionStore> colls;
    Fx(const fs::path& root, const wchar_t* name) : base(root / name), photos(base / L"photos"), cat_dir(base / L"Test.otaru") {
        fs::remove_all(base);   // this test's own folder from an earlier build of the same case
        fs::create_directories(photos);
        open();
    }
    ~Fx() { close(); }
    void open() {
        cat = Catalog::open(cat_dir, true);
        edits = std::make_unique<EditStore>(cat->edits_dir());
        journal = std::make_unique<LibraryJournal>(cat->library_dir() / L"steps.json");
        meta = std::make_unique<MetadataStore>(cat->metadata_file());
        colls = std::make_unique<CollectionStore>(cat->collections_file());
    }
    void close() {
        colls.reset();
        meta.reset();
        journal.reset();
        edits.reset();   // flushes
        cat.reset();
    }
    void reopen() {
        close();
        open();
    }
    RelinkStores stores() {
        return {*cat, *edits, *journal, *meta, *colls, cat->library_dir() / L"relink.json", cat->library_dir() / L"last_import.json"};
    }
    fs::path intent() const { return cat_dir / L"library" / L"relink.json"; }
    fs::path last_import() const { return cat_dir / L"library" / L"last_import.json"; }
    // "moved in Explorer": the test's own photo renamed into another folder of its own
    PhotoRef move(const PhotoRef& p, const wchar_t* folder) {
        const fs::path to = photos / folder / p.path.filename();
        fs::create_directories(to.parent_path());
        fs::rename(p.path, to);
        return photo_ref(to);
    }
    uint64_t group(std::string kind, std::vector<PhotoRef> ps, std::string x = {}, std::vector<std::string> data = {}) {
        return journal->add(journal->reserve_id(), std::move(kind), std::move(ps), std::move(x), std::move(data));
    }
};

std::vector<PhotoRef> group_photos(const LibraryJournal& j, uint64_t id) { return j.photos_of(id).value_or(std::vector<PhotoRef>{}); }

// ---- the stores, one by one ----

void test_edits_rekey(const fs::path& root) {
    const fs::path dir = root / L"edits_rekey";
    EditStore s(dir);
    const PhotoRef a{L"C:\\x\\A\\p1.ARW", 1000, 1700000000000}, b{L"C:\\x\\B\\p1.ARW", 1000, 1700000000000};
    const PhotoRef a1 = copy_of(a, 1), b1 = copy_of(b, 1);
    const PhotoRef edited{L"C:\\x\\B\\p1.ARW", 1300, 1700000005000};   // a master another program changed: other size and time
    s.save(record(a));
    s.save(record(a1, 0.5));
    s.flush();
    const Json ja = json_of(dir / (photo_key(a) + ".json")), ja1 = json_of(dir / (photo_key(a1) + ".json"));
    const auto before = s.load(a), before1 = s.load(a1);
    CHECK(s.rekey(a, b));
    CHECK(s.rekey(a1, b1));
    CHECK(!fs::exists(dir / (photo_key(a) + ".json")));
    CHECK(!fs::exists(dir / (photo_key(a1) + ".json")));
    CHECK(!s.load(a));
    CHECK(!s.load(a1));
    for (const auto& [from_json, to, was] : {std::tuple{ja, b, before}, std::tuple{ja1, b1, before1}}) {
        const auto r = s.load(to);
        CHECK(r.has_value());
        if (!r) continue;
        CHECK(r->photo == to);
        CHECK(record_json(PhotoRecord{*r}).at("start") == record_json(*was).at("start"));
        CHECK(r->steps.size() == 3);
        CHECK(r->position == was->position);
        CHECK(r->folded == was->folded);
        CHECK(r->start_meta == was->start_meta);
        CHECK(r->start_meta.rating == 3);
        const Json jt = json_of(dir / (photo_key(to) + ".json"));
        CHECK(without_key_fields(jt) == without_key_fields(from_json));
        CHECK(jt.at("path") != from_json.at("path"));
    }
    // a `to` of another size and time (metadata rewritten by another program)
    CHECK(s.rekey(b, edited));
    const auto r = s.load(edited);
    CHECK(r && r->photo == edited && r->steps.size() == 3);
    CHECK(without_key_fields(json_of(dir / (photo_key(edited) + ".json"))) == without_key_fields(ja));
    CHECK(json_of(dir / (photo_key(edited) + ".json")).at("size") == 1300);
}

void test_edits_rekey_again(const fs::path& root) {
    const fs::path dir = root / L"edits_again";
    EditStore s(dir);
    const PhotoRef a{L"C:\\x\\A\\p2.ARW", 10, 5}, b{L"C:\\x\\B\\p2.ARW", 10, 5};
    s.save(record(a));
    s.flush();
    CHECK(s.rekey(a, b));
    const std::string after = bytes_of(dir / (photo_key(b) + ".json"));
    CHECK(s.rekey(a, b));   // done before: true, nothing
    CHECK(bytes_of(dir / (photo_key(b) + ".json")) == after);
    const PhotoRef none1{L"C:\\x\\A\\none.ARW", 1, 1}, none2{L"C:\\x\\B\\none.ARW", 1, 1};
    CHECK(!s.rekey(none1, none2));   // neither has a record
    // both there with the same content: only the old one goes
    const PhotoRef c{L"C:\\x\\A\\p3.ARW", 10, 5}, d{L"C:\\x\\B\\p3.ARW", 10, 5};
    s.save(record(c));
    s.save(record(d));
    s.flush();
    CHECK(s.rekey(c, d));
    CHECK(!fs::exists(dir / (photo_key(c) + ".json")));
    CHECK(fs::exists(dir / (photo_key(d) + ".json")));
    // both there, content differs: logic_error, both files as they were
    const PhotoRef e{L"C:\\x\\A\\p4.ARW", 10, 5}, f{L"C:\\x\\B\\p4.ARW", 10, 5};
    s.save(record(e));
    s.save(record(f, 0.9));
    s.flush();
    const std::string be = bytes_of(dir / (photo_key(e) + ".json")), bf = bytes_of(dir / (photo_key(f) + ".json"));
    bool threw = false;
    try {
        s.rekey(e, f);
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(bytes_of(dir / (photo_key(e) + ".json")) == be);
    CHECK(bytes_of(dir / (photo_key(f) + ".json")) == bf);
}

void test_edits_rekey_queue(const fs::path& root) {
    const fs::path dir = root / L"edits_queue";
    EditStore s(dir);
    const PhotoRef a{L"C:\\x\\A\\q.ARW", 10, 5}, b{L"C:\\x\\B\\q.ARW", 10, 5};
    s.save(record(a, 0.1));
    s.flush();
    s.save(record(a, 0.7));   // queued: rekey's own flush writes it to a's file first, so this checks the outcome (the queue branch is not reached)
    CHECK(s.rekey(a, b));
    const auto r = s.load(b);
    CHECK(r && r->steps.size() == 3 && r->steps[0].settings.exposure_ev == 0.7);
    CHECK(json_of(dir / (photo_key(b) + ".json")).at("steps").at(0).at("d").at("exposure_ev") == 0.7);
    CHECK(!fs::exists(dir / (photo_key(a) + ".json")));
}

void test_journal_rekey(const fs::path& root) {
    const fs::path lib = root / L"journal" / L"library";
    fs::create_directories(lib);
    LibraryJournal j(lib / L"steps.json");
    const PhotoRef a{L"C:\\x\\A\\j1.ARW", 10, 5}, a2{L"C:\\x\\A\\j2.ARW", 11, 6}, d{L"C:\\x\\A\\j9.ARW", 12, 7};
    const PhotoRef b{L"C:\\x\\B\\j1.ARW", 10, 5}, b2{L"C:\\x\\B\\j2.ARW", 11, 6};
    const auto add = [&](std::string kind, std::vector<PhotoRef> ps, std::string x = {}, std::vector<std::string> data = {}) {
        return j.add(j.reserve_id(), std::move(kind), std::move(ps), std::move(x), std::move(data));
    };
    const uint64_t paste = add("paste", {a, a2});
    const uint64_t meta = add("meta", {a});
    const uint64_t coll = add("collection", {a2}, collection_membership_x(1, "take"));
    const uint64_t md = add("metadata", {a}, metadata_group_x_keywords(), {metadata_step_data({}, {})});
    const uint64_t vc = add("virtual_copy", {copy_of(a, 1)}, copy_group_x("create"));
    const uint64_t other = add("meta", {d});
    j.moved(-1);   // one undone group: rekeyed too
    const std::string steps = bytes_of(lib / L"steps.json"), other_file = bytes_of(lib / L"steps" / (std::to_wstring(other) + L".json"));
    const size_t n = j.rekey({{a, b}, {copy_of(a, 1), copy_of(b, 1)}, {a2, b2}});
    CHECK(n == 6);
    CHECK(group_photos(j, paste) == std::vector<PhotoRef>{b, b2});
    CHECK(group_photos(j, meta) == std::vector<PhotoRef>{b});
    CHECK(group_photos(j, coll) == std::vector<PhotoRef>{b2});
    CHECK(group_photos(j, md) == std::vector<PhotoRef>{b});
    CHECK(j.data_of(md)->size() == 1);
    CHECK(group_photos(j, vc) == std::vector<PhotoRef>{copy_of(b, 1)});
    CHECK(bytes_of(lib / L"steps.json") == steps);   // the position and the groups as they were
    CHECK(bytes_of(lib / L"steps" / (std::to_wstring(other) + L".json")) == other_file);
    CHECK(j.position() == 5 && j.size() == 6);
    CHECK(j.rekey({{a, b}, {a2, b2}}) == 0);   // again-safe
    // reopened: what is on disk
    LibraryJournal again(lib / L"steps.json");
    CHECK(group_photos(again, paste) == std::vector<PhotoRef>{b, b2});
    // a group held in memory only
    LibraryJournal mem{fs::path{}};
    const uint64_t g = mem.add(mem.reserve_id(), "paste", {a, d});
    CHECK(mem.rekey({{a, b}}) == 1);
    CHECK(group_photos(mem, g) == std::vector<PhotoRef>{b, d});
    // I2: a version-1 steps.json holds its groups in memory; a file-backed rekey writes them before it returns
    const fs::path lib1 = root / L"journal_v1" / L"library";
    fs::create_directories(lib1);
    const auto ref = [](const PhotoRef& p) { return Json{{"p", narrow(p.path.wstring())}, {"s", p.size}, {"m", p.mtime_ms}}; };
    put(lib1 / L"steps.json", Json{{"version", 1}, {"position", 1}, {"groups", Json::array({Json{{"id", 1}, {"kind", "paste"}, {"photos", Json::array({ref(a), ref(d)})}}})}}.dump());
    {
        LibraryJournal v1(lib1 / L"steps.json");
        CHECK(v1.rekey({{a, b}}) == 1);
    }
    LibraryJournal v1_again(lib1 / L"steps.json");
    CHECK(group_photos(v1_again, 1) == std::vector<PhotoRef>{b, d});
    CHECK(json_of(lib1 / L"steps.json").at("version") == 2);
    CHECK(fs::exists(lib1 / L"steps" / L"1.json"));
}

void test_metadata_rekey(const fs::path& root) {
    const fs::path file = root / L"metadata" / L"metadata.json";
    MetadataStore s(file);
    PhotoMetadata m;
    m.keywords = {L"Kyoto"};
    m.fields[size_t(MetaField::Title)] = L"Gate";
    const fs::path a = here(L"C:\\x\\A\\m.ARW"), b = here(L"C:\\x\\B\\m.ARW"), c = here(L"C:\\x\\A\\n.ARW");
    s.set({{a, m}, {c, m}});
    s.rekey({{a, b}});
    CHECK(s.get(b) == m);
    CHECK(s.get(a).empty());
    const Json j = json_of(file);
    CHECK(!j.at("photos").contains(narrow(a.wstring())));
    CHECK(j.at("photos").contains(narrow(b.wstring())));
    const std::string bytes = bytes_of(file);
    const auto t = fs::last_write_time(file);
    s.rekey({{a, b}});   // again: nothing written
    CHECK(bytes_of(file) == bytes && fs::last_write_time(file) == t);
    PhotoMetadata other;
    other.keywords = {L"Osaka"};
    s.set({{a, other}});
    bool threw = false;
    try {
        s.rekey({{a, b}});
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(s.get(a) == other && s.get(b) == m);
}

void test_collections_rekey(const fs::path& root) {
    const fs::path file = root / L"collections" / L"collections.json";
    CollectionStore s(file);
    const PhotoRef a{here(L"C:\\x\\A\\c.ARW"), 1, 1}, d{here(L"C:\\x\\A\\d.ARW"), 1, 1}, b{here(L"C:\\x\\B\\c.ARW"), 1, 1};
    const uint64_t plain = s.create(L"Trip", {member_path(d), member_path(a), member_path(copy_of(a, 2))});
    SmartRules rules;
    rules.rules.push_back(SmartRule{RuleField::Keyword, RuleOp::Contains, L"Kyoto"});
    const uint64_t smart = s.create_smart(L"Smart", rules);
    const Collection smart_before = *s.find(smart);
    s.rekey({{member_path(a), member_path(b)}, {member_path(copy_of(a, 2)), member_path(copy_of(b, 2))}});
    CHECK(s.find(plain)->photos == (std::vector<fs::path>{member_path(d), member_path(b), member_path(copy_of(b, 2))}));
    CHECK(*s.find(smart) == smart_before);
    CollectionStore again(file);
    CHECK(again.find(plain)->photos == s.find(plain)->photos);
    const std::string bytes = bytes_of(file);
    s.rekey({{member_path(a), member_path(b)}});   // again-safe, nothing written
    CHECK(bytes_of(file) == bytes);
    s.add(plain, {member_path(a)});
    bool threw = false;
    try {
        s.rekey({{member_path(a), member_path(b)}});   // both in one collection
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_last_import_rekey(const fs::path& root) {
    const fs::path file = root / L"last_import" / L"last_import.json";
    const PhotoRef a{here(L"C:\\x\\A\\i.ARW"), 1, 1}, d{here(L"C:\\x\\A\\k.ARW"), 1, 1}, b{here(L"C:\\x\\B\\i.ARW"), 1, 1};
    write_last_import(file, {a, copy_of(a, 1), d});
    rekey_last_import(file, {{member_path(a), member_path(b)}, {member_path(copy_of(a, 1)), member_path(copy_of(b, 1))}});
    CHECK(read_last_import(file) == (std::vector<fs::path>{member_path(b), member_path(copy_of(b, 1)), member_path(d)}));
    const fs::path none = root / L"last_import" / L"none.json";
    rekey_last_import(none, {{member_path(a), member_path(b)}});
    CHECK(!fs::exists(none));
    const fs::path newer = root / L"last_import" / L"newer.json";
    put(newer, "{\"version\":2,\"photos\":[\"C:\\\\x\\\\A\\\\i.ARW\"]}\n");
    const std::string bytes = bytes_of(newer);
    rekey_last_import(newer, {{member_path(a), member_path(b)}});
    CHECK(bytes_of(newer) == bytes);
}

void test_catalog_relink(const fs::path& root) {
    Fx f(root, L"catalog_relink");
    const PhotoRef a = make_photo(f.photos / L"A" / L"z1.ARW", "a"), d = make_photo(f.photos / L"A" / L"a0.ARW", "d");
    f.cat->add_photos({a, d});
    const PhotoRef b = f.move(a, L"B");
    f.cat->relink({{a, b, false}});
    CHECK(f.cat->photos() == (std::vector<PhotoRef>{d, b}));   // folder A before folder B
    CHECK(json_of(f.cat_dir / L"library" / L"photos.json").at("version") == 1);
    f.cat->relink({{a, b, false}});   // again: nothing
    CHECK(f.cat->photos().size() == 2);
    // copies follow; version 2 while a copy is listed
    const PhotoRef e = make_photo(f.photos / L"A" / L"e.ARW", "e");
    f.cat->add_photos({e, copy_of(e, 1), copy_of(e, 2)});
    const PhotoRef e2 = f.move(e, L"B");
    f.cat->relink({{e, e2, false}, {copy_of(e, 1), copy_of(e2, 1), false}, {copy_of(e, 2), copy_of(e2, 2), false}});
    CHECK(f.cat->photos() == (std::vector<PhotoRef>{d, e2, copy_of(e2, 1), copy_of(e2, 2), b}));   // B\e before B\z1
    CHECK(json_of(f.cat_dir / L"library" / L"photos.json").at("version") == 2);
    // merge: the untouched entry of the found file goes, the missing one takes its path
    const PhotoRef m = make_photo(f.photos / L"A" / L"m.ARW", "m"), c = make_photo(f.photos / L"C" / L"m.ARW", "m");
    f.cat->add_photos({m, c});
    fs::remove(m.path);   // the test's own file: "missing"
    f.cat->relink({{m, c, true}});
    size_t at_c = 0, at_m = 0;
    for (const PhotoRef& p : f.cat->photos()) at_c += p.path == c.path, at_m += p.path == m.path;
    CHECK(at_c == 1 && at_m == 0);
    f.cat->relink({{m, c, true}});   // again: the relinked entry stays
    at_c = 0;
    for (const PhotoRef& p : f.cat->photos()) at_c += p.path == c.path;
    CHECK(at_c == 1);
}

// ---- the whole relink ----

struct Scene {
    PhotoRef a1, a2, a3, d;          // masters before (a1 has copies 1 and 2); d is never relinked
    PhotoRef b1, b2, b3;             // where a1..a3 went
    uint64_t paste = 0, coll_take = 0, md = 0, other = 0, coll = 0;
    std::vector<RelinkPair> pairs;
};

// The full case, the same bytes each time it is built at the same place (fixed photo times, the same steps)
Scene build(Fx& f) {
    Scene s;
    s.a1 = make_photo(f.photos / L"A" / L"one.ARW", "photo one");
    s.a2 = make_photo(f.photos / L"A" / L"two.ARW", "photo two!");
    s.a3 = make_photo(f.photos / L"A" / L"three.JPG", "photo three");
    s.d = make_photo(f.photos / L"A" / L"stay.ARW", "stays");
    f.cat->add_photos({s.a1, copy_of(s.a1, 1), copy_of(s.a1, 2), s.a2, s.a3, s.d});
    for (const PhotoRef& p : {s.a1, copy_of(s.a1, 1), copy_of(s.a1, 2), s.a2, s.a3}) f.edits->save(record(p));
    f.edits->flush();
    RecordAccess acc = access_of(*f.edits);
    RenderSettings source;
    source.auto_exposure = false;
    source.exposure_ev = 1.25;
    const uint64_t lib = f.journal->reserve_id();
    const GroupResult pasted = apply_paste(acc, {s.a1, s.a2}, source, CopyMask(1), lib, fresh, Clock::now());
    f.edits->flush();
    s.paste = f.journal->add(lib, "paste", pasted.photos);
    PhotoMetadata m;
    m.keywords = {L"Kyoto", L"Gate"};
    f.meta->set({{s.a1.path, m}});
    s.md = f.group("metadata", {s.a3}, metadata_group_x_keywords(), {metadata_step_data(m, {})});   // keywords taken off a3 (a3 has none now)
    s.coll = f.colls->create(L"Trip", {member_path(s.a2), member_path(copy_of(s.a1, 1)), member_path(s.a3)});
    f.colls->take(s.coll, {member_path(s.a3)});   // the "take" group below: a3 out again
    s.coll_take = f.group("collection", {s.a3}, collection_membership_x(s.coll, "take"));
    f.group("virtual_copy", {copy_of(s.a1, 1), copy_of(s.a1, 2)}, copy_group_x("create"));
    s.other = f.group("meta", {s.d});
    write_last_import(f.last_import(), {s.a1, copy_of(s.a1, 1), s.a3});
    s.b1 = f.move(s.a1, L"B");
    s.b2 = f.move(s.a2, L"B");
    s.b3 = f.move(s.a3, L"B");
    s.pairs = with_copy_pairs({{s.a1, s.b1, false}, {s.a2, s.b2, false}, {s.a3, s.b3, false}}, f.cat->photos());
    return s;
}

// R10's checks of the finished relink
void check_applied(Fx& f, const Scene& s) {
    for (const auto& [from, to] : {std::pair{s.a1, s.b1}, std::pair{copy_of(s.a1, 1), copy_of(s.b1, 1)}, std::pair{copy_of(s.a1, 2), copy_of(s.b1, 2)},
                                   std::pair{s.a2, s.b2}, std::pair{s.a3, s.b3}}) {
        CHECK(!fs::exists(f.cat->edits_dir() / (photo_key(from) + ".json")));
        CHECK(f.edits->load(to).has_value());
    }
    CHECK(group_photos(*f.journal, s.paste) == (std::vector<PhotoRef>{s.b1, s.b2}));
    CHECK(group_photos(*f.journal, s.coll_take) == std::vector<PhotoRef>{s.b3});
    CHECK(group_photos(*f.journal, s.other) == std::vector<PhotoRef>{s.d});
    CHECK(f.meta->get(s.b1.path).keywords.size() == 2);
    CHECK(f.meta->get(s.a1.path).empty());
    CHECK(f.colls->find(s.coll)->photos == (std::vector<fs::path>{member_path(s.b2), member_path(copy_of(s.b1, 1))}));
    CHECK(read_last_import(f.last_import()) == (std::vector<fs::path>{member_path(s.b1), member_path(copy_of(s.b1, 1)), member_path(s.b3)}));
    CHECK(f.cat->photos() == (std::vector<PhotoRef>{s.d, s.b1, copy_of(s.b1, 1), copy_of(s.b1, 2), s.b3, s.b2}));
    CHECK(!fs::exists(f.intent()));
}

// apply_all's end state, the files of the catalog folder (built once, compared by the crash tests)
std::map<std::wstring, std::string> g_applied;

void test_apply_all(const fs::path& root) {
    Fx f(root, L"apply");
    const Scene s = build(f);
    const size_t groups = f.journal->size(), position = f.journal->position();
    const std::string steps = bytes_of(f.cat_dir / L"library" / L"steps.json");
    const std::string seen = current_settings(*f.edits, s.a1), seen_copy = current_settings(*f.edits, copy_of(s.a1, 2));
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    CHECK(c.skipped.empty());
    CHECK(c.go.size() == 5);
    relink_catalog(c.go, st);
    CHECK(photo_tree(f.photos) == tree);   // Review Focus 5
    check_applied(f, s);
    CHECK(f.journal->size() == groups && f.journal->position() == position);   // R12
    CHECK(bytes_of(f.cat_dir / L"library" / L"steps.json") == steps);
    // same_picture (Review Focus 4): the settings now, grain and leak seeds included
    CHECK(current_settings(*f.edits, s.b1) == seen);
    CHECK(current_settings(*f.edits, copy_of(s.b1, 2)) == seen_copy);
    CHECK(f.edits->load(s.b1)->start.grain_seed == 987654u);
    f.reopen();
    check_applied(f, s);
    f.close();
    g_applied = catalog_files(f.cat_dir);
}

void test_older_paste_after_relink(const fs::path& root) {
    Fx f(root, L"older_paste");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    const auto tree = photo_tree(f.photos);
    relink_catalog(check_relink(s.pairs, st).go, st);
    CHECK(photo_tree(f.photos) == tree);
    RecordAccess acc = access_of(*f.edits);
    const size_t pos = f.edits->load(s.b1)->position;
    LibraryGroup g = *f.journal->find(s.paste);
    g.photos = group_photos(*f.journal, s.paste);
    const GroupResult u = undo_group(acc, g);
    CHECK(u.changed == 2 && u.skipped == 0);
    CHECK(f.edits->load(s.b1)->position == pos - 1);
    CHECK(redo_group(acc, g).changed == 2);
    CHECK(f.edits->load(s.b1)->position == pos);
    f.edits->flush();
    CHECK(!fs::exists(f.cat->edits_dir() / (photo_key(s.a1) + ".json")));
    CHECK(!fs::exists(f.cat->edits_dir() / (photo_key(s.a2) + ".json")));
}

void test_older_collection_after_relink(const fs::path& root) {
    Fx f(root, L"older_collection");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    const auto tree = photo_tree(f.photos);
    relink_catalog(check_relink(s.pairs, st).go, st);
    CHECK(photo_tree(f.photos) == tree);
    const GroupResult u = undo_collection_group(*f.colls, *f.journal->find(s.coll_take), group_photos(*f.journal, s.coll_take));
    CHECK(u.changed == 1);
    const auto& ps = f.colls->find(s.coll)->photos;
    CHECK(std::ranges::find(ps, member_path(s.b3)) != ps.end());
    CHECK(std::ranges::find(ps, member_path(s.a3)) == ps.end());
}

void test_older_metadata_after_relink(const fs::path& root) {
    Fx f(root, L"older_metadata");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    const auto tree = photo_tree(f.photos);
    relink_catalog(check_relink(s.pairs, st).go, st);
    CHECK(photo_tree(f.photos) == tree);
    const GroupResult u = walk_metadata_group(*f.meta, group_photos(*f.journal, s.md), f.journal->data_of(s.md).value(), true);
    CHECK(u.changed == 1);
    CHECK(f.meta->get(s.b3.path).keywords.size() == 2);
    const Json j = json_of(f.cat->metadata_file());
    CHECK(!j.at("photos").contains(narrow(s.a3.path.wstring())));
    CHECK(!j.at("photos").contains(narrow(s.a1.path.wstring())));
}

void test_merge_apply(const fs::path& root) {
    Fx f(root, L"merge");
    const PhotoRef m = make_photo(f.photos / L"A" / L"m.ARW", "same shot");
    f.cat->add_photos({m});
    f.edits->save(record(m));
    f.edits->flush();
    PhotoMetadata md;
    md.keywords = {L"Kept"};
    f.meta->set({{m.path, md}});
    const uint64_t coll = f.colls->create(L"Mine", {member_path(m)});
    const PhotoRef c = f.move(m, L"C");
    f.cat->add_photos({c});   // the found file was added by itself, untouched
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck chk = check_relink(with_copy_pairs({{m, c, true}}, f.cat->photos()), st);
    CHECK(chk.skipped.empty() && chk.go.size() == 1);
    relink_catalog(chk.go, st);
    CHECK(photo_tree(f.photos) == tree);
    CHECK(f.cat->photos() == std::vector<PhotoRef>{c});
    const auto r = f.edits->load(c);
    CHECK(r && r->start_meta.rating == 3);
    CHECK(f.meta->get(c.path) == md);
    CHECK(f.colls->find(coll)->photos == std::vector<fs::path>{member_path(c)});
}

void test_check_preconditions(const fs::path& root) {
    Fx f(root, L"check");
    const auto master = [&](const wchar_t* name) {
        const PhotoRef a = make_photo(f.photos / L"A" / name, narrow(name));
        f.cat->add_photos({a, copy_of(a, 1)});
        return a;
    };
    const PhotoRef ok = master(L"ok.ARW"), rec = master(L"rec.ARW"), listed = master(L"listed.ARW"), md = master(L"md.ARW"), col = master(L"col.ARW"),
                   gone = master(L"gone.ARW"), unlisted = make_photo(f.photos / L"A" / L"unlisted.ARW", "u");
    std::vector<RelinkMatch> matches;
    std::map<std::wstring, PhotoRef> to;
    for (const PhotoRef& a : {ok, rec, listed, md, col, gone, unlisted}) {
        to[a.path.filename().wstring()] = f.move(a, L"B");
        matches.push_back({a, to[a.path.filename().wstring()], false});
    }
    f.edits->save(record(to[L"rec.ARW"]));
    f.edits->flush();
    f.cat->add_photos({to[L"listed.ARW"]});
    PhotoMetadata m;
    m.keywords = {L"x"};
    f.meta->set({{to[L"md.ARW"].path, m}});
    f.colls->create(L"C", {member_path(copy_of(to[L"col.ARW"], 1))});   // a copy's membership counts too
    fs::remove(to[L"gone.ARW"].path);
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(with_copy_pairs(matches, f.cat->photos()), st);
    CHECK(photo_tree(f.photos) == tree);
    CHECK(c.go.size() == 2);   // ok and its copy
    for (const RelinkPair& p : c.go) CHECK(p.from.path == ok.path);
    const auto why = [&](const PhotoRef& a) {
        std::vector<RelinkSkipWhy> w;
        for (const RelinkSkip& k : c.skipped)
            if (k.from.path == a.path) w.push_back(k.why);
        return w;
    };
    CHECK(why(rec) == (std::vector<RelinkSkipWhy>{RelinkSkipWhy::ToHasRecord, RelinkSkipWhy::ToHasRecord}));
    CHECK(why(listed) == (std::vector<RelinkSkipWhy>{RelinkSkipWhy::ToListed, RelinkSkipWhy::ToListed}));
    CHECK(why(md) == (std::vector<RelinkSkipWhy>{RelinkSkipWhy::ToHasMetadata, RelinkSkipWhy::ToHasMetadata}));
    CHECK(why(col) == (std::vector<RelinkSkipWhy>{RelinkSkipWhy::ToInCollection, RelinkSkipWhy::ToInCollection}));
    CHECK(why(gone) == (std::vector<RelinkSkipWhy>{RelinkSkipWhy::ToGone, RelinkSkipWhy::ToGone}));
    CHECK(why(unlisted) == std::vector<RelinkSkipWhy>{RelinkSkipWhy::FromNotListed});
    // a record of `from` that cannot be read would stop the change half way: skipped
    const PhotoRef bad = master(L"bad.ARW");
    put(f.cat->edits_dir() / (photo_key(bad) + ".json"), "{broken");
    const PhotoRef bad_to = f.move(bad, L"B");
    const auto tree2 = photo_tree(f.photos);
    const RelinkCheck c2 = check_relink(with_copy_pairs({{bad, bad_to, false}}, f.cat->photos()), st);
    CHECK(c2.go.empty() && c2.skipped.size() == 2 && c2.skipped[0].why == RelinkSkipWhy::FromRecordUnreadable);
    CHECK(photo_tree(f.photos) == tree2);
}

// I1: two masters found at one file: the first goes, the later one is skipped; never one key twice
void test_batch_same_to(const fs::path& root) {
    Fx f(root, L"batch_same_to");
    const PhotoRef x1 = make_photo(f.photos / L"A" / L"dup.ARW", "one shot"), x2 = make_photo(f.photos / L"A2" / L"dup.ARW", "one shot");
    f.cat->add_photos({x1, copy_of(x1, 1), x2});
    for (const PhotoRef& p : {x1, copy_of(x1, 1), x2}) f.edits->save(record(p, p == x2 ? 0.6 : 0.1));
    f.edits->flush();
    const PhotoRef to = f.move(x1, L"B");
    fs::remove(x2.path);   // the test's own file: "missing" as well
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(with_copy_pairs({{x1, to, false}, {x2, to, false}}, f.cat->photos()), st);
    CHECK(c.go.size() == 2);   // x1 and its copy
    for (const RelinkPair& p : c.go) CHECK(p.from.path == x1.path);
    CHECK(c.skipped.size() == 1 && c.skipped[0].from == x2 && c.skipped[0].why == RelinkSkipWhy::ToInBatch);
    // a `to` that another pair moves away, and the same `from` twice
    const PhotoRef y = make_photo(f.photos / L"B" / L"y.ARW", "y");   // B is there already: the folder list stays as it was
    const RelinkCheck c2 = check_relink({{x2, x1, false}, {x1, to, false}}, st);
    CHECK(c2.go.size() == 1 && c2.go[0].from == x1 && c2.skipped.size() == 1 && c2.skipped[0].why == RelinkSkipWhy::ToInBatch);
    const RelinkCheck c3 = check_relink({{x1, to, false}, {x1, y, false}}, st);
    CHECK(c3.go.empty() && c3.skipped.size() == 2);
    fs::remove(y.path);
    relink_catalog(c.go, st);
    CHECK(photo_tree(f.photos) == tree);
    CHECK(!finish_relink(st).has_value());   // nothing left to finish
    f.reopen();
    size_t at_to = 0;
    for (const PhotoRef& p : f.cat->photos()) at_to += p == to;
    CHECK(at_to == 1);
    CHECK(f.cat->photos().size() == 3);
    CHECK(f.edits->load(to).has_value() && f.edits->load(x2).has_value());
    CHECK(f.edits->load(to)->steps[0].settings.exposure_ev == 0.1);
}

// I3: a relink whose stage failed is finished before the next one starts; while it cannot be, the next one changes nothing
void test_pending_intent_first(const fs::path& root) {
    Fx f(root, L"pending");
    const Scene s = build(f);
    const PhotoRef bd = f.move(s.d, L"B");
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    const fs::path md = f.cat->metadata_file();
    fs::permissions(md, fs::perms::owner_write, fs::perm_options::remove);   // stage 4 cannot write: records moved, catalog not
    bool threw = false;
    try {
        relink_catalog(c.go, st);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(fs::exists(f.intent()));
    const std::string intent = bytes_of(f.intent());
    // the next relink (checked before the old one is finished, as the window does) while the old one still cannot finish: refused, nothing changed
    const RelinkCheck c2 = check_relink({{s.d, bd, false}}, st);
    CHECK(c2.go.size() == 1);
    f.edits->flush();
    const auto before = catalog_files(f.cat_dir);
    threw = false;
    try {
        relink_catalog(c2.go, st);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    f.edits->flush();
    CHECK(catalog_files(f.cat_dir) == before);
    CHECK(bytes_of(f.intent()) == intent);
    // writable again: the old relink is finished first, then the new one
    fs::permissions(md, fs::perms::owner_write, fs::perm_options::add);
    relink_catalog(c2.go, st);
    CHECK(photo_tree(f.photos) == tree);
    CHECK(!fs::exists(f.intent()));
    f.reopen();
    const std::vector<PhotoRef> listed = f.cat->photos();
    CHECK(listed.size() == 6);
    for (const auto& [from, to] : {std::pair{s.a1, s.b1}, std::pair{copy_of(s.a1, 1), copy_of(s.b1, 1)}, std::pair{copy_of(s.a1, 2), copy_of(s.b1, 2)},
                                   std::pair{s.a2, s.b2}, std::pair{s.a3, s.b3}, std::pair{s.d, bd}}) {
        CHECK(std::ranges::find(listed, to) != listed.end());   // not stranded: the catalog lists the key the edits sit under
        CHECK(std::ranges::find(listed, from) == listed.end());
        if (from != s.d) CHECK(f.edits->load(to).has_value());
    }
    CHECK(f.meta->get(s.b1.path).keywords.size() == 2);
    CHECK(group_photos(*f.journal, s.other) == std::vector<PhotoRef>{bd});
}

// M2: an intent left after the catalog was written, and `from` listed again before the next open: the replay lists no photo twice
void test_replay_relisted(const fs::path& root) {
    Fx f(root, L"replay");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    try {
        relink_catalog(c.go, st, {[](int stage) {
                            if (stage == 5) throw std::runtime_error("crash");   // after the commit, before the intent goes
                        }});
    } catch (const std::runtime_error&) {
    }
    CHECK(fs::exists(f.intent()));
    const PhotoRef back = make_photo(s.a2.path, "photo two!");   // the person put a copy of the file back and added it again
    CHECK(back == s.a2);
    f.cat->add_photos({back});
    const auto tree = photo_tree(f.photos);
    f.reopen();
    RelinkStores again = f.stores();
    CHECK(finish_relink(again) == std::optional<std::wstring>(L""));
    CHECK(photo_tree(f.photos) == tree);
    size_t at_a2 = 0, at_b2 = 0;
    for (const PhotoRef& p : f.cat->photos()) at_a2 += p == s.a2, at_b2 += p == s.b2;
    CHECK(at_a2 == 1 && at_b2 == 1);
    CHECK(f.cat->photos().size() == 7);
    CHECK(f.edits->load(s.b2).has_value());
}

void test_crash_each_stage(const fs::path& root) {
    CHECK(g_applied.size() > 10);   // apply_all's end state was taken
    for (int k = 1; k <= 5; ++k) {
        Fx f(root, L"apply");   // the same place as apply_all: the same bytes
        const Scene s = build(f);
        RelinkStores st = f.stores();
        const RelinkCheck c = check_relink(s.pairs, st);
        const auto tree = photo_tree(f.photos);
        bool threw = false;
        try {
            relink_catalog(c.go, st, {[k](int stage) {
                                if (stage == k) throw std::runtime_error("crash");
                            }});
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(fs::exists(f.intent()));
        f.reopen();   // every store new: the memory is gone
        RelinkStores again = f.stores();
        CHECK(finish_relink(again) == std::optional<std::wstring>(L""));
        check_applied(f, s);
        CHECK(photo_tree(f.photos) == tree);
        f.close();
        const auto files = catalog_files(f.cat_dir);
        CHECK(files == g_applied);
        if (files != g_applied) {
            std::fprintf(stderr, "crash after stage %d:\n", k);
            report_diff(g_applied, files);
        }
    }
}

void test_crash_in_finish(const fs::path& root) {
    Fx f(root, L"apply");
    const Scene s = build(f);
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    try {
        relink_catalog(c.go, st, {[](int stage) {
                            if (stage == 3) throw std::runtime_error("crash");
                        }});
    } catch (const std::runtime_error&) {
    }
    f.reopen();
    RelinkStores st2 = f.stores();
    bool threw = false;
    try {
        finish_relink(st2, {[](int stage) {
                          if (stage == 4) throw std::runtime_error("crash again");
                      }});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(fs::exists(f.intent()));
    f.reopen();
    RelinkStores st3 = f.stores();
    CHECK(finish_relink(st3) == std::optional<std::wstring>(L""));
    CHECK(!finish_relink(st3).has_value());   // no intent any more
    CHECK(photo_tree(f.photos) == tree);
    f.close();
    CHECK(catalog_files(f.cat_dir) == g_applied);
}

void test_intent_unreadable(const fs::path& root) {
    Fx f(root, L"intent_bad");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    for (const std::string& text : {std::string("{broken"), std::string("{\"version\":2,\"pairs\":[]}\n"),
                                   std::string("{\"version\":1,\"pairs\":[{\"from\":{\"p\":\"x\"}}]}\n")}) {
        put(f.intent(), text);
        f.edits->flush();
        const auto before = catalog_files(f.cat_dir);
        const auto r = finish_relink(st);
        CHECK(r.has_value() && !r->empty());
        f.edits->flush();
        CHECK(catalog_files(f.cat_dir) == before);
    }
    CHECK(f.cat->photos().size() == 6 && f.cat->photos()[0] == s.a1);
}

void test_write_fails(const fs::path& root) {
    Fx f(root, L"apply");
    const Scene s = build(f);
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    const fs::path md = f.cat->metadata_file();
    fs::permissions(md, fs::perms::owner_write, fs::perm_options::remove);   // the read-only attribute: stage 4 cannot write it
    bool threw = false;
    try {
        relink_catalog(c.go, st);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(fs::exists(f.intent()));
    CHECK(f.meta->get(s.a1.path).keywords.size() == 2);   // rolled back in memory
    fs::permissions(md, fs::perms::owner_write, fs::perm_options::add);
    CHECK(finish_relink(st) == std::optional<std::wstring>(L""));
    check_applied(f, s);
    CHECK(photo_tree(f.photos) == tree);
    f.close();
    CHECK(catalog_files(f.cat_dir) == g_applied);
}

void test_caches_rename(const fs::path& root) {
    const fs::path previews = root / L"caches" / L"previews";
    const fs::path outside = root / L"caches" / L"outside.jpg";
    put(previews / L"aa" / L"1111.jpg", "thumb");
    put(previews / L"film" / L"cc" / L"2222.jpg", "film");
    put(previews / L"standard" / L"dd" / L"3333_x.otp", "standard");
    put(previews / L"aa" / L"4444.jpg", "old");
    put(previews / L"bb" / L"5555.jpg", "there already");
    put(previews / L"aa" / L"6666.jpg", "stays");
    put(outside, "outside");
    const size_t n = rename_caches(previews, {
        {previews / L"aa" / L"1111.jpg", previews / L"ee" / L"9999.jpg"},   // C6: a 2-character folder that is not there yet
        {previews / L"film" / L"cc" / L"2222.jpg", previews / L"film" / L"ff" / L"8888.jpg"},
        {previews / L"standard" / L"dd" / L"3333_x.otp", previews / L"standard" / L"dd" / L"7777_y.otp"},
        {previews / L"aa" / L"4444.jpg", previews / L"bb" / L"5555.jpg"},   // the new name is there: skipped
        {previews / L"aa" / L"0000.jpg", previews / L"aa" / L"0001.jpg"},   // no old file
        {outside, previews / L"aa" / L"out.jpg"},                           // outside previews
        {previews / L"aa" / L"6666.jpg", root / L"caches" / L"moved.jpg"},
        {previews / L"aa" / L"6666.jpg", previews / L"aa" / L".." / L".." / L"escaped.jpg"},
    });
    CHECK(n == 3);
    CHECK(bytes_of(previews / L"ee" / L"9999.jpg") == "thumb" && !fs::exists(previews / L"aa" / L"1111.jpg"));
    CHECK(bytes_of(previews / L"film" / L"ff" / L"8888.jpg") == "film");
    CHECK(bytes_of(previews / L"standard" / L"dd" / L"7777_y.otp") == "standard");
    CHECK(bytes_of(previews / L"aa" / L"4444.jpg") == "old" && bytes_of(previews / L"bb" / L"5555.jpg") == "there already");
    CHECK(bytes_of(outside) == "outside" && !fs::exists(previews / L"aa" / L"out.jpg"));
    CHECK(bytes_of(previews / L"aa" / L"6666.jpg") == "stays");
    CHECK(!fs::exists(root / L"caches" / L"moved.jpg") && !fs::exists(root / L"escaped.jpg"));
}

// plan 28 task 3 (R15): a file another program changed (the same path, a new size and time): the record and the journal's entries follow its key; a new key
// that has a record already moves nothing (the window checks that first and says so; the store itself refuses with logic_error)
void test_changed_file_follows(const fs::path& root) {
    const fs::path dir = root / L"changed_file";
    fs::create_directories(dir / L"library");
    EditStore s(dir / L"edits");
    LibraryJournal j(dir / L"library" / L"steps.json");
    const PhotoRef old_a{L"C:\\x\\A\\same.ARW", 1000, 1700000000000}, new_a{L"C:\\x\\A\\same.ARW", 1300, 1700000005000};
    const PhotoRef old_c = copy_of(old_a, 1), new_c = copy_of(new_a, 1);
    s.save(record(old_a));
    s.save(record(old_c, 0.5));
    s.flush();
    const uint64_t g = j.add(j.reserve_id(), "paste", {old_a, old_c});
    const Json before = json_of(dir / L"edits" / (photo_key(old_a) + ".json"));
    CHECK(s.rekey(old_a, new_a));
    CHECK(s.rekey(old_c, new_c));
    CHECK(j.rekey({{old_a, new_a}, {old_c, new_c}}) == 2);
    const auto r = s.load(new_a);
    CHECK(r && r->photo == new_a && r->steps.size() == 3 && r->start_meta.rating == 3);
    CHECK(without_key_fields(json_of(dir / L"edits" / (photo_key(new_a) + ".json"))) == without_key_fields(before));
    CHECK(!s.load(old_a) && !s.load(old_c) && s.load(new_c));
    CHECK(group_photos(j, g) == std::vector<PhotoRef>{new_a, new_c});
    // the new key has a record of its own (another version of the file's edits): nothing moves, the store says so
    const PhotoRef old_b{L"C:\\x\\A\\other.ARW", 1000, 1700000000000}, new_b{L"C:\\x\\A\\other.ARW", 1300, 1700000005000};
    s.save(record(old_b));
    s.save(record(new_b, 0.9));
    s.flush();
    const std::string bo = bytes_of(dir / L"edits" / (photo_key(old_b) + ".json")), bn = bytes_of(dir / L"edits" / (photo_key(new_b) + ".json"));
    bool threw = false;
    try {
        s.rekey(old_b, new_b);
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(bytes_of(dir / L"edits" / (photo_key(old_b) + ".json")) == bo && bytes_of(dir / L"edits" / (photo_key(new_b) + ".json")) == bn);
}

// final review I4 (gui_undo is not run): R15's rekey in refresh_listed, then the undo and redo of the older paste group on the new key, as the grid's Ctrl+Z / Ctrl+Y
void test_changed_file_undo(const fs::path& root) {
    const fs::path dir = root / L"changed_file_undo";
    fs::create_directories(dir / L"library");
    EditStore s(dir / L"edits");
    LibraryJournal j(dir / L"library" / L"steps.json");
    const PhotoRef old_a{L"C:\\x\\A\\u.ARW", 1000, 1700000000000}, new_a{L"C:\\x\\A\\u.ARW", 1300, 1700000005000};
    s.save(record(old_a));
    s.flush();
    RecordAccess acc = access_of(s);
    RenderSettings source;
    source.auto_exposure = false;
    source.exposure_ev = 1.5;
    const uint64_t lib = j.reserve_id();
    const GroupResult pasted = apply_paste(acc, {old_a}, source, CopyMask(1), lib, fresh, Clock::now());
    s.flush();
    const uint64_t g = j.add(lib, "paste", pasted.photos);
    const size_t pos = s.load(old_a)->position;
    CHECK(s.rekey(old_a, new_a));
    CHECK(j.rekey({{old_a, new_a}}) == 1);
    LibraryGroup group = *j.find(g);
    group.photos = group_photos(j, g);
    CHECK(group.photos == std::vector<PhotoRef>{new_a});
    CHECK(undo_group(acc, group).changed == 1);
    s.flush();
    CHECK(s.load(new_a)->position == pos - 1);
    CHECK(redo_group(acc, group).changed == 1);
    s.flush();
    CHECK(s.load(new_a)->position == pos);
    CHECK(!fs::exists(dir / L"edits" / (photo_key(old_a) + ".json")));
}

// plan 32 task 2: follow_changed_files, for a whole folder at once (before Catalog::add_photos puts the new values into the list)
struct FollowFx {
    fs::path dir;
    EditStore edits;
    LibraryJournal journal;
    std::vector<PhotoRef> listed;
    static fs::path made(const fs::path& d) {
        fs::create_directories(d / L"library");
        return d;
    }
    FollowFx(const fs::path& root, const wchar_t* name) : dir(made(root / name)), edits(dir / L"edits"), journal(dir / L"library" / L"steps.json") {}
    fs::path file(const PhotoRef& p) const { return dir / L"edits" / (photo_key(p) + ".json"); }
    PhotoRef add(const wchar_t* name, uint64_t size, int64_t time, double base) {   // listed, with a record
        const PhotoRef p{fs::path(L"C:\\x\\F") / name, size, time};
        listed.push_back(p);
        edits.save(record(p, base));
        edits.flush();
        return p;
    }
    FollowResult follow(const std::vector<PhotoRef>& now) { return follow_changed_files(now, listed, edits, &journal); }
    bool moved(const PhotoRef& from, const PhotoRef& to, double base) {   // the record is at the new key only, all of it
        const auto r = edits.load(to);
        return r && r->photo == to && r->steps.size() == 3 && r->steps[0].settings.exposure_ev == base && r->start_meta.rating == 3 && fs::exists(file(to)) &&
               !fs::exists(file(from));
    }
};
PhotoRef changed(PhotoRef p, uint64_t size, int64_t time) {
    p.size = size, p.mtime_ms = time;
    return p;
}

// A photo listed as missing (size 0, time 0) whose file came back; follow_twice: the same call again changes nothing
void test_follow_from_zero(const fs::path& root) {
    FollowFx f(root, L"follow_from_zero");
    const PhotoRef a = f.add(L"z.ARW", 0, 0, 0.1), c = copy_of(a, 2);
    f.listed.push_back(c);
    f.edits.save(record(c, 0.5));
    f.edits.flush();
    const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", {a, c});
    const PhotoRef now = changed(a, 1300, 1700000005000);
    const FollowResult r = f.follow({now});
    CHECK(r.changed == 1 && r.failed.empty() && r.kept_old.empty() && r.stays.empty());
    CHECK(f.moved(a, now, 0.1));
    CHECK(f.moved(c, copy_of(now, 2), 0.5));
    CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{now, copy_of(now, 2)}));
    // follow_twice: before the list took the new values (a crash in between), and after
    const auto files = catalog_files(f.dir);
    CHECK(f.follow({now}).failed.empty() && catalog_files(f.dir) == files);
    f.listed = {now, copy_of(now, 2)};
    CHECK(f.follow({now}).changed == 0 && catalog_files(f.dir) == files);
}

void test_follow_changed(const fs::path& root) {
    FollowFx f(root, L"follow_changed");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1700000000000, 0.1), b = f.add(L"b.ARW", 1001, 1700000000000, 0.2), same = f.add(L"c.ARW", 1002, 1700000000000, 0.3);
    const PhotoRef bare{L"C:\\x\\F\\d.ARW", 1003, 1700000000000};   // listed, never edited
    f.listed.push_back(bare);
    const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", {a, b, same, bare});
    const PhotoRef a2 = changed(a, 1300, a.mtime_ms), b2 = changed(b, b.size, b.mtime_ms + 1), bare2 = changed(bare, 9, 9), fresh_file{L"C:\\x\\F\\new.ARW", 5, 5};
    const FollowResult r = f.follow({a2, b2, same, bare2, fresh_file});
    CHECK(r.changed == 3 && r.failed.empty() && r.kept_old.empty() && r.stays.empty());
    CHECK(f.moved(a, a2, 0.1));
    CHECK(f.moved(b, b2, 0.2));
    CHECK(f.edits.load(same).has_value());
    CHECK(!f.edits.load(bare2) && !f.edits.load(fresh_file));
    CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{a2, b2, same, bare2}));
}

void test_follow_same_does_nothing(const fs::path& root) {
    FollowFx f(root, L"follow_same");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1700000000000, 0.1), b = f.add(L"b.ARW", 1001, 1700000000000, 0.2);
    f.journal.add(f.journal.reserve_id(), "paste", {a, b});
    const auto files = catalog_files(f.dir);
    const auto time = fs::last_write_time(f.file(a));
    CHECK(f.follow({a, b}).changed == 0);
    CHECK(catalog_files(f.dir) == files && fs::last_write_time(f.file(a)) == time);
}

// R15: the new key has a record of its own: that photo moves nothing (neither record is touched), its copy with a free new key and the other file go on
void test_follow_target_has_record(const fs::path& root) {
    FollowFx f(root, L"follow_target");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1700000000000, 0.1), b = f.add(L"b.ARW", 1001, 1700000000000, 0.2), c = copy_of(a, 1), bare = copy_of(a, 2);
    f.listed.insert(f.listed.end(), {c, bare});   // bare: never edited
    f.edits.save(record(c, 0.5));
    const PhotoRef a2 = changed(a, 1300, 7), b2 = changed(b, 1301, 8);
    f.edits.save(record(a2, 0.9));
    f.edits.flush();
    const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", {a, c, bare, b});
    const std::string old_bytes = bytes_of(f.file(a)), new_bytes = bytes_of(f.file(a2));
    const FollowResult r = f.follow({a2, b2});
    CHECK(r.changed == 2 && r.kept_old == std::vector<PhotoRef>{a} && r.stays.empty() && r.failed.empty());
    CHECK(bytes_of(f.file(a)) == old_bytes && bytes_of(f.file(a2)) == new_bytes);
    CHECK(f.moved(c, copy_of(a2, 1), 0.5));
    CHECK(f.moved(b, b2, 0.2));
    CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{a, copy_of(a2, 1), copy_of(a2, 2), b2}));
}

// Final review I2: a record of the master or of its copy is locked by another program (at the old key, or at the new one): the file stays whole at its old
// key, so the list's old values show all its edits; the other file follows. With the lock gone the next open moves all of it.
void test_follow_locked(const fs::path& root) {
    for (const bool copy : {false, true})
        for (const bool at_new : {false, true}) {
            FollowFx f(root, std::format(L"follow_locked_{}{}", int(copy), int(at_new)).c_str());
            const PhotoRef a = f.add(L"a.ARW", 1000, 1, 0.1), b = f.add(L"b.ARW", 1001, 1, 0.2), c = copy_of(a, 1);
            f.listed.push_back(c);
            f.edits.save(record(c, 0.5));
            f.edits.flush();
            const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", {a, c, b});
            const PhotoRef a2 = changed(a, 1000, 2), b2 = changed(b, 1001, 2), c2 = copy_of(a2, 1);
            const PhotoRef held = copy ? (at_new ? c2 : c) : (at_new ? a2 : a);
            {
                QLockFile other(QString::fromStdWString(f.file(held).wstring() + L".lock"));
                CHECK(other.tryLock(0));
                const FollowResult r = f.follow({a2, b2});
                CHECK(r.changed == 2 && !r.failed.empty() && r.kept_old.empty() && r.stays == std::vector<PhotoRef>{a});
                CHECK(f.edits.load(a) && f.edits.load(c) && !fs::exists(f.file(a2)) && !fs::exists(f.file(c2)));
                CHECK(f.moved(b, b2, 0.2));
                CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{a, c, b2}));
            }
            f.listed = {a, b2, c};
            const FollowResult again = f.follow({a2, b2});
            CHECK(again.changed == 1 && again.failed.empty() && again.stays.empty());
            CHECK(f.moved(a, a2, 0.1) && f.moved(c, c2, 0.5));
            CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{a2, c2, b2}));
        }
}

// The lock goes while the move is tried again: all of the file follows and nothing is reported
void test_follow_lock_passes(const fs::path& root) {
    FollowFx f(root, L"follow_lock_passes");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1, 0.1), c = copy_of(a, 1), a2 = changed(a, 1000, 2);
    f.listed.push_back(c);
    f.edits.save(record(c, 0.5));
    f.edits.flush();
    QLockFile other(QString::fromStdWString(f.file(c).wstring() + L".lock"));
    CHECK(other.tryLock(0));
    std::thread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(2600));   // longer than one try (2 s)
        other.unlock();
    });
    const FollowResult r = f.follow({a2});
    release.join();
    CHECK(r.changed == 1 && r.failed.empty() && r.stays.empty() && r.kept_old.empty());
    CHECK(f.moved(a, a2, 0.1) && f.moved(c, copy_of(a2, 1), 0.5));
}

// The master has moved, its copy cannot, and then the master cannot go back: the list keeps the old values, both records are whole, and the next open
// moves the rest
void test_follow_cannot_go_back(const fs::path& root) {
    FollowFx f(root, L"follow_no_way_back");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1, 0.1), c = copy_of(a, 1), a2 = changed(a, 1000, 2), c2 = copy_of(a2, 1);
    f.listed.push_back(c);
    f.edits.save(record(c, 0.5));
    f.edits.flush();
    {
        QLockFile copy_lock(QString::fromStdWString(f.file(c).wstring() + L".lock")), master_lock(QString::fromStdWString(f.file(a).wstring() + L".lock"));
        CHECK(copy_lock.tryLock(0));
        bool held = false;
        std::thread hold([&] {   // while the copy is waited for
            const auto end = Clock::now() + std::chrono::seconds(10);
            while (fs::exists(f.file(a)) && Clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            held = master_lock.tryLock(1000);
        });
        const FollowResult r = f.follow({a2});
        hold.join();
        CHECK(held);
        CHECK(r.changed == 1 && !r.failed.empty() && r.kept_old.empty() && r.stays == std::vector<PhotoRef>{a});
        CHECK(r.failed.find(photo_key(a)) != std::string::npos && r.failed.find(photo_key(c)) != std::string::npos);   // both are told
        CHECK(f.moved(a, a2, 0.1) && f.edits.load(c));
    }
    const FollowResult again = f.follow({a2});
    CHECK(again.failed.empty() && again.stays.empty() && again.kept_old.empty());
    CHECK(f.moved(a, a2, 0.1) && f.moved(c, c2, 0.5));
}

// Every record locked: the second try is given up after the first file it did not help, so the wait is one try (2 s) a file and one more
void test_follow_many_locked(const fs::path& root) {
    FollowFx f(root, L"follow_many_locked");
    std::vector<PhotoRef> now;
    std::vector<std::unique_ptr<QLockFile>> locks;
    for (int i = 0; i < 3; ++i) {
        now.push_back(changed(f.add(std::format(L"{}.ARW", i).c_str(), 1000 + i, 1, 0.1), 1000 + i, 2));
        locks.push_back(std::make_unique<QLockFile>(QString::fromStdWString(f.file(f.listed.back()).wstring() + L".lock")));
        CHECK(locks.back()->tryLock(0));
    }
    const auto t = Clock::now();
    CHECK(f.follow(now).stays == f.listed);
    const double s = std::chrono::duration<double>(Clock::now() - t).count();
    std::printf("follow_many_locked: %.1f s\n", s);
    CHECK(s < 10);   // 3 x 2 s and one more; 12 s when every file is tried twice
}

// One record cannot be read: that file stays whole (the list must keep its old values), the ones before and after it follow; a copy that fails
// does not hold its master back
void test_follow_one_fails(const fs::path& root) {
    FollowFx f(root, L"follow_fails");
    const PhotoRef a = f.add(L"a.ARW", 1000, 1, 0.1), b = f.add(L"b.ARW", 1001, 1, 0.2), c = f.add(L"c.ARW", 1002, 1, 0.3), cc = copy_of(c, 1);
    f.listed.push_back(cc);
    const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", {a, b, c});
    put(f.file(b), "{broken");
    put(f.file(cc), "{broken too");
    const PhotoRef a2 = changed(a, 1000, 2), b2 = changed(b, 1001, 2), c2 = changed(c, 1002, 2);
    const FollowResult r = f.follow({a2, b2, c2});
    CHECK(r.changed == 3 && !r.failed.empty() && r.kept_old.empty() && r.stays == std::vector<PhotoRef>{b});
    CHECK(f.moved(a, a2, 0.1));
    CHECK(f.moved(c, c2, 0.3));
    CHECK(bytes_of(f.file(b)) == "{broken" && bytes_of(f.file(cc)) == "{broken too" && !fs::exists(f.file(b2)));
    CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{a2, b, c2}));
}

// Stopped after two of four files (the window closes): the rest stays with the list, the records and the journal agree with it, and the next call does the rest
void test_follow_stopped(const fs::path& root) {
    FollowFx f(root, L"follow_stopped");
    std::vector<PhotoRef> old, now;
    for (int i = 0; i < 4; ++i) {
        old.push_back(f.add(std::format(L"{}.ARW", i).c_str(), 1000 + i, 1, 0.1 * (i + 1)));
        now.push_back(changed(old.back(), 1000 + i, 2));
    }
    const PhotoRef c = copy_of(old[1], 1);
    f.listed.push_back(c);
    f.edits.save(record(c, 0.7));
    f.edits.flush();
    const uint64_t g = f.journal.add(f.journal.reserve_id(), "paste", old);
    CHECK(changed_photos(now, f.listed) == 5);
    CHECK(changed_photos(old, f.listed) == 0);
    std::vector<size_t> asked;
    const FollowResult r = follow_changed_files(now, f.listed, f.edits, &f.journal, [&](size_t n) {
        asked.push_back(n);
        return asked.size() <= 2;
    });
    CHECK(asked == (std::vector<size_t>{1, 2, 1}));   // not asked again after the stop
    CHECK(r.failed.empty() && r.kept_old.empty() && r.stays == (std::vector<PhotoRef>{old[2], old[3]}));
    CHECK(f.moved(old[0], now[0], 0.1) && f.moved(old[1], now[1], 0.2) && f.moved(c, copy_of(now[1], 1), 0.7));
    CHECK(f.edits.load(old[2]) && f.edits.load(old[3]) && !f.edits.load(now[2]) && !f.edits.load(now[3]));
    CHECK(group_photos(f.journal, g) == (std::vector<PhotoRef>{now[0], now[1], old[2], old[3]}));
    const FollowResult again = f.follow(now);   // the list still the old one, as after a crash before its write
    CHECK(again.failed.empty() && again.kept_old.empty() && again.stays.empty());
    for (int i = 0; i < 4; ++i) CHECK(f.moved(old[size_t(i)], now[size_t(i)], 0.1 * (i + 1)));
    CHECK(group_photos(f.journal, g) == now);
}

// A copy the undo of its removal brought back after the file changed: the list has it with the old values beside a master with the new ones. Its record
// follows and the master's stays; the list then takes the values too (add_photos and replace_photo, though the master is as listed)
void test_follow_stale_copy(const fs::path& root) {
    for (const bool by_replace : {false, true}) {
        FollowFx f(root, by_replace ? L"follow_stale_replace" : L"follow_stale_add");
        const PhotoRef a = f.add(L"a.ARW", 1300, 2, 0.1), stale = changed(copy_of(a, 1), 1000, 1), c = copy_of(a, 1);
        f.listed.push_back(stale);
        f.edits.save(record(stale, 0.5));
        f.edits.flush();
        const std::string master = bytes_of(f.file(a));
        const auto cat = Catalog::open(f.dir / L"Stale.otaru", true);
        cat->add_photos(f.listed);
        const FollowResult r = f.follow({a});
        CHECK(r.changed == 1 && r.kept_old.empty() && r.stays.empty() && r.failed.empty());
        CHECK(f.moved(stale, c, 0.5));
        CHECK(bytes_of(f.file(a)) == master);
        if (by_replace) CHECK(cat->replace_photo(a, a));
        else CHECK(cat->add_photos({a}) == 0);
        CHECK(cat->photos() == (std::vector<PhotoRef>{a, c}));
    }
}

// final review I1: a collection deleted as one step keeps its members in the step's "x"; after a relink its undo brings them back at the new paths
void test_older_collection_list_after_relink(const fs::path& root) {
    Fx f(root, L"older_collection_list");
    const Scene s = build(f);
    const Collection trip = *f.colls->find(s.coll);   // {a2, a1|1}
    f.colls->remove(s.coll);
    const uint64_t del = f.group("collection_list", {}, collection_step_x("delete", trip, 0, {}));
    const uint64_t made = f.colls->create(L"New", {member_path(s.a3), member_path(s.d)});   // made, then undone: its redo brings it back
    const Collection fresh_one = *f.colls->find(made);
    const uint64_t neu = f.group("collection_list", {}, collection_step_x("new", fresh_one, 0, {}));
    f.colls->remove(made);
    f.journal->moved(-1);
    RelinkStores st = f.stores();
    const auto tree = photo_tree(f.photos);
    const fs::path steps = f.cat_dir / L"library" / L"steps.json";
    const std::string steps_before = bytes_of(steps);
    const RelinkCheck c = check_relink(s.pairs, st);
    relink_catalog(c.go, st);
    CHECK(photo_tree(f.photos) == tree);
    const std::string steps_after = bytes_of(steps);
    CHECK(steps_after != steps_before);   // the members in the two steps' "x"
    std::vector<std::pair<PhotoRef, PhotoRef>> refs;
    for (const RelinkPair& p : c.go) refs.push_back({p.from, p.to});
    CHECK(f.journal->rekey(refs) == 0);   // again-safe: nothing left, nothing written
    CHECK(bytes_of(steps) == steps_after);
    f.reopen();   // what is on disk
    CHECK(apply_collection_list_step(*f.colls, f.journal->find(del)->extra, true, nullptr));
    const Collection* back = f.colls->find(s.coll);
    CHECK(back && back->photos == (std::vector<fs::path>{member_path(s.b2), member_path(copy_of(s.b1, 1))}));
    CHECK(apply_collection_list_step(*f.colls, f.journal->find(neu)->extra, false, nullptr));
    const Collection* redone = f.colls->find(made);
    CHECK(redone && redone->photos == (std::vector<fs::path>{member_path(s.b3), member_path(s.d)}));
}

// final review I2: a virtual copy removed before the relink (its record, journal entries and membership kept for the undo) follows its master; the undo of the
// remove brings it back at the new path with its record. The pairs were made before the remove (a stale list): the master is not held back by it.
void test_removed_copy_after_relink(const fs::path& root) {
    Fx f(root, L"removed_copy");
    const PhotoRef a = make_photo(f.photos / L"A" / L"rc.ARW", "removed copy");
    const PhotoRef a1 = copy_of(a, 1), a2 = copy_of(a, 2);
    f.cat->add_photos({a, a1, a2});
    for (const PhotoRef& p : {a, a1, a2}) f.edits->save(record(p, 0.2 * p.copy));
    f.edits->flush();
    const uint64_t coll = f.colls->create(L"Kept", {member_path(a1)});
    const std::vector<PhotoRef> listed_before = f.cat->photos();
    const uint64_t rm = f.group("virtual_copy", {a1}, copy_group_x("remove"));   // as drop_listed: one step, the list only
    f.cat->remove_listed({a1});
    const PhotoRef b = f.move(a, L"B");
    const PhotoRef b1 = copy_of(b, 1), b2 = copy_of(b, 2);
    const auto tree = photo_tree(f.photos);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(with_copy_pairs({{a, b, false}}, listed_before), st);
    CHECK(c.skipped.empty());
    CHECK(c.go.size() == 3);   // a, a2 (listed) and a1 (the journal's)
    relink_catalog(c.go, st);
    CHECK(photo_tree(f.photos) == tree);
    f.reopen();
    CHECK(f.cat->photos() == (std::vector<PhotoRef>{b, b2}));
    CHECK(group_photos(*f.journal, rm) == std::vector<PhotoRef>{b1});
    CHECK(!fs::exists(f.cat->edits_dir() / (photo_key(a1) + ".json")));
    CHECK(f.colls->find(coll)->photos == std::vector<fs::path>{member_path(b1)});
    f.cat->add_photos(group_photos(*f.journal, rm));   // the undo of the remove (walk_copy_remove: the group's photos into the list)
    CHECK(f.cat->photos() == (std::vector<PhotoRef>{b, b1, b2}));
    const auto r = f.edits->load(b1);
    CHECK(r && r->photo == b1 && r->steps[0].settings.exposure_ev == 0.2);
}

// final review I3: a stage failed in the session, then an edit made under an old key (as the window did before it refused them): the next open finishes the
// relink anyway; both records stay (neither is proven a copy of the other), the list shows the moved one
void test_finish_after_old_key_edit(const fs::path& root) {
    Fx f(root, L"finish_after_edit");
    const Scene s = build(f);
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(s.pairs, st);
    try {
        relink_catalog(c.go, st, {[](int stage) {
                            if (stage == 2) throw std::runtime_error("stage failed");   // every record moved, the list not
                        }});
    } catch (const std::runtime_error&) {
    }
    CHECK(fs::exists(f.intent()));
    const std::string moved = current_settings(*f.edits, s.b1);
    PhotoRecord late = record(s.a1, 0.9);
    late.start_meta.rating = 5;
    f.edits->save(late);
    f.edits->flush();
    const fs::path late_file = f.cat->edits_dir() / (photo_key(s.a1) + ".json");
    const std::string late_bytes = bytes_of(late_file);
    const auto tree = photo_tree(f.photos);
    f.reopen();
    RelinkStores again = f.stores();
    std::optional<std::wstring> r;
    try {
        r = finish_relink(again);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "finish_relink threw: %s\n", e.what());
        r = L"threw";
    }
    CHECK(r == std::optional<std::wstring>(L""));
    CHECK(!fs::exists(f.intent()));
    CHECK(photo_tree(f.photos) == tree);
    CHECK(bytes_of(late_file) == late_bytes);   // never deleted
    CHECK(current_settings(*f.edits, s.b1) == moved);
    const auto& listed = f.cat->photos();
    CHECK(std::ranges::find(listed, s.b1) != listed.end() && std::ranges::find(listed, s.a1) == listed.end());
    CHECK(!finish_relink(again).has_value());
}

// re-review New 3: a metadata.json / collections.json a newer OTARU wrote (read only) that holds something of `from`: the master and its copies are
// skipped with the reason (stage 3 would fail on every try and leave the catalog stuck); the rest goes and the intent finishes
void make_newer(Fx& f, const fs::path& file) {
    f.close();
    Json j = json_of(file);
    j["version"] = 99;
    put(file, j.dump());
    f.open();
}
std::vector<RelinkSkipWhy> skips_of(const RelinkCheck& c, const PhotoRef& a) {
    std::vector<RelinkSkipWhy> w;
    for (const RelinkSkip& k : c.skipped)
        if (k.from.path == a.path) w.push_back(k.why);
    return w;
}
void test_store_read_only(const fs::path& root) {
    for (const bool meta : {true, false}) {
        Fx f(root, meta ? L"read_only_meta" : L"read_only_colls");
        const Scene s = build(f);   // a1 has keywords; "Trip" holds a2 and a1|1
        make_newer(f, meta ? f.cat->metadata_file() : f.cat->collections_file());
        CHECK(meta ? !f.meta->writable() : !f.colls->writable());
        const std::string before = bytes_of(meta ? f.cat->metadata_file() : f.cat->collections_file());
        RelinkStores st = f.stores();
        const RelinkCheck c = check_relink(s.pairs, st);
        const RelinkSkipWhy ro = RelinkSkipWhy::FromStoreReadOnly;
        CHECK(skips_of(c, s.a1) == (std::vector<RelinkSkipWhy>{ro, ro, ro}));
        CHECK(skips_of(c, s.a2) == (meta ? std::vector<RelinkSkipWhy>{} : std::vector<RelinkSkipWhy>{ro}));
        CHECK(c.go.size() == (meta ? 2u : 1u));
        try {
            relink_catalog(c.go, st);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "read-only store relink threw: %s\n", e.what());
            CHECK(false);
        }
        CHECK(!fs::exists(f.intent()));
        CHECK(bytes_of(meta ? f.cat->metadata_file() : f.cat->collections_file()) == before);
        const auto& listed = f.cat->photos();
        CHECK(std::ranges::find(listed, s.b3) != listed.end() && std::ranges::find(listed, s.a1) != listed.end());
    }
    // I2's removed copy: its membership in a read-only collections.json cannot move, so it stays (its master goes)
    Fx f(root, L"read_only_removed_copy");
    const PhotoRef a = make_photo(f.photos / L"A" / L"ro.ARW", "read only copy");
    const PhotoRef a1 = copy_of(a, 1);
    f.cat->add_photos({a, a1});
    f.edits->save(record(a1, 0.3));
    f.edits->flush();
    f.colls->create(L"Kept", {member_path(a1)});
    const std::vector<PhotoRef> listed_before = f.cat->photos();
    f.group("virtual_copy", {a1}, copy_group_x("remove"));
    f.cat->remove_listed({a1});
    make_newer(f, f.cat->collections_file());
    const PhotoRef b = f.move(a, L"B");
    RelinkStores st = f.stores();
    const RelinkCheck c = check_relink(with_copy_pairs({{a, b, false}}, listed_before), st);
    CHECK(c.skipped.empty() && c.go.size() == 1 && c.go[0].from == a);
    try {
        relink_catalog(c.go, st);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "read-only removed copy relink threw: %s\n", e.what());
        CHECK(false);
    }
    CHECK(!fs::exists(f.intent()));
    CHECK(f.edits->load(a1).has_value());   // stays at the old key, as its membership
}

// plan 28 task 3 (R13, N4, N6): which cache files follow a pair
void test_cache_moves_rules(const fs::path& root) {
    const fs::path previews = root / L"cache_moves" / L"previews";
    const std::string stamp = "stamp";
    const PhotoRef from{L"C:\\x\\A\\k1.ARW", 1000, 1700000000000}, to{L"C:\\x\\B\\k1.ARW", 1000, 1700000000000};
    const PhotoRecord rec = record(from);
    RenderSettings film = current_settings(rec);
    const int ae = thumb_exposure(film, false);
    const auto film_file = [&](const PhotoRef& p) {
        const std::string hex = film_key_hex(film_key(photo_id(p), film, ae, stamp));
        return previews / L"film" / hex.substr(0, 2) / (hex + ".jpg");
    };
    RenderSettings shown = current_settings(rec);
    shown.auto_exposure = false;
    const auto standard_file = [&](const PhotoRef& p, uint64_t tag_of, const char* tail) {
        const std::string hex = film_key_hex(photo_id(p));
        return previews / L"standard" / hex.substr(0, 2) / (hex + "_" + film_key_hex(standard_tag(tag_of, shown, OutputGamut::Oklch, stamp)) + tail);
    };
    put(previews / (photo_key(from) + ".jpg"), "thumb");
    put(film_file(from), "film");
    put(standard_file(from, photo_id(from), "_800x600_400x300.otp"), "standard");
    put(standard_file(from, photo_id(from) + 1, "_800x600_400x300.otp"), "another tag");   // another tag: stays (the prune removes it)
    // size and time equal, a record: the thumbnail, the film thumbnail and the one Standard Preview of the right tag
    auto moves = cache_moves({from, to, false}, previews, rec, false, OutputGamut::Oklch, stamp);
    CHECK(moves.size() == 3);
    CHECK(rename_caches(previews, moves) == 3);
    CHECK(bytes_of(previews / (photo_key(to) + ".jpg")) == "thumb" && !fs::exists(previews / (photo_key(from) + ".jpg")));
    CHECK(bytes_of(film_file(to)) == "film" && !fs::exists(film_file(from)));
    CHECK(bytes_of(standard_file(to, photo_id(to), "_800x600_400x300.otp")) == "standard");   // named for the new photo and its own tag
    CHECK(!fs::exists(standard_file(from, photo_id(from), "_800x600_400x300.otp")));
    CHECK(bytes_of(standard_file(from, photo_id(from) + 1, "_800x600_400x300.otp")) == "another tag");
    // no record: the grid thumbnail only (N4)
    const PhotoRef from2{L"C:\\x\\A\\k2.ARW", 1000, 1700000000000}, to2{L"C:\\x\\B\\k2.ARW", 1000, 1700000000000};
    moves = cache_moves({from2, to2, false}, previews, std::nullopt, false, OutputGamut::Oklch, stamp);
    CHECK(moves.size() == 1 && moves[0].first == previews / (photo_key(from2) + ".jpg") && moves[0].second == previews / (photo_key(to2) + ".jpg"));
    // another size or time: none (N6)
    PhotoRef to3 = to;
    to3.size = 1001;
    CHECK(cache_moves({from, to3, false}, previews, rec, false, OutputGamut::Oklch, stamp).empty());
    to3 = to;
    to3.mtime_ms += 1;
    CHECK(cache_moves({from, to3, false}, previews, rec, false, OutputGamut::Oklch, stamp).empty());
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    const fs::path root = normal_path(fs::path(tmp.path().toStdWString()));
    test_edits_rekey(root);
    test_edits_rekey_again(root);
    test_edits_rekey_queue(root);
    test_journal_rekey(root);
    test_metadata_rekey(root);
    test_collections_rekey(root);
    test_last_import_rekey(root);
    test_catalog_relink(root);
    test_apply_all(root);
    test_older_paste_after_relink(root);
    test_older_collection_after_relink(root);
    test_older_metadata_after_relink(root);
    test_merge_apply(root);
    test_check_preconditions(root);
    test_batch_same_to(root);
    test_pending_intent_first(root);
    test_replay_relisted(root);
    test_crash_each_stage(root);
    test_crash_in_finish(root);
    test_intent_unreadable(root);
    test_write_fails(root);
    test_caches_rename(root);
    test_changed_file_follows(root);
    test_changed_file_undo(root);
    test_follow_from_zero(root);
    test_follow_changed(root);
    test_follow_same_does_nothing(root);
    test_follow_target_has_record(root);
    test_follow_locked(root);
    test_follow_lock_passes(root);
    test_follow_cannot_go_back(root);
    test_follow_many_locked(root);
    test_follow_one_fails(root);
    test_follow_stopped(root);
    test_follow_stale_copy(root);
    test_older_collection_list_after_relink(root);
    test_removed_copy_after_relink(root);
    test_finish_after_old_key_edit(root);
    test_store_read_only(root);
    test_cache_moves_rules(root);
    return check_result();
}
