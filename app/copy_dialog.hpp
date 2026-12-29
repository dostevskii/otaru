#pragma once
// The Copy Settings window (plan 14 task 5, P14-R2, P14-R3): the sixteen copy groups as check boxes (fifteen in preset mode: no Crop box, P15c-R9) under the three bundle
// headings, Check All / Check None, Copy (off while nothing is checked) and Cancel. Every text is from the string table.
// Plan 29 task 1: the Exposure box has its three parts' boxes under it and the White Balance box its two, indented; the group's box checks and unchecks
// them all and shows PartiallyChecked while only some are on. The "before the film" bundle is the left column, the other two the right one.
#include <QDialog>

#include <array>
#include <string>

#include "app/copy_settings.hpp"

class QCheckBox;
class QLineEdit;
class QPushButton;

namespace otaru::app {

class CopyDialog : public QDialog {
public:
    // preset_mode (plan 14c task 2, Save as Preset): a name field above the boxes (placeholder, 64 characters at most), the button says Save and is
    // off while the name is empty or only spaces, or while no box is checked; the window's title is "Save as Preset".
    CopyDialog(CopyMask initial, QWidget* parent, bool preset_mode = false);
    // the boxes' state, normalized: bit i = CopyGroup(i) (a box that is not there, none); a group with only some parts on gives those parts' bits
    CopyMask mask() const;
    std::wstring name() const;   // preset mode: the name field's text trimmed; "" in the normal mode

private:
    void follow();   // Copy is on while a box is checked
    void show_parts(CopyGroup g);   // the group's box from its parts' boxes

    std::array<QCheckBox*, kCopyGroups> boxes_{};
    std::array<QCheckBox*, kCopyParts> parts_{};
    bool syncing_ = false;   // show_parts is setting a group's box: its parts are not set from it
    QPushButton* copy_ = nullptr;
    QLineEdit* name_ = nullptr;   // preset mode only
};

}  // namespace otaru::app
