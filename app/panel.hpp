#pragma once
// The right adjustment panel (P7-R5, P6-R13, P8-R6), as the owner's Figma draws it (P9-R25, spec 9-13):
// panel_sections() in spec 12.2 order, each under a Figma SectionHeader that folds it (all open at first), kBodyTop
// above its rows and kBodyBottom below them, a one-device-px rule line between sections; a SliderRow per slider; a
// Switch per toggle: a section's On (Grain, Mist, Halation & other) in its header, scan_film in a kRowPitch row where
// the tracks start with its words after it; a ChoiceBox per choice, its name right-aligned in the sliders' name column
// and the box from where the tracks start to the inner right end (kBoxRight + kBoxTextPad from the right); the three
// white-balance Chips in a kChipRow row, kChipGap apart and centred on the tracks' middle, the one in effect on. It
// edits a copy of the settings and reports each user change through on_change; toggles answer QCheckBox::clicked,
// choices QComboBox::activated and the chips clicked, so set_settings never reports. Choosing a film sets scan_film to
// its "positive" and its recommended paper (film_pick, P11-R12); choosing a film or a paper also unsets the DIR gammas
// (the film's preset again, P11-R23). Plan 29 task 4: scan_film stays on through a film choice, and while it scans a negative
// (scan_pick's invert) the Paper box shows "Invert" and no paper card is chosen; a paper chosen then turns the scan off. Under the Film and Paper boxes and the scan_film switch sit two CardStrips (P11-R12),
// the film cards and the paper cards, the cards' pictures coming from MainWindow: a press on a card chooses it as the
// box does. The
// controls marked advanced (the 20 DIR values) sit in a "DIR advanced" fold after their section's other rows, a
// SectionHeader folded at first. The wheel scrolls the panel, also over a combo box; the vertical scroll bar is a thin knob laid
// over the column's right pad (12.6), so it takes no width from the rows.
#include <QScrollArea>

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/controls.hpp"
#include "app/copy_settings.hpp"

class QComboBox;
class QLabel;
class QVBoxLayout;

