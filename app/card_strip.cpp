#include "app/card_strip.hpp"

#include <QEvent>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QRegion>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6 (app/SpektraLab/Resources/StockCatalog.json, "swatch" of
// the 20 films), GPL-3.0-or-later; modified 2026-11-21 (NOTICE).
QColor film_swatch(const std::string& stock) {
    static const std::pair<std::string_view, uint32_t> kSwatch[] = {
        {"kodak_portra_400", 0xd8a27a},       {"kodak_gold_200", 0xe0b54a},        {"kodak_ektar_100", 0xc4503f},
        {"kodak_vision3_500t", 0x46637f},     {"fujifilm_pro_400h", 0x7fa38c},     {"kodak_portra_160", 0xe3b997},
        {"kodak_portra_800", 0xc98c62},       {"kodak_portra_800_push1", 0xb97a52}, {"kodak_portra_800_push2", 0xa66944},
        {"kodak_ultramax_400", 0xd98a3d},     {"fujifilm_c200", 0x6fae7a},         {"fujifilm_xtra_400", 0x5c9a69},
        {"kodak_ektachrome_100", 0x4f7fc0},   {"kodak_kodachrome_64", 0xc9a13c},   {"fujifilm_provia_100f", 0x5d8fd8},
        {"fujifilm_velvia_100", 0xb4558a},    {"kodak_vision3_50d", 0x6d8fa3},     {"kodak_vision3_200t", 0x57799a},
        {"kodak_vision3_250d", 0x5f8a92},     {"kodak_verita_200d", 0x7a6c9c}};
    for (const auto& [name, rgb] : kSwatch)
        if (name == stock) return QColor::fromRgb(rgb);
    return QColor(0xB0, 0xB0, 0xB0);
}

namespace {
constexpr int kDragStart = 4;   // px of mouse travel before a press is a drag, not a pick
}

CardStrip::CardStrip(QWidget* parent) : QWidget(parent), bar_(new QScrollBar(Qt::Horizontal, this)) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_InputMethodEnabled, false);
    setFixedHeight(kShelfLabelH + kStockH + kStripBar + 2);
    bar_->setFocusPolicy(Qt::NoFocus);
    overlay_scroll_bar(bar_);
    bar_->hide();
    connect(bar_, &QScrollBar::valueChanged, this, [this] {
        update();
        view_changed();
    });
}

void CardStrip::set_items(std::vector<CardItem> items) {
    items_.clear();
    for (CardItem& i : items) items_.push_back({std::move(i)});
    current_.clear();
    recommended_.clear();
    reveal_pending_ = false;
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        bar_->setValue(0);
    }
    update();
    view_changed();
}

void CardStrip::lay_out() {
    double x = kPanelPad;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (i > 0) x += kStockW + kStockGap + (items_[i].item.shelf != items_[i - 1].item.shelf ? kShelfGap : 0);
        items_[i].x = x;
    }
    content_ = items_.empty() ? 0 : int(std::ceil(items_.back().x + kStockW + kPanelPad));
    const int range = std::max(0, content_ - width());
    bar_->setRange(0, range);
    bar_->setPageStep(std::max(1, width()));
    bar_->setSingleStep(kStockW + kStockGap);
    bar_->setGeometry(0, height() - kStripBar, width(), kStripBar);
    bar_->setVisible(range > 0);
}

int CardStrip::scroll() const { return bar_->value(); }
void CardStrip::set_scroll(int x) { bar_->setValue(x); }

std::optional<size_t> CardStrip::index_of(const std::string& stock) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].item.stock == stock) return i;
    return std::nullopt;
}

void CardStrip::set_current(const std::string& stock) {
    if (stock == current_) return;
    current_ = stock;
    reveal_pending_ = !stock.empty();
    reveal_current();
    update();
}

void CardStrip::reveal_current() {
    const std::optional<size_t> i = index_of(current_);
    if (!reveal_pending_ || !i || !isVisible()) return;
    reveal_pending_ = false;
    const double left = items_[*i].x - kPanelPad, right = items_[*i].x + kStockW + kPanelPad;
    if (left < scroll()) set_scroll(int(std::floor(left)));
    else if (right > scroll() + width()) set_scroll(int(std::ceil(right - width())));
}

void CardStrip::set_recommended(const std::string& stock, QColor dot) {
    if (stock == recommended_ && dot == dot_) return;
    recommended_ = stock;
    dot_ = dot;
    update();
}

