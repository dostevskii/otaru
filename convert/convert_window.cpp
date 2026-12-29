#include "convert/convert_window.hpp"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <utility>

#include "app/app_config.hpp"
#include "app/catalog.hpp"   // catalog_path_from
#include "app/library.hpp"   // count_text
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "convert/lrcat.hpp"
#include "convert/resolve.hpp"
#include "convert/write_catalog.hpp"
#include "convert/xmp_read.hpp"

namespace otaru::convert {

namespace fs = std::filesystem;
namespace style = app::style;
using app::Str;
using app::qtr;
using namespace app::theme;

namespace {

constexpr int kDialogWidth = 520, kBarHeight = 8, kGap = 8;   // as the Import window
constexpr int kRootsShown = 4, kReportHeight = 250;
constexpr size_t kReportLines = 200;                          // names under one title in the window; the file has them all

QString qs(const std::wstring& s) { return QString::fromStdWString(s); }
QString qcount(size_t n) { return qs(app::count_text(n)); }
fs::path path_of(const QString& q) { return q.isEmpty() ? fs::path() : fs::path(q.toStdWString()).make_preferred(); }

// As high as the page it shows (a QStackedWidget is as high as its tallest page), as in app/import_dialog.cpp.
class PageStack : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;
    QSize sizeHint() const override { return currentWidget() ? currentWidget()->sizeHint() : QSize(); }
    QSize minimumSizeHint() const override { return currentWidget() ? currentWidget()->minimumSizeHint() : QSize(); }
    // The wrapped texts have their heights set (wrap): the stack's height for a width would be the tallest page's.
    bool hasHeightForWidth() const override { return false; }
};

QVBoxLayout* add_page(QStackedWidget* pages) {
    auto* page = new QWidget(pages);
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(kGap);
    pages->addWidget(page);
    return column;
}

QLabel* make_text(QVBoxLayout* page, const char* name) {
    auto* l = new QLabel(page->parentWidget());
    l->setObjectName(QString::fromLatin1(name));
    l->setTextFormat(Qt::PlainText);   // paths and names are never markup
    l->setWordWrap(true);
    l->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    page->addWidget(l);
    return l;
}

QLabel* make_title(QVBoxLayout* page, const char* name) {
    QLabel* l = make_text(page, name);
    l->setFont(style::font(kTitleFont, QFont::DemiBold));
    return l;
}

app::ElideLabel* make_path(QWidget* parent, const char* name, bool boxed) {
    auto* l = new app::ElideLabel(parent, boxed);
    l->setObjectName(QString::fromLatin1(name));
    l->setTextFormat(Qt::PlainText);
    return l;
}

void set_path(QLabel* l, const fs::path& p) {
    l->setText(qs(p.wstring()));
    // Escaped, and marked up so that Qt always reads it as such: it would take a name with a tag for markup, and load the picture an <img> names.
    l->setToolTip(l->text().isEmpty() ? QString() : QStringLiteral("<span style=\"white-space:pre\">%1</span>").arg(l->text().toHtmlEscaped()));
}

QPushButton* add_button(QDialogButtonBox* box, Str text, const char* name, QDialogButtonBox::ButtonRole role) {
    QPushButton* b = box->addButton(qtr(text), role);
    b->setObjectName(QString::fromLatin1(name));
    b->setFixedHeight(kRowHeight);
    b->setAutoDefault(false);
    return b;
}

void add_buttons(QVBoxLayout* page, QDialogButtonBox* box) {
    page->addSpacing(kGap);
    page->addWidget(box);
}

}  // namespace

struct ConvertWindow::Read {
    SourceCatalog source;
    Resolved resolved;
    Report read;     // what reading the source reported
    Report report;   // and what the files beside the found photos added (a catalog's)
    fs::path from;
    bool xmp = false;

    void find(const std::atomic<bool>& stop, const Progress& progress) {
        resolved = resolve(source, stop, progress);
        report = read;
        if (!xmp) apply_sidecars(source, resolved, report, stop, progress);   // a folder of XMP files read them already
    }
};

