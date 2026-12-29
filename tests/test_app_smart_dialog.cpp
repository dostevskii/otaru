// app_smart_dialog (plan 26 task 3, P26-R10, R11): the smart collection's rule editor made offscreen (never shown): the rules it is given come back
// as they were, a changed field resets its comparison and value, the OK button follows the name and the rules, the 1..20 rows, a film that is
// no longer in the list, and the Collections row of a smart collection (the funnel). `--design <folder>` also writes the design pictures
// (EN and KO, Dark Gray and Light Gray).
#include <QApplication>
#include <QCalendarWidget>
#include <QComboBox>
#include <QCoreApplication>
#include <QLocale>
#include <QDateEdit>
#include <QDialogButtonBox>
#include <QDir>
#include <QFontDatabase>
#include <QImage>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "app/qtr.hpp"
#include "app/smart_dialog.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

std::vector<FilmName> films() { return {{"kodak_portra_400", L"Kodak Portra 400"}, {"fuji_pro_400h", L"Fuji Pro 400H"}}; }

SmartRule text_rule(RuleField f, RuleOp op, std::wstring text) {
    SmartRule r = default_rule(f);
    r.op = op;
    r.text = std::move(text);
    return r;
}

SmartRules five_rules(bool any) {
    SmartRules s;
    s.any = any;
    s.rules.push_back(text_rule(RuleField::Keyword, RuleOp::Contains, L"Kyoto"));
    SmartRule date = default_rule(RuleField::CaptureDate);
    date.op = RuleOp::Between;
    date.day = *parse_day("2026-01-01");
    date.day2 = *parse_day("2026-01-31");
    s.rules.push_back(date);
    SmartRule stars = default_rule(RuleField::Rating);
    stars.op = RuleOp::AtLeast;
    stars.number = 3;
    s.rules.push_back(stars);
    SmartRule flag = default_rule(RuleField::Flag);
    flag.op = RuleOp::IsNot;
    flag.number = int(Flag::Reject);
    s.rules.push_back(flag);
    s.rules.push_back(text_rule(RuleField::Film, RuleOp::Is, L"fuji_pro_400h"));
    return s;
}

void test_round_trip() {
    for (const bool any : {false, true}) {
        SmartCollectionDialog d(nullptr, films());
        const SmartRules in = five_rules(any);
        d.set(L"Title", L"Kyoto film", in);
        CHECK(d.rows() == 5 && d.name_edit()->text() == QStringLiteral("Kyoto film"));
        CHECK(d.match_box()->currentIndex() == (any ? 1 : 0));
        const SmartAnswer a = d.answer();
        CHECK(a.name == L"Kyoto film" && a.rules == in);
        CHECK(d.ok_enabled());
        CHECK(d.windowTitle() == QStringLiteral("Title"));
    }
    // every rule kind the table has comes back
    int cases = 0;
    for (int f = 0; f <= int(RuleField::Film); ++f) {
        SmartCollectionDialog d(nullptr, films());
        for (const RuleOp op : rule_ops(RuleField(f))) {
            SmartRule r = default_rule(RuleField(f));   // only the value the field and comparison use is set
            r.op = op;
            const RuleField field = RuleField(f);
            if (field == RuleField::CaptureDate) {
                if (op == RuleOp::InLastDays) r.number = 30;
                else r.day = 20454, r.day2 = op == RuleOp::Between ? 20500 : 0;
            } else if (field == RuleField::Rating) {
                r.number = 2;
            } else if (op != RuleOp::IsEmpty && field != RuleField::Flag && field != RuleField::Label && field != RuleField::Edited) {
                r.text = field == RuleField::Film ? L"kodak_portra_400" : L"x";
            }
            if (!rule_valid(r)) continue;   // not a usable pair or value (a Flag's default, say): not a case
            SmartRules s;
            s.rules.push_back(r);
            d.set(L"T", L"N", s);
            CHECK(d.answer().rules == s);
            ++cases;
        }
    }
    CHECK(cases > 40);
}

