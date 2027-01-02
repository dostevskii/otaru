// app_edits: the per-photo records (plan 9 task 7, P9-R9, P9-R11, F2, F9): the record's JSON both ways, records that
// cannot be read (never overwritten), the write thread's queue (a record is found until its file is written), the rev
// check under the record's lock (another window, a file gone), a crash before the commit, a file replaced whole, a
// write that fails or waits out a held lock (kept in memory, reported, tried again by flush), flushing at close and at
// a catalog switch, size and timings. No window.
// argv[1]: a scratch folder under the build tree; the test makes its test catalogs there and deletes them through
// clean_data_dir, never recursively. "--crash-in-commit <edits folder>": writes crash_photo()'s record and ends the
// process (std::_Exit) inside before_commit, holding the record's lock, as an OTARU that crashed mid-write.
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/data_guard.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/photo_meta.hpp"
#include "app/library.hpp"
#include "engine/paths.hpp"
#include "tests/held.hpp"
#include "tests/os.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

// A photo the records name; nothing is ever read or written there.
PhotoRef photo(const std::wstring& name, uint64_t size = 24'000'000) {
    return {fs::path(here(L"C:\\otaru-test-photos")) / name, size, 1'700'000'000'000};
}
PhotoRef crash_photo() { return photo(L"crash.ARW"); }

// n steps from the defaults, each moving the exposure (slider values: the shortest digits are short); position n.
PhotoRecord record(const PhotoRef& p, int n) {
    PhotoRecord r;
    r.photo = p;
    r.start.auto_exposure = false;   // plan 25c (P25c-R2): set by hand from the start, so each step's "d" is its exposure alone
    RenderSettings s = r.start;
    for (int i = 1; i <= n; ++i) {
        s.exposure_ev = i / 100.0;
        r.steps.push_back({"exposure_ev", s, false, {}});
    }
    r.position = size_t(n);
    return r;
}

// Plan 11 task 5: n steps each changing curves (a step's "d" holds the changed channels, each whole). `points` per channel
// and `all`: false = the Tone Curve's RGB channel alone changes each step (one channel per step); true = all ten channels
// (both curves, five each) change every step. Point values come from the step's index (17 digits, as a drag's are), the
// ends stay on the corners; the region amounts are set (as short numbers) only when `regions`.
PhotoRecord curve_record(const PhotoRef& p, int n, int points, bool all, bool regions) {
    PhotoRecord r;
    r.photo = p;
    RenderSettings s;
    const auto make = [&](ChannelCurve& c, int i) {
        c.points.clear();
        for (int k = 0; k < points; ++k) {
            const double x = double(k) / (points - 1);
            c.points.push_back({x, k == 0 || k == points - 1 ? x : std::min(1.0, std::max(0.0, x + 0.05 * std::sin(i + k)))});
        }
        if (regions) c.parametric = {-30.5 + i % 7, 12.25, -4.125, 20.75, 0.25, 0.5, 0.75};
    };
    for (int i = 1; i <= n; ++i) {
        if (all) {
            for (CurveSet* set : {&s.scene_curve, &s.tone_curve})
                for (const CurveChannel ch : kCurveChannels) make((*set)[ch], i);
        } else {
            make(s.tone_curve.rgb, i);
        }
        r.steps.push_back({"tone_curve_rgb", s, false, {}});
    }
    r.position = size_t(n);
    return r;
}

bool same(const PhotoRecord& a, const PhotoRecord& b) {   // all but rev
    if (!(a.photo == b.photo && a.start == b.start && a.steps.size() == b.steps.size() && a.position == b.position &&
          a.folded == b.folded && a.start_meta == b.start_meta))
        return false;
    for (size_t i = 0; i < a.steps.size(); ++i)
        if (a.steps[i].control != b.steps[i].control || !(a.steps[i].settings == b.steps[i].settings) ||
            a.steps[i].nudge != b.steps[i].nudge || a.steps[i].at != b.steps[i].at || a.steps[i].lib != b.steps[i].lib ||
            !(a.steps[i].meta == b.steps[i].meta))
            return false;
    return true;
}

std::string bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void write(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }
fs::path file_of(const fs::path& dir, const PhotoRef& p) { return dir / (photo_key(p) + ".json"); }
uint64_t rev_of(const fs::path& f) {
    try {
        return Json::parse(bytes(f)).at("rev").get<uint64_t>();
    } catch (const std::exception&) {
        return 0;
    }
}
// The NTFS file index (the Mac's inode): a file replaced by a rename (QSaveFile) gets a new one, a file rewritten in place keeps its own.
uint64_t file_id(const fs::path& f) {
#ifndef _WIN32
    struct stat s {};
    return stat(f.c_str(), &s) == 0 ? uint64_t(s.st_ino) : 0;
#else
    const HANDLE h = CreateFileW(f.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION i{};
    const bool ok = GetFileInformationByHandle(h, &i);
    CloseHandle(h);
    return ok ? (uint64_t(i.nFileIndexHigh) << 32) | i.nFileIndexLow : 0;
#endif
}
std::vector<std::string> files_of(const fs::path& dir, const PhotoRef& p) {   // the names starting with p's key, sorted
    std::vector<std::string> v;
    const std::string key = photo_key(p);
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if (n.starts_with(key)) v.push_back(n);
    }
    std::sort(v.begin(), v.end());
    return v;
}

template <class F>
bool record_error(F&& f) {   // f throws RecordError (anything else, or nothing, is false)
    try {
        f();
    } catch (const RecordError&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

// What a version-17 (or older) record's "lens" holds: the four keys of plan 20, none of the nine of plan 20b (P20b-R3). The test builders of old records call this.
const char* const kLensKeys18[] = {"manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple", "defringe_purple_lo",
                                   "defringe_purple_hi", "defringe_green", "defringe_green_lo", "defringe_green_hi"};
void strip_lens_18(Json& lens) {
    if (!lens.is_object()) return;
    for (const char* k : kLensKeys18) lens.erase(k);
}
Json lens_json_17() {
    Json l = lens_json(LensCorrection{});
    strip_lens_18(l);
    return l;
}
void strip_lens_18_record(Json& record) {
    if (record.contains("start")) strip_lens_18(record["start"]["lens"]);
    if (record.contains("steps"))
        for (Json& st : record["steps"])
            if (st.contains("d") && st["d"].contains("lens")) strip_lens_18(st["d"]["lens"]);
}

// record_from(j); a throw (a migration regression) is printed and gives nullopt, so the caller's CHECK reports it and
// the cases after it still run.
std::optional<PhotoRecord> read_ok(const Json& j) {
    try {
        return record_from(j);
    } catch (const std::exception& e) {
        std::cerr << "record_from threw: " << e.what() << std::endl;
        return std::nullopt;
    }
}

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[v.size() / 2];
}

// on_error's messages, from the write thread.
struct Errors {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::wstring> v;
    std::function<void(const std::wstring&)> hook() {
        return [this](const std::wstring& m) {
            {
                std::lock_guard lk(mu);
                v.push_back(m);
            }
            cv.notify_all();
        };
    }
    bool wait_count(size_t n) {   // up to 10 s
        std::unique_lock lk(mu);
        return cv.wait_for(lk, 10s, [&] { return v.size() >= n; });
    }
    size_t count() {
        std::lock_guard lk(mu);
        return v.size();
    }
    bool last_has(const std::wstring& part) {
        std::lock_guard lk(mu);
        return !v.empty() && v.back().find(part) != std::wstring::npos;
    }
    bool last_ends(std::wstring_view end) {
        std::lock_guard lk(mu);
        return !v.empty() && v.back().ends_with(end);
    }
    bool last_starts(std::wstring_view start) {
        std::lock_guard lk(mu);
        return !v.empty() && v.back().starts_with(start);
    }
};

// before_commit stops the write thread here while `on`, until released.
struct Latch {
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> on{true};
    bool open = false;
    int arrived = 0;
    void stop_here() {
        if (!on) return;
        std::unique_lock lk(mu);
        ++arrived;
        cv.notify_all();
        cv.wait(lk, [&] { return open; });
    }
    bool wait_arrived(int n) {
        std::unique_lock lk(mu);
        return cv.wait_for(lk, 10s, [&] { return arrived >= n; });
    }
    void release() {
        {
            std::lock_guard lk(mu);
            open = true;
        }
        cv.notify_all();
    }
};

void test_json() {
    const PhotoRef p = photo(L"json.ARW");
    RenderSettings start;
    start.grain_seed = 1234;
    start.auto_exposure = false;   // plan 25c (P25c-R2): set by hand, so the exposure step's "d" is the exposure alone
    RenderSettings s1 = start;
    s1.exposure_ev = 0.5;
    RenderSettings s2 = s1;
    s2.film = "kodak_ektar_100";
    RenderSettings s3 = s2;   // the Daylight chip
    s3.wb_custom = true;
    s3.wb_temperature_k = 5500;
    s3.wb_tint = 2;
    const PhotoRecord r{p, start, {{"exposure_ev", s1, false, {}}, {"film", s2, true, {}}, {"wb_preset", s3, false, {}}},
                        2, true, 7};
    const Json j = record_json(r);
    std::set<std::string> keys;
    for (const auto& [k, v] : j.items()) keys.insert(k);
    CHECK(keys == std::set<std::string>{"version", "rev", "path", "size", "mtime_ms", "start", "steps", "position",
                                        "folded"});
    CHECK(j.at("version") == kRecordVersion);
    CHECK(j.at("rev") == 7 && j.at("size") == p.size && j.at("mtime_ms") == p.mtime_ms);
    CHECK(j.at("position") == 2 && j.at("folded") == true);
    CHECK_EQ(j.at("start").size(), size_t{82});   // the whole start (plan 21: transform; plan 13: the two development times and the camera filter; plan 13b: paper_grade; plan 15: marks; plan 18: scene; plan 19: sharpen; plan 20: lens)
    // P10-R2 (pre-flight 25): the output gamut is the catalog's, never in a photo's record
    CHECK(!j.contains("output_gamut") && !j.at("start").contains("output_gamut"));
    const Json& steps = j.at("steps");
    CHECK_EQ(steps.size(), size_t{3});
    CHECK(steps.at(0) == Json({{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.5}}}}));   // only what moved
    CHECK(steps.at(1).at("d") == Json({{"film", "kodak_ektar_100"}}) && steps.at(1).at("n") == true);
    CHECK(steps.at(2).at("d").size() == 3 && steps.at(2).at("c") == "wb_preset");
    for (const PhotoRecord& back : {record_from(j), record_from(Json::parse(j.dump()))}) {
        CHECK(same(back, r));
        CHECK_EQ(back.rev, uint64_t{7});
    }
    // A zero whose sign moves goes into the step too (review M5: nlohmann's == takes -0.0 for 0.0).
    PhotoRecord z = record(photo(L"zero.ARW"), 0);
    RenderSettings zs;
    zs.film = "kodak_gold_200";
    zs.exposure_ev = -0.0;
    z.steps.push_back({"film", zs, false, {}});
    z.position = 1;
    const Json zj = record_json(z);
    CHECK(zj.at("steps").at(0).at("d").contains("exposure_ev"));
    const PhotoRecord zb = record_from(Json::parse(zj.dump()));
    CHECK(zb.steps.size() == 1 && std::signbit(zb.steps[0].settings.exposure_ev));
    RenderSettings zc = zs;   // inside a curve too (an object, P11-R5)
    zc.tone_curve.luma.parametric.darks = -0.0;
    z.steps.push_back({"tone_curve_luma", zc, false, {}});
    z.position = 2;
    const PhotoRecord zcb = record_from(Json::parse(record_json(z).dump()));
    CHECK(zcb.steps.size() == 2 && std::signbit(zcb.steps[1].settings.tone_curve.luma.parametric.darks));
    // A Korean path with a space, a negative time, a zero size.
    PhotoRecord k = record(PhotoRef{here(L"D:\\여행 사진\\보정 전.ARW"), 0, -5}, 2);
    k.start.film = "kodak_gold_200";
    k.folded = false;
    CHECK(same(record_from(Json::parse(record_json(k).dump())), k));
    // plan 34: an Apply Preset step names its preset in its id; saved and read, the name is as it was ('#', "%2", Korean)
    k.steps[0].control = "apply_preset#" + std::string("#1 %2 \xEB\x94\xB0\xEB\x9C\xBB");
    const PhotoRecord named = record_from(Json::parse(record_json(k).dump()));
    CHECK(named.steps.size() == 2 && named.steps[0].control == k.steps[0].control);
}

// Plan 11 task 5 (controller ruling 2026-11-20): a curve step's "d" holds only the channel objects that changed, each whole;
// the reader merges the curve objects one level deep; a partial channel object is a RecordError; the round trip is exact.
void test_curve_diff() {
    PhotoRecord r;
    r.photo = photo(L"diff.ARW");
    r.start.auto_exposure = false;   // plan 25c: set by hand (the exposure step below)
    r.start.tone_curve.green.points = {{0, 0}, {0.2, 0.1}, {1, 1}};   // a start that is not the defaults
    r.start.scene_curve.luma.parametric.lights = 17;
    RenderSettings s = r.start;
    s.tone_curve.red.points = {{0, 0}, {0.31234567890123456, 0.4123456789012345}, {1, 1}};
    r.steps.push_back({"tone_curve_red", s, false, {}});
    s.tone_curve.blue.parametric.darks = -12.5;
    s.scene_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.tone_curve.red.points[1] = {0.33333333333333331, 0.4};
    r.steps.push_back({"tone_curve_blue", s, false, {}});
    s.tone_curve.red.points[0] = {0, -0.0};   // a negative zero: the bits round-trip
    r.steps.push_back({"tone_curve_red", s, false, {}});
    s.exposure_ev = 0.5;
    r.steps.push_back({"exposure_ev", s, false, {}});
    r.position = 4;
    const Json j = record_json(r);
    const Json &d1 = j.at("steps")[0].at("d"), &d2 = j.at("steps")[1].at("d"), &d3 = j.at("steps")[2].at("d"),
               &d4 = j.at("steps")[3].at("d");
    CHECK(d1.size() == 1 && d1.at("tone_curve").size() == 1 && d1.at("tone_curve").contains("red"));
    CHECK(d2.at("tone_curve").size() == 2 && d2.at("tone_curve").contains("red") && d2.at("tone_curve").contains("blue"));
    CHECK(d2.at("scene_curve").size() == 1 && d2.at("scene_curve").contains("rgb"));
    CHECK(d3.size() == 1 && d3.at("tone_curve").size() == 1 && d3.at("tone_curve").contains("red"));
    CHECK(d4.size() == 1 && d4.contains("exposure_ev"));
    const PhotoRecord back = record_from(Json::parse(j.dump()));
    CHECK(same(back, r));
    CHECK(record_json(back).dump() == j.dump());   // every number to the bit, -0.0 included
    CHECK(std::signbit(back.steps[2].settings.tone_curve.red.points[0][1]) &&
          !std::signbit(back.steps[1].settings.tone_curve.red.points[0][1]));
    for (const HistoryStep& st : back.steps)   // the untouched channels carry through: the start's green, blue after step 2
        CHECK(st.settings.tone_curve.green == r.start.tone_curve.green &&
              st.settings.scene_curve.luma.parametric.lights == 17);
    CHECK(back.steps[0].settings.tone_curve.blue.identity() && back.steps[2].settings.tone_curve.blue.parametric.darks == -12.5 &&
          back.steps[3].settings.tone_curve.blue.parametric.darks == -12.5);
    Json partial = j;   // a channel object with a key missing: never read
    partial["steps"][0]["d"]["tone_curve"]["red"].erase("shadows");
    CHECK(record_error([&] { record_from(partial); }));
    Json unknown = j;
    unknown["steps"][0]["d"]["tone_curve"]["purple"] = j.at("steps")[0].at("d").at("tone_curve").at("red");
    CHECK(record_error([&] { record_from(unknown); }));
    Json empty = j;   // an empty curve object changes nothing: it is not a channel, but the key is refused (the step is empty)
    empty["steps"][0]["d"]["tone_curve"] = Json::object();
    CHECK(record_error([&] { record_from(empty); }));
}

// F9: every record that cannot be read is a RecordError.
void test_bad() {
    const Json good = record_json(record(photo(L"bad.ARW"), 3));
    CHECK(!record_error([&] { record_from(good); }));
    const auto bad = [&](const std::function<void(Json&)>& change) {
        Json j = good;
        change(j);
        return record_error([&] { record_from(j); });
    };
    // The brief's five
    CHECK(bad([](Json& j) { j["version"] = kRecordVersion + 1; }));   // plan 13: version 5 is this OTARU's
    CHECK(bad([](Json& j) { j["version"] = 4; }));   // a version-4 record holds none of the plan-13 keys (P13-R9)
    CHECK(bad([](Json& j) { j["version"] = 1; }));   // version 1 has no grain_rms_scale (P10-R5)
    CHECK(bad([](Json& j) { j["start"]["grain_particle_area_um2"] = 0.2; }));   // a version-1 key in version 2
    CHECK(bad([](Json& j) { j["steps"][0]["d"]["grain_uniformity"] = Json::array({0.97, 0.99, 0.97}); }));
    CHECK(bad([](Json& j) { j["position"] = 4u; }));   // unsigned, as a file's 4 parses (a signed 4 is a wrong type)
    CHECK(bad([](Json& j) { j["start"]["flim"] = "x"; }));
    CHECK(bad([](Json& j) { j["steps"][1]["d"]["flim"] = 1; }));
    {
        Json j = record_json(record(photo(L"bad.ARW"), int(History::kMaxSteps)));
        CHECK(!record_error([&] { record_from(j); }));
        j["steps"].push_back(Json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 19.0}}}});
        CHECK(record_error([&] { record_from(j); }));
    }
    // Missing keys, keys this version does not know, wrong types
    for (const char* k : {"version", "rev", "path", "size", "mtime_ms", "start", "steps", "position", "folded"})
        CHECK(bad([&](Json& j) { j.erase(k); }));
    CHECK(bad([](Json& j) { j["notes"] = "from a later OTARU"; }));
    CHECK(bad([](Json& j) { j["version"] = 0; }));
    CHECK(bad([](Json& j) { j["version"] = "1"; }));
    CHECK(bad([](Json& j) { j["version"] = 1.5; }));
    CHECK(bad([](Json& j) { j["rev"] = -1; }));
    CHECK(bad([](Json& j) { j["size"] = -1; }));
    CHECK(bad([](Json& j) { j["mtime_ms"] = 18446744073709551615ull; }));
    CHECK(bad([](Json& j) { j["mtime_ms"] = 1.5; }));
    CHECK(bad([](Json& j) { j["path"] = 5; }));
    CHECK(bad([](Json& j) { j["position"] = -1; }));
    CHECK(bad([](Json& j) { j["position"] = "2"; }));
    CHECK(bad([](Json& j) { j["folded"] = 1; }));
    CHECK(bad([](Json& j) { j["start"] = Json::array(); }));
    CHECK(bad([](Json& j) { j["start"]["exposure_ev"] = "x"; }));
    CHECK(bad([](Json& j) { j["start"]["exposure_ev"] = nullptr; }));
    CHECK(bad([](Json& j) { j["steps"] = Json::object(); }));
    CHECK(bad([](Json& j) { j["steps"][0] = 5; }));
    CHECK(bad([](Json& j) { j["steps"][0].erase("c"); }));
    CHECK(bad([](Json& j) { j["steps"][0].erase("n"); }));
    CHECK(bad([](Json& j) { j["steps"][0].erase("d"); }));
    CHECK(bad([](Json& j) { j["steps"][0]["x"] = 1; }));
    CHECK(bad([](Json& j) { j["steps"][0]["c"] = 5; }));
    CHECK(bad([](Json& j) { j["steps"][0]["n"] = 1; }));
    CHECK(bad([](Json& j) { j["steps"][0]["d"] = Json::array(); }));
    CHECK(bad([](Json& j) { j["steps"][2]["d"]["grain_seed"] = 4294967296ull; }));
    CHECK(record_error([] { record_from(Json::array()); }));
    CHECK(record_error([] { record_from(Json()); }));
}

// The 22 DIR coupler keys of version 3 (P11-R10, P11-R23), all named "dir_..."
std::vector<std::string> dir_keys() {
    std::vector<std::string> k;
    const Json all = render_settings_json(RenderSettings{});   // items() keeps a reference: the json must outlive the loop
    for (const auto& [key, v] : all.items())
        if (key.starts_with("dir_")) k.push_back(key);
    return k;
}
void erase_dir_keys(Json& settings) {
    for (const std::string& k : dir_keys()) settings.erase(k);
}

// A record of format version 1 as plan 9's OTARU wrote it (render_settings_json then had grain_particle_area_um2 and
// grain_uniformity in place of grain_rms_scale and grain_uniformity_offset): the start with the old grain keys, the
// old defaults of the hidden grain values, three steps, rev 4, position 3.
Json v1_record(const PhotoRef& p) {
    Json start = render_settings_json(RenderSettings{});
    start.erase("grain_rms_scale");
    start.erase("grain_uniformity_offset");
    start.erase("scene_curve");   // plan 11's keys
    start.erase("tone_curve");
    start.erase("ae_ev");
    erase_dir_keys(start);
    start.erase("edit");   // plan 12: a version-1 record has none
    start.erase("marks");   // plan 15: nor marks
    start.erase("geometry");   // plan 15c: nor geometry
    start.erase("scene");   // plan 18: nor scene
    start.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    start.erase("lens");   // plan 20: a key of format 15, refused in 1..14
    start.erase("transform");   // plan 21: a key of format 16, refused in 1..15
    start.erase("invert");      // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time", "paper_grade"}) start.erase(k);   // plan 13
    start["grain_particle_area_um2"] = 0.8;
    start["grain_uniformity"] = Json::array({0.92, 0.94, 0.92});
    start["grain_blur"] = 0.65;
    start["grain_blur_dye_clouds_um"] = 1.0;
    const auto step = [](const char* c, Json d) { return Json{{"c", c}, {"n", false}, {"d", std::move(d)}}; };
    Json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 4});
    j["version"] = 1;
    j["start"] = std::move(start);
    j["steps"] = Json::array({step("exposure_ev", {{"exposure_ev", 0.3}}),
                              step("grain_particle_area_um2", {{"grain_particle_area_um2", 1.2}}),
                              step("grain_uniformity", {{"grain_uniformity", Json::array({0.95, 0.97, 0.95})}})});
    j["position"] = 3u;
    return j;
}

