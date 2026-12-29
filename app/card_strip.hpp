#pragma once
// The film or paper card row of the Film & Paper section (plan 11 task 8, P11-R12; spec 12.6 "필름·인화지 카드"): one line
// of kStockW x kStockH cards in shelves (a small name above each shelf's first card), scrolled across (Shift+wheel and a
// drag; the plain wheel goes on to the panel). A card is the photo rendered with that stock (the pictures come from
// MainWindow through set_picture), a dark cell before its picture, kStockRadius corners, its name in white over a shadow
// at its foot, the chosen one in a kStockFrame selection_frame line, the recommended paper with a dot. A left press and
// release on a card is on_pick(its stock). It takes no focus (the keys stay with the window: ←/→ browse the photos,
// 12.4). Its own scroll bar (the film strip's look) runs along its bottom while it can scroll. UI thread only.
#include <QColor>
#include <QImage>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/strings.hpp"

class QScrollBar;

namespace otaru::app {

// The film's swatch colour (SpektraLab StockCatalog.json "swatch"), the dot of the paper recommended for it; a neutral grey
// for a stock it has none of.
QColor film_swatch(const std::string& stock);

struct CardItem {
    std::string stock;
    QString name;
    Str shelf;   // consecutive items of one shelf, the shelves in order
    std::string source = "spektrafilm";   // the data folder (P13b-R12): a card of another one wears a tag and a tooltip
};

class CardStrip : public QWidget {
public:
    explicit CardStrip(QWidget* parent);
    void set_items(std::vector<CardItem> items);   // pictures dropped, scrolled to the start
    size_t size() const { return items_.size(); }
    const CardItem& item(size_t i) const { return items_[i].item; }
    std::optional<size_t> index_of(const std::string& stock) const;
    // The chosen card's frame; empty: none. A card that changes is scrolled to, the least that shows it whole (once the
    // strip is shown and has its width).
    void set_current(const std::string& stock);
    const std::string& current() const { return current_; }
    // The recommended card (its dot, in `dot`); empty: none
    void set_recommended(const std::string& stock, QColor dot);
    const std::string& recommended() const { return recommended_; }
    // Card i's picture, made for `key` (card_key); device px at this widget's ratio (a scaled copy is drawn otherwise)
    void set_picture(size_t i, uint64_t key, QImage img);
    uint64_t picture_key(size_t i) const { return items_[i].key; }   // 0: none
    bool has_picture(size_t i) const { return !items_[i].picture.isNull(); }
    const QImage& picture(size_t i) const { return items_[i].picture; }
    void set_failed(size_t i, bool failed);   // a quiet placeholder text on the dark cell (no picture to show)
    bool failed(size_t i) const { return items_[i].failed; }
    void clear_pictures();
    void stale();   // the pictures stay (no flash) but are of no card's key: asked for again
    // The cards to ask for, visible ones first (left to right), then the others by their distance from the visible
    // ones; none while the strip is hidden (a folded section, a hidden panel).
    std::vector<size_t> order() const;
    std::vector<size_t> visible() const;   // the cards that show on screen, at least in part
    QSize device_card() const;             // a card's size in device px at this widget's pixel ratio
    QRectF card_rect(size_t i) const;      // in this widget, scrolled (logical px)
    int scroll() const;
    void set_scroll(int x);
    QScrollBar* scroll_bar() const { return bar_; }
    int content_width() const { return content_; }
    void retranslate() { update(); }
    std::function<void(const std::string&)> on_pick;
    std::function<void()> on_view;   // the scroll, the size, the pixel ratio or the visibility changed

protected:
    bool event(QEvent* e) override;   // also the tooltip of a card with a source tag
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;

private:
    struct Slot {
        CardItem item;
        double x = 0;   // from the content's left, unscrolled
        QImage picture;
        uint64_t key = 0;
        bool failed = false;
    };
    void lay_out();
    std::optional<size_t> card_at(QPointF p) const;
    void view_changed();
    void reveal_current();

    std::vector<Slot> items_;
    std::string current_, recommended_;
    QColor dot_;
    int content_ = 0;
    QScrollBar* bar_;
    struct Press {
        QPointF at;
        int scroll0 = 0;
        std::optional<size_t> card;
        bool dragged = false;
    };
    std::optional<Press> press_;
    bool reveal_pending_ = false;
};

}  // namespace otaru::app
