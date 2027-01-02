#include "app/thumb_strip.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QPaintEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumbs.hpp"
#include "app/edited_marks.hpp"
#include "display/display_color.hpp"

namespace otaru::app {

using namespace theme;

namespace {
constexpr double kNoticePadX = 14, kNoticePadY = 5, kNoticeGap = 8;   // plan 14b: the filter's "nothing matches" notice and its button (no design review)
// Owner H3: the grid's selection rectangle - the theme's text colour, a 10 % fill and a 70 % 1 px line (reads on both themes); the autoscroll's tick (ms) and its step (px)
constexpr double kBandFill = 0.10, kBandLine = 0.70;
constexpr int kMoveMs = 30;   // the masonry grid: the shapes of the thumbnails that finish within this are laid out together
constexpr int kBandScrollMs = 30, kBandScrollMin = 6, kBandScrollMax = 48;

// Lightroom's page curl: the corner cut off in the cell's colour, the flap folded over it, a line on the fold.
void paint_copy_curl(QPainter& p, const QRectF& picture, const Colours& u) {
    const QPointF corner = picture.bottomLeft();
    const QPointF up(corner.x(), corner.y() - theme::kCopyCurl), right(corner.x() + theme::kCopyCurl, corner.y());
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(u.card));
    p.drawPolygon(QPolygonF{corner, up, right});
    p.setBrush(style::colour(u.secondary_text));   // the flap: light on both themes, so it reads on a dark and on a light photo
    p.drawPolygon(QPolygonF{up, right, QPointF(right.x(), up.y())});
    p.setPen(QPen(style::colour(u.dim), 1));
    p.drawLine(up, right);
    p.restore();
}

void paint_edited_badge(QPainter& p, const QRectF& disc) {   // P14-R9: three slider lines on the accent
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(kAccent));
    p.drawEllipse(disc);
    p.setPen(QPen(style::colour(kBadgeLineColour), kBadgeLine, Qt::SolidLine, Qt::RoundCap));
    for (int k = 1; k <= 3; ++k) {
        const double y = disc.top() + disc.height() * k / 4.0;
        p.drawLine(QPointF(disc.left() + kBadgeLineInset, y), QPointF(disc.right() - kBadgeLineInset, y));
    }
}

void paint_missing_badge(QPainter& p, const QRectF& disc) {   // plan 28 R3: a white "!" on kDanger
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(kDanger));
    p.drawEllipse(disc);
    p.setPen(style::colour(kBadgeLineColour));
    p.setFont(style::font(kMissingBadgeFont, QFont::Bold));
    p.drawText(disc, Qt::AlignCenter, QStringLiteral("!"));
}
}  // namespace

ThumbStrip::ThumbStrip(ThumbCache& cache, bool grid, QWidget* parent)
    : QWidget(parent), cache_(&cache), grid_(grid), bar_(new QScrollBar(grid ? Qt::Vertical : Qt::Horizontal, this)) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_InputMethodEnabled, false);
    bar_->setFocusPolicy(Qt::NoFocus);
    overlay_scroll_bar(bar_, true);
    bar_->hide();
    connect(bar_, &QScrollBar::valueChanged, this, [this] { scrolled(); });
    band_timer_ = new QTimer(this);
    band_timer_->setInterval(kBandScrollMs);
    connect(band_timer_, &QTimer::timeout, this, [this] {   // the pointer above or below the grid: scroll towards it, faster the further it is
        if (!band_ || !band_->active) return band_timer_->stop();
        const double y = band_->now.y();
        const int step = std::min(kBandScrollMax, kBandScrollMin + int(std::abs(y < 0 ? y : y - height()) / 3));
        if (y < 0) bar_->setValue(bar_->value() - step);
        else if (y > height()) bar_->setValue(bar_->value() + step);
    });
}

void ThumbStrip::set_cache(ThumbCache& cache) {
    cache_ = &cache;
    shown_.clear();
    learned_.clear();
    scrolled();
}

void ThumbStrip::set_lut(std::shared_ptr<const display::DisplayLut> lut) {
    lut_ = std::move(lut);
    shown_.clear();
    scrolled();   // fix round 1 (M1): with on_wish, so a picture the cache let go is made again
}

void ThumbStrip::set_photos(const std::vector<PhotoRef>& photos, std::vector<std::string> keys, int scroll) {
    band_end();   // a rectangle from the old photos' cells
    photos_ = photos;
    if (keys.size() != photos_.size()) {
        keys.clear();
        for (const PhotoRef& p : photos_) keys.push_back(photo_key(p));
    }
    keys_ = std::move(keys);
    index_.clear();
    for (size_t i = 0; i < keys_.size(); ++i) index_.emplace(keys_[i], i);
    work_out_missing();
    current_.reset();
    selection_.clear();
    std::erase_if(shown_, [&](const auto& s) { return !index_.contains(s.first); });   // the others need no second scaling
    work_out_aspects();
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        bar_->setValue(scroll);
    }
    scrolled();
}

