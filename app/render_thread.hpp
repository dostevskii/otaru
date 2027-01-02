#pragma once
// The GPU thread (plan 6 task 8; research D5.1, D7, D3.4). It owns everything Vulkan: gpu::Context(present = true),
// the full and the preview Pipeline (and the 2x1 ends Pipeline, P8-R32, the cards' Pipeline, P11-R11, the thumbnails', P14b-R3), the Canvas,
// the Scopes and the Presenter. It runs the jobs of a Schedule one at a time: render, canvas pass, present. Other
// threads post jobs, report a monitor change and read the frame log; results go out through RenderEvents. No window
// system here: the canvas is a native handle.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <future>
#include <optional>
#include <vector>

#include "app/border_screen.hpp"
#include "app/export_write.hpp"   // ExportDone, ExportPixels
#include "app/schedule.hpp"
#include "app/scopes.hpp"
#include "app/view.hpp"
#include "display/canvas.hpp"
#include "display/display_color.hpp"
#include "display/scopes.hpp"
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/lens.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// plan 20 (P20-R4, P20-R9): the lens the full input was made through. profile: the photo's own profile when a lens map was made
// (lens_acts), else null (no lens: today's input); eff: the settings' lens().effective() with a profile, else LensCorrection{.profile = false}.
// Plan 20b (P20b-R10): a photo with no profile whose Manual tab acts: profile null, eff the settings' lens.effective(nullptr).
// Made by RenderThread::input_lens_of, so that every input without a lens map is the same value.
struct InputLens {
    const LensProfile* profile = nullptr;
    LensCorrection eff = LensCorrection{.profile = false};
    friend bool operator==(const InputLens&, const InputLens&) = default;
};

// A Lut job's end (plan 15 task 3): the bake and the .cube file's write.
struct LutDone {
    std::filesystem::path path;
    std::wstring error;      // empty: written; else the status line to show
    double bake_ms = 0;      // configure + render + the CPU finish
    double write_ms = 0;     // the writer thread's part (the text and the atomic write)
};

// One job of the GPU thread (an Export only when it rendered the full pipeline and showed the screen again), steady_clock. event: the job's input event (epoch: none). start: the
// job taken from the schedule; rendered: configure + render_gpu done (= start for a job without a render); canvas:
// the canvas pass finished on the GPU; presented: vkQueuePresentKHR returned, epoch when nothing was shown
// (minimised, 0x0 canvas).
struct FrameTimes {
    JobKind kind = JobKind::View;
    uint64_t generation = 0;
    int width = 0, height = 0;   // the drawn source: embedded JPEG, preview render or full render; 0x0: background only
    int canvas_w = 0, canvas_h = 0;   // the presented swapchain extent (device px); 0x0 when nothing was presented
    std::chrono::steady_clock::time_point event, start, rendered, canvas, presented;
    std::chrono::steady_clock::time_point scope;   // its counts on the host (P8-R15); epoch: no scope step
    // What the source on screen was rendered with: the full pipeline's settings while the full render is shown, else
    // the screen's (the preview's for a Drag).
    RenderSettings settings;
    // P10-R2: the output gamut the GPU thread held for this job (a render in it renders in it; a View draws the last
    // render again)
    OutputGamut gamut = OutputGamut::Oklch;
    // P8-R32: the ends measured for this job (after its present, so in the frame log only, not in the frame event);
    // 0: not measured
    double ends_ms = 0;
    uint64_t overlay = 0;   // the Overlay::generation drawn over this frame's picture (P8-R29); 0: none drawn
    // P11-R16: this job rendered the "before" picture (the preview pipeline with History::start(), copied to before_): the
    // first draw with the split on, or after the photo, those settings, the gamut or the preview size changed. A Drag never.
    bool before_rendered = false;
    bool split = false;   // the before / after split was drawn in this frame (the "before" picture to the left of the middle)
    bool wipe = false;    // Image Wipe: the second picture was drawn over this frame's
    bool lens_src_built = false;   // plan 21 task 4b: this Drag frame built lens_src_ (a photo's first warp Drag before the idle step did)
    bool part = false;   // 0.1.1: a Drag at 100 % that made only the part of the full render on screen; the scopes were not counted
};

// The Navigator's picture (P7-R14): the source on screen fitted into the box set_navigator_box() gave, through the
// canvas pass (the same monitor LUT), read back to the host.
struct NavImage {
    uint64_t generation = 0;
    RenderSettings settings;      // what the picture was rendered with (as FrameTimes::settings)
    int width = 0, height = 0;    // 0x0: nothing to show (no photo)
    // B,G,R,A bytes per pixel (QImage::Format_RGB32 on little-endian), through the monitor LUT
    std::vector<uint32_t> bgra;
};

// A Card job's picture (P11-R11): the card pipeline's render filling card_w x card_h device px (the middle of the
// photo, as SpektraLab's scaledToFill), through the canvas pass (the monitor LUT, CanvasCard{}, no overlay) like the
// Navigator's, read back. 0x0: not rendered (its photo was not the one loaded, or failed: an error, Task 7 review I1).
// Every Card job that was taken gets exactly one CardImage.
struct CardImage {
    uint64_t generation = 0, key = 0;   // the Job's generation and card_key
    int width = 0, height = 0;
    std::vector<uint32_t> bgra;   // as NavImage::bgra
    bool failed = false;          // the render threw (bad settings, GPU error, a failed rebuild); 0x0
};

// A Thumb job's picture (P14b-R3): the thumbs pipeline's output read back as 8-bit B,G,R,A (A = 255), the export's rounding,
// before the canvas pass and the monitor LUT (research 5.7): the settings' output space (sRGB). Every Thumb job that was
// taken gets exactly one; 0x0 and failed when its render threw or the open photo it names is not the loaded one.
struct ThumbImage {
    uint64_t generation = 0, key = 0;   // the Job's generation and thumb_key
    int width = 0, height = 0;
    std::vector<uint8_t> bgra;   // width*height*4
    bool failed = false;
};

// plan 22 (R95-1)
struct SnapImage {   // a Snap job's picture: the Full output on the Fit rectangle, 8-bit B,G,R,A (A = 255), sRGB-encoded, no monitor LUT, no marks
    uint64_t generation = 0;
    int img_w = 0, img_h = 0;      // the Full output's size
    int width = 0, height = 0;     // the picture's; 0x0: not taken (the render on screen was not the job's, a peek, crop mode, a small canvas)
    std::vector<uint8_t> bgra;
    RenderSettings settings;       // the job's (the render it shows); its tag is made from this
    OutputGamut gamut = OutputGamut::Oklch;
};

