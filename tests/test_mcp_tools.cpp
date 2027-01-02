// mcp_tools (plan 33 task 2, R1, R5..R9): find_photos, get_photo and list_settings on a catalog the test makes in a QTemporaryDir, whose path holds the
// marker SECRETDIR: no answer of any call, right or wrong, holds it, nor a creator, copyright or place text. Two CC0 samples are read where they are.
// argv: <CC0 samples dir>. --bench: a synthetic catalog of 50,000 photos, all with records, measured (LABELS slow; numbers only, no gate).
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/folder_index.hpp"
#include "app/metadata_store.hpp"
#include "app/setting_changes.hpp"
#include "app/strings.hpp"
#include "mcp/library_view.hpp"
#include "mcp/tools.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif
#include "tests/held.hpp"

using namespace otaru;
using namespace otaru::app;
using otaru::mcp::Tool;
using otaru::mcp::ToolContext;
using otaru::mcp::ToolResult;
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

std::string said;   // every answer of every call, to look for what must not be in it

struct Tools {
    std::vector<Tool> tools;
    std::atomic<bool> cancelled{false};
    explicit Tools(const std::vector<std::wstring>& args) : tools(mcp::make_tools(mcp::read_options(args))) {}
    ToolResult call(const std::string& name, const Json& args = Json::object()) {
        ToolContext context{[](double, double) {}, cancelled};
        ToolResult r = mcp::call(*std::ranges::find(tools, name, &Tool::name), args, context);
        said += r.text + "\n" + r.structured.dump() + "\n";
        CHECK(r.error == !r.text.empty() && r.error == r.structured.is_null());
        return r;
    }
    Json ok(const std::string& name, const Json& args = Json::object()) {
        const ToolResult r = call(name, args);
        if (r.error) std::cerr << name << " " << args << ": " << r.text << std::endl;
        CHECK(!r.error);
        return r.error ? Json::object() : r.structured;
    }
    std::string refused(const std::string& name, const Json& args = Json::object()) {
        const ToolResult r = call(name, args);
        CHECK(r.error);
        return r.text;
    }
    std::vector<std::string> found(const Json& args) {   // the names, a copy with its number
        std::vector<std::string> v;
        const Json r = ok("find_photos", args);
        for (const Json& p : r.value("photos", Json::array())) v.push_back(p.at("name").get<std::string>() + (p.at("copy") == 0 ? "" : "#" + p.at("copy").dump()));
        CHECK_EQ(r.value("total", size_t(0)), v.size());
        return v;
    }
};
using Names = std::vector<std::string>;

std::wstring w(const fs::path& p) { return p.wstring(); }
void spit(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }

raw::RawHeader header(const char* taken, const char* make, const char* model) {
    raw::RawHeader h;
    h.info.make = make;
    h.info.model = model;
    h.info.width = 6000;
    h.info.height = 4000;
    raw::ExifTag t;
    t.id = 0x9003;
    t.type = 2;
    t.count = 20;
    t.raw.assign(taken, taken + 20);
    h.exif.push_back(std::move(t));
    return h;
}

void save(const fs::path& edits, const PhotoRef& p, const RenderSettings& s, const PhotoMeta& m) {
    EditStore store(edits);
    PhotoRecord r = store.load(p).value_or(PhotoRecord{});
    if (r.steps.empty()) r.photo = p, r.start = app_default_settings();
    r.steps.push_back({"exposure_ev", s, false, {}});
    r.steps.back().meta = m;
    r.position = r.steps.size();
    store.save(r);
    store.flush();
}

struct Library {
    fs::path root, dir;
    std::vector<PhotoRef> p;   // 0 Korean + emoji, 1 its copy, 2 DSC1, 3 DSC2, 4 DSC3 (never indexed), 5 iPhone sample, 6 Canon sample
    PhotoRef gone;             // on a drive that is not there: p[2] and p[3] are too
    Library(const fs::path& tmp, const fs::path& samples) : root(tmp / L"SECRETDIR 사진"), dir(root / L"My.otaru") {
        fs::create_directories(root);
        spit(root / L"allow.json", R"({"ai_all_catalogs":true})");
        spit(root / L"서울 🎞 밤.ARW", "not a photo");
        const PhotoRef seoul = photo_ref(root / L"서울 🎞 밤.ARW");
        PhotoRef copy = seoul;
        copy.copy = 1;
        const fs::path away = root / L"unplugged";   // no such folder
        p = {seoul, copy, {away / L"DSC1.ARW", 10, 20, 0}, {away / L"DSC2.NEF", 11, 21, 0}, {away / L"DSC3.NEF", 12, 22, 0},
             photo_ref(samples / L"Apple_iPhone_12_Pro_8bit_43.DNG"), photo_ref(samples / L"Canon_EOS_R5_32.CR3")};
        const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos(p);
        RenderSettings s = app_default_settings();
        s.film = "kodak_portra_400";
        s.exposure_ev = 0.5;
        save(c->edits_dir(), p[0], s, {5, Flag::Pick, Label::Red});
        save(c->edits_dir(), p[1], app_default_settings(), {2, Flag::None, Label::None});
        save(c->edits_dir(), p[3], app_default_settings(), {0, Flag::Reject, Label::Blue});
        PhotoMetadata m;
        m.keywords = {L"Trip > Kyoto", L"밤"};
        m.fields = {L"한강 \"Title\" 🌉", std::wstring(1990, L'가') + L" end\\", L"CREATORX", L"COPYRIGHTX", L"SUBLOCATIONX", L"CITYX", L"STATEX", L"COUNTRYX"};
        MetadataStore store(c->metadata_file());
        store.set({{p[0].path, m}});
        FolderIndex index(c->index_dir(), [](const fs::path& f) {
            if (f.filename() == L"DSC1.ARW") return header("2026:01:10 08:00:00", "SONY", "ILCE-7M4");
            if (f.filename() == L"DSC2.NEF") return header("2026:02:01 23:59:59", "NIKON CORPORATION", "NIKON Z 6_2");
            throw raw::RawError("no");
        });
        std::atomic<bool> done{false};
        index.on_done = [&] { done = true; };
        index.want(p, true);
        while (!done) QThread::msleep(1);
    }
};

