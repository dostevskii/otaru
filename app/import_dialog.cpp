#include "app/import_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <set>
#include <system_error>

#include "app/info.hpp"
#include "app/library.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;
namespace fs = std::filesystem;

namespace {

constexpr int kDialogWidth = 520, kBarHeight = 8, kGap = 8;
constexpr uint64_t kSpare = 64ull * 1024 * 1024;   // R8: room left on the destination's disk

template <class... A>
QString fmt(Str id, const A&... a) {
    return qtr(id).arg(a...);   // arg(a, b, c) fills every place at once: a "%2" inside a path stays
}

std::wstring text_of(Str id) { return std::wstring(otaru::app::tr(id)); }   // not QObject::tr

fs::path path_of(const QString& q) { return fs::path(q.toStdWString()).make_preferred(); }

// I1: a folder as a comparable text: canonical, normalised, lower case (Windows paths are case-insensitive), ending in a separator, so that a
// prefix test is "inside or equal" and `D:\Trip` is not a prefix of `D:\Trip2`.
std::wstring path_key(const fs::path& p) {
    std::error_code ec;
    fs::path c = network_path(p) ? normal_path(p) : fs::weakly_canonical(p, ec);   // libstdc++ resolves no share path
    if (ec) c = p;
    std::wstring s = QString::fromStdWString((network_path(c) ? c : c.lexically_normal().make_preferred()).wstring()).toLower().toStdWString();
    if (s.empty() || s.back() != kSlash) s += kSlash;
    return s;
}

bool key_within(const std::wstring& inner, const std::wstring& outer) { return inner.compare(0, outer.size(), outer) == 0; }

double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// As high as the page it shows (a QStackedWidget is as high as its tallest page, minimum size included).
class PageStack : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;
    QSize sizeHint() const override { return currentWidget() ? currentWidget()->sizeHint() : QSize(); }
    QSize minimumSizeHint() const override { return currentWidget() ? currentWidget()->minimumSizeHint() : QSize(); }
};

}  // namespace

std::wstring photo_bytes_text(uint64_t bytes) {
    constexpr double kKb = 1024.0, kMb = kKb * 1024.0, kGb = kMb * 1024.0;
    const double b = double(bytes);
    double v = b;
    const wchar_t* unit = L"B";
    if (b >= kGb) v = b / kGb, unit = L"GB";
    else if (b >= kMb) v = b / kMb, unit = L"MB";
    else if (b >= kKb) v = b / kKb, unit = L"KB";
    else return std::to_wstring(bytes) + L" B";
    return (QString::number(v, 'f', v >= 100 ? 0 : 1) + QLatin1Char(' ') + QString::fromWCharArray(unit)).toStdWString();
}

std::wstring space_problem(uint64_t bytes, uint64_t free) {
    if (bytes + kSpare <= free) return {};
    return fmt(Str::ImportNoSpace, QString::fromStdWString(photo_bytes_text(bytes)), QString::fromStdWString(photo_bytes_text(free))).toStdWString();
}

