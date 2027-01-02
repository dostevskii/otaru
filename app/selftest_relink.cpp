#include <QCoreApplication>
#include <QDateTime>
#include <QImage>
#include <QLockFile>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/film_store.hpp"
#include "app/folder_index.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/metadata_panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/relink_dialog.hpp"
#include "app/relink.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/standard_store.hpp"
#include "app/strings.hpp"
#include "app/thumb_strip.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kNameA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kNameB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kNameC = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kNameD = "Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A record as text with what names the file left out (the key fields and the write count)
std::string sig_of(const PhotoRecord& r) {
    Json j = record_json(r);
    for (const char* k : {"path", "size", "mtime_ms", "rev"}) j.erase(k);
    return j.dump();
}

struct Why {
    std::string s;
    void operator()(const std::string& part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
    void operator()(const char* part, bool ok) { (*this)(std::string(part), ok); }
};

bool same_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }

std::wstring lower(const fs::path& p) { return QString::fromStdWString(p.wstring()).toLower().toStdWString(); }

// What the stand-in reader says about a file, by its name (the same for the Index-ahead and for the relink's header reads)
struct Shot {
    std::string time, subsec = "250", make, model;
    int w = 6000, h = 4000;
};

raw::RawHeader header_of(const Shot& s) {
    raw::RawHeader h;
    h.info.make = s.make;
    h.info.model = s.model;
    h.info.width = s.w;
    h.info.height = s.h;
    const auto add = [&](uint16_t id, const std::string& text) {
        raw::ExifTag t;
        t.ifd0 = false;
        t.id = id;
        t.type = 2;
        t.count = uint32_t(text.size() + 1);
        t.raw.assign(text.begin(), text.end());
        t.raw.push_back(0);
        h.exif.push_back(std::move(t));
    };
    add(0x9003, s.time);
    add(0x9291, s.subsec);
    return h;
}

struct Fake {
    std::mutex mu;
    std::map<std::wstring, int> reads;   // the lower-case path -> how often the reader was asked
    std::atomic<int> delay_ms{0};
    std::set<std::wstring> failing;      // lower-case file names that cannot be read
    std::map<std::wstring, int> slow;    // lower-case file name -> extra ms its read takes
    std::map<std::wstring, Shot> by_name, by_path;   // plan 28 task 5: what the reader says of a file by its lower-case name or full path (the path wins)
    std::vector<std::wstring> read_paths() {         // the lower-case paths asked since the last reset, each once
        const std::lock_guard lk(mu);
        std::vector<std::wstring> v;
        for (const auto& [k, n] : reads) v.push_back(k);
        return v;
    }
    void reset() {
        const std::lock_guard lk(mu);
        reads.clear();
    }
    int count_of(const fs::path& p) {
        const std::lock_guard lk(mu);
        const auto it = reads.find(lower(p));
        return it == reads.end() ? 0 : it->second;
    }
    int total() {
        const std::lock_guard lk(mu);
        int n = 0;
        for (const auto& [k, v] : reads) n += v;
        return n;
    }
    raw::RawHeader read(const fs::path& p) {
        {
            const std::lock_guard lk(mu);
            ++reads[lower(p)];
        }
        if (const int d = delay_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(d));
        const std::wstring name = lower(p.filename());
        int extra = 0;
        {
            const std::lock_guard lk(mu);
            if (const auto sl = slow.find(name); sl != slow.end()) extra = sl->second;
        }
        if (extra) std::this_thread::sleep_for(std::chrono::milliseconds(extra));
        {
            const std::lock_guard lk(mu);
            if (failing.contains(name)) throw std::runtime_error("cannot read");
            if (const auto it = by_path.find(lower(p)); it != by_path.end()) return header_of(it->second);
            if (const auto it = by_name.find(name); it != by_name.end()) return header_of(it->second);
        }
        Shot s;
        if (name == QString::fromUtf8(kNameA).toLower().toStdWString()) s = {"2026:11:05 10:00:01", "100", "Canon", "EOS 6D Mark II", 6240, 4160};
        else if (name == QString::fromUtf8(kNameB).toLower().toStdWString()) s = {"2026:11:05 10:00:02", "200", "Nikon", "Z 6_2", 6048, 4024};
        else if (name == QString::fromUtf8(kNameC).toLower().toStdWString()) s = {"2026:11:05 10:00:03", "300", "Sony", "ILCE-7M4", 7008, 4672};
        else if (name == QString::fromUtf8(kNameD).toLower().toStdWString()) s = {"2026:11:05 10:00:04", "400", "Nikon", "Z 7_2", 8256, 5504};
        else if (name.starts_with(L"img_") && name.size() == 12) {   // img_nnnn.jpg: the big catalog's synthetic photos
            const int n = std::stoi(std::string(name.begin() + 4, name.begin() + 8));
            s = {QDateTime(QDate(2026, 11, 6), QTime(0, 0)).addSecs(n).toString(QStringLiteral("yyyy:MM:dd HH:mm:ss")).toStdString(), "000", "Synth", "Big", 16, 12};
        } else {
            throw std::runtime_error("not a stand-in photo");
        }
        return header_of(s);
    }
};

// A record as the plan's test asks: three steps, a mask, a rating; start_meta on the record
PhotoRecord synth_record(const PhotoRef& p, double base, int rating) {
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
    r.start.masks = {m};
    r.start_meta = {rating, Flag::None, Label::None};
    RenderSettings s = r.start;
    s.auto_exposure = false;
    for (int i = 0; i < 3; ++i) {
        s.exposure_ev = base + 0.1 * i;
        r.steps.push_back({"exposure_ev", s, false, {}, 0, r.start_meta});
    }
    r.position = 3;
    return r;
}

}  // namespace

