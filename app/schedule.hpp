#pragma once
// The GPU thread's job list (plan 6 task 8; research D5.1) and the drag-time preview size. Pure: no window, no GPU;
// RenderThread guards a Schedule with its mutex.
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/export_ui.hpp"
#include "app/guides.hpp"
#include "app/metadata_store.hpp"
#include "app/reduce.hpp"
#include "app/watermark.hpp"
#include "display/canvas.hpp"
#include "engine/settings.hpp"
#include "export/icc.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// P6-R4: min(full long side, max(3000, the long side of the image fitted into the canvas, display::fit_view with
// inset_px)). A 0x0 canvas gives 3000 (at most the full long side).
int preview_long_side(int img_w, int img_h, int canvas_w, int canvas_h, int inset_px = 0);

enum class JobKind { Preview, Load, Drag, Release, View, Export, Card, Thumb, Lut, Snap, Batch };

struct ExportPixels;   // app/export_write.hpp

struct LoadedPhoto {   // made by the loader thread, read-only afterwards
    std::filesystem::path path;
    raw::LinearImage image;   // ACES: codes (a RAW), codes8 or codes with picture (a picture file, plan 17d) or rgb (a reduced picture), as_shot_xy, exif
    int source_long_side = 0;   // a reduced picture (reduce_aces; Job::photo of a Thumb): the full picture's long side, else 0
    // plan 20 final suites: a reduced picture made by reduce_aces_warped (the lens and the geometry are in its pixels; image.lens is null):
    // what it was made through. A Thumb of it takes exactly these settings' geometry and lens, else it fails.
    std::optional<Warped> warped;
    // plan 24 (P24-R3): a reduced picture's full upright size (the decode's width x height), the masks' S; 0: the image's own (a full
    // photo). A warped picture has the crop's shape, so its masks need these.
    int upright_w = 0, upright_h = 0;
    std::array<int, 2> upright() const { return upright_w > 0 ? std::array{upright_w, upright_h} : std::array{image.width, image.height}; }
};

// Plan 15c task 4 (P15c-R5): crop mode's marks, in frame px (the turned picture at angle 0, the screen's input).
struct CropMarks {
    Rect box;                   // the crop box, upright; outside it darkened
    display::CanvasTurn turn;   // the picture under it turned by the straighten angle
    bool dragging = false;      // thirds grid when the guide is Off
    bool straightening = false;   // plan 25a (P25a-R6): the angle is changing: the square grid instead of the guide
    friend bool operator==(const CropMarks&, const CropMarks&) = default;
};

// Plan 21 task 5 (P21-R8): the Guided tool's marks: the guides (shares of the turned frame tw x th BEFORE the transform) through t, the end handles, the
// guide being drawn (screen frame px) and the selected guide (-1: none)
struct GuideMarks {
    std::vector<GuideLine> guides;
    Transform transform;
    int tw = 0, th = 0;
    std::optional<std::array<double, 4>> drawing;
    int selected = -1;
    friend bool operator==(const GuideMarks&, const GuideMarks&) = default;
};

// Plan 24 (P24-R13): the mask tool's marks: the selected mask's red overlay on (the render's Job::mask_view m) and the handles and
// cursor as segments in the picture's px (tasks 10, 11). While set, no composition guide lines are drawn (P24-R11).
struct MaskMarks {
    bool overlay = false;
    std::vector<std::array<float, 4>> segments;
    friend bool operator==(const MaskMarks&, const MaskMarks&) = default;
};
// R13's overlay: SpektraLab MaskOverlay's red, sRGB (255, 59, 48), at 50 % where m = 1
inline constexpr std::array<float, 3> kMaskOverlayRgb{255 / 255.f, 59 / 255.f, 48 / 255.f};
inline constexpr float kMaskOverlayOpacity = 0.5f;

