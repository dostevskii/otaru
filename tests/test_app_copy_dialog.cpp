// app_copy_dialog: the Copy Settings window (plan 14 task 5, P14-R2, P14-R3). The dialog is made and driven, never shown.
// `--design <folder>` (plan 29 task 1) also writes the design pictures.
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFontDatabase>
#include <QLabel>
#include <QKeySequence>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "app/copy_dialog.hpp"
#include "app/copy_settings.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

namespace {

constexpr CopyMask kAll = (CopyMask(1) << kCopyGroups) - 1;

QString text_of(Str s) { return QString::fromStdWString(std::wstring(tr(s))); }

// What a box shows: its text with the escaped "&&" read as one "&" (a single "&" would be a mnemonic and be dropped)
QString shown(const QCheckBox* b) { return QString(b->text()).replace(QStringLiteral("&&"), QStringLiteral("&")); }

// the boxes in CopyGroup order, found by their text
std::vector<QCheckBox*> boxes_of(CopyDialog& d) {
    std::vector<QCheckBox*> v;
    for (size_t i = 0; i < kCopyGroups; ++i) {
        QCheckBox* found = nullptr;
        for (QCheckBox* b : d.findChildren<QCheckBox*>())
            if (shown(b) == text_of(copy_group_title(CopyGroup(i)))) found = b;
        const bool no_crop_box = (CopyGroup(i) == CopyGroup::Crop || CopyGroup(i) == CopyGroup::Masks) && d.findChild<QLineEdit*>(QStringLiteral("preset_name"));   // P15c-R9, P24-R9: preset mode has neither
        CHECK(found != nullptr || no_crop_box);
        v.push_back(found);
    }
    return v;
}

// the layout that holds w itself (plan 29: a column, or a part's row)
QLayout* holder_of(QLayout* l, QWidget* w) {
    if (!l || !w) return nullptr;
    if (l->indexOf(w) >= 0) return l;
    for (int i = 0; i < l->count(); ++i)
        if (QLayout* found = holder_of(l->itemAt(i)->layout(), w)) return found;
    return nullptr;
}
QLayout* column_of(CopyDialog& d, QWidget* w) { return holder_of(d.layout(), w); }

void test_initial() {
    CopyDialog d(look_mask(), nullptr);
    CHECK(d.objectName() == QStringLiteral("copy_dialog"));
    CHECK_EQ(d.findChildren<QCheckBox*>().size(), qsizetype(kCopyGroups + kCopyParts));   // plan 29: and the five parts' boxes
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    for (size_t i = 0; i < kCopyGroups; ++i) CHECK_EQ(boxes[i]->isChecked(), bool((look_mask() >> i) & 1u));
    CHECK(!boxes[size_t(CopyGroup::Exposure)]->isChecked());
    CHECK(!boxes[size_t(CopyGroup::WhiteBalance)]->isChecked());
    CHECK_EQ(d.mask(), look_mask());
}

// plan 18 task 1 (P18-R10): (17 boxes then, 18 with plan 19's Detail, 19 with plan 20's Lens, 20 with plan 21's Transform) and the Calibration box is in the "before the film" group (it is bit 16, kept last so the old bits stay)
void test_calibration_box() {
    CopyDialog d(look_mask(), nullptr);
    CHECK_EQ(d.findChildren<QCheckBox*>().size(), qsizetype(21 + 5));   // plan 19: the Detail box; plan 20: the Lens box; plan 21: the Transform box; plan 24: the Masks box; plan 29: five parts
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    CHECK(boxes[size_t(CopyGroup::Calibration)] != nullptr && boxes[size_t(CopyGroup::Calibration)]->isChecked());
    QLayout* column = column_of(d, boxes[size_t(CopyGroup::Calibration)]);   // plan 29: the left column is the "before the film" group
    CHECK(column != nullptr);
    if (!column) return;
    const auto* head = qobject_cast<const QLabel*>(column->itemAt(0)->widget());
    CHECK(head && head->text() == text_of(Str::CopyBundleBefore));
    const int calibration = column->indexOf(boxes[size_t(CopyGroup::Calibration)]), crop = column->indexOf(boxes[size_t(CopyGroup::Crop)]);
    // after Crop; the Lens box (plan 20) and the Transform box (plan 21) close the group
    CHECK(calibration > 0 && crop == calibration - 1 && column->indexOf(boxes[size_t(CopyGroup::Transform)]) == calibration + 2);
    CHECK(column_of(d, boxes[size_t(CopyGroup::FilmPaper)]) != column);
}

// plan 20 task 1 (P20-R11): the Lens box is the last but one of the "before the film" group (bit 18, kept last so the old bits stay), not checked at first (a photo's own,
// like the crop), and checked on its own it is the one bit in the mask
void test_lens_box() {
    CopyDialog d(look_mask(), nullptr);
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    QCheckBox* lens = boxes[size_t(CopyGroup::Lens)];
    CHECK(lens != nullptr && !lens->isChecked());
    CHECK(d.mask() == look_mask() && !(d.mask() & (CopyMask(1) << size_t(CopyGroup::Lens))));
    QLayout* column = column_of(d, lens);
    CHECK(column != nullptr);
    if (!column) return;
    const int at = column->indexOf(lens);
    CHECK(at >= 0 && column->itemAt(at + 1)->widget() == boxes[size_t(CopyGroup::Transform)]);   // the Transform box (plan 21) is after it
    CHECK(at > 0 && column->itemAt(at - 1)->widget() == boxes[size_t(CopyGroup::Calibration)]);
    lens->setChecked(true);
    CHECK_EQ(d.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Lens)));
    CopyDialog preset(look_mask(), nullptr, true);   // a preset holds a lens when chosen (only the crop and the masks are left out)
    CHECK(preset.findChildren<QCheckBox*>().size() == qsizetype(kCopyGroups - 2 + kCopyParts));
    CHECK(boxes_of(preset)[size_t(CopyGroup::Lens)] != nullptr && !boxes_of(preset)[size_t(CopyGroup::Lens)]->isChecked());
}

