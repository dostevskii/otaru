#include "app/compare_view.hpp"

#include <QDropEvent>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QToolTip>

#include <algorithm>
#include <cmath>

#include "app/qtr.hpp"
#include "app/schedule.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "display/display_color.hpp"

namespace otaru::app {
using namespace theme;

namespace {
constexpr int kCompareGap = 8;   // between the two cells
constexpr double kIconW = 14, kIconH = 11, kIconGap = 2;   // the glyph's box and the gap between its squares
}  // namespace

// ---- IconRow ----

IconRow::IconRow(QWidget* parent, int n) : QWidget(parent), tips_(size_t(n)) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);   // a key goes to the window, never into a button
    setFixedSize(IconRow::sizeHint());
}

QSize IconRow::sizeHint() const {
    const int n = int(tips_.size());
    return {n * kButtonW + (n - 1) * kButtonGap, kButtonH};
}

QRect IconRow::button(int k) const { return QRect(k * (kButtonW + kButtonGap), 0, kButtonW, kButtonH); }

void IconRow::set_current(std::optional<int> k) {
    if (k == current_) return;
    current_ = k;
    update();
}

void IconRow::set_tip(int k, const QString& text) { tips_[size_t(k)] = text; }

std::optional<int> IconRow::at(QPoint p) const {
    for (int k = 0; k < int(tips_.size()); ++k)
        if (button(k).contains(p)) return k;
    return std::nullopt;
}

void IconRow::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (const auto k = at(e->position().toPoint()); k && on_pick) on_pick(*k);
}

void IconRow::mouseMoveEvent(QMouseEvent* e) {
    const auto k = at(e->position().toPoint());
    if (k == hover_) return;
    hover_ = k;
    update();
}

void IconRow::leaveEvent(QEvent*) {
    hover_.reset();
    update();
}

bool IconRow::event(QEvent* e) {
    if (e->type() == QEvent::ToolTip) {
        const auto* h = static_cast<QHelpEvent*>(e);
        if (const auto k = at(h->pos()); k && !tips_[size_t(*k)].isEmpty())
            QToolTip::showText(h->globalPos(), tips_[size_t(*k)], this, button(*k));
        else
            QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

void IconRow::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    for (int k = 0; k < int(tips_.size()); ++k) {
        const QRectF b = button(k);
        p.setPen(Qt::NoPen);
        if (hover_ == k) {
            p.setBrush(style::colour(u.control));
            p.drawRoundedRect(b, kCellRadius, kCellRadius);
        }
        p.setBrush(style::colour(current_ == k ? kAccent : hover_ == k ? u.text : u.secondary_text));
        glyph(p, k, QRectF(b.center().x() - kIconW / 2, b.center().y() - kIconH / 2, kIconW, kIconH));
    }
}

void ViewIcons::glyph(QPainter& p, int k, const QRectF& g) const {
    const auto square = [&](QRectF r) { p.drawRoundedRect(r, 1.2, 1.2); };
    if (k == Loupe) {
        square(g);
    } else if (k == Compare) {
        const double w = (kIconW - kIconGap) / 2;
        square(QRectF(g.left(), g.top(), w, kIconH));
        square(QRectF(g.left() + w + kIconGap, g.top(), w, kIconH));
    } else {
        const double w = (kIconW - kIconGap) / 2, h = (kIconH - kIconGap) / 2;
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 2; ++c) square(QRectF(g.left() + c * (w + kIconGap), g.top() + r * (h + kIconGap), w, h));
    }
}