ImportDialog::ImportDialog(QWidget* parent, fs::path start, ImportOptions last, std::vector<PhotoRef> catalog)
    : QDialog(parent), start_(std::move(start)), last_(std::move(last)), catalog_(std::move(catalog)) {
    setObjectName(QStringLiteral("import_dialog"));
    setWindowTitle(qtr(Str::ImportTitle));
    setFixedWidth(kDialogWidth);
    setFont(style::font(kRowFont));
    mode_ = last_.mode;
    subfolders_on_ = last_.subfolders;
    dest_path_ = last_.dest;
    organize_value_ = last_.organize;
    cache_ = std::make_shared<TakenCache>();
    pictures = path_of(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));

    ask_photos = [this](const fs::path& at) {
        const QString filter = qtr(Str::FilterPhotos) + QStringLiteral(" (") + QString::fromStdWString(photo_patterns()) + QStringLiteral(");;") +
                               qtr(Str::FilterAll) + QStringLiteral(" (*)");
        std::vector<fs::path> files;
        for (const QString& f : QFileDialog::getOpenFileNames(this, qtr(Str::OpenTitle), QString::fromStdWString(at.wstring()), filter))
            files.push_back(path_of(f));
        return files;
    };
    ask_folder = [this](const fs::path& at) -> std::optional<fs::path> {
        const QString dir = QFileDialog::getExistingDirectory(this, qtr(Str::OpenFolderTitle), QString::fromStdWString(at.wstring()));
        if (dir.isEmpty()) return std::nullopt;
        return path_of(dir);
    };
    ask_dest = [this](const fs::path& at) -> std::optional<fs::path> {
        const QString dir = QFileDialog::getExistingDirectory(this, qtr(Str::ImportNeedDest), QString::fromStdWString(at.wstring()));
        if (dir.isEmpty()) return std::nullopt;
        return path_of(dir);
    };

    auto* column = new QVBoxLayout(this);
    column->setSpacing(kGap);
    pages_ = new PageStack(this);
    column->addWidget(pages_);

    // ---- the confirm page ----
    auto* confirm = new QWidget(pages_);
    auto* page = new QVBoxLayout(confirm);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(kGap);
    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(kGap);
    grid->setVerticalSpacing(kGap);
    grid->setColumnStretch(1, 1);

    grid->addWidget(make_name(confirm, qtr(Str::ImportFrom)), 0, 0);
    from_ = new ElideLabel(confirm, false);
    from_->setObjectName(QStringLiteral("import_from"));
    from_->setText(QString::fromStdWString(L"\u2014"));
    grid->addWidget(from_, 0, 1);

    choose_photos_ = make_button(confirm, qtr(Str::ImportChoosePhotos));
    choose_photos_->setObjectName(QStringLiteral("import_choose_photos"));
    choose_folder_ = make_button(confirm, qtr(Str::ImportChooseFolder));
    choose_folder_->setObjectName(QStringLiteral("import_choose_folder"));
    subfolders_ = new QCheckBox(qtr(Str::ImportSubfolders), confirm);
    subfolders_->setObjectName(QStringLiteral("import_subfolders"));
    subfolders_->setFixedHeight(kRowHeight);
    subfolders_->setChecked(subfolders_on_);
    auto* pick_line = new QHBoxLayout;
    pick_line->setSpacing(kGap);
    pick_line->addWidget(choose_photos_);
    pick_line->addWidget(choose_folder_);
    pick_line->addSpacing(kGap);
    pick_line->addWidget(subfolders_);
    pick_line->addStretch(1);
    grid->addLayout(pick_line, 1, 1);

    mode_copy_ = new QRadioButton(qtr(Str::ImportModeCopy), confirm);
    mode_copy_->setObjectName(QStringLiteral("import_mode_copy"));
    mode_add_ = new QRadioButton(qtr(Str::ImportModeAdd), confirm);
    mode_add_->setObjectName(QStringLiteral("import_mode_add"));
    mode_copy_->setFixedHeight(kRowHeight);
    mode_add_->setFixedHeight(kRowHeight);
    (mode_ == ImportMode::Copy ? mode_copy_ : mode_add_)->setChecked(true);
    auto* mode_line = new QHBoxLayout;
    mode_line->setSpacing(kGap * 2);
    mode_line->addWidget(mode_copy_);
    mode_line->addWidget(mode_add_);
    mode_line->addStretch(1);
    grid->addLayout(mode_line, 2, 1);

    to_label_ = make_name(confirm, qtr(Str::ImportTo));
    grid->addWidget(to_label_, 3, 0);
    dest_ = new ElideLabel(confirm, true);
    dest_->setObjectName(QStringLiteral("import_dest"));
    choose_dest_ = make_button(confirm, qtr(Str::ImportChoose));
    choose_dest_->setObjectName(QStringLiteral("import_choose_dest"));
    auto* dest_line = new QHBoxLayout;
    dest_line->setSpacing(kGap);
    dest_line->addWidget(dest_, 1);
    dest_line->addWidget(choose_dest_);
    grid->addLayout(dest_line, 3, 1);

    organize_label_ = make_name(confirm, qtr(Str::ImportOrganize));
    grid->addWidget(organize_label_, 4, 0);
    organize_ = new ChoiceBox(confirm);
    organize_->setObjectName(QStringLiteral("import_organize"));
    static_cast<ChoiceBox*>(organize_)->set_text_px(kRowFont);
    static_cast<ChoiceBox*>(organize_)->set_fill_height(true);
    organize_->setFixedHeight(kRowHeight);
    organize_->setFixedWidth(170);
    organize_->addItems({qtr(Str::ImportByDate), qtr(Str::ImportOneFolder)});
    organize_->setCurrentIndex(organize_value_ == Organize::ByDate ? 0 : 1);
    free_ = new QLabel(confirm);
    free_->setObjectName(QStringLiteral("import_free"));
    set_ink(free_, style::ui().secondary_text);
    auto* organize_line = new QHBoxLayout;
    organize_line->setSpacing(kGap);
    organize_line->addWidget(organize_);
    organize_line->addStretch(1);
    organize_line->addWidget(free_);
    grid->addLayout(organize_line, 4, 1);
    page->addLayout(grid);

    summary_ = new QLabel(confirm);
    summary_->setObjectName(QStringLiteral("import_summary"));
    summary_->setWordWrap(true);
    summary_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    summary_->setFixedHeight(QFontMetrics(summary_->font()).lineSpacing());   // one line; refresh() gives it a second only when the text needs it
    set_ink(summary_, style::ui().secondary_text);
    page->addWidget(summary_);
    auto* problem = new ElideLabel(confirm, false);
    problem->setFixedHeight(QFontMetrics(problem->font()).lineSpacing());
    problem_ = problem;
    problem_->setObjectName(QStringLiteral("import_problem"));
    set_ink(problem_, danger_text(style::current_theme() == ThemeName::LightGray));   // readable on Light Gray too
    page->addWidget(problem_);

    auto* buttons = new QDialogButtonBox(confirm);
    import_ = buttons->addButton(qtr(Str::ImportButton), QDialogButtonBox::AcceptRole);
    import_->setObjectName(QStringLiteral("import_start"));
    import_->setDefault(true);
    QPushButton* cancel_button = buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    for (QPushButton* b : {import_, cancel_button}) b->setFixedHeight(kRowHeight);
    page->addSpacing(kGap);
    page->addWidget(buttons);
    pages_->addWidget(confirm);

    // ---- the progress page ----
    auto* progress = new QWidget(pages_);
    auto* run = new QVBoxLayout(progress);
    run->setContentsMargins(0, 0, 0, 0);
    run->setSpacing(kGap);
    count_ = make_name(progress, QString());
    count_->setObjectName(QStringLiteral("import_count"));
    count_->setFont(style::font(kTitleFont, QFont::DemiBold));   // the first line leads: the dialogs' title size and weight
    run->addWidget(count_);
    auto* name = new ElideLabel(progress, false);
    name_ = name;
    name_->setObjectName(QStringLiteral("import_file"));
    set_ink(name_, style::ui().secondary_text);
    run->addWidget(name_);
    bar_ = new QProgressBar(progress);
    bar_->setObjectName(QStringLiteral("import_bar"));
    bar_->setRange(0, 1000);
    bar_->setTextVisible(false);
    bar_->setFixedHeight(kBarHeight);
    run->addWidget(bar_);
    bytes_ = new QLabel(progress);
    bytes_->setObjectName(QStringLiteral("import_bytes"));
    bytes_->setFixedHeight(kRowHeight);
    set_ink(bytes_, style::ui().secondary_text);
    run->addWidget(bytes_);
    run->addStretch(1);
    auto* run_buttons = new QDialogButtonBox(progress);
    QPushButton* run_cancel = run_buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);
    run_cancel->setObjectName(QStringLiteral("import_cancel"));
    run_cancel->setFixedHeight(kRowHeight);
    run->addSpacing(kGap);
    run->addWidget(run_buttons);
    pages_->addWidget(progress);

    connect(choose_photos_, &QPushButton::clicked, this, [this] { choose_photos(); });
    connect(choose_folder_, &QPushButton::clicked, this, [this] { choose_folder(); });
    connect(choose_dest_, &QPushButton::clicked, this, [this] { choose_destination(); });
    connect(subfolders_, &QCheckBox::toggled, this, [this](bool on) {
        if (!filling_) set_subfolders(on);
    });
    connect(mode_copy_, &QRadioButton::toggled, this, [this](bool on) {
        if (!filling_ && on) set_mode(ImportMode::Copy);
    });
    connect(mode_add_, &QRadioButton::toggled, this, [this](bool on) {
        if (!filling_ && on) set_mode(ImportMode::Add);
    });
    connect(organize_, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (!filling_) set_organize(i == 0 ? Organize::ByDate : Organize::OneFolder);
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { this->start(); });   // `start` is also the constructor's argument
    connect(buttons, &QDialogButtonBox::rejected, this, [this] { cancel(); });
    connect(run_buttons, &QDialogButtonBox::rejected, this, [this] { cancel(); });
    connect(pages_, &QStackedWidget::currentChanged, this, [this] { fit_to_page(); });

    fit_to_page();
    refresh();
}