void ThumbStrip::work_out_missing() {
    missing_cell_.assign(missing_.empty() ? 0 : photos_.size(), 0);
    if (missing_.empty()) return;
    for (size_t i = 0; i < photos_.size(); ++i) missing_cell_[i] = missing_.contains(wide(normal_path(photos_[i].path)));
}

void ThumbStrip::set_missing(std::unordered_set<std::wstring> paths) {
    missing_ = std::move(paths);
    work_out_missing();
    update();
}

void ThumbStrip::set_current(size_t i) {
    if (i >= keys_.size()) return;
    current_ = i;
    update();
    bar_->setValue(scroll_showing(layout_, i, scroll(), width(), height()));   // scrolled() when it moves
}

void ThumbStrip::set_cell(int px) {
    px = clamp_grid_cell(px);
    if (!grid_ || px == cell_) return;
    cell_ = px;
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        if (current_) bar_->setValue(scroll_showing(layout_, *current_, scroll(), width(), height()));
    }
    keep();   // the pictures for the new cell, the visible ones first
    update();
}

void ThumbStrip::set_masonry(bool on) {
    if (!grid_ || on == masonry_) return;
    band_end();   // a rectangle over the other layout's cells
    masonry_ = on;
    setMouseTracking(on);   // the marks under the pointer
    hover_.reset();
    work_out_aspects();
    shown_.clear();   // another picture size for a tall photo
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        bar_->setValue(current_ ? scroll_showing(layout_, *current_, 0, width(), height()) : 0);
    }
    scrolled();
}

void ThumbStrip::work_out_aspects() {
    aspects_.clear();
    if (!masonry_) return;
    aspects_.reserve(photos_.size());
    for (size_t i = 0; i < photos_.size(); ++i) {
        const auto it = learned_.find(keys_[i]);
        aspects_.push_back(it != learned_.end() ? it->second : on_aspect ? on_aspect(photos_[i]) : 0.f);
    }
}

bool ThumbStrip::learn(size_t i, const Thumb& t) {
    if (!masonry_ || !t.error.empty() || t.width <= 0 || t.height <= 0) return false;
    const float a = float(t.width) / float(t.height);
    learned_[keys_[i]] = a;
    if (aspects_[i] == a) return false;
    const Box before = cell_box(layout_, i);
    aspects_[i] = a;
    // the same height to the pixel (a thumbnail's rounding against the file's own size): nothing moves
    return masonry_height(a, before.w) != before.h;
}

void ThumbStrip::lay_out_again() {
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    const int from = a < b ? cell_box(layout_, a).y - scroll() : 0;
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        if (a < b) bar_->setValue(cell_box(layout_, a).y - from);
    }
    update();
    if (band_ && band_->active) band_update();
}

bool ThumbStrip::holds(const std::string& key) const { return index_.contains(key); }

void ThumbStrip::set_marks(const EditedMarks* marks) {
    marks_ = marks;
    update();
}

void ThumbStrip::mark_ready(const std::string& key) {
    const auto at = index_.find(key);
    if (at == index_.end()) return;
    const Box c = cell_rect(at->second);
    update(c.x, c.y, c.w, c.h);
}

void ThumbStrip::thumb_ready(const std::string& key) {
    const auto at = index_.find(key);
    if (at == index_.end() || !isVisible()) return;   // hidden: keep() takes it from the cache when shown
    const auto [first, end] = kept();
    if (at->second < first || at->second >= end) return;   // keep() takes it from the cache when it comes near
    std::shared_ptr<const Thumb> t = cache_->get(key);
    if (!t) return;   // not in this cache: an older one's
    if (learn(at->second, *t)) {   // the cells move, once for a burst of them; keep() then queues this one's picture
        if (std::exchange(moving_, true)) return;
        QTimer::singleShot(kMoveMs, this, [this] {
            moving_ = false;
            lay_out_again();
            scrolled();
        });
        return;
    }
    // Scaled by the queued fill, kFillBudget an event, never here: a burst of finished thumbnails handled in one go
    // froze the UI 135-184 ms on 3,708 photos (plan 9 task 10). A visible cell's goes first, so it is not starved.
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    if (at->second >= a && at->second < b) pending_.emplace_front(key, std::move(t));
    else pending_.emplace_back(key, std::move(t));
    post_fill();
}

std::vector<PhotoRef> ThumbStrip::wanted() const {
    std::vector<PhotoRef> v;
    for (const size_t i : order()) v.push_back(photos_[i]);
    return v;
}

std::vector<size_t> ThumbStrip::order() const {
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    const size_t n = b - a;
    std::vector<size_t> v;
    for (size_t i = a; i < std::min(keys_.size(), b + n); ++i) v.push_back(i);
    for (size_t i = a; i > a - std::min(a, n); --i) v.push_back(i - 1);
    return v;
}

