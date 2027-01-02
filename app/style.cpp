#include "app/style.hpp"

#include <QApplication>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QStyleHints>
#include <QToolTip>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <numbers>
#include <utility>
#include <vector>

#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/view.hpp"
#include "display/display_color.hpp"

namespace otaru::app::style {

using namespace theme;

namespace {
QList<int> g_font_ids;   // load_fonts' result per file, -1 where it failed (UI thread only)
ThemeName g_theme = ThemeName::DarkGray;   // set_theme's (UI thread only)
std::optional<Mat3> g_ui_matrix;           // set_ui_monitor's ui_matrix; none: sRGB as it is (UI thread only)
}  // namespace

QColor colour(uint32_t rgb, double alpha) {
    QColor c = QColor::fromRgb(QRgb(g_ui_matrix ? display::to_monitor(rgb, *g_ui_matrix) : rgb));
    c.setAlpha(int(std::lround(alpha * 255)));
    return c;
}

void set_ui_monitor(std::optional<Mat3> monitor_xyz_d50) {
    std::optional<Mat3> m;
    if (monitor_xyz_d50) {
        m = display::ui_matrix(*monitor_xyz_d50);
        bool identity = true;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) identity = identity && std::abs(m->m[i][j] - (i == j ? 1.0 : 0.0)) <= 1e-3;
        if (identity) m.reset();
    }
    if (m == g_ui_matrix) return;
    g_ui_matrix = m;
    set_theme(g_theme);
}

bool ui_converts() { return g_ui_matrix.has_value(); }

void set_theme(ThemeName t) {
    g_theme = t;
    QGuiApplication::styleHints()->setColorScheme(t == ThemeName::LightGray ? Qt::ColorScheme::Light
                                                                             : Qt::ColorScheme::Dark);
    QApplication::setPalette(palette());
    // After the scheme: Windows applies a scheme change at once (qwindowstheme.cpp:704), resetting the tooltips'
    // palette to Windows' own (qapplication.cpp:495-500), which QApplication::setPalette never touches.
    QToolTip::setPalette(palette());
}

ThemeName current_theme() { return g_theme; }

const Colours& ui() { return colours(g_theme); }

QPalette palette() {
    QPalette p = QApplication::palette();   // roles not named here keep the style's values
    const Colours& u = ui();
    const auto set = [&p](std::initializer_list<QPalette::ColorRole> roles, uint32_t rgb) {
        for (const QPalette::ColorRole r : roles) p.setColor(r, colour(rgb));
    };
    set({QPalette::Window}, u.background);
    set({QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::ToolTipText}, u.text);
    set({QPalette::Base, QPalette::Button}, u.card);
    set({QPalette::AlternateBase, QPalette::ToolTipBase}, u.plot);
    set({QPalette::BrightText, QPalette::Highlight}, u.selection);
    set({QPalette::HighlightedText}, u.on_selection);
    set({QPalette::PlaceholderText}, u.dim);
    set({QPalette::Light, QPalette::Midlight, QPalette::Mid}, u.rule);
    set({QPalette::Dark, QPalette::Shadow}, u.wall);
    for (const QPalette::ColorRole r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, r, colour(u.text, kDisabledOpacity));
    return p;
}

QStringList font_files() {
    // Pretendard from the exe's resources (always there), then the fallbacks beside the exe.
    static constexpr const char* kFiles[] = {
        ":/fonts/Pretendard-Regular.ttf",      ":/fonts/Pretendard-Medium.ttf",
        ":/fonts/Pretendard-SemiBold.ttf",     "inter/Inter-Regular.otf",
        "inter/Inter-Medium.otf",              "inter/Inter-SemiBold.otf",
        "pretendard-jp/PretendardJP-Regular.ttf", "pretendard-jp/PretendardJP-Medium.ttf",
        "pretendard-jp/PretendardJP-SemiBold.ttf", ":/fonts/MartianMono-Regular.ttf",
        ":/fonts/Pretendard-Light.ttf",        ":/fonts/MartianMono-Light.ttf"};   // P9-R25: after the ten before
    const QString dir = QString::fromStdWString(resource_dir().wstring()) + QStringLiteral("/fonts/");
    QStringList paths;
    for (const char* file : kFiles) paths << (file[0] == ':' ? QString::fromLatin1(file) : dir + QLatin1String(file));
    return paths;
}

