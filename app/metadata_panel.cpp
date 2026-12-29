#include "app/metadata_panel.hpp"

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/info_panel.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kBoxHeight = kRowHeight - 2, kCheck = 12, kCheckGap = 8, kDepthIndent = 12;

}  // namespace

// The Keyword List's rows, drawn; it ignores presses (the panel takes them) and is as tall as its rows.
class ListBody : public QWidget {
public:
    explicit ListBody(QWidget* parent) : QWidget(parent) { set_rows({}, false); }
    void set_rows(std::vector<KeywordRow> rows, bool enabled) {
        rows_ = std::move(rows);
        enabled_ = enabled;
        setFixedHeight(int(std::max<size_t>(rows_.size(), 1)) * kRowHeight + kBodyTop);
        update();
    }
    const std::vector<KeywordRow>& rows() const { return rows_; }
    void set_lit(std::vector<std::wstring> keywords) {   // the keywords of the filter shown: their arrows are drawn in accent
        lit_ = std::move(keywords);
        update();
    }
    bool is_lit(const std::wstring& keyword) const {
        return std::ranges::any_of(lit_, [&](const std::wstring& k) {
            return QString::compare(QString::fromStdWString(k), QString::fromStdWString(keyword), Qt::CaseInsensitive) == 0;
        });
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const Colours& u = style::ui();
        const double x0 = kHeaderPad, right = width() - kHeaderPad;
        if (!enabled_) p.setOpacity(kDisabledOpacity);
        const QFont f = style::font(kRowFont), small = style::font(kSubFont);
        const QFontMetricsF m(f), ms(small);
        if (rows_.empty()) {
            p.setFont(f);
            p.setPen(style::colour(u.dim));
            p.drawText(QPointF(x0, kRowHeight / 2.0 + m.capHeight() / 2), qtr(Str::KeywordsNone));
            return;
        }
        for (size_t k = 0; k < rows_.size(); ++k) {
            const KeywordRow& r = rows_[k];
            const double top = double(k) * kRowHeight, mid = top + kRowHeight / 2.0;
            const bool keyword = !r.keyword.empty();
            double name_x = x0 + double(r.depth) * kDepthIndent;
            if (keyword) {   // the check: a box, a tick when every target has it, a dash when some do
                const QRectF box(name_x, mid - kCheck / 2.0, kCheck, kCheck);
                const bool all = r.check == KeywordRow::Check::All, some = r.check == KeywordRow::Check::Some;
                p.setPen(all ? QPen(Qt::NoPen) : QPen(style::colour(u.dim), 1));
                p.setBrush(all ? QBrush(style::colour(u.selection)) : QBrush(Qt::NoBrush));
                p.drawRoundedRect(style::snapped(p, box), 2, 2);
                if (all || some) {
                    p.setPen(QPen(style::colour(all ? u.on_selection : u.text), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p.setBrush(Qt::NoBrush);
                    QPainterPath mark;
                    if (all) {
                        mark.moveTo(box.left() + 3, mid + 0.5);
                        mark.lineTo(box.left() + 5.2, mid + 3);
                        mark.lineTo(box.right() - 2.5, mid - 2.5);
                    } else {
                        mark.moveTo(box.left() + 3, mid);
                        mark.lineTo(box.right() - 3, mid);
                    }
                    p.drawPath(mark);
                }
            }
            name_x += kCheck + kCheckGap;   // a parent that is no keyword keeps the column, empty
            QString count;
            double count_w = 0;
            if (keyword) {   // the count, then the arrow (R5: muted, accent while the keyword is in the filter) at the right end
                count = QString::number(r.count);
                count_w = ms.horizontalAdvance(count);
                p.setFont(small);
                p.setPen(style::colour(u.dim));
                p.drawText(QPointF(right - kKeywordArrow - count_w, mid + ms.capHeight() / 2), count);
                const bool lit = is_lit(r.keyword);
                QFont arrow = f;
                arrow.setBold(lit);   // the accent alone is faint on Light Gray: a lit arrow is also heavier
                p.setFont(arrow);
                // the accent is faint on Light Gray: there a lit arrow takes the text colour (and is bold)
                p.setPen(style::colour(!lit ? u.dim : style::current_theme() == ThemeName::LightGray ? u.text : kAccent));
                p.drawText(QRectF(right - kKeywordArrow, top, kKeywordArrow, kRowHeight), Qt::AlignCenter, QStringLiteral("\u203A"));
            }
            p.setFont(f);
            p.setPen(style::colour(r.check == KeywordRow::Check::None ? u.secondary_text : u.text));
            p.drawText(QPointF(name_x, mid + m.capHeight() / 2),
                       m.elidedText(QString::fromStdWString(r.label), Qt::ElideRight,
                                    std::max(0.0, right - name_x - (keyword ? kKeywordArrow + count_w + kCheckGap : 0.0))));
        }
    }

private:
    std::vector<KeywordRow> rows_;
    std::vector<std::wstring> lit_;
    bool enabled_ = false;
};

// The Metadata section's body: the eight names at the left and the boxes at the right.
class FieldsBody : public QWidget {
public:
    explicit FieldsBody(QWidget* parent) : QWidget(parent) { setFixedHeight(int(kMetaFieldCount) * kRowHeight + kBodyTop); }
    std::array<QLineEdit*, kMetaFieldCount> boxes{};
    void place() {   // the boxes at the value column
        const double x = column();
        for (size_t i = 0; i < kMetaFieldCount; ++i)
            boxes[i]->setGeometry(QRect(int(std::ceil(x)), int(i) * kRowHeight + 1, std::max(0, int(width() - kHeaderPad - std::ceil(x))), kBoxHeight));
        update();
    }

protected:
    void resizeEvent(QResizeEvent*) override { place(); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const Colours& u = style::ui();
        const QFontMetricsF m(style::font(kRowFont));
        p.setFont(style::font(kRowFont));
        p.setPen(style::colour(u.secondary_text));
        if (boxes[0]->isReadOnly()) p.setOpacity(kDisabledOpacity);
        for (size_t i = 0; i < kMetaFieldCount; ++i)
            p.drawText(QPointF(kHeaderPad, double(i) * kRowHeight + kRowHeight / 2.0 + m.capHeight() / 2),
                       m.elidedText(qtr(Str(int(Str::MetaTitle) + int(i))), Qt::ElideRight, column() - kLibraryValueGap - kHeaderPad));
    }

private:
    static double column() { return kHeaderPad + library_label_width() + kLibraryValueGap; }   // the Info section's value x
};

MetadataPanel::MetadataPanel(QWidget* parent) : QWidget(parent) {
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    const auto section = [&](Str title, QWidget* body) {
        auto* head = new SectionHeader(title, this, true);
        head->folds(body);
        column->addWidget(head);
        column->addWidget(body);
        return head;
    };
    keywords_body_ = new QWidget(this);
    auto* kb = new QVBoxLayout(keywords_body_);
    kb->setContentsMargins(kHeaderPad, 1, kHeaderPad, kBodyTop + 1);
    keywords_ = new FieldEdit(keywords_body_);
    kb->addWidget(keywords_);
    head_keywords_ = section(Str::SecKeywords, keywords_body_);
    list_ = new ListBody(this);
    head_list_ = section(Str::SecKeywordList, list_);
    fields_body_ = new FieldsBody(this);
    for (size_t i = 0; i < kMetaFieldCount; ++i) {
        fields_[i] = new FieldEdit(fields_body_);
        fields_body_->boxes[i] = fields_[i];
    }
    head_meta_ = section(Str::SecMetadata, fields_body_);
    column->addStretch(1);
    for (QLineEdit* e : std::vector<QLineEdit*>(fields_.begin(), fields_.end())) {
        e->installEventFilter(this);
        connect(e, &QLineEdit::editingFinished, this, [this, e] {
            for (size_t i = 0; i < kMetaFieldCount; ++i)
                if (fields_[i] == e) commit_field(i);
        });
    }
    keywords_->installEventFilter(this);
    connect(keywords_, &QLineEdit::editingFinished, this, [this] { commit_keywords(); });
    retranslate();
    set_view({}, {}, false);
}

void MetadataPanel::retranslate() {
    head_keywords_->retranslate();
    head_list_->retranslate();
    head_meta_->retranslate();
    keywords_->setPlaceholderText(qtr(Str::KeywordsPlaceholder));
    keywords_->setToolTip(qtr(Str::KeywordTags));
    keywords_->setAccessibleName(qtr(Str::KeywordTags));
    for (size_t i = 0; i < kMetaFieldCount; ++i) {
        const QString name = qtr(Str(int(Str::MetaTitle) + int(i)));
        fields_[i]->setToolTip(name);
        fields_[i]->setAccessibleName(name);
        fields_[i]->setPlaceholderText(view_.fields[i] ? QString() : qtr(Str::MetaMixed));
    }
    fields_body_->place();
    list_->update();
}

QString MetadataPanel::field_text(size_t i) const { return view_.fields[i] ? QString::fromStdWString(*view_.fields[i]) : QString(); }

void MetadataPanel::set_view(MetadataView view, std::vector<KeywordRow> rows, bool enabled) {
    commit();   // the text typed so far belongs to the view it was typed in
    view_ = std::move(view);
    rows_ = rows;
    enabled_ = enabled && view_.targets > 0;
    retranslate();   // the language may have changed, and the Mixed hints follow the view
    keywords_base_ = QString::fromStdWString(view_.keyword_text());
    keywords_->setText(keywords_base_);
    keywords_->setReadOnly(!enabled_);
    for (size_t i = 0; i < kMetaFieldCount; ++i) {
        base_[i] = field_text(i);
        fields_[i]->setText(base_[i]);
        fields_[i]->setReadOnly(!enabled_);
    }
    list_->set_rows(std::move(rows), enabled_);
    fields_body_->update();
}

void MetadataPanel::commit_keywords() {
    const QString text = keywords_->text();
    if (text == keywords_base_) return;
    keywords_base_ = text;   // before the call: a window that answers with set_view must not find it pending
    KeywordDiff d = keyword_diff(view_, text.toStdWString());
    if (d.add.empty() && d.remove.empty()) return;
    if (on_keywords) on_keywords(std::move(d));
}

void MetadataPanel::commit_field(size_t i) {
    const QString text = fields_[i]->text();
    if (!view_.fields[i] && text.trimmed().isEmpty()) {   // final review M5: a mixed field left empty or with only spaces commits nothing (the store would clear every target)
        fields_[i]->setText(base_[i]);
        return;
    }
    if (text == base_[i]) return;   // as shown
    base_[i] = text;
    if (on_field) on_field(MetaField(i), text.toStdWString());
}

void MetadataPanel::commit() {
    commit_keywords();
    for (size_t i = 0; i < kMetaFieldCount; ++i) commit_field(i);
}

void MetadataPanel::revert(QLineEdit* box) {
    if (box == keywords_) {
        keywords_base_ = QString::fromStdWString(view_.keyword_text());
        keywords_->setText(keywords_base_);
        return;
    }
    for (size_t i = 0; i < kMetaFieldCount; ++i)
        if (fields_[i] == box) {
            base_[i] = field_text(i);
            box->setText(base_[i]);
        }
}

bool MetadataPanel::eventFilter(QObject* o, QEvent* e) {
    if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        if (auto* box = qobject_cast<QLineEdit*>(o)) {
            revert(box);
            if (on_leave) on_leave();
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

void MetadataPanel::focus_keywords() {
    if (keywords_body_->isHidden()) {   // the section is folded: open it
        keywords_body_->setVisible(true);
        head_keywords_->set_open(true);
    }
    keywords_->setFocus(Qt::OtherFocusReason);
    keywords_->selectAll();
}

bool MetadataPanel::typing() const {
    if (keywords_->hasFocus()) return true;
    return std::any_of(fields_.begin(), fields_.end(), [](const QLineEdit* e) { return e->hasFocus(); });
}

QRectF MetadataPanel::row_rect(size_t row) const {
    layout()->activate();
    const QPoint o = list_->mapTo(this, QPoint(0, 0));
    return QRectF(o.x(), o.y() + double(row) * kRowHeight, list_->width(), kRowHeight);
}

QRectF MetadataPanel::arrow_rect(size_t row) const {
    if (row >= rows_.size() || rows_[row].keyword.empty()) return {};
    const QRectF r = row_rect(row);
    return QRectF(r.right() - kHeaderPad - kKeywordArrow, r.top(), kKeywordArrow, r.height());
}

void MetadataPanel::set_filter_keywords(std::vector<std::wstring> keywords) { list_->set_lit(std::move(keywords)); }

void MetadataPanel::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || list_->isHidden()) return;
    const std::vector<KeywordRow>& rows = list_->rows();
    for (size_t k = 0; k < rows.size(); ++k)
        if (row_rect(k).contains(e->position())) {
            if (rows[k].keyword.empty()) return;
            // the arrow filters by the keyword and works while the boxes are read only (no photo): it asks for no edit
            if (on_filter_keyword && arrow_rect(k).contains(e->position())) {
                on_filter_keyword(rows[k].keyword, bool(e->modifiers() & Qt::ControlModifier));
                return;
            }
            if (enabled_ && on_list) on_list(rows[k].keyword, rows[k].check != KeywordRow::Check::All);
            return;
        }
}

}  // namespace otaru::app