// The window is as high as the page it shows (PageStack).
void ImportDialog::fit_to_page() {
    pages_->updateGeometry();
    layout()->invalidate();
    layout()->activate();
    adjustSize();
}

ImportDialog::~ImportDialog() {
    cancel_ = true;
    if (stop_read_) stop_read_->store(true);
    join_all();
}

void ImportDialog::join_all() {
    for (QThread* t : threads_) {
        t->wait();
        delete t;
    }
    threads_.clear();
    if (run_thread_) {
        run_thread_->wait();
        delete run_thread_;
        run_thread_ = nullptr;
    }
}

void ImportDialog::choose_photos() {
    if (!ask_photos) return;
    const std::vector<fs::path> files = ask_photos(start_);
    if (!files.empty()) set_files(files);   // empty: Explorer was cancelled, the pick stays
}

void ImportDialog::choose_folder() {
    if (!ask_folder) return;
    if (const std::optional<fs::path> dir = ask_folder(start_); dir && !dir->empty()) set_folder(*dir);
}

void ImportDialog::choose_destination() {
    if (!ask_dest) return;
    std::error_code ec;
    const fs::path at = !dest_path_.empty() && fs::is_directory(dest_path_, ec) ? dest_path_ : pictures;   // I1: never the card
    if (const std::optional<fs::path> dir = ask_dest(at); dir && !dir->empty()) set_destination(*dir);
}