void load_fonts() {
    // P8-R16 (Task 9; accepted in review as the only public-API route, and checked on every gui run by font and
    // font_fallback, which read the drawn faces): OTARU's files, not Windows' installed copies, draw these families.
    // Qt's FreeType database on Windows fills families from Windows lazily: all of them once, at the first font asked
    // for with no exact match (populateFamilyAliases: qfontdatabase.cpp:2702, qwindowsfontdatabase_ft.cpp:317-330,
    // which fills every family whether filled or not), and one not yet filled whenever a fallback list is made
    // (qfontdatabase.cpp:651-655; ensurePopulated :271-278). Windows lists Medium and SemiBold as families of their own
    // ("Pretendard Medium"), filed under the typographic family and marked filled (qwindowsfontdatabase_ft.cpp:205-208,
    // 280-283); an installed variable font is registered without its instances and draws its default one (Thin). Registered after OTARU's files, they would replace them. So that pass is made here, before the
    // registrations, with a family no font has: every installed family is filled now and never again (the pass's flag
    // is never cleared, qwindowsfontdatabase_ft_p.h:41). Limits: a registration replaces an installed style only when
    // weight, style, stretch and style name are all equal (qfontdatabase.cpp:197-217, 570-572); otherwise the
    // installed one stays first and wins a tie (bestStyle, :851-889), and an installed weight nearer the one asked for
    // still wins. removeApplicationFont or removeAllApplicationFonts (they invalidate the database) would undo it.
    // A Mac's font database has no such pass, and the question costs 0.3 to 2.3 s there.
    if (!kMac) QFontInfo(QFont(QStringLiteral("OTARU: no such font"))).family();
    QStringList failed;
    for (const QString& path : font_files()) {
        const int id = QFontDatabase::addApplicationFont(path);
        if (id < 0) failed << path;
        g_font_ids << id;
    }
    if (!failed.isEmpty())
        std::fprintf(stderr,
                     "otaru: could not load %s; their text falls back (Pretendard, Inter, Pretendard JP, then the "
                     "system's font)\n", failed.join(QStringLiteral(", ")).toUtf8().constData());
}

QStringList loaded_font_families() {
    QStringList families;
    for (const int id : g_font_ids) families << QFontDatabase::applicationFontFamilies(id).value(0);
    return families;
}

QStringList font_families() {
    return {QStringLiteral("Pretendard"), QStringLiteral("Inter"), QStringLiteral("Pretendard JP")};
}

QFont font(int px, QFont::Weight weight) {
    QFont f;
    f.setFamilies(font_families());
    // P8-R36: the design number px at type_px(px) = px × kTypeScale rounded logical px (P9-R24: kTypeScale 1, so px
    // logical px). Fix round 1 (review I1): Qt sizes a font in whole logical px only (a point size's pixel size is
    // rounded, qfontdatabase.cpp:2838-2839), so it is set as that whole number (selftest-shell's type_scale checks it).
    f.setPixelSize(type_px(px));
    // SemiBold is asked for as 610: OTARU's own files still match their 600 (Qt's distance 1); a font of Windows' that
    // has no 600 then takes its Bold (distance 9) rather than its Medium (11) — CSS's rule above 500, heavier first.
    // At 600 the tie would go to Medium (qfontdatabase.cpp bestStyle: the first of equal distance), and DirectWrite
    // would embolden it synthetically (qwindowsdirectwritefontdatabase.cpp:342-347).
    f.setWeight(weight == QFont::DemiBold ? QFont::Weight(610) : weight);
    // P8-R16: unhinted (FreeType's default on Windows is full hinting, qfontengine_ft.cpp:85-90) and greyscale
    // (Format_A8, :824-827), Hangul and Latin alike.
    f.setHintingPreference(QFont::PreferNoHinting);
    f.setStyleStrategy(QFont::NoSubpixelAntialias);
    return f;
}

QFont design_font(int px, QFont::Weight english) {
    const bool latin = language() == Lang::En;
    QFont f = font(px, latin ? english : QFont::Normal);
    if (latin) f.setFamilies(QStringList{QStringLiteral("Martian Mono")} + font_families());
    f.setLetterSpacing(QFont::PercentageSpacing, kDesignTracking);
    return f;
}

QFont menu_font() {
    QFont f = font(kMenuFont, QFont::Light);
    f.setLetterSpacing(QFont::PercentageSpacing, kDesignTracking);
    return f;
}