// P10-R5: a version-1 record read into version 2 in memory: the grain size back to the film's (scale 1), the
// uniformity as the offset of its middle value from the old default 0.99 (not clipped, F16), the steps' names moved to
// the new controls, the hidden grain values at their old defaults (bit-equal) moved to the new ones; everything else,
// the step count, position, folded and rev as they were.
void test_v1() {
    const PhotoRef p = photo(L"v1.ARW");
    const Json v1 = v1_record(p);
    for (const Json& j : {v1, Json::parse(v1.dump())}) {
        const auto read = read_ok(j);
        CHECK(read);
        if (!read) continue;
        const PhotoRecord& r = *read;
        CHECK_EQ(r.start.grain_rms_scale, 1.0);
        CHECK_EQ(r.start.grain_uniformity_offset, 0.94 - 0.99);
        CHECK_EQ(r.start.grain_blur, 0.89);  CHECK_EQ(r.start.grain_blur_dye_clouds_um, 2.0);   // old default -> new (P10-R5 ④)
        RenderSettings rest = r.start;
        rest.grain_uniformity_offset = 0;
        rest.marks.leak.seed = 0;   // an old record is read with the photo's own leak seed
        CHECK(rest == RenderSettings{});
        CHECK_EQ(r.steps.size(), size_t(3));
        if (r.steps.size() == 3) {
            CHECK_EQ(r.steps[0].settings.exposure_ev, 0.3);
            CHECK_EQ(r.steps[0].control, "exposure_ev");
            CHECK_EQ(r.steps[1].control, "grain_rms_scale");  CHECK(r.steps[1].settings == r.steps[0].settings);
            CHECK_EQ(r.steps[2].control, "grain_uniformity_offset");
            CHECK_EQ(r.steps[2].settings.grain_uniformity_offset, 0.97 - 0.99);
        }
        CHECK_EQ(r.position, size_t(3));  CHECK_EQ(r.rev, 4u);
        CHECK(!r.folded && r.photo == p);
        const Json again = record_json(r);   // written back as version 4 (plan 12), the same record
        CHECK(again.at("version") == kRecordVersion && !again.at("start").contains("grain_uniformity"));
        CHECK(same(record_from(again), r));
    }
    // v1_changed: values away from the old defaults stay; an uniformity middle of 0.30 gives -0.69, outside the control's
    // -0.50..+0.05 but kept (F16); a step's "d" follows the same rules.
    Json changed = v1;
    changed["start"]["grain_blur"] = 0.70;
    changed["start"]["grain_blur_dye_clouds_um"] = 1.5;
    changed["start"]["grain_uniformity"] = Json::array({0.28, 0.30, 0.28});
    changed["steps"].push_back(Json{{"c", "grain_blur"}, {"n", false}, {"d", {{"grain_blur", 0.65}}}});
    changed["steps"].push_back(Json{{"c", "grain_blur"}, {"n", true}, {"d", {{"grain_blur", 0.8}}}});
    changed["position"] = 5u;
    const auto cr = read_ok(Json::parse(changed.dump()));
    CHECK(cr);
    if (cr) {
        const PhotoRecord& c = *cr;
        CHECK_EQ(c.start.grain_blur, 0.70);  CHECK_EQ(c.start.grain_blur_dye_clouds_um, 1.5);         // changed: kept
        CHECK_EQ(c.start.grain_uniformity_offset, 0.30 - 0.99);                                        // -0.69, not clipped (F16)
        CHECK_EQ(c.steps.size(), size_t(5));
        if (c.steps.size() == 5) {
            CHECK_EQ(c.steps[2].settings.grain_blur, 0.70);
            CHECK_EQ(c.steps[3].settings.grain_blur, 0.89);  CHECK_EQ(c.steps[4].settings.grain_blur, 0.8);   // a step's d too
            CHECK(c.steps[4].nudge && c.steps[3].control == "grain_blur");
        }
        CHECK_EQ(c.position, size_t(5));
    }
    // "Equal" is the number read as a double: an integer 1 is the old default too.
    Json whole_one = v1;
    whole_one["start"]["grain_blur_dye_clouds_um"] = 1;
    const auto w1 = read_ok(whole_one);
    CHECK(w1 && w1->start.grain_blur_dye_clouds_um == 2.0);
    // v1 bad: a version-2 key in version 1, an old key of the wrong type or shape, an unknown key (P10-R5, F9).
    const auto bad = [&](const std::function<void(Json&)>& change) {
        Json j = v1;
        change(j);
        return record_error([&] { record_from(j); });
    };
    CHECK(!bad([](Json&) {}));
    CHECK(bad([](Json& j) { j["start"]["grain_rms_scale"] = 1.0; }));
    CHECK(bad([](Json& j) { j["start"]["grain_uniformity_offset"] = 0.0; }));
    CHECK(bad([](Json& j) { j["steps"][0]["d"]["grain_rms_scale"] = 2.0; }));
    CHECK(bad([](Json& j) { j["start"]["grain_particle_area_um2"] = "x"; }));
    CHECK(bad([](Json& j) { j["steps"][1]["d"]["grain_particle_area_um2"] = "x"; }));
    CHECK(bad([](Json& j) { j["start"]["grain_uniformity"] = Json::array({0.9, 0.9}); }));
    CHECK(bad([](Json& j) { j["start"]["grain_uniformity"] = Json::array({0.9, "x", 0.9}); }));
    CHECK(bad([](Json& j) { j["steps"][2]["d"]["grain_uniformity"] = 0.9; }));
    CHECK(bad([](Json& j) { j["start"]["grain_blur"] = "x"; }));
    CHECK(bad([](Json& j) { j["start"]["flim"] = "x"; }));
    CHECK(bad([](Json& j) { j["steps"][0]["d"]["flim"] = 1; }));
}

// P10-R5 in the store: opening a version-1 file never writes it; the next save writes version 3 (plan 11) over its rev
// under the same lock and rev rules; a version-1 file that cannot be read is never overwritten.
void test_v1_files(const fs::path& dir) {
    fs::create_directories(dir);
    const PhotoRef p = photo(L"v1_untouched.ARW");
    const fs::path f = file_of(dir, p);
    const std::string text = v1_record(p).dump();
    write(f, text);
    {
        EditStore a(dir);
        const auto got = a.load(p);
        CHECK(got && got->rev == 4 && got->steps.size() == 3 && got->start.grain_blur == 0.89);
    }
    CHECK(bytes(f) == text);   // loaded, the store gone: the file as it was

    const PhotoRef q = photo(L"v1_rewrite.ARW");
    const fs::path g = file_of(dir, q);
    write(g, v1_record(q).dump());
    Errors errs;
    PhotoRecord saved;
    {
        EditStore a(dir);
        a.on_error = errs.hook();
        std::optional<PhotoRecord> r = a.load(q);
        CHECK(r.has_value());
        if (r) {
            RenderSettings s = r->steps.back().settings;
            s.exposure_ev = 0.7;
            r->steps.push_back({"exposure_ev", s, false, {}});
            r->position = 4;
            saved = *r;
            a.save(*r);
            a.flush();
        }
    }
    const Json j = Json::parse(bytes(g), nullptr, false);
    CHECK(j.is_object() && j.value("version", 0) == kRecordVersion && j.value("rev", 0) == 5 && j.at("steps").size() == 4);
    CHECK(j.is_object() && j.at("start").contains("grain_rms_scale") && !j.at("start").contains("grain_uniformity"));
    {
        EditStore b(dir);
        const auto back = b.load(q);
        CHECK(back && same(*back, saved) && back->rev == 5);
    }
    CHECK_EQ(errs.count(), size_t{0});

    const PhotoRef u = photo(L"v1_unreadable.ARW");
    const fs::path h = file_of(dir, u);
    Json broken = v1_record(u);
    broken["start"]["grain_uniformity"] = Json::array({0.9, 0.9});
    write(h, broken.dump());
    const std::string before = bytes(h);
    Errors errs2;
    {
        EditStore a(dir);
        a.on_error = errs2.hook();
        CHECK(record_error([&] { a.load(u); }));
        a.save(record(u, 4));
        a.flush();
        CHECK_EQ(errs2.count(), size_t{1});
    }
    CHECK(bytes(h) == before);
}

// Plan 11 (P11-R5, P11-R21): a version-2 record as plan 10's OTARU wrote it: the start without the two curves, one step
// moving the exposure, rev 4, position 1.
Json v2_record(const PhotoRef& p) {
    Json start = render_settings_json(RenderSettings{});
    start.erase("scene_curve");
    start.erase("tone_curve");
    start.erase("ae_ev");
    erase_dir_keys(start);
    start.erase("edit");   // plan 12: a version-2 record has none
    start.erase("marks");   // plan 15: nor marks
    start.erase("geometry");   // plan 15c: nor geometry
    start.erase("scene");   // plan 18: nor scene
    start.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    start.erase("lens");   // plan 20: a key of format 15, refused in 1..14
    start.erase("transform");   // plan 21: a key of format 16, refused in 1..15
    start.erase("invert");      // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time", "paper_grade"}) start.erase(k);   // plan 13
    Json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 4});
    j["version"] = 2;
    j["start"] = std::move(start);
    j["steps"] = Json::array({Json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j;
}

// Every RenderSettings field away from its default.
RenderSettings all_changed() {
    RenderSettings s;
    s.film = "kodak_ektar_100";
    s.print = "kodak_2383";
    s.scan_film = true;
    s.auto_exposure = false;
    s.exposure_ev = 1.0 / 3.0;
    s.film_exposure_ev = -0.1;
    s.print_exposure = 1.25;
    s.y_filter_shift = -3.3;
    s.m_filter_shift = 2.2;
    s.output_space = "Display P3";
    s.spatial_effects = false;
    s.film_format_mm = 60.5;
    s.halation_active = false;
    s.halation_amount = 0.123;
    s.halation_spatial_scale = 2.5;
    s.boost_ev = 0.7;
    s.boost_range = 0.45;
    s.protect_ev = 3.1;
    s.lens_blur_um = 1e-7;
    s.mist = {true, "cinebloom", 1.1, 0.3, -0.2};
    s.enlarger_mist = {true, "pro_mist", 0.2, 3.3, 0.9};
    s.scanner_lens_blur = 0.33;
    s.unsharp_sigma = 1.7;
    s.unsharp_amount = 0.2;
    s.stochastic_effects = false;
    s.grain_seed = 4294967295u;
    s.grain_active = false;
    s.grain_rms_scale = 1.7;
    s.grain_uniformity_offset = -0.04;
    s.grain_blur = 0.6;
    s.grain_blur_dye_clouds_um = 1.5;
    s.glare_active = false;
    s.glare_percent = 0.031;
    s.glare_roughness = 0.71;
    s.glare_blur = 0.51;
    s.wb_custom = true;
    s.wb_temperature_k = 5432.1;
    s.wb_tint = -12.5;
    s.dir_couplers_active = false;   // P11-R23
    s.dir_couplers_amount = 0.35;
    s.dir_inhibition_samelayer = 0.8;
    s.dir_inhibition_interlayer = 1.4;
    s.dir_gamma_samelayer_r = 0.11;
    s.dir_gamma_samelayer_g = 0.12;
    s.dir_gamma_samelayer_b = 0.13;
    s.dir_gamma_r_to_g = 0.14;
    s.dir_gamma_r_to_b = 0.15;
    s.dir_gamma_g_to_r = 0.16;
    s.dir_gamma_g_to_b = 0.17;
    s.dir_gamma_b_to_r = 0.18;
    s.dir_gamma_b_to_g = 0.19;
    s.dir_langmuir_donor_k_r = 0.2;
    s.dir_langmuir_donor_k_g = 0.3;
    s.dir_langmuir_donor_k_b = 0.4;
    s.dir_langmuir_receiver_k_r = 0.5;
    s.dir_langmuir_receiver_k_g = 0.6;
    s.dir_langmuir_receiver_k_b = 0.7;
    s.dir_diffusion_size_um = 40;
    s.dir_diffusion_tail_um = 150;
    s.dir_diffusion_tail_weight = 0.1;
    s.camera_filter = "hoya_y2";   // P13-R9
    s.film_development_time = 6.5;
    s.print_development_time = 7;
    for (const CurveChannel c : kCurveChannels) {
        s.scene_curve[c].points = {{0.02, 0.01}, {0.4, 0.3 + int(c) / 20.0}, {0.97, 0.99}};
        s.tone_curve[c].parametric.lights = 10 + int(c);
    }
    return s;
}

// v2, v2_new_key, ae_missing, curve_bad and v3, through record_from.
void test_v2_v3() {
    const PhotoRef p = photo(L"v2.ARW");
    const Json v2 = v2_record(p);
    const auto r = read_ok(Json::parse(v2.dump()));
    CHECK(r);
    if (r) {
        RenderSettings rest = r->start;
        rest.marks.leak.seed = 0;   // an old record is read with the photo's own leak seed
        CHECK(rest == RenderSettings{});
        CHECK(r->start.dir_couplers_amount == 1.0);   // no key: upstream's amount (P11-R10)
        CHECK(r->steps.size() == 1 && r->steps[0].settings.exposure_ev == 0.3 && r->steps[0].control == "exposure_ev");
        CHECK(r->steps.size() == 1 && r->steps[0].settings.tone_curve == CurveSet{} &&
              r->steps[0].settings.scene_curve == CurveSet{});
        CHECK(r->position == 1 && r->rev == 4);
    }
    // v2_new_key: a version-3 key in a version-2 record, in the start or a step
    const auto bad = [&](const Json& base, const std::function<void(Json&)>& change) {
        Json j = base;
        change(j);
        return record_error([&] { record_from(j); });
    };
    const Json tone = render_settings_json(RenderSettings{}).at("tone_curve");
    CHECK(!bad(v2, [](Json&) {}));
    CHECK(bad(v2, [&](Json& j) { j["start"]["tone_curve"] = tone; }));
    CHECK(bad(v2, [&](Json& j) { j["start"]["scene_curve"] = tone; }));
    CHECK(bad(v2, [&](Json& j) { j["steps"][0]["d"]["tone_curve"] = tone; }));
    CHECK(bad(v1_record(p), [&](Json& j) { j["start"]["scene_curve"] = tone; }));   // nor in version 1
    CHECK(bad(v2, [](Json& j) { j["start"]["ae_ev"] = 0.5; }));   // Task 3's key (P11-R7)
    CHECK(bad(v2, [](Json& j) { j["steps"][0]["d"]["ae_ev"] = 0.5; }));
    CHECK(bad(v1_record(p), [](Json& j) { j["start"]["ae_ev"] = 0.5; }));
    // Task 6's key and Task 6b's 21 (P11-R10, P11-R23), each in the start, a step and a version 1
    const std::vector<std::string> dk = dir_keys();
    CHECK_EQ(dk.size(), size_t{22});
    for (const std::string& k : dk) {
        const Json v = k == "dir_couplers_active" ? Json(false) : Json(0.5);
        const bool start = bad(v2, [&](Json& j) { j["start"][k] = v; });
        const bool step = bad(v2, [&](Json& j) { j["steps"][0]["d"][k] = v; });
        const bool old = bad(v1_record(p), [&](Json& j) { j["start"][k] = v; });
        if (!(start && step && old)) std::cerr << "v2_new_key: " << k << " not refused\n";
        CHECK(start && step && old);
    }
    // dir_missing (P11-R23): a version-3 record without the DIR keys reads the film's preset for the gammas (unset)
    // and upstream's defaults for the rest; a step's "d" changes them key by key.
    {
        PhotoRecord m;
        m.photo = photo(L"dir_missing.ARW");
        m.start.film = "fujifilm_velvia_100";
        RenderSettings s1 = m.start;
        s1.dir_gamma_g_to_b = 0.3;
        RenderSettings s2 = s1;
        s2.dir_couplers_amount = 1.5;
        s2.dir_diffusion_tail_weight = 0.2;
        RenderSettings s3 = s2;
        s3.film = "kodak_portra_400";
        reset_dir_gammas(s3);   // a film choice: the gammas back to the (new) film's preset
        m.steps = {{"dir_gamma_g_to_b", s1, false, {}}, {"dir_couplers_amount", s2, false, {}}, {"film", s3, false, {}}};
        m.position = 3;
        Json mj = record_json(m);
        CHECK(mj.at("steps").at(0).at("d") == (Json{{"dir_gamma_g_to_b", 0.3}}));
        CHECK(mj.at("steps").at(1).at("d") == (Json{{"dir_couplers_amount", 1.5}, {"dir_diffusion_tail_weight", 0.2}}));
        CHECK(mj.at("steps").at(2).at("d") == (Json{{"film", "kodak_portra_400"}, {"dir_gamma_g_to_b", nullptr}}));
        erase_dir_keys(mj["start"]);
        const auto got = read_ok(Json::parse(mj.dump()));
        CHECK(got && same(*got, m));
        if (got) {
            const RenderSettings& st = got->start;
            CHECK(!st.dir_gamma_samelayer_r && !st.dir_gamma_b_to_g && st.dir_couplers_active &&
                  st.dir_couplers_amount == 1.0 && st.dir_langmuir_receiver_k_g == 1.0 && st.dir_diffusion_size_um == 20.0);
            const Digested dg = digest(st, data_dir());
            CHECK(dg.gamma_samelayer == (Vec3{0.2398, 0.0662, 0.1440}) && dg.gamma_g_to_rb == (Vec2{0.0119, 0.0380}));
            CHECK(got->steps.size() == 3 && got->steps[0].settings.dir_gamma_g_to_b == 0.3 &&
                  !got->steps[2].settings.dir_gamma_g_to_b && got->steps[2].settings.dir_couplers_amount == 1.5);
        }
    }
    // ae_missing: whatever the version, a start without "auto_exposure" reads it off; with it, as written. Plan 25c (P25c-R12): an older record is then
    // moved item by item (exposure 0 automatic, a set exposure by hand: these records have no ae_ev, so either reading gives the same); in a version-21
    // record the start read on, with exposure steps that keep it on, breaks P25c-R2's invariant, and read off it is set by hand.
    const Json v3 = record_json(record(p, 2));   // version kRecordVersion, set by hand from the start
    for (Json j : {v3, v2, v1_record(p)}) {
        const int version = j.at("version").get<int>();
        j["start"]["auto_exposure"] = true;
        if (version == kRecordVersion) {
            CHECK(record_error([&] { record_from(j); }));
        } else {
            const auto on = read_ok(j);
            CHECK(on && on->start.auto_exposure && !on->steps.back().settings.auto_exposure);
        }
        j["start"].erase("auto_exposure");
        const auto off = read_ok(j);
        const bool start_auto = version != kRecordVersion;   // read off; an older record's exposure 0 is then moved to automatic
        if (!(off && off->start.auto_exposure == start_auto && !off->steps.back().settings.auto_exposure))
            std::cerr << "ae_missing: version " << version << "\n";
        CHECK(off && off->start.auto_exposure == start_auto && !off->steps.back().settings.auto_exposure);
    }
    // curve_bad: a broken curve in a step's "d" or in the start
    Json one_point = tone;
    one_point["rgb"]["points"] = Json::array({Json::array({0, 0})});
    CHECK(bad(v3, [&](Json& j) { j["steps"][1]["d"]["tone_curve"] = one_point; }));
    CHECK(bad(v3, [&](Json& j) { j["start"]["scene_curve"] = one_point; }));
    Json backwards = tone;
    backwards["luma"]["points"] =
        Json::array({Json::array({0, 0}), Json::array({0.5, 0.5}), Json::array({0.495, 0.6}), Json::array({1, 1})});
    CHECK(bad(v3, [&](Json& j) { j["steps"][0]["d"]["scene_curve"] = backwards; }));
    // v3: every field changed, two steps changing the tone curve, through text
    PhotoRecord w;
    w.photo = photo(L"v3.ARW");
    w.start = all_changed();
    RenderSettings s1 = w.start;
    s1.tone_curve.red.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    RenderSettings s2 = s1;
    s2.tone_curve.rgb.parametric.highlights = -35;
    w.steps = {{"tone_curve_red", s1, false, {}}, {"tone_curve_rgb", s2, true, {}}};
    w.position = 1;
    w.folded = true;
    const Json wj = record_json(w);
    CHECK(wj.at("version") == kRecordVersion && wj.at("steps").at(0).at("d").size() == 1 &&
          wj.at("steps").at(1).at("d").contains("tone_curve"));
    const auto back = read_ok(Json::parse(wj.dump()));
    CHECK(back && same(*back, w));
}

// v2 in the store: opening never writes it; the next save writes version 3 over its rev, the curves in.
void test_v2_files(const fs::path& dir) {
    fs::create_directories(dir);
    const PhotoRef p = photo(L"v2_untouched.ARW");
    const fs::path f = file_of(dir, p);
    const std::string text = v2_record(p).dump();
    write(f, text);
    {
        EditStore a(dir);
        const auto got = a.load(p);
        CHECK(got && got->rev == 4 && got->steps.size() == 1);
    }
    CHECK(bytes(f) == text);

    Errors errs;
    PhotoRecord saved;
    {
        EditStore a(dir);
        a.on_error = errs.hook();
        std::optional<PhotoRecord> r = a.load(p);
        CHECK(r.has_value());
        if (r) {
            RenderSettings s = r->steps.back().settings;
            s.tone_curve.luma.points = {{0, 0.05}, {1, 0.95}};
            r->steps.push_back({"tone_curve_luma", s, false, {}});
            r->position = 2;
            saved = *r;
            a.save(*r);
            a.flush();
        }
    }
    const Json j = Json::parse(bytes(f), nullptr, false);
    CHECK(j.is_object() && j.value("version", 0) == kRecordVersion && j.value("rev", 0) == 5 && j.at("steps").size() == 2);
    CHECK(j.is_object() && j.at("start").contains("scene_curve") && j.at("start").contains("tone_curve") &&
          j.at("steps").at(1).at("d").contains("tone_curve"));
    {
        EditStore b(dir);
        const auto back = b.load(p);
        CHECK(back && same(*back, saved) && back->rev == 5);
    }
    CHECK_EQ(errs.count(), size_t{0});
}

// A record is found while it waits and while it is written; then the file has rev 1 and reads the same.
void test_pending(const fs::path& dir) {
    const PhotoRef p = photo(L"pending.ARW");
    const fs::path f = file_of(dir, p);
    const PhotoRecord r = record(p, 2);
    Errors errs;
    {
        Latch latch;
        EditStore a(dir, [&] { latch.stop_here(); });
        a.on_error = errs.hook();
        CHECK(!a.load(p));
        a.save(r);
        const auto got = a.load(p);   // before the latch
        CHECK(got && same(*got, r));
        CHECK(!fs::exists(f));
        latch.release();
        a.flush();
        CHECK(fs::exists(f));
        CHECK_EQ(rev_of(f), uint64_t{1});
    }
    EditStore b(dir);
    const auto got = b.load(p);
    CHECK(got && same(*got, r) && got->rev == 1);
    CHECK_EQ(errs.count(), size_t{0});
}

// any_record (spec 6 item 76): nothing in a folder with no record (none made, a lock file or a temp file only), then
// true as soon as one waits in the queue and when its file is there, for a store that never saved it too.
void test_any_record(const fs::path& dir) {
    const PhotoRef p = photo(L"any.ARW");
    {
        EditStore a(dir);
        CHECK(!a.any_record());   // no folder yet
        fs::create_directories(dir);
        std::ofstream(dir / L"x.json.lock") << "";
        std::ofstream(dir / L"x.json.AbC123") << "";
        CHECK(!a.any_record());
        a.save(record(p, 1));
        CHECK(a.any_record());   // waiting or written
        a.flush();
        CHECK(a.any_record());
    }
    {
        EditStore b(dir);
        CHECK(b.any_record());
    }
    std::vector<fs::path> mine;   // this folder is ours alone: its files one by one, then it
    for (const fs::directory_entry& e : fs::directory_iterator(dir)) mine.push_back(e.path());
    for (const fs::path& f : mine) fs::remove(f);
    fs::remove(dir);
}

// F2: a record being written is found by load (the queue first), and the remembered rev follows the writes.
void test_in_flight(const fs::path& dir) {
    const PhotoRef p = photo(L"in_flight.ARW");
    const fs::path f = file_of(dir, p);
    Errors errs;
    Latch latch;
    latch.on = false;
    {
        EditStore a(dir, [&] { latch.stop_here(); });
        a.on_error = errs.hook();
        CHECK(!a.load(p));
        a.save(record(p, 1));
        a.flush();
        CHECK_EQ(rev_of(f), uint64_t{1});
        const std::string rev1 = bytes(f);
        const uint64_t id1 = file_id(f);
        latch.on = true;
        a.save(record(p, 2));
        CHECK(latch.wait_arrived(1));   // the write thread holds the record's lock, about to write
        // load on another thread so that a load waiting for the write fails the check instead of hanging the test
        auto loaded = std::async(std::launch::async, [&] { return a.load(p); });
        CHECK(loaded.wait_for(2s) == std::future_status::ready);
        CHECK(bytes(f) == rev1);   // the old file stays whole until the new one replaces it
        latch.on = false;
        latch.release();
        const auto got = loaded.get();
        CHECK(got && same(*got, record(p, 2)));
        a.flush();
        CHECK_EQ(rev_of(f), uint64_t{2});
        CHECK(id1 != 0 && file_id(f) != 0 && file_id(f) != id1);   // replaced whole, not rewritten in place
        a.save(record(p, 3));
        a.flush();
        CHECK_EQ(rev_of(f), uint64_t{3});
    }
    EditStore b(dir);
    const auto got = b.load(p);
    CHECK(got && same(*got, record(p, 3)) && got->rev == 3);
    CHECK_EQ(errs.count(), size_t{0});
}

// The file's rev moved outside this store: the write is refused once, the file kept, the change kept in memory.
void test_other_instance(const fs::path& dir) {
    const PhotoRef p = photo(L"other_instance.ARW");
    const fs::path f = file_of(dir, p);
    Errors errs;
    EditStore a(dir);
    a.on_error = errs.hook();
    CHECK(!a.load(p));
    a.save(record(p, 1));
    a.flush();
    CHECK_EQ(rev_of(f), uint64_t{1});
    Json j = Json::parse(bytes(f));
    j["rev"] = 5;
    write(f, j.dump());
    const std::string outside = bytes(f);
    a.save(record(p, 2));
    a.flush();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(errs.last_ends(kEditsOtherWindow));   // the M4 contract: the text ends with it
    CHECK(errs.last_starts(L"other_instance.ARW: "));   // the photo named first (Task 8 review M3)
    CHECK(bytes(f) == outside);
    CHECK_EQ(rev_of(f), uint64_t{5});
    const auto got = a.load(p);   // the unsaved change, not the file
    CHECK(got && same(*got, record(p, 2)));
    CHECK(files_of(dir, p) == std::vector<std::string>{photo_key(p) + ".json"});
    a.flush();   // a refused write is not tried again until the next save
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(bytes(f) == outside);
}

// load saw the file; it is gone at the write: refused once, nothing made.
void test_gone(const fs::path& dir) {
    const PhotoRef p = photo(L"gone.ARW");
    const fs::path f = file_of(dir, p);
    {
        EditStore w(dir);
        CHECK(!w.load(p));
        w.save(record(p, 1));
    }   // ~EditStore writes it
    CHECK_EQ(rev_of(f), uint64_t{1});
    Errors errs;
    EditStore a(dir);
    a.on_error = errs.hook();
    const auto got = a.load(p);
    CHECK(got && got->rev == 1 && same(*got, record(p, 1)));
    fs::remove(f);
    a.save(record(p, 2));
    a.flush();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(errs.last_ends(kEditsOtherWindow));   // the M4 contract: the text ends with it
    CHECK(!fs::exists(f));
    CHECK(files_of(dir, p).empty());

    // A load that finds the file gone (nothing of the photo queued) starts it afresh: the next write makes rev 1.
    const PhotoRef q = photo(L"gone_again.ARW");
    const fs::path g = file_of(dir, q);
    {
        EditStore w(dir);
        CHECK(!w.load(q));
        w.save(record(q, 1));
    }
    Errors errs2;
    EditStore b(dir);
    b.on_error = errs2.hook();
    CHECK(b.load(q));
    fs::remove(g);
    CHECK(!b.load(q));
    b.save(record(q, 2));
    b.flush();
    CHECK_EQ(errs2.count(), size_t{0});
    CHECK_EQ(rev_of(g), uint64_t{1});
}

// Another photo's record under this photo's key name: a RecordError, never overwritten.
void test_mismatch(const fs::path& dir) {
    const PhotoRef p = photo(L"mismatch.ARW");
    const fs::path f = file_of(dir, p);
    fs::create_directories(dir);
    Errors errs;
    EditStore a(dir);
    a.on_error = errs.hook();
    write(f, record_json(record(photo(L"other.ARW"), 1)).dump());
    CHECK(record_error([&] { a.load(p); }));
    PhotoRef changed = p;   // the same path, another size: another photo too
    changed.size += 1;
    write(f, record_json(record(changed, 1)).dump());
    CHECK(record_error([&] { a.load(p); }));
    changed = p;
    changed.mtime_ms += 1;
    write(f, record_json(record(changed, 1)).dump());
    CHECK(record_error([&] { a.load(p); }));
    const std::string before = bytes(f);
    a.save(record(p, 2));
    a.flush();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(bytes(f) == before);
}

// Plan 12 task 1 (P12-R2): record format 4 and the edit layer. A version-3 record (plan 11's: no "edit") as that OTARU wrote it.
Json v3_record(const PhotoRef& p) {
    Json start = render_settings_json(RenderSettings{});
    start.erase("edit");
    start.erase("marks");   // plan 15
    start.erase("geometry");   // plan 15c: nor geometry
    start.erase("scene");   // plan 18: nor scene
    start.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    start.erase("lens");   // plan 20: a key of format 15, refused in 1..14
    start.erase("transform");   // plan 21: a key of format 16, refused in 1..15
    start.erase("invert");      // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time", "paper_grade"}) start.erase(k);   // plan 13
    Json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 4});
    j["version"] = 3;
    j["start"] = std::move(start);
    RenderSettings bent;
    bent.tone_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    j["steps"] = Json::array({Json{{"c", "tone_curve_rgb"}, {"n", false}, {"d", {{"tone_curve", {{"rgb", render_settings_json(bent).at("tone_curve").at("rgb")}}}}}}});
    j["position"] = 1u;
    return j;
}

