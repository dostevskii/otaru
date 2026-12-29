#include "app/library_worker.hpp"

#include <QMetaObject>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>

namespace otaru::app {

namespace {

// What the worker thread and the posted answers share; the answers can outlive the LibraryWorker.
struct State {
    std::atomic<bool> busy{false};
    std::atomic<size_t> done{0}, total{0};
};

struct Job {
    LibraryOp op;
    RecordAccess access;
    size_t total = 0;
    std::function<void(GroupResult)> done;
    QObject* ctx = nullptr;
};

}  // namespace

struct LibraryWorker::Impl : QThread {
    std::shared_ptr<State> state = std::make_shared<State>();
    std::mutex mu;
    std::condition_variable cv;
    std::optional<Job> job;
    bool stop = false;

    void run() override {
        for (;;) {
            Job j;
            {
                std::unique_lock lk(mu);
                cv.wait(lk, [&] { return job || stop; });
                if (!job) return;   // stop, and nothing left to run
                j = std::move(*job);
                job.reset();
            }
            execute(std::move(j));
        }
    }

    void execute(Job j) {
        GroupResult r;
        try {
            RecordAccess counted{[this, load = std::move(j.access.load)](const PhotoRef& p) {
                                     state->done.fetch_add(1, std::memory_order_relaxed);   // one read per photo
                                     return load(p);
                                 },
                                 std::move(j.access.save)};
            r = j.op(counted);
        } catch (...) {   // an op that threw did not finish: every photo of it is skipped
            r = {};
            r.skipped = j.total;
        }
        QMetaObject::invokeMethod(
            j.ctx, [st = state, done = std::move(j.done), r = std::move(r)] {
                struct Idle {   // busy ends also when done throws
                    State& s;
                    ~Idle() { s.busy = false; }
                } idle{*st};
                done(r);
            },
            Qt::QueuedConnection);
    }
};

LibraryWorker::LibraryWorker() : impl_(std::make_unique<Impl>()) { impl_->start(); }

LibraryWorker::~LibraryWorker() {
    {
        const std::lock_guard lk(impl_->mu);
        impl_->stop = true;
    }
    impl_->cv.notify_all();
    impl_->wait();
}

void LibraryWorker::submit(LibraryOp op, RecordAccess access, size_t total, std::function<void(GroupResult)> done, QObject* ctx) {
    if (!ctx) throw std::invalid_argument("LibraryWorker::submit: no ctx");
    if (impl_->state->busy.exchange(true)) throw std::logic_error("LibraryWorker::submit: an op is running");
    impl_->state->done = 0;
    impl_->state->total = total;
    {
        const std::lock_guard lk(impl_->mu);
        impl_->job = Job{std::move(op), std::move(access), total, std::move(done), ctx};
    }
    impl_->cv.notify_all();
}

bool LibraryWorker::busy() const { return impl_->state->busy.load(); }

std::pair<size_t, size_t> LibraryWorker::progress() const {
    return {impl_->state->done.load(std::memory_order_relaxed), impl_->state->total.load(std::memory_order_relaxed)};
}

void run_library_op(LibraryWorker& worker, LibraryRun run, std::function<void(GroupResult)> done, QObject* ctx) {
    if (run.targets.size() <= LibraryWorker::kInlineMax) {   // small: as before the worker was, no event-loop turn added
        RecordAccess ui = run.ui;
        done(run.make(run.targets)(ui));
        return;
    }
    GroupResult first;
    std::vector<PhotoRef> rest = run.targets;
    if (run.open) {
        const auto it = std::find(rest.begin(), rest.end(), *run.open);
        if (it != rest.end()) {
            rest.erase(it);
            RecordAccess ui = run.ui;
            first = run.make({*run.open})(ui);
        }
    }
    if (rest.empty()) return done(first);
    const size_t n = rest.size();
    worker.submit(
        run.make(rest), run.other, n,
        [first = std::move(first), done = std::move(done)](GroupResult r) {
            r.changed += first.changed;
            r.skipped += first.skipped;
            r.unchanged += first.unchanged;
            r.photos.insert(r.photos.begin(), first.photos.begin(), first.photos.end());   // the open photo came first
            done(std::move(r));
        },
        ctx);
}

}  // namespace otaru::app
