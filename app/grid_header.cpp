#include "app/grid_header.hpp"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QStringList>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <cmath>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_layout.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {
constexpr Flag kFlags[] = {Flag::Pick, Flag::None, Flag::Reject};   // the Library > Filter menu's order
constexpr Label kLabels[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};
constexpr RatingOp kOps[] = {RatingOp::AtLeast, RatingOp::AtMost, RatingOp::Equal};
constexpr const wchar_t* kOpGlyph[] = {L"≥", L"≤", L"="};
constexpr double kChipWide = kHeadChip + 4, kStarChip = 16, kEditedPad = 6;   // a flag's chip, a star's, the room round an Edited word
constexpr double kKeywordChipMax = 160;   // P26-R5: the keyword chip is elided here
constexpr int kSearchDelayMs = 300, kSearchMaxLength = 256;   // P26-R1

template <class T>
PhotoFilter toggled(PhotoFilter f, std::set<T> PhotoFilter::*set, T value) {
    if ((f.*set).contains(value)) (f.*set).erase(value);
    else (f.*set).insert(value);
    return f;
}
}  // namespace

PhotoFilter filter_toggle_flag(PhotoFilter f, Flag x) { return toggled(std::move(f), &PhotoFilter::flags, x); }
PhotoFilter filter_toggle_label(PhotoFilter f, Label x) { return toggled(std::move(f), &PhotoFilter::labels, x); }

PhotoFilter filter_click_star(PhotoFilter f, int star) {
    if (f.rating == star) f.op = RatingOp::AtLeast, f.rating = 0;
    else f.rating = star;
    return f;
}

PhotoFilter filter_cycle_op(PhotoFilter f) {
    f.op = kOps[(size_t(f.op) + 1) % 3];
    return f;
}

PhotoFilter filter_toggle_edited(PhotoFilter f, bool edited) {
    if (f.edited == edited) f.edited.reset();
    else f.edited = edited;
    return f;
}

PhotoFilter filter_cleared(PhotoFilter f) {
    const bool enabled = f.enabled;
    f = PhotoFilter{};
    f.enabled = enabled;
    return f;
}

std::wstring grid_count_text(size_t, size_t, size_t selected, const FilterResult& r, const PhotoFilter& filter) {
    std::vector<std::wstring> pieces = filtered_count_pieces(r, filter);
    if (selected > 0) {
        const std::wstring_view t = tr(Str::StripSelected);   // "· %1 selected"
        pieces[0] += L" " + QString::fromWCharArray(t.data(), qsizetype(t.size())).arg(QString::fromStdWString(count_text(selected))).toStdWString();
    }
    std::wstring out;
    for (const std::wstring& piece : pieces) out += (out.empty() ? L"" : L" · ") + piece;
    return out;
}

PhotoFilter filter_without_keywords(PhotoFilter f) {
    f.keywords.clear();
    return f;
}

GridHeader::GridHeader(QWidget* parent)
    : QWidget(parent), sort_box_(new ChoiceBox(this)), search_(new FieldEdit(this)), search_timer_(new QTimer(this)), cell_(kGridCell) {
    setFixedHeight(kGridHeadHeight);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);   // a long count never widens the window
    setFocusPolicy(Qt::NoFocus);
    sort_box_->setFocusPolicy(Qt::NoFocus);
    sort_box_->addItems({QString(), QString()});
    connect(sort_box_, &QComboBox::activated, this, [this](int i) {
        if (on_sort) on_sort({i == 1 ? SortKey::Time : SortKey::Name, sort_.desc});
    });
    search_->setFixedHeight(int(std::ceil(kComboHeight)));   // the sort box's height
    search_->setFont(style::font(kSubFont));   // the header's text size (the chips'), not the panel boxes' 13
    search_->set_strong_edge(true);
    search_->setMaxLength(kSearchMaxLength);
    search_->setClearButtonEnabled(true);
    search_->installEventFilter(this);
    search_timer_->setSingleShot(true);
    search_timer_->setInterval(kSearchDelayMs);
    connect(search_timer_, &QTimer::timeout, this, [this] { commit_search(); });
    connect(search_, &QLineEdit::textChanged, this, [this] {   // typing and the clear button; sync() sets the text without starting it
        if (!syncing_) search_timer_->start();
    });
    connect(search_, &QLineEdit::returnPressed, this, [this] { commit_search(); });
}

QLineEdit* GridHeader::search_box() const { return search_; }

bool GridHeader::commit_search() {
    search_timer_->stop();
    const std::wstring text = search_->text().toStdWString();
    if (text == committed_) return false;
    committed_ = text;   // before the call: the window answers with sync()
    if (on_search) on_search(text);
    return true;
}