void test_field_change() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"N", five_rules(false));
    d.field_box(0)->setCurrentIndex(int(RuleField::Rating));
    CHECK(size_t(d.op_box(0)->count()) == rule_ops(RuleField::Rating).size() && d.op_box(0)->count() == 3);
    CHECK(d.answer().rules.rules[0] == default_rule(RuleField::Rating));
    CHECK(d.answer().rules.rules[1] == five_rules(false).rules[1]);   // the other rows stay
    d.field_box(0)->setCurrentIndex(int(RuleField::CaptureDate));
    CHECK(size_t(d.op_box(0)->count()) == rule_ops(RuleField::CaptureDate).size());
    d.op_box(0)->setCurrentIndex(3);   // Between
    CHECK(d.answer().rules.rules[0].op == RuleOp::Between);
    d.field_box(0)->setCurrentIndex(int(RuleField::Keyword));
    CHECK(d.answer().rules.rules[0] == default_rule(RuleField::Keyword));
    CHECK(!d.ok_enabled());   // an empty text is no rule
}

void test_ok_rules() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"", SmartRules{false, {text_rule(RuleField::Keyword, RuleOp::Contains, L"Kyoto")}});
    CHECK(!d.ok_enabled());   // no name
    d.name_edit()->setText(QStringLiteral("  "));
    CHECK(!d.ok_enabled());   // only spaces
    d.name_edit()->setText(QStringLiteral("Kyoto"));
    CHECK(d.ok_enabled() && d.answer().name == L"Kyoto");
    d.add_row();   // a new row is Keyword with no text
    CHECK(d.rows() == 2 && !d.ok_enabled());
    d.set_rule(1, text_rule(RuleField::Title, RuleOp::Contains, L"temple"));
    CHECK(d.ok_enabled());
    d.set_rule(0, text_rule(RuleField::Keyword, RuleOp::Contains, L""));
    CHECK(!d.ok_enabled());
    d.remove_row(0);
    CHECK(d.rows() == 1 && d.ok_enabled() && d.answer().rules.rules[0].field == RuleField::Title);
    // a new one: one Keyword row with no text, the name empty
    SmartCollectionDialog n(nullptr, films());
    n.set(L"New", L"", SmartRules{false, {default_rule(RuleField::Keyword)}});
    CHECK(n.rows() == 1 && !n.ok_enabled());
    // OK is the dialog's accept button and follows ok_enabled
    for (QPushButton* b : n.findChildren<QPushButton*>(QStringLiteral("smart_ok"))) CHECK(b->isEnabled() == n.ok_enabled());
    CHECK(!n.findChildren<QPushButton*>(QStringLiteral("smart_ok")).isEmpty());
    n.name_edit()->setText(QStringLiteral("x"));
    n.set_rule(0, text_rule(RuleField::Keyword, RuleOp::IsNot, L"a"));
    CHECK(n.findChild<QPushButton*>(QStringLiteral("smart_ok"))->isEnabled());
    // Is empty has no value to ask for
    n.set_rule(0, SmartRule{RuleField::Keyword, RuleOp::IsEmpty, L"", 0, 0, 0});
    CHECK(n.ok_enabled() && n.answer().rules.rules[0].op == RuleOp::IsEmpty);
}

void test_rows_limits() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"N", SmartRules{false, {text_rule(RuleField::Keyword, RuleOp::Contains, L"a")}});
    d.remove_row(0);   // the last row stays
    CHECK(d.rows() == 1 && d.answer().rules.rules[0].text == L"a");
    for (size_t i = 1; i < kMaxRules; ++i) d.add_row();
    CHECK(d.rows() == kMaxRules);
    d.add_row();   // 20 is the most
    CHECK(d.rows() == kMaxRules);
    CHECK(!d.findChild<QPushButton*>(QStringLiteral("smart_add"))->isEnabled());
    d.remove_row(5);
    CHECK(d.rows() == kMaxRules - 1 && d.findChild<QPushButton*>(QStringLiteral("smart_add"))->isEnabled());
    d.remove_row(99);   // not a row
    CHECK(d.rows() == kMaxRules - 1);
    while (d.rows() > 1) d.remove_row(0);
    CHECK(d.rows() == 1 && !d.findChildren<QPushButton*>(QStringLiteral("smart_remove")).isEmpty() &&
          !d.findChildren<QPushButton*>(QStringLiteral("smart_remove"))[0]->isEnabled());   // [-] is off at one row
}

