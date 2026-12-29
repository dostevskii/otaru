#pragma once
// The Library right card's Info section (plan 14c task 7, P14c-R14): under the title the open photo's rows (file name, format,
// capture time, camera, lens, exposure, size: library_info_rows) in two columns, the value column elided on the right, then the
// rating (five stars), flag (three) and color label (six) controls drawn with the functions the cells' footer and the grid header's
// filter bar draw with. A click on a control calls on_meta with the MetaChange it stands for; the window runs it as the keys
// do (set_meta: the picked photos, else the open one, one library step). The panel keeps nothing beyond what it draws.
#include <array>
#include <functional>
#include <optional>
#include <vector>

#include "app/folder_index.hpp"
#include "app/info.hpp"
#include "app/photo_meta.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

// plan 25 task 3 fix 1 (P25-R7): the Library right card's one label column. library_label_width() is the widest of Info's row labels (all seven) and
// the eight Metadata field names in the current language (kRowFont); the Info values and the Metadata boxes both start at
// kHeaderPad + library_label_width() + kLibraryValueGap, so they line up in both languages.
inline constexpr double kLibraryValueGap = 12;
double library_label_width();

class InfoPanel : public Card {
public:
    explicit InfoPanel(QWidget* parent);
    // The photo shown, its index entry (nullopt: not read yet), its info and how many photos are picked (2 or more: a line says so
    // and the controls edit all of them). Calls no on_meta.
    void set_photo(const PhotoRef& photo, std::optional<IndexEntry> entry, PhotoMeta meta, size_t selected);
    void clear();   // no photo: only the title
    const std::vector<InfoRow>& rows() const { return rows_; }
    const PhotoMeta& meta() const { return meta_; }
    std::function<void(MetaChange)> on_meta;

    struct Parts {   // logical px, this widget's
        std::array<QRectF, 5> star;
        std::array<QRectF, 3> flag;    // Picked, Unflagged, Rejected
        std::array<QRectF, 6> label;   // Red, Yellow, Green, Blue, Purple, No Label
        QRectF value_column;           // the rows' values (the same x for every row)
    };
    Parts parts() const;
    // plan 25 task 3: the height that holds the rows and the three control rows: the last label chip's bottom + kBodyTop (the window's Info part of the right column)
    double content_height() const;
    // the change a press at p makes; nullopt: not on a control
    std::optional<MetaChange> change_at(QPointF p) const;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    bool event(QEvent*) override;   // the tool tips

private:
    double rows_top() const;

    std::vector<InfoRow> rows_;
    PhotoMeta meta_;
    size_t selected_ = 0;
    bool shown_ = false;   // a photo is set
};

}  // namespace otaru::app
