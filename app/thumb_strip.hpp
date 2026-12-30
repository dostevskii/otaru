#pragma once
// The film strip and the grid (plan 9 task 5, P9-R14; P9-R15, spec 12.1 "그리드와 필름 스트립은 같은 코드"): one widget
// over the cell maths of thumb_layout.hpp, its pictures from a ThumbCache. UI thread only.
#include <QImage>
#include <QPixmap>
#include <QString>
#include <QWidget>

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/library.hpp"
#include "app/selection.hpp"
#include "app/thumb_layout.hpp"
#include "app/widgets.hpp"

class QPainter;
class QScrollBar;
class QTimer;

namespace otaru::display {
struct DisplayLut;
}

namespace otaru::app {

class EditedMarks;
class ThumbCache;
struct Thumb;

// A source's photos as cells (12.6 그리드 칸): strip (one row as high as the widget, scrolled across, the wheel too) or
// grid (cell() cells, kGridCell at first, in left-aligned rows, scrolled down). No fill of its own (its card's panel). The current cell is
// a card rounded rect (kCellRadius) inside a kCellFrame selectionFrame line, on whole device px. A thumbnail is fitted
// in its cell less kCellPad (fit_in) and drawn from a copy scaled once to its device px (SmoothTransformation; never
// in paintEvent), kept for the visible cells and a screen of cells before and after them, made only while the widget
// is visible: their thumbnails taken from the cache at once, then scaled the visible cells first, at most kFillBudget
// of scaling per event, the rest in later events (P9-R15: the grid keeps ~600 cells, which in one event froze the UI,
// Task 5 review); a thumbnail finished later goes the same way (thumb_ready). Before its thumbnail a 3:2
// plot rect; when there is none, that rect and ThumbNoPreview (kSubFont, dim) centred on it. Its own scroll bar,
// overlay_scroll_bar's look, along its bottom (strip) or right (grid), shown while it can scroll. A left press on a
// cell is on_activate(i, modifiers), a double click on_open(i). It takes no focus and no input method. The cache is held by
// pointer (F6): set_cache points it at another.
class ThumbStrip : public QWidget {
public:
    static constexpr std::chrono::milliseconds kFillBudget{8};
    ThumbStrip(ThumbCache& cache, bool grid, QWidget* parent);
    void set_cache(ThumbCache& cache);   // drawn again from it; on_wish
    // P9-R28: the canvas's monitor LUT (display::build_display_lut) each scaled copy goes through (lut_lookup), null
    // for none; the copies made again, on_wish. The cache keeps sRGB (Task 3).
    void set_lut(std::shared_ptr<const display::DisplayLut> lut);
    const display::DisplayLut* lut() const { return lut_.get(); }   // self-tests
    ThumbCache& cache() const { return *cache_; }   // self-tests
    // their keys made here unless `keys` has one per photo; none current, at `scroll`; on_wish
    void set_photos(const std::vector<PhotoRef>& photos, std::vector<std::string> keys = {}, int scroll = 0);   // the photos that stay keep their scaled pictures
    const std::vector<std::string>& keys() const { return keys_; }   // another strip of the same photos takes them
    void set_current(size_t i);   // its frame; scrolled the least that shows it whole
    // plan 14c task 6 (P14c-R13), grid only: the cell's picture square, theme::kGridCellMin .. kGridCellMax (clamped); laid out again, scrolled
    // so the current cell stays in view, the pictures made again (keep). No on_wish: the slider's owner asks for the thumbnails once, when it is let go.
    void set_cell(int px);
    int cell() const { return cell_; }
    // Grid only (owner 2026-12-29): the masonry grid in place of the square cells; the current cell stays in view.
    // on_aspect: a photo's upright width / height before its thumbnail is there (0: not known); a thumbnail's own shape replaces it, and the
    // cells already seen keep their place on the screen.
    void set_masonry(bool on);
    bool masonry() const { return masonry_; }
    std::optional<size_t> hovered() const { return hover_; }   // self-tests: the masonry grid's cell under the pointer (its marks are drawn)
    std::function<float(const PhotoRef&)> on_aspect;
    std::optional<size_t> current() const { return current_; }
    bool holds(const std::string& key) const;   // one of its photos' keys
    // A kept cell's picture taken from the cache and queued for the fill (a visible cell's first), never scaled here
    // (plan 9 task 10: a burst of them in one event froze the UI)
    void thumb_ready(const std::string& key);
    size_t fills() const { return fills_; }   // self-tests: fill() runs so far
    // The visible cells, then a screen of cells after them, then a screen before them (the nearest first)
    std::vector<PhotoRef> wanted() const;
    std::vector<std::string> visible_keys() const;   // self-tests
    enum class Cell { Waiting, Picture, NoPreview };
    Cell cell(size_t i) const;   // as drawn (Waiting outside the kept cells)
    Box cell_rect(size_t i) const;   // in this widget, scrolled (logical px)
    Box picture_box(size_t i) const;   // self-tests: cell i's picture (its placeholder before it), in this widget (logical px)
    // P14-R8: the strip holds the selection and draws it (a paler frame, kCellSelected) but never changes it: the owner does
    // in on_activate, with the press's modifiers (Ctrl, Shift), and calls update(). set_photos clears it.
    Selection& selection() { return selection_; }
    const Selection& selection() const { return selection_; }
    // P14-R9: a cell whose key marks->get() says true gets the edited badge (null: none). The pointer is held; mark_ready(key)
    // repaints that cell after its mark was read or set (on the UI thread: EditedMarks calls back on its worker).
    // P14b-R13: the cell is its picture's square and then theme::kCellFooter more: the stars, the color label's dot and the flag
    // of marks->meta(key) (nothing while it is not known); a rejected photo's picture is dimmed.
    void set_marks(const EditedMarks* marks);
    void mark_ready(const std::string& key);
    // plan 28 R3: a cell whose photo's master path (normal_path(...).native()) is in the set gets the "!" badge, top right (the edited badge is bottom
    // right). The set is copied; repainted.
    void set_missing(std::unordered_set<std::wstring> paths);
    bool is_missing(size_t i) const { return i < missing_cell_.size() && missing_cell_[i]; }   // the self-tests read it: cell i has the badge
    // Plan 14b task 7 (P14b-R11): a filtered list with nothing that matches. A non-empty `text` (kSubFont, dim) and under it a
    // button with `button` are drawn in place of the cells; a left press on the button is on_notice. Empty text: the cells.
    void set_notice(const QString& text, const QString& button);
    void set_ground(const theme::Colours& c);   // the grid's: the colours that read on the viewer's background (theme::ground_colours); none: the theme's
    std::function<void()> on_notice;
    const QString& notice() const { return notice_text_; }   // the self-tests read them
    const QString& notice_button() const { return notice_button_; }
    std::function<void(size_t, Qt::KeyboardModifiers)> on_activate;   // a press
    std::function<void(size_t)> on_open;                              // a double click
    std::function<void(size_t, QPoint global)> on_context;   // a right press on a cell
    std::function<void(QPoint global)> on_ground;            // a right press on empty space (the grid: the background colour menu)
    // plan 15b task 4 (P15b-R3), grid only: a left drag from the pressed cell past QApplication::startDragDistance. A plain press on a cell of a
    // selection of two or more waits for its release (on_activate then), so the drag takes the whole selection (Lightroom).
    std::function<void(size_t pressed)> on_drag;
    // Grid only (owner H3): a left press on empty space. A drag past startDragDistance draws a selection rectangle and calls on_band
    // with the cells it touches (ascending; with Ctrl or Shift: those and the selection taken at the press), again whenever they change;
    // a press and release without it, with no Ctrl or Shift, calls on_band({}, NoModifier) (a click on empty space: select none).
    // The owner applies it; the strip never changes the selection (P14-R8).
    std::function<void(std::vector<int> cells, Qt::KeyboardModifiers)> on_band;
    bool banding() const { return band_ && band_->active; }   // self-tests
    // plan 15b task 4: the picture a drag shows - cell i's thumbnail (a blank plot when it has none yet) with the count in a badge when it is above 1
    QPixmap drag_pixmap(size_t i, size_t count) const;
    std::function<void()> on_wish;   // the scroll, the size or the photos changed: MainWindow asks the cache for wanted()
    const GridLayout& layout() const { return layout_; }
    int scroll() const;
    QScrollBar* scroll_bar() const { return bar_; }

protected:
    bool event(QEvent* e) override;   // a pixel-ratio change: the pictures scaled again, on_wish
    void showEvent(QShowEvent*) override;   // the kept cells' pictures made
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent*) override;   // laid out again, the current cell kept in view
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;   // to the scroll bar

private:
    struct Shown {
        QImage image;   // device px, its ratio set; null: no preview
        Box box;        // in the cell
        int cell = 0;   // layout_.cell it was scaled for; the masonry grid draws an older one stretched until it is made again
        std::weak_ptr<const Thumb> from;   // plan 14b: the cache picture it was scaled from; another one (a film picture put or dropped) replaces it
    };
    QRectF notice_button_rect() const;   // in this widget; the notice's button
    void paint_notice(QPainter& p) const;
    std::pair<size_t, size_t> kept() const;   // the visible cells and a screen of cells before and after
    std::vector<size_t> order() const;        // the kept cells: the visible ones, a screen after, a screen before
    void lay_out();                           // layout_ and the bar from the size
    void scrolled();                          // keep(), repaint, on_wish
    // shown_ for the kept cells only; while visible, pending_ := the cache's pictures of those not shown, in order();
    // then fill()
    void keep();
    void fill();        // pending_ scaled into shown_, kFillBudget a time (see the class)
    void post_fill();   // a fill() queued (one at a time)
    Shown shown_of(const Thumb& t, size_t i) const;   // scaled for this ratio and cell i, through lut_
    void work_out_aspects();                          // aspects_ from what was learned, else on_aspect
    bool learn(size_t i, const Thumb& t);             // the masonry grid: the thumbnail's shape is cell i's; true when that is new
    void lay_out_again();                             // after learn(): the first cell in view stays where it is on the screen

