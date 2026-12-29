#include "app/smart_dialog.hpp"

#include <QDate>
#include <QDateEdit>
#include <QCalendarWidget>
#include <QDialogButtonBox>
#include <QLocale>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/collections.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

enum class Kind { None, Text, Rating, Days, Date, Pair, Flag, Label, Edited, Film };

constexpr int kFieldWidth = 150, kOpWidth = 130, kRowGap = 6, kDialogMinWidth = 560, kMaxDays = 36500, kDefaultDays = 30;
constexpr Flag kFlagOrder[] = {Flag::Pick, Flag::None, Flag::Reject};   // the Filter bar's order
constexpr Label kLabelOrder[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};

Kind kind_of(RuleField f, RuleOp op) {
    switch (f) {
        case RuleField::Rating: return Kind::Rating;
        case RuleField::Flag: return Kind::Flag;
        case RuleField::Label: return Kind::Label;
        case RuleField::Edited: return Kind::Edited;
        case RuleField::Film: return Kind::Film;
        case RuleField::CaptureDate: return op == RuleOp::InLastDays ? Kind::Days : op == RuleOp::Between ? Kind::Pair : Kind::Date;
        default: return op == RuleOp::IsEmpty ? Kind::None : Kind::Text;
    }
}

int64_t epoch() { return QDate(1970, 1, 1).toJulianDay(); }
QDate date_of(int32_t day) {
    const QDate d = QDate::fromJulianDay(epoch() + day);
    return d.isValid() ? d : QDate(1970, 1, 1);
}
int32_t day_of(const QDate& d) { return int32_t(d.toJulianDay() - epoch()); }
int32_t today() { return day_of(QDate::currentDate()); }

// default_rule, with what a new row should show: a date is today, a number of days a month
SmartRule fresh_rule(RuleField f) {
    SmartRule r = default_rule(f);
    if (f == RuleField::CaptureDate) r.number = kDefaultDays, r.day = r.day2 = today();
    return r;
}

ChoiceBox* make_choice(QWidget* parent) {   // the window's boxes read at its own text size, as its text boxes do
    auto* b = new ChoiceBox(parent);
    b->set_text_px(kRowFont);
    b->setFixedHeight(kRowHeight);   // every control of a rule row is kRowHeight high
    b->set_fill_height(true);
    return b;
}

QDateEdit* make_date(QWidget* parent, int32_t day) {
    auto* d = new QDateEdit(date_of(day), parent);
    d->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    d->setCalendarPopup(true);
    d->calendarWidget()->setLocale(language() == Lang::Ko ? QLocale(QLocale::Korean) : QLocale(QLocale::English));   // the popup's month and day names follow the UI language
    d->setDateRange(QDate(1, 1, 1), QDate(9999, 12, 31));
    d->setFixedHeight(kRowHeight);
    d->setFont(style::font(kRowFont));
    return d;
}

QSpinBox* make_spin(QWidget* parent, int lo, int hi, int value) {
    auto* s = new QSpinBox(parent);
    s->setRange(lo, hi);
    s->setValue(std::clamp(value, lo, hi));
    s->setFixedHeight(kRowHeight);
    s->setFont(style::font(kRowFont));
    return s;
}

}  // namespace

Str smart_field_str(RuleField f) {
    switch (f) {
        case RuleField::FileName: return Str::InfoFileName;
        case RuleField::Keyword: return Str::SecKeywords;
        case RuleField::AnyText: return Str::SmartFieldAnyText;
        case RuleField::Title:
        case RuleField::Caption:
        case RuleField::Creator:
        case RuleField::Copyright:
        case RuleField::Sublocation:
        case RuleField::City:
        case RuleField::State:
        case RuleField::Country: return Str(int(Str::MetaTitle) + int(f) - int(RuleField::Title));   // MetaField order is the rule's
        case RuleField::CaptureDate: return Str::SmartFieldCaptureDate;
        case RuleField::Camera: return Str::InfoCamera;
        case RuleField::Lens: return Str::InfoLens;
        case RuleField::Rating: return Str::StepRating;
        case RuleField::Flag: return Str::StepFlag;
        case RuleField::Label: return Str::StepLabel;
        case RuleField::Edited: return Str::SmartFieldEdited;
        case RuleField::FileType: return Str::SmartFieldFileType;
        case RuleField::Film: return Str::Film;
    }
    return Str::Film;
}

Str smart_op_str(RuleOp op) { return Str(int(Str::SmartOpContains) + int(op)); }   // RuleOp order

