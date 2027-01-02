// app_export_presets (plan 30 task 1, R2, R3, R13): ExportSettings as JSON, the three built-in presets and export-presets.json (ExportPresetStore).
// Pure, no window. argv[1] is a scratch folder under the build folder: the user's export-presets.json is never touched.
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/export_presets.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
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
    return d / "export-presets.json";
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

// Every field away from its first value.
ExportSettings all_changed() {
    ExportSettings s;
    s.default_path = false;
    s.folder = L"D:\\사진\\여행";
    s.subfolder_on = true;
    s.subfolder = L"일본";
    s.collision = Collision::Skip;
    s.tmpl = L"{date}-{name} 필름 {seq}";
    s.seq_start = 42;
    s.seq_digits = 4;
    s.ext_upper = true;
    s.format = ImageFormat::Tiff;
    s.bits = 16;
    s.quality = 80;
    s.space = ExportSpace::AdobeRGB;
    s.resize = ExportResize{ResizeMode::Percent, SizeUnit::Mm, 111.5, 222.5, 333.5, 77, 12.5, 250};
    s.resize.canvas_w = 1350, s.resize.canvas_h = 1920, s.resize.canvas_margin = 7.5, s.resize.canvas_black = true;
    s.keep_grain = false;
    s.include = MetaInclude::CopyrightOnly;
    s.leave_gps = false;
    s.leave_serials = false;
    s.open_after = true;
    s.choose_later = true;
    return s;
}

void test_settings_json() {
    // settings_json_round_trip
    const ExportSettings d{}, s = all_changed();
    CHECK(s != d);
    CHECK(export_settings_from_json(export_settings_json(s)) == s);
    CHECK(export_settings_from_json(export_settings_json(d)) == d);
    for (const MetaInclude m : {MetaInclude::All, MetaInclude::CopyrightOnly, MetaInclude::None})
        for (const Collision c : {Collision::Ask, Collision::NewName, Collision::Overwrite, Collision::Skip})
            for (const ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff, ImageFormat::Png}) {
                ExportSettings t = s;
                t.include = m, t.collision = c, t.format = f;
                CHECK(export_settings_from_json(export_settings_json(t)) == t);
            }
    for (const ExportSpace sp : {ExportSpace::sRGB, ExportSpace::DisplayP3, ExportSpace::AdobeRGB, ExportSpace::ProPhotoRGB, ExportSpace::Rec709G24}) {
        ExportSettings t = s;
        t.space = sp;
        CHECK(export_settings_from_json(export_settings_json(t)) == t);
    }
    for (const ResizeMode m : {ResizeMode::Original, ResizeMode::WidthHeight, ResizeMode::LongEdge, ResizeMode::ShortEdge,
                               ResizeMode::Dimensions, ResizeMode::Megapixels, ResizeMode::Percent, ResizeMode::Canvas})
        for (const SizeUnit u : {SizeUnit::Px, SizeUnit::Inch, SizeUnit::Cm, SizeUnit::Mm}) {
            ExportSettings t = s;
            t.resize.mode = m, t.resize.unit = u;
            CHECK(export_settings_from_json(export_settings_json(t)) == t);
        }
    const json j = json::parse(export_settings_json(s));   // R13's names
    CHECK(j.at("default_path") == false && j.at("folder") == "D:\\사진\\여행" && j.at("subfolder_on") == true && j.at("collision") == "skip" &&
          j.at("template") == "{date}-{name} 필름 {seq}" && j.at("seq_start") == 42 && j.at("seq_digits") == 4 && j.at("ext_upper") == true &&
          j.at("format") == "tiff" && j.at("bits") == 16 && j.at("quality") == 80 && j.at("color_space") == "Adobe RGB (1998)" &&
          j.at("keep_grain") == false && j.at("metadata") == "copyright" && j.at("leave_gps") == false && j.at("leave_serials") == false &&
          j.at("open_after") == true && j.at("resize").at("mode") == "percent" && j.at("resize").at("megapixels") == 12.5 &&
          j.at("resize").at("percent") == 250);
    CHECK(!j.contains("watermark"));   // Q2: the settings do not hold the watermark
    // new_keys_round_trip, old_file_reads_off (plan 31 task 1, R3)
    CHECK(j.at("choose_later") == true);
    CHECK(!export_settings_from_json(R"({"default_path":true,"open_after":true})").choose_later);
    CHECK(export_settings_from_json(R"({"choose_later":1})") == d);

    // settings_json_unknown (Review Focus 3): each key on its own
    const ExportSettings u = export_settings_from_json(
        R"j({"format":"heic","bits":12,"quality":77,"collision":3,"seq_digits":9,"metadata":"some","x":1,
            "template":"T-{seq}","seq_start":5,"default_path":false,"color_space":"Adobe RGB (1998)","leave_gps":false,
            "resize":{"mode":"fit","edge":2000,"percent":5000,"megapixels":0.001,"ppi":150}})j");
    CHECK(u.format == ImageFormat::Jpeg && u.bits == 8 && u.quality == 95 && u.collision == Collision::NewName && u.seq_digits == 1 &&
          u.include == MetaInclude::All);
    CHECK(u.tmpl == L"T-{seq}" && u.seq_start == 5 && !u.default_path && u.space == ExportSpace::AdobeRGB && !u.leave_gps);
    CHECK(u.resize.mode == ResizeMode::Original && u.resize.edge == 2000 && u.resize.ppi == 150 && u.resize.percent == 100 && u.resize.megapixels == 0);
    CHECK(j.at("resize").at("canvas_w") == 1350 && j.at("resize").at("canvas_black") == true);
    const ExportResize c = export_settings_from_json(   // a size out of range keeps the default
        R"({"resize":{"mode":"canvas","canvas_w":100000,"canvas_h":0,"canvas_margin":-1,"canvas_black":1}})").resize;
    CHECK(c.mode == ResizeMode::Canvas && c.canvas_w == 1080 && c.canvas_h == 1440 && c.canvas_margin == 3 && !c.canvas_black);
    for (const char* bad : {"", "[]", "5", "{not json", "null", "{}"}) CHECK(export_settings_from_json(bad) == d);
    CHECK(export_settings_from_json(R"({"template":""})") == d);   // an empty template is the first one
    CHECK(export_settings_from_json(R"({"seq_start":1000000,"seq_digits":0,"bits":16,"quality":100,"seq_start_x":1})").seq_start == 1);
    CHECK(export_settings_from_json(R"({"seq_start":999999})").seq_start == 999999 && export_settings_from_json(R"({"seq_start":-1})").seq_start == 1);
    CHECK(export_settings_from_json(R"({"bits":16,"quality":100})").bits == 16 && export_settings_from_json(R"({"quality":100})").quality == 100);
    CHECK(export_settings_from_json(R"({"default_path":1,"keep_grain":"no","open_after":null})") == d);
}

