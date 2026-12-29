#include <QAction>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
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
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"
#include "engine/settings_json.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kPhotoB = "Canon_EOS_6D_Mark_II_RAW_32.CR2";

// One full render the GPU thread read back: its kind and a hash of its floats (not the 400 MB); the pixels too when asked for.
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;   // FNV-1a over the floats' bytes
    size_t pixels = 0;
    std::vector<float> rgb;
};

Full summarise(JobKind kind, std::span<const float> px, bool keep) {
    Full f;
    f.kind = kind;
    f.pixels = px.size() / 3;
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    f.hash = h;
    if (keep) f.rgb.assign(px.begin(), px.end());
    return f;
}

// The fourteen rows: the History name (before the value) in both languages, in the panel's order of scene_numbers().
struct RowName {
    const char* id;
    const wchar_t* en;
    const wchar_t* ko;
};
constexpr RowName kRows[] = {
    {"scene_shadows_tint", L"Shadows Tint", L"섀도 틴트"},
    {"scene_red_hue", L"Red Primary Hue", L"빨강 원색 색상"},
    {"scene_red_saturation", L"Red Primary Saturation", L"빨강 원색 채도"},
    {"scene_green_hue", L"Green Primary Hue", L"초록 원색 색상"},
    {"scene_green_saturation", L"Green Primary Saturation", L"초록 원색 채도"},
    {"scene_blue_hue", L"Blue Primary Hue", L"파랑 원색 색상"},
    {"scene_blue_saturation", L"Blue Primary Saturation", L"파랑 원색 채도"},
    {"scene_dehaze", L"Dehaze", L"디헤이즈"},
    {"scene_nr_luminance", L"Luminance NR", L"광도 NR"},
    {"scene_nr_luminance_detail", L"Luminance NR Detail", L"광도 NR 세부"},
    {"scene_nr_luminance_contrast", L"Luminance NR Contrast", L"광도 NR 대비"},
    {"scene_nr_color", L"Color NR", L"색상 NR"},
    {"scene_nr_color_detail", L"Color NR Detail", L"색상 NR 세부"},
    {"scene_nr_color_smoothness", L"Color NR Smoothness", L"색상 NR 매끄러움"},
};

// The version 12 record a plan 17 app wrote for Portra 400 and one exposure step: no "scene" (a key of format 13)
std::string v12_text(const PhotoRef& p) {
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 12});
    j["version"] = 12;
    j["start"] = render_settings_json(RenderSettings{});
    j["start"].erase("scene");
    j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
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

}  // namespace