SmartCollectionDialog::SmartCollectionDialog(QWidget* parent, std::vector<FilmName> films) : QDialog(parent), films_(std::move(films)) {
    setObjectName(QStringLiteral("smart_dialog"));
    setMinimumWidth(kDialogMinWidth);
    auto* column = new QVBoxLayout(this);
    column->setSpacing(8);
    auto* name = new FieldEdit(this);
    name_ = name;
    name_->setObjectName(QStringLiteral("smart_name"));
    name_->setPlaceholderText(qtr(Str::PresetNameHint));
    name_->setMaxLength(int(CollectionStore::kMaxName));
    connect(name_, &QLineEdit::textChanged, this, [this] { refresh(); });
    column->addWidget(name_);

    auto* match = new QHBoxLayout;
    match->setSpacing(kRowGap);
    match->setContentsMargins(0, 1, 0, 2);   // as high as a rule row (kRowHeight)
    match_ = make_choice(this);
    match_->setObjectName(QStringLiteral("smart_match"));
    match_->addItems({qtr(Str::SmartAll), qtr(Str::SmartAny)});
    match_->setFixedWidth(90);
    match->addWidget(new QLabel(qtr(Str::SmartMatch), this));
    match->addWidget(match_);
    match->addWidget(new QLabel(qtr(Str::SmartRulesOf), this));
    match->addStretch(1);
    column->addLayout(match);

    rows_layout_ = new QVBoxLayout;
    rows_layout_->setSpacing(8);   // the column's spacing: the Match line and the rules are evenly apart
    column->addLayout(rows_layout_);

    add_ = new QPushButton(QStringLiteral("+ ") + qtr(Str::SmartAddRule), this);
    add_->setObjectName(QStringLiteral("smart_add"));
    add_->setAutoDefault(false);
    connect(add_, &QPushButton::clicked, this, [this] { add_row(); });
    auto* add_line = new QHBoxLayout;
    add_line->addWidget(add_);
    add_line->addStretch(1);
    column->addLayout(add_line);
    column->addStretch(1);

    auto* buttons = new QDialogButtonBox(this);
    ok_ = buttons->addButton(qtr(Str::Ok), QDialogButtonBox::AcceptRole);
    ok_->setObjectName(QStringLiteral("smart_ok"));
    ok_->setDefault(true);
    buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    column->addSpacing(12);   // a gap between the rules and the buttons, as the other dialogs'
    column->addWidget(buttons);
    set(L"", L"", SmartRules{false, {default_rule(RuleField::Keyword)}});
}

void SmartCollectionDialog::set(std::wstring title, std::wstring name, const SmartRules& rules) {
    setWindowTitle(QString::fromStdWString(title));
    name_->setText(QString::fromStdWString(name));
    match_->setCurrentIndex(rules.any ? 1 : 0);
    while (!rows_.empty()) {
        delete rows_.back().box;
        rows_.pop_back();
    }
    for (size_t i = 0; i < rules.rules.size() && i < kMaxRules; ++i) add_rule_row(rules.rules[i]);
    if (rows_.empty()) add_rule_row(default_rule(RuleField::Keyword));
    refresh();
}

size_t SmartCollectionDialog::rows() const { return rows_.size(); }

void SmartCollectionDialog::add_row() {
    if (rows_.size() >= kMaxRules) return;
    add_rule_row(fresh_rule(RuleField::Keyword));
}

void SmartCollectionDialog::add_rule_row(const SmartRule& rule) {
    auto* box = new QWidget(this);
    box->setFixedHeight(kRowHeight);
    auto* line = new QHBoxLayout(box);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(kRowGap);
    auto* field = make_choice(box);
    field->setFixedWidth(kFieldWidth);
    for (int f = 0; f <= int(RuleField::Film); ++f) field->addItem(qtr(smart_field_str(RuleField(f))));
    auto* op = make_choice(box);
    op->setFixedWidth(kOpWidth);
    auto* mid = new QLabel(box);
    mid->hide();
    auto* remove = new QPushButton(QStringLiteral("\u2212"), box);
    remove->setObjectName(QStringLiteral("smart_remove"));
    remove->setAutoDefault(false);
    remove->setFixedSize(28, kRowHeight);
    line->addWidget(field);
    line->addWidget(op);
    line->addWidget(mid);
    line->addWidget(remove);
    rows_.push_back(Row{box, field, op, nullptr, mid, nullptr, remove, line});
    rows_layout_->addWidget(box);
    fill_row(rows_.back(), rule);
    connect(field, &QComboBox::currentIndexChanged, this, [this, box] {
        if (!filling_) field_changed(index_of(box));
    });
    connect(op, &QComboBox::currentIndexChanged, this, [this, box] {
        if (!filling_) op_changed(index_of(box));
    });
    connect(remove, &QPushButton::clicked, this, [this, box] {   // the row goes after the click is over: the button is part of it
        QMetaObject::invokeMethod(
            this,
            [this, box] {
                const size_t i = index_of(box);
                if (i < rows_.size()) remove_row(i);
            },
            Qt::QueuedConnection);
    });
    refresh();
}

