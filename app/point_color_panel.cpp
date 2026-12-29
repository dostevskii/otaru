#include "app/point_color_panel.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/controls.hpp"
#include "app/qtr.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kTopGap = 6;               // above the chip row
constexpr int kCell = 32, kSwatch = 18;  // a point's cell and its swatch
constexpr int kRemove = 14;              // the x's circle (its press area a pixel wider all round)
constexpr int kChipsHeight = 30;
constexpr int kNoteGap = 6;              // the note's left from the chip

constexpr std::string_view kIds[6] = {"edit_point_hue",       "edit_point_saturation",       "edit_point_luminance",
                                      "edit_point_hue_range", "edit_point_saturation_range", "edit_point_luminance_range"};

}  // namespace

PointChips::PointChips(QWidget* parent) : QWidget(parent) {
    setFixedHeight(kChipsHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize PointChips::sizeHint() const { return {2 * kPanelPad + int(kMaxPoints) * kCell, kChipsHeight}; }

void PointChips::set_points(const std::vector<PointColor>& p, int selected) {
    points_ = p;
    selected_ = selected;
    update();
}

QRectF PointChips::swatch_rect(int i) const {
    const double x = kPanelPad + i * kCell + (kCell - kSwatch) / 2.0;
    return {x, (height() - kSwatch) / 2.0, double(kSwatch), double(kSwatch)};
}

QRectF PointChips::remove_rect(int i) const {
    const QRectF s = swatch_rect(i);
    return {s.right() - kRemove * 0.6, s.top() - kRemove * 0.4, double(kRemove), double(kRemove)};
}

void PointChips::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    for (int i = 0; i < int(points_.size()); ++i) {
        const PointColor& pc = points_[size_t(i)];
        const QRectF s = swatch_rect(i);
        p.setBrush(QColor::fromRgbF(std::clamp(pc.rgb[0], 0.0, 1.0), std::clamp(pc.rgb[1], 0.0, 1.0), std::clamp(pc.rgb[2], 0.0, 1.0)));
        p.setPen(QPen(style::colour(i == selected_ ? u.selection : u.value_edge), i == selected_ ? 2.0 : 1.0));
        p.drawEllipse(s);
        const QRectF r = remove_rect(i);   // the x on a disc of the card's colour
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(u.control));
        p.drawEllipse(r);
        p.setPen(QPen(style::colour(u.name), 1.2, Qt::SolidLine, Qt::RoundCap));
        const QPointF c = r.center();
        const double a = kRemove * 0.18;
        p.drawLine(QPointF(c.x() - a, c.y() - a), QPointF(c.x() + a, c.y() + a));
        p.drawLine(QPointF(c.x() - a, c.y() + a), QPointF(c.x() + a, c.y() - a));
    }
}

void PointChips::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    const QPointF at = e->position();
    for (int i = 0; i < int(points_.size()); ++i) {   // the x first: it overlaps the swatch's corner
        if (remove_rect(i).adjusted(-1, -1, 1, 1).contains(at)) {
            if (on_remove) on_remove(i);
            return;
        }
    }
    for (int i = 0; i < int(points_.size()); ++i)
        if (QRectF(kPanelPad + i * kCell, 0, kCell, height()).contains(at)) {
            if (on_select) on_select(i);
            return;
        }
}

PointColorPanel::PointColorPanel(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);   // the caption (a fold as the Range one: folds the whole block), then the block
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    caption_ = new SectionHeader(Str::SecPointColor, this, true);
    body_ = new QWidget(this);
    caption_->folds(body_);
    outer->addWidget(caption_);
    outer->addWidget(body_);
    auto* column = new QVBoxLayout(body_);
    column->setContentsMargins(0, kTopGap, 0, 0);
    column->setSpacing(kTopGap);
    auto* top = new QWidget(this);
    top->setFixedHeight(kChipRow);
    auto* line = new QHBoxLayout(top);
    line->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
    line->setSpacing(kNoteGap);
    add_ = new Chip(top);
    note_label_ = new QLabel(top);
    note_label_->setWordWrap(false);
    note_label_->hide();
    line->addWidget(add_, 0, Qt::AlignLeft);
    line->addWidget(note_label_, 1);
    line->addStretch(1);   // the chip stays at the left while the note is hidden
    column->addWidget(top);
    chips_ = new PointChips(this);
    chips_->on_select = [this](int i) { select(i); };
    chips_->on_remove = [this](int i) { remove(i); };
    column->addWidget(chips_);
    sliders_ = new QWidget(this);
    auto* rows = new QVBoxLayout(sliders_);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(0);
    range_head_ = new SectionHeader(Str::PointRange, this, true);   // a fold as the DIR advanced one, folded at first
    range_body_ = new QWidget(this);
    auto* range_rows = new QVBoxLayout(range_body_);
    range_rows->setContentsMargins(0, 0, 0, 0);
    range_rows->setSpacing(0);
    range_head_->folds(range_body_);
    range_head_->set_open(false);
    range_body_->hide();
    for (int k = 0; k < 6; ++k) {
        const Control& c = *point_control(kIds[k]);
        QWidget* where = k < 3 ? sliders_ : range_body_;
        auto* row = new SliderRow(c, where);
        row->on_value = [this, k](double v, bool dragging, bool nudge) { slider_changed(k, v, dragging, nudge); };
        row->on_reset = [this, k] { slider_changed(k, point_control(kIds[k])->def, false, false); };
        where->layout()->addWidget(row);
        rows_[size_t(k)] = row;
    }
    column->addWidget(sliders_);
    column->addWidget(range_head_);
    column->addWidget(range_body_);
    connect(add_, &QToolButton::clicked, this, [this] {
        set_picking(!picking_);
        if (on_pick_mode) on_pick_mode(picking_);
    });
    retranslate();
    refresh();
}

