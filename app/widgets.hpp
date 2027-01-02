// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#pragma once
// Widgets drawn with QPainter (P8-R3). The window frame (P8-R4): a Backdrop under region Cards. The top bar (P8-R5):
// RoundButton, PillButton and ModeSwitch on a TopBar card. The panels (P8-R6): SectionHeader, Chip, Rule and their
// overlay scroll bar; the left one's History (P8-R7): HistoryList; the right one's ScopeCard with its Segmented
// switches (P8-R15). Under the canvas (P8-R8): InfoLine. P9-R25 (the owner's Figma app design): the right panel's
// Switch and ChoiceBox, its SectionHeaders' Figma look, the Chips and Library | Develop as drawn there.
#include <QCheckBox>
#include <QComboBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPainterPath>
#include <QPointF>
#include <QScrollArea>
#include <QToolButton>
#include <QWidget>

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/info.hpp"
#include "app/scopes.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"

class QAbstractScrollArea;
class QAction;
class QMimeData;
class QScrollBar;

namespace otaru::app {

// A region card: panel fill, kCardRadius corners, a wall border of one device px (style::paint_card). Widgets in it sit
// kCardInset inside its edges; the canvas alone fills the middle card to its edges and draws its top corners itself.
class Card : public QWidget {
public:
    explicit Card(QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;
};

// The window under the cards: the theme's background under the visible child Cards' shadow (its shadow colour, blur
// kShadowBlur, kShadowY down), approximated by kShadowBlur rings: rounded rects of all the cards' union widened by
// 1 … kShadowBlur px. A point inside n of them is the background under the shadow at
// 1 - (1 - kShadowEdgeAlpha)^(n / kShadowBlur), so kShadowEdgeAlpha just outside a card, fading out kShadowBlur px
// away; where two shadows meet the ground is no darker than under one. Each band is painted opaque, so the pixels are
// that colour (no stacked 8-bit blends).
class Backdrop : public QWidget {
public:
    explicit Backdrop(QWidget* parent);
    QColor ground(QPointF p) const;   // the colour paintEvent gives the ground at p (this widget's coordinates)

protected:
    void paintEvent(QPaintEvent* e) override;
};

// 12.6 round button showing the action a (setDefaultAction: its enabled and checked state, its text as the tooltip): a
// kRoundButton disc in card, the glyph (kRoundGlyph square, text) in its middle, checked_or_plain while a is checked or
// not checkable, else unchecked. The whole button at kBarDisabledOpacity while a is off, kPressedOpacity while
// pressed. It takes no focus (SpektraLab's bar takes none; the keys are the actions' shortcuts).
class RoundButton : public QToolButton {
public:
    RoundButton(QAction* a, style::Glyph checked_or_plain, style::Glyph unchecked, QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    style::Glyph checked_or_plain_, unchecked_;
};

// Export (12.6): a kExportWidth x kRoundButton capsule in accent, its text in onSelection, kExportFont DemiBold with
// its cap height centred, drawn by the font engine as all text is (P8-R16). The text is a's icon
// text, which retranslate sets to ExportTitle. Dimmed and focusless as RoundButton.
class PillButton : public QToolButton {
public:
    PillButton(QAction* a, QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;
};

// Task 4 (P-N9): the right card's Reset: as wide as its place, kRoundButton high, a capsule in card with a's icon text in text
// (kExportFont), as RoundButton in colour and in dimming; focusless.
class WideButton : public QToolButton {
public:
    WideButton(QAction* a, QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;
};

// 12.6 Library | Develop (MacModeSwitch.swift), as the owner's Figma draws it (P9-R25, spec 8): a kModeWidth x
// kModeTrack capsule track in mode_track, two cells its halves; the checked action's side wears a kModePillWidth x
// kModePill mode_pill capsule kModePillEnd inside the track's end, centred down it, its word centred on it in mode_on;
// the other word centred on the rest of the track (from kModePillEnd at its end to the pill) in mode_off; text_font(),
// cap height centred, drawn as PillButton's. Redrawn when either action changes; a left press on a cell triggers its
// action. P9-R15: library is MainWindow's Act::Library (checked in Grid and Loupe; its press the last Library view).
class ModeSwitch : public QWidget {
public:
    ModeSwitch(QAction* library, QAction* develop, QWidget* parent);
    QRectF cell(int i) const;    // 0 Library, 1 Develop
    QString text(int i) const;   // the action's icon text: ModeLibrary, ActDevelop in the current language
    QFont text_font() const;     // style::design_font(kModeFont, QFont::Normal)

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    std::array<QAction*, 2> actions_;
};

// Spec item 144 (owner 2026-12-30, as Capture One's): the picture's R, G and B, 0 to 255, under the cursor's tip. Three columns of
// fixed width, so no figure moves another; the letters in the scopes' colours. Nothing is drawn without a value.
class RgbReadout : public QWidget {
public:
    explicit RgbReadout(QWidget* parent);
    void set_value(const std::optional<std::array<int, 3>>& v);
    const std::optional<std::array<int, 3>>& value() const { return value_; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    std::optional<std::array<int, 3>> value_;
};

// P8-R5, WindowToolbar.swift: the top bar's card, kTopBarHeight high. Its parts are placed by hand, each centred
// vertically: the left ones from kTopBarPad, kTopBarSpacing apart; the right ones ending kTopBarPad before the end,
// right_gaps[i] between right[i] and right[i + 1]; centre in the bar's middle (owner 2026-12-30: the RGB readout; the
// switch stands after the F7 button).
class TopBar : public Card {
public:
    explicit TopBar(QWidget* parent);
    void set_parts(std::vector<QWidget*> left, QWidget* centre, std::vector<QWidget*> right,
                   std::vector<int> right_gaps);

protected:
    void resizeEvent(QResizeEvent*) override;

private:
    void lay_out();