// Image Wipe (owner 2027-01-01): a second photo B under the open one, A. pos 0..2: up to 1 the line stands at that share of the two pictures'
// area, A before it (left, above) and B after it; past 1 it comes in again at the start with the two sides changed, so a drag goes round
// without a jump. Mix: A's share goes 0..1..0.
enum class WipeKind { Horizontal, Vertical, Diagonal, Mix };
struct Wipe {
    WipeKind kind = WipeKind::Horizontal;
    double pos = 0.5;
    bool film = false;   // B is the open photo without its film (the GPU thread makes it), not set_wipe_picture's
    friend bool operator==(const Wipe&, const Wipe&) = default;
};

// P11-R13..R16: what is drawn over the photo (not photo settings, no undo step, never exported; the Navigator draws none).
// Colours are device RGB: MainWindow has put them through the UI colour path (style::colour), as the I overlay's.
struct ViewMarks {
    Guide guide = Guide::Off;
    int turn = 0, cells = 4;           // the golden spiral / harmonic triangles' direction, the grid's cells
    double aspect = 0;                 // the frame's long : short ratio (1.0 for 1:1); 0: off
    double aspect_opacity = 0.75, guide_opacity = 0.5;
    uint32_t guide_rgb = 0xFFFFFF;
    uint32_t clip_high_rgb = 0xD9584B, clip_low_rgb = 0x4A73D8;   // the scopes' R and B (theme.hpp kScopeRed, kScopeBlue)
    bool clipping = false;             // cover the pixels at the print's ends
    bool split = false;                // the before / after split (Job::before is then the left side)
    std::optional<CropMarks> crop;     // crop mode: the box, its handles and the guide in it; no aspect overlay, no split
    std::optional<GuideMarks> guides;  // the Guided tool: the guides and their handles, in the turned frame's px; no aspect overlay, no split
    std::optional<MaskMarks> mask_marks;   // plan 24: the mask tool's overlay and handles; no guide lines
    std::optional<Wipe> wipe;          // Image Wipe over RenderThread::set_wipe_picture's picture; no split
    friend bool operator==(const ViewMarks&, const ViewMarks&) = default;
};

struct ViewState {
    bool one_to_one = false;   // zoomed: at `zoom`; else fitted
    double zoom = 1;           // device px per image px (P8-R28; spec item 154: kZoomLevels, or what fills the canvas), meaningful while one_to_one
    bool fill = false;         // spec item 154: zoom follows the canvas so that the picture covers it (fill_view), meaningful while one_to_one
    double centre_x = 0, centre_y = 0;
    bool bypass = false;
    bool negative = false;   // P16b-R12: the screen shows the developed film (scan_film on); not saved, no step
    bool minimised = false;
    ViewMarks marks;
};