// plan 21 task 1 (P21-R13): the Transform box is the last of the "before the film" group (bit 19), after Lens Corrections, not checked at first (a photo's own),
// and checked on its own it is the one bit in the mask; a preset holds one when chosen
void test_transform_box() {
    CopyDialog d(look_mask(), nullptr);
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    QCheckBox* transform = boxes[size_t(CopyGroup::Transform)];
    CHECK(transform != nullptr && !transform->isChecked());
    CHECK(d.mask() == look_mask() && !(d.mask() & (CopyMask(1) << size_t(CopyGroup::Transform))));
    QLayout* column = column_of(d, transform);
    CHECK(column != nullptr);
    if (!column) return;
    const int at = column->indexOf(transform);
    CHECK(at >= 0 && at + 1 < column->count() && column->itemAt(at + 1)->widget() == nullptr);   // the last of its column (the stretch follows)
    CHECK(at > 0 && column->itemAt(at - 1)->widget() == boxes[size_t(CopyGroup::Lens)]);
    transform->setChecked(true);
    CHECK_EQ(d.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Transform)));
    CopyDialog preset(look_mask(), nullptr, true);
    CHECK(preset.findChildren<QCheckBox*>().size() == qsizetype(kCopyGroups - 2 + kCopyParts));
    CHECK(boxes_of(preset)[size_t(CopyGroup::Transform)] != nullptr && !boxes_of(preset)[size_t(CopyGroup::Transform)]->isChecked());
}