void ImportDialog::set_files(const std::vector<fs::path>& files) {
    picked_ = true;
    folder_.clear();
    files_ = files;
    found_.clear();
    items_.clear();
    skipped_ = 0;
    scan_pending_ = true;
    cache_ = std::make_shared<TakenCache>();
    read(true);
}

void ImportDialog::set_folder(const fs::path& folder) {
    picked_ = true;
    folder_ = folder;
    files_.clear();
    found_.clear();
    items_.clear();
    skipped_ = 0;
    scan_pending_ = true;
    cache_ = std::make_shared<TakenCache>();
    read(true);
}

void ImportDialog::set_subfolders(bool on) {
    subfolders_on_ = on;
    filling_ = true;
    subfolders_->setChecked(on);
    filling_ = false;
    if (!folder_.empty()) read(true);
    else refresh();
}

void ImportDialog::set_mode(ImportMode m) {
    mode_ = m;
    filling_ = true;
    (m == ImportMode::Copy ? mode_copy_ : mode_add_)->setChecked(true);
    filling_ = false;
    if (picked_) read(false);
    else refresh();
}

void ImportDialog::set_destination(const fs::path& dest) {
    dest_path_ = dest;
    if (picked_) read(false);
    else refresh();
}

void ImportDialog::set_organize(Organize o) {
    organize_value_ = o;
    filling_ = true;
    organize_->setCurrentIndex(o == Organize::ByDate ? 0 : 1);
    filling_ = false;
    if (picked_) read(false);
    else refresh();
}

ImportOptions ImportDialog::current() const {
    ImportOptions o;
    o.mode = mode_;
    o.subfolders = subfolders_on_;
    o.dest = dest_path_;
    o.organize = organize_value_;
    o.source = !folder_.empty() ? folder_ : !files_.empty() ? files_.front().parent_path() : last_.source;
    return o;
}

ImportOptions ImportDialog::options() const { return current(); }

