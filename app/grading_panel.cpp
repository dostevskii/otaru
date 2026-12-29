#include "app/grading_panel.hpp"

#include <QPainter>

#include <algorithm>
#include <cmath>
#include <vector>

#include "app/color_wheel.hpp"
#include "app/controls.hpp"
#include "app/qtr.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kButtonsBelow = 4;    // under the view row
constexpr int kBottom = 8;          // under the last row
constexpr double kCaptionDot = 7, kCaptionDotGap = 5;

// The view buttons' words: 3-Way, then the wheels in their index order (controls.hpp's grade_wheel_name); the four wheels as
// the short Lows, Mids, Highs and All, so five equal cells fit the card (measured: full words came to 350 / 340 px).
const std::vector<Str> kViewWords = {Str::GradeThreeWay, Str::GradeLowsShort, Str::GradeMidsShort,
                                     Str::GradeHighsShort, Str::GradeAllShort};

}  // namespace

GradingPanel::GradingPanel(QWidget* parent) : QWidget(parent) {
    views_ = new Segmented(kViewWords, true, this);
    views_->on_select = [this](int i) { set_view(GradeView(i)); };
    top_ = kChipRow + kButtonsBelow;
    layout_ = grade_layout(kRightPanelWidth, view_);
    setFixedHeight(top_ + int(std::ceil(layout_.height)) + kBottom);
    retranslate();
}

void GradingPanel::add_wheel(int wheel, ColorWheel* w) {
    w->setParent(this);
    wheels_[size_t(wheel)] = w;
    relayout();
}

void GradingPanel::add_luminance(int wheel, SliderRow* row) {
    row->setParent(this);
    lums_[size_t(wheel)] = row;
    relayout();
}

void GradingPanel::set_view(GradeView v) {
    view_ = v;
    relayout();
}

void GradingPanel::retranslate() {
    views_->retranslate();
    relayout();
}

// The buttons centred in their row, the wheels and sliders at the layout's places, the ones not in this view hidden.
void GradingPanel::relayout() {
    layout_ = grade_layout(width(), view_);
    views_->set_current(int(view_));
    views_->move((width() - views_->width()) / 2, (kChipRow - views_->height()) / 2);
    std::array<bool, kWheelCount> shown{};
    for (const GradeSlot& s : layout_.items) {
        shown[size_t(s.wheel)] = true;
        const QPoint at(0, top_);
        if (ColorWheel* w = wheels_[size_t(s.wheel)]) {
            w->setGeometry(s.wheel_rect.toRect().translated(at));
            w->show();
        }
        if (SliderRow* row = lums_[size_t(s.wheel)]) {
            row->set_compact(s.compact);
            row->setGeometry(s.slider.toRect().translated(at));
            row->show();
        }
    }
    for (int i = 0; i < kWheelCount; ++i) {
        if (shown[size_t(i)]) continue;
        if (wheels_[size_t(i)]) wheels_[size_t(i)]->hide();
        if (lums_[size_t(i)]) lums_[size_t(i)]->hide();
    }
    const int h = top_ + int(std::ceil(layout_.height)) + kBottom;
    if (h != height()) setFixedHeight(h);
    update();
}

void GradingPanel::resizeEvent(QResizeEvent*) { relayout(); }

// The wheels' names above them in the 3-Way view, each with a dot in the colour its wheel pushes (grey while it pushes none).
void GradingPanel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    const QFont font = style::design_font(kSmallFont, QFont::Light);
    const QFontMetricsF m(font);
    p.setFont(font);
    for (const GradeSlot& s : layout_.items) {
        if (s.caption.isEmpty() || !wheels_[size_t(s.wheel)]) continue;
        const QRectF cap = s.caption.translated(0, top_);
        const QString text = qtr(grade_wheel_name(s.wheel));
        const double w = kCaptionDot + kCaptionDotGap + m.horizontalAdvance(text);
        const double left = cap.center().x() - w / 2;
        const GradeWheel& g = wheels_[size_t(s.wheel)]->wheel();
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(g.saturation > 0.005 ? ColorWheel::hue_rgb(g.hue) : u.faint));
        p.drawEllipse(QPointF(left + kCaptionDot / 2, cap.center().y()), kCaptionDot / 2, kCaptionDot / 2);
        p.setPen(style::colour(u.name));
        p.drawText(QRectF(left + kCaptionDot + kCaptionDotGap, cap.top(), w, cap.height()), Qt::AlignLeft | Qt::AlignVCenter, text);
    }
}

}  // namespace otaru::app
