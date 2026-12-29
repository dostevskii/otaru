#pragma once
// The library worker (plan 14b task 4, P14b-R7): a library op over more than kInlineMax photos (a paste to a selection, the
// undo or redo of a big group) runs on this thread, so the window keeps drawing while the records are read and queued for
// writing. One op at a time; the caller (MainWindow) refuses record-changing input while busy() and shows progress(). The
// worker never calls the UI: its answer is posted to `ctx`'s thread. Qt Core only.
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QObject>

#include "app/library_steps.hpp"

namespace otaru::app {

class LibraryWorker {
public:
    static constexpr size_t kInlineMax = 64;   // P14b-R7: a group of this many photos or fewer runs on the UI thread

    LibraryWorker();    // starts its thread
    ~LibraryWorker();   // waits for the running op (no cancel); its answer, if posted, is still delivered to its ctx

    // UI thread. Runs op(access) on the worker thread; `total` is the photos it will go through (progress()'s second number).
    // done(result) is posted back to `ctx`'s thread (Qt::QueuedConnection) and runs once; busy() stays true until it has run.
    // std::logic_error when an op is queued or running already: the caller asks busy() first.
    void submit(LibraryOp op, RecordAccess access, size_t total, std::function<void(GroupResult)> done, QObject* ctx);
    bool busy() const;                           // an op is queued, running, or its done not yet run
    std::pair<size_t, size_t> progress() const;  // (photos done, total): the photos whose record the op has read so far

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The guard every input that changes a record starts with (P14b-R7): true = refuse it (MainWindow::reject_while_busy says Busy).
inline bool library_busy_guard(const LibraryWorker& worker) { return worker.busy(); }

// The one place that decides where an op runs. `make(photos)` is the op over those photos.
//  - targets.size() <= kInlineMax: make(targets) runs now, on this thread, over `ui`; done(result) is called now.
//  - more: the open photo (when it is one of the targets) runs now over `ui` (it is the window's own History: UI thread
//    only), the others on the worker over `other` (which must be safe off the UI thread); done(sum of both) is posted to ctx.
struct LibraryRun {
    std::vector<PhotoRef> targets;
    std::optional<PhotoRef> open;
    std::function<LibraryOp(const std::vector<PhotoRef>&)> make;
    RecordAccess ui, other;
};
void run_library_op(LibraryWorker& worker, LibraryRun run, std::function<void(GroupResult)> done, QObject* ctx);

}  // namespace otaru::app