// A scan (rescan) and a plan, or a plan of found_ only, on a thread of its own. The run before it is told to stop and its answer is dropped by the generation.
void ImportDialog::read(bool rescan) {
    rescan = rescan || scan_pending_;   // the pick has not been scanned yet: found_ is empty, so this run scans too
    if (stop_read_) stop_read_->store(true);
    stop_read_ = std::make_shared<std::atomic<bool>>(false);
    for (auto it = threads_.begin(); it != threads_.end();) {   // the threads that have ended
        if ((*it)->isFinished()) {
            delete *it;
            it = threads_.erase(it);
        } else {
            ++it;
        }
    }
    const int gen = ++gen_;
    reading_ = true;
    const auto stop = stop_read_;
    const auto cache = cache_;
    const auto ask = taken;
    const ImportOptions opts = current();
    const fs::path folder = folder_;
    const std::vector<fs::path> files = files_;
    std::vector<PhotoRef> known = found_;
    const std::vector<PhotoRef> catalog = catalog_;
    QThread* t = QThread::create([this, gen, rescan, stop, cache, ask, opts, folder, files, known = std::move(known), catalog]() mutable {
        size_t skipped = 0;
        std::vector<PhotoRef> found = std::move(known);
        if (rescan) {
            if (!folder.empty()) {
                try {
                    found = scan_source(folder, opts.subfolders, *stop);
                } catch (const std::exception&) {
                    found.clear();   // the folder cannot be listed: nothing to import from it
                }
            } else {
                found = picked_photos(files, &skipped);
            }
        }
        if (stop->load()) return;
        const auto header_time = [&](const fs::path& p) -> std::optional<int64_t> {   // asked once per photo and path, kept for the next plan
            {
                std::lock_guard lock(cache->mutex);
                if (const auto it = cache->value.find(p); it != cache->value.end()) return it->second;
            }
            if (stop->load()) return std::nullopt;   // the window is closing or this run was dropped: no more header reads, and nothing cached from it
            const std::optional<int64_t> v = ask ? ask(p) : std::nullopt;
            std::lock_guard lock(cache->mutex);
            cache->value[p] = v;
            return v;
        };
        std::vector<ImportItem> items;
        try {
            items = plan_import(found, opts, catalog, header_time);
        } catch (const std::exception&) {   // no free name left, memory: nothing to import, and the program goes on
            found.clear();
        }
        if (stop->load()) return;
        auto done = std::make_shared<std::pair<std::vector<PhotoRef>, std::vector<ImportItem>>>(std::move(found), std::move(items));
        QMetaObject::invokeMethod(
            this,
            [this, gen, rescan, skipped, done] {
                if (gen != gen_) return;   // an older run
                found_ = std::move(done->first);
                items_ = std::move(done->second);
                if (rescan) skipped_ = skipped, scan_pending_ = false;
                reading_ = false;
                refresh();
            },
            Qt::QueuedConnection);
    });
    threads_.push_back(t);
    t->start();
    refresh();
}

bool ImportDialog::busy_reading() const { return reading_; }
const std::vector<ImportItem>& ImportDialog::items() const { return items_; }
size_t ImportDialog::skipped_files() const { return skipped_; }
bool ImportDialog::running() const { return running_; }
const std::optional<ImportResult>& ImportDialog::result() const { return result_; }
QStackedWidget* ImportDialog::pages() const { return pages_; }

std::optional<uint64_t> ImportDialog::free_of(const fs::path& dest) const {
    if (dest.empty()) return std::nullopt;
    if (free_space) return free_space(dest);
    std::error_code ec;
    fs::path at = dest;   // the destination may not exist yet: the nearest folder above that does
    while (!at.empty() && !fs::exists(at, ec)) {
        const fs::path up = at.parent_path();
        if (up == at) break;
        at = up;
    }
    return free_bytes(at);
}

std::wstring ImportDialog::problem() const { return problem_for(mode_ == ImportMode::Copy && !dest_path_.empty() ? free_of(dest_path_) : std::nullopt); }

// `free`: the destination's free bytes, read once by the caller (a drive that is gone can be slow); nullopt = unknown. Only Copy mode with a destination looks at it.
std::wstring ImportDialog::problem_for(const std::optional<uint64_t>& free) const {
    if (!picked_) return text_of(Str::ImportNeedPick);
    if (reading_) return text_of(Str::ImportReading);
    if (mode_ == ImportMode::Copy && dest_path_.empty()) return text_of(Str::ImportNeedDest);
    const bool any = std::ranges::any_of(items_, [](const ImportItem& i) { return i.state == ItemState::New || i.state == ItemState::InDestination; });
    if (!any) return text_of(Str::ImportNothing);
    if (mode_ == ImportMode::Copy) {
        if (dest_on_source()) return text_of(Str::ImportDestOnSource);
        if (!free) return text_of(Str::ImportNoDrive);   // missing or unreachable: the run would fail later
        return space_problem(bytes_to_copy(items_), *free);
    }
    return {};
}