struct Job {
    JobKind kind = JobKind::View;
    uint64_t generation = 0;                       // the photo it belongs to (open count)
    RenderSettings settings;                       // Load, Drag, Release, Export
    std::shared_ptr<const raw::Preview> preview;   // Preview
    int img_w = 0, img_h = 0;                      // Preview: the RAW's oriented size (raw::read_info), the rectangle it is stretched onto
    std::shared_ptr<const LoadedPhoto> photo;      // Load; null: the photo could not be loaded (background only)
    ViewState view;                                // View
    // Load, Drag, Release, View (plan 15c task 3, P15c-R5): the screen shows view_geometry(settings.geometry) (crop mode: the picture is
    // only turned and mirrored); off or any other job: the real geometry. Export, Card, Thumb, Lut always use the settings' own.
    bool crop_mode = false;
    std::filesystem::path export_path;             // Export: the wanted path, before the same-name rule (the writer thread applies it right before writing)
    ImageFormat format = ImageFormat::Jpeg;        // plan 30 R7
    int bits = 8;                                  // WriteSpec::bits: file_bits(es)
    int jpeg_quality = 95;
    Collision collision = Collision::Skip;         // R6: never Ask (the window answers it before posting); NewName / Overwrite / Skip, applied on the writer thread (Overwrite: written beside it first, P8-R33)
    ExportSettings export_meta;                    // plan 30 R9: only include / leave_gps / leave_serials / format are read (export_metadata's es)
    PhotoMetadata metadata;                        // plan 30 R9: MetadataStore::get(photo) at the post
    // Export (plan 17 task 6 fix, T6-R1): asked on the writer thread right before the file is written (any thread); true: the target is a photo of the library, nothing is written
    std::function<bool(const std::filesystem::path&)> is_original;
    ExportSpace export_space = ExportSpace::sRGB;   // P10-R23: the file's colour space (Export only)
    ExportWatermark watermark;                          // plan 16b task 3 (R19): Export only; laid over the finished picture ...
    std::shared_ptr<const WatermarkPng> watermark_png;  // ... from this PNG (read by the UI); null: no watermark. The writer makes the layer for the file's real size.
    ExportResize resize;   // plan 15b task 2 (P15b-R1): Original writes the render as it is; else it is reduced and the DPI written
    // plan 16b task 3b (P16b-R21): a reduced film export with the grain on draws its grain at the editing size (Pipeline::render_reduced_grain).
    // Off unless asked: only MainWindow::export_to sets it, from "Keep grain size" (fix round 1, I1).
    bool keep_grain = false;
    std::chrono::steady_clock::time_point event{};   // the input event behind the job, for the frame log; epoch: none
    // Load (P11-R8, R9): the auto exposure being metered while its input uploads; when valid, the GPU thread waits for
    // it after the input is set and before configure, and it replaces settings.ae_ev (unless a Drag/Release of the
    // photo replaced the settings; a broken promise or 5 s: settings.ae_ev stays)
    std::shared_future<double> ae_ev;
    // Card (P11-R11): settings is the card's (cards.hpp); the picture is card_w x card_h device px; card_key names it
    // (card_key()) in the CardImage that answers it
    int card_w = 0, card_h = 0;
    uint64_t card_key = 0;
    // View, Drag, Release (P11-R16): what the before / after split's left side shows, the photo's History::start(); set while
    // marks.split, else empty. The GPU thread renders it once per (photo, these settings, gamut, preview size).
    std::optional<RenderSettings> before;
    // Thumb (P14b-R3): settings is the thumbnail's (ae_ev set by the caller, P14b-R4); photo null: the open photo, only when
    // generation is the loaded photo's; else photo is the REDUCED LoadedPhoto (reduce_aces) and the job has no generation.
    // thumb_source_long_side: that photo's full long side (the downscale factor k); thumb_key echoed in its ThumbImage.
    int thumb_source_long_side = 0;
    uint64_t thumb_key = 0;
    // Lut (plan 15 task 3, P15-R3): settings is the photo's (before lut_settings); lut the path, spec and replace choice. No photo is
    // read and the job has no generation: a newer open does not drop it.
    LutChoice lut;
    // Snap (plan 22, R95-1, R95-2): carries generation and settings only (the settled Full render's, FrameTimes::settings of the frame
    // that showed it); the GPU thread draws that render on the Fit rectangle without the monitor LUT (RenderThread, SnapImage).
    // Load, Drag, Release, Export (plan 15 task 6, P15-R7): the text the photo gives the render, from marks_inputs (app/info.hpp)
    // for this job's settings: the date stamp's digits. The others carry none ("": a Card and a Thumb take it from their photo, the Lut has none).
    std::string stamp_text;
    // Load, Drag, Release (plan 24, P24-R13): the mask whose m the screen's render keeps (Pipeline::set_mask_view on the pipeline shown);
    // -1: none. Other jobs: ignored.
    int mask_view = -1;
    // Batch (plan 31 task 2, R7, R8): one photo of an export of many, not the open one: photo (its full decode), settings, export_space,
    // resize, keep_grain and stamp_text, as an Export's; no generation. batch_done: called once on the GPU thread with the pixels
    // write_export takes, or with the error's text (and no pixels), photo let go before it; never when the job was dropped (drop_batches, stop).
    // It must return at once.
    std::function<void(ExportPixels&&, const std::wstring& error)> batch_done;
    // Batch: the output gamut of this photo, whatever the screen's is by then (every other job: the one held, FrameTimes::gamut). A run takes the
    // open catalog's ONCE, when Export is pressed, and gives it to every Job (and to its ExportDone::gamut).
    OutputGamut gamut = OutputGamut::Oklch;
};