void apply_app_settings(const fs::path& app_json) {
    const app::AppConfig saved = app::load_app_config(app_json);
    app::set_language(saved.language);
    style::set_theme(saved.theme);
}

ConvertWindow::ConvertWindow(fs::path documents) : documents_(network_path(documents) ? fs::path() : std::move(documents)) {
    setObjectName(QStringLiteral("convert_window"));
    setWindowFlags(Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowCloseButtonHint);   // the program's own window
    setWindowTitle(qtr(Str::ConvertWindowTitle));
    setFixedWidth(kDialogWidth);
    setFont(style::font(kRowFont));

    ask_lrcat = [this] {
        return path_of(QFileDialog::getOpenFileName(this, qtr(Str::ConvertChooseLrcat), QString(), QStringLiteral("Lightroom Classic (*.lrcat)")));
    };
    ask_xmp_folder = [this] { return path_of(QFileDialog::getExistingDirectory(this, qtr(Str::ConvertChooseXmp))); };
    ask_root = [this](const fs::path& at) { return path_of(QFileDialog::getExistingDirectory(this, qtr(Str::ImportChooseFolder), qs(at.wstring()))); };
    ask_target = [this](const fs::path& at) {
        return path_of(QFileDialog::getSaveFileName(this, qtr(Str::ConvertTarget), qs(at.wstring()), qtr(Str::FilterCatalog)));
    };

    auto* column = new QVBoxLayout(this);
    column->setSpacing(kGap);
    pages_ = new PageStack(this);
    column->addWidget(pages_);

    // ---- 0: choose ----
    QVBoxLayout* page = add_page(pages_);
    wrap(make_text(page, "convert_read_only"), qtr(Str::ConvertReadOnly));
    choose_lrcat_ = app::make_button(page->parentWidget(), qtr(Str::ConvertChooseLrcat));
    choose_lrcat_->setObjectName(QStringLiteral("convert_choose_lrcat"));
    choose_xmp_ = app::make_button(page->parentWidget(), qtr(Str::ConvertChooseXmp));
    choose_xmp_->setObjectName(QStringLiteral("convert_choose_xmp"));
    auto* choices = new QHBoxLayout;
    choices->setSpacing(kGap);
    choices->addWidget(choose_lrcat_, 1);
    choices->addWidget(choose_xmp_, 1);
    page->addSpacing(kGap);
    page->addLayout(choices);
    page->addSpacing(kGap);
    QLabel* trust = make_text(page, "convert_trust");
    trust->setFont(style::font(kSubFont));
    app::set_ink(trust, style::ui().secondary_text);
    wrap(trust, qtr(Str::ConvertTrust));
    failed0_ = make_text(page, "convert_failed");
    auto* close = new QDialogButtonBox(page->parentWidget());
    add_button(close, Str::ExportRunClose, "convert_close", QDialogButtonBox::RejectRole);
    add_buttons(page, close);

    // ---- 1: found N / M ----
    page = add_page(pages_);
    found_ = make_title(page, "convert_found");
    from_ = make_path(page->parentWidget(), "convert_from", false);
    app::set_ink(from_, style::ui().secondary_text);
    page->addWidget(from_);
    roots_ = new QScrollArea(page->parentWidget());
    roots_->setObjectName(QStringLiteral("convert_roots"));
    roots_->setFrameShape(QFrame::NoFrame);
    roots_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    roots_->setWidgetResizable(true);
    roots_->viewport()->setAutoFillBackground(false);
    page->addWidget(roots_);
    none_ = make_text(page, "convert_none_found");
    left_out_ = make_text(page, "convert_left_out");
    network_ = make_text(page, "convert_network");
    app::set_ink(network_, style::ui().secondary_text);
    missing_ = make_text(page, "convert_missing_added");
    app::set_ink(missing_, style::ui().secondary_text);
    page->addSpacing(kGap);
    auto* dest_line = new QHBoxLayout;
    dest_line->setSpacing(kGap);
    dest_line->addWidget(app::make_name(page->parentWidget(), qtr(Str::ConvertTarget)));
    dest_ = make_path(page->parentWidget(), "convert_target", true);
    choose_dest_ = app::make_button(page->parentWidget(), qtr(Str::ImportChoose));
    choose_dest_->setObjectName(QStringLiteral("convert_choose_target"));
    dest_line->addWidget(dest_, 1);
    dest_line->addWidget(choose_dest_);
    page->addLayout(dest_line);
    problem_ = make_text(page, "convert_problem");
    auto* buttons = new QDialogButtonBox(page->parentWidget());
    convert_ = add_button(buttons, Str::ConvertButton, "convert_start", QDialogButtonBox::AcceptRole);
    convert_->setDefault(true);
    QPushButton* back = add_button(buttons, Str::ConvertBack, "convert_back", QDialogButtonBox::ActionRole);
    add_buttons(page, buttons);

    // ---- 2: progress ----
    page = add_page(pages_);
    stage_ = make_title(page, "convert_stage");
    count_ = app::make_name(page->parentWidget(), QString());
    count_->setObjectName(QStringLiteral("convert_count"));
    app::set_ink(count_, style::ui().secondary_text);
    page->addWidget(count_);
    bar_ = new QProgressBar(page->parentWidget());
    bar_->setObjectName(QStringLiteral("convert_bar"));
    bar_->setTextVisible(false);
    bar_->setFixedHeight(kBarHeight);
    page->addWidget(bar_);
    auto* run_buttons = new QDialogButtonBox(page->parentWidget());
    QPushButton* stop_button = add_button(run_buttons, Str::Cancel, "convert_cancel", QDialogButtonBox::ActionRole);
    add_buttons(page, run_buttons);

    // ---- 3: the report ----
    page = add_page(pages_);
    wrap(make_title(page, "convert_done"), qtr(Str::ConvertDone));
    wrap(make_text(page, "convert_open_it"), qtr(Str::ConvertOpenIt));
    open_path_ = make_path(page->parentWidget(), "convert_open_path", true);
    page->addWidget(open_path_);
    summary_ = make_text(page, "convert_summary");
    app::set_ink(summary_, style::ui().secondary_text);
    page->addSpacing(kGap);
    page->addWidget(app::make_name(page->parentWidget(), qtr(Str::ConvertNotBrought)));
    losses_ = new QPlainTextEdit(page->parentWidget());
    losses_->setObjectName(QStringLiteral("convert_losses"));
    losses_->setReadOnly(true);
    losses_->setFixedHeight(kReportHeight);
    page->addWidget(losses_);
    auto* done_buttons = new QDialogButtonBox(page->parentWidget());
    add_button(done_buttons, Str::ExportRunClose, "convert_done_close", QDialogButtonBox::RejectRole);
    add_buttons(page, done_buttons);

    connect(choose_lrcat_, &QPushButton::clicked, this, [this] { choose_lrcat(); });
    connect(choose_xmp_, &QPushButton::clicked, this, [this] { choose_xmp_folder(); });
    connect(choose_dest_, &QPushButton::clicked, this, [this] {
        // a network path as it is: catalog_path_from would make one on this drive of it
        if (const fs::path p = ask_target(target_); !p.empty()) set_target(network_path(p) ? p : app::catalog_path_from(p));
    });
    connect(convert_, &QPushButton::clicked, this, [this] { start(); });
    connect(back, &QPushButton::clicked, this, [this] { cancel(); });
    connect(stop_button, &QPushButton::clicked, this, [this] { cancel(); });
    connect(close, &QDialogButtonBox::rejected, this, [this] { reject(); });
    connect(done_buttons, &QDialogButtonBox::rejected, this, [this] { reject(); });
    connect(pages_, &QStackedWidget::currentChanged, this, [this] { fit_to_page(); });

    refresh();
}

