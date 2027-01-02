// otaru.exe: the Qt app shell (plan 7). Manifest from app.rc.
#include <QApplication>
#include <QByteArray>
#include <QColorSpace>
#include <QEvent>
#include <QGuiApplication>
#include <QMessageBox>
#include <QPoint>
#include <QRect>
#include <QScreen>
#include <QStringList>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <QWidget>
#include <QWindow>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/main_window.hpp"
#include "app/options.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/widgets.hpp"
#include "engine/paths.hpp"

using namespace otaru::app;

namespace {

// Test-only (owner request): with OTARU_TEST_SCREEN="x,y" and a --selftest-* run, every top-level widget is placed on the screen at that point
// before it is shown (same place relative to the work area, same size), so a self-test never opens on the monitor the owner is using.
class TestScreenFilter : public QObject {
public:
    explicit TestScreenFilter(QScreen* target) : target_(target) {}
    bool eventFilter(QObject* o, QEvent* e) override {
        auto* w = qobject_cast<QWidget*>(o);
        if (!w || !w->isWindow()) return false;
        if (e->type() == QEvent::Polish) {
            place(w, w->screen());
        } else if (e->type() == QEvent::Show && w->windowHandle()) {
            if (w->windowHandle()->screen() != target_) {   // made on another screen before Polish could move it: move it over now
                place(w, w->windowHandle()->screen());
                if (w->windowHandle()->screen() != target_) w->windowHandle()->setScreen(target_);
            }
            std::fprintf(stderr, "test-screen: %s \"%s\" on %s (dpr %.2f)\n", w->metaObject()->className(), qPrintable(w->windowTitle()),
                         qPrintable(w->windowHandle()->screen()->name()), w->windowHandle()->devicePixelRatio());
        }
        return false;
    }
private:
    void place(QWidget* w, QScreen* fallback) {   // the window's geometry moved from its screen's work area to the target's, same place, same size
        QScreen* from = QGuiApplication::screenAt(w->geometry().center());
        if (!from) from = fallback;
        if (!from || from == target_) return;
        const QRect fa = from->availableGeometry(), ta = target_->availableGeometry();
        QRect g = w->geometry();
        g.setSize(g.size().boundedTo(ta.size()));
        g.moveTopLeft(ta.topLeft() + (g.topLeft() - fa.topLeft()));
        w->setGeometry(g);
    }
    QScreen* target_;
};

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);   // P7-R2: the canvas is the one native child
    // P8-R16: FreeType draws the UI text (the self-tests start here too, so they measure the same engine). Qt reads the
    // variable when QApplication is made (qguiapplication.cpp:1559).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", style::kPlatformOption);
    else
        std::fprintf(stderr, "otaru: QT_QPA_PLATFORM is set; UI text may be hinted\n");
    if (otaru::kMac) {   // every window is marked sRGB, and the system matches it to the monitor (Windows: style::set_ui_monitor)
        QSurfaceFormat f = QSurfaceFormat::defaultFormat();
        f.setColorSpace(QColorSpace(QColorSpace::SRgb));
        QSurfaceFormat::setDefaultFormat(f);
    }
    QApplication app(argc, argv);
    // A Mac moves the focus to text boxes alone by itself: when the picture leaves the screen, one would take it and the keys meant for the grid.
    QGuiApplication::styleHints()->setTabFocusBehavior(Qt::TabFocusAllControls);   // Windows' own way
    QApplication::setWindowIcon(style::app_window_icon());   // the owner's icon; before any window
    style::apply();   // P8-R2, P8-R3: Fusion, Dark Gray, the font; before any window (the usage error box too)
    // P8-R9 (Task 7 fix round 1): a click on the canvas is a click within Windows' own drag threshold, not Qt's 10.
    if (const int d = drag_threshold(); d > 0) QApplication::setStartDragDistance(d);

    // parse_options keeps its wchar_t* signature: the arguments as UTF-16 strings.
    std::vector<std::wstring> args;
    for (const QString& a : QCoreApplication::arguments()) args.push_back(a.toStdWString());
    std::vector<wchar_t*> wargv;
    for (std::wstring& a : args) wargv.push_back(a.data());
    Options o;
    try {
        o = parse_options(int(wargv.size()), wargv.data());
    } catch (const std::invalid_argument& e) {
        std::wstring selftest;   // a self-test prints its line instead of showing a box (a box blocks ctest)
        for (size_t i = 1; i < args.size(); ++i)
            if (std::wstring_view(args[i]).starts_with(L"--selftest-")) selftest = args[i].substr(11);
        if (!selftest.empty()) {
            print_line("selftest-" + narrow(selftest) + ": usage error: " + e.what(), {});
            return 1;
        }
        error_box(QString::fromStdWString(std::wstring(tr(Str::ErrorUsage)) + L"\n" + widen(e.what())), nullptr)->exec();
        return 1;
    }

    // P6-R15, P7-R15: normal mode starts in the saved language (English when there is none) and window state; a
    // self-test never reads app.json.
    std::filesystem::path config;
    AppConfig saved;
    if (o.selftest.empty()) {
        try {
            config = app_config_path();
            saved = load_app_config(config);
            set_language(saved.language);
        } catch (const std::exception&) {
            config.clear();   // no LocalAppData folder: English, and nothing is saved
        }
    }
    if (o.lang) set_language(*o.lang);
    // P8-R17 (pre-flight F35): the theme, once the options and app.json are read and before any window: a self-test's
    // --theme (never app.json's), else the saved one.
    style::set_theme(!o.selftest.empty() ? (o.theme == "light_gray" ? theme::ThemeName::LightGray
                                                                    : theme::ThemeName::DarkGray)
                                         : saved.theme);

    if (!o.selftest.empty()) {
        const QStringList xy = qEnvironmentVariable("OTARU_TEST_SCREEN").split(',');   // test-only: a point on the screen the windows go to
        if (xy.size() == 2) {
            if (QScreen* s = QGuiApplication::screenAt(QPoint(xy[0].trimmed().toInt(), xy[1].trimmed().toInt())))
                app.installEventFilter(new TestScreenFilter(s));
            else
                std::fprintf(stderr, "otaru: OTARU_TEST_SCREEN is not on any screen; ignored\n");
        }
        return run_selftest(o);
    }
    MainWindow w;
    w.set_crop_view(saved.crop_aspect, saved.crop_lock, saved.crop_custom_w, saved.crop_custom_h);   // plan 15c task 5; before config_path
    w.set_info_overlay(saved.info_overlay);   // P8-R29; before config_path: a restore saves nothing
    w.set_carry_settings(saved.carry_settings);   // P8-R35, the same
    w.set_auto_exposure(saved.auto_exposure);     // P11-R7, the same
    w.set_ai_control(saved.ai_control);           // plan 33 task 4, the same; a self-test never reads app.json, so its window has it off
    w.set_ai_catalogs(saved.ai_all_catalogs, saved.ai_catalogs);   // the same
    w.set_copy_mask(saved.copy_mask);             // P14-R2: the Copy Settings window's last choice, the same
    w.set_grid_cell(saved.grid_cell);             // plan 14c task 6: the grid's cell size, the same
    w.set_grid_masonry(saved.grid_masonry);       // the grid's layout, the same
    w.set_lut_last(saved.lut_size, saved.lut_input, saved.lut_output);   // plan 15 task 3: the LUT window's last choice, the same
    {   // P11-R14: the viewer overlays app.json kept (the clipping cover and the split start off), the same
        ViewMarks marks;
        marks.guide = saved.guide;
        marks.turn = saved.guide_turn;
        marks.cells = saved.grid_cells;
        marks.aspect = saved.aspect;
        marks.aspect_opacity = saved.aspect_opacity;
        marks.guide_rgb = saved.guide_colour;
        marks.guide_opacity = saved.guide_opacity;
        w.set_view_marks(marks);
    }
    w.set_recent_catalogs(saved.recent_catalogs);   // P9-R26 (saves nothing)
    w.set_last_photos(saved.last_photos);         // plan 16b task 4d (saves nothing)
    w.set_filmstrip(saved.filmstrip);             // P9-R14 (saves nothing)
    w.config_path = config;
    if (!config.empty()) {   // plan 14c task 2: presets.json beside app.json (no LocalAppData folder: the list lives in memory only)
        w.presets_path = config.parent_path() / "presets.json";
        w.reload_presets();
        w.export_presets_path = config.parent_path() / "export-presets.json";   // plan 30 task 1 (R3): beside app.json too
        w.reload_export_presets();
    }
    w.config_language = saved.language;   // M2: a --lang start is not saved
    w.config_geometry = saved.window_geometry;   // P9-R26: what the start catalog's save keeps
    w.set_panels(saved.left_panel, saved.right_panel);
    w.set_scope(saved.scope, saved.waveform, saved.wave_scale);   // P8-R15, P8-R23
    // P8-R19 (pre-flight F27): each theme's surround, the one not shown too, so the close saves both back.
    w.set_surround(theme::ThemeName::DarkGray, saved.surround_dark_gray);
    w.set_surround(theme::ThemeName::LightGray, saved.surround_light_gray);
    w.set_click_zoom(saved.click_zoom);   // P8-R28
    w.set_export_settings(saved.export_settings);   // plan 30 task 1: the template (P8-R34), colour space (P10-R23), resize (plan 15b task 2), keep grain size (owner 2026-12-04; Job::keep_grain, plan 16b task 3b), default path and open folder (plan 29 task 3)
    w.set_export_watermark(saved.export_watermark);
    w.set_confirm_remove(saved.confirm_remove_from_catalog);   // owner 2026-12-14
    w.set_presets_height(saved.presets_height);   // owner 2026-12-14
    w.set_mask_overlay_pref_loaded(saved.mask_overlay);   // plan 24 task 8
    w.set_brush_sets_loaded(saved.brush_sets);            // plan 24 task 11
    w.set_import_options(saved.import);                   // plan 27 task 4 (R12)
    w.set_network_places(saved.network_places);           // before the start catalog, which may name another one
    w.set_standard_limit_gib(saved.standard_limit_gib);   // plan 22c (R3): before the start catalog makes its store
    // P8-R30 (pre-flight 3 F46): before the window has its size; the minimum width follows, the width stays, held to
    // the screen's work area (fix round 1, M4).
    w.set_right_width(saved.right_width);
    w.scope_card()->set_plot_height(saved.scope_plot);
    // P9-R26: the last catalog, else the default one in Documents, made only at the first start (no last_catalog yet;
    // the only one OTARU makes by itself, fix round 1); a problem, a missing default too, asks (the box) and changes
    // nothing in that catalog; Quit ends here, app.json as it was.
    const std::filesystem::path def = default_catalog_path(documents_folder());
    if (!w.open_start_catalog(saved.last_catalog.empty() ? def : saved.last_catalog, def, saved.last_catalog.empty()))
        return 0;
    w.start_rendering(o.validate);   // on failure the info line says why; the window still opens
    if (!o.photo.empty()) w.open_photo(o.photo);
    if (!saved.window_geometry.empty() &&
        w.restoreGeometry(QByteArray::fromBase64(QByteArray::fromStdString(saved.window_geometry))))
        w.show();
    else
        w.showMaximized();   // the first run, or a geometry that cannot be restored
    // P9-R28: the UI's colours follow the monitor the window is on, before its first paint, and again when it moves to
    // another one or the app turns active (a profile changed meanwhile). The real app only: self-tests stay sRGB.
    w.follow_monitor();
    QObject::connect(w.windowHandle(), &QWindow::screenChanged, &w, [&w] { w.follow_monitor(); });
    QObject::connect(qApp, &QGuiApplication::applicationStateChanged, &w, [&w](Qt::ApplicationState s) {
        if (s == Qt::ApplicationActive) w.follow_monitor();
    });
    return QApplication::exec();
}
