#pragma once
// Ctrl+E's dialog (plan 30 task 4; P7-R13 before it), in Lightroom's order. From the top: the Preset row (Preset box, [Add…] [Update] [Remove], a note when
// the presets file is read only), then the sections in a scroll area, each with a header you click to fold and unfold (object names sec_location,
// sec_naming, sec_file, sec_sizing, sec_metadata, sec_watermark; the first four open, Metadata and Watermark folded), then "background" (plan 31 task 7:
// how to export, so no preset holds it), "open_after" and [Export] [Cancel]:
//   Export Location: "default_path" (the photo's folder's parent, Export_JPG / Export_TIFF / Export_PNG below it), "folder" with "folder_choose" (the
//     folder window; a folder chosen turns the check off), "subfolder_on" and "subfolder", "collision" (If the file exists: Ask, New name, Overwrite,
//     Skip) and "overwrite_note" (a warning colour, only for Overwrite).
//   File Naming: "rule" (Original name, Text - Sequence, Date - Original name, Custom: a hand-edited template is Custom), "template" and its token
//     buttons (File name, Film, Paper, Date, Copy, Seq), "seq_start", "seq_digits", "ext_case" and the example line "preview" ("→ a-2.jpg (a.jpg exists)").
//   File Settings: "format" (JPEG, TIFF, PNG), "bits" (8-bit, 16-bit: TIFF and PNG only), "space" (the colour space; ProPhoto RGB only at 16 bit), "quality"
//     (JPEG only). Tab order: Format, Bit depth, Color space, Quality.
//   Image Sizing: "resize_mode" (Original, Width x Height, Long Edge, Short Edge, Dimensions, Megapixels, Percentage), the value boxes "resize_edge" /
//     "resize_width" "resize_height" / "resize_mp" / "resize_percent", "resize_unit", "resize_ppi", the result line "resize_result" (Export is off for a
//     size export_size_allowed refuses) and "keep_grain". For Instagram (ResizeMode::Canvas): "canvas" (3:4, 4:5, 9:16, Custom with
//     "canvas_w" and "canvas_h"), "canvas_ground", "canvas_margin" and the finished picture, "canvas_preview".
//   Metadata: "meta_include" (All, Copyright only, None), "leave_gps", "leave_serials" (only for All and not for PNG), "png_meta_note".
//   Watermark: as plan 16b / 29 (wm_toggle, wm_on, wm_file, wm_details, wm_choose, wm_pos, wm_x, wm_y, wm_opacity, wm_opacity_value, wm_preview).
// The dialog makes no folder, ever: export_file makes it when a job is really posted. The watermark is not in a preset.
#include <QDialog>
#include <QImage>
#include <QString>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "app/export_presets.hpp"
#include "app/export_ui.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QMessageBox;
class QPushButton;
class QScrollArea;
class QSlider;
class QSpinBox;
class QTimer;
class QToolButton;
class QWidget;

