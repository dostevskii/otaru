// app_theme (P8-R2): app/theme.hpp alone — the spec 12.6 colours, the conversions from SpektraLab's points to logical
// px, and the sizes this plan uses. No window.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <utility>

#include "app/theme.hpp"
#include "tests/check.hpp"

using namespace otaru::app::theme;

namespace {

// A theme's 16 cells in Colours order.
std::array<uint32_t, 16> cells(const Colours& c) {
    return {c.background, c.panel, c.wall,  c.card,      c.plot,         c.rule,            c.field,      c.text,
            c.secondary_text, c.dim, c.faint, c.selection, c.on_selection, c.selection_frame, c.toggle_off, c.shadow};
}

// P9-R25: the 15 tokens of the owner's Figma app design, in Colours order after the 16.
std::array<uint32_t, 15> figma(const Colours& c) {
    return {c.menu_bar, c.menu_text, c.title,   c.fold,       c.name,      c.value,   c.value_box, c.value_edge,
            c.track,    c.dot,       c.control, c.mode_track, c.mode_pill, c.mode_on, c.mode_off};
}

int channel(uint32_t c, int shift) { return int((c >> shift) & 255u); }

// WCAG 2: relative luminance (sRGB encoded -> linear, Rec.709 weights) and the contrast (L1 + 0.05) / (L2 + 0.05).
double luminance(uint32_t c) {
    const auto lin = [](int v) {
        const double x = v / 255.0;
        return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(channel(c, 16)) + 0.7152 * lin(channel(c, 8)) + 0.0722 * lin(channel(c, 0));
}

double contrast(uint32_t a, uint32_t b) {
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

double lightness(uint32_t c) {   // CIE L* of an sRGB colour (D65 white Y = 1)
    const double y = luminance(c);
    return y > 216.0 / 24389 ? 116 * std::cbrt(y) - 16 : y * 24389.0 / 27;
}

}  // namespace

int main() {
    // P8-R17, P8-R18 (spec 12.6 "색"): the two themes' 16 colours, every one grey (R = G = B).
    // P9-R25 (owner 2026-11-18, the Figma app design): Dark Gray's panel #282828 (Resolve's panel); Light Gray as it
    // was.
    const std::array<uint32_t, 16> dark = {0x1D1D1D, 0x282828, 0x101010, 0x343434, 0x262626, 0x3F3F3F,
                                           0x3F3F3F, 0xC6C6C6, 0xA3A3A3, 0x808080, 0x6D6D6D, 0xFFFFFF,
                                           0x0E0E0E, 0xF8F8F8, 0x434343, 0x000000},
                                   light = {0xCCCCCC, 0xC2C2C2, 0xA3A3A3, 0xAFAFAF, 0xD7D7D7, 0xA9A9A9,
                                            0xB3B3B3, 0x1E1E1E, 0x383838, 0x4F4F4F, 0x797979, 0xFFFFFF,
                                            0x0E0E0E, 0x1E1E1E, 0xABABAB, 0x000000};
    CHECK(cells(kDarkGray) == dark);
    CHECK(cells(kLightGray) == light);
    CHECK(kDarkGray.panel == 0x282828 && kLightGray.panel == 0xC2C2C2);
    CHECK(surround_colour(Surround::DarkGray) == 0x161616);   // the canvas surround keeps today's grey
    CHECK_EQ(kSurroundDarkGray, 0x161616u);
    // P9-R25: the Figma's colours (spec section 4); Light Gray: the token that place uses today.
    CHECK(figma(kDarkGray) == std::array<uint32_t, 15>{0x282828, 0x868686, 0xC3C3C3, 0x7B7B7B, 0x989898, 0x989898,
                                                        0x1B1B1B, 0x303030, 0x474747, 0xB0B0B0, 0x3F3F3F, 0x121212,
                                                        0x5B5B5B, 0xAFAFAF, 0x686868});
    const Colours& l = kLightGray;
    CHECK(figma(l) == std::array<uint32_t, 15>{l.background, l.text, l.text, l.dim, l.secondary_text, l.text,
                                                l.card, l.card, l.rule, l.selection, l.card, l.card, l.selection,
                                                l.on_selection, l.secondary_text});
    for (const Colours* t : {&kDarkGray, &kLightGray})
        for (const uint32_t c : figma(*t)) CHECK(channel(c, 16) == channel(c, 8) && channel(c, 8) == channel(c, 0));
    // The switch and the WB bands, the same in both themes (spec 4: the Figma's 55 % gradients over #474747, opaque).
    CHECK(kSwitchOn == 0x0AC074 && kSwitchOnKnob == 0x272727 && kSwitchOff == 0x121212 && kSwitchOffKnob == 0x474747);
    CHECK(kTemperatureBand[0] == 0x355BAC && kTemperatureBand[1] == 0xAC8748 && kTintBand[0] == 0x247720 &&
          kTintBand[1] == 0xAC3C9D);
    for (const Colours* t : {&kDarkGray, &kLightGray})
        for (const uint32_t c : cells(*t)) CHECK(channel(c, 16) == channel(c, 8) && channel(c, 8) == channel(c, 0));
    CHECK(&colours(ThemeName::DarkGray) == &kDarkGray);
    CHECK(&colours(ThemeName::LightGray) == &kLightGray);
    // Dark Gray keeps today's brightness: each of the old SpektraLab dark values (2026-11-15, in Colours order) as the
    // grey of its Rec.709 luma, rounded to the nearest level; but the panel (P9-R25 above), text, secondary text and
    // dim (P8-R36 below).
    const std::array<uint32_t, 16> old = {0x1A1D22, 0x14161A, 0x0E1013, 0x30343B, 0x22262C, 0x3A3F47,
                                          0x3A3F47, 0xF9F7F3, 0xDAD8D4, 0x898989, 0x6D6D6B, 0xFFFFFF,
                                          0x0F0E0E, 0xFAF8F4, 0x3E434B, 0x000000};
    for (size_t i = 0; i < old.size(); ++i) {
        if (i == 1 || (i >= 7 && i <= 9)) continue;
        const double luma = 0.2126 * channel(old[i], 16) + 0.7152 * channel(old[i], 8) + 0.0722 * channel(old[i], 0);
        CHECK_EQ(int(std::lround(luma)), channel(cells(kDarkGray)[i], 0));
    }
    // Contrast on the panel: text at least 4.5, secondary text at least 3, the chip and mode-switch words (secondary
    // text on card) at least 4.5 (Task 10 fix round 1, must-fix 1); small text in dim at least 4.5 in Light Gray
    // (must-fix 2; Dark Gray below). Spec 12.6's figures within 0.01.
    for (const Colours* t : {&kDarkGray, &kLightGray}) {
        CHECK(contrast(t->text, t->panel) >= 4.5);
        CHECK(contrast(t->secondary_text, t->panel) >= 3.0);
        CHECK(contrast(t->secondary_text, t->card) >= 4.5);
    }
    CHECK(contrast(kLightGray.dim, kLightGray.panel) >= 4.5);
    // P8-R36 (owner feedback 14, 2026-11-17: "프로그램의 모든 글자가 너무 밝아"): Dark Gray's three text greys
    // lower, their L* in that order each at least 10 apart. P9-R25: on the new #282828 panel text 8.5-8.7, secondary
    // text 5.7-5.9 and dim 3.6-3.8, under 4.5 knowingly (the owner's panel; the Figma spec's question 10). Light Gray's
    // are as they were (the cells above and its figures below).
    const double dark_text = contrast(kDarkGray.text, kDarkGray.panel),
                 dark_secondary = contrast(kDarkGray.secondary_text, kDarkGray.panel),
                 dark_dim = contrast(kDarkGray.dim, kDarkGray.panel);
    CHECK(dark_text >= 8.5 && dark_text <= 8.7);
    CHECK(dark_secondary >= 5.7 && dark_secondary <= 5.9);
    CHECK(dark_dim >= 3.6 && dark_dim <= 3.8);
    CHECK(lightness(kDarkGray.text) - lightness(kDarkGray.secondary_text) >= 10);
    CHECK(lightness(kDarkGray.secondary_text) - lightness(kDarkGray.dim) >= 10);
    CHECK_NEAR(dark_text, 8.63, 0.01);
    CHECK_NEAR(dark_secondary, 5.84, 0.01);
    CHECK_NEAR(dark_dim, 3.73, 0.01);
    // The Figma's own colours' contrast, recorded only (the owner's choice; spec 4): the title and a name on the panel,
    // a choice box's word on its box, a value on its box.
    const Colours& d = kDarkGray;
    std::cout << "app_theme: figma contrast title=" << contrast(d.title, d.panel)
              << " name=" << contrast(d.name, d.panel) << " choice=" << contrast(d.value, d.control)
              << " value=" << contrast(d.value, d.value_box) << "\n";
    // P9-R24 (owner 2026-11-18): P8-R36's size undone, a design number N is N logical px again (1.5 N physical px at
    // 150 %); the tracking and the greys above stay.
    CHECK_EQ(kTypeScale, 1.0);
    CHECK_EQ(kDesignTracking, 97);           // every drawn text tracked -3 % (the Figma's; P9-R25)
    // Fix round 1 (review M1): the scroll knob and the slider rest mark keep secondary text's grey from before P8-R36.
    CHECK_EQ(mark_grey(ThemeName::DarkGray), 0xD8D8D8u);
    CHECK_EQ(mark_grey(ThemeName::LightGray), 0x383838u);
    // P9-R24: a font is drawn at its design number in whole logical px (P8-R36 fix round 1, review I1, had it at
    // / 1.5 rounded): type_px is the design number for every one used, and as drawn titles stand above the History
    // rows, the app font and the info line (equal), those above the names and values (equal), those above the small
    // lines: 14 > 13 > 12 > 11 (10 > 9 > 8 > 7 at the 2/3 scale).
    const auto drawn = [](int design) { return type_px(design); };
    for (const int d : {kAppFont, kExportFont, kModeFont, kInfoFont, kTitleFont, kLabelFont, kSubFont, kValueFont,
                        kRowFont, kSegFont, kSegSmallFont, kScopeFoot, kOverlayNameFont, kOverlayFont, kMenuFont,
                        kPanelTitleFont, kPanelFont, kSmallFont})
        CHECK_EQ(drawn(d), d);
    CHECK(drawn(kTitleFont) > drawn(kRowFont) && drawn(kRowFont) == drawn(kAppFont) &&
          drawn(kAppFont) == drawn(kInfoFont) && drawn(kInfoFont) > drawn(kLabelFont) &&
          drawn(kLabelFont) == drawn(kValueFont) && drawn(kValueFont) > drawn(kSubFont));
    CHECK(drawn(kTitleFont) == 14 && drawn(kRowFont) == 13 && drawn(kLabelFont) == 12 && drawn(kSubFont) == 11);
    CHECK_NEAR(contrast(kLightGray.text, kLightGray.panel), 9.36, 0.01);
    CHECK_NEAR(contrast(kLightGray.secondary_text, kLightGray.panel), 6.58, 0.01);
    CHECK_NEAR(contrast(kLightGray.dim, kLightGray.panel), 4.60, 0.01);
    CHECK_NEAR(contrast(kLightGray.secondary_text, kLightGray.card), 5.35, 0.01);
    CHECK_NEAR(contrast(kLightGray.card, kLightGray.panel), 1.23, 0.01);
    // The colours that carry meaning, the same in every theme (owner 2026-11-16): accent and danger here, the WB bands,
    // scope colours and cursor below, and the scopes' Luma fill, Luma trace and the waveform's ground.
    CHECK_EQ(kAccent, 0xE1A95Fu);
    CHECK_EQ(kDanger, 0xE8796Bu);
    CHECK(contrast(kDangerLight, kLightGray.background) >= 4.5 && contrast(kDangerLight, kLightGray.panel) >= 4.5);   // plan 27 task 3: danger text on Light Gray
    CHECK(contrast(kDanger, kDarkGray.background) >= 4.5 && contrast(kDanger, kDarkGray.panel) >= 4.5);
    CHECK_EQ(danger_text(true), kDangerLight);
    CHECK_EQ(danger_text(false), kDanger);
    CHECK_EQ(kScopeLuma, 0x898989u);
    CHECK_EQ(kWaveLuma, 0xF9F7F3u);
    CHECK_EQ(kWaveGround, 0x262626u);
    CHECK_EQ(kDisabledOpacity, 0.38);
    // P8-R19 (owner feedback 6): the canvas surround's five presets in the menu's order, every one grey; Dark Gray and
    // Light Gray are the themes' panels, Medium Gray is L* 50; each theme starts with its own name's.
    const std::array<Surround, 5> presets = {Surround::Black, Surround::White, Surround::DarkGray,
                                             Surround::MediumGray, Surround::LightGray};
    const std::array<uint32_t, 5> surrounds = {0x000000, 0xFFFFFF, 0x161616, 0x777777, 0xC2C2C2};
    for (size_t i = 0; i < presets.size(); ++i) {
        CHECK_EQ(int(presets[i]), int(i));
        const uint32_t c = surround_colour(presets[i]);
        CHECK_EQ(c, surrounds[i]);
        CHECK(channel(c, 16) == channel(c, 8) && channel(c, 8) == channel(c, 0));
    }
    CHECK_EQ(surround_colour(Surround::DarkGray), kSurroundDarkGray);
    CHECK_EQ(surround_colour(Surround::LightGray), kLightGray.panel);
    CHECK_NEAR(lightness(surround_colour(Surround::MediumGray)), 50.0, 0.1);
    for (const Surround g : presets) {   // what the grid and Compare draw on it reads: at least 3.6:1
        const auto lum = [](uint32_t c) { return std::pow((lightness(c) + 16) / 116, 3.0); };
        const Colours on = ground_colours(g);
        for (const uint32_t ink : {on.secondary_text, on.selection_frame, on.title}) {
            const double a = lum(ink), b = lum(surround_colour(g));
            CHECK((std::max(a, b) + 0.05) / (std::min(a, b) + 0.05) >= 3.6);
        }
    }
    CHECK_EQ(ground_colours(default_surround(ThemeName::DarkGray)).selection_frame, kDarkGray.selection_frame);   // the default look keeps its theme's
    CHECK_EQ(ground_colours(default_surround(ThemeName::LightGray)).selection_frame, kLightGray.selection_frame);
    CHECK(default_surround(ThemeName::DarkGray) == Surround::DarkGray);
    CHECK(default_surround(ThemeName::LightGray) == Surround::LightGray);

    // The conversions (12.6): half to even, type never below 11.
    CHECK_EQ(round_even(38.5), 38);
    CHECK_EQ(round_even(39.5), 40);
    CHECK_EQ(mac(44), 49);
    CHECK_EQ(mac(28), 31);
    CHECK_EQ(mac(216), 240);
    CHECK_EQ(mac(1200), 1333);
    CHECK_EQ(bare(10), 9);
    CHECK_EQ(bare(8), 7);
    CHECK_EQ(bare(16), 14);
    CHECK_EQ(scene(40), 38);
    CHECK_EQ(scene(92), 89);
    CHECK_EQ(scene(19), 18);
    CHECK_EQ(type(scene(10.5)), 11);
    CHECK_EQ(type(13), 13);

    // The sizes (12.1, region cards, top bar, info line).
    CHECK_EQ(kLeftPanelWidth, 246);
    CHECK_EQ(kRightPanelWidth, 318);   // P9-R25: the Figma's 474 px = 316 inside, and the card's border
    CHECK_EQ(kMinWidth, 1100);
    CHECK_EQ(kMinHeight, 718);
    CHECK_EQ(kAppFont, 13);
    CHECK_EQ(kCardRadius, 9);
    CHECK_EQ(kCardGap, 7);
    CHECK_EQ(kShadowBlur, 9);
    CHECK_EQ(kShadowY, 3);
    CHECK_EQ(kShadowAlpha, 0.28);
    CHECK_EQ(kShadowEdgeAlpha, 0.14);
    CHECK_EQ(kCardInset, 1);
    CHECK_EQ(kCardClear, 9);
    CHECK_EQ(kTopBarHeight, 49);
    // The top bar (P8-R5, 12.6): pads, spacing, round buttons and their glyph, the Export pill, Library | Develop, and
    // the window width from which the switch is centred.
    CHECK_EQ(kTopBarPad, 10);
    CHECK_EQ(kTopBarSpacing, 11);
    CHECK_EQ(kRoundButton, 31);
    CHECK_EQ(kRoundGlyph, 13);
    CHECK_EQ(kExportWidth, 93);
    CHECK_EQ(kExportFont, 14);
    CHECK_EQ(kCentreFrom, 1333);
    CHECK_EQ(kBarRoundGap, 7);
    CHECK_EQ(kBarExportGap, 9);
    CHECK_EQ(kBarToggleGap, 16);
    CHECK_EQ(kPressedOpacity, 0.72);
    CHECK_EQ(kBarDisabledOpacity, 0.5);
    CHECK_EQ(kInfoHeight, 31);
    CHECK_EQ(kInfoFont, 13);
    CHECK_EQ(kInfoPad, 11);
    CHECK_EQ(kInfoGap, 16);
    // P8-R36 fix round 1 (review M2): the dot, its gap and the separators in proportion to the text as drawn; P9-R24:
    // 13 px again, so 7 6 14 22 as before Task 15b (5 4 10 15 at the 2/3 scale).
    CHECK_EQ(kInfoDot, 7);
    CHECK_EQ(kInfoDotGap, 6);
    CHECK_EQ(kInfoSep, 14);
    CHECK_EQ(kInfoDevelopSep, 22);
    CHECK_EQ(kInfoSep, int(std::lround(1.1 * kInfoFont)));
    CHECK_EQ(kInfoDevelopSep, int(std::lround(1.7 * kInfoFont)));
    CHECK_EQ(kCanvasInset, 13);
    CHECK_EQ(kNavigatorAspect, 1.5);
    CHECK_EQ(kNavViewLight, 0xFFFFFFu);   // its view rectangle at 100 %, the same in both themes (final fix wave F3)
    CHECK_EQ(kNavViewDark, 0x000000u);
    CHECK_EQ(kCursorSize, 32);   // the magnifier cursor (P8-R9)
    CHECK_EQ(kCursorInk, 0x000000u);
    CHECK_EQ(kCursorHalo, 0xFFFFFFu);
    // Its shape (Task 7 fix round 1): the hot spot on a whole logical px, the ink about 20 logical px across.
    CHECK_EQ(kCursorHot * kCursorSize, 8.0);
    CHECK_EQ(kCursorLens, 0.16);
    CHECK_EQ(kCursorArm, 0.085);
    CHECK_EQ(kCursorStroke, 0.05);
    CHECK_EQ(kCursorGrip, 0.085);
    CHECK_EQ(kCursorHandle, 0.58);
    CHECK_EQ(kCursorRim, 0.03);
    // P8-R26 (owner feedback 13-2): the side panels' type levels, title > name > small line, the small line at the
    // least type; the History rows 13. P9-R24: the title 14 again (P8-R36 fix round 1 had 15: at / 1.5, 14 drew as
    // 13 did).
    CHECK_EQ(kTitleFont, 14);
    CHECK_EQ(kLabelFont, 12);
    CHECK_EQ(kSubFont, 11);
    CHECK_EQ(kRowFont, 13);
    CHECK(kTitleFont > kLabelFont && kLabelFont > kSubFont);
    CHECK_EQ(type(kSubFont), 11);
    // The left panel's section header (P8-R6, 12.6, scene points; the right one's: P9-R25 below).
    CHECK_EQ(kHeaderHeight, 31);
    CHECK_EQ(kHeaderChevron, 10);
    CHECK_EQ(kHeaderPad, 15);
    CHECK_EQ(kHeaderChevronFrame, 12);
    CHECK_EQ(kHeaderSpacing, 6);
    CHECK_EQ(kHeaderPad + kHeaderChevronFrame + kHeaderSpacing, scene(16 + 12 + 6));   // FoldHeader.titleInset
    CHECK_EQ(kHeaderHoverAlpha, 0.5);
    CHECK_EQ(kRestAlpha, 0.55);
    CHECK_EQ(kThumbHeld, 1.12);
    CHECK_EQ(kScrollBar, 8);
    CHECK_EQ(kScrollKnob, 6);
    CHECK_EQ(kScrollKnobAlpha, 0.30);
    CHECK_EQ(kStripScrollBar, 12);   // spec 6.70 1
    CHECK_EQ(kStripScrollKnob, 10);
    CHECK_EQ(kStripScrollKnobAlpha, 0.60);
    CHECK_EQ(kStripScrollHotAlpha, 0.80);
    CHECK_EQ(kStripScrollGrooveAlpha, 0.12);
    CHECK_EQ(kValueFont, 12);
    // The list rows (12.6, P8-R7 History; Task 6 fix round 1): row, the text 9 inside the pill (its size: P8-R26
    // above), the current row's pill corners, the pill on the side cards' 15 column.
    CHECK_EQ(kRowHeight, 27);
    CHECK_EQ(kRowIndent, 24);
    CHECK_EQ(kRowIndent - kRowPillInset, mac(8));
    CHECK_EQ(kRowPillRadius, 6);
    CHECK_EQ(kRowPillInset, 15);
    CHECK_EQ(kRowPillInset, kHeaderPad);
    CHECK(kRowPillInset - kScrollBar >= 7);   // the pill keeps off the overlay knob's lane
    CHECK(kScrollBar < kHeaderPad);
    // P9-R25 (owner 2026-11-18, the Figma app design; spec 6): a Figma number N is N physical px at 150 %, N / 1.5
    // logical px. Fonts and widget sizes and places in the nearest whole logical px; drawn shapes at N / 1.5 exactly,
    // so at 150 % the Figma's own px. The slider row in the right card (318, its border; the scroll bar lies over the
    // right pad and takes no width): the track from 102, 133.67 long at the narrowest card.
    CHECK_EQ(fig(15), 10.0);
    CHECK(kRightPanelWidth - 2 * kCardInset == 316 && kPanelPad + kNameColumn + kNameGap == 102);
    CHECK(std::abs(316 - 102 - kBoxGap - kValueWidth - kBoxRight - 133.6667) < 0.001);
    CHECK(kSectionHead + kBodyTop + kRowPitch / 2 == 47 && kMenuBarHeight == 28 && kModeWidth == 166 &&
          kModeTrack == 28);
    CHECK(kMenuFont == 13 && kPanelTitleFont == 9 && kModeFont == 9 && kPanelFont == 8 && kSmallFont == 7);
    for (const auto [v, px] : {std::pair{kTrackBar, 5.0}, {kDot, 11.0}, {kValueWidth, 65.0}, {kValueHeight, 22.0},
                               {kSwitchWidth, 25.41}, {kSwitchHeight, 12.0}, {kComboHeight, 20.48},
                               {kModePillWidth, 113.75}})
        CHECK(std::abs(v * 1.5 - px) < 1e-9);
    // Every other token of spec 6 (the whole numbers: the Figma's px / 1.5 rounded; the drawn ones: exactly).
    CHECK(kPanelPad == 16 && kNameColumn == 75 && kNameGap == 11 && kBoxGap == 7 && kBoxRight == 30 &&
          kBoxTextPad == 8);
    CHECK(kSectionHead == 30 && kBodyTop == 7 && kRowPitch == 20 && kChipRow == 27 && kBodyBottom == 25);
    CHECK(kMenuBarHeight == 28 && kMenuLead == 38 && kMenuNameGap == 36 && kMenuGap == 16 && kMenuItemPad == 4);
    CHECK(kChipHeight == 16 && kChipPad == 6 && kChipGap == 11);
    for (const auto [v, px] : {std::pair{kTrackRadius, 2.1}, {kDotHole, 5.0}, {kValueRadius, 2.0}, {kSwitchKnob, 10.0},
                               {kSwitchKnobEnd, 1.25}, {kSwitchLabelGap, 4.9}, {kComboTextPad, 6.0},
                               {kComboArrowW, 7.77}, {kComboArrowH, 4.69}, {kComboArrowEnd, 4.54}, {kChipRadius, 5.0},
                               {kFoldWidth, 10.29}, {kFoldHalfW, 4.4}, {kFoldHalfH, 2.2}, {kFoldStroke, 1.5},
                               {kFoldTitleGap, 7.33}, {kModePill, 37.42}, {kModePillEnd, 3.03}})
        CHECK(std::abs(v * 1.5 - px) < 1e-9);
    CHECK(kPanelTitleFont == kModeFont && kPanelTitleFont > kPanelFont && kPanelFont > kSmallFont &&
          kMenuFont == kAppFont);
    // The section's first row's middle 47 below its head's top, the WB chips' row 27; a section of three slider rows
    // 122 high, the white balance's 129 (spec 6).
    CHECK_EQ(kSectionHead + kBodyTop + 3 * kRowPitch + kBodyBottom, 122);
    CHECK_EQ(kSectionHead + kBodyTop + 2 * kRowPitch + kChipRow + kBodyBottom, 129);
    // 12.1: at the minimum window both panels leave the canvas 508 px (P9-R25; 466 at the 360 card).
    CHECK_EQ(kMinWidth - 4 * kCardGap - kLeftPanelWidth - kRightPanelWidth, 508);
    // P9-R14 (12.1, 12.6 그리드 칸): the film strip card and its cells, the grid's cell. The strip's cell is its card
    // less the head line and the border at its top and bottom; with it, the minimum window's canvas is 404 high.
    CHECK(kStripHeight == 160 + kCellFooter && kStripHeight == 178 && kCellGap == 2 && kCellPad == 7 && kCellRadius == 4 && kCellFrame == 2 &&
          kGridCell == 112);
    CHECK_EQ(kStripHeight - kInfoHeight - 2 * kCardInset, 145);   // 127 + the footer
    CHECK_EQ(kMinHeight - kMenuBarHeight - kTopBarHeight - kInfoHeight - kStripHeight - 4 * kCardGap, 404);
    // The scopes card (P8-R15, 12.6 "Histogram 카드", "구역 안 나눔 버튼"; scene points): the card, its head, plot and
    // footer, the chevron, the footer's type, the plot's clear top, the clipping triangle; the R, G, B lines' colours
    // (CurvePanel.swift:44-51) and alphas; the segmented control, full and small. Then the spec's other scope sizes:
    // the R, G, B lines' width, the waveform's scale column gap, the camera row's least gap, the triangles' inset.
    CHECK_EQ(kScopeRadius, 12);
    CHECK_EQ(kScopeMargin, 12);
    CHECK_EQ(kScopePad, 13);
    CHECK_EQ(kScopeMarginY, 6);
    CHECK_EQ(kScopeHead, 31);
    CHECK_EQ(kScopePlot, 81);
    CHECK_EQ(kScopeFooter, 21);
    CHECK_EQ(kScopeChevron, 13);
    CHECK_EQ(kScopeChevronGap, 7);
    CHECK_EQ(kScopeFoot, 11);
    CHECK_EQ(kScopeTop, 2);
    CHECK_EQ(kClipTriangle, 8);
    CHECK_EQ(kSegHeight, 27);
    CHECK_EQ(kSegFont, 12);
    CHECK_EQ(kSegInset, 2);
    CHECK_EQ(kSegPad, 10);
    CHECK_EQ(kSegSmallHeight, 21);
    CHECK_EQ(kSegSmallFont, 11);
    CHECK_EQ(kScopeRed, 0xD9584Bu);
    CHECK_EQ(kScopeGreen, 0x5DBB6Au);
    CHECK_EQ(kScopeBlue, 0x4A73D8u);
    CHECK_EQ(kScopeLineAlpha, 0.9);
    CHECK_EQ(kScopeLumaAlpha, 0.55);
    CHECK_EQ(kScopeLine, 1);
    CHECK_EQ(kScopeLabelGap, 4);
    CHECK_EQ(kScopeFootGap, 8);
    CHECK_EQ(kClipInset, 2);
    // 145 high open, 43 folded.
    CHECK_EQ(2 * kScopeMarginY + kScopeHead + kScopePlot + kScopeFooter, 145);
    CHECK_EQ(2 * kScopeMarginY + kScopeHead, 43);
    // Task 8 fix round 1 (design review): the waveform's footer as high as the head, its plot what is left (the card
    // stays 145); SpektraLab's chevronDown in its 22 box; Parade's three boxes 4 apart; the faint scale lines.
    CHECK_EQ(kScopeWaveFooter, 31);
    CHECK_EQ(kScopeWavePlot, 71);
    CHECK_EQ(kScopeChevronBox, 22.0);
    CHECK_EQ(kScopeChevronHalfW, 4.0);
    CHECK_EQ(kScopeChevronHalfH, 2.0);
    CHECK_EQ(kScopeChevronStroke, 1.5);
    CHECK_EQ(kParadeGap, 4);
    CHECK_EQ(kScopeScaleAlpha, 0.15);
    // P8-R30 (owner feedback 13-8): dragged, the right card 318 .. 720 wide (P9-R25: 318 the narrowest; 720 as before)
    // and the scopes card's plot 81 .. 324 high (four times its own).
    CHECK_EQ(kRightPanelMax, 720);
    CHECK_EQ(kScopePlotMax, 324);
    CHECK_EQ(kScopePlotMax, 4 * kScopePlot);
    // Fix round 1 (M4): the width within a room (a window's or a work area's width): [318, 720] and room - 782 at
    // most, never under 318.
    CHECK_EQ(right_width_in(480, 1600), 480);
    CHECK_EQ(right_width_in(720, 1600), 720);
    CHECK_EQ(right_width_in(1000, 1600), 720);
    CHECK_EQ(right_width_in(300, 1600), 318);
    CHECK_EQ(right_width_in(720, 1502), 720);
    CHECK_EQ(right_width_in(720, 1501), 719);
    CHECK_EQ(right_width_in(720, 1280), 498);   // a 1,280 work area: the window's minimum 1,280, not 1,502
    CHECK_EQ(right_width_in(480, 1100), 318);
    CHECK_EQ(right_width_in(480, 900), 318);    // a room narrower than 12.1's minimum window: 318, never less
    static_assert(right_width_in(720, 1706) == 720);   // constexpr
    // P8-R29 (spec 12.6; owner 2026-11-17, Figma "Info Overlay"): the I info overlay, the same in both themes (it lies
    // on the photo): its text block 24 from the canvas's top-left, Martian Mono 32 for the name and 16 for the rest,
    // the lines' tops 0 / 58 / 88; white over a black shadow (offset 1, sigma 1.2, gain 2, 0.85). The block holds the
    // lines: each line's top is below the line before it plus its 1.2 em (Martian Mono's ascent + descent).
    CHECK_EQ(kOverlayMargin, 24);
    CHECK_EQ(kOverlayNameFont, 32);
    CHECK_EQ(kOverlayFont, 16);
    CHECK(kOverlayLineTop[0] == 0 && kOverlayLineTop[1] == 58 && kOverlayLineTop[2] == 88);
    CHECK(kOverlayLineTop[1] >= kOverlayLineTop[0] + 1.2 * kOverlayNameFont &&
          kOverlayLineTop[2] >= kOverlayLineTop[1] + 1.2 * kOverlayFont);
    CHECK_EQ(kOverlayText, 0xFFFFFFu);
    CHECK_EQ(kOverlayShadowOffset, 1);
    CHECK_EQ(kOverlayShadowBlur, 1.2);
    CHECK_EQ(kOverlayShadowGain, 2.0);
    CHECK_EQ(kOverlayShadowAlpha, 0.85);

    std::cout << "app_theme: " << (check_result() == 0 ? "ok" : "WRONG") << "\n";
    return check_result();
}