    ThumbCache* cache_;
    std::shared_ptr<const display::DisplayLut> lut_;
    bool grid_;
    std::vector<PhotoRef> photos_;
    std::vector<std::string> keys_;
    std::unordered_map<std::string, size_t> index_;
    std::optional<size_t> current_;
    Selection selection_;
    const EditedMarks* marks_ = nullptr;
    std::unordered_set<std::wstring> missing_;
    std::vector<unsigned char> missing_cell_;   // per photo: its master path is in missing_ (worked out in set_missing and set_photos, not per paint)
    void work_out_missing();
    std::optional<theme::Colours> ground_;
    const theme::Colours& ui() const { return ground_ ? *ground_ : style::ui(); }
    QString notice_text_, notice_button_;
    int cell_ = theme::kGridCell;   // the grid's cell (set_cell)
    std::optional<size_t> hover_;
    void set_hover(std::optional<size_t> i);
    void paint_masonry_cell(QPainter& p, size_t i, const Box& c) const;
    bool masonry_ = false, moving_ = false;             // moving_: a lay_out_again() is queued
    std::vector<float> aspects_;                        // per photo, the masonry grid only
    std::unordered_map<std::string, float> learned_;    // by key, from the thumbnails
    GridLayout layout_;
    QScrollBar* bar_;
    std::unordered_map<std::string, Shown> shown_;
    // keep()'s (in order()) and thumb_ready's (a visible cell's at the front), for fill()
    std::deque<std::pair<std::string, std::shared_ptr<const Thumb>>> pending_;
    double shown_dpr_ = 0;   // the pixel ratio and cell shown_ was made for
    int shown_cell_ = 0;
    bool fill_posted_ = false;   // a fill() is queued
    size_t fills_ = 0;
    struct Press {   // a left press on a grid cell: where, which cell, and the activation held back until the release (none: done at the press)
        QPointF at;
        size_t cell;
        bool held = false;
    };
    std::optional<Press> press_;
    struct Band {   // a left press on empty grid space: start in content coordinates (so a scroll keeps it), the pointer now, the selection then
        QPointF start, now;
        Qt::KeyboardModifiers mods;
        std::vector<int> base;
        std::optional<std::vector<int>> last;   // what on_band got last
        bool active = false;   // past the start distance
    };
    std::optional<Band> band_;
    QTimer* band_timer_ = nullptr;   // while banding: scrolls when the pointer is above or below the grid
    QRectF band_rect() const;   // in this widget
    void band_update();         // the touched cells, on_band when they changed, a repaint
    void band_end();
};

// The film strip's card (P9-R14): a Card whose top line (kInfoHeight, kCardInset under its top) holds head() in the
// info line's type (kInfoFont, secondaryText) from kInfoPad, elided right kInfoPad before its end, cap height centred.
class StripCard : public Card {
public:
    using Card::Card;
    void set_head(std::wstring text);   // repainted when it changed
    const std::wstring& head() const { return head_; }
    // P14b-R16: a library op is running on the worker: `text` ("Pasting 37%") and a bar of `fraction` (0..1) at the right end
    // of the head line (the head is elided to what is left); a fraction below 0 takes both away.
    void set_busy(double fraction, std::wstring text);
    bool busy() const { return busy_ >= 0; }
    const std::wstring& busy_text() const { return busy_text_; }
    double busy_fraction() const { return busy_; }

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    std::wstring head_, busy_text_;
    double busy_ = -1;
};

// P14b-R16: the same bar as a thin line across the window's bottom, for the film strip hidden. Hidden itself until set_fraction.
class BusyLine : public QWidget {
public:
    explicit BusyLine(QWidget* parent);
    void set_fraction(double fraction);   // below 0: hidden

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    double fraction_ = -1;
};

}  // namespace otaru::app
