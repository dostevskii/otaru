// app_metadata_panel (plan 25 task 3, P25-R5..R7): the Keywords / Keyword List / Metadata panel widget made offscreen (never shown): what it shows
// for a MetadataView, what Enter / losing focus / Esc make of an edit, that a pending edit is committed with the view it was shown for before
// set_view changes it, the Keyword List's clicks, the disabled look, and InfoPanel::content_height(). `--design <folder>` also writes the design
// pictures (EN and KO, Dark Gray and Light Gray; no photos in them).
#include <QApplication>
#include <QDir>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QVBoxLayout>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "app/info_panel.hpp"
#include "app/metadata_panel.hpp"
#include "app/qtr.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

PhotoMetadata photo(std::vector<std::wstring> keywords, std::wstring title = L"", std::wstring city = L"") {
    PhotoMetadata m;
    m.keywords = std::move(keywords);
    m.fields[size_t(MetaField::Title)] = std::move(title);
    m.fields[size_t(MetaField::City)] = std::move(city);
    return m;
}

MetadataView two_photos() {   // A, B on one and A on the other: "A, B*"; the same title; different cities
    return metadata_view({photo({L"A", L"B"}, L"T", L"Kyoto"), photo({L"A"}, L"T", L"Osaka")});
}

struct Calls {
    std::vector<KeywordDiff> keywords;
    std::vector<std::pair<MetaField, std::wstring>> fields;
    std::vector<std::pair<std::wstring, bool>> list;
    int leave = 0;
    void hook(MetadataPanel& p) {
        p.on_keywords = [this](KeywordDiff d) { keywords.push_back(std::move(d)); };
        p.on_field = [this](MetaField f, std::wstring t) { fields.emplace_back(f, std::move(t)); };
        p.on_list = [this](std::wstring k, bool add) { list.emplace_back(std::move(k), add); };
        p.on_leave = [this] { ++leave; };
    }
};

void press(QWidget* w, int key) {
    QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier), up(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(w, &down);
    QCoreApplication::sendEvent(w, &up);
}
void enter(QLineEdit* e) { press(e, Qt::Key_Return); }
void lose_focus(QLineEdit* e) {
    QFocusEvent out(QEvent::FocusOut, Qt::TabFocusReason);
    QCoreApplication::sendEvent(e, &out);
}
void click(MetadataPanel& p, size_t row) {
    const QPointF c = p.row_rect(row).center();
    QMouseEvent down(QEvent::MouseButtonPress, c, p.mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&p, &down);
}

void size_up(QWidget& w, int width) {
    w.resize(width, 700);
    w.layout()->activate();
}

void test_shows_view() {
    MetadataPanel p(nullptr);
    p.set_view(two_photos(), {}, true);
    CHECK(p.keyword_edit()->text() == QStringLiteral("A, B*"));
    CHECK(p.keyword_edit()->placeholderText() == qtr(Str::KeywordsPlaceholder));
    CHECK(p.field_edit(MetaField::Title)->text() == QStringLiteral("T") && p.field_edit(MetaField::Title)->placeholderText().isEmpty());
    QLineEdit* city = p.field_edit(MetaField::City);   // the cities differ: empty, a grey "Mixed"
    CHECK(city->text().isEmpty() && city->placeholderText() == qtr(Str::MetaMixed) && qtr(Str::MetaMixed) == QStringLiteral("Mixed"));
    CHECK(p.field_edit(MetaField::Country)->text().isEmpty() && p.field_edit(MetaField::Country)->placeholderText().isEmpty());   // all empty: no Mixed
    CHECK(!p.keyword_edit()->isReadOnly() && !city->isReadOnly());
    set_language(Lang::Ko);
    p.set_view(two_photos(), {}, true);
    CHECK(city->placeholderText() == QString::fromWCharArray(L"여러 값"));
    set_language(Lang::En);
}