std::vector<std::string> ThumbStrip::visible_keys() const {
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    return {keys_.begin() + ptrdiff_t(a), keys_.begin() + ptrdiff_t(b)};
}

ThumbStrip::Cell ThumbStrip::cell(size_t i) const {
    const auto it = i < keys_.size() ? shown_.find(keys_[i]) : shown_.end();
    return it == shown_.end() ? Cell::Waiting : it->second.image.isNull() ? Cell::NoPreview : Cell::Picture;
}

Box ThumbStrip::cell_rect(size_t i) const {
    Box c = cell_box(layout_, i);
    (grid_ ? c.y : c.x) -= scroll();
    return c;
}

Box ThumbStrip::picture_box(size_t i) const {
    const Box c = cell_rect(i);
    const auto it = i < keys_.size() ? shown_.find(keys_[i]) : shown_.end();
    if (it != shown_.end() && !it->second.image.isNull()) return {c.x + it->second.box.x, c.y + it->second.box.y, it->second.box.w, it->second.box.h};
    return masonry_ ? c : fit_in(picture_area(c), kCellPad, 3, 2);
}

int ThumbStrip::scroll() const { return bar_->value(); }

std::pair<size_t, size_t> ThumbStrip::kept() const {
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    const size_t n = b - a;
    return {a - std::min(a, n), std::min(keys_.size(), b + n)};
}

void ThumbStrip::lay_out() {
    // The bar's lane (kStripScrollBar, always kept, so the cells do not change size when it appears) is not the cells':
    // along the strip's bottom the cells are that much lower, along the grid's right it takes that much of the columns.
    // P14b-R13: the footer under each picture is part of the cell. The strip's card is kCellFooter higher than it was, so what is
    // left for the picture's square (115) is what it was before the footer
    if (masonry_) layout_ = masonry_layout(aspects_, width() - kStripScrollBar - kMasonryGap / 2, cell_);
    else layout_ = grid_layout(keys_.size(), grid_ ? width() - kStripScrollBar : width(),
                          grid_ ? height() : height() - kStripScrollBar - kCellFooter, cell_, !grid_);
    const int view = grid_ ? height() : width();
    const int end = std::max(0, (grid_ ? layout_.content_h : layout_.content_w) - view);
    bar_->setGeometry(grid_ ? QRect(width() - kStripScrollBar, 0, kStripScrollBar, height())
                            : QRect(0, height() - kStripScrollBar, width(), kStripScrollBar));
    bar_->setRange(0, end);
    bar_->setPageStep(std::max(1, view));
    bar_->setSingleStep((grid_ ? layout_.cell + kCellFooter : layout_.cell) + kCellGap);
    bar_->setVisible(end > 0);
}

void ThumbStrip::scrolled() {
    if (hover_) set_hover(std::nullopt);   // another cell is under the pointer: the next move tells
    keep();
    update();
    if (band_ && band_->active) band_update();   // the rectangle is in content coordinates: other cells are under it
    if (on_wish) on_wish();
}

void ThumbStrip::keep() {
    const double dpr = devicePixelRatioF();
    if (dpr != shown_dpr_ || layout_.cell != shown_cell_) {   // made for another ratio or cell
        if (masonry_) for (auto& [key, s] : shown_) s.from.reset();   // the columns stretch with the window: the old ones until the new are made
        else shown_.clear();
    }
    shown_dpr_ = dpr, shown_cell_ = layout_.cell;
    if (masonry_ && isVisible())   // the shapes first: a cell's height is its picture's. Each round learns every kept cell, so it ends
        for (bool moved = true; moved;) {
            moved = false;
            for (const size_t i : order())
                if (const std::shared_ptr<const Thumb> t = cache_->get(keys_[i])) moved |= learn(i, *t);
            if (moved) lay_out_again();
        }
    const auto [first, end] = kept();
    std::erase_if(shown_, [&](const auto& s) {
        const size_t i = index_.at(s.first);
        return i < first || i >= end;
    });
    // Every kept picture the cache has is taken now (marked recently used, its pixels held): the cache's wish leaves
    // out what it holds, so one it let go before fill() came to it would never be made again.
    pending_.clear();
    if (!isVisible()) return;   // showEvent keeps
    for (const size_t i : order())
        if (std::shared_ptr<const Thumb> t = cache_->get(keys_[i]))
            if (const auto it = shown_.find(keys_[i]); it == shown_.end() || it->second.from.lock() != t) pending_.emplace_back(keys_[i], std::move(t));
    fill();
}

void ThumbStrip::post_fill() {
    if (std::exchange(fill_posted_, true)) return;   // one queued at a time
    QMetaObject::invokeMethod(
        this,
        [this] {
            fill_posted_ = false;
            fill();
        },
        Qt::QueuedConnection);
}

