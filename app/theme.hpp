// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#pragma once
// The screen's tokens (P8-R2, spec 12.6): every colour and size of the look, in one pure header (no Qt). SpektraLab's
// figures are converted to logical px here; app/style.* turns them into Qt objects. Nothing else writes these numbers.
// A type size (k*Font, and the info overlay's figures) is a design number instead, drawn at × kTypeScale (1 since
// P9-R24: logical px again; a font drawn in whole logical px, type_px).
#include <algorithm>
#include <cstdint>

namespace otaru::app::theme {

// Half to even, by hand (<cmath> is not constexpr in C++20).
constexpr int round_even(double x) {
    long long i = static_cast<long long>(x);
    if (x < double(i)) --i;   // floor
    const double frac = x - double(i);
    if (frac != 0.5) return int(frac < 0.5 ? i : i + 1);
    return int(i % 2 == 0 ? i : i + 1);
}
constexpr int mac(double pt) { return round_even(pt * 10 / 9); }          // a Mac point (12.6)
constexpr int bare(double x) { return round_even(x * 0.77 * 10 / 9); }    // a bare number on a Mac-point page
constexpr int scene(double pt) { return round_even(pt * 0.9625); }        // a scene point
constexpr int type(int px) { return px < 11 ? 11 : px; }                  // type is never below 11 (but P9-R25's)
// P9-R25 (owner 2026-11-18, the Figma app design: "내가 피그마에서 메뉴의 폰트 크기를 20픽셀로 그렸으면 150%
// 일때 폰트 크기가 20픽셀로 보이기를 원해."): a number N in the owner's Figma is N physical px on his 150 % screen,
// N / 1.5 logical px. Fonts and widget sizes and places take the nearest whole logical px (1.5-px steps at 150 %); a
// shape QPainter draws takes fig(N) itself, so at 150 % it is the Figma's own px (docs/superpowers/specs/2026-11-18-
// otaru-figma-app-design.md, sections 2 and 6). Only what the owner drew follows it; the rest keeps its size (spec 16).
constexpr double fig(double n) { return n / 1.5; }
// P8-R36 (owner 2026-11-17, feedback 15: "150%를 사실상 기본으로 두고, 피그마에 보이는 폰트크기로 화면에 그려지게해";
// asked, "피그마 숫자 = 실제 픽셀"): every type size here (k*Font, the overlay's figures) is a design number N, meant as N
// physical px on a 150 % screen: N × kTypeScale logical px. Fix round 1 (review I1): Qt sizes a font in whole logical
// px only (it rounds a point size's pixel size, qfontdatabase.cpp:2838-2839), so a font is drawn at type_px(N), N ×
// kTypeScale rounded (N / 1.5 never ends in .5): 1.5 × type_px(N) physical px at 150 % (11 → 10.5, 12 → 12, 13 → 13.5,
// 15 → 15, 16 → 16.5, 32 → 31.5), the same logical px on any screen. Text only: line heights, cells, gaps and icons
// stay in logical px, but the info line's em-based separators and dot (below). type() keeps the design numbers at 11
// or more. P9-R24 (owner 2026-11-18: "글자크기 저번에 2/3정도로 작아지도록 했었지? 지금 그거 다시 되돌릴 수 있나?"):
// the size part of P8-R36 undone, kTypeScale 1: a design number N is N logical px again (1.5 N physical px at 150 %);
// the weights, greys and tracking stay.
inline constexpr double kTypeScale = 1.0;
constexpr int type_px(double design) { return round_even(design * kTypeScale); }

// 12.6 colours, 0xRRGGBB. P8-R17 (owner 2026-11-16, feedback 7): the chrome's colours, every one R = G = B, in two
// themes the user picks in Settings › Theme. Dark Gray (the first): each of SpektraLab's dark values (Theme.swift;
// wall: AppearanceTokens.swift) as the grey of its Rec.709 luma, rounded, so the brightness stays. Light Gray (P8-R18):
// SpektraLab's light values made grey the same way, the surfaces (background, panel, wall, plot, rule, field, toggle
// off) 30 levels darker, off white. Task 10 fix round 1 (design review): card 41 darker (#AFAFAF, 7 L* under the panel,
// the darkest grey that keeps the chip words at 4.5:1), dim at least 4.5:1 on the panel for small text (#4F4F4F),
// secondary text a step above it (#383838); faint keeps the light value's 2.44. P8-R36 (owner 2026-11-17, feedback 14:
// "프로그램의 모든 글자가 너무 밝아. 배경과의 대비비를 줄여."): Dark Gray's text greys lower and evenly apart, L* about 80,
// 67, 54 (13 apart): text #C6C6C6 (10.6:1 on the panel; titles, values), secondary text #A3A3A3 (the owner's Figma
// sample, 7.2:1; names), dim #808080 (4.6:1, small text keeps 4.5). Widgets read the current theme's table when they
// paint (style::ui()). P9-R25 (owner 2026-11-18, the Figma app design, spec 4): Dark Gray's panel #282828 (the owner's
// cards, Resolve's panel colour; text 8.6:1, secondary text 5.8:1 and dim 3.7:1 on it, knowingly under 4.5), and 15
// tokens for the parts he drew: the menu bar and its words; a right section's title and fold icon; a control's name,
// value, value box and its edge; the slider's track and dot; the choice boxes' and chips' fill (control); Library |
// Develop's track, pill and words (on, off). Dark Gray: the Figma's colours; Light Gray: the token each place uses
// today, so its look keeps its colours.
enum class ThemeName { DarkGray, LightGray };
struct Colours {
    uint32_t background, panel, wall, card, plot, rule, field, text, secondary_text, dim, faint, selection,
        on_selection, selection_frame, toggle_off, shadow,
        menu_bar, menu_text, title, fold, name, value, value_box, value_edge, track, dot, control, mode_track,
        mode_pill, mode_on, mode_off;
};
inline constexpr Colours kDarkGray{0x1D1D1D, 0x282828, 0x101010, 0x343434, 0x262626, 0x3F3F3F, 0x3F3F3F, 0xC6C6C6,
                                   0xA3A3A3, 0x808080, 0x6D6D6D, 0xFFFFFF, 0x0E0E0E, 0xF8F8F8, 0x434343, 0x000000,
                                   0x282828, 0x868686, 0xC3C3C3, 0x7B7B7B, 0x989898, 0x989898, 0x1B1B1B, 0x303030,
                                   0x474747, 0xB0B0B0, 0x3F3F3F, 0x121212, 0x5B5B5B, 0xAFAFAF, 0x686868};
// Light Gray's 15, in order: background, text, text, dim, secondary text, text, card, card, rule, selection, card,
// card, selection, on selection, secondary text.
inline constexpr Colours kLightGray{0xCCCCCC, 0xC2C2C2, 0xA3A3A3, 0xAFAFAF, 0xD7D7D7, 0xA9A9A9, 0xB3B3B3, 0x1E1E1E,
                                    0x383838, 0x4F4F4F, 0x797979, 0xFFFFFF, 0x0E0E0E, 0x1E1E1E, 0xABABAB, 0x000000,
                                    0xCCCCCC, 0x1E1E1E, 0x1E1E1E, 0x4F4F4F, 0x383838, 0x1E1E1E, 0xAFAFAF, 0xAFAFAF,
                                    0xA9A9A9, 0xFFFFFF, 0xAFAFAF, 0xAFAFAF, 0xFFFFFF, 0x0E0E0E, 0x383838};
constexpr const Colours& colours(ThemeName t) { return t == ThemeName::LightGray ? kLightGray : kDarkGray; }
// P8-R36 fix round 1 (review M1): the scroll bar's knob and the slider's rest mark are drawings, not text, so they keep
// the grey they had before P8-R36 (secondary_text then: Dark Gray kDarkGrayMark; Light Gray's never changed), at their
// own alphas.
inline constexpr uint32_t kDarkGrayMark = 0xD8D8D8;
constexpr uint32_t mark_grey(ThemeName t) {
    return t == ThemeName::LightGray ? kLightGray.secondary_text : kDarkGrayMark;
}
// P8-R19 (owner 2026-11-16, feedback 6): the canvas's surround (the fit inset's band and the letterbox), picked by a
// right click on it, in the menu's order (Lightroom's, from general knowledge). Neutral greys at L* 0, 100, 7, 50, 78:
// Dark Gray's panel before P9-R25 (kept: the surround was not drawn), #777777 (the photo's 18 % mid grey) and Light
// Gray's panel; Lightroom's own greys are not known. Each theme keeps its own, first its own name's grey.
enum class Surround { Black, White, DarkGray, MediumGray, LightGray };
inline constexpr uint32_t kSurroundDarkGray = 0x161616;
constexpr uint32_t surround_colour(Surround s) {
    constexpr uint32_t kColour[] = {0x000000, 0xFFFFFF, kSurroundDarkGray, 0x777777, kLightGray.panel};
    return kColour[int(s)];
}
// Owner 2026-12-25: the grid and Compare stand on the surround too. What they draw on it (stars, names, frames) takes the table that reads
// there whatever the theme: Dark Gray's on the two dark grounds, Light Gray's on the light ones; on Medium Gray its small parts near black.
constexpr Colours ground_colours(Surround s) {
    Colours c = s == Surround::Black || s == Surround::DarkGray ? kDarkGray : kLightGray;
    if (s == Surround::MediumGray) c.secondary_text = c.dim = c.title = 0x0E0E0E;
    return c;
}
constexpr Surround default_surround(ThemeName t) {
    return t == ThemeName::LightGray ? Surround::LightGray : Surround::DarkGray;
}
// Colours that carry meaning, the same in every theme (owner 2026-11-16: "버튼과 색온도/틴트 슬라이더 같이 의미전달하는
// 것은 그대로 둬"): the accent (Export, the developing dot) and danger (Theme.swift:42-44, 52); the WB bands, the scopes'
// and the cursor's colours below.
inline constexpr uint32_t kAccent = 0xE1A95F, kDanger = 0xE8796B;
// plan 27 task 3 fix round 1: danger as TEXT. kDanger is about 1.75:1 on Light Gray's window; this darker red is 4.6:1 on its panel and 5.1:1 on its
// background. Dark Gray keeps kDanger (5.9:1).
inline constexpr uint32_t kDangerLight = 0x962418;
constexpr uint32_t danger_text(bool light_gray) { return light_gray ? kDangerLight : kDanger; }
// P9-R25 (spec 4, 11): the switch, on (its track, the knob at the right) and off (the knob at the left), every theme.
inline constexpr uint32_t kSwitchOn = 0x0AC074, kSwitchOnKnob = 0x272727, kSwitchOff = 0x121212,
                          kSwitchOffKnob = 0x474747;
inline constexpr double kDisabledOpacity = 0.38;   // a control that cannot be used, label and control together

// 12.1 and the region cards (logical px). Cards: WindowToolbar.swift:106-112 (radius 10, gap 8 bare; shadow 0.28,
// radius 10, y 3); top bar: WindowToolbar.swift:33 (44 Mac pt).
// P9-R25: the right card 318, the default and the narrowest (the Figma's section 474 px = 316 inside, its border).
inline constexpr int kLeftPanelWidth = 246, kRightPanelWidth = 318, kMinWidth = 1100, kMinHeight = 718, kAppFont = 13;
inline constexpr int kRightPanelMax = 720;   // P8-R30: the right card's widest, dragged (twice 12.1's 360 then)
// P8-R30: the right card's width for a wish px in a room (logical px: a window's or a screen work area's width): within
// [kRightPanelWidth, kRightPanelMax] and at most what keeps the canvas at 12.1's minimum, room - (kMinWidth -
// kRightPanelWidth); never under kRightPanelWidth (fix round 1, M4: a restored width never pushes the window past the
// screen).
constexpr int right_width_in(int px, int room) {
    return std::max(kRightPanelWidth, std::min({px, kRightPanelMax, room - (kMinWidth - kRightPanelWidth)}));
}
inline constexpr int kCardRadius = bare(10), kCardGap = bare(8), kShadowBlur = bare(10), kShadowY = bare(3);  // 9 7 9 3
// P9-R14 (12.1 "필름 스트립 160", 12.6 그리드 칸; not in the owner's Figma, so today's units): the film strip card's
// height; between cells kCellGap, a picture kCellPad inside its cell; the current cell a card rounded rect (corners
// kCellRadius) inside a kCellFrame selectionFrame line; the grid's cell (P9-R15, 12.6's default).
// P14b-R13: the cell's footer line under its picture (a cell is its picture's square and kCellFooter more); the strip card is
// 160 + kCellFooter high so the strip's picture stays 115 px; kMinHeight is 718 so the canvas stays 404 high
inline constexpr int kCellFooter = 18;
inline constexpr int kStripHeight = 160 + kCellFooter, kCellGap = 2, kCellPad = 7, kCellRadius = 4, kCellFrame = 2, kGridCell = 112;
// P14-R8, P14-R9: a selected cell's border (not the current cell's) is the current cell's selection_frame paler, kCellSelected
// of the way from the card's colour to it (cell_selected_colour), the same kCellFrame thick; so it is a quieter frame in
// either theme (selection_frame is near white in Dark Gray, near black in Light Gray). The edited badge: a kBadge round
// disc kBadgeInset from the cell's bottom right, kAccent behind three white slider lines (kBadgeLine thick, the lines'
// inset from the disc's sides kBadgeLineInset).
inline constexpr double kCellSelected = 0.5;
constexpr uint32_t cell_selected_colour(const Colours& c) {   // R = G = B themes: one channel mixed, as grey
    const uint32_t a = c.card & 0xFF, b = c.selection_frame & 0xFF, m = uint32_t(round_even(a + (double(b) - a) * kCellSelected));
    return m * 0x010101;
}
inline constexpr uint32_t kBadgeLineColour = 0xFFFFFF;
inline constexpr int kBadge = 14, kBadgeInset = 4;
// plan 28 R3 / C15: the missing badge is a kBadge disc of kDanger kBadgeInset from the cell's top right, a white "!" (kBadgeLineColour) of this px size.
inline constexpr int kMissingBadgeFont = 10;
inline constexpr double kBadgeLine = 1.0, kBadgeLineInset = 3.5;
// plan 16 (P16-R9, final review F4): a virtual copy's folded corner, kCopyCurl logical px up and across from the picture's lower left: the cut corner in the
// card's colour, a light flap, a line on the fold. It stays clear of the badge (bottom right), the footer and the cell's frame at every cell size (test_app_thumb_layout).
inline constexpr int kCopyCurl = 14;
// P14b-R13: the line under a cell's picture (12.6: kSubFont, 11 pt): a cell is its picture's square and then kCellFooter more.
// From the left kFooterPad in: the stars (filled, kFooterStar across, kFooterStarGap between); from the right: the flag
// (kFooterFlag high), then the color label's dot (kLabelDot across), kFooterGap apart. A rejected photo's picture is
// dimmed by kRejectDim black. The five label colours: Red, Yellow, Green, Blue, Purple (a Label's value - 1).
inline constexpr int kFooterPad = 6, kFooterStar = 11, kFooterStarGap = 1, kLabelDot = 8, kFooterFlag = 11,
                     kFooterGap = 6;
inline constexpr double kRejectDim = 0.45;
// The strip only (owner 2026-12-25): a labelled photo's picture stands in a frame of its label's colour, this thick (kCellPad holds it).
inline constexpr int kLabelFrame = 3;
// plan 14c task 6 (P14c-R13): the grid's header card above its cells (not in the owner's Figma, so today's units): two rows of kGridHeadRow
// (the count and the sort and the cell size; the filter bar), chips kHeadChip high kHeadChipGap apart (a group of chips kHeadGroupGap from the
// next), the sort's box kHeadSort wide and its direction kHeadDir, the cell size's track kHeadSlider wide with a kHeadKnob disc. The cell is
// kGridCellMin .. kGridCellMax (kGridCell the default), saved in app.json as "grid_cell".
inline constexpr int kGridCellMin = 64, kGridCellMax = 256;
// The masonry grid (owner 2026-12-30: for looking at the photos, like Pinterest): nothing but the pictures, kMasonryGap apart (the grid's left
// margin too; on the right half of it and the bar's lane), square corners (owner 2026-12-30). The current and the selected cell: a line kMasonryRing thick,
// kMasonryRingGap outside the picture. The marks are over the picture's foot, on a shade kMasonryShade high, only under the pointer.
inline constexpr int kMasonryGap = 12, kMasonryRing = 3, kMasonryRingGap = 2, kMasonryShade = 56;
inline constexpr int kGridHeadRow = 28, kGridHeadHeight = 2 * kGridHeadRow, kHeadChip = 18, kHeadChipGap = 3, kHeadGroupGap = 12,
                     kHeadSort = 124, kHeadDir = 22, kHeadSlider = 96, kHeadKnob = 10, kHeadStar = 11, kHeadChipRadius = 4;
// plan 26 (P26-R1): the search box between the count and the sort box, kHeadSearch wide (the sort box's height); it goes before the sort box does,
// and not before the count has kHeadCountMin left. The Keyword List's arrow cell kKeywordArrow wide (R5); a smart collection's funnel kRowFunnel
// wide at the name's x with the name kRowFunnelGap after it (R10).
inline constexpr int kHeadSearch = 180, kHeadSearchMin = 110, kHeadCountMin = 96, kKeywordArrow = 12;   // the search box 110..180 wide
// The same at the info line's right end: the open photo's filled stars (kInfoStar across, kInfoStarGap between), kInfoDotGap, the dot.
inline constexpr int kInfoStar = 10, kInfoStarGap = 1;
inline constexpr uint32_t kLabelColours[5] = {0xE5534B, 0xE8B93A, 0x4CAF6A, 0x4A8FE0, 0x9B6BDB};
inline constexpr double kShadowAlpha = 0.28;   // the cards' shadow: the theme's shadow colour at this alpha
// A blurred shadow has about half its alpha at the shape's edge (SwiftUI .shadow(radius:)): the ground just outside a
// card. Measured in SpektraLab, the gaps stay lighter than the cards (#181b1f-#191c21 around #14161a); so in Dark Gray.
// In Light Gray the shadow takes the gaps under the cards (pre-flight F22: 184 mid-way, the panel 194).
inline constexpr double kShadowEdgeAlpha = kShadowAlpha / 2;
inline constexpr int kCardInset = 1;   // widgets in a card sit past its border (one device px at any ratio >= 1)
// ... and this far below its top and above its bottom edge, off the corner arcs (a scroll bar, a corner button).
inline constexpr int kCardClear = kCardRadius;
// The top bar (P8-R5): WindowToolbar.swift:33, 36-38, 49, 58 (height, centring width, switch width, spacing, pads);
// round buttons and the Export pill MainWindowLayout.swift:553, 598, 605-611, Buttons.swift:86-95, Theme.swift:102;
// Library | Develop MacModeSwitch.swift:37-61; a press dims to kPressedOpacity (Buttons.swift:18).
inline constexpr int kTopBarHeight = mac(44), kTopBarPad = bare(12), kTopBarSpacing = mac(10);   // 49 10 11
inline constexpr int kRoundButton = mac(28), kRoundGlyph = round_even(0.42 * mac(28));          // 31 13
inline constexpr int kExportWidth = mac(84), kExportFont = bare(16);                            // 93 14
// P9-R25 (spec 8): Library | Develop, the Figma's 249.68 x 42.14 track (the cells its halves; 249 x 42) and its words
// 14 px (13.5); drawn, the chosen side's pill 113.75 x 37.42, 3.03 inside the track's end.
inline constexpr int kModeWidth = 166, kModeTrack = 28, kModeFont = 9;
inline constexpr double kModePillWidth = fig(113.75), kModePill = fig(37.42), kModePillEnd = fig(3.03);
inline constexpr int kCentreFrom = mac(1200);   // 1333: window width (logical) from which the mode switch is centred
// The right group's gaps: between the round buttons (MainWindowLayout.swift:556), before Export (+2, :599) and before
// the panel toggle (10 + 4, WindowToolbar.swift:49, 79).
inline constexpr int kBarRoundGap = mac(6), kBarExportGap = mac(8), kBarToggleGap = mac(14);   // 7 9 16
inline constexpr double kPressedOpacity = 0.72;
inline constexpr double kBarDisabledOpacity = 0.5;   // a top-bar button that is off (measured on SpektraLab's bar)
// The info line (MacInfoStrip.swift:55-63, 71-72, 131-132): 31 13 11 16, the state's dot 6 Mac pt and its text 5 after
// it, in proportion to the line's text: P8-R36 fix round 1 (review M2) scales them as the text (type_px): 7 6
// (P9-R24; 5 4 at the 2/3 scale).
inline constexpr int kInfoHeight = mac(28), kInfoFont = mac(12), kInfoPad = mac(10), kInfoGap = mac(14),
                     kInfoDot = type_px(mac(6)), kInfoDotGap = type_px(mac(5));
// Its separators, each a box with the "·" centred: within the exposure " · " (MacInfoStrip.swift:171-174), within the
// develop line "  ·  " (Format.swift:12); measured on SpektraLab's screenshot as 1.1 and 1.7 em of the line's text
// (Pretendard's space and dot are narrower than SF's, so the strings alone would not copy the look), the text as drawn
// (P8-R36 fix round 1, review M2: type_px(kInfoFont), 13 logical px since P9-R24): 14 22 (10 15 at the 2/3 scale).
inline constexpr int kInfoSep = round_even(1.1 * type_px(kInfoFont)),
                     kInfoDevelopSep = round_even(1.7 * type_px(kInfoFont));
// The canvas (DevelopCanvas.swift:549-558): at fit the photo stands this far inside it on every side (13); 100 % uses
// the whole canvas.
inline constexpr int kCanvasInset = mac(12);
// The Navigator's box (Task 6 fix round 1): width : height 3:2 (the camera's shape), the same with any photo or none,
// so nothing under it moves (SpektraLab desktop's fixed well, theme.css:710-723; HistogramPanel.swift:21-23).
inline constexpr double kNavigatorAspect = 1.5;
// Its view rectangle at 100 % (final fix wave F3): a light one-device-px line with a dark one just inside it, the same
// in both themes (the cursor's ink and halo), so it reads on a black or a white picture.
inline constexpr uint32_t kNavViewLight = 0xFFFFFF, kNavViewDark = 0x000000;
// The canvas's magnifier cursor (P8-R9, OTARU's own; SpektraLab has none): in a Windows cursor's 32 logical px box,
// black ink in a white halo so it shows on any photo. Its shape in fractions of the box (Task 7 fix round 1, the design
// review's candidate A: about 20 x 20 logical px of ink, the arrow's and the hands' size): the hot spot (the lens
// centre), the lens radius (stroke centre), the "+" half-arm (flat caps), the ring and "+" stroke, the handle stroke
// and its end (round caps), the white rim on each side.
inline constexpr int kCursorSize = 32;
inline constexpr uint32_t kCursorInk = 0x000000, kCursorHalo = 0xFFFFFF;
inline constexpr double kCursorHot = 0.25, kCursorLens = 0.16, kCursorArm = 0.085, kCursorStroke = 0.05,
                        kCursorGrip = 0.085, kCursorHandle = 0.58, kCursorRim = 0.03;

// P8-R26 (owner 2026-11-17, feedback 13-2) and P8-R36 (feedback 14: "타이틀이 아닌것은 regular 굵기로 써", then "구역
// 제목도 레귤러로 바꾸고, 폰트 컬러로 위계를 줘."): the side panels' three type levels by size and grey only (the theme's
// R = G = B tokens), every one Regular: 1 a section's or card's title kTitleFont in text (folded: secondary_text);
// 2 a control's name kLabelFont in secondary_text, its value kValueFont in text (tabular figures); 3 a small line under
// a name kSubFont in dim. History rows kRowFont in secondary_text (current: the white pill, on_selection; undone: dim).
// P9-R24: drawn at 150 % (type_px, scale 1): titles 21, names and values 18, small lines 16.5; History rows 19.5.
// Titles 14 again (P8-R36 fix round 1 had raised them to 15 only because 14 / 1.5 drew as 13 / 1.5 did). P9-R25: the
// right card's levels are the Figma's (below); these stay for the left card (its titles, the Navigator's buttons).
inline constexpr int kTitleFont = 14, kLabelFont = 12, kSubFont = 11;
static_assert(kTitleFont > kLabelFont && kLabelFont > kSubFont && kSubFont == type(kSubFont));

// P9-R25 (owner 2026-11-18, the Figma app design; spec 5, 6): the parts he drew, at fig(N) of his N px. A whole number
// is a font size or a widget's size or place, the nearest to N / 1.5; its comment gives N and, in parentheses, that
// whole number's px at 150 %. English: Martian Mono (Regular, Light) but the menu bar's Pretendard Light; Korean:
// Pretendard Regular throughout but the menu bar's Light. Every drawn text tracked -3 %.
// - The menu bar (spec 7): 42 high (42), its words 20 (19.5), the app name 57.32 from the left (57), its end 54.64
//   before File (54), the menu words 23.85 apart (24). kMenuItemPad, OTARU's own: each menu word's box reaches this far
//   beyond its text (an open menu's highlight; Fusion's is 4), the boxes kMenuGap - 2 kMenuItemPad apart.
inline constexpr int kMenuBarHeight = 28, kMenuFont = 13, kMenuLead = 38, kMenuNameGap = 36, kMenuGap = 16,
                     kMenuItemPad = 4;
// - Type: a right section's title and Library | Develop 14 (13.5), a control's name and value 12 (12), the small text
//   (choice boxes, chips, switch words, the line under a name) 10 (10.5).
inline constexpr int kPanelTitleFont = 9, kPanelFont = 8, kSmallFont = 7;
inline constexpr int kDesignTracking = 97;
static_assert(kPanelTitleFont == kModeFont && kPanelTitleFont > kPanelFont && kPanelFont > kSmallFont &&
              kMenuFont == kAppFont);
// - A right section across (316 inside the card): the left pad 23.82 (24), the name column 113 (112.5) right-aligned,
//   15.75 to the track (16.5), the track to the value box 10.75 (10.5), the value box 45.68 from the right (45), its
//   text 12 inside it (12). So the track runs from 102 to 7 before the value box (133.67 at 316).
inline constexpr int kPanelPad = 16, kNameColumn = 75, kNameGap = 11, kBoxGap = 7, kBoxRight = 30, kBoxTextPad = 8;
// - Down: the header 45 (45), 11 to the first row (10.5), rows 30 apart (30), the WB chips' row 40 (40.5), 37 after
//   the last row (37.5).
inline constexpr int kSectionHead = 30, kBodyTop = 7, kRowPitch = 20, kChipRow = 27, kBodyBottom = 25;
// - The fold icon (a V, round caps, mitre join; turned right while folded) in a 10.29 box, its half width and height
//   and its stroke, 7.33 before the title.
inline constexpr double kFoldWidth = fig(10.29), kFoldHalfW = fig(4.4), kFoldHalfH = fig(2.2), kFoldStroke = fig(1.5),
                        kFoldTitleGap = fig(7.33);
// - The slider (spec 10): the track 5 high, corners 2.1; the dot a ring 11 across around a 5 hole (the track shows
//   through it); the value box 65 x 22, corners 2, an edge of one device px.
inline constexpr double kTrackBar = fig(5), kTrackRadius = fig(2.1), kDot = fig(11), kDotHole = fig(5);
inline constexpr double kValueWidth = fig(65), kValueHeight = fig(22), kValueRadius = fig(2);
// - The switch (spec 11): a 25.41 x 12 capsule, its knob 10 across, 1.25 inside the capsule's end; its words 4.9 after
//   it.
inline constexpr double kSwitchWidth = fig(25.41), kSwitchHeight = fig(12), kSwitchKnob = fig(10),
                        kSwitchKnobEnd = fig(1.25), kSwitchLabelGap = fig(4.9);
// - The choice box (spec 12): 20.48 high, square, its text 6 inside, its filled triangle 7.77 x 4.69, 4.54 inside the
//   right end.
inline constexpr double kComboHeight = fig(20.48), kComboTextPad = fig(6), kComboArrowW = fig(7.77),
                        kComboArrowH = fig(4.69), kComboArrowEnd = fig(4.54);
// - The chip (spec 13): 23.72 high (24), corners 5, its text 9 inside each end (9), chips 16.5 apart (16.5).
inline constexpr int kChipHeight = 16, kChipPad = 6, kChipGap = 11;
inline constexpr double kChipRadius = fig(5);

// The left panel's section header (P8-R6), in scene points (Rows.swift:174-219, 226-229; the right one's: P9-R25
// above): 32 high, the chevron 10 in a 12-pt frame and 6 before the title (FoldHeader.titleInset 16 + 12 + 6; the
// title kTitleFont), 16 at the sides; hovered (either panel), the card colour at kHeaderHoverAlpha.
inline constexpr int kHeaderHeight = scene(32), kHeaderChevron = scene(10), kHeaderPad = scene(16),
                     kHeaderChevronFrame = scene(12), kHeaderSpacing = scene(6);   // 31 10 15 12 6
// The slider's rest mark (ValueSlider.swift:183-197): one device px wide in mark_grey (secondaryText's grey before
// P8-R36) at kRestAlpha, as high as the dot (P9-R25) and hidden under it; the dot kThumbHeld times while held.
inline constexpr double kRestAlpha = 0.55, kThumbHeld = 1.12, kHeaderHoverAlpha = 0.5;
// The value's size before P9-R25 (ValueSlider.swift:375-381: 12.5), the names' level's (kLabelFont).
inline constexpr int kValueFont = scene(12.5);   // 12
// The panel's scroll bar: SpektraLab's column scroller, measured on spektralab_pac9ky055r0i1.png (a knob about 8
// logical px wide over the column's right pad, #54565a = secondaryText at 0.30 over the ground, no groove, no arrows):
// an overlay kScrollBar wide that takes no layout width, its knob a kScrollKnob capsule in mark_grey at
// kScrollKnobAlpha.
inline constexpr int kScrollBar = 8, kScrollKnob = 6;
inline constexpr double kScrollKnobAlpha = 0.30;
// The film strip's and the grid's bar (owner 2026-11-26, spec 6.70 1: the faint panel look was not seen): kStripScrollBar
// thick, laid beside the cells (they leave it free), its knob a kStripScrollKnob capsule in the same grey at
// kStripScrollKnobAlpha (hovered or pressed kStripScrollHotAlpha) over a full-length capsule groove at
// kStripScrollGrooveAlpha.
inline constexpr int kStripScrollBar = 12, kStripScrollKnob = 10;
inline constexpr double kStripScrollKnobAlpha = 0.60, kStripScrollHotAlpha = 0.80, kStripScrollGrooveAlpha = 0.12;
// The white-balance tracks' colours, left to right, the same in both themes: a two-colour gradient from the track's
// left end to its right end, linear in sRGB (Theme.swift:194-201's lerp). P9-R25 (spec 4): the Figma's 55 % gradients
// over its #474747 track, as opaque colours (a constant alpha over one colour is the same line).
inline constexpr uint32_t kTemperatureBand[2] = {0x355BAC, 0xAC8748}, kTintBand[2] = {0x247720, 0xAC3C9D};
// 12.6 list rows (P8-R7 History; SpektraLab design/MAC-LIBRARY-UI.md:78-82, Mac points): 24 high, text 13 regular,
// the current row a white pill with corners 5. The pill on the side cards' kHeaderPad column (as the Navigator's
// picture, clear of the overlay knob's lane; Task 6 fix round 1), the text 8 inside it (SettingsWindowRoot.swift:165,
// 177, a flat white-pill list; the library's 14 is an indent per outline level, which a flat list has not).
// kRowFont = 13 (P8-R26; was mac(13) = 14), Regular (P8-R36).
inline constexpr int kRowHeight = mac(24), kRowFont = 13, kRowPillRadius = mac(5), kRowPillInset = kHeaderPad,
                     kRowIndent = kHeaderPad + mac(8);                            // 27 13 6 15 24
inline constexpr int kRowFunnel = 10, kRowFunnelGap = 4;   // plan 26 (P26-R10): a smart collection's row
// P8-R36 fix round 1 (review I1): as drawn (type_px), titles stand above the History rows, the menus and the info line,
// those above the names and values, those above the small lines: 14 > 13 = 13 > 12 > 11 logical px (P9-R24).
static_assert(type_px(kTitleFont) > type_px(kRowFont) && type_px(kRowFont) == type_px(kAppFont) &&
              type_px(kAppFont) == type_px(kInfoFont) && type_px(kInfoFont) > type_px(kLabelFont) &&
              type_px(kLabelFont) == type_px(kValueFont) && type_px(kValueFont) > type_px(kSubFont));
// The scopes card (P8-R15; 12.6 "Histogram 카드", "구역 안 나눔 버튼"; scene points): a plot card with corners 12, 12 from
// the column's sides, 13 inside, 6 above and below (HistogramPanel.swift:34-38, 62-65); head 31, plot 81, footer 21;
// the chevron 13 and 7 before the title (:89-90), the footer's type 11 (:127), the plot's top 2 left clear
// (HistogramPlot.swift:111); OTARU's clipping triangles 8 on a side.
inline constexpr int kScopeRadius = scene(12), kScopeMargin = scene(12), kScopePad = scene(14), kScopeMarginY = scene(6),
    kScopeHead = scene(32), kScopePlot = scene(84), kScopeFooter = scene(22), kScopeChevron = scene(13),
    kScopeChevronGap = scene(7), kScopeFoot = type(scene(11)), kScopeTop = scene(2), kClipTriangle = scene(8);
    // 12 12 13 6 31 81 21 13 7 11 2 8
inline constexpr int kScopePlotMax = 4 * kScopePlot;   // 324, P8-R30: the plot's tallest, dragged (81 .. 324)
// The segmented control (Segmented.swift:20-22, 34-35, 43, 55): a field track 28 high, its words 12.5, the chosen
// one's white capsule 2 inside, 10 at each side of the widest word; the small one in the scopes card's footer 22 / 11.
inline constexpr int kSegHeight = scene(28), kSegFont = scene(12.5), kSegInset = scene(2), kSegPad = scene(10),
    kSegSmallHeight = scene(22), kSegSmallFont = type(scene(11));                                 // 27 12 2 10 21 11
inline constexpr uint32_t kScopeRed = 0xD9584B, kScopeGreen = 0x5DBB6A, kScopeBlue = 0x4A73D8;  // CurvePanel.swift:44-51
// P8-R17: the scopes' Luma in every theme: the histogram's fill (2026-11-15's dim), the waveform's trace and scale
// lines (2026-11-15's text). The waveform adds its traces to its ground, which only a dark one shows: its picture keeps
// Dark Gray's plot in every theme (Light Gray: a dark picture in the light scopes card, as Resolve's).
inline constexpr uint32_t kScopeLuma = 0x898989, kWaveLuma = 0xF9F7F3, kWaveGround = 0x262626;
static_assert(kWaveGround == kDarkGray.plot);
inline constexpr double kScopeLineAlpha = 0.9, kScopeLumaAlpha = 0.55;
// The spec's other scope sizes (P8-R15, logical px): the R, G, B lines 1 wide (HistogramPlot.swift:83, 1.1 pt); the
// waveform's scale words in a column "1023" wide plus 4; the camera row's pieces at least 8 apart
// (HistogramPanel.swift:126); the clipping triangles 2 inside the plot's top corners.
inline constexpr int kScopeLine = 1, kScopeLabelGap = 4, kScopeFootGap = scene(8), kClipInset = scene(2);   // 1 4 8 2
// Task 8 fix round 1 (design review). The waveform's footer is as high as the head (the small switch 5 above and
// below), its plot what is left, so the card keeps its height: 31 and 71. The fold chevron is SpektraLab's chevronDown
// (DrawnIcons.swift:92-94: (-4,-2)-(0,2)-(4,-2), 1.5 stroke, round caps, in a 22 box, SpkIcon.swift:182, 223-224)
// scaled into kScopeChevron. Parade: three boxes kParadeGap apart (Resolve's panels, general knowledge). The waveform's
// scale lines in kWaveLuma at kScopeScaleAlpha, so they do not cut the trace.
inline constexpr int kScopeWaveFooter = kScopeHead,
    kScopeWavePlot = kScopePlot + kScopeFooter - kScopeWaveFooter;   // 31 71
inline constexpr double kScopeChevronBox = 22, kScopeChevronHalfW = 4, kScopeChevronHalfH = 2,
    kScopeChevronStroke = 1.5;
inline constexpr int kParadeGap = 4;
inline constexpr double kScopeScaleAlpha = 0.15;

// P8-R29 (owner feedback 13-7 and 14, 2026-11-17; Lightroom's look, the owner's Figma "Info Overlay"; SpektraLab has
// none): the I info overlay, no box. Its text block's top-left kOverlayMargin from the canvas's top-left (the
// controller's value, a taste question); Martian Mono Regular, the file name kOverlayNameFont, the other lines
// kOverlayFont, the lines' tops kOverlayLineTop from the block's (Figma: 0 / 58 / 88); white text over a soft black
// shadow: the coverage offset by kOverlayShadowOffset right and down, blurred with sigma kOverlayShadowBlur, times
// kOverlayShadowGain (clipped) and kOverlayShadowAlpha. Gain 2 spreads the shadow of a thin 16-px stroke: measured
// over pure white the darkest shadow pixel is 38 on every line, against 91 / 133 / 133 for 0.75 x blur(1.5) alone
// (Task 15b: at 2/3 the size, offset and blur with it, still 38 on every line).
// It lies on the photo, so both themes use the same values. Every figure here is a design number (P8-R36: × kTypeScale
// logical px; the fonts in whole logical px, type_px). P9-R24 (scale 1): logical px again, the name drawn at 48, the
// other lines at 24 physical px at 150 %; the line tops 0 / 58 / 88, the margin 24 and the shadow 1, 1.2 logical px.
inline constexpr int kOverlayMargin = 24, kOverlayNameFont = 32, kOverlayFont = 16, kOverlayShadowOffset = 1;
inline constexpr int kOverlayLineTop[] = {0, 58, 88};
inline constexpr uint32_t kOverlayText = 0xFFFFFF;
inline constexpr double kOverlayShadowBlur = 1.2, kOverlayShadowGain = 2.0, kOverlayShadowAlpha = 0.85;

// Plan 11 task 8 (P11-R12, spec 12.6 "필름·인화지 카드", SpektraLab StockPreviewPanel.swift:70, 383, 455-459, 554-581): the
// film and paper cards under the Film & Paper boxes, in logical px (SpektraLab 100 x 84 shrunk as the rest of the panel):
// a card 96 x 81, its corners 7, the chosen one in a 2 px selection_frame line, kStockGap between cards, the name over a
// shadow (transparent to black at 0.85) in white kStockNameFont SemiBold, two lines at most, kStockNamePad inside; the
// recommended paper's dot (the film's swatch colour) kStockDot across, kStockDotGap before the name, in the caption. A shelf's name (kSmallFont, dim) sits kShelfLabelH above its first card, and
// kShelfGap more lies before a shelf's first card. The strip's own scroll bar runs along its bottom (kStripBar high).
inline constexpr int kStockW = 96, kStockH = 81, kStockRadius = 7, kStockFrame = 2, kStockGap = 8, kStockDot = 5,
                     kStockNameFont = 11, kStockNamePad = 6, kShelfLabelH = 16, kShelfGap = 10, kStripBar = 8, kStockDotGap = 3;
inline constexpr double kStockNameShadow = 0.85;
// P13b-R12: the source tag on a card from another data folder (Fotufilm, SpektraLab): kSourceTagFont px SemiBold white on black at
// kSourceTagAlpha, corners kSourceTagRadius, kSourceTagPadX / kSourceTagPadY inside, kSourceTagInset from the card's top left.
inline constexpr int kSourceTagFont = 11, kSourceTagRadius = 4, kSourceTagPadX = 4, kSourceTagPadY = 1, kSourceTagInset = 4;
inline constexpr double kSourceTagAlpha = 0.55;

}  // namespace otaru::app::theme
