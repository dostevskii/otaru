#include "app/batch_run.hpp"

#include <omp.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include <QThread>

#include "app/auto_exposure.hpp"
#include "app/export_meta.hpp"
#include "app/export_write.hpp"
#include "app/info.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "engine/geometry.hpp"
#include "engine/paths.hpp"

namespace otaru::app {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct BatchRun::State {
    // Fixed, but for `items`: the first decoder decides their names before `decided` is set
    std::vector<BatchItem> items;
    const ExportSettings es;
    const ExportWatermark watermark;
    const std::shared_ptr<const WatermarkPng> watermark_png;
    const OutputGamut gamut;
    const Baked& baked;
    const BatchHooks hooks;
    const unsigned cores = hooks.cores ? hooks.cores : std::thread::hardware_concurrency();
    const int decoders = batch_decoders(cores), writers = batch_writers(es.format, decoders);
    RunNames names;
    const Clock::time_point start = Clock::now();

    enum class End { Open, Written, Skipped, Failed };   // Open at the end of the run: not done
    struct Slot {
        End end = End::Open;
        std::wstring why;   // Failed
        fs::path path;      // Written
    };
    struct ToWrite {
        std::shared_ptr<Ticket> ticket;
        ExportPixels px;
        ExportMetaOut meta;
    };

    // One lock. Held for bookkeeping alone: no decode, render, write or hook (memory apart), and no last reference to a ticket let go
    std::mutex mu;
    std::condition_variable cv;
    std::vector<Slot> ends;                  // as items
    std::optional<BatchStop> stop;           // the first reason wins
    bool decided = false;
    size_t next = 0;                         // the next photo a decoder takes
    uint64_t turns = 0, turn = 0;            // photos taken, photos admitted: admission is in run order, so that a large one is never passed by for ever
    int decoding = decoders, writing = writers;   // workers not ended
    bool dropped = false;                    // hooks.drop is called or being called
    uint64_t held_bytes = 0, peak_bytes = 0;
    // batch_gpu_bytes of the largest photo admitted, and of the largest answered: the run's pipeline has taken that much of the commit limit already
    uint64_t gpu_admitted = 0, gpu_answered = 0;
    int held = 0;                            // tickets alive
    std::deque<ToWrite> to_write;
    size_t done = 0, at_once = 0;            // photos not Open; those of them that cost nothing (skipped or failed before the first decode)
    fs::path file;
    BusyClock busy{start};
    std::optional<BatchResult> result;

    State(std::vector<BatchItem> v, const ExportSettings& settings, const ExportWatermark& wm, std::shared_ptr<const WatermarkPng> png, OutputGamut g,
          const Baked& b, std::function<bool(const fs::path&)> is_original, BatchHooks h)
        : items(std::move(v)), es(settings), watermark(wm), watermark_png(std::move(png)), gamut(g), baked(b), hooks(std::move(h)),
          names(std::move(is_original)), ends(items.size()) {}

    bool stopping() {
        const std::lock_guard lk(mu);
        return stop.has_value();
    }
    void stop_for(BatchStop why) {
        const std::lock_guard lk(mu);
        if (!stop && !result) stop = why;
        cv.notify_all();
    }
    void settle(size_t i, End end, std::wstring why = {}, fs::path path = {}) {   // once: the first end stays
        const std::lock_guard lk(mu);
        if (ends[i].end != End::Open) return;
        ends[i] = {end, std::move(why), std::move(path)};
        ++done;
    }
    bool admits(uint64_t charge, uint64_t gpu) const {   // mu held
        const uint64_t most = std::max(gpu_admitted, gpu);
        return batch_admits(held_bytes, held, charge, decoders + 1 + writers,
                            batch_memory_room(hooks.memory ? hooks.memory() : pc_memory(), most - std::min(most, gpu_answered)));
    }
    // R14: a file that could not be made; less than `needed` free there: the photos after it would fail too
    void write_failed(size_t i, std::wstring why, const fs::path& folder, uint64_t needed = kDiskFullBytes) {
        settle(i, End::Failed, std::move(why));
        if (free_at(folder) < needed) stop_for(BatchStop::DiskFull);
    }
    uint64_t free_at(const fs::path& folder) const {
        if (hooks.free_space) return hooks.free_space(folder);
        return free_bytes(folder).value_or(std::numeric_limits<uint64_t>::max());
    }