// P8-R29: a picture over the screen's canvas (the I info overlay), premultiplied B,G,R,A (QImage's
// Format_ARGB32_Premultiplied bytes), device px at (x, y) in the canvas; w == 0: none. generation: the photo it
// describes (final fix 2, M3). P11-R13: two slots; the second is drawn over the first.
enum class OverlaySlot { Info, Zoom };
struct Overlay {
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint32_t> bgra;
    uint64_t generation = 0;
};

// The RGB readout's answer (spec item 144): the shown picture's value (output-encoded, 0..1) where set_probe pointed; none: no render of
// that photo is on screen.
struct ProbeValue {
    uint64_t generation = 0;
    std::optional<Vec3> rgb;
};

// Image Wipe (owner 2027-01-01): photo B's whole render, 8 bits a channel, drawn by the canvas pass as the open photo is.
struct WipePicture {
    int w = 0, h = 0;
    std::vector<uint32_t> bgra;   // w * h, B,G,R,A (A = 255), sRGB-encoded, before the monitor LUT
};

// What the GPU thread (and its export writer thread) reports. Called on those threads; each must return at once (the
// MainWindow queues the value to the UI thread, P7-R3). All nine are set.
struct RenderEvents {
    std::function<void(const FrameTimes&)> frame;        // a frame was presented
    // Final fix 2 (M1): a job other than a View ran and is in the frame log, but presented nothing (minimised, a 0x0
    // canvas, or both present attempts failed), so no frame came for it
    std::function<void()> unshown;
    std::function<void(const std::wstring&)> status;     // a status line (LUT off, device lost, GPU error)
    std::function<void()> export_started;                // the GPU thread took an Export job from the schedule
    std::function<void(const ExportDone&)> export_done;  // an Export finished (written or failed)
    std::function<void(const NavImage&)> navigator;      // after a Load, Release, Preview, rendered Export or rebuild
    std::function<void(const ScopeData&)> scope;         // after each scope step (P8-R15)
    std::function<void(const CardImage&)> card;          // after each Card job (P11-R11)
    std::function<void(const ThumbImage&)> thumb;        // after each Thumb job (P14b-R3)
    std::function<void(const LutDone&)> lut_done;        // a Lut job finished (written or failed); may be empty
    std::function<void(const ProbeValue&)> probe;   // set_probe's answers; may be empty
    std::function<void(SnapImage&&)> snap;   // every taken Snap job gets exactly one, 0x0 when not taken (plan 22); may be empty; the receiver may keep it
};

