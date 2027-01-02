// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#include "app/widgets.hpp"

#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QHelpEvent>
#include <QFontMetricsF>
#include <QImage>
#include <QMouseEvent>
#include <QMimeData>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QProxyStyle>
#include <QScrollBar>
#include <QScrollArea>
#include <QStyleOption>
#include <QStyleOptionComboBox>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <unordered_map>
#include <utility>

#include "app/qtr.hpp"
#include "app/theme.hpp"

namespace otaru::app {

using namespace theme;

namespace {

// Buttons.swift:18 (the press) and a top-bar button that is off: the whole button's opacity.
double opacity(const QAbstractButton& b) {
    return !b.isEnabled() ? kBarDisabledOpacity : b.isDown() ? kPressedOpacity : 1;
}

// t in c, centred across r with its cap height centred in r (Latin and Hangul alike sit in the middle). Drawn by the
// font engine like all other text, so it has the same weight: under FreeType (P8-R16) glyphs are greyscale A8 on any
// fill (qfontengine_ft.cpp:824-827, qpaintengine_raster.cpp:2815). Until Task 9 fix round 1 it was filled as a path, to
// keep DirectWrite's ClearType off coloured fills, and read 1.35-1.52x lighter than engine text. p is restored
// (Segmented draws its next pill with the pen it set before its loop).
void draw_label(QPainter& p, const QRectF& r, const QFont& f, const QColor& c, const QString& t) {
    const QFontMetricsF m(f);
    p.save();
    p.setFont(f);
    p.setPen(c);
    p.drawText(QPointF(r.center().x() - m.horizontalAdvance(t) / 2, r.center().y() + m.capHeight() / 2), t);
    p.restore();
}

QString shown(QString button_text) { return button_text.replace(QStringLiteral("&&"), QStringLiteral("&")); }

// P9-R25 fix round 1 (design review minor 3): the focus shown as Fusion shows a check box's, only when the keys moved
// it there (Tab, a shortcut), not after a click.
bool keyboard_focus(const QWidget& w) {
    QStyleOption o;
    o.initFrom(&w);
    return (o.state & QStyle::State_HasFocus) && (o.state & QStyle::State_KeyboardFocusChange);
}

QList<const Card*> visible_cards(const QWidget& backdrop) {   // findChildren<Card*> would need moc
    QList<const Card*> cards;
    for (const QObject* o : backdrop.children())
        if (const auto* c = dynamic_cast<const Card*>(o); c && c->isVisible()) cards.push_back(c);
    return cards;
}

// Shadow ring i (1 … kShadowBlur): the union of the cards' rounded rects, kShadowY down, widened by i px.
QPainterPath ring(const QList<const Card*>& cards, int i) {
    QPainterPath r;
    r.setFillRule(Qt::WindingFill);   // the union: overlapping shadows count once
    for (const Card* c : cards)
        r.addRoundedRect(QRectF(c->geometry()).translated(0, kShadowY).adjusted(-i, -i, i, i), kCardRadius + i,
                         kCardRadius + i);
    return r;
}

// The background under `rings` of the kShadowBlur rings: kShadowEdgeAlpha of the shadow colour under all of them
// (mixed in sRGB, then style::colour, P9-R28).
QColor ground_under(int rings) {
    const double keep = std::pow(1 - kShadowEdgeAlpha, double(rings) / kShadowBlur);   // of the background
    const uint32_t b = style::ui().background, s = style::ui().shadow;
    uint32_t mixed = 0;
    for (const int shift : {16, 8, 0})
        mixed |= uint32_t(std::lround(((b >> shift) & 255u) * keep + ((s >> shift) & 255u) * (1 - keep))) << shift;
    return style::colour(mixed);
}

class OverlayScrollBar : public QProxyStyle {   // overlay_scroll_bar
public:
    explicit OverlayScrollBar(bool strip) : QProxyStyle(QStringLiteral("Fusion")), strip_(strip) {}

    int pixelMetric(PixelMetric m, const QStyleOption* o, const QWidget* w) const override {
        if (m == PM_ScrollBarExtent || m == PM_ScrollView_ScrollBarOverlap) return strip_ ? kStripScrollBar : kScrollBar;
        return QProxyStyle::pixelMetric(m, o, w);
    }
    int styleHint(StyleHint h, const QStyleOption* o, const QWidget* w, QStyleHintReturn* r) const override {
        if (h == SH_ScrollBar_Transient) return 1;
        return QProxyStyle::styleHint(h, o, w, r);
    }
    void drawComplexControl(ComplexControl cc, const QStyleOptionComplex* o, QPainter* p,
                            const QWidget* w) const override {
        if (cc != CC_ScrollBar) return QProxyStyle::drawComplexControl(cc, o, p, w);
        const int bar = strip_ ? kStripScrollBar : kScrollBar, knob_w = strip_ ? kStripScrollKnob : kScrollKnob;
        const double inset = (bar - knob_w) / 2.0;
        const QRectF knob = QRectF(subControlRect(cc, o, SC_ScrollBarSlider, w)).adjusted(inset, inset, -inset, -inset);
        const QVariant own = w ? w->property("mark") : QVariant();   // the grid's, on the surround (ThumbStrip::set_ground)
        const uint32_t mark = own.isValid() ? own.toUInt() : mark_grey(style::current_theme());
        const auto with = [&](double alpha) { return style::colour(mark, alpha); };
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        if (strip_) {   // the groove, full length
            p->setBrush(with(kStripScrollGrooveAlpha));
            p->drawRoundedRect(QRectF(o->rect).adjusted(inset, inset, -inset, -inset), knob_w / 2.0, knob_w / 2.0);
        }
        const bool hot = strip_ && ((o->state & State_Sunken) || (o->state & State_MouseOver)) &&
                         (o->activeSubControls & SC_ScrollBarSlider);
        p->setBrush(with(strip_ ? (hot ? kStripScrollHotAlpha : kStripScrollKnobAlpha) : kScrollKnobAlpha));
        p->drawRoundedRect(knob, knob_w / 2.0, knob_w / 2.0);
        p->restore();
    }

private:
    bool strip_;
};

// The info line's change piece's font, its figures tabular (Task 13 fix round 1, L1): Pretendard's and Inter's
// default figures are proportional, so its value would move the pieces after it at every drag frame. Both have tnum
// (Pretendard JP's figures only by tnum too); HarfBuzz applies it under the FreeType engine too. The other pieces
// keep the default figures: their values do not change while developing, and tabular ones space "1" loosely.
QFont figures_font() {
    QFont f = style::font(kInfoFont);
    f.setFeature(QFont::Tag("tnum"), 1);
    return f;
}

// P15-R9: the vectorscope's picture is made this many px square whatever the plot (scaled, smoothed, into the box); a target
// box's side and the alpha of its border.
constexpr int kVecPicture = kScopePlotMax;
constexpr double kVecTarget = 9, kVecTargetAlpha = 0.6;

// The waveform's plot for a histogram plot of `plot`: its footer is as high as the head, so the card keeps its height
// (kScopeWavePlot at kScopePlot; P8-R30, F56).
constexpr int wave_plot(int plot) { return plot + kScopeFooter - kScopeWaveFooter; }
static_assert(wave_plot(kScopePlot) == kScopeWavePlot);

}  // namespace

void overlay_scroll_bar(QAbstractScrollArea* area) {
    auto* overlay = new OverlayScrollBar(false);
    overlay->setParent(area);   // QWidget::setStyle does not own it; the bar keeps a QPointer to it
    area->verticalScrollBar()->setStyle(overlay);
}

void overlay_scroll_bar(QScrollBar* bar, bool strip) {
    auto* overlay = new OverlayScrollBar(strip);
    overlay->setParent(bar);
    bar->setStyle(overlay);
}

Rule::Rule(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

void Rule::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(style::snapped(p, QRectF(0, 0, width(), 1 / p.deviceTransform().m11())),
               style::colour(style::ui().rule));
}

SplitGrip::SplitGrip(QWidget* rule) : QWidget(rule->parentWidget()), rule_(rule) {
    setMouseTracking(true);
    rule_->installEventFilter(this);   // its Move / Resize / Show / Hide
    place();
}

void SplitGrip::place() {
    setGeometry(rule_->x(), rule_->y() - kGripReach, rule_->width(), rule_->height() + 2 * kGripReach);
    setVisible(rule_->isVisibleTo(parentWidget()));
    raise();
}

bool SplitGrip::eventFilter(QObject* o, QEvent* e) {
    if (o == rule_ && (e->type() == QEvent::Move || e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::Hide)) place();
    return QWidget::eventFilter(o, e);
}

void SplitGrip::enterEvent(QEnterEvent* e) {
    if (is_active()) setCursor(Qt::SplitVCursor);
    else unsetCursor();
    QWidget::enterEvent(e);
}

void SplitGrip::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !is_active() || !height_now) return e->ignore();   // the widget behind it, if any, gets it
    dragging_ = true;
    moved_ = false;
    press_y_ = int(std::lround(e->globalPosition().y()));
    press_h_ = height_now();
    e->accept();
}

void SplitGrip::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_) {   // the cursor follows the section's fold
        if (is_active()) setCursor(Qt::SplitVCursor);
        else unsetCursor();
        return;
    }
    moved_ = true;
    if (set_height) set_height(press_h_ + int(std::lround(e->globalPosition().y())) - press_y_);
    e->accept();
}

void SplitGrip::mouseReleaseEvent(QMouseEvent* e) {
    if (!dragging_ || e->button() != Qt::LeftButton) return;
    dragging_ = false;
    if (moved_ && on_done) on_done();
    e->accept();
}