void test_find(Tools& t, const Library& lib) {
    const std::string seoul = narrow(L"서울 🎞 밤.ARW");
    const Json all = t.ok("find_photos");
    CHECK(all.at("total") == 7 && all.at("photos").size() == 7);
    const Json first = *std::ranges::find_if(all.at("photos"), [&](const Json& j) { return j.at("name") == seoul && j.at("copy") == 0; });
    CHECK(first == Json({{"id", photo_key(lib.p[0])}, {"name", seoul}, {"copy", 0}, {"taken", nullptr}, {"rating", 5}, {"flag", "pick"}, {"label", "red"},
                         {"edited", true}, {"film", "kodak_portra_400"}}));

    CHECK(t.found({{"text", "dsc"}}) == Names({"DSC1.ARW", "DSC2.NEF", "DSC3.NEF"}));
    CHECK(t.found({{"text", narrow(L"한강 title")}}) == Names({seoul, seoul + "#1"}));   // both words; the metadata is the file's
    CHECK(t.found({{"text", narrow(L"한강 nope")}}).empty());
    CHECK(t.found({{"keywords", {narrow(L"밤")}}}).size() == 2 && t.found({{"keywords", {"trip>kyoto", "x"}}}).size() == 2 && t.found({{"keywords", {"kyoto"}}}).empty());
    CHECK(t.found({{"rating_at_least", 2}}).size() == 2 && t.found({{"rating_at_least", 3.0}}) == Names({seoul}) && t.found({{"rating_at_least", 0}}).size() == 7);
    CHECK(t.found({{"flags", {"reject", "pick"}}}).size() == 2 && t.found({{"flags", {"none"}}}).size() == 5);
    CHECK(t.found({{"labels", {"blue"}}}) == Names({"DSC2.NEF"}));
    CHECK(t.found({{"edited", true}}) == Names({seoul}) && t.found({{"edited", false}}).size() == 6);
    CHECK(t.found({{"film", "kodak_portra_400"}}) == Names({seoul}) && t.found({{"film", "none"}}).size() == 6 && t.found({{"film", "nope"}}).empty());
    CHECK(t.found({{"from", "2026-01-10"}, {"to", "2026-01-10"}}) == Names({"DSC1.ARW"}));
    CHECK(t.found({{"from", "2026-01-11"}}) == Names({"DSC2.NEF"}) && t.found({{"to", "2026-01-31"}}) == Names({"DSC1.ARW"}));
    CHECK(t.found({{"camera", "nikon z"}}) == Names({"DSC2.NEF"}) && t.found({{"camera", "sony"}, {"flags", {"reject"}}}).empty());
    CHECK(t.found({{"text", "dsc"}, {"flags", {"reject"}}, {"labels", {"blue", "red"}}, {"film", "none"}, {"from", "2026-02-01"}, {"camera", "Z 6"}}) == Names({"DSC2.NEF"}));

    // pages
    Json paged = Json::array();
    for (int offset = 0; offset < 9; offset += 3) {
        const Json page = t.ok("find_photos", {{"limit", 3}, {"offset", offset}});
        CHECK(page.at("total") == 7);
        for (const Json& p : page.at("photos")) paged.push_back(p);
    }
    CHECK(paged == all.at("photos"));

    // what is not sent is not found by either: a search would tell it word by word
    for (const char* secret : {"CREATORX", "COPYRIGHTX", "SUBLOCATIONX", "CITYX", "STATEX", "COUNTRYX", "SECRETDIR", "unplugged"}) CHECK(t.found({{"text", secret}}).empty());

    // refused, all problems at once
    CHECK_EQ(t.refused("find_photos", {{"rating_at_least", 6}, {"flags", {"maybe"}}, {"folder", "C:\\"}, {"limit", 0}}),
             std::string("flags: allowed none, pick, reject\nfolder: no such argument\nlimit: allowed 1 to 200\nrating_at_least: allowed 0 to 5"));
    CHECK_EQ(t.refused("find_photos", {{"from", "2026-02-30"}}), std::string("from: a date is YYYY-MM-DD"));
    CHECK_EQ(t.refused("find_photos", {{"from", "2026-02-02"}, {"to", "2026-02-01"}}), std::string("from: must not be after to"));
    for (const Json& bad : {Json{{"text", 5}}, Json{{"text", std::string(257, 'x')}}, Json{{"keywords", "x"}}, Json{{"keywords", {5}}}, Json{{"keywords", {","}}},
                            Json{{"keywords", std::vector<std::string>(51, "x")}}, Json{{"edited", 1}}, Json{{"limit", 1.5}}, Json{{"limit", 201}}, Json{{"offset", -1}},
                            Json{{"offset", 1e300}}, Json{{"camera", ""}}, Json{{"to", "tomorrow"}}, Json{{"labels", nullptr}}})
        t.refused("find_photos", bad);
    t.cancelled = true;
    t.refused("find_photos", {{"text", "dsc"}});
    t.cancelled = false;
}