// plan 19 task 1 (P19-R11): the Detail box is the last of the "after the print" group
void test_detail_box() {
    CopyDialog d(look_mask(), nullptr);
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    CHECK(boxes[size_t(CopyGroup::Detail)] != nullptr && boxes[size_t(CopyGroup::Detail)]->isChecked());
    QLayout* column = column_of(d, boxes[size_t(CopyGroup::Detail)]);
    CHECK(column != nullptr);
    if (!column) return;
    int detail = -1, last_box = -1;
    for (int i = 0; i < column->count(); ++i) {
        const QWidget* w = column->itemAt(i)->widget();
        if (!w) continue;
        if (w == boxes[size_t(CopyGroup::Detail)]) detail = i;
        if (qobject_cast<const QCheckBox*>(w)) last_box = i;
    }
    CHECK(detail >= 0 && detail + 1 == last_box);   // the last box but the Masks box (plan 24, test_masks_box), after Border
    CHECK(detail > 0 && column->itemAt(detail - 1)->widget() == boxes[size_t(CopyGroup::Border)]);
}

// plan 24 task 12 (P24-R9): the Masks box (bit 20) is the last of the "after the print" group, off at first (no saved choice: look_mask() has no Masks), on with
// "Check all", and the one bit in the mask when checked alone
void test_masks_box() {
    CopyDialog d(look_mask(), nullptr);
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    QCheckBox* masks = boxes[size_t(CopyGroup::Masks)];
    CHECK(masks != nullptr && !masks->isChecked());
    CHECK(!(d.mask() & (CopyMask(1) << size_t(CopyGroup::Masks))));
    QLayout* column = masks ? column_of(d, masks) : nullptr;
    CHECK(column != nullptr);
    if (!column || !masks) return;
    const int at = column->indexOf(masks);
    CHECK(at > 0 && column->itemAt(at - 1)->widget() == boxes[size_t(CopyGroup::Detail)]);   // after Detail ...
    CHECK(at > 0 && at + 1 < column->count() && !qobject_cast<QCheckBox*>(column->itemAt(at + 1)->widget()));   // ... and the last box
    for (const Lang lang : {Lang::En, Lang::Ko}) CHECK(!std::wstring(tr(copy_group_title(CopyGroup::Masks), lang)).empty());
    masks->setChecked(true);
    CHECK_EQ(d.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Masks)));
    masks->setChecked(false);
    auto* all = d.findChild<QPushButton*>(QStringLiteral("check_all"));
    CHECK(all != nullptr);
    if (all) {
        all->click();   // "Check all" checks the Masks box too
        CHECK(masks->isChecked() && (d.mask() & (CopyMask(1) << size_t(CopyGroup::Masks))));
    }
    CopyDialog saved(CopyMask(1) << size_t(CopyGroup::Masks), nullptr);   // a saved choice with Masks on opens with it on
    CHECK_EQ(saved.mask(), CopyMask(1) << size_t(CopyGroup::Masks));
    CopyDialog none(0, nullptr);
    CHECK(none.mask() == 0);
}

void test_buttons() {
    CopyDialog d(look_mask(), nullptr);
    auto* all = d.findChild<QPushButton*>(QStringLiteral("check_all"));
    auto* none = d.findChild<QPushButton*>(QStringLiteral("check_none"));
    auto* copy = d.findChild<QPushButton*>(QStringLiteral("copy"));
    CHECK(all && none && copy);
    if (!(all && none && copy)) return;
    CHECK(copy->isEnabled());
    all->click();
    CHECK_EQ(d.mask(), kAll);
    CHECK(copy->isEnabled());
    none->click();
    CHECK_EQ(d.mask(), CopyMask(0));
    CHECK(!copy->isEnabled());
    boxes_of(d)[size_t(CopyGroup::Grain)]->setChecked(true);
    CHECK_EQ(d.mask(), CopyMask(1) << size_t(CopyGroup::Grain));
    CHECK(copy->isEnabled());
}

