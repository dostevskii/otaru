#pragma once
#include "engine/baked.hpp"
#include "engine/blur.hpp"
#include "engine/colormath.hpp"
#include "engine/downscale.hpp"
#include "engine/film_leak.hpp"
#include "engine/film_light.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/mist.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/grain.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/precompute/spatial.hpp"
#include "engine/settings.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace otaru {

class MaskPlanes;   // engine/mask_planes.hpp

enum class Stage { Expose, Develop, PrintExpose, PrintDevelop, Scan, Compress, Encode };
// "expose", "develop", "print_expose", "print_develop", "scan", "compress", "encode"; else std::invalid_argument.
Stage stage_from_name(std::string_view name);

// spektrafilm's pixel size (research D): film_format_mm * 1000 / max(width, height).
double pixel_size_um(double film_format_mm, int width, int height);

// Recorded random draws that replace the GPU generator (tests: spektrafilm's own draws, tools/oracle/dump_taps.py).
// The engine's path is otherwise unchanged.
struct StochasticInjection {
    std::vector<uint16_t> grain_counts;   // H*W*3*3, [y][x][l][c] (tools/oracle/dump_taps.py grain_counts.npy); empty = Philox
    std::vector<float> glare_field;       // H*W, the lognormal field before the blur (glare_field.npy); empty = Philox
};

// Highlight boost (research B.2) in place on an H*W*3 float32 Device buffer: max_reduce.comp finds the exact float32
// maximum over all pixels and channels, boost_curve() turns it into the curve on the CPU (double), boost.comp applies
// it. boost_ev == 0 does nothing (no reduction).
class Boost {
public:
    explicit Boost(gpu::Context& ctx);   // ctx must outlive the Boost
    void apply(gpu::Buffer& buf, int width, int height, double boost_ev, double boost_range, double protect_ev);

private:
    gpu::Context& ctx_;
    gpu::Kernel max_, boost_;
    gpu::Buffer partial_, result_, readback_;   // per-workgroup maxima (Device), the maximum (Device), its host copy
};

// Plan 18 task 5b (P18-R13): the drag approximation's grid is max(1, ceil(n / kDragLiteScale)) a side.
inline constexpr int kDragLiteScale = 1;   // 2 until 2026-12-29 (owner: quality before drag speed); 1: exact
// Plan 23 task 3 (P23-R2, R7): a drag frame computes the camera and the enlarger mist's blur on a picture this many times smaller
// (Mist::apply's scale). 2 until 2026-12-29, now 1: exact (owner: quality before drag speed).
inline constexpr int kMistDragScale = 1;

