#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPushButton>
#include <QToolButton>
#include <QWheelEvent>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/canvas_widget.hpp"
#include "app/color_wheel.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/curve_editor.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/film_key.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/mask_panel.hpp"
#include "app/panel.hpp"
#include "app/point_color_panel.hpp"
#include "app/slider_row.hpp"
#include "app/standard_store.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "display/canvas.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhoto = "Sony_ILCE-7M4_14bit_32.ARW";

MaskPart part_of(int id, PartKind kind, Join join) {
    MaskPart p;
    p.id = id;
    p.kind = kind;
    p.join = join;
    p.a = {0.2, 0.2};
    p.b = {0.8, 0.8};
    return p;
}

// n masks, mask i with parts_of[i] parts (ids 10 * (i + 1) + k)
std::vector<Mask> masks_of(const std::vector<int>& parts_of) {
    std::vector<Mask> out;
    for (size_t i = 0; i < parts_of.size(); ++i) {
        Mask m;
        m.id = int(i) + 1;
        for (int k = 0; k < parts_of[i]; ++k) m.parts.push_back(part_of(100 * m.id + k, k % 2 ? PartKind::radial : PartKind::linear, k ? Join::subtract : Join::add));
        out.push_back(std::move(m));
    }
    return out;
}

uint64_t fnv(std::span<const float> px) {   // FNV-1a over the floats' bits
    uint64_t h = 14695981039346656037ull;
    for (const float v : px) h = (h ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
    return h;
}
}  // namespace

