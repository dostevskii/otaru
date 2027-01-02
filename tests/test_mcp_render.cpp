// mcp_render (plan 33 task 3, R6, R10..R13; LABELS gui, CC0 samples): render_photo and export_photos. In this process: the pixels of the app's own batch run,
// the metering and the white balance after a change, names, failures, cancels, no GPS or serial number in a file. Then the real otaru-mcp.exe: cancelled
// over its pipe, killed in the middle of an export, two at once. The samples are read where they are; the catalog, the exports and TMP are in the scratch folder.
// argv: <CC0 samples dir> <scratch folder under the build tree, emptied first> <otaru-mcp.exe>; --measure <samples> <scratch> <exe>: times and memory only.
#include <QCoreApplication>
#include <QDir>
#include <QProcess>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/auto_exposure.hpp"
#include "app/batch_run.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edits.hpp"
#include "app/metadata_store.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/setting_changes.hpp"
#include "app/strings.hpp"
#include "engine/paths.hpp"
#include "export/image_writer.hpp"
#include "mcp/render.hpp"
#include "mcp/tools.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <wincodec.h>
#else
#include "raw/image_frame.hpp"
#endif

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
using otaru::mcp::Tool;
using otaru::mcp::ToolContext;
using otaru::mcp::ToolResult;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {

fs::path samples, root, tmp_dir, server;
std::string said;   // every answer
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
std::wstring w(const fs::path& p) { return p.wstring(); }
std::string bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::map<std::wstring, std::string> all_bytes(const fs::path& dir) {
    std::map<std::wstring, std::string> m;
    for (const auto& e : fs::recursive_directory_iterator(dir)) m[e.path().wstring()] = e.is_directory() ? "folder" : bytes(e.path());
    return m;
}
std::vector<std::string> names_in(const fs::path& dir) {
    std::vector<std::string> v;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().filename() != "OTARU-mcp-render.lock") v.push_back(narrow(e.path().filename().wstring()));   // a Mac's: one, for good (app::hold_name)
    std::ranges::sort(v);
    return v;
}
fs::path fresh(const wchar_t* name) {
    const fs::path d = root / name;
    fs::create_directories(d);
    return d;
}

// The whole picture as 16-bit RGB; empty when any part of it cannot be decoded, or the file ends early
struct Picture {
    unsigned w = 0, h = 0;
    std::vector<uint16_t> px;
    friend bool operator==(const Picture&, const Picture&) = default;
};
Picture decode(const fs::path& f) {
    const raw::ComApartment com;
    const std::string b = bytes(f);
    if (f.extension() == L".jpg" && !b.ends_with("\xFF\xD9")) return {};   // the decoder fills a cut JPEG with grey
    if (f.extension() == L".png" && b.rfind("IEND") != b.size() - 8) return {};   // the last one: 200 MB of packed pixels can say IEND by chance
#ifndef _WIN32
    Picture p;
    try {
        raw::Frame frame;
        raw::open_frame(f, frame);
        std::vector<uint8_t> rgb8;
        raw::frame_codes(f, frame, rgb8, p.px);
        for (uint8_t v : rgb8) p.px.push_back(uint16_t(v * 257));   // as WIC widens them
        p.w = frame.width;
        p.h = frame.height;
    } catch (const raw::RawError&) { p = {}; }
    return p;
#else
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* rgb = nullptr;
    Picture p;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(f.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat48bppRGB, frame, &rgb))) {
        rgb->GetSize(&p.w, &p.h);
        p.px.resize(size_t(p.w) * p.h * 3);
        if (FAILED(rgb->CopyPixels(nullptr, p.w * 6, UINT(p.px.size() * 2), reinterpret_cast<BYTE*>(p.px.data())))) p = {};
    }
    if (rgb) rgb->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    return p;
#endif
}
Picture decode(const std::vector<uint8_t>& jpeg) {
    const fs::path f = root / L"answer.jpg";
    std::ofstream(f, std::ios::binary).write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(jpeg.size()));
    return decode(f);
}

struct Tools {
    std::vector<Tool> tools;
    std::atomic<bool> cancelled{false};
    std::vector<double> progress;   // the seconds between two
    std::function<void()> on_progress = [] {};
    explicit Tools(const std::vector<std::wstring>& args) : tools(mcp::make_tools(mcp::read_options(args))) {}
    ToolResult call(const std::string& name, const Json& args) {
        Clock::time_point last{};
        ToolContext context{[&](double, double) {
                                if (last != Clock::time_point{}) progress.push_back(since(last));
                                last = Clock::now();
                                on_progress();
                            },
                            cancelled};
        ToolResult r = mcp::call(*std::ranges::find(tools, name, &Tool::name), args, context);
        said += r.text + "\n" + r.structured.dump() + "\n";
        CHECK(names_in(tmp_dir).empty());   // R12: the render's file is gone when the answer is there, whatever the answer is
        return r;
    }
    ToolResult ok(const std::string& name, const Json& args) {
        ToolResult r = call(name, args);
        if (r.error) std::printf("%s %s: %s\n", name.c_str(), args.dump().c_str(), r.text.c_str());
        CHECK(!r.error);
        return r;
    }
    std::string refused(const std::string& name, const Json& args) {
        const ToolResult r = call(name, args);
        CHECK(r.error);
        return r.text;
    }
};