// the real buttons: [+ Add Rule] and each row's [-], clicked (QAbstractButton::click runs the press/release path; the [-] removes by a queued call)
void test_click_buttons() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"N", SmartRules{false, {text_rule(RuleField::Keyword, RuleOp::Contains, L"a"), text_rule(RuleField::Keyword, RuleOp::Contains, L"b")}});
    auto* add = d.findChild<QPushButton*>(QStringLiteral("smart_add"));
    add->click();
    CHECK(d.rows() == 3);
    d.findChildren<QPushButton*>(QStringLiteral("smart_remove"))[0]->click();   // the first row
    QCoreApplication::processEvents();
    CHECK(d.rows() == 2 && d.answer().rules.rules[0].text == L"b");
    d.findChildren<QPushButton*>(QStringLiteral("smart_remove"))[1]->click();
    QCoreApplication::processEvents();
    CHECK(d.rows() == 1 && d.answer().rules.rules[0].text == L"b" && !d.findChildren<QPushButton*>(QStringLiteral("smart_remove"))[0]->isEnabled());
    for (size_t i = 1; i < kMaxRules; ++i) add->click();
    CHECK(d.rows() == kMaxRules && !add->isEnabled());
}

void test_calendar_language() {   // the popup's names follow the UI language
    const Lang before = language();
    for (Lang l : {Lang::Ko, Lang::En}) {
        set_language(l);
        SmartCollectionDialog d(nullptr, films());
        d.set(L"T", L"N", SmartRules{false, {text_rule(RuleField::Keyword, RuleOp::Contains, L"a")}});
        d.set_rule(0, [] { SmartRule r = default_rule(RuleField::CaptureDate); r.op = RuleOp::After; return r; }());
        const auto dates = d.findChildren<QDateEdit*>();
        CHECK(!dates.empty() && dates[0]->calendarWidget()->locale().language() == (l == Lang::Ko ? QLocale::Korean : QLocale::English));
    }
    set_language(before);
}

void test_unknown_film() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"N", SmartRules{false, {text_rule(RuleField::Film, RuleOp::Is, L"gone_stock")}});
    auto* box = qobject_cast<QComboBox*>(d.value_widget(0));
    CHECK(box && box->currentText() == QStringLiteral("gone_stock"));
    CHECK(d.answer().rules.rules[0].text == L"gone_stock" && d.ok_enabled());
    box->setCurrentIndex(1);   // a real film: the first after "None"
    CHECK(d.answer().rules.rules[0].text == L"kodak_portra_400");
    d.set_rule(0, text_rule(RuleField::Film, RuleOp::Is, L""));   // Film None
    CHECK(qobject_cast<QComboBox*>(d.value_widget(0))->currentIndex() == 0 && d.answer().rules.rules[0].text.empty() && d.ok_enabled());
    CHECK(qobject_cast<QComboBox*>(d.value_widget(0))->itemText(0) == qtr(Str::SmartNone));
    d.set_rule(0, text_rule(RuleField::Film, RuleOp::Is, L"fuji_pro_400h"));
    CHECK(qobject_cast<QComboBox*>(d.value_widget(0))->currentText() == QStringLiteral("Fuji Pro 400H"));
}

void test_widgets_and_size() {
    SmartCollectionDialog d(nullptr, films());
    d.set(L"T", L"N", five_rules(false));
    CHECK(d.minimumWidth() >= 560);
    CHECK(qobject_cast<QDateEdit*>(d.value_widget(1)) && qobject_cast<QSpinBox*>(d.value_widget(2)) && qobject_cast<QLineEdit*>(d.value_widget(0)));
    CHECK(qobject_cast<QDateEdit*>(d.value_widget(1))->displayFormat() == QStringLiteral("yyyy-MM-dd"));
    CHECK(qobject_cast<QDateEdit*>(d.value_widget(1))->calendarPopup());
    for (size_t row = 0; row < d.rows(); ++row)   // every control of a rule row is kRowHeight high
        for (const QWidget* w : {static_cast<QWidget*>(d.field_box(row)), static_cast<QWidget*>(d.op_box(row)), d.value_widget(row)})
            CHECK(w->height() == theme::kRowHeight || w->minimumHeight() == theme::kRowHeight);
    CHECK(d.match_box()->count() == 2 && d.field_box(0)->count() == int(RuleField::Film) + 1);
    for (const Lang l : {Lang::En, Lang::Ko}) {   // the words follow the language when the window is made
        set_language(l);
        SmartCollectionDialog e(nullptr, films());
        e.set(L"T", L"N", five_rules(false));
        CHECK(e.field_box(0)->itemText(int(RuleField::FileName)) == qtr(Str::InfoFileName));
        CHECK(!e.grab().isNull());
    }
    set_language(Lang::En);
}