// Jobs (research D5.1, P6-R4, P6-R11):
// - Preview: the embedded JPEG to a Device buffer, drawn as Bgra8 with its flip, stretched onto the RAW's rectangle.
//   Nothing (no frame) once the Load of its generation ran (P9-R13: a late Preview never covers the film render).
// - Load: full set_input (from the host ACES the LoadedPhoto keeps), preview set_input_downscaled(preview_long_side
//   at the canvas extent now), full configure + render_gpu, shown fitted. Its settings are replaced by those of a
//   Drag/Release of the same generation that arrived while the photo was still decoding (posted after the open).
//   P11-R9: a Load with Job::ae_ev waits for it once its inputs are set, before configure (see Job::ae_ev).
//   A Load without a photo (it could not be loaded) shows the background alone (FrameTimes 0x0); the photo's kept
//   Drag/Release settings are dropped.
// - Drag: preview configure + render_gpu, shown on the full image's rectangle; the preview input is made again first
//   when the canvas extent now gives another preview_long_side. In the 100 % view the full pipeline renders it (owner
//   2026-12-29), but for a mask being painted or moved. Release: full configure + render_gpu, shown.
//   P12-R12 (plan 12 task 10): once a Load is shown and nothing else is waiting, the preview renders the Load's settings once,
//   shown nowhere, so the first Drag finds its buffers and stage cache made (a cold first Drag frame took 37 to 41 ms).
//   Both are ignored (settings kept for the Load) until their photo is loaded, and dropped when it could not be.
// - View: the last shown source drawn again (the background alone before the first one), fitted or at zoom x 100 %
//   around centre_* (display::one_to_one_view). bypass (`\`, P-N5): once the photo is loaded and has a film, the last
//   settings with film None (and ae_ev 0) rendered by the pipeline on screen: the full one, kept until `\` is let go
//   (then the film render again, about a K2-cached print render); during a drag the preview (each Drag renders it
//   instead of the film preview; a View renders it again when `\` changes mid-drag). A photo with film None shows itself.
//   M3: while `\` stays on, each Release, Load and rendered Export renders the full photo twice (the film, then None).
// - Card (P11-R11; the schedule runs it only when nothing else is ready): the card pipeline's input is made once per
//   loaded photo, at its first Card (set_input_downscaled(full, kCardLongSide): opening a photo pays nothing for
//   cards), then configure(the job's settings) + render_gpu, the canvas pass fills card_w x card_h (card_view), read
//   back and sent as a CardImage. A Card of a photo not loaded (or that could not be) sends a 0x0 CardImage; one that
//   throws sends a 0x0 failed one, and the error goes on as any job's (status line, or the rebuild after a device
//   loss; a failed rebuild drops the job with a failed CardImage too). Nothing is shown and nothing on screen changes
//   (settings_, the full and preview pipelines, the canvas's last frame are the screen's); it is in the frame log
//   (start, rendered: configure + render_gpu done, canvas: the picture on the host; presented epoch) but sends no
//   frame and no unshown.
// - Thumb (P14b-R3; the schedule runs it only when nothing else, a Card included, is ready): the thumbs pipeline (as the
//   cards') renders the job's settings at ThumbCache::long_side. Its input: with Job::photo null the open photo's,
//   set_input_downscaled(full, long_side), made once per loaded photo at its first Thumb; else Job::photo's already
//   reduced image (set_input_reduced with thumb_source_long_side). The output is read back (read_output) and made 8-bit
//   on the host as a ThumbImage; no canvas pass. A Thumb of an open photo not loaded, or one that throws, sends a 0x0
//   failed ThumbImage; errors go as a Card's (only a lost device goes on to the rebuild; a failed rebuild sends a failed one
//   too). Nothing is shown and nothing on screen changes; it is not in the frame log (log_thumbs: a self-test's, then as a Card, canvas: the picture on the host).
// - Lut (plan 15 task 3, P15-R3; the schedule runs it after View and before Card and Thumb): bake_lut of the job's settings and
//   spec on a pipeline of its own (made at the first Lut, no input of any photo: the grid is its input), in the gamut held, then
//   the .cube text written on the writer thread through "<path>.otaru-replace" and replace_file, as an Export's (an existing
//   file only with Job::lut.replace; the old file goes only once the new one is whole; no Qt object on that thread, task 8a fix). Reads no photo and shows nothing; every Lut gets one lut_done, an error included.
// - Snap (plan 22, R95-1; the schedule runs it only when nothing else, a Thumb included, is ready): the full pipeline's output as it
//   is (nothing renders) drawn by a second Canvas whose LUT is never set (no monitor LUT; CanvasCard{}, no marks, no overlay) on the
//   Fit rectangle of the last presented frame's extent: image_rect(fit_view(full size, extent, inset)), sampled through sub_view at exactly the screen's
//   Fit frame positions; read back as 8-bit B,G,R,A through one Host buffer (released before the event) and sent as a SnapImage
//   (img_w x img_h the full output's, width x height the rectangle's). Not taken (a 0x0 SnapImage): no photo, the job's photo is
//   not the loaded one, the screen does not show the full render, minimised, the `\` or negative picture is held or asked for, crop mode, the
//   full output does not hold exactly the job's settings, or the canvas is under kCanvasMinSide on a side. An error sends a 0x0 one
//   quietly (a lost device goes on to the rebuild; a failed rebuild sends one too). Nothing is shown; it is in the frame log
//   (kind Snap, width x height the full output's when taken; start = rendered, canvas: the picture on the host), no frame, no unshown.
//   GPU memory: the second canvas's pixel buffer, one Fit rectangle's (kept, grown as the screen's own).
// - Export (P6-R9): export_started, then the full render with the job's settings, their output_space the colour_name of
//   Job::export_space (P10-R23; the last full render when it used exactly those), read back; the writer thread writes
//   the file with that space's profile (export_icc, data_dir() / "icc") and reports export_done (plan 30 R6: right before writing,
//   Job::collision decides on the final path: a new name, Skip (ExportDone::skipped), or Overwrite written beside it through
//   "<path>.otaru-replace" and replace_file, P8-R33; a library photo is never overwritten). When the full
//   pipeline then no longer holds the screen's settings they are rendered again and shown. Not loaded yet: a failed
//   export_done.
// - Batch (plan 31 task 2, R7..R9; the schedule runs it only when nothing else is ready and the hand has been still for kBatchQuiet): one
//   photo of an export of many, Job::photo, made as an Export makes the open one (input_from, set_masks_of with a MaskPlanes of its own
//   for the job, resolve_marks, export_pixels), so its file is the same to the bit; the pixels go to Job::batch_done, which the run's writer
//   gives to write_export. It renders on a pipeline of its own (Gpu::batch, made at the first Batch, freed by drop_batches), when
//   gpu_room says there is room beside the screen's and the other programs'. Without room that pipeline is freed and the screen's full pipeline
//   is borrowed: nothing is drawn, and right after the answer (while lend_screen is on: once, later) the screen's input and render are made
//   again in it; short of memory for that (the pipeline has grown to a larger photo's size), everything is made again at the screen's own size,
//   as after a lost device (rebuild). Short in the borrowed one too (GpuMemoryShort): ErrorGpuMemory for this photo alone. An input or a render for the screen that would leave too little beside Gpu::batch
//   frees it first; one that is short while it is held frees it and is tried once more (with_room). It renders in Job::gamut, the run's,
//   taken once when Export was pressed, never in the screen's. It is not in the frame log, sends no frame and no unshown; a lost
//   device goes on to the rebuild after the answer; a failed rebuild answers with its error.
// Nothing is presented while the view is minimised; jobs still run. present() false: drawn and presented once more.
// Every draw of the screen carries set_overlay's picture over the canvas (P8-R29) while the source shown is that
// Overlay's generation's (its embedded preview or its render; final fix 2, M3: never over the photo before); the
// Navigator pass and the export never do.
// Marks (P11-R13..R16): ViewState::marks (a View's) are drawn by the canvas pass over every draw of the screen: the guide
// lines and the aspect mask in image space (so they follow the photo at fit, 100 % and panning), the clipping cover (the
// print's ends_, Encoded sources only) and the before / after split; the Navigator pass, the cards and the export draw
// none. The split's left side is `before_`, the preview pipeline rendered with the History::start() that the newest View,
// Drag or Release asked for (Job::before), copied once into a buffer of its own (preview size) when a frame is drawn with the
// split on and the photo, those settings, the gamut or the preview size differ from what it holds. It is no undo step.
// The preview pipeline is the screen's during a Drag, so no Drag frame renders it (the split waits for the next Release),
// and the render leaves the preview's stage caches holding the "before" settings: the first Drag after it renders from
// the input.
// Navigator (P7-R14): after a Load, Release, Preview or rendered Export has been shown (its frame reported; while
// minimised, after the job all the same, so the Navigator is right on restore), and after a rebuild's render, the
// source is drawn once more, fitted, at the Navigator's side and sent as a NavImage (0x0 when no photo is shown). Never
// after a Drag or View, so drag frames never wait for it, except the View whose show() brought the film render back
// after `\` (see below).
// Scope step (P8-R15): after show() and before the Navigator pass, every job that showed something (a rebuild too), a
// View only when set_scope's request differs from the last count's pass (None at the start and after a rebuild). A
// None request counts nothing and sends nothing. Otherwise the full or preview pipeline on screen has its output()
// counted (display::Scopes). Else (no photo, embedded preview) the ScopeData has no samples; then FrameTimes::scope
// and RenderEvents::scope. Not in the frame's times: it delays the next job instead.
// `\` (spec 9장): the scopes and the Navigator show the developed (film) picture, never the `\` one. A job whose full
// render is replaced by the `\` picture measures its ends, counts and draws the film render first (film_readers, before
// that frame's present); while the `\` picture is on screen nothing counts or draws (a drag with `\` on neither); the
// View that brings the film render back counts it and draws the Navigator whatever the request.
// Ends (P8-R32, owner check S1): every ScopeData carries the print's ends (measure_ends on a third Pipeline; the film
// constants are shared per process, shared_filming: the first use of a film pays that precompute) of the settings last
// measured. They are measured after a Load (always: a new photo), a Release, a rendered Export and a rebuild whose
// shown settings differ from the last measured ones, after show() and before the scope step, so that job's count
// carries its own ends (pre-flight 3 F59; FrameTimes::ends_ms). A Drag uses the last ends. The ends carry the screen's
// mean glare (measure_ends: glare at its mean, no grain, no spatial effects; Task 20 fix round 1), so the half-bin
// windows sit on the screen's mean black (pre-flight 3 F60).
// Output gamut (P10-R2, pre-flight 23, F5): before each job (and a rebuild's render) the GPU thread takes the gamut
// set_output_gamut asked for; when it differs from the one it holds, it goes on the full, preview, ends, cards and
// thumbs pipelines, and the full render and the ends are unknown again (full_settings_, ends_key_ emptied), so the next
// Release, Export or Load renders and measures in it. Every render of a job uses the gamut held when it was taken (a Batch: Job::gamut).
// Masks (plan 24 task 6, P24-R3, R6, R10, R13): every render of the open photo (preview, Load, Drag, Release, the before picture, Export,
// its Thumb) sets the job's settings' masks first (set_masks_of: mask_frame of the geometry its input was made through, crop mode's
// uncropped view included, and the photo's FULL upright size, LoadedPhoto::upright(), also for a preview or a thumbnail) on one
// MaskPlanes of the Gpu, shared by those renders. A Thumb of a reduced photo (Job::photo) uses a MaskPlanes of its own for that job (part
// ids are unique only in one photo). After every job the shared planes are trimmed to the open photo's masks; a Load of another photo
// frees them all before it renders (a reload of the same file keeps its live ones); plane() never frees. Job::mask_view (Load, Drag,
// Release) goes to the pipeline whose render is shown (the full one, or the preview of a Drag or of show()'s `\` re-render), -1 elsewhere;
// its m is Pipeline::mask_view() of the pipeline draw() reads. Cards, the ends, the eyedroppers (pick_probe) and the LUT render no masks.
// A thrown error goes to the status line; one whose text holds "VkResult -4" (device lost) rebuilds every Vulkan
// object, renders the photo again and says so on the status line. When that rebuild fails, the error goes to the status
// line and the thread keeps taking jobs: each first tries the rebuild again, and is dropped while it fails (an Export
// then reports its failure).
// plan 29 task 5 fix round 1: a self-test hook set on the UI thread and called on the GPU thread, both under one lock: once an assignment
// (`= {}` too) returns, the old function is not running and never runs again (the locals it captured may go)
template <class Sig>
class LockedHook {
public:
    LockedHook& operator=(std::nullptr_t) {
        std::lock_guard lk(mu_);
        fn_ = nullptr;
        return *this;
    }
    template <class F>
    LockedHook& operator=(F&& f) {
        std::function<Sig> g(std::forward<F>(f));
        std::lock_guard lk(mu_);
        fn_ = std::move(g);
        return *this;
    }
    explicit operator bool() const {
        std::lock_guard lk(mu_);
        return bool(fn_);
    }
    template <class... A>
    void operator()(A&&... a) {
        std::lock_guard lk(mu_);
        if (fn_) fn_(std::forward<A>(a)...);
    }

private:
    mutable std::mutex mu_;
    std::function<Sig> fn_;
};