// The per-pixel film pipeline on the GPU (research A.3), one compute shader per stage.
// Design (Tasks 8-12 add one stage at a time):
// - Pixel data: H*W*3 float32, pixel-interleaved RGB; shaders see a plain `float data[]` (std430, no vec3 padding).
//   A stage shader reads binding 0, writes binding 1; its constant tables follow from binding 2.
// - configure(): digest + all CPU precompute (double), then uploads the large per-settings tables as float32 storage
//   buffers, each at binding 2 of its stage: tc_lut (expose), develop curves (develop), print_expose and
//   print_develop tables (not built for scan_film), scan densities and weights (scan), and for compress both output
//   gamuts' constants + C_max (OklabConsts, CompressConsts), and the two curves' tables (scene_curve.comp at
//   binding 2, tone_curve.comp at binding 1; only for a curve that is on). Encode has none. precompute_filming (the tc_lut) is
//   shared per film name (shared_filming, P11-R8), and a table is uploaded only when its values differ from the ones
//   on the GPU, so a setting that only feeds push constants or per-render constants records no GPU work in configure().
// - Small values (3x3 matrices as three vec4 rows, scalars, width, height) go in push constants, at most 128 bytes
//   (the Vulkan minimum). A stage whose constants do not fit uploads them as a small storage buffer in configure().
// - Each stage is a private method `<stage>(in, out, width, height, ...)` on GPU buffers. run_stage() wraps one with
//   host copies; render() (Task 11) chains them through two buffers.
// - Dispatch: 16x16 workgroups over (x, y), ceil(W/16) x ceil(H/16) groups; every shader guards x < W && y < H.
class Pipeline {
public:
    Pipeline(gpu::Context& ctx, const Baked& baked);   // ctx and baked must outlive the Pipeline
    // digest + precompute + GPU constant buffers. Film None (!s.has_film(), P-N1, P-N6): only the default tone curve's
    // table (once), the Tone Curve's and the edit layer's; the film tables keep their last values. A render then runs
    // neutral.comp (ACES -> output-space linear with W and the gain, the default tone curve, [0, 1]; from the scene stage's
    // result, W then in that stage, when settings.scene is not identity or the sharpening is on, P18-R3) and encode with the
    // output space's OETF and the edit / Tone Curve tail; no film stages, no scanner blur or unsharp, no stage cache. It
    // writes only the work buffers, so K1 and K2 keep what they hold (their keys name the film and the input): the next
    // render of the same film settings starts from them (final review M2), except that the noise reduction and Dehaze
    // use K1 and K2 as scratch and reset their keys (the next film render then starts from the input); the sharpening and the
    // masks' moire pass (plan 25b) use k1_ as scratch and reset only K1's key (final review M1: K2 keeps what it holds). The Scene Curve
    // is not applied.
    void configure(const RenderSettings& s);   // configure(digest(s, data_dir()))
    // The same from a digest the caller may have changed (tools/fit_paper_grades sets the filter pack under fit). It also drops KX's
    // key (plan 24 task 14: that key holds the settings, not the digest), so the next drag frame with masks runs the tail again.
    void configure(Digested d);
    // The output gamut stage that run_stage, render and render_gpu use from now on: compress_oklch.comp (knee and
    // lightness (0.95, 1, 1.6), one-sided) or compress_cam16.comp (today's, bit for bit). Kept across configure();
    // a Pipeline starts at Oklch. Works before or after configure(); the next render uses it (the stage caches K1/K2
    // end before the compress stage, so nothing is invalidated) and the current output stays until the next render.
    void set_output_gamut(OutputGamut g) { gamut_ = g; }
    OutputGamut output_gamut() const { return gamut_; }
    // The date stamp's text (P15-R5: not a setting; the app makes it from the photo's capture time, stamp_text()). Kept
    // across configure(); a Pipeline starts at "". With marks.stamp.active and a non-empty text the stamp is drawn (the
    // text is in K1's key); "" draws no stamp.
    // photo_turn: the clockwise quarter turns from the film's frame to the picture (stamp_turn, film_light.hpp).
    void set_stamp_text(std::string utf8, int photo_turn = 0) { stamp_text_ = std::move(utf8), stamp_photo_turn_ = photo_turn; }
    // Masks (plan 24 task 5, P24-R3, R5): what a render needs to apply settings.masks, kept across configure() like the stamp text; a
    // Pipeline starts with none. planes: the brush planes (shared by the pipelines of one gpu::Context; must outlive the renders);
    // frame: mask_frame of this render's geometry, output normalised -> S normalised; upright_w x upright_h: the photo's FULL
    // upright size (R3: also for a preview, set_input_downscaled, and a thumbnail). nullptr, or empty settings.masks: no mask
    // pass, no table, no buffer. With masks, each mask that runs calls planes->plane() for its brush parts when it is folded
    // (that may stamp and flush) and planes->trim_to_cap() after it; after the Tone Curve, mask by mask in order (P24-R5): tmp
    // = out with the mask's edit layer, Texture and Clarity and Tone Curve (the global passes' kernels with the mask's own
    // tables); m folded from its parts (mask_part.comp); out <- out + (tmp - out) amount / 100 m (mask_blend.comp). A mask that
    // is hidden, at amount 0, without parts or with identity adjustments records nothing and fetches no plane unless its m is
    // viewed or its moire or Exposure pass runs. Plan 25b (P25b-R3, R4): a shown mask with amount, parts and moire_sigma(moire, k) >=
    // kMoireSigmaMin also low-passes the chroma before the film, in the input domain (before W): in the scene stage after the noise
    // reduction and Defringe, else just after the input copy; m (the same fold, at the input's size) in mask_m_, c and g in free
    // picture buffers (k1_ as g: K1's key is reset). Plan 29 task 5b: a shown mask with amount, parts and exposure_ev != 0 also
    // multiplies the light by 2^(exposure_ev amount / 100 m) where the gain would be (mask_ev_pass: after the scene stage and the moire
    // pass, before the Scene Curve and expose; film None: before neutral); its m in mask_m_. tmp is encode's spent input; the Texture / Clarity blur target is dir_tmp_, grown only when such a mask runs (film
    // None frees it at a render without masks); m is a W x H float of this render's output size, held only while the
    // settings have masks. run_stage applies no mask. The pipeline never calls planes->trim (the caller does, between jobs:
    // the parts that are gone).
    // std::invalid_argument for a non-null planes with an upright size not above 0.
    void set_masks(MaskPlanes* planes, Mat3 frame, int upright_w, int upright_h);
    // P24-R13: from the next render, keep mask mask_id's m (also of a hidden or identity mask) in mask_view(); -1: none.
    void set_mask_view(int mask_id) { mask_view_id_ = mask_id; }
    // The m (output W x H float32, Device, row-major; the buffer may be larger) of set_mask_view's mask in the last render (an
    // original pipeline's: its full size; render_reduced_grain's: w2 x h2); nullptr when that render had no such mask (or none was
    // asked, or no masks were set). Valid until the next render or set_input* of this pipeline.
    const gpu::Buffer* mask_view() const { return mask_view_ready_ ? mask_view_.get() : nullptr; }
    // The configured film's filming constants (auto_exposure_ev meters with them, P10-R17); std::logic_error before
    // configure() and with film None.
    const FilmingConstants& filming() const;
    // One stage. in/out are H*W*3 float32 (pixel order, interleaved RGB). Expose takes ProPhoto rgb_pre.
    // pixel_size_um <= 0: pixel_size_um(film_format_mm, width, height). sub_taps: when non-null, filled with the
    // stage's sub-taps, each H*W*3 float32 (Expose: raw_film, raw_boost, raw_mist, raw_lens, raw_scatter,
    // raw_halation; Develop: dir_corr, dir_corr_blur, cmy_pre_grain, with the grain on also grain_pre_usm, grain_usm;
    // PrintExpose: raw_print, raw_print_mist; Scan: xyz_pre_glare, xyz_glare; Encode: rgb_scan_blur, rgb_unsharp, with
    // an edit layer rgb_pre_edit, rgb_pre_detail, with a Tone Curve rgb_pre_tone). Expose
    // also gives raw_light (after raw_lens) when the light before the film is on (P15-R7). Expose does not apply the Scene
    // Curve (its input is rgb_pre); Encode ends with the Tone Curve (P11-R4).
    // inject: when non-null, its non-empty draws replace the generator's (grain_counts: Develop with the grain on).
    // Throws std::invalid_argument for a bad size (also of an injected draw), std::logic_error before configure(),
    // with film None or for a print stage when scan_film is set.
    std::vector<float> run_stage(Stage st, std::span<const float> in, int width, int height, double pixel_size_um = 0,
                                 std::map<std::string, std::vector<float>>* sub_taps = nullptr,
                                 const StochasticInjection* inject = nullptr);
    struct Result {
        std::vector<float> rgb_out;
        double ae_ev = 0;
        std::map<std::string, std::vector<float>> taps;
        // Wall time of each phase in order (steady_clock): "ae" (film-raw AE, and the rgb_pre tap), "upload"
        // (buffers + input copy), "scene_nr" (only when the noise reduction ran, plan 18 P18-R5; its GPU scope has the same
        // name), "scene_sharpen" (only when the sharpening ran, plan 19 P19-R5; GPU scope too), "scene_haze" (only when Dehaze
        // computed its transmission T, P18-R6; GPU scope too), "scene_adjust" (only when the pre-film scene stage ran, plan 18 P18-R3),
        // "scene_curve" (only when that pass ran), "neutral" (film None, in place of the film
        // stages), one entry per dispatched stage (Stage
        // names, spatial effects included), "edit_layer", "edit_detail" and "tone_curve" (each only when
        // it ran, after "encode"), "masks" (with masks set, plan 24), "readback" (rgb_out copy). The GPU work is only recorded until the host reads a result, so the stage entries are
        // recording time and the GPU time lands in "readback". Tap copies are not counted, and with
        // taps kept they also absorb the GPU time recorded before them.
        std::vector<std::pair<std::string, double>> timings_ms;
    };
    // All stages from an ACES2065-1 image (H*W*3 float32): ae_ev = auto_exposure ? the film-raw AE (auto_exposure_ev
    // with filming(), not clamped: the app's meter_ae clamps to +-20, so the two differ only past +-20 EV; 0 with film
    // None, which has no film raw) : 0, used for
    // this render in place of settings.ae_ev (P11-R8), then expose, ..., encode (print
    // stages skipped for scan_film). The scene gain 2^(ae_ev + exposure_ev) (P5-R4): with boost_ev == 0 expose uses
    // m_first . aces_to_prophoto and to_log multiplies by the gain (expose is linear up to to_log); with the boost on, expose uses m_first . (gain . aces_to_prophoto)
    // and to_log's scale is 1. With a Scene Curve (settings.scene_curve not identity, P11-R3) scene_curve.comp first
    // takes the input to ProPhoto with gain . aces_to_prophoto (. W) and applies the curve, then expose uses m_first
    // and to_log's scale is 1. A Tone Curve (P11-R4) is applied in place on rgb_out at the end of encode. An identity
    // curve records no pass.
    // White balance (P6-R8): with settings.wb_custom, aces_to_prophoto is replaced by aces_to_prophoto . W (W =
    // wb_matrix(as_shot_xy, target), in ACES2065-1, before the gain); without it nothing is multiplied. The auto
    // exposure is measured before the shift. as_shot_xy: the photo's as-shot light (raw::LinearImage::as_shot_xy); with
    // wb_custom and no as_shot_xy render throws std::logic_error.
    // The pre-film scene stage (plan 18, P18-R3; settings.scene not identity or settings.sharpen on or settings.lens.defringe on, film
    // None too): on the input at gain 1, in Lightroom's order: 1a the noise reduction, then Defringe (plan 20b, P20b-R11: purple and
    // green hues at edges pulled to their luminance), 1b the sharpening (plan 19, P19-R3, R4: the square-root luma's unsharp
    // mask), 2 Calibration with the white balance folded in (m = C . W, then the Shadows Tint),
    // Dehaze (P18-R6; its haze light from the input's 64-px average after W and Calibration, read back once per input: that render
    // submits once more). When it runs W is in it and not in the later matrices (expose's, the Scene Curve's, neutral's); an
    // identity scene records nothing and W stays in those matrices as above.
    // keep_taps: every stage output and sub-tap (run_stage) under the tap names of
    // tools/oracle/dump_taps.py (rgb_pre, raw_film ... raw_halation, log_e_film, cmy_pre_grain, [grain_pre_usm,
    // grain_usm], cmy_film, [raw_print,
    // raw_print_mist, log_e_print, cmy_print], rgb_lin, rgb_compressed, rgb_out), and the curves' own: rgb_scene_curve
    // (ProPhoto after the Scene Curve) and rgb_pre_tone (rgb_out before the Tone Curve), each only when that curve is
    // on, rgb_pre_edit (rgb_out before the edit layer's pointwise pass) and rgb_pre_detail (before Texture and Clarity),
    // each only when that pass runs;
    // rgb_scene (the scene stage's result: ACES2065-1 after W, at gain 1; only when that stage runs); rgb_moire (plan 25b: the input after
    // the masks' moire pass, when it runs without the scene stage) and moire_m (m of the last mask whose moire pass ran, in the first W x H
    // floats); rgb_mask_ev (plan 29 task 5b: the light after the masks' Exposure pass, at gain 1, when it runs);
    // rgb_pre is ProPhoto . W . gain from the
    // CPU (W only with wb_custom), and raw_film ... raw_halation are multiplied by to_log's scale on the CPU (they keep
    // their meaning: the values at the scene gain); so is raw_light (after film_light.comp, only when that pass runs).
    // pixel_size_um and inject as for run_stage.
    // Throws std::invalid_argument for a bad size, std::logic_error before configure().
    Result render(std::span<const float> aces, int width, int height, bool keep_taps = false, double pixel_size_um = 0,
                  const StochasticInjection* inject = nullptr, std::optional<Vec2> as_shot_xy = std::nullopt, const std::optional<std::array<double, 9>>& toned = std::nullopt);

