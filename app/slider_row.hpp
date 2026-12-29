// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-15 (NOTICE).
#pragma once
// One slider of the adjustment panel (P7-R5, P8-R6), drawn with QPainter in SpektraLab's row (ValueSlider.swift:61-107,
// 183-197, 375-381) as the owner's Figma draws it (P9-R25, spec 10), every size from app/theme.hpp. Logical px,
// kRowPitch high:
// - the name, right-aligned in the kNameColumn column from kPanelPad (name, name_font(): design_font Light, P9-R25),
//   with the small line under it (set_sub; design_font(kSmallFont, Light), dim) when there is one: kPanelFont on one
//   line, else smaller down to kSmallFont, else kSmallFont on two lines, else elided on one (name_layout);
// - the track zone (track_rect(): from kNameGap after the name column to kBoxGap before the value box, the row's
//   height): the bar, kTrackBar high with kTrackRadius corners, in track or a white-balance row's colour band from the
//   bar's left end to its right end (band_at); the rest mark (set_rest) as high as the dot and one device px wide in
//   mark_grey at kRestAlpha, hidden under the dot; the dot, a dot-coloured ring kDot across with a kDotHole hole (the
//   bar shows through), kThumbHeld times while held, no shadow. Its centre runs from kDot / 2 inside the zone's left
//   end to as far inside its right one. No value fill;
// - the value box (value_rect(): kValueWidth x kValueHeight, kBoxRight from the right end, corners kValueRadius):
//   value_box inside a value_edge edge of one device px, selectionFrame in its place while the row or its editor has
//   the focus (the keys go here); box_text (no unit but "K") in value, value_font(), right-aligned kBoxTextPad inside.
// Disabled: the whole row at kDisabledOpacity, "—" in the box and no dot (a white-balance row before a photo).
// Behaviour:
// - Press in the track zone (its width, any height): more than 8 px from the thumb's centre moves it there
//   (on_value(v, dragging = true)); on the thumb nothing changes. Either way the pressed point is the anchor. A press
//   between the parts does nothing; a press on the name (plan 22 R97) selects the row: its value text (u.text) is drawn
//   instead of the name, and + / = (one step) and - / _ (minus one) move it, ten with Shift on a keypad key (nudge_steps;
//   on_value(v, false, true) as Up / Down). Esc, a press on the track or box, the focus leaving (not to a popup), hiding
//   and disabling the row let it go; a photo change does not. No key acts while a press or the editor is open.
// - Drag: t = t0 + k * (x - x_press) / (track_rect().width() - kDot), k = 0.1 with Shift, else 1; a Shift change
//   re-anchors there. on_value(v, true) only when the value moves to another step.
// - Release: on_value(value, false, false) once when this press changed the value. The press also ends that way when
//   the row is disabled or hidden while pressed (open_photo disables the WB rows, Loupe hides the panel) and when its
//   window is deactivated (WindowDeactivate: the app loses activation, or a modal dialog such as Ctrl+E's opens over
//   it). Qt then never delivers the let-go; any other lost let-go keeps held() true until the next press, or until
//   Undo / Redo find the left button up (MainWindow ends it there with end_drag, M4).
// - Double-click: on_reset (on the value box too, P8-R21: below). Keys while focused and not pressed (M1): Up / Down
//   one step, PageUp / PageDown ten (on_value(v, false, true)). The wheel is not taken (the panel scrolls). Mouse
//   tracking is on for the cursor (plan 22 R96-4): SizeHorCursor over the value box of an enabled row.
// - Value box scrub (plan 22 R96, Figma's number scrub): a press that opened the editor, then a move of more than 3 px
//   sideways, closes the editor without a commit and scrubs: value = key_step(c, v0, scrub_steps(dx, Shift)) (one step a
//   logical px, ten with Shift; an inverted control to the right = the track's right; clamped by key_step), v0 the value
//   at the press, re-anchored when Shift changes. on_value(v, true, false) when the value changes, on_value(value, false,
//   false) once at the let-go (one History step); end_drag ends it like a track drag; the row keeps the focus.
// - The value box (owner decision 2026-11-15, Lightroom's; spec 6-32, 12.6): a left press on it is begin_edit(): a
//   QLineEdit over the number (no fill of its own, its text in value), the "K" still drawn after it, the number
//   selected. Enter, a focus
//   out (not to a popup), hiding the row and commit_edit() commit: a text that was edited (an untouched one, the value
//   rounded to the step, commits nothing) read as a number (the control's unit after it allowed, "EV" or "K" too,
//   U+2212 as a minus), then
//   clamped and put on the step grid as the slider does, slider_value(c, slider_t(c, x)) (a mired control's x is K);
//   the same value: nothing; else on_value(v, false, false) once (no key merging: one undo step). Up / Down /
//   PageUp / PageDown commit so, then step from there as on the row. Esc, a text that is no number, the row disabled,
//   and the value changed from outside (set_value) close it showing the value. MainWindow commits an open box before
//   Undo, Redo and Export take the settings, and keeps the app's single-key shortcuts and a `\` press off it (12.4).
// - P8-R21 (owner 2026-11-16, Lightroom's; spec 6-43): a double-click on the value box: on_reset. An editor that its
//   first press opened (begin_edit from mousePressEvent, no press or key in the editor since) is closed first without
//   a commit (finish_edit(false, true)), whether the double-click comes to the editor (over the number) or to the row
//   (beside the number). A double-click whose first press went into an editor already open is the QLineEdit's own (it
//   selects a word).
#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QStringList>
#include <QWidget>