ConvertWindow::~ConvertWindow() {
    stop_ = true;
    if (thread_) {
        thread_->wait();   // the job ends at its next step and takes back what it made
        delete thread_;
    }
}

void ConvertWindow::choose_lrcat() {
    if (thread_) return;
    if (const fs::path p = ask_lrcat(); !p.empty()) read(p, false);
}

void ConvertWindow::choose_xmp_folder() {
    if (thread_) return;
    if (const fs::path p = ask_xmp_folder(); !p.empty()) read(p, true);
}

bool ConvertWindow::refused_as_network(const fs::path& picked) {
    if (!network_path(picked)) return false;
    failed_ = std::wstring(app::tr(Str::ConvertNetwork));
    refresh();
    return true;
}

void ConvertWindow::read(fs::path from, bool xmp) {
    if (refused_as_network(from)) return;
    run(
        [this, from = std::move(from), xmp, documents = documents_](const Progress& progress) -> Done {
            auto r = std::make_shared<Read>();
            r->from = from;
            r->xmp = xmp;
            r->source = xmp ? read_xmp_folder(from, true, r->read, stop_, progress) : read_lrcat(from, r->read, stop_, progress);
            r->find(stop_, progress);
            const fs::path target = documents.empty() ? fs::path() : suggested_catalog(documents);
            const auto refusal = target.empty() ? std::nullopt : target_refusal(target, r->source, r->resolved);
            return [this, r = std::shared_ptr<const Read>(std::move(r)), target, refusal] {
                read_ = r;
                target_ = target;
                refusal_ = refusal;
                report_ = r->report;
                fill_found();
                pages_->setCurrentIndex(1);
            };
        },
        true);
}

