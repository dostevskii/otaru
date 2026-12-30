#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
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
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/compare_view.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/reduce.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/thumbs.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";                           // a profile (distortion)
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";   // none
constexpr const char* kPhotoX = "Fujifilm_X-T5_14bit_14bit_compressed_32.RAF";          // Fujifilm: distortion and vignetting
constexpr const char* kPhotoO = "Olympus_E-M1MarkIII_16bit_43.ORF";                     // Olympus: distortion
constexpr const char* kPhotoP = "Panasonic_DC-S5_32.RW2";                               // Panasonic: distortion

// the nine Manual rows in the range table's order, their words in both languages and the History names (the panel's own table, written out)
struct ManualRow {
    const char* id;
    const wchar_t *en, *ko, *step_en;
    double to;   // where a drag goes (an explicit value: a hue end is held short of the other one)
};
const ManualRow kManual[] = {
    {"lens_manual_distortion", L"Distortion", L"왜곡", L"Manual Distortion", 40},
    {"defringe_purple", L"Purple Amount", L"보라 양", L"Defringe Purple Amount", 12},
    {"defringe_purple_lo", L"Purple Low", L"보라 낮음", L"Defringe Purple Hue", 20},
    {"defringe_purple_hi", L"Purple High", L"보라 높음", L"Defringe Purple Hue", 80},
    {"defringe_green", L"Green Amount", L"초록 양", L"Defringe Green Amount", 6},
    {"defringe_green_lo", L"Green Low", L"초록 낮음", L"Defringe Green Hue", 30},
    {"defringe_green_hi", L"Green High", L"초록 높음", L"Defringe Green Hue", 75},
    {"lens_manual_vignetting", L"Vignetting", L"비네팅", L"Lens Vignetting Amount", 50},
    {"lens_manual_midpoint", L"Midpoint", L"중간점",L"Lens Vignetting Midpoint", 30},
};

uint64_t fnv(std::span<const float> px) {   // FNV-1a over the floats' bytes
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    return h;
}

struct Full {   // one full render the GPU thread read back: its kind and a hash of its floats
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;
    size_t pixels = 0;
};

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// the picture size of a JPEG file: the first start-of-frame marker's height and width; {0, 0} for anything else
std::pair<int, int> jpeg_size(const std::string& b) {
    size_t i = 2;
    while (i + 9 < b.size() && uint8_t(b[i]) == 0xff) {
        const uint8_t m = uint8_t(b[i + 1]);
        const size_t len = (size_t(uint8_t(b[i + 2])) << 8) | uint8_t(b[i + 3]);
        if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc)
            return {(int(uint8_t(b[i + 7])) << 8) | uint8_t(b[i + 8]), (int(uint8_t(b[i + 5])) << 8) | uint8_t(b[i + 6])};
        i += 2 + len;
    }
    return {0, 0};
}

size_t differing(std::span<const float> a, std::span<const float> b) {
    if (a.size() != b.size()) return a.size() + b.size() + 1;
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
    return n;
}

bool all_finite(std::span<const float> a) { return std::all_of(a.begin(), a.end(), [](float v) { return std::isfinite(v); }); }

}  // namespace