void test_get(Tools& t, const Library& lib) {
    const auto get = [&](size_t i) { return t.ok("get_photo", {{"id", photo_key(lib.p[i])}}); };
    const Json seoul = get(0);
    CHECK(seoul.at("name") == narrow(L"서울 🎞 밤.ARW") && seoul.at("available") == true && seoul.at("rating") == 5 && seoul.at("rev") == 1);
    CHECK(seoul.at("title") == narrow(L"한강 \"Title\" 🌉") && seoul.at("caption") == narrow(std::wstring(1990, L'가') + L" end\\"));
    CHECK(seoul.at("keywords") == Json({"Trip > Kyoto", narrow(L"밤")}));
    CHECK(seoul.at("settings").at("film") == "kodak_portra_400" && seoul.at("settings").at("exposure_ev") == 0.5 && seoul.at("settings").at("wb_tint") == "as shot");
    CHECK(seoul.at("camera").is_null() && seoul.at("width").is_null());   // it cannot be read
    // exactly these: no field for a place, a serial number, a creator or a path
    std::set<std::string> keys;
    for (const auto& [key, value] : seoul.items()) keys.insert(key);
    CHECK(keys == std::set<std::string>({"id", "name", "copy", "taken", "rating", "flag", "label", "edited", "film", "available", "width", "height", "exposure_s", "aperture",
                                         "iso", "focal_length_mm", "camera", "lens", "title", "caption", "keywords", "settings", "rev"}));
    CHECK(get(1).at("copy") == 1 && get(1).at("rating") == 2 && get(1).at("title") == seoul.at("title"));

    // the drive is away: everything OTARU keeps is answered
    const Json away = get(3);
    CHECK(away.at("available") == false && away.at("taken") == "2026-02-01 23:59:59" && away.at("camera") == "NIKON CORPORATION NIKON Z 6_2" && away.at("width") == 6000 && away.at("flag") == "reject");
    const Json never = get(4);
    CHECK(never.at("available") == false && never.at("taken").is_null() && never.at("rev") == 0 && never.at("settings") == settings_json(app_default_settings(), std::nullopt));

    for (const size_t i : {size_t(5), size_t(6)}) {   // samples nobody indexed: the header is read now
        const Json s = get(i);
        CHECK(s.at("available") == true && s.at("taken").is_string() && s.at("width") > 3000 && s.at("iso") > 0 && s.at("aperture") > 0 && s.at("exposure_s") > 0 && s.at("focal_length_mm") > 0);
        CHECK_EQ(s.at("camera").get<std::string>(), std::string(i == 5 ? "Apple iPhone13,3 back camera" : "Canon EOS R5"));   // as the file names itself
        // the sample does hold a place or a serial number, and none of its texts is in the answer
        const raw::ExifTags held = raw::decode_as_shot(lib.p[i].path).held;
        CHECK(!held.empty());
        std::printf("%s: %zu GPS and serial entries in the file\n", s.at("name").get<std::string>().c_str(), held.size());
        for (const raw::ExifTag& tag : held)
            if (std::string text(tag.raw.begin(), tag.raw.end()); tag.type == 2 && text.size() > 4) CHECK(s.dump().find(text.c_str()) == std::string::npos);
    }

    for (const char* id : {"", "0", "zzzzzzzzzzzzzzzz", "0123456789abcdef", "..\\..\\catalog", "C:\\x.ARW"})
        CHECK_EQ(t.refused("get_photo", {{"id", id}}), std::string("no such photo; call find_photos again"));
    CHECK_EQ(t.refused("get_photo"), std::string("id: is needed"));
    CHECK_EQ(t.refused("get_photo", {{"id", 5}, {"path", "x"}}), std::string("id: must be a text\npath: no such argument"));
}

