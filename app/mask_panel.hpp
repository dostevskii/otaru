#pragma once
// The Masking mode's panel (plan 24 task 8, P24-R8, R11, R13), in the place of the global sections while the mode is on:
// a "Masks" header; the list (a mask row: eye, name, ...; under the selected mask its part rows: the join sign, the kind, an Invert
// box, an x); the buttons New / Add / Subtract / Intersect, each opening Brush, Linear Gradient, Radial Gradient; a Show Overlay
// switch; room for the selected mask's adjustments (task 9); Done. Like PointColorPanel it holds the settings it shows
// (set_settings, the Panel's) and reports each user change as the whole new settings with the History id (on_change); every list
// action is one undoable step (R8). Which mask and part are selected, the tool the next stroke or gradient is prepared for and the
// overlay are views: no setting, no step. Logical px, every colour from style::ui().
#include <QWidget>

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "app/controls.hpp"   // mask_display_name
#include "app/mask_tool.hpp"  // BrushSets
#include "engine/settings.hpp"

class QAction;
class QLineEdit;
class QVBoxLayout;

namespace otaru::app {

class Chip;
class ColorWheel;
class CurveEditor;
class GradingPanel;
class HslPanel;
class ResetButton;
class SectionHeader;
class SliderRow;
class Switch;
class WideButton;

enum class MaskTool { Brush, Linear, Radial };
// What the next stroke or gradient makes (tasks 10, 11): create: a new mask; else a part of the selected mask, joined by `join`.
struct MaskPrep {
    MaskTool tool = MaskTool::Brush;
    bool create = true;
    Join join = Join::add;
    friend bool operator==(const MaskPrep&, const MaskPrep&) = default;
};

// A free id for a new mask / a new part (the largest in use + 1; parts are unique over the whole list, R2).
int next_mask_id(const std::vector<Mask>& masks);
int next_part_id(const std::vector<Mask>& masks);

// The list. Rows come from the settings and the selection: each mask, and under the selected one its parts.
class MaskList : public QWidget {
public:
    struct Row {
        bool part = false;
        int mask = 0;   // the mask's id
        int id = 0;     // the part's id (part rows)
    };
    explicit MaskList(QWidget* parent);
    void set_rows(const std::vector<Mask>& masks, int selected_mask, int selected_part);
    size_t rows() const { return rows_.size(); }
    const Row& row_at(size_t i) const { return rows_.at(i); }
    QRectF row_rect(size_t i) const;
    // a mask row's eye, its name, its ... and a part row's Invert box and x (widget coordinates)
    QRectF eye_rect(size_t i) const;
    QRectF more_rect(size_t i) const;
    QRectF invert_rect(size_t i) const;
    QSize sizeHint() const override { return {0, height()}; }

    std::function<void(int mask)> on_select;           // a press on a mask row
    std::function<void(int mask, int part)> on_select_part;
    std::function<void(int mask)> on_eye;
    std::function<void(int mask, const QPoint& global)> on_more;
    std::function<void(int mask)> on_rename;           // a double press on a mask row's name
    std::function<void(int mask, int part)> on_invert;
    std::function<void(int mask, int part)> on_remove;
    std::function<void(int mask)> on_hover;            // the mouse over a mask row (-1: left the rows)
    int hovered() const { return hover_; }

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    int row_at_y(double y) const;
    void set_hover(int mask);

    std::vector<Row> rows_;
    std::vector<Mask> masks_;
    int selected_mask_ = -1, selected_part_ = -1;
    int hover_ = -1;
};

class MaskPanel : public QWidget {
public:
    explicit MaskPanel(QWidget* parent);
    const RenderSettings& settings() const { return s_; }
    void set_settings(const RenderSettings& s);   // shown at once (the selection kept, or put inside); no callback

    int selected_mask() const { return mask_; }   // the mask's id; -1 none
    int selected_part() const { return part_; }   // the part's id; -1 none
    void select_mask(int id);                     // a view change: no step; on_select
    void select_part(int mask, int part);
    const MaskPrep& prep() const { return prep_; }
    void prepare(const MaskPrep& p);              // the tool for the next stroke or gradient (the buttons' menus; K, M, Shift+M): no step
    bool can_new() const;                         // fewer than kMaxMasks masks
    bool can_add() const;                         // a mask is selected and has fewer than kMaxParts parts

    // The list's actions, each one History step (R8): the same as the rows' eye, ... menu and x. `id`s are the masks' and parts' ids.
    void toggle_show(int mask);                   // "mask_show#<id>"
    void rename_mask(int mask, const std::wstring& name);   // "mask_rename"; no step when the text is the name already
    void duplicate_mask(int mask);                // "mask_duplicate"; none at the limit; the copy follows the mask and is selected
    void delete_mask(int mask);                   // "mask_delete"
    void delete_part(int mask, int part);         // "mask_part_delete"
    void invert_part(int mask, int part);         // "mask_invert"
    void begin_rename(int mask);                  // the name's text box over its row (Rename..., a double press)
    bool renaming() const;
    void commit_edit();                           // an open name box commits

    // The overlay switch's state (the owner keeps the setting, MainWindow). No callback from set_overlay.
    void set_overlay(bool on);
    bool overlay() const { return overlay_on_; }
    int hovered() const { return list_->hovered(); }