namespace otaru::app {

class WmPreview;
struct WatermarkPng;

struct ExportDialogInput {
    std::filesystem::path photo;
    NameTokens tokens;                        // the photo's; the dialog fills seq from the rows
    ExportSettings settings;
    ExportWatermark watermark;
    int photo_w = 0, photo_h = 0;             // the render's size (0: not known)
    // plan 35: the film border's margins as shares of the photo's sides (0: no border; < 0: a border whose margins are not known here)
    double border_x = 0, border_y = 0;
    std::string border_style = "none";        // canvas_ground's
    QImage picture;                           // the watermark preview's
    ExportPresetStore* presets = nullptr;     // null: no preset row
    size_t count = 1;                         // plan 31: > 1: "Export N Photos", the first photo's example, no same-name box inside ask_export
};

class ExportDialog : public QDialog {
public:
    ExportDialog(QWidget* parent, ExportDialogInput in);
    ~ExportDialog() override;
    ExportSettings settings() const;          // the rows as they stand (the requested colour space; the watermark is not in it)
    ExportWatermark watermark() const;
    std::optional<bool> saved_on() const;     // the `on` to remember when the PNG cannot be read (fix round 1, M2)
    std::optional<bool> default_path_kept() const;   // what app.json keeps for the check (plan 29 M2): the person's click or a preset, not the off after Choose...
    const std::filesystem::path& chosen_folder() const { return later_folder_; }   // plan 31 R3: the folder asked at Export (choose_later), else empty
    std::filesystem::path target() const;     // export_path(settings(), photo, tokens + seq_text(start, 0, digits)); empty: names no file (not a full path)
    std::wstring example() const;             // the example line as shown ("→ a.jpg", "→ a-2.jpg (a.jpg exists)"); empty when target() is
    void set_settings(const ExportSettings& s) { load_settings(s); }   // every row from s (tests; the watermark untouched)
    void apply_preset(const std::string& id); // the preset's settings into the rows (the watermark untouched); the Preset box shows it
    void set_section_open(int section, bool open);   // 0 Location .. 5 Watermark (tests, design pictures)
    bool set_watermark_image(const std::filesystem::path& png);   // what wm_choose does with the file picked
    std::function<std::optional<std::filesystem::path>(const std::filesystem::path& start)> ask_folder;   // app: QFileDialog::getExistingDirectory
    std::function<std::optional<std::wstring>()> ask_preset_name;      // app: an input box (title "New Export Preset")
    std::function<bool(const std::wstring& name)> confirm_remove;      // app: a question box, default No
    std::function<void()> tell_is_photo;   // ask_export's refusal of Overwrite over a photo; app: an error box
    void accept() override;   // Export: only when target() names a file and the size is allowed

protected:
    bool eventFilter(QObject* o, QEvent* e) override;   // the wheel scrolls the sections; it never changes a row
    void showEvent(QShowEvent* e) override;

private:
    struct Section;
    void build(const ExportDialogInput& in);
    void build_preset_row(QWidget* into);
    void build_location(QWidget* body);
    void build_naming(QWidget* body);
    void build_file(QWidget* body);
    void build_sizing(QWidget* body);
    void build_metadata(QWidget* body);
    void build_watermark(QWidget* into);
    void load_settings(const ExportSettings& s);   // every row from s
    void refresh();               // the enabled states, texts and lines from the rows
    void show_example();          // the example line: reads the disk
    void note_size();             // a side that is no longer as fit_height left it: the person dragged it
    void fit_height();            // the content's size (at most 90 % of the work area in height), or the person's where larger
    void refresh_presets(const std::string& select);
    void follow_resize();
    QImage on_canvas() const;     // Canvas: the finished picture, small: the photo (grey when there is no picture) on its ground
    void follow_watermark();
    void pick_rule(int rule);
    void set_unit(SizeUnit u);    // the boxes show the same size in u
    ExportResize resize_now() const;
    ImageFormat format() const;
    int bits() const;

    std::filesystem::path photo_;
    NameTokens tokens_;
    int photo_w_ = 0, photo_h_ = 0;
    QImage picture_;              // ExportDialogInput's
    std::string border_style_;    // and its
    double border_x_ = 0, border_y_ = 0;   // ExportDialogInput's
    // plan 35: the render with its film border (the render itself without one, or with its margins not known)
    std::pair<int, int> framed() const {
        return {photo_w_ + 2 * int(std::lround(std::max(0.0, border_x_) * photo_w_)),
                photo_h_ + 2 * int(std::lround(std::max(0.0, border_y_) * photo_h_))};
    }
    ExportPresetStore* presets_ = nullptr;
    bool loading_ = false;        // load_settings: no row's signal acts
    ExportSpace requested_ = ExportSpace::sRGB;   // the person's colour space, kept while the format shows sRGB in its place
    int bits_ = 8;                // the person's bit depth, kept while JPEG shows 8
    std::filesystem::path folder_;                // settings.folder: the typed or chosen one (empty: the photo folder's parent)
    std::filesystem::path later_folder_;          // choose_later's answer at the last Export; never in settings()
    size_t count_ = 1;                            // the photos this export is for
    SizeUnit unit_shown_ = SizeUnit::Px;          // the unit the boxes' values are in
    bool size_ok_ = true;         // export_size_allowed for the sizing rows
    bool default_path_kept_ = true;               // default_path_kept()
    QTimer* example_timer_ = nullptr;             // the example line waits while the person types