#include <functional>
#include <optional>

#include "app/controls.hpp"

class QLineEdit;

namespace otaru::app {

class SliderRow : public QWidget {
public:
    SliderRow(const Control& c, QWidget* parent);   // c must outlive the row (panel_sections() does)
    const Control& control() const { return c_; }
    double value() const { return value_; }      // what it shows
    void set_value(double v);                    // shown at once; no callback
    void set_rest(double v);                     // the rest mark: c.def, or a WB row's as-shot value (Panel::set_photo)
    void set_sub(const QString& s);              // the small line under the name; empty: none
    void set_label(Str s) { if (label_ != s) label_ = s, update(); }   // another name than the control's (the film edge's width)
    // P12-R10: the narrow row under a small colour wheel (Color Grading's 3-Way view): no name, the track from kCompactPad to
    // the value box, the box kCompactPad from the right end. Everything else as the full row.
    void set_compact(bool compact);
    bool compact() const { return compact_; }
    const QString& sub() const { return sub_; }
    QRectF track_rect() const;                   // the track zone between the name column and the value box
    QRectF value_rect() const;                   // the value box
    QPointF point_at(double t) const;            // the dot's centre at t (0..1, clamped) in track_rect()
    // P16b-R23: where a value sits on the track and back (t runs left to right on screen): slider_t / slider_value, mirrored for an
    // inverted control.
    double track_t(double value) const;
    double track_value(double t) const;
    QColor band_at(double t) const;              // the bar's colour at point_at(t): track, or the WB band there
    QFont name_font() const;                     // the name's: design_font(name_layout().px, Light)
    QFont value_font() const;                    // design_font(kPanelFont, Light); Korean: tabular figures (tnum)
    struct NameLayout {
        int px = 0;      // the name's size (logical px, design_font's)
        int lines = 0;   // 1 or 2
        bool elided = false;
    };
    NameLayout name_layout() const;   // in the current language
    bool held() const { return drag_ || (scrub_ && scrub_->active); }   // pressed and not yet let go (Panel::dragging); a value box press not yet past the threshold is no drag
    void end_drag();   // the press ends as its let-go would: on_value(value, false, false) when it changed the value (track drag or value box scrub)
    void begin_edit();                              // the value box's editor, its number selected
    void commit_edit();   // an open editor closes as Enter would (the keys stay here if it had them)
    QLineEdit* editor() const { return editor_; }   // non-null only while editing
    bool selected() const { return selected_; }     // plan 22 R97: the name was clicked (self-tests read it)
    // A user change; the row already shows the value.
    std::function<void(double value, bool dragging, bool nudge)> on_value;
    std::function<void()> on_reset;   // double-click

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;   // plan 22 R97-5: the selected name is let go
    bool event(QEvent* e) override;         // WindowDeactivate: end_drag()
    void changeEvent(QEvent* e) override;   // disabled: end_drag(), the editor closed without a commit
    void hideEvent(QHideEvent* e) override;   // end_drag(), the editor committed
    void resizeEvent(QResizeEvent*) override;   // the editor follows the value box
    bool eventFilter(QObject* o, QEvent* e) override;   // the editor's Enter, Esc, focus out and double-click

private:
    struct Drag {
        double x0 = 0, t0 = 0;   // the anchor: mouse x, and the slider's t there (unsnapped)
        double t = 0;            // t now (unsnapped)
        bool fine = false;       // Shift: 0.1x from the anchor
        bool changed = false;
    };
    struct Scrub {           // plan 22 R96: a press on the value box that opened its editor, and the drag it may become
        double x0 = 0;       // the anchor: mouse x (a Shift change moves it)
        double v0 = 0;       // the value at the anchor
        bool shift = false;
        bool active = false;   // past kScrubThreshold: the editor is closed and the value follows the mouse
        bool changed = false;   // a preview was sent: the let-go renders at full quality (MainWindow makes no step when back at the start)
    };
    struct Name {
        int px;
        QStringList lines;
        bool elided;
    };
    void change(double v, bool dragging, bool nudge);   // shows v and calls on_value
    void drag_to(double t);                             // a drag step: on_value only when the step changes
    void scrub_to(double x, bool shift);                // a scrub step: on_value only when the value changes
    void update_cursor(const QPointF& pos);             // SizeHorCursor over an enabled value box
    Name name() const;
    QString unit() const;                       // drawn after the number: "K" (box_text's), else empty
    QRect editor_rect() const;                  // the number's part of the value box
    void finish_edit(bool commit, bool keep_focus);   // the editor closes; commit: the typed value, when one

    const Control& c_;
    Str label_;   // c_.label, or set_label's
    double value_;
    double rest_;
    QString sub_;
    std::optional<Drag> drag_;
    std::optional<Scrub> scrub_;
    QLineEdit* editor_ = nullptr;
    bool compact_ = false;
    bool selected_ = false;   // plan 22 R97: the name was clicked; + and - move this row (not in a compact row)
    bool press_opened_ = false;   // P8-R21: editor_ is the one the last press opened, not pressed or typed in since
};

}  // namespace otaru::app