    void decode_loop(const std::shared_ptr<State>& self, bool first);
    void decide();
    void send(const std::shared_ptr<Ticket>& t);
    void deliver(std::shared_ptr<Ticket> t, ExportPixels&& px, ExportMetaOut&& meta, const std::wstring& error);
    void write_loop();
    void write(ToWrite& w);
    void finish();
};

namespace {
std::wstring error_text(const char* what) { return std::wstring(tr(Str::ErrorExport)) + widen(what); }

// The calling thread's OpenMP regions (LibRaw's) on n threads, no other thread's. libgomp starts its workers at normal priority, whatever their
// starter's, and keeps them for that thread's next regions of the same n: lowered here, they stay so through the decode
void use_threads(int n) {
    omp_set_num_threads(n);
    if (n == 1) return;
#pragma omp parallel
    lowest_thread_priority();
}

// R10's charge of a w x h decode rendered with s; too large a file: nullopt
std::optional<uint64_t> charge_of(int w, int h, const RenderSettings& s, const ExportSettings& es) {
    const PxSize r = geometry_size(w, h, s.geometry);
    const std::pair<int, int> out = framed_export_size(r.w, r.h, es.resize, s.marks.border, s.film).file;
    if (!export_size_allowed(r.w, r.h, out)) return std::nullopt;
    return batch_charge(w, h, r, out);
}
}  // namespace

uint64_t disk_full_bytes(const ExportSettings& es, int w, int h) {
    return es.format == ImageFormat::Jpeg ? kDiskFullBytes : std::max(kDiskFullBytes, uint64_t(w) * uint64_t(h) * 3 * uint64_t(file_bits(es) / 8));
}

int batch_decode_threads(bool xtrans, unsigned hardware_threads) { return xtrans ? std::clamp(int(hardware_threads / 4), 1, 8) : 1; }

// Why: libstdc++'s create_directories crashes on a folder that ends in "." or ".." when another decoder makes it at the same moment. A share path
// is no absolute one there, and lexically_normal would eat one of its two first "\"
fs::path plain_folder(const fs::path& folder) {
    if (folder.is_absolute()) return folder.lexically_normal();
    return L"\\" + wide(fs::path(wide(folder).substr(1)).lexically_normal().make_preferred());
}

// A photo in flight and its charge. Held by the decoder, then by Job::batch_done, then by the write; the last one gone gives the charge back.
struct BatchRun::Ticket {
    const std::shared_ptr<State> s;
    const size_t slot;
    const uint64_t gpu;   // batch_gpu_bytes
    uint64_t charge = 0;