// plan 24 task 8 (P24-R11..R13): Masking mode, the masks list panel and the overlay rule on the real window with Qt events, one CC0 photo:
//  mode (entry by Shift+W, the top bar's button and the menu's action; K, M, Shift+M; exit by Enter, Esc, Done, Shift+W; exclusive with crop, Guided, the
//  eyedroppers; Y off; the sections hidden and back; K/M/O in a text field), list (every list step one undo step, undo restores the settings; the limits; the
//  names), adjust (task 9: the selected mask's block, each control kind changed and undone/redone with settings and picture bytes, the labels, the reset,
//  Amount 0 = no mask to the byte, a drag = one step, the overlay hidden while a slider is held), gradients (task 10: a linear and a radial gradient made,
//  moved, stretched, radius, turned with canvas events, one step each and undone, the Feather row, the handle segments within kMaxSegments, the overlay's
//  0.6 s after the let-go), overlay (a row's hover, O, the 0.6 s after a drag: the
//  overlay mark and the render job's mask id), config (the user's files untouched).
// Task 11: brush (strokes with canvas events: one step each and undone to the byte, into the selected part, the eraser by Alt and by its chip, / A <-> B, density,
//  [ ] Shift+[ ] and the wheel, the rows (no step, no render, the overlay kept), Alt taken mid-stroke, Space pans, the cursor's segments).
// --selftest-mask-brush: undo_long alone (a 2000-point stroke undone and redone to the byte; the undo's frame ms).
// --selftest-masks-design: --pictures <dir>: the panel's pictures (empty, full; en, ko; dark, light), and plan 29 task 5's brush overlay at feather 0, 50, 81, 100
//  (5_feather_*.png), no checks. Exit 0 when every check passes, else 1.
int selftest_masks(const Options& o) {
    const bool design = o.selftest == "masks_design";
    const bool long_stroke = o.selftest == "mask_brush";   // task 11: --selftest-mask-brush, undo_long alone
    const std::string who = design ? "selftest-masks-design:" : long_stroke ? "selftest-mask-brush:" : "selftest-masks:";
    if (o.data_dir.empty() || o.photo.empty() || (design && o.pictures.empty())) {
        print_line(who + " usage error: --selftest-masks[-design] <CC0 folder> --data-dir <d>" + (design ? " --pictures <dir>" : ""), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path photo = cc0 / kPhoto;
    if (!fs::is_regular_file(photo)) {
        print_line(who + " not a CC0 sample: " + u8(photo), o.report);
        return 1;
    }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line(who + " data-dir refused: " + why, o.report);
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
    const auto deadline = Clock::now() + std::chrono::seconds(600);
    std::string line = who;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    struct Why {
        std::string s;
        void operator()(const char* part, bool ok) {
            if (!ok) s += std::string(s.empty() ? "" : ",") + part;
        }
    };

    std::vector<FrameTimes> seen;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    auto n = std::make_unique<MainWindow>(/*activate=*/false);
    n->config_path = app_json;
    n->show_box = [](QMessageBox&) {};
    n->on_load_error = [](const std::wstring&) {};
    if (!n->open_catalog(a, true) || !n->start_rendering(o.validate)) {
        print_line(who + " cannot start: " + narrow(n->catalog_problem()) + narrow(n->status()), o.report);
        n.reset();
        tidy();
        return 1;
    }
    n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    guard = std::make_unique<RealMouseGuard>(n.get());
    n->show();
    cover_work_area(*n);
    pump_until([&] { return n->renderer()->ready(); }, deadline);
    w = std::move(n);
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    w->import_files({photo});
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until(
            [&] { return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; }) && w->adjustments().photo().has_value(); },
            Clock::now() + std::chrono::seconds(60));
    };
    loaded();
    if (w->source().photos.size() != 1) {
        print_line(line + " no photo: stopped", o.report);
        w->on_frame = {};
        w->close();
        guard.reset();
        w.reset();
        tidy();
        return 1;
    }
    click_cell_of(w->filmstrip(), 0);
    loaded();
    const auto wait_idle = [&] {
        const auto stop = Clock::now() + std::chrono::seconds(60);
        for (;;) {
            const size_t k = seen.size();
            settle(700);
            if (seen.size() == k || Clock::now() > stop) return;
        }
    };
    wait_idle();
    Panel& panel = w->adjustments();
    MaskPanel* mp = panel.masks();
    const auto key = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const QKeyCombination kShiftW(Qt::ShiftModifier, Qt::Key_W), kShiftM(Qt::ShiftModifier, Qt::Key_M);
    const auto steps = [&] { return w->history().steps(); };
    const auto pos = [&] { return w->history().position(); };
    const auto sections_visible = [&] {   // the global sections' headers shown (the masks panel's own does not count)
        int count = 0;
        for (QToolButton* b : panel.findChildren<QToolButton*>())
            if (dynamic_cast<const SectionHeader*>(b) && !mp->isAncestorOf(b) && b->isVisibleTo(&panel)) ++count;
        return count;
    };
    const auto set_masks = [&](const std::vector<Mask>& m) {   // as a step of its own (a mask step: brush)
        RenderSettings s = w->settings();
        s.masks = m;
        panel.set_settings(s);   // as the panel itself has it when it reports
        w->settings_changed(s, Change{"mask_brush", false, false});
        settle(60);
    };
    const auto leave_mode = [&] {
        if (w->mask_mode()) key(kShiftW);
    };
    // plan 24 task 10: real canvas events at the picture's px (the fitted view); a drag in six moves, the let-go unless `hold`
    const auto canvas_at = [&](Vec2 px) {
        const QSize f = w->shown_size(), cs = w->canvas()->device_size();
        const double dpr = w->canvas()->devicePixelRatioF();
        const display::CanvasView v = display::fit_view(f.width(), f.height(), cs.width(), cs.height(), int(std::lround(theme::kCanvasInset * dpr)));
        return QPointF((px[0] - v.ox) / v.scale / dpr, (px[1] - v.oy) / v.scale / dpr);
    };
    const auto send_mouse = [&](QEvent::Type t, QPointF p) {
        QMouseEvent* e = mouse(w->canvas(), t, p);
        QCoreApplication::sendEvent(w->canvas(), e);
        delete e;
    };
    const auto drag_picture = [&](Vec2 a, Vec2 b, bool hold) {
        const QPointF p = canvas_at(a), q = canvas_at(b);
        send_mouse(QEvent::MouseButtonPress, p);
        for (int i = 1; i <= 6; ++i) send_mouse(QEvent::MouseMove, p + (q - p) * (i / 6.0));
        if (!hold) send_mouse(QEvent::MouseButtonRelease, q);
        settle(hold ? 300 : 120);
        return q;
    };

    if (design) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::vector<Mask> full = [&] {
            std::vector<Mask> m = masks_of({1, 2, 1});
            m[1].name = "Sky";
            m[1].parts[1].invert = true;
            m[2].show = false;
            return m;
        }();
        bool saved = true;
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const bool dark : {true, false}) {
                w->set_ui_language(l);
                w->set_theme(dark ? theme::ThemeName::DarkGray : theme::ThemeName::LightGray);
                for (const bool is_full : {false, true}) {
                    leave_mode();
                    set_masks(is_full ? full : std::vector<Mask>{});
                    w->action(Act::Masking)->trigger();
                    mp->select_mask(is_full ? 2 : -1);
                    settle(300);
                    const std::wstring file = std::wstring(L"t8_masks-panel-") + (is_full ? L"full" : L"empty") + L"_" + (l == Lang::En ? L"en" : L"ko") + L"_" +
                                              (dark ? L"dark" : L"light") + L".png";
                    saved = w->right_panel()->grab().save(QString::fromStdWString((o.pictures / file).wstring())) && saved;
                }
                {   // task 9: the second mask's adjustments (some set), the whole masks panel as one tall picture
                    leave_mode();
                    std::vector<Mask> adj = masks_of({1, 1});
                    EditLayer& e = adj[1].edit;
                    e.contrast = 20, e.brightness = -10, e.highlights = -35, e.texture = 25, e.clarity = 40, e.saturation = 15, e.vibrance = -20;
                    e.hsl[0].hue = 12, e.hsl[1].luminance = -30;
                    e.grade_shadows = {220, 0.4, 0.1};
                    adj[1].amount = 80;
                    adj[1].tone_curve[CurveChannel::Rgb].points = {{0, 0}, {0.5, 0.58}, {1, 1}};
                    set_masks(adj);
                    w->action(Act::Masking)->trigger();
                    mp->select_mask(2);
                    settle(300);
                    const std::wstring file = std::wstring(L"t9_mask-adjust_") + (l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light") + L".png";
                    saved = mp->grab().save(QString::fromStdWString((o.pictures / file).wstring())) && saved;
                }
                {   // plan 25b task 4 (rule 17): the end of the adjustment block: Color Grading folded, Detail open, Moire 60
                    leave_mode();
                    std::vector<Mask> adj = masks_of({1, 1});
                    adj[1].edit.contrast = 20, adj[1].edit.clarity = 40, adj[1].edit.saturation = 15;
                    adj[1].moire = 60;
                    set_masks(adj);
                    w->action(Act::Masking)->trigger();
                    mp->select_mask(2);
                    settle(300);
                    for (QToolButton* b : mp->findChildren<QToolButton*>())
                        if (auto* h = dynamic_cast<SectionHeader*>(b)) {
                            if (h->title() == Str::SecColorGrading && h->open()) h->click();
                            if (h->title() == Str::SecDetail && !h->open()) h->click();
                        }
                    settle(300);
                    const std::wstring file = std::wstring(L"4_moire_") + (l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light") + L".png";
                    saved = mp->grab().save(QString::fromStdWString((o.pictures / file).wstring())) && saved;
                    for (QToolButton* b : mp->findChildren<QToolButton*>())   // open again: the next pictures are the block as it opens
                        if (auto* h = dynamic_cast<SectionHeader*>(b); h && h->title() == Str::SecColorGrading && !h->open()) h->click();
                }
                {   // task 10: the window with the canvas: a gradient held (overlay on), let go and the hold over (handles only), the overlay kept on (O)
                    leave_mode();
                    set_masks({});
                    wait_idle();
                    const double dpr = w->devicePixelRatioF();
                    const std::wstring tag = std::wstring(l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light");
                    const auto shot = [&](const wchar_t* what, const wchar_t* task = L"t10_") {
                        wait_idle();
                        std::optional<NavImage> frame;
                        w->capture_canvas([&](const NavImage& n) { frame = n; });
                        if (!pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10))) return false;
                        return window_image(*w, dpr, &*frame).save(QString::fromStdWString((o.pictures / (std::wstring(task) + what + L"_" + tag + L".png")).wstring()));
                    };
                    const QSize f = w->shown_size();
                    for (const bool radial : {false, true}) {
                        set_masks({});
                        key(radial ? kShiftM : QKeyCombination(Qt::Key_M));
                        const Vec2 a = radial ? Vec2{0.5 * f.width(), 0.5 * f.height()} : Vec2{0.3 * f.width(), 0.25 * f.height()};
                        const Vec2 b = radial ? Vec2{0.76 * f.width(), 0.7 * f.height()} : Vec2{0.65 * f.width(), 0.7 * f.height()};
                        const QPointF q = drag_picture(a, b, true);   // held
                        saved = shot(radial ? L"radial-held" : L"linear-held") && saved;
                        send_mouse(QEvent::MouseButtonRelease, q);
                        settle(1000);   // the hold is over
                        saved = shot(radial ? L"radial-released" : L"linear-released") && saved;
                        key(QKeyCombination(Qt::Key_O));
                        saved = shot(radial ? L"radial-overlay" : L"linear-overlay") && saved;
                        key(QKeyCombination(Qt::Key_O));
                        leave_mode();
                    }
                    set_masks({});
                    // task 11: a brush mask of two strokes; the panel with the brush block, then the window with the cursor over it (overlay on)
                    key(QKeyCombination(Qt::Key_K));
                    for (const auto& [a, b] : {std::pair{Vec2{0.25, 0.4}, Vec2{0.6, 0.48}}, std::pair{Vec2{0.3, 0.6}, Vec2{0.62, 0.55}}})
                        drag_picture({a[0] * f.width(), a[1] * f.height()}, {b[0] * f.width(), b[1] * f.height()}, false);
                    settle(1000);
                    const std::wstring panel_file = L"t11_brush-panel_" + tag + L".png";
                    saved = mp->grab().save(QString::fromStdWString((o.pictures / panel_file).wstring())) && saved;
                    QMouseEvent* e = hover(w->canvas(), canvas_at({0.72 * f.width(), 0.42 * f.height()}));
                    QCoreApplication::sendEvent(w->canvas(), e);
                    delete e;
                    key(QKeyCombination(Qt::Key_O));
                    saved = shot(L"brush-cursor", L"t11_") && saved;
                    key(QKeyCombination(Qt::Key_O));
                    leave_mode();
                    set_masks({});
                    {   // task 12: the Copy Settings window with the Masks box (off at first, last of the "after the print" group)
                        CopyDialog dlg(look_mask(), w.get());
                        dlg.ensurePolished();
                        dlg.resize(dlg.sizeHint());
                        const std::wstring file = std::wstring(L"t12_copy-dialog_") + (l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light") + L".png";
                        saved = dlg.grab().save(QString::fromStdWString((o.pictures / file).wstring())) && saved;
                    }
                }
            }
        leave_mode();
        set_masks({});
        w->set_ui_language(Lang::En);
        {   // plan 29 task 5 (decision 9): the red overlay of a brush mask, two strokes (a wave and a stroke crossing it) at feather 0, 50, 81, 100
            w->set_theme(theme::ThemeName::DarkGray);
            const double dpr = w->devicePixelRatioF();
            for (const int feather : {0, 50, 81, 100}) {
                std::vector<Mask> m(1);
                m[0].id = 1;
                MaskPart& p = m[0].parts.emplace_back();
                p.id = 100;
                for (int k = 0; k < 2; ++k) {
                    Stroke st;
                    st.r = 0.06, st.feather = feather;
                    for (int i = 0; i < 200; ++i) {
                        const double t = i / 199.0;
                        st.pts.push_back(pack_point(k == 0 ? Vec2{0.15 + 0.7 * t, 0.33 + 0.06 * std::sin(t * 4 * std::numbers::pi)} : Vec2{0.3 + 0.4 * t, 0.62 - 0.3 * t}));
                    }
                    p.strokes.emplace_back(std::move(st));
                }
                leave_mode();
                set_masks(m);
                w->action(Act::Masking)->trigger();
                mp->select_mask(1);
                BrushSets b = mp->brush();   // fix round 1 (review M4): the panel's A chip shows the strokes' feather
                b.use = BrushUse::A;
                b.set(BrushUse::A).feather = feather;
                mp->set_brush(b);
                if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
                wait_idle();
                std::optional<NavImage> frame;
                w->capture_canvas([&](const NavImage& n) { frame = n; });
                saved = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10)) &&
                        window_image(*w, dpr, &*frame).save(QString::fromStdWString((o.pictures / (L"5_feather_" + std::to_wstring(feather) + L".png")).wstring())) && saved;
                if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            }
            leave_mode();
            set_masks({});
        }
        check("pictures", saved);
    } else if (long_stroke) {
        // ---- undo_long (task 11, Review Focus 3): one 2000-point stroke is one step; its undo and redo are the pictures before and after to the byte (the
        // planes rebaked from the strokes, R6); the undo's Release frame, from its event to its present (U2)
        Why why;
        std::mutex hash_mu;
        std::vector<uint64_t> hashes;
        w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            if (k != JobKind::Release && k != JobKind::Load) return;
            const uint64_t h = fnv(px);
            std::lock_guard lk(hash_mu);
            hashes.push_back(h);
        };
        const auto picture = [&] {
            wait_idle();
            std::lock_guard lk(hash_mu);
            return hashes.empty() ? uint64_t(0) : hashes.back();
        };
        {   // a mask of Contrast +40 with an empty brush part (the picture as without it), its part selected: the stroke goes into it
            Mask m;
            m.id = 1;
            m.edit.contrast = 40;
            m.parts.push_back(part_of(100, PartKind::brush, Join::add));
            set_masks({m});
        }
        const uint64_t before = picture();
        BrushSets b;
        b.sets[0].size = 0.01;   // 0.1 r = 0.001 of the long side: each move (0.0015) a point
        w->set_brush_sets_loaded(b);
        key(QKeyCombination(Qt::Key_K));
        mp->select_part(1, 100);
        settle(60);
        const QSize f = w->shown_size();
        const double step = 0.0015 * std::max(f.width(), f.height());
        QPointF p = canvas_at({0.1 * f.width(), 0.2 * f.height()});
        const double dx = canvas_at({step, 0}).x() - canvas_at({0, 0}).x();
        const size_t p0 = pos();
        send_mouse(QEvent::MouseButtonPress, p);
        for (int i = 0; i < 2000; ++i) {   // legs of 250 moves along x, each turn a move down
            if (i % 250 == 249) p.setY(p.y() + 8 * dx);
            else p.setX(p.x() + ((i / 250) % 2 ? -dx : dx));
            send_mouse(QEvent::MouseMove, p);
            if (i % 100 == 99) QCoreApplication::processEvents();
        }
        send_mouse(QEvent::MouseButtonRelease, p);
        settle(120);
        const auto& ms = w->settings().masks;
        const size_t points = ms.size() == 1 && ms[0].parts.size() == 1 && ms[0].parts[0].strokes.size() == 1 ? ms[0].parts[0].strokes[0]->pts.size() : 0;
        why("one_step", pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_brush");
        why("points", points == 2001);
        const uint64_t after = picture();
        settle(MainWindow::kMaskOverlayHold + 200);   // fix round 1 (review F4): the overlay's hide (its own Release) lands before the undo, not in its time
        wait_idle();
        const size_t k0 = seen.size();
        w->action(Act::Undo)->trigger();
        const uint64_t undone = picture();
        double undo_ms = -1;
        for (size_t i = k0; i < seen.size(); ++i)   // the first: the undo's own
            if (seen[i].kind == JobKind::Release && seen[i].generation == w->generation()) {
                undo_ms = std::chrono::duration<double, std::milli>(seen[i].presented - seen[i].event).count();
                break;
            }
        why("undo_bytes", before != 0 && undone == before && w->settings().masks.size() == 1 && w->settings().masks[0].parts[0].strokes.empty());
        w->action(Act::Redo)->trigger();
        why("redo_bytes", after != 0 && after != before && picture() == after);
        {   // F4 (task 6 review) with the 2001-point stroke committed: a Thumb of the open photo (the committed strokes) posted in the middle of a second stroke rebakes that
            // plane from scratch on the GPU thread (as U2's undo does); measured: the longest and the median Drag frame (the move's event -> present) of the second stroke
            if (!w->settings().masks.empty()) mp->select_part(w->settings().masks[0].id, w->settings().masks[0].parts[0].id);
            settle(60);
            const RenderSettings committed = w->settings();
            const size_t seen0 = seen.size();
            std::optional<Clock::time_point> thumb_posted, thumb_back;
            w->on_thumb = [&](const ThumbImage& t) {
                if (t.key == 0x7ff00002) thumb_back = Clock::now();
            };
            const QPointF p4 = canvas_at({0.1 * f.width(), 0.8 * f.height()}), q4 = canvas_at({0.7 * f.width(), 0.85 * f.height()});
            send_mouse(QEvent::MouseButtonPress, p4);
            for (int k = 1; k <= 12; ++k) {
                send_mouse(QEvent::MouseMove, p4 + (q4 - p4) * (k / 12.0));
                if (k == 4) {
                    Job j;
                    j.kind = JobKind::Thumb;
                    j.generation = w->generation();
                    j.settings = committed;
                    j.thumb_key = 0x7ff00002;
                    thumb_posted = Clock::now();
                    w->renderer()->post(std::move(j));
                }
                settle(60);
            }
            send_mouse(QEvent::MouseButtonRelease, q4);
            wait_idle();
            w->on_thumb = {};
            const double thumb_ms = thumb_posted && thumb_back ? std::chrono::duration<double, std::milli>(*thumb_back - *thumb_posted).count() : -1.0;
            std::vector<double> drag_ms;
            for (size_t i = seen0; i < seen.size(); ++i)
                if (seen[i].kind == JobKind::Drag && seen[i].generation == w->generation())
                    drag_ms.push_back(std::chrono::duration<double, std::milli>(seen[i].presented - seen[i].event).count());
            std::sort(drag_ms.begin(), drag_ms.end());
            char t2[96];
            std::snprintf(t2, sizeof t2, " f4_long_frames=%zu f4_long_median_ms=%.1f f4_long_max_ms=%.1f f4_thumb_ms=%.1f", drag_ms.size(),
                          drag_ms.empty() ? -1.0 : drag_ms[drag_ms.size() / 2], drag_ms.empty() ? -1.0 : drag_ms.back(), thumb_ms);
            line += t2;
            why("f4_frames", drag_ms.size() >= 4);
        }
        w->renderer()->on_full_pixels = {};
        leave_mode();
        set_masks({});
        char ms_text[32];
        std::snprintf(ms_text, sizeof ms_text, "%.1f", undo_ms);
        line += std::string(" points=") + std::to_string(points) + " undo_ms=" + ms_text;
        check("undo_long", why.s.empty() && undo_ms >= 0, why.s);
    } else {
        // ---- memory (task 13, G5): the process's peak working set before 200 strokes and after them, from one run; the strokes' planes live on the GPU, the host keeps the
        // strokes and the history; read first so the earlier blocks' peaks are not in the base
        {
            Why why;
            set_masks({});
            wait_idle();
            double peak_before = peak_working_set_mib();
            key(QKeyCombination(Qt::Key_K));
            const QSize f = w->shown_size();
            for (int i = 0; i < 200; ++i) {   // one stroke each: six moves along a row, rows from the top to the bottom and again
                const double y = 0.1 + 0.8 * double((i * 7) % 50) / 50.0;
                const QPointF p = canvas_at({0.2 * f.width(), y * f.height()}), q = canvas_at({0.8 * f.width(), (y + 0.01) * f.height()});
                send_mouse(QEvent::MouseButtonPress, p);
                for (int k = 1; k <= 6; ++k) send_mouse(QEvent::MouseMove, p + (q - p) * (k / 6.0));
                send_mouse(QEvent::MouseButtonRelease, q);
                if (i % 20 == 19) settle(60);
                if (kMac && i == 19) {   // the card's memory is the process's own there: the planes the first strokes make are not growth
                    wait_idle();
                    peak_before = peak_working_set_mib();
                }
            }
            wait_idle();
            const auto& ms = w->settings().masks;
            size_t strokes = 0;
            for (const Mask& m : ms)
                for (const MaskPart& p : m.parts) strokes += p.strokes.size();
            const double peak_after = peak_working_set_mib();
            char text[96];
            std::snprintf(text, sizeof text, " peak_before_mib=%.1f peak_after_mib=%.1f strokes=%zu", peak_before, peak_after, strokes);
            line += text;
            why("strokes_200", strokes == 200);
            why("peak_readable", peak_before > 0 && peak_after > 0);
            why("peak_plus_64", peak_after <= peak_before + 64);
            {   // F4 (task 6 review): a Thumb of the open photo, posted in the middle of a 201st stroke, holds the 200 committed strokes: its plane is rebaked from scratch on the
                // shared planes and the next Drag frame stamps the partial stroke again; measured: the longest and the median Drag frame (the move's event -> present) of that stroke
                const RenderSettings committed = w->settings();
                const size_t seen0 = seen.size();
                const QPointF p = canvas_at({0.2 * f.width(), 0.5 * f.height()}), q = canvas_at({0.8 * f.width(), 0.52 * f.height()});
                send_mouse(QEvent::MouseButtonPress, p);
                for (int k = 1; k <= 12; ++k) {
                    send_mouse(QEvent::MouseMove, p + (q - p) * (k / 12.0));
                    if (k == 4) {
                        Job j;
                        j.kind = JobKind::Thumb;
                        j.generation = w->generation();
                        j.settings = committed;
                        j.thumb_key = 0x7ff00001;
                        w->renderer()->post(std::move(j));
                    }
                    settle(60);
                }
                send_mouse(QEvent::MouseButtonRelease, q);
                wait_idle();
                std::vector<double> drag_ms;
                for (size_t i = seen0; i < seen.size(); ++i)
                    if (seen[i].kind == JobKind::Drag && seen[i].generation == w->generation())
                        drag_ms.push_back(std::chrono::duration<double, std::milli>(seen[i].presented - seen[i].event).count());
                std::sort(drag_ms.begin(), drag_ms.end());
                char t2[96];
                std::snprintf(t2, sizeof t2, " f4_drag_frames=%zu f4_median_ms=%.1f f4_max_ms=%.1f", drag_ms.size(), drag_ms.empty() ? -1.0 : drag_ms[drag_ms.size() / 2],
                              drag_ms.empty() ? -1.0 : drag_ms.back());
                line += t2;
                why("f4_frames", drag_ms.size() >= 4);
            }
            leave_mode();
            set_masks({});
            wait_idle();
            check("memory", why.s.empty(), why.s);
        }
        // ---- mode
        {
            Why why;
            why("off_at_first", !w->mask_mode() && !panel.masking() && !mp->isVisibleTo(&panel));
            const int before_sections = sections_visible();
            why("sections_shown", before_sections > 0);
            const size_t st = steps();
            key(kShiftW);
            why("on_by_key", w->mask_mode() && w->action(Act::Masking)->isChecked() && panel.masking() && mp->isVisibleTo(&panel));
            why("sections_hidden", sections_visible() == 0);
            why("no_step", steps() == st);
            key(kShiftW);
            why("off_by_key", !w->mask_mode() && !w->action(Act::Masking)->isChecked() && !panel.masking());
            why("sections_back", sections_visible() == before_sections);
            QToolButton* button = nullptr;
            for (QToolButton* b : w->findChildren<QToolButton*>())
                if (b->defaultAction() == w->action(Act::Masking)) button = b;
            why("top_button", button != nullptr);
            if (button) {
                button->click();
                settle(60);
                why("on_by_button", w->mask_mode());
                button->click();
                settle(60);
                why("off_by_button", !w->mask_mode());
            }
            w->action(Act::Masking)->trigger();   // Photo > Masking
            settle(60);
            why("on_by_menu", w->mask_mode());
            w->action(Act::Masking)->trigger();
            settle(60);
            why("off_by_menu", !w->mask_mode());
            for (const auto& [k, tool] : {std::pair{QKeyCombination(Qt::Key_K), MaskTool::Brush}, std::pair{QKeyCombination(Qt::Key_M), MaskTool::Linear},
                                           std::pair{kShiftM, MaskTool::Radial}}) {
                key(k);
                why("tool_key", w->mask_mode() && w->mask_prep().tool == tool && w->mask_prep().create);
                key(QKeyCombination(Qt::Key_Escape));
                why("esc", !w->mask_mode());
            }
            key(QKeyCombination(Qt::Key_K));
            key(QKeyCombination(Qt::Key_Return));
            why("enter", !w->mask_mode());
            key(kShiftW);
            mp->done_action()->trigger();
            settle(60);
            why("done", !w->mask_mode());
            why("still_no_step", steps() == st);
            check("mode", why.s.empty(), why.s);
        }
        {   // exclusive modes
            Why why;
            w->action(Act::CropTool)->trigger();
            settle(100);
            why("crop_on", w->crop_mode());
            key(kShiftW);
            why("crop_gives_way", w->mask_mode() && !w->crop_mode());
            w->action(Act::CropTool)->trigger();
            settle(100);
            why("mask_gives_way_to_crop", w->crop_mode() && !w->mask_mode());
            w->action(Act::CropTool)->trigger();
            settle(100);
            key(QKeyCombination(Qt::ShiftModifier, Qt::Key_T));
            why("guided_on", w->guide_mode());
            key(kShiftW);
            why("guided_gives_way", w->mask_mode() && !w->guide_mode());
            leave_mode();
            w->action(Act::WbSelector)->trigger();
            settle(100);
            key(kShiftW);
            why("wb_gives_way", w->mask_mode() && !w->action(Act::WbSelector)->isChecked());
            leave_mode();
            if (!w->action(Act::BeforeAfter)->isChecked()) w->action(Act::BeforeAfter)->trigger();
            settle(100);
            why("split_on", w->action(Act::BeforeAfter)->isChecked());
            key(kShiftW);
            why("split_off", w->mask_mode() && !w->action(Act::BeforeAfter)->isChecked() && !w->action(Act::BeforeAfter)->isEnabled());
            leave_mode();
            why("split_enabled_back", w->action(Act::BeforeAfter)->isEnabled());
            // a text field: K, M, O are typed there
            set_masks(masks_of({1}));
            key(kShiftW);
            mp->prepare({MaskTool::Radial, true, Join::add});
            mp->begin_rename(1);
            settle(60);
            why("rename_open", mp->renaming());
            const bool pref_before = w->mask_overlay_pref();
            for (const Qt::Key k : {Qt::Key_K, Qt::Key_M, Qt::Key_O}) key(QKeyCombination(k));
            why("text_keys_ignored", w->mask_mode() && w->mask_prep().tool == MaskTool::Radial && w->mask_overlay_pref() == pref_before && mp->renaming());
            key(QKeyCombination(Qt::Key_Escape));
            why("esc_cancels_rename_only", w->mask_mode() && !mp->renaming());
            // a name typed in the box is a step before the one undone (as a slider's typed value)
            mp->begin_rename(1);
            settle(60);
            if (QLineEdit* box = mp->findChild<QLineEdit*>()) box->setText(QStringLiteral("Sky"));
            const size_t p0 = pos();
            w->action(Act::Undo)->trigger();
            settle(60);
            why("rename_commit_order", pos() == p0 && steps() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_rename" && w->settings().masks[0].name.empty() &&
                                           !mp->renaming());
            w->action(Act::Redo)->trigger();
            settle(60);
            why("rename_commit_redo", w->settings().masks[0].name == "Sky");
            // another photo ends the mode
            w->show_index(w->current());
            loaded();
            why("photo_change_ends", !w->mask_mode() && !panel.masking());
            wait_idle();
            // the Point Color eyedropper and the mode are never on together
            key(kShiftW);
            panel.on_pick_mode(true);
            settle(60);
            why("pick_gives_way", !w->mask_mode());
            panel.on_pick_mode(false);
            leave_mode();
            set_masks({});
            check("exclusive", why.s.empty(), why.s);
        }
        // ---- list
        {
            Why why;
            RenderSettings base = w->settings();
            set_masks(masks_of({2, 1}));
            base = w->settings();
            key(kShiftW);
            const size_t st = steps();
            const auto one_step = [&](const char* what, const char* id, const std::function<void()>& act) {
                const RenderSettings before = w->settings();
                const size_t s0 = pos();
                act();
                settle(60);
                const bool stepped = pos() == s0 + 1 && std::string(w->history().step(pos() - 1).control).rfind(id, 0) == 0 && !(w->settings() == before);
                const RenderSettings after = w->settings();
                w->action(Act::Undo)->trigger();
                settle(60);
                why(what, stepped);
                why((std::string(what) + "_undo").c_str(), w->settings() == before && pos() == s0);
                w->action(Act::Redo)->trigger();
                settle(60);
                why((std::string(what) + "_redo").c_str(), w->settings() == after);
                w->action(Act::Undo)->trigger();
                settle(60);
            };
            mp->select_mask(1);
            one_step("show", "mask_show", [&] { mp->toggle_show(1); });
            one_step("rename", "mask_rename", [&] { mp->rename_mask(1, L"Sky"); });
            one_step("invert", "mask_invert", [&] { mp->invert_part(1, 100); });
            one_step("part_delete", "mask_part_delete", [&] { mp->delete_part(1, 101); });
            one_step("duplicate", "mask_duplicate", [&] { mp->duplicate_mask(1); });
            one_step("delete", "mask_delete", [&] { mp->delete_mask(2); });
            why("settings_same", w->settings() == base);
            // the Delete key: the selected part, else the selected mask
            {
                mp->select_part(1, 101);
                const size_t s0 = pos();
                key(QKeyCombination(Qt::Key_Delete));
                why("delete_key_part", pos() == s0 + 1 && std::string(w->history().step(pos() - 1).control) == "mask_part_delete" && w->settings().masks[0].parts.size() == 1);
                w->action(Act::Undo)->trigger();
                settle(60);
                mp->select_mask(1);
                const size_t s1 = pos();
                key(QKeyCombination(Qt::Key_Delete));
                why("delete_key_mask", pos() == s1 + 1 && std::string(w->history().step(pos() - 1).control) == "mask_delete" && w->settings().masks.size() == 1);
                w->action(Act::Undo)->trigger();
                settle(60);
            }
            // names: stored empty, shown "Mask N" / "마스크 N"
            why("name_stored_empty", w->settings().masks[0].name.empty() && w->settings().masks[1].name.empty());
            why("name_en", mask_display_name(w->settings().masks[1], 1) == L"Mask 2");
            w->set_ui_language(Lang::Ko);
            why("name_ko", mask_display_name(w->settings().masks[0], 0) == L"마스크 1" && w->settings().masks[0].name.empty());
            w->set_ui_language(Lang::En);
            // rows: the masks and the selected mask's parts
            mp->select_mask(1);
            why("rows", mp->list()->rows() == 2 + 2);
            mp->select_mask(2);
            why("rows_other", mp->list()->rows() == 2 + 1);
            // the limits
            leave_mode();
            set_masks(masks_of({1, 1, 1, 1, 1, 1, 1, 1}));
            key(kShiftW);
            why("new_off_at_8", !mp->button(0)->isEnabled());
            leave_mode();
            set_masks(masks_of({16}));
            key(kShiftW);
            mp->select_mask(1);
            why("add_off_at_16", mp->button(0)->isEnabled() && !mp->button(1)->isEnabled() && !mp->button(2)->isEnabled() && !mp->button(3)->isEnabled());
            leave_mode();
            set_masks(masks_of({2, 1}));
            key(kShiftW);
            mp->select_mask(1);
            why("buttons_on", mp->button(0)->isEnabled() && mp->button(1)->isEnabled() && mp->button(2)->isEnabled() && mp->button(3)->isEnabled());
            why("steps_so_far", steps() > st);
            leave_mode();
            set_masks({});
            check("list", why.s.empty(), why.s);
        }
        // ---- adjust (task 9, P24-R8, R13): the selected mask's block, the edit-layer widgets bound to masks[i].edit
        {
            Why why;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;   // the Release full renders, FNV-1a over the floats
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                uint64_t h = 14695981039346656037ull;
                for (const float v : px) h = (h ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            std::vector<Mask> ms = masks_of({1, 1});
            ms[0].edit.saturation = 10;
            set_masks(ms);
            key(kShiftW);
            mp->select_mask(2);
            settle(100);
            const auto row_of = [&](const char* id) { return mp->slider(id); };
            // the block: rows as the global Basic (no Dehaze), the curve, the Color Mixer (no Point Color), Color Grading, Amount
            {
                bool rows = true;
                for (const char* id : {"mask_amount", "edit_brightness", "edit_contrast", "edit_highlights", "edit_shadows", "edit_whites", "edit_blacks", "edit_texture",
                                       "edit_clarity", "edit_vibrance", "edit_saturation", "edit_hsl_red_hue", "edit_hsl_magenta_luminance", "edit_grade_shadows_luminance",
                                       "edit_blending", "edit_balance"})
                    rows = rows && row_of(id) != nullptr;
                why("block_rows", rows && mp->curve() != nullptr && mp->wheel("edit_grade_global") != nullptr && row_of("edit_contrast")->isVisibleTo(&panel));
                bool none = row_of("scene_dehaze") == nullptr && row_of("edit_point_hue") == nullptr;
                for (const QWidget* c : mp->findChildren<QWidget*>()) {
                    if (dynamic_cast<const PointColorPanel*>(c)) none = false;
                    if (const auto* r = dynamic_cast<const SliderRow*>(c)) none = none && r->control().id != "scene_dehaze" && !r->control().id.starts_with("edit_point");
                }
                why("no_dehaze_no_point", none);
                const std::vector<std::string_view> order = {"edit_brightness", "edit_contrast", "edit_highlights", "edit_shadows", "edit_whites",
                                                              "edit_blacks", "edit_texture", "edit_clarity", "edit_vibrance", "edit_saturation"};
                bool in_order = true;
                for (size_t i = 1; i < order.size(); ++i)
                    in_order = in_order && row_of(std::string(order[i]).c_str())->mapTo(mp, QPoint()).y() > row_of(std::string(order[i - 1]).c_str())->mapTo(mp, QPoint()).y();
                why("basic_order", in_order);
                why("title_en", mp->adjust_title() == QStringLiteral("Mask 2"));
            }
            // each mask shows its own values
            {
                RenderSettings s = w->settings();
                s.masks[0].edit.contrast = 10;
                s.masks[1].edit.contrast = 20;
                panel.set_settings(s);
                w->settings_changed(s, Change{"mask_edit_contrast#1", false, false});
                settle(60);
                mp->select_mask(1);
                const bool one = row_of("edit_contrast")->value() == 10 && mp->adjust_title() == QStringLiteral("Mask 1");
                mp->select_mask(2);
                why("own_values", one && row_of("edit_contrast")->value() == 20);
                const size_t p0 = pos();
                w->action(Act::Undo)->trigger();
                settle(60);
                // (both masks' contrast were set by that one settings change, so one undo takes both back to 0; the block shows it at once)
                why("undo_shows_in_block", pos() == p0 - 1 && row_of("edit_contrast")->value() == 0 && w->settings().masks[0].edit.contrast == 0 &&
                                               w->settings().masks[1].edit.contrast == 0);
            }
            // a clean start: both masks identity, the selected one 2
            {
                set_masks(masks_of({1, 1}));
                RenderSettings s = w->settings();
                s.masks[0].edit.saturation = 10;
                panel.set_settings(s);
                w->settings_changed(s, Change{"mask_edit_saturation#1", false, false});
                settle(60);
                mp->select_mask(2);
            }
            // one change per kind of control, bytes and settings back through undo and redo
            const auto only_mask2 = [&](const RenderSettings& after, const RenderSettings& before) {
                RenderSettings expect = before;
                expect.masks[1] = after.masks[1];
                return expect == after && !(after.masks[1] == before.masks[1]);
            };
            const auto round_trip = [&](const char* what, const std::string& id_prefix, const std::function<void()>& act) {
                wait_idle();
                const RenderSettings before = w->settings();
                const uint64_t pic0 = picture();
                const size_t p0 = pos();
                act();
                wait_idle();
                const RenderSettings after = w->settings();
                const uint64_t pic1 = picture();
                const bool stepped = pos() == p0 + 1 && std::string(w->history().step(p0).control) == id_prefix + "#2";
                why(what, stepped && only_mask2(after, before) && pic1 != pic0);
                w->action(Act::Undo)->trigger();
                const uint64_t pic_back = picture();
                why((std::string(what) + "_undo").c_str(), w->settings() == before && pos() == p0 && pic_back == pic0);
                w->action(Act::Redo)->trigger();
                const uint64_t pic_again = picture();
                why((std::string(what) + "_redo").c_str(), w->settings() == after && pic_again == pic1);
                w->action(Act::Undo)->trigger();
                wait_idle();
            };
            const auto track_click = [&](SliderRow* r, double t) {   // a press on the track and its let-go
                const QPointF at = r->point_at(t);
                for (QMouseEvent* e : {mouse(r, QEvent::MouseButtonPress, at), mouse(r, QEvent::MouseButtonRelease, at)}) {
                    QCoreApplication::sendEvent(r, e);
                    delete e;
                    settle(40);
                }
            };
            const auto typed = [&](SliderRow* r, const QString& text) {
                r->begin_edit();
                r->editor()->setText(text);
                r->editor()->setModified(true);   // as typed (setText leaves it unmodified)
                r->commit_edit();
                settle(60);
            };
            round_trip("slider_typed", "mask_edit_contrast", [&] { typed(row_of("edit_contrast"), QStringLiteral("20")); });
            why("label_en", [&] {
                RenderSettings s = w->settings();
                s.masks[1].edit.contrast = 20;
                return step_label("mask_edit_contrast#2", s, kDaylightXy, w->adjustments().profiles()) == L"Mask 2 Contrast +20";
            }());
            why("label_ko", [&] {
                w->set_ui_language(Lang::Ko);
                RenderSettings s = w->settings();
                s.masks[1].edit.contrast = 20;
                const bool ok = step_label("mask_edit_contrast#2", s, kDaylightXy, w->adjustments().profiles()) == L"마스크 2 대비 +20" &&
                                step_label("mask_reset#2", s, kDaylightXy, w->adjustments().profiles()) == L"마스크 2 초기화";
                w->set_ui_language(Lang::En);
                return ok && step_label("mask_reset#2", s, kDaylightXy, w->adjustments().profiles()) == L"Mask 2 Reset";
            }());
            round_trip("slider_track", "mask_edit_brightness", [&] { track_click(row_of("edit_brightness"), 0.8); });
            {   // Amount only shows on a mask that changes the picture: this one gets Contrast (a step of its own)
                RenderSettings s = w->settings();
                s.masks[1].edit.contrast = 30;
                panel.set_settings(s);
                w->settings_changed(s, Change{"mask_edit_contrast#2", false, false});
                settle(60);
            }
            round_trip("amount", "mask_edit_amount", [&] { track_click(row_of("mask_amount"), 0.4); });
            round_trip("hsl", "mask_edit_hsl_red_hue", [&] { typed(row_of("edit_hsl_red_hue"), QStringLiteral("30")); });
            round_trip("wheel", "mask_edit_grade_shadows", [&] {
                ColorWheel* wh = mp->wheel("edit_grade_shadows");
                const QPointF c = wh->centre(), at(c.x() + wh->radius() * 0.5, c.y());
                for (QMouseEvent* e : {mouse(wh, QEvent::MouseButtonPress, at), mouse(wh, QEvent::MouseButtonRelease, at)}) {
                    QCoreApplication::sendEvent(wh, e);
                    delete e;
                    settle(40);
                }
            });
            round_trip("curve", "mask_edit_tone_curve_rgb", [&] {
                CurveEditor* ce = mp->curve();
                const QPointF a = ce->to_widget({0.5, 0.5}), b = ce->to_widget({0.5, 0.75});
                QMouseEvent* press = mouse(ce, QEvent::MouseButtonPress, a);
                QCoreApplication::sendEvent(ce, press);
                delete press;
                for (int i = 1; i <= 5; ++i) {
                    QMouseEvent* mv = mouse(ce, QEvent::MouseMove, a + (b - a) * (i / 5.0));
                    QCoreApplication::sendEvent(ce, mv);
                    delete mv;
                }
                QMouseEvent* rel = mouse(ce, QEvent::MouseButtonRelease, b);
                QCoreApplication::sendEvent(ce, rel);
                delete rel;
                settle(60);
            });
            // the reset: that mask's adjustments only, one step
            {
                RenderSettings s = w->settings();
                s.masks[0].edit.contrast = 11;
                s.masks[1].edit.contrast = 20;
                s.masks[1].edit.vibrance = -30;
                s.masks[1].amount = 60;
                s.masks[1].name = "Sky";
                panel.set_settings(s);
                w->settings_changed(s, Change{"mask_edit_contrast#2", false, false});
                settle(60);
                wait_idle();
                const RenderSettings before = w->settings();
                const size_t p0 = pos();
                mp->reset_button()->click();
                settle(100);
                RenderSettings expect = before;
                expect.masks[1].edit = EditLayer{};
                expect.masks[1].tone_curve = CurveSet{};
                expect.masks[1].amount = 100;   // the reset takes Amount back too (name, show, parts stay)
                why("reset_only_that", w->settings() == expect && pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_reset#2");
                w->action(Act::Undo)->trigger();
                settle(60);
                why("reset_undo", w->settings() == before && pos() == p0);
                w->action(Act::Redo)->trigger();
                settle(60);
                mp->reset_button()->click();   // already identity: no step
                settle(60);
                why("reset_twice_no_step", pos() == p0 + 1);
                w->action(Act::Undo)->trigger();
                settle(60);
                // only Amount changed: the ↺ is live and takes it back to 100
                RenderSettings only_amount = w->settings();
                only_amount.masks[1].edit = EditLayer{};
                only_amount.masks[1].tone_curve = CurveSet{};
                only_amount.masks[1].amount = 60;
                panel.set_settings(only_amount);
                w->settings_changed(only_amount, Change{"mask_edit_amount#2", false, false});
                settle(60);
                wait_idle();
                const bool live = mp->reset_button()->isEnabled();
                const size_t p1 = pos();
                mp->reset_button()->click();
                settle(100);
                why("reset_amount_only", live && pos() == p1 + 1 && w->settings().masks[1].amount == 100 && !mp->reset_button()->isEnabled());
                w->action(Act::Undo)->trigger();
                settle(60);
            }
            // a drag with several moves is one History step (the previews are not)
            {
                mp->select_mask(2);
                settle(60);
                wait_idle();
                const RenderSettings before = w->settings();
                const size_t p0 = pos();
                SliderRow* r = row_of("edit_contrast");
                std::vector<QMouseEvent*> evs = {mouse(r, QEvent::MouseButtonPress, r->point_at(0.3))};
                for (const double t : {0.35, 0.45, 0.55, 0.65}) evs.push_back(mouse(r, QEvent::MouseMove, r->point_at(t)));
                evs.push_back(mouse(r, QEvent::MouseButtonRelease, r->point_at(0.65)));
                for (QMouseEvent* e : evs) {
                    QCoreApplication::sendEvent(r, e);
                    delete e;
                    settle(40);
                }
                settle(100);
                wait_idle();
                why("held_drag_one_step", pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_edit_contrast#2" && only_mask2(w->settings(), before));
                w->action(Act::Undo)->trigger();
                settle(60);
            }
            // Amount 0 is the picture without the mask (the other mask stays), to the byte
            {
                const auto fresh = [&](const RenderSettings& st, const char* id) {   // a settings change and the hash of the render it made (none: 0)
                    size_t n0;
                    {
                        std::lock_guard lk(hash_mu);
                        n0 = hashes.size();
                    }
                    panel.set_settings(st);
                    w->settings_changed(st, Change{id, false, false});
                    settle(60);
                    wait_idle();
                    std::lock_guard lk(hash_mu);
                    return hashes.size() > n0 ? hashes.back() : uint64_t(0);
                };
                RenderSettings s = w->settings();
                s.masks[1].edit.contrast = 20;
                s.masks[1].amount = 100;
                const uint64_t full = fresh(s, "mask_edit_amount#2");
                s.masks[1].amount = 0;
                const uint64_t zero = fresh(s, "mask_edit_amount#2");
                RenderSettings without = s;
                without.masks.erase(without.masks.begin() + 1);
                const uint64_t none = fresh(without, "mask_delete");
                why("amount_zero_bytes", full != 0 && zero != 0 && none != 0 && full != zero && zero == none);
                w->action(Act::Undo)->trigger();
                settle(60);
            }
            // R13: a held slider hides the overlay; the let-go brings it back
            {
                mp->select_mask(2);   // (the undo above put the list back at its first mask)
                if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: earlier gestures may have turned it on already
                wait_idle();
                why("overlay_on_first",w->mask_overlay_visible() && w->mask_view_wanted() == 2);
                SliderRow* r = row_of("edit_contrast");
                const QPointF at = r->point_at(0.3);
                QMouseEvent* press = mouse(r, QEvent::MouseButtonPress, at);
                QCoreApplication::sendEvent(r, press);
                delete press;
                settle(40);
                why("held_hides", r->held() && panel.dragging() && !w->mask_overlay_visible() && w->mask_view_wanted() < 0);
                QMouseEvent* rel = mouse(r, QEvent::MouseButtonRelease, at);
                QCoreApplication::sendEvent(r, rel);
                delete rel;
                settle(100);
                wait_idle();
                why("let_go_shows", !r->held() && !panel.dragging() && w->mask_overlay_visible() && w->mask_view_wanted() == 2);
                if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            }
            w->renderer()->on_full_pixels = {};
            leave_mode();
            set_masks({});
            check("adjust", why.s.empty(), why.s);
        }
        // ---- mask_ev_undo (plan 29 task 5b): the Exposure row right under Amount (in the block's top part) with its tooltip; a drag on it is one step
        // "mask_edit_exposure#1" that changes the picture; Undo gives the settings and the picture bytes of before, Redo those of after; the ↺ takes it to 0
        {
            Why why;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;   // the Release full renders, FNV-1a over the floats
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            leave_mode();
            set_masks(masks_of({1, 1}));
            key(kShiftW);
            mp->select_mask(1);
            settle(100);
            SliderRow* row = mp->slider("mask_exposure");
            const SliderRow* amount = mp->slider("mask_amount");
            const auto y_of = [&](const QWidget* c) { return c->mapTo(mp, QPoint()).y(); };
            why("row", row && amount && row->isVisibleTo(&panel) && row->value() == 0 && row->parentWidget() == amount->parentWidget() &&
                           y_of(row) > y_of(amount) && row->toolTip() == qtr(Str::MaskExposureTip));
            if (row) {
                panel.ensureWidgetVisible(row);
                wait_idle();
                const RenderSettings before = w->settings();
                const uint64_t pic0 = picture();
                const size_t p0 = pos();
                // 0 -> about +1.2 EV (0.65 of -4..4): a press, moves, a let-go
                std::vector<QMouseEvent*> evs = {mouse(row, QEvent::MouseButtonPress, row->point_at(0.5))};
                for (const double t : {0.55, 0.6, 0.65}) evs.push_back(mouse(row, QEvent::MouseMove, row->point_at(t)));
                evs.push_back(mouse(row, QEvent::MouseButtonRelease, row->point_at(0.65)));
                for (QMouseEvent* e : evs) {
                    QCoreApplication::sendEvent(row, e);
                    delete e;
                    settle(40);
                }
                settle(100);
                wait_idle();
                const RenderSettings after = w->settings();
                const double got = after.masks[0].exposure_ev;
                RenderSettings expect = before;
                expect.masks[0].exposure_ev = got;
                why("one_step", pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_edit_exposure#1" && after == expect &&
                                    got >= 1.0 && got <= 1.4);
                const uint64_t pic1 = picture();
                why("changes_picture", pic0 != 0 && pic1 != 0 && pic1 != pic0);
                w->action(Act::Undo)->trigger();
                why("undo", w->settings() == before && pos() == p0 && row->value() == 0 && picture() == pic0);
                w->action(Act::Redo)->trigger();
                why("redo", w->settings() == after && pos() == p0 + 1 && row->value() == got && picture() == pic1);
                const bool live = mp->reset_button()->isEnabled();
                mp->reset_button()->click();
                settle(100);
                why("reset", live && w->settings().masks[0].exposure_ev == 0 && pos() == p0 + 2 && row->value() == 0 && picture() == pic0);
                char text[64];
                std::snprintf(text, sizeof text, " mask_ev_drag_value=%.2f", got);
                line += text;
            }
            w->renderer()->on_full_pixels = {};
            leave_mode();
            set_masks({});
            wait_idle();
            check("mask_ev_undo", why.s.empty(), why.s);
        }
        // ---- moire (plan 25b task 4, P25b-R12, Review Focus 1..3, G2): the Moire row of the mask's Detail block on the real window; a mask whose only adjustment is Moire
        {
            Why why, why_undo, why_brush, why_export;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;   // the Release full renders, FNV-1a over the floats
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            leave_mode();
            set_masks(masks_of({1, 1}));
            key(kShiftW);
            mp->select_mask(1);
            settle(100);
            SliderRow* row = mp->slider("mask_moire");
            SliderRow* balance = mp->slider("edit_balance");
            const SectionHeader* detail = nullptr;
            for (QToolButton* b : mp->findChildren<QToolButton*>())   // (SectionHeader has no Q_OBJECT: findChildren cannot take it)
                if (const auto* h = dynamic_cast<const SectionHeader*>(b); h && h->title() == Str::SecDetail) detail = h;
            if (row) panel.ensureWidgetVisible(row);
            const auto y_of = [&](const QWidget* c) { return c->mapTo(mp, QPoint()).y(); };
            why("row", row && balance && detail && row->isVisibleTo(&panel) && detail->isVisibleTo(&panel) && row->control().id == "mask_moire" && row->value() == 0 &&
                           y_of(detail) > y_of(balance) && y_of(row) > y_of(detail));
            if (row) {
                wait_idle();
                const RenderSettings before = w->settings();
                const uint64_t pic0 = picture();
                const size_t p0 = pos();
                // 0 -> 60: a press, moves, a let-go: one step (the overlay is off in this part; the held-and-hidden part is below)
                std::vector<QMouseEvent*> evs = {mouse(row, QEvent::MouseButtonPress, row->point_at(0.3))};
                for (const double t : {0.4, 0.5, 0.6}) evs.push_back(mouse(row, QEvent::MouseMove, row->point_at(t)));
                evs.push_back(mouse(row, QEvent::MouseButtonRelease, row->point_at(0.6)));
                for (QMouseEvent* e : evs) {
                    QCoreApplication::sendEvent(row, e);
                    delete e;
                    settle(40);
                }
                settle(100);
                wait_idle();
                const RenderSettings after = w->settings();
                const int got = after.masks[0].moire;
                RenderSettings expect = before;
                expect.masks[0].moire = got;
                why("one_step", pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_edit_moire#1" && after == expect && got >= 58 && got <= 62);
                why("row_shows_value", row->value() == got && !row->held());
                const uint64_t pic1 = picture();
                why("changes_picture", pic0 != 0 && pic1 != 0 && pic1 != pic0);
                {   // the History names (the typed 60 is the one the owner reads)
                    RenderSettings s60 = after;
                    s60.masks[0].moire = 60;
                    why("label_en", step_label("mask_edit_moire#1", s60, kDaylightXy, w->adjustments().profiles()) == L"Mask 1 Moiré 60");
                    w->set_ui_language(Lang::Ko);
                    const bool ko = step_label("mask_edit_moire#1", s60, kDaylightXy, w->adjustments().profiles()) == L"마스크 1 모아레 60";
                    w->set_ui_language(Lang::En);
                    why("label_ko", ko);
                    why("label_step", step_label(w->history().step(p0).control, after, kDaylightXy, w->adjustments().profiles()) ==
                                          L"Mask 1 Moiré " + std::to_wstring(got));
                }
                // moire_undo: undone, the settings are == and the picture the same bytes as before the drag; done again, the bytes of after
                w->action(Act::Undo)->trigger();
                const uint64_t pic_back = picture();
                why_undo("undo_settings", w->settings() == before && pos() == p0 && row->value() == 0);
                why_undo("undo_bytes", pic_back == pic0);
                w->action(Act::Redo)->trigger();
                const uint64_t pic_again = picture();
                why_undo("redo_settings", w->settings() == after && pos() == p0 + 1 && row->value() == got);
                why_undo("redo_bytes", pic_again == pic1);
                // the ↺: live with only Moire set; it takes Moire back to 0 as one step, the picture as before; undone, as after
                const bool live = mp->reset_button()->isEnabled();
                mp->reset_button()->click();
                settle(100);
                wait_idle();
                why("reset_moire", live && w->settings().masks[0].moire == 0 && pos() == p0 + 2 && std::string(w->history().step(p0 + 1).control) == "mask_reset#1" &&
                                       row->value() == 0 && !mp->reset_button()->isEnabled() && picture() == pic0);
                w->action(Act::Undo)->trigger();
                settle(100);
                why("reset_undo", w->settings() == after && pos() == p0 + 1 && picture() == pic1);
                // the held row hides the overlay, the let-go brings it back (R13); one more step, undone
                if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
                wait_idle();
                why("overlay_on_first", w->mask_overlay_visible() && w->mask_view_wanted() == 1);
                const QPointF at = row->point_at(0.2);
                QMouseEvent* press = mouse(row, QEvent::MouseButtonPress, at);
                QCoreApplication::sendEvent(row, press);
                delete press;
                settle(40);
                why("held_hides", row->held() && panel.dragging() && !w->mask_overlay_visible() && w->mask_view_wanted() < 0);
                QMouseEvent* rel = mouse(row, QEvent::MouseButtonRelease, at);
                QCoreApplication::sendEvent(row, rel);
                delete rel;
                settle(100);
                wait_idle();
                why("let_go_shows", !row->held() && !panel.dragging() && w->mask_overlay_visible() && w->mask_view_wanted() == 1 && pos() == p0 + 2);
                if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
                w->action(Act::Undo)->trigger();
                settle(100);
                why("held_undo", w->settings() == after && pos() == p0 + 1);
            }
            w->renderer()->on_full_pixels = {};   // plan 29 task 5 fix round 1: race-free (LockedHook): a running call ends first
            leave_mode();
            set_masks({});
            wait_idle();
            check("moire", why.s.empty(), why.s);
            check("moire_undo", why_undo.s.empty(), why_undo.s);

            // moire_brush (Review Focus 3): a new brush mask whose only adjustment is Moire 60, one stroke: no exception, a picture came; the picture changes under the stroke
            // (the 24 x 24 blocks of the Release picture, each hashed) and nowhere far from it
            {
                constexpr int kB = 24;
                const QSize up = w->photo_size();
                std::mutex bm;
                std::vector<uint64_t> blocks;
                bool nonblank = false;
                w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                    if (k != JobKind::Release && k != JobKind::Load) return;
                    if (px.size() != size_t(up.width()) * size_t(up.height()) * 3) return;
                    std::vector<uint64_t> h(size_t(kB) * kB, 14695981039346656037ull);
                    std::vector<size_t> bx(size_t(up.width()));
                    for (int x = 0; x < up.width(); ++x) bx[size_t(x)] = size_t(x) * kB / size_t(up.width());
                    bool any = false, finite = true;
                    for (int y = 0; y < up.height(); ++y) {
                        const size_t by = size_t(y) * kB / size_t(up.height()) * kB;
                        const float* p = &px[size_t(y) * size_t(up.width()) * 3];
                        for (int x = 0; x < up.width(); ++x)
                            for (int c = 0; c < 3; ++c) {
                                const float v = p[size_t(x) * 3 + size_t(c)];
                                uint64_t& b = h[by + bx[size_t(x)]];
                                b = (b ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
                                any = any || v > 0;
                                finite = finite && std::isfinite(v);
                            }
                    }
                    std::lock_guard lk(bm);
                    blocks = std::move(h);
                    nonblank = any && finite;
                };
                const auto blocks_now = [&] {
                    wait_idle();
                    std::lock_guard lk(bm);
                    return blocks;
                };
                Mask m;
                m.id = 1;
                m.moire = 60;
                m.parts.push_back(part_of(100, PartKind::brush, Join::add));
                set_masks({m});
                const std::vector<uint64_t> b0 = blocks_now();
                const size_t p0 = pos();
                key(QKeyCombination(Qt::Key_K));
                mp->select_part(1, 100);
                settle(60);
                const QSize f = w->shown_size();
                drag_picture({0.3 * f.width(), 0.5 * f.height()}, {0.7 * f.width(), 0.5 * f.height()}, false);
                settle(300);
                const std::vector<uint64_t> b1 = blocks_now();
                const auto& ms = w->settings().masks;
                why_brush("stroke_made", pos() == p0 + 1 && ms.size() == 1 && ms[0].moire == 60 && ms[0].parts.size() == 1 && ms[0].parts[0].strokes.size() == 1);
                bool sizes = b0.size() == size_t(kB) * kB && b1.size() == b0.size();
                size_t under = 0, far_changed = 0;
                if (sizes)
                    for (int by = 0; by < kB; ++by)
                        for (int bx = 0; bx < kB; ++bx) {
                            const bool differs = b0[size_t(by) * kB + size_t(bx)] != b1[size_t(by) * kB + size_t(bx)];
                            if (differs && std::abs(by - kB / 2) <= 1 && bx >= kB * 3 / 10 && bx <= kB * 7 / 10) ++under;
                            if (differs && std::abs(by - kB / 2) >= 5) ++far_changed;
                        }
                char text[64];
                std::snprintf(text, sizeof text, " moire_brush_blocks_under=%zu far=%zu", under, far_changed);
                line += text;
                why_brush("picture_came", sizes && nonblank);
                why_brush("changes_under_stroke", under > 0);
                why_brush("far_unchanged", far_changed == 0);
                w->action(Act::Undo)->trigger();
                settle(100);
                why_brush("undo_bytes", blocks_now() == b0);
                w->renderer()->on_full_pixels = {};
                leave_mode();
                set_masks({});
                wait_idle();
                check("moire_brush", why_brush.s.empty(), why_brush.s);
            }

            // moire_export (Review Focus 2, G2): the exported file at the photo's size and the Release picture (both reduced to 48 x 48 block means) agree to a mean |d| <= 0.01
            // [estimate]; the peak working set after the export with Moire 60 is printed beside the one after the same export with Moire 0 (the run's first two exports)
            {
                constexpr int kB = 48;
                const QSize up = w->photo_size();
                std::mutex gm;
                std::vector<double> release_rgb;
                w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                    if (k != JobKind::Release && k != JobKind::Load) return;
                    if (px.size() != size_t(up.width()) * size_t(up.height()) * 3) return;
                    std::vector<double> sum(size_t(kB) * kB * 3), cnt(size_t(kB) * kB);
                    for (int y = 0; y < up.height(); y += 4)
                        for (int x = 0; x < up.width(); x += 4) {
                            const size_t b = size_t(y * kB / up.height()) * kB + size_t(x * kB / up.width());
                            const float* p = &px[(size_t(y) * size_t(up.width()) + size_t(x)) * 3];
                            for (int c = 0; c < 3; ++c) sum[b * 3 + size_t(c)] += p[c];
                            cnt[b] += 1;
                        }
                    for (size_t b = 0; b < cnt.size(); ++b)
                        for (size_t c = 0; c < 3; ++c) sum[b * 3 + c] = cnt[b] > 0 ? sum[b * 3 + c] / cnt[b] : 0;
                    std::lock_guard lk(gm);
                    release_rgb = std::move(sum);
                };
                const auto release_now = [&] {
                    wait_idle();
                    std::lock_guard lk(gm);
                    return release_rgb;
                };
                const auto file_rgb = [&](const fs::path& file) {   // the decoded file's block means, R G B in 0..1
                    raw::ComApartment com;
                    const raw::Preview jpg = raw::read_jpeg(file);
                    if (jpg.width != up.width() || jpg.height != up.height()) return std::vector<double>{};
                    std::vector<double> sum(size_t(kB) * kB * 3), cnt(size_t(kB) * kB);
                    for (int y = 0; y < jpg.height; y += 4)
                        for (int x = 0; x < jpg.width; x += 4) {
                            const size_t b = size_t(y * kB / jpg.height) * kB + size_t(x * kB / jpg.width);
                            const uint8_t* p = &jpg.bgra[(size_t(y) * size_t(jpg.width) + size_t(x)) * 4];   // B G R A
                            sum[b * 3] += p[2] / 255.0, sum[b * 3 + 1] += p[1] / 255.0, sum[b * 3 + 2] += p[0] / 255.0;
                            cnt[b] += 1;
                        }
                    for (size_t b = 0; b < cnt.size(); ++b)
                        for (size_t c = 0; c < 3; ++c) sum[b * 3 + c] = cnt[b] > 0 ? sum[b * 3 + c] / cnt[b] : 0;
                    return sum;
                };
                const auto export_of = [&](const RenderSettings& st, const fs::path& file) {
                    std::error_code ec;
                    fs::remove(file, ec);
                    std::optional<ExportDone> done;
                    w->on_export = [&](const ExportDone& d) { done = d; };
                    w->export_to(file, false, 95, st);
                    pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(120));
                    w->on_export = {};
                    return done && done->error.empty() && fs::is_regular_file(file);
                };
                const auto bytes_of = [](const fs::path& file) {
                    std::ifstream in(file, std::ios::binary);
                    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                };
                const fs::path f0 = parent / (stem + L"_moire_export_0.jpg"), f60 = parent / (stem + L"_moire_export_60.jpg");
                std::vector<Mask> M = masks_of({1});
                M[0].edit.contrast = 20;   // the mask acts in both exports; Moire is the only difference
                set_masks(M);
                wait_idle();
                const bool e0 = export_of(w->settings(), f0);
                const double peak_plain = peak_working_set_mib();
                M[0].moire = 60;
                set_masks(M);
                const std::vector<double> rel = release_now();
                const bool e60 = export_of(w->settings(), f60);
                const double peak_moire = peak_working_set_mib();
                why_export("exports_written", e0 && e60);
                const std::vector<double> got = e60 ? file_rgb(f60) : std::vector<double>{};
                double dmean = -1;
                if (!got.empty() && got.size() == rel.size()) {
                    dmean = 0;
                    for (size_t i = 0; i < got.size(); ++i) dmean += std::abs(got[i] - rel[i]);
                    dmean /= double(got.size());
                }
                char text[160];
                std::snprintf(text, sizeof text, " moire_export_dmean=%.5f peak_plain_mib=%.1f peak_moire_mib=%.1f", dmean, peak_plain, peak_moire);
                line += text;
                why_export("dmean", dmean >= 0 && dmean <= 0.01);
                why_export("differs_from_moire_0", e0 && e60 && bytes_of(f0) != bytes_of(f60));
                why_export("peak_plus_64", peak_plain > 0 && peak_moire > 0 && peak_moire <= peak_plain + 64);
                std::error_code ec;
                fs::remove(f0, ec);
                fs::remove(f60, ec);
                w->renderer()->on_full_pixels = {};
                set_masks({});
                wait_idle();
                check("moire_export", why_export.s.empty(), why_export.s);
            }
        }
        // ---- gradients (task 10): a linear and a radial gradient made, moved, turned and stretched with real canvas events; the Feather row
        {
            Why why;
            set_masks({});
            wait_idle();
            const QSize f = w->shown_size();
            const auto drag = [&](Vec2 a, Vec2 b) { drag_picture(a, b, false); };
            const auto map = [&] { return mask_map(w->settings(), w->photo_size().width(), w->photo_size().height(), f.width(), f.height()); };
            const auto px_of = [&](double fx, double fy) { return Vec2{fx * f.width(), fy * f.height()}; };
            const double pp = 1 / ((canvas_at({1, 0}).x() - canvas_at({0, 0}).x()) * w->canvas()->devicePixelRatioF());   // picture px per device px
            const auto dev = [&](double device_px) { return device_px * pp; };
            const auto last_control = [&] { return std::string(w->history().step(pos() - 1).control); };
            const auto part_of_mask = [&](size_t i) { return w->settings().masks.at(i).parts.at(0); };
            const auto near_s = [](Vec2 a, Vec2 b, double tol) { return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol; };
            const auto marks_ok = [&] {   // the handles plus the guides (none) within kMaxSegments, and the overlay mark as asked
                const auto& m = w->mask_marks_posted();
                return m.has_value() && m->segments.size() <= display::kMaxSegments;
            };
            // linear: a new gradient makes a mask, one step
            key(QKeyCombination(Qt::Key_M));
            const size_t p0 = pos();
            // F2: held, the new gradient is already selected and carries the mask id: no Release render while the button is down
            const auto releases = [&] {
                size_t n = 0;
                for (const FrameTimes& fr : w->renderer()->frames())
                    if (fr.generation == w->generation() && fr.kind == JobKind::Release) ++n;
                return n;
            };
            const size_t r0 = releases();
            if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: off before the gesture, to see it turn on
            const bool pref_off = !w->mask_overlay_pref();
            const QPointF held_at = drag_picture(px_of(0.3, 0.3), px_of(0.7, 0.6), true);
            why("new_no_release", releases() == r0 && mp->selected_mask() == 1 && w->mask_view_posted() == 1 && pos() == p0);
            send_mouse(QEvent::MouseButtonRelease, held_at);
            settle(120);
            why("linear_one_step", pos() == p0 + 1 && last_control() == "mask_linear" && w->settings().masks.size() == 1 && w->settings().masks[0].parts.size() == 1 &&
                                       part_of_mask(0).kind == PartKind::linear);
            const MaskPart lin = w->settings().masks.empty() || w->settings().masks[0].parts.empty() ? MaskPart{} : part_of_mask(0);
            why("linear_ends", near_s(lin.a, screen_to_s(map(), px_of(0.3, 0.3)), 2e-3) && near_s(lin.b, screen_to_s(map(), px_of(0.7, 0.6)), 2e-3));
            why("linear_selected", mp->selected_mask() == 1 && mp->selected_part() == lin.id);
            why("linear_overlay_held", w->mask_overlay_held() && w->mask_overlay_visible() && w->mask_marks_posted().has_value() && w->mask_marks_posted()->overlay && marks_ok());
            const auto seg_count = [&] { return w->mask_marks_posted().has_value() ? w->mask_marks_posted()->segments.size() : size_t(-1); };
            why("linear_segments", seg_count() > 2 + 1 + 3 * kRingSides + kDotSides && seg_count() <= 2 + kMaxDashes + 3 * kRingSides + kDotSides);
            const auto linear_count_ok = [&] { return seg_count() > 2 + 1 + 3 * kRingSides + kDotSides && seg_count() <= 2 + kMaxDashes + 3 * kRingSides + kDotSides; };
            settle(900);
            // plan 25a (P25a-R1): a new gradient turned Show Overlay on (saved): it stays after the hold
            why("overlay_auto_linear", pref_off && w->mask_overlay_pref() && load_app_config(app_json).mask_overlay && !w->mask_overlay_held() &&
                                           w->mask_overlay_visible() && w->mask_marks_posted().has_value() && w->mask_marks_posted()->overlay && marks_ok());
            // the pin moves it, one step
            const Vec2 mid{(lin.a[0] + lin.b[0]) / 2, (lin.a[1] + lin.b[1]) / 2};
            const Vec2 mid_px = s_to_screen(map(), mid);
            drag(mid_px, {mid_px[0] + dev(60), mid_px[1] - dev(20)});
            why("pin_one_step", pos() == p0 + 2 && last_control() == "mask_move");
            const MaskPart moved = part_of_mask(0);
            const double dx = moved.a[0] - lin.a[0], dy = moved.a[1] - lin.a[1];
            why("pin_moved", std::abs(dx) > 1e-3 && std::abs(moved.b[0] - lin.b[0] - dx) < 1e-9 && std::abs(moved.b[1] - lin.b[1] - dy) < 1e-9);
            // an end turns and stretches it
            const Vec2 end_px = s_to_screen(map(), moved.b);
            drag(end_px, {end_px[0] - dev(80), end_px[1] + dev(90)});
            const MaskPart turned = part_of_mask(0);
            why("end_one_step", pos() == p0 + 3 && last_control() == "mask_move" && turned.a == moved.a && turned.b != moved.b);
            // undo: each step back, and again
            const std::vector<std::array<float, 4>> turned_segs = w->mask_marks_posted() ? w->mask_marks_posted()->segments : std::vector<std::array<float, 4>>{};
            for (const size_t back : {size_t(2), size_t(1), size_t(0)}) {
                w->action(Act::Undo)->trigger();
                settle(60);
                why("undo_gradient", pos() == p0 + back);
                // F1: the posted handles follow the undo (the part back where it was; none once the mask is gone)
                why("undo_marks", back > 0 ? linear_count_ok() && w->mask_marks_posted()->segments != turned_segs : seg_count() == 0);
            }
            why("undo_removes", w->settings().masks.empty());
            for (int i = 0; i < 3; ++i) w->action(Act::Redo)->trigger();
            settle(100);
            why("redo_back", pos() == p0 + 3 && part_of_mask(0).b == turned.b);
            // (the undo of the creation cleared the selection: nothing selected, no handles; selecting the part brings back the turned part's)
            why("redo_marks", seg_count() == 0);
            mp->select_part(1, part_of_mask(0).id);
            settle(100);
            why("redo_marks_selected", linear_count_ok() && w->mask_marks_posted()->segments == turned_segs);   // (a part row of the same mask reposts the handles)
            // too short a drag: no step, no mask
            const size_t p3 = pos();
            mp->select_part(1, -1);   // no handles to take
            drag(px_of(0.5, 0.8), {0.5 * f.width() + dev(1), 0.8 * f.height()});   // 1 device px: under 1 % of the long side
            why("short_none", pos() == p3 && w->settings().masks.size() == 1);
            drag(px_of(-0.03, 0.5), px_of(0.3, 0.5));   // F4: a press outside the picture starts nothing
            why("outside_none", pos() == p3 && w->settings().masks.size() == 1);
            // a gradient joined to the selected mask with the Add tool: a part, not a mask
            mp->prepare({MaskTool::Linear, false, Join::subtract});
            drag(px_of(0.1, 0.9), px_of(0.2, 0.7));
            why("part_added", pos() == p3 + 1 && last_control() == "mask_linear" && w->settings().masks.size() == 1 && w->settings().masks[0].parts.size() == 2 &&
                                  w->settings().masks[0].parts[1].join == Join::subtract);
            w->action(Act::Undo)->trigger();
            settle(60);
            // radial: Shift+M, a drag from the centre: an ellipse, a new mask
            key(kShiftM);
            const size_t p4 = pos();
            drag(px_of(0.5, 0.5), px_of(0.7, 0.62));
            why("radial_one_step", pos() == p4 + 1 && last_control() == "mask_radial" && w->settings().masks.size() == 2 && w->settings().masks[1].parts[0].kind == PartKind::radial);
            const MaskPart rad = w->settings().masks.size() > 1 && !w->settings().masks[1].parts.empty() ? w->settings().masks[1].parts[0] : MaskPart{};
            why("radial_centre", near_s(rad.centre, screen_to_s(map(), px_of(0.5, 0.5)), 2e-3) && rad.rx > 0.05 && rad.ry > 0.02 && rad.angle == 0);
            why("radial_segments", w->mask_marks_posted().has_value() && w->mask_marks_posted()->segments.size() == kMaxPartSegments && marks_ok());
            settle(900);
            // the pin, a radius, turning
            const Vec2 c_px = s_to_screen(map(), rad.centre);
            drag(c_px, {c_px[0] + dev(40), c_px[1] + dev(30)});
            const MaskPart r1 = w->settings().masks[1].parts[0];
            why("radial_pin", pos() == p4 + 2 && last_control() == "mask_move" && r1.rx == rad.rx && r1.ry == rad.ry && r1.centre != rad.centre);
            const Vec2 h0 = s_to_screen(map(), {r1.centre[0] + r1.rx, r1.centre[1]});   // the +x radius handle (aspect 3 : 2: metric x = S x)
            drag(h0, {h0[0] + dev(70), h0[1]});
            const MaskPart r2 = w->settings().masks[1].parts[0];
            why("radial_radius", pos() == p4 + 3 && r2.rx > r1.rx + 0.01 && r2.ry == r1.ry && r2.centre == r1.centre);
            const Vec2 ring = s_to_screen(map(), {r2.centre[0] + r2.rx, r2.centre[1]});
            drag({ring[0] + dev(14), ring[1]}, {ring[0] + dev(14), ring[1] + dev(70)});   // outside the outline, near it: turns it
            const MaskPart r3 = w->settings().masks[1].parts[0];
            why("radial_turn", pos() == p4 + 4 && last_control() == "mask_move" && std::abs(r3.angle) > 1 && r3.rx == r2.rx && r3.ry == r2.ry);
            // Feather: a row while the part is radial, one step "mask_move"
            SliderRow* fr = mp->slider("mask_feather");
            why("feather_row", fr != nullptr && fr->isVisibleTo(&panel) && std::abs(fr->value() - 50) < 1e-9);
            if (fr) {
                const QPointF at = fr->point_at(0.8);
                for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent* e = mouse(fr, t, at);
                    QCoreApplication::sendEvent(fr, e);
                    delete e;
                    settle(40);
                    // F3: Feather held keeps the overlay (the soft edge is what is judged); the other sliders hide it
                    if (t == QEvent::MouseButtonPress) why("feather_keeps_overlay", fr->held() && w->mask_overlay_visible() && w->mask_view_wanted() == 2);
                }
                settle(100);
                why("feather_one_step", pos() == p4 + 5 && last_control() == "mask_move" && w->settings().masks[1].parts[0].feather > 0.6 &&
                                            w->settings().masks[1].parts[0].angle == r3.angle);
            }
            mp->select_mask(1);   // a linear part: the row is gone
            mp->select_part(1, part_of_mask(0).id);
            settle(60);
            why("feather_hidden", fr != nullptr && !fr->isVisibleTo(&panel));
            // undo to the start: every step one at a time, the masks back to none, redo to the end
            while (pos() > p0) {
                const size_t before = pos();
                w->action(Act::Undo)->trigger();
                settle(40);
                if (pos() != before - 1) break;
            }
            why("undo_all", pos() == p0 && w->settings().masks.empty());
            w->action(Act::Redo)->trigger();
            settle(60);
            leave_mode();
            set_masks({});
            check("gradients", why.s.empty(), why.s);
        }
        // ---- brush (task 11, P24-R6, R8, R11, R12)
        {
            Why why;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;   // the Release / Load full renders
            float view_max = -1;            // the largest m of the last full render that kept the viewed mask's m
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            w->renderer()->on_mask_view = [&](std::span<const float> m) {
                float mx = 0;
                for (const float v : m) mx = std::max(mx, v);
                std::lock_guard lk(hash_mu);
                view_max = mx;
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            const QSize f = w->shown_size();
            const auto px_of = [&](double fx, double fy) { return Vec2{fx * f.width(), fy * f.height()}; };
            const auto stroke = [&](double x0, double y0, double x1, double y1) { drag_picture(px_of(x0, y0), px_of(x1, y1), false); };
            const auto last_control = [&] { return std::string(w->history().step(pos() - 1).control); };
            const auto strokes_in = [&](size_t m, size_t p) {   // (empty when there is no such part)
                const auto& ms = w->settings().masks;
                return m < ms.size() && p < ms[m].parts.size() ? ms[m].parts[p].strokes : std::vector<StrokeRef>{};
            };
            const auto seg_count = [&] { return w->mask_marks_posted().has_value() ? w->mask_marks_posted()->segments.size() : size_t(-1); };
            const auto releases = [&] {
                size_t n = 0;
                for (const FrameTimes& fr : seen)
                    if (fr.generation == w->generation() && fr.kind == JobKind::Release) ++n;
                return n;
            };
            const auto saved_sets = [&] { return load_app_config(app_json).brush_sets == w->brush_sets(); };
            BrushSets sets;
            sets.set(BrushUse::A).size = 0.04, sets.set(BrushUse::B).size = 0.1, sets.set(BrushUse::Erase).size = 0.06;
            w->set_brush_sets_loaded(sets);
            set_masks(masks_of({1}));
            set_masks({});
            const RenderSettings s0 = w->settings();
            const size_t p_start = pos();
            key(QKeyCombination(Qt::Key_K));
            why("block_shown", mp->brush_block()->isVisibleTo(&panel) && mp->brush_chip(BrushUse::A)->on() && std::abs(mp->brush_row(0)->value() - 0.04) < 1e-9);
            if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: O-off holds until the next gesture
            const bool pref_off = !w->mask_overlay_pref() && !load_app_config(app_json).mask_overlay;
            // a stroke: a new mask (K), one step, its brush the A set's
            stroke(0.3, 0.4, 0.6, 0.45);
            std::vector<StrokeRef> st = strokes_in(0, 0);
            why("one_step", pos() == p_start + 1 && last_control() == "mask_brush" && w->settings().masks.size() == 1 && st.size() == 1 &&
                                w->settings().masks[0].parts[0].kind == PartKind::brush);
            why("stroke_a", st.size() == 1 && std::abs(st[0]->r - 0.04) < 1e-12 && !st[0]->erase && st[0]->pts.size() >= 2);
            why("selected", st.size() == 1 && mp->selected_mask() == w->settings().masks[0].id && mp->selected_part() == w->settings().masks[0].parts[0].id);
            why("overlay_held", w->mask_overlay_held() && w->mask_marks_posted().has_value() && w->mask_marks_posted()->overlay);
            settle(900);
            // plan 25a (P25a-R1): the stroke turned Show Overlay on (saved): it stays after the hold
            why("overlay_auto_brush", pref_off && w->mask_overlay_pref() && load_app_config(app_json).mask_overlay && !w->mask_overlay_held() &&
                                          w->mask_marks_posted().has_value() && w->mask_marks_posted()->overlay);
            // undo and redo: the settings before and after
            const RenderSettings s1 = w->settings();
            w->action(Act::Undo)->trigger();
            settle(60);
            why("undo", w->settings() == s0);
            w->action(Act::Redo)->trigger();
            settle(60);
            why("redo", pos() == p_start + 1 && w->settings() == s1);
            // the mask given Contrast (a step of its own), so a stroke shows in the picture
            {
                RenderSettings sc = w->settings();
                if (!sc.masks.empty()) sc.masks[0].edit.contrast = 40;   // (of -50..50)
                panel.set_settings(sc);
                w->settings_changed(sc, Change{"mask_edit_contrast#1", false, false});
                settle(60);
            }
            const size_t pc = pos();
            // a stroke into the selected brush part: the earlier stroke kept as it was (the same object); undone and redone to the byte
            if (!w->settings().masks.empty()) mp->select_part(w->settings().masks[0].id, w->settings().masks[0].parts[0].id);
            const uint64_t hb = picture();
            const RenderSettings sb0 = w->settings();
            const std::vector<StrokeRef> st1 = strokes_in(0, 0);
            stroke(0.3, 0.6, 0.6, 0.55);
            st = strokes_in(0, 0);
            why("into_part", pos() == pc + 1 && last_control() == "mask_brush" && w->settings().masks.size() == 1 && w->settings().masks[0].parts.size() == 1 &&
                                 st.size() == 2 && st1.size() == 1 && st[0].get() == st1[0].get());
            const uint64_t ha = picture();
            w->action(Act::Undo)->trigger();
            const uint64_t hu = picture();
            why("undo_bytes", w->settings() == sb0 && hb != 0 && ha != hb && hu == hb);
            w->action(Act::Redo)->trigger();
            why("redo_bytes", pos() == pc + 1 && picture() == ha);
            if (!w->settings().masks.empty()) mp->select_part(w->settings().masks[0].id, w->settings().masks[0].parts[0].id);   // (the undo moved the selection)
            settle(60);
            // the eraser: Alt held at the press, then its chip; the Erase set's size
            w->set_alt_for_test(true);
            stroke(0.35, 0.42, 0.5, 0.44);
            w->set_alt_for_test(std::nullopt);
            st = strokes_in(0, 0);
            why("alt_erase", pos() == pc + 2 && last_control() == "mask_erase" && st.size() == 3 && st[2]->erase && std::abs(st[2]->r - 0.06) < 1e-12);
            mp->brush_chip(BrushUse::Erase)->click();
            settle(60);
            why("chip_no_step", pos() == pc + 2 && w->brush_sets().use == BrushUse::Erase && mp->brush_chip(BrushUse::Erase)->on() && saved_sets());
            stroke(0.4, 0.58, 0.55, 0.56);
            st = strokes_in(0, 0);
            why("chip_erase", pos() == pc + 3 && last_control() == "mask_erase" && st.size() == 4 && st[3]->erase && std::abs(st[3]->r - 0.06) < 1e-12);
            mp->brush_chip(BrushUse::A)->click();
            settle(60);
            // /: the B set for the next stroke, and back
            key(QKeyCombination(Qt::Key_Slash));
            why("slash_b", w->brush_sets().use == BrushUse::B && mp->brush_chip(BrushUse::B)->on() && saved_sets());
            stroke(0.2, 0.7, 0.4, 0.75);
            st = strokes_in(0, 0);
            why("b_size", pos() == pc + 4 && st.size() == 5 && std::abs(st[4]->r - 0.1) < 1e-12 && !st[4]->erase);
            key(QKeyCombination(Qt::Key_Slash));
            why("slash_a", w->brush_sets().use == BrushUse::A);
            // [ ] the size, Shift+[ ] the feather, the wheel over the canvas: the next stroke's, no step, no settings change, kept in app.json
            {
                const RenderSettings sb = w->settings();
                const size_t pb = pos();
                const auto a_set = [&] { return w->brush_sets().set(BrushUse::A); };
                const BrushSet b0 = a_set();
                key(QKeyCombination(Qt::Key_BracketLeft));
                // fix round 1 (review F8): a run of [ ] and wheel notches writes app.json once, 1 s after the last (not at each)
                why("bracket_smaller", std::abs(a_set().size - b0.size / kBrushSizeStep) < 1e-12 && !saved_sets());
                settle(1150);
                why("bracket_saved", saved_sets());
                key(QKeyCombination(Qt::Key_BracketRight));
                why("bracket_bigger", std::abs(a_set().size - b0.size) < 1e-12);
                key(QKeyCombination(Qt::ShiftModifier, Qt::Key_BracketLeft));
                why("feather_less", std::abs(a_set().feather - (b0.feather - kBrushFeatherStep)) < 1e-12 && std::abs(mp->brush_row(1)->value() - a_set().feather) < 1e-9);
                key(QKeyCombination(Qt::ShiftModifier, Qt::Key_BracketRight));
                const QPointF over = canvas_at(px_of(0.5, 0.5));
                for (const int delta : {120, -120}) {
                    QWheelEvent wheel(over, w->canvas()->mapToGlobal(over), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                    QCoreApplication::sendEvent(w->canvas(), &wheel);
                    settle(60);
                    if (delta > 0) why("wheel_bigger", std::abs(a_set().size - b0.size * kBrushSizeStep) < 1e-12 && std::abs(mp->brush_row(0)->value() - a_set().size) < 1e-9);
                }
                settle(1150);
                why("keys_no_step", pos() == pb && w->settings() == sb && std::abs(a_set().size - b0.size) < 1e-12 && a_set().feather == b0.feather && saved_sets());
            }
            // a brush row held: no step, no render, the overlay not hidden (R13 is for the mask's own sliders); the next stroke's size
            {
                if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: earlier gestures may have turned it on already
                wait_idle();
                const RenderSettings sb = w->settings();
                const size_t pb = pos(), r0 = releases();
                SliderRow* r = mp->brush_row(0);
                const QPointF at = r->point_at(0.6);
                QMouseEvent* press = mouse(r, QEvent::MouseButtonPress, at);
                QCoreApplication::sendEvent(r, press);
                delete press;
                settle(40);
                why("row_keeps_overlay", r->held() && !panel.dragging() && w->mask_overlay_visible());
                QMouseEvent* rel = mouse(r, QEvent::MouseButtonRelease, at);
                QCoreApplication::sendEvent(r, rel);
                delete rel;
                settle(100);
                wait_idle();
                why("row_no_step", pos() == pb && w->settings() == sb && releases() == r0 && std::abs(w->brush_sets().set(BrushUse::A).size - r->value()) < 1e-9 &&
                                       std::abs(r->value() - 0.04) > 1e-3 && saved_sets());
                if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
                w->set_brush_sets_loaded(sets);
            }
            // Alt mid-stroke is taken (no menu bar), and the stroke keeps the brush it was pressed with
            {
                const size_t pb = pos();
                const QPointF a = canvas_at(px_of(0.25, 0.3));
                send_mouse(QEvent::MouseButtonPress, a);
                send_mouse(QEvent::MouseMove, a + QPointF(40, 6));
                settle(60);
                QKeyEvent over(QEvent::ShortcutOverride, Qt::Key_Alt, Qt::AltModifier), down(QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier),
                    up(QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier);
                over.ignore();
                QCoreApplication::sendEvent(w.get(), &over);
                QCoreApplication::sendEvent(w.get(), &down);
                QCoreApplication::sendEvent(w.get(), &up);
                settle(60);
                why("alt_taken", over.isAccepted() && w->menuBar()->activeAction() == nullptr);
                send_mouse(QEvent::MouseButtonRelease, a + QPointF(40, 6));
                settle(120);
                why("alt_kept_brush", pos() == pb + 1 && last_control() == "mask_brush");
            }
            // Space held: a drag pans (the hand), no step, no stroke
            {
                const RenderSettings sb = w->settings();
                const size_t pb = pos();
                QKeyEvent down(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier), up(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
                QCoreApplication::sendEvent(w.get(), &down);
                settle(60);
                why("space_hand", w->space_held() && w->canvas()->cursor().shape() == Qt::OpenHandCursor);
                const QPointF a = canvas_at(px_of(0.5, 0.5));
                send_mouse(QEvent::MouseButtonPress, a);
                settle(30);
                why("space_grab", w->canvas()->cursor().shape() == Qt::ClosedHandCursor);
                for (int i = 1; i <= 6; ++i) send_mouse(QEvent::MouseMove, a + QPointF(12 * i, 5 * i));
                send_mouse(QEvent::MouseButtonRelease, a + QPointF(72, 30));
                QCoreApplication::sendEvent(w.get(), &up);
                settle(100);
                why("space_pans_only", !w->space_held() && pos() == pb && w->settings() == sb);
                // fix round 1 (review F2): the window let go with Space down (its let-go lands elsewhere): no longer held, the arrow back
                QCoreApplication::sendEvent(w.get(), &down);
                settle(30);
                QEvent deact(QEvent::WindowDeactivate);
                QCoreApplication::sendEvent(w.get(), &deact);
                settle(60);
                why("space_deactivate", !w->space_held() && w->canvas()->cursor().shape() != Qt::OpenHandCursor);
            }
            // the cursor: a circle, a dashed one and a "+" over the picture (none once the mouse leaves; the arrow over the surround, fix round 1
            // review F1); with a gradient's handles within kMaxSegments (F6)
            {
                QMouseEvent* e = hover(w->canvas(), canvas_at(px_of(0.5, 0.5)));
                QCoreApplication::sendEvent(w->canvas(), e);
                delete e;
                settle(60);
                why("cursor", seg_count() == kMaxCursorSegments && w->canvas()->cursor().shape() == Qt::BlankCursor);
                QMouseEvent* out = hover(w->canvas(), canvas_at(px_of(0, 0)) - QPointF(6, 6));   // the surround, inside the canvas's 12 px inset
                QCoreApplication::sendEvent(w->canvas(), out);
                delete out;
                settle(60);
                why("cursor_surround", seg_count() == 0 && w->canvas()->cursor().shape() == Qt::ArrowCursor);
                QEvent leave(QEvent::Leave);
                QCoreApplication::sendEvent(w->canvas(), &leave);
                settle(60);
                why("cursor_leaves", seg_count() == 0);
                key(QKeyCombination(Qt::Key_M));
                stroke(0.1, 0.1, 0.3, 0.2);   // a new linear mask, selected: its handles
                const size_t handles = seg_count();
                key(QKeyCombination(Qt::Key_K));
                QMouseEvent* e2 = hover(w->canvas(), canvas_at(px_of(0.6, 0.8)));
                QCoreApplication::sendEvent(w->canvas(), e2);
                delete e2;
                settle(60);
                why("cursor_with_handles", handles > 0 && seg_count() == handles + kMaxCursorSegments && seg_count() <= display::kMaxSegments);
            }
            // density 50 %, flow 50 %: one stroke of a new mask stays well under 0.5; ten over it build up to 0.5 and never pass it (its m read
            // back from each stroke's own render: the last read cleared first; fix round 1, review F5)
            {
                BrushSets d = sets;
                d.set(BrushUse::A).density = 50;
                d.set(BrushUse::A).flow = 50;
                d.set(BrushUse::A).feather = 0;   // hard: one stroke's middle goes F = 0.5 of the way to 0.5 (plan 29: a stroke covers by its largest dab)
                w->set_brush_sets_loaded(d);
                key(QKeyCombination(Qt::Key_K));
                const size_t masks0 = w->settings().masks.size();
                const auto fresh_max = [&](int n) {   // n strokes over the same line, the m of the last one's render
                    for (int i = 0; i < n; ++i) {
                        if (i == n - 1) {
                            wait_idle();
                            std::lock_guard lk(hash_mu);
                            view_max = -1;
                        }
                        stroke(0.2, 0.5, 0.8, 0.5);
                    }
                    wait_idle();
                    std::lock_guard lk(hash_mu);
                    return view_max;
                };
                const float m1 = fresh_max(1), mx = fresh_max(9);
                why("density_half", w->settings().masks.size() == masks0 + 1 && strokes_in(masks0, 0).size() == 10 && m1 > 0 && m1 < 0.4f &&
                                        mx > m1 && mx <= 0.5f + 1e-6f && mx >= 0.49f);
                line += " density_one=" + std::to_string(m1) + " density_max=" + std::to_string(mx);
                w->set_brush_sets_loaded(sets);
            }
            // undo to the start, one step at a time
            while (pos() > p_start) {
                const size_t b = pos();
                w->action(Act::Undo)->trigger();
                settle(40);
                if (pos() != b - 1) break;
            }
            why("undo_all", pos() == p_start && w->settings().masks.empty());
            w->renderer()->on_full_pixels = {};
            w->renderer()->on_mask_view = {};
            w->set_brush_sets_loaded(BrushSets{});
            leave_mode();
            set_masks({});
            check("brush", why.s.empty(), why.s);
        }
        // ---- overlay
        {
            Why why;
            const auto marks_overlay = [&](bool on) { return w->mask_marks_posted().has_value() && w->mask_marks_posted()->overlay == on; };   // the last View's mark
            set_masks(masks_of({2, 1}));
            key(kShiftW);
            mp->select_mask(1);
            if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: the gestures before turned it on
            wait_idle();
            why("pref_off_at_first", !w->mask_overlay_pref() && !w->mask_overlay_visible() && w->mask_view_wanted() < 0);
            // a row's hover
            const size_t jobs0 = size_t(w->mask_view_jobs());
            const QRectF row2 = mp->list()->row_rect(mp->list()->rows() - 1);   // the second mask's row
            const QPointF at(row2.center().x(), row2.center().y());
            QMouseEvent* e = hover(mp->list(), at);
            QCoreApplication::sendEvent(mp->list(), e);
            delete e;
            settle(100);
            why("hover_overlay_on", mp->hovered() == 2 && w->mask_overlay_visible() && w->mask_view_wanted() == 2 && marks_overlay(true));
            why("hover_job_has_id", w->mask_view_posted() == 2 && size_t(w->mask_view_jobs()) > jobs0);
            wait_idle();
            QEvent leave(QEvent::Leave);
            QCoreApplication::sendEvent(mp->list(), &leave);
            settle(100);
            why("leave_overlay_off", !w->mask_overlay_visible() && w->mask_view_wanted() < 0 && w->mask_view_posted() < 0 && marks_overlay(false));
            // O: the overlay of the selected mask, kept in app.json
            key(QKeyCombination(Qt::Key_O));
            why("o_on", w->mask_overlay_pref() && w->mask_overlay_visible() && w->mask_view_wanted() == 1 && w->mask_view_posted() == 1 && marks_overlay(true));
            why("o_switch", mp->overlay());
            why("o_in_config", load_app_config(app_json).mask_overlay);
            mp->select_mask(2);
            settle(100);
            why("select_reposts", w->mask_view_posted() == 2);
            key(QKeyCombination(Qt::Key_O));
            why("o_off", !w->mask_overlay_pref() && !w->mask_overlay_visible() && w->mask_view_posted() < 0 && !load_app_config(app_json).mask_overlay && marks_overlay(false));
            mp->overlay_switch()->click();   // the Show Overlay switch, as O
            settle(100);
            why("switch_on", w->mask_overlay_pref() && w->mask_view_wanted() == 2 && marks_overlay(true));
            mp->overlay_switch()->click();
            settle(100);
            why("switch_off", !w->mask_overlay_pref() && marks_overlay(false));
            // the 0.6 s after a drag
            w->mask_overlay_hold();
            settle(100);
            why("hold_on", w->mask_overlay_held() && w->mask_overlay_visible() && w->mask_view_posted() == 2);
            settle(900);
            why("hold_ends", !w->mask_overlay_held() && !w->mask_overlay_visible() && w->mask_view_posted() < 0);
            // the guide overlay's O rests in the mode, and is back after it
            why("o_free_of_guide_overlay", w->action(Act::OverlayNext)->shortcuts().isEmpty());
            leave_mode();
            why("o_back", !w->action(Act::OverlayNext)->shortcuts().isEmpty() && w->mask_view_posted() < 0);
            set_masks({});
            check("overlay", why.s.empty(), why.s);
        }
        // ---- nudge (task 9 parked): arrow-key nudges on a mask slider within 500 ms are one History step, one undo takes them all back; a nudge after the pause is a new step
        {
            Why why;
            set_masks(masks_of({1, 1}));
            key(kShiftW);
            mp->select_mask(2);
            settle(100);
            wait_idle();
            SliderRow* r = mp->slider("edit_contrast");
            why("row", r != nullptr);
            if (r) {
                const auto press_up = [&] {
                    QKeyEvent e(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
                    QCoreApplication::sendEvent(r, &e);
                    settle(60);
                };
                const RenderSettings before = w->settings();
                const size_t p0 = pos();
                const double v0 = r->value();
                press_up();
                const double d = r->value() - v0;
                press_up();
                press_up();
                why("moved", d != 0 && std::abs(r->value() - (v0 + 3 * d)) < 1e-9 && w->settings().masks[1].edit.contrast == r->value());
                why("one_step", pos() == p0 + 1 && std::string(w->history().step(p0).control) == "mask_edit_contrast#2");
                w->action(Act::Undo)->trigger();
                settle(100);
                why("one_undo_takes_all", pos() == p0 && w->settings() == before && r->value() == v0);
                w->action(Act::Redo)->trigger();
                settle(100);
                settle(600);   // past kNudgeMerge
                press_up();
                why("pause_new_step", pos() == p0 + 2 && std::string(w->history().step(p0 + 1).control) == "mask_edit_contrast#2");
                w->action(Act::Undo)->trigger();
                settle(60);
                w->action(Act::Undo)->trigger();
                settle(60);
            }
            leave_mode();
            set_masks({});
            check("nudge", why.s.empty(), why.s);
        }
        // ---- shift (task 10 parked): Shift in a gradient drag - a new linear gradient's axis and a dragged end of one at 15 degree steps on the screen, a new radial a circle;
        // the same drags without Shift are not
        {
            Why why;
            set_masks({});
            wait_idle();
            const QSize f = w->shown_size();
            const auto px_of = [&](double fx, double fy) { return Vec2{fx * f.width(), fy * f.height()}; };
            const auto map = [&] { return mask_map(w->settings(), w->photo_size().width(), w->photo_size().height(), f.width(), f.height()); };
            const auto angle = [&](const MaskPart& p) {   // the axis a -> b on the screen, degrees
                const Vec2 a = s_to_screen(map(), p.a), b = s_to_screen(map(), p.b);
                return std::atan2(b[1] - a[1], b[0] - a[0]) * 180 / std::numbers::pi;
            };
            const auto on_grid = [](double deg) {
                const double r = std::fmod(std::abs(deg), 15.0);
                return std::min(r, 15.0 - r) < 0.1;
            };
            const auto part_at = [&](size_t mask) { return w->settings().masks.at(mask).parts.at(0); };
            // a new linear: 9.5 degrees off the x axis on the screen
            key(QKeyCombination(Qt::Key_M));
            const double rise = std::tan(10 * std::numbers::pi / 180) * 0.4 * f.width() / f.height();   // the drag's y step (a fraction of the height) for 10 degrees
            drag_picture(px_of(0.3, 0.3), px_of(0.7, 0.3 + rise), false);
            const double free_angle = w->settings().masks.size() == 1 ? angle(part_at(0)) : 0;
            why("linear_free", w->settings().masks.size() == 1 && std::abs(free_angle - 10) < 1.5 && !on_grid(free_angle));
            key(QKeyCombination(Qt::Key_M));
            w->set_shift_for_test(true);
            drag_picture(px_of(0.3, 0.6), px_of(0.7, 0.6 + rise), false);
            w->set_shift_for_test(std::nullopt);
            const double snapped = w->settings().masks.size() == 2 ? angle(part_at(1)) : 0;
            why("linear_snaps", w->settings().masks.size() == 2 && on_grid(snapped) && std::abs(snapped - free_angle) > 2);
            // the 0 % end of that gradient dragged: free, then with Shift
            mp->select_mask(2);
            mp->select_part(2, part_at(1).id);
            settle(100);
            const auto drag_end = [&](bool shift, Vec2 by) {
                const MaskPart p = part_at(1);
                const Vec2 e = s_to_screen(map(), p.b);
                w->set_shift_for_test(shift);
                drag_picture(e, {e[0] + by[0], e[1] + by[1]}, false);
                w->set_shift_for_test(std::nullopt);
                return part_at(1);
            };
            const MaskPart a0 = part_at(1);
            const MaskPart free_end = drag_end(false, {0.05 * f.width(), 0.037 * f.width() * 0.4});
            why("end_free", free_end.a == a0.a && free_end.b != a0.b && !on_grid(angle(free_end)));
            const MaskPart shift_end = drag_end(true, {0.02 * f.width(), 0.011 * f.width()});
            why("end_snaps", shift_end.a == a0.a && shift_end.b != free_end.b && on_grid(angle(shift_end)));
            // a new radial: free it is an ellipse, with Shift a circle (rx == ry)
            key(QKeyCombination(Qt::ShiftModifier, Qt::Key_M));
            drag_picture(px_of(0.5, 0.2), px_of(0.7, 0.32), false);
            const MaskPart ell = w->settings().masks.size() == 3 ? part_at(2) : MaskPart{};
            why("radial_free", w->settings().masks.size() == 3 && ell.kind == PartKind::radial && std::abs(ell.rx - ell.ry) > 0.01);
            key(QKeyCombination(Qt::ShiftModifier, Qt::Key_M));
            w->set_shift_for_test(true);
            drag_picture(px_of(0.5, 0.7), px_of(0.7, 0.82), false);
            w->set_shift_for_test(std::nullopt);
            const MaskPart circle = w->settings().masks.size() == 4 ? part_at(3) : MaskPart{};
            why("radial_circle", w->settings().masks.size() == 4 && circle.kind == PartKind::radial && circle.rx > 0.05 && std::abs(circle.rx - circle.ry) < 1e-9);
            leave_mode();
            set_masks({});
            check("shift", why.s.empty(), why.s);
        }
        // ---- crop_after (task 13, Review Focus 1): a radial gradient drawn, then the crop, the angle, a turn with a mirror and the Transform changed: the centroid of the viewed
        // m, taken back to S through mask_frame, stays at the gradient's centre (the mask sticks to the picture), while its place on the screen moves
        {
            Why why;
            std::mutex view_mu;
            std::vector<float> view_m;
            w->renderer()->on_mask_view = [&](std::span<const float> m) {
                std::lock_guard lk(view_mu);
                view_m.assign(m.begin(), m.end());
            };
            Mask m;
            m.id = 1;
            m.edit.contrast = 40;
            MaskPart rad = part_of(100, PartKind::radial, Join::add);
            rad.centre = {0.42, 0.5};
            rad.rx = rad.ry = 0.08;
            m.parts.push_back(rad);
            set_masks({m});
            key(kShiftW);
            mp->select_mask(1);
            if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            wait_idle();
            double worst = 0;
            // the centroid of m: in S (every 8th pixel's mask_frame point, weighted by m) and on the screen (normalised)
            const auto centroid = [&](Vec2& at_s, Vec2& at_screen) {
                wait_idle();
                const QSize sh = w->shown_size(), up = w->photo_size();
                std::lock_guard lk(view_mu);
                if (sh.isEmpty() || view_m.size() != size_t(sh.width()) * size_t(sh.height())) return false;
                const Mat3 frame = mask_frame(w->settings(), up.width(), up.height(), false);
                double sum = 0, sx = 0, sy = 0, ux = 0, uy = 0;
                for (int y = 0; y < sh.height(); y += 8)
                    for (int x = 0; x < sh.width(); x += 8) {
                        const float v = view_m[size_t(y) * size_t(sh.width()) + size_t(x)];
                        if (!(v > 0.02f)) continue;
                        const Vec2 s = mask_frame_point(frame, {(x + 0.5) / sh.width(), (y + 0.5) / sh.height()});
                        if (!(s[0] == s[0] && s[1] == s[1])) continue;
                        sum += v, sx += v * s[0], sy += v * s[1], ux += v * (x + 0.5) / sh.width(), uy += v * (y + 0.5) / sh.height();
                    }
                if (sum <= 0) return false;
                at_s = {sx / sum, sy / sum};
                at_screen = {ux / sum, uy / sum};
                return true;
            };
            const auto near_centre = [&](Vec2 s) {
                const double dev = std::max(std::abs(s[0] - rad.centre[0]), std::abs(s[1] - rad.centre[1]));
                worst = std::max(worst, dev);
                return dev < 0.01;
            };
            Vec2 s0{}, u0{};
            why("base", centroid(s0, u0) && near_centre(s0));
            const size_t p0 = pos();
            const auto change_to = [&](const RenderSettings& st, const char* control) {
                panel.set_settings(st);
                w->settings_changed(st, Change{control, false, false});
                settle(100);
            };
            const auto moved = [&](Vec2 u, double least = 0.02) { return std::abs(u[0] - u0[0]) + std::abs(u[1] - u0[1]) > least; };
            Vec2 s{}, u{};
            RenderSettings g = w->settings();
            g.geometry.cx = 0.45, g.geometry.cy = 0.55, g.geometry.w = 0.7, g.geometry.h = 0.8;
            change_to(g, "crop");
            why("crop", centroid(s, u) && near_centre(s) && moved(u));
            g.geometry.angle = 8;
            change_to(g, "crop_angle");
            why("angle", centroid(s, u) && near_centre(s) && moved(u));
            g.geometry.mirror = true, g.geometry.cx = 0.55;
            change_to(g, "crop");
            why("mirror", centroid(s, u) && near_centre(s) && moved(u));
            g.geometry = Geometry{};
            g.geometry.turn = 1;
            change_to(g, "orient");
            why("turn", centroid(s, u) && near_centre(s) && moved(u));
            g.geometry = Geometry{};
            g.transform.rotate = 6, g.transform.vertical = 40;
            change_to(g, "transform_vertical");
            why("transform", centroid(s, u) && near_centre(s) && moved(u, 0.005));
            char text[48];
            std::snprintf(text, sizeof text, " crop_after_dev=%.4f", worst);
            line += text;
            // undone to the start: the same place
            while (pos() > p0) {
                const size_t before = pos();
                w->action(Act::Undo)->trigger();
                settle(60);
                if (pos() != before - 1) break;
            }
            why("undone", pos() == p0 && centroid(s, u) && std::abs(u[0] - u0[0]) + std::abs(u[1] - u0[1]) < 1e-6);
            w->renderer()->on_mask_view = {};
            if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            leave_mode();
            set_masks({});
            check("crop_after", why.s.empty(), why.s);
        }
        // ---- lens_toggle (task 13, Review Focus 5): masks drawn, then the lens profile switched and a Manual distortion given (R14: the masks are not moved), undone to
        // the start and done again: the settings are == and the pictures the same bytes at every position
        {
            Why why;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            std::mutex view_mu;
            std::vector<float> view_m;
            w->renderer()->on_mask_view = [&](std::span<const float> m) {
                std::lock_guard lk(view_mu);
                view_m.assign(m.begin(), m.end());
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            set_masks({});
            const uint64_t plain = picture();
            const size_t p0 = pos();
            Mask m;
            m.id = 1;
            m.edit.contrast = 40;
            MaskPart rad = part_of(100, PartKind::radial, Join::add);
            rad.centre = {0.42, 0.5};
            rad.rx = rad.ry = 0.08;
            m.parts.push_back(rad);
            set_masks({m});
            key(kShiftW);
            mp->select_mask(1);
            if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            const uint64_t masked = picture();
            why("masked_differs", plain != 0 && masked != plain);
            const auto m_digest = [&] {   // the viewed m, its FNV-1a: the same numbers in the same pixels
                wait_idle();
                std::lock_guard lk(view_mu);
                return fnv(view_m);
            };
            const uint64_t m0 = m_digest();
            why("m_viewed", m0 != fnv(std::span<const float>{}));
            const RenderSettings s_masked = w->settings();
            const auto change_to = [&](const RenderSettings& st, const char* control) {
                panel.set_settings(st);
                w->settings_changed(st, Change{control, false, false});
                settle(100);
            };
            RenderSettings g = w->settings();
            g.lens.profile = !g.lens.profile;
            change_to(g, "lens_profile");
            const uint64_t after_profile = picture();
            const RenderSettings s_profile = w->settings();
            why("profile_m_same", m_digest() == m0);
            g.lens.manual_distortion = 40;
            change_to(g, "lens_manual_distortion");
            const uint64_t after_manual = picture();
            const RenderSettings s_manual = w->settings();
            why("manual_changes_picture", after_manual != after_profile && after_manual != masked);
            why("manual_m_same", m_digest() == m0);
            why("steps", pos() == p0 + 3);
            w->action(Act::Undo)->trigger();
            why("undo_manual", w->settings() == s_profile && picture() == after_profile);
            w->action(Act::Undo)->trigger();
            why("undo_profile", w->settings() == s_masked && picture() == masked && m_digest() == m0);
            w->action(Act::Undo)->trigger();
            why("undo_masks", pos() == p0 && picture() == plain && w->settings().masks.empty());
            for (int i = 0; i < 3; ++i) w->action(Act::Redo)->trigger();
            why("redo_all", pos() == p0 + 3 && w->settings() == s_manual && picture() == after_manual && m_digest() == m0);
            w->renderer()->on_full_pixels = {};
            w->renderer()->on_mask_view = {};
            if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
            leave_mode();
            set_masks({});
            check("lens_toggle", why.s.empty(), why.s);
        }
        // ---- export_same (task 13, Review Focus 2): the exported file shows the masks where the Release picture does; the pattern of |masked - plain| in 64 x 64 blocks of
        // the Release float picture and of the exported JPEG agree (Pearson r)
        {
            Why why;
            const QSize up = w->photo_size();
            constexpr int kBlocks = 48;
            const auto grid = [&](auto pixel) {   // the mean of pixel(x, y) in kBlocks x kBlocks blocks
                std::vector<double> sum(size_t(kBlocks) * kBlocks), cnt(size_t(kBlocks) * kBlocks);
                for (int y = 0; y < up.height(); y += 4)
                    for (int x = 0; x < up.width(); x += 4) {
                        const size_t b = size_t(y * kBlocks / up.height()) * kBlocks + size_t(x * kBlocks / up.width());
                        sum[b] += pixel(x, y);
                        cnt[b] += 1;
                    }
                for (size_t i = 0; i < sum.size(); ++i) sum[i] = cnt[i] > 0 ? sum[i] / cnt[i] : 0;
                return sum;
            };
            std::mutex px_mu;
            std::vector<double> release_grid;
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                if (px.size() != size_t(up.width()) * size_t(up.height()) * 3) return;
                std::vector<double> g = grid([&](int x, int y) {
                    const float* p = &px[(size_t(y) * size_t(up.width()) + size_t(x)) * 3];
                    return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
                });
                std::lock_guard lk(px_mu);
                release_grid = std::move(g);
            };
            const auto release_now = [&] {
                wait_idle();
                std::lock_guard lk(px_mu);
                return release_grid;
            };
            const fs::path f_plain = parent / (stem + L"_export_same_plain.jpg"), f_masked = parent / (stem + L"_export_same_masked.jpg");
            const auto file_grid = [&](const fs::path& f) {
                raw::ComApartment com;
                const raw::Preview jpg = raw::read_jpeg(f);
                if (jpg.width != up.width() || jpg.height != up.height()) return std::vector<double>{};
                return grid([&](int x, int y) {
                    const uint8_t* p = &jpg.bgra[(size_t(y) * size_t(jpg.width) + size_t(x)) * 4];   // B G R A
                    return (0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]) / 255.0;
                });
            };
            const auto export_of = [&](const RenderSettings& st, const fs::path& f) {
                std::error_code ec;
                fs::remove(f, ec);
                std::optional<ExportDone> done;
                w->on_export = [&](const ExportDone& d) { done = d; };
                w->export_to(f, false, 95, st);
                pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(120));
                w->on_export = {};
                return done && done->error.empty() && fs::is_regular_file(f);
            };
            const auto pearson = [](const std::vector<double>& a, const std::vector<double>& b) {
                if (a.size() != b.size() || a.empty()) return -2.0;
                double ma = 0, mb = 0;
                for (size_t i = 0; i < a.size(); ++i) ma += a[i], mb += b[i];
                ma /= double(a.size()), mb /= double(a.size());
                double sab = 0, saa = 0, sbb = 0;
                for (size_t i = 0; i < a.size(); ++i) sab += (a[i] - ma) * (b[i] - mb), saa += (a[i] - ma) * (a[i] - ma), sbb += (b[i] - mb) * (b[i] - mb);
                return saa > 0 && sbb > 0 ? sab / std::sqrt(saa * sbb) : -2.0;
            };
            set_masks({});
            const std::vector<double> rel_plain = release_now();
            const RenderSettings plain_s = w->settings();
            std::vector<Mask> M = masks_of({1, 2});
            M[0].edit.contrast = 40;
            M[1].edit.brightness = -20;
            set_masks(M);
            const std::vector<double> rel_masked = release_now();
            const RenderSettings masked_s = w->settings();
            const bool e1 = export_of(plain_s, f_plain), e2 = export_of(masked_s, f_masked);
            why("exports_written", e1 && e2);
            const std::vector<double> fp = e1 ? file_grid(f_plain) : std::vector<double>{}, fm = e2 ? file_grid(f_masked) : std::vector<double>{};
            why("sizes", !rel_plain.empty() && rel_plain.size() == rel_masked.size() && fp.size() == rel_plain.size() && fm.size() == rel_plain.size());
            std::vector<double> dr(rel_plain.size()), de(fp.size());
            for (size_t i = 0; i < dr.size() && i < rel_masked.size(); ++i) dr[i] = std::abs(rel_masked[i] - rel_plain[i]);
            for (size_t i = 0; i < de.size() && i < fm.size(); ++i) de[i] = std::abs(fm[i] - fp[i]);
            const double r = pearson(dr, de);
            char text[48];
            std::snprintf(text, sizeof text, " export_r=%.4f", r);
            line += text;
            why("pattern_same", r > 0.97);
            std::error_code ec;
            fs::remove(f_plain, ec);
            fs::remove(f_masked, ec);
            w->renderer()->on_full_pixels = {};
            set_masks({});
            check("export_same", why.s.empty(), why.s);
        }
        // ---- undo_all (task 13, "always": every R8 step made once, then undone to the start and done again: at every position the settings are == and the picture the same bytes
        {
            Why why;
            std::mutex hash_mu;
            std::vector<uint64_t> hashes;
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
            const auto picture = [&] {
                wait_idle();
                std::lock_guard lk(hash_mu);
                return hashes.empty() ? uint64_t(0) : hashes.back();
            };
            set_masks({});
            struct Mark {
                RenderSettings settings;
                uint64_t picture = 0;
            };
            std::vector<Mark> trail{{w->settings(), picture()}};
            const size_t p0 = pos();
            const QSize f = w->shown_size();
            const auto px_of = [&](double fx, double fy) { return Vec2{fx * f.width(), fy * f.height()}; };
            const auto map = [&] { return mask_map(w->settings(), w->photo_size().width(), w->photo_size().height(), f.width(), f.height()); };
            const double pp = 1 / ((canvas_at({1, 0}).x() - canvas_at({0, 0}).x()) * w->canvas()->devicePixelRatioF());   // picture px per device px
            const auto step = [&](const char* what, const char* control, const std::function<void()>& act) {
                const size_t before = pos();
                act();
                settle(100);
                wait_idle();
                const std::string c = pos() > before ? std::string(w->history().step(pos() - 1).control) : std::string();
                why(what, pos() == before + 1 && c.rfind(control, 0) == 0);
                trail.push_back({w->settings(), picture()});
            };
            const auto contrast = [&](size_t mask, double v, const char* id) {
                RenderSettings s = w->settings();
                s.masks.at(mask).edit.contrast = v;
                panel.set_settings(s);
                w->settings_changed(s, Change{id, false, false});
            };
            key(kShiftW);
            step("linear", "mask_linear", [&] {
                key(QKeyCombination(Qt::Key_M));
                drag_picture(px_of(0.3, 0.3), px_of(0.7, 0.6), false);
            });
            step("contrast_1", "mask_edit_contrast#1", [&] { contrast(0, 30, "mask_edit_contrast#1"); });
            step("radial", "mask_radial", [&] {
                key(kShiftM);
                drag_picture(px_of(0.5, 0.5), px_of(0.7, 0.62), false);
            });
            step("move", "mask_move", [&] {   // the centre pin of the new radial part
                const MaskPart r = w->settings().masks.at(1).parts.at(0);
                const Vec2 c = s_to_screen(map(), r.centre);
                drag_picture(c, {c[0] + 40 * pp, c[1] + 30 * pp}, false);
            });
            step("brush", "mask_brush", [&] {
                key(QKeyCombination(Qt::Key_K));
                drag_picture(px_of(0.3, 0.4), px_of(0.6, 0.45), false);
            });
            step("contrast_3", "mask_edit_contrast#3", [&] { contrast(2, 40, "mask_edit_contrast#3"); });
            step("erase", "mask_erase", [&] {
                mp->select_part(w->settings().masks.at(2).id, w->settings().masks.at(2).parts.at(0).id);
                w->set_alt_for_test(true);
                drag_picture(px_of(0.35, 0.42), px_of(0.5, 0.44), false);
                w->set_alt_for_test(std::nullopt);
            });
            step("invert", "mask_invert", [&] { mp->invert_part(w->settings().masks.at(0).id, w->settings().masks.at(0).parts.at(0).id); });
            step("rename", "mask_rename", [&] { mp->rename_mask(w->settings().masks.at(0).id, L"Sky"); });
            step("show", "mask_show", [&] { mp->toggle_show(w->settings().masks.at(1).id); });
            step("duplicate", "mask_duplicate", [&] { mp->duplicate_mask(w->settings().masks.at(0).id); });
            step("reset", "mask_reset#1", [&] {
                mp->select_mask(w->settings().masks.at(0).id);
                mp->reset_button()->click();
            });
            step("part_added", "mask_linear", [&] {   // the Subtract tool on the selected mask: a second part
                mp->prepare({MaskTool::Linear, false, Join::subtract});
                drag_picture(px_of(0.1, 0.9), px_of(0.2, 0.7), false);
            });
            step("part_delete", "mask_part_delete", [&] { mp->delete_part(w->settings().masks.at(0).id, w->settings().masks.at(0).parts.at(1).id); });
            step("delete", "mask_delete", [&] { mp->delete_mask(w->settings().masks.at(1).id); });
            why("steps_made", trail.size() == 16 && pos() == p0 + 15);
            // the pictures are not all different (a gradient without an edit, a show, a rename keep the bytes), but the first Contrast changes them
            why("pictures_vary", trail[2].picture != trail[1].picture && trail[2].picture != trail[0].picture);
            for (size_t k = trail.size() - 1; k > 0; --k) {   // undone one at a time, to the start
                w->action(Act::Undo)->trigger();
                settle(60);
                why("undo_settings", pos() == p0 + k - 1 && w->settings() == trail[k - 1].settings);
                why("undo_bytes", picture() == trail[k - 1].picture);
            }
            for (size_t k = 1; k < trail.size(); ++k) {   // and done again to the end
                w->action(Act::Redo)->trigger();
                settle(60);
                why("redo_settings", pos() == p0 + k && w->settings() == trail[k].settings);
                why("redo_bytes", picture() == trail[k].picture);
            }
            w->renderer()->on_full_pixels = {};
            leave_mode();
            set_masks({});
            check("undo_all", why.s.empty(), why.s);
        }
        // ---- integrate (task 12, P24-R9, R10): copy and paste with the Masks group on, to two photos as one library step, Reset, the split's before side, the
        // Standard Preview's tag and its saved picture
        {
            Why why;
            const fs::path pb = cc0 / "Olympus_E-M1MarkIII_16bit_43.ORF", pc = cc0 / "Apple_iPhone_12_Pro_8bit_43.DNG";
            why("samples", fs::is_regular_file(pb) && fs::is_regular_file(pc));
            leave_mode();
            set_masks({});
            w->import_files({pb, pc});
            loaded();
            wait_idle();
            const auto index_of = [&](const fs::path& p) -> size_t {
                const std::vector<PhotoRef>& v = w->source().photos;
                for (size_t i = 0; i < v.size(); ++i)
                    if (v[i].path == normal_path(p)) return i;
                return size_t(-1);
            };
            const size_t ia = index_of(photo), ib = index_of(pb), ic = index_of(pc);
            why("three_photos", w->source().photos.size() == 3 && ia < 3 && ib < 3 && ic < 3);
            if (w->source().photos.size() == 3 && ia < 3 && ib < 3 && ic < 3) {
                const PhotoRef PA = w->source().photos[ia], PB = w->source().photos[ib], PC = w->source().photos[ic];
                const auto open_at = [&](size_t i) {
                    click_cell_of(w->filmstrip(), i);
                    loaded();
                    wait_idle();
                };
                const auto settings_of = [&](const PhotoRef& p) {
                    w->edits()->flush();
                    const std::optional<PhotoRecord> r = w->edits()->load(p);
                    if (r) return current_settings(*r);
                    RenderSettings s = app_default_settings();
                    s.auto_exposure = true;  // a record the library starts is automatic (P25c-R9)
                    s.grain_seed = grain_seed_of(p);
                    s.marks.leak.seed = leak_seed_of(p);
                    return s;
                };
                const auto is_edited_now = [&](const PhotoRef& p) {
                    w->edits()->flush();
                    const std::optional<PhotoRecord> r = w->edits()->load(p);
                    return r && is_edited(*r);
                };
                std::mutex hash_mu;
                std::vector<uint64_t> hashes;
                w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                    if (k != JobKind::Release && k != JobKind::Load) return;
                    const uint64_t h = fnv(px);
                    std::lock_guard lk(hash_mu);
                    hashes.push_back(h);
                };
                const auto picture = [&] {
                    wait_idle();
                    std::lock_guard lk(hash_mu);
                    return hashes.empty() ? uint64_t(0) : hashes.back();
                };
                const auto contrast_masks = [&](double c) {   // two masks that change the picture (a linear and a radial part)
                    std::vector<Mask> m = masks_of({1, 2});
                    m[0].edit.contrast = c;
                    m[1].edit.brightness = -c / 2;
                    return m;
                };
                const std::vector<Mask> M = contrast_masks(40);
                const CopyMask masks_bit = CopyMask(1) << unsigned(CopyGroup::Masks);
                const auto last_group = [&]() -> const LibraryGroup* { return w->journal()->to_undo(); };

                // A gets the masks; its picture changes
                open_at(ia);
                const uint64_t a_plain = picture();
                set_masks(M);
                const uint64_t a_masked = picture();
                why("a_masked_differs", a_plain != 0 && a_masked != a_plain && w->settings().masks == M);
                open_at(ib);
                const uint64_t b_plain = picture();
                const RenderSettings b_before = settings_of(PB);
                open_at(ia);

                // Ctrl+C: the window first; the Masks box is off at first, then it is the one box checked
                bool dialog = false, off_at_first = false, box_found = false;
                w->show_copy_dialog = [&](CopyDialog& d) {
                    dialog = true;
                    off_at_first = !(d.mask() & masks_bit);
                    if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
                    for (QCheckBox* c : d.findChildren<QCheckBox*>())
                        if (c->text() == qtr(copy_group_title(CopyGroup::Masks)).replace(QLatin1Char('&'), QStringLiteral("&&"))) {
                            box_found = true;
                            c->setChecked(true);
                        }
                    return d.mask() == masks_bit;
                };
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_C));
                w->show_copy_dialog = {};
                why("copy_window", dialog && off_at_first && box_found);
                why("copied", w->copied() && w->copied()->photo.path == PA.path && w->copied()->mask == masks_bit && w->copied()->settings.masks == M);

                // Ctrl+V on B and C (the Library's selection): one library step, only the masks moved, the open photo B shows them
                open_at(ib);
                click_cell_of(w->filmstrip(), ic, Qt::ControlModifier);
                settle(100);
                const size_t journal0 = w->journal()->size();
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_V));
                settle(300);
                wait_idle();
                RenderSettings want_b = b_before;
                want_b.masks = M;
                why("pasted", settings_of(PB) == want_b && settings_of(PC).masks == M);
                const LibraryGroup* g = last_group();
                why("one_library_step", g && g->kind == "paste" && g->count == 2 && w->journal()->size() == journal0 + 1);
                const uint64_t b_masked = picture();
                why("open_photo_shows", w->settings().masks == M && b_plain != 0 && b_masked != b_plain);
                why("edited_mark", is_edited_now(PB) && is_edited_now(PC));
                // one undo: both photos back to before, the open one to the byte; one redo: the same picture as the paste's
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
                settle(300);
                why("paste_undo", settings_of(PB).masks.empty() && settings_of(PC).masks.empty() && w->settings().masks.empty() && picture() == b_plain);
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
                settle(300);
                why("paste_redo", settings_of(PB).masks == M && settings_of(PC).masks == M && picture() == b_masked);

                // Reset Settings clears the masks of both as one step; its undo brings them back
                const size_t journal1 = w->journal()->size();
                w->action(Act::ResetSettings)->trigger();
                settle(300);
                wait_idle();
                g = last_group();
                why("reset_clears", settings_of(PB).masks.empty() && settings_of(PC).masks.empty() && w->settings().masks.empty() && picture() == b_plain);
                why("reset_one_step", g && g->kind == "reset" && g->count == 2 && w->journal()->size() == journal1 + 1);
                why("reset_not_edited", !is_edited_now(PB) && !is_edited_now(PC));
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
                settle(300);
                why("reset_undo", settings_of(PB).masks == M && settings_of(PC).masks == M && picture() == b_masked && is_edited_now(PB));

                // the group off (the silent Ctrl+Shift+C, the look): the target keeps its own masks
                open_at(ia);
                set_masks(contrast_masks(-30));
                w->set_copy_mask(look_mask());
                key(QKeyCombination(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_C));
                open_at(ib);
                key(QKeyCombination(Qt::ControlModifier, Qt::Key_V));
                settle(300);
                wait_idle();
                why("group_off_keeps", settings_of(PB).masks == M && w->settings().masks == M);

                // the split's before side is the photo as it began: no masks. A's masks are made by steps, so the start has none; the left of the split is
                // the same picture with and without them
                open_at(ia);
                why("start_has_no_masks", w->history().start().masks.empty() && !w->settings().masks.empty());
                const auto left_of = [&](const NavImage& n) {   // the left tenth of the canvas to its 40 %, every row
                    std::vector<uint32_t> out;
                    for (int y = 0; y < n.height; ++y)
                        for (int x = n.width / 10; x < n.width * 4 / 10; ++x) out.push_back(n.bgra[size_t(y) * size_t(n.width) + size_t(x)]);
                    return out;
                };
                const auto right_of = [&](const NavImage& n) {
                    std::vector<uint32_t> out;
                    for (int y = 0; y < n.height; ++y)
                        for (int x = n.width * 6 / 10; x < n.width * 9 / 10; ++x) out.push_back(n.bgra[size_t(y) * size_t(n.width) + size_t(x)]);
                    return out;
                };
                const auto capture = [&]() {
                    wait_idle();
                    std::optional<NavImage> frame;
                    w->capture_canvas([&](const NavImage& n) { frame = n; });
                    pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
                    return frame ? *frame : NavImage{};
                };
                ViewMarks vm = w->view_marks();
                vm.split = true;
                w->set_view_marks(vm);
                const NavImage with_masks = capture();
                set_masks({});
                const NavImage without_masks = capture();
                vm.split = false;
                w->set_view_marks(vm);
                why("split_captured", with_masks.width > 0 && with_masks.width == without_masks.width && with_masks.height == without_masks.height &&
                                          with_masks.bgra.size() == without_masks.bgra.size());
                if (with_masks.width > 0 && with_masks.width == without_masks.width && with_masks.height == without_masks.height) {
                    why("split_left_same", left_of(with_masks) == left_of(without_masks));
                    why("split_right_differs", right_of(with_masks) != right_of(without_masks));
                }
                // `\` shows the film off: the masks are an edit like the Basic sliders, so they stay on it (told in the line, no verdict)
                set_masks(M);
                w->before_film(true);
                settle(500);
                const NavImage peek_masked = capture();
                w->before_film(false);
                settle(300);
                set_masks({});
                w->before_film(true);
                settle(500);
                const NavImage peek_plain = capture();
                w->before_film(false);
                settle(300);
                line += std::string(" peek_masks=") + (peek_masked.bgra == peek_plain.bgra ? "none" : "kept");

                // the Standard Preview: the tag follows the masks; the saved picture has no overlay
                const auto tag_now = [&] { return film_key_hex(standard_tag(photo_id(PA), w->settings(), w->output_gamut(), engine_stamp())); };
                StandardStore* store = w->standard_store();
                why("store", store != nullptr);
                const std::string t_plain = tag_now();
                set_masks(M);
                const std::string t_masks = tag_now();
                set_masks(contrast_masks(10));
                const std::string t_other = tag_now();
                set_masks({});
                why("tag_follows_masks", t_plain != t_masks && t_masks != t_other && t_plain != t_other && tag_now() == t_plain);
                if (store) {
                    struct Name {
                        std::string tag;
                        int iw = 0, ih = 0, pw = 0, ph = 0;
                    };
                    const auto name_of = [&](const fs::path& f) {
                        Name n;
                        const std::string s = f.filename().string();
                        char tag[40] = {};
                        if (s.size() > 34 && std::sscanf(s.c_str() + 17, "%16[0-9a-f]_%dx%d_%dx%d.otp", tag, &n.iw, &n.ih, &n.pw, &n.ph) == 5) n.tag = tag;
                        return n;
                    };
                    const auto wait_file = [&]() -> fs::path {   // the photo's file with the tag of what is on screen now
                        const std::string want = tag_now();
                        fs::path got;
                        pump_until(
                            [&] {
                                const fs::path f = store->find(photo_id(PA));
                                if (f.empty() || name_of(f).tag != want) return false;
                                got = f;
                                return true;
                            },
                            Clock::now() + std::chrono::seconds(40));
                        return got;
                    };
                    const auto picture_of = [&](const fs::path& f) -> std::optional<StandardPicture> {
                        const Name n = name_of(f);
                        return f.empty() ? std::nullopt : store->read(photo_id(PA), standard_tag(photo_id(PA), w->settings(), w->output_gamut(), engine_stamp()), n.pw, n.ph);
                    };
                    // the masks set with the overlay on (it shows while the step's picture is made), the settled picture saved
                    key(kShiftW);
                    if (!w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));   // plan 25a: earlier gestures may have turned it on already
                    set_masks(M);
                    const bool overlay_shown = w->mask_overlay_visible() || w->mask_overlay_pref();
                    const fs::path f_on = wait_file();
                    const std::optional<StandardPicture> s_on = picture_of(f_on);
                    // gone, and saved again with the overlay off (the mode left)
                    std::error_code ec;
                    if (!f_on.empty()) fs::remove(f_on, ec);
                    if (w->mask_overlay_pref()) key(QKeyCombination(Qt::Key_O));
                    leave_mode();
                    const fs::path f_off = wait_file();
                    const std::optional<StandardPicture> s_off = picture_of(f_off);
                    why("standard_saved", overlay_shown && s_on && s_off && s_on->width > 0 && !s_on->bgra.empty());
                    why("standard_no_overlay", s_on && s_off && s_on->width == s_off->width && s_on->height == s_off->height && s_on->bgra == s_off->bgra);
                    set_masks({});
                }
                {   // moire_paste (plan 25b task 4, P25b-R13): Ctrl+C, Ctrl+V with Masks on carries Moire to another photo; Reset clears it, its undo brings it back
                    Why wp;
                    leave_mode();
                    std::vector<Mask> MQ = masks_of({1});
                    MQ[0].moire = 40;
                    open_at(ia);
                    set_masks(MQ);
                    w->show_copy_dialog = [&](CopyDialog& d) {
                        if (QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"))) none->click();
                        for (QCheckBox* c : d.findChildren<QCheckBox*>())
                            if (c->text() == qtr(copy_group_title(CopyGroup::Masks)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
                        return d.mask() == masks_bit;
                    };
                    key(QKeyCombination(Qt::ControlModifier, Qt::Key_C));
                    w->show_copy_dialog = {};
                    wp("copied", w->copied() && w->copied()->settings.masks == MQ && w->copied()->settings.masks[0].moire == 40);
                    open_at(ib);
                    const uint64_t b_before = picture();
                    key(QKeyCombination(Qt::ControlModifier, Qt::Key_V));
                    settle(300);
                    wait_idle();
                    const uint64_t b_pasted = picture();
                    wp("pasted", settings_of(PB).masks == MQ && settings_of(PB).masks[0].moire == 40 && w->settings().masks == MQ && b_pasted != b_before);
                    w->action(Act::ResetSettings)->trigger();
                    settle(300);
                    wait_idle();
                    wp("reset_clears", settings_of(PB).masks.empty() && w->settings().masks.empty());
                    key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
                    settle(300);
                    wait_idle();
                    wp("reset_undo", settings_of(PB).masks == MQ && settings_of(PB).masks[0].moire == 40 && w->settings().masks == MQ && picture() == b_pasted);
                    check("moire_paste", wp.s.empty(), wp.s);
                }
                w->renderer()->on_full_pixels = {};
            }
            leave_mode();
            set_masks({});
            check("integrate", why.s.empty(), why.s);
        }
    }
    if (!design && !long_stroke) {
        // ---- restart (task 13, R7): masks made by a stroke, two gradients and an edit, the window closed and a new one on the same catalog: the version 19 record gives the
        // same History (settings, names, position) and the same picture bytes. Last: the window is a new one, the blocks above hold the old one's panel
        Why why;
        const auto open_sony = [&] {
            const std::vector<PhotoRef>& v = w->source().photos;
            for (size_t i = 0; i < v.size(); ++i)
                if (v[i].path == normal_path(photo)) {
                    click_cell_of(w->filmstrip(), i);
                    loaded();
                    wait_idle();
                    return true;
                }
            return false;
        };
        std::mutex hash_mu;
        std::vector<uint64_t> hashes;
        const auto hook = [&] {
            w->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
                if (k != JobKind::Release && k != JobKind::Load) return;
                const uint64_t h = fnv(px);
                std::lock_guard lk(hash_mu);
                hashes.push_back(h);
            };
        };
        const auto picture = [&] {
            wait_idle();
            std::lock_guard lk(hash_mu);
            return hashes.empty() ? uint64_t(0) : hashes.back();
        };
        hook();
        why("open", open_sony());
        leave_mode();
        set_masks({});
        wait_idle();
        const QSize f = w->shown_size();
        const auto px_of = [&](double fx, double fy) { return Vec2{fx * f.width(), fy * f.height()}; };
        key(QKeyCombination(Qt::Key_K));
        drag_picture(px_of(0.3, 0.4), px_of(0.6, 0.45), false);
        key(QKeyCombination(Qt::Key_M));
        drag_picture(px_of(0.3, 0.3), px_of(0.7, 0.6), false);
        key(kShiftM);
        drag_picture(px_of(0.5, 0.5), px_of(0.7, 0.62), false);
        {
            RenderSettings s = w->settings();
            for (Mask& m : s.masks) m.edit.contrast = 30;
            s.masks[0].moire = 40;   // plan 25b task 4 (moire_restart): the record of version 20 holds it
            panel.set_settings(s);
            w->settings_changed(s, Change{"mask_edit_contrast#1", false, false});
            settle(100);
        }
        leave_mode();
        wait_idle();
        const RenderSettings final_settings = w->settings();
        const size_t final_pos = pos(), final_steps = steps();
        std::vector<RenderSettings> step_settings;
        std::vector<std::string> step_controls;
        for (size_t k = 0; k < final_steps; ++k) {
            step_settings.push_back(w->history().step(k).settings);
            step_controls.push_back(w->history().step(k).control);
        }
        const uint64_t final_picture = picture();
        why("made", final_settings.masks.size() == 3 && final_steps >= 4 && final_picture != 0);
        w->edits()->flush();
        settle(300);
        w->on_frame = {};
        w->renderer()->on_full_pixels = {};
        w->close();
        guard.reset();
        w.reset();
        auto n2 = std::make_unique<MainWindow>(/*activate=*/false);
        n2->config_path = app_json;
        n2->show_box = [](QMessageBox&) {};
        n2->on_load_error = [](const std::wstring&) {};
        bool up = n2->open_catalog(a, /*create=*/false) && n2->start_rendering(o.validate);
        if (up) {
            seen.clear();
            if (!n2->source().photos.empty()) n2->show_index(n2->current());
            n2->on_frame = [&seen](const FrameTimes& fr) { seen.push_back(fr); };
            guard = std::make_unique<RealMouseGuard>(n2.get());
            n2->show();
            cover_work_area(*n2);
            up = pump_until([&] { return n2->renderer()->ready(); }, Clock::now() + std::chrono::seconds(120));
        }
        w = std::move(n2);
        why("reopened", up);
        if (up) {
            {
                std::lock_guard lk(hash_mu);
                hashes.clear();
            }
            hook();
            if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
            if (!w->adjustments().photo().has_value() || w->photo() != normal_path(photo)) open_sony();
            loaded();
            wait_idle();
            bool same = steps() == final_steps && pos() == final_pos;
            for (size_t k = 0; same && k < final_steps; ++k)
                same = w->history().step(k).settings == step_settings[k] && std::string(w->history().step(k).control) == step_controls[k];
            why("history", same);
            why("settings", w->settings() == final_settings);
            why("bytes", picture() == final_picture);
            Why wr;   // moire_restart: the same History and the same picture with Moire 40 in the first mask
            wr("moire_kept", final_settings.masks.size() == 3 && final_settings.masks[0].moire == 40 && w->settings().masks.size() == 3 && w->settings().masks[0].moire == 40);
            wr("same", same && w->settings() == final_settings && picture() == final_picture);
            check("moire_restart", wr.s.empty(), wr.s);
            why("version_20", kRecordVersion == 24);   // plan 29: records were version 22
            w->action(Act::Undo)->trigger();
            settle(100);
            RenderSettings undone = step_settings[final_pos - 2];
            undone.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            why("undo_after", pos() == final_pos - 1 && w->settings() == undone);
            w->action(Act::Redo)->trigger();
            settle(100);
            why("redo_after", pos() == final_pos && w->settings() == final_settings && picture() == final_picture);
            w->renderer()->on_full_pixels = {};
        }
        check("restart", why.s.empty(), why.s);
    }
    check("config", config_stamp() == stamp_before);
    w->on_frame = {};
    w->close();
    const bool closed = w->closed() && !w->catalog();
    guard.reset();
    w.reset();
    check("close", closed);
    check("cc0_untouched", listing(cc0) == cc0_before);
    tidy();
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
