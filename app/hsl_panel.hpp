#pragma once
// The Color Mixer's HSL block (plan 12 task 7, P12-R9): a small Segmented tab row `Hue | Saturation | Luminance` over eight
// colour rows, each a SliderRow of the panel (Panel makes them, from the section's 24 controls, hsl_field's order; this
// holds them) with the colour's own dot at its left, SpektraLab's HSLPanel shape (colour swatch + one slider per colour).
// The tab is a view only: it shows one tab's eight rows and hides the others, changes no setting and sends no Change. Every
// slider reports its own id alone ("edit_hsl_<colour>_<hue|saturation|luminance>"), so one drag is one History step.
#include <QWidget>

#include <array>

#include "app/controls.hpp"   // hsl_field

namespace otaru::app {

class Segmented;
class SliderRow;

class HslPanel : public QWidget {
public:
    explicit HslPanel(QWidget* parent);
    void add_row(int tab, int row, SliderRow* slider);   // the slider is hsl_field(tab, row)'s; taken as a child
    int tab() const;
    void set_tab(int tab);   // a view change: no callback, no setting
    Segmented* tabs() const { return tabs_; }
    void retranslate();   // the tab words in the current language

private:
    Segmented* tabs_;
    std::array<QWidget*, 3> pages_{};
};

}  // namespace otaru::app
