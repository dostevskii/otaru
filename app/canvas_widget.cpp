#include "app/canvas_widget.hpp"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QUrl>
#include <QWheelEvent>

#include <cmath>

#include "app/platform.hpp"
#include "app/style.hpp"

namespace otaru::app {

std::vector<std::filesystem::path> dropped_paths(const QMimeData* data) {
    std::vector<std::filesystem::path> v;
    if (data)
        for (const QUrl& u : data->urls())
            if (u.isLocalFile()) v.emplace_back(u.toLocalFile().toStdWString());
    return v;
}

CanvasWidget::CanvasWidget(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_PaintOnScreen);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_InputMethodEnabled, false);
    setFocusPolicy(Qt::ClickFocus);
    setAcceptDrops(true);
    setMouseTracking(true);
}

void CanvasWidget::dragEnterEvent(QDragEnterEvent* e) {
    if (!dropped_paths(e->mimeData()).empty()) e->acceptProposedAction();
}

void CanvasWidget::dropEvent(QDropEvent* e) {
    const std::vector<std::filesystem::path> paths = dropped_paths(e->mimeData());
    if (paths.empty()) return;
    e->acceptProposedAction();
    if (on_drop) on_drop(paths);
}

QSize CanvasWidget::device_size() const {
    const double r = devicePixelRatioF();
    return {qRound(width() * r), qRound(height() * r)};
}

uintptr_t CanvasWidget::native() const { return canvas_surface(uintptr_t(winId())); }

void CanvasWidget::resizeEvent(QResizeEvent*) {
    fit_canvas_surface(uintptr_t(winId()));
    redraw();
}

void CanvasWidget::paintEvent(QPaintEvent*) { redraw(); }

std::optional<QPointF> CanvasWidget::mouse_device() const {
    if (!mouse_) return std::nullopt;
    return *mouse_ * devicePixelRatioF();
}

void CanvasWidget::show_cursor(CanvasCursor c) {
    const double r = devicePixelRatioF();
    if (c == cursor_ && r == cursor_dpr_) return;
    cursor_ = c, cursor_dpr_ = r;
    switch (c) {
        case CanvasCursor::Arrow: return setCursor(Qt::ArrowCursor);
        case CanvasCursor::ZoomIn: return setCursor(style::zoom_cursor(r));
        case CanvasCursor::OpenHand: return setCursor(Qt::OpenHandCursor);
        case CanvasCursor::ClosedHand: return setCursor(Qt::ClosedHandCursor);
        case CanvasCursor::Cross: return setCursor(Qt::CrossCursor);
        case CanvasCursor::Shape: return setCursor(shape_);
        case CanvasCursor::Rotate: return setCursor(style::rotate_cursor(r));
    }
}

void CanvasWidget::show_shape(Qt::CursorShape s) {
    const double r = devicePixelRatioF();
    if (cursor_ == CanvasCursor::Shape && shape_ == s && r == cursor_dpr_) return;
    cursor_ = CanvasCursor::Shape, cursor_dpr_ = r, shape_ = s;
    setCursor(s);
}

void CanvasWidget::set_picking(bool on) {
    if (on == picking_) return hover();
    picking_ = on;
    if (on) {
        setFocus(Qt::OtherFocusReason);
        qApp->installEventFilter(this);   // Esc ends the mode whichever widget has the focus (a slider, a box)
    } else {
        qApp->removeEventFilter(this);
    }
    hover();
}

void CanvasWidget::end_picking() {
    set_picking(false);
    if (on_pick_end) on_pick_end();
}

bool CanvasWidget::eventFilter(QObject* o, QEvent* e) {
    if (picking_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        end_picking();
        return true;
    }
    return QWidget::eventFilter(o, e);
}

void CanvasWidget::end_press() {
    if (!press_) return;
    press_.reset();
    if (crop_ && on_crop_lost) on_crop_lost();   // plan 15c: the held crop drag ends as its let-go
    hover();
}

bool CanvasWidget::event(QEvent* e) {
    if (e->type() == QEvent::WindowDeactivate) end_press();
    if (e->type() == QEvent::DevicePixelRatioChange) fit_canvas_surface(uintptr_t(winId()));
    return QWidget::event(e);
}

void CanvasWidget::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    end_press();
    if (picking_) end_picking();   // the canvas went away (the Grid): no click can come
}

void CanvasWidget::leaveEvent(QEvent* e) {
    QWidget::leaveEvent(e);
    mouse_.reset();
    hover();   // plan 24 task 11: the brush cursor drawn over the picture goes
}

void CanvasWidget::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    end_press();   // a let-go never seen
    press_ = Press{e->position(), e->position()};
    mouse_ = e->position();
    if (crop_) {   // plan 15c: the crop tool's press (no click, no pan)
        if (on_crop_down) on_crop_down(e->position() * devicePixelRatioF());
        return hover();
    }
    hover();
}

void CanvasWidget::mouseMoveEvent(QMouseEvent* e) {
    if (press_ && !(e->buttons() & Qt::LeftButton)) end_press();   // its let-go went elsewhere (a menu took the grab)
    mouse_ = e->position();
    if (crop_) {
        if (on_crop_move) on_crop_move(e->position() * devicePixelRatioF());
        return hover();
    }
    if (press_ && !press_->dragging &&
        (e->position() - press_->from).manhattanLength() >= QApplication::startDragDistance())
        press_->dragging = true;   // from here it pans, starting with the whole offset since the press
    if (press_ && press_->dragging) {
        const QPointF d = (e->position() - press_->last) * devicePixelRatioF();
        press_->last = e->position();
        if (on_pan) on_pan(d.x(), d.y());
    }
    hover();
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !press_) return QWidget::mouseReleaseEvent(e);
    const Press p = *press_;
    press_.reset();
    mouse_ = e->position();
    if (crop_) {
        if (on_crop_up) on_crop_up(e->position() * devicePixelRatioF());
        return hover();
    }
    if (!p.dragging && picking_) {   // P12-R7: the eyedropper's click, the mode over before the pick
        const QPointF d = p.from * devicePixelRatioF();
        end_picking();
        if (on_pick) on_pick(int(std::floor(d.x())), int(std::floor(d.y())));
    } else if (!p.dragging && on_click) {
        on_click(p.from * devicePixelRatioF());
    }
    hover();
}

void CanvasWidget::wheelEvent(QWheelEvent* e) {
    if (on_wheel && on_wheel(e->angleDelta().y())) return e->accept();
    QWidget::wheelEvent(e);
}

void CanvasWidget::contextMenuEvent(QContextMenuEvent* e) {
    if (on_context) on_context(QPointF(e->pos()) * devicePixelRatioF(), e->globalPos());
}

}  // namespace otaru::app
