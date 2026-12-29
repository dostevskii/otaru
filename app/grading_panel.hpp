#pragma once
// The Color Grading section's wheel block (plan 12 task 8, P12-R10), Lightroom's: a row of five view buttons
// `3-Way | Shadows | Midtones | Highlights | Global` (one small Segmented, as the Color Mixer's tabs) over the wheels. 3-Way (the default)
// shows Midtones top centre and Shadows and Highlights below it, three small ColorWheels at once, each with its name and
// its own compact Luminance slider; a view of one wheel (Shadows, Midtones, Highlights, Global, the last reachable only
// there) shows that wheel big with a full-width Luminance row. The wheels and sliders are the Panel's (it makes them from the
// section's controls and hands them over; the same widget is small or big) and keep their ids and History names; the view
// is a view only: it changes no setting, sends no Change and makes no History step. The places come from grade_layout.
#include <QWidget>

#include <array>

#include "app/grade_math.hpp"

namespace otaru::app {

class ColorWheel;
class Segmented;
class SliderRow;

class GradingPanel : public QWidget {
public:
    explicit GradingPanel(QWidget* parent);
    void add_wheel(int wheel, ColorWheel* w);       // the wheel index of grade_math.hpp; taken as a child
    void add_luminance(int wheel, SliderRow* row);  // that wheel's Luminance slider; taken as a child
    GradeView view() const { return view_; }
    void set_view(GradeView v);                     // no callback, no setting
    const GradeLayout& layout() const { return layout_; }   // the places in the current view, relative to the content (below the buttons)
    int content_top() const { return top_; }        // where the layout's y = 0 sits in this widget
    Segmented* views() const { return views_; }
    void retranslate();                             // the words in the current language, the buttons placed again

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;

private:
    void relayout();

    GradeView view_ = GradeView::ThreeWay;
    GradeLayout layout_;
    int top_ = 0;
    Segmented* views_;
    std::array<ColorWheel*, kWheelCount> wheels_{};
    std::array<SliderRow*, kWheelCount> lums_{};
};

}  // namespace otaru::app