struct Library {
    fs::path dir = root / L"SECRETDIR" / L"My.otaru";
    // 0 iPhone (its own film, auto exposure metered already), 1 Canon R5 and 2 Olympus (no record), 3 Sony (set by hand), 4 its file is not there, 5 a copy
    // of 0 without a film
    std::vector<PhotoRef> p;
    std::vector<std::string> id;
    std::vector<RenderSettings> settings;   // as saved
    Library() {
        fs::create_directories(dir.parent_path());
        for (const wchar_t* n : {L"Apple_iPhone_12_Pro_8bit_43.DNG", L"Canon_EOS_R5_32.CR3", L"Olympus_E-M1MarkIII_16bit_43.ORF", L"Sony_ILCE-7M4_14bit_32.ARW"})
            p.push_back(photo_ref(samples / n));
        p.push_back({dir.parent_path() / L"unplugged" / L"DSC1.ARW", 10, 20, 0});
        p.push_back(p[0]);
        p[5].copy = 1;
        const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos(p);
        for (const PhotoRef& r : p) id.push_back(photo_key(r));
        settings.assign(6, app_default_settings());
        settings[0].film = "kodak_portra_400", settings[0].auto_exposure = true, settings[0].ae_ev = 0.75;
        settings[3].film = "kodak_gold_200", settings[3].exposure_ev = -0.25, settings[3].auto_exposure = false;
        settings[5].film.clear(), settings[5].auto_exposure = true;
        EditStore store(c->edits_dir());
        for (const size_t i : {0, 3, 5}) {
            PhotoRecord r;
            r.photo = p[i];
            r.start = app_default_settings();
            r.steps.push_back({"exposure_ev", settings[i], false, {}});
            r.position = 1;
            store.save(r);
        }
        store.flush();
        PhotoMetadata m;
        m.fields[size_t(MetaField::Title)] = L"TITLEX";
        m.fields[size_t(MetaField::Creator)] = L"CREATORX";
        MetadataStore(c->metadata_file()).set({{p[0].path, m}, {p[1].path, m}});
        for (const bool on : {false, true}) std::ofstream(root / (on ? L"on.json" : L"off.json")) << (on ? R"({"auto_exposure":true,"ai_all_catalogs":true})" : R"({"auto_exposure":false,"ai_all_catalogs":true})");
    }
    std::vector<std::wstring> args(const fs::path& out, bool ae = true) const {
        return {L"--catalog", w(dir), L"--config", w(root / (ae ? L"on.json" : L"off.json")), L"--export-dir", w(out)};
    }
};

// What the app's own export of many photos makes of these settings: BatchRun with the window's hooks (MainWindow::batch_prepared), here on the server's
// render thread host, which is the app's RenderThread. items: prepared as the window does, or by hand.
struct App {
    mcp::Renderer renderer;
    const std::atomic<bool> no{false};
    std::vector<fs::path> run(std::vector<BatchItem> items, const ExportSettings& es) {
        ToolContext context{[](double, double) {}, no};
        const BatchResult r = renderer.run(std::move(items), es, OutputGamut::Oklch, {}, {}, {}, context);
        CHECK(r.stop == BatchStop::Finished && r.failed.empty());
        return r.files;
    }
    // one photo with exactly these settings: nothing is metered
    Picture one(const PhotoRef& p, const RenderSettings& s, ExportSettings es) {
        BatchItem item;
        item.photo = p;
        item.settings = s;
        item.path = fresh(L"one") / (L"one" + std::to_wstring(++n) + (es.format == ImageFormat::Jpeg ? L".jpg" : L".tif"));
        const std::vector<fs::path> f = run({item}, es);
        return f.empty() ? Picture{} : decode(f[0]);
    }
    int n = 0;
};
ExportSettings into(const fs::path& dir) {
    ExportSettings es;
    es.default_path = false;
    es.folder = dir;
    es.tmpl = L"{name}";
    return es;
}
ExportSettings small_jpeg(double edge) {
    ExportSettings es;
    es.resize.mode = ResizeMode::LongEdge, es.resize.edge = edge;
    return es;
}

