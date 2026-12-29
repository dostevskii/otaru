#include "app/hsl_panel.hpp"

#include <QColor>
#include <QPainter>
#include <QVBoxLayout>

#include "app/slider_row.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kTabGap = 6;   // above and below the tab row
constexpr int kDotSize = 8;
constexpr double kHueCentres[8] = {0, 30, 60, 120, 180, 240, 270, 300};   // Adjustments.swift's HSLHue.centre (degrees)

// The colour's dot at the left of its row (SpektraLab's HSLHue.swatch: saturation 0.72, brightness 0.9); no mouse.
class Dot : public QWidget {
public:
    Dot(int row, QWidget* parent) : QWidget(parent), colour_(QColor::fromHsvF(kHueCentres[row] / 360, 0.72, 0.9)) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        resize(kDotSize, kDotSize);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(colour_);
        p.drawEllipse(rect());
    }

private:
    QColor colour_;
};

}  // namespace

HslPanel::HslPanel(QWidget* parent) : QWidget(parent) {
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, kTabGap, 0, 0);
    column->setSpacing(kTabGap);
    tabs_ = new Segmented({Str::HslHue, Str::HslSaturation, Str::HslLuminance}, true, this);
    tabs_->on_select = [this](int i) { set_tab(i); };
    column->addWidget(tabs_, 0, Qt::AlignHCenter);
    for (QWidget*& page : pages_) {
        page = new QWidget(this);
        auto* rows = new QVBoxLayout(page);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(0);
        column->addWidget(page);
    }
    set_tab(0);
}

void HslPanel::add_row(int tab, int row, SliderRow* slider) {
    slider->setParent(pages_[size_t(tab)]);
    pages_[size_t(tab)]->layout()->addWidget(slider);
    auto* dot = new Dot(row, slider);
    dot->move(kPanelPad, (kRowPitch - kDotSize) / 2);
    dot->show();
}

int HslPanel::tab() const { return tabs_->current(); }

void HslPanel::set_tab(int tab) {
    tabs_->set_current(tab);
    for (int i = 0; i < 3; ++i) pages_[size_t(i)]->setVisible(i == tab);
}

void HslPanel::retranslate() { tabs_->retranslate(); }

}  // namespace otaru::app