void SmartCollectionDialog::remove_row(size_t i) {
    if (rows_.size() <= 1 || i >= rows_.size()) return;
    delete rows_[i].box;
    rows_.erase(rows_.begin() + std::ptrdiff_t(i));
    refresh();
}

size_t SmartCollectionDialog::index_of(const QWidget* row_widget) const {
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].box == row_widget) return i;
    return rows_.size();
}

void SmartCollectionDialog::set_rule(size_t row, const SmartRule& rule) {
    if (row >= rows_.size()) return;
    fill_row(rows_[row], rule);
    refresh();
}

void SmartCollectionDialog::field_changed(size_t row) {
    if (row >= rows_.size()) return;
    set_rule(row, fresh_rule(RuleField(rows_[row].field->currentIndex())));   // the item's first comparison and its default value
}

void SmartCollectionDialog::op_changed(size_t row) {
    if (row >= rows_.size()) return;
    Row& r = rows_[row];
    SmartRule n = rule_of(r);   // the value as the old editors show it
    const Kind was = Kind(r.kind);
    n.op = rule_ops(n.field).at(size_t(std::max(0, r.op->currentIndex())));
    const Kind now = kind_of(n.field, n.op);
    const auto dated = [](Kind k) { return k == Kind::Date || k == Kind::Pair; };
    if (dated(now) && !dated(was)) n.day = n.day2 = today();
    else if (now == Kind::Pair && was == Kind::Date) n.day2 = n.day;
    if (now == Kind::Days && n.number < 1) n.number = kDefaultDays;
    set_rule(row, n);
}

void SmartCollectionDialog::fill_row(Row& r, const SmartRule& rule) {
    filling_ = true;
    r.field->setCurrentIndex(int(rule.field));
    const std::vector<RuleOp> ops = rule_ops(rule.field);
    r.op->clear();
    for (const RuleOp o : ops) r.op->addItem(qtr(smart_op_str(o)));
    const auto at = std::ranges::find(ops, rule.op);
    const size_t oi = at == ops.end() ? 0 : size_t(at - ops.begin());
    r.op->setCurrentIndex(int(oi));
    delete r.value;
    delete r.value2;
    r.value = r.value2 = nullptr;
    const Kind k = kind_of(rule.field, ops.at(oi));
    r.kind = int(k);
    r.mid->setVisible(k == Kind::Days || k == Kind::Pair);
    if (k == Kind::Days) r.mid->setText(qtr(Str::SmartDays));
    if (k == Kind::Pair) r.mid->setText(qtr(Str::SmartAnd));
    const auto choice = [&](std::initializer_list<QString> items) {
        auto* b = make_choice(r.box);
        for (const QString& s : items) b->addItem(s);
        return b;
    };
    switch (k) {
        case Kind::None: r.value = new QWidget(r.box); break;
        case Kind::Text: {
            auto* e = new FieldEdit(r.box);
            e->setFixedHeight(kRowHeight);
            e->setText(QString::fromStdWString(rule.text));
            connect(e, &QLineEdit::textChanged, this, [this] { refresh(); });
            r.value = e;
            break;
        }
        case Kind::Rating: r.value = make_spin(r.box, 0, 5, rule.number); break;
        case Kind::Days: r.value = make_spin(r.box, 1, kMaxDays, rule.number); break;
        case Kind::Date: r.value = make_date(r.box, rule.day); break;
        case Kind::Pair:
            r.value = make_date(r.box, rule.day);
            r.value2 = make_date(r.box, rule.day2);
            break;
        case Kind::Flag: {
            auto* b = choice({qtr(Str::ActFlagPick), qtr(Str::ActFlagNone), qtr(Str::ActFlagReject)});
            b->setCurrentIndex(int(std::ranges::find(kFlagOrder, Flag(std::clamp(rule.number, 0, 2))) - std::begin(kFlagOrder)));
            r.value = b;
            break;
        }
        case Kind::Label: {
            auto* b = choice({qtr(Str::ActLabelRed), qtr(Str::ActLabelYellow), qtr(Str::ActLabelGreen), qtr(Str::ActLabelBlue), qtr(Str::ActLabelPurple),
                              qtr(Str::ActLabelNone)});
            b->setCurrentIndex(int(std::ranges::find(kLabelOrder, Label(std::clamp(rule.number, 0, 5))) - std::begin(kLabelOrder)));
            r.value = b;
            break;
        }
        case Kind::Edited: {
            auto* b = choice({qtr(Str::FilterEdited), qtr(Str::FilterUnedited)});   // the filter bar's words; item 0 is "edited" (number 1)
            b->setCurrentIndex(rule.number == 1 ? 0 : 1);
            r.value = b;
            break;
        }
        case Kind::Film: {
            auto* b = choice({qtr(Str::SmartNone)});
            b->setItemData(0, QString());
            int current = rule.text.empty() ? 0 : -1;
            for (const FilmName& f : films_) {
                b->addItem(QString::fromStdWString(f.name), QString::fromStdString(f.stock));
                if (QString::fromStdString(f.stock) == QString::fromStdWString(rule.text)) current = b->count() - 1;
            }
            if (current < 0) {   // a stock that is not in the list (a profile that was deleted): its id, kept
                b->addItem(QString::fromStdWString(rule.text), QString::fromStdWString(rule.text));
                current = b->count() - 1;
            }
            b->setCurrentIndex(current);
            r.value = b;
            break;
        }
    }
    r.line->insertWidget(2, r.value, 1);
    if (r.value2) r.line->insertWidget(4, r.value2, 1);
    filling_ = false;
}