void WipeIcons::glyph(QPainter& p, int k, const QRectF& g) const {
    const QBrush fill = p.brush();
    const auto frame = [&](const QRectF& r) {
        p.setPen(QPen(fill.color(), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 1.2, 1.2);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
    };
    if (WipeKind(k) == WipeKind::Mix) {
        frame(g.adjusted(4, 3, 0, 0));
        p.drawRoundedRect(g.adjusted(0, 0, -4, -3), 1.2, 1.2);
        return;
    }
    frame(g);
    if (WipeKind(k) == WipeKind::Horizontal) p.drawRect(g.adjusted(0.5, 0.5, -g.width() / 2, -0.5));
    else if (WipeKind(k) == WipeKind::Vertical) p.drawRect(g.adjusted(0.5, 0.5, -0.5, -g.height() / 2));
    else p.drawPolygon(QPolygonF{g.topLeft(), g.topRight(), g.bottomLeft()});
}

// ---- CompareView ----

CompareView::CompareView(QWidget* parent) : QWidget(parent) {
    setFocusPolicy(Qt::NoFocus);
    setAcceptDrops(true);
}

Box CompareView::cell_box(int i) const {
    const int w = (width() - kCompareGap) / 2;
    return {i == 0 ? 0 : width() - w, 0, std::max(0, w), height()};
}

Box CompareView::picture_box(int i) const {
    Box c = cell_box(i);
    c.h = std::max(0, c.h - kCellFooter);
    return c;
}

int CompareView::wanted_long_side() const {
    const double dpr = devicePixelRatioF();
    int most = 0;
    for (int i = 0; i < 2; ++i) {
        const Box b = picture_box(i);
        most = std::max(most, int(std::ceil(std::max(b.w, b.h) * dpr)));
    }
    return std::clamp(most, kMinLongSide, kMaxLongSide);
}

void CompareView::set_side(int i, Side s) {
    Side& d = sides_[size_t(i)];
    if (s.picture.isNull() && s.present && d.key == s.key) s.picture = std::move(d.picture);   // the same photo: its picture stays until the next
    d = std::move(s);
    update();
}

void CompareView::set_picture(int i, const uint8_t* bgra, int w, int h) {
    QImage img(bgra, w, h, w * 4, QImage::Format_RGB32);   // B, G, R, A bytes
    img = img.copy();                                      // the caller's bytes are not ours
    if (lut_)   // as ThumbStrip: encoded sRGB through the canvas's monitor LUT, rounded
        for (int y = 0; y < img.height(); ++y) {
            auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                const std::array<float, 3> o =
                    display::lut_lookup(*lut_, {qRed(row[x]) / 255.f, qGreen(row[x]) / 255.f, qBlue(row[x]) / 255.f});
                const auto q = [](float v) { return int(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); };
                row[x] = qRgb(q(o[0]), q(o[1]), q(o[2]));
            }
        }
    sides_[size_t(i)].picture = std::move(img);
    update();
}

int CompareView::side_at(QPoint p) const {
    for (int i = 0; i < 2; ++i) {
        const Box b = cell_box(i);
        if (QRect(b.x, b.y, b.w, b.h).contains(p)) return i;
    }
    return -1;
}

void CompareView::resizeEvent(QResizeEvent*) {
    if (on_resize) on_resize();
}

void CompareView::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::RightButton && on_ground) on_ground(e->globalPosition().toPoint());
}

void CompareView::drag_over(QDropEvent* e) {
    int i = accepts_drop ? side_at(e->position().toPoint()) : -1;
    if (i >= 0 && !accepts_drop(i, e->mimeData())) i = -1;
    if (i != drop_) {
        drop_ = i;
        update();
    }
    if (i >= 0) e->acceptProposedAction();
    else e->ignore();
}

void CompareView::dragEnterEvent(QDragEnterEvent* e) { drag_over(e); }
void CompareView::dragMoveEvent(QDragMoveEvent* e) { drag_over(e); }

void CompareView::dragLeaveEvent(QDragLeaveEvent*) {
    drop_ = -1;
    update();
}

void CompareView::dropEvent(QDropEvent* e) {
    drag_over(e);
    const int i = drop_;
    drop_ = -1;
    update();
    if (i >= 0 && on_drop) on_drop(i, e->mimeData());
}

void CompareView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (const int i = side_at(e->position().toPoint()); i >= 0 && sides_[size_t(i)].present && on_open) on_open(i);
}

