// app_export_batch (plan 31 task 1, R4, R5, R6, R10): each photo's own settings, its name, the same-name rules of a run and the memory charge.
// Pure, no window; the photos and the files in the way are small fakes in a QTemporaryDir.
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <QTemporaryDir>

#include "app/controls.hpp"
#include "app/export_batch.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

fs::path g_dir;

fs::path dir(const std::wstring& name) {
    const fs::path d = g_dir / name;
    fs::create_directories(d);
    return d;
}
void touch(const fs::path& p, const std::string& text = "x") {
    std::ofstream out(p, std::ios::binary);
    out << text;
}
PhotoRef photo(const fs::path& p) {
    touch(p);
    return photo_ref(p);
}
std::vector<BatchPhoto> handed(const std::vector<PhotoRef>& v) {
    std::vector<BatchPhoto> out;
    for (const PhotoRef& p : v) out.push_back({p, std::nullopt, {}});
    return out;
}

// The window's side, faked: records by photo_key, the calls counted.
struct Fake {
    std::map<std::string, PhotoRecord> records;
    std::string broken;          // the photo_key whose record cannot be read
    int record_calls = 0, exif_calls = 0;
    bool ae = false;
    BatchSources sources() {
        BatchSources s;
        s.record = [this](const PhotoRef& p) -> std::optional<PhotoRecord> {
            ++record_calls;
            if (photo_key(p) == broken) throw RecordError("broken on purpose");
            const auto it = records.find(photo_key(p));
            return it == records.end() ? std::nullopt : std::optional<PhotoRecord>(it->second);
        };
        s.exif = [this](const PhotoRef&) {
            ++exif_calls;
            return ExifSummary{};
        };
        s.auto_exposure = ae;
        return s;
    }
};

std::vector<BatchItem> prepare(const std::vector<BatchPhoto>& v, const ExportSettings& es, const BatchSources& s) {
    const std::atomic<bool> stop{false};
    return prepare_batch(v, es, s, stop, {});
}
ExportSettings into(const fs::path& folder, Collision rule = Collision::NewName) {
    ExportSettings es;
    es.default_path = false;
    es.folder = folder;
    es.collision = rule;
    return es;
}
std::wstring name_of(const BatchItem& i) { return i.path.filename().wstring(); }

RenderSettings film(double film_ev) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_portra_400";
    s.film_exposure_ev = film_ev;
    return s;
}
PhotoRecord record_of(const PhotoRef& p, const RenderSettings& now) {
    PhotoRecord r;
    r.photo = p;
    r.start = now;
    return r;
}

void test_settings_as_open() {
    const PhotoRef ref = photo(dir(L"settings") / L"a.arw");
    bool meter = true;
    // a record at the second of three places: the second place's settings
    PhotoRecord r = record_of(ref, film(0));
    for (const double ev : {1.0, 2.0, 3.0}) {
        HistoryStep st;
        st.settings = film(ev);
        r.steps.push_back(st);
    }
    r.position = 2;
    CHECK(batch_settings(r, ref, false, meter).film_exposure_ev == 2.0);
    // no record: the defaults with the photo's own seeds, automatic
    const RenderSettings d = batch_settings(std::nullopt, ref, true, meter);
    CHECK(d.grain_seed == grain_seed_of(ref) && d.marks.leak.seed == leak_seed_of(ref));
    CHECK(d.auto_exposure && d.film.empty() && !meter);   // no film: nothing to meter for
    // the switch on, the photo automatic, not metered yet
    RenderSettings s = film(0);
    s.auto_exposure = true, s.ae_ev = 0, s.exposure_ev = 0;
    CHECK(batch_settings(record_of(ref, s), ref, true, meter).auto_exposure && meter);
    // metered already: kept as it is
    s.ae_ev = 0.7;
    CHECK(batch_settings(record_of(ref, s), ref, true, meter).ae_ev == 0.7 && !meter);
    // set by hand
    s.auto_exposure = false, s.ae_ev = 0, s.exposure_ev = 0;
    CHECK(batch_settings(record_of(ref, s), ref, true, meter).auto_exposure && !meter);
    // the switch off
    s.auto_exposure = true;
    CHECK(!batch_settings(record_of(ref, s), ref, false, meter).auto_exposure && !meter);
}

