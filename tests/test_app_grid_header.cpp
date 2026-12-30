// app_grid_header: the grid's header card (plan 14c task 6, P14c-R13): what each click on the filter bar makes of a PhotoFilter (the
// model, pure), the count text, and the card made offscreen at two widths in both languages (never shown).
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

#include <cstring>
#include <random>
#include <string>

#include "app/grid_header.hpp"
#include "app/qtr.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

void test_bar_model() {
    const PhotoFilter none;
    PhotoFilter f = filter_toggle_flag(none, Flag::Pick);
    CHECK(f.flags == std::set<Flag>{Flag::Pick});
    CHECK(filter_toggle_flag(f, Flag::Pick).flags.empty());
    f = filter_toggle_flag(f, Flag::Reject);   // independent of the first
    CHECK((f.flags == std::set<Flag>{Flag::Pick, Flag::Reject}));

    PhotoFilter l = filter_toggle_label(none, Label::Red);
    l = filter_toggle_label(l, Label::None);
    CHECK((l.labels == std::set<Label>{Label::Red, Label::None}));
    CHECK((filter_toggle_label(l, Label::Red).labels == std::set<Label>{Label::None}));

    PhotoFilter r = filter_click_star(none, 3);
    CHECK(r.op == RatingOp::AtLeast && r.rating == 3 && r.rating_set());
    r = filter_click_star(r, 3);   // the same star again
    CHECK(!r.rating_set() && r.op == RatingOp::AtLeast && r.rating == 0);
    r = filter_cycle_op(filter_click_star(none, 4));
    CHECK(r.op == RatingOp::AtMost && r.rating == 4);
    r = filter_cycle_op(r);
    CHECK(r.op == RatingOp::Equal);
    r = filter_click_star(r, 2);   // the operator is kept
    CHECK(r.op == RatingOp::Equal && r.rating == 2);
    r = filter_click_star(r, 2);   // the same star again: no rating condition (the operator back to its default too)
    CHECK(!r.rating_set());
    PhotoFilter c = none;
    for (int k = 0; k < 3; ++k) c = filter_cycle_op(c);
    CHECK(c.op == RatingOp::AtLeast);

    PhotoFilter e = filter_toggle_edited(none, true);
    CHECK(e.edited && *e.edited);
    e = filter_toggle_edited(e, false);   // the other replaces
    CHECK(e.edited && !*e.edited);
    CHECK(!filter_toggle_edited(e, false).edited);   // the same again clears

    PhotoFilter all = filter_click_star(filter_toggle_label(filter_toggle_flag(none, Flag::Pick), Label::Red), 3);
    all = filter_toggle_edited(all, true);
    all.enabled = false;
    const PhotoFilter cleared = filter_cleared(all);
    CHECK(!cleared.any() && !cleared.enabled);   // `enabled` kept
    CHECK(filter_cleared(none) == none && filter_cleared(none).enabled);
}

// What the Library > Filter menu does for a condition (MainWindow::make_filter_menu's edits): the target set the same way
PhotoFilter menu_flag(PhotoFilter f, Flag x) {
    if (f.flags.contains(x)) f.flags.erase(x);
    else f.flags.insert(x);
    return f;
}
PhotoFilter menu_label(PhotoFilter f, Label x) {
    if (f.labels.contains(x)) f.labels.erase(x);
    else f.labels.insert(x);
    return f;
}