void GridHeader::focus_search() {
    if (search_->isHidden()) return;
    search_->setFocus(Qt::ShortcutFocusReason);
    search_->selectAll();
}

bool GridHeader::eventFilter(QObject* o, QEvent* e) {
    if (o == search_ && e->type() == QEvent::FocusOut) {
        commit_search();
    } else if (o == search_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        commit_search();   // the text stays; the window moves the focus to the grid
        if (on_search_leave) on_search_leave();
        return true;
    }
    return QWidget::eventFilter(o, e);
}

QString GridHeader::keywords_text() const {
    QStringList names;
    for (const std::wstring& k : filter_.keywords) names << QString::fromStdWString(k);
    return qtr(Str::FilterKeywords) + QStringLiteral(": ") + names.join(QStringLiteral(", "));
}

void GridHeader::sync(const PhotoFilter& f, const FilterBook& book, SortSpec sort, int cell, const std::wstring& count, bool masonry) {
    filter_ = f, lock_ = book.lock, sort_ = sort, cell_ = clamp_grid_cell(cell), masonry_ = masonry, count_ = count;
    lit_ = Lit{};
    for (size_t i = 0; i < 3; ++i) lit_.flag[i] = f.flags.contains(kFlags[i]);
    lit_.stars = f.rating_set() ? f.rating : 0;
    lit_.op = f.rating_set();
    for (size_t i = 0; i < 6; ++i) lit_.label[i] = f.labels.contains(kLabels[i]);
    lit_.edited = {f.edited && *f.edited, f.edited && !*f.edited};
    lit_.keywords = !f.keywords.empty();
    lit_.lock = lock_;
    lit_.clear = f.any();
    sort_box_->setItemText(0, qtr(Str::ActSortName));   // the words follow the language at every sync
    sort_box_->setItemText(1, qtr(Str::ActSortTime));
    sort_box_->setCurrentIndex(sort.key == SortKey::Time ? 1 : 0);
    sort_box_->setToolTip(qtr(Str::MenuSort));
    search_->setPlaceholderText(qtr(Str::SearchBox));
    search_->setToolTip(qtr(Str::SearchBox));
    search_->setAccessibleName(qtr(Str::SearchBox));
    if (search_->text().toStdWString() == committed_) {   // nothing typed and uncommitted: the box shows the filter's text
        syncing_ = true;
        if (search_->text().toStdWString() != f.text) search_->setText(QString::fromStdWString(f.text));
        syncing_ = false;
        committed_ = f.text;
    }
    place_boxes();
    update();
}