void test_v4(const fs::path& dir) {
    // v3_opens: a version-3 record reads with the default edit layer; opening it writes nothing
    const PhotoRef p3 = photo(L"v3_opens.ARW");
    const Json v3 = v3_record(p3);
    const auto old = read_ok(v3);
    CHECK(old && old->start.edit == EditLayer{} && old->steps.size() == 1 && old->steps[0].settings.edit == EditLayer{});
    fs::create_directories(dir);
    const fs::path f3 = file_of(dir, p3);
    const std::string text = v3.dump();
    write(f3, text);
    {
        EditStore a(dir);
        const auto got = a.load(p3);
        CHECK(got && got->rev == 4 && got->steps.size() == 1);
    }
    CHECK(bytes(f3) == text);

    // v3_with_edit_refused: an "edit" key in a version-3 record, in the start or a step, is a RecordError
    CHECK(record_error([&] { Json j = v3; j["start"]["edit"] = edit_layer_json(EditLayer{}); record_from(j); }));
    CHECK(record_error([&] { Json j = v3; j["steps"][0]["d"]["edit"] = Json{{"contrast", 5}}; record_from(j); }));
    CHECK(!record_error([&] { record_from(v3); }));
    CHECK(record_error([&] { Json j = v1_record(photo(L"v1_edit.ARW")); j["start"]["edit"] = edit_layer_json(EditLayer{}); record_from(j); }));

    // v4_roundtrip: edit steps and film steps mixed; a step's "d" holds only the changed keys
    PhotoRecord r;
    r.photo = photo(L"v4_roundtrip.ARW");
    r.start.auto_exposure = false;   // plan 25c: set by hand (the exposure step below)
    r.start.edit.contrast = 10;   // a start that is not the defaults
    RenderSettings s = r.start;
    s.edit.contrast = 0;   // contrast turned off: one key
    r.steps.push_back({"edit_contrast", s, false, {}});
    s.exposure_ev = 0.3;
    r.steps.push_back({"exposure_ev", s, false, {}});
    s.edit.hsl[2].hue = -17.5;
    s.edit.grade_shadows = {210, 0.5, -0.25};
    r.steps.push_back({"edit_hsl_yellow_hue", s, false, {}});
    s.edit.points.push_back({{0.7, 0.3, 0.2}, 12, 0, -5, 50, 50, 50});
    r.steps.push_back({"edit_points", s, false, {}});
    s.edit.points.clear();
    s.edit.points.push_back({{0.7, 0.3, 0.2}, 14, 0, -5, 50, 50, 50});
    s.tone_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    r.steps.push_back({"edit_points", s, false, {}});
    r.position = 5;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion);
    const Json& d0 = j.at("steps").at(0).at("d");
    CHECK(d0.size() == 1 && d0.at("edit").size() == 1 && d0.at("edit").at("contrast") == 0.0);
    const Json& d2 = j.at("steps").at(2).at("d");
    CHECK(d2.size() == 1 && d2.at("edit").size() == 4);   // hsl_yellow_hue, grade_shadows_hue, _saturation, _luminance
    CHECK(j.at("steps").at(1).at("d").size() == 1 && !j.at("steps").at(1).at("d").contains("edit"));
    // v4_merge_one_level: a curve step and an edit step in one record: both merge, neither disturbs the other
    const Json& d4 = j.at("steps").at(4).at("d");
    CHECK(d4.size() == 2 && d4.at("tone_curve").size() == 1 && d4.at("edit").size() == 1 && d4.at("edit").contains("points"));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r));
    // an empty "edit" in a step's "d" and an unknown key are refused
    CHECK(record_error([&] { Json k = j; k["steps"][0]["d"]["edit"] = Json::object(); record_from(k); }));
    CHECK(record_error([&] { Json k = j; k["steps"][0]["d"]["edit"]["flim"] = 1; record_from(k); }));
    CHECK(record_error([&] { Json k = j; k["start"]["edit"].erase("blending"); record_from(k); }));
}

// Plan 13 task 5 (P13-R9): record format 5 and the camera filter and the two development times. A version-4 record (plan 12's:
// none of the three keys) as that OTARU wrote it.
Json v4_record(const PhotoRef& p) {
    Json start = render_settings_json(RenderSettings{});
    start.erase("marks");   // plan 15
    start.erase("geometry");   // plan 15c: nor geometry
    start.erase("scene");   // plan 18: nor scene
    start.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    start.erase("lens");   // plan 20: a key of format 15, refused in 1..14
    start.erase("transform");   // plan 21: a key of format 16, refused in 1..15
    start.erase("invert");      // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time", "paper_grade"}) start.erase(k);
    Json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 4});
    j["version"] = 4;
    j["start"] = std::move(start);
    j["steps"] = Json::array({Json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j;
}

void test_v5(const fs::path& dir) {
    // v4_opens_unchanged: the defaults for the new keys; opening the file writes nothing
    const PhotoRef p4 = photo(L"v4_opens.ARW");
    const Json v4 = v4_record(p4);
    const auto old = read_ok(v4);
    CHECK(old && old->start.camera_filter == "none" && !old->start.film_development_time && !old->start.print_development_time &&
          old->steps.size() == 1 && old->steps[0].settings.camera_filter == "none");
    fs::create_directories(dir);
    const fs::path f4 = file_of(dir, p4);
    const std::string text = v4.dump();
    write(f4, text);
    {
        EditStore a(dir);
        const auto got = a.load(p4);
        CHECK(got && got->rev == 4 && got->steps.size() == 1);
    }
    CHECK(bytes(f4) == text);

    // v4_with_new_key_refused: any of the three keys in a version-4 (or older) record, in the start or a step, is a RecordError
    CHECK(!record_error([&] { record_from(v4); }));
    for (const char* k : {"camera_filter", "film_development_time", "print_development_time"}) {
        const Json value = std::string(k) == "camera_filter" ? Json("hoya_r1") : Json(9.0);
        CHECK(record_error([&] { Json j = v4; j["start"][k] = value; record_from(j); }));
        CHECK(record_error([&] { Json j = v4; j["steps"][0]["d"][k] = value; record_from(j); }));
        CHECK(record_error([&] { Json j = v3_record(photo(L"v3_new.ARW")); j["start"][k] = value; record_from(j); }));
    }

    // v5_roundtrip: a film pick, both development times and the camera filter mixed with an exposure; a step's "d" holds the changed keys
    const ProfileChoices choices = read_profile_choices(data_dir() / "profiles");
    ProfileChoice doublex;
    for (const ProfileChoice& c : choices.films)
        if (c.stock == "kodak_doublex") doublex = c;
    CHECK(doublex.channel_model == "bw");
    PhotoRecord r;
    r.photo = photo(L"v5_roundtrip.ARW");
    r.start = app_default_settings();
    RenderSettings s = film_pick(r.start, doublex, choices);
    r.steps.push_back({"film", s, false, {}});
    s.film_development_time = 9;
    r.steps.push_back({"film_development_time", s, false, {}});
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.3;
    r.steps.push_back({"exposure_ev", s, false, {}});
    s.camera_filter = "hoya_r1";
    s.print_development_time = 7;
    r.steps.push_back({"camera_filter", s, false, {}});
    r.position = 4;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion);
    CHECK(j.at("steps").at(0).at("d").size() == 2 && j.at("steps").at(0).at("d").at("print") == "kodak_2302");   // film and print: one step
    CHECK(j.at("steps").at(1).at("d").size() == 1 && j.at("steps").at(1).at("d").at("film_development_time") == 9.0);
    CHECK(j.at("steps").at(2).at("d").size() == 1);
    CHECK(j.at("steps").at(3).at("d").size() == 2 && j.at("steps").at(3).at("d").at("camera_filter") == "hoya_r1");
    CHECK(j.at("start").at("film_development_time").is_null() && j.at("start").at("camera_filter") == "none");
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r));

    // v5_undo_chain: through text and back into a History, the film pick (paper included) and the time step undone one by one
    // end bit for bit on the start
    PhotoRecord u = r;
    u.photo = photo(L"v5_undo.ARW");
    u.steps.resize(2);
    u.position = 2;
    const auto read_back = read_ok(Json::parse(record_json(u).dump()));
    CHECK(read_back);
    if (read_back) {
        History h;
        h.restore(read_back->start, read_back->steps, read_back->position, read_back->folded);
        CHECK(h.current().film_development_time == 9.0 && h.current().print == "kodak_2302");
        const auto one = h.undo();
        CHECK(one && !one->film_development_time && one->print == "kodak_2302" && one->film == "kodak_doublex");
        const auto two = h.undo();   // the film pick undone: the colour paper is back with the film
        CHECK(two && *two == u.start && render_settings_json(*two).dump() == render_settings_json(u.start).dump());
        CHECK(!h.undo());
    }
}

// Film None (P-N2): record format 6. A version-5 record with a film (plan 13's OTARU) reads unchanged and opening writes nothing;
// "film": "" is a version-6 value, a RecordError in a version 1 to 5 record (start or step); a None -> film -> None history
// round-trips through text and back through undo.
void test_v6(const fs::path& dir) {
    const PhotoRef p5 = photo(L"v6_v5_portra.ARW");
    Json v5 = record_json(PhotoRecord{p5, RenderSettings{}, {}, 0, false, 5});
    v5["version"] = 5;
    v5["start"].erase("paper_grade");   // a version-5 record has none (plan 13b)
    v5["start"].erase("marks");         // plan 15
    v5["start"].erase("geometry");   // plan 15c: nor geometry
    v5["start"].erase("scene");   // plan 18: nor scene
    v5["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v5["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v5["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    v5["steps"] = Json::array({Json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    v5["position"] = 1u;
    const auto old = read_ok(v5);
    CHECK(old && old->start.film == "kodak_portra_400" && old->steps.size() == 1);
    fs::create_directories(dir);
    const fs::path f5 = file_of(dir, p5);
    const std::string text = v5.dump();
    write(f5, text);
    {
        EditStore a(dir);
        const auto got = a.load(p5);
        CHECK(got && got->rev == 5 && got->steps.size() == 1 && got->start.film == "kodak_portra_400");
    }
    CHECK(bytes(f5) == text);   // opening a version-5 record never rewrites it

    // film_none_in_old_record_refused: "film": "" in a version 1 to 5 record, in the start or a step
    for (const int version : {5, 4}) {
        Json j = version == 5 ? v5 : v4_record(photo(L"v6_v4.ARW"));
        CHECK(!record_error([&] { record_from(j); }));
        CHECK(record_error([&] { Json k = j; k["start"]["film"] = ""; record_from(k); }));
        CHECK(record_error([&] { Json k = j; k["steps"][0]["d"]["film"] = ""; record_from(k); }));
    }
    CHECK(record_error([&] { Json k = v1_record(photo(L"v6_v1.ARW")); k["start"]["film"] = ""; record_from(k); }));
    CHECK(record_error([&] { Json k = v3_record(photo(L"v6_v3.ARW")); k["start"]["film"] = ""; record_from(k); }));
    // the same text as a version-6 record reads
    CHECK(!record_error([&] { Json k = v5; k["version"] = 6; k["start"]["film"] = ""; record_from(k); }));

    // v6_roundtrip: None -> Portra -> None
    const ProfileChoices choices = read_profile_choices(data_dir() / "profiles");
    ProfileChoice portra;
    for (const ProfileChoice& c : choices.films)
        if (c.stock == "kodak_portra_400") portra = c;
    CHECK(portra.stock == "kodak_portra_400");
    PhotoRecord r;
    r.photo = photo(L"v6_roundtrip.ARW");
    r.start = app_default_settings();
    CHECK(!r.start.has_film());
    RenderSettings s = film_pick(r.start, portra, choices);
    r.steps.push_back({"film", s, false, {}});
    s = film_pick(s, ProfileChoice{}, choices);
    r.steps.push_back({"film", s, false, {}});
    CHECK(s == r.start);   // None again is the opening state
    r.position = 2;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("film") == "");
    CHECK(j.at("steps").at(0).at("d").size() == 1 && j.at("steps").at(0).at("d").at("film") == "kodak_portra_400");
    CHECK(j.at("steps").at(1).at("d").size() == 1 && j.at("steps").at(1).at("d").at("film") == "");
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r));
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        CHECK(!h.current().has_film());
        const auto one = h.undo();
        CHECK(one && one->film == "kodak_portra_400");
        const auto two = h.undo();
        CHECK(two && !two->has_film() && *two == r.start);
    }
}

// Plan 13b task 4 (P13b-R13): record format 7 and paper_grade. A version-6 record (plan 13's OTARU: no paper_grade).
Json v6_record(const PhotoRef& p) {
    Json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 6});
    j["version"] = 6;
    j["start"].erase("paper_grade");
    j["start"].erase("marks");   // plan 15
    j["start"].erase("geometry");   // plan 15c: nor geometry
    j["start"].erase("scene");   // plan 18: nor scene
    j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    j["steps"] = Json::array({Json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j;
}

// version 23: a picture file's automatic items of an older record are metered again; a RAW's, a hand-set one's and a version-23 record's stay
void test_v23() {
    for (const wchar_t* name : {L"v23.JPG", L"v23.tif", L"v23.ARW"}) {
        const bool picture = std::wstring_view(name) != L"v23.ARW";
        PhotoRecord w;
        w.photo = photo(name);
        w.start.auto_exposure = true;
        w.start.ae_ev = 1.25;
        RenderSettings film = w.start, hand = w.start;
        film.ae_ev = 0.75;
        hand.auto_exposure = false, hand.ae_ev = 0, hand.exposure_ev = 2;
        w.steps = {{"film", film, false, {}}, {"exposure_ev", hand, false, {}}};
        w.position = 2;
        Json j = record_json(w);
        const auto now = read_ok(j);
        CHECK(now && now->start.ae_ev == 1.25 && now->steps[0].settings.ae_ev == 0.75);
        j["version"] = 22;
        const auto old = read_ok(j);
        CHECK(old && old->start.auto_exposure && old->start.ae_ev == (picture ? 0 : 1.25) && old->steps[0].settings.ae_ev == (picture ? 0 : 0.75));
        CHECK(old && !old->steps[1].settings.auto_exposure && old->steps[1].settings.exposure_ev == 2);
    }
}

void test_v7(const fs::path& dir) {
    // v6_opens_unchanged: no key reads "2", opening writes nothing, the next save is the current version (8 since plan 14)
    const PhotoRef p6 = photo(L"v7_v6.ARW");
    const Json v6 = v6_record(p6);
    const auto old = read_ok(v6);
    CHECK(old && old->start.paper_grade == "2" && old->steps.size() == 1 && old->steps[0].settings.paper_grade == "2");
    fs::create_directories(dir);
    const fs::path f6 = file_of(dir, p6);
    const std::string text = v6.dump();
    write(f6, text);
    {
        EditStore a(dir);
        const auto got = a.load(p6);
        CHECK(got && got->rev == 6 && got->steps.size() == 1 && got->start.paper_grade == "2");
    }
    CHECK(bytes(f6) == text);   // opening a version-6 record never rewrites it
    CHECK(record_json(*old).at("version") == kRecordVersion);

    // v6_with_grade_refused: paper_grade in a version-6 (or older) record, in the start or a step's "d"
    CHECK(record_error([&] { Json j = v6; j["start"]["paper_grade"] = "3"; record_from(j); }));
    CHECK(record_error([&] { Json j = v6; j["steps"][0]["d"]["paper_grade"] = "3"; record_from(j); }));
    CHECK(record_error([&] { Json j = v6; j["start"]["paper_grade"] = "2"; record_from(j); }));   // even the default
    CHECK(record_error([&] { Json j = v4_record(photo(L"v7_v4.ARW")); j["start"]["paper_grade"] = "3"; record_from(j); }));
    CHECK(record_error([&] { Json j = v1_record(photo(L"v7_v1.ARW")); j["start"]["paper_grade"] = "3"; record_from(j); }));
    // the same text as a version-7 record reads
    CHECK(!record_error([&] { Json j = v6; j["version"] = 7; j["start"]["paper_grade"] = "3"; record_from(j); }));
    CHECK(record_error([&] { Json j = v6; j["version"] = 7; j["start"]["paper_grade"] = 3; record_from(j); }));   // not text

    // v7_roundtrip: HP5 (its Multigrade pairing), grade 5, another paper; a step's "d" holds the changed keys
    const ProfileChoices choices = read_profile_choices(list_all_profiles(data_dir()), data_dir());
    ProfileChoice hp5;
    for (const ProfileChoice& c : choices.films)
        if (c.stock == "ilford_hp5_plus") hp5 = c;
    CHECK(hp5.channel_model == "bw" && hp5.source == "fotufilm");
    PhotoRecord r;
    r.photo = photo(L"v7_roundtrip.ARW");
    r.start = app_default_settings();
    RenderSettings s = film_pick(r.start, hp5, choices);   // film and paper in one step; the grade stays 2
    r.steps.push_back({"film", s, false, {}});
    s.paper_grade = "5";
    r.steps.push_back({"paper_grade", s, false, {}});
    s.print = "kodak_2302";   // the panel's paper pick: the grade goes back to 2 in the same step
    s.paper_grade = "2";
    r.steps.push_back({"print", s, false, {}});
    r.position = 3;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("paper_grade") == "2");
    CHECK(j.at("steps").at(0).at("d").size() == 2 && j.at("steps").at(0).at("d").at("print") == "ilford_multigrade_iv_rc");
    CHECK(j.at("steps").at(1).at("d") == Json({{"paper_grade", "5"}}));
    CHECK(j.at("steps").at(2).at("d") == Json({{"print", "kodak_2302"}, {"paper_grade", "2"}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].settings.paper_grade == "5");

    // v7_undo_chain: Ctrl+Z to the end, bit for bit on the start (the paper and its grade come back together)
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto one = h.undo();   // the paper pick: Multigrade and grade 5 together
        CHECK(one && one->print == "ilford_multigrade_iv_rc" && one->paper_grade == "5");
        const auto two = h.undo();
        CHECK(two && two->paper_grade == "2" && two->print == "ilford_multigrade_iv_rc");
        const auto three = h.undo();   // the film pick: the colour paper is back
        CHECK(three && *three == r.start && render_settings_json(*three).dump() == render_settings_json(r.start).dump());
        CHECK(!h.undo());
    }
}

// Version 8 (plan 14 task 3, P14-R4): a step's "lib".
void test_v8(const fs::path& dir) {
    // v7_opens_unchanged: a version-7 record reads, opening it writes nothing, the next save is version 8 with no "lib" key
    const PhotoRef p7 = photo(L"v8_v7.ARW");
    Json v7 = v6_record(p7);
    v7["version"] = 7;
    v7["start"]["paper_grade"] = "2";
    fs::create_directories(dir);
    const fs::path f7 = file_of(dir, p7);
    const std::string text = v7.dump();
    write(f7, text);
    {
        EditStore a(dir);
        const auto got = a.load(p7);
        CHECK(got && got->rev == 6 && got->steps.size() == 1 && got->steps[0].lib == 0);
        CHECK(got && record_json(*got).at("version") == kRecordVersion && !record_json(*got).at("steps").at(0).contains("lib"));
    }
    CHECK(bytes(f7) == text);

    // "lib" in a version-7 (or older) record is refused, in any step
    CHECK(record_error([&] { Json j = v7; j["steps"][0]["lib"] = 1; record_from(j); }));
    CHECK(record_error([&] { Json j = v6_record(photo(L"v8_v6.ARW")); j["steps"][0]["lib"] = 1; record_from(j); }));
    CHECK(record_error([&] { Json j = v1_record(photo(L"v8_v1.ARW")); j["steps"][0]["lib"] = 1; record_from(j); }));

    // version 8: lib >= 1 as a whole number only
    Json v8 = v7;
    v8["version"] = 8;
    CHECK(!record_error([&] { Json j = v8; record_from(j); }));
    for (const Json& good : {Json(uint64_t(1)), Json(uint64_t(7)), Json(uint64_t(1) << 40)})   // as a parsed file holds them: unsigned
        CHECK(!record_error([&] { Json j = v8; j["steps"][0]["lib"] = good; record_from(j); }));
    for (const Json& wrong : {Json(0), Json(-1), Json("x"), Json(1.5), Json(true), Json(nullptr)})
        CHECK(record_error([&] { Json j = v8; j["steps"][0]["lib"] = wrong; record_from(j); }));

    // lib written only when != 0, and read back; two tagged steps and an ordinary one
    PhotoRecord r;
    r.photo = photo(L"v8_roundtrip.ARW");
    RenderSettings s;
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.5;
    r.steps.push_back({"paste_settings", s, false, {}, 3});
    s.print_exposure = 1.2;
    r.steps.push_back({"print_exposure", s, false, {}, 0});
    s.boost_ev = 1;
    r.steps.push_back({"paste_settings", s, false, {}, 4});
    r.position = 3;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("steps").at(0).at("lib") == 3 && !j.at("steps").at(1).contains("lib") &&
          j.at("steps").at(2).at("lib") == 4);
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[0].lib == 3 && back->steps[1].lib == 0 && back->steps[2].lib == 4);

    // a record of the version after this one's: refused, and the file is never touched (load throws, a save of that photo is refused)
    const PhotoRef p9 = photo(L"v8_v9.ARW");
    Json v9 = v8;
    v9["version"] = kRecordVersion + 1;
    v9["path"] = p9.path.string();
    CHECK(record_error([&] { record_from(v9); }));
    const fs::path f9 = file_of(dir, p9);
    const std::string t9 = v9.dump();
    write(f9, t9);
    {
        EditStore a(dir);
        a.on_error = [](const std::wstring&) {};
        bool threw = false;
        try {
            a.load(p9);
        } catch (const RecordError&) {
            threw = true;
        }
        CHECK(threw);
        PhotoRecord w;
        w.photo = p9;
        a.save(w);
        a.flush();
    }
    CHECK(bytes(f9) == t9);
}

// Plan 14b task 5 (P14b-R9): record format 9, the photo info. "meta" in the start only when not the default, "m" in a step only when it
// differs from the step before; a version-8 record reads unchanged and is written as 9; the keys in a version-8 or older record are a RecordError.
PhotoMeta rand_meta(std::mt19937_64& rng) {
    return PhotoMeta{int(rng() % 6), Flag(rng() % 3), Label(rng() % 6)};
}

