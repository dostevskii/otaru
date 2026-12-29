#include "app/copy_dialog.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

#include "app/presets.hpp"
#include "app/qtr.hpp"

namespace otaru::app {

CopyDialog::CopyDialog(CopyMask initial, QWidget* parent, bool preset_mode) : QDialog(parent) {
    setObjectName(QStringLiteral("copy_dialog"));
    setWindowTitle(qtr(preset_mode ? Str::PresetSaveTitle : Str::CopyTitle));
    auto* column = new QVBoxLayout(this);
    if (preset_mode) {
        name_ = new QLineEdit(this);
        name_->setObjectName(QStringLiteral("preset_name"));
        name_->setPlaceholderText(qtr(Str::PresetNameHint));
        name_->setMaxLength(int(PresetStore::kMaxName));
        connect(name_, &QLineEdit::textChanged, this, [this] { follow(); });
        column->addWidget(name_);
    }
    const std::pair<CopyBundle, Str> bundles[] = {{CopyBundle::BeforeFilm, Str::CopyBundleBefore},
                                                  {CopyBundle::FilmPrint, Str::CopyBundleFilm},
                                                  {CopyBundle::AfterPrint, Str::CopyBundleAfter}};
    // plan 29 task 1: two columns (as Lightroom's): "before the film" with the parts' rows on the left, the other two bundles on the right, so the
    // window still fits the least height (718 logical px) with the five rows more
    auto* left = new QVBoxLayout, *right = new QVBoxLayout;
    auto* sides = new QHBoxLayout;
    sides->addLayout(left);
    sides->addSpacing(24);
    sides->addLayout(right);
    column->addLayout(sides);
    for (const auto& [bundle, title] : bundles) {
        QVBoxLayout* col = bundle == CopyBundle::BeforeFilm ? left : right;
        auto* head = new QLabel(qtr(title), this);
        QFont f = head->font();
        f.setBold(true);
        head->setFont(f);
        col->addWidget(head);
        for (size_t i = 0; i < kCopyGroups; ++i) {
            if (bundle_of(CopyGroup(i)) != bundle) continue;
            if (preset_mode && (CopyGroup(i) == CopyGroup::Crop || CopyGroup(i) == CopyGroup::Masks)) continue;   // P15c-R9, P24-R9: a preset never holds the crop or the masks, so no box
            auto* box = boxes_[i] = new QCheckBox(qtr(copy_group_title(CopyGroup(i))).replace(QLatin1Char('&'), QStringLiteral("&&")), this);   // not a mnemonic (\"Film & paper\")
            box->setChecked((initial >> i) & 1u);
            connect(box, &QCheckBox::toggled, this, [this] { follow(); });
            col->addWidget(box);
            if (CopyGroup(i) == CopyGroup::Exposure || CopyGroup(i) == CopyGroup::WhiteBalance) {
                // plan 29 task 1: the group's parts, indented so their boxes line up with the group's name
                const int indent = style()->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, box) + style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing, nullptr, box);
                for (size_t j = 0; j < kCopyParts; ++j) {
                    if (group_of(CopyPart(j)) != CopyGroup(i)) continue;
                    auto* part = parts_[j] = new QCheckBox(qtr(copy_part_title(CopyPart(j))).replace(QLatin1Char('&'), QStringLiteral("&&")), this);
                    part->setChecked(((initial >> i) & 1u) || (initial & part_bit(CopyPart(j))));
                    connect(part, &QCheckBox::toggled, this, [this, g = CopyGroup(i)] { show_parts(g); });
                    auto* row = new QHBoxLayout;
                    row->addSpacing(indent);
                    row->addWidget(part, 1);
                    col->addLayout(row);
                }
                show_parts(CopyGroup(i));   // a saved choice of some parts: PartiallyChecked
                const auto set_parts = [this, g = CopyGroup(i)](bool on) {
                    if (syncing_) return;
                    for (size_t j = 0; j < kCopyParts; ++j)
                        if (group_of(CopyPart(j)) == g) parts_[j]->setChecked(on);
                };
                connect(box, &QCheckBox::toggled, this, set_parts);   // also Check All / Check None and a box set by a program
                // a click on a PartiallyChecked box leaves it checked (no toggled): every part on; a click from Unchecked that went to
                // PartiallyChecked is on too (toggled did it), show_parts then shows Checked
                connect(box, &QCheckBox::clicked, this, [box, set_parts] { set_parts(box->checkState() != Qt::Unchecked); });
            }
        }
    }
    left->addStretch();   // both columns from the top
    right->addStretch();
    auto* buttons = new QDialogButtonBox(this);
    QPushButton* all = buttons->addButton(qtr(Str::CheckAll), QDialogButtonBox::ActionRole);
    QPushButton* none = buttons->addButton(qtr(Str::CheckNone), QDialogButtonBox::ActionRole);
    copy_ = buttons->addButton(qtr(preset_mode ? Str::PresetSaveButton : Str::CopyButton), QDialogButtonBox::AcceptRole);
    buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    all->setObjectName(QStringLiteral("check_all"));
    none->setObjectName(QStringLiteral("check_none"));
    copy_->setObjectName(QStringLiteral("copy"));
    column->addSpacing(12);   // a gap between the boxes and the buttons, as the other dialogs'
    column->addWidget(buttons);
    connect(all, &QPushButton::clicked, this, [this] {
        for (QCheckBox* b : parts_) b->setChecked(true);
        for (QCheckBox* b : boxes_)
            if (b) b->setChecked(true);
    });
    connect(none, &QPushButton::clicked, this, [this] {
        for (QCheckBox* b : parts_) b->setChecked(false);
        for (QCheckBox* b : boxes_)
            if (b) b->setChecked(false);
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    follow();
}

CopyMask CopyDialog::mask() const {
    CopyMask m = 0;
    for (size_t i = 0; i < kCopyGroups; ++i)
        if (boxes_[i] && boxes_[i]->checkState() == Qt::Checked) m |= CopyMask(1) << i;
    for (size_t j = 0; j < kCopyParts; ++j)
        if (parts_[j]->isChecked()) m |= part_bit(CopyPart(j));
    return normalized(m);
}

std::wstring CopyDialog::name() const { return name_ ? name_->text().trimmed().toStdWString() : std::wstring(); }

void CopyDialog::show_parts(CopyGroup g) {
    int on = 0, all = 0;
    for (size_t j = 0; j < kCopyParts; ++j)
        if (group_of(CopyPart(j)) == g) ++all, on += parts_[j]->isChecked();
    syncing_ = true;
    boxes_[size_t(g)]->setCheckState(on == all ? Qt::Checked : on == 0 ? Qt::Unchecked : Qt::PartiallyChecked);
    syncing_ = false;
    follow();
}

void CopyDialog::follow() {
    if (copy_) copy_->setEnabled(mask() != 0 && (!name_ || !name_->text().trimmed().isEmpty()));   // null while the boxes are made
}

}  // namespace otaru::app
