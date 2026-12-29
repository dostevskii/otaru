#pragma once
// Plan 32 task 5: the converter's one window, in the small windows' shape (app/import_dialog). Pages: 0 choose the source, 1 found N / M and where the
// new catalog goes, 2 progress, 3 the report. Everything that touches the disk runs on a worker thread, one job at a time; the window shows what the job
// brings back and waits for it only when it is destroyed.
#include <QDialog>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "convert/model.hpp"
#include "convert/report.hpp"

class QGridLayout;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QThread;

namespace otaru::convert {

// The app's language and theme from its app.json, which is only read. Before any window.
void apply_app_settings(const std::filesystem::path& app_json);

class ConvertWindow : public QDialog {
public:
    explicit ConvertWindow(std::filesystem::path documents);
    ~ConvertWindow() override;   // stops and joins the worker
    // The app: Windows' own pickers; tests: fakes. An empty answer is a cancelled picker.
    std::function<std::filesystem::path()> ask_lrcat, ask_xmp_folder;
    std::function<std::filesystem::path(const std::filesystem::path& start)> ask_root, ask_target;
    void choose_lrcat();         // read, resolve and look beside the files on the worker, then page 1
    void choose_xmp_folder();
    void set_root(size_t root, const std::filesystem::path&);   // resolves again
    void set_target(const std::filesystem::path&);
    std::wstring problem() const;   // "" when Convert may start
    void start();                   // write_catalog on the worker, then page 3
    void cancel();                  // a job: stops it at its next step; page 1: back to page 0
    const Report& report() const;
    void reject() override;         // the close box and Esc: a running job is stopped, and the window closes when it has ended

    bool busy() const;               // a job is running
    QStackedWidget* pages() const;   // tests
    const std::filesystem::path& target() const;
    std::function<void(app::Str stage)> on_step;   // tests: called on the worker at every step of a job
    // The progress page at this step (the worker's calls come here; the design pictures too).
    void show_progress(app::Str stage, size_t done, size_t total);

private:
    struct Read;   // what a source gave; a job makes a new one and nothing changes it afterwards
    using Done = std::function<void()>;   // puts a job's result into the window, on the UI thread
    void run(std::function<Done(const Progress&)> job, bool show_pages);
    void finished(const Done&, const std::wstring& failed);
    bool refused_as_network(const std::filesystem::path& picked);   // says so on the page it was picked on, before any file call
    void read(std::filesystem::path from, bool xmp);
    void fill_found();                       // page 1 from read_
    void refresh();                          // the reason line and what can be pressed
    void wrap(QLabel*, const QString&);      // the text in as many lines as the window's width gives it
    void fit_to_page();

    std::filesystem::path documents_;
    std::shared_ptr<const Read> read_;
    std::filesystem::path target_;
    std::optional<app::Str> refusal_;   // why target_ cannot be used
    Report report_;
    std::wstring failed_;               // why the last job failed

    QThread* thread_ = nullptr;
    std::atomic<bool> stop_{false};
    bool closing_ = false;
    int back_ = 0;                      // the page a job that shows the progress page started from
    std::mutex progress_mutex_;
    struct { app::Str stage{}; size_t done = 0, total = 0; } progress_;
    std::atomic<bool> progress_posted_{false};

    QStackedWidget* pages_ = nullptr;
    // page 0
    QPushButton* choose_lrcat_ = nullptr;
    QPushButton* choose_xmp_ = nullptr;
    QLabel* failed0_ = nullptr;
    // page 1
    QLabel* found_ = nullptr;
    QLabel* from_ = nullptr;
    QScrollArea* roots_ = nullptr;
    QLabel* none_ = nullptr;
    QLabel* left_out_ = nullptr;
    QLabel* network_ = nullptr;
    QLabel* missing_ = nullptr;
    QLabel* dest_ = nullptr;
    QPushButton* choose_dest_ = nullptr;
    QLabel* problem_ = nullptr;
    QPushButton* convert_ = nullptr;
    // page 2
    QLabel* stage_ = nullptr;
    QLabel* count_ = nullptr;
    QProgressBar* bar_ = nullptr;
    // page 3
    QLabel* open_path_ = nullptr;
    QLabel* summary_ = nullptr;
    QPlainTextEdit* losses_ = nullptr;
};

}  // namespace otaru::convert
