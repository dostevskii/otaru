#include "app/export_progress.hpp"

#include <QCloseEvent>
#include <QDialogButtonBox>
#include <QFontMetrics>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {
// the Import window's progress page: its width, bar and gaps
constexpr int kDialogWidth = 520, kBarHeight = 8, kGap = 8;
constexpr int kListHeight = 6 * kRowHeight;   // the failures scroll; the window stays this low whatever their number
constexpr int kNameWidth = 220;               // a failed photo's name, cut in the middle past this
}  // namespace

QString export_time_text(std::optional<double> seconds_left) {
    if (!seconds_left) return {};
    if (*seconds_left < 60) return qtr(Str::ExportUnderMinute);
    return qtr(Str::ExportMinLeft).arg(qulonglong(std::ceil(*seconds_left / 60)));
}

Str export_stop_text(BatchStop stop) {
    return stop == BatchStop::Cancelled  ? Str::ExportRunStopped
           : stop == BatchStop::DiskFull ? Str::ExportRunDiskFull
           : stop == BatchStop::GpuEnded ? Str::ExportRunGpuEnded
                                         : Str::ExportRunDone;
}

QString export_counts_text(const BatchResult& r) {
    QStringList counts{qtr(Str::ExportedCount).arg(qulonglong(r.written))};
    const std::pair<size_t, Str> rest[] = {{r.skipped, Str::ExportSkippedCount}, {r.failed.size(), Str::ExportFailedCount}, {r.not_done, Str::ExportNotDoneCount}};
    for (const auto& [n, text] : rest)
        if (n) counts << qtr(text).arg(qulonglong(n));
    return counts.join(QStringLiteral(" · "));
}

bool export_window_stays(const BatchResult& r) {
    return !r.failed.empty() || r.stop == BatchStop::DiskFull || r.stop == BatchStop::GpuEnded;
}

ExportProgress::ExportProgress(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("export_progress"));
    setWindowTitle(qtr(Str::ExportRunTitle));
    setFixedWidth(kDialogWidth);
    setFont(style::font(kRowFont));
    auto* l = new QVBoxLayout(this);
    l->setSpacing(kGap);
    title_ = make_name(this, QString());
    title_->setObjectName(QStringLiteral("run_title"));
    title_->setFont(style::font(kTitleFont, QFont::DemiBold));   // the first line leads, as the Import window's
    title_->setMinimumHeight(kRowHeight);
    title_->setMaximumHeight(QWIDGETSIZE_MAX);   // the two long headings take two lines
    title_->setWordWrap(true);
    l->addWidget(title_);
    file_ = new ElideLabel(this, false);
    file_->setObjectName(QStringLiteral("run_file"));
    set_ink(file_, style::ui().secondary_text);
    l->addWidget(file_);
    bar_ = new QProgressBar(this);
    bar_->setObjectName(QStringLiteral("run_bar"));
    bar_->setRange(0, 1000);
    bar_->setTextVisible(false);
    bar_->setFixedHeight(kBarHeight);
    l->addWidget(bar_);
    status_ = make_name(this, QString());
    status_->setObjectName(QStringLiteral("run_status"));
    set_ink(status_, style::ui().secondary_text);
    l->addWidget(status_);
    counts_ = new QLabel(this);
    counts_->setObjectName(QStringLiteral("run_counts"));
    counts_->setWordWrap(true);
    l->addWidget(counts_);
    failures_ = new QListWidget(this);
    failures_->setObjectName(QStringLiteral("run_failures"));
    failures_->setFixedHeight(kListHeight);
    failures_->setWordWrap(true);   // a long reason takes a second line
    failures_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    failures_->setSelectionMode(QAbstractItemView::NoSelection);
    l->addWidget(failures_);
    auto* buttons = new QDialogButtonBox(this);
    const auto button = [&](Str text, const char* name, QDialogButtonBox::ButtonRole role) {
        QPushButton* b = buttons->addButton(qtr(text), role);
        b->setObjectName(QString::fromLatin1(name));
        b->setFixedHeight(kRowHeight);
        b->setAutoDefault(false);   // Enter does not cancel a run
        return b;
    };
    reveal_ = button(Str::ThumbShowInExplorer, "run_reveal", QDialogButtonBox::ActionRole);
    background_ = button(Str::ExportRunInBackground, "run_background", QDialogButtonBox::ActionRole);
    cancel_ = button(Str::Cancel, "run_cancel", QDialogButtonBox::RejectRole);
    close_ = button(Str::ExportRunClose, "run_close", QDialogButtonBox::RejectRole);
    l->addSpacing(kGap);
    l->addWidget(buttons);
    connect(reveal_, &QPushButton::clicked, this, [this] {
        if (on_reveal) on_reveal();
    });
    connect(background_, &QPushButton::clicked, this, [this] {
        background_->hide();
        on_close = nullptr;
        if (on_background) on_background();
    });
    connect(cancel_, &QPushButton::clicked, this, [this] { cancel(); });
    connect(close_, &QPushButton::clicked, this, [this] { QDialog::reject(); });
    for (QWidget* w : {static_cast<QWidget*>(counts_), static_cast<QWidget*>(failures_), static_cast<QWidget*>(background_), static_cast<QWidget*>(reveal_),
                       static_cast<QWidget*>(close_)})
        w->hide();
}

