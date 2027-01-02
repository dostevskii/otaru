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
#include <QScrollBar>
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
#include "engine/downscale.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings_json.hpp"
#include "engine/transform.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";                           // a profile
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";   // none: "N"

uint64_t fnv(std::span<const float> px) {   // FNV-1a over the floats' bytes
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    return h;
}

struct Full {   // one full render the GPU thread read back (plan 21 task 4: the panel lines compare their bytes): its kind and a hash of its floats
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;
    size_t pixels = 0;
};

// The version 15 record a plan 20 app wrote for the default settings and one exposure step: "lens" but no "transform" (a key of format 16)
std::string v15_text(const PhotoRef& p) {
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 15});
    j["version"] = 15;
    j["start"] = render_settings_json(RenderSettings{});
    j["start"].erase("transform");
    j["start"].erase("invert");   // plan 29: a key of format 22, refused in 1..21
    for (const char* k : {"manual_distortion", "manual_vignetting", "manual_midpoint", "defringe_purple", "defringe_purple_lo", "defringe_purple_hi", "defringe_green",
                          "defringe_green_lo", "defringe_green_hi"})
        j["start"]["lens"].erase(k);   // plan 20b: the nine keys of a version-18 record
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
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

double mean_abs_bytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 1e9;
    double sum = 0;
    for (size_t i = 0; i < a.size(); ++i)
        if (i % 4 != 3) sum += std::abs(int(a[i]) - int(b[i]));
    return sum / (double(a.size()) * 0.75);
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

