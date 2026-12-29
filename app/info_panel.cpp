#include "app/info_panel.hpp"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>

#include "app/library.hpp"
#include "app/metadata_store.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"

namespace otaru::app {

using namespace theme;

namespace {
constexpr Flag kFlags[] = {Flag::Pick, Flag::None, Flag::Reject};   // as the filter bar's: Picked, Unflagged, Rejected
constexpr Label kLabels[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};
constexpr double kStarBox = 20, kInfoChipGap = kHeadChipGap + 1, kInfoChipWide = kHeadChip + 4;
}  // namespace

InfoPanel::InfoPanel(QWidget* parent) : Card(parent) {}

void InfoPanel::set_photo(const PhotoRef& photo, std::optional<IndexEntry> entry, PhotoMeta meta, size_t selected) {
    rows_ = library_info_rows(photo, entry);
    meta_ = meta;
    selected_ = selected;
    shown_ = true;
    update();
}

void InfoPanel::clear() {
    rows_.clear();
    meta_ = {};
    selected_ = 0;
    shown_ = false;
    update();
}

double InfoPanel::rows_top() const { return kSectionHead + (selected_ >= 2 ? kRowHeight : 0); }

double library_label_width() {
    const QFontMetricsF m(style::font(kRowFont));
    double w = 0;
    for (const Str s : {Str::InfoFileName, Str::InfoFormat, Str::InfoCaptured, Str::InfoCamera, Str::InfoLens, Str::InfoExposure, Str::InfoSize})
        w = std::max(w, m.horizontalAdvance(qtr(s)));
    for (int i = 0; i < int(kMetaFieldCount); ++i) w = std::max(w, m.horizontalAdvance(qtr(Str(int(Str::MetaTitle) + i))));
    return w;
}

InfoPanel::Parts InfoPanel::parts() const {
    Parts r;
    const double x0 = kHeaderPad, right = width() - kHeaderPad;
    const double value_x = std::min(x0 + library_label_width() + kLibraryValueGap, right);
    const double top = rows_top();
    r.value_column = QRectF(value_x, top, right - value_x, double(rows_.size()) * kRowHeight);
    double y = top + double(rows_.size()) * kRowHeight + kBodyTop + kRowHeight / 2.0;   // the three control rows, kRowHeight apart
    for (size_t k = 0; k < 5; ++k) r.star[k] = QRectF(x0 + double(k) * (kStarBox + kInfoChipGap), y - kStarBox / 2, kStarBox, kStarBox);
    y += kRowHeight;
    for (size_t k = 0; k < 3; ++k) r.flag[k] = QRectF(x0 + double(k) * (kInfoChipWide + kInfoChipGap), y - kHeadChip / 2.0, kInfoChipWide, kHeadChip);
    y += kRowHeight;
    for (size_t k = 0; k < 6; ++k) r.label[k] = QRectF(x0 + double(k) * (kInfoChipWide + kInfoChipGap), y - kHeadChip / 2.0, kInfoChipWide, kHeadChip);
    return r;
}

double InfoPanel::content_height() const { return parts().label[5].bottom() + kBodyTop; }

std::optional<MetaChange> InfoPanel::change_at(QPointF p) const {
    if (!shown_) return std::nullopt;
    const Parts r = parts();
    MetaChange c;
    for (int k = 0; k < 5; ++k)
        if (r.star[size_t(k)].contains(p)) {
            c.rating = k + 1 == meta_.rating ? 0 : k + 1;   // the star that is the rating takes it back
            return c;
        }
    for (size_t k = 0; k < 3; ++k)
        if (r.flag[k].contains(p)) {
            c.flag = kFlags[k];
            return c;
        }
    for (size_t k = 0; k < 6; ++k)
        if (r.label[k].contains(p)) {
            c.label = kLabels[k];
            return c;
        }
    return std::nullopt;
}

void InfoPanel::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !on_meta) return;
    if (const std::optional<MetaChange> c = change_at(e->position())) on_meta(*c);
}