inline constexpr std::chrono::milliseconds kReleaseDelay{150};   // P6-R5
inline constexpr std::chrono::milliseconds kBatchQuiet{500};     // plan 31 R8

// One slot per kind; post() applies the replacement rules, next() returns the job to run at `now` or nothing.
// - A job of an older generation than the newest posted Preview/Load is dropped: at post(), and from the slots when
//   a newer Preview/Load arrives.
// - A Preview and the Load of its generation are both kept (P9-R13: a read-ahead photo posts them together). Drag
//   replaces Drag and Release. View replaces View.
// - Release waits until its post time + kReleaseDelay and is dropped when a Drag is posted meanwhile.
// - Export is never replaced (a second one queues behind it) and keeps the settings it was posted with.
// - Card (P11-R11): one slot, a new Card replaces it; it comes out only when no other job is ready (a Release still
//   waiting is not ready).
// - Thumb (P14b-R3): one slot, a new Thumb replaces it; it comes out only when no other job, a Card included, is ready.
//   One with photo set has no generation: neither dropped at post() nor by a newer Preview/Load.
// - Lut (plan 15 task 3): never replaced (a second one queues, like Export), no generation (never dropped for a newer photo);
//   it comes out after View and before Card and Thumb, so a bake never delays a drag.
// - Snap (plan 22, R95-2): one slot, a new Snap replaces it (the UI posts one per settled frame, so a newer one names the newer
//   render); dropped for a newer Preview/Load as a Drag or Release is. It comes out only when no other job, a Thumb included, is
//   ready (a Release still waiting is not ready: the Snap then finds the drag's preview on screen and is not taken).
// - Batch (plan 31 task 2, R8): never replaced, in the order posted, no generation (a newer photo does not drop it). It comes out only when
//   no other job is there (a waiting Release holds it) and kBatchQuiet has passed since the last Preview, Load, Drag, Release, View or
//   Export came out, so a run never steps in between two frames of a drag, and since the last touched(): a Batch is never cut, so the run steps
//   back while the pointer is on its way to a slider.
// Order when several are ready: Preview, Load, Export, Drag, Release, View, Lut, Card, Thumb, Snap, Batch (P9-R13, F15, P11-R11, P14b-R3,
// R95-2, plan 31 R8).
class Schedule {
public:
    void post(Job job, std::chrono::steady_clock::time_point now);
    std::optional<Job> next(std::chrono::steady_clock::time_point now, bool batches = true);   // batches false: no Batch now
    // When a waiting Release becomes due; without one, when a waiting Batch does (a time gone by: it is due)
    std::optional<std::chrono::steady_clock::time_point> wake_time() const;
    bool release_waiting() const { return release_.has_value(); }   // a drag is in progress
    void touched(std::chrono::steady_clock::time_point at) { quiet_ = std::max(quiet_, at + kBatchQuiet); }   // the hand moved in Develop: Batch alone waits
    std::deque<Job> take_batches() { return std::exchange(batches_, {}); }   // every waiting Batch, unrun

private:
    std::optional<Job> load_, preview_, drag_, release_, view_, card_, thumb_, snap_;
    std::deque<Job> exports_, luts_, batches_;
    std::chrono::steady_clock::time_point release_due_{}, quiet_{};   // quiet_: from when on a Batch may come out
    uint64_t newest_ = 0;   // generation of the newest posted Preview or Load
};

}  // namespace otaru::app