// every text on the dialog is in the string table of the language, and the headings and boxes are the language's words
void test_language(Lang lang) {
    set_language(lang);
    std::set<QString> table;
    for (int i = 0; i < int(Str::Count); ++i) table.insert(QString::fromStdWString(std::wstring(tr(Str(i), lang))));
    CopyDialog d(look_mask(), nullptr);
    CHECK(d.windowTitle() == QString::fromStdWString(std::wstring(tr(Str::CopyTitle, lang))));
    std::set<QString> labels;
    for (const QLabel* l : d.findChildren<QLabel*>()) {
        CHECK(table.contains(l->text()));
        labels.insert(l->text());
    }
    for (const Str s : {Str::CopyBundleBefore, Str::CopyBundleFilm, Str::CopyBundleAfter})
        CHECK(labels.contains(QString::fromStdWString(std::wstring(tr(s, lang)))));
    CHECK_EQ(labels.size(), size_t(3));
    for (const QCheckBox* b : d.findChildren<QCheckBox*>()) CHECK(table.contains(shown(b)));
    for (const QPushButton* b : d.findChildren<QPushButton*>()) CHECK(table.contains(b->text()));
    const std::vector<QCheckBox*> boxes = boxes_of(d);
    for (size_t i = 0; i < kCopyGroups; ++i)
        CHECK(shown(boxes[i]) == QString::fromStdWString(std::wstring(tr(copy_group_title(CopyGroup(i)), lang))));
    set_language(Lang::En);
}

// final fix D1: a title with "&" ("Film & paper") is shown as written, not eaten as a mnemonic ("Film _paper")
void test_ampersand(Lang lang) {
    set_language(lang);
    CopyDialog d(look_mask(), nullptr);
    for (const QCheckBox* b : d.findChildren<QCheckBox*>()) CHECK(QKeySequence::mnemonic(b->text()).isEmpty());
    bool with_ampersand = false;
    for (size_t i = 0; i < kCopyGroups; ++i)
        with_ampersand = with_ampersand || QString::fromStdWString(std::wstring(tr(copy_group_title(CopyGroup(i)), lang))).contains(u'&');
    CHECK(with_ampersand == (lang == Lang::En));   // the guard is meaningful: an English title has an "&"
    set_language(Lang::En);
}

// final fix D2: a gap (a spacer) between the last box and the button row
void test_gap() {
    CopyDialog d(look_mask(), nullptr);
    QLayout* column = d.layout();
    CHECK(column != nullptr);
    if (!column || column->count() < 2) return;
    QLayoutItem* gap =column->itemAt(column->count() - 2);
    CHECK(gap->spacerItem() != nullptr && gap->sizeHint().height() >= 8);
    CHECK(column->itemAt(column->count() - 1)->widget() != nullptr);   // the buttons
}

QPushButton* button_named(CopyDialog& d, Str s) {
    for (QPushButton* b : d.findChildren<QPushButton*>())
        if (b->text() == text_of(s)) return b;
    return nullptr;
}

void test_result() {
    CopyDialog ok(look_mask(), nullptr);
    boxes_of(ok)[size_t(CopyGroup::Exposure)]->setChecked(true);
    QPushButton* copy = button_named(ok, Str::CopyButton);
    CHECK(copy != nullptr);
    if (copy) copy->click();
    CHECK_EQ(ok.result(), int(QDialog::Accepted));
    CHECK_EQ(ok.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Exposure)));
    CopyDialog no(look_mask(), nullptr);
    QPushButton* cancel = button_named(no, Str::Cancel);
    CHECK(cancel != nullptr);
    if (cancel) cancel->click();
    CHECK_EQ(no.result(), int(QDialog::Rejected));
}