GridHeader::Parts GridHeader::parts() const {
    Parts p;
    const double w = width(), row = kGridHeadRow;
    const QFontMetricsF small(style::font(kSubFont));
    // row one, from the right end: the cell size, the direction, the sort's box; what does not fit is left out with all after it
    double x = w;
    bool room = true;
    const auto take = [&](double length, double height, double gap, double y) {
        if (!room || x - length < 0) return room = false, QRectF();
        x -= length;
        const QRectF r(x, y + (row - height) / 2, length, height);
        x -= gap;
        return r;
    };
    p.slider = take(kHeadSlider, row, kHeadGroupGap, 0);
    // the layout buttons only where the direction, the sort's box and the smallest search box still fit after them: they go first
    const double layouts = 2 * kChipWide + kHeadChipGap + kHeadGroupGap;
    if (x - layouts - (kHeadDir + kHeadChipGap + kHeadSort + kHeadGroupGap) - (kHeadSearchMin + kHeadGroupGap + kHeadCountMin) >= 0) {
        p.layout[1] = take(kChipWide, kHeadChip, kHeadChipGap, 0);
        p.layout[0] = take(kChipWide, kHeadChip, kHeadGroupGap, 0);
    }
    p.sort_dir = take(kHeadDir, kHeadChip, kHeadChipGap, 0);
    p.sort_box = take(kHeadSort, std::ceil(kComboHeight), kHeadGroupGap, 0);
    // plan 26: the search box is as wide as the count's room allows (kHeadSearchMin..kHeadSearch); under the minimum it goes, before the sort box does
    const double search_w = std::min<double>(kHeadSearch, x - kHeadGroupGap - kHeadCountMin);
    if (search_w < kHeadSearchMin) room = false;
    p.search = take(search_w, std::ceil(kComboHeight), kHeadGroupGap, 0);
    p.count = QRectF(0, 0, std::max(0.0, x), row);
    // row two: Clear and Lock at the right end, the chips from the left while they fit before them
    x = w;
    room = true;
    p.clear = take(kChipWide, kHeadChip, kHeadChipGap, row);
    p.lock = take(kChipWide, kHeadChip, kHeadGroupGap, row);
    const double limit = !p.lock.isEmpty() ? p.lock.left() - kHeadGroupGap : !p.clear.isEmpty() ? p.clear.left() - kHeadGroupGap : w;
    double at = 0;
    const auto put = [&](double length) {
        const QRectF r(at, row + (row - kHeadChip) / 2, length, kHeadChip);
        at += length + kHeadChipGap;
        return r;
    };
    const auto group = [&](double length, const auto& place) {   // one group of chips, only whole
        if (!room || at + length > limit) return room = false;
        place();
        at += kHeadGroupGap - kHeadChipGap;
        return true;
    };
    room = true;
    group(3 * kChipWide + 2 * kHeadChipGap, [&] { for (QRectF& r : p.flag) r = put(kChipWide); });
    group(kChipWide + 5 * kStarChip + 5 * kHeadChipGap, [&] {
        p.op = put(kChipWide);
        for (QRectF& r : p.star) r = put(kStarChip);
    });
    group(6 * kHeadChip + 5 * kHeadChipGap, [&] { for (QRectF& r : p.label) r = put(kHeadChip); });
    const double a = small.horizontalAdvance(qtr(Str::FilterEdited)) + 2 * kEditedPad, b = small.horizontalAdvance(qtr(Str::FilterUnedited)) + 2 * kEditedPad;
    group(a + b + kHeadChipGap, [&] {
        p.edited[0] = put(a);
        p.edited[1] = put(b);
    });
    if (!filter_.keywords.empty()) {   // plan 26 (R5): the keyword chip after the Edited chips, up to kKeywordChipMax wide
        const double w = std::min<double>(kKeywordChipMax, small.horizontalAdvance(keywords_text()) + 2 * kEditedPad);
        group(w, [&] { p.keywords = put(w); });
    }
    return p;
}

void GridHeader::place_boxes() {
    const Parts p = parts();
    for (auto [box, r] : {std::pair<QWidget*, QRectF>{sort_box_, p.sort_box}, {search_, p.search}}) {
        box->setVisible(!r.isEmpty());
        if (!r.isEmpty()) box->setGeometry(r.toRect());
    }
}

void GridHeader::resizeEvent(QResizeEvent*) { place_boxes(); }

int GridHeader::cell_at_x(double x) const {
    const QRectF s = parts().slider;
    const double from = s.left() + kHeadKnob / 2.0, length = std::max(1.0, s.width() - kHeadKnob);
    const double t = std::clamp((x - from) / length, 0.0, 1.0);
    return clamp_grid_cell(int(std::lround(kGridCellMin + t * (kGridCellMax - kGridCellMin))));
}

QString GridHeader::tip_at(QPointF at) const {
    const Parts p = parts();
    const auto in = [&](const QRectF& r) { return !r.isEmpty() && r.contains(at); };
    static constexpr Str kFlagTip[] = {Str::ActFlagPick, Str::ActFlagNone, Str::ActFlagReject};
    static constexpr Str kOpTip[] = {Str::FilterAtLeast, Str::FilterAtMost, Str::FilterEqual};
    for (size_t i = 0; i < 3; ++i)
        if (in(p.flag[i])) return qtr(kFlagTip[i]);
    if (in(p.op)) return qtr(kOpTip[size_t(filter_.op)]);
    for (size_t k = 0; k < 5; ++k)
        if (in(p.star[k])) return qtr(Str(int(Str::ActRating1) + int(k)));
    for (size_t i = 0; i < 6; ++i)
        if (in(p.label[i])) return qtr(Str(int(Str::ActLabelRed) + int(i)));
    if (in(p.edited[0])) return qtr(Str::FilterEdited);
    if (in(p.edited[1])) return qtr(Str::FilterUnedited);
    if (in(p.keywords)) return keywords_text();
    if (in(p.lock)) return qtr(Str::ActFilterLock);
    if (in(p.clear)) return qtr(Str::ActFilterClear);
    if (in(p.sort_dir)) return qtr(sort_.desc ? Str::ActSortDesc : Str::ActSortAsc);
    if (in(p.layout[0])) return qtr(Str::GridSquare);
    if (in(p.layout[1])) return qtr(Str::GridMasonry);
    if (in(p.slider)) return qtr(Str::GridCellSize) + QStringLiteral(" (%1)").arg(cell_);
    return {};
}

