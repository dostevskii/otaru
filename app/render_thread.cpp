#include "app/render_thread.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

#include "app/cards.hpp"
#include "app/ends.hpp"
#include "app/export_batch.hpp"
#include "app/export_meta.hpp"
#include "app/export_ui.hpp"
#include "app/guides.hpp"
#include "app/info.hpp"
#include "app/marks.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "app/thumbs.hpp"
#include "app/view.hpp"
#include "display/canvas.hpp"
#include "display/presenter.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/geometry.hpp"
#include "engine/lut_bake.hpp"
#include "engine/mask_planes.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "raw/image_meta.hpp"
#include "engine/white_balance.hpp"
#include "export/image_writer.hpp"

namespace otaru::app {

namespace {
using Clock = std::chrono::steady_clock;

double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// canvas.comp compares a channel's code with 255 * end -+ 0.5 (display/canvas.hpp); that is the scopes' margin
static_assert(kClipNear == 0.5f);

// P20-R9: a lens Drag frame resamples lens_src_ at 1 / kLensDragScale of the preview's long side. 1 since 2026-12-29 (owner: quality before
// drag speed): about 62 ms a frame at 3000 x 2001 (20 ms at a half). The Release is exact (render_full on the full input).
inline constexpr int kLensDragScale = 1;

// P21-R12: a warp Drag's geometry g against the full input's f: the same, or (transform.constrain: constrain_crop moves the crop box with every
// Drag frame) the same turn, mirror and angle with another box
bool warp_geometry_ok(const Geometry& f, const Geometry& g, const Transform& t) {
    return f == g || (t.constrain && f.turn == g.turn && f.mirror == g.mirror && f.angle == g.angle);
}

// Plan 15c task 3: a reduced picture r of a photo whose full long side is source_long_side, through g, into p (the thumbnails' route for
// a photo that is not the screen's input); the pixel size to render with (0: g is the identity, p's own).
// Plan 20 task 4 (P20-R4): through the lens too: r.lens at the amounts `lens`, at r's size (the profile is normalised, so it holds at any
// size), and the geometry in one apply_lens_geometry when a lens map is made, else exactly as before. The size rules are the same: the
// corrected frame is the film's frame (a lens with the identity geometry keeps r's size and renders with p's own pixel size).
// Plan 20 task 5b (P20-R9): scale > 1 (a lens Drag frame) resamples r onto the frame r / scale (the map and g made for that size: the same
// meaning, the profile is normalised) without reducing r first (apply_lens_geometry_from); with no lens map r keeps its own size.
// Plan 21 (P21-R3, R12): through the transform t too, in the same resample (a null map is no lens: warp_acts is "map || t.acts()").
double set_reduced_through(Pipeline& p, const raw::LinearImage& r, int source_long_side, const Geometry& g, const LensCorrection& lens,
                           const Transform& t, double film_format_mm, int scale = 1) {
    const int fw = std::max(1, r.width / scale), fh = std::max(1, r.height / scale);
    const std::optional<LensMap> map = lens_map(r.lens, lens, fw, fh);
    const bool warp = map || t.acts();
    const LensMap* m = map ? &*map : nullptr;
    const int w = warp ? fw : r.width, h = warp ? fh : r.height;   // the frame the output is made on
    const auto lens_warp = [&] {
        return w == r.width && h == r.height ? apply_lens_geometry(Samples<float>{r.rgb}, r.width, r.height, m, g, t)
                                             : apply_lens_geometry_from(Samples<float>{r.rgb}, r.width, r.height, w, h, m, g, t);
    };
    if (g.identity()) {
        if (!warp) p.set_input_reduced(r.rgb, r.width, r.height, r.as_shot_xy, source_long_side, r.toned);
        else p.set_input_reduced(lens_warp(), w, h, r.as_shot_xy, source_long_side, r.toned);
        return 0;
    }
    // the full photo's size, from the reduced one's shape: the long side given, the short side by the ratio
    const bool wide = r.width >= r.height;
    const int rs = std::min(r.width, r.height), rl = std::max(r.width, r.height);
    const int fs = std::max(1, int(std::lround(double(source_long_side) * rs / rl)));
    const PxSize crop = geometry_size(wide ? source_long_side : fs, wide ? fs : source_long_side, g);
    const PxSize o = geometry_size(w, h, g);
    const int crop_long = std::max(crop.w, crop.h);
    p.set_input_reduced(warp ? lens_warp() : apply_geometry<float>(r.rgb, r.width, r.height, 3, g), o.w, o.h, r.as_shot_xy, crop_long, r.toned);
    return geometry_pixel_size_um(film_format_mm, source_long_side, crop_long, std::max(o.w, o.h));
}

// Plan 20 final suites: a reduced picture of reduce_aces_warped (the lens and the geometry in its pixels, route A's order) into p: no lens and
// no geometry again, only the sizes: source long side = the corrected frame's, as set_input_downscaled(full) gives; the pixel size as px_for.
// The caller's settings must be the ones it was made through (the key of a cache holding it has them): a stale copy is never rendered.
double set_warped_through(Pipeline& p, const raw::LinearImage& r, const Warped& made, int source_long_side, const Geometry& g,
                          const LensCorrection& lens, const Transform& t, double film_format_mm) {
    if (!(made.geometry == g) || !(made.lens == lens) || !(made.transform == t))
        throw std::invalid_argument("set_warped_through: the picture was made through other lens amounts, another transform or another geometry");
    p.set_input_reduced(r.rgb, r.width, r.height, r.as_shot_xy, made.crop_long, r.toned);
    return g.identity() ? 0 : geometry_pixel_size_um(film_format_mm, source_long_side, made.crop_long, std::max(r.width, r.height));
}

// A photo at full size through the lens, the geometry and the transform into p (plan 31 task 2: the screen's photo into the full pipeline,
// load_inputs, and any photo of an export). plan 20 (P20-R4, P20-R6): with a lens map the lens and the geometry are one resample, made strip
// by strip into the staging buffer (set_input_fill), so the host holds no picture-sized buffer.
void input_from(Pipeline& p, const raw::LinearImage& img, const Geometry& g, const LensCorrection& lens, const Transform& t) {
    // a RAW's codes widen on the GPU (P17c-R4), a picture file's codes on the CPU strip by strip in the staging buffer (P17d-R5); through a
    // geometry every representation widens on the CPU into the bilinear's floats (P17c-R5, P17d-R3)
    // plan 21 (P21-R3, R9): the transform is in the same resample (warp_acts: a lens map or a transform that acts); without either every line
    // below is today's
    const std::optional<LensMap> map = lens_map(img.lens, lens, img.width, img.height);
    if (map || t.acts()) {
        const PxSize o = geometry_size(img.width, img.height, g);
        const LensMap* m = map ? &*map : nullptr;
        p.set_input_fill(o.w, o.h, img.as_shot_xy, [&](size_t first, size_t count, float* out) {
            raw::with_samples(img, [&](auto s) { lens_geometry_fill(s, img.width, img.height, m, g, t, first, count, out); });
        }, img.toned);
    } else if (g.identity()) {
        if (img.picture) {
            if (!raw::with_samples(img, [&](auto s) { return s.size() == size_t(img.width) * size_t(img.height) * 3; }))
                throw std::invalid_argument("input_from: the picture's codes are not width*height*3 values");
            p.set_input_fill(img.width, img.height, img.as_shot_xy, [&](size_t first, size_t count, float* out) {
                raw::with_samples(img, [&](auto s) {
                    if constexpr (!std::is_floating_point_v<typename decltype(s.px)::value_type>)
                        raw::to_aces_into(s.px, *s.picture, first, count, out, 0);
                });
            }, img.toned);
        } else if (!img.codes.empty()) p.set_input_codes(img.codes, img.width, img.height, img.as_shot_xy);
        else p.set_input(img.rgb, img.width, img.height, img.as_shot_xy, img.toned);
    } else {
        const PxSize o = geometry_size(img.width, img.height, g);
        p.set_input(raw::with_samples(img, [&](auto s) { return apply_geometry_samples(s, img.width, img.height, g); }), o.w, o.h, img.as_shot_xy, img.toned);
    }
}

// P15c-R2: the pixel size p renders with when its input is img through g (RenderThread::px_for)
double geometry_px(const Pipeline& p, const raw::LinearImage& img, const Geometry& g, double film_format_mm) {
    if (g.identity()) return 0;
    const PxSize crop = geometry_size(img.width, img.height, g);
    return geometry_pixel_size_um(film_format_mm, std::max(img.width, img.height), std::max(crop.w, crop.h), std::max(p.width(), p.height()));
}

// P16b-R21 "keep grain size": a smaller film export (w x h -> out) with the grain on is reduced just before the grain, which is drawn at the
// editing size; with the grain off (ruling T3b-R1) the writer's plain reduce
bool grain_kept(bool keep_grain, const RenderSettings& s, int w, int h, std::pair<int, int> out) {
    return keep_grain && s.has_film() && s.stochastic_effects && s.grain_active && out.first <= w && out.second <= h && out != std::pair{w, h};
}

int turn_of(const raw::LinearImage& img) { return photo_turn_of(img.width, img.height, img.flip); }

// The date and the turn of the photo img (or a reduced copy) for a picture beside the screen's: a card, a thumbnail, the split's start
void put_marks(Pipeline& p, const RenderSettings& s, const raw::LinearImage& img) {
    const MarksInputs m = resolve_marks({}, capture_text(img.exif), s, turn_of(img));
    p.set_stamp_text(m.stamp_text, m.photo_turn);
}

// Plan 31 task 2 (R7): the pixels an export's file is written from, on p, whose input and masks are the photo's: with keep_grain (grain_kept)
// at `out`'s size, else p's whole render, `held`: its output() is that render already. The one way for one photo and for many.
ExportPixels export_pixels(Pipeline& p, const RenderSettings& s, const MarksInputs& marks, std::pair<int, int> out, bool keep_grain, double px,
                           bool held) {
    if (keep_grain || !held) {
        p.set_stamp_text(marks.stamp_text, marks.photo_turn);
        p.configure(s);
    }
    ExportPixels e;
    e.sized = keep_grain;
    e.w = keep_grain ? out.first : p.width(), e.h = keep_grain ? out.second : p.height();
    e.border = s.marks.border, e.film = s.film;
    if (!keep_grain && !held) p.render_gpu(px);
    const size_t n = size_t(e.w) * size_t(e.h) * 3;
    if (out == std::pair{e.w, e.h}) {   // plan 35: room for the writer to lay the photo into its border in place
        const auto [fw, fh] = bordered_size(e.w, e.h, e.border, e.film);
        e.cap = size_t(fw) * size_t(fh) * 3;
    }
    e.rgb = std::make_unique_for_overwrite<float[]>(std::max(n, e.cap));
    if (keep_grain) p.render_reduced_grain(e.w, e.h, {e.rgb.get(), n}, px);
    else p.read_output({e.rgb.get(), n});
    return e;
}

// plan 20 task 4 (self-tests, RenderThread::set_on_full_input): the full pipeline's input read back to the host in strips of Pipeline::kStageBytes
std::vector<float> read_input(gpu::Context& ctx, const gpu::Buffer& in, size_t floats) {
    std::vector<float> out(floats);
    const VkDeviceSize total = VkDeviceSize(floats) * sizeof(float), chunk = std::min<VkDeviceSize>(Pipeline::kStageBytes, total);
    gpu::Buffer stage(ctx, chunk, gpu::Memory::Host);
    for (VkDeviceSize off = 0; off < total; off += chunk) {
        const VkDeviceSize n = std::min(chunk, total - off);
        gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(in), stage, n, off, 0);
        ctx.flush();
        std::memcpy(reinterpret_cast<char*>(out.data()) + off, stage.data(), size_t(n));
    }
    return out;
}

}  // namespace

// Every Vulkan object of the GPU thread. Members are destroyed in reverse order: the before picture, the overlay, the
// embedded JPEG, the blank source, the presenter, the scopes, the canvas, the pipelines, the mask planes, then the context.
struct RenderThread::Gpu {
    gpu::Context ctx;
    // plan 24 (P24-R6, task 6 ruling 1): the brush planes of the photo open in Develop (photo_), shared by its full, preview and thumbs
    // renders and its exports; a Thumb of a reduced photo (Job::photo) has its own. Trimmed after every job to that photo's masks.
    MaskPlanes planes;
    Pipeline full, preview;
    Pipeline ends;    // P8-R32: the print's ends (measure_ends), 2x1 px
    Pipeline cards;   // P11-R11: the film and paper cards, kCardLongSide px
    Pipeline thumbs;  // P14b-R3: the film thumbnails, ThumbCache::long_side px
    std::unique_ptr<Pipeline> lut;   // plan 15 task 3: the .cube bakes, made at the first Lut job
    std::unique_ptr<Pipeline> batch;   // plan 31 task 2 (R9): a run's photos, made at the first Batch job; freed by drop_batches or when memory is short
    uint64_t batch_held = 0;           // the Device bytes it holds between two jobs
    uint64_t full_held = 0, preview_held = 0;   // what the screen's two are taken to hold (screen_grows)
    display::Canvas canvas;
    display::Canvas snap_canvas;   // plan 22 (R95-1): the Snap job's; set_lut is never called on it (identity: no monitor LUT)
    display::Scopes scopes;
    display::Presenter presenter;
    gpu::Buffer blank;                       // a 1x1 Encoded source for a background-only canvas (never read)
    std::unique_ptr<gpu::Buffer> embedded;   // the embedded JPEG (Bgra8, Device) until its photo's Load
    std::unique_ptr<gpu::Buffer> overlay;    // P8-R29: set_overlay's pictures as Canvas::draw reads them; none: nullptr
    uint64_t overlay_set = 0;                // the set_overlay call it holds (0: none uploaded yet)
    uint64_t overlay_for = 0;                // the generation of the photo shown that it was packed for
    std::shared_ptr<const BorderRing> overlay_ring;   // plan 35: the film border packed into it
    bool overlay_text = false;               // it holds a set_overlay picture (FrameTimes::overlay)
    std::unique_ptr<gpu::Buffer> before;     // P11-R16: the split's left side, the preview size's float output (capacity only grows)
    std::unique_ptr<gpu::Buffer> wipe;       // Image Wipe: wipe_for's pixels
    std::shared_ptr<const WipePicture> wipe_for;   // set with wipe null: there was no room for it
    std::unique_ptr<gpu::Buffer> film_wipe;  // film_wipe_key_'s picture, the full size's float output
    std::unique_ptr<gpu::Buffer> probe;      // set_probe's pixels on the host
    Gpu(bool validate, const Baked& baked, uintptr_t window)
        : ctx(validate, true), planes(ctx), full(ctx, baked), preview(ctx, baked), ends(ctx, baked), cards(ctx, baked), thumbs(ctx, baked),
          canvas(ctx), snap_canvas(ctx), scopes(ctx), presenter(ctx, window), blank(ctx, 3 * sizeof(float)) {
        ctx.watch_card();   // before the first render that asks
    }
    void set_gamut(OutputGamut g) {   // P10-R2: the pipelines' output gamut (each starts at Oklch)
        for (Pipeline* p : {&full, &preview, &ends, &cards, &thumbs}) p->set_output_gamut(g);   // batch: each job's own (Job::gamut)
    }
};

