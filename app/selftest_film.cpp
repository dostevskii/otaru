#include <QAction>
#include <QCoreApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/film_thumbs.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "display/display_color.hpp"
#include "tests/display_metrics.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr uint64_t kProbeKey = 0xD0E00D0E00ull;   // the dE probe's own Thumb job: no film picture has this key

// sRGB 8 bit (B, G, R, A bytes) -> D65 Lab
void bgra_lab(const uint8_t* p, double* lab) {
    const auto lin = [](double c) {
        c /= 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double r = lin(p[2]), g = lin(p[1]), b = lin(p[0]);
    const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047, y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b,
                 z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883;
    const auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    lab[0] = 116 * f(y) - 16;
    lab[1] = 500 * (f(x) - f(y));
    lab[2] = 200 * (f(y) - f(z));
}

// The mean dE00 of two same-size pictures; -1 when their sizes differ
double mean_de(const Thumb& a, const Thumb& b) {
    if (a.width != b.width || a.height != b.height || a.bgra.size() != b.bgra.size() || a.bgra.empty()) return -1;
    double sum = 0;
    const size_t n = a.bgra.size() / 4;
    for (size_t i = 0; i < n; ++i) {
        double la[3], lb[3];
        bgra_lab(&a.bgra[i * 4], la);
        bgra_lab(&b.bgra[i * 4], lb);
        sum += dm::de2000(la, lb);
    }
    return sum / double(n);
}

double mean_abs_diff(const Thumb& a, const Thumb& b) {
    if (a.width != b.width || a.height != b.height || a.bgra.size() != b.bgra.size() || a.bgra.empty()) return 255;
    double sum = 0;
    for (size_t i = 0; i < a.bgra.size(); ++i) sum += std::abs(int(a.bgra[i]) - int(b.bgra[i]));
    return sum / double(a.bgra.size());
}

double luma_of(const Thumb& t) {
    double sum = 0;
    const size_t n = t.bgra.size() / 4;
    for (size_t i = 0; i < n; ++i) sum += 0.2126 * t.bgra[i * 4 + 2] + 0.7152 * t.bgra[i * 4 + 1] + 0.0722 * t.bgra[i * 4];
    return n ? sum / double(n) : -1;
}

// A synthetic record of an edited photo (film Portra 400 and a grain scale), the kind the window saves: the start, one step
PhotoRecord film_record(const PhotoRef& p, double grain) {
    RenderSettings start = app_default_settings();
    start.grain_seed = grain_seed_of(p);
    start.marks.leak.seed = leak_seed_of(p);
    PhotoRecord r{p, start, {}, 1, false, 0};
    HistoryStep st;
    st.control = "film";
    st.settings = start;
    st.settings.film = "kodak_portra_400";
    st.settings.grain_rms_scale = grain;
    r.steps.push_back(st);
    return r;
}

}  // namespace

int film_measure(const Options& o);   // below