bool GridHeader::event(QEvent* e) {
    if (e->type() == QEvent::ToolTip) {
        const auto* h = static_cast<QHelpEvent*>(e);
        const QString tip = tip_at(h->pos());
        if (tip.isEmpty()) QToolTip::hideText();
        else QToolTip::showText(h->globalPos(), QStringLiteral("<span>%1</span>").arg(tip.toHtmlEscaped()), this);   // a keyword is never markup
        return true;
    }
    return QWidget::event(e);
}

void GridHeader::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    const QPointF at = e->position();
    const Parts p = parts();
    const auto in = [&](const QRectF& r) { return !r.isEmpty() && r.contains(at); };
    const auto filter = [this](PhotoFilter f) {
        if (on_filter) on_filter(std::move(f));
    };
    for (size_t i = 0; i < 3; ++i)
        if (in(p.flag[i])) return filter(filter_toggle_flag(filter_, kFlags[i]));
    if (in(p.op)) return filter(filter_cycle_op(filter_));
    for (int k = 0; k < 5; ++k)
        if (in(p.star[size_t(k)])) return filter(filter_click_star(filter_, k + 1));
    for (size_t i = 0; i < 6; ++i)
        if (in(p.label[i])) return filter(filter_toggle_label(filter_, kLabels[i]));
    for (size_t i = 0; i < 2; ++i)
        if (in(p.edited[i])) return filter(filter_toggle_edited(filter_, i == 0));
    if (in(p.keywords)) return filter(filter_without_keywords(filter_));
    if (in(p.lock)) {
        if (on_lock) on_lock(!lock_);
        return;
    }
    if (in(p.clear)) {
        if (filter_.any()) filter(filter_cleared(filter_));
        return;
    }
    if (in(p.sort_dir)) {
        if (on_sort) on_sort({sort_.key, !sort_.desc});
        return;
    }
    for (size_t i = 0; i < 2; ++i)
        if (in(p.layout[i])) {
            if (masonry_ != (i == 1) && on_masonry) on_masonry(i == 1);
            return;
        }
    if (in(p.slider)) {
        dragging_ = true;
        cell_ = cell_at_x(at.x());
        update();
        if (on_cell) on_cell(cell_);
    }
}

void GridHeader::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_) return;
    const int v = cell_at_x(e->position().x());
    if (v == cell_) return;
    cell_ = v;
    update();
    if (on_cell) on_cell(cell_);
}

void GridHeader::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !dragging_) return;
    dragging_ = false;
    if (on_cell_done) on_cell_done(cell_);
}