void PointColorPanel::set_settings(const RenderSettings& s) {
    s_ = s;
    selected_ = clamp_selected(selected_ < 0 ? 0 : selected_, s_.edit.points.size());
    refresh();
}

void PointColorPanel::select(int i) {
    selected_ = clamp_selected(i, s_.edit.points.size());
    refresh();
}

void PointColorPanel::refresh() {
    const std::vector<PointColor>& pts = s_.edit.points;
    chips_->set_points(pts, selected_);
    chips_->setVisible(!pts.empty());
    const bool has = selected_ >= 0;
    sliders_->setVisible(has);
    range_head_->setVisible(has);
    range_body_->setVisible(has && range_head_->open());
    if (has)
        for (int k = 0; k < 6; ++k) rows_[size_t(k)]->set_value(get_point_value(s_, selected_, kIds[k]));
    add_->setEnabled(can_add_point(s_) || picking_);
}

void PointColorPanel::set_picking(bool on) {
    picking_ = on;
    add_->set_on(on);
    if (on) show_note(Str::PointPicking);
    else clear_note();
    refresh();
}

void PointColorPanel::show_note(Str note) {
    note_ = note;
    note_label_->setText(qtr(note));
    note_label_->show();
}

void PointColorPanel::clear_note() { note_label_->hide(); }

bool PointColorPanel::note_shown() const { return !note_label_->isHidden(); }

SliderRow* PointColorPanel::slider(std::string_view id) const {
    for (int k = 0; k < 6; ++k)
        if (kIds[k] == id) return rows_[size_t(k)];
    return nullptr;
}

bool PointColorPanel::dragging() const {
    return std::any_of(rows_.begin(), rows_.end(), [](const SliderRow* r) { return r->held(); });
}

void PointColorPanel::end_drag() {
    for (SliderRow* r : rows_) r->end_drag();
}

void PointColorPanel::commit_edit() {
    for (SliderRow* r : rows_) r->commit_edit();
}

void PointColorPanel::remove(int i) {
    RenderSettings next = s_;
    remove_point(next, i);
    selected_ = clamp_selected(i, next.edit.points.size());   // the next point moved into its place, else the last
    clear_note();
    if (on_change) on_change(next, "edit_point_remove", false, false);
}

void PointColorPanel::slider_changed(int k, double v, bool dragging, bool nudge) {
    if (selected_ < 0) return;
    RenderSettings next = s_;
    set_point_value(next, selected_, kIds[k], v);
    if (on_change) on_change(next, point_step_id(kIds[k], selected_), dragging, nudge);
}

void PointColorPanel::retranslate() {
    add_->setText(qtr(Str::PointAddButton).replace(u'&', QStringLiteral("&&")));
    add_->resize(add_->sizeHint());
    add_->setFixedSize(add_->sizeHint());
    if (note_shown()) note_label_->setText(qtr(note_));
    range_head_->retranslate();
    caption_->retranslate();
    for (SliderRow* r : rows_) r->update();
    restyle();
}

void PointColorPanel::restyle() {
    note_label_->setFont(style::design_font(kSmallFont, QFont::Light));
    QPalette p = note_label_->palette();
    for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive})
        p.setColor(g, QPalette::WindowText, style::colour(style::ui().secondary_text));
    note_label_->setPalette(p);
}

}  // namespace otaru::app