    Ticket(std::shared_ptr<State> state, size_t i, uint64_t bytes, uint64_t gpu_bytes) : s(std::move(state)), slot(i), gpu(gpu_bytes) {   // State::mu held
        ++s->held;
        s->gpu_admitted = std::max(s->gpu_admitted, gpu);
        raise(bytes);
    }
    void raise(uint64_t bytes) {   // State::mu held
        if (bytes <= charge) return;
        s->held_bytes += bytes - charge;
        charge = bytes;
        s->peak_bytes = std::max(s->peak_bytes, s->held_bytes);
    }
    ~Ticket() {
        const std::lock_guard lk(s->mu);
        s->held_bytes -= charge;
        --s->held;
        // its job was destroyed unrun and nobody asked for it: the GPU thread has ended (or never started); no later photo would be answered
        if (s->ends[slot].end == State::End::Open && !s->stop) s->stop = BatchStop::GpuEnded;
        s->cv.notify_all();
    }
    Ticket(const Ticket&) = delete;
    Ticket& operator=(const Ticket&) = delete;
};

void BatchRun::State::decide() {
    for (size_t i = 0; i < items.size() && !stopping(); ++i) {
        if (decide_name(items[i], names)) settle(i, End::Skipped);
        else if (!items[i].failed.empty()) settle(i, End::Failed, items[i].failed);
    }
}

void BatchRun::State::decode_loop(const std::shared_ptr<State>& self, bool first) {
    const raw::ComApartment com;
    if (first) decide();
    std::unique_lock lk(mu);
    if (first) {
        decided = true;
        at_once = done;
        cv.notify_all();
    }
    cv.wait(lk, [&] { return decided; });
    for (;;) {
        while (next < items.size() && ends[next].end != End::Open) ++next;
        if (stop || next == items.size()) return;
        const size_t i = next++;
        const uint64_t mine = turns++;
        const BatchItem& item = items[i];
        file = item.photo.path;
        lk.unlock();
        std::optional<uint64_t> charge;
        uint64_t gpu = 0;
        int threads = 1;   // R11: LibRaw starts no workers
        std::wstring why;
        try {
            const raw::RawInfo info = hooks.info ? hooks.info(item.photo) : raw::read_info(item.photo.path);
            charge = charge_of(info.width, info.height, item.settings, es);
            const PxSize r = geometry_size(info.width, info.height, item.settings.geometry);
            gpu = batch_gpu_bytes(uint64_t(r.w) * uint64_t(r.h), item.settings);
            threads = batch_decode_threads(info.xtrans, cores);
            if (!charge) why = tr(Str::ErrorExportTooLarge);
        } catch (const std::exception& e) {
            why = error_text(e.what());
        }
        lk.lock();
        cv.wait(lk, [&] { return stop || (turn == mine && (!charge || admits(*charge, gpu))); });
        if (stop) return;
        std::shared_ptr<Ticket> t;
        if (charge) t = std::make_shared<Ticket>(self, i, *charge, gpu);
        ++turn;
        cv.notify_all();
        lk.unlock();
        if (t) {
            try {
                use_threads(threads);
                send(t);
            } catch (const std::exception& e) {
                settle(i, End::Failed, error_text(e.what()));
            }
            t.reset();
        } else {
            settle(i, End::Failed, std::move(why));
        }
        lk.lock();
    }
}

// Decodes t's photo and posts its Batch job
void BatchRun::State::send(const std::shared_ptr<Ticket>& t) {
    const size_t i = t->slot;
    const BatchItem& item = items[i];
    std::error_code ec;
    fs::create_directories(plain_folder(item.path.parent_path()), ec);   // before the decode: a folder that cannot be made costs no render
    if (ec) return write_failed(i, error_text(ec.message().c_str()), item.path.parent_path());
    std::shared_ptr<const LoadedPhoto> photo;
    if (hooks.decode) {
        photo = hooks.decode(item.photo);
    } else {
        auto p = std::make_shared<LoadedPhoto>();
        p->path = item.photo.path;
        p->image = raw::decode_as_shot(item.photo.path);
        photo = std::move(p);
    }
    const raw::LinearImage& img = photo->image;
    {
        const std::lock_guard lk(mu);
        if (stop) return;
        // a header can say less than the decode gives (a camera whose pixels are not square)
        if (const auto real = charge_of(img.width, img.height, item.settings, es)) t->raise(*real);
    }
    Job j;
    j.kind = JobKind::Batch;
    j.settings = item.settings;
    if (item.meter)   // as the photo's open would (the loader); for this file alone, never saved
        j.settings.ae_ev = meter_ae(ae_preview_of(img, baked.aces_to_prophoto, j.settings.lens, 1), j.settings.film, j.settings.camera_filter, baked, data_dir());
    j.export_space = file_space(es);
    j.resize = es.resize;
    j.keep_grain = es.keep_grain;
    j.gamut = gamut;
    const ExifSummary exif = exif_summary(img.exif);
    const MarksInputs marks = marks_inputs(exif.taken, j.settings);
    j.stamp_text = marks.stamp_text;
    RenderSettings written = j.settings;   // as the single export: the settings in the file's colour space
    written.output_space = std::string(colour_name(render_space(j.export_space)));
    ExportMetaOut meta = export_metadata(es, img.exif, img.held, item.metadata, written, exif);
    j.photo = std::move(photo);
    j.batch_done = [t = t, meta = std::move(meta)](ExportPixels&& px, const std::wstring& error) mutable {
        if (!t) return;
        State& s = *t->s;   // t goes with the call: a job that is destroyed late holds no charge
        s.deliver(std::move(t), std::move(px), std::move(meta), error);
    };
    hooks.post(std::move(j));
}

// The GPU thread's answer
void BatchRun::State::deliver(std::shared_ptr<Ticket> t, ExportPixels&& px, ExportMetaOut&& meta, const std::wstring& error) {
    {
        const std::lock_guard lk(mu);   // its ticket's end wakes the decoders
        gpu_answered = std::max(gpu_answered, t->gpu);
    }
    if (!error.empty()) return settle(t->slot, End::Failed, error);
    const size_t i = t->slot;
    ToWrite w{std::move(t), std::move(px), std::move(meta)};   // outlives the lock and the catch: the ticket's end takes the lock
    try {
        const std::lock_guard lk(mu);
        if (!stop) to_write.push_back(std::move(w));
        cv.notify_all();
    } catch (const std::exception& e) {   // no memory for the queue's entry
        settle(i, End::Failed, error_text(e.what()));
    }
}

void BatchRun::State::write_loop() {
    const raw::ComApartment com;
    std::unique_lock lk(mu);
    for (;;) {
        const auto may_drop = [&] { return !decoding && !dropped && (stop || !held); };
        cv.wait(lk, [&] { return !to_write.empty() || may_drop() || (!decoding && !held); });
        if (!to_write.empty()) {
            {
                ToWrite w = std::move(to_write.front());
                to_write.pop_front();
                lk.unlock();
                try {
                    write(w);
                } catch (const std::exception& e) {   // no memory for its callbacks, or a hook's
                    settle(w.ticket->slot, End::Failed, error_text(e.what()));
                }
            }
            lk.lock();
        } else if (may_drop()) {   // nobody posts any more: the waiting jobs go (a cancel), and the run's pipeline (always)
            dropped = true;
            lk.unlock();
            hooks.drop();
            lk.lock();
        } else {
            return;
        }
    }
}

void BatchRun::State::write(ToWrite& p) {
    if (stopping()) return;
    const size_t i = p.ticket->slot;
    const BatchItem& item = items[i];
    ExportDone done;
    done.path = item.path;
    done.gamut = gamut;
    const auto [w2, h2] = p.px.sized ? finished_size(p.px.w, p.px.h, es.resize, p.px.border, p.px.film)   // as write_export
                                     : framed_export_size(p.px.w, p.px.h, es.resize, p.px.border, p.px.film).file;
    const uint64_t needed = disk_full_bytes(es, w2, h2);
    ExportWrite w;
    w.px = std::move(p.px);
    w.settings = es;
    w.meta = std::move(p.meta);
    w.watermark = watermark, w.watermark_png = watermark_png;
    w.target = [&](const fs::path& at) { return names.reclaim(at, item.decided); };
    bool refused = false;   // the last answer: a photo of the library is there
    w.is_original = [&](const fs::path& at) { return refused = names.is_original(at); };
    w.cancelled = [this] { return stopping(); };
    write_export(std::move(w), baked, done);
    if (done.cancelled) return;
    if (done.skipped) return settle(i, End::Skipped);
    if (!done.error.empty() && refused) return settle(i, End::Failed, done.error);
    if (!done.error.empty()) return write_failed(i, done.error, done.path.parent_path(), needed);
    settle(i, End::Written, {}, done.path);
    if (hooks.on_written) hooks.on_written(done.path);
}

// The last writer's end: every photo's work is over
void BatchRun::State::finish() {
    {
        const std::lock_guard lk(mu);
        BatchResult r;
        r.total = items.size();
        for (size_t i = 0; i < ends.size(); ++i) {
            const Slot& s = ends[i];
            r.files.push_back(s.path);
            if (s.end == End::Open) ++r.not_done;
            else if (s.end == End::Skipped) ++r.skipped;
            else if (s.end == End::Failed) r.failed.push_back({items[i].photo, s.why});
            else if (++r.written == 1) r.first = s.path;
        }
        r.stop = stop.value_or(BatchStop::Finished);
        if (r.stop == BatchStop::Cancelled && !r.not_done) r.stop = BatchStop::Finished;
        r.ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        result = std::move(r);
    }
    if (hooks.on_done) hooks.on_done();
}

BatchRun::BatchRun(std::vector<BatchItem> items, const ExportSettings& es, const ExportWatermark& watermark, std::shared_ptr<const WatermarkPng> watermark_png,
                   OutputGamut gamut, const Baked& baked, std::function<bool(const fs::path&)> is_original, BatchHooks hooks)
    : s_(std::make_shared<State>(std::move(items), es, watermark, std::move(watermark_png), gamut, baked, std::move(is_original), std::move(hooks))) {
    // Nothing leaves a lambda Qt calls. A throw that reached here (no memory for a ticket) ends that worker and the run
    const auto add = [this](auto body) {
        threads_.emplace_back(QThread::create([s = s_, body] {
            try {
                body(s);
            } catch (...) {
                s->stop_for(BatchStop::Cancelled);
            }
        }));
    };
    for (int i = 0; i < s_->decoders; ++i)
        add([first = i == 0](const std::shared_ptr<State>& s) {
            struct End {
                State& s;
                ~End() {
                    // This thread's OpenMP workers end here: they would outlive a QThread for ever. Not on a Mac: LLVM's OpenMP hands them to the
                    // next thread that asks, and this call would end the whole of it under the other decoders.
                    if (!kMac) omp_pause_resource_all(omp_pause_hard);
                    const std::lock_guard lk(s.mu);
                    if (!s.decided && !s.stop) s.stop = BatchStop::Cancelled;   // the first one threw while deciding: nothing is written under a
                    s.decided = true;                                           // name that was not claimed, and the others do not wait for it
                    --s.decoding;
                    s.cv.notify_all();
                }
            } end{*s};
            s->decode_loop(s, first);
        });
    for (int i = 0; i < s_->writers; ++i)
        add([](const std::shared_ptr<State>& s) {
            for (bool ended = false; !ended;) {   // a throw (the drop hook's, no memory) stops the run; what is queued is still taken out and let go
                try {
                    s->write_loop();
                    ended = true;
                } catch (...) {
                    s->stop_for(BatchStop::Cancelled);
                }
            }
            bool last;
            {
                const std::lock_guard lk(s->mu);
                last = --s->writing == 0;
            }
            if (last) s->finish();
        });
    for (const auto& t : threads_) t->start(QThread::LowestPriority);
}

BatchRun::~BatchRun() {
    cancel();
    for (const auto& t : threads_) t->wait();
}

void BatchRun::cancel() { s_->stop_for(BatchStop::Cancelled); }

BatchProgress BatchRun::progress() const {
    const bool editing = s_->hooks.editing && s_->hooks.editing();
    const std::lock_guard lk(s_->mu);
    s_->busy.sample(Clock::now(), editing);
    BatchProgress p;
    p.done = s_->done, p.total = s_->items.size();
    p.file = s_->file;
    p.waiting = editing && !s_->result;
    p.seconds_left = batch_seconds_left(s_->done - s_->at_once, s_->items.size() - s_->at_once, s_->busy.seconds());
    return p;
}

std::optional<BatchResult> BatchRun::result() const {
    const std::lock_guard lk(s_->mu);
    return s_->result;
}

uint64_t BatchRun::peak_charge() const {
    const std::lock_guard lk(s_->mu);
    return s_->peak_bytes;
}

}  // namespace otaru::app