namespace otaru::app {

class CardStrip;
class Chip;
class ColorWheel;
class CropPanel;
class CurveEditor;
class DropperButton;
class GradingPanel;
class HslPanel;
class MaskPanel;
class PointColorPanel;
class SectionHeader;
class SliderRow;
class Switch;

class Panel : public QScrollArea {
public:
    explicit Panel(QWidget* parent);   // reads the film / print choices as M6 (read_profile_choices, bundled profiles)
    std::function<void(const RenderSettings&, const Change&)> on_change;
    std::function<void(const std::wstring&)> on_error;   // a panel edit threw (std::exception): the info line
    // The profiles left out of the choices (or why the folder could not be listed); empty when every profile loaded.
    const std::wstring& profile_error() const { return profile_error_; }
    const ProfileChoices& profiles() const { return profiles_; }   // the film and paper choices (their names)
    // P11-R12: the card rows under the Film and Paper boxes (nullptr before they are made); a press on a card is a change
    // as the box's. on_cards_view: a row scrolled, resized, shown or hidden (the cards to ask for changed).
    CardStrip* film_cards() const { return film_cards_; }
    CardStrip* paper_cards() const { return paper_cards_; }
    std::function<void()> on_cards_view;
    // plan 21 task 4 (P21-R15): the Upright row's Guided chip was pressed (also when Guided was on already): task 5's canvas tool turns on
    std::function<void()> on_guided;
    // WB rows off (readouts "—") while nullopt; their rest marks at the photo's as-shot K and tint, else at c.def.
    // relative (plan 17 P17-R7, a picture file): the two wb_*_rel rows shown and the K / tint rows hidden; the Daylight and Tungsten chips hidden.
    void set_photo(std::optional<Vec2> as_shot_xy, bool relative = false);
    // plan 20 (P20-R14): what the photo's own lens profile corrects; nullopt: no profile. The Lens Corrections section's info line says
    // so, and its rows are grey (values kept) while there is none, while Enable Profile Corrections is off (the other three) and for
    // a component the profile lacks.
    void set_lens_info(std::optional<LensInfo> info);
    std::optional<LensInfo> lens_info() const { return lens_info_; }
    QLabel* lens_note() const { return lens_note_; }
    SectionHeader* manual_fold() const { return manual_fold_; }   // plan 20b: the Manual rows' fold (a test opens it)
    std::optional<Vec2> photo() const { return as_shot_; }
    bool relative() const { return relative_; }
    void set_settings(const RenderSettings& s);   // every control shows s at once; on_change is not called
    const RenderSettings& settings() const { return s_; }
    bool shows(const RenderSettings& s) const;   // every widget shows s (sliders, checks, combos, the WB chip that is on)
    bool dragging(bool for_overlay = false) const;   // a slider is held, or a curve point, split or region slider; for_overlay: the radial Feather slider does not count (plan 24 task 10 F3)
    void end_drag();   // a held slider's press ends as its let-go would (SliderRow::end_drag)
    void commit_edit();   // an open value box commits what was typed (SliderRow::commit_edit)
    // P12-R8, plan 14c P14c-R8: a section's ↺ (a copy group id, copy_group_id: all twelve): its group's keys back to their defaults, one change
    // named "<group id>_reset" ("basic_reset"), none when they were there already. The header's button calls it; a curve section's
    // is its own button left of the editor's channel ↺ (the whole curve set).
    void reset_section(std::string_view section);
    // The section's ↺ widget (a ResetButton in its header, on while the group's keys differ from app_default_settings()'s); nullptr for an unknown id.
    QWidget* reset_widget(std::string_view group_id) const;
    // Task 4 (P-N8): the Reset button: everything back to app_default_settings() (film None, the as-shot light) but the photo's grain
    // seed and the auto-exposure switch, one change named "reset", none when it was all there already (plan 25c: and the photo automatic).
    void reset_photo();
    // Plan 25c (P25c-R6): the open photo's own auto state (the History's current entry; true without a photo). Set by hand, the Exposure ↺ is on,
    // also at 0 EV, and that ↺, the exposure row's reset and Reset each send their change (the window makes the photo automatic again).
    void set_photo_auto(bool on);
    SliderRow* slider(std::string_view id) const;   // nullptr when id is not a slider
    CurveEditor* curve_editor(std::string_view id) const;   // "scene_curve", "tone_curve" (P11-R6); else nullptr
    // P12-R10: a Color Grading wheel ("edit_grade_<wheel>"), else nullptr; the section's wheel block (nullptr before it is made)
    ColorWheel* color_wheel(std::string_view id) const;
    GradingPanel* grading() const { return grading_; }
    CropPanel* crop() const { return crop_; }   // plan 15c: the Crop & Rotate block (its Angle row is slider("crop_angle"))
    // P12-R7: the Color Mixer's Point Color block. pick(): the eyedropper read `rgb` (the output pixel on screen): a point is
    // added (one change, "edit_point_add", and the new point is selected) when the colour is a colour (each channel is put
    // inside 0..1 first) and there is room; a grey says "Pick a colored area" in the block and changes nothing. on_pick_mode:
    // the block's chip was pressed (true: wait for a click on the canvas, false: cancelled).
    PointColorPanel* point_color() const { return point_; }
    PointPick pick(Vec3 rgb);
    std::function<void(bool)> on_pick_mode;
    // plan 24 task 8 (P24-R11): Masking mode. on: every section (headers, bodies, rules) is hidden and the masks panel shows in their place, at the
    // top; off: the sections are as they were (a folded one still folded). The masks panel's list actions are changes like any control's.
    MaskPanel* masks() const { return mask_; }
    void set_masking(bool on);
    bool masking() const { return masking_; }
    // plan 16 task 6 (P16-R11): the White Balance row's eyedropper button, left of its chips. on_wb_pick_mode: it was pressed (true: wait for a click
    // on the canvas, false: cancel); set_wb_picking: its look (on), no callback. It is off with the row (no as-shot light).
    std::function<void(bool)> on_wb_pick_mode;
    void set_wb_picking(bool on);
    DropperButton* wb_dropper() const { return dropper_; }
    // SliderRow, Switch, ChoiceBox, the WB chips' row (its Chips in WbPreset order), a curve section's CurveEditor or a ColorWheel;
    // nullptr if unknown.
    QWidget* control_widget(std::string_view id) const;
    void retranslate();   // the texts, then restyle() (the fonts follow the language) and the chips' places
    // P8-R26, P8-R36, P9-R25: the Choice rows' name QLabel takes style::design_font(kPanelFont, Light), the Switches'
    // words design_font(kSmallFont, Light), and WindowText = style::ui().name (Active and Inactive; Disabled stays the
    // theme's, style::palette()); again at every theme change (MainWindow::set_theme calls it) and language change.
    void restyle();

protected:
    // a combo box's wheel scrolls the panel (M6, P7-R5); the chips' row resized: place_chips
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    struct Row {
        const Control* control;
        QWidget* widget;
        QLabel* label = nullptr;   // a choice's label
        std::vector<Chip*> chips{};   // a Buttons row's chips (P13-R10: the white-balance three, or as many as the longest time list)
    };
    QWidget* make_row(const Control& c, QWidget* parent);
    void make_card_rows(QVBoxLayout* rows, QWidget* parent);   // under scan_film (P11-R12)
    void pick_stock(bool film, const ProfileChoice& p);   // a box's or a card's choice, one change
    Switch* make_switch(const Control& c, bool label, QWidget* parent);   // a toggle's, answering clicked
    void place_chips();   // every chip row's shown chips at their size, kChipGap apart, centred on wb_tint's track
    void press_chip(const Control& c, int chip);   // a chip row's press: the white-balance preset, or a development time (one change)
    Vec2 xy() const;
    int choice_index(const Control& c, const RenderSettings& s) const;   // -1: a profile not in the list
    bool wb_active(const RenderSettings& s, int preset) const;           // pressing it would change nothing
    void update_lens();   // the Lens Corrections rows' enabled state and the info line's text
    void update_resets();   // the section ↺s' enabled state from s_
    void show_settings();   // every widget from s_; "As shot" under Temperature while !s_.wb_custom
    template <class F>
    void guarded(F f);   // Qt never sees an exception: its text goes to on_error
    template <class F>
    void edit(const Control& c, F f, bool reset = false);   // f changes s_; the widgets show it; on_change({c.id}) when s_ changed (reset: Change::reset)