void test_builtins() {
    set_language(Lang::En);
    const std::vector<ExportPreset> b = builtin_export_presets();
    CHECK(b.size() == 4);
    CHECK(b[0].id == "builtin-jpeg-original" && b[1].id == "builtin-jpeg-2048" && b[2].id == "builtin-instagram-3x4" && b[3].id == "builtin-tiff16-adobe");
    for (const ExportPreset& p : b) CHECK(p.builtin);
    CHECK(b[0].name == L"JPEG sRGB, original size" && b[0].settings == ExportSettings{});
    ExportSettings jpeg;
    jpeg.quality = 80, jpeg.resize.mode = ResizeMode::LongEdge, jpeg.resize.edge = 2048;
    CHECK(b[1].name == L"JPEG sRGB, 2048 px long edge, quality 80" && b[1].settings == jpeg);
    ExportSettings tiff;
    tiff.format = ImageFormat::Tiff, tiff.bits = 16, tiff.space = ExportSpace::AdobeRGB, tiff.resize.ppi = 300;
    ExportSettings instagram;
    instagram.resize.mode = ResizeMode::Canvas;
    CHECK(b[2].name == L"Instagram post 3:4, 1080 \u00d7 1440 px" && b[2].settings == instagram);
    CHECK(b[3].name == L"TIFF 16-bit Adobe RGB, 300 ppi" && b[3].settings == tiff);
    set_language(Lang::Ko);
    const std::vector<ExportPreset> k = builtin_export_presets();
    CHECK(k[0].name == L"JPEG sRGB, 원본 크기" && k[1].name == L"JPEG sRGB, 긴 변 2048 px, 품질 80" && k[3].name == L"TIFF 16-bit Adobe RGB, 300 ppi");
    CHECK(k[0].id == b[0].id);
    ExportPresetStore st{fs::path{}};
    CHECK(st.find("builtin-jpeg-2048") && st.find("builtin-jpeg-2048")->name == L"JPEG sRGB, 긴 변 2048 px, 품질 80" && st.find("builtin-jpeg-2048")->builtin);
    set_language(Lang::En);
    CHECK(st.find("builtin-jpeg-2048")->name == L"JPEG sRGB, 2048 px long edge, quality 80");
    CHECK(!st.find("nope") && st.list().empty());
}

