#pragma once
// File > Export LUT... (plan 15 task 3, P15-R3, P15-R12): the window. File (a path field and Browse...), Size (17, 33, 65),
// Input space (six: sRGB, Display P3, Adobe RGB, ProPhoto RGB, Rec.709 Gamma 2.4, DaVinci Wide Gamut / Intermediate), Output
// space (the first five), Exposure (EV, -20..20, starts at the photo's exposure_ev) and one line saying what is baked.
// Export and Cancel; Esc cancels. LutChoice and default_lut_path are in export_ui.hpp (no Qt Widgets).
#include <QDialog>

#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

#include "app/export_ui.hpp"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;

namespace otaru::app {

inline constexpr int kLutSizes[] = {17, 33, 65};

class LutDialog : public QDialog {
public:
    // start: the file field's first text (default_lut_path); last: the size and spaces the person chose before (a size outside
    // kLutSizes is 33, an output of DwgIntermediate sRGB); exposure_ev: the photo's. Object names (for the tests): "file",
    // "browse", "size", "input", "output", "exposure", "note", "export".
    LutDialog(QWidget* parent, const std::filesystem::path& start, const LutChoice& last, double exposure_ev);
    // The File field as a path (a bare name or a relative one is in the start path's folder; ".cube" is appended unless the name
    // already ends in it, any case), the size, the two spaces and the exposure. replace is false. An empty path: the field
    // names no file (Export is then off).
    LutChoice choice() const;

private:
    void browse();

    std::filesystem::path folder_;   // start's folder
    QLineEdit* file_ = nullptr;
    QComboBox* size_ = nullptr;
    QComboBox* input_ = nullptr;
    QComboBox* output_ = nullptr;
    QDoubleSpinBox* exposure_ = nullptr;
    QLabel* note_ = nullptr;
};

// a photo folder or the open photo's own file (the same rule as export_loop's refused(), plus the folders photos are in)
bool lut_path_refused(const std::filesystem::path& p, bool is_photo_dir, bool is_open_photo);

// The replace loop of ask_lut, pure: ask() is the window (nullopt: cancelled). A path lut_path_refused names (the two
// predicates) is refused (refused(path)) and the window shows again; one that exists asks replace(path): yes -> the choice
// with replace = true, no -> the window again with what was typed. Else the choice as it is.
std::optional<LutChoice> lut_loop(const std::function<std::optional<LutChoice>()>& ask,
                                  const std::function<bool(const std::filesystem::path&)>& exists,
                                  const std::function<bool(const std::filesystem::path&)>& is_photo_dir,
                                  const std::function<bool(const std::filesystem::path&)>& is_open_photo,
                                  const std::function<bool(const std::filesystem::path&)>& replace,
                                  const std::function<void(const std::filesystem::path&)>& refused);

// p's folder is the same folder as one of folders (std::filesystem::equivalent; an error: no).
bool in_photo_folder(const std::filesystem::path& p, const std::vector<std::filesystem::path>& folders);
// The folders of the photos' paths, each once (the catalog's whole list, not only its recent folders).
std::vector<std::filesystem::path> folders_of(const std::vector<std::filesystem::path>& photo_paths);

// The window over parent (defined in export_dialog.cpp, beside ask_export), looped by lut_loop (the window is the same one each time, so what was typed stays): exists =
// std::filesystem::exists, is_photo_dir: the path's folder is one of photo_folders (the open photo's folder and the catalog's;
// the same folder, not its subfolders: the default Pictures\OTARU may be inside a Pictures folder that holds photos),
// is_open_photo: equivalent to `photo` (empty: none), replace = replace_box, refused = error_box. Creates the chosen file's
// folder once the choice is accepted (never on a refusal or a cancel). nullopt when cancelled. Needs a person.
std::optional<LutChoice> ask_lut(QWidget* parent, const RenderSettings& s, const std::filesystem::path& start,
                                 const LutChoice& last, const std::filesystem::path& photo,
                                 const std::vector<std::filesystem::path>& photo_folders);

}  // namespace otaru::app