Card::Card(QWidget* parent) : QWidget(parent) {}

void Card::paintEvent(QPaintEvent*) {
    QPainter p(this);
    style::paint_card(p, rect());
}

Backdrop::Backdrop(QWidget* parent) : QWidget(parent) {}

void Backdrop::paintEvent(QPaintEvent* e) {
    const QList<const Card*> cards = visible_cards(*this);
    // A repaint inside a card away from its corners (a slider row while dragging): the card covers every pixel.
    for (const Card* c : cards)
        if (c->geometry().adjusted(kCardRadius, kCardRadius, -kCardRadius, -kCardRadius).contains(e->rect())) return;
    QPainter p(this);
    p.fillRect(rect(), style::colour(style::ui().background));
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = kShadowBlur; i >= 1; --i)   // the widest first; inside ring i a point is in kShadowBlur + 1 - i rings
        p.fillPath(ring(cards, i), ground_under(kShadowBlur + 1 - i));
}

QColor Backdrop::ground(QPointF p) const {
    const QList<const Card*> cards = visible_cards(*this);
    int rings = 0;
    for (int i = 1; i <= kShadowBlur; ++i) rings += ring(cards, i).contains(p) ? 1 : 0;
    return ground_under(rings);
}

RoundButton::RoundButton(QAction* a, style::Glyph checked_or_plain, style::Glyph unchecked, QWidget* parent)
    : QToolButton(parent), checked_or_plain_(checked_or_plain), unchecked_(unchecked) {
    setDefaultAction(a);
    setFixedSize(kRoundButton, kRoundButton);
    setFocusPolicy(Qt::NoFocus);
}

void RoundButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(opacity(*this));
    p.setPen(Qt::NoPen);
    // The Without Film button (P-N5) on: filled with the accent, its glyph in the contrasting colour; off as Undo and Redo
    const bool on = (checked_or_plain_ == style::Glyph::WithoutFilm || checked_or_plain_ == style::Glyph::Crop || checked_or_plain_ == style::Glyph::Negative || checked_or_plain_ == style::Glyph::Mask) && isChecked();
    p.setBrush(style::colour(on ? kAccent : style::ui().card));
    p.drawEllipse(QRectF(rect()));
    const double inset = (kRoundButton - kRoundGlyph) / 2.0;
    style::draw_glyph(p, isCheckable() && !isChecked() ? unchecked_ : checked_or_plain_,
                      QRectF(rect()).adjusted(inset, inset, -inset, -inset),
                      style::colour(on ? style::ui().on_selection : style::ui().text));
}

PillButton::PillButton(QAction* a, QWidget* parent) : QToolButton(parent) {
    setDefaultAction(a);
    setFixedSize(kExportWidth, kRoundButton);
    setFocusPolicy(Qt::NoFocus);
}

void PillButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(opacity(*this));
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(kAccent));
    const QRectF r(rect());
    p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    draw_label(p, r, style::font(kExportFont, QFont::DemiBold), style::colour(style::ui().on_selection), text());
}

WideButton::WideButton(QAction* a, QWidget* parent) : QToolButton(parent) {
    setDefaultAction(a);
    setFixedHeight(kRoundButton);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::NoFocus);
}

void WideButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(opacity(*this));
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(style::ui().card));
    const QRectF r(rect());
    p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    draw_label(p, r, style::font(kExportFont), style::colour(style::ui().text), defaultAction()->iconText());
}

ModeSwitch::ModeSwitch(QAction* library, QAction* develop, QWidget* parent)
    : QWidget(parent), actions_{library, develop} {
    setFixedSize(kModeWidth, kModeTrack);
    for (QAction* a : actions_) connect(a, &QAction::changed, this, [this] { update(); });   // checked or text
}

QRectF ModeSwitch::cell(int i) const { return QRectF(i * width() / 2.0, 0, width() / 2.0, height()); }

QString ModeSwitch::text(int i) const { return actions_[size_t(i)]->iconText(); }

QFont ModeSwitch::text_font() const { return style::design_font(kModeFont, QFont::Normal); }

void ModeSwitch::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(u.mode_track));
    // On whole device px (fix round 1, review I1: a widget on half a device px clipped its first row or column whole
    // and half covered its last); the pill and the words from the track as drawn.
    const QRectF track = style::snapped(p, QRectF(rect()));
    p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    const int on = actions_[0]->isChecked() ? 0 : 1;   // Library's: Develop's own is off while its middle card shows the grid or Compare
    const QRectF pill(on ? track.right() - kModePillEnd - kModePillWidth : track.left() + kModePillEnd,
                      track.center().y() - kModePill / 2, kModePillWidth, kModePill);
    p.setBrush(style::colour(u.mode_pill));
    p.drawRoundedRect(pill, kModePill / 2, kModePill / 2);
    const double rest_left = on ? track.left() + kModePillEnd : pill.right(),
                 rest_right = on ? pill.left() : track.right() - kModePillEnd;
    const QRectF rest(QPointF(rest_left, track.top()), QPointF(rest_right, track.bottom()));
    draw_label(p, pill, text_font(), style::colour(u.mode_on), text(on));
    draw_label(p, rest, text_font(), style::colour(u.mode_off), text(1 - on));
}

void ModeSwitch::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    for (int i = 0; i < 2; ++i)
        if (cell(i).contains(e->position())) actions_[size_t(i)]->trigger();
}

// "R 255": the letter, a space, three figures
static int readout_column() { return int(std::ceil(QFontMetricsF(style::mono_font(kRgbFont)).horizontalAdvance(QStringLiteral("R 255")))); }

RgbReadout::RgbReadout(QWidget* parent) : QWidget(parent) { setFixedSize(3 * readout_column() + 2 * kRgbGap, kModeTrack); }

void RgbReadout::set_value(const std::optional<std::array<int, 3>>& v) {
    if (v == value_) return;
    value_ = v;
    update();
}

void RgbReadout::paintEvent(QPaintEvent*) {
    if (!value_) return;
    QPainter p(this);
    const QFont f = style::mono_font(kRgbFont);
    const QFontMetricsF m(f);
    p.setFont(f);
    const uint32_t colours[] = {kScopeRed, kScopeGreen, kScopeBlue};
    const double y = height() / 2.0 + m.capHeight() / 2, column = readout_column();
    for (int c = 0; c < 3; ++c) {
        const double x = c * (column + kRgbGap);
        const QString n = QString::number((*value_)[size_t(c)]);
        p.setPen(style::colour(colours[c]));
        p.drawText(QPointF(x, y), QString(QLatin1Char("RGB"[c])));
        p.setPen(style::colour(style::ui().text));
        p.drawText(QPointF(x + column - m.horizontalAdvance(n), y), n);
    }
}

TopBar::TopBar(QWidget* parent) : Card(parent) { setFixedHeight(kTopBarHeight); }

void TopBar::set_parts(std::vector<QWidget*> left, QWidget* centre, std::vector<QWidget*> right,
                       std::vector<int> right_gaps) {
    left_ = std::move(left);
    centre_ = centre;
    right_ = std::move(right);
    right_gaps_ = std::move(right_gaps);
    lay_out();
}

void TopBar::resizeEvent(QResizeEvent*) { lay_out(); }

void TopBar::lay_out() {
    const auto place = [this](QWidget* w, int x) { w->move(x, (height() - w->height()) / 2); };
    int x = kTopBarPad;
    for (QWidget* w : left_) {
        place(w, x);
        x += w->width() + kTopBarSpacing;
    }
    if (centre_) place(centre_, (width() - centre_->width()) / 2);
    x = width() - kTopBarPad;
    for (size_t i = right_.size(); i-- > 0;) {
        x -= right_[i]->width();
        place(right_[i], x);
        if (i > 0) x -= right_gaps_[i - 1];
    }
}

SectionHeader::SectionHeader(Str title, QWidget* parent, bool figma)
    : QToolButton(parent), title_(title), figma_(figma), trailing_(kHeaderPad) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(figma ? kSectionHead : kHeaderHeight);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);   // repainted as the mouse comes and goes
    retranslate();
}

void SectionHeader::set_open(bool open) {
    open_ = open;
    update();
}

void SectionHeader::folds(QWidget* body) {
    connect(this, &QToolButton::clicked, body, [this, body] {
        const bool open = body->isHidden();
        body->setVisible(open);
        set_open(open);
    });
}

void SectionHeader::retranslate() { setText((text_.isEmpty() ? qtr(title_) : text_).replace(u'&', QStringLiteral("&&"))); }

void SectionHeader::set_title_text(const QString& text) {
    text_ = text;
    retranslate();
    update();
}

double SectionHeader::title_room() const {
    if (figma_)   // to the ↺ or the switch, else to the inner right end
        return (reset_ ? reset_->x() : switch_ ? switch_->x() : width() - kBoxRight - kBoxTextPad) - (kPanelPad + kFoldWidth + kFoldTitleGap);
    return width() - (kHeaderPad + kHeaderChevronFrame + kHeaderSpacing) - trailing_;
}

QFont SectionHeader::title_font() const {
    return figma_ ? style::design_font(kPanelTitleFont, QFont::Normal) : style::font(kTitleFont);
}

void SectionHeader::set_switch(QWidget* s) {
    switch_ = s;
    s->setParent(this);
    s->resize(s->sizeHint().width(), height());   // fix round 1 (review minor 4): a press 1-2 px off is still its
    place_switch();
    s->show();
}