void test_missing_file() {
    const fs::path f = fresh("missing");
    ExportPresetStore st(f);
    CHECK(st.list().empty() && st.writable() && !st.read_error());
    CHECK(!fs::exists(f));   // opening writes nothing
    ExportPresetStore mem{fs::path{}};   // in memory: nothing to write to, and add still works
    CHECK(mem.writable());
}

void test_add_update_remove() {
    const fs::path f = fresh("crud");
    ExportPresetStore st(f);
    const ExportSettings s = all_changed();
    const ExportPreset a = st.add(L"  Web  ", s);   // trimmed
    CHECK(a.name == L"Web" && a.id.size() == 16 && !a.builtin && a.settings == s);
    CHECK(std::all_of(a.id.begin(), a.id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
    const ExportPreset b = st.add(L"web", ExportSettings{});   // the same name, case ignored
    CHECK(b.name == L"web (2)");
    const ExportPreset c = st.add(L"Web", ExportSettings{});
    CHECK(c.name == L"Web (3)" && st.list().size() == 3 && a.id != b.id);
    {
        const ExportPresetStore again(f);   // the file read again is the same list
        CHECK(again.list() == st.list() && again.writable() && !again.read_error());
        CHECK(again.find(a.id) && again.find(a.id)->settings == s);
    }
    ExportSettings changed = s;
    changed.quality = 90, changed.tmpl = L"{name}_x";
    st.update(b.id, changed);
    CHECK(st.find(b.id)->settings == changed && st.find(b.id)->name == L"web (2)" && st.find(a.id)->settings == s);
    CHECK(ExportPresetStore(f).list() == st.list());
    st.remove(a.id);
    CHECK(st.list().size() == 2 && !st.find(a.id) && st.list()[0].id == b.id);
    CHECK(ExportPresetStore(f).list() == st.list());
    // the built-in ones cannot be changed, and nothing unknown can
    CHECK(throws_as<std::out_of_range>([&] { st.update("builtin-jpeg-original", changed); }));
    CHECK(throws_as<std::out_of_range>([&] { st.remove("builtin-jpeg-original"); }));
    CHECK(throws_as<std::out_of_range>([&] { st.update("0000000000000000", changed); }));
    CHECK(throws_as<std::out_of_range>([&] { st.remove("0000000000000000"); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"", s); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"   ", s); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.add(std::wstring(65, L'x'), s); }));
    CHECK(st.add(std::wstring(64, L'x'), s).name.size() == 64);
    CHECK(st.list().size() == 3);
    const json file = json::parse(slurp(f));   // no_watermark_key (Q2) and the file's shape
    CHECK(file.at("version") == 1 && file.at("presets").size() == 3);
    for (const json& p : file.at("presets")) CHECK(p.at("settings").is_object() && !p.at("settings").contains("watermark") && p.contains("id") && p.contains("name"));
}

void test_broken_read_only() {
    const fs::path f = fresh("broken");
    spit(f, "{not json");
    ExportPresetStore st(f);
    CHECK(st.list().empty() && st.read_error() && !st.writable());
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"A", ExportSettings{}); }));
    CHECK(slurp(f) == "{not json");
    for (const char* text : {"[]", "{\"version\":1}", "{\"presets\":5}", ""}) {   // valid or empty, but not a presets file: the same
        spit(f, text);
        const ExportPresetStore other(f);
        CHECK(other.list().empty() && other.read_error() && !other.writable());
        CHECK(slurp(f) == text);
    }
}

void test_newer_read_only() {
    const fs::path f = fresh("newer");
    const std::string text = R"({"version":2,"presets":[{"id":"0123456789abcdef","name":"Future","settings":{"quality":80}}]})";
    spit(f, text);
    ExportPresetStore st(f);
    CHECK(st.list().size() == 1 && st.list()[0].name == L"Future" && st.list()[0].settings.quality == 80 && !st.writable() && !st.read_error());
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"A", ExportSettings{}); }));
    CHECK(throws_as<std::runtime_error>([&] { st.update("0123456789abcdef", ExportSettings{}); }));
    CHECK(throws_as<std::runtime_error>([&] { st.remove("0123456789abcdef"); }));
    CHECK(slurp(f) == text && st.list().size() == 1);
}