void ThumbStrip::fill() {
    if (!isVisible()) return pending_.clear();   // hidden meanwhile: showEvent keeps
    ++fills_;
    const auto start = std::chrono::steady_clock::now();
    for (; !pending_.empty(); pending_.pop_front()) {
        if (std::chrono::steady_clock::now() - start >= kFillBudget) {   // the rest in a later event
            post_fill();
            return;
        }
        const auto& [key, thumb] = pending_.front();
        // Already shown (an earlier entry for it came first), unless that was "No preview" and this is a picture
        // (Task 10 fix round 1, M5), or (plan 14b task 8) it was scaled from another picture of the cache: the film thumbnail put
        // after the embedded one, or dropped again. The old picture stays on screen until this one is scaled.
        const auto it = shown_.find(key);
        const bool picture = thumb->error.empty() && thumb->width > 0 && thumb->height > 0;
        if (it != shown_.end() && !(it->second.image.isNull() && picture) && !(picture && it->second.from.lock() != thumb)) continue;
        const size_t i = index_.at(key);
        shown_[key] = shown_of(*thumb, i);
        shown_[key].from = thumb;
        const Box c = cell_rect(i);
        update(c.x, c.y, c.w, c.h);
    }
}

namespace {
// P14b-R13: the line under a cell's picture. Stars filled from the left, then from the right the flag (a pennant on a pole, white
// for a pick; a thin cross for a reject) and, left of its place, the colour label's dot. `f` is footer_box() in widget px.
void paint_footer(QPainter& p, const QRectF& f, const PhotoMeta& m, const Colours& u) {
    const double mid = f.center().y();
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(u.secondary_text));
    const int star = footer_star_size(int(f.width()));   // smaller in a narrow cell: never over the dot
    for (int k = 0; k < m.rating; ++k)
        p.drawPath(star_path(QPointF(f.left() + kFooterPad + star / 2.0 + k * (star + kFooterStarGap), mid), star / 2.0));
    const double right = f.right() - kFooterPad, flag_left = right - kFooterFlag;
    if (m.label != Label::None) {
        p.setBrush(style::colour(kLabelColours[int(m.label) - 1]));
        const double x = footer_dot_x({int(f.left()), 0, int(f.width()), 0});
        p.drawEllipse(QRectF(x, mid - kLabelDot / 2.0, kLabelDot, kLabelDot));
    }
    paint_flag(p, QRectF(flag_left, mid - kFooterFlag / 2.0, kFooterFlag, kFooterFlag), m.flag,
               style::colour(m.flag == Flag::Reject ? u.dim : u.title));
}
}  // namespace

ThumbStrip::Shown ThumbStrip::shown_of(const Thumb& t, size_t i) const {
    if (!t.error.empty() || t.width <= 0 || t.height <= 0) return Shown{};
    const Box c = cell_box(layout_, i);
    const float aspect = float(t.width) / float(t.height);
    const Box f = !masonry_ ? fit_in({0, 0, layout_.cell, c.h - kCellFooter}, kCellPad, t.width, t.height)
                  : aspect < kMasonryNarrow || aspect > kMasonryWide ? fit_in({0, 0, c.w, c.h}, 0, t.width, t.height)
                                                                     : Box{0, 0, c.w, c.h};   // all of it: no rounding's line at an edge
    const double dpr = devicePixelRatioF();
    const QImage src(t.bgra.data(), t.width, t.height, t.width * 4, QImage::Format_RGB32);   // B, G, R, A bytes
    const QSize size(std::max(1, int(std::lround(f.w * dpr))), std::max(1, int(std::lround(f.h * dpr))));
    // scaled() to the same size shares src's pixels, which t owns: copied then
    QImage img = size == src.size() ? src.copy() : src.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (lut_)   // P9-R28: as the canvas shows the photo (encoded sRGB through the same LUT, rounded)
        for (int y = 0; y < img.height(); ++y) {
            auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                const std::array<float, 3> o = display::lut_lookup(
                    *lut_, {qRed(row[x]) / 255.f, qGreen(row[x]) / 255.f, qBlue(row[x]) / 255.f});
                const auto q = [](float v) { return int(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); };
                row[x] = qRgb(q(o[0]), q(o[1]), q(o[2]));
            }
        }
    img.setDevicePixelRatio(dpr);
    return Shown{std::move(img), f, layout_.cell, {}};
}

bool ThumbStrip::event(QEvent* e) {
    if (e->type() == QEvent::DevicePixelRatioChange) scrolled();   // as set_lut
    return QWidget::event(e);
}

void ThumbStrip::showEvent(QShowEvent*) {
    keep();
    update();
}

void ThumbStrip::resizeEvent(QResizeEvent*) {
    {
        const QSignalBlocker quiet(bar_);
        lay_out();
        if (current_) bar_->setValue(scroll_showing(layout_, *current_, scroll(), width(), height()));
    }
    scrolled();
}