void CompareView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const theme::Colours& u = ground_ ? *ground_ : style::ui();
    for (int i = 0; i < 2; ++i) {
        const Side& s = sides_[size_t(i)];
        const Box cell = cell_box(i), pic = picture_box(i);
        if (i == 0 && (drop_ == 0 || !s.present)) {   // where a reference goes: dashed while empty, the accent while a drag would be taken
            p.setPen(QPen(style::colour(drop_ == 0 ? kAccent : u.dim), drop_ == 0 ? kCellFrame : 1, drop_ == 0 ? Qt::SolidLine : Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            const double in = kCellFrame / 2.0;
            p.drawRoundedRect(QRectF(cell.x + in, cell.y + in, cell.w - kCellFrame, pic.h - kCellFrame), kCellRadius, kCellRadius);
        }
        if (!s.present) {   // the hint, centred in the picture area; the left one under the word Reference
            const QRectF room(pic.x + 2 * kCellPad, pic.y, pic.w - 4 * kCellPad, pic.h);
            const QString hint = qtr(i == 0 ? Str::CompareDropHere : Str::CompareNoPhoto);
            const QFont sub = style::font(kLabelFont), title = style::font(kOverlayFont);
            const double th = i == 0 ? QFontMetricsF(title).height() + kCellPad : 0;
            const double hh = QFontMetricsF(sub).boundingRect(room, Qt::AlignHCenter | Qt::TextWordWrap, hint).height();
            const double top = room.center().y() - (th + hh) / 2;
            if (i == 0) {
                p.setPen(style::colour(u.title));
                p.setFont(title);
                p.drawText(QRectF(room.x(), top, room.width(), th), Qt::AlignHCenter | Qt::AlignTop, qtr(Str::CompareReference));
            }
            p.setPen(style::colour(u.secondary_text));
            p.setFont(sub);
            p.drawText(QRectF(room.x(), top + th, room.width(), hh), Qt::AlignHCenter | Qt::TextWordWrap, hint);
            continue;
        }
        if (s.current) {   // the current cell's frame, as the grid's
            p.setPen(QPen(style::colour(u.selection_frame), kCellFrame));
            p.setBrush(Qt::NoBrush);
            const double in = kCellFrame / 2.0;
            p.drawRoundedRect(QRectF(cell.x + in, cell.y + in, cell.w - kCellFrame, pic.h - kCellFrame), kCellRadius, kCellRadius);
        }
        if (!s.picture.isNull()) {
            const Box f = fit_in(pic, kCellPad, s.picture.width(), s.picture.height());
            p.drawImage(QRectF(f.x, f.y, f.w, f.h), s.picture);
        }
        // the footer: the file name from the left, elided before the marks; from the right the flag, the label's dot and the stars
        const QRectF foot(cell.x, pic.h, cell.w, kCellFooter);
        const double mid = foot.center().y();
        double right = foot.right() - kFooterPad;
        const PhotoMeta m = s.meta.value_or(PhotoMeta{});
        if (m.flag != Flag::None) {
            right -= kFooterFlag;
            paint_flag(p, QRectF(right, mid - kFooterFlag / 2.0, kFooterFlag, kFooterFlag), m.flag,
                       style::colour(m.flag == Flag::Reject ? u.dim : u.title));
            right -= kFooterGap;
        }
        p.setPen(Qt::NoPen);
        if (m.label != Label::None) {
            right -= kLabelDot;
            p.setBrush(style::colour(kLabelColours[int(m.label) - 1]));
            p.drawEllipse(QRectF(right, mid - kLabelDot / 2.0, kLabelDot, kLabelDot));
            right -= kFooterGap;
        }
        p.setBrush(style::colour(u.secondary_text));
        for (int k = 0; k < m.rating; ++k) {
            right -= kInfoStar;
            p.drawPath(star_path(QPointF(right + kInfoStar / 2.0, mid), kInfoStar / 2.0));
            right -= kInfoStarGap;
        }
        const QFont font = style::font(kSubFont);
        const QFontMetricsF fm(font);
        p.setFont(font);
        p.setPen(style::colour(u.secondary_text));
        const double room = right - kFooterGap - (foot.left() + kFooterPad);
        const QString name = fm.elidedText((i == 0 ? qtr(Str::CompareReference) + QStringLiteral(" · ") : QString()) + QString::fromStdWString(s.name), Qt::ElideMiddle, std::max(0.0, room));
        p.drawText(QPointF(foot.left() + kFooterPad, mid + fm.capHeight() / 2), name);
    }
}

}  // namespace otaru::app
