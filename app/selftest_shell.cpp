#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QColorSpace>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDropEvent>
#include <QFile>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QGlyphRun>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QRawFont>
#include <QTextLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionSlider>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/app_config.hpp"
#include "app/card_strip.hpp"
#include "app/canvas_widget.hpp"
#include "app/controls.hpp"
#include "app/curve_edit.hpp"
#include "app/curve_editor.hpp"
#include "app/export_dialog.hpp"
#include "app/selftest_export_compat.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/mask_panel.hpp"
#include "app/navigator.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "display/display_color.hpp"
#include "export/icc.hpp"

#ifdef __APPLE__   // the front of a full path
#define DRIVE L""
#else
#define DRIVE L"C:"
#endif

namespace otaru::app {

// The right panel's section with this title, by panel_sections() (a section added or moved does not shift the tests).
static size_t section_index(Str title) {
    const std::vector<Section>& all = panel_sections();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == title) return i;
    return all.size();
}

namespace {

bool has_hangul(std::wstring_view s) {
    return std::any_of(s.begin(), s.end(), [](wchar_t c) { return c >= 0xAC00 && c <= 0xD7A3; });
}

// A text sample (P8-R16): t in f, ink on ground, at dpr; logical size the advance + 8 by ascent + descent + 8, the
// baseline at (4, 4 + ascent) and shift device px right and down. Drawn with drawText (Antialiasing,
// VerticalSubpixelPositioning) or, outline, as QPainterPath::addText filled with Antialiasing. ARGB32_Premultiplied as
// the window's backing image, so a ClearType engine would blend sub-pixels here (qpaintengine_raster.cpp:434-446);
// linear: the image's colour space is linear sRGB, so glyphs are blended without gamma (:2539-2540) and a pixel is its
// coverage. as_widgets (Task 15b): drawn as every widget draws text, without VerticalSubpixelPositioning, so the
// baseline lies on the nearest whole device px and the glyphs have no vertical sub-pixel offset (:2842-2852); at the
// small sizes of P8-R36 that offset alone moved a reference's ink by up to 13 levels at dpr 1.0.
QImage text_sample(const QFont& f, const QString& t, double dpr, QPointF shift, bool outline, const QColor& ground,
                   const QColor& ink, bool linear, bool as_widgets = false) {
    const QFontMetricsF m(f);
    QImage img(int(std::ceil((m.horizontalAdvance(t) + 8) * dpr)), int(std::ceil((m.ascent() + m.descent() + 8) * dpr)),
               QImage::Format_ARGB32_Premultiplied);
    img.setDevicePixelRatio(dpr);
    if (linear) img.setColorSpace(QColorSpace(QColorSpace::SRgbLinear));
    img.fill(ground);
    QPainter p(&img);
    const QPointF at = QPointF(4, 4 + m.ascent()) + shift / dpr;
    if (outline) {
        QPainterPath path;
        path.addText(at, f, t);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillPath(path, ink);
    } else {
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::VerticalSubpixelPositioning, !as_widgets);
        p.setFont(f);
        p.setPen(ink);
        p.drawText(at, t);
    }
    return img;
}

// P9-R24 (owner 2026-11-18, P8-R36's size undone): f at its design number in logical px, written here without
// theme::type_px: drawn at dpr 1.5 it is 1.5 × design physical px (P8-R36 had design / 1.5 logical px, rounded).
QFont at_design(QFont f, int design) {
    f.setPixelSize(design);
    return f;
}

// The ink of each device row (the green channel summed over the row), as a share of all of it; empty when the image
// has no ink at all.
std::vector<double> row_ink(const QImage& img) {
    std::vector<double> rows(size_t(img.height()), 0.0);
    double all = 0;
    for (int y = 0; y < img.height(); ++y) {
        const auto* px = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) rows[size_t(y)] += qGreen(px[x]);
        all += rows[size_t(y)];
    }
    if (all == 0) return {};
    for (double& r : rows) r /= all;
    return rows;
}

}  // namespace