void test_v9(const fs::path& dir) {
    const auto m = [](int r, Flag f = Flag::None, Label l = Label::None) { return PhotoMeta{r, f, l}; };

    // the writing: nothing for the default, "meta" in the start, "m" only on the steps that change it, an empty "d" for an info step
    PhotoRecord r;
    r.photo = photo(L"v9_write.ARW");
    RenderSettings s;
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.5;
    r.steps.push_back({"exposure_ev", s, false, {}, 0, PhotoMeta{}});
    r.steps.push_back({"rating", s, false, {}, 0, m(3)});
    r.steps.push_back({"exposure_ev", [&] { RenderSettings t = s; t.print_exposure = 1.2; return t; }(), false, {}, 0, m(3)});
    r.steps.push_back({"label", [&] { RenderSettings t = s; t.print_exposure = 1.2; return t; }(), false, {}, 5, m(3, Flag::Pick, Label::Purple)});
    r.position = 4;
    Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && kRecordVersion >= 9);
    CHECK(!j.contains("meta"));
    CHECK(!j.at("steps").at(0).contains("m") && j.at("steps").at(1).at("m") == Json::array({3, 0, 0}) && !j.at("steps").at(2).contains("m"));
    CHECK(j.at("steps").at(3).at("m") == Json::array({3, 1, 5}) && j.at("steps").at(3).at("d").empty() && j.at("steps").at(1).at("d").empty());
    auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].meta == m(3) && back->steps[2].meta == m(3) && back->steps[3].meta == m(3, Flag::Pick, Label::Purple));
    r.start_meta = m(2, Flag::Reject, Label::Red);
    for (HistoryStep& st : r.steps) st.meta = r.start_meta;   // no step changes it
    j = record_json(r);
    CHECK(j.at("meta") == Json::array({2, 2, 1}));
    for (const Json& st : j.at("steps")) CHECK(!st.contains("m"));
    back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->start_meta == r.start_meta && back->steps[0].meta == r.start_meta);
    r.steps[1].meta = PhotoMeta{};   // a step back to the default is written, as [0,0,0]
    r.steps[2].meta = PhotoMeta{};
    r.steps[3].meta = PhotoMeta{};
    j = record_json(r);
    CHECK(!j.at("steps").at(0).contains("m") && j.at("steps").at(1).at("m") == Json::array({0, 0, 0}));
    back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r));

    // 1,000 random records: round trip record_json -> record_from unchanged, the info included
    std::mt19937_64 rng(9);
    for (int k = 0; k < 1000; ++k) {
        PhotoRecord x;
        x.photo = photo(L"v9_random.ARW");
        RenderSettings cur;
        cur.auto_exposure = false;   // plan 25c (P25c-R2): the exposure steps set it by hand
        x.start_meta = rng() % 3 ? PhotoMeta{} : rand_meta(rng);
        PhotoMeta pm = x.start_meta;
        const size_t n = rng() % 9;
        for (size_t i = 0; i < n; ++i) {
            const bool own = rng() % 2;
            if (own) cur.exposure_ev = double(rng() % 9) / 8 - 0.5;
            if (!own || rng() % 3 == 0) pm = rng() % 3 ? rand_meta(rng) : pm;   // an info step may also leave it equal
            x.steps.push_back({own ? "exposure_ev" : "rating", cur, false, {}, rng() % 4 == 0 ? rng() % 5 + 1 : 0, pm});
        }
        x.position = n ? rng() % (n + 1) : 0;
        x.folded = rng() % 2;
        const auto got = read_ok(Json::parse(record_json(x).dump()));
        CHECK(got && same(*got, x));
        if (!got || !same(*got, x)) break;
    }

    // v8_opens_unchanged: a hand-made version-8 record (with "lib") reads, opening and closing leave its bytes, the next save is version 9
    const PhotoRef p8 = photo(L"v9_v8.ARW");
    PhotoRecord o;
    o.photo = p8;
    RenderSettings so;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"paste_settings", so, false, {}, 3, PhotoMeta{}});
    so.print_exposure = 1.2;
    o.steps.push_back({"print_exposure", so, false, {}, 0, PhotoMeta{}});
    o.position = 2;
    o.rev = 4;
    Json v8 = record_json(o);
    v8["version"] = 8;
    v8["start"].erase("marks");   // plan 15
    v8["start"].erase("geometry");   // plan 15c: nor geometry
    v8["start"].erase("scene");   // plan 18: nor scene
    v8["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v8["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v8["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v8.contains("meta") && !v8.at("steps").at(0).contains("m"));
    fs::create_directories(dir);
    const fs::path f8 = file_of(dir, p8);
    const std::string t8 = v8.dump();
    write(f8, t8);
    {
        EditStore a(dir);
        const auto got = a.load(p8);
        CHECK(got && got->rev == 4 && got->steps.size() == 2 && got->steps[0].lib == 3 && got->start_meta == PhotoMeta{} && got->steps[1].meta == PhotoMeta{});
        CHECK(got && record_json(*got).at("version") == kRecordVersion);
    }
    CHECK(bytes(f8) == t8);
    {
        EditStore a(dir);
        auto got = a.load(p8);
        CHECK(got.has_value());
        if (got) {
            got->steps.push_back({"rating", got->steps.back().settings, false, {}, 0, m(4)});
            got->position = 3;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f8));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 5 && written.at("steps").at(2).at("m") == Json::array({4, 0, 0}));

    // "m" / "meta" in a version-8 (or older) record: RecordError, even when the value is fine
    CHECK(record_error([&] { Json x = v8; x["steps"][0]["m"] = Json::array({1, 0, 0}); record_from(x); }));
    CHECK(record_error([&] { Json x = v8; x["meta"] = Json::array({1, 0, 0}); record_from(x); }));
    CHECK(record_error([&] { Json x = v8; x["meta"] = Json::array({0, 0, 0}); record_from(x); }));
    CHECK(record_error([&] { Json x = v6_record(photo(L"v9_v6.ARW")); x["steps"][0]["m"] = Json::array({1, 0, 0}); record_from(x); }));
    CHECK(record_error([&] { Json x = v6_record(photo(L"v9_v6b.ARW")); x["meta"] = Json::array({1, 0, 0}); record_from(x); }));
    CHECK(record_error([&] { Json x = v1_record(photo(L"v9_v1.ARW")); x["meta"] = Json::array({1, 0, 0}); record_from(x); }));
    // the same text as a version 9 record reads
    CHECK(!record_error([&] { Json x = v8; x["version"] = 9; x["steps"][0]["m"] = Json::array({1, 0, 0}); x["meta"] = Json::array({1, 0, 0}); record_from(x); }));

    // wrong values: out of range, the wrong length or type, null
    Json v9 = v8;
    v9["version"] = 9;
    for (const Json& bad : {Json::array({6, 0, 0}), Json::array({0, 3, 0}), Json::array({0, 0, 9}), Json::array({1}), Json::array({1, 0, 0, 0}),
                            Json::array({-1, 0, 0}), Json::array({1.5, 0, 0}), Json::array({"1", 0, 0}), Json::array({true, 0, 0}), Json("x"),
                            Json(nullptr), Json::object(), Json(1)}) {
        CHECK(record_error([&] { Json x = v9; x["steps"][0]["m"] = bad; record_from(x); }));
        CHECK(record_error([&] { Json x = v9; x["meta"] = bad; record_from(x); }));
    }
    CHECK(record_error([&] { Json x = v9; x["steps"][0]["m"] = Json::array({6, 0, 0}); x["steps"][1]["m"] = Json::array({1, 0, 0}); record_from(x); }));
    CHECK(!record_error([&] { Json x = v9; x["meta"] = Json::array({5, 2, 5}); x["steps"][0]["m"] = Json::array({0, 0, 0}); record_from(x); }));

    // a record of the version after this one's: refused, and the file is never touched
    const PhotoRef p10 = photo(L"v9_v10.ARW");
    Json v10 = v9;
    v10["version"] = kRecordVersion + 1;
    v10["path"] = p10.path.string();
    CHECK(record_error([&] { record_from(v10); }));
    const fs::path f10 = file_of(dir, p10);
    const std::string t10 = v10.dump();
    write(f10, t10);
    {
        EditStore a(dir);
        a.on_error = [](const std::wstring&) {};
        bool threw = false;
        try {
            a.load(p10);
        } catch (const RecordError&) {
            threw = true;
        }
        CHECK(threw);
        PhotoRecord w;
        w.photo = p10;
        a.save(w);
        a.flush();
    }
    CHECK(bytes(f10) == t10);
}