RenderThread::RenderThread(uintptr_t canvas, RenderEvents events, bool validate)
    : baked_(std::make_unique<const Baked>(load_baked(data_root()))), canvas_(canvas), events_(std::move(events)),
      validate_(validate), thread_([this] { run(); }) {}

RenderThread::~RenderThread() {
    stop();
    thread_.join();
    if (writer_.joinable()) writer_.join();   // a file being written is finished (the writer never waits for a window)
}

void RenderThread::stop() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    drop_batches();
    cv_.notify_all();
}

void RenderThread::post(Job job) {
    {
        std::lock_guard lk(mu_);
        if (stop_ && job.kind == JobKind::Batch) return;   // plan 31: nobody takes it any more; its photo goes with it
        schedule_.post(std::move(job), Clock::now());
    }
    cv_.notify_one();
}

void RenderThread::drop_batches() {
    std::deque<Job> dropped;   // destroyed after the lock: each holds a decoded photo and the run's callback
    {
        std::lock_guard lk(mu_);
        dropped = schedule_.take_batches();
        batch_free_ = true;
        lend_ = false;
    }
    cv_.notify_one();
}

void RenderThread::lend_screen(bool on) {
    {
        std::lock_guard lk(mu_);
        lend_ = on;
    }
    cv_.notify_one();
}

void RenderThread::monitor_changed() {
    {
        std::lock_guard lk(mu_);
        monitor_req_ = true;
    }
    cv_.notify_one();
}

std::vector<FrameTimes> RenderThread::frames() const {
    std::lock_guard lk(frames_mu_);
    return {frames_.begin(), frames_.end()};
}

RenderThread::GpuStats RenderThread::gpu_stats() const {
    std::lock_guard lk(frames_mu_);
    return stats_;
}

void RenderThread::run() {
    try {
        gpu_ = std::make_unique<Gpu>(validate_, *baked_, canvas_);
    } catch (const std::exception& e) {
        status(std::wstring(tr(Str::ErrorGpu)) + widen(e.what()));
        end_pixel_requests();
        finished_ = true;
        return;
    }
    ready_ = true;
    for (;;) {
        std::optional<Job> job;
        std::optional<PixelRequest> pick;
        std::optional<std::pair<uint64_t, PictureArea>> look;
        {
            std::unique_lock lk(mu_);
            // plan 31 (R8): a run's photo waits for the warm-up and the eyedropper too
            const auto next = [&] {
                schedule_.touched(touched_);
                return schedule_.next(Clock::now(), !warm_pending_ && pixel_requests_.empty() && (lend_ || !lent_));   // task 7: nor before a lent pipeline is back
            };
            const auto take_look = [&] {   // the RGB readout: before any job (12 bytes to a few KB), but not while a run holds the screen's pipeline
                if (probe_ && !lent_ && std::exchange(probe_due_, false)) look = probe_;
                return look.has_value();
            };
            while (!stop_ && !batch_free_ && !monitor_req_ && !take_look() && !(job = next()) &&
                   !(pick = take_pixel_request()) && !warm_pending_ && !(lent_ && !lend_)) {   // P12-R12: a job, a pixel request or a monitor change goes before the warm-up
                if (const auto due = schedule_.wake_time()) cv_.wait_until(lk, *due);
                else cv_.wait(lk);
            }
            if (stop_) break;
            // the run has ended; no job was taken (the wait took none with it set). Before the screen is given back, which needs the room: that is the
            // next turn's. One that comes while the lock is open below waits for the next turn too, after the job taken
            if (std::exchange(batch_free_, false)) {
                lk.unlock();
                free_batch();
                if (lent_ && gpu_) gpu_->full.free_image(), gpu_->full_held = 0;   // it has the size of the largest photo borrowed: made again at the screen's
                continue;
            }
            if (look) {
                lk.unlock();
                guarded([&] { serve_probe(look->first, look->second); });
                continue;
            }
            // plan 31 task 7; its own guarded(): a failure here is not the job's. Not for the thumbnail of a photo of its own (the grid behind a
            // run asks for them): it uses the thumbs pipeline alone, and each one cost the run the screen's render (task 8)
            if (lent_ && !(job && (job->kind == JobKind::Batch || (job->kind == JobKind::Thumb && job->photo)))) {
                lk.unlock();
                guarded([&] { restore_screen(); });
                lk.lock();
                probe_due_ = true;
            }
            if (pick) {
                lk.unlock();
                guarded([&] { serve_pixel(*pick); });   // a device loss rebuilds as any job's does
                continue;
            }
            if (!job) monitor_req_ = false;   // a monitor change, taken
        }
        guarded([&] {
            take_gamut();   // P10-R2: before the job (and before a rebuild's render)
            if (!gpu_) {   // the last rebuild failed: again, before this job
                try {
                    rebuild();
                } catch (const std::exception& e) {
                    if (job && job->kind == JobKind::Export) {   // its export_done ends the UI's export state
                        ExportDone done;
                        done.path = job->export_path;
                        done.error = std::wstring(tr(Str::ErrorExport)) + widen(e.what());
                        events_.export_done(done);
                    }
                    if (job && job->kind == JobKind::Card) {   // Task 7 review I1: every Card gets its reply
                        CardImage c;
                        c.generation = job->generation;
                        c.key = job->card_key;
                        c.failed = true;
                        events_.card(c);
                    }
                    if (job && job->kind == JobKind::Lut && events_.lut_done) {   // every Lut gets its reply
                        LutDone done;
                        done.path = job->lut.path;
                        done.error = std::wstring(tr(Str::ErrorLut)) + widen(e.what());
                        events_.lut_done(done);
                    }
                    if (job && job->kind == JobKind::Thumb) {   // every Thumb gets its reply
                        ThumbImage t;
                        t.generation = job->generation;
                        t.key = job->thumb_key;
                        t.failed = true;
                        events_.thumb(t);
                    }
                    if (job && job->kind == JobKind::Snap && events_.snap) {   // plan 22: every Snap gets its reply (0x0)
                        SnapImage s;
                        s.generation = job->generation;
                        s.settings = job->settings;
                        s.gamut = gamut_;
                        events_.snap(std::move(s));
                    }
                    if (job && job->kind == JobKind::Batch) job->batch_done({}, std::wstring(tr(Str::ErrorExport)) + widen(e.what()));   // plan 31: every Batch taken gets its answer
                    throw;   // the job is dropped
                }
            }
            gpu_->ctx.limit_budget_for_test(budget_limit_);
            if (job) {
                take_before(*job);
                run_job(*job);
                if (job->kind == JobKind::Preview || job->kind == JobKind::Load || job->kind == JobKind::Drag || job->kind == JobKind::Release ||
                    job->kind == JobKind::View || job->kind == JobKind::Export) {   // the picture may be another one
                    std::lock_guard lk(mu_);
                    probe_due_ = true;
                }
                // a stroke's let-go (its full render) or another photo: the planes' stamping scratch goes (~89 MB at 33 MP), so it is held
                // only while strokes are drawn; and the preview's next drag frame runs the chain once (the moire kept is that stroke's start)
                if (job->kind == JobKind::Release || job->kind == JobKind::Load) gpu_->planes.end_strokes(), gpu_->preview.end_drag_keep();
            } else if (update_lut()) {
                Job redraw;   // a View with the current view state
                redraw.view = view_;
                run_job(redraw);
                // P9-R28: the Navigator's picture through the new LUT too (a View makes none); not from the `\` picture:
                // the let-go draws it
                if (shown_ != Source::None && !on_peek())
                    navigator(shown_ == Source::Embedded ? embedded_.generation : photo_gen_);
            } else if (warm_pending_) {   // P12-R12: idle after a Load
                warm_pending_ = false;
                if (photo_ && shown_ == Source::Full) {
                    render_preview(settings_);
                    ensure_lens_src(settings_.lens, settings_.transform);   // plan 20 (P20-R6): the Drag's copy, made while idle (none unless the profile or the transform acts)
                    // the drag path too (KX, the mists' small spectra and grid), else the first Drag frame makes them all. The preview's
                    // output is then a drag frame's: nothing reads it while the full picture is shown
                    if (!settings_.masks.empty() || settings_.mist.active || settings_.enlarger_mist.active) {
                        const int view = std::exchange(mask_view_id_, -1);
                        render_preview(settings_, true);
                        mask_view_id_ = view;
                        gpu_->preview.warm_drag_mist(px_for(gpu_->preview, settings_));
                    }
                }
            } else if (photo_ && gpu_ && shown_ == Source::Full && !lens_src_ && lens_src_wanted(settings_.lens, settings_.transform)) {
                ensure_lens_src(settings_.lens, settings_.transform);   // the lens (or the transform) was switched on after the Load: its Drag copy, while idle
            }
            // plan 24 (P24-R6): between jobs only (plane() never frees): the planes of parts the open photo no longer has, then the oldest
            // over the cap; no photo frees them all
            if (gpu_) gpu_->planes.trim(photo_ ? settings_.masks : std::vector<Mask>{});
        });
    }
    ready_ = false;
    end_pixel_requests();
    gpu_.reset();   // on this thread, presenter before context; the window thread processes events meanwhile
    finished_ = true;
}

std::optional<Vec3> RenderThread::pixel_at(uint64_t generation, int width, int height, int x, int y) {
    std::future<std::optional<Vec3>> answer;
    {
        std::lock_guard lk(mu_);
        if (stop_) return std::nullopt;
        pixel_requests_.push_back({generation, width, height, x, y, {}});
        answer = pixel_requests_.back().done.get_future();
    }
    cv_.notify_one();
    if (answer.wait_for(std::chrono::seconds(5)) != std::future_status::ready) return std::nullopt;   // the request stays queued, answered unseen
    return answer.get();
}

// Under mu_: the oldest request when nothing else is ready; a Release still waiting means a drag is in progress.
std::optional<RenderThread::PixelRequest> RenderThread::take_pixel_request() {
    if (pixel_requests_.empty() || schedule_.release_waiting()) return std::nullopt;
    std::optional<PixelRequest> r = std::move(pixel_requests_.front());
    pixel_requests_.pop_front();
    return r;
}

// The pipeline that drew the picture on screen, only for the photo that is loaded.
void RenderThread::serve_pixel(PixelRequest& r) {
    std::optional<Vec3> v;
    std::exception_ptr failed;
    try {
        if (gpu_ && r.generation == photo_gen_ && photo_ && (shown_ == Source::Full || shown_ == Source::Preview)) {
            if (shown_ == Source::Full) whole_full();
            Pipeline& shown = shown_ == Source::Full ? gpu_->full : gpu_->preview;
            const RenderSettings probe = pick_probe(settings_);
            if (shown.width() == r.width && shown.height() == r.height) {
                if (probe == settings_) {
                    v = shown.read_pixel(r.x, r.y);
                } else if (shown_ == Source::Full && r.x >= 0 && r.x < r.width && r.y >= 0 && r.y < r.height) {   // final review I1: the colour the Point Color stage compares, off screen
                    render_preview(probe);
                    Pipeline& pv = gpu_->preview;
                    v = pv.read_pixel(std::min(pv.width() - 1, int((r.x + 0.5) * pv.width() / r.width)),
                                      std::min(pv.height() - 1, int((r.y + 0.5) * pv.height() / r.height)));
                }   // else a Drag preview is on screen: reading it would need its render replaced
            }
        }
    } catch (const std::logic_error&) {   // outside the picture (out_of_range), or no render of the pipeline: no value
    } catch (...) {   // a Vulkan error (a device loss among them) is the caller's guarded() to handle, after the answer
        failed = std::current_exception();
    }
    r.done.set_value(v);
    if (failed) std::rethrow_exception(failed);
}

void RenderThread::set_probe(uint64_t generation, const std::optional<PictureArea>& at) {
    {
        std::lock_guard lk(mu_);
        probe_.reset();
        if (at) probe_.emplace(generation, *at);
        probe_due_ = at.has_value();
    }
    cv_.notify_one();
}