void ThumbStrip::set_notice(const QString& text, const QString& button) {
    if (text == notice_text_ && button == notice_button_) return;
    notice_text_ = text;
    notice_button_ = button;
    update();
}

void ThumbStrip::set_ground(const Colours& c) {
    ground_ = c;
    bar_->setProperty("mark", c.text);
    update();
}

// The text centred a little above the middle, the button under it (a pill of the text's width and the sub font's height)
QRectF ThumbStrip::notice_button_rect() const {
    const QFontMetricsF fm(style::font(kSubFont));
    const double w = fm.horizontalAdvance(notice_button_) + 2 * kNoticePadX, h = fm.height() + 2 * kNoticePadY;
    return QRectF((width() - w) / 2, height() / 2 + kNoticeGap, w, h);
}

void ThumbStrip::paint_notice(QPainter& p) const {
    const Colours& u = ui();
    p.setFont(style::font(kSubFont));
    const QFontMetricsF fm(p.font());
    const QRectF button = notice_button_rect();
    p.setPen(style::colour(u.dim));
    p.drawText(QRectF(0, button.top() - kNoticeGap - fm.height(), width(), fm.height()), Qt::AlignCenter, notice_text_);
    p.setPen(QPen(style::colour(u.rule), 1));
    p.setBrush(style::colour(u.field));
    p.drawRoundedRect(button, button.height() / 2, button.height() / 2);
    p.setPen(style::colour(u.text));
    p.drawText(button, Qt::AlignCenter, notice_button_);
}

void ThumbStrip::set_hover(std::optional<size_t> i) {
    if (i == hover_) return;
    for (const auto& k : {hover_, i})
        if (k && *k < layout_.count) {
            const Box c = cell_rect(*k);
            update(c.x, c.y, c.w, c.h);
        }
    hover_ = i;
}

void ThumbStrip::leaveEvent(QEvent* e) {
    set_hover(std::nullopt);
    QWidget::leaveEvent(e);
}

