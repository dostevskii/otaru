#include <QAbstractButton>
#include <QAction>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QStringList>

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

QJsonObject json_of(const fs::path& catalog) {   // read with Qt's own JSON reader, not the catalog's
    QFile f(QString::fromStdWString((catalog / L"catalog.json").wstring()));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

std::set<std::wstring> names_in(const fs::path& dir) {
    std::set<std::wstring> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        v.insert(it->path().filename().wstring());
    return v;
}

std::unique_ptr<Catalog> hold_catalog(const fs::path& dir) {   // the test's own open: another OTARU window holding it
    try {
        return Catalog::open(dir, false);
    } catch (const CatalogError&) {
        return nullptr;
    }
}

QMenu* submenu(QMenu* menu, Str title) {
    for (QAction* a : menu ? menu->actions() : QList<QAction*>())
        if (a->menu() && a->text() == qs(tr(title))) return a->menu();
    return nullptr;
}

// Widgets as they draw themselves, never shown, side by side 16 px apart on the theme's background (P8-R11)
QImage sheet_of(const std::vector<QWidget*>& parts, double dpr) {
    int width = 16, height = 0;
    for (QWidget* p : parts) {
        p->ensurePolished();
        if (p->layout()) p->layout()->activate();
        p->resize(p->sizeHint());
        width += p->width() + 16, height = std::max(height, p->height());
    }
    QImage sheet(qRound(width * dpr), qRound((height + 32) * dpr), QImage::Format_RGB32);
    sheet.setDevicePixelRatio(dpr);
    sheet.fill(style::colour(style::ui().background));
    int x = 16;
    for (QWidget* p : parts) {
        p->render(&sheet, QPoint(x, 16));
        x += p->width() + 16;
    }
    return sheet;
}

}  // namespace