void RenderThread::serve_probe(uint64_t generation, const PictureArea& at) {
    if (!events_.probe) return;
    ProbeValue v;
    v.generation = generation;
    if (gpu_ && generation == photo_gen_ && photo_ && (shown_ == Source::Full || shown_ == Source::Preview)) {
        if (shown_ == Source::Full && full_area_) return;   // a drag's part of the picture: read at its let-go
        const Pipeline& p = shown_ == Source::Full ? gpu_->full : gpu_->preview;
        const bool before = split_drawn_ && before_key_ && (at.x0 + at.x1) / 2 < 0.5;
        const gpu::Buffer& from = before ? *gpu_->before : p.output();
        const int w = before ? before_key_->w : p.width(), h = before ? before_key_->h : p.height();
        const auto [x0, x1] = pixels_in(at.x0, at.x1, w);
        const auto [y0, y1] = pixels_in(at.y0, at.y1, h);
        const VkDeviceSize row = VkDeviceSize(x1 - x0) * 3 * sizeof(float);
        std::unique_ptr<gpu::Buffer>& to = gpu_->probe;
        if (!to || to->size() < row * VkDeviceSize(y1 - y0)) to = std::make_unique<gpu::Buffer>(gpu_->ctx, row * VkDeviceSize(y1 - y0), gpu::Memory::Host);
        for (int y = y0; y < y1; ++y)
            gpu::copy_buffer(gpu_->ctx, from, *to, row, (VkDeviceSize(y) * VkDeviceSize(w) + VkDeviceSize(x0)) * 3 * sizeof(float), VkDeviceSize(y - y0) * row);
        const float* px = static_cast<const float*>(to->data());
        const size_t n = size_t(x1 - x0) * size_t(y1 - y0);
        Vec3 sum{};
        for (size_t i = 0; i < n * 3; ++i) sum[i % 3] += px[i];
        for (double& c : sum) c /= double(n);
        v.rgb = sum;
    }
    events_.probe(v);
}

void RenderThread::end_pixel_requests() {
    std::deque<PixelRequest> waiting;
    std::deque<Job> dropped;   // plan 31: the Batch jobs nobody will take (without a GPU stop() may come much later)
    {
        std::lock_guard lk(mu_);
        stop_ = true;
        waiting.swap(pixel_requests_);
        dropped = schedule_.take_batches();
    }
    for (PixelRequest& r : waiting) r.done.set_value(std::nullopt);
}

// A device loss: the error text holds "VkResult -4" (flush, acquire, present).
static bool device_lost(const std::exception& e) { return std::string(e.what()).find("VkResult -4") != std::string::npos; }

// Runs work; a device loss (its error text holds "VkResult -4": flush, acquire, present) rebuilds the GPU side and
// renders the photo again; any other error goes to the status line. A failed rebuild goes to the status line too and
// the thread keeps serving jobs: run() tries the rebuild again before the next one.
void RenderThread::guarded(const std::function<void()>& work) {
    try {
        work();
        return;
    } catch (const gpu::GpuMemoryShort&) {
        status(std::wstring(tr(Str::ErrorGpuMemory)));
        return;
    } catch (const std::exception& e) {
        if (!device_lost(e)) {
            status(std::wstring(tr(Str::ErrorGpu)) + widen(e.what()));
            return;
        }
    }
    try {
        rebuild();
        status(std::wstring(tr(Str::StatusDeviceLost)));
    } catch (const std::exception& e) {
        status(std::wstring(tr(Str::ErrorGpu)) + widen(e.what()));
    }
}

// Every Vulkan object made again, then the photo rendered and shown. When the objects cannot be made, gpu_ stays empty
// and ready() false until a later rebuild succeeds.
void RenderThread::rebuild() {
    ready_ = false;
    warm_pending_ = false;   // while the graphics card cannot be used the thread sleeps until the next job (set again below)
    lent_ = false;
    gpu_.reset();   // presenter, canvas, pipelines, context, in that order
    gpu_ = std::make_unique<Gpu>(validate_, *baked_, canvas_);
    gpu_->set_gamut(gamut_);
    gpu_->ctx.limit_budget_for_test(budget_limit_);
    ready_ = true;
    shown_ = Source::None;
    cards_gen_ = 0;   // the new card pipeline has no input
    thumbs_gen_ = 0;  // nor the thumbs pipeline
    before_key_.reset();   // the new Gpu has no before picture
    film_wipe_key_.reset();
    last_scope_ = display::ScopePass::None;
    if (std::exchange(monitor_, std::nullopt)) update_lut();
    full_settings_.reset();
    input_geo_.reset();   // the new Gpu holds no input
    input_lens_.reset();
    input_tf_.reset();
    preview_lens_ = false;
    if (!photo_) return;
    load_inputs(screen_geo(settings_), settings_.lens, settings_.transform);
    render_full(settings_);
    shown_ = Source::Full;
    warm_pending_ = true;   // P12-R12: the new preview pipeline is cold again
    FrameTimes f;
    f.kind = JobKind::Release;   // a full render of the same photo
    f.generation = photo_gen_;
    f.start = f.rendered = Clock::now();
    f.settings = settings_;
    f.gamut = gamut_;
    show(f);
    update_ends(f);
    if (peeking_) return;   // show() counted and drew the film render before the `\` picture replaced it
    count_scope(f, false);
    navigator(photo_gen_);
}

// P10-R2 (pre-flight 23, F5): a new gamut on the four pipelines; the full output and the ends were the old one's, so
// neither is reused (export_photo compares full_settings_, update_ends ends_key_).
void RenderThread::take_gamut() {
    const OutputGamut g = gamut_req_;
    if (g == gamut_) return;
    gamut_ = g;
    full_settings_.reset();
    ends_key_.reset();
    if (gpu_) gpu_->set_gamut(g);   // none after a failed rebuild: the next one sets it
}

// photo_ through the lens and g into the full pipeline and, area-averaged to the drag size for the canvas now (P6-R4), into the preview.
// Everything made from the old full input (the cards', the thumbnails', the split's picture, the full output) is dropped.
void RenderThread::load_inputs(const Geometry& g, const LensCorrection& lens, const Transform& t) {
    input_geo_.reset();   // a throw below leaves no input that could be taken for g's
    input_lens_.reset();
    input_tf_.reset();
    preview_lens_ = false;
    full_settings_.reset();
    thumbs_gen_ = cards_gen_ = 0;
    before_key_.reset();
    const PxSize size = geometry_size(photo_->image.width, photo_->image.height, g);
    with_room(
        [&] {
            input_from(gpu_->full, photo_->image, g, lens, t);
            const VkExtent2D e = gpu_->presenter.ensure_extent();
            gpu_->preview.set_input_downscaled(
                gpu_->full, preview_long_side(gpu_->full.width(), gpu_->full.height(), int(e.width), int(e.height), fit_inset()));
        },
        screen_grows(gpu_->full_held, uint64_t(size.w) * uint64_t(size.h), settings_));   // the render that follows counted too
    ++full_makes_;
    ++preview_makes_;
    input_geo_ = g;   // last: a throw above leaves no input taken for g's
    input_lens_ = input_lens_of(lens);
    input_tf_ = input_tf_of(t);
    FullInputHook hook;
    {
        std::lock_guard lk(mu_);
        hook = on_full_input_;
    }
    if (hook) hook(gpu_->full.width(), gpu_->full.height(), read_input(gpu_->ctx, gpu_->full.input(), size_t(gpu_->full.width()) * size_t(gpu_->full.height()) * 3));
}

Geometry RenderThread::screen_geo(const RenderSettings& s) const { return crop_mode_ ? view_geometry(s.geometry) : s.geometry; }

InputLens RenderThread::input_lens_of(const LensCorrection& lens) const {
    const LensProfile* p = photo_ ? photo_->image.lens.get() : nullptr;
    if (!lens_acts(p, lens)) return {};
    return {p, lens.effective(p)};   // final review M2: an amount the profile has no component for moves nothing
}

Transform RenderThread::input_tf_of(const Transform& t) { return t.acts() ? t.effective() : Transform{}; }

bool RenderThread::input_is(const Geometry& g, const LensCorrection& lens, const Transform& t) const {
    return input_geo_ && *input_geo_ == g && input_lens_ && *input_lens_ == input_lens_of(lens) && input_tf_ && *input_tf_ == input_tf_of(t);
}

void RenderThread::ensure_input(const Geometry& g, const LensCorrection& lens, const Transform& t) {
    if (photo_ && gpu_ && !input_is(g, lens, t)) load_inputs(g, lens, t);   // an input made through exactly g, the lens and the transform is kept
}

// P20-R9, P21-R12: the Drag's input differs from the full one's only in the lens amounts or the transform (a photo with a profile for the lens;
// any photo for the transform), or also in the crop when transform.constrain makes the Drag's own (constrain_crop moves the box, never the turn,
// the mirror or the angle: the approximation resamples lens_src_ through the Drag's geometry, so a box that moved is right)
bool RenderThread::warp_drag(const Geometry& g, const RenderSettings& s) const {
    if (!photo_ || !gpu_ || !input_geo_ || !input_lens_ || !input_tf_ || !warp_geometry_ok(*input_geo_, g, s.transform)) return false;
    const bool lens_differs = *input_lens_ != input_lens_of(s.lens);   // plan 20b (P20b-R10): any photo (the Manual tab needs no profile)
    return lens_differs || *input_tf_ != input_tf_of(s.transform);
}

// Plan 20 final review I3: held while the photo has a profile and Enable Profile Corrections is on, whatever the amounts: a Drag that starts
// from Distortion 0 (the lens does not act there) must not stall on its first frame, and the switch is the feature's memory cost.
// Plan 21 (P21-R9): or while the transform acts (any photo: its Drag frames resample this copy too); a photo's first transform Drag builds it.
// Plan 20b (P20b-R10): or while the Manual tab acts (any photo): a photo with no profile builds it on its first Manual Drag frame
bool RenderThread::lens_src_wanted(const LensCorrection& lens, const Transform& t) const {
    if (!photo_ || !gpu_) return false;
    if ((photo_->image.lens && lens.profile) || lens.manual_acts()) return true;
    if (!t.acts()) return false;
    // final review M5: a Guided transform whose guides do not solve on this frame (fewer than two, or no solution) is the identity: no Drag copy for it
    const PxSize f = turned_size(photo_->image.width, photo_->image.height, settings_.geometry);
    return !TransformMap(t, f.w, f.h).identity();
}

void RenderThread::build_lens_src() {
    const raw::LinearImage& img = photo_->image;
    const VkExtent2D e = gpu_->presenter.ensure_extent();
    // final review M1: the cap is on the pixel count (a long side of sqrt(kLensSrcPx * long / short)), so every aspect stays at about 75 MB
    const double aspect = double(std::max(img.width, img.height)) / double(std::max(1, std::min(img.width, img.height)));
    const int cap = std::max(1, int(std::sqrt(double(kLensSrcPx) * aspect)));
    const int to = std::min({std::max(img.width, img.height), cap,
                             preview_long_side(img.width, img.height, int(e.width), int(e.height), fit_inset())});
    lens_src_.reset();
    lens_src_px_ = 0;
    try {
        lens_src_ = std::make_unique<raw::LinearImage>(reduce_aces(img, to));
    } catch (...) {
        lens_src_failed_gen_ = photo_gen_;   // final review M6: not tried again for this photo by the idle step
        throw;
    }
    lens_src_long_ = to;
    lens_src_px_ = size_t(lens_src_->width) * size_t(lens_src_->height);
    ++lens_src_builds_;
}

void RenderThread::ensure_lens_src(const LensCorrection& lens, const Transform& t) {
    if (!lens_src_wanted(lens, t)) {
        lens_src_.reset();
        lens_src_long_ = 0;
        lens_src_px_ = 0;
        return;
    }
    if (lens_src_ || lens_src_failed_gen_ == photo_gen_) return;
    try {
        build_lens_src();
    } catch (const std::exception&) {   // out of memory: the Drags make it themselves (and fail alone); the idle step backs off
    }
}

// The preview's input of a warp Drag frame: lens_src_ through the Drag's lens, transform and geometry at 1 / kLensDragScale of the preview's
// size (P20-R9, plan 20 task 5b; P21-R12); the canvas stretches it as any preview. The full input, its stage caches and the cards' and
// thumbnails' inputs stay as they are.
void RenderThread::make_lens_preview(const Geometry& g, const RenderSettings& s) {
    if (!lens_src_) build_lens_src();   // a Drag before the idle step made it (one slow frame, once)
    const raw::LinearImage& img = photo_->image;
    preview_lens_ = true;   // a throw leaves no input; the next frame that is not a lens one makes it again
    const double px = set_reduced_through(gpu_->preview, *lens_src_, std::max(img.width, img.height), g, s.lens, s.transform, s.film_format_mm, kLensDragScale);
    preview_px_ = input_geo_ && *input_geo_ == g ? -1 : px;   // a Constrain Drag's own crop: its pixel size, else px_for's (as before)
    ++preview_makes_;
    ++lens_frames_;
}

void RenderThread::restore_preview() {
    Gpu& g = *gpu_;
    const VkExtent2D e = g.presenter.ensure_extent();
    preview_lens_ = false;
    g.preview.set_input_downscaled(g.full, preview_long_side(g.full.width(), g.full.height(), int(e.width), int(e.height), fit_inset()));
    ++preview_makes_;
}

double RenderThread::px_for(const Pipeline& p, const RenderSettings& s) const {
    return photo_ && input_geo_ ? geometry_px(p, photo_->image, *input_geo_, s.film_format_mm) : 0;
}