void GridHeader::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Colours& u = style::ui();
    const Parts r = parts();
    const QFont small = style::font(kSubFont);
    const QFontMetricsF sm(small);
    // the count, elided before the right controls
    {
        const QFont f = style::font(kInfoFont);
        const QFontMetricsF m(f);
        p.setFont(f);
        p.setPen(style::colour(u.secondary_text));
        p.drawText(QPointF(r.count.left(), r.count.center().y() + m.capHeight() / 2),
                   m.elidedText(QString::fromStdWString(count_), Qt::ElideRight, r.count.width()));
    }
    const auto chip = [&](const QRectF& c, bool on) {
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(on ? u.selection : u.control));
        p.drawRoundedRect(style::snapped(p, c), kHeadChipRadius, kHeadChipRadius);
        return style::colour(on ? u.on_selection : u.secondary_text);   // what is drawn on it
    };
    const auto word = [&](const QRectF& c, const QColor& ink, const QString& t) {
        p.setFont(small);
        p.setPen(ink);
        p.drawText(QPointF(c.center().x() - sm.horizontalAdvance(t) / 2, c.center().y() + sm.capHeight() / 2), t);
    };
    const auto drawn = [](const QRectF& c) { return !c.isEmpty(); };
    for (size_t i = 0; i < 3; ++i) {
        if (!drawn(r.flag[i])) continue;
        const QColor ink = chip(r.flag[i], lit_.flag[i]);
        const QRectF box(r.flag[i].center().x() - kFooterFlag / 2.0, r.flag[i].center().y() - kFooterFlag / 2.0, kFooterFlag, kFooterFlag);
        paint_flag(p, box, kFlags[i] == Flag::None ? Flag::Pick : kFlags[i], ink, kFlags[i] == Flag::None);   // Unflagged: the pennant's outline
    }
    if (drawn(r.op)) word(r.op, chip(r.op, lit_.op), QString::fromWCharArray(kOpGlyph[size_t(filter_.op)]));
    for (int k = 0; k < 5; ++k) {   // the stars of the rating condition filled, the rest outlined
        const QRectF c = r.star[size_t(k)];
        if (!drawn(c)) continue;
        const bool on = k < lit_.stars;
        p.setPen(on ? QPen(Qt::NoPen) : QPen(style::colour(u.dim), 1));
        p.setBrush(on ? QBrush(style::colour(u.text)) : QBrush(Qt::NoBrush));
        p.drawPath(star_path(c.center(), kHeadStar / 2.0));
    }
    for (size_t i = 0; i < 6; ++i) {
        if (!drawn(r.label[i])) continue;
        chip(r.label[i], lit_.label[i]);
        const QRectF dot(r.label[i].center().x() - kLabelDot / 2.0, r.label[i].center().y() - kLabelDot / 2.0, kLabelDot, kLabelDot);
        if (kLabels[i] == Label::None) {   // No Label: a ring
            p.setPen(QPen(style::colour(lit_.label[i] ? u.on_selection : u.dim), 1));
            p.setBrush(Qt::NoBrush);
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(kLabelColours[int(kLabels[i]) - 1]));
        }
        p.drawEllipse(dot);
    }
    const Str edited_word[] = {Str::FilterEdited, Str::FilterUnedited};
    for (size_t i = 0; i < 2; ++i)
        if (drawn(r.edited[i])) word(r.edited[i], chip(r.edited[i], lit_.edited[i]), qtr(edited_word[i]));
    if (drawn(r.keywords))   // the chip is lit while there is a keyword condition: a press takes it off
        word(r.keywords, chip(r.keywords, true), sm.elidedText(keywords_text(), Qt::ElideRight, r.keywords.width() - 2 * kEditedPad));
    if (drawn(r.lock)) {   // a padlock: a body and its shackle
        const QColor ink = chip(r.lock, lit_.lock);
        const QPointF c = r.lock.center();
        p.setPen(QPen(ink, 1.2));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(c.x() - 3, c.y() - 5, 6, 6), 0, 180 * 16);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawRoundedRect(QRectF(c.x() - 4.5, c.y() - 1, 9, 6.5), 1.5, 1.5);
    }
    if (drawn(r.clear)) {   // a cross; dimmed while there is nothing to clear
        p.save();
        p.setOpacity(lit_.clear ? 1.0 : kDisabledOpacity);
        const QColor ink = chip(r.clear, false);
        const QPointF c = r.clear.center();
        p.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(c.x() - 3, c.y() - 3), QPointF(c.x() + 3, c.y() + 3));
        p.drawLine(QPointF(c.x() - 3, c.y() + 3), QPointF(c.x() + 3, c.y() - 3));
        p.restore();
    }
    if (drawn(r.sort_dir)) {   // the direction: a filled triangle up (ascending) or down
        const QColor ink = chip(r.sort_dir, false);
        const QPointF c = r.sort_dir.center();
        QPainterPath tri;
        const double s = sort_.desc ? 1 : -1;
        tri.moveTo(c.x() - 4, c.y() - s * 2.5);
        tri.lineTo(c.x() + 4, c.y() - s * 2.5);
        tri.lineTo(c.x(), c.y() + s * 2.5);
        tri.closeSubpath();
        p.fillPath(tri, ink);
    }
    for (size_t i = 0; i < 2; ++i) {   // the layouts: four even squares; two columns broken at different heights
        if (!drawn(r.layout[i])) continue;
        const QColor ink = chip(r.layout[i], masonry_ == (i == 1));
        const QPointF c = r.layout[i].center();
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        const double left = i ? 6 : 4, right = i ? 3 : 4;   // the upper block's height in each column
        for (const auto& [x, h] : {std::pair{c.x() - 5, left}, {c.x() + 1, right}}) {
            p.drawRect(style::snapped(p, QRectF(x, c.y() - 5, 4, h)));
            p.drawRect(style::snapped(p, QRectF(x, c.y() - 5 + h + 2, 4, 8 - h)));
        }
    }
    if (drawn(r.slider)) {   // the cell size: a track and a knob
        const double from = r.slider.left() + kHeadKnob / 2.0, length = r.slider.width() - kHeadKnob;
        const double t = double(cell_ - kGridCellMin) / (kGridCellMax - kGridCellMin), y = r.slider.center().y();
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(u.track));
        p.drawRoundedRect(QRectF(r.slider.left(), y - kTrackBar / 2, r.slider.width(), kTrackBar), kTrackRadius, kTrackRadius);
        p.setBrush(style::colour(u.dot));
        p.drawEllipse(QPointF(from + t * length, y), kHeadKnob / 2.0, kHeadKnob / 2.0);
    }
}

}  // namespace otaru::app