void SectionHeader::set_reset(QWidget* r) {
    reset_ = r;
    r->setParent(this);
    r->resize(r->sizeHint().width(), height());
    place_switch();
    r->show();
}

void SectionHeader::place_switch() {
    int right = width() - kBoxRight - kBoxTextPad;
    if (switch_) {
        switch_->move(right - switch_->width(), (height() - switch_->height()) / 2);
        right = switch_->x();
    }
    if (reset_) reset_->move(right - reset_->width(), (height() - reset_->height()) / 2);
}

void SectionHeader::resizeEvent(QResizeEvent* e) {
    QToolButton::resizeEvent(e);
    place_switch();
}

void SectionHeader::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    if (underMouse()) p.fillRect(rect(), style::colour(u.card, kHeaderHoverAlpha));
    double x = kPanelPad + kFoldWidth + kFoldTitleGap;
    if (figma_) {
        style::draw_fold(p, QPointF(kPanelPad + kFoldWidth / 2, height() / 2.0), open_, style::colour(u.fold));
    } else {
        const QRectF box(kHeaderPad + (kHeaderChevronFrame - kHeaderChevron) / 2.0, (height() - kHeaderChevron) / 2.0,
                         kHeaderChevron, kHeaderChevron);
        p.save();
        if (open_) {   // chevron.right turned down
            p.translate(box.center());
            p.rotate(90);
            p.translate(-box.center());
        }
        style::draw_glyph(p, style::Glyph::Chevron, box, style::colour(u.dim));
        p.restore();
        x = kHeaderPad + kHeaderChevronFrame + kHeaderSpacing;
    }
    const QFont f = title_font();   // P8-R26: level 1, Regular (P8-R36); P9-R25: the Figma's in the right panel
    const QFontMetricsF m(f);
    p.setFont(f);
    p.setPen(style::colour(!open_ ? u.secondary_text : figma_ ? u.title : u.text));
    p.drawText(QPointF(x, height() / 2.0 + m.capHeight() / 2), m.elidedText(text_.isEmpty() ? qtr(title_) : text_, Qt::ElideRight, title_room()));
}

Chip::Chip(QWidget* parent) : QToolButton(parent) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFocusPolicy(Qt::NoFocus);
}

void Chip::set_on(bool on) {
    if (on == on_) return;
    on_ = on;
    update();
}

void Chip::set_rest(bool rest) {
    if (rest == rest_) return;
    rest_ = rest;
    update();
}

QFont Chip::text_font() const { return style::design_font(kSmallFont, QFont::Light); }

QSize Chip::sizeHint() const {
    const QFontMetricsF m(text_font());
    return {int(std::ceil(m.horizontalAdvance(shown(text())))) + 2 * kChipPad, kChipHeight};
}

void Chip::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(!isEnabled() ? kDisabledOpacity : isDown() ? kPressedOpacity : 1);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(on_ ? u.selection : u.control));
    const QRectF r = style::snapped(p, QRectF(rect()));   // fix round 1 (review I1), as ModeSwitch's track
    p.drawRoundedRect(r, kChipRadius, kChipRadius);
    draw_label(p, r, text_font(), style::colour(on_ ? u.on_selection : u.name), shown(text()));
    if (rest_) {
        const double px = 1 / p.deviceTransform().m11();
        p.fillRect(style::snapped(p, QRectF(r.center().x() - 3, r.bottom() - 3 - px, 6, px)),
                   style::colour(on_ ? u.on_selection : u.name, kRestAlpha));
    }
}

DropperButton::DropperButton(QWidget* parent) : QToolButton(parent) {
    setFixedSize(kChipHeight, kChipHeight);
    setFocusPolicy(Qt::NoFocus);
}

void DropperButton::set_on(bool on) {
    if (on == on_) return;
    on_ = on;
    update();
}

void DropperButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(!isEnabled() ? kDisabledOpacity : isDown() ? kPressedOpacity : 1);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(on_ ? u.selection : u.control));
    const QRectF r = style::snapped(p, QRectF(rect()));
    p.drawRoundedRect(r, kChipRadius, kChipRadius);
    // the pipette lies along +x, then turns 135 degrees: bulb at the top right, tip at the bottom left
    const QColor ink = style::colour(on_ ? u.on_selection : u.name);
    p.translate(r.center());
    p.rotate(135);
    p.scale(1.05, 1.05);
    p.setBrush(ink);
    p.drawRoundedRect(QRectF(-6.2, -2.3, 3, 4.6), 1.4, 1.4);   // the bulb
    p.drawRect(QRectF(-3.4, -2.9, 1.1, 5.8));                  // the collar
    p.drawPolygon(QPolygonF{{-2.3, -1.1}, {2.6, -1.1}, {5.6, -0.3}, {5.6, 0.3}, {2.6, 1.1}, {-2.3, 1.1}});   // the glass, narrowing to the tip
}

Switch::Switch(bool show_label, QWidget* parent) : QCheckBox(parent), label_(show_label) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize Switch::sizeHint() const {
    if (!label_) return {int(std::ceil(kSwitchWidth)), int(std::ceil(kSwitchHeight))};
    const QFontMetricsF m(font());
    return {int(std::ceil(kSwitchWidth + kSwitchLabelGap + m.horizontalAdvance(shown(text())))),
            int(std::ceil(std::max(kSwitchHeight, m.height())))};
}

bool Switch::hitButton(const QPoint& pos) const { return rect().contains(pos); }

void Switch::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(!isEnabled() ? kDisabledOpacity : isDown() ? kPressedOpacity : 1);
    p.setPen(Qt::NoPen);
    const bool on = isChecked();
    // On whole device px (fix round 1, review I1: a capsule as high as its widget, on half a device px, lost a row).
    const QRectF track = style::snapped(p, QRectF(0, (height() - kSwitchHeight) / 2, kSwitchWidth, kSwitchHeight));
    const double r = track.height() / 2, px = keyboard_focus(*this) ? 1 / p.deviceTransform().m11() : 0;
    if (px > 0) {   // the keyboard focus: its outer device px in selection_frame
        p.setBrush(style::colour(style::ui().selection_frame));
        p.drawRoundedRect(track, r, r);
    }
    p.setBrush(style::colour(on ? kSwitchOn : kSwitchOff));
    p.drawRoundedRect(track.adjusted(px, px, -px, -px), r - px, r - px);
    p.setBrush(style::colour(on ? kSwitchOnKnob : kSwitchOffKnob));
    const double knob_x = on ? track.right() - kSwitchKnobEnd - kSwitchKnob : track.left() + kSwitchKnobEnd;
    p.drawEllipse(QRectF(knob_x, track.center().y() - kSwitchKnob / 2, kSwitchKnob, kSwitchKnob));
    if (!label_) return;
    const QFontMetricsF m(font());
    p.setFont(font());
    p.setPen(palette().color(QPalette::Active, QPalette::WindowText));
    p.drawText(QPointF(kSwitchWidth + kSwitchLabelGap, height() / 2.0 + m.capHeight() / 2), shown(text()));
}

ChoiceBox::ChoiceBox(QWidget* parent) : QComboBox(parent) { setFixedHeight(int(std::ceil(kComboHeight))); }

QFont ChoiceBox::text_font() const { return style::design_font(text_px_, QFont::Light); }

void ChoiceBox::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    QStyleOptionComboBox o;
    initStyleOption(&o);
    // Fix round 1 (review minor 3), today's rules on the new box: pressed (its list open or its arrow held)
    // kPressedOpacity; the keyboard focus an edge of one device px in selection_frame.
    p.setOpacity(!isEnabled() ? kDisabledOpacity : o.state & (QStyle::State_On | QStyle::State_Sunken) ? kPressedOpacity
                                                                                                         : 1);
    const double box_h = fill_ ? double(height()) : kComboHeight;
    const QRectF box = style::snapped(p, QRectF(0, (height() - box_h) / 2, width(), box_h));
    const double px = keyboard_focus(*this) ? 1 / p.deviceTransform().m11() : 0;
    if (px > 0) p.fillRect(box, style::colour(u.selection_frame));
    p.fillRect(box.adjusted(px, px, -px, -px), style::colour(u.control));
    const QColor ink = style::colour(u.value);
    const double ax = box.right() - kComboArrowEnd - kComboArrowW, ay = box.center().y() - kComboArrowH / 2;
    QPainterPath arrow(QPointF(ax, ay));
    arrow.lineTo(ax + kComboArrowW, ay);
    arrow.lineTo(ax + kComboArrowW / 2, ay + kComboArrowH);
    arrow.closeSubpath();
    p.setRenderHint(QPainter::Antialiasing);
    p.fillPath(arrow, ink);
    const QFont f = text_font();
    const QFontMetricsF m(f);
    const double x = box.left() + kComboTextPad;
    p.setFont(f);
    p.setPen(ink);
    p.drawText(QPointF(x, box.center().y() + m.capHeight() / 2),
               m.elidedText(currentIndex() < 0 ? placeholderText() : currentText(), Qt::ElideRight,
                            ax - kComboTextPad - x));
}

FieldEdit::FieldEdit(QWidget* parent) : QLineEdit(parent) {
    setFrame(false);
    setFont(style::font(kRowFont));
    setTextMargins(6, 0, 6, 0);
    setFixedHeight(kRowHeight - 2);
    QPalette p = palette();
    p.setColor(QPalette::Base, Qt::transparent);   // the box is drawn below, the base paints nothing over it
    setPalette(p);
}