std::vector<fs::path> ImportDialog::source_folders() const {
    if (!folder_.empty()) return {folder_};
    std::vector<fs::path> v;
    for (const fs::path& f : files_) {
        const fs::path p = f.parent_path();
        if (std::ranges::find(v, p) == v.end()) v.push_back(p);
    }
    return v;
}

// I1: the destination is a source folder, inside one, above one, or on the removable drive that holds one: nothing is ever written to the source side.
bool ImportDialog::dest_on_source() const {
    if (dest_path_.empty()) return false;
    const std::wstring dest = path_key(dest_path_);
    std::vector<std::wstring> sources;
    for (const fs::path& s : source_folders()) sources.push_back(path_key(s));
    for (const std::wstring& s : sources)
        if (key_within(dest, s) || key_within(s, dest)) return true;
    if (sources.empty() || !drives) return false;
    for (const Drive& d : drives()) {
        const std::wstring root = path_key(d.root);
        if (key_within(dest, root) && std::ranges::any_of(sources, [&](const std::wstring& s) { return key_within(s, root); })) return true;
    }
    return false;
}

std::wstring ImportDialog::summary() const {
    if (!picked_ || reading_) return {};
    size_t fresh = 0, in_catalog = 0, in_dest = 0, duplicate = 0;
    uint64_t bytes = 0;
    for (const ImportItem& i : items_) {
        switch (i.state) {
            case ItemState::New: ++fresh, bytes += i.src.size; break;
            case ItemState::InCatalog: ++in_catalog; break;
            case ItemState::InDestination: ++in_dest; break;
            case ItemState::Duplicate: ++duplicate; break;
        }
    }
    const auto n = [](size_t v) { return QString::number(qulonglong(v)); };
    QStringList pieces;
    if (fresh > 0) pieces << (mode_ == ImportMode::Add ? fmt(Str::ImportSumAdd, n(fresh)) : fmt(Str::ImportSumNew, n(fresh), QString::fromStdWString(photo_bytes_text(bytes))));
    if (in_catalog > 0) pieces << fmt(Str::ImportSumCatalog, n(in_catalog));
    if (in_dest > 0) pieces << fmt(Str::ImportSumDestination, n(in_dest));
    if (duplicate > 0) pieces << fmt(Str::ImportSumDuplicate, n(duplicate));
    if (skipped_ > 0) pieces << fmt(Str::ImportSumSkipped, n(skipped_));
    return pieces.join(QString::fromStdWString(L" \u00b7 ")).toStdWString();
}

void ImportDialog::refresh() {
    // From
    const auto shown = [](QLabel* l, const QString& text) {   // the whole text is the tooltip: an elided path can be read in full
        l->setText(text);
        l->setToolTip(text);
    };
    if (!picked_) {
        shown(from_, QString::fromStdWString(L"\u2014"));
    } else {
        std::set<fs::path> folders;
        for (const PhotoRef& p : found_) folders.insert(p.path.parent_path());
        const fs::path only = !folder_.empty() ? folder_ : files_.empty() ? fs::path() : files_.front().parent_path();
        if (found_.empty()) {
            shown(from_, reading_ ? QString::fromStdWString(only.wstring()) : fmt(Str::ImportPhotosFrom, QString::fromStdWString(photos_phrase(0)), QString::fromStdWString(only.wstring())));
        } else if (folders.size() == 1) {
            shown(from_, fmt(Str::ImportPhotosFrom, QString::fromStdWString(photos_phrase(found_.size())), QString::fromStdWString(folders.begin()->wstring())));
        } else {
            shown(from_, fmt(Str::ImportPhotosFromMany, QString::fromStdWString(photos_phrase(found_.size())), QString::number(qulonglong(folders.size()))));
        }
    }
    const bool folder_pick = !folder_.empty() && !running_;
    filling_ = true;
    (mode_ == ImportMode::Copy ? mode_copy_ : mode_add_)->setChecked(true);
    subfolders_->setChecked(folder_pick && subfolders_on_);   // a greyed tick would read as "on and applied": Photos mode shows it off
    organize_->setCurrentIndex(organize_value_ == Organize::ByDate ? 0 : 1);
    filling_ = false;
    subfolders_->setEnabled(folder_pick);
    shown(dest_, QString::fromStdWString(dest_path_.wstring()));
    const bool copy = mode_ == ImportMode::Copy;
    for (QWidget* w : {static_cast<QWidget*>(to_label_), static_cast<QWidget*>(dest_), static_cast<QWidget*>(choose_dest_),
                       static_cast<QWidget*>(organize_label_), static_cast<QWidget*>(organize_), static_cast<QWidget*>(free_)})
        w->setEnabled(copy);
    const std::optional<uint64_t> free = copy ? free_of(dest_path_) : std::nullopt;   // read once per refresh
    free_->setText(free ? fmt(Str::ImportFree, QString::fromStdWString(photo_bytes_text(*free))) : QString());
    const std::wstring why = problem_for(free);
    const QString text = QString::fromStdWString(summary());
    summary_->setText(text);
    problem_->setText(QString::fromStdWString(why));
    import_->setEnabled(why.empty() && !running_);
    // one line, two only when the text needs them (Korean, many pieces): the reason line sits right under it
    const QMargins m = layout()->contentsMargins();
    const QFontMetrics fm(summary_->font());
    const int want = std::max(fm.lineSpacing(), fm.boundingRect(0, 0, width() - m.left() - m.right(), 10000, Qt::TextWordWrap, text).height());
    if (want != summary_->height()) {
        summary_->setFixedHeight(want);
        if (pages_->currentIndex() == 0) fit_to_page();
    }
}

