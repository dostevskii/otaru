#pragma once
// The canvas (P7-R2): a native child QWidget whose window the GPU thread's swapchain shows in. Qt never paints it.
// It is never re-created or re-parented: a new native window would leave the VkSurface on a destroyed HWND.
#include <QPoint>
#include <QPointF>
#include <QWidget>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

#include "app/view.hpp"

class QMimeData;

namespace otaru::app {

// The local files and folders among dropped URLs, in their order (P9-R6); empty when there is none.
std::vector<std::filesystem::path> dropped_paths(const QMimeData* data);

class CanvasWidget : public QWidget {
public:
    // WA_NativeWindow, WA_PaintOnScreen, WA_NoSystemBackground, WA_DontCreateNativeAncestors; Qt::ClickFocus, no
    // input method (P7-R4: E and D work with a Korean IME on); accepts drops; mouse tracking on (P8-R9: the cursor).
    explicit CanvasWidget(QWidget* parent);
    QPaintEngine* paintEngine() const override { return nullptr; }
    uintptr_t native() const;                                  // canvas_surface of its window
    QSize device_size() const;                                 // size() * devicePixelRatioF(), rounded

    std::function<void()> on_redraw;                     // resizeEvent, paintEvent: the owner posts a View
    std::function<void(const std::vector<std::filesystem::path>&)> on_drop;   // a drop's dropped_paths, not empty
    // P8-R9, a left press: let go within QApplication::startDragDistance() (logical px, Manhattan) it is a click at the
    // pressed point; moved that far or more it pans: first the whole offset since the press, then each move (device
    // px), and its let-go is no click. Lightroom's click to zoom: a hand that shakes a little still clicks.
    std::function<void(QPointF device)> on_click;
    std::function<void(double dx, double dy)> on_pan;
    // P12-R7 (the eyedropper): while picking, a left press let go within the drag distance (a click) is no click-to-zoom: the
    // mode ends (on_pick_end) and on_pick gets the pressed point (device px, rounded down); a drag still pans. Esc ends the mode
    // too (the canvas takes the focus when it starts, ClickFocus otherwise); hiding the canvas or a lost press does not pick.
    std::function<void(int x, int y)> on_pick;
    std::function<void()> on_pick_end;
    bool picking() const { return picking_; }
    void set_picking(bool on);   // no callback
    // plan 15c task 5 (crop mode, set_crop): a left press, every move (pressed or not) and the let-go are the owner's (device px) instead of a click and a
    // pan; on_crop_lost: a held press ended without its let-go (a menu, another window, hidden)
    std::function<void(QPointF)> on_crop_down, on_crop_move, on_crop_up;
    std::function<void()> on_crop_lost;
    void set_crop(bool on) {
        crop_ = on;
        if (!on) press_.reset();   // a press held across the end of the mode must not let go as a click-zoom (final review F6)
    }
    void show_shape(Qt::CursorShape s);   // a Qt cursor shape (crop mode's handles); the next show_cursor sets its own again
    std::function<void()> on_hover;   // a move over the canvas, or a press / let-go / end / leave: the owner sets the cursor
    // plan 24 task 11 (P24-R11): the wheel's vertical angle delta (1/8 degree, 120 a notch); true: taken (the brush's size), else the event goes on
    std::function<bool(int delta)> on_wheel;
    // P8-R19: a context menu event (a right click; the menu key) at its device position and its global point. The left
    // button's press, drag and click (above) are not touched by it.
    std::function<void(QPointF device, QPoint global)> on_context;
    bool dragging() const { return press_ && press_->dragging; }   // a press past the threshold, not let go
    std::optional<QPointF> mouse_device() const;   // the last mouse position on it (device px); nullopt after Leave
    // ZoomIn: style::zoom_cursor(devicePixelRatioF()); else Qt's arrow, open and closed hand. Set again only when the
    // kind or the pixel ratio changed.
    void show_cursor(CanvasCursor c);
    CanvasCursor cursor_kind() const { return cursor_; }
    // A press whose let-go never comes (a popup or another window took it) ends at the next press, a move with the left
    // button up, WindowDeactivate (QWidget::event hands it down from the window) or hideEvent: no click.

protected:
    void resizeEvent(QResizeEvent*) override;
    void paintEvent(QPaintEvent*) override;
    bool event(QEvent* e) override;   // WindowDeactivate: end_press()
    void hideEvent(QHideEvent* e) override;   // end_press()
    void leaveEvent(QEvent* e) override;      // the mouse position is forgotten
    bool eventFilter(QObject* o, QEvent* e) override;   // while picking: Esc anywhere in the application ends it
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;   // on_wheel
    void contextMenuEvent(QContextMenuEvent* e) override;   // on_context
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    void redraw() const {
        if (on_redraw) on_redraw();
    }
    void hover() const {
        if (on_hover) on_hover();
    }
    void end_press();   // a press ends without its let-go: no click
    struct Press {
        QPointF from, last;      // the pressed point and the last one panned to (logical px)
        bool dragging = false;   // moved past the threshold
    };
    std::optional<Press> press_;   // a left press not let go
    std::optional<QPointF> mouse_;   // logical px
    bool picking_ = false;
    bool crop_ = false;
    Qt::CursorShape shape_ = Qt::ArrowCursor;
    void end_picking();   // the mode off, the filter removed, on_pick_end
    CanvasCursor cursor_ = CanvasCursor::Arrow;
    double cursor_dpr_ = 0;   // the pixel ratio cursor_ was set at; 0: none set yet
};

}  // namespace otaru::app