    // One photo's input (ACES2065-1, H*W*3 float32) in a persistent Device buffer until the next set_input. The
    // photo's auto exposure is settings.ae_ev (P11-R8), not an input.
    // The per-size buffers (input, two work buffers, the stage caches K1 and K2, Host staging) are grow-only by byte
    // capacity: they are reallocated only when an input needs more bytes than they hold, so alternating sizes
    // allocate nothing once the largest has been seen. (render_gpu's own temporaries, e.g. the blur and mist grids,
    // are grown on demand too.) Every set_input invalidates the stage caches, even for the same data.
    // Throws std::invalid_argument for width or height <= 0 or a wrong span size. Any later throw (an allocation, a
    // deferred GPU error) leaves no input: width() 0 and render_gpu throwing until the next successful set_input.
    // as_shot_xy: the photo's as-shot light, kept for the white-balance shift (render_gpu with wb_custom and none:
    // std::logic_error).
    // toned: the light was made from a finished picture (neutral::light): its file's linear RGB -> ACES2065-1 (raw::LinearImage::toned). Only film
    // None looks at it: the tone curve goes back on in the file's own RGB, where it was undone.
    void set_input(std::span<const float> aces, int width, int height, std::optional<Vec2> as_shot_xy = std::nullopt, const std::optional<std::array<double, 9>>& toned = std::nullopt);
    // Plan 17c (P17c-R4): as set_input, from a RAW's codes (width*height*3 uint16): the Device input holds code_value(c) of
    // each code, bit for bit what set_input of those floats holds. The codes go up through the strips into work_a_, then
    // widen.comp looks each one up in a 65,536-float table (made once per Pipeline). Throws as set_input.
    void set_input_codes(std::span<const uint16_t> codes, int width, int height, std::optional<Vec2> as_shot_xy = std::nullopt);
    // Plan 17d (P17d-R5): as set_input, the floats made on the CPU strip by strip straight into the Host staging buffer:
    // fill(first, count, out) writes the count * 3 floats of pixels [first, first + count) to out. A strip is a whole number of
    // pixels, at most kStageBytes. The Device input is bit for bit set_input of the floats the fill makes. Throws as set_input;
    // a throw from fill leaves no input.
    void set_input_fill(int width, int height, std::optional<Vec2> as_shot_xy,
                        const std::function<void(size_t first, size_t count, float* out)>& fill, const std::optional<std::array<double, 9>>& toned = std::nullopt);
    // The Host staging buffer's most bytes (plan 17b): set_input, read_output and the other read-backs move a larger picture
    // in strips of this size.
    static constexpr VkDeviceSize kStageBytes = VkDeviceSize(64) << 20;
    // This pipeline's input = src's input area-averaged on the GPU to preview_size(src.width(), src.height(),
    // long_side); as_shot_xy and toned copied from src. Both pipelines must share the gpu::Context. Sets the downscale factor
    // k = src long side / own long side (1 for set_input; times src's own k when src is itself downscaled), used by
    // render_gpu: unsharp_sigma / k, scanner_lens_blur / k (P5-R6). The grain and glare settings stay as they are,
    // the grain blur and the grain's multiplicative unsharp sigma in the preview's own pixels too (Ruling T10-4,
    // confirmed 2026-11-20 in plan 10 task 6: sigma / k made the preview grain stronger than the export). The pixel
    // size stays pixel_size_um(film_format_mm, own width, own height). Recorded, not submitted (the next render_gpu's submit runs
    // it). Otherwise as set_input (buffers, stage caches, output()).
    // Throws std::logic_error when src has no input, std::invalid_argument for src == this, another context,
    // long_side <= 0 or a size the downscale cannot take (Downscale::reserve); these leave this pipeline as it was. A
    // later throw (an allocation) leaves no input, as for set_input.
    void set_input_downscaled(const Pipeline& src, int long_side);
    // P14b-R3: this pipeline's input = aces, already reduced from a photo whose long side is source_long_side (a film
    // thumbnail's, app::reduce_aces), as set_input, with the downscale factor k = source_long_side / own long side: the
    // values set_input_downscaled(src, long_side) of that photo would give (unsharp_sigma / k, scanner_lens_blur / k, the
    // rest as there). set_input and set_input_downscaled are unchanged. Throws as set_input, and std::invalid_argument for a
    // source_long_side below the own long side (before anything of this pipeline changes).
    void set_input_reduced(std::span<const float> aces, int width, int height, std::optional<Vec2> as_shot_xy,
                           int source_long_side, const std::optional<std::array<double, 9>>& toned = std::nullopt);
    // No input and no output any more, and every buffer of a picture's size goes: they only grow otherwise (plan 31: after a larger photo)
    void free_image();
    // All stages from the current input into output() with the configured settings; flushes once at the end.
    // The input buffer is not modified (expose works on a copy). pixel_size_um and inject as for render().
    // Stage cache (P5-R5; not with inject, run_stage or keep_taps): K1 holds the linear expose result at gain 1 (just
    // before to_log), K2 cmy_film; each render that runs a stage refills its cache. When nothing K2 depends on has
    // changed the render starts at print_expose (scan for scan_film) from K2; else, when nothing K1 depends on has
    // changed, the boost is off and the Scene Curve is identity, at to_log from K1; else from the input (K1 is
    // refilled only on that last path without the boost and the Scene Curve). The Tone Curve is after K2 (not in a
    // key). The result is the same bits either way. K1's key holds the scene adjustments (scene.effective(); SceneAdjust{}
    // with the stage off) next to W: with the scene stage running W is in it and not in the later matrices, and a K1 or K2
    // hit runs no scene stage (its result is in the cache). K1's key and KT's hold sharpen.effective() too (plan 19, P19-R6: Sharpen{}
    // while it is off; the sharpening itself has no cache, it runs on every render of the scene stage), and so does Defringe (plan
    // 20b: lens.defringe.effective(), Defringe{} while it is off; no cache of its own either). K0 (plan 18, P18-R7) holds
    // the noise reduction's result while it is
    // on: a render whose noise reduction fields (effective()) and input are K0's runs only CALIBRATE of the scene stage. KT holds
    // Dehaze's transmission T while Dehaze is on (key: the input, effective() with dehaze 0, W): a render that changes only the
    // amount, the gain or later fields runs CALIBRATE and HAZE_APPLY.
    // KM (plan 23, P23-R1, R5): the camera mist's result (expose's buffer just after the mist, before the lens blur), on drag
    // frames only (set_drag_lite) and only on the K1 path (no boost, identity Scene Curve), while the camera mist is on. Its key is
    // K1's with the fields read only after the mist (expose_effects': halation, scatter, lens_blur_um; the light before the film) reset (km_key_of): a K1
    // miss whose KM key matches copies KM and goes on at the lens blur (no input copy, scene stage, expose.comp, boost or
    // mist). W x H x 12 B (about 69 MiB for a 3000 x 2000 preview), released at the first render with the camera mist off.
    // Masks (plan 24) are applied after K2. Plan 25b (P25b-R8): the id, show, amount, moire and parts of every mask whose moire pass runs,
    // with the frame and the upright size (MoireDigest), are in K1's key and KT's (K2, KM and KX hold K1's; K0 is before the moire pass);
    // plan 29 task 5b: those of every mask whose Exposure pass runs, with its exposure_ev, are in K1's key (not KT's);
    // the other mask fields are in no key, so a render that changes only them is a K2 hit.
    // KX (plan 24 task 14): on drag frames with masks (and a film), rgb_out after the Tone Curve, before the masks. Its key is the K2 key
    // the frame used and the settings without their masks, and the output gamut (kx_key). A drag frame whose K2 hits and whose KX key matches
    // copies KX and runs only the masks and the border (no print, scan, compress or encode). W x H x 12 B, released at the first render
    // without masks or with film None; no render without masks allocates it.
    // Plan 23b (P23b-R3): every render but a Drag frame frees the mist FFT grid and its scratch at its end (Mist::release_grid), so
    // they exist only while a render runs; a Drag frame keeps them.
    // Throws std::logic_error before configure() or set_input().
    void render_gpu(double pixel_size_um = 0, const StochasticInjection* inject = nullptr);
    // Plan 18 task 5b (P18-R13). Drag frames only (render_thread's Drag job on the preview pipeline): while on, render_gpu computes a
    // missed noise reduction or Dehaze transmission with the fast guided filter on a grid kDragLiteScale times smaller; its cache
    // entries are marked lite and no render with it off uses them. render(), render_reduced_grain and exports ignore it. Off by default.
    // Plan 23 task 3 (P23-R2): it also computes both mists' blur kMistDragScale times smaller (Mist::apply's scale); a K1, K2 or KM
    // made through that camera mist is lite. The enlarger mist runs on every frame after K2 (no cache to mark).
    void set_drag_lite(bool on) { drag_lite_ = on; }
    // For a drag seen at 100 % (0.1.1): render_gpu's stages after K2 run only on the 16 px workgroups that cover `area` and their blurs'
    // reach. output() then holds the whole render's bits inside `area` and OLD OR UNDEFINED pixels elsewhere: no scope, Navigator, read_pixel
    // or other view may read it. The film stages stay whole (the grain's sums and the recursive blurs need every pixel), so K1, K2 and KM are
    // the whole render's. The whole picture is made as always with film None, masks, the enlarger mist, Texture or Clarity, or a blur after
    // K2 of sigma >= 3 (recursive): area_used() says which it was, of the last render. Empty optional: off.
    // std::invalid_argument from render_gpu for an area not inside the picture.
    // With the camera mist on, these frames keep its result (KM) if the card has room for 12 B a pixel more; the next whole render frees it.
    void set_drag_area(std::optional<Rect> area) { drag_area_ = area; }
    bool area_used() const { return area_used_; }
    // The camera mist's spectra of a drag frame, without a picture: a drag frame that hits K2 builds none, so the first one that
    // runs the mist would. pixel_size_um as render_gpu's. Nothing without a film or an active camera mist.
    void warm_drag_mist(double pixel_size_um = 0);
    // Drag frames keep K2's moire: on a lite drag frame whose K2 key differs from the held one only in the parts of masks in the moire
    // digest, the held K2 (made since the last end_drag_keep) is used. Non-lite renders never keep. After a Release or a Load the next drag
    // frame may not keep (record()): it runs the chain once, so a stroke keeps the moire of its own start, never an older stroke's
    void end_drag_keep() { drag_keep_ = false; }
    // Plan 16b task 3b (P16b-R21, "keep grain size" on a reduced export): render_gpu with the picture reduced to w2 x h2 just before the
    // grain. Expose (the light before the film, mist, lens blur, scatter, halation) and develop's DIR diffusion run at the input's size and
    // pixel size; then cmy_pre_grain (the film's dye density) is area-averaged to w2 x h2 (Downscale, reduce_rgb's weights) as density;
    // the grain is drawn there at the INPUT's pixel size, so its particles keep their size in px; print (the enlarger mist at the pixel size
    // times f, f = max(width, height) / max(w2, h2): its size on the film), scan, compress and encode (the edit layer, the Tone Curve, the
    // border) run at w2 x h2. What is set in px keeps its px, as spektrafilm's scan does (scanning.py:149-153): the grain blur, the glare
    // blur, the scanner blur and unsharp mask (/ k as render_gpu), so the grain looks as at 1:1 on the input. The result (rgb_out, w2*h2*3)
    // goes into out. K1 is used and filled as by render_gpu; K2 is neither read nor written. Nothing new is allocated (the
    // reduction's intermediate is a free work buffer). At the input's own size the result is render_gpu's up to the area average's rounding
    // (its weights are a GPU division: a few ulp, and the grain draws they move; test_keep_grain). output() throws
    // afterwards until the next render_gpu (it does not hold a picture of the input's size).
    // Throws std::invalid_argument unless 0 < w2 <= width(), 0 < h2 <= height() and out.size() == w2*h2*3; std::logic_error as render_gpu
    // and with film None (no film, no grain).
    void render_reduced_grain(int w2, int h2, std::span<float> out, double pixel_size_um = 0);
    // rgb_out of the last render_gpu (H*W*3 float32, Device; the buffer may be larger than that). It is overwritten by
    // the next render_gpu or render. It means "the result of the last render_gpu": configure() does not clear it (a
    // canvas keeps showing it while it re-renders), set_input does, and so does a render_gpu that throws midway.
    // Throws std::logic_error before a render_gpu of the current input.
    const gpu::Buffer& output() const;
    // The current input (H*W*3 float32 ACES2065-1, Device; the buffer may be larger): set_input's copy or
    // set_input_downscaled's average. Valid until the next set_input*. Throws std::logic_error when there is no input.
    const gpu::Buffer& input() const;
    void read_output(std::span<float> out);   // copies output() into out; std::invalid_argument unless out.size() == W*H*3
    // One pixel of output() as read_output gives it (the 12 bytes at (y*W+x)*12 copied, not the whole picture), for the
    // eyedropper (P12-R7). std::out_of_range unless 0 <= x < W and 0 <= y < H; std::logic_error before a render_gpu.
    Vec3 read_pixel(int x, int y);
    int width() const { return width_; }      // of the current input (0 before set_input)
    int height() const { return height_; }
    // The haze light A of the last render that ran Dehaze (tests); nullopt before one. (Not named haze_light: a member of that
    // name would hide the free function inside Pipeline.)
    std::optional<Vec3> last_haze_light() const { return haze_light_; }

private:
    using StepFn = std::function<void(const char*)>;   // called after each phase of record(); empty: none
    // A float32 constant table on the GPU and the values it holds; upload() replaces them only when they change.
    struct Table {
        std::vector<float> values;
        std::unique_ptr<gpu::Buffer> buf;
    };
    void upload(Table& t, std::vector<float>&& values);
    // configure()'s last uploads, for a film and for film None: the curve tables and the edit layer's uniforms.
    void upload_curves(const Digested& d, TransferFunction oetf);
    // Stage cache keys (P5-R5): everything the cached image depends on, compared with operator==.
    // P25b-R8: the masks whose moire pass runs, in order, with name, edit and tone_curve at their defaults (id, show, amount, moire and
    // parts stay), and set_masks' frame and upright size; all defaults when no moire pass runs.
    // Plan 29 task 5b: with exposure, also the masks whose Exposure pass runs (their exposure_ev stays); without it (KT's key, Dehaze is
    // before that pass) every exposure_ev is 0. A mask of exposure 0 adds nothing, so its keys are those of before.
    struct MoireDigest {
        std::vector<Mask> masks;
        Mat3 frame{};
        int upright_w = 0, upright_h = 0;
        friend bool operator==(const MoireDigest&, const MoireDigest&) = default;
    };
    MoireDigest moire_digest(bool exposure = true) const;   // this render's
    struct K1Key {   // K1: the linear expose result at gain 1, before to_log
        uint64_t input = 0;   // set_input generation
        double pixel_size_um = 0;
        std::string film;
        double film_exposure_ev = 0;
        SpatialDigest spatial;   // the fields expose reads; the develop, print and scan fields are reset
        Mat3 wb;                 // the white-balance matrix W actually used (identity when not wb_custom)
        CurveSet scene_curve;    // P11-R3: in K2's key through K1; K1 itself restarts only when it is identity
        double curve_gain = 0;   // the gain before the Scene Curve or the date stamp (its light does not follow the gain); 0 without both
        std::string camera_filter;   // P13-R4: the filter multiplies the film sensitivity (the tc_lut)
        // P15-R7: the light before the film; all defaults when its pass does not run (an off part's fields are reset)
        LeakSettings leak;
        StampSettings stamp;
        std::string stamp_text;
        int stamp_turn = 0, leak_turn = 0;
        Vec3 light_rgb{};   // daylight * film_grey_raw of the film
        SceneAdjust scene;  // plan 18 (P18-R7): settings.scene.effective(); SceneAdjust{} with the scene stage off
        bool lite = false;  // task 5b (P18-R13): made through a lite K0 or KT entry, or a drag frame's small camera mist (P23-R2); K2 through this
        Sharpen sharpen{};  // plan 19 (P19-R6): settings.sharpen.effective(); Sharpen{} when it is off
        Defringe defringe{};   // plan 20b (P20b-R11): settings.lens.defringe.effective(); Defringe{} when it is off
        MoireDigest moire{};   // plan 25b (P25b-R8)
        friend bool operator==(const K1Key&, const K1Key&) = default;
    };
    struct K2Key {   // K2: cmy_film
        K1Key k1;
        double gain = 0;   // the scene gain: to_log's scale, or in the expose matrix with the boost on
        double dir_diffusion_size_um = 0, dir_diffusion_tail_um = 0, dir_diffusion_tail_weight = 0;
        bool dir_active = false;
        Vec3 gamma_samelayer{};
        Vec2 gamma_r_to_gb{}, gamma_g_to_rb{}, gamma_b_to_rg{};
        double dir_amount = 0, inhibition_samelayer = 0, inhibition_interlayer = 0;
        Vec3 langmuir_donor_k{}, langmuir_receiver_k{};
        StochasticDigest grain;   // the glare fields are reset
        bool stochastic_effects = false;
        std::optional<double> film_development_time;   // P13-R3: a BW film's curves (K1's film name is the profile)
        friend bool operator==(const K2Key&, const K2Key&) = default;
    };
    struct K0Key {   // K0: the noise reduction's result, on the input before W (P18-R3)
        uint64_t input = 0;
        SceneAdjust nr;   // effective() with the seven calibration fields and dehaze 0
        bool lite = false;   // task 5b: computed on the drag approximation's small grid
        friend bool operator==(const K0Key&, const K0Key&) = default;
    };
    struct KTKey {   // KT: Dehaze's transmission T (P18-R6, R7); not the amount (T does not depend on it), not the gain
        uint64_t input = 0;
        SceneAdjust scene;   // effective() with dehaze 0
        Mat3 wb;             // W
        bool lite = false;   // task 5b: computed on the drag approximation's small grid
        Sharpen sharpen{};   // plan 19 (P19-R6): effective(); T is computed from X, after the sharpening
        Defringe defringe{};   // plan 20b: effective(); and after Defringe
        MoireDigest moire{};   // plan 25b (P25b-R8): and after the masks' moire pass
        friend bool operator==(const KTKey&, const KTKey&) = default;
    };
    struct KXKey {   // KX (plan 24 task 14): the picture before the masks
        K2Key k2;            // the K2 it was made from
        RenderSettings s;    // the settings without their masks: print, scan, encode, edit layer, Tone Curve, output space, ...
        OutputGamut gamut{};
        friend bool operator==(const KXKey&, const KXKey&) = default;
    };
    // KX's key of this render: *k2_key_ (set once K2 was hit or filled) and the settings with masks cleared. A digest its settings do
    // not give is not in it, so configure(Digested) drops KX's key (configure(RenderSettings) does not: its digest is the settings').
    KXKey kx_key() const;
    void configure_digest(Digested d);   // both configure()s
    static K1Key km_key_of(K1Key k);   // KM's key (P23-R1): k with the fields read only after the mist at their defaults
    K0Key k0_key() const;              // this render's exact K0 key
    KTKey kt_key(const Mat3& w) const;   // this render's exact KT key for W = w
    // The stage chain from the current input into work_b_ (= output()), recorded and not flushed. tap: copies the
    // stage outputs and sub-taps (render's keep_taps); step: render's timing laps. Uses the stage cache unless tap
    // or inject is set. reduce_to (w2, h2; {0, 0}: none): render_reduced_grain's path, no K2. lite: render_gpu's drag_lite_; the
    // frame is lite (lite_frame_) only with the cache on and no reduce_to.
    void record(double pixel_size_um, const StochasticInjection* inject, const std::function<void(const char*, gpu::Buffer&)>& tap,
                const StepFn& step, std::pair<int, int> reduce_to = {0, 0}, bool lite = false);
    double gain() const;   // 2^((auto_exposure ? settings.ae_ev : 0) + exposure_ev) (P11-R8)
    // W of the current settings for as_shot_xy: identity when not wb_custom; std::logic_error for wb_custom without it.
    Mat3 wb_shift(const std::optional<Vec2>& as_shot_xy) const;
    double to_log_scale() const {   // P5-R4; 1 when the gain is before the boost or the Scene Curve (P11-R3)
        return digested_.spatial.boost_ev != 0 || !digested_.s.scene_curve.identity() ? 1.0 : gain();
    }
    bool scene_on() const {   // plan 19 (P19-R3): sharpening too; plan 20b (P20b-R11): Defringe too
        return !digested_.s.scene.identity() || digested_.s.sharpen.on() || digested_.s.lens.defringe.on();
    }
    // The pre-film scene stage (P18-R3, R7) from *in_ into x (the buffer today's copy lands in), at gain 1 and after W: noise
    // reduction (into K0, skipped when cache and K0's key match), Defringe (plan 20b: DEFRINGE into s1, which the later passes read
    // in place of the input), the sharpening (plan 19: SHARP_LUMA into x, free until CALIBRATE; its blur into s2),
    // CALIBRATE with C . W (and the sharpening's last step), Dehaze (dehaze()). s1..s3: free image buffers (the other work buffer,
    // k1_, k2_), their cache keys reset only when a pass uses them. step: the "scene_nr" lap when the noise reduction ran,
    // "scene_sharpen" when the sharpening ran, "scene_haze" when Dehaze computed T.
    // moire (plan 25b, P25b-R3): after Defringe the masks' moire pass on s1 (src copied there first when it is the input or K0), with
    // x and s2 as its c and g (both free until the sharpening).
    using TapFn = std::function<void(const char*, gpu::Buffer&)>;   // copies a sub-tap; empty: no sub-taps
    void scene_stage(gpu::Buffer& x, int width, int height, const Mat3& w, gpu::Buffer& s1, gpu::Buffer& s2, gpu::Buffer& s3,
                     const TapFn& tap, bool cache, const StepFn& step, bool moire = false);
    // P25b-R10: mask mk's m folded from its parts into m (width x height float), apply_masks' loop moved here unchanged. Its brush
    // planes are fetched here (stamped as needed), and the planes are trimmed to their cap after it.
    void fold_mask(const Mask& mk, gpu::Buffer& m, int width, int height);
    // P25b-R3, R4: every mask whose moire pass runs (moire_runs), in order, on x (the input domain, before W) with free c, g buffers (each
    // caller's g is k1_: K1's key is reset): m into mask_m_ (grown to width x height), SPLIT x -> c, g = Blur's Gaussian of c, BLEND in place
    // on x. Profile scope "scene_moire"; sub-tap moire_m (m copied into c's front).
    void moire_pass(gpu::Buffer& x, int width, int height, double k, gpu::Buffer& c, gpu::Buffer& g, const TapFn& tap = {});
    // Plan 29 task 5b: every mask whose Exposure pass runs (shown, amount, parts, exposure_ev != 0), in order, in place on x (the light the
    // film's expose or film None's neutral takes, at gain 1): m into mask_m_, then x 2^(exposure_ev amount / 100 m) (scene_adjust.comp
    // MASK_EV). No other buffer. Profile scope "scene_mask_ev".
    void mask_ev_pass(gpu::Buffer& x, int width, int height);
    // P18-R5: *in_ -> *k0_, colour then luminance (each only when on); s1..s3 as scene_stage's. Resets K1's and K2's keys. On a lite
    // frame (P18-R13) it and dehaze() compute the guided filter on a kDragLiteScale times smaller grid in the front of s1..s3.
    void noise_reduction(int width, int height, gpu::Buffer& s1, gpu::Buffer& s2, gpu::Buffer& s3);
    // P18-R6 in place on x (CALIBRATE's result; w = W, cw = C . W): A from the input's small picture (read back once per input,
    // haze_gen_) after cw; T into KT unless cache and KT's key match (then only HAZE_APPLY; computing T resets K1's and K2's keys);
    // s1..s3 as scene_stage's.
    void dehaze(gpu::Buffer& x, int width, int height, const Mat3& w, const Mat3& cw, gpu::Buffer& s1, gpu::Buffer& s2,
                gpu::Buffer& s3, bool cache, const StepFn& step);
    // The Scene Curve (scene_curve.comp, P11-R3): out = curve(m . in), m = gain . aces_to_prophoto (. W); in is not
    // modified.
    void scene_curve(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Mat3& m);
    // filming.expose (research B.1) with xyz = m * in: expose.comp (linear raw_film), boost, camera mist, lens blur, the light before the film
    // (film_light.comp, P15-R7: only when light_on(); sub-tap raw_light; the leak scaled by gain() / scale: scene referred, so
    // the gain-1 K1 holds it unscaled; the date stamp by 1 / scale: the same at any exposure), scatter, halation, to_log.comp with `scale` -> out. Uses in as scratch (its contents are lost). run_stage
    // passes m_first (in = ProPhoto rgb_pre) and scale 1; render passes its ACES matrix and to_log_scale().
    // k1: when non-null, receives a copy of the linear result before to_log (the stage cache K1).
    // km (P23-R1): when non-null and not km_hit, receives a copy of the result just after the camera mist (the stage cache KM);
    // km_hit: out = *km instead of everything up to and including the mist (in is not read), then on from the lens blur.
    void expose(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Mat3& m, double pixel_size_um,
                const TapFn& tap, double scale, gpu::Buffer* k1 = nullptr, gpu::Buffer* km = nullptr, bool km_hit = false);
    void to_log(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double scale);   // to_log.comp; out may be in
    // Mist::apply for the camera (slot 0) or the enlarger mist (slot 1); a drag frame's at kMistDragScale. With lean_ (plan 31 task 8) the
    // scratch image buffers, idle now, go first (the next blur makes them again) and once more when the render ends, the spectra are in
    // system memory, and the grid goes at once.
    void mist(gpu::Buffer& buf, int width, int height, const MistSettings& m, double pixel_size_um, int slot, bool one_lane);
    // True when the mists of a render of the input (the enlarger's on w x h at enlarger_px) would not fit the card the fast way: what this
    // pipeline would still take on top of our usage leaves less than kGpuHeadroom of our budget, or takes all programs together past 4/5 of
    // the card (this PC nearly froze at 9 to 10.6 of its 12 GB: plan 23b). A picture under kLeanPixels is never slowed down.
    // mask_m: a mask's moire or Exposure pass runs (mask_m_). planes: the bytes of mask planes still to be made.
    bool card_short(double px, int w, int h, double enlarger_px, bool mask_m, uint64_t planes);
    // filming.develop (research A.3 D1-D3, B.1): log_e_film -> cmy_pre_grain (develop_b) -> grain when active -> cmy_film.
    // pixel_size_um and tap: the DIR-coupler diffusion and grain size and the sub-taps dir_corr, dir_corr_blur,
    // cmy_pre_grain and, with the grain on, grain_pre_usm, grain_usm (as for expose). With the grain on, `in` is scratch
    // (its contents are lost). with_grain false: ends at cmy_pre_grain (render_reduced_grain draws the grain later).
    void develop(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double pixel_size_um, const TapFn& tap = {},
                 const StochasticInjection* inject = nullptr, bool with_grain = true);
    // apply_grain, sub-layer model (research B.2-B.4, B.8, E.6): io holds cmy_pre_grain on entry and cmy_film on exit;
    // acc is scratch; dir_tmp_ must hold the image (develop grows it). grain_sample.comp accumulates the layers without dye-cloud blur (FIR radius 0) into acc; each
    // sub-layer with blurred layers is sampled into dir_tmp_, blurred into dir_tmp2_ and added (research E.4 a).
    // Then the finish of 28bf883 (P10-R16): the grain blur (sub-tap grain_pre_usm), the multiplicative unsharp mask
    // (grain_usm.comp CLAMP, Gaussian mult_usm_sigma, POWER; sum_reduce.comp's per-channel sums stay on the GPU), and
    // grain_usm.comp FINISH: times sum D / sum out per channel (sub-tap grain_usm), minus density_min into io. With
    // mult_usm_amount 0 (spatial effects off) only FINISH, at scale 1. inject->grain_counts replaces the Philox draws.
    void grain(gpu::Buffer& io, gpu::Buffer& acc, int width, int height, double pixel_size_um,
               const StochasticInjection* inject, const TapFn& tap);
    // printing.expose (research A.3 X2-X6, B.7): print_expose.comp (linear raw_print), enlarger mist, to_log.comp:
    // cmy_film -> log_e_print. pixel_size_um and tap: the mist size and the sub-taps raw_print, raw_print_mist.
    void print_expose(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double pixel_size_um,
                      const TapFn& tap = {});
    // printing.develop (research A.3 V1): log_e_print -> cmy_print.
    void print_develop(gpu::Buffer& in, gpu::Buffer& out, int width, int height);
    // scanning.scan (research A.3 S1a-S1e, B.7): cmy_print (cmy_film when scan_film) -> scan_a (XYZ; sub-tap
    // xyz_pre_glare) -> print glare in XYZ when active, not for scan_film (sub-tap xyz_glare) -> scan_b -> rgb_lin.
    // inject->glare_field replaces the Philox lognormal field.
    void scan(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const TapFn& tap = {},
              const StochasticInjection* inject = nullptr);
    // Print glare (research B.7): xyz += G(L; glare_blur) / 100 * illuminant_xyz in place; L lognormal. Uses dir_tmp_ and
    // dir_tmp2_ as scratch.
    void glare(gpu::Buffer& xyz, int width, int height, const StochasticInjection* inject);
    // Output gamut compression in output_gamut() (P10-R2): rgb_lin -> rgb_compressed. Oklch: compress_rgb_oklch_chroma
    // (28bf883); Cam16Classic: research A.5 "Output", CAM16-UCS.
    void compress(gpu::Buffer& in, gpu::Buffer& out, int width, int height);
    // Scanner lens blur and unsharp mask (research B.8), then output encoding (A.3 S3): rgb_compressed -> rgb_out,
    // then, unless identity, the Tone Curve in place on rgb_out (tone_curve.comp, P11-R4).
    // Both blurs are in pixels: their sigmas are divided by the downscale factor k (P5-R6).
    // Between the two, unless the edit layer's pointwise part is identity, edit_layer.comp in place (P12-R3), then,
    // unless Texture and Clarity are 0 or the long side is < 8 px, edit_detail() (P12-R6).
    // Clobbers `in` and `out`; sub-taps rgb_scan_blur, rgb_unsharp, rgb_pre_edit and rgb_pre_detail (with those passes),
    // rgb_pre_tone (with a Tone Curve). step: called with "encode" after the encoding,
    // "edit_layer" and "edit_detail" after the edit passes and "tone_curve" after the Tone Curve (render's timing laps).
    // masks (plan 24 task 5): the mask tail (apply_masks) after the Tone Curve, with the lap "masks".
    // kx (plan 24 task 14): when non-null, receives rgb_out after the Tone Curve, before the masks (the stage cache KX).
    void encode(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double k, const TapFn& tap = {},
                const StepFn& step = {}, bool masks = false, gpu::Buffer* kx = nullptr);
    // encode's end on out (rgb_out before the masks): the masks (in: free, each mask's adjusted copy); a KX hit runs only this.
    void finish(gpu::Buffer& out, gpu::Buffer& in, int width, int height, const StepFn& step, bool masks);
    // Texture and Clarity of e (edit_detail.comp, P12-R6) in place on io: NaN -> 0 and [0, 1] first when e's pointwise pass
    // did not run, then per non-zero one blur_.gaussian(io -> blurred) and the pass. `blurred` is any free image buffer
    // (encode's spent input), so the pass needs no buffer of its own beyond Blur's scratch.
    void edit_detail(gpu::Buffer& io, gpu::Buffer& blurred, int width, int height, const EditLayer& e);
    // P24-R5: settings.masks in order on out (rgb_out, width x height) with tmp (encode's spent input) as each mask's adjusted copy;
    // see set_masks.
    void apply_masks(gpu::Buffer& out, gpu::Buffer& tmp, int width, int height);
    void require_configured() const;
    void new_input(int width, int height);   // set_input*: grows the buffers, clears output() and the caches
    // Host <-> Device through stage_ in strips of at most kStageBytes (plan 17b, owner 2026-12-06: no Host copy of a whole
    // picture): each strip's copy is submitted (Buffer::data() flushes) before stage_ is written or read again. The
    // bytes are the same as one copy of the whole range. kStageBytes is public (tests/test_stage_strips.cpp).
    void upload_strips(const void* src, gpu::Buffer& dst, size_t bytes);
    void download_strips(gpu::Buffer& src, void* dst, size_t bytes);
    // P15-R7: the leak is on with an amount above 0, and the stamp is on with a non-empty text (a film only: expose is the
    // film's). A leak of amount 0 adds nothing: no pass, and K1's key as with the marks off.
    bool leak_on() const { return digested_.s.marks.leak.active && digested_.s.marks.leak.amount > 0; }
    bool stamp_on() const { return digested_.s.marks.stamp.active && !stamp_text_.empty(); }
    bool light_on() const { return leak_on() || stamp_on(); }
    // The leak field and the stamp mask of a width x height picture into light_tab_ (uploaded only when they changed: a
    // flush then), through leak_cache_ and stamp_cache_. Called before expose() records (record, run_stage).
    void upload_light(int width, int height);

