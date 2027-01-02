#pragma once
// Plan 31 task 4 (R13, R15): the small window of an export of many photos - first the run (bar, "12 / 340", the file, the time left, [Cancel]), then its
// summary ("Exported 335 · Skipped 3 · Failed 2", the failures, [Show in Explorer] [Close]). Its modality is MainWindow's (plan 31 task 7: window modal to
// the main window until the summary, unless the export is in the background; offer_background adds [Run in Background] to that window). Object names:
// run_title, run_file, run_bar, run_status, run_counts, run_failures, run_background, run_cancel, run_reveal, run_close. One run each: MainWindow makes a
// new one.
#include <QDialog>
#include <QString>

#include <cstddef>
#include <functional>
#include <optional>

#include "app/batch_run.hpp"
#include "app/strings.hpp"

class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;

namespace otaru::app {

// "About 2 min left" (minutes rounded up), "Less than a minute left" under 60 s; empty while not known
QString export_time_text(std::optional<double> seconds_left);
Str export_stop_text(BatchStop stop);   // the summary's heading
QString export_counts_text(const BatchResult& r);   // "Exported 9 · Skipped 2 · Failed 1"
// The window closes by itself at the end (owner 2026-12-25) unless there is something to read: failed photos, a full disk, a lost GPU
bool export_window_stays(const BatchResult& r);

class ExportProgress : public QDialog {
public:
    explicit ExportProgress(QWidget* parent);
    // [Run in Background]: on once photos are being made, also while the run stops (a write to a dead network can hold that up); pressed once, then gone
    void offer_background();
    void show_preparing(size_t done, size_t total);
    void show_progress(const BatchProgress&);
    void show_stopping();                    // kept through the run's last progress
    void show_result(const BatchResult&);
    std::function<void()> on_cancel;         // Cancel, Esc and the close box while running: once
    std::function<void()> on_reveal;
    std::function<void()> on_background;     // [Run in Background]
    std::function<void()> on_close;          // if set: the close box and Alt+F4 while running call it instead of cancelling (a window that blocks the app)
    void reject() override;                  // Esc: cancel while running, close at the summary

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    void cancel();
    bool running_ = true, stopping_ = false;
    QLabel *title_ = nullptr, *file_ = nullptr, *status_ = nullptr, *counts_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QListWidget* failures_ = nullptr;
    QPushButton *background_ = nullptr, *cancel_ = nullptr, *reveal_ = nullptr, *close_ = nullptr;
};

}  // namespace otaru::app