void test_same_pixels(const Library& lib) {
    const fs::path out = fresh(L"out"), app_out = fresh(L"app");
    Tools t(lib.args(out));
    const ToolResult r = t.ok("export_photos", {{"ids", {lib.id[0], lib.id[2], lib.id[3], lib.id[5]}}, {"format", "tiff"}, {"bits", 16}, {"color_space", "display_p3"}});
    const Json written = r.structured.value("written", Json::array());
    CHECK(written.size() == 4 && r.structured.at("failed").empty() && !r.structured.contains("stopped") && r.structured.at("where") == "in the registered export folder");
    CHECK(written[0] == Json({{"id", lib.id[0]}, {"name", "Apple_iPhone_12_Pro_8bit_43.tif"}}) && written[3] == Json({{"id", lib.id[5]}, {"name", "Apple_iPhone_12_Pro_8bit_43_Copy_1.tif"}}));

    App app;
    ExportSettings es = into(app_out);
    es.format = ImageFormat::Tiff, es.bits = 16, es.space = ExportSpace::DisplayP3;
    BatchSources sources;
    EditStore store(lib.dir / L"edits");
    sources.record = [&](const PhotoRef& p) { return store.load(p); };
    sources.auto_exposure = true;
    const std::vector<fs::path> own = app.run(prepare_batch({{lib.p[0], {}, {}}, {lib.p[2], {}, {}}, {lib.p[3], {}, {}}, {lib.p[5], {}, {}}}, es, sources, app.no, {}), es);
    CHECK(own.size() == 4);
    for (size_t i = 0; i < 4 && i < own.size(); ++i) {
        const Picture a = decode(out / own[i].filename()), b = decode(own[i]);
        CHECK(a.w > 3000 && a == b);
    }
    // the settings are the saved ones: the picture is not the default's
    CHECK(decode(own[0]) != decode(own[3]));
    for (const fs::path& f : own) fs::remove(f);

    // render_photo without changes is a small export
    for (const size_t i : {0, 2, 5}) {
        for (const int edge : {1024, 300}) {
            Json args = {{"id", lib.id[i]}};
            if (edge != 1024) args["long_edge"] = edge;
            const ToolResult small = t.ok("render_photo", args);
            const Json one = t.ok("export_photos", {{"ids", {lib.id[i]}}, {"long_edge", edge}}).structured.value("written", Json::array());
            CHECK(one.size() == 1);
            const fs::path f = out / widen(one[0].at("name").get<std::string>());
            const Picture a = decode(small.jpeg), b = decode(f);
            CHECK(a.w > 0 && int(std::max(a.w, a.h)) == edge && a == b);
            CHECK(small.structured.at("id") == lib.id[i] && small.structured.at("width") == a.w && small.structured.at("height") == a.h);
            CHECK(small.structured.at("settings").at("film") == (i == 0 ? "kodak_portra_400" : "none"));
            CHECK(std::string(small.jpeg.begin(), small.jpeg.end()).find("Exif") == std::string::npos);   // R12: no metadata
            fs::remove(f);
        }
    }
    // R10: never enlarged
    const Json big = t.ok("export_photos", {{"ids", {lib.id[0]}}, {"long_edge", 65535}, {"quality", 80}}).structured;
    const Picture full = decode(out / widen(big.at("written")[0].at("name").get<std::string>()));
    CHECK(std::max(full.w, full.h) == 4032);
    for (const auto& e : fs::directory_iterator(out)) fs::remove(e.path());
}