// plan 14c task 2: preset mode: a name field above the boxes, the button says Save, Save is off while the name is empty (or spaces) or no box is checked
void test_preset_mode(Lang lang) {
    set_language(lang);
    CopyDialog d(look_mask(), nullptr, true);
    CHECK(d.windowTitle() == QString::fromStdWString(std::wstring(tr(Str::PresetSaveTitle, lang))));
    auto* name = d.findChild<QLineEdit*>(QStringLiteral("preset_name"));
    CHECK(name != nullptr);
    if (!name) return;
    CHECK_EQ(d.findChildren<QCheckBox*>().size(), qsizetype(kCopyGroups - 2 + kCopyParts));   // plan 15c task 2 (P15c-R9): no Crop box; plan 24 (P24-R9): no Masks box
    CHECK(boxes_of(d)[size_t(CopyGroup::Masks)] == nullptr);
    d.findChild<QPushButton*>(QStringLiteral("check_all"))->click();
    CHECK_EQ(d.mask(), kAll & ~(CopyMask(1) << size_t(CopyGroup::Crop)) & ~(CopyMask(1) << size_t(CopyGroup::Masks)));
    CHECK(name->placeholderText() == QString::fromStdWString(std::wstring(tr(Str::PresetNameHint, lang))));
    CHECK(name->maxLength() == 64);
    auto* save = d.findChild<QPushButton*>(QStringLiteral("copy"));
    CHECK(save != nullptr && button_named(d, Str::CopyButton) == nullptr);
    if (!save) return;
    CHECK(save->text() == QString::fromStdWString(std::wstring(tr(Str::PresetSaveButton, lang))));
    CHECK(!save->isEnabled() && d.name().empty());   // an empty name
    name->setText(QStringLiteral("   "));
    CHECK(!save->isEnabled());                          // spaces only
    name->setText(QStringLiteral("  Warm look "));
    CHECK(save->isEnabled() && d.name() == L"Warm look");   // trimmed
    d.findChild<QPushButton*>(QStringLiteral("check_none"))->click();
    CHECK(!save->isEnabled());                          // no box checked
    boxes_of(d)[size_t(CopyGroup::Grain)]->setChecked(true);
    CHECK(save->isEnabled());
    name->setText(QString());
    CHECK(!save->isEnabled());
    name->setText(QStringLiteral("X"));
    save->click();
    CHECK_EQ(d.result(), int(QDialog::Accepted));
    CHECK_EQ(d.mask(), CopyMask(1) << size_t(CopyGroup::Grain));
    // every text on it is in the table
    std::set<QString> table;
    for (int i = 0; i < int(Str::Count); ++i) table.insert(QString::fromStdWString(std::wstring(tr(Str(i), lang))));
    for (const QPushButton* b : d.findChildren<QPushButton*>()) CHECK(table.contains(b->text()));
    for (const QLabel* l : d.findChildren<QLabel*>()) CHECK(table.contains(l->text()));
    // the normal mode has no name field and says Copy
    CopyDialog normal(look_mask(), nullptr);
    CHECK(normal.findChild<QLineEdit*>() == nullptr && normal.name().empty());
    CHECK(button_named(normal, Str::CopyButton) != nullptr);
    set_language(Lang::En);
}

// plan 15 task 6 (P15-R6): fifteen boxes in the three bundles (5 + 5 + 5) fit the window's least height, 718 logical px, with no scrolling,
// in both languages and in preset mode (the name field above); the look default is look_mask(), which holds the Border
void test_fifteen_rows() {
    for (const Lang lang : {Lang::En, Lang::Ko}) {
        set_language(lang);
        for (const bool preset : {false, true}) {
            CopyDialog d(look_mask(), nullptr, preset);
            d.layout()->activate();
            CHECK_EQ(d.findChildren<QCheckBox*>().size(), qsizetype(preset ? 19 + 5 : 21 + 5));   // plan 29: the five parts' boxes; plan 15c: the Crop box, not in preset mode (P15c-R9); plan 18: Calibration; plan 19: Detail; plan 20: Lens; plan 21: Transform; plan 24: Masks, not in preset mode (P24-R9)
            std::cout << "rows " << (lang == Lang::En ? "en" : "ko") << (preset ? " preset" : "") << ": size hint " << d.sizeHint().width() << "x"
                      << d.sizeHint().height() << ", least height " << d.minimumSizeHint().height() << "\n";
            CHECK(d.sizeHint().height() <= 718);
            CHECK(d.minimumSizeHint().height() <= 718);
            const std::vector<QCheckBox*> boxes = boxes_of(d);
            CHECK(boxes[size_t(CopyGroup::Border)]->isChecked());
            CHECK(!boxes[size_t(CopyGroup::DateStamp)]->isChecked() && !boxes[size_t(CopyGroup::LightLeak)]->isChecked());
            CHECK_EQ(d.mask(), look_mask());
        }
    }
    set_language(Lang::En);
}