// --selftest-catalog <photo> --data-dir <d> [--out <png>] (plan 9 task 6b, P9-R26), <photo> a CC0 Sony ARW (read-only),
// <d> the test catalog A (run_selftest cleans it, start and end). Its siblings B, C, D, E, F = <d's parent>\<d's
// stem>-2 .. -6.otaru are refused unless catalog_dir_refusal takes each, and cleaned at the start and at the end (after
// the window and the test let their locks go). The test's other files, deleted by exact name: a scratch app.json
// <stem>-app.json (the window's config_path: the user's is never touched), <stem>-x\x.ARW (a text file) and the export
// <stem>-gamut.jpg beside A.
// Checks, in order:
// - hidden (fix round 1): before the window shows, open_start_catalog(F, F, a later start) with F missing and no button
//   pressed: false, one box with no parent (M3), F not made (I1);
// - first: (A missing) open_start_catalog(A, A, the first start) before the window shows: true, no box, A\catalog.json
//   {"version":2,"name":<A's stem>,"recent_folders":[]}, app.json's last_catalog A, recent_catalogs {A} and no window
//   geometry (the unshown window's is not written);
// - recent: open_folder(<stem>-x): the top of A\catalog.json's recent_folders;
// - thumbs: open_files([photo]): A\previews\<key>.jpg within 10 s;
// - switch: open_catalog(B, true): B open, no recent folders (the menu No Recent Folders), the title B's; B is empty, so
//   (owner 2026-12-14) the list is empty and no photo is open (one new generation), and then no new file in A\previews;
//   A opens (the window let it go);
// - same: open_catalog(B, false): true, the generation kept;
// - recent_catalogs: open_catalog(A, false): recent_catalogs() {A, B}, Open Recent Catalog's first entry checked and
//   the second not checkable (fix round 1, L1), the info line "Catalog: <A's stem>", app.json the same two;
// - the output gamut (P10-R2, Review Focus 6-8), the photo open in A: gamut_default: A has no "output_gamut": OKLCh
//   checked, the photo's Load rendered in it, no key written; gamut_pick: one exposure step, then Settings › Output
//   gamut › CAM16 (classic): the next Release in CAM16 with the step's settings and its clipping ends measured again
//   (pre-flight 23), its full render's pixels (hashed through RenderThread::on_full_pixels) not the step's Release's
//   (Task 7b review: the pipelines switch, not only the label), the History's steps and position as they were, the
//   photo's record not written again, A\catalog.json's "output_gamut" "cam16_classic"; gamut_undo:
//   Undo takes the step back, its Release still in CAM16, the entry still checked; gamut_switch: B (no key): the
//   photo's Load in OKLCh, OKLCh checked, B\catalog.json as it was; back to A: CAM16 again; gamut_export (F5): OKLCh
//   rendered in full, then CAM16 picked and the photo exported at once: ExportDone rendered (the OKLCh render not
//   reused) in CAM16, the file written (removed again);
// - busy (Task 5 review carry-over): the photo's folder opened, A -> B, then three switches B -> A -> B -> A, each
//   made while the old catalog's thumbnail workers read RAWs (each cache's start whose thumbnail is not in its catalog
//   is held until just before the switch): the UI thread's time inside open_catalog (it waits for those reads), each
//   <= 100 ms (P9-R19); switch_busy_ms recorded;
// - locked: with the test holding B, open_catalog(B, false): false, catalog_problem() and the info line start with
//   CatalogLocked, A still open, the recent catalogs kept;
// - thumbs_throw (final review M2): open_catalog(B, false) whose thumbnail cache throws (on_make_thumbs): the throw
//   reaches the caller, A open with the records' store in A\edits, A still locked, B free;
// - unreadable: C with a catalog.json that is not JSON: false (CatalogUnreadable), its bytes and names as they were;
// - newer: D with {"version":3,"name":"D","future":1}: false (CatalogNewer), the same;
// - not_named (fix round 1, M4): open_catalog(<stem>-x): false, CatalogNotNamed, the folder as it was;
// - start: the box recorder presses Open Default Catalog: open_start_catalog(C, E, later): true, one box (the window
//   its parent), its text starting with CatalogUnreadable, E made and open, C as it was; with the test holding B,
//   open_start_catalog(B, B, later): its box has no Open Default Catalog, the recorder presses Quit: false, E open;
// - missing_default (fix round 1, I1): open_start_catalog(F, F, later), F missing: one box starting with
//   CatalogMissing with Open Default Catalog, F still not there while it shows; pressed: F made and open;
// - closed: after the window's close, no catalog in it and F opens (the close let it go);
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; written: the
//   photo's folder's listing (hidden and system files too) the same (F22).
// --out: the File menu with Open Recent Catalog and Recent Folders as they draw themselves after busy (A open), and
// <out stem>-box.png, the start box of `start`.
// Exit 0 when every check passes, else 1.
int selftest_catalog(const Options& o) {
    if (o.data_dir.empty()) {   // the test catalogs go beside it: never the working folder
        print_line("selftest-catalog: --data-dir missing", o.report);
        return 1;
    }
    if (!o.out.empty() && fs::exists(o.out)) {
        print_line("selftest-catalog: --out exists: " + u8(o.out), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root();
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), c = parent / (stem + L"-3.otaru"),
                   d = parent / (stem + L"-4.otaru"), e = parent / (stem + L"-5.otaru"),
                   f = parent / (stem + L"-6.otaru");
    const fs::path app_json = parent / (stem + L"-app.json"), x_dir = parent / (stem + L"-x"),
                   x_file = x_dir / L"x.ARW", exported = parent / (stem + L"-gamut.jpg");
    std::vector<fs::path> args{o.photo};
    if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
    for (const fs::path& s : {b, c, d, e, f, x_dir}) {
        const std::string why =
            s == x_dir ? data_dir_refusal(s, root, args) : catalog_dir_refusal(s, root, args);
        if (!why.empty()) {
            print_line("selftest-catalog: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {   // the siblings' catalog files, then the test's own by exact name
        for (const fs::path& s : {b, c, d, e, f}) clean_data_dir(s, root);
        std::error_code ec;
        for (const fs::path& p : {app_json, exported, x_file, x_dir}) fs::remove(p, ec);   // a folder only when empty
    };
    tidy();   // a run that stopped half-way
    const fs::path photo_dir = normal_path(o.photo).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(100);
    std::string line = "selftest-catalog:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    // busy's thumbnail starts, on the worker threads (declared before the window: its caches call this until they go).
    // The k-th cache busy makes gets hook(its catalog's previews, k): a start whose thumbnail is not in that catalog
    // reads the RAW; it is counted and waits until release(k) (5 s at most).
    struct Starts {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<size_t> raw = std::vector<size_t>(5);   // per cache k: its RAW starts
        size_t released = 0;   // caches 1 .. released let their held reads go
    } starts;
    const auto hook = [&starts](const fs::path& previews, size_t k) {
        return [&starts, previews, k](const std::string& key) {
            std::unique_lock lk(starts.mu);
            std::error_code ec;
            if (fs::exists(previews / (key + ".jpg"), ec)) return;
            ++starts.raw[k];
            starts.cv.wait_for(lk, std::chrono::seconds(5), [&] { return starts.released >= k; });
        };
    };
    const auto release = [&](size_t k) {
        {
            std::lock_guard lk(starts.mu);
            starts.released = k;
        }
        starts.cv.notify_all();
    };
    const auto raw_started = [&](size_t k) {
        std::lock_guard lk(starts.mu);
        return starts.raw[k] > 0;
    };
    // The boxes shown: a start box (it has a Quit button) is recorded and the button reading `press` pressed, once (then
    // press is cleared); any other box (a load error) only counted.
    std::vector<QString> start_texts;
    std::vector<QStringList> start_buttons;
    std::vector<bool> start_owned, f_there;   // per start box: it has a parent; F exists while it shows (fix round 1)
    size_t other_boxes = 0;
    QString press;
    QImage box_picture;
    // gamut_pick (Task 7b review carry-over): each Release's full render hashed on the GPU thread (on_full_pixels runs
    // there before the frame is logged), FNV-1a over the float bits; declared before the window, which outlives none of it
    std::mutex release_mu;
    std::vector<uint64_t> release_hashes;
    QString other_text;   // the last of the other boxes
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // the gamut is a film render's (film None has no gamut compression: its pixels are the same in both)
    w.show_box = [&](QMessageBox& m) {
        QStringList texts;
        QAbstractButton* to = nullptr;
        for (QAbstractButton* button : m.buttons()) {
            texts << button->text();
            if (!press.isEmpty() && button->text() == press) to = button;
        }
        if (!texts.contains(qs(tr(Str::CatalogQuit)))) {
            ++other_boxes;
            other_text = m.text();
            if (to) to->click();
            return;
        }
        start_texts.push_back(m.text());
        start_buttons.push_back(texts);
        start_owned.push_back(m.parentWidget() != nullptr);
        f_there.push_back(fs::exists(f));
        if (!o.out.empty() && box_picture.isNull() && m.text().startsWith(qs(tr(Str::CatalogUnreadable))))
            box_picture = sheet_of({&m}, w.devicePixelRatioF());
        press.clear();   // once: a box shown again gets no press (open_start_catalog then ends, never loops)
        if (to) to->click();
    };
    w.config_path = app_json;   // P9-R26: last_catalog and recent_catalogs at each open (a scratch file)
    const std::string key = photo_key(photo_ref(o.photo));
    const auto jpg = [&](const fs::path& catalog) { return catalog / L"previews" / (key + ".jpg"); };
    const auto at = [&](const fs::path& catalog) { return w.catalog() && w.catalog()->dir() == catalog; };
    const auto file_menu = [&] {
        QAction* first = w.menuBar()->actions().value(0);
        return first ? first->menu() : nullptr;
    };

    // hidden (fix round 1, I1 and M3): a later start whose last catalog, the default, is missing, the window not shown
    // yet, no button pressed: false, one box with no parent, nothing made
    {
        const bool absent = !fs::exists(f);
        const bool quit = !w.open_start_catalog(f, f, /*first_start=*/false);
        check("hidden", absent && quit && start_texts.size() == 1 && !start_owned[0] && !f_there[0] && !fs::exists(f) &&
                            !w.catalog() && start_texts[0].startsWith(qs(tr(Str::CatalogMissing))));
    }

    // first
    {
        const size_t boxes = start_texts.size();
        const bool absent = !fs::exists(a);
        const bool opened = w.open_start_catalog(a, a, /*first_start=*/true);
        const AppConfig saved = load_app_config(app_json);
        const QJsonObject want{{"version", 2},   // plan 14: new catalogs write version 2
                               {"name", qs(stem)}, {"recent_folders", QJsonArray()}};
        check("first",
              absent && opened && start_texts.size() == boxes && other_boxes == 0 && at(a) && json_of(a) == want &&
                  saved.last_catalog == a && saved.recent_catalogs == std::vector<fs::path>{a} &&
                  saved.window_geometry.empty(),
              std::format("absent={},opened={},boxes={}", absent, opened, start_texts.size() - boxes + other_boxes));
    }
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-catalog: " + narrow(w.status()), o.report);
        w.close();
        tidy();
        return 1;
    }
    const RealMouseGuard guard(&w);
    w.show();
    w.renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
        if (k != JobKind::Release) return;
        uint64_t h = 14695981039346656037ull;
        for (const float v : px) h = (h ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
        std::lock_guard lk(release_mu);
        release_hashes.push_back(h);
    };
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);

    // recent
    {
        fs::create_directories(x_dir);
        std::ofstream(x_file, std::ios::binary) << "This is a text file, not a RAW.\n";
        w.open_folder(x_dir);
        const QJsonArray list = json_of(a).value(QStringLiteral("recent_folders")).toArray();
        check("recent", ready && !list.isEmpty() && list[0].toString() == qs(normal_path(x_dir).wstring()) &&
                            !w.recent_folders().empty() && w.recent_folders().front() == normal_path(x_dir));
    }

    // thumbs
    w.open_files({o.photo});
    check("thumbs", pump_until([&] { return fs::exists(jpg(a)); }, Clock::now() + std::chrono::seconds(10)));

    // switch
    {
        const std::set<std::wstring> a_previews = names_in(a / L"previews");
        const QString title = w.windowTitle();
        const std::vector<PhotoRef> photos = w.source().photos;
        const size_t current = w.current();
        const uint64_t g = w.generation();
        const bool opened = w.open_catalog(b, true);
        QMenu* folders = submenu(file_menu(), Str::MenuRecent);
        const bool none = w.recent_folders().empty() && folders && folders->actions().size() == 1 &&
                          folders->actions()[0]->text() == qs(tr(Str::RecentEmpty));
        // owner 2026-12-14: the new catalog is empty - an empty list, no photo (a new generation drops the old frames)
        // plan 14 (P14-R7): the title is the catalog's name now, B's after the switch
        const bool kept = w.windowTitle() == qs(catalog_title(w.catalog()->name())) && title != w.windowTitle() &&
                          w.source().photos.empty() && w.photo().empty() && !photos.empty() && current == 0 &&
                          w.generation() == g + 1;
        const bool b_thumb = !fs::exists(jpg(b));   // nothing of A's photo is made in B
        settle(200);   // anything the old cache would still write
        const bool a_same = names_in(a / L"previews") == a_previews;
        const bool a_free = hold_catalog(a) != nullptr;   // let go at once
        check("switch", opened && at(b) && none && kept && b_thumb && a_same && a_free,
              std::format("none={},kept={},b_thumb={},a_same={},a_free={} (recent={} menu={} title={} n={}/{} cur={}/{} gen={}/{})", none, kept, b_thumb,
                          a_same, a_free, w.recent_folders().size(), folders ? folders->actions().size() : 0, w.windowTitle() != title, w.source().photos.size(),
                          photos.size(), w.current(), current, w.generation(), g));
    }

    // same
    {
        const uint64_t g = w.generation();
        check("same", w.open_catalog(b, false) && w.generation() == g && at(b));
    }

    // recent_catalogs
    {
        const bool back = w.open_catalog(a, false);
        QMenu* menu = submenu(file_menu(), Str::MenuRecentCatalogs);
        const QList<QAction*> entries = menu ? menu->actions() : QList<QAction*>();
        const AppConfig saved = load_app_config(app_json);
        const std::vector<fs::path> both{a, b};
        check("recent_catalogs",
              back && at(a) && w.recent_catalogs() == both && entries.size() == 2 && entries[0]->isChecked() &&
                  !entries[1]->isCheckable() && entries[0]->text() == qs(a.wstring()) &&
                  w.status() == std::wstring(tr(Str::StatusCatalog)) + stem && saved.last_catalog == a &&
                  saved.recent_catalogs == both && !w.recent_folders().empty());
    }

    // The output gamut, the open catalog's (P10-R2, Review Focus 6-8). frame_of: the first frame-log entry of the open
    // photo of `kind` whose job started at `since` or later, waited for up to 10 s.
    const auto frame_of = [&](JobKind kind, Clock::time_point since) {
        std::optional<FrameTimes> found;
        pump_until(
            [&] {
                for (const FrameTimes& fr : w.renderer()->frames())
                    if (fr.generation == w.generation() && fr.kind == kind && fr.start >= since) {
                        found = fr;
                        return true;
                    }
                return false;
            },
            Clock::now() + std::chrono::seconds(10));
        return found;
    };
    const auto checked = [&](OutputGamut g) {   // the window's gamut, its entry alone checked
        return w.output_gamut() == g && w.action(Act::GamutOklch)->isChecked() == (g == OutputGamut::Oklch) &&
               w.action(Act::GamutCam16)->isChecked() == (g == OutputGamut::Cam16Classic);
    };
    const auto gamut_key = [&](const fs::path& catalog) {
        return json_of(catalog).value(QStringLiteral("output_gamut")).toString();   // "" when missing
    };
    // gamut_default (Review Focus 7): A has no key: OKLCh checked, the photo's Load rendered in it, nothing written
    {
        const std::optional<FrameTimes> load = frame_of(JobKind::Load, {});
        check("gamut_default", load && load->gamut == OutputGamut::Oklch && checked(OutputGamut::Oklch) &&
                                   !json_of(a).contains(QStringLiteral("output_gamut")),
              std::format("load={}", load.has_value()));
    }
    // gamut_pick (Review Focus 6): one exposure step, then Settings › Output gamut › CAM16 (classic): its Release (the
    // photo's next full render) in CAM16 with the step's settings, its ends measured again (the same settings: only the
    // gamut tells them apart, pre-flight 23), the History as it was, the photo's record not written again,
    // catalog.json's key at once
    const fs::path record = a / L"edits" / (key + ".json");
    const RenderSettings unstepped = w.settings();
    RenderSettings stepped = unstepped;
    stepped.exposure_ev += 0.5;
    {
        // the newest Release hash once one more than `count` is in (each Release hashes before its frame is logged)
        const auto release_hash = [&](size_t count) -> std::optional<uint64_t> {
            std::lock_guard lk(release_mu);
            if (release_hashes.size() <= count) return std::nullopt;
            return release_hashes.back();
        };
        const auto releases = [&] {
            std::lock_guard lk(release_mu);
            return release_hashes.size();
        };
        const Clock::time_point t0 = Clock::now();
        const size_t r0 = releases();
        w.settings_changed(stepped, Change{"exposure_ev"});
        const bool rendered = frame_of(JobKind::Release, t0).has_value();
        const std::optional<uint64_t> step_px = release_hash(r0);   // the step's Release, OKLCh
        w.edits()->flush();
        const std::string rec = bytes_of(record);
        const size_t steps = w.history().steps(), position = w.history().position();
        const Clock::time_point t1 = Clock::now();
        const size_t r1 = releases();
        w.action(Act::GamutCam16)->trigger();
        const std::optional<FrameTimes> next = frame_of(JobKind::Release, t1);
        const std::optional<uint64_t> pick_px = release_hash(r1);   // the pick's Release, the same settings, CAM16
        w.edits()->flush();
        const bool history = steps > 0 && w.history().steps() == steps && w.history().position() == position;
        // The pipelines really switched, not only the frame's label: the two full renders' pixels differ.
        const bool pixels = step_px && pick_px && *step_px != *pick_px;
        check("gamut_pick",
              rendered && !rec.empty() && next && next->gamut == OutputGamut::Cam16Classic &&
                  next->settings == stepped && next->ends_ms > 0 && checked(OutputGamut::Cam16Classic) && history &&
                  bytes_of(record) == rec && gamut_key(a) == QStringLiteral("cam16_classic") && pixels,
              std::format("rendered={},next={},ends={},history={},record={},pixels={:016x}/{:016x}", rendered,
                          next.has_value(), next && next->ends_ms > 0, history, bytes_of(record) == rec && !rec.empty(),
                          step_px.value_or(0), pick_px.value_or(0)));
    }
    // gamut_undo (Review Focus 6): Ctrl+Z takes the photo's step back; the gamut stays
    {
        const size_t position = w.history().position();
        const Clock::time_point t = Clock::now();
        w.action(Act::Undo)->trigger();
        const std::optional<FrameTimes> next = frame_of(JobKind::Release, t);
        check("gamut_undo", next && next->gamut == OutputGamut::Cam16Classic &&
                                next->settings.exposure_ev == unstepped.exposure_ev &&
                                w.history().position() + 1 == position && checked(OutputGamut::Cam16Classic) &&
                                gamut_key(a) == QStringLiteral("cam16_classic"));
    }
    // gamut_switch (Review Focus 7, 8): to B (no key): the photo rendered again in OKLCh, OKLCh checked, B's
    // catalog.json as it was; back to A: CAM16 (classic) again
    {
        const std::string b_json = bytes_of(b / L"catalog.json");
        const bool to_b = w.open_catalog(b, false);
        const std::optional<FrameTimes> on_b = frame_of(JobKind::Load, {});
        const bool b_ok = to_b && at(b) && on_b && on_b->gamut == OutputGamut::Oklch && checked(OutputGamut::Oklch);
        const bool to_a = w.open_catalog(a, false);
        const std::optional<FrameTimes> on_a = frame_of(JobKind::Load, {});
        const bool a_ok =
            to_a && at(a) && on_a && on_a->gamut == OutputGamut::Cam16Classic && checked(OutputGamut::Cam16Classic);
        check("gamut_switch", b_ok && a_ok && bytes_of(b / L"catalog.json") == b_json,
              std::format("b={},a={}", b_ok, a_ok));
    }
    // gamut_export (F5): OKLCh rendered in full, then CAM16 (classic) picked and the photo exported at once (before
    // the pick's Release is due): the export renders again (the OKLCh render is not reused) in CAM16
    {
        const Clock::time_point t = Clock::now();
        w.action(Act::GamutOklch)->trigger();
        const std::optional<FrameTimes> oklch = frame_of(JobKind::Release, t);
        const bool before = oklch && oklch->gamut == OutputGamut::Oklch;
        std::optional<ExportDone> done;
        w.on_export = [&](const ExportDone& d) { done = d; };
        w.action(Act::GamutCam16)->trigger();
        w.export_to(exported, false, 95, w.settings());
        pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(30));
        w.on_export = {};
        const bool written = fs::exists(exported);
        std::error_code ec;
        fs::remove(exported, ec);
        check("gamut_export",
              before && done && done->error.empty() && done->rendered && done->gamut == OutputGamut::Cam16Classic &&
                  written && gamut_key(a) == QStringLiteral("cam16_classic"),
              std::format("before={},done={},rendered={},written={}", before, done.has_value(),
                          done && done->rendered, written));
    }

    // busy: the UI thread's time at a switch while the old catalog's thumbnails are being read from RAWs
    {
        // The photo's folder opened in A (A and B hold the photo's thumbnail only), then A -> B untimed (cache 1, B),
        // then three timed switches B -> A -> B -> A (caches 2, 3, 4), each once the old cache holds a RAW start: its
        // held reads let go just before the switch, which waits for them. B lists nothing, so the folder is opened there too.
        std::vector<double> ms;
        std::string why;   // a step that failed: its number and r(aw) / o(pened) / a(t)
        w.open_folder(photo_dir);
        w.on_thumb_start = hook(b / L"previews", 1);
        if (!w.open_catalog(b, false)) why += "b,";
        w.open_folder(photo_dir);
        fs::path now = b;
        for (size_t k = 1; k <= 3; ++k) {
            const fs::path to = now == a ? b : a;
            const bool raw = pump_until([&] { return raw_started(k); }, Clock::now() + std::chrono::seconds(10));
            w.on_thumb_start = hook(to / L"previews", k + 1);   // the next cache's
            release(k);   // the held reads go on: the old cache's end waits for them
            const Clock::time_point t = Clock::now();
            const bool opened = w.open_catalog(to, false);
            ms.push_back(ms_of(Clock::now() - t));
            if (!raw || !opened || !at(to))
                why += std::format("{}{}{}{},", k, raw ? "" : "r", opened ? "" : "o", at(to) ? "" : "a");
            now = to;
            if (now == b) w.open_folder(photo_dir);
        }
        w.on_thumb_start = {};
        release(4);
        const bool switched = why.empty() && at(a) && w.source().photos.size() > 1;
        if (!o.out.empty()) {   // the File menu and its two recent submenus, A open
            QMenu* file = file_menu();
            const QImage sheet =
                sheet_of({file, submenu(file, Str::MenuRecentCatalogs), submenu(file, Str::MenuRecent)},
                         w.devicePixelRatioF());
            check("menu_png", sheet.save(QString::fromStdWString(o.out.wstring())));
        }
        const double most = *std::max_element(ms.begin(), ms.end());
        check("busy", switched && most <= 100,
              std::format("{}photos={},most={:.1f}", why, w.source().photos.size(), most));
        records += std::format(" switch_busy_ms={:.1f}/{:.1f}/{:.1f}", ms[0], ms[1], ms[2]);
    }

    // locked
    {
        std::unique_ptr<Catalog> held = hold_catalog(b);
        const bool refused = !w.open_catalog(b, false);
        check("locked", held && refused && w.catalog_problem().starts_with(tr(Str::CatalogLocked)) &&
                            w.status() == w.catalog_problem() && at(a) &&
                            w.recent_catalogs() == std::vector<fs::path>{a, b});
    }

    // thumbs_throw (final review M2): B's thumbnail cache cannot be made: the switch throws, A stays open and locked
    // with its own records' store, B let go
    {
        bool threw = false;
        w.on_make_thumbs = [](const fs::path&) { throw std::runtime_error("selftest: no thumbnail cache"); };
        try {
            w.open_catalog(b, false);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        w.on_make_thumbs = {};
        const bool agree = w.edits() && w.catalog() && w.edits()->dir() == w.catalog()->edits_dir();
        const bool a_held = !hold_catalog(a), b_free = hold_catalog(b) != nullptr;
        check("thumbs_throw", threw && at(a) && agree && a_held && b_free,
              std::format("threw={},agree={},a_held={},b_free={}", threw, agree, a_held, b_free));
    }

    // unreadable, newer: nothing in them changed
    const auto refused_as = [&](const fs::path& catalog, const std::string& text, Str fault) {
        fs::create_directories(catalog);
        std::ofstream(catalog / L"catalog.json", std::ios::binary) << text;
        const bool refused = !w.open_catalog(catalog, false);
        return refused && w.catalog_problem().starts_with(tr(fault)) && at(a) &&
               bytes_of(catalog / L"catalog.json") == text &&
               names_in(catalog) == std::set<std::wstring>{L"catalog.json"};
    };
    const std::string garbage = "This is not a catalog {";
    check("unreadable", refused_as(c, garbage, Str::CatalogUnreadable));
    check("newer", refused_as(d, R"({"version":3,"name":"D","future":1})", Str::CatalogNewer));

    // not_named (fix round 1, M4): a folder whose name lacks .otaru says so; nothing in it changes
    {
        const auto before = names_in(x_dir);
        check("not_named", !w.open_catalog(x_dir, false) && w.catalog_problem().starts_with(tr(Str::CatalogNotNamed)) &&
                               at(a) && names_in(x_dir) == before);
    }

    // network: a catalog that names a server this PC has not used is opened only after a yes, and asks once (localhost: no other computer is reached)
    {
        const fs::path net = c.parent_path() / (c.stem().wstring() + L"-net.otaru");
        fs::create_directories(net / L"library");
        std::ofstream(net / L"catalog.json", std::ios::binary) << R"({"version":2,"name":"N","recent_folders":[]})";
        std::ofstream(net / L"library" / L"photos.json", std::ios::binary)
            << R"({"version":1,"photos":[{"p":"\\\\localhost\\otaru-none\\a.jpg","s":1,"m":1}]})";
        const size_t boxes = other_boxes;
        const bool no = !w.open_catalog(net, false) && at(a) && other_boxes == boxes + 1 && other_text.contains(QStringLiteral("\\\\localhost\\otaru-none")) &&
                        w.catalog_problem().starts_with(tr(Str::CatalogNotOpened)) && load_app_config(app_json).network_places.empty();
        press = qs(tr(Str::CatalogNetworkOpen));
        const bool yes = w.open_catalog(net, false) && at(net) && other_boxes == boxes + 2;
        press.clear();
        const bool kept = load_app_config(app_json).network_places == std::vector<std::wstring>{L"\\\\localhost\\otaru-none"};
        const bool again = w.open_catalog(a, false) && w.open_catalog(net, false) && other_boxes == boxes + 2 && w.open_catalog(a, false);
        // twelve more places in a journal's group file: every one is shown before it is taken, eight a box
        std::string many;
        for (int i = 0; i < 12; ++i) many += std::format(R"({}{{"p":"\\\\localhost\\otaru-n{}\\a.jpg"}})", i ? "," : "", i);
        fs::create_directories(net / L"library" / L"steps");
        std::ofstream(net / L"library" / L"steps" / L"1.json", std::ios::binary) << R"({"version":1,"id":1,"photos":[)" << many << "]}";
        press = qs(tr(Str::CatalogNetworkOpen));
        const bool all = w.open_catalog(net, false) && other_boxes == boxes + 4 && other_text.contains(QStringLiteral("otaru-n11")) && w.open_catalog(a, false);
        press.clear();
        other_boxes = boxes;
        std::error_code ec;
        fs::remove_all(net, ec);
        check("network", kMac || (no && yes && kept && again && all), std::format("no={},yes={},kept={},again={},all={}", no, yes, kept, again, all));
    }

    // start
    {
        const size_t n = start_texts.size();   // the boxes so far (hidden's)
        press = qs(tr(Str::CatalogUseDefault));
        const bool absent = !fs::exists(e);
        const bool opened = w.open_start_catalog(c, e, /*first_start=*/false);
        bool ok = absent && opened && start_texts.size() == n + 1 &&
                  start_texts[n].startsWith(qs(tr(Str::CatalogUnreadable))) && at(e) &&
                  json_of(e).value(QStringLiteral("version")).toInt() == 2 && bytes_of(c / L"catalog.json") == garbage;
        const std::unique_ptr<Catalog> held = hold_catalog(b);
        press = qs(tr(Str::CatalogQuit));
        const bool quit = !w.open_start_catalog(b, b, /*first_start=*/false);
        ok = ok && held && quit && start_texts.size() == n + 2 &&
             start_texts[n + 1].startsWith(qs(tr(Str::CatalogLocked))) &&
             start_buttons[n + 1].contains(qs(tr(Str::CatalogQuit))) &&
             !start_buttons[n + 1].contains(qs(tr(Str::CatalogUseDefault))) &&
             start_buttons[n].contains(qs(tr(Str::CatalogUseDefault))) && at(e) && start_owned[n] &&
             start_owned[n + 1];   // M3: shown with the window as its parent once the window shows
        check("start", ok, std::format("boxes={}", start_texts.size() - n));
        press.clear();
        if (!o.out.empty()) {
            const fs::path box_out = o.out.parent_path() / (o.out.stem().wstring() + L"-box.png");
            check("box_png", !box_picture.isNull() && box_picture.save(QString::fromStdWString(box_out.wstring())));
        }
    }

    // missing_default (fix round 1, I1): a later start whose last catalog is the default, gone: exactly one box (with
    // Open Default Catalog), nothing made until it is pressed; pressed, the default is made again and open
    {
        const size_t n = start_texts.size();
        press = qs(tr(Str::CatalogUseDefault));
        const bool absent = !fs::exists(f);
        const bool opened = w.open_start_catalog(f, f, /*first_start=*/false);
        check("missing_default",
              absent && opened && start_texts.size() == n + 1 &&
                  start_texts[n].startsWith(qs(tr(Str::CatalogMissing))) &&
                  start_buttons[n].contains(qs(tr(Str::CatalogUseDefault))) && !f_there[n] && at(f) &&
                  json_of(f).value(QStringLiteral("version")).toInt() == 2,
              std::format("boxes={}", start_texts.size() - n));
        press.clear();
    }

    w.close();   // the window's catalog let go (close_catalog)
    check("closed", !w.catalog() && hold_catalog(f) != nullptr);   // F free again while the window still exists
    tidy();
    check("config", config_stamp() == stamp_before);
    const bool written = listing(photo_dir) != listed_before;
    line += written ? " written=WRONG" : " written=0";
    all = all && !written;
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