class RenderThread {
public:
    // Loads Baked on the calling thread (std::runtime_error when the data is missing), then starts the GPU thread,
    // which creates the Vulkan objects; if that fails it reports a kErrorGpu status and ends (posted jobs never run).
    // canvas: the native window the swapchain shows in (an HWND on Windows); it must outlive the RenderThread.
    RenderThread(uintptr_t canvas, RenderEvents events, bool validate);
    // Stops and joins: a running job finishes first; the Vulkan objects go on the GPU thread. The window thread calls
    // stop() and processes events until finished() before this (see MainWindow::stop_rendering).
    ~RenderThread();
    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    void post(Job job);        // UI or loader thread; never blocks on the GPU. A Batch after stop() (or without a GPU) is dropped
    // Any thread (plan 31 task 2), at a run's end (a normal one too) or cancel: the waiting Batch jobs are destroyed unrun (their batch_done is
    // never called; their destructors run on the caller), and once the running one has ended the GPU thread frees the run's pipeline. Only what
    // was posted before it: call it once nobody posts any more (the run's decoders joined), or a later Batch makes the pipeline again and it stays
    void drop_batches();
    // Any thread (plan 31 task 7): while a run blocks the app nobody needs the screen's pipeline, so a Batch that borrowed it leaves it lent. The
    // screen's input and render are made again once: before any job but a Batch, and at false or drop_batches (which turns it off; then the run's
    // pipeline and the borrowed one's buffers, as large as the largest photo borrowed, go first)
    void lend_screen(bool on);
    // Any thread; one atomic: the hand moved in Develop. No waiting Batch starts for kBatchQuiet from now (Schedule::touched)
    void touched() { touched_ = std::chrono::steady_clock::now(); }
    // Any thread: how many times the monitor LUT was replaced (a monitor, profile or colour-mode change, or a rebuilt
    // device); the card pictures are made through it, so MainWindow drops them when this moves (P11-R12)
    uint64_t lut_generation() const { return lut_gen_; }
    void monitor_changed();    // the GPU thread re-reads display::monitor_info(canvas) and the profile's file time and
                               // rebuilds the LUT when one changed (P6-R6), then redraws
    // Any thread: the NavImage fitted into w x h device px from the next Navigator pass on (Task 6 fix round 1: the
    // Navigator's fixed box); 0 in either sends 0x0. One atomic, so the GPU thread never reads half of a change.
    void set_navigator_box(int w, int h) {
        nav_box_ = uint64_t(uint32_t(std::max(w, 0))) << 32 | uint32_t(std::max(h, 0));
    }
    // Any thread (P8-R4): the screen's draws use this card, and a fitted view keeps the photo inset_px device px
    // inside the canvas on every side (display::fit_view; the drag preview's size follows), from the next frame on (no
    // redraw of its own); the Navigator pass keeps CanvasCard{} and no inset.
    void set_canvas_card(const display::CanvasCard& c, int inset_px) {
        std::lock_guard lk(mu_);
        canvas_card_ = c;
        inset_ = inset_px;
    }
    // Any thread (plan 35): the film border of the Fit view (null: none). A frame whose picture has the ring's size is placed with
    // its margins, and on a canvas of the ring's size carries it; no redraw of its own.
    void set_border(std::shared_ptr<const BorderRing> ring) {
        std::lock_guard lk(mu_);
        border_ = std::move(ring);
    }
    // Any thread: ViewMarks::wipe's picture B (null: none, its GPU memory goes at the next frame); no redraw of its own. Drawn over the open photo's
    // render (never its embedded preview, nor in crop mode or with the Guided tool)
    void set_wipe_picture(std::shared_ptr<const WipePicture> p) {
        std::lock_guard lk(mu_);
        wipe_ = std::move(p);
    }
    // Any thread (P8-R29, P11-R13): the screen's draws of its generation's picture carry the slot's from the next frame on
    // (uploaded once per call; no redraw of its own); the Navigator pass never does.
    void set_overlay(OverlaySlot slot, Overlay o) {
        std::lock_guard lk(mu_);
        overlay_[size_t(slot)] = std::move(o);
        ++overlay_set_;
    }
    // Any thread (atomic): the scope the next counting job counts (P8-R15); None: the card is folded or hidden.
    void set_scope(display::ScopePass p) { scope_req_ = p; }
    // UI thread (atomic): the open catalog's output gamut (P10-R2); the GPU thread puts it on full, preview, ends and
    // the export render before its next job (no redraw of its own); FrameTimes::gamut says which one a frame used.
    void set_output_gamut(OutputGamut g) { gamut_req_ = g; }
    // Asks the GPU thread to stop after its running job; never blocks. finished() turns true once it has destroyed its
    // Vulkan objects (swapchain and surface included). Until then the canvas window's thread must keep processing
    // events: a driver may send messages to that window while its swapchain or surface is created or destroyed.
    void stop();
    bool finished() const { return finished_; }
    bool ready() const { return ready_; }            // the Vulkan objects exist (false after a failed rebuild)
    const Baked& baked() const { return *baked_; }   // read-only, any thread
    static constexpr size_t kFrameLog = 4096;
    std::vector<FrameTimes> frames() const;   // the last kFrameLog jobs, oldest first; any thread
    // Self-tests; any thread. Taken on the GPU thread after each logged job: the highest budget_usage of this process
    // so far (VK_EXT_memory_budget, DEVICE_LOCAL heaps, MiB; -1 without the extension), the highest sum of its live
    // Device buffers so far, inside jobs too (gpu::Counters::device_peak, MiB; P8-R31) and the validation errors.
    struct GpuStats {
        double budget_usage_mib = -1;
        double device_peak_mib = 0;
        double device_now_mib = 0;   // gpu::Counters::device_bytes after the last logged job (plan 16b task 3)
        uint32_t validation_errors = 0;
        std::optional<Vec3> haze_light;   // plan 21 task 4 (self-tests): the full pipeline's Dehaze air light of its last render (Pipeline::last_haze_light)
        uint64_t plane_dabs = 0, plane_rebakes = 0;   // plan 29 task 5 (self-tests): the shared MaskPlanes' Counters after the last logged job
        // plan 31 task 2: the longest Batch job (its own render, or the borrowed one with the screen's again); the most GPU bytes that
        // the last Batch to start on an empty pipeline of the run's own took per pixel of its input; how many Batch jobs borrowed the screen's
        double batch_job_max_ms = 0, batch_bytes_per_px = 0;
        int batch_borrowed = 0;
        double gpu_others_mib = -1;   // plan 31 task 5: what the other programs held of the card when a run last asked; -1: not known
    };
    GpuStats gpu_stats() const;
    // Self-tests (plan 31 task 2); any thread: gpu::Context::limit_budget_for_test from the next job on; 0: off
    void limit_gpu_budget_for_test(uint64_t bytes) { budget_limit_ = bytes; }
    // Self-tests; any thread: the next export throws std::runtime_error on the writer thread, right before the file is written
    void fail_next_export_for_test() { fail_export_ = true; }
    std::function<void()> export_write_hook_for_test;   // self-tests: called on the writer thread of the next exports, right before the target is checked (set while none is queued)
    std::function<void()> export_swap_hook_for_test;    // the same, for an Overwrite: after the file is written beside the old one, before the last photo check
    std::function<void()> export_meta_hook_for_test;    // self-tests: called on the GPU thread right before the next exports' metadata is put together (set while none is queued)
    // Any thread but the GPU thread's (the eyedropper, P12-R7): the output-encoded pixel (x, y) of the picture on screen, read on the GPU thread
    // from the pipeline that drew it (Pipeline::read_pixel: the full render's size when it is shown, else the drag
    // preview's, FrameTimes::width and height). (width, height) is the size of the render the caller mapped (x, y) against
    // (the last frame's FrameTimes::width and height): a Release can swap the preview for the full render between the click
    // and the serve, and the pixel is then not the one clicked. nullopt: the photo of `generation` is not the loaded one,
    // nothing of it is on screen, the render on screen is not width x height, (x, y) is outside it, the thread stopped, or
    // 5 s passed. The request has the View's priority: it is served when no other job is ready and no Release is waiting
    // (so not while a Release is pending after a drag; it can still be served between two frames of a drag, whose Release
    // is not made yet). Blocks the caller until then: call it from a click handler, never during a drag.
    std::optional<Vec3> pixel_at(uint64_t generation, int width, int height, int x, int y);
    // Any thread (the RGB readout, spec item 144): the place of the photo of `generation` to read, until the next call; none: nothing. Never
    // blocks: RenderEvents::probe gets the mean of the shown render's pixels in it (left of the before / after split: the before picture's)
    // between two jobs, now and again after each job that may have changed the picture. Only the newest place is read.
    void set_probe(uint64_t generation, const std::optional<PictureArea>& at);
    // Self-tests (window pictures, P8-R11): after the next View frame is presented, its canvas pixels (the presented
    // extent, B,G,R,A as a NavImage of that frame's generation) go to `done` on the GPU thread. Any thread; one at a
    // time.
    void capture_view(std::function<void(const NavImage&)> done) {
        std::lock_guard lk(mu_);
        capture_ = std::move(done);
    }
    // Self-tests: set before the photo is opened; called on the GPU thread with the read-back full output each time a
    // Load, a Release or an Export (one that rendered) is about to show a new full render: the screen's settings.
    LockedHook<void(JobKind, std::span<const float>)> on_full_pixels;
    // 0.1.1 (self-tests): the canvas pixels of every Drag, Release and View frame just presented, on the GPU thread
    LockedHook<void(const FrameTimes&, const NavImage&)> on_canvas;
    // plan 24 task 11 (self-tests): as on_full_pixels, with the full render's kept mask m (Pipeline::mask_view, W x H floats read back in strips)
    // when that render kept one
    std::function<void(std::span<const float>)> on_mask_view;
    // Self-tests: set before the first job; true: Thumb jobs are in frames() too. Off by default: a library of thousands of
    // thumbnails would push the photo's own frames out of the kFrameLog entries.
    std::atomic<bool> log_thumbs{false};
    // Self-tests (plan 20 task 4); any thread. Called on the GPU thread with the full pipeline's input (w x h x 3 floats, read back from
    // the device in strips) each time the full input was made (load_inputs): a Load, a Release or Export that needed another input, a
    // View into or out of crop mode. Empty: none read. The hook is replaced under a lock; the call is not.
    using FullInputHook = std::function<void(int w, int h, std::span<const float>)>;
    void set_on_full_input(FullInputHook h) {
        std::lock_guard lk(mu_);
        on_full_input_ = std::move(h);
    }
    // Self-tests (plan 20 task 4): how often each input was made, the Drag frames that made the preview's input from lens_src_ (the lens
    // approximation, P20-R9), and the pixels of lens_src_ (0: none held)
    struct InputStats {
        uint64_t full = 0, preview = 0, lens_frames = 0;
        size_t lens_src_px = 0;
        uint64_t lens_src_builds = 0;   // final review I3: how often lens_src_ was built (a Drag from Distortion 0 must not build it)
        uint64_t deferred_cards = 0;    // plan 21 (P21-R12): card or thumbnail jobs of the open photo answered "not now" during a warp Drag series
    };
    InputStats input_stats() const {
        return {full_makes_, preview_makes_, lens_frames_, lens_src_px_, lens_src_builds_, deferred_cards_};
    }
    // Self-tests (plan 21 task 3, C1): false makes the card and thumbnail jobs of the open photo run during a warp Drag series (the stall that
    // plan 20 left); true (the default) is the shipped behaviour. Any thread.
    void set_defer_cards_for_test(bool on) { defer_cards_ = on; }

private:
    struct Gpu;
    enum class Source { None, Embedded, Preview, Full };   // what the canvas shows
    struct Monitor {
        display::MonitorInfo info;
        std::filesystem::file_time_type time{};   // the profile's
        friend bool operator==(const Monitor&, const Monitor&) = default;
    };
    void run();
    struct PixelRequest {
        uint64_t generation;
        int width, height, x, y;   // the render the caller mapped against, and the pixel in it
        std::promise<std::optional<Vec3>> done;
    };
    std::optional<PixelRequest> take_pixel_request();   // under mu_
    void serve_pixel(PixelRequest& r);
    void serve_probe(uint64_t generation, const PictureArea& at);
    void end_pixel_requests();   // stop_ set, every waiting request answered with nullopt
    void guarded(const std::function<void()>& work);
    void run_job(Job& job);   // not const: a Batch lets go of its photo before it answers
    bool export_photo(const Job& job);   // true when the full pipeline rendered (show the screen again)
    void render_full(const RenderSettings& s);   // with the photo's stamp text
    void render_full(const RenderSettings& s, const MarksInputs& stamp);   // an Export's own
    bool preview_too_small();   // drag_needs_full for the canvas now: a Drag is the full render
    void render_visible();   // settings_, only where the canvas shows the photo
    void whole_full();
    // a Drag's render (drag: the approximation on, P18-R13), and the warm-up's: the preview pipeline, not shown. lens_input: the preview
    // holds this frame's lens approximation (make_lens_preview), whose input is not made again. drag or shown: the render goes on screen
    // and keeps mask_view_id_'s m (P24-R13), else none
    void render_preview(const RenderSettings& s, bool drag = false, bool lens_input = false, bool shown = false);
    // plan 24 task 6 (P24-R3): s's masks on p for its next render, set_masks_of with Gpu::planes and the open photo's full upright size
    // (LoadedPhoto::upright); uncropped: p's input is crop mode's view
    void put_masks(Pipeline& p, const RenderSettings& s, bool uncropped);
    void put_full_masks(const RenderSettings& s);   // the full pipeline's, and its mask view mask_view_id_
    // photo_ through the lens (the photo's own profile at these amounts, plan 20) and g (one resample, apply_lens_geometry; apply_geometry
    // without a lens map; none for the identity) into the full pipeline, and the preview's, input_geo_ = g, input_lens_ (plan 15c task 3)
    // plan 21 (P21-R3): and the transform t, in the same resample (warp_acts); input_tf_ = input_tf_of(t) with them
    void load_inputs(const Geometry& g, const LensCorrection& lens, const Transform& t);
    // The geometry the screen's picture has: the settings' own, or in crop mode only its turn and mirror (P15c-R5)
    Geometry screen_geo(const RenderSettings& s) const;
    // The InputLens the open photo's input made with these settings' lens amounts is (plan 20)
    InputLens input_lens_of(const LensCorrection& lens) const;
    // plan 21: the transform the input made with t holds: t.effective() when it acts, else Transform{} (every input without one is the same value)
    static Transform input_tf_of(const Transform& t);
    // The full input is made through g and the lens when it holds another (everything made from it, and the full output, is dropped; a
    // no-op without a photo)
    void ensure_input(const Geometry& g, const LensCorrection& lens, const Transform& t);
    // P20-R9, P21-R12: a Drag whose input differs from the full one's only in the lens amounts, the transform, or (with transform.constrain) the
    // crop that follows it: the preview's input is lens_src_ through the Drag's lens, transform and geometry (set_reduced_through, made when
    // the Drag needs it), the full input is left alone
    bool warp_drag(const Geometry& g, const RenderSettings& s) const;
    void make_lens_preview(const Geometry& g, const RenderSettings& s);
    // lens_src_ (P20-R6): built once per photo, the whole frame uncorrected, at most kLensSrcPx pixels (a Drag crops and turns it
    // through set_reduced_through, so the geometry and the canvas size never rebuild it inside a Drag). Memory budget: 3072 x 2048 x 12 B =
    // 75 MB at most at any aspect (final review M1: the cap is the pixel count, not the long side, which gave 85 MB at 4:3 and 113 MB at
    // 1:1), only for a photo with a profile while Enable Profile Corrections is on (whatever the amounts, final review I3), or while the
    // transform acts (plan 21, P21-R9: any photo, a transform Drag resamples it too), or the Manual tab acts (plan 20b, P20b-R10: any photo),
    // freed when none holds, with the photo. Why this size: a lens Drag frame resamples it (at half the preview's size since plan 20 task 5b, kLensDragScale: its output, about 18 MB, is
    // the frame's only other host memory, freed after the upload), and a cropped photo's reduced_long_side would
    // grow it to hundreds of MB (a quarter crop of 51 MP: 8192 px). A cropped Drag is a coarser picture; the Release is exact.
    static constexpr size_t kLensSrcPx = size_t(3072) * 2048;
    bool lens_src_wanted(const LensCorrection& lens, const Transform& t) const;
    void build_lens_src();   // throws (out of memory) and remembers the photo in lens_src_failed_gen_
    // built when it is wanted and none is held (not again after a failure for this photo), freed when it is not wanted
    void ensure_lens_src(const LensCorrection& lens, const Transform& t);
    // the preview's input made again from the full input (after a lens approximation)
    void restore_preview();
    // the full input holds exactly g, the lens amounts' InputLens and the transform's (input_tf_of)
    bool input_is(const Geometry& g, const LensCorrection& lens, const Transform& t) const;
    // P15c-R2: the pixel size p renders with: 0 (the pipeline's own) while the input is the whole photo, else the film's
    // frame over the uncropped long side, times the crop's long side over p's own input long side
    double px_for(const Pipeline& p, const RenderSettings& s) const;
    bool update_lut();
    void show(FrameTimes& f);
    // split: the left of the photo's middle shows before_ (ensure_before made it), the right the shown source
    void draw(int canvas_w, int canvas_h, const ViewState& v, FrameTimes& f, const display::CanvasCard& card,
              display::FitInset inset, const gpu::Buffer* overlay, bool split = false);
    // The border's pieces and the overlay slots of generation `shown` on the GPU (made again after a set_overlay, another `shown` or
    // another border); nullptr: none
    const gpu::Buffer* upload_overlay(uint64_t shown, const std::shared_ptr<const BorderRing>& ring);
    bool film_wipe_on() const { return view_.marks.wipe && view_.marks.wipe->film && settings_.has_film(); }
    // Image Wipe of the photo against itself without its film: the full pipeline's film None output copied on the GPU, made again when the settings,
    // the gamut or the size changed; a Drag keeps the last one. The film render may have gone for it: peeking_ is then on, and show() makes it again.
    // false: none yet, or no room (said on the status line once)
    bool film_wipe(FrameTimes& f);
    bool upload_wipe();   // wipe_ is in Gpu::wipe; false: none, or no room (said on the status line once)
    bool ensure_before(FrameTimes& f);   // P11-R16: before_ holds the split's left side; false: no split this frame
    RenderSettings peek_settings() const;   // the screen's settings with film None
    bool peeking_ = false;       // the full pipeline holds the `\` picture (film None), not the screen's settings
    bool preview_peek_ = false;  // the preview pipeline's render on screen (shown_ Preview) is the `\` picture
    bool peek_ended_ = false;    // show() rendered the film again after the `\` picture: run_job counts and draws it
    bool peek_on() const;        // `\` or the negative view is asked for and changes the picture
    bool on_peek() const;        // the picture on screen is the `\` picture
    void film_readers(FrameTimes& f);   // the ends, scope step and Navigator pass of f, before the `\` picture replaces the film
    void take_before(const Job& job);
    void navigator(uint64_t generation);   // the Navigator pass
    void card(const Job& job, FrameTimes& f);   // a Card job (P11-R11)
    void thumb(const Job& job, FrameTimes& f);  // a Thumb job (P14b-R3)
    void lut(const Job& job, FrameTimes& f);    // a Lut job (plan 15 task 3)
    void snap(const Job& job, FrameTimes& f);   // a Snap job (plan 22)
    void batch(Job& job);                       // a Batch job (plan 31 task 2)
    void restore_screen();                      // the borrowed full pipeline holds the screen's input and render again; nothing is drawn (short of memory: rebuild)
    bool lent_ = false;                         // the full pipeline holds a Batch's photo: restore_screen before anything but a Batch
    void free_batch();                          // the run's pipeline goes
    // a render for the screen that may take `grows` more GPU bytes (screen_grows): a run's pipeline is let go before it when they do not fit beside it
    // (gpu_room), and when it is short all the same (then it runs once more)
    void with_room(const std::function<void()>& render, uint64_t grows = 0);
    bool gpu_room(uint64_t need);   // a run's pipeline may be held and `need` bytes more be taken (batch_gpu_limit; what others hold is asked once a second)
    // held: the bytes a pipeline of the screen's is taken to hold between two renders, the last one's without its mists (their grid goes after every
    // full render); the answer: what `pixels` with s take beyond. 0 for the same size and tools without a mist, so the frames of a drag ask nothing;
    // with a mist every render asks
    static uint64_t screen_grows(uint64_t& held, uint64_t pixels, const RenderSettings& s);
    void sample_stats();                        // stats_' memory numbers now
    void count_scope(FrameTimes& f, bool view);   // the scope step (P8-R15); view: only when the request changed
    void update_ends(FrameTimes& f);              // P8-R32: ends_ of f.settings unless ends_key_ holds them
    void capture(const FrameTimes& f);     // a presented View frame to capture_ (capture_view)
    NavImage read_canvas(uint64_t generation, int w, int h);   // the canvas pass's last w x h pixels, on the host
    int fit_inset();                                           // inset_, under mu_
    void rebuild();
    void take_gamut();   // P10-R2: gamut_req_ when it differs from gamut_ (see the class comment)
    void status(const std::wstring& text) const { events_.status(text); }