void RenderThread::run_job(Job& job) {
    Gpu& g = *gpu_;
    FrameTimes f;
    f.kind = job.kind;
    f.generation = job.generation;
    f.event = job.event;
    f.start = Clock::now();
    bool input_made = false;   // a View made the full input again (crop mode on or off)
    bool full_drag = false;    // a Drag frame rendered by the full pipeline (the 100 % view)
    bool lens_approx = false;  // a Drag frame of a lens amount: the preview's input is made from lens_src_ (plan 20, P20-R9)
    if (job.kind == JobKind::View || job.kind == JobKind::Export || job.kind == JobKind::Lut || job.kind == JobKind::Snap) whole_full();   // they read the full output anywhere
    switch (job.kind) {
        case JobKind::Preview: {
            if (photo_gen_ == job.generation) return;   // P9-R13: its Load ran already; no frame
            const raw::Preview& p = *job.preview;
            const VkDeviceSize bytes = p.bgra.size();
            gpu::Buffer staging(g.ctx, bytes, gpu::Memory::Host);
            std::memcpy(staging.data(), p.bgra.data(), bytes);
            shown_ = Source::None;   // a throw below must not leave the freed buffer as the shown source
            g.embedded.reset();      // free the old one before allocating
            g.embedded = std::make_unique<gpu::Buffer>(g.ctx, bytes, gpu::Memory::Device);
            gpu::copy_buffer(g.ctx, staging, *g.embedded, bytes);
            g.ctx.flush();   // staging goes out of scope
            embedded_ = {p.width, p.height, p.flip, job.img_w, job.img_h, job.generation};
            shown_ = Source::Embedded;
            break;
        }
        case JobKind::Load: {
            // plan 24 (review F1): another photo (not a reload of this file) frees every plane: trim keeps a live part id at any plane
            // size, and the last photo's plane under a clashing id at another size would never be read again
            const bool same_photo = photo_ && job.photo && photo_->path == job.photo->path;
            photo_ = job.photo;
            photo_gen_ = job.generation;
            crop_mode_ = job.crop_mode;
            lens_src_.reset();   // the last photo's reduced copy goes with it (P20-R6); the warm-up makes this one's
            lens_src_long_ = 0;
            lens_src_px_ = 0;
            // A Drag/Release of this photo during its decode was posted after the open: newer than the Load's settings.
            const bool early = early_ && early_gen_ == job.generation;
            settings_ = early ? *early_ : job.settings;
            mask_view_id_ = early ? early_mask_view_ : job.mask_view;   // review F3: the newer job's, as the settings
            early_.reset();
            full_settings_.reset();   // the input changes
            ends_key_.reset();        // a new photo measures its ends again (P8-R32)
            // plan 24 (task 6 ruling 1): part ids are the photo's own, so the last photo's planes go before this one renders; a reload
            // of the same file keeps its live ones
            g.planes.trim(same_photo ? settings_.masks : std::vector<Mask>{});
            if (!photo_) {   // the photo could not be loaded: the background alone
                shown_ = Source::None;
                g.embedded.reset();
                break;
            }
            load_inputs(screen_geo(settings_), settings_.lens, settings_.transform);
            // plan 15 task 6: the Load carries the texts of the loader's settings; settings the UI changed during the decode (early)
            // are given theirs from the photo's own capture time
            stamp_marks_ = resolve_marks(early ? MarksInputs{} : MarksInputs{job.stamp_text}, capture_text(photo_->image.exif), settings_, turn_of(photo_->image));
            // P11-R9: the loader meters while the input uploads; the UI's own settings (early) are amended by the UI
            if (!early && job.ae_ev.valid() &&
                job.ae_ev.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
                try {
                    settings_.ae_ev = job.ae_ev.get();
                } catch (const std::exception&) {   // broken promise: metering failed, settings.ae_ev stays
                }
            }
            film_wipe(f);   // first: the film render is then made once
            render_full(settings_);
            shown_ = Source::Full;
            g.embedded.reset();   // its VRAM is not needed any more
            warm_pending_ = true;
            break;
        }
        case JobKind::Drag:
        case JobKind::Release:
            if (!photo_ || job.generation != photo_gen_) {
                if (job.generation != photo_gen_) {   // the photo is still being decoded (else it could not be: dropped)
                    early_ = job.settings;
                    early_gen_ = job.generation;
                    early_mask_view_ = job.mask_view;
                }
                return;
            }
            settings_ = job.settings;
            crop_mode_ = job.crop_mode;
            mask_view_id_ = job.mask_view;
            // plan 20 (P20-R9), plan 21 (P21-R12): a Drag that changes only the lens amounts or the transform approximates them in the preview's
            // input and leaves the full one for the Release (which makes it exactly); every other frame keeps today's path
            // owner 2026-12-29 (quality before drag speed): zoomed so far that the preview would be enlarged, a Drag is the full render, the
            // picture the Release shows; at a smaller zoom the preview is enough, as in Fit (spec item 154). A mask being painted or moved (its parts differ from the last full render's) keeps the preview
            // (owner 2026-12-21: speed while painting).
            full_drag = job.kind == JobKind::Drag && preview_too_small() &&
                        (!full_settings_ || std::ranges::equal(full_settings_->masks, settings_.masks, {}, &Mask::parts, &Mask::parts));
            lens_approx = job.kind == JobKind::Drag && !full_drag && warp_drag(screen_geo(settings_), settings_);
            if (!lens_approx) {
                ensure_input(screen_geo(settings_), settings_.lens, settings_.transform);
                if (preview_lens_) restore_preview();
                if (lens_src_ && !lens_src_wanted(settings_.lens, settings_.transform)) ensure_lens_src(settings_.lens, settings_.transform);   // the switch went off, the transform is gone: freed
            }
            // the UI's text, or the photo's own when the UI had none yet (resolve_marks)
            stamp_marks_ = resolve_marks({job.stamp_text}, capture_text(photo_->image.exif), settings_, turn_of(photo_->image));
            if (job.kind == JobKind::Drag && !full_drag) {   // P-N5: with `\` on, the drag shows the film-less preview (about 1.7 ms)
                preview_peek_ = peek_on();
                if (lens_approx) {
                    f.lens_src_built = !lens_src_;   // make_lens_preview builds it then (plan 21 task 4b)
                    make_lens_preview(screen_geo(settings_), settings_);
                }
                render_preview(preview_peek_ ? peek_settings() : settings_, true, lens_approx);
                shown_ = Source::Preview;
            } else {
                if (job.kind == JobKind::Release) film_wipe(f);   // first: the film render is then made once
                if (full_drag) render_visible();
                else render_full(settings_);
                shown_ = Source::Full;
            }
            f.part = full_area_.has_value();
            break;
        case JobKind::View:
            view_ = job.view;
            crop_mode_ = job.crop_mode;
            // plan 15c task 3: crop mode comes on or off: the picture on screen is made again through the other geometry
            // a lens Drag series holds the full input at the old amounts until its Release (P20-R9): a pan, zoom or resize must not make it
            // again (hundreds of ms, and the approximation ends); only the geometry is looked at while preview_lens_ (with Constrain on, the crop
            // box may have moved with the Drag: warp_geometry_ok)
            if (photo_ && (shown_ == Source::Full || shown_ == Source::Preview) &&
                !(preview_lens_ ? input_geo_ && warp_geometry_ok(*input_geo_, screen_geo(settings_), settings_.transform)
                                : input_is(screen_geo(settings_), settings_.lens, settings_.transform))) {
                ensure_input(screen_geo(settings_), settings_.lens, settings_.transform);
                render_full(settings_);
                shown_ = Source::Full;
                last_scope_ = display::ScopePass::None;   // the scopes and the Navigator count and draw this picture
                input_made = true;
            }
            break;
        case JobKind::Export:
            if (!export_photo(job)) return;   // nothing changed on screen
            break;
        case JobKind::Card:
            card(job, f);
            break;
        case JobKind::Thumb:
            thumb(job, f);
            break;
        case JobKind::Lut:
            lut(job, f);
            break;
        case JobKind::Snap:
            snap(job, f);
            break;
        case JobKind::Batch:   // plan 31: shows nothing, and thousands of them would push the photo's own frames out of the log
            batch(job);
            return;
    }
    const bool quiet = job.kind == JobKind::Card || job.kind == JobKind::Thumb || job.kind == JobKind::Lut || job.kind == JobKind::Snap;   // they show nothing
    if (!quiet) {   // card(), thumb(), lut() and snap() set them
        f.rendered = Clock::now();
        f.settings = shown_ == Source::Full && full_settings_ ? *full_settings_ : settings_;
    }
    f.gamut = gamut_;
    if (on_full_pixels && shown_ == Source::Full &&
        (job.kind == JobKind::Load || job.kind == JobKind::Release || job.kind == JobKind::Export)) {
        std::vector<float> px(size_t(g.full.width()) * size_t(g.full.height()) * 3);   // a new full render is shown
        g.full.read_output(px);
        on_full_pixels(job.kind, px);
    }
    if (on_mask_view && shown_ == Source::Full && (job.kind == JobKind::Load || job.kind == JobKind::Release))
        if (const gpu::Buffer* m = g.full.mask_view()) on_mask_view(read_input(g.ctx, *m, size_t(g.full.width()) * size_t(g.full.height())));
    if (!quiet) {
        const bool full_job = job.kind == JobKind::Load || job.kind == JobKind::Release || job.kind == JobKind::Export;
        if (full_job && view_.marks.clipping) update_ends(f);   // P11-R15: the cover is drawn with this render's ends
        show(f);
        if (on_canvas && f.canvas_w > 0) on_canvas(f, read_canvas(f.generation, f.canvas_w, f.canvas_h));
        if (full_job) update_ends(f);   // (nothing more when the line above measured them)
        // The scopes and the Navigator read the film render, never the `\` picture (show() served this job's before the
        // swap); once the film render is back (`\` let go) both are made again, whatever the job.
        const bool peek = on_peek();
        const bool back = !peek && std::exchange(peek_ended_, false);
        if (!peek) count_scope(f, job.kind == JobKind::View && !back);   // after the present: not in the frame's times
        if (job.kind == JobKind::View && f.canvas_w > 0) capture(f);   // presented; its times are taken
        if (!peek && (back || input_made || (job.kind != JobKind::Drag && job.kind != JobKind::View)))
            navigator(back ? photo_gen_ : job.generation);   // after the frame's times
    }
    sample_stats();   // after the present: not in this frame's times
    {
        std::lock_guard lk(frames_mu_);
        if (job.kind != JobKind::Thumb || log_thumbs) {   // thumbnails of a library would fill the log (T1-C3)
            frames_.push_back(f);
            if (frames_.size() > kFrameLog) frames_.pop_front();
        }
        stats_.plane_dabs = g.planes.counters().dabs_stamped;
        stats_.plane_rebakes = g.planes.counters().rebakes;
        if (job.kind == JobKind::Release || job.kind == JobKind::Load) stats_.haze_light = g.full.last_haze_light();
    }
    if (job.kind != JobKind::View && !quiet && f.canvas_w == 0)
        events_.unshown();   // final fix 2 (M1): logged, not presented
}

void RenderThread::sample_stats() {
    const gpu::Context& ctx = gpu_->ctx;
    uint64_t usage = 0, budget = 0;
    const bool have_budget = ctx.memory_budget(usage, budget);
    std::lock_guard lk(frames_mu_);
    if (have_budget) stats_.budget_usage_mib = std::max(stats_.budget_usage_mib, double(usage) / (1024.0 * 1024.0));
    stats_.device_peak_mib = std::max(stats_.device_peak_mib, double(ctx.counters().device_peak) / (1024.0 * 1024.0));
    stats_.device_now_mib = double(ctx.counters().device_bytes) / (1024.0 * 1024.0);
    stats_.validation_errors = ctx.validation_errors();
}

void RenderThread::free_batch() {
    if (!gpu_ || !gpu_->batch) return;
    gpu_->batch.reset();
    gpu_->batch_held = 0;
    sample_stats();
}

bool RenderThread::gpu_room(uint64_t need) {
    Gpu& g = *gpu_;
    uint64_t usage = 0, budget = 0;
    const bool told = g.ctx.memory_budget(usage, budget);
    if (!told) usage = g.ctx.counters().device_bytes;
    const gpu::Context::Card card = g.ctx.card();
    {
        std::lock_guard lk(frames_mu_);
        stats_.gpu_others_mib = card.others ? double(*card.others) / (1024.0 * 1024.0) : -1;
    }
    if (!told && !card.others) return false;   // no VK_EXT_memory_budget and no counter: nothing says what is free, so a run borrows
    return usage + need <= batch_gpu_limit(told ? budget : card.bytes, card.bytes, card.others);
}

uint64_t RenderThread::screen_grows(uint64_t& held, uint64_t pixels, const RenderSettings& s) {
    const uint64_t want = batch_gpu_bytes(pixels, s), grows = want - std::min(want, held);
    RenderSettings rest = s;   // a mist's grid goes after every full render (Mist::release_grid): asked for again each time
    rest.mist.active = rest.enlarger_mist.active = false;
    held = batch_gpu_bytes(pixels, rest);
    return grows;
}

// Plan 31 (R9): an edit never fails because a run holds the memory. Once: a second GpuMemoryShort is the photo's own.
void RenderThread::with_room(const std::function<void()>& render, uint64_t grows) {
    if (grows && gpu_->batch && !gpu_room(grows)) free_batch();
    try {
        render();
        return;
    } catch (const gpu::GpuMemoryShort&) {
        if (!gpu_->batch) throw;
    }
    free_batch();
    render();
}

// The preview pipeline with s (a Drag's render; P12-R12's warm-up renders the Load's settings once). The preview input is made again
// first when the canvas extent now gives another preview_long_side (the canvas changed since the Load, P6-R4).
// drag: a Drag job's frame, the only render with the drag approximation on (plan 18 task 5b, P18-R13); off again after it, a throw too.
void RenderThread::render_preview(const RenderSettings& s, bool drag, bool lens_input, bool shown) {
    Gpu& g = *gpu_;
    const VkExtent2D e = g.presenter.ensure_extent();
    const int long_side = preview_long_side(g.full.width(), g.full.height(), int(e.width), int(e.height), fit_inset());
    if (!lens_input && e.width && e.height && long_side != std::max(g.preview.width(), g.preview.height())) {
        preview_lens_ = false;
        g.preview.set_input_downscaled(g.full, long_side);
        ++preview_makes_;
    }
    g.preview.set_stamp_text(stamp_marks_.stamp_text, stamp_marks_.photo_turn);
    put_masks(g.preview, s, crop_mode_);   // its input is the screen's: crop mode's view, or a lens Drag's approximation through screen_geo
    g.preview.set_mask_view(drag || shown ? mask_view_id_ : -1);   // P24-R13: only the render shown keeps the m
    g.preview.configure(s);
    g.preview.set_drag_lite(drag);
    try {
        with_room([&] { g.preview.render_gpu(lens_input && preview_px_ >= 0 ? preview_px_ : px_for(g.preview, s)); },
                  screen_grows(g.preview_held, uint64_t(g.preview.width()) * uint64_t(g.preview.height()), s));
    } catch (...) {
        g.preview.set_drag_lite(false);
        throw;
    }
    g.preview.set_drag_lite(false);
}