void test_open_photo_as_shown() {
    Fake f;
    const PhotoRef ref = photo(dir(L"shown") / L"a.arw");
    f.records[photo_key(ref)] = record_of(ref, film(1));
    std::vector<BatchPhoto> v = handed({ref});
    v[0].shown = film(2);
    v[0].metadata.fields[0] = L"title";
    const auto items = prepare(v, into(dir(L"shown/out")), f.sources());
    CHECK(items.size() == 1 && f.record_calls == 0);
    CHECK(items[0].settings == film(2) && !items[0].meter && items[0].metadata == v[0].metadata && items[0].failed.empty());
}

void test_copy_own_record() {
    Fake f;
    const PhotoRef master = photo(dir(L"copy") / L"a.arw");
    PhotoRef copy = master;
    copy.copy = 1;
    f.records[photo_key(master)] = record_of(master, film(1));
    f.records[photo_key(copy)] = record_of(copy, film(2));
    const auto items = prepare(handed({master, copy}), into(dir(L"copy/out")), f.sources());
    CHECK(items.size() == 2 && items[0].settings.film_exposure_ev == 1 && items[1].settings.film_exposure_ev == 2);
    CHECK(name_of(items[0]) == L"a.jpg" && name_of(items[1]) == L"a_Copy_1.jpg");
}

void test_failures() {
    Fake f;
    const fs::path d = dir(L"fail");
    // record_error_fails: never a photo with default settings
    const PhotoRef a = photo(d / L"a.arw"), b = photo(d / L"b.arw");
    f.broken = photo_key(a);
    auto items = prepare(handed({a, b}), into(dir(L"fail/out")), f.sources());
    CHECK(items.size() == 2 && !items[0].failed.empty() && items[1].failed.empty());
    CHECK(items[0].failed.find(L"broken on purpose") != std::wstring::npos);
    RunNames names({});
    CHECK(decide_names(items, names) == std::vector<bool>({false, false}));
    CHECK(!items[0].failed.empty());
    // missing_fails, drive_gone_fails: different words
    PhotoRef missing = b;
    missing.path = d / L"gone.arw";
    PhotoRef no_drive = b;
    for (wchar_t letter = L'Z'; letter > L'C'; --letter) {
        std::error_code ec;
        if (!fs::exists(std::wstring{letter, L':', L'\\'}, ec)) {
            no_drive.path = std::wstring{letter, L':', L'\\'} + L"gone.arw";
            break;
        }
    }
    CHECK(no_drive.path != b.path);
    // changed_file_fails: the size alone, the time alone
    PhotoRef size = b, time = b;
    size.size += 1;
    time.mtime_ms += 1;
    items = prepare(handed({missing, no_drive, size, time}), into(dir(L"fail/out")), f.sources());
    CHECK(items.size() == 4);
    CHECK(items[0].failed == tr(Str::ExportFileNotFound));
    CHECK(items[1].failed.find(no_drive.path.root_name().wstring()) != std::wstring::npos && items[1].failed != items[0].failed);
    CHECK(items[2].failed == tr(Str::ExportFileChanged) && items[3].failed == tr(Str::ExportFileChanged));
    // a relative export folder: nothing lands in the working directory
    items = prepare(handed({b}), into(L"relative"), f.sources());
    CHECK(items[0].failed == tr(Str::ErrorExportFolder));
}

void test_header_only_for_date() {
    Fake f;
    const fs::path d = dir(L"date");
    const auto v = handed({photo(d / L"a.arw"), photo(d / L"b.arw")});
    ExportSettings es = into(dir(L"date/out"));
    prepare(v, es, f.sources());
    CHECK(f.exif_calls == 0);
    es.tmpl = L"{date}_{name}";
    prepare(v, es, f.sources());
    CHECK(f.exif_calls == 2);
    // a header that cannot be read fails that photo only
    BatchSources s = f.sources();
    s.exif = [](const PhotoRef& p) -> ExifSummary {
        if (p.path.filename() == L"a.arw") throw std::runtime_error("unreadable");
        return {};
    };
    const auto items = prepare(v, es, s);
    CHECK(items.size() == 2 && items[0].failed.find(L"unreadable") != std::wstring::npos && items[1].failed.empty());
}

void test_seq_runs_over_failures() {
    Fake f;
    const fs::path d = dir(L"seq");
    std::vector<PhotoRef> v;
    for (int i = 0; i < 5; ++i) v.push_back(photo(d / (std::to_wstring(i) + L".arw")));
    v[2].size += 1;
    ExportSettings es = into(dir(L"seq/out"));
    es.tmpl = L"{seq}";
    es.seq_digits = 3;
    const auto items = prepare(handed(v), es, f.sources());
    CHECK(items.size() == 5 && !items[2].failed.empty());
    CHECK(name_of(items[0]) == L"001.jpg" && name_of(items[1]) == L"002.jpg" && name_of(items[3]) == L"004.jpg" && name_of(items[4]) == L"005.jpg");
}