    std::vector<QWidget*> left_, right_;
    std::vector<int> right_gaps_;
    QWidget* centre_ = nullptr;
};

// 12.6 section header (Rows.swift FoldHeader, FoldTitle), the left panel's: kHeaderHeight high across its column;
// from kHeaderPad a kHeaderChevron chevron in dim, turned down while open, centred in a kHeaderChevronFrame frame;
// kHeaderSpacing after it the title, kTitleFont Regular (P8-R26, P8-R36): open in text, folded in secondaryText,
// elided right to title_room(). figma (P9-R25, spec 9.3; the right panel's): kSectionHead high; style::draw_fold in
// fold centred kPanelPad + kFoldWidth / 2 from the left; kFoldTitleGap after its box the title in title_font() (open:
// title, folded: secondaryText).
// Under the mouse the card colour at kHeaderHoverAlpha behind it all. A
// click is QToolButton::clicked (the owner folds the section); it takes no focus. text() is the title with "&" doubled
// (QAbstractButton would make "& p" a mnemonic); the drawing shows the title itself.
class Switch;
class SectionHeader : public QToolButton {
public:
    SectionHeader(Str title, QWidget* parent, bool figma = false);   // open
    // P9-R25 (spec 11), figma only: s becomes a child, its right end at the inner right end (width() - kBoxRight -
    // kBoxTextPad), as high as the header (fix round 1: its press area; the capsule in its middle); the title ends
    // before it; a press on it is its own (it folds nothing).
    // P11-R6: any small widget will do (the curve sections' reset button sits there too).
    void set_switch(QWidget* s);
    // plan 14c task 4 (P14c-R8), figma only: the section's ↺ (as set_switch's, a child as high as the header): at the inner right end, or
    // just left of the switch when the header has one (Print, Grain, Mist, Halation); the title ends before it.
    void set_reset(QWidget* r);
    QFont title_font() const;   // figma: design_font(kPanelTitleFont, Normal); else font(kTitleFont)
    void set_open(bool open);
    void folds(QWidget* body);   // a click hides or shows body (the section) and turns the chevron
    bool open() const { return open_; }
    Str title() const { return title_; }
    void retranslate();   // text() and the drawing in the current language
    // plan 24 task 9: a title that is not a fixed string (a mask's name); empty: the Str's again. retranslate() keeps it.
    void set_title_text(const QString& text);
    // The title's elide budget: the width less the title's x and the room kept after it, kHeaderPad unless set (the
    // Navigator's: 0, the Fit · 100% · 300% buttons after it in its row carry their own padding; P8-R28, F55).
    double title_room() const;
    void set_trailing(int px) { trailing_ = px; }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent* e) override;   // the switch follows the right end

private:
    void place_switch();

