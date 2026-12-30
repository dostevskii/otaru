#pragma once
// The grid's header card (plan 14c task 6, P14c-R13), above the cells: row one the count ("3,708 photos · 12 selected") with the sort
// (File Name | Capture Time, a direction) and the cell size at its right end; row two Lightroom's filter bar (flags, a rating with
// its operator, color labels, edited state, Lock Filter, Clear Filter). The bar edits the same PhotoFilter the Library > Filter menu
// does (MainWindow::set_filter): the model functions below say what each click makes of it. The count's words are 14b's
// (filtered_count_pieces).
#include <QWidget>

#include <array>
#include <functional>
#include <string>

#include "app/photo_filter.hpp"
#include "app/photo_sort.hpp"

class QLineEdit;
class QMouseEvent;
class QTimer;

namespace otaru::app {

class ChoiceBox;
class FieldEdit;

// ---- the model (pure) ----
PhotoFilter filter_toggle_flag(PhotoFilter, Flag);     // the flag in or out of the set (Flag::None is "Unflagged")
PhotoFilter filter_toggle_label(PhotoFilter, Label);   // the label in or out of the set (Label::None is "No Label")
PhotoFilter filter_click_star(PhotoFilter, int star);  // star 1..5: rating = star, the operator kept; the same star again: no rating condition (AtLeast 0)
PhotoFilter filter_cycle_op(PhotoFilter);              // AtLeast -> AtMost -> Equal -> AtLeast
PhotoFilter filter_toggle_edited(PhotoFilter, bool edited);   // the same one again clears; the other replaces
PhotoFilter filter_cleared(PhotoFilter);               // the conditions gone, `enabled` kept
PhotoFilter filter_without_keywords(PhotoFilter);      // plan 26 (R5): the keyword chip's click: the keyword condition gone, the rest kept
// "3,708 photos" / "12 of 3,708 photos"; then " · 12 selected" (any selection) on the count, " · Filter: ★≥3", " · Reading 1,204 / 3,708"
// (filtered_count_pieces). `shown` is the list's size, unused: the count is the filter result's.
std::wstring grid_count_text(size_t shown, size_t total, size_t selected, const FilterResult&, const PhotoFilter&);

// ---- the card ----
class GridHeader : public QWidget {
public:
    explicit GridHeader(QWidget*);
    // The state drawn; calls no on_*. `cell` is the cell size, `count` the count text (the owner's grid_count_text).
    void sync(const PhotoFilter&, const FilterBook&, SortSpec, int cell, const std::wstring& count, bool masonry = false);
    std::function<void(PhotoFilter)> on_filter;   // a click on the bar: the filter it makes
    std::function<void(bool)> on_lock;            // Lock Filter on / off
    std::function<void(SortSpec)> on_sort;
    std::function<void(int)> on_cell;             // while the slider is dragged (and at its press)
    std::function<void(int)> on_cell_done;        // let go: saved to app.json
    std::function<void(bool)> on_masonry;         // a layout button, not the one that is on: masonry or square

    // plan 26 (R1): the search box between the count and the sort box. A text is committed (on_search, as typed) 300 ms after the last edit, on Enter, on
    // Esc (then on_search_leave: the window gives the focus to the grid), when the box loses the focus and on commit_search(); the same text is never
    // sent twice. sync() does not overwrite a text that is typed and not committed yet.
    std::function<void(std::wstring)> on_search;
    std::function<void()> on_search_leave;
    void focus_search();    // the box gets the focus and its text is selected; nothing while it is left out for want of room
    bool commit_search();   // a typed, uncommitted text -> on_search now; true when there was one (the window calls it before it changes the source)
    QLineEdit* search_box() const;

    // where everything is (logical px, this widget's); an empty rect: left out for want of room (the bar drops its last groups first; the search box
    // before the sort box does)
    struct Parts {
        QRectF count, search, sort_box, sort_dir, slider;
        std::array<QRectF, 2> layout;   // square, masonry
        std::array<QRectF, 3> flag;    // Picked, Unflagged, Rejected (the Library > Filter menu's order)
        QRectF op;
        std::array<QRectF, 5> star;
        std::array<QRectF, 6> label;   // Red, Yellow, Green, Blue, Purple, No Label
        std::array<QRectF, 2> edited;  // Edited, Unedited
        QRectF keywords;               // plan 26 (R5): "Keyword: Kyoto, Temple" after the Edited chips (up to 160 px); empty without a keyword condition
        QRectF lock, clear;
    };
    Parts parts() const;
    // what sync() drew as pressed
    struct Lit {
        std::array<bool, 3> flag{};
        int stars = 0;   // 0..5: the rating condition's stars
        bool op = false;
        std::array<bool, 6> label{};
        std::array<bool, 2> edited{};
        bool keywords = false;              // the keyword chip: a keyword condition is set
        bool lock = false, clear = false;   // clear: a condition is set
    };
    const Lit& lit() const { return lit_; }
    const std::wstring& count() const { return count_; }
    ChoiceBox* sort_box() const { return sort_box_; }
    int cell() const { return cell_; }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    bool event(QEvent*) override;   // the tool tips
    bool eventFilter(QObject*, QEvent*) override;   // the search box: Esc, losing the focus

private:
    QString tip_at(QPointF) const;
    int cell_at_x(double x) const;   // the slider's value for a press at x
    void place_boxes();
    QString keywords_text() const;   // "Keyword: Kyoto, Temple"

    ChoiceBox* sort_box_;
    FieldEdit* search_;
    QTimer* search_timer_;   // FieldEdit's header is widgets.hpp (the .cpp includes it)
    std::wstring committed_;   // the text last sent or synced: the box differs from it while an edit is pending
    bool syncing_ = false;
    PhotoFilter filter_;
    SortSpec sort_;
    bool lock_ = false;
    int cell_;
    bool masonry_ = false;
    std::wstring count_;
    Lit lit_;
    bool dragging_ = false;
};

}  // namespace otaru::app