// prepare + decide into an empty folder, one photo per source folder
std::vector<BatchItem> run_of(const std::wstring& test, const std::vector<std::wstring>& names, Collision rule, std::vector<bool>& skipped,
                              const std::vector<std::wstring>& on_disk = {}) {
    Fake f;
    std::vector<PhotoRef> v;
    for (size_t i = 0; i < names.size(); ++i) v.push_back(photo(dir(test + L"/in" + std::to_wstring(i)) / names[i]));
    const fs::path out = dir(test + L"/out");
    for (const std::wstring& n : on_disk) touch(out / n);
    auto items = prepare(handed(v), into(out, rule), f.sources());
    RunNames run({});
    skipped = decide_names(items, run);
    return items;
}

void test_run_mates() {
    std::vector<bool> skip;
    // run_mates_never_overwrite
    auto items = run_of(L"over", {L"a.arw", L"a.arw"}, Collision::Overwrite, skip);
    CHECK(name_of(items[0]) == L"a.jpg" && name_of(items[1]) == L"a-2.jpg");
    CHECK(items[0].decided == Collision::NewName && items[1].decided == Collision::NewName);   // nothing was there to write over (final review M3)
    RunNames run({});
    const fs::path out = dir(L"over2");
    CHECK(!run.claim(out / L"a.jpg", Collision::Overwrite).replace);
    const CollisionTarget second = run.claim(out / L"a.jpg", Collision::Overwrite);
    CHECK(!second.replace && !second.skip && second.path == out / L"a-2.jpg");
    bool refused = false;
    try {
        run.claim(out / L"b.jpg", Collision::Ask);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    CHECK(refused);
    // run_mates_not_skipped
    items = run_of(L"skip", {L"a.arw", L"a.arw"}, Collision::Skip, skip);
    CHECK(skip == std::vector<bool>({false, false}) && name_of(items[1]) == L"a-2.jpg");
    // case_folded, ASCII and not
    items = run_of(L"case", {L"A.arw", L"a.arw", L"\u00c9.arw", L"\u00e9.arw"}, Collision::Overwrite, skip);
    CHECK(name_of(items[1]) == L"a-2.jpg" && name_of(items[3]) == L"\u00e9-2.jpg");
}

void test_disk_clash_rules() {
    std::vector<bool> skip;
    for (const Collision rule : {Collision::Overwrite, Collision::Skip, Collision::NewName}) {
        const std::wstring test = L"disk" + std::to_wstring(int(rule));
        const auto items = run_of(test, {L"a.arw", L"a.arw"}, rule, skip, {L"a.jpg"});
        CHECK(items[0].clash && !items[1].clash);
        CHECK(items[0].decided == rule && items[1].decided == Collision::NewName);
        CHECK(skip == std::vector<bool>({rule == Collision::Skip, false}));
        CHECK(name_of(items[0]) == (rule == Collision::NewName ? L"a-2.jpg" : L"a.jpg"));
        CHECK(name_of(items[1]) == (rule == Collision::NewName ? L"a-3.jpg" : L"a-2.jpg"));
    }
    RunNames run({});
    const fs::path out = dir(L"disk_rules");
    touch(out / L"a.jpg");
    CHECK(run.claim(out / L"a.jpg", Collision::Overwrite).replace);
    {   // final review M3: Overwrite is for the file that was there; one that came after the photo was prepared is not replaced
        Fake f;
        const fs::path to = dir(L"disk_late");
        auto late = prepare(handed({photo(dir(L"disk_late_in") / L"a.arw")}), into(to, Collision::Overwrite), f.sources());
        touch(to / L"a.jpg");
        RunNames names({});
        CHECK(decide_names(late, names) == std::vector<bool>({false}) && name_of(late[0]) == L"a-2.jpg");
    }
    // Ask is never left in an item
    const auto items = run_of(L"ask", {L"a.arw"}, Collision::Ask, skip, {L"a.jpg"});
    CHECK(items[0].clash && items[0].decided == Collision::NewName && name_of(items[0]) == L"a-2.jpg");
}

void test_reclaim_after_new_file() {
    const fs::path out = dir(L"reclaim");
    RunNames run({});
    const fs::path a = run.claim(out / L"a.jpg", Collision::NewName).path;
    const fs::path a2 = run.claim(out / L"a.jpg", Collision::NewName).path;
    CHECK(a2 == out / L"a-2.jpg");
    CHECK(run.reclaim(a, Collision::NewName).path == a);   // nothing new on the disk: its own name stays
    touch(a);
    const CollisionTarget moved = run.reclaim(a, Collision::NewName);
    CHECK(moved.path == out / L"a-3.jpg" && !moved.replace);
    CHECK(run.claim(out / L"a-3.jpg", Collision::Overwrite).path == out / L"a-3-2.jpg");   // the new name is the run's too
    CHECK(run.reclaim(a, Collision::Overwrite).replace);
    CHECK(run.reclaim(a, Collision::Skip).skip);
}

void test_same_folder_spelled_twice() {   // plan 31 task 3 (M2): two texts, one file
    const fs::path out = dir(L"twice"), other = out / L".";
    for (const Collision rule : {Collision::Overwrite, Collision::Skip, Collision::NewName}) {
        RunNames run({});
        CHECK(run.claim(out / L"a.jpg", rule).path == out / L"a.jpg");
        const CollisionTarget second = run.claim(other / L"A.jpg", rule);
        CHECK(second.path == other / L"A-2.jpg" && !second.replace && !second.skip);
    }
    // the folder comes only after the names: the writer finds it, the first photo's file on the disk or not
    const fs::path later = g_dir / L"twice_later", later2 = later / L".";
    RunNames run({});
    const fs::path a = run.claim(later / L"a.jpg", Collision::Overwrite).path, b = run.claim(later2 / L"a.jpg", Collision::Overwrite).path;
    CHECK(b == later2 / L"a.jpg");
    fs::create_directories(later);
    const CollisionTarget first = run.reclaim(a, Collision::Overwrite);
    touch(first.path);
    const CollisionTarget second = run.reclaim(b, Collision::Overwrite);
    CHECK(!first.replace && !second.replace && !second.skip && !fs::exists(second.path));
    // another folder's file of the same name is nobody's
    CHECK(run.claim(dir(L"twice_no") / L"a.jpg", Collision::Overwrite).path.filename() == L"a.jpg");
}

void test_library_name() {
    const fs::path out = dir(L"library");
    const fs::path mine = out / L"a.jpg";
    touch(mine);
    const auto original = [mine](const fs::path& p) { return p == mine; };
    for (const Collision rule : {Collision::NewName, Collision::Overwrite}) {
        Fake f;
        const PhotoRef p = photo(dir(L"library/in") / L"a.arw");
        auto items = prepare(handed({p}), into(out, rule), f.sources());
        RunNames run(original);
        decide_names(items, run);
        if (rule == Collision::NewName)
            CHECK(items[0].failed.empty() && name_of(items[0]) == L"a-2.jpg");
        else
            CHECK(items[0].failed == tr(Str::ErrorExportIsPhoto));
    }
    fs::remove(mine);   // a library photo whose file is gone: its name is still taken
    RunNames run(original);
    CHECK(run.claim(mine, Collision::NewName).path == out / L"a-2.jpg");
}

void test_names_run_out() {
    std::vector<BatchItem> items(2);
    items[0].path = dir(L"full") / L"a.jpg";
    items[1].path = dir(L"full") / L"b.jpg";
    RunNames run([](const fs::path& p) { return p.filename().wstring().starts_with(L"a"); });
    const auto skip = decide_names(items, run);
    CHECK(skip.size() == 2 && !items[0].failed.empty() && items[1].failed.empty());
}

void test_numbers() {
    // charge_values: 4240 x 2832, not resized: 18 B/px
    const auto charge = [](int w, int h, int out_w, int out_h) { return batch_charge(w, h, {w, h}, {out_w, out_h}); };
    CHECK(charge(4240, 2832, 4240, 2832) == 4240ull * 2832 * 18);
    CHECK(charge(4240, 2832, 2048, 1368) == 4240ull * 2832 * 18);                          // long edge 2048: the input side is larger
    CHECK(charge(4240, 2832, 8480, 5664) == 4240ull * 2832 * 12 + 8480ull * 5664 * 18);    // 200 %: the output side
    CHECK(charge(11656, 8742, 11656, 8742) == 11656ull * 8742 * 18);                       // 100 MP: no overflow
    CHECK(charge(30000, 20000, 60000, 40000) == 600'000'000ull * 12 + 2'400'000'000ull * 18);
    // M3: turned or cropped at Original size is not resized; a crop made larger counts from the crop
    CHECK(batch_charge(7008, 4672, {4672, 7008}, {4672, 7008}) == 7008ull * 4672 * 18);
    CHECK(batch_charge(4240, 2832, {2000, 1000}, {2000, 1000}) == 4240ull * 2832 * 18);
    CHECK(batch_charge(4240, 2832, {2000, 1000}, {8000, 4000}) == 2000ull * 1000 * 12 + 8000ull * 4000 * 18);
    // seconds_left
    CHECK(!batch_seconds_left(4, 100, 5));
    CHECK(batch_seconds_left(10, 100, 5) == 45.0);
    // left_excludes_waiting: 2 s of work, 60 s held back, 3 s of work
    const std::chrono::steady_clock::time_point t0{};
    BusyClock busy(t0);
    busy.sample(t0 + std::chrono::seconds(2), true);
    busy.sample(t0 + std::chrono::seconds(40), true);
    busy.sample(t0 + std::chrono::seconds(62), false);
    busy.sample(t0 + std::chrono::seconds(65), false);
    CHECK(busy.seconds() == 5.0);
}

constexpr uint64_t kMib = uint64_t(1) << 20, kGib = uint64_t(1) << 30;

void test_pc_workers() {   // R11: by hardware threads
    const std::pair<unsigned, int> cases[] = {{0, 2}, {1, 2}, {2, 2}, {4, 2}, {5, 3}, {8, 6}, {10, 8}, {12, 8}, {24, 8}, {64, 8}, {128, 8}, {~0u, 8}};   // 0: not known
    for (const auto& [threads, decoders] : cases) CHECK_EQ(batch_decoders(threads), decoders);
    CHECK(batch_writers(ImageFormat::Jpeg, 8) == 2 && batch_writers(ImageFormat::Tiff, 8) == 2 && batch_writers(ImageFormat::Png, 8) == 8);
    CHECK(batch_writers(ImageFormat::Png, 2) == 2);
}

// Photos of `charge` in flight at one time while the PC keeps offering `room`: the most there can be. In a real run the bytes taken are gone from the
// free memory too, so a PC short of it gets fewer (down to about half)
int in_flight(uint64_t charge, int most, uint64_t room) {
    int n = 0;
    while (n < 100 && batch_admits(charge * uint64_t(n), n, charge, most, room)) ++n;
    return n;
}

void test_pc_memory() {   // R10: RAM of 8, 16, 32 and 64 GB
    const auto free = [](uint64_t ram, uint64_t ram_free) { return batch_memory_room({ram * kGib, ram_free * kGib, 100 * kGib}, 0); };
    CHECK(free(8, 4) == 2 * kGib && free(16, 10) == 8 * kGib && free(32, 20) == 16 * kGib && free(64, 50) == 42 * kGib);
    CHECK(free(8, 2) == 0 && free(8, 1) == 0 && free(64, 7) == 0);              // Windows' and the other programs' part is never taken
    CHECK(batch_memory_room({32 * kGib, 20 * kGib, 5 * kGib}, 0) == 3 * kGib);   // RAM enough, but no page file to commit it
    CHECK(batch_memory_room({32 * kGib, 20 * kGib, kGib}, 0) == 0 && batch_memory_room({}, 0) == 0);
    // the pipeline still to come is taken off the commit limit, never off the RAM
    CHECK(batch_memory_room({32 * kGib, 20 * kGib, 10 * kGib}, 6 * kGib) == 2 * kGib && batch_memory_room({32 * kGib, 20 * kGib, 7 * kGib}, 6 * kGib) == 0);
    CHECK(batch_memory_room({32 * kGib, 20 * kGib, 100 * kGib}, 6 * kGib) == 16 * kGib);
    const uint64_t mp12 = 4240ull * 2832 * 18, mp33 = 7008ull * 4672 * 18, mp51 = 8256ull * 6192 * 18;
    CHECK(in_flight(mp12, 5, free(8, 4)) == 5 && in_flight(mp33, 5, free(8, 4)) == 3 && in_flight(mp51, 5, free(8, 4)) == 2);
    CHECK(in_flight(mp12, 11, free(16, 10)) == 11 && in_flight(mp33, 11, free(16, 10)) == 11 && in_flight(mp51, 11, free(16, 10)) == 9);
    CHECK(in_flight(mp51, 11, free(32, 20)) == 11 && in_flight(mp51, 11, free(64, 50)) == 11);   // more would only wait for the GPU
    CHECK(in_flight(mp51, 11, 0) == 1 && in_flight(250'000'000ull * 18, 11, free(8, 4)) == 1);   // one always goes
}

void test_batch_gpu_limit() {   // R9: a quarter of the budget stays free
    CHECK(batch_gpu_limit(12 * kGib, 0, {}) == 9 * kGib && batch_gpu_limit(24 * kGib, 0, {}) == 18 * kGib && batch_gpu_limit(4 * kGib, 0, {}) == 3 * kGib);
    CHECK(batch_gpu_limit(kGib, 0, {}) == 512 * kMib);   // never less than 512 MiB
    CHECK(batch_gpu_limit(1, 0, {}) == 0 && batch_gpu_limit(0, 0, {}) == 0);
    // Task 5: what the other programs hold of the 12 GiB card; the driver's budget does not show it. Not known: the budget alone
    const uint64_t this_pc = 11316 * kMib, card = 12 * kGib;
    const auto limit = [&](std::optional<uint64_t> others) { return batch_gpu_limit(this_pc, card, others) / kMib; };
    CHECK(limit({}) == 8487 && limit(0) == 8487);
    CHECK(limit(4 * kGib) == 6826 && limit(8 * kGib) == 3413 && limit(11 * kGib) == 512);
    CHECK(limit(card - 512 * kMib) == 0 && limit(card) == 0 && limit(card + kGib) == 0 && limit(~uint64_t(0)) == 0);
    CHECK(batch_gpu_limit(8 * kGib, card, 4 * kGib) == 6 * kGib);   // a budget that did go down
    // beside a 12 MP photo on screen (2.3 GiB): which photos get a pipeline of their own
    enum Look { Plain, NoMist, Mist };
    const auto own = [](uint64_t mp, Look look, uint64_t most) {
        RenderSettings s = app_default_settings();
        s.sharpen = {}, s.scene = {}, s.edit = {};
        if (look != Plain) s.scene.dehaze = 30;
        if (look == Mist) s.enlarger_mist.active = true;
        return 2355 * kMib + batch_gpu_bytes(mp * 1'000'000, s) <= most;
    };
    const uint64_t alone = batch_gpu_limit(this_pc, card, 2258 * kMib), gib8 = batch_gpu_limit(8 * kGib, 8 * kGib, 0), gib24 = batch_gpu_limit(24 * kGib, 24 * kGib, 0);
    CHECK(own(24, Mist, alone) && !own(33, Mist, alone) && own(33, NoMist, alone) && own(40, Plain, alone) && !own(51, NoMist, alone));
    CHECK(!own(12, NoMist, batch_gpu_limit(4 * kGib, 4 * kGib, 0)) && own(12, Mist, gib8) && !own(33, NoMist, gib8) && own(51, Mist, gib24));
    const uint64_t resolve = batch_gpu_limit(this_pc, card, 6 * kGib);   // another program with much of the card
    CHECK(own(12, Plain, resolve) && !own(24, Mist, resolve) && !own(33, NoMist, resolve));
}

void test_stop_ends_prepare() {
    Fake f;
    const fs::path d = dir(L"stop");
    std::vector<PhotoRef> v;
    for (int i = 0; i < 5; ++i) v.push_back(photo(d / (std::to_wstring(i) + L".arw")));
    std::atomic<bool> stop{false};
    std::vector<size_t> seen;
    const auto items = prepare_batch(handed(v), into(dir(L"stop/out")), f.sources(), stop, [&](size_t done) {
        seen.push_back(done);
        if (done == 3) stop = true;
    });
    CHECK(items.size() == 3 && f.record_calls == 3 && seen == std::vector<size_t>({1, 2, 3}));
}

}  // namespace

int main() {
    const QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    g_dir = normal_path(fs::path(tmp.path().toStdWString()));
    test_settings_as_open();
    test_open_photo_as_shown();
    test_copy_own_record();
    test_failures();
    test_header_only_for_date();
    test_seq_runs_over_failures();
    test_run_mates();
    test_disk_clash_rules();
    test_reclaim_after_new_file();
    test_same_folder_spelled_twice();
    test_library_name();
    test_names_run_out();
    test_numbers();
    test_pc_workers();
    test_pc_memory();
    test_batch_gpu_limit();
    test_stop_ends_prepare();
    return check_result();
}