    const std::unique_ptr<const Baked> baked_;
    const uintptr_t canvas_;
    const RenderEvents events_;
    const bool validate_;

    std::mutex mu_;   // guards schedule_, monitor_req_, batch_free_, stop_, canvas_card_, inset_, overlay_, overlay_set_, wipe_, capture_, probe_, probe_due_
    std::condition_variable cv_;
    Schedule schedule_;
    std::deque<PixelRequest> pixel_requests_;   // pixel_at's, in order (guarded by mu_ as the rest)
    std::optional<std::pair<uint64_t, PictureArea>> probe_;   // set_probe's
    bool probe_due_ = false;   // it is to be read
    bool monitor_req_ = false;
    bool batch_free_ = false;   // drop_batches: the run's pipeline is to be freed
    bool lend_ = false;         // lend_screen
    bool stop_ = false;
    display::CanvasCard canvas_card_;
    int inset_ = 0;
    Overlay overlay_[2];         // by OverlaySlot
    uint64_t overlay_set_ = 0;   // set_overlay calls so far
    std::shared_ptr<const BorderRing> border_;   // set_border's, under mu_
    std::shared_ptr<const WipePicture> wipe_;    // set_wipe_picture's, under mu_
    std::function<void(const NavImage&)> capture_;
    std::atomic<std::chrono::steady_clock::time_point> touched_{};   // touched()'s last
    std::atomic<bool> ready_{false}, finished_{false};
    std::atomic<uint64_t> nav_box_{0};   // w << 32 | h
    std::atomic<uint64_t> lut_gen_{0};
    std::atomic<display::ScopePass> scope_req_{display::ScopePass::None};
    std::atomic<OutputGamut> gamut_req_{OutputGamut::Oklch};
    mutable std::mutex frames_mu_;   // guards frames_, stats_
    std::deque<FrameTimes> frames_;
    GpuStats stats_;
    std::atomic<bool> fail_export_{false};
    std::atomic<uint64_t> budget_limit_{0};   // limit_gpu_budget_for_test