void ExportProgress::offer_background() {
    background_->setEnabled(false);
    background_->show();
}

void ExportProgress::show_preparing(size_t done, size_t total) {
    background_->setEnabled(false);
    title_->setText(qtr(Str::ExportPreparing).arg(qulonglong(done)).arg(qulonglong(total)));
    bar_->setValue(total ? int(1000 * done / total) : 0);
    if (!stopping_) status_->clear();
}

void ExportProgress::show_progress(const BatchProgress& p) {
    title_->setText(QStringLiteral("%1 / %2").arg(qulonglong(p.done)).arg(qulonglong(p.total)));
    file_->setText(QString::fromStdWString(p.file.filename().wstring()));
    file_->setToolTip(QString::fromStdWString(p.file.wstring()));
    bar_->setValue(p.total ? int(1000 * p.done / p.total) : 0);
    background_->setEnabled(!stopping_);
    if (!stopping_) status_->setText(p.waiting ? qtr(Str::ExportWaiting) : export_time_text(p.seconds_left));
}

void ExportProgress::show_stopping() {
    stopping_ = true;
    status_->setText(qtr(Str::ExportStopping));
    background_->setEnabled(false);
    cancel_->setEnabled(false);
}

void ExportProgress::show_result(const BatchResult& r) {
    running_ = false;
    title_->setText(qtr(export_stop_text(r.stop)));
    counts_->setText(export_counts_text(r));
    failures_->clear();
    const QFontMetrics fm(failures_->font());
    for (const BatchFailure& f : r.failed) {
        const QString name = QString::fromStdWString(f.photo.path.filename().wstring()), why = QString::fromStdWString(f.why);
        const QString copy = f.photo.copy ? QStringLiteral(" (%1)").arg(f.photo.copy) : QString();
        auto* item = new QListWidgetItem(fm.elidedText(name, Qt::ElideMiddle, kNameWidth) + copy + QStringLiteral(" — ") + why, failures_);
        item->setToolTip(QString::fromStdWString(f.photo.path.wstring()) + copy + QStringLiteral("\n") + why);
    }
    for (QWidget* w : {static_cast<QWidget*>(file_), static_cast<QWidget*>(bar_), static_cast<QWidget*>(status_), static_cast<QWidget*>(background_),
                       static_cast<QWidget*>(cancel_)})
        w->hide();
    counts_->show();
    failures_->setVisible(!r.failed.empty());
    reveal_->setVisible(r.written > 0);
    close_->show();
    layout()->activate();
    adjustSize();
    // a window that grew near the screen's foot is moved up until its frame is in the work area
    if (const QScreen* s = screen(); s && isVisible()) {
        const QRect area = s->availableGeometry(), frame = frameGeometry();
        move(std::max(area.left(), std::min(frame.left(), area.right() + 1 - frame.width())),
             std::max(area.top(), std::min(frame.top(), area.bottom() + 1 - frame.height())));
    }
}

void ExportProgress::cancel() {
    if (stopping_) return;
    show_stopping();
    if (on_cancel) on_cancel();
}

void ExportProgress::reject() {
    if (running_) cancel();
    else QDialog::reject();
}

void ExportProgress::closeEvent(QCloseEvent* e) {
    if (!running_) return QDialog::closeEvent(e);
    e->ignore();
    if (on_close) on_close();
    else cancel();
}

}  // namespace otaru::app