// The picture alone (owner 2026-12-30: for looking at the photos); its marks only under the pointer. A rejected photo stays dimmed and a
// missing one keeps its "!".
void ThumbStrip::paint_masonry_cell(QPainter& p, size_t i, const Box& c) const {
    const Colours& u = ui();
    const QRectF cell(c.x, c.y, c.w, c.h);
    const bool current = i == current_;
    if (current || selection_.contains(i)) {
        const double off = kMasonryRingGap + kMasonryRing / 2.0;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(style::colour(current ? u.selection_frame : theme::cell_selected_colour(u)), kMasonryRing, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.drawRect(cell.adjusted(-off, -off, off, off));
    }
    p.setPen(Qt::NoPen);
    const auto it = shown_.find(keys_[i]);
    QRectF picture = style::snapped(p, cell);
    if (it != shown_.end() && !it->second.image.isNull()) {
        const Shown& s = it->second;
        if (s.cell == layout_.cell && s.box.h <= c.h) {   // at its own size from a whole device px
            picture = style::snapped(p, QRectF(c.x + s.box.x, c.y + s.box.y, s.box.w, s.box.h));
            p.drawImage(picture.topLeft(), s.image);
        } else {
            p.drawImage(picture, s.image);
        }
    } else {
        p.fillRect(picture, style::colour(u.plot));
        if (it != shown_.end()) {   // else still to come
            p.setFont(style::font(kSubFont));
            p.setPen(style::colour(u.dim));
            p.drawText(picture, Qt::AlignCenter, qtr(Str::ThumbNoPreview));
        }
    }
    const std::optional<PhotoMeta> info = marks_ ? marks_->meta(keys_[i]) : std::nullopt;
    if (info && info->flag == Flag::Reject) p.fillRect(picture, QColor(0, 0, 0, int(std::lround(kRejectDim * 255))));
    if (i == hover_) {
        const bool edited = marks_ && marks_->get(keys_[i]).value_or(false);
        if (edited || (info && (info->rating > 0 || info->label != Label::None || info->flag != Flag::None))) {
            const double h = std::min(double(kMasonryShade), picture.height());
            QLinearGradient shade(0, picture.bottom() - h, 0, picture.bottom());
            shade.setColorAt(0, QColor(0, 0, 0, 0));
            shade.setColorAt(1, QColor(0, 0, 0, 170));
            p.fillRect(QRectF(picture.left(), picture.bottom() - h, picture.width(), h), shade);
        }
        if (info) {
            Colours on = kDarkGray;   // over the dark shade on both themes
            on.secondary_text = on.title = on.dim = 0xFFFFFF;
            p.save();
            paint_footer(p, QRectF(picture.left(), picture.bottom() - kCellFooter - kBadgeInset, picture.width(), kCellFooter), *info, on);
            p.restore();
        }
        if (edited) paint_edited_badge(p, QRectF(picture.right() - kBadgeInset - kBadge, picture.top() + kBadgeInset, kBadge, kBadge));
        if (i < photos_.size() && photos_[i].copy != 0) paint_copy_curl(p, picture, u);
    }
    if (i < missing_cell_.size() && missing_cell_[i]) paint_missing_badge(p, QRectF(picture.left() + kBadgeInset, picture.top() + kBadgeInset, kBadge, kBadge));
}

void ThumbStrip::paintEvent(QPaintEvent* e) {
    QPainter p(this);
    const Colours& u = ui();
    p.setRenderHint(QPainter::Antialiasing);   // the current cell's corners; the rest on whole device px
    if (!notice_text_.isEmpty()) return paint_notice(p);   // P14b-R11: nothing matches the filter
    const auto [a, b] = visible_cells(layout_, scroll(), width(), height());
    for (size_t i = a; i < b; ++i) {
        const Box c = cell_rect(i);
        const QRectF cell(c.x, c.y, c.w, c.h);
        if (masonry_) {
            constexpr int ring = kMasonryRingGap + kMasonryRing;
            if (e->rect().intersects(cell.toAlignedRect().adjusted(-ring, -ring, ring, ring))) paint_masonry_cell(p, i, c);
            continue;
        }
        if (!e->rect().intersects(cell.toAlignedRect())) continue;
        const bool current = i == current_;
        if (current || selection_.contains(i)) {   // the current cell's frame wins over a selected one's
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(current ? u.selection_frame : theme::cell_selected_colour(u)));
            p.drawRoundedRect(style::snapped(p, cell), kCellRadius, kCellRadius);
            p.setBrush(style::colour(u.card));
            p.drawRoundedRect(style::snapped(p, cell.adjusted(kCellFrame, kCellFrame, -kCellFrame, -kCellFrame)),
                              kCellRadius - kCellFrame, kCellRadius - kCellFrame);
        }
        const auto it = shown_.find(keys_[i]);
        const std::optional<PhotoMeta> info = marks_ ? marks_->meta(keys_[i]) : std::nullopt;   // P14b-R13
        QRectF picture;   // where the picture or its placeholder is, for the reject dimming
        const auto label_frame = [&] {   // under the picture
            if (grid_ || !info || info->label == Label::None) return;
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(kLabelColours[int(info->label) - 1]));
            p.drawRect(style::snapped(p, picture.adjusted(-kLabelFrame, -kLabelFrame, kLabelFrame, kLabelFrame)));
        };
        if (it != shown_.end() && !it->second.image.isNull()) {   // at its own size from a whole device px
            const Box& f = it->second.box;
            picture = style::snapped(p, QRectF(c.x + f.x, c.y + f.y, f.w, f.h));
            label_frame();
            p.drawImage(picture.topLeft(), it->second.image);
        } else {
            const Box f = fit_in(picture_area(c), kCellPad, 3, 2);   // the footer is under it
            const QRectF r = style::snapped(p, QRectF(f.x, f.y, f.w, f.h));
            picture = r;
            label_frame();
            p.fillRect(r, style::colour(u.plot));
            if (it != shown_.end()) {   // else still to come
                p.setFont(style::font(kSubFont));
                p.setPen(style::colour(u.dim));
                p.drawText(r, Qt::AlignCenter, qtr(Str::ThumbNoPreview));
            }
        }
        if (info && info->flag == Flag::Reject) p.fillRect(picture, QColor(0, 0, 0, int(std::lround(kRejectDim * 255))));   // Lightroom's
        if (i < photos_.size() && photos_[i].copy != 0) paint_copy_curl(p, picture, u);
        if (info) {   // no info yet: the line is empty
            const Box fb = footer_box(c);
            p.save();
            paint_footer(p, QRectF(fb.x, fb.y, fb.w, fb.h), *info, u);
            p.restore();
        }
        if (marks_ && marks_->get(keys_[i]).value_or(false)) {   // P14-R9: the edited badge, three slider lines on the accent
            const Box bb = badge_box(c);
            paint_edited_badge(p, QRectF(bb.x, bb.y, bb.w, bb.h));
        }
        if (i < missing_cell_.size() && missing_cell_[i]) {   // plan 28 R3 / C15: a white "!" on kDanger, top right
            const Box mb = missing_badge_box(c);
            paint_missing_badge(p, QRectF(mb.x, mb.y, mb.w, mb.h));
        }
    }
    if (band_ && band_->active) {   // Owner H3: the selection rectangle over the cells
        const QRectF r = band_rect().adjusted(0.5, 0.5, -0.5, -0.5);
        p.setBrush(style::colour(u.text, kBandFill));
        p.setPen(QPen(style::colour(u.text, kBandLine), 1));
        p.drawRect(r);
    }
}

