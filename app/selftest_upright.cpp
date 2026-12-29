#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <thread>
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
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"
#include "engine/lines.hpp"
#include "engine/settings_json.hpp"
#include "engine/transform.hpp"
#include "export/image_writer.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kSony = "Sony_ILCE-7M4_14bit_32.ARW";                           // a lens profile
constexpr const char* kNikon = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";   // none: "N"
constexpr int kPicW = 3000, kPicH = 2000;
constexpr double kSceneScale = 1536.0 / 3000;   // tests/test_upright.cpp's scenes are on a 1536 x 1024 frame: scene px per picture px
constexpr double kRad = std::numbers::pi / 180;

struct Lcg {   // Knuth's MMIX LCG; the top 53 bits as a uniform in [0, 1) (tests/test_upright.cpp's)
    uint64_t s;
    double next() {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        return double(s >> 11) * 0x1.0p-53;
    }
};

Transform found_tf(Upright m, UprightSolve s) {
    Transform t;
    t.upright = m;
    t.solved = s;
    return t;
}

// tests/test_upright.cpp's scenes (the true plane, 1536 x 1024): a wall (200) on 120 with an 8 x 6 grid of windows (50) / sky 220 over ground 70 with three pillars
double win_x(int c) { return 248 + 140.0 * c; }
double win_y(int r) { return 180 + 120.0 * r; }
double building(double x, double y) {
    if (!(x >= 200 && x < 1336 && y >= 150 && y < 900)) return 120;
    const int c = int(std::floor((x - 248) / 140)), r = int(std::floor((y - 180) / 120));
    if (c >= 0 && c < 8 && r >= 0 && r < 6 && x - win_x(c) < 60 && y - win_y(r) < 90) return 50;
    return 200;
}
double horizon_scene(double x, double y) {
    for (const double px : {400.0, 768.0, 1136.0})
        if (x >= px && x < px + 40 && y >= 250 && y < 800) return 140;
    return y < 560 ? 220 : 70;
}

struct Edge {   // a straight edge of the true scene (scene px)
    Vec2 a, b;
    bool vertical;
};
std::vector<Edge> window_edges() {
    std::vector<Edge> es;
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 8; ++c) {
            const double x0 = win_x(c), y0 = win_y(r);
            es.push_back({{x0, y0}, {x0, y0 + 90}, true});
            es.push_back({{x0 + 60, y0}, {x0 + 60, y0 + 90}, true});
            es.push_back({{x0, y0}, {x0 + 60, y0}, false});
            es.push_back({{x0, y0 + 90}, {x0 + 60, y0 + 90}, false});
        }
    return es;
}

Vec2 project(const Mat3& m, Vec2 p) {
    const Vec3 v = m * Vec3{p[0], p[1], 1};
    return {v[0] / v[2], v[1] / v[2]};
}
// the degrees an edge is off its axis after D (true picture px -> the photo's) and then the settings' transform T (both on the 3000 x 2000 turned frame)
double off_deg(const Mat3& d, const Mat3& t, const Edge& e) {
    const Vec2 a = project(t, project(d, {e.a[0] / kSceneScale, e.a[1] / kSceneScale})), b = project(t, project(d, {e.b[0] / kSceneScale, e.b[1] / kSceneScale}));
    const double dx = std::abs(b[0] - a[0]), dy = std::abs(b[1] - a[1]);
    return (e.vertical ? std::atan2(dx, dy) : std::atan2(dy, dx)) / kRad;
}
double worst_off(const Mat3& d, const Mat3& t, const std::vector<Edge>& es, int only = -1) {   // only: 1 verticals, 0 horizontals
    double w = 0;
    for (const Edge& e : es)
        if (only < 0 || int(e.vertical) == only)
            if (const double v = off_deg(d, t, e); !(v <= w)) w = v;   // NaN is kept (and fails the limit)
    return w;
}

// the scene seen through D on 3000 x 2000 (2 x 2 sub-pixels, noise +-2 of 255), sRGB codes 0..1
std::vector<float> make_picture(const std::function<double(double, double)>& scene, const UprightSolve& d) {
    const TransformMap map(found_tf(Upright::Full, d), kPicW, kPicH);   // D^-1: the true point a photo point shows
    std::vector<float> rgb(size_t(kPicW) * size_t(kPicH) * 3);
    Lcg r{21};
    for (int y = 0; y < kPicH; ++y)
        for (int x = 0; x < kPicW; ++x) {
            double s = 0;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) {
                    const Vec2 p = map.source({x + (i + 0.5) / 2, y + (j + 0.5) / 2});
                    s += std::isnan(p[0]) ? 0 : scene(p[0] * kSceneScale, p[1] * kSceneScale);
                }
            const float v = float(std::clamp((s / 4 + (2 * r.next() - 1) * 2) / 255.0, 0.0, 1.0));
            float* o = &rgb[(size_t(y) * size_t(kPicW) + size_t(x)) * 3];
            o[0] = o[1] = o[2] = v;
        }
    return rgb;
}
std::vector<float> make_flat() {   // grey 128 +- 2, no line
    std::vector<float> rgb(size_t(kPicW) * size_t(kPicH) * 3);
    Lcg r{7};
    for (size_t i = 0; i < size_t(kPicW) * size_t(kPicH); ++i) rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = float((128 + (2 * r.next() - 1) * 2) / 255.0);
    return rgb;
}
// stored 2000 x 3000: the picture turned a quarter to the left (Rotate Right stands it up again): upright (x, y) is stored (y, kPicW - 1 - x)
std::vector<float> turn_left(const std::vector<float>& px) {
    std::vector<float> o(px.size());
    for (int y = 0; y < kPicH; ++y)
        for (int x = 0; x < kPicW; ++x)
            std::memcpy(&o[(size_t(kPicW - 1 - x) * size_t(kPicH) + size_t(y)) * 3], &px[(size_t(y) * size_t(kPicW) + size_t(x)) * 3], 3 * sizeof(float));
    return o;
}
bool write_pic(const fs::path& f, const std::vector<float>& rgb, int w, int h) {
    std::error_code ec;
    fs::remove(f, ec);
    try {
        write_jpeg8(f, rgb, w, h, 100, {});
    } catch (const std::exception&) {
        return false;
    }
    return fs::is_regular_file(f);
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
bool same_bits(const UprightSolve& a, const UprightSolve& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// the version 16 record plan 21 wrote for a Guided transform with two guides and one exposure step: no "solved"
std::string v16_text(const PhotoRef& p, const RenderSettings& start) {
    nlohmann::json j = record_json(PhotoRecord{p, start, {}, 0, false, 0});
    j["version"] = 16;
    j["start"] = render_settings_json(start);
    j["start"]["transform"].erase("solved");
    j["start"].erase("invert");   // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple", "defringe_purple_lo", "defringe_purple_hi", "defringe_green",
                          "defringe_green_lo", "defringe_green_hi"})
        j["start"]["lens"].erase(k);   // plan 20b: the nine keys of a version-18 record
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
}

}  // namespace

