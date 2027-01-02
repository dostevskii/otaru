#include <QAction>
#include <QCoreApplication>
#include <QFocusEvent>
#include <QImage>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPixmap>
#include <QSlider>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/loader.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/qtr.hpp"
#include "app/platform.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/standard_store.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "display/canvas.hpp"
#include "engine/settings_json.hpp"
#include "tests/display_metrics.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

bool same_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The eight photos of the saved Standard Preview line: six as they were opened (unedited), two with an exposure change on them.
struct Pick {
    const char* file;
    bool edited;
};
constexpr Pick kPicks[] = {
    {"Sony_ILCE-7M4_14bit_32.ARW", false},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", false},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", false},
    {"Panasonic_DC-S5_32.RW2", false},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", false},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", false},
    {"Canon_EOS_R5_32.CR3", true},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", true},
};

uint64_t hash_floats(std::span<const float> px) {
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    return h;
}

// An 8-bit sRGB pixel (B,G,R,A packed) as CIE Lab under D50
void lab_of(uint32_t bgra, double* lab) {
    const auto lin = [](double c) {
        c /= 255;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double r = lin((bgra >> 16) & 255), g = lin((bgra >> 8) & 255), b = lin(bgra & 255);
    const double X = 0.4360747 * r + 0.3850649 * g + 0.1430804 * b, Y = 0.2225045 * r + 0.7168786 * g + 0.0606169 * b,
                 Z = 0.0139322 * r + 0.0971045 * g + 0.7141733 * b;
    const auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    const double fx = f(X / 0.9642), fy = f(Y), fz = f(Z / 0.8249);
    lab[0] = 116 * fy - 16;
    lab[1] = 500 * (fx - fy);
    lab[2] = 200 * (fy - fz);
}

// Working set of this process, sampled by a spinning thread at about 0.5 ms (the Snap's memory, G3)
struct Sampler {
    std::mutex mu;
    struct Sample {
        Clock::time_point t;
        double ws, dev;   // the working set, the GPU's device memory in use (the render thread's last stats)
    };
    std::vector<Sample> v;
    std::atomic<bool> run{false};
    std::thread t;
    std::function<double()> dev;
    void start() {
        run = true;
        t = std::thread([this] {
            while (run) {
                const double m = working_set_mib();
                const double d = dev ? dev() : 0;
                {
                    std::lock_guard lk(mu);
                    v.push_back({Clock::now(), m, d});
                }
                const auto e = Clock::now() + std::chrono::microseconds(500);
                while (run && Clock::now() < e) {
                }
            }
        });
    }
    void stop() {
        run = false;
        if (t.joinable()) t.join();
    }
    ~Sampler() { stop(); }
};

struct Stats {
    double mean = -1, p99 = -1, max = -1;
};

}  // namespace

