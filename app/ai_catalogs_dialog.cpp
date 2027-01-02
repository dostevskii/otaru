#include "app/ai_catalogs_dialog.hpp"

#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

#include "app/app_config.hpp"
#include "app/qt_text.hpp"
#include "app/qtr.hpp"

namespace otaru::app {

AiCatalogsDialog::AiCatalogsDialog(const std::vector<std::filesystem::path>& catalogs, bool all, const std::vector<std::filesystem::path>& ticked, QWidget* parent)
    : QDialog(parent), catalogs_(catalogs) {
    setObjectName(QStringLiteral("ai_catalogs_dialog"));
    setWindowTitle(qtr(Str::AiCatalogsTitle));
    setMinimumWidth(560);
    auto* column = new QVBoxLayout(this);
    column->setSpacing(8);
    auto* warning = new QLabel(qtr(Str::AiCatalogsWarning), this);
    warning->setObjectName(QStringLiteral("ai_warning"));
    warning->setWordWrap(true);
    QFont bold = warning->font();
    bold.setBold(true);
    warning->setFont(bold);
    column->addWidget(warning);
    auto* note = new QLabel(qtr(Str::AiCatalogsNote), this);
    note->setWordWrap(true);
    column->addWidget(note);
    column->addSpacing(8);

    auto* each = new QRadioButton(qtr(Str::AiCatalogsEach), this);
    each->setObjectName(QStringLiteral("ai_each"));
    column->addWidget(each);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("ai_list"));
    list_->setTextElideMode(Qt::ElideMiddle);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->viewport()->setAutoFillBackground(false);   // the window's own colour: on the list's an empty box is not seen (Fusion fills it with the same)
    list_->setSpacing(2);
    AppConfig now;
    now.ai_catalogs = ticked;
    for (const std::filesystem::path& c : catalogs_) {
        const QString path = QDir::toNativeSeparators(qpath(c));
        auto* row = new QListWidgetItem(qpath(c.stem()) + QStringLiteral("  ·  ") + path, list_);
        row->setToolTip(path.toHtmlEscaped());   // a folder's name is never markup
        row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        row->setCheckState(ai_may_see(now, c) ? Qt::Checked : Qt::Unchecked);
    }
    column->addWidget(list_, 1);
    all_ = new QRadioButton(qtr(Str::AiCatalogsAll), this);
    all_->setObjectName(QStringLiteral("ai_all"));
    column->addWidget(all_);
    (all ? all_ : each)->setChecked(true);
    list_->setEnabled(!all);
    connect(all_, &QRadioButton::toggled, this, [this](bool on) { list_->setEnabled(!on); });

    auto* buttons = new QDialogButtonBox(this);
    buttons->addButton(qtr(Str::AiCatalogsSave), QDialogButtonBox::AcceptRole)->setObjectName(QStringLiteral("ai_save"));
    buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    column->addSpacing(4);
    column->addWidget(buttons);
}

bool AiCatalogsDialog::all() const { return all_->isChecked(); }

std::vector<std::filesystem::path> AiCatalogsDialog::ticked() const {
    std::vector<std::filesystem::path> out;
    for (size_t i = 0; i < catalogs_.size(); ++i)
        if (list_->item(int(i))->checkState() == Qt::Checked) out.push_back(catalogs_[i]);
    return out;
}

}  // namespace otaru::app