void test_same_filter_everywhere() {
    std::mt19937 rng(14);
    constexpr Flag kFlags[] = {Flag::Pick, Flag::None, Flag::Reject};
    constexpr Label kLabels[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};
    constexpr RatingOp kOps[] = {RatingOp::AtLeast, RatingOp::AtMost, RatingOp::Equal};
    for (int run = 0; run < 200; ++run) {
        PhotoFilter bar, menu;
        FilterBook book_bar, book_menu;
        for (int step = 0; step < 12; ++step) {
            switch (rng() % 5) {
                case 0: {
                    const Flag x = kFlags[rng() % 3];
                    bar = filter_toggle_flag(bar, x);
                    menu = menu_flag(menu, x);
                    break;
                }
                case 1: {
                    const Label x = kLabels[rng() % 6];
                    bar = filter_toggle_label(bar, x);
                    menu = menu_label(menu, x);
                    break;
                }
                case 2: {   // the menu's Rating submenu: the operator it is on, then the star count
                    const int k = 1 + int(rng() % 5);
                    const bool same = menu.rating == k && menu.rating_set();
                    bar = filter_click_star(bar, k);
                    if (same) menu.op = RatingOp::AtLeast, menu.rating = 0;
                    else menu.rating = k;
                    break;
                }
                case 3: {
                    bar = filter_cycle_op(bar);
                    menu.op = kOps[(size_t(menu.op) + 1) % 3];
                    break;
                }
                default: {
                    const bool which = rng() % 2;
                    bar = filter_toggle_edited(bar, which);
                    if (menu.edited && *menu.edited == which) menu.edited.reset();
                    else menu.edited = which;
                    break;
                }
            }
            CHECK(bar == menu);
            book_bar.remember("k", bar);
            book_menu.remember("k", menu);
            CHECK(book_bar.dump() == book_menu.dump());
        }
        // Ctrl+L: `enabled` alone; the conditions stay
        PhotoFilter off = bar;
        off.enabled = false;
        CHECK(filter_cleared(off).enabled == false);
        PhotoFilter back = off;
        back.enabled = true;
        CHECK(back == bar);
    }
}

FilterResult result(size_t total, size_t matched, size_t known, bool active) {
    FilterResult r;
    r.total = total, r.members = total, r.matched = matched, r.known = known, r.active = active;
    return r;
}

void test_count_text(Lang lang) {
    set_language(lang);
    const bool en = lang == Lang::En;
    PhotoFilter none, f;
    f.rating = 3;
    const FilterResult plain = result(3708, 3708, 3708, false), hit = result(3708, 12, 3708, true), reading = result(3708, 12, 1204, true);
    CHECK(grid_count_text(3708, 3708, 0, plain, none) == (en ? L"3,708 photos" : L"사진 3,708장"));
    CHECK(grid_count_text(3708, 3708, 12, plain, none) == (en ? L"3,708 photos · 12 selected" : L"사진 3,708장 · 12장 선택"));
    CHECK(grid_count_text(1, 1, 0, result(1, 1, 1, false), none) == (en ? L"1 photo" : L"사진 1장"));
    CHECK(grid_count_text(12, 3708, 1, hit, f) ==
          (en ? L"12 of 3,708 photos · 1 selected · Filter: ★≥3" : L"사진 3,708장 중 12장 · 1장 선택 · 필터링: ★≥3"));
    CHECK(grid_count_text(12, 3708, 1, reading, f) ==
          (en ? L"12 of 3,708 photos · 1 selected · Filter: ★≥3 · Reading 1,204 / 3,708"
              : L"사진 3,708장 중 12장 · 1장 선택 · 필터링: ★≥3 · 읽는 중 1,204 / 3,708"));
    CHECK(result(3708, 0, 3708, true).none() && !result(3708, 0, 1204, true).none());   // the notice is 14b's
    set_language(Lang::En);
}

bool inside(const QRectF& r, const QRectF& outer) { return r.isEmpty() || outer.contains(r); }

