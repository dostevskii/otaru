#pragma once
// The Find Missing Photos window (plan 28 task 4, R9): one folder to search (Windows' own folder window; never DontUseNativeDialog), [Include Subfolders],
// the summary of what was found, the help line, the reason line, the cap note (R4), [Cancel] [Relink N]. The look is plan 27's ImportDialog (520 px,
// its tokens, row height, gap and name column). The scan (scan_photos) and the pairing (plan_relink, which reads the headers) run on threads of the
// window's own, joined by a call on the window's thread (candidates_of reads the catalog's records, which the window thread owns); a new pick or a
// Cancel drops the old run by its generation number. The window changes nothing: Relink accepts it and its owner (MainWindow) runs the relink from
// plan(). Photo files are only listed and their headers read.
#include <QDialog>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/relink.hpp"

class QCheckBox;
class QLabel;
class QPushButton;
class QThread;

namespace otaru::app {

class RelinkDialog : public QDialog {
public:
    // targets: the missing photos to look for (R9), with their index entries. start: the folder the folder window opens first. reader: R5's header reader
    // (the window's relink_reader()). candidates_of: turns the scanned files into candidates (the window marks in_catalog / untouched, R7); called on the
    // window's thread.
    RelinkDialog(QWidget* parent, std::vector<MissingPhoto> targets, std::filesystem::path start, HeaderReader reader,
                 std::function<std::vector<RelinkCandidate>(const std::vector<PhotoRef>&)> candidates_of);
    ~RelinkDialog() override;   // stops the run and joins its threads

    void choose_folder();   // asks ask_folder; a non-empty answer replaces the folder and scans again
    // The app: QFileDialog::getExistingDirectory(this, title, start). Tests: a fake (the OS dialog is never shown in a test).
    std::function<std::optional<std::filesystem::path>(const std::filesystem::path& start)> ask_folder;
    void set_folder(const std::filesystem::path&);   // scan_photos + plan_relink on a thread (an older run dropped by its generation)
    void set_subfolders(bool);                       // scans again
    bool busy() const { return busy_; }              // scanning or pairing
    void cancel();                                   // a run going: stops it (the window stays, the reason text says so); else reject()
    void reject() override;                          // Esc and the close box: cancel()
    const std::optional<RelinkPlan>& plan() const { return plan_; }
    bool capped() const { return capped_; }          // the scan stopped at max_entries
    std::wstring problem() const;                    // R9's reason text, "" when Relink may start
    std::wstring summary() const;                    // R9's summary line
    size_t max_entries = kRelinkScanMax;             // tests: a small cap

private:
    void run();       // a new scan + pairing on threads; the old run is told to stop and its answer dropped
    void refresh();   // every text and enabled state from the model
    void fit();       // the window is as high as its rows

    std::vector<MissingPhoto> targets_;
    std::filesystem::path start_, folder_;
    HeaderReader reader_;
    std::function<std::vector<RelinkCandidate>(const std::vector<PhotoRef>&)> candidates_of_;
    bool subfolders_on_ = true;

    int gen_ = 0;
    bool busy_ = false;
    bool stopped_ = false;   // Cancel stopped the run: the reason line says so
    bool capped_ = false;
    std::optional<RelinkPlan> plan_;
    std::shared_ptr<std::atomic<bool>> stop_;
    std::vector<QThread*> threads_;

    QLabel* folder_label_ = nullptr;
    QPushButton* choose_ = nullptr;
    QCheckBox* subfolders_ = nullptr;
    QLabel* summary_ = nullptr;
    QLabel* help_ = nullptr;
    QLabel* problem_ = nullptr;
    QLabel* cap_ = nullptr;
    QPushButton* relink_ = nullptr;
    bool filling_ = false;
};

}  // namespace otaru::app