void ThumbStrip::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton) return QWidget::mousePressEvent(e);
    const QPointF at = e->position();
    press_.reset();
    if (!notice_text_.isEmpty()) {   // the cells are not drawn: a press is on the button or nothing
        if (e->button() == Qt::LeftButton && notice_button_rect().contains(at) && on_notice) on_notice();
        if (e->button() == Qt::RightButton && on_ground) on_ground(e->globalPosition().toPoint());
        return;
    }
    band_end();
    const auto i = cell_at(layout_, scroll(), int(std::floor(at.x())), int(std::floor(at.y())));
    if (!i) {   // empty space: a click clears the selection, a drag draws the rectangle (the grid; both on the release / the moves)
        if (grid_ && on_band && e->button() == Qt::LeftButton) {
            std::vector<int> base;
            for (const size_t k : selection_.indices()) base.push_back(int(k));
            band_ = Band{QPointF(at.x(), at.y() + scroll()), at, e->modifiers(), std::move(base), std::nullopt, false};
        }
        if (e->button() == Qt::RightButton && on_ground) on_ground(e->globalPosition().toPoint());
        return;
    }
    if (e->button() == Qt::RightButton) {
        if (on_context) on_context(*i, e->globalPosition().toPoint());
        return;
    }
    if (on_drag) {   // plan 15b task 4: a drag may follow; a plain press on a picked cell of several keeps them until the release
        press_ = Press{at, *i, false};
        // the strip's (Compare): any plain press waits, or the photo dragged to the reference would become the current one first
        if (e->modifiers() == Qt::NoModifier && (!grid_ || (selection_.contains(*i) && selection_.count() > 1))) {
            press_->held = true;
            return;
        }
    }
    if (on_activate) on_activate(*i, e->modifiers());
}

void ThumbStrip::band_end() {
    if (!band_) return;
    band_.reset();
    band_timer_->stop();
    update();
}

QRectF ThumbStrip::band_rect() const {
    const QPointF from(band_->start.x(), band_->start.y() - scroll());
    return QRectF(from, band_->now).normalized().intersected(QRectF(rect()));
}

void ThumbStrip::band_update() {
    const double top = std::min(band_->start.y(), band_->now.y() + scroll()), bottom = std::max(band_->start.y(), band_->now.y() + scroll());
    const double left = std::min(band_->start.x(), band_->now.x()), right = std::max(band_->start.x(), band_->now.x());
    std::vector<int> cells;
    const int from = std::max(0, int(std::floor(top)) - 1);
    const auto [a, z] = visible_cells(layout_, from, width(), int(std::ceil(bottom)) + 2 - from);
    for (size_t i = a; i < z; ++i) {
        const Box b = cell_box(layout_, i);   // inclusive edges: a rectangle one px high still touches
        if (b.x <= right && b.x + b.w >= left && b.y <= bottom && b.y + b.h >= top) cells.push_back(int(i));
    }
    if (band_->mods & (Qt::ControlModifier | Qt::ShiftModifier)) {   // adds to the selection taken at the press
        std::vector<int> all(band_->base);
        all.insert(all.end(), cells.begin(), cells.end());
        std::sort(all.begin(), all.end());
        all.erase(std::unique(all.begin(), all.end()), all.end());
        cells = std::move(all);
    }
    update();
    if (band_->last && *band_->last == cells) return;
    band_->last = cells;
    if (on_band) on_band(std::move(cells), band_->mods);
}

void ThumbStrip::mouseMoveEvent(QMouseEvent* e) {
    if (band_) {
        if (!(e->buttons() & Qt::LeftButton)) return band_end();   // the release was lost: no rectangle stays
        band_->now = e->position();
        if (!band_->active) {
            if ((band_->now - QPointF(band_->start.x(), band_->start.y() - scroll())).manhattanLength() < QApplication::startDragDistance()) return;
            band_->active = true;
            band_timer_->start();
        }
        return band_update();
    }
    if (masonry_ && e->buttons() == Qt::NoButton)
        set_hover(notice_text_.isEmpty() ? cell_at(layout_, scroll(), int(std::floor(e->position().x())), int(std::floor(e->position().y()))) : std::nullopt);
    if (!press_ || !(e->buttons() & Qt::LeftButton)) return QWidget::mouseMoveEvent(e);
    if ((e->position() - press_->at).manhattanLength() < QApplication::startDragDistance()) return;
    const size_t cell = press_->cell;
    press_.reset();   // the drag is the press's end: no release activation
    if (const auto drag = on_drag) drag(cell);   // a copy: the drop may change the view, which takes on_drag away
}