void ConvertWindow::set_root(size_t root, const fs::path& folder) {
    if (thread_ || !read_ || read_->xmp || root >= read_->source.roots.size() || refused_as_network(folder)) return;
    run(
        [this, old = read_, root, folder, target = target_](const Progress& progress) -> Done {
            auto r = std::make_shared<Read>();
            r->source = old->source;
            r->source.roots[root].folder = folder;
            r->read = old->read;
            r->from = old->from;
            r->find(stop_, progress);
            const auto refusal = target.empty() ? std::nullopt : target_refusal(target, r->source, r->resolved);
            return [this, r = std::shared_ptr<const Read>(std::move(r)), refusal] {
                read_ = r;
                refusal_ = refusal;
                report_ = r->report;
                fill_found();
            };
        },
        false);
}

void ConvertWindow::set_target(const fs::path& target) {
    if (thread_ || !read_ || refused_as_network(target)) return;
    run(
        [this, r = read_, target](const Progress&) -> Done {
            const auto refusal = target_refusal(target, r->source, r->resolved);
            return [this, target, refusal] {
                target_ = target;
                refusal_ = refusal;
                set_path(dest_, target_);
            };
        },
        false);
}

std::wstring ConvertWindow::problem() const {
    const auto text = [](Str id) { return std::wstring(app::tr(id)); };
    if (thread_) return text(Str::ConvertStageFind);
    if (!read_) return text(Str::ConvertNeedSource);
    if (target_.empty()) return text(Str::ConvertNeedTarget);
    return refusal_ ? text(*refusal_) : std::wstring();
}

void ConvertWindow::start() {
    if (pages_->currentIndex() != 1 || !problem().empty()) return;
    run(
        [this, r = read_, dir = target_](const Progress& progress) -> Done {
            auto report = std::make_shared<Report>(r->report);
            write_catalog(r->source, r->resolved, dir, *report, stop_, progress);
            const app::Lang lang = app::language();   // the texts are made here: a long report is not the window's work
            const QString summary = qs(summary_text(*report, lang)).trimmed();
            const QString losses = qs(std::wstring(app::tr(Str::ConvertNoDevelop)) + L"\n" + loss_text(*report, lang, kReportLines)).trimmed();
            return [this, report, dir, summary, losses] {
                report_ = std::move(*report);
                read_.reset();   // done: nothing to convert a second time
                set_path(open_path_, dir);
                wrap(summary_, summary);
                losses_->setPlainText(losses);
                pages_->setCurrentIndex(3);
            };
        },
        true);
}