// ---- the Collections row of a smart collection (R10): a funnel at the name's place, the name 4 px after it ----
int pixels_near(const QImage& img, const QRectF& rect, QRgb want, int tolerance = 24) {
    const double k = img.devicePixelRatio();
    const QRectF r(rect.left() * k, rect.top() * k, rect.width() * k, rect.height() * k);
    int n = 0;
    for (int y = int(r.top()); y < int(r.bottom()); ++y)
        for (int x = int(r.left()); x < int(r.right()); ++x) {
            const QRgb c = img.pixel(x, y);
            if (std::abs(qRed(c) - qRed(want)) <= tolerance && std::abs(qGreen(c) - qGreen(want)) <= tolerance &&
                std::abs(qBlue(c) - qBlue(want)) <= tolerance)
                ++n;
        }
    return n;
}

void test_smart_row() {
    for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
        style::set_theme(th);
        PresetList list(nullptr);
        list.resize(theme::kLeftPanelWidth, 200);
        list.set_rows({{"c:1", L"Kyoto", false}, {"c:2", L"Kyoto", true}});
        CHECK(list.rows() == 2 && !list.row_at(0).smart && list.row_at(1).smart);
        const QImage img = list.grab().toImage();
        const QRectF plain = list.row(0), smart = list.row(1);
        const QRgb ink = style::colour(style::ui().secondary_text).rgb();
        const QRectF funnel(theme::kRowIndent, smart.top(), 10, smart.height()), gap(theme::kRowIndent + 10, smart.top(), 4, smart.height());
        CHECK(pixels_near(img, funnel, ink) > 0);   // the funnel is in the text's colour
        CHECK(pixels_near(img, gap, ink) == 0);     // then 4 px, then the name
        CHECK(pixels_near(img, QRectF(theme::kRowIndent + 14, smart.top(), 40, smart.height()), ink) > 0);
        CHECK(pixels_near(img, QRectF(theme::kRowIndent, plain.top(), 10, plain.height()), ink) > 0);   // the plain row's name starts there
        CHECK(list.grab().toImage() != QImage());
        // the two rows do not look alike
        bool differ = false;
        const double k = img.devicePixelRatio();
        for (int y = 0; y < int(plain.height() * k) && !differ; ++y)
            for (int x = 0; x < int(list.width() * k); ++x)
                if (img.pixel(x, y) != img.pixel(x, y + int(smart.top() * k))) {
                    differ = true;
                    break;
                }
        CHECK(differ);
    }
    style::set_theme(theme::ThemeName::DarkGray);
}

// The design pictures: the window with four rules, and the Collections rows with two smart ones among the plain ones
void design(const QString& folder) {
    QDir().mkpath(folder);
    const auto save = [&](QWidget& w, const char* what, Lang lang, theme::ThemeName th) {
        const QString name = QStringLiteral("%1/3_%2_%3_%4.png")
                                 .arg(folder, QString::fromLatin1(what), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                      th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
        CHECK(w.grab().save(name));
    };
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            {
                SmartCollectionDialog d(nullptr, films());
                SmartRules rules;
                rules.any = false;
                rules.rules = {text_rule(RuleField::Keyword, RuleOp::Contains, L"Kyoto"), five_rules(false).rules[1], five_rules(false).rules[2],
                               five_rules(false).rules[4]};
                d.set(lang == Lang::En ? L"Edit Smart Collection" : L"스마트 콜렉션 고치기", L"Kyoto, rated, Fuji", rules);
                d.adjustSize();
                save(d, "dialog", lang, th);
            }
            {
                Card card(nullptr);
                auto* column = new QVBoxLayout(&card);
                column->setContentsMargins(0, 8, 0, 8);
                auto* list = new PresetList(&card);
                list->set_rows({{"c:0", L"All Photos", false}, {"c:1", L"Kyoto", false}, {"c:2", L"Kyoto, 4 stars or more", true},
                                {"c:3", L"Night", false}, {"c:4", L"A smart collection with a long name", true}});
                list->set_current("c:2");
                column->addWidget(list);
                card.resize(theme::kLeftPanelWidth, 5 * theme::kRowHeight + 16);
                column->activate();
                save(card, "collections", lang, th);
            }
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
    for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
    test_round_trip();
    test_field_change();
    test_ok_rules();
    test_rows_limits();
    test_click_buttons();
    test_calendar_language();
    test_unknown_film();
    test_widgets_and_size();
    test_smart_row();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]));
    return check_result();
}