void test_widget(int width, Lang lang) {
    set_language(lang);
    GridHeader h(nullptr);
    h.resize(width, theme::kGridHeadHeight);
    PhotoFilter f;
    f = filter_toggle_flag(f, Flag::Pick);
    f = filter_click_star(f, 3);
    f = filter_toggle_label(f, Label::Red);
    f = filter_toggle_edited(f, true);
    FilterBook book;
    h.sync(f, book, SortSpec{SortKey::Time, true}, 160, L"12 of 3,708 photos · 1 selected · Filter: ★≥3, Picked, Red, Edited · Reading 1,204 / 3,708");
    const GridHeader::Parts p = h.parts();
    const QRectF whole(0, 0, width, theme::kGridHeadHeight);
    std::vector<QRectF> all = {p.count, p.sort_box, p.sort_dir, p.slider, p.op, p.lock, p.clear};
    for (const auto& r : p.flag) all.push_back(r);
    for (const auto& r : p.star) all.push_back(r);
    for (const auto& r : p.label) all.push_back(r);
    for (const auto& r : p.edited) all.push_back(r);
    for (const QRectF& r : all) CHECK(inside(r, whole));
    // nothing overlaps (the chips' hit rects above all)
    for (size_t i = 0; i < all.size(); ++i)
        for (size_t j = i + 1; j < all.size(); ++j)
            if (!all[i].isEmpty() && !all[j].isEmpty()) CHECK(!all[i].intersects(all[j]));
    // the right controls are where they were with a long or a short count: the count elides before they move
    h.sync(f, book, SortSpec{SortKey::Time, true}, 160, L"1 photo");
    const GridHeader::Parts q = h.parts();
    CHECK(q.sort_box == p.sort_box && q.slider == p.slider && q.sort_dir == p.sort_dir);
    CHECK(p.count.right() <= p.sort_box.left() && !p.count.isEmpty());
    // at 1,100 px everything is there
    if (width >= 1000) {
        for (const auto& r : p.star) CHECK(!r.isEmpty());
        for (const auto& r : p.label) CHECK(!r.isEmpty());
        CHECK(!p.edited[0].isEmpty() && !p.lock.isEmpty() && !p.clear.isEmpty() && !p.op.isEmpty());
    }
    // sync() draws the filter {Pick, ★≥3, Red, Edited}, each part pressed
    const GridHeader::Lit& lit = h.lit();
    CHECK(lit.flag[0] && !lit.flag[1] && !lit.flag[2] && lit.stars == 3 && lit.op);
    CHECK(lit.label[0] && !lit.label[5] && lit.edited[0] && !lit.edited[1] && lit.clear && !lit.lock);
    CHECK(h.sort_box()->currentIndex() == 1 && h.cell() == 160);
    book.lock = true;
    h.sync(PhotoFilter{}, book, SortSpec{}, 112, L"x");
    CHECK(h.lit().lock && !h.lit().clear && h.lit().stars == 0 && !h.lit().op && h.sort_box()->currentIndex() == 0);
    CHECK(!h.grab().isNull());   // drawn without a crash
    set_language(Lang::En);
}

// ---- plan 26 task 3: the search box and the keyword chip ----
struct Searches {
    std::vector<std::wstring> sent;
    int leave = 0;
    void hook(GridHeader& h) {
        h.on_search = [this](std::wstring t) { sent.push_back(std::move(t)); };
        h.on_search_leave = [this] { ++leave; };
    }
};

void type_text(QLineEdit* box, const QString& text) {
    for (const QChar c : text) {
        const int key = c.isLetter() ? Qt::Key_A + (c.toLower().unicode() - u'a') : int(c.unicode());
        QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier, QString(c)), up(QEvent::KeyRelease, key, Qt::NoModifier, QString(c));
        QCoreApplication::sendEvent(box, &down);
        QCoreApplication::sendEvent(box, &up);
    }
}

void press_key(QWidget* w, int key) {
    QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier), up(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(w, &down);
    QCoreApplication::sendEvent(w, &up);
}