void CardStrip::set_picture(size_t i, uint64_t key, QImage img) {
    if (i >= items_.size()) return;
    items_[i].picture = std::move(img);
    items_[i].key = key;
    items_[i].failed = false;
    update();
}

void CardStrip::set_failed(size_t i, bool failed) {
    if (i >= items_.size() || items_[i].failed == failed) return;
    items_[i].failed = failed;
    if (failed) {   // the placeholder, not a picture of other settings
        items_[i].picture = QImage();
        items_[i].key = 0;
    }
    update();
}

void CardStrip::clear_pictures() {
    for (Slot& s : items_) {
        s.picture = QImage();
        s.key = 0;
        s.failed = false;
    }
    update();
}

void CardStrip::stale() {
    for (Slot& s : items_) s.key = 0;
}

QSize CardStrip::device_card() const {
    const double r = devicePixelRatioF();
    return {int(std::lround(kStockW * r)), int(std::lround(kStockH * r))};
}

QRectF CardStrip::card_rect(size_t i) const { return QRectF(items_[i].x - scroll(), kShelfLabelH, kStockW, kStockH); }

std::vector<size_t> CardStrip::visible() const {
    std::vector<size_t> v;
    if (!isVisible()) return v;
    const QRegion on = visibleRegion();
    for (size_t i = 0; i < items_.size(); ++i)
        if (on.intersects(card_rect(i).toAlignedRect())) v.push_back(i);
    return v;
}

std::vector<size_t> CardStrip::order() const {
    std::vector<size_t> o = visible();
    if (!isVisible()) return o;
    std::vector<bool> seen(items_.size());
    for (const size_t i : o) seen[i] = true;
    // the others by their distance from the view's middle
    const double mid = scroll() + width() / 2.0;
    std::vector<size_t> rest;
    for (size_t i = 0; i < items_.size(); ++i)
        if (!seen[i]) rest.push_back(i);
    std::stable_sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {
        return std::abs(items_[a].x + kStockW / 2.0 - mid) < std::abs(items_[b].x + kStockW / 2.0 - mid);
    });
    o.insert(o.end(), rest.begin(), rest.end());
    return o;
}

std::optional<size_t> CardStrip::card_at(QPointF p) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (card_rect(i).contains(p)) return i;
    return std::nullopt;
}

void CardStrip::view_changed() {
    if (on_view) on_view();
}

namespace {
// P13b-R12: the tag's text and its tooltip for a card whose source is not spektrafilm; the film None card has none.
std::optional<std::pair<Str, Str>> source_tag(const CardItem& item) {
    if (item.stock.empty()) return std::nullopt;
    if (item.source == "fotufilm") return std::pair{Str::SourceFotufilm, Str::SourceFotufilmTip};
    if (item.source == "spektralab") return std::pair{Str::SourceSpektraLab, Str::SourceSpektraLabTip};
    if (item.source == "negs") return std::pair{Str::SourceNegs, Str::SourceNegsTip};
    if (item.source == "otaru") return std::pair{Str::SourceOtaru, Str::SourceOtaruTip};
    return std::nullopt;
}
}  // namespace

bool CardStrip::event(QEvent* e) {
    if (e->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(e);
        const std::optional<size_t> i = card_at(help->pos());
        const std::optional<std::pair<Str, Str>> tag = i ? source_tag(items_[*i].item) : std::nullopt;
        if (tag) QToolTip::showText(help->globalPos(), qtr(tag->second), this);
        else QToolTip::hideText();
        return true;
    }
    if (e->type() == QEvent::DevicePixelRatioChange) {
        update();
        view_changed();
    }
    return QWidget::event(e);
}

void CardStrip::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    lay_out();
    reveal_current();
    view_changed();
}

void CardStrip::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    reveal_current();
    view_changed();
}

void CardStrip::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    view_changed();
}

