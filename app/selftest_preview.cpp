#include <QCoreApplication>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/edits.hpp"
#include "app/info.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/presets.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";   // 33 MP: the measured one

uint64_t hash_of(std::span<const float> px) {   // FNV-1a over the floats' bits
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        h = (h ^ bits) * 1099511628211ull;
    }
    return h;
}

struct Why {   // the failed parts of one check, named
    std::string s;
    void operator()(const char* part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
};

CopyMask groups(std::initializer_list<CopyGroup> g) {
    CopyMask m = 0;
    for (const CopyGroup x : g) m |= CopyMask(1) << unsigned(x);
    return m;
}

}  // namespace

// --selftest-preset-preview <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 34 task 2): the preset under the mouse shown on the viewer and the
// Navigator, on the real window with Qt events sent to the Presets list. <CC0 folder> is read only; the test catalog <d>, <stem>-app.json and
// <stem>-presets.json are under the build tree. The presets: Plain (Basic), Film (Film & Paper, on an automatic photo), Mist (both mists), Frame (a
// Transform with Constrain Crop: the one kind of preset that changes the picture's size). Checks, in order (each named in the result line):
// - rest: nothing at the hover, the preview 0.15 s later, another row's after it, the photo's own (its pixels) on leaving;
// - untouched: with a preview on, the settings, the panel, the History, Copy, a new preset and the film-less "before" are the photo's own; after leaving
//   every file of the catalog's edits folder is byte for byte as it was;
// - click_plain, click_film, click_mist: the preview's full pixels and Navigator equal the applied ones; from the press on every frame has the applied
//   settings (no flash of the photo's own); one History step;
// - size: 100 % at a chosen place, Frame's preview changes the picture's size and is fitted, leaving brings the zoom and the place back;
// - slider: a slider moved in a preview starts from the photo's own settings;
// - ends: the row's menu, Ctrl+Z, a rating, the window going to the back, the crop tool, a deleted preset;
// - not_shown: the crop tool, a held slider, Grid, no film `\`, no photo;
// - photo_switch, close: in a preview neither saves anything, the next photo opens with its own settings;
// - sweep: the rows run over fast post nothing; run over at the resting speed the last one is what stays, no gap of the UI thread over 100 ms;
// - config: the user's app.json, edits, thumbs, catalogs and the photos' folder untouched.
// hover_ms: the hover to the first picture (preview quality), to the full one, to the Navigator, on the 33 MP photo (0.15 s of rest in each).
// --pictures <dir>: the window without a preview, with one, and after leaving, instead of testing. Exit 0 when every check passes, else 1.
int selftest_preset_preview(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-preset-preview: usage error: --selftest-preset-preview <CC0 folder> --data-dir <d> [--pictures <dir>]", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), presets_file = parent / (stem + L"-presets.json");
    const std::vector<fs::path> files{cc0 / kPhotoA, cc0 / kPhotoB, cc0 / kPhotoC};
    for (const fs::path& f : files)
        if (!fs::is_regular_file(f)) {
            print_line("selftest-preset-preview: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove(presets_file, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(560);
    std::string line = "selftest-preset-preview:", records;
    bool all = true;
    const auto check = [&](const std::string& name, const std::string& why) {
        line += " " + name + (why.empty() ? "=ok" : "=WRONG(" + why + ")");
        all = all && why.empty();
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << records << " [progress]\n";
    };

    std::string plain, film, mist, frame;   // the presets' ids
    {
        PresetStore store(presets_file);
        RenderSettings s = portra_start(app_default_settings());
        s.edit.contrast = 40;
        s.edit.saturation = -40;
        plain = store.add(L"Plain", groups({CopyGroup::Basic}), s).id;
        s = portra_start(app_default_settings());
        s.film = "kodak_ektar_100";
        film = store.add(L"Film", groups({CopyGroup::FilmPaper}), s).id;
        s = portra_start(app_default_settings());
        s.mist.active = s.enlarger_mist.active = true;
        mist = store.add(L"Mist", groups({CopyGroup::Mist}), s).id;
        s = portra_start(app_default_settings());
        s.transform.rotate = 6;
        s.transform.vertical = 30;
        s.transform.constrain = true;
        frame = store.add(L"Frame", groups({CopyGroup::Transform}), s).id;
    }

    std::mutex mu;   // guards full, fulls (the GPU thread writes them)
    uint64_t full = 0;
    size_t fulls = 0;
    std::vector<FrameTimes> seen;
    std::vector<std::pair<Clock::time_point, NavImage>> navs;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->presets_path = presets_file;
        n->reload_presets();
        n->show_box = [](QMessageBox&) {};
        n->show_copy_dialog = [](CopyDialog& dlg) {
            if (QLineEdit* e = dlg.findChild<QLineEdit*>()) e->setText("Saved");
            return true;
        };
        n->confirm_delete_preset = [](const std::wstring&) { return true; };
        if (create) {
            std::vector<PhotoRef> refs;
            for (const fs::path& f : files) refs.push_back(photo_ref(f));
            Catalog::open(a, true)->add_photos(refs);
        }
        if (!n->open_catalog(a, false)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        navs.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->on_navigator = [&navs](const NavImage& i) { navs.emplace_back(Clock::now(), i); };
        n->renderer()->on_full_pixels = [&](JobKind, std::span<const float> px) {
            const uint64_t h = hash_of(px);
            std::lock_guard lk(mu);
            full = h;
            ++fulls;
        };
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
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
        const bool ok = w->closed();
        guard.reset();
        w.reset();
        return ok;
    };
    const auto full_hash = [&] {
        std::lock_guard lk(mu);
        return full;
    };
    // The full render of s on the screen and its picture in the Navigator, and nothing more coming
    const auto shown = [&](const RenderSettings& s) {
        const bool ok = pump_until(
            [&] {
                const auto last = std::find_if(seen.rbegin(), seen.rend(), [](const FrameTimes& f) { return f.kind != JobKind::View; });
                return last != seen.rend() && last->generation == w->generation() && last->settings == s &&
                       (last->kind == JobKind::Release || last->kind == JobKind::Load);
            },
            Clock::now() + std::chrono::seconds(40));
        settle(250);
        return ok;
    };
    const auto open = [&](size_t i) {
        w->show_index(i);
        const uint64_t g = w->generation();
        const bool ok = pump_until(
            [&] {
                return w->adjustments().photo().has_value() &&
                       std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; });
            },
            Clock::now() + std::chrono::seconds(40));
        settle(300);
        return ok;
    };
    PresetList* list = nullptr;
    const auto row_point = [&](const std::string& id) {
        for (size_t i = 0; i < list->rows(); ++i)
            if (list->row_at(i).id == id) return list->row(i).center();
        return QPointF(-1, -1);
    };
    const auto over = [&](const std::string& id) {   // the mouse comes to the row
        std::unique_ptr<QMouseEvent> e(hover(list, row_point(id)));
        QCoreApplication::sendEvent(list, e.get());
    };
    const auto leave = [&] {
        QEvent e(QEvent::Leave);
        QCoreApplication::sendEvent(list, &e);
    };
    const auto press = [&](const std::string& id, Qt::MouseButton b = Qt::LeftButton) {
        const QPointF p = row_point(id);
        QMouseEvent dn(QEvent::MouseButtonPress, p, list->mapToGlobal(p), b, b, Qt::NoModifier);
        QCoreApplication::sendEvent(list, &dn);
        QMouseEvent up(QEvent::MouseButtonRelease, p, list->mapToGlobal(p), b, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(list, &up);
    };
    const auto rest = [&](const std::string& id) {   // the mouse rests on the row until its preview is on (or never comes)
        leave();
        over(id);
        return pump_until([&] { return w->preset_preview() != nullptr; }, Clock::now() + std::chrono::milliseconds(600));
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto edits_files = [&] {
        w->edits()->flush();
        return file_hashes(w->catalog()->edits_dir());
    };
    const auto nav_now = [&] { return navs.empty() ? std::vector<uint32_t>{} : navs.back().second.bgra; };
    const auto finish = [&] {
        if (w) close();
        tidy();
        print_line(line + records, o.report);
        return all ? 0 : 1;
    };

    if (const std::string up = start(true); !up.empty()) {
        check("start", up);
        return finish();
    }
    list = w->preset_list();
    if (!open(0)) {
        check("start", "photo");
        return finish();
    }
    edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
    edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.2; });
    shown(w->settings());

    if (!o.pictures.empty()) {
        std::error_code ec;
        fs::create_directories(o.pictures, ec);
        const auto picture = [&](const char* what) {
            wait_zoom_text_gone(*w);
            std::optional<NavImage> canvas;
            w->capture_canvas([&canvas](const NavImage& i) { canvas = i; });
            const bool got = pump_until([&] { return canvas.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return got && window_image(*w, w->devicePixelRatioF(), &*canvas).save(QString::fromStdWString((o.pictures / (std::string("2026-12-23_preview-") + what + ".png")).wstring()));
        };
        Why why;
        why("without", picture("1-without"));
        for (const auto& [id, name] : {std::pair{plain, "2-plain"}, std::pair{film, "3-film"}, std::pair{mist, "4-mist"}, std::pair{frame, "5-frame"}}) {
            why(name, rest(id) && shown(*w->preset_preview()) && picture(name));
        }
        leave();
        why("left", shown(w->settings()) && picture("6-left"));
        check("pictures", why.s);
        return finish();
    }

    const RenderSettings own = w->settings();
    const uint64_t own_hash = full_hash();
    const std::vector<uint32_t> own_nav = nav_now();
    {   // rest
        Why why;
        leave();
        over(plain);
        const auto t0 = Clock::now();
        why("early", !w->preset_preview());
        why("comes", pump_until([&] { return w->preset_preview() != nullptr; }, t0 + std::chrono::seconds(1)));
        const double ms = ms_of(Clock::now() - t0);
        why("time", ms >= 140 && ms < 400);
        const RenderSettings first = w->preset_preview() ? *w->preset_preview() : own;
        why("look", first.edit.contrast == 40 && first.edit.saturation == -40 && first.film == own.film);
        why("screen", shown(first) && full_hash() != own_hash);
        why("navigator", nav_now() != own_nav);
        over(film);
        why("stays", w->preset_preview() && *w->preset_preview() == first);   // the row before's until this one's time
        why("next", pump_until([&] { return w->preset_preview() && w->preset_preview()->film == "kodak_ektar_100"; }, Clock::now() + std::chrono::seconds(1)));
        why("own_base", w->preset_preview() && w->preset_preview()->edit == own.edit);   // of the photo's own, not of the first preview
        why("next_screen", w->preset_preview() && shown(*w->preset_preview()));
        leave();
        why("left", !w->preset_preview() && shown(own));
        why("pixels", full_hash() == own_hash);
        why("navigator_back", nav_now() == own_nav);
        check("rest", why.s);
        records += std::format(" rest_ms={:.0f}", ms);
    }
    {   // untouched
        Why why;
        const auto before = edits_files();
        const size_t steps = w->history().steps(), position = w->history().position();
        const std::wstring title = w->windowTitle().toStdWString();
        why("preview", rest(film) && shown(*w->preset_preview()));
        why("settings", w->settings() == own);
        why("panel", w->adjustments().settings() == own);
        why("history", w->history().steps() == steps && w->history().position() == position);
        why("title", w->windowTitle().toStdWString() == title);
        w->copy_settings(false);
        why("copy", w->copied() && w->copied()->settings == own);
        why("still", w->preset_preview() != nullptr);
        w->save_as_preset();
        const auto saved = std::ranges::find_if(w->presets().list(), [](const Preset& p) { return p.name == L"Saved"; });
        why("save_preset", saved != w->presets().list().end() && saved->settings_json.find("ektar") == std::string::npos);
        why("list_refresh", !w->preset_preview());
        if (saved != w->presets().list().end()) w->delete_preset(std::string(saved->id));
        why("again", rest(mist) && shown(*w->preset_preview()));
        leave();
        why("back", shown(own));
        settle(600);
        why("files", !before.empty() && edits_files() == before);
        check("untouched", why.s);
    }
    for (const auto& [id, name] : {std::pair{plain, "click_plain"}, std::pair{film, "click_film"}, std::pair{mist, "click_mist"}}) {
        Why why;
        const size_t position = w->history().position();
        if (!rest(id)) {
            check(name, "no preview");
            continue;
        }
        const RenderSettings look = *w->preset_preview();
        why("screen", shown(look));
        const uint64_t preview_hash = full_hash();
        const std::vector<uint32_t> preview_nav = nav_now();
        const size_t from = seen.size();
        size_t before;
        {
            std::lock_guard lk(mu);
            before = fulls;
        }
        press(id);
        why("ended", !w->preset_preview());
        why("applied", w->settings() == look);
        why("metered", !look.auto_exposure || look.ae_ev != 0);
        why("step", w->history().position() == position + 1 && w->history().steps() == position + 1);
        why("full", pump_until(
                        [&] {
                            std::lock_guard lk(mu);
                            return fulls > before;
                        },
                        Clock::now() + std::chrono::seconds(20)));
        settle(400);
        why("pixels", full_hash() == preview_hash);
        why("navigator", nav_now() == preview_nav);
        why("no_flash", std::all_of(seen.begin() + ptrdiff_t(from), seen.end(), [&](const FrameTimes& f) { return f.settings == look; }));
        w->undo();
        why("undone", w->settings() == own && shown(own) && full_hash() == own_hash);
        leave();
        check(name, why.s);
    }
    {   // size
        Why why;
        w->zoom_to(1);
        w->navigator()->on_point(0.3, 0.35);
        settle(150);
        const ViewState v = w->view();
        const QSize size = w->shown_size();
        why("start", v.one_to_one);
        why("preview", rest(frame) && shown(*w->preset_preview()));
        why("changed", w->shown_size() != size && !w->view().one_to_one);
        why("own_crop", w->settings().geometry == own.geometry);
        leave();
        const ViewState b = w->view();
        why("restored", w->shown_size() == size && b.one_to_one && b.zoom == v.zoom && b.centre_x == v.centre_x && b.centre_y == v.centre_y);
        why("screen", shown(own) && full_hash() == own_hash);
        why("plain_keeps", rest(plain) && w->view().one_to_one && w->view().centre_x == v.centre_x);   // the same size: compared in place
        leave();
        w->fit();
        shown(own);
        check("size", why.s);
    }
    {   // slider
        Why why;
        why("preview", rest(plain));
        SliderRow* row = w->adjustments().slider("exposure_ev");
        const auto send = [&](QEvent::Type type, double t) {
            std::unique_ptr<QMouseEvent> e(mouse(row, type, row->point_at(t)));
            QCoreApplication::sendEvent(row, e.get());
        };
        const double t = row->track_t(row->value());
        send(QEvent::MouseButtonPress, t);
        send(QEvent::MouseMove, t + 0.1);
        why("ended", !w->preset_preview());
        RenderSettings want = own;
        want.exposure_ev = w->settings().exposure_ev;
        why("base", w->settings() == want && want.exposure_ev != own.exposure_ev);
        over(film);   // held: no preview
        settle(300);
        why("held", !w->preset_preview() && w->adjustments().dragging());
        send(QEvent::MouseButtonRelease, t + 0.1);
        why("screen", shown(want));
        w->undo();
        why("undone", w->settings() == own && shown(own));
        leave();
        check("slider", why.s);
    }
    {   // ends
        Why why;
        bool menu = false;
        w->popup_menu = [&](QMenu&, const QPoint&) { menu = !w->preset_preview(); };
        why("menu", rest(plain) && (press(plain, Qt::RightButton), menu));
        const size_t position = w->history().position();
        why("undo", rest(plain) && (w->undo(), !w->preset_preview() && w->history().position() == position - 1));
        w->redo();
        why("redo", w->settings() == own);
        why("rating", rest(plain) && (send_key(*w, Qt::Key_3), !w->preset_preview()) && w->settings() == own);
        w->undo();
        QEvent back(QEvent::ActivationChange);
        // a Mac makes the test's window the active one: the event then says nothing was left, and the preview stays
        why("window", rest(plain) && (QCoreApplication::sendEvent(w.get(), &back), bool(w->preset_preview()) == (kMac && w->isActiveWindow())));
        leave();
        why("scroll", rest(plain) && (list->move(list->pos() - QPoint(0, 5)), !w->preset_preview()));   // the rows moved under a still mouse
        list->move(list->pos() + QPoint(0, 5));
        why("crop", rest(plain) && (w->set_crop_mode(true), !w->preset_preview()));
        w->set_crop_mode(false);
        w->save_as_preset();
        const auto saved = std::ranges::find_if(w->presets().list(), [](const Preset& p) { return p.name == L"Saved"; });
        const std::string gone = saved == w->presets().list().end() ? std::string() : saved->id;
        edit("contrast", [](RenderSettings& s) { s.edit.contrast = 20; });   // "Saved" is not what the photo has any more
        why("saved", !gone.empty() && rest(gone));
        w->delete_preset(gone);
        why("deleted", !w->preset_preview());
        w->undo();   // the deletion or the edit, whichever is newest
        while (w->settings() != own && w->history().position() > 0) w->undo();
        why("own", w->settings() == own && shown(own));
        check("ends", why.s);
    }
    {   // not_shown
        Why why;
        w->set_crop_mode(true);
        why("crop", !rest(plain));
        w->set_crop_mode(false);
        w->before_film(true);
        why("before", !rest(plain));
        w->before_film(false);
        w->set_mode(Mode::Grid);
        why("grid", !rest(plain));
        w->set_mode(Mode::Develop);
        settle(300);
        why("develop", rest(plain));
        leave();
        why("own", shown(own));
        check("not_shown", why.s);
    }
    {   // sweep
        Why why;
        settle(1500);   // the photo's own Release after the last check's preview, left before its first frame came
        const size_t from = seen.size();
        for (int k = 0; k < 40; ++k) {
            over(k % 4 == 0 ? plain : k % 4 == 1 ? film : k % 4 == 2 ? mist : frame);
            settle(20);
        }
        leave();
        settle(300);
        why("fast", std::none_of(seen.begin() + ptrdiff_t(from), seen.end(), [](const FrameTimes& f) { return f.kind == JobKind::Drag || f.kind == JobKind::Release; }));
        double gap = 0;
        auto last = Clock::now();
        for (int k = 0; k < 12; ++k) {   // each row just long enough: a preview each, replaced by the next one's
            over(k % 3 == 0 ? film : k % 3 == 1 ? mist : plain);
            const auto until = Clock::now() + std::chrono::milliseconds(190);
            last = Clock::now();
            while (Clock::now() < until) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                gap = std::max(gap, ms_of(Clock::now() - last));
                last = Clock::now();
            }
        }
        const auto stopped = Clock::now();
        why("last", w->preset_preview() && w->preset_preview()->edit.contrast == 40&& shown(*w->preset_preview()));
        const double after = ms_of(Clock::now() - stopped) - 250;   // shown()'s settle
        leave();
        why("own", shown(own) && full_hash() == own_hash);
        why("gap", gap < 100);
        check("sweep", why.s);
        records += std::format(" sweep_gap_ms={:.1f} sweep_last_ms={:.0f}", gap, after);
    }
    {   // photo_switch
        Why why;
        const auto before = edits_files();
        const PhotoRef ref = w->source().photos[w->current()];
        why("preview", rest(film));
        why("open", open(1));
        why("ended", !w->preset_preview());
        why("next_own", w->settings().film != "kodak_ektar_100");
        const RenderSettings next = w->settings();
        settle(400);
        auto after = edits_files();
        for (const auto& [name, hash] : before) why("files", after.count(name) && after[name] == hash);
        why("back", open(0) && w->settings() == own && shown(own));
        why("ref", w->source().photos[w->current()].path == ref.path);
        w->show_index(1);   // (its Load not shown yet: nothing under the mouse)
        over(film);
        w->show_index(0);
        settle(1500);
        why("quick", w->settings() == own);
        leave();
        shown(own);
        // the export dialog's picture is the photo's own: in the preview, after it ended in Grid (no frame is presented there), and of the next photo
        const QImage mine = w->navigator()->image();
        why("export_preview", rest(film) && shown(*w->preset_preview()) && w->navigator()->image() != mine && w->export_picture() == mine);
        const auto newest = [&](const char* part) {   // the Navigator's newest picture, of the photo's own settings, is the dialog's
            why(part, pump_until([&] { return !navs.empty() && navs.back().second.generation == w->generation() && navs.back().second.settings == w->settings(); },
                                 Clock::now() + std::chrono::seconds(20)));
            settle(300);
            why(part, w->export_picture() == w->navigator()->image());
        };
        w->set_mode(Mode::Grid);
        w->show_index(1);   // at once: the preview's end not rendered yet
        why("export_switch", w->export_picture() != mine || w->navigator()->image() == mine);
        newest("export_next");
        why("export_other", w->export_picture() != mine);
        w->show_index(0);
        newest("export_back");
        w->set_mode(Mode::Develop);
        shown(own);
        why("export_rest", rest(film) && shown(*w->preset_preview()));
        w->set_mode(Mode::Grid);
        newest("export_grid");
        why("export_mine", w->export_picture() == mine);
        w->set_mode(Mode::Develop);
        leave();
        shown(own);
        check("photo_switch", why.s);
    }
    {   // the measured one: 33 MP
        Why why;
        why("open", open(2));
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        why("own", shown(w->settings()));
        for (const auto& [id, name] : {std::pair{plain, "plain"}, std::pair{film, "film"}, std::pair{mist, "mist"}, std::pair{frame, "frame"}}) {
            std::vector<double> first, whole, nav;
            for (int k = 0; k < 3; ++k) {
                const size_t from = seen.size(), nfrom = navs.size();
                const auto t0 = Clock::now();
                if (!rest(id) || !shown(*w->preset_preview())) {
                    why(name, false);
                    break;
                }
                bool one = false;
                for (size_t i = from; i < seen.size(); ++i) {
                    if (seen[i].kind == JobKind::View || !(seen[i].settings == *w->preset_preview())) continue;
                    if (!std::exchange(one, true)) first.push_back(ms_of(seen[i].presented - t0));
                    if (seen[i].kind == JobKind::Release) whole.push_back(ms_of(seen[i].presented - t0));
                }
                if (navs.size() > nfrom) nav.push_back(ms_of(navs.back().first - t0));
                leave();
                why("back", shown(w->settings()));
            }
            records += std::format(" hover_ms_{}={:.0f}/{:.0f}/{:.0f}", name, median_of(first), median_of(whole), median_of(nav));
        }
        const auto g =w->renderer()->gpu_stats();
        records += std::format(" device_peak_mib={:.0f} budget_usage_mib={:.0f}", g.device_peak_mib, g.budget_usage_mib);
        check("measure", why.s);
    }
    {   // close, in a preview
        Why why;
        const auto before = edits_files();
        const RenderSettings photo = w->settings();
        why("preview", rest(film));
        why("closed", close());
        why("files", !before.empty() && file_hashes(a / "edits") == before);
        const std::string up = start(false);
        list = w ? w->preset_list() : nullptr;
        why("again", up.empty() && open(2) && w->settings() == photo);
        check("close", why.s);
    }
    if (w) close();
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before ? "" : "changed");
    return finish();
}

}  // namespace otaru::app