// A change on top of the photo's edits is the picture an export gives once the user has made that change in the window: a step with the settings worked out
// here by hand (s.auto_exposure: the photo's own state), through the app's batch_settings
void test_changes(const Library& lib) {
    const fs::path out = fresh(L"out");
    App app;
    std::optional<Tools> t(std::in_place, lib.args(out));
    const ExportSettings es = small_jpeg(1024);
    const raw::LinearImage iphone = raw::decode_as_shot(lib.p[0].path);
    const std::unique_ptr<const Baked> baked = std::make_unique<const Baked>(load_baked(data_root()));
    const ProfileChoices profiles = read_profile_choices(list_all_profiles(data_dir()), data_dir());
    const auto by_hand = [&](size_t i, const std::vector<SettingChange>& c, Vec2 xy) { return change_settings(lib.settings[i], c, xy, profiles).settings; };
    bool app_switch = true;
    const auto saved_then_exported = [&](size_t i, const RenderSettings& s) {
        PhotoRecord r;
        r.photo = lib.p[i];
        r.steps.push_back({"film", s, false, {}});
        r.position = 1;
        bool meter = false;
        const RenderSettings as = batch_settings(r, lib.p[i], app_switch, meter);
        CHECK(!meter);   // the metered value is in s already
        return app.one(lib.p[i], as, es);
    };
    const auto metered = [&](const RenderSettings& s) { return meter_ae(ae_preview_of(iphone, baked->aces_to_prophoto, s.lens, 1), s.film, s.camera_filter, *baked, data_dir()); };

    {   // another film: metered again through it
        RenderSettings s = by_hand(0, {{"film", std::string("kodak_ektar_100")}}, iphone.as_shot_xy);
        s.ae_ev = metered(s);
        CHECK(s.ae_ev != 0.75);
        const ToolResult r = t->ok("render_photo", {{"id", lib.id[0]}, {"settings", {{"film", "kodak_ektar_100"}}}});
        CHECK(decode(r.jpeg) == saved_then_exported(0, s));
        CHECK(r.structured.at("settings") == settings_json(s, iphone.as_shot_xy));
    }
    {   // the exposure: the number given is the whole exposure, auto exposure off; with another film too
        for (const char* film : {"kodak_portra_400", "kodak_ektar_100"}) {
            RenderSettings s = by_hand(0, {{"film", std::string(film)}, {"exposure_ev", 1.5}}, iphone.as_shot_xy);
            s.auto_exposure = false, s.ae_ev = 0;
            const ToolResult r = t->ok("render_photo", {{"id", lib.id[0]}, {"settings", {{"film", film}, {"exposure_ev", 1.5}}}});
            CHECK(s.exposure_ev == 1.5 && decode(r.jpeg) == saved_then_exported(0, s));
            CHECK(r.structured.at("settings").at("exposure_ev") == 1.5);
        }
    }
    {   // a change that has nothing to do with it keeps the metered value; the white balance starts from the light the photo was taken in
        RenderSettings s = by_hand(0, {{"wb_tint", 20.0}}, iphone.as_shot_xy);
        CHECK(s.ae_ev == 0.75);
        const ToolResult r = t->ok("render_photo", {{"id", lib.id[0]}, {"settings", {{"wb_tint", 20}}}});
        CHECK(decode(r.jpeg) == saved_then_exported(0, s));
        const Json shown = settings_json(s, iphone.as_shot_xy);
        const RenderSettings from_d50 = by_hand(0, {{"wb_tint", 20.0}}, {0.3457, 0.3585});
        CHECK(r.structured.at("settings") == shown && shown != settings_json(from_d50, iphone.as_shot_xy));
    }
    {   // set by hand (Sony): another film meters nothing
        RenderSettings s = by_hand(3, {{"film", std::string("kodak_ektar_100")}}, raw::read_as_shot_xy(lib.p[3].path));
        const ToolResult r = t->ok("render_photo", {{"id", lib.id[3]}, {"settings", {{"film", "kodak_ektar_100"}}}});
        CHECK(decode(r.jpeg) == saved_then_exported(3, s));
    }
    {   // the film off: nothing metered
        const ToolResult r = t->ok("render_photo", {{"id", lib.id[0]}, {"settings", {{"film", "none"}}}});
        RenderSettings s = by_hand(0, {{"film", std::string("none")}}, iphone.as_shot_xy);
        s.ae_ev = 0;
        CHECK(decode(r.jpeg) == saved_then_exported(0, s));
    }
    t.emplace(lib.args(out, app_switch = false));   // the app's switch off: nothing metered, the saved value not used
    {
        RenderSettings s = by_hand(0, {{"film", std::string("kodak_ektar_100")}}, iphone.as_shot_xy);
        s.ae_ev = 0;
        CHECK(decode(t->ok("render_photo", {{"id", lib.id[0]}, {"settings", {{"film", "kodak_ektar_100"}}}}).jpeg) == saved_then_exported(0, s));
        CHECK(decode(t->ok("render_photo", {{"id", lib.id[0]}}).jpeg) == saved_then_exported(0, lib.settings[0]));
    }
}