void test_commit_enter() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    p.set_view(two_photos(), {}, true);
    enter(p.keyword_edit());   // the same text: nothing
    CHECK(c.keywords.empty());
    p.keyword_edit()->setText(p.keyword_edit()->text() + QStringLiteral(", C"));
    enter(p.keyword_edit());
    CHECK(c.keywords.size() == 1 && c.keywords[0].add == std::vector<std::wstring>{L"C"} && c.keywords[0].remove.empty());
    enter(p.keyword_edit());   // the same text again (and then focus lost): not again
    lose_focus(p.keyword_edit());
    CHECK(c.keywords.size() == 1);
    p.set_view(two_photos(), {}, true);   // a fresh view and Enter on its own text: nothing
    enter(p.keyword_edit());
    CHECK(c.keywords.size() == 1);
    p.keyword_edit()->setText(QStringLiteral("A, B"));   // the "*" taken off B and the box left: B goes to every photo
    lose_focus(p.keyword_edit());
    CHECK(c.keywords.size() == 2 && c.keywords[1].add == std::vector<std::wstring>{L"B"} && c.keywords[1].remove.empty());
    p.set_view(two_photos(), {}, true);
    p.field_edit(MetaField::Title)->setText(QStringLiteral("New"));   // a field: Enter
    enter(p.field_edit(MetaField::Title));
    CHECK(c.fields.size() == 1 && c.fields[0].first == MetaField::Title && c.fields[0].second == L"New");
    CHECK(c.leave == 0);
}

void test_commit_targets() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    const MetadataView first = two_photos();
    p.set_view(first, {}, true);
    p.keyword_edit()->setText(QStringLiteral("A, C"));   // B removed (it was shown), C added
    p.field_edit(MetaField::Title)->setText(QStringLiteral("Other"));
    const MetadataView second = metadata_view({photo({L"X"}, L"Z")});
    p.set_view(second, {}, true);
    CHECK(c.keywords.size() == 1);   // committed first, by the view it was typed in
    const KeywordDiff want = keyword_diff(first, L"A, C");
    CHECK(c.keywords[0].add == want.add && c.keywords[0].remove == want.remove && c.keywords[0].remove == std::vector<std::wstring>{L"B"});
    CHECK(c.fields.size() == 1 && c.fields[0].first == MetaField::Title && c.fields[0].second == L"Other");
    CHECK(p.keyword_edit()->text() == QStringLiteral("X") && p.field_edit(MetaField::Title)->text() == QStringLiteral("Z"));   // then the new text
    lose_focus(p.keyword_edit());   // nothing is left over
    CHECK(c.keywords.size() == 1 && c.fields.size() == 1);
}

void test_mixed_empty() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    p.set_view(two_photos(), {}, true);
    QLineEdit* city = p.field_edit(MetaField::City);
    lose_focus(city);   // empty and left: nothing
    enter(city);
    CHECK(c.fields.empty());
    city->setText(QStringLiteral("Nara"));
    lose_focus(city);
    CHECK(c.fields.size() == 1 && c.fields[0].first == MetaField::City && c.fields[0].second == L"Nara");
    p.set_view(two_photos(), {}, true);   // a same-valued field cleared is a change (empty is a value there)
    p.field_edit(MetaField::Title)->setText(QString());
    lose_focus(p.field_edit(MetaField::Title));
    CHECK(c.fields.size() == 2 && c.fields[1].first == MetaField::Title && c.fields[1].second.empty());
}

void test_esc_reverts() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    p.set_view(two_photos(), {}, true);
    p.keyword_edit()->setText(QStringLiteral("something else"));
    press(p.keyword_edit(), Qt::Key_Escape);
    CHECK(p.keyword_edit()->text() == QStringLiteral("A, B*") && c.leave == 1);
    lose_focus(p.keyword_edit());   // the window moves the focus on: still nothing to commit
    CHECK(c.keywords.empty() && c.fields.empty());
    p.field_edit(MetaField::Title)->setText(QStringLiteral("zzz"));
    press(p.field_edit(MetaField::Title), Qt::Key_Escape);
    CHECK(p.field_edit(MetaField::Title)->text() == QStringLiteral("T") && c.leave == 2 && c.fields.empty());
}