// --selftest-lens20b <CC0 folder> --data-dir <d> [<a picture file>] (plan 20b task 5: P20b-R12, Review Focus 1, 3, 4): the Manual rows of Lens
// Corrections on the real window, a catalog of the CC0 photos (Sony: a profile; Nikon: none; X-T5, Olympus, Panasonic: the brands) and, when given, a
// picture file (no profile). The lines of the plan's gui_lens20b:
// - rows: the Manual fold after the four profile rows, folded at first, its nine rows in the range table's order, names not elided in both languages,
//   aligned with the Vignetting row;
// - grey_rows: the brands' greys and info lines (X-T5: Distortion, Vignetting; Olympus and Panasonic: Distortion; Chromatic Aberration grey for all three),
//   a photo with no profile: the three profile rows and the switch grey (the switch takes no press), the nine Manual rows live;
// - hue_clamp: Purple Hue Low dragged to 75 stops at 60, one step;
// - steps: each of the nine rows is one History step with its name;
// - defringe_step, profile_off_manual: Purple 10 is one step and moves the canvas, Purple 0 gives the first canvas again; the profile off, Manual
//   Distortion acts;
// - restart: a window opened new on the record has the History and settings, the canvas the last Release's bytes, the record's version 18 with the new keys;
// - no_profile, src_held, identity_bits, paste, memory: the Manual tab of a photo with no profile on every route, lens_src_ made by the first Drag and
//   let go at 0, the neutral values back to the untouched photo's bytes and thumbnail key, the Lens group copied, Defringe's GPU peak;
// - undo_mix, old_record_v17: twelve mixed steps undone to the start and redone, a version 17 record opened as written.
// --pictures <dir>: the window picture of the open Manual fold instead of the checks. Exit 0 when every check passes, else 1.
int selftest_lens20b(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-lens20b: usage error: --selftest-lens20b <CC0 folder> --data-dir <d> [<a picture file>]", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), out = parent / (stem + L"-out");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, px = cc0 / kPhotoX, po = cc0 / kPhotoO, pp = cc0 / kPhotoP;
    const fs::path pic = o.photos.empty() ? fs::path() : normal_path(o.photos[0]);   // a picture file: no profile either
    for (const fs::path& f : {pa, pb, px, po, pp})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-lens20b: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (!pic.empty()) args.push_back(pic);
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-lens20b: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(out, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(580);
    std::string line = "selftest-lens20b:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=FAILED" : "=FAILED(" + why + ")");
        all = all && ok;
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << " [progress]\n";
    };
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };

    std::mutex mu;   // guards the lists below
    std::vector<ThumbImage> thumbs;
    std::vector<CardImage> cards;
    std::optional<ExportDone> exported;
    std::vector<float> kept_px;   // the last Release's full render while keep_px is on
    bool keep_px = false;
    std::deque<Full> fulls;   // every full render read back, in order
    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px_) {
            const Full f{k, fnv(px_), px_.size() / 3};
            std::lock_guard lk(mu);
            if (keep_px && k == JobKind::Release) kept_px.assign(px_.begin(), px_.end());
            fulls.push_back(f);
        };
        n->on_export = [&](const ExportDone& d) { exported = d; };
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->on_thumb = [&](const ThumbImage& t) { thumbs.push_back(t); };
        n->on_card = [&](const CardImage& c) { cards.push_back(c); };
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
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
    };
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(30));
        settle(150);
        return find();
    };
    const auto wait_idle = [&] {   // no new frame for 700 ms
        const auto stop = Clock::now() + std::chrono::seconds(60);
        for (;;) {
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n) return true;
            if (Clock::now() > stop) return false;
        }
    };
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QWidget* f = w->focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(w.get());
        QKeyEvent over(QEvent::ShortcutOverride, k, m);
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) {
            QKeyEvent down(QEvent::KeyPress, k, m), up(QEvent::KeyRelease, k, m);
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
            return;
        }
        const QKeySequence seq(QKeyCombination(m, Qt::Key(k)));
        for (QAction* act : w->findChildren<QAction*>())
            if (act->isEnabled() && act->shortcuts().contains(seq)) return act->trigger();
    };
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    const auto open_at = [&](size_t i) {
        click_cell_of(w->filmstrip(), i);
        return loaded();
    };
    const auto P = [&]() -> Panel& { return w->adjustments(); };
    const auto H = [&]() -> const History& { return w->history(); };
    const auto stats_of = [&] { return w->renderer()->input_stats(); };
    const auto capture = [&]() -> std::optional<NavImage> {   // the canvas as shown, whole
        wait_zoom_text_gone(*w);
        std::optional<NavImage> pic_;
        w->capture_canvas([&](const NavImage& v) { pic_ = v; });
        pump_until([&] { return pic_.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return pic_;
    };
    const auto canvas_hash = [&](std::optional<uint64_t> want = std::nullopt, int wait_s = 12) -> uint64_t {
        uint64_t last = 0;
        const auto stop = Clock::now() + std::chrono::seconds(wait_s);
        do {
            const std::optional<NavImage> p = capture();
            last = 1469598103934665603ull;
            if (p)
                for (const uint32_t v : p->bgra)
                    for (int k = 0; k < 4; ++k) last = (last ^ ((v >> (8 * k)) & 0xff)) * 1099511628211ull;
            if (!want || last == *want) break;
            settle(250);
        } while (Clock::now() < stop);
        return last;
    };
    // a settings change as the panel reports it: one History step (dragging false) or a Drag frame (true)
    const auto change = [&](const RenderSettings& g, const char* control, bool dragging) {
        P().set_settings(g);
        w->settings_changed(g, Change{control, dragging, false});
    };
    const auto set_release = [&](const RenderSettings& g, const char* control) {
        const auto t = Clock::now();
        change(g, control, false);
        release_after(t);
        wait_idle();
    };
    // set_release unless the window already holds g (a Release of the same settings is not made)
    const auto go_to = [&](const RenderSettings& g, const char* control) {
        if (!(g == w->settings())) set_release(g, control);
    };
    const auto nfull = [&] {
        std::lock_guard lk(mu);
        return fulls.size();
    };
    // The first full render of kind k at index >= from, waited for; pixels > 0: of that size (a window that comes back up opens the catalog's
    // current photo first, plan 22 final review: its Load is seen only when it is not dropped for the open that follows, a race)
    const auto next_full = [&](size_t from, JobKind k, size_t pixels = 0) -> std::optional<Full> {
        const auto find = [&]() -> std::optional<Full> {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].kind == k && (pixels == 0 || fulls[i].pixels == pixels)) return fulls[i];
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(30));
        return find();
    };
    // set_release, and the Release's float render kept (all finite: the second)
    const auto release_px = [&](const RenderSettings& g, const char* control, std::vector<float>& px_) {
        {
            std::lock_guard lk(mu);
            keep_px = true;
            kept_px.clear();
        }
        go_to(g, control);
        std::lock_guard lk(mu);
        keep_px = false;
        px_ = std::move(kept_px);
        kept_px = {};
    };
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-lens20b: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    std::vector<fs::path> imports{pa, pb, px, po, pp};
    if (!pic.empty()) imports.push_back(pic);
    w->import_files(imports);
    loaded();
    if (w->source().photos.size() != imports.size()) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    // the catalog sorts its photos by name: each photo where it is
    const auto index_of = [&](const fs::path& f) {
        for (size_t i = 0; i < w->source().photos.size(); ++i)
            if (w->source().photos[i].path.filename() == f.filename()) return i;
        return size_t(0);
    };
    const size_t ia = index_of(pa), ib = index_of(pb), ix = index_of(px), io = index_of(po), ip = index_of(pp), ic = pic.empty() ? 0 : index_of(pic);
    const PhotoRef PA = w->source().photos[ia], PB = w->source().photos[ib];
    const fs::path a_file = w->edits()->dir() / (photo_key(PA) + ".json");
    const fs::path b_file = w->edits()->dir() / (photo_key(PB) + ".json");
    open_at(ia);
    wait_idle();
    const RenderSettings base = w->settings();
    const Vec2 xy0 = P().photo().value_or(Vec2{});

    // --pictures <dir>: the window picture of the Manual fold open, with a few rows set so that the sliders show values
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const QString file = QString::fromStdWString((o.pictures / L"2026-12-14_lens_manual_panel.png").wstring());
        const double dpr = w->devicePixelRatioF();
        RenderSettings g = w->settings();
        g.lens.manual_distortion = 30;
        g.lens.defringe.purple = 8;
        g.lens.defringe.purple_lo = 25;
        g.lens.defringe.purple_hi = 75;
        g.lens.manual_vignetting = -20;
        change(g, "lens_manual_distortion", false);
        if (!P().manual_fold()->open()) P().manual_fold()->click();
        settle(200);
        P().ensureWidgetVisible(P().control_widget("lens_manual_midpoint"));
        P().ensureWidgetVisible(P().control_widget("lens_profile"));
        P().ensureWidgetVisible(P().control_widget("lens_manual_midpoint"));
        wait_idle();
        wait_zoom_text_gone(*w);
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
        const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool ok = got && window_image(*w, dpr, &*frame).save(file);
        print_line(std::string("selftest-lens20b: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // what the profile of the open photo corrects, and the panel's greys from it
    const auto info_now = [&] { return lens_info(w->decode()->image.lens.get()); };
    const auto live = [&](const char* id) { return P().control_widget(id)->isEnabled(); };
    const auto profile_greys_ok = [&](const std::optional<LensInfo>& li, const LensCorrection& lc) {
        const bool on = li && lc.profile;
        return live("lens_profile") == li.has_value() && live("lens_ca") == (on && li->ca) && live("lens_distortion") == (on && li->distortion) &&
               live("lens_vignetting") == (on && li->vignetting);
    };
    const auto manual_live = [&] {
        bool ok = true;
        for (const ManualRow& r : kManual) ok = ok && live(r.id);
        return ok;
    };

    // ---- rows: the fold after the four profile rows, folded at first, the nine rows in the range table's order, names whole in both languages, aligned
    why.clear();
    {
        const auto y_of = [&](std::string_view id) {
            QWidget* r = P().control_widget(id);
            return r ? r->mapTo(P().widget(), QPoint(0, 0)).y() : -1;
        };
        note("fold", P().manual_fold() != nullptr);
        if (P().manual_fold()) {
            bool hidden = !P().manual_fold()->open();
            for (const ManualRow& r : kManual) hidden = hidden && !P().control_widget(r.id)->isVisible();
            note("closed_at_first", hidden);
            P().ensureWidgetVisible(P().control_widget("lens_vignetting"));
            P().manual_fold()->click();
            settle(150);
            bool shown = P().manual_fold()->open();
            for (const ManualRow& r : kManual) shown = shown && P().control_widget(r.id)->isVisible();
            note("opens", shown);
            std::vector<std::string_view> order{"crop_angle", "lens_profile", "lens_ca", "lens_distortion", "lens_vignetting"};
            for (const ManualRow& r : kManual) order.push_back(r.id);
            order.push_back("exposure_ev");
            bool ordered = true;
            for (size_t i = 0; i + 1 < order.size(); ++i) ordered = ordered && y_of(order[i]) >= 0 && y_of(order[i]) < y_of(order[i + 1]);
            note("order", ordered);
            const int head_y = P().manual_fold()->mapTo(P().widget(), QPoint(0, 0)).y();
            note("fold_between", head_y > y_of("lens_vignetting") && head_y < y_of("lens_manual_distortion"));
            // the rows are the same as the Vignetting row above: height, track and value box at the same x
            const SliderRow* ref = P().slider("lens_vignetting");
            bool aligned = ref != nullptr;
            for (const ManualRow& r : kManual) {
                const SliderRow* row = P().slider(r.id);
                aligned = aligned && row && ref && row->height() == ref->height() && row->width() == ref->width() &&
                          row->track_rect().left() == ref->track_rect().left() && row->track_rect().right() == ref->track_rect().right() &&
                          row->value_rect().left() == ref->value_rect().left();
            }
            note("aligned", aligned);
        }
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            const std::string tag = l == Lang::En ? "_en" : "_ko";
            for (const ManualRow& r : kManual) {
                const SliderRow* sl = P().slider(r.id);
                const bool name = sl && !sl->name_layout().elided && sl->name_layout().lines <= 2 && tr(sl->control().label, l) == (l == Lang::En ? r.en : r.ko);
                note((std::string(r.id) + tag).c_str(), name);
            }
            note(("title" + tag).c_str(), P().manual_fold() && P().manual_fold()->text() == QString::fromStdWString(l == Lang::En ? L"Manual" : L"수동"));
        }
        set_language(was);
        P().retranslate();
        check("rows", why.empty(), why);
    }

    // ---- grey_rows: each brand's greys and line, N's rows and its profile switch
    why.clear();
    {
        struct Brand {
            size_t at;
            LensSource source;
            bool vignetting;
            const wchar_t *en, *ko;
            const char* name;
        };
        const Brand brands[] = {{ix, LensSource::Fujifilm, true, L"Profile: Built-in (Fujifilm)", L"프로필: 파일 내장(Fujifilm)", "xt5"},
                                {io, LensSource::Olympus, false, L"Profile: Built-in (Olympus)", L"프로필: 파일 내장(Olympus)", "olympus"},
                                {ip, LensSource::Panasonic, false, L"Profile: Built-in (Panasonic)", L"프로필: 파일 내장(Panasonic)", "panasonic"}};
        for (const Brand& b : brands) {
            open_at(b.at);
            wait_idle();
            const std::optional<LensInfo> li = info_now();
            const std::string n = b.name;
            note((n + "_info").c_str(), li && li->source == b.source && li->distortion && li->vignetting == b.vignetting && !li->ca && P().lens_info() == li);
            note((n + "_greys").c_str(), profile_greys_ok(li, w->settings().lens) && live("lens_distortion") && !live("lens_ca") && live("lens_vignetting") == b.vignetting);
            note((n + "_manual").c_str(), manual_live());
            note((n + "_line_en").c_str(), P().lens_note()->text() == QString::fromStdWString(b.en));
            const Lang was = language();
            set_language(Lang::Ko);
            P().retranslate();
            note((n + "_line_ko").c_str(), P().lens_note()->text() == QString::fromStdWString(b.ko));
            set_language(was);
            P().retranslate();
        }
        open_at(ib);
        wait_idle();
        note("n_info_none", !P().lens_info().has_value() && P().lens_note()->text() == QStringLiteral("No profile in this file"));
        bool profile_grey = true;
        for (const char* id : {"lens_profile", "lens_ca", "lens_distortion", "lens_vignetting"}) profile_grey = profile_grey && !live(id);
        note("n_profile_rows_grey", profile_grey);
        note("n_manual_live", manual_live());
        {   // the greyed switch takes no press: nothing changes, no step
            const size_t steps0 = H().steps();
            const RenderSettings before = w->settings();
            auto* sw = qobject_cast<QCheckBox*>(P().control_widget("lens_profile"));
            if (sw) sw->click();
            settle(300);
            note("n_switch_inert", sw && H().steps() == steps0 && w->settings() == before);
        }
        open_at(ia);
        wait_idle();
        note("a_again", w->photo() == PA.path && H().steps() == 0);
        check("grey_rows", why.empty(), why);
    }

    // ---- the gestures: S[k] is a's settings after step k (a's record is fresh: no step yet)
    std::vector<RenderSettings> S{w->settings()};
    std::vector<std::string> ids;
    // After a gesture: one step more with this id, S and ids follow, the window's settings are the newest S, the panel shows them
    const auto stepped = [&](const char* part, const std::string& id) {
        bool ok = H().steps() == S.size() && H().position() == H().steps() && H().step(S.size() - 1).control == id;
        if (H().steps() >= S.size()) {
            RenderSettings e = H().step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(id);
        }
        ok = ok && w->settings() == S.back() && P().shows(S.back());
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} id={}]", part, H().steps(), H().position(), S.size(),
                               H().steps() ? H().step(H().steps() - 1).control : "-");
        return note(part, ok);
    };
    // S and ids follow steps that were made without stepped()
    const auto sync = [&] {
        while (S.size() < H().steps() + 1) {
            RenderSettings e = H().step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: as in stepped()
            S.push_back(e);
            ids.push_back(H().step(S.size() - 2).control);
        }
    };
    // A slider thumb pressed where it is, moved in n steps to t and let go
    const auto drag_row = [&](SliderRow* r, double to_t, int n = 6) {
        const double t0 = slider_t(r->control(), r->value());
        const auto t = Clock::now();
        send(r, mouse(r, QEvent::MouseButtonPress, r->point_at(t0)));
        for (int i = 1; i <= n; ++i) {
            send(r, mouse(r, QEvent::MouseMove, r->point_at(t0 + (to_t - t0) * i / n)));
            settle(10);
        }
        const bool held = r->held() && P().dragging();
        send(r, mouse(r, QEvent::MouseButtonRelease, r->point_at(to_t)));
        release_after(t);
        return held;
    };
    const auto drag_to = [&](const char* id, double value) {   // a row dragged to a value: one step with its id
        SliderRow* row = P().slider(id);
        if (!row) return note(id, false);
        P().ensureWidgetVisible(row);
        const bool held = drag_row(row, slider_t(row->control(), value));
        return note((std::string(id) + "_held").c_str(), held) && stepped(id, id);
    };
    const auto label_now = [&](const std::string& id) { return step_label(id, S.back(), xy0, P().profiles()); };
    const auto name_of = [&](size_t k) { return w->history_list()->text(k + 1); };

    // ---- hue_clamp: Purple Hue Low dragged to 75 stops at 60 (= 70 - 10), one step
    why.clear();
    {
        SliderRow* lo = P().slider("defringe_purple_lo");
        if (!lo) {
            note("row", false);
        } else {
            P().ensureWidgetVisible(lo);
            const bool held = drag_row(lo, slider_t(lo->control(), 75));
            note("held", held);
            note("stops_at_60", w->settings().lens.defringe.purple_lo == 60 && w->settings().lens.defringe.purple_hi == 70 && lo->value() == 60);
            stepped("one_step", "defringe_purple_lo");
            note("name", name_of(S.size() - 2) == L"Defringe Purple Hue 60");
            // the clamped step undone once brings both ends back (30 and 70), and redone gives 60 and 70 again
            const LensCorrection before = S[S.size() - 2].lens;
            unfocus();
            const auto tz = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(tz);
            wait_idle();
            const Defringe& dz = w->settings().lens.defringe;
            note("undo_both_ends", dz.purple_lo == 30 && dz.purple_hi == 70 && w->settings().lens == before && H().position() + 1 == H().steps());
            const auto ty = Clock::now();
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(ty);
            wait_idle();
            const Defringe& dy = w->settings().lens.defringe;
            note("redo_clamped", dy.purple_lo == 60 && dy.purple_hi == 70 && w->settings() == S.back() && H().position() == H().steps());
        }
        check("hue_clamp", why.empty(), why);
    }

    // ---- steps: each of the nine rows one step with its name
    why.clear();
    {
        for (const ManualRow& r : kManual) {
            const size_t k = S.size() - 1;
            if (!drag_to(r.id, r.to)) continue;
            const double v = get_value(w->settings(), r.id, xy0);
            note((std::string(r.id) + "_moved").c_str(), v != find_control(r.id)->def);
            const std::wstring want = std::wstring(r.step_en) + L" " + value_text(*find_control(r.id), v);
            note((std::string(r.id) + "_name").c_str(), name_of(k) == want);
        }
        const LensCorrection& l = w->settings().lens;
        note("hue_gap_kept", l.defringe.purple_lo <= l.defringe.purple_hi - kDefringeHueGap && l.defringe.green_lo <= l.defringe.green_hi - kDefringeHueGap);
        set_language(Lang::Ko);
        note("name_ko", label_now("lens_manual_distortion") == std::wstring(L"수동 왜곡 ") + value_text(*find_control("lens_manual_distortion"), l.manual_distortion));
        set_language(Lang::En);
        check("steps", why.empty(), why);
    }

    // ---- defringe_step: Purple 10 one step and the canvas moves; Purple 0 gives the first canvas again
    why.clear();
    {
        RenderSettings g = w->settings();
        g.lens.defringe.purple = 0;
        set_release(g, "defringe_purple");
        sync();
        const uint64_t h0 = canvas_hash();
        g.lens.defringe.purple = 10;
        set_release(g, "defringe_purple");
        stepped("purple_10_step", "defringe_purple");
        const uint64_t h1 = canvas_hash();
        note("canvas_moves", h1 != h0);
        g.lens.defringe.purple = 0;
        set_release(g, "defringe_purple");
        stepped("purple_0_step", "defringe_purple");
        note("canvas_back", canvas_hash(h0) == h0);
        check("defringe_step", why.empty(), why);
    }

    // ---- profile_off_manual: Enable Profile Corrections off, Manual Distortion 30 changes the picture (not the profile off with Manual 0)
    why.clear();
    {
        RenderSettings g = w->settings();
        g.lens.profile = false;
        g.lens.manual_distortion = 0;
        std::vector<float> p0, p1;
        release_px(g, "lens_profile", p0);
        const uint64_t h0 = canvas_hash();
        g.lens.manual_distortion = 30;
        release_px(g, "lens_manual_distortion", p1);
        const uint64_t h1 = canvas_hash();
        note("canvas_changes", h1 != h0 && !p0.empty() && differing(p0, p1) > 0);
        note("finite", all_finite(p1));
        note("manual_live_off", manual_live() && !live("lens_distortion"));
        g.lens.profile = true;
        set_release(g, "lens_profile");
        sync();
        check("profile_off_manual", why.empty(), why);
    }

    // ---- restart: a window opened new on the record: the History and settings, the last Release's bytes, the file's version 18 with the new keys
    why.clear();
    {
        const RenderSettings final_settings = w->settings();
        const size_t final_pos = H().position();
        std::vector<RenderSettings> final_steps;
        std::vector<std::string> final_controls;
        std::vector<std::wstring> final_rows;
        for (size_t k = 0; k < H().steps(); ++k) {
            final_steps.push_back(H().step(k).settings);
            final_controls.push_back(H().step(k).control);
            final_rows.push_back(w->history_list()->text(k + 1));
        }
        const uint64_t end_canvas = canvas_hash();
        const std::optional<Full> end_full = [&]() -> std::optional<Full> {   // the last Release's bytes: the render of the final settings
            std::lock_guard lk(mu);
            for (size_t i = fulls.size(); i-- > 0;)
                if (fulls[i].kind == JobKind::Release) return fulls[i];
            return std::nullopt;
        }();
        const size_t steps_now = H().steps();
        w->edits()->flush();
        settle(300);
        close();
        const std::string a_text = file_bytes(a_file);
        note("a_version", a_text.find("\"version\":" + std::to_string(kRecordVersion)) != std::string::npos && kRecordVersion == 24);   // plan 29: records were version 22
        try {
            const nlohmann::json j = nlohmann::json::parse(a_text);
            note("a_json", j.value("version", 0) == kRecordVersion && j.at("start").at("lens").contains("manual_distortion") && j.at("start").at("lens").contains("defringe_purple_lo"));
            bool one_deep = false, hue_key = false;   // a Manual step holds only its own key, one level deep
            for (const nlohmann::json& st : j.at("steps")) {
                const std::string c = st.value("c", "");
                if (c == "lens_manual_distortion")
                    one_deep = st.at("d").at("lens").size() == 1 && st.at("d").at("lens").contains("manual_distortion");
                if (c == "defringe_purple_hi") hue_key = st.at("d").at("lens").size() == 1 && st.at("d").at("lens").contains("defringe_purple_hi");
            }
            note("a_step_one_deep", one_deep && hue_key);
        } catch (const std::exception&) {
            note("a_json", false);
        }
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*create=*/false);
        note("start", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load, end_full ? end_full->pixels : 0);
            wait_idle();
            bool same = H().steps() == steps_now && H().position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = H().step(k).settings == final_steps[k] && H().step(k).control == final_controls[k] && w->history_list()->text(k + 1) == final_rows[k];
            note("history", same);
            note("settings", w->settings() == final_settings && P().shows(final_settings));
            note("bytes", after_open && end_full && after_open->hash == end_full->hash && after_open->pixels == end_full->pixels);
            note("canvas", canvas_hash(end_canvas) == end_canvas);
            note("manual_rows_show", P().shows(final_settings) && manual_live());
        }
        check("restart", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    // ---- no_profile (Review Focus 3): N and a picture file: the Manual tab changes the canvas, the film thumbnail (both routes), the card, Compare's decode and the export
    why.clear();
    {
        const uint64_t builds_a = stats_of().lens_src_builds;
        open_at(ib);
        wait_idle();
        const raw::LinearImage& dec = w->decode()->image;
        note("b_open", w->photo() == PB.path && dec.lens == nullptr);
        // src_held: N's open made no lens_src_; the first Manual Drag makes it once; back at 0 it is let go at rest
        const RenderThread::InputStats st_open = stats_of();
        note("open_no_src", st_open.lens_src_px == 0 && st_open.lens_src_builds == builds_a);
        const RenderSettings n0 = w->settings();
        const uint64_t h_open = canvas_hash();
        RenderSettings g = n0;
        g.lens.manual_distortion = -40;
        g.lens.manual_vignetting = 50;
        {   // a Drag series at Manual Distortion, then the Release
            RenderSettings d = n0;
            const uint64_t builds0 = stats_of().lens_src_builds;
            const auto drags_now = [&] {
                return size_t(std::count_if(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.kind == JobKind::Drag && f.generation == w->generation(); }));
            };
            for (const double v : {-10.0, -20.0, -30.0, -40.0}) {
                d.lens.manual_distortion = v;
                const size_t drags = drags_now();
                change(d, "lens_manual_distortion", true);
                pump_until([&] { return drags_now() > drags; }, Clock::now() + std::chrono::seconds(20));
                settle(40);
            }
            const RenderThread::InputStats st = stats_of();
            note("drag_makes_src", st.lens_src_builds == builds0 + 1 && st.lens_src_px > 0 && st.lens_frames > st_open.lens_frames);
            set_release(d, "lens_manual_distortion");   // the Release of the series' last settings
            note("release_keeps_src", stats_of().lens_src_builds == builds0 + 1);
        }
        std::vector<float> p0, p1;
        release_px(g, "lens_manual_vignetting", p1);
        const uint64_t h1 = canvas_hash();
        // Manual back to 0: lens_src_ let go at rest, the first canvas again
        release_px(n0, "reset_settings", p0);
        wait_idle();
        note("src_let_go", stats_of().lens_src_px == 0);
        note("canvas_back", canvas_hash(h_open) == h_open);
        note("canvas_changes", h1 != h_open && !p0.empty() && !p1.empty() && differing(p0, p1) > 0 && all_finite(p1));

        // the routes, at g: the film thumbnail (the open photo's, and the reduced copy's), the key, the card, Compare's decode, the export
        const auto& films = P().profiles().films;
        const auto it = std::find_if(films.begin(), films.end(), [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
        if (it == films.end()) {
            note("film", false);
        } else {
            const RenderSettings s0 = film_pick(n0, *it, P().profiles());
            const RenderSettings s1 = film_pick(g, *it, P().profiles());
            note("key_moves", film_settings_text(s0) != film_settings_text(s1) && film_settings_text(s1).find("manual_distortion") != std::string::npos);
            thumbs.clear();
            const auto thumb = [&](const RenderSettings& st, uint64_t key, const std::shared_ptr<LoadedPhoto>& from) {
                Job j;
                j.kind = JobKind::Thumb;
                j.settings = st;
                j.thumb_key = key;
                if (!from) j.generation = w->generation();
                else j.photo = from, j.thumb_source_long_side = from->source_long_side;
                w->renderer()->post(std::move(j));
                pump_until([&] { return std::any_of(thumbs.begin(), thumbs.end(), [&](const ThumbImage& t) { return t.key == key; }); }, Clock::now() + std::chrono::seconds(60));
                for (const ThumbImage& t : thumbs)
                    if (t.key == key) return t;
                return ThumbImage{};
            };
            const ThumbImage open0 = thumb(s0, 0x7e57'5001, nullptr), open1 = thumb(s1, 0x7e57'5002, nullptr);
            note("thumb_open", !open0.failed && !open1.failed && open0.width > 0 && open0.bgra.size() == open1.bgra.size() && open0.bgra != open1.bgra);
            // the reduced copy: made through reduce_aces_warped as the film thumbnails' make_film is (Manual acts: a picture; 0: reduce_aces)
            auto red0 = std::make_shared<LoadedPhoto>(), red1 = std::make_shared<LoadedPhoto>();
            for (auto* red : {red0.get(), red1.get()}) {
                red->path = w->photo();
                red->source_long_side = std::max(dec.width, dec.height);
            }
            red0->image = reduce_aces(dec, reduced_long_side(dec.width, dec.height, Geometry{}, ThumbCache::long_side(dec.width, dec.height)));
            std::optional<WarpedImage> wi = reduce_aces_warped(dec, ThumbCache::long_side(dec.width, dec.height), s1.geometry, s1.lens, s1.transform);
            note("warped_reduced", wi.has_value() && wi->made.lens == s1.lens && !reduce_aces_warped(dec, ThumbCache::long_side(dec.width, dec.height), s0.geometry, s0.lens, s0.transform).has_value());
            if (wi) {
                red1->image = std::move(wi->image);
                red1->warped = wi->made;
                const ThumbImage r0 = thumb(s0, 0x7e57'5003, red0), r1 = thumb(s1, 0x7e57'5004, red1);
                note("thumb_reduced", !r0.failed && !r1.failed && r0.bgra.size() == r1.bgra.size() && r0.bgra != r1.bgra);
            }
            // cards: the input holds the lens of g now: a card at Manual 0 is made exactly from the photo
            go_to(g, "lens_manual_vignetting");
            const auto card = [&](const RenderSettings& st, uint64_t key) -> const CardImage* {
                Job j;
                j.kind = JobKind::Card;
                j.generation = w->generation();
                j.settings = st;
                j.card_w = 300, j.card_h = 200, j.card_key = key;
                w->renderer()->post(std::move(j));
                pump_until([&] { return std::any_of(cards.begin(), cards.end(), [&](const CardImage& c) { return c.key == key; }); }, Clock::now() + std::chrono::seconds(60));
                for (const CardImage& c : cards)
                    if (c.key == key) return &c;
                return nullptr;
            };
            const CardImage* c1 = card(s1, 0x7e57'6001);
            const CardImage* c0 = card(s0, 0x7e57'6002);
            note("cards", c0 && c1 && !c0->failed && !c1->failed && c0->width == 300 && c1->width == 300 && c0->bgra.size() == c1->bgra.size() && c0->bgra != c1->bgra);
            // the export: a JPEG under the data dir, the same size, another file
            const auto export_jpeg = [&](const RenderSettings& st, const wchar_t* name) -> std::string {
                exported.reset();
                fs::create_directories(out);
                const fs::path file = out / name;
                w->export_to(file, false, 95, st, true, ExportSpace::sRGB);
                pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
                std::string bytes = exported && exported->error.empty() ? file_bytes(file) : std::string();
                std::error_code rm;
                fs::remove(file, rm);
                return bytes;
            };
            const std::string e1 = export_jpeg(g, L"n_manual.jpg"), e0 = export_jpeg(n0, L"n_zero.jpg");
            const auto z1 = jpeg_size(e1), z0 = jpeg_size(e0);
            line += std::format(" export_n={}x{}/{}x{}", z1.first, z1.second, z0.first, z0.second);
            note("export", !e1.empty() && !e0.empty() && z1.first > 0 && z1 == z0 && e1 != e0);
            // Compare (the real path: pump_compare's decode, then the render thread): N at Manual and at 0 beside a's photo; N's picture is another
            {
                const auto compare_of_n = [&](const QImage& not_this) -> QImage {
                    const auto side_n = [&]() -> const CompareView::Side& { return w->compare_view()->side(w->compare_view()->side(0).key == photo_key(PB) ? 0 : 1); };
                    pump_until([&] {
                        const CompareView::Side& sd = side_n();
                        return sd.key == photo_key(PB) && !sd.picture.isNull() && sd.picture != not_this;
                    }, Clock::now() + std::chrono::seconds(120));
                    return side_n().key == photo_key(PB) ? side_n().picture : QImage();
                };
                click_cell_of(w->filmstrip(), ia, Qt::ControlModifier);
                w->set_mode(Mode::Compare);
                const QImage with_manual = compare_of_n(QImage());
                w->set_mode(Mode::Loupe);
                go_to(n0, "reset_settings");
                wait_idle();
                w->set_mode(Mode::Compare);
                const QImage at_zero = compare_of_n(with_manual);
                note("compare_right", !with_manual.isNull() && !at_zero.isNull() && with_manual.size() == at_zero.size() && with_manual != at_zero);
                w->set_mode(Mode::Loupe);
                go_to(g, "lens_manual_vignetting");
                wait_idle();
            }
        }
        go_to(n0, "reset_settings");
        if (!pic.empty()) {   // a picture file: no profile either, the canvas moves
            open_at(ic);
            wait_idle();
            const uint64_t hp0 = canvas_hash();
            RenderSettings gp = w->settings();
            gp.lens.manual_distortion = -40;
            std::vector<float> pp1;
            release_px(gp, "lens_manual_distortion", pp1);
            note("picture_moves", canvas_hash() != hp0 && all_finite(pp1) && !pp1.empty());
            RenderSettings zp = gp;
            zp.lens = LensCorrection{};
            go_to(zp, "reset_settings");
        } else {
            line += " picture=none";
        }
        check("no_profile", why.empty(), why);
    }

    // ---- identity_bits (Review Focus 1): a's Manual and Defringe changed and back to 0: the canvas bytes and the film thumbnail key of the untouched photo
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings z = w->settings();
        z.lens = LensCorrection{};
        go_to(z, "reset_settings");
        const uint64_t h0 = canvas_hash();
        const std::string key0 = film_settings_text(z);
        RenderSettings g = z;
        g.lens.manual_distortion = 30;
        g.lens.manual_vignetting = 40;
        g.lens.manual_midpoint = 20;
        g.lens.defringe.purple = 8;
        g.lens.defringe.green = 5;
        set_release(g, "lens_manual_distortion");
        note("moved", canvas_hash() != h0 && film_settings_text(g) != key0);
        g.lens.manual_distortion = 0;
        g.lens.manual_vignetting = 0;
        g.lens.defringe.purple = 0;
        g.lens.defringe.green = 0;
        g.lens.defringe.purple_lo = 25;   // idle fields: the amounts are 0
        g.lens.defringe.green_hi = 70;
        note("idle_fields_set", !(g.lens == LensCorrection{}));
        set_release(g, "lens_manual_midpoint");
        note("canvas_bytes", canvas_hash(h0) == h0);
        note("key_same", film_settings_text(g) == key0);
        go_to(z, "reset_settings");
        check("identity_bits", why.empty(), why);
    }

    // ---- paste (Review Focus 3): a's Lens group (Manual -20, Purple 8 at 25..75) copied, pasted onto N and onto a picture file: the values, a moved picture, one step back
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings g = w->settings();
        g.lens = LensCorrection{};
        g.lens.manual_distortion = -20;
        g.lens.defringe.purple = 8;
        g.lens.defringe.purple_lo = 25;
        g.lens.defringe.purple_hi = 75;
        set_release(g, "lens_manual_distortion");
        const LensCorrection lens_a = w->settings().lens;
        const CopyMask lens_bit = CopyMask(1) << unsigned(CopyGroup::Lens);
        w->show_copy_dialog = [&](CopyDialog& d) {
            if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Lens)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return d.mask() == lens_bit;
        };
        press(Qt::Key_C, Qt::ControlModifier);
        w->show_copy_dialog = {};
        note("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->mask == lens_bit);
        std::vector<size_t> targets{ib};
        if (!pic.empty()) targets.push_back(ic);
        for (const size_t t : targets) {
            open_at(t);
            wait_idle();
            const std::string tag = t == ib ? "n_" : "pic_";
            const RenderSettings before = w->settings();
            const uint64_t picture = canvas_hash();
            const size_t steps0 = H().steps();
            w->paste_settings();
            pump_until([&] { return w->settings().lens == lens_a; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            note((tag + "values").c_str(), H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings" && w->settings().lens == lens_a &&
                                               w->settings().lens.defringe.purple_lo == 25 && w->settings().lens.defringe.purple_hi == 75);
            note((tag + "rest_kept").c_str(), w->settings().exposure_ev == before.exposure_ev && w->settings().film == before.film);
            const uint64_t pasted = canvas_hash();
            note((tag + "picture_moves").c_str(), pasted != picture);
            unfocus();
            press(Qt::Key_Z, Qt::ControlModifier);
            pump_until([&] { return H().position() == steps0; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            note((tag + "undone").c_str(), w->settings() == before && H().position() == steps0 && canvas_hash(picture) == picture);
        }
        open_at(ia);
        wait_idle();
        RenderSettings zl = w->settings();
        zl.lens = LensCorrection{};
        go_to(zl, "reset_settings");
        check("paste", why.empty(), why);
    }

    // ---- memory (G1): a's open with Defringe off and on, the GPU's highest buffers
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings g = w->settings();
        g.lens = LensCorrection{};
        g.exposure_ev = 0.1;   // an edited photo in both windows (the film thumbnails run in both)
        set_release(g, "exposure_ev");
        w->edits()->flush();
        settle(300);
        close();
        double peak_off = 0, peak_on = 0;
        std::string again = start(/*create=*/false);
        note("restart_off", again.empty());
        if (again.empty()) {
            loaded();
            if (w->photo() != PA.path) open_at(ia);
            wait_idle();
            peak_off = w->renderer()->gpu_stats().device_peak_mib;
            g.lens.defringe.purple = 8;
            set_release(g, "defringe_purple");
            w->edits()->flush();
            settle(300);
            close();
            again = start(/*create=*/false);
            note("restart_on", again.empty());
            if (again.empty()) {
                loaded();
                if (w->photo() != PA.path) open_at(ia);
                wait_idle();
                peak_on = w->renderer()->gpu_stats().device_peak_mib;
                note("defringe_on", w->settings().lens.defringe.purple == 8);
                line += std::format(" device_peak_off_mib={:.2f} device_peak_on_mib={:.2f} device_peak_diff_mib={:.3f}", peak_off, peak_on, peak_on - peak_off);
                note("device_peak_same", peak_off > 0 && peak_on - peak_off <= 0.0);
            }
        }
        check("memory", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    // ---- a fresh record of a (and of b, from which a Lens group is copied): twelve mixed steps for undo_mix
    why.clear();
    {
        w->edits()->flush();
        settle(300);
        note("close_for_fresh", close());
        std::error_code ec;
        fs::remove(a_file, ec);
        fs::remove(b_file, ec);
        {
            std::lock_guard lk(mu);
            fulls.clear();
        }
        const std::string again = start(/*create=*/false);
        note("start_fresh", again.empty());
        if (again.empty()) {
            loaded();
            if (w->photo() != PA.path) open_at(ia);
            wait_idle();
            note("fresh_record", H().steps() == 0 && w->settings().lens == LensCorrection{});
        }
    }
    if (!w || !why.empty()) {
        check("fresh_start", false, why);
        print_line(line + " no fresh window: stopped", o.report);
        if (w) close();
        tidy();
        return 1;
    }
    std::optional<Full> end_full;
    const std::optional<Full> load0 = [&]() -> std::optional<Full> {
        next_full(0, JobKind::Load);
        std::lock_guard lk(mu);
        for (size_t i = fulls.size(); i-- > 0;)
            if (fulls[i].kind == JobKind::Load) return fulls[i];
        return std::nullopt;
    }();
    settle(300);
    S.assign(1, w->settings());
    ids.clear();
    why.clear();
    {
        // b's (default) Lens group copied: the twelfth step, a paste, brings it onto a
        const CopyMask lens_bit = CopyMask(1) << unsigned(CopyGroup::Lens);
        open_at(ib);
        wait_idle();
        w->show_copy_dialog = [&](CopyDialog& d) {
            if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Lens)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return d.mask() == lens_bit;
        };
        press(Qt::Key_C, Qt::ControlModifier);
        w->show_copy_dialog = {};
        note("copied", w->copied() && w->copied()->mask == lens_bit);
        open_at(ia);
        wait_idle();
        const auto go = [&](const char* id, auto edit) {   // one step: the settings with edit applied, reported as the panel does
            RenderSettings g = w->settings();
            edit(g);
            set_release(g, id);
            stepped(id, id);
        };
        go("lens_manual_distortion", [](RenderSettings& g) { g.lens.manual_distortion = 30; });
        go("lens_manual_vignetting", [](RenderSettings& g) { g.lens.manual_vignetting = 40; });   // before the Midpoint: the Midpoint step then moves pixels
        go("lens_manual_midpoint", [](RenderSettings& g) { g.lens.manual_midpoint = 30; });
        go("defringe_purple", [](RenderSettings& g) { g.lens.defringe.purple = 8; });
        go("defringe_purple_lo", [](RenderSettings& g) { g.lens.defringe.purple_lo = 20; });
        go("defringe_green", [](RenderSettings& g) { g.lens.defringe.green = 5; });
        go("lens_profile", [](RenderSettings& g) { g.lens.profile = false; });
        go("exposure_ev", [](RenderSettings& g) { g.exposure_ev = 0.4; });
        {   // the crop angle: the slider's press, move and let-go (it turns crop mode on while held)
            SliderRow* angle = P().slider("crop_angle");
            if (!angle) {
                note("angle", false);
            } else {
                const auto t = Clock::now();
                angle->on_value(4.0, true, false);
                settle(60);
                angle->on_value(4.0, false, false);
                settle(200);
                release_after(t);
                wait_idle();
                stepped("crop_angle", "crop_angle");
            }
        }
        go("lens_distortion", [](RenderSettings& g) { g.lens.distortion = 60; });
        {   // Upright Vertical: the chip, one step
            QList<Chip*> chips;
            for (QToolButton* b : P().control_widget("transform_upright")->findChildren<QToolButton*>()) chips.push_back(static_cast<Chip*>(b));
            if (chips.size() < 6) {
                note("upright_chip", false);
            } else {
                P().ensureWidgetVisible(chips[int(Upright::Vertical)]);
                const auto t = Clock::now();
                chips[int(Upright::Vertical)]->click();
                release_after(t);
                wait_idle();
                stepped("transform_upright", "transform_upright");
            }
        }
        {   // the paste: b's Lens group (the defaults) over a's mixed values
            const size_t steps0 = H().steps();
            w->paste_settings();
            pump_until([&] { return H().steps() == steps0 + 1; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            stepped("paste_settings", "paste_settings");
            note("paste_lens", w->settings().lens == LensCorrection{});
        }
        note("twelve", H().steps() == 12);
        check("mix_steps", why.empty(), why);
    }

    // ---- undo_mix (Review Focus 4): the twelve steps undone to the start and redone to the end, every position's settings and Release bytes, the same both ways
    why.clear();
    {
        const auto move_to = [&](Qt::Key k, size_t to, std::optional<Full>& bytes, std::string& pos_why) {
            unfocus();
            const size_t f0 = nfull();
            const auto t = Clock::now();
            press(k, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            const bool pos = H().position() == to, win = to < S.size() && w->settings() == S[to], pan = to < S.size() && P().settings() == S[to],
                       shown = to < S.size() && P().shows(S[to]), frame = f && to < S.size() && f->settings == S[to];
            const bool ok = pos && win && pan && shown && frame;
            if (!ok) pos_why += std::format("[at{}:pos={}/{} win={} panel={} shown={} frame={}]", to, H().position(), pos, win, pan, shown, frame);
            bytes = next_full(f0, JobKind::Release);
            return ok;
        };
        const size_t n = H().steps();
        std::map<size_t, uint64_t> down, up;
        std::string pos_why;
        std::optional<Full> f;
        for (size_t k = n; k-- > 0;) {
            const bool ok = move_to(Qt::Key_Z, k, f, pos_why);
            down[k] = f ? f->hash : 0;
            if (!note("undo", ok)) break;
        }
        for (size_t k = 1; k <= n && why.empty(); ++k) {
            const bool ok = move_to(Qt::Key_Y, k, f, pos_why);
            up[k] = f ? f->hash : 0;
            if (!note("redo", ok)) break;
            if (k == n) end_full = f;
        }
        bool same = why.empty();
        for (size_t k = 1; same && k < n; ++k) same = down[k] != 0 && down[k] == up[k];
        note("bytes_same", same);
        note("start_is_open", load0 && down[0] == load0->hash);
        note("end_known", end_full && end_full->hash != 0 && end_full->hash != down[0]);
        if (!pos_why.empty()) why += pos_why;
        line += std::format(" mix_steps={}", n);
        check("undo_mix", why.empty(), why);
    }

    // ---- restart_mix: the new window's render of the end is the end's Release bytes
    why.clear();
    {
        const RenderSettings final_settings = w->settings();
        w->edits()->flush();
        settle(300);
        close();
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*create=*/false);
        note("start", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load, end_full ? end_full->pixels : 0);
            wait_idle();
            note("settings", w->settings() == final_settings && H().steps() == 12 && H().position() == 12);
            note("bytes", after_open && end_full && after_open->hash == end_full->hash);
        }
        check("restart_mix", why.empty(), why);
    }

    // ---- old_record_v17 (Review Focus 4): a version 17 record (four lens keys, one profile-off step) opens as written, the same canvas as the same values in a
    // version 18 record, its file untouched; a Manual change writes version 18
    why.clear();
    {
        const auto record_text = [&](int version) {
            nlohmann::json j = record_json(PhotoRecord{PA, RenderSettings{}, {}, 0, false, uint64_t(version)});
            j["version"] = version;
            j["start"] = render_settings_json(RenderSettings{});
            j["start"].erase("invert");   // plan 29: a key of format 22, refused in 1..21
            nlohmann::json off = nlohmann::json::object({{"lens", nlohmann::json::object({{"profile", false}})}});
            if (version <= 17)
                for (const char* key : {"manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple", "defringe_purple_lo", "defringe_purple_hi",
                                        "defringe_green", "defringe_green_lo", "defringe_green_hi"})
                    j["start"]["lens"].erase(key);
            j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "lens_profile"}, {"n", false}, {"d", off}}});
            j["position"] = 1u;
            return j.dump();
        };
        const auto open_record = [&](const std::string& text) -> uint64_t {
            w->edits()->flush();
            settle(300);
            if (w) close();
            std::ofstream(a_file, std::ios::binary) << text;
            const std::string again = start(/*create=*/false);
            if (!again.empty()) return 0;
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            wait_idle();
            return canvas_hash();
        };
        const std::string v17 = record_text(17), v18 = record_text(18);
        note("v17_text", v17.find("manual_distortion") == std::string::npos && v17.find("\"profile\"") != std::string::npos);
        const uint64_t h17 = open_record(v17);
        note("v17_opens", h17 != 0 && w && !w->settings().lens.profile && w->settings().lens.manual_distortion == 0 && H().steps() == 1 && H().position() == 1 &&
                              H().step(0).control == "lens_profile");
        if (w) {
            w->edits()->flush();
            settle(300);
            note("v17_unchanged", file_bytes(a_file) == v17);
            RenderSettings g = w->settings();
            g.lens.manual_distortion = 30;
            set_release(g, "lens_manual_distortion");
            w->edits()->flush();
            settle(500);
            try {
                const nlohmann::json j = nlohmann::json::parse(file_bytes(a_file));
                note("rewritten_v18", j.value("version", 0) == kRecordVersion && j.at("steps").size() == 2 && j.at("steps")[1].at("d").at("lens").contains("manual_distortion"));
            } catch (const std::exception&) {
                note("rewritten_v18", false);
            }
            const uint64_t h18 = open_record(v18);
            note("v18_same_canvas", h18 != 0 && h18 == h17);
        }
        check("old_record_v17", why.empty(), why);
    }

    // ---- split_defringe (final review #1): the split's left side is the History start; a start with Purple 8 is not the same picture as one with Purple 0
    // (the input's lens drops Defringe, so the left side had it off whatever the start held); both records end at Purple 8
    why.clear();
    {
        const auto split_hash = [&](double start_purple) -> uint64_t {
            nlohmann::json j = record_json(PhotoRecord{PA, RenderSettings{}, {}, 0, false, uint64_t(18)});
            RenderSettings st;
            st.lens.defringe.purple = start_purple;
            j["version"] = 18;
            j["start"] = render_settings_json(st);
            j["start"].erase("invert");   // plan 29: a key of format 22, refused in 1..21
            const nlohmann::json d = nlohmann::json::object({{"lens", nlohmann::json::object({{"defringe_purple", 8}})}});
            j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "defringe_purple"}, {"n", false}, {"d", d}}});
            j["position"] = 1u;
            w->edits()->flush();
            settle(300);
            if (w) close();
            std::ofstream(a_file, std::ios::binary) << j.dump();
            if (!start(/*create=*/false).empty()) return 0;
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            wait_idle();
            note("ends_at_purple_8", w->settings().lens.defringe.purple == 8 && H().steps() == 1);
            unfocus();
            press(Qt::Key_Y);
            settle(200);
            wait_idle();
            note("split_on", w->view_marks().split);
            const uint64_t h = canvas_hash();
            press(Qt::Key_Y);
            settle(100);
            return h;
        };
        const uint64_t h_on = split_hash(8), h_off = split_hash(0);
        note("left_has_start_defringe", h_on != 0 && h_off != 0 && h_on != h_off);
        check("split_defringe", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    why.clear();
    note("close", w && close());
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before && errors == 0 && why.empty(), why);
    tidy();
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