void FieldEdit::paintEvent(QPaintEvent* e) {
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const theme::Colours& u = style::ui();
        if (isReadOnly()) p.setOpacity(kDisabledOpacity);
        p.setPen(QPen(style::colour(hasFocus() && !isReadOnly() ? u.selection : strong_ ? u.faint : u.value_edge), 1));
        p.setBrush(style::colour(u.value_box));
        p.drawRoundedRect(style::snapped(p, QRectF(rect())).adjusted(0.5, 0.5, -0.5, -0.5), kValueRadius, kValueRadius);
    }
    QLineEdit::paintEvent(e);
}

void PresetScroll::set_wish(int height) {
    wish_ = height;
    setMaximumHeight(height);
    updateGeometry();
}

QSize PresetScroll::minimumSizeHint() const { return {0, std::min(wish_, kRowHeight)}; }

PresetList::PresetList(QWidget* parent) : QWidget(parent) {
    setFixedHeight(kRowHeight);
    setMouseTracking(true);
    setAcceptDrops(true);   // accepts_drop decides; unset, nothing is wanted
}

void PresetList::set_rows(std::vector<Row> rows) {
    rows_ = std::move(rows);
    hover_ = -1;
    drop_ = -1;
    pressed_ = gap_ = -1;   // a press on a row of the old list is over
    setFixedHeight(int(std::max<size_t>(rows_.size(), 1)) * kRowHeight);   // an empty list is one row: "No presets"
    update();
}

void PresetList::set_current(std::string id) {
    current_ = std::move(id);
    update();
}

QRectF PresetList::row(size_t i) const { return {0, double(i) * kRowHeight, double(width()), double(kRowHeight)}; }

int PresetList::row_at_y(double y) const {
    const double k = std::floor(y / kRowHeight);
    return k < 0 || k >= double(rows_.size()) ? -1 : int(k);
}

void PresetList::paintEvent(QPaintEvent* e) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    const QFont f = style::font(kRowFont);
    const QFontMetricsF m(f);
    p.setFont(f);
    const auto draw = [&](const QRectF& r, const QString& text, uint32_t colour, bool smart = false, int rating = 0, bool note = false) {
        double right = width() - kRowIndent;   // the stars from the right end, then the memo's sheet; the name ends before them
        if (rating > 0 || note) {
            p.save();
            p.setRenderHint(QPainter::Antialiasing);
            for (int k = 0; k < rating; ++k) {
                right -= kInfoStar;
                p.fillPath(star_path(QPointF(right + kInfoStar / 2.0, r.center().y()), kInfoStar / 2.0), style::colour(colour));
                right -= kInfoStarGap;
            }
            if (note) {
                constexpr double kSheetW = 7, kSheetH = 9;
                right -= kSheetW + (rating > 0 ? 3 : 0);
                const QRectF sheet = style::snapped(p, QRectF(right, r.center().y() - kSheetH / 2, kSheetW, kSheetH));
                p.setPen(QPen(style::colour(colour), 1));
                p.drawRect(sheet.adjusted(0.5, 0.5, -0.5, -0.5));
                for (const double y : {3.0, 5.0}) p.fillRect(QRectF(sheet.left() + 2, sheet.top() + y, sheet.width() - 4, 1), style::colour(colour));
            }
            p.restore();
            right -= 6;
        }
        const double x = kRowIndent + (smart ? kRowFunnel + kRowFunnelGap : 0);   // plan 26: the funnel takes its place before the name
        const QString t = m.elidedText(text, Qt::ElideRight, std::max(0.0, right - x));
        p.setPen(style::colour(colour));
        p.drawText(style::snapped(p, QRectF(x, r.center().y() + m.capHeight() / 2, 0, 0)).topLeft(), t);
        if (!smart) return;
        const double top = r.center().y() - kRowFunnel / 2.0, left = kRowIndent;   // a funnel in the name's colour: a flat top, a stem
        QPainterPath funnel;
        funnel.moveTo(left, top + 1);
        funnel.lineTo(left + kRowFunnel, top + 1);
        funnel.lineTo(left + 6, top + 5.5);
        funnel.lineTo(left + 6, top + kRowFunnel);
        funnel.lineTo(left + 4, top + 8.5);
        funnel.lineTo(left + 4, top + 5.5);
        funnel.closeSubpath();
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        p.fillPath(funnel, style::colour(colour));
        p.restore();
    };
    if (rows_.empty()) return draw(row(0), qtr(Str::PresetsNone), u.dim);
    for (size_t k = 0; k < rows_.size(); ++k) {
        const QRectF r = row(k);
        if (!r.intersects(e->rect())) continue;
        if (int(k) == drop_ || (gap_ >= 0 && int(k) == pressed_)) p.fillRect(r, style::colour(u.selection, 0.18));   // a wanted drag is over it, or it is dragged
        draw(r, QString::fromStdWString(rows_[k].name), int(k) == hover_ || int(k) == drop_ || rows_[k].id == current_ ? u.text : u.secondary_text,
             rows_[k].smart, rows_[k].rating, !rows_[k].note.empty());
    }
    if (gap_ >= 0) p.fillRect(QRectF(kRowIndent / 2.0, std::clamp(gap_ * kRowHeight - 1, 0, height() - 2), width() - kRowIndent, 2), style::colour(u.selection));
}

void PresetList::drag_over(QDropEvent* e) {
    int k = accepts_drop ? row_at_y(e->position().y()) : -1;
    if (k >= 0 && !accepts_drop(rows_[size_t(k)].id, e->mimeData())) k = -1;   // a row that would ignore the drop does not light up
    if (k != drop_) {
        drop_ = k;
        update();
    }
    e->setAccepted(k >= 0);
}

void PresetList::dragEnterEvent(QDragEnterEvent* e) { drag_over(e); }
void PresetList::dragMoveEvent(QDragMoveEvent* e) { drag_over(e); }

void PresetList::dragLeaveEvent(QDragLeaveEvent*) {
    drop_ = -1;
    update();
}

void PresetList::dropEvent(QDropEvent* e) {
    drag_over(e);
    const int k = drop_;
    drop_ = -1;
    update();
    if (k < 0) return;
    e->acceptProposedAction();
    if (on_drop) on_drop(rows_[size_t(k)].id, e->mimeData());
}

bool PresetList::event(QEvent* e) {
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);
    const auto* h = static_cast<QHelpEvent*>(e);
    const int k = row_at_y(h->pos().y());
    if (k < 0 || rows_[size_t(k)].note.empty()) QToolTip::hideText();
    else   // escaped: the memo is the user's plain text, its lines kept
        QToolTip::showText(h->globalPos(), QStringLiteral("<p style='white-space:pre-wrap'>%1</p>").arg(QString::fromStdWString(rows_[size_t(k)].note).toHtmlEscaped()),
                           this, row(size_t(k)).toRect());
    return true;
}

void PresetList::mousePressEvent(QMouseEvent* e) {
    pressed_ = gap_ = -1;   // another button ends a drag, nothing moved
    update();
    const int k = row_at_y(e->position().y());
    if (k < 0) return;
    if (e->button() == Qt::LeftButton && on_move) {   // applied at the let-go, unless it becomes a drag
        pressed_ = k;
        press_y_ = e->globalPosition().y();
    } else if (e->button() == Qt::LeftButton && on_apply) on_apply(rows_[size_t(k)].id);
    else if (e->button() == Qt::RightButton && on_context) on_context(rows_[size_t(k)].id, e->globalPosition().toPoint());
}

void PresetList::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || pressed_ < 0) return;
    const int from = std::exchange(pressed_, -1), gap = std::exchange(gap_, -1);
    update();
    const std::string id = rows_[size_t(from)].id;   // the list is made anew by what follows
    if (gap < 0) {
        if (on_apply && rect().contains(e->position().toPoint()) && row_at_y(e->position().y()) == from) on_apply(id);
        return;
    }
    const int to = gap > from ? gap - 1 : gap;
    if (to != from) on_move(id, size_t(to));
}

void PresetList::set_hover(int k) {
    if (k == hover_) return;
    hover_ = k;
    update();
    if (on_hover) on_hover(k < 0 ? std::string() : rows_[size_t(k)].id);
}

void PresetList::mouseMoveEvent(QMouseEvent* e) {
    if (pressed_ >= 0 && !(e->buttons() & Qt::LeftButton)) {   // its let-go was lost
        pressed_ = gap_ = -1;
        update();
    }
    if (pressed_ >= 0 && (gap_ >= 0 || std::abs(e->globalPosition().y() - press_y_) >= QApplication::startDragDistance())) {
        set_hover(-1);   // no preview while a row is dragged
        const double y = std::clamp(e->position().y(), 0.0, double(height()));
        gap_ = std::clamp(int(std::lround(y / kRowHeight)), 0, int(rows_.size()));
        update();
        for (QWidget* w = parentWidget(); w; w = w->parentWidget())   // at the section's edge the list scrolls on
            if (auto* scroll = qobject_cast<QScrollArea*>(w)) {
                scroll->ensureVisible(0, int(y), 0, kRowHeight);
                break;
            }
        return;
    }
    set_hover(row_at_y(e->position().y()));
}

void PresetList::moveEvent(QMoveEvent*) {
    if (hover_ >= 0) set_hover(underMouse() ? row_at_y(mapFromGlobal(QCursor::pos()).y()) : -1);
}

void PresetList::leaveEvent(QEvent*) { set_hover(-1); }

HistoryList::HistoryList(QWidget* parent) : QWidget(parent) { setFixedHeight(0); }

