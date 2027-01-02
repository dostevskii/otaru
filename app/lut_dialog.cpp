#include "app/lut_dialog.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <algorithm>
#include <cwctype>
#include <set>
#include <system_error>

#include "app/export_ui.hpp"   // full_path
#include "app/qtr.hpp"

namespace otaru::app {

namespace {

QString shown(const std::filesystem::path& p) { return QDir::toNativeSeparators(QString::fromStdWString(p.wstring())); }

constexpr Str kSpaceNames[] = {Str::SpaceSrgb,      Str::SpaceDisplayP3, Str::SpaceAdobeRgb,
                               Str::SpaceProPhoto,  Str::SpaceRec709G24, Str::SpaceDwg};   // in LutSpace order
constexpr int kOutputSpaces = 5;   // the first five: DaVinci Wide Gamut / Intermediate is an input only (P15-R12)

}  // namespace

LutDialog::LutDialog(QWidget* parent, const std::filesystem::path& start, const LutChoice& last, double exposure_ev)
    : QDialog(parent), folder_(start.parent_path()) {
    setWindowTitle(qtr(Str::LutTitle));
    file_ = new QLineEdit(shown(start), this);
    file_->setObjectName(QStringLiteral("file"));
    file_->setMinimumWidth(480);
    auto* browse_button = new QPushButton(qtr(Str::ExportBrowse), this);
    browse_button->setObjectName(QStringLiteral("browse"));
    auto* file_row = new QHBoxLayout;
    file_row->addWidget(file_, 1);
    file_row->addWidget(browse_button);
    size_ = new QComboBox(this);
    size_->setObjectName(QStringLiteral("size"));
    for (const int n : kLutSizes) size_->addItem(QString::number(n));
    const auto* at = std::find(std::begin(kLutSizes), std::end(kLutSizes), last.spec.size);
    size_->setCurrentIndex(at == std::end(kLutSizes) ? 1 : int(at - std::begin(kLutSizes)));
    input_ = new QComboBox(this);
    input_->setObjectName(QStringLiteral("input"));
    output_ = new QComboBox(this);
    output_->setObjectName(QStringLiteral("output"));
    for (const Str s : kSpaceNames) input_->addItem(qtr(s));
    for (int i = 0; i < kOutputSpaces; ++i) output_->addItem(qtr(kSpaceNames[i]));
    input_->setCurrentIndex(int(last.spec.input_space));
    output_->setCurrentIndex(int(last.spec.output_space) < kOutputSpaces ? int(last.spec.output_space) : 0);
    exposure_ = new QDoubleSpinBox(this);
    exposure_->setObjectName(QStringLiteral("exposure"));
    exposure_->setRange(-20.0, 20.0);
    exposure_->setDecimals(2);
    exposure_->setSingleStep(0.1);
    exposure_->setValue(std::clamp(exposure_ev, -20.0, 20.0));
    note_ = new QLabel(qtr(Str::LutNote), this);   // one line
    note_->setObjectName(QStringLiteral("note"));
    auto* form = new QFormLayout;
    form->addRow(qtr(Str::ExportFile), file_row);
    form->addRow(qtr(Str::LutSize), size_);
    form->addRow(qtr(Str::LutInput), input_);
    form->addRow(qtr(Str::LutOutput), output_);
    form->addRow(qtr(Str::LutExposure), exposure_);
    auto* buttons = new QDialogButtonBox(this);
    QPushButton* export_button = buttons->addButton(qtr(Str::ExportTitle), QDialogButtonBox::AcceptRole);
    export_button->setObjectName(QStringLiteral("export"));
    buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    auto* column = new QVBoxLayout(this);
    column->addLayout(form);
    column->addWidget(note_);
    column->addWidget(buttons);

    connect(browse_button, &QPushButton::clicked, this, [this] { browse(); });
    connect(file_, &QLineEdit::textChanged, this,
            [this, export_button] { export_button->setEnabled(!choice().path.empty()); });   // no file named: nothing to export
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        const std::filesystem::path path = choice().path;
        if (path.empty()) return;   // the window stays open
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    export_button->setEnabled(!choice().path.empty());
}

LutChoice LutDialog::choice() const {
    LutChoice c;
    const std::filesystem::path typed = file_->text().toStdWString();
    if (typed.has_filename()) {
        std::filesystem::path p = full_path(typed) ? typed : folder_ / typed;
        if (full_path(p.parent_path())) {
            std::wstring ext = p.extension().wstring();
            for (wchar_t& ch : ext) ch = wchar_t(std::towlower(ch));
            if (ext != L".cube") p += ".cube";
            c.path = p;
        }
    }
    c.spec.size = kLutSizes[size_->currentIndex()];
    c.spec.input_space = LutSpace(input_->currentIndex());
    c.spec.output_space = LutSpace(output_->currentIndex());
    c.spec.exposure_ev = exposure_->value();
    return c;
}

void LutDialog::browse() {
    std::error_code ec;   // the dialog then opens elsewhere
    std::filesystem::create_directories(folder_, ec);
    const QString file = QFileDialog::getSaveFileName(this, qtr(Str::LutTitle), file_->text(), qtr(Str::FilterCube), nullptr,
                                                      QFileDialog::DontConfirmOverwrite);
    if (!file.isEmpty()) file_->setText(QDir::toNativeSeparators(file));
}

bool in_photo_folder(const std::filesystem::path& p, const std::vector<std::filesystem::path>& folders) {
    std::error_code ec;
    return std::any_of(folders.begin(), folders.end(), [&](const std::filesystem::path& f) {
        return !f.empty() && std::filesystem::equivalent(p.parent_path(), f, ec);
    });
}

std::vector<std::filesystem::path> folders_of(const std::vector<std::filesystem::path>& photo_paths) {
    std::vector<std::filesystem::path> out;
    std::set<std::wstring> seen;
    for (const std::filesystem::path& p : photo_paths)
        if (seen.insert(p.parent_path().lexically_normal().wstring()).second) out.push_back(p.parent_path());
    return out;
}

bool lut_path_refused(const std::filesystem::path&, bool is_photo_dir, bool is_open_photo) {
    return is_photo_dir || is_open_photo;
}

std::optional<LutChoice> lut_loop(const std::function<std::optional<LutChoice>()>& ask,
                                  const std::function<bool(const std::filesystem::path&)>& exists,
                                  const std::function<bool(const std::filesystem::path&)>& is_photo_dir,
                                  const std::function<bool(const std::filesystem::path&)>& is_open_photo,
                                  const std::function<bool(const std::filesystem::path&)>& replace,
                                  const std::function<void(const std::filesystem::path&)>& refused) {
    for (;;) {
        std::optional<LutChoice> c = ask();
        if (!c) return std::nullopt;
        if (lut_path_refused(c->path, is_photo_dir(c->path), is_open_photo(c->path))) {
            refused(c->path);
            continue;
        }
        if (exists(c->path)) {
            if (!replace(c->path)) continue;
            c->replace = true;
        }
        return c;
    }
}

}  // namespace otaru::app