void CardStrip::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    const QFont label_font = style::design_font(kSmallFont, QFont::Light);
    const QFont name_font = style::font(kStockNameFont, QFont::DemiBold);
    const QFontMetricsF nm(name_font);
    for (size_t i = 0; i < items_.size(); ++i) {
        const Slot& s = items_[i];
        const QRectF cell = card_rect(i);
        if (cell.right() < 0 || cell.left() > width()) continue;
        if (!s.item.stock.empty() && (i == 0 || s.item.shelf != items_[i - 1].item.shelf)) {   // the shelf's name above its first card (film None, P-N7: alone, none)
            p.setFont(label_font);
            p.setPen(style::colour(u.dim));
            p.drawText(QPointF(cell.left(), kShelfLabelH - 4), qtr(s.item.shelf));
        }
        const QRectF r = style::snapped(p, cell);
        QPainterPath shape;
        shape.addRoundedRect(r, kStockRadius, kStockRadius);
        p.save();
        p.setClipPath(shape);
        p.fillRect(r, style::colour(u.wall));
        if (!s.picture.isNull()) {
            p.drawImage(r, s.picture);
        } else if (s.failed) {   // quiet: the dark cell and a dim word, no error text
            p.setFont(style::font(kSubFont));
            p.setPen(style::colour(u.dim));
            p.drawText(r, Qt::AlignCenter, qtr(Str::ThumbNoPreview));
        }
        if (const auto tag = source_tag(s.item)) {   // P13b-R12: the source tag, top left over the picture, under the name's shadow
            const QFont tag_font = style::font(kSourceTagFont, QFont::DemiBold);
            const QFontMetricsF tm(tag_font);
            const QString text = qtr(tag->first);
            const QRectF box(r.left() + kSourceTagInset, r.top() + kSourceTagInset, tm.horizontalAdvance(text) + 2 * kSourceTagPadX,
                             tm.height() + 2 * kSourceTagPadY);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, int(std::lround(255 * kSourceTagAlpha))));
            p.drawRoundedRect(box, kSourceTagRadius, kSourceTagRadius);
            p.setFont(tag_font);
            p.setPen(QColor(255, 255, 255));
            p.drawText(box, Qt::AlignCenter, text);
        }
        const double lines = nm.lineSpacing() * 2 + 2 * kStockNamePad;
        QLinearGradient g(0, r.bottom() - lines, 0, r.bottom());
        g.setColorAt(0, QColor(0, 0, 0, 0));
        g.setColorAt(1, QColor(0, 0, 0, int(std::lround(255 * kStockNameShadow))));
        p.fillRect(QRectF(r.left(), r.bottom() - lines, r.width(), lines), g);
        p.setFont(name_font);
        p.setPen(QColor(255, 255, 255));
        const bool rec = !recommended_.empty() && s.item.stock == recommended_;   // the film's dot leads the name, in the caption
        const double lead = rec ? kStockDot + kStockDotGap : 0;
        const QRectF text(r.left() + kStockNamePad + lead, r.bottom() - lines, r.width() - 2 * kStockNamePad - lead,
                          lines - kStockNamePad);
        p.setClipRect(text);
        p.drawText(text, Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap,
                   s.item.stock.empty() ? qtr(Str::FilmNone) : s.item.name);   // film None: in the current language
        p.restore();
        if (rec) {
            p.setPen(Qt::NoPen);
            p.setBrush(dot_);
            p.drawEllipse(QRectF(r.left() + kStockNamePad, r.bottom() - kStockNamePad - kStockDot, kStockDot, kStockDot));
        }
        if (s.item.stock == current_) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(style::colour(u.selection_frame), kStockFrame));
            const double h = kStockFrame / 2.0;
            p.drawRoundedRect(r.adjusted(h, h, -h, -h), kStockRadius - h, kStockRadius - h);
        }
    }
}

void CardStrip::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    press_ = Press{e->position(), scroll(), card_at(e->position()), false};
}

void CardStrip::mouseMoveEvent(QMouseEvent* e) {
    if (!press_) return QWidget::mouseMoveEvent(e);
    const double dx = e->position().x() - press_->at.x();
    if (!press_->dragged && std::abs(dx) >= kDragStart) press_->dragged = true;
    if (press_->dragged) bar_->setValue(press_->scroll0 - int(std::lround(dx)));
}

void CardStrip::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !press_) return QWidget::mouseReleaseEvent(e);
    const Press p = *press_;
    press_.reset();
    if (!p.dragged && p.card && card_at(e->position()) == p.card && on_pick) on_pick(items_[*p.card].item.stock);
}

// The plain wheel is the panel's (it scrolls down); Shift+wheel, or a sideways wheel, scrolls the row.
void CardStrip::wheelEvent(QWheelEvent* e) {
    const QPoint d = e->angleDelta();
    if (!(e->modifiers() & Qt::ShiftModifier) && d.x() == 0) return e->ignore();
    const int delta = d.x() != 0 ? d.x() : d.y();
    bar_->setValue(bar_->value() - int(std::lround(delta * double(kStockW + kStockGap) / 120.0)));
    e->accept();
}

}  // namespace otaru::app