std::vector<KeywordRow> three_rows() {
    using Check = KeywordRow::Check;
    return {KeywordRow{L"Japan", L"Japan", 0, 0, Check::None},   // a parent that is no keyword is built below: keyword L""
            KeywordRow{L"Japan > Kyoto", L"Kyoto", 1, 7, Check::Some},
            KeywordRow{L"Japan > Osaka", L"Osaka", 1, 3, Check::All},
            KeywordRow{L"Tokyo", L"Tokyo", 0, 2, Check::None}};
}

void test_list_click() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    std::vector<KeywordRow> rows = three_rows();
    rows[0].keyword.clear();   // "Japan" is only a parent
    p.set_view(two_photos(), rows, true);
    size_up(p, theme::kRightPanelWidth);
    for (size_t i = 1; i < rows.size(); ++i) CHECK(p.row_rect(i).top() == p.row_rect(i - 1).bottom() && p.row_rect(i).height() == theme::kRowHeight);
    click(p, 1);   // Some: put on every photo
    CHECK(c.list.size() == 1 && c.list[0].first == L"Japan > Kyoto" && c.list[0].second);
    click(p, 2);   // All: taken off every photo
    CHECK(c.list.size() == 2 && c.list[1].first == L"Japan > Osaka" && !c.list[1].second);
    click(p, 3);   // None: put on
    CHECK(c.list.size() == 3 && c.list[2].first == L"Tokyo" && c.list[2].second);
    click(p, 0);   // the parent: nothing
    CHECK(c.list.size() == 3);
    p.set_view(two_photos(), {}, true);   // no keywords: one line "No keywords", a press on it does nothing
    size_up(p, theme::kRightPanelWidth);
    click(p, 0);
    CHECK(c.list.size() == 3);
}