bool RenderThread::preview_too_small() {
    if (!view_.one_to_one) return false;
    const Pipeline& full = gpu_->full;
    const VkExtent2D e = gpu_->presenter.ensure_extent();
    return drag_needs_full(view_, std::max(full.width(), full.height()),
                           preview_long_side(full.width(), full.height(), int(e.width), int(e.height), fit_inset()));
}

// The full pipeline with s; full_settings_ names what its output holds (unknown while it runs or after a throw).
void RenderThread::render_full(const RenderSettings& s) { render_full(s, stamp_marks_); }

void RenderThread::render_full(const RenderSettings& s, const MarksInputs& stamp) {
    full_settings_.reset();
    full_area_.reset();
    peeking_ = false;
    gpu_->full.set_stamp_text(stamp.stamp_text, stamp.photo_turn);
    put_full_masks(s);
    gpu_->full.configure(s);
    with_room([&] { gpu_->full.render_gpu(px_for(gpu_->full, s)); },
              screen_grows(gpu_->full_held, uint64_t(gpu_->full.width()) * uint64_t(gpu_->full.height()), s));
    full_settings_ = s;
    full_marks_ = stamp;
}

// A Drag frame of the 100 % view: the full render's own pixels where the canvas shows the photo (0.1.1, the owner 2026-12-29: exact, and
// faster); whole where the pipeline cannot make a part (Pipeline::set_drag_area), in crop mode and with `\` held.
void RenderThread::render_visible() {
    Pipeline& full = gpu_->full;
    const VkExtent2D e = gpu_->presenter.ensure_extent();
    std::optional<otaru::Rect> area;
    if (e.width && e.height && !view_.minimised && !crop_mode_ && !peek_on()) {
        const display::CanvasView v = view_of(view_, full.width(), full.height(), int(e.width), int(e.height), {});
        const auto lo = [](double o) { return std::max(0, int(std::floor(o)) - 2); };   // 2 px: the canvas's own sampling
        const auto hi = [&](double o, uint32_t n, int size) { return std::min(size, int(std::ceil(o + double(n) * v.scale)) + 2); };
        const otaru::Rect r{lo(v.ox), lo(v.oy), hi(v.ox, e.width, full.width()), hi(v.oy, e.height, full.height())};
        if (r.x0 < r.x1 && r.y0 < r.y1) area = r;
    }
    full.set_drag_area(area);
    try {
        render_full(settings_);
    } catch (...) {
        full.set_drag_area({});
        throw;
    }
    full.set_drag_area({});
    if (full.area_used()) full_area_ = {int(e.width), int(e.height)};
}

// The full output is whole again after a Drag's part of it: before anything reads it outside that part.
void RenderThread::whole_full() {
    if (!full_area_) return;
    full_area_.reset();
    if (full_settings_) render_full(RenderSettings(*full_settings_), MarksInputs(full_marks_));
    else if (photo_) render_full(settings_);   // take_gamut came between: the part's settings are not known any more
}

// P24-R3: s's masks on p, from the open photo's full upright size (photo_; a preview and the thumbnails too) and the shared planes
void RenderThread::put_masks(Pipeline& p, const RenderSettings& s, bool uncropped) {
    const std::array<int, 2> u = photo_ ? photo_->upright() : std::array{0, 0};
    set_masks_of(p, &gpu_->planes, s, u[0], u[1], uncropped);
}

// The full pipeline's: its input is made through input_geo_, the settings' own geometry (an export) or crop mode's view of it (P15c-R5).
// Every full render keeps the screen's viewed m (P24-R13): an export's render is shown again when it holds the screen's settings.
void RenderThread::put_full_masks(const RenderSettings& s) {
    put_masks(gpu_->full, s, input_geo_ && !(*input_geo_ == s.geometry));
    gpu_->full.set_mask_view(mask_view_id_);
}

// P6-R9: the job's settings read back from the full pipeline, rendered first unless its output holds exactly them;
// the file is written on the writer thread (the previous one joined first: they only overlap when an export started
// before a photo change). Then the screen's settings are rendered again when the full output no longer holds them.
bool RenderThread::export_photo(const Job& job) {
    const auto taken = Clock::now();
    events_.export_started();
    auto done = std::make_unique<ExportDone>();
    done->path = job.export_path;
    done->gamut = gamut_;   // P10-R2: the gamut held when the job was taken (take_gamut ran before it)
    const auto fail = [&](const std::wstring& text) {
        done->error = text;
        done->total_ms = ms(Clock::now() - job.event);
        events_.export_done(*done);
    };
    if (!photo_ || job.generation != photo_gen_) {
        fail(std::wstring(tr(Str::ErrorExportNotLoaded)));
        return false;
    }
    Pipeline& full = gpu_->full;
    // P10-R23: a copy of the photo's settings in the file's colour space; the photo's own (settings_, its History and
    // record) stay sRGB, and so does the screen (rendered again below when the full output was another space's)
    RenderSettings settings = job.settings;
    settings.output_space = std::string(colour_name(render_space(job.export_space)));
    ExportPixels px;
    ExportMetaOut meta;
    try {
        // plan 30 R9, R10: which EXIF and XMP this file gets, decided here (photo_ is this thread's) and only here: the writer thread writes what it is
        // given. Inside the try (a throw must still answer export_done) and before anything is rendered (nothing to put back)
        if (export_meta_hook_for_test) export_meta_hook_for_test();
        meta = export_metadata(job.export_meta, photo_->image.exif, photo_->image.held, job.metadata, settings, exif_summary(photo_->image.exif));
        ensure_input(settings.geometry, settings.lens, settings.transform);   // plan 15c task 3 (P15c-R10): the file always has the real geometry, lens and transform, whatever the screen shows
        const MarksInputs marks = resolve_marks({job.stamp_text}, capture_text(photo_->image.exif), settings, turn_of(photo_->image));   // its own text (the screen's is settings_'s)
        const FramedSize size = framed_export_size(full.width(), full.height(), job.resize, settings.marks.border, settings.film);
        if (!export_size_allowed(full.width(), full.height(), size.file)) {   // plan 35: too large with its border: said before the render, not after it
            fail(std::wstring(tr(Str::ErrorExportTooLarge)));
            return false;
        }
        const auto out = size.photo;
        const bool keep_grain = grain_kept(job.keep_grain, settings, full.width(), full.height(), out);
        const bool held = !keep_grain && render_reusable(full_settings_, full_marks_, settings, marks);
        if (!held) {   // the full output holds a screen render no longer (rendered again below)
            full_settings_.reset();
            peeking_ = false;
            put_full_masks(settings);   // P24-R5: render_reduced_grain applies them at the file's size
        }
        with_room([&] { px = export_pixels(full, settings, marks, out, keep_grain, px_for(full, settings), held); },
                  screen_grows(gpu_->full_held, uint64_t(full.width()) * uint64_t(full.height()), settings));
        if (!held && !keep_grain) {   // as render_full: what the output holds now
            full_settings_ = settings;
            full_marks_ = marks;
        }
        done->rendered = !held;
    } catch (const gpu::GpuMemoryShort&) {
        fail(std::wstring(tr(Str::ErrorGpuMemory)));
        throw;   // guarded(): the same text on the status line
    } catch (const std::exception& e) {
        fail(std::wstring(tr(Str::ErrorExport)) + widen(e.what()));
        throw;   // guarded(): the status line, or the rebuild after a device loss
    }
    done->gpu_ms = ms(Clock::now() - taken);
    const bool rendered = done->rendered;

    if (writer_.joinable()) writer_.join();
    ExportWrite w;
    w.px = std::move(px);
    w.settings = job.export_meta;
    w.settings.format = job.format, w.settings.bits = job.bits, w.settings.quality = job.jpeg_quality, w.settings.space = job.export_space;
    w.settings.resize = job.resize;
    w.meta = std::move(meta);
    w.watermark = job.watermark, w.watermark_png = job.watermark_png;
    w.target = [collision = job.collision, is_original = job.is_original, hook = export_write_hook_for_test,
                fail = fail_export_.exchange(false)](const std::filesystem::path& p) {
        if (fail) throw std::runtime_error("export failed (self-test hook)");
        if (hook) hook();
        // a library photo's name counts as taken: New name skips one whose file is gone from the disk too; is_original folds the case itself
        return collision_target(p, collision, is_original);
    };
    // write_export asks twice, before the write and (Overwrite) before the swap: the swap hook goes first the second time
    w.is_original = [is_original = job.is_original, hook = export_swap_hook_for_test, asked = 0](const std::filesystem::path& p) mutable {
        if (asked++ && hook) hook();
        return is_original && is_original(p);
    };
    writer_ = std::thread([report = events_.export_done, done = std::move(done), w = std::move(w), baked = baked_.get(), event = job.event]() mutable {
        write_export(std::move(w), *baked, *done);
        done->total_ms = ms(Clock::now() - event);
        report(*done);
    });

    if (!rendered) return false;                                // the full output was not touched
    ensure_input(screen_geo(settings_), settings_.lens, settings_.transform);       // crop mode: the screen's input again
    if (full_settings_ != settings_) render_full(settings_);   // back to the screen's settings
    shown_ = Source::Full;
    return true;
}

// Draws the shown source and presents it (D7): nothing while minimised or at a 0x0 extent; when present() returns
// false (resized, OUT_OF_DATE, SUBOPTIMAL) it draws and presents once more at the new extent, never more.
void RenderThread::show(FrameTimes& f) {
    if (view_.minimised) return;
    display::CanvasCard card;
    display::FitInset inset;
    std::shared_ptr<const BorderRing> ring;
    {
        std::lock_guard lk(mu_);
        card = canvas_card_;
        inset = inset_;
        ring = border_;
    }
    // Final fix 2 (M3): a photo's overlay only over that photo's own picture (an open names the new photo at once,
    // while the photo before is still shown until the new one's preview)
    const uint64_t shown = shown_ == Source::Embedded ? embedded_.generation : photo_gen_;
    // Plan 35: the border only round the picture it was drawn for (its size), and only in the Fit view
    const PxSize picture = shown_ == Source::None       ? PxSize{}
                           : shown_ == Source::Embedded ? PxSize{embedded_.img_w, embedded_.img_h}
                                                        : PxSize{gpu_->full.width(), gpu_->full.height()};
    if (ring && (view_.one_to_one || ring->key.img_w != picture.w || ring->key.img_h != picture.h)) ring.reset();
    if (ring) inset.mx = ring->mx, inset.my = ring->my;
    const bool pictures = upload_wipe();
    const bool wipe = view_.marks.wipe && !view_.marks.crop && !view_.marks.guides && (shown_ == Source::Full || shown_ == Source::Preview) &&
                      (view_.marks.wipe->film ? film_wipe(f) : pictures);
    if (!film_wipe_on() && film_wipe_key_) {
        film_wipe_key_.reset();
        gpu_->film_wipe.reset();
    }
    f.wipe = wipe;
    // P11-R16: the split (the film render or a drag's preview on screen, the film-less peek not held)
    const bool split = !wipe && view_.marks.split && !view_.marks.crop && !view_.marks.guides && !peek_on() &&   // not in crop mode (P15c-R5), nor with the Guided tool (plan 21)
                       (shown_ == Source::Full || shown_ == Source::Preview) && ensure_before(f);
    f.split = split;
    // P-N5: `\` on a photo with a film shows the same settings with film None, rendered by the pipeline on screen: the full
    // one (as sharp as the film picture at 100 %), or during a drag the preview (a Drag renders it itself; here when `\`
    // changes mid-drag). The film render comes back when `\` is let go. The scopes and the Navigator never read the `\`
    // picture: a job that has just rendered the film counts and draws it before it is replaced.
    const bool peek = peek_on();
    if (shown_ == Source::Full && peek) {
        const RenderSettings none = peek_settings();
        if (full_settings_ != none) {
            if (full_settings_ == settings_) film_readers(f);
            render_full(none);
        }
        peeking_ = true;
    } else if (shown_ == Source::Full && peeking_) {
        render_full(settings_);   // `\` let go: the film render again
        peek_ended_ = true;       // run_job makes the scopes and the Navigator again from it
    } else if (shown_ == Source::Preview && preview_peek_ != peek) {
        preview_peek_ = peek;
        // a lens Drag series keeps its half-size input (plan 20 task 5b): not made again from the full input at the old amounts
        render_preview(peek ? peek_settings() : settings_, false, preview_lens_, true);
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        const VkExtent2D e = gpu_->presenter.ensure_extent();
        if (e.width == 0 || e.height == 0) return;
        if (full_area_ && *full_area_ != std::array{int(e.width), int(e.height)}) whole_full();   // the window was resized since
        // a ring drawn for another canvas keeps the photo's place (its margins are shares) but is not laid over it
        const bool fits = ring && ring->key.canvas_w == int(e.width) && ring->key.canvas_h == int(e.height);
        const gpu::Buffer* overlay = upload_overlay(shown, fits ? ring : nullptr);
        f.overlay = gpu_->overlay_text ? shown : 0;
        draw(int(e.width), int(e.height), view_, f, card, inset, overlay, split);
        gpu_->ctx.flush();   // the canvas pass alone, so f.canvas is its end
        f.canvas = Clock::now();
        if (gpu_->presenter.present(gpu_->canvas.pixels(), e)) {   // pixels() read after draw: it may have grown
            f.presented = Clock::now();
            f.canvas_w = int(e.width), f.canvas_h = int(e.height);
            shown_cw_ = f.canvas_w, shown_ch_ = f.canvas_h;
            events_.frame(f);
            return;
        }
    }
}

