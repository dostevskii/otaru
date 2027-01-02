// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#pragma once
// The body of a Scene Curve or Tone Curve section (plan 11 task 5, P11-R6): SpektraLab's curve panel (Edit/CurvePanel.swift:
// the channel tabs with an accent underline, the grid, the white curve, square point handles, the In / Out readout) with
// Lightroom's Point | Parametric modes. Drawn with QPainter, every colour from style::ui(), logical px. From the top, in a
// column as wide as the panel:
// - the tabs RGB · Luma · R · G · B (kTabHeight high, equal cells across the inner width; the chosen one's word in
//   `text` and a kAccent line under it);
// - the Segmented small switch Point | Parametric, centred;
// - the plot, a square as wide as the inner width (kPanelPad from the left, kBoxRight + kBoxTextPad from the right, as the
//   sliders' value boxes): plot fill, a 4 x 4 grid, a faint backdrop (the scope's Luma histogram for the tone curve, the
//   scene's distribution for the scene curve; set_backdrop), the curve in the channel's colour; Point mode: a square
//   handle per point; Parametric mode: three split handles on the bottom edge with a faint line up from each;
// - the readout line, "In -2.30 · Out -1.10" / "In 128 · Out 141" (the point held, else the pointer's place on the curve,
//   else "In - · Out -");
// - Parametric mode: four SliderRows, Highlights, Lights, Darks, Shadows (-100..100).
// Gestures (SpektraLab's desktop rules in app/curve_edit.hpp): press on a point (22 px) takes it, on the curve (22 px)
// adds a point, elsewhere nothing; a drag moves it, taken more than 0.2 outside the plot it is removed; a double-click on
// a point removes it. Each press..release is one change: on_change(.., dragging = true) per move, one final
// on_change(.., false) at the let-go when the curve differs from the press's. A region slider reports as a SliderRow does.
// The History id of every change is the channel's (curve_control_id), so a key nudge merges into one step.
// The reset button (reset_button(), the section header's right end: the owner's "↺") makes the chosen channel the identity
// (one change). The tab and the mode are the view's: they are no step. No focus; the wheel scrolls the panel.
#include <QWidget>

#include <array>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include "app/curve_edit.hpp"
#include "app/widgets.hpp"

class QToolButton;

namespace otaru::app {

class SliderRow;

class CurveEditor : public QWidget {
public:
    CurveEditor(bool scene, QWidget* parent);
    bool scene() const { return scene_; }
    const CurveSet& curves() const { return curves_; }
    void set_curves(const CurveSet& c);   // shown at once (a gesture still held is dropped); no callback
    // The faint picture behind the plot: heights 0..1 across x (any length >= 2); empty: none.
    void set_backdrop(std::vector<float> heights);
    const std::vector<float>& backdrop() const { return backdrop_; }
    // A user change: the whole set, the History step id (curve_control_id), dragging (preview only: no step), nudge (a key
    // nudge of a region slider: merges).
    std::function<void(const CurveSet&, std::string_view control, bool dragging, bool nudge)> on_change;

    // The scene plot was painted without its backdrop (MainWindow makes it): opened, scrolled into view, another photo.
    std::function<void()> on_bare;
    bool on_screen() const { return !visibleRegion().isEmpty(); }   // shown, and not scrolled out of the panel

    CurveChannel channel() const { return channel_; }
    void set_channel(CurveChannel c);
    bool parametric() const { return parametric_; }
    void set_parametric(bool p);
    bool dragging() const;   // a point, a split or a region slider is held
    void end_drag();         // the press ends as its let-go would
    void commit_edit();      // a region slider's open value box commits
    void retranslate();      // the words, in the current language

    // The geometry, widget coordinates (logical px)
    QRectF plot_rect() const;
    QRectF tab_rect(int i) const;
    QPointF to_widget(Vec2 unit) const;   // a unit square position (y up) in the plot
    Vec2 to_unit(QPointF p) const;        // not clamped
    QPointF split_handle(int k) const;    // the k-th split handle's tip, on the plot's bottom edge
    Segmented* mode_switch() const { return mode_; }
    SliderRow* region_slider(int i) const { return regions_[size_t(i)]; }   // 0 Highlights .. 3 Shadows
    QWidget* reset_button() const;
    QString readout() const;   // the line under the plot
    bool hovered_point_shown() const { return hover_.has_value(); }

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent* e) override;   // WindowDeactivate: end_drag()
    void changeEvent(QEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    struct Hold {
        std::optional<size_t> point;   // the point held (nullopt once it was removed)
        Vec2 offset{0, 0};
        int split = -1;                // or a split handle (0..2)
        CurveSet before;               // the set at the press
        bool added = false;            // the press made the point
    };
    ChannelCurve& cur() { return curves_[channel_]; }
    const ChannelCurve& cur() const { return curves_[channel_]; }
    int inner_left() const;
    double side() const;
    void layout_children();
    void report(bool dragging, bool nudge = false);
    void finish();   // the let-go: the final change when the curve differs from the press's
    void reset_channel();
    void show_regions();
    QColor line_colour() const;
    std::optional<size_t> point_near(QPointF at) const;

    bool scene_;
    CurveSet curves_;
    CurveChannel channel_ = CurveChannel::Rgb;
    bool parametric_ = false;
    std::vector<float> backdrop_;
    std::optional<Hold> hold_;
    std::optional<size_t> just_added_;   // the point the last press..let-go made: a double-click on it keeps it (one step)
    std::optional<size_t> hover_;        // the point under the pointer (Point mode)
    std::optional<Vec2> pointer_;        // the pointer's place in the plot (unit square), while over it
    Segmented* mode_ = nullptr;
    std::array<SliderRow*, 4> regions_{};
    QToolButton* reset_ = nullptr;
};

}  // namespace otaru::app