bool InfoPanel::event(QEvent* e) {
    if (e->type() != QEvent::ToolTip) return Card::event(e);
    const auto* help = static_cast<QHelpEvent*>(e);
    const QPointF p = help->pos();
    QString tip;
    if (shown_) {
        const Parts r = parts();
        constexpr Str stars[] = {Str::ActRating1, Str::ActRating2, Str::ActRating3, Str::ActRating4, Str::ActRating5};
        constexpr Str flags[] = {Str::ActFlagPick, Str::ActFlagNone, Str::ActFlagReject};
        constexpr Str names[] = {Str::ActLabelRed, Str::ActLabelYellow, Str::ActLabelGreen, Str::ActLabelBlue, Str::ActLabelPurple, Str::ActLabelNone};
        for (size_t k = 0; k < 5; ++k)
            if (r.star[k].contains(p)) tip = qtr(stars[k]);
        for (size_t k = 0; k < 3; ++k)
            if (r.flag[k].contains(p)) tip = qtr(flags[k]);
        for (size_t k = 0; k < 6; ++k)
            if (r.label[k].contains(p)) tip = qtr(names[k]);
    }
    if (tip.isEmpty()) QToolTip::hideText();
    else QToolTip::showText(help->globalPos(), tip, this);
    return true;
}

void InfoPanel::paintEvent(QPaintEvent* e) {
    Card::paintEvent(e);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Colours& u = style::ui();
    const double x0 = kHeaderPad, right = width() - kHeaderPad;
    {   // the title
        const QFont f = style::font(kTitleFont);
        const QFontMetricsF m(f);
        p.setFont(f);
        p.setPen(style::colour(u.text));
        p.drawText(QPointF(x0, kSectionHead / 2.0 + m.capHeight() / 2), m.elidedText(qtr(Str::SecInfo), Qt::ElideRight, right - x0));
    }
    if (!shown_) return;
    if (selected_ >= 2) {   // "12 photos selected": the controls below edit all of them
        const QFont f = style::font(kSubFont);
        const QFontMetricsF m(f);
        p.setFont(f);
        p.setPen(style::colour(u.dim));
        p.drawText(QPointF(x0, kSectionHead + kRowHeight / 2.0 + m.capHeight() / 2 - 4),
                   m.elidedText(qtr(Str::InfoSelected).arg(QString::fromStdWString(count_text(selected_))), Qt::ElideRight, right - x0));
    }
    const Parts r = parts();
    const QFont f = style::font(kRowFont);
    const QFontMetricsF m(f);
    p.setFont(f);
    double y = rows_top();
    for (const InfoRow& row : rows_) {
        const double base = y + kRowHeight / 2.0 + m.capHeight() / 2;
        p.setPen(style::colour(u.secondary_text));
        p.drawText(QPointF(x0, base), qtr(row.label));
        p.setPen(style::colour(u.text));
        p.drawText(QPointF(r.value_column.left(), base), m.elidedText(QString::fromStdWString(row.value), row.label == Str::InfoFileName ? Qt::ElideMiddle : Qt::ElideRight, r.value_column.width()));   // plan 16: a copy's " · Copy 1" stays
        y += kRowHeight;
    }
    const auto chip = [&](const QRectF& c, bool on) {   // as the grid header's chips
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(on ? u.selection : u.control));
        p.drawRoundedRect(style::snapped(p, c), kHeadChipRadius, kHeadChipRadius);
        return style::colour(on ? u.on_selection : u.secondary_text);
    };
    for (int k = 0; k < 5; ++k) {   // the rating's stars filled, the rest outlined
        const bool on = k < meta_.rating;
        p.setPen(on ? QPen(Qt::NoPen) : QPen(style::colour(u.dim), 1));
        p.setBrush(on ? QBrush(style::colour(u.text)) : QBrush(Qt::NoBrush));
        p.drawPath(star_path(r.star[size_t(k)].center(), kHeadStar / 2.0 + 1));
    }
    for (size_t k = 0; k < 3; ++k) {
        const QColor ink = chip(r.flag[k], meta_.flag == kFlags[k]);
        const QRectF box(r.flag[k].center().x() - kFooterFlag / 2.0, r.flag[k].center().y() - kFooterFlag / 2.0, kFooterFlag, kFooterFlag);
        paint_flag(p, box, kFlags[k] == Flag::None ? Flag::Pick : kFlags[k], ink, kFlags[k] == Flag::None);   // Unflagged: the pennant's outline
    }
    for (size_t k = 0; k < 6; ++k) {
        const bool on = meta_.label == kLabels[k];
        chip(r.label[k], on);
        const QRectF dot(r.label[k].center().x() - kLabelDot / 2.0, r.label[k].center().y() - kLabelDot / 2.0, kLabelDot, kLabelDot);
        if (kLabels[k] == Label::None) {   // No Label: a ring
            p.setPen(QPen(style::colour(on ? u.on_selection : u.dim), 1));
            p.setBrush(Qt::NoBrush);
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(kLabelColours[int(kLabels[k]) - 1]));
        }
        p.drawEllipse(dot);
    }
}

}  // namespace otaru::app