    Str title_;
    QString text_;   // set_title_text's
    bool figma_;
    bool open_ = true;
    int trailing_;
    QWidget* switch_ = nullptr;
    QWidget* reset_ = nullptr;
};

// The ↺ at a section header's right end (set_reset): a three-quarter circle opening at the upper left, an arrowhead
// at its start, kResetWidth by kSectionHead; no focus; a click is clicked(). The curve editor and the Basic section use it.
class ResetButton : public QToolButton {
public:
    explicit ResetButton(QWidget* parent);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
};

// plan 14c task 2: the + at the Presets header's right end (set_switch): two strokes kResetGlyph long, kResetWidth by kSectionHead; no focus;
// a click is clicked().
class AddButton : public QToolButton {
public:
    explicit AddButton(QWidget* parent);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
};

// Spec item 154: the small down arrow beside the Navigator header's zoom buttons, in the +'s colours; a press opens its menu.
class ArrowButton : public AddButton {
public:
    using AddButton::AddButton;
    static constexpr int kInk = 8;   // the arrow's width
    QSize sizeHint() const override { return {kInk + 6, AddButton::sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent*) override;
};

// plan 14c task 2: the left panel's Presets rows (HistoryList's row look): a kRowHeight row per preset in list order, the name in kRowFont
// Regular from kRowIndent, elided kRowIndent before the right end, in secondary_text (the one under the mouse in text); no current row. An empty
// list is one dim row, "No presets". A row's stars stand at its right end and left of them a small sheet when it has a memo, which is its tool tip; the
// name gives way. With on_move set (the Presets, not the Collections) a row can be dragged to another place: a line shows where, and on_apply comes at
// the let-go of a press that did not drag (owner 2026-12-25). A left press on a row is on_apply(id); a right press is on_context(id, global position). As tall as its rows.
class PresetList : public QWidget {
public:
    struct Row {
        std::string id;
        std::wstring name;
        bool smart = false;   // plan 26 (P26-R10): a smart collection: a funnel kRowFunnel wide before the name, the name kRowFunnelGap after it
        int rating = 0;       // a preset's stars, 0 none
        std::wstring note;    // its memo, "" none
    };
    explicit PresetList(QWidget* parent);
    void set_rows(std::vector<Row> rows);
    // plan 14c task 3 (the Collections rows are this widget too, as CollectionList): the row with this id is drawn in text, like one under the mouse
    // (the source shown); "" none
    void set_current(std::string id);
    size_t rows() const { return rows_.size(); }
    const Row& row_at(size_t i) const { return rows_.at(i); }
    QRectF row(size_t i) const;
    std::function<void(const std::string& id)> on_apply;
    std::function<void(const std::string& id, const QPoint& global)> on_context;
    std::function<void(const std::string& id, size_t to)> on_move;   // dragged: its new place in the list, never the old one
    std::function<void(const std::string& id)> on_hover;   // plan 34 task 2: the mouse came to another row, or left them all ("")
    // plan 15b task 4 (P15b-R3): drops on a row. accepts_drop(row id, data) says whether that row wants the dragged data (null: no drops, the Presets
    // list); over a wanting row the drag highlights it; on_drop(row id, data) on the drop.
    std::function<bool(const std::string& id, const QMimeData*)> accepts_drop;
    std::function<void(const std::string& id, const QMimeData*)> on_drop;

protected:
    bool event(QEvent* e) override;   // the memo's tool tip
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void moveEvent(QMoveEvent*) override;   // scrolled under a still mouse: another row is under it now
    void leaveEvent(QEvent*) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent*) override;
    void dropEvent(QDropEvent* e) override;

private:
    int row_at_y(double y) const;   // -1: none
    void set_hover(int k);
    void drag_over(QDropEvent* e);   // the row under the drag highlighted and the drag accepted, or neither

