#include <QAbstractButton>
#include <QApplication>
#include <QLineEdit>
#include <QTimer>
#include <QAction>
#include <QCoreApplication>
#include <QDialog>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMessageBox>
#include <QMouseEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "app/export_dialog.hpp"
#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/compare_view.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/photo_filter.hpp"
#include "app/photo_sort.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/thumb_strip.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A record as text with its write count left out (every write counts it up)
std::string snap_text(const PhotoRecord& r) {
    Json j = record_json(r);
    j.erase("rev");
    return j.dump();
}

// The failed parts of one check, named
struct Why {
    std::string s;
    void operator()(const char* part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
};

bool same_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }

}  // namespace

// --selftest-vcopy <CC0 folder> --data-dir <d> (plan 16 task 3, P16-R6..R8): virtual copies end to end on the real window with Qt events.
// <CC0 folder> is read only: three of its photos are copied into a folder of the build tree (<stem>-files), the test catalog A = <d> lists
// those; B = <stem>-2.otaru holds 200 photos (the three, and 197 that have no file: a synthetic source for the worker); <stem>-app.json is the
// window's scratch app.json. Checks, in order:
// - vcopy_create_develop: Ctrl+' in Develop on a photo at +1 EV: the copy right after its master and open, History "Virtual Copy" one line, the
//   master's settings, the same picture as the master, photos.json version 2 with "c": 1, one more journal group;
// - vcopy_undo_develop: Ctrl+Z at once: the copy leaves the source and the list, the master is open, the copy's record stays; Grid Ctrl+Y brings it
//   back; an edit of the copy makes the Grid's Ctrl+Z skip it ("1 skipped");
// - vcopy_grid_many: two masters and a copy picked: three new copies, numbers right (a copy of a copy takes the settings), ONE group, the new three
//   picked; one Ctrl+Z takes all away and one Ctrl+Y brings all back;
// - vcopy_remove: Remove Virtual Copy on two copies asks, removes them as one group; Ctrl+Z brings them back with their edits, Ctrl+Y removes them again; a
//   master among them changes nothing (the info line says so, no box); Remove is off in Develop and for masters; Esc changes nothing;
// - vcopy_filter_sort: 5 stars on a copy and the filter keep only that copy; the time and name sorts keep every master before its copies;
//   Compare takes a master and a copy;
// - vcopy_undo_mix: paste, create, rating, remove, then Grid Ctrl+Z x 4 is the first state, Ctrl+Y x 4 the last;
// - vcopy_restart: closed and opened again, the same copies, records; Ctrl+Z undoes the last group;
// - vcopy_sources: the folder opened again and the catalog's photos hold the copies after their masters; a copy made in a collection joins it (and
//   stays a member when it is undone); a copy alone in a collection leaves its master out, and the undo and redo are the copy's;
// - vcopy_file_changed: a master file's time changes: it, its copies and the lists take the new value together, also when the copy is opened;
// - vcopy_big (catalog B): 200 photos picked, Ctrl+' runs on the worker, one group; Ctrl+Z and Ctrl+Y;
// - vcopy_look: a copy's cell in the grab has the folded corner (a 12 px box unlike its master's, its cut triangle the card's colour), "Copy 1" ("사본 1") in the strip head,
//   Library Info's File name and Compare's right name, the export window's file is <name>_Copy_1.jpg;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; the CC0 folder the same.
// Exit 0 when every check passes, else 1.
int selftest_vcopy(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-vcopy: usage error: --selftest-vcopy <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), app_json = parent / (stem + L"-app.json"), ghosts = parent / (stem + L"-ghost"),
                   files = normal_path(parent / (stem + L"-files"));
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    const fs::path fa = files / kPhotoA, fb = files / kPhotoB, fc = files / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-vcopy: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(b, root, args); !why.empty()) {
            print_line("selftest-vcopy: data-dir refused: " + why, o.report);
            return 1;
        }
        if (!wide(files).starts_with(wide(root))) {
            print_line("selftest-vcopy: the photo folder is not under the build tree: " + u8(files), o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(files, ec);
    };
    tidy();
    {
        std::error_code ec;
        fs::create_directories(files, ec);
        for (const fs::path& f : {pa, pb, pc}) fs::copy_file(f, files / f.filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) {
            print_line("selftest-vcopy: cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(850);
    std::string line = "selftest-vcopy:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") +
                std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-vcopy: ") + name + (ok ? " ok" : " WRONG " + why), o.report);   // as it goes: a crash later keeps these
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    int box_answer = 0;   // 1: Remove, else the box is closed with Esc
    std::vector<std::wstring> box_texts;
    std::optional<MainWindow::NewCollectionAnswer> new_answer;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_copy_dialog = [](CopyDialog&) { return true; };
        n->ask_new_collection = [&](bool) { return new_answer; };
        n->show_box = [&](QMessageBox& m) {
            box_texts.push_back(m.text().toStdWString());
            if (box_answer == 1) {
                for (QAbstractButton* btn : m.buttons())
                    if (btn->text() == qtr(Str::CopyRemoveButton)) btn->click();
            } else {
                m.reject();
            }
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {   // closed (records flushed, a running op waited for, catalog let go), then destroyed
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
        if (w->mode() == Mode::Grid || w->mode() == Mode::Compare) {   // nothing is presented there, so no Load frame comes: the photo's History is there already
            settle(80);
            return true;
        }
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(40));
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(40);
    };
    // Delete is Remove from Catalog's since 2026-12-14: the virtual copy's removal is the action itself (a disabled action does nothing, as the key did)
    const auto remove_copy = [&] {
        w->action(Act::RemoveVirtualCopy)->trigger();
        settle(40);
    };
    const auto cell_strip = [&] { return w->mode() == Mode::Grid ? w->grid() : w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(cell_strip(), i, m); };
    const auto open_at = [&](size_t i) {
        click(i);
        return loaded();
    };
    // the first of `idx` clicked (it opens), the rest Ctrl+clicked
    const auto pick = [&](const std::vector<size_t>& idx) {
        for (size_t k = 0; k < idx.size(); ++k) click(idx[k], k == 0 ? Qt::NoModifier : Qt::ControlModifier);
        if (!idx.empty()) loaded();
        settle(60);
    };
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto find_copy = [&](const fs::path& file, uint32_t copy) -> PhotoRef {
        for (const PhotoRef& r : cat())
            if (r.path == normal_path(file) && r.copy == copy) return r;
        return PhotoRef{};
    };
    const auto in_catalog = [&](const PhotoRef& p) {
        return std::any_of(cat().begin(), cat().end(), [&](const PhotoRef& r) { return same_id(r, p); });
    };
    const auto src_index = [&](const fs::path& file, uint32_t copy) -> size_t {
        const std::vector<PhotoRef>& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == normal_path(file) && v[i].copy == copy) return i;
        return npos;
    };
    const auto shown = [&] {   // the open photo in the source
        const size_t i = w->current();
        return i < w->source().photos.size() ? w->source().photos[i] : PhotoRef{};
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto pos_of = [&](const PhotoRef& p) -> long {   // the record's position, -1: none
        const std::optional<PhotoRecord> r = record(p);
        return r ? long(r->position) : -1;
    };
    const auto steps_of = [&](const PhotoRef& p) -> long {
        const std::optional<PhotoRecord> r = record(p);
        return r ? long(r->steps.size()) : -1;
    };
    const auto members = [&](uint64_t id) -> std::vector<fs::path> {   // a collection's members; none for one that is not there
        const Collection* c = w->collections().find(id);
        return c ? c->photos : std::vector<fs::path>{};
    };
    const auto settings_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        if (r) return current_settings(*r);
        RenderSettings s = app_default_settings();
        s.auto_exposure = true;  // a record the library starts is automatic (P25c-R9)
        return s;
    };
    const auto rating_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_meta(*r).rating : 0;
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto text_walked = [&](bool undo, size_t photos, size_t skipped) {
        return qtr(undo ? Str::StatusUndone : Str::StatusRedone)
            .arg(qtr(photos == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(photos)))
            .arg(qulonglong(skipped))
            .toStdWString();
    };
    const auto copies_text = [&](size_t n) { return qtr(n == 1 ? Str::VirtualCopy1 : Str::VirtualCopies).arg(QString::number(n)); };
    const auto photos_json = [&]() -> Json {
        try {
            return Json::parse(bytes_of(w->catalog()->library_dir() / L"photos.json"));
        } catch (const std::exception&) {
            return Json();
        }
    };
    const auto has_c = [&](const Json& j, uint32_t c) {
        if (!j.is_object() || !j.contains("photos")) return false;
        for (const Json& e : j["photos"])
            if (e.value("c", 0u) == c) return true;
        return false;
    };
    // every master before its copies, a file's photos together, the copy numbers rising
    const auto grouped = [&](const std::vector<PhotoRef>& v) {
        std::set<std::wstring> done;
        for (size_t i = 0; i < v.size(); ++i) {
            if (i > 0 && v[i - 1].path == v[i].path) {
                if (v[i].copy <= v[i - 1].copy) return false;
            } else {
                if (done.contains(wide(v[i].path)) || v[i].copy != 0) return false;
                done.insert(wide(v[i].path));
            }
        }
        return true;
    };
    const auto canvas_hash = [&]() -> uint64_t {
        std::optional<uint64_t> h;
        w->capture_canvas([&](const NavImage& n) { h = fnv1a64({reinterpret_cast<const char*>(n.bgra.data()), n.bgra.size() * 4}); });
        return pump_until([&] { return h.has_value(); }, Clock::now() + std::chrono::seconds(10)) ? *h : 0;
    };
    const auto idle = [&] { return pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(120)); };
    // the catalog's list and the photos' records as text, for `extra` too (a copy that left the list keeps its record)
    const auto world = [&](const std::vector<PhotoRef>& extra) {
        w->edits()->flush();
        std::string s;
        for (const PhotoRef& r : cat()) s += photo_key(r) + ":" + snap(r) + "\n";
        for (const PhotoRef& r : extra) s += "x" + photo_key(r) + ":" + snap(r) + "\n";
        return s;
    };
    // What a photo shows: its settings and info at its position; a photo with no record shows the defaults of its own seeds (an undone first step
    // leaves a record at position 0, which shows the same)
    const auto shows = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        if (r) return std::pair{current_settings(*r), current_meta(*r)};
        RenderSettings d = app_default_settings();
        d.auto_exposure = true;  // a record the library starts is automatic (P25c-R9)
        d.grain_seed = grain_seed_of(p);
        d.marks.leak.seed = leak_seed_of(p);
        return std::pair{d, PhotoMeta{}};
    };

    // ---- W1: a new catalog A with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-vcopy: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->import_files({fa, fb, fc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    PhotoRef C1;   // P1's copy 1, from vcopy_create_develop on

    // --pictures <dir>: the window pictures (plan 16 task 4), no checks: the Sony photo with two copies (the first at +0.7 EV) among the others in the
    // grid, in Develop (the strip's head and corners), and in Loupe with the Info card and the I overlay
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-12-03_window_vcopy-" + widen(std::string(what) + "-" + tag) + L"_plan16-task4.png")).wstring());
        };
        const double dpr = w->devicePixelRatioF();
        const auto picture = [&](const char* what, bool canvas) {
            settle(600);
            wait_zoom_text_gone(*w);
            std::optional<NavImage> frame;
            if (canvas) {
                w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
                if (!pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10))) return false;
            }
            return window_image(*w, dpr, frame ? &*frame : nullptr).save(name(what));
        };
        bool ok = true;
        w->set_mode(Mode::Grid);
        pick({src_index(fc, 0)});
        press(Qt::CTRL | Qt::Key_Apostrophe);
        pick({src_index(fc, 0)});
        press(Qt::CTRL | Qt::Key_Apostrophe);
        w->set_mode(Mode::Develop);
        open_at(src_index(fc, 1));
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.7; });
        w->edits()->flush();
        w->set_mode(Mode::Grid);
        pick({src_index(fc, 1)});
        pump_until([&] { return w->grid()->cell(src_index(fc, 2)) == ThumbStrip::Cell::Picture; }, Clock::now() + std::chrono::seconds(30));
        ok = picture("grid", false) && ok;
        w->set_mode(Mode::Develop);
        open_at(src_index(fc, 1));
        ok = picture("strip", true) && ok;
        w->set_mode(Mode::Loupe);
        open_at(src_index(fc, 1));
        w->set_info_overlay(InfoOverlay::Info1);
        ok = picture("info", true) && ok;
        w->set_info_overlay(InfoOverlay::Off);
        print_line(std::string("selftest-vcopy: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // ---- vcopy_create_develop
    {
        Why why;
        w->set_mode(Mode::Develop);
        open_at(0);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 1.0; });
        w->edits()->flush();
        const size_t journal0 = w->journal()->size();
        const Json before = photos_json();
        why("v1_before", before.value("version", 0) == 1 && !has_c(before, 1));
        const Clock::time_point t_create = Clock::now();   // plan 16 task 7 measure: Ctrl+' to the copy's Load frame (the full render of an opened photo) presented
        press(Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        const uint64_t gen_copy = w->generation();
        pump_until([&] { return first_frame(gen_copy, JobKind::Load); }, Clock::now() + std::chrono::seconds(40));
        double create_release_ms = -1;
        for (const FrameTimes& f : seen)
            if (f.generation == gen_copy && f.kind == JobKind::Load) {
                create_release_ms = ms_of(f.presented - t_create);
                break;
            }
        print_line(std::format("selftest-vcopy: measure create_develop_release_ms={:.1f}", create_release_ms), o.report);
        w->edits()->flush();
        C1 = find_copy(fa, 1);
        const size_t im = src_index(fa, 0), ic = src_index(fa, 1);
        why("made", C1.copy == 1 && cat().size() == 4);
        why("after_master", im != npos && ic == im + 1 && w->current() == ic && shown().copy == 1 && w->mode() == Mode::Develop);
        why("one_line", w->history().steps() == 1 && w->history().step(0).control == "virtual_copy" && w->history_list()->rows() == 2 &&
                            w->history_list()->text(1) == L"Virtual Copy");
        const std::optional<PhotoRecord> rc = record(C1), rm = record(P1);
        why("same_settings", rc && rm && current_settings(*rc) == current_settings(*rm) && current_settings(*rc).exposure_ev == 1.0);
        const Json after = photos_json();
        why("photos_json", after.value("version", 0) == 2 && has_c(after, 1));
        const LibraryGroup* g = w->journal()->to_undo();
        why("journal", w->journal()->size() == journal0 + 1 && g && g->kind == "virtual_copy" && copy_group_op(g->extra) == "create" && g->count == 1);
        const uint64_t hash_copy = canvas_hash();
        open_at(im);
        const uint64_t hash_master = canvas_hash();
        why("same_picture", hash_copy != 0 && hash_copy == hash_master);
        check("vcopy_create_develop", why.s.empty(), why.s);
    }

    // ---- vcopy_undo_develop
    {
        Why why;
        open_at(src_index(fa, 1));
        const size_t journal0 = w->journal()->size();
        press(Qt::CTRL | Qt::Key_Z);   // Develop: the copy's own step, then the group
        loaded();
        w->edits()->flush();
        const Json j = photos_json();
        why("gone", cat().size() == 3 && !in_catalog(C1) && src_index(fa, 1) == npos && j.value("version", 0) == 1 && !has_c(j, 1));
        why("master_open", shown().path == normal_path(fa) && shown().copy == 0);
        why("record_kept", pos_of(C1) == 0 && steps_of(C1) == 1);
        const LibraryGroup* redo = w->journal()->to_redo();
        why("journal", w->journal()->size() == journal0 && redo && redo->kind == "virtual_copy");
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("back", cat().size() == 4 && in_catalog(C1) && src_index(fa, 1) == src_index(fa, 0) + 1 && pos_of(C1) == 1 &&
                        photos_json().value("version", 0) == 2);
        open_at(src_index(fa, 1));
        why("one_line", w->history().steps() == 1 && w->history_list()->rows() == 2 && w->history_list()->text(1) == L"Virtual Copy");
        w->set_mode(Mode::Develop);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 2.0; });
        w->edits()->flush();
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("skipped", w->status() == text_walked(true, 0, 1) && cat().size() == 4 && in_catalog(C1) && src_index(fa, 1) != npos &&
                           steps_of(C1) == 2 && w->journal()->to_redo() != nullptr);
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redo_skipped", cat().size() == 4 && in_catalog(C1) && w->journal()->to_redo() == nullptr);
        check("vcopy_undo_develop", why.s.empty(), why.s);
    }

    // ---- vcopy_grid_many: the source is [P1, C1, P2, P3]; C1 is at +2 EV
    PhotoRef N1, N2, N3;
    {
        Why why;
        w->set_mode(Mode::Grid);
        pick({1, 2, 3});
        const size_t journal0 = w->journal()->size(), cat0 = cat().size();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        w->edits()->flush();
        N1 = find_copy(fa, 2), N2 = find_copy(fb, 1), N3 = find_copy(fc, 1);
        why("numbers", N1.copy == 2 && N2.copy == 1 && N3.copy == 1 && cat().size() == cat0 + 3);
        why("copy_of_copy", N1.copy == 2 && settings_of(N1).exposure_ev == 2.0 && settings_of(N2).exposure_ev == 0.0);
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", w->journal()->size() == journal0 + 1 && g && g->kind == "virtual_copy" && g->count == 3);
        const Selection& picked = w->grid()->selection();
        why("picked", picked.count() == 3 && picked.contains(src_index(fa, 2)) && picked.contains(src_index(fb, 1)) &&
                          picked.contains(src_index(fc, 1)) && same_id(shown(), N1));
        why("after_masters", grouped(w->source().photos) && w->source().photos.size() == 7);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("undo_all", cat().size() == cat0 && !in_catalog(N1) && !in_catalog(N2) && !in_catalog(N3) && w->source().photos.size() == 4 &&
                            w->status() == text_walked(true, 3, 0) && pos_of(N2) == 0);
        why("master_open", shown().copy == 0 && shown().path == normal_path(fa));
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redo_all", cat().size() == cat0 + 3 && in_catalog(N1) && in_catalog(N2) && in_catalog(N3) && w->source().photos.size() == 7 &&
                            grouped(w->source().photos) && w->status() == text_walked(false, 3, 0) && pos_of(N2) == 1);
        check("vcopy_grid_many", why.s.empty(), why.s);
    }

    // ---- vcopy_remove: the source is [P1, C1, N1, P2, N2, P3, N3]
    std::vector<PhotoRef> listed_before_remove;
    {
        Why why;
        w->set_mode(Mode::Grid);
        pick({1, 4});   // C1 and N2
        const size_t journal0 = w->journal()->size(), cat0 = cat().size();
        box_answer = 1;
        box_texts.clear();
        remove_copy();
        w->edits()->flush();
        why("box", box_texts.size() == 1 && box_texts[0].find(copies_text(2).toStdWString()) != std::wstring::npos);
        const LibraryGroup* g = w->journal()->to_undo();
        why("gone", cat().size() == cat0 - 2 && !in_catalog(C1) && !in_catalog(N2) && src_index(fa, 1) == npos && src_index(fb, 1) == npos &&
                        w->status().find(qtr(Str::StatusCopyRemoved).arg(copies_text(2)).toStdWString()) != std::wstring::npos);
        why("group", w->journal()->size() == journal0 + 1 && g && g->kind == "virtual_copy" && copy_group_op(g->extra) == "remove" && g->count == 2);
        why("records_kept", pos_of(C1) == 2 && pos_of(N2) >= 0);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat().size() == cat0 && in_catalog(C1) && in_catalog(N2) && w->source().photos.size() == 7 && settings_of(C1).exposure_ev == 2.0 &&
                        w->status() == text_walked(true, 2, 0) && grouped(w->source().photos));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo", cat().size() == cat0 - 2 && !in_catalog(C1) && !in_catalog(N2) && w->status() == text_walked(false, 2, 0));
        press(Qt::CTRL | Qt::Key_Z);   // all back for what follows
        why("back", cat().size() == cat0 && w->source().photos.size() == 7);
        listed_before_remove = cat();
        // a master among them: nothing changes, no box, the info line says why
        pick({0, 1});
        const size_t journal1 = w->journal()->size();
        box_texts.clear();
        remove_copy();
        why("mixed", box_texts.empty() && cat() == listed_before_remove && w->journal()->size() == journal1 &&
                         !w->action(Act::RemoveVirtualCopy)->isEnabled());   // P16-R7 / F6: off unless every picked photo is a copy
        // off in Develop and for masters alone; on for a copy
        w->set_mode(Mode::Develop);
        remove_copy();
        why("develop_off", !w->action(Act::RemoveVirtualCopy)->isEnabled() && cat() == listed_before_remove && box_texts.empty());
        w->set_mode(Mode::Grid);
        pick({1});   // a copy open and picked, then Loupe: Delete does nothing there (no other Delete is bound; T3-R2)
        w->set_mode(Mode::Loupe);
        remove_copy();
        why("loupe_off", !w->action(Act::RemoveVirtualCopy)->isEnabled() && cat() == listed_before_remove && box_texts.empty());
        w->set_mode(Mode::Grid);
        pick({0});
        const bool master_off = !w->action(Act::RemoveVirtualCopy)->isEnabled();
        pick({1});
        why("enabling", master_off && w->action(Act::RemoveVirtualCopy)->isEnabled());
        // Esc closes the box: nothing changes
        box_answer = 0;
        box_texts.clear();
        remove_copy();
        why("esc", box_texts.size() == 1 && cat() == listed_before_remove && w->journal()->size() == journal1);
        check("vcopy_remove", why.s.empty(), why.s);
    }

    // ---- vcopy_filter_sort
    {
        Why why;
        w->set_mode(Mode::Grid);
        pick({1});   // C1
        press(Qt::Key_5);
        w->edits()->flush();
        why("stars", rating_of(C1) == 5 && rating_of(P1) == 0);
        PhotoFilter f;
        f.rating = 5;
        f.op = RatingOp::AtLeast;
        f.edited = std::nullopt;
        f.flags = {};
        w->set_filter(f);
        pump_until([&] { return w->source().photos.size() == 1; }, Clock::now() + std::chrono::seconds(10));
        why("only_copy", w->source().photos.size() == 1 && w->source().photos[0].path == normal_path(fa) && w->source().photos[0].copy == 1);
        w->set_filter(PhotoFilter{});
        pump_until([&] { return w->source().photos.size() == 7; }, Clock::now() + std::chrono::seconds(10));
        why("filter_off", w->source().photos.size() == 7 && rating_of(P1) == 0);
        QAction* by_time = action_texted(menu_titled(*w, qtr(Str::MenuSort)), qtr(Str::ActSortTime));
        QAction* by_name = action_texted(menu_titled(*w, qtr(Str::MenuSort)), qtr(Str::ActSortName));
        why("sort_menu", by_time && by_name);
        if (by_time) by_time->trigger();
        pump_until([&] { return !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(120));
        settle(300);
        why("time_sort", w->source().photos.size() == 7 && grouped(w->source().photos));
        if (by_name) by_name->trigger();
        settle(200);
        why("name_sort", w->source().photos.size() == 7 && grouped(w->source().photos));
        // Compare takes a master and a copy
        pick({0, 1});
        w->set_reference(w->source().photos[w->current() == 0 ? 1 : 0]);
        w->action(Act::Compare)->trigger();
        settle(100);
        const ComparePair pr = w->compare_shown();
        why("compare_pair", w->mode() == Mode::Compare && ((pr.first == 0 && pr.second == 1) || (pr.first == 1 && pr.second == 0)));
        const bool pictures = pump_until([&] { return !w->compare_view()->side(0).picture.isNull() && !w->compare_view()->side(1).picture.isNull(); },
                                         Clock::now() + std::chrono::seconds(120));
        const std::set<std::string> keys{w->compare_view()->side(0).key, w->compare_view()->side(1).key};
        why("compare_pictures", pictures && keys == std::set<std::string>{photo_key(P1), photo_key(C1)});
        w->set_mode(Mode::Grid);
        check("vcopy_filter_sort", why.s.empty(), why.s);
    }

    // ---- vcopy_undo_mix: paste, create, rating, remove; Grid Ctrl+Z x 4 and Ctrl+Y x 4
    {
        Why why;
        w->set_mode(Mode::Grid);
        pick({0});   // P1: a film to paste
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the mask as it is, no window
        const std::vector<PhotoRef> list0 = cat();
        std::vector<std::pair<RenderSettings, PhotoMeta>> shows0;
        for (const PhotoRef& r : list0) shows0.push_back(shows(r));
        // 1. paste onto P2 and P3
        pick({src_index(fb, 0), src_index(fc, 0)});
        press(Qt::CTRL | Qt::Key_V);
        // 2. a copy of P2
        pick({src_index(fb, 0)});
        press(Qt::CTRL | Qt::Key_Apostrophe);
        const PhotoRef M = [&] {
            for (const PhotoRef& r : cat())
                if (r.path == normal_path(fb) && std::none_of(list0.begin(), list0.end(), [&](const PhotoRef& x) { return same_id(x, r); })) return r;
            return PhotoRef{};
        }();
        const bool made = M.copy != 0;
        // 3. a rating on everything
        w->select_all();
        press(Qt::Key_4);
        // 4. the copy removed
        pick({src_index(fb, M.copy)});
        box_answer = 1;
        remove_copy();
        const std::vector<PhotoRef> list_end = cat();
        const std::string world_end = world({M});
        why("made", made && !in_catalog(M) && list_end.size() == list0.size());
        for (int i = 0; i < 4; ++i) {
            press(Qt::CTRL | Qt::Key_Z);
            w->edits()->flush();
        }
        why("first_list", cat() == list0);
        bool first_shows = true;
        for (size_t i = 0; i < list0.size(); ++i) first_shows = first_shows && shows(list0[i]) == shows0[i];
        why("first_records", first_shows);
        why("copy_record_stays", made && pos_of(M) == 0 && !in_catalog(M));
        for (int i = 0; i < 4; ++i) {
            press(Qt::CTRL | Qt::Key_Y);
            w->edits()->flush();
        }
        why("last_list", cat() == list_end);
        why("last_records", world({M}) == world_end);
        check("vcopy_undo_mix", why.s.empty(), why.s);
    }

    // ---- vcopy_restart
    {
        Why why;
        const std::vector<PhotoRef> list = cat();
        const std::string world1 = world({});
        const size_t journal_size = w->journal()->size();
        why("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            print_line(line + " restart: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        w->set_mode(Mode::Grid);
        why("same_list", cat() == list && w->source().photos == list);
        why("same_records", world({}) == world1 && rating_of(C1) == 4 && w->journal()->size() == journal_size);   // 4: the mix's rating on everything
        press(Qt::CTRL | Qt::Key_Z);   // the last group: the remove of the copy
        w->edits()->flush();
        why("undo_last", cat().size() == list.size() + 1 && grouped(w->source().photos));
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redo_last", cat() == list);
        check("vcopy_restart", why.s.empty(), why.s);
    }

    // ---- vcopy_sources
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->open_folder(files);
        why("folder", w->source().photos.size() == cat().size() && grouped(w->source().photos) && w->source().photos[1].copy == 1);
        pick({src_index(fa, 1)});   // a copy open
        w->show_catalog_photos();
        why("catalog", w->source().photos == cat());
        why("copy_kept", shown().path == normal_path(fa) && shown().copy == 1);
        // a copy made in a collection joins it
        new_answer = MainWindow::NewCollectionAnswer{L"Tokyo", false};
        w->new_collection();
        uint64_t tokyo = 0, kyoto = 0;
        for (const Collection& cl : w->collections().list())
            if (cl.name == L"Tokyo") tokyo = cl.id;
        pick({src_index(fb, 0)});
        w->add_to_collection(tokyo);
        w->show_collection(tokyo);
        loaded();
        why("tokyo_master", tokyo != 0 && w->source().photos.size() == 1 && w->source_collection() == tokyo);
        const size_t journal0 = w->journal()->size();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        const PhotoRef Q = [&] {
            for (const PhotoRef& r : w->source().photos)
                if (r.copy != 0) return r;
            return PhotoRef{};
        }();
        const LibraryGroup* g = w->journal()->to_undo();
        why("joined", Q.copy == 3 && w->source().photos.size() == 2 && g && g->extra.find("\"c\":" + std::to_string(tokyo)) != std::string::npos &&
                          w->journal()->size() == journal0 + 1);   // 3: copy 2 was removed and its record is kept, so its number is not used again
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_leaves", w->source().photos.size() == 1 && members(tokyo).size() == 2 && !in_catalog(Q));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo_returns", w->source().photos.size() == 2 && in_catalog(Q));
        // a copy alone in a collection
        w->show_catalog_photos();
        new_answer = MainWindow::NewCollectionAnswer{L"Kyoto", false};
        w->new_collection();
        for (const Collection& cl : w->collections().list())
            if (cl.name == L"Kyoto") kyoto = cl.id;
        pick({src_index(fa, 2)});   // N1, copy 2 of the first photo
        w->add_to_collection(kyoto);
        const std::vector<fs::path> k = members(kyoto);
        const std::wstring member = N1.copy ? wide(normal_path(member_path(N1))) : std::wstring();   // N1 is empty when vcopy_grid_many failed
        why("copy_only", k.size() == 1 && wide(k[0]) == member);
        w->show_collection(kyoto);
        loaded();
        why("master_not_in", w->source().photos.size() == 1 && same_id(w->source().photos[0], N1));
        press(Qt::CTRL | Qt::Key_Z);
        why("membership_undone", members(kyoto).empty() && w->source().photos.empty());
        press(Qt::CTRL | Qt::Key_Y);
        why("membership_redone", members(kyoto).size() == 1 && wide(members(kyoto)[0]) == member &&
                                     w->source().photos.size() == 1);
        // a copy dragged onto a collection: only that copy is added
        w->show_catalog_photos();
        new_answer = MainWindow::NewCollectionAnswer{L"Drag", false};
        w->new_collection();
        uint64_t drag_id = 0;
        for (const Collection& cl : w->collections().list())
            if (cl.name == L"Drag") drag_id = cl.id;
        w->select_none();
        const std::unique_ptr<QMimeData> mime = w->drag_mime(src_index(fa, 2));
        std::vector<fs::path> dragged;
        if (mime)
            for (const QString& l : QString::fromUtf8(mime->data(kPhotosMime)).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) dragged.emplace_back(l.toStdWString());
        w->add_to_collection(drag_id, dragged);
        why("drag_copy_only", drag_id != 0 && dragged.size() == 1 && members(drag_id).size() == 1 && wide(members(drag_id)[0]) == member);
        press(Qt::CTRL | Qt::Key_Z);
        why("drag_undo", members(drag_id).empty());
        press(Qt::CTRL | Qt::Key_Y);
        why("drag_redo", members(drag_id).size() == 1 && wide(members(drag_id)[0]) == member);
        check("vcopy_sources", why.s.empty(), why.s);
    }

    // ---- vcopy_more: Develop Ctrl+Z on one of several copies; Loupe and Compare; Develop's fallback when the master is filtered out
    {
        Why why;
        w->show_catalog_photos();
        const auto newer = [&](const std::vector<PhotoRef>& before) {
            std::vector<PhotoRef> v;
            for (const PhotoRef& r : cat())
                if (std::none_of(before.begin(), before.end(), [&](const PhotoRef& x) { return same_id(x, r); })) v.push_back(r);
            return v;
        };
        // (i) two copies made in Grid, one of them open in Develop: its Ctrl+Z takes both
        w->set_mode(Mode::Grid);
        pick({src_index(fb, 0), src_index(fc, 0)});
        const std::vector<PhotoRef> b1 = cat();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        const std::vector<PhotoRef> two = newer(b1);
        why("two_made", two.size() == 2);
        if (two.size() == 2) {
            w->set_mode(Mode::Develop);
            open_at(src_index(two[0].path, two[0].copy));
            press(Qt::CTRL | Qt::Key_Z);
            loaded();
            w->edits()->flush();
            why("multi_undo", cat() == b1 && shown().copy == 0 && w->status() == text_walked(true, 2, 0) && pos_of(two[0]) == 0 && pos_of(two[1]) == 0);
            w->set_mode(Mode::Grid);
            press(Qt::CTRL | Qt::Key_Y);
            w->edits()->flush();
            why("multi_redo", cat().size() == b1.size() + 2 && in_catalog(two[0]) && in_catalog(two[1]) && pos_of(two[1]) == 1);
        }
        // (ii) Loupe: create opens the copy, Ctrl+Z (its own step) takes it away and opens the master
        w->set_mode(Mode::Loupe);
        open_at(src_index(fa, 0));
        const std::vector<PhotoRef> b2 = cat();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        why("loupe_create", cat().size() == b2.size() + 1 && shown().copy != 0 && shown().path == normal_path(fa));
        press(Qt::CTRL | Qt::Key_Z);
        loaded();
        why("loupe_undo", cat() == b2 && shown().copy == 0 && w->mode() == Mode::Loupe);
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Y);
        why("loupe_redo", cat().size() == b2.size() + 1);
        // (iii) Compare: two picked, a copy of each, the undo and redo are the journal's
        pick({src_index(fa, 0), src_index(fb, 0)});
        w->set_mode(Mode::Compare);
        const std::vector<PhotoRef> b3 = cat();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        why("compare_create", cat().size() == b3.size() + 2 && w->mode() == Mode::Compare && shown().copy != 0);
        press(Qt::CTRL | Qt::Key_Z);
        why("compare_undo", cat() == b3 && w->mode() == Mode::Compare && w->status() == text_walked(true, 2, 0));
        press(Qt::CTRL | Qt::Key_Y);
        why("compare_redo", cat().size() == b3.size() + 2 && w->status() == text_walked(false, 2, 0));
        w->set_mode(Mode::Grid);
        // (iv) the filter shows only picked photos; a picked copy of an unpicked master is open in Develop and Ctrl+Z takes it away
        PhotoFilter f;
        f.flags = {Flag::Pick};
        w->set_mode(Mode::Develop);
        open_at(src_index(fc, 0));
        press(Qt::Key_P);
        const std::vector<PhotoRef> b4 = cat();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        const PhotoRef Ca = shown();
        open_at(src_index(fc, 0));
        press(Qt::Key_U);
        w->set_filter(f);
        open_at(src_index(fc, Ca.copy));
        pump_until([&] { return w->source().photos.size() == 1; }, Clock::now() + std::chrono::seconds(10));
        why("only_copy_shown", Ca.copy != 0 && w->source().photos.size() == 1 && same_id(shown(), Ca));
        press(Qt::CTRL | Qt::Key_Z);
        settle(200);
        why("none_left", cat() == b4 && w->source().photos.empty() && w->photo().empty());
        w->set_filter(PhotoFilter{});
        pump_until([&] { return w->source().photos.size() == cat().size(); }, Clock::now() + std::chrono::seconds(10));
        // (v) another picked photo is left: the photo at the copy's place opens
        open_at(src_index(fb, 0));
        press(Qt::Key_P);
        open_at(src_index(fc, 0));
        press(Qt::Key_P);
        press(Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        const PhotoRef Cb = shown();
        open_at(src_index(fc, 0));
        press(Qt::Key_U);
        w->set_filter(f);
        open_at(src_index(fc, Cb.copy));
        pump_until([&] { return w->source().photos.size() == 2; }, Clock::now() + std::chrono::seconds(10));
        const size_t b5 = cat().size();
        why("two_shown", Cb.copy != 0 && w->source().photos.size() == 2);
        press(Qt::CTRL | Qt::Key_Z);
        loaded();
        why("fallback", cat().size() == b5 - 1 && !in_catalog(Cb) && shown().path == normal_path(fb) && shown().copy == 0);
        w->set_filter(PhotoFilter{});
        pump_until([&] { return w->source().photos.size() == cat().size(); }, Clock::now() + std::chrono::seconds(10));
        w->set_mode(Mode::Grid);
        check("vcopy_more", why.s.empty(), why.s);
    }

    // ---- vcopy_file_changed: P3's file gets another time; its copy follows it
    {
        Why why;
        w->show_catalog_photos();
        w->set_mode(Mode::Loupe);   // the photos are loaded here (a Load frame comes), so the loader lets the file go before it is touched
        const auto touch = [&](int days) {
            for (int tries = 0; tries < 150; ++tries) {
                QFile f(QString::fromStdWString(fc.wstring()));
                if (f.open(QIODevice::ReadWrite) && f.setFileTime(QDateTime::currentDateTimeUtc().addDays(-days), QFileDevice::FileModificationTime)) return true;
                settle(100);
            }
            return false;
        };
        const auto all_follow = [&](int64_t ms) {
            size_t n = 0;
            bool ok = true;
            for (const std::vector<PhotoRef>* v : {&cat(), &w->source().photos})
                for (const PhotoRef& r : *v)
                    if (r.path == normal_path(fc)) {
                        ++n;
                        ok = ok && r.mtime_ms == ms;
                    }
            const size_t listed = size_t(std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& r) { return r.path == normal_path(fc); }));
            return ok && n == 2 * listed && listed >= 2;   // the master and every copy, in the list and in the source
        };
        const size_t cat0 = cat().size();
        why("touch1", touch(3));
        const int64_t t1 = photo_ref(fc).mtime_ms;
        why("t1_new", t1 != find_copy(fc, 0).mtime_ms);
        open_at(src_index(fc, 0));
        why("master_opened", all_follow(t1) && cat().size() == cat0 && find_copy(fc, 1).copy == 1 && grouped(w->source().photos));
        why("touch2", touch(5));
        const int64_t t2 = photo_ref(fc).mtime_ms;
        open_at(src_index(fc, 1));
        why("copy_opened", t2 != t1 && all_follow(t2) && cat().size() == cat0 && find_copy(fc, 0).mtime_ms == t2 && grouped(w->source().photos));
        check("vcopy_file_changed", why.s.empty(), why.s);
    }

    // ---- vcopy_look (plan 16 task 4, P16-R9, P16-R4): the folded corner on a copy's cell and not on its master's; "Copy 1" ("사본 1") in the strip head,
    // the Library Info's File name row and Compare's right name; the export window's file is "<name>_Copy_1.jpg"
    {
        Why why;
        const Lang lang0 = language();
        w->set_ui_language(Lang::En);
        w->show_catalog_photos();
        w->set_mode(Mode::Grid);
        const size_t im = src_index(fc, 0), ic = src_index(fc, 1);
        why("both", im != npos && ic != npos && ic == im + 1);
        if (im != npos && ic != npos) {
            // the corner: the picture's lower-left kCopyCurl box (14 logical px) of the grab differs from the master's by more than 8 codes, and its cut
            // triangle is the card's colour
            pump_until([&] { return w->grid()->cell(im) == ThumbStrip::Cell::Picture && w->grid()->cell(ic) == ThumbStrip::Cell::Picture; },
                       Clock::now() + std::chrono::seconds(30));
            settle(200);
            const QImage g = w->grid()->grab().toImage();
            const double d = g.devicePixelRatio();
            const auto corner = [&](size_t i, int margin) {   // the mean RGB of the picture's lower-left box, or with a margin only the triangle the fold cuts off
                const Box pb = w->grid()->picture_box(i);
                double sum[3] = {0, 0, 0};
                int n = 0;
                const int box = int(std::lround(theme::kCopyCurl * d));
                const int left = int(std::lround(pb.x * d)), bottom = int(std::lround((pb.y + pb.h) * d));
                for (int dy = 1; dy < box; ++dy)
                    for (int dx = 1; dx < box; ++dx) {
                        if (margin > 0 && dx + dy > box - margin) continue;
                        const QRgb c = g.pixel(left + dx, bottom - dy);
                        sum[0] += qRed(c), sum[1] += qGreen(c), sum[2] += qBlue(c);
                        ++n;
                    }
                return std::array<double, 3>{sum[0] / n, sum[1] / n, sum[2] / n};
            };
            const auto diff = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
                return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
            };
            const QColor card = style::colour(style::ui().card);
            const std::array<double, 3> card_rgb{double(card.red()), double(card.green()), double(card.blue())};
            why("box_differs", diff(corner(ic, 0), corner(im, 0)) > 8);
            why("cut_is_card", diff(corner(ic, int(std::lround(4 * d))), card_rgb) <= 4);
        }
        // the names: the strip head (the copy is current), Library's Info File name, Compare's right side, in both languages
        const auto info_name = [&]() -> std::wstring {
            for (const InfoRow& r : w->info_panel()->rows())
                if (r.label == Str::InfoFileName) return r.value;
            return {};
        };
        w->set_mode(Mode::Loupe);
        open_at(src_index(fc, 1));
        const std::wstring tail_en = L"Copy 1", tail_ko = L"사본 1", file = fc.filename().wstring();
        const auto has = [](const std::wstring& s, const std::wstring& what) { return s.find(what) != std::wstring::npos; };
        why("head_en", has(w->strip_card()->head(), file + L" · " + tail_en));
        why("info_en", info_name() == file + L" · " + tail_en);
        w->set_reference(w->source().photos[src_index(fc, 0)]);
        pick({src_index(fc, 1)});
        w->set_mode(Mode::Compare);
        settle(400);
        why("compare_en", w->compare_view()->side(0).name == file && w->compare_view()->side(1).name == file + L" · " + tail_en);
        w->set_ui_language(Lang::Ko);
        settle(400);
        why("compare_ko", w->compare_view()->side(1).name == file + L" · " + tail_ko);
        w->set_mode(Mode::Loupe);
        open_at(src_index(fc, 1));
        why("head_ko", has(w->strip_card()->head(), file + L" · " + tail_ko));
        why("info_ko", info_name() == file + L" · " + tail_ko);
        w->set_ui_language(Lang::En);
        // the export window's file: <stem>_Copy_1.jpg for the copy, the stem alone for the master
        const auto export_file = [&]() -> std::wstring {
            std::wstring text;
            QTimer::singleShot(600, [&text] {
                if (auto* m = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                    if (const auto* e = dynamic_cast<ExportDialog*>(m)) text = e->target().wstring();   // plan 30 task 4: the file the dialog would write
                    m->reject();
                }
            });
            w->choose_export();
            return text;
        };
        const std::wstring stem = fc.stem().wstring();
        const std::wstring copy_file = export_file();
        why("export_copy", copy_file.ends_with(stem + L"_Copy_1.jpg"));
        open_at(src_index(fc, 0));
        const std::wstring master_file = export_file();
        why("export_master", master_file.ends_with(stem + L".jpg") && !has(master_file, L"_Copy_"));
        w->set_ui_language(lang0);
        w->set_mode(Mode::Grid);
        check("vcopy_look", why.s.empty(), why.s);
    }

    // ---- vcopy_counts (final review F1, F2): the section's counts follow a create, a remove, an undo and a redo; a failed collections write takes the create back
    {
        Why why;
        w->show_catalog_photos();
        w->set_mode(Mode::Grid);
        new_answer = MainWindow::NewCollectionAnswer{L"Count", false};
        w->new_collection();
        uint64_t cnt = 0;
        for (const Collection& cl : w->collections().list())
            if (cl.name == L"Count") cnt = cl.id;
        pick({src_index(fa, 0)});
        w->add_to_collection(cnt);
        const std::string cid = "c:" + std::to_string(cnt);
        const auto row = [&](const std::string& id) -> std::wstring {
            PresetList* l = w->collection_list();
            for (size_t i = 0; i < l->rows(); ++i)
                if (l->row_at(i).id == id) return l->row_at(i).name;
            return L"<none>";
        };
        const auto counts = [&](size_t all, size_t in) {   // "All Photos · N" and "Count · M"
            return row("all") == std::wstring(app::tr(Str::CollectionAllPhotos)) + L" · " + count_text(all) && row(cid) == L"Count · " + count_text(in);
        };
        w->show_catalog_photos();   // "All Photos" without a collection shown: a create and its undo
        pick({src_index(fa, 0)});
        const size_t all_a = cat().size();
        press(Qt::CTRL | Qt::Key_Apostrophe);
        why("all_create", row("all") == std::wstring(app::tr(Str::CollectionAllPhotos)) + L" · " + count_text(all_a + 1));
        press(Qt::CTRL | Qt::Key_Z);
        why("all_undo", row("all") == std::wstring(app::tr(Str::CollectionAllPhotos)) + L" · " + count_text(all_a));
        w->show_collection(cnt);
        loaded();
        const size_t all0 = cat().size();
        why("base", cnt != 0 && counts(all0, 1) && w->source().photos.size() == 1);
        pick({0});
        press(Qt::CTRL | Qt::Key_Apostrophe);
        w->edits()->flush();
        why("create", cat().size() == all0 + 1 && w->source().photos.size() == 2 && counts(all0 + 1, 2));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat().size() == all0 && counts(all0, 1));   // the membership stays (P16-R8) but the copy is not in the list: not counted
        press(Qt::CTRL | Qt::Key_Y);
        why("redo", cat().size() == all0 + 1 && counts(all0 + 1, 2));
        size_t at = npos;
        for (size_t i = 0; i < w->source().photos.size(); ++i)
            if (w->source().photos[i].copy != 0) at = i;
        why("copy_at", at != npos);
        if (at != npos) {
            pick({at});
            box_answer = 1;
            remove_copy();
            box_answer = 0;
            why("remove", cat().size() == all0 && counts(all0, 1));
            press(Qt::CTRL | Qt::Key_Z);
            why("remove_undo", cat().size() == all0 + 1 && counts(all0 + 1, 2));
        }
        // F2: the collections file cannot be written. The copy would be in no shown photo, so the create is taken back: no copy, no group, no member,
        // and the info line keeps the error (nothing writes over it)
        pick({0});
        const std::vector<PhotoRef> before = cat();
        const size_t journal1 = w->journal()->size(), source1 = w->source().photos.size(), members1 = w->collections().find(cnt)->photos.size();
        const fs::path cf = w->catalog()->collections_file();
        std::error_code ec;
        fs::permissions(cf, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove, ec);
        press(Qt::CTRL | Qt::Key_Apostrophe);
        w->edits()->flush();
        fs::permissions(cf, fs::perms::owner_write, fs::perm_options::add, ec);
        why("fail_nothing", cat() == before && w->journal()->size() == journal1 && w->source().photos.size() == source1 &&
                                w->collections().find(cnt)->photos.size() == members1 && counts(all0 + 1, 2));
        why("fail_text", w->status().find(std::wstring(app::tr(Str::ErrorCollectionsWrite))) != std::wstring::npos);
        w->show_catalog_photos();
        w->set_mode(Mode::Grid);
        check("vcopy_counts", why.s.empty(), why.s);
    }
    close();

    // ---- vcopy_big: catalog B, 3,708 photos (the three and 3,705 with no file: the owner's catalog size, F3); the first 200 picked, Ctrl+' on the worker
    {
        Why why;
        constexpr int kBigGhosts = 3705;
        constexpr size_t kBig = 3 + kBigGhosts;
        {
            std::unique_ptr<Catalog> c = Catalog::open(b, true);
            std::vector<PhotoRef> list{photo_ref(fa), photo_ref(fb), photo_ref(fc)};
            for (int i = 0; i < kBigGhosts; ++i) list.push_back(PhotoRef{ghosts / std::format(L"g{:04}.ARW", i), 1000u + uint64_t(i), 1700000000000 + i});
            c->add_photos(list);
        }
        if (const std::string up = start(b, false); !up.empty()) {
            print_line(line + " vcopy_big: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        w->set_mode(Mode::Grid);
        why("big_source", w->source().photos.size() == kBig && cat().size() == kBig);
        click(0);
        click(199, Qt::ShiftModifier);
        settle(100);
        why("two_hundred_picked", w->grid()->selection().count() == 200);
        const size_t journal0 = w->journal()->size();
        // plan 16 task 7 measure: the UI thread's longest gap (a 10 ms timer) and the time to the worker's end, as plan 14c's ops
        double gap = 0;
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            gap = std::max(gap, ms_of(now - last));
            last = now;
        });
        tick.start(10);
        double create_gap = 0;
        const auto timed = [&](const char* name, QKeyCombination k) {
            gap = 0;
            last = Clock::now();
            const Clock::time_point t0 = Clock::now();
            send_key(*w, k);
            const double submit_ms = ms_of(Clock::now() - t0);
            const bool busy = w->library_busy();
            const bool ended = idle();
            const double worker_ms = ms_of(Clock::now() - t0);
            settle(100);
            print_line(std::format("selftest-vcopy: measure big_{}_submit_ms={:.1f} big_{}_worker_ms={:.0f} big_{}_ui_gap_ms={:.1f}", name, submit_ms, name,
                                   worker_ms, name, gap),
                       o.report);
            if (std::string_view(name) == "create") create_gap = gap;
            return std::pair<bool, bool>(busy, ended);
        };
        const auto made = timed("create", Qt::CTRL | Qt::Key_Apostrophe);   // 200 photos: the worker
        why("busy", made.first);
        why("ended", made.second);
        why("create_gap_under_100ms", create_gap < 100);   // plan 16 P14b-R7 bound, on a catalog of the owner's size (F3)
        w->edits()->flush();
        const LibraryGroup* g = w->journal()->to_undo();
        why("created", cat().size() == kBig + 200 && w->source().photos.size() == kBig + 200 && grouped(w->source().photos) && w->journal()->size() == journal0 + 1 &&
                           g && g->kind == "virtual_copy" && g->count == 200);
        why("picked", w->grid()->selection().count() == 200);
        const auto undone = timed("undo", Qt::CTRL | Qt::Key_Z);
        why("undo_busy", undone.first);
        w->edits()->flush();
        why("undone", cat().size() == kBig && w->source().photos.size() == kBig && w->status() == text_walked(true, 200, 0));
        timed("redo", Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        tick.stop();
        why("redone", cat().size() == kBig + 200 && w->source().photos.size() == kBig + 200 && w->status() == text_walked(false, 200, 0));
        check("vcopy_big", why.s.empty(), why.s);
        close();
    }

    // config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same, std::format("user={},cc0={}", user, cc0_same));
    }
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