// runs the event loop for `ms` (the 300 ms timer is a QTimer)
void spin(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

void test_search_place() {
    GridHeader h(nullptr);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
    GridHeader::Parts p = h.parts();
    CHECK(!p.search.isEmpty() && p.search.width() == theme::kHeadSearch);
    CHECK(p.count.right() <= p.search.left() && p.search.right() <= p.sort_box.left() && !p.count.isEmpty());
    CHECK(p.search.height() == p.sort_box.height() && p.search.center().y() == p.sort_box.center().y());   // as high as the sort box, on its line
    CHECK(h.search_box()->geometry().toRectF() == p.search.toRect().toRectF());
    CHECK(h.search_box()->placeholderText() == qtr(Str::SearchBox) && h.search_box()->maxLength() == 256 && h.search_box()->isClearButtonEnabled());
    // narrower: the search box leaves before the sort box does
    int first_without = 0, sort_gone = 0;
    for (int w = 1200; w >= 200; --w) {
        h.resize(w, theme::kGridHeadHeight);
        h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
        p = h.parts();
        if (!p.search.isEmpty()) CHECK(!p.sort_box.isEmpty());
        if (p.search.isEmpty() && !first_without) first_without = w;
        if (p.sort_box.isEmpty() && !sort_gone) sort_gone = w;
    }
    CHECK(first_without > 0 && sort_gone > 0 && first_without > sort_gone);
    // elastic (plan 26 fix 1): 180 wide when wide, 110..180 in between, the cut-off where the box would be under 110; the 1100 px window's grid card (about 500) shows it
    for (int w = first_without + 1; w <= 1200; ++w) {
        h.resize(w, theme::kGridHeadHeight);
        h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
        p = h.parts();
        CHECK(p.search.width() >= theme::kHeadSearchMin && p.search.width() <= theme::kHeadSearch);
        CHECK(p.count.width() >= theme::kHeadCountMin);
    }
    h.resize(1200, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
    CHECK(h.parts().search.width() == theme::kHeadSearch);
    h.resize(500, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
    CHECK(h.search_box()->isVisibleTo(&h) && h.search_box()->width() >= 110 && h.search_box()->width() <= 180);
    CHECK(first_without < 500);   // the cut-off width (here pinned: 110 + gap + count 96 + the right controls)
    h.resize(first_without + 1, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
    CHECK(h.parts().search.width() == theme::kHeadSearchMin);
    h.resize(first_without, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"3,708 photos");
    CHECK(h.parts().search.isEmpty() && !h.parts().sort_box.isEmpty() && h.search_box()->isHidden());
    h.focus_search();   // nothing to focus: no crash, no focus
    CHECK(!h.search_box()->hasFocus());
}

void test_search_debounce() {
    GridHeader h(nullptr);
    Searches s;
    s.hook(h);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"x");
    type_text(h.search_box(), QStringLiteral("kyo"));
    QCoreApplication::processEvents();
    CHECK(h.search_box()->text() == QStringLiteral("kyo") && s.sent.empty());   // not at once
    spin(150);
    CHECK(s.sent.empty());
    spin(400);   // 300 ms after the last edit: one commit
    CHECK(s.sent.size() == 1 && s.sent[0] == L"kyo");
    spin(400);
    CHECK(s.sent.size() == 1);
    // Enter: at once, once; the timer does not send it again
    type_text(h.search_box(), QStringLiteral("to"));
    press_key(h.search_box(), Qt::Key_Return);
    CHECK(s.sent.size() == 2 && s.sent[1] == L"kyoto");
    spin(450);
    CHECK(s.sent.size() == 2);
    press_key(h.search_box(), Qt::Key_Return);   // the same text again: nothing
    CHECK(s.sent.size() == 2);
    // each new letter starts the 300 ms again: two letters 200 ms apart send once
    type_text(h.search_box(), QStringLiteral("x"));
    spin(200);
    type_text(h.search_box(), QStringLiteral("y"));
    spin(200);
    CHECK(s.sent.size() == 2);
    spin(300);
    CHECK(s.sent.size() == 3 && s.sent[2] == L"kyotoxy");
    // losing the focus commits at once
    type_text(h.search_box(), QStringLiteral("z"));
    QFocusEvent out(QEvent::FocusOut, Qt::TabFocusReason);
    QCoreApplication::sendEvent(h.search_box(), &out);
    CHECK(s.sent.size() == 4 && s.sent[3] == L"kyotoxyz");
}

void test_pending_commit() {   // Review Focus 2
    GridHeader h(nullptr);
    Searches s;
    s.hook(h);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"x");
    CHECK(!h.commit_search() && s.sent.empty());   // nothing typed
    type_text(h.search_box(), QStringLiteral("ab"));
    CHECK(h.commit_search() && s.sent.size() == 1 && s.sent[0] == L"ab");
    CHECK(!h.commit_search() && s.sent.size() == 1);
    spin(450);
    CHECK(s.sent.size() == 1);   // the timer was stopped
    PhotoFilter other;
    other.text = L"zzz";
    h.sync(other, book, SortSpec{}, 160, L"x");   // committed: the box follows the filter
    CHECK(h.search_box()->text() == QStringLiteral("zzz"));
    type_text(h.search_box(), QStringLiteral("x"));
    PhotoFilter third;
    third.text = L"q";
    h.sync(third, book, SortSpec{}, 160, L"x");   // not committed: the typed text stays
    CHECK(h.search_box()->text() == QStringLiteral("zzzx"));
    CHECK(h.commit_search() && s.sent.size() == 2 && s.sent[1] == L"zzzx");
    h.sync(third, book, SortSpec{}, 160, L"x");
    CHECK(h.search_box()->text() == QStringLiteral("q"));
    CHECK(h.lit().clear);   // a text alone is a condition
}

void test_search_esc() {
    GridHeader h(nullptr);
    Searches s;
    s.hook(h);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"x");
    type_text(h.search_box(), QStringLiteral("abc"));
    press_key(h.search_box(), Qt::Key_Escape);
    CHECK(s.sent.size() == 1 && s.sent[0] == L"abc" && s.leave == 1 && h.search_box()->text() == QStringLiteral("abc"));
    press_key(h.search_box(), Qt::Key_Escape);   // nothing pending: only the leave
    CHECK(s.sent.size() == 1 && s.leave == 2);
    spin(450);
    CHECK(s.sent.size() == 1);
}

void test_keyword_chip() {
    GridHeader h(nullptr);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    PhotoFilter none;
    h.sync(none, book, SortSpec{}, 160, L"x");
    CHECK(h.parts().keywords.isEmpty() && !h.lit().keywords);
    PhotoFilter f;
    f.text = L"kyoto";
    f.keywords = {L"Kyoto", L"Temple"};
    f = filter_toggle_flag(f, Flag::Pick);
    h.sync(f, book, SortSpec{}, 160, L"x");
    const GridHeader::Parts p = h.parts();
    CHECK(!p.keywords.isEmpty() && h.lit().keywords && p.keywords.width() <= 160);
    CHECK(p.keywords.left() >= p.edited[1].right() && p.keywords.top() == p.edited[0].top());   // after the Edited chips, on their line
    for (const QRectF& r : {p.lock, p.clear}) CHECK(!p.keywords.intersects(r));
    const PhotoFilter cut = filter_without_keywords(f);
    CHECK(cut.keywords.empty() && cut.text == L"kyoto" && cut.flags == f.flags && cut.enabled == f.enabled);
    PhotoFilter got;
    bool called = false;
    h.on_filter = [&](PhotoFilter x) { got = x, called = true; };
    const QPointF c = p.keywords.center();
    QMouseEvent down(QEvent::MouseButtonPress, c, h.mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&h, &down);
    CHECK(called && got == cut);
    // a long list elides at 160 px and still draws
    PhotoFilter many;
    many.keywords = {L"Kyoto", L"Temple", L"Night", L"Street", L"Japan > Osaka", L"Another long keyword"};
    h.sync(many, book, SortSpec{}, 160, L"x");
    CHECK(h.parts().keywords.width() == 160 && !h.grab().isNull());
    // no room: left out
    h.resize(300, theme::kGridHeadHeight);
    h.sync(f, book, SortSpec{}, 160, L"x");
    CHECK(h.parts().keywords.isEmpty());
}

// The layout buttons (owner 2026-12-29): only the one that is off does something
void test_layout_buttons() {
    GridHeader h(nullptr);
    FilterBook book;
    h.resize(1200, theme::kGridHeadHeight);
    int calls = 0;
    bool last = false;
    h.on_masonry = [&](bool on) { ++calls, last = on; };
    const auto press = [&](int i) {
        const QPointF c = h.parts().layout[size_t(i)].center();
        QMouseEvent down(QEvent::MouseButtonPress, c, h.mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&h, &down);
    };
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"x");
    const GridHeader::Parts p = h.parts();
    CHECK(!p.layout[0].isEmpty() && p.sort_dir.right() < p.layout[0].left() && p.layout[0].right() < p.layout[1].left() && p.layout[1].right() < p.slider.left());
    press(0);
    CHECK(calls == 0);
    press(1);
    CHECK(calls == 1 && last);
    const QImage square = h.grab().toImage();
    h.sync(PhotoFilter{}, book, SortSpec{}, 160, L"x", true);
    CHECK(h.grab().toImage() != square);
    press(1);
    CHECK(calls == 1);
    press(0);
    CHECK(calls == 2 && !last);
    h.resize(500, theme::kGridHeadHeight);   // too narrow: they go before the search box does
    CHECK(h.parts().layout[0].isEmpty() && h.parts().layout[1].isEmpty() && !h.parts().search.isEmpty());
}