void RenderThread::draw(int cw, int ch, const ViewState& view, FrameTimes& f, const display::CanvasCard& card,
                        display::FitInset inset, const gpu::Buffer* overlay, bool split) {
    Gpu& g = *gpu_;
    split_drawn_ = split;
    const Mat3 unused{};   // the matrix is only read for CanvasSource::LinearAces (never drawn by the app)
    if (shown_ == Source::None) {   // background only: the view starts beyond the 1x1 image, so no pixel reads it
        g.canvas.draw(g.blank, display::CanvasSource::Encoded, 1, 1, 0, unused, display::CanvasView{1, 2, 2}, 1, 1, cw, ch,
                      card, overlay);
        f.width = f.height = 0;
        return;
    }
    if (shown_ == Source::Embedded) {
        const auto& e = embedded_;
        const display::CanvasView ev = view_of(view, e.img_w, e.img_h, cw, ch, inset);
        ViewMarks em = view.marks;
        em.crop.reset();   // the crop box and turn are in the turned full input's px; this picture already has the real geometry
        em.guides.reset();
        // Plan 22 task 6: a saved Standard Preview is the Fit rectangle's pixels. Stretched onto the image rectangle its pixels stand up to
        // a pixel off where the Snap read them (the rectangle starts at a fraction of a pixel); laid on the rectangle one to one they stand where it read them.
        display::CanvasView dv = ev;
        int dw = e.img_w, dh = e.img_h;
        if (!view.one_to_one) {
            const display::CanvasRect r = display::image_rect(ev, e.img_w, e.img_h, cw, ch);
            if (e.flip == 0 && e.w == r.w && e.h == r.h) {
                const double s = double(e.w) / r.w;
                dv = {s, -r.x * s, -r.y * s};
                dw = e.w, dh = e.h;
            }
        }
        g.canvas.draw(*g.embedded, display::CanvasSource::Bgra8, e.w, e.h, e.flip, unused, dv, dw, dh, cw, ch, card,
                      overlay, view_marks(em, dw, dh, dv.scale, nullptr, 0, 0, false));   // no mask handles on the embedded JPEG
        f.width = e.w, f.height = e.h;
        return;
    }
    const int w = g.full.width(), h = g.full.height();   // the preview is stretched onto the full image's rectangle
    const display::CanvasView v = view_of(view, w, h, cw, ch, inset);
    const Pipeline& p = shown_ == Source::Full ? g.full : g.preview;
    // P24-R11, R13: the marks, the mask tool's among them (the overlay is the shown render's, not the before picture's)
    display::CanvasMarks marks = view_marks(view.marks, w, h, v.scale, p.mask_view(), p.width(), p.height());
    if (view.marks.clipping && !peek_on()) {   // P11-R15 (not on the `\` picture: its ends are the film's): the print's ends of the screen's settings (a drag: the last Release's)
        marks.clip = std::array<float, 6>{ends_.black[0], ends_.black[1], ends_.black[2],
                                          ends_.white[0], ends_.white[1], ends_.white[2]};
        marks.clip_low = 0xFF000000u | view.marks.clip_low_rgb, marks.clip_high = 0xFF000000u | view.marks.clip_high_rgb;
    }
    // P11-R16: the left of the photo's middle is the before picture, the right what is shown, the middle column a white line;
    // a middle outside the canvas leaves one side
    SplitPlan plan;   // no split: the whole canvas is the shown picture
    if (split) plan = split_plan(w, v.scale, v.ox, cw);
    marks.split_x = plan.split_x;
    if (!plan.cover) marks.clip.reset();   // the whole canvas is the before picture: no cover there
    if (plan.left_end > 0) {
        display::CanvasMarks left = marks;
        left.x0 = 0, left.x1 = plan.left_end;
        left.overlay_m = nullptr, left.overlay_w = left.overlay_h = 0, left.overlay_opacity = 0;   // the mask's m is the shown render's
        g.canvas.draw(*g.before, display::CanvasSource::Encoded, before_key_->w, before_key_->h, 0, unused, v, w, h, cw, ch,
                      card, overlay, left);
    }
    if (plan.right_start < cw) {
        marks.x0 = plan.right_start;
        g.canvas.draw(p.output(), display::CanvasSource::Encoded, p.width(), p.height(), 0, unused, v, w, h, cw, ch, card,
                      overlay, marks);
    }
    if (f.wipe) {   // B over it: the same pass, its own rectangle and marks (not the mask's m nor the clipping cover: they are A's)
        const bool film = view.marks.wipe->film;
        const int bw = film ? film_wipe_key_->w : g.wipe_for->w, bh = film ? film_wipe_key_->h : g.wipe_for->h;
        const display::CanvasView bv = view_of(wipe_view(view, w, h, bw, bh), bw, bh, cw, ch, inset);
        display::CanvasMarks bm = view_marks(view.marks, bw, bh, bv.scale, nullptr, 0, 0, false);
        bm.wipe = wipe_share(*view.marks.wipe, wipe_area(view, w, h, bw, bh, cw, ch, inset));
        g.canvas.draw(film ? *g.film_wipe : *g.wipe, film ? display::CanvasSource::Encoded : display::CanvasSource::Bgra8, bw, bh, 0, unused, bv, bw, bh, cw, ch, card, overlay, bm);
    }
    f.width = p.width(), f.height = p.height();
}

bool RenderThread::film_wipe(FrameTimes& f) {
    if (!photo_ || !film_wipe_on()) return false;
    Gpu& g = *gpu_;
    RenderSettings none = settings_;   // peek_settings' film None
    none.film = "";
    none.ae_ev = 0;
    const BeforeKey key{photo_gen_, none, gamut_, g.full.width(), g.full.height()};
    if (film_wipe_key_ != key) {
        if (f.kind == JobKind::Drag) return g.film_wipe && film_wipe_key_ && film_wipe_key_->generation == photo_gen_;   // made again at the Release
        film_wipe_key_.reset();
        if (full_settings_ != none || full_area_) {
            if (shown_ == Source::Full && peek_on() && full_settings_ == settings_) film_readers(f);
            render_full(none);
        }
        peeking_ = true;
        const VkDeviceSize bytes = VkDeviceSize(key.w) * VkDeviceSize(key.h) * 3 * sizeof(float);
        try {
            if (!g.film_wipe || g.film_wipe->size() < bytes) {
                g.film_wipe.reset();
                with_room([&] { g.film_wipe = std::make_unique<gpu::Buffer>(g.ctx, bytes, gpu::Memory::Device); }, bytes);
            }
            gpu::copy_buffer(g.ctx, const_cast<gpu::Buffer&>(g.full.output()), *g.film_wipe, bytes);
        } catch (const gpu::GpuMemoryShort&) {
            g.film_wipe.reset();
            status(std::wstring(tr(Str::ErrorGpuMemory)));
        }
        film_wipe_key_ = key;
    }
    return g.film_wipe != nullptr;
}

bool RenderThread::upload_wipe() {
    Gpu& g = *gpu_;
    std::shared_ptr<const WipePicture> want;
    {
        std::lock_guard lk(mu_);
        want = wipe_;
    }
    if (g.wipe_for == want) return g.wipe != nullptr;
    g.wipe.reset();
    g.wipe_for = want;
    if (!want) return false;
    const VkDeviceSize bytes = VkDeviceSize(want->bgra.size()) * sizeof(uint32_t);
    try {
        gpu::Buffer host(g.ctx, bytes, gpu::Memory::Host);
        std::memcpy(host.data(), want->bgra.data(), size_t(bytes));
        auto buf = std::make_unique<gpu::Buffer>(g.ctx, bytes, gpu::Memory::Device);
        gpu::copy_buffer(g.ctx, host, *buf, bytes);
        g.ctx.flush();   // host goes out of scope
        g.wipe = std::move(buf);
    } catch (const gpu::GpuMemoryShort&) {
        status(std::wstring(tr(Str::ErrorGpuMemory)));
        return false;
    }
    return true;
}

// P8-R29, P11-R13: a Host buffer the canvas pass reads (pack_overlays: the film border's pieces, then the slots of generation
// `shown` that have a picture), made again only after a set_overlay call, for another generation shown or another border (and
// after a rebuild, whose new Gpu holds none). The old one goes first (~Buffer runs what may still read it). A slot of another
// photo is left out (final fix 2, M3).
const gpu::Buffer* RenderThread::upload_overlay(uint64_t shown, const std::shared_ptr<const BorderRing>& ring) {
    Gpu& g = *gpu_;
    Overlay held[2];
    {
        std::lock_guard lk(mu_);
        if (g.overlay_set == overlay_set_ && g.overlay_for == shown && g.overlay_ring == ring) return g.overlay.get();
        g.overlay_set = overlay_set_;
        g.overlay_for = shown;
        g.overlay_ring = ring;
        held[0] = overlay_[0], held[1] = overlay_[1];   // copies, once per set_overlay: tens to hundreds of KB
    }
    g.overlay.reset();
    g.overlay_text = false;
    display::OverlayPicture pictures[display::kMaxOverlays];
    size_t n = 0;
    if (ring)
        for (const BorderRing::Piece& p : ring->pieces)
            if (p.w > 0 && p.h > 0) pictures[n++] = {p.x, p.y, p.w, p.h, p.bgra, true};
    for (const Overlay& o : held)
        if (o.generation == shown && o.w > 0 && o.h > 0) pictures[n++] = {o.x, o.y, o.w, o.h, o.bgra}, g.overlay_text = true;
    if (n == 0) return nullptr;
    const std::vector<uint32_t> words = display::pack_overlays({pictures, n});
    g.overlay = std::make_unique<gpu::Buffer>(g.ctx, words.size() * sizeof(uint32_t), gpu::Memory::Host);
    std::memcpy(g.overlay->data(), words.data(), words.size() * sizeof(uint32_t));
    return g.overlay.get();
}

// P11-R16: a View, Drag or Release names the settings the split's left side shows (empty: none) for its photo.
void RenderThread::take_before(const Job& job) {
    if (job.kind != JobKind::View && job.kind != JobKind::Drag && job.kind != JobKind::Release) return;
    before_req_ = job.before;
    before_req_gen_ = job.generation;
}

// P11-R16: before_ holds the requested "before" picture of the loaded photo: the preview pipeline renders the settings once
// and its output() is copied into the buffer, again only when the photo, the settings, the gamut or the preview size
// changed (a slider, an undo, a view change never). True: the split can be drawn. A Drag's preview is on screen from that
// pipeline, so a Drag frame never renders it (false when it is not current: no split until the next Release).
bool RenderThread::ensure_before(FrameTimes& f) {
    if (f.kind == JobKind::Load) return false;   // P11-R16: never on a Load frame; the View after it renders it
    if (!photo_ || !before_req_ || before_req_gen_ != photo_gen_) return false;
    if (preview_lens_) return false;   // plan 20: the preview holds a lens Drag's approximation, not the picture's input
    Gpu& g = *gpu_;
    const int bw = g.preview.width(), bh = g.preview.height();
    if (bw <= 0 || bh <= 0) return false;
    const BeforeKey key{photo_gen_, *before_req_, gamut_, bw, bh};
    if (before_key_ == key) return true;
    if (shown_ == Source::Preview) return false;
    before_key_.reset();   // empty while it renders: a throw leaves nothing valid
    RenderSettings before = *before_req_;
    before.geometry = input_geo_.value_or(Geometry{});   // plan 15c task 3: one input, so both sides of the split have the picture's geometry
    before.lens = input_lens_.value_or(InputLens{}).eff;   // plan 20: and its lens
    before.lens.defringe = before_req_->lens.defringe;     // plan 20b: eff drops Defringe (it is not the input's), the start's Defringe is a pipeline setting
    before.transform = input_tf_.value_or(Transform{});    // plan 21: and its transform (what the input was made through: the effective one when it acts)
    put_masks(g.preview, before, false);   // plan 24: the start's masks; before.geometry is the input's own already
    g.preview.set_mask_view(-1);
    put_marks(g.preview, before, photo_->image);
    g.preview.configure(before);
    with_room([&] { g.preview.render_gpu(px_for(g.preview, before)); },   // the preview's stage caches now hold these settings: the next Drag renders from the input
              screen_grows(g.preview_held, uint64_t(bw) * uint64_t(bh), before));
    const VkDeviceSize bytes = VkDeviceSize(bw) * VkDeviceSize(bh) * 3 * sizeof(float);
    if (!g.before || g.before->size() < bytes) {
        g.before.reset();   // free the smaller one before allocating
        g.before = std::make_unique<gpu::Buffer>(g.ctx, bytes, gpu::Memory::Device);
    }
    gpu::copy_buffer(g.ctx, const_cast<gpu::Buffer&>(g.preview.output()), *g.before, bytes);
    before_key_ = key;
    f.before_rendered = true;
    return true;
}

RenderSettings RenderThread::peek_settings() const {
    RenderSettings s = settings_;
    if (!view_.bypass) {   // P16b-R12: the negative, the developed film scanned
        s.scan_film = true;
        s.invert = false;   // plan 29 task 4: not the Paper Invert's positive
        return s;
    }
    s.film = "";
    s.ae_ev = 0;   // film None meters 0 EV (P-N4): what choosing None shows
    return s;
}

// `\` (film None) or P16b-R12's negative (scan_film on; a photo that scans its film already shows it, unless it inverts it, plan 29
// task 4): the screen is not the print
bool RenderThread::peek_on() const {
    return settings_.has_film() && (view_.bypass || (view_.negative && !shows_scan(settings_)));
}

bool RenderThread::on_peek() const {
    return shown_ == Source::Full ? peeking_ : shown_ == Source::Preview && preview_peek_;
}

// The full pipeline holds the film render of the screen's settings and the `\` picture is about to replace it: the ends, the
// scope step and the Navigator pass this job owes (as run_job's after show(), here before the present).
void RenderThread::film_readers(FrameTimes& f) {
    const bool view = f.kind == JobKind::View;
    if (!view) update_ends(f);
    count_scope(f, view);
    if (!view) navigator(photo_gen_);
}