void HistoryList::set_rows(std::vector<std::wstring> rows, size_t current) {
    rows_ = std::move(rows);
    current_ = current;
    setFixedHeight(int(rows_.size()) * kRowHeight);
    update();
}

QRectF HistoryList::row(size_t position) const {
    return {0, double(rows_.size() - 1 - position) * kRowHeight, double(width()), double(kRowHeight)};
}

QPointF HistoryList::row_centre(size_t position) const { return row(position).center(); }

void HistoryList::paintEvent(QPaintEvent* e) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    const QFont f = style::font(kRowFont);   // every row Regular, the current one too (P8-R36)
    const QFontMetricsF m(f);
    p.setFont(f);
    for (size_t k = 0; k < rows_.size(); ++k) {
        const QRectF r = row(k);
        if (!r.intersects(e->rect())) continue;   // 1,001 rows at most: only the ones shown are drawn
        const QString t = m.elidedText(QString::fromStdWString(rows_[k]), Qt::ElideRight, width() - 2.0 * kRowIndent);
        const QPointF at = style::snapped(p, QRectF(kRowIndent, r.center().y() + m.capHeight() / 2, 0, 0)).topLeft();
        if (k != current_) {
            p.setPen(style::colour(k > current_ ? u.dim : u.secondary_text));
            p.drawText(at, t);
            continue;
        }
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(u.selection));
        p.drawRoundedRect(style::snapped(p, r.adjusted(kRowPillInset, 0, -kRowPillInset, 0)), kRowPillRadius,
                          kRowPillRadius);
        p.setPen(style::colour(u.on_selection));
        p.drawText(at, t);
    }
}

void HistoryList::mousePressEvent(QMouseEvent* e) {
    const double from_top = std::floor(e->position().y() / kRowHeight);
    if (e->button() != Qt::LeftButton || !on_jump || from_top < 0 || from_top >= double(rows_.size())) return;
    on_jump(rows_.size() - 1 - size_t(from_top));
    // After the jump (its commit first): the keys are the list's, which takes none, so no slider row keeps them and an
    // arrow cannot nudge it into a step that drops the rows above (fix round 2).
    setFocus(Qt::MouseFocusReason);
}

Segmented::Segmented(std::vector<Str> options, bool small, QWidget* parent, bool fit)
    : QWidget(parent), options_(std::move(options)), small_(small), fit_(fit) {
    retranslate();
}

QFont Segmented::font() const { return style::font(small_ ? kSegSmallFont : kSegFont); }   // Regular (P8-R36)

void Segmented::set_current(int i) {
    current_ = i;
    update();
}

QRectF Segmented::cell(int i) const {
    if (fit_) {
        double x = 0;
        for (int j = 0; j < i; ++j) x += cell_width(j);
        return {x, 0, double(cell_width(i)), double(height())};
    }
    const double w = double(width()) / double(options_.size());
    return {i * w, 0, w, double(height())};
}

int Segmented::cell_width(int i) const {
    return int(std::ceil(QFontMetricsF(font()).horizontalAdvance(text(i)) + 2 * kSegPad));
}

QString Segmented::text(int i) const { return qtr(options_[size_t(i)]); }

void Segmented::retranslate() {
    const QFontMetricsF m(font());
    double widest = 0;
    for (int i = 0; i < int(options_.size()); ++i) widest = std::max(widest, m.horizontalAdvance(text(i)));
    int total = int(std::ceil(widest + 2 * kSegPad)) * int(options_.size());
    if (fit_) {
        total = 0;
        for (int i = 0; i < int(options_.size()); ++i) total += cell_width(i);
    }
    setFixedSize(total, small_ ? kSegSmallHeight : kSegHeight);
    update();
}

void Segmented::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(u.field));
    const QRectF track(rect());
    p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    for (int i = 0; i < int(options_.size()); ++i) {
        const bool on = i == current_;
        const QRectF c = cell(i);
        if (on) {
            const QRectF pill = c.adjusted(kSegInset, kSegInset, -kSegInset, -kSegInset);
            p.setBrush(style::colour(u.selection));
            p.drawRoundedRect(pill, pill.height() / 2, pill.height() / 2);
        }
        draw_label(p, c, font(), style::colour(on ? u.on_selection : u.secondary_text), text(i));
    }
}

void Segmented::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    for (int i = 0; i < int(options_.size()); ++i)
        if (i != current_ && cell(i).contains(e->position())) {
            set_current(i);
            if (on_select) on_select(i);
            return;
        }
}

void Segmented::mouseReleaseEvent(QMouseEvent* e) { e->accept(); }   // QWidget's would pass it on to the parent

EdgeGrip::EdgeGrip(Qt::CursorShape shape, QWidget* parent) : QWidget(parent) { setCursor(shape); }

// Each handler keeps its event (QWidget's would pass a press or let-go on to the parent). A press while a drag is still
// open (its let-go was lost) ends that drag first, so the owner takes its start again (fix round 1, M1).
void EdgeGrip::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (std::exchange(from_, e->globalPosition()) && on_end) on_end();
}

void EdgeGrip::mouseMoveEvent(QMouseEvent* e) {
    if (from_ && on_drag) on_drag(e->globalPosition() - *from_);
}

void EdgeGrip::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !from_) return;
    from_.reset();
    if (on_end) on_end();
}

ScopeCard::ScopeCard(QWidget* parent)
    : QWidget(parent), kinds_(new Segmented({Str::ScopeHistogram, Str::ScopeWaveform, Str::ScopeVector}, true, this, true)),
      modes_(new Segmented({Str::WaveLuma, Str::WaveRgb, Str::WaveParade}, true, this)),
      scales_(new Segmented({Str::ScaleTenBit, Str::ScalePercent}, true, this)),
      grip_(new EdgeGrip(Qt::SizeVerCursor, this)) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    grip_->on_drag = [this](QPointF d) {   // from the height at the press: the grip moves with the card's bottom
        if (!drag_from_) drag_from_ = shown_plot();
        set_plot_height(*drag_from_ + int(std::lround(d.y())));
        if (on_resize) on_resize();
    };
    grip_->on_end = [this] { drag_from_.reset(); };
    kinds_->on_select = [this](int i) {
        kind_ = ScopeKind(i);
        lay_out();
        refresh_wave();
        if (on_change) on_change();
    };
    modes_->on_select = [this](int i) {
        mode_ = WaveMode(i);
        refresh_wave();
        if (on_change) on_change();
    };
    scales_->on_select = [this](int i) {
        scale_ = WaveScale(i);
        update();
        if (on_change) on_change();
    };
    set_scope(kind_, mode_);
    set_folded(false);
}

void ScopeCard::set_scope(ScopeKind k, WaveMode m) {
    kind_ = k, mode_ = m;
    kinds_->set_current(int(k));
    modes_->set_current(int(m));
    lay_out();
    refresh_wave();
}

void ScopeCard::set_wave_scale(WaveScale s) {
    scale_ = s;
    scales_->set_current(int(s));
    update();
}

std::vector<std::wstring> ScopeCard::scale_labels() const {
    std::vector<std::wstring> words;
    for (const ScaleMark& m : wave_scale_marks(scale_)) words.push_back(std::to_wstring(m.label));
    return words;
}

void ScopeCard::set_data(const ScopeData& d) {
    data_ = d;
    refresh_wave();
}

void ScopeCard::refresh_wave() {
    wave_ = QImage();
    const bool wave = kind_ == ScopeKind::Waveform, vec = kind_ == ScopeKind::Vector;
    if ((wave || vec) && shows(data_)) {
        std::vector<uint32_t> px = wave ? waveform_pixels(data_, mode_) : vector_image(data_, kVecPicture);
        if (style::ui_converts()) {   // P9-R28: each pixel, its colours summed in sRGB, converted once
            std::unordered_map<uint32_t, uint32_t> done;   // most pixels share a few values (kWaveGround's above all)
            for (uint32_t& v : px) {
                const auto [it, added] = done.try_emplace(v);
                if (added) it->second = style::colour(v & 0xFFFFFFu).rgb();
                v = it->second;
            }
        }
        const int h = wave ? display::kWaveLevels : kVecPicture;
        const int w = int(px.size()) / h;   // 3 x kWaveColumns for Parade
        wave_ = QImage(reinterpret_cast<const uchar*>(px.data()), w, h, QImage::Format_RGB32)
                    .copy();   // 0xFFRRGGBB; the copy owns its pixels
    }
    update();
}

void ScopeCard::set_camera(const ExifSummary& e) {
    camera_ = camera_pieces(e);
    update();
}

void ScopeCard::set_folded(bool f) {
    folded_ = f;
    setFixedHeight(2 * kScopeMarginY + kScopeHead + (f ? 0 : shown_plot() + kScopeFooter));
    lay_out();
    update();
}

void ScopeCard::set_plot_height(int px) {
    plot_ = std::clamp(px, kScopePlot, kScopePlotMax);
    set_folded(folded_);   // the fixed height; folded, still 43
}

void ScopeCard::set_room(int px) {
    if (std::exchange(room_, px) != px) set_folded(folded_);
}

int ScopeCard::shown_plot() const {
    return std::clamp(room_ - (2 * kScopeMarginY + kScopeHead + kScopeFooter), kScopePlot, plot_);
}

QRectF ScopeCard::head_rect() const {
    return {double(kScopeMargin + kScopePad), double(kScopeMarginY), width() - 2.0 * (kScopeMargin + kScopePad),
            double(kScopeHead)};
}

QRectF ScopeCard::plot_rect() const {
    const QRectF head = head_rect();
    const int plot = shown_plot();
    return {head.left(), head.bottom(), head.width(), double(kind_ == ScopeKind::Waveform ? wave_plot(plot) : plot)};
}