    DropperButton* dropper_ = nullptr;   // the white balance row's, a child of its line
    RenderSettings s_;
    bool photo_auto_ = true;   // set_photo_auto
    std::optional<Vec2> as_shot_;
    std::optional<LensInfo> lens_info_;   // plan 20: the photo's profile, none before one is open
    QLabel* lens_note_ = nullptr;         // plan 20: the info line under the Lens Corrections header
    bool relative_ = false;   // set_photo's: a picture file's white balance rows
    ProfileChoices profiles_;
    std::wstring profile_error_;
    std::vector<Row> rows_;
    std::vector<SectionHeader*> headers_;
    std::vector<QWidget*> film_bodies_;   // P-N3: the sections that only mean something with a film, grey while film None
    HslPanel* hsl_ = nullptr;          // P12-R9: the Color Mixer's tabs and rows
    PointColorPanel* point_ = nullptr;   // P12-R7: the Color Mixer's Point Color block
    std::string point_id_;               // the History id of the point change being reported (Change::control views it)
    MaskPanel* mask_ = nullptr;          // plan 24 task 8: the Masking mode's panel
    std::string mask_id_;                // the History id of the mask change being reported (as point_id_)
    bool masking_ = false;
    int mask_scroll_ = 0;                // the scroll position the mode was entered at
    std::vector<std::pair<QWidget*, bool>> global_;   // every section widget and whether it was hidden before the mode
    CropPanel* crop_ = nullptr;         // plan 15c: the Crop & Rotate block
    GradingPanel* grading_ = nullptr;   // P12-R10: the Color Grading wheels, their Luminance rows and the view buttons
    std::array<QWidget*, kCopyGroups> resets_{};   // plan 14c: each section's header ↺ (CopyGroup order), enabled while some key of its group is off its default
    SectionHeader* nr_fold_ = nullptr;    // plan 18 (P18-R11): Grain's "Noise Reduction" fold, open at first
    SectionHeader* dir_fold_ = nullptr;   // P11-R23: Film & paper's "DIR advanced" fold, folded at first
    SectionHeader* manual_fold_ = nullptr;   // plan 20b (P20b-R12): Lens Corrections' "Manual" fold, folded at first
    CardStrip* film_cards_ = nullptr;
    CardStrip* paper_cards_ = nullptr;
    bool paper_shown_ = true;   // P-N3: the paper cards follow film None (hidden while no film)
};

}  // namespace otaru::app