    gpu::Context& ctx_;
    const Baked& baked_;
    gpu::Kernel expose_kernel_;
    gpu::Kernel develop_kernel_;     // develop_a: log_e_film -> dir_corr
    gpu::Kernel develop_b_kernel_;   // develop_b: log_e_film, dir_corr_blur -> cmy_pre_grain (grain, when active, then gives cmy_film)
    gpu::Kernel print_expose_kernel_;
    gpu::Kernel print_develop_kernel_;
    gpu::Kernel scan_a_kernel_;   // cmy -> xyz
    gpu::Kernel scan_b_kernel_;   // xyz -> rgb_lin
    gpu::Kernel glare_kernel_;
    gpu::Kernel compress_oklch_kernel_;
    gpu::Kernel compress_cam16_kernel_;
    gpu::Kernel encode_kernel_;
    gpu::Kernel scene_curve_kernel_;   // P11-R3
    gpu::Kernel tone_curve_kernel_;    // P11-R4
    gpu::Kernel edit_layer_kernel_;    // P12-R3: the pointwise pass of the edit layer
    gpu::Kernel edit_detail_kernel_;   // P12-R6: Texture and Clarity
    gpu::Kernel neutral_kernel_;       // P-N6: film None
    gpu::Kernel to_log_kernel_;
    gpu::Kernel grain_sample_kernel_;
    gpu::Kernel grain_usm_kernel_;     // grain_usm.comp: CLAMP, POWER, FINISH
    gpu::Kernel sum_reduce_kernel_;    // sum_reduce.comp: the unsharp mask's per-channel sums
    gpu::Kernel film_light_kernel_;    // P15-R7: the light leak and the date stamp
    gpu::Kernel widen_kernel_;         // P17c-R4: set_input_codes' codes -> floats through widen_lut_
    gpu::Kernel scene_kernel_;         // plan 18: scene_adjust.comp, 4 bindings, push ScenePush (<= 128 bytes)
    gpu::Kernel min_kernel_;           // plan 18 task 4: min_filter.comp, 2 bindings (Dehaze's dark channel window)
    gpu::Buffer usm_partial_, usm_sums_;   // sum_reduce's six sums per workgroup of pass 1, and the six sums (Device)
    Boost boost_;
    Blur blur_;
    Mist mist_;   // camera (slot 0) and enlarger (slot 1) mist: one grid, spectra cached per slot (P8-R31)
    Downscale downscale_;   // set_input_downscaled
    std::unique_ptr<gpu::Buffer> dir_tmp_;  // third image buffer of scatter and halation; second and third image buffer of the
    std::unique_ptr<gpu::Buffer> dir_tmp2_; // DIR-coupler diffusion (and of the dye-cloud and grain blurs); grown on demand
    std::unique_ptr<gpu::Buffer> in_;       // the input (Device), set_input
    std::unique_ptr<gpu::Buffer> work_a_;   // the two work buffers of the stage chain (Device); the result ends in work_b_
    std::unique_ptr<gpu::Buffer> work_b_;
    std::unique_ptr<gpu::Buffer> stage_;    // Host side of every upload and download, at most kStageBytes
    std::unique_ptr<gpu::Buffer> k1_, k2_;  // the stage caches (Device): linear expose result at gain 1, cmy_film
    std::optional<K1Key> k1_key_;           // what k1_ / k2_ hold; empty: nothing
    std::optional<K2Key> k2_key_;
    // K0 (P18-R7): W x H x 12 B, only while the noise reduction is on (owner Q3 "켰을때만 둬"); released at the first render
    // without it. That is about 275 MiB for a 24 MP original and 69 MiB for a 3000 x 2000 preview, so it is not kept for photos
    // that do not use it.
    std::unique_ptr<gpu::Buffer> k0_;
    std::optional<K0Key> k0_key_;
    // KT (P18-R7): W x H x 4 B (one channel), only while dehaze != 0 (owner N2 / Q3); released at the first render without it. That
    // is about 92 MiB for a 24 MP original and 23 MiB for a 3000 x 2000 preview: a quarter of K0, since T is one channel.
    std::unique_ptr<gpu::Buffer> kt_;
    std::optional<KTKey> kt_key_;
    // KM (plan 23, P23-R1, R5): W x H x 12 B, the camera mist's result of a drag frame; only while the camera mist is on (released
    // at the first render without it), and only on the pipeline that renders drag frames (the preview's).
    std::unique_ptr<gpu::Buffer> km_;
    std::optional<K1Key> km_key_;
    // KX (plan 24 task 14): W x H x 12 B, a drag frame's picture before the masks; only while the settings have masks and a film
    // (released at the first render without), and only on the pipeline that renders drag frames.
    std::unique_ptr<gpu::Buffer> kx_;
    std::optional<KXKey> kx_key_;
    // KP (mask speed T3): on drag frames with masks, the picture after the masks `before` (the ones ahead of the mask that changed
    // since the last drag frame): the next frame copies it and folds and blends only from there. It is made from KX's picture, so
    // it is dropped wherever KX is; W x H x 12 B, not made while the GPU's memory budget has no room.
    struct KpKey {
        std::vector<Mask> before;
        Mat3 frame{};
        int uw = 0, uh = 0;
        bool operator==(const KpKey&) const = default;
    };
    std::unique_ptr<gpu::Buffer> kp_;
    std::optional<KpKey> kp_key_;
    std::vector<Mask> drag_masks_;   // the last drag frame's: what changed since is where KP is worth keeping
    std::unique_ptr<gpu::Buffer> haze_small_;   // 64 x 64 x 3 float (Device, 48 KiB), the input's area average for A; kept
    std::vector<float> haze_px_;                // its host copy (haze_w_ x haze_h_); haze_gen_ the input generation it belongs to
    int haze_w_ = 0, haze_h_ = 0;
    uint64_t haze_gen_ = 0;
    std::optional<Vec3> haze_light_;
    bool drag_lite_ = false;    // set_drag_lite (P18-R13)
    std::optional<Rect> drag_area_;   // set_drag_area
    bool area_used_ = false;
    bool drag_keep_ = false;    // end_drag_keep clears it; a render that fills K2 sets it
    bool lite_frame_ = false;   // record(): this render computes missed K0 / KT entries on the small grid and may use lite ones
    bool lean_ = false;         // record(): the card is short for this render's mists (card_short)
    uint64_t input_gen_ = 0;                // set_input count
    int width_ = 0, height_ = 0;
    std::optional<Vec2> as_shot_xy_;   // of the current input (set_input*)
    std::optional<Mat3> toned_;        // of the current input (set_input*)
    double k_ = 1;   // downscale factor of the current input (P5-R6)
    Mat3 defringe_lms_;   // plan 20b: defringe_to_lms(baked), made once (the constructor)
    bool rendered_ = false;   // work_b_ holds rgb_out of the current input
    bool configured_ = false;
    OutputGamut gamut_ = OutputGamut::Oklch;   // set_output_gamut
    std::string stamp_text_;                   // set_stamp_text
    int stamp_photo_turn_ = 0;
    MaskPlanes* mask_planes_ = nullptr;        // set_masks (plan 24)
    Mat3 mask_frame_{};
    int mask_uw_ = 0, mask_uh_ = 0;
    int mask_view_id_ = -1;                    // set_mask_view
    bool mask_view_ready_ = false;             // mask_view_ holds the last render's m of mask_view_id_
    std::unique_ptr<gpu::Buffer> mask_m_;      // a blended mask's m (W x H float; also the moire pass's, plan 25b), only while the settings have masks
    std::unique_ptr<gpu::Buffer> mask_view_;   // the viewed mask's m, only while one is asked and the settings have masks
    std::unique_ptr<gpu::Kernel> mask_part_kernel_, mask_blend_kernel_;   // made at the first mask pass
    struct MaskTables {
        Table edit;    // float32 EditUniforms of the mask's edit layer; when its pointwise part is not identity
        Table curve;   // float32 curve_tables {5, kToneTableSize}; when its Tone Curve is not identity
    };
    std::vector<MaskTables> mask_tabs_;   // one per settings.masks entry (at most kMaxMasks), fewer masks free theirs
    Vec3 leak_rgb_{};       // configure() of a film: film_light_rgb of daylight * film_grey_raw
    Vec3 leak_through_{};   // the same: leak_back_rgb
    struct {                // the last leak_field, made again only when one of these changes
        LeakSettings leak;   // at amount 1
        std::array<double, 2> size{};
        int turn = 0;
        LeakField field;
    } leak_cache_;
    Vec3 stamp_rgb_{};   // the same of the stamp camera's light
    struct {             // the last stamp_mask as drawn, made again only when one of these changes
        std::string text, camera;
        int height = 0, turn = 0;
        StampMask mask;
    } stamp_cache_;
    Digested digested_;
    FilmingConstants filming_;
    DevelopConstants develop_;
    PrintConstants print_;
    ScanConstants scan_;
    GrainLayers grain_layers_{};   // when stochastic.grain_active
    Table tc_lut_;   // float32 {n,n,3}
    Table develop_tab_;   // float32: axis log_exposure/gamma {256}, dcn {256,3}, dc0 {256,3}
    Table print_expose_tab_;    // float32: film channel_density {81,3}, base_density {81}, print_weights {81,3}; not for scan_film
    Table print_develop_tab_;   // float32: print_log_exposure {256}, print_curves {256,3}; not for scan_film
    Table scan_tab_;       // float32: channel_density {81,3}, base_density {81}, weights {81,3}
    Table compress_oklch_tab_;   // OklabConsts (pipeline.cpp), then C_max {64,720} float32 of oklch
    Table compress_cam16_tab_;   // CompressConsts (pipeline.cpp), then C_max {64,720} float32 of CAM16-UCS
    Table grain_tab_;      // float32 layer_interp_table, u {3}, dmin_l {9}, dmax_l {9}; when grain_active
    Table scene_curve_tab_;   // float32 curve_tables {5, kSceneTableSize}; when the Scene Curve is not identity
    Table tone_curve_tab_;    // float32 curve_tables {5, kToneTableSize}; when the Tone Curve is not identity
    Table edit_tab_;          // float32 EditUniforms; when the edit layer's pointwise part is not identity
    Table neutral_tab_;       // float32 neutral::tone over [0, w], kNeutralTableSize entries; at the first film None
    Table light_tone_tab_;    // the same of neutral::tone_of_light over [0, 1]: a toned input's
    Table light_tab_;         // float32 the leak field (leak_field), then the stamp mask (0..1); uploaded by expose() when light_on()
    Table widen_lut_;         // float32 code_value(c) for c = 0..65535; at the first set_input_codes (P17c-R4)
};

// Plan 24 task 6: s's masks on p from its next render, as the render thread sets them before every render. No masks: set_masks(nullptr)
// (no pass, today's bits). Else planes, mask_frame(s, upright_w, upright_h, uncropped_view) and the photo's FULL upright size (P24-R3);
// uncropped_view: p's input is crop mode's (view_geometry of s.geometry).
inline void set_masks_of(Pipeline& p, MaskPlanes* planes, const RenderSettings& s, int upright_w, int upright_h, bool uncropped_view) {
    if (s.masks.empty()) p.set_masks(nullptr, Mat3{}, 0, 0);
    else p.set_masks(planes, mask_frame(s, upright_w, upright_h, uncropped_view), upright_w, upright_h);
}

}  // namespace otaru