void test_entries() {   // an entry that cannot be used is left out, the rest are read
    const fs::path f = fresh("entries");
    spit(f, R"({"version":1,"presets":[
        {"id":"aaaaaaaaaaaaaaaa","name":"One","settings":{"quality":90}},
        {"id":"aaaaaaaaaaaaaaaa","name":"Same id","settings":{}},
        {"id":"","name":"No id","settings":{}},
        {"id":"bbbbbbbbbbbbbbbb","name":"","settings":{}},
        {"id":"cccccccccccccccc","name":"No settings"},
        {"id":"builtin-jpeg-original","name":"Shadow","settings":{}},
        5,
        {"id":"dddddddddddddddd","name":"Two","settings":{"format":"png","bits":16}}]})");
    const std::string before = slurp(f);
    ExportPresetStore st(f);
    // fix round 1 (minor 4): the usable ones are read, but a file with a skipped entry is read-only like a broken one, so the next write cannot drop it
    CHECK(st.list().size() == 2 && st.list()[0].name == L"One" && st.list()[0].settings.quality == 90 && st.list()[1].id == "dddddddddddddddd" &&
          st.list()[1].settings.format == ImageFormat::Png && !st.writable() && st.read_error());
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"A", ExportSettings{}); }));
    CHECK(slurp(f) == before);
}

void test_bom() {   // fix round 1 (minor 4): Notepad's UTF-8 BOM is skipped
    const fs::path f = fresh("bom");
    spit(f, std::string("\xEF\xBB\xBF") + R"({"version":1,"presets":[{"id":"aaaaaaaaaaaaaaaa","name":"One","settings":{"quality":90}}]})");
    ExportPresetStore st(f);
    CHECK(st.list().size() == 1 && st.list()[0].name == L"One" && st.writable() && !st.read_error());
    st.add(L"Two", ExportSettings{});
    CHECK(ExportPresetStore(f).list().size() == 2);
}

void test_find_by_value() {   // fix round 1 (minor 4): a second find cannot invalidate the first answer
    const ExportPresetStore st{fs::path{}};
    static_assert(std::is_same_v<decltype(st.find("")), std::optional<ExportPreset>>);
    const auto a = st.find("builtin-jpeg-original");
    const auto b = st.find("builtin-jpeg-2048");
    CHECK(a && b && a->id == "builtin-jpeg-original" && b->id == "builtin-jpeg-2048" && a->name != b->name);
}

void test_write_fails_rolls_back() {
    const fs::path f = fresh("rollback");
    ExportPresetStore st(f);
    const ExportPreset a = st.add(L"A", ExportSettings{});
    const ExportPreset b = st.add(L"B", all_changed());
    const std::vector<ExportPreset> before = st.list();
    const std::string bytes = slurp(f);
#ifdef _WIN32
    CHECK(SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
#else
    std::optional<NoReplace> read_only(std::in_place, f);   // a Mac replaces a read-only file by rename: the folder refuses instead
#endif
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"C", ExportSettings{}); }));
    CHECK(st.list() == before);
    CHECK(throws_as<std::runtime_error>([&] { st.update(a.id, all_changed()); }));
    CHECK(st.list() == before);
    CHECK(throws_as<std::runtime_error>([&] { st.remove(b.id); }));
    CHECK(st.list() == before);
#ifdef _WIN32
    SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
#else
    read_only.reset();
#endif
    CHECK(slurp(f) == bytes);
    st.remove(b.id);   // writable again: the same store carries on
    CHECK(st.list().size() == 1 && ExportPresetStore(f).list() == st.list());
    // a folder where the file's folder should be: the first write cannot succeed either
    const fs::path d = g_dir / "rollback2";
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    spit(d / "afile", "x");
    ExportPresetStore bad(d / "afile" / "export-presets.json");
    CHECK(throws_as<std::runtime_error>([&] { bad.add(L"A", ExportSettings{}); }));
    CHECK(bad.list().empty());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_app_export_presets <scratch folder>\n";
        return 2;
    }
    g_dir = fs::path(argv[1]);
    std::error_code ec;
    fs::create_directories(g_dir, ec);
    test_settings_json();
    test_builtins();
    test_missing_file();
    test_add_update_remove();
    test_broken_read_only();
    test_newer_read_only();
    test_entries();
    test_bom();
    test_find_by_value();
    test_write_fails_rolls_back();
    return check_result();
}