void click_at(MetadataPanel& p, const QPointF& c, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QMouseEvent down(QEvent::MouseButtonPress, c, p.mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(&p, &down);
}

// how many pixels of `img` inside `r` are close to the colour (a glyph is anti-aliased: some pixels are the ink's own, near enough)
int pixels_near(const QImage& img, const QRectF& rect, QRgb want, int tolerance = 24) {
    const double k = img.devicePixelRatio();   // grab() is at the screen's ratio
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

void test_arrow() {   // plan 26 R5
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    std::vector<std::pair<std::wstring, bool>> filtered;
    p.on_filter_keyword = [&](std::wstring k, bool ctrl) { filtered.emplace_back(std::move(k), ctrl); };
    std::vector<KeywordRow> rows = three_rows();
    rows[0].keyword.clear();   // "Japan" is only a parent
    p.set_view(two_photos(), rows, true);
    size_up(p, theme::kRightPanelWidth);
    CHECK(p.arrow_rect(0).isEmpty() && p.arrow_rect(9).isEmpty());   // a parent row, a row that is not there
    for (size_t i = 1; i < rows.size(); ++i) {
        const QRectF a = p.arrow_rect(i);
        CHECK(a.width() == 12 && a.height() == theme::kRowHeight && a.top() == p.row_rect(i).top());
        CHECK(a.right() == p.row_rect(i).right() - theme::kHeaderPad);   // the right end, where the count ended before
    }
    click_at(p, p.arrow_rect(1).center());
    CHECK(filtered.size() == 1 && filtered[0].first == L"Japan > Kyoto" && !filtered[0].second && c.list.empty());
    click_at(p, p.arrow_rect(3).center(), Qt::ControlModifier);
    CHECK(filtered.size() == 2 && filtered[1].first == L"Tokyo" && filtered[1].second && c.list.empty());
    click_at(p, QPointF(p.row_rect(1).left() + 40, p.row_rect(1).center().y()));   // beside the arrow: the row's own press
    CHECK(filtered.size() == 2 && c.list.size() == 1 && c.list[0].first == L"Japan > Kyoto");
    click_at(p, p.row_rect(0).center());
    CHECK(filtered.size() == 2 && c.list.size() == 1);
    // the colours: accent for a keyword in the filter, muted for the rest
    p.set_filter_keywords({L"Japan > Osaka"});
    const QImage img = p.grab().toImage();
    const QRgb accent = style::colour(style::current_theme() == theme::ThemeName::LightGray ? style::ui().text : theme::kAccent).rgb(), muted = style::colour(style::ui().dim).rgb();
    CHECK(pixels_near(img, p.arrow_rect(2), accent) > 0 && pixels_near(img, p.arrow_rect(1), accent) == 0);
    CHECK(pixels_near(img, p.arrow_rect(1), muted) > 0);
    p.set_filter_keywords({});
    CHECK(pixels_near(p.grab().toImage(), p.arrow_rect(2), accent) == 0);
    // a long name still ends before the count and the arrow
    rows[1].label = L"A very long keyword name that cannot fit in the card at all";
    p.set_view(two_photos(), rows, true);
    CHECK(!p.grab().isNull());
}

void test_disabled() {
    MetadataPanel p(nullptr);
    Calls c;
    c.hook(p);
    p.set_view(two_photos(), three_rows(), false);
    size_up(p, theme::kRightPanelWidth);
    CHECK(p.keyword_edit()->isReadOnly());
    for (size_t f = 0; f < kMetaFieldCount; ++f) CHECK(p.field_edit(MetaField(f))->isReadOnly());
    click(p, 1);
    click(p, 2);
    CHECK(c.list.empty());
    enter(p.keyword_edit());
    lose_focus(p.field_edit(MetaField::City));
    CHECK(c.keywords.empty() && c.fields.empty());
    p.set_view(two_photos(), three_rows(), true);
    CHECK(!p.keyword_edit()->isReadOnly() && !p.field_edit(MetaField::City)->isReadOnly());
    CHECK(!p.typing());   // never shown: nothing has the focus
}

void test_content_height() {
    InfoPanel info(nullptr);
    PhotoRef ref;
    ref.path = L"C:\\x\\a.arw";
    info.set_photo(ref, std::nullopt, PhotoMeta{}, 1);
    CHECK(info.rows().size() == 7);
    double one = 0;
    for (const int w : {318, 400}) {
        info.resize(w, 500);
        const InfoPanel::Parts r = info.parts();
        CHECK(info.content_height() == r.label[5].bottom() + theme::kBodyTop);
        CHECK(info.content_height() > r.value_column.bottom() + 2 * theme::kRowHeight);   // below the seven rows and the stars and flags rows
        if (one == 0) one = info.content_height();
        CHECK(info.content_height() == one);   // the width does not matter
    }
    info.set_photo(ref, std::nullopt, PhotoMeta{}, 5);   // "5 photos selected" takes a row
    CHECK(info.content_height() == one + theme::kRowHeight);
}

// R7: the Metadata boxes start at the x the Info values start at (both from the left edge of the widget), in both languages and at two widths.
void test_one_label_column() {
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        InfoPanel info(nullptr);
        PhotoRef ref;
        ref.path = L"C:\\x\\a.arw";
        info.set_photo(ref, std::nullopt, PhotoMeta{}, 1);
        MetadataPanel p(nullptr);
        p.set_view(two_photos(), {}, true);
        for (const int w : {318, 400}) {
            info.resize(w, 500);
            size_up(p, w);
            const double box_x = p.field_edit(MetaField::Title)->mapTo(&p, QPoint(0, 0)).x();
            CHECK(box_x == std::ceil(info.parts().value_column.left()));
            CHECK(info.parts().value_column.left() >= library_label_width() + theme::kHeaderPad);
        }
    }
    set_language(Lang::En);
}

// The design pictures: the right column as the window will have it, Info above and the panel below, no photo in them.
void design(const QString& folder) {
    QDir().mkpath(folder);
    for (const bool three : {false, true})
        for (const Lang lang : {Lang::En, Lang::Ko})
            for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
                set_language(lang);
                style::set_theme(th);
                QWidget column;   // never shown: grab() draws it
                column.setAutoFillBackground(true);
                QPalette bg = column.palette();
                bg.setColor(QPalette::Window, style::colour(style::ui().background));
                column.setPalette(bg);
                auto* box = new QVBoxLayout(&column);
                box->setContentsMargins(8, 8, 8, 8);
                box->setSpacing(8);
                auto* info = new InfoPanel(&column);
                PhotoRef ref;
                ref.path = L"C:\\photos\\DSC01234.ARW";
                info->set_photo(ref, std::nullopt, PhotoMeta{}, three ? 3 : 1);
                if (!three) info->clear();
                info->setFixedHeight(int(std::ceil(info->content_height())));
                box->addWidget(info);
                auto* card = new Card(&column);
                auto* inner = new QVBoxLayout(card);
                inner->setContentsMargins(0, 0, 0, 0);
                auto* panel = new MetadataPanel(card);
                inner->addWidget(panel);
                box->addWidget(card);
                box->addStretch(1);
                if (three) {
                    PhotoMetadata a = photo({L"Japan > Kyoto", L"Temple", L"night"}, L"Fushimi Inari", L"Kyoto");
                    a.fields[size_t(MetaField::Creator)] = L"Hwangbo";
                    PhotoMetadata b = photo({L"Japan > Kyoto", L"Temple"}, L"Fushimi Inari", L"Osaka");
                    b.fields[size_t(MetaField::Creator)] = L"Hwangbo";
                    PhotoMetadata c = photo({L"Japan > Kyoto", L"street"}, L"Fushimi Inari", L"Kyoto");
                    c.fields[size_t(MetaField::Creator)] = L"Hwangbo";
                    using Check = KeywordRow::Check;
                    panel->set_view(metadata_view({a, b, c}),
                                    {KeywordRow{L"", L"Japan", 0, 0, Check::None}, KeywordRow{L"Japan > Kyoto", L"Kyoto", 1, 128, Check::All},
                                     KeywordRow{L"night", L"night", 0, 9, Check::Some}, KeywordRow{L"street", L"street", 0, 41, Check::Some},
                                     KeywordRow{L"Temple", L"Temple", 0, 12, Check::Some}, KeywordRow{L"unused", L"unused", 0, 1204, Check::None}},
                                    true);
                } else {
                    panel->set_view(metadata_view({}), {}, false);
                }
                column.resize(theme::kRightPanelWidth, 760);
                column.layout()->activate();
                const QString name = QStringLiteral("%1/task3_panel_%2_%3_%4.png")
                                         .arg(folder, three ? QStringLiteral("three") : QStringLiteral("empty"),
                                              lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                              th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
                CHECK(column.grab().save(name));
            }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

// plan 26 task 3: the Keyword List with its arrows, two of them in the filter (accent); a long name; a parent row
void design_arrows(const QString& folder) {
    QDir().mkpath(folder);
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            Card card(nullptr);   // never shown: grab() draws it
            auto* inner = new QVBoxLayout(&card);
            inner->setContentsMargins(0, 0, 0, 0);
            auto* panel = new MetadataPanel(&card);
            inner->addWidget(panel);
            using Check = KeywordRow::Check;
            PhotoMetadata a = photo({L"Japan > Kyoto", L"Temple", L"night"}, L"Fushimi Inari", L"Kyoto");
            panel->set_view(metadata_view({a}),
                            {KeywordRow{L"", L"Japan", 0, 0, Check::None}, KeywordRow{L"Japan > Kyoto", L"Kyoto", 1, 128, Check::All},
                             KeywordRow{L"night", L"night", 0, 9, Check::All}, KeywordRow{L"street", L"street", 0, 41, Check::None},
                             KeywordRow{L"Temple", L"Temple", 0, 12, Check::All},
                             KeywordRow{L"A very long keyword that has to be cut before the arrow", L"A very long keyword that has to be cut before the arrow", 0, 1204,
                                        Check::None}},
                            true);
            panel->set_filter_keywords({L"Japan > Kyoto", L"Temple"});
            card.resize(theme::kRightPanelWidth, 520);
            card.layout()->activate();
            const QString name = QStringLiteral("%1/3_keywordlist_%2_%3.png")
                                     .arg(folder, lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                          th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
            CHECK(card.grab().save(name));
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
    for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
    test_shows_view();
    test_commit_enter();
    test_commit_targets();
    test_mixed_empty();
    test_esc_reverts();
    test_list_click();
    test_arrow();
    test_disabled();
    test_content_height();
    test_one_label_column();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) {
            design(QString::fromLocal8Bit(argv[i + 1]));
            design_arrows(QString::fromLocal8Bit(argv[i + 1]));
        }
    return check_result();
}