// --selftest-relink <CC0 folder> --data-dir <d> (plan 28 task 3): the window's relink. <CC0 folder> is read only: four of its photos are copied into
// <stem>-files\photos\trip (the build tree); the stand-in header reader (by file name) is the window's index_reader, so the idle index-ahead and the relink's header
// reads go through the same fake. The "Explorer" is the test renaming its own copies' folder.
// - index_ahead_waits / _yields / _fills: no batch while the input is 1 s old or the sort's index runs; a batch yields within 1 s to an import, a heavy drag, a
//   relink; every photo gets its entry, each read once, the grid's turn and picks stay, a file that cannot be read is tried once;
// - relink_core: four photos relinked: the list, History, rating, keywords, collection and the virtual copy follow; "Relinked 4 photos";
// - no_relink_step / older_undo_in_window: no journal group; Ctrl+Z in the grid is the paste of B (at its new path); Ctrl+Y brings it back; no record under the old key;
// - same_picture_window / caches_follow / open_photo / caches_rebuilt_when_changed / reopen_finishes / file_changed_keeps_edits / no_photo_file_touched;
// - big: 3,708 small photos relinked: the UI thread's longest gap.
// Exit 0 when every check passes, else 1.
int selftest_relink(const Options& o) {
    const bool design = o.selftest == "relink_design";   // plan 28 task 5: --selftest-relink-design --pictures <dir>: the window lines' pictures (5_<name>_<en|ko>_<dark|light>.png), then stop
    if (o.data_dir.empty() || o.photo.empty() || (design && o.pictures.empty())) {
        print_line("selftest-relink: usage error: --selftest-relink[-design] <CC0 folder> --data-dir <d>" + std::string(design ? " --pictures <dir>" : ""), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), files = normal_path(parent / (stem + L"-files"));
    const fs::path big_cat = normal_path(parent / (stem + L"-big.otaru")), big_files = normal_path(parent / (stem + L"-bigfiles"));
    const fs::path scn_cat = normal_path(parent / (stem + L"-scn.otaru"));   // plan 28 task 5: the catalog of the window lines (its photos are under `files`)
    const fs::path trip = files / L"photos" / L"trip", moved = files / L"photos" / L"moved" / L"trip", moved2 = files / L"photos" / L"moved2" / L"trip",
                   moved3 = files / L"photos" / L"moved3" / L"trip", moved4 = files / L"photos" / L"moved4" / L"trip";
    const char* const names[4] = {kNameA, kNameB, kNameC, kNameD};
    for (const char* n : names)
        if (!fs::is_regular_file(cc0 / n)) {
            print_line(std::string("selftest-relink: not a CC0 sample: ") + n, o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& c : {a, big_cat, scn_cat})
            if (const std::string why = catalog_dir_refusal(c, root, args); !why.empty()) {
                print_line("selftest-relink: data-dir refused: " + why, o.report);
                return 1;
            }
        if (!wide(files).starts_with(wide(root)) || !wide(big_files).starts_with(wide(root))) {
            print_line("selftest-relink: the photo folders are not under the build tree", o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        clean_data_dir(big_cat, root);
        clean_data_dir(scn_cat, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(files, ec);
        fs::remove_all(big_files, ec);
    };
    tidy();
    {
        std::error_code ec;
        fs::create_directories(trip, ec);
        for (const char* n : names) fs::copy_file(cc0 / n, trip / n, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            print_line("selftest-relink: cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(800);
    std::string line = "selftest-relink:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") + std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-relink: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };

    Fake fake;
    bool use_fake = true;
    std::atomic<int64_t> idle{0};   // the "ms since the last input" the window sees: 0 = just now
    size_t errors = 0;
    std::wstring last_error;   // the last text on_load_error got
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    std::vector<FrameTimes> seen;
    std::optional<MainWindow::NewCollectionAnswer> new_answer;
    std::wstring opened_status;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->show_copy_dialog = [](CopyDialog&) { return true; };
        n->ask_new_collection = [&](bool) { return new_answer; };
        if (use_fake) n->index_reader = [&fake](const fs::path& p) { return fake.read(p); };   // the real_header line runs without it
        n->idle_clock = [&idle] { return idle.load(); };
        n->on_load_error = [&](const std::wstring& m) {
            ++errors;
            last_error = m;
            print_line("selftest-relink: load error: " + narrow(m), o.report);
        };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        opened_status = n->status();   // what open_catalog said (the window's later work may replace it)
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->close();
        const bool ok = w->closed() && !w->catalog();
        guard.reset();
        w.reset();
        return ok;
    };
    const auto first_frame = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        if (w->mode() == Mode::Grid || w->mode() == Mode::Compare) {
            settle(80);
            return true;
        }
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto cell_strip = [&] { return w->mode() == Mode::Grid ? w->grid() : w->filmstrip(); };
    const auto click = [&](size_t i) { click_cell_of(cell_strip(), i); };
    const auto open_at = [&](size_t i) {
        click(i);
        return loaded();
    };
    const auto pick = [&](const std::vector<size_t>& idx) {
        for (size_t k = 0; k < idx.size(); ++k) click_cell_of(cell_strip(), idx[k], k == 0 ? Qt::NoModifier : Qt::ControlModifier);
        if (!idx.empty()) loaded();
        settle(60);
    };
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto index_of = [&](const fs::path& p, uint32_t copy = 0) -> size_t {   // the cell of the file's name (any folder): the shown list's position (sorted, filtered)
        const auto& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path.filename() == p.filename() && v[i].copy == copy) return i;
        return size_t(-1);
    };
    const auto ref_named = [&](const char* n, uint32_t copy = 0) {   // the catalog's entry of the file's name
        for (const PhotoRef& p : cat())
            if (p.path.filename() == fs::path(n).filename() && p.copy == copy) return p;
        return PhotoRef{};
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto sig = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? sig_of(*r) : std::string("none");
    };
    const auto steps_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? r->steps.size() : size_t(-1);
    };
    const auto idle_for = [&](int64_t ms, const std::function<void()>& f) {
        idle = ms;
        f();
        idle = 0;
    };
    // every catalog master has its index entry (the idle batches read them; the clock says "long idle" meanwhile)
    const auto fill_index = [&] {
        idle = 10'000;
        const auto all_indexed = [&] {
            return std::all_of(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.copy != 0 || w->folder_index().get(p).has_value(); });
        };
        const bool ok = pump_until(
            [&] {
                if (!w->index_ahead_running()) w->index_ahead_tick();
                return all_indexed() && !w->index_ahead_running();
            },
            Clock::now() + std::chrono::seconds(120));
        idle = 0;
        return ok;
    };
    const auto file_state = [&](const fs::path& f) {
        std::error_code ec;
        return std::format("{}:{}:{}", fs::file_size(f, ec), fs::last_write_time(f, ec).time_since_epoch().count(), fnv1a64(bytes_of(f)));
    };
    const auto count_text = [&](size_t n) { return qtr(n == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(n)); };
    const auto relinked_text = [&](size_t n) { return qtr(Str::StatusRelinked).arg(count_text(n)).toStdWString(); };
    const auto names_of = [&](const std::vector<PhotoRef>& v) {
        std::string s;
        for (const PhotoRef& p : v) s += u8(p.path.filename()) + "#" + std::to_string(p.copy) + ";";
        return s;
    };
    // the catalog's state as a text that does not say where the files are: the list's names, every record's sig, the journal, the metadata, the collection
    const auto state_text = [&] {
        std::string s = names_of(cat());
        for (const PhotoRef& p : cat()) s += sig(p) + "|";
        s += std::format("journal {} {}", w->journal()->size(), w->journal()->position());
        for (const PhotoRef& p : cat())
            if (p.copy == 0) {
                std::string kw;
                for (const std::wstring& k : w->metadata().get(p.path).keywords) kw += narrow(k) + ",";
                s += " kw " + kw;
            }
        for (const Collection& c : w->collections().list()) s += std::format(" coll {} {}", narrow(c.name), c.photos.size());
        return s;
    };
    // a relink the way the window's entry will ask it: the missing photos (their index entries), the files found under `to_root`, plan_relink, the copies, run_relink
    struct Ran {
        bool done = false;
        size_t moved = 0;
        std::vector<RelinkSkip> skipped;
        std::vector<PhotoRef> from_list;
    };
    const auto relink_folder = [&](const fs::path& to_root, bool wait = true) {
        Ran r;
        std::vector<MissingPhoto> missing;
        for (const PhotoRef& p : cat())
            if (p.copy == 0) {
                std::error_code ec;
                if (!fs::exists(p.path, ec)) missing.push_back({p, w->folder_index().get(p)});
            }
        std::vector<RelinkCandidate> candidates;
        const std::atomic<bool> stop{false};
        for (const PhotoRef& f : scan_photos(to_root, true, stop)) {
            RelinkCandidate c;
            c.file = f;
            candidates.push_back(c);
        }
        const RelinkPlan plan = plan_relink(missing, candidates, w->relink_reader(), stop);
        std::vector<RelinkPair> pairs = with_copy_pairs(plan.found, cat());
        auto st = std::make_shared<Ran>();
        w->run_relink(pairs, [st](size_t moved, const std::vector<RelinkSkip>& skipped) {
            st->done = true;
            st->moved = moved;
            st->skipped = skipped;
        });
        if (wait) pump_until([&] { return st->done; }, Clock::now() + std::chrono::seconds(300));
        settle(100);
        return *st;
    };
    const auto rename_folder = [&](const fs::path& from, const fs::path& to) {
        std::error_code ec;
        fs::create_directories(to.parent_path(), ec);
        // Explorer's rename fails while a file inside is open: the window's film-thumbnail decodes and the like end within seconds
        pump_until(
            [&] {
                ec.clear();
                fs::rename(from, to, ec);
                return !ec;
            },
            Clock::now() + std::chrono::seconds(30));
        if (ec) print_line("selftest-relink: rename failed: " + ec.message() + " held=" + std::to_string(w ? w->loader()->held().size() : 0), o.report);
        return !ec;
    };
    // another program sets a listed file's time 2 h on: as the rename above it fails ("Permission denied") while the window reads the file (a decode
    // opens it share-read only, e.g. the open photo's neighbour read ahead), so it is tried again until that read ends
    const auto later_time = [&](const fs::path& f) {
        std::error_code ec;
        const fs::file_time_type t = fs::last_write_time(f, ec) + std::chrono::hours(2);
        if (ec) return false;
        int tries = 0;
        pump_until(
            [&] {
                ++tries;
                ec.clear();
                fs::last_write_time(f, t, ec);
                return !ec;
            },
            Clock::now() + std::chrono::seconds(30));
        if (tries > 1) print_line(std::format("selftest-relink: {} busy, its time set after {} tries ({})", u8(f.filename()), tries, ec ? ec.message() : "ok"), o.report);
        return !ec;
    };
    // the files of the photo folder as the test knows them: file name -> state (a folder rename keeps the comparison; updated where the test changes a file itself)
    std::map<std::wstring, std::string> expect;
    const auto remember_files = [&](const fs::path& dir) {
        expect.clear();
        for (const char* n : names) expect[wide(fs::path(n))] = file_state(dir / n);
    };
    const auto files_untouched = [&](const fs::path& dir) {
        std::set<std::wstring> on_disk;
        std::error_code lec;
        for (fs::directory_iterator it(dir, lec), end; !lec && it != end; it.increment(lec)) on_disk.insert(wide(it->path().filename()));
        std::set<std::wstring> known;
        for (const auto& [k, v] : expect) known.insert(k);
        if (on_disk != known) return false;
        for (const auto& [k, v] : expect)
            if (file_state(dir / k) != v) return false;
        return true;
    };

    // ---- the catalog with the four photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-relink: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->import_files({trip / kNameA, trip / kNameB, trip / kNameC, trip / kNameD});
    loaded();
    if (cat().size() != 4) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    remember_files(trip);
    w->set_mode(Mode::Grid);
    settle(200);
    const PhotoRef A0 = ref_named(kNameA), B0 = ref_named(kNameB), C0 = ref_named(kNameC), D0 = ref_named(kNameD);
    const fs::path edits_dir = w->edits()->dir();

    // ---- index_ahead_waits
    {
        Why why;
        const int before = fake.total();
        idle_for(1000, [&] { w->index_ahead_tick(); });   // the last input was 1 s ago
        why("idle_1s", !w->index_ahead_running() && fake.total() == before);
        QMenu* sort_menu = menu_titled(*w, qtr(Str::MenuSort));
        QAction* by_time = action_texted(sort_menu, qtr(Str::ActSortTime));
        QAction* by_name = action_texted(sort_menu, qtr(Str::ActSortName));
        why("sort_menu", by_time && by_name);
        fake.delay_ms = 50;   // the sort's reads are in flight while the tick is asked
        if (by_time) by_time->trigger();   // the sort by time reads the index first (start_index)
        why("sort_started", pump_until([&] { return w->folder_index().busy() || fake.total() > before; }, Clock::now() + std::chrono::seconds(5)));
        const bool sorted_index_running = w->folder_index().busy();
        why("sort_in_flight", sorted_index_running);
        idle_for(10'000, [&] { w->index_ahead_tick(); });
        why("not_during_sort", !w->index_ahead_running());
        pump_until([&] { return !w->folder_index().busy() && w->status().find(L"Reading") == std::wstring::npos; }, Clock::now() + std::chrono::seconds(60));
        fake.delay_ms = 0;
        settle(100);
        if (by_name) by_name->trigger();
        settle(100);
        check("index_ahead_waits", why.s.empty(), why.s);
    }
    // the sort made the entries of the four photos: forget them so the next lines have photos to read
    // (the folder index keeps shards; a new window of the same catalog would still have them): the lines below use the new paths' entries instead

    // ---- prepare: the records, rating, keyword, collection, the virtual copy, the paste (the last library step)
    PhotoRef Cc = C0;
    {
        Why why;
        w->edits()->save(synth_record(A0, 0.1, 3));
        w->edits()->save(synth_record(B0, 0.3, 0));
        w->edits()->flush();
        settle(100);
        // keywords on A
        pick({index_of(trip / kNameA)});
        MetadataPanel* panel = w->metadata_panel();
        QLineEdit* kw = panel ? panel->keyword_edit() : nullptr;
        if (kw) {
            kw->setFocus(Qt::OtherFocusReason);
            kw->setText(QStringLiteral("Kyoto"));
            send_key(*w, Qt::Key_Return);
            settle(100);
        }
        why("keyword", w->metadata().get(A0.path).keywords.size() == 1);
        if (kw) kw->clearFocus();   // the keys below go to the grid and the window, not into the box
        // the collection "Best" with A
        new_answer = MainWindow::NewCollectionAnswer{L"Best", false};
        w->new_collection();
        uint64_t best = 0;
        for (const Collection& c : w->collections().list())
            if (c.name == L"Best") best = c.id;
        pick({index_of(trip / kNameA)});
        w->add_to_collection(best);
        why("collection", best != 0 && w->collections().find(best) && w->collections().find(best)->photos.size() == 1);
        // A's virtual copy
        w->set_mode(Mode::Develop);
        open_at(index_of(trip / kNameA));
        press(Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        w->edits()->flush();
        w->set_mode(Mode::Grid);
        settle(100);
        why("copy", cat().size() == 5 && ref_named(kNameA, 1).copy == 1);
        check("prepare", why.s.empty(), why.s);
    }
    // ---- index_ahead_yields (the readers are slow; the four photos have no entry yet except what the sort made: only photos without one are read)
    // the entries the sort made are for the folder `trip`; the lines below read the photos at their new place in the next folders, so the yields line uses a fresh copy folder
    {
        Why why;
        const fs::path extra = files / L"photos" / L"extra";
        std::error_code ec;
        fs::create_directories(extra, ec);
        constexpr int kExtra = 8;   // enough that photos are still unread after the batches that yielded
        std::vector<fs::path> extra_files;
        for (int i = 0; i < kExtra; ++i) {
            extra_files.push_back(extra / std::format("IMG_{:04d}.JPG", i));
            fs::copy_file(trip / kNameD, extra_files.back(), fs::copy_options::overwrite_existing, ec);
        }
        w->import_files(extra_files);
        settle(100);
        fake.delay_ms = 200;
        const auto busy_off = [&] { return pump_until([&] { return !w->folder_index().busy(); }, Clock::now() + std::chrono::seconds(1)); };
        const auto started = [&] {
            idle = 10'000;
            w->index_ahead_tick();
            idle = 0;
            return w->index_ahead_running() && pump_until([&] { return w->folder_index().busy(); }, Clock::now() + std::chrono::seconds(2));
        };
        why("start1", started());
        w->set_import_running(true);   // (1) the import's copy
        why("import_yields", busy_off() && !w->index_ahead_running());
        w->set_import_running(false);
        why("start2", started());
        w->drag_for_test = true;       // (2) a heavy drag
        why("drag_yields", busy_off() && !w->index_ahead_running());
        w->drag_for_test = false;
        why("start3", started());
        RelinkPair none{A0, PhotoRef{L"Z:\\nowhere\\none.CR2", 1, 1}};   // (3) a relink starts (the pair is skipped: its file is not there)
        bool ran = false;
        size_t skipped_n = 99;
        w->run_relink({none}, [&](size_t, const std::vector<RelinkSkip>& s) { ran = true; skipped_n = s.size(); });
        why("relink_yields", ran && busy_off() && !w->index_ahead_running());
        // one original skipped, none relinked: both numbers count originals
        why("skipped_unit", skipped_n == 1 && w->status() == relinked_text(0) + L" " + qtr(Str::StatusRelinkSkipped).arg(1).toStdWString());
        fake.delay_ms = 0;
        // the rest of the photos go into the next batches: every extra photo gets its entry, none was read twice
        why("rest_next_batch", fill_index());
        bool once = true;
        for (const fs::path& f : extra_files) once = once && fake.count_of(f) == 1;
        why("read_once", once);
        // I2: a batch in flight (the reads are slow), then the sort by time: its foreground read replaces the batch and the batch's watch must not cancel it
        std::vector<fs::path> sort_files;
        for (int i = 0; i < 4; ++i) {
            sort_files.push_back(extra / std::format("IMG_{:04d}.JPG", 1000 + i));   // a name the stand-in reader knows
            fs::copy_file(trip / kNameD, sort_files.back(), fs::copy_options::overwrite_existing, ec);
        }
        w->import_files(sort_files);
        settle(100);
        fake.delay_ms = 200;
        size_t unread = 0;
        for (const PhotoRef& p : cat())
            if (p.copy == 0 && !w->folder_index().get(p)) ++unread;
        why("unread_left", unread >= 2);
        why("start4", started());
        QMenu* sort_menu = menu_titled(*w, qtr(Str::MenuSort));
        QAction* by_time = action_texted(sort_menu, qtr(Str::ActSortTime));
        QAction* by_name = action_texted(sort_menu, qtr(Str::ActSortName));
        why("sort_menu", by_time && by_name);
        if (by_time) by_time->trigger();
        const bool sorted = pump_until([&] { return !w->folder_index().busy() && w->status().find(L"Reading") == std::wstring::npos; }, Clock::now() + std::chrono::seconds(60));
        settle(300);   // the watch (100 ms) has had its turns
        bool all_read = true;
        for (const PhotoRef& p : cat())
            if (p.copy == 0 && !w->folder_index().get(p)) all_read = false;
        why("sort_finished", sorted);
        why("sort_all_read", all_read);
        why("sort_batch_ended", !w->index_ahead_running());
        const std::vector<PhotoRef>& shown = w->source().photos;   // by capture time: the stand-in times grow with the file name's order of the originals, the extras' are later
        why("sort_by_time", !shown.empty() && shown.back().path.parent_path().filename() == L"extra");
        if (by_name) by_name->trigger();
        settle(100);
        fake.delay_ms = 0;
        for (const fs::path& f : sort_files) extra_files.push_back(f);
        check("index_ahead_yields", why.s.empty(), why.s);
        // the extra photos leave the catalog again (a library step is not wanted in the journal here: removed through the store the window shows)
        for (const fs::path& f : extra_files) fs::remove(f, ec);
    }
    // ---- index_ahead_fills: the four photos have entries (the sort made them or the batches did); a photo that cannot be read is tried once
    {
        Why why;
        const size_t current0 = w->current();
        const std::vector<size_t> picked0 = w->grid()->selection().indices();
        fake.failing.insert(QString::fromUtf8(kNameD).toLower().toStdWString());
        const fs::path tried_probe = trip / kNameD;
        const int d_before = fake.count_of(tried_probe);
        why("filled", pump_until(   // batches until a tick finds nothing more to read (the unreadable file is tried once, then left)
                          [&] {
                              idle = 10'000;
                              w->index_ahead_tick();
                              idle = 0;
                              return !w->index_ahead_running() && !w->folder_index().busy();
                          },
                          Clock::now() + std::chrono::seconds(60)));
        const int d_reads = fake.count_of(tried_probe) - d_before;
        for (const PhotoRef& p : cat())
            if (p.copy == 0 && p.path.filename() != kNameD && same_id(p, p)) why("entry", w->folder_index().get(p).has_value() || p.path.parent_path() != trip);
        why("grid_turn_and_picks", w->current() == current0 && w->grid()->selection().indices() == picked0);
        fake.failing.clear();
        check("index_ahead_fills", why.s.empty() && d_reads <= 1, why.s + (d_reads > 1 ? " tried_twice" : ""));
        w->folder_index().want({D0}, true);   // D's entry now, as the Info card does
        pump_until([&] { return !w->folder_index().busy(); }, Clock::now() + std::chrono::seconds(10));
    }
    // the four extra photos are only files here; the catalog list after the prepare still has them: take them out through the catalog's own list
    {
        std::vector<PhotoRef> extra_photos;
        for (const PhotoRef& p : cat())
            if (p.path.parent_path().filename() == L"extra") extra_photos.push_back(p);
        if (!extra_photos.empty()) {
            // a Remove from Catalog would add a journal step (not wanted before the relink's comparison): the list is cut through select + the catalog's save
            w->set_confirm_remove(false);
            w->show_box = [](QMessageBox& m) {
                for (QAbstractButton* btn : m.buttons())
                    if (btn->text() == qtr(Str::Ok)) btn->click();
            };
            std::vector<size_t> idx;
            for (const PhotoRef& e : extra_photos) idx.push_back(index_of(e.path));
            w->set_mode(Mode::Grid);
            pick(idx);
            press(Qt::Key_Delete);
            settle(100);
        }
    }
    {   // C's settings pasted onto B: the newest library step (after the removal above, which may have added one of its own)
        Why why;
        w->set_mode(Mode::Develop);
        open_at(index_of(trip / kNameC));
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        w->edits()->flush();
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the mask as it is, no window
        w->set_mode(Mode::Grid);
        settle(100);
        pick({index_of(trip / kNameB)});
        press(Qt::CTRL | Qt::Key_V);
        w->edits()->flush();
        settle(100);
        why("paste", steps_of(ref_named(kNameB)) == 4 && w->journal()->to_undo() && w->journal()->to_undo()->kind == "paste");
        check("paste", why.s.empty(), std::format("B steps {} top {} status {} cells {}", steps_of(ref_named(kNameB)), w->journal()->to_undo() ? w->journal()->to_undo()->kind : std::string("none"), narrow(w->status()), w->grid()->selection().indices().size()));
        Cc = ref_named(kNameC);
    }
    // caches of A: the film thumbnail is planted under A's key (its decode is counted below); the Standard Preview is made by a REAL render: A is opened in Develop
    // and the saved picture is waited for as gui_ux3's `standard` check does (its tag is the shown settings')
    FilmStore film_files(w->catalog()->previews_dir() / L"film");
    const auto film_key_of = [&](const PhotoRef& p) {
        RenderSettings s = current_settings(*record(p));
        const int ae = thumb_exposure(s, w->thumb_ae());
        return film_key(photo_id(p), s, ae, engine_stamp(), w->output_gamut());
    };
    bool std_made = false;
    std::string opened;   // what the open did, printed when the picture never comes
    {
        Thumb t;
        t.width = 32, t.height = 24, t.bgra.assign(size_t(32) * 24 * 4, 200);
        film_files.write(film_key_of(A0), t);
        pump_until([&] { return w->grid()->cache().has_film(photo_key(A0)); }, Clock::now() + std::chrono::seconds(60));
        const auto ran = [&] {   // the Load ran, shown or not
            const std::vector<FrameTimes> log = w->renderer()->frames();
            return std::any_of(log.begin(), log.end(), [&](const FrameTimes& f) { return f.generation == w->generation() && f.kind == JobKind::Load; });
        };
        const fs::path had = w->standard_store() ? w->standard_store()->find(photo_id(A0)) : fs::path();
        click(index_of(trip / kNameA));   // in Grid: its film render ends before the window shows it, and Develop shows it by a View alone
        const bool in_grid = pump_until(ran, Clock::now() + std::chrono::seconds(60));
        settle(200);
        w->set_mode(Mode::Develop);
        opened = std::format("loaded_in_grid={} had={} photo={} frames=", in_grid, had.filename().string(), utf8_of(wide(w->photo().filename())));
        for (const FrameTimes& f : w->renderer()->frames())
            if (f.generation == w->generation()) opened += std::format("{}:{}x{} ", int(f.kind), f.canvas_w, f.canvas_h);
        const std::string want = film_key_hex(standard_tag(photo_id(A0), w->settings(), w->output_gamut(), engine_stamp()));
        std_made = pump_until(
            [&] {
                const fs::path f = w->standard_store() ? w->standard_store()->find(photo_id(A0)) : fs::path();
                const std::string n = f.filename().string();
                return !f.empty() && n.size() > 33 && n.substr(17, 16) == want;
            },
            Clock::now() + std::chrono::seconds(90));
        w->set_mode(Mode::Grid);
        settle(200);
    }
    const int decodes0 = w->film_decode_count();
    const fs::path film_old_file = film_files.path_of(film_key_of(A0));   // A's record is gone after the relink: what the old names were is kept now
    const std::string grid_thumb_old = photo_key(A0) + ".jpg";
    pump_until([&] { return fs::exists(w->catalog()->previews_dir() / grid_thumb_old); }, Clock::now() + std::chrono::seconds(30));
    print_line("selftest-relink: saved picture: " + opened, o.report);
    check("caches_made", std_made && fs::exists(film_old_file),
          std::format("{} {}film={} thumb={} library_busy={} index_busy={}", std_made ? "film file" : "standard picture of the render", opened, w->grid()->cache().has_film(photo_key(A0)),
                      fs::exists(w->catalog()->previews_dir() / grid_thumb_old), w->library_busy(), w->folder_index().busy()));
    const std::string names_before = names_of(cat());
    const std::string state_before = state_text();
    const size_t journal_size0 = w->journal()->size();
    const int journal_pos0 = int(w->journal()->position());
    const LibraryGroup* top0 = w->journal()->to_undo();
    const uint64_t top_id0 = top0 ? top0->id : 0;
    const std::string top_kind0 = top0 ? top0->kind : std::string();
    const std::string sigA0 = sig(A0), sigB0 = sig(B0), sigC0 = sig(Cc), sigD0 = sig(D0), sigA1 = sig(ref_named(kNameA, 1));
    const uint64_t seed_A0 = record(A0) ? record(A0)->start.grain_seed : 0;
    const size_t steps_A0 = steps_of(A0), steps_B0 = steps_of(B0);

    // C is the open photo (Develop's History in memory while the relink runs)
    w->set_mode(Mode::Grid);
    open_at(index_of(trip / kNameC));
    pick({index_of(trip / kNameB), index_of(trip / kNameD)});   // a selection that must survive
    const size_t current_before = w->current();
    const bool index_ok = fill_index();

    // ---- relink_core
    Ran r1;
    {
        Why why;
        remember_files(trip);   // the files as they are BEFORE the relink (a rename of the folder keeps names, bytes and times)
        if (!rename_folder(trip, moved)) why("rename", false);
        const PhotoRef A_old = A0;
        r1 = relink_folder(moved);
        why("moved4", r1.done && r1.moved == 4 && r1.skipped.empty());
        why("list_new_paths", cat().size() == 5 && std::all_of(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.path.parent_path() == moved; }));
        if (!why.s.empty()) {
            std::string l;
            for (const PhotoRef& p : cat()) l += u8(p.path) + ";";
            print_line("selftest-relink: list now " + l + " moved=" + u8(moved) + " status=" + narrow(w->status()), o.report);
        }
        why("order", names_of(cat()) == names_before);
        const PhotoRef A1 = ref_named(kNameA), B1 = ref_named(kNameB), C1 = ref_named(kNameC), D1 = ref_named(kNameD);
        why("history", sig(A1) == sigA0 && sig(B1) == sigB0 && sig(C1) == sigC0 && sig(D1) == sigD0 && sig(ref_named(kNameA, 1)) == sigA1);
        why("old_keys_gone", !record(A_old) && !record(B0) && !fs::exists(edits_dir / (photo_key(A_old) + ".json")) && !fs::exists(edits_dir / (photo_key(B0) + ".json")));
        why("rating", record(A1) && record(A1)->start_meta.rating == 3);
        why("keyword", w->metadata().get(A1.path).keywords.size() == 1 && w->metadata().get(A0.path).keywords.empty());
        bool member = false;
        for (const Collection& c : w->collections().list())
            if (c.name == L"Best") member = c.photos.size() == 1 && c.photos[0] == A1.path;
        why("collection", member);
        why("copy_follows", ref_named(kNameA, 1).path == A1.path && record(ref_named(kNameA, 1)).has_value());
        why("info_line", w->status() == relinked_text(4));
        why("state", state_text() == state_before);   // the list's names, every record, the journal, the keywords and the collections: all but the paths are as before
        why("photo_files", files_untouched(moved));
        check("relink_core", why.s.empty() && index_ok, why.s + (index_ok ? "" : " index"));
    }
    const std::string state_after1 = state_text();
    // ---- no_relink_step / older_undo_in_window
    {
        Why why;
        why("journal_same", w->journal()->size() == journal_size0 && int(w->journal()->position()) == journal_pos0);
        const LibraryGroup* top = w->journal()->to_undo();
        why("undo_is_paste", top && top->id == top_id0 && top->kind == top_kind0);
        check("no_relink_step", why.s.empty(), why.s);
    }
    {
        Why why;
        w->set_mode(Mode::Grid);
        const PhotoRef B1 = ref_named(kNameB);
        const size_t steps_before = steps_of(B1);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        const bool undone = steps_of(B1) == steps_before - 1 || (record(B1) && record(B1)->position == steps_before - 1);
        why("undone", undone);
        if (!undone) {   // a flake shows which cause it was: refused as busy (status), another top step, or the record itself
            const LibraryGroup* now_top = w->journal()->to_undo();
            why.s += " [status=" + narrow(w->status()) + " top_kind=" + (now_top ? now_top->kind : std::string("none")) +
                     " top_id=" + (now_top ? std::to_string(now_top->id) : std::string("none")) + " steps_before=" + std::to_string(steps_before) +
                     " steps_now=" + std::to_string(steps_of(B1)) + "]";
        }
        why("list_still_new", cat().size() == 5 && cat()[2].path.parent_path() == moved);
        why("no_old_key_file", !fs::exists(edits_dir / (photo_key(B0) + ".json")));
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redone", steps_of(B1) == steps_before && sig(B1) == sigB0);
        check("older_undo_in_window", why.s.empty(), why.s);
    }
    // ---- same_picture_window
    {
        Why why;
        w->set_mode(Mode::Develop);
        open_at(index_of(moved / kNameA));
        const PhotoRef A1 = ref_named(kNameA);
        why("exposure_and_steps", record(A1) && record(A1)->steps.size() == steps_A0 && w->history().steps() == steps_A0);
        why("grain_seed", record(A1) && record(A1)->start.grain_seed == seed_A0 && w->settings().grain_seed == seed_A0);
        why("exposure", std::abs(w->settings().exposure_ev - current_settings(*record(A1)).exposure_ev) < 1e-9);
        w->set_mode(Mode::Grid);
        settle(100);
        check("same_picture_window", why.s.empty(), why.s);
    }
    // ---- caches_follow
    {
        Why why;
        const PhotoRef A1 = ref_named(kNameA);
        why("film_file_moved", fs::exists(film_files.path_of(film_key_of(A1))) && !fs::exists(film_old_file));
        const fs::path std_new = w->standard_store()->find(photo_id(A1));
        why("standard_moved", !std_new.empty() && w->standard_store()->find(photo_id(A0)).empty());
        // the saved picture is SHOWN first when A is opened at its new path (gui_ux3's `standard` check: a Preview frame before the Load, one saved read used)
        w->set_mode(Mode::Develop);
        open_at(index_of(moved / kNameC));   // another photo first, so A is opened from the store and not held
        const uint64_t reads0 = w->loader()->saved_reads();
        w->show_index(index_of(moved / kNameA));
        const uint64_t g = w->generation();
        const bool got_preview = pump_until([&] { return first_frame(g, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
        why("preview_shown_first", got_preview && w->loader()->saved_reads() == reads0 + 1);
        pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        w->set_mode(Mode::Grid);
        settle(100);
        why("grid_thumb_moved", fs::exists(w->catalog()->previews_dir() / (photo_key(A1) + ".jpg")) && !fs::exists(w->catalog()->previews_dir() / grid_thumb_old));
        why("film_in_grid", pump_until([&] { return w->grid()->cache().has_film(photo_key(A1)); }, Clock::now() + std::chrono::seconds(60)));
        why("no_decode", w->film_decode_count() == decodes0);
        check("caches_follow", why.s.empty(), why.s);
    }
    // ---- open_photo: A open (Develop), a step held in memory, the folder renamed again
    Ran r2;
    {
        Why why;
        w->set_mode(Mode::Develop);
        open_at(index_of(moved / kNameA));
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.9; });   // no flush: the step is the open photo's own, in memory and in the write queue
        const size_t steps_open = w->history().steps();
        const PhotoRef A_old = ref_named(kNameA);
        fill_index();
        remember_files(moved);   // before this relink (A's file is as the test left it)
        if (!rename_folder(moved, moved2)) why("rename", false);
        r2 = relink_folder(moved2);
        const PhotoRef A2 = ref_named(kNameA);
        why("moved4", r2.done && r2.moved == 4 && r2.skipped.empty());
        why("open_again", w->current() == index_of(moved2 / kNameA) && w->source().photos[w->current()] == A2);
        why("step_in_record", record(A2) && record(A2)->steps.size() == steps_open && steps_open == steps_A0 + 1 && !record(A_old));
        why("history_shown", w->history().steps() == steps_open && std::abs(w->settings().exposure_ev - 0.9) < 1e-9);
        why("photo_files", files_untouched(moved2));
        check("open_photo", why.s.empty(), why.s);
        w->set_mode(Mode::Grid);
    }
    // ---- caches_rebuilt_when_changed: A's file changed (bytes added, another time) between the folder rename and the relink
    {
        Why why;
        open_at(index_of(moved2 / kNameD));   // A is not the open photo: its film thumbnail is a decode of the file
        const PhotoRef A_old = ref_named(kNameA);
        const size_t steps_a = steps_of(A_old);
        const fs::path a_grid_thumb = w->catalog()->previews_dir() / (photo_key(A_old) + ".jpg");
        pump_until([&] { return fs::exists(a_grid_thumb); }, Clock::now() + std::chrono::seconds(20));
        const bool had_thumb = fs::exists(a_grid_thumb);
        fill_index();
        const int decodes_before = w->film_decode_count();
        if (!rename_folder(moved2, moved3)) why("rename", false);
        {
            std::ofstream out(moved3 / kNameA, std::ios::binary | std::ios::app);   // another program wrote the file
            out << "metadata";
        }
        std::error_code ec;
        fs::last_write_time(moved3 / kNameA, fs::last_write_time(moved3 / kNameA, ec) + std::chrono::hours(1), ec);
        remember_files(moved3);
        const Ran r3 = relink_folder(moved3);
        const PhotoRef A3 = ref_named(kNameA);
        why("moved4", r3.done && r3.moved == 4 && r3.skipped.empty());
        why("history", record(A3) && record(A3)->steps.size() == steps_a && !record(A_old));
        why("rebuilt", pump_until([&] { return w->grid()->cache().has_film(photo_key(A3)) && w->film_decode_count() == decodes_before + 1; }, Clock::now() + std::chrono::seconds(90)));
        why("old_cache_stays", had_thumb && fs::exists(a_grid_thumb));   // the picture of the old file version stays (R13 N6)
        why("photo_files", files_untouched(moved3));
        check("caches_rebuilt_when_changed", why.s.empty(), why.s);
    }
    // ---- file_changed_keeps_edits (R15): B's time changed by another program; D has no record
    {
        Why why;
        const PhotoRef B3 = ref_named(kNameB), D3 = ref_named(kNameD);
        const size_t steps_b = steps_of(B3);
        const std::string sig_b = sig(B3);
        why("set_time_b", later_time(moved3 / kNameB));
        why("set_time_d", later_time(moved3 / kNameD));
        remember_files(moved3);
        const size_t files_in_edits = std::distance(fs::directory_iterator(edits_dir), fs::directory_iterator{});
        open_at(index_of(moved3 / kNameB));
        const PhotoRef B4 = ref_named(kNameB);
        why("b_new_key", B4.mtime_ms != B3.mtime_ms && record(B4) && !record(B3));
        why("b_history", steps_of(B4) == steps_b && sig(B4) == sig_b);
        why("b_info", QString::fromStdWString(w->status()).contains(QStringLiteral("file changed"), Qt::CaseInsensitive));
        const size_t files_after_b = std::distance(fs::directory_iterator(edits_dir), fs::directory_iterator{});
        open_at(index_of(moved3 / kNameD));
        const PhotoRef D4 = ref_named(kNameD);
        why("d_listed_new", D4.mtime_ms != D3.mtime_ms);
        w->edits()->flush();
        const size_t files_after_d = std::distance(fs::directory_iterator(edits_dir), fs::directory_iterator{});
        why("d_no_record_file", !record(D4) && files_after_d == files_after_b && files_after_b == files_in_edits);
        why("photo_files", files_untouched(moved3));
        check("file_changed_keeps_edits", why.s.empty(), why.s);
    }
    // ---- file_changed_partial (re-review New 2): A's time changed and its copy's record cannot be read: A's record moves to the new key and the list
    // follows it (the copy's file stays under the old key, the info line says why); before, the list kept the old key and A opened as unedited
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->edits()->flush();
        const PhotoRef A0 = ref_named(kNameA), A0c = ref_named(kNameA, 1);
        const size_t steps_a = steps_of(A0);
        const fs::path copy_file = edits_dir / (photo_key(A0c) + ".json");
        const bool copy_had = fs::exists(copy_file);
        std::string copy_bytes;
        if (copy_had) {
            std::ifstream in(copy_file, std::ios::binary);
            copy_bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        std::ofstream(copy_file, std::ios::binary | std::ios::trunc) << "{broken";
        why("set_time_a", later_time(moved3 / kNameA));
        remember_files(moved3);
        open_at(index_of(moved3 / kNameA));
        w->edits()->flush();
        const PhotoRef A1 = ref_named(kNameA), A1c = ref_named(kNameA, 1);
        why("list_followed", A1.mtime_ms != A0.mtime_ms && A1c.mtime_ms == A1.mtime_ms);
        why("a_moved", record(A1) && steps_of(A1) == steps_a && !fs::exists(edits_dir / (photo_key(A0) + ".json")));
        why("said", QString::fromStdWString(w->status()).startsWith(QString::fromStdWString(std::wstring(tr(Str::ErrorEditsSave))).left(8)));
        // the copy's record put back and moved as the test's own repair, so the lines below see the scene as it was
        if (copy_had) {
            std::ofstream(copy_file, std::ios::binary | std::ios::trunc) << copy_bytes;
            try {
                w->edits()->rekey(A0c, A1c);
            } catch (const std::exception& e) {
                why("repair:" + std::string(e.what()), false);
            }
        } else {
            fs::remove(copy_file);
        }
        why("photo_files", files_untouched(moved3));
        check("file_changed_partial", why.s.empty(), why.s);
    }
    // ---- collection_shown (M1): a collection is shown, its photo open and picked; the folder is renamed and relinked: the photo reopens, the pick stays
    {
        Why why;
        uint64_t best = 0;
        for (const Collection& c : w->collections().list())
            if (c.name == L"Best") best = c.id;
        const fs::path moved5 = files / L"photos" / L"moved5" / L"trip";
        w->set_mode(Mode::Grid);
        w->show_collection(best);
        settle(200);
        why("shown", w->source_key() == "c:" + std::to_string(best) && !w->source().photos.empty());
        if (!w->source().photos.empty()) {
            open_at(0);
            const std::string name_open = u8(w->source().photos[w->current()].path.filename());
            const size_t picked_n = w->grid()->selection().count();
            fill_index();
            if (!rename_folder(moved3, moved5)) why("rename", false);
            const Ran rc = relink_folder(moved5);
            why("moved", rc.done && rc.moved == 4);
            settle(200);
            why("still_shown", w->source_key() == "c:" + std::to_string(best) && !w->source().photos.empty());
            if (!w->source().photos.empty()) {
                why("open_again", w->current() < w->source().photos.size() && w->source().photos[w->current()].path.parent_path() == moved5 &&
                                      u8(w->source().photos[w->current()].path.filename()) == name_open);
                why("pick_kept", w->grid()->selection().count() == picked_n && picked_n > 0);
            }
            if (!rename_folder(moved5, moved3)) why("rename_back", false);
            relink_folder(moved3);
        }
        w->show_catalog_photos();   // the catalog again
        settle(200);
        why("files", files_untouched(moved3));
        check("collection_shown", why.s.empty(), why.s);
    }
    // ---- reopen_finishes: the relink stops after stage 3; the next open finishes it
    {
        Why why;
        w->set_mode(Mode::Grid);
        open_at(index_of(moved3 / kNameC));
        fill_index();
        const std::string expect_state = state_text();
        if (!rename_folder(moved3, moved4)) why("rename", false);
        w->relink_crash = [](int stage) {
            if (stage == 3) throw std::runtime_error("crash");
        };
        const Ran r4 = relink_folder(moved4);
        why("crashed", r4.done && r4.moved == 0 && w->status() == std::wstring(tr(Str::StatusRelinkNotFinished)));
        why("intent_there", fs::exists(w->catalog()->library_dir() / L"relink.json"));
        {   // final review I3: the finish tried once more failed too (the hook throws again): no record and no step under a key the relink is moving, until the next open
            const PhotoRef open_old = w->source().photos[w->current()];   // the list did not move: the old key
            const size_t groups = w->journal()->size(), pos = w->journal()->position();
            w->set_meta(MetaChange{5, std::nullopt, std::nullopt});
            const bool rating_refused = w->status() == std::wstring(tr(Str::StatusRelinkNotFinished));
            press(Qt::CTRL | Qt::Key_Z);
            w->edits()->flush();
            why("stuck_refused", rating_refused && w->status() == std::wstring(tr(Str::StatusRelinkNotFinished)) && w->journal()->size() == groups &&
                                     w->journal()->position() == pos && !fs::exists(edits_dir / (photo_key(open_old) + ".json")));
        }
        const size_t errors_before = errors;   // the stuck list's files are gone: opening them says so (by design); counted back after the close below
        {   // re-review New 1: looking goes on while stuck (only writes are refused), and a source never half-opens (strip, current, open photo together)
            // the list's files are gone (renamed away before the stuck run): a photo's load fails and closes it (photo() empty, by design); a half-open
            // source would keep the old photo open beside another current cell
            const auto coherent = [&] {
                return w->current() < w->source().photos.size() && (w->photo().empty() || w->photo() == w->source().photos[w->current()].path);
            };
            const size_t other = w->current() == 0 ? 1 : 0;
            w->show_index(other);
            settle(200);
            why(std::format("stuck_browse[cur={} other={} photo={} status={}]", w->current(), other, u8(w->photo().filename()), narrow(w->status())),
                w->current() == other && coherent());
            uint64_t best = 0;
            for (const Collection& c : w->collections().list())
                if (c.name == L"Best") best = c.id;
            w->show_collection(best);
            settle(200);
            why("stuck_collection", w->source_key() == "c:" + std::to_string(best) && coherent());
            w->show_missing_photos();
            settle(200);
            why("stuck_missing_row", w->source_key() == std::string(kMissingSourceKey));
            w->show_catalog_photos();
            settle(200);
            why("stuck_catalog_row", w->source().photos.size() == 5 && coherent());
        }
        // re-review minor: the same catalog opened again (Open Recent) tries the finish there (the test hook is the run's, not the open's: it finishes)
        const bool same_open = w->open_catalog(w->catalog()->dir(), false);
        why("same_reopen", same_open && w->status() == std::wstring(tr(Str::StatusRelinkFinished)) && !fs::exists(w->catalog()->library_dir() / L"relink.json"));
        const bool closed = close();
        errors = errors_before;
        const std::string up = start(a, false);
        why("reopened", closed && up.empty());
        if (up.empty()) {
            pump_until([&] { return !w->missing_checking(); }, Clock::now() + std::chrono::seconds(20));
            why("info_line", opened_status != std::wstring(tr(Str::StatusRelinkNotFinished)));   // finished above: nothing left to finish
            why("intent_gone", !fs::exists(w->catalog()->library_dir() / L"relink.json"));
            why("list_new", cat().size() == 5 && std::all_of(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.path.parent_path() == moved4; }));
            why("same_as_core_end", state_text() == expect_state);
            why("missing_empty", w->missing().empty());
            remember_files(moved4);
        }
        check("reopen_finishes", why.s.empty(), why.s);
    }
    // ---- missing set: the photo folder renamed away, the catalog opened again: every master is missing, found by the check thread
    {
        Why why;
        const size_t errors_before = errors;   // the first photo's file is gone: opening it says so (by design, not a load error of the app)
        const bool closed = close();
        const bool renamed = rename_folder(moved4, files / L"photos" / L"gone" / L"trip");
        const std::string up = start(a, false);
        why("opened", closed && renamed && up.empty());
        if (up.empty()) {
            why("checked", pump_until([&] { return !w->missing_checking(); }, Clock::now() + std::chrono::seconds(20)));
            why("four_missing", w->missing().size() == 4);
            why("not_read_by_index_ahead", [&] {
                const int n = fake.total();
                idle_for(10'000, [&] { w->index_ahead_tick(); });
                return !w->index_ahead_running() && fake.total() == n;
            }());
        }
        rename_folder(files / L"photos" / L"gone" / L"trip", moved4);
        errors = errors_before;
        check("missing_set", why.s.empty(), why.s);
    }
    close();
    // no_photo_file_touched: after all lines the four files are the ones the test changed, nothing else in the folder
    {
        check("no_photo_file_touched", files_untouched(moved4), "state");
    }

    // ---- plan 32 task 2: photos listed as missing (size 0, time 0; rated, labelled, edited, one with a copy) whose files are there again. Their folder is
    // opened, imported, or they are opened from the catalog's list: the records follow each way. Then one of them changes while it is open, changes back,
    // and one whose record cannot be read keeps its place in the list.
    {
        const fs::path back = normal_path(files / L"photos" / L"back");
        const std::vector<const char*> three{kNameB, kNameC, kNameD};
        std::error_code ec;
        fs::create_directories(back, ec);
        for (const char* n : three) {
            fs::copy_file(cc0 / n, back / n, fs::copy_options::overwrite_existing, ec);
            fs::last_write_time(back / n, fs::last_write_time(back / n, ec), ec);   // MinGW writes whole seconds: now this time can be put back exactly
        }
        const auto zero = [&](const char* n, uint32_t copy = 0) {
            PhotoRef p{back / n, 0, 0};
            p.copy = copy;
            return p;
        };
        const std::vector<PhotoRef> refs{zero(kNameB), zero(kNameC), zero(kNameD), zero(kNameD, 1)};
        const fs::path back_edits = scn_cat / L"edits";
        const auto open_zero = [&] {   // the catalog made anew on the disk, then opened by the window
            clean_data_dir(scn_cat, root);
            {
                const std::unique_ptr<Catalog> c = Catalog::open(scn_cat, true);
                EditStore e(c->edits_dir());
                for (const PhotoRef& p : refs) {
                    PhotoRecord r = synth_record(p, 0.2, 3);
                    r.start_meta.label = Label::Red;
                    for (HistoryStep& s : r.steps) s.meta = r.start_meta;
                    e.save(std::move(r));
                }
                e.flush();
                c->add_photos(refs);
            }
            return start(scn_cat, false).empty();
        };
        const auto on_disk = [&](const PhotoRef& p) {
            PhotoRef r = photo_ref(p.path);
            r.copy = p.copy;
            return r;
        };
        const auto has = [](const std::vector<PhotoRef>& v, const PhotoRef& p) { return std::find(v.begin(), v.end(), p) != v.end(); };
        const auto shown_rating = [&](const PhotoRef& p) {   // what the cell shows (read in the background)
            const std::string key = photo_key(p);
            pump_until([&] { return w->edited_marks()->meta(key).has_value(); }, Clock::now() + std::chrono::seconds(10));
            return w->edited_marks()->meta(key).value_or(PhotoMeta{});
        };
        const auto followed = [&](Why& why, const PhotoRef& was) {
            const std::string at = u8(was.path.filename()).substr(0, 9) + "#" + std::to_string(was.copy);
            const PhotoRef now = on_disk(was);
            const auto r = record(now);
            why(at + "_listed", has(cat(), now) && has(w->source().photos, now));
            why(at + "_record", r && r->steps.size() == 3 && current_settings(*r).exposure_ev == 0.2 + 0.1 * 2);
            why(at + "_cell", shown_rating(now) == PhotoMeta{3, Flag::None, Label::Red} && w->edited_marks()->get(photo_key(now)) == std::optional<bool>(true));
            why(at + "_old_gone", !fs::exists(back_edits / (photo_key(was) + ".json")));
        };
        const auto set_time = [&](const char* n, fs::file_time_type t) {   // as later_time: tried again while the window reads the file
            std::error_code tec;
            return pump_until(
                [&] {
                    tec.clear();
                    fs::last_write_time(back / n, t, tec);
                    return !tec;
                },
                Clock::now() + std::chrono::seconds(30));
        };
        {
            Why why;
            why("up", open_zero());
            w->open_folder(back);
            loaded();
            for (const PhotoRef& p : refs) followed(why, p);
            open_at(index_of(kNameC));
            why("settings", w->settings().exposure_ev == 0.2 + 0.1 * 2);
            check("folder_open_keeps_rating", why.s.empty(), why.s);
        }
        {   // C is open and edited in the window while another program changes it (and D); the folder is opened again
            Why why;
            const PhotoRef C0 = on_disk(zero(kNameC)), D0 = on_disk(zero(kNameD));
            const fs::file_time_type c_time = fs::last_write_time(back / kNameC, ec);
            edit("contrast", [](RenderSettings& s) { s.edit.contrast = 21; });
            why("time", set_time(kNameC, c_time + std::chrono::hours(2)) && later_time(back / kNameD));
            w->open_folder(back);
            loaded();
            w->edits()->flush();
            const PhotoRef C1 = on_disk(zero(kNameC)), D1 = on_disk(zero(kNameD));
            const auto r = record(C1);
            why("c_all_steps", C1.mtime_ms != C0.mtime_ms && r && r->steps.size() == 4 && current_settings(*r).edit.contrast == 21);
            why("c_nothing_left", !fs::exists(back_edits / (photo_key(C0) + ".json")));
            why("d", D1.mtime_ms != D0.mtime_ms && record(D1) && record(on_disk(zero(kNameD, 1))) && !fs::exists(back_edits / (photo_key(D0) + ".json")));
            // a rating given now, then the file is as it was before: the cell shows the new rating, and Ctrl+Z takes that step back
            open_at(index_of(kNameC));
            w->set_meta(MetaChange{5, std::nullopt, std::nullopt});
            w->edits()->flush();
            const auto rated = record(C1);
            why("rated", rated && current_meta(*rated).rating == 5);
            why("time_back", set_time(kNameC, c_time));
            w->open_folder(back);
            loaded();
            const auto r_back = record(C0);
            why(std::format("c_back[same_key={} record={} shown={} left={}]", on_disk(zero(kNameC)) == C0, r_back ? current_meta(*r_back).rating : -1, shown_rating(C0).rating,
                            fs::exists(back_edits / (photo_key(C1) + ".json"))),
                r_back && current_meta(*r_back).rating == 5 && shown_rating(C0).rating == 5 && !fs::exists(back_edits / (photo_key(C1) + ".json")));
            w->set_mode(Mode::Grid);
            settle(100);
            press(Qt::CTRL | Qt::Key_Z);
            w->edits()->flush();
            const auto undone = record(C0);
            why(std::format("undo[status={}]", narrow(w->status())), undone && current_meta(*undone).rating == 3 && shown_rating(C0).rating == 3);
            check("folder_open_again", why.s.empty(), why.s);
        }
        {   // C's record cannot be read: C keeps the list's old values (its record is not left behind), B follows, the info line says why
            Why why;
            w->set_mode(Mode::Develop);
            open_at(index_of(kNameD));
            const PhotoRef B0 = on_disk(zero(kNameB)), C0 = on_disk(zero(kNameC));
            const fs::path c_file = back_edits / (photo_key(C0) + ".json");
            std::ofstream(c_file, std::ios::binary | std::ios::trunc) << "{broken";
            why("time", later_time(back / kNameB) && later_time(back / kNameC));
            w->open_folder(back);
            why("said", QString::fromStdWString(w->status()).startsWith(QString::fromStdWString(std::wstring(tr(Str::ErrorEditsSave))).left(8)));
            loaded();
            const PhotoRef B1 = on_disk(zero(kNameB)), C1 = on_disk(zero(kNameC));
            why("b", B1.mtime_ms != B0.mtime_ms && has(cat(), B1) && record(B1) && shown_rating(B1).rating == 3);
            why("c_stays", C1.mtime_ms != C0.mtime_ms && has(cat(), C0) && has(w->source().photos, C0) && !has(cat(), C1) && bytes_of(c_file) == "{broken");
            check("folder_open_one_unreadable", why.s.empty(), why.s);
            close();
        }
        {
            Why why;
            why("up", open_zero());
            w->import_folder(back);
            loaded();
            for (const PhotoRef& p : refs) followed(why, p);
            check("import_keeps_rating", why.s.empty(), why.s);
            close();
        }
        {
            Why why;
            why("up", open_zero());
            for (const PhotoRef& p : refs) {
                open_at(index_of(p.path.filename(), p.copy));
                followed(why, p);
            }
            check("catalog_open_as_before", why.s.empty(), why.s);
            close();
        }
        {   // D's copy came back with older values than its master's (an undo of its removal), in the shown source too. New Collection with D: while the copy's
            // record is locked the list keeps them (its edits stay in view); then the record follows, and the list, the source and the cell with it.
            Why why;
            clean_data_dir(scn_cat, root);
            const PhotoRef stale = zero(kNameD, 1);
            const std::vector<PhotoRef> masters{on_disk(zero(kNameB)), on_disk(zero(kNameD))};
            {
                const std::unique_ptr<Catalog> c = Catalog::open(scn_cat, true);
                EditStore e(c->edits_dir());
                for (const PhotoRef& p : {masters[0], masters[1], stale}) {
                    PhotoRecord r = synth_record(p, 0.2, 3);
                    r.start_meta.label = Label::Red;
                    for (HistoryStep& s : r.steps) s.meta = r.start_meta;
                    e.save(std::move(r));
                }
                e.flush();
                c->add_photos(masters);
                c->add_photos({stale});
            }
            why("up", start(scn_cat, false).empty() && has(cat(), stale) && has(w->source().photos, stale));
            w->set_mode(Mode::Grid);
            settle(200);
            pick({index_of(kNameD)});
            const std::vector<size_t> picked = w->grid()->selection().indices();
            {
                QLockFile other(QString::fromStdWString((back_edits / (photo_key(stale) + ".json.lock")).wstring()));
                why("lock", other.tryLock(0));
                new_answer = MainWindow::NewCollectionAnswer{L"Held", true};
                w->new_collection();
                why("held", has(cat(), stale) && has(w->source().photos, stale) && record(stale));
            }
            new_answer = MainWindow::NewCollectionAnswer{L"Freed", true};
            w->new_collection();
            new_answer.reset();
            followed(why, stale);
            why("still_picked", picked.size() == 1 && w->grid()->selection().indices() == picked);
            check("returned_copy_shown", why.s.empty(), why.s);
            close();
        }
        clean_data_dir(scn_cat, root);   // the lines below make their own
    }

    // ---- plan 32 task 2, the worker: an open or import with more changed files than kFollowInline. `go` run and waited for: the window's longest gap, what the bar said
    struct Watched {
        double ms = 0, gap = 0;
        bool ended = false, bar = false;
        std::wstring text;
    };
    const auto watched = [&](const std::function<void()>& go, const std::function<void()>& meanwhile = {}) {
        Watched r;
        settle(300);
        const Clock::time_point t = Clock::now();
        Clock::time_point last = t;
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        const auto lap = [&] {
            const Clock::time_point now = Clock::now();
            r.gap = std::max(r.gap, ms_of(now - last));
            last = now;
        };
        QObject::connect(&tick, &QTimer::timeout, [&] {
            lap();
            if (w->strip_card()->busy() && w->strip_card()->busy_fraction() > 0) r.bar = true, r.text = w->strip_card()->busy_text();
        });
        tick.start(10);
        go();
        bool asked = false;
        r.ended = pump_until(
            [&] {
                if (meanwhile && !asked && w->strip_card()->busy_fraction() > 0.2) {
                    asked = true;
                    meanwhile();
                }
                return !w->library_busy() && !w->reject_while_busy(false);   // also the turn between the worker's end and the window's part
            },
            Clock::now() + std::chrono::seconds(240));
        r.ms = ms_of(Clock::now() - t);
        settle(200);
        lap();
        return r;
    };
    {
        const size_t errors_before = errors;   // text files: no picture
        const fs::path many = normal_path(files / L"photos" / L"many"), aside = normal_path(files / L"photos" / L"many_aside");
        const fs::path many_edits = scn_cat / L"edits";
        constexpr size_t kMany = kMac ? 400 : 40;   // a Mac follows 40 in 0.1 s: over before the bar
        std::error_code ec;
        fs::remove_all(many, ec);
        fs::remove_all(aside, ec);
        fs::create_directories(many, ec);
        for (size_t i = 0; i < kMany; ++i) std::ofstream(many / std::format("IMG_{:04d}.JPG", i), std::ios::binary) << "photo of many " << i;
        const auto all_later = [&] {
            bool ok = true;
            for (size_t i = 0; i < kMany; ++i) ok = later_time(many / std::format("IMG_{:04d}.JPG", i)) && ok;
            return ok;
        };
        const auto rating = [&](const PhotoRef& p) {
            const auto r = record(p);
            return r ? current_meta(*r).rating : -1;
        };
        const auto now_of = [&](size_t i) { return photo_ref(many / std::format("IMG_{:04d}.JPG", i)); };
        const auto all_follow = [&](size_t but = size_t(-1)) {   // the list, the source and the records at the files' values; nothing at another key
            size_t n = 0;
            for (size_t i = 0; i < kMany; ++i) {
                const PhotoRef p = now_of(i);
                if (i != but && std::ranges::count(cat(), p) == 1 && std::ranges::count(w->source().photos, p) == 1 && rating(p) >= 3) ++n;
            }
            w->edits()->flush();
            const auto files_n = std::count_if(fs::directory_iterator(many_edits), fs::directory_iterator{}, [](const fs::directory_entry& e) { return e.path().extension() == L".json"; });
            return n == kMany - (but < kMany ? 1 : 0) && size_t(files_n) == kMany;
        };
        Why why;
        clean_data_dir(scn_cat, root);
        why("up", start(scn_cat, true).empty());
        w->open_folder(many);
        settle(300);
        why("listed", cat().size() == kMany);
        for (const PhotoRef& p : cat()) w->edits()->save(synth_record(p, 0.2, 3));
        w->edits()->flush();
        w->open_folder(many);   // the records as an open finds them
        w->set_mode(Mode::Grid);
        settle(200);
        {   // the open photo (3) among the changed ones, rated just before; one record (7) cannot be read; the catalog cannot be switched meanwhile
            click(3);
            settle(100);
            const PhotoRef open0 = now_of(3), broken0 = now_of(7);
            w->set_meta(MetaChange{5, std::nullopt, std::nullopt});
            w->edits()->flush();
            why("rated", rating(open0) == 5);
            const std::string good = bytes_of(many_edits / (photo_key(broken0) + ".json"));
            std::ofstream(many_edits / (photo_key(broken0) + ".json"), std::ios::binary | std::ios::trunc) << "{broken";
            why("times", all_later());
            bool refused = false;
            const Watched r = watched([&] { w->open_folder(many); },
                                      [&] {
                                          w->set_meta(MetaChange{1, std::nullopt, std::nullopt});
                                          refused = !w->open_catalog(big_cat, true) && !w->catalog()->dir().empty() && w->journal()->size() == 1;
                                      });
            print_line(std::format("selftest-relink: perf: follow_many photos={} ms={:.1f} gap_ms={:.1f} bar={}", kMany, r.ms, r.gap, narrow(r.text)), o.report);
            why("ended", r.ended);
#ifdef NDEBUG
            why("gap", r.gap < 100.0);
#endif
            why("bar", r.bar && r.text.find(L"/ " + std::to_wstring(kMany)) != std::wstring::npos);
            why("refused", refused);
            why("followed", all_follow(7) && rating(now_of(3)) == 5 && !record(open0));
            why("broken_stays", std::ranges::count(cat(), broken0) == 1 && bytes_of(many_edits / (photo_key(broken0) + ".json")) == "{broken");
            why("said", QString::fromStdWString(w->status()).startsWith(QString::fromStdWString(std::wstring(tr(Str::ErrorEditsSave))).left(8)));
            press(Qt::CTRL | Qt::Key_Z);   // the rating given before the files changed
            w->edits()->flush();
            why("undo", rating(now_of(3)) == 3);
            std::ofstream(many_edits / (photo_key(broken0) + ".json"), std::ios::binary | std::ios::trunc) << good;
            w->open_folder(many);   // one file: at once
            why("broken_follows_later", !w->library_busy() && all_follow());
            check("follow_many", why.s.empty(), why.s);
        }
        {   // the folder goes away while the records follow
            Why gone;
            gone("times", all_later());
            std::error_code rec;
            const Watched r = watched([&] { w->import_folder(many); }, [&] { fs::rename(many, aside, rec); });
            gone("ended", r.ended && !rec && fs::exists(aside) && !fs::exists(many));
            gone("back", rename_folder(aside, many));
            gone("followed", all_follow());
            check("follow_folder_gone", gone.s.empty(), gone.s);
        }
        const auto caption = [&](size_t i) { return w->metadata().get(now_of(i).path).fields[size_t(MetaField::Caption)]; };
        QLineEdit* const caption_box = w->metadata_panel()->field_edit(MetaField::Caption);
        {   // a caption typed and not committed, the box left while the records follow
            Why typed;
            click(5);
            settle(100);
            caption_box->setText(QStringLiteral("left during the job"));
            typed("times", all_later());
            const Watched r = watched([&] { w->open_folder(many); }, [&] { w->metadata_panel()->commit(); });
            typed(std::format("stored[{}]", narrow(caption(5))), r.ended && caption(5) == L"left during the job");
            typed("followed", all_follow());
            check("follow_typed_caption", typed.s.empty(), typed.s);
        }
        {   // the window closed midway: soon, list and records agree, and the next open does the rest; a typed caption is stored, the folder is the newest recent one
            Why mid;
            const fs::path other = normal_path(files / L"photos" / L"other");
            fs::create_directories(other, ec);
            std::ofstream(other / L"IMG_OTHER.JPG", std::ios::binary) << "another folder";
            w->open_folder(other);
            settle(100);
            w->show_catalog_photos();
            settle(100);
            click(index_of("IMG_0006.JPG"));
            settle(100);
            caption_box->setText(QStringLiteral("closed during the job"));
            mid("times", all_later());
            w->renderer()->stop();   // ended already: else the close waits for it with the events running, and the job's end in the window may still come before the catalog goes
            mid("renderer", pump_until([&] { return w->renderer()->finished(); }, Clock::now() + std::chrono::seconds(30)));
            w->open_folder(many);
            const bool part = pump_until([&] { return w->strip_card()->busy_fraction() > 0.1; }, Clock::now() + std::chrono::seconds(30));
            mid("midway", part && w->library_busy());
            const Clock::time_point t = Clock::now();
            mid("closed", close());
            const double close_ms = ms_of(Clock::now() - t);
            mid("up", start(scn_cat, false).empty());
            size_t moved_n = 0, agree = 0;
            for (const PhotoRef& p : cat()) agree += rating(p) >= 3;
            for (size_t i = 0; i < kMany; ++i) moved_n += std::ranges::count(cat(), now_of(i)) == 1 && rating(now_of(i)) >= 3;
            print_line(std::format("selftest-relink: perf: follow_closed_midway moved={} of {} close_ms={:.0f}", moved_n, kMany, close_ms), o.report);
            mid("some_moved", moved_n > 0 && moved_n < kMany);
            mid("list_agrees", agree == kMany && cat().size() == kMany + 1);
            mid(std::format("caption[{}]", narrow(caption(6))), caption(6) == L"closed during the job");
            mid("recent", !w->recent_folders().empty() && w->recent_folders().front() == many);
            const Watched r = watched([&] { w->open_folder(many); });
            mid("completed", r.ended && all_follow());
            check("follow_closed_midway", mid.s.empty(), mid.s);
        }
        {   // a name whose 64th character is half a pair (typed names are cut at 64)
            const std::wstring x(63, L'x');
            new_answer = MainWindow::NewCollectionAnswer{x + L"\U0001F4F7", false};
            w->new_collection();
            check("collection_name_cut", w->collections().list().size() == 1 && w->collections().list()[0].name == (sizeof(wchar_t) == 2 ? x : x + L"\U0001F4F7"), "name");   // one unit on a Mac: it fits
            new_answer.reset();
        }
        close();
        clean_data_dir(scn_cat, root);
        errors = errors_before;
    }

    // ---- plan 28 task 5: the window's lines (badge, row, Find Missing Photos, Locate, merge) in a catalog of its own, eleven small photos
    {
        Why why;
        const size_t errors_before = errors;   // opening a missing photo says so (by design); the lines below count what they expect
        const fs::path scn = files / L"scn", orig = scn / L"orig", gone = scn / L"gone", fnd = scn / L"fnd", loc = scn / L"loc", elsewhere = scn / L"elsewhere",
                       rop = scn / L"rop";
        std::error_code ec;
        fs::create_directories(orig, ec);
        const auto sname = [](int n, const wchar_t* tail = L"") { return std::format(L"S_{}{}.JPG", n, tail); };
        const auto shot_n = [](int n) {
            Shot s;
            s.time = std::format("2026:12:01 09:00:{:02d}", n);
            s.subsec = "000";
            s.make = "Scn";
            s.model = "Cam";
            s.w = 16;
            s.h = 12;
            return s;
        };
        constexpr int kScn = 15;   // S_0..S_10 as the lines below say; S_11..S_14 sit in loc/ too (more photos for the pairing box)
        {
            const std::lock_guard lk(fake.mu);
            for (int n = 0; n < kScn; ++n) fake.by_name[lower(sname(n))] = shot_n(n);
            fake.by_name[lower(sname(3, L"_NEW"))] = shot_n(3);
            fake.by_name[lower(sname(8, L"_REN"))] = shot_n(8);
        }
        std::vector<fs::path> scn_files;
        for (int n = 0; n < kScn; ++n) {
            scn_files.push_back(orig / sname(n));
            std::ofstream(scn_files.back(), std::ios::binary) << "scenario photo " << n;
        }
        struct BoxSeen {
            std::wstring title, text;
            std::vector<std::wstring> buttons;
            QPixmap picture;   // the design run only
        };
        std::vector<BoxSeen> boxes;
        QString box_click;   // the button text the person "presses" ("" = none: the box is closed with no answer)
        std::optional<fs::path> find_answer;
        fs::path locate_answer;
        size_t find_found = 0;
        const auto hooks = [&] {
            w->show_box = [&](QMessageBox& m) {
                BoxSeen b;
                b.title = m.windowTitle().toStdWString();
                b.text = m.text().toStdWString();
                for (QAbstractButton* btn : m.buttons()) b.buttons.push_back(btn->text().toStdWString());
                if (design) {
                    m.adjustSize();
                    b.picture = m.grab();
                }
                boxes.push_back(b);
                for (QAbstractButton* btn : m.buttons())
                    if (!box_click.isEmpty() && btn->text() == box_click) btn->click();
            };
            w->relink_pickers = [&](RelinkDialog& d) {
                d.ask_folder = [&](const fs::path&) { return find_answer; };
            };
            w->show_relink = [&](RelinkDialog& d) {
                settle(100);
                pump_until([&] { return !d.busy() && d.plan().has_value(); }, Clock::now() + std::chrono::seconds(60));
                find_found = d.plan() ? d.plan()->found.size() : 0;
                if (find_found > 0) d.accept();
                else d.reject();
            };
            w->ask_locate_file = [&](const fs::path&, const std::wstring&) { return locate_answer; };
            w->set_confirm_remove(false);
        };
        const auto until = [&](const std::function<bool()>& f) { return pump_until(f, Clock::now() + std::chrono::seconds(60)); };
        const auto wait_checked = [&] { return pump_until([&] { return !w->missing_checking(); }, Clock::now() + std::chrono::seconds(30)); };
        const auto missing_row = [&]() -> std::wstring {
            for (size_t i = 0; i < w->collection_list()->rows(); ++i)
                if (w->collection_list()->row_at(i).id == "missing") return w->collection_list()->row_at(i).name;
            return {};
        };
        const auto at_missing = [&](const PhotoRef& p) { return w->missing().contains(wide(p.path)); };
        const auto paths_text = [&] {
            std::string s;
            for (const PhotoRef& p : cat())
                if (p.copy == 0) s += u8(p.path.parent_path().filename()) + "/" + u8(p.path.filename()) + ";";
            return s;
        };
        const auto name_in_cat = [&](const std::wstring& dir, const std::wstring& name) {
            return std::any_of(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.copy == 0 && p.path.parent_path().filename() == dir && p.path.filename() == name; });
        };
        const auto text_has = [&](const std::wstring& hay, const QString& needle) { return QString::fromStdWString(hay).contains(needle); };
        const bool up = start(scn_cat, true).empty();
        why("started", up);
        if (up) {
            hooks();
            w->import_files(scn_files);
            until([&] { return cat().size() == size_t(kScn); });
            settle(200);
            why("imported", cat().size() == size_t(kScn));
            why("indexed", fill_index());
            {   // a keyword on S_4 (metadata_rewritten checks it follows)
                w->set_mode(Mode::Grid);
                settle(100);
                pick({index_of(orig / sname(4))});
                MetadataPanel* panel = w->metadata_panel();
                QLineEdit* kw = panel ? panel->keyword_edit() : nullptr;
                if (kw) {
                    kw->setFocus(Qt::OtherFocusReason);
                    kw->setText(QStringLiteral("Scenario"));
                    send_key(*w, Qt::Key_Return);
                    settle(100);
                    kw->clearFocus();
                }
                why("keyword", w->metadata().get(scn_files[4]).keywords.size() == 1);
            }
            // the layout after "Explorer": gone is empty, the files are in the other folders (S_3 and S_8 under other names, S_9 twice)
            const bool closed = close();
            bool moved_ok = closed && rename_folder(orig, gone);
            const auto mv = [&](const fs::path& from, const fs::path& to) {
                std::error_code e2;
                fs::create_directories(to.parent_path(), e2);
                fs::rename(from, to, e2);
                moved_ok = moved_ok && !e2;
            };
            for (const int n : {0, 1, 2}) mv(gone / sname(n), fnd / sname(n));
            mv(gone / sname(8), fnd / sname(8, L"_REN"));
            mv(gone / sname(9), fnd / L"a" / sname(9));
            {
                std::error_code e2;
                fs::create_directories(fnd / L"b", e2);
                fs::copy_file(fnd / L"a" / sname(9), fnd / L"b" / sname(9), e2);
                moved_ok = moved_ok && !e2;
            }
            mv(gone / sname(3), loc / sname(3, L"_NEW"));
            mv(gone / sname(4), loc / sname(4));
            mv(gone / sname(5), loc / sname(5));
            for (int n = 11; n < kScn; ++n) mv(gone / sname(n), loc / sname(n));
            std::ofstream(loc / L"note.txt") << "not a photo";
            mv(gone / sname(6), elsewhere / sname(6));
            mv(gone / sname(7), elsewhere / sname(7));
            mv(gone / sname(10), rop / sname(10));
            why("layout", moved_ok);
            {   // S_7's file says another camera; S_6's cannot be read
                const std::lock_guard lk(fake.mu);
                Shot other = shot_n(7);
                other.model = "Other";
                other.time = "2026:12:01 09:30:07";
                fake.by_path[lower(elsewhere / sname(7))] = other;
                fake.failing.insert(lower(sname(6)));
            }
            const std::string reopened = start(scn_cat, false);
            why("reopened", reopened.empty());
            if (reopened.empty()) {
                hooks();
                wait_checked();
                if (design) {   // ---- the pictures: no checks; 5_<name>_<en|ko>_<dark|light>.png (what the window lines would show, fifteen missing photos)
                    std::error_code pec;
                    fs::create_directories(o.pictures, pec);
                    bool saved = true;
                    const auto save = [&](const QPixmap& pix, const std::wstring& name, const std::wstring& tag) {
                        saved = !pix.isNull() && pix.save(QString::fromStdWString((o.pictures / (L"5_" + name + L"_" + tag + L".png")).wstring())) && saved;
                    };
                    const auto tag_of = [&](Lang l, bool dark) { return std::wstring(l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light"); };
                    const auto look = [&](Lang l, bool dark) {
                        w->set_ui_language(l);
                        w->set_theme(dark ? theme::ThemeName::DarkGray : theme::ThemeName::LightGray);
                        settle(200);
                    };
                    const auto over_window = [&](QWidget& d) {   // the window with the small window in its middle
                        QPixmap win = w->grab();
                        const QPixmap box = d.grab();
                        QPainter p(&win);
                        const double dpr = win.devicePixelRatio();
                        p.drawPixmap(QPointF((win.width() - box.width()) / (2 * dpr), (win.height() - box.height()) / (2 * dpr)), box);
                        return win;
                    };
                    QPixmap find_picture;
                    w->show_relink = [&](RelinkDialog& d) {
                        settle(100);
                        pump_until([&] { return !d.busy() && d.plan().has_value(); }, Clock::now() + std::chrono::seconds(60));
                        d.adjustSize();
                        settle(150);
                        find_picture = over_window(d);
                        d.reject();
                    };
                    const int pair_of[4] = {4, 5, 11, 12};   // the photo each look locates (its pairing box says "6 more")
                    int k = 0;
                    for (const Lang l : {Lang::En, Lang::Ko})
                        for (const bool dark : {true, false}) {
                            look(l, dark);
                            const std::wstring tag = tag_of(l, dark);
                            w->set_mode(Mode::Grid);
                            w->collection_list()->on_apply("missing");
                            settle(300);
                            save(w->grab(), L"grid", tag);
                            find_answer = fnd;
                            find_picture = QPixmap();
                            w->find_missing_photos();
                            until([&] { return !find_picture.isNull(); });
                            save(find_picture, L"find", tag);
                            boxes.clear();
                            box_click = qtr(Str::Cancel);
                            locate_answer = elsewhere / sname(7);
                            w->locate_photo(index_of(gone / sname(7)));
                            settle(150);
                            if (!boxes.empty()) save(boxes.back().picture, L"confirm", tag);
                            else saved = false;
                            boxes.clear();
                            box_click = qtr(Str::RelinkOnlyThis);
                            const int n = pair_of[k++];
                            locate_answer = loc / sname(n);
                            w->locate_photo(index_of(gone / sname(n)));
                            until([&] { return name_in_cat(L"loc", sname(n)); });
                            settle(150);
                            if (!boxes.empty()) save(boxes.front().picture, L"pair", tag);
                            else saved = false;
                            boxes.clear();
                            RelinkPlan plan;   // made up: every group has photos (the text is what it is)
                            const auto some = [](std::initializer_list<const wchar_t*> names) {
                                std::vector<PhotoRef> v;
                                for (const wchar_t* n2 : names) {
                                    PhotoRef p;
                                    p.path = fs::path(L"E:\\Photos\\Kyoto 2026") / n2;
                                    v.push_back(p);
                                }
                                return v;
                            };
                            plan.ambiguous = some({L"DSC01234.ARW", L"DSC01240.ARW"});
                            plan.differs = some({L"DSC01301.ARW"});
                            plan.needs_locate = some({L"DSC01410.ARW", L"DSC01411.ARW", L"DSC01412.ARW"});
                            plan.blocked = some({L"DSC01502.ARW"});
                            plan.not_found = some({L"DSC01600.ARW", L"DSC01601.ARW"});
                            w->relink_end_box(plan, std::wstring(tr(Str::RelinkTitle)));
                            if (!boxes.empty()) save(boxes.back().picture, L"end", tag);
                            else saved = false;
                        }
                    look(Lang::En, true);
                    check("pictures", saved);
                    close();
                    tidy();
                    print_line(line + (all ? " PASS" : " FAIL"), o.report);
                    return all ? 0 : 1;
                }
                // ---- badges_after_move
                {
                    Why bw;
                    bw("all_missing",w->missing().size() == size_t(kScn));
                    bool all_badged = true;
                    for (size_t i = 0; i < w->source().photos.size(); ++i) all_badged = all_badged && w->grid()->is_missing(i) && w->filmstrip()->is_missing(i);
                    bw("badges", all_badged && !w->source().photos.empty());
                    bw("row", text_has(missing_row(), qtr(Str::MissingPhotos)) && text_has(missing_row(), QString::number(kScn)));
                    check("badges_after_move", bw.s.empty(), bw.s);
                }
                // ---- missing_row: the row shows the photos; Remove then Ctrl+Z (C8) keeps the row's list right
                {
                    Why mw;
                    w->collection_list()->on_apply("missing");
                    settle(100);
                    mw("shown", w->source().photos.size() == size_t(kScn) && w->source_key() == std::string(kMissingSourceKey));
                    pick({0});
                    const PhotoRef first = w->source().photos.empty() ? PhotoRef{} : w->source().photos[0];
                    w->remove_from_catalog({first});
                    settle(200);
                    mw("removed", cat().size() == size_t(kScn) - 1 && w->source().photos.size() == size_t(kScn) - 1 && text_has(missing_row(), QString::number(kScn - 1)));
                    w->set_mode(Mode::Grid);
                    press(Qt::CTRL | Qt::Key_Z);
                    until([&] { return cat().size() == size_t(kScn); });
                    settle(100);
                    mw("undone", cat().size() == size_t(kScn) && w->source().photos.size() == size_t(kScn) && text_has(missing_row(), QString::number(kScn)));
                    check("missing_row", mw.s.empty(), mw.s);
                }
                // ---- open_missing_text (R2): a missing photo's open says why, with the way out
                {
                    Why ow;
                    last_error.clear();
                    w->set_mode(Mode::Develop);
                    w->show_index(index_of(gone / sname(5)), true);
                    until([&] { return !last_error.empty(); });
                    const std::wstring nf_head(tr(Str::PhotoNotFound).substr(0, tr(Str::PhotoNotFound).find(L"%1")));   // R2's text only: "Photo file not found: "
                    ow("text", last_error.starts_with(nf_head) && last_error.find(L"S_5.JPG") != std::wstring::npos && text_has(last_error, qtr(Str::ActLocate).left(6)));
                    w->set_mode(Mode::Grid);
                    check("open_missing_text", ow.s.empty(), ow.s + " got=" + narrow(last_error));
                }
                // ---- korean
                {
                    Why kw;
                    w->set_ui_language(Lang::Ko);
                    settle(100);
                    kw("row", QString::fromStdWString(missing_row()).startsWith(QString::fromUtf8("사라진 사진")));
                    kw("menu", action_texted(menu_titled(*w, qtr(Str::ModeLibrary)), QString::fromUtf8("사라진 사진 찾기…")) != nullptr);
                    kw("cell_menu_word", qtr(Str::ActLocate) == QString::fromUtf8("파일 위치 찾기…"));
                    {   // the facts box in Korean (M7, C16): the three line labels and the legend of which value is which
                        boxes.clear();
                        box_click = qtr(Str::Cancel);
                        locate_answer = elsewhere / sname(7);
                        w->locate_photo(index_of(gone / sname(7)));
                        settle(150);
                        const std::wstring t = boxes.empty() ? std::wstring() : boxes.back().text;
                        kw("box_taken", text_has(t, qtr(Str::RelinkDiffTaken)));
                        kw("box_camera", text_has(t, qtr(Str::RelinkDiffCamera)));
                        kw("box_legend", text_has(t, QString::fromUtf8("카탈로그")) && text_has(t, QString::fromUtf8("고른 파일")));
                        boxes.clear();
                    }
                    w->set_ui_language(Lang::En);
                    settle(100);
                    check("korean", kw.s.empty(), kw.s);
                }
                // ---- find_moved_folder (+ renamed_not_found, ambiguous_box, needs_locate_box): Find Missing Photos on the folder fnd
                {
                    Why fw;
                    boxes.clear();
                    find_answer = fnd;
                    box_click.clear();
                    w->find_missing_photos();
                    until([&] { return !w->missing_checking() && name_in_cat(L"fnd", sname(0)) && name_in_cat(L"fnd", sname(1)) && name_in_cat(L"fnd", sname(2)); });
                    settle(300);
                    fw("found_three", find_found == 3 && name_in_cat(L"fnd", sname(0)) && name_in_cat(L"fnd", sname(1)) && name_in_cat(L"fnd", sname(2)));
                    fw("status", w->status() == relinked_text(3));
                    fw("badges_gone", [&] {
                        for (size_t i = 0; i < w->source().photos.size(); ++i)
                            if (w->grid()->is_missing(i) != at_missing(w->source().photos[i])) return false;
                        return true;
                    }());
                    fw("row_now", text_has(missing_row(), QString::number(kScn - 3)));
                    fw("end_box", boxes.size() == 1);
                    if (!boxes.empty()) {
                        const std::wstring& t = boxes.back().text;
                        fw("box_ambiguous", t.find(L"S_9.JPG") != std::wstring::npos);   // two files of it in a/ and b/ (R9: ambiguous, never guessed)
                        fw("box_renamed", t.find(L"S_8.JPG") != std::wstring::npos);     // its file has another name: only Locate (needs Locate or not found)
                        fw("box_hint", text_has(t, qtr(Str::RelinkLocateHint)));
                        fw("box_title", kMac || boxes.back().title == std::wstring(tr(Str::RelinkTitle)));
                    }
                    fw("renamed_stays_missing", at_missing(ref_named("S_8.JPG")) && !name_in_cat(L"fnd", sname(8, L"_REN")));
                    check("find_moved_folder", fw.s.empty(), fw.s + " found=" + std::to_string(find_found));
                }
                // ---- locate_renamed + locate_pairs_folder: S_3's file has another name; S_4 and S_5 are in the same folder (R8: one box, the header read for those only)
                {
                    Why lw;
                    boxes.clear();
                    fake.reset();
                    locate_answer = loc / sname(3, L"_NEW");
                    box_click = qtr(Str::RelinkButton).arg(QString::fromStdWString(photos_phrase(7)));   // S_3_NEW and the six others of loc/
                    const size_t i3 = index_of(gone / sname(3));
                    lw("cell", i3 != size_t(-1));
                    w->locate_photo(i3);
                    until([&] { return name_in_cat(L"loc", sname(3, L"_NEW")) && name_in_cat(L"loc", sname(4)) && name_in_cat(L"loc", sname(5)); });
                    settle(300);
                    lw("renamed_linked", name_in_cat(L"loc", sname(3, L"_NEW")) && !name_in_cat(L"gone", sname(3)));
                    lw("pair_box", boxes.size() == 1 && text_has(boxes.back().text, QString::number(6)));
                    lw("pair_box_buttons", !boxes.empty() && boxes.back().buttons.size() == 2);
                    lw("pairs_linked", name_in_cat(L"loc", sname(4)) && name_in_cat(L"loc", sname(5)));
                    std::set<std::wstring> asked;
                    for (const std::wstring& p : fake.read_paths()) asked.insert(fs::path(p).filename().wstring());
                    std::set<std::wstring> want{lower(sname(3, L"_NEW")), lower(sname(4)), lower(sname(5))};   // F and the six others; no listing of loc/ (note.txt is never read)
                    for (int n = 11; n < kScn; ++n) want.insert(lower(sname(n)));
                    lw("only_those_read", asked == want);
                    lw("keyword_follows", w->metadata().get(loc / sname(4)).keywords.size() == 1 && w->metadata().get(gone / sname(4)).keywords.empty());
                    lw("status", w->status() == relinked_text(7));
                    check("locate_renamed", lw.s.empty(), lw.s);
                }
                // ---- undo_after_relink: Ctrl+Z does not undo the relink (it is not a step)
                {
                    const std::string before = paths_text();
                    press(Qt::CTRL | Qt::Key_Z);
                    settle(200);
                    check("undo_after_relink", paths_text() == before, "list changed");
                }
                // ---- locate_facts_box / locate_unreadable_box / not a photo
                {
                    Why xw;
                    box_click = qtr(Str::Cancel);
                    boxes.clear();
                    locate_answer = elsewhere / sname(7);
                    w->locate_photo(index_of(gone / sname(7)));
                    settle(200);
                    xw("facts_box", boxes.size() == 1 && text_has(boxes[0].text, qtr(Str::RelinkDiffers).split(QLatin1Char('\n')).first()));
                    // M7, C16: the taken and camera lines (the size is the same), their values, and the legend of which is which
                    xw("facts_lines", !boxes.empty() && text_has(boxes[0].text, qtr(Str::RelinkDiffTaken)) && text_has(boxes[0].text, QStringLiteral("09:30:07.000")) &&
                                          text_has(boxes[0].text, qtr(Str::RelinkDiffCamera)) && text_has(boxes[0].text, QStringLiteral("Cam / Other")) &&
                                          !text_has(boxes[0].text, qtr(Str::RelinkDiffSize)));
                    xw("facts_legend", !boxes.empty() && text_has(boxes[0].text, QStringLiteral("catalog / picked file")));
                    xw("facts_cancel_keeps", at_missing(ref_named("S_7.JPG")));
                    locate_answer = elsewhere / sname(6);
                    w->locate_photo(index_of(gone / sname(6)));
                    settle(200);
                    xw("unreadable_box", boxes.size() == 2 && text_has(boxes[1].text, qtr(Str::RelinkDiffers).split(QLatin1Char('\n')).first()));
                    // N2: a header that cannot be read: every stored field is "unknown" at the file's side
                    xw("unreadable_unknown", boxes.size() == 2 && text_has(boxes[1].text, qtr(Str::RelinkDiffTaken) + QStringLiteral(" ")) &&
                                                 text_has(boxes[1].text, qtr(Str::RelinkUnknown)) && text_has(boxes[1].text, qtr(Str::RelinkDiffCamera)) &&
                                                 text_has(boxes[1].text, qtr(Str::RelinkDiffSize)));
                    xw("unreadable_cancel_keeps", at_missing(ref_named("S_6.JPG")));
                    check("locate_facts_box", xw.s.empty(), xw.s);
                }
                // ---- not_a_photo_file + the facts box answered Relink
                {
                    Why nw;
                    boxes.clear();
                    box_click = qtr(Str::Ok);
                    locate_answer = loc / L"note.txt";
                    w->locate_photo(index_of(gone / sname(6)));
                    settle(100);
                    nw("not_photo", boxes.size() == 1 && boxes[0].text == std::wstring(tr(Str::NotPhotoFile)));
                    boxes.clear();
                    box_click = qtr(Str::RelinkNow);
                    locate_answer = elsewhere / sname(7);
                    w->locate_photo(index_of(gone / sname(7)));
                    until([&] { return name_in_cat(L"elsewhere", sname(7)); });
                    settle(200);
                    nw("relink_anyway", name_in_cat(L"elsewhere", sname(7)) && !at_missing(ref_named("S_7.JPG")));
                    check("locate_facts_box_relink", nw.s.empty(), nw.s);
                }
                // ---- opened_new_folder_first: the file's folder was imported before; the untouched duplicate merges into the missing photo (R7)
                {
                    Why mw;
                    w->import_files({rop / sname(10)});
                    until([&] { return cat().size() == size_t(kScn) + 1; });
                    settle(200);
                    const size_t before = cat().size();
                    boxes.clear();
                    box_click.clear();
                    locate_answer = rop / sname(10);
                    w->locate_photo(index_of(gone / sname(10)));
                    until([&] { return cat().size() == before - 1; });
                    settle(200);
                    mw("merged", cat().size() == before - 1 && name_in_cat(L"rop", sname(10)) && !name_in_cat(L"gone", sname(10)));
                    mw("no_box", boxes.empty());
                    check("opened_new_folder_first", mw.s.empty(), mw.s);
                }
                // ---- no_photo_file_touched (this scenario's folders)
                {
                    std::error_code e3;
                    size_t n_files = 0;
                    for (fs::recursive_directory_iterator it(scn, e3), end; !e3 && it != end; it.increment(e3))
                        if (it->is_regular_file(e3)) ++n_files;
                    // 11 photos + the second S_9 + note.txt, none made, none removed
                    check("scn_files_untouched", n_files == size_t(kScn) + 2, std::to_string(n_files));
                }
            }
            close();
        }
        // ---- plan 28 task 5 fix round 1: the second catalog (fourteen photos): Find after an Open Folder of the new place, the groups of its end box, Locate's other paths
        if (!design) {
            Why w2;
            const fs::path b = files / L"b", borig = b / L"orig", bgone = b / L"gone", bnw = b / L"nw", bhold = b / L"hold", bnw2 = b / L"nw2", bnw3 = b / L"nw3";
            std::error_code e2;
            fs::create_directories(borig / L"sub", e2);
            fs::create_directories(borig / L"m1", e2);
            constexpr int kB = 14;
            const auto old_of = [&](int n) -> fs::path {
                if (n == 8 || n == 9) return borig / L"sub" / sname(n);
                if (n == 11 || n == 12) return borig / L"m1" / sname(n);
                return borig / sname(n);
            };
            std::vector<fs::path> list;
            for (int n = 0; n < kB; ++n) {
                list.push_back(old_of(n));
                std::ofstream(list.back(), std::ios::binary) << "scenario b photo " << n;
            }
            const auto ref_at = [&](const fs::path& p) {
                for (const PhotoRef& r : cat())
                    if (r.copy == 0 && r.path == p) return r;
                return PhotoRef{};
            };
            const auto cell_of = [&](const fs::path& p) {
                for (size_t i = 0; i < w->source().photos.size(); ++i)
                    if (w->source().photos[i].path == p && w->source().photos[i].copy == 0) return i;
                return size_t(-1);
            };
            const auto mv = [&](const fs::path& from, const fs::path& to) {
                std::error_code e3;
                fs::create_directories(to.parent_path(), e3);
                fs::rename(from, to, e3);
                return !e3;
            };
            clean_data_dir(scn_cat, root);
            fake.failing.insert(lower(sname(6)));   // S_6's header cannot be read while the index is filled: it gets no entry (locate_no_entry)
            const bool up2 = start(scn_cat, true).empty();
            w2("started", up2);
            if (up2) {
                hooks();
                w->import_files(list);
                until([&] { return cat().size() == size_t(kB); });
                settle(200);
                idle = 10'000;
                until([&] {
                    if (!w->index_ahead_running()) w->index_ahead_tick();
                    return !w->index_ahead_running() && std::all_of(cat().begin(), cat().end(), [&](const PhotoRef& p) {
                               return p.copy != 0 || p.path.filename() == sname(6) || w->folder_index().get(p).has_value();
                           });
                });
                idle = 0;
                {
                    const std::lock_guard lk(fake.mu);
                    fake.failing.erase(lower(sname(6)));
                }
                w2("no_entry_setup", !w->folder_index().get(ref_at(old_of(6))).has_value() && w->folder_index().get(ref_at(old_of(5))).has_value());
                w->edits()->save(synth_record(ref_at(old_of(0)), 0.1, 3));    // A: edits and a rating
                w->edits()->save(synth_record(ref_at(old_of(1)), 0.3, 0));    // B: edits
                w->edits()->save(synth_record(ref_at(old_of(10)), 0.5, 1));   // S_10: edits, its file will be rewritten
                w->edits()->flush();
                settle(100);
                const bool closed2 = close();
                bool laid = closed2 && rename_folder(borig, bgone);
                for (const int n : {0, 1, 2, 3, 4, 5, 6, 10}) laid = mv(bgone / sname(n), bnw / sname(n)) && laid;
                laid = mv(bgone / sname(7), bhold / sname(7)) && laid;
                for (const int n : {8, 9}) laid = mv(bgone / L"sub" / sname(n), bhold / L"sub" / sname(n)) && laid;
                for (const int n : {11, 12}) laid = mv(bgone / L"m1" / sname(n), bhold / L"m1" / sname(n)) && laid;   // S_13 stays in gone/
                const uintmax_t size_before = fs::file_size(bnw / sname(10), e2);
                {   // metadata_rewritten: another program rewrote S_10's file (bytes appended, time changed)
                    std::ofstream(bnw / sname(10), std::ios::binary | std::ios::app) << " rewritten";
                    fs::last_write_time(bnw / sname(10), fs::last_write_time(bnw / sname(10), e2) + std::chrono::seconds(7), e2);
                }
                const bool grew = fs::file_size(bnw / sname(10), e2) > size_before;
                {
                    const std::lock_guard lk(fake.mu);
                    Shot other = shot_n(5);
                    other.model = "Other";
                    other.time = "2026:12:01 10:15:05";
                    fake.by_path[lower(bnw / sname(5))] = other;   // same name, another photo
                }
                w2("layout", laid && grew);
                const bool again2 = start(scn_cat, false).empty();
                w2("reopened", again2);
                if (again2) {
                    hooks();
                    wait_checked();
                    w2("all_missing", w->missing().size() == size_t(kB));
                    // the new place opened as a folder first: copies of S_0..S_4 in the catalog (S_4's has a record of its own)
                    w->import_files({bnw / sname(0), bnw / sname(1), bnw / sname(2), bnw / sname(3), bnw / sname(4)});
                    until([&] { return cat().size() == size_t(kB) + 5; });
                    settle(300);
                    w->edits()->save(synth_record(ref_at(bnw / sname(4)), 0.2, 2));
                    w->edits()->flush();
                    settle(100);
                    w->select_none();
                    // ---- cancel_search: the window's scan stopped by Cancel; nothing changes
                    {
                        Why cw;
                        const std::string before = paths_text();
                        const std::wstring status_before = w->status();
                        bool hit = false, hit_done = false;
                        fake.delay_ms = 60;
                        find_answer = bnw;
                        w->show_relink = [&](RelinkDialog& d) {
                            settle(100);
                            hit = pump_until([&] { return d.busy(); }, Clock::now() + std::chrono::seconds(20));
                            d.cancel();
                            pump_until([&] { return !d.busy(); }, Clock::now() + std::chrono::seconds(30));
                            d.reject();
                            hit_done = true;
                        };
                        boxes.clear();
                        w->find_missing_photos();
                        until([&] { return hit_done; });
                        settle(300);
                        fake.delay_ms = 0;
                        hooks();
                        cw("cancelled_while_busy", hit);
                        cw("nothing_changed", paths_text() == before && boxes.empty() && cat().size() == size_t(kB) + 5 && w->status() == status_before);   // N1: the info line is put back too
                        check("cancel_search", cw.s.empty(), cw.s);
                    }
                    // ---- the Find over the new folder: M10 (the re-check's text), opened_new_folder_first (merge, blocked), same_name_other_photo, needs_locate_box, metadata_rewritten
                    {
                        Why fw;
                        boxes.clear();
                        find_answer = bnw;
                        box_click.clear();
                        w->find_missing_photos();
                        fw("checking_text", w->status() == std::wstring(tr(Str::WorkCheckingPlain)));   // M10: shown while the set is read again, with no frozen "0 / N"
                        until([&] { return !boxes.empty(); });
                        settle(300);
                        fw("found_five", find_found == 5);   // A..D merged with their opened copies, S_10 (its file was rewritten)
                        fw("merged_four", cat().size() == size_t(kB) + 5 - 4);
                        bool at_new = true;
                        for (const int n : {0, 1, 2, 3}) at_new = at_new && !ref_at(bnw / sname(n)).path.empty() && ref_at(old_of(n)).path.empty();
                        fw("merged_at_new", at_new);
                        const auto ra = record(ref_at(bnw / sname(0))), rb = record(ref_at(bnw / sname(1)));
                        fw("edits_stay", ra && ra->steps.size() == 3 && ra->start_meta.rating == 3 && rb && rb->steps.size() == 3);   // A's edits and its rating, B's edits
                        const auto re = record(ref_at(bnw / sname(4)));
                        fw("blocked_stays", re && re->steps.size() == 3 && !ref_at(old_of(4)).path.empty() && at_missing(ref_at(old_of(4))));   // E: both records, the old one still missing
                        const auto r10 = record(ref_at(bnw / sname(10)));
                        fw("metadata_rewritten", r10 && r10->steps.size() == 3 && ref_at(old_of(10)).path.empty() && ref_at(bnw / sname(10)).size == fs::file_size(bnw / sname(10), e2));
                        fw("one_end_box", boxes.size() == 1);
                        if (!boxes.empty()) {
                            const std::wstring& t = boxes.back().text;
                            fw("blocked_group", text_has(t, qtr(Str::RelinkSumBlocked).arg(1)) && t.find(L"S_4.JPG") != std::wstring::npos);
                            fw("differs_group", text_has(t, qtr(Str::RelinkSumDiffers).arg(1)) && t.find(L"S_5.JPG") != std::wstring::npos);   // same name, another photo
                            fw("locate_group", text_has(t, qtr(Str::RelinkSumLocate).arg(1)) && t.find(L"S_6.JPG") != std::wstring::npos && text_has(t, qtr(Str::RelinkLocateHint)));
                        }
                        check("find_opened_folder", fw.s.empty(), fw.s + " found=" + std::to_string(find_found));
                    }
                    // ---- locate_no_entry: S_6 has no index entry: no facts box, linked; the pairing sees S_4 blocked and S_5 another photo
                    {
                        Why nw_;
                        boxes.clear();
                        box_click.clear();
                        locate_answer = bnw / sname(6);
                        w->locate_photo(cell_of(old_of(6)));
                        until([&] { return !ref_at(bnw / sname(6)).path.empty(); });
                        settle(300);
                        nw_("linked", !ref_at(bnw / sname(6)).path.empty() && ref_at(old_of(6)).path.empty());
                        bool facts = false;
                        for (const BoxSeen& bx : boxes) facts = facts || text_has(bx.text, qtr(Str::RelinkDiffers).split(QLatin1Char('\n')).first());
                        nw_("no_facts_box", !facts);
                        nw_("end_box_groups", boxes.size() == 1 && text_has(boxes[0].text, qtr(Str::RelinkSumBlocked).arg(1)) && text_has(boxes[0].text, qtr(Str::RelinkSumDiffers).arg(1)));
                        check("locate_no_entry", nw_.s.empty(), nw_.s);
                    }
                    // ---- M2: the file is back at the photo's own path (the set is stale): picking it re-checks the photo, no relink, no box
                    {
                        Why sw;
                        fs::create_directories(borig, e2);
                        sw("back", mv(bgone / sname(13), old_of(13)));
                        boxes.clear();
                        locate_answer = old_of(13);
                        const size_t at = cell_of(old_of(13));
                        sw("stale", at != size_t(-1) && at_missing(ref_at(old_of(13))));
                        w->locate_photo(at);
                        const bool cleared = pump_until([&] { return !at_missing(ref_at(old_of(13))); }, Clock::now() + std::chrono::seconds(15));
                        sw("rechecked", cleared && boxes.empty());
                        // N3: the same file in another letter case (S_4's old place, the file put back there) is the photo's own file too: re-check, no relink
                        {
                            std::ofstream(old_of(4), std::ios::binary) << "scenario b photo 4";
                            boxes.clear();
                            const size_t at4 = cell_of(old_of(4));
                            sw("stale4", at4 != size_t(-1) && at_missing(ref_at(old_of(4))));
                            locate_answer = borig / L"s_4.jpg";   // the file window hands back this spelling
                            w->locate_photo(at4);
                            const bool cleared4 = pump_until([&] { return !at_missing(ref_at(old_of(4))); }, Clock::now() + std::chrono::seconds(15));
                            settle(300);
                            sw("case_rechecked", cleared4 && boxes.empty() && !ref_at(old_of(4)).path.empty() && ref_at(borig / L"s_4.jpg").path.empty());
                        }
                        check("locate_same_path", sw.s.empty(), sw.s);
                    }
                    // ---- M1: M is pointed at the file of another missing photo of its folder: that one is not offered again
                    {
                        Why mw;
                        mw("moved", mv(bhold / L"m1" / sname(11), bnw3 / sname(11)) && mv(bhold / L"m1" / sname(12), bnw3 / sname(12)));
                        boxes.clear();
                        box_click = qtr(Str::RelinkNow);   // the facts differ (it is S_12's file): Relink anyway
                        locate_answer = bnw3 / sname(12);
                        w->locate_photo(cell_of(old_of(11)));
                        until([&] { return !ref_at(bnw3 / sname(12)).path.empty(); });
                        settle(300);
                        mw("m_linked", !ref_at(bnw3 / sname(12)).path.empty() && ref_at(old_of(11)).path.empty());
                        mw("only_facts_box", boxes.size() == 1 && text_has(boxes[0].text, qtr(Str::RelinkDiffers).split(QLatin1Char('\n')).first()));
                        mw("other_stays_missing", at_missing(ref_at(old_of(12))));
                        check("locate_pair_excludes_picked", mw.s.empty(), mw.s);
                    }
                    // ---- locate_pairs_subfolder + [Only This Photo]: S_7 first (S_8, S_9 under sub/ are offered, "Only This Photo" links S_7 alone), then S_8 (S_9 offered, Relink)
                    {
                        Why pw;
                        pw("moved", mv(bhold / sname(7), bnw2 / sname(7)) && mv(bhold / L"sub" / sname(8), bnw2 / L"sub" / sname(8)) && mv(bhold / L"sub" / sname(9), bnw2 / L"sub" / sname(9)));
                        boxes.clear();
                        box_click = qtr(Str::RelinkOnlyThis);
                        locate_answer = bnw2 / sname(7);
                        w->locate_photo(cell_of(old_of(7)));
                        until([&] { return !ref_at(bnw2 / sname(7)).path.empty(); });
                        settle(300);
                        pw("only_this_box", boxes.size() == 1 && boxes[0].buttons.size() == 2 && text_has(boxes[0].text, qtr(Str::RelinkPairBox).arg(2)));
                        pw("only_this_linked", !ref_at(bnw2 / sname(7)).path.empty() && at_missing(ref_at(old_of(8))) && at_missing(ref_at(old_of(9))));
                        boxes.clear();
                        box_click = qtr(Str::RelinkButton).arg(QString::fromStdWString(photos_phrase(2)));
                        locate_answer = bnw2 / L"sub" / sname(8);
                        w->locate_photo(cell_of(old_of(8)));
                        until([&] { return !ref_at(bnw2 / L"sub" / sname(9)).path.empty(); });
                        settle(300);
                        pw("sub_box_one", boxes.size() == 1 && boxes[0].text == std::wstring(tr(Str::RelinkPairBoxOne)));
                        pw("sub_linked", !ref_at(bnw2 / L"sub" / sname(8)).path.empty() && !ref_at(bnw2 / L"sub" / sname(9)).path.empty() && ref_at(old_of(8)).path.empty());
                        check("locate_pairs_subfolder", pw.s.empty(), pw.s);
                    }
                }
                close();
            }
            check("window_lines_b", w2.s.empty(), w2.s);
        }
        // ---- plan 28 task 5 fix round 1: the drive is not connected (R2): a photo on a drive that is gone
        if (!design && !kMac) {   // `subst` is Windows' own
            Why dw;
            wchar_t letter = 0;
            for (wchar_t c = L'Z'; c >= L'T' && !letter; --c) {
                std::error_code e4;
                if (!fs::exists(fs::path(std::wstring(1, c) + L":\\"), e4)) letter = c;
            }
            const fs::path drv = files / L"drv";
            std::error_code e4;
            fs::create_directories(drv, e4);
            const QString drive = QString(QChar(letter)) + QLatin1Char(':');
            const bool mapped = letter != 0 && QProcess::execute(QStringLiteral("subst"), {drive, QString::fromStdWString(drv.wstring())}) == 0;   // a virtual drive of this test only
            dw("subst", mapped);
            if (mapped) {
                const fs::path on_drive = fs::path(drive.toStdWString() + L"\\d") / sname(0);
                fs::create_directories(on_drive.parent_path(), e4);
                std::ofstream(on_drive, std::ios::binary) << "photo on a drive";
                clean_data_dir(scn_cat, root);
                const bool up3 = start(scn_cat, true).empty();
                dw("started", up3);
                if (up3) {
                    hooks();
                    w->import_files({on_drive});
                    until([&] { return cat().size() == 1; });
                    settle(200);
                    close();
                }
                QProcess::execute(QStringLiteral("subst"), {drive, QStringLiteral("/d")});   // the drive is gone
                dw("unmapped", !fs::exists(fs::path(drive.toStdWString() + L"\\"), e4));
                if (up3 && start(scn_cat, false).empty()) {
                    hooks();
                    wait_checked();
                    last_error.clear();
                    w->set_mode(Mode::Develop);
                    w->show_index(0, true);
                    until([&] { return !last_error.empty(); });
                    const std::wstring dn_head(tr(Str::DriveNotConnected).substr(0, tr(Str::DriveNotConnected).find(L"%1")));
                    dw("drive_text", last_error.starts_with(dn_head) && text_has(last_error, drive) && !cat().empty() && at_missing(cat()[0]));
                    close();
                }
            }
            check("open_missing_text_drive", dw.s.empty(), dw.s + " got=" + narrow(last_error));
        }
        // ---- plan 28 task 5 fix round 1: Locate over more than 64 other missing photos (the pairing on the worker: the bar, the hand-off), then Find with nothing missing (M8)
        if (!design) {
            Why ww;
            constexpr int kW = 70;
            const fs::path wold = files / L"w" / L"old", wgone = files / L"w" / L"gone", wnew = files / L"w" / L"new";
            std::error_code e5;
            fs::create_directories(wold, e5);
            std::vector<fs::path> wlist;
            for (int n = 0; n < kW; ++n) {
                wlist.push_back(wold / std::format("IMG_{:04d}.JPG", n));
                std::ofstream(wlist.back(), std::ios::binary) << "worker pairing photo " << n;
            }
            clean_data_dir(scn_cat, root);
            const bool up4 = start(scn_cat, true).empty();
            ww("started", up4);
            if (up4) {
                hooks();
                w->import_files(wlist);
                until([&] { return cat().size() == size_t(kW); });
                settle(300);
                ww("indexed", fill_index());
                close();
                bool laid = rename_folder(wold, wgone);
                fs::create_directories(wnew, e5);
                for (int n = 0; n < kW; ++n) {
                    if (n >= 60 && n < 65) continue;   // five stay behind in gone/: the bar must still count them (M3), they are linked by a Find later
                    std::error_code e6;
                    fs::rename(wgone / std::format("IMG_{:04d}.JPG", n), wnew / std::format("IMG_{:04d}.JPG", n), e6);
                    laid = laid && !e6;
                }
                ww("layout", laid);
                if (start(scn_cat, false).empty()) {
                    hooks();
                    wait_checked();
                    ww("all_missing", w->missing().size() == size_t(kW));
                    fake.delay_ms = 10;
                    {
                        const std::lock_guard lk(fake.mu);
                        fake.slow[lower(std::format("IMG_{:04d}.JPG", kW - 1))] = 600;   // the last one is slow: the bar can be seen at N / N
                    }
                    boxes.clear();
                    box_click = qtr(Str::RelinkButton).arg(QString::fromStdWString(photos_phrase(kW - 5)));   // IMG_0000 and the 64 whose file is there
                    locate_answer = wnew / "IMG_0000.JPG";
                    size_t at0 = size_t(-1);
                    for (size_t i = 0; i < w->source().photos.size(); ++i)
                        if (w->source().photos[i].path == wold / "IMG_0000.JPG") at0 = i;
                    ww("cell", at0 != size_t(-1));
                    w->locate_photo(at0);
                    const QRegularExpression progress(QStringLiteral("(\\d+) / (\\d+)"));
                    const auto bar = [&] { return QString::fromStdWString(w->strip_card()->busy_text()); };
                    ww("bar_up", w->strip_card()->busy() && bar().startsWith(qtr(Str::WorkChecking).left(8)));
                    int max_done = 0, total = 0;
                    pump_until(
                        [&] {
                            const auto m = progress.match(bar());
                            if (m.hasMatch()) {
                                max_done = std::max(max_done, m.captured(1).toInt());
                                total = m.captured(2).toInt();
                            }
                            return !boxes.empty();
                        },
                        Clock::now() + std::chrono::seconds(60));
                    const auto linked_n = [&] { return size_t(std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.path.parent_path() == wnew; })); };
                    pump_until([&] { return linked_n() == size_t(kW) - 5; }, Clock::now() + std::chrono::seconds(60));
                    settle(500);
                    fake.delay_ms = 0;
                    {
                        const std::lock_guard lk(fake.mu);
                        fake.slow.clear();
                    }
                    ww("bar_total", total == kW - 1);   // M: the other photos of the folder (the five left behind count too)
                    ww("bar_reaches_total", max_done == kW - 1);   // M3: N reaches M though five of them are not there
                    ww("hand_off", boxes.size() == 1 && text_has(boxes[0].text, qtr(Str::RelinkPairBox).arg(kW - 5 - 1)));   // the pairs the box offers: the 64 that are there
                    std::set<std::wstring> names;
                    for (const PhotoRef& p : cat()) names.insert(p.path.filename().wstring());
                    ww("count_kept", cat().size() == size_t(kW) && names.size() == size_t(kW));
                    ww("linked_keys", linked_n() == size_t(kW) - 5);
                    const auto missing_in_list = [&] { return size_t(std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.copy == 0 && at_missing(p); })); };
                    ww("five_missing", missing_in_list() == 5);
                    // the five come to the new place: Find (the window of the test accepts) links them
                    for (int n = 60; n < 65; ++n) {
                        std::error_code e7;
                        fs::rename(wgone / std::format("IMG_{:04d}.JPG", n), wnew / std::format("IMG_{:04d}.JPG", n), e7);
                    }
                    find_answer = wnew;
                    boxes.clear();
                    w->find_missing_photos();
                    pump_until([&] { return linked_n() == size_t(kW); }, Clock::now() + std::chrono::seconds(60));
                    settle(500);
                    ww("find_linked_rest", linked_n() == size_t(kW) && missing_in_list() == 0 && find_found == 5);
                    print_line(std::format("selftest-relink: worker lines: linked={} missing_in_list={} found={} status={}", linked_n(), missing_in_list(), find_found, narrow(w->status())), o.report);
                    // M8: nothing is missing any more: the re-check says so, no window
                    size_t windows = 0;
                    w->show_relink = [&](RelinkDialog&) { ++windows; };
                    boxes.clear();
                    w->find_missing_photos();
                    const bool said = pump_until([&] { return w->status() == std::wstring(tr(Str::FindNoMissing)); }, Clock::now() + std::chrono::seconds(15));
                    ww("find_none_missing", said && windows == 0 && boxes.empty());
                    close();
                }
            }
            check("locate_worker_pairing", ww.s.empty(), ww.s);
        }
        errors = errors_before;
        check("window_lines", why.s.empty(), why.s);
    }
    // ---- real_header: a real RAW (a copy of a CC0 sample) with no stand-in reader: the stored entry and the file's header agree, so Locate asks nothing
    {
        Why why;
        const fs::path real_old = files / L"real" / L"orig", real_new = files / L"real" / L"new";
        std::error_code ec;
        fs::create_directories(real_old, ec);
        fs::copy_file(cc0 / kNameA, real_old / kNameA, fs::copy_options::overwrite_existing, ec);
        clean_data_dir(scn_cat, root);
        use_fake = false;
        const bool up = !ec && start(scn_cat, true).empty();
        why("started", up);
        if (up) {
            w->import_files({real_old / kNameA});
            pump_until([&] { return cat().size() == 1; }, Clock::now() + std::chrono::seconds(60));
            why("indexed", cat().size() == 1 && fill_index());
            const bool closed = close();
            const bool renamed = rename_folder(real_old, real_new);
            why("moved", closed && renamed);
            const std::string again = start(scn_cat, false);
            why("reopened", again.empty());
            if (again.empty()) {
                pump_until([&] { return !w->missing_checking(); }, Clock::now() + std::chrono::seconds(30));
                size_t n_boxes = 0;
                w->show_box = [&](QMessageBox&) { ++n_boxes; };
                w->ask_locate_file = [&](const fs::path&, const std::wstring&) { return real_new / kNameA; };
                why("entry_stored", w->folder_index().get(cat()[0]).has_value());
                w->locate_photo(0);
                pump_until([&] { return cat().size() == 1 && cat()[0].path.parent_path() == real_new; }, Clock::now() + std::chrono::seconds(60));
                why("relinked", cat().size() == 1 && cat()[0].path.parent_path() == real_new);
                why("no_box", n_boxes == 0);
            }
            close();
        }
        use_fake = true;
        check("real_header", why.s.empty(), why.s);
    }

    // ---- big (I5): 3,708 small photos, a paste over all of them, the folder renamed, one run_relink; the UI thread's longest gap
    {
        Why why;
        std::error_code ec;
        fs::create_directories(big_files / L"orig", ec);
        constexpr int kBig = 3708;
        std::vector<fs::path> list;
        for (int i = 0; i < kBig; ++i) {   // small files of their own bytes (the stand-in reader says what they are; nothing here is decoded)
            const fs::path f = big_files / L"orig" / std::format("IMG_{:04d}.JPG", i);
            std::ofstream(f, std::ios::binary) << "synthetic photo " << i;
            list.push_back(f);
        }
        const bool started = start(big_cat, true).empty();
        why("started", started);
        double max_gap = -1, median = -1;
        if (started) {
            w->import_files(list);
            pump_until([&] { return cat().size() == size_t(kBig); }, Clock::now() + std::chrono::seconds(60));
            settle(300);
            why("imported", cat().size() == size_t(kBig));
            if (cat().size() != size_t(kBig)) print_line(std::format("selftest-relink: big import: {} of {} listed, files {}, status={}", cat().size(), kBig, list.size(), narrow(w->status())), o.report);
            for (const PhotoRef& p : cat()) w->edits()->save(synth_record(p, 0.2, 2));   // a record each (their files cannot be decoded: the records are made directly)
            w->edits()->flush();
            why("filled", fill_index());
            // four photos with no index entry yet: an idle batch reads them while the relink starts (C1: the worker must not meet the window's stores)
            constexpr size_t kExtraBig = 4;
            std::vector<fs::path> late;
            for (size_t i = 0; i < kExtraBig; ++i) {
                late.push_back(big_files / L"orig" / std::format("LATE_{:04d}.JPG", i));
                std::ofstream(late.back(), std::ios::binary) << "late photo " << i;
            }
            w->import_files(late);
            pump_until([&] { return cat().size() == size_t(kBig) + kExtraBig; }, Clock::now() + std::chrono::seconds(60));
            settle(300);
            // two worker-size relinks of the same photos: (1) with a slow idle batch in flight and cell clicks during the run (C1); (2) with every photo picked and no click (I1, N3)
            const auto big_run = [&](const fs::path& from, const fs::path& to, bool stress) {
            const std::string tag = stress ? "stress" : "select_all";
            if (!stress) w->select_all();   // I1: every cell is picked while the list is rekeyed
            const size_t picked_before = w->grid()->selection().count();
            if (!stress)   // the photos at their new place need their index entries (the batches read them; the unreadable LATE_ files are tried once)
                why("index_again", pump_until(
                                       [&] {
                                           idle = 10'000;
                                           w->index_ahead_tick();
                                           idle = 0;
                                           return !w->index_ahead_running() && !w->folder_index().busy();
                                       },
                                       Clock::now() + std::chrono::seconds(120)));
            why(tag + "_renamed", rename_folder(from, to));
            std::vector<MissingPhoto> missing;
            for (const PhotoRef& p : cat())
                if (p.path.filename().string().starts_with("IMG_")) missing.push_back({p, w->folder_index().get(p)});
            std::vector<RelinkCandidate> candidates;
            const std::atomic<bool> stop{false};
            for (const PhotoRef& f : scan_photos(to, false, stop)) {
                RelinkCandidate c;
                c.file = f;
                candidates.push_back(c);
            }
            const RelinkPlan plan = plan_relink(missing, candidates, w->relink_reader(), stop);
            print_line("selftest-relink: big: planned", o.report);
            why("found_all", plan.found.size() == size_t(kBig));
            const std::vector<RelinkPair> pairs = with_copy_pairs(plan.found, cat());
            why("worker_size", pairs.size() > 64);
            const size_t journal_size = w->journal()->size();
            std::vector<double> gaps;
            Clock::time_point last = Clock::now();
            QTimer tick;
            tick.setTimerType(Qt::PreciseTimer);
            QObject::connect(&tick, &QTimer::timeout, [&] {
                const Clock::time_point now = Clock::now();
                gaps.push_back(ms_of(now - last));
                last = now;
            });
            tick.start(10);
            bool done = false;
            size_t moved_n = 0;
            if (stress) {
                fake.delay_ms = 400;   // the slow idle batch is in flight when the relink starts (the plan above read at full speed)
                idle = 10'000;
                w->index_ahead_tick();
                idle = 0;
                why("batch_in_flight", w->index_ahead_running());
            }
            last = Clock::now();
            w->run_relink(pairs, [&](size_t moved_count, const std::vector<RelinkSkip>&) {
                done = true;
                moved_n = moved_count;
            });
            why(tag + "_found_are_originals", !done && w->is_original(pairs.front().to.path) && w->is_original(pairs.back().to.path));   // plan 31: a running export never writes over them
            bool gamut_refused = true;
            size_t stress_clicks = 0;   // C1: Ctrl+click on cells while the worker runs (the strips and the stores they read are the window's own copies)
            pump_until(
                [&] {
                    if (stress && !done && stress_clicks == 50) {   // N2: a gamut change during the worker run is refused
                        const OutputGamut g0 = w->output_gamut();
                        w->set_output_gamut(g0 == OutputGamut::Oklch ? OutputGamut::Cam16Classic : OutputGamut::Oklch);
                        gamut_refused = w->output_gamut() == g0;
                    }
                    if (stress && !done && stress_clicks < 400) {
                        click_cell_of(w->grid(), (stress_clicks * 7) % 200, stress_clicks % 5 == 0 ? Qt::NoModifier : Qt::ControlModifier);
                        ++stress_clicks;
                    }
                    return done;
                },
                Clock::now() + std::chrono::seconds(240));
            print_line(std::format("selftest-relink: big: run ended done={}", done), o.report);
            settle(300);
            tick.stop();
            fake.delay_ms = 0;
            const double run_gap = gaps.empty() ? 0 : *std::max_element(gaps.begin(), gaps.end());
            why(tag + "_moved_all", done && moved_n == size_t(kBig));
            why(tag + "_list", cat().size() == size_t(kBig) + kExtraBig && std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.path.parent_path() == to; }) == std::ptrdiff_t(kBig));
            why(tag + "_journal_same", w->journal()->size() == journal_size);
            if (stress) why("stress_ran", stress_clicks > 0 && gamut_refused);
            if (!stress) {
                // I1, N3: every photo was picked before and no click came during the run: after it every cell of the new list is picked, by its new key
                const std::vector<size_t> sel = w->grid()->selection().indices();
                bool keys = picked_before == size_t(kBig) + kExtraBig && sel.size() == w->source().photos.size() && w->source().photos.size() == cat().size();
                for (const size_t i : sel) keys = keys && i < w->source().photos.size() && (w->source().photos[i].path.filename().string().starts_with("LATE_") || w->source().photos[i].path.parent_path() == to);
                why("select_all_kept_by_new_keys", keys);
                max_gap = run_gap;   // the gap of the run without clicks is the one bounded
                median = median_of(gaps);
            }
            print_line(std::format("selftest-relink: perf: {} relink_refresh_ms={} gap_ms={:.1f} stress_clicks={}", tag, w->relink_refresh_ms, run_gap, stress_clicks), o.report);
            };
            big_run(big_files / L"orig", big_files / L"moved", true);
            big_run(big_files / L"moved", big_files / L"moved_again", false);
#ifdef NDEBUG
            why("gap", max_gap <= 100.0);   // the brief's bound, asserted in a release build only (task 6 measures it); a debug build prints the number
#endif
            // plan 32 task 2 (K5): the folder of 3,708 photos with records opened: nothing changed (5 times), then every file's time changed
            {
                const size_t errors_before = errors;   // each open tries the first photo, a text file
                const fs::path dir = big_files / L"moved_again";
                w->set_mode(Mode::Grid);
                const auto open_ms = [&] {
                    settle(300);
                    const Clock::time_point t = Clock::now();
                    w->open_folder(dir);
                    return ms_of(Clock::now() - t);
                };
                open_ms();
                std::vector<double> same;
                for (int k = 0; k < 5; ++k) same.push_back(open_ms());
                const std::vector<PhotoRef> before = w->source().photos;
                std::vector<double> look;   // what follow_changed_files adds to an open with nothing changed (the copy of the list add_to_catalog makes too)
                for (int k = 0; k < 21; ++k) {
                    const Clock::time_point t = Clock::now();
                    const std::vector<PhotoRef> copy = before;
                    why("nothing_changed", follow_changed_files(copy, cat(), *w->edits(), nullptr).changed == 0);
                    look.push_back(ms_of(Clock::now() - t));
                }
                std::error_code tec;
                for (const PhotoRef& p : before)
                    if (!tec) fs::last_write_time(p.path, fs::last_write_time(p.path, tec) + std::chrono::hours(1), tec);
                const Watched all_changed = watched([&] { w->open_folder(dir); });
                why("changed_ended", all_changed.ended && all_changed.bar);
#ifdef NDEBUG
                why("changed_gap", all_changed.gap < 100.0);
#endif
                why("changed_times_set", !tec && before.size() == size_t(kBig) + kExtraBig);   // the late ones moved with the folder; they have no record
                size_t kept = 0;
                for (const PhotoRef& p : w->source().photos) kept += record(p).has_value();
                why("changed_records_follow", kept == size_t(kBig));
                print_line(std::format("selftest-relink: perf: open_folder_same_ms={:.1f} [{:.1f} {:.1f} {:.1f} {:.1f} {:.1f}] follow_same_ms={:.2f} open_folder_all_changed_ms={:.1f} gap_ms={:.1f} records={}",
                                       median_of(same), same[0], same[1], same[2], same[3], same[4], median_of(look), all_changed.ms, all_changed.gap, kept), o.report);
                settle(300);
                errors = errors_before;
            }
            close();
        }
        print_line(std::format("selftest-relink: perf: relink_ui_gap_ms={:.1f} median_ms={:.1f}", max_gap, median), o.report);
        check("big", why.s.empty(), why.s);
    }

    // config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        // the load errors are expected: the extras' bytes are a NEF named .JPG, the missing_set photo is gone, the big photos are text (printed above)
        check("config", user && cc0_same && errors <= 6, std::format("user={},cc0={},load_errors={}", user, cc0_same, errors));
    }
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
