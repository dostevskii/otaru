#pragma once
// The three view icons and the two-photo Compare view (plan 15b task 3, P15b-R2). UI thread only. No renders here: the
// MainWindow asks for them (Thumb jobs, compare_pair says which photos) and hands the pictures over.
#include <QImage>
#include <QWidget>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/compare_pair.hpp"
#include "app/photo_meta.hpp"
#include "app/theme.hpp"
#include "app/thumb_layout.hpp"

namespace otaru::display {
struct DisplayLut;
}

class QDropEvent;
class QMimeData;
class QPainter;

namespace otaru::app {

// Grid, Loupe and Compare as three small QPainter icons (2x2 squares, one square, two squares side by side), drawn in style::ui()'s
// colours; the current mode's in kAccent, the one under the mouse on a control-coloured pill. A press is on_pick(kind). The tooltip
// of a button is set_tip's text.
class IconRow : public QWidget {
public:
    static constexpr int kButtonW = 24, kButtonH = 22, kButtonGap = 2;
    IconRow(QWidget* parent, int n);
    void set_current(std::optional<int> k);
    void set_tip(int k, const QString& text);
    QRect button(int k) const;   // in this widget
    std::function<void(int)> on_pick;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent*) override;
    virtual void glyph(QPainter& p, int k, const QRectF& g) const = 0;   // in the brush's colour, no pen

private:
    std::optional<int> at(QPoint p) const;
    std::optional<int> current_, hover_;
    std::vector<QString> tips_;
};

class ViewIcons : public IconRow {
public:
    enum Kind { Grid, Loupe, Compare };
    explicit ViewIcons(QWidget* parent) : IconRow(parent, 3) {}

protected:
    void glyph(QPainter& p, int k, const QRectF& g) const override;
};

// Image Wipe's four (owner 2027-01-01), in WipeKind's order: a frame whose A side is filled; Mix: two sheets, one over the other
class WipeIcons : public IconRow {
public:
    explicit WipeIcons(QWidget* parent) : IconRow(parent, 4) {}

protected:
    void glyph(QPainter& p, int k, const QRectF& g) const override;
};

// Two cells side by side, each a photo fitted in it with its file name, stars and flag on a line under it (kCellFooter). The left
// cell is the current photo and is framed. An absent side shows the hint instead. No zoom and no pan (out of 15b's scope).
class CompareView : public QWidget {
public:
    struct Side {
        bool present = false;   // false: the hint
        bool current = false;
        std::string key;        // the photo's key: a picture stays for the same photo
        QImage picture;         // null while it is being made
        std::wstring name;
        std::optional<PhotoMeta> meta;
    };
    static constexpr int kMinLongSide = 404, kMaxLongSide = 2048;   // the pictures asked for (device px)
    explicit CompareView(QWidget* parent);
    void set_side(int i, Side s);   // 0 left, 1 right; keeps the picture when the new side has none and the same key
    // The picture of side i from 8-bit B,G,R,A (sRGB, a Thumb's), through the monitor LUT when there is one.
    // ponytail: the LUT pass runs on the UI thread, ~3 M pixels at most; a worker if a hitch is seen.
    void set_picture(int i, const uint8_t* bgra, int w, int h);
    void set_lut(std::shared_ptr<const display::DisplayLut> lut) { lut_ = std::move(lut); }
    const Side& side(int i) const { return sides_[size_t(i)]; }
    Box cell_box(int i) const;      // logical px, in this widget
    Box picture_box(int i) const;   // the cell less its footer, in this widget
    // The device px long side a cell's picture is wanted at: its picture box's, at most kMaxLongSide, at least kMinLongSide
    int wanted_long_side() const;
    std::function<void(int)> on_open;   // a double click: the side
    // A drag over a side: true when it would be taken (the left side then gets its frame); the drop itself
    std::function<bool(int, const QMimeData*)> accepts_drop;
    std::function<void(int, const QMimeData*)> on_drop;
    std::function<void(QPoint global)> on_ground; // a right press anywhere: the background colour menu
    void set_ground(const theme::Colours& c) { ground_ = c; update(); }   // the colours that read on it (theme::ground_colours); none: the theme's
    std::function<void()> on_resize;              // laid out again (the pictures' size may change)

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dragLeaveEvent(QDragLeaveEvent*) override;
    void dropEvent(QDropEvent*) override;

private:
    int side_at(QPoint p) const;   // -1: none
    void drag_over(QDropEvent* e);
    std::array<Side, 2> sides_;
    int drop_ = -1;   // the side a drag is over that would be taken
    std::optional<theme::Colours> ground_;
    std::shared_ptr<const display::DisplayLut> lut_;
};

}  // namespace otaru::app
