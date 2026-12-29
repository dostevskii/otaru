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

#include "app/compare_pair.hpp"
#include "app/photo_meta.hpp"
#include "app/theme.hpp"
#include "app/thumb_layout.hpp"

namespace otaru::display {
struct DisplayLut;
}

namespace otaru::app {

// Grid, Loupe and Compare as three small QPainter icons (2x2 squares, one square, two squares side by side), drawn in style::ui()'s
// colours; the current mode's in kAccent, the one under the mouse on a control-coloured pill. A press is on_pick(kind). The tooltip
// of a button is set_tip's text.
class ViewIcons : public QWidget {
public:
    enum Kind { Grid, Loupe, Compare };
    static constexpr int kButtonW = 24, kButtonH = 22, kButtonGap = 2;
    explicit ViewIcons(QWidget* parent);
    void set_current(std::optional<Kind> k);
    void set_tip(Kind k, const QString& text);
    QRect button(Kind k) const;   // in this widget
    std::function<void(Kind)> on_pick;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent*) override;

private:
    std::optional<Kind> at(QPoint p) const;
    std::optional<Kind> current_, hover_;
    std::array<QString, 3> tips_;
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
    std::function<void(int)> on_press, on_open;   // a left press, a double click: the side
    std::function<void(QPoint global)> on_ground; // a right press anywhere: the background colour menu
    void set_ground(const theme::Colours& c) { ground_ = c; update(); }   // the colours that read on it (theme::ground_colours); none: the theme's
    std::function<void()> on_resize;              // laid out again (the pictures' size may change)

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;

private:
    int side_at(QPoint p) const;   // -1: none
    std::array<Side, 2> sides_;
    std::optional<theme::Colours> ground_;
    std::shared_ptr<const display::DisplayLut> lut_;
};

}  // namespace otaru::app
