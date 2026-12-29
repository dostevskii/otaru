#pragma once
// The small Import window (plan 27 task 3, R3, R13, A2): the photos are picked in Windows' own file and folder windows (QFileDialog, the native
// IFileOpenDialog; never DontUseNativeDialog); OTARU shows only this window. Two pages: the confirm page (From with [Choose Photos…] [Choose Folder…]
// and [Include Subfolders]; the mode; To / Organize / Free; one summary line; one reason line; [Cancel] [Import]) and the progress page (the photo's
// number and name, the bar, bytes and speed, [Cancel]). The scan and the plan run on a thread of the window's own (a new pick drops the old run by its
// generation number), the copy on another; both report through queued calls. The window closes (accepts) itself when the copy ends and keeps
// `result()`. Import is not an undo step (A1): the window changes nothing but the files it copies; the owner (MainWindow) writes app.json's "import"
// and adds `result()->ready` to the catalog.
#include <QDialog>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "app/import_copy.hpp"
#include "app/library.hpp"
#include "app/platform.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QProgressBar;
class QRadioButton;
class QStackedWidget;
class QThread;

namespace otaru::app {

// R8 / R13: "" when bytes + 64 MiB <= free, else the "Not enough space" text
std::wstring space_problem(uint64_t bytes, uint64_t free);
// The one size text of this window: "812 MB", "4.1 GB", "3.0 MB" (1024 steps; one decimal under 100 of the unit, none from 100), "12 KB", "0 B".
std::wstring photo_bytes_text(uint64_t bytes);

class ImportDialog : public QDialog {
public:
    // start: the folder both pickers open on, always the one the catalog stands in (owner 2026-12-25). last: app.json's "import". catalog: the catalog's list now (R6).
    ImportDialog(QWidget* parent, std::filesystem::path start, ImportOptions last, std::vector<PhotoRef> catalog);
    ~ImportDialog() override;   // stops the scan and the copy and joins their threads
    // R3: the two buttons. Each asks its hook, and a non-empty answer replaces the pick (set_files / set_folder); empty = Explorer cancelled, pick kept.
    void choose_photos();
    void choose_folder();
    // The [Choose…] of To: ask_dest, a non-empty answer is the new destination.
    void choose_destination();
    // The app: QFileDialog::getOpenFileNames(this, title, start, "Photos (photo_patterns());;All files (*)"), getExistingDirectory(this, title, start).
    // Tests: fakes (the OS dialog is never shown in a test).
    std::function<std::vector<std::filesystem::path>(const std::filesystem::path& start)> ask_photos;
    std::function<std::optional<std::filesystem::path>(const std::filesystem::path& start)> ask_folder;
    std::function<std::optional<std::filesystem::path>(const std::filesystem::path& start)> ask_dest;
    void set_files(const std::vector<std::filesystem::path>&);   // picked files: picked_photos + plan on a thread (the old run dropped)
    void set_folder(const std::filesystem::path&);               // scan_source + plan on a thread
    void set_subfolders(bool);                                     // scans again (folder pick only)
    void set_mode(ImportMode);
    void set_destination(const std::filesystem::path&);
    void set_organize(Organize);                                   // plans again (no new scan; headers cached per path)
    bool busy_reading() const;                                     // scan or plan running
    const std::vector<ImportItem>& items() const;
    size_t skipped_files() const;                                  // picked_photos' skipped
    std::wstring problem() const;                                  // R13's reason text, "" when Import may start
    std::wstring summary() const;                                  // R13's summary line
    ImportOptions options() const;                                 // what app.json gets (source = the folder, or the first picked file's folder)
    void start();                                                  // the Import button: run_import on a thread, the progress page
    void cancel();                                                 // confirm page: reject(); progress page: R8's cancel
    bool running() const;
    const std::optional<ImportResult>& result() const;             // set when the run ended (the dialog accepted itself then)
    CopyHooks test_hooks;                                          // tests: handed to run_import (fault, tamper)
    std::function<std::optional<int64_t>(const std::filesystem::path&)> taken = capture_ms;   // tests: a fake
    // tests: the free bytes of the destination's disk (the nearest folder that exists); nullopt: unknown. The app: std::filesystem::space.
    std::function<std::optional<uint64_t>(const std::filesystem::path&)> free_space;
    // I1: the removable drives (a destination on the drive that holds the source is refused; the app: removable_drives) and the folder To › Choose…
    // opens on when no destination is saved (the app: the user's Pictures folder; never the card).
    std::function<std::vector<Drive>()> drives = removable_drives;
    std::filesystem::path pictures;
    QStackedWidget* pages() const;                                 // tests: 0 confirm, 1 progress
    // The progress page for `p` at `bytes_per_second` (the run's signal calls it; the design pictures too).
    void show_progress(const ImportProgress& p, double bytes_per_second);