QRectF ScopeCard::picture_rect() const {
    const QFontMetricsF m(style::font(kScopeFoot));
    return plot_rect().adjusted(m.horizontalAdvance(QStringLiteral("1023")) + kScopeLabelGap, 0, 0, 0);
}

bool ScopeCard::shows(const ScopeData& d) const {
    return d.samples > 0 && d.pass == scope_pass(kind_, mode_) && d.counts.size() == display::scope_size(d.pass);
}

Clipping ScopeCard::clip() const {
    return !folded_ && kind_ == ScopeKind::Histogram && shows(data_) ? clipping(data_) : Clipping{};
}

void ScopeCard::retranslate() {
    kinds_->retranslate();
    modes_->retranslate();
    scales_->retranslate();
    lay_out();
    update();
}

void ScopeCard::resizeEvent(QResizeEvent*) { lay_out(); }

// The switches centred down their rows; the mode and scale switches are only shown in Waveform, so the mode switch is
// placed in that footer, under the plot whatever its height (P8-R30, F56), the scale switch at the head's right end
// (P8-R23). The grip over the bottom margin, across the card (P8-R30).
void ScopeCard::lay_out() {
    const QRectF head = head_rect();
    const int head_y = int(head.top() + (head.height() - kinds_->height()) / 2);
    kinds_->move(int(head.left()) + kScopeChevron + kScopeChevronGap, head_y);
    scales_->move(int(head.right()) - scales_->width(), head_y);
    modes_->move(int(std::lround(head.left() + (head.width() - modes_->width()) / 2)),
                 int(head.bottom()) + wave_plot(shown_plot()) + (kScopeWaveFooter - modes_->height()) / 2);
    const bool wave = !folded_ && kind_ == ScopeKind::Waveform;
    modes_->setVisible(wave);
    scales_->setVisible(wave);
    grip_->setGeometry(0, height() - kScopeMarginY, width(), kScopeMarginY);
    grip_->setVisible(!folded_);
}

// The clipping triangle at `p` (1 the shadows' at the plot's top left, 2 the highlights' at its top right), 0 none: the
// right triangle with its legs kClipTriangle along the plot's top and its side, its corner kClipInset inside the plot's; only
// where paint_histogram draws them.
int ScopeCard::triangle_at(QPointF p) const {
    if (folded_ || kind_ != ScopeKind::Histogram) return 0;
    const QRectF plot = plot_rect();
    for (const int side : {1, 2}) {
        const double dx = side == 2 ? plot.right() - kClipInset - p.x() : p.x() - (plot.left() + kClipInset);
        const double dy = p.y() - (plot.top() + kClipInset);
        if (dx >= 0 && dy >= 0 && dx + dy <= kClipTriangle) return side;
    }
    return 0;
}

QPointF ScopeCard::clip_triangle_point(bool right) const {
    const QRectF plot = plot_rect();
    const double leg = kClipTriangle / 3.0;
    return {right ? plot.right() - kClipInset - leg : plot.left() + kClipInset + leg, plot.top() + kClipInset + leg};
}

void ScopeCard::set_clipping(bool on) {
    if (std::exchange(clipping_on_, on) != on) update();
}

void ScopeCard::mousePressEvent(QMouseEvent* e) {
    pressed_ = e->button() == Qt::LeftButton && head_rect().contains(e->position());
    clip_press_ = e->button() == Qt::LeftButton ? triangle_at(e->position()) : 0;
}

void ScopeCard::mouseReleaseEvent(QMouseEvent* e) {
    if (const int side = std::exchange(clip_press_, 0); side && e->button() == Qt::LeftButton && triangle_at(e->position()) == side) {
        if (on_clip) on_clip();
        return;
    }
    const bool pressed = std::exchange(pressed_, false);
    if (!pressed || e->button() != Qt::LeftButton || !head_rect().contains(e->position())) return;
    set_folded(!folded_);
    if (on_change) on_change();
}

void ScopeCard::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(u.plot));
    p.drawRoundedRect(QRectF(rect()).adjusted(kScopeMargin, kScopeMarginY, -kScopeMargin, -kScopeMarginY), kScopeRadius,
                      kScopeRadius);
    // SpektraLab's chevronDown in its 22 box scaled into kScopeChevron, turned right while folded
    // (HistogramPanel.swift:90-91); round caps, mitre join (DrawnIcons.swift:92-94).
    const QRectF head = head_rect();
    const double k = kScopeChevron / kScopeChevronBox;
    p.save();
    p.translate(head.left() + kScopeChevron / 2.0, head.center().y());
    if (folded_) p.rotate(-90);
    QPainterPath v(QPointF(-kScopeChevronHalfW * k, -kScopeChevronHalfH * k));
    v.lineTo(0, kScopeChevronHalfH * k);
    v.lineTo(kScopeChevronHalfW * k, -kScopeChevronHalfH * k);
    p.strokePath(v, QPen(style::colour(u.secondary_text), kScopeChevronStroke * k, Qt::SolidLine, Qt::RoundCap,
                         Qt::MiterJoin));
    p.restore();
    if (folded_) return;
    const QRectF plot = plot_rect();
    if (kind_ == ScopeKind::Waveform) return paint_waveform(p, plot);
    if (kind_ == ScopeKind::Vector) paint_vector(p, plot);
    else paint_histogram(p, plot);
    paint_camera(p, QRectF(plot.left(), plot.bottom(), plot.width(), kScopeFooter));
}

// HistogramPlot.swift:65-89, 108-119: the grid, the luma's fill, the R, G, B lines over it, the base line.
void ScopeCard::paint_histogram(QPainter& p, const QRectF& plot) const {
    const double px = 1 / p.deviceTransform().m11();   // one device px
    // Task 10 fix round 1 (design taste note 3): the graticule in field, a step lighter than rule in Light Gray (rule
    // on the plot is heavier there than in Dark Gray, where field = rule).
    const QColor grid = style::colour(style::ui().field);
    for (int k = 1; k < 4; ++k)
        p.fillRect(style::snapped(p, QRectF(plot.left() + plot.width() * k / 4, plot.top(), px, plot.height())), grid);
    for (int k = 1; k < 3; ++k)
        p.fillRect(style::snapped(p, QRectF(plot.left(), plot.top() + plot.height() * k / 3, plot.width(), px)), grid);
    if (shows(data_)) {
        const HistogramShape s = histogram_shape(data_);
        const double top = plot.top() + kScopeTop, base = plot.bottom();
        constexpr int bins = display::kHistBins;
        const auto point = [&](const std::array<float, bins>& row, int i) {   // the bins spread across the plot
            return QPointF(plot.left() + plot.width() * i / (bins - 1), base - row[size_t(i)] * (base - top));
        };
        QPainterPath luma(QPointF(plot.left(), base));
        for (int i = 0; i < bins; ++i) luma.lineTo(point(s.rows[3], i));
        luma.lineTo(plot.right(), base);
        luma.closeSubpath();
        p.fillPath(luma, style::colour(kScopeLuma, kScopeLumaAlpha));
        const uint32_t colours[] = {kScopeRed, kScopeGreen, kScopeBlue};
        p.setBrush(Qt::NoBrush);
        for (size_t c = 0; c < 3; ++c) {
            QPolygonF line;
            for (int i = 0; i < bins; ++i) line << point(s.rows[c], i);
            p.setPen(QPen(style::colour(colours[c], kScopeLineAlpha), kScopeLine, Qt::SolidLine, Qt::FlatCap,
                          Qt::RoundJoin));
            p.drawPolyline(line);
        }
        p.setPen(Qt::NoPen);
    }
    p.fillRect(style::snapped(p, QRectF(plot.left(), plot.bottom() - px, plot.width(), px)), grid);
    // The clipping triangles (Lightroom's; SpektraLab has none): the clipping channels' colours added, clipped at 255
    // (in sRGB, then style::colour, P9-R28).
    const Clipping c = clip();
    const auto colour_of = [&](unsigned bits) {
        if (!bits) return grid;
        int sum[3] = {};
        const uint32_t colours[] = {kScopeRed, kScopeGreen, kScopeBlue};
        for (unsigned ch = 0; ch < 3; ++ch)
            if (bits & (1u << ch))
                for (int k = 0; k < 3; ++k) sum[k] += int((colours[ch] >> (16 - 8 * k)) & 255u);
        return style::colour(uint32_t(std::min(255, sum[0])) << 16 | uint32_t(std::min(255, sum[1])) << 8 |
                             uint32_t(std::min(255, sum[2])));
    };
    const double y = plot.top() + kClipInset;
    for (const bool right : {false, true}) {
        const double x = right ? plot.right() - kClipInset : plot.left() + kClipInset;
        const double dx = right ? -kClipTriangle : kClipTriangle;
        QPainterPath t(QPointF(x, y));
        t.lineTo(x + dx, y);
        t.lineTo(x, y + kClipTriangle);
        t.closeSubpath();
        p.fillPath(t, colour_of(right ? c.highlights : c.shadows));
        if (clipping_on_) {   // P11-R15: the cover is on, the triangles are outlined
            p.setPen(QPen(style::colour(style::ui().secondary_text), 1));
            p.drawPath(t);
            p.setPen(Qt::NoPen);
        }
    }
}