// P7-R14: the shown source fitted (film on) into nav_box_, in the canvas's pixels (the present that read them has
// finished: present() waits for its copy), copied to a host buffer and sent.
void RenderThread::navigator(uint64_t generation) {
    NavImage n;
    n.generation = generation;
    const uint64_t box = nav_box_;
    const int bw = int(box >> 32), bh = int(uint32_t(box));
    if (shown_ != Source::None && bw > 0 && bh > 0) {
        Gpu& g = *gpu_;
        const bool embedded = shown_ == Source::Embedded;   // stretched onto the RAW's rectangle, as on the canvas
        const int w = embedded ? embedded_.img_w : g.full.width(), h = embedded ? embedded_.img_h : g.full.height();
        // The side that reaches the box exactly, the other rounded (at least 1 px).
        const auto shorter = [](int side, int a, int b) { return std::max(1, int(std::lround(double(side) * a / b))); };
        const bool wide = double(w) * bh >= double(h) * bw;
        const int nw = wide ? bw : shorter(bh, w, h), nh = wide ? shorter(bw, h, w) : bh;
        FrameTimes unused;
        // The Navigator's picture: no card, no inset, no overlay (P8-R29)
        draw(nw, nh, ViewState{}, unused, display::CanvasCard{}, 0, nullptr);   // ViewState{}: no marks
        n = read_canvas(generation, nw, nh);
    }
    n.settings = shown_ == Source::Full && full_settings_ ? *full_settings_ : settings_;
    events_.navigator(n);
}

// P11-R11: the card's settings rendered on the card pipeline and filled into the card box through the canvas pass (see
// the class comment); f gets its times and settings.
void RenderThread::card(const Job& job, FrameTimes& f) {
    Gpu& g = *gpu_;
    CardImage c;
    c.generation = job.generation;
    c.key = job.card_key;
    f.settings = job.settings;
    try {
        if (photo_ && job.generation == photo_gen_ && input_geo_ && !(*input_geo_ == job.settings.geometry)) {
            // plan 15c task 3 fix round 1 (I2): crop mode holds the turned picture, the card's key has the real geometry: no picture, not cached
            f.rendered = Clock::now();
            CardImage failed;
            failed.generation = job.generation;
            failed.key = job.card_key;
            failed.failed = true;
            events_.card(failed);
            return;
        }
        if (photo_ && job.generation == photo_gen_ && job.card_w > 0 && job.card_h > 0) {
            double card_px = 0;
            if (defer_cards_ && preview_lens_ && job.generation == photo_gen_ && !input_is(job.settings.geometry, job.settings.lens, job.settings.transform)) {
                // plan 21 (P21-R12, C1): a warp Drag is on screen and this card's picture would be warped from the photo at full size (about
                // 170 ms on this thread, in front of the next Drag frame): not now, not cached; asked for again after the Release
                ++deferred_cards_;
                f.rendered = Clock::now();
                CardImage failed;
                failed.generation = job.generation;
                failed.key = job.card_key;
                failed.failed = true;
                events_.card(failed);
                return;
            }
            if (input_is(job.settings.geometry, job.settings.lens, job.settings.transform)) {
                if (cards_gen_ != photo_gen_) {
                    cards_gen_ = 0;   // the input is not this photo's until a render of it succeeded
                    g.cards.set_input_downscaled(g.full, kCardLongSide);
                }
                card_px = px_for(g.cards, job.settings);
                put_marks(g.cards, job.settings, photo_->image);
                g.cards.configure(job.settings);
                with_room([&] { g.cards.render_gpu(card_px); });
                cards_gen_ = photo_gen_;
            } else {
                // plan 20 task 4 review: the full input holds other lens amounts (a lens Drag in progress): the card's own, made exactly from the
                // reduced photo (the thumbnails' route); not kept as the cards' input
                cards_gen_ = 0;
                const raw::LinearImage& img = photo_->image;
                const int source = std::max(img.width, img.height);
                if (const std::optional<WarpedImage> w = reduce_aces_warped(img, kCardLongSide, job.settings.geometry, job.settings.lens, job.settings.transform))   // route A's order
                    card_px = set_warped_through(g.cards, w->image, w->made, source, job.settings.geometry, job.settings.lens, job.settings.transform, job.settings.film_format_mm);
                else
                    card_px = set_reduced_through(g.cards, reduce_aces(img, reduced_long_side(img.width, img.height, job.settings.geometry, kCardLongSide)),
                                                  source, job.settings.geometry, job.settings.lens, job.settings.transform, job.settings.film_format_mm);
                put_marks(g.cards, job.settings, photo_->image);
                g.cards.configure(job.settings);
                with_room([&] { g.cards.render_gpu(card_px); });
            }
            f.rendered = Clock::now();
            const int w = g.cards.width(), h = g.cards.height(), cw = job.card_w, ch = job.card_h;
            g.canvas.draw(g.cards.output(), display::CanvasSource::Encoded, w, h, 0, Mat3{}, card_view(w, h, cw, ch),
                          w, h, cw, ch);
            NavImage n = read_canvas(job.generation, cw, ch);
            c.width = n.width, c.height = n.height;
            c.bgra = std::move(n.bgra);
            f.width = w, f.height = h;
        } else {
            f.rendered = Clock::now();
        }
    } catch (const std::exception& e) {   // Task 7 review I1: a reply for every Card
        CardImage failed;
        failed.generation = job.generation;
        failed.key = job.card_key;
        failed.failed = true;
        events_.card(failed);
        // Task 8 (P11-R12): a card that cannot be made shows a quiet placeholder on the card, not the GPU error on the
        // status line. Only a lost device still goes on to guarded, which rebuilds it.
        if (device_lost(e)) throw;
        return;
    } catch (...) {   // not a std::exception: the same, quietly
        CardImage failed;
        failed.generation = job.generation;
        failed.key = job.card_key;
        failed.failed = true;
        events_.card(failed);
        return;
    }
    f.canvas = Clock::now();
    events_.card(c);
}

// P14b-R3: the thumbnail's settings rendered on the thumbs pipeline from the open photo's input or the job's reduced one
// (see the class comment), read back before any canvas pass and made 8-bit as the export's JPEG (clip, * 255, + 0.5).
void RenderThread::thumb(const Job& job, FrameTimes& f) {
    Gpu& g = *gpu_;
    ThumbImage t;
    t.generation = job.generation;
    t.key = job.thumb_key;
    f.settings = job.settings;
    const auto failed = [&] {
        ThumbImage none;
        none.generation = job.generation;
        none.key = job.thumb_key;
        none.failed = true;
        events_.thumb(none);
    };
    try {
        Pipeline& p = g.thumbs;
        // plan 24 (task 6 ruling 1): a reduced photo (Job::photo, any photo) gets planes of its own for this job: part ids are unique only
        // in one photo, so the shared planes would be baked again for it and back. The pipeline is given planes again before each render.
        std::unique_ptr<MaskPlanes> own;
        if (job.photo && !job.settings.masks.empty()) own = std::make_unique<MaskPlanes>(g.ctx);
        struct Unset {   // review F2: on every exit, a throw too, before own goes, the pipeline drops its pointer
            Pipeline& p;
            bool on;
            ~Unset() {
                if (on) p.set_masks(nullptr, Mat3{}, 0, 0);
            }
        } unset{p, own != nullptr};
        double px = 0;   // plan 15c task 3: the pixel size of a thumbnail through a geometry (0: the whole photo)
        if (job.photo) {
            const raw::LinearImage& img = job.photo->image;
            thumbs_gen_ = 0;   // the input is no longer the open photo's
            px = job.photo->warped ? set_warped_through(p, img, *job.photo->warped, job.thumb_source_long_side, job.settings.geometry, job.settings.lens,
                                                        job.settings.transform, job.settings.film_format_mm)
                                   : set_reduced_through(p, img, job.thumb_source_long_side, job.settings.geometry, job.settings.lens, job.settings.transform,
                                                         job.settings.film_format_mm);
        } else if (photo_ && job.generation == photo_gen_ && input_is(job.settings.geometry, job.settings.lens, job.settings.transform)) {
            if (thumbs_gen_ != photo_gen_) {
                thumbs_gen_ = 0;   // the input is not this photo's until it is made
                p.set_input_downscaled(g.full, ThumbCache::long_side(g.full.width(), g.full.height()));
                thumbs_gen_ = photo_gen_;
            }
            px = px_for(p, job.settings);
        } else if (photo_ && job.generation == photo_gen_) {   // the screen's input has another geometry (crop mode) or amounts: reduced here
            if (defer_cards_ && preview_lens_) {   // plan 21 (P21-R12, C1): as a card's: not now, a warp Drag is on screen (the filmstrip asks again)
                ++deferred_cards_;
                f.rendered = Clock::now();
                failed();
                return;
            }
            thumbs_gen_ = 0;
            const raw::LinearImage& img = photo_->image;
            const int source = std::max(img.width, img.height);
            const PxSize crop = geometry_size(img.width, img.height, job.settings.geometry);
            const int side = ThumbCache::long_side(crop.w, crop.h);
            // reduced so that the crop, not the whole photo, has the thumbnail's long side
            if (const std::optional<WarpedImage> w = reduce_aces_warped(img, side, job.settings.geometry, job.settings.lens, job.settings.transform)) {   // route A's order
                px = set_warped_through(p, w->image, w->made, source, job.settings.geometry, job.settings.lens, job.settings.transform, job.settings.film_format_mm);
            } else {
                const int reduce_to = reduced_long_side(img.width, img.height, job.settings.geometry, side);
                px = set_reduced_through(p, reduce_aces(img, reduce_to), source, job.settings.geometry, job.settings.lens, job.settings.transform, job.settings.film_format_mm);
            }
        } else {   // the open photo it names is not the loaded one
            f.rendered = Clock::now();
            failed();
            return;
        }
        // P24-R3, ruling 4: the canonical frame of the settings' own geometry and the full upright size, whatever the reduced input
        // (reduce_aces_warped's included); the m is never viewed here
        const std::array<int, 2> u = job.photo ? job.photo->upright() : photo_->upright();
        set_masks_of(p, own ? own.get() : &g.planes, job.settings, u[0], u[1], false);
        put_marks(p, job.settings, job.photo ? job.photo->image : photo_->image);
        p.configure(job.settings);
        with_room([&] { p.render_gpu(px); });
        f.rendered = Clock::now();
        const int w = p.width(), h = p.height();
        std::vector<float> rgb(size_t(w) * size_t(h) * 3);
        p.read_output(rgb);
        t.bgra.resize(size_t(w) * size_t(h) * 4);
        for (size_t i = 0, o = 0; i < rgb.size(); i += 3, o += 4) {
            for (size_t c = 0; c < 3; ++c) {
                const float v = rgb[i + c];
                t.bgra[o + 2 - c] = uint8_t((v > 0.0f ? std::min(double(v), 1.0) : 0.0) * 255.0 + 0.5);   // NaN -> 0
            }
            t.bgra[o + 3] = 255;
        }
        t.width = w, t.height = h;
        f.width = w, f.height = h;
    } catch (const std::exception& e) {   // as a Card's: a reply, quietly; a lost device goes on to the rebuild
        failed();
        if (device_lost(e)) throw;
        return;
    } catch (...) {
        failed();
        return;
    }
    f.canvas = Clock::now();
    events_.thumb(t);
}

// Plan 15 task 3 (P15-R3): bake_lut of the job's settings in the gamut held (take_gamut ran before the job), then the
// .cube text and its atomic write on the writer thread (the previous file's write joined first). Always one lut_done: here on
// a bake error (a lost device goes on to the rebuild), from the writer otherwise. No photo is read, nothing is shown.
void RenderThread::lut(const Job& job, FrameTimes& f) {
    Gpu& g = *gpu_;
    f.settings = job.settings;
    auto done = std::make_unique<LutDone>();
    done->path = job.lut.path;
    Lut baked;
    try {
        if (!g.lut) g.lut = std::make_unique<Pipeline>(g.ctx, *baked_);
        const RenderSettings& s = job.settings;
        const auto t0 = Clock::now();
        baked = bake_lut(*g.lut, s, job.lut.spec, *baked_, gamut_,
                         (s.has_film() ? s.film : std::string("none")) + " / " +
                             (!s.has_film() ? std::string("none") : s.scan_film ? std::string(s.invert ? "invert" : "scan") : s.print));
        done->bake_ms = ms(Clock::now() - t0);
        g.lut.reset();   // its buffers do not stay in GPU memory for the session (the next bake makes it again)
    } catch (const std::exception& e) {
        g.lut.reset();   // a failed bake frees its grid too
        f.rendered = Clock::now();
        done->error = std::wstring(tr(Str::ErrorLut)) + widen(e.what());
        if (events_.lut_done) events_.lut_done(*done);
        if (device_lost(e)) throw;   // guarded(): the rebuild
        return;
    }
    f.rendered = f.canvas = Clock::now();
    if (writer_.joinable()) writer_.join();
    writer_ = std::thread([report = events_.lut_done, done = std::move(done), baked = std::move(baked), s = job.settings,
                           choice = job.lut, gamut = gamut_]() mutable {
        const auto t = Clock::now();
        try {
            std::error_code ec;
            if (std::filesystem::exists(done->path, ec) && !choice.replace) {
                done->error = std::wstring(tr(Str::ErrorExportExists));
            } else {
                const std::string text = lut_file_text(baked, s, choice.spec, gamut);
                baked = Lut{};   // 12 bytes a grid point, freed before the write
                // Task 8a fix: no Qt object on this short-lived thread (a QSaveFile gave it Qt's thread data, whose clean-up at
                // the thread's exit froze the whole process for ~1.5 s). Written beside it first, as an export's (P8-R33).
                std::filesystem::path sibling = done->path;
                sibling += ".otaru-replace";
                std::wstring error;
                if (std::filesystem::exists(sibling, ec)) {
                    error = sibling.wstring() + L": " + std::wstring(tr(Str::ErrorExportExists));   // not this writer's: left alone
                } else {
                    errno = 0;
                    std::ofstream out(sibling, std::ios::binary);
                    out.write(text.data(), std::streamsize(text.size()));
                    out.close();
                    if (!out) error = sibling.wstring() + (errno ? L": " + widen(std::generic_category().message(errno)) : L"");   // why, as replace_file says
                    else replace_file(sibling, done->path, error);   // the old file goes only once the new one is whole (error on a failure)
                    if (!error.empty()) std::filesystem::remove(sibling, ec);   // this writer's own, the old file untouched
                }
                if (!error.empty()) done->error = std::wstring(tr(Str::ErrorLut)) + error;
            }
        } catch (const std::exception& e) {
            done->error = std::wstring(tr(Str::ErrorLut)) + widen(e.what());
        }
        done->write_ms = ms(Clock::now() - t);
        if (report) report(*done);
    });
}