void test_names_and_failures(const Library& lib) {
    const fs::path out = fresh(L"out");
    Tools t(lib.args(out));
    const std::string iphone = lib.id[0], canon = lib.id[1];
    CHECK(t.ok("export_photos", {{"ids", {iphone}}}).structured.at("written")[0].at("name") == "Apple_iPhone_12_Pro_8bit_43.jpg");
    const std::string first = bytes(out / L"Apple_iPhone_12_Pro_8bit_43.jpg");
    CHECK(!first.empty());
    CHECK(t.ok("export_photos", {{"ids", {iphone, iphone}}}).structured.at("written") == Json({{{"id", iphone}, {"name", "Apple_iPhone_12_Pro_8bit_43-2.jpg"}}}));
    CHECK(bytes(out / L"Apple_iPhone_12_Pro_8bit_43.jpg") == first);

    // only the photo that cannot be exported fails
    const Json mixed = t.ok("export_photos", {{"ids", {lib.id[4], canon, "nope", iphone}}, {"format", "png"}, {"long_edge", 2000}}).structured;
    CHECK(mixed.at("written") == Json({{{"id", canon}, {"name", "Canon_EOS_R5_32.png"}}, {{"id", iphone}, {"name", "Apple_iPhone_12_Pro_8bit_43.png"}}}));
    CHECK(mixed.at("failed") == Json({{{"id", lib.id[4]}, {"name", "DSC1.ARW"}, {"why", "file not found; its drive may be disconnected"}},
                                      {{"id", "nope"}, {"name", nullptr}, {"why", "no such photo; call find_photos again"}}}));
    t.ok("export_photos", {{"ids", {canon}}, {"format", "tiff"}, {"long_edge", 2000}});
    t.ok("export_photos", {{"ids", {canon}}, {"long_edge", 2000}});

    // R10: these two have such entries; the files must not, while the title is there
    for (const size_t i : {0, 1}) {
        const raw::LinearImage img = raw::decode_as_shot(lib.p[i].path);
        int serials = 0, gps = 0;
        for (const raw::ExifTag& tag : img.held) {
            gps += tag.gps;
            if (tag.gps || tag.type != 2 || tag.raw.size() < 5) continue;
            ++serials;
            std::string text(tag.raw.begin(), tag.raw.end());
            text.resize(std::min(text.find('\0'), text.size()));
            for (const auto& e : fs::directory_iterator(out)) CHECK(text.empty() || bytes(e.path()).find(text) == std::string::npos);
        }
        std::printf("%s: %d GPS entries, %d serial numbers in the original\n", narrow(lib.p[i].path.filename().wstring()).c_str(), gps, serials);
        CHECK(gps + serials > 0);
    }
    for (const auto& e : fs::directory_iterator(out)) {
        const bool jpg = e.path().extension() == L".jpg", tif = e.path().extension() == L".tif";
        if (!jpg && !tif) continue;
        const std::wstring ifd = jpg ? L"/app1/ifd" : L"/ifd";
        CHECK(wic::read_text(e.path(), ifd + L"/{ushort=271}").has_value());   // the metadata is read
        for (int g = 0; g < 32; ++g) CHECK(!wic::read_text(e.path(), ifd + L"/gps/{ushort=" + std::to_wstring(g) + L"}"));
        for (const wchar_t* serial : {L"42033", L"42037"}) CHECK(!wic::read_text(e.path(), ifd + L"/exif/{ushort=" + serial + L"}"));
        CHECK(bytes(e.path()).find("TITLEX") != std::string::npos);
    }
    CHECK(said.find("CREATORX") == std::string::npos);
    for (const auto& e : fs::directory_iterator(out)) fs::remove(e.path());
}

void test_cancel(const Library& lib) {
    const fs::path out = fresh(L"out");
    Tools t(lib.args(out));
    const auto cancelled = [&](const std::string& name, const Json& args, std::chrono::milliseconds after, double within) {
        std::atomic<Clock::time_point> at{Clock::time_point::max()};
        std::thread c([&] {
            std::this_thread::sleep_for(after);
            at = Clock::now();
            t.cancelled = true;
        });
        const std::string why = t.refused(name, args);
        const double s = since(at);
        c.join();
        t.cancelled = false;
        std::printf("%s cancelled after %lld ms: ended %.2f s later\n", name.c_str(), (long long)after.count(), s);
        CHECK(why == "cancelled" && s >= 0 && s < within);
    };
    {   // while another server renders
        std::atomic<bool> no{false}, held{false}, let_go{false};
        std::thread other([&] {
            const mcp::Turn turn(no);
            held = true;
            while (!let_go) std::this_thread::sleep_for(5ms);
        });
        while (!held) std::this_thread::sleep_for(5ms);
        cancelled("render_photo", {{"id", lib.id[0]}}, 500ms, 0.5);
        cancelled("export_photos", {{"ids", {lib.id[0]}}}, 500ms, 0.5);
        let_go = true;
        other.join();
    }
    t.ok("render_photo", {{"id", lib.id[0]}});   // the render thread is there now
    cancelled("render_photo", {{"id", lib.id[1]}}, 300ms, 10);    // in the decode
    t.ok("render_photo", {{"id", lib.id[0]}});
    const Json many = {{"ids", {lib.id[0], lib.id[1], lib.id[2], lib.id[3], lib.id[5]}}, {"format", "png"}, {"bits", 16}};
    cancelled("export_photos", many, 700ms, 15);     // in the decodes
    CHECK(names_in(out).size() < 5);                 // the run was stopped, not waited for
    cancelled("export_photos", many, kMac ? 2500ms : 4000ms, 15);    // in the renders and the writes
    for (const auto& e : fs::directory_iterator(out)) {   // what stands is whole; nothing half written is left
        const bool whole = e.path().extension() == L".png" && !decode(e.path()).px.empty();
        CHECK(whole);
        if (!whole) {
            const std::string b = bytes(e.path());
            std::printf("left by the cancel: %s, %zu bytes, IEND first at %zu, last at %zu\n", narrow(e.path().filename().wstring()).c_str(), b.size(), b.find("IEND"), b.rfind("IEND"));
        }
        fs::remove(e.path());
    }
    CHECK(t.ok("export_photos", {{"ids", {lib.id[0]}}}).structured.at("written").size() == 1);
    t.progress.clear();
    t.ok("export_photos", many);
    std::printf("export of 5: %zu notes of progress\n", t.progress.size() + 1);
    CHECK(!t.progress.empty() && std::ranges::min(t.progress) > 0.95);
    for (const auto& e : fs::directory_iterator(out)) fs::remove(e.path());
}