// --selftest-transform <CC0 folder> --data-dir <d> [--settings <transform json>] (plan 21 task 3: P21-R3, R9, R12, R16, Review Focus 1, 4, 5): the app's
// input path of the Transform on the real window, a catalog of two CC0 photos, a (Sony: a profile) and N = b (Nikon: none). --settings: the file whose
// "transform" the lines use (tests/settings/transform_v30.json: Vertical -30); without it the same value is made here. A picture file after the options is
// copy_paste's second target. --pictures <dir>: the window picture of the Transform section (2026-12-10_transform_panel-<lang>-<theme>.png), no checks. The render
// lines of gui_transform (a settings change is made through settings_changed with a control the History knows by name):
// - cards_during_drag (C1, Review Focus 4): a's Distortion 90 -> 0 in ten Drag frames with a card job asked before each frame after the first; the
//   longest Drag frame's time is written for the code before the fix (the deferral off) and after it; after: <= 100 ms, deferred_cards >= 1, and a card
//   asked after the Release is made (not failed) at the Release's settings;
// - first_frame (T4): N with no transform, the first Vertical Drag frame builds lens_src_ (once), the time is written; the Release back frees it;
// - open_transformed: N with the transform: the full input is apply_lens_geometry(decode, null, Geometry{}, t) bit for bit; the transform back to
//   Transform{} is the decode's own floats (the path of before plan 21); a with the lens and the transform is the one resample, bit for bit;
// - release_exact (Review Focus 4): Vertical 0 -> -30 in four Drag frames (no full input made, the half-size preview's made) and a Release: the canvas is
//   the one of a window opened new on the record; Ctrl+Z gives the first canvas, Ctrl+Y the transformed one; the same with Constrain on (the Drag's
//   crop is constrain_crop's);
// - drag_lite: a transform Drag frame's preview input has the long side (half of it until 2026-12-29) of an exposure Drag frame's; preview_back: the exposure's Drag frames after
//   the transform's make no input;
// - pick (Review Focus 1): the white balance eyedropper on a grey patch of the transformed picture reads the transformed picture's place (Delta xy is under
//   a third of the pick that ignores the transform); a click on an empty area makes no History step;
// - thumbs, cards, compare, export: each through reduce_aces_warped (LoadedPhoto::warped carries the transform; none without one); a copy made through
//   another transform is never rendered; the export is the full render;
// - before_split: the split's left side is the right's frame (the input's transform);
// - memory (T7, T8): N opened with the transform and without it: the same GPU peak; lens_src_ held with it and gone without it and with the next photo;
// - open_ms (S5): N opened on a record with the transform.
// Task 4 (the panel's lines, a fresh record of a, Qt events on the real window; P21-R7, R8, R15, R16, Review Focus 1, 3, 5, 7):
// - rows: the section after Lens Corrections, the nine rows in order, its reset button, the words in both languages, live with film None;
// - steps: Upright, the seven sliders and Constrain Crop are one History step each with their names, Up three times one step, a double-click on the value box one step;
// - constrain_step: with Constrain Crop on, a Vertical drag is one step that also moves the crop, its undo takes both back; turning it on shrinks the crop in its own step,
//   turning it off leaves the crop;
// - constrain_ratchet (final review I1): one Vertical drag out to -80 and back to -10 commits the fresh fit at -10 from the crop the drag started with, bigger than the
//   -80 frame's, with the covered centre not moved;
// - upright_resets: Guided puts the crop (not the turn and mirror) and the seven sliders back to their defaults in one step; Off changes nothing else; Alt keeps all;
// - mixed, undo_ends: ten and more steps among the transform controls, an exposure, a Distortion, a film and a crop angle, undone to the start and done again: each position's
//   settings, the Release bytes the same both ways, the start the photo's open;
// - restart: the same History and settings, the new pipeline's bytes the same, the record's version 16 with "transform";
// - identity_bits: Vertical dragged and put back, Upright Guided and back to Off: the canvas bytes and the film thumbnail key are the untouched photo's;
// - orient_follows: Rotate Right is one step and its render is the one before turned a quarter clockwise (angle 0: the same floats); two photos in the Library, one step;
// - follows: the Navigator, the pixel read, the click zoom and Dehaze's air light on the transformed picture;
// - copy_paste: Transform unchecked in Ctrl+C's window, checked it moves to N and to a picture file, one step back;
// - canvas_equals_export: the full render of Vertical -30 and Rotate 3 against a 16-bit TIFF at the photo's size;
// Task 5 (the Guided tool, real canvas events; P21-R8, R15, Review Focus 4, 6):
// - guide_mode: the Guided chip and Shift+T turn the tool on (Upright to Guided is one step), Esc and Enter turn it off (no step), undoing Upright ends it;
// - guide_steps: four draws are four steps ("Guide Added"), the picture changes from the second, a fifth and a click do nothing, an end moved is one step with Drag frames,
//   Delete is one step;
// - guide_straight: two drawn guides through T are vertical within 0.05 degrees; the canvas is the one of a window opened new on the same settings;
// - guide_release_exact: an end moved by Drag frames and let go: the canvas is a new window's;
// - guide_invalid: three guides with no common vanishing point leave the picture untouched with the info line saying so; one removed solves again;
// - guide_orient: Rotate Right turns the guides with the picture and they are still straight (level);
// - guide_undo: guide steps among a slider, an exposure and a restart: every position's settings are ==, the guides survive;
// - guide_crop_overlay: crop mode after the tool shows the transformed picture's box, Constrain Crop keeps it off empty areas, the two modes are never on together;
// - old_record: a version 15 record (no "transform") opens as written, its file untouched, one transform change writes version 16.
// Exit 0 when every check passes, else 1.
int selftest_transform(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-transform: usage error: --selftest-transform <CC0 folder> --data-dir <d> [--settings <json>]", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), out = parent / (stem + L"-out");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-transform: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-transform: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    // the transform of the lines
    Transform tf;
    tf.vertical = -30;
    if (!o.settings.empty()) {
        try {
            tf = render_settings_from(nlohmann::json::parse(file_bytes(o.settings)), "--settings").transform;
        } catch (const std::exception& e) {
            print_line(std::string("selftest-transform: --settings: ") + e.what(), o.report);
            return 1;
        }
    }
    if (!tf.acts()) {
        print_line("selftest-transform: --settings has no transform that acts", o.report);
        return 1;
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
    std::string line = "selftest-transform:";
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

    std::mutex mu;                // guards inputs, kept_px
    std::deque<InputRec> inputs;  // every full input made, in order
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
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, Clock::now() + std::chrono::seconds(120));
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->on_thumb = {};
        w->on_navigator = {};
        w->renderer()->set_on_full_input({});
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
    const auto open_at = [&](size_t i) {
        click_cell_of(w->filmstrip(), i);
        return loaded();
    };
    const auto P = [&]() -> Panel& { return w->adjustments(); };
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
    // The control names are the History's (the panel's own rows: transform_vertical for a transform value, lens_distortion for the cards line's Distortion)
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
    const auto drags_now = [&] {
        size_t n = 0;
        for (const FrameTimes& f : seen) n += f.kind == JobKind::Drag && f.generation == w->generation();
        return n;
    };
    // one Drag frame of g, waited for
    const auto drag_one = [&](const RenderSettings& g, const char* control = "transform_vertical") {
        const size_t before = drags_now();
        change(g, control, true);
        pump_until([&] { return drags_now() > before; }, Clock::now() + std::chrono::seconds(20));
        settle(40);
    };
    const auto last_drag = [&]() -> std::optional<FrameTimes> {
        std::optional<FrameTimes> r;
        for (const FrameTimes& f : seen)
            if (f.kind == JobKind::Drag && f.generation == w->generation()) r = f;
        return r;
    };
    const auto input_count = [&] {
        std::lock_guard lk(mu);
        return inputs.size();
    };
    const auto last_input = [&]() -> std::optional<InputRec> {
        std::lock_guard lk(mu);
        return inputs.empty() ? std::nullopt : std::optional<InputRec>(inputs.back());
    };
    const auto input_after = [&](size_t n) -> std::optional<InputRec> {
        pump_until([&] { return input_count() > n; }, Clock::now() + std::chrono::seconds(60));
        settle(200);
        return input_count() > n ? last_input() : std::nullopt;
    };
    const auto stats_of = [&] { return w->renderer()->input_stats(); };
    // a frame's time from the event to the present (the canvas when it was not presented)
    const auto frame_ms = [](const FrameTimes& f) {
        const auto end = f.presented > f.event ? f.presented : f.canvas > f.event ? f.canvas : f.rendered;
        return ms_of(end - f.event);
    };
    const auto card_of = [&](uint64_t key) -> const CardImage* {
        for (const CardImage& c : cards)
            if (c.key == key) return &c;
        return nullptr;
    };
    const auto post_card = [&](const RenderSettings& st, uint64_t key) {
        Job j;
        j.kind = JobKind::Card;
        j.generation = w->generation();
        j.settings = st;
        j.card_w = 300, j.card_h = 200, j.card_key = key;
        w->renderer()->post(std::move(j));
    };
    const auto card_wait = [&](const RenderSettings& st, uint64_t key) -> const CardImage* {
        post_card(st, key);
        pump_until([&] { return card_of(key) != nullptr; }, Clock::now() + std::chrono::seconds(60));
        return card_of(key);
    };
    const auto restart = [&]() -> bool {
        w->edits()->flush();
        settle(300);
        if (!close()) return false;
        return start(/*create=*/false).empty();
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-transform: " + up, o.report);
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
    size_t ia = 0, ib = 1;   // the catalog sorts by name
    for (size_t i = 0; i < 2; ++i) (w->source().photos[i].path.filename() == pa.filename() ? ia : ib) = i;
    const PhotoRef PA = w->source().photos[ia], PB = w->source().photos[ib];
    const auto films_it = [&] {
        const auto& films = P().profiles().films;
        return std::find_if(films.begin(), films.end(), [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
    };

    // ---- cards_during_drag (C1): the stall plan 20 left. A card job of the open photo while a warp Drag series is on screen.
    open_at(ia);
    wait_idle();
    const RenderSettings base_a = w->settings();

    // --pictures <dir>: the window picture, no checks: the Transform section with a few rows set so the sliders show values
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const QString file = QString::fromStdWString((o.pictures / (L"2026-12-10_transform_panel-" + widen(tag) + L".png")).wstring());
        const double dpr = w->devicePixelRatioF();
        RenderSettings g = w->settings();
        g.transform.vertical = -20;
        g.transform.rotate = 2.5;
        g.transform.scale = 110;
        g.transform.x_offset = 10;
        change(g, "transform_vertical", false);
        P().ensureWidgetVisible(P().control_widget("transform_constrain"));
        P().verticalScrollBar()->setValue(P().control_widget("transform_upright")->mapTo(P().widget(), QPoint(0, 0)).y() - 70);   // the section's header on top
        wait_idle();
        wait_zoom_text_gone(*w);
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
        const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool ok = got && window_image(*w, dpr, &*frame).save(file);
        print_line(std::string("selftest-transform: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }
    {
        why.clear();
        const auto it = films_it();
        if (it == P().profiles().films.end()) {
            note("film", false);
        } else {
            struct Run {
                double max_ms = 0;
                uint64_t deferred = 0;
                bool after_ok = false;
            };
            uint64_t key_seed = 0x7e57'2000;
            const auto series = [&](bool defer) {
                Run r;
                w->renderer()->set_defer_cards_for_test(defer);
                const uint64_t d0 = stats_of().deferred_cards;
                const size_t from = seen.size();
                RenderSettings g = base_a;
                for (int v = 90; v >= 0; v -= 10) {
                    g.lens.distortion = v;
                    if (v != 90) post_card(film_pick(g, *it, P().profiles()), ++key_seed);   // asked in the series, as a pump of the window's after a let-go
                    drag_one(g, "lens_distortion");
                }
                // the let-go: a card asked right before the Release (which waits 150 ms), the card's settings the Release's
                RenderSettings fin = g;
                post_card(film_pick(fin, *it, P().profiles()), ++key_seed);
                const auto t = Clock::now();
                change(fin, "lens_distortion", false);
                release_after(t);
                wait_idle();
                for (size_t i = from; i < seen.size(); ++i)
                    if (seen[i].kind == JobKind::Drag) r.max_ms = std::max(r.max_ms, frame_ms(seen[i]));
                r.deferred = stats_of().deferred_cards - d0;
                const uint64_t last = ++key_seed;
                const CardImage* c = card_wait(film_pick(fin, *it, P().profiles()), last);   // after the Release: made, not failed
                r.after_ok = c && !c->failed && c->width == 300;
                set_release(base_a, "lens_distortion");   // Distortion 100 again for the next series
                return r;
            };
            const Run before = series(false);   // the code of before the fix (the deferral off)
            const Run after = series(true);
            line += std::format(" cards_during_drag_before_ms={:.1f} cards_during_drag_after_ms={:.1f} deferred_before={} deferred_after={}", before.max_ms,
                                after.max_ms, before.deferred, after.deferred);
            note("max_ms", after.max_ms <= 100.0);   // 50 until 2026-12-29: a Drag frame is not half size any more (about 62 ms)
            note("deferred", after.deferred >= 1 && before.deferred == 0);
            note("card_after_release", after.after_ok && before.after_ok);
        }
        w->renderer()->set_defer_cards_for_test(true);
        check("cards_during_drag", why.empty(), why);
    }

    // ---- first_frame (T4): N with no transform: the first Vertical Drag frame builds lens_src_, once
    open_at(ib);
    wait_idle();
    const RenderSettings base_b = w->settings();
    {
        why.clear();
        note("b_open", w->photo() == PB.path);
        const RenderThread::InputStats s0 = stats_of();
        note("no_src_before", s0.lens_src_px == 0);
        RenderSettings g = base_b;
        g.transform = tf;
        g.transform.vertical = tf.vertical / 3;
        drag_one(g);
        const std::optional<FrameTimes> f = last_drag();
        const RenderThread::InputStats s1 = stats_of();
        line += std::format(" first_frame_ms={:.1f} first_frame_render_ms={:.1f} lens_src_builds={}", f ? frame_ms(*f) : -1.0, f ? ms_of(f->rendered - f->start) : -1.0,
                            s1.lens_src_builds - s0.lens_src_builds);
        note("built_once", s1.lens_src_builds == s0.lens_src_builds + 1 && s1.lens_src_px > 0);
        g.transform.vertical = tf.vertical * 2 / 3;
        drag_one(g);
        note("not_again", stats_of().lens_src_builds == s1.lens_src_builds);
        note("full_kept", stats_of().full == s0.full);
        set_release(base_b);   // back to no transform: lens_src_ is freed
        note("freed", stats_of().lens_src_px == 0);
        check("first_frame", why.empty(), why);
    }

    // ---- open_transformed: the full input through the transform, bit for bit
    {
        why.clear();
        const raw::LinearImage& img = w->decode()->image;
        RenderSettings g = base_b;
        g.transform = tf;
        size_t n = input_count();
        set_release(g);
        const std::optional<InputRec> in = input_after(n);
        const std::vector<float> ref =
            raw::with_samples(img, [&](auto s) { return apply_lens_geometry(s, img.width, img.height, nullptr, Geometry{}, tf); });
        note("n_bits", in && in->w == img.width && in->h == img.height && in->hash == fnv(ref));
        n = input_count();
        set_release(base_b);
        const std::optional<InputRec> off = input_after(n);
        note("off_bits", off && off->hash == fnv(raw::aces_floats(img)));   // the path of before plan 21 (set_input_codes)
        check("open_transformed", why.empty(), why);
    }
    {   // the same with the lens: one resample
        why.clear();
        open_at(ia);
        wait_idle();
        const raw::LinearImage& img = w->decode()->image;
        const std::optional<LensMap> map = lens_map(img.lens, base_a.lens, img.width, img.height);
        note("map", map.has_value());
        if (map) {
            RenderSettings g = base_a;
            g.transform = tf;
            const size_t n = input_count();
            set_release(g);
            const std::optional<InputRec> in = input_after(n);
            const std::vector<float> ref =
                raw::with_samples(img, [&](auto s) { return apply_lens_geometry(s, img.width, img.height, &*map, Geometry{}, tf); });
            note("sony_bits", in && in->hash == fnv(ref));
            set_release(base_a);
        }
        check("open_transformed_lens", why.empty(), why);
    }

    // ---- release_exact + drag_lite + preview_back, on N: Vertical 0 -> -30 in four Drag frames and a Release; with Constrain too
    open_at(ib);
    wait_idle();
    {
        why.clear();
        const PxSize ps{w->photo_size().width(), w->photo_size().height()};
        const uint64_t h0 = canvas_hash();
        const size_t steps0 = w->history().steps();
        for (const bool constrain : {false, true}) {
            const std::string tag = constrain ? "constrain_" : "";
            const auto fit = [&](RenderSettings g) {   // as the window does: the crop follows the transform
                if (constrain) g.geometry = constrain_crop(g.geometry, g.transform, ps.w, ps.h);
                return g;
            };
            RenderSettings g = base_b;
            g.transform = tf;
            g.transform.constrain = constrain;
            // an exposure Drag frame first: the preview made from the full input (the size drag_lite compares)
            RenderSettings e = base_b;
            e.exposure_ev = 0.001;
            drag_one(e);
            const std::optional<FrameTimes> pre = last_drag();
            set_release(base_b);
            const RenderThread::InputStats s0 = stats_of();
            for (const double v : {0.25, 0.5, 0.75, 1.0}) {
                RenderSettings d = g;
                d.transform.vertical = tf.vertical * v;
                drag_one(fit(d));
            }
            const RenderThread::InputStats s1 = stats_of();
            note((tag + "approx_frames").c_str(), s1.lens_frames >= s0.lens_frames + 3);
            note((tag + "full_kept").c_str(), s1.full == s0.full);
            const std::optional<FrameTimes> mid = last_drag();
            if (!constrain) {
                const int lite = mid ? std::max(mid->width, mid->height) : 0, normal = pre ? std::max(pre->width, pre->height) : 0;
                const bool ok = lite > 0 && lite == normal;
                check("drag_lite", ok, ok ? "" : std::format("{}_vs_{}", lite, normal));
            }
            const RenderSettings fin = fit(g);
            set_release(fin);
            note((tag + "release_makes_full").c_str(), stats_of().full == s1.full + 1);
            const uint64_t h1 = canvas_hash();
            note((tag + "steps").c_str(), w->history().steps() == steps0 + 1 && w->settings().transform.vertical == tf.vertical);
            if (!constrain) {   // preview_back: the exposure's frames after the transform's make no input
                const RenderThread::InputStats b0 = stats_of();
                for (const double v : {0.2, 0.4, 0.6}) {
                    RenderSettings x = fin;
                    x.exposure_ev = v;
                    drag_one(x);
                }
                set_release(fin);
                const RenderThread::InputStats b1 = stats_of();
                note("back_no_input", b1.full == b0.full && b1.preview == b0.preview);
                note("back_canvas", canvas_hash(h1) == h1);
            }
            unfocus();   // undo and redo
            auto t2 = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(t2);
            wait_idle();
            note((tag + "undo_canvas").c_str(), w->history().position() == steps0 && canvas_hash(h0) == h0);
            t2 = Clock::now();
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(t2);
            wait_idle();
            note((tag + "redo_canvas").c_str(), canvas_hash(h1) == h1 && h1 != h0);
            // the same settings in a window opened new
            note((tag + "restart").c_str(), restart());
            if (w) {
                loaded();
                if (w->photo() != PB.path) open_at(ib);
                wait_idle();
                note((tag + "new_window_canvas").c_str(), canvas_hash(h1) == h1);
                note((tag + "new_window_settings").c_str(), w->settings().transform.vertical == tf.vertical);
                if (w->photo() != PB.path) open_at(ib);
                // back to none for the next variant (undo: the record's step)
                unfocus();
                const auto t3 = Clock::now();
                press(Qt::Key_Z, Qt::ControlModifier);
                release_after(t3);
                wait_idle();
                note((tag + "back").c_str(), canvas_hash(h0) == h0);
            }
            if (!w) break;
        }
        check("release_exact", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
    }
    open_at(ib);
    wait_idle();

    // ---- pick (Review Focus 1): the eyedropper on a grey patch of the transformed picture; an empty area is no step
    {
        why.clear();
        const raw::LinearImage& dec = w->decode()->image;
        const std::optional<Vec2> as_shot = w->adjustments().photo();
        RenderSettings g = base_b;
        g.transform = tf;
        set_release(g);
        if (!as_shot) {
            note("as_shot", false);
        } else {
            const std::vector<float> moved =
                raw::with_samples(dec, [&](auto s) { return apply_lens_geometry(s, dec.width, dec.height, nullptr, Geometry{}, tf); });
            const int radius = pick_radius(std::max(dec.width, dec.height));
            Vec2 best{dec.width / 2.0, dec.height / 2.0};   // the flattest, least coloured place of the transformed picture (a 17 x 17 grid)
            double score = 1e9;
            for (int j = 0; j < 17; ++j)
                for (int i = 0; i < 17; ++i) {
                    const Vec2 p{std::floor(dec.width * (0.05 + 0.9 * i / 16)) + 0.5, std::floor(dec.height * (0.05 + 0.9 * j / 16)) + 0.5};
                    const Vec3 m = patch_mean(moved, dec.width, dec.height, p, radius), m3 = patch_mean(moved, dec.width, dec.height, p, 3 * radius);
                    if (m[1] < 0.02 || m[1] > 0.6) continue;
                    const double d = std::max({std::abs(m[0] - m3[0]), std::abs(m[1] - m3[1]), std::abs(m[2] - m3[2])}) / m[1];
                    const double chroma = std::abs(m[0] / m[1] - 1) + std::abs(m[2] / m[1] - 1), s = (d < 0.02 ? 0 : d) + chroma;
                    if (s < score) score = s, best = p;
                }
            const QSize shown = w->shown_size(), cs = w->canvas()->device_size();
            const double dpr = w->canvas()->devicePixelRatioF();
            const int inset = int(std::lround(theme::kCanvasInset * dpr));
            const display::CanvasView c = display::fit_view(shown.width(), shown.height(), cs.width(), cs.height(), inset);
            // the point (frame px, continuous) -> the canvas widget's logical point
            const auto at = [&](double fx, double fy) { return QPointF((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr); };
            const auto click = [&](QPointF lp) {
                send_key(*w, Qt::Key_W);
                settle(60);
                for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent* e = mouse(w->canvas(), t, lp);
                    QCoreApplication::sendEvent(w->canvas(), e);
                    delete e;
                }
                settle(200);
                wait_idle();
            };
            const QPointF lp = at(best[0] * shown.width() / dec.width, best[1] * shown.height() / dec.height);
            const std::optional<PickPixel> px = pick_pixel(w->view(), std::floor(lp.x() * dpr), std::floor(lp.y() * dpr), shown.width(), shown.height(),
                                                           cs.width(), cs.height(), inset, shown.width(), shown.height());
            note("pixel", px.has_value());
            if (px) {
                const Vec2 click_in_dec{(px->x + 0.5) * dec.width / shown.width(), (px->y + 0.5) * dec.height / shown.height()};
                const Vec3 mean_t = patch_mean(moved, dec.width, dec.height, click_in_dec, radius);   // the transformed picture's place
                const Vec3 mean_raw = patch_mean_of(dec, click_in_dec, radius);                         // the decode at the click's own place: not the pick's
                const std::optional<CctDuv> tt = neutral_target(w->renderer()->baked(), *as_shot, mean_t), tr = neutral_target(w->renderer()->baked(), *as_shot, mean_raw);
                const size_t steps0 = w->history().steps();
                click(lp);
                const RenderSettings after = w->settings();
                note("one_step", w->history().steps() == steps0 + 1 && after.wb_custom);
                if (tt && tr) {
                    const Vec2 xa = cct_duv_to_xy(after.wb_temperature_k, after.wb_tint / kTintScale), xt = cct_duv_to_xy(tt->cct, tt->duv),
                               xr = cct_duv_to_xy(tr->cct, tr->duv);
                    const double dxy = std::hypot(xa[0] - xt[0], xa[1] - xt[1]), dxy_raw = std::hypot(xa[0] - xr[0], xa[1] - xr[1]);
                    line += std::format(" pick_dxy={:.2e} pick_dxy_untransformed={:.2e}", dxy, dxy_raw);
                    note("dxy", dxy <= 1e-3);
                    note("dxy_vs_untransformed", dxy_raw > 1e-4 && dxy < dxy_raw / 3);
                } else {
                    note("targets", false);
                }
                unfocus();
                press(Qt::Key_Z, Qt::ControlModifier);   // back to the start's white balance
                settle(300);
                wait_idle();
                // an empty area: a corner of the frame whose point leaves the photo
                const int pw = w->photo_size().width(), ph = w->photo_size().height();
                std::optional<QPointF> empty;
                for (const auto& [x, y] : {std::pair{0, 0}, std::pair{shown.width() - 1, 0}, std::pair{0, shown.height() - 1},
                                           std::pair{shown.width() - 1, shown.height() - 1}}) {
                    const Vec2 u = upright_point(pw, ph, w->settings().geometry, tf, x, y);
                    if (!std::isfinite(u[0]) || !std::isfinite(u[1]) || u[0] < 0 || u[1] < 0 || u[0] >= pw || u[1] >= ph) {
                        empty = at(x + 0.5, y + 0.5);
                        break;
                    }
                }
                note("empty_corner", empty.has_value());
                if (empty) {
                    const size_t before = w->history().steps();
                    click(*empty);
                    note("empty_no_step", w->history().steps() == before);
                    send_key(*w, Qt::Key_Escape);   // the eyedropper off
                    settle(100);
                }
            }
        }
        set_release(base_b);
        check("pick", why.empty(), why);
    }

    // ---- thumbs, cards, compare, export: through reduce_aces_warped
    {
        why.clear();
        const auto it = films_it();
        const raw::LinearImage& dec = w->decode()->image;   // N
        RenderSettings g = base_b;
        g.transform = tf;
        set_release(g);   // the full input holds the transform
        if (it == P().profiles().films.end()) {
            note("film", false);
        } else {
            const RenderSettings s = film_pick(w->settings(), *it, P().profiles());
            RenderSettings s_none = s;
            s_none.transform = Transform{};
            RenderSettings s_other = s;
            s_other.transform.vertical = tf.vertical / 2;
            auto reduced = std::make_shared<LoadedPhoto>();
            reduced->path = w->photo();
            reduced->source_long_side = std::max(dec.width, dec.height);
            std::optional<WarpedImage> wi = reduce_aces_warped(dec, ThumbCache::long_side(dec.width, dec.height), s.geometry, s.lens, s.transform);
            note("warped", wi.has_value() && wi->made.transform == s.transform);
            note("none_not_warped", !reduce_aces_warped(dec, ThumbCache::long_side(dec.width, dec.height), s.geometry, s.lens, Transform{}).has_value());   // N has no lens
            if (wi) {
                reduced->image = std::move(wi->image);
                reduced->warped = wi->made;
            }
            const auto post = [&](const RenderSettings& st, uint64_t key, bool from_open) {
                Job j;
                j.kind = JobKind::Thumb;
                j.settings = st;
                j.thumb_key = key;
                if (from_open) j.generation = w->generation();
                else j.photo = reduced, j.thumb_source_long_side = reduced->source_long_side;
                w->renderer()->post(std::move(j));
                pump_until([&] { return std::any_of(thumbs.begin(), thumbs.end(), [&](const ThumbImage& t) { return t.key == key; }); },
                           Clock::now() + std::chrono::seconds(60));
            };
            thumbs.clear();
            post(s, 0x7e57'3001, true);        // the open photo's route
            post(s, 0x7e57'3002, false);       // the reduced, warped copy
            post(s_none, 0x7e57'3003, true);   // the open route at another transform: made from the photo, not the input
            post(s_other, 0x7e57'3004, false);   // a copy made through another transform: refused
            const auto find = [&](uint64_t key) -> const ThumbImage* {
                for (const ThumbImage& t : thumbs)
                    if (t.key == key) return &t;
                return nullptr;
            };
            const ThumbImage *open = find(0x7e57'3001), *red = find(0x7e57'3002), *none = find(0x7e57'3003), *stale = find(0x7e57'3004);
            note("stale_refused", stale && stale->failed);
            if (open && red && none && !open->failed && !red->failed && !none->failed && open->width == red->width && open->height == red->height) {
                const double d_route = mean_abs_bytes(open->bgra, red->bgra), d_none = mean_abs_bytes(open->bgra, none->bgra);
                line += std::format(" thumb_route_diff={:.3f} thumb_transform_effect={:.3f}", d_route, d_none);
                note("transform_moves_thumb", d_none > 0.05);
                note("routes_near", d_route < 0.9 * d_none);
            } else {
                note("answers", false);
            }
            // cards: the input holds the transform: the card is made from it; another transform: made exactly from the photo
            const CardImage* same = card_wait(s, 0x7e57'4001);
            const CardImage* other = card_wait(s_none, 0x7e57'4002);
            note("card_input_transform", same && !same->failed && same->width == 300);
            note("card_other_transform", other && !other->failed && other->width == 300);
            if (same && other && same->bgra.size() == other->bgra.size()) {
                size_t differ = 0;
                for (size_t i = 0; i < same->bgra.size(); ++i) differ += same->bgra[i] != other->bgra[i];
                note("card_transform_moves", differ > 0);
            }
            // compare: the decode of a Compare cell is this function (MainWindow::pump_compare) and the film thumbnails' (make_film)
            {
                const std::optional<WarpedImage> c = reduce_aces_warped(dec, 404, s.geometry, s.lens, s.transform);
                note("compare_warped", c && c->made.transform == s.transform && c->made.geometry == s.geometry);
            }
        }
        {   // export: the file is the full render of the transformed photo (mean |file - screen| <= 0.5 code)
            {
                std::lock_guard lk(mu);
                keep_px = true;
                kept_px.clear();
            }
            RenderSettings sx = base_b;
            sx.transform = tf;
            sx.exposure_ev = 0.3;   // another render than the screen's, so the full output is made again
            set_release(sx);
            std::vector<float> ref;
            {
                std::lock_guard lk(mu);
                keep_px = false;
                ref = std::move(kept_px);
                kept_px = {};
            }
            RenderSettings other = sx;
            other.exposure_ev += 0.5;
            set_release(other);
            exported.reset();
            const fs::path file = parent / (stem + L"-transform.tif");
            w->export_to(file, true, 100, sx, true, ExportSpace::sRGB);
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
            line += std::format(" export_mean_abs={:.4f}", mean);
            note("export", mean <= 0.5);
        }
        set_release(base_b);
        check("thumbs_cards_compare_export", why.empty(), why);
    }

    // ---- before_split: the split's left side is the right's frame (the input's transform)
    {
        why.clear();
        const std::optional<NavImage> flat_none = capture();
        RenderSettings g = base_b;
        g.transform = tf;
        set_release(g);
        const std::optional<NavImage> flat = capture();   // the screen without the split, transformed
        send_key(*w, Qt::Key_Y);
        settle(200);
        wait_idle();
        const std::optional<NavImage> split = capture();
        if (flat_none && flat && split && split->width == flat->width && split->height == flat->height) {
            const int x1 = flat->width / 4;
            const double d_flat = mean_abs(*split, *flat, 0, x1), d_none = mean_abs(*split, *flat_none, 0, x1);
            line += std::format(" split_left_vs_right_frame={:.3f} split_left_vs_untransformed_frame={:.3f}", d_flat, d_none);
            note("left_is_right_frame", d_flat < 0.75 * d_none);
            note("split_on", w->view_marks().split);
        } else {
            note("pictures", false);
        }
        send_key(*w, Qt::Key_Y);
        settle(100);
        set_release(base_b);
        check("before_split", why.empty(), why);
    }

    // ---- memory (T7, T8) and open_ms (S5): N opened on a record with the transform and without it, new windows
    {
        why.clear();
        double peak_on = 0, peak_off = 0, open_on_ms = 0;
        size_t src_on = 0;
        RenderSettings g = base_b;
        g.transform = tf;
        change(g, "transform_vertical", false);
        wait_idle();
        const bool r1 = restart();
        note("restart_on", r1);
        if (r1) {
            loaded();
            const auto t0 = Clock::now();
            if (w->photo() != PB.path) open_at(ib);
            wait_idle();
            // the open's time: the Load's frame (the photo open since the restart is the last one opened)
            const uint64_t gen = w->generation();
            for (const FrameTimes& f : seen)
                if (f.generation == gen && f.kind == JobKind::Load) open_on_ms = ms_of((f.presented > f.start ? f.presented : f.rendered) - f.start);
            (void)t0;
            peak_on = w->renderer()->gpu_stats().device_peak_mib;
            src_on = stats_of().lens_src_px;
            note("transform_kept", w->settings().transform.acts());
            note("lens_src_on", src_on > 0);
            set_release(base_b);   // the transform back to none
            note("lens_src_freed_by_reset", stats_of().lens_src_px == 0);
            const bool r2 = restart();
            note("restart_off", r2);
            if (r2) {
                loaded();
                if (w->photo() != PB.path) open_at(ib);
                wait_idle();
                peak_off = w->renderer()->gpu_stats().device_peak_mib;
                note("transform_off", !w->settings().transform.acts());
                line += std::format(" device_peak_on_mib={:.2f} device_peak_off_mib={:.2f} lens_src_px={} open_frame_ms={:.1f}", peak_on, peak_off, src_on, open_on_ms);
                note("device_peak_same", std::abs(peak_on - peak_off) <= 0.5 && peak_on > 0);
                note("lens_src_off", stats_of().lens_src_px == 0);
                // the transform on again: lens_src_ is made at the idle step; Reset to Transform{} frees it (the Reset line above did the same)
                RenderSettings g2 = base_b;
                g2.transform = tf;
                set_release(g2);
                note("src_again", stats_of().lens_src_px > 0);
                set_release(base_b);
                note("src_freed_again", stats_of().lens_src_px == 0);
            }
        }
        check("memory", why.empty(), why);
        line += std::format(" peak_working_set_mib={:.1f}", peak_working_set_mib());
    }

    // ==== the panel's lines (plan 21 task 4, P21-R7, R8, R15, R16, Review Focus 1, 3, 5, 7): a fresh record of a, the real window and Qt events. S[k] is a's settings
    // after step k.
    why.clear();
    const fs::path a_file = w->edits()->dir() / (photo_key(PA) + ".json");
    const fs::path b_file = w->edits()->dir() / (photo_key(PB) + ".json");
    const fs::path pic = o.photos.empty() ? fs::path() : normal_path(o.photos[0]);   // a picture file (JPEG, TIFF, ...): the copy_paste line's second target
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
            note("fresh_record", w->history().steps() == 0 && w->settings().transform == Transform{});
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
    const std::optional<Full> load0 = [&]() -> std::optional<Full> {   // a's open: the last Load there is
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
    const auto drag_row = [&](SliderRow* r, double to_t, int n = 6) {   // a slider thumb pressed where it is, moved in n steps to t and let go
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
    const auto chips_of = [&] {   // the row's chips in order (Chip has no Q_OBJECT: the row's QToolButtons are all Chips)
        QList<Chip*> r;
        for (QToolButton* b : P().control_widget("transform_upright")->findChildren<QToolButton*>()) r.push_back(static_cast<Chip*>(b));
        return r;
    };
    const auto press_upright = [&](int chip) {   // a chip, 0..5 = int(Upright) (Guided is 2): one step "transform_upright"
        const QList<Chip*> chips = chips_of();
        if (chip >= chips.size()) return note("upright_chip", false);
        P().ensureWidgetVisible(chips[chip]);
        const auto t = Clock::now();
        chips[chip]->click();
        release_after(t);
        return stepped("transform_upright", "transform_upright");
    };
    const auto click_reset = [&](const char* group) {   // a section's ↺: one step "<group>_reset"
        auto* btn = qobject_cast<QToolButton*>(P().reset_widget(group));
        if (!btn || !btn->isEnabled()) return note(group, false);
        const auto t = Clock::now();
        btn->click();
        release_after(t);
        const std::string id = std::string(group) + "_reset";
        return stepped(id.c_str(), id);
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
    const auto name_of = [&](size_t k) { return w->history_list()->text(k + 1); };
    const auto geo_near = [](const Geometry& a, const Geometry& b) {
        return a.turn == b.turn && a.mirror == b.mirror && std::abs(a.angle - b.angle) < 1e-9 && std::abs(a.cx - b.cx) < 1e-9 && std::abs(a.cy - b.cy) < 1e-9 &&
               std::abs(a.w - b.w) < 1e-9 && std::abs(a.h - b.h) < 1e-9;
    };
    // the crop box lies inside the transformed picture: Constrain Crop's rule leaves it as it is
    const auto fits_picture = [&](const RenderSettings& s) {
        const QSize p = w->photo_size();
        return geo_near(constrain_crop(s.geometry, s.transform, p.width(), p.height()), s.geometry);
    };
    const char* const kTf[] = {"transform_vertical", "transform_horizontal", "transform_rotate", "transform_aspect", "transform_scale", "transform_x_offset", "transform_y_offset"};
    const wchar_t* const kTfEn[] = {L"Vertical", L"Horizontal", L"Rotate", L"Aspect", L"Scale", L"X Offset", L"Y Offset"};
    const wchar_t* const kTfKo[] = {L"세로 원근", L"가로 원근", L"회전", L"종횡비", L"크기", L"X 오프셋", L"Y 오프셋"};

    // ---- rows: the section after Lens Corrections, the nine rows in order, its ↺, the words in both languages, live with film None
    why.clear();
    {
        const auto y_of = [&](std::string_view id) {
            QWidget* r = P().control_widget(id);
            return r ? r->mapTo(P().widget(), QPoint(0, 0)).y() : -1;
        };
        const char* const order[] = {"lens_vignetting", "transform_upright", "transform_vertical", "transform_horizontal", "transform_rotate", "transform_aspect",
                                     "transform_scale", "transform_x_offset", "transform_y_offset", "transform_constrain", "exposure_ev"};
        bool ordered = true;
        for (size_t i = 0; i + 1 < std::size(order); ++i) ordered = ordered && y_of(order[i]) >= 0 && y_of(order[i]) < y_of(order[i + 1]);
        note("after_lens_before_exposure", ordered);
        note("transform_reset_button", qobject_cast<QToolButton*>(P().reset_widget("transform")) != nullptr);
        bool live = w->settings().film.empty();
        for (const char* id : order)
            if (std::string_view(id).starts_with("transform_")) live = live && P().control_widget(id) && P().control_widget(id)->isEnabled();
        note("live_with_film_none", live);
        note("six_chips", chips_of().size() == 6);
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            const std::string tag = l == Lang::En ? "_en" : "_ko";
            for (size_t i = 0; i < std::size(kTf); ++i) {
                auto* sl = static_cast<SliderRow*>(P().control_widget(kTf[i]));
                note((std::string(kTf[i]) + tag).c_str(), sl && !sl->name_layout().elided && tr(sl->control().label, l) == (l == Lang::En ? kTfEn[i] : kTfKo[i]));
            }
            QWidget* upright = P().control_widget("transform_upright");
            bool name = false;
            int name_right = 0;
            for (QLabel* lab : upright->findChildren<QLabel*>())
                if (lab->text() == QString::fromStdWString(l == Lang::En ? L"Upright" : L"업라이트")) name = true, name_right = lab->geometry().right();
            const QList<Chip*> chips = chips_of();
            const wchar_t* const words_en[6] = {L"Off", L"Auto", L"Guided", L"Level", L"Vertical", L"Full"};   // plan 21b: int(Upright)
            const wchar_t* const words_ko[6] = {L"끔", L"자동", L"안내선", L"수평", L"세로", L"전체"};
            bool words = chips.size() == 6;
            for (int b = 0; b < chips.size() && b < 6; ++b) words = words && chips[b]->text() == QString::fromStdWString(l == Lang::En ? words_en[b] : words_ko[b]);
            note(("upright" + tag).c_str(), name && words);
            bool clear = chips.size() == 6;   // plan 21b (P21b-R9): the six chips are two lines of three, none over the name column or past the row
            for (int b = 0; b < chips.size(); ++b)
                clear = clear && chips[b]->geometry().left() > name_right && chips[b]->geometry().right() < upright->width() && chips[b]->geometry().top() >= (b / 3) * theme::kChipRow &&
                        chips[b]->geometry().bottom() < (b / 3 + 1) * theme::kChipRow;
            note(("upright_clear" + tag).c_str(), clear);
            QCheckBox* sw = switch_of("transform_constrain");
            note(("constrain" + tag).c_str(), sw && sw->text() == QString::fromStdWString(l == Lang::En ? L"Constrain Crop" : L"자르기 제한"));
            note(("title" + tag).c_str(), tr(Str::SecTransform, l) == (l == Lang::En ? L"Transform" : L"변형"));
        }
        set_language(was);
        P().retranslate();
        check("rows", why.empty(), why);
    }

    // ---- steps: Upright, the seven sliders and Constrain Crop are one step each with their names; Up three times: one step; a double-click on the value box: one step
    why.clear();
    {
        w->set_alt_for_test(false);   // the keyboard's own Alt is not asked
        std::string bad;
        press_upright(2);
        note("upright_name", name_of(S.size() - 2) == L"Upright Guided");
        note("upright_on", w->settings().transform.upright == Upright::Guided && chips_of()[2]->on() && !chips_of()[0]->on());
        for (const char* id : kTf) {
            SliderRow* row = row_of(id);
            if (!row) {
                bad += std::string(id) + "(no row) ";
                continue;
            }
            P().ensureWidgetVisible(row);
            const bool held = drag_row(row, target_t(row));
            if (!held) bad += std::string(id) + "(not held) ";
            const double v = get_value(w->settings(), id, xy0);
            const size_t k = S.size() - 1;
            const bool ok = stepped(id, id);
            const std::wstring want = std::wstring(tr(find_control(id)->label)) + L" " + value_text(*find_control(id), v);
            if ((ok ? name_of(k) : std::wstring()) != want) bad += std::string(id) + "(name) ";
            set_language(Lang::Ko);
            if (step_label(id, S.back(), xy0, P().profiles()) != std::wstring(tr(find_control(id)->label)) + L" " + value_text(*find_control(id), v)) bad += std::string(id) + "(ko) ";
            set_language(Lang::En);
            if (v == find_control(id)->def) bad += std::string(id) + "(no change) ";
        }
        note("seven_sliders", bad.empty());
        if (!bad.empty()) why += "[" + bad + "]";
        press_switch("transform_constrain");
        note("constrain_name", name_of(S.size() - 2) == L"Constrain Crop On");
        note("constrain_on", w->settings().transform.constrain && switch_of("transform_constrain")->isChecked());
        // Up three times 100 ms apart: one step, three more
        SliderRow* vert = row_of("transform_vertical");
        const double v0 = w->settings().transform.vertical;
        vert->setFocus();
        auto t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(vert, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("nudges", "transform_vertical");
        note("nudged", w->settings().transform.vertical == v0 + 3);
        // a double-click on the value box of X Offset (off its default): one step, back to 0
        SliderRow* xo = row_of("transform_x_offset");
        note("x_offset_off_default", w->settings().transform.x_offset != 0);
        const QPointF p = xo->value_rect().center();
        t = Clock::now();
        send(xo, mouse(xo, QEvent::MouseButtonPress, p));
        send(xo, mouse(xo, QEvent::MouseButtonRelease, p));
        send(xo, mouse(xo, QEvent::MouseButtonDblClick, p));
        send(xo, mouse(xo, QEvent::MouseButtonRelease, p));
        release_after(t);
        stepped("double_click", "transform_x_offset");
        note("default", w->settings().transform.x_offset == 0 && !xo->editor());
        check("steps", why.empty(), why);
    }

    // ---- constrain_step (P21-R7): with Constrain Crop on, a Vertical drag is one step that also moves the crop; undo takes both back; turning it on shrinks the crop in its
    // own step; turning it off leaves the crop
    why.clear();
    {
        click_reset("transform");
        click_reset("crop");
        note("clean_start", w->settings().transform == Transform{} && w->settings().geometry == Geometry{});
        SliderRow* vert = row_of("transform_vertical");
        P().ensureWidgetVisible(vert);
        drag_row(vert, 0.4);   // Vertical -20 with Constrain Crop off: the crop stays
        stepped("vertical_off", "transform_vertical");
        note("crop_kept_while_off", w->settings().geometry == Geometry{} && !w->settings().transform.constrain && w->settings().transform.vertical == -20);
        press_switch("transform_constrain");
        const RenderSettings on_step = S.back();
        note("on_shrinks_crop", on_step.transform.constrain && S[S.size() - 2].geometry == Geometry{} && on_step.geometry.w < 1 && on_step.geometry.h < 1 && fits_picture(on_step));
        drag_row(vert, 0.2);   // Vertical -60: one step that moves the crop too
        const RenderSettings drag_step = w->settings();
        stepped("vertical_on", "transform_vertical");
        note("drag_moves_crop", drag_step.transform.vertical == -60 && drag_step.geometry.w < on_step.geometry.w && fits_picture(drag_step));
        std::optional<Full> f;
        std::string pos_why;
        note("undo_both", move_to(Qt::Key_Z, S.size() - 2, f, pos_why) && w->settings() == on_step && w->settings().geometry == on_step.geometry);
        note("redo_both", move_to(Qt::Key_Y, S.size() - 1, f, pos_why) && w->settings() == drag_step);
        press_switch("transform_constrain");   // off: the crop is left as it is
        note("off_keeps_crop", !w->settings().transform.constrain && w->settings().geometry == drag_step.geometry && name_of(S.size() - 2) == L"Constrain Crop Off");
        click_reset("crop");   // the whole frame again, Vertical -60 with Constrain off: turning it on is the step that shrinks the crop
        press_switch("transform_constrain");
        note("on_again_shrinks", S.back().geometry.w < 1 && fits_picture(S.back()) && S[S.size() - 2].geometry == Geometry{});
        if (!pos_why.empty()) why += pos_why;
        check("constrain_step", why.empty(), why);
    }

    // ---- constrain_ratchet (final review I1): with Constrain Crop on, one Vertical drag out to -80 and back to -10 fits from the crop the drag started with: the committed
    // crop is a fresh fit at -10, bigger than the -80 frame's, and its centre (covered by the picture) did not move
    why.clear();
    {
        click_reset("transform");
        click_reset("crop");
        press_switch("transform_constrain");
        RenderSettings own = w->settings();
        own.geometry.w = own.geometry.h = 0.8;   // the user's own crop: off centre, inside the frame
        own.geometry.cx = 0.55;
        own.geometry.cy = 0.5;
        set_release(own, "crop");
        stepped("own_crop", "crop");
        note("constrain_on", w->settings().transform.constrain);
        const Geometry start = w->settings().geometry;
        const PxSize ps{w->photo_size().width(), w->photo_size().height()};
        SliderRow* vert = row_of("transform_vertical");
        P().ensureWidgetVisible(vert);
        const double t0 = slider_t(vert->control(), vert->value());
        const auto t = Clock::now();
        send(vert, mouse(vert, QEvent::MouseButtonPress, vert->point_at(t0)));
        for (int i = 1; i <= 4; ++i) {
            send(vert, mouse(vert, QEvent::MouseMove, vert->point_at(t0 + (0.1 - t0) * i / 4)));   // out to -80
            settle(10);
        }
        const Geometry at_far = w->settings().geometry;
        const double far_v = w->settings().transform.vertical;
        for (int i = 1; i <= 4; ++i) {
            send(vert, mouse(vert, QEvent::MouseMove, vert->point_at(0.1 + (0.45 - 0.1) * i / 4)));   // back to -10
            settle(10);
        }
        const Geometry at_near = w->settings().geometry;
        send(vert, mouse(vert, QEvent::MouseButtonRelease, vert->point_at(0.45)));
        release_after(t);
        const RenderSettings done = w->settings();
        note("far", far_v < -60 && at_far.w < start.w);
        note("near_bigger", at_near.w > at_far.w && at_near.h > at_far.h);   // the ratchet kept the -80 size
        note("committed_fresh", geo_near(done.geometry, constrain_crop(start, done.transform, ps.w, ps.h)) && geo_near(done.geometry, at_near));
        note("centre_kept", done.geometry.cx == start.cx && done.geometry.cy == start.cy && at_far.cx == start.cx && at_far.cy == start.cy);
        stepped("ratchet", "transform_vertical");
        if (!why.empty()) why += std::format("[far {:.1f} w {:.4f} near w {:.4f} done w {:.4f} v {:.1f}]", far_v, at_far.w, at_near.w, done.geometry.w, done.transform.vertical);
        check("constrain_ratchet", why.empty(), why);
    }

    // ---- upright_resets (P21-R8): a photo with a crop angle, a mirror and Vertical: Guided is one step that puts the crop (not the turn and mirror) and the seven sliders
    // back to their defaults; Off back changes nothing else; Alt keeps all
    why.clear();
    {
        w->set_alt_for_test(false);
        click_reset("crop");
        SliderRow* vert = row_of("transform_vertical");
        if (w->settings().transform.vertical == 0) {
            P().ensureWidgetVisible(vert);
            drag_row(vert, 0.3);
            stepped("vertical", "transform_vertical");
        }
        {
            SliderRow* angle = P().slider("crop_angle");
            const auto t = Clock::now();
            angle->on_value(4.0, true, false);
            settle(60);
            angle->on_value(4.0, false, false);
            settle(200);
            release_after(t);
            wait_idle();
            stepped("crop_angle", "crop_angle");
        }
        {
            const auto t = Clock::now();
            w->action(Act::FlipHorizontal)->trigger();
            release_after(t);
            wait_idle();
            stepped("flip", "flip_horizontal");
        }
        const RenderSettings before = w->settings();
        note("before_state", std::abs(before.geometry.angle) == 4 && before.geometry.mirror && before.transform.vertical != 0 && before.transform.upright == Upright::Off);
        press_upright(2);
        const RenderSettings guided = w->settings();
        Transform want_t;
        want_t.upright = Upright::Guided;
        want_t.constrain = before.transform.constrain;
        note("reset_step", guided.transform == want_t && guided.geometry == Geometry{before.geometry.turn, before.geometry.mirror} && guided.geometry.mirror &&
                               guided.lens == before.lens && guided.exposure_ev == before.exposure_ev);
        std::optional<Full> f;
        std::string pos_why;
        note("undo_restores", move_to(Qt::Key_Z, S.size() - 2, f, pos_why) && w->settings() == before);
        note("redo_resets", move_to(Qt::Key_Y, S.size() - 1, f, pos_why) && w->settings() == guided);
        // back to Off: nothing else is undone
        P().ensureWidgetVisible(vert);
        drag_row(vert, 0.7);
        stepped("vertical_again", "transform_vertical");
        const RenderSettings with_v = w->settings();
        press_upright(0);
        RenderSettings want_off = with_v;
        want_off.transform.upright = Upright::Off;
        note("off_changes_only_upright", w->settings() == want_off && w->settings().transform.vertical != 0);
        // Alt: the crop and the sliders stay
        w->set_alt_for_test(true);
        press_upright(2);
        RenderSettings want_alt = want_off;
        want_alt.transform.upright = Upright::Guided;
        note("alt_keeps", w->settings() == want_alt);
        w->set_alt_for_test(std::nullopt);
        press_upright(0);
        if (!pos_why.empty()) why += pos_why;
        check("upright_resets", why.empty(), why);
    }

    // ---- mixed: ten steps among the four transform controls and an exposure, a Distortion, a film and a crop angle (undo_ends walks all of them)
    why.clear();
    {
        step_row("transform_rotate");
        step_row("exposure_ev");
        step_row("lens_distortion");
        {   // a film change: the stock card's own change (film_pick), one step
            const auto it = std::find_if(P().profiles().films.begin(), P().profiles().films.end(), [&](const ProfileChoice& p) { return p.stock == "fujifilm_provia_100f"; });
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
        press_switch("transform_constrain");
        step_row("transform_horizontal");
        press_upright(2);
        step_row("transform_scale");
        press_switch("transform_constrain");
        press_upright(0);
        {
            SliderRow* angle = P().slider("crop_angle");
            const auto t = Clock::now();
            angle->on_value(-3.0, true, false);
            settle(60);
            angle->on_value(-3.0, false, false);
            settle(200);
            release_after(t);
            wait_idle();
            stepped("crop_angle", "crop_angle");
        }
        step_row("lens_distortion");
        bool four = ids.size() >= 10;   // all four transform controls are among the last twenty
        for (const char* id : {"transform_rotate", "transform_horizontal", "transform_scale", "transform_constrain", "transform_upright"})
            four = four && std::find(ids.end() - std::min<size_t>(20, ids.size()), ids.end(), std::string(id)) != ids.end();
        note("transform_four", four);
        check("mixed", why.empty(), why);
    }

    // ---- undo_ends (Review Focus 3): Ctrl+Z to the start and Ctrl+Y to the end, each position's settings and Release bytes, the same both ways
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

    // ---- restart: the window closed and a new one on the same catalog: the same History and settings, the new pipeline's render the same bytes; the record's version 16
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
        note("a_version", a_text.find("\"version\":" + std::to_string(kRecordVersion)) != std::string::npos && a_text.find("\"transform\"") != std::string::npos && kRecordVersion == 24);   // plan 29: records were version 22
        try {
            const nlohmann::json j = nlohmann::json::parse(a_text);
            note("a_json", j.value("version", 0) == kRecordVersion && j.at("start").contains("transform") && j.at("steps").size() == final_steps.size());
            bool one_deep = false;   // a transform step holds only its own key, one level deep
            for (const nlohmann::json& st : j.at("steps"))
                if (st.value("c", "") == "transform_horizontal")
                    one_deep = st.at("d").contains("transform") && st.at("d").at("transform").size() == 1 && st.at("d").at("transform").contains("horizontal");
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
            unfocus();
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            note("undo_after", final_pos >= 2 && H().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == [&] {
                     RenderSettings back = final_steps[final_pos - 2];
                     back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
                     return back;
                 }());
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
    // the Release's full render of one settings change (the floats the GPU thread read back)
    const auto render_of = [&](const RenderSettings& g, const char* control) {
        {
            std::lock_guard lk(mu);
            keep_px = true;
            kept_px.clear();
        }
        set_settings(g, control);
        std::lock_guard lk(mu);
        keep_px = false;
        std::vector<float> r = std::move(kept_px);
        kept_px = {};
        return r;
    };
    const auto settings_of = [&](const PhotoRef& p) {
        w->edits()->flush();
        const std::optional<PhotoRecord> r = w->edits()->load(p);
        return r ? current_settings(*r) : RenderSettings{};
    };

    // ---- identity_bits (Review Focus 7): Vertical dragged and put back to 0, Upright on Guided and back to Off: the canvas bytes and the film thumbnail key are the untouched photo's
    why.clear();
    {
        open_at(ib);
        wait_idle();
        const RenderSettings base = w->settings();
        const uint64_t h0 = canvas_hash();
        const std::string key0 = film_settings_text(base);
        S = {base};
        ids.clear();
        SliderRow* vert = row_of("transform_vertical");
        P().ensureWidgetVisible(vert);
        drag_row(vert, 0.3);
        stepped("vertical", "transform_vertical");
        note("moved", w->settings().transform.vertical != 0 && canvas_hash() != h0);
        const QPointF p = vert->value_rect().center();
        const auto t = Clock::now();
        send(vert, mouse(vert, QEvent::MouseButtonPress, p));
        send(vert, mouse(vert, QEvent::MouseButtonRelease, p));
        send(vert, mouse(vert, QEvent::MouseButtonDblClick, p));
        send(vert, mouse(vert, QEvent::MouseButtonRelease, p));
        release_after(t);
        stepped("zero", "transform_vertical");
        press_upright(2);
        press_upright(0);
        wait_idle();
        note("settings_same", w->settings() == base && w->settings().transform == Transform{});
        note("canvas_same", canvas_hash(h0) == h0);
        note("film_key_same", film_settings_text(w->settings()) == key0 &&
                                  film_key(1, w->settings(), false, "s", OutputGamut::Oklch) == film_key(1, base, false, "s", OutputGamut::Oklch));
        check("identity_bits", why.empty(), why);
    }

    // ---- orient_follows (Review Focus 1, P21-R6): Vertical -30 and X Offset 10 on N: Rotate Right is one step and its render is the one before turned a quarter clockwise (angle
    // 0: the same floats); two photos picked in the Library: one library step, its undo puts both transforms back
    why.clear();
    {
        const RenderSettings base = w->settings();
        RenderSettings g = base;
        g.transform.vertical = -30;
        g.transform.x_offset = 10;
        const std::vector<float> before = render_of(g, "transform_vertical");
        const int W = w->photo_size().width(), Hh = w->photo_size().height();
        const size_t steps0 = H().steps();
        const RenderSettings pre = w->settings();
        {
            std::lock_guard lk(mu);
            keep_px = true;
            kept_px.clear();
        }
        const auto t_rot = Clock::now();
        w->action(Act::RotateRight)->trigger();
        release_after(t_rot);
        wait_idle();
        std::vector<float> after;
        {
            std::lock_guard lk(mu);
            keep_px = false;
            after = std::move(kept_px);
            kept_px = {};
        }
        note("one_step", H().steps() == steps0 + 1 && H().step(steps0).control == "rotate_right" && w->settings().geometry.turn == 1);
        note("transform_moved", w->settings().transform == rotate_right(pre.transform) && !(w->settings().transform == pre.transform));
        double worst = -1;
        if (before.size() == size_t(W) * size_t(Hh) * 3 && after.size() == before.size()) {
            worst = 0;
            for (int y = 0; y < Hh; ++y)
                for (int x = 0; x < W; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float a = before[(size_t(y) * size_t(W) + size_t(x)) * 3 + size_t(c)];
                        const float b = after[(size_t(x) * size_t(Hh) + size_t(Hh - 1 - y)) * 3 + size_t(c)];   // (x, y) of W x H after a quarter turn clockwise: (H - 1 - y, x) of H x W
                        worst = std::max(worst, std::abs(double(a) - double(b)));
                    }
        }
        line += std::format(" orient_max_abs={:.3e} orient_px={}x{}", worst, W, Hh);
        note("turned_render_same", worst == 0);
        // the Library: both photos, one step
        w->edits()->flush();
        const RenderSettings a0 = settings_of(PA), b0 = settings_of(PB);
        note("a_has_transform", a0.transform.acts() && b0.transform.acts());
        w->set_mode(Mode::Grid);
        w->select_all();
        const uint64_t top0 = w->journal()->to_undo() ? w->journal()->to_undo()->id : 0;
        w->action(Act::RotateRight)->trigger();
        settle(300);
        w->edits()->flush();
        const LibraryGroup* grp = w->journal()->to_undo();
        note("one_group", grp && grp->kind == "orient" && grp->count == 2 && grp->id != top0);
        const RenderSettings a1 = settings_of(PA), b1 = settings_of(PB);
        note("both_turned", a1.transform == rotate_right(a0.transform) && b1.transform == rotate_right(b0.transform) && a1.geometry.turn == (a0.geometry.turn + 1) % 4 &&
                                b1.geometry.turn == (b0.geometry.turn + 1) % 4);
        press(Qt::Key_Z, Qt::ControlModifier);
        settle(200);
        w->edits()->flush();
        note("undo_both", settings_of(PA) == a0 && settings_of(PB) == b0);
        press(Qt::Key_Y, Qt::ControlModifier);
        settle(200);
        w->edits()->flush();
        note("redo_both", settings_of(PA) == a1 && settings_of(PB) == b1);
        press(Qt::Key_Z, Qt::ControlModifier);
        settle(200);
        w->edits()->flush();
        w->set_mode(Mode::Develop);
        settle(200);
        open_at(ia);
        wait_idle();
        open_at(ib);
        wait_idle();
        check("orient_follows", why.empty(), why);
    }

    // ---- follows (P21-R16): the transformed CC0: the Navigator is the canvas reduced, the pixel read is the render's pixel at that place, a click zoom keeps the pressed picture
    // point under the mouse, and Dehaze's light is the transformed input's
    why.clear();
    {
        open_at(ia);
        wait_idle();
        std::optional<NavImage> nav;
        w->on_navigator = [&](const NavImage& n) {
            if (n.generation == w->generation()) nav = n;
        };
        struct Shot {
            std::optional<FrameTimes> shown;
            std::optional<NavImage> nav, canvas;
            std::vector<float> px;
        };
        const auto take = [&](const RenderSettings& st) {   // the Release of st: its full render, the Navigator picture it made, the frame shown and the canvas
            Shot r;
            const auto t0 = Clock::now();
            nav.reset();
            const size_t steps_before = w->history().steps();
            r.px = render_of(st, "transform_vertical");
            line += std::format(" take[steps={}->{} px={} gen={}]", steps_before, w->history().steps(), r.px.size(), w->generation());
            pump_until([&] { return nav.has_value(); }, Clock::now() + std::chrono::seconds(20));
            settle(300);
            r.nav = nav;
            for (const FrameTimes& f : seen)
                if (f.kind == JobKind::Release && f.event >= t0 && f.width > 0) r.shown = f;   // the last Release since this take began (its copy in `seen` may precede its present)
            r.canvas = capture();
            size_t releases = 0, with_width = 0;
            for (const FrameTimes& f : seen)
                if (f.kind == JobKind::Release && f.event >= t0) ++releases, with_width += f.width > 0;
            line += std::format(" take_frames[releases={} with_size={} shown={} nav={}]", releases, with_width, r.shown.has_value(), r.nav.has_value());
            return r;
        };
        RenderSettings g = w->settings();
        line += std::format(" follows_start[pos={}/{} acts={} geometry_identity={}]", w->history().position(), w->history().steps(), g.transform.acts(), g.geometry.identity());
        g.geometry = Geometry{};
        g.transform = Transform{};
        g.transform.vertical = -10;
        (void)take(g);   // the first Release after a library undo is not the one the window shows: a warm-up, its result is not used
        g.transform = Transform{};
        const Shot none = take(g);   // the control: the same comparison on the picture without a transform
        g.transform.vertical = -30;
        const Shot moved = take(g);   // last: the screen shows it for the pixel reads and the click below
        const std::optional<FrameTimes>& shown = moved.shown;
        const std::optional<NavImage>& nav_img = moved.nav;
        const std::optional<NavImage>& cv = moved.canvas;
        const std::vector<float>& px = moved.px;
        if (!shown || !nav_img || !cv || px.empty() || !none.shown || !none.nav || !none.canvas) {
            note(shown ? "shown_ok" : "no_shown_frame", shown.has_value());
            note(nav_img ? "nav_ok" : "no_navigator", nav_img.has_value());
            note(cv ? "canvas_ok" : "no_canvas", cv.has_value());
            note(px.empty() ? "no_render_pixels" : "px_ok", !px.empty());
            note("control_ok", none.shown && none.nav && none.canvas);
            line += std::format(" control=[shown={} nav={} canvas={} px={}]", none.shown.has_value(), none.nav.has_value(), none.canvas.has_value(), none.px.size());
        } else {
            const double dpr = w->canvas()->devicePixelRatioF();
            const QSize cs = w->canvas()->device_size();
            const int inset = int(std::lround(theme::kCanvasInset * dpr));
            // (1) the Navigator is the canvas reduced: every Navigator pixel against the mean of the canvas pixels over its footprint on the picture (both through the same
            // monitor LUT); the control without a transform sets what the method itself leaves
            const auto nav_diff_of = [&](const Shot& sh) {
                const display::CanvasView c = display::fit_view(sh.shown->width, sh.shown->height, cs.width(), cs.height(), inset);
                const NavImage& nv = *sh.nav;
                const NavImage& cvi = *sh.canvas;
                double sum = 0;
                size_t n = 0;
                for (int ny = 0; ny < nv.height; ++ny)
                    for (int nx = 0; nx < nv.width; ++nx) {
                        const double dx0 = (double(nx) * sh.shown->width / nv.width - c.ox) / c.scale, dx1 = (double(nx + 1) * sh.shown->width / nv.width - c.ox) / c.scale;
                        const double dy0 = (double(ny) * sh.shown->height / nv.height - c.oy) / c.scale, dy1 = (double(ny + 1) * sh.shown->height / nv.height - c.oy) / c.scale;
                        const int x0 = std::max(0, int(std::ceil(dx0 - 0.5))), x1 = std::min(cvi.width - 1, int(std::floor(dx1 - 0.5)));
                        const int y0 = std::max(0, int(std::ceil(dy0 - 0.5))), y1 = std::min(cvi.height - 1, int(std::floor(dy1 - 0.5)));
                        if (x1 < x0 || y1 < y0) continue;
                        double acc[3] = {0, 0, 0};
                        int cnt = 0;
                        for (int y = y0; y <= y1; ++y)
                            for (int x = x0; x <= x1; ++x, ++cnt) {
                                const uint32_t p = cvi.bgra[size_t(y) * size_t(cvi.width) + size_t(x)];
                                for (int k = 0; k < 3; ++k) acc[k] += double((p >> (8 * k)) & 0xff);
                            }
                        const uint32_t q = nv.bgra[size_t(ny) * size_t(nv.width) + size_t(nx)];
                        for (int k = 0; k < 3; ++k) sum += std::abs(acc[k] / cnt - double((q >> (8 * k)) & 0xff));
                        n += 3;
                    }
                return n ? sum / double(n) : 1e9;
            };
            const double nav_none = nav_diff_of(none), nav_moved = nav_diff_of(moved);
            line += std::format(" navigator_vs_canvas={:.3f} navigator_vs_canvas_untransformed={:.3f}", nav_moved, nav_none);
            // the method leaves its own floor (the untransformed picture: the footprint mean through the LUT against the GPU's reduction); the transform adds nothing to it
            note("navigator", nav_moved <= nav_none + 0.5 && nav_moved <= 5.0);
            // (2) the pixel read at places of the canvas, against the render's own pixel there (the empty bottom corners are exact zeros)
            double worst = 0;
            size_t reads = 0;
            for (int gy = 1; gy < 6; ++gy)
                for (int gx = 1; gx < 6; ++gx) {
                    const QPointF place(std::floor(cs.width() * gx / 6.0), std::floor(cs.height() * gy / 6.0));
                    const std::optional<PickPixel> pp = pick_pixel(w->view(), place.x(), place.y(), shown->width, shown->height, cs.width(), cs.height(), inset, shown->width, shown->height);
                    if (!pp) continue;
                    const std::optional<Vec3> rgb = w->renderer()->pixel_at(w->generation(), shown->width, shown->height, pp->x, pp->y);
                    if (!rgb || px.size() != size_t(shown->width) * size_t(shown->height) * 3) continue;
                    const size_t at = (size_t(pp->y) * size_t(shown->width) + size_t(pp->x)) * 3;
                    for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs((*rgb)[size_t(c)] - double(px[at + size_t(c)])));
                    ++reads;
                }
            line += std::format(" pixel_reads={} pixel_read_max_abs={:.2e}", reads, worst);
            note("pixel_read", reads >= 10 && worst <= 1e-6);
            // (3) a click on the fitted picture: 100 % with the pressed picture point under the mouse
            const QPointF place(cs.width() * 0.42, cs.height() * 0.47);
            const std::optional<ImagePoint> p0 = image_at(w->view(), place.x(), place.y(), shown->width, shown->height, cs.width(), cs.height(), inset);
            if (!p0) {
                note("click_point", false);
            } else {
                const QPointF lp(place.x() / dpr, place.y() / dpr);
                for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent* e = mouse(w->canvas(), t, lp);
                    QCoreApplication::sendEvent(w->canvas(), e);
                    delete e;
                }
                settle(300);
                wait_idle();
                const std::optional<ImagePoint> p1 = image_at(w->view(), place.x(), place.y(), shown->width, shown->height, cs.width(), cs.height(), inset);
                note("zoomed", w->view().one_to_one);
                const double dist = p1 ? std::hypot(p1->x - p0->x, p1->y - p0->y) : 1e9;
                line += std::format(" click_zoom_dist_px={:.3f}", dist);
                note("click_anchor", dist <= 1.5);
                w->fit();
                settle(200);
                wait_idle();
            }
        }
        w->on_navigator = {};
        // (4) Dehaze on N: the GPU's air light of the full input against the engine's haze_light of the same input made here on the CPU (the transformed host input's 64 px
        // area average); the transform must move it as it moves the CPU's (empty corners do not pull it)
        open_at(ib);
        wait_idle();
        {
            const raw::LinearImage& dec = w->decode()->image;
            const auto light_cpu = [&](const Transform& t) {
                const std::vector<float> img = t.acts() ? raw::with_samples(dec, [&](auto sm) { return apply_lens_geometry(sm, dec.width, dec.height, nullptr, Geometry{}, t); })
                                                        : raw::aces_floats(dec);
                const auto [hw, hh] = preview_size(dec.width, dec.height, kHazeSmall);
                const auto area = [](const std::vector<float>& in, int W, int H, int w2, int h2, bool rows) {   // exact area average along rows (columns when !rows), fractional edges
                    const int n_in = rows ? W : H, n_out = rows ? w2 : h2, lines = rows ? H : W;
                    const int ow = rows ? w2 : W, oh = rows ? H : h2;
                    std::vector<float> out(size_t(ow) * size_t(oh) * 3);
                    for (int l = 0; l < lines; ++l)
                        for (int o = 0; o < n_out; ++o) {
                            const double a = o * double(n_in) / n_out, b = (o + 1) * double(n_in) / n_out;
                            double acc[3] = {0, 0, 0};
                            for (int i = int(std::floor(a)); i < std::min(n_in, int(std::ceil(b))); ++i) {
                                const double wgt = std::min<double>(i + 1, b) - std::max<double>(i, a);
                                const size_t at = rows ? (size_t(l) * size_t(W) + size_t(i)) * 3 : (size_t(i) * size_t(W) + size_t(l)) * 3;
                                for (int c = 0; c < 3; ++c) acc[c] += wgt * double(in[at + size_t(c)]);
                            }
                            const size_t to = rows ? (size_t(l) * size_t(ow) + size_t(o)) * 3 : (size_t(o) * size_t(ow) + size_t(l)) * 3;
                            for (int c = 0; c < 3; ++c) out[to + size_t(c)] = float(acc[c] / (b - a));
                        }
                    return out;
                };
                const std::vector<float> small = area(area(img, dec.width, dec.height, hw, dec.height, true), hw, dec.height, hw, hh, false);
                return haze_light(small, hw, hh);
            };
            RenderSettings h0 = w->settings();
            h0.geometry = Geometry{};
            h0.transform = Transform{};
            h0.scene.dehaze = 60;
            set_settings(h0, "scene_dehaze");
            const std::optional<Vec3> gpu0 = w->renderer()->gpu_stats().haze_light;
            RenderSettings h1 = h0;
            h1.transform.vertical = -30;
            h1.transform.x_offset = 10;
            set_settings(h1, "transform_vertical");
            const std::optional<Vec3> gpu1 = w->renderer()->gpu_stats().haze_light;
            const Vec3 cpu0 = light_cpu(Transform{}), cpu1 = light_cpu(h1.transform);
            double none_abs = 1e9, tf_abs = 1e9, ratio = 1e9;
            if (gpu0 && gpu1) {
                none_abs = tf_abs = ratio = 0;
                for (size_t c = 0; c < 3; ++c) {
                    none_abs = std::max(none_abs, std::abs((*gpu0)[c] - cpu0[c]) / std::max(1e-9, std::abs(cpu0[c])));
                    tf_abs = std::max(tf_abs, std::abs((*gpu1)[c] - cpu1[c]) / std::max(1e-9, std::abs(cpu1[c])));
                    ratio = std::max(ratio, std::abs(((*gpu1)[c] / (*gpu0)[c]) / (cpu1[c] / cpu0[c]) - 1));
                }
            }
            line += std::format(" haze_gpu_vs_cpu_none={:.4f} haze_gpu_vs_cpu_transformed={:.4f} haze_ratio_vs_cpu={:.4f} haze_moved={:.3f}", none_abs, tf_abs, ratio,
                                gpu0 && gpu1 ? std::abs((*gpu1)[0] / (*gpu0)[0] - 1) : -1.0);
            note("haze_light", gpu0 && gpu1 && ratio <= 0.05);
            RenderSettings clean = w->settings();   // the air light's settings off again for the lines after
            clean.scene.dehaze = 0;
            clean.transform = Transform{};
            set_settings(clean, "scene_dehaze");
        }
        check("follows", why.empty(), why);
    }

    // ---- plan 21 task 5 (P21-R8, R15, Review Focus 4, 6): the Guided Upright tool on a fresh transform of a. Shares of the turned frame are drawn with real canvas events
    // (press, six moves, let-go), the lines in the order of the brief: guide_mode, guide_steps, guide_straight, guide_release_exact, guide_invalid, guide_orient, guide_undo,
    // guide_crop_overlay. The window's own state is put back at the end (set_settings of what a was).
    why.clear();
    open_at(ia);
    wait_idle();
    {
        const RenderSettings saved = w->settings();
        const auto frame = [&] {
            const PxSize f = turned_size(w->photo_size().width(), w->photo_size().height(), w->settings().geometry);
            return std::pair<int, int>{f.w, f.h};
        };
        // frame px -> the canvas's logical px (the fitted view of crop mode's frame), shares of the frame -> the same
        const auto gat = [&](double fx, double fy) {
            const QSize s = w->canvas()->device_size(), f = w->shown_size();
            const double dpr = w->canvas()->devicePixelRatioF();
            const display::CanvasView c = display::fit_view(f.width(), f.height(), s.width(), s.height(), int(std::lround(theme::kCanvasInset * dpr)));
            return QPointF((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr);
        };
        const auto gsend = [&](QEvent::Type t, QPointF p) {
            QMouseEvent* e = mouse(w->canvas(), t, p);
            QCoreApplication::sendEvent(w->canvas(), e);
            delete e;
        };
        const auto gdrag = [&](QPointF a0, QPointF b0) {   // a drag in six moves, then let go and wait for the Release
            const auto t = Clock::now();
            gsend(QEvent::MouseButtonPress, a0);
            for (int i = 1; i <= 6; ++i) gsend(QEvent::MouseMove, a0 + (b0 - a0) * (i / 6.0));
            gsend(QEvent::MouseButtonRelease, b0);
            release_after(t);
            wait_idle();
        };
        const auto gdraw = [&](double x0, double y0, double x1, double y1) {   // a new guide between two shares of the frame as it is on the screen
            const auto [fw, fh] = frame();
            gdrag(gat(x0 * fw, y0 * fh), gat(x1 * fw, y1 * fh));
        };
        // the screen place of a guide's end: the before-point through T
        const auto screen_of = [&](const RenderSettings& s, const Vec2& p) {
            const auto [fw, fh] = frame();
            const Vec3 v = transform_matrix(s.transform, fw, fh) * Vec3{p[0] * fw, p[1] * fh, 1};
            return Vec2{v[0] / v[2], v[1] / v[2]};
        };
        const auto tilt_deg = [&](const RenderSettings& s, const GuideLine& g, bool horizontal) {   // the line's angle off the vertical (or off the horizontal)
            const Vec2 a0 = screen_of(s, g.a), b0 = screen_of(s, g.b);
            const double dx = b0[0] - a0[0], dy = b0[1] - a0[1];
            return std::atan2(std::abs(horizontal ? dy : dx), std::abs(horizontal ? dx : dy)) * 180.0 / 3.14159265358979323846;
        };
        const auto n_steps = [&] { return w->history().steps(); };
        const auto last_control = [&] { return n_steps() ? std::string(w->history().step(n_steps() - 1).control) : std::string(); };
        const auto exit_tool = [&] {
            unfocus();
            press(Qt::Key_Escape);
            wait_idle();
        };
        const auto guides_now = [&]() -> const std::vector<GuideLine>& { return w->settings().transform.guides; };
        RenderSettings clean = saved;
        clean.transform = Transform{};
        clean.geometry = Geometry{};
        set_settings(clean, "transform_reset");
        const size_t base = n_steps();

        // ---- guide_mode: the Guided chip, then Shift+T turn the tool on and off; Upright goes to Guided in one step; the screen is the uncropped transformed frame
        {
            why.clear();
            const QList<Chip*> chips = chips_of();
            note("chips", chips.size() >= 3);
            if (chips.size() >= 3) {
                P().ensureWidgetVisible(chips[2]);
                const auto t = Clock::now();
                chips[2]->click();
                release_after(t);
                wait_idle();
            }
            note("on", w->guide_mode() && w->settings().transform.upright == Upright::Guided);
            note("one_step", n_steps() == base + 1 && last_control() == "transform_upright");
            note("hint", w->status_is(Str::TfGuideHint));
            note("frame_size", w->shown_size() == w->photo_size());
            note("no_crop_mode", !w->crop_mode());
            exit_tool();   // Esc: out, no step
            note("esc_out", !w->guide_mode() && n_steps() == base + 1);
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);
            wait_idle();
            note("shift_t_in", w->guide_mode() && n_steps() == base + 1);
            unfocus();
            press(Qt::Key_Return);
            wait_idle();
            note("enter_out", !w->guide_mode() && n_steps() == base + 1);
            // Upright is Off again (undo of the one step) while the tool is on: the tool ends with it
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);
            wait_idle();
            auto t2 = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(t2);
            wait_idle();
            note("undo_ends_tool", !w->guide_mode() && w->settings().transform.upright == Upright::Off && w->history().position() == base);
            t2 = Clock::now();
            press(Qt::Key_Y, Qt::ControlModifier);
            release_after(t2);
            wait_idle();
            note("redo_guided", w->settings().transform.upright == Upright::Guided && !w->guide_mode());
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);   // on for the next lines
            wait_idle();
            check("guide_mode", why.empty() && w->guide_mode(), why);
        }

        // ---- guide_steps: four draws, four steps, the picture changes from the second; a fifth does nothing; an end moved is one step; Delete is one step
        why.clear();
        {
            const size_t s0 = n_steps();
            gdraw(0.30, 0.20, 0.31, 0.80);
            note("first_step", n_steps() == s0 + 1 && last_control() == "guide_add" && guides_now().size() == 1 && !w->settings().transform.acts());
            note("first_name", name_of(n_steps() - 1) == std::wstring_view(L"Guide Added"));
            gdraw(0.70, 0.20, 0.68, 0.80);
            note("second_step", n_steps() == s0 + 2 && guides_now().size() == 2 && w->settings().transform.acts());
            gdraw(0.15, 0.25, 0.14, 0.75);
            gdraw(0.85, 0.25, 0.86, 0.75);
            note("four_steps", n_steps() == s0 + 4 && guides_now().size() == 4);
            const size_t before_fifth = n_steps();
            gdraw(0.45, 0.25, 0.46, 0.75);
            note("fifth_nothing", n_steps() == before_fifth && guides_now().size() == 4 && w->status_is(Str::TfGuideHint));
            // a click that does not move, and a stroke too short, are no step
            {
                const auto [fw, fh] = frame();
                const QPointF c0 = gat(0.5 * fw, 0.5 * fh);
                gsend(QEvent::MouseButtonPress, c0);
                gsend(QEvent::MouseButtonRelease, c0);
                settle(200);
                note("click_nothing", n_steps() == before_fifth);
            }
            // remove two so a stroke can be tried, then Delete of the selected one
            unfocus();
            press(Qt::Key_Delete);
            wait_idle();
            note("delete_step", n_steps() == before_fifth + 1 && last_control() == "guide_remove" && guides_now().size() == 3);
            note("delete_name", name_of(n_steps() - 1) == std::wstring_view(L"Guide Removed"));
            // an end taken and moved: one step "guide_move" with a Drag frame per move
            {
                const RenderSettings g0 = w->settings();
                const Vec2 e0 = screen_of(g0, g0.transform.guides[0].b);
                const auto [fw, fh] = frame();
                const size_t d0 = drags_now();
                const auto t = Clock::now();
                const QPointF p0 = gat(e0[0], e0[1]);
                gsend(QEvent::MouseButtonPress, p0);
                for (int i = 1; i <= 6; ++i) gsend(QEvent::MouseMove, p0 + QPointF(i * 3.0, 0));
                note("move_held", w->guide_dragging());
                settle(300);
                gsend(QEvent::MouseButtonRelease, p0 + QPointF(18, 0));
                release_after(t);
                wait_idle();
                note("move_drag_frames", drags_now() > d0);
                note("move_step", n_steps() == before_fifth + 2 && last_control() == "guide_move" && w->settings().transform.guides[0].b != g0.transform.guides[0].b);
                note("move_other_kept", w->settings().transform.guides[0].a == g0.transform.guides[0].a && w->settings().transform.guides[1] == g0.transform.guides[1]);
                note("move_name", name_of(n_steps() - 1) == std::wstring_view(L"Guide Moved"));
                (void)fw;
                (void)fh;
            }
            check("guide_steps", why.empty(), why);
        }

        // ---- guide_straight + guide_release_exact: two guides (the others removed), their ends through T are vertical within 0.05 degrees; the canvas after the tool is the one of a
        // window opened new on the same settings; the same with an end moved by Drag frames and let go
        why.clear();
        {
            while (guides_now().size() > 2) {   // the last ones off (Delete takes the selected: the one pressed last)
                const size_t k = guides_now().size();
                const auto [fw, fh] = frame();
                (void)fw;
                (void)fh;
                RenderSettings g = w->settings();
                g.transform.guides.pop_back();
                set_settings(g, "guide_remove");
                note("pop", guides_now().size() == k - 1);
            }
            // two clean ones in place of what is there
            RenderSettings g = w->settings();
            g.transform.guides = {GuideLine{{0.30, 0.20}, {0.31, 0.80}}, GuideLine{{0.70, 0.20}, {0.68, 0.80}}};
            set_settings(g, "guide_add");
            const RenderSettings now = w->settings();
            note("acts", now.transform.acts());
            double worst = 0;
            for (const GuideLine& gl : now.transform.guides) worst = std::max(worst, tilt_deg(now, gl, false));
            line += std::format(" guide_tilt_deg={:.4f}", worst);
            note("vertical_0p05", worst < 0.05);
            exit_tool();
            const uint64_t h1 = canvas_hash();
            note("restart", restart());
            if (w) {
                loaded();
                if (w->photo() != PA.path) open_at(ia);
                wait_idle();
                note("new_window_settings", w->settings() == now);
                note("new_window_canvas", canvas_hash(h1) == h1);
            }
            check("guide_straight", why.empty(), why);
        }
        if (!w) {
            print_line(line + " no window after guide_straight: stopped", o.report);
            tidy();
            return 1;
        }
        why.clear();
        {
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);
            wait_idle();
            note("tool_on", w->guide_mode());
            const RenderSettings g0 = w->settings();
            const Vec2 e0 = screen_of(g0, g0.transform.guides[1].b);
            const QPointF p0 = gat(e0[0], e0[1]);
            const size_t s0 = n_steps();
            const size_t d0 = drags_now();
            const auto t = Clock::now();
            gsend(QEvent::MouseButtonPress, p0);
            for (int i = 1; i <= 8; ++i) {
                gsend(QEvent::MouseMove, p0 + QPointF(i * 2.5, -i * 1.0));
                settle(40);
            }
            gsend(QEvent::MouseButtonRelease, p0 + QPointF(20, -8));
            release_after(t);
            wait_idle();
            note("drag_frames", drags_now() >= d0 + 3);
            note("one_step", n_steps() == s0 + 1 && last_control() == "guide_move");
            const RenderSettings now = w->settings();
            note("moved", now.transform.guides[1].b != g0.transform.guides[1].b);
            exit_tool();
            const uint64_t h1 = canvas_hash();
            note("restart", restart());
            if (w) {
                loaded();
                if (w->photo() != PA.path) open_at(ia);
                wait_idle();
                note("new_window_settings", w->settings() == now);
                note("new_window_canvas", canvas_hash(h1) == h1);
            }
            check("guide_release_exact", why.empty(), why);
        }
        if (!w) {
            print_line(line + " no window after guide_release_exact: stopped", o.report);
            tidy();
            return 1;
        }

        // ---- guide_invalid (Review Focus 6): three lines that cannot be vertical together: the picture is untouched (T is the identity) and the info line says so; removing one solves again
        why.clear();
        {
            RenderSettings g = w->settings();
            g.transform.guides.clear();
            set_settings(g, "guide_remove");
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);
            wait_idle();
            note("tool_on", w->guide_mode());
            gdraw(0.15, 0.20, 0.15, 0.80);
            gdraw(0.50, 0.20, 0.75, 0.80);
            gdraw(0.85, 0.20, 0.55, 0.80);
            const RenderSettings now = w->settings();
            const auto [fw, fh] = frame();
            note("three", now.transform.guides.size() == 3);
            note("no_solution", !guided_upright(now.transform.guides, fw, fh).has_value());
            const Vec2 q = screen_of(now, Vec2{0.3, 0.4});
            note("identity", std::abs(q[0] - 0.3 * fw) < 1e-6 && std::abs(q[1] - 0.4 * fh) < 1e-6);
            note("notice", w->status_is(Str::TfGuideInvalid));
            note("notice_words", tr(Str::TfGuideInvalid, Lang::En) == L"These guides cannot straighten the photo" && tr(Str::TfGuideInvalid, Lang::Ko) == L"이 안내선으로는 사진을 바로 세울 수 없음");
            unfocus();
            press(Qt::Key_Delete);   // the selected one: the third
            wait_idle();
            note("solved_again", guides_now().size() == 2 && w->settings().transform.acts() && w->status_is(Str::TfGuideHint));
            check("guide_invalid", why.empty(), why);
        }

        // ---- guide_orient: Rotate Right with the two guides: they turn with the picture (the same objects on the screen), and are still straight (now level)
        why.clear();
        {
            const RenderSettings before = w->settings();
            note("two", before.transform.guides.size() == 2 && before.transform.acts());
            const auto t = Clock::now();
            w->action(Act::RotateRight)->trigger();
            release_after(t);
            wait_idle();
            const RenderSettings after = w->settings();
            note("guides_turned", after.transform == rotate_right(before.transform) && after.geometry.turn == (before.geometry.turn + 1) % 4);
            double worst = 0;
            for (const GuideLine& gl : after.transform.guides) worst = std::max(worst, tilt_deg(after, gl, true));
            line += std::format(" guide_orient_deg={:.4f}", worst);
            note("level", worst < 0.05);
            note("tool_stays", w->guide_mode() && w->shown_size() == QSize(w->photo_size().height(), w->photo_size().width()));
            unfocus();
            auto t2 = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            release_after(t2);
            wait_idle();
            note("undo_turn", w->settings() == before);
            check("guide_orient", why.empty(), why);
        }

        // ---- guide_undo: guide steps mixed with a slider, a crop angle and an exposure, undone to the start and done again; every position's settings are ==; a restart keeps the guides
        why.clear();
        {
            const size_t s0 = w->history().position();   // guide_orient's undo left one step to redo: the new ones cut it
            std::vector<RenderSettings> L{w->settings()};
            const auto kept = [&] { L.push_back(w->settings()); };
            gdraw(0.45, 0.30, 0.46, 0.70);
            kept();
            {
                RenderSettings g = w->settings();
                g.transform.vertical = 8;
                set_release(g, "transform_vertical");
                kept();
            }
            {
                RenderSettings g = w->settings();
                g.exposure_ev = 0.4;
                set_release(g, "exposure_ev");
                kept();
            }
            {
                const RenderSettings g0 = w->settings();
                const Vec2 e0 = screen_of(g0, g0.transform.guides.back().b);
                const QPointF p0 = gat(e0[0], e0[1]);
                gdrag(p0, p0 + QPointF(10, 4));
                kept();
            }
            unfocus();
            press(Qt::Key_Delete);
            wait_idle();
            kept();
            note("steps", n_steps() == s0 + 5 && L.size() == 6);
            std::string pos_why;
            // walk back to the start and forward again: the position and the window's, the panel's and the frame's settings are the kept ones (move_to's S is a's older list)
            const auto walk = [&](Qt::Key k, size_t i) {
                unfocus();
                const auto t = Clock::now();
                press(k, Qt::ControlModifier);
                const std::optional<FrameTimes> fr = release_after(t);
                const bool ok = w->history().position() == s0 + i && w->settings() == L[i] && P().settings() == L[i] && P().shows(L[i]) && fr && fr->settings == L[i];
                if (!ok) pos_why += std::format("[at{}:pos={}]", i, w->history().position());
                return ok;
            };
            for (size_t i = L.size() - 1; i-- > 0;) note("back", walk(Qt::Key_Z, i));
            for (size_t i = 1; i < L.size(); ++i) note("forward", walk(Qt::Key_Y, i));
            if (!pos_why.empty()) why += pos_why;
            const RenderSettings last = w->settings();
            exit_tool();
            note("restart", restart());
            if (w) {
                loaded();
                if (w->photo() != PA.path) open_at(ia);
                wait_idle();
                note("guides_after_restart", w->settings() == last && !w->settings().transform.guides.empty());
            }
            check("guide_undo", why.empty(), why);
        }
        if (!w) {
            print_line(line + " no window after guide_undo: stopped", o.report);
            tidy();
            return 1;
        }

        // ---- guide_crop_overlay: out of the tool, crop mode (R) shows the transformed picture and its box; with Constrain Crop on the box does not reach an empty area
        why.clear();
        {
            RenderSettings g = w->settings();
            g.transform.constrain = true;
            g.geometry = constrain_crop(g.geometry, g.transform, w->photo_size().width(), w->photo_size().height());
            set_settings(g, "transform_constrain");
            note("fits", fits_picture(w->settings()));
            note("tool_off", !w->guide_mode());
            w->set_crop_mode(true);
            settle(400);
            wait_idle();
            note("crop_on", w->crop_mode() && !w->guide_mode());
            const CropState& cs = w->crop_state();
            const QSize ts = w->shown_size();
            note("frame", ts.width() > 0 && ts.height() > 0);
            note("box_fits", fits_picture(w->settings()) && cs.g.w > 0 && cs.g.h > 0);
            // the tool refuses to start with crop mode on? it ends it first: the two are never on together
            unfocus();
            press(Qt::Key_T, Qt::ShiftModifier);
            wait_idle();
            note("exclusive", w->guide_mode() && !w->crop_mode());
            exit_tool();
            check("guide_crop_overlay", why.empty(), why);
        }

        // put a's record back to what it was
        w->set_crop_mode(false);
        set_settings(saved, "transform_reset");
    }

    // ---- copy_paste: Ctrl+C's window has Transform unchecked; checked it carries `transform` (the only box) to N and to a picture file: the values move and the picture is
    // transformed; one step back
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings a_now = w->settings();
        a_now.transform = Transform{};
        a_now.transform.vertical = -25;
        a_now.transform.rotate = 2;
        set_settings(a_now, "transform_vertical");
        note("a_transform", w->settings().transform.acts() && w->photo() == PA.path);
        bool unchecked = false, window = false;
        const CopyMask tf_bit = CopyMask(1) << unsigned(CopyGroup::Transform);
        w->show_copy_dialog = [&](CopyDialog& d) {
            window = true;
            unchecked = !(d.mask() & tf_bit);
            if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Transform)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return d.mask() == tf_bit;
        };
        press(Qt::Key_C, Qt::ControlModifier);
        w->show_copy_dialog = {};
        note("window_unchecked", window && unchecked);
        note("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->mask == tf_bit);
        const auto paste_on = [&](size_t index, const char* tag) {
            open_at(index);
            wait_idle();
            const RenderSettings before = w->settings();
            note((std::string(tag) + "_rows_live").c_str(), [&] {
                bool live = true;
                for (const char* id : kTf) live = live && P().control_widget(id)->isEnabled();
                return live && P().control_widget("transform_constrain")->isEnabled() && P().control_widget("transform_upright")->isEnabled();
            }());
            const uint64_t picture = canvas_hash();
            const size_t steps0 = H().steps();
            w->paste_settings();
            pump_until([&] { return w->settings().transform == a_now.transform; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            if (!(H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings" && w->settings().transform == a_now.transform))
                why += std::format("[{} steps={}/{} control={} transform_equal={} mode={}]", tag, H().steps(), steps0, H().steps() > steps0 ? H().step(steps0).control : "-",
                                   w->settings().transform == a_now.transform, int(w->mode()));
            note((std::string(tag) + "_moved").c_str(), H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings" && w->settings().transform == a_now.transform &&
                                                            !(before.transform == a_now.transform));
            note((std::string(tag) + "_rest_kept").c_str(), w->settings().exposure_ev == before.exposure_ev && w->settings().film == before.film && w->settings().lens == before.lens);
            note((std::string(tag) + "_picture_transformed").c_str(), canvas_hash(picture) != picture);
            unfocus();
            press(Qt::Key_Z, Qt::ControlModifier);
            pump_until([&] { return H().position() == steps0; }, Clock::now() + std::chrono::seconds(30));
            wait_idle();
            note((std::string(tag) + "_undone").c_str(), w->settings() == before && H().position() == steps0);
        };
        paste_on(ib, "n");
        if (!pic.empty() && fs::is_regular_file(pic)) {
            w->import_files({pic});
            loaded();
            const size_t count = w->source().photos.size();
            size_t ipic = count;
            for (size_t i = 0; i < count; ++i) {
                const fs::path f = w->source().photos[i].path;
                if (f.filename() == pa.filename()) ia = i;
                else if (f.filename() == pb.filename()) ib = i;
                else if (f.filename() == pic.filename()) ipic = i;
            }
            note("picture_imported", count == 3 && ipic < count);
            if (ipic < count) paste_on(ipic, "picture");
        } else {
            line += " picture=none";
        }
        check("copy_paste", why.empty(), why);
    }

    // ---- canvas_equals_export (Review Focus 5): the full render of Vertical -30 and Rotate 3 against a 16-bit sRGB TIFF at the photo's size
    why.clear();
    {
        open_at(ia);
        wait_idle();
        RenderSettings A = w->settings();
        A.geometry = Geometry{};
        A.transform = Transform{};
        A.transform.vertical = -30;
        A.transform.rotate = 3;
        const std::vector<float> ref = render_of(A, "transform_vertical");
        RenderSettings other = A;   // the screen now shows another render than A's
        other.exposure_ev += 0.5;
        set_settings(other, "exposure_ev");
        exported.reset();
        fs::create_directories(out);
        const fs::path file = out / L"transform_a.tif";
        w->export_to(file, true, 100, A, false, ExportSpace::sRGB);
        const bool done = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        if (!done || !exported->error.empty() || !exported->rendered) {
            note("export", false);
        } else {
            try {
                unsigned fw = 0, fh = 0;
                const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                if (ref.empty() || px.size() != ref.size() || size_t(fw) * fh * 3 != px.size()) {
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
                    line += std::format(" export_vs_canvas_mean_abs={:.4f} export_vs_canvas_max_abs={:.2f}", mean, worst);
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

    // ---- old_record: a's version 15 record (no "transform") opens as written (Transform{}), its file untouched, its canvas the one of the same record written as version 16; one
    // transform change writes version 16
    why.clear();
    {
        w->edits()->flush();
        settle(300);
        note("close_for_old", close());
        const std::string a_text = v15_text(PA);
        note("v15_has_lens_not_transform", a_text.find("\"lens\"") != std::string::npos && a_text.find("\"transform\"") == std::string::npos);
        std::ofstream(a_file, std::ios::binary) << a_text;
        uint64_t canvas15 = 0;
        const std::string again = start(/*create=*/false);
        note("start_old", again.empty());
        if (again.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            wait_idle();
            const RenderSettings& sa = w->settings();
            note("old_settings", sa.transform == Transform{} && sa.exposure_ev == 0.3 && H().steps() == 1 && H().position() == 1 && H().step(0).control == "exposure_ev" && P().shows(sa));
            canvas15 = canvas_hash();
            w->edits()->flush();
            settle(300);
            note("a_unchanged_open", file_bytes(a_file) == a_text);
            RenderSettings g = sa;
            g.transform.vertical = -10;
            set_settings(g, "transform_vertical");
            note("a_step", H().steps() == 2 && H().step(1).control == "transform_vertical" && w->settings().transform.vertical == -10);
            w->edits()->flush();
            settle(500);
            try {
                const nlohmann::json j = nlohmann::json::parse(file_bytes(a_file));
                note("a_version_16", j.value("version", 0) == kRecordVersion && j.at("start").contains("transform") && j.at("steps").size() == 2 &&
                                         j.at("steps")[1].at("d").contains("transform") && j.at("steps")[1].at("d").at("transform").contains("vertical"));
            } catch (const std::exception&) {
                note("a_version_16", false);
            }
        }
        // the same record written as version 16: the canvas of the same bytes
        w->edits()->flush();
        settle(300);
        note("close_for_16", close());
        try {
            nlohmann::json j = nlohmann::json::parse(a_text);
            j["version"] = kRecordVersion;
            j["start"]["transform"] = render_settings_json(RenderSettings{}).at("transform");
            j["start"]["auto_exposure"] = true;   // plan 25c: the move of an older record (R12) makes a start at 0 EV automatic, its exposure step by hand
            j["steps"][0]["d"]["auto_exposure"] = false;
            std::ofstream(a_file, std::ios::binary) << j.dump();
        } catch (const std::exception&) {
            note("v16_text", false);
        }
        const std::string again16 = start(/*create=*/false);
        note("start_16", again16.empty());
        if (again16.empty()) {
            if (w->photo() != PA.path) open_at(ia);
            loaded();
            wait_idle();
            note("old_canvas_same", canvas15 != 0 && canvas_hash(canvas15) == canvas15);
        }
        check("old_record", why.empty(), why);
    }
    if (!w) {
        print_line(line + " no window: stopped", o.report);
        tidy();
        return 1;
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
