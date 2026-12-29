#pragma once
// The Color Mixer's Point Color block (plan 12 task 9, P12-R7, R8), under the HSL rows: an "Add Point" chip (the eyedropper:
// pressed, the canvas waits for one click on the photo, Esc or the chip again ends it), up to kMaxPoints points as a row of
// colour swatches (the picked colour; a small x on each removes it), and for the selected point three sliders Hue, Saturation,
// Luminance and a folded "Range" fold of three more (Hue, Saturation, Luminance range). Which point is selected is a view:
// no setting, no History step. The widget holds the settings it shows (set_settings, the Panel's) and reports each user change
// as the whole new settings with the History id (on_change): "edit_point_remove" for a x, point_step_id(<slider id>, point) for a
// slider (a drag is one step, a key nudge merges per point, a double-click is the default), so every step is one undo. The add
// comes from the canvas, through Panel::pick (add_point). Logical px, every colour from style::ui().
#include <QWidget>

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "app/strings.hpp"
#include "engine/settings.hpp"

class QLabel;

namespace otaru::app {

class Chip;
class SectionHeader;
class SliderRow;

// The row of swatches. Cell i: a swatch kSwatch across and, at its upper right, the x's circle.
class PointChips : public QWidget {
public:
    explicit PointChips(QWidget* parent);
    void set_points(const std::vector<PointColor>& p, int selected);
    QRectF swatch_rect(int i) const;   // widget coordinates
    QRectF remove_rect(int i) const;   // the x's circle
    std::function<void(int)> on_select;
    std::function<void(int)> on_remove;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;

private:
    std::vector<PointColor> points_;
    int selected_ = -1;
};

class PointColorPanel : public QWidget {
public:
    explicit PointColorPanel(QWidget* parent);
    const RenderSettings& settings() const { return s_; }
    void set_settings(const RenderSettings& s);   // shown at once (the selection kept, or put inside); no callback
    int selected() const { return selected_; }
    void select(int i);   // a view change: no callback
    // The eyedropper's state as the chip shows it (no callback): on, the line "Click a color in the photo"; off, the line gone.
    void set_picking(bool on);
    bool picking() const { return picking_; }
    void show_note(Str note);   // a line under the chip (the grey pick's "Pick a colored area")
    void clear_note();
    bool note_shown() const;
    Str note() const { return note_; }
    Chip* add_button() const { return add_; }
    PointChips* chips() const { return chips_; }
    SliderRow* slider(std::string_view id) const;   // one of the six, by id; nullptr for another
    SectionHeader* range_fold() const { return range_head_; }
    bool dragging() const;      // a slider is held
    void end_drag();            // the press ends as its let-go would
    void commit_edit();         // an open value box commits
    void retranslate();         // the words, in the current language
    void restyle();             // the note's font and colour (the theme's, the language's)
    // The whole new settings and the History id of the change; dragging: preview only (no step); nudge: a key nudge (merges).
    std::function<void(const RenderSettings&, const std::string& id, bool dragging, bool nudge)> on_change;
    // The chip pressed: true starts the eyedropper, false cancels it.
    std::function<void(bool)> on_pick_mode;

private:
    void refresh();                       // the chips, the sliders and the fold from s_ and selected_
    void remove(int i);
    void slider_changed(int k, double v, bool dragging, bool nudge);

    RenderSettings s_;
    int selected_ = -1;
    bool picking_ = false;
    Str note_ = Str::PointPicking;
    SectionHeader* caption_;   // "Point Color", folds body_
    QWidget* body_;
    Chip* add_;
    QLabel* note_label_;
    PointChips* chips_;
    QWidget* sliders_;       // Hue, Saturation, Luminance
    SectionHeader* range_head_;
    QWidget* range_body_;    // the three ranges
    std::array<SliderRow*, 6> rows_{};
};

}  // namespace otaru::app