void ThumbStrip::mouseReleaseEvent(QMouseEvent* e) {
    if (band_ && e->button() == Qt::LeftButton) {
        const bool drawn = band_->active;
        const Qt::KeyboardModifiers mods = band_->mods;
        band_end();
        if (!drawn && !(mods & (Qt::ControlModifier | Qt::ShiftModifier)) && on_band) on_band({}, Qt::NoModifier);   // a click on empty space
        return;
    }
    if (e->button() != Qt::LeftButton || !press_) return QWidget::mouseReleaseEvent(e);
    const Press p = *press_;
    press_.reset();
    if (p.held && on_activate) on_activate(p.cell, Qt::NoModifier);
}

QPixmap ThumbStrip::drag_pixmap(size_t i, size_t count) const {
    const double dpr = devicePixelRatioF();
    const int side = layout_.cell;
    QPixmap pm(QSize(side, masonry_ ? cell_box(layout_, i).h : side) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const auto it = i < keys_.size() ? shown_.find(keys_[i]) : shown_.end();
    if (it != shown_.end() && !it->second.image.isNull()) {
        const Box f = it->second.box;
        p.drawImage(QPointF(f.x, f.y), it->second.image);
    } else {
        p.fillRect(QRectF(0, 0, side, pm.height() / dpr), style::colour(style::ui().plot));
    }
    if (count > 1) {   // the number of photos: an accent pill at the top right
        const QFont font = style::font(kSubFont);
        const QFontMetricsF m(font);
        const QString text = QString::number(count);
        const double h = kBadge + 4, w = std::max(h, m.horizontalAdvance(text) + 10);
        const QRectF pill(side - w - kBadgeInset, kBadgeInset, w, h);
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(kAccent));
        p.drawRoundedRect(pill, h / 2, h / 2);
        p.setFont(font);
        p.setPen(style::colour(kBadgeLineColour));
        p.drawText(pill, Qt::AlignCenter, text);
    }
    return pm;
}

void ThumbStrip::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mouseDoubleClickEvent(e);
    const QPointF at = e->position();
    if (const auto i = cell_at(layout_, scroll(), int(std::floor(at.x())), int(std::floor(at.y()))); i && on_open)
        on_open(*i);
}

void ThumbStrip::wheelEvent(QWheelEvent* e) { QCoreApplication::sendEvent(bar_, e); }

void StripCard::set_head(std::wstring text) {
    if (text == head_) return;
    head_ = std::move(text);
    update();
}

void StripCard::set_busy(double fraction, std::wstring text) {
    if (fraction == busy_ && text == busy_text_) return;
    busy_ = fraction < 0 ? -1 : std::min(fraction, 1.0);
    busy_text_ = busy_ < 0 ? std::wstring() : std::move(text);
    update();
}

namespace {
// the bar: a track and, over it, the accent up to `fraction`; both rounded
void paint_bar(QPainter& p, const QRectF& r, double fraction) {
    p.save();   // the pen is the caller's: the texts drawn after the bar need the pen it clears (task 8b fix 1)
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(style::colour(style::ui().track));
    p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    p.setBrush(style::colour(kAccent));
    p.drawRoundedRect(QRectF(r.x(), r.y(), std::max(r.height(), r.width() * fraction), r.height()), r.height() / 2, r.height() / 2);
    p.restore();
}
}  // namespace

void StripCard::paintEvent(QPaintEvent* e) {
    Card::paintEvent(e);
    if (head_.empty() && busy_ < 0) return;
    QPainter p(this);
    const QFont f = style::font(kInfoFont);
    const QFontMetricsF m(f);
    p.setFont(f);
    p.setPen(style::colour(style::ui().secondary_text));
    const double base = kCardInset + kInfoHeight / 2.0 + m.capHeight() / 2;   // cap height centred
    double right = width() - double(kInfoPad);
    if (busy_ >= 0) {   // P14b-R16: bar, then its text to the left of it
        constexpr double kBarWidth = 96, kBarHeight = 5;
        paint_bar(p, QRectF(right - kBarWidth, kCardInset + (kInfoHeight - kBarHeight) / 2.0, kBarWidth, kBarHeight), busy_);
        const QString t = QString::fromStdWString(busy_text_);
        right -= kBarWidth + kInfoGap;
        const double w = m.horizontalAdvance(t);
        p.drawText(QPointF(right - w, base), t);
        right -= w + kInfoGap;
    }
    if (!head_.empty())
        p.drawText(QPointF(kInfoPad, base), m.elidedText(QString::fromStdWString(head_), Qt::ElideRight, std::max(0.0, right - kInfoPad)));
}

BusyLine::BusyLine(QWidget* parent) : QWidget(parent) {
    setFixedHeight(3);
    hide();
}

void BusyLine::set_fraction(double fraction) {
    fraction_ = fraction < 0 ? -1 : std::min(fraction, 1.0);
    setVisible(fraction_ >= 0);
    update();
}

void BusyLine::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paint_bar(p, QRectF(rect()), std::max(fraction_, 0.0));
}

}  // namespace otaru::app
