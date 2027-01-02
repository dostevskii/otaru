#pragma once
// The Qt side of the screen's tokens (P8-R2, P8-R3, P8-R10): colours, the palette, fonts and device-pixel snapping, all
// from app/theme.hpp. No style sheet (P7-R5).
#include <QColor>
#include <QCursor>
#include <QFont>
#include <QIcon>
#include <QImage>
#include <QPalette>
#include <QRectF>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/theme.hpp"
#include "engine/colormath.hpp"

class QPainter;

namespace otaru::app::style {

// P8-R16: the Qt platform plugin and its font engine. main puts it in QT_QPA_PLATFORM before QApplication when that
// variable is empty; a variable already set wins and stderr says so in one line.
#ifdef __APPLE__
inline constexpr const char* kPlatformOption = "cocoa:fontengine=freetype";
#else
inline constexpr const char* kPlatformOption = "windows:fontengine=freetype";
#endif

// 0xRRGGBB at alpha. P9-R28: through display::to_monitor with set_ui_monitor's matrix while there is one (the alpha
// as it is). Colours mixed from tokens are mixed in sRGB first and then passed here once (Figma converts the final
// pixel).
QColor colour(uint32_t rgb, double alpha = 1.0);
// P9-R28 (owner 2026-11-19), UI thread: the monitor's primaries (display::icc_primaries, PCS D50 columns) the UI's
// colours follow, nullopt for none. A ui_matrix within 1e-3 of identity in every entry counts as none (an sRGB
// monitor's profile leaves every colour bit-exact; coordinator ruling 2026-11-19). When that changes, the app's and
// the tooltips' palette again (set_theme of the current theme); repainting the widgets and the colours they keep is
// the caller's (MainWindow::follow_monitor). Only the real app follows its monitor; self-tests stay sRGB.
void set_ui_monitor(std::optional<Mat3> monitor_xyz_d50);
bool ui_converts();   // colour() converts (a matrix other than identity is set)
// P8-R17, UI thread: t becomes the current theme; Qt's colour scheme Dark or Light (the title bar follows), then
// palette() as the app's and the tooltips' palette (QToolTip keeps its own, which Qt resets from Windows at a scheme
// change: pre-flight F25). Every widget repaints on the palette change and reads ui() as it paints.
void set_theme(theme::ThemeName t);
theme::ThemeName current_theme();
const theme::Colours& ui();   // the current theme's colours: every widget reads its chrome here, when it paints
// P8-R3, from ui(): Window = background; WindowText, Text, ButtonText, ToolTipText = text; Base, Button = card;
// AlternateBase, ToolTipBase = plot; BrightText, Highlight = selection; HighlightedText = onSelection;
// PlaceholderText = dim; Light, Midlight, Mid = rule; Dark, Shadow = wall. Disabled WindowText, Text, ButtonText: text
// at kDisabledOpacity.
QPalette palette();
// The UI fonts (owner decisions 2026-11-15, spec 6-35, 6-36): Pretendard (Regular, Medium, SemiBold = Normal, Medium,
// DemiBold; P9-R25: Light; all four the release's TrueType files, 2026-11-19) inside the exe as
// :/fonts/Pretendard-*.ttf; when it cannot be had, Inter for Latin and Pretendard JP for Hangul from
// <exe>/fonts/<set>/; Pretendard JP also draws kana's and kanji's missing glyphs (owner 2026-12-30, spec item 143); Martian Mono Regular, the info overlay's (P8-R29, owner 2026-11-17), and Light (P9-R25), inside
// the exe as :/fonts/MartianMono-*.ttf. load_fonts (apply()
// calls it) registers all twelve; the files that did not load go to stderr in one line. With none of them the system's
// default font is the last resort. In those four families OTARU's files replace each style Windows has installed with
// the same weight, style, stretch and style name (P8-R16; how, and the limits: load_fonts).
void load_fonts();
// load_fonts' twelve files in order (Pretendard Regular, Medium, SemiBold, Inter ×3, Pretendard JP Regular, Medium,
// SemiBold, Martian Mono Regular, then P9-R25's Pretendard Light and Martian Mono Light): the resource paths, then the
// paths beside the exe.
QStringList font_files();
// Each of those files' registered family, empty where it failed.
QStringList loaded_font_families();
QStringList font_families();          // Pretendard, Inter, Pretendard JP: what font() asks for, in that order
// font_families() (QFont::setFamilies), so a glyph comes from the first of them that is there and has it; px is the
// design number (P8-R36), drawn at setPixelSize(theme::type_px(px)): px × kTypeScale rounded to a whole logical px, as
// Qt would round any size (1.5 × that physical px at 150 %; P9-R24: kTypeScale 1, px logical px). P8-R16:
// setHintingPreference(QFont::PreferNoHinting) and NoSubpixelAntialias in the style strategy; apply() keeps setting
// font(kAppFont) as the app font, so menus, combo boxes, line edits, dialogs and tooltips get the size and both too.
QFont font(int px, QFont::Weight weight = QFont::Normal);
// P9-R25 (owner 2026-11-18, the Figma app design; spec 5): the text he drew in the right card and Library | Develop,
// at px logical px, tracked kDesignTracking %. English: Martian Mono at `english` (Normal or Light), then
// font_families() for what it has no glyph for; Korean ("한국어는 프리텐다드로 그대로"): font(px), Pretendard
// Regular. The language is the current one when it is called: a font set on a widget is set again at a language
// change.
QFont design_font(int px, QFont::Weight english);
// P9-R25 (spec 7): the menu bar's, in both languages: Pretendard Light kMenuFont, tracked kDesignTracking %.
QFont menu_font();
// load_fonts, Fusion, set_theme(t), font(kAppFont) as the app font; before any window.
void apply(theme::ThemeName t = theme::ThemeName::DarkGray);
// The owner's program icon, every size of :/icons/otaru-icon-N.png (2026-11-19); main() sets it as the window icon.
QIcon app_window_icon();
// r with its edges moved to the nearest whole device pixel (p's deviceTransform: scale and translation only).
QRectF snapped(const QPainter& p, const QRectF& r);
// A region card in r (P8-R4): snapped; a wall rounded rect (kCardRadius), the panel one device px inside it, so the
// border is one device px at any pixel ratio (a pen would spread over two at 150 %). The current theme's colours.
void paint_card(QPainter& p, const QRectF& r);

// The drawn icons (P8-R3, P8-R10): OTARU's own paths, drawn to look like the SF Symbols SpektraLab shows (no outline
// or code taken from SpektraLab or Apple, NOTICE): Undo / Redo a U-turn arrow
// (arrow.uturn.backward / forward); a side panel shown as a framed window with that side's pane filled, hidden with
// the pane empty (rectangle.lefthalf.filled, P8-R5); Chevron a bold ">" (chevron.right; turn it for down).
enum class Glyph { Undo, Redo, LeftPanel, LeftPanelHidden, RightPanel, RightPanelHidden, Chevron, WithoutFilm, More,
                         Crop, RotateLeft, RotateRight, FlipHorizontal, FlipVertical, Lock, Swap, Negative, Mask };   // plan 24 task 8: Mask, the top bar's Masking button; plan 15c task 5: the Crop & Rotate section's and the top bar's
// g filling the square box in c (a side panel's frame 6 % wider on each side, its edges on whole device px of p):
// QPainterPath, antialiased, so it is drawn at the device's resolution. p is restored.
void draw_glyph(QPainter& p, Glyph g, const QRectF& box, const QColor& c);
// P9-R25 (spec 9.3): a right section header's fold icon, a V centred on `centre`: (-kFoldHalfW, -kFoldHalfH),
// (0, kFoldHalfH), (kFoldHalfW, -kFoldHalfH) stroked kFoldStroke in c, round caps, mitre join; turned -90° (pointing
// right) unless open. Antialiased; p is restored.
void draw_fold(QPainter& p, QPointF centre, bool open, const QColor& c);

// P8-R29 (owner 2026-11-17): Martian Mono Regular at px, then font_families() for what it has no glyph for (Hangul in
// a file name); no hinting and greyscale antialiasing as font().
QFont mono_font(int px);
// P8-R29 (owner 2026-11-17, Lightroom's look, Figma "Info Overlay"): the lines in kOverlayText, no box, the first in
// mono_font(kOverlayNameFont), the rest in mono_font(kOverlayFont), line i's top kOverlayLineTop[i] below the block's
// (its baseline one ascent lower), over a soft black shadow: the text's coverage drawn kOverlayShadowOffset right and
// down, blurred (Gaussian, sigma kOverlayShadowBlur), times kOverlayShadowGain (clipped to 1) and kOverlayShadowAlpha;
// the text over it. The figures are design numbers (P8-R36: × kTypeScale logical px).
// QImage::Format_ARGB32_Premultiplied at dpr (device px, P8-R16's font engine),
// with room for the shadow on every side; offset() is the image's top-left from the text block's top-left (device px,
// negative). Made once per call (nothing per frame). Null for no lines.
QImage overlay_image(const std::vector<std::wstring>& lines, double dpr);

// The canvas's zoom-in cursor (P8-R9): a magnifier with a "+" in its lens, kCursorInk in a kCursorHalo rim, drawn as
// OTARU's own paths (theme's kCursor* fractions) at dpr into a kCursorSize logical px pixmap; its hot spot is
// kCursorHot x kCursorSize, and the lens centre is on the device pixel Qt makes of it (zoom_lens_centre). Made once per
// dpr (the last one kept); UI thread only.
QCursor zoom_cursor(double dpr);
// Plan 25a (P25a-R7): the crop mode's rotate cursor outside the box, a curved double arrow in kCursorInk with a kCursorHalo rim,
// kCursorSize logical px at dpr, its hot spot in the middle. Made once per dpr.
QCursor rotate_cursor(double dpr);

}  // namespace otaru::app::style