    std::vector<Row> rows_;
    std::string current_;
    int hover_ = -1;
    int drop_ = -1;   // the row a wanted drag is over
    int pressed_ = -1;    // on_move: the row under the left press, until its let-go
    double press_y_ = 0;  // where, on the screen
    int gap_ = -1;        // the row is being dragged: it would come before this one (rows(): after the last)
};

// plan 14c task 2: the Presets rows' scroll area. Its height wish is set (set_wish): the layout gives it that and takes it down to one row (kRowHeight)
// when the card is short; QScrollArea's own hint would be the first widget size it saw.
class PresetScroll : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    void set_wish(int height);
    QSize sizeHint() const override { return {0, wish_}; }
    QSize minimumSizeHint() const override;

private:
    int wish_ = 0;
};

// 12.6 chip (Chips.swift Chip), as the owner's Figma draws it (P9-R25, spec 13): kChipHeight high, kChipRadius
// corners, as wide as its text plus kChipPad at each side; off: control with name, on (not drawn there: today's):
// selection with onSelection; text_font() either way; cap height centred, drawn by the font engine (P8-R16). The whole
// chip at kDisabledOpacity while disabled (a panel row's), kPressedOpacity while pressed. text() as QAbstractButton's
// ("&&" is drawn "&"); a click is clicked(); no focus. set_on only redraws.
class Chip : public QToolButton {
public:
    explicit Chip(QWidget* parent);
    void set_on(bool on);
    bool on() const { return on_; }
    // P13-R10: the default chip of a development-time row carries a thin mark under its text (as a slider's rest mark)
    void set_rest(bool rest);
    bool rest() const { return rest_; }
    QSize sizeHint() const override;
    QFont text_font() const;   // style::design_font(kSmallFont, QFont::Light)

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool on_ = false, rest_ = false;
};

// plan 16 task 6 (P16-R11): the White Balance row's eyedropper: a kChipHeight square in the Chip's colours (the selection's while on) with a pipette
// drawn in it. Not a Chip: the row's Chips are its three presets. set_on moves the look only (the owner's mode is MainWindow's).
class DropperButton : public QToolButton {
public:
    explicit DropperButton(QWidget* parent);
    void set_on(bool on);
    bool on() const { return on_; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool on_ = false;
};

// P9-R25 (owner 2026-11-18, the Figma app design; spec 11): a toggle drawn as the Figma's switch, a QCheckBox
// underneath (its casts, clicked(), isChecked() and the panel's control_widget as before). A kSwitchWidth x
// kSwitchHeight capsule at the widget's left, centred down it: on, kSwitchOn with a kSwitchOnKnob knob at its right
// end; off, kSwitchOff with a kSwitchOffKnob knob at its left end; the knob kSwitchKnob across, kSwitchKnobEnd inside
// the end. show_label: text() kSwitchLabelGap after the capsule in font() and the palette's Active WindowText
// (Panel::restyle sets both), "&&" drawn "&". Pressed kPressedOpacity, disabled kDisabledOpacity; with the keyboard's
// focus (as Fusion's check box: not after a click) the capsule's outer device px in selection_frame; it changes at
// once (no motion). The capsule on whole device px (style::snapped). Its button is the whole widget, the words too.
// Fixed at its size hint: the capsule's 17 x 8, with words to their end and as high as they are; a section header
// makes its switch as high as itself (set_switch).
class Switch : public QCheckBox {
public:
    Switch(bool show_label, QWidget* parent);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    bool hitButton(const QPoint& pos) const override;

private:
    bool label_;
};

// P9-R25 (spec 12): a choice drawn as the Figma's flat box, a QComboBox underneath (its casts and activated() as
// before; the list it opens stays Fusion's, in the combo's own font, the app font). ceil(kComboHeight) high; the box
// kComboHeight high, centred down it, square, in control; its current text (or the placeholder: a stock not in the
// list) kComboTextPad inside, in text_font() and value, elided right before the triangle; a filled ▼ kComboArrowW x
// kComboArrowH in value, kComboArrowEnd inside the right end, centred down it. Disabled kDisabledOpacity; pressed (its
// list open, its arrow held) kPressedOpacity; with the keyboard's focus an edge of one device px in selection_frame.
// The box on whole device px.
class ChoiceBox : public QComboBox {
public:
    explicit ChoiceBox(QWidget* parent);
    QFont text_font() const;   // style::design_font(kSmallFont, QFont::Light), or the size set_text_px gave
    void set_fill_height(bool on) { fill_ = on; update(); }   // plan 26: the box is as high as the widget (the rule window's rows), not kComboHeight centred
    void set_text_px(int px) { text_px_ = px; }   // plan 26: the rule window's boxes read at the window's own text size (kRowFont)

protected:
    void paintEvent(QPaintEvent*) override;

private:
    int text_px_ = theme::kSmallFont;
    bool fill_ = false;
};

// A text box in a card (12.6 input; the Metadata boxes' look, plan 25; plan 26 moves it here for the search box and the rule window): value_box fill
// with a one px value_edge (selection while it has the focus), the text in kRowFont inset 6 px, kRowHeight - 2 high (the owner may set another
// height), read only at kDisabledOpacity.
class FieldEdit : public QLineEdit {
public:
    explicit FieldEdit(QWidget* parent);
    void set_strong_edge(bool on) { strong_ = on; update(); }   // the edge in the faint text colour (the header's search box: clear in both themes)

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool strong_ = false;
};

// The rule between two sections (12.6 FoldRule, Rows.swift:226-229): one device px of rule across its column, at the
// top of a one-logical-px line.
class Rule : public QWidget {
public:
    explicit Rule(QWidget* parent);

protected:
    void paintEvent(QPaintEvent*) override;
};

// owner 2026-12-14: the grab zone of a Rule that can be dragged up and down (the Presets / History line): an invisible child of the rule's parent,
// not in its layout (so nothing moves), kGripReach logical px above and below the rule's 1-px line, kept over the rule as it moves or resizes.
// Hovering it (while active() says yes) shows the split cursor. A left press and drag calls set_height(height_at_press + the mouse's travel down,
// in logical px, pixel by pixel): set_height clamps by itself and the next move asks again from the press, so a limit reached leaves no dead
// stretch when the mouse comes back. A release calls on_done once, only after a move (a plain click changes nothing). Not active: it takes no press and shows no cursor.
class SplitGrip : public QWidget {
public:
    static constexpr int kGripReach = 4;
    explicit SplitGrip(QWidget* rule);
    std::function<bool()> active;                 // unset: always
    std::function<int()> height_now;              // the height being dragged, as it is at a press
    std::function<void(int)> set_height;          // the wanted height
    std::function<void()> on_done;                // a drag that moved ended

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void enterEvent(QEnterEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    bool is_active() const { return !active || active(); }
    void place();   // over the rule
    QWidget* rule_;
    bool dragging_ = false, moved_ = false;
    int press_y_ = 0, press_h_ = 0;
};

// The panels' vertical scroll bar on `area` (12.6, P8-R6 fix round 1; the History's too, P8-R7): an overlay over the
// column's right pad like SpektraLab's scroller. kScrollBar wide and laid over the content: with
// PM_ScrollView_ScrollBarOverlap non-zero QAbstractScrollArea gives the viewport the full width and raises the bar over
// it (qabstractscrollarea.cpp:330, 398-403); transient, so QCommonStyle keeps no room for arrow buttons
// (qcommonstyle.cpp:4076); drawn as the knob alone, a kScrollKnob capsule in mark_grey at kScrollKnobAlpha, always
// shown. Fusion does the rest (hit tests, the knob's length). No style sheet: QStyleSheetStyle would force the overlap
// to 0. The style is a child of `area`.
void overlay_scroll_bar(QAbstractScrollArea* area);
// The same look on a scroll bar of its own (the film strip's, P9-R14), either orientation; the style its child.
// `strip`: the film strip's and grid's bolder one (kStripScrollBar, spec 6.70 1), a groove under the knob.
void overlay_scroll_bar(QScrollBar* bar, bool strip = false);

// 12.6 list rows (P8-R7): the open photo's History, a kRowHeight row per position, the newest on top and position 0
// (HistoryStart) at the bottom; as tall as its rows, no fill of its own. Each row's text kRowFont from kRowIndent,
// Regular (P8-R36), elided kRowIndent before the right end, its cap height centred (P8-R26): the current position on a
// white pill (kRowPillInset inside each side, corners kRowPillRadius) in onSelection, drawn by the font engine as the
// other rows (P8-R16); the positions after it (undone) in dim, the rest in secondaryText. The rows' edges, the pill's
// and the baselines on whole device px (rows alternate 40 / 41 at 150 %).
// A left press on a row is on_jump(its position), then the list takes the keyboard focus (it handles no key).
class HistoryList : public QWidget {
public:
    explicit HistoryList(QWidget* parent);
    void set_rows(std::vector<std::wstring> rows, size_t current);   // rows[k]: position k
    size_t rows() const { return rows_.size(); }
    size_t current() const { return current_; }
    const std::wstring& text(size_t position) const { return rows_.at(position); }
    QPointF row_centre(size_t position) const;
    std::function<void(size_t position)> on_jump;

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    QRectF row(size_t position) const;