void test_list(Tools& t) {
    const Json all = t.ok("list_settings").at("sections");
    CHECK(all.size() > 10);
    const size_t length = widen(all.dump()).size();   // sent twice, and Claude Code cuts an answer at 25,000 tokens
    std::printf("list_settings: %zu characters\n", length);
    CHECK(length < 40'000);
    const Json one = t.ok("list_settings", {{"section", "Exposure"}}).at("sections");
    CHECK(one.size() == 1 && one[0] == *std::ranges::find_if(all, [](const Json& s) { return s.at("section") == "Exposure"; }));
    for (const Json& s : all) CHECK(t.ok("list_settings", {{"section", s.at("section")}}).at("sections").size() == 1);   // the schema names them all
    CHECK(t.refused("list_settings", {{"section", "Crop"}}).starts_with("section: allowed "));
}

// The app saves while the server lives: the next call has it.
void test_changes(Tools& t, Library& lib) {
    const std::unique_ptr<Catalog> app = Catalog::open(lib.dir, false);   // the app's own, with its lock
    const std::string id = photo_key(lib.p[2]);
    const auto now = [&] { return t.ok("get_photo", {{"id", id}}); };
    CHECK(now().at("rating") == 0 && t.found({{"rating_at_least", 4}}).size() == 1);
    save(app->edits_dir(), lib.p[2], app_default_settings(), {4, Flag::None, Label::None});
    CHECK(t.found({{"rating_at_least", 4}}).size() == 2 && now().at("rating") == 4 && now().at("rev") == 1);
    QThread::msleep(20);
    save(app->edits_dir(), lib.p[2], app_default_settings(), {3, Flag::None, Label::None});
    CHECK(t.found({{"rating_at_least", 4}}).size() == 1 && now().at("rating") == 3 && now().at("rev") == 2);

    MetadataStore store(app->metadata_file());
    PhotoMetadata m;
    m.fields[size_t(MetaField::Title)] = L"New title";
    store.set({{lib.p[2].path, m}});
    CHECK(now().at("title") == "New title" && t.found({{"text", "new title"}}) == Names({"DSC1.ARW"}));

    // metadata.json held by another program when it is read: said, not taken for "no texts"; what needs no text is answered; let go, it is read again
    QThread::msleep(20);
    store.set({{lib.p[2].path, m}, {lib.p[3].path, m}});
    {
        const Held held(app->metadata_file());
        CHECK(held.held());
        CHECK(t.refused("find_photos", {{"text", "new title"}}).starts_with("the catalog could not be read") &&
              t.refused("get_photo", {{"id", id}}).starts_with("the catalog could not be read") && t.found({{"rating_at_least", 3}}).size() == 2);
    }
    CHECK(t.found({{"text", "new title"}}).size() == 2 && now().at("title") == "New title");
    store.set({{lib.p[3].path, {}}});

    const PhotoRef added{lib.root / L"unplugged" / L"DSC9.ARW", 1, 2, 0};
    app->add_photos({added});
    CHECK(t.found({{"text", "dsc9"}}).size() == 1 && t.ok("get_photo", {{"id", photo_key(added)}}).at("name") == "DSC9.ARW");
    app->remove_listed({added});
    CHECK(t.found({{"text", "dsc9"}}).empty() && t.refused("get_photo", {{"id", photo_key(added)}}).starts_with("no such photo"));

    FolderIndex index(app->index_dir(), [](const fs::path&) { return header("2026:03:03 01:02:03", "X", "Y"); });
    std::atomic<bool> done{false};
    index.on_done = [&] { done = true; };
    index.want({lib.p[4]}, true);
    while (!done) QThread::msleep(1);
    CHECK(t.found({{"from", "2026-03-01"}}) == Names({"DSC3.NEF"}));

    // a record that cannot be read: the photo is still found and told, without a word of the file
    spit(app->edits_dir() / (id + ".json"), "{broken");
    CHECK(t.found({{"text", "dsc1"}}).size() == 1 && t.found({{"rating_at_least", 3}}).size() == 1);
    CHECK(now().at("settings").is_null() && now().contains("problem") && now().at("title") == "New title");
    fs::remove(app->edits_dir() / (id + ".json"));
    CHECK(now().at("rev") == 0 && !now().contains("problem"));
}

// render_photo and export_photos as far as they go without the graphics card (mcp_render has the rest)
void test_render_arguments(Tools& t, const Library& lib) {
    const std::string iphone = photo_key(lib.p[5]), away = photo_key(lib.p[2]), no_file = "file not found; its drive may be disconnected";
    CHECK_EQ(t.refused("render_photo", {{"long_edge", 255}, {"settings", 3}, {"path", "C:\\x"}}),
             std::string("long_edge: allowed 256 to 1568\npath: no such argument\nsettings: must be an object\nid: is needed"));
    CHECK_EQ(t.refused("render_photo", {{"id", "x"}}), std::string("no such photo; call find_photos again"));
    CHECK_EQ(t.refused("render_photo", {{"id", away}}), no_file);
    // all of them, before the photo is decoded; nothing but a number, a text and true or false is a value
    const std::string why = t.refused("render_photo", {{"id", iphone}, {"settings", {{"nope", 1}, {"exposure_ev", 99}, {"film", nullptr}, {"crop_left", 0.1}, {"grain_active", "yes"}}}});
    CHECK(std::ranges::count(why, '\n') == 4 && why.find("nope: ") != why.npos && why.find("exposure_ev: ") != why.npos && why.find("film: ") != why.npos);

    CHECK_EQ(t.refused("export_photos", {{"ids", {iphone}}}), std::string("export is off; register otaru-mcp with --export-dir"));
    const QTemporaryDir elsewhere;   // lib.root holds a photo
    const fs::path out = normal_path(elsewhere.path().toStdWString()) / L"SECRETDIR out";
    fs::create_directories(out);
    Tools e({L"--catalog", w(lib.dir), L"--config", w(lib.root / L"allow.json"), L"--export-dir", w(out)});
    CHECK_EQ(e.refused("export_photos"), std::string("ids: is needed"));
    CHECK_EQ(e.refused("export_photos", {{"ids", Json::array()}}), std::string("ids: must not be empty"));
    CHECK_EQ(e.refused("export_photos", {{"ids", Json(std::vector<std::string>(201, iphone))}}), std::string("ids: at most 200 at a time"));
    CHECK_EQ(e.refused("export_photos", {{"ids", {iphone}}, {"quality", 92}, {"bits", 10}, {"format", "heic"}, {"color_space", "prophoto"}, {"long_edge", 1.5}, {"folder", "x"}}),
             std::string("bits: allowed 8, 16\ncolor_space: allowed srgb, display_p3, adobe_rgb\nfolder: no such argument\nformat: allowed jpeg, tiff, png\n"
                         "long_edge: must be a whole number\nquality: allowed 100, 95, 90, 85, 80"));
    CHECK_EQ(e.refused("export_photos", {{"ids", {iphone}}, {"bits", 16}}), std::string("bits: a JPEG has 8; choose tiff or png for 16"));
    // nothing can be exported: each has its reason, the graphics card is not asked
    Json none = e.ok("export_photos", {{"ids", {away, "x", away}}});
    CHECK(none.erase("notice") == 1);   // the first answer of this server
    CHECK(none ==
          Json({{"where", "in the registered export folder"}, {"written", Json::array()},
                {"failed", {{{"id", away}, {"name", "DSC1.ARW"}, {"why", no_file}}, {{"id", "x"}, {"name", nullptr}, {"why", "no such photo; call find_photos again"}}}}}));
    CHECK(fs::is_empty(out));

    // R11: looked at before each export, so also when it goes wrong later
    CHECK(e.refused("find_photos", {{"x", 1}}).size() > 0);
    fs::remove(out);
    CHECK_EQ(e.refused("export_photos", {{"ids", {away}}}), std::string("the export folder is not there; its drive may be disconnected"));
    for (const fs::path& d : {lib.dir, lib.dir / L"library"}) {
        Tools inside({L"--catalog", w(lib.dir), L"--config", w(lib.root / L"allow.json"), L"--export-dir", w(d)});
        CHECK_EQ(inside.refused("export_photos", {{"ids", {away}}}), std::string("the export folder is inside the catalog's own folder; choose another one"));
    }
}

void test_no_catalog(const Library& lib) {
    const auto reason = [](const std::vector<std::wstring>& args) {
        Tools t(args);
        const std::string why = t.refused("find_photos");
        CHECK(t.refused("get_photo", {{"id", "x"}}) == why || (args[0] == L"--config" && t.refused("get_photo", {{"id", "x/x"}}) == why));   // the ids of every catalog have two parts
        CHECK(!t.call("list_settings", {{"section", "Exposure"}}).error);   // needs no catalog
        return why;
    };
    CHECK_EQ(reason({L"--config", w(lib.root / L"allow.json")}), std::string("OTARU has opened no catalog on this PC yet; ask the user to open one in OTARU"));
    const std::string usage = "otaru-mcp was started with wrong arguments; use [--catalog <folder.otaru>] [--export-dir <folder>] [--config <app.json>]";
    CHECK_EQ(reason({L"--catalog"}), usage);
    CHECK_EQ(reason({L"--catalog", L""}), usage);
    CHECK_EQ(reason({L"--catalog", w(lib.dir), L"--other", L"x"}), usage);
    CHECK_EQ(reason({w(lib.dir)}), usage);
#ifdef _WIN32   // network names are Windows' own
    for (const wchar_t* network : {L"\\\\SECRETDIR\\x.otaru", L"//SECRETDIR/x.otaru", L"\\\\?\\C:\\SECRETDIR\\x.otaru"}) {
        CHECK_EQ(reason({L"--catalog", network}), std::string("--catalog names a network folder, which OTARU cannot use; give a folder on this PC"));
        CHECK_EQ(reason({L"--catalog", w(lib.dir), L"--export-dir", network}), std::string("--export-dir names a network folder, which OTARU cannot use; give a folder on this PC"));
        CHECK_EQ(reason({L"--catalog", w(lib.dir), L"--config", network}), std::string("--config names a network folder, which OTARU cannot use; give a folder on this PC"));
    }
#endif
    CHECK(reason({L"--catalog", w(lib.root / L"No.otaru"), L"--config", w(lib.root / L"allow.json")}).starts_with("the catalog was not found"));
    CHECK(!fs::exists(lib.root / L"No.otaru"));
    CHECK(reason({L"--catalog", w(lib.root), L"--config", w(lib.root / L"allow.json")}).starts_with("the folder is not an OTARU catalog"));
    fs::create_directories(lib.root / L"New.otaru");
    spit(lib.root / L"New.otaru" / L"catalog.json", R"({"version":99,"name":"New"})");
    CHECK_EQ(reason({L"--catalog", w(lib.root / L"New.otaru"), L"--config", w(lib.root / L"allow.json")}), std::string("the catalog was made by a newer version of OTARU"));
    spit(lib.root / L"New.otaru" / L"catalog.json", "{");
    CHECK_EQ(reason({L"--catalog", w(lib.root / L"New.otaru"), L"--config", w(lib.root / L"allow.json")}), std::string("the catalog could not be read; try again"));
    Tools slash({L"--catalog", w(lib.dir / L""), L"--config", w(lib.root / L"allow.json")});   // as a shell completes a folder's name
    CHECK(slash.ok("find_photos").at("total") == 7);
}

// Registered without --catalog (owner 2026-12-31), Settings › Catalogs AI Can See on "All catalogs": every catalog app.json names, each photo with its own catalog's edits.
void test_all_catalogs(const Library& lib) {
    const fs::path second = lib.root / L"Second.otaru", config = lib.root / L"all.json", gone = lib.root / L"Gone.otaru";
    {
        const std::unique_ptr<Catalog> c = Catalog::open(second, true);
        c->add_photos({lib.p[2], lib.p[5]});   // both are in the first catalog too
        save(c->edits_dir(), lib.p[2], app_default_settings(), {4, Flag::None, Label::Green});
    }
    std::wstring upper = w(lib.dir);
    std::ranges::transform(upper, upper.begin(), [](wchar_t c) { return c < 128 ? wchar_t(towupper(c)) : c; });
    const Json last = {{"path", narrow(w(lib.p[2].path))}, {"copy", 0}};
#ifdef _WIN32
    const std::string network = "\\\\SECRETDIR\\share\\Net.otaru";
#else
    const std::string network = narrow(w(gone));   // no network names here
#endif
    spit(config, Json{{"ai_all_catalogs", true},
                      {"last_catalog", narrow(w(lib.dir))},
                      {"recent_catalogs", {narrow(upper), network, narrow(w(gone))}},   // the first one again; a network folder
                      {"last_photos", {{narrow(w(second)), last}}}}.dump());
    Tools t({L"--config", w(config)});
    CHECK(t.tools.size() == 8 && t.tools[0].name == "list_catalogs");
    const Json first_answer = t.ok("list_catalogs"), list = first_answer.at("catalogs");
    CHECK(first_answer.at("notice").get<std::string>().find("Anthropic") != std::string::npos);
    CHECK(list.size() == 3 && list[0].at("name") == "My" && list[0].at("current") == true && list[0].at("available") == true);
    CHECK(list[1].at("name") == "Gone" && list[1].at("available") == false && list[2].at("name") == "Second" && list[2].at("current") == false);
    const std::string mine = list[0].at("id"), other = list[2].at("id"), key = photo_key(lib.p[2]);

    const Json now = t.ok("find_photos");
    CHECK(now.at("total") == 7 && now.at("catalog") == Json({{"id", mine}, {"name", "My"}}) && !now.contains("notice"));   // said once
    const Json there = t.ok("find_photos", {{"catalog", other}, {"rating_at_least", 4}});
    CHECK(there.at("total") == 1 && there.at("photos")[0].at("id") == other + "/" + key && there.at("catalog").at("name") == "Second");
    // the same file in two catalogs, whatever was opened last
    CHECK(t.ok("get_photo", {{"id", mine + "/" + key}}).at("rating") == 0 && t.ok("get_photo", {{"id", other + "/" + key}}).at("rating") == 4);
    CHECK(t.ok("get_photo", {{"id", other + "/" + key}}).at("id") == other + "/" + key);
    for (const std::string& id : {key, "/" + key, mine + "/", mine + "/x"}) CHECK_EQ(t.refused("get_photo", {{"id", id}}), std::string("no such photo; call find_photos again"));
    for (const char* tool : {"get_photo", "render_photo"}) CHECK_EQ(t.refused(tool, {{"id", "0123456789abcdef/" + key}}), std::string("no such catalog; call list_catalogs"));
    CHECK_EQ(t.refused("find_photos", {{"catalog", narrow(w(lib.dir))}}).substr(0, 8), std::string("catalog:"));   // a path is too long, or no id
    CHECK_EQ(t.refused("find_photos", {{"catalog", "C:\\x.otaru"}}), std::string("no such catalog; call list_catalogs"));
    CHECK(t.refused("find_photos", {{"catalog", list[1].at("id")}}).starts_with("the catalog was not found"));
    CHECK_EQ(t.refused("change_settings", {{"photo_id", key}, {"changes", {{"exposure_ev", 1}}}}), std::string("photo_id: not an id from get_current_photo"));
    CHECK(t.refused("change_settings", {{"photo_id", mine + "/" + key}, {"changes", {{"exposure_ev", 1}}}}).starts_with("OTARU is not running"));

    const QTemporaryDir elsewhere;
    const fs::path out = normal_path(elsewhere.path().toStdWString());
    Tools e({L"--config", w(config), L"--export-dir", w(out)});
    const Json r = e.ok("export_photos", {{"ids", {other + "/" + key, mine + "/" + key, "x"}}});
    CHECK(r.at("written").empty() && r.at("failed").size() == 3 && r.at("failed")[0].at("why") == "file not found; its drive may be disconnected" &&
          r.at("failed")[1].at("why") == "a photo of another catalog; export it in a call of its own" && r.at("failed")[2].at("why") == "no such photo; call find_photos again");
    CHECK_EQ(e.refused("export_photos", {{"ids", {"x"}}}), std::string("no such photo; call find_photos again"));
    Tools inside({L"--config", w(config), L"--export-dir", w(lib.dir)});   // of the other catalog's folder
    CHECK_EQ(inside.refused("export_photos", {{"ids", {other + "/" + key}}}), std::string("the export folder is inside the catalog's own folder; choose another one"));
    Tools one({L"--catalog", w(second), L"--config", w(config)});   // --catalog: that one only, and its ids as before
    CHECK(one.tools.size() == 7 && one.ok("find_photos").at("photos")[0].at("id").get<std::string>().size() == 16);
    CHECK(one.refused("find_photos", {{"catalog", mine}}) == "catalog: no such argument");
}

// Settings › Catalogs AI Can See (owner 2027-01-01): nothing at first; the ticked ones; a change counts at the next call of the same server.
void test_allowed(const Library& lib) {
    const fs::path second = lib.root / L"Second.otaru", config = lib.root / L"some.json";   // test_all_catalogs made it
    const std::string key = photo_key(lib.p[2]), none = "the user has let AI programs see no catalog here";
    const auto choose = [&](bool all, const std::vector<std::string>& ticked) {
        spit(config, Json{{"last_catalog", narrow(w(lib.dir))}, {"recent_catalogs", {narrow(w(lib.dir)), narrow(w(second))}}, {"ai_all_catalogs", all}, {"ai_catalogs", ticked}}.dump());
    };
    choose(false, {});
    Tools t({L"--config", w(config)}), one({L"--catalog", w(lib.dir), L"--config", w(config)});
    CHECK(t.ok("list_catalogs").at("catalogs").empty());
    for (Tools* x : {&t, &one}) {
        for (const char* tool : {"find_photos", "get_current_photo"}) CHECK(x->refused(tool).starts_with(none));
        for (const char* tool : {"get_photo", "render_photo"}) CHECK(x->refused(tool, {{"id", x == &t ? "x/" + key : key}}).starts_with(none));
        CHECK(x->refused("change_settings", {{"photo_id", key}, {"changes", {{"exposure_ev", 1}}}}).starts_with(none));
    }
    choose(true, {});
    const Json both = t.ok("list_catalogs").at("catalogs");
    CHECK(both.size() == 2 && one.ok("find_photos").at("total") == 7);
    const std::string mine = both[0].at("id"), other = both[1].at("id");

    std::wstring upper = w(second);
#ifdef _WIN32
    std::ranges::transform(upper, upper.begin(), [](wchar_t c) { return c < 128 ? wchar_t(towupper(c)) : c; });
#endif
    choose(false, {narrow(upper)});   // the second only; the current one is not
    const Json list = t.ok("list_catalogs").at("catalogs");
    CHECK(list.size() == 1 && list[0].at("id") == other && list[0].at("current") == false);
    CHECK(t.ok("find_photos", {{"catalog", other}}).at("total") == 2 && t.ok("get_photo", {{"id", other + "/" + key}}).at("rating") == 4);
    CHECK(t.refused("find_photos").starts_with("the current catalog is not one the user lets AI programs see"));
    CHECK_EQ(t.refused("find_photos", {{"catalog", mine}}), std::string("no such catalog; call list_catalogs"));
    for (const char* tool : {"get_photo", "render_photo"}) CHECK_EQ(t.refused(tool, {{"id", mine + "/" + key}}), std::string("no such catalog; call list_catalogs"));
    CHECK_EQ(t.refused("change_settings", {{"photo_id", mine + "/" + key}, {"changes", {{"exposure_ev", 1}}}}), std::string("photo_id: not an id from get_current_photo"));
    CHECK(one.refused("find_photos").starts_with(none));   // registered with the first one: this alone is no permission

    const QTemporaryDir elsewhere;
    Tools e({L"--config", w(config), L"--export-dir", normal_path(elsewhere.path().toStdWString()).wstring()});
    CHECK_EQ(e.refused("export_photos", {{"ids", {mine + "/" + key}}}), std::string("no such catalog; call list_catalogs"));
    CHECK(e.ok("export_photos", {{"ids", {other + "/" + key}}}).at("written").empty());   // its file is not there
    Tools inside({L"--config", w(config), L"--export-dir", w(lib.dir)});   // a catalog it may not see is still never written into
    CHECK_EQ(inside.refused("export_photos", {{"ids", {other + "/" + key}}}), std::string("the export folder is inside the catalog's own folder; choose another one"));
    Tools bound({L"--catalog", w(second), L"--config", w(config), L"--export-dir", w(lib.dir)});   // registered with one: the same
    CHECK_EQ(bound.refused("export_photos", {{"ids", {key}}}), std::string("the export folder is inside the catalog's own folder; choose another one"));
}

// The threads' pass gives what one record at a time gives, also when it is stopped half way.
void test_threads(const fs::path& root) {
    constexpr size_t kPhotos = 400;
    const fs::path dir = root / L"Threads.otaru";
    const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
    std::vector<PhotoRef> photos;
    for (size_t i = 0; i < kPhotos; ++i) photos.push_back({root / L"unplugged" / (L"T" + std::to_wstring(i) + L".ARW"), 100 + i, 7, 0});
    c->add_photos(photos);
    EditStore store(c->edits_dir());
    const auto put = [&](size_t i, int rating) {
        PhotoRecord r;
        r.photo = photos[i];
        r.start = app_default_settings();
        r.start_meta = {rating, Flag(i % 3), Label(i % 6)};
        RenderSettings s = r.start;
        if (i % 2) s.film = "kodak_portra_400";
        if (i % 5) r.steps.push_back({"film", s, false, {}}), r.steps.back().meta = r.start_meta;
        r.position = r.steps.size();
        store.save(r);
    };
    for (size_t i = 0; i < kPhotos; ++i)
        if (i % 7) put(i, int(i % 6));   // the others were never edited
    store.flush();
    const auto file = [&](size_t i) { return c->edits_dir() / (photo_key(photos[i]) + ".json"); };
    for (const size_t i : {size_t(1), size_t(100), size_t(398)}) spit(file(i), "{broken");
    fs::copy_file(file(5), file(9), fs::copy_options::overwrite_existing);   // the record of another photo

    mcp::LibraryView one(dir), many(dir), stopped(dir);
    std::atomic<bool> stop{false};
    const auto no_progress = [](size_t, size_t) {};
    const auto same = [&] {
        size_t edited = 0;
        EditStore app(c->edits_dir());   // what the app reads
        for (const PhotoRef& p : photos) {
            PhotoState a;
            a.film = app_default_settings().film;
            try {
                if (const auto r = app.load(p)) a.meta = current_meta(*r), a.edited = is_edited(*r), a.film = current_film(*r);
            } catch (const RecordError&) {
            }
            for (mcp::LibraryView* v : {&one, &many, &stopped}) {
                const PhotoState b = v->state(p, true, false, false);
                CHECK(a.meta == b.meta && a.edited == b.edited && a.film == b.film);
            }
            edited += a.edited;
        }
        return edited;
    };
    for (mcp::LibraryView* v : {&one, &many, &stopped}) v->refresh();
    fs::remove(file(50));   // gone since the listing
    const size_t files = kPhotos - (kPhotos + 6) / 7;
    CHECK_EQ(many.read_records(stop, no_progress), files);
    CHECK_EQ(many.read_records(stop, no_progress), size_t(0));   // the broken ones not twice in one call
    stop = true;
    CHECK_EQ(stopped.read_records(stop, no_progress), files);
    stop = false;
    CHECK(same() > 100);

    QThread::msleep(20);
    put(8, 5);
    store.flush();
    fs::remove(file(1));   // was broken; `store` would not write a file that another took away
    save(c->edits_dir(), photos[1], app_default_settings(), {4, Flag::None, Label::None});
    for (mcp::LibraryView* v : {&one, &many, &stopped}) v->refresh();
    CHECK_EQ(many.read_records(stop, no_progress), size_t(5));   // the two saved, the two still broken and the other photo's
    same();
    CHECK(many.state(photos[8], true, false, false).meta.rating == 5 && many.state(photos[1], true, false, false).meta.rating == 4);
}

double peak_mb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS m{};
    GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
    return double(m.PeakWorkingSetSize) / 1048576;
#else
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return double(u.ru_maxrss) / 1048576;   // bytes on a Mac
#endif
}