void apply(ThemeName t) {
    load_fonts();
    QApplication::setStyle(QStringLiteral("Fusion"));
    set_theme(t);
    QApplication::setFont(font(kAppFont));
}

QRectF snapped(const QPainter& p, const QRectF& r) {
    const QTransform& t = p.deviceTransform();
    const QRectF d = t.mapRect(r);
    // std::round, as Qt rounds a widget's clip to device px (qt_mapFillRect: QPointF::toPoint).
    const QRectF s(QPointF(std::round(d.left()), std::round(d.top())),
                   QPointF(std::round(d.right()), std::round(d.bottom())));
    return t.inverted().mapRect(s);
}

void paint_card(QPainter& p, const QRectF& r) {
    const QRectF s = snapped(p, r);
    const double px = 1 / p.deviceTransform().m11();   // one device px in p's coordinates
    p.save();
    p.setRenderHint(QPainter::Antialiasing);   // the corners; the snapped straight edges cover whole pixels
    p.setPen(Qt::NoPen);
    p.setBrush(colour(ui().wall));
    p.drawRoundedRect(s, kCardRadius, kCardRadius);
    p.setBrush(colour(ui().panel));
    p.drawRoundedRect(s.adjusted(px, px, -px, -px), kCardRadius - px, kCardRadius - px);
    p.restore();
}

