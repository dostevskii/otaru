#include "app/compare_view.hpp"

#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>
#include <cmath>

#include "app/qtr.hpp"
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

// ---- ViewIcons ----

ViewIcons::ViewIcons(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);   // a key goes to the window, never into a button
    setFixedSize(sizeHint());
}

QSize ViewIcons::sizeHint() const { return {3 * kButtonW + 2 * kButtonGap, kButtonH}; }

QRect ViewIcons::button(Kind k) const { return QRect(int(k) * (kButtonW + kButtonGap), 0, kButtonW, kButtonH); }

void ViewIcons::set_current(std::optional<Kind> k) {
    if (k == current_) return;
    current_ = k;
    update();
}

void ViewIcons::set_tip(Kind k, const QString& text) { tips_[size_t(k)] = text; }

std::optional<ViewIcons::Kind> ViewIcons::at(QPoint p) const {
    for (const Kind k : {Grid, Loupe, Compare})
        if (button(k).contains(p)) return k;
    return std::nullopt;
}

void ViewIcons::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    if (const auto k = at(e->position().toPoint()); k && on_pick) on_pick(*k);
}

void ViewIcons::mouseMoveEvent(QMouseEvent* e) {
    const auto k = at(e->position().toPoint());
    if (k == hover_) return;
    hover_ = k;
    update();
}

void ViewIcons::leaveEvent(QEvent*) {
    hover_.reset();
    update();
}

bool ViewIcons::event(QEvent* e) {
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

void ViewIcons::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    for (const Kind k : {Grid, Loupe, Compare}) {
        const QRectF b = button(k);
        if (hover_ == k) {
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(u.control));
            p.drawRoundedRect(b, kCellRadius, kCellRadius);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(current_ == k ? kAccent : hover_ == k ? u.text : u.secondary_text));
        const QRectF g(b.center().x() - kIconW / 2, b.center().y() - kIconH / 2, kIconW, kIconH);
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
}

// ---- CompareView ----

CompareView::CompareView(QWidget* parent) : QWidget(parent) {
    setFocusPolicy(Qt::NoFocus);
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
    if (e->button() == Qt::RightButton && on_ground) return on_ground(e->globalPosition().toPoint());
    if (e->button() != Qt::LeftButton) return;
    if (const int i = side_at(e->position().toPoint()); i >= 0 && sides_[size_t(i)].present && on_press) on_press(i);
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
        if (!s.present) {   // the hint, centred in the picture area
            p.setPen(style::colour(u.dim));
            p.setFont(style::font(kSubFont));
            p.drawText(QRectF(pic.x + kCellPad, pic.y, pic.w - 2 * kCellPad, pic.h), Qt::AlignCenter | Qt::TextWordWrap,
                       qtr(Str::CompareSelectTwo));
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
        const QString name = fm.elidedText(QString::fromStdWString(s.name), Qt::ElideMiddle, std::max(0.0, room));
        p.drawText(QPointF(foot.left() + kFooterPad, mid + fm.capHeight() / 2), name);
    }
}

}  // namespace otaru::app