// --selftest-upright <CC0 folder> --data-dir <d> [<a picture file>] (plan 21b task 5: P21b-R2, R6, R7, R8, R9, R10, Review Focus 1-5): Upright's four found modes on the real window
// with Qt events. The synthetic pictures (3000 x 2000 sRGB JPEG, written next to the data dir: facade D = {1.5, 0, 0, -0.25}, facade_full D = {1, 0, 0.15, -0.2},
// horizon 2.5 degrees, flat grey 128 +- 2, facade_sideways = the facade turned a quarter to the left) are tests/test_upright.cpp's scenes; the CC0 Sony (a profile) is the
// click_ms line's, the Nikon (none) and the picture file the paste line's targets. The first heavy thing the process does is the Sony open and its first Vertical press (U5).
// click_ms (U1-U5) -> chips, none_found, identity_bits, level_horizon, vertical_straightens, auto_matches, alt_found_to_found, resets, cache, full_both,
// constrain_upright, turned, orient_follows, undo_mix, restart, old_record_v16, paste, no_decode. Exit 0 when every check passes, else 1.
int selftest_upright(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-upright: usage error: --selftest-upright <CC0 folder> --data-dir <d> [<a picture file>]", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), pics = parent / (stem + L"-pics");
    const fs::path pa = cc0 / kSony, pb = cc0 / kNikon;
    const fs::path pic = o.photos.empty() ? fs::path() : normal_path(o.photos[0]);   // paste's second target (a JPEG, TIFF, ...)
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-upright: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (!pic.empty()) args.push_back(pic);
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-upright: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        if (!root.empty() && normal_path(pics).wstring().starts_with(normal_path(root).wstring())) fs::remove_all(pics, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    std::string line = "selftest-upright:";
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

    std::mutex mu;   // guards kept_px
    std::vector<float> kept_px;   // the last Release's full render while keep_px is on
    bool keep_px = false;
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
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            std::lock_guard lk(mu);
            if (keep_px && k == JobKind::Release) kept_px.assign(px.begin(), px.end());
        };
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, Clock::now() + std::chrono::seconds(120));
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
    const auto first_frame_of = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame_of(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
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
    const auto P = [&]() -> Panel& { return w->adjustments(); };
    const auto H = [&]() -> const History& { return w->history(); };
    const auto index_of = [&](std::string_view name) -> size_t {
        for (size_t i = 0; i < w->source().photos.size(); ++i)
            if (w->source().photos[i].path.filename().string() == name) return i;
        return w->source().photos.size();
    };
    const auto open_name = [&](std::string_view name) {   // the photo shown and decoded, the renders settled
        const size_t i = index_of(name);
        if (i >= w->source().photos.size()) return false;
        if (w->photo().filename().string() != name) click_cell_of(w->filmstrip(), i);
        const bool ok = loaded();
        wait_idle();
        return ok;
    };
    const auto capture = [&]() -> std::optional<NavImage> {
        wait_zoom_text_gone(*w);
        std::optional<NavImage> img;
        w->capture_canvas([&](const NavImage& v) { img = v; });
        pump_until([&] { return img.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return img;
    };
    const auto canvas_hash = [&](std::optional<uint64_t> want = std::nullopt, int wait_s = 12) -> uint64_t {
        uint64_t last = 0;
        const auto stop = Clock::now() + std::chrono::seconds(wait_s);
        do {
            const std::optional<NavImage> img = capture();
            last = 1469598103934665603ull;
            if (img)
                for (const uint32_t px : img->bgra)
                    for (int k = 0; k < 4; ++k) last = (last ^ ((px >> (8 * k)) & 0xff)) * 1099511628211ull;
            if (!want || last == *want) break;
            settle(250);
        } while (Clock::now() < stop);
        return last;
    };
    const auto change = [&](const RenderSettings& g, const char* control, bool dragging) {
        P().set_settings(g);
        w->settings_changed(g, Change{control, dragging, false});
    };
    const auto set_release = [&](const RenderSettings& g, const char* control = "transform_vertical") {
        const auto t = Clock::now();
        change(g, control, false);
        release_after(t);
        wait_idle();
    };
    // the Release's full render floats of one action
    const auto grab = [&](const std::function<void()>& act) {
        {
            std::lock_guard lk(mu);
            keep_px = true;
            kept_px.clear();
        }
        const auto t = Clock::now();
        act();
        release_after(t);
        wait_idle();
        std::lock_guard lk(mu);
        keep_px = false;
        std::vector<float> r = std::move(kept_px);
        kept_px = {};
        return r;
    };
    const auto chips_of = [&] {   // the row's chips in order (the row's QToolButtons are all Chips)
        QList<Chip*> r;
        for (QToolButton* b : P().control_widget("transform_upright")->findChildren<QToolButton*>()) r.push_back(static_cast<Chip*>(b));
        return r;
    };
    // a chip 0..5 = int(Upright), clicked: true when it made exactly one step "transform_upright"
    const auto press_chip = [&](int chip) {
        const QList<Chip*> cs = chips_of();
        if (chip >= cs.size()) return false;
        P().ensureWidgetVisible(cs[chip]);
        const size_t n0 = H().steps();
        const auto t = Clock::now();
        cs[chip]->click();
        release_after(t);
        if (!(H().steps() == n0 + 1 && H().position() == n0 + 1 && H().step(n0).control == "transform_upright")) return false;
        RenderSettings entry = H().step(n0).settings;
        entry.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
        return w->settings() == entry && P().shows(w->settings());
    };
    const auto name_of = [&](size_t k) { return w->history_list()->text(k + 1); };
    // plan 25c: a History entry as the screen shows it, under the switch (its own auto state stays in the History)
    const auto shown_entry = [&](size_t k) {
        RenderSettings e = H().step(k).settings;
        e.auto_exposure = w->auto_exposure();
        return e;
    };
    const auto click_reset = [&](const char* group) {
        auto* btn = qobject_cast<QToolButton*>(P().reset_widget(group));
        if (!btn || !btn->isEnabled()) return false;
        const auto t = Clock::now();
        btn->click();
        release_after(t);
        wait_idle();
        return true;
    };
    const auto switch_of = [&](std::string_view id) { return qobject_cast<QCheckBox*>(P().control_widget(id)); };
    const auto turned = [&] { return turned_size(w->photo_size().width(), w->photo_size().height(), w->settings().geometry); };
    const auto dmat = [](const UprightSolve& d) { return transform_matrix(found_tf(Upright::Full, d), kPicW, kPicH); };
    // the worst degrees any of `edges` is off its axis after the open photo's transform (the photo was made through D)
    const auto worst_deg = [&](const UprightSolve& d, const std::vector<Edge>& edges, int only = -1) {
        const PxSize f = turned();
        return worst_off(dmat(d), transform_matrix(w->settings().transform, f.w, f.h), edges, only);
    };
    // the reference: this photo's lines found and solved for `mode` as the app does (the turned frame, no angle)
    const auto reference_solve = [&](Upright mode) -> std::optional<UprightFound> {
        const LoadedPhoto* lp = w->decode();
        if (!lp) return std::nullopt;
        const Geometry g{w->settings().geometry.turn, w->settings().geometry.mirror};
        const GreyImage grey = upright_grey(lp->image, g, w->settings().lens.effective());
        const PxSize f = turned_size(w->photo_size().width(), w->photo_size().height(), g);
        return solve_upright(find_lines(grey.v, grey.width, grey.height), mode, f.w, f.h);
    };
    const auto restart = [&](const char* name) -> bool {
        w->edits()->flush();
        settle(300);
        if (!close()) return false;
        if (!start(/*create=*/false).empty()) return false;
        return open_name(name);
    };
    const auto move_to = [&](Qt::Key k, size_t to_position, const RenderSettings& want, std::string& pos_why) {
        unfocus();
        const auto t = Clock::now();
        press(k, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        const bool pos = H().position() == to_position, win = w->settings() == want, pan = P().settings() == want, shown = P().shows(want), frame = f && f->settings == want;
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why += std::format("[at{}:pos={}/{} win={} panel={} shown={} frame={}]", to_position, H().position(), pos, win, pan, shown, frame);
        return ok;
    };
    const auto close_up = [&](int code) {
        if (w) close();
        tidy();
        return code;
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-upright: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa});
    loaded();
    if (w->source().photos.size() != 1) {
        print_line(line + " no photo: stopped", o.report);
        return close_up(1);
    }
    open_name(kSony);

    // ---- click_ms (U1-U5): the CC0 Sony, the first heavy thing the process does: Vertical (the first press finds the lines), then Full (the cached lines)
    why.clear();
    {
        w->set_alt_for_test(false);
        note("start_clean", w->settings().transform == Transform{} && H().steps() == 0);
        line += std::format(" canvas={}x{} dpr={:.2f}", w->canvas()->device_size().width(), w->canvas()->device_size().height(), w->devicePixelRatioF());
        const int runs0 = w->upright_line_runs();
        // U5: the process's peak counter reads 0 once an earlier peak (the open's decode) was higher, so the working set is sampled every millisecond from another
        // thread while the click itself runs (its rise over the working set just before; a lower bound: the sleep wakes about every 15.6 ms); the renders after the
        // click are not in it
        double ws_rise = -1;
        {
            const QList<Chip*> cs = chips_of();
            P().ensureWidgetVisible(cs[4]);
            std::atomic<bool> stop{false};
            std::atomic<double> high{0};
            const double base = working_set_mib();
            std::thread sampler([&] {
                while (!stop.load()) {
                    high.store(std::max(high.load(), working_set_mib()));
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            });
            const auto t = Clock::now();
            cs[4]->click();
            stop.store(true);
            sampler.join();
            ws_rise = high.load() - base;
            release_after(t);
            note("first_press", H().steps() == 1 && H().step(0).control == "transform_upright" && w->settings().transform.upright == Upright::Vertical);
        }
        const MainWindow::UprightTimes first = w->last_upright_times();
        const int runs1 = w->upright_line_runs();
        note("second_press", press_chip(5));
        const MainWindow::UprightTimes second = w->last_upright_times();
        line += std::format(" click_ms first={:.1f} second={:.1f} grey_ms={:.1f} lines_ms={:.1f} solve_ms={:.2f} click_ws_rise_mib={:.1f} second_lines_ms={:.1f}", first.click_ms,
                            second.click_ms, first.grey_ms, first.lines_ms, first.solve_ms, ws_rise, second.lines_ms);
        note("finite", std::isfinite(first.click_ms) && std::isfinite(second.click_ms) && std::isfinite(first.grey_ms) && std::isfinite(first.lines_ms) &&
                           std::isfinite(ws_rise));
        note("cached", runs1 == runs0 + 1 && w->upright_line_runs() == runs1 && second.lines_ms == 0 && second.grey_ms == 0);
        check("click_ms", why.empty(), why);
        press_chip(0);
        wait_idle();
    }

    // ---- the synthetic pictures, into the catalog
    {
        std::error_code ec;
        fs::create_directories(pics, ec);
        bool ok = true;
        const std::vector<float> facade = make_picture(building, UprightSolve{1.5, 0, 0, -0.25});
        ok = ok && write_pic(pics / L"upright_facade.jpg", facade, kPicW, kPicH);
        ok = ok && write_pic(pics / L"upright_facade_sideways.jpg", turn_left(facade), kPicH, kPicW);
        ok = ok && write_pic(pics / L"upright_facade_full.jpg", make_picture(building, UprightSolve{1, 0, 0.15, -0.2}), kPicW, kPicH);
        ok = ok && write_pic(pics / L"upright_horizon.jpg", make_picture(horizon_scene, UprightSolve{2.5, 0, 0, 0}), kPicW, kPicH);
        ok = ok && write_pic(pics / L"upright_flat.jpg", make_flat(), kPicW, kPicH);
        if (!ok) {
            print_line(line + " the synthetic pictures could not be written: stopped", o.report);
            return close_up(1);
        }
        std::vector<fs::path> files{pics / L"upright_facade.jpg", pics / L"upright_facade_sideways.jpg", pics / L"upright_facade_full.jpg", pics / L"upright_horizon.jpg",
                                    pics / L"upright_flat.jpg", pb};
        if (!pic.empty() && fs::is_regular_file(pic)) files.push_back(pic);
        w->import_files(files);
        loaded();
        wait_idle();
        if (w->source().photos.size() != files.size() + 1) {
            print_line(line + std::format(" import: {} photos: stopped", w->source().photos.size()), o.report);
            return close_up(1);
        }
    }
    const char* const kFacade = "upright_facade.jpg";
    const char* const kSideways = "upright_facade_sideways.jpg";
    const char* const kFull = "upright_facade_full.jpg";
    const char* const kHorizon = "upright_horizon.jpg";
    const char* const kFlat = "upright_flat.jpg";
    const UprightSolve d_facade{1.5, 0, 0, -0.25}, d_full{1, 0, 0.15, -0.2}, d_horizon{2.5, 0, 0, 0};
    const std::vector<Edge> windows = window_edges();
    const std::vector<Edge> horizon_edge{{{100, 560}, {1436, 560}, false}};

    // ---- chips: the six words in both languages, two lines of three, inside their row and clear of the name column; the lit chip is int(upright)
    why.clear();
    {
        open_name(kFlat);
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            const std::string tag = l == Lang::En ? "_en" : "_ko";
            QWidget* upright = P().control_widget("transform_upright");
            int name_right = -1;
            for (QLabel* lab : upright->findChildren<QLabel*>())
                if (lab->text() == QString::fromStdWString(l == Lang::En ? L"Upright" : L"업라이트")) name_right = lab->geometry().right();
            const QList<Chip*> chips = chips_of();
            const wchar_t* const words_en[6] = {L"Off", L"Auto", L"Guided", L"Level", L"Vertical", L"Full"};
            const wchar_t* const words_ko[6] = {L"끔", L"자동", L"안내선", L"수평", L"세로", L"전체"};
            bool words = chips.size() == 6, lines = chips.size() == 6, clear = chips.size() == 6 && name_right >= 0;
            for (int b = 0; b < chips.size() && b < 6; ++b) {
                words = words && chips[b]->text() == QString::fromStdWString(l == Lang::En ? words_en[b] : words_ko[b]);
                const QRect g = chips[b]->geometry();
                lines = lines && g.top() == chips[b / 3 * 3]->geometry().top() && (b < 3 || g.top() >= chips[2]->geometry().bottom());
                clear = clear && g.left() > name_right && g.right() < upright->width() && g.top() >= (b / 3) * theme::kChipRow && g.bottom() < (b / 3 + 1) * theme::kChipRow;
            }
            note(("words" + tag).c_str(), words);
            note(("two_lines" + tag).c_str(), lines);
            note(("clear_of_name" + tag).c_str(), clear);   // P21b-R9: a chip over the name column stops the task
        }
        set_language(was);
        P().retranslate();
        for (const int m : {1, 3, 4, 5, 0}) {   // the lit chip is the mode (Guided is the guides' task: transform's lines)
            note("press", press_chip(m));
            const QList<Chip*> chips = chips_of();
            bool lit = chips.size() == 6 && int(w->settings().transform.upright) == m;
            for (int b = 0; b < chips.size(); ++b) lit = lit && chips[b]->on() == (b == m);
            note("lit", lit);
        }
        check("chips", why.empty(), why);
    }

    const auto dirty = [&] {   // Vertical -20, Rotate 2.5, a crop angle of 4 degrees (none_found, resets)
        RenderSettings g = w->settings();
        g.transform.vertical = -20;
        g.transform.rotate = 2.5;
        set_release(g);
        SliderRow* angle = P().slider("crop_angle");
        const auto t = Clock::now();
        angle->on_value(4.0, true, false);
        settle(60);
        angle->on_value(4.0, false, false);
        settle(200);
        release_after(t);
        wait_idle();
    };

    // ---- none_found (Review Focus 1, final review M1): a flat picture with a crop angle and two sliders: Vertical is one step that changes only the mode (solved {},
    // the crop and sliders kept), the info line says so in both languages, the canvas is the one before; its undo is the step before exactly; the same for the other modes
    why.clear();
    {
        open_name(kFlat);
        note("start_off", w->settings().transform == Transform{});
        dirty();
        const RenderSettings before = w->settings();
        note("dirty", std::abs(before.geometry.angle) == 4 && before.transform.vertical == -20 && before.transform.rotate == 2.5);
        const uint64_t h_before = canvas_hash();
        const size_t n0 = H().steps();
        note("step", press_chip(4) && H().steps() == n0 + 1);
        note("name", name_of(H().steps() - 1) == L"Upright Vertical");
        const auto only_mode = [&](Upright m) {
            RenderSettings want = before;
            want.transform.upright = m;
            return w->settings() == want && same_bits(w->settings().transform.solved, UprightSolve{});
        };
        note("crop_sliders_kept", only_mode(Upright::Vertical));
        note("info", w->status_is(Str::TfUprightNone));
        note("words", tr(Str::TfUprightNone, Lang::En) == L"No lines found to straighten the photo" && tr(Str::TfUprightNone, Lang::Ko) == L"사진을 바로 세울 선을 찾지 못함");
        wait_idle();
        note("canvas_same", canvas_hash(h_before) == h_before);
        std::string pos_why;
        note("undo_restores", move_to(Qt::Key_Z, H().steps() - 1, before, pos_why) && w->settings() == before);
        note("redo", move_to(Qt::Key_Y, H().steps(), shown_entry(H().steps() - 1), pos_why));
        if (!pos_why.empty()) why += pos_why;
        for (const int m : {1, 3, 5})   // the same for the other three found modes
            note("another_mode", press_chip(m) && only_mode(Upright(m)) && w->status_is(Str::TfUprightNone));
        press_chip(0);
        click_reset("transform");
        click_reset("crop");
        note("clean_again", w->settings().transform == Transform{} && w->settings().geometry == Geometry{});
        check("none_found", why.empty(), why);
    }

    // ---- identity_bits: Vertical pressed and put back to Off on an untouched picture: the canvas bytes and the film thumbnail key are the untouched photo's
    why.clear();
    {
        open_name(kHorizon);
        const RenderSettings base = w->settings();
        const uint64_t h0 = canvas_hash();
        const std::string key0 = film_settings_text(base);
        note("vertical", press_chip(4) && w->settings().transform.acts());
        note("moved", canvas_hash() != h0);
        note("off", press_chip(0));
        wait_idle();
        note("settings_same", w->settings() == base && w->settings().transform == Transform{});
        note("canvas_same", canvas_hash(h0) == h0);
        note("film_key_same", film_settings_text(w->settings()) == key0 &&
                                  film_key(1, w->settings(), false, "s", OutputGamut::Oklch) == film_key(1, base, false, "s", OutputGamut::Oklch));
        check("identity_bits", why.empty(), why);
    }

    // ---- level_horizon: the 2.5 degree horizon: Level puts it within 0.2 degrees; k, ph and pv are exactly 0
    why.clear();
    {
        open_name(kHorizon);
        const double before = worst_deg(d_horizon, horizon_edge);
        note("tilted", before > 2);
        note("step", press_chip(3) && name_of(H().steps() - 1) == L"Upright Level");
        const UprightSolve s = w->settings().transform.solved;
        const double after = worst_deg(d_horizon, horizon_edge);
        line += std::format(" level_horizon_deg={:.4f} level_solved=({:.4f},{:.1e},{:.1e},{:.1e})", after, s.theta, s.k, s.ph, s.pv);
        note("within", after <= 0.2);
        note("zeros", s.k == 0 && s.ph == 0 && s.pv == 0 && s.theta != 0 && !std::signbit(s.k) && !std::signbit(s.ph) && !std::signbit(s.pv));
        check("level_horizon", why.empty(), why);
        press_chip(0);
    }

    // ---- vertical_straightens: the facade: Vertical is one step "Upright Vertical", its verticals within 0.3 degrees, the canvas the one of a window opened new
    why.clear();
    {
        open_name(kFacade);
        const double before = worst_deg(d_facade, windows, 1);
        note("tilted", before > 0.5);
        note("step", press_chip(4) && name_of(H().steps() - 1) == L"Upright Vertical");
        const double after = worst_deg(d_facade, windows, 1);
        line += std::format(" vertical_deg={:.4f}", after);
        note("within", after <= 0.3);
        wait_idle();
        const uint64_t h = canvas_hash();
        const RenderSettings now = w->settings();
        note("restart", restart(kFacade));
        note("same_settings", w->settings() == now);
        note("canvas_same_as_new_window", canvas_hash(h) == h);
        check("vertical_straightens", why.empty(), why);
        press_chip(0);
    }

    // ---- auto_matches: Auto's solved is bit for bit upright_grey -> find_lines -> solve_upright(Auto) of the photo
    why.clear();
    {
        open_name(kFacade);
        note("auto_step", press_chip(1) && name_of(H().steps() - 1) == L"Upright Auto");
        const std::optional<UprightFound> ref = reference_solve(Upright::Auto);
        note("reference", ref.has_value());
        note("bits", ref && same_bits(ref->solved, w->settings().transform.solved) && w->settings().transform.solved != UprightSolve{});
        press_chip(0);
        check("auto_matches", why.empty(), why);
    }

    // ---- alt_found_to_found: Level then Vertical with Alt held: the sliders and crop stay, the solved is Vertical's (not Level's), one step; its undo is Level with its old solved bit for bit
    why.clear();
    {
        open_name(kFacade);
        note("level", press_chip(3));
        const RenderSettings level = w->settings();
        w->set_alt_for_test(true);
        const size_t n0 = H().steps();
        note("alt_vertical", press_chip(4) && H().steps() == n0 + 1);
        w->set_alt_for_test(false);
        const std::optional<UprightFound> ref = reference_solve(Upright::Vertical);
        note("fresh_solved", ref && same_bits(ref->solved, w->settings().transform.solved) && !same_bits(w->settings().transform.solved, level.transform.solved));
        std::string pos_why;
        note("undo_is_level", move_to(Qt::Key_Z, n0, level, pos_why) && same_bits(w->settings().transform.solved, level.transform.solved));
        if (!pos_why.empty()) why += pos_why;
        check("alt_found_to_found", why.empty(), why);
        press_chip(0);
    }

    // ---- resets: a crop angle, a mirror and a Vertical slider: Off -> Vertical and Vertical -> Full each put the crop (not the turn or mirror) and the sliders back in their one step;
    // Alt keeps them; a chip already lit is no step; Level -> Off changes only upright and solved
    why.clear();
    {
        open_name(kFacade);
        const auto defaults = [&](const RenderSettings& s, const RenderSettings& was_s) {   // the sliders at their defaults, the crop only the turn and mirror
            Transform want;
            want.upright = s.transform.upright;
            want.solved = s.transform.solved;
            want.constrain = was_s.transform.constrain;
            return s.transform == want && s.geometry == Geometry{was_s.geometry.turn, was_s.geometry.mirror};
        };
        {
            const auto t = Clock::now();
            w->action(Act::FlipHorizontal)->trigger();
            release_after(t);
            wait_idle();
        }
        dirty();
        RenderSettings before = w->settings();
        note("dirty", before.geometry.mirror && std::abs(before.geometry.angle) == 4 && before.transform.vertical == -20 && before.transform.rotate == 2.5);
        note("off_to_vertical", press_chip(4) && defaults(w->settings(), before) && w->settings().geometry.mirror);
        std::string pos_why;
        note("undo_restores", move_to(Qt::Key_Z, H().steps() - 1, before, pos_why) && w->settings() == before);
        move_to(Qt::Key_Y, H().steps(), shown_entry(H().steps() - 1), pos_why);
        dirty();
        before = w->settings();
        note("vertical_to_full", press_chip(5) && defaults(w->settings(), before) && w->settings().geometry.mirror);
        dirty();
        before = w->settings();
        w->set_alt_for_test(true);
        note("alt_keeps", press_chip(3) && w->settings().transform.vertical == -20 && w->settings().transform.rotate == 2.5 && w->settings().geometry == before.geometry &&
                              w->settings().transform.upright == Upright::Level);
        w->set_alt_for_test(false);
        const size_t n1 = H().steps();
        chips_of()[3]->click();
        settle(400);
        wait_idle();
        note("lit_chip_no_step", H().steps() == n1);
        before = w->settings();
        note("level_to_off", press_chip(0));
        RenderSettings want = before;
        want.transform.upright = Upright::Off;
        want.transform.solved = UprightSolve{};
        note("off_changes_only_upright", w->settings() == want && w->settings().transform.vertical == -20);
        if (!pos_why.empty()) why += pos_why;
        click_reset("transform");
        click_reset("crop");
        note("clean_again", w->settings().transform == Transform{} && w->settings().geometry == Geometry{});
        check("resets", why.empty(), why);
    }

    // ---- cache: Vertical finds the lines once; Full, Level and Auto after it find none; Distortion changed in between finds again; another photo and back finds again
    why.clear();
    {
        open_name(kFlat);
        open_name(kFacade);   // a new decode: nothing cached
        const int r0 = w->upright_line_runs();
        note("vertical", press_chip(4));
        note("one_run", w->upright_line_runs() == r0 + 1);
        for (const int m : {5, 3, 1}) note("cached_press", press_chip(m));
        note("still_one_run", w->upright_line_runs() == r0 + 1);
        note("off", press_chip(0));
        RenderSettings g = w->settings();
        g.lens.distortion = 90;
        set_release(g, "lens_distortion");
        note("vertical_after_lens", press_chip(4));
        note("two_runs", w->upright_line_runs() == r0 + 2);
        press_chip(0);
        g = w->settings();
        g.lens.distortion = 100;
        set_release(g, "lens_distortion");
        open_name(kFlat);
        open_name(kFacade);
        const int r1 = w->upright_line_runs();
        note("vertical_after_photo", press_chip(4));
        note("again_after_photo", w->upright_line_runs() == r1 + 1);
        press_chip(0);
        check("cache", why.empty(), why);
    }

    // ---- full_both: facade_full: Full puts its verticals and horizontals within 0.3 degrees
    why.clear();
    {
        open_name(kFull);
        const double v0 = worst_deg(d_full, windows, 1), h0 = worst_deg(d_full, windows, 0);
        note("tilted", v0 > 1 || h0 > 1);
        note("step", press_chip(5) && name_of(H().steps() - 1) == L"Upright Full");
        const double v = worst_deg(d_full, windows, 1), h = worst_deg(d_full, windows, 0);
        line += std::format(" full_vertical_deg={:.4f} full_horizontal_deg={:.4f}", v, h);
        note("within", v <= 0.3 && h <= 0.3);
        press_chip(0);
        check("full_both", why.empty(), why);
    }

    // ---- constrain_upright (Review Focus 4): with Constrain Crop on, Full on facade_full shrinks the crop in its own step and the render has no empty (0) pixel
    why.clear();
    {
        open_name(kFull);
        const auto zeros = [](const std::vector<float>& px) {
            size_t n = 0;
            for (size_t i = 0; i + 2 < px.size(); i += 3) n += px[i] == 0 && px[i + 1] == 0 && px[i + 2] == 0;
            return n;
        };
        bool ok = false;
        const std::vector<float> free_px = grab([&] { ok = press_chip(5); });
        note("full_unconstrained", ok);
        const size_t z_free = zeros(free_px);
        line += std::format(" constrain_off_empty_px={}", z_free);
        note("free_has_empty", z_free > 0);   // without Constrain, Full leaves empty corners: the zero count below is not vacuous
        press_chip(0);
        QCheckBox* sw = switch_of("transform_constrain");
        note("switch", sw && sw->isEnabled());
        if (sw) {
            P().ensureWidgetVisible(sw);
            const auto t = Clock::now();
            sw->click();
            release_after(t);
        }
        note("constrain_on", w->settings().transform.constrain);
        const RenderSettings pre = w->settings();
        std::vector<float> px = grab([&] { ok = press_chip(5); });
        note("full_constrained", ok);
        const Geometry g = w->settings().geometry;
        const PxSize f = turned();
        note("crop_shrunk", g.w < pre.geometry.w && g.h < pre.geometry.h);
        note("fits", constrain_crop(g, w->settings().transform, f.w, f.h) == g);
        const size_t z = zeros(px);
        line += std::format(" constrain_on_empty_px={}", z);
        note("no_empty_pixel", !px.empty() && z == 0);
        press_chip(0);
        if (sw && sw->isChecked()) {
            const auto t = Clock::now();
            sw->click();
            release_after(t);
        }
        click_reset("crop");
        check("constrain_upright", why.empty(), why);
    }

    // ---- turned (Review Focus 2): the facade stored turned a quarter to the left, stood up with Rotate Right: Vertical straightens the screen's verticals
    why.clear();
    {
        open_name(kSideways);
        note("stored_portrait", w->photo_size().width() == kPicH && w->photo_size().height() == kPicW);
        const auto t = Clock::now();
        w->action(Act::RotateRight)->trigger();
        release_after(t);
        wait_idle();
        note("turn_1", w->settings().geometry.turn == 1);
        note("step", press_chip(4));
        const double after = worst_deg(d_facade, windows, 1);
        line += std::format(" turned_vertical_deg={:.4f}", after);
        note("within", after <= 0.3);
        press_chip(0);
        click_reset("crop");
        check("turned", why.empty(), why);
    }

    // ---- orient_follows (Review Focus 2): Vertical solved: Rotate Right and Flip Horizontal are one step each, solved the P21b-R6 conjugate, the render the one before turned / flipped
    why.clear();
    {
        open_name(kFacade);
        std::vector<float> f0;
        f0 = grab([&] { note("vertical", press_chip(4)); });
        const RenderSettings pre = w->settings();
        const int W = w->photo_size().width(), Hh = w->photo_size().height();
        size_t n0 = H().steps();
        std::vector<float> f1 = grab([&] { w->action(Act::RotateRight)->trigger(); });
        const UprightSolve s0 = pre.transform.solved;
        note("rotate_step", H().steps() == n0 + 1 && H().step(n0).control == "rotate_right" && w->settings().geometry.turn == 1);
        note("rotate_conjugate", w->settings().transform.solved == UprightSolve{s0.theta, -s0.k, -s0.pv, s0.ph} && w->settings().transform == rotate_right(pre.transform));
        const RenderSettings rotated = w->settings();
        n0 = H().steps();
        std::vector<float> f2 = grab([&] { w->action(Act::FlipHorizontal)->trigger(); });
        const UprightSolve s1 = rotated.transform.solved;
        note("flip_step", H().steps() == n0 + 1 && H().step(n0).control == "flip_horizontal" && w->settings().geometry.mirror);
        note("flip_conjugate", w->settings().transform.solved == UprightSolve{-s1.theta, -s1.k, -s1.ph, s1.pv} && w->settings().transform == flip_horizontal(rotated.transform));
        double worst_rot = -1, worst_flip = -1;
        if (f0.size() == size_t(W) * size_t(Hh) * 3 && f1.size() == f0.size() && f2.size() == f0.size()) {
            worst_rot = worst_flip = 0;
            for (int y = 0; y < Hh; ++y)
                for (int x = 0; x < W; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float a0 = f0[(size_t(y) * size_t(W) + size_t(x)) * 3 + size_t(c)];
                        const float b0 = f1[(size_t(x) * size_t(Hh) + size_t(Hh - 1 - y)) * 3 + size_t(c)];   // (x, y) of W x H after a quarter turn clockwise: (H - 1 - y, x) of H x W
                        worst_rot = std::max(worst_rot, std::abs(double(a0) - double(b0)));
                    }
            for (int y = 0; y < W; ++y)   // f1 is Hh wide and W tall; the flip mirrors its columns
                for (int x = 0; x < Hh; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float a1 = f1[(size_t(y) * size_t(Hh) + size_t(x)) * 3 + size_t(c)];
                        const float b1 = f2[(size_t(y) * size_t(Hh) + size_t(Hh - 1 - x)) * 3 + size_t(c)];
                        worst_flip = std::max(worst_flip, std::abs(double(a1) - double(b1)));
                    }
        }
        line += std::format(" orient_rotate_max_abs={:.3e} orient_flip_max_abs={:.3e}", worst_rot, worst_flip);
        note("rotated_render_same", worst_rot == 0);
        note("flipped_render_same", worst_flip == 0);
        std::string pos_why;
        const size_t top = H().steps();
        note("undo_flip", move_to(Qt::Key_Z, top - 1, rotated, pos_why));
        note("undo_rotate", move_to(Qt::Key_Z, top - 2, pre, pos_why));
        if (!pos_why.empty()) why += pos_why;
        press_chip(0);
        check("orient_follows", why.empty(), why);
    }

    // ---- undo_mix (Review Focus 3): ten steps, four of them Upright (Vertical, Full, Off, Auto), among an exposure, a crop angle, a Distortion and Guided with two guides, undone to
    // the first and done again: every place's settings are ==, the first and last canvases are the same bytes again
    why.clear();
    RenderSettings mix_end;
    std::vector<RenderSettings> mix_steps;
    std::vector<std::wstring> mix_rows;
    uint64_t mix_end_canvas = 0;
    {
        open_name(kFacade);
        const RenderSettings first = w->settings();
        const size_t base = H().steps();
        const uint64_t h_first = canvas_hash();
        std::vector<RenderSettings> S{first};
        const auto done = [&](const char* part) {
            const bool ok = H().steps() == base + S.size() && H().position() == H().steps();
            if (ok) S.push_back(w->settings());
            else why += std::format("[{} steps={} want={}]", part, H().steps(), base + S.size());
            return note(part, ok);
        };
        note("vertical", press_chip(4));
        S.push_back(w->settings());
        {
            RenderSettings g = w->settings();
            g.exposure_ev = 0.3;
            set_release(g, "exposure_ev");
            done("exposure");
        }
        note("full", press_chip(5));
        S.push_back(w->settings());
        {
            SliderRow* angle = P().slider("crop_angle");
            const auto t = Clock::now();
            angle->on_value(3.0, true, false);
            settle(60);
            angle->on_value(3.0, false, false);
            settle(200);
            release_after(t);
            wait_idle();
            done("crop_angle");
        }
        note("off", press_chip(0));
        S.push_back(w->settings());
        {
            RenderSettings g = w->settings();
            g.lens.distortion = 80;
            set_release(g, "lens_distortion");
            done("distortion");
        }
        note("auto", press_chip(1));
        S.push_back(w->settings());
        note("guided", press_chip(2));
        S.push_back(w->settings());
        if (w->guide_mode()) {
            unfocus();
            press(Qt::Key_Escape);
        }
        {
            RenderSettings g = w->settings();
            g.transform.guides.push_back({{0.135, 0.1}, {0.015, 0.9}});
            set_release(g, "guide_add");
            done("guide_one");
            g = w->settings();
            g.transform.guides.push_back({{0.865, 0.1}, {0.985, 0.9}});
            set_release(g, "guide_add");
            done("guide_two");
        }
        note("ten_steps", S.size() == 11 && H().steps() == base + 10);
        mix_end = w->settings();
        mix_steps.clear();
        mix_rows.clear();
        for (size_t k = 0; k < H().steps(); ++k) {
            mix_steps.push_back(H().step(k).settings);
            mix_rows.push_back(w->history_list()->text(k + 1));
        }
        wait_idle();
        const uint64_t h_end = canvas_hash();
        std::string pos_why;
        bool back = true, fore = true;
        for (size_t k = S.size() - 1; k-- > 0;) back = move_to(Qt::Key_Z, base + k, S[k], pos_why) && back;
        note("undone_to_first", back && w->settings() == first);
        wait_idle();
        note("first_canvas", canvas_hash(h_first) == h_first);
        for (size_t k = 1; k < S.size(); ++k) fore = move_to(Qt::Key_Y, base + k, S[k], pos_why) && fore;
        note("done_again", fore && w->settings() == mix_end);
        if (w->guide_mode()) {
            unfocus();
            press(Qt::Key_Escape);
        }
        wait_idle();
        mix_end_canvas = canvas_hash(h_end);
        note("end_canvas", mix_end_canvas == h_end);
        if (!pos_why.empty()) why += pos_why;
        check("undo_mix", why.empty(), why);
    }

    // ---- restart: the window closed and a new one on the same catalog: the same History and settings, the same canvas bytes; the record is version 17 with "solved"
    why.clear();
    {
        const PhotoRef PF = w->source().photos[index_of(kFacade)];
        const fs::path file = w->edits()->dir() / (photo_key(PF) + ".json");
        const size_t steps = H().steps(), pos = H().position();
        w->edits()->flush();
        settle(300);
        close();
        const std::string text = file_bytes(file);
        try {
            const nlohmann::json j = nlohmann::json::parse(text);
            note("version_17", j.value("version", 0) == kRecordVersion && kRecordVersion == 24);   // plan 29: records were version 22
            note("start_solved", j.at("start").at("transform").contains("solved"));
            bool upright_step = false;
            for (const nlohmann::json& st : j.at("steps"))
                if (st.value("c", "") == "transform_upright") upright_step = upright_step || st.at("d").at("transform").contains("solved");
            note("step_solved", upright_step);
        } catch (const std::exception&) {
            note("record_json", false);
        }
        note("start", start(/*create=*/false).empty());
        if (w) {
            open_name(kFacade);
            bool same = H().steps() == mix_steps.size() && H().position() == pos && steps == mix_steps.size();
            for (size_t k = 0; same && k < mix_steps.size(); ++k) same = H().step(k).settings == mix_steps[k] && w->history_list()->text(k + 1) == mix_rows[k];
            note("history", same);
            note("settings", w->settings() == mix_end && P().shows(mix_end));
            wait_idle();
            note("canvas", canvas_hash(mix_end_canvas) == mix_end_canvas);
        }
        check("restart", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    // ---- old_record_v16 (Review Focus 3): a version 16 record (Guided, two guides, no "solved") opens as written, its canvas the one of the same record written as version 17,
    // the file untouched; Vertical is one step and the next write is version 17
    why.clear();
    {
        const PhotoRef PF = w->source().photos[index_of(kFull)];
        const fs::path file = w->edits()->dir() / (photo_key(PF) + ".json");
        RenderSettings gs;
        gs.transform.upright = Upright::Guided;
        gs.transform.guides = {{{0.135, 0.1}, {0.015, 0.9}}, {{0.865, 0.1}, {0.985, 0.9}}};
        w->edits()->flush();
        settle(300);
        note("close_for_old", close());
        const std::string text = v16_text(PF, gs);
        note("v16_has_no_solved", text.find("\"solved\"") == std::string::npos && text.find("\"version\":16") != std::string::npos);
        std::ofstream(file, std::ios::binary) << text;
        uint64_t canvas16 = 0;
        note("start_old", start(/*create=*/false).empty());
        if (w) {
            open_name(kFull);
            const RenderSettings& s = w->settings();
            note("old_settings", s.transform.upright == Upright::Guided && s.transform.guides.size() == 2 && s.transform.solved == UprightSolve{} && s.transform.acts() &&
                                     s.exposure_ev == 0.3 && H().steps() == 1 && H().position() == 1 && P().shows(s));
            canvas16 = canvas_hash();
            w->edits()->flush();
            settle(300);
            note("file_untouched", file_bytes(file) == text);
            note("vertical_step", press_chip(4) && H().steps() == 2 && w->settings().transform.upright == Upright::Vertical);
            w->edits()->flush();
            settle(500);
            try {
                const nlohmann::json j = nlohmann::json::parse(file_bytes(file));
                note("written_17", j.value("version", 0) == kRecordVersion && j.at("start").at("transform").contains("solved") && j.at("steps").size() == 2 &&
                                       j.at("steps")[1].at("d").at("transform").contains("solved"));
            } catch (const std::exception&) {
                note("written_17", false);
            }
            w->edits()->flush();
            settle(300);
            note("close_for_17", close());
        }
        try {
            nlohmann::json j = nlohmann::json::parse(text);   // the same record as version 17
            j["version"] = kRecordVersion;
            RenderSettings v21_start = gs;
            v21_start.auto_exposure = true;   // plan 25c: the move of a version 20 or older record (R12) makes a start at 0 EV automatic
            j["start"] = render_settings_json(v21_start);
            j["steps"][0]["d"]["auto_exposure"] = false;   // and its exposure step is set by hand (R4, R12: exposure 0.3 is not 0)
            std::ofstream(file, std::ios::binary) << j.dump();
        } catch (const std::exception&) {
            note("v17_text", false);
        }
        note("start_17", start(/*create=*/false).empty());
        if (w) {
            open_name(kFull);
            note("same_canvas_as_plan_21", canvas16 != 0 && canvas_hash(canvas16) == canvas16);
            press_chip(0);
        }
        check("old_record_v16", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }

    // ---- paste (Review Focus 5): the facade's Transform (Vertical, solved) copied and pasted on N and on a picture file: upright and solved as copied, the picture changed, finite, one step back
    why.clear();
    {
        open_name(kFacade);
        click_reset("transform");
        click_reset("crop");
        note("vertical", press_chip(4) && w->settings().transform.acts());
        const Transform src = w->settings().transform;
        bool window = false;
        const CopyMask tf_bit = CopyMask(1) << unsigned(CopyGroup::Transform);
        w->show_copy_dialog = [&](CopyDialog& d) {
            window = true;
            if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Transform)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return d.mask() == tf_bit;
        };
        press(Qt::Key_C, Qt::ControlModifier);
        w->show_copy_dialog = {};
        note("copied", window && w->copied() && w->copied()->mask == tf_bit);
        const auto paste_on = [&](const std::string& name, const char* tag) {
            open_name(name);
            const RenderSettings before = w->settings();
            const uint64_t picture = canvas_hash();
            const size_t steps0 = H().steps();
            const std::vector<float> px = grab([&] {
                w->paste_settings();
                pump_until([&] { return w->settings().transform.upright == src.upright; }, Clock::now() + std::chrono::seconds(30));
            });
            bool finite = !px.empty();
            for (const float v : px) finite = finite && std::isfinite(v);
            const std::string t(tag);
            note((t + "_one_step").c_str(), H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings");
            note((t + "_as_copied").c_str(), w->settings().transform.upright == src.upright && same_bits(w->settings().transform.solved, src.solved) &&
                                                  w->settings().transform.solved != UprightSolve{});
            note((t + "_picture_changed").c_str(), finite && canvas_hash(picture) != picture);
            unfocus();
            press(Qt::Key_Z, Qt::ControlModifier);
            pump_until([&] { return H().position() == steps0; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            note((t + "_undone").c_str(), w->settings() == before && H().position() == steps0);
        };
        paste_on(kNikon, "n");
        if (!pic.empty() && fs::is_regular_file(pic)) paste_on(pic.filename().string(), "picture");
        else line += " paste_picture=none";
        open_name(kFacade);
        press_chip(0);
        check("paste", why.empty(), why);
    }

    // ---- no_decode (Review Focus 5): a chip pressed in the event turn the photo was opened in (nothing decoded yet): no step, the info line says the photo is loading, the panel is the photo's again
    why.clear();
    {
        open_name(kFlat);
        const size_t i = index_of(kHorizon);
        click_cell_of(w->filmstrip(), i);
        if (w->decode() != nullptr) {
            line += " no_decode=skipped";
        } else {
            const size_t steps0 = H().steps();
            RenderSettings g = w->settings();
            g.transform.upright = Upright::Vertical;
            change(g, "transform_upright", false);   // what the chip's click sends
            note("no_step", H().steps() == steps0);
            note("info", w->status_is(Str::TfUprightWait));
            note("words", tr(Str::TfUprightWait, Lang::En) == L"The photo is still loading" && tr(Str::TfUprightWait, Lang::Ko) == L"사진을 아직 불러오는 중");
            note("panel_is_the_photos", P().settings() == w->settings() && w->settings().transform.upright == Upright::Off);
            loaded();
            wait_idle();
            note("works_after_decode", press_chip(4));
            press_chip(0);
            check("no_decode", why.empty(), why);
        }
    }

    why.clear();
    note("close", w && close());
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before && errors == 0 && why.empty(), why);
    tidy();
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