void ImportDialog::show_progress(const ImportProgress& p, double bytes_per_second) {
    const size_t at = p.total == 0 ? 0 : std::min(p.done + 1, p.total);
    count_->setText(fmt(Str::ImportCopying, QString::number(qulonglong(at)), QString::number(qulonglong(p.total))));
    name_->setText(QString::fromStdWString(p.file.filename().wstring()));
    name_->setToolTip(QString::fromStdWString(p.file.wstring()));
    bar_->setValue(p.bytes_total == 0 ? 1000 : int(std::min<double>(1000.0, 1000.0 * double(p.bytes_done) / double(p.bytes_total))));
    bytes_->setText(fmt(Str::ImportBytesOf, QString::fromStdWString(photo_bytes_text(p.bytes_done)), QString::fromStdWString(photo_bytes_text(p.bytes_total)),
                        QString::fromStdWString(photo_bytes_text(uint64_t(std::max(0.0, bytes_per_second))))));
}

void ImportDialog::start() {
    if (running_ || !problem().empty()) return;
    Q_ASSERT(!run_thread_);   // M9: the window accepts itself after a run, so a second run never starts on this object
    running_ = true;
    cancel_ = false;
    result_.reset();
    started_ms_ = now_ms();
    const ImportOptions opts = current();
    const std::vector<ImportItem> items = items_;
    const CopyHooks hooks = test_hooks;
    ImportProgress first;
    first.total = items.size();
    first.bytes_total = bytes_to_copy(items);
    show_progress(first, 0);
    pages_->setCurrentIndex(1);
    refresh();
    run_thread_ = QThread::create([this, opts, items, hooks] {
        const auto progress = [this](const ImportProgress& p) {
            {
                std::lock_guard lock(progress_mutex_);
                progress_ = p;
            }
            if (!progress_posted_.exchange(true)) {   // one pending call at a time: the window takes the latest
                QMetaObject::invokeMethod(
                    this,
                    [this] {
                        progress_posted_ = false;
                        ImportProgress p;
                        {
                            std::lock_guard lock(progress_mutex_);
                            p = progress_;
                        }
                        const double seconds = std::max(0.001, (now_ms() - started_ms_) / 1000.0);
                        show_progress(p, double(p.bytes_done) / seconds);
                    },
                    Qt::QueuedConnection);
            }
            return !cancel_.load();
        };
        auto done = std::make_shared<ImportResult>(run_import(items, opts, progress, hooks));
        QMetaObject::invokeMethod(
            this,
            [this, done] {
                running_ = false;
                result_ = std::move(*done);
                refresh();
                accept();
            },
            Qt::QueuedConnection);
    });
    run_thread_->start();
}

void ImportDialog::cancel() {
    if (running_) cancel_ = true;   // the copy stops at its next chunk and the window accepts itself with what was done (R8)
    else QDialog::reject();
}

void ImportDialog::reject() { cancel(); }

}  // namespace otaru::app