    void reject() override;   // Esc and the close box: Cancel (the copy stops at the next chunk), or just close on the confirm page

private:
    struct TakenCache {
        std::mutex mutex;
        std::map<std::filesystem::path, std::optional<int64_t>> value;
    };
    void read(bool rescan);   // a scan (rescan) and a plan, or a plan of found_, on a new thread; the old one is dropped
    void join_all();
    void refresh();               // every text and every enabled state from the model
    void fit_to_page();           // the window is as high as the page it shows
    std::optional<uint64_t> free_of(const std::filesystem::path& dest) const;
    std::wstring problem_for(const std::optional<uint64_t>& free) const;   // problem() with the destination's free space already read
    ImportOptions current() const;
    bool dest_on_source() const;
    std::vector<std::filesystem::path> source_folders() const;   // I1: the picked folder, or the distinct parents of the picked files

    std::filesystem::path start_;
    ImportOptions last_;
    std::vector<PhotoRef> catalog_;

    // the pick
    bool picked_ = false;
    std::filesystem::path folder_;                 // Choose Folder…'s folder; empty after a photo pick
    std::vector<std::filesystem::path> files_;     // Choose Photos…'s files; empty after a folder pick
    std::vector<PhotoRef> found_;
    std::vector<ImportItem> items_;
    size_t skipped_ = 0;

    // the reading
    int gen_ = 0;
    bool reading_ = false;
    bool scan_pending_ = false;   // a pick's scan has not been applied yet: every new read scans too (found_ is not there yet)
    std::shared_ptr<std::atomic<bool>> stop_read_;
    std::shared_ptr<TakenCache> cache_;
    std::vector<QThread*> threads_;

    // the run
    bool running_ = false;
    std::atomic<bool> cancel_{false};
    std::mutex progress_mutex_;
    ImportProgress progress_;
    std::atomic<bool> progress_posted_{false};
    double started_ms_ = 0;
    QThread* run_thread_ = nullptr;
    std::optional<ImportResult> result_;

    // the widgets
    QStackedWidget* pages_ = nullptr;
    QLabel* from_ = nullptr;
    QPushButton* choose_photos_ = nullptr;
    QPushButton* choose_folder_ = nullptr;
    QCheckBox* subfolders_ = nullptr;
    QRadioButton* mode_copy_ = nullptr;
    QRadioButton* mode_add_ = nullptr;
    QLabel* to_label_ = nullptr;
    QLabel* dest_ = nullptr;
    QPushButton* choose_dest_ = nullptr;
    QLabel* organize_label_ = nullptr;
    QComboBox* organize_ = nullptr;
    QLabel* free_ = nullptr;
    QLabel* summary_ = nullptr;
    QLabel* problem_ = nullptr;
    QPushButton* import_ = nullptr;
    QLabel* count_ = nullptr;
    QLabel* name_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QLabel* bytes_ = nullptr;
    bool filling_ = false;   // the boxes are being set from the model: their signals mean nothing
    ImportMode mode_ = ImportMode::Copy;
    bool subfolders_on_ = true;
    std::filesystem::path dest_path_;
    Organize organize_value_ = Organize::OneFolder;
};

}  // namespace otaru::app