// ---- the real exe

struct Child {
    QProcess p;
    std::string rest;
    explicit Child(const std::vector<std::wstring>& args) {
        QStringList list;
        for (const std::wstring& a : args) list += QString::fromStdWString(a);
        p.setStandardErrorFile(QString::fromStdWString((root / L"stderr.txt").wstring()), QIODevice::Append);
        p.start(QString::fromStdWString(server.wstring()), list);
        CHECK(p.waitForStarted(10'000));
    }
    ~Child() {
        if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(5'000);
        }
    }
    void say(const Json& m) {
        const std::string line = m.dump() + "\n";
        p.write(line.data(), qint64(line.size()));
        CHECK(p.waitForBytesWritten(10'000));
    }
    Json read(int seconds = 180) {   // the next line of stdout, a JSON-RPC message; null when none comes
        size_t end;
        while ((end = rest.find('\n')) == std::string::npos) {
            if (!p.waitForReadyRead(seconds * 1000)) return {};
            rest += p.readAllStandardOutput().toStdString();
        }
        const Json m = Json::parse(rest.substr(0, end), nullptr, false);
        rest.erase(0, end + 1);
        CHECK(m.is_object() && m.value("jsonrpc", "") == "2.0");
        if (m.contains("result") && m["result"].contains("structuredContent")) said += m["result"]["structuredContent"].dump();
        return m;
    }
    void call(int id, const char* name, const Json& args, bool with_progress = false) {
        Json meta = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}, {"io.modelcontextprotocol/clientCapabilities", Json::object()}};
        if (with_progress) meta["progressToken"] = id;
        say({{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", {{"name", name}, {"arguments", args}, {"_meta", meta}}}});
    }
    Json answer(int id) {
        const Json m = read();
        CHECK(m.is_object() && m.value("id", Json()) == id && m.contains("result") && m["result"].value("isError", true) == false);
        return m.is_object() ? m.value("result", Json::object()) : Json::object();
    }
    void close() {
        p.closeWriteChannel();
        CHECK(p.waitForFinished(30'000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
        CHECK(p.readAllStandardOutput().isEmpty() && rest.empty());
    }
};

void test_exe_cancel(const Library& lib) {
    const fs::path out = fresh(L"out");
    Child c(lib.args(out));
    c.call(1, "export_photos", {{"ids", {lib.id[0], lib.id[1], lib.id[2], lib.id[3]}}, {"format", "png"}}, true);
    CHECK(c.read().value("method", "") == "notifications/progress");
    c.say({{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", 1}}}});
    c.call(2, "render_photo", {{"id", lib.id[0]}});
    Json m;
    while ((m = c.read()).is_object() && m.value("method", "") == "notifications/progress") {}   // one may have been on its way
    CHECK(m.is_object() && m.value("id", Json()) == 2 && m.at("result").at("isError") == false);   // the next answer is the next call's: the first has none
    const Json content = m.at("result").at("content");
    CHECK(content.is_array() && std::ranges::any_of(content, [](const Json& j) { return j.at("type") == "image" && j.at("mimeType") == "image/jpeg"; }));
    c.call(3, "export_photos", {{"ids", {lib.id[0], lib.id[1], lib.id[2], lib.id[3], lib.id[5]}}, {"format", "png"}, {"bits", 16}}, true);   // more than a second of work; R3: stdin's end cancels too
    CHECK(c.read().value("method", "") == "notifications/progress");
    const Clock::time_point t = Clock::now();
    c.p.closeWriteChannel();
    CHECK(c.p.waitForFinished(30'000) && c.p.exitCode() == 0);
    std::printf("stdin closed in the middle of an export: ended %.2f s later\n", since(t));
    for (const auto& e : fs::directory_iterator(out)) {
        CHECK(!decode(e.path()).px.empty());
        fs::remove(e.path());
    }
    CHECK(names_in(tmp_dir).empty());
}

void test_killed(const Library& lib) {
    const fs::path out = fresh(L"out");
    const Json ids = {lib.id[0], lib.id[2], lib.id[5], lib.id[1], lib.id[3]};
    for (const char* format : {"png", "tiff", "jpeg"}) {
        {
            Child c(lib.args(out));
            c.call(1, "export_photos", {{"ids", ids}, {"format", format}, {"quality", 100}});
            const auto half = [&] { return std::ranges::any_of(names_in(out), [](const std::string& n) { return n.find(".otaru-tmp") != n.npos; }); };
            const auto whole = [&] { return std::ranges::any_of(names_in(out), [](const std::string& n) { return n.find(".otaru-tmp") == n.npos; }); };
            const Clock::time_point t = Clock::now();
            while (!(whole() && half()) && since(t) < 120 && c.p.state() == QProcess::Running && !c.p.waitForReadyRead(0)) std::this_thread::sleep_for(1ms);
            c.p.kill();
            CHECK(c.p.waitForFinished(10'000));
        }
        const auto after = all_bytes(out);
        size_t finished = 0;
        std::vector<fs::path> left;
        for (const auto& e : fs::directory_iterator(out)) {
            if (e.path().wstring().find(L".otaru-tmp") != std::wstring::npos) {
                left.push_back(e.path());
                std::printf("killed (%s): left %s, %llu bytes\n", format, narrow(e.path().filename().wstring()).c_str(), (unsigned long long)e.file_size());
                continue;
            }
            const Picture p = decode(e.path());
            CHECK(p.w > 3000 && !p.px.empty());   // a finished name is a whole picture
            ++finished;
        }
        std::printf("killed (%s): %zu whole files, %zu left behind\n", format, finished, left.size());
        CHECK(finished > 0);
        // the next server renders at once (the mutex was held) and exports all of them again: nothing that is there is touched, a half file blocks no name
        Child c(lib.args(out));
        c.call(1, "export_photos", {{"ids", ids}, {"format", format}, {"long_edge", 500}});
        const Json r = c.answer(1).value("structuredContent", Json::object());
        CHECK(r.value("written", Json::array()).size() == 5 && r.value("failed", Json::array()).empty());
        c.close();
        for (const auto& [f, b] : after) CHECK(bytes(f) == b);
        for (const auto& e : fs::directory_iterator(out)) fs::remove(e.path());
    }
    // killed in render_photo: what stays in TMP is reported, not asserted
    {
        Child c(lib.args(out));
        c.call(1, "render_photo", {{"id", lib.id[1]}});
        const Clock::time_point t = Clock::now();
        while (names_in(tmp_dir).empty() && since(t) < 30) std::this_thread::sleep_for(5ms);
        std::this_thread::sleep_for(500ms);
        c.p.kill();
        CHECK(c.p.waitForFinished(10'000));
    }
    for (const auto& e : fs::directory_iterator(tmp_dir)) {
        if (!e.is_directory()) continue;
        std::printf("killed (render_photo): left %s in the temporary folder, %zu files in it\n", narrow(e.path().filename().wstring()).c_str(), names_in(e.path()).size());
        for (const auto& f : fs::directory_iterator(e.path())) fs::remove(f.path());
        fs::remove(e.path());
    }
}

void test_two_servers(const Library& lib) {   // the one place where two programs render: exactly two
    const fs::path out = fresh(L"out");
    Child a(lib.args(out)), b(lib.args(out));
    for (int i = 0; i < 2; ++i) {
        for (Child* c : {&a, &b}) c->call(2 * i + 1, "render_photo", {{"id", lib.id[c == &a ? 0 : 2]}});
        for (Child* c : {&a, &b}) c->call(2 * i + 2, "export_photos", {{"ids", {lib.id[0], lib.id[2]}}});
        for (Child* c : {&a, &b}) c->answer(2 * i + 1);
        for (Child* c : {&a, &b}) CHECK(c->answer(2 * i + 2).at("structuredContent").at("written").size() == 2);
    }
    a.close();
    b.close();
    CHECK(names_in(out).size() == 8);   // each file has a name of its own
    for (const auto& e : fs::directory_iterator(out)) {
        CHECK(!decode(e.path()).px.empty());
        fs::remove(e.path());
    }
}

// ---- --measure: the 33 MP sample through the real exe

void memory(const Child& c, const char* when) {
#ifndef _WIN32
    std::printf("  %s: another process's memory is measured on Windows only (pid %lld)\n", when, static_cast<long long>(c.p.processId()));
#else
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(c.p.processId()));
    PROCESS_MEMORY_COUNTERS_EX m{};
    m.cb = sizeof(m);
    GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m));
    CloseHandle(h);
    std::printf("  %s: RAM %zu MiB (most %zu), committed %zu MiB (most %zu)\n", when, m.WorkingSetSize >> 20, m.PeakWorkingSetSize >> 20, m.PrivateUsage >> 20, m.PeakPagefileUsage >> 20);
    QProcess gpu;   // this process's GPU memory, as Windows counts it
    gpu.start("powershell", {"-NoProfile", "-Command",
                             QString("(Get-Counter '\\GPU Process Memory(pid_%1_*)\\Dedicated Usage' -EA SilentlyContinue).CounterSamples | %% { '  GPU {0:N0} MiB' -f ($_.CookedValue/1MB) }")
                                 .replace("%%", "%").arg(c.p.processId())});
    gpu.waitForFinished(20'000);
    std::printf("%s", gpu.readAllStandardOutput().constData());
    std::fflush(stdout);
#endif
}

int measure(const Library& lib) {
    const fs::path out = fresh(L"out");
    for (int run = 1; run <= 3; ++run) {
        Child c(lib.args(out));
        c.call(1, "list_settings", {{"section", "Exposure"}});
        c.answer(1);
        std::printf("server %d\n", run);
        for (int i = 2; i <= 4; ++i) {
            const Clock::time_point t = Clock::now();
            c.call(i, "render_photo", {{"id", lib.id[3]}, {"settings", {{"film", i % 2 ? "kodak_ektar_100" : "kodak_portra_400"}}}});
            c.answer(i);
            std::printf("  render %d: %.2f s\n", i - 1, since(t));
            if (run == 1) memory(c, "after it");
        }
        if (run == 1) {
            std::this_thread::sleep_for(10s);
            memory(c, "10 s idle");
            QProcess most;   // the most GPU memory of this process while it exports five photos of 12 to 45 MP
            most.start("powershell", {"-NoProfile", "-Command",
                                      QString("$m=0; 1..14 | %% { foreach ($s in (Get-Counter '\\GPU Process Memory(pid_%1_*)\\Dedicated Usage' -EA SilentlyContinue).CounterSamples) "
                                              "{ $m=[Math]::Max($m,$s.CookedValue) } }; '  most GPU in the export: {0:N0} MiB' -f ($m/1MB)").replace("%%", "%").arg(c.p.processId())});
            most.waitForStarted();
            const Clock::time_point t = Clock::now();
            c.call(5, "export_photos", {{"ids", {lib.id[0], lib.id[1], lib.id[2], lib.id[3], lib.id[5]}}});
            c.answer(5);
            std::printf("  export of 5: %.2f s\n", since(t));
            memory(c, "after it");
            most.waitForFinished(60'000);
            std::printf("%s", most.readAllStandardOutput().constData());
            std::this_thread::sleep_for(10s);
            memory(c, "10 s idle");
        }
        c.close();
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const bool only_measure = argc == 5 && std::string(argv[1]) == "--measure";
    if (argc != 4 && !only_measure) return 2;
    const QStringList args = QCoreApplication::arguments().mid(only_measure ? 2 : 1);
    samples = args[0].toStdWString(), root = normal_path(args[1].toStdWString()), server = args[2].toStdWString();
    if (root.filename() != L"mcp_render" || root.generic_wstring().find(L"/build/") == std::wstring::npos) return 2;   // it is emptied
    if (!claim_selftest_lock()) {   // one OTARU GPU test at a time
        std::printf("mcp_render: another OTARU self-test holds the lock\n");
        return 1;
    }
    fs::remove_all(root);
    tmp_dir = fresh(L"tmp");
    qputenv("TMP", QString::fromStdWString(tmp_dir.wstring()).toLocal8Bit());   // ours, and the servers' we start
    qputenv("TEMP", qgetenv("TMP"));
#ifndef _WIN32
    qputenv("TMPDIR", qgetenv("TMP"));
#endif
    CHECK(fs::equivalent(QDir::tempPath().toStdWString(), tmp_dir));
    const Library lib;
    if (only_measure) return measure(lib);

    const auto catalog = all_bytes(lib.dir);
    std::map<std::wstring, std::pair<int64_t, int64_t>> originals;
    for (const auto& e : fs::directory_iterator(samples)) originals[e.path().wstring()] = {photo_ref(e.path()).size, photo_ref(e.path()).mtime_ms};
    const std::string iphone = bytes(lib.p[0].path);
    const Clock::time_point t0 = Clock::now();
    const auto part = [&](const char* name, void (*f)(const Library&)) {
        const Clock::time_point t = Clock::now();
        f(lib);
        std::printf("---- %s: %.1f s\n", name, since(t));
        std::fflush(stdout);
    };
    part("same pixels", test_same_pixels);
    part("changes", test_changes);
    part("names and failures", test_names_and_failures);
    part("cancel", test_cancel);
    part("exe: cancel", test_exe_cancel);
    part("exe: killed", test_killed);
    part("exe: two servers", test_two_servers);
    std::printf("all: %.1f s\n", since(t0));

    CHECK(all_bytes(lib.dir) == catalog);
    for (const auto& e : fs::directory_iterator(samples)) CHECK(originals.at(e.path().wstring()) == std::pair(int64_t(photo_ref(e.path()).size), int64_t(photo_ref(e.path()).mtime_ms)));
    CHECK(originals.size() == size_t(std::distance(fs::directory_iterator(samples), fs::directory_iterator{})) && bytes(lib.p[0].path) == iphone);
    CHECK(names_in(tmp_dir).empty());
    for (const char* secret : {"SECRETDIR", "unplugged", "otaru-raw-samples", "CREATORX", "GPS", "erial", "build"}) CHECK(said.find(secret) == std::string::npos);
    return check_result();
}