// HistogramPanel.swift:120-141, with the focal length after the aperture.
void ScopeCard::paint_camera(QPainter& p, const QRectF& footer) const {
    if (camera_.empty()) return;
    const QFont f = style::font(kScopeFoot);   // Regular (P8-R36)
    const QFontMetricsF m(f);
    std::vector<double> widths;
    double total = 0;
    for (const std::wstring& piece : camera_)
        total += widths.emplace_back(m.horizontalAdvance(QString::fromStdWString(piece)));
    const size_t n = camera_.size();
    const double gap = n > 1 ? std::max<double>(kScopeFootGap, (footer.width() - total) / double(n - 1)) : 0;
    p.setFont(f);
    p.setPen(style::colour(style::ui().secondary_text));
    double x = footer.left();
    for (size_t i = 0; i < camera_.size(); ++i) {
        p.drawText(QPointF(x, footer.center().y() + m.capHeight() / 2), QString::fromStdWString(camera_[i]));
        x += widths[i] + gap;
    }
}

// P15-R9: the vectorscope: a square, the plot's height, centred (the plot's sides empty), + Cr up, on the waveform's dark
// ground; over the trace the 100 % and 75 % chroma circles and the cross in kWaveLuma at kScopeScaleAlpha, the skin-tone
// line a little stronger, the six 75 % colour boxes (R Mg B Cy G Yl) each with its colour's pale border.
void ScopeCard::paint_vector(QPainter& p, const QRectF& plot) const {
    const double px = 1 / p.deviceTransform().m11();
    const double side = std::min(plot.height(), plot.width());
    const QRectF box(plot.center().x() - side / 2, plot.top(), side, side);
    p.fillRect(box, style::colour(kWaveGround));
    if (!wave_.isNull()) {
        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(box, wave_);
        p.restore();
    }
    const VectorGraticule g = vector_graticule();
    const auto at = [&](float cb, float cr) { return QPointF(box.center().x() + cb * side, box.center().y() - cr * side); };
    const QColor line = style::colour(kWaveLuma, kScopeScaleAlpha);
    p.save();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(line, px));
    for (const float r : {g.r100, g.r75}) p.drawEllipse(box.center(), r * side, r * side);
    p.drawLine(QPointF(box.left(), box.center().y()), QPointF(box.right(), box.center().y()));
    p.drawLine(QPointF(box.center().x(), box.top()), QPointF(box.center().x(), box.bottom()));
    p.setPen(QPen(style::colour(kWaveLuma, 2 * kScopeScaleAlpha), px));
    p.drawLine(box.center(), at(g.skin_end[0], g.skin_end[1]));
    // R Mg B Cy G Yl: the primaries' RGB sums, each channel 255 or 0
    const unsigned bits[6] = {1, 5, 4, 6, 2, 3};
    const uint32_t channel[3] = {kScopeRed, kScopeGreen, kScopeBlue};
    const double half = kVecTarget / 2;
    for (int i = 0; i < 6; ++i) {
        int sum[3] = {};
        for (unsigned c = 0; c < 3; ++c)
            if (bits[i] & (1u << c))
                for (int k = 0; k < 3; ++k) sum[k] += int((channel[c] >> (16 - 8 * k)) & 255u);
        const uint32_t rgb = uint32_t(std::min(255, sum[0])) << 16 | uint32_t(std::min(255, sum[1])) << 8 | uint32_t(std::min(255, sum[2]));
        const QPointF c = at(g.targets[size_t(i)][0], g.targets[size_t(i)][1]);
        p.setPen(QPen(style::colour(rgb, kVecTargetAlpha), px));
        p.drawRect(QRectF(c.x() - half, c.y() - half, kVecTarget, kVecTarget));
    }
    p.restore();
}

// Resolve's scale (10-bit or percent, P8-R23): the words, the picture on its own dark ground, the lines over it.
void ScopeCard::paint_waveform(QPainter& p, const QRectF& plot) const {
    const double px = 1 / p.deviceTransform().m11();
    const QFont f = style::font(kScopeFoot);
    const QFontMetricsF m(f);
    const QRectF pic = picture_rect();
    const std::vector<ScaleMark> marks = wave_scale_marks(scale_);
    const std::vector<std::wstring> words = scale_labels();
    const auto y_of = [&](double level) { return pic.top() + (1 - level) * (pic.height() - px); };   // inside the plot
    p.setFont(f);
    p.setPen(style::colour(style::ui().dim));
    for (size_t i = 0; i < marks.size(); ++i) {   // centred on its line, the ends kept inside the plot
        const QString t = QString::fromStdWString(words[i]);
        const double base =
            std::clamp(y_of(marks[i].level) + px / 2 + m.capHeight() / 2, plot.top() + m.capHeight(), plot.bottom());
        p.drawText(QPointF(pic.left() - kScopeLabelGap - m.horizontalAdvance(t), base), t);
    }
    p.setPen(Qt::NoPen);
    // Parade: R | G | B as three boxes kParadeGap apart (Resolve's panels), each with its own scale lines.
    const int parts = mode_ == WaveMode::Parade ? 3 : 1;
    const double box_w = (pic.width() - (parts - 1) * kParadeGap) / parts;
    const QColor line = style::colour(kWaveLuma, kScopeScaleAlpha);
    for (int k = 0; k < parts; ++k) {
        const QRectF box(pic.left() + k * (box_w + kParadeGap), pic.top(), box_w, pic.height());
        p.fillRect(box, style::colour(kWaveGround));   // before any count too (pre-flight F26)
        if (!wave_.isNull()) {
            const int part_w = wave_.width() / parts;
            p.save();
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(box, wave_, QRectF(k * part_w, 0, part_w, wave_.height()));
            p.restore();
        }
        for (const ScaleMark& mk : marks)
            p.fillRect(style::snapped(p, QRectF(box.left(), y_of(mk.level), box.width(), px)), line);
    }
}

QPainterPath star_path(QPointF c, double r) {
    QPainterPath path;
    for (int k = 0; k < 10; ++k) {
        const double a = -std::numbers::pi / 2 + k * std::numbers::pi / 5, rr = k % 2 ? r * 0.42 : r;
        const QPointF at(c.x() + rr * std::cos(a), c.y() + rr * std::sin(a));
        if (k == 0) path.moveTo(at);
        else path.lineTo(at);
    }
    path.closeSubpath();
    return path;
}

void paint_flag(QPainter& p, const QRectF& box, Flag flag, const QColor& ink, bool hollow) {
    p.save();
    if (flag == Flag::Pick || hollow) {
        const double top = box.top(), bottom = box.bottom(), left = box.left() + 1, right = box.right();
        p.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(left, top), QPointF(left, bottom));
        const QPolygonF pennant({QPointF(left, top), QPointF(right, top + box.height() * 0.28), QPointF(left, top + box.height() * 0.56)});
        if (hollow) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(ink, 1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
        }
        p.drawPolygon(pennant);
    } else if (flag == Flag::Reject) {
        const double in = 2;
        p.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(box.left() + in, box.top() + in), QPointF(box.right() - in, box.bottom() - in));
        p.drawLine(QPointF(box.left() + in, box.bottom() - in), QPointF(box.right() - in, box.top() + in));
    }
    p.restore();
}

InfoLine::InfoLine(QWidget* parent) : QWidget(parent) {
    setFixedHeight(kInfoHeight);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);   // a long text never widens the window
}

void InfoLine::set_message(const std::wstring& text, bool idle) {
    if (text == message_ && idle == idle_) return;
    message_ = text;
    idle_ = idle;
    update();
}

void InfoLine::set_meta(const std::optional<PhotoMeta>& m) {
    if (m == meta_) return;
    meta_ = m;
    update();
}

void InfoLine::set_sentence(const InfoSentence& s) {
    if (s == sentence_) return;
    sentence_ = s;
    if (message_.empty()) update();
}