// --selftest-scene <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 18 task 5: P18-R9, R11, Review Focus 4, 5; the owner's "undo is the most
// important feature"): the scene adjustments' fourteen rows on the real window with Qt events, in a catalog of two CC0 photos, a (Sony) and b
// (Canon; its record is a hand-made version 12 one written before it is ever opened). S[k] is a's settings after step k.
// - rows: Calibration after White Balance, Dehaze between Clarity and Vibrance, the six Noise Reduction rows after Grain's Blur under their open
//   fold; the row names fit in both languages;
// - steps: the fourteen sliders moved one by one by a real press, drag and let-go: one step each, its History name and value as the P18-R11 table
//   (English here, Korean through step_label); Up three times: one step; a double-click on the value box: one step, the default;
// - resets: the Calibration, Basic (Dehaze with it) and Grain (Noise Reduction with it) ↺: one step each, their keys back and no other key touched;
// - mixed (undo_ends): nine scene steps with an exposure, a film, a Clarity and a crop angle step among them, then Ctrl+Z to the start and Ctrl+Y to
//   the end, every position's settings equal S[k] (window, panel, Release frame) and its full render the same bytes both ways; the start's bytes
//   are the open's, the end's the new window's Load render;
// - restart: the window closed and a new one on the same catalog: the History (names, position) and settings the same; the record file's "version" is
//   13 and has "scene";
// - old_record: b's version 12 record opens as written with SceneAdjust{}, its file untouched; one scene change writes version 13;
// - film_none: with film None the Calibration, Dehaze and Noise Reduction rows are on, the grain rows and the grain switch off; each of Luminance,
//   Red Hue and Dehaze changes the canvas; `\` on a film shows the film None picture;
// - copy_paste: Ctrl+Shift+C carries Calibration; pasted on b the calibration, dehaze and Noise Reduction move, the grain seed does not; Ctrl+Z;
// - wb_pick: with Red Hue +60 the eyedropper's patch renders grey; Shadows Tint +40 does not change the WB the pick solves (it skips Calibration);
// - identity_canvas: scene {} (also an idle Detail and the pre-plan-18 settings) is the same canvas bytes as before any adjustment was made;
// - config: the user's files untouched.
// --pictures <dir>: the window pictures instead of the checks. Exit 0 when every check passes, else 1.
int selftest_scene(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-scene: usage error: --selftest-scene <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-scene: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-scene: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(580);
    std::string line = "selftest-scene:";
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

    std::mutex mu;                 // guards fulls (the GPU thread writes it)
    std::deque<Full> fulls;        // every full render read back, in order
    bool keep_pixels = false;      // wb_pick: the pixels of the next full renders are kept
    std::vector<FrameTimes> seen;  // declared before the windows: their hooks write it
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // carry on, the Portra start: the rows and the film step need a film (film None opens the app now)
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px, keep_pixels && k == JobKind::Release);
            std::lock_guard lk(mu);
            fulls.push_back(std::move(f));
        };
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
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(20));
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
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    const auto open_at = [&](size_t i) {
        click_cell_of(w->filmstrip(), i);
        return loaded();
    };
    // The canvas as shown (fit view, through the monitor LUT), as a hash; waits until it is `want` when given
    const auto canvas_hash = [&](std::optional<uint64_t> want = std::nullopt, int wait_s = 12) -> uint64_t {
        wait_zoom_text_gone(*w);
        uint64_t last = 0;
        const auto stop = Clock::now() + std::chrono::seconds(wait_s);
        do {
            std::optional<NavImage> pic;
            w->capture_canvas([&](const NavImage& v) { pic = v; });
            pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
            last = 1469598103934665603ull;
            if (pic)
                for (const uint32_t px : pic->bgra)
                    for (int k = 0; k < 4; ++k) last = (last ^ ((px >> (8 * k)) & 0xff)) * 1099511628211ull;
            if (!want || last == *want) break;
            settle(250);
        } while (Clock::now() < stop);
        return last;
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-scene: " + up, o.report);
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
    const PhotoRef PA = w->source().photos[0], PB = w->source().photos[1];
    const fs::path b_file = w->edits()->dir() / (photo_key(PB) + ".json");
    const std::string b_text = v12_text(PB);   // the old record, written before b is ever opened
    {
        std::error_code ec;
        fs::create_directories(w->edits()->dir(), ec);
        std::ofstream(b_file, std::ios::binary) << b_text;
    }
    open_at(0);
    wait_idle();
    // the window is replaced by a restart: the panel and the History are read through it each time
    const auto P = [&]() -> Panel& { return w->adjustments(); };
    const auto H = [&]() -> const History& { return w->history(); };
    const Vec2 xy0 = P().photo().value_or(Vec2{});

    // --pictures <dir>: the window pictures, no checks: the Calibration section, and Grain with its Noise Reduction (a few rows set so the sliders show values)
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-12-08_window_scene-" + widen(std::string(what) + "-" + tag) + L"_plan18-task5.png")).wstring());
        };
        const double dpr = w->devicePixelRatioF();
        const auto picture = [&](const char* what, const char* row) {
            P().ensureWidgetVisible(P().control_widget(row));
            wait_idle();
            wait_zoom_text_gone(*w);
            std::optional<NavImage> frame;
            w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
            const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return got && window_image(*w, dpr, &*frame).save(name(what));
        };
        RenderSettings g = w->settings();
        g.scene.red_hue = 30;
        g.scene.shadows_tint = 20;
        g.scene.dehaze = 40;
        g.scene.nr_luminance = 40;
        g.scene.nr_color = 25;
        P().set_settings(g);
        w->settings_changed(g, Change{"scene_red_hue", false, false});
        bool ok = picture("calibration", "scene_blue_saturation");
        ok = picture("noise-reduction", "scene_nr_color_smoothness") && ok;
        print_line(std::string("selftest-scene: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    const std::optional<Full> load0 = next_full(0, JobKind::Load);
    settle(300);
    std::vector<RenderSettings> S{w->settings()};   // S[k]: a's settings after step k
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
    // where a row's drag goes: another place on the track, inside it
    const auto target_t = [&](const SliderRow* r) {
        const double t0 = slider_t(r->control(), r->value());
        return t0 < 0.45 ? t0 + 0.4 : t0 > 0.55 ? t0 - 0.3 : t0 + 0.2;
    };
    const auto row_of = [&](std::string_view id) { return P().slider(id); };
    const auto move_to = [&](Qt::Key key, size_t to, std::optional<Full>& bytes, std::string& pos_why) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(key, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        const bool pos = H().position() == to, win = to < S.size() && w->settings() == S[to], pan = to < S.size() && P().settings() == S[to],
                   shown = to < S.size() && P().shows(S[to]), frame = f && to < S.size() && f->settings == S[to];
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why += std::format("[at{}:pos={}/{} win={} panel={} shown={} frame={}]", to, H().position(), pos, win, pan, shown, frame);
        bytes = next_full(f0, JobKind::Release);
        return ok;
    };

    // ---- rows: the places on the panel, the open fold, the words in both languages
    why.clear();
    {
        const auto y_of = [&](std::string_view id) {
            QWidget* r = P().control_widget(id);
            return r ? r->mapTo(P().widget(), QPoint(0, 0)).y() : -1;
        };
        const char* const cal[] = {"wb_tint", "scene_shadows_tint", "scene_red_hue", "scene_red_saturation", "scene_green_hue",
                                   "scene_green_saturation", "scene_blue_hue", "scene_blue_saturation", "scene_curve"};
        bool ordered = true;
        for (size_t i = 0; i + 1 < std::size(cal); ++i) ordered = ordered && y_of(cal[i]) >= 0 && y_of(cal[i]) < y_of(cal[i + 1]);
        note("calibration_after_wb", ordered);
        note("dehaze_between", y_of("edit_clarity") >= 0 && y_of("edit_clarity") < y_of("scene_dehaze") && y_of("scene_dehaze") < y_of("edit_vibrance"));
        const char* const nr[] = {"grain_blur", "scene_nr_luminance", "scene_nr_luminance_detail", "scene_nr_luminance_contrast",
                                  "scene_nr_color", "scene_nr_color_detail", "scene_nr_color_smoothness"};
        bool nr_ordered = true;
        for (size_t i = 0; i + 1 < std::size(nr); ++i) nr_ordered = nr_ordered && y_of(nr[i]) >= 0 && y_of(nr[i]) < y_of(nr[i + 1]);
        note("nr_after_blur", nr_ordered);
        SectionHeader* fold = nullptr;
        for (QToolButton* t : P().widget()->findChildren<QToolButton*>())
            if (auto* h = dynamic_cast<SectionHeader*>(t); h && h->title() == Str::NoiseReduction) fold = h;
        note("nr_fold_open", fold && fold->open() && !fold->isHidden() && fold->mapTo(P().widget(), QPoint(0, 0)).y() > y_of("grain_blur") &&
                                 fold->mapTo(P().widget(), QPoint(0, 0)).y() < y_of("scene_nr_luminance"));
        note("calibration_reset_button", qobject_cast<QToolButton*>(P().reset_widget("calibration")) != nullptr);
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            for (const RowName& r : kRows) {
                SliderRow* row = row_of(r.id);
                note(std::string(r.id).append(l == Lang::En ? "_en" : "_ko").c_str(),
                     row && !row->name_layout().elided && !tr(row->control().label, l).empty());
            }
            note(l == Lang::En ? "fold_en" : "fold_ko", fold && fold->title() == Str::NoiseReduction && !tr(Str::NoiseReduction, l).empty() &&
                                                            tr(Str::SecCalibration, l) == (l == Lang::En ? L"Calibration" : L"카메라 보정"));
        }
        set_language(was);
        P().retranslate();
        check("rows", why.empty(), why);
    }

    // ---- steps: each slider pressed, dragged and let go is one step with its name; keys merge; the value box's double-click is one step
    why.clear();
    {
        std::string bad;
        for (const RowName& r : kRows) {
            SliderRow* row = row_of(r.id);
            if (!row) {
                bad += std::string(r.id) + "(no row) ";
                continue;
            }
            P().ensureWidgetVisible(row);
            const bool held = drag_row(row, target_t(row));
            if (!held) bad += std::string(r.id) + "(not held) ";
            const double v = *scene_number(w->settings().scene, std::string_view(r.id).substr(6));
            const size_t k = S.size() - 1;
            const bool ok = stepped(r.id, r.id);
            const std::wstring want = std::wstring(r.en) + L" " + value_text(*find_control(r.id), v);
            const std::wstring got = ok ? w->history_list()->text(k + 1) : std::wstring();
            if (got != want) bad += std::string(r.id) + "(name) ";
            const std::wstring want_ko = std::wstring(r.ko) + L" " + value_text(*find_control(r.id), v);
            set_language(Lang::Ko);
            if (step_label(r.id, S.back(), xy0, P().profiles()) != want_ko) bad += std::string(r.id) + "(ko) ";
            set_language(Lang::En);
            if (v == find_control(r.id)->def) bad += std::string(r.id) + "(no change) ";
        }
        note("fourteen", bad.empty());
        if (!bad.empty()) why += "[" + bad + "]";
        // Up three times 100 ms apart: one step, three more
        SliderRow* dehaze = row_of("scene_dehaze");
        const double d0 = w->settings().scene.dehaze;
        dehaze->setFocus();
        auto t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(dehaze, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("nudges", "scene_dehaze");
        note("nudged", w->settings().scene.dehaze == d0 + 3);
        // a double-click on the value box (Red Hue is off its default): one step, back to 0
        SliderRow* red = row_of("scene_red_hue");
        note("red_off", w->settings().scene.red_hue != 0);
        const QPointF p = red->value_rect().center();
        t = Clock::now();
        send(red, mouse(red, QEvent::MouseButtonPress, p));
        send(red, mouse(red, QEvent::MouseButtonRelease, p));
        send(red, mouse(red, QEvent::MouseButtonDblClick, p));
        send(red, mouse(red, QEvent::MouseButtonRelease, p));
        release_after(t);
        stepped("double_click", "scene_red_hue");
        note("default", w->settings().scene.red_hue == 0 && !red->editor());
        check("steps", why.empty(), why);
    }

    // ---- resets: Calibration, Basic and Grain ↺, one step each, their keys back, nothing else touched
    why.clear();
    {
        const auto reset_case = [&](const char* group, const char* control, const char* only) {
            auto* btn = qobject_cast<QToolButton*>(P().reset_widget(group));
            if (!btn || !btn->isEnabled()) return note(group, false);
            const RenderSettings before = w->settings();
            const auto t = Clock::now();
            btn->click();
            release_after(t);
            const bool ok = stepped(control, control);
            RenderSettings want = before;
            reset_section(want, group);
            bool others = true;   // the scene keys that are not this group's stay as they were
            for (const SceneNumber& n : scene_numbers()) {
                const bool mine = std::string_view(group) == "calibration" ? !n.key.starts_with("nr_") && n.key != "dehaze"
                                  : std::string_view(group) == "basic"     ? n.key == "dehaze"
                                                                           : n.key.starts_with("nr_");
                const double now = *scene_number(w->settings().scene, n.key);
                others = others && (mine ? now == n.def : now == *scene_number(before.scene, n.key));
            }
            (void)only;
            return note((std::string(group) + "_keys").c_str(), ok && others && w->settings() == want && w->settings().grain_seed == before.grain_seed);
        };
        reset_case("calibration", "calibration_reset", "");
        reset_case("basic", "basic_reset", "");
        reset_case("grain", "grain_reset", "");
        note("scene_identity", w->settings().scene == SceneAdjust{});
        note("labels", step_label("calibration_reset", S.back(), xy0, P().profiles()) == L"Calibration Reset" &&
                           step_label("basic_reset", S.back(), xy0, P().profiles()) == L"Basic Reset" &&
                           step_label("grain_reset", S.back(), xy0, P().profiles()) == L"Grain Reset");
        check("resets", why.empty(), why);
    }

    // ---- mixed: nine scene steps with an exposure, a film, a Clarity and a crop angle step among them (the undo_ends timeline's last thirteen)
    why.clear();
    {
        const auto scene_step = [&](const char* id) {
            SliderRow* row = row_of(id);
            if (!row) return note(id, false);
            P().ensureWidgetVisible(row);
            drag_row(row, target_t(row));
            return stepped(id, id);
        };
        scene_step("scene_red_hue");
        scene_step("scene_shadows_tint");
        const auto plain_step = [&](const char* id) {
            SliderRow* row = row_of(id);
            if (!row) return note(id, false);
            P().ensureWidgetVisible(row);
            drag_row(row, target_t(row));
            return stepped(id, id);
        };
        plain_step("exposure_ev");
        scene_step("scene_dehaze");
        scene_step("scene_nr_luminance");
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
        scene_step("scene_nr_color");
        plain_step("edit_clarity");
        scene_step("scene_nr_luminance_contrast");
        scene_step("scene_green_saturation");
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
        scene_step("scene_blue_hue");
        scene_step("scene_nr_color_smoothness");
        note("thirteen_in", std::count_if(ids.end() - 13, ids.end(), [](const std::string& id) { return id.starts_with("scene_"); }) == 9);
        check("mixed", why.empty(), why);
    }

    // ---- undo_ends: Ctrl+Z to the start and Ctrl+Y to the end, each position's settings and Release bytes, the same both ways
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
        note("end_known", end_full && end_full->hash != 0 && end_full->hash != down[0]);
        if (!pos_why.empty()) why += pos_why;
        line += std::format(" steps={}", n);
        check("undo_ends", why.empty(), why);
    }

    // ---- restart: the window closed and a new one on the same catalog: the same History and settings, the new pipeline's render the same bytes; the record's version 13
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
        const fs::path a_file = w->edits()->dir() / (photo_key(PA) + ".json");
        w->edits()->flush();
        settle(300);
        close();
        const std::string a_text = file_bytes(a_file);
        note("a_version_13", a_text.find(std::format("\"version\":{}", kRecordVersion)) != std::string::npos && a_text.find("\"scene\"") != std::string::npos);
        try {
            const nlohmann::json j = nlohmann::json::parse(a_text);
            note("a_json", j.value("version", 0) == kRecordVersion && j.at("start").contains("scene") && j.at("steps").size() == final_steps.size());
        } catch (const std::exception&) {
            note("a_json", false);
        }
        note("b_unchanged_close", file_bytes(b_file) == b_text);
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*create=*/false);
        note("start", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(0);
            loaded();
            const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load);
            wait_idle();
            bool same = H().steps() == final_steps.size() && H().position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = H().step(k).settings == final_steps[k] && H().step(k).control == final_controls[k] && w->history_list()->text(k + 1) == final_rows[k];
            note("history", same);
            note("settings", w->settings() == final_settings && w->adjustments().shows(final_settings));
            note("bytes", after_open && end_full && after_open->hash == end_full->hash && after_open->pixels == end_full->pixels);
            note("canvas", canvas_hash(end_canvas) == end_canvas);
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            RenderSettings back = final_steps[final_pos - 2];
            back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
            note("undo_after", H().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(Clock::now());
        }
        check("restart", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    // ---- old_record: b's version 12 record opens as written with SceneAdjust{}, its file untouched; one scene change writes version 13
    why.clear();
    {
        const auto t0 = Clock::now();
        open_at(1);
        wait_idle();
        const RenderSettings& sb = w->settings();
        note("b_open", w->photo() == PB.path);
        note("b_settings", sb.film == RenderSettings{}.film && sb.has_film() && H().steps() == 1 && H().position() == 1 &&
                               H().step(0).control == "exposure_ev" && sb.exposure_ev == 0.3 && sb.scene == SceneAdjust{} && P().shows(sb));
        w->edits()->flush();
        settle(300);
        note("b_unchanged_open", file_bytes(b_file) == b_text);
        (void)t0;
        SliderRow* row = P().slider("scene_dehaze");
        const auto t = Clock::now();
        if (row) {
            P().ensureWidgetVisible(row);
            const double to_t = 0.7;
            const double t_0 = slider_t(row->control(), row->value());
            send(row, mouse(row, QEvent::MouseButtonPress, row->point_at(t_0)));
            send(row, mouse(row, QEvent::MouseMove, row->point_at(to_t)));
            send(row, mouse(row, QEvent::MouseButtonRelease, row->point_at(to_t)));
        }
        release_after(t);
        note("b_step", H().steps() == 2 && H().step(1).control == "scene_dehaze" && w->settings().scene.dehaze == 40);
        w->edits()->flush();
        settle(500);
        try {
            const nlohmann::json j = nlohmann::json::parse(file_bytes(b_file));
            note("b_version_13", j.value("version", 0) == kRecordVersion && j.at("start").contains("scene") && j.at("steps").size() == 2 &&
                                     j.at("steps")[1].at("d").contains("scene") && j.at("steps")[1].at("d").at("scene").contains("dehaze"));
        } catch (const std::exception&) {
            note("b_version_13", false);
        }
        check("old_record", why.empty(), why);
    }
    const auto set_settings = [&](const RenderSettings& g, const char* control) {
        const auto t = Clock::now();
        w->adjustments().set_settings(g);
        w->settings_changed(g, Change{control, false, false});
        release_after(t);
        wait_idle();
    };

    // ---- film_none: the rows with no film, each of three moves changes the canvas, `\` on a film is the film None picture
    why.clear();
    {
        const ProfileChoice none_choice{};
        const auto row_on = [&](const char* id) {
            QWidget* r = w->adjustments().control_widget(id);
            return r && r->isEnabled();
        };
        const auto rows_state = [&](bool film) {
            std::string bad;
            for (const RowName& r : kRows)
                if (!row_on(r.id)) bad += std::string(r.id) + "(off) ";
            for (const char* id : {"grain_active", "grain_rms_scale", "grain_uniformity_offset", "grain_blur"})
                if (row_on(id) != film) bad += std::string(id) + (film ? "(off) " : "(on) ");
            return bad;
        };
        const std::string with_film = rows_state(true);
        note("rows_film", with_film.empty());
        set_settings(film_pick(w->settings(), none_choice, w->adjustments().profiles()), "film");
        const std::string no_film = rows_state(false);
        note("rows_none", no_film.empty());
        if (!no_film.empty()) why += "[" + no_film + "]";
        note("none_no_bypass", !w->settings().has_film() && !w->action(Act::WithoutFilm)->isEnabled());
        uint64_t last = canvas_hash();
        for (const char* id : {"scene_nr_luminance", "scene_red_hue", "scene_dehaze"}) {
            SliderRow* row = w->adjustments().slider(id);
            if (!row) {
                note(id, false);
                continue;
            }
            w->adjustments().ensureWidgetVisible(row);
            const double t0 = slider_t(row->control(), row->value());
            const double to_t = t0 < 0.45 ? t0 + 0.4 : t0 > 0.55 ? t0 - 0.3 : t0 + 0.2;
            const auto t = Clock::now();
            send(row, mouse(row, QEvent::MouseButtonPress, row->point_at(t0)));
            send(row, mouse(row, QEvent::MouseMove, row->point_at(to_t)));
            send(row, mouse(row, QEvent::MouseButtonRelease, row->point_at(to_t)));
            release_after(t);
            wait_idle();
            const uint64_t now = canvas_hash();
            note((std::string(id) + "_changes_canvas").c_str(), now != last && now != 0);
            last = now;
        }
        const uint64_t none_canvas = last;
        const RenderSettings none_settings = w->settings();
        // the same scene on a film, `\` held on: the film-less picture, bytes of the film None canvas
        RenderSettings on_film = none_settings;
        const auto it = std::find_if(w->adjustments().profiles().films.begin(), w->adjustments().profiles().films.end(),
                                     [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
        if (it == w->adjustments().profiles().films.end()) {
            note("film_portra", false);
        } else {
            on_film = film_pick(none_settings, *it, w->adjustments().profiles());
            set_settings(on_film, "film");
            const uint64_t film_canvas = canvas_hash();
            QAction* wf = w->action(Act::WithoutFilm);
            note("bypass_on_film", wf->isEnabled());
            wf->trigger();
            const uint64_t peek = canvas_hash(none_canvas);
            note("peek_is_none", peek == none_canvas && film_canvas != none_canvas);
            wf->trigger();
            note("peek_off", canvas_hash(film_canvas) == film_canvas);
        }
        check("film_none", why.empty(), why);
    }

    // ---- copy_paste: a's Ctrl+Shift+C carries Calibration; Ctrl+V on b moves the calibration, dehaze and noise reduction, never the grain seed; Ctrl+Z
    why.clear();
    {
        open_at(0);
        wait_idle();
        const RenderSettings a_now = w->settings();
        note("a_has_scene", !(a_now.scene == SceneAdjust{}) && w->photo() == PA.path);
        press(Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        settle(150);
        // plan 25c: the copy is the History's entry (the photo's own auto state; a_now is it under the switch)
        note("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->settings == w->history().current());
        note("calibration_in_mask", w->copied() && (w->copied()->mask & (CopyMask(1) << int(CopyGroup::Calibration))) != 0 &&
                                        (w->copied()->mask & look_mask()) == look_mask());
        open_at(1);
        wait_idle();
        const RenderSettings before = w->settings();
        const size_t steps0 = H().steps();
        const auto t = Clock::now();
        press(Qt::Key_V, Qt::ControlModifier);
        release_after(t);
        wait_idle();
        const SceneAdjust& s = w->settings().scene;
        bool moved = H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings";
        for (const SceneNumber& n : scene_numbers()) moved = moved && *scene_number(s, n.key) == *scene_number(a_now.scene, n.key);
        note("scene_moved", moved && !(before.scene == a_now.scene));
        note("seed_kept", w->settings().grain_seed == before.grain_seed && w->settings().grain_seed != a_now.grain_seed);
        unfocus();
        const auto t2 = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        release_after(t2);
        note("undone", w->settings() == before && H().position() == steps0);
        check("copy_paste", why.empty(), why);
    }

    // ---- wb_pick: no film, Red Hue +60: the eyedropper's patch is grey in the render; Shadows Tint +40 does not change the white balance it solves
    why.clear();
    {
        RenderSettings g = w->settings();
        g.film = "";
        g.scan_film = false;
        g.scene = SceneAdjust{};
        g.scene.red_hue = 60;
        g.wb_custom = false;
        set_settings(g, "scene_red_hue");
        const raw::LinearImage& in = w->decode()->image;
        const int r_in = pick_radius(std::max(in.width, in.height));
        const std::vector<float> aces = raw::aces_floats(in);
        // the flattest, least coloured, bright place of the photo (a 17 x 17 grid over its middle)
        Vec2 best{in.width / 2.0, in.height / 2.0};
        double score = 1e9;
        for (int j = 0; j < 17; ++j)
            for (int i = 0; i < 17; ++i) {
                const Vec2 p{std::floor(in.width * (0.1 + 0.8 * i / 16)) + 0.5, std::floor(in.height * (0.1 + 0.8 * j / 16)) + 0.5};
                const Vec3 m = patch_mean(aces, in.width, in.height, p, r_in), m3 = patch_mean(aces, in.width, in.height, p, 3 * r_in);
                if (m[1] < 0.02 || m[1] > 0.6) continue;
                const double d = std::max({std::abs(m[0] - m3[0]), std::abs(m[1] - m3[1]), std::abs(m[2] - m3[2])}) / m[1];
                const double chroma = std::abs(m[0] / m[1] - 1) + std::abs(m[2] / m[1] - 1), sc = (d < 0.02 ? 0 : d) + chroma;
                if (sc < score) score = sc, best = p;
            }
        const QSize shown = w->shown_size();
        const QSize cs = w->canvas()->device_size();
        const double dpr = w->canvas()->devicePixelRatioF();
        const int inset = int(std::lround(theme::kCanvasInset * dpr));
        const display::CanvasView cv = display::fit_view(shown.width(), shown.height(), cs.width(), cs.height(), inset);
        const double fx = best[0] * shown.width() / in.width, fy = best[1] * shown.height() / in.height;
        const QPointF lp((fx - cv.ox) / cv.scale / dpr, (fy - cv.oy) / cv.scale / dpr);
        const auto pick = [&]() {
            keep_pixels = true;
            const size_t f0 = nfull();
            const auto t = Clock::now();
            send_key(*w, QKeyCombination(Qt::Key_W));
            settle(60);
            for (const QEvent::Type ty : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent* e = mouse(w->canvas(), ty, lp);
                QCoreApplication::sendEvent(w->canvas(), e);
                delete e;
            }
            release_after(t);
            wait_idle();
            keep_pixels = false;
            return next_full(f0, JobKind::Release);
        };
        const size_t steps0 = H().steps();
        const std::optional<Full> full = pick();
        const RenderSettings p1 = w->settings();
        note("pick_step", H().steps() == steps0 + 1 && H().step(steps0).control == "wb_pick" && p1.wb_custom && p1.scene.red_hue == 60);
        int fw = 0, fh = 0;   // the Release frame the pick made: its size
        for (const FrameTimes& f : seen)
            if (f.generation == w->generation() && f.kind == JobKind::Release && f.width > 0) fw = f.width, fh = f.height;
        if (full && fw > 0 && size_t(fw) * size_t(fh) == full->pixels) {
            const int r_out = std::max(1, int(std::lround(double(r_in) * fw / in.width)));
            const Vec3 m = patch_mean(full->rgb, fw, fh, {std::floor(best[0] * fw / in.width) + 0.5, std::floor(best[1] * fh / in.height) + 0.5}, r_out);
            const double gr = std::abs(m[0] - m[1]), gb = std::abs(m[2] - m[1]);
            line += std::format(" grey_dev={:.4f}", std::max(gr, gb) / m[1]);
            note("grey", m[1] > 0 && gr <= 0.01 * m[1] && gb <= 0.01 * m[1]);
        } else {
            note("grey_pixels", false);
        }
        // Shadows Tint +40 and the white balance back to as shot: the same place again solves the same K and tint
        RenderSettings g2 = p1;
        g2.wb_custom = false;
        g2.wb_temperature_k = RenderSettings{}.wb_temperature_k;
        g2.wb_tint = RenderSettings{}.wb_tint;
        g2.scene.shadows_tint = 40;
        set_settings(g2, "scene_shadows_tint");
        pick();
        const RenderSettings p2 = w->settings();
        note("same_wb", p2.wb_custom && p2.wb_temperature_k == p1.wb_temperature_k && p2.wb_tint == p1.wb_tint && p2.scene.shadows_tint == 40);
        check("wb_pick", why.empty(), why);
    }

    // ---- identity_canvas: scene {} bytes after any adjustment are the bytes before it; an idle Detail and a pre-plan-18 settings text are the same
    why.clear();
    {
        RenderSettings g = w->settings();
        g.scene = SceneAdjust{};
        g.wb_custom = false;
        g.wb_temperature_k = RenderSettings{}.wb_temperature_k;
        g.wb_tint = RenderSettings{}.wb_tint;
        set_settings(g, "scene_red_hue");
        const uint64_t identity = canvas_hash();
        RenderSettings on = g;
        on.scene.red_hue = 30;
        on.scene.nr_luminance = 30;
        on.scene.dehaze = 20;
        set_settings(on, "scene_red_hue");
        const uint64_t moved = canvas_hash();
        note("moves", moved != identity && moved != 0);
        RenderSettings idle = g;
        idle.scene.nr_luminance_detail = 80;   // its amount is 0: idle (SceneAdjust::effective)
        idle.scene.nr_color_smoothness = 20;
        set_settings(idle, "scene_nr_luminance_detail");
        note("idle_same", canvas_hash(identity) == identity);
        set_settings(on, "scene_red_hue");
        nlohmann::json j = render_settings_json(g);
        j.erase("scene");   // a settings text from before plan 18
        j.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
        j.erase("lens");   // plan 20: a key of format 15, refused in 1..14
        j.erase("transform");   // plan 21: a key of format 16, refused in 1..15
        const RenderSettings old = render_settings_from(j, "pre-plan-18");
        note("old_text_is_identity", old == g);
        set_settings(old, "scene_red_hue");
        note("back_same", canvas_hash(identity) == identity);
        check("identity_canvas", why.empty(), why);
    }

    why.clear();
    note("close", close());
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before && errors == 0 && why.empty(), why);
    tidy();
    line += std::format(" open_hash={:016x}", load0 ? load0->hash : 0);
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