    std::vector<std::wstring> rows_;
    size_t current_ = 0;
};

// 12.6 구역 안 나눔 버튼 (P8-R15, Segmented.swift; drawn as ModeSwitch is): one choice among a few on a field capsule
// track kSegHeight high (small: kSegSmallHeight), equal cells as wide as the widest word plus kSegPad at each side;
// the current cell wears the white capsule kSegInset inside the track, its word in onSelection, the others in
// secondaryText, kSegFont (small: kSegSmallFont) Regular (P8-R36), cap height centred, drawn by the font engine
// (P8-R16). A left press on another cell makes it current, then on_select; no focus. It keeps its mouse
// let-goes (Task 8 fix round 1): a parent never sees one for a press it did not get.
class Segmented : public QWidget {
public:
    // fit: each cell its own word's width + 2 kSegPad instead of the widest's (plan 15 task 7: the scopes card's three words
    // fit its head beside the 10-bit | % switch only so)
    Segmented(std::vector<Str> options, bool small, QWidget* parent, bool fit = false);
    void set_current(int i);
    int current() const { return current_; }
    QRectF cell(int i) const;    // equal cells; width = cells x (widest label + 2 kSegPad); fit: see the constructor
    QString text(int i) const;   // the option's word in the current language
    std::function<void(int)> on_select;   // a left press on another cell (after set_current)
    void retranslate();                   // the words and the width in the current language

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    QFont font() const;
    int cell_width(int i) const;   // fit: the word's, else the widest's