int bench() {
    constexpr size_t kPhotos = 50'000, kFolders = 250, kSteps = 10;
    QTemporaryDir tmp;
    const fs::path dir = fs::path(tmp.path().toStdWString()) / L"Big.otaru", allow = fs::path(tmp.path().toStdWString()) / L"allow.json";
    spit(allow, R"({"ai_all_catalogs":true})");
    std::vector<PhotoRef> photos;
    for (size_t i = 0; i < kPhotos; ++i)
        photos.push_back({L"C:\\otaru-mcp-bench\\F" + std::to_wstring(i % kFolders) + L"\\DSC" + std::to_wstring(i) + L".ARW", 24'000'000 + i, 1'700'000'000'000 + int64_t(i), 0});
    {
        const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos(photos);
        fs::create_directories(c->edits_dir());
        size_t bytes = 0;
        for (size_t i = 0; i < kPhotos; ++i) {
            PhotoRecord r;
            r.photo = photos[i];
            r.start = app_default_settings();
            RenderSettings s = r.start;
            s.film = i % 2 ? "kodak_portra_400" : "";
            for (size_t n = 0; n < kSteps; ++n) {
                s.exposure_ev = double(n) / 10;
                r.steps.push_back({"exposure_ev", s, false, {}});
                r.steps.back().meta.rating = int(i % 6);
            }
            r.position = kSteps;
            Json j = Json::parse(record_json(r).dump());
            j["rev"] = 1;
            const std::string text = j.dump();
            bytes += text.size();
            spit(c->edits_dir() / (photo_key(photos[i]) + ".json"), text);
        }
        std::printf("%zu photos, a record of %zu steps each, %.1f KB on average\n", kPhotos, kSteps, double(bytes) / kPhotos / 1024);
        std::vector<std::pair<fs::path, PhotoMetadata>> texts;
        for (size_t i = 0; i < kPhotos; ++i) {
            PhotoMetadata m;
            m.keywords = {L"Trip > Kyoto", L"k" + std::to_wstring(i % 100)};
            m.fields[size_t(MetaField::Title)] = L"Title " + std::to_wstring(i);
            texts.emplace_back(photos[i].path, std::move(m));
        }
        MetadataStore(c->metadata_file()).set(texts);
        FolderIndex index(c->index_dir(), [](const fs::path&) { return header("2026:01:10 08:00:00", "SONY", "ILCE-7M4"); });
        std::atomic<bool> done{false};
        index.on_done = [&] { done = true; };
        index.want(photos, true);
        while (!done) QThread::msleep(5);
    }
    std::printf("made; peak working set %.0f MB (the making's own)\n", peak_mb());
    std::fflush(stdout);
    {   // cancelled one second into the pass
        Tools t({L"--catalog", dir.wstring(), L"--config", allow.wstring()});
        Clock::time_point when;
        const std::unique_ptr<QThread> canceller(QThread::create([&] {
            QThread::msleep(1'000);
            when = Clock::now();
            t.cancelled = true;
        }));
        canceller->start();
        size_t told = 0;
        ToolContext context{[&](double, double) { ++told; }, t.cancelled};
        const bool error = mcp::call(t.tools[0], {{"rating_at_least", 5}}, context).error;
        const Clock::time_point end = Clock::now();
        canceller->wait();
        std::printf("cancelled after 1 s: ended %.0f ms later (%s), progress told %zu times\n", std::chrono::duration<double, std::milli>(end - when).count(),
                    error ? "refused" : "it had finished", told);
    }
    Tools t({L"--catalog", dir.wstring(), L"--config", allow.wstring()});
    std::printf("find_photos with limit 200: %zu characters\n", t.ok("find_photos", {{"limit", 200}}).dump().size());
    const auto time = [&](const char* what, const Json& args) {
        const Clock::time_point start = Clock::now();
        const Json r = t.ok("find_photos", args);
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS m{};
        GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
        const double used = double(m.WorkingSetSize) / 1048576;
#else
        const double used = peak_mb();
#endif
        std::printf("%-46s %8.0f ms, %s found, working set %.0f MB\n", what, std::chrono::duration<double, std::milli>(Clock::now() - start).count(), r.at("total").dump().c_str(), used);
        std::fflush(stdout);
    };
    time("first, no condition", Json::object());
    time("first by rating (every record read)", {{"rating_at_least", 5}});
    time("second by rating", {{"rating_at_least", 5}});
    save(dir / L"edits", photos[0], app_default_settings(), {5, Flag::Pick, Label::Red});
    time("by rating after one record changed", {{"rating_at_least", 5}});
    time("first by text", {{"text", "title 499"}});
    time("second by text", {{"text", "title 499"}});
    time("first by camera and date", {{"camera", "sony"}, {"from", "2026-01-01"}});
    time("second by camera and date", {{"camera", "sony"}, {"from", "2026-01-01"}});
    // where the first call's time goes, on 5,000 records: the file (opened before, so without a virus scanner's first look), the record, the edited mark
    std::vector<std::string> texts;
    std::vector<PhotoRecord> records;
    const auto part = [](const char* what, const auto& work) {
        const Clock::time_point start = Clock::now();
        for (size_t i = 0; i < 5'000; ++i) work(i);
        std::printf("%-46s %8.3f ms a photo\n", what, std::chrono::duration<double, std::milli>(Clock::now() - start).count() / 5'000);
    };
    std::string why;
    part("read the file", [&](size_t i) { texts.push_back(read_file(dir / L"edits" / (photo_key(photos[i]) + ".json"), why).value_or("")); });
    part("make the record of it", [&](size_t i) { records.push_back(record_from(Json::parse(texts[i]))); });
    size_t edited = 0;
    part("is_edited", [&](size_t i) { edited += is_edited(records[i]); });
    CHECK(edited == 4'999);   // the first was put back above
    // the same parts on several threads: what a record costs one thread while the others work too
    std::vector<Json> parsed;
    for (const std::string& text : texts) parsed.push_back(Json::parse(text));
    const auto spread = [](const char* what, const auto& work) {
        std::printf("%-20s", what);
        for (const int threads : {1, 4, 8, 16}) {
            const Clock::time_point start = Clock::now();
            std::vector<std::unique_ptr<QThread>> pool;
            for (int t = 0; t < threads; ++t) {
                pool.emplace_back(QThread::create([&work, t] { for (size_t i = 0; i < 1'000; ++i) work((i * 5 + size_t(t) * 311) % 5'000); }));
                pool.back()->start();
            }
            for (const auto& t : pool) t->wait();
            std::printf("  %2d: %.3f ms", threads, std::chrono::duration<double, std::milli>(Clock::now() - start).count() / 1'000);
        }
        std::printf("\n");
        std::fflush(stdout);
    };
    volatile size_t sink = 0;
    spread("Json::parse", [&](size_t i) { if (Json::parse(texts[i]).empty()) sink = i; });   // strtod's lock: read_facts lets one thread at a time parse
    spread("record_from", [&](size_t i) { if (record_from(parsed[i]).steps.empty()) sink = i; });
    spread("is_edited", [&](size_t i) { if (is_edited(records[i])) sink = i; });
    spread("the file", [&](size_t i) { std::string no; if (!read_file(dir / L"edits" / (photo_key(photos[i]) + ".json"), no)) sink = i; });
    return check_result();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::string(argv[1]) == "--bench") return bench();
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    Library lib(normal_path(tmp.path().toStdWString()), argv[1]);
    {
        Tools t({L"--catalog", w(lib.dir), L"--config", w(lib.root / L"allow.json")});
        test_find(t, lib);
        test_get(t, lib);
        test_list(t);
        test_render_arguments(t, lib);
        // plan 33 task 4: no OTARU runs beside this program (its folder is in the pipe's name, so one that runs elsewhere does not count); gui_ai has one
        const std::string no_app = "OTARU is not running, or Settings > Allow AI Control is off";
        CHECK_EQ(t.refused("get_current_photo"), no_app);
        CHECK_EQ(t.refused("change_settings", {{"photo_id", "x"}, {"changes", {{"exposure_ev", 1}}}}), no_app);
        CHECK(t.refused("change_settings", {{"photo_id", "x"}, {"changes", {{"text", std::string(2 * 1024 * 1024, 'x')}}}}) == "too much at a time");
        CHECK(t.refused("change_settings").find("photo_id: is needed") != std::string::npos);
        CHECK(t.refused("change_settings", {{"photo_id", 3}, {"changes", "x"}}).find("changes: must be an object") != std::string::npos);
        CHECK(t.refused("get_current_photo", {{"picture", "yes"}}) == "picture: must be true or false");
        test_changes(t, lib);
    }
    test_no_catalog(lib);
    test_all_catalogs(lib);
    test_allowed(lib);
    test_threads(lib.root);
    CHECK(said.size() > 100'000);
    for (const char* secret : {"SECRETDIR", "unplugged", "otaru-raw-samples", "CREATORX", "COPYRIGHTX", "SUBLOCATIONX", "CITYX", "STATEX", "COUNTRYX", "GPS", "atitude", "ongitude", "erial"})
        CHECK(said.find(secret) == std::string::npos);
    return check_result();
}