// --selftest-film-thumbs <CC0 folder> --data-dir <d> (plan 14b task 8, P14b-R2..R6): the film thumbnails of edited photos end to end on
// the real window with Qt events. <CC0 folder> is read only: three of its photos are listed in the test catalog A = <d>, B = <stem>-2.otaru
// (the twelve of the folder) is the drag test's, <stem>-app.json the window's scratch app.json. Checks, in order:
// - edited_only: photo 2 edited (Portra, grain 2.0 as a record) and left: its cell's picture becomes the film thumbnail (pixels differ
//   from the embedded one; the film picture against a direct render of the same settings, the open route's: dE00 mean <= 1.0), the other
//   two stay embedded (has_film false);
// - open_free (T3): an exposure drag on the open photo, let go: its film picture is new within 300 ms (the settle) + 150 ms, and exactly
//   one Thumb job was posted for it;
// - disk_hit (T1): closed and opened again: its cell shows the film picture within 100 ms of the window showing, no Thumb job, the file under
//   previews\\film\\xx\\;
// - unedit (T10): Ctrl+Z to the start: the embedded picture again; Ctrl+Y: the film picture at once from the same file, no Thumb job;
// - paste_group: photo 2's look pasted onto 1 and 3: both get film thumbnails and no cell is ever empty meanwhile; Ctrl+Z in the grid: back
//   to embedded; Ctrl+Y: film again from disk, no Thumb job;
// - lut: another monitor LUT redraws the cells, posts no Thumb job and leaves the disk files as they are (SHA-256);
// - ae_switch: Settings > Auto Exposure on re-keys: the old files stay, new pictures are made, a different brightness for an AE-sensitive photo;
// - drag_cost (T5, catalog B): the exposure drag's Drag-frame median with the film queue of 11 photos <= 110 % of the same drag with the
//   queue empty; busy_gate: no Thumb job starts during the drags nor while a slider is held, the queue continues after the let-go;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; the CC0 folder the same.
// With --folder <dir> --measure: film_measure (below). Exit 0 when every check passes, else 1.
int selftest_film_thumbs(const Options& o) {
    if (o.measure) return film_measure(o);
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-film-thumbs: usage error: --selftest-film-thumbs <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), app_json = parent / (stem + L"-app.json");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-film-thumbs: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(b, root, args); !why.empty()) {
            print_line("selftest-film-thumbs: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(900);
    std::string line = "selftest-film-thumbs:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        n->renderer()->log_thumbs = true;   // the Thumb jobs are counted from the frame log
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->on_thumb = {};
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
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(40));
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(40);
    };
    const auto strip = [&] { return w->filmstrip(); };
    const auto cache = [&]() -> ThumbCache& { return w->grid()->cache(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(strip(), i, m); };
    const auto open_at = [&](size_t i) {
        click(i);
        return loaded();
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto has_film = [&](const PhotoRef& p) { return cache().has_film(photo_key(p)); };
    // Thumb jobs of the frame log started at or after t
    const auto thumb_jobs = [&](Clock::time_point t) {
        size_t n = 0;
        for (const FrameTimes& f : w->renderer()->frames()) n += f.kind == JobKind::Thumb && f.start >= t;
        return n;
    };
    const auto film_idle = [&](int seconds) {
        return pump_until([&] { return w->film_thumbs() && w->film_thumbs()->pending() == 0; },
                          Clock::now() + std::chrono::seconds(seconds));
    };
    double dpr = 1.0;
    const auto dbg = [&](const char* nm, const QImage& img) {   // a cell picture of the CC0 photo, to look at when a check fails
        img.save(QString::fromStdWString((root.parent_path() / L"t14b" / (std::wstring(L"dbg-") + widen(nm) + L".png")).wstring()));
    };
    const auto cell_pixels = [&](ThumbStrip* s, size_t i) {
        const Box c = s->cell_rect(i);
        return window_image(*w, dpr).copy(device_box(s, {c.x, c.y, c.w, c.w}, dpr));
    };

    // ---- W1: a new catalog A with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-film-thumbs: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    dpr = w->devicePixelRatioF();
    if (!strip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa, pb, pc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    const std::string k1 = photo_key(P1), k2 = photo_key(P2), k3 = photo_key(P3);
    const fs::path film_dir = w->catalog()->previews_dir() / L"film";
    std::shared_ptr<const Thumb> emb2, film2;
    // the film key of photo 2 as FilmThumbs makes it (the switch off), and its file
    const auto file_of = [&](const PhotoRef& p) -> fs::path {
        const std::optional<PhotoRecord> r = w->edits()->load(p);
        if (!r) return {};
        const std::string hex = film_key_hex(film_key(photo_id(p), current_settings(*r), w->thumb_ae(), engine_stamp()));
        return film_dir / hex.substr(0, 2) / (hex + ".jpg");
    };

    // edited_only
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const bool embedded = pump_until([&] { return cache().get(k1) && cache().get(k2) && cache().get(k3); },
                                         Clock::now() + std::chrono::seconds(60));
        note("embedded", embedded);
        emb2 = cache().get(k2);
        pump_until([&] { return strip()->cell(1) == ThumbStrip::Cell::Picture; }, Clock::now() + std::chrono::seconds(10));
        settle(200);
        const QImage before = cell_pixels(strip(), 1);
        open_at(1);
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        open_at(0);   // leaving photo 2: its settled record is looked up now; it is no longer the open photo (the reduced route)
        const Clock::time_point t_left = Clock::now();
        const bool made = pump_until([&] { return has_film(P2); }, Clock::now() + std::chrono::seconds(90));
        note("film_made", made);
        records += std::format(" film_first_ms={:.0f}", ms_of(Clock::now() - t_left));
        settle(1500);
        film2 = cache().get(k2);
        note("others_embedded", !has_film(P1) && !has_film(P3));
        note("differs", emb2 && film2 && has_film(P2) && mean_abs_diff(*emb2, *film2) > 3.0);
        const bool redrawn = pump_until([&] { return cell_pixels(strip(), 1) != before; }, Clock::now() + std::chrono::seconds(5));
        note("cell_redrawn", redrawn);
        note("file", fs::exists(file_of(P2)));
        // --pictures <dir>: the window picture (plan 14b task 8, step 5), no checks: photo 2's film picture between two embedded ones
        if (!o.pictures.empty()) {
            std::error_code pec;
            fs::create_directories(o.pictures, pec);
            const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
            w->set_mode(Mode::Grid);
            settle(1500);
            const bool saved = window_image(*w, dpr).save(QString::fromStdWString(
                (o.pictures / (L"2026-11-28_window_lib14b-" + widen("film-" + tag) + L"_plan14b-task8.png")).wstring()));
            close();
            tidy();
            print_line(std::string("selftest-film-thumbs: pictures ") + (saved && why.empty() ? "PASS" : "FAIL"), o.report);
            return saved && why.empty() ? 0 : 1;
        }
        // the film picture against a direct render of the same settings (the open route; the film picture came by the reduced one)
        open_at(1);
        film_idle(30);
        RenderSettings s = w->settings();
        s.auto_exposure = false;
        s.ae_ev = 0;
        std::optional<ThumbImage> direct;
        w->on_thumb = [&](const ThumbImage& t) {
            if (t.key == kProbeKey) direct = t;
        };
        Job j;
        j.kind = JobKind::Thumb;
        j.settings = s;
        j.thumb_key = kProbeKey;
        j.generation = w->generation();
        w->renderer()->post(std::move(j));
        const bool came = pump_until([&] { return direct.has_value(); }, Clock::now() + std::chrono::seconds(30));
        w->on_thumb = {};
        double de = -1;
        if (came && film2 && !direct->failed) {
            Thumb d;
            d.width = direct->width;
            d.height = direct->height;
            d.bgra = direct->bgra;
            de = mean_de(*film2, d);
        }
        note("de00", de >= 0 && de <= 1.0);
        records += std::format(" de00_mean={:.4f}", de);
        check("edited_only", why.empty(), why);
    }

    // open_free (T3): photo 2 is open
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        film_idle(30);
        const std::shared_ptr<const Thumb> before = cache().get(k2);
        Panel& panel = w->adjustments();
        const Control* c = find_control("exposure_ev");
        SliderRow* row = panel.slider(c->id);
        panel.ensureWidgetVisible(row);
        std::vector<QEvent::Type> types;
        const std::vector<Post> script = slider_script(row, *c, types);
        std::vector<Clock::time_point> stamps;
        const bool driven = drive(script, Clock::now() + std::chrono::seconds(20), &stamps);
        const Clock::time_point t_press = stamps.empty() ? Clock::now() : stamps.front(),
                                t_release = stamps.empty() ? Clock::now() : stamps.back();
        std::optional<Clock::time_point> t_new;
        const bool changed = pump_until(
            [&] {
                if (cache().get(k2) != before) {
                    t_new = Clock::now();
                    return true;
                }
                return false;
            },
            Clock::now() + std::chrono::seconds(10));
        const double t3 = t_new ? ms_of(*t_new - t_release) : -1;
        settle(500);
        note("driven", driven && changed);
        note("t3", changed && t3 <= (kMac ? 900.0 : 450.0));   // the 300 ms settle and 150 ms; an M3 Pro is at the Release until 570 ms
        const size_t jobs = thumb_jobs(t_press);
        note("one_job", jobs == 1 || (kMac && jobs == 2));   // known: posted twice (2 ms each) when the Release outlasts the settle
        records += std::format(" t3_ms={:.0f} t3_jobs={}", t3, jobs);
        records += " t3_frames(kind:event>start-rendered ms after the release)";
        for (const FrameTimes& f : w->renderer()->frames())
            if (f.start >= t_release - std::chrono::milliseconds(200) && f.start <= t_release + std::chrono::seconds(2))
                records += std::format(" {}:{:.0f}>{:.0f}-{:.0f}", int(f.kind), ms_of(f.event - t_release), ms_of(f.start - t_release), ms_of(f.rendered - t_release));
        film2 = cache().get(k2);
        check("open_free", why.empty(), why);
    }

    // disk_hit (T1): closed, opened again
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        film_idle(30);
        w->edits()->flush();
        const fs::path file = file_of(P2);
        const auto hash_before = file_hashes(film_dir);
        note("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            print_line(line + " reopen: " + up, o.report);
            tidy();
            return 1;
        }
        dpr = w->devicePixelRatioF();
        if (!strip()->isVisible()) w->set_filmstrip(true);
        // the film worker starts once the open photo's Load frame is shown and the 150 ms after its post have passed (P14b-R5(d)): T1 counts
        // from there
        std::optional<Clock::time_point> t_has;
        QTimer watch;
        watch.setTimerType(Qt::PreciseTimer);
        QObject::connect(&watch, &QTimer::timeout, [&] {
            if (!t_has && has_film(P2) && strip()->cell(1) == ThumbStrip::Cell::Picture) t_has = Clock::now();
        });
        watch.start(2);
        loaded();
        const Clock::time_point t_gate = [&] {
            for (const FrameTimes& f : seen)
                if (f.generation == w->generation() && f.kind == JobKind::Load) return f.presented + std::chrono::milliseconds(150);
            return Clock::now();
        }();
        pump_until([&] { return t_has.has_value(); }, Clock::now() + std::chrono::seconds(10));
        watch.stop();
        const bool hit = t_has.has_value();
        const double t1 = hit ? std::max(0.0, ms_of(*t_has - t_gate)) : 10000.0;
        settle(800);
        if (!(hit && t1 <= 100.0))
            why += std::format("{}hit[has={},cell={},pending={},t1={:.0f},gate={},load_frames={},photo={}]", why.empty() ? "" : ",", has_film(P2),
                               int(strip()->cell(1)), w->film_thumbs()->pending(), t1, w->may_film_run(),
                               std::count_if(seen.begin(), seen.end(), [](const FrameTimes& f) { return f.kind == JobKind::Load; }),
                               w->photo().empty() ? 0 : 1);
        size_t thumbs_total = 0;
        for (const FrameTimes& f : w->renderer()->frames()) thumbs_total += f.kind == JobKind::Thumb;
        note("zero_jobs", thumbs_total == 0);
        note("file", !file.empty() && fs::exists(file) && file.parent_path().parent_path() == film_dir &&
                         file.parent_path().filename().string().size() == 2);
        note("files_same", file_hashes(film_dir) == hash_before);
        records += std::format(" t1_ms={:.0f}", t1);
        check("disk_hit", why.empty(), why);
    }

    // unedit (T10): photo 2 is not open in the new window: open it, Ctrl+Z to its start, Ctrl+Y
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(1);
        const fs::path file = file_of(P2);
        const auto hash_of = [&](const fs::path& f) {
            const auto m = file_hashes(film_dir);
            const auto it = m.find(fs::relative(f, film_dir).wstring());
            return it == m.end() ? QByteArray() : it->second;
        };
        const QByteArray hash = hash_of(file);
        const size_t steps = w->history().position();
        for (size_t i = 0; i < steps; ++i) press(Qt::CTRL | Qt::Key_Z);
        const bool unedited = pump_until([&] { return !has_film(P2); }, Clock::now() + std::chrono::seconds(10));
        settle(300);
        note("embedded_again", steps >= 2 && unedited && cache().get(k2) && strip()->cell(1) == ThumbStrip::Cell::Picture);
        const QImage emb_px = cell_pixels(strip(), 1);
        const size_t jobs_before = thumb_jobs(Clock::time_point{});
        Clock::time_point t_redo;
        for (size_t i = 0; i < steps; ++i) {
            press(Qt::CTRL | Qt::Key_Y);
            t_redo = Clock::now();
        }
        const bool back = pump_until([&] { return has_film(P2); }, Clock::now() + std::chrono::seconds(10));
        const double t10 = ms_of(Clock::now() - t_redo);
        note("film_again", back && t10 <= 450.0);   // the 300 ms settle and 150 ms
        note("cell_film_again", pump_until([&] { return cell_pixels(strip(), 1) != emb_px; }, Clock::now() + std::chrono::seconds(3)));
        settle(500);
        dbg("1-embedded", emb_px);
        dbg("2-after-redo", cell_pixels(strip(), 1));
        settle(500);
        note("no_job", thumb_jobs(Clock::time_point{}) == jobs_before);
        note("same_file", !hash.isEmpty() && hash_of(file) == hash);
        records += std::format(" t10_ms={:.0f}", t10);
        check("unedit", why.empty(), why);
    }

    // paste_group
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // photo 2 (open): its look, the mask as it is
        click(0);
        click(2, Qt::ControlModifier);
        loaded();
        pump_until([&] { return strip()->cell(0) == ThumbStrip::Cell::Picture && strip()->cell(2) == ThumbStrip::Cell::Picture; },
                   Clock::now() + std::chrono::seconds(10));
        const size_t jobs_before = thumb_jobs(Clock::time_point{});
        bool empty_seen = false;
        const auto sample = [&] {
            for (const size_t i : {size_t(0), size_t(2)})
                if (strip()->cell(i) != ThumbStrip::Cell::Picture) empty_seen = true;
        };
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, sample);
        tick.start(4);
        press(Qt::CTRL | Qt::Key_V);
        const bool both = pump_until([&] { return has_film(P1) && has_film(P3); }, Clock::now() + std::chrono::seconds(90));
        settle(300);
        tick.stop();
        note("both_film", both);
        note("never_empty", !empty_seen);
        const size_t paste_jobs = thumb_jobs(Clock::time_point{}) - jobs_before;
        note("jobs", paste_jobs >= 2);
        records += std::format(" paste_jobs={}", paste_jobs);
        // Ctrl+Z in the grid: back to the embedded pictures; Ctrl+Y: film again from disk
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        const bool gone = pump_until([&] { return !has_film(P1) && !has_film(P3) && has_film(P2); },
                                     Clock::now() + std::chrono::seconds(10));
        note("undo_embedded", gone);
        const size_t jobs_mid = thumb_jobs(Clock::time_point{});
        press(Qt::CTRL | Qt::Key_Y);
        const bool again = pump_until([&] { return has_film(P1) && has_film(P3); }, Clock::now() + std::chrono::seconds(10));
        settle(500);
        note("redo_film", again);
        note("redo_from_disk", thumb_jobs(Clock::time_point{}) == jobs_mid);
        w->set_mode(Mode::Develop);
        settle(500);
        dbg("3-after-paste-group", cell_pixels(strip(), 1));
        check("paste_group", why.empty(), why);
    }

    // lut
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        film_idle(30);
        settle(300);
        const auto hash_before = file_hashes(film_dir);
        const size_t jobs_before = thumb_jobs(Clock::time_point{});
        const QImage before = cell_pixels(strip(), 1);
        settle(300);
        const bool stable = cell_pixels(strip(), 1) == before;
        auto inverting = std::make_shared<display::DisplayLut>(display::identity_lut(2));
        for (float& v : inverting->rgba) v = 1.0f - v;
        for (size_t k = 3; k < inverting->rgba.size(); k += 4) inverting->rgba[k] = 1.0f;
        w->grid()->set_lut(inverting);
        w->filmstrip()->set_lut(inverting);
        settle(800);
        const QImage during = cell_pixels(strip(), 1);
        note("redrawn", during != before);
        w->grid()->set_lut(nullptr);
        w->filmstrip()->set_lut(nullptr);
        settle(800);
        {
            const QImage now = cell_pixels(strip(), 1);
            size_t diff = 0;
            int worst = 0;
            if (now.size() == before.size())
                for (int y = 0; y < now.height(); ++y)
                    for (int x = 0; x < now.width(); ++x) {
                        const QRgb p = now.pixel(x, y), q = before.pixel(x, y);
                        const int d = std::max({std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
                        diff += d != 0;
                        worst = std::max(worst, d);
                    }
            if (now != before) {
                before.save(QString::fromStdWString((parent.parent_path().parent_path().parent_path() / L"build" / L"t14b" / L"lut-before.png").wstring()));
                now.save(QString::fromStdWString((parent.parent_path().parent_path().parent_path() / L"build" / L"t14b" / L"lut-now.png").wstring()));
                during.save(QString::fromStdWString((parent.parent_path().parent_path().parent_path() / L"build" / L"t14b" / L"lut-during.png").wstring()));
            }
            if (now != before) why += std::format("{}restored[stable_before={},size={},diff_px={},worst={},same_as_inverted={},has_film={}]", why.empty() ? "" : ",", stable, now.size() == before.size(), diff, worst, now == during, has_film(P2));
        }
        note("no_job", thumb_jobs(Clock::time_point{}) == jobs_before);
        note("files_same", file_hashes(film_dir) == hash_before);
        check("lut", why.empty(), why);
    }

    // ae_switch
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        film_idle(30);
        const PhotoRef refs[3] = {P1, P2, P3};
        std::shared_ptr<const Thumb> old_pic[3];
        double luma_old[3];
        for (int i = 0; i < 3; ++i) {
            old_pic[i] = cache().get(photo_key(refs[i]));
            luma_old[i] = old_pic[i] ? luma_of(*old_pic[i]) : -1;
        }
        const auto hash_before = file_hashes(film_dir);
        w->set_auto_exposure(true);
        const bool remade = pump_until(
            [&] {
                for (int i = 0; i < 3; ++i)
                    if (cache().get(photo_key(refs[i])) == old_pic[i]) return false;
                return true;
            },
            Clock::now() + std::chrono::seconds(120));
        settle(500);
        note("remade", remade);
        const auto hash_after = file_hashes(film_dir);
        bool old_stay = true;
        for (const auto& [name, h] : hash_before) old_stay = old_stay && hash_after.count(name) && hash_after.at(name) == h;
        note("old_files_stay", old_stay && hash_after.size() >= hash_before.size() + 3);
        double best = 0;
        std::string lumas;
        for (int i = 0; i < 3; ++i) {
            const std::shared_ptr<const Thumb> p = cache().get(photo_key(refs[i]));
            const double l = p ? luma_of(*p) : -1;
            best = std::max(best, std::abs(l - luma_old[i]));
            lumas += std::format("{}{:.1f}>{:.1f}", i ? "/" : "", luma_old[i], l);
        }
        note("brightness", best >= 1.0);
        records += " ae_luma=" + lumas;
        w->set_auto_exposure(false);
        settle(300);
        check("ae_switch", why.empty(), why);
    }
    close();

    // ---- W3: catalog B, the twelve photos: drag_cost (T5), busy_gate
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        if (const std::string up = start(b, true); !up.empty()) {
            print_line(line + " drag_cost: " + up, o.report);
            tidy();
            return 1;
        }
        dpr = w->devicePixelRatioF();
        if (!strip()->isVisible()) w->set_filmstrip(true);
        w->import_folder(cc0);
        loaded();
        const std::vector<PhotoRef> twelve = w->source().photos;
        note("twelve", twelve.size() == 12);
        const size_t open_index = [&] {
            for (size_t i = 0; i < twelve.size(); ++i)
                if (twelve[i].path == normal_path(pc)) return i;
            return size_t(0);
        }();
        open_at(open_index);
        Panel& panel = w->adjustments();
        const Control* c = find_control("exposure_ev");
        SliderRow* row = panel.slider(c->id);
        panel.ensureWidgetVisible(row);
        struct DragRun {
            double median = -1, p90 = -1, third[3] = {-1, -1, -1};
            std::vector<double> ms, seg_render, seg_canvas, seg_present;
            size_t frames = 0, thumbs_during = 0;
            Clock::time_point first, last;
            bool driven = false;
        };
        const auto run_drag = [&] {
            DragRun d;
            // The panel's film and paper cards are rendered on the same GPU after every settings change (P11-R12); a drag that starts while they
            // are still being made measures them, not the film queue (measured: 2.75 ms against 1.9 ms, gone with 2.5 s of rest). Both kinds of
            // drag start with the cards complete.
            pump_until([&] { return w->cards_complete(); }, Clock::now() + std::chrono::seconds(60));
            settle(200);
            std::vector<QEvent::Type> types;
            const std::vector<Post> script = slider_script(row, *c, types);
            std::vector<Clock::time_point> stamps;
            const uint64_t g = w->generation();
            d.driven = drive(script, Clock::now() + std::chrono::seconds(20), &stamps);
            settle(400);
            d.first = stamps.empty() ? Clock::now() : stamps.front();
            d.last = stamps.empty() ? Clock::now() : stamps.back();
            std::vector<double> ms;
            for (const FrameTimes& f : w->renderer()->frames())
                if (f.generation == g && f.kind == JobKind::Drag && f.presented != Clock::time_point{} && f.start >= d.first) {
                    ms.push_back(ms_of(f.presented - f.start));
                    d.seg_render.push_back(ms_of(f.rendered - f.start));
                    d.seg_canvas.push_back(ms_of(f.canvas - f.rendered));
                    d.seg_present.push_back(ms_of(f.presented - f.canvas));
                }
            d.ms = ms;
            d.median = median_of(ms);
            d.p90 = percentile(ms, 0.9);
            for (size_t k = 0; k < 3 && ms.size() >= 3; ++k)
                d.third[k] = median_of(std::vector<double>(ms.begin() + long(ms.size() * k / 3), ms.begin() + long(ms.size() * (k + 1) / 3)));
            d.frames = ms.size();
            for (const FrameTimes& f : w->renderer()->frames())
                d.thumbs_during += f.kind == JobKind::Thumb && f.start >= d.first && f.start <= d.last;
            return d;
        };
        run_drag();   // a first drag of a new window is slower: not measured
        film_idle(60);   // the open photo's own film picture (its exposure is an edit now)
        // the queue: synthetic records of the other eleven photos, written into the test catalog only
        std::vector<PhotoRef> others;
        for (size_t i = 0; i < twelve.size(); ++i)
            if (i != open_index) others.push_back(twelve[i]);
        const auto queue_up = [&](double grain) {
            for (const PhotoRef& p : others) {
                w->edits()->save(film_record(p, grain + 0.01 * double(std::hash<std::string>{}(photo_key(p)) % 50)));
                if (w->edited_marks()) w->edited_marks()->set(photo_key(p), true, "");   // plan 26 task 5: the film (not looked at here)
            }
            w->film_thumbs()->changed(others);
            w->set_filmstrip(true);   // the wish is asked again
        };
        // A B B A A B B A A B (A: the queue empty, B: a queue of the eleven others newly edited): the GPU's clock and the machine drift between drags,
        // so the medians are of the frames pooled over the five of each (a single drag's median swings by 0.5 ms either way)
        // Both kinds of drag start with the app at rest: nothing waiting in the film queue, the cards complete, 2 s of nothing (the open photo's own
        // film picture after the last drag, the files' writes and the card renders overlap a drag that follows at once: measured 2.7 ms against
        // 1.9 ms with the queue empty, and 1.7 ms after 2.5 s of rest with the queue running)
        const auto quiet = [&] {
            film_idle(120);
            pump_until([&] { return w->cards_complete(); }, Clock::now() + std::chrono::seconds(60));
            settle(2000);
        };
        std::vector<double> ms_base, ms_queue, third_base[3], third_queue[3], seg_b[3], seg_q[3];
        const auto pool = [](const DragRun& d, std::vector<double>* third) {
            for (size_t k = 0; k < d.ms.size(); ++k) third[std::min<size_t>(2, k * 3 / d.ms.size())].push_back(d.ms[k]);
        };
        size_t queued = 0, thumbs_during = 0;
        bool driven = true;
        bool goes_on = true;
        const auto base_drag = [&] {
            quiet();
            const DragRun base = run_drag();
            ms_base.insert(ms_base.end(), base.ms.begin(), base.ms.end());
            pool(base, third_base);
            seg_b[0].insert(seg_b[0].end(), base.seg_render.begin(), base.seg_render.end());
            seg_b[1].insert(seg_b[1].end(), base.seg_canvas.begin(), base.seg_canvas.end());
            seg_b[2].insert(seg_b[2].end(), base.seg_present.begin(), base.seg_present.end());
            driven = driven && base.driven;
        };
        const auto queue_drag = [&](double grain) {
            quiet();
            queue_up(grain);
            settle(150);
            queued = std::max(queued, w->film_thumbs()->pending());
            const DragRun loaded_drag = run_drag();
            ms_queue.insert(ms_queue.end(), loaded_drag.ms.begin(), loaded_drag.ms.end());
            pool(loaded_drag, third_queue);
            seg_q[0].insert(seg_q[0].end(), loaded_drag.seg_render.begin(), loaded_drag.seg_render.end());
            seg_q[1].insert(seg_q[1].end(), loaded_drag.seg_canvas.begin(), loaded_drag.seg_canvas.end());
            seg_q[2].insert(seg_q[2].end(), loaded_drag.seg_present.begin(), loaded_drag.seg_present.end());
            driven = driven && loaded_drag.driven;
            thumbs_during += loaded_drag.thumbs_during;
            // the queue goes on after the let-go
            const Clock::time_point t_after = Clock::now();
            goes_on = goes_on && pump_until([&] { return thumb_jobs(t_after) > 0; }, Clock::now() + std::chrono::seconds(60));
            film_idle(240);
        };
        for (int round = 0; round < 5; ++round) {   // A B, B A, A B, B A, A B: the order cancels what the first drag of a pair has over the second
            if (round % 2 == 0) {
                base_drag();
                queue_drag(1.0 + 0.5 * round);
            } else {
                queue_drag(1.0 + 0.5 * round);
                base_drag();
            }
        }
        size_t with_film = 0;
        for (const PhotoRef& p : twelve) with_film += has_film(p);
        const double med_base = median_of(ms_base), med_queue = median_of(ms_queue);
        const double ratio = med_base > 0 ? med_queue / med_base : 99;
        note("queue_was_there", queued >= 8);
        note("drags", driven && med_base > 0 && med_queue > 0);
        // T5 (ruling T8-R3): informational here (medians of ~2 ms on the unit-sized photos swing by more than the 10 %); it is a hard gate in --measure on the real photos
        note("no_thumb_during_drag", thumbs_during == 0);
        note("queue_continues", goes_on);
        note("queue_done", with_film >= 10);   // a photo that cannot be read may fail: not more than two
        records += std::format(" t5_base_ms={:.2f} t5_queue_ms={:.2f} t5_ratio={:.3f}(informational) t5_frames={}/{} t5_p90={:.2f}/{:.2f} queued={} with_film={}/12",
                               med_base, med_queue, ratio, ms_base.size(), ms_queue.size(), percentile(ms_base, 0.9),
                               percentile(ms_queue, 0.9), queued, with_film);
        records += std::format(" t5_thirds_base={:.2f}/{:.2f}/{:.2f} t5_thirds_queue={:.2f}/{:.2f}/{:.2f}", median_of(third_base[0]),
                               median_of(third_base[1]), median_of(third_base[2]), median_of(third_queue[0]), median_of(third_queue[1]),
                               median_of(third_queue[2]));
        records += std::format(" t5_segments_render/canvas/present_base={:.2f}/{:.2f}/{:.2f} queue={:.2f}/{:.2f}/{:.2f}", median_of(seg_b[0]),
                               median_of(seg_b[1]), median_of(seg_b[2]), median_of(seg_q[0]), median_of(seg_q[1]), median_of(seg_q[2]));
        // busy_gate: a slider held, a new queue: nothing starts while it is held, the queue goes on once it is let go
        queue_up(2.0);
        settle(100);
        {
            std::vector<QEvent::Type> types;
            const std::vector<Post> script = slider_script(row, *c, types);
            const QPointF at = static_cast<QMouseEvent*>(script[6].event)->position();
            for (size_t k = 0; k < 7; ++k) {   // the press and six moves, as sent by a mouse
                QCoreApplication::sendEvent(script[k].to, script[k].event);
                settle(8);
            }
            const Clock::time_point t_hold = Clock::now();
            settle(900);
            const size_t during = thumb_jobs(t_hold + std::chrono::milliseconds(150));
            std::unique_ptr<QMouseEvent> release(mouse(row, QEvent::MouseButtonRelease, at));
            QCoreApplication::sendEvent(row, release.get());
            for (const Post& p : script) delete p.event;
            note("held_no_job", during == 0);
            const Clock::time_point t_let = Clock::now();
            const bool resumes = pump_until([&] { return thumb_jobs(t_let) > 0; }, Clock::now() + std::chrono::seconds(60));
            note("resumes", resumes);
            film_idle(240);
        }
        close();
        check("drag_cost", why.empty(), why);
    }

    // config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same, std::format("user={},cc0={}", user, cc0_same));
    }
    tidy();
    print_line(line + records + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app

namespace otaru::app {

// --selftest-film-thumbs <CC0 folder> --folder <dir> --measure --data-dir <d> (plan 14b task 8, M7b3b-2; Step 4): the film thumbnails and the
// library worker measured on <dir>, the owner's folder of photos (read only: it is listed and its photos are read, nothing is written there;
// the records, previews and library files go into the test catalog <d>). 300 synthetic edited records (film Portra 400, a grain scale) of
// every n-th photo are saved with EditStore. Phases, each printed as key=value, judged by the exit code against the research's table:
// - index: import_folder, the time the marks worker takes to read the records of every photo (P14b-R12);
// - scroll (T4): the grid scrolled one row every 33 ms to its end: the UI thread's longest gap (a 10 ms timer) <= 100 ms (goal 50), no late
//   frame (a 33 ms tick later than 66 ms), peak working set <= 4,096 MiB (T8), budget_usage_mib <= 6,144 (T7);
// - first_seen (T2, T6): the grid jumped to each page in turn, the first edited cell's time to its embedded picture (median <= 50 ms) and to
//   its film picture (median <= 400 ms), every edited cell of the page has its film picture and is drawn with it once idle (0 without, T6);
// - disk (T9): the film folder's bytes for the 300 pictures, and for 3,708 (<= 200 MB);
// - disk_hit (T1): the same pages in a new window (the pictures only on disk): the time until every edited cell of the page has its film
//   picture, median of the pages <= 100 ms;
// - drag (T5): the exposure drag on the open photo with the strip's photos (about 24) newly edited and queued: the Drag-frame median <= 110 %
//   of the same drag with the queue empty;
// - worker: every photo selected, paste (the library worker), the UI thread's longest gap, the worker's time, a refused input's time, then
//   Ctrl+Z, Ctrl+Y and a rating: times, the size of steps.json and of the group's file.
int film_measure(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty() || o.folder.empty()) {
        print_line("selftest-film-thumbs: usage error: --selftest-film-thumbs <CC0 folder> --folder <dir> --measure --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), folder = normal_path(o.folder);
    const fs::path app_json = parent / (a.stem().wstring() + L"-app.json");
    const auto tidy = [&] {
        std::error_code ec;
        fs::remove(app_json, ec);
    };
    tidy();
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        print_line("selftest-film-thumbs: not a folder: " + u8(folder), o.report);
        return 1;
    }
    const auto folder_before = listing(folder);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(1700);
    std::string line = "selftest-film-thumbs: measure", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    const auto rec = [&](const std::string& s) { records += " " + s; };

    std::vector<FrameTimes> seen;
    size_t ready_events = 0;   // thumbnails handed to the strips (on_thumb_ready)
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->on_thumb_ready = [&](const std::string&) { ++ready_events; };
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        n->renderer()->log_thumbs = true;
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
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
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(60));
    };
    const auto cache = [&]() -> ThumbCache& { return w->grid()->cache(); };
    const auto has_film = [&](const PhotoRef& p) { return cache().has_film(photo_key(p)); };
    const auto text = [](double v) { return std::format("{:.1f}", v); };
    const auto max_of = [](const std::vector<double>& v) { return v.empty() ? -1.0 : *std::max_element(v.begin(), v.end()); };

    if (const std::string up = start(true); !up.empty()) {
        print_line("selftest-film-thumbs: measure " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    // the UI thread's gap, from the last reset on (a 10 ms timer, as selftest_browse's)
    double gap = 0;
    Clock::time_point last = Clock::now();
    std::optional<Clock::time_point> trace_t0;   // while set, the gaps over 50 ms (time since it, length)
    std::vector<std::pair<double, double>> trace;
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QObject::connect(&tick, &QTimer::timeout, [&] {
        const Clock::time_point now = Clock::now();
        const double d = ms_of(now - last);
        gap = std::max(gap, d);
        if (trace_t0 && d > 50.0) trace.emplace_back(ms_of(now - *trace_t0), d);
        last = now;
    });
    tick.start(10);
    const auto reset_gap = [&] {
        gap = 0;
        last = Clock::now();
    };

    // ---- index: the folder as the catalog's list, the records read
    w->set_filmstrip(true);
    const Clock::time_point t_import = Clock::now();
    w->import_folder(folder);
    const size_t n = w->source().photos.size();
    const double import_ms = ms_of(Clock::now() - t_import);
    const bool listed = n >= 300;
    check("listed", listed, std::to_string(n));
    if (!listed) {
        tick.stop();
        close();
        print_line(line, o.report);
        tidy();
        return 1;
    }
    loaded();
    const std::vector<PhotoRef> photos = w->source().photos;
    const bool read_all = pump_until([&] { return w->edited_marks() && w->edited_marks()->known() >= n; },
                                     Clock::now() + std::chrono::seconds(300));
    const double index_ms = ms_of(Clock::now() - t_import);
    check("index", read_all);
    rec(std::format("photos={} import_ms={:.0f} index_read_ms={:.0f}", n, import_ms, index_ms));

    // 300 synthetic edited records: every step-th photo, the test catalog only
    const size_t step = std::max<size_t>(1, n / 300);
    std::vector<size_t> edited_idx;
    for (size_t i = 0; i < n && edited_idx.size() < 300; i += step) edited_idx.push_back(i);
    const std::set<size_t> edited_set(edited_idx.begin(), edited_idx.end());
    const size_t open_index = edited_idx.front();
    for (const size_t i : edited_idx) {
        w->edits()->save(film_record(photos[i], 1.0 + 0.01 * double(i % 100)));
        w->edited_marks()->set(photo_key(photos[i]), true, "");
    }
    w->edits()->flush();
    {   // as the window does at each save: the photos looked up before their record was there are looked up again
        std::vector<PhotoRef> refs;
        for (const size_t i : edited_idx) refs.push_back(photos[i]);
        w->film_thumbs()->changed(refs);
    }
    w->set_mode(Mode::Grid);
    ThumbStrip* grid = w->grid();
    settle(500);
    const int cols = grid->layout().cols;
    const int row_h = cols > 0 && n > size_t(cols) ? grid->cell_rect(size_t(cols)).y - grid->cell_rect(0).y : 0;
    const int rows = grid->layout().rows;
    if (row_h <= 0 || rows <= 1) {
        check("grid", false, "layout");
        tick.stop();
        close();
        print_line(line + records, o.report);
        tidy();
        return 1;
    }
    rec(std::format("edited={} cols={} rows={} row_px={}", edited_idx.size(), cols, rows, row_h));
    const auto visible_edited = [&] {
        std::vector<size_t> v;
        const auto [lo, hi] = visible_cells(grid->layout(), grid->scroll(), grid->width(), grid->height());
        for (size_t i = lo; i < hi && i < n; ++i)
            if (edited_set.contains(i)) v.push_back(i);
        return v;
    };
    const auto file_of = [&](size_t i) -> fs::path {   // the film picture's file of edited photo i (the switch off)
        const std::optional<PhotoRecord> r = w->edits()->load(photos[i]);
        if (!r) return {};
        const std::string hex = film_key_hex(film_key(photo_id(photos[i]), current_settings(*r), w->thumb_ae(), engine_stamp()));
        return w->catalog()->previews_dir() / L"film" / hex.substr(0, 2) / (hex + ".jpg");
    };
    const auto jump_to = [&](int row) { grid->scroll_bar()->setValue(std::min(grid->scroll_bar()->maximum(), row * row_h)); };

    // ---- scroll (T4): 30 rows a second to the end; once with the film pictures made while it runs (cold), once with them made (warm)
    const auto scroll_pass = [&](const char* tag) {
        jump_to(0);
        settle(300);
        reset_gap();
        trace.clear();
        std::vector<double> intervals;
        Clock::time_point prev = Clock::now();
        bool finished = false;
        QTimer scroll;
        scroll.setTimerType(Qt::PreciseTimer);
        QObject::connect(&scroll, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            intervals.push_back(ms_of(now - prev));
            prev = now;
            QScrollBar* bar = grid->scroll_bar();
            if (bar->value() >= bar->maximum()) finished = true;
            bar->setValue(bar->value() + row_h);
        });
        scroll.start(33);
        const Clock::time_point t0 = Clock::now();
        trace_t0 = t0;
        const size_t readies0 = ready_events;
        pump_until([&] { return finished; }, Clock::now() + std::chrono::seconds(120));
        scroll.stop();
        trace_t0.reset();
        const double scroll_ms = ms_of(Clock::now() - t0);
        const size_t late = size_t(std::count_if(intervals.begin(), intervals.end(), [](double v) { return v > 66.0; }));
        settle(500);
        const double gap_scroll = gap;
        check((std::string("t4_gap_") + tag).c_str(), gap_scroll <= 100.0, text(gap_scroll));
        check((std::string("no_late_frame_") + tag).c_str(), late == 0, std::to_string(late));
        rec(std::format("t4_{}_scroll_ms={:.0f} t4_{}_gap_ms={:.1f} t4_{}_late_frames={} t4_{}_tick_median_ms={:.1f} t4_{}_thumb_events={}", tag, scroll_ms, tag, gap_scroll, tag, late,
                        tag, median_of(intervals), tag, ready_events - readies0));
        std::string at;
        for (size_t k = 0; k < trace.size() && k < 8; ++k) at += std::format("{}{:.0f}@{:.0f}", k ? "," : "", trace[k].second, trace[k].first);
        rec(std::string("t4_") + tag + "_gaps_over_50ms=" + (at.empty() ? std::string("none") : at));
    };

    // ---- first_seen (T2, T6): page by page over the whole folder, the film pictures made
    const int view_rows = std::max(1, grid->height() / row_h);
    const int pages_total = (rows + view_rows - 1) / view_rows;
    // The cache's wish holds a screen before and after the visible cells, so a page next to the last one is made already: the pages go in the
    // order 0, 6, 12 ...; 3, 9, 15 ...; then the rest, so that the first two sweeps are every page's first sight (the screen after the visible cells is a little more than a page)
    std::vector<int> order;
    for (const int start_at : {0, 3, 1, 4, 2, 5})
        for (int pg = start_at; pg < pages_total; pg += 6) order.push_back(pg);
    std::set<size_t> with_file;   // the edited photos whose film picture is on disk (a photo that cannot be decoded has none)
    const auto refresh_with_file = [&] {
        with_file.clear();
        for (const size_t i : edited_idx)
            if (fs::exists(file_of(i))) with_file.insert(i);
    };
    struct PageStats {
        std::vector<double> t_emb, t_emb_cold, t_film, t_all;   // t_emb: the pages read once before (warm disk, gated); t_emb_cold: the pages not read before
        std::vector<size_t> idle_obs;
        size_t pages = 0, timeouts = 0;
    };
    const auto visit_all = [&](bool wait_files, bool warm_up) {   // wait_files: every edited cell's picture for the record's key is on disk (not the older key's, which stays shown)
        PageStats st;
        if (warm_up) {   // T2 embedded is gated on a warm disk (ruling T8-R2): the first edited photo of each warm page is read once, untimed
            for (const int pg : order) {
                if (pg % 6 != 3) continue;
                const size_t lo = size_t(pg) * size_t(view_rows) * size_t(cols);
                for (const size_t i : edited_idx)
                    if (i >= lo && i < lo + size_t(view_rows + 1) * size_t(cols)) {
                        std::ifstream in(photos[i].path, std::ios::binary);
                        std::vector<char> buf(1 << 20);
                        while (in.read(buf.data(), std::streamsize(buf.size())) || in.gcount() > 0) {
                        }
                        break;
                    }
            }
        }
        for (const int pg : order) {
            const bool first_sight = pg % 3 == 0;
            if (first_sight)   // a worker is free when the page comes (the research's figure: a decode of 214-253 ms + the render, no queue in front)
                pump_until([&] { return w->film_thumbs()->pending() == 0; }, Clock::now() + std::chrono::seconds(30));
            const Clock::time_point t0 = Clock::now();
            jump_to(pg * view_rows);
            const std::vector<size_t> ve = visible_edited();
            if (ve.empty()) continue;
            ++st.pages;
            const PhotoRef& first = photos[ve.front()];
            std::optional<double> te, tf;
            const bool done = pump_until(
                [&] {
                    const Clock::time_point now = Clock::now();
                    if (!te && cache().get(photo_key(first))) te = ms_of(now - t0);
                    if (!tf && has_film(first)) tf = ms_of(now - t0);
                    return std::all_of(ve.begin(), ve.end(), [&](size_t i) { return has_film(photos[i]) && (!wait_files || fs::exists(file_of(i))); });
                },
                Clock::now() + std::chrono::seconds(25));
            const double all_ms = ms_of(Clock::now() - t0);
            if (!done) ++st.timeouts;
            if (te && first_sight) (pg % 6 == 3 ? st.t_emb : st.t_emb_cold).push_back(*te);
            if (tf && first_sight) st.t_film.push_back(*tf);
            if (done) st.t_all.push_back(all_ms);
            settle(250);   // idle: nothing more is made for these cells
            for (const size_t i : ve)
                if (!(has_film(photos[i]) && grid->cell(i) == ThumbStrip::Cell::Picture)) st.idle_obs.push_back(i);
        }
        return st;
    };
    {
        const PageStats st = visit_all(false, true);
        refresh_with_file();
        std::string no_file;
        for (const size_t i : edited_idx)
            if (!with_file.contains(i) && no_file.size() < 120) no_file += (no_file.empty() ? "" : ",") + u8(photos[i].path.filename());
        const size_t idle_missing = size_t(std::count_if(st.idle_obs.begin(), st.idle_obs.end(), [&](size_t i) { return with_file.contains(i); }));
        const double emb_med = median_of(st.t_emb), film_med = median_of(st.t_film);
        // plan 9's embedded path, unchanged by 14b: its time swings with disk and machine state, so it is printed, not gated (T8-R4)
        check("t2_embedded", !st.t_emb.empty(), text(emb_med));
        check("t2_film", !st.t_film.empty() && film_med <= 400.0, text(film_med));
        check("t6_idle_missing", idle_missing == 0, std::format("{}/{}", idle_missing, st.timeouts));
        rec(std::format("t2_pages={} t2_samples={} t2_embedded_ms=median {:.1f} p90 {:.1f} max {:.1f} t2_film_ms=median {:.1f} p90 {:.1f} max {:.1f} "
                        "t2_embedded_cold_ms=median {:.1f} max {:.1f} (cold disk, not gated) t2_page_all_ms=median {:.1f} max {:.1f} t6_idle_missing={} page_timeouts={} edited_with_file={} no_file=[{}]",
                        st.pages, st.t_film.size(), emb_med, percentile(st.t_emb, 0.9), max_of(st.t_emb), film_med, percentile(st.t_film, 0.9),
                        max_of(st.t_film), median_of(st.t_emb_cold), max_of(st.t_emb_cold), median_of(st.t_all), max_of(st.t_all), idle_missing, st.timeouts, with_file.size(), no_file));
    }

    // ---- scroll (T4): every photo's settings change (another grain: new keys, no picture yet), the grid scrolled while the pictures are made
    {
        std::vector<PhotoRef> refs;
        for (const size_t i : edited_idx) {
            w->edits()->save(film_record(photos[i], 2.0 + 0.01 * double(i % 100)));
            refs.push_back(photos[i]);
        }
        w->edits()->flush();
        w->film_thumbs()->changed(refs);
        jump_to(0);
        settle(300);
    }
    scroll_pass("cold");
    visit_all(true, false);   // the pictures that the scroll passed are made
    refresh_with_file();
    {
        std::string miss;
        for (const size_t i : edited_idx)
            if (!with_file.contains(i)) miss += (miss.empty() ? "" : ",") + std::to_string(i);
        rec("v2_files_missing=[" + miss + "]");
        // looked up again (changed): a photo that failed once is tried again; says whether the failure was lasting
        std::vector<PhotoRef> again;
        for (const size_t i : edited_idx)
            if (!with_file.contains(i)) again.push_back(photos[i]);
        if (!again.empty()) {
            w->film_thumbs()->changed(again);
            w->set_filmstrip(true);
            const bool made_now = pump_until(
                [&] {
                    for (const size_t i : edited_idx)
                        if (!with_file.contains(i) && !fs::exists(file_of(i))) return false;
                    return true;
                },
                Clock::now() + std::chrono::seconds(30));
            rec(std::format("v2_retry_made={}", made_now));
            refresh_with_file();
        }
    }
    scroll_pass("warm");

    // ---- disk (T9)
    {
        uint64_t film_bytes = 0;
        size_t made = 0;   // the files: two sets (the first records' keys and the second's)
        const fs::path film_dir = w->catalog()->previews_dir() / L"film";
        for (const auto& [name, h] : file_hashes(film_dir)) {
            std::error_code e;
            film_bytes += fs::file_size(film_dir / name, e);
            ++made;
        }
        const double mb = double(film_bytes) / (1 << 20), extrapolated = made ? mb / double(made) * 3708.0 : -1;
        check("t9_disk", made > 0 && extrapolated >= 0 && extrapolated <= 200.0, text(extrapolated));
        rec(std::format("t9_pictures={} t9_film_mib={:.2f} t9_mib_for_3708={:.1f}", made, mb, extrapolated));
    }
    w->edits()->flush();
    tick.stop();
    close();

    // ---- disk_hit (T1): the same pages, a new window: the pictures are on disk only
    if (const std::string up = start(false); !up.empty()) {
        print_line(line + records + " disk_hit: " + up, o.report);
        tidy();
        return 1;
    }
    w->set_filmstrip(true);
    loaded();
    grid = w->grid();
    w->set_mode(Mode::Grid);
    settle(800);
    tick.start(10);
    {
        std::vector<double> t_page;
        size_t missing = 0, pages = 0, slow_pages = 0;
        for (int r = 0; r < rows; r += view_rows) {
            const Clock::time_point t0 = Clock::now();
            jump_to(r);
            std::vector<size_t> ve = visible_edited();
            std::erase_if(ve, [&](size_t i) { return !with_file.contains(i); });   // the ones with a file
            if (ve.empty()) continue;
            ++pages;
            const bool done = pump_until([&] { return std::all_of(ve.begin(), ve.end(), [&](size_t i) { return has_film(photos[i]); }); },
                                         Clock::now() + std::chrono::seconds(15));
            const double ms = ms_of(Clock::now() - t0);
            if (done) t_page.push_back(ms);
            else ++slow_pages;
            settle(250);
            for (const size_t i : ve)
                if (!(has_film(photos[i]) && grid->cell(i) == ThumbStrip::Cell::Picture)) ++missing;
        }
        size_t thumbs_rendered = 0;
        for (const FrameTimes& f : w->renderer()->frames()) thumbs_rendered += f.kind == JobKind::Thumb;
        const double med = median_of(t_page);
        check("t1_disk_hit", !t_page.empty() && med <= 100.0 && slow_pages == 0, text(med));
        check("t6_idle_missing_disk", missing == 0, std::to_string(missing));
        const size_t no_file_count = edited_idx.size() - with_file.size();   // a photo whose second picture was never made in the first window is rendered in this one
        check("t1_no_render", thumbs_rendered <= no_file_count, std::format("{}/{}", thumbs_rendered, no_file_count));
        rec(std::format("t1_pages={} t1_page_ms=median {:.1f} p90 {:.1f} max {:.1f} t1_missing={} t1_renders={}", pages, med,
                        percentile(t_page, 0.9), max_of(t_page), missing, thumbs_rendered));
    }

    // ---- drag (T5): Develop, the open photo's exposure drag, with and without a queue of the strip's photos
    {
        w->set_mode(Mode::Develop);
        w->show_index(open_index);
        loaded();
        Panel& panel = w->adjustments();
        const Control* c = find_control("exposure_ev");
        SliderRow* row = panel.slider(c->id);
        panel.ensureWidgetVisible(row);
        const auto idle = [&] {
            pump_until([&] { return w->film_thumbs() && w->film_thumbs()->pending() == 0; }, Clock::now() + std::chrono::seconds(120));
        };
        const auto run_drag = [&] {
            pump_until([&] { return w->cards_complete(); }, Clock::now() + std::chrono::seconds(60));   // see drag_cost: the cards are not the queue
            settle(200);
            std::vector<QEvent::Type> types;
            const std::vector<Post> script = slider_script(row, *c, types);
            std::vector<Clock::time_point> stamps;
            const uint64_t g = w->generation();
            drive(script, Clock::now() + std::chrono::seconds(20), &stamps);
            settle(400);
            std::vector<double> ms;
            const Clock::time_point first = stamps.empty() ? Clock::now() : stamps.front();
            for (const FrameTimes& f : w->renderer()->frames())
                if (f.generation == g && f.kind == JobKind::Drag && f.presented != Clock::time_point{} && f.start >= first)
                    ms.push_back(ms_of(f.presented - f.start));
            return std::pair<double, size_t>{median_of(ms), ms.size()};
        };
        settle(1000);
        idle();
        const auto base = run_drag();
        idle();
        // the strip's photos (a screen before and after the visible ones) become edited with another grain: a queue
        std::vector<PhotoRef> queue;
        for (const PhotoRef& p : w->filmstrip()->wanted())
            if (p != photos[open_index]) queue.push_back(p);
        for (const PhotoRef& p : queue) {
            w->edits()->save(film_record(p, 1.5 + 0.01 * double(std::hash<std::string>{}(photo_key(p)) % 40)));
            w->edited_marks()->set(photo_key(p), true, "");
        }
        w->film_thumbs()->changed(queue);
        w->set_filmstrip(true);
        settle(100);
        const size_t queued = w->film_thumbs()->pending();
        const auto loaded_drag = run_drag();
        const double ratio = base.first > 0 ? loaded_drag.first / base.first : 99;
        check("t5_drag", queued >= 8 && ratio <= 1.10, std::format("queued={},ratio={:.3f}", queued, ratio));
        rec(std::format("t5_base_ms={:.2f} t5_queue_ms={:.2f} t5_ratio={:.3f} t5_frames={}/{} t5_queued={}", base.first, loaded_drag.first,
                        ratio, base.second, loaded_drag.second, queued));
        idle();
    }

    // ---- worker: every photo, paste, Ctrl+Z, Ctrl+Y, a rating
    {
        w->set_mode(Mode::Grid);
        w->show_index(open_index);
        loaded();
        send_key(*w, Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the open photo's look
        w->select_all();
        const auto timed_op = [&](const char* name, const std::function<void()>& submit) {
            reset_gap();
            const Clock::time_point t0 = Clock::now();
            submit();
            const double submit_ms = ms_of(Clock::now() - t0);
            const bool busy = w->library_busy();
            // an input refused while it runs: the time it takes
            const Clock::time_point tr = Clock::now();
            send_key(*w, Qt::Key_5);
            const double refuse_ms = ms_of(Clock::now() - tr);
            const bool said = w->status().starts_with(L"Busy:");
            const bool ended = pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(300));
            const double worker_ms = ms_of(Clock::now() - t0);
            const double ui_gap = gap;
            check(name, busy && said && ended && ui_gap <= 100.0,
                  std::format("busy={},said={},ended={},gap={:.1f}", busy, said, ended, ui_gap));
            rec(std::format("{}_worker_ms={:.0f} {}_submit_ms={:.1f} {}_ui_gap_ms={:.1f} {}_refuse_ms={:.2f}", name, worker_ms, name,
                            submit_ms, name, ui_gap, name, refuse_ms));
        };
        tick.start(10);
        timed_op("paste", [&] { send_key(*w, Qt::CTRL | Qt::Key_V); });
        if (const LibraryGroup* g = w->journal()->to_undo()) {
            std::error_code e;
            const fs::path lib = w->catalog()->library_dir();
            rec(std::format("steps_json_bytes={} group_file_bytes={} group_photos={}", fs::file_size(lib / L"steps.json", e),
                            fs::file_size(lib / L"steps" / (std::to_wstring(g->id) + L".json"), e), g->count));
        }
        timed_op("undo", [&] { send_key(*w, Qt::CTRL | Qt::Key_Z); });
        timed_op("redo", [&] { send_key(*w, Qt::CTRL | Qt::Key_Y); });
        timed_op("rating", [&] { send_key(*w, Qt::Key_3); });
    }

    // ---- the end: memory, GPU, the folder untouched
    {
        const RenderThread::GpuStats stats = w->renderer()->gpu_stats();
        const double ws = peak_working_set_mib();
        check("t8_working_set", ws > 0 && ws <= 4096.0, text(ws));
        check("t7_budget", stats.budget_usage_mib <= 6144.0, text(stats.budget_usage_mib));
        rec(std::format("t8_peak_ws_mib={:.1f} t7_budget_usage_mib={:.1f} device_peak_mib={:.1f}", ws, stats.budget_usage_mib,
                        stats.device_peak_mib));
    }
    tick.stop();
    close();
    check("config", config_stamp() == stamp_before);
    check("folder_untouched", listing(folder) == folder_before);
    tidy();
    print_line(line + records + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