void ConvertWindow::cancel() {
    if (thread_) {
        stop_ = true;
    } else if (pages_->currentIndex() == 1) {
        read_.reset();
        failed_.clear();
        pages_->setCurrentIndex(0);
        refresh();
    } else {
        reject();
    }
}

void ConvertWindow::reject() {
    if (thread_) {   // closed when the job has ended (finished), so that what it cannot take back is still said
        closing_ = true;
        stop_ = true;
        return;
    }
    QDialog::reject();
}

const Report& ConvertWindow::report() const { return report_; }
bool ConvertWindow::busy() const { return thread_; }
QStackedWidget* ConvertWindow::pages() const { return pages_; }
const fs::path& ConvertWindow::target() const { return target_; }

void ConvertWindow::run(std::function<Done(const Progress&)> job, bool show_pages) {
    stop_ = false;
    failed_.clear();
    back_ = pages_->currentIndex();
    thread_ = QThread::create([this, job = std::move(job)] {
        Done done;
        std::wstring failed;
        const auto progress = [this](Str stage, size_t at, size_t total) {
            if (on_step) on_step(stage);
            {
                const std::lock_guard lock(progress_mutex_);
                progress_ = {stage, at, total};
            }
            if (!progress_posted_.exchange(true))   // one pending call at a time: the window takes the latest
                QMetaObject::invokeMethod(
                    this,
                    [this] {
                        progress_posted_ = false;
                        const std::unique_lock lock(progress_mutex_);
                        const auto p = progress_;
                        show_progress(p.stage, p.done, p.total);
                    },
                    Qt::QueuedConnection);
        };
        try {
            done = job(progress);
        } catch (const Cancelled&) {   // nothing to say: no result, no failure
        } catch (const ConvertError& e) {
            failed = std::wstring(app::tr(e.text)) + L"\n" + e.detail;
        } catch (const std::exception& e) {
            failed = std::wstring(app::tr(Str::ConvertUnreadable)) + L"\n" + app::widen(e.what());
        } catch (...) {
            failed = std::wstring(app::tr(Str::ConvertUnreadable));
        }
        QMetaObject::invokeMethod(this, [this, done = std::move(done), failed = std::move(failed)] { finished(done, failed); }, Qt::QueuedConnection);
    });
    if (show_pages) {
        stage_->clear();
        count_->clear();
        bar_->setRange(0, 0);
        pages_->setCurrentIndex(2);
    }
    refresh();
    thread_->start();
}

void ConvertWindow::finished(const Done& done, const std::wstring& failed) {
    thread_->wait();   // it has posted this as its last act
    delete thread_;
    thread_ = nullptr;
    failed_ = failed;
    if (done) done();
    else if (pages_->currentIndex() == 2) pages_->setCurrentIndex(back_);
    refresh();
    // not over a failure, nor when the catalog was finished before the stop reached the job: that is shown
    if (std::exchange(closing_, false) && failed_.empty() && pages_->currentIndex() != 3) QDialog::reject();
}

void ConvertWindow::show_progress(Str stage, size_t done, size_t total) {
    stage_->setText(qtr(stage));
    bar_->setRange(0, total ? 1000 : 0);
    if (total) bar_->setValue(int(1000.0 * double(std::min(done, total)) / double(total)));
    if (!total) count_->clear();
    else if (stage == Str::ConvertStageCopy) count_->setText(QStringLiteral("%1 %").arg(int(100.0 * double(done) / double(total))));   // bytes
    else count_->setText(qcount(done) + QStringLiteral(" / ") + qcount(total));
}