    std::vector<Str> options_;
    bool small_, fit_;
    int current_ = 0;
};

// P8-R30: a strip that resizes by a drag: `shape` as its cursor; a left press, then each move reports the offset since
// the press (logical px, measured in global coordinates: the grip moves with what it resizes; pre-flight 3 F56) to
// on_drag, the let-go on_end; a press while a drag is open (a lost let-go) calls on_end first. No focus, no fill.
class EdgeGrip : public QWidget {
public:
    EdgeGrip(Qt::CursorShape shape, QWidget* parent);
    std::function<void(QPointF offset)> on_drag;
    std::function<void()> on_end;

protected:
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    std::optional<QPointF> from_;   // the press, global; empty while not pressed
};

// The scopes card (P8-R15, 12.6 스코프 카드; HistogramPanel.swift, HistogramPlot.swift) at the top of the right card:
// kScopeMargin from the column's sides and kScopeMarginY above and below, a plot-coloured card with kScopeRadius
// corners; kScopePad inside it the head (kScopeHead: SpektraLab's chevronDown scaled into kScopeChevron, in
// secondaryText, turned right while folded, and kScopeChevronGap after it the small Histogram | Waveform switch,
// centred down the head; in Waveform while open the small 10-bit | % switch at the head's right end, centred down it,
// P8-R23), the plot (shown_plot(); Waveform: that less kScopeWaveFooter - kScopeFooter) and the footer (kScopeFooter;
// Waveform: kScopeWaveFooter): 145 high at kScopePlot, 43 folded (the head alone). P8-R30: its bottom margin
// (kScopeMarginY) an EdgeGrip (SizeVerCursor) while open; a drag sets the plot's height clamped, then on_resize.
// - Histogram: the grid (quarters across, thirds down) and the base line in field, one device px each; the luma filled
//   in kScopeLuma at kScopeLumaAlpha, then the R, G, B lines (kScopeLine wide, round joins) at kScopeLineAlpha, from
//   histogram_shape over the plot less kScopeTop at its top; the clipping triangles (kClipTriangle legs in the plot's
//   top corners, kClipInset inside) in the clipping channels' colours added, else field. The footer: the camera row,
//   kScopeFoot Regular (P8-R36) in secondaryText, the first piece at its left end, the last at its right end, the
//   others evenly between (at least kScopeFootGap apart), one piece at the left.
// - Waveform: the scale words of wave_scale_marks(wave_scale()) (10-bit 0 … 1023, percent 0 … 100; kScopeFoot, dim)
//   right-aligned in a column "1023" wide plus kScopeLabelGap in either scale, so the picture keeps its place; the rest
//   (picture_rect) filled with kWaveGround in every theme, with or without data (P8-R17, pre-flight F26), and
//   waveform_pixels stretched over it (smooth; Parade as three boxes kParadeGap apart, R | G | B), its picture made
//   once per count or mode; over it the five scale lines at the marks' levels in kWaveLuma at kScopeScaleAlpha (one
//   device px, in each box). The footer: the small Luma | RGB | Parade switch, centred both ways.
// - Vectorscope (P15-R9, the third switch cell): the plot as for Histogram (the camera row in the footer); in it a
//   square as high as the plot, centred, the sides empty: kWaveGround, vector_image stretched over it (smooth, made once
//   per count), + Cr up, over it the 100 % and 75 % circles and the cross (kWaveLuma, kScopeScaleAlpha), the skin-tone
//   line and the six 75 % colour boxes (vector_graticule).
// Data that is not the scope shown (scope_pass of scope() and wave_mode()) or has no samples draws the grid or the
// scale alone. A press on the head outside the switches folds or unfolds the card on its release (a press on a switch
// is the switch's); a switch or a fold press calls on_change (no undo step; MainWindow saves the choices then).
class ScopeCard : public QWidget {
public:
    explicit ScopeCard(QWidget* parent);
    void set_scope(ScopeKind k, WaveMode m);   // shown at once; no on_change
    ScopeKind scope() const { return kind_; }
    WaveMode wave_mode() const { return mode_; }
    void set_data(const ScopeData& d);   // drawn while it matches scope_pass(scope(), wave_mode())
    const ScopeData& data() const { return data_; }
    void set_camera(const ExifSummary& e);
    std::vector<std::wstring> camera_text() const { return camera_; }   // the pieces as drawn (Histogram footer)
    void set_folded(bool f);
    bool folded() const { return folded_; }
    // P8-R30: the histogram's plot, kScopePlot .. kScopePlotMax (clamped); the card's fixed height follows; no on_resize
    void set_plot_height(int px);
    int plot_height() const { return plot_; }
    // P9-R14 (F23): the most height the open card may take (MainWindow: its column less 3 x kRowPitch for the
    // panel). The plot is drawn lower when plot_height() does not fit, never under kScopePlot; plot_height() (app.json's)
    // stays.
    void set_room(int px);
    int shown_plot() const;   // the plot as drawn: plot_height() within the room
    EdgeGrip* grip() const { return grip_; }   // its bottom grip (self-tests)
    std::function<void()> on_resize;           // a drag changed the plot's height (no undo step)
    Segmented* scope_switch() const { return kinds_; }   // Histogram | Waveform, in the head
    Segmented* wave_switch() const { return modes_; }    // Luma | RGB | Parade, in the footer; shown with Waveform only
    void set_wave_scale(WaveScale s);   // P8-R23: drawn at once; no on_change
    WaveScale wave_scale() const { return scale_; }
    Segmented* scale_switch() const { return scales_; }   // "10-bit | %" (small), the head's right end; Waveform, open
    std::vector<std::wstring> scale_labels() const;       // the scale words as drawn, bottom to top
    QRectF head_rect() const;   // the head inside the card's pad: the chevron at its left
    QRectF plot_rect() const;
    QRectF picture_rect() const;   // Waveform: plot_rect less the scale words' column (Parade's three boxes are in it)
    Clipping clip() const;      // the triangles as drawn: {} unless matching histogram data is shown
    std::function<void()> on_change;   // a switch, mode or fold press
    // P11-R15 (plan 11 task 10): a press and let-go on a clipping triangle (the plot's top corners, Histogram, open) calls
    // on_clip: View › Clipping's switch. While the cover is on (set_clipping) the triangles are outlined in secondaryText.
    std::function<void()> on_clip;
    void set_clipping(bool on);
    bool clipping_on() const { return clipping_on_; }
    QPointF clip_triangle_point(bool right) const;   // a point inside that triangle (self-tests): its legs' inner third
    void retranslate();
    // wave_ from data_ and the mode (null unless a matching waveform), each pixel through style::colour while it
    // converts (P9-R28); made again when the UI's colours change (MainWindow::follow_monitor)
    void refresh_wave();
    const QImage& wave_image() const { return wave_; }   // self-tests

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    bool shows(const ScopeData& d) const;   // d is the scope shown, with samples
    int triangle_at(QPointF p) const;       // 1 / 2: the clipping triangle at p (left / right), 0 none
    // the switches' and the grip's places; the wave and scale switches only with Waveform while open, the grip open
    void lay_out();
    void paint_histogram(QPainter& p, const QRectF& plot) const;
    void paint_camera(QPainter& p, const QRectF& footer) const;
    void paint_vector(QPainter& p, const QRectF& plot) const;
    void paint_waveform(QPainter& p, const QRectF& plot) const;

