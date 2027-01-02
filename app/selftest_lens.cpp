#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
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
#include "app/card_strip.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/curve_edit.hpp"
#include "app/curve_editor.hpp"
#include "app/copy_dialog.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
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
#include "engine/lut_bake.hpp"
#include "engine/settings_json.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";                                   // a profile
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";           // none

uint64_t fnv(std::span<const float> px) {   // FNV-1a over the floats' bytes
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    return h;
}

struct Full {   // one full render the GPU thread read back (plan 20 task 5: the panel lines compare their bytes): its kind and a hash of its floats
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;
    size_t pixels = 0;
};

// The version 14 record a plan 19 app wrote for the default settings and one exposure step: "sharpen" but no "lens" (a key of format 15)
std::string v14_text(const PhotoRef& p) {
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 14});
    j["version"] = 14;
    j["start"] = render_settings_json(RenderSettings{});
    j["start"].erase("lens");
    j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
    j["start"].erase("invert");      // plan 29: a key of format 22, refused in 1..21
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct InputRec {   // one full input the GPU thread made: its size and hash
    int w = 0, h = 0;
    uint64_t hash = 0;
};

// the mean |difference| over the channels of the columns [x0, x1) of two canvases of the same size (levels of 255)
double mean_abs(const NavImage& a, const NavImage& b, int x0, int x1) {
    if (a.width != b.width || a.height != b.height || a.bgra.size() != b.bgra.size()) return 1e9;
    double sum = 0;
    size_t n = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = x0; x < x1; ++x) {
            const uint32_t p = a.bgra[size_t(y) * size_t(a.width) + size_t(x)], q = b.bgra[size_t(y) * size_t(b.width) + size_t(x)];
            for (int s = 0; s < 24; s += 8) sum += std::abs(int((p >> s) & 0xff) - int((q >> s) & 0xff));
            n += 3;
        }
    return n ? sum / double(n) : 1e9;
}

// the mean |difference| of two B,G,R,A pictures over the colour bytes (levels of 255)
double mean_abs_bytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 1e9;
    double sum = 0;
    for (size_t i = 0; i < a.size(); ++i)
        if (i % 4 != 3) sum += std::abs(int(a[i]) - int(b[i]));
    return sum / (double(a.size()) * 0.75);
}

}  // namespace