// the parts' boxes in CopyPart order, found by their text
std::vector<QCheckBox*> parts_of(CopyDialog& d) {
    std::vector<QCheckBox*> v;
    for (size_t j = 0; j < kCopyParts; ++j) {
        QCheckBox* found = nullptr;
        for (QCheckBox* b : d.findChildren<QCheckBox*>())
            if (shown(b) == text_of(copy_part_title(CopyPart(j)))) found = b;
        CHECK(found != nullptr);
        v.push_back(found);
    }
    return v;
}

// dialog_parts (plan 29 task 1): three boxes under Exposure, two under White Balance, indented; the group's box is checked with all its parts,
// PartiallyChecked with some, unchecked with none; it checks and unchecks them all; a saved choice of parts opens as it was
void test_dialog_parts() {
    std::cout << "dialog_parts\n";
    for (const bool preset : {false, true}) {
        CopyDialog d(look_mask(), nullptr, preset);
        const std::vector<QCheckBox*> boxes = boxes_of(d), parts = parts_of(d);
        if (std::ranges::count(parts, nullptr) > 0) return;
        QCheckBox* ex = boxes[size_t(CopyGroup::Exposure)];
        QCheckBox* wb = boxes[size_t(CopyGroup::WhiteBalance)];
        auto* button = d.findChild<QPushButton*>(QStringLiteral("copy"));
        CHECK(ex->checkState() == Qt::Unchecked && wb->checkState() == Qt::Unchecked);
        for (QCheckBox* p : parts) CHECK(!p->isChecked());
        // the layout: each part's row right after its group's box (Exposure's three, then White Balance's box and its two), its box right of the group's
        QLayout* column = column_of(d, ex);   // the left column ("before the film")
        CHECK(column != nullptr && column == column_of(d, wb));
        if (!column) return;
        const int at_ex = column->indexOf(ex), at_wb = column->indexOf(wb);
        CHECK(at_ex >= 0 && at_wb == at_ex + 4);
        for (int k = 1; k <= 6; ++k) {
            if (k == 4) continue;
            QLayout* row = column->itemAt(at_ex + k)->layout();
            CHECK(row != nullptr && row->indexOf(parts[size_t(k < 4 ? k - 1 : k - 2)]) >= 0);
        }
        d.adjustSize();
        d.layout()->activate();
        CHECK(parts[0]->geometry().x() > ex->geometry().x() && parts[3]->geometry().x() == parts[0]->geometry().x());
        // a part checks the group's box partly; all three check it
        parts[size_t(CopyPart::FilmExposure)]->setChecked(true);
        CHECK(ex->checkState() == Qt::PartiallyChecked && wb->checkState() == Qt::Unchecked);
        CHECK_EQ(d.mask(), look_mask() | part_bit(CopyPart::FilmExposure));
        CHECK(button && (button->isEnabled() || preset));   // preset mode: off while the name is empty
        parts[size_t(CopyPart::ExposureAuto)]->setChecked(true);
        parts[size_t(CopyPart::ExposureValue)]->setChecked(true);
        CHECK(ex->checkState() == Qt::Checked);
        CHECK_EQ(d.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Exposure)));
        // a click on the group's box: Checked -> all off; Unchecked -> all on; PartiallyChecked -> all on
        ex->click();
        CHECK(ex->checkState() == Qt::Unchecked && !parts[0]->isChecked() && !parts[1]->isChecked() && !parts[2]->isChecked());
        ex->click();
        CHECK(ex->checkState() == Qt::Checked && parts[0]->isChecked() && parts[1]->isChecked() && parts[2]->isChecked());
        parts[size_t(CopyPart::ExposureValue)]->setChecked(false);
        CHECK(ex->checkState() == Qt::PartiallyChecked);
        ex->click();
        CHECK(ex->checkState() == Qt::Checked && parts[1]->isChecked());
        // set by a program (as the self-tests do): the parts follow
        wb->setChecked(true);
        CHECK(wb->checkState() == Qt::Checked && parts[3]->isChecked() && parts[4]->isChecked());
        parts[size_t(CopyPart::WbTint)]->setChecked(false);
        CHECK(wb->checkState() == Qt::PartiallyChecked);
        CHECK_EQ(d.mask(), look_mask() | (CopyMask(1) << size_t(CopyGroup::Exposure)) | part_bit(CopyPart::WbTemperature));
        wb->setChecked(false);
        CHECK(wb->checkState() == Qt::Unchecked && !parts[3]->isChecked() && !parts[4]->isChecked());
        // Check None / Check All take the parts too; Copy follows as before
        d.findChild<QPushButton*>(QStringLiteral("check_none"))->click();
        CHECK(d.mask() == 0 && ex->checkState() == Qt::Unchecked && !parts[2]->isChecked());
        if (!preset) CHECK(!button->isEnabled());
        parts[size_t(CopyPart::WbTint)]->setChecked(true);
        CHECK(d.mask() == part_bit(CopyPart::WbTint) && wb->checkState() == Qt::PartiallyChecked);
        if (!preset) CHECK(button->isEnabled());
        d.findChild<QPushButton*>(QStringLiteral("check_all"))->click();
        CHECK(ex->checkState() == Qt::Checked && wb->checkState() == Qt::Checked && parts[4]->isChecked());
    }
    // a saved choice: some parts open PartiallyChecked, the old group id opens with all its parts
    const CopyMask saved = part_bit(CopyPart::ExposureAuto) | part_bit(CopyPart::WbTint);
    CopyDialog some(saved, nullptr);
    const std::vector<QCheckBox*> sb = boxes_of(some), sp = parts_of(some);
    CHECK(sb[size_t(CopyGroup::Exposure)]->checkState() == Qt::PartiallyChecked && sb[size_t(CopyGroup::WhiteBalance)]->checkState() == Qt::PartiallyChecked);
    CHECK(sp[0]->isChecked() && !sp[1]->isChecked() && !sp[2]->isChecked() && !sp[3]->isChecked() && sp[4]->isChecked());
    CHECK_EQ(some.mask(), saved);
    CopyDialog old(mask_of({"exposure", "white_balance"}), nullptr);
    const std::vector<QCheckBox*> op = parts_of(old);
    CHECK(boxes_of(old)[size_t(CopyGroup::Exposure)]->checkState() == Qt::Checked && std::ranges::all_of(op, [](QCheckBox* b) { return b->isChecked(); }));
    CHECK_EQ(old.mask(), mask_of({"exposure", "white_balance"}));
}

// `--design <folder>`: the window in EN and KO, Dark Gray and Light Gray, with some parts checked (build\t29\design\1_copy_<en|ko>_<dark|light>.png)
void design(const QString& folder) {
    QDir().mkpath(folder);
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            CopyDialog d(look_mask() | part_bit(CopyPart::FilmExposure) | (CopyMask(1) << size_t(CopyGroup::WhiteBalance)), nullptr);
            d.adjustSize();
            const QString name = QStringLiteral("%1/1_copy_%2_%3.png")
                                     .arg(folder, lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                          th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
            CHECK(d.grab().save(name));
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    test_dialog_parts();
    test_initial();
    test_calibration_box();
    test_detail_box();
    test_lens_box();
    test_transform_box();
    test_masks_box();
    test_buttons();
    test_language(Lang::En);
    test_language(Lang::Ko);
    test_ampersand(Lang::En);
    test_ampersand(Lang::Ko);
    test_gap();
    test_result();
    test_preset_mode(Lang::En);
    test_preset_mode(Lang::Ko);
    test_fifteen_rows();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) {
            style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
            for (const char* f : {"Regular", "Medium", "SemiBold"})
                CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
            design(QString::fromLocal8Bit(argv[i + 1]));
        }
    return check_result();
}