void ConvertWindow::fill_found() {
    const Read& r = *read_;
    found_->setText(qtr(Str::ConvertFoundPhotos).arg(qcount(r.resolved.found), qcount(r.resolved.total)));
    wrap(found_, found_->text());
    set_path(from_, r.from);

    auto* list = new QWidget;
    auto* grid = new QGridLayout(list);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(kGap);
    grid->setColumnStretch(0, 1);
    int rows = 0;
    size_t left_out = 0;   // photos under a root with no folder
    bool network = false, missing = false;
    for (size_t i = 0; i < r.source.roots.size(); ++i) {
        const RootCount count = r.resolved.roots[i];
        if (!count.total) continue;
        const SourceRoot& root = r.source.roots[i];
        if (root.folder.empty()) {
            left_out += count.total;
            network |= network_path(root.original);
        } else {
            missing |= count.found < count.total;
        }
        app::ElideLabel* path = make_path(list, "convert_root", false);
        set_path(path, root.folder.empty() ? fs::path(root.original) : root.folder);
        grid->addWidget(path, rows, 0);
        const QString n = root.folder.empty() ? qtr(Str::ConvertRootUnset).arg(qcount(count.total))
                                              : qtr(Str::ConvertRootCount).arg(qcount(count.found), qcount(count.total));
        QLabel* number = app::make_name(list, n);
        number->setObjectName(QStringLiteral("convert_root_count"));
        app::set_ink(number, style::ui().secondary_text);
        grid->addWidget(number, rows, 1, Qt::AlignRight);
        if (!r.xmp) {   // a folder of XMP files is its own root
            QPushButton* choose = app::make_button(list, qtr(Str::ImportChooseFolder));
            choose->setObjectName(QStringLiteral("convert_choose_root_%1").arg(i));
            grid->addWidget(choose, rows, 2);
            connect(choose, &QPushButton::clicked, this, [this, i, at = root.folder] {
                if (const fs::path p = ask_root(at); !p.empty()) set_root(i, p);
            });
        }
        ++rows;
    }
    list->setAutoFillBackground(false);
    roots_->setWidget(list);   // deletes the list before it
    const int shown = std::min(rows, kRootsShown);
    roots_->setFixedHeight(shown ? shown * kRowHeight + (shown - 1) * kGap : 0);

    app::set_ink(none_, danger_text(style::current_theme() == ThemeName::LightGray));
    wrap(none_, r.resolved.total && !r.resolved.found ? qtr(Str::ConvertNoneFound) : QString());
    wrap(left_out_, left_out ? qtr(Str::ConvertLeftOut).arg(qcount(left_out)) : QString());
    wrap(network_, network ? qtr(Str::ConvertNetwork) : QString());
    wrap(missing_, missing ? qtr(Str::ConvertMissingAdded) : QString());
    set_path(dest_, target_);
}

// The reason lines and what can be pressed. Called after every job.
void ConvertWindow::refresh() {
    const uint32_t red = danger_text(style::current_theme() == ThemeName::LightGray);
    app::set_ink(failed0_, red);
    app::set_ink(problem_, red);
    wrap(failed0_, qs(failed_));
    wrap(problem_, thread_ || !read_ ? QString() : qs(failed_.empty() ? problem() : failed_));
    const bool idle = !thread_;
    choose_lrcat_->setEnabled(idle);
    choose_xmp_->setEnabled(idle);
    choose_dest_->setEnabled(idle);
    roots_->setEnabled(idle);
    convert_->setEnabled(idle && read_ && problem().empty());
    fit_to_page();
}

// A word-wrapped label in a window of a fixed width: its height is set, or the layout gives it the wrong one. Empty: not shown.
void ConvertWindow::wrap(QLabel* l, const QString& text) {
    l->setText(text);
    l->setVisible(!text.isEmpty());
    l->ensurePolished();
    const QMargins m = layout() ? layout()->contentsMargins() : QMargins();
    const int width = kDialogWidth - m.left() - m.right();
    if (!text.isEmpty()) l->setFixedHeight(QFontMetrics(l->font()).boundingRect(0, 0, width, 100000, Qt::TextWordWrap, text).height());
}

void ConvertWindow::fit_to_page() {
    pages_->updateGeometry();
    layout()->invalidate();
    layout()->activate();
    adjustSize();
}

}  // namespace otaru::convert