// The design pictures (plan 26 task 3): the header card in a card, empty, with a typed text and the keyword chip, and too narrow for the search box.
void design(const QString& folder) {
    QDir().mkpath(folder);
    struct Shape {
        const char* name;
        int width;
        bool typed;
    };
    for (const Shape& s : {Shape{"head_empty", 900, false}, Shape{"head_typed", 900, true}, Shape{"head_narrow", 520, true}})
        for (const Lang lang : {Lang::En, Lang::Ko})
            for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
                set_language(lang);
                style::set_theme(th);
                Card card(nullptr);   // never shown: grab() draws it
                auto* column = new QVBoxLayout(&card);
                column->setContentsMargins(8, 4, 8, 4);
                auto* header = new GridHeader(&card);
                header->setFixedWidth(s.width);
                column->addWidget(header);
                PhotoFilter f;
                if (s.typed) {
                    f.text = L"kyoto temple";
                    f.keywords = {L"Japan > Kyoto", L"Temple"};
                    f = filter_toggle_flag(f, Flag::Pick);
                    f = filter_click_star(f, 3);
                    f = filter_toggle_edited(f, true);
                }
                FilterBook book;
                if (s.typed)   // the clear button shows itself when the box is shown and holds a text; the card is never shown, so it is shown here
                    for (QToolButton* b : header->search_box()->findChildren<QToolButton*>()) b->setVisible(true);
                header->sync(f, book, SortSpec{SortKey::Time, true}, 160,
                             s.typed ? L"12 of 3,708 photos · Filter: ★≥3, Picked, Edited" : L"3,708 photos · 12 selected");
                card.resize(s.width + 16, theme::kGridHeadHeight + 8);
                column->activate();
                const QString name = QStringLiteral("%1/3_%2_%3_%4.png")
                                         .arg(folder, QString::fromLatin1(s.name), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                              th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
                CHECK(card.grab().save(name));
            }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    test_search_place();
    test_search_debounce();
    test_pending_commit();
    test_search_esc();
    test_keyword_chip();
    test_layout_buttons();
    test_bar_model();
    test_same_filter_everywhere();
    test_count_text(Lang::En);
    test_count_text(Lang::Ko);
    for (const int w : {1100, 480})
        for (const Lang l : {Lang::En, Lang::Ko}) test_widget(w, l);
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) {
            style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
            for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
            design(QString::fromLocal8Bit(argv[i + 1]));
        }
    return check_result();
}