void draw_glyph(QPainter& p, Glyph g, const QRectF& box, const QColor& c) {
    const double s = box.width();
    const auto at = [&](double x, double y) { return box.topLeft() + QPointF(x * s, y * s); };   // in box widths
    QPainterPath line, fill;   // stroked, filled
    double weight = 0.085;     // the stroke in box widths: SF Symbols' regular weight at this size
    switch (g) {
    case Glyph::Undo:
    case Glyph::Redo:   // drawn as Undo, mirrored after the switch
        line.moveTo(at(0.38, 0.06));   // the head
        line.lineTo(at(0.06, 0.36));
        line.lineTo(at(0.38, 0.66));
        line.moveTo(at(0.06, 0.36));   // the shaft, a half turn down and back
        line.lineTo(at(0.64, 0.36));
        line.arcTo(QRectF(at(0.36, 0.36), at(0.92, 0.92)), 90, -180);
        line.lineTo(at(0.44, 0.92));
        break;
    case Glyph::LeftPanel:
    case Glyph::LeftPanelHidden:
    case Glyph::RightPanel:
    case Glyph::RightPanelHidden: {   // wider than the box, as SF Symbols' rectangles; on whole device px, so the
                                      // top and bottom strokes cover the same pixels
        const bool right = g == Glyph::RightPanel || g == Glyph::RightPanelHidden;
        const QRectF frame = snapped(p, QRectF(at(-0.06, 0.08), at(1.06, 0.92)));
        const double r = 0.13 * s,
                     x = snapped(p, QRectF(right ? frame.right() - 0.38 * frame.width()
                                                 : frame.left() + 0.38 * frame.width(),
                                           frame.top(), 0, 0))
                             .left();   // the pane's edge
        line.addRoundedRect(frame, r, r);
        line.moveTo(x, frame.top());
        line.lineTo(x, frame.bottom());
        if (g == Glyph::LeftPanel || g == Glyph::RightPanel) {   // shown: the pane filled
            QPainterPath window, pane;
            window.addRoundedRect(frame, r, r);
            pane.addRect(right ? QRectF(QPointF(x, frame.top()), frame.bottomRight())
                               : QRectF(frame.topLeft(), QPointF(x, frame.bottom())));
            fill = window.intersected(pane);
        }
        break;
    }
    case Glyph::WithoutFilm: {   // a film frame with two sprocket dots top and bottom, crossed by one diagonal ("film off")
        const QRectF frame(at(0.12, 0.02), at(0.88, 0.98));
        line.addRoundedRect(frame, 0.1 * s, 0.1 * s);
        for (const double y : {0.17, 0.83})
            for (const double x : {0.3, 0.7}) {
                fill.addEllipse(at(x, y), 0.045 * s, 0.045 * s);
            }
        line.moveTo(at(0.02, 0.98));
        line.lineTo(at(0.98, 0.02));
        break;
    }
    case Glyph::Negative:   // plan 16b task 5: a film frame, three sprocket squares along the top and the bottom
        line.addRoundedRect(QRectF(at(0.12, 0.02), at(0.88, 0.98)), 0.1 * s, 0.1 * s);
        for (const double y : {0.1, 0.8})
            for (const double x : {0.25, 0.46, 0.67})
                fill.addRect(QRectF(at(x, y), at(x + 0.08, y + 0.1)));
        break;
    case Glyph::Mask:   // plan 24 task 8: a circle, its left half filled
        line.addEllipse(QRectF(at(0.04, 0.04), at(0.96, 0.96)));
        fill.moveTo(at(0.5, 0.2));
        fill.arcTo(QRectF(at(0.2, 0.2), at(0.8, 0.8)), 90, 180);
        fill.closeSubpath();
        break;
    case Glyph::More:   // plan 14c task 4: three dots in a row (SF Symbols' ellipsis)
        for (const double x : {0.1, 0.5, 0.9}) fill.addEllipse(at(x, 0.5), 0.075 * s, 0.075 * s);
        break;
    case Glyph::Crop:   // plan 15c: two crossing L brackets (SF Symbols' crop)
        line.moveTo(at(0.24, 0.02));
        line.lineTo(at(0.24, 0.76));
        line.lineTo(at(0.98, 0.76));
        line.moveTo(at(0.02, 0.24));
        line.lineTo(at(0.76, 0.24));
        line.lineTo(at(0.76, 0.98));
        break;
    case Glyph::RotateLeft:
    case Glyph::RotateRight:   // a three-quarter circle clockwise ending in an up-pointing head at the left; RotateLeft is mirrored after the switch
        line.moveTo(at(0.5, 0.1));
        line.arcTo(QRectF(at(0.1, 0.1), at(0.9, 0.9)), 90, -270);
        line.moveTo(at(0.0, 0.64));
        line.lineTo(at(0.1, 0.5));
        line.lineTo(at(0.2, 0.64));
        break;
    case Glyph::FlipHorizontal:
    case Glyph::FlipVertical:   // the mirror line and two triangles either side; the vertical one is the horizontal one turned a quarter
        line.moveTo(at(0.5, 0.02));
        line.lineTo(at(0.5, 0.98));
        line.moveTo(at(0.38, 0.22));
        line.lineTo(at(0.06, 0.78));
        line.lineTo(at(0.38, 0.78));
        line.closeSubpath();
        line.moveTo(at(0.62, 0.22));
        line.lineTo(at(0.94, 0.78));
        line.lineTo(at(0.62, 0.78));
        line.closeSubpath();
        if (g == Glyph::FlipVertical) {
            const QTransform quarter(0, 1, 1, 0, box.left() - box.top(), box.top() - box.left());   // x <-> y about the box
            line = quarter.map(line);
        }
        break;
    case Glyph::Lock:
        line.addRoundedRect(QRectF(at(0.18, 0.46), at(0.82, 0.94)), 0.08 * s, 0.08 * s);
        line.moveTo(at(0.3, 0.46));
        line.lineTo(at(0.3, 0.34));
        line.arcTo(QRectF(at(0.3, 0.06), at(0.7, 0.62)), 180, -180);
        line.lineTo(at(0.7, 0.46));
        break;
    case Glyph::Swap:   // two arrows, right above left
        line.moveTo(at(0.04, 0.3));
        line.lineTo(at(0.96, 0.3));
        line.moveTo(at(0.74, 0.1));
        line.lineTo(at(0.96, 0.3));
        line.lineTo(at(0.74, 0.5));
        line.moveTo(at(0.96, 0.7));
        line.lineTo(at(0.04, 0.7));
        line.moveTo(at(0.26, 0.5));
        line.lineTo(at(0.04, 0.7));
        line.lineTo(at(0.26, 0.9));
        break;
    case Glyph::Chevron:
        weight = 0.15;   // bold (Rows.swift:180)
        line.moveTo(at(0.36, 0.12));
        line.lineTo(at(0.68, 0.5));
        line.lineTo(at(0.36, 0.88));
        break;
    }
    if (g == Glyph::Redo || g == Glyph::RotateLeft) {   // Undo mirrored about the box's middle
        const QTransform mirror(-1, 0, 0, 1, 2 * box.center().x(), 0);
        line = mirror.map(line);
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.fillPath(fill, c);
    p.strokePath(line, QPen(c, weight * s, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.restore();
}

void draw_fold(QPainter& p, QPointF centre, bool open, const QColor& c) {
    QPainterPath v(QPointF(-kFoldHalfW, -kFoldHalfH));
    v.lineTo(0, kFoldHalfH);
    v.lineTo(kFoldHalfW, -kFoldHalfH);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(centre);
    if (!open) p.rotate(-90);
    p.strokePath(v, QPen(c, kFoldStroke, Qt::SolidLine, Qt::RoundCap, Qt::MiterJoin));
    p.restore();
}

QFont mono_font(int px) {
    QFont f = font(px);
    f.setFamilies(QStringList{QStringLiteral("Martian Mono")} + font_families());
    return f;
}

QImage overlay_image(const std::vector<std::wstring>& lines, double dpr) {
    const size_t n = std::min(lines.size(), std::size(kOverlayLineTop));
    if (n == 0) return {};
    const QFont fonts[] = {mono_font(kOverlayNameFont), mono_font(kOverlayFont)};   // the name's, the rest's
    // P8-R36: the design numbers in logical px.
    const double shadow_offset = kOverlayShadowOffset * kTypeScale, shadow_blur = kOverlayShadowBlur * kTypeScale;
    const auto top = [](size_t i) { return kOverlayLineTop[i] * kTypeScale; };
    double block_w = 0, block_h = 0;   // logical px: the widest line, down to the last line's bottom
    for (size_t i = 0; i < n; ++i) {
        const QFontMetricsF m(fonts[i > 0]);
        block_w = std::max(block_w, m.horizontalAdvance(QString::fromStdWString(lines[i])));
        block_h = top(i) + m.height();
    }
    const int pad = int(std::ceil((shadow_offset + 3 * shadow_blur) * dpr));   // the shadow's reach
    const int w = int(std::ceil(block_w * dpr)) + 2 * pad, h = int(std::ceil(block_h * dpr)) + 2 * pad;
    const auto text_at = [&](double shift) {   // the lines in kOverlayText, the block `shift` logical px right and down
        QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
        img.setDevicePixelRatio(dpr);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setPen(colour(kOverlayText));
        for (size_t i = 0; i < n; ++i) {
            const double baseline = top(i) + QFontMetricsF(fonts[i > 0]).ascent();
            p.setFont(fonts[i > 0]);
            p.drawText(QPointF(pad / dpr + shift, pad / dpr + shift + baseline), QString::fromStdWString(lines[i]));
        }
        return img;
    };
    QImage out = text_at(0);
    const QImage cast = text_at(shadow_offset);
    // The cast's coverage blurred with a Gaussian of sigma kOverlayShadowBlur (two separable passes, nothing beyond the
    // image: the pad holds the reach).
    const double sigma = shadow_blur * dpr;
    const int r = int(std::ceil(3 * sigma));
    std::vector<double> k(size_t(2 * r + 1));
    double sum = 0;
    for (int i = -r; i <= r; ++i) sum += k[size_t(i + r)] = std::exp(-0.5 * i * i / (sigma * sigma));
    for (double& v : k) v /= sum;
    std::vector<double> a(size_t(w) * h), b(a.size());
    for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(cast.constScanLine(y));
        for (int x = 0; x < w; ++x) a[size_t(y) * w + x] = qAlpha(row[x]) / 255.0;
    }
    const auto at = [w](int x, int y) { return size_t(y) * size_t(w) + size_t(x); };
    for (int y = 0; y < h; ++y)   // across, a -> b
        for (int x = 0; x < w; ++x) {
            double v = 0;
            for (int i = std::max(-r, -x); i <= std::min(r, w - 1 - x); ++i) v += k[size_t(i + r)] * a[at(x + i, y)];
            b[at(x, y)] = v;
        }
    for (int y = 0; y < h; ++y)   // down, b -> a
        for (int x = 0; x < w; ++x) {
            double v = 0;
            for (int i = std::max(-r, -y); i <= std::min(r, h - 1 - y); ++i) v += k[size_t(i + r)] * b[at(x, y + i)];
            a[at(x, y)] = v;
        }
    // The text over its shadow (premultiplied: the white text keeps its colour, its alpha covers the shadow's).
    for (int y = 0; y < h; ++y) {
        auto* row = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double t = qAlpha(row[x]) / 255.0;
            const double s = std::min(1.0, kOverlayShadowGain * a[size_t(y) * w + x]) * kOverlayShadowAlpha;
            row[x] = qRgba(qRed(row[x]), qGreen(row[x]), qBlue(row[x]), int(std::lround(255 * (t + (1 - t) * s))));
        }
    }
    out.setOffset(QPoint(-pad, -pad));
    return out;
}

QCursor zoom_cursor(double dpr) {
    static double made_for = 0;
    static QCursor cursor;
    if (dpr == made_for) return cursor;
    const double s = kCursorSize;   // the shape in theme's fractions of the box
    const int side = int(std::lround(s * dpr)), hot = int(std::lround(kCursorHot * s));
    QPixmap pixmap(side, side);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    const double c = zoom_lens_centre(dpr);   // on the device pixel Qt makes of the hot spot
    const QPointF o(c, c);
    const double r = kCursorLens * s, arm = kCursorArm * s, out = r / std::sqrt(2.0);
    QPainterPath ring, plus, handle;
    ring.addEllipse(o, r, r);
    plus.moveTo(o - QPointF(arm, 0));
    plus.lineTo(o + QPointF(arm, 0));
    plus.moveTo(o - QPointF(0, arm));
    plus.lineTo(o + QPointF(0, arm));
    handle.moveTo(o + QPointF(out, out));
    handle.lineTo(kCursorHandle * s, kCursorHandle * s);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const double ink = kCursorStroke * s, grip = kCursorGrip * s, rim = kCursorRim * s;   // the halo's rim on each side
    for (const auto& [rgb, wider] : {std::pair{kCursorHalo, 2 * rim}, std::pair{kCursorInk, 0.0}}) {
        p.strokePath(ring, QPen(colour(rgb), ink + wider, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.strokePath(plus, QPen(colour(rgb), ink + wider, Qt::SolidLine, Qt::FlatCap));   // the bars off the ring
        p.strokePath(handle, QPen(colour(rgb), grip + wider, Qt::SolidLine, Qt::RoundCap));
    }
    p.end();
    cursor = QCursor(pixmap, hot, hot);
    made_for = dpr;
    return cursor;
}

QCursor rotate_cursor(double dpr) {
    static double made_for = 0;
    static QCursor cursor;
    if (dpr == made_for) return cursor;
    const double s = kCursorSize;
    const int side = int(std::lround(s * dpr)), hot = kCursorSize / 2;
    QPixmap pixmap(side, side);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    // an arc of 100 degrees about a centre below the hot spot, an arrow head at each end along the arc
    const QPointF c(s / 2, s * 0.85);
    const double r = s * 0.55, head = s * 0.16, from = 40, span = 100;   // degrees, Qt's: counter-clockwise from 3 o'clock
    QPainterPath arc, heads;
    arc.arcMoveTo(c.x() - r, c.y() - r, 2 * r, 2 * r, from);
    arc.arcTo(c.x() - r, c.y() - r, 2 * r, 2 * r, from, span);
    for (const double a : {from, from + span}) {
        const double t = a * std::numbers::pi / 180, sign = a == from ? -1 : 1;
        const QPointF tip(c.x() + r * std::cos(t), c.y() - r * std::sin(t));
        const QPointF along(-std::sin(t) * sign, -std::cos(t) * sign);   // the arc's direction away from the other end
        const QPointF out(std::cos(t), -std::sin(t));
        heads.moveTo(tip + along * (-head) + out * head * 0.6);
        heads.lineTo(tip);
        heads.lineTo(tip + along * (-head) - out * head * 0.6);
    }
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const double ink = kCursorStroke * s, rim = kCursorRim * s;
    for (const auto& [rgb, wider] : {std::pair{kCursorHalo, 2 * rim}, std::pair{kCursorInk, 0.0}}) {
        const QPen pen(colour(rgb), ink + wider, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.strokePath(arc, pen);
        p.strokePath(heads, pen);
    }
    p.end();
    cursor = QCursor(pixmap, hot, hot);
    made_for = dpr;
    return cursor;
}

QIcon app_window_icon() {
    QIcon icon;
    for (const int n : {16, 20, 24, 32, 40, 48, 64, 96, 128, 256}) icon.addFile(QString(":/icons/otaru-icon-%1.png").arg(n));
    return icon;
}

}  // namespace otaru::app::style