    QScrollArea* scroll_ = nullptr;
    QWidget* column_ = nullptr;
    std::vector<std::unique_ptr<Section>> sections_;
    QSize person_{0, 0};          // the sides the person dragged to; 0: never dragged
    QSize fitted_;                // as fit_height left the window; invalid before the first time
    QComboBox *preset_ = nullptr;
    QPushButton *preset_add_ = nullptr, *preset_update_ = nullptr, *preset_remove_ = nullptr;
    QLabel* preset_note_ = nullptr;
    QString preset_error_;                        // why the last Add / Update / Remove did not save
    QWidget* preset_row_ = nullptr;
    QCheckBox *default_path_ = nullptr, *subfolder_on_ = nullptr, *choose_later_ = nullptr;
    QLineEdit *folder_edit_ = nullptr, *subfolder_ = nullptr;
    QPushButton* folder_choose_ = nullptr;
    QComboBox* collision_ = nullptr;
    QLabel* overwrite_note_ = nullptr;
    QComboBox *rule_ = nullptr, *ext_case_ = nullptr;
    QLineEdit* template_ = nullptr;
    QSpinBox *seq_start_ = nullptr, *seq_digits_ = nullptr;
    QLabel* preview_ = nullptr;
    QComboBox *format_ = nullptr, *bits_box_ = nullptr, *space_ = nullptr, *quality_ = nullptr;
    QComboBox *resize_mode_ = nullptr, *resize_unit_ = nullptr;
    QDoubleSpinBox *width_ = nullptr, *height_ = nullptr, *edge_ = nullptr, *mp_ = nullptr, *percent_ = nullptr;
    QSpinBox* ppi_ = nullptr;
    QFormLayout* sizing_ = nullptr;
    QComboBox *canvas_ = nullptr, *ground_ = nullptr;   // Canvas: the size, white or black
    QSpinBox *canvas_w_ = nullptr, *canvas_h_ = nullptr;
    QDoubleSpinBox* margin_ = nullptr;
    QLabel *canvas_times_ = nullptr, *canvas_preview_ = nullptr;
    QLabel *times_ = nullptr, *result_ = nullptr;
    QCheckBox* keep_grain_ = nullptr;
    QComboBox* meta_include_ = nullptr;
    QCheckBox *leave_gps_ = nullptr, *leave_serials_ = nullptr;
    QLabel* png_meta_note_ = nullptr;
    QCheckBox *background_ = nullptr, *open_after_ = nullptr;
    QPushButton* export_button_ = nullptr;
    QToolButton* wm_toggle_ = nullptr;
    QWidget* wm_details_ = nullptr;
    ExportWatermark wm_;
    std::unique_ptr<WatermarkPng> png_;   // wm_.image as read (null: none or unreadable)
    PxSize frame_;                        // the export's size for this photo (0 x 0: not known)
    QCheckBox* wm_on_ = nullptr;
    QLabel* wm_file_ = nullptr;
    QWidget* wm_body_ = nullptr;
    QFormLayout* wm_fields_ = nullptr;
    QComboBox* wm_pos_ = nullptr;
    QSpinBox *wm_x_ = nullptr, *wm_y_ = nullptr, *wm_opacity_value_ = nullptr;
    QLabel* wm_y_label_ = nullptr;
    QSlider* wm_opacity_ = nullptr;
    WmPreview* wm_preview_ = nullptr;
};

// P8-R33 (LUT window): "File exists" — ReplaceText naming p's file name, Replace (AcceptRole) and Cancel (RejectRole: the default and Esc), every text from the
// string table. Not shown.
std::unique_ptr<QMessageBox> replace_box(const std::filesystem::path& p, QWidget* parent);
// R6's box: "File exists", "<name>: a file with this name already exists.", [Use New Name] (AcceptRole) [Replace] (DestructiveRole) [Skip] (RejectRole: the
// default and Esc). remaining > 0 (plan 31: a run's clashes still to come): the check box "apply_all". Not shown.
// In a run also [Cancel Export] (ActionRole).
std::unique_ptr<QMessageBox> collision_box(const std::filesystem::path& p, QWidget* parent, std::optional<size_t> remaining = std::nullopt);
// The box's answer as a Collision: Use New Name -> NewName, Replace -> Overwrite, anything else -> Skip.
Collision collision_answer(const QMessageBox& box);
struct CollisionAnswer {   // one box of a run (plan 31 R6)
    Collision what = Collision::Skip;
    bool all = false;      // "apply_all": the clashes still to come are answered the same
    bool stop = false;     // [Cancel Export]: no photo is exported
};

// The dialog looped. `drive` (self-tests): called on the dialog instead of exec(); it ends the dialog accepted or rejected. Export on a target that is a
// photo the library knows (is_original) with Overwrite (the setting, or the answer of the box) -> error_box(ErrorExportIsPhoto) and the dialog again; an
// existing target with Ask -> ask(path) gives `decided` (the app: collision_box); Skip, from the setting or from the box, comes back as decided = Skip (the
// caller says so on the info line). No folder is made here: export_file makes it when a job is posted. nullopt: cancelled.
// count > 1 (plan 31): Ask is not asked here (the run asks for each clash); decided is then NewName and settings.collision stays Ask.
std::optional<ExportChoice> ask_export(QWidget* parent, ExportDialogInput in,
                                       const std::function<bool(const std::filesystem::path&)>& is_original,
                                       const std::function<Collision(const std::filesystem::path&)>& ask,
                                       const std::function<void(ExportDialog&)>& drive = {});

}  // namespace otaru::app