// Version 10 (plan 15 task 1, P15-R5): the "marks" key. A step's "d" holds only the changed marks keys (two levels: the group, then the
// key); a version-9 record reads with the default marks, an open never rewrites it, and its next save is version 10; "marks" in a
// version-9 or older record is a RecordError.
void test_v10(const fs::path& dir) {
    // version_10: the write
    CHECK(kRecordVersion >= 10);
    PhotoRecord r;
    r.photo = photo(L"v10_write.ARW");
    RenderSettings s;
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.5;
    r.steps.push_back({"exposure_ev", s, false, {}});
    s.marks.border = {"black", 0.08};
    r.steps.push_back({"marks_border_style", s, false, {}});
    s.marks.leak.active = true;
    s.marks.leak.amount = 2;
    r.steps.push_back({"marks_leak_active", s, false, {}});
    s.marks.leak.seed = 99;
    s.marks.stamp.ev = 5;
    r.steps.push_back({"marks_two_groups", s, false, {}});
    r.position = 4;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("marks") == film_marks_json(FilmMarks{}));
    CHECK(!j.at("steps").at(0).at("d").contains("marks"));
    CHECK(j.at("steps").at(1).at("d").at("marks") == Json({{"border", {{"style", "black"}, {"width", 0.08}}}}));
    CHECK(j.at("steps").at(2).at("d").at("marks") == Json({{"leak", {{"active", true}, {"amount", 2.0}}}}));
    CHECK(j.at("steps").at(3).at("d").at("marks") == Json({{"leak", {{"seed", 99}}}, {"stamp", {{"ev", 5.0}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[3].settings.marks == s.marks);

    // undo and redo of a marks change: bit for bit
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto three = h.undo();
        CHECK(three && three->marks.leak.seed == 0 && three->marks.stamp.ev == 2.5 && three->marks.leak.active &&
              three->marks.border.style == "black");
        const auto two = h.undo();
        CHECK(two && two->marks.border == BorderSettings{"black", 0.08} && !two->marks.leak.active);
        const auto one = h.undo();
        CHECK(one && one->marks == FilmMarks{});
        CHECK(h.redo() && h.redo() && h.redo());
        CHECK(h.current() == s && render_settings_json(h.current()).dump() == render_settings_json(s).dump());
    }

    // a record written before spec item 133 ("edge", no "kind"): read as "auto" in the start AND in the steps, whose "d" goes onto a start that has "kind" by then
    // (owner 2026-12-31: 68 photos of a catalog could be neither pasted onto nor copied)
    {
        PhotoRecord made;
        made.photo = r.photo;
        made.start.marks.leak.seed = 7;
        RenderSettings step = made.start;
        step.marks.leak.amount = 4;
        step.marks.leak.size = 0.95;
        made.steps.push_back({"paste_settings", step, false, {}});
        step.marks.leak.active = true;
        made.steps.push_back({"marks_leak_active", step, false, {}});
        made.position = 2;
        Json x = record_json(made);
        x["version"] = 19;
        x["start"]["marks"]["leak"].erase("kind");
        x["start"]["marks"]["leak"]["edge"] = "auto";
        x["steps"][0]["d"]["marks"]["leak"]["edge"] = "top";
        x["steps"][1]["d"]["marks"]["leak"]["edge"] = "left";
        try {
            const PhotoRecord back = record_from(x);
            CHECK(back.steps.size() == 2 && back.start.marks == made.start.marks);
            CHECK(back.steps.at(0).settings.marks == made.steps[0].settings.marks && back.steps.at(1).settings.marks == made.steps[1].settings.marks);
            CHECK(record_from(record_json(back)).steps.at(1).settings.marks == made.steps[1].settings.marks);   // and written new
        } catch (const std::exception& e) {
            std::fprintf(stderr, "a record with the old leak: %s\n", e.what());
            CHECK(false);
        }
    }
    // old_record: a version-9 record (no "marks") reads with the default marks; an open writes nothing; the first save is version 10
    const PhotoRef p9 = photo(L"v10_v9.ARW");
    PhotoRecord o;
    o.photo = p9;
    RenderSettings so;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v9 = record_json(o);
    v9["version"] = 9;
    v9["start"].erase("marks");
    v9["start"].erase("geometry");   // plan 15c: nor geometry
    v9["start"].erase("scene");   // plan 18: nor scene
    v9["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v9["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v9["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v9.at("steps").at(0).at("d").contains("marks"));
    const auto old = read_ok(v9);
    FilmMarks seeded;   // the default marks but the photo's own leak seed (read only)
    seeded.leak.seed = leak_seed_of(p9);
    CHECK(old && old->start.marks == seeded && old->steps.size() == 1 && old->steps[0].settings.marks == seeded);
    const auto old_b = read_ok([&] { Json x = v9; x["path"] = photo(L"v10_v9_other.ARW").path.string(); return x; }());
    CHECK(old_b && old_b->start.marks.leak.seed != old->start.marks.leak.seed && old_b->start.marks.leak.seed == leak_seed_of(old_b->photo));
    CHECK(old_b && old_b->start.marks.leak.seed != 0 && old->start.marks.leak.seed != 0);
    fs::create_directories(dir);
    const fs::path f9 = file_of(dir, p9);
    const std::string t9 = v9.dump();
    write(f9, t9);
    {
        EditStore a(dir);
        const auto got = a.load(p9);
        CHECK(got && got->rev == 3 && got->start.marks == seeded);
    }
    CHECK(bytes(f9) == t9);
    {
        EditStore a(dir);
        auto got = a.load(p9);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.marks.border.style = "white";
            got->steps.push_back({"marks_border_style", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f9));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("marks") &&
          written.at("steps").at(1).at("d").at("marks") == Json({{"border", {{"style", "white"}}}}));

    // "marks" in a version-9 (or older) record: RecordError, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json x = v9; x["start"]["marks"] = film_marks_json(FilmMarks{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v9; x["steps"][0]["d"]["marks"] = Json({{"border", {{"style", "white"}}}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v6_record(photo(L"v10_v6.ARW")); x["start"]["marks"] = film_marks_json(FilmMarks{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v1_record(photo(L"v10_v1.ARW")); x["start"]["marks"] = film_marks_json(FilmMarks{}); record_from(x); }));
    // the same text as a version-10 record reads, and a version-10 record without "marks" reads as the default
    CHECK(!record_error([&] { Json x = v9; x["version"] = 10; x["start"]["marks"] = film_marks_json(FilmMarks{}); record_from(x); }));
    CHECK(!record_error([&] { Json x = v9; x["version"] = 10; record_from(x); }));
    {   // a version-10 record keeps its stored seed, and one without "marks" reads the default (seed 0)
        Json x = v9;
        x["version"] = 10;
        x["start"]["marks"] = film_marks_json(FilmMarks{});
        x["start"]["marks"]["leak"]["seed"] = 5;
        const auto kept = read_ok(x);
        CHECK(kept && kept->start.marks.leak.seed == 5);
        x["start"].erase("marks");
        const auto none = read_ok(x);
        CHECK(none && none->start.marks == FilmMarks{});
    }
    // a step's "d" for marks: the group / key objects the reader knows, nothing empty
    Json v10 = v9;
    v10["version"] = 10;
    v10["start"]["marks"] = film_marks_json(FilmMarks{});
    CHECK(!record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json({{"leak", {{"amount", 2.0}}}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json::object(); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json({{"leak", Json::object()}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json({{"leak", {{"amount", 9.0}}}}); record_from(x); }));   // out of range
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json({{"leak", {{"nope", 1}}}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = Json({{"glow", {{"amount", 1}}}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["marks"] = 3; record_from(x); }));
}

// Version 11 (plan 15c task 2, P15c-R3): the "geometry" key. A step's "d" holds only the changed geometry keys (one level deep, as "edit");
// a version-10 record reads with the default geometry, an open never rewrites it, and its next save is version 11; "geometry" in a
// version-10 or older record is a RecordError.
void test_v11(const fs::path& dir) {
    CHECK(kRecordVersion >= 11);
    PhotoRecord r;
    r.photo = photo(L"v11_write.ARW");
    RenderSettings s;
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.5;
    r.steps.push_back({"exposure_ev", s, false, {}});
    s.geometry.angle = 2.5;
    r.steps.push_back({"crop_angle", s, false, {}});
    s.geometry = rotate_right(s.geometry);   // the centred full frame: only turn changes
    r.steps.push_back({"rotate_right", s, false, {}});
    s.geometry.w = 0.5;
    s.geometry.mirror = true;
    r.steps.push_back({"crop", s, false, {}});
    r.position = 4;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("geometry") == geometry_json(Geometry{}));
    CHECK(!j.at("steps").at(0).at("d").contains("geometry"));
    CHECK(j.at("steps").at(1).at("d").at("geometry") == Json({{"angle", 2.5}}));
    CHECK(j.at("steps").at(2).at("d").at("geometry") == Json({{"turn", 1}}));   // only what differs from the step before
    CHECK(j.at("steps").at(3).at("d").at("geometry") == Json({{"mirror", true}, {"w", 0.5}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[3].settings.geometry == s.geometry);

    // undo and redo of a geometry change: bit for bit
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto three = h.undo();
        CHECK(three && three->geometry.w == 1 && !three->geometry.mirror && three->geometry.turn == 1);
        const auto two = h.undo();
        CHECK(two && two->geometry.turn == 0 && two->geometry.angle == 2.5);
        const auto one = h.undo();
        CHECK(one && one->geometry == Geometry{});
        CHECK(h.redo() && h.redo() && h.redo());
        CHECK(h.current() == s && render_settings_json(h.current()).dump() == render_settings_json(s).dump());
    }

    // old_record: a version-10 record (no "geometry") reads with the default geometry, byte for byte untouched by an open; the first save is version 11
    const PhotoRef p10 = photo(L"v11_v10.ARW");
    PhotoRecord o;
    o.photo = p10;
    RenderSettings so;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v10 = record_json(o);
    v10["version"] = 10;
    v10["start"].erase("geometry");
    v10["start"].erase("scene");   // plan 18: nor scene
    v10["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v10["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v10["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v10.at("steps").at(0).at("d").contains("geometry"));
    const auto old = read_ok(v10);
    CHECK(old && old->start.geometry == Geometry{} && old->steps.size() == 1 && old->steps[0].settings.geometry == Geometry{});
    fs::create_directories(dir);
    const fs::path f10 = file_of(dir, p10);
    const std::string t10 = v10.dump();
    write(f10, t10);
    {
        EditStore a(dir);
        const auto got = a.load(p10);
        CHECK(got && got->rev == 3 && got->start.geometry == Geometry{});
    }
    CHECK(bytes(f10) == t10);
    {
        EditStore a(dir);
        auto got = a.load(p10);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.geometry.turn = 3;
            got->steps.push_back({"rotate_left", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f10));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("geometry") &&
          written.at("steps").at(1).at("d").at("geometry") == Json({{"turn", 3}}));

    // "geometry" in a version-10 (or older) record: RecordError, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json x = v10; x["start"]["geometry"] = geometry_json(Geometry{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v10; x["steps"][0]["d"]["geometry"] = Json({{"angle", 1.0}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v6_record(photo(L"v11_v6.ARW")); x["start"]["geometry"] = geometry_json(Geometry{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v1_record(photo(L"v11_v1.ARW")); x["start"]["geometry"] = geometry_json(Geometry{}); record_from(x); }));
    // the same text as a version-11 record reads, and a version-11 record without "geometry" reads as the default
    CHECK(!record_error([&] { Json x = v10; x["version"] = 11; x["start"]["geometry"] = geometry_json(Geometry{}); record_from(x); }));
    CHECK(!record_error([&] { Json x = v10; x["version"] = 11; record_from(x); }));
    // a step's "d" for geometry: the keys the reader knows, none empty, all in range
    Json v11 = v10;
    v11["version"] = 11;
    v11["start"]["geometry"] = geometry_json(Geometry{});
    CHECK(!record_error([&] { Json x = v11; x["steps"][0]["d"]["geometry"] = Json({{"cx", 0.25}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["steps"][0]["d"]["geometry"] = Json::object(); record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["steps"][0]["d"]["geometry"] = Json({{"angle", 46.0}}); record_from(x); }));   // out of range
    CHECK(record_error([&] { Json x = v11; x["steps"][0]["d"]["geometry"] = Json({{"nope", 1}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["steps"][0]["d"]["geometry"] = 3; record_from(x); }));
}

// Version 12 (plan 16 task 1, P16-R5): the key "copy" (whole >= 1), a virtual copy's record only. A copy record round-trips, an original's
// record is the same bytes as before but for the version number, "copy" in a version-11 or older record is a RecordError, and a record
// of another copy is another photo's (same_photo).
void test_v12_copy(const fs::path& dir) {
    CHECK(kRecordVersion >= 12);
    PhotoRef orig = photo(L"v12_copy.ARW");
    PhotoRef two = orig;
    two.copy = 2;
    PhotoRecord r = record(two, 2);
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("copy") == 2);
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->photo.copy == 2);
    CHECK(!record_json(record(orig, 2)).contains("copy"));   // an original's record has no "copy"

    // a version-11 file (an original's record: the record of today but for the version) reads and is rewritten as 12, nothing else changing
    PhotoRecord o = record(orig, 3);
    o.start.auto_exposure = true;   // plan 25c (P25c-R12): an older record's exposure 0 reads as automatic, so the start is that already
    o.rev = 7;
    Json v11 = record_json(o);
    v11["version"] = 11;
    v11["start"].erase("scene");   // plan 18: a version-11 record has none
    v11["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v11["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v11["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    const auto old = read_ok(v11);
    CHECK(old && same(*old, o));
    fs::create_directories(dir);
    const fs::path f11 = file_of(dir, orig);
    const std::string t11 = v11.dump();
    write(f11, t11);
    {
        EditStore a(dir);
        const auto got = a.load(orig);
        CHECK(got && got->rev == 7 && same(*got, o));
    }
    CHECK(bytes(f11) == t11);   // an open writes nothing
    {
        EditStore a(dir);
        auto got = a.load(orig);
        CHECK(got.has_value());
        if (got) a.save(*got);
        a.flush();
    }
    Json after = Json::parse(bytes(f11));
    CHECK(after.at("version") == kRecordVersion && after.at("rev") == 8);
    after["version"] = 11;
    after["start"].erase("scene");   // plan 18: the same bytes but for the version, the rev and the new key
    after["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    after["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    after["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    after["rev"] = 7;
    CHECK(after.dump() == t11);   // the bytes are the same but for the version and the rev

    // "copy" in a version-11 (or older) record: RecordError, "copy" must be a whole number >= 1
    CHECK(record_error([&] { Json x = v11; x["copy"] = 2; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 1; x["copy"] = 2; record_from(x); }));
    CHECK(!record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = 2; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = 0; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = -1; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = "2"; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = 1.5; record_from(x); }));
    CHECK(record_error([&] { Json x = v11; x["version"] = 12; x["copy"] = 4294967296ull; record_from(x); }));   // past uint32

    // a record of another copy is another photo's: load refuses it, the file kept
    const PhotoRef three = [&] { PhotoRef c = orig; c.copy = 3; return c; }();
    const fs::path f3 = file_of(dir, three);
    write(f3, record_json(record(two, 1)).dump());   // copy 2's record under copy 3's key
    EditStore a(dir);
    CHECK(record_error([&] { a.load(three); }));
    write(f3, record_json(record(orig, 1)).dump());   // the original's record under copy 3's key
    CHECK(record_error([&] { a.load(three); }));
}

// Version 13 (plan 18 task 1, P18-R9): the key "scene" (the pre-film scene adjustments). v13_scene_roundtrip: a record with scene steps writes and
// reads back the same, "d" holding only the changed scene keys; v12_refuses_scene: "scene" in a version-12 or older record is a RecordError;
// v12_reads: a version-12 record without it reads as the default, byte for byte untouched by an open, the first save is version 13; scene_partial_d.
void test_v13_scene(const fs::path& dir) {
    CHECK(kRecordVersion == 24);   // plan 25c: the version a record is written as now
    PhotoRecord r;
    r.photo = photo(L"v13_scene.ARW");
    RenderSettings s;
    s.scene.red_hue = 20;
    r.steps.push_back({"scene_red_hue", s, false, {}});
    s.scene.dehaze = 30;
    r.steps.push_back({"scene_dehaze", s, false, {}});
    r.position = 2;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("scene") == scene_adjust_json(SceneAdjust{}));
    CHECK(j.at("steps").at(0).at("d") == Json({{"scene", {{"red_hue", 20.0}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"scene", {{"dehaze", 30.0}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].settings.scene == s.scene && back->steps[0].settings.scene.dehaze == 0);

    // undo and redo of the scene steps, bit for bit; the text of every state the same through the record
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto one = h.undo();
        CHECK(one && one->scene.red_hue == 20 && one->scene.dehaze == 0);
        const auto zero = h.undo();
        CHECK(zero && zero->scene == SceneAdjust{});
        CHECK(h.redo() && h.redo());
        CHECK(h.current() == s && render_settings_json(h.current()).dump() == render_settings_json(s).dump());
    }

    // a mix with other settings: the scene keys and another control in one record keep their own steps
    PhotoRecord m;
    m.photo = photo(L"v13_mix.ARW");
    RenderSettings x;
    x.scene.nr_luminance = 40;
    x.scene.nr_luminance_detail = 80;
    m.steps.push_back({"scene_nr_luminance", x, false, {}});
    x.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    x.exposure_ev = 0.5;
    m.steps.push_back({"exposure_ev", x, false, {}});
    x.scene.shadows_tint = -10;
    x.scene.nr_color = 3;
    m.steps.push_back({"scene_shadows_tint", x, false, {}});
    x.scene = SceneAdjust{};
    m.steps.push_back({"scene_reset", x, false, {}});
    m.position = 4;
    const Json mj = record_json(m);
    CHECK(!mj.at("steps").at(1).at("d").contains("scene") && mj.at("steps").at(1).at("d").contains("exposure_ev"));
    CHECK(mj.at("steps").at(2).at("d").at("scene").size() == 2);   // tint and nr_color
    const auto mback = read_ok(Json::parse(mj.dump()));
    CHECK(mback && same(*mback, m));

    // v12_reads: a version-12 record (no "scene") reads as the default and an open writes nothing; the first save is version 13
    const PhotoRef p12 = photo(L"v13_v12.ARW");
    PhotoRecord o;
    o.photo = p12;
    RenderSettings so;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v12 = record_json(o);
    v12["version"] = 12;
    v12["start"].erase("scene");
    v12["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    v12["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v12["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v12.at("steps").at(0).at("d").contains("scene"));
    const auto old = read_ok(v12);
    CHECK(old && old->start.scene == SceneAdjust{} && old->steps.size() == 1 && old->steps[0].settings.scene == SceneAdjust{});
    fs::create_directories(dir);
    const fs::path f12 = file_of(dir, p12);
    const std::string t12 = v12.dump();
    write(f12, t12);
    {
        EditStore a(dir);
        const auto got = a.load(p12);
        CHECK(got && got->rev == 3 && got->start.scene == SceneAdjust{});
    }
    CHECK(bytes(f12) == t12);
    {
        EditStore a(dir);
        auto got = a.load(p12);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.scene.dehaze = 25;
            got->steps.push_back({"scene_dehaze", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f12));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("scene") &&
          written.at("steps").at(1).at("d").at("scene") == Json({{"dehaze", 25.0}}));

    // v12_refuses_scene: "scene" in a version-12 (or older) record, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json x2 = v12; x2["start"]["scene"] = scene_adjust_json(SceneAdjust{}); record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v12; x2["steps"][0]["d"]["scene"] = Json({{"dehaze", 1.0}}); record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v6_record(photo(L"v13_v6.ARW")); x2["start"]["scene"] = scene_adjust_json(SceneAdjust{}); record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v1_record(photo(L"v13_v1.ARW")); x2["start"]["scene"] = scene_adjust_json(SceneAdjust{}); record_from(x2); }));
    std::string what;
    try {
        Json x2 = v12;
        x2["start"]["scene"] = scene_adjust_json(SceneAdjust{});
        record_from(x2);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"scene\" in a version-12 record") != std::string::npos);
    what.clear();
    try {
        Json x2 = v12;
        x2["steps"][0]["d"]["scene"] = Json({{"dehaze", 1.0}});
        record_from(x2);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"scene\" in a version-12 record") != std::string::npos);
    // the same text as a version-13 record reads, and a version-13 record without "scene" reads as the default
    CHECK(!record_error([&] { Json x2 = v12; x2["version"] = 13; x2["start"]["scene"] = scene_adjust_json(SceneAdjust{}); record_from(x2); }));
    CHECK(!record_error([&] { Json x2 = v12; x2["version"] = 13; record_from(x2); }));

    // a step's "d" for scene: the keys the reader knows, none empty, all in range, whole objects of one level
    Json v13 = v12;
    v13["version"] = 13;
    v13["start"]["scene"] = scene_adjust_json(SceneAdjust{});
    CHECK(!record_error([&] { Json x2 = v13; x2["steps"][0]["d"]["scene"] = Json({{"nr_color", 25.0}}); record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v13; x2["steps"][0]["d"]["scene"] = Json::object(); record_from(x2); }));   // scene_partial_d
    CHECK(record_error([&] { Json x2 = v13; x2["steps"][0]["d"]["scene"] = Json({{"dehaze", 101.0}}); record_from(x2); }));   // out of range
    CHECK(record_error([&] { Json x2 = v13; x2["steps"][0]["d"]["scene"] = Json({{"nope", 1}}); record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v13; x2["steps"][0]["d"]["scene"] = 3; record_from(x2); }));
    CHECK(record_error([&] { Json x2 = v13; x2["start"]["scene"].erase("dehaze"); record_from(x2); }));   // the start's object is whole
}

// Version 14 (plan 19 task 1, P19-R2): the key "sharpen" (Lightroom's Detail sharpening). v14_sharpen_roundtrip: sharpen steps write and read back
// the same, "d" holding only the changed sharpen keys; v13_refuses_sharpen: "sharpen" in a version-13 or older record is a RecordError; v13_reads: a
// version-13 record without it reads as the default, byte for byte untouched by an open, the first save is version 14; sharpen_partial_d.
void test_v14_sharpen(const fs::path& dir) {
    PhotoRecord r;
    r.photo = photo(L"v14_sharpen.ARW");
    RenderSettings s;
    s.sharpen.amount = 40;
    r.steps.push_back({"sharpen_amount", s, false, {}});
    s.sharpen.masking = 30;
    r.steps.push_back({"sharpen_masking", s, false, {}});
    r.position = 2;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("sharpen") == sharpen_json(Sharpen{}));
    CHECK(j.at("steps").at(0).at("d") == Json({{"sharpen", {{"amount", 40.0}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"sharpen", {{"masking", 30.0}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].settings.sharpen == s.sharpen && back->steps[0].settings.sharpen.masking == 0);

    // v13_reads: a version-13 record (scene as written, no "sharpen") reads as the default and an open writes nothing; the first save is version 14
    const PhotoRef p13 = photo(L"v14_v13.ARW");
    PhotoRecord o;
    o.photo = p13;
    o.start.scene.red_hue = 20;
    RenderSettings so = o.start;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v13 = record_json(o);
    v13["version"] = 13;
    v13["start"].erase("sharpen");
    v13["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
    v13["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v13.at("steps").at(0).at("d").contains("sharpen"));
    const auto old = read_ok(v13);
    CHECK(old && old->start.sharpen == Sharpen{} && old->start.scene.red_hue == 20 && old->steps.size() == 1 &&
          old->steps[0].settings.sharpen == Sharpen{} && old->steps[0].settings.scene.red_hue == 20);
    fs::create_directories(dir);
    const fs::path f13 = file_of(dir, p13);
    const std::string t13 = v13.dump();
    write(f13, t13);
    {
        EditStore a(dir);
        const auto got = a.load(p13);
        CHECK(got && got->rev == 3 && got->start.sharpen == Sharpen{} && got->start.scene.red_hue == 20);
    }
    CHECK(bytes(f13) == t13);
    {
        EditStore a(dir);
        auto got = a.load(p13);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.sharpen.amount = 25;
            got->steps.push_back({"sharpen_amount", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f13));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("sharpen") &&
          written.at("start").at("scene").at("red_hue") == 20.0 && written.at("steps").at(1).at("d").at("sharpen") == Json({{"amount", 25.0}}));

    // v13_refuses_sharpen: "sharpen" in a version-13 (or older) record, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json x = v13; x["start"]["sharpen"] = sharpen_json(Sharpen{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v13; x["steps"][0]["d"]["sharpen"] = Json({{"amount", 1.0}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v6_record(photo(L"v14_v6.ARW")); x["start"]["sharpen"] = sharpen_json(Sharpen{}); record_from(x); }));
    CHECK(record_error([&] { Json x = v1_record(photo(L"v14_v1.ARW")); x["start"]["sharpen"] = sharpen_json(Sharpen{}); record_from(x); }));
    std::string what;
    try {
        Json x = v13;
        x["start"]["sharpen"] = sharpen_json(Sharpen{});
        record_from(x);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"sharpen\" in a version-13 record") != std::string::npos);
    what.clear();
    try {
        Json x = v13;
        x["steps"][0]["d"]["sharpen"] = Json({{"amount", 1.0}});
        record_from(x);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"sharpen\" in a version-13 record") != std::string::npos);
    // the same text as a version-14 record reads
    CHECK(!record_error([&] { Json x = v13; x["version"] = 14; x["start"]["sharpen"] = sharpen_json(Sharpen{}); record_from(x); }));
    CHECK(!record_error([&] { Json x = v13; x["version"] = 14; record_from(x); }));

    // sharpen_partial_d: a step's "d" for sharpen holds the keys the reader knows, none empty, all in range, whole objects of one level
    Json v14 = v13;
    v14["version"] = 14;
    v14["start"]["sharpen"] = sharpen_json(Sharpen{});
    CHECK(!record_error([&] { Json x = v14; x["steps"][0]["d"]["sharpen"] = Json({{"radius", 2.0}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v14; x["steps"][0]["d"]["sharpen"] = Json::object(); record_from(x); }));   // sharpen_partial_d
    CHECK(record_error([&] { Json x = v14; x["steps"][0]["d"]["sharpen"] = Json({{"amount", 151.0}}); record_from(x); }));   // out of range
    CHECK(record_error([&] { Json x = v14; x["steps"][0]["d"]["sharpen"] = Json({{"nope", 1}}); record_from(x); }));
    CHECK(record_error([&] { Json x = v14; x["steps"][0]["d"]["sharpen"] = 3; record_from(x); }));
    CHECK(record_error([&] { Json x = v14; x["start"]["sharpen"].erase("radius"); record_from(x); }));   // the start's object is whole
}

// Version 15 (plan 20 task 1, P20-R8): the key "lens" (Lightroom's Lens Corrections > Profile). v15_lens_roundtrip: lens steps write and read back the
// same, "d" holding only the changed lens keys; v14_refuses_lens: "lens" in a version-14 or older record is a RecordError; v14_reads: a version-14 record
// without it reads as the default (on), byte for byte untouched by an open, the first save is version 15; lens_partial_d.
void test_v15_lens(const fs::path& dir) {
    CHECK(kRecordVersion == 24);
    PhotoRecord r;
    r.photo = photo(L"v15_lens.ARW");
    RenderSettings s;
    s.lens.distortion = 60;
    r.steps.push_back({"lens_distortion", s, false, {}});
    s.lens.ca = false;
    r.steps.push_back({"lens_ca", s, false, {}});
    r.position = 2;
    const Json j = record_json(r);
    CHECK(j.at("version") == kRecordVersion && j.at("start").at("lens") == lens_json(LensCorrection{}));
    CHECK(j.at("steps").at(0).at("d") == Json({{"lens", {{"distortion", 60.0}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"lens", {{"ca", false}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].settings.lens == s.lens && back->steps[0].settings.lens.ca && back->steps[0].settings.lens.distortion == 60);

    // undo and redo of the lens steps, bit for bit; the text of every state the same through the record
    if (back) {
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto one = h.undo();
        CHECK(one && one->lens.distortion == 60 && one->lens.ca);
        const auto zero = h.undo();
        CHECK(zero && zero->lens == LensCorrection{});
        CHECK(h.redo() && h.redo());
        CHECK(h.current() == s && render_settings_json(h.current()).dump() == render_settings_json(s).dump());
    }

    // a mix with other settings: the lens keys and other controls in one record keep their own steps, and undo goes back through all of them
    PhotoRecord m;
    m.photo = photo(L"v15_mix.ARW");
    RenderSettings x;
    x.lens.profile = false;
    m.steps.push_back({"lens_profile", x, false, {}});
    x.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    x.exposure_ev = 0.5;
    m.steps.push_back({"exposure_ev", x, false, {}});
    x.geometry.angle = 3;
    x.lens.profile = true;
    x.lens.vignetting = 20;
    m.steps.push_back({"geometry_angle", x, false, {}});
    x.sharpen.amount = 30;
    m.steps.push_back({"sharpen_amount", x, false, {}});
    x.lens = LensCorrection{};
    m.steps.push_back({"lens_reset", x, false, {}});
    m.position = 5;
    const Json mj = record_json(m);
    CHECK(mj.at("steps").at(0).at("d") == Json({{"lens", {{"profile", false}}}}));
    CHECK(!mj.at("steps").at(1).at("d").contains("lens") && mj.at("steps").at(1).at("d").contains("exposure_ev"));
    CHECK(mj.at("steps").at(2).at("d").at("lens").size() == 2 && mj.at("steps").at(2).at("d").contains("geometry"));   // profile and vignetting
    CHECK(!mj.at("steps").at(3).at("d").contains("lens"));
    CHECK(mj.at("steps").at(4).at("d").at("lens") == Json({{"vignetting", 100.0}}));   // only the key that changed
    const auto mback = read_ok(Json::parse(mj.dump()));
    CHECK(mback && same(*mback, m));
    if (mback) {
        History h;
        h.restore(mback->start, mback->steps, mback->position, mback->folded);
        std::vector<RenderSettings> down;
        while (const auto st = h.undo()) down.push_back(*st);
        CHECK(down.size() == 5 && down.back() == mback->start && down.back().lens == LensCorrection{});
        CHECK(down[0].lens.profile && down[0].lens.vignetting == 20 && down[1].lens == down[0].lens);   // after the lens steps and the sharpen step
        CHECK(!down[2].lens.profile && !down[3].lens.profile && down[3].lens.vignetting == 100);       // after the exposure step, after the first lens step
        for (size_t i = 0; i < 5; ++i) CHECK(h.redo().has_value());
        CHECK(h.current() == x);
    }

    // v14_reads: a version-14 record (sharpen as written, no "lens") reads as the default (on) and an open writes nothing; the first save is version 15
    const PhotoRef p14 = photo(L"v15_v14.ARW");
    PhotoRecord o;
    o.photo = p14;
    o.start.sharpen.amount = 25;
    RenderSettings so = o.start;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v14 = record_json(o);
    v14["version"] = 14;
    v14["start"].erase("lens");
    v14["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    CHECK(!v14.at("steps").at(0).at("d").contains("lens"));
    const auto old = read_ok(v14);
    CHECK(old && old->start.lens == LensCorrection{} && old->start.lens.profile && old->start.sharpen.amount == 25 && old->steps.size() == 1 &&
          old->steps[0].settings.lens == LensCorrection{} && old->steps[0].settings.sharpen.amount == 25);
    fs::create_directories(dir);
    const fs::path f14 = file_of(dir, p14);
    const std::string t14 = v14.dump();
    write(f14, t14);
    {
        EditStore a(dir);
        const auto got = a.load(p14);
        CHECK(got && got->rev == 3 && got->start.lens == LensCorrection{} && got->start.sharpen.amount == 25);
    }
    CHECK(bytes(f14) == t14);
    {
        EditStore a(dir);
        auto got = a.load(p14);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.lens.profile = false;
            got->steps.push_back({"lens_profile", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f14));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("lens") &&
          written.at("start").at("sharpen").at("amount") == 25.0 && written.at("steps").at(1).at("d").at("lens") == Json({{"profile", false}}));

    // v14_refuses_lens: "lens" in a version-14 (or older) record, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json y = v14; y["start"]["lens"] = lens_json(LensCorrection{}); record_from(y); }));
    CHECK(record_error([&] { Json y = v14; y["steps"][0]["d"]["lens"] = Json({{"ca", false}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v6_record(photo(L"v15_v6.ARW")); y["start"]["lens"] = lens_json(LensCorrection{}); record_from(y); }));
    CHECK(record_error([&] { Json y = v1_record(photo(L"v15_v1.ARW")); y["start"]["lens"] = lens_json(LensCorrection{}); record_from(y); }));
    std::string what;
    try {
        Json y = v14;
        y["start"]["lens"] = lens_json(LensCorrection{});
        record_from(y);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"lens\" in a version-14 record") != std::string::npos);
    what.clear();
    try {
        Json y = v14;
        y["steps"][0]["d"]["lens"] = Json({{"ca", false}});
        record_from(y);
    } catch (const RecordError& e) {
        what = e.what();
    }
    CHECK(what.find("\"lens\" in a version-14 record") != std::string::npos);
    // the same text as a version-15 record reads
    CHECK(!record_error([&] { Json y = v14; y["version"] = 15; y["start"]["lens"] = lens_json_17(); record_from(y); }));
    CHECK(!record_error([&] { Json y = v14; y["version"] = 15; record_from(y); }));

    // lens_partial_d: a step's "d" for lens holds the keys the reader knows, none empty, all in range, whole objects of one level
    Json v15 = v14;
    v15["version"] = 15;
    v15["start"]["lens"] = lens_json_17();
    CHECK(!record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json({{"ca", false}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json::object(); record_from(y); }));   // lens_partial_d
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json({{"distortion", 201.0}}); record_from(y); }));   // out of range
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json({{"vignetting", -1.0}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json({{"profile", 1}}); record_from(y); }));   // a number is no switch
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = Json({{"nope", 1}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["lens"] = 3; record_from(y); }));
    CHECK(record_error([&] { Json y = v15; y["start"]["lens"].erase("ca"); record_from(y); }));   // the start's object is whole
}

// Version 16 (plan 21 task 1, P21-R2): the key "transform" (Lightroom's Transform). v16_transform_roundtrip: transform steps write and read back the same,
// "d" holding only the changed transform keys; v15_refuses_transform: "transform" in a version-15 or older record is a RecordError; v15_reads: a version-15
// record without it reads as no transform, byte for byte untouched by an open, the first save is version 16; transform_partial_d.
void test_v16_transform(const fs::path& dir) {
    CHECK(kRecordVersion == 24);
    PhotoRecord r;
    r.photo = photo(L"v16_transform.ARW");
    RenderSettings s;
    s.transform.vertical = -20;
    r.steps.push_back({"transform_vertical", s, false, {}});
    s.transform.guides = {{{0.1, 0.2}, {0.3, 0.9}}, {{0.7, 0.1}, {0.8, 0.8}}};
    r.steps.push_back({"transform_guides", s, false, {}});
    r.position = 2;
    const Json j = record_json(r);
    CHECK(j.at("version") == 24 && j.at("version") == kRecordVersion && j.at("start").at("transform") == transform_json(Transform{}));
    CHECK(j.at("steps").at(0).at("d") == Json({{"transform", {{"vertical", -20.0}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"transform", {{"guides", transform_json(s.transform).at("guides")}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[1].settings.transform == s.transform && back->steps[0].settings.transform.guides.empty() &&
          back->steps[0].settings.transform.vertical == -20);
    if (back) {   // undo and redo, bit for bit
        History h;
        h.restore(back->start, back->steps, back->position, back->folded);
        const auto one = h.undo();
        CHECK(one && one->transform.vertical == -20 && one->transform.guides.empty());
        const auto zero = h.undo();
        CHECK(zero && zero->transform == Transform{});
        CHECK(h.redo() && h.redo());
        CHECK(h.current() == s && render_settings_json(h.current()).dump() == render_settings_json(s).dump());
    }

    // a version-15 record (as written, no "transform") reads as no transform and an open writes nothing; the first save is version 16
    const PhotoRef p15 = photo(L"v16_v15.ARW");
    PhotoRecord o;
    o.photo = p15;
    o.start.sharpen.amount = 25;
    RenderSettings so = o.start;
    so.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    so.exposure_ev = 0.5;
    o.steps.push_back({"exposure_ev", so, false, {}});
    o.position = 1;
    o.rev = 3;
    Json v15 = record_json(o);
    v15["version"] = 15;
    strip_lens_18_record(v15);   // plan 20b: version 15 has the four lens keys
    v15["start"].erase("transform");   // the record as version 15 wrote it
    CHECK(!v15.at("steps").at(0).at("d").contains("transform"));
    const auto old = read_ok(v15);
    CHECK(old && old->start.transform == Transform{} && old->start.sharpen.amount == 25 && old->steps.size() == 1 &&
          old->steps[0].settings.transform == Transform{} && old->steps[0].settings.sharpen.amount == 25);
    fs::create_directories(dir);
    const fs::path f15 = file_of(dir, p15);
    const std::string t15 = v15.dump();
    write(f15, t15);
    {
        EditStore a(dir);
        const auto got = a.load(p15);
        CHECK(got && got->rev == 3 && got->start.transform == Transform{} && got->start.sharpen.amount == 25);
    }
    CHECK(bytes(f15) == t15);
    {
        EditStore a(dir);
        auto got = a.load(p15);
        CHECK(got.has_value());
        if (got) {
            RenderSettings next = got->steps.back().settings;
            next.transform.rotate = 2;
            got->steps.push_back({"transform_rotate", next, false, {}});
            got->position = 2;
            a.save(*got);
        }
        a.flush();
    }
    const Json written = Json::parse(bytes(f15));
    CHECK(written.at("version") == kRecordVersion && written.at("rev") == 4 && written.at("start").contains("transform") &&
          written.at("start").at("sharpen").at("amount") == 25.0 && written.at("steps").at(1).at("d").at("transform") == Json({{"rotate", 2.0}}));

    // v15_refuses_transform: "transform" in a version-15 (or older) record, in the start or a step's "d", even the default
    CHECK(record_error([&] { Json y = v15; y["start"]["transform"] = transform_json(Transform{}); record_from(y); }));
    CHECK(record_error([&] { Json y = v15; y["steps"][0]["d"]["transform"] = Json({{"rotate", 2.0}}); record_from(y); }));
    Json v14 = v15;
    v14["version"] = 14;
    v14["start"].erase("lens");
    CHECK(!record_error([&] { record_from(v14); }));
    CHECK(record_error([&] { Json y = v14; y["start"]["transform"] = transform_json(Transform{}); record_from(y); }));
    CHECK(record_error([&] { Json y = v6_record(photo(L"v16_v6.ARW")); y["start"]["transform"] = transform_json(Transform{}); record_from(y); }));
    CHECK(record_error([&] { Json y = v1_record(photo(L"v16_v1.ARW")); y["start"]["transform"] = transform_json(Transform{}); record_from(y); }));
    for (const bool in_start : {true, false}) {
        std::string what;
        try {
            Json y = v15;
            if (in_start) y["start"]["transform"] = transform_json(Transform{});
            else y["steps"][0]["d"]["transform"] = Json({{"rotate", 2.0}});
            record_from(y);
        } catch (const RecordError& e) {
            what = e.what();
        }
        CHECK(what.find("\"transform\" in a version-15 record") != std::string::npos);
    }
    // the same text as a version-16 record reads
    Json v16_transform = transform_json(Transform{});   // a version-16 record's transform has no "solved"
    v16_transform.erase("solved");
    CHECK(!record_error([&] { Json y = v15; y["version"] = 16; y["start"]["transform"] = v16_transform; record_from(y); }));
    CHECK(!record_error([&] { Json y = v15; y["version"] = 16; record_from(y); }));

    // transform_partial_d: a step's "d" for transform holds the keys the reader knows, none empty, all in range, whole objects of one level
    Json v16 = v15;
    v16["version"] = 16;
    v16["start"]["transform"] = v16_transform;
    CHECK(!record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json({{"rotate", 2.0}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json::object(); record_from(y); }));   // transform_partial_d
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json({{"rotate", 10.5}}); record_from(y); }));   // out of range
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json({{"constrain", 1}}); record_from(y); }));   // a number is no switch
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json({{"upright", "auto"}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = Json({{"nope", 1}}); record_from(y); }));
    CHECK(record_error([&] { Json y = v16; y["steps"][0]["d"]["transform"] = 3; record_from(y); }));
    CHECK(record_error([&] { Json y = v16; y["start"]["transform"].erase("aspect"); record_from(y); }));   // the start's object is whole
}

// Version 17 (plan 21b task 1, P21b-R8): "transform.solved" and the found upright values. v17_upright_roundtrip, v16_refuses_solved, v16_reads.
void test_v17_upright(const fs::path& dir) {
    (void)dir;
    CHECK(kRecordVersion == 24);
    const UprightSolve x{1.5, 0.1, -0.05, 0.2};
    PhotoRecord r;
    r.photo = photo(L"v17_upright.ARW");
    RenderSettings s;
    s.transform.upright = Upright::Vertical;
    s.transform.solved = x;
    r.steps.push_back({"transform_upright", s, false, {}});
    r.position = 1;
    const Json j = record_json(r);
    CHECK(j.at("version") == 24);
    CHECK(j.at("steps").at(0).at("d") == Json({{"transform", {{"upright", "vertical"}, {"solved", Json::array({1.5, 0.1, -0.05, 0.2})}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[0].settings.transform.upright == Upright::Vertical && back->steps[0].settings.transform.solved == x);

    // v16_refuses_solved: a version-16 record holding "solved" or a found upright, in the start or a step's "d"
    PhotoRecord base16;
    base16.photo = photo(L"v17_base16.ARW");
    RenderSettings e = base16.start;
    e.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    e.exposure_ev = 0.5;
    base16.steps.push_back({"exposure_ev", e, false, {}});
    base16.position = 1;
    Json v16 = record_json(base16);
    v16["version"] = 16;
    strip_lens_18_record(v16);
    v16["start"]["transform"].erase("solved");
    const auto what_of = [&](const Json& y) {
        std::string what;
        try {
            record_from(y);
        } catch (const RecordError& e) {
            what = e.what();
        }
        return what;
    };
    CHECK(what_of(v16).empty());
    {
        Json y = v16;
        y["start"]["transform"]["solved"] = Json::array({0, 0, 0, 0});
        CHECK(what_of(y).find("\"transform.solved\" in a version-16 record") != std::string::npos);
        y = v16;
        y["steps"][0]["d"]["transform"] = Json({{"solved", Json::array({1.5, 0.1, -0.05, 0.2})}});
        CHECK(what_of(y).find("\"transform.solved\" in a version-16 record") != std::string::npos);
        y = v16;
        y["steps"][0]["d"]["transform"] = Json({{"upright", "vertical"}});
        CHECK(what_of(y).find("\"transform.upright\" is \"vertical\" in a version-16 record") != std::string::npos);
        y = v16;
        y["start"]["transform"]["upright"] = "auto";
        CHECK(what_of(y).find("\"transform.upright\" is \"auto\" in a version-16 record") != std::string::npos);
        y = v16;
        y["version"] = 15;   // "transform" itself is refused as before
        CHECK(what_of(y).find("\"transform\" in a version-15 record") != std::string::npos);
    }

    // v16_reads: a version-16 record (Guided, two guides, no "solved") reads as that + solved {}; the first save is version 17
    PhotoRecord g;
    g.photo = photo(L"v17_v16.ARW");
    g.start.transform.upright = Upright::Guided;
    g.start.transform.guides = {{{0.1, 0.2}, {0.3, 0.9}}, {{0.7, 0.1}, {0.8, 0.8}}};
    Json old = record_json(g);
    old["version"] = 16;
    strip_lens_18_record(old);
    old["start"]["transform"].erase("solved");
    const auto read = read_ok(old);
    CHECK(read && read->start.transform == g.start.transform && read->start.transform.solved == UprightSolve{});
    CHECK(read && record_json(*read).at("version") == 24);
}

// Version 18 (plan 20b task 1, P20b-R3): the nine Manual and Defringe keys of "lens". v18_lens_roundtrip: steps of them write and read back the same, "d" holding
// only the changed keys; v17_refuses_manual: any of the nine in a version-17 or older record is a RecordError naming the key; v17_reads: a version-17 record
// with the four keys reads with the new values neutral, the first save is version 18.
void test_v18_lens(const fs::path& dir) {
    (void)dir;
    CHECK(kRecordVersion == 24);
    PhotoRecord r;
    r.photo = photo(L"v18_lens.ARW");
    RenderSettings s;
    s.lens.manual_distortion = -30;
    r.steps.push_back({"lens_manual_distortion", s, false, {}});
    s.lens.defringe.purple = 8;
    r.steps.push_back({"lens_defringe_purple", s, false, {}});
    s.lens.defringe.purple_lo = 20;
    s.lens.manual_vignetting = 40;
    r.steps.push_back({"lens_defringe_purple_lo", s, false, {}});
    r.position = 3;
    const Json j = record_json(r);
    CHECK(j.at("version") == 24 && j.at("version") == kRecordVersion && j.at("start").at("lens") == lens_json(LensCorrection{}) && j.at("start").at("lens").size() == 13);
    CHECK(j.at("steps").at(0).at("d") == Json({{"lens", {{"manual_distortion", -30.0}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"lens", {{"defringe_purple", 8.0}}}}));
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r) && back->steps[0].settings.lens.manual_distortion == -30 && back->steps[0].settings.lens.defringe.purple == 0 &&
          back->steps[1].settings.lens.defringe.purple == 8 && back->steps[2].settings.lens == s.lens);

    // v17_refuses_manual: one of the nine in a version-17 record's start or a step's "d", even the neutral value, names the key and the version
    PhotoRecord base;
    base.photo = photo(L"v18_base17.ARW");
    RenderSettings e = base.start;
    e.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    e.exposure_ev = 0.5;
    base.steps.push_back({"exposure_ev", e, false, {}});
    base.position = 1;
    Json v17 = record_json(base);
    v17["version"] = 17;
    strip_lens_18_record(v17);
    const auto what_of = [&](const Json& y) {
        std::string what;
        try {
            record_from(y);
        } catch (const RecordError& x) {
            what = x.what();
        }
        return what;
    };
    CHECK(what_of(v17).empty());
    for (const char* k : kLensKeys18) {
        Json y = v17;
        y["start"]["lens"][k] = 0;
        CHECK(what_of(y).find(std::string("\"lens.") + k + "\" in a version-17 record") != std::string::npos);
        y = v17;
        y["steps"][0]["d"]["lens"] = Json({{k, 0}});
        CHECK(what_of(y).find(std::string("step 1: \"lens.") + k + "\" in a version-17 record") != std::string::npos);
    }
    {
        Json y = v17;
        y["start"]["lens"]["manual_distortion"] = 20.0;
        CHECK(what_of(y).find("start: \"lens.manual_distortion\" in a version-17 record") != std::string::npos);
        y = v17;
        y["version"] = 16;
        y["start"]["transform"].erase("solved");   // a version-16 record has none
        CHECK(what_of(y).empty());
        y["start"]["lens"]["defringe_purple_lo"] = 30;
        CHECK(what_of(y).find("\"lens.defringe_purple_lo\" in a version-16 record") != std::string::npos);
        y = v17;
        y["version"] = 15;
        y["start"].erase("transform");   // a version-15 record has none
        y["start"]["lens"]["manual_midpoint"] = 50;
        CHECK(what_of(y).find("\"lens.manual_midpoint\" in a version-15 record") != std::string::npos);
        y = v17;
        y["version"] = 18;   // the same text as a version-18 record reads
        y["start"]["lens"]["manual_distortion"] = 20.0;
        CHECK(what_of(y).empty());
    }

    // v17_reads: a version-17 record with the four keys reads, the new values neutral, and the first save is version 18
    base.start.lens.distortion = 80;
    base.steps[0].settings.lens.distortion = 80;
    Json old = record_json(base);
    old["version"] = 17;
    strip_lens_18_record(old);
    CHECK(old.at("start").at("lens").size() == 4);
    const auto read = read_ok(old);
    CHECK(read && read->start.lens.distortion == 80 && read->start.lens.manual_distortion == 0 && read->start.lens.manual_vignetting == 0 &&
          read->start.lens.manual_midpoint == 50 && read->start.lens.defringe == Defringe{} && !read->start.lens.manual_acts());
    CHECK(read && read->steps.size() == 1 && read->steps[0].settings.lens == read->start.lens);
    CHECK(read && record_json(*read).at("version") == 24 && record_json(*read).at("start").at("lens").size() == 13);
}

// ---- Plan 24 task 3 (P24-R7, B2, B3): record version 19, "masks".

// A stroke of n points across the picture at height y (seed moves the points), radius r.
StrokeRef stroke_of(int n, double y, int seed = 0, double r = 0.03) {
    Stroke s;
    s.r = r;
    for (int i = 0; i < n; ++i)
        s.pts.push_back(pack_point({0.05 + 0.9 * i / std::max(1, n - 1), y + 0.02 * std::sin(0.37 * i + seed)}));
    return StrokeRef(std::move(s));
}
// A mask of one brush part (ids id and part_id) holding `strokes`.
Mask brush_mask(int id, int part_id, std::vector<StrokeRef> strokes = {}) {
    Mask m;
    m.id = id;
    MaskPart p;
    p.id = part_id;
    p.strokes = std::move(strokes);
    m.parts = {p};
    return m;
}
// The 8 x 16 tree: every mask its own name, amount and adjustments, 16 parts of the three kinds (brush parts with two strokes, one an eraser).
std::vector<Mask> full_tree() {
    std::vector<Mask> v;
    for (int i = 0; i < kMaxMasks; ++i) {
        Mask m;
        m.id = 1 + i;
        m.name = i % 2 ? "" : "Mask " + std::to_string(i);
        m.show = i != 3;
        m.amount = 100 - 7.5 * i;
        m.edit.contrast = i - 4;
        m.edit.hsl[size_t(i)].hue = 10 + i;
        m.tone_curve.rgb.points = {{0, 0.05 * i}, {0.5, 0.5}, {1, 1}};
        for (int k = 0; k < kMaxParts; ++k) {
            MaskPart p;
            p.id = 100 * (i + 1) + k;
            p.kind = PartKind(k % 3);
            p.join = Join(k % 3 == 0 ? 0 : (k + i) % 3);
            p.invert = k % 5 == 1;
            p.a = {0.1 * (k % 10), 0.2};
            p.b = {0.9, 0.05 * k};
            p.centre = {0.5, 0.03 * k};
            p.rx = 0.1 + 0.01 * k;
            p.ry = 0.2;
            p.angle = 5.0 * k - 40;
            p.feather = 0.05 * k;
            if (p.kind == PartKind::brush) {
                Stroke e = *stroke_of(12, 0.4, k + i);
                e.erase = true;
                e.density = 50 + k;
                p.strokes = {stroke_of(30, 0.3, k * 7 + i), StrokeRef(std::move(e))};
            }
            m.parts.push_back(std::move(p));
        }
        v.push_back(std::move(m));
    }
    return v;
}
std::string what_of(const Json& j) {   // record_from's RecordError text; "" when it reads
    try {
        record_from(j);
    } catch (const RecordError& x) {
        return x.what();
    } catch (const std::exception& x) {
        std::cerr << "not a RecordError: " << x.what() << std::endl;
        return "not a RecordError";
    }
    return "";
}
std::set<std::string> keys_of(const Json& o) {
    std::set<std::string> k;
    if (o.is_object())
        for (const auto& [key, v] : o.items()) k.insert(key);
    return k;
}

// v19_write, first_stroke_record, stroke_append, changed_only, shares_on_read
void test_v19_masks() {
    CHECK(kRecordVersion == 24);
    // first_stroke_record: the step before has no "masks" key (B2); the first stroke makes the mask, one step
    PhotoRecord r;
    r.photo = photo(L"v19_masks.ARW");
    RenderSettings s;
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 0.25;
    r.steps.push_back({"exposure_ev", s, false, {}});
    s.masks = {brush_mask(1, 2, {stroke_of(40, 0.3)})};
    r.steps.push_back({"mask_brush", s, false, {}});
    // stroke_append: one more stroke on the same part, the earlier one shared
    s.masks[0].parts[0].strokes.push_back(stroke_of(40, 0.6, 1));
    r.steps.push_back({"mask_brush", s, false, {}});
    s.masks[0].parts[0].strokes.push_back(stroke_of(25, 0.8, 2));
    r.steps.push_back({"mask_erase", s, false, {}});
    r.position = 4;
    Json j;
    try {
        j = record_json(r);
    } catch (const std::exception& x) {
        std::cerr << "record_json threw: " << x.what() << std::endl;
    }
    CHECK(j.is_object() && j.value("version", 0) == 24 && !j.at("start").contains("masks"));
    CHECK(j.at("steps").size() == 4 && !j.at("steps").at(0).at("d").contains("masks"));
    const Json& first = j.at("steps").at(1).at("d");
    CHECK(keys_of(first) == std::set<std::string>{"masks"});
    CHECK(first.at("masks").at("order") == Json::array({1}) && keys_of(first.at("masks").at("m")) == std::set<std::string>{"1"});
    const Json& fm = first.at("masks").at("m").at("1");   // a new mask against Mask{}: its parts alone
    CHECK(keys_of(fm) == std::set<std::string>{"parts"} && fm.at("parts").at("order") == Json::array({2}));
    const Json all_strokes = masks_json(s.masks).at(0).at("parts").at(0).at("strokes");   // the three strokes, whole
    CHECK(all_strokes.size() == 3 && keys_of(fm.at("parts").at("p").at("2")) == std::set<std::string>{"strokes"} &&
          fm.at("parts").at("p").at("2").at("strokes") == Json({{"add", Json::array({all_strokes.at(0)})}}));
    const Json& second = j.at("steps").at(2).at("d");
    CHECK(keys_of(second) == std::set<std::string>{"masks"} &&
          second.at("masks").at("m").at("1").at("parts").at("p").at("2").at("strokes") == Json({{"add", Json::array({all_strokes.at(1)})}}));
    // v19_write: it reads back the same, through the file's text too
    for (const Json& in : {j, Json::parse(j.dump())}) {
        const auto back = read_ok(in);
        CHECK(back && same(*back, r));
        // shares_on_read: the strokes of step n are step n + 1's earlier strokes, the same objects
        if (back && back->steps.size() == 4 && back->steps[3].settings.masks.size() == 1) {
            const auto& s1 = back->steps[1].settings.masks.at(0).parts.at(0).strokes;
            const auto& s2 = back->steps[2].settings.masks.at(0).parts.at(0).strokes;
            const auto& s3 = back->steps[3].settings.masks.at(0).parts.at(0).strokes;
            CHECK(s1.size() == 1 && s2.size() == 2 && s3.size() == 3 && s1[0].get() == s2[0].get() && s2[0].get() == s3[0].get() &&
                  s2[1].get() == s3[1].get());
        }
    }
    // a start with masks: written whole, and the first step's strokes are the start's objects
    PhotoRecord st;
    st.photo = photo(L"v19_start.ARW");
    st.start.masks = {brush_mask(4, 5, {stroke_of(10, 0.5)})};
    RenderSettings t = st.start;
    t.masks[0].amount = 40;
    st.steps.push_back({"mask_edit_amount#4", t, false, {}});
    st.position = 1;
    const Json sj = record_json(st);
    CHECK(sj.at("start").at("masks") == masks_json(st.start.masks));
    CHECK(sj.at("steps").at(0).at("d") == Json({{"masks", {{"order", Json::array({4})}, {"m", {{"4", {{"amount", 40.0}}}}}}}}));
    const auto sb = read_ok(Json::parse(sj.dump()));
    CHECK(sb && same(*sb, st));
    CHECK(sb && sb->steps.size() == 1 && sb->steps[0].settings.masks.size() == 1 &&
          sb->steps[0].settings.masks[0].parts[0].strokes[0].get() == sb->start.masks[0].parts[0].strokes[0].get());

    // changed_only: a stroke on one mask of eight: "m" holds that mask, inside it "parts" with that part and {"add"}
    PhotoRecord e;
    e.photo = photo(L"v19_eight.ARW");
    for (int i = 0; i < kMaxMasks; ++i) e.start.masks.push_back(brush_mask(10 + i, 20 + i, {stroke_of(50, 0.1 * (i + 1), i)}));
    for (Mask& m : e.start.masks) m.edit.contrast = m.id;   // the other keys away from the default too
    RenderSettings u = e.start;
    u.masks[5].parts[0].strokes.push_back(stroke_of(60, 0.5, 9));
    e.steps.push_back({"mask_brush", u, false, {}});
    e.position = 1;
    const Json ej = record_json(e);
    const Json& ed = ej.at("steps").at(0).at("d");
    CHECK(keys_of(ed) == std::set<std::string>{"masks"} && ed.at("masks").at("order") == Json::array({10, 11, 12, 13, 14, 15, 16, 17}));
    CHECK(keys_of(ed.at("masks").at("m")) == std::set<std::string>{"15"});
    const Json& e15 = ed.at("masks").at("m").at("15");
    CHECK(keys_of(e15) == std::set<std::string>{"parts"} && e15.at("parts").at("order") == Json::array({25}) &&
          keys_of(e15.at("parts").at("p")) == std::set<std::string>{"25"} &&
          keys_of(e15.at("parts").at("p").at("25")) == std::set<std::string>{"strokes"} &&
          keys_of(e15.at("parts").at("p").at("25").at("strokes")) == std::set<std::string>{"add"} &&
          e15.at("parts").at("p").at("25").at("strokes").at("add").size() == 1);
    const auto eb = read_ok(Json::parse(ej.dump()));
    CHECK(eb && same(*eb, e) && eb->steps[0].settings == u);
    CHECK(eb && eb->steps[0].settings.masks.size() == 8 &&
          eb->steps[0].settings.masks[2].parts[0].strokes[0].get() == eb->start.masks[2].parts[0].strokes[0].get() &&
          eb->steps[0].settings.masks[5].parts[0].strokes[0].get() == eb->start.masks[5].parts[0].strokes[0].get());

    // the other shapes of a step: a reorder, a deleted mask, a new part, a gradient moved, strokes not a prefix (an undone stroke redone
    // differently: the whole list), each read back ==
    PhotoRecord o;
    o.photo = photo(L"v19_shapes.ARW");
    o.start.masks = {brush_mask(1, 11, {stroke_of(5, 0.2)}), brush_mask(2, 21, {stroke_of(5, 0.3)}), brush_mask(3, 31)};
    RenderSettings v = o.start;
    std::swap(v.masks[0], v.masks[2]);
    o.steps.push_back({"mask_move", v, false, {}});
    v.masks.erase(v.masks.begin() + 1);
    o.steps.push_back({"mask_delete", v, false, {}});
    MaskPart rad;
    rad.id = 32;
    rad.kind = PartKind::radial;
    rad.centre = {0.25, 0.75};
    v.masks[0].parts.push_back(rad);
    o.steps.push_back({"mask_radial", v, false, {}});
    v.masks[0].parts[1].angle = 12.5;
    v.masks[0].parts[1].join = Join::subtract;
    o.steps.push_back({"mask_move", v, false, {}});
    v.masks[1].parts[0].strokes = {stroke_of(7, 0.9, 3)};
    o.steps.push_back({"mask_brush", v, false, {}});
    v.masks[1].name = "renamed";
    v.masks[1].show = false;
    v.masks[1].tone_curve.luma.parametric.darks = -20;
    o.steps.push_back({"mask_rename", v, false, {}});
    o.position = o.steps.size();
    const Json oj = record_json(o);
    CHECK(oj.at("steps").at(0).at("d") == Json({{"masks", {{"order", {3, 2, 1}}, {"m", Json::object()}}}}));
    CHECK(oj.at("steps").at(1).at("d") == Json({{"masks", {{"order", {3, 1}}, {"m", Json::object()}}}}));
    CHECK(oj.at("steps").at(2).at("d").at("masks").at("m").at("3").at("parts") ==
          Json({{"order", {31, 32}}, {"p", {{"32", {{"kind", "radial"}, {"centre", {0.25, 0.75}}}}}}}));
    CHECK(oj.at("steps").at(3).at("d").at("masks").at("m").at("3").at("parts").at("p") == Json({{"32", {{"angle", 12.5}, {"join", "subtract"}}}}));
    CHECK(oj.at("steps").at(4).at("d").at("masks").at("m").at("1").at("parts").at("p").at("11").at("strokes").is_array());
    CHECK(keys_of(oj.at("steps").at(5).at("d").at("masks").at("m").at("1")) == std::set<std::string>{"name", "show", "tone_curve"});
    const auto ob = read_ok(Json::parse(oj.dump()));
    CHECK(ob && same(*ob, o));
    CHECK(ob && ob->steps[0].settings.masks[2].parts[0].strokes[0].get() == ob->start.masks[0].parts[0].strokes[0].get() &&
          ob->steps[1].settings.masks[1].parts[0].strokes[0].get() == ob->start.masks[0].parts[0].strokes[0].get());
}

// masks_in_v18, v18_reads
void test_v19_versions() {
    PhotoRecord r;
    r.photo = photo(L"v19_versions.ARW");
    RenderSettings s;
    s.masks = {brush_mask(1, 2, {stroke_of(8, 0.5)})};
    r.steps.push_back({"mask_brush", s, false, {}});
    r.position = 1;
    Json j = record_json(r);
    CHECK(what_of(j).empty());
    j["version"] = 18;
    CHECK(what_of(j).find("step 1: \"masks\" in a version-18 record") != std::string::npos);
    Json k = record_json(r);
    k["version"] = 18;
    k["steps"] = Json::array();
    k["position"] = 0;
    k["start"]["masks"] = masks_json(s.masks);
    CHECK(what_of(k).find("start: \"masks\" in a version-18 record") != std::string::npos);
    // a version-18 record with no masks reads as it is, and is written as the current version (21 since plan 25c)
    PhotoRecord old = record(photo(L"v19_old.ARW"), 3);
    old.start.auto_exposure = true;   // plan 25c (P25c-R12): an older record's exposure 0 reads as automatic, so the start is that already
    Json o = record_json(old);
    o["version"] = 18;
    const auto back = read_ok(o);
    CHECK(back && same(*back, old) && back->steps[2].settings.masks.empty());
    CHECK(back && record_json(*back).at("version") == 24 && record_json(*back).dump() == record_json(old).dump());
}

// A step's "masks" in a shape masks_step_json never writes: RecordError
void test_v19_bad_d() {
    PhotoRecord r;
    r.photo = photo(L"v19_bad_d.ARW");
    RenderSettings s;
    s.masks = {brush_mask(1, 2, {stroke_of(8, 0.5)})};
    r.steps.push_back({"mask_brush", s, false, {}});
    r.position = 1;
    const Json base = record_json(r);
    CHECK(record_error([&] { record_from(base); }) == false && what_of(base).empty());
    const auto bad = [&](const Json& masks) {
        return record_error([&] {
            Json x = base;
            x["steps"][0]["d"]["masks"] = masks;
            record_from(x);
        });
    };
    const auto bad_part = [&](const Json& parts) {
        return record_error([&] {
            Json x = base;
            x["steps"][0]["d"]["masks"]["m"]["1"]["parts"] = parts;
            record_from(x);
        });
    };
    const auto bad_strokes = [&](const Json& strokes) {
        return record_error([&] {
            Json x = base;
            x["steps"][0]["d"]["masks"]["m"]["1"]["parts"]["p"]["2"]["strokes"] = strokes;
            record_from(x);
        });
    };
    CHECK(bad(3));
    CHECK(bad(nullptr));
    CHECK(bad("x"));
    CHECK(bad({{"order", {1}}}));
    CHECK(bad({{"order", {1}}, {"m", Json::object()}, {"x", 1}}));
    CHECK(bad({{"order", {1}}, {"m", {{"2", {{"amount", 5.0}}}}}}));
    CHECK(bad({{"order", {1}}, {"m", {{"1", 5}}}}));
    CHECK(bad({{"order", {1}}, {"m", {{"1", {{"id", 1}}}}}}));
    CHECK(bad({{"order", {"1"}}, {"m", Json::object()}}));
    CHECK(bad({{"order", {1, 1}}, {"m", Json::object()}}));
    CHECK(bad_part({{"order", {2}}, {"p", {{"2", {{"strokes", {{"add", 5}}}}}}}}));
    CHECK(bad_strokes({{"add", Json::array()}, {"x", 1}}));
    CHECK(bad_strokes(
        {{"add", {{{"r", 0.1}, {"feather", 50}, {"flow", 100}, {"density", 100}, {"erase", false}, {"pts", "AQAC"}}}}}));   // not a whole point
    // empty shapes masks_step_json never writes (an emptied list is [])
    CHECK(bad({{"order", {1}}, {"m", {{"1", Json::object()}}}}));
    CHECK(bad_part({{"order", {2}}, {"p", {{"2", Json::object()}}}}));
    CHECK(bad_strokes({{"add", Json::array()}}));
    CHECK(bad({{"order", Json::array()}, {"m", Json::object()}}));
}

// delete_last_reopen: the step that deletes the last mask writes "masks": [] and the reopened record's step has none
void test_v19_delete_last(const fs::path& dir) {
    PhotoRecord r;
    r.photo = photo(L"v19_delete.ARW");
    RenderSettings s;
    s.masks = {brush_mask(1, 2, {stroke_of(20, 0.5)})};
    r.steps.push_back({"mask_brush", s, false, {}});
    s.masks.clear();
    r.steps.push_back({"mask_delete", s, false, {}});
    s.auto_exposure = false;   // plan 25c (P25c-R2): an exposure set is set by hand
    s.exposure_ev = 1;
    r.steps.push_back({"exposure_ev", s, false, {}});
    r.position = 3;
    const Json j = record_json(r);
    CHECK(j.at("steps").at(1).at("d") == Json({{"masks", Json::array()}}));
    CHECK(!j.at("steps").at(2).at("d").contains("masks"));
    {
        EditStore a(dir);
        a.save(r);
        a.flush();
    }
    EditStore b(dir);
    std::optional<PhotoRecord> got;
    try {
        got = b.load(r.photo);
    } catch (const std::exception& x) {
        std::cerr << "load threw: " << x.what() << std::endl;
    }
    CHECK(got && same(*got, r));
    CHECK(got && got->steps.size() == 3 && got->steps[0].settings.masks.size() == 1 && got->steps[1].settings.masks.empty() &&
          got->steps[2].settings.masks.empty());
}

// full_tree_roundtrip (8 x 16, as the start and as steps) and limits_record (9 masks or 17 parts: RecordError)
void test_v19_full_tree() {
    PhotoRecord r;
    r.photo = photo(L"v19_tree.ARW");
    r.start.masks = full_tree();
    RenderSettings s = r.start;
    s.masks[7].parts[15].rx = 0.33;
    s.masks[0].parts[0].strokes.push_back(stroke_of(9, 0.7));
    r.steps.push_back({"mask_move", s, false, {}});
    s.masks.erase(s.masks.begin() + 4);
    r.steps.push_back({"mask_delete", s, false, {}});
    RenderSettings fresh;
    fresh.masks = full_tree();   // equal content, new objects
    r.steps.push_back({"paste", fresh, false, {}});
    r.position = 3;
    const Json j = record_json(r);
    CHECK(j.at("start").at("masks").size() == 8 && j.at("start").at("masks").at(7).at("parts").size() == 16);
    CHECK(j.at("steps").at(0).at("d").at("masks").at("m").size() == 2);
    const auto back = read_ok(Json::parse(j.dump()));
    CHECK(back && same(*back, r));
    CHECK(back && back->steps[0].settings.masks[7].parts[0].strokes[0].get() == back->start.masks[7].parts[0].strokes[0].get());

    // limits_record
    const auto limited = [&](const std::vector<Mask>& masks, bool in_start) {
        PhotoRecord x;
        x.photo = photo(L"v19_limits.ARW");
        if (in_start) {
            x.start.masks = masks;
        } else {
            RenderSettings y;
            y.masks = masks;
            x.steps.push_back({"mask_brush", y, false, {}});
            x.position = 1;
        }
        return what_of(Json::parse(record_json(x).dump()));
    };
    std::vector<Mask> nine = full_tree();
    nine.push_back(brush_mask(99, 999));
    std::vector<Mask> parts17 = full_tree();
    parts17[2].parts.push_back(brush_mask(98, 998).parts[0]);
    for (const bool in_start : {true, false}) {
        CHECK(limited(full_tree(), in_start).empty());
        const std::string a = limited(nine, in_start), b = limited(parts17, in_start);
        CHECK(a.find("more than 8") != std::string::npos);
        CHECK(b.find("more than 16 parts") != std::string::npos);
    }
}

// record_size (G4): 200 strokes of 200 points, one step each (the first makes the mask): the file <= 400 kB, every stroke step's "d" <= 1.5 kB
void test_v19_size(const fs::path& dir) {
    PhotoRecord r;
    r.photo = photo(L"v19_size.ARW");
    RenderSettings s;
    for (int i = 0; i < 200; ++i) {
        if (s.masks.empty()) s.masks = {brush_mask(1, 2)};
        s.masks[0].parts[0].strokes.push_back(stroke_of(200, 0.1 + 0.004 * i, i, 0.02 + 0.0005 * i));
        r.steps.push_back({"mask_brush", s, false, {}});
    }
    r.position = r.steps.size();
    const Json j = record_json(r);
    size_t max_d = 0;
    for (const Json& st : j.at("steps")) max_d = std::max(max_d, st.at("d").dump().size());
    {
        EditStore a(dir);
        a.save(r);
        a.flush();
    }
    const auto size = fs::file_size(file_of(dir, r.photo));
    EditStore b(dir);
    const auto got = b.load(r.photo);
    CHECK(got && same(*got, r));
    std::set<const Stroke*> objects;   // G3 on the reopened record: one object per stroke
    if (got)
        for (const auto& st : got->steps)
            for (const StrokeRef& x : st.settings.masks.at(0).parts.at(0).strokes) objects.insert(x.get());
    CHECK(objects.size() == 200);
    std::printf("record_size: strokes=200 points=200 bytes=%llu max_d_bytes=%zu first_d_bytes=%zu\n", (unsigned long long)size, max_d,
                j.at("steps").at(0).at("d").dump().size());
    CHECK(size <= 400'000);
    CHECK(max_d <= 1'500);
}

// ---- Plan 25b task 2 (P25b-R11): record version 20, a mask's "moire" (written only when not 0; a step's "d" holds it when it changed).

uint64_t fnv1a(const std::string& t) {
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : t) h = (h ^ c) * 1099511628211ull;
    return h;
}

// v20_write, moire_zero_bytes, moire_step, v19_reads, moire_in_v19
void test_v20_moire() {
    // v20_write: moire 25 in the start, 40 in a step: version 20, the start's mask holds "moire", the step's "d" only it; read back the same
    PhotoRecord r;
    r.photo = photo(L"v20_write.ARW");
    r.start.masks = {brush_mask(1, 2, {stroke_of(10, 0.4)})};
    r.start.masks[0].moire = 25;
    RenderSettings s = r.start;
    s.masks[0].moire = 40;
    r.steps.push_back({"mask_edit_moire#1", s, false, {}});
    r.position = 1;
    const Json j = record_json(r);
    std::printf("v20_write: version %s, start moire %s, step d %s\n", j.at("version").dump().c_str(),
                j.at("start").at("masks").at(0).value("moire", Json("none")).dump().c_str(), j.at("steps").at(0).at("d").dump().c_str());
    CHECK(j.at("version") == 24 && j.at("start").at("masks").at(0).at("moire") == 25.0);
    CHECK(j.at("steps").at(0).at("d") == Json({{"masks", {{"order", Json::array({1})}, {"m", {{"1", {{"moire", 40.0}}}}}}}}));
    for (const Json& in : {j, Json::parse(j.dump())}) {
        const auto back = read_ok(in);
        CHECK(back && same(*back, r) && back->start.masks[0].moire == 25 && back->steps[0].settings.masks[0].moire == 40);
    }

    // moire_zero_bytes (Review Focus 4): masks of moire 0 put no "moire" in render_settings_json nor in the record's bytes, and masks_json is
    // the bytes of before plan 25b: the 8 x 16 tree (every mask key away from its default, all part kinds), measured before this task at
    // 56282 bytes, FNV-1a 0xdad3fb381ed196fc
    const std::vector<Mask> tree = full_tree();
    const std::string tj = masks_json(tree).dump();
    RenderSettings zs;
    zs.masks = tree;
    PhotoRecord z;
    z.photo = photo(L"v20_zero.ARW");
    z.start.masks = tree;
    RenderSettings zz = z.start;
    zz.masks[3].amount = 10;
    z.steps.push_back({"mask_edit_amount#4", zz, false, {}});
    z.position = 1;
    const std::string zr = record_json(z).dump(), zsj = render_settings_json(zs).dump();
    std::printf("moire_zero_bytes: masks_json %zu bytes, FNV-1a 0x%016llx (before: 56282, 0xdad3fb381ed196fc); \"moire\" in settings %d, in record %d\n",
                tj.size(), (unsigned long long)fnv1a(tj), int(zsj.find("moire") != std::string::npos), int(zr.find("moire") != std::string::npos));
    CHECK(tj.size() == 56282 && fnv1a(tj) == 0xdad3fb381ed196fcull);
    CHECK(zsj.find("moire") == std::string::npos && zr.find("moire") == std::string::npos);

    // moire_step: one mask of eight 0 -> 40 -> 0: each "d" holds that mask's {"moire": ...} alone; read back ==
    PhotoRecord e;
    e.photo = photo(L"v20_step.ARW");
    for (int i = 0; i < kMaxMasks; ++i) e.start.masks.push_back(brush_mask(10 + i, 20 + i, {stroke_of(20, 0.1 * (i + 1), i)}));
    RenderSettings u = e.start;
    u.masks[5].moire = 40;
    e.steps.push_back({"mask_edit_moire#15", u, false, {}});
    u.masks[5].moire = 0;
    e.steps.push_back({"mask_edit_moire#15", u, false, {}});
    e.position = 2;
    const Json ej = record_json(e);
    const Json order = Json::array({10, 11, 12, 13, 14, 15, 16, 17});
    std::printf("moire_step: d1 %s, d2 %s\n", ej.at("steps").at(0).at("d").dump().c_str(), ej.at("steps").at(1).at("d").dump().c_str());
    CHECK(ej.at("steps").at(0).at("d") == Json({{"masks", {{"order", order}, {"m", {{"15", {{"moire", 40.0}}}}}}}}));
    CHECK(ej.at("steps").at(1).at("d") == Json({{"masks", {{"order", order}, {"m", {{"15", {{"moire", 0.0}}}}}}}}));
    const auto eb = read_ok(Json::parse(ej.dump()));
    CHECK(eb && same(*eb, e) && eb->steps[0].settings.masks[5].moire == 40 && eb->steps[1].settings == e.start);

    // v19_reads: a version-19 record with masks and no "moire" reads as it is (moire 0) and is written as version 20, the same bytes otherwise
    Json o = record_json(z);
    o["version"] = 19;
    const auto ob = read_ok(o);
    CHECK(ob && same(*ob, z) && ob->start.masks.size() == 8 && ob->start.masks[0].moire == 0 && ob->steps[0].settings.masks[7].moire == 0);
    CHECK(ob && record_json(*ob).at("version") == 24 && record_json(*ob).dump() == zr);

    // moire_in_v19: "moire" in a version-19 record: in the start, in the first or a later step's "d" (a step's changed keys or a whole list)
    Json a = j;   // moire in the start and in step 1
    a["version"] = 19;
    const std::string ea = what_of(a);
    PhotoRecord later;   // moire only in step 2's "d"
    later.photo = photo(L"v20_later.ARW");
    later.start.masks = {brush_mask(1, 2, {stroke_of(10, 0.4)})};
    later.start.auto_exposure = false;   // plan 25c: set by hand (the exposure step below)
    RenderSettings l = later.start;
    l.exposure_ev = 0.5;
    later.steps.push_back({"exposure_ev", l, false, {}});
    l.masks[0].moire = 10;
    later.steps.push_back({"mask_edit_moire#1", l, false, {}});
    later.position = 2;
    Json b = record_json(later);
    b["version"] = 19;
    const std::string eb2 = what_of(b);
    Json c = record_json(later);   // a whole list in a step's "d" holding "moire"
    c["version"] = 19;
    c["steps"][1]["d"]["masks"] = masks_json(l.masks);
    const std::string ec = what_of(c);
    Json d = record_json(later);   // the same whole list in a version-20 record reads
    d["steps"][1]["d"]["masks"] = masks_json(l.masks);
    std::printf("moire_in_v19: start: %s | step 2: %s | step 2 list: %s | version 20 list: \"%s\"\n", ea.c_str(), eb2.c_str(), ec.c_str(),
                what_of(d).c_str());
    CHECK(ea.find("start: ") != std::string::npos && ea.find("\"moire\" in a version-19 record") != std::string::npos);
    CHECK(eb2.find("step 2: ") != std::string::npos && eb2.find("\"moire\" in a version-19 record") != std::string::npos);
    CHECK(ec.find("step 2: ") != std::string::npos && ec.find("\"moire\" in a version-19 record") != std::string::npos);
    CHECK(what_of(d).empty());
    Json v18 = record_json(later);   // older versions too
    v18["version"] = 18;
    CHECK(!what_of(v18).empty());
}

// ---- Plan 25c task 1 (P25c-R2, R12): record version 21, "auto_exposure" is the photo's own auto state (automatic: exposure_ev 0, the metered
// value in ae_ev; set by hand: ae_ev 0); a version-20 or older record is moved item by item.

// The gain an item shows under the switch `on` (P25c-R2): the metered value only on an automatic photo with the switch on.
double gain_of(const RenderSettings& s, bool on) { return (on && s.auto_exposure ? s.ae_ev : 0) + s.exposure_ev; }

RenderSettings exposure_item(double x, bool fact, double a) {
    RenderSettings s;
    s.exposure_ev = x;
    s.auto_exposure = fact;
    s.ae_ev = a;
    return s;
}

// v21_write, v20_migrates, v20_rewritten, v21_invariants
void test_v21_auto() {
    std::printf("v21_write\n");
    PhotoRecord w;
    w.photo = photo(L"v21_write.ARW");
    w.start = exposure_item(0, true, 0.9);
    w.steps.push_back({"exposure_ev", exposure_item(0.5, false, 0), false, {}});
    w.steps.push_back({"exposure_reset", exposure_item(0, true, 1.1), false, {}});
    w.position = 2;
    const Json wj = record_json(w);
    CHECK(wj.at("version") == 24 && kRecordVersion == 24);
    for (const Json& in : {wj, Json::parse(wj.dump())}) {
        const auto back = read_ok(in);
        CHECK(back && same(*back, w));
    }

    std::printf("v20_migrates\n");   // Review Focus 5: five items E1..E5 of one version-20 record
    PhotoRecord o;
    o.photo = photo(L"v20_migrates.ARW");
    o.start = exposure_item(0, true, 1.25);                                 // E1
    o.steps.push_back({"film", exposure_item(0, false, 0), false, {}});    // E2
    o.steps.push_back({"exposure_ev", exposure_item(0.5, true, 1.25), true, {}});   // E3
    o.steps.push_back({"film", exposure_item(0.5, false, 1.25), false, {}});        // E4
    o.steps.push_back({"exposure_ev", exposure_item(19, true, 3), false, {}});      // E5
    o.position = 3;
    Json oj = record_json(o);
    oj["version"] = 20;
    const auto m = read_ok(oj);
    CHECK(m.has_value());
    if (!m) return;
    const auto item = [&](size_t i) -> const RenderSettings& { return i == 0 ? m->start : m->steps[i - 1].settings; };
    for (size_t i = 0; i < 5; ++i)
        std::printf("  E%zu: auto %d, exposure_ev %.4g, ae_ev %.4g, gain on %.4g off %.4g\n", i + 1, int(item(i).auto_exposure),
                    item(i).exposure_ev, item(i).ae_ev, gain_of(item(i), true), gain_of(item(i), false));
    CHECK(item(0) == exposure_item(0, true, 1.25) && gain_of(item(0), true) == 1.25 && gain_of(item(0), false) == 0);
    CHECK(item(1) == exposure_item(0, true, 0));
    CHECK(item(2) == exposure_item(1.75, false, 0) && gain_of(item(2), true) == 1.75 && gain_of(item(2), false) == 1.75);
    CHECK(item(3) == exposure_item(0.5, false, 0) && gain_of(item(3), true) == 0.5 && gain_of(item(3), false) == 0.5);
    CHECK(item(4) == exposure_item(20, false, 0));
    CHECK(m->steps.size() == 4 && m->position == 3 && m->steps[0].control == "film" && m->steps[1].control == "exposure_ev" &&
          m->steps[1].nudge && m->steps[2].control == "film" && m->steps[3].control == "exposure_ev");
    // a step's "d" goes onto the start as read, not as moved: start E3, then a step that only turns the old switch off is E4
    PhotoRecord c;
    c.photo = photo(L"v20_chain.ARW");
    c.start = exposure_item(0.5, true, 1.25);
    c.steps.push_back({"film", exposure_item(0.5, false, 1.25), false, {}});
    c.position = 1;
    Json cj = record_json(c);
    cj["version"] = 20;
    const auto cm = read_ok(cj);
    CHECK(cm && cm->start == exposure_item(1.75, false, 0) && cm->steps[0].settings == exposure_item(0.5, false, 0));

    std::printf("v20_rewritten\n");
    const Json nj = record_json(*m);
    CHECK(nj.at("version") == 24);
    const auto again = read_ok(Json::parse(nj.dump()));
    CHECK(again && same(*again, *m));

    std::printf("v21_invariants\n");
    const auto refused = [](const PhotoRecord& r) {
        const std::string e = what_of(record_json(r));
        std::printf("  %s\n", e.c_str());
        return !e.empty() && e != "not a RecordError";
    };
    PhotoRecord bad;
    bad.photo = photo(L"v21_bad.ARW");
    bad.start = exposure_item(0.3, true, 0);   // automatic with an exposure
    CHECK(refused(bad));
    bad.start = exposure_item(0, false, 0.4);   // set by hand with a metered value
    CHECK(refused(bad));
    bad.start = exposure_item(0, true, 0.4);
    bad.steps.push_back({"exposure_ev", exposure_item(0.3, false, 0), false, {}});
    bad.steps.push_back({"film", exposure_item(0.3, false, 0.2), false, {}});   // a step's "d" that breaks it
    bad.position = 2;
    CHECK(refused(bad));
    bad.steps.back().settings = exposure_item(0.3, true, 0);
    CHECK(refused(bad));
    bad.steps.pop_back();
    bad.position = 1;
    CHECK(what_of(record_json(bad)).empty());
}

// ---- Plan 29 task 4: record version 22, "invert" (the Paper Invert): in the start only when on, in a step's "d" whenever it changed.
// json_round_trip, legacy_record (a version-21 record reads with Invert off, "invert" in it is a RecordError), invert_undo
void test_invert_record() {
    std::printf("json_round_trip\n");   // the Scan film only step that pairs Invert: its "d" holds both keys; read back the same; then off again
    PhotoRecord r;
    r.photo = photo(L"invert.ARW");
    r.start.auto_exposure = false;
    RenderSettings s = r.start;
    s.scan_film = s.invert = true;
    r.steps.push_back({"scan_film", s, false, {}});
    r.steps.push_back({"scan_film", r.start, false, {}});
    r.position = 1;
    const Json j = record_json(r);
    std::printf("  version %s, start has invert %d, d1 %s, d2 %s\n", j.at("version").dump().c_str(), int(j.at("start").contains("invert")),
                j.at("steps").at(0).at("d").dump().c_str(), j.at("steps").at(1).at("d").dump().c_str());
    CHECK(j.at("version") == 24 && !j.at("start").contains("invert"));
    CHECK(j.at("steps").at(0).at("d") == Json({{"scan_film", true}, {"invert", true}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"scan_film", false}, {"invert", false}}));
    for (const Json& in : {j, Json::parse(j.dump())}) {
        const auto back = read_ok(in);
        CHECK(back && same(*back, r) && back->steps[0].settings.invert && !back->steps[1].settings.invert && !back->start.invert);
        CHECK(back && record_json(*back).dump() == j.dump());
    }
    PhotoRecord on = r;   // a start with Invert on holds the key
    on.start = s;
    on.steps.clear();
    on.position = 0;
    const Json oj = record_json(on);
    CHECK(oj.at("start").at("invert") == true);
    const auto ob = read_ok(Json::parse(oj.dump()));
    CHECK(ob && ob->start.invert && ob->start.scan_film);

    std::printf("legacy_record\n");   // a record that never used Invert: no "invert" anywhere (the bytes of version 21 but for the version);
                                      // as version 21 it reads with Invert off and is written as 22; "invert" in a version-21 record is refused
    PhotoRecord l;
    l.photo = photo(L"legacy_scan.ARW");   // no "invert" in its name either
    l.start.auto_exposure = false;
    RenderSettings scanned = l.start;
    scanned.scan_film = true;   // plan 16b's negative scan of a negative film, as before plan 29
    l.steps.push_back({"scan_film", scanned, false, {}});
    l.position = 1;
    Json lj = record_json(l);
    CHECK(lj.dump().find("invert") == std::string::npos);
    lj["version"] = 21;
    const auto lb = read_ok(Json::parse(lj.dump()));
    CHECK(lb && lb->steps[0].settings.scan_film && !lb->steps[0].settings.invert && !lb->start.invert);
    CHECK(lb && record_json(*lb).at("version") == 24);
    Json in_start = j, in_step = j;
    in_start["version"] = in_step["version"] = 21;
    in_start["start"]["invert"] = false;   // in_step: j's start has none, its step 1 turns Invert on
    const std::string e1 = what_of(in_start), e2 = what_of(in_step);
    std::printf("  start: %s | steps: %s\n", e1.c_str(), e2.c_str());
    CHECK(e1.find("start: \"invert\" in a version-21 record") != std::string::npos);
    CHECK(e2.find("step 1: \"invert\" in a version-21 record") != std::string::npos);

    std::printf("invert_undo\n");   // one step; undo gives the settings of before byte for byte, redo the step's
    History h(r.start);
    CHECK(h.commit(s, "scan_film", std::chrono::steady_clock::now()));
    CHECK(h.steps() == 1 && h.current().invert);
    const auto u = h.undo();
    CHECK(u && *u == r.start && render_settings_json(*u).dump() == render_settings_json(r.start).dump());
    const auto re = h.redo();
    CHECK(re && *re == s && render_settings_json(*re).dump() == render_settings_json(s).dump());
}

// ---- Plan 29 task 5b: a mask's "exposure" (its Exposure before the film), a version-22 key written only when not 0.
// mask_ev_json (0: no key anywhere, the bytes of before; a round trip; a step's "d"; refused in a version-21 record and out of -4..4), mask_ev_undo
void test_mask_ev_record() {
    std::printf("mask_ev_json\n");
    const std::vector<Mask> tree = full_tree();   // every exposure 0: masks_json is test_v20_moire's bytes, no "exposure" in it
    const std::string tj = masks_json(tree).dump();
    CHECK(tj.size() == 56282 && fnv1a(tj) == 0xdad3fb381ed196fcull && tj.find("\"exposure\"") == std::string::npos);
    PhotoRecord r;
    r.photo = photo(L"mask_ev.ARW");
    r.start.masks = {brush_mask(1, 2, {stroke_of(10, 0.4)})};
    r.start.masks[0].exposure_ev = 1.25;
    RenderSettings s = r.start;
    s.masks[0].exposure_ev = -0.5;
    r.steps.push_back({"mask_edit_exposure#1", s, false, {}});
    s.masks[0].exposure_ev = 0;
    r.steps.push_back({"mask_edit_exposure#1", s, false, {}});
    r.position = 2;
    const Json j = record_json(r);
    std::printf("  version %s, start exposure %s, d1 %s, d2 %s\n", j.at("version").dump().c_str(),
                j.at("start").at("masks").at(0).value("exposure", Json("none")).dump().c_str(), j.at("steps").at(0).at("d").dump().c_str(),
                j.at("steps").at(1).at("d").dump().c_str());
    CHECK(j.at("version") == 24 && j.at("start").at("masks").at(0).at("exposure") == 1.25);
    CHECK(j.at("steps").at(0).at("d") == Json({{"masks", {{"order", Json::array({1})}, {"m", {{"1", {{"exposure", -0.5}}}}}}}}));
    CHECK(j.at("steps").at(1).at("d") == Json({{"masks", {{"order", Json::array({1})}, {"m", {{"1", {{"exposure", 0.0}}}}}}}}));
    for (const Json& in : {j, Json::parse(j.dump())}) {
        const auto back = read_ok(in);
        CHECK(back && same(*back, r) && back->start.masks[0].exposure_ev == 1.25 && back->steps[0].settings.masks[0].exposure_ev == -0.5 &&
              back->steps[1].settings.masks[0].exposure_ev == 0);
        CHECK(back && record_json(*back).dump() == j.dump());
    }
    CHECK(!masks_json(s.masks)[0].contains("exposure") && masks_from_json(masks_json(r.start.masks)) == r.start.masks);
    Json v21 = j;   // in the start and in step 1 of a version-21 record
    v21["version"] = 21;
    const std::string e1 = what_of(v21);
    Json v21_step = j;   // only in step 1's "d"
    v21_step["version"] = 21;
    v21_step["start"]["masks"][0].erase("exposure");
    const std::string e2 = what_of(v21_step);
    std::printf("  version 21: %s | %s\n", e1.c_str(), e2.c_str());
    CHECK(e1.find("start: \"exposure\" in a version-21 record") != std::string::npos);
    CHECK(e2.find("step 1: \"exposure\" in a version-21 record") != std::string::npos);
    for (const double bad : {4.01, -4.5}) {
        Json m = masks_json(r.start.masks);
        m[0]["exposure"] = bad;
        std::string err;
        try {
            masks_from_json(m);
        } catch (const std::exception& e) {
            err = e.what();
        }
        std::printf("  exposure %g: %s\n", bad, err.c_str());
        CHECK(err.find("exposure") != std::string::npos);
    }

    std::printf("mask_ev_undo\n");   // one step named "Mask 1 Exposure -0.50 EV"; undo gives the settings of before byte for byte, redo the step's
    RenderSettings before = r.start, after = r.start;
    after.masks[0].exposure_ev = -0.5;
    History h(before);
    CHECK(h.commit(after, "mask_edit_exposure#1", std::chrono::steady_clock::now()));
    const std::wstring label = step_label("mask_edit_exposure#1", after, {0.3127, 0.3290}, ProfileChoices{});
    std::printf("  label \"%ls\"\n", label.c_str());
    CHECK(h.steps() == 1 && h.current().masks[0].exposure_ev == -0.5 && label == L"Mask 1 Exposure -0.50 EV");
    const auto u = h.undo();
    CHECK(u && *u == before && render_settings_json(*u).dump() == render_settings_json(before).dump());
    const auto re = h.redo();
    CHECK(re && *re == after && render_settings_json(*re).dump() == render_settings_json(after).dump());
}

// save_repairs (plan 25c task 2, P25c-R2): EditStore::save repairs an item that breaks the invariant (hold_auto_invariant, counted), so the
// record it writes reads back: automatic with an exposure is set by hand at x + a, set by hand loses its ae_ev; a valid item is kept as it is
void test_save_repairs(const fs::path& dir) {
    std::printf("save_repairs\n");
    RenderSettings ok = exposure_item(0, true, 0.9);
    CHECK(!hold_auto_invariant(ok) && ok == exposure_item(0, true, 0.9));
    PhotoRecord r;
    r.photo = photo(L"save_repairs.ARW");
    r.start = exposure_item(0.3, true, 0.2);                                       // automatic with an exposure
    r.steps.push_back({"film", exposure_item(0.5, false, 0.4), false, {}});       // set by hand with a metered value
    r.steps.push_back({"exposure_reset", exposure_item(0, true, 1.1), false, {}});   // valid
    r.position = 2;
    const uint64_t before = auto_invariant_repairs();
    fs::create_directories(dir);
    std::optional<PhotoRecord> back;
    try {
        EditStore s(dir);
        s.save(r);
        s.flush();
        back = EditStore(dir).load(r.photo);
    } catch (const std::exception& e) {
        std::printf("  %s\n", e.what());
    }
    CHECK(auto_invariant_repairs() == before + 2);
    CHECK(back && back->start == exposure_item(0.5, false, 0) && back->steps.size() == 2 &&
          back->steps[0].settings == exposure_item(0.5, false, 0) && back->steps[1].settings == exposure_item(0, true, 1.1) &&
          back->position == 2);
}

// Records this OTARU cannot read (F9): load throws RecordError, and the file is never overwritten, so what it holds
// (a later version, keys this one does not know) is kept as it is.
void test_unreadable_kept(const fs::path& dir) {
    fs::create_directories(dir);
    const auto later = [](Json j) {
        j["version"] = kRecordVersion + 1;
        j["layers"] = Json::array({1, 2});
        return j.dump();
    };
    const auto with = [](Json j, const char* where) {
        if (std::string(where) == "top") j["notes"] = "kept";
        else j["start"]["clarity"] = 0.5;
        return j.dump();
    };
    int n = 0;
    for (const auto& make : std::vector<std::function<std::string(const PhotoRef&)>>{
             [](const PhotoRef&) { return std::string("not a record {"); },
             [](const PhotoRef&) { return std::string(); },
             [&](const PhotoRef& p) { return later(record_json(record(p, 2))); },
             [&](const PhotoRef& p) { return with(record_json(record(p, 2)), "top"); },
             [&](const PhotoRef& p) { return with(record_json(record(p, 2)), "start"); },
             [](const PhotoRef& p) {   // curve_bad (P11-R5): a 1-point curve in a step's "d"
                 Json j = record_json(record(p, 2));
                 Json c = render_settings_json(RenderSettings{}).at("tone_curve");
                 c["red"]["points"] = Json::array({Json::array({0, 0})});
                 j["steps"][1]["d"]["tone_curve"] = c;
                 return j.dump();
             },
             [](const PhotoRef& p) {   // the first half of a record
                 const std::string t = record_json(record(p, 3)).dump();
                 return t.substr(0, t.size() / 2);
             }}) {
        const PhotoRef p = photo(L"unreadable" + std::to_wstring(++n) + L".ARW");
        const fs::path f = file_of(dir, p);
        write(f, make(p));
        const std::string before = bytes(f);
        Errors errs;
        {
            EditStore a(dir);
            a.on_error = errs.hook();
            CHECK(record_error([&] { a.load(p); }));
            a.save(record(p, 4));
            a.flush();
            CHECK_EQ(errs.count(), size_t{1});
            CHECK(bytes(f) == before);
        }
        CHECK(bytes(f) == before);
        CHECK(files_of(dir, p) == std::vector<std::string>{photo_key(p) + ".json"});
    }
}

// A crash inside a write (the process ends holding the record's lock, before the new file) leaves the old record
// whole; a half-written temp file beside it is never read; the next store takes the dead process's lock and writes.
void test_crash(const fs::path& dir) {
    const PhotoRef p = crash_photo();
    const fs::path f = file_of(dir, p), lock = fs::path(f) += ".lock";
    {
        EditStore w(dir);
        CHECK(!w.load(p));
        w.save(record(p, 1));
        w.flush();
    }
    const std::string rev1 = bytes(f);
    CHECK_EQ(rev_of(f), uint64_t{1});
    CHECK(QProcess::execute(QCoreApplication::applicationFilePath(), {QStringLiteral("--crash-in-commit"), qpath(dir)}) ==
          0);
    CHECK(bytes(f) == rev1);
    CHECK(fs::exists(lock));   // left by the process that ended
    const fs::path torn = fs::path(f) += ".Ab12Cd";   // QSaveFile's temp name, half written
    write(torn, rev1.substr(0, rev1.size() / 2));
    Errors errs;
    {
        EditStore a(dir);
        a.on_error = errs.hook();
        const auto got = a.load(p);
        CHECK(got && got->rev == 1 && same(*got, record(p, 1)));
        a.save(record(p, 3));
        a.flush();
    }
    CHECK_EQ(errs.count(), size_t{0});
    CHECK_EQ(rev_of(f), uint64_t{2});
    CHECK(!fs::exists(lock));
    CHECK(files_of(dir, p) == (std::vector<std::string>{photo_key(p) + ".json", photo_key(p) + ".json.Ab12Cd"}));
    std::error_code ec;
    fs::remove(torn, ec);
}

int crash_in_commit(const fs::path& dir) {   // the child of test_crash
    EditStore s(dir, [] {
        std::fflush(stdout);
        std::_Exit(0);
    });
    const auto got = s.load(crash_photo());
    if (!got || got->rev != 1) return 4;
    s.save(record(crash_photo(), 2));
    s.flush();
    return 3;   // not reached when before_commit ran
}

// A write the disk refuses (the record file read-only): reported, the file kept, the record kept in memory (load gives
// it); each flush tries again, and once the disk takes it the record is there.
void test_write_failure(const fs::path& dir) {
    const PhotoRef p = photo(L"read_only.ARW");
    const fs::path f = file_of(dir, p);
    Errors errs;
    EditStore a(dir);
    a.on_error = errs.hook();
    CHECK(!a.load(p));
    a.save(record(p, 1));
    a.flush();
    CHECK_EQ(rev_of(f), uint64_t{1});
    const std::string rev1 = bytes(f);
#ifdef _WIN32
    fs::permissions(f, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                    fs::perm_options::remove);
    CHECK(!std::ofstream(f, std::ios::app));   // read-only indeed
#else
    std::optional<NoReplace> refused(std::in_place, f);   // a Mac replaces a read-only file; its folder can refuse
#endif
    a.save(record(p, 2));
    a.flush();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(bytes(f) == rev1);
    CHECK(files_of(dir, p) == std::vector<std::string>{photo_key(p) + ".json"});   // no temp file left
    const auto kept = a.load(p);
    CHECK(kept && same(*kept, record(p, 2)));
    a.flush();   // tries again: still refused
    CHECK_EQ(errs.count(), size_t{2});
#ifdef _WIN32
    fs::permissions(f, fs::perms::owner_write, fs::perm_options::add);
#else
    refused.reset();
#endif
    a.flush();   // the disk takes it now
    CHECK_EQ(errs.count(), size_t{2});
    CHECK_EQ(rev_of(f), uint64_t{2});
    EditStore b(dir);
    const auto got = b.load(p);
    CHECK(got && same(*got, record(p, 2)) && got->rev == 2);

    // The catalog folder itself gone: a write never makes it again (only edits\ inside an existing one).
    const fs::path lost = dir.parent_path().parent_path() / L"lost.otaru";
    Errors errs2;
    {
        EditStore g(lost / L"edits");
        g.on_error = errs2.hook();
        CHECK(!g.load(p));
        g.save(record(p, 1));
        g.flush();
        CHECK_EQ(errs2.count(), size_t{1});
    }
    CHECK(!fs::exists(lost));
}

// The record's lock held elsewhere past the 2-s wait (P9-R9): reported, kept in memory. Once the lock is let go,
// closing the store (no flush() call of ours) writes it: ~EditStore tries a failed write once more (review M6 b).
void test_lock_held(const fs::path& dir) {
    const PhotoRef p = photo(L"lock_held.ARW");
    const fs::path f = file_of(dir, p);
    Errors errs;
    auto a = std::make_unique<EditStore>(dir);
    a->on_error = errs.hook();
    CHECK(!a->load(p));
    QLockFile other(qpath(fs::path(f) += ".lock"));
    CHECK(other.tryLock(0));
    const auto t = Clock::now();
    a->save(record(p, 1));
    CHECK(errs.wait_count(1));   // the write gave up on the lock
    const double waited = ms_since(t);
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(errs.last_has(L"lock"));
    CHECK(waited >= 1900 && waited < 5000);
    CHECK(!fs::exists(f));
    const auto kept = a->load(p);
    CHECK(kept && same(*kept, record(p, 1)));
    other.unlock();
    a.reset();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK_EQ(rev_of(f), uint64_t{1});
    std::printf("lock_wait_ms: %.0f\n", waited);
}

// flush() returns only after on_error has run (review M6 a): a report that blocks holds flush() back.
void test_flush_waits_for_report(const fs::path& dir) {
    const PhotoRef p = photo(L"report_blocks.ARW");
    const fs::path f = file_of(dir, p);
    Latch latch;
    latch.on = false;
    std::atomic<int> reports{0};
    EditStore a(dir);
    a.on_error = [&](const std::wstring&) {
        ++reports;
        latch.stop_here();
    };
    CHECK(!a.load(p));
    a.save(record(p, 1));
    a.flush();
    CHECK_EQ(rev_of(f), uint64_t{1});
    Json j = Json::parse(bytes(f));
    j["rev"] = 5;
    write(f, j.dump());
    latch.on = true;
    a.save(record(p, 2));            // refused: the rev moved
    CHECK(latch.wait_arrived(1));   // the report is under way and stopped
    auto flushed = std::async(std::launch::async, [&] { a.flush(); });
    CHECK(flushed.wait_for(300ms) == std::future_status::timeout);
    latch.on = false;
    latch.release();
    CHECK(flushed.wait_for(5s) == std::future_status::ready);
    CHECK_EQ(reports.load(), 1);
}

// The old record held open by another program (no sharing) at the write: a failure, not a refusal (review M2):
// reported, kept in memory, written by the next flush once it is let go.
void test_sharing_violation(const fs::path& dir) {
    const PhotoRef p = photo(L"held_open.ARW");
    const fs::path f = file_of(dir, p);
    Errors errs;
    EditStore a(dir);
    a.on_error = errs.hook();
    CHECK(!a.load(p));
    a.save(record(p, 1));
    a.flush();
    CHECK_EQ(rev_of(f), uint64_t{1});
    std::optional<Held> held(std::in_place, f);
    CHECK(held->held());
    a.save(record(p, 2));
    a.flush();
    CHECK_EQ(errs.count(), size_t{1});
    CHECK(errs.last_has(L"cannot be opened"));
    const auto kept = a.load(p);
    CHECK(kept && same(*kept, record(p, 2)));
    held.reset();
    a.flush();   // tried again
    CHECK_EQ(errs.count(), size_t{1});
    CHECK_EQ(rev_of(f), uint64_t{2});
}

#ifdef _WIN32   // MAX_PATH is Windows'
// A catalog path so long that catalog.json still opens but edits\<key>.json is past MAX_PATH for the C runtime (review
// M1): an existing record is found, never taken for "no record", and never overwritten by a rev 1. The test touches
// that file only through Qt (which handles such paths), never through the C runtime.
std::string qbytes(const fs::path& f) {
    QFile in(qpath(f));
    if (!in.open(QIODevice::ReadOnly)) return {};
    const QByteArray b = in.readAll();
    return {b.constData(), size_t(b.size())};
}
void test_long_path(const fs::path& catalog) {
    const fs::path dir = catalog / L"edits";
    const PhotoRef p = photo(L"long_path.ARW");
    const fs::path f = file_of(dir, p);
    CHECK((catalog / L"catalog.json").native().size() < 260 && f.native().size() > 260);
    CHECK(QDir().mkpath(qpath(dir)));
    PhotoRecord r1 = record(p, 2);
    r1.rev = 1;
    {
        QFile out(qpath(f));   // as an earlier OTARU wrote it
        const std::string text = record_json(r1).dump();
        CHECK(out.open(QIODevice::WriteOnly) && out.write(text.data(), qint64(text.size())) == qint64(text.size()));
    }
    Errors errs;
    {
        EditStore a(dir);
        a.on_error = errs.hook();
        const auto got = a.load(p);
        CHECK(got && got->rev == 1 && same(*got, record(p, 2)));
        a.save(record(p, 3));
        a.flush();
    }
    const std::string after = qbytes(f);
    CHECK(!after.empty());
    const Json j = after.empty() ? Json() : Json::parse(after, nullptr, false);
    CHECK(j.is_object() && j.value("rev", 0) == 2 && j.at("steps").size() == 3);   // written over the rev it found
    CHECK_EQ(errs.count(), size_t{0});
}
#endif
// Removes test_long_path's files (Qt: past MAX_PATH): the hex-named files in <catalog>\edits, that folder, the catalog.
void remove_long(const fs::path& catalog) {
    const QString edits = qpath(catalog / L"edits");
    for (const QString& n : QDir(edits).entryList(QDir::Files | QDir::Hidden | QDir::System)) {
        if (n.size() > 17 && n[16] == u'.' &&
            std::all_of(n.begin(), n.begin() + 16, [](QChar c) { return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f'); }))
            QFile::remove(edits + u'/' + n);
    }
    QDir().rmdir(edits);
    QDir().rmdir(qpath(catalog));
}

// At close (~EditStore) and at a catalog switch (the old store goes, a new one opens on the other catalog) everything
// waiting is written first; nothing leaks into the other catalog. Timings: the UI thread waits this long.
void test_close_switch(const fs::path& dir, const fs::path& other_dir) {
    std::vector<PhotoRef> ps;
    for (int i = 0; i < 5; ++i) ps.push_back(photo(L"close" + std::to_wstring(i) + L".ARW"));
    auto a = std::make_unique<EditStore>(dir);
    for (const PhotoRef& p : ps) {
        CHECK(!a->load(p));
        a->save(record(p, 3));
    }
    const auto t0 = Clock::now();
    a.reset();
    const double close_ms = ms_since(t0);
    CHECK(close_ms < 400);   // a write thread that ends slowly (std::thread, Qt adopted) showed ~680 ms here; 18 ms now
    for (const PhotoRef& p : ps) CHECK_EQ(rev_of(file_of(dir, p)), uint64_t{1});
    EditStore b(other_dir);
    for (const PhotoRef& p : ps) CHECK(!b.load(p));
    CHECK(!fs::exists(other_dir));   // nothing was written there
    EditStore c(dir);
    for (const PhotoRef& p : ps) {
        const auto got = c.load(p);
        CHECK(got && same(*got, record(p, 3)));
    }

    // flush() with one record waiting (a photo switch, a catalog switch): small and 1,000 steps, 5 runs each.
    std::vector<double> small, big;
    const PhotoRef q = photo(L"flush.ARW");
    EditStore d(dir);
    CHECK(!d.load(q));
    for (int i = 0; i < 5; ++i) {
        d.save(record(q, 3 + i));
        auto t = Clock::now();
        d.flush();
        small.push_back(ms_since(t));
    }
    for (int i = 0; i < 5; ++i) {
        PhotoRecord r = record(q, int(History::kMaxSteps));
        r.steps.back().settings.exposure_ev = 19 - i;
        d.save(std::move(r));
        auto t = Clock::now();
        d.flush();
        big.push_back(ms_since(t));
    }
    CHECK_EQ(rev_of(file_of(dir, q)), uint64_t{10});
    std::printf("flush_ms: 3-7 steps median %.2f max %.2f; 1,000 steps median %.2f max %.2f; close with 5 records %.2f\n",
                median(small), *std::max_element(small.begin(), small.end()), median(big),
                *std::max_element(big.begin(), big.end()), close_ms);
}

// P9-R9's estimate: 1,000 steps of one key each stay well under 200,000 bytes.
void test_size(const fs::path& dir) {
    const PhotoRef p = photo(L"size.ARW");
    const fs::path f = file_of(dir, p);
    const PhotoRecord r = record(p, int(History::kMaxSteps));
    double write_ms = 0, read_ms = 0;
    {
        EditStore a(dir);
        CHECK(!a.load(p));
        const auto t = Clock::now();
        a.save(r);
        a.flush();
        write_ms = ms_since(t);
    }
    const auto size = fs::file_size(f);
    CHECK(size < 200'000);
    EditStore b(dir);
    const auto t = Clock::now();
    const auto got = b.load(p);
    read_ms = ms_since(t);
    CHECK(got && same(*got, r));
    std::printf("size: steps=1000 bytes=%llu write_ms=%.2f read_ms=%.2f\n", (unsigned long long)size, write_ms, read_ms);
}

// Plan 11 task 5: the same with 1,000 curve steps (the 200 KB budget was only measured with exposure steps), and the UI
// thread's copy of such a record into the queue (the window hands over its whole history at every change).
void test_size_curves(const fs::path& dir) {
    // Limits for curve steps, from measurement (controller ruling 2026-11-21; test_size keeps 200,000 for exposure steps).
    // A curve channel object needs all of its keys (about 190 bytes before any point), and a gesture changes one channel, so
    // 1,000 steps are about 190 KB before points. typical: an S curve of four points, one channel per step, measured 256,701
    // bytes (read 64 ms, against 42 ms for 1,000 exposure steps) -> 1.5 x = 385,000. six_points: six points and the four
    // amounts, measured 286,378 -> 430,000. worst: "worst case, all ten channels every step", 16 points each with the amounts
    // set, measured 6,434,075 (read 587 ms): it needs a paste or preset applied 1,000 times, which is unrealistic ->
    // 9,700,000.
    struct Case {
        const char* name;
        int points;
        bool all, regions;
        uint64_t limit;
    };
    for (const Case& c : {Case{"typical", 4, false, false, 385'000}, Case{"six_points", 6, false, true, 430'000},
                          Case{"worst", 16, true, true, 9'700'000}}) {
        const PhotoRef p = photo(std::wstring(L"size_curves_") + std::wstring(c.name, c.name + std::strlen(c.name)) + L".ARW");
        const PhotoRecord r = curve_record(p, int(History::kMaxSteps), c.points, c.all, c.regions);
        EditStore a(dir);
        const auto t = Clock::now();
        a.save(r);
        a.flush();
        const double write_ms = ms_since(t);
        const auto size = fs::file_size(file_of(dir, p));
        EditStore b(dir);
        const auto t2 = Clock::now();
        const auto got = b.load(p);
        const double read_ms = ms_since(t2);
        CHECK(got && same(*got, r));
        std::vector<double> ms;
        for (int i = 0; i < 60; ++i) {
            const auto t3 = Clock::now();
            PhotoRecord copy = r;
            copy.steps.back().settings.exposure_ev = i / 10.0;
            a.save(std::move(copy));
            ms.push_back(ms_since(t3));
            std::this_thread::sleep_for(16ms);
        }
        a.flush();
        std::printf("size_curves: %s steps=1000 bytes=%llu write_ms=%.2f read_ms=%.2f save_ui_ms median %.3f max %.3f\n",
                    c.name, (unsigned long long)size, write_ms, read_ms, median(ms), *std::max_element(ms.begin(), ms.end()));
        CHECK(size < c.limit);
    }
}

// The UI thread never waits for a write: save and load return while the write thread is stopped inside one; and what
// a save costs the UI thread (copying a 1,000-step record into the queue) while the writer writes them back to back.
void test_save_cost(const fs::path& dir) {
    const PhotoRef p = photo(L"drag.ARW");
    PhotoRecord r = record(p, int(History::kMaxSteps));
    Errors errs;
    Latch latch;
    EditStore a(dir, [&] { latch.stop_here(); });
    a.on_error = errs.hook();
    CHECK(!a.load(p));
    a.save(r);
    CHECK(latch.wait_arrived(1));
    auto calls = std::async(std::launch::async, [&] {
        PhotoRecord again = r;
        again.steps.back().settings.exposure_ev = 18;
        a.save(std::move(again));
        return a.load(p);
    });
    CHECK(calls.wait_for(2s) == std::future_status::ready);
    latch.on = false;
    latch.release();
    const auto got = calls.get();
    CHECK(got && got->steps.back().settings.exposure_ev == 18);
    a.flush();
    std::vector<double> ms;
    for (int i = 0; i < 60; ++i) {
        const auto t = Clock::now();
        PhotoRecord copy = r;   // what the window hands over: its history, copied
        copy.steps.back().settings.exposure_ev = i / 10.0;
        a.save(std::move(copy));
        ms.push_back(ms_since(t));
        std::this_thread::sleep_for(16ms);
    }
    a.flush();
    CHECK_EQ(errs.count(), size_t{0});
    const auto last = a.load(p);
    CHECK(last && last->steps.back().settings.exposure_ev == 5.9);
    std::printf("save_ui_ms (1,000-step record, writer busy): median %.3f max %.3f\n", median(ms),
                *std::max_element(ms.begin(), ms.end()));
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() == 3 && args[1] == QStringLiteral("--crash-in-commit"))
        return crash_in_commit(fs::path(args[2].toStdWString()));
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_edits <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());   // ours to clean
    const fs::path c1 = t / L"edits1.otaru", c2 = t / L"edits2.otaru";
    // test_long_path's catalog: 240 characters, so catalog.json (253) is under MAX_PATH and edits\<key>.json (268) past it
    const size_t long_len = 240;
    const fs::path c3 = t / (std::wstring(long_len - t.native().size() - 1 - 6, L'l') + L".otaru");
    const PhotoRef read_only = photo(L"read_only.ARW");
    const auto tidy = [&] {
        std::error_code ec;
        fs::permissions(file_of(c1 / L"edits", read_only), fs::perms::owner_write, fs::perm_options::add, ec);
        clean_data_dir(c1, root);
        clean_data_dir(c2, root);
        clean_data_dir(t / L"lost.otaru", root);   // never made, unless a break makes it
        remove_long(c3);
        fs::remove(t, ec);   // only when empty
    };
    tidy();   // a run that stopped half-way
    fs::create_directories(t);
    CHECK(catalog_dir_refusal(c1, root, {}).empty() && catalog_dir_refusal(c2, root, {}).empty());
#ifdef _WIN32
    CHECK(c3.native().size() == long_len && catalog_dir_refusal(c3, root, {}).empty());
#endif
    {
        std::unique_ptr<Catalog> cat1, cat2;
        try {
            cat1 = Catalog::open(c1, true);
            cat2 = Catalog::open(c2, true);
        } catch (const CatalogError& e) {
            std::fprintf(stderr, "test catalog: %s\n", e.what());
        }
        CHECK(cat1 && cat2);
        if (cat1 && cat2) {
            const fs::path dir = cat1->edits_dir();
            CHECK(!fs::exists(dir));   // made at the first write
            test_json();
            test_bad();
            test_curve_diff();
            test_v4(dir);
            test_v5(dir);
            test_v6(dir);
            test_v23();
            test_v7(dir);
            test_v8(dir);
            test_v9(dir);
            test_v10(dir);
            test_v11(dir);
            test_v12_copy(dir);
            test_v13_scene(dir);
            test_v14_sharpen(dir);
            test_v15_lens(dir);
            test_v16_transform(dir);
            test_v17_upright(dir);
            test_v18_lens(dir);
            test_v19_masks();
            test_v19_versions();
            test_v19_bad_d();
            test_v19_delete_last(dir);
            test_v19_full_tree();
            test_v19_size(dir);
            test_v20_moire();
            test_v21_auto();
            test_invert_record();
            test_mask_ev_record();
            test_save_repairs(dir);
            test_pending(dir);
            test_any_record(t / L"any_edits");
            test_in_flight(dir);
            test_other_instance(dir);
            test_gone(dir);
            test_mismatch(dir);
            test_unreadable_kept(dir);
            test_v1();
            try {   // a migration regression throws out of EditStore::load: report it and run the cases after it
                test_v1_files(dir);
            } catch (const std::exception& e) {
                std::cerr << "test_v1_files threw: " << e.what() << std::endl;
                ++check_failures();
            }
            test_v2_v3();
            try {
                test_v2_files(dir);
            } catch (const std::exception& e) {
                std::cerr << "test_v2_files threw: " << e.what() << std::endl;
                ++check_failures();
            }
            test_crash(dir);
            test_write_failure(dir);
            test_lock_held(dir);
            test_flush_waits_for_report(dir);
            test_sharing_violation(dir);
#ifdef _WIN32
            if (catalog_dir_refusal(c3, root, {}).empty()) test_long_path(c3);
#endif
            test_close_switch(dir, cat2->edits_dir());
            test_size(dir);
            test_size_curves(dir);
            test_save_cost(dir);
        }
    }
    tidy();
    return check_result();
}
