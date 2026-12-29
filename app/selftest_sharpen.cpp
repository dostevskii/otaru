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

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kPhotoB = "Canon_EOS_6D_Mark_II_RAW_32.CR2";

// One full render the GPU thread read back: its kind and a hash of its floats (not the 400 MB)
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;   // FNV-1a over the floats' bytes
    size_t pixels = 0;
};

Full summarise(JobKind kind, std::span<const float> px) {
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
    return f;
}

// The four rows: the History name (before the value) in both languages, in the panel's order of sharpen_numbers().
struct RowName {
    const char* id;
    const wchar_t* en;
    const wchar_t* ko;
};
constexpr RowName kRows[] = {
    {"sharpen_amount", L"Sharpening Amount", L"샤프닝 양"},
    {"sharpen_radius", L"Sharpening Radius", L"샤프닝 반경"},
    {"sharpen_detail", L"Sharpening Detail", L"샤프닝 세부"},
    {"sharpen_masking", L"Sharpening Masking", L"샤프닝 마스킹"},
};

// The version 13 record a plan 18 app wrote for Portra 400 and one exposure step: "scene" but no "sharpen" (a key of format 14)
std::string v13_text(const PhotoRef& p) {
    nlohmann::json j = record_json(PhotoRecord{p, RenderSettings{}, {}, 0, false, 13});
    j["version"] = 13;
    j["start"] = render_settings_json(RenderSettings{});
    j["start"].erase("sharpen");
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

// --selftest-sharpen <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 19 task 3: P19-R10, R12, Review Focus 3, 4, 5, 6; the owner's "undo is the
// most important feature"): the Detail section's four rows on the real window with Qt events, in a catalog of two CC0 photos, a (Sony) and b (Canon;
// its record is a hand-made version 13 one written before it is ever opened). S[k] is a's settings after step k.
// - rows: Detail after Color Grading and before Border, the rows in order, its ↺, the words in both languages;
// - steps: the four sliders moved one by one by a real press, drag and let-go: one step each, its History name and value (English here, Korean through
//   step_label); Up three times: one step; a double-click on the value box: one step, the default;
// - reset: the Detail ↺: one step, the four keys back, no other key touched;
// - mixed (undo_ends): ten steps (five sharpening ones) with an exposure, a Red Hue, a Luminance NR, a film and a crop angle step among them, then Ctrl+Z
//   to the start and Ctrl+Y to the end, every position's settings equal S[k] (window, panel, Release frame) and its full render the same bytes both
//   ways; the start's bytes are the open's, the end's the new window's Load render;
// - restart: the window closed and a new one on the same catalog: the History (names, position) and settings the same; the record file's "version" is
//   14 and has "sharpen";
// - old_record: b's version 13 record opens as written with Sharpen{}, its file untouched; one sharpening change writes version 14;
// - film_none: with film None the four rows are on and Amount changes the canvas; `\` on a film shows the film None picture;
// - copy_paste: Ctrl+Shift+C carries Detail; pasted on b the sharpening moves, the grain seed does not; Ctrl+Z;
// - canvas_equals_export: the full render of Amount 100, Radius 1.0 against a 16-bit sRGB TIFF at the photo's size (the screen shows another render
//   then, so the export renders), mean |file - screen| <= 0.5 code;
// - identity_canvas: Sharpen{} (also an idle Detail and a settings text without "sharpen") is the same canvas bytes as before any sharpening was made;
// - config: the user's files untouched.
// --pictures <dir>: the window picture instead of the checks. Exit 0 when every check passes, else 1.
int selftest_sharpen(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-sharpen: usage error: --selftest-sharpen <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), out = parent / (stem + L"-out");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-sharpen: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-sharpen: data-dir refused: " + why, o.report);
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
    std::string line = "selftest-sharpen:";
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

    std::mutex mu;                 // guards fulls and kept (the GPU thread writes them)
    std::deque<Full> fulls;        // every full render read back, in order
    std::vector<float> kept;       // the last Release's pixels while keep_pixels is on
    bool keep_pixels = false;
    std::vector<FrameTimes> seen;  // declared before the windows: their hooks write it
    std::optional<ExportDone> exported;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // carry on, the Portra start: the film step needs a film (film None opens the app now)
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        exported.reset();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->on_export = [&exported](const ExportDone& d) { exported = d; };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px);
            std::lock_guard lk(mu);
            if (keep_pixels && k == JobKind::Release) kept.assign(px.begin(), px.end());
            fulls.push_back(f);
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
        print_line("selftest-sharpen: " + up, o.report);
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
    const std::string b_text = v13_text(PB);   // the old record, written before b is ever opened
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

    // --pictures <dir>: the window picture, no checks: the Detail section with a few rows set so the sliders show values
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const QString file = QString::fromStdWString((o.pictures / (L"2026-12-09_sharpen_panel-" + widen(tag) + L".png")).wstring());
        const double dpr = w->devicePixelRatioF();
        RenderSettings g = w->settings();
        g.sharpen = Sharpen{60, 1.0, 25, 30};
        P().set_settings(g);
        w->settings_changed(g, Change{"sharpen_amount", false, false});
        P().ensureWidgetVisible(P().control_widget("sharpen_masking"));
        wait_idle();
        wait_zoom_text_gone(*w);
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
        const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        const bool ok = got && window_image(*w, dpr, &*frame).save(file);
        print_line(std::string("selftest-sharpen: pictures ") + (ok ? "ok" : "FAILED"), o.report);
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
    // a row dragged to another place: one step with its id
    const auto step_row = [&](const char* id) {
        SliderRow* row = row_of(id);
        if (!row) return note(id, false);
        P().ensureWidgetVisible(row);
        drag_row(row, target_t(row));
        return stepped(id, id);
    };

    // ---- rows: the places on the panel, the ↺, the words in both languages
    why.clear();
    {
        const auto y_of = [&](std::string_view id) {
            QWidget* r = P().control_widget(id);
            return r ? r->mapTo(P().widget(), QPoint(0, 0)).y() : -1;
        };
        const char* const order[] = {"edit_balance", "sharpen_amount", "sharpen_radius", "sharpen_detail", "sharpen_masking", "border_style"};
        bool ordered = true;
        for (size_t i = 0; i + 1 < std::size(order); ++i) ordered = ordered && y_of(order[i]) >= 0 && y_of(order[i]) < y_of(order[i + 1]);
        note("detail_after_grading_before_border", ordered);
        note("detail_reset_button", qobject_cast<QToolButton*>(P().reset_widget("detail")) != nullptr);
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            P().retranslate();
            for (const RowName& r : kRows) {
                SliderRow* row = row_of(r.id);
                note(std::string(r.id).append(l == Lang::En ? "_en" : "_ko").c_str(),
                     row && !row->name_layout().elided && !tr(row->control().label, l).empty());
            }
            note(l == Lang::En ? "title_en" : "title_ko", tr(Str::SecDetail, l) == (l == Lang::En ? L"Detail" : L"디테일"));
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
            const double v = *sharpen_number(w->settings().sharpen, std::string_view(r.id).substr(8));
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
        note("four", bad.empty());
        if (!bad.empty()) why += "[" + bad + "]";
        // Up three times 100 ms apart: one step, three more
        SliderRow* amount = row_of("sharpen_amount");
        const double d0 = w->settings().sharpen.amount;
        amount->setFocus();
        auto t = Clock::now();
        for (int i = 0; i < 3; ++i) {
            send(amount, key(Qt::Key_Up));
            settle(100);
        }
        release_after(t);
        stepped("nudges", "sharpen_amount");
        note("nudged", w->settings().sharpen.amount == d0 + 3);
        // a double-click on the value box (Masking is off its default): one step, back to 0
        SliderRow* masking = row_of("sharpen_masking");
        note("masking_off", w->settings().sharpen.masking != 0);
        const QPointF p = masking->value_rect().center();
        t = Clock::now();
        send(masking, mouse(masking, QEvent::MouseButtonPress, p));
        send(masking, mouse(masking, QEvent::MouseButtonRelease, p));
        send(masking, mouse(masking, QEvent::MouseButtonDblClick, p));
        send(masking, mouse(masking, QEvent::MouseButtonRelease, p));
        release_after(t);
        stepped("double_click", "sharpen_masking");
        note("default", w->settings().sharpen.masking == 0 && !masking->editor());
        check("steps", why.empty(), why);
    }

    // ---- reset: the Detail ↺ is one step, the four keys back, no other key touched
    why.clear();
    {
        step_row("scene_red_hue");   // another key off its default, to see the reset leave it
        auto* btn = qobject_cast<QToolButton*>(P().reset_widget("detail"));
        if (!btn || !btn->isEnabled()) {
            note("detail", false);
        } else {
            const RenderSettings before = w->settings();
            note("sharpen_on", before.sharpen.on() && before.scene.red_hue != 0);
            const auto t = Clock::now();
            btn->click();
            release_after(t);
            const bool ok = stepped("detail_reset", "detail_reset");
            RenderSettings want = before;
            want.sharpen = Sharpen{};
            note("reset_keys", ok && w->settings() == want && w->settings().scene == before.scene && w->settings().edit == before.edit &&
                                   w->settings().grain_seed == before.grain_seed);
        }
        note("label", step_label("detail_reset", S.back(), xy0, P().profiles()) == L"Detail Reset");
        check("reset", why.empty(), why);
    }

    // ---- mixed: ten steps (five of the sharpening) with an exposure, a Red Hue, a Luminance NR, a film and a crop angle step among them
    why.clear();
    {
        step_row("sharpen_amount");
        step_row("exposure_ev");
        step_row("sharpen_radius");
        step_row("scene_red_hue");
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
        step_row("sharpen_detail");
        step_row("scene_nr_luminance");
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
        step_row("sharpen_masking");
        step_row("sharpen_amount");
        note("ten_in", std::count_if(ids.end() - 10, ids.end(), [](const std::string& id) { return id.starts_with("sharpen_"); }) == 5);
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

    // ---- restart: the window closed and a new one on the same catalog: the same History and settings, the new pipeline's render the same bytes; the record's version 14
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
        note("a_version_14", a_text.find("\"version\":" + std::to_string(kRecordVersion)) != std::string::npos && a_text.find("\"sharpen\"") != std::string::npos);
        try {
            const nlohmann::json j = nlohmann::json::parse(a_text);
            note("a_json", j.value("version", 0) == kRecordVersion && j.at("start").contains("sharpen") && j.at("steps").size() == final_steps.size());
            bool one_deep = false;   // a sharpening step holds only its own key, one level deep
            for (const nlohmann::json& s : j.at("steps"))
                if (s.value("c", "") == "sharpen_radius") one_deep = s.at("d").contains("sharpen") && s.at("d").at("sharpen").size() == 1 && s.at("d").at("sharpen").contains("radius");
            note("a_step_one_deep", one_deep);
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

    // ---- old_record: b's version 13 record opens as written with Sharpen{}, its file untouched; one sharpening change writes version 14
    why.clear();
    {
        open_at(1);
        wait_idle();
        const RenderSettings& sb = w->settings();
        note("b_open", w->photo() == PB.path);
        note("b_settings", sb.film == RenderSettings{}.film && sb.has_film() && H().steps() == 1 && H().position() == 1 &&
                               H().step(0).control == "exposure_ev" && sb.exposure_ev == 0.3 && sb.sharpen == Sharpen{} && P().shows(sb));
        w->edits()->flush();
        settle(300);
        note("b_unchanged_open", file_bytes(b_file) == b_text);
        const auto t = Clock::now();
        if (SliderRow* row = P().slider("sharpen_radius")) {
            P().ensureWidgetVisible(row);
            const double t_0 = slider_t(row->control(), row->value());
            send(row, mouse(row, QEvent::MouseButtonPress, row->point_at(t_0)));
            send(row, mouse(row, QEvent::MouseMove, row->point_at(0.7)));
            send(row, mouse(row, QEvent::MouseButtonRelease, row->point_at(0.7)));
        }
        release_after(t);
        note("b_step", H().steps() == 2 && H().step(1).control == "sharpen_radius" && w->settings().sharpen.radius != 1.0 && w->settings().sharpen.amount == 0);
        w->edits()->flush();
        settle(500);
        try {
            const nlohmann::json j = nlohmann::json::parse(file_bytes(b_file));
            note("b_version_14", j.value("version", 0) == kRecordVersion && j.at("start").contains("sharpen") && j.at("steps").size() == 2 &&
                                     j.at("steps")[1].at("d").contains("sharpen") && j.at("steps")[1].at("d").at("sharpen").contains("radius"));
        } catch (const std::exception&) {
            note("b_version_14", false);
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

    // ---- film_none: the four rows with no film, Amount changes the canvas, `\` on a film is the film None picture
    why.clear();
    {
        open_at(0);
        wait_idle();
        const ProfileChoice none_choice{};
        const auto rows_on = [&] {
            std::string bad;
            for (const RowName& r : kRows) {
                QWidget* row = w->adjustments().control_widget(r.id);
                if (!row || !row->isEnabled()) bad += std::string(r.id) + "(off) ";
            }
            return bad;
        };
        RenderSettings g = film_pick(w->settings(), none_choice, w->adjustments().profiles());
        g.sharpen = Sharpen{};
        set_settings(g, "film");
        note("none_no_bypass", !w->settings().has_film() && !w->action(Act::WithoutFilm)->isEnabled());
        const std::string bad = rows_on();
        note("rows_none", bad.empty());
        if (!bad.empty()) why += "[" + bad + "]";
        const uint64_t flat = canvas_hash();
        SliderRow* row = w->adjustments().slider("sharpen_amount");
        if (!row) {
            note("amount_row", false);
        } else {
            w->adjustments().ensureWidgetVisible(row);
            drag_row(row, 0.6);
            wait_idle();
            const uint64_t now = canvas_hash();
            note("amount_changes_canvas", now != flat && now != 0 && w->settings().sharpen.amount > 0);
        }
        const uint64_t none_canvas = canvas_hash();
        const RenderSettings none_settings = w->settings();
        const auto it = std::find_if(w->adjustments().profiles().films.begin(), w->adjustments().profiles().films.end(),
                                     [&](const ProfileChoice& p) { return p.stock == "kodak_portra_400"; });
        if (it == w->adjustments().profiles().films.end()) {
            note("film_portra", false);
        } else {
            set_settings(film_pick(none_settings, *it, w->adjustments().profiles()), "film");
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

    // ---- copy_paste: a's Ctrl+Shift+C carries Detail; Ctrl+V on b moves the sharpening, never the grain seed; Ctrl+Z
    why.clear();
    {
        open_at(0);
        wait_idle();
        const RenderSettings a_now = w->settings();
        note("a_has_sharpen", a_now.sharpen.on() && w->photo() == PA.path);
        press(Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        settle(150);
        // plan 25c: the copy is the History's entry (the photo's own auto state; a_now is it under the switch)
        note("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->settings == w->history().current());
        note("detail_in_mask", w->copied() && (w->copied()->mask & (CopyMask(1) << int(CopyGroup::Detail))) != 0 &&
                                   (w->copied()->mask & look_mask()) == look_mask());
        open_at(1);
        wait_idle();
        const RenderSettings before = w->settings();
        const size_t steps0 = H().steps();
        const auto t = Clock::now();
        press(Qt::Key_V, Qt::ControlModifier);
        release_after(t);
        wait_idle();
        note("sharpen_moved", H().steps() == steps0 + 1 && H().step(steps0).control == "paste_settings" && w->settings().sharpen == a_now.sharpen &&
                                  !(before.sharpen == a_now.sharpen));
        note("seed_kept", w->settings().grain_seed == before.grain_seed && w->settings().grain_seed != a_now.grain_seed);
        unfocus();
        const auto t2 = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        release_after(t2);
        note("undone", w->settings() == before && H().position() == steps0);
        check("copy_paste", why.empty(), why);
    }

    // ---- canvas_equals_export: the full render of Amount 100, Radius 1.0 against a 16-bit sRGB TIFF at the photo's size
    why.clear();
    {
        open_at(0);
        wait_idle();
        RenderSettings A = w->settings();
        A.sharpen = Sharpen{100, 1.0, 25, 30};
        {
            std::lock_guard lk(mu);
            keep_pixels = true;
            kept.clear();
        }
        set_settings(A, "sharpen_amount");
        std::vector<float> ref;
        {
            std::lock_guard lk(mu);
            keep_pixels = false;
            ref = std::move(kept);
            kept = {};
        }
        RenderSettings other = A;   // the screen now shows another render than A's
        other.exposure_ev += 0.5;
        set_settings(other, "exposure_ev");
        exported.reset();
        fs::create_directories(out);
        const fs::path file = out / L"sharpen_a.tif";
        w->export_to(file, true, 100, A, false, ExportSpace::sRGB);
        const bool done = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        if (!done || !exported->error.empty() || !exported->rendered) {
            note("export", false);
        } else {
            try {
                unsigned fw = 0, fh = 0;
                const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                if (ref.empty() || px.size() != ref.size() || size_t(fw) * fh * 3 != px.size()) {   // the crop angle step shrinks the picture: the file is the render's size, not the photo's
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

    // ---- identity_canvas: Sharpen{} bytes after any sharpening are the bytes before it; an idle Detail and a settings text without "sharpen" are the same
    why.clear();
    {
        RenderSettings g = w->settings();
        g.sharpen = Sharpen{};
        set_settings(g, "sharpen_amount");
        const uint64_t identity = canvas_hash();
        RenderSettings on = g;
        on.sharpen = Sharpen{80, 1.0, 25, 30};
        set_settings(on, "sharpen_amount");
        const uint64_t moved = canvas_hash();
        note("moves", moved != identity && moved != 0);
        RenderSettings idle = g;
        idle.sharpen = Sharpen{0, 2.5, 80, 40};   // its amount is 0: idle (Sharpen::effective)
        set_settings(idle, "sharpen_radius");
        note("idle_same", canvas_hash(identity) == identity);
        set_settings(on, "sharpen_amount");
        nlohmann::json j = render_settings_json(g);
        j.erase("sharpen");   // a settings text from before plan 19
        const RenderSettings old = render_settings_from(j, "pre-plan-19");
        note("old_text_is_identity", old == g);
        set_settings(old, "sharpen_amount");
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