    Segmented* kinds_;
    Segmented* modes_;
    Segmented* scales_;
    EdgeGrip* grip_;
    int plot_ = theme::kScopePlot;
    int room_ = 1 << 20;             // set_room's; none at first
    std::optional<int> drag_from_;   // the plot's height at a drag's press (as drawn)
    ScopeKind kind_ = ScopeKind::Histogram;
    WaveMode mode_ = WaveMode::Rgb;
    WaveScale scale_ = WaveScale::TenBit;
    ScopeData data_;
    QImage wave_;   // waveform_pixels of data_ (refresh_wave)
    std::vector<std::wstring> camera_;
    bool folded_ = false, pressed_ = false;   // pressed_: a left press on the head, not let go yet
    bool clipping_on_ = false;                // set_clipping's
    int clip_press_ = 0;                      // the triangle a left press is on (triangle_at), not let go yet
};

// 12.6 info line (P8-R8, MacInfoStrip.swift): kInfoHeight high, no fill of its own (the middle card's panel), a wall
// line one device px high along its top. A message is drawn instead of the sentence, elided right: a notice from
// kInfoPad in secondaryText, the no-photo line (idle) centred in dim. The sentence: info_pieces in kInfoFont Regular in
// secondaryText, the change piece's figures tabular (Task 13 fix round 1); within a group a "·" centred in a kInfoSep
// box (the exposure) or a kInfoDevelopSep box (the develop line), groups kInfoGap apart; the state after a kInfoDot dot
// (accent while busy, else secondaryText) and kInfoDotGap. P8-R27 (owner feedback 13-10): runs() fits the resting
// pieces (the same pieces without the change; the state's word in a box as wide as the wider of InfoDeveloped and
// InfoDeveloping, drawn at the box's left, the "·" after it centred between InfoDeveloped's end and the next piece, so
// the line at rest is even; Task 16 fix round 1) to the width less kInfoPad at each side with fit_pieces and centres
// them on their resting width, so nothing before the change moves while it comes, changes width or goes. The change,
// last, is added only when it fits before kInfoPad from the right end, else left off whole (an overflow drops it first;
// the resting width and the centre never change for it, pre-flight F42). A resting group wider than the line starts at
// kInfoPad. Laid out again at each paint: a resize needs nothing.
class InfoLine : public QWidget {
public:
    explicit InfoLine(QWidget* parent);
    // Non-empty: drawn instead of the sentence, elided right; idle: the no-photo line (dim, centred).
    void set_message(const std::wstring& text, bool idle = false);
    void set_sentence(const InfoSentence& s);     // repaints only when it differs
    // plan 15b task 3: room kept free at the left end for the view icons: a notice starts after it (the centred sentence has the room already)
    void set_left_inset(int px) { if (px != left_inset_) { left_inset_ = px; update(); } }
    // P14b-R10: the open photo's info at the line's right end: its filled stars, then its color label's dot (none: nothing drawn,
    // also while a message shows). Not part of the sentence: drawn() and shown() do not see it.
    void set_meta(const std::optional<PhotoMeta>& m);
    const std::optional<PhotoMeta>& meta() const { return meta_; }
    const InfoSentence& sentence() const { return sentence_; }
    std::wstring shown() const;                   // as drawn: the message, or the kept pieces joined by " · "
    struct DrawnPiece {
        std::wstring text;
        double x = 0;   // logical px: the piece's left (the state's: its dot's)
    };
    std::vector<DrawnPiece> drawn() const;   // the sentence's pieces as drawn (no separators), left to right; none
                                             // while a message shows

protected:
    void paintEvent(QPaintEvent*) override;

private:
    struct Run {   // a text as drawn, from x (logical px)
        QString text;
        double x = 0;
        bool dot = false, sep = false;   // the state (its dot first); a " · " between pieces
        bool figures = false;            // the change: tabular figures (Task 13 fix round 1)
    };
    std::vector<Run> runs() const;