// --selftest-ux3 <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 22 task 6: R95, R96, R97, Review Focus 1..5): the three things of plan 22 on the real
// window with Qt events, in a test catalog of eight CC0 photos (read only), the folder the other gui_* tests read.
// - scrub_gui: the value box pressed and let go inside 3 px opens the editor as today; past it the editor closes and the value follows one step a px (Shift ten,
//   the ends stop it), the let-go is one History step (Drag frames are previews), an inverted control goes the other way, a second press on an open editor and a
//   drag inside it are the editor's, a disabled row does nothing, the cursor is SizeHorCursor over the box;
// - keys_gui: the name selects (the drawn name goes one colour up), + = - _ and the keypad's move one step (ten: keypad Shift), 500 ms merge into one step, the ends
//   do nothing, an inverted control goes the other way, an open editor or a held press take no key, Esc, another row, the focus leaving and hiding let go, a photo
//   change does not, Esc in crop mode cancels the crop;
// - undo_mix: scrubs, keys, track drags, typed values, a crop angle: over ten steps undone to the start and redone, the record has no new key;
// - standard (R95): the saved picture of each of the eight photos (six as opened, two edited): file name rule, the Preview frame of a reopen (the hold cleared) is
//   the Fit size and comes before the Load, its time (U1), the canvas read at the Preview and after the Load compared in dE00 (C1), the first Snap's cost (U2) and
//   file (U3) and memory (G3);
// - standard_off: another tag (an edit), another canvas size, a broken file, no catalog: today's embedded JPEG;
// - vcopy, remove_undo, catalog_switch, export_same, identity_bits: Review Focus 3 and 2;
// - pictures: --pictures <dir> saves the panel with a selected name (English and Korean, dark and light theme) for the design check.
// Exit 0 when every check passes, else 1.
int selftest_ux3(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-ux3: usage error: --selftest-ux3 <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"_b.otaru");   // the second catalog (catalog_switch)
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path files = parent / (stem + L"-files");
    for (const Pick& p : kPicks)
        if (!fs::is_regular_file(cc0 / p.file)) {
            print_line(std::string("selftest-ux3: not a CC0 sample: ") + u8(cc0 / p.file), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& c : {a, b})
            if (const std::string why = catalog_dir_refusal(c, root, args); !why.empty()) {
                print_line("selftest-ux3: data-dir refused: " + why, o.report);
                return 1;
            }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(files, ec);
    };
    tidy();
    {
        std::error_code ec;
        fs::create_directories(files, ec);
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(1700);
    std::string line = "selftest-ux3:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=FAILED" : "=FAILED(" + why + ")") + std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-ux3: ") + name + (ok ? " ok" : " FAILED " + why), o.report);   // as it goes: a crash later keeps these
    };
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    const auto info = [&](const std::string& text) { print_line("selftest-ux3: " + text, o.report); };
    const auto closeto = [](double x, double y, double eps = 1e-9) { return std::abs(x - y) <= eps; };

    std::mutex mu;                   // guards fulls (the GPU thread writes it)
    std::deque<std::pair<JobKind, uint64_t>> fulls;   // every full render read back: its kind and the hash
    std::vector<FrameTimes> seen;    // declared before the windows: their hooks write it
    size_t errors = 0;
    int box_mode = 1;                // 1: OK, else Cancel
    std::optional<ExportDone> exported;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_copy_dialog = [](CopyDialog&) { return true; };
        n->show_box = [&](QMessageBox& m) {
            const QString want = qtr(box_mode == 1 ? Str::Ok : Str::Cancel);
            for (QAbstractButton* btn : m.buttons())
                if (btn->text() == want) btn->click();
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        n->on_export = [&](const ExportDone& d) { exported = d; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            const uint64_t h = hash_floats(px);
            std::lock_guard lk(mu);
            fulls.emplace_back(k, h);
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
    const auto next_full = [&](size_t from, JobKind k) -> uint64_t {   // the hash of the first full render of kind k at index >= from, waited for
        const auto find = [&]() -> uint64_t {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].first == k) return fulls[i].second;
            return 0;
        };
        pump_until([&] { return find() != 0; }, Clock::now() + std::chrono::seconds(30));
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
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    // A key as Qt delivers it: a shortcut first (the focus widget may take the ShortcutOverride, or an enabled action has it), else the key press to the focus widget
    const auto press_key = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QWidget* f = w->focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(w.get());
        const auto deliver = [&] {
            QKeyEvent down(QEvent::KeyPress, k, m), up(QEvent::KeyRelease, k, m);
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
        };
        QKeyEvent over(QEvent::ShortcutOverride, k, m);
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) return deliver();
        const QKeySequence seq(QKeyCombination(m & ~Qt::KeypadModifier, Qt::Key(k)));
        for (QAction* act : w->findChildren<QAction*>())
            if (act->isEnabled() && act->shortcuts().contains(seq)) return act->trigger();
        deliver();
    };
    const auto shortcut_of = [&](int k, Qt::KeyboardModifiers m) {   // an action with this shortcut
        const QKeySequence seq(QKeyCombination(m & ~Qt::KeypadModifier, Qt::Key(k)));
        for (QAction* act : w->findChildren<QAction*>())
            if (act->shortcuts().contains(seq)) return true;
        return false;
    };
    const auto mouse_m = [&](QWidget* to, QEvent::Type t, QPointF p, Qt::KeyboardModifiers m) {
        const bool held = t != QEvent::MouseButtonRelease;
        send(to, new QMouseEvent(t, p, to->mapToGlobal(p), Qt::LeftButton, held ? Qt::LeftButton : Qt::NoButton, m));
    };
    const auto P = [&]() -> Panel& { return w->adjustments(); };
    const auto H = [&]() -> const History& { return w->history(); };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        P().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto wait_zoom_gone = [&] { wait_zoom_text_gone(*w); };
    const auto capture = [&]() -> std::optional<NavImage> {
        wait_zoom_gone();
        std::optional<NavImage> pic;
        w->capture_canvas([&](const NavImage& v) { pic = v; });
        pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return pic;
    };
    const auto row_of = [&](std::string_view id) { return P().slider(id); };
    const auto show = [&](SliderRow* r) {   // the row in view, laid out
        P().ensureWidgetVisible(r);
        settle(40);
    };
    const auto name_point = [&](const SliderRow* r) { return QPointF(theme::kPanelPad + 12, r->height() / 2.0); };
    const auto box_point = [&](const SliderRow* r) { return r->value_rect().center(); };
    const auto click_name = [&](SliderRow* r) {
        mouse_m(r, QEvent::MouseButtonPress, name_point(r), Qt::NoModifier);
        mouse_m(r, QEvent::MouseButtonRelease, name_point(r), Qt::NoModifier);
    };
    const auto focus_out = [&](SliderRow* r, Qt::FocusReason why_) {   // what Qt sends when the focus goes elsewhere in an active window
        QFocusEvent out(QEvent::FocusOut, why_);
        QCoreApplication::sendEvent(r, &out);
    };

    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-ux3: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    {
        const QSize cs = w->canvas()->device_size();
        info(std::format("canvas={}x{} dpr={:.2f}", cs.width(), cs.height(), w->canvas()->devicePixelRatioF()));
    }

    // ---- scrub_gui, the row with no photo: a disabled row does nothing
    why.clear();
    {
        SliderRow* wb = row_of("wb_temperature_k");
        note("wb_row", wb != nullptr);
        if (wb) {
            note("wb_disabled", !wb->isEnabled());
            const size_t steps0 = H().steps();
            const QPointF p = wb->value_rect().center();
            send(wb, hover(wb, p));
            note("cursor_off", wb->cursor().shape() != Qt::SizeHorCursor);
            mouse_m(wb, QEvent::MouseButtonPress, p, Qt::NoModifier);
            mouse_m(wb, QEvent::MouseMove, p + QPointF(12, 0), Qt::NoModifier);
            mouse_m(wb, QEvent::MouseButtonRelease, p + QPointF(12, 0), Qt::NoModifier);
            note("disabled_nothing", !wb->editor() && !wb->held() && H().steps() == steps0);
        }
        check("scrub_disabled", why.empty(), why);
    }

    w->import_files({cc0 / kPicks[0].file, cc0 / kPicks[1].file, cc0 / kPicks[2].file, cc0 / kPicks[3].file, cc0 / kPicks[4].file, cc0 / kPicks[5].file,
                     cc0 / kPicks[6].file, cc0 / kPicks[7].file});
    loaded();
    if (w->source().photos.size() != std::size(kPicks)) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const auto index_of = [&](const char* file) -> size_t {
        const std::vector<PhotoRef>& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path.filename() == fs::path(file)) return i;
        return size_t(-1);
    };
    const auto open_at = [&](size_t i) {
        const uint64_t g0 = w->generation();
        w->show_index(i);
        pump_until([&] { return w->generation() != g0; }, Clock::now() + std::chrono::seconds(5));   // the new photo's generation is the one loaded() must wait for
        return loaded();
    };
    const auto ref_at = [&](size_t i) { return w->source().photos[i]; };
    open_at(index_of(kPicks[0].file));
    wait_idle();

    // ---- scrub_gui
    why.clear();
    {
        SliderRow* r = row_of("exposure_ev");
        note("row", r != nullptr);
        if (r) {
            show(r);
            const Control& c = r->control();
            const double v0 = r->value();
            const size_t steps0 = H().steps();
            const QPointF p0 = box_point(r);
            // a hover shows the cursor
            send(r, hover(r, p0));
            note("cursor_box", r->cursor().shape() == Qt::SizeHorCursor);
            send(r, hover(r, QPointF(theme::kPanelPad + 12, r->height() / 2.0)));
            note("cursor_name", r->cursor().shape() != Qt::SizeHorCursor);
            // inside the threshold: the editor stays open, nothing changes
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            note("editor_opened", r->editor() != nullptr);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(2, 0), Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonRelease, p0 + QPointF(2, 0), Qt::NoModifier);
            note("inside_editor_open", r->editor() != nullptr && !r->held() && closeto(r->value(), v0) && H().steps() == steps0);
            // a second press on the open editor, a drag, are the editor's (no scrub)
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(20, 0), Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonRelease, p0 + QPointF(20, 0), Qt::NoModifier);
            note("second_press_no_scrub", r->editor() != nullptr && !r->held() && closeto(r->value(), v0) && H().steps() == steps0);
            if (r->editor()) {
                QLineEdit* ed = r->editor();
                const QPointF e0(8, ed->height() / 2.0);
                send(ed, mouse(ed, QEvent::MouseButtonPress, e0));
                send(ed, mouse(ed, QEvent::MouseMove, e0 + QPointF(25, 0)));
                send(ed, mouse(ed, QEvent::MouseButtonRelease, e0 + QPointF(25, 0)));
                note("editor_drag_text", r->editor() == ed && !r->held() && closeto(r->value(), v0) && H().steps() == steps0);
            }
            r->commit_edit();
            settle(60);
            // past it: the editor closes, the value follows
            const auto t0 = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(4, 0), Qt::NoModifier);
            note("scrub_editor_closed", r->editor() == nullptr && r->held() && P().dragging());
            note("scrub_4px", closeto(r->value(), key_step(c, v0, 4)) && closeto(r->value(), v0 + 4 * c.step, 1e-6));
            note("scrub_focus", w->focusWidget() == r);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(10, 0), Qt::NoModifier);
            note("scrub_10px", closeto(r->value(), key_step(c, v0, 10)));
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(-10, 0), Qt::NoModifier);
            note("scrub_back", closeto(r->value(), key_step(c, v0, -10)));
            // the ends stop it
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(5000, 0), Qt::NoModifier);
            note("end_max", closeto(r->value(), c.max));
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(-5000, 0), Qt::NoModifier);
            note("end_min", closeto(r->value(), c.min));
            // Shift re-anchors where it is (so it never jumps), then ten a px
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(10, 0), Qt::NoModifier);
            const double at10 = r->value();
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(10, 0), Qt::ShiftModifier);
            note("shift_no_jump", closeto(r->value(), at10));
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(12, 0), Qt::ShiftModifier);
            note("shift_ten", closeto(r->value(), key_step(c, at10, 20)));
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(7, 0), Qt::NoModifier);   // back to a value near the start
            const double last = r->value();
            settle(120);
            const bool drag_frame = std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.kind == JobKind::Drag && f.event >= t0; });
            note("drag_frames", drag_frame);
            note("no_step_during", H().steps() == steps0);
            mouse_m(r, QEvent::MouseButtonRelease, p0 + QPointF(7, 0), Qt::NoModifier);
            release_after(t0);
            note("one_step", H().steps() == steps0 + 1 && H().position() == H().steps() && H().step(steps0).control == "exposure_ev");
            note("value_kept", closeto(w->settings().exposure_ev, last) && closeto(r->value(), last));
            note("not_held_after", !r->held() && !P().dragging());
            // a scrub back to the start value: no new step
            const size_t steps1 = H().steps();
            const auto t1 = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(5, 0), Qt::NoModifier);
            mouse_m(r, QEvent::MouseMove, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonRelease, p0, Qt::NoModifier);
            release_after(t1);
            note("back_at_start_no_step", H().steps() == steps1);
            // an inverted control goes the other way: the track's right is the value's lower end
            if (SliderRow* inv = row_of("print_exposure")) {
                show(inv);
                note("inverted", inv->control().inverted);
                const double iv0 = inv->value();
                const size_t isteps = H().steps();
                const QPointF q0 = box_point(inv);
                const auto t2 = Clock::now();
                mouse_m(inv, QEvent::MouseButtonPress, q0, Qt::NoModifier);
                mouse_m(inv, QEvent::MouseMove, q0 + QPointF(5, 0), Qt::NoModifier);
                note("inverted_right_lower", inv->value() < iv0 && closeto(inv->value(), key_step(inv->control(), iv0, -5)));
                mouse_m(inv, QEvent::MouseMove, q0 + QPointF(-5, 0), Qt::NoModifier);
                note("inverted_left_higher", inv->value() > iv0 && closeto(inv->value(), key_step(inv->control(), iv0, 5)));
                mouse_m(inv, QEvent::MouseButtonRelease, q0 + QPointF(-5, 0), Qt::NoModifier);
                release_after(t2);
                note("inverted_one_step", H().steps() == isteps + 1 && H().step(isteps).control == "print_exposure");
            } else {
                note("inverted_row", false);
            }
            // a double-click on the open editor's first press: reset, as today (P8-R21)
            const size_t steps2 = H().steps();
            const auto t3 = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonRelease, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonDblClick, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseButtonRelease, p0, Qt::NoModifier);
            release_after(t3);
            note("dblclick_reset", closeto(w->settings().exposure_ev, c.def) && H().steps() == steps2 + 1 && !r->editor());
        }
        check("scrub_gui", why.empty(), why);
    }
    settle(700);

    // ---- keys_gui
    why.clear();
    {
        SliderRow* r = row_of("exposure_ev");
        SliderRow* other = row_of("edit_contrast");
        note("rows", r && other);
        if (r && other) {
            show(r);
            const Control& c = r->control();
            for (const int k : {int(Qt::Key_Plus), int(Qt::Key_Equal), int(Qt::Key_Minus), int(Qt::Key_Underscore)})
                note("no_shortcut", !shortcut_of(k, Qt::NoModifier) && !shortcut_of(k, Qt::ShiftModifier));
            const auto v = [&] { return w->settings().exposure_ev; };
            // select: the flag and the drawn name colour
            const auto name_ink = [&](SliderRow* row) {
                const double dpr = row->devicePixelRatioF();
                const QImage img = row->grab().toImage();
                const QRect box(int(theme::kPanelPad * dpr), 0, int(theme::kNameColumn * dpr), img.height());
                return ink_of(img, box, img.pixel(1, 1));
            };
            const auto dist = [](QRgb x, QColor y) { return std::abs(qRed(x) - y.red()) + std::abs(qGreen(x) - y.green()) + std::abs(qBlue(x) - y.blue()); };
            const QRect geo0 = r->geometry();
            const Ink plain = name_ink(r);
            click_name(r);
            note("selected", r->selected() && !other->selected());
            note("focus_on_row", w->focusWidget() == r);
            const Ink lit = name_ink(r);
            {
                const int dv = dist(lit.colour, style::colour(style::ui().text)), dn = dist(lit.colour, style::colour(style::ui().name));
                const int pv = dist(plain.colour, style::colour(style::ui().text)), pn = dist(plain.colour, style::colour(style::ui().name));
                info(std::format("name colour lit={:06x} plain={:06x} lit(value,name)=({},{}) plain(value,name)=({},{})", lit.colour & 0xffffff, plain.colour & 0xffffff, dv, dn, pv, pn));
                note("name_colour_up", dv < dn && pn < pv);
            }
            note("no_move", r->geometry() == geo0 && lit.rows == plain.rows && lit.width == plain.width);
            // the value box press and the track press are no name click; a gap press selects nothing
            // another name: it moves (Qt sends the first row's focus out when the focus goes to the other row)
            show(other);
            click_name(other);
            focus_out(r, Qt::MouseFocusReason);
            note("moves_on", other->selected() && !r->selected());
            focus_out(other, Qt::PopupFocusReason);
            note("popup_keeps", other->selected());
            focus_out(other, Qt::OtherFocusReason);
            note("focus_out_lets_go", !other->selected());
            show(r);
            click_name(r);
            // the keys: + = - _ and the keypad, one step each; a step in the History
            const size_t steps0 = H().steps();
            double expect = v();
            const auto expect_key = [&](const char* part, int k, Qt::KeyboardModifiers m, int steps) {
                const auto t = Clock::now();
                const size_t n0 = H().steps();
                press_key(k, m);
                release_after(t);
                expect = key_step(c, expect, steps);
                const bool ok = closeto(v(), expect) && closeto(r->value(), expect);
                if (!ok) why += std::format("[{} {} vs {}]", part, v(), expect);
                note(part, ok && H().steps() >= n0);
            };
            settle(600);
            expect_key("plus", Qt::Key_Plus, Qt::NoModifier, 1);
            settle(600);
            expect_key("equal", Qt::Key_Equal, Qt::NoModifier, 1);
            settle(600);
            expect_key("minus", Qt::Key_Minus, Qt::NoModifier, -1);
            settle(600);
            expect_key("underscore", Qt::Key_Underscore, Qt::ShiftModifier, -1);
            settle(600);
            expect_key("keypad_plus", Qt::Key_Plus, Qt::KeypadModifier, 1);
            settle(600);
            expect_key("keypad_shift_plus", Qt::Key_Plus, Qt::KeypadModifier | Qt::ShiftModifier, 10);
            settle(600);
            expect_key("keypad_shift_minus", Qt::Key_Minus, Qt::KeypadModifier | Qt::ShiftModifier, -10);
            settle(600);
            expect_key("main_shift_equal_one", Qt::Key_Plus, Qt::ShiftModifier, 1);
            note("still_selected", r->selected());
            note("each_a_step", H().steps() == steps0 + 8);
            // within 500 ms: one step; after a rest a new one
            settle(600);
            const size_t m0 = H().steps();
            const double mv0 = v();
            for (int i = 0; i < 4; ++i) {
                press_key(Qt::Key_Plus);
                settle(40);
            }
            release_after(Clock::now() - std::chrono::milliseconds(300));
            note("merge_one_step", H().steps() == m0 + 1 && closeto(v(), key_step(c, mv0, 4), 1e-9) && H().step(m0).nudge);
            settle(650);
            press_key(Qt::Key_Plus);
            settle(200);
            note("rest_new_step", H().steps() == m0 + 2);
            // the ends: no movement, no step
            settle(600);
            edit("exposure_ev", [&](RenderSettings& s) { s.exposure_ev = c.max; });
            wait_idle();
            settle(600);
            const size_t e0 = H().steps();
            press_key(Qt::Key_Plus);
            press_key(Qt::Key_Equal, Qt::NoModifier);
            settle(200);
            note("end_max", closeto(v(), c.max) && H().steps() == e0);
            edit("exposure_ev", [&](RenderSettings& s) { s.exposure_ev = c.min; });
            wait_idle();
            settle(600);
            const size_t e1 = H().steps();
            press_key(Qt::Key_Minus);
            settle(200);
            note("end_min", closeto(v(), c.min) && H().steps() == e1);
            edit("exposure_ev", [&](RenderSettings& s) { s.exposure_ev = c.def; });
            wait_idle();
            // an inverted control
            if (SliderRow* inv = row_of("print_exposure")) {
                show(inv);
                click_name(inv);
                focus_out(r, Qt::MouseFocusReason);
                const double iv = inv->value();
                settle(600);
                press_key(Qt::Key_Plus);
                settle(200);
                note("inverted_plus_lower", inv->value() < iv && closeto(inv->value(), key_step(inv->control(), iv, -1)));
                focus_out(inv, Qt::OtherFocusReason);
            } else {
                note("inverted_row", false);
            }
            show(r);
            click_name(r);
            // an open editor takes the keys (the row's own handler: none)
            r->begin_edit();
            const size_t d0 = H().steps();
            const double dv = v();
            send(r, new QKeyEvent(QEvent::KeyPress, Qt::Key_Plus, Qt::NoModifier));
            settle(100);
            note("editor_no_key", closeto(v(), dv) && H().steps() == d0);
            r->commit_edit();
            // a held press takes none: a scrub of the same row
            click_name(r);
            const QPointF p0 = box_point(r);
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(6, 0), Qt::NoModifier);
            const double held_v = r->value();
            send(r, new QKeyEvent(QEvent::KeyPress, Qt::Key_Plus, Qt::NoModifier));
            note("scrub_no_key", closeto(r->value(), held_v));
            mouse_m(r, QEvent::MouseButtonRelease, p0 + QPointF(6, 0), Qt::NoModifier);
            settle(700);
            // Esc, hiding and disabling let go; a name press, then Esc through the shortcut path
            show(r);
            click_name(r);
            press_key(Qt::Key_Escape);
            note("esc_lets_go", !r->selected());
            click_name(r);
            r->hide();
            note("hide_lets_go", !r->selected());
            r->show();
            settle(40);
            show(r);
            click_name(r);
            r->setEnabled(false);
            note("disable_lets_go", !r->selected());
            r->setEnabled(true);
            show(r);
            // a photo change keeps it, and the keys go on moving the same slider on the next photo
            click_name(r);
            const uint64_t g0 = w->generation();
            const size_t cur = w->current();
            settle(600);
            w->show_index(cur + 1 < w->source().photos.size() ? cur + 1 : cur - 1);
            const bool moved = pump_until([&] { return w->generation() != g0; }, Clock::now() + std::chrono::seconds(10));
            loaded();
            wait_idle();
            note("photo_changed", moved && w->current() != cur);
            SliderRow* r2 = row_of("exposure_ev");
            note("still_selected_after_photo", r2 == r && r->selected());
            const size_t n0 = H().steps();
            const double nv = v();
            settle(600);
            press_key(Qt::Key_Plus);
            settle(200);
            release_after(Clock::now() - std::chrono::milliseconds(400));
            note("keys_on_next_photo", closeto(v(), key_step(c, nv, 1)) && H().steps() == n0 + 1);
            // crop mode: Esc cancels the crop, the name stays selected
            w->set_crop_mode(true);
            settle(200);
            note("crop_on", w->crop_mode());
            show(r);
            click_name(r);
            press_key(Qt::Key_Escape);
            settle(200);
            note("crop_esc_cancels", !w->crop_mode());
            note("crop_esc_keeps_name", r->selected());
            focus_out(r, Qt::OtherFocusReason);
            open_at(index_of(kPicks[0].file));
            wait_idle();
        }
        check("keys_gui", why.empty(), why);
    }

    // ---- undo_mix
    why.clear();
    {
        const PhotoRef PA = ref_at(w->current());
        std::vector<RenderSettings> S{H().step(H().steps() ? H().steps() - 1 : 0).settings};
        S.clear();
        const size_t base = H().steps();
        const RenderSettings start_s = H().current();
        const auto stepped = [&](const char* part) {
            const bool ok = H().steps() > base + S.size() && H().position() == H().steps();
            if (ok) S.push_back(H().step(base + S.size()).settings);
            return note((std::string(part) + "#" + std::to_string(S.size())).c_str(), ok && w->settings() == S.back());
        };
        const auto scrub = [&](const char* id, int px, Qt::KeyboardModifiers m = Qt::NoModifier) {
            SliderRow* r = row_of(id);
            if (!r) return note(id, false);
            show(r);
            const QPointF p0 = box_point(r);
            const auto t = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, p0, Qt::NoModifier);
            if (m & Qt::ShiftModifier) mouse_m(r, QEvent::MouseMove, p0 + QPointF(px, 0), m);   // the first move with Shift only re-anchors
            mouse_m(r, QEvent::MouseMove, p0 + QPointF(m & Qt::ShiftModifier ? 2 * px : px, 0), m);
            settle(40);
            mouse_m(r, QEvent::MouseButtonRelease, p0 + QPointF(m & Qt::ShiftModifier ? 2 * px : px, 0), m);
            release_after(t);
            return stepped(id);
        };
        const auto keys = [&](const char* id, int k, int n, Qt::KeyboardModifiers m = Qt::NoModifier) {
            SliderRow* r = row_of(id);
            if (!r) return note(id, false);
            show(r);
            settle(650);
            const auto t = Clock::now();
            click_name(r);
            for (int i = 0; i < n; ++i) {
                press_key(k, m);
                settle(30);
            }
            release_after(t);
            focus_out(r, Qt::OtherFocusReason);
            return stepped(id);
        };
        const auto track = [&](const char* id, double dt) {
            SliderRow* r = row_of(id);
            if (!r) return note(id, false);
            show(r);
            const double t0 = slider_t(r->control(), r->value());
            const auto t = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, r->point_at(t0), Qt::NoModifier);
            for (int i = 1; i <= 5; ++i) {
                mouse_m(r, QEvent::MouseMove, r->point_at(t0 + dt * i / 5), Qt::NoModifier);
                settle(10);
            }
            mouse_m(r, QEvent::MouseButtonRelease, r->point_at(t0 + dt), Qt::NoModifier);
            release_after(t);
            return stepped(id);
        };
        const auto typed = [&](const char* id, const char* text) {
            SliderRow* r = row_of(id);
            if (!r) return note(id, false);
            show(r);
            const auto t = Clock::now();
            r->begin_edit();
            r->editor()->setText(text);
            r->editor()->setModified(true);
            send(r->editor(), new QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier));
            release_after(t);
            return stepped(id);
        };
        scrub("exposure_ev", 12);
        keys("exposure_ev", Qt::Key_Plus, 3);
        track("edit_contrast", 0.3);
        typed("edit_vibrance", "25");
        scrub("print_exposure", 6, Qt::ShiftModifier);
        keys("edit_contrast", Qt::Key_Minus, 2);
        scrub("exposure_ev", -9);
        {   // a crop angle step, as scene's
            SliderRow* angle = P().slider("crop_angle");
            if (!angle) {
                note("angle", false);
            } else {
                const auto t = Clock::now();
                angle->on_value(3.0, true, false);
                settle(60);
                angle->on_value(3.0, false, false);
                settle(200);
                release_after(t);
                wait_idle();
                stepped("crop_angle");
            }
        }
        keys("edit_vibrance", Qt::Key_Plus, 2, Qt::KeypadModifier | Qt::ShiftModifier);
        scrub("edit_vibrance", -7);
        track("exposure_ev", -0.1);
        keys("print_exposure", Qt::Key_Minus, 2);   // inverted: the scrub above left it at its low end, so - (down, which is up here) moves it
        scrub("exposure_ev", 4);
        note("ten_steps", S.size() >= 10);
        wait_idle();
        const auto go = [&](Qt::Key k, size_t to) {   // Ctrl+Z / Ctrl+Y one step: the History position, the window's settings, the panel
            if (QWidget* f = w->focusWidget()) f->clearFocus();
            const auto t = Clock::now();
            press_key(k, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            const RenderSettings& want = to == base ? start_s : S[to - base - 1];
            const bool ok = H().position() == to && w->settings() == want && P().shows(want) && f && f->settings == want;
            if (!ok) why += std::format("[at{}:pos={}]", to, H().position());
            return note("walk", ok);
        };
        const size_t n = H().steps();
        for (size_t k = n; k-- > base;)
            if (!go(Qt::Key_Z, k)) break;
        for (size_t k = base + 1; k <= n; ++k)
            if (!go(Qt::Key_Y, k)) break;
        // the record: no new key, the same version
        w->edits()->flush();
        try {
            const fs::path rec = w->edits()->dir() / (photo_key(PA) + ".json");
            const Json file = Json::parse(bytes_of(rec));
            const Json plain = record_json(PhotoRecord{PA, RenderSettings{}, {}, 0, false});
            std::set<std::string> fk, pk;
            for (auto it = file.begin(); it != file.end(); ++it) fk.insert(it.key());
            for (auto it = plain.begin(); it != plain.end(); ++it) pk.insert(it.key());
            note("record_keys", fk == pk);
            note("record_version", file.value("version", -1) == plain.value("version", -2));
            std::set<std::string> sk;
            bool uniform = file.contains("steps") && file["steps"].is_array() && file["steps"].size() >= n;
            if (uniform)
                for (const Json& st : file["steps"]) {
                    std::set<std::string> k;
                    for (auto it = st.begin(); it != st.end(); ++it) k.insert(it.key());
                    if (sk.empty()) sk = k;
                    uniform = uniform && k == sk;
                }
            note("record_steps_uniform", uniform && sk.size() <= 4);
        } catch (const std::exception& e) {
            note("record_read", false);
            why += std::string("[") + e.what() + "]";
        }
        info(std::format("undo_mix steps={}", n - base));
        check("undo_mix", why.empty(), why);
    }
    // the edits above and the keys_gui ones must not leave the photos edited for what follows: Reset Settings (a library step) on the two they touched
    // plan 22b (ef19f90, kept by plan 22c): Reset Settings is film None, which Carry Settings took to every photo opened after it, so the standard line below
    // measured film None pictures; the test's Portra start (start_on_film) is put back on them, so the photos carry the film and its grain as they did when the test started
    const auto reset_to_start = [&] {
        w->action(Act::ResetSettings)->trigger();
        wait_idle();
        w->settings_changed(portra_start(app_default_settings()), Change{});
        wait_idle();
    };
    for (const char* f : {kPicks[0].file, kPicks[4].file}) {
        open_at(index_of(f));
        reset_to_start();
    }
    open_at(index_of(kPicks[5].file));
    wait_idle();

    // ---- standard (R95): the saved pictures of the eight photos
    const double dpr = w->canvas()->devicePixelRatioF();
    const auto canvas_size = [&] { return w->canvas()->device_size(); };
    const auto fit_rect_for = [&](int fw, int fh) {
        const QSize cs = canvas_size();
        const int inset = int(std::lround(theme::kCanvasInset * dpr));
        return display::image_rect(display::fit_view(fw, fh, cs.width(), cs.height(), inset), fw, fh, cs.width(), cs.height());
    };
    struct Name {   // a saved file's name, taken apart
        std::string tag;
        int iw = 0, ih = 0, pw = 0, ph = 0;
        bool ok = false;
    };
    const auto name_of = [&](const fs::path& f) {
        Name n;
        const std::string s = f.filename().string();
        char tag[40] = {};
        if (s.size() > 34 && std::sscanf(s.c_str() + 17, "%16[0-9a-f]_%dx%d_%dx%d.otp", tag, &n.iw, &n.ih, &n.pw, &n.ph) == 5) n.ok = true;
        n.tag = tag;
        return n;
    };
    const auto store = [&]() -> StandardStore* { return w->standard_store(); };
    const auto tag_now = [&](const PhotoRef& ref) {
        return film_key_hex(standard_tag(photo_id(ref), w->settings(), w->output_gamut(), engine_stamp()));
    };
    // the photo's file with the tag of what is on screen now (the settle's snap written); empty on a timeout
    const auto wait_file = [&](const PhotoRef& ref, int seconds = 40) -> fs::path {
        const std::string want = tag_now(ref);
        fs::path got;
        pump_until(
            [&] {
                if (!store()) return false;
                const fs::path f = store()->find(photo_id(ref));
                if (f.empty() || name_of(f).tag != want) return false;
                got = f;
                return true;
            },
            Clock::now() + std::chrono::seconds(seconds));
        return got;
    };
    const auto frames_of = [&](uint64_t g, JobKind k) {
        std::vector<FrameTimes> v;
        for (const FrameTimes& f : w->renderer()->frames())
            if (f.generation == g && f.kind == k) v.push_back(f);
        return v;
    };
    // to another photo far enough that the loader's hold lets this one go
    const auto far_from = [&](size_t i) {
        const size_t n = w->source().photos.size();
        size_t best = 0, bd = 0;
        for (size_t k = 0; k < n; ++k) {
            const size_t d = k > i ? k - i : i - k;
            if (d > bd) bd = d, best = k;
        }
        return best;
    };
    const auto held_has = [&](const PhotoRef& ref) {
        for (const fs::path& p : w->loader()->held())
            if (p == ref.path) return true;
        return false;
    };
    const auto rec_text = [&](const PhotoRef& ref) {   // the photo's record: where it names exposure_ev (the Fuji line's diagnosis)
        w->edits()->flush();
        const std::string s = bytes_of(w->edits()->dir() / (photo_key(ref) + ".json"));
        std::string out = std::format("record {} bytes", s.size());
        for (size_t k = s.find("\"exposure_ev\""), n = 0; k != std::string::npos && n < 6; k = s.find("\"exposure_ev\"", k + 1), ++n) out += " | " + s.substr(k, 26);
        return out;
    };
    struct Shot {
        std::string name;
        bool edited = false, used = false, before_load = false, cap_ok = false, fit_ok = false, held_gone = false;
        double u1 = -1;
        int pw = 0, ph = 0, rw = 0, rh = 0;
        Stats de;
        uintmax_t bytes = 0;
    };
    std::vector<Shot> shots;
    Sampler sampler;
    double snap_ms = -1, write_ms = -1, ws_inc = -1, dev_now_inc = 1e9, dev_peak0 = -1, dev_peak1 = -1, snap_dev_now0 = -1, snap_dev_now1 = -1;
    uintmax_t snap_bytes = 0;
    why.clear();
    {
        for (size_t slot = 0; slot < std::size(kPicks); ++slot) {
            const Pick& pk = kPicks[slot];
            Shot sh;
            sh.name = pk.file;
            sh.edited = pk.edited;
            const size_t i = index_of(pk.file);
            const PhotoRef ref = ref_at(i);
            open_at(i);
            const uint64_t g_first = w->generation();
            if (pk.edited) {
                const auto t = Clock::now();
                if (w->settings().exposure_ev != 0.0)   // Carry Settings gave this unedited photo the photo before's +0.4: back to the start first, so the edit below is a step of its own
                    reset_to_start();
                const double before_ev = w->settings().exposure_ev;
                edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.4; });
                release_after(t);
                info(std::format("standard {} edit: exposure_ev {} -> settings {} history current {} steps {} position {} panel row {}", pk.file, before_ev, w->settings().exposure_ev,
                                 H().current().exposure_ev, H().steps(), H().position(), row_of("exposure_ev") ? row_of("exposure_ev")->value() : -99.0));
            }
            const bool measuring = snap_ms < 0;   // the first Snap of this run that is seen from before it starts (a photo whose picture is in the store already has none)
            if (measuring) {
                sampler.v.clear();
                const auto gs0 = w->renderer()->gpu_stats();
                snap_dev_now0 = gs0.device_now_mib;
                dev_peak0 = gs0.device_peak_mib;
                sampler.dev = [&] { return w->renderer()->gpu_stats().device_now_mib; };
                sampler.start();
            }
            const fs::path f1 = wait_file(ref);
            const Json json_at_file = render_settings_json(w->settings());
            if (pk.edited) info(std::format("standard {} edited: history steps {} position {}; {}", pk.file, H().steps(), H().position(), rec_text(ref)));
            const Clock::time_point t_file = Clock::now();
            if (measuring) {
                sampler.stop();
                const auto gs1 = w->renderer()->gpu_stats();
                snap_dev_now1 = gs1.device_now_mib;
                dev_peak1 = gs1.device_peak_mib;
                const std::vector<FrameTimes> sf = frames_of(g_first, JobKind::Snap);
                if (!sf.empty()) {
                    const FrameTimes& s = sf.back();
                    snap_ms = ms_of(s.canvas - s.start);
                    write_ms = ms_of(t_file - s.canvas);
                    std::lock_guard lk(sampler.mu);
                    double base_ws = -1, peak = -1, dev_before = -1, dev_after = -1;
                    for (const auto& sm : sampler.v) {
                        if (sm.t < s.start) base_ws = sm.ws, dev_before = sm.dev;
                        if (sm.t >= s.start - std::chrono::milliseconds(2) && sm.t <= t_file) peak = std::max(peak, sm.ws);
                        if (sm.t <= t_file) dev_after = sm.dev;
                    }
                    if (dev_before >= 0 && dev_after >= 0) dev_now_inc = dev_after - dev_before;
                    ws_inc = base_ws >= 0 && peak >= 0 ? peak - base_ws : -1;
                }
            }
            note("file_written", !f1.empty());
            if (f1.empty()) {
                shots.push_back(sh);
                continue;
            }
            std::error_code ec;
            sh.bytes = fs::file_size(f1, ec);
            if (measuring && snap_ms >= 0) snap_bytes = sh.bytes;
            const Name nm = name_of(f1);
            note("file_name", nm.ok);
            // the photo's name: <photo_key>_<tag>_<imgw>x<imgh>_<pw>x<ph>.otp, the folder its first two hex digits
            note("file_folder", f1.parent_path().filename().string() == photo_key(ref).substr(0, 2) && f1.filename().string().starts_with(photo_key(ref) + "_") &&
                                    f1.parent_path().parent_path().filename() == L"standard");
            const std::vector<FrameTimes> loads = frames_of(g_first, JobKind::Load);
            FrameTimes full = loads.empty() ? FrameTimes{} : loads.back();
            if (loads.empty()) {   // the Load frame is not in the log: the file's own name says the full output's size (reported)
                info(std::format("standard {}: no Load frame of generation {} in the log, size from the file name", pk.file, g_first));
                full.width = nm.iw, full.height = nm.ih;
            }
            // the size the canvas gives it now (the Release after an edit shows the same output size)
            const display::CanvasRect fr = fit_rect_for(full.width, full.height);
            sh.rw = fr.w;
            sh.rh = fr.h;
            note("file_sizes", nm.ok && nm.iw == full.width && nm.ih == full.height && std::abs(nm.pw - fr.w) <= 2 && std::abs(nm.ph - fr.h) <= 2);
            // leave for a far photo, so the loader's hold lets this one go; then reopen it
            const size_t k = far_from(i);
            open_at(k);
            sh.held_gone = !held_has(ref);
            note("hold_cleared", sh.held_gone);
            settle(100);
            const uint64_t reads0 = w->loader()->saved_reads();
            const auto t_click = Clock::now();
            w->show_index(i);
            const uint64_t g = w->generation();
            const bool got_preview = pump_until([&] { return first_frame(g, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
            std::optional<FrameTimes> pv;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Preview) {
                    pv = f;
                    break;
                }
            if (!got_preview || !pv) {
                note("preview_frame", false);
                pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
                shots.push_back(sh);
                continue;
            }
            sh.u1 = ms_of(pv->presented - t_click);
            sh.pw = pv->width;
            sh.ph = pv->height;
            sh.used = w->loader()->saved_reads() == reads0 + 1;
            sh.fit_ok = std::abs(pv->width - fr.w) <= 2 && std::abs(pv->height - fr.h) <= 2 && pv->width == nm.pw && pv->height == nm.ph;
            // the canvas as it shows the saved picture (before the Load): the View frame taken after the capture call must have drawn that source
            const auto t_cap = Clock::now();
            std::optional<NavImage> pic1;
            w->capture_canvas([&](const NavImage& v) { pic1 = v; });
            pump_until([&] { return pic1.has_value(); }, Clock::now() + std::chrono::seconds(10));
            bool cap1 = false;
            for (const FrameTimes& f : w->renderer()->frames())
                if (f.generation == g && f.kind == JobKind::View && f.event >= t_cap) {
                    cap1 = f.width == pv->width && f.height == pv->height;
                    break;
                }
            sh.cap_ok = cap1;
            const bool loaded_now = pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
            if (!sh.used) {
                const Json now = render_settings_json(w->settings());
                std::string diff;
                for (auto it = now.begin(); it != now.end(); ++it)
                    if (!json_at_file.contains(it.key()) || json_at_file[it.key()] != it.value())
                        diff += " [" + it.key() + ": file " + (json_at_file.contains(it.key()) ? json_at_file[it.key()].dump() : std::string("-")).substr(0, 300) + " now " +
                                it.value().dump().substr(0, 300) + "]";
                info(std::format("standard {} after its Load: history steps {} position {}; {}", pk.file, H().steps(), H().position(), rec_text(ref)));
                info("standard " + std::string(pk.file) + ": settings (after its Load) that differ from the ones at the saved picture:" + diff);
            }
            if (!sh.used) info(std::format("standard {}: not used. file tag {}, tag of the settings now {}, file sizes {}x{} {}x{}, canvas {}x{}", pk.file, nm.tag, tag_now(ref), nm.iw, nm.ih,
                                           nm.pw, nm.ph, canvas_size().width(), canvas_size().height()));
            sh.before_load = false;
            if (loaded_now)
                for (const FrameTimes& f : seen)
                    if (f.generation == g && f.kind == JobKind::Load) {
                        sh.before_load = f.presented >= pv->presented;
                        break;
                    }
            settle(300);
            const std::optional<NavImage> pic2 = capture();
            if (pic1 && pic2 && pic1->width == pic2->width && pic1->height == pic2->height && pic1->width > 0) {
                const display::CanvasRect rr = fit_rect_for(full.width, full.height);
                std::vector<double> d;
                d.reserve(size_t(rr.w) * size_t(rr.h));
                for (int y = rr.y; y < rr.y + rr.h; ++y)
                    for (int x = rr.x; x < rr.x + rr.w; ++x) {
                        double l1[3], l2[3];
                        const size_t at = size_t(y) * size_t(pic1->width) + size_t(x);
                        lab_of(pic1->bgra[at], l1);
                        lab_of(pic2->bgra[at], l2);
                        d.push_back(dm::de2000(l1, l2));
                    }
                if (slot == 4 || slot == 5) {   // where the two pictures differ: the mean dE00 with the second shifted by dx, dy px (every 3rd pixel), and the pictures
                    std::string row;
                    for (int dy = -2; dy <= 2; ++dy)
                        for (int dx = -2; dx <= 2; ++dx) {
                            double sum = 0;
                            int n = 0;
                            for (int y = rr.y + 4; y < rr.y + rr.h - 4; y += 3)
                                for (int x = rr.x + 4; x < rr.x + rr.w - 4; x += 3) {
                                    double l1[3], l2[3];
                                    lab_of(pic1->bgra[size_t(y) * size_t(pic1->width) + size_t(x)], l1);
                                    lab_of(pic2->bgra[size_t(y + dy) * size_t(pic1->width) + size_t(x + dx)], l2);
                                    sum += dm::de2000(l1, l2);
                                    ++n;
                                }
                            row += std::format(" ({},{})={:.3f}", dx, dy, sum / n);
                        }
                    info(std::format("standard {}: dE00 mean with pic2 shifted:{}", pk.file, row));
                    if (!o.pictures.empty()) {
                        for (int k = 0; k < 2; ++k) {
                            const NavImage& im = k == 0 ? *pic1 : *pic2;
                            QImage(reinterpret_cast<const uchar*>(im.bgra.data()), im.width, im.height, im.width * 4, QImage::Format_ARGB32)
                                .save(QString::fromStdWString((o.pictures / (std::wstring(L"debug_") + std::to_wstring(slot) + (k == 0 ? L"_saved.png" : L"_full.png"))).wstring()));
                        }
                    }
                }
                if (!d.empty()) {
                    double sum = 0, mx = 0;
                    for (const double v : d) sum += v, mx = std::max(mx, v);
                    sh.de.mean = sum / double(d.size());
                    sh.de.max = mx;
                    sh.de.p99 = percentile(d, 0.99);
                }
            }
            shots.push_back(sh);
            wait_idle();
        }
        // the numbers of every photo, then the pass rule
        bool all_ok = shots.size() == std::size(kPicks);
        std::vector<double> u1s;
        for (const Shot& s : shots) {
            info(std::format("standard photo={} edited={} used={} fit={}x{} preview={}x{} fit_ok={} before_load={} capture_ok={} hold_cleared={} u1_ms={:.1f} bytes={} "
                             "dE00_mean={:.3f} p99={:.3f} max={:.3f}",
                             s.name, s.edited, s.used, s.rw, s.rh, s.pw, s.ph, s.fit_ok, s.before_load, s.cap_ok, s.held_gone, s.u1, s.bytes, s.de.mean, s.de.p99,
                             s.de.max));
            const bool ok = s.used && s.fit_ok && s.before_load && s.cap_ok && s.held_gone && s.de.mean >= 0 && s.de.mean <= 0.5 && s.de.p99 <= 2.0 && s.de.max <= 3.0;
            if (!ok) why += "[" + s.name + (s.used ? "" : " not_used") + (s.fit_ok ? "" : " fit") + (s.before_load ? "" : " order") + (s.cap_ok ? "" : " capture") +
                            (s.held_gone ? "" : " hold") + (s.de.mean >= 0 && s.de.mean <= 0.5 && s.de.p99 <= 2.0 && s.de.max <= 3.0 ? "" : " dE") + "]";
            all_ok = all_ok && ok;
            if (s.u1 >= 0) u1s.push_back(s.u1);
        }
        if (!u1s.empty()) info(std::format("standard u1_ms_median={:.1f}", median_of(u1s)));
        info(std::format("snap snap_ms={:.1f} write_ms={:.1f} file_bytes={} (U2, U3)", snap_ms, write_ms, snap_bytes));
        info(std::format("memory snap_working_set_increase_mib={:.1f} snap_device_now_increase_mib={:.1f} device_peak_mib={:.1f}->{:.1f} device_now_mib={:.1f}->{:.1f}", ws_inc,
                         dev_now_inc, dev_peak0, dev_peak1, snap_dev_now0, snap_dev_now1));
        note("eight_photos", all_ok);
        check("standard", why.empty(), why);
        const bool mem_ok = ws_inc >= 0 && ws_inc <= 45.0 && dev_now_inc <= 16.0 + 1.0;
        why.clear();
        note("working_set_45", ws_inc >= 0 && ws_inc <= 45.0);
        note("device_one_line", dev_now_inc <= 17.0);
        note("snap_measured", snap_ms >= 0);
        (void)mem_ok;
        check("memory", why.empty(), why);
    }

    // ---- standard_off: the embedded JPEG when it does not fit (R95: "no match is today's")
    why.clear();
    {
        const size_t ia = index_of(kPicks[0].file), ib = index_of(kPicks[5].file), ic = index_of(kPicks[3].file);
        // an edit: the photo changed after its picture was saved (back out before the settle writes another)
        const PhotoRef ra = ref_at(ia);
        open_at(ia);
        wait_file(ra);
        const fs::path file_a = store() ? store()->find(photo_id(ra)) : fs::path{};
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.55; });
        settle(150);   // not 600 ms: the snap does not run for this change before the photo is left
        open_at(far_from(ia));
        settle(100);
        const uint64_t reads0 = w->loader()->saved_reads();
        const auto t0 = Clock::now();
        w->show_index(ia);
        const uint64_t g = w->generation();
        pump_until([&] { return first_frame(g, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
        std::optional<FrameTimes> pv;
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == JobKind::Preview) {
                pv = f;
                break;
            }
        const display::CanvasRect fr = fit_rect_for(7028, 4688);
        note("edit_embedded", pv && w->loader()->saved_reads() == reads0 && std::abs(pv->width - fr.w) > 8);
        const double p1_ms = pv ? ms_of(pv->presented - t0) : -1;
        pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        info(std::format("standard_off embedded_preview={}x{} p1_ms={:.1f} (the open with another tag)", pv ? pv->width : 0, pv ? pv->height : 0, p1_ms));
        wait_idle();
        (void)file_a;
        // another canvas size: resized, then left at once
        const PhotoRef rb = ref_at(ib);
        open_at(ib);
        const fs::path file_b = wait_file(rb);
        const QSize cs0 = canvas_size();
        w->resize(w->width(), w->height() - 260);   // the Fit rectangle of these photos is as high as the canvas: its height has to change
        const bool resized = pump_until([&] { return canvas_size() != cs0; }, Clock::now() + std::chrono::seconds(10));
        note("resized", resized);
        w->show_index(far_from(ib));
        pump_until([&] { return first_frame(w->generation(), JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        const uint64_t reads1 = w->loader()->saved_reads();
        w->show_index(ib);
        const uint64_t g2 = w->generation();
        pump_until([&] { return first_frame(g2, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
        std::optional<FrameTimes> pv2;
        for (const FrameTimes& f : seen)
            if (f.generation == g2 && f.kind == JobKind::Preview) {
                pv2 = f;
                break;
            }
        info(std::format("standard_off resize: canvas {}x{} -> {}x{} preview={}x{} saved_reads {} -> {} file_b_found={}", cs0.width(), cs0.height(), canvas_size().width(),
                         canvas_size().height(), pv2 ? pv2->width : 0, pv2 ? pv2->height : 0, reads1, w->loader()->saved_reads(), !file_b.empty()));
        note("resize_embedded", pv2 && w->loader()->saved_reads() == reads1 && !file_b.empty());
        pump_until([&] { return first_frame(g2, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        wait_idle();
        cover_work_area(*w);   // the screen again
        pump_until([&] { return canvas_size() == cs0; }, Clock::now() + std::chrono::seconds(10));
        wait_idle();
        // a cut file: the embedded JPEG, and the file is deleted
        const PhotoRef rc = ref_at(ic);
        open_at(ic);
        const fs::path file_c = wait_file(rc);
        note("cut_have_file", !file_c.empty());
        if (!file_c.empty()) {
            std::error_code ec;
            const uintmax_t n = fs::file_size(file_c, ec);
            fs::resize_file(file_c, n / 2, ec);
            open_at(far_from(ic));
            settle(100);
            const uint64_t reads2 = w->loader()->saved_reads();
            w->show_index(ic);
            const uint64_t g3 = w->generation();
            pump_until([&] { return first_frame(g3, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
            std::optional<FrameTimes> pv3;
            for (const FrameTimes& f : seen)
                if (f.generation == g3 && f.kind == JobKind::Preview) {
                    pv3 = f;
                    break;
                }
            const fs::path again = store() ? store()->find(photo_id(rc)) : fs::path{};
            note("cut_embedded", pv3 && w->loader()->saved_reads() == reads2);
            note("cut_deleted", again.empty());
            pump_until([&] { return first_frame(g3, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
            wait_idle();
        }
        check("standard_off", why.empty(), why);
    }

    // ---- standard_off without a catalog: no store, no folder
    why.clear();
    {
        const fs::path before = a / L"previews" / L"standard";
        std::error_code ec;
        close();
        const bool had = fs::exists(before, ec);
        const auto n_before = listing(a);
        const fs::path nocat = parent / (stem + L"-nocat");
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);
        n->config_path = app_json;
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        std::vector<FrameTimes> seen2;
        n->on_frame = [&seen2](const FrameTimes& f) { seen2.push_back(f); };
        const bool up = n->start_rendering(o.validate);
        n->show();
        cover_work_area(*n);
        pump_until([&] { return n->renderer()->ready(); }, deadline);
        note("no_catalog_no_store", up && n->standard_store() == nullptr && !n->catalog());
        n->open_photo(cc0 / kPicks[5].file);
        pump_until([&] { return std::any_of(seen2.begin(), seen2.end(), [](const FrameTimes& f) { return f.kind == JobKind::Load; }); }, Clock::now() + std::chrono::seconds(60));
        settle(1500);   // the settle timer (600 ms) and a Snap would be over by now
        const bool pre = std::any_of(seen2.begin(), seen2.end(), [&](const FrameTimes& f) { return f.kind == JobKind::Preview; });
        note("no_catalog_preview_embedded", pre && n->loader()->saved_reads() == 0);
        note("no_catalog_still_no_store", n->standard_store() == nullptr);
        n->on_frame = {};
        n->close();
        n.reset();
        note("no_folder_made", fs::exists(before, ec) == had && listing(a) == n_before && !fs::exists(nocat, ec));
        check("standard_no_catalog", why.empty(), why);
        if (const std::string up2 = start(a, /*create=*/false); !up2.empty()) {
            print_line(line + " reopen: " + up2, o.report);
            tidy();
            return 1;
        }
        if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
        loaded();
        wait_idle();
    }

    // ---- identity_bits: the Snap changes no render
    why.clear();
    {
        const size_t ia = index_of(kPicks[0].file);
        open_at(ia);
        wait_idle();
        const PhotoRef ra = ref_at(ia);
        const size_t f0 = nfull();
        const auto t = Clock::now();
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.35; });
        release_after(t);
        const uint64_t h1 = next_full(f0, JobKind::Release);
        const RenderThread::InputStats st1 = w->renderer()->input_stats();
        const fs::path file = wait_file(ra);   // the snap of this render has run
        settle(300);
        const RenderThread::InputStats st2 = w->renderer()->input_stats();
        note("snap_ran", !file.empty());
        note("inputs_same_over_snap", st1.full == st2.full && st1.preview == st2.preview && st1.lens_frames == st2.lens_frames && st1.lens_src_builds == st2.lens_src_builds &&
                                          st1.lens_src_px == st2.lens_src_px);
        // the same settings rendered again (undo, redo): the same output bits
        const size_t f1 = nfull();
        const auto t1 = Clock::now();
        press_key(Qt::Key_Z, Qt::ControlModifier);
        release_after(t1);
        const size_t f2 = nfull();
        const auto t2 = Clock::now();
        press_key(Qt::Key_Y, Qt::ControlModifier);
        release_after(t2);
        const uint64_t h2 = next_full(f2, JobKind::Release);
        note("full_hash_same_after_snap", h1 != 0 && h1 == h2);
        (void)f1;
        // a drag's frames: the same number of Drag frames twice, the second with a snap before it
        wait_file(ra);
        auto drag_frames = [&] {
            SliderRow* r = row_of("exposure_ev");
            show(r);
            const double t0 = slider_t(r->control(), r->value());
            const auto tt = Clock::now();
            mouse_m(r, QEvent::MouseButtonPress, r->point_at(t0), Qt::NoModifier);
            for (int i = 1; i <= 12; ++i) {
                mouse_m(r, QEvent::MouseMove, r->point_at(t0 + 0.012 * i), Qt::NoModifier);
                settle(20);
            }
            mouse_m(r, QEvent::MouseButtonRelease, r->point_at(t0 + 0.144), Qt::NoModifier);
            release_after(tt);
            size_t n = 0;
            std::string row;
            for (const FrameTimes& f : seen) {
                if (f.event >= tt) row += std::format(" {}:{:.0f}+{:.0f}-{:.0f}", int(f.kind), ms_of(f.event - tt), ms_of(f.start - f.event), ms_of(f.presented - tt));
                if (f.kind == JobKind::Drag && f.event >= tt) ++n;
            }
            info("identity_bits frames kind:event+wait-presented ms" + row);
            return n;
        };
        const size_t d1 = drag_frames();
        wait_file(ra);
        press_key(Qt::Key_Z, Qt::ControlModifier);
        settle(kMac ? 3000 : 900);   // the undo's full render: 1.3 s on an M3 Pro
        const size_t d2 = drag_frames();
        info(std::format("identity_bits drag_frames={} then {}", d1, d2));
        note("drag_frames_alike", d1 > 0 && d2 > 0 && std::abs(int(d1) - int(d2)) <= 3);
        check("identity_bits", why.empty(), why);
    }

    // ---- export_same: the export's bytes do not depend on a snap having run
    why.clear();
    {
        const size_t ia = index_of(kPicks[0].file);
        open_at(ia);
        wait_idle();
        const PhotoRef ra = ref_at(ia);
        const auto te = Clock::now();
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.25; });
        release_after(te);
        const bool file_before = store() && !store()->find(photo_id(ra)).empty() && name_of(store()->find(photo_id(ra))).tag == tag_now(ra);   // the first export is before the Snap if this is false
        const fs::path out1 = files / L"export_a.jpg", out2 = files / L"export_b.jpg";
        const RenderSettings s = w->settings();
        exported.reset();
        w->export_to(out1, false, 95, s);
        pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        note("export1", exported && exported->error.empty());
        const fs::path file = wait_file(ra);
        note("snap_between", !file.empty());
        settle(300);
        exported.reset();
        w->export_to(out2, false, 95, s);
        pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        note("export2", exported && exported->error.empty());
        std::error_code ec;
        const std::string b1 = bytes_of(out1), b2 = bytes_of(out2);
        size_t first = std::string::npos, differ = 0;
        for (size_t i = 0; i < std::min(b1.size(), b2.size()); ++i)
            if (b1[i] != b2[i]) {
                if (first == std::string::npos) first = i;
                ++differ;
            }
        // the JPEG's EXIF header carries the time the export was made ("OTARU.<date time>", seconds): that byte may differ, nothing else
        const bool same = !b1.empty() && b1.size() == b2.size() && differ <= 2 && (differ == 0 || first < 512);
        info(std::format("export_same size={} snap_file_before_export1={} differing_bytes={} first_at={} sizes={},{}", b1.size(), file_before, differ,
                         first == std::string::npos ? -1 : int64_t(first), b1.size(), b2.size()));
        if (first != std::string::npos) {   // what the differing bytes are (the context, printable only)
            std::string c1, c2;
            for (size_t i = first > 24 ? first - 24 : 0; i < std::min(first + 24, b1.size()); ++i) {
                c1 += std::isprint(uint8_t(b1[i])) ? b1[i] : '.';
                c2 += std::isprint(uint8_t(b2[i])) ? b2[i] : '.';
            }
            info("export_same context a: " + c1 + " | b: " + c2);
        }
        note("bytes_same", same);
        check("export_same", why.empty(), why);
    }

    // ---- vcopy: a copy is its own file, the master's picture is not the copy's
    why.clear();
    {
        const size_t ia = index_of(kPicks[0].file);
        open_at(ia);
        wait_idle();
        const PhotoRef master = ref_at(ia);
        const fs::path file_m = wait_file(master);
        note("master_file", !file_m.empty());
        w->action(Act::CreateVirtualCopy)->trigger();
        settle(300);
        const std::vector<PhotoRef>& v = w->source().photos;
        size_t ci = size_t(-1);
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == master.path && v[i].copy != 0) ci = i;
        note("copy_made", ci != size_t(-1));
        if (ci != size_t(-1)) {
            const PhotoRef copy = ref_at(ci);
            note("copy_other_id", photo_id(copy) != photo_id(master));
            const uint64_t reads0 = w->loader()->saved_reads();
            w->show_index(ci);
            const uint64_t g = w->generation();
            // plan 22d fix: the copy's photo is held decoded (the master's), so its first frame is the Load (F3: no Preview)
            pump_until([&] { return first_frame(g, JobKind::Preview) || first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(30));
            note("copy_open_not_master_picture", w->loader()->saved_reads() == reads0);
            pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
            const fs::path file_c = wait_file(copy);
            note("copy_own_file", !file_c.empty() && file_c != file_m);
            const fs::path again = store() ? store()->find(photo_id(master)) : fs::path{};
            note("master_file_kept", again == file_m);
        }
        check("vcopy", why.empty(), why);
    }

    // ---- remove_undo: Remove from Catalog, Undo: the same tag fits and the file is still there
    why.clear();
    {
        const size_t ib = index_of(kPicks[1].file);
        open_at(ib);
        wait_idle();
        const PhotoRef rb = ref_at(ib);
        const fs::path file_b = wait_file(rb);
        note("file_before", !file_b.empty());
        w->set_mode(Mode::Grid);
        settle(200);
        click_cell_of(w->grid(), ib);
        settle(100);
        box_mode = 1;
        send_key(*w, Qt::Key_Delete);
        settle(300);
        const bool gone = std::none_of(w->source().photos.begin(), w->source().photos.end(), [&](const PhotoRef& p) { return same_id(p, rb); });
        note("removed", gone);
        const fs::path kept = store() ? store()->find(photo_id(rb)) : fs::path{};
        note("file_kept_on_remove", kept == file_b);
        send_key(*w, QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        settle(300);
        const size_t ib2 = index_of(kPicks[1].file);
        note("restored", ib2 != size_t(-1));
        w->set_mode(Mode::Develop);
        settle(200);
        if (ib2 != size_t(-1)) {
            open_at(far_from(ib2));
            settle(100);
            const uint64_t reads0 = w->loader()->saved_reads();
            w->show_index(ib2);
            const uint64_t g = w->generation();
            pump_until([&] { return first_frame(g, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
            note("undo_uses_picture", w->loader()->saved_reads() == reads0 + 1);
            pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        }
        wait_idle();
        check("remove_undo", why.empty(), why);
    }

    // ---- catalog_switch: the other catalog's folder gets the writes, the first one none
    why.clear();
    {
        const fs::path dir_a = a / L"previews" / L"standard";
        const auto list_a = [&] {
            std::vector<std::wstring> v;
            std::error_code ec;
            if (fs::exists(dir_a, ec))
                for (fs::recursive_directory_iterator it(dir_a, ec), end; !ec && it != end; it.increment(ec))
                    if (it->is_regular_file(ec)) v.push_back(it->path().wstring());
            std::sort(v.begin(), v.end());
            return v;
        };
        wait_idle();
        const std::vector<std::wstring> a_before = list_a();
        note("a_has_files", !a_before.empty());
        w->edits()->flush();
        w->set_mode(Mode::Grid);   // a library step is nothing here; the catalog switch below is
        w->set_mode(Mode::Develop);
        settle(100);
        const bool opened_b = w->open_catalog(b, /*create=*/true);
        note("b_created", opened_b);
        if (opened_b) {
            seen.clear();
            w->import_files({cc0 / kPicks[5].file, cc0 / kPicks[3].file});
            loaded();
            wait_idle();
            const PhotoRef rb = ref_at(w->current());
            const fs::path fb = wait_file(rb);
            note("b_wrote", !fb.empty() && fb.wstring().starts_with((b / L"previews" / L"standard").wstring()));
            note("a_untouched", list_a() == a_before);
            // back to the first catalog: its folder is the one read (the open photo shows its saved picture)
            const bool back = w->open_catalog(a, /*create=*/false);
            note("a_reopened", back);
            if (back) {
                settle(300);
                loaded();
                wait_idle();
                const uint64_t reads0 = w->loader()->saved_reads();
                const size_t ia = index_of(kPicks[0].file);
                if (ia != size_t(-1)) {
                    open_at(far_from(ia));
                    settle(100);
                    const uint64_t r1 = w->loader()->saved_reads();
                    w->show_index(ia);
                    const uint64_t g = w->generation();
                    pump_until([&] { return first_frame(g, JobKind::Preview); }, Clock::now() + std::chrono::seconds(30));
                    note("a_picture_used", w->loader()->saved_reads() == r1 + 1 || w->loader()->saved_reads() > reads0);
                    pump_until([&] { return first_frame(g, JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
                }
                note("store_is_a", store() && store()->find(photo_id(ref_at(w->current()))).wstring().starts_with(dir_a.wstring()));
            }
        }
        wait_idle();
        check("catalog_switch", why.empty(), why);
    }

    // ---- limit_slider (plan 22c task 2, R3, R4): Settings' last row, the saved previews' limit in GiB
    why.clear();
    {
        QSlider* sl = w->standard_limit_slider();
        const auto on_disk = [&] { return load_app_config(app_json).standard_limit_gib; };
        const auto store_gib = [&] { return store() ? double(store()->limit()) / double(1ull << 30) : -1.0; };
        const auto files_in_store = [&] {
            std::vector<std::wstring> v;
            std::error_code ec;
            if (store())
                for (fs::recursive_directory_iterator it(a / L"previews" / L"standard", ec), end; !ec && it != end; it.increment(ec))
                    if (it->is_regular_file(ec)) v.push_back(it->path().wstring());
            std::sort(v.begin(), v.end());
            return v;
        };
        wait_idle();
        note("slider_there", sl != nullptr && sl->minimum() == 1 && sl->maximum() == 20 && sl->singleStep() == 1);
        if (sl && store()) {
            note("default_10", w->standard_limit_gib() == 10 && sl->value() == 10 && store_gib() == 10.0 && on_disk() == 10);
            const std::vector<std::wstring> before = files_in_store();
            note("store_has_files", !before.empty());
            sl->setValue(99);   // stops at 20; a key or the wheel lets go at once
            note("stops_at_20", sl->value() == 20 && w->standard_limit_gib() == 20 && store_gib() == 20.0 && on_disk() == 20);
            settle(300);
            note("larger_deletes_nothing", files_in_store() == before);
            sl->setSliderDown(true);   // a drag: the value moves, nothing is applied or saved before the let-go
            sl->setValue(7);
            note("drag_not_saved", w->standard_limit_gib() == 20 && store_gib() == 20.0 && on_disk() == 20);
            sl->setSliderDown(false);   // sliderReleased
            note("let_go_saves", w->standard_limit_gib() == 7 && store_gib() == 7.0 && on_disk() == 7);
            // a limit under what the folder holds: made by a filler (a 1.3 GiB file, the oldest in the folder; an NTFS length change takes no time)
            const fs::path filler = a / L"previews" / L"standard" / L"zz" / L"filler.otp";
            {
                std::error_code ec;
                fs::create_directories(filler.parent_path(), ec);
                std::ofstream(filler, std::ios::binary).put('x');
                fs::resize_file(filler, (1300ull << 20), ec);
                fs::last_write_time(filler, fs::file_time_type::clock::now() - std::chrono::hours(24 * 90), ec);
            }
            note("filler_made", fs::exists(filler) && store()->bytes() > (1ull << 30));
            sl->setValue(0);   // stops at 1: the store cuts the folder to 3/4 of 1 GiB, the oldest first, off the UI thread
            note("stops_at_1", sl->value() == 1 && w->standard_limit_gib() == 1 && store_gib() == 1.0 && on_disk() == 1);
            const bool cut = pump_until([&] { return !fs::exists(filler) && store()->bytes() <= (3ull << 28); }, Clock::now() + std::chrono::seconds(30));
            note("one_gib_prunes", cut);
            note("real_files_kept", files_in_store() == before);
            sl->setValue(12);   // from the other direction
            note("twelve", w->standard_limit_gib() == 12 && store_gib() == 12.0 && on_disk() == 12 && sl->value() == 12);
            // app.json's own values: 0 and 99 are 1 and 20 (what main restores)
            const fs::path odd = files / L"limit.json";
            for (const auto& [text, want] : {std::pair{"{\"standard_limit_gib\":0}", 1}, std::pair{"{\"standard_limit_gib\":99}", 20}}) {
                std::ofstream(odd, std::ios::binary) << text;
                w->set_standard_limit_gib(load_app_config(odd).standard_limit_gib);
                note("json_held", w->standard_limit_gib() == want && sl->value() == want && store_gib() == double(want));
            }
            // not an undo step, nothing else moved
            note("not_undo", w->journal()->to_undo() == nullptr || w->journal()->to_undo()->kind != "standard_limit");
            sl->setValue(10);   // the default again
            note("back_to_10", w->standard_limit_gib() == 10 && store_gib() == 10.0 && on_disk() == 10);
            std::error_code ec;
            fs::remove(odd, ec);
            fs::remove_all(filler.parent_path(), ec);
        }
        check("limit_slider", why.empty(), why);
    }

    // ---- the Settings row's pictures for the design check: both languages and themes (the open Settings menu alone)
    if (!o.pictures.empty()) {
        why.clear();
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const Lang lang0 = language();
        QMenu* settings_menu = nullptr;
        for (QAction* act : w->menuBar()->actions())
            if (act->menu() && act->menu()->findChild<QSlider*>(QStringLiteral("standard_limit"))) settings_menu = act->menu();
        note("settings_menu", settings_menu != nullptr);
        if (settings_menu)
            for (const Lang l : {Lang::En, Lang::Ko})
                for (const theme::ThemeName t : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
                    w->set_ui_language(l);
                    w->set_theme(t);
                    settle(300);
                    settings_menu->popup(w->mapToGlobal(QPoint(40, 40)));
                    settle(300);
                    const std::string tag = std::string(l == Lang::Ko ? "ko" : "en") + "-" + (t == theme::ThemeName::LightGray ? "light_gray" : "dark_gray");
                    const QString path = QString::fromStdWString((o.pictures / (L"2026-12-15_settings_limit-" + widen(tag) + L"_plan22c-task2.png")).wstring());
                    const bool ok = settings_menu->isVisible() && settings_menu->grab().save(path);
                    settings_menu->hide();
                    note(("picture_settings_" + tag).c_str(), ok);
                }
        w->set_ui_language(lang0);
        w->set_theme(theme::ThemeName::DarkGray);
        check("pictures_settings", why.empty(), why);
    }

    // ---- pictures for the design check: the panel with a selected name, both languages and themes
    if (!o.pictures.empty()) {
        why.clear();
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const Lang lang0 = language();
        const theme::ThemeName theme0 = theme::ThemeName::DarkGray;
        open_at(index_of(kPicks[0].file));
        wait_idle();
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.65; });
        wait_idle();
        SliderRow* r = row_of("exposure_ev");
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const theme::ThemeName t : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
                w->set_ui_language(l);
                w->set_theme(t);
                settle(300);
                show(r);
                focus_out(r, Qt::OtherFocusReason);
                click_name(r);
                wait_idle();
                const auto frame = capture();
                const std::string tag = std::string(l == Lang::Ko ? "ko" : "en") + "-" + (t == theme::ThemeName::LightGray ? "light_gray" : "dark_gray");
                const QString path = QString::fromStdWString((o.pictures / (L"2026-12-15_window_ux3-" + widen(tag) + L"_plan22-task6.png")).wstring());
                const bool ok = frame && window_image(*w, w->devicePixelRatioF(), &*frame).save(path);
                note(("picture_" + tag).c_str(), ok && r->selected());
            }
        w->set_ui_language(lang0);
        w->set_theme(theme0);
        check("pictures", why.empty(), why);
    }

    // ---- the end: no load error, the user's files untouched, the folder of photos untouched
    why.clear();
    note("no_load_errors", errors == 0);
    {
        const bool closed = close();
        note("closed", closed);
        note("cc0_untouched", listing(cc0) == cc0_before);
        note("config_untouched", config_stamp() == stamp_before);
        check("config", why.empty(), why);
    }
    info(std::format("peak_working_set_mib={:.1f}", peak_working_set_mib()));
    tidy();
    {
        std::error_code ec;
        if (fs::exists(a, ec) || fs::exists(b, ec) || fs::exists(files, ec)) {   // clean_data_dir knows previews/standard (Task 6 fix)
            all = false;
            line += " tidy=FAILED";
        }
    }
    print_line(line + (all ? "" : " FAILED"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