std::vector<InfoLine::Run> InfoLine::runs() const {
    const QFontMetricsF regular(style::font(kInfoFont)), figures(figures_font());
    // P14b-R10: with an open photo the right end holds up to five stars and a dot; the sentence leaves that room at both sides
    // (it is centred), whatever the photo's rating, so it never moves when a rating changes
    const double marks = meta_ ? 5.0 * (kInfoStar + kInfoStarGap) + kInfoDotGap + kLabelDot + kInfoGap : 0.0;
    const double room = width() - 2.0 * kInfoPad - 2.0 * marks;
    if (!message_.empty()) {   // the no-photo line in the middle (MacInfoStrip.swift:119-120), a notice from the left (no marks then)
        const double from = idle_ ? double(kInfoPad) : double(kInfoPad + left_inset_);
        const QString text = regular.elidedText(QString::fromStdWString(message_), Qt::ElideRight, width() - from - kInfoPad);
        return {{text, idle_ ? (width() - regular.horizontalAdvance(text)) / 2 : from}};
    }
    // P8-R27: the resting pieces, the sentence without its change, are fitted and centred on their own width.
    InfoSentence resting = sentence_;
    resting.change.clear();
    const std::vector<InfoPiece> pieces = info_pieces(resting);
    // The state's piece: info_pieces puts it first among the develop pieces, right after the exposure's.
    const size_t state = sentence_.state.empty()
                             ? pieces.size()
                             : size_t(std::ranges::count(pieces, InfoGroup::Exposure, &InfoPiece::group));
    // Its word in a box as wide as the wider of the two, drawn at the box's left: Developed / Developing move nothing.
    const double rested = regular.horizontalAdvance(qtr(Str::InfoDeveloped)),
                 state_box = std::max(rested, regular.horizontalAdvance(qtr(Str::InfoDeveloping)));
    // A piece after the first of its group carries its separator's box in front of it, so a dropped piece takes it
    // along and fit_pieces needs no separator of its own.
    const auto lead = [&](size_t i) {
        if (i == 0 || pieces[i - 1].group != pieces[i].group) return 0;
        return pieces[i].group == InfoGroup::Develop ? kInfoDevelopSep : kInfoSep;
    };
    std::vector<double> widths;
    for (size_t i = 0; i < pieces.size(); ++i)
        widths.push_back(lead(i) + (i == state ? kInfoDot + kInfoDotGap + state_box
                                               : regular.horizontalAdvance(QString::fromStdWString(pieces[i].text))));
    const std::vector<bool> keep = fit_pieces(pieces, widths, 0, kInfoGap, room);
    const QString dot = QStringLiteral("\u00B7");
    std::vector<Run> runs;
    double x = 0;   // from the group's left
    const InfoPiece* before = nullptr;
    for (size_t i = 0; i < pieces.size(); ++i) {
        if (!keep[i]) continue;
        if (before && before->group != pieces[i].group) x += kInfoGap;
        if (lead(i)) {   // the "·" centred between the piece before and this one
            // After the state, between the resting word's end and this piece (Task 16 fix round 1): even at rest, a
            // little closer while Developing; fixed either way, so nothing moves.
            const double from = i == state + 1 ? x - state_box + rested : x;
            runs.push_back({dot, (from + x + lead(i) - regular.horizontalAdvance(dot)) / 2, false, true, false});
        }
        x += lead(i);
        runs.push_back({QString::fromStdWString(pieces[i].text), x, i == state, false, false});
        x += widths[i] - lead(i);
        before = &pieces[i];
    }
    const double left = std::max<double>(kInfoPad, (width() - x) / 2);   // (a resting group wider than the line starts at kInfoPad)   // centred on the resting width
    for (Run& r : runs) r.x += left;
    x += left;
    // The change (P8-R22), last, its figures tabular (Task 13 fix round 1): drawn only when it fits before kInfoPad
    // from the right end, else left off whole; the resting group never moves for it (pre-flight F42).
    if (!sentence_.change.empty() && before) {
        const QString change = QString::fromStdWString(sentence_.change);
        const bool develop = before->group == InfoGroup::Develop;
        const double sep = develop ? kInfoDevelopSep : kInfoGap;
        if (x + sep + figures.horizontalAdvance(change) <= width() - kInfoPad - marks) {
            if (develop) runs.push_back({dot, x + (sep - regular.horizontalAdvance(dot)) / 2, false, true, false});
            runs.push_back({change, x + sep, false, false, true});
        }
    }
    return runs;
}

std::vector<InfoLine::DrawnPiece> InfoLine::drawn() const {
    std::vector<DrawnPiece> d;
    if (message_.empty())
        for (const Run& r : runs())
            if (!r.sep) d.push_back({r.text.toStdWString(), r.x});
    return d;
}

std::wstring InfoLine::shown() const {
    std::wstring s;
    for (const Run& r : runs())
        if (!r.sep) s += (s.empty() ? L"" : L" \u00B7 ") + r.text.toStdWString();
    return s;
}

void InfoLine::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.fillRect(style::snapped(p, QRectF(0, 0, width(), 1 / p.deviceTransform().m11())), style::colour(u.wall));
    const QFont regular = style::font(kInfoFont), figures = figures_font();
    const double mid = height() / 2.0, base = mid + QFontMetricsF(regular).capHeight() / 2;   // cap height centred
    const uint32_t plain = !message_.empty() && idle_ ? u.dim : u.secondary_text;
    p.setRenderHint(QPainter::Antialiasing);
    for (const Run& r : runs()) {
        double x = r.x;
        if (r.dot) {
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(sentence_.busy ? kAccent : u.secondary_text));
            p.drawEllipse(QRectF(x, mid - kInfoDot / 2.0, kInfoDot, kInfoDot));
            x += kInfoDot + kInfoDotGap;
        }
        p.setFont(r.figures ? figures : regular);
        p.setPen(style::colour(plain));
        p.drawText(QPointF(x, base), r.text);
    }
    if (meta_ && message_.empty()) {   // P14b-R10: the photo's stars (filled ones only) and its label's dot, at the right end
        double right = width() - double(kInfoPad);
        p.setPen(Qt::NoPen);
        if (meta_->label != Label::None) {
            p.setBrush(style::colour(kLabelColours[int(meta_->label) - 1]));
            right -= kLabelDot;
            p.drawEllipse(QRectF(right, mid - kLabelDot / 2.0, kLabelDot, kLabelDot));
            right -= kInfoDotGap;
        }
        p.setBrush(style::colour(u.secondary_text));
        for (int k = 0; k < meta_->rating; ++k) {
            right -= kInfoStar;
            p.drawPath(star_path(QPointF(right + kInfoStar / 2.0, mid), kInfoStar / 2.0));
            right -= kInfoStarGap;
        }
    }
}

namespace {
constexpr int kResetWidth = 24, kResetGlyph = 12;
}  // namespace

// The ↺ of a section header: a three-quarter circle opening at the upper left, an arrowhead at its start.
ResetButton::ResetButton(QWidget* parent) : QToolButton(parent) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize ResetButton::sizeHint() const { return {kResetWidth, kSectionHead}; }

void ResetButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    p.setOpacity(!isEnabled() ? kDisabledOpacity : isDown() ? kPressedOpacity : 1);
    const QColor c = style::colour(underMouse() && isEnabled() ? u.title : u.fold);
    const double r = kResetGlyph / 2.0;
    const QPointF mid(width() / 2.0, height() / 2.0);
    QPainterPath arc;   // Qt's angles: degrees, counter-clockwise from 3 o'clock; from 120 degrees round to 30
    arc.arcMoveTo(QRectF(mid.x() - r, mid.y() - r, 2 * r, 2 * r), 125);
    arc.arcTo(QRectF(mid.x() - r, mid.y() - r, 2 * r, 2 * r), 125, 280);
    QPen pen(c, 1.4);
    pen.setCapStyle(Qt::RoundCap);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawPath(arc);
    const QPointF tip = arc.pointAtPercent(0);   // the arrowhead at the arc's start, pointing along it
    const QPointF back = arc.pointAtPercent(0.04);
    const QPointF dir = (tip - back) / std::max(std::hypot(tip.x() - back.x(), tip.y() - back.y()), 1e-6);
    const QPointF side(-dir.y(), dir.x());
    QPainterPath head;
    head.moveTo(tip + dir * 1.6);
    head.lineTo(tip - dir * 2.0 + side * 3.0);
    head.lineTo(tip - dir * 2.0 - side * 3.0);
    head.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawPath(head);
}

AddButton::AddButton(QWidget* parent) : QToolButton(parent) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize AddButton::sizeHint() const { return {kResetWidth, kSectionHead}; }

void AddButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    p.setOpacity(!isEnabled() ? kDisabledOpacity : isDown() ? kPressedOpacity : 1);
    QPen pen(style::colour(underMouse() && isEnabled() ? u.title : u.fold), 1.4);
    pen.setCapStyle(Qt::RoundCap);
    p.setPen(pen);
    const QPointF mid(width() / 2.0, height() / 2.0);
    const double r = kResetGlyph / 2.0;
    p.drawLine(QPointF(mid.x() - r, mid.y()), QPointF(mid.x() + r, mid.y()));
    p.drawLine(QPointF(mid.x(), mid.y() - r), QPointF(mid.x(), mid.y() + r));
}

void ArrowButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    QPen pen(style::colour(underMouse() || isDown() ? u.title : u.fold), 1.4);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    const QPointF mid(width() / 2.0, height() / 2.0);
    const double r = kInk / 2.0;
    p.drawPolyline(QPolygonF{QPointF(mid.x() - r, mid.y() - r / 2), QPointF(mid.x(), mid.y() + r / 2), QPointF(mid.x() + r, mid.y() - r / 2)});
}

ElideLabel::ElideLabel(QWidget* parent, bool boxed) : QLabel(parent), boxed_(boxed) {
    setFixedHeight(kRowHeight);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
}

QSize ElideLabel::minimumSizeHint() const { return {0, kRowHeight}; }

void ElideLabel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Colours& u = style::ui();
    if (!isEnabled()) p.setOpacity(kDisabledOpacity);
    int inset = 0;
    if (boxed_) {
        p.setPen(QPen(style::colour(u.value_edge), 1));
        p.setBrush(style::colour(u.value_box));
        p.drawRoundedRect(style::snapped(p, QRectF(rect())).adjusted(0.5, 0.5, -0.5, -0.5), kValueRadius, kValueRadius);
        inset = 6;
    }
    p.setFont(font());
    p.setPen(palette().color(QPalette::WindowText));
    const QRect r = rect().adjusted(inset, 0, -inset, 0);
    p.drawText(r, Qt::AlignVCenter | Qt::AlignLeft, QFontMetrics(font()).elidedText(text(), Qt::ElideMiddle, r.width()));
}

void set_ink(QWidget* w, uint32_t rgb) {
    QPalette p = w->palette();
    for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive}) p.setColor(g, QPalette::WindowText, style::colour(rgb));
    w->setPalette(p);
}

QPushButton* make_button(QWidget* parent, const QString& text) {
    auto* b = new QPushButton(text, parent);
    b->setFixedHeight(kRowHeight);
    b->setAutoDefault(false);
    return b;
}

QLabel* make_name(QWidget* parent, const QString& text) {
    auto* l = new QLabel(text, parent);
    l->setFixedHeight(kRowHeight);
    return l;
}

}  // namespace otaru::app
