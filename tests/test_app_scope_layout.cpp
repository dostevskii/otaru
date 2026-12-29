// app_scope_layout (plan 15 task 7, P15-R9): the scopes card's head with its third switch cell, made offscreen at the right
// card's narrowest width (kRightPanelWidth) in both languages and never shown: the three-word switch and the 10-bit | %
// switch (Waveform) both fit the head, none over another or over the fold icon, and the switch does not move when the scope
// changes. Printed: the room left between the two switches (px).
#include <QApplication>
#include <QFontDatabase>

#include <iostream>

#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

void test_head(Lang l) {
    set_language(l);
    ScopeCard card(nullptr);
    card.resize(theme::kRightPanelWidth, 145);   // the card fills the right card's column (its margins are inside it)
    card.retranslate();
    const QRectF head = card.head_rect(), icon(head.left(), head.top(), theme::kScopeChevron, head.height());
    card.set_scope(ScopeKind::Histogram, WaveMode::Rgb);
    const QRect kinds = card.scope_switch()->geometry();
    for (const ScopeKind k : {ScopeKind::Histogram, ScopeKind::Waveform, ScopeKind::Vector}) {
        card.set_scope(k, WaveMode::Rgb);
        CHECK(card.scope_switch()->geometry() == kinds);   // the head does not move
        CHECK(head.contains(QRectF(kinds)) && !icon.intersects(QRectF(kinds)));
    }
    const QFontMetricsF m(style::font(theme::kSegSmallFont));
    for (int i = 0; i < 3; ++i)   // each word inside its cell with kSegPad either side
        CHECK(m.horizontalAdvance(card.scope_switch()->text(i)) + 2 * theme::kSegPad <= card.scope_switch()->cell(i).width());
    card.set_scope(ScopeKind::Waveform, WaveMode::Rgb);
    const QRectF scale = card.scale_switch()->geometry();
    std::cout << (l == Lang::Ko ? "ko" : "en") << " room between the switches: " << scale.left() - kinds.right()
              << " px (kinds " << kinds.width() << " wide, scale " << scale.width() << ")" << std::endl;
    CHECK(head.contains(scale) && !icon.intersects(scale) && !QRectF(kinds).intersects(scale));
    CHECK(scale.left() - kinds.right() >= 8);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: the head's face (Pretendard Regular) from the source tree
    CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-Regular.ttf")) >= 0);
    for (const Lang l : {Lang::En, Lang::Ko}) test_head(l);
    set_language(Lang::En);
    return check_result();
}