    std::wstring message_;
    int left_inset_ = 0;
    bool idle_ = false;
    InfoSentence sentence_;
    std::optional<PhotoMeta> meta_;
};

// A five-pointed star as a path, upright, centred on `c`, `r` from the centre to a tip (the cells' footer and the info line)
QPainterPath star_path(QPointF c, double r);
// A flag in `box` (a kFooterFlag square): Pick a pennant on a pole (hollow: only its outline, for the filter bar's Unflagged), Reject a thin cross, None
// nothing (not hollow); drawn in `ink`. The cells' footer and the grid header's filter bar both draw it.
void paint_flag(QPainter& p, const QRectF& box, Flag flag, const QColor& ink, bool hollow = false);

// The small windows' rows (plan 27 ImportDialog, plan 28 RelinkDialog). A one-line text cut with "…" in the middle when it does not fit (a path), so the
// window never grows with it; text() stays the whole text. boxed: drawn as a FieldEdit's box (value_box, value_edge, kValueRadius), the text inset 6 px.
class ElideLabel : public QLabel {
public:
    ElideLabel(QWidget* parent, bool boxed);
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool boxed_;
};
void set_ink(QWidget* w, uint32_t rgb);                                  // the label's text colour
QPushButton* make_button(QWidget* parent, const QString& text);          // a kRowHeight button, never the default on Enter
QLabel* make_name(QWidget* parent, const QString& text);                 // a row's name label, kRowHeight high

}  // namespace otaru::app
