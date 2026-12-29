#include "app/relink_dialog.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMetaObject>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "app/info.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;
namespace fs = std::filesystem;

namespace {

constexpr int kDialogWidth = 520, kGap = 8;   // ImportDialog's

std::wstring text_of(Str id) { return std::wstring(otaru::app::tr(id)); }   // not QObject::tr

// A wrapped label as high as its text needs (one line at least), like ImportDialog's summary: the window never relies on heightForWidth.
void fit_height(QLabel* l, int width) {
    const QFontMetrics fm(l->font());
    l->setFixedHeight(std::max(fm.lineSpacing(), fm.boundingRect(0, 0, width, 10000, Qt::TextWordWrap, l->text()).height()));
}

QLabel* make_note(QWidget* parent, const char* name, uint32_t ink) {
    auto* l = new QLabel(parent);
    l->setObjectName(QString::fromLatin1(name));
    l->setWordWrap(true);
    l->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    l->setFixedHeight(QFontMetrics(l->font()).lineSpacing());
    set_ink(l, ink);
    return l;
}

}  // namespace

RelinkDialog::RelinkDialog(QWidget* parent, std::vector<MissingPhoto> targets, fs::path start, HeaderReader reader,
                           std::function<std::vector<RelinkCandidate>(const std::vector<PhotoRef>&)> candidates_of)
    : QDialog(parent),
      targets_(std::move(targets)),
      start_(std::move(start)),
      reader_(std::move(reader)),
      candidates_of_(std::move(candidates_of)) {
    setObjectName(QStringLiteral("relink_dialog"));
    setWindowTitle(qtr(Str::RelinkTitle));
    setFixedWidth(kDialogWidth);
    setFont(style::font(kRowFont));

    ask_folder = [this](const fs::path& at) -> std::optional<fs::path> {
        const QString dir = QFileDialog::getExistingDirectory(this, qtr(Str::OpenFolderTitle), QString::fromStdWString(at.wstring()));
        if (dir.isEmpty()) return std::nullopt;
        return fs::path(dir.toStdWString()).make_preferred();
    };

    auto* page = new QVBoxLayout(this);
    page->setSpacing(kGap);
    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(kGap);
    grid->setVerticalSpacing(kGap);
    grid->setColumnStretch(1, 1);

    QLabel* name = make_name(this, qtr(Str::RelinkSearchIn));
    int name_w = name->sizeHint().width();   // the name column as wide as the Import window's (its widest name), so the two windows line up
    for (const Str s : {Str::ImportFrom, Str::ImportTo, Str::ImportOrganize}) name_w = std::max(name_w, QFontMetrics(font()).horizontalAdvance(qtr(s)));
    name->setFixedWidth(name_w);
    grid->addWidget(name, 0, 0);
    folder_label_ = new ElideLabel(this, true);
    folder_label_->setObjectName(QStringLiteral("relink_folder"));
    grid->addWidget(folder_label_, 0, 1);

    choose_ = make_button(this, qtr(Str::ImportChooseFolder));
    choose_->setObjectName(QStringLiteral("relink_choose_folder"));
    subfolders_ = new QCheckBox(qtr(Str::ImportSubfolders), this);
    subfolders_->setObjectName(QStringLiteral("relink_subfolders"));
    subfolders_->setFixedHeight(kRowHeight);
    subfolders_->setChecked(subfolders_on_);
    auto* pick_line = new QHBoxLayout;
    pick_line->setSpacing(kGap);
    pick_line->addWidget(choose_);
    pick_line->addSpacing(kGap);
    pick_line->addWidget(subfolders_);
    pick_line->addStretch(1);
    grid->addLayout(pick_line, 1, 1);
    page->addLayout(grid);

    summary_ = make_note(this, "relink_summary", style::ui().secondary_text);
    page->addWidget(summary_);
    help_ = make_note(this, "relink_help", style::ui().text);
    help_->setText(qtr(Str::RelinkHelp));
    page->addWidget(help_);
    problem_ = make_note(this, "relink_problem", danger_text(style::current_theme() == ThemeName::LightGray));   // readable on Light Gray too
    page->addWidget(problem_);
    cap_ = make_note(this, "relink_cap", style::ui().secondary_text);
    page->addWidget(cap_);

    auto* buttons = new QDialogButtonBox(this);
    relink_ = buttons->addButton(QString(), QDialogButtonBox::AcceptRole);
    relink_->setObjectName(QStringLiteral("relink_start"));
    relink_->setDefault(true);
    QPushButton* cancel_button = buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    cancel_button->setObjectName(QStringLiteral("relink_cancel"));
    for (QPushButton* b : {relink_, cancel_button}) b->setFixedHeight(kRowHeight);
    page->addSpacing(kGap);
    page->addWidget(buttons);

    connect(choose_, &QPushButton::clicked, this, [this] { choose_folder(); });
    connect(subfolders_, &QCheckBox::toggled, this, [this](bool on) {
        if (!filling_) set_subfolders(on);
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (problem().empty()) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, [this] { cancel(); });
    refresh();
}

RelinkDialog::~RelinkDialog() {
    if (stop_) stop_->store(true);
    for (QThread* t : threads_) {
        t->wait();
        delete t;
    }
}

void RelinkDialog::choose_folder() {
    if (!ask_folder) return;
    if (const std::optional<fs::path> dir = ask_folder(start_); dir && !dir->empty()) set_folder(*dir);   // empty: Explorer was cancelled, the pick stays
}

void RelinkDialog::set_folder(const fs::path& folder) {
    folder_ = folder;
    run();
}

void RelinkDialog::set_subfolders(bool on) {
    subfolders_on_ = on;
    filling_ = true;
    subfolders_->setChecked(on);
    filling_ = false;
    if (!folder_.empty()) run();
    else refresh();
}

// The scan on a thread; its files go to candidates_of on the window's thread (the catalog's records are the window's); the pairing (which reads the
// headers) on a second thread. A newer run or a Cancel bumps gen_ and sets the stop flag: whatever the old run still posts is dropped.
void RelinkDialog::run() {
    if (stop_) stop_->store(true);
    stop_ = std::make_shared<std::atomic<bool>>(false);
    for (auto it = threads_.begin(); it != threads_.end();) {   // the threads that have ended
        if ((*it)->isFinished()) {
            delete *it;
            it = threads_.erase(it);
        } else {
            ++it;
        }
    }
    const int gen = ++gen_;
    busy_ = true;
    stopped_ = false;
    capped_ = false;
    plan_.reset();
    const auto stop = stop_;
    const fs::path folder = folder_;
    const bool sub = subfolders_on_;
    const size_t max = max_entries;
    QThread* t = QThread::create([this, gen, stop, folder, sub, max] {
        std::vector<PhotoRef> files;
        bool capped = false;
        try {
            files = scan_photos(folder, sub, *stop, max, &capped);
        } catch (const std::exception&) {
            files.clear();   // the folder cannot be listed: nothing found in it
        }
        if (stop->load()) return;
        auto scanned = std::make_shared<std::pair<std::vector<PhotoRef>, bool>>(std::move(files), capped);
        QMetaObject::invokeMethod(
            this,
            [this, gen, stop, scanned] {
                if (gen != gen_) return;   // an older run
                const bool capped = scanned->second;
                std::vector<RelinkCandidate> candidates = candidates_of_ ? candidates_of_(scanned->first) : std::vector<RelinkCandidate>{};
                QThread* pairing = QThread::create([this, gen, stop, capped, candidates = std::move(candidates), targets = targets_, reader = reader_] {
                    auto plan = std::make_shared<RelinkPlan>();
                    try {
                        *plan = plan_relink(targets, candidates, reader, *stop);
                    } catch (const std::exception&) {
                        *plan = RelinkPlan{};   // nothing could be paired (out of memory): an empty plan
                    }
                    if (stop->load()) return;
                    QMetaObject::invokeMethod(
                        this,
                        [this, gen, plan, capped] {
                            if (gen != gen_) return;
                            capped_ = capped;
                            plan_ = std::move(*plan);
                            busy_ = false;
                            refresh();
                        },
                        Qt::QueuedConnection);
                });
                threads_.push_back(pairing);
                pairing->start();
            },
            Qt::QueuedConnection);
    });
    threads_.push_back(t);
    t->start();
    refresh();
}

void RelinkDialog::cancel() {
    if (!busy_) {
        QDialog::reject();
        return;
    }
    stop_->store(true);
    ++gen_;   // what the run still posts is dropped
    busy_ = false;
    stopped_ = true;
    capped_ = false;
    plan_.reset();
    refresh();
}

void RelinkDialog::reject() { cancel(); }

std::wstring RelinkDialog::problem() const {
    if (folder_.empty()) return text_of(Str::RelinkNeedFolder);
    if (busy_) return text_of(Str::RelinkSearching);
    if (stopped_) return text_of(Str::RelinkStopped);
    if (!plan_ || plan_->found.empty()) return text_of(Str::RelinkNoneHere);
    return {};
}

std::wstring RelinkDialog::summary() const {
    if (busy_ || !plan_) return {};
    const auto n = [](size_t v) { return QString::number(qulonglong(v)); };
    QStringList pieces;
    pieces << qtr(targets_.size() == 1 ? Str::RelinkSumFoundOne : Str::RelinkSumFound).arg(n(plan_->found.size()), n(targets_.size()));
    const std::pair<size_t, Str> more[] = {{plan_->ambiguous.size(), Str::RelinkSumAmbiguous},
                                           {plan_->differs.size(), Str::RelinkSumDiffers},
                                           {plan_->needs_locate.size(), Str::RelinkSumLocate},
                                           {plan_->blocked.size(), Str::RelinkSumBlocked},
                                           {plan_->not_found.size(), Str::RelinkSumNotFound}};
    for (const auto& [count, id] : more)
        if (count > 0) pieces << qtr(id).arg(n(count));
    return pieces.join(QString::fromStdWString(L" \u00b7 ")).toStdWString();
}

void RelinkDialog::fit() {
    layout()->invalidate();
    layout()->activate();
    adjustSize();
}

void RelinkDialog::refresh() {
    const QString folder = folder_.empty() ? QString::fromStdWString(L"\u2014") : QString::fromStdWString(folder_.wstring());
    folder_label_->setText(folder);
    folder_label_->setToolTip(folder_.empty() ? QString() : folder);
    filling_ = true;
    subfolders_->setChecked(subfolders_on_);
    filling_ = false;

    const QMargins m = layout()->contentsMargins();
    const int w = width() - m.left() - m.right();
    summary_->setText(QString::fromStdWString(summary()));
    const std::wstring why = problem();
    problem_->setText(QString::fromStdWString(why));
    // a state in progress or a hint is not an error: secondary text; danger only for a real problem
    const bool hint = folder_.empty() || busy_;
    set_ink(problem_, hint ? style::ui().secondary_text : danger_text(style::current_theme() == ThemeName::LightGray));
    summary_->setVisible(!summary_->text().isEmpty());
    problem_->setVisible(!why.empty());
    cap_->setText(capped_ && !busy_ ? qtr(Str::RelinkCapNote).arg(QLocale::c().toString(qulonglong(max_entries))) : QString());
    cap_->setVisible(!cap_->text().isEmpty());
    for (QLabel* l : {summary_, help_, problem_, cap_}) fit_height(l, w);
    const size_t found = plan_ && !busy_ ? plan_->found.size() : 0;
    relink_->setText(found > 0 ? qtr(Str::RelinkButton).arg(QString::fromStdWString(photos_phrase(found))) : qtr(Str::RelinkButton).arg(QString()).trimmed());
    relink_->setEnabled(why.empty());
    fit();
}

}  // namespace otaru::app