    // GPU thread only.
    std::unique_ptr<Gpu> gpu_;
    std::shared_ptr<const LoadedPhoto> photo_;   // the loaded photo (its host ACES survives a device loss)
    uint64_t photo_gen_ = 0;
    MarksInputs full_marks_;   // the texts the full pipeline's output was rendered with (with full_settings_)
    MarksInputs stamp_marks_;   // plan 15 task 6: the open photo's date stamp for the screen's settings (a Load's or the last Drag's / Release's)
    RenderSettings settings_;                    // of the last render of photo_ (the screen's)
    std::optional<RenderSettings> full_settings_;   // what the full pipeline's output() holds; empty: unknown
    std::optional<std::array<int, 2>> full_area_;   // render_visible made only the part a canvas of this size shows; empty: output() is whole
    std::optional<RenderSettings> early_;        // a Drag/Release's settings for a photo not loaded yet
    uint64_t early_gen_ = 0;
    int early_mask_view_ = -1;                   // plan 24 (review F3): that Drag/Release's Job::mask_view, for the Load
    bool warm_pending_ = false;                  // a Load was shown: the preview renders it once when the thread is idle (P12-R12)
    uint64_t cards_gen_ = 0;                     // the photo the card pipeline's input is of (0: none)
    uint64_t thumbs_gen_ = 0;                    // the open photo the thumbs pipeline's input is of (0: none or a reduced one)
    std::optional<Geometry> input_geo_;          // what the full input holds, photo_ through it (plan 15c task 3); empty: none made yet
    std::optional<InputLens> input_lens_;        // the lens the full input was made through, with input_geo_ (plan 20, P20-R4); empty: none made yet
    std::optional<Transform> input_tf_;          // the transform it was made through too (plan 21, P21-R3): t.effective() when it acts, else Transform{}; empty: none made yet
    // P20-R6: reduce_aces(photo, the preview's long side for the screen's geometry), uncorrected, while the photo has a profile; the Drag
    // frames of a lens amount resample it (P20-R9). Memory: only with a profile while the lens is on (W_p x H_p x 12 B, at most 75 MB: 6.3
    // Mpx, kLensSrcPx; 72 MB for the 3000 x 2001 preview), freed with the photo.
    std::unique_ptr<raw::LinearImage> lens_src_;
    uint64_t lens_src_failed_gen_ = 0;   // the photo whose lens_src_ failed to build: the idle step leaves it (final review M6)
    int lens_src_long_ = 0;       // the long side it was reduced to
    bool preview_lens_ = false;   // the preview's input is a Drag's lens approximation (not set_input_downscaled's)
    double preview_px_ = -1;      // plan 21: that approximation's pixel size when its crop is not the full input's (Constrain), else -1: px_for's
    FullInputHook on_full_input_;   // under mu_
    std::atomic<uint64_t> full_makes_{0}, preview_makes_{0}, lens_frames_{0}, lens_src_builds_{0}, deferred_cards_{0};
    std::atomic<bool> defer_cards_{true};
    std::atomic<size_t> lens_src_px_{0};
    bool crop_mode_ = false;                     // the newest Load, Drag, Release or View's crop_mode
    int mask_view_id_ = -1;                      // plan 24 (P24-R13): the newest Load, Drag or Release's Job::mask_view
    Source shown_ = Source::None;
    // P11-R16: the split's left side. before_req_: the History::start() the newest View / Drag / Release of before_req_gen_'s
    // photo asked for (empty: no split). before_key_: what the buffer (Gpu::before) holds; empty: nothing valid.
    std::optional<RenderSettings> before_req_;
    uint64_t before_req_gen_ = 0;
    struct BeforeKey {
        uint64_t generation = 0;
        RenderSettings settings;
        OutputGamut gamut = OutputGamut::Oklch;
        int w = 0, h = 0;   // the preview size
        friend bool operator==(const BeforeKey&, const BeforeKey&) = default;
    };
    std::optional<BeforeKey> before_key_;
    std::optional<BeforeKey> film_wipe_key_;   // what Gpu::film_wipe holds (that null: no room for it)
    bool split_drawn_ = false;   // the last frame showed before_ left of the middle
    display::ScopePass last_scope_ = display::ScopePass::None;   // the last scope step's request
    ScopeEnds ends_;                            // P8-R32: the print's ends of ends_key_
    // the settings ends_ were measured for; empty: none (or a Load or a gamut change since)
    std::optional<RenderSettings> ends_key_;
    OutputGamut gamut_ = OutputGamut::Oklch;    // P10-R2: the one on the pipelines (a new Gpu's start at Oklch)
    struct {
        int w = 0, h = 0, flip = 0, img_w = 0, img_h = 0;
        uint64_t generation = 0;   // its Preview job's
    } embedded_;
    ViewState view_;
    int shown_cw_ = 0, shown_ch_ = 0;   // plan 22: the extent of the last presented frame (a Snap's Fit is that frame's)
    std::optional<Monitor> monitor_;   // what the LUT was made for
    std::thread writer_;               // the export file being written (started and joined by the GPU thread; ~ joins)
    std::thread thread_;               // last: starts once everything above exists
};

}  // namespace otaru::app