SmartRule SmartCollectionDialog::rule_of(const Row& r) const {
    SmartRule out;
    out.field = RuleField(r.field->currentIndex());
    out.op = rule_ops(out.field).at(size_t(std::max(0, r.op->currentIndex())));
    switch (Kind(r.kind)) {
        case Kind::None: break;
        case Kind::Text: out.text = qobject_cast<QLineEdit*>(r.value)->text().toStdWString(); break;
        case Kind::Rating:
        case Kind::Days: out.number = qobject_cast<QSpinBox*>(r.value)->value(); break;
        case Kind::Date: out.day = day_of(qobject_cast<QDateEdit*>(r.value)->date()); break;
        case Kind::Pair:
            out.day = day_of(qobject_cast<QDateEdit*>(r.value)->date());
            out.day2 = day_of(qobject_cast<QDateEdit*>(r.value2)->date());
            break;
        case Kind::Flag: out.number = int(kFlagOrder[size_t(std::max(0, qobject_cast<QComboBox*>(r.value)->currentIndex()))]); break;
        case Kind::Label: out.number = int(kLabelOrder[size_t(std::max(0, qobject_cast<QComboBox*>(r.value)->currentIndex()))]); break;
        case Kind::Edited: out.number = qobject_cast<QComboBox*>(r.value)->currentIndex() == 0 ? 1 : 0; break;
        case Kind::Film: out.text = qobject_cast<QComboBox*>(r.value)->currentData().toString().toStdWString(); break;
    }
    return out;
}

SmartAnswer SmartCollectionDialog::answer() const {
    SmartAnswer a;
    a.name = name_->text().trimmed().toStdWString();
    a.rules.any = match_->currentIndex() == 1;
    for (const Row& r : rows_) a.rules.rules.push_back(rule_of(r));
    return a;
}

bool SmartCollectionDialog::ok_enabled() const {
    return !name_->text().trimmed().isEmpty() && std::ranges::all_of(rows_, [this](const Row& r) { return rule_valid(rule_of(r)); });
}

void SmartCollectionDialog::refresh() {
    if (!ok_) return;
    ok_->setEnabled(ok_enabled());
    add_->setEnabled(rows_.size() < kMaxRules);
    for (const Row& r : rows_) r.remove->setEnabled(rows_.size() > 1);
}

QComboBox* SmartCollectionDialog::field_box(size_t row) const { return row < rows_.size() ? rows_[row].field : nullptr; }
QComboBox* SmartCollectionDialog::op_box(size_t row) const { return row < rows_.size() ? rows_[row].op : nullptr; }
QComboBox* SmartCollectionDialog::match_box() const { return match_; }
QLineEdit* SmartCollectionDialog::name_edit() const { return name_; }
QWidget* SmartCollectionDialog::value_widget(size_t row) const { return row < rows_.size() ? rows_[row].value : nullptr; }

}  // namespace otaru::app