// --selftest-lens <CC0 folder> --data-dir <d> (plan 20 task 4: P20-R4, P20-R6, P20-R9, Review Focus 1, 5, 6): the app's input path on the real
// window, a catalog of two CC0 photos, a (Sony: a profile) and b (Nikon: none). The render lines of the plan's gui_lens (S(k) is a settings
// change made through settings_changed) and, from `rows` on, the panel's lines (plan 20 task 5, P20-R14) on a fresh record of a, with Qt events.
// - open_corrected: the full input of a opened with the lens on is apply_lens_geometry of the decode with no geometry, bit for bit; with the
//   profile off it is the decode's own floats (the path of before plan 20); on again, the first one;
// - release_exact: Distortion 100 -> 40 in four Drag frames (the lens approximation: the full input is not made again, the preview's is) and a
//   Release: the canvas is the one of the same settings in a window opened new on the record; one Ctrl+Z gives the first canvas again,
//   Ctrl+Y the 40's;
// - preview_back: Drag frames of the exposure before and after the lens Drag make no input (full or preview) and are the same size;
// - crop: a cropped photo at 5 degrees with the lens switched off and on: the crop values stay, the canvas has geometry_size; crop mode's input
//   (a turned frame) is the lens-corrected one;
// - pick: the white balance eyedropper on a grey patch reads the corrected picture's place (chromaticity within 1e-3 of the patch mean there);
// - thumbs: the film thumbnail of the edited photo made from its reduced copy has the lens on (near the open photo's own, far from the lens
//   off); the key of a lens that is off is the key of before plan 20;
// - before_split: with the lens switched off in a step, the left of the split (the preview pipeline on the start's settings) is the picture
//   of the right's frame;
// - no_profile: b has no lens_src_, and the switch changes neither its canvas nor its input;
// - memory: the GPU's highest buffers when a is opened new with the lens on and off are the same; lens_src_ is there for a and gone for b;
// - rows: the Lens Corrections section after Crop & Rotate, its four rows in order and its undo, the info line and the words in both languages, the
//   rows the profile lacks (Sony: chromatic aberration, vignetting) grey;
// - panel_no_profile: b's four rows grey, its line "No profile in this file", the canvas the same with the profile switch on and off;
// - steps: the two switches (a press) and the two sliders (press, drag, let-go) one History step each with their names, Up three times one step, a
//   double-click on the value box one step (the default); grey_when_off: the profile off greys the three under it, values kept;
// - mixed + undo_ends: ten steps (the four lens controls, exposure, crop angle, sharpening Amount, film) undone to the start and redone to the end, every
//   position's settings equal that step's and its Release bytes the same both ways, the start's bytes the open's, the end's the new window's;
// - restart: a new window on the same catalog: the History (names, position) and settings the same, the record's version kRecordVersion with "lens";
// - copy_paste: Ctrl+C's window has Lens Corrections unchecked; checked it carries `lens` onto b (the picture the same), one step back;
// - canvas_equals_export: the full render of Distortion 150 against a 16-bit sRGB TIFF at the photo's size, mean |file - screen| <= 0.5 code;
// - old_record: a's version 14 record (no "lens") opens as written with the lens on, its file untouched; one lens change writes version 16 (kRecordVersion);
// - --pictures <dir>: the window picture of the Lens Corrections section instead of the checks;
// - config: the user's files untouched.
// Exit 0 when every check passes, else 1.
int selftest_lens(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-lens: usage error: --selftest-lens <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), out = parent / (stem + L"-out");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-lens: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-lens: data-dir refused: " + why, o.report);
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
    std::string line = "selftest-lens:";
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

    std::mutex mu;                  // guards inputs and thumbs
    std::deque<InputRec> inputs;    // every full input made, in order
    std::vector<ThumbImage> thumbs;
    std::vector<CardImage> cards;
    std::optional<ExportDone> exported;
    std::vector<float> kept_px;   // the last Release's full render while keep_px is on (the export line)
    bool keep_px = false;
    std::deque<Full> fulls;       // every full render read back while hash_fulls is on (guarded by mu)
    bool hash_fulls = false;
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
        n->renderer()->set_on_full_input([&](int iw, int ih, std::span<const float> px) {
            const InputRec r{iw, ih, fnv(px)};
            std::lock_guard lk(mu);
            inputs.push_back(r);
        });
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            const bool hash = hash_fulls;
            const Full f{k, hash ? fnv(px) : 0, px.size() / 3};
            std::lock_guard lk(mu);
            if (keep_px && k == JobKind::Release) kept_px.assign(px.begin(), px.end());
            if (hash) fulls.push_back(f);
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
        w->renderer()->set_on_full_input({});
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
    // The canvas as shown, whole (the fit view through the monitor LUT)
    const auto capture = [&]() -> std::optional<NavImage> {
        wait_zoom_text_gone(*w);
        std::optional<NavImage> pic;
        w->capture_canvas([&](const NavImage& v) { pic = v; });
        pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return pic;
    };
    const auto canvas_hash = [&](std::optional<uint64_t> want = std::nullopt, int wait_s = 12) -> uint64_t {
        uint64_t last = 0;
        const auto stop = Clock::now() + std::chrono::seconds(wait_s);
        do {
            const std::optional<NavImage> pic = capture();
            last = 1469598103934665603ull;
            if (pic)
                for (const uint32_t px : pic->bgra)
                    for (int k = 0; k < 4; ++k) last = (last ^ ((px >> (8 * k)) & 0xff)) * 1099511628211ull;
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
    const auto drag_frames = [&](RenderSettings g, const char* control, const std::vector<double>& values, auto set_value) {
        for (const double v : values) {
            set_value(g, v);
            size_t drags = 0;
            for (const FrameTimes& f : seen) drags += f.kind == JobKind::Drag && f.generation == w->generation();
            change(g, control, true);
            pump_until(
                [&] {
                    size_t now = 0;
                    for (const FrameTimes& f : seen) now += f.kind == JobKind::Drag && f.generation == w->generation();
                    return now > drags;
                },
                Clock::now() + std::chrono::seconds(20));
            settle(40);
        }
    };
    const auto last_drag = [&]() -> std::optional<FrameTimes> {
        std::optional<FrameTimes> r;
        for (const FrameTimes& f : seen)
            if (f.kind == JobKind::Drag && f.generation == w->generation()) r = f;
        return r;
    };
    const auto last_input = [&]() -> std::optional<InputRec> {
        std::lock_guard lk(mu);
        return inputs.empty() ? std::nullopt : std::optional<InputRec>(inputs.back());
    };
    const auto input_count = [&] {
        std::lock_guard lk(mu);
        return inputs.size();
    };
    // the input made after the n-th one, waited for
    const auto input_after = [&](size_t n) -> std::optional<InputRec> {
        pump_until([&] { return input_count() > n; }, Clock::now() + std::chrono::seconds(60));
        settle(200);
        return input_count() > n ? last_input() : std::nullopt;
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-lens: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa, pb});
    loaded();
    if (w->source().photos.size() != 2) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    // the catalog sorts its photos by name: a and b where they are
    size_t ia = 0, ib = 1;
    for (size_t i = 0; i < 2; ++i) (w->source().photos[i].path.filename() == pa.filename() ? ia : ib) = i;
    const PhotoRef PA = w->source().photos[ia];
    open_at(ia);
    wait_idle();
    const RenderSettings base = w->settings();
    const std::optional<InputRec> a_first = last_input();   // the full input a's open made
    const auto stats_of = [&] { return w->renderer()->input_stats(); };
    const RenderThread::InputStats st_open = stats_of();

    // --pictures <dir>: the window picture, no checks: the Lens Corrections section with a few rows set so the sliders show values
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const QString file = QString::fromStdWString((o.pictures / (L"2026-12-09_lens_panel-" + widen(tag) + L".png")).wstring());
        const double dpr = w->devicePixelRatioF();
        RenderSettings g = w->settings();
        g.lens.distortion = 70;
        g.lens.vignetting = 130;
        change(g, "lens_distortion", false);
        P().ensureWidgetVisible(P().control_widget("lens_vignetting"));
        wait_idle();
        wait_zoom_text_gone(*w);
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
        const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool ok = got && window_image(*w, dpr, &*frame).save(file);
        print_line(std::string("selftest-lens: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // ---- open_corrected
    why.clear();
    {
        const raw::LinearImage& img = w->decode()->image;
        note("profile", img.lens != nullptr);
        const std::optional<LensMap> map = lens_map(img.lens, LensCorrection{}, img.width, img.height);
        note("map", map.has_value());
        const std::optional<InputRec>& first = a_first;
        if (map && first) {
            const std::vector<float> ref =
                raw::with_samples(img, [&](auto s) { return apply_lens_geometry(s, img.width, img.height, &*map, Geometry{}, Transform{}); });
            note("on_bits", first->w == img.width && first->h == img.height && first->hash == fnv(ref));
            const uint64_t aces = fnv(raw::aces_floats(img));
            RenderSettings g = base;
            g.lens.profile = false;
            size_t n = input_count();
            set_release(g, "lens_profile");
            const std::optional<InputRec> off = input_after(n);
            note("off_bits", off && off->hash == aces && off->hash != first->hash);
            n = input_count();
            set_release(base, "lens_profile");
            const std::optional<InputRec> on = input_after(n);
            note("on_again_bits", on && on->hash == first->hash);
            note("lens_src", st_open.lens_src_px > 0);
            {   // the stall a Drag meets when it arrives before the idle step made lens_src_ (reduce_aces at the cap, here the same call)
                const auto t0 = Clock::now();
                const raw::LinearImage r = reduce_aces(img, 3072);
                line += std::format(" lens_src_build_ms={:.0f} ({}x{})", ms_of(Clock::now() - t0), r.width, r.height);
            }
            line += std::format(" lens_src_px={}", st_open.lens_src_px);
        } else {
            note("input_made", false);
        }
        check("open_corrected", why.empty(), why);
    }

    // ---- release_exact + preview_back: Distortion 100 -> 40 in Drag frames, a Release; the exposure's Drag frames before and after
    why.clear();
    uint64_t h100 = 0, h40 = 0;
    {
        const auto set_distortion = [](RenderSettings& g, double v) { g.lens.distortion = v; };
        const auto set_exposure = [](RenderSettings& g, double v) { g.exposure_ev = v; };
        h100 = canvas_hash();
        const size_t steps_lens = w->history().steps();   // the lens switch's two steps above
        // the exposure's frames before (the let-go back at 0: no step of the picture; plan 25c P25c-R4: a hand-touched exposure makes an automatic
        // photo set by hand, one step at most, and none from then on)
        const bool was_automatic = w->history().current().auto_exposure;
        drag_frames(base, "exposure_ev", {0.2, 0.4, 0.6}, set_exposure);
        const std::optional<FrameTimes> pre = last_drag();
        set_release(base, "exposure_ev");
        note("exposure_no_step", w->history().steps() == steps_lens + (was_automatic ? 1 : 0));
        const size_t steps0 = w->history().steps();
        // the picture of a Drag frame with no lens change (the preview made from the full input) and of the exact render, at Distortion 100
        const std::optional<NavImage> img100 = capture();
        drag_frames(base, "exposure_ev", {0.001}, set_exposure);   // a Drag frame that is not a lens one (0.001 EV: 0.07 %)
        const std::optional<NavImage> img_drag100 = capture();
        const uint64_t exposure_drag_hash = canvas_hash();
        set_release(base, "exposure_ev");
        const RenderThread::InputStats s0 = stats_of();
        drag_frames(base, "lens_distortion", {85, 70, 55, 40}, set_distortion);
        const RenderThread::InputStats s1 = stats_of();
        note("approx_frames", s1.lens_frames >= s0.lens_frames + 3);
        note("full_kept", s1.full == s0.full);
        const std::optional<FrameTimes> mid = last_drag();
        note("drag_frame", mid && mid->settings.lens.distortion == 40 && mid->width > 0);
        {   // lens_drag_lite (plan 20 task 5b, P20-R9): a lens Drag frame's preview input has the long side (half of it until 2026-12-29) of the preview made from the
            // full input (the exposure Drag frame before it); the Release below stays exact (release_exact)
            const int lite = mid ? std::max(mid->width, mid->height) : 0, normal = pre ? std::max(pre->width, pre->height) : 0;
            const bool ok = lite > 0 && lite == normal;
            check("lens_drag_lite", ok, ok ? "" : std::format("{}_vs_{}", lite, normal));
        }
        const std::optional<NavImage> img_drag40 = capture();
        {   // the Drag frames' own time: configured + rendered (the lens approximation included), recorded not gated (task 5 measures L1-L3)
            std::vector<double> t_ms;
            for (const FrameTimes& f : seen)
                if (f.kind == JobKind::Drag && f.generation == w->generation() && f.settings.lens.distortion != 100) t_ms.push_back(ms_of(f.rendered - f.start));
            line += std::format(" lens_drag_frame_ms={:.1f}", median_of(t_ms));
        }
        // a Drag frame that is not a lens one right after the lens ones (no Release between): the preview's input is made again from the
        // full one, and the picture is the exposure Drag frame's of before the lens frames, bit for bit
        {
            const RenderThread::InputStats before = stats_of();
            drag_frames(base, "exposure_ev", {0.001}, set_exposure);
            note("restore_makes_preview", stats_of().preview == before.preview + 1 && stats_of().lens_frames == before.lens_frames);
            note("restore_bits", canvas_hash(exposure_drag_hash) == exposure_drag_hash);
            drag_frames(base, "lens_distortion", {40}, set_distortion);   // the series goes on
        }
        RenderSettings g40 = base;
        g40.lens.distortion = 40;
        const auto t = Clock::now();
        change(g40, "lens_distortion", false);
        release_after(t);
        wait_idle();
        const RenderThread::InputStats s2 = stats_of();
        note("release_makes_full", s2.full == s1.full + 1);
        h40 = canvas_hash();
        note("steps", w->history().steps() == steps0 + 1 && w->settings().lens.distortion == 40);
        {   // the approximation against the exact render. baseline b: the preview-sized Drag frame against the full render at the same lens (the
            // resampling alone); the approximate frame is within 4 x b of the exact one (cause: the same resampling plus the lens applied at the
            // preview's size), and it moved by about what the exact picture moved (the lens effect, measured between two Drag frames)
            const std::optional<NavImage> img40 = capture();
            if (img100 && img_drag100 && img_drag40 && img40) {
                const int cw = img40->width;
                const double b = mean_abs(*img_drag100, *img100, 0, cw), e40 = mean_abs(*img_drag40, *img40, 0, cw);
                const double d_exact = mean_abs(*img40, *img100, 0, cw), d_drag = mean_abs(*img_drag40, *img_drag100, 0, cw);
                line += std::format(" approx_baseline={:.3f} approx_vs_exact={:.3f} lens_effect_exact={:.3f} lens_effect_drag={:.3f}", b, e40, d_exact, d_drag);
                note("approx_close", e40 <= 4 * b + 0.05);
                note("approx_moved", d_drag > 0.3 * d_exact && d_drag < 3 * d_exact && d_exact > 0.2);
            } else {
                note("approx_pictures", false);
            }
        }
        // a View mid-series (zoom, pan, resize) must not make the full input again: Release has not come
        {
            const RenderThread::InputStats v0 = stats_of();
            RenderSettings keep = base;
            drag_frames(keep, "lens_distortion", {70}, set_distortion);
            w->zoom_to(200);
            settle(300);
            w->fit();
            settle(300);
            drag_frames(keep, "lens_distortion", {60}, set_distortion);
            note("view_keeps_input", stats_of().full == v0.full);
            RenderSettings back40 = base;
            back40.lens.distortion = 40;
            const auto tr = Clock::now();
            change(back40, "lens_distortion", false);   // the series ends at the settings the History holds: a step to 40 again (no new step)
            release_after(tr);
            wait_idle();
            h40 = canvas_hash();
        }
        const RenderThread::InputStats s2b = stats_of();   // after the View block (its Release made the preview's input again)
        // preview_back
        drag_frames(g40, "exposure_ev", {0.2, 0.4, 0.6}, set_exposure);
        const std::optional<FrameTimes> post = last_drag();
        set_release(g40, "exposure_ev");
        const RenderThread::InputStats s3 = stats_of();
        note("back_no_input", s3.full == s2b.full && s3.preview == s2b.preview);
        note("back_size", pre && post && pre->width == post->width && pre->height == post->height && pre->width > 0);
        note("back_canvas", canvas_hash(h40) == h40);
        check("preview_back", why.empty(), why);
        why.clear();
        // undo and redo
        unfocus();
        auto t2 = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        release_after(t2);
        wait_idle();
        note("undo_settings", w->history().position() == steps0 && w->settings().lens.distortion == 100);
        note("undo_canvas", canvas_hash(h100) == h100);
        t2 = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        release_after(t2);
        wait_idle();
        note("redo_canvas", canvas_hash(h40) == h40 && h40 != h100);
        // the record in a window opened new
        w->edits()->flush();
        settle(300);
        const bool closed = close();
        note("closed", closed);
        const std::string again = start(/*create=*/false);
        note("restart", again.empty());
        if (again.empty()) {
            loaded();
            if (w->photo() != PA.path) open_at(ia);
            wait_idle();
            note("new_window_canvas", canvas_hash(h40) == h40);
            note("new_window_settings", w->settings().lens.distortion == 40);
        }
        check("release_exact", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }
    open_at(ia);
    wait_idle();
    const bool a_open = w->photo() == PA.path;
    const raw::LinearImage& dec = w->decode()->image;   // a's decode: read while a is open (before the no_profile line opens b)

    // ---- crop: a cropped photo at 5 degrees (turned a quarter): the lens off and on keeps the crop, the canvas has geometry_size; crop mode's input is the corrected turned frame
    why.clear();
    note("a_open", a_open);
    {
        RenderSettings g = w->settings();
        g.lens = LensCorrection{};
        g.geometry.turn = 1;
        g.geometry.angle = 5;
        g.geometry.w = 0.7;
        g.geometry.h = 0.7;
        set_release(g, "crop");
        const Geometry geo = w->settings().geometry;
        note("crop_set", geo.angle == 5 && geo.turn == 1);
        const PxSize want = geometry_size(w->photo_size().width(), w->photo_size().height(), geo);
        const auto size_ok = [&] { return w->shown_size() == QSize(want.w, want.h); };
        note("size_on", size_ok());
        const std::optional<InputRec> in_on = last_input();
        note("input_size", in_on && in_on->w == want.w && in_on->h == want.h);
        RenderSettings off = w->settings();
        off.lens.profile = false;
        set_release(off, "lens_profile");
        note("keeps_crop_off", w->settings().geometry == geo && size_ok());
        RenderSettings on = w->settings();
        on.lens.profile = true;
        set_release(on, "lens_profile");
        note("keeps_crop_on", w->settings().geometry == geo && w->settings().lens.profile && size_ok());
        // crop mode: the screen's input is the turned frame, through the lens
        const std::optional<LensMap> map = lens_map(dec.lens, w->settings().lens, dec.width, dec.height);
        note("map", map.has_value());
        const size_t n = input_count();
        w->set_crop_mode(true);
        const std::optional<InputRec> view = input_after(n);
        wait_idle();
        if (map && view) {
            const Geometry vg = view_geometry(geo);
            const std::vector<float> ref = raw::with_samples(dec, [&](auto s) { return apply_lens_geometry(s, dec.width, dec.height, &*map, vg, Transform{}); });
            note("crop_mode_bits", view->hash == fnv(ref));
        } else {
            note("crop_mode_input", false);
        }
        w->set_crop_mode(false);
        wait_idle();
        check("crop", why.empty(), why);
        // back to the start's settings (one step)
        RenderSettings back = w->settings();
        back.geometry = Geometry{};
        set_release(back, "crop");
    }

    // ---- pick: the eyedropper on a grey patch reads the corrected picture's place
    why.clear();
    {
        const std::optional<LensMap> map = lens_map(dec.lens, w->settings().lens, dec.width, dec.height);
        const std::optional<Vec2> as_shot = w->adjustments().photo();
        if (!map || !as_shot) {
            note("map", false);
        } else {
            const std::vector<float> corrected =
                raw::with_samples(dec, [&](auto s) { return apply_lens_geometry(s, dec.width, dec.height, &*map, Geometry{}, Transform{}); });
            const int radius = pick_radius(std::max(dec.width, dec.height));
            // the flattest, least coloured place of the corrected picture (a 17 x 17 grid over its middle)
            Vec2 best{dec.width / 2.0, dec.height / 2.0};
            double score = 1e9;
            for (int j = 0; j < 17; ++j)
                for (int i = 0; i < 17; ++i) {
                    const Vec2 p{std::floor(dec.width * (0.05 + 0.9 * i / 16)) + 0.5, std::floor(dec.height * (0.05 + 0.9 * j / 16)) + 0.5};
                    const Vec3 m = patch_mean(corrected, dec.width, dec.height, p, radius), m3 = patch_mean(corrected, dec.width, dec.height, p, 3 * radius);
                    if (m[1] < 0.02 || m[1] > 0.6) continue;
                    const double d = std::max({std::abs(m[0] - m3[0]), std::abs(m[1] - m3[1]), std::abs(m[2] - m3[2])}) / m[1];
                    const double chroma = std::abs(m[0] / m[1] - 1) + std::abs(m[2] / m[1] - 1), s = (d < 0.02 ? 0 : d) + chroma;
                    if (s < score) score = s, best = p;
                }
            const QSize shown = w->shown_size(), cs = w->canvas()->device_size();
            const double dpr = w->canvas()->devicePixelRatioF();
            const int inset = int(std::lround(theme::kCanvasInset * dpr));
            const display::CanvasView c = display::fit_view(shown.width(), shown.height(), cs.width(), cs.height(), inset);
            const double fx = best[0] * shown.width() / dec.width, fy = best[1] * shown.height() / dec.height;
            const QPointF lp((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr);
            // the pixel of the picture the click lands on, and the corrected place it names
            const std::optional<PickPixel> px = pick_pixel(w->view(), std::floor(lp.x() * dpr), std::floor(lp.y() * dpr), shown.width(), shown.height(),
                                                           cs.width(), cs.height(), inset, shown.width(), shown.height());
            note("pixel", px.has_value());
            if (px) {
                const Vec2 p = upright_point(w->photo_size().width(), w->photo_size().height(), w->settings().geometry, Transform{}, px->x, px->y);
                const Vec2 pc{p[0] * dec.width / w->photo_size().width(), p[1] * dec.height / w->photo_size().height()};
                const Vec3 mean_c = patch_mean(corrected, dec.width, dec.height, pc, radius);
                const std::optional<CctDuv> tc = neutral_target(w->renderer()->baked(), *as_shot, mean_c);
                const Vec3 mean_raw = patch_mean_of(dec, pc, radius);   // the uncorrected decode at the same point: not what the pick reads
                const std::optional<CctDuv> tr = neutral_target(w->renderer()->baked(), *as_shot, mean_raw);
                note("target", tc.has_value());
                send_key(*w, Qt::Key_W);
                settle(60);
                for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent* e = mouse(w->canvas(), t, lp);
                    QCoreApplication::sendEvent(w->canvas(), e);
                    delete e;
                }
                settle(200);
                wait_idle();
                const RenderSettings after = w->settings();
                note("one_step", w->history().steps() >= 1 && after.wb_custom);
                if (tc) {
                    const Vec2 xa = cct_duv_to_xy(after.wb_temperature_k, after.wb_tint / kTintScale), xc = cct_duv_to_xy(tc->cct, tc->duv);
                    const double dxy = std::hypot(xa[0] - xc[0], xa[1] - xc[1]);
                    double dxy_raw = -1;
                    if (tr) {
                        const Vec2 xr = cct_duv_to_xy(tr->cct, tr->duv);
                        dxy_raw = std::hypot(xa[0] - xr[0], xa[1] - xr[1]);
                    }
                    line += std::format(" pick_dxy={:.2e} pick_dxy_unmapped={:.2e}", dxy, dxy_raw);
                    note("dxy", dxy <= 1e-3);
                note("dxy_vs_unmapped", tr && dxy_raw > 1e-4 && dxy < dxy_raw / 3);   // the point read through the lens, not the picture's own place
                }
                unfocus();
                press(Qt::Key_Z, Qt::ControlModifier);   // back to the start's white balance
                settle(300);
                wait_idle();
            }
        }
        check("pick", why.empty(), why);
    }

    // ---- thumbs: a film thumbnail from the reduced copy has the lens; a lens that is off keeps the key of before plan 20
    why.clear();
    {
        const auto& films = P().profiles().films;
        const auto it = std::find_if(films.begin(), films.end(), [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
        if (it == films.end()) {
            note("film", false);
        } else {
            // Distortion 200 (a step, undone below) so that the picture the lens moves is moved by about 2 x the profile: the thumbnail is small
            RenderSettings strong = w->settings();
            strong.lens.distortion = 200;
            set_release(strong, "lens_distortion");
            const RenderSettings s = film_pick(w->settings(), *it, P().profiles());
            RenderSettings off = s;
            off.lens.profile = false;
            auto reduced = std::make_shared<LoadedPhoto>();
            reduced->path = w->photo();
            reduced->source_long_side = std::max(dec.width, dec.height);
            reduced->image = reduce_aces(dec, reduced_long_side(dec.width, dec.height, Geometry{}, ThumbCache::long_side(dec.width, dec.height)));
            const auto post = [&](const RenderSettings& st, uint64_t key, bool from_open) {
                Job j;
                j.kind = JobKind::Thumb;
                j.settings = st;
                j.thumb_key = key;
                if (from_open) j.generation = w->generation();
                else j.photo = reduced, j.thumb_source_long_side = reduced->source_long_side;
                w->renderer()->post(std::move(j));
            };
            thumbs.clear();
            // one at a time: the schedule keeps a single waiting Thumb (a newer one replaces it)
            const auto post_wait = [&](const RenderSettings& st, uint64_t key, bool from_open) {
                post(st, key, from_open);
                pump_until([&] { return std::any_of(thumbs.begin(), thumbs.end(), [&](const ThumbImage& t) { return t.key == key; }); },
                           Clock::now() + std::chrono::seconds(60));
            };
            post_wait(s, 0x7e57'0001, true);
            post_wait(s, 0x7e57'0002, false);
            post_wait(off, 0x7e57'0003, false);
            const auto find = [&](uint64_t key) -> const ThumbImage* {
                for (const ThumbImage& t : thumbs)
                    if (t.key == key && !t.failed) return &t;
                return nullptr;
            };
            const ThumbImage *open = find(0x7e57'0001), *red_on = find(0x7e57'0002), *red_off = find(0x7e57'0003);
            if (open && red_on && red_off) {
                const bool same_size = open->width == red_on->width && open->height == red_on->height && open->width == red_off->width;
                note("size", same_size);
                if (same_size) {
                    // the reduced route with the lens is nearer the open photo's own thumbnail (made from the corrected full input) than the one
                    // without it; the two routes differ by their resampling (the baseline of both), so the margin is the lens's own effect
                    const double d_on = mean_abs_bytes(open->bgra, red_on->bgra), d_off = mean_abs_bytes(open->bgra, red_off->bgra),
                                 d_lens = mean_abs_bytes(red_on->bgra, red_off->bgra);
                    line += std::format(" thumb_diff_on={:.3f} thumb_diff_off={:.3f} thumb_lens_effect={:.3f}", d_on, d_off, d_lens);
                    note("lens_moves_thumb", d_lens > 0.05);
                    // the baseline of the two routes (resampling alone): the same pair of routes with the lens off; the lens-on pair is within 2 x it
                    // and nearer to each other than the lens-off reduced one is to the lens-on open one
                    note("near_open", d_on < 0.9 * d_off);
                }
            } else {
                note("answers", false);
            }
            // the key: a lens that is off is the text of before plan 20 (no "lens"), the lens on keeps it
            const std::string text_on = film_settings_text(s), text_off = film_settings_text(off);
            note("key_on_has_lens", text_on.find("\"lens\"") != std::string::npos);
            note("key_off_old", text_off.find("\"lens\"") == std::string::npos);
            unfocus();
            press(Qt::Key_Z, Qt::ControlModifier);   // the strong Distortion step undone
            settle(300);
            wait_idle();
        }
        check("thumbs", why.empty(), why);
    }

    // ---- export_card_lut: the export of a profile photo is the exact render, with the lens on and off; a card made while the full input holds
    // other lens amounts is made exactly (not failed); a LUT holds no lens
    why.clear();
    {
        const auto export_diff = [&](const RenderSettings& s, const char* name) -> double {   // the file against the full render of s (mean |code| of 255)
            {
                std::lock_guard lk(mu);
                keep_px = true;
                kept_px.clear();
            }
            set_release(s, "lens_distortion");
            std::vector<float> ref;
            {
                std::lock_guard lk(mu);
                keep_px = false;
                ref = std::move(kept_px);
                kept_px = {};
            }
            RenderSettings other = s;   // the screen shows another render then, so the export renders
            other.exposure_ev += 0.5;
            set_release(other, "exposure_ev");
            exported.reset();
            const fs::path file = parent / (stem + L"-lens-" + widen(name) + L".tif");
            w->export_to(file, true, 100, s, true, ExportSpace::sRGB);
            pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
            double mean = 1e9;
            if (exported && exported->error.empty()) {
                try {
                    unsigned fw = 0, fh = 0;
                    const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                    if (!ref.empty() && px.size() == ref.size()) {
                        double sum = 0;
                        for (size_t i = 0; i < px.size(); ++i) sum += std::abs(double(px[i]) / 65535.0 - (std::isfinite(ref[i]) ? std::clamp(double(ref[i]), 0.0, 1.0) : 0.0)) * 255.0;
                        mean = sum / double(px.size());
                    }
                } catch (const std::exception&) {
                }
            }
            std::error_code ec;
            fs::remove(file, ec);
            return mean;
        };
        RenderSettings g_on = w->settings();
        g_on.lens.profile = true;
        g_on.lens.distortion = 70;
        const double d_on = export_diff(g_on, "on");
        RenderSettings g_off = w->settings();
        g_off.lens.profile = false;
        const double d_off = export_diff(g_off, "off");
        line += std::format(" export_mean_abs_on={:.4f} export_mean_abs_off={:.4f}", d_on, d_off);
        note("export_on", d_on <= 0.5);
        note("export_off", d_off <= 0.5);
        // cards: the input holds the lens of g_off now; a card at the lens on is made from the reduced photo, not failed, and is another picture
        const auto& films = P().profiles().films;
        const auto it = std::find_if(films.begin(), films.end(), [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
        if (it == films.end()) {
            note("card_film", false);
        } else {
            const RenderSettings s_off = film_pick(w->settings(), *it, P().profiles());
            RenderSettings s_on = s_off;
            s_on.lens = LensCorrection{};
            s_on.lens.distortion = 200;
            const auto card = [&](const RenderSettings& st, uint64_t key) -> const CardImage* {
                Job j;
                j.kind = JobKind::Card;
                j.generation = w->generation();
                j.settings = st;
                j.card_w = 300, j.card_h = 200, j.card_key = key;
                w->renderer()->post(std::move(j));
                pump_until([&] { return std::any_of(cards.begin(), cards.end(), [&](const CardImage& c) { return c.key == key; }); },
                           Clock::now() + std::chrono::seconds(60));
                for (const CardImage& c : cards)
                    if (c.key == key) return &c;
                return nullptr;
            };
            const CardImage* same = card(s_off, 0x7e57'1001);   // the input's own lens (off)
            const CardImage* other = card(s_on, 0x7e57'1002);   // another: made exactly
            note("card_input_lens", same && !same->failed && same->width == 300);
            note("card_other_lens", other && !other->failed && other->width == 300);
            if (same && other && same->bgra.size() == other->bgra.size()) {
                size_t differ = 0;
                for (size_t i = 0; i < same->bgra.size(); ++i) differ += same->bgra[i] != other->bgra[i];
                note("card_lens_moves", differ > 0);
            }
        }
        // a LUT is the film and paper alone: the lens is not in it
        RenderSettings l_on = w->settings(), l_off = l_on;
        l_on.lens = LensCorrection{};
        l_off.lens.profile = false;
        note("lut_no_lens", lut_settings(l_on, LutSpec{}) == lut_settings(l_off, LutSpec{}) && lut_settings(l_on, LutSpec{}).lens == LensCorrection{});
        set_release(base, "reset_settings");   // the lines above left an exposure step and other lens amounts
        check("export_card_lut", why.empty(), why);
    }

    // ---- before_split: the lens switched off in a step, the split's left side is the right's picture (not the start's lens-on frame)
    why.clear();
    {
        const std::optional<NavImage> lens_on = capture();
        RenderSettings g = w->settings();
        g.lens.profile = false;
        set_release(g, "lens_profile");
        const std::optional<NavImage> flat = capture();   // the screen without the split, lens off
        send_key(*w, Qt::Key_Y);
        settle(200);
        wait_idle();
        const std::optional<NavImage> split = capture();
        if (lens_on && flat && split && split->width == flat->width && split->height == flat->height) {
            const int x1 = flat->width / 4;
            // the left of the split is the preview's size, so it differs from the full render a little (d_flat) whatever the frame; with the
            // lens-off frame it is nearer the screen without the split than the lens-on frame is
            const double d_flat = mean_abs(*split, *flat, 0, x1), d_lens = mean_abs(*split, *lens_on, 0, x1);
            line += std::format(" split_left_vs_right_frame={:.3f} split_left_vs_lens_on_frame={:.3f}", d_flat, d_lens);
            note("left_is_right_frame", d_flat < 0.75 * d_lens);
            note("split_on", w->view_marks().split);
        } else {
            note("pictures", false);
        }
        send_key(*w, Qt::Key_Y);
        settle(100);
        check("before_split", why.empty(), why);
    }

    // ---- no_profile: b has no lens_src_ and the switch changes nothing of it
    why.clear();
    {
        open_at(ib);
        wait_idle();
        note("b_open", w->photo() == w->source().photos[ib].path);
        note("no_lens_src", stats_of().lens_src_px == 0);
        const uint64_t h_on = canvas_hash();
        const RenderThread::InputStats s0 = stats_of();
        RenderSettings g = w->settings();
        g.lens.profile = false;
        set_release(g, "lens_profile");
        const RenderThread::InputStats s1 = stats_of();
        note("same_canvas", canvas_hash(h_on) == h_on);
        note("input_kept", s1.full == s0.full);
        check("no_profile", why.empty(), why);
    }

    // ---- memory: a's open with the lens on and off, the GPU's highest buffers; lens_src_ for a, none for b
    why.clear();
    {
        open_at(ia);
        wait_idle();
        // a's record: the defaults and one exposure step (an edited photo in both windows below, so the film thumbnails run in both), the
        // lens on; a window opened new on it, its highest GPU buffers; then the lens off and a window opened new on that
        RenderSettings g = base;
        g.exposure_ev = 0.1;
        change(g, "exposure_ev", false);
        wait_idle();
        w->edits()->flush();
        settle(300);
        close();
        double peak_on = 0, peak_off = 0;
        size_t src_px = 0;
        std::string again = start(/*create=*/false);
        note("restart_on", again.empty());
        if (again.empty()) {
            loaded();
            if (w->photo() != PA.path) open_at(ia);
            wait_idle();
            peak_on = w->renderer()->gpu_stats().device_peak_mib;
            src_px = stats_of().lens_src_px;
            note("lens_src_a", src_px > 0 && w->settings().lens.profile);
            g.lens.profile = false;
            set_release(g, "lens_profile");
            w->edits()->flush();
            settle(300);
            close();
            again = start(/*create=*/false);
            note("restart_off", again.empty());
            if (again.empty()) {
                loaded();
                if (w->photo() != PA.path) open_at(ia);
                wait_idle();
                peak_off = w->renderer()->gpu_stats().device_peak_mib;
                note("lens_off", !w->settings().lens.profile);
                line += std::format(" device_peak_on_mib={:.2f} device_peak_off_mib={:.2f} lens_src_px={}", peak_on, peak_off, src_px);
                // the film thumbnails of b (an edited photo in both windows) run beside it, so the two peaks may differ by their few buffers (0.02
                // MiB seen); a lens costing a picture-sized buffer is 400 MB
                note("device_peak_same", std::abs(peak_on - peak_off) <= 0.5 && peak_on > 0);
                note("lens_src_off", stats_of().lens_src_px == 0);   // the profile photo with the lens off holds no reduced copy
                open_at(ib);
                wait_idle();
                note("lens_src_gone", stats_of().lens_src_px == 0);
            }
        }
        check("memory", why.empty(), why);
    }

    // ---- final_review (plan 20 final review I2, I3, M2, M5): a is opened with the lens on and auto exposure on
    // - zero_*: Distortion released at 0 (the lens does not act) keeps lens_src_, and the next Drag from there builds nothing (I3);
    // - peek_*: `\` pressed and let go in the middle of a lens Drag series makes no input; the Release is exact (M5);
    // - idle_*: Vignetting and CA on a profile that has neither: no input made, the AE key the same (M2);
    // - cards_*: the film cards' metering of an auto exposure photo follows the lens key; the preview comes from the loader at the amounts the
    //   window accepts (I2); scene_*: the Scene Curve plot's dropped preview is asked again (I2)
    why.clear();
    {
        open_at(ia);
        wait_idle();
        note("final_a_open", w->photo() == PA.path);
        const auto set_distortion = [](RenderSettings& r, double v) { r.lens.distortion = v; };
        RenderSettings g = w->settings();
        g.lens = LensCorrection{};
        if (!g.has_film()) g.film = "kodak_portra_400";   // the held backslash compares with the film
        set_release(g, "lens_profile");
        note("final_has_film", w->settings().has_film());
        g.lens.distortion = 0;
        set_release(g, "lens_distortion");
        const RenderThread::InputStats z0 = stats_of();
        note("zero_keeps_src", z0.lens_src_px > 0);
        drag_frames(g, "lens_distortion", {25}, set_distortion);
        const RenderThread::InputStats z1 = stats_of();
        note("zero_drag_no_build", z1.lens_src_builds == z0.lens_src_builds && z1.lens_frames == z0.lens_frames + 1);
        // `\` mid series: the half-size input stays (no input made), let go too; the Release is exact (the full input made)
        drag_frames(g, "lens_distortion", {60}, set_distortion);
        const RenderThread::InputStats p1 = stats_of();
        {
            QKeyEvent down(QEvent::KeyPress, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(w->canvas(), &down);
            settle(400);
            note("peek_held", w->view().bypass);
            const RenderThread::InputStats p2 = stats_of();
            note("peek_keeps_input", p2.full == p1.full && p2.preview == p1.preview);
            QKeyEvent up(QEvent::KeyRelease, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(w->canvas(), &up);
            settle(400);
            const RenderThread::InputStats p3 = stats_of();
            note("peek_let_go_keeps_input", !w->view().bypass && p3.full == p1.full && p3.preview == p1.preview);
        }
        g.lens.distortion = 60;
        set_release(g, "lens_distortion");
        note("peek_release_exact", stats_of().full == p1.full + 1);
        // M2: a profile with no vignetting and no CA: those amounts move nothing
        const raw::LinearImage& img = w->decode()->image;
        RenderSettings gv = g;
        gv.lens.vignetting = 50;
        gv.lens.ca = false;
        note("idle_ae_key", ae_lens_key(img, gv.lens) == ae_lens_key(img, g.lens) && ae_lens_key(img, g.lens).profile);
        const RenderThread::InputStats v0 = stats_of();
        set_release(gv, "lens_vignetting");
        const RenderThread::InputStats v1 = stats_of();
        note("idle_no_input", v1.full == v0.full && v1.preview == v0.preview && v1.lens_src_builds == v0.lens_src_builds);
        // I2 cards: the metering of the film cards belongs to the lens key
        const auto key = [&](double d) {
            LensCorrection l = gv.lens;
            l.distortion = d;
            return ae_lens_key(img, l);
        };
        CardStrip* const film_row = P().film_cards();
        {   // plan 25c: this photo was touched by hand on the exposure above (P25c-R4); its ↺ makes it automatic again (P25c-R6), so the switch meters it as this part means
            RenderSettings automatic_again = gv;
            automatic_again.exposure_ev = 0;
            P().set_settings(automatic_again);
            w->settings_changed(automatic_again, Change{"exposure_ev", false, false, true});
            wait_idle();
        }
        w->set_auto_exposure(true);
        film_row->show();
        note("film_row_visible", film_row && film_row->isVisible());
        const auto cards_at = [&](double d) {
            return pump_until(
                [&] { return w->ae_cards_lens() == key(d) && w->ae_preview() && w->ae_preview()->lens == key(d) && w->cards_complete(); },
                Clock::now() + std::chrono::seconds(30));
        };
        note("cards_at_60", cards_at(60));
        const uint64_t previews0 = w->loader()->ae_previews();
        gv.lens.distortion = 35;
        set_release(gv, "lens_distortion");
        note("cards_follow_lens", cards_at(35));
        note("preview_from_loader", w->loader()->ae_previews() == previews0 + 1);
        // I2 Scene Curve plot: the film strip hidden, the plot engaged (a point in the scene curve); a lens change drops the preview, the plot
        // asks the loader again at the new amounts, and the film strip shown after it has its cards
        film_row->hide();
        CurveEditor* const scene_ed = P().curve_editor("scene_curve");
        P().ensureWidgetVisible(scene_ed);
        RenderSettings gs = gv;
        gs.scene_curve.rgb.points = {{0, 0}, {0.5, 0.55}, {1, 1}};
        set_release(gs, std::string(curve_control_id(true, CurveChannel::Rgb)).c_str());
        note("scene_visible", scene_ed && scene_ed->isVisible());
        note("scene_preview_35", pump_until([&] { return w->ae_preview() && w->ae_preview()->lens == key(35) && !scene_ed->backdrop().empty(); },
                                            Clock::now() + std::chrono::seconds(15)));
        gs.lens.distortion = 80;
        set_release(gs, "lens_distortion");
        note("scene_refetch", pump_until([&] { return w->ae_preview() && w->ae_preview()->lens == key(80); }, Clock::now() + std::chrono::seconds(15)));
        film_row->show();
        note("cards_after_scene", cards_at(80));
        w->set_auto_exposure(false);
        check("final_review", why.empty(), why);
    }

    // ==== the panel's lines (plan 20 task 5, P20-R14): a fresh record of a, the real window and Qt events. S[k] is a's settings after step k.
    why.clear();
    const fs::path a_file = w->edits()->dir() / (photo_key(PA) + ".json");
    const PhotoRef PB = w->source().photos[ib];
    const fs::path b_file = w->edits()->dir() / (photo_key(PB) + ".json");
    {
        w->edits()->flush();
        settle(300);
        note("close_for_fresh", close());
        std::error_code ec;
        fs::remove(a_file, ec);
        fs::remove(b_file, ec);
        hash_fulls = true;
        const std::string again = start(/*create=*/false);
        note("start_fresh", again.empty());
        if (again.empty()) {
            loaded();
            if (w->photo() != PA.path) open_at(ia);
            wait_idle();
            note("fresh_record", w->history().steps() == 0 && w->settings().lens == LensCorrection{});
        }
    }
    if (!w || !why.empty()) {
        check("panel_start", false, why);
        print_line(line + " no fresh window: stopped", o.report);
        if (w) close();
        tidy();
        return 1;
    }
    const auto H = [&]() -> const History& { return w->history(); };
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    const Vec2 xy0 = P().photo().value_or(Vec2{});
    const auto nfull = [&] {
        std::lock_guard lk(mu);
        return fulls.size();
    };
    // The first full render of kind k at index >= from, waited for
    const auto next_full = [&](size_t from, JobKind k) -> std::optional<Full> {
        const auto find = [&]() -> std::optional<Full> {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].kind == k) return fulls[i];
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(30));
        return find();
    };
    // a's open: the last Load there is (the window may have opened b first, the catalog's last photo)
    const std::optional<Full> load0 = [&]() -> std::optional<Full> {
        next_full(0, JobKind::Load);
        std::lock_guard lk(mu);
        for (size_t i = fulls.size(); i-- > 0;)
            if (fulls[i].kind == JobKind::Load) return fulls[i];
        return std::nullopt;
    }();
    settle(300);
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
    const auto target_t = [&](const SliderRow* r) {   // where a row's drag goes: another place on the track, inside it
        const double t0 = slider_t(r->control(), r->value());
        return t0 < 0.45 ? t0 + 0.4 : t0 > 0.55 ? t0 - 0.3 : t0 + 0.2;
    };
    const auto row_of = [&](std::string_view id) { return P().slider(id); };
    const auto step_row = [&](const char* id) {   // a row dragged to another place: one step with its id
        SliderRow* row = row_of(id);
        if (!row) return note(id, false);
        P().ensureWidgetVisible(row);
        drag_row(row, target_t(row));
        return stepped(id, id);
    };
    const auto switch_of = [&](std::string_view id) { return qobject_cast<QCheckBox*>(P().control_widget(id)); };
    const auto press_switch = [&](const char* id) {   // a press on a switch: one step with its id
        QCheckBox* sw = switch_of(id);
        if (!sw || !sw->isEnabled()) return note(id, false);
        P().ensureWidgetVisible(sw);
        const auto t = Clock::now();
        sw->click();
        release_after(t);
        return stepped(id, id);
    };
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
    // what the profile of a corrects, and the panel's greys from it: the profile row with a profile; the other three while it is on and has the component
    const std::optional<LensInfo> info = lens_info(w->decode()->image.lens.get());
    const auto greys_ok = [&](const std::optional<LensInfo>& li, const LensCorrection& lc) {
        const auto live = [&](const char* id) { return P().control_widget(id)->isEnabled(); };
        const bool on = li && lc.profile;
        return live("lens_profile") == li.has_value() && live("lens_ca") == (on && li->ca) && live("lens_distortion") == (on && li->distortion) &&
               live("lens_vignetting") == (on && li->vignetting);
    };
    const wchar_t* const kEn[] = {L"Enable Profile Corrections", L"Remove Chromatic Aberration", L"Distortion", L"Vignetting"};
    const wchar_t* const kKo[] = {L"프로필 보정 사용", L"색수차 제거", L"왜곡", L"비네팅"};
    const char* const kLens[] = {"lens_profile", "lens_ca", "lens_distortion", "lens_vignetting"};

    // ---- rows: the section after Crop & Rotate, the rows in order, its undo, the info line, the words in both languages, the greys
    why.clear();
    {
        const auto y_of = [&](std::string_view id) {
            QWidget* r = P().control_widget(id);
            return r ? r->mapTo(P().widget(), QPoint(0, 0)).y() : -1;
        };
        const char* const order[] = {"crop_angle", "lens_profile", "lens_ca", "lens_distortion", "lens_vignetting", "exposure_ev"};
        bool ordered = true;
        for (size_t i = 0; i + 1 < std::size(order); ++i) ordered = ordered && y_of(order[i]) >= 0 && y_of(order[i]) < y_of(order[i + 1]);
        note("lens_after_crop_before_exposure", ordered);
        note("lens_reset_button", qobject_cast<QToolButton*>(P().reset_widget("lens")) != nullptr);
        note("info_sony", info && info->source == LensSource::SonyEmbedded && info->distortion && P().lens_info() == info);
        note("greys", greys_ok(info, w->settings().lens));
        note("sony_unverified_grey", (kSonyCaVerified || !P().control_widget("lens_ca")->isEnabled()) &&
                                         (kSonyVignettingVerified || !P().control_widget("lens_vignetting")->isEnabled()));
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            const std::string tag = l == Lang::En ? "_en" : "_ko";
            for (size_t i = 0; i < 4; ++i) {
                const std::wstring want = l == Lang::En ? kEn[i] : kKo[i];
                QWidget* row = P().control_widget(kLens[i]);
                bool name = false;
                if (i < 2) {
                    auto* sw = qobject_cast<QCheckBox*>(row);
                    name = sw && sw->text() == QString::fromStdWString(want);
                } else {
                    auto* sl = static_cast<SliderRow*>(row);
                    name = !sl->name_layout().elided && tr(sl->control().label, l) == want;
                }
                note((std::string(kLens[i]) + tag).c_str(), name);
            }
            note(("title" + tag).c_str(), tr(Str::SecLens, l) == (l == Lang::En ? L"Lens Corrections" : L"렌즈 보정"));
            note(("info" + tag).c_str(), P().lens_note()->text() == (l == Lang::En ? QStringLiteral("Profile: Built-in (Sony)")
                                                                                   : QString::fromStdWString(L"프로필: 파일 내장(Sony)")));
        }
        set_language(was);
        P().retranslate();
        check("rows", why.empty(), why);
    }

    // ---- panel_no_profile (Review Focus 7): b's four rows grey, its line, the canvas the same with the profile switch on and off
    why.clear();
    {
        open_at(ib);
        wait_idle();
        note("b_open", w->photo() == PB.path);
        note("b_info_none", !P().lens_info().has_value() && P().lens_note()->text() == QStringLiteral("No profile in this file"));
        note("b_greys", greys_ok(std::nullopt, w->settings().lens));
        bool all_grey = true;
        for (const char* id : kLens) all_grey = all_grey && !P().control_widget(id)->isEnabled();
        note("b_four_grey", all_grey);
        const uint64_t h_on = canvas_hash();
        RenderSettings g = w->settings();
        g.lens.profile = false;
        set_release(g, "lens_profile");
        note("b_same_canvas_off", canvas_hash(h_on) == h_on);
        g.lens.profile = true;
        set_release(g, "lens_profile");
        note("b_same_canvas_on", canvas_hash(h_on) == h_on);
        {   // the other language's line
            const Lang was = language();
            set_language(Lang::Ko);
            P().retranslate();
            note("b_info_ko", P().lens_note()->text() == QString::fromStdWString(L"이 파일에는 프로필이 없음"));
            set_language(was);
            P().retranslate();
        }
        check("panel_no_profile", why.empty(), why);
        open_at(ia);
        wait_idle();
        why.clear();
        note("a_again", w->photo() == PA.path && H().steps() == 0);
    }

    // ---- steps + grey_when_off: the two switches pressed, the two sliders pressed, dragged and let go: one step each with its name; Up three times: one step;
    // a double-click on the value box: one step, the default. The Sony profile has no chromatic aberration or vignetting (unverified), so those rows are
    // grey: the panel is given a profile that has both for these lines (and for the mixed ones below), the photo's own afterwards
    {
        const LensInfo full{LensSource::SonyEmbedded, true, true, true};
        P().set_lens_info(full);
        note("full_rows_live", greys_ok(full, w->settings().lens));
        std::string bad;
        const auto name_of = [&](size_t k) { return w->history_list()->text(k + 1); };
        // the profile switch off: its name, the three under it grey with their values kept
        const RenderSettings before_off = w->settings();
        press_switch("lens_profile");
        note("profile_off_name", name_of(S.size() - 2) == L"Enable Profile Corrections Off");
        note("grey_when_off", greys_ok(full, w->settings().lens) && !P().control_widget("lens_distortion")->isEnabled() &&
                                  P().control_widget("lens_profile")->isEnabled() && w->settings().lens.distortion == before_off.lens.distortion &&
                                  w->settings().lens.vignetting == before_off.lens.vignetting && w->settings().lens.ca == before_off.lens.ca);
        press_switch("lens_profile");
        note("profile_on_name", name_of(S.size() - 2) == L"Enable Profile Corrections On");
        note("grey_back", greys_ok(full, w->settings().lens));
        press_switch("lens_ca");
        note("ca_off_name", name_of(S.size() - 2) == L"Remove Chromatic Aberration Off");
        for (const char* id : {"lens_distortion", "lens_vignetting"}) {
            SliderRow* row = row_of(id);
            if (!row) {
                bad += std::string(id) + "(no row) ";
                continue;
            }
            const bool dist = std::string_view(id) == "lens_distortion";
            P().ensureWidgetVisible(row);
            const bool held = drag_row(row, target_t(row));
            if (!held) bad += std::string(id) + "(not held) ";
            const double v = dist ? w->settings().lens.distortion : w->settings().lens.vignetting;
            const size_t k = S.size() - 1;
            const bool ok = stepped(id, id);
            const std::wstring want = std::wstring(dist ? L"Distortion" : L"Vignetting") + L" " + value_text(*find_control(id), v);
            if ((ok ? name_of(k) : std::wstring()) != want) bad += std::string(id) + "(name) ";
            set_language(Lang::Ko);
            const std::wstring want_ko = std::wstring(dist ? L"왜곡" : L"비네팅") + L" " + value_text(*find_control(id), v);
            if (step_label(id, S.back(), xy0, P().profiles()) != want_ko) bad += std::string(id) + "(ko) ";
            set_language(Lang::En);
            if (v == find_control(id)->def) bad += std::string(id) + "(no change) ";
        }
        note("two_sliders", bad.empty());
        if (!bad.empty()) why += "[" + bad + "]";
        // Up three times 100 ms apart: one step, three more
        SliderRow* dist = row_of("lens_distortion");
        const double d0 = w->settings().lens.distortion;
        dist->setFocus();
        auto t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(dist, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("nudges", "lens_distortion");
        note("nudged", w->settings().lens.distortion == d0 + 3);
        // a double-click on the value box (Vignetting is off its default): one step, back to 100
        SliderRow* vig = row_of("lens_vignetting");
        note("vignetting_off", w->settings().lens.vignetting != 100);
        const QPointF p = vig->value_rect().center();
        t = Clock::now();
        send(vig, mouse(vig, QEvent::MouseButtonPress, p));
        send(vig, mouse(vig, QEvent::MouseButtonRelease, p));
        send(vig, mouse(vig, QEvent::MouseButtonDblClick, p));
        send(vig, mouse(vig, QEvent::MouseButtonRelease, p));
        release_after(t);
        stepped("double_click", "lens_vignetting");
        note("default", w->settings().lens.vignetting == 100 && !vig->editor());
        check("steps", why.empty(), why);
    }

    // ---- reset: the section's undo is one step, the four keys back, no other key touched
    why.clear();
    {
        step_row("exposure_ev");   // another key off its default, to see the reset leave it
        auto* btn = qobject_cast<QToolButton*>(P().reset_widget("lens"));
        if (!btn || !btn->isEnabled()) {
            note("lens_reset", false);
        } else {
            const RenderSettings before = w->settings();
            note("lens_off_default", !(before.lens == LensCorrection{}) && before.exposure_ev != 0);
            const auto t = Clock::now();
            btn->click();
            release_after(t);
            const bool ok = stepped("lens_reset", "lens_reset");
            RenderSettings want = before;
            want.lens = LensCorrection{};
            note("reset_keys", ok && w->settings() == want && w->settings().exposure_ev == before.exposure_ev);
        }
        note("label", step_label("lens_reset", S.back(), xy0, P().profiles()) == L"Lens Corrections Reset");
        check("reset", why.empty(), why);
    }

    // ---- mixed: ten steps (the four lens controls among them) with an exposure, a sharpening Amount, a film and a crop angle step
    why.clear();
    {
        step_row("lens_distortion");
        step_row("exposure_ev");
        step_row("lens_vignetting");
        {   // a film change: the stock card's own change (film_pick), one step
            const auto it = std::find_if(P().profiles().films.begin(), P().profiles().films.end(),
                                         [&](const ProfileChoice& p) { return p.stock == "fujifilm_provia_100f"; });
            if (it == P().profiles().films.end()) {
                note("film", false);
            } else {
                const RenderSettings g = film_pick(w->settings(), *it, P().profiles());
                const auto t = Clock::now();
                P().set_settings(g);
                w->settings_changed(g, Change{"film", false, false});
                release_after(t);
                stepped("film", "film");
            }
        }
        press_switch("lens_profile");
        press_switch("lens_profile");
        press_switch("lens_ca");
        step_row("sharpen_amount");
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
        step_row("lens_distortion");
        bool four = ids.size() >= 10;   // all four lens controls are among the ten
        for (const char* id : kLens) four = four && std::find(ids.end() - std::min<size_t>(10, ids.size()), ids.end(), std::string(id)) != ids.end();
        note("ten_have_four", four);
        check("mixed", why.empty(), why);
    }

    // ---- undo_ends (Review Focus 4): Ctrl+Z to the start and Ctrl+Y to the end, each position's settings and Release bytes, the same both ways
    why.clear();
    std::optional<Full> end_full;
    {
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
        {
            std::lock_guard lk(mu);
            std::string kinds;
            for (const Full& fl : fulls) kinds += std::format("{}:{:08x} ", int(fl.kind), uint32_t(fl.hash));
            line += std::format(" load0={:08x} down0={:08x} fulls=[{}]", load0 ? uint32_t(load0->hash) : 0u, uint32_t(down[0]), kinds.substr(0, 400));
        }
        note("end_known", end_full && end_full->hash != 0 && end_full->hash != down[0]);
        if (!pos_why.empty()) why += pos_why;
        line += std::format(" steps={}", n);
        check("undo_ends", why.empty(), why);
    }

    // ---- restart: the window closed and a new one on the same catalog: the same History and settings, the new pipeline's render the same bytes; the record's version 15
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
        w->edits()->flush();
        settle(300);
        close();
        const std::string a_text = file_bytes(a_file);
        note("a_version", a_text.find("\"version\":" + std::to_string(kRecordVersion)) != std::string::npos && a_text.find("\"lens\"") != std::string::npos);
        try {
            const nlohmann::json j = nlohmann::json::parse(a_text);
            note("a_json", j.value("version", 0) == kRecordVersion && j.at("start").contains("lens") && j.at("steps").size() == final_steps.size());
            bool one_deep = false;   // a lens step holds only its own key, one level deep
            for (const nlohmann::json& st : j.at("steps"))
                if (st.value("c", "") == "lens_vignetting")
                    one_deep = st.at("d").contains("lens") && st.at("d").at("lens").size() == 1 && st.at("d").at("lens").contains("vignetting");
            note("a_step_one_deep", one_deep);
        } catch (const std::exception&) {
            note("a_json", false);
        }
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*create=*/false);
        note("start", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load);
            wait_idle();
            {   // the last Load: the window may have opened and rendered b first (a Mac does)
                std::lock_guard lk(mu);
                for (size_t i = fulls_at_close; i < fulls.size(); ++i)
                    if (fulls[i].kind == JobKind::Load) after_open = fulls[i];
            }
            bool same = H().steps() == final_steps.size() && H().position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = H().step(k).settings == final_steps[k] && H().step(k).control == final_controls[k] && w->history_list()->text(k + 1) == final_rows[k];
            note("history", same);
            note("settings", w->settings() == final_settings && P().shows(final_settings));
            note("bytes", after_open && end_full && after_open->hash == end_full->hash && after_open->pixels == end_full->pixels);
            note("canvas", canvas_hash(end_canvas) == end_canvas);
            note("greys_after_open", greys_ok(info, w->settings().lens) && P().lens_info() == info);
            unfocus();
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            RenderSettings back = final_steps[final_pos >= 2 ? final_pos - 2 : 0];
            back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
            note("undo_after", final_pos >= 2 && H().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(Clock::now());
            wait_idle();
        }
        check("restart", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }
    const auto set_settings = [&](const RenderSettings& g, const char* control) {
        const auto t = Clock::now();
        P().set_settings(g);
        w->settings_changed(g, Change{control, false, false});
        release_after(t);
        wait_idle();
    };

    // ---- copy_paste: Ctrl+C's window has Lens Corrections unchecked; checked it carries `lens` (the only box) to b: the values move, the picture stays; one step back
    why.clear();
    {
        open_at(ia);
        wait_idle();
        const RenderSettings a_now = w->settings();
        note("a_lens_moved", !(a_now.lens == LensCorrection{}) && w->photo() == PA.path);
        bool unchecked = false, window = false;
        const CopyMask lens_bit = CopyMask(1) << unsigned(CopyGroup::Lens);
        w->show_copy_dialog = [&](CopyDialog& d) {
            window = true;
            unchecked = !(d.mask() & lens_bit);
            if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Lens)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return d.mask() == lens_bit;
        };
        press(Qt::Key_C, Qt::ControlModifier);
        w->show_copy_dialog = {};
        note("window_unchecked", window && unchecked);
        note("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->mask == lens_bit);
        open_at(ib);
        wait_idle();
        const RenderSettings before = w->settings();
        const uint64_t picture = canvas_hash();
        const size_t steps0 = H().steps();
        w->paste_settings();
        pump_until([&] { return w->settings().lens == a_now.lens; }, Clock::now() + std::chrono::seconds(30));
        wait_idle();
        note("lens_moved", H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings" && w->settings().lens == a_now.lens &&
                               !(before.lens == a_now.lens));
        note("rest_kept", w->settings().exposure_ev == before.exposure_ev && w->settings().film == before.film && w->settings().sharpen == before.sharpen);
        note("picture_same", canvas_hash(picture) == picture);
        unfocus();
        press(Qt::Key_Z, Qt::ControlModifier);
        pump_until([&] { return H().position() == steps0; }, Clock::now() + std::chrono::seconds(30));
        wait_idle();
        note("undone", w->settings() == before && H().position() == steps0);
        check("copy_paste", why.empty(), why);
    }

    // ---- canvas_equals_export (Review Focus 6): the full render of Distortion 150 against a 16-bit sRGB TIFF at the photo's size
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings A = w->settings();
        A.lens = LensCorrection{true, true, 150, 100};
        {
            std::lock_guard lk(mu);
            keep_px = true;
            kept_px.clear();
        }
        set_settings(A, "lens_distortion");
        std::vector<float> ref;
        {
            std::lock_guard lk(mu);
            keep_px = false;
            ref = std::move(kept_px);
            kept_px = {};
        }
        RenderSettings other = A;   // the screen now shows another render than A's
        other.exposure_ev += 0.5;
        set_settings(other, "exposure_ev");
        exported.reset();
        fs::create_directories(out);
        const fs::path file = out / L"lens_a.tif";
        w->export_to(file, true, 100, A, false, ExportSpace::sRGB);
        const bool done = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        if (!done || !exported->error.empty() || !exported->rendered) {
            note("export", false);
        } else {
            try {
                unsigned fw = 0, fh = 0;
                const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                if (ref.empty() || px.size() != ref.size() || size_t(fw) * fh * 3 != px.size()) {   // the crop angle step shrinks the picture: the file is the render's size
                    note("size", false);
                    line += std::format(" export_px={} screen_px={} file={}x{}", px.size(), ref.size(), fw, fh);
                } else {
                    double sum = 0, worst = 0;
                    for (size_t i = 0; i < px.size(); ++i) {
                        const double r = std::isfinite(ref[i]) ? std::clamp(double(ref[i]), 0.0, 1.0) : 0.0;
                        const double d = std::abs(double(px[i]) / 65535.0 - r) * 255.0;
                        sum += d;
                        worst = std::max(worst, d);
                    }
                    const double mean = sum / double(px.size());
                    line += std::format(" export_mean_abs={:.4f} export_max_abs={:.2f}", mean, worst);
                    note("mean_abs", mean <= 0.5);
                }
            } catch (const std::exception& e) {
                note("read", false);
                line += std::string(" export_error=") + e.what();
            }
        }
        std::error_code rm;
        fs::remove(file, rm);
        check("canvas_equals_export", why.empty(), why);
    }

    // ---- old_record: a's version 14 record (no "lens") opens as written with the lens on, its file untouched; one lens change writes version 16 (kRecordVersion)
    why.clear();
    {
        w->edits()->flush();
        settle(300);
        note("close_for_old", close());
        const std::string a_text = v14_text(PA);
        note("v14_has_sharpen_not_lens", a_text.find("\"sharpen\"") != std::string::npos && a_text.find("\"lens\"") == std::string::npos);
        std::ofstream(a_file, std::ios::binary) << a_text;
        const std::string again = start(/*create=*/false);
        note("start_old", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            wait_idle();
            const RenderSettings& sa = w->settings();
            note("old_settings", sa.lens == LensCorrection{} && sa.exposure_ev == 0.3 && H().steps() == 1 && H().position() == 1 &&
                                     H().step(0).control == "exposure_ev" && P().shows(sa));
            // the canvas is the lens-on picture: the reduced copy of the lens drags is there (profile photo, lens acting) and the rows are live
            note("lens_on_picture", stats_of().lens_src_px > 0 && greys_ok(info, sa.lens));
            w->edits()->flush();
            settle(300);
            note("a_unchanged_open", file_bytes(a_file) == a_text);
            RenderSettings g = sa;
            g.lens.distortion = 60;
            set_settings(g, "lens_distortion");
            note("a_step", H().steps() == 2 && H().step(1).control == "lens_distortion" && w->settings().lens.distortion == 60);
            w->edits()->flush();
            settle(500);
            try {
                const nlohmann::json j = nlohmann::json::parse(file_bytes(a_file));
                note("a_version_15", j.value("version", 0) == kRecordVersion && j.at("start").contains("lens") && j.at("steps").size() == 2 &&
                                         j.at("steps")[1].at("d").contains("lens") && j.at("steps")[1].at("d").at("lens").contains("distortion"));
            } catch (const std::exception&) {
                note("a_version_15", false);
            }
        }
        check("old_record", why.empty(), why);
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