// --selftest-shell (P7-R11): the window without the GPU, shown without activation. One line: the manifest's process
// facts, then each check's value or ok, WRONG when it fails: the dark theme and the token palette (P8-R3), no
// activation, the window's pixel ratio (dpr, not a check), menus and keys (P7-R9; Export, Fit, 100%, 300% and Info
// Overlay never auto-repeat, final fix 2 M2), the top bar (P8-R5: no menu-bar
// corner widget; its parts, their actions, tooltips and drawings; Library | Develop pressed and redrawn, its Library
// half the last of Grid and Loupe (P9-R15); where the switch stands at three window widths), the canvas widget (P7-R2,
// P7-R4), the modes (Grid, Loupe, Develop: the canvas hidden in Grid, Up / Down on there, P9-R15), the region
// cards' sizes (12.1, P8-R4), their one-device-pixel borders and clear corner arcs at dpr 1.0 and 1.5 (raster) with
// no widget over a corner (corner_clear), the right panel (P8-R6: its section headers and chips, the left card's
// Navigator and History headers, their titles unelided beside Fit · 100% · 300% in both languages (nav_titles, P8-R28),
// P8-R7: no History row without a photo, the History header folding its list,
// P8-R24: no auto exposure in the panel or in the settings a panel change before any photo leaves (exposure),
// every History label (each control at its ends, each film and paper, Opened, Earlier) fitting its row in both
// languages,
// slider names that fit in both languages, the WB colour bands, the slider rows' geometry, the overlay scroll bar
// scrolling by wheel and drag, an open value box committed before Export takes the settings), the scopes card in both
// languages (P8-R15, scope_card: over the panel in the right card, 145 high with a 31 head and an 81 plot (71 in
// Waveform), its small switches' texts fitting their cells inside the card, no count and no camera row without a
// photo; scope_press: a head press whose let-go was lost does not fold the card on a later switch click; wave_scale,
// P8-R23: the head's 10-bit | % switch in Waveform only, its words and the scale's, the picture kept in place), the two
// grips (resize_grips, P8-R30: see there), modes and panels (P7-R8, P7-R9),
// the screen language round trip (P6-R15; the window's and the right panel's drawings; the info line's message: Ready
// with no photo), a drop (a text x.ARW written beside the exe opens: the title names the file, the info line's sentence
// does not, P8-R27; a missing file opens nothing, F17; the folder dropped is saved to Recent Folders at once), About in
// both languages, the export dialog's defaults and File field (P7-R13, I3; a scratch Pictures beside the exe, no folder
// made), the texts of the dialogs and boxes (no Qt standard button), its Name row and the replace question
// (export_template, P8-R33, P8-R34), the window state
// saved by a language change and the close (P7-R15) to a scratch file beside the exe, the close saving
// config_language rather than the screen's language and the scopes card's choice, the waveform's scale too, and the
// right card's width, the scopes card's plot and the export template set before it (lang_saved, M2, P8-R15, P8-R23,
// P8-R30, P8-R34; P8-R35: Carry Settings turned off, saved at once and at the close), the user's app.json untouched.
// carry_menu (P8-R35): Settings › Carry Settings to Next Photo under Theme, checkable, on, in both languages.
// ae_menu (P11-R7, P11-R18): Settings › Auto Exposure under Carry Settings, checkable, off, in both
// languages; chosen, saved at once and at the close.
// gamut_menu (P10-R2): Settings › Output gamut under them, OKLCh and CAM16 (classic) in one group, OKLCh checked, in
// both languages.
// The UI text (P8-R16): every font asks for no hinting and greyscale (fonts); FreeType draws it so and follows the
// outline's sub-pixel moves (text), with fringe, motion, outline and Windows' ClearType setting on the line.
// nav_rect (final fix wave F3): the Navigator's view rectangle at 100 % reads on a black and on a white picture.
// type_levels (P8-R26, P8-R36): the right card's title, name, small line and value and the History's rows drawn in
// their levels' fonts (all Regular) and greys at their design sizes, in both languages and themes. type_scale (P8-R36):
// the menu bar, the top bar and the info line draw each design number N as N logical px (P9-R24; 1.5 N at 150 %).
// P9-R25 (the owner's Figma app design): figma_menu, figma_mode, figma_panel, figma_ink, figma_fonts, figma_switch and
// scope_head_fit (each described where it runs).
// P9-R28 (the UI follows the monitor's ICC as Figma does): ui_colour, ui_follow and wave_colour (described where they
// run).
// Actions run through QAction::trigger(); real keys are a human check (P7-R4). Exit 0 when every check passes.
// --out <png> saves the first screen as window_image draws it at the window's pixel ratio, and the -100, -zoom-100,
// -zoom-150, -text, -history and -history-100 pictures beside it (P8-R16), and -export and -replace (P8-R34).
int selftest_shell(const Options& o) {
    const Lang lang = language(), other = lang == Lang::En ? Lang::Ko : Lang::En;
    const auto stamp_before = config_stamp();
    bool canvas_took = false;   // the canvas's drop hook writes it: declared first, so it outlives the window
    MainWindow w(/*activate=*/false);
    w.adjustments().set_settings(portra_start(app_default_settings()));   // the film rows live: their drawing is checked below (film_none checks them off)
    w.show();
    settle(200);

    std::string line = "selftest-shell:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, std::string shown = "ok") {
        if (!ok) shown = shown == "ok" ? "WRONG" : shown + "(WRONG)";
        line += std::string(" ") + name + "=" + shown;
        all = all && ok;
    };
    if (kMac) w.menuBar()->setNativeMenuBar(false);   // the checks below look at the bar in the window
    const bool activated = w.isActiveWindow();
    const ProcessFacts facts = process_facts();
    check("dpi_awareness", facts.per_monitor_v2, facts.per_monitor_v2 ? "PMv2" : "other");
    check("acp", facts.acp == 65001, std::to_string(facts.acp));
    check("comctl32", facts.comctl32_major == 6, std::to_string(facts.comctl32_major));
    const QString style = QApplication::style()->name();
    check("style", style == QStringLiteral("fusion"), style.toStdString());
    const QPalette pal = w.palette();   // P8-R3, in the theme the test started in (P8-R17)
    const theme::Colours& ui = style::ui();
    const auto is = [&](QPalette::ColorRole role, uint32_t rgb) { return pal.color(role) == QColor(QRgb(rgb)); };
    check("palette", is(QPalette::Window, ui.background) && is(QPalette::WindowText, ui.text) &&
                         is(QPalette::Button, ui.card) && is(QPalette::Base, ui.card) &&
                         is(QPalette::Highlight, ui.selection) && is(QPalette::HighlightedText, ui.on_selection) &&
                         pal.color(QPalette::Disabled, QPalette::WindowText).alpha() == 97);
    const bool light_theme = style::current_theme() == theme::ThemeName::LightGray;
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    check("scheme", scheme == (light_theme ? Qt::ColorScheme::Light : Qt::ColorScheme::Dark),
          scheme == Qt::ColorScheme::Dark ? "dark" : scheme == Qt::ColorScheme::Light ? "light" : "other");
    const std::optional<bool> dark = dark_frame(uintptr_t(w.winId()));   // unknown when DWM does not say: not WRONG
    check("dark_frame", !dark || *dark == !light_theme, dark ? "ok" : "unknown");
    check("activated", kMac || !activated, activated ? "yes" : "no");
    line += " dpr=" + QString::number(w.devicePixelRatioF(), 'f', 2).toStdString();   // the --out picture's (P8-R14)
    // font (owner decisions 2026-11-15, spec 6-35, 6-36): Pretendard is inside the exe (its three resources exist and
    // registered as Pretendard, first), and what a laid-out line is drawn with, glyph run by glyph run: Latin and
    // Hangul in each of the three weights are Pretendard in that weight; the app font resolves to it. font_files: the
    // fallbacks beside the exe registered (Inter x3, Pretendard JP x3). font_fallback (at the end): without Pretendard.
    // Pretendard, Inter and Pretendard JP may also be installed in Windows (this PC has all three), so a family name
    // alone would not show a failed registration: the registered families are checked themselves. Task 9 (P8-R16): a
    // glyph run's face is read from the face itself, as Qt's own figures for it are what was asked under FreeType
    // (QRawFont::weight() is the requested 610 when fonts merge, qfontdatabase.cpp:505-506): its OS/2 usWeightClass,
    // and whether its head and name tables are those of one of OTARU's ten files. head holds the file's checksum
    // adjustment and revision, so an installed copy of another build (this PC's per-user Pretendard OTFs)
    // differs; a byte-identical installed copy would pass, and draws the same (2026-11-19: this PC's
    // C:\Windows\Fonts Pretendard TTFs are byte-identical to OTARU's four, so here `embedded` is what catches a
    // registration that failed).
    std::vector<std::pair<QByteArray, QByteArray>> ours;   // each of OTARU's files: its head and name tables
    for (const QString& file : style::font_files()) {
        const QRawFont raw(file, 13);
        ours.emplace_back(raw.fontTable("head"), raw.fontTable("name"));
    }
    // "<family>/<OS/2 weight>[/installed];" per glyph run; installed: not one of OTARU's files.
    const auto drawn_with = [&](const QFont& font, const QString& text) {
        QTextLayout layout(text, font);
        layout.beginLayout();
        layout.createLine();
        layout.endLayout();
        std::string runs;
        for (const QGlyphRun& g : layout.glyphRuns()) {
            const QRawFont raw = g.rawFont();
            const QByteArray os2 = raw.fontTable("OS/2");   // usWeightClass: big-endian at byte 4
            const int weight = os2.size() >= 6 ? uchar(os2[4]) << 8 | uchar(os2[5]) : -1;
            const bool otaru = !raw.fontTable("head").isEmpty() &&
                               std::find(ours.begin(), ours.end(),
                                         std::pair{raw.fontTable("head"), raw.fontTable("name")}) != ours.end();
            runs += raw.familyName().toStdString() + "/" + std::to_string(weight) + (otaru ? "" : "/installed") + ";";
        }
        return runs;
    };
    // Each weight asked for: Latin text drawn by `latin`'s file of the first weight, Hangul by `hangul`'s of the second
    // (OS/2); families: what the font asks for (style::font_families(), or a stand-in list).
    struct Want {
        QFont::Weight asked;
        int latin, hangul;
    };
    const auto fonts_are = [&](const QStringList& families, const char* latin, const char* hangul, std::string* got,
                               std::initializer_list<Want> weights) {
        bool ok = true;
        for (const Want& want : weights) {
            QFont f = style::font(13, want.asked);
            f.setFamilies(families);
            const std::string a = drawn_with(f, QStringLiteral("Exposure 0.25")),
                              k = drawn_with(f, QStringLiteral("노출색온도"));   // no space: one script, one run
            *got += a + k;
            ok = ok && a == std::string(latin) + "/" + std::to_string(want.latin) + ";" &&
                 k == std::string(hangul) + "/" + std::to_string(want.hangul) + ";";
        }
        return ok;
    };
    const QStringList loaded = style::loaded_font_families();
    const auto registered = [&](qsizetype from, const QString& family) {   // loaded[from .. from + 2] are family
        bool ok = loaded.size() == 12;
        for (qsizetype i = from; ok && i < from + 3; ++i) ok = loaded[i].startsWith(family);
        return ok;
    };
    {
        // P9-R25: and Light, the menu bar's, the eleventh file.
        bool embedded =
            registered(0, QStringLiteral("Pretendard")) && loaded[10].startsWith(QStringLiteral("Pretendard"));
        for (const char* r : {":/fonts/Pretendard-Regular.ttf", ":/fonts/Pretendard-Medium.ttf",
                              ":/fonts/Pretendard-SemiBold.ttf", ":/fonts/Pretendard-Light.ttf"})
            embedded = embedded && QFile::exists(QString::fromLatin1(r));
        std::string got;
        const bool drawn = fonts_are(style::font_families(), "Pretendard", "Pretendard", &got,
                                     {{QFont::Normal, 400, 400}, {QFont::Medium, 500, 500}, {QFont::DemiBold, 600, 600},
                                      {QFont::Light, 300, 300}}) &&
                           QFontInfo(QApplication::font()).family() == QStringLiteral("Pretendard");
        check("font", embedded && drawn, !embedded ? "not_embedded:" + loaded.join(u',').toStdString()
                                         : drawn   ? "ok"
                                                   : got);
        // P9-R25: twelve files, the last two Pretendard Light and Martian Mono Light (resources).
        const QStringList paths = style::font_files();
        const bool files = registered(3, QStringLiteral("Inter")) && registered(6, QStringLiteral("Pretendard JP")) &&
                           paths.size() == 12 && paths[10] == QStringLiteral(":/fonts/Pretendard-Light.ttf") &&
                           paths[11] == QStringLiteral(":/fonts/MartianMono-Light.ttf") &&
                           loaded[10].startsWith(QStringLiteral("Pretendard")) &&
                           loaded[11].startsWith(QStringLiteral("Martian Mono"));
        check("font_files", files, files ? "ok" : loaded.join(u',').toStdString());
        // overlay_font (P8-R29, owner 2026-11-17): Martian Mono Regular is inside the exe, registered as Martian Mono,
        // and the overlay's lines are drawn with that very file (never this PC's installed copy, an older build whose
        // head table differs, nor a fallback); Hangul in a file name falls back to Pretendard, the rest stays Martian
        // Mono.
        const bool mono_embedded = loaded.size() == 12 && loaded[9] == QStringLiteral("Martian Mono") &&
                                   QFile::exists(QStringLiteral(":/fonts/MartianMono-Regular.ttf"));
        const std::string name = drawn_with(style::mono_font(theme::kOverlayNameFont), QStringLiteral("_DSC3630.ARW")),
                          rest = drawn_with(style::mono_font(theme::kOverlayFont),
                                            QStringLiteral("1/80 sec at f / 4.5, ISO 3200 4240 × 2832")),
                          hangul = drawn_with(style::mono_font(theme::kOverlayFont), QStringLiteral("사진_0001.ARW"));
        // A mixed line's glyph runs come in no fixed order (seen both ways in repeated runs): either order passes.
        const bool mono =
            mono_embedded && name == "Martian Mono/400;" && rest == "Martian Mono/400;" &&
            (hangul == "Pretendard/400;Martian Mono/400;" || hangul == "Martian Mono/400;Pretendard/400;");
        check("overlay_font", mono,
              mono ? "ok" : name + "|" + rest + "|" + hangul + (mono_embedded ? "" : "|not_embedded"));
    }
    // overlay_ink (P8-R29, owner 2026-11-17: Lightroom's white text over a soft black shadow, no box): the overlay of
    // three lines at dpr 1.5 over pure white and over pure black, its figures design numbers (P8-R36: × kTypeScale
    // logical px). Over black each line's band holds white ink (a pixel >= 250); over white each band holds the shadow
    // (a pixel <= 64: dark beside the white glyphs, which match the ground). No box: the image's top-left corner and
    // the block's left edge half way between the first two lines are transparent. The name's line (P8-R36) is as many
    // ink rows, within one, as the name drawn by text_sample at_design(kOverlayNameFont) at dpr 1.5 (48 physical px,
    // P9-R24; name= on the line). With --out, both grounds side by side beside it (X-overlay.png).
    {
        using theme::kTypeScale;
        const double dpr = 1.5;
        const QImage ov = style::overlay_image({L"_DSC3630.ARW", L"MONDAY, JANUARY 12, 2026 PM 4:34:34.382",
                                                L"4240 × 2832"},
                                               dpr);
        QImage device = ov;   // drawn 1:1 in device px
        device.setDevicePixelRatio(1);
        const auto on = [&](QColor ground) {
            QImage img(ov.size(), QImage::Format_RGB32);
            img.fill(ground);
            QPainter p(&img);
            p.drawImage(0, 0, device);
            return img;
        };
        const QImage white = on(Qt::white), black = on(Qt::black);
        const int ox = -ov.offset().x(), oy = -ov.offset().y();   // the text block's top-left in the image
        bool ok = !ov.isNull() && ox > 0 && oy > 0;
        std::string got;
        const int sizes[] = {theme::kOverlayNameFont, theme::kOverlayFont, theme::kOverlayFont};
        const auto band = [&](int i) {   // line i's device rows in the image
            return std::pair{oy + int(theme::kOverlayLineTop[i] * kTypeScale * dpr),
                             oy + int((theme::kOverlayLineTop[i] + 1.2 * sizes[i]) * kTypeScale * dpr)};
        };
        for (int i = 0; i < 3 && ok; ++i) {
            const auto [y0, y1] = band(i);
            int darkest = 255, brightest = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < ov.width(); ++x) {
                    darkest = std::min(darkest, qGray(white.pixel(x, y)));
                    brightest = std::max(brightest, qGray(black.pixel(x, y)));
                }
            got += std::to_string(darkest) + "/" + std::to_string(brightest) + ";";
            ok = darkest <= 64 && brightest >= 250;
        }
        const auto [n0, n1] = band(0);
        const int name_rows = ink_of(black, QRect(0, n0, ov.width(), n1 - n0), qRgb(0, 0, 0)).rows;
        const QString name = QStringLiteral("_DSC3630.ARW");
        const QImage ref = text_sample(at_design(style::mono_font(theme::kOverlayNameFont), theme::kOverlayNameFont),
                                       name, dpr, {}, false, Qt::black, Qt::white, false, true);
        const int ref_rows = ink_of(ref, ref.rect(), qRgb(0, 0, 0)).rows;
        got += "name=" + std::to_string(name_rows) + "/" + std::to_string(ref_rows) + ";";
        ok = ok && name_rows > 0 && std::abs(name_rows - ref_rows) <= 1;
        const int between = oy + int((theme::kOverlayLineTop[0] + 1.2 * theme::kOverlayNameFont +
                                      theme::kOverlayLineTop[1]) / 2 * kTypeScale * dpr);
        ok = ok && qAlpha(ov.pixel(0, 0)) == 0 && qAlpha(ov.pixel(ox, between)) == 0;
        check("overlay_ink", ok, ok ? got : got + "WRONG");
        if (!o.out.empty()) {
            QImage sheet(2 * ov.width(), ov.height(), QImage::Format_RGB32);
            QPainter p(&sheet);
            p.drawImage(0, 0, white);
            p.drawImage(ov.width(), 0, black);
            p.end();
            const std::filesystem::path out =
                o.out.parent_path() / (o.out.stem().wstring() + L"-overlay" + o.out.extension().wstring());
            if (!sheet.save(QString::fromStdWString(out.wstring()))) check("overlay_png", false);
        }
    }
    // fonts (P8-R16): the app font, style::font, QMenu's class font and a combo box in the window ask for no hinting
    // and greyscale antialiasing.
    {
        const QComboBox* combo = w.findChild<QComboBox*>();
        bool ok = combo != nullptr;
        for (const QFont& f :
             {QApplication::font(), style::font(13), style::design_font(theme::kPanelFont, QFont::Light),
              style::menu_font(), QApplication::font("QMenu"), combo ? combo->font() : QFont()})
            ok = ok && f.hintingPreference() == QFont::PreferNoHinting &&
                 (f.styleStrategy() & QFont::NoSubpixelAntialias) != 0;
        check("fonts", ok);
    }
    // text (P8-R16, pre-flight F32): the samples, two texts in the History row, slider name, section header and scope
    // footer fonts, drawn at dpr 1.0 and 1.5 (linear images, white on black). motion: the drawn text's ink centre
    // follows the outline's as the baseline goes down δ = 0.25, 0.5, 0.75 device px, within 0.10. Only an unhinted
    // FreeType engine places glyphs at vertical sub-pixel positions (qfontengine_ft_p.h:170-178; DirectWrite never, and
    // hinted FreeType neither): text snapped to the pixel grid moves 0 or 1 px and misses by 0.25 or more. fringe: the
    // largest channel spread of any drawn pixel, at most 2. It can fail only while Windows' ClearType is on (cleartype=
    // on the line) and the engine is not FreeType, which draws into an image in greyscale whatever the font asks
    // (qpaintengine_raster.cpp:2766-2770). blank (Task 9 fix round 1): any sample, drawn or outline, with no ink at all
    // fails (it would measure nothing). Recorded, not judged: outline, half the L1 distance between the drawn and the
    // outline's row ink at δ = 0 (FreeType darkens CFF stems, qfontengine_ft.cpp:158-160).
    const QString samples[] = {QStringLiteral("노출 화이트밸런스 할레이션·기타 끄기 켜기 필름 노출 고급"),
                               QStringLiteral("Exposure White Balance Halation & other Film exposure 5500 K +0.30 EV")};
    {
        const QFont fonts[] = {style::font(theme::kRowFont), style::design_font(theme::kPanelFont, QFont::Light),
                               style::font(theme::kTitleFont), style::font(theme::kScopeFoot)};
        const auto centre = [](const std::vector<double>& rows) {   // Σ y·G / Σ G, y the device row
            double c = 0;
            for (size_t y = 0; y < rows.size(); ++y) c += double(y) * rows[y];
            return c;
        };
        double motion = 0, outline = 0;
        int fringe = 0;
        bool blank = false;
        for (const QFont& f : fonts)
            for (const QString& t : samples)
                for (const double dpr : {1.0, 1.5}) {
                    double drawn0 = 0, path0 = 0;
                    for (const double delta : {0.0, 0.25, 0.5, 0.75}) {
                        const QImage drawn = text_sample(f, t, dpr, {0, delta}, false, Qt::black, Qt::white, true),
                                     path = text_sample(f, t, dpr, {0, delta}, true, Qt::black, Qt::white, true);
                        const std::vector<double> a = row_ink(drawn), b = row_ink(path);
                        if (a.empty() || b.empty()) {
                            blank = true;
                            continue;
                        }
                        const double c_drawn = centre(a), c_path = centre(b);
                        if (delta == 0) {
                            drawn0 = c_drawn, path0 = c_path;
                            double d = 0;
                            for (size_t y = 0; y < a.size(); ++y) d += std::abs(a[y] - b[y]);
                            outline = std::max(outline, d / 2);
                        }
                        motion = std::max(motion, std::abs((c_drawn - drawn0) - (c_path - path0)));
                        for (int y = 0; y < drawn.height(); ++y) {
                            const auto* px = reinterpret_cast<const QRgb*>(drawn.constScanLine(y));
                            for (int x = 0; x < drawn.width(); ++x)
                                fringe = std::max(fringe, std::max({qRed(px[x]), qGreen(px[x]), qBlue(px[x])}) -
                                                              std::min({qRed(px[x]), qGreen(px[x]), qBlue(px[x])}));
                        }
                    }
                }
        const std::string why = std::string(blank ? "blank," : "") + (fringe <= 2 ? "" : "fringe,") +
                                (motion <= 0.10 ? "" : "motion,");
        check("text", why.empty(), why.empty() ? "ok" : why.substr(0, why.size() - 1));
        line += " fringe=" + std::to_string(fringe) + " motion=" + QString::number(motion, 'f', 3).toStdString() +
                " outline=" + QString::number(outline, 'f', 3).toStdString() +
                " cleartype=" + (cleartype_on() ? "on" : "off");
    }

    // The menu bar in language l: File, Edit, Library, Photo, View, Settings, Help (spec 12.3; Library and Photo: plan 14b).
    const QList<QAction*> bar = w.menuBar()->actions();
    const auto menus_in = [&](Lang l) {
        const Str titles[] = {Str::MenuFile, Str::MenuEdit, Str::ModeLibrary, Str::MenuPhoto, Str::MenuView, Str::Settings, Str::MenuHelp};
        if (bar.size() != qsizetype(std::size(titles))) return false;
        for (qsizetype i = 0; i < bar.size(); ++i)
            if (!bar[i]->menu() || bar[i]->text() != qs(tr(titles[i], l))) return false;
        return true;
    };
    check("menus", menus_in(lang) && w.action(Act::WithoutFilm)->text() == qs(tr(Str::ActWithoutFilm)) + "\t\\" &&
                       w.action(Act::WithoutFilm)->isCheckable());
    // P8-R35: Settings' entry right under Theme is Carry Settings to Next Photo, checkable and on at first; its text in
    // language l (carry_menu: here, and in the other language at the switch).
    // plan 22c task 2: the eight are the six and, after the gamut submenu, a separator and the saved previews' limit row (a QWidgetAction)
    const auto settings_entries = [&] {
        return bar.size() > 5 && bar[5]->menu() ? bar[5]->menu()->actions() : QList<QAction*>();
    };
    const auto carry_in = [&](Lang l) {
        const QList<QAction*> s = settings_entries();
        return s.size() == 10 && s[1]->menu() && s[1]->text() == qs(tr(Str::MenuTheme, l)) &&
               s[2] == w.action(Act::CarrySettings) && s[2]->isCheckable() && !s[2]->isChecked() &&   // off at first (spec 6.70 3)
               s[2]->text() == qs(tr(Str::ActCarrySettings, l));
    };
    const bool carry_here = carry_in(lang) && !w.carry_settings();   // spec 6.70 3: a fresh window carries nothing
    // P11-R7: under Carry Settings, Auto Exposure: checkable, off at first; its text in language l. Plan 33 task 4: under it, Allow AI Control, the same,
    // with its explanation, and nothing listens
    const auto ae_in = [&](Lang l) {
        const QList<QAction*> s = settings_entries();
        return s.size() == 10 && s[3] == w.action(Act::AutoExposure) && s[3]->isCheckable() && !s[3]->isChecked() &&
               !w.auto_exposure() && s[3]->text() == qs(tr(Str::ActAutoExposure, l)) && s[4] == w.action(Act::AiControl) &&
               s[4]->isCheckable() && !s[4]->isChecked() && !w.ai_control() && !w.ai_listening() && s[4]->text() == qs(tr(Str::ActAiControl, l)) &&
               s[4]->toolTip() == qs(tr(Str::AiControlTip, l)) && bar[5]->menu()->toolTipsVisible() &&
               s[5] == w.action(Act::AiCatalogs) && !s[5]->isCheckable() && s[5]->text() == qs(tr(Str::ActAiCatalogs, l)) &&
               s[6] == w.action(Act::ConfirmRemove) && s[6]->isCheckable() && s[6]->isChecked() && s[6]->text() == qs(tr(Str::ActConfirmRemove, l));   // spec item 147
    };
    const bool ae_here = ae_in(lang);
    // P10-R2: Settings' last entry, under Auto Exposure, is the Output gamut submenu: OKLCh and CAM16 (classic),
    // checkable, one exclusive group, OKLCh checked (no catalog here); the texts in language l (gamut_menu: here and at
    // the switch). Their keys: none (key_table).
    const auto gamut_in = [&](Lang l) {
        const QList<QAction*> s = settings_entries();
        const QList<QAction*> g = s.size() == 10 && s[7]->menu() ? s[7]->menu()->actions() : QList<QAction*>();
        return g.size() == 2 && s[7]->text() == qs(tr(Str::MenuOutputGamut, l)) && g[0] == w.action(Act::GamutOklch) &&
               g[1] == w.action(Act::GamutCam16) && g[0]->isCheckable() && g[1]->isCheckable() && g[0]->isChecked() &&
               !g[1]->isChecked() && g[0]->actionGroup() && g[0]->actionGroup() == g[1]->actionGroup() &&
               g[0]->actionGroup()->isExclusive() && g[0]->text() == qs(tr(Str::GamutOklch, l)) &&
               g[1]->text() == qs(tr(Str::GamutCam16, l)) && w.output_gamut() == otaru::OutputGamut::Oklch;
    };
    // plan 29 task 3 (decision 7), gamut_names: the two entries read "Smooth (recommended)" / "Classic" in English and "부드럽게 (권장)" / "예전 방식" in
    // Korean (literal, not the table's), each with its tooltip (the table's, not empty, shown by the menu); the saved names are unchanged.
    const auto gamut_names_in = [&](Lang l) {
        const QList<QAction*> s = settings_entries();
        const QList<QAction*> g = s.size() == 10 && s[7]->menu() ? s[7]->menu()->actions() : QList<QAction*>();
        const bool en = l == Lang::En;
        return g.size() == 2 && s[7]->menu()->toolTipsVisible() && g[0]->text() == (en ? QStringLiteral("Smooth (recommended)") : QStringLiteral("부드럽게 (권장)")) &&
               g[1]->text() == (en ? QStringLiteral("Classic") : QStringLiteral("예전 방식")) && !g[0]->toolTip().isEmpty() &&
               g[0]->toolTip() == qs(tr(Str::GamutOklchTip, l)) && g[1]->toolTip() == qs(tr(Str::GamutCam16Tip, l)) &&
               otaru::output_gamut_name(otaru::OutputGamut::Oklch) == "oklch" &&
               otaru::output_gamut_name(otaru::OutputGamut::Cam16Classic) == "cam16_classic";
    };
    const bool gamut_here = gamut_in(lang);
    const bool gamut_names_here = gamut_names_in(lang);
    const std::pair<Act, const char*> key_table[] = {   // P7-R9, in Qt's portable text
        {Act::OpenPhoto, "Ctrl+Shift+O"}, {Act::Export, "Ctrl+E"},   {Act::Exit, kMac ? "Ctrl+Q" : "Alt+F4"},
        {Act::Undo, "Ctrl+Z"},            {Act::Redo, "Ctrl+Y; Ctrl+Shift+Z"},
        {Act::Loupe, "E"},                {Act::Develop, "D"},       {Act::Fit, "Ctrl+0"},
        {Act::ActualSize, "Ctrl+1"},      {Act::WithoutFilm, ""},    {Act::LeftPanel, "F7"},
        {Act::RightPanel, "F8"},          {Act::SidePanels, "Tab"},  {Act::LangEn, ""},
        {Act::LangKo, ""},                {Act::ThemeDarkGray, ""},  {Act::ThemeLightGray, ""},
        {Act::Zoom300, ""},               {Act::InfoOverlay, "I"},   {Act::CarrySettings, ""},
        {Act::OpenFolder, "Ctrl+O"},      {Act::PrevPhoto, "Left"},  {Act::NextPhoto, "Right"},   // P9-R22
        {Act::Filmstrip, "F6"},           {Act::AllPanels, "Shift+Tab"},                          // P9-R14
        {Act::NewCatalog, ""},            {Act::OpenCatalog, ""},                                 // P9-R26
        {Act::Grid, "G"},                 {Act::Library, ""},        {Act::RowUp, "Up"},          // P9-R15
        {Act::RowDown, "Down"},           {Act::GamutOklch, ""},     {Act::GamutCam16, ""},       // P10-R2
        {Act::AutoExposure, ""},                                                                  // P11-R18
        {Act::OverlayNext, "O"},          {Act::OverlayTurn, "Shift+O"}, {Act::Clipping, "J"},    // Task 10
        {Act::BeforeAfter, "Y"},
        {Act::CopySettingsDialog, "Ctrl+C"}, {Act::CopySettings, "Ctrl+Shift+C"}, {Act::PasteSettings, "Ctrl+V"},   // P14-R10
        {Act::PasteToSelected, "Ctrl+Shift+V"}, {Act::SelectAll, "Ctrl+A"}, {Act::SelectNone, "Ctrl+D"},
        {Act::SaveCatalog, "Ctrl+S"},     {Act::SaveCatalogAs, ""},  {Act::Import, "Ctrl+Shift+I"},
        {Act::ShowCatalogPhotos, ""},
        {Act::Rating0, "0"}, {Act::Rating1, "1"}, {Act::Rating2, "2"}, {Act::Rating3, "3"}, {Act::Rating4, "4"}, {Act::Rating5, "5"},   // P14b-R10
        {Act::FlagPick, "P"}, {Act::FlagReject, "X"}, {Act::FlagNone, "U"},
        {Act::LabelRed, "6"}, {Act::LabelYellow, "7"}, {Act::LabelGreen, "8"}, {Act::LabelBlue, "9"}, {Act::LabelPurple, ""}, {Act::LabelNone, ""},
        {Act::About, ""},                 {Act::ShowInExplorer, ""}};   // spec 6.70 3
    bool keys_ok = std::size(key_table) == size_t(Act::ShowInExplorer) + 1;
    for (const auto& [a, keys] : key_table) {
        const QList<QKeySequence> expected =
            *keys ? QKeySequence::listFromString(QString::fromLatin1(keys)) : QList<QKeySequence>{};
        keys_ok = keys_ok && w.action(a)->shortcuts() == expected;
    }
    check("keys", keys_ok);
    // P9-R26 (spec 12.3), plan 14 (P14-R6, R7, R10): File from the top: the catalog's path line and its rule (both hidden
    // while there is no catalog, as here), New Catalog…, Open Catalog…, Open Recent Catalog ▸, Save Catalog, Save Catalog
    // As…, a rule, Open Folder…, Open Photos…, Import…, Recent Folders ▸, Show Catalog Photos, a rule, Export…, a rule,
    // Exit; the two submenus titled in this language, Open Recent Catalog holding No Recent Catalogs, disabled (no
    // catalog here); the four catalog actions disabled.
    {
        const QList<QAction*> f = bar.value(0) && bar[0]->menu() ? bar[0]->menu()->actions() : QList<QAction*>();
        const auto titled = [&](qsizetype i, Str s) { return f[i]->menu() && f[i]->text() == qs(tr(s)); };
        const QList<QAction*> rc = f.size() > 4 && f[4]->menu() ? f[4]->menu()->actions() : QList<QAction*>();
        const bool order = f.size() == 18 && !f[0]->isVisible() && !f[0]->isEnabled() && f[1]->isSeparator() &&
                           !f[1]->isVisible() && f[2] == w.action(Act::NewCatalog) &&
                           f[3] == w.action(Act::OpenCatalog) && titled(4, Str::MenuRecentCatalogs) &&
                           f[5] == w.action(Act::SaveCatalog) && f[6] == w.action(Act::SaveCatalogAs) &&
                           f[7]->isSeparator() && f[8] == w.action(Act::OpenFolder) &&
                           f[9] == w.action(Act::OpenPhoto) && f[10] == w.action(Act::Import) &&
                           titled(11, Str::MenuRecent) && f[12] == w.action(Act::ShowCatalogPhotos) &&
                           f[13]->isSeparator() && f[14] == w.action(Act::Export) && f[15] == w.action(Act::ExportLut) &&
                           f[16]->isSeparator() && f[17] == w.action(Act::Exit);   // plan 15 task 3: Export LUT… under Export…
        bool off = true;
        for (const Act a : {Act::SaveCatalog, Act::SaveCatalogAs, Act::Import, Act::ShowCatalogPhotos})
            off = off && !w.action(a)->isEnabled();
        check("file_menu", order && off && rc.size() == 1 && !rc[0]->isEnabled() &&
                               rc[0]->text() == qs(tr(Str::RecentCatalogsEmpty)));
    }
    check("export_repeat", !w.action(Act::Export)->autoRepeat(), w.action(Act::Export)->autoRepeat() ? "on" : "off");
    // Plan 11 task 10 (P11-R18): View's viewer overlays, in language l, after Info Overlay and a rule: the submenus
    // Composition Overlay (Off, then the seven guides), Aspect Overlay (Off, then the eleven ratios as numbers), Overlay Color,
    // Overlay Opacity, Mask Opacity, each checkable in one exclusive group with the first choice's neighbours checked as at
    // first (Off, Off, White, 50%, 75%); then Next Overlay, Rotate Overlay, a rule, Clipping and Before/After Split, the last
    // two checkable and off.
    const auto overlay_menus_in = [&](Lang l) {
        const QList<QAction*> v = bar.size() > 4 && bar[4]->menu() ? bar[4]->menu()->actions() : QList<QAction*>();
        qsizetype at = -1;
        for (qsizetype i = 0; i < v.size(); ++i)
            if (v[i] == w.action(Act::InfoOverlay)) at = i;
        if (at < 0 || v.size() < at + 14 || !v[at + 1]->isSeparator()) return false;
        const Str subs[] = {Str::MenuComposition, Str::MenuAspect, Str::MenuOverlayColour, Str::MenuOverlayOpacity,
                            Str::MenuMaskOpacity};
        const std::vector<std::vector<QString>> texts = {
            {qs(tr(Str::OverlayOff, l)), qs(tr(Str::GuideThirds, l)), qs(tr(Str::GuideGoldenRatio, l)),
             qs(tr(Str::GuideGoldenSpiral, l)), qs(tr(Str::GuideDiagonal, l)), qs(tr(Str::GuideHarmonic, l)),
             qs(tr(Str::GuideGrid, l)), qs(tr(Str::GuideCentre, l))},
            {qs(tr(Str::OverlayOff, l)), "1.33", "1.66", "1.78", "1.85", "2.00", "2.35", "2.39", "2.40", "1:1", "4:5", "3:2"},
            {qs(tr(Str::ColourWhite, l)), qs(tr(Str::ColourGray, l)), qs(tr(Str::ColourBlack, l)), qs(tr(Str::ColourRed, l)),
             qs(tr(Str::ColourYellow, l)), qs(tr(Str::ColourCyan, l))},
            {"25%", "50%", "75%", "100%"},
            {"50%", "75%", "90%", "100%"}};
        const size_t checked[] = {0, 0, 0, 1, 1};
        for (size_t s = 0; s < 5; ++s) {
            QAction* m = v[at + 2 + qsizetype(s)];
            if (!m->menu() || m->text() != qs(tr(subs[s], l))) return false;
            const QList<QAction*> items = m->menu()->actions();
            if (size_t(items.size()) != texts[s].size()) return false;
            for (qsizetype i = 0; i < items.size(); ++i)
                if (items[i]->text() != texts[s][size_t(i)] || !items[i]->isCheckable() ||
                    items[i]->isChecked() != (size_t(i) == checked[s]) || !items[i]->actionGroup() ||
                    items[i]->actionGroup() != items[0]->actionGroup() || !items[i]->actionGroup()->isExclusive())
                    return false;
        }
        return v[at + 7] == w.action(Act::OverlayNext) && v[at + 8] == w.action(Act::OverlayTurn) &&
               v[at + 9]->isSeparator() && v[at + 10] == w.action(Act::Clipping) &&
               v[at + 11] == w.action(Act::BeforeAfter) && v[at + 12] == w.action(Act::ImageWipe) && v[at + 13]->text() == qs(tr(Str::MenuWipe, l)) &&
               w.action(Act::ImageWipe)->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_W) && !w.action(Act::ImageWipe)->isEnabled() && w.action(Act::Clipping)->isCheckable() &&
               w.action(Act::BeforeAfter)->isCheckable() && !w.action(Act::Clipping)->isChecked() &&
               !w.action(Act::BeforeAfter)->isChecked() &&
               w.action(Act::OverlayNext)->text() == qs(tr(Str::ActOverlayNext, l)) &&
               w.action(Act::OverlayTurn)->text() == qs(tr(Str::ActOverlayTurn, l)) &&
               w.action(Act::Clipping)->text() == qs(tr(Str::ActClipping, l)) &&
               w.action(Act::BeforeAfter)->text() == qs(tr(Str::ActBeforeAfter, l)) &&
               w.view_marks() == ViewMarks{};
    };
    check("overlay_menus", overlay_menus_in(lang));
    // Final fix 2 (M2): held down, I and Ctrl+0 / Ctrl+1 run once (no overlay cycling, no app.json rewrite per repeat)
    std::string repeating;
    for (const auto& [a, name] : {std::pair{Act::Fit, "fit"}, std::pair{Act::ActualSize, "100"},
                                  std::pair{Act::Zoom300, "300"}, std::pair{Act::InfoOverlay, "info"},
                                  std::pair{Act::OverlayNext, "next"}, std::pair{Act::OverlayTurn, "turn"},
                                  std::pair{Act::Clipping, "clip"}, std::pair{Act::BeforeAfter, "split"}})
        if (w.action(a)->autoRepeat()) repeating += std::string(repeating.empty() ? "" : ",") + name;
    check("view_repeat", repeating.empty(), repeating.empty() ? "off" : "on(" + repeating + ")");
    check("undo_redo", !w.action(Act::Undo)->isEnabled() && !w.action(Act::Redo)->isEnabled(), "disabled");
    // P8-R5: Library | Develop left the menu bar's corner for the top bar.
    check("corner", w.menuBar()->cornerWidget(Qt::TopRightCorner) == nullptr);

    // top_bar (P8-R5): 49 high; from the left the F7 button, Library | Develop, Without film, Negative, Crop, Masking
    // (plan 24), Undo, Redo, ⋯, the Export pill and the F8 button, each button showing its action; Undo and Redo off (no photo); the F7 button's drawing follows its panel.
    TopBar* top = w.top_bar();
    ModeSwitch* modes = w.mode_switch();
    QList<QToolButton*> parts = top->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly);
    std::sort(parts.begin(), parts.end(), [](const QToolButton* a, const QToolButton* b) { return a->x() < b->x(); });
    // plan 14c task 4: the ⋯ button (Act::ShowInExplorer stands for it: no action of the table; its menu is more_menu()) sits right of Redo
    const Act part_acts[] = {Act::LeftPanel, Act::WithoutFilm, Act::Negative, Act::CropTool, Act::Masking, Act::Undo, Act::Redo, Act::ShowInExplorer, Act::Export, Act::RightPanel};
    const Str part_texts[] = {Str::ActLeftPanel, Str::ActWithoutFilm, Str::ActNegative, Str::SecCrop, Str::MaskingAct, Str::ActUndo, Str::ActRedo, Str::ActMore, Str::ExportTitle, Str::ActRightPanel};
    bool parts_ok = parts.size() == qsizetype(std::size(part_acts)) && modes->parentWidget() == top;
    for (qsizetype i = 0; parts_ok && i < parts.size(); ++i)
        parts_ok = part_acts[i] == Act::ShowInExplorer ? parts[i]->menu() == w.more_menu() : parts[i]->defaultAction() == w.action(part_acts[i]);
    parts_ok = parts_ok && parts[0]->geometry().right() < modes->x() && modes->geometry().right() < parts[1]->x();
    // The bar in language l: each round button's tooltip is its action's text, the pill reads ExportTitle, the switch
    // ModeLibrary | ActDevelop.
    const auto bar_in = [&](Lang l) {
        if (!parts_ok) return false;
        for (qsizetype i = 0; i < parts.size(); ++i)
            if ((part_acts[i] == Act::Export ? parts[i]->text() : parts[i]->toolTip()) !=
                qs(tr(part_texts[i], l)) + (part_acts[i] == Act::WithoutFilm ? QStringLiteral(" (\\)") : part_acts[i] == Act::Negative ? QStringLiteral(" (N)") : QString()))
                return false;
        return modes->text(0) == qs(tr(Str::ModeLibrary, l)) && modes->text(1) == qs(tr(Str::ActDevelop, l));
    };
    if (parts_ok) {
        const QImage shown = parts[0]->grab().toImage();
        w.action(Act::LeftPanel)->trigger();
        const QImage hidden = parts[0]->grab().toImage();
        w.action(Act::LeftPanel)->trigger();
        const bool glyph = hidden != shown && parts[0]->grab().toImage() == shown && w.left_panel()->isVisible();
        // Fix round 1: the right group's gaps 7, 9, 16 and the pad 10 (#3); no part takes the focus (#8).
        const auto gap = [&](int i) { return parts[i + 1]->x() - (parts[i]->x() + parts[i]->width()); };
        const bool rhythm = gap(1) == 7 && gap(2) == 7 && gap(3) == 7 && gap(4) == 7 && gap(5) == 7 && gap(6) == 7 && gap(7) == 9 && gap(8) == 16 &&   // plan 15c: the Crop button after the one without film; plan 16b: Negative between them; plan 24: Masking after Crop
                            top->width() - (parts[9]->x() + parts[9]->width()) == 10;
        const bool focusless = modes->focusPolicy() == Qt::NoFocus &&
                               std::all_of(parts.begin(), parts.end(),
                                           [](const QToolButton* b) { return b->focusPolicy() == Qt::NoFocus; });
        check("top_bar", top->height() == 49 && !parts[1]->isEnabled() && !parts[2]->isEnabled() && !parts[5]->isEnabled() &&
                             !parts[6]->isEnabled() && parts[7]->isEnabled() && parts[8]->isEnabled() && bar_in(lang) && glyph && rhythm && focusless,
              rhythm && focusless ? "ok" : rhythm ? "focus" : "gaps");
    } else {
        check("top_bar", false, "parts");
    }
    // mode_switch (P9-R15, three modes): a press and release on a cell's centre: Library is the last Library view,
    // Grid at first (the canvas hidden), Develop the other; G, E and D (their actions) redraw the switch, Grid and
    // Loupe on its Library half (checked); after E, D, Library is Loupe again.
    {
        const auto click = [&](QPointF p) {
            for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                const std::unique_ptr<QMouseEvent> e(mouse(modes, t, p));
                QCoreApplication::sendEvent(modes, e.get());
            }
        };
        const auto library_on = [&] { return w.action(Act::Library)->isChecked(); };
        const QImage develop = modes->grab().toImage();
        click(modes->cell(0).center());
        const bool to_grid = w.mode() == Mode::Grid && library_on() && w.canvas()->isHidden();
        const QImage grid = modes->grab().toImage();
        click(modes->cell(1).center());
        const bool to_develop = w.mode() == Mode::Develop && !library_on() && !w.canvas()->isHidden();
        w.action(Act::Loupe)->trigger();
        const QImage library = modes->grab().toImage();
        const bool loupe = w.mode() == Mode::Loupe && library_on() && !w.canvas()->isHidden();
        w.action(Act::Develop)->trigger();
        click(modes->cell(0).center());
        const bool last = w.mode() == Mode::Loupe && library_on();
        w.action(Act::Develop)->trigger();
        check("mode_switch", modes->text(0) == qs(tr(Str::ModeLibrary)) && modes->text(1) == qs(tr(Str::ActDevelop)) &&
                                 to_grid && to_develop && loupe && last && library != develop && grid == library &&
                                 modes->grab().toImage() == develop,
              !to_grid ? "grid" : !to_develop ? "develop" : !loupe ? "loupe" : !last ? "last" : "ok");
    }
    // centre_rule (owner 2026-12-30): the switch stands kTopBarSpacing after the F7 button and the RGB readout in the bar's
    // centre (1 px), empty without a photo, at 1,200 x 800 and 1,600 x 900; at 1,100 x 700 no two parts overlap and all are inside the bar.
    if (parts_ok) {
        const QSize before = w.size();
        w.resize(1200, 800);
        settle(100);
        const RgbReadout* rgb = w.rgb_readout();
        const auto off_centre = [&] { return rgb->x() + rgb->width() / 2.0 - top->width() / 2.0; };
        const auto after_f7 = [&] { return modes->x() == parts[0]->x() + parts[0]->width() + 11; };
        const bool after_left = w.width() == 1200 && after_f7() && std::abs(off_centre()) <= 1 && !rgb->value();
        w.resize(1600, 900);
        settle(100);
        const double off = off_centre();
        const bool centred = w.width() == 1600 && after_f7() && std::abs(off) <= 1;
        w.resize(theme::kMinWidth, theme::kMinHeight);
        settle(100);
        const QWidget* order[] = {parts[0], modes, rgb, parts[1], parts[2], parts[3], parts[4], parts[5], parts[6], parts[7], parts[8], parts[9]};
        bool apart = w.width() == 1100 && order[0]->x() >= 0 && order[11]->geometry().right() < top->width();
        for (size_t i = 0; i + 1 < std::size(order); ++i)
            apart = apart && order[i]->geometry().right() < order[i + 1]->x();
        w.resize(before);
        settle(100);
        const bool ok = after_left && centred && apart && w.size() == before;
        check("centre_rule", ok,
              ok ? "ok"
                 : std::string(after_left ? "" : "after_left,") +
                       (centred ? "" : "centre_off=" + std::to_string(off) + ",") + (apart ? "" : "overlap,") +
                       "restored=" + (w.size() == before ? "yes" : "no"));
    } else {
        check("centre_rule", false, "no_parts");
    }

    CanvasWidget* canvas = w.canvas();
    const uintptr_t native = canvas->native();
    check("canvas", canvas->internalWinId() != 0 && canvas->parentWidget()->internalWinId() == 0 &&
                        !canvas->testAttribute(Qt::WA_InputMethodEnabled) && canvas->focusPolicy() == Qt::ClickFocus);
    // 12.1, P8-R4: the cards 7 apart and from the window's sides; at 1,100 x 700 with both panels and the film strip
    // the canvas is 508 x 404 (P9-R25: the right card 318, the menu bar 28; P9-R14: the strip 160). P9-R14 (F23):
    // there, with the scopes card's plot at 324, no two widgets in the right card overlap and the panel keeps three
    // rows; the plot is drawn lower, the saved 324 kept.
    {
        const QWidget *left = w.left_panel(), *middle = w.middle_card(), *right = w.right_panel();
        const InfoLine* info = w.info_line();
        const auto x_in_window = [&](const QWidget* c, int x) { return c->mapTo(&w, QPoint(x, 0)).x(); };
        const bool laid = left->width() == 246 && right->width() == 318 && info && info->height() == 31 &&
                          x_in_window(left, 0) == 7 && x_in_window(middle, 0) == 7 + 246 + 7 &&
                          x_in_window(right, right->width()) == w.width() - 7 && w.minimumSize() == QSize(theme::kMinWidth, theme::kMinHeight);
        const QSize before = w.size();
        w.resize(theme::kMinWidth, theme::kMinHeight);
        settle(100);
        const int narrow = w.canvas()->width(), low = w.canvas()->height();
        const bool at_min = w.size() == QSize(theme::kMinWidth, theme::kMinHeight) && left->isVisible() && right->isVisible() &&
                            w.filmstrip()->isVisible() && w.menuBar()->height() == theme::kMenuBarHeight;
        ScopeCard* scopes = w.scope_card();
        scopes->set_plot_height(theme::kScopePlotMax);
        settle(100);
        std::vector<QRect> placed;   // the right card's widgets
        for (const QObject* o : right->children())
            if (const auto* c = qobject_cast<const QWidget*>(o); c && c->isVisible()) placed.push_back(c->geometry());
        bool apart = placed.size() >= 2;
        for (size_t i = 0; i < placed.size(); ++i) {
            apart = apart && right->rect().contains(placed[i]);
            for (size_t j = i + 1; j < placed.size(); ++j) apart = apart && !placed[i].intersects(placed[j]);
        }
        const int rows = w.adjustments().height(), drawn = scopes->shown_plot();
        const bool fits = apart && rows >= 3 * theme::kRowPitch && scopes->plot_height() == theme::kScopePlotMax &&
                          drawn < theme::kScopePlotMax;
        scopes->set_plot_height(theme::kScopePlot);
        w.resize(before);
        settle(100);
        check("sizes", laid && at_min && narrow == 508 && low == 404 && fits && w.size() == before,
              laid && at_min && narrow == 508 && low == 404 && fits
                  ? "ok"
                  : "canvas_at_min=" + std::to_string(narrow) + "x" + std::to_string(low) +
                        ",panel=" + std::to_string(rows) + ",plot=" + std::to_string(drawn) + (apart ? "" : ",overlap") +
                        ",laid=" + std::to_string(laid) + ",at_min=" + std::to_string(at_min) + ",fits=" + std::to_string(fits));
    }

    // raster (Review Focus 1, P8-R4, P8-R10): the window drawn into images at dpr 1.0 and 1.5, whatever this screen's.
    // Across the left card's left edge on its middle row, and across its top edge on its middle column (no widget there:
    // the card's top band is kept clear), from 2 px outside to 3 px inside: exactly one wall pixel, panel just inside
    // it, and just outside a ground brighter than the wall in every channel (the darkest shadow too). The right card's
    // left edge on the same row: the same, so its scroll area paints nothing over the card's panel (F2). Along the
    // diagonal of the right card's top-right and bottom-right corner squares: pixels more than 1 px outside the arc are
    // ground (each channel above the wall's, none above the background's), those more than 2 px inside it panel, so the
    // scroll bar keeps off the arcs (fix round 1). In the current theme's colours (P8-R17: theme runs it in Light Gray
    // too); the failures, empty when none.
    const auto raster = [&]() -> std::string {
        const theme::Colours& u = style::ui();
        const QRgb wall = QColor(QRgb(u.wall)).rgb(), panel = QColor(QRgb(u.panel)).rgb(),
                   ground_max = QColor(QRgb(u.background)).rgb();
        const auto edge_ok = [&](const QImage& img, QPoint first, QPoint step) {   // first: 2 px outside the edge
            QRgb px[5];
            int walls = 0, at = -1;
            for (int i = 0; i < 5; ++i) {
                px[i] = img.pixel(first + i * step);
                if (px[i] == wall) ++walls, at = i;
            }
            if (walls != 1 || at < 1 || at > 3) return false;
            const QRgb out = px[at - 1];
            return px[at + 1] == panel && qRed(out) > qRed(wall) && qGreen(out) > qGreen(wall) &&
                   qBlue(out) > qBlue(wall);
        };
        const auto ground = [&](QRgb c) {
            return qRed(c) > qRed(wall) && qGreen(c) > qGreen(wall) && qBlue(c) > qBlue(wall) &&
                   qRed(c) <= qRed(ground_max) && qGreen(c) <= qGreen(ground_max) && qBlue(c) <= qBlue(ground_max);
        };
        // From the corner pixel along the diagonal while inside the corner square; centre: the arc's (device px).
        const auto arc_ok = [&](const QImage& img, QPointF centre, QPoint corner, QPoint step, double r) {
            for (int k = 0; k + 0.5 < r; ++k) {
                const QPoint p = corner + k * step;
                const double d = std::hypot(p.x() + 0.5 - centre.x(), p.y() + 0.5 - centre.y());
                const QRgb c = img.pixel(p);
                if ((d > r + 1 && !ground(c)) || (d < r - 2 && c != panel)) return false;
            }
            return true;
        };
        // Fix round 1 #4, pre-flight F22: a gap between two cards, mid-way, is 3 levels or more from their panel in
        // every channel: darker in Light Gray, where the shadow brings the ground there (204 x 0.86^(6/9) = 184) under
        // the panel (194), and since P9-R25 in Dark Gray too (the ground about 27 under the #282828 panel; it was
        // lighter than SpektraLab's #161616).
        const auto apart = [](QRgb c, QRgb card) {
            return qRed(card) - qRed(c) >= 3 && qGreen(card) - qGreen(c) >= 3 && qBlue(card) - qBlue(c) >= 3;
        };
        // Fix round 1 #5: the middle card's top corner pixels (beyond the arcs: canvas_outside()) within 2 levels of
        // the backdrop just above and just beside them.
        const auto close_to = [](QRgb a, QRgb b) {
            return std::abs(qRed(a) - qRed(b)) <= 2 && std::abs(qGreen(a) - qGreen(b)) <= 2 &&
                   std::abs(qBlue(a) - qBlue(b)) <= 2;
        };
        const auto corners_ok = [&](const QImage& img, double dpr) {
            const QWidget* m = w.middle_card();
            const QPoint at = m->mapTo(&w, QPoint(0, 0));
            const int top = int(std::round(at.y() * dpr)), l = int(std::round(at.x() * dpr)),
                      r = int(std::round((at.x() + m->width()) * dpr)) - 1;
            const QRgb tl = img.pixel(l, top), tr = img.pixel(r, top);
            return close_to(tl, img.pixel(l, top - 1)) && close_to(tl, img.pixel(l - 1, top)) &&
                   close_to(tr, img.pixel(r, top - 1)) && close_to(tr, img.pixel(r + 1, top));
        };
        // The largest spread of the three channels' blend factors from `fill` to `text` over r (logical px): 0 for
        // greyscale antialiasing, large at ClearType's coloured edges.
        const auto fringe = [](const QImage& img, QRect r, uint32_t fill, uint32_t text, double dpr) {
            const QColor f = QColor(QRgb(fill)), t = QColor(QRgb(text));
            double worst = 0;
            for (int y = int(r.top() * dpr); y < int((r.bottom() + 1) * dpr); ++y)
                for (int x = int(r.left() * dpr); x < int((r.right() + 1) * dpr); ++x) {
                    const QRgb c = img.pixel(x, y);
                    const double a[] = {double(f.red() - qRed(c)) / (f.red() - t.red()),
                                        double(f.green() - qGreen(c)) / (f.green() - t.green()),
                                        double(f.blue() - qBlue(c)) / (f.blue() - t.blue())};
                    worst = std::max(worst, *std::max_element(a, a + 3) - *std::min_element(a, a + 3));
                }
            return worst;
        };
        const QWidget* left_card = w.left_panel();
        const bool top_free = !left_card->childAt(left_card->width() / 2, 0) &&
                              !left_card->childAt(left_card->width() / 2, 2);   // where top_edge reads, inside
        std::string bad = top_free ? "" : "top_edge_widget";
        for (const double dpr : {1.0, 1.5}) {
            const QImage img = window_image(w, dpr);
            const QRect left(left_card->mapTo(&w, QPoint(0, 0)), left_card->size());
            const QRect right(w.right_panel()->mapTo(&w, QPoint(0, 0)), w.right_panel()->size());
            const auto dev = [dpr](double logical) { return int(std::round(logical * dpr)); };
            const int row = int((left.top() + left.height() / 2.0) * dpr);
            const int col = int((left.left() + left.width() / 2.0) * dpr);
            const int r_right = dev(right.left() + right.width()), r_top = dev(right.top()),
                      r_bottom = dev(right.top() + right.height());
            const double r = theme::kCardRadius * dpr;
            const char* where = !edge_ok(img, {dev(left.left()) - 2, row}, {1, 0})   ? "left_edge"
                                : !edge_ok(img, {col, dev(left.top()) - 2}, {0, 1}) ? "top_edge"
                                : !edge_ok(img, {dev(right.left()) - 2, row}, {1, 0}) ? "right_card"
                                : !arc_ok(img, {r_right - r, r_top + r}, {r_right - 1, r_top}, {-1, 1}, r)
                                    ? "right_top_arc"
                                : !arc_ok(img, {r_right - r, r_bottom - r}, {r_right - 1, r_bottom - 1}, {-1, -1}, r)
                                    ? "right_bottom_arc"
                                : !apart(img.pixel(int((left.left() + left.width() + 3.5) * dpr), row), panel)
                                    ? "gap"
                                : !corners_ok(img, dpr) ? "middle_corner"
                                                        : nullptr;
            if (where) bad += std::string(bad.empty() ? "" : ",") + where + "@" + (dpr == 1.0 ? "1.0" : "1.5");
            if (parts_ok) {   // fix round 1 #9: greyscale text on the Export pill and the switch's pill (P9-R25)
                const QRect pill(parts[7]->mapTo(&w, QPoint(0, 0)), parts[7]->size());
                const QRectF on = modes->cell(1).translated(QPointF(modes->mapTo(&w, QPoint(0, 0))));
                const double spread = std::max(
                    fringe(img, pill.adjusted(16, 5, -16, -5), theme::kAccent, u.on_selection, dpr),
                    fringe(img, on.adjusted(15, 8, -15, -8).toRect(), u.mode_pill, u.mode_on, dpr));
                if (spread > 0.15) bad += std::string(bad.empty() ? "" : ",") + "text_fringe=" + std::to_string(spread);
            }
        }
        return bad;
    };
    {
        const std::string bad = raster();
        check("raster", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // corner_clear (fix round 1): no widget directly in the top bar, the left or the right card overlaps a corner
    // square (side kCardRadius), so nothing it draws (a scroll bar, a raised or pressed corner button) covers the arcs.
    // P9-R14 (F23): nor the film strip card's cells.
    // The scopes card spans its column from the border down (Task 8 fix round 1) but draws only inside its margins
    // (its plot fill and the switches in it): that rectangle is what must keep off the corners.
    {
        using namespace theme;
        bool clear = true;
        for (const QWidget* card : {static_cast<QWidget*>(w.top_bar()), w.left_panel(), w.right_panel(),
                                    static_cast<QWidget*>(w.strip_card())}) {
            const int r = kCardRadius, cw = card->width(), ch = card->height();
            const QRect corners[] = {{0, 0, r, r}, {cw - r, 0, r, r}, {0, ch - r, r, r}, {cw - r, ch - r, r, r}};
            for (const QObject* o : card->children()) {
                const auto* child = qobject_cast<const QWidget*>(o);
                if (!child || !child->isVisible()) continue;
                const QRect drawn = child == w.scope_card() ? child->geometry().adjusted(kScopeMargin, kScopeMarginY,
                                                                                         -kScopeMargin, -kScopeMarginY)
                                                            : child->geometry();
                for (const QRect& c : corners) clear = clear && !drawn.intersects(c);
            }
        }
        check("corner_clear", clear);
    }

    // P8-R6: a card's SectionHeaders in creation order (findChildren<SectionHeader*> would need moc), the WB chips in
    // WbPreset order, and every SliderRow of the right panel. The sections' headers only: the "DIR advanced" fold inside
    // Film & paper (P11-R23) is dir_fold. Nor are the Masking mode's panel's headers (plan 24: shown instead of them).
    const auto headers_in = [&w](const QWidget* card) {
        const QWidget* masks = w.adjustments().masks();
        std::vector<const SectionHeader*> v;
        for (const QToolButton* b : card->findChildren<QToolButton*>())
            if (const auto* h = dynamic_cast<const SectionHeader*>(b);
                h && !masks->isAncestorOf(h) && h->title() != Str::DirAdvanced && h->title() != Str::NoiseReduction && h->title() != Str::SecPointColor &&
                h->title() != Str::PointRange && h->title() != Str::LensManual)
                v.push_back(h);   // plan 12 task 10: the Point Color caption and its Range fold are not sections'; plan 18: nor is Grain's Noise Reduction fold; plan 20b: nor is Lens Corrections' Manual fold
        return v;
    };
    SectionHeader* dir_fold = nullptr;
    for (QToolButton* b : w.right_panel()->findChildren<QToolButton*>())
        if (auto* h = dynamic_cast<SectionHeader*>(b); h && h->title() == Str::DirAdvanced) dir_fold = h;
    const auto press_header = [&](SectionHeader* h) {   // a press and release on its middle
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(h, t, QRectF(h->rect()).center()));
            QCoreApplication::sendEvent(h, e.get());
        }
        QCoreApplication::processEvents();   // the rows shown are laid out
    };
    std::vector<const Chip*> chips;
    for (const QToolButton* b : w.adjustments().control_widget("wb_preset")->findChildren<QToolButton*>())
        if (const auto* c = dynamic_cast<const Chip*>(b)) chips.push_back(c);
    std::vector<const SliderRow*> sliders;
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls)
            if (c.type == ControlType::Slider) sliders.push_back(w.adjustments().slider(c.id));
    // The panels in language l: the right one's section headers in spec 12.2 order, top to bottom, and the WB chips
    // ("&" kept as "&&": no mnemonic), the left one's Navigator header over its History header (P8-R7). The sliders
    // draw their names themselves, so the panel's drawing alone would not show a missed retranslate.
    const auto panel_in = [&](Lang l) {
        const auto text = [&](Str id) { return qs(tr(id, l)).replace(u'&', QStringLiteral("&&")); };
        const auto heads = headers_in(w.right_panel());
        bool ok = heads.size() == panel_sections().size() && chips.size() == 3;
        for (size_t i = 0; ok && i < heads.size(); ++i)
            ok = heads[i]->title() == panel_sections()[i].title && heads[i]->text() == text(heads[i]->title()) &&
                 (i == 0 || heads[i - 1]->y() < heads[i]->y());
        for (int b = 0; ok && b < 3; ++b) ok = chips[size_t(b)]->text() == text(wb_preset_name(b));
        const auto left = headers_in(w.left_panel());
        // plan 14c: Navigator, Presets, History, Collections
        return ok && left.size() == 4 && left[0]->title() == Str::SecNavigator &&
               left[0]->text() == text(Str::SecNavigator) && left[1]->title() == Str::SecPresets && left[1]->text() == text(Str::SecPresets) &&
               left[2]->title() == Str::SecHistory && left[2]->text() == text(Str::SecHistory) && left[3]->title() == Str::SecCollections &&
               left[3]->text() == text(Str::SecCollections) && left[0]->y() < left[1]->y() && left[1]->y() < left[2]->y() && left[2]->y() < left[3]->y();
    };
    check("headers", panel_in(lang));
    {   // dev_rows (plan 13 task 5, P13-R10): the two development-time rows follow the stock: Double-X on 2302 shows five and two or
        // more chips (the middle one marked, the one in effect on), a colour film or Tri-X hides its row; a press is one change
        Panel& panel = w.adjustments();
        const RenderSettings was = panel.settings();
        const auto row_chips = [&](const char* id) {
            std::vector<Chip*> shown;
            if (QWidget* r = panel.control_widget(id); r && !r->isHidden())
                for (QToolButton* b : r->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                    if (auto* c = dynamic_cast<Chip*>(b); c && !c->isHidden()) shown.push_back(c);
            return shown;
        };
        RenderSettings s = was;
        s.film = "kodak_doublex";
        s.print = "kodak_2302";
        panel.set_settings(s);
        std::vector<Chip*> film = row_chips("film_development_time");
        std::string texts;
        for (const Chip* c : film) texts += c->text().toStdString() + " ";
        bool ok = film.size() == 5 && texts == "4 5 6.5 9 12 " && film[2]->on() && film[2]->rest() && !film[3]->on() &&
                  row_chips("print_development_time").size() >= 2 && panel.shows(s);
        int changes = 0;
        RenderSettings got;
        std::string control;
        const auto was_on_change = panel.on_change;
        panel.on_change = [&](const RenderSettings& next, const Change& c) { ++changes, got = next, control = std::string(c.control); };
        film[4]->click();   // 12 min
        ok = ok && changes == 1 && got.film_development_time == 12.0 && control == "film_development_time" && panel.shows(got);
        row_chips("film_development_time")[4]->click();   // already on: nothing
        ok = ok && changes == 1;
        panel.on_change = was_on_change;
        s.film = "kodak_trix";
        panel.set_settings(s);
        ok = ok && row_chips("film_development_time").empty();
        s.film = "kodak_portra_400";
        s.print = "kodak_portra_endura";
        panel.set_settings(s);
        ok = ok && row_chips("film_development_time").empty() && row_chips("print_development_time").empty() && panel.shows(s);
        panel.set_settings(was);
        QCoreApplication::processEvents();   // the rows hidden again are laid out before the geometry checks below
        check("dev_rows", ok, ok ? "ok" : texts);
    }
    {   // film_none (film None, P-N3, P-N7): with no film the film-only rows and sections are off (their values kept), the paper cards
        // are hidden, the film box and the film cards begin with None; choosing a film turns them on, None again off; each pick is one change
        Panel& panel = w.adjustments();
        const RenderSettings was = panel.settings();
        std::string bad;
        const auto on = [&](const char* id) {
            QWidget* r = panel.control_widget(id);
            if (!r) bad += std::string(id) + ":missing ";
            return r && r->isEnabled();
        };
        const char* const film_only[] = {"film_exposure_ev", "camera_filter", "scene_curve", "film_development_time", "print",
                                         "print_development_time", "scan_film", "dir_couplers_active", "dir_couplers_amount",
                                         "dir_gamma_r_to_g", "dir_diffusion_size_um", "print_exposure", "y_filter_shift",
                                         "grain_active", "grain_rms_scale", "mist_active", "mist_strength", "halation_active",
                                         "halation_amount", "film_format_mm"};
        const char* const always[] = {"film", "exposure_ev", "edit_brightness", "edit_clarity", "tone_curve", "edit_hsl_red_hue",
                                      "edit_grade_shadows"};
        const auto check_state = [&](bool film, const char* when) {
            for (const char* id : film_only)
                if (on(id) != film) bad += std::string(id) + (film ? ":off@" : ":on@") + when + " ";
            for (const char* id : always)
                if (!on(id)) bad += std::string(id) + ":off@" + when + " ";
            if (panel.paper_cards()->isHidden() == film) bad += std::string("paper_cards@") + when + " ";
        };
        RenderSettings none = app_default_settings();
        none.grain_rms_scale = 2.0;   // values stay while the row is off
        panel.set_settings(none);
        check_state(false, "none");
        CardStrip* const cards = panel.film_cards();
        auto* box = static_cast<QComboBox*>(panel.control_widget("film"));
        if (cards->size() != panel.profiles().films.size() + 1 || !cards->item(0).stock.empty() || !cards->index_of("") ||
            *cards->index_of("") != 0 || cards->current() != "" || box->count() != int(panel.profiles().films.size()) + 1 ||
            box->currentIndex() != 0 || box->itemText(0) != qs(tr(Str::FilmNone)) || !panel.shows(none))
            bad += "none_list ";
        if (static_cast<SliderRow*>(panel.control_widget("grain_rms_scale"))->value() != 2.0) bad += "value_kept ";
        int changes = 0;
        RenderSettings got;
        const auto was_on_change = panel.on_change;
        panel.on_change = [&](const RenderSettings& next, const Change&) { ++changes, got = next; };
        int doublex = -1;
        for (size_t i = 0; i < panel.profiles().films.size(); ++i)
            if (panel.profiles().films[i].stock == "kodak_doublex") doublex = int(i) + 1;
        if (doublex < 0) {
            bad += "no_doublex ";
        } else {
            box->activated(doublex);   // None -> a B&W film: one change, the B&W paper (P13-R5)
            if (changes != 1 || got.film != "kodak_doublex" || got.print != "kodak_2302" || !panel.shows(got)) bad += "pick_film ";
            check_state(true, "film");
            box->activated(0);
            if (changes != 2 || got.has_film() || got.scan_film || !panel.shows(got)) bad += "pick_none ";
            check_state(false, "none_again");
            cards->on_pick("kodak_portra_400");   // a card
            if (changes != 3 || got.film != "kodak_portra_400") bad += "card_film ";
            cards->on_pick("");   // the None card
            if (changes != 4 || got.has_film() || got.film_development_time || got.print_development_time) bad += "card_none ";
            cards->on_pick("");   // None again: no change
            if (changes != 4) bad += "none_twice ";
        }
        panel.on_change = was_on_change;
        panel.set_settings(was);
        QCoreApplication::processEvents();
        check("film_none", bad.empty(), bad.empty() ? "ok" : bad);
    }
    check("history", w.history_list()->rows() == 0, "rows=" + std::to_string(w.history_list()->rows()));   // no photo
    // history_fold (Task 6 fix round 1): a press and release on the History header hides its list, a second shows it.
    {
        const auto heads = headers_in(w.left_panel());
        const auto press = [&](const SectionHeader* h) {
            for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                auto* to = const_cast<SectionHeader*>(h);
                const std::unique_ptr<QMouseEvent> e(mouse(to, t, QRectF(to->rect()).center()));
                QCoreApplication::sendEvent(to, e.get());
            }
        };
        bool ok = heads.size() == 4 && w.history_list()->isVisible();   // plan 14c: the History is the third header
        if (ok) press(heads[2]);
        ok = ok && !w.history_list()->isVisible() && !heads[2]->open();
        if (heads.size() == 4) press(heads[2]);
        check("history_fold", ok && w.history_list()->isVisible() && heads[2]->open());
    }
    // exposure (P8-R24): the right panel has no auto exposure: no such control and no check box between the Exposure
    // header and the next. Pre-flight F30: a panel change before any photo (exposure_ev's Up key) leaves the window's
    // settings without it, as the panel starts from them; a double-click on the track puts exposure_ev back to 0.
    {
        Panel& panel = w.adjustments();
        const auto heads = headers_in(w.right_panel());
        const auto y_of = [&](const QWidget* x) { return x->mapTo(&w, QPoint(0, 0)).y(); };
        const size_t at = section_index(Str::SecExposure);   // plan 15c, 20, 21: Crop, Lens and Transform stand above it
        bool box = heads.size() < at + 2;
        for (const QCheckBox* b : panel.findChildren<QCheckBox*>())
            box = box || (y_of(b) > y_of(heads[at]) && y_of(b) < y_of(heads[at + 1]));
        SliderRow* ev = panel.slider("exposure_ev");
        QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
        QCoreApplication::sendEvent(ev, &up);
        const bool off = w.settings().exposure_ev != 0 && !w.settings().auto_exposure;
        const std::unique_ptr<QMouseEvent> reset(mouse(ev, QEvent::MouseButtonDblClick, ev->point_at(0.5)));
        QCoreApplication::sendEvent(ev, reset.get());
        check("exposure", panel.control_widget("auto_exposure") == nullptr && !box && off &&
                              w.settings().exposure_ev == 0 && !w.settings().auto_exposure,
              box ? "check_box" : "ok");
    }
    // P9-R25 (owner 2026-11-18, the Figma app design; docs/superpowers/specs/2026-11-18-otaru-figma-app-design.md): a
    // Figma number N is N physical px at 150 %, N / 1.5 logical px. Each check below names its failed parts.
    // A drawn pixel c within `tolerance` of rgb in every channel.
    const auto within = [](QRgb c, uint32_t rgb, int tolerance) {
        const QColor t = QColor(QRgb(rgb));
        return std::abs(qRed(c) - t.red()) <= tolerance && std::abs(qGreen(c) - t.green()) <= tolerance &&
               std::abs(qBlue(c) - t.blue()) <= tolerance;
    };
    // figma_menu (spec 7): the menu bar 28 high; at its left the app name (ProjectLabel, the corner QLabel, not a menu)
    // from 38; each menu title's text (its action rect's middle less half its advance in the bar's font) 36 after the
    // name's text, the next 16 after the one before (within 1); the bar's font Pretendard Light (OTARU's file, OS/2
    // 300; QFontInfo too) at 13, tracked kDesignTracking %; its Window and ButtonText the menu bar's tokens (theme
    // checks them in both themes).
    {
        using namespace theme;
        QMenuBar* menu = w.menuBar();
        const auto* name = dynamic_cast<const QLabel*>(menu->cornerWidget(Qt::TopLeftCorner));
        const QFont f = menu->font();
        const QFontMetricsF m(f);
        std::string bad;
        const auto part = [&](const std::string& what, bool good) {
            if (!good) bad += (bad.empty() ? "" : ",") + what;
        };
        part("height", menu->height() == 28);
        const double name_x = name ? name->x() + name->contentsRect().left() : -1;
        part("name", name && name->text() == qs(tr(Str::ProjectLabel)) && std::abs(name_x - 38) <= 0.5);
        double end = name_x + m.horizontalAdvance(qs(tr(Str::ProjectLabel))), gap = 36;
        for (const QAction* a : bar) {
            const QString t = QString(a->text()).remove(u'&');
            const double left = QRectF(menu->actionGeometry(const_cast<QAction*>(a))).center().x() -
                                m.horizontalAdvance(t) / 2;
            if (std::abs(left - (end + gap)) > 1)
                part("place:" + t.toStdString() + "=" + QString::number(left - end, 'f', 2).toStdString(), false);
            end = left + m.horizontalAdvance(t);
            gap = 16;
        }
        const QFontInfo info(f);
        part("font", drawn_with(f, QStringLiteral("File Edit")) == "Pretendard/300;" &&
                         info.family() == QStringLiteral("Pretendard") && (kMac || info.weight() == 300) &&
                         info.pixelSize() == 13 && f.letterSpacingType() == QFont::PercentageSpacing &&
                         f.letterSpacing() == kDesignTracking);
        part("palette", menu->palette().color(QPalette::Window) == style::colour(style::ui().menu_bar) &&
                            menu->palette().color(QPalette::ButtonText) == style::colour(style::ui().menu_text));
        check("figma_menu", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // figma_mode (spec 8): Library | Develop 166 x 28, render()ed at dpr 1.5 (the Figma's px) over the bar's panel: in
    // Develop the pill 113.75 x 37.42 (within 1 device px) 3.03 from the right end (its edges on its middle row where
    // the pixels turn half pill over the track, its height the pill's share summed down a column of its straight part
    // clear of the word); a pixel of the rest of the track (in its rounded left end) mode_track; in Library the pill
    // 3.03 from the left end;
    // the chosen word's ink mode_on on the pill and the other's mode_off on the track, each within 8 per channel of the
    // same word drawn by text_sample in text_font() on that ground (as type_levels), centred on the pill and on the
    // rest of the track.
    {
        using namespace theme;
        const double dpr = 1.5;
        const Colours& u = style::ui();
        std::string bad;
        const auto part = [&](const std::string& what, bool good) {
            if (!good) bad += (bad.empty() ? "" : ",") + what;
        };
        const auto image = [&] {
            QImage img(qRound(modes->width() * dpr), qRound(modes->height() * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(style::colour(u.panel));
            modes->render(&img);
            return img;
        };
        const int track_g = qGreen(QColor(QRgb(u.mode_track)).rgb()), pill_g = qGreen(QColor(QRgb(u.mode_pill)).rgb());
        const auto cover = [&](const QImage& img, int x, int y) {   // the pill's share of a pixel over the track
            return std::clamp(double(qGreen(img.pixel(x, y)) - track_g) / (pill_g - track_g), 0.0, 1.0);
        };
        // From `from` by `step` along the middle row to the first pixel at least half pill: the edge in device px.
        const auto edge = [&](const QImage& img, int from, int step) {
            for (int x = from; x >= 0 && x < img.width(); x += step)
                if (const double c = cover(img, x, img.height() / 2); c >= 0.5) return step > 0 ? x + 1 - c : x + c;
            return -1.0;
        };
        // Word i's ink in `span` (logical) of img against the same word drawn centred on `middle`, on the ground at the
        // span's left.
        const auto word = [&](const QImage& img, int i, QRectF span, double middle, uint32_t token, const char* what) {
            const QRect box(QPoint(int(std::ceil(span.left() * dpr)), int(std::ceil(span.top() * dpr))),
                            QPoint(int(std::floor(span.right() * dpr)) - 1, int(std::floor(span.bottom() * dpr)) - 1));
            const QRgb ground = img.pixel(box.left(), box.center().y());
            const QString t = modes->text(i);
            const double x = (middle - QFontMetricsF(modes->text_font()).horizontalAdvance(t) / 2) * dpr;
            const QImage ref = text_sample(modes->text_font(), t, dpr, QPointF(x - std::round(x), 0), false,
                                           QColor(ground), style::colour(token), false, true);
            const Ink ink = ink_of(img, box, ground), want = ink_of(ref, ref.rect(), ground);
            part(std::string(what) + "=" + QColor(ink.colour).name().toStdString() + "/" +
                     QColor(want.colour).name().toStdString(),
                 ink.rows > 0 && within(ink.colour, want.colour, 8));
        };
        part("size", modes->width() == 166 && modes->height() == 28);
        const double pill_w = kModePillWidth * dpr, pill_h = kModePill * dpr, end = kModePillEnd * dpr;
        const double pill_left = modes->width() - kModePillEnd - kModePillWidth;
        const QImage develop = image();
        const double left = edge(develop, int(modes->cell(1).left() * dpr), 1),
                     right = edge(develop, develop.width() - 1, -1);
        const int column = int((pill_left + kModePill / 2 + 1) * dpr);   // the pill's straight part, before its word
        double height = 0;
        for (int y = 0; y < develop.height(); ++y) height += cover(develop, column, y);
        part("pill=" + QString::number(right - left, 'f', 2).toStdString() + "x" +
                 QString::number(height, 'f', 2).toStdString(),
             std::abs(right - left - pill_w) <= 1 && std::abs(height - pill_h) <= 1);
        part("pill_end=" + QString::number(develop.width() - right, 'f', 2).toStdString(),
             std::abs(develop.width() - right - end) <= 1);
        part("track", develop.pixel(int(kModeTrack / 4.0 * dpr), develop.height() / 2) ==
                          QColor(QRgb(u.mode_track)).rgb());
        word(develop, 1, QRectF(pill_left + kModePill / 2, 3, kModePillWidth - kModePill, modes->height() - 6),
             pill_left + kModePillWidth / 2, u.mode_on, "on");
        word(develop, 0, QRectF(kModeTrack / 2.0, 3, pill_left - 1 - kModeTrack / 2.0, modes->height() - 6),
             (kModePillEnd + pill_left) / 2, u.mode_off, "off");
        w.action(Act::Loupe)->trigger();
        const QImage library = image();
        w.action(Act::Develop)->trigger();
        const double l_left = edge(library, 0, 1), l_right = edge(library, int(modes->cell(0).right() * dpr) - 1, -1);
        part("library_end=" + QString::number(l_left, 'f', 2).toStdString(),
             std::abs(l_left - end) <= 1 && std::abs(l_right - l_left - pill_w) <= 1);
        check("figma_mode", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // figma_panel (spec 6, 9-13): the right card 318 wide; its section headers 30 high, the left card's 31 (as before);
    // exposure_ev's row 20 high, its track from 102 and 133.67 long, its value box (242.67, 2.67, 43.33, 14.67) (within
    // 0.01); each section's first row's middle 47 below its header's top, neighbouring slider rows 20 apart; the WB
    // chips' row 27 high, their middle the track's (within 0.5), 11 apart, 16 high; film's, print's,
    // film_format_mm's and mist_family's choice boxes from 102 to 278 in their row, 14 high, their drawn box 13.65 high
    // (20.48 device px at dpr 1.5, within 1); scan_film's switch at 102; grain_active's, mist_active's and
    // halation_active's switch in its section's header, ending at 278, centred down it (within 0.5), and (fix round 1,
    // review minor 4) as high as the header: its press area, the capsule drawn in its middle.
    {
        using namespace theme;
        Panel& panel = w.adjustments();
        QWidget* right = w.right_panel();
        std::string bad;
        const auto part = [&](const std::string& what, bool good) {
            if (!good) bad += (bad.empty() ? "" : ",") + what;
        };
        const auto nearly = [](double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; };
        part("card", right->width() == 318);
        const std::vector<const SectionHeader*> heads = headers_in(right);
        bool heights = heads.size() == panel_sections().size();
        for (const SectionHeader* h : heads) heights = heights && h->height() == 30;
        for (const SectionHeader* h : headers_in(w.left_panel())) heights = heights && h->height() == 31;
        part("headers", heights);
        const SliderRow* ev = panel.slider("exposure_ev");
        const QRectF t = ev->track_rect(), v = ev->value_rect();
        part("row", ev->height() == 20 && nearly(t.left(), 102, 0.01) && nearly(t.width(), 133.67, 0.01) &&
                        nearly(v.left(), 242.67, 0.01) && nearly(v.top(), 2.67, 0.01) &&
                        nearly(v.width(), 43.33, 0.01) && nearly(v.height(), 14.67, 0.01));
        const auto y_in = [&](const QWidget* x) { return x->mapTo(right, QPoint(0, 0)).y(); };
        for (size_t i = 0; i < panel_sections().size() && heights; ++i) {
            const QWidget* above = nullptr;
            for (const Control& c : panel_sections()[i].controls) {
                if (c.label == Str::On || c.advanced) continue;   // the DIR fold's rows: dir_fold
                if (c.type == ControlType::Curve) {   // P11-R6: the editor right under the header's body pad
                    part("curve_top:" + std::string(c.id),
                         y_in(panel.control_widget(c.id)) - y_in(heads[i]) == theme::kSectionHead + theme::kBodyTop);
                    continue;
                }
                const QWidget* x = panel.control_widget(c.id);
                const QWidget* row =
                    c.type == ControlType::Choice || c.type == ControlType::Toggle ? x->parentWidget() : x;
                if (row->isHidden()) continue;   // plan 17 (P17-R7): a picture file's two relative rows, hidden until one is open
                // plan 12 task 10: Color Mixer's rows sit under its tab row and Color Grading's under its view row and
                // wheels (HslPanel, GradingPanel place them; their own tests hold the geometry): there the first row
                // only has to be under the header, and a pitch of 20 holds within one container's visible rows
                const bool composite = panel_sections()[i].title == Str::SecColorMixer ||
                                       panel_sections()[i].title == Str::SecColorGrading || panel_sections()[i].title == Str::SecCrop ||   // plan 15c: CropPanel places its own
                                       panel_sections()[i].title == Str::SecLens ||   // plan 20 task 5: the profile's info line sits above its first row
                                       panel_sections()[i].title == Str::SecTransform;   // plan 21 task 4: its first row is Upright's chip row (27 high, not a slider's 20)
                if (!above)
                    part("first:" + std::string(c.id) + "@" + std::to_string(int(y_in(row) + row->height() / 2.0 - y_in(heads[i]))),
                         composite ? y_in(row) >= y_in(heads[i]) + theme::kSectionHead
                                   : y_in(row) + row->height() / 2.0 - y_in(heads[i]) == 47);
                if (above && c.type == ControlType::Slider && dynamic_cast<const SliderRow*>(above) && c.id != "scene_nr_luminance" &&   // plan 18: Grain's Noise Reduction fold header sits between it and Blur
                    (!composite || (above->parentWidget() == row->parentWidget() && row->isVisible() && above->isVisible())))
                    part("pitch:" + std::string(c.id), y_in(row) - y_in(above) == 20);
                above = row;
            }
        }
        if (chips.size() == 3) {
            const QWidget* line = chips[0]->parentWidget();
            const double middle = (chips[0]->x() + chips[2]->x() + chips[2]->width()) / 2.0,
                         track = panel.slider("wb_tint")->track_rect().center().x();
            bool ok = line->height() == 27 && nearly(middle, track, 0.5) &&
                      chips[1]->x() - (chips[0]->x() + chips[0]->width()) == 11 &&
                      chips[2]->x() - (chips[1]->x() + chips[1]->width()) == 11;
            for (const Chip* c : chips) ok = ok && c->height() == 16;
            part("chips=" + QString::number(middle - track, 'f', 2).toStdString(), ok);
        } else {
            part("chips", false);
        }
        for (const char* id : {"film", "print", "film_format_mm", "mist_family"}) {
            QWidget* box = panel.control_widget(id);
            const double dpr = 1.5;
            QImage img(qRound(box->width() * dpr), qRound(box->height() * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(style::colour(style::ui().panel));
            box->render(&img);
            int rows = 0;   // in a column inside its left pad, before the text
            for (int y = 0; y < img.height(); ++y) rows += img.pixel(3, y) == QColor(QRgb(style::ui().control)).rgb();
            part("choice:" + std::string(id) + "=" + std::to_string(rows),
                 dynamic_cast<const ChoiceBox*>(box) && box->x() == 102 && box->x() + box->width() == 278 &&
                     box->height() == 14 && std::abs(rows - kComboHeight * dpr) <= 1);
        }
        part("scan_film", panel.control_widget("scan_film")->x() == 102);
        for (const auto& [id, i] : {std::pair{"grain_active", section_index(Str::SecGrain)},
                                    std::pair{"mist_active", section_index(Str::SecMist)},
                                    std::pair{"halation_active", section_index(Str::SecHalation)}}) {
            const QWidget* sw = panel.control_widget(id);
            part(std::string("head_switch:") + id,
                 i < heads.size() && dynamic_cast<const Switch*>(sw) && sw->parentWidget() == heads[i] &&
                     sw->x() + sw->width() == 278 && sw->height() == heads[i]->height() &&
                     nearly(sw->y() + sw->height() / 2.0, heads[i]->height() / 2.0, 0.5));
        }
        check("figma_panel", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // figma_ink (spec 4): drawn colours at dpr 1.5 (the right card render()ed with the part scrolled into view, the WB
    // rows on for it: a photo's as-shot light set on the panel, then none again), each pixel away from antialiasing,
    // within 2 per channel: the panel; exposure_ev's bar 15 from its dot, the dot's ring and its centre pixel (the bar
    // through the hole); exposure_ev's value box inside and its edge (the box's first device row); grain_active's
    // header switch (on) and its knob; scan_film's switch (off) and its knob; film's choice box; the Daylight chip
    // (off); the menu bar. In Dark Gray the Figma's colours, in Light Gray the spec's Light Gray column (the switches
    // the same). Then the first theme and the panel at its top again.
    {
        using namespace theme;
        const double dpr = 1.5;
        Panel& panel = w.adjustments();
        QWidget* right = w.right_panel();
        std::string bad;
        const ThemeName first = style::current_theme();
        panel.set_photo(Vec2{0.3127, 0.3290});
        const auto ink_in = [&](ThemeName t, const std::array<uint32_t, 13>& want) {
            w.action(t == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->trigger();
            settle(50);
            const auto card = [&](QWidget* shown) {
                panel.ensureWidgetVisible(shown, 0, 0);
                QImage img(qRound(right->width() * dpr), qRound(right->height() * dpr), QImage::Format_RGB32);
                img.setDevicePixelRatio(dpr);
                img.fill(style::colour(style::ui().background));
                right->render(&img);
                return img;
            };
            const auto at = [&](const QImage& img, const QWidget* in, QPointF p) {   // p logical in `in`
                const QPointF q = QPointF(in->mapTo(right, QPoint(0, 0))) + p;
                return img.pixel(int(std::floor(q.x() * dpr)), int(std::floor(q.y() * dpr)));
            };
            SliderRow* ev = panel.slider("exposure_ev");
            QWidget *grain = panel.control_widget("grain_active"), *scan = panel.control_widget("scan_film"),
                    *film = panel.control_widget("film"), *chip = const_cast<Chip*>(chips.at(1));
            const QPointF dot = ev->point_at(slider_t(ev->control(), ev->value()));
            const QRectF box = ev->value_rect();
            const double knob = kSwitchKnobEnd + kSwitchKnob / 2;
            std::vector<std::pair<const char*, QRgb>> got;
            const QImage top = card(ev);   // each image's points read before the panel scrolls again
            const QPoint ev_at = ev->mapTo(right, QPoint(0, 0));
            got = {{"panel", at(top, ev, {4, ev->height() / 2.0})},
                   {"bar", at(top, ev, {dot.x() + 15, dot.y()})},
                   {"dot", at(top, ev, {dot.x() + 2.67, dot.y()})},
                   {"hole", at(top, ev, dot)},
                   {"box", at(top, ev, {box.left() + 3, box.center().y()})},
                   {"edge", top.pixel(int(std::floor((ev_at.x() + box.left() + 3) * dpr)),
                                      int(std::round((ev_at.y() + box.top()) * dpr)))},
                   {"choice", 0}};
            // P11-R6: the Scene Curve section pushes the film box below the first card; its own card
            const QImage film_img = card(film);
            got.back().second = at(film_img, film, {2, film->height() / 2.0});
            const QImage grain_img = card(grain);
            got.push_back({"grain_on", at(grain_img, grain, {3, grain->height() / 2.0})});
            got.push_back({"grain_knob", at(grain_img, grain, {kSwitchWidth - knob, grain->height() / 2.0})});
            const QImage scan_img = card(scan);
            got.push_back({"scan_off", at(scan_img, scan, {kSwitchWidth - 4, scan->height() / 2.0})});
            got.push_back({"scan_knob", at(scan_img, scan, {knob, scan->height() / 2.0})});
            const QImage chip_img = card(chip);
            got.push_back({"chip", at(chip_img, chip, {3, chip->height() / 2.0})});
            QImage menu_img(qRound(w.menuBar()->width() * dpr), qRound(w.menuBar()->height() * dpr),
                            QImage::Format_RGB32);
            menu_img.setDevicePixelRatio(dpr);
            menu_img.fill(style::colour(style::ui().background));
            w.menuBar()->render(&menu_img);
            got.push_back({"menu", menu_img.pixel(menu_img.width() - 8, menu_img.height() / 2)});
            const std::string name = t == ThemeName::LightGray ? "@light" : "@dark";
            for (size_t i = 0; i < got.size() && i < want.size(); ++i)
                if (!within(got[i].second, want[i], 2))
                    bad += std::string(bad.empty() ? "" : ",") + got[i].first + "=" +
                           QColor(got[i].second).name().toStdString() + name;
            panel.verticalScrollBar()->setValue(0);
        };
        // panel, bar, dot, hole, box, edge, choice, grain_on, grain_knob, scan_off, scan_knob, chip, menu
        ink_in(ThemeName::DarkGray, {0x282828, 0x474747, 0xB0B0B0, 0x474747, 0x1B1B1B, 0x303030, 0x3F3F3F, 0x0AC074,
                                     0x272727, 0x121212, 0x474747, 0x3F3F3F, 0x282828});
        ink_in(ThemeName::LightGray, {0xC2C2C2, 0xA9A9A9, 0xFFFFFF, 0xA9A9A9, 0xAFAFAF, 0xAFAFAF, 0xAFAFAF, 0x0AC074,
                                      0x272727, 0x121212, 0x474747, 0xAFAFAF, 0xCCCCCC});
        w.action(first == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->trigger();
        panel.set_photo(std::nullopt);
        settle(50);
        check("figma_ink", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // ui_colour (P9-R28): grain_active's header switch (on) render()ed in the right card at dpr 1.5, its capsule's
    // middle and the panel 2 px above the capsule, with style::set_ui_monitor of: the LG Ultra HD's primaries (the
    // research's numbers) -> #5CBD78 within 1 (Figma's), the panel as it is; OTARU's sRGB profile's (icc_srgb_v2) ->
    // no conversion at all (the identity snap): #0AC074 and a 32-level grid of colours bit-exact through style::colour;
    // none -> #0AC074. ui_follow: w.follow_monitor() on this window's monitor (the real app's wiring): the capsule is
    // to_monitor(#0AC074, ui_matrix(primaries)) within 1 when the monitor is in Windows' plain mode (Sdr) and its
    // profile has primaries, else #0AC074; the value read is shown; the grid holds the film strip's LUT (P9-R15, Task
    // 7b review M4; "lut" when the monitor gave one). Both end with none again (the window's colours made again through
    // its theme action, both LUTs none) and a photo's as-shot light set on the panel meanwhile, as figma_ink.
    {
        using namespace theme;
        const double dpr = 1.5;
        Panel& panel = w.adjustments();
        QWidget* right = w.right_panel();
        QWidget* grain = panel.control_widget("grain_active");
        const auto* on = qobject_cast<const QCheckBox*>(grain);
        panel.set_photo(Vec2{0.3127, 0.3290});
        const auto read = [&] {   // {the capsule's middle, the panel above it} as drawn now
            panel.ensureWidgetVisible(grain, 0, 0);
            QImage img(qRound(right->width() * dpr), qRound(right->height() * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(Qt::black);
            right->render(&img);
            const auto at = [&](QPointF p) {
                const QPointF q = QPointF(grain->mapTo(right, QPoint(0, 0))) + p;
                return img.pixel(int(std::floor(q.x() * dpr)), int(std::floor(q.y() * dpr))) & 0xFFFFFFu;
            };
            return std::pair{at({kSwitchWidth / 2, grain->height() / 2.0}),
                             at({kSwitchWidth / 2, (grain->height() - kSwitchHeight) / 2 - 2})};
        };
        const auto hex = [](uint32_t c) { return QColor(QRgb(c)).name().toStdString(); };
        std::string bad;
        const auto expect = [&](const char* what, std::pair<uint32_t, uint32_t> got, uint32_t capsule) {
            if (!within(got.first, capsule, 1) || got.second != style::ui().panel)
                bad += std::string(bad.empty() ? "" : ",") + what + "=" + hex(got.first) + "/" + hex(got.second);
        };
        const Mat3 lg{{{{0.5353, 0.2851, 0.1439}, {0.2447, 0.6924, 0.0629}, {0.0041, 0.0666, 0.7543}}}};
        style::set_ui_monitor(lg);
        expect("lg", read(), 0x5CBD78);
        style::set_ui_monitor(display::icc_primaries(icc_srgb_v2()));
        const std::pair<uint32_t, uint32_t> srgb = read();
        if (srgb.first != kSwitchOn) bad += std::string(bad.empty() ? "" : ",") + "srgb=" + hex(srgb.first);
        int moved = 0;   // grid colours style::colour changed
        for (int r = 0; r < 32; ++r)
            for (int g = 0; g < 32; ++g)
                for (int b = 0; b < 32; ++b) {
                    const auto level = [](int i) { return uint32_t(std::lround(i * 255 / 31.0)); };
                    const uint32_t c = level(r) << 16 | level(g) << 8 | level(b);
                    moved += style::colour(c).rgb() != (0xFF000000u | c);
                }
        if (moved) bad += std::string(bad.empty() ? "" : ",") + "srgb_grid=" + std::to_string(moved);
        style::set_ui_monitor(std::nullopt);
        expect("none", read(), kSwitchOn);
        check("ui_colour", bad.empty() && on && on->isChecked(), bad.empty() ? "ok" : bad);

        // ui_follow: what follow_monitor should find, worked out here from the same monitor
        const display::MonitorInfo m = display::monitor_info(uintptr_t(w.winId()));
        std::optional<Mat3> primaries;
        if (m.mode == display::ColorMode::Sdr && !m.profile.empty()) {
            std::ifstream in(m.profile, std::ios::binary);
            const std::vector<uint8_t> icc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            primaries = display::icc_primaries(icc);
        }
        const uint32_t want = primaries ? display::to_monitor(kSwitchOn, display::ui_matrix(*primaries)) : kSwitchOn;
        w.follow_monitor();
        const std::pair<uint32_t, uint32_t> live = read();
        // P9-R15 (Task 7b review M4): the grid's thumbnails go through the strip's LUT
        const bool grid_lut = w.grid()->lut() == w.filmstrip()->lut();
        const char* lut_held = w.filmstrip()->lut() ? "lut" : "no_lut";
        style::set_ui_monitor(std::nullopt);
        w.filmstrip()->set_lut(nullptr);
        w.grid()->set_lut(nullptr);
        w.action(style::current_theme() == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->trigger();
        w.scope_card()->refresh_wave();
        panel.set_photo(std::nullopt);
        panel.verticalScrollBar()->setValue(0);
        settle(50);
        check("ui_follow", within(live.first, want, 1) && live.second == style::ui().panel && grid_lut,
              hex(live.first) + "/want" + hex(want) + (primaries ? "" : "(none)") + "," + lut_held +
                  (grid_lut ? "" : ",grid_lut"));

        // wave_colour (fix round 1, M1 and M2): the scopes card in Waveform RGB with a made-up count (each cell a
        // pseudo-random 0 .. 99 of a 640 x 427 sample grid: many values, the memo's worst case). With
        // set_ui_monitor(LG), refresh_wave makes every pixel to_monitor(the one made with none, ui_matrix(LG)), and
        // there is trace (not kWaveGround alone). The line shows refresh_wave's time with none and with LG (ms, one
        // call each). Then none, and the card's scope, mode and data as they were.
        ScopeCard* card = w.scope_card();
        const ScopeKind kind = card->scope();
        const WaveMode mode = card->wave_mode();
        const ScopeData kept = card->data();
        ScopeData d;
        d.pass = display::ScopePass::WaveRgb;
        d.sw = 640, d.sh = 427, d.samples = d.sw * d.sh;
        d.counts.resize(display::scope_size(d.pass));
        uint32_t seed = 12345;
        for (uint32_t& v : d.counts) {
            seed = seed * 1664525u + 1013904223u;
            v = (seed >> 16) % 100;
        }
        card->set_scope(ScopeKind::Waveform, WaveMode::Rgb);
        card->set_data(d);
        const auto timed = [&] {
            const auto t0 = std::chrono::steady_clock::now();
            card->refresh_wave();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        };
        const double none_ms = timed();
        const QImage plain = card->wave_image().copy();
        style::set_ui_monitor(lg);
        const double lg_ms = timed();
        const QImage turned = card->wave_image().copy();
        style::set_ui_monitor(std::nullopt);
        card->set_scope(kind, mode);
        card->set_data(kept);
        const Mat3 to_lg = display::ui_matrix(lg);
        int wrong = 0, trace = 0;
        if (!plain.isNull() && plain.size() == turned.size())
            for (int y = 0; y < plain.height(); ++y)
                for (int x = 0; x < plain.width(); ++x) {
                    const uint32_t was = plain.pixel(x, y) & 0xFFFFFFu;
                    trace += was != kWaveGround;
                    wrong += turned.pixel(x, y) != (0xFF000000u | display::to_monitor(was, to_lg));
                }
        char times[64];
        std::snprintf(times, sizeof times, ",none_ms=%.2f,lg_ms=%.2f", none_ms, lg_ms);
        check("wave_colour", !plain.isNull() && plain.size() == turned.size() && wrong == 0 && trace > 0,
              "wrong=" + std::to_string(wrong) + ",trace=" + std::to_string(trace) + times);
    }
    // app_icon (the owner's icon, 2026-11-19): main() set the window icon with every size (16 and 256 among them), the
    // 32 px one has an opaque centre, and the exe carries the IDI_ICON1 resource.
    {
        const QIcon icon = QApplication::windowIcon();
        const QList<QSize> sizes = icon.availableSizes();
        const QImage img32 = icon.pixmap(32, 32).toImage();
        const bool centre = !img32.isNull() && qAlpha(img32.pixel(16, 16)) > 0;
        check("app_icon", !icon.isNull() && sizes.contains(QSize(16, 16)) && sizes.contains(QSize(256, 256)) && centre && exe_has_icon(),
              "sizes=" + std::to_string(sizes.size()) + ",centre=" + std::to_string(centre) + ",exe=" + std::to_string(exe_has_icon()));
    }
    // figma_fonts (spec 5), in English and in Korean (Settings' actions; then this run's language): the fonts the
    // right card's parts draw with, each OTARU's own file (drawn_with: family / OS/2 weight of what a line is drawn
    // with), at its size (QFontInfo), tracked kDesignTracking %: in English the slider names and values Martian Mono
    // Light 8, the section titles Martian Mono Regular 9, the choice boxes', chips' and scan_film's words Martian Mono
    // Light 7, Library | Develop Martian Mono Regular 9, the choice names Martian Mono Light 8; in Korean the same
    // places Pretendard Regular at the same sizes, the value box's figures tabular (tnum; Korean only). Both: the menu
    // bar Pretendard Light 13; the left card's headers as before, Pretendard Regular 14.
    {
        using namespace theme;
        Panel& panel = w.adjustments();
        const Lang config_was = w.config_language;
        const std::vector<const SectionHeader*> heads = headers_in(w.right_panel()), left = headers_in(w.left_panel());
        const SliderRow* ev = panel.slider("exposure_ev");
        const auto* film = dynamic_cast<const ChoiceBox*>(panel.control_widget("film"));
        const QWidget* scan = panel.control_widget("scan_film");
        const QLabel* film_name = film ? film->parentWidget()->findChild<QLabel*>(QString(), Qt::FindDirectChildrenOnly)
                                       : nullptr;
        std::string bad;
        for (const Lang l : {Lang::En, Lang::Ko}) {
            w.action(l == Lang::Ko ? Act::LangKo : Act::LangEn)->trigger();
            const bool en = l == Lang::En;
            const auto is = [&](const char* what, const QFont& f, bool mono, int weight, int px, bool tracked = true) {
                const std::string face =
                    std::string(mono ? "Martian Mono" : "Pretendard") + "/" + std::to_string(weight) + ";";
                const std::string drawn = drawn_with(f, QStringLiteral("Exposure 0.25"));
                const bool spacing =
                    f.letterSpacingType() == QFont::PercentageSpacing && f.letterSpacing() == kDesignTracking;
                if (drawn != face || QFontInfo(f).pixelSize() != px || (tracked && !spacing))
                    bad += std::string(bad.empty() ? "" : ",") + what + "=" + drawn +
                           std::to_string(QFontInfo(f).pixelSize()) + (en ? "@en" : "@ko");
            };
            if (heads.empty() || left.empty() || !film || !scan || !film_name || chips.empty()) {
                bad += "widgets";
                break;
            }
            is("name", ev->name_font(), en, en ? 300 : 400, kPanelFont);
            is("value", ev->value_font(), en, en ? 300 : 400, kPanelFont);
            is("title", heads[0]->title_font(), en, 400, kPanelTitleFont);
            is("choice", film->text_font(), en, en ? 300 : 400, kSmallFont);
            is("chip", chips[0]->text_font(), en, en ? 300 : 400, kSmallFont);
            is("scan_film", scan->font(), en, en ? 300 : 400, kSmallFont);
            is("choice_name", film_name->font(), en, en ? 300 : 400, kPanelFont);
            is("mode", modes->text_font(), en, 400, kModeFont);
            is("menu", w.menuBar()->font(), false, 300, kMenuFont);
            is("left_title", left[0]->title_font(), false, 400, kTitleFont, false);
            const bool tnum = ev->value_font().isFeatureSet(QFont::Tag("tnum")) &&
                              ev->value_font().featureValue(QFont::Tag("tnum")) == 1;
            if (tnum == en) bad += std::string(bad.empty() ? "" : ",") + "tnum" + (en ? "@en" : "@ko");
        }
        w.action(lang == Lang::Ko ? Act::LangKo : Act::LangEn)->trigger();
        w.config_language = config_was;
        settle(50);
        check("figma_fonts", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // figma_switch (spec 11), with presses and let-goes sent to the window as the window system's are (Qt hands them to
    // the widget under the point), the part scrolled into view: a press on the middle of grain_active's switch in the
    // Grain header turns grain_active over and leaves the section open, and so does one 2 above the capsule's top (fix
    // round 1: the switch's press area is the header's height); one on the header's title folds the section (its rows
    // hidden), a second unfolds it; a press on scan_film's words (beside its switch) turns scan_film over
    // (the switch's whole width is its button). Each change made back the same way; the panel at its top again.
    {
        using namespace theme;
        Panel& panel = w.adjustments();
        std::string bad;
        const auto part = [&](const char* what, bool good) {
            if (!good) bad += std::string(bad.empty() ? "" : ",") + what;
        };
        const auto click = [&](QWidget* in, QPointF p) {
            panel.ensureWidgetVisible(in, 0, 0);
            const QPointF at = QPointF(in->mapTo(&w, QPoint(0, 0))) + p;   // in the window
            for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent e(type, at, at, w.mapToGlobal(at), Qt::LeftButton,
                              type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(w.windowHandle(), &e);
            }
        };
        const std::vector<const SectionHeader*> heads = headers_in(w.right_panel());
        const size_t grain_at = section_index(Str::SecGrain);
        auto* head = heads.size() > grain_at ? const_cast<SectionHeader*>(heads[grain_at]) : nullptr;   // Grain
        QWidget* grain = panel.control_widget("grain_active");
        QWidget* scan = panel.control_widget("scan_film");
        const SliderRow* size = panel.slider("grain_rms_scale");
        if (head && grain && scan && size) {
            const bool on = w.settings().grain_active;
            click(grain, QRectF(grain->rect()).center());
            part("switch", w.settings().grain_active != on && head->open() && size->isVisible());
            click(grain, QRectF(grain->rect()).center());
            part("switch_back", w.settings().grain_active == on);
            const QPointF above(kSwitchWidth / 2, (grain->height() - kSwitchHeight) / 2 - 2);
            click(grain, above);
            part("near", w.settings().grain_active != on && head->open() && size->isVisible());
            click(grain, above);
            part("near_back", w.settings().grain_active == on);
            const QPointF title(kPanelPad + kFoldWidth + kFoldTitleGap + 4, head->height() / 2.0);
            click(head, title);
            part("fold", !head->open() && !size->isVisible() && w.settings().grain_active == on);
            click(head, title);
            part("unfold", head->open() && size->isVisible());
            const bool scanned = w.settings().scan_film;
            const QPointF words(kSwitchWidth + kSwitchLabelGap + 4, scan->height() / 2.0);
            click(scan, words);
            part("words", w.settings().scan_film != scanned);
            click(scan, words);
            part("words_back", w.settings().scan_film == scanned);
        } else {
            part("widgets", false);
        }
        panel.verticalScrollBar()->setValue(0);
        check("figma_switch", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // crisp (P9-R25 fix round 1, design review I1): the shapes that fill their widget (the Grain header switch's
    // capsule, Library | Develop's track, the Daylight chip, the WB rows on for it) render()ed at dpr 1.5 with an odd
    // logical offset, so the widget starts on half a device px: the first and the last device row the shape covers
    // down its middle column, and the first and the last column along its middle row, within 0.15 of each other (the
    // shape's share of a pixel: green over the panel, of its fill's). Before the fix the widget's clip cut the first
    // row or column whole and left the last half covered. "<part>=<first>/<last>" on a failure.
    {
        using namespace theme;
        const double dpr = 1.5;
        Panel& panel = w.adjustments();
        panel.set_photo(Vec2{0.3127, 0.3290});
        std::string bad;
        const QRgb ground = style::colour(style::ui().panel).rgb();
        const auto share = [&](QRgb px, uint32_t fill) {
            const int d = qGreen(QColor(QRgb(fill)).rgb()) - qGreen(ground);
            return d == 0 ? 0.0 : std::clamp(double(qGreen(px) - qGreen(ground)) / d, 0.0, 1.0);
        };
        // The shares of the first and the last pixel the fill covers (over 0.05) along a row or a column.
        const auto ends = [&](const QImage& img, bool row, int at, uint32_t fill) {
            const int n = row ? img.width() : img.height();
            std::vector<double> s(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i) s[size_t(i)] = share(row ? img.pixel(i, at) : img.pixel(at, i), fill);
            int first = 0, last = n - 1;
            while (first < n && s[size_t(first)] <= 0.05) ++first;
            while (last >= 0 && s[size_t(last)] <= 0.05) --last;
            return first > last ? std::pair{0.0, 1.0} : std::pair{s[size_t(first)], s[size_t(last)]};
        };
        const auto check_shape = [&](const char* what, QWidget* x, double column, uint32_t fill) {
            QImage img(qRound((x->width() + 2) * dpr), qRound((x->height() + 2) * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(QColor(ground));
            x->render(&img, QPoint(1, 1));   // the widget from 1.5 device px
            const auto [top, bottom] = ends(img, false, int((1 + column) * dpr), fill);
            const auto [left, right] = ends(img, true, int((1 + x->height() / 2.0) * dpr), fill);
            if (std::abs(top - bottom) > 0.15 || std::abs(left - right) > 0.15)
                bad += std::string(bad.empty() ? "" : ",") + what + "=" + QString::number(top, 'f', 2).toStdString() +
                       "/" + QString::number(bottom, 'f', 2).toStdString() + "|" +
                       QString::number(left, 'f', 2).toStdString() + "/" + QString::number(right, 'f', 2).toStdString();
        };
        QWidget* grain = panel.control_widget("grain_active");
        const auto* on = qobject_cast<const QCheckBox*>(grain);
        check_shape("switch", grain, kSwitchHeight / 2 + 1, on && on->isChecked() ? kSwitchOn : kSwitchOff);
        check_shape("mode", modes, kModeTrack / 2.0, style::ui().mode_track);
        if (chips.size() == 3)
            check_shape("chip", const_cast<Chip*>(chips[1]), kChipRadius + 1, style::ui().control);
        panel.set_photo(std::nullopt);
        check("crisp", bad.empty() && chips.size() == 3, bad.empty() ? "ok" : bad);
    }
    // scope_card (P8-R15) in language l: the card in the right card above the adjustment panel, not over it; 145 high,
    // its head 31 and plot 81; each switch's cells hold the language's words with kSegPad at each side (measured in
    // the chosen weight), both switches inside the card's plot fill; no photo: no count, no camera row. Task 8 fix
    // round 1: both switches the small one, the head's with air above and below it; in Waveform the plot 71 and the
    // mode switch in the 31 footer under it, the card still 145. Task 13 (P8-R23): the scale switch too, in Waveform
    // at the head's right end, inside the head as the scope switch is (the Korean words are the wider), at least 8
    // after it (P9-R25: 6 at the 318 card, measured 6.0 English, 8.0 Korean; scope_head_fit), at its height.
    const auto scope_card_in = [&](Lang l) {
        using namespace theme;
        ScopeCard* card = w.scope_card();
        const QWidget* right = w.right_panel();
        const QRect at(card->mapTo(right, QPoint(0, 0)), card->size());
        const QRect panel(w.adjustments().mapTo(right, QPoint(0, 0)), w.adjustments().size());
        bool ok = card->parentWidget() == right && right->rect().contains(at) && at.bottom() < panel.top() &&
                  card->height() == 145 && card->head_rect().height() == 31 && card->plot_rect().height() == 81 &&
                  card->data().samples == 0 && card->camera_text().empty();
        const QRectF fill = QRectF(card->rect()).adjusted(kScopeMargin, kScopeMarginY, -kScopeMargin, -kScopeMarginY);
        const std::pair<const Segmented*, std::vector<Str>> switches[] = {
            {card->scope_switch(), {Str::ScopeHistogram, Str::ScopeWaveform, Str::ScopeVector}},
            {card->wave_switch(), {Str::WaveLuma, Str::WaveRgb, Str::WaveParade}},
            {card->scale_switch(), {Str::ScaleTenBit, Str::ScalePercent}}};
        for (const auto& [seg, words] : switches) {
            const QFontMetricsF m(style::font(kSegSmallFont));
            ok = ok && seg->parentWidget() == card && seg->height() == kSegSmallHeight &&
                 fill.contains(QRectF(seg->geometry()));
            for (size_t i = 0; i < words.size(); ++i)
                ok = ok && seg->text(int(i)) == qs(tr(words[i], l)) &&
                     m.horizontalAdvance(seg->text(int(i))) + 2 * kSegPad <= seg->cell(int(i)).width();
        }
        const QRectF head = card->head_rect(), kinds = card->scope_switch()->geometry();
        ok = ok && kinds.top() - head.top() >= 4 && head.bottom() - kinds.bottom() >= 4;
        const WaveMode mode = card->wave_mode();
        card->set_scope(ScopeKind::Waveform, mode);
        const QRectF modes = card->wave_switch()->geometry(), scale = card->scale_switch()->geometry();
        ok = ok && card->plot_rect().height() == 71 && card->height() == 145 &&
             modes.top() >= card->plot_rect().bottom() && fill.contains(modes) && head.contains(kinds) &&
             head.contains(scale) && scale.left() - kinds.right() >= 6 && scale.right() == head.right() &&
             scale.top() == kinds.top();
        card->set_scope(ScopeKind::Histogram, mode);
        return ok && card->plot_rect().height() == 81;
    };
    const bool scope_here = scope_card_in(lang);
    // scope_head_fit (P9-R25, the Figma spec's question 1): in the right card at 318 the scopes card's head in Waveform
    // (open) holds its fold icon's box (kScopeChevron wide), Histogram | Waveform and 10-bit | %, none over another, in
    // this language and (below) the other; "<lang>:<px>" is the room left between the two switches (logical px).
    std::string head_room;
    const auto scope_head_fits = [&](Lang l) {
        using namespace theme;
        ScopeCard* card = w.scope_card();
        const ScopeKind kind = card->scope();
        const WaveMode mode = card->wave_mode();
        card->set_scope(ScopeKind::Waveform, mode);
        const QRectF head = card->head_rect(), icon(head.left(), head.top(), kScopeChevron, head.height()),
                     kinds = card->scope_switch()->geometry(), scale = card->scale_switch()->geometry();
        const bool ok = w.right_panel()->width() == kRightPanelWidth && !card->folded() &&
                        card->scale_switch()->isVisible() && head.contains(kinds) && head.contains(scale) &&
                        !icon.intersects(kinds) && !icon.intersects(scale) && !kinds.intersects(scale);
        head_room += std::string(head_room.empty() ? "" : "/") + (l == Lang::Ko ? "ko:" : "en:") +
                     QString::number(scale.left() - kinds.right(), 'f', 1).toStdString();
        card->set_scope(kind, mode);
        return ok;
    };
    const bool head_fits_here = scope_head_fits(lang);
    // scope_press (Task 8 fix round 1, code review): a press on the scopes card's head whose let-go never came, then a
    // click on the switch's chosen cell: the switch keeps its let-go, so the card does not fold.
    {
        ScopeCard* card = w.scope_card();
        Segmented* kinds = card->scope_switch();
        const auto send = [](QWidget* to, QEvent::Type type, QPointF p) {
            const std::unique_ptr<QMouseEvent> e(mouse(to, type, p));
            QCoreApplication::sendEvent(to, e.get());
        };
        send(card, QEvent::MouseButtonPress, QPointF(card->head_rect().right() - 2, card->head_rect().center().y()));
        send(kinds, QEvent::MouseButtonPress, kinds->cell(kinds->current()).center());
        send(kinds, QEvent::MouseButtonRelease, kinds->cell(kinds->current()).center());
        const bool open = !card->folded();
        send(card, QEvent::MouseButtonRelease, card->plot_rect().center());   // the lost let-go, off the head
        check("scope_press", open && !card->folded());
    }
    // wave_scale (P8-R23, Task 13), in this run's language: in Waveform the head's scale switch shows and the words are
    // the 10-bit ones; a press and let-go at its % cell, sent to the window as the window system's are, so Qt hands
    // them to the widget under the point (fix round 1, M5: had the switch not taken them, the card would have folded),
    // make the scale percent and the words 0..100 and leave the card open; the picture keeps its place; Histogram
    // hides the switch. A failed part is named.
    {
        ScopeCard* card = w.scope_card();
        Segmented* scale = card->scale_switch();
        w.set_scope(ScopeKind::Waveform, WaveMode::Rgb, WaveScale::TenBit);
        std::string bad;
        const auto part = [&](const char* name, bool good) {
            if (!good) bad += std::string(bad.empty() ? "" : ",") + name;
        };
        part("shown", scale->isVisible() && !card->folded());
        part("words", card->scale_labels() == std::vector<std::wstring>{L"0", L"256", L"512", L"768", L"1023"});
        const QRectF pic = card->picture_rect();
        const QPointF at(scale->mapTo(&w, scale->cell(1).center().toPoint()));   // in the window
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent e(t, at, at, w.mapToGlobal(at), Qt::LeftButton,
                          t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w.windowHandle(), &e);
        }
        part("press", card->wave_scale() == WaveScale::Percent && scale->current() == 1 &&
                          card->scale_labels() == std::vector<std::wstring>{L"0", L"25", L"50", L"75", L"100"});
        part("fold", !card->folded());
        part("place", card->picture_rect() == pic);
        w.set_scope(ScopeKind::Histogram, WaveMode::Rgb);
        part("hidden", !scale->isVisible());
        check("wave_scale", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // resize_grips (P8-R30, owner feedback 13-8), the window 1,600 x 900. Each drag: the grip is what the window finds
    // under its middle (where Qt sends a real press, QWidgetWindow's childAt); there a press, a move half way, the
    // layout, a move the whole way and the let-go, sent to the grip at those global points, so the grip has moved
    // before the second move (pre-flight 3 F56). The real cursor's events on the window are dropped meanwhile
    // (RealMouseGuard: a real move would be the held grip's).
    // The right grip: the ↔ cursor over the gap left of the right card (kCardGap wide, as high as the card); 120 left
    // makes the card 438 wide (P9-R25: from 318), the middle card 120 narrower, the window's minimum 1,220; to the left
    // end 720, to the right end 318. At 1,100 a drag cannot widen it; set_right_width(480) does, the window growing to
    // 1,262 (pre-flight 3 F46). F8 hides the grip with the card. The scopes card's grip: the ↕ cursor over its bottom
    // margin;
    // 80 down makes the plot 161 and the card 80 taller (on_resize at each move); Waveform: its plot 151, the card as
    // high, the mode switch centred in the footer under it (F56); 1,000 down 324, 1,000 up 81; folded the grip hides and
    // the card is 43, unfolded it has the last height. On each grip a drag whose let-go is lost, then another: the size
    // follows the second from where the first left it (fix round 1, M1). Then all as before. A failed part is named.
    {
        using namespace theme;
        const RealMouseGuard guard(&w);
        std::string bad;
        const auto part = [&](const char* name, bool good) {
            if (!good) bad += std::string(bad.empty() ? "" : ",") + name;
        };
        bool under = true;
        const auto drag = [&](QWidget* grip, QPointF by, bool let_go = true) {   // !let_go: the let-go is lost
            const QPoint at = grip->mapTo(&w, QRectF(grip->rect()).center().toPoint());   // in the window
            under = under && w.childAt(at) == grip;
            const QPointF from = w.mapToGlobal(QPointF(at));
            const std::pair<QEvent::Type, QPointF> moves[] = {{QEvent::MouseButtonPress, from},
                                                              {QEvent::MouseMove, from + by / 2},
                                                              {QEvent::MouseMove, from + by},
                                                              {QEvent::MouseButtonRelease, from + by}};
            for (const auto& [t, global] : moves) {
                if (t == QEvent::MouseButtonRelease && !let_go) break;
                QMouseEvent e(t, grip->mapFromGlobal(global), global,
                              t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(grip, &e);
                settle(50);   // the layout
            }
        };
        const QSize before = w.size();
        w.resize(1600, 900);
        settle(100);
        const QWidget *right = w.right_panel(), *middle = w.middle_card();
        EdgeGrip* grip = w.right_grip();
        const auto in_gap = [&] {
            return grip->isVisible() &&
                   grip->geometry() == QRect(right->x() - kCardGap, right->y(), kCardGap, right->height());
        };
        part("right_cursor", grip->cursor().shape() == Qt::SizeHorCursor);
        part("right_place", w.width() == 1600 && in_gap());
        const int middle_was = middle->width();
        drag(grip, {-120, 0});
        part("right_drag", w.right_width() == 438 && right->width() == 438 &&
                               middle->width() == middle_was - 120 && w.minimumWidth() == 1100 + 120 && in_gap());
        drag(grip, {-1000, 0});
        part("right_max", w.right_width() == 720 && right->width() == 720 && in_gap());
        drag(grip, {1000, 0});
        part("right_min", w.right_width() == 318 && w.minimumWidth() == 1100 && in_gap());
        // Fix round 1 (M1): a drag whose let-go is lost, then a new press: the size follows the second drag from where
        // the first left it (60 + 60 left: 438; with the first drag's start kept it would be 378).
        drag(grip, {-60, 0}, false);
        const int first = w.right_width();
        drag(grip, {-60, 0});
        part("right_lost_let_go", first == 378 && w.right_width() == 438 && in_gap());
        drag(grip, {1000, 0});
        w.resize(theme::kMinWidth, theme::kMinHeight);
        settle(100);
        drag(grip, {-120, 0});
        part("narrow_drag", w.width() == 1100 && w.right_width() == 318);
        w.set_right_width(480);
        settle(100);
        part("narrow_set", w.right_width() == 480 && w.minimumWidth() == 1262 && w.width() >= 1262 && in_gap());
        w.set_right_width(kRightPanelWidth);
        w.action(Act::RightPanel)->trigger();
        part("f8", !right->isVisible() && !grip->isVisible());
        w.action(Act::RightPanel)->trigger();
        settle(50);
        part("f8_back", in_gap());
        w.resize(1600, 900);
        settle(100);

        ScopeCard* card = w.scope_card();
        EdgeGrip* low = card->grip();
        const int open = card->height();
        int resized = 0;
        const std::function<void()> hook = card->on_resize;
        card->on_resize = [&] {
            ++resized;
            if (hook) hook();
        };
        part("scope_cursor", low->cursor().shape() == Qt::SizeVerCursor);
        part("scope_place", open == 145 && low->isVisible() &&
                                low->geometry() == QRect(0, open - kScopeMarginY, card->width(), kScopeMarginY));
        drag(low, {0, 80});
        part("scope_drag", card->plot_height() == 161 && card->height() == open + 80 &&
                               card->plot_rect().height() == 161 && resized == 2 &&
                               low->geometry() == QRect(0, open + 80 - kScopeMarginY, card->width(), kScopeMarginY));
        card->set_scope(ScopeKind::Waveform, card->wave_mode());
        const QRectF plot = card->plot_rect(), modes = card->wave_switch()->geometry();
        part("waveform", plot.height() == 151 && card->height() == open + 80 &&
                             std::abs(modes.center().y() - (plot.bottom() + kScopeWaveFooter / 2.0)) <= 0.5 &&
                             std::abs(modes.center().x() - plot.center().x()) <= 1);
        drag(low, {0, 1000});
        part("scope_max", card->plot_height() == 324 && card->plot_rect().height() == 314);
        drag(low, {0, -1000});
        part("scope_min", card->plot_height() == 81 && card->height() == open);
        drag(low, {0, 40}, false);   // M1 as above: 40 + 40 down: 161 (with the first start kept, 121)
        const int lost = card->plot_height();
        drag(low, {0, 40});
        part("scope_lost_let_go", lost == 121 && card->plot_height() == 161);
        drag(low, {0, -1000});
        card->set_scope(ScopeKind::Histogram, card->wave_mode());
        card->set_plot_height(161);
        card->set_folded(true);
        part("folded", !low->isVisible() && card->height() == 43);
        card->set_folded(false);
        part("unfolded", low->isVisible() && card->height() == open + 80 && card->plot_height() == 161);
        card->on_resize = hook;
        card->set_plot_height(kScopePlot);
        w.resize(before);
        settle(100);
        part("restored", w.size() == before && w.right_width() == 318 && card->height() == open);
        part("under", under);
        check("resize_grips", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // curve_plot_fits (plan 15b task 1, the owner's 4th): the curve editor's whole column (the plot and the readout line
    // under it) is in its widget, at the narrowest and the widest right card, in both modes, both curves, the panel
    // scrolled to its end: height() >= heightForWidth(width()) and the plot's bottom + the readout gap (8) + the readout
    // (16) <= height(). A failed case is named "<scene|tone>/<px>/<point|param>: height/needed".
    {
        using namespace theme;
        std::string bad;
        Panel& panel = w.adjustments();
        for (const int px : {kRightPanelWidth, kRightPanelMax}) {
            w.set_right_width(px);
            settle(100);
            for (const bool scene : {false, true}) {
                CurveEditor* e = panel.curve_editor(scene ? "scene_curve" : "tone_curve");
                for (const bool param : {false, true}) {
                    e->set_parametric(param);
                    settle(60);
                    panel.verticalScrollBar()->setValue(panel.verticalScrollBar()->maximum());
                    settle(60);
                    const int need = e->heightForWidth(e->width());
                    const bool ok = e->height() >= need && e->plot_rect().bottom() + 8 + 16 <= e->height();
                    if (!ok)
                        bad += std::format("{}{}/{}/{}: {}/{} w{} plot{};", bad.empty() ? "" : " ", scene ? "scene" : "tone",
                                           px, param ? "param" : "point", e->height(), need, e->width(),
                                           int(e->plot_rect().bottom()));
                }
                e->set_parametric(false);
            }
        }
        w.set_right_width(kRightPanelWidth);
        settle(100);
        check("curve_plot_fits", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // tnum (Task 13 fix round 1, L1): the info line draws the change piece's figures tabular, so a value that changes
    // moves nothing after it. A standalone line, never shown, drawn twice with this language's exposure_ev label at
    // +1.11 and at +0.00 (the same text but the figures): the two pictures differ only within a span as wide as "00.00"
    // (with proportional figures the unit after the figures moves too). The span is on the line.
    {
        InfoLine probe(nullptr);
        probe.resize(1400, theme::kInfoHeight);
        InfoSentence s;
        s.exposure = {L"1/250 s", L"f/2.8", L"ISO 800"};
        s.busy = true;
        s.state = std::wstring(tr(Str::InfoDeveloping));
        s.film = L"Portra 400";
        s.paper = L"Portra Endura";
        RenderSettings rs = w.settings();
        rs.exposure_ev = 1.11;
        const std::wstring one = step_label("exposure_ev", rs, Vec2{}, w.adjustments().profiles());
        std::wstring zero = one;
        const size_t figures = zero.find(L"+1.11");
        if (figures != std::wstring::npos) zero.replace(figures, 5, L"+0.00");
        const auto draw = [&](const std::wstring& change) {
            s.change = change;
            probe.set_sentence(s);
            return probe.grab().toImage();
        };
        const QImage a = draw(one), b = draw(zero);
        int lo = a.width(), hi = -1;
        for (int y = 0; y < std::min(a.height(), b.height()); ++y)
            for (int x = 0; x < std::min(a.width(), b.width()); ++x)
                if (a.pixel(x, y) != b.pixel(x, y)) lo = std::min(lo, x), hi = std::max(hi, x);
        const double room =
            QFontMetricsF(style::font(theme::kInfoFont)).horizontalAdvance(QStringLiteral("00.00")) *
            a.devicePixelRatio();
        const int span = hi - lo + 1;
        check("tnum", figures != std::wstring::npos && a.size() == b.size() && hi >= lo && span <= room,
              std::to_string(std::max(span, 0)) + "px");
    }
    // row_labels (Task 6 fix round 1, design must-fix 3 and 4): every History label fits the text room of a row
    // (the list's width less kRowIndent at each side) unelided, in both languages: each control at its ends (a toggle
    // both ways, every choice, every WB preset), every film and paper, Opened and Earlier. Every failure is named.
    // Measured in the rows' Regular (P8-R36: the current row's too).
    {
        const QFontMetricsF m(style::font(theme::kRowFont));
        const double room = w.history_list()->width() - 2.0 * theme::kRowIndent;
        const ProfileChoices& profiles = w.adjustments().profiles();
        const Vec2 xy{0.3127, 0.3290};
        std::string bad;
        const Lang was = language();
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            std::vector<std::wstring> labels{std::wstring(tr(Str::HistoryStart)),
                                             std::wstring(tr(Str::HistoryEarlier))};
            for (const Section& sec : panel_sections())
                for (const Control& c : sec.controls) {
                    if (c.type == ControlType::Curve) {   // P11-R6: the section's five channel ids
                        for (const CurveChannel ch : kCurveChannels)
                            labels.push_back(step_label(curve_control_id(c.id == "scene_curve", ch), RenderSettings{}, xy, profiles));
                        continue;
                    }
                    if (c.type == ControlType::Wheels) {   // P12-R10: a wheel has no value in its name
                        labels.push_back(step_label(c.id, RenderSettings{}, xy, profiles));
                        continue;
                    }
                    std::vector<RenderSettings> cases;
                    const auto with = [&](auto f) { RenderSettings s; f(s); cases.push_back(s); };
                    if (c.type == ControlType::Slider || c.type == ControlType::Toggle) {
                        with([&](RenderSettings& s) { set_value(s, c.id, c.min, xy); });
                        with([&](RenderSettings& s) { set_value(s, c.id, c.max, xy); });
                    } else if (c.type == ControlType::Buttons && c.id == "wb_preset") {
                        for (int b = 0; b < 3; ++b) with([&](RenderSettings& s) { apply_wb_preset(s, WbPreset(b)); });
                    } else if (c.type == ControlType::Buttons) {   // P13-R10: every time of every B&W stock
                        const bool film = c.id == "film_development_time";
                        for (const ProfileChoice& p : film ? profiles.films : profiles.prints)
                            for (const double t : p.development_times)
                                with([&](RenderSettings& s) {
                                    (film ? s.film : s.print) = p.stock;
                                    (film ? s.film_development_time : s.print_development_time) = t;
                                });
                    } else if (c.id == "film" || c.id == "print") {
                        for (const ProfileChoice& p : c.id == "film" ? profiles.films : profiles.prints)
                            with([&](RenderSettings& s) { (c.id == "film" ? s.film : s.print) = p.stock; });
                    } else {
                        for (double v = c.min; v <= c.max; ++v)
                            if (c.id != "film_format_mm" || std::find(std::begin(kFilmFormats),
                                                                      std::end(kFilmFormats), v) !=
                                                                std::end(kFilmFormats))
                                with([&](RenderSettings& s) { set_value(s, c.id, v, xy); });
                    }
                    for (const RenderSettings& s : cases) labels.push_back(step_label(c.id, s, xy, profiles));
                }
            for (const std::wstring& label : labels) {
                const double width = m.horizontalAdvance(QString::fromStdWString(label));
                if (width > room) bad += (bad.empty() ? "" : ", ") + narrow(label) + "@" + std::to_string(int(std::ceil(width)));
            }
        }
        set_language(was);
        check("row_labels", bad.empty() && room > 0, bad.empty() ? "ok" : bad);
    }
    // slider_names (Review Focus 4), in this language and (below) the other: every name at its full size (P9-R25: the
    // Figma's 8 in the 75 column; English in Martian Mono Light), not elided, and (fix round 1: qualifiers go to the
    // small line, as SpektraLab's `sub`) on one line. The failures: "<id>@<px>/<lines>[/elided]".
    const auto names_fit = [&] {
        std::string bad;
        for (const SliderRow* r : sliders) {
            const SliderRow::NameLayout n = r->name_layout();
            // plan 18 (P18-R11): "Red / Green / Blue Saturation" are the table's words and do not fit at full size; they take the smaller size or two lines (never elided)
            const bool wide = std::string_view(r->control().id).starts_with("scene_") && std::string_view(r->control().id).ends_with("_saturation");
            if (wide ? (n.elided || n.lines > 2) : (n.px != theme::kPanelFont || n.lines != 1 || n.elided))
                bad += std::string(r->control().id) + "@" + std::to_string(n.px) + "/" + std::to_string(n.lines) +
                       (n.elided ? "/elided," : ",");
        }
        return bad;
    };
    const std::string names_here = names_fit();
    std::string names_there = "unchecked";
    // nav_titles (pre-flight F55, P8-R28), in this language and (below) the other: the left card's Navigator and
    // History titles fit their headers unelided (kTitleFont Regular no wider than SectionHeader::title_room(), the
    // budget its paint elides to), with Fit · 100% · 300% standing in the Navigator header's row after it. The
    // Navigator's title then ends at or before the first button's edge, so the gap to that button's text is at least
    // the button's own padding; "gaps" on the line: first button x − title end, logical px, per language. The
    // failures: "<title>@<px>><room>" or "buttons".
    std::string title_gaps;
    const auto titles_fit = [&] {
        std::string bad;
        w.set_click_zoom(16);   // spec item 154: "1600%", the widest third button
        QCoreApplication::processEvents();
        const QFontMetricsF m(style::font(theme::kTitleFont));
        const double x = theme::kHeaderPad + theme::kHeaderChevronFrame + theme::kHeaderSpacing;
        const auto heads = headers_in(w.left_panel());
        for (const SectionHeader* h : heads) {
            const double room = h->title_room(), need = m.horizontalAdvance(qs(tr(h->title())));
            if (need > room)
                bad += narrow(tr(h->title())) + "@" + std::to_string(int(std::ceil(need))) + ">" +
                       std::to_string(int(room)) + ",";
        }
        int standing = 0, first = w.left_panel()->width();
        for (const QToolButton* b : w.left_panel()->findChildren<QToolButton*>())
            for (const Act a : {Act::Fit, Act::ActualSize, Act::Zoom300})
                if (b->defaultAction() == w.action(a) && b->isVisible() && !heads.empty() &&
                    b->x() > heads[0]->geometry().right())
                    ++standing, first = std::min(first, b->x());
        if (heads.size() != 4 || standing != 3) bad += "buttons,";   // plan 14c: Navigator, Presets, History, Collections
        if (!heads.empty())
            title_gaps += (title_gaps.empty() ? "" : "/") +
                          QString::number(first - (heads[0]->x() + x +
                                                   m.horizontalAdvance(qs(tr(heads[0]->title())))),
                                          'f', 1)
                              .toStdString();
        for (const double z : {3.0, 1.0}) w.set_click_zoom(z);   // as it was: 300% on the button, a click 100 %
        QCoreApplication::processEvents();
        return bad;
    };
    const std::string titles_here = titles_fit();
    std::string titles_there = "unchecked";
    // bands (P9-R25): the white-balance bars drawn in the Figma's colours from the bar's left end to its right end: the
    // bar's first and last device column on its middle row, rendered at dpr 1.5 with the rows enabled (a photo's
    // as-shot light set on the panel for the check, then none again), within 2 per channel; any other track is the
    // theme's track colour at both ends (pre-flight F23; theme checks it in the other theme too).
    const auto rule_ends = [&] {
        const QRgb track = QColor(QRgb(style::ui().track)).rgb();
        const SliderRow* ev = w.adjustments().slider("exposure_ev");
        return ev->band_at(0).rgb() == track && ev->band_at(1).rgb() == track;
    };
    {
        const double dpr = 1.5;
        Panel& panel = w.adjustments();
        panel.set_photo(Vec2{0.3127, 0.3290});
        std::string got;
        bool ok = rule_ends();
        for (const auto& [id, ends] : {std::pair{"wb_temperature_k", theme::kTemperatureBand},
                                       std::pair{"wb_tint", theme::kTintBand}}) {
            SliderRow* r = panel.slider(id);
            QImage img(qRound(r->width() * dpr), qRound(r->height() * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(style::colour(style::ui().panel));
            r->render(&img);
            const QRectF t = r->track_rect();
            const int y = int(t.center().y() * dpr), x0 = int(std::round(t.left() * dpr)),
                      x1 = int(std::round(t.right() * dpr)) - 1;
            const QRgb a = img.pixel(x0, y), z = img.pixel(x1, y);
            got += QColor(a).name().toStdString() + "-" + QColor(z).name().toStdString() + ";";
            ok = ok && r->isEnabled() && within(a, ends[0], 2) && within(z, ends[1], 2);
        }
        panel.set_photo(std::nullopt);
        check("bands", ok, ok ? "ok" : got);
    }
    // slider_geometry (P9-R25): every row 20 high; its track zone from 102, right of the name column (16 .. 91) and
    // its gap, to 7 before the value box, with the dot's centre inside it at both ends, and (fix round 1: the scroll
    // bar takes no width) 133.67 long; scan_film's switch starts where the tracks start, an On toggle's switch is its
    // section header's.
    {
        using namespace theme;
        // dir_fold (P11-R23): Film & paper's "DIR advanced" fold, a section header as high, right under the DIR amount
        // row, folded at first with its 20 rows hidden; a press opens it (its rows shown, the first right under it, 20
        // apart), a second folds it. The rows' geometry below is taken while it is open.
        {
            Panel& panel = w.adjustments();
            const auto y_of = [&](const QWidget* x) { return x->mapTo(w.right_panel(), QPoint(0, 0)).y(); };
            std::vector<const SliderRow*> rows;
            for (const Section& sec : panel_sections())
                for (const Control& c : sec.controls)
                    if (c.advanced) rows.push_back(panel.slider(c.id));
            const SliderRow* amount = panel.slider("dir_couplers_amount");
            bool ok = dir_fold && amount && rows.size() == 20 && !dir_fold->open() && dir_fold->height() == kSectionHead &&
                      y_of(dir_fold) == y_of(amount) + amount->height();
            for (const SliderRow* r : rows) ok = ok && r && !r->isVisible();
            if (dir_fold) press_header(dir_fold);
            ok = ok && dir_fold->open() && y_of(rows[0]) == y_of(dir_fold) + dir_fold->height();
            for (size_t i = 0; ok && i < rows.size(); ++i)
                ok = rows[i]->isVisible() && (i == 0 || y_of(rows[i]) - y_of(rows[i - 1]) == 20);
            check("dir_fold", ok);
        }
        bool ok = !sliders.empty();
        std::string off;   // the first row off its geometry
        for (const SliderRow* r : sliders) {
            if (!r->isVisibleTo(w.right_panel())) {   // a row of a tab or a wheel view not shown (the Color Mixer's other tabs, the Global wheel's Luminance) is not laid out
                continue;
            }
            const QRectF t = r->track_rect();
            const bool was = ok;
            // plan 12 task 10: a compact row (a 3-Way wheel's Luminance) has no name column: its track starts at its own pad
            ok = ok && r->height() == 20 &&
                 (r->compact() || (t.left() == kPanelPad + kNameColumn + kNameGap && t.left() == 102 &&
                                   std::abs(t.width() - 133.67) <= 0.01)) &&
                 std::abs(r->value_rect().left() - kBoxGap - t.right()) < 1e-9 && t.contains(r->point_at(0)) &&
                 t.contains(r->point_at(1));
            if (was && !ok) off = std::string(r->control().id) + "(h=" + std::to_string(r->width()) + "x" + std::to_string(r->height()) + " left=" + std::to_string(t.left()) + " w=" + std::to_string(t.width()) + (r->compact() ? " compact)" : ")");
        }
        bool boxes = true;
        for (const Section& sec : panel_sections())
            for (const Control& c : sec.controls)
                if (c.type == ControlType::Toggle) {
                    const QWidget* sw = w.adjustments().control_widget(c.id);
                    const bool head = dynamic_cast<const SectionHeader*>(sw->parentWidget()) != nullptr;
                    boxes = boxes && (c.label == Str::On ? head : sw->x() == 102);
                }
        if (dir_fold) {
            press_header(dir_fold);   // folded again
            ok = ok && !dir_fold->open();
        }
        check("slider_geometry", ok && boxes, ok ? (boxes ? "ok" : "switches") : "tracks:" + off);
    }
    // scroll (fix round 1, 12.6 panel scroll bar): the panel's content is taller than the card; its vertical bar lies
    // over the column (the viewport keeps the panel's full width) and is kScrollBar wide; a wheel turn on the viewport
    // and a drag of the knob both scroll; back at the top afterwards.
    {
        Panel& panel = w.adjustments();
        QScrollBar* bar = panel.verticalScrollBar();
        const bool overlay = bar->maximum() > 0 && bar->isVisible() && bar->width() == theme::kScrollBar &&
                             panel.viewport()->width() == panel.width();
        bar->setValue(0);
        QWheelEvent wheel(QPointF(20, 20), panel.viewport()->mapToGlobal(QPointF(20, 20)), QPoint(), QPoint(0, -120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(panel.viewport(), &wheel);
        const int wheeled = bar->value();
        bar->setValue(0);
        QStyleOptionSlider opt;   // as QScrollBar::initStyleOption fills it (protected)
        opt.initFrom(bar);
        opt.subControls = QStyle::SC_All;
        opt.orientation = Qt::Vertical;
        opt.minimum = bar->minimum();
        opt.maximum = bar->maximum();
        opt.sliderPosition = opt.sliderValue = bar->value();
        opt.singleStep = bar->singleStep();
        opt.pageStep = bar->pageStep();
        const QRect knob = bar->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, bar);
        const QPointF from = QRectF(knob).center(), to = from + QPointF(0, 40);
        for (const auto& [type, at] : {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, to},
                                       std::pair{QEvent::MouseButtonRelease, to}}) {
            const std::unique_ptr<QMouseEvent> e(mouse(bar, type, at));
            QCoreApplication::sendEvent(bar, e.get());
        }
        const int dragged = bar->value();
        bar->setValue(0);
        const bool scrolled = wheeled > 0 && dragged > 0 && knob.width() <= theme::kScrollBar;
        check("scroll", overlay && scrolled,
              !overlay   ? "not_overlay"
              : scrolled ? "ok"
                         : "wheel=" + std::to_string(wheeled) + ",drag=" + std::to_string(dragged));
    }
    // theme (P8-R17, P8-R18; pre-flight F22-F26, F34, F35): the test starts in --theme's theme (Dark Gray by default)
    // with its Settings › Theme entry ticked. In it, then in the other one through Settings › Theme, then in the first
    // again: the theme and its entry alone ticked; the window palette's Window, WindowText, Base, Button, Highlight and
    // HighlightedText the theme's background, text, card, card, selection and onSelection; Qt's colour scheme Dark or
    // Light, and the title bar's (when DWM says); the tooltips' palette plot and text (F25); the Navigator header's Fit
    // (the current view) in text, 100% in secondaryText (F34; Fit also at once after the switch, before any repaint);
    // the menu bar's Window, WindowText and ButtonText its own tokens (P9-R25).
    // In window_image at 1.0: (a) the middle of the History's place (no photo, no rows) panel; (b) exposure_ev's value
    // box 3 px inside its left edge on its middle row value_box (P9-R25); and at 1.5 (Task 15b: the title was 15
    // physical px Regular there, 10 px at 1.0, where a Hangul stroke covers no whole pixel: at 9 px its nearest pixel
    // was 9 levels from text in Korean Light Gray; P9-R25: the Figma's 13.5 physical px) (c) every pixel of the right
    // panel's first section header's title line grey (R = G = B within 2), one of them title within 2 in each channel.
    // In Light Gray also
    // raster (F22),
    // bands (F23), and with the Waveform shown and no data a pixel of its picture box the waveform's own ground
    // kWaveGround (F26; with --out, that window beside it as X-light-waveform.png, and the View and Theme menus as
    // X-light-menu.png). Each theme also: a Windows theme change's reset of the tooltips' palette is undone (fix round
    // 1, C1). A failure names its part and theme.
    {
        using theme::ThemeName;
        const ThemeName start = o.theme == "light_gray" ? ThemeName::LightGray : ThemeName::DarkGray;
        const ThemeName next = start == ThemeName::DarkGray ? ThemeName::LightGray : ThemeName::DarkGray;
        const auto act_of = [](ThemeName t) {
            return t == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray;
        };
        const auto button = [&](Act a) -> const QToolButton* {
            for (const QToolButton* b : w.left_panel()->findChildren<QToolButton*>())
                if (b->defaultAction() == w.action(a)) return b;
            return nullptr;
        };
        const auto within2 = [](QRgb c, uint32_t rgb) {
            const QColor t = QColor(QRgb(rgb));
            return std::abs(qRed(c) - t.red()) <= 2 && std::abs(qGreen(c) - t.green()) <= 2 &&
                   std::abs(qBlue(c) - t.blue()) <= 2;
        };
        const auto grey = [](QRgb c) {
            return std::max({qRed(c), qGreen(c), qBlue(c)}) - std::min({qRed(c), qGreen(c), qBlue(c)}) <= 2;
        };
        std::string bad;
        const auto in_theme = [&](ThemeName t) {
            const theme::Colours& u = theme::colours(t);
            const std::string name = t == ThemeName::LightGray ? "@light" : "@dark";
            const auto fail = [&](const char* part) { bad += std::string(bad.empty() ? "" : ",") + part + name; };
            const QColor rgb_text = QColor(QRgb(u.text));
            if (style::current_theme() != t || !w.action(act_of(t))->isChecked() ||
                w.action(act_of(t == start ? next : start))->isChecked())
                fail("current");
            const QPalette p = w.palette();
            const auto role = [&](QPalette::ColorRole r, uint32_t rgb) { return p.color(r) == QColor(QRgb(rgb)); };
            if (!role(QPalette::Window, u.background) || !role(QPalette::WindowText, u.text) ||
                !role(QPalette::Base, u.card) || !role(QPalette::Button, u.card) ||
                !role(QPalette::Highlight, u.selection) || !role(QPalette::HighlightedText, u.on_selection))
                fail("palette");
            const Qt::ColorScheme want = t == ThemeName::LightGray ? Qt::ColorScheme::Light : Qt::ColorScheme::Dark;
            if (QGuiApplication::styleHints()->colorScheme() != want) fail("scheme");
            if (const std::optional<bool> d = dark_frame(uintptr_t(w.winId())); d && *d != (t == ThemeName::DarkGray))
                fail("title_bar");
            const auto tip_ok = [&] {
                const QPalette tip = QToolTip::palette();
                return tip.color(QPalette::ToolTipBase) == QColor(QRgb(u.plot)) &&
                       tip.color(QPalette::ToolTipText) == rgb_text;
            };
            if (!tip_ok()) fail("tooltip");
            const QToolButton *fit = button(Act::Fit), *one = button(Act::ActualSize);
            if (!fit || !one || fit->palette().color(QPalette::ButtonText) != rgb_text ||
                one->palette().color(QPalette::ButtonText) != QColor(QRgb(u.secondary_text)))
                fail("view_buttons");
            w.adjustments().ensureWidgetVisible(w.adjustments().slider("exposure_ev"));   // plan 20 task 5: the Lens Corrections section pushed it below the panel's first screen
            const QImage img = window_image(w, 1.0);
            const auto pixel = [&](const QWidget* in, QPointF at) { return img.pixel(in->mapTo(&w, at.toPoint())); };
            const QWidget* history = w.history_list()->parentWidget();   // the scroll area's viewport
            if (pixel(history, QRectF(history->rect()).center()) != QColor(QRgb(u.panel)).rgb()) fail("history");
            const SliderRow* ev = w.adjustments().slider("exposure_ev");
            const QRectF box = ev->value_rect();
            if (pixel(ev, QPointF(box.left() + 3, box.center().y())) != QColor(QRgb(u.value_box)).rgb())
                fail("value_box");
            w.adjustments().verticalScrollBar()->setValue(0);   // plan 20 task 5: and back to the first header
            // P9-R25: the menu bar's own colours (the Figma's; Light Gray's background and text).
            const QPalette menu = w.menuBar()->palette();
            if (menu.color(QPalette::Window) != QColor(QRgb(u.menu_bar)) ||
                menu.color(QPalette::ButtonText) != QColor(QRgb(u.menu_text)) ||
                menu.color(QPalette::WindowText) != QColor(QRgb(u.menu_text)))
                fail("menu_palette");
            const std::vector<const SectionHeader*> heads = headers_in(w.right_panel());
            bool title_grey = !heads.empty(), title_text = false;
            if (!heads.empty()) {   // the title's line box (SectionHeader::paintEvent), at 150 % (Task 15b: below)
                const SectionHeader* h = heads[0];
                const QFontMetricsF m(h->title_font());
                const double x = theme::kPanelPad + theme::kFoldWidth + theme::kFoldTitleGap,
                             base = h->height() / 2.0 + m.capHeight() / 2, d = 1.5;
                const QImage title_img = window_image(w, d);
                const QRect line =
                    QRectF((QPointF(h->mapTo(&w, QPoint(0, 0))) + QPointF(x, base - m.ascent())) * d,
                           QSizeF(m.horizontalAdvance(qs(tr(h->title()))), m.ascent() + m.descent()) * d)
                        .toAlignedRect();
                for (int y = line.top(); y <= line.bottom(); ++y)
                    for (int x0 = line.left(); x0 <= line.right(); ++x0) {
                        title_grey = title_grey && grey(title_img.pixel(x0, y));
                        title_text = title_text || within2(title_img.pixel(x0, y), u.title);
                    }
            }
            if (!title_grey) fail("title_grey");
            if (!title_text) fail("title_text");
            // Fix round 1 (code review C1): a Windows theme or accent change resets the tooltips' palette to Windows'
            // own (qapplication.cpp:3951-3956), then sends QEvent::ThemeChange to the windows: the window sets the
            // theme's back. Simulated: the reset, then the event.
            QToolTip::setPalette(QPalette(Qt::yellow));
            QEvent windows_change(QEvent::ThemeChange);
            QCoreApplication::sendEvent(&w, &windows_change);
            if (!tip_ok()) fail("tooltip_after_windows_change");
            if (t != ThemeName::LightGray) return;
            if (const std::string r = raster(); !r.empty()) fail(("raster:" + r).c_str());
            if (!rule_ends()) fail("bands");
            ScopeCard* card = w.scope_card();
            const ScopeKind kind = card->scope();
            card->set_scope(ScopeKind::Waveform, card->wave_mode());
            const QRectF pic = card->picture_rect();
            const QImage wave = window_image(w, 1.0);
            const QPoint at = card->mapTo(&w, QPointF(pic.center().x(), pic.top() + pic.height() / 8).toPoint());
            if (card->data().samples != 0 || wave.pixel(at) != QColor(QRgb(theme::kWaveGround)).rgb())
                fail("wave_ground");
            const auto beside_out = [&](const wchar_t* suffix) {
                return QString::fromStdWString(
                    (o.out.parent_path() / (o.out.stem().wstring() + suffix + o.out.extension().wstring())).wstring());
            };
            if (!o.out.empty() && !window_image(w, w.devicePixelRatioF()).save(beside_out(L"-light-waveform")))
                fail("light_waveform_png");
            // Fix round 1 (design must-fix 1): Light Gray's popup menus (Fusion: base, the card, lighter(108)) as they
            // draw themselves, never popped up: the View menu, Settings (P8-R35: its Carry Settings entry) and Settings
            // › Theme side by side on the background, X-light-menu.png beside --out.
            if (!o.out.empty()) {
                QMenu* menus[] = {bar[4]->menu(), bar[5]->menu(), bar[5]->menu()->actions().value(1)->menu()};
                const double r = w.devicePixelRatioF();
                int mw = 0, mh = 0;
                for (QMenu* m : menus) {
                    m->ensurePolished();
                    m->resize(m->sizeHint());
                    mw += m->width() + 16, mh = std::max(mh, m->height());
                }
                QImage sheet(qRound((mw + 16) * r), qRound((mh + 32) * r), QImage::Format_RGB32);
                sheet.setDevicePixelRatio(r);
                sheet.fill(style::colour(u.background));
                int x = 16;
                for (QMenu* m : menus) {
                    m->render(&sheet, QPoint(x, 16));
                    x += m->width() + 16;
                }
                if (!sheet.save(beside_out(L"-light-menu"))) fail("light_menu_png");
            }
            card->set_scope(kind, card->wave_mode());
        };
        // F34: set_theme itself recolours Fit at once; the canvas's next paint would too (on_redraw, post_view).
        const auto switch_to = [&](ThemeName t) {
            w.action(act_of(t))->trigger();
            const QToolButton* fit = button(Act::Fit);
            if (!fit || fit->palette().color(QPalette::ButtonText) != QColor(QRgb(theme::colours(t).text)))
                bad += std::string(bad.empty() ? "" : ",") + "view_buttons_at_once" +
                       (t == ThemeName::LightGray ? "@light" : "@dark");
            settle(200);
        };
        in_theme(start);
        switch_to(next);
        in_theme(next);
        switch_to(start);
        in_theme(start);
        check("theme", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // The first screen is in the language asked for (Hangul only in Korean); the Settings menu's actions switch every
    // text and the drawing (menu bar and right panel included), and switching back draws the same window again.
    const auto screen_in = [&](Lang l) {
        const std::wstring title = w.windowTitle().toStdWString();
        return language() == l && w.status_is(Str::StatusReady) && w.status() == tr(Str::StatusReady, l) &&
               w.info_line()->shown() == tr(Str::StatusReady, l) &&
               has_hangul(w.status()) == (l == Lang::Ko) && title == tr(Str::AppName, l) && !has_hangul(title) &&
               menus_in(l) && has_hangul(bar[0]->text().toStdWString()) == (l == Lang::Ko) && bar_in(l) &&
               overlay_menus_in(l) && panel_in(l);
    };
    const auto lang_action = [](Lang l) { return l == Lang::Ko ? Act::LangKo : Act::LangEn; };
    // type_levels (P8-R26, P8-R36; owner feedback 13-2, 14, 15; P9-R25: the right card's levels the Figma's), in both
    // languages and both themes (Settings' actions), at dpr 1.0 and 1.5: the right card render()ed into an image as
    // window_image's (RGB32 over the background), and ink_of in four boxes, each on its own ground (a blank pixel of
    // its left pad or of the value box: the panel, the box's value_box, a hovered header's fill): the first section
    // header's title (open; between its fold icon and its right pad, where the scroll bar's knob lies; title_font in
    // title), exposure_ev's name column (name_font in name), the small line ("advanced") under film_exposure_ev's name
    // (its whole device rows; design_font(kSmallFont, Light) in dim), exposure_ev's number (the value box less its
    // edges; value_font in value); and the
    // left card the same way, History rows set on the list as for the -history picture: an older row in secondaryText
    // on the panel, the current row on its white pill (the pill less its rounded ends); and the scopes card's switch's
    // unchosen word (Waveform) on its field track. The Navigator header's Fit · 100% · 300%: kLabelFont Regular
    // (view_buttons). (a) Each ink within 8 per channel of ink_of the same text drawn by text_sample in its level's
    // font and token on that ground at that dpr (thin stems cover no whole pixel, so not the token itself: pre-flight
    // F44), drawn as the widget draws it (Task 15b: as_widgets, and from the same horizontal sub-pixel phase); (b) ink
    // rows title > name > small line, and where two rows tie, ink height (Ink::height, to a fraction of a row) decides
    // (2026-11-19: with the TrueType Pretendard, Korean title 9 and name 8 each cover 8 rows at dpr 1.0, heights about
    // 6.5 and 5.8; the CFF's darkened stems had given the title more rows); (c, Task 15 fix round 1: the weight) each
    // ink's amount within 3 % of that reference's (Task 15b fix round 1, review M3; was 6 %), every reference Regular
    // (P8-R36; Task 15b measured
    // 0.996-1.003 in the right weight, 0.81-0.96 against Medium, 0.70-0.90 against DemiBold); (d, P8-R36: the size) at
    // dpr 1.5 each ink's rows within one of the same text in the same font at_design (its design number in logical px,
    // P9-R24); (e, fix round 1, review M4: the tracking) film_exposure_ev's name (above its small line) as wide as
    // the same name tracked kDesignTracking % within one device column, and nearer to it than to the name untracked
    // whenever those two differ (tracking=<drawn>/<tracked>/<untracked> on the line). film's name QLabel and
    // scan_film's Switch (P9-R25: design_font, kPanelFont and kSmallFont: English Martian Mono Light, Korean Pretendard
    // Regular, tracked kDesignTracking %); Active and Inactive WindowText the shown theme's name, Disabled the theme's
    // own. A failure is named <part>@<lang>/<theme>/<dpr>; the line shows each box's rows/colour at dpr 1.5, English,
    // Dark Gray. Then the language and theme it started in, and no History rows.
    {
        using namespace theme;
        const ThemeName theme_was = style::current_theme();
        const Lang config_was = w.config_language;
        QWidget *right = w.right_panel(), *left = w.left_panel();
        HistoryList* list = w.history_list();
        Panel& panel = w.adjustments();
        const QSize size_was = w.size();
        if (kMac) w.resize(1500, 940), settle(100);   // a laptop's screen gives a lower window, the last rows out of sight
        const Vec2 xy{0.3127, 0.3290};
        const auto step = [&](std::string_view id, double v) {
            RenderSettings s;
            set_value(s, id, v, xy);
            return step_label(id, s, xy, panel.profiles());
        };
        const std::vector<const SectionHeader*> heads = headers_in(right);
        const SliderRow *ev = panel.slider("exposure_ev"), *film_ev = panel.slider("film_exposure_ev");
        const QWidget* film_row = panel.control_widget("film");
        const QWidget* names[] = {film_row ? film_row->parentWidget()->findChild<QLabel*>(
                                                 QString(), Qt::FindDirectChildrenOnly)
                                           : nullptr,
                                  qobject_cast<const QCheckBox*>(panel.control_widget("scan_film"))};
        const auto theme_act = [](ThemeName t) {
            return t == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray;
        };
        std::string bad, shown;
        const auto fail = [&](const std::string& part) { bad += (bad.empty() ? "" : ",") + part; };
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const ThemeName t : {ThemeName::DarkGray, ThemeName::LightGray}) {
                w.action(lang_action(l))->trigger();
                w.action(theme_act(t))->trigger();
                settle(50);
                list->set_rows({std::wstring(tr(Str::HistoryStart)), step("halation_active", 0),
                                step("exposure_ev", 0.3), step("halation_active", 1)},
                               2);
                settle(50);   // the list's new height laid out
                const Colours& u = style::ui();
                const std::string where = std::string(l == Lang::Ko ? "@ko" : "@en") +
                                          (t == ThemeName::LightGray ? "/light" : "/dark");
                for (const QWidget* n : names) {
                    const QFont f = n ? n->font() : QFont();
                    const bool en = l == Lang::En;
                    if (!n || f.weight() != (en ? QFont::Light : QFont::Normal) ||
                        f.families().value(0) != (en ? QStringLiteral("Martian Mono") : QStringLiteral("Pretendard")) ||
                        f.pixelSize() != (n == names[0] ? kPanelFont : kSmallFont) ||
                        f.letterSpacingType() != QFont::PercentageSpacing || f.letterSpacing() != kDesignTracking ||
                        n->palette().color(QPalette::Active, QPalette::WindowText) != style::colour(u.name) ||
                        n->palette().color(QPalette::Inactive, QPalette::WindowText) != style::colour(u.name) ||
                        n->palette().color(QPalette::Disabled, QPalette::WindowText) !=
                            style::palette().color(QPalette::Disabled, QPalette::WindowText))
                        fail(std::string(n == names[0] ? "film_label" : "scan_switch") + where);
                }
                int views = 0;   // the Navigator header's Fit · 100% · 300%: kLabelFont Regular, untracked
                for (const QToolButton* b : left->findChildren<QToolButton*>())
                    for (const Act a : {Act::Fit, Act::ActualSize, Act::Zoom300})
                        if (b->defaultAction() == w.action(a) && b->font().weight() == QFont::Normal &&
                            b->font().pixelSize() == type_px(kLabelFont))
                            ++views;
                if (views != 3) fail("view_buttons" + where);
                if (heads.empty() || !heads[0]->open() || !ev || !film_ev || list->rows() != 4) {
                    fail("widgets" + where);
                    continue;
                }
                // plan 20 task 5: the Lens Corrections section lies between Crop & Rotate and Exposure, so the Exposure header (the third) is the one
                // seen together with its rows; the panel is scrolled to it
                const SectionHeader* head = heads.size() > 2 ? heads[2] : heads[0];
                w.adjustments().verticalScrollBar()->setValue(head->mapTo(w.adjustments().widget(), QPoint(0, 0)).y());
                settle(50);
                for (const double dpr : {1.0, 1.5}) {
                    const auto drawn = [&](QWidget* root) {
                        QImage img(qRound(root->width() * dpr), qRound(root->height() * dpr), QImage::Format_RGB32);
                        img.setDevicePixelRatio(dpr);
                        img.fill(style::colour(u.background));
                        root->render(&img);
                        return img;
                    };
                    const QImage right_img = drawn(right), left_img = drawn(left);
                    // `in`'s card and its image; `r` (logical, in widget `in`) as the whole device px inside it; a
                    // point's device pixel.
                    const auto root_of = [&](const QWidget* in) -> const QWidget* {
                        return left->isAncestorOf(in) ? left : right;
                    };
                    const auto image_of = [&](const QWidget* in) -> const QImage& {
                        return root_of(in) == left ? left_img : right_img;
                    };
                    const auto device = [&](const QWidget* in, QRectF r) {
                        r.translate(QPointF(in->mapTo(root_of(in), QPoint(0, 0))));
                        return QRect(QPoint(int(std::ceil(r.left() * dpr)), int(std::ceil(r.top() * dpr))),
                                     QPoint(int(std::floor(r.right() * dpr)) - 1,
                                            int(std::floor(r.bottom() * dpr)) - 1));
                    };
                    const auto pixel = [&](const QWidget* in, QPointF p) {
                        p += QPointF(in->mapTo(root_of(in), QPoint(0, 0)));
                        return image_of(in).pixel(int(std::floor(p.x() * dpr)), int(std::floor(p.y() * dpr)));
                    };
                    struct Piece {
                        const char* part;
                        Ink ink, want;
                        int design_rows;   // (d): the text at its design size
                    };
                    // A text drawn from x (logical, in `in`) starts this far from a whole device px of the image;
                    // the reference starts as far from one (its x, 4 logical px, is whole at dpr 1.0 and 1.5), so its
                    // glyphs take the same horizontal sub-pixel variants (Task 15b: at the small sizes of P8-R36 a
                    // reference on another phase differed by up to 17 levels at dpr 1.0).
                    const auto phase = [&](const QWidget* in, double x) {
                        const double d = (in->mapTo(root_of(in), QPoint(0, 0)).x() + x) * dpr;
                        return QPointF(d - std::round(d), 0);
                    };
                    const auto piece = [&](const char* part, const QWidget* in, QRectF box, QPointF blank, double x,
                                           const QFont& f, int design, const QString& text, uint32_t token) {
                        const QRgb ground = pixel(in, blank);
                        const auto sample = [&](const QFont& sf) {
                            return text_sample(sf, text, dpr, phase(in, x), false, QColor(ground),
                                               style::colour(token), false, true);
                        };
                        const QImage ref = sample(f), size = sample(at_design(f, design));
                        return Piece{part, ink_of(image_of(in), device(in, box), ground),
                                     ink_of(ref, ref.rect(), ground), ink_of(size, size.rect(), ground).rows};
                    };
                    const double column = kPanelPad + kNameColumn + kNameGap / 2.0;   // the names, short of the track
                    const double title_x = kPanelPad + kFoldWidth + kFoldTitleGap / 2.0;
                    const SliderRow::NameLayout n = film_ev->name_layout();
                    const QFont sub_font = style::design_font(kSmallFont, QFont::Light), value_font = ev->value_font();
                    const QFontMetricsF nm(film_ev->name_font()), sm(sub_font);
                    const double sub_y = (film_ev->height() - n.lines * nm.height() - sm.height()) / 2 +
                                         n.lines * nm.height();   // SliderRow::paintEvent's small line
                    const QRectF box = ev->value_rect();
                    // History rows 1 (older, secondaryText) and 2 (current, on the pill), in the list.
                    const auto row = [&](size_t k) {
                        return QRectF(0, list->row_centre(k).y() - kRowHeight / 2.0, list->width(), kRowHeight);
                    };
                    const QRectF older = row(1), current = row(2);
                    const double pill_in = kRowPillInset + kRowPillRadius;   // past the pill's rounded ends
                    // Where each text starts (logical, in its widget), as the widget draws it: the title after the
                    // chevron; a name, the small line and the value right-aligned (QPainter::drawText's AlignRight:
                    // the right edge less the advance); a History row on a whole device px (style::snapped).
                    const auto right_aligned = [](double right, const QFont& f, const QString& t) {
                        return right - QFontMetricsF(f).horizontalAdvance(t);
                    };
                    const double list_x = list->mapTo(left, QPoint(0, 0)).x(),
                                 row_x = std::round((list_x + kRowIndent) * dpr) / dpr - list_x;
                    const QFont name_font = ev->name_font(), seg_font = style::font(kSegSmallFont);
                    const QString name = qs(tr(ev->control().label)), sub = qs(tr(Str::Advanced)),
                                  value = qs(box_text(ev->control(), ev->value()));
                    // The scopes card's switch: its unchosen word (Waveform; draw_label centres it), on the field track
                    // between the chosen cell's pill and the track's rounded end.
                    const Segmented* seg = w.scope_card()->scope_switch();
                    const QRectF cell = seg->cell(1);
                    const QString word = seg->text(1);
                    const Piece pieces[] = {
                        piece("title", head, QRectF(title_x, 0, head->title_room(), head->height()),   // plan 14c: short of the section's ↺
                              QPointF(kPanelPad / 2.0, head->height() / 2.0), kPanelPad + kFoldWidth + kFoldTitleGap,
                              head->title_font(), kPanelTitleFont, qs(tr(head->title())), u.title),
                        piece("name", ev, QRectF(0, 0, column, ev->height()),
                              QPointF(kPanelPad / 2.0, ev->height() / 2.0),
                              right_aligned(kPanelPad + kNameColumn, name_font, name), name_font, ev->name_layout().px,
                              name, u.name),
                        piece("sub", film_ev, QRectF(0, sub_y, column, film_ev->height() - sub_y),
                              QPointF(kPanelPad / 2.0, film_ev->height() / 2.0),
                              right_aligned(kPanelPad + kNameColumn, sub_font, sub), sub_font, kSmallFont, sub, u.dim),
                        piece("value", ev, box.adjusted(2, 2, -2, -2), QPointF(box.left() + 2, box.center().y()),
                              right_aligned(box.right() - kBoxTextPad, value_font, value), value_font, kPanelFont,
                              value, u.value),
                        piece("row", list, older.adjusted(kRowPillInset, 0, -kRowPillInset, 0),
                              QPointF(kRowPillInset / 2.0, older.center().y()), row_x, style::font(kRowFont), kRowFont,
                              QString::fromStdWString(list->text(1)), u.secondary_text),
                        piece("current", list, current.adjusted(pill_in, 1, -pill_in, -1),
                              QPointF(pill_in + 1, current.center().y()), row_x, style::font(kRowFont), kRowFont,
                              QString::fromStdWString(list->text(2)), u.on_selection),
                        piece("switch", seg, cell.adjusted(kSegInset + 1, 2, -kSegSmallHeight / 2.0, -2),
                              QPointF(cell.left() + kSegInset + 2, cell.center().y()),
                              cell.center().x() - QFontMetricsF(seg_font).horizontalAdvance(word) / 2, seg_font,
                              kSegSmallFont, word, u.secondary_text)};
                    const std::string at = where + (dpr == 1.0 ? "/1.0" : "/1.5");
                    for (const Piece& p : pieces) {
                        const QRgb a = p.ink.colour, b = p.want.colour;
                        if (p.ink.rows == 0 || std::abs(qRed(a) - qRed(b)) > 8 ||
                            std::abs(qGreen(a) - qGreen(b)) > 8 || std::abs(qBlue(a) - qBlue(b)) > 8)
                            fail(std::string(p.part) + "_ink=" + QColor(p.ink.colour).name().toStdString() + "/" +
                                 QColor(p.want.colour).name().toStdString() + at);
                        const double weight = p.want.amount > 0 ? p.ink.amount / p.want.amount : 0;
                        if (std::abs(weight - 1) > 0.03)
                            fail(std::string(p.part) + "_weight=" + QString::number(weight, 'f', 3).toStdString() +
                                 at);
                        if (dpr == 1.5 && std::abs(p.ink.rows - p.design_rows) > 1)
                            fail(std::string(p.part) + "_size=" + std::to_string(p.ink.rows) + "/" +
                                 std::to_string(p.design_rows) + at);
                    }
                    const auto taller = [](const Ink& a, const Ink& b) {   // (b): rows, then height where they tie
                        return std::pair{a.rows, a.height} > std::pair{b.rows, b.height};
                    };
                    if (!(taller(pieces[0].ink, pieces[1].ink) && taller(pieces[1].ink, pieces[2].ink))) {
                        std::string rows = "rows=";
                        for (int k = 0; k < 3; ++k)
                            rows += std::to_string(pieces[k].ink.rows) + ":" +
                                    QString::number(pieces[k].ink.height, 'f', 2).toStdString() + (k < 2 ? "/" : "");
                        fail(rows + at);
                    }
                    // (e) the tracking: film_exposure_ev's name line (above its small line), against references made
                    // from style::font, not style::name_font.
                    const QString film_name = qs(tr(film_ev->control().label));
                    const QRgb film_ground = pixel(film_ev, QPointF(kPanelPad / 2.0, film_ev->height() / 2.0));
                    const auto width_at = [&](int tracking) {
                        QFont f = film_ev->name_font();
                        f.setLetterSpacing(QFont::PercentageSpacing, tracking);
                        const QImage r = text_sample(
                            f, film_name, dpr, phase(film_ev, right_aligned(kPanelPad + kNameColumn, f, film_name)),
                            false, QColor(film_ground), style::colour(u.name), false, true);
                        return ink_of(r, r.rect(), film_ground).width;
                    };
                    const int drawn_w =
                                  ink_of(image_of(film_ev), device(film_ev, QRectF(0, 0, column, sub_y)), film_ground)
                                      .width,
                              tracked_w = width_at(kDesignTracking), untracked_w = width_at(100);
                    const std::string tracking = std::to_string(drawn_w) + "/" + std::to_string(tracked_w) + "/" +
                                                 std::to_string(untracked_w);
                    if (std::abs(drawn_w - tracked_w) > 1 ||
                        (tracked_w != untracked_w && std::abs(drawn_w - tracked_w) >= std::abs(drawn_w - untracked_w)))
                        fail("tracking=" + tracking + at);
                    if (l == Lang::En && t == ThemeName::DarkGray && dpr == 1.5) {
                        shown.clear();
                        for (const Piece& p : pieces)
                            shown += std::string(" ") + p.part + "=" + std::to_string(p.ink.rows) + "/" +
                                     QColor(p.ink.colour).name().toStdString();
                        shown += " tracking=" + tracking;
                    }
                }
            }
        w.action(lang_action(lang))->trigger();
        w.action(theme_act(theme_was))->trigger();
        w.config_language = config_was;
        list->set_rows({}, 0);
        settle(100);
        w.resize(size_was);
        check("type_levels", bad.empty(), bad.empty() ? "ok" : bad);
        line += shown;
    }
    // type_scale (P8-R36, owner feedback 15; P9-R24, owner 2026-11-18: its size undone): Qt's logical dpi is 96,
    // QMenu's class font is the menu bar's size, every design number's font is drawn at N logical px in the levels'
    // order (below), and at dpr 1.5 the menu bar's first title (P9-R25: menu_font, kMenuFont), Library in the top bar's
    // switch (P9-R25: its text_font, kModeFont, in mode_off) and the info line's message (kInfoFont; no photo: Ready)
    // are as many ink rows, within one, as the same text in the same font at_design (N logical px) drawn by text_sample
    // at dpr 1.5. "<part>=<rows>/<reference>".
    {
        using namespace theme;
        const double dpr = 1.5;
        const Colours& u = style::ui();
        std::string got = "dpi=" + std::to_string(w.logicalDpiY());
        bool ok = w.logicalDpiY() == (kMac ? 72 : 96) && QApplication::font("QMenu").pixelSize() == w.menuBar()->font().pixelSize();
        // Every design number in use is drawn at N whole logical px (QFontInfo: the size the font engine was made at;
        // P9-R24, was lround(N / 1.5)), and, as drawn (P9-R25, the Figma spec 16: the drawn right card at its own
        // smaller sizes): the left titles 14 > the menus = History rows = the app font = the info line 13 > 12 (the
        // scopes' and the Navigator's buttons) > small lines = the scopes' footer 11 > the right titles = Library |
        // Develop 9 > names = values 8 > the right card's small text 7 (px=<14>/<13>/<12>/<11>/<9>/<8>/<7> on the
        // line).
        const auto drawn = [](const QFont& f) { return QFontInfo(f).pixelSize(); };
        for (const int d : {kAppFont, kExportFont, kModeFont, kInfoFont, kTitleFont, kLabelFont, kSubFont, kValueFont,
                            kRowFont, kSegFont, kSegSmallFont, kScopeFoot, kMenuFont, kPanelTitleFont, kPanelFont,
                            kSmallFont})
            if (drawn(style::font(d)) != d) {
                ok = false;
                got += " font" + std::to_string(d) + "=" + std::to_string(drawn(style::font(d)));
            }
        for (const int d : {kOverlayNameFont, kOverlayFont})
            if (drawn(style::mono_font(d)) != d) {
                ok = false;
                got += " mono" + std::to_string(d) + "=" + std::to_string(drawn(style::mono_font(d)));
            }
        const SliderRow* ev = w.adjustments().slider("exposure_ev");
        const std::vector<const SectionHeader*> right_heads = headers_in(w.right_panel());
        const int title_px = drawn(style::font(kTitleFont)), row_px = drawn(style::font(kRowFont)),
                  twelve_px = drawn(style::font(kSegFont)), sub_px = drawn(style::font(kSubFont)),
                  head_px = right_heads.empty() ? 0 : drawn(right_heads[0]->title_font()),
                  name_px = drawn(ev->name_font()), small_px = drawn(style::design_font(kSmallFont, QFont::Light));
        ok = ok && title_px > row_px && row_px == drawn(QApplication::font("QMenu")) &&
             row_px == drawn(w.menuBar()->font()) && row_px == drawn(QApplication::font()) &&
             row_px == drawn(style::font(kInfoFont)) && row_px > twelve_px &&
             twelve_px == drawn(style::font(kLabelFont)) && twelve_px > sub_px &&
             sub_px == drawn(style::font(kScopeFoot)) && sub_px > head_px && head_px == drawn(modes->text_font()) &&
             head_px > name_px && name_px == drawn(ev->value_font()) && name_px > small_px;
        got += " px=" + std::to_string(title_px);
        for (const int px : {row_px, twelve_px, sub_px, head_px, name_px, small_px}) got += "/" + std::to_string(px);
        // The ink in r (logical, in `in`) on the ground at `blank`.
        const auto part = [&](const char* name, QWidget* in, QRectF r, QPointF blank, const QFont& f, int design,
                              const QString& text, uint32_t token) {
            QImage img(qRound(in->width() * dpr), qRound(in->height() * dpr), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(style::colour(u.background));
            in->render(&img);
            const QRgb ground = img.pixel(int(blank.x() * dpr), int(blank.y() * dpr));
            const QRect box(QPoint(int(std::ceil(r.left() * dpr)), int(std::ceil(r.top() * dpr))),
                            QPoint(int(std::floor(r.right() * dpr)) - 1, int(std::floor(r.bottom() * dpr)) - 1));
            const int rows = ink_of(img, box, ground).rows;
            const QImage ref = text_sample(at_design(f, design), text, dpr, {}, false, QColor(ground),
                                           style::colour(token), false, true);
            const int want = ink_of(ref, ref.rect(), ground).rows;
            got += std::string(" ") + name + "=" + std::to_string(rows) + "/" + std::to_string(want);
            ok = ok && rows > 0 && std::abs(rows - want) <= 1;
        };
        QMenuBar* menu = w.menuBar();
        const QRectF title = QRectF(menu->actionGeometry(bar[0])).adjusted(1, 2, -1, -2);
        part("menu", menu, title, QPointF(title.left() + 1, title.center().y()), menu->font(), kMenuFont,
             QString(bar[0]->text()).remove(u'&'), u.menu_text);
        // Library's cell inside the track (Develop's pill is in the other cell), clear of its rounded end; the ground
        // in that end, before any word.
        part("top_bar", modes, modes->cell(0).adjusted(kModeTrack / 2.0, 2, 0, -2),
             QPointF(kModeTrack / 4.0, modes->height() / 2.0), modes->text_font(), kModeFont, modes->text(0),
             u.mode_off);
        InfoLine* info = w.info_line();
        part("info", info, QRectF(info->rect()).adjusted(0, 2, 0, -1), QPointF(1, info->height() / 2.0),
             style::font(kInfoFont), kInfoFont, QString::fromStdWString(info->shown()), u.dim);
        check("type_scale", ok, got);
    }
    const QImage shot = w.grab().toImage(), panel_shot = w.right_panel()->grab().toImage();
    std::optional<bool> png_saved;
    if (!o.out.empty()) {   // the first screen (no photo: the canvas's place is the card's panel)
        png_saved = window_image(w, w.devicePixelRatioF()).save(QString::fromStdWString(o.out.wstring()));
        // P8-R16: beside X.png, X-100.png (the window at dpr 1.0); X-zoom-100.png and X-zoom-150.png (the right card's
        // top 240 logical px at dpr 1.0 and 1.5, each device px 4 x 4); X-text.png (the slider-name samples at dpr 1.0
        // and 1.5, each drawn over its outline, text on panel, 4 x 4).
        const auto beside = [&](const wchar_t* suffix) {
            return QString::fromStdWString(
                (o.out.parent_path() / (o.out.stem().wstring() + suffix + o.out.extension().wstring())).wstring());
        };
        const auto zoomed = [](QImage img) {   // 4 x 4 per pixel, at ratio 1 so QPainter draws it pixel for pixel
            img = img.scaled(img.size() * 4, Qt::IgnoreAspectRatio, Qt::FastTransformation);
            img.setDevicePixelRatio(1);
            return img;
        };
        bool saved = *png_saved && window_image(w, 1.0).save(beside(L"-100"));
        const QRect top(w.right_panel()->mapTo(&w, QPoint(0, 0)), QSize(w.right_panel()->width(), 240));
        for (const double dpr : {1.0, 1.5}) {
            const QRect device(QPoint(int(std::round(top.left() * dpr)), int(std::round(top.top() * dpr))),
                               QPoint(int(std::round((top.right() + 1) * dpr)) - 1,
                                      int(std::round((top.bottom() + 1) * dpr)) - 1));
            saved = saved &&
                    zoomed(window_image(w, dpr).copy(device)).save(beside(dpr == 1.0 ? L"-zoom-100" : L"-zoom-150"));
        }
        std::vector<QImage> strips;
        for (const double dpr : {1.0, 1.5})
            for (const QString& t : samples)
                for (const bool outline : {false, true})
                    strips.push_back(zoomed(text_sample(style::design_font(theme::kPanelFont, QFont::Light), t, dpr, {},
                                                        outline, style::colour(style::ui().panel),
                                                        style::colour(style::ui().text), false)));
        int sheet_w = 0, sheet_h = 0;
        for (const QImage& s : strips) sheet_w = std::max(sheet_w, s.width()), sheet_h += s.height();
        QImage sheet(sheet_w, sheet_h, QImage::Format_RGB32);
        sheet.fill(style::colour(style::ui().panel));
        {
            QPainter p(&sheet);
            int y = 0;
            for (const QImage& s : strips) p.drawImage(0, y, s), y += s.height();
        }
        // Task 9 fix round 1 (design must-fix 2): the History rows the owner pointed at, at the window's ratio and at
        // 1.0 (X-history.png, X-history-100.png): one undone (dim) row above the current one and two below it. The rows
        // are set on the list alone (no photo, no step) and cleared afterwards, so the window is as it was.
        {
            const Vec2 xy{0.3127, 0.3290};
            const auto label = [&](std::string_view id, double v) {
                RenderSettings s;
                set_value(s, id, v, xy);
                return step_label(id, s, xy, w.adjustments().profiles());
            };
            HistoryList* list = w.history_list();
            list->set_rows({std::wstring(tr(Str::HistoryStart)), label("halation_active", 0), label("exposure_ev", 0.3),
                            label("halation_active", 1)},
                           2);
            settle(50);   // the list's new height laid out
            saved = saved && window_image(w, w.devicePixelRatioF()).save(beside(L"-history")) &&
                    window_image(w, 1.0).save(beside(L"-history-100"));
            list->set_rows({}, 0);
            settle(50);
        }
        png_saved = saved && sheet.save(beside(L"-text"));
    }
    // P7-R15 with a scratch app.json beside the exe (under build\, never the user's): the language change and the
    // close save the whole AppConfig.
    const std::filesystem::path scratch =
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-shell-app.json";
    std::error_code ec;
    std::filesystem::remove(scratch, ec);
    w.config_path = scratch;
    line += lang == Lang::Ko ? " lang=ko" : " lang=en";
    check("first", screen_in(lang) && w.action(lang_action(lang))->isChecked());
    w.action(lang_action(other))->trigger();
    settle(100);
    const bool switched = screen_in(other) && w.action(lang_action(other))->isChecked() &&
                          w.grab().toImage() != shot && w.right_panel()->grab().toImage() != panel_shot;
    names_there = names_fit();
    titles_there = titles_fit();
    const bool scope_there = scope_card_in(other);
    const bool head_fits_there = scope_head_fits(other);
    const bool carry_there = carry_in(other);
    const bool ae_there = ae_in(other);
    const bool gamut_there = gamut_in(other);
    const bool gamut_names_there = gamut_names_in(other);
    w.action(lang_action(lang))->trigger();
    settle(100);
    check("switch", switched && screen_in(lang) && w.grab().toImage() == shot &&
                        w.right_panel()->grab().toImage() == panel_shot);
    check("scope_card", scope_here && scope_there, !scope_here ? "this_lang" : !scope_there ? "other_lang" : "ok");
    check("scope_head_fit", head_fits_here && head_fits_there, "room=" + head_room);
    check("carry_menu", carry_here && carry_there, !carry_here ? "this_lang" : !carry_there ? "other_lang" : "ok");
    check("ae_menu", ae_here && ae_there, !ae_here ? "this_lang" : !ae_there ? "other_lang" : "ok");
    check("gamut_menu", gamut_here && gamut_there, !gamut_here ? "this_lang" : !gamut_there ? "other_lang" : "ok");
    check("gamut_names", gamut_names_here && gamut_names_there, !gamut_names_here ? "this_lang" : !gamut_names_there ? "other_lang" : "ok");
    const bool saved_on_switch = std::filesystem::exists(scratch) && load_app_config(scratch).language == lang;
    check("slider_names", names_here.empty() && names_there.empty(),
          names_here.empty() && names_there.empty() ? "ok" : names_here + names_there);
    check("nav_titles", titles_here.empty() && titles_there.empty(),
          titles_here.empty() && titles_there.empty() ? "ok(gaps=" + title_gaps + ")" : titles_here + titles_there);

    // Modes and panels: Grid and Loupe hide the right panel, F7 / F8 switch one, Tab hides both when either shows
    // (P7-R9); P9-R15: Grid hides the canvas and turns Up / Down on; Library is the last Library view (pressed in Grid,
    // Grid again).
    struct Step {
        Act act;
        Mode mode;
        bool left, right;
    };
    const Step steps[] = {
        {Act::Library, Mode::Grid, true, false},         {Act::Grid, Mode::Grid, true, false},
        {Act::Loupe, Mode::Loupe, true, false},          {Act::Develop, Mode::Develop, true, true},
        {Act::LeftPanel, Mode::Develop, false, true},    {Act::LeftPanel, Mode::Develop, true, true},
        {Act::RightPanel, Mode::Develop, true, false},   {Act::RightPanel, Mode::Develop, true, true},
        {Act::SidePanels, Mode::Develop, false, false},  {Act::SidePanels, Mode::Develop, true, true},
        {Act::LeftPanel, Mode::Develop, false, true},    {Act::SidePanels, Mode::Develop, false, false},
        {Act::SidePanels, Mode::Develop, true, true},    {Act::Loupe, Mode::Loupe, true, false},
        {Act::RightPanel, Mode::Loupe, true, false},     {Act::Develop, Mode::Develop, true, false},
        {Act::RightPanel, Mode::Develop, true, true},    {Act::Library, Mode::Loupe, true, false},
        {Act::Develop, Mode::Develop, true, true},
        // owner 2026-12-25: G and C keep the side the user is on: Develop's right panel stays; E there is one photo again, in Develop
        {Act::Grid, Mode::Grid, true, true},             {Act::Compare, Mode::Compare, true, true},
        {Act::Loupe, Mode::Develop, true, true},         {Act::Grid, Mode::Grid, true, true},
        {Act::Library, Mode::Loupe, true, false},        {Act::Develop, Mode::Develop, true, true},
        {Act::Compare, Mode::Compare, true, true},       {Act::Develop, Mode::Develop, true, true},
    };
    // The current mode's action is checked (the others not), Library in Grid and Loupe; F7 / F8 are checked when on.
    const auto mode_is = [&](Mode m, bool develop) {
        const bool grid = m == Mode::Grid;
        return w.mode() == m && w.action(Act::Grid)->isChecked() == grid &&
               w.action(Act::Loupe)->isChecked() == (m == Mode::Loupe) &&
               w.action(Act::Develop)->isChecked() == (m == Mode::Develop) &&
               w.action(Act::Library)->isChecked() == !develop && w.in_develop() == develop &&
               w.canvas()->isHidden() == (grid || m == Mode::Compare) &&
               w.action(Act::RowUp)->isEnabled() == grid && w.action(Act::RowDown)->isEnabled() == grid;
    };
    w.set_mode(Mode::Grid);   // the last Library view, whatever the tests above left
    w.set_mode(Mode::Develop);
    bool modes_ok = mode_is(Mode::Develop, true) && w.left_panel()->isVisible() && w.right_panel()->isVisible() &&
                    w.action(Act::LeftPanel)->isChecked() && w.action(Act::RightPanel)->isChecked();
    bool develop = true;
    for (const Step& s : steps) {
        w.action(s.act)->trigger();
        if (s.act == Act::Develop) develop = true;
        else if (s.act == Act::Library || (s.act == Act::Loupe && s.mode == Mode::Loupe)) develop = false;
        modes_ok = modes_ok && mode_is(s.mode, develop) && w.left_panel()->isVisible() == s.left &&
                   w.right_panel()->isVisible() == s.right && w.action(Act::LeftPanel)->isChecked() == s.left;
    }
    check("modes", modes_ok);

    // A drop on the canvas (P9-R6, F17; no GPU here, so nothing is decoded). A photo the test writes beside the exe (a
    // text file x.ARW) opens: the title names it, the info line shows its sentence with no message, which names no
    // file (P8-R27). A file that does not exist opens nothing: StatusNoPhotos, the title kept. The canvas itself takes
    // both (Qt would hand a refused drag on to the main window). recent_saved: the folder dropped opens and goes to the
    // top of Recent Folders; with no catalog open (none here) the list is in memory only, never in app.json (P9-R26).
    canvas->on_drop = [&canvas_took, on_drop = canvas->on_drop](const std::vector<std::filesystem::path>& p) {
        canvas_took = true;
        on_drop(p);
    };
    const std::filesystem::path drop_dir =
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-shell-drop";
    std::filesystem::create_directories(drop_dir, ec);
    std::ofstream(drop_dir / L"x.ARW", std::ios::binary) << "This is a text file, not a RAW.\n";
    const auto drop = [&](const QUrl& url) {
        canvas_took = false;
        QMimeData mime;
        mime.setUrls({url});
        QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(canvas, &enter);
        QDropEvent dropped(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(canvas, &dropped);
        return canvas_took && enter.isAccepted() && dropped.isAccepted();
    };
    const auto local = [](const std::filesystem::path& p) { return QUrl::fromLocalFile(qs(p.wstring())); };
    const QString x_title = qs(std::wstring(tr(Str::AppName)) + std::wstring(tr(Str::TitleSeparator)) + L"x.ARW");
    settle(100);   // plan 14c: the layout of the mode the "modes" check ended in (the Info card at the right in Library) is made: the info line is 508 wide, not 183, so the sentence fits
    const bool x_opened = drop(local(drop_dir / L"x.ARW")) && w.windowTitle() == x_title && w.status().empty() &&
                          !w.info_line()->shown().empty() &&
                          w.info_line()->shown().find(L"x.ARW") == std::wstring::npos;
    const bool missing_kept = drop(QUrl(QStringLiteral("file:///C:/사진/_DSC0001.ARW"))) &&
                              w.status_is(Str::StatusNoPhotos) && w.windowTitle() == x_title;
    check("drop", x_opened && missing_kept, x_opened && missing_kept ? "ok" : x_opened ? "missing_file" : "photo");
    const std::vector<std::filesystem::path> dropped_dir{normal_path(drop_dir)};
    const auto scratch_text = [&] {
        std::ifstream in(scratch, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    check("recent_saved", drop(local(drop_dir)) && w.windowTitle() == x_title &&
                              w.source().name == L"selftest-shell-drop" && w.recent_folders() == dropped_dir &&
                              !scratch_text().empty() && scratch_text().find("recent_folders") == std::string::npos);
    std::filesystem::remove(drop_dir / L"x.ARW", ec);
    std::filesystem::remove(drop_dir, ec);

    // export_commits (fix round 1): Export takes the settings only after an open value box has committed what was
    // typed in it (the dialog would take its focus only later). No photo renders here, so Export stops at "no photo";
    // the typed value must already be in the window's settings and the box closed.
    {
        SliderRow* ev = w.adjustments().slider("exposure_ev");
        const QPointF p = ev->value_rect().center();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(ev, t, p));
            QCoreApplication::sendEvent(ev, e.get());
        }
        const bool opened = ev->editor() != nullptr;
        if (opened) ev->editor()->insert(QStringLiteral("1.5"));
        w.action(Act::Export)->trigger();
        check("export_commits", opened && !ev->editor() && w.settings().exposure_ev == 1.5 &&
                                    w.status_is(Str::ErrorExportNoPhoto));
    }

    const auto about_in = [](Lang l) {
        const std::wstring_view text = tr(Str::AboutText, l);
        for (const wchar_t* word :
             {L"spektrafilm", L"SpektraLab", L"Qt", L"LGPL", L"LibRaw", L"Pretendard", L"Martian Mono",
              L"Open Font License"})
            if (text.find(word) == text.npos) return false;
        return true;
    };
    check("about", about_in(Lang::En) && about_in(Lang::Ko));

    // P7-R13: the dialog's first choice and the TIFF switch; opening it makes no folder.
    const std::filesystem::path pictures =
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-shell-pictures";
    std::filesystem::remove_all(pictures, ec);
    {
        OldDialog d(nullptr, DRIVE L"/사진/_DSC0001.ARW", pictures, NameTokens{L"_DSC0001", L"", L"", L""},
                       kDefaultTemplate);
        const OldChoice first = d.choice();
        d.set_tiff(true);
        const OldChoice tiff = d.choice();
        check("export_dialog", first.path == std::filesystem::path(DRIVE L"/Export_JPG/_DSC0001.jpg") && !first.tiff &&   // plan 29 task 3: below the parent of the photo's folder
                                   first.quality == 95 && tiff.path == std::filesystem::path(DRIVE L"/Export_TIFF/_DSC0001.tif") &&
                                   tiff.tiff && first.default_path && !first.open_after);
        // Every text of the export dialog, the About box and the error box (a load error, the usage error) is the
        // table's in this language, none Qt's own (no Qt translations are loaded, so a standard button would read
        // English in Korean). None is shown.
        const QComboBox* format = d.findChild<QComboBox*>(QStringLiteral("format"));
        const QDialogButtonBox* box = d.findChild<QDialogButtonBox*>();
        const QList<QAbstractButton*> buttons = box->buttons();
        const auto role_text = [&](QDialogButtonBox::ButtonRole role) {
            for (QAbstractButton* b : buttons)
                if (box->buttonRole(b) == role) return b->text();
            return QString();
        };
        const std::unique_ptr<QMessageBox> about = w.about_box();
        const QList<QAbstractButton*> about_buttons = about->buttons();
        const std::unique_ptr<QMessageBox> error = error_box(qs(tr(Str::ErrorLoad, lang)), &w);
        const QList<QAbstractButton*> error_buttons = error->buttons();
        check("dialog_texts",
              format->count() == 3 && format->itemText(0) == qs(tr(Str::ExportJpeg, lang)) &&
                  format->itemText(1) == qs(tr(Str::ExportTiff, lang)) && buttons.size() == 2 &&
                  role_text(QDialogButtonBox::AcceptRole) == qs(tr(Str::ExportTitle, lang)) &&
                  role_text(QDialogButtonBox::RejectRole) == qs(tr(Str::Cancel, lang)) &&
                  d.findChild<QPushButton*>(QStringLiteral("folder_choose"))->text() == qs(tr(Str::ExportChoose, lang)) &&
                  d.windowTitle() == qs(tr(Str::ExportTitle, lang)) &&
                  (kMac || about->windowTitle() == qs(tr(Str::ActAbout, lang))) &&   // a Mac's message boxes have no title
                  about->text() == qs(tr(Str::AboutText, lang)) && about_buttons.size() == 1 &&
                  about_buttons[0]->text() == qs(tr(Str::Ok, lang)) &&
                  (kMac || error->windowTitle() == qs(tr(Str::AppName, lang))) && error_buttons.size() == 1 &&
                  error_buttons[0]->text() == qs(tr(Str::Ok, lang)) && !about->isVisible() && !error->isVisible());
        // I3 (plan 30 task 4): a bare name typed in Name goes in the default folder with the format's extension (TIFF here); a folder that is not a
        // full path gives no path and turns Export off.
        QLineEdit* field = d.findChild<QLineEdit*>(QStringLiteral("template"));
        QAbstractButton* export_button = nullptr;
        for (QAbstractButton* b : buttons)
            if (box->buttonRole(b) == QDialogButtonBox::AcceptRole) export_button = b;
        field->setText(QStringLiteral("kyoto"));
        const bool bare = d.choice().path == std::filesystem::path(DRIVE L"/Export_TIFF/kyoto.tif") && export_button->isEnabled();
        ExportSettings relative = d.settings();
        relative.default_path = false;
        relative.folder = L"not-a-full-path";
        d.set_settings(relative);
        check("export_field", bare && d.choice().path.empty() && !export_button->isEnabled());
    }
    // export_space (P10-R23): the Color space row under Format, its four names the same in both languages, showing the
    // constructor's (requested, app.json's) space unless JPEG does not allow it (ProPhoto RGB: sRGB shown, the entry off,
    // the request kept); TIFF shows the requested ProPhoto RGB again (fix round 1); only a pick changes the request; Tab
    // goes Format -> Color space -> JPEG quality (fix round 1).
    {
        std::string bad;
        const auto expect = [&](bool ok, const char* what) {
            if (!ok) bad += std::string(bad.empty() ? "" : ",") + what;
        };
        const NameTokens tokens{L"_DSC0001", L"", L"", L""};
        OldDialog adobe(nullptr, DRIVE L"/사진/_DSC0001.ARW", pictures, tokens, kDefaultTemplate, ExportSpace::AdobeRGB);
        OldDialog d(nullptr, DRIVE L"/사진/_DSC0001.ARW", pictures, tokens, kDefaultTemplate, ExportSpace::ProPhotoRGB);
        QComboBox* space = d.findChild<QComboBox*>(QStringLiteral("space"));
        const auto* items = space ? qobject_cast<QStandardItemModel*>(space->model()) : nullptr;
        expect(space && items && space->count() == 5, "widgets");
        if (bad.empty()) {
            const Str names[] = {Str::SpaceSrgb, Str::SpaceDisplayP3, Str::SpaceAdobeRgb, Str::SpaceProPhoto};
            for (int i = 0; i < 4; ++i)
                expect(space->itemText(i) == qs(tr(names[i], lang)) && tr(names[i], Lang::En) == tr(names[i], Lang::Ko),
                       "names");
            expect(adobe.choice().space == ExportSpace::AdobeRGB && adobe.choice().requested == ExportSpace::AdobeRGB &&
                       !adobe.choice().tiff,
                   "start_adobe");
            // Task 7c fix round 1: the requested ProPhoto RGB is kept while JPEG shows sRGB, and TIFF brings it back
            expect(d.choice().space == ExportSpace::sRGB && d.choice().requested == ExportSpace::ProPhotoRGB &&
                       !items->item(3)->isEnabled() && items->item(2)->isEnabled(),
                   "start_prophoto_jpeg");
            d.set_tiff(true);
            expect(items->item(3)->isEnabled() && d.choice().space == ExportSpace::ProPhotoRGB && d.choice().tiff,
                   "tiff_restores");
            d.set_tiff(false);
            expect(d.choice().space == ExportSpace::sRGB && d.choice().requested == ExportSpace::ProPhotoRGB &&
                       !items->item(3)->isEnabled() && !d.choice().tiff && space->currentIndex() == int(ExportSpace::sRGB),   // what the box shows
                   "jpeg_back");
            const auto pick = [&](int i) {   // as a person's pick: the index, then activated (setCurrentIndex sends none)
                space->setCurrentIndex(i);
                emit space->activated(i);
            };
            pick(1);
            d.set_tiff(true);
            d.set_tiff(false);
            expect(d.choice().space == ExportSpace::DisplayP3 && d.choice().requested == ExportSpace::DisplayP3 &&
                       space->currentIndex() == int(ExportSpace::DisplayP3),
                   "jpeg_keeps_p3");
            space->setCurrentIndex(2);   // not a pick: the request stays, and the file follows the request (plan 30 task 4: the settings carry one space)
            expect(d.choice().space == ExportSpace::DisplayP3 && d.choice().requested == ExportSpace::DisplayP3,
                   "set_is_no_pick");
            // Fix round 1 (plan 30 task 4: Bit depth in between): Tab goes Format -> Bit depth -> Color space -> JPEG quality, the rows' order
            const auto next_tab = [](QWidget* from) {
                for (QWidget* x = from->nextInFocusChain(); x && x != from; x = x->nextInFocusChain())
                    if (x->focusPolicy() & Qt::TabFocus) return x;
                return static_cast<QWidget*>(nullptr);
            };
            QWidget* quality = d.findChild<QComboBox*>(QStringLiteral("quality"));
            QComboBox* format_box = d.findChild<QComboBox*>(QStringLiteral("format"));
            QWidget* bits = d.findChild<QComboBox*>(QStringLiteral("bits"));
            d.set_tiff(true);   // Bit depth is on for TIFF; a disabled box takes no Tab
            expect(quality && format_box && bits && next_tab(format_box) == bits && next_tab(bits) == space && next_tab(space) == quality,
                   "tab_order");
        }
        check("export_space", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // export_resize (plan 15b task 2, P15b-R1): the Resize to Fit rows under JPEG quality on a 6000 x 4000 photo. Original: the
    // value, unit and resolution boxes off, the line "6000 x 4000 -> 6000 x 4000 px"; Long Edge 2000: "-> 2000 x 1333 px"; the unit
    // to cm shows the same size (2000 px at 300 ppi = 16.93 cm) and the result stays; a bigger value enlarges (plan 16b, R20); the
    // choice carries the mode, unit, values and ppi; the words are the table's in this language.
    {
        std::string bad;
        const auto expect = [&](bool ok, const char* what) {
            if (!ok) bad += std::string(bad.empty() ? "" : ",") + what;
        };
        const NameTokens tokens{L"_DSC0001", L"", L"", L""};
        OldDialog d(nullptr, DRIVE L"/photo/_DSC0001.ARW", pictures, tokens, kDefaultTemplate, ExportSpace::sRGB, ExportResize{}, 6000,
                       4000);
        QComboBox* mode = d.findChild<QComboBox*>(QStringLiteral("resize_mode"));
        QComboBox* unit = d.findChild<QComboBox*>(QStringLiteral("resize_unit"));
        QDoubleSpinBox* edge = d.findChild<QDoubleSpinBox*>(QStringLiteral("resize_edge"));
        QSpinBox* ppi = d.findChild<QSpinBox*>(QStringLiteral("resize_ppi"));
        QLabel* result = d.findChild<QLabel*>(QStringLiteral("resize_result"));
        expect(mode && unit && edge && ppi && result, "widgets");
        if (bad.empty()) {
            const QString times = QStringLiteral(u" × "), arrow = QStringLiteral(u" → ");
            const auto line = [&](int w, int h) {
                return QStringLiteral("6000") + times + QStringLiteral("4000") + arrow + QString::number(w) + times +
                       QString::number(h) + QStringLiteral(" px");
            };
            expect(mode->count() == 8 && mode->itemText(0) == qs(tr(Str::ResizeOriginal, lang)) &&
                       mode->itemText(3) == qs(tr(Str::ResizeShortEdge, lang)) && mode->itemText(7) == qs(tr(Str::ResizeCanvas, lang)),
                   "words");
            expect(!edge->isEnabled() && !unit->isEnabled() && ppi->isEnabled() && result->text() == line(6000, 4000) &&   // F2: the ppi is the DPI in every mode
                       d.choice().resize == ExportResize{},
                   "original_off");
            const auto pick = [&](int i) {
                mode->setCurrentIndex(i);
                emit mode->activated(i);
            };
            pick(int(ResizeMode::LongEdge));   // the box was 0: it starts at the photo's long side
            expect(edge->isEnabled() && edge->value() == 6000 && result->text() == line(6000, 4000), "pick_fills");
            edge->setValue(2000);
            expect(result->text() == line(2000, 1333) && d.choice().resize.mode == ResizeMode::LongEdge &&
                       d.choice().resize.edge == 2000 && d.choice().resize.ppi == 300,
                   "long_edge");
            unit->setCurrentIndex(int(SizeUnit::Cm));
            emit unit->activated(int(SizeUnit::Cm));
            expect(std::abs(edge->value() - 16.93) < 0.006 && result->text() == line(2000, 1333) &&
                       d.choice().resize.unit == SizeUnit::Cm,
                   "unit_converts");
            edge->setValue(30);   // 30 cm at 300 ppi = 3543 px
            expect(result->text() == line(3543, 2362), "cm_value");
            edge->setValue(60);   // 60 cm at 300 ppi = 7087 px: more than the photo's 6000 (plan 16b, R20: Resize to Fit enlarges now)
            expect(result->text() == line(7087, 4725), "enlarges");
            pick(int(ResizeMode::WidthHeight));
            expect(!edge->isVisibleTo(&d) && d.findChild<QDoubleSpinBox*>(QStringLiteral("resize_width"))->isVisibleTo(&d),
                   "box_shown");
        }
        check("export_resize", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // export_watermark (plan 16b task 4, P16b-R14..R21): the Watermark group, "Keep grain size" and the Resize row's refusal on a 6000 x 4000 photo.
    // The five places show and hide the px boxes; px typed are stored as ratios and shown again for a portrait photo; a drag in the preview picks
    // the nearest place (the centre guide while dragging, the snap to the middle), the corner handle sizes the mark (aspect kept, 16 px at least,
    // inside the frame); opacity; an unreadable PNG; a too large enlarge; Keep grain size. The dialog is made, never shown.
    {
        std::string bad;
        const auto expect = [&](bool ok, const char* what) {
            if (!ok) bad += std::string(bad.empty() ? "" : ",") + what;
        };
        std::filesystem::create_directories(pictures, ec);
        const std::filesystem::path good_png = pictures / L"wm_test.png", bad_png = pictures / L"wm_bad.png";
        QImage mark(600, 300, QImage::Format_RGBA8888);
        mark.fill(QColor(255, 255, 255, 255));
        expect(mark.save(QString::fromStdWString(good_png.wstring())), "png_saved");
        std::ofstream(bad_png) << "not a png";
        const NameTokens tokens{L"_DSC0001", L"", L"", L""};
        ExportWatermark start;
        start.image = good_png, start.pos = WmPos::BottomRight, start.x = 0.05, start.y = 0.05, start.size = 0.2;
        const auto make = [&](int pw, int ph, const ExportResize& r, const ExportWatermark& wm, bool keep) {
            return std::make_unique<OldDialog>(nullptr, DRIVE L"/photo/_DSC0001.ARW", pictures, tokens, kDefaultTemplate, ExportSpace::sRGB, r,
                                                  pw, ph, wm, keep);
        };
        const auto widget = [&](OldDialog& d, const char* name) { return d.findChild<QWidget*>(QString::fromLatin1(name)); };
        {
            auto dp = make(6000, 4000, {}, start, true);
            OldDialog& d = *dp;
            auto* group = d.findChild<QCheckBox*>(QStringLiteral("wm_on"));
            auto* pos = d.findChild<QComboBox*>(QStringLiteral("wm_pos"));
            auto* px = d.findChild<QSpinBox*>(QStringLiteral("wm_x"));
            auto* py = d.findChild<QSpinBox*>(QStringLiteral("wm_y"));
            auto* slider = d.findChild<QSlider*>(QStringLiteral("wm_opacity"));
            auto* opacity = d.findChild<QSpinBox*>(QStringLiteral("wm_opacity_value"));
            QWidget* pv = widget(d, "wm_preview");
            auto* name = d.findChild<QLabel*>(QStringLiteral("wm_file"));
            expect(group && pos && px && py && slider && opacity && pv && name, "widgets");
            if (bad.empty()) {
                expect(group->isChecked() && d.choice().watermark.on && d.choice().watermark.image == good_png &&
                           pos->count() == 5 && pos->currentIndex() == int(WmPos::BottomRight) && px->value() == 300 && py->value() == 200 &&
                           slider->value() == 100 && opacity->value() == 100 && name->text() == QStringLiteral("wm_test.png"),
                       "start");
                {   // wm_collapsed (plan 29 task 3, decision 4): it opens closed, even with the watermark on; the header shows the check, the name and the toggle; a click opens and closes
                    auto* toggle = d.findChild<QToolButton*>(QStringLiteral("wm_toggle"));
                    QWidget* details = widget(d, "wm_details");
                    expect(toggle && details && !details->isVisibleTo(&d) && !px->isVisibleTo(&d) && !pv->isVisibleTo(&d) && group->isChecked() &&
                               group->isVisibleTo(&d) && name->isVisibleTo(&d) && toggle->isVisibleTo(&d) && toggle->text() == qs(tr(Str::ExportWatermark, lang)) &&
                               group->text() == qs(tr(Str::WmOn, lang)),
                           "wm_collapsed");
                    if (toggle) {
                        toggle->click();
                        expect(details->isVisibleTo(&d) && pv->isVisibleTo(&d) && toggle->arrowType() == Qt::DownArrow, "wm_opens");
                        toggle->click();
                        expect(!details->isVisibleTo(&d) && toggle->arrowType() == Qt::RightArrow, "wm_closes");
                        toggle->click();   // open for the checks below
                    }
                }
                // the five places: the horizontal box only for the four corners; the vertical one reads from the top or the bottom
                for (int i = 0; i < 5; ++i) {
                    pos->setCurrentIndex(i);
                    expect(px->isVisibleTo(&d) == (i != int(WmPos::BottomCentre)) && py->isVisibleTo(&d) && d.choice().watermark.pos == WmPos(i), "place");
                }
                pos->setCurrentIndex(int(WmPos::BottomRight));
                // px typed are stored as ratios (R16)
                px->setValue(600), py->setValue(100);
                expect(std::abs(d.choice().watermark.x - 0.1) < 1e-9 && std::abs(d.choice().watermark.y - 0.025) < 1e-9, "ratios");
                px->setValue(300), py->setValue(200);
                // the preview: its widget is the frame scaled (R15)
                const PxSize frame{6000, 4000};
                const double k = double(frame.w) / pv->width();   // frame px per preview px
                const auto send = [&](QEvent::Type t, QPointF p, Qt::MouseButtons held) {
                    QMouseEvent e(t, p, pv->mapToGlobal(p), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
                    QCoreApplication::sendEvent(pv, &e);
                };
                const auto rect_now = [&] {
                    const ExportWatermark wm = d.choice().watermark;
                    return watermark_rect(wm, watermark_px(wm.size, PxSize{600, 300}, frame), frame);
                };
                const auto centre_px = [&](const PxRect& r) { return QPointF((r.x + r.w / 2.0) / k, (r.y + r.h / 2.0) / k); };
                expect(std::abs(k - double(frame.h) / pv->height()) < 0.01 * k && pv->width() <= 300 && pv->height() <= 200, "preview_size");
                {   // a drag to the middle of the bottom: the guide shows while dragging; it snaps (the cursor 0.7 preview px off the centre) and drops as BottomCentre
                    const PxRect r0 = rect_now();
                    const QPointF c0 = centre_px(r0);
                    expect(!pv->property("guide").toBool(), "guide_off");
                    send(QEvent::MouseButtonPress, c0, Qt::LeftButton);
                    send(QEvent::MouseMove, QPointF(pv->width() / 2.0 + 0.7, pv->height() - 12.0), Qt::LeftButton);
                    expect(pv->property("guide").toBool(), "guide_on");
                    send(QEvent::MouseButtonRelease, QPointF(pv->width() / 2.0 + 0.7, pv->height() - 12.0), Qt::NoButton);
                    const ExportWatermark wm = d.choice().watermark;
                    const PxRect r1 = rect_now();
                    expect(!pv->property("guide").toBool() && wm.pos == WmPos::BottomCentre && !px->isVisibleTo(&d) && pos->currentIndex() == int(WmPos::BottomCentre) &&
                               r1.x + r1.w / 2 == frame.w / 2 && std::abs(py->value() - (12.0 * k - r1.h / 2.0)) < 2 &&
                               std::abs(wm.y - double(py->value()) / frame.h) < 1e-9,
                           "drop_centre");
                    // a drag to the top left: the corner and its px filled
                    send(QEvent::MouseButtonPress, centre_px(r1), Qt::LeftButton);
                    const QPointF to(30.0, 15.0);
                    send(QEvent::MouseMove, to, Qt::LeftButton);
                    send(QEvent::MouseButtonRelease, to, Qt::NoButton);
                    const PxRect r2 = rect_now();
                    expect(d.choice().watermark.pos == WmPos::TopLeft && px->isVisibleTo(&d) && std::abs(px->value() - r2.x) <= 1 &&
                               std::abs(py->value() - r2.y) <= 1 && std::abs(r2.x - (to.x() * k - r1.w / 2.0)) <= 2 && r2.x > 0 && r2.y > 0,
                           "drop_corner");
                }
                {   // the handle: the corner opposite the anchored one; the aspect kept, at least 16 px, inside the frame
                    pos->setCurrentIndex(int(WmPos::BottomRight));
                    px->setValue(300), py->setValue(200);
                    const PxRect r = rect_now();
                    const QPointF handle(r.x / k, r.y / k);   // BottomRight: the mark's top left corner
                    const QPointF anchor((r.x + r.w) / k, (r.y + r.h) / k);
                    send(QEvent::MouseButtonPress, handle + QPointF(1, 1), Qt::LeftButton);
                    const QPointF big = anchor - QPointF(80, 30);   // 80 preview px = 1600 px wide
                    send(QEvent::MouseMove, big, Qt::LeftButton);
                    send(QEvent::MouseButtonRelease, big, Qt::NoButton);
                    const ExportWatermark w1 = d.choice().watermark;
                    const PxSize m1 = watermark_px(w1.size, PxSize{600, 300}, frame);
                    expect(std::abs(m1.w - 1600) <= 2 * k && m1.h * 2 == m1.w && std::abs(w1.size - watermark_size_ratio(m1.w, frame)) < 0.001 &&
                               w1.pos == WmPos::BottomRight && std::abs(w1.x - 0.05) < 1e-9 && std::abs(w1.y - 0.05) < 1e-9,
                           "handle_size");
                    const PxRect r1 = rect_now();
                    send(QEvent::MouseButtonPress, QPointF(r1.x / k, r1.y / k) + QPointF(1, 1), Qt::LeftButton);   // the tiniest
                    send(QEvent::MouseMove, anchor, Qt::LeftButton);
                    send(QEvent::MouseButtonRelease, anchor, Qt::NoButton);
                    expect(watermark_px(d.choice().watermark.size, PxSize{600, 300}, frame).w == kWatermarkMinPx, "handle_min");
                    const PxRect r2 = rect_now();
                    send(QEvent::MouseButtonPress, QPointF(r2.x / k, r2.y / k), Qt::LeftButton);
                    send(QEvent::MouseMove, QPointF(-50, -50), Qt::LeftButton);   // far outside the picture
                    send(QEvent::MouseButtonRelease, QPointF(-50, -50), Qt::NoButton);
                    const PxRect r3 = rect_now();
                    expect(r3.w > 1000 && r3.x >= 0 && r3.y >= 0 && r3.x + r3.w <= frame.w && r3.y + r3.h <= frame.h, "handle_inside");
                }
                {   // opacity: slider and box follow each other, saved, drawn in the preview (the mark is white over the picture's grey)
                    pos->setCurrentIndex(int(WmPos::BottomRight));
                    px->setValue(300), py->setValue(200);
                    const auto grey_at_mark = [&] {
                        const QImage img = pv->grab().toImage();
                        const QPointF c = centre_px(rect_now());
                        return qGray(img.pixel(int(c.x()), int(c.y())));
                    };
                    slider->setValue(0);
                    const int g0 = grey_at_mark();
                    slider->setValue(50);
                    expect(opacity->value() == 50 && d.choice().watermark.opacity == 50, "opacity_slider");
                    const int g50 = grey_at_mark();
                    opacity->setValue(100);
                    expect(slider->value() == 100 && d.choice().watermark.opacity == 100, "opacity_box");
                    const int g100 = grey_at_mark();
                    expect(g0 < g50 && g50 < g100 && g100 >= 254, "opacity_preview");
                }
                // an unreadable PNG: the error text and the watermark off; a readable one switches it on again
                expect(d.set_watermark_image(bad_png) == false && name->text() == qs(tr(Str::ErrorWatermarkImage, lang)) && !group->isChecked() &&
                           !d.choice().watermark.on,
                       "bad_png");
                expect(!group->isEnabled() && d.choice().saved_on == std::optional<bool>(true), "bad_png_locked");   // fix round 1 (M2): not tickable; `on` remembered
                expect(d.set_watermark_image(good_png) && group->isChecked() && d.choice().watermark.on && name->text() == QStringLiteral("wm_test.png"), "good_png");
                group->setChecked(false);
                expect(!d.choice().watermark.on && d.choice().watermark.image == good_png, "off_keeps_file");
            }
        }
        {   // R16: a portrait photo shows the same ratios as px of its own sides
            ExportWatermark w = start;
            w.x = 0.05, w.y = 0.025;
            auto dp = make(4000, 6000, {}, w, true);
            auto* px = dp->findChild<QSpinBox*>(QStringLiteral("wm_x"));
            auto* py = dp->findChild<QSpinBox*>(QStringLiteral("wm_y"));
            expect(px && py && px->value() == 200 && py->value() == 150, "portrait");
        }
        {   // fix round 1 (M2): a saved PNG that is missing: the error, the check box off and not tickable, this export lays nothing, the remembered `on` stays
            ExportWatermark w = start;
            w.image = pictures / L"missing.png";
            auto dp = make(6000, 4000, {}, w, true);
            auto* on = dp->findChild<QCheckBox*>(QStringLiteral("wm_on"));
            auto* name = dp->findChild<QLabel*>(QStringLiteral("wm_file"));
            const OldChoice c = dp->choice();
            expect(on && name && !on->isChecked() && !on->isEnabled() && name->text() == qs(tr(Str::ErrorWatermarkImage, lang)) &&
                       !c.watermark.on && c.saved_on == std::optional<bool>(true) && c.watermark.image == w.image,
                   "missing_open");
            expect(dp->set_watermark_image(good_png) && on->isEnabled() && on->isChecked() && dp->choice().watermark.on && !dp->choice().saved_on, "missing_then_good");
            w.on = false;   // remembered off: stays off, and is not made on by the error
            auto off = make(6000, 4000, {}, w, true);
            expect(off->choice().saved_on == std::optional<bool>(false) && !off->choice().watermark.on, "missing_off");
        }
        {   // the Resize row: a too large enlarge is refused on the result line and Export is off; a fine one shows the enlarged size
            ExportResize r;
            r.mode = ResizeMode::LongEdge, r.edge = 7000;
            auto dp = make(6000, 4000, r, {}, true);
            auto* result = dp->findChild<QLabel*>(QStringLiteral("resize_result"));
            auto* edge = dp->findChild<QDoubleSpinBox*>(QStringLiteral("resize_edge"));
            QAbstractButton* go = nullptr;
            for (QAbstractButton* b : dp->findChild<QDialogButtonBox*>()->buttons())
                if (dp->findChild<QDialogButtonBox*>()->buttonRole(b) == QDialogButtonBox::AcceptRole) go = b;
            expect(result && edge && go && result->text().contains(QStringLiteral("7000")) && go->isEnabled(), "enlarge_ok");
            edge->setValue(100000);
            expect(result->text() == qs(tr(Str::ErrorExportTooLarge, lang)) && !go->isEnabled(), "too_large");
            edge->setValue(3000);
            expect(result->text().contains(QStringLiteral("3000")) && go->isEnabled(), "back_ok");
        }
        {   // Keep grain size: on at first, only for a smaller export (grey for Original and enlarging), remembered
            ExportResize r;
            auto dp = make(6000, 4000, r, {}, true);
            auto* keep = dp->findChild<QCheckBox*>(QStringLiteral("keep_grain"));
            auto* mode = dp->findChild<QComboBox*>(QStringLiteral("resize_mode"));
            auto* edge = dp->findChild<QDoubleSpinBox*>(QStringLiteral("resize_edge"));
            expect(keep && keep->isChecked() && !keep->isEnabled() && dp->choice().keep_grain && !keep->toolTip().isEmpty() &&
                       keep->text() == qs(tr(Str::ExportKeepGrain, lang)),
                   "keep_original");
            if (keep) {
                mode->setCurrentIndex(int(ResizeMode::LongEdge));
                emit mode->activated(int(ResizeMode::LongEdge));
                edge->setValue(2000);
                expect(keep->isEnabled() && keep->isChecked(), "keep_reduce");
                keep->setChecked(false);
                expect(!dp->choice().keep_grain, "keep_off");
                edge->setValue(7000);
                expect(!keep->isEnabled() && !dp->choice().keep_grain, "keep_enlarge");
                auto again = make(6000, 4000, r, {}, false);
                expect(!again->findChild<QCheckBox*>(QStringLiteral("keep_grain"))->isChecked() && !again->choice().keep_grain, "keep_reopen");
            }
        }
        {   // the words are the table's in this language
            auto dp = make(6000, 4000, {}, start, true);
            auto* group = dp->findChild<QCheckBox*>(QStringLiteral("wm_on"));
            auto* pos = dp->findChild<QComboBox*>(QStringLiteral("wm_pos"));
            auto* toggle = dp->findChild<QToolButton*>(QStringLiteral("wm_toggle"));
            expect(group && pos && toggle && toggle->text() == qs(tr(Str::ExportWatermark, lang)) && group->text() == qs(tr(Str::WmOn, lang)) &&
                       pos->itemText(0) == qs(tr(Str::WmTopLeft, lang)) && pos->itemText(4) == qs(tr(Str::WmBottomCentre, lang)) &&
                       dp->findChild<QPushButton*>(QStringLiteral("wm_choose"))->text() == qs(tr(Str::WmChoose, lang)),
                   "words");
        }
        check("export_watermark", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // export_template (P8-R34, P8-R33): the dialog made, never shown. The File field's name follows the template
    // ({name}: _DSC3615.jpg in the default folder); "{name}_" typed, the cursor at its end, the Film button pressed and
    // let go: "{name}_{film}", File "…_DSC3615_Portra 400.jpg" and the preview that name; TIFF: .tif; a template change
    // keeps the folder typed in File; the preview grey and never widening the dialog (fix round 1). The four token
    // buttons read the language's table. The replace question: its
    // title, its text naming the file, Replace and Cancel (the default and Esc), no Qt text. With --out the dialog of
    // {name}_{film}_{paper} as X-export.png and the question as X-replace.png (pre-flight 3 F62: adjustSize() first).
    {
        const NameTokens tokens{L"_DSC3615", L"Portra 400", L"Portra Endura", L"2026-01-12"};
        const std::filesystem::path photo = DRIVE L"/사진/_DSC3615.ARW";
        OldDialog d(&w, photo, pictures, tokens, kDefaultTemplate);
        QLineEdit* file = d.findChild<QLineEdit*>(QStringLiteral("folder"));
        QLineEdit* name = d.findChild<QLineEdit*>(QStringLiteral("template"));
        const QLabel* preview = d.findChild<QLabel*>(QStringLiteral("preview"));
        std::string bad;
        const auto expect = [&](bool ok, const char* what) {
            if (!ok) bad += std::string(bad.empty() ? "" : ",") + what;
        };
        expect(file && name && preview, "widgets");
        const Str token_ids[] = {Str::TokenName, Str::TokenFilm, Str::TokenPaper, Str::TokenDate};
        QPushButton* film_button = nullptr;
        for (const Str id : token_ids) {
            int found = 0;
            for (QPushButton* b : d.findChildren<QPushButton*>())
                if (b->text() == qs(tr(id, lang))) ++found, film_button = id == Str::TokenFilm ? b : film_button;
            expect(found == 1, "token_texts");
        }
        const auto file_name = [&] { return d.choice().path.filename().wstring(); };
        const auto shows = [&](const std::wstring& n) {   // the preview is "→ n"
            return preview->text() == QString(QChar(0x2192)) + u' ' + qs(n) && file_name() == n;
        };
        if (bad.empty()) {
            expect(d.choice().path == std::filesystem::path(DRIVE L"/Export_JPG/_DSC3615.jpg") && shows(L"_DSC3615.jpg") &&
                       name->text() == QStringLiteral("{name}"),
                   "start");
            name->setText(QStringLiteral("{name}_"));
            name->setCursorPosition(int(name->text().size()));
            for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                const std::unique_ptr<QMouseEvent> e(mouse(film_button, t, QRectF(film_button->rect()).center()));
                QCoreApplication::sendEvent(film_button, e.get());
            }
            expect(name->text() == QStringLiteral("{name}_{film}") && d.choice().tmpl == L"{name}_{film}", "insert");
            expect(shows(L"_DSC3615_Portra 400.jpg") && d.choice().path.parent_path() == std::filesystem::path(DRIVE L"/Export_JPG"), "film");
            d.set_tiff(true);
            expect(shows(L"_DSC3615_Portra 400.tif") && d.choice().tiff, "tiff");
            {   // a folder by hand (the plan 30 folder row): the name still follows the template
                ExportSettings by_hand = d.settings();
                by_hand.default_path = false;
                by_hand.folder = DRIVE L"/out";
                d.set_settings(by_hand);
            }
            name->setText(QStringLiteral("{date} {paper}"));
            expect(d.choice().path == std::filesystem::path(DRIVE L"/out/2026-01-12 Portra Endura.tif") &&
                       shows(L"2026-01-12 Portra Endura.tif"),
                   "folder_kept");
            // Fix round 1: the preview in secondary_text (T2); a 40-token template (a 320-character name) widens
            // neither the dialog's size hint nor its minimum (M7).
            expect(preview->palette().color(QPalette::Active, QPalette::WindowText) ==
                           style::colour(style::ui().secondary_text) &&
                       preview->palette().color(QPalette::Inactive, QPalette::WindowText) ==
                           style::colour(style::ui().secondary_text),
                   "preview_grey");
            // activate(): the layout measured again, as the shown dialog does at its next LayoutRequest (a never-shown
            // dialog's form layout keeps its cached sizes otherwise)
            d.layout()->activate();
            const int hint = d.sizeHint().width(), least = d.minimumSizeHint().width();
            name->setText(QStringLiteral("{name}").repeated(40));
            d.layout()->activate();
            expect(preview->text().size() > 320 && d.sizeHint().width() == hint &&
                       d.minimumSizeHint().width() == least,
                   "preview_wide");
        }
        const std::filesystem::path existing = std::filesystem::path(DRIVE L"/Export_JPG") / L"_DSC3615.jpg";   // only named in the question's text, never made
        const std::unique_ptr<QMessageBox> box = replace_box(existing, &w);
        const QList<QAbstractButton*> box_buttons = box->buttons();
        QAbstractButton *replace = nullptr, *cancel = nullptr;
        for (QAbstractButton* b : box_buttons) {
            if (box->buttonRole(b) == QMessageBox::AcceptRole && b->text() == qs(tr(Str::ReplaceButton, lang)))
                replace = b;
            if (box->buttonRole(b) == QMessageBox::RejectRole && b->text() == qs(tr(Str::Cancel, lang))) cancel = b;
        }
        expect((kMac || box->windowTitle() == qs(tr(Str::ReplaceTitle, lang))) &&
                   box->text() == qs(tr(Str::ReplaceText, lang)).arg(QStringLiteral("_DSC3615.jpg")) &&
                   box_buttons.size() == 2 && replace && cancel && box->defaultButton() == cancel &&
                   box->escapeButton() == cancel && !box->isVisible(),
               "replace_box");
        if (!o.out.empty()) {
            OldDialog shown(&w, photo, pictures, tokens, L"{name}_{film}_{paper}", ExportSpace::sRGB,
                               ExportResize{ResizeMode::LongEdge, SizeUnit::Px, 0, 0, 2000, 300}, 6000, 4000);   // plan 15b task 2: the Resize rows on
            const double r = w.devicePixelRatioF();
            const auto picture = [&](QWidget* widget, const wchar_t* suffix) {
                widget->adjustSize();   // never shown: its layout made active (F62)
                QImage img(qRound(widget->width() * r), qRound(widget->height() * r), QImage::Format_RGB32);
                img.setDevicePixelRatio(r);
                img.fill(style::colour(style::ui().background));
                widget->render(&img);
                return img.save(QString::fromStdWString(
                    (o.out.parent_path() / (o.out.stem().wstring() + suffix + o.out.extension().wstring())).wstring()));
            };
            expect(picture(&shown, L"-export") && picture(box.get(), L"-replace"), "png");
        }
        check("export_template", bad.empty(), bad.empty() ? "ok" : bad);
    }
    // Plan 29 task 3 (decisions 3, 5): the default path. The photo's folder is <project>\RAW (neither it nor any folder exists): the File field is in
    // <project>\Export_JPG / Export_TIFF, never in RAW; a Format pick moves it; a folder typed by hand turns the check off and stays through a
    // Format pick; no folder is made by opening, picking or cancelling, only by Export. The dialogs are made, never shown.
    {
        namespace fs = std::filesystem;
        const fs::path project = fs::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-shell-project";
        fs::remove_all(project, ec);
        const fs::path photo = project / L"RAW" / L"a.ARW";
        const NameTokens tokens{L"a", L"", L"", L""};
        const auto make = [&](bool use_default, bool open_after) {
            return std::make_unique<OldDialog>(nullptr, photo, pictures, tokens, kDefaultTemplate, ExportSpace::sRGB, ExportResize{}, 0, 0,
                                                  ExportWatermark{}, true, QImage{}, use_default, open_after);
        };
        const auto pick = [](OldDialog& d, bool tiff) {   // as a pick in the Format box: the index changes, then `activated`
            auto* format = d.findChild<QComboBox*>(QStringLiteral("format"));
            format->setCurrentIndex(tiff ? 1 : 0);
            emit format->activated(tiff ? 1 : 0);
        };
        {
            auto dp = make(true, false);
            OldDialog& d = *dp;
            auto* def = d.findChild<QCheckBox*>(QStringLiteral("default_path"));
            auto* open = d.findChild<QCheckBox*>(QStringLiteral("open_after"));
            bool ok = def && open && def->isChecked() && !open->isChecked() && def->text() == qs(tr(Str::ExportDefaultPath, lang)) &&
                      open->text() == qs(tr(Str::ExportOpenFolder, lang)) && !def->toolTip().isEmpty() && d.choice().default_path && !d.choice().open_after;
            const bool start = ok && d.choice().path == project / L"Export_JPG" / L"a.jpg";
            pick(d, true);
            const bool tiff = ok && d.choice().path == project / L"Export_TIFF" / L"a.tif" && def->isChecked();
            pick(d, false);
            const bool back = ok && d.choice().path == project / L"Export_JPG" / L"a.jpg" && def->isChecked();
            def->setChecked(false);   // off: the parent of the photo's folder, which is the default position
            const bool off = ok && d.choice().path == project / L"a.jpg" && !d.choice().default_path;
            pick(d, true);
            const bool off_tiff = ok && d.choice().path == project / L"a.tif";
            def->setChecked(true);
            const bool on_again = ok && d.choice().path == project / L"Export_TIFF" / L"a.tif";
            check("format_switch_follows", start && tiff && back && off && off_tiff && on_again,
                  !ok ? "widgets" : !start ? "start" : !tiff ? "tiff" : !back ? "back" : !off ? "off" : !off_tiff ? "off_tiff" : !on_again ? "on_again" : "ok");
            open->setChecked(true);
            check("open_after_check", ok && d.choice().open_after && make(true, true)->choice().open_after && !make(false, false)->choice().default_path);
        }
        {   // hand_path_kept: a folder typed (or browsed to) by hand is the person's: the check goes off and a Format pick keeps the folder, changing the extension only
            auto dp = make(true, false);
            OldDialog& d = *dp;
            auto* def = d.findChild<QCheckBox*>(QStringLiteral("default_path"));
            d.ask_folder = [](const fs::path&) { return std::optional<fs::path>(fs::path(DRIVE L"/hand")); };
            d.findChild<QPushButton*>(QStringLiteral("folder_choose"))->click();   // the folder window: the check goes off
            const bool off = !def->isChecked() && d.choice().path == fs::path(DRIVE L"/hand/a.jpg") && !d.choice().default_path;
            pick(d, true);
            const bool kept = d.choice().path == fs::path(DRIVE L"/hand/a.tif") && !def->isChecked();
            pick(d, false);
            const bool kept_back = d.choice().path == fs::path(DRIVE L"/hand/a.jpg") && !def->isChecked();
            def->setChecked(true);   // asking for the default path again is the person's word too
            const bool again = d.choice().path == project / L"Export_JPG" / L"a.jpg";
            const bool bare = [&] {   // a name typed in Name has no folder of its own: it keeps the check
                auto bp = make(true, false);
                bp->findChild<QLineEdit*>(QStringLiteral("template"))->setText(QStringLiteral("kyoto"));
                return bp->findChild<QCheckBox*>(QStringLiteral("default_path"))->isChecked() && bp->choice().path == project / L"Export_JPG" / L"kyoto.jpg";
            }();
            check("hand_path_kept", off && kept && kept_back && again && bare,
                  !off ? "off" : !kept ? "kept" : !kept_back ? "kept_back" : !again ? "again" : !bare ? "bare" : "ok");
            {   // default_path_kept (task 3 M2): the automatic off after a hand path is not what app.json keeps; the person's click is
                auto kp = make(true, false);
                kp->ask_folder = [](const fs::path&) { return std::optional<fs::path>(fs::path(DRIVE L"/hand")); };
                kp->findChild<QPushButton*>(QStringLiteral("folder_choose"))->click();
                auto* kdef = kp->findChild<QCheckBox*>(QStringLiteral("default_path"));
                const bool auto_off = !kdef->isChecked() && !kp->choice().default_path && kp->choice().default_path_kept == std::optional<bool>(true);
                kdef->click();   // the person turns it on
                const bool clicked_on = kdef->isChecked() && kp->choice().default_path_kept == std::optional<bool>(true);
                kdef->click();   // and off
                const bool clicked_off = !kdef->isChecked() && kp->choice().default_path_kept == std::optional<bool>(false);
                const bool from_off = make(false, false)->choice().default_path_kept == std::optional<bool>(false);   // a remembered off stays off without a click
                check("default_path_kept", auto_off && clicked_on && clicked_off && from_off,
                      !auto_off ? "auto_off" : !clicked_on ? "clicked_on" : !clicked_off ? "clicked_off" : !from_off ? "from_off" : "ok");
            }
        }
        {   // no_folder_on_cancel: opening, picking a Format, turning the check and cancelling make nothing; Export makes the folder
            auto dp = make(true, false);
            OldDialog& d = *dp;
            pick(d, true);
            d.findChild<QCheckBox*>(QStringLiteral("default_path"))->setChecked(false);
            d.findChild<QCheckBox*>(QStringLiteral("default_path"))->setChecked(true);
            d.reject();
            const bool none = !fs::exists(project, ec);
            auto gp = make(true, false);
            QAbstractButton* go = nullptr;
            for (QAbstractButton* b : gp->findChild<QDialogButtonBox*>()->buttons())
                if (gp->findChild<QDialogButtonBox*>()->buttonRole(b) == QDialogButtonBox::AcceptRole) go = b;
            if (go) go->click();
            const bool made = go && gp->result() == QDialog::Accepted && !fs::exists(project, ec);   // plan 30 task 4: not even Export makes a folder in the dialog; export_file does, when a job is posted
            fs::remove_all(project, ec);
            check("no_folder_on_cancel", none && made, !none ? "made_early" : !made ? "export_made_wrong" : "ok");
        }
    }
    std::filesystem::remove_all(pictures, ec);
    check("native", canvas->native() == native, "same");   // after every mode, panel and language change
    // font_fallback (owner decision 2026-11-15, spec 6-36): when Pretendard cannot be had, Latin is drawn with Inter
    // and Hangul with Pretendard JP. Unregistering the embedded Pretendard would not show it on a PC that has Pretendard
    // installed (this one does), so the same family list is asked for with its first entry replaced by a name no font
    // has: what Qt's matcher sees when Pretendard is missing. Every face is OTARU's own file (Task 9, P8-R16): never an installed copy.
    // And with Pretendard, Japanese is Pretendard JP's in the weight asked for (owner 2026-12-30).
    {
        QStringList without = style::font_families();
        without[0] = QStringLiteral("OTARU self-test: no such font");
        std::string got;
        const bool ok = fonts_are(without, "Inter", "Pretendard JP", &got,
                                  {{QFont::Normal, 400, 400}, {QFont::Medium, 500, 500}, {QFont::DemiBold, 600, 600}});
        check("font_fallback", ok, ok ? "ok" : got);
        bool jp = true;
        std::string with;
        for (const auto& [weight, file] : {std::pair{QFont::Normal, 400}, std::pair{QFont::Medium, 500}, std::pair{QFont::DemiBold, 600}}) {
            const std::string one = drawn_with(style::font(13, weight), QStringLiteral("浅草径渋"));   // Noto Sans KR had none of 浅, 径, 渋
            with += one;
            jp = jp && one == "Pretendard JP/" + std::to_string(file) + ";";
        }
        check("font_japanese", jp, jp ? "ok" : with);
    }
    // nav_rect (final fix wave F3): the Navigator's view rectangle at 100 % reads on a black and on a white picture. A
    // Navigator of its own (never shown), 240 x 160 logical px, a picture of one colour with its middle half as the
    // view, drawn by render() at the widget's pixel ratio over that colour and without the window background (the
    // theme's, which would stand out by itself): each half of the middle column and of the middle row (one side of the
    // rectangle each) holds a pixel at least 200 levels (green) from the picture.
    {
        Navigator nav(nullptr);
        nav.resize(240, 160);
        const double dpr = nav.devicePixelRatioF();
        bool reads = true;
        for (const uint32_t ground : {0x000000u, 0xFFFFFFu}) {
            NavImage n;
            n.width = int(std::lround(200 * dpr));
            n.height = int(std::lround(120 * dpr));
            n.bgra.assign(size_t(n.width) * size_t(n.height), 0xFF000000u | ground);
            nav.set_image(n);
            nav.set_view(ImageRect{250, 150, 500, 300}, 1000, 600, true);
            QImage img(int(std::lround(240 * dpr)), int(std::lround(160 * dpr)), QImage::Format_RGB32);
            img.setDevicePixelRatio(dpr);
            img.fill(QColor(QRgb(ground)));
            nav.render(&img, QPoint(), QRegion(), QWidget::DrawChildren);
            const auto stands_out = [&](int x, int y, int dx, int dy, int count) {   // a pixel far from the ground
                for (int i = 0; i < count; ++i, x += dx, y += dy)
                    if (std::abs(qGreen(img.pixel(x, y)) - int(ground & 0xFF)) >= 200) return true;
                return false;
            };
            const int cx = img.width() / 2, cy = img.height() / 2;
            reads = reads && stands_out(cx, 0, 0, 1, cy) && stands_out(cx, cy, 0, 1, img.height() - cy) &&
                    stands_out(0, cy, 1, 0, cx) && stands_out(cx, cy, 1, 0, img.width() - cx);
        }
        check("nav_rect", reads);
    }
    if (png_saved) check("window", *png_saved, "saved");

    w.action(Act::LeftPanel)->trigger();   // closed with the left panel off: the close saves that, and the geometry
    // M2: the close saves config_language (app.json's, or the last one chosen in Settings), not the screen's language
    // (a --lang start shows one without saving it).
    w.config_language = other;
    // P8-R15, P8-R23, Task 13 fix round 1 (S1): the scopes card's three choices, each made by a press on its switch,
    // are in the scratch file right after it, not only after the close.
    ScopeCard* card = w.scope_card();
    w.set_scope(ScopeKind::Histogram, WaveMode::Rgb, WaveScale::TenBit);   // shown at once, not saved
    const auto choose = [](Segmented* seg, int i) {
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(seg, t, seg->cell(i).center()));
            QCoreApplication::sendEvent(seg, e.get());
        }
    };
    const AppConfig before_choices = load_app_config(scratch);
    choose(card->scope_switch(), 1);
    const bool kind_saved = load_app_config(scratch).scope == ScopeKind::Waveform;
    choose(card->wave_switch(), 2);
    const bool mode_saved = load_app_config(scratch).waveform == WaveMode::Parade;
    choose(card->scale_switch(), 1);
    const bool scale_saved = load_app_config(scratch).wave_scale == WaveScale::Percent;
    const bool scope_at_once = before_choices.scope == ScopeKind::Histogram &&
                               before_choices.waveform == WaveMode::Rgb &&
                               before_choices.wave_scale == WaveScale::TenBit && kind_saved && mode_saved &&
                               scale_saved;
    w.action(Act::ThemeLightGray)->trigger();              // P8-R17: so is the theme, saved at once (fix round 1, C2)
    const bool theme_at_once = load_app_config(scratch).theme == theme::ThemeName::LightGray;
    w.action(Act::CarrySettings)->trigger();   // P8-R35: on (off at first), saved at once too
    const bool carry_at_once = w.carry_settings() && load_app_config(scratch).carry_settings;
    // spec 6 item 76: with a record in the catalog turning on asks first; answered here Turn On (selftest_ae holds the box)
    w.show_box = [](QMessageBox& m) {
        for (QAbstractButton* b : m.buttons())
            if (b->text() == qs(tr(Str::TurnOn))) b->click();
    };
    w.action(Act::AutoExposure)->trigger();   // P11-R7: on, saved at once too
    w.show_box = {};
    const bool ae_at_once = w.auto_exposure() && w.action(Act::AutoExposure)->isChecked() &&
                            load_app_config(scratch).auto_exposure;
    w.set_right_width(480);      // P8-R30: the two sizes, kept at the close
    card->set_plot_height(161);
    {
        ExportSettings es = w.export_settings();
        es.tmpl = L"{name}_{film}";   // P8-R34: as main() sets app.json's, kept at the close
        w.set_export_settings(es);
    }
    w.close();
    const AppConfig on_close = load_app_config(scratch);
    QFile saved_file(QString::fromStdWString(scratch.wstring()));
    const QByteArray saved_text = saved_file.open(QIODevice::ReadOnly) ? saved_file.readAll() : QByteArray();
    saved_file.close();
    const bool scale_key = saved_text.contains(QByteArrayLiteral(R"("waveform_scale":"percent")"));
    const bool size_keys = saved_text.contains(QByteArrayLiteral(R"("right_width":480)")) &&
                           saved_text.contains(QByteArrayLiteral(R"("scope_plot":161)"));
    check("state_saved", saved_on_switch && !on_close.left_panel && on_close.right_panel &&
                             on_close.window_geometry == w.saveGeometry().toBase64().toStdString());
    check("lang_saved",
          on_close.language == other && language() == lang && on_close.scope == ScopeKind::Waveform &&
              on_close.waveform == WaveMode::Parade && on_close.wave_scale == WaveScale::Percent && scale_key &&
              scope_at_once && theme_at_once && on_close.theme == theme::ThemeName::LightGray && size_keys &&
              on_close.export_settings.tmpl == L"{name}_{film}" &&carry_at_once && on_close.carry_settings &&
              ae_at_once && on_close.auto_exposure,
          !scope_at_once                                ? "scope_not_at_once"
          : !size_keys                                  ? "sizes_not_saved"
          : on_close.export_settings.tmpl != L"{name}_{film}" ? "template_not_saved"
          : !carry_at_once || !on_close.carry_settings    ? "carry_not_saved"
          : !ae_at_once || !on_close.auto_exposure        ? "ae_not_saved"
                                                         : "ok");
    std::filesystem::remove(scratch, ec);
    check("config", config_stamp() == stamp_before, "untouched");   // app.json: neither created nor changed
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
