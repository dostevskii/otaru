#include "app/crop_panel.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kToolH = 28, kGlyphBtn = 28, kGlyphPx = 14;

// A round button with a glyph on a value_box disc; checked (the lock) wears the accent. Dimmed while off or pressed.
class GlyphButton : public QToolButton {
public:
    GlyphButton(style::Glyph g, QWidget* parent) : QToolButton(parent), glyph_(g) {
        setFixedSize(kGlyphBtn, kGlyphBtn);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setOpacity(isEnabled() ? (isDown() ? 0.6 : 1.0) : 0.4);
        p.setPen(Qt::NoPen);
        const bool on = isCheckable() && isChecked();
        p.setBrush(style::colour(on ? kAccent : style::ui().value_box));
        p.drawEllipse(QRectF(rect()));
        const double inset = (kGlyphBtn - kGlyphPx) / 2.0;
        style::draw_glyph(p, glyph_, QRectF(rect()).adjusted(inset, inset, -inset, -inset),
                          style::colour(on ? style::ui().on_selection : style::ui().text));
    }

private:
    style::Glyph glyph_;
};

// The tool button: a capsule full width, the crop glyph and the action's text; checked = the accent.
class ToolButton : public QToolButton {
public:
    explicit ToolButton(QWidget* parent) : QToolButton(parent) {
        setFixedHeight(kToolH);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setOpacity(isEnabled() ? (isDown() ? 0.6 : 1.0) : 0.4);
        p.setPen(Qt::NoPen);
        const bool on = isChecked();
        const QColor ink = style::colour(on ? style::ui().on_selection : style::ui().text);
        p.setBrush(style::colour(on ? kAccent : style::ui().value_box));
        const QRectF r(rect());
        p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
        style::draw_glyph(p, style::Glyph::Crop, QRectF(r.left() + 14, (r.height() - kGlyphPx) / 2, kGlyphPx, kGlyphPx), ink);
        p.setPen(ink);
        p.setFont(style::design_font(kPanelFont, QFont::Normal));
        p.drawText(r.adjusted(14 + kGlyphPx + 8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, QString(text()).replace(QStringLiteral("&&"), QStringLiteral("&")));
    }
};

QLineEdit* number_box(QWidget* parent) {
    auto* e = new QLineEdit(parent);
    e->setFixedHeight(kRowPitch);
    e->setMaxLength(7);
    return e;
}

}  // namespace

CropPanel::CropPanel(QWidget* parent) : QWidget(parent) {
    column_ = new QVBoxLayout(this);
    column_->setContentsMargins(0, 0, 0, 0);   // the Angle row is a slider row of the panel: full width; the other rows keep the panel's pads
    column_->setSpacing(7);
    const auto pads = [](QHBoxLayout* h, int extra_left = 0) { h->setContentsMargins(kPanelPad + extra_left, 0, kBoxRight + kBoxTextPad, 0); };
    tool_ = new ToolButton(this);
    tool_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* tool_row = new QHBoxLayout;
    pads(tool_row);
    tool_row->addWidget(tool_);
    column_->addLayout(tool_row);
    auto* aspect_row = new QHBoxLayout;
    pads(aspect_row);
    aspect_row->setSpacing(kNameGap);
    auto* label = new QLabel(this);
    label->setObjectName("crop_aspect_label");
    label->setFixedWidth(kNameColumn);
    label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    aspect_ = new ChoiceBox(this);
    aspect_->setFixedHeight(kRowPitch);
    aspect_->setMinimumContentsLength(4);
    aspect_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    for (int i = 0; i < 8; ++i) aspect_->addItem(QString());
    lock_ = new GlyphButton(style::Glyph::Lock, this);
    lock_->setCheckable(true);
    swap_ = new GlyphButton(style::Glyph::Swap, this);
    aspect_row->addWidget(label);
    aspect_row->addWidget(aspect_, 1);
    aspect_row->addWidget(lock_);
    aspect_row->addWidget(swap_);
    column_->addLayout(aspect_row);
    custom_row_ = new QWidget(this);
    auto* custom = new QHBoxLayout(custom_row_);
    custom->setContentsMargins(kPanelPad + kNameColumn + kNameGap, 0, kBoxRight + kBoxTextPad, 0);
    custom->setSpacing(kNameGap);
    cw_ = number_box(custom_row_);
    ch_ = number_box(custom_row_);
    custom->addWidget(cw_, 1);
    custom->addWidget(new QLabel(QStringLiteral(":"), custom_row_));
    custom->addWidget(ch_, 1);
    custom_row_->hide();
    column_->addWidget(custom_row_);
    connect(aspect_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        custom_row_->setVisible(i == 7);
        if (on_aspect) on_aspect(i);
    });
    connect(lock_, &QToolButton::clicked, this, [this](bool on) {
        if (on_lock) on_lock(on);
    });
    connect(swap_, &QToolButton::clicked, this, [this] {
        if (on_swap) on_swap();
    });
    connect(cw_, &QLineEdit::editingFinished, this, [this] { read_custom(); });
    connect(ch_, &QLineEdit::editingFinished, this, [this] { read_custom(); });
    auto* round = new QHBoxLayout;
    pads(round, kNameColumn + kNameGap);
    round->setSpacing(10);
    const style::Glyph glyphs[4] = {style::Glyph::RotateLeft, style::Glyph::RotateRight, style::Glyph::FlipHorizontal, style::Glyph::FlipVertical};
    for (size_t i = 0; i < 4; ++i) {
        turns_[i] = new GlyphButton(glyphs[i], this);
        round->addWidget(turns_[i]);
    }
    round->addStretch(1);
    column_->addLayout(round);
}

void CropPanel::add_angle(QWidget* angle) {
    angle->setParent(this);
    column_->insertWidget(column_->count() - 1, angle);   // over the round buttons' row (the last item)
}

void CropPanel::set_actions(QAction* tool, const std::array<QAction*, 4>& turns) {
    tool_->setDefaultAction(tool);
    for (size_t i = 0; i < 4; ++i) turns_[i]->setDefaultAction(turns[i]);
    retranslate();
}

void CropPanel::show_aspect(int preset, bool lock, double custom_w, double custom_h) {
    aspect_->setCurrentIndex(std::clamp(preset, 0, 7));
    custom_row_->setVisible(preset == 7);
    lock_->setChecked(lock);
    cw_->setText(QString::number(custom_w));
    ch_->setText(QString::number(custom_h));
}

void CropPanel::read_custom() {
    bool a = false, b = false;
    const double w = cw_->text().toDouble(&a), h = ch_->text().toDouble(&b);
    if (a && b && w >= 0.01 && w <= 100 && h >= 0.01 && h <= 100 && on_custom) on_custom(w, h);
}

void CropPanel::retranslate() {
    if (auto* l = findChild<QLabel*>("crop_aspect_label")) l->setText(qtr(Str::CropAspect));
    for (int i = 0; i < 8; ++i) aspect_->setItemText(i, qtr(Str(int(Str::AspectOriginal) + i)));
    lock_->setToolTip(qtr(Str::CropLockTip));
    swap_->setToolTip(qtr(Str::CropSwapTip));
}

}  // namespace otaru::app