    MaskList* list() const { return list_; }
    Chip* button(int i) const { return buttons_[size_t(i)]; }   // 0 New, 1 Add, 2 Subtract, 3 Intersect
    Switch* overlay_switch() const { return overlay_switch_; }
    QAction* done_action() const { return done_; }
    void retranslate();
    void restyle();

    // Task 9 (P24-R8): the selected mask's adjustments, the global rows, curve and wheels bound to masks[i].edit, .tone_curve and .amount: the header
    // "Mask N" with its ↺ (the adjustments back to the defaults, and Amount back to 100, one step "mask_reset#<id>"; the name, show and parts stay), Amount, Basic (as the global one, no Dehaze),
    // Tone Curve, Color Mixer (the HSL block, no Point Color), Color Grading. Every change is the whole new settings with the History id
    // "mask_edit_<key>#<id>" (dragging: a preview, one step at the let-go; nudge: merges). The block shows only while a mask is selected.
    // plan 24 task 10: under the chips, while the selected part is radial, a Feather row ("mask_feather", 0..100 %, MaskPart::feather x 100); every
    // change is the whole new settings with the History id "mask_move" (a drag: dragging frames, one step at the let-go)
    // plan 24 task 11 (P24-R12): while the prepared tool is the brush, under the chips: the A | B | Erase chips (the set the next stroke uses) and that
    // set's Size, Feather, Flow and Density rows. App settings, not photo settings: no step, no render, and a held row does not hide the overlay
    // (the owner keeps and saves them, on_brush).
    const BrushSets& brush() const { return brush_; }
    void set_brush(const BrushSets& b);   // shown at once; no callback
    std::function<void(const BrushSets&, bool dragging)> on_brush;   // a chip pressed or a row changed (dragging: the row still held)
    Chip* brush_chip(BrushUse u) const { return brush_chips_[size_t(u)]; }
    SliderRow* brush_row(size_t i) const { return brush_rows_[i]; }   // brush_controls() order: Size, Feather, Flow, Density
    QWidget* brush_block() const { return brush_host_; }
    SliderRow* slider(std::string_view control_id) const;   // "mask_amount", "mask_exposure", "mask_moire", "mask_feather" or a global edit control's id ("edit_contrast"); nullptr when none
    CurveEditor* curve() const { return curve_; }
    ColorWheel* wheel(std::string_view control_id) const;   // "edit_grade_shadows" ...
    ResetButton* reset_button() const { return reset_; }
    QString adjust_title() const;                           // the header's text, the mask's name
    bool dragging(bool for_overlay = false) const;                                // a slider, the curve or a wheel of the block is held
    void end_drag();

    // The whole new settings and the History id of the change.
    std::function<void(const RenderSettings&, const std::string& id, bool dragging, bool nudge)> on_change;
    std::function<void(int mask)> on_select;   // the selected mask changed (a view)
    std::function<void(int mask)> on_hover;    // the mouse over a mask's row (-1: off the rows)
    std::function<void(bool)> on_overlay;      // the Show Overlay switch pressed
    std::function<void(const MaskPrep&)> on_prepare;

protected:
    bool eventFilter(QObject* o, QEvent* e) override;   // the name box: Esc cancels

private:
    void refresh();
    void change(const RenderSettings& next, const std::string& id, bool dragging = false, bool nudge = false);
    void popup(int button);
    int index_of(int mask) const;   // -1: none
    void build_adjust();
    void show_adjust();
    // f changes the selected mask; reports "mask_edit_<key>#<id>". A let-go reports what the drag's last frame did (settings equal to the panel's: the
    // owner makes the step), so `always` is on for the widgets' own reports and off for a double-click reset, which reports only a change.
    void edit_mask(const std::string& key, bool dragging, bool nudge, bool always, const std::function<void(Mask&)>& f);
    void reset_adjust();
    SliderRow* make_slider(const Control& c, QWidget* parent);
    SliderRow* make_feather(QWidget* parent);
    MaskPart* selected_part_of(RenderSettings& s) const;   // the selected part in s (a copy of s_); nullptr when none
    QWidget* feather_host_ = nullptr;
    SliderRow* feather_ = nullptr;
    BrushSets brush_;
    QWidget* brush_host_ = nullptr;
    std::array<Chip*, 3> brush_chips_{};
    std::array<SliderRow*, 4> brush_rows_{};
    void show_brush();   // the block shown while the brush is prepared; the chips and the rows from brush_
    QVBoxLayout* add_section(Str title, SectionHeader*& head);   // a fold in the block: Rule, header, body; the body's rows layout

    RenderSettings s_;
    int mask_ = -1, part_ = -1;
    MaskPrep prep_;
    bool overlay_on_ = false;
    SectionHeader* head_;
    MaskList* list_;
    std::array<Chip*, 4> buttons_{};
    Switch* overlay_switch_;
    QVBoxLayout* adjust_;
    QWidget* adjust_host_ = nullptr;
    SectionHeader* adjust_head_ = nullptr;
    ResetButton* reset_ = nullptr;
    std::vector<SliderRow*> sliders_;   // every row of the block, the HSL and Luminance rows too
    std::vector<std::pair<const Control*, ColorWheel*>> wheels_;
    CurveEditor* curve_ = nullptr;
    HslPanel* hsl_ = nullptr;
    GradingPanel* grading_ = nullptr;
    std::vector<SectionHeader*> folds_;
    QAction* done_;
    WideButton* done_button_;
    QLineEdit* name_edit_ = nullptr;
    int editing_ = -1;
    bool in_commit_ = false;
};

}  // namespace otaru::app