// Plan 22 (R95-1): the settled full render, as it is, on the Fit rectangle of the canvas now through snap_canvas (no monitor LUT, no
// card, marks or overlay), read back as 8-bit B,G,R,A; exactly one SnapImage per job, 0x0 when not taken (see the class comment).
void RenderThread::snap(const Job& job, FrameTimes& f) {
    Gpu& g = *gpu_;
    SnapImage s;
    s.generation = job.generation;
    s.settings = job.settings;
    s.gamut = gamut_;
    f.settings = job.settings;
    f.rendered = Clock::now();   // nothing renders
    bool sent = false;
    const auto send = [&] {
        sent = true;
        if (events_.snap) events_.snap(std::move(s));   // sent once: s is not read after (failed() runs only before)
    };
    const auto failed = [&] {
        s.bgra = {};
        s.img_w = s.img_h = s.width = s.height = 0;
        send();
    };
    try {
        // the last shown frame's extent (task 4 review: no ensure_extent, so a Snap never makes the swapchain again); minimised: not taken
        const int cw = shown_cw_, ch = shown_ch_, w = g.full.width(), h = g.full.height();
        const bool held = photo_ && photo_gen_ == job.generation && shown_ == Source::Full && !view_.minimised && !peeking_ && !peek_on() && !crop_mode_ &&
                          full_settings_ == job.settings && cw >= display::kCanvasMinSide && ch >= display::kCanvasMinSide;
        // the screen's Fit frame (zoom 1, centred, the inset): the canvas pixels whose centres lie in the image, sampled where it samples them
        display::FitInset inset = fit_inset();
        {
            std::lock_guard lk(mu_);
            if (border_ && border_->key.img_w == w && border_->key.img_h == h) inset.mx = border_->mx, inset.my = border_->my;
        }
        const display::CanvasView v = held ? display::fit_view(w, h, cw, ch, inset) : display::CanvasView{};
        const display::CanvasRect r = held ? display::image_rect(v, w, h, cw, ch) : display::CanvasRect{};
        if (r.w < display::kCanvasMinSide || r.h < display::kCanvasMinSide) {   // not taken (a smaller canvas would draw the background alone)
            send();
            return;
        }
        g.snap_canvas.draw(g.full.output(), display::CanvasSource::Encoded, w, h, 0, Mat3{}, display::sub_view(v, r), w, h, r.w, r.h);
        const VkDeviceSize bytes = VkDeviceSize(r.w) * VkDeviceSize(r.h) * 4;
        {   // read_canvas's path; released before the event (task 5: the picture is moved to the receiver, so one copy is held then)
            gpu::Buffer host(g.ctx, bytes, gpu::Memory::Host);
            gpu::copy_buffer(g.ctx, g.snap_canvas.pixels(), host, bytes);
            s.bgra.resize(size_t(bytes));
            std::memcpy(s.bgra.data(), host.data(), size_t(bytes));   // data() runs the recorded pass and the copy first
        }
        s.img_w = w, s.img_h = h;
        s.width = r.w, s.height = r.h;
        f.width = w, f.height = h;
        f.canvas = Clock::now();
        send();
    } catch (const std::exception& e) {   // as a Card's: a 0x0 reply, quietly; a lost device goes on to the rebuild
        if (!sent) failed();
        if (device_lost(e)) throw;
    } catch (...) {
        if (!sent) failed();
    }
}

// Plan 31 (R7, R9): as export_photo makes the open photo's pixels, for any photo; see the class comment.
void RenderThread::batch(Job& job) {
    Gpu& g = *gpu_;
    const auto start = Clock::now();
    const raw::LinearImage& img = job.photo->image;
    RenderSettings settings = job.settings;
    settings.output_space = std::string(colour_name(render_space(job.export_space)));   // P10-R23
    const auto render = [&](Pipeline& p) {
        std::unique_ptr<MaskPlanes> own;   // as a Thumb's: part ids are unique only in one photo
        if (!settings.masks.empty()) own = std::make_unique<MaskPlanes>(g.ctx);
        struct Unset {   // on every exit, before own goes: a borrowed pipeline has the screen's gamut again
            Pipeline& p;
            OutputGamut screen;
            ~Unset() {
                p.set_masks(nullptr, Mat3{}, 0, 0);
                p.set_output_gamut(screen);
            }
        } unset{p, gamut_};
        p.set_output_gamut(job.gamut);   // the run's, fixed when Export was pressed
        input_from(p, img, settings.geometry, settings.lens, settings.transform);
        const std::array<int, 2> u = job.photo->upright();
        set_masks_of(p, own.get(), settings, u[0], u[1], false);
        p.set_mask_view(-1);
        const auto out = framed_export_size(p.width(), p.height(), job.resize, settings.marks.border, settings.film).photo;
        return export_pixels(p, settings, resolve_marks({job.stamp_text}, capture_text(img.exif), settings, turn_of(img)), out,
                             grain_kept(job.keep_grain, settings, p.width(), p.height(), out), geometry_px(p, img, settings.geometry, settings.film_format_mm), false);
    };
    ExportPixels px;
    std::wstring error;
    std::exception_ptr lost;
    bool borrowed = false;
    const auto failed = [&](const std::exception& e) {
        px = {};
        error = std::wstring(tr(Str::ErrorExport)) + widen(e.what());
        if (device_lost(e)) lost = std::current_exception();
    };
    try {
        const PxSize size = geometry_size(img.width, img.height, settings.geometry);
        const uint64_t n = uint64_t(size.w) * uint64_t(size.h), want = batch_gpu_bytes(n, settings);
        bool room = gpu_room(want - std::min(want, g.batch_held));
        if (room) {
            sample_stats();   // the peak so far is kept: this job's own is measured
            g.ctx.reset_peaks();
            const uint64_t others = g.ctx.counters().device_bytes - g.batch_held;
            const bool fresh = g.batch_held == 0;   // its buffers only grow: later photos find those of the largest so far
            try {
                if (!g.batch) g.batch = std::make_unique<Pipeline>(g.ctx, *baked_);
                px = render(*g.batch);
                g.batch_held = g.ctx.counters().device_bytes - others;
                if (fresh) {
                    std::lock_guard lk(frames_mu_);
                    stats_.batch_bytes_per_px = double(g.ctx.counters().device_peak - others) / double(n);
                }
            } catch (const gpu::GpuMemoryShort&) {
                room = false;
            }
        }
        if (!room) {
            free_batch();
            borrowed = true;
            {
                std::lock_guard lk(frames_mu_);
                ++stats_.batch_borrowed;
            }
            try {
                px = render(g.full);
            } catch (const gpu::GpuMemoryShort&) {   // it keeps the size of the largest photo so far: once more at this one's own
                g.full.free_image(), g.full_held = 0;
                px = render(g.full);
            }
        }
    } catch (const gpu::GpuMemoryShort&) {
        px = {};
        error = tr(Str::ErrorGpuMemory);
    } catch (const std::exception& e) {
        failed(e);
        if (!lost) free_batch();   // its state after a throw is not kept for the next photo
    }
    job.photo.reset();   // img is gone from here: the run counts the decode's bytes as free once the pixels are with its writer (R10)
    job.batch_done(std::move(px), error);
    if (lost) std::rethrow_exception(lost);   // guarded(): the rebuild makes the screen again
    if (borrowed) {
        lent_ = true;
        bool lend;
        {
            std::lock_guard lk(mu_);
            lend = lend_;
        }
        if (!lend) restore_screen();   // g may be gone
    }
    sample_stats();
    std::lock_guard lk(frames_mu_);
    stats_.batch_job_max_ms = std::max(stats_.batch_job_max_ms, ms(Clock::now() - start));
}

// After a Batch borrowed the full pipeline (one that failed too). The window keeps its last frame; the next job finds the screen's render, or
// (nothing of photo_ on screen: its own Preview or Load comes) no input and no render known. While the render is made again nothing counts as
// shown: a throw here must not leave the run's photo to be drawn as the screen's.
void RenderThread::restore_screen() {
    lent_ = false;
    const bool peek = std::exchange(peeking_, false);
    const Source was = shown_;
    input_geo_.reset();
    input_lens_.reset();
    input_tf_.reset();
    full_settings_.reset();
    if (!photo_ || (was != Source::Full && was != Source::Preview)) return;
    shown_ = Source::None;
    try {
        load_inputs(screen_geo(settings_), settings_.lens, settings_.transform);
        render_full(peek ? peek_settings() : settings_);
    } catch (const gpu::GpuMemoryShort&) {   // the borrowed pipeline kept a larger photo's size: everything again at the screen's own
        return rebuild();
    }
    peeking_ = peek;
    shown_ = Source::Full;
    warm_pending_ = true;   // P12-R12: the preview has a new input
}

// P8-R15: the output on screen counted for the scopes card (see the class comment). A count of a full or preview
// render names its photo's generation: a View posted after another photo was opened still shows the one before.
void RenderThread::count_scope(FrameTimes& f, bool view) {
    const display::ScopePass p = scope_req_;
    if (view && p == last_scope_) return;
    if (full_area_ && shown_ == Source::Full) return;   // a part of the picture: the scopes stand still until the let-go (owner 2026-12-29)
    if (p == display::ScopePass::None) {
        last_scope_ = p;
        return;
    }
    ScopeData d;
    d.generation = f.generation;
    d.pass = p;
    if (shown_ == Source::Full || shown_ == Source::Preview) {
        const Pipeline& src = shown_ == Source::Full ? gpu_->full : gpu_->preview;
        gpu_->scopes.count(src.output(), src.width(), src.height(), p);
        const std::span<const uint32_t> c = gpu_->scopes.counts();
        const display::ScopeSamples g = display::scope_samples(src.width(), src.height());
        d.generation = photo_gen_;
        d.sw = g.sw, d.sh = g.sh;
        d.samples = d.sw * d.sh;
        d.counts.assign(c.begin(), c.end());
    }
    d.ends = ends_;
    last_scope_ = p;   // only once counted: after a throw the next View counts again
    f.scope = Clock::now();
    events_.scope(d);
}

// P8-R32: the full render shown is the photo's (Load, Release, rendered Export, rebuild); its settings' ends when they
// are not the ones ends_ holds. ends_key_ is empty while measuring, so a throw measures again next time.
void RenderThread::update_ends(FrameTimes& f) {
    if (shown_ != Source::Full || ends_key_ == f.settings) return;
    const auto t = Clock::now();
    ends_key_.reset();
    ends_ = measure_ends(gpu_->ends, f.settings, photo_->image.as_shot_xy);
    ends_key_ = f.settings;
    f.ends_ms = ms(Clock::now() - t);
}

// The canvas pass's pixels (w x h, B,G,R,A) through a host buffer; data() runs the recorded pass and the copy first.
NavImage RenderThread::read_canvas(uint64_t generation, int w, int h) {
    Gpu& g = *gpu_;
    NavImage n;
    n.generation = generation;
    n.width = w;
    n.height = h;
    const VkDeviceSize bytes = VkDeviceSize(w) * VkDeviceSize(h) * 4;
    gpu::Buffer host(g.ctx, bytes, gpu::Memory::Host);
    gpu::copy_buffer(g.ctx, g.canvas.pixels(), host, bytes);
    n.bgra.resize(size_t(w) * size_t(h));
    std::memcpy(n.bgra.data(), host.data(), bytes);
    return n;
}

int RenderThread::fit_inset() {
    std::lock_guard lk(mu_);
    return inset_;
}

// P8-R11: a View runs no Navigator pass, so pixels() still holds the frame just presented; copied to a host buffer.
void RenderThread::capture(const FrameTimes& f) {
    std::function<void(const NavImage&)> done;
    {
        std::lock_guard lk(mu_);
        done = std::exchange(capture_, nullptr);
    }
    if (done) done(read_canvas(f.generation, f.canvas_w, f.canvas_h));
}

// P6-R6, D3.4: the LUT for the monitor under the canvas, built again only when the monitor, its profile path, the file's
// time or the colour mode changed. Automatic colour management or HDR: no LUT (identity) and a status line. True when
// changed.
bool RenderThread::update_lut() {
    Monitor k{display::monitor_info(canvas_), {}};
    std::error_code ec;
    if (!k.info.profile.empty()) k.time = std::filesystem::last_write_time(k.info.profile, ec);
    if (monitor_ == k) return false;
    monitor_ = k;
    display::DisplayLut lut = display::identity_lut(2);
    if (k.info.mode != display::ColorMode::Sdr) {
        status(std::wstring(tr(Str::StatusLutOff)));
    } else if (!k.info.profile.empty()) {
        try {
            lut = display::build_display_lut(k.info.profile);
        } catch (const std::exception& e) {
            status(std::wstring(tr(Str::ErrorMonitorProfile)) + widen(e.what()));
        }
    }
    gpu_->canvas.set_lut(lut);
    ++lut_gen_;
    return true;
}

}  // namespace otaru::app
