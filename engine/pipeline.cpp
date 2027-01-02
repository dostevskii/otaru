#include "engine/pipeline.hpp"

#include "engine/autoexposure.hpp"
#include "engine/code_value.hpp"
#include "engine/edit_layer.hpp"
#include "engine/mask_planes.hpp"
#include "engine/neutral_curve.hpp"
#include "engine/paths.hpp"
#include "engine/white_balance.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

namespace otaru {

namespace {

constexpr std::array<std::string_view, 7> kStageNames = {"expose", "develop", "print_expose", "print_develop",
                                                         "scan", "compress", "encode"};
static_assert(kStageNames.size() == size_t(Stage::Encode) + 1, "kStageNames must match enum Stage");

// expose.comp push constants (std430).
struct ExposePush {
    float m[3][4];   // rows of M, w unused
    float gain;      // film_gain
    uint32_t width, height, lut_n;
};
static_assert(sizeof(ExposePush) == 64);

// widen.comp push constants (std430).
struct WidenPush {
    uint32_t width, height;
};
static_assert(sizeof(WidenPush) == 8);

// to_log.comp push constants (std430).
struct ToLogPush {
    uint32_t width, height;
    float scale;
};
static_assert(sizeof(ToLogPush) == 12);

// max_reduce.comp push constants (std430); kMaxGroups = workgroups of the first pass (local size 256).
struct MaxPush {
    uint32_t n;
};
static_assert(sizeof(MaxPush) == 4);
constexpr uint32_t kMaxGroups = 256;

// boost.comp push constants (std430).
struct BoostPush {
    float x0r_hi, x0r_lo, inv_m, a, scale;
    uint32_t width, height, zero;
};
static_assert(sizeof(BoostPush) == 32);

// develop_a.comp push constants (std430).
struct DevelopPush {
    float m_dir[3][4];   // rows of M_dir, w unused
    float dmax[4];
    float k[4], dref[4];   // donor Langmuir, w unused
    uint32_t width, height, positive, donor;
};
static_assert(sizeof(DevelopPush) == 112);

// develop_b.comp push constants (std430).
struct DevelopBPush {
    float kr[4], cref[4];   // receiver Langmuir, w unused
    uint32_t width, height, receiver;
};
static_assert(sizeof(DevelopBPush) == 44);

// print_expose.comp push constants (std430).
struct PrintExposePush {
    float preflash[4];   // xyz, w unused
    float f_mid, print_exposure;
    uint32_t width, height, film_lo, film_hi;
};
static_assert(sizeof(PrintExposePush) == 40);

// print_develop.comp push constants (std430).
struct PrintDevelopPush {
    uint32_t width, height;
};
static_assert(sizeof(PrintDevelopPush) == 8);

// scan_a.comp push constants (std430).
struct ScanAPush {
    uint32_t width, height, lo, hi;
};
static_assert(sizeof(ScanAPush) == 16);

// scan_b.comp push constants (std430).
struct ScanBPush {
    float m[3][4];   // rows of m_scan, w unused
    float base[4], k[4], g[4], tmin[4];   // InvertConstants (plan 29 task 4), w unused
    uint32_t width, height, invert, pad;
};
static_assert(sizeof(ScanBPush) == 128);   // the least push-constant size Vulkan guarantees

// glare.comp push constants (std430): mode 0 draws the field, mode 1 adds the blurred field.
struct GlarePush {
    float illum[3];
    float mu, sigma;
    uint32_t width, height, seed, mode, inject;
};
static_assert(sizeof(GlarePush) == 40);

// compress_oklch.comp and compress_cam16.comp: push constants, and the constant block at the start of the storage
// buffer (std430), which the C_max table {64,720} follows.
struct CompressPush {
    uint32_t width, height;
};
static_assert(sizeof(CompressPush) == 8);
struct OklabConsts {   // compress_oklch.comp
    float m_fwd[3][4];    // rows of ScanConstants::m_rgb_to_lms
    float m_inv[3][4];    // rows of ScanConstants::m_lms_to_rgb
    float m2[3][4];       // rows of kOklabM2
    float m2_inv[3][4];   // rows of inv(kOklabM2)
    float L0, L1, h0, h_step;
};
static_assert(sizeof(OklabConsts) == 208);   // kOklabM2: engine/colormath.hpp
struct CompressConsts {   // compress_cam16.comp
    float m_fwd[3][4];   // rows of diag(F_L D_RGB) . CAT16 . m_rgb_to_xyz_w (output RGB -> q of cam16.glsl)
    float m_inv[3][4];   // rows of m_xyz_w_to_rgb . inv(CAT16) . diag(1 / (F_L D_RGB))
    float N_bb, A_w, cz, t_k, c_k, F_L4;   // struct Cam16 of cam16.glsl
    float Jp_w, L0, L1, h0, h_step;
};
static_assert(sizeof(CompressConsts) == 140 && sizeof(CompressConsts) % sizeof(float) == 0);
constexpr size_t kCmaxNl = 64, kCmaxNh = 720;   // CMAX_NL, CMAX_NH of both compress shaders
constexpr double kSurroundC = 0.69, kSurroundNc = 1.0;   // CIECAM02 "Average" surround (research A.5)

// encode.comp push constants (std430).
struct EncodePush {
    float m[3][4];   // rows of m_out_to_out, w unused
    uint32_t width, height, tf;   // tf: 0 = sRGB
};
static_assert(sizeof(EncodePush) == 60);

// scene_curve.comp push constants (std430).
struct SceneCurvePush {
    float m[3][4];      // rows of 2^(ae + exposure_ev) . aces_to_prophoto . W, w unused
    float y_row[4];     // ProPhoto's RGB -> Y row, w unused
    uint32_t width, height, n;
};
static_assert(sizeof(SceneCurvePush) == 76);

// tone_curve.comp push constants (std430).
struct ToneCurvePush {
    uint32_t width, height;
};
static_assert(sizeof(ToneCurvePush) == 8);

// edit_layer.comp push constants (std430); its uniform block is EditUniforms (edit_layer.hpp).
struct EditLayerPush {
    uint32_t width, height;
};
static_assert(sizeof(EditLayerPush) == 8);

// edit_detail.comp push constants (std430).
struct EditDetailPush {
    uint32_t width, height, mode;   // mode: 0 NaN -> 0 and clamp, 1 Texture, 2 Clarity
    float amount;
};
static_assert(sizeof(EditDetailPush) == 16);

// mask_part.comp push constants (std430, plan 24 task 5).
struct MaskPartPush {
    float f[3][4];   // rows of the frame, w unused
    uint32_t width, height, kind, join;   // kind: PartKind (0 brush, 1 linear, 2 radial), 3 none (c = 0); join: Join
    uint32_t invert, first, pw, ph;       // first: from m = 0; pw x ph: the brush's plane
    float k[2];                           // metric axes
    float q[8];   // linear: a, d = b - a (metric), |d|^2; radial: centre (metric), cos, sin, 1 / rx, 1 / ry, feather
};
static_assert(sizeof(MaskPartPush) == 120);
constexpr uint32_t kMaskPartNone = 3;

// mask_blend.comp push constants (std430).
struct MaskBlendPush {
    uint32_t width, height;
    float amount;   // the mask's amount / 100
};
static_assert(sizeof(MaskBlendPush) == 12);

// P24-R5: a mask that is hidden, at amount 0, without parts or with identity adjustments changes nothing: no blend
bool mask_blends(const Mask& m) {
    return m.show && m.amount > 0 && !m.parts.empty() && !(m.edit.identity() && m.tone_curve.identity());
}
// a mask's passes (and its brush planes) run only when it blends or its m is viewed (record and apply_masks)
bool mask_runs(const Mask& m, int view_id) { return m.id == view_id || mask_blends(m); }
// P25b-R5, R6: a mask's moire pass runs when it is shown, has amount and parts, and its sigma on this input (k) is not below kMoireSigmaMin
bool moire_runs(const Mask& m, double k) {
    return m.show && m.amount > 0 && !m.parts.empty() && moire_sigma(m.moire, k) >= kMoireSigmaMin;
}
// plan 29 task 5b: a mask's Exposure pass runs when it is shown, has amount and parts, and its exposure is not 0
bool mask_ev_runs(const Mask& m) { return m.show && m.amount > 0 && !m.parts.empty() && m.exposure_ev != 0; }

// neutral.comp push constants (std430).
struct NeutralPush {
    float m[3][4];   // rows of ACES2065-1 -> the RGB the curve is in (W and the gain in it), w unused
    float out[3][4]; // rows of that RGB -> linear output RGB: the identity but for a toned input
    uint32_t width, height, n;
    float scale;     // (n - 1) / the table's top: neutral::w, or 1 for a toned input
};
static_assert(sizeof(NeutralPush) == 112);
constexpr uint32_t kNeutralTableSize = 4096;

// scene_adjust.comp push constants (std430, plan 18).
struct ScenePush {
    float m[3][4];    // CALIBRATE: rows of C . W, w unused
    float y_row[4];   // ACES2065-1's RGB -> Y row, w unused
    float haze[4];    // HAZE_*: A, w = -dehaze / 100; CALIBRATE: the sharpening's (amount / 100, tau, theta, 1 / k), 0: off (plan 19)
    float tint;       // shadows_tint / 100
    uint32_t width, height, mode;
    float eps;        // NR_*_COEF, HAZE_COEF: the guided filter's eps; MOIRE_BLEND: the mask's amount / 100; MASK_EV: exposure_ev amount / 100
    float ct;         // NR_LUMA_CONTRAST: luma_contrast
    float omega, t0;  // HAZE_STATS, HAZE_T: kHazeOmega, kHazeT0
    float ya;         // HAZE_STATS, HAZE_T: max(y_row . A, kHazeLightMin)
    uint32_t lite;    // task 5b: the APPLY passes and HAZE_T read a, b bilinearly from a grid this many times smaller; 0: per pixel
    uint32_t packed;  // HAZE_*: g^2 as 1 and (a, b) as 2 floats a pixel
};
static_assert(sizeof(ScenePush) == 124);
constexpr uint32_t kSceneCalibrate = 0;
// the noise reduction's pointwise passes (P18-R5), the shader's NR_* modes
constexpr uint32_t kNrColorStats = 1, kNrColorCoef = 2, kNrColorApply = 3, kNrLumaStats = 4, kNrLumaCoef = 5, kNrLumaApply = 6,
                   kNrLumaSplit = 7, kNrLumaContrast = 8;
// Dehaze's pointwise passes (P18-R6), the shader's HAZE_* modes
constexpr uint32_t kHazeDark = 9, kHazeStats = 10, kHazeCoef = 11, kHazeT = 12, kHazeApply = 13;
constexpr uint32_t kSharpLuma = 14;   // src -> s1 channel 0 = the square-root luma; CALIBRATE sharpens when push.haze.x > 0 (plan 19)
// plan 20b (P20b-R11): src -> s1 defringed; m = to_lms, y_row, haze = the bands, eps / ct = the amounts / 20, lite = R
constexpr uint32_t kDefringe = 15;
// plan 25b (P25b-R4): x -> c = x - (y_row . x)(1, 1, 1); x, g = G(c), m -> x + w (g - c), w = eps m (w == 0: x's bits)
constexpr uint32_t kMoireSplit = 16, kMoireBlend = 17;
// plan 29 task 5b: x, m -> x 2^(eps m), eps = exposure_ev amount / 100 (eps m == 0: x's bits)
constexpr uint32_t kMaskEv = 18;

// min_filter.comp push constants (std430).
struct MinFilterPush {
    uint32_t width, height, vertical;
    int32_t radius;
};
static_assert(sizeof(MinFilterPush) == 16);

// P18-R13: a cache entry serves the key; a lite frame takes an entry of either kind (its own lite mark copied), any other render
// only an exact one (want.lite is false).
template <class Key>
bool cache_hit(const std::optional<Key>& held, Key want, bool lite_frame) {
    if (!held) return false;
    if (lite_frame) want.lite = held->lite;
    return *held == want;
}

// grain_sample.comp push constants (std430); arrays in slot order 3 * c + l.
struct GrainPush {
    float n[9], od[9];
    uint32_t width, height, seed, layer, direct, inject;
};
static_assert(sizeof(GrainPush) == 96);
constexpr uint32_t kGrainDirect = 3;   // GrainPush::layer: accumulate the direct layers
constexpr uint32_t kGrainSharedDraw = 1u << 9;   // GrainPush::direct bit 9: every lane draws with slot l (BW, P13-R2)

// grain_usm.comp push constants (std430).
struct GrainUsmPush {
    uint32_t mode, width, height;   // mode: kUsmClamp, kUsmPower, kUsmFinish
    float amount, eps;
    float dmin[3];
};
static_assert(sizeof(GrainUsmPush) == 32);
constexpr uint32_t kUsmClamp = 0, kUsmPower = 1, kUsmFinish = 2;

// sum_reduce.comp push constants (std430); its first pass runs kMaxGroups workgroups, like max_reduce.comp.
struct SumPush {
    uint32_t n, stride, b_off;
};
static_assert(sizeof(SumPush) == 12);

// film_light.comp push constants (std430).
struct FilmLightPush {
    float front[4], back[4], led[4];   // rgb, w unused
    uint32_t width, height, field_w, field_h, mask_w, mask_h;
    int32_t ox, oy;
};
static_assert(sizeof(FilmLightPush) == 80);

uint32_t groups(int n) { return uint32_t((n + 15) / 16); }   // 16x16 workgroups

Mat3 mat3_of(const std::array<double, 9>& a) {
    return {{{{a[0], a[1], a[2]}, {a[3], a[4], a[5]}, {a[6], a[7], a[8]}}}};
}

void put_rows(float (&dst)[3][4], const Mat3& m) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) dst[r][c] = float(m.m[r][c]);
}

// Device-local copy of a filled host staging buffer.
std::unique_ptr<gpu::Buffer> to_device(gpu::Context& ctx, gpu::Buffer& staging) {
    auto dev = std::make_unique<gpu::Buffer>(ctx, staging.size(), gpu::Memory::Device);
    gpu::copy_buffer(ctx, staging, *dev, staging.size());
    return dev;
}

// Grows b to at least `bytes`, freeing the smaller one before allocating.
void grow(gpu::Context& ctx, std::unique_ptr<gpu::Buffer>& b, VkDeviceSize bytes, gpu::Memory memory = gpu::Memory::Device) {
    if (!b || b->size() < bytes) {
        b.reset();
        b = std::make_unique<gpu::Buffer>(ctx, bytes, memory);
    }
}

Mat3 diag(Vec3 v) {
    Mat3 d;
    for (int i = 0; i < 3; ++i) d.m[i][i] = v[i];
    return d;
}

}  // namespace

double pixel_size_um(double film_format_mm, int width, int height) {
    return film_format_mm * 1000 / std::max(width, height);   // runtime/services/resize.py:18
}

Boost::Boost(gpu::Context& ctx)
    : ctx_(ctx), max_(ctx, gpu::shader_path("max_reduce"), 2, sizeof(MaxPush)),
      boost_(ctx, gpu::shader_path("boost"), 1, sizeof(BoostPush)),
      partial_(ctx, kMaxGroups * sizeof(float), gpu::Memory::Device), result_(ctx, sizeof(float), gpu::Memory::Device),
      readback_(ctx, sizeof(float)) {}

void Boost::apply(gpu::Buffer& buf, int width, int height, double boost_ev, double boost_range, double protect_ev) {
    if (boost_ev == 0) return;   // copy, before the maximum (numba_boost_hightlights.py:94-96)
    const MaxPush all{uint32_t(width) * uint32_t(height) * 3};
    gpu::Buffer* pass1[] = {&buf, &partial_};
    max_.dispatch(pass1, &all, kMaxGroups);
    const MaxPush group_maxima{kMaxGroups};
    gpu::Buffer* pass2[] = {&partial_, &result_};
    max_.dispatch(pass2, &group_maxima, 1);
    gpu::copy_buffer(ctx_, result_, readback_, sizeof(float));
    const BoostCurve b = boost_curve(boost_ev, boost_range, protect_ev, *static_cast<const float*>(readback_.data()));
    if (b.kind == BoostCurve::Kind::Copy) return;
    // x0r = hi + lo with hi rounded down to a float: x <= x0r then holds for a float x exactly when x <= hi, and
    // (x - hi) - lo keeps x - x0r accurate next to the onset (boost.comp)
    float hi = float(b.x0r);
    if (double(hi) > b.x0r) hi = std::nextafter(hi, -INFINITY);
    BoostPush push{hi, float(b.x0r - double(hi)), float(b.inv_m), float(b.a), float(b.scale), uint32_t(width),
                   uint32_t(height), b.kind == BoostCurve::Kind::Zero ? 1u : 0u};
    gpu::Buffer* bufs[] = {&buf};
    boost_.dispatch(bufs, &push, groups(width), groups(height));
}

Stage stage_from_name(std::string_view name) {
    for (size_t i = 0; i < kStageNames.size(); ++i)
        if (kStageNames[i] == name) return Stage(i);
    throw std::invalid_argument("unknown stage: " + std::string(name));
}

Pipeline::Pipeline(gpu::Context& ctx, const Baked& baked)
    : ctx_(ctx), baked_(baked), expose_kernel_(ctx, gpu::shader_path("expose"), 3, sizeof(ExposePush)),
      develop_kernel_(ctx, gpu::shader_path("develop_a"), 3, sizeof(DevelopPush)),
      develop_b_kernel_(ctx, gpu::shader_path("develop_b"), 4, sizeof(DevelopBPush)),
      print_expose_kernel_(ctx, gpu::shader_path("print_expose"), 3, sizeof(PrintExposePush)),
      print_develop_kernel_(ctx, gpu::shader_path("print_develop"), 3, sizeof(PrintDevelopPush)),
      scan_a_kernel_(ctx, gpu::shader_path("scan_a"), 3, sizeof(ScanAPush)),
      scan_b_kernel_(ctx, gpu::shader_path("scan_b"), 2, sizeof(ScanBPush)),
      glare_kernel_(ctx, gpu::shader_path("glare"), 3, sizeof(GlarePush)),
      compress_oklch_kernel_(ctx, gpu::shader_path("compress_oklch"), 3, sizeof(CompressPush)),
      compress_cam16_kernel_(ctx, gpu::shader_path("compress_cam16"), 3, sizeof(CompressPush)),
      encode_kernel_(ctx, gpu::shader_path("encode"), 2, sizeof(EncodePush)),
      scene_curve_kernel_(ctx, gpu::shader_path("scene_curve"), 3, sizeof(SceneCurvePush)),
      tone_curve_kernel_(ctx, gpu::shader_path("tone_curve"), 2, sizeof(ToneCurvePush)),
      edit_layer_kernel_(ctx, gpu::shader_path("edit_layer"), 2, sizeof(EditLayerPush)),
      edit_detail_kernel_(ctx, gpu::shader_path("edit_detail"), 2, sizeof(EditDetailPush)),
      neutral_kernel_(ctx, gpu::shader_path("neutral"), 3, sizeof(NeutralPush)),
      to_log_kernel_(ctx, gpu::shader_path("to_log"), 2, sizeof(ToLogPush)),
      grain_sample_kernel_(ctx, gpu::shader_path("grain_sample"), 4, sizeof(GrainPush)),
      grain_usm_kernel_(ctx, gpu::shader_path("grain_usm"), 4, sizeof(GrainUsmPush)),
      sum_reduce_kernel_(ctx, gpu::shader_path("sum_reduce"), 3, sizeof(SumPush)),
      film_light_kernel_(ctx, gpu::shader_path("film_light"), 2, sizeof(FilmLightPush)),
      widen_kernel_(ctx, gpu::shader_path("widen"), 3, sizeof(WidenPush)),
      scene_kernel_(ctx, gpu::shader_path("scene_adjust"), 4, sizeof(ScenePush)),
      min_kernel_(ctx, gpu::shader_path("min_filter"), 2, sizeof(MinFilterPush)),
      usm_partial_(ctx, kMaxGroups * 6 * sizeof(float), gpu::Memory::Device),
      usm_sums_(ctx, 6 * sizeof(float), gpu::Memory::Device), boost_(ctx), blur_(ctx), mist_(ctx), downscale_(ctx) {
    defringe_lms_ = defringe_to_lms(baked);
}

void Pipeline::upload(Table& t, std::vector<float>&& values) {
    const VkDeviceSize bytes = values.size() * sizeof(float);
    if (t.buf && t.values.size() == values.size() && std::memcmp(t.values.data(), values.data(), bytes) == 0) return;
    t.values.clear();   // until the copy is recorded: a throw below must not leave a stale match
    gpu::Buffer stage(ctx_, bytes);
    std::memcpy(stage.data(), values.data(), bytes);
    if (!t.buf || t.buf->size() != bytes) {
        t.buf.reset();
        t.buf = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    }
    gpu::copy_buffer(ctx_, stage, *t.buf, bytes);
    ctx_.flush();   // ~Buffer would only defer a failed submit; the values count once the copy has run
    t.values = std::move(values);
}

void Pipeline::upload_curves(const Digested& d, TransferFunction oetf) {
    // The curve tables only for a curve that is on (P11-R3, P11-R4); an identity curve's pass is not recorded.
    if (!d.s.scene_curve.identity()) upload(scene_curve_tab_, curve_tables(d.s.scene_curve, kSceneTableSize));
    if (!d.s.tone_curve.identity()) upload(tone_curve_tab_, curve_tables(d.s.tone_curve, kToneTableSize));
    if (!d.s.edit.pointwise_identity()) {   // the edit layer's uniforms (P12-R3), like a curve table: only when it changed
        const EditUniforms eu = make_edit_uniforms(d.s.edit, edit_mid_grey(oetf));
        std::vector<float> ev(sizeof(eu) / sizeof(float));
        std::memcpy(ev.data(), &eu, sizeof(eu));
        upload(edit_tab_, std::move(ev));
    }
}

void Pipeline::set_masks(MaskPlanes* planes, Mat3 frame, int upright_w, int upright_h) {
    if (planes && (upright_w <= 0 || upright_h <= 0))
        throw std::invalid_argument("set_masks: upright size " + std::to_string(upright_w) + " x " + std::to_string(upright_h));
    mask_planes_ = planes;
    mask_frame_ = frame;
    mask_uw_ = upright_w;
    mask_uh_ = upright_h;
}

void Pipeline::upload_light(int width, int height) {
    const FilmMarks& mk = digested_.s.marks;
    std::vector<float> tab;
    if (leak_on()) {
        LeakSettings leak = mk.leak;
        leak.amount = 1;   // not in the field: the push constants hold it
        const std::array<double, 2> size{double(width) / height, digested_.s.film_format_mm};
        if (leak_cache_.leak != leak || leak_cache_.size != size || leak_cache_.turn != stamp_photo_turn_)
            leak_cache_ = {leak, size, stamp_photo_turn_, leak_field(leak, size[0], size[1], stamp_photo_turn_)};
        tab = leak_cache_.field.ev;
    }
    if (stamp_on()) {
        const StampCamera& cam = stamp_camera(mk.stamp.camera);
        const int hd = stamp_digit_height(cam, width, height, mk.stamp.size), turn = stamp_turn(mk.stamp, stamp_photo_turn_);
        if (stamp_cache_.text != stamp_text_ || stamp_cache_.camera != mk.stamp.camera || stamp_cache_.height != hd || stamp_cache_.turn != turn) {
            stamp_cache_.mask = turned(stamp_mask(cam, stamp_text_, hd), turn);
            stamp_cache_.text = stamp_text_;
            stamp_cache_.camera = mk.stamp.camera;
            stamp_cache_.height = hd;
            stamp_cache_.turn = turn;
        }
        tab.insert(tab.end(), stamp_cache_.mask.a.begin(), stamp_cache_.mask.a.end());
    }
    upload(light_tab_, std::move(tab));   // only when it changed (one submit then)
}

void Pipeline::configure(const RenderSettings& s) { configure_digest(digest(s, data_dir())); }

void Pipeline::configure(Digested d) {
    kx_key_.reset();   // plan 24 task 14 (review M3): KX's key holds the settings, not a digest they do not give
    kp_key_.reset();
    configure_digest(std::move(d));
}

void Pipeline::configure_digest(Digested d) {
    if (!d.s.has_film()) {   // film None (P-N1, P-N6): no film precompute
        if (!baked_.outputs.contains(d.s.output_space))
            throw std::invalid_argument("output space not supported yet: " + d.s.output_space);
        ScanConstants sc{};   // encode reads the OETF and m_out_to_out (identity: neutral.comp is already in the space)
        sc.output_space = d.s.output_space;
        sc.oetf = output_oetf(d.s.output_space);
        sc.m_out_to_out = diag({1, 1, 1});
        configured_ = false;
        if (!neutral_tab_.buf) {
            std::vector<float> tab(kNeutralTableSize);
            for (uint32_t i = 0; i < kNeutralTableSize; ++i)
                tab[i] = float(neutral::tone(neutral::w * i / (kNeutralTableSize - 1)));
            upload(neutral_tab_, std::move(tab));
        }
        if (!light_tone_tab_.buf) {
            std::vector<float> tab(kNeutralTableSize);
            for (uint32_t i = 0; i < kNeutralTableSize; ++i) tab[i] = float(neutral::tone_of_light(double(i) / (kNeutralTableSize - 1)));
            upload(light_tone_tab_, std::move(tab));
        }
        upload_curves(d, sc.oetf);   // the Scene Curve's table too, unused without a film (the app disables it)
        digested_ = std::move(d);
        scan_ = std::move(sc);
        configured_ = true;
        return;
    }
    FilmingConstants f = shared_filming(d, baked_);   // the tc_lut depends on the film and the camera filter only (P11-R8, P13-R4)
    f.film_gain = std::pow(2.0, d.s.film_exposure_ev);   // as precompute_filming
    Vec3 leak_light = film_light_rgb(f, cct_duv_to_xy(5500, 0));   // P15-R7, two lookups; a leak is daylight
    const double grey = film_grey_raw(f);
    for (double& v : leak_light) v *= grey;
    const StampCamera& stamp_cam = stamp_camera(d.s.marks.stamp.camera);
    Vec3 stamp_light = film_light_rgb(f, stamp_cam.xy);
    for (double& v : stamp_light) v *= grey * std::exp2(stamp_cam.ev);
    DevelopConstants dev = precompute_develop(d);
    PrintConstants pr = precompute_printing(d, baked_, f);
    ScanConstants sc = precompute_scanning(d, baked_);   // rejects an output space that is not baked
    sc.invert = precompute_invert(d, sc, dev, midgrey_raw(baked_, f, 0.184));   // the Paper Invert (plan 29 task 4); off unless asked
    std::vector<float> lut(f.tc_lut.data.size());
    for (size_t i = 0; i < lut.size(); ++i) lut[i] = float(f.tc_lut.data[i]);

    if (dev.log_exposure.size() != 256) throw std::runtime_error("Pipeline: develop shader needs 256 curve nodes");
    std::vector<float> tab(256 + 2 * 768);
    for (size_t i = 0; i < 256; ++i) tab[i] = float(dev.log_exposure.at(i));
    for (size_t i = 0; i < 768; ++i) {
        tab[256 + i] = float(dev.dcn.data[i]);
        tab[256 + 768 + i] = float(dev.dc0.data[i]);
    }

    std::vector<float> pe_tab, pd_tab;
    if (!d.s.scan_film) {   // the slide route skips printing; its taps have no print stages
        const NdArray& cd = d.film.data.channel_density;
        const NdArray& base = d.film.data.base_density;
        if (cd.data.size() != 243 || base.data.size() != 81 || pr.print_weights.data.size() != 243)
            throw std::runtime_error("Pipeline: print_expose shader needs 81 wavelengths");
        if (pr.print_log_exposure.size() != 256) throw std::runtime_error("Pipeline: print_develop shader needs 256 curve nodes");
        pe_tab.resize(243 + 81 + 243);
        for (size_t i = 0; i < 243; ++i) {
            pe_tab[i] = float(cd.data[i]);
            pe_tab[243 + 81 + i] = float(pr.print_weights.data[i]);
        }
        for (size_t i = 0; i < 81; ++i) pe_tab[243 + i] = float(base.data[i]);
        pd_tab.resize(256 + 768);
        for (size_t i = 0; i < 256; ++i) pd_tab[i] = float(pr.print_log_exposure.at(i));
        for (size_t i = 0; i < 768; ++i) pd_tab[256 + i] = float(pr.print_curves.data[i]);
    }

    if (sc.channel_density.data.size() != 243 || sc.base_density.data.size() != 81 || sc.weights.data.size() != 243)
        throw std::runtime_error("Pipeline: scan shader needs 81 wavelengths");
    std::vector<float> sc_tab(243 + 81 + 243);
    for (size_t i = 0; i < 243; ++i) {
        sc_tab[i] = float(sc.channel_density.data[i]);
        sc_tab[243 + 81 + i] = float(sc.weights.data[i]);
    }
    for (size_t i = 0; i < 81; ++i) sc_tab[243 + i] = float(sc.base_density.data[i]);

    for (const CmaxTable* t : {&sc.cmax_oklch, &sc.cmax_cam16})
        if (t->l_grid.size() != kCmaxNl || t->h_grid.size() != kCmaxNh || t->table.size() != kCmaxNl * kCmaxNh)
            throw std::runtime_error("Pipeline: compress shaders need 64x720 C_max tables");
    // Both output gamuts' tables are kept on the GPU, so set_output_gamut needs no configure().
    OklabConsts ok{};
    put_rows(ok.m_fwd, sc.m_rgb_to_lms);
    put_rows(ok.m_inv, sc.m_lms_to_rgb);
    put_rows(ok.m2, kOklabM2);
    put_rows(ok.m2_inv, inverse(kOklabM2));
    ok.L0 = float(sc.cmax_oklch.l_grid.at(0));
    ok.L1 = float(sc.cmax_oklch.l_grid.at(kCmaxNl - 1));
    ok.h0 = float(sc.cmax_oklch.h_grid.at(0));
    ok.h_step = float(sc.cmax_oklch.h_grid.at(1) - sc.cmax_oklch.h_grid.at(0));
    constexpr size_t ok_floats = sizeof(ok) / sizeof(float);
    std::vector<float> ok_tab(ok_floats + sc.cmax_oklch.table.size());
    std::memcpy(ok_tab.data(), &ok, sizeof(ok));
    for (size_t i = 0; i < sc.cmax_oklch.table.size(); ++i) ok_tab[ok_floats + i] = float(sc.cmax_oklch.table.data[i]);

    const CmaxTable& cmax = sc.cmax_cam16;
    const Cam16& cam = sc.cam16;
    const Vec3 fl_d{cam.F_L * cam.D_RGB[0], cam.F_L * cam.D_RGB[1], cam.F_L * cam.D_RGB[2]};
    CompressConsts cc{};
    put_rows(cc.m_fwd, diag(fl_d) * baked_.cat16 * sc.m_rgb_to_xyz_w);
    put_rows(cc.m_inv, sc.m_xyz_w_to_rgb * inverse(baked_.cat16) * diag({1 / fl_d[0], 1 / fl_d[1], 1 / fl_d[2]}));
    cc.N_bb = float(cam.N_bb);
    cc.A_w = float(cam.A_w);
    cc.cz = float(kSurroundC * cam.z);
    cc.t_k = float(50000.0 / 13.0 * kSurroundNc * cam.N_cb);
    cc.c_k = float(std::pow(1.64 - std::pow(0.29, cam.n), 0.73));
    cc.F_L4 = float(std::pow(cam.F_L, 0.25));
    cc.Jp_w = float(cam.Jp_w);
    cc.L0 = float(cmax.l_grid.at(0));
    cc.L1 = float(cmax.l_grid.at(kCmaxNl - 1));
    cc.h0 = float(cmax.h_grid.at(0));
    cc.h_step = float(cmax.h_grid.at(1) - cmax.h_grid.at(0));
    constexpr size_t cc_floats = sizeof(cc) / sizeof(float);
    std::vector<float> cp_tab(cc_floats + cmax.table.size());
    std::memcpy(cp_tab.data(), &cc, sizeof(cc));
    for (size_t i = 0; i < cmax.table.size(); ++i) cp_tab[cc_floats + i] = float(cmax.table.data[i]);

    GrainLayers gl{};
    std::vector<float> gr_tab;
    if (d.stochastic.grain_active) {
        const NdArray& dcl = d.film.data.density_curves_layers;
        gl = grain_layers(d.stochastic, dcl);
        gr_tab = layer_interp_table(dev.dcn, dcl, dev.positive);
        for (int c = 0; c < 3; ++c) gr_tab.push_back(float(d.stochastic.uniformity[c]));
        for (const auto* v : {&gl.dmin, &gl.dmax})
            for (int c = 0; c < 3; ++c)
                for (int l = 0; l < 3; ++l) gr_tab.push_back(float((*v)[l][c]));   // slot order 3 * c + l
    }

    // Uploads only of changed tables (P5-R5). An unused table (print for scan_film, grain when off) keeps its last
    // values. A throw here leaves the Pipeline unconfigured until the next configure().
    configured_ = false;
    upload(tc_lut_, std::move(lut));
    upload(develop_tab_, std::move(tab));
    if (!d.s.scan_film) {
        upload(print_expose_tab_, std::move(pe_tab));
        upload(print_develop_tab_, std::move(pd_tab));
    }
    upload(scan_tab_, std::move(sc_tab));
    upload(compress_oklch_tab_, std::move(ok_tab));
    upload(compress_cam16_tab_, std::move(cp_tab));
    if (d.stochastic.grain_active) upload(grain_tab_, std::move(gr_tab));
    upload_curves(d, sc.oetf);
    digested_ = std::move(d);
    filming_ = std::move(f);
    leak_rgb_ = leak_light;
    leak_through_ = leak_back_rgb(digested_.film, digested_.s.marks.leak);
    stamp_rgb_ = stamp_light;
    develop_ = std::move(dev);
    print_ = std::move(pr);
    scan_ = std::move(sc);
    grain_layers_ = gl;
    configured_ = true;
}

void Pipeline::require_configured() const {
    if (!configured_) throw std::logic_error("Pipeline: configure() has not been called");
}

const FilmingConstants& Pipeline::filming() const {
    require_configured();
    if (!digested_.s.has_film()) throw std::logic_error("Pipeline: no filming constants with film None");
    return filming_;
}

std::vector<float> Pipeline::run_stage(Stage st, std::span<const float> in, int width, int height, double px,
                                       std::map<std::string, std::vector<float>>* sub_taps,
                                       const StochasticInjection* inject) {
    require_configured();
    if (width <= 0 || height <= 0 || in.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("run_stage: need width, height > 0 and width*height*3 input values");
    if (!digested_.s.has_film()) throw std::logic_error("run_stage: no film stages with film None");
    if ((st == Stage::PrintExpose || st == Stage::PrintDevelop) && digested_.s.scan_film)
        throw std::logic_error("stage not available for scan_film: " + std::string(kStageNames[size_t(st)]));
    if (px <= 0) px = pixel_size_um(digested_.spatial.film_format_mm, width, height);
    lean_ = false;
    lite_frame_ = false;   // P23-R2: expose's and print_expose's mists are exact here (lite_frame_ is record()'s, maybe of an earlier drag)
    if (st == Stage::Expose && light_on()) upload_light(width, height);
    gpu::Buffer stage(ctx_, in.size_bytes());
    gpu::Buffer bin(ctx_, in.size_bytes(), gpu::Memory::Device), bout(ctx_, in.size_bytes(), gpu::Memory::Device);
    std::memcpy(stage.data(), in.data(), in.size_bytes());
    gpu::copy_buffer(ctx_, stage, bin, in.size_bytes());
    TapFn tap;
    if (sub_taps)
        tap = [&](const char* name, gpu::Buffer& buf) {
            gpu::copy_buffer(ctx_, buf, stage, in.size_bytes());
            const auto* p = static_cast<const float*>(stage.data());
            (*sub_taps)[name].assign(p, p + in.size());
        };
    switch (st) {
        case Stage::Expose: expose(bin, bout, width, height, filming_.m_first, px, tap, 1.0); break;
        case Stage::Develop: develop(bin, bout, width, height, px, tap, inject); break;
        case Stage::PrintExpose: print_expose(bin, bout, width, height, px, tap); break;
        case Stage::PrintDevelop: print_develop(bin, bout, width, height); break;
        case Stage::Scan: scan(bin, bout, width, height, tap, inject); break;
        case Stage::Compress: compress(bin, bout, width, height); break;
        case Stage::Encode: encode(bin, bout, width, height, 1.0, tap); break;
    }
    gpu::copy_buffer(ctx_, bout, stage, in.size_bytes());
    const auto* o = static_cast<const float*>(stage.data());
    return std::vector<float>(o, o + in.size());
}

Mat3 Pipeline::wb_shift(const std::optional<Vec2>& as_shot_xy) const {
    const RenderSettings& s = digested_.s;
    if (!s.wb_custom) return Mat3{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
    if (!as_shot_xy) throw std::logic_error("white balance: wb_custom needs the as-shot light (as_shot_xy)");
    return wb_matrix(baked_, *as_shot_xy, cct_duv_to_xy(s.wb_temperature_k, s.wb_tint / kTintScale));
}

double Pipeline::gain() const {
    return std::exp2((digested_.s.auto_exposure ? digested_.s.ae_ev : 0.0) + digested_.s.exposure_ev);
}

void Pipeline::new_input(int width, int height) {
    rendered_ = false;   // first: a throw below must leave output() throwing
    mask_view_ready_ = false;
    width_ = height_ = 0;   // no input until the caller has recorded it: a throw below leaves render_gpu refusing
    ++input_gen_;        // the stage caches belong to the previous input (and A's small picture: haze_gen_)
    k0_key_.reset();
    kt_key_.reset();
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    grow(ctx_, in_, bytes);
    grow(ctx_, work_a_, bytes);
    grow(ctx_, work_b_, bytes);
    grow(ctx_, k1_, bytes);
    grow(ctx_, k2_, bytes);
    grow(ctx_, stage_, std::min(bytes, kStageBytes), gpu::Memory::Host);
    k_ = 1;
}

void Pipeline::free_image() {
    rendered_ = mask_view_ready_ = false;
    width_ = height_ = 0;   // no render before the next input, and that one is no stage cache's (new_input)
    for (auto* b : {&dir_tmp_, &dir_tmp2_, &in_, &work_a_, &work_b_, &k1_, &k2_, &k0_, &kt_, &km_, &kx_, &kp_, &mask_m_, &mask_view_}) b->reset();
    kp_key_.reset();
    blur_.begin_frame(), blur_.end_frame();   // its scratch: a frame that used none
}

void Pipeline::upload_strips(const void* src, gpu::Buffer& dst, size_t bytes) {
    const auto* s = static_cast<const unsigned char*>(src);
    const size_t strip = size_t(stage_->size());
    for (size_t off = 0; off < bytes; off += strip) {
        const size_t n = std::min(strip, bytes - off);
        std::memcpy(stage_->data(), s + off, n);   // data() submits the previous strip's copy (and may rethrow a deferred error)
        gpu::copy_buffer(ctx_, *stage_, dst, n, 0, off);
    }
}

void Pipeline::download_strips(gpu::Buffer& src, void* dst, size_t bytes) {
    auto* d = static_cast<unsigned char*>(dst);
    const size_t strip = size_t(stage_->size());
    for (size_t off = 0; off < bytes; off += strip) {
        const size_t n = std::min(strip, bytes - off);
        gpu::copy_buffer(ctx_, src, *stage_, n, off, 0);
        std::memcpy(d + off, stage_->data(), n);   // data(): the submit
    }
}

void Pipeline::set_input(std::span<const float> aces, int width, int height, std::optional<Vec2> as_shot_xy, const std::optional<std::array<double, 9>>& toned) {
    if (width <= 0 || height <= 0 || aces.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("set_input: need width, height > 0 and width*height*3 input values");
    new_input(width, height);
    as_shot_xy_ = as_shot_xy;
    toned_ = toned ? std::optional(mat3_of(*toned)) : std::nullopt;
    gpu::ProfileScope sc_(ctx_, "upload");
    upload_strips(aces.data(), *in_, aces.size_bytes());
    width_ = width;   // last: the input is complete
    height_ = height;
}

void Pipeline::set_input_fill(int width, int height, std::optional<Vec2> as_shot_xy,
                              const std::function<void(size_t first, size_t count, float* out)>& fill, const std::optional<std::array<double, 9>>& toned) {
    if (width <= 0 || height <= 0) throw std::invalid_argument("set_input_fill: need width, height > 0");
    new_input(width, height);
    as_shot_xy_ = as_shot_xy;
    toned_ = toned ? std::optional(mat3_of(*toned)) : std::nullopt;
    gpu::ProfileScope sc_(ctx_, "upload");
    constexpr size_t kPx = 3 * sizeof(float);
    const size_t px = size_t(width) * size_t(height), strip = size_t(stage_->size()) / kPx;   // whole pixels: 64 MiB is not a multiple of 12
    for (size_t first = 0; first < px; first += strip) {
        const size_t count = std::min(strip, px - first);
        fill(first, count, static_cast<float*>(stage_->data()));   // data() submits the previous strip's copy first
        gpu::copy_buffer(ctx_, *stage_, *in_, count * kPx, 0, first * kPx);
    }
    width_ = width;   // last, as set_input
    height_ = height;
}

void Pipeline::set_input_codes(std::span<const uint16_t> codes, int width, int height, std::optional<Vec2> as_shot_xy) {
    if (width <= 0 || height <= 0 || codes.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("set_input_codes: need width, height > 0 and width*height*3 codes");
    new_input(width, height);
    as_shot_xy_ = as_shot_xy;
    toned_.reset();   // a RAW
    gpu::ProfileScope sc_(ctx_, "upload");
    if (widen_lut_.values.empty()) {   // until a copy has run (upload() clears values until then: a failed first submit is retried), 256 KiB
        std::vector<float> lut(65536);
        for (size_t c = 0; c < lut.size(); ++c) lut[c] = code_value(uint16_t(c));
        upload(widen_lut_, std::move(lut));
    }
    // the codes into the front of work_a_ (12 bytes a pixel, unused until a render), then widened into in_ ("upload/widen")
    upload_strips(codes.data(), *work_a_, codes.size_bytes());
    const WidenPush push{uint32_t(width), uint32_t(height)};
    gpu::Buffer* bufs[] = {work_a_.get(), widen_lut_.buf.get(), in_.get()};
    widen_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    width_ = width;   // last, as set_input
    height_ = height;
}

void Pipeline::set_input_downscaled(const Pipeline& src, int long_side) {
    if (&src == this) throw std::invalid_argument("set_input_downscaled: src must be another Pipeline");
    if (&src.ctx_ != &ctx_) throw std::invalid_argument("set_input_downscaled: src must share the gpu::Context");
    if (src.width_ == 0) throw std::logic_error("set_input_downscaled: src has no input");
    const auto [w2, h2] = preview_size(src.width_, src.height_, long_side);
    downscale_.reserve(src.width_, src.height_, w2, h2);   // may throw: before anything of this pipeline changes
    new_input(w2, h2);
    k_ = src.k_ * double(std::max(src.width_, src.height_)) / std::max(w2, h2);
    as_shot_xy_ = src.as_shot_xy_;
    toned_ = src.toned_;
    gpu::ProfileScope sc_(ctx_, "downscale");
    downscale_.apply(*src.in_, src.width_, src.height_, *in_, w2, h2);
    width_ = w2;   // last, as set_input
    height_ = h2;
}

void Pipeline::set_input_reduced(std::span<const float> aces, int width, int height, std::optional<Vec2> as_shot_xy,
                                 int source_long_side, const std::optional<std::array<double, 9>>& toned) {
    if (source_long_side < std::max(width, height))
        throw std::invalid_argument("set_input_reduced: source_long_side below the input's long side");
    set_input(aces, width, height, as_shot_xy, toned);
    k_ = double(source_long_side) / std::max(width, height);   // set_input_downscaled's k for the photo it was reduced from
}

void Pipeline::warm_drag_mist(double px) {
    if (!width_ || !digested_.spatial.mist.active || !digested_.s.has_film()) return;
    if (px <= 0) px = pixel_size_um(digested_.spatial.film_format_mm, width_, height_);
    mist_.warm(digested_.spatial.mist, width_, height_, px, 0, is_bw(digested_.film), kMistDragScale);
}

void Pipeline::render_gpu(double px, const StochasticInjection* inject) {
    require_configured();
    if (width_ == 0) throw std::logic_error("render_gpu: set_input() has not been called");
    try {
        record(px, inject, {}, {}, {0, 0}, drag_lite_);
        ctx_.flush();
    } catch (...) {   // a failed submit drops the batch: neither the caches nor the output were written
        k1_key_.reset();
        k2_key_.reset();
        k0_key_.reset();
        kt_key_.reset();
        km_key_.reset();
        kx_key_.reset();
        kp_key_.reset();
        rendered_ = false;
        mask_view_ready_ = false;
        throw;
    }
}

void Pipeline::render_reduced_grain(int w2, int h2, std::span<float> out, double px) {
    require_configured();
    if (width_ == 0) throw std::logic_error("render_reduced_grain: set_input() has not been called");
    if (!digested_.s.has_film()) throw std::logic_error("render_reduced_grain: no film stages with film None");
    if (w2 <= 0 || h2 <= 0 || w2 > width_ || h2 > height_ || out.size() != size_t(w2) * size_t(h2) * 3)
        throw std::invalid_argument("render_reduced_grain: need 0 < w2 <= width, 0 < h2 <= height and w2*h2*3 values");
    try {
        record(px, nullptr, {}, {}, {w2, h2});
        rendered_ = false;   // work_b_ holds the reduced picture, not one of the input's size
        download_strips(*work_b_, out.data(), out.size_bytes());   // the submit
    } catch (...) {   // as render_gpu
        k1_key_.reset();
        k2_key_.reset();
        k0_key_.reset();
        kt_key_.reset();
        rendered_ = false;
        mask_view_ready_ = false;
        throw;
    }
}

const gpu::Buffer& Pipeline::output() const {
    if (!rendered_) throw std::logic_error("output: no render_gpu() of the current input");
    return *work_b_;
}

const gpu::Buffer& Pipeline::input() const {
    if (width_ == 0) throw std::logic_error("input: set_input() has not been called");
    return *in_;
}

void Pipeline::read_output(std::span<float> out) {
    output();   // throws before a render
    const size_t n = size_t(width_) * size_t(height_) * 3;
    if (out.size() != n) throw std::invalid_argument("read_output: need width*height*3 values");
    {
        gpu::ProfileScope sc_(ctx_, "readback");
        download_strips(*work_b_, out.data(), n * sizeof(float));
    }
}

Vec3 Pipeline::read_pixel(int x, int y) {
    output();   // throws before a render
    if (x < 0 || y < 0 || x >= width_ || y >= height_) throw std::out_of_range("read_pixel: outside the picture");
    gpu::copy_buffer(ctx_, *work_b_, *stage_, 3 * sizeof(float), (VkDeviceSize(y) * VkDeviceSize(width_) + VkDeviceSize(x)) * 3 * sizeof(float), 0);
    float v[3];
    std::memcpy(v, stage_->data(), sizeof v);
    return {v[0], v[1], v[2]};
}

Pipeline::Result Pipeline::render(std::span<const float> aces, int width, int height, bool keep_taps, double px,
                                  const StochasticInjection* inject, std::optional<Vec2> as_shot_xy, const std::optional<std::array<double, 9>>& toned) {
    require_configured();
    if (width <= 0 || height <= 0 || aces.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("render: need width, height > 0 and width*height*3 input values");
    const RenderSettings& s = digested_.s;
    const Mat3 w = wb_shift(as_shot_xy);   // before any work: wb_custom without as_shot_xy throws here
    Result r;
    auto t = std::chrono::steady_clock::now();
    const auto lap = [&](const char* name) {   // time since the previous lap (or tap copy) -> timings_ms
        const auto now = std::chrono::steady_clock::now();
        r.timings_ms.emplace_back(name, std::chrono::duration<double, std::milli>(now - t).count());
        t = now;
    };
    if (s.auto_exposure && s.has_film()) r.ae_ev = auto_exposure_ev(aces, width, height, baked_.aces_to_prophoto, filming_);
    struct Restore {   // gain() reads the metered ae_ev during this render, settings.ae_ev again after it
        double& v;
        double old;
        ~Restore() { v = old; }
    } restore{digested_.s.ae_ev, digested_.s.ae_ev};
    digested_.s.ae_ev = r.ae_ev;
    if (keep_taps) {   // ProPhoto in double (research C), for the rgb_pre tap
        const double gain = std::exp2(r.ae_ev + s.exposure_ev);
        std::vector<float>& pre = r.taps["rgb_pre"];
        pre.resize(aces.size());
        const Mat3 m = s.wb_custom ? baked_.aces_to_prophoto * w : baked_.aces_to_prophoto;
        for (size_t i = 0; i < aces.size(); i += 3) {
            const Vec3 v = m * Vec3{aces[i], aces[i + 1], aces[i + 2]};
            for (size_t c = 0; c < 3; ++c) pre[i + c] = float(v[c] * gain);
        }
    }
    lap("ae");

    set_input(aces, width, height, as_shot_xy, toned);
    lap("upload");
    TapFn tap;
    if (keep_taps)
        tap = [&](const char* name, gpu::Buffer& buf) {
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<float>& v = r.taps[name];
            v.resize(aces.size());
            download_strips(buf, v.data(), aces.size_bytes());
            t += std::chrono::steady_clock::now() - t0;   // tap copies (also the sub-taps inside a stage) are not counted
        };
    try {
        record(px, inject, tap, lap);
        r.rgb_out.resize(aces.size());
        read_output(r.rgb_out);   // the submit
    } catch (...) {   // as render_gpu: a failed submit wrote neither the caches nor the output
        k1_key_.reset();
        k2_key_.reset();
        k0_key_.reset();
        kt_key_.reset();
        rendered_ = false;
        mask_view_ready_ = false;
        throw;
    }
    lap("readback");
    if (keep_taps && s.has_film()) {   // the expose sub-taps before to_log are at gain 1 on the GPU (P5-R4)
        const float scale = float(to_log_scale());
        for (const char* name : {"raw_film", "raw_boost", "raw_mist", "raw_lens", "raw_scatter", "raw_halation"})
            for (float& v : r.taps.at(name)) v *= scale;
        if (const auto it = r.taps.find("raw_light"); it != r.taps.end())
            for (float& v : it->second) v *= scale;
    }
    return r;
}

void Pipeline::record(double px, const StochasticInjection* inject, const TapFn& tap_fn, const StepFn& step,
                      std::pair<int, int> reduce_to, bool lite) {
    rendered_ = false;   // a throw midway must not leave the previous result looking current
    int width = width_, height = height_;   // render_reduced_grain: the export size after the reduction
    if (px <= 0) px = pixel_size_um(digested_.spatial.film_format_mm, width, height);
    const bool reduce = reduce_to.first > 0;
    // render_reduced_grain: the reduction factor; the enlarger mist (in um) keeps its size on the film with px * f
    const double f = reduce ? double(std::max(width, height)) / std::max(reduce_to.first, reduce_to.second) : 1.0;
    const RenderSettings& s = digested_.s;
    const auto lap = [&](const char* name) {
        if (step) step(name);
    };
    const auto tap = [&](const char* name, gpu::Buffer& buf) {
        if (tap_fn) tap_fn(name, buf);
    };
    const bool cache = !tap_fn && !inject;
    blur_.begin_frame();   // final review I1: Blur's scratch goes after a render that used none of it
    struct BlurEnd {
        Blur& b;
        ~BlurEnd() { b.end_frame(); }
    } blur_end{blur_};
    struct MistEnd {   // P23b-R3: the mist grid and FFT scratch go after every frame but a Drag frame (lite_frame_ is set just below)
        Mist& m;
        const bool& lite;
        ~MistEnd() {
            if (!lite) m.release_grid();
        }
    } mist_end{mist_, lite_frame_};
    struct LeanEnd {   // a short card: what mist() frees before each mist goes at the end too, else the preview's mists have no room
        Pipeline& p;
        ~LeanEnd() {
            if (p.lean_) p.dir_tmp_.reset(), p.dir_tmp2_.reset(), p.blur_.free_scratch();
        }
    } lean_end{*this};
    lite_frame_ = lite && cache && !reduce;   // P18-R13: only render_gpu's Drag frames
    area_used_ = false;
    struct KmEnd {   // an area drag's KM goes with the drag: a full photo's is 12 B a pixel
        Pipeline& p;
        ~KmEnd() {
            if (!p.lite_frame_ && !p.drag_area_ && p.km_ && !(p.km_key_ && p.km_key_->lite)) p.km_.reset(), p.km_key_.reset();
        }
    } km_end{*this};
    if (!s.scene.nr_on()) {   // P18-R7, owner Q3: K0 only while the noise reduction is on (first: nothing of this frame is recorded yet)
        k0_.reset();
        k0_key_.reset();
    }
    if (s.scene.dehaze == 0) {   // owner N2: KT only while Dehaze is on
        kt_.reset();
        kt_key_.reset();
    }
    if (!digested_.spatial.mist.active) {   // P23-R1: KM only while the camera mist is on
        km_.reset();
        km_key_.reset();
    }
    // P24-R5, R6: every brush plane of this render and each mask's own edit layer and Tone Curve tables (as the global ones: only
    // when they change) before anything is recorded (plane() may stamp and upload() copies: both flush); no masks: no mask table or
    // buffer
    mask_view_ready_ = false;
    const bool masks = mask_planes_ && !s.masks.empty();
    size_t plane_bytes = 0;   // of the brush parts this render folds: card_short (the planes are made as each mask is folded)
    bool moire = false;   // P25b-R3: some mask's moire pass runs before the film
    bool mask_ev = false;   // plan 29 task 5b: some mask's Exposure pass runs before the film
    if (masks) {
        for (const Mask& m : s.masks) {
            const bool mo = moire_runs(m, k_), ev = mask_ev_runs(m);
            moire = moire || mo;
            mask_ev = mask_ev || ev;
            if (!mask_runs(m, mask_view_id_) && !mo && !ev) continue;   // a skipped mask stamps and holds no plane (P25b-R7: a moire one does)
            const std::array<int, 2> sz = MaskPlanes::plane_size(mask_uw_, mask_uh_);
            for (const MaskPart& p : m.parts)
                if (p.kind == PartKind::brush) plane_bytes += size_t(sz[0]) * size_t(sz[1]) * sizeof(float);
        }
        mask_tabs_.resize(s.masks.size());   // fewer masks free theirs
        for (size_t i = 0; i < s.masks.size(); ++i) {
            const Mask& m = s.masks[i];
            if (!m.edit.pointwise_identity()) {
                const EditUniforms eu = make_edit_uniforms(m.edit, edit_mid_grey(scan_.oetf));
                std::vector<float> ev(sizeof(eu) / sizeof(float));
                std::memcpy(ev.data(), &eu, sizeof(eu));
                upload(mask_tabs_[i].edit, std::move(ev));
            }
            if (!m.tone_curve.identity()) upload(mask_tabs_[i].curve, curve_tables(m.tone_curve, kToneTableSize));
        }
    } else {
        mask_m_.reset();
        mask_view_.reset();
        mask_tabs_.clear();
        kx_.reset();   // plan 24 task 14: KX only while the settings have masks
        kx_key_.reset();
        kp_.reset();
        kp_key_.reset();
        drag_masks_.clear();
        if (!s.has_film()) dir_tmp_.reset();   // film None uses it only for a Texture / Clarity mask (memory lean over R5's grow-only)
    }
    if (mask_view_id_ < 0) mask_view_.reset();
    // after the buffers above that this render does not use are gone; the mask planes still to come: up to their cap, less those held
    uint64_t planes_to_come = 0;
    if (masks) planes_to_come = std::min(plane_bytes, mask_planes_->limit()) -
                                std::min({plane_bytes, mask_planes_->limit(), mask_planes_->counters().plane_bytes});
    lean_ = !lite_frame_ && s.has_film() &&
            card_short(px, reduce ? reduce_to.first : width, reduce ? reduce_to.second : height, px * f, moire || mask_ev, planes_to_come);
    if (!s.has_film()) {   // film None (P-N6): neutral.comp, then encode (OETF, edit layer, Tone Curve); K1/K2 untouched
        kx_.reset();   // no KX without a film (the film path's K2 is in its key)
        kx_key_.reset();
        kp_.reset();
        kp_key_.reset();
        const ColourSpace& cs = baked_.outputs.at(s.output_space).space;
        const Mat3 wb = wb_shift(as_shot_xy_);
        Mat3 m = cs.xyz_to_rgb * von_kries(baked_.cat02, xy_to_XYZ(baked_.aces.whitepoint), xy_to_XYZ(cs.whitepoint)) *
                 baked_.aces.rgb_to_xyz;
        Mat3 out = diag({1, 1, 1});
        if (toned_) {   // a picture file: the curve in its own RGB, then to the output's
            out = m * *toned_;
            m = inverse(*toned_);
        }
        gpu::Buffer* src = in_.get();
        if (scene_on()) {   // P18-R3: W is in the scene stage (its result in work_b_), not in neutral's matrix
            scene_stage(*work_b_, width, height, wb, *work_a_, *k1_, *k2_, tap_fn, cache, step, moire);
            lap("scene_adjust");
            tap("rgb_scene", *work_b_);
            src = work_b_.get();
        } else {
            m = m * wb;
            if (moire) {   // P25b-R3: the moire pass on a copy of the input (c: work_a_, free until neutral; g: k1_)
                gpu::copy_buffer(ctx_, *in_, *work_b_, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
                moire_pass(*work_b_, width, height, k_, *work_a_, *k1_, tap_fn);
                tap("rgb_moire", *work_b_);
                src = work_b_.get();
            }
        }
        if (mask_ev) {   // plan 29 task 5b: the masks' Exposure on the light neutral takes (its gain and W are scalars and a matrix after it)
            if (src == in_.get()) {
                gpu::copy_buffer(ctx_, *in_, *work_b_, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
                src = work_b_.get();
            }
            mask_ev_pass(*src, width, height);
            tap("rgb_mask_ev", *src);
        }
        const double gn = gain();
        for (auto& row : m.m)
            for (double& v : row) v *= gn;
        {
            gpu::ProfileScope sc_(ctx_, "neutral");
            NeutralPush push{};
            put_rows(push.m, m);
            put_rows(push.out, out);
            push.width = uint32_t(width);
            push.height = uint32_t(height);
            push.n = kNeutralTableSize;
            push.scale = float((kNeutralTableSize - 1) / (toned_ ? 1.0 : neutral::w));
            gpu::Buffer* bufs[] = {src, work_a_.get(), (toned_ ? light_tone_tab_ : neutral_tab_).buf.get()};
            neutral_kernel_.dispatch(bufs, &push, groups(width), groups(height));
        }
        lap("neutral");
        encode(*work_a_, *work_b_, width, height, k_, tap_fn, step, masks);   // Digested's spatial is off: no blur, no unsharp
        tap("rgb_out", *work_b_);
        rendered_ = true;
        return;
    }
    if (light_on()) {   // P15-R7: before this frame records anything, so a changed table costs one submit
        gpu::ProfileScope sc_(ctx_, "film_light");
        upload_light(width, height);
    }
    // Expose takes ACES directly. The scene gain goes into to_log's scale (P5-R4), or with the boost on (not linear)
    // into the matrix: M = m_first . (gain . aces_to_prophoto . W), W only with wb_custom (P6-R8). With a Scene Curve
    // (P11-R3) scene_curve.comp takes ACES to ProPhoto with gain . aces_to_prophoto . W and applies the curve; expose
    // then uses m_first and to_log's scale is 1. With the pre-film scene stage (plan 18, P18-R3) W is in that stage and not here.
    const Mat3 wb = wb_shift(as_shot_xy_);
    const double gn = gain();
    const bool boost = digested_.spatial.boost_ev != 0;
    const bool scene = !s.scene_curve.identity();
    const bool stage = scene_on();
    const double scale = to_log_scale();
    Mat3 g = s.wb_custom && !stage ? baked_.aces_to_prophoto * wb : baked_.aces_to_prophoto;
    if (boost || scene)
        for (auto& row : g.m)
            for (double& v : row) v *= gn;

    // Stage cache keys (P5-R5): K1 resets the spatial fields that only develop and later stages read; K2 adds
    // develop's inputs and resets the glare fields (scan).
    const Digested& d = digested_;
    K1Key k1{input_gen_, px, s.film, s.film_exposure_ev, d.spatial, wb, s.scene_curve, scene || stamp_on() ? gn : 0.0, s.camera_filter,
             {}, {}, {}, {}, {}, {}, s.scene.effective()};   // scene: SceneAdjust{} when the stage is off (identity())
    k1.sharpen = s.sharpen.effective();   // plan 19 (P19-R6): Sharpen{} when off (then the stage may be off too)
    k1.defringe = s.lens.defringe.effective();   // plan 20b (P20b-R11): Defringe{} when off
    k1.moire = moire_digest();                   // plan 25b (P25b-R8), plan 29 task 5b: empty without a moire or a mask Exposure pass
    k1.spatial.dir_diffusion_size_um = k1.spatial.dir_diffusion_tail_um = k1.spatial.dir_diffusion_tail_weight = 0;
    k1.spatial.enlarger_mist = {};
    if (!k1.spatial.mist.active) k1.spatial.mist = {};   // an inactive mist's other fields change nothing
    k1.spatial.scanner_lens_blur = k1.spatial.unsharp_sigma = k1.spatial.unsharp_amount = 0;
    if (light_on()) {   // P15-R7; otherwise the defaults: no change to K1's key with the marks off
        if (leak_on()) {
            k1.leak = s.marks.leak;
            k1.leak_turn = stamp_photo_turn_;
        }
        if (stamp_on()) {
            k1.stamp = s.marks.stamp;
            k1.stamp_text = stamp_text_;
            k1.stamp_turn = stamp_turn(s.marks.stamp, stamp_photo_turn_);
        }
        k1.light_rgb = leak_rgb_;
    }
    if (lite_frame_ && stage) {   // P18-R13: K1 made through a lite K0 or KT entry (one this render uses or computes) is lite
        if (s.scene.nr_on()) k1.lite = !cache_hit(k0_key_, k0_key(), true) || k0_key_->lite;
        if (s.scene.dehaze != 0) k1.lite = k1.lite || !cache_hit(kt_key_, kt_key(wb), true) || kt_key_->lite;
    }
    K2Key k2{k1, gn, d.spatial.dir_diffusion_size_um, d.spatial.dir_diffusion_tail_um, d.spatial.dir_diffusion_tail_weight,
             d.dir_active, d.gamma_samelayer, d.gamma_r_to_gb, d.gamma_g_to_rb, d.gamma_b_to_rg, d.dir_amount, d.inhibition_samelayer,
             d.inhibition_interlayer, d.langmuir_donor_k, d.langmuir_receiver_k, d.stochastic, s.stochastic_effects,
             s.film_development_time};
    k2.grain.glare_active = false;
    k2.grain.glare_percent = k2.grain.glare_roughness = k2.grain.glare_blur = 0;
    // A drag frame whose K2 differs from the held one only in the parts of masks that are in the moire digest (a moire mask or a mask with
    // Exposure: a brush or eraser stroke, a handle, a feather) keeps the held K2's moire: the film chain does not run again per dab (the
    // overlay and the masks after the film use the new parts). Only a K2 filled since the last Release or Load (end_drag_keep) is held, so
    // the moire kept is this stroke's start. A Release is not lite, so its picture is the exact one; a mask's Exposure shows on it
    // (owner 2026-12-21: masking and exposure are separate steps).
    if (lite_frame_ && drag_keep_ && k2_key_ && k2.k1.moire != k2_key_->k1.moire) {
        const auto no_parts = [](MoireDigest d) {
            for (Mask& m : d.masks) m.parts.clear();
            return d;
        };
        K2Key want = k2;
        want.k1.moire = k2_key_->k1.moire;
        want.k1.lite = k2_key_->k1.lite;
        if (no_parts(k2.k1.moire) == no_parts(k2_key_->k1.moire) && *k2_key_ == want) k1.moire = k2.k1.moire = want.k1.moire;
    }

    gpu::Buffer& a = *work_a_;
    gpu::Buffer& b = *work_b_;
    gpu::Buffer* cmy = &a;   // cmy_film
    const bool k2_hit = k2_key_ && [&] {   // as cache_hit, the lite mark in K2's k1
        K2Key want = k2;
        if (lite_frame_) want.k1.lite = k2_key_->k1.lite;
        return *k2_key_ == want;
    }();
    // KX (plan 24 task 14): a drag frame with masks whose K2 hits and whose settings but the masks are KX's copies the picture before
    // the masks (lite_frame_: cache on, no reduce_to) and runs only the masks
    const bool kx_on = lite_frame_ && masks;
    const VkDeviceSize rgb_bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    if (kx_on && k2_hit && kx_key_ && *kx_key_ == kx_key()) {
        {
            gpu::ProfileScope sc_(ctx_, "kx");
            gpu::copy_buffer(ctx_, *kx_, b, rgb_bytes);
        }
        finish(b, a, width, height, step, true);
        rendered_ = true;
        return;
    }
    if (cache && !reduce && k2_hit) {
        cmy = k2_.get();   // print_expose and scan only read their input
    } else {
        // K1 is the result at gain 1 only without the boost and the Scene Curve (the gain is before both)
        const bool k1_path = cache && !boost && !scene;
        if (k1_path && cache_hit(k1_key_, k1, lite_frame_)) {
            k2.k1.lite = k1_key_->lite;   // K2 made from this K1 is what it is
            gpu::ProfileScope sc_(ctx_, "to_log");
            to_log(*k1_, b, width, height, scale);
        } else {
            // expose uses its input as scratch: work on a copy (or the scene stage's or the Scene Curve's output) so the input
            // survives. The scene stage writes where the copy would land: a, or b when the Scene Curve then takes it to a.
            // KM (P23-R1): a drag frame on the K1 path with the camera mist on; a hit needs nothing before the lens blur (expose
            // copies KM into b; a is only its scratch), so no scene stage and no input copy.
            // An area drag (set_drag_area: the 100 % view) keeps KM too, not lite, while the card has room for it; the whole render after
            // the drag may still hit it and then frees it (KmEnd).
            const bool km_may = k1_path && digested_.spatial.mist.active, km_hit = km_may && cache_hit(km_key_, km_key_of(k1), lite_frame_);
            const bool km_on = km_hit || (km_may && (lite_frame_ || (drag_area_ && !lean_ &&
                                                                     (km_ || !card_short(px, width, height, px * f, moire || mask_ev, planes_to_come + rgb_bytes)))));
            if (km_hit) k1.lite = k2.k1.lite = km_key_->lite;   // K1 (and K2) made from KM is what KM is
            // P23-R2: this drag frame computes the camera mist at kMistDragScale: K1, K2 and KM made from it are lite
            else if (lite_frame_ && digested_.spatial.mist.active) k1.lite = k2.k1.lite = true;
            gpu::Buffer* x = in_.get();
            if (stage && !km_hit) {
                x = scene ? &b : &a;
                scene_stage(*x, width, height, wb, scene ? a : b, *k1_, *k2_, tap_fn, cache, step, moire);
                lap("scene_adjust");
                tap("rgb_scene", *x);
            } else if (moire && !km_hit) {   // P25b-R3: today's input copy (also before a Scene Curve), then the moire pass on it
                x = scene ? &b : &a;
                gpu::copy_buffer(ctx_, *in_, *x, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
                moire_pass(*x, width, height, k_, scene ? a : b, *k1_, tap_fn);
                tap("rgb_moire", *x);
            }
            if (mask_ev && !km_hit) {   // plan 29 task 5b: the masks' Exposure where the gain would be: after the scene stage and the moire pass,
                if (x == in_.get()) {   // before the Scene Curve and expose (on today's input copy when neither ran)
                    x = scene ? &b : &a;
                    gpu::copy_buffer(ctx_, *in_, *x, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
                }
                mask_ev_pass(*x, width, height);
                tap("rgb_mask_ev", *x);
            }
            if (scene) {
                scene_curve(*x, a, width, height, g);
                lap("scene_curve");
                tap("rgb_scene_curve", a);
            } else if (!stage && !km_hit && !moire && !mask_ev) {
                gpu::copy_buffer(ctx_, *in_, a, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
            }
            const bool fill_k1 = k1_path;   // otherwise K1 keeps what it holds
            if (fill_k1) k1_key_.reset();
            const bool fill_km = km_on && !km_hit;
            if (fill_km) {
                grow(ctx_, km_, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
                km_key_.reset();
            }
            expose(a, b, width, height, scene ? filming_.m_first : filming_.m_first * g, px, tap_fn, scale,
                   fill_k1 ? k1_.get() : nullptr, km_on ? km_.get() : nullptr, km_hit);
            if (fill_k1) k1_key_ = k1;
            if (fill_km) km_key_ = km_key_of(k1);
        }
        lap("expose");
        tap("log_e_film", b);
        if (cache && !reduce) {
            k2_key_.reset();
            cmy = k2_.get();
        }
        develop(b, *cmy, width, height, px, tap_fn, inject, !reduce);
        if (cache && !reduce) k2_key_ = k2, drag_keep_ = true;
        if (reduce) {   // plan 16b task 3b: cmy_pre_grain (in a) averaged as density into b at the export size, grained there at the input's px
            gpu::ProfileScope sc_(ctx_, "reduce");
            downscale_.apply(*cmy, width, height, b, reduce_to.first, reduce_to.second, dir_tmp_.get());   // dir_tmp_: free after develop
            width = reduce_to.first;
            height = reduce_to.second;
            if (digested_.stochastic.grain_active) grain(b, *cmy, width, height, px, nullptr, tap_fn);
            gpu::copy_buffer(ctx_, b, *cmy, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
            px *= f;   // the enlarger mist: its size on the film
        }
        lap("develop");
        tap("cmy_film", *cmy);
    }
    std::optional<gpu::DispatchArea> only;   // set_drag_area: until the end of this function
    if (cache && !reduce && drag_area_ && !masks && !digested_.spatial.enlarger_mist.active &&
        (s.edit.detail_identity() || std::max(width, height) < 8)) {
        const Rect& v = *drag_area_;
        if (v.x0 < 0 || v.y0 < 0 || v.x0 >= v.x1 || v.y0 >= v.y1 || v.x1 > width || v.y1 > height)
            throw std::invalid_argument("set_drag_area: not inside the picture");
        const SpatialDigest& sp = digested_.spatial;
        const StochasticDigest& st = digested_.stochastic;
        const double sigma[3] = {st.glare_active && !s.scan_film ? st.glare_blur : 0.0, sp.scanner_lens_blur / k_,
                                 sp.unsharp_amount > 0 ? sp.unsharp_sigma / k_ : 0.0};
        if (std::ranges::all_of(sigma, [](double x) { return x < 3; })) {   // the FIR blurs; every other stage reads its own pixel only
            int reach = 0;
            for (const double x : sigma) reach += int(3.0 * x + 0.5);   // fir_kernel's radius
            const int x0 = std::max(0, v.x0 - reach) / 16, y0 = std::max(0, v.y0 - reach) / 16;
            only.emplace(ctx_, uint32_t(x0), uint32_t(y0), groups(std::min(width, v.x1 + reach)) - uint32_t(x0),
                         groups(std::min(height, v.y1 + reach)) - uint32_t(y0));
            area_used_ = true;
        }
    }
    gpu::Buffer* scan_in = cmy;
    if (!s.scan_film) {   // the slide route skips printing (its print tables are not built)
        print_expose(*cmy, b, width, height, px, tap_fn);
        lap("print_expose");
        tap("log_e_print", b);
        print_develop(b, a, width, height);
        lap("print_develop");
        tap("cmy_print", a);
        scan_in = &a;
    }
    scan(*scan_in, b, width, height, tap_fn, inject);
    lap("scan");
    tap("rgb_lin", b);
    compress(b, a, width, height);
    lap("compress");
    tap("rgb_compressed", a);
    if (kx_on) {   // a KX miss refills it (k2_key_ is what cmy held: the K2 hit or just filled)
        grow(ctx_, kx_, rgb_bytes);
        kx_key_.reset();
        kp_key_.reset();
    }
    encode(a, b, width, height, k_, tap_fn, step, masks,
           kx_on ? kx_.get() : nullptr);   // laps "encode" and, when they run, "tone_curve", "edit_layer", "masks"
    if (kx_on) kx_key_ = kx_key();
    tap("rgb_out", b);
    rendered_ = true;
}

void Pipeline::scene_curve(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Mat3& m) {
    gpu::ProfileScope sc_(ctx_, "scene_curve");
    SceneCurvePush push{};
    put_rows(push.m, m);
    for (int c = 0; c < 3; ++c) push.y_row[c] = float(baked_.prophoto.rgb_to_xyz.m[1][c]);
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.n = uint32_t(kSceneTableSize);
    gpu::Buffer* bufs[] = {&in, &out, scene_curve_tab_.buf.get()};
    scene_curve_kernel_.dispatch(bufs, &push, groups(width), groups(height));
}

void Pipeline::scene_stage(gpu::Buffer& x, int width, int height, const Mat3& w, gpu::Buffer& s1, gpu::Buffer& s2,
                           gpu::Buffer& s3, const TapFn& tap, bool cache, const StepFn& step, bool moire) {
    const SceneAdjust& a = digested_.s.scene;
    gpu::Buffer* src = in_.get();
    if (a.nr_on()) {   // 1. the noise reduction on the input before W (P18-R3); its result is K0 (P18-R7)
        grow(ctx_, k0_, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
        K0Key key = k0_key();
        if (!cache || !cache_hit(k0_key_, key, lite_frame_)) {
            k0_key_.reset();
            noise_reduction(width, height, s1, s2, s3);
            key.lite = lite_frame_;
            if (cache) k0_key_ = key;
            if (step) step("scene_nr");
        }
        src = k0_.get();
    }
    const Defringe& df = digested_.s.lens.defringe;
    if (df.on()) {   // 1a'. Defringe (plan 20b, P20b-R11): src -> s1 (the other work buffer: no cache key moves); no new buffer
        gpu::ProfileScope sc_(ctx_, "scene_defringe");
        ScenePush push{};
        put_rows(push.m, defringe_lms_);
        for (int c = 0; c < 3; ++c) push.y_row[c] = float(baked_.aces.rgb_to_xyz.m[1][c]);
        const float bands[4] = {float(kPurpleHueFrom + df.purple_lo / 100 * kDefringeHueSpan),
                                float(kPurpleHueFrom + df.purple_hi / 100 * kDefringeHueSpan),
                                float(kGreenHueFrom + df.green_lo / 100 * kDefringeHueSpan),
                                float(kGreenHueFrom + df.green_hi / 100 * kDefringeHueSpan)};
        std::copy(bands, bands + 4, push.haze);
        push.eps = float(df.purple / 20);
        push.ct = float(df.green / 20);
        push.lite = uint32_t(defringe_radius(k_));
        push.width = uint32_t(width);
        push.height = uint32_t(height);
        push.mode = kDefringe;
        gpu::Buffer* bufs[] = {src, src, src, &s1};
        scene_kernel_.dispatch(bufs, &push, groups(width), groups(height));
        src = &s1;
    }
    if (moire) {   // 1a''. the masks' moire (plan 25b, P25b-R3): in place on s1 (the input and K0 are never written); x and s2 free here
        if (src != &s1) gpu::copy_buffer(ctx_, *src, s1, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));
        moire_pass(s1, width, height, k_, x, s2, tap);
        src = &s1;
    }
    const Sharpen& sh = digested_.s.sharpen;
    gpu::Buffer* blurred = src;   // CALIBRATE's binding 1: B while sharpening, else unused
    SharpParams sp{0, 0, 0, 0, 0};
    if (sh.on()) {   // 1b. the sharpening (plan 19, P19-R4, R5): Y of src into x, B = its Gaussian into s2; CALIBRATE applies it
        gpu::ProfileScope sc_(ctx_, "scene_sharpen");
        k1_key_.reset();   // s2 may be k1_ (a render that runs the scene stage has missed K1 already); K2 is not touched
        sp = sharpen_params(sh, k_);
        ScenePush push{};
        push.width = uint32_t(width);
        push.height = uint32_t(height);
        push.mode = kSharpLuma;
        gpu::Buffer* bufs[] = {src, src, src, &x};   // x: free until CALIBRATE writes it (plan 20b: s1 may hold Defringe's result)
        scene_kernel_.dispatch(bufs, &push, groups(width), groups(height));
        blur_.gaussian(x, s2, width, height, {sp.sigma, -1, -1});
        blurred = &s2;
        if (step) step("scene_sharpen");
    }
    const Mat3 cw = calibration_matrix(a, baked_) * w;
    {
        gpu::ProfileScope sc_(ctx_, "scene_adjust");
        ScenePush push{};   // 2. CALIBRATE: src -> x with m = C . W, then the Shadows Tint (apply_calibration), after the sharpening
        put_rows(push.m, cw);
        for (int c = 0; c < 3; ++c) push.y_row[c] = float(baked_.aces.rgb_to_xyz.m[1][c]);
        push.tint = float(a.shadows_tint / 100);
        push.width = uint32_t(width);
        push.height = uint32_t(height);
        push.mode = kSceneCalibrate;
        const float haze[4] = {float(sp.amount), float(sp.tau), float(sp.theta), float(sp.inv_k)};   // all 0: no sharpening
        std::copy(haze, haze + 4, push.haze);
        gpu::Buffer* bufs[] = {src, blurred, src, &x};   // binding 2 unused by CALIBRATE
        scene_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    }
    if (a.dehaze != 0) dehaze(x, width, height, w, cw, s1, s2, s3, cache, step);   // 3. Dehaze in place on x
}

Pipeline::K0Key Pipeline::k0_key() const {
    K0Key key{input_gen_, digested_.s.scene.effective()};
    SceneAdjust& n = key.nr;
    n.shadows_tint = n.red_hue = n.red_saturation = n.green_hue = n.green_saturation = n.blue_hue = n.blue_saturation = 0;
    n.dehaze = 0;
    return key;
}

Pipeline::KXKey Pipeline::kx_key() const {
    KXKey k{*k2_key_, digested_.s, gamut_};
    k.s.masks.clear();
    return k;
}

// P23-R1: the fields read after the camera mist (expose_effects': the lens blur, scatter and halation; the light before the film) at their defaults;
// everything before the mist stays in the key. A field added to expose_effects must be reset here too.
Pipeline::K1Key Pipeline::km_key_of(K1Key k) {
    const SpatialDigest d{};
    SpatialDigest& s = k.spatial;
    s.halation_active = d.halation_active;
    s.halation_amount = d.halation_amount;
    s.halation_spatial_scale = d.halation_spatial_scale;
    s.halation_strength = d.halation_strength;
    s.halation_first_sigma_um = d.halation_first_sigma_um;
    s.halation_n_bounces = d.halation_n_bounces;
    s.halation_bounce_decay = d.halation_bounce_decay;
    s.halation_renormalize = d.halation_renormalize;
    s.scatter_amount = d.scatter_amount;
    s.scatter_spatial_scale = d.scatter_spatial_scale;
    s.scatter_core_um = d.scatter_core_um;
    s.scatter_tail_um = d.scatter_tail_um;
    s.scatter_tail_weight = d.scatter_tail_weight;
    s.lens_blur_um = d.lens_blur_um;
    const K1Key none{};   // the light before the film, and the gain in the key only for the date (KM has no Scene Curve)
    k.leak = none.leak;
    k.stamp = none.stamp;
    k.stamp_text = none.stamp_text;
    k.stamp_turn = none.stamp_turn;
    k.leak_turn = none.leak_turn;
    k.light_rgb = none.light_rgb;
    k.curve_gain = none.curve_gain;
    return k;
}

Pipeline::KTKey Pipeline::kt_key(const Mat3& w) const {
    KTKey key{input_gen_, digested_.s.scene.effective(), w};
    key.scene.dehaze = 0;   // T does not depend on the amount
    key.sharpen = digested_.s.sharpen.effective();   // plan 19 (P19-R6): T is computed from X, which is after the sharpening
    key.defringe = digested_.s.lens.defringe.effective();   // plan 20b: and after Defringe
    key.moire = moire_digest(false);   // plan 25b (P25b-R8): and after the masks' moire pass (not their Exposure: after Dehaze)
    return key;
}

Pipeline::MoireDigest Pipeline::moire_digest(bool exposure) const {
    MoireDigest d;
    if (!mask_planes_) return d;   // record() runs no mask pass without planes
    for (const Mask& m : digested_.s.masks)
        if (moire_runs(m, k_) || (exposure && mask_ev_runs(m))) {
            Mask c = m;   // what the passes read: id, show, amount, moire, exposure_ev, parts
            c.name.clear();
            c.edit = {};
            c.tone_curve = {};
            if (!exposure) c.exposure_ev = 0;
            d.masks.push_back(std::move(c));
        }
    if (!d.masks.empty()) {
        d.frame = mask_frame_;
        d.upright_w = mask_uw_;
        d.upright_h = mask_uh_;
    }
    return d;
}

void Pipeline::dehaze(gpu::Buffer& x, int width, int height, const Mat3& w, const Mat3& cw, gpu::Buffer& s1, gpu::Buffer& s2,
                      gpu::Buffer& s3, bool cache, const StepFn& step) {
    const SceneAdjust& a = digested_.s.scene;
    grow(ctx_, kt_, VkDeviceSize(width) * VkDeviceSize(height) * sizeof(float));
    KTKey key = kt_key(w);
    const bool hit = cache && cache_hit(kt_key_, key, lite_frame_);
    if (haze_gen_ != input_gen_) {   // A's small picture: the input's 64-px area average, read back once per input (a KT miss)
        gpu::ProfileScope sc_(ctx_, "scene_haze");
        const auto [hw, hh] = preview_size(width, height, kHazeSmall);
        grow(ctx_, haze_small_, VkDeviceSize(kHazeSmall) * kHazeSmall * 3 * sizeof(float));
        downscale_.apply(*in_, width, height, *haze_small_, hw, hh, &s1);   // s1: free here, at least height * hw * 3 floats
        haze_px_.resize(size_t(hw) * size_t(hh) * 3);
        download_strips(*haze_small_, haze_px_.data(), haze_px_.size() * sizeof(float));   // the submit (as Boost's)
        haze_w_ = hw;
        haze_h_ = hh;
        haze_gen_ = input_gen_;
    }
    std::vector<float> cal(haze_px_.size());   // A after this render's W and Calibration (P18-R6; 4,096 pixels at most)
    for (size_t i = 0; i < cal.size(); i += 3) {
        const Vec3 v = apply_calibration(a, cw, baked_, Vec3{haze_px_[i], haze_px_[i + 1], haze_px_[i + 2]});
        for (size_t c = 0; c < 3; ++c) cal[i + c] = float(v[c]);
    }
    const Vec3 al = haze_light(cal, haze_w_, haze_h_);
    haze_light_ = al;
    const auto& yr = baked_.aces.rgb_to_xyz.m[1];
    ScenePush push{};
    for (int c = 0; c < 3; ++c) push.y_row[c] = float(yr[size_t(c)]), push.haze[c] = float(al[size_t(c)]);
    push.haze[3] = float(-a.dehaze / 100);
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.eps = float(kHazeEps);
    push.omega = float(kHazeOmega);
    push.t0 = float(kHazeT0);
    push.ya = float(std::max(yr[0] * al[0] + yr[1] * al[1] + yr[2] * al[2], kHazeLightMin));
    // The guided filter's grid: the picture, or on a lite frame (P18-R13, the fast guided filter) its area average ls times smaller,
    // in the front of s3; HAZE_T then reads a and b bilinearly.
    const int ls = lite_frame_ ? kDragLiteScale : 1;
    const int gw = (width + ls - 1) / ls, gh = (height + ls - 1) / ls;   // >= 1
    const auto pass = [&](uint32_t mode, gpu::Buffer& in, gpu::Buffer& pa, gpu::Buffer& pb, gpu::Buffer& out, bool grid = false) {
        push.mode = mode;
        push.width = uint32_t(grid ? gw : width);
        push.height = uint32_t(grid ? gh : height);
        push.lite = grid || ls == 1 ? 0 : uint32_t(ls);
        gpu::Buffer* bufs[] = {&in, &pa, &pb, &out};
        scene_kernel_.dispatch(bufs, &push, groups(int(push.width)), groups(int(push.height)));
    };
    if (!hit) {   // T into KT: the dark channel, its window minimum, the guided filter (guide g), clamp
        gpu::ProfileScope sc_(ctx_, "scene_haze");
        kt_key_.reset();
        k1_key_.reset();   // s2 and s3 may be k1_ and k2_ (P18-R7)
        k2_key_.reset();
        const int r = dehaze_radius(width, height), rg = std::max(1, r / ls);   // the window on the grid
        const double sg = double(r) / ls;                                         // and the Gaussians' sigma
        const auto window_min = [&](gpu::Buffer& in, gpu::Buffer& out, uint32_t vertical) {
            const MinFilterPush mp{uint32_t(gw), uint32_t(gh), vertical, rg};
            gpu::Buffer* bufs[] = {&in, &out};
            min_kernel_.dispatch(bufs, &mp, groups(gw), groups(gh));
        };
        const auto blur = [&](gpu::Buffer& in, gpu::Buffer& out, const Vec3& sigma) { blur_.gaussian(in, out, gw, gh, sigma); };
        gpu::Buffer* xs = &x;   // the statistics' input
        if (ls > 1) {
            downscale_.apply(x, width, height, s3, gw, gh, &s1);
            xs = &s3;
        }
        const bool packed = ls == 1 && sg >= 3;   // the narrow blurs: only the recursive one has them, HAZE_T's lite read has not
        push.packed = packed ? 1 : 0;
        pass(kHazeDark, *xs, *xs, *xs, s1, true);    // s1 = (min_c max(x_c, 0) / A_c, 0, 0)
        window_min(s1, s2, 0);
        window_min(s2, s1, 1);                       // s1 = (D, ., .)
        pass(kHazeStats, *xs, s1, s3, s2, true);     // s2 = (g, t~, g t~), s3 = (g^2, ., .) (lite: over xs, read first)
        blur(s2, s1, {sg, sg, sg});                  // the means
        if (packed) blur_.gaussian(s3, s2, gw, gh, {sg, sg, sg}, 1);
        else blur(s3, s2, {sg, -1, -1});             // (-1: channels nobody reads are not copied)
        pass(kHazeCoef, s1, s2, s2, s3, true);       // s3 = (a, b, 0)
        if (packed) blur_.gaussian(s3, s1, gw, gh, {sg, sg, sg}, 2);
        else blur(s3, s1, {sg, sg, -1});
        pass(kHazeT, x, s1, x, *kt_);      // KT = T, and x' in place on x (HAZE_APPLY fused: one pass fewer)
        key.lite = lite_frame_;
        if (cache) kt_key_ = key;
        if (step) step("scene_haze");
        return;
    }
    gpu::ProfileScope sc_(ctx_, "scene_adjust");
    pass(kHazeApply, x, *kt_, *kt_, x);   // KT's T, in place
}

void Pipeline::noise_reduction(int width, int height, gpu::Buffer& s1, gpu::Buffer& s2, gpu::Buffer& s3) {
    gpu::ProfileScope sc_(ctx_, "scene_nr");
    k1_key_.reset();   // s2 and s3 may be k1_ and k2_ (P18-R7)
    k2_key_.reset();
    const NrParams q = nr_params(digested_.s.scene, k_);
    // The guided filters' grid: the picture, or on a lite frame (P18-R13, the fast guided filter) the statistics' input area-averaged
    // ls times smaller into the front of s3 (s1 the reduction's scratch), sigma / ls; the full-size APPLY and SPLIT read a and b
    // bilinearly. Contrast's blur stays at full size.
    const int ls = lite_frame_ ? kDragLiteScale : 1;
    const int gw = (width + ls - 1) / ls, gh = (height + ls - 1) / ls;   // >= 1
    const auto pass = [&](uint32_t mode, gpu::Buffer& in, gpu::Buffer& a, gpu::Buffer& b, gpu::Buffer& out, double eps = 0,
                          bool grid = false) {
        ScenePush push{};
        push.width = uint32_t(grid ? gw : width);
        push.height = uint32_t(grid ? gh : height);
        push.mode = mode;
        push.eps = float(eps);
        push.ct = float(q.luma_contrast);
        push.lite = grid || ls == 1 ? 0 : uint32_t(ls);
        gpu::Buffer* bufs[] = {&in, &a, &b, &out};
        scene_kernel_.dispatch(bufs, &push, groups(int(push.width)), groups(int(push.height)));
    };
    const auto blur = [&](gpu::Buffer& in, gpu::Buffer& out, const Vec3& sigma) { blur_.gaussian(in, out, gw, gh, sigma); };
    const auto stats_in = [&](gpu::Buffer& full) -> gpu::Buffer& {
        if (ls == 1) return full;
        downscale_.apply(full, width, height, s3, gw, gh, &s1);
        return s3;
    };
    gpu::Buffer& in = *in_;
    gpu::Buffer& k0 = *k0_;
    gpu::Buffer* src = &in;
    if (q.color_sigma > 0) {   // d_r, d_g guided by Y (GF of P18-R5); the window sums are Blur::gaussian of all three channels
        const double c = q.color_sigma / ls;
        gpu::Buffer& si = stats_in(in);
        pass(kNrColorStats, si, si, s2, s1, 0, true);   // s1 = (Y, d_r, d_g), s2 = (Y^2, Y d_r, Y d_g)
        blur(s1, s3, {c, c, c});                   // the means
        blur(s2, s1, {c, c, c});                   // the second moments
        pass(kNrColorCoef, s3, s1, s2, s1, q.color_eps, true);   // s2 = (a_r, a_g, b_r), s1 = (b_g, 0, 0)
        blur(s2, s3, {c, c, c});
        blur(s1, s2, {c, 0, 0});
        pass(kNrColorApply, in, s3, s2, k0);       // d' = G(a) Y + G(b), d_b' = -d_r' - d_g'
        src = &k0;
    }
    if (q.luma_sigma > 0) {   // Y guided by itself, then Contrast
        const double l = q.luma_sigma / ls;
        gpu::Buffer& si = stats_in(*src);
        pass(kNrLumaStats, si, si, si, s1, 0, true);   // s1 = (Y, Y^2, 0)
        blur(s1, s2, {l, l, 0});
        pass(kNrLumaCoef, s2, s2, s2, s2, q.luma_eps, true);   // s2 = (a, b, 0)
        blur(s2, s1, {l, l, 0});
        if (q.luma_contrast > 0) {
            pass(kNrLumaSplit, *src, s1, s1, s3);       // s3 = (Y^, Y - Y^, 0)
            blur_.gaussian(s3, s1, width, height, {0, 2 * q.luma_sigma, 0});   // s1 = (Y^, G_{2 sigma}(Y - Y^), 0)
            pass(kNrLumaContrast, *src, s1, s1, k0);
        } else {
            pass(kNrLumaApply, *src, s1, s1, k0);
        }
    }
}

void Pipeline::to_log(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double scale) {
    const ToLogPush lp{uint32_t(width), uint32_t(height), float(scale)};   // filming.py:69-70 (B/W correction 1, as plan 2)
    gpu::Buffer* bufs[] = {&in, &out};
    to_log_kernel_.dispatch(bufs, &lp, groups(width), groups(height));
}

bool Pipeline::card_short(double px, int w, int h, double enlarger_px, bool mask_m, uint64_t planes) {
    constexpr uint64_t kLeanPixels = 10'000'000, kBack = uint64_t(256) << 20;
    const uint64_t pixels = uint64_t(width_) * uint64_t(height_), bytes = pixels * 3 * sizeof(float);
    if (pixels < kLeanPixels) return false;
    const int lm = mist_.line_max();
    const MistBytes a = mist_bytes(digested_.spatial.mist, px, width_, height_, lm);
    const MistBytes b = digested_.s.scan_film ? MistBytes{} : mist_bytes(digested_.spatial.enlarger_mist, enlarger_px, w, h, lm);
    if (!a.grid && !b.grid) return false;
    const MistBytes held = mist_.on_card();
    // each kind apart: the buffers of a larger photo rendered before are held, but no room for a grid
    const auto more = [](uint64_t want, uint64_t has) { return want - std::min(want, has); };
    const auto size = [](const std::unique_ptr<gpu::Buffer>& b) { return b ? uint64_t(b->size()) : 0; };
    const uint64_t scratch = blur_.scratch_bytes() + size(dir_tmp_) + size(dir_tmp2_), spectra = more(a.spectra + b.spectra, held.spectra);
    const SceneAdjust& sc = digested_.s.scene;
    uint64_t need = more(std::max(a.grid, b.grid), held.grid) + spectra + more(4 * bytes, scratch) + planes;
    if (spectra) need += std::max(a.kernel, b.kernel);
    // what else a full render makes before a mist and keeps through it (new_input made the rest): test_size_change measures that all is here
    if (sc.nr_on()) need += more(bytes, size(k0_));
    if (sc.dehaze != 0) need += more(bytes / 3, size(kt_));
    if (mask_m) need += more(bytes / 3, size(mask_m_));
    if (held.in_system) need += kBack;   // they come back only with this much to spare, not to and fro at the limit
    uint64_t usage = 0, budget = 0;
    if (!ctx_.memory_budget(usage, budget)) usage = ctx_.counters().device_bytes;
    else if (usage + need + kGpuHeadroom > budget) return true;
    const gpu::Context::Card card = ctx_.card();
    return card.others && *card.others + usage + need > card.bytes / 5 * 4;
}

void Pipeline::mist(gpu::Buffer& buf, int width, int height, const MistSettings& m, double px, int slot, bool one_lane) {
    if (lean_ && m.active) {
        dir_tmp_.reset(), dir_tmp2_.reset();
        blur_.free_scratch();
    }
    // P23-R2: a drag frame's blur kMistDragScale times smaller (record() marks what is made from the camera's lite; nothing after K2 is cached)
    mist_.apply(buf, width, height, m, px, slot, one_lane, lite_frame_ ? kMistDragScale : 1, lean_);
    if (lean_) mist_.release_grid();
}

void Pipeline::expose(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Mat3& m, double px,
                      const TapFn& tap, double scale, gpu::Buffer* k1, gpu::Buffer* km, bool km_hit) {
    gpu::ProfileScope stage_(ctx_, "expose");
    const auto sub = [&](const char* name, gpu::Buffer& buf) {
        if (tap) tap(name, buf);
    };
    const SpatialDigest& sp = digested_.spatial;
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    if (km_hit) {   // P23-R1: the camera mist's result of an earlier drag frame with this KM key, bit for bit
        gpu::copy_buffer(ctx_, *km, out, bytes);
    } else {
        ExposePush push{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) push.m[r][c] = float(m.m[r][c]);
        push.gain = float(filming_.film_gain);
        push.width = uint32_t(width);
        push.height = uint32_t(height);
        push.lut_n = uint32_t(filming_.tc_lut.shape[0]);
        gpu::Buffer* bufs[] = {&in, &out, tc_lut_.buf.get()};
        expose_kernel_.dispatch(bufs, &push, groups(width), groups(height));
        sub("raw_film", out);

        // runtime/stages/filming.py:59-68, research B.1. cur holds the image; spare and dir_tmp_ are free.
        {
            gpu::ProfileScope sc_(ctx_, "boost");
            boost_.apply(out, width, height, sp.boost_ev, sp.boost_range, sp.protect_ev);
        }
        sub("raw_boost", out);
        {
            gpu::ProfileScope sc_(ctx_, "mist");
            // filming.py:62-66; slot 0, the camera mist; a BW film's raw is one channel upstream: lane 0's kernel
            mist(out, width, height, sp.mist, px, 0, is_bw(digested_.film));
        }
        if (km) gpu::copy_buffer(ctx_, out, *km, bytes);   // P23-R1: before the lens blur, scatter and halation change out
    }
    sub("raw_mist", out);
    const ExposeEffects fx = expose_effects(sp, px);
    gpu::Buffer* cur = &out;
    gpu::Buffer* spare = &in;
    if (fx.lens_sigma > 0) {
        gpu::ProfileScope sc_(ctx_, "lens");
        blur_.gaussian(*cur, *spare, width, height, {fx.lens_sigma, fx.lens_sigma, fx.lens_sigma});
        std::swap(cur, spare);
    }
    sub("raw_lens", *cur);
    if (light_on()) {   // P15-R7; spec item 158: the date and the leak never went through the filter or the lens: after both, before the film's own scatter and halation
        gpu::ProfileScope sc_(ctx_, "film_light");
        const FilmMarks& mk = digested_.s.marks;
        // `cur` is at gain() / scale of the scene: the light times that factor reaches to_log at the scene gain (1 on the
        // K1 path, where to_log multiplies by the gain; the gain when it is already in the expose matrix or the Scene Curve)
        const double f = gain() / scale;
        FilmLightPush push{};
        if (leak_on()) {
            const double unit = mk.leak.amount * f;
            push.field_w = uint32_t(leak_cache_.field.w);
            push.field_h = uint32_t(leak_cache_.field.h);
            for (int c = 0; c < 3; ++c) {
                push.front[c] = float(leak_rgb_[size_t(c)] * unit);
                push.back[c] = float(leak_rgb_[size_t(c)] * leak_through_[size_t(c)] * unit);
            }
        }
        if (stamp_on()) {   // upload_light made the mask of this text and size
            const StampMask& m = stamp_cache_.mask;
            const auto [ox, oy] = stamp_origin(Rect{0, 0, width, height}, m, stamp_camera(mk.stamp.camera), stamp_cache_.turn);
            push.mask_w = uint32_t(m.w);
            push.mask_h = uint32_t(m.h);
            push.ox = ox;
            push.oy = oy;
            for (int c = 0; c < 3; ++c) push.led[c] = float(stamp_rgb_[size_t(c)] * std::exp2(mk.stamp.ev) / scale);   // the camera's own lamp: not brighter with the photo's exposure
        }
        push.width = uint32_t(width);
        push.height = uint32_t(height);
        gpu::Buffer* bufs[] = {cur, light_tab_.buf.get()};
        film_light_kernel_.dispatch(bufs, &push, groups(width), groups(height));
        sub("raw_light", *cur);
    }
    if (fx.scatter || fx.halation) grow(ctx_, dir_tmp_, bytes);   // develop's: free until then
    if (fx.scatter) {   // diffusion.py:53-56
        gpu::ProfileScope sc_(ctx_, "scatter");
        const Vec3& w = fx.tail_weight;
        const double s = fx.scatter_amount;
        blur_.gaussian(*cur, *spare, width, height, fx.core_sigma);         // core
        const Blur::Blend mix{*spare, {1.0 - w[0], 1.0 - w[1], 1.0 - w[2]}, w};
        blur_.exponential(*cur, *dir_tmp_, width, height, fx.tail_lambda, &mix);   // (1 - w) core + w tail
        blur_.axpby(*cur, *dir_tmp_, *cur, width, height, {1.0 - s, 1.0 - s, 1.0 - s}, {s, s, s});
    }
    sub("raw_scatter", *cur);
    if (fx.halation) {   // diffusion.py:69-77: spare = sum_k d_k G(raw; sigma_k)
        gpu::ProfileScope sc_(ctx_, "halation");
        const Vec3& a = fx.halation_a;
        Vec3 keep{1, 1, 1}, add = a;   // raw + a H, or (raw + a H) / (1 + a) as one step
        if (fx.renormalize)
            for (int c = 0; c < 3; ++c) {
                keep[c] = 1 / (1 + a[c]);
                add[c] = a[c] / (1 + a[c]);
            }
        const Blur::Blend mix{*cur, keep, add};
        const size_t n = fx.bounce_weight.size();
        for (size_t k = 0; k < n; ++k)
            blur_.gaussian_add(*cur, *spare, *dir_tmp_, width, height, fx.bounce_sigma[k], fx.bounce_weight[k], k == 0, k + 1 == n ? &mix : nullptr);
        std::swap(cur, spare);
    }
    sub("raw_halation", *cur);
    if (k1) gpu::copy_buffer(ctx_, *cur, *k1, bytes);
    gpu::ProfileScope sc_(ctx_, "to_log");
    to_log(*cur, out, width, height, scale);
}

void Pipeline::develop(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double px, const TapFn& tap,
                       const StochasticInjection* inject, bool with_grain) {
    gpu::ProfileScope stage_(ctx_, "develop");
    DevelopPush push{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) push.m_dir[r][c] = float(develop_.m_dir.m[r][c]);
    for (int c = 0; c < 3; ++c) {
        push.dmax[c] = float(develop_.dmax[c]);
        push.k[c] = float(develop_.donor_k[c]);
        push.dref[c] = float(develop_.donor_d_ref[c]);
    }
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.positive = develop_.positive ? 1u : 0u;
    push.donor = develop_.donor_langmuir ? 1u : 0u;
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    const DirDiffusion dd = dir_diffusion(digested_.spatial, px);
    grow(ctx_, dir_tmp_, bytes);   // dir_corr; `out` is free until develop_b
    gpu::Buffer* bufs[] = {&in, dir_tmp_.get(), develop_tab_.buf.get()};
    develop_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    if (tap) tap("dir_corr", *dir_tmp_);
    gpu::Buffer* corr_blur = dir_tmp_.get();
    if (dd.active) {   // couplers.py:220-222@28bf883: (1 - w) G(corr; sigma) + Exp(corr; lambda) w
        gpu::ProfileScope sc_(ctx_, "dir");
        grow(ctx_, dir_tmp2_, bytes);
        const double w = dd.tail_weight;
        blur_.gaussian(*dir_tmp_, out, width, height, {dd.sigma, dd.sigma, dd.sigma});
        const Blur::Blend mix{out, {1.0 - w, 1.0 - w, 1.0 - w}, {w, w, w}};
        blur_.exponential(*dir_tmp_, *dir_tmp2_, width, height, {dd.tail_lambda, dd.tail_lambda, dd.tail_lambda}, &mix);
        corr_blur = dir_tmp2_.get();
    }
    if (tap) tap("dir_corr_blur", *corr_blur);   // a positive's receiver Langmuir comes after it, in develop_b (P10-R15)
    DevelopBPush pb{};
    for (int c = 0; c < 3; ++c) {
        pb.kr[c] = float(develop_.receiver_kr[c]);
        pb.cref[c] = float(develop_.receiver_c_ref[c]);
    }
    pb.width = uint32_t(width);
    pb.height = uint32_t(height);
    pb.receiver = develop_.receiver_langmuir ? 1u : 0u;
    gpu::Buffer* bufs_b[] = {&in, corr_blur, &out, develop_tab_.buf.get()};
    develop_b_kernel_.dispatch(bufs_b, &pb, groups(width), groups(height));
    if (tap) tap("cmy_pre_grain", out);
    if (with_grain && digested_.stochastic.grain_active) {
        gpu::ProfileScope sc_(ctx_, "grain");
        grain(out, in, width, height, px, inject, tap);   // log_e_film is not needed any more
    }
}

void Pipeline::grain(gpu::Buffer& io, gpu::Buffer& acc, int width, int height, double px,
                     const StochasticInjection* inject, const TapFn& tap) {
    const StochasticDigest& st = digested_.stochastic;
    const GrainParticles gp = grain_particles(st, grain_layers_, px);
    GrainPush push{};
    for (int c = 0; c < 3; ++c)
        for (int l = 0; l < 3; ++l) {
            const int s = 3 * c + l;
            push.n[s] = float(gp.n[l][c]);
            push.od[s] = float(gp.od[l][c]);
            if (int(3.0 * gp.sigma_dye[l][c] + 0.5) == 0) push.direct |= 1u << s;   // FIR radius 0: the identity
        }
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.seed = st.seed;
    push.layer = kGrainDirect;
    if (is_bw(digested_.film)) push.direct |= kGrainSharedDraw;   // P13-R2: the three lanes draw lane 0's counts
    std::unique_ptr<gpu::Buffer> counts;   // injected K, two uint16 per uint
    if (inject && !inject->grain_counts.empty()) {
        const size_t n = size_t(width) * size_t(height) * 9;
        if (inject->grain_counts.size() != n) throw std::invalid_argument("grain_counts: need width*height*9 values");
        gpu::Buffer stage(ctx_, (n + 1) / 2 * 4);
        std::memset(stage.data(), 0, stage.size());
        std::memcpy(stage.data(), inject->grain_counts.data(), n * sizeof(uint16_t));
        counts = to_device(ctx_, stage);
        push.inject = 1;
    }
    gpu::Buffer* cnt = counts ? counts.get() : grain_tab_.buf.get();   // not read without injection
    gpu::Buffer* bufs[] = {&io, &acc, grain_tab_.buf.get(), cnt};
    grain_sample_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    for (uint32_t l = 0; l < 3; ++l) {   // dye clouds of sub-layer l: sample, blur per channel, add
        Vec3 sigma{};
        bool any = false;
        for (uint32_t c = 0; c < 3; ++c)
            if (((push.direct >> (3 * c + l)) & 1u) == 0) {
                sigma[c] = gp.sigma_dye[l][c];
                any = true;
            }
        if (!any) continue;
        grow(ctx_, dir_tmp2_, bytes);
        push.layer = l;
        gpu::Buffer* lb[] = {&io, dir_tmp_.get(), grain_tab_.buf.get(), cnt};
        grain_sample_kernel_.dispatch(lb, &push, groups(width), groups(height));
        blur_.gaussian(*dir_tmp_, *dir_tmp2_, width, height, sigma);   // sigma 0 copies a channel of zeros
        blur_.axpby(acc, *dir_tmp2_, acc, width, height, {1, 1, 1}, {1, 1, 1});
    }
    // _finalize_grain (model/grain.py:277-289@28bf883; no micro-structure, P10-R16): acc holds the absolute density.
    // The grain blur, then the multiplicative unsharp mask (model/diffusion.py:24-58@28bf883) on D = max(B, 0):
    // out = D^(1+a) / G(D)^a, each channel times sum D / sum out, then minus density_min into io.
    const double b = st.blur, a = st.mult_usm_amount, us = st.mult_usm_sigma;
    gpu::Buffer* cur = &acc;   // B
    if (b > 0) {   // grain.py:284-285
        blur_.gaussian(acc, *dir_tmp_, width, height, {b, b, b});
        cur = dir_tmp_.get();
    }
    if (tap) tap("grain_pre_usm", *cur);
    GrainUsmPush up{kUsmFinish, uint32_t(width), uint32_t(height), 0.0f, 1e-6f,   // eps: diffusion.py:24
                    {float(st.density_min[0]), float(st.density_min[1]), float(st.density_min[2])}};
    const auto usm = [&](uint32_t mode, gpu::Buffer& src, gpu::Buffer& aux, gpu::Buffer& dst) {
        up.mode = mode;
        gpu::Buffer* bufs[] = {&src, &aux, &dst, &usm_sums_};
        grain_usm_kernel_.dispatch(bufs, &up, groups(width), groups(height));
    };
    if (a > 0 && us > 0) {   // grain.py:286-287
        up.amount = float(a);
        gpu::Buffer& g = cur == &acc ? *dir_tmp_ : acc;   // free: B is in cur
        usm(kUsmClamp, *cur, *cur, *cur);                 // D, in place
        blur_.gaussian(*cur, g, width, height, {us, us, us});
        usm(kUsmPower, *cur, g, io);                      // out
        const SumPush pass1{uint32_t(width) * uint32_t(height), 3, 0};   // sum D, sum out (diffusion.py:49-53)
        gpu::Buffer* s1[] = {cur, &io, &usm_partial_};
        sum_reduce_kernel_.dispatch(s1, &pass1, kMaxGroups);
        const SumPush pass2{kMaxGroups, 6, 3};
        gpu::Buffer* s2[] = {&usm_partial_, &usm_partial_, &usm_sums_};
        sum_reduce_kernel_.dispatch(s2, &pass2, 1);
        if (tap) {   // out times the scale, before the floor: FINISH with dmin 0 into the free buffer
            const GrainUsmPush keep = up;
            for (float& v : up.dmin) v = 0;
            usm(kUsmFinish, io, io, g);
            up = keep;
            tap("grain_usm", g);
        }
        usm(kUsmFinish, io, io, io);   // grain.py:288
    } else {   // no unsharp mask: scale 1
        if (tap) tap("grain_usm", *cur);
        usm(kUsmFinish, *cur, *cur, io);
    }
}

void Pipeline::print_expose(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double px, const TapFn& tap) {
    gpu::ProfileScope stage_(ctx_, "print_expose");
    PrintExposePush push{};
    for (int c = 0; c < 3; ++c) push.preflash[c] = float(print_.preflash[c]);
    push.f_mid = float(print_.f_mid);
    push.print_exposure = float(digested_.s.print_exposure);
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.film_lo = uint32_t(print_.film_lo);
    push.film_hi = uint32_t(print_.film_hi);
    gpu::Buffer* bufs[] = {&in, &out, print_expose_tab_.buf.get()};
    print_expose_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    if (tap) tap("raw_print", out);
    // runtime/stages/printing.py:56-61: enlarger mist at the film-plane pixel size, then log10
    {
        gpu::ProfileScope sc_(ctx_, "mist");
        // slot 1, the enlarger mist; a BW print's raw is one channel upstream: lane 0's kernel
        mist(out, width, height, digested_.spatial.enlarger_mist, px, 1, is_bw(digested_.print));
    }
    if (tap) tap("raw_print_mist", out);
    to_log(out, out, width, height, 1.0);
}

void Pipeline::print_develop(gpu::Buffer& in, gpu::Buffer& out, int width, int height) {
    gpu::ProfileScope stage_(ctx_, "print_develop");
    PrintDevelopPush push{uint32_t(width), uint32_t(height)};
    gpu::Buffer* bufs[] = {&in, &out, print_develop_tab_.buf.get()};
    print_develop_kernel_.dispatch(bufs, &push, groups(width), groups(height));
}

void Pipeline::scan(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const TapFn& tap,
                    const StochasticInjection* inject) {
    gpu::ProfileScope stage_(ctx_, "scan");
    const ScanAPush pa{uint32_t(width), uint32_t(height), uint32_t(scan_.lo), uint32_t(scan_.hi)};
    gpu::Buffer* bufs[] = {&in, &out, scan_tab_.buf.get()};
    scan_a_kernel_.dispatch(bufs, &pa, groups(width), groups(height));   // out = xyz
    if (tap) tap("xyz_pre_glare", out);
    const StochasticDigest& st = digested_.stochastic;
    if (st.glare_active && st.glare_percent > 0 && !digested_.s.scan_film) {
        gpu::ProfileScope sc_(ctx_, "glare");
        glare(out, width, height, inject);
    }
    if (tap) tap("xyz_glare", out);
    ScanBPush pb{};
    put_rows(pb.m, scan_.m_scan);
    const InvertConstants& inv = scan_.invert;
    for (int c = 0; c < 3; ++c) {
        pb.base[c] = float(inv.base[c]);
        pb.k[c] = float(inv.k[c]);
        pb.g[c] = float(inv.g[c]);
        pb.tmin[c] = float(inv.tmin[c]);
    }
    pb.invert = inv.on ? 1u : 0u;
    pb.width = uint32_t(width);
    pb.height = uint32_t(height);
    gpu::Buffer* bufs_b[] = {&out, &out};
    scan_b_kernel_.dispatch(bufs_b, &pb, groups(width), groups(height));
}

void Pipeline::glare(gpu::Buffer& xyz, int width, int height, const StochasticInjection* inject) {
    const StochasticDigest& st = digested_.stochastic;
    // fast_lognormal_from_mean_std(m = percent, s = roughness m): sigma^2 = ln(1 + s^2/m^2), mu = ln m - sigma^2/2
    const double m = st.glare_percent, ratio = st.glare_roughness;
    const double s2 = std::log(1.0 + ratio * ratio);
    GlarePush push{};
    for (int c = 0; c < 3; ++c) push.illum[c] = float(scan_.illuminant_xyz[c]);
    push.mu = float(std::log(m) - s2 / 2.0);
    push.sigma = float(std::sqrt(s2));
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.seed = st.seed;
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    grow(ctx_, dir_tmp_, bytes);   // the field; develop is over, the buffer is free
    std::unique_ptr<gpu::Buffer> field;   // injected L, one float per pixel
    if (inject && !inject->glare_field.empty()) {
        const size_t n = size_t(width) * size_t(height);
        if (inject->glare_field.size() != n) throw std::invalid_argument("glare_field: need width*height values");
        gpu::Buffer stage(ctx_, n * sizeof(float));
        std::memcpy(stage.data(), inject->glare_field.data(), n * sizeof(float));
        field = to_device(ctx_, stage);
        push.inject = 1;
    }
    gpu::Buffer* inj = field ? field.get() : dir_tmp_.get();   // not read without injection
    gpu::Buffer* bufs[] = {&xyz, dir_tmp_.get(), inj};
    push.mode = 0;
    glare_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    const double b = st.glare_blur;
    if (b > 0) {   // glare.py: fast_gaussian_filter(field, blur); blur 0 leaves the field as it is
        grow(ctx_, dir_tmp2_, bytes);
        blur_.gaussian(*dir_tmp_, *dir_tmp2_, width, height, {b, 0, 0});
        bufs[1] = dir_tmp2_.get();
    }
    push.mode = 1;
    glare_kernel_.dispatch(bufs, &push, groups(width), groups(height));
}

void Pipeline::compress(gpu::Buffer& in, gpu::Buffer& out, int width, int height) {
    gpu::ProfileScope stage_(ctx_, "compress");
    CompressPush push{uint32_t(width), uint32_t(height)};
    const bool classic = gamut_ == OutputGamut::Cam16Classic;
    gpu::Buffer* bufs[] = {&in, &out, (classic ? compress_cam16_tab_ : compress_oklch_tab_).buf.get()};
    (classic ? compress_cam16_kernel_ : compress_oklch_kernel_).dispatch(bufs, &push, groups(width), groups(height));
}

void Pipeline::encode(gpu::Buffer& in, gpu::Buffer& out, int width, int height, double k, const TapFn& tap,
                      const StepFn& step, bool masks, gpu::Buffer* kx) {
    gpu::ProfileScope stage_(ctx_, "encode");
    // Scanner lens blur, then unsharp mask (runtime/stages/scanning.py:123-139, research B.8), both in pixels: of the
    // full-size photo, so a preview k times smaller uses sigma / k (P5-R6; k = 1 at full size).
    // The effects leave their result in `in` (which the caller does not need any more); `out` is scratch.
    const SpatialDigest& sp = digested_.spatial;
    const auto sub = [&](const char* name, gpu::Buffer& buf) {
        if (tap) tap(name, buf);
    };
    gpu::Buffer* cur = &in;
    if (sp.scanner_lens_blur > 0) {
        const double s = sp.scanner_lens_blur / k;
        gpu::ProfileScope sc_(ctx_, "scanner_blur");
        blur_.gaussian(in, out, width, height, {s, s, s});
        cur = &out;
    }
    sub("rgb_scan_blur", *cur);
    if (sp.unsharp_sigma > 0 && sp.unsharp_amount > 0) {
        gpu::Buffer& other = cur == &in ? out : in;
        const double s = sp.unsharp_sigma / k, a = sp.unsharp_amount;
        gpu::ProfileScope sc_(ctx_, "unsharp");
        blur_.gaussian(*cur, other, width, height, {s, s, s});
        // u + a (u - G(u)) = (1 + a) u - a G(u); no clipping, the result goes negative next to lights
        blur_.axpby(*cur, other, in, width, height, {1 + a, 1 + a, 1 + a}, {-a, -a, -a});
        cur = &in;
    }
    sub("rgb_unsharp", *cur);
    if (cur != &in) gpu::copy_buffer(ctx_, *cur, in, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));

    EncodePush push{};
    put_rows(push.m, scan_.m_out_to_out);
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    switch (scan_.oetf) {   // encode.comp's curve ids (P10-R23)
        case TransferFunction::sRGB: push.tf = 0; break;
        case TransferFunction::AdobeRGB: push.tf = 1; break;
        case TransferFunction::ProPhotoRGB: push.tf = 2; break;
    }
    gpu::Buffer* bufs[] = {&in, &out};
    encode_kernel_.dispatch(bufs, &push, groups(width), groups(height));
    if (step) step("encode");
    if (!digested_.s.edit.pointwise_identity()) {
        // The edit layer's pointwise pass in place on the encoded values, before the Tone Curve (P12-R3)
        sub("rgb_pre_edit", out);
        {
            gpu::ProfileScope sc_(ctx_, "edit_layer");
            const EditLayerPush ep{uint32_t(width), uint32_t(height)};
            gpu::Buffer* eb[] = {&out, edit_tab_.buf.get()};
            edit_layer_kernel_.dispatch(eb, &ep, groups(width), groups(height));
        }
        if (step) step("edit_layer");
    }
    if (!digested_.s.edit.detail_identity() && std::max(width, height) >= 8) {
        // Texture and Clarity, after the pointwise pass (P12-R6); `in` is free now and holds the blurred copy
        sub("rgb_pre_detail", out);
        edit_detail(out, in, width, height, digested_.s.edit);
        if (step) step("edit_detail");
    }
    if (!digested_.s.tone_curve.identity()) {
        // The Tone Curve in place on the encoded values (P11-R4)
        sub("rgb_pre_tone", out);
        {
            gpu::ProfileScope sc_(ctx_, "tone_curve");
            const ToneCurvePush tp{uint32_t(width), uint32_t(height)};
            gpu::Buffer* tb[] = {&out, tone_curve_tab_.buf.get()};
            tone_curve_kernel_.dispatch(tb, &tp, groups(width), groups(height));
        }
        if (step) step("tone_curve");
    }
    if (kx) gpu::copy_buffer(ctx_, out, *kx, VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float));   // plan 24 task 14
    finish(out, in, width, height, step, masks);
}

void Pipeline::finish(gpu::Buffer& out, gpu::Buffer& in, int width, int height, const StepFn& step, bool masks) {
    if (masks) {   // P24-R5: after the Tone Curve; `in` is free now and holds each mask's adjusted copy
        apply_masks(out, in, width, height);
        if (step) step("masks");
    }
}

void Pipeline::edit_detail(gpu::Buffer& io, gpu::Buffer& blurred, int width, int height, const EditLayer& e) {
    gpu::ProfileScope sc_(ctx_, "edit_detail");
    EditDetailPush push{uint32_t(width), uint32_t(height), 0, 0.f};
    gpu::Buffer* bufs[] = {&io, &blurred};
    const auto run = [&] { edit_detail_kernel_.dispatch(bufs, &push, groups(width), groups(height)); };
    if (e.pointwise_identity()) run();   // NaN -> 0 and [0, 1] before the blur, as the pointwise pass's end leaves it
    const auto step = [&](double sigma, double amount, uint32_t mode) {
        blur_.gaussian(io, blurred, width, height, {sigma, sigma, sigma});
        push.mode = mode;
        push.amount = float(amount);
        run();
    };
    if (e.texture != 0) step(texture_sigma(width, height), e.texture / 100, 1);
    if (e.clarity != 0) step(clarity_sigma(width, height), e.clarity / 100 * 0.8, 2);
}

void Pipeline::fold_mask(const Mask& mk, gpu::Buffer& m, int width, int height) {
    std::map<int, gpu::Buffer*> planes;   // this mask's brush parts; plane() never frees: the references hold until trim_to_cap() below
    for (const MaskPart& p : mk.parts)
        if (p.kind == PartKind::brush) planes[p.id] = &const_cast<gpu::Buffer&>(mask_planes_->plane(p, mask_uw_, mask_uh_));
    if (!mask_part_kernel_)
        mask_part_kernel_ = std::make_unique<gpu::Kernel>(ctx_, gpu::shader_path("mask_part"), 2, uint32_t(sizeof(MaskPartPush)));
    const double aspect = double(mask_uw_) / mask_uh_;   // S's; metric = S x (W / L, H / L)
    const double kx = aspect >= 1 ? 1 : aspect, ky = aspect >= 1 ? 1 / aspect : 1;
    const std::array<int, 2> psz = MaskPlanes::plane_size(mask_uw_, mask_uh_);
    MaskPartPush pp{};
    put_rows(pp.f, mask_frame_);
    pp.width = uint32_t(width);
    pp.height = uint32_t(height);
    pp.k[0] = float(kx);
    pp.k[1] = float(ky);
    gpu::ProfileScope sc_(ctx_, "mask_part");
    const auto run = [&](gpu::Buffer& plane) {
        gpu::Buffer* b[] = {&m, &plane};   // a part that is not a brush binds m again: not read
        mask_part_kernel_->dispatch(b, &pp, groups(width), groups(height));
    };
    pp.first = 1;
    if (mk.parts.empty()) {   // a viewed mask without parts: m = 0
        pp.kind = kMaskPartNone;
        pp.join = uint32_t(Join::add);
        pp.invert = 0;
        run(m);
    }
    for (const MaskPart& p : mk.parts) {
        pp.kind = uint32_t(p.kind);
        pp.join = uint32_t(p.join);
        pp.invert = p.invert ? 1 : 0;
        std::fill(std::begin(pp.q), std::end(pp.q), 0.f);
        gpu::Buffer* plane = &m;
        if (p.kind == PartKind::brush) {
            plane = planes.at(p.id);
            pp.pw = uint32_t(psz[0]);
            pp.ph = uint32_t(psz[1]);
        } else if (p.kind == PartKind::linear) {
            const double ax = p.a[0] * kx, ay = p.a[1] * ky, dx = p.b[0] * kx - ax, dy = p.b[1] * ky - ay;
            const float q[] = {float(ax), float(ay), float(dx), float(dy), float(dx * dx + dy * dy)};
            std::copy(std::begin(q), std::end(q), pp.q);
        } else {
            const double a = p.angle * std::numbers::pi / 180;
            const float q[] = {float(p.centre[0] * kx), float(p.centre[1] * ky), float(std::cos(a)), float(std::sin(a)),
                               float(1 / std::max(p.rx, 1e-9)), float(1 / std::max(p.ry, 1e-9)), float(std::clamp(p.feather, 0.0, 1.0))};
            std::copy(std::begin(q), std::end(q), pp.q);
        }
        run(*plane);
        pp.first = 0;
    }
    // 8 masks of 16 parts stamped all at once are 2.7 GB (owner's 6 GB line): a mask at a time, never more than the cap after each
    if (mask_planes_) mask_planes_->trim_to_cap();
}

void Pipeline::moire_pass(gpu::Buffer& x, int width, int height, double k, gpu::Buffer& c, gpu::Buffer& g, const TapFn& tap) {
    gpu::ProfileScope sc_(ctx_, "scene_moire");
    k1_key_.reset();   // every caller's g is k1_ (as the sharpening's s2); K2 is not touched
    const VkDeviceSize px = VkDeviceSize(width) * VkDeviceSize(height);
    grow(ctx_, mask_m_, px * sizeof(float));
    ScenePush push{};
    for (int i = 0; i < 3; ++i) push.y_row[i] = float(baked_.aces.rgb_to_xyz.m[1][i]);   // the scene stage's luma (Defringe's)
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    for (const Mask& mk : digested_.s.masks) {
        if (!moire_runs(mk, k)) continue;
        fold_mask(mk, *mask_m_, width, height);
        if (tap) {   // the sub-tap moire_m: m in the front of a picture buffer (c: free until SPLIT)
            gpu::copy_buffer(ctx_, *mask_m_, c, px * sizeof(float));
            tap("moire_m", c);
        }
        push.mode = kMoireSplit;
        gpu::Buffer* sb[] = {&x, &x, &x, &c};
        scene_kernel_.dispatch(sb, &push, groups(width), groups(height));
        const double sigma = moire_sigma(mk.moire, k);
        blur_.gaussian(c, g, width, height, {sigma, sigma, sigma});
        push.mode = kMoireBlend;
        push.eps = float(mk.amount / 100);
        gpu::Buffer* bb[] = {&x, &g, mask_m_.get(), &x};
        scene_kernel_.dispatch(bb, &push, groups(width), groups(height));
    }
}

void Pipeline::mask_ev_pass(gpu::Buffer& x, int width, int height) {
    gpu::ProfileScope sc_(ctx_, "scene_mask_ev");
    grow(ctx_, mask_m_, VkDeviceSize(width) * VkDeviceSize(height) * sizeof(float));
    ScenePush push{};
    push.width = uint32_t(width);
    push.height = uint32_t(height);
    push.mode = kMaskEv;
    for (const Mask& mk : digested_.s.masks) {
        if (!mask_ev_runs(mk)) continue;
        fold_mask(mk, *mask_m_, width, height);
        push.eps = float(mk.exposure_ev * mk.amount / 100);
        gpu::Buffer* b[] = {&x, &x, mask_m_.get(), &x};   // binding 1 unused
        scene_kernel_.dispatch(b, &push, groups(width), groups(height));
    }
}

void Pipeline::apply_masks(gpu::Buffer& out, gpu::Buffer& tmp, int width, int height) {
    const RenderSettings& s = digested_.s;
    if (!mask_blend_kernel_)
        mask_blend_kernel_ = std::make_unique<gpu::Kernel>(ctx_, gpu::shader_path("mask_blend"), 3, uint32_t(sizeof(MaskBlendPush)));
    const VkDeviceSize px = VkDeviceSize(width) * VkDeviceSize(height), rgb = px * 3 * sizeof(float);
    // KP (mask speed T3), drag frames with a film only (as KX, whose picture `out` is here): start = the masks already in KP,
    // keep = the first mask that changed since the last drag frame (the picture before it is kept for the next one)
    const bool drag = lite_frame_ && s.has_film();
    size_t start = 0, keep = 0;
    if (drag) {
        keep = size_t(std::ranges::mismatch(drag_masks_, s.masks).in2 - s.masks.begin());
        // a viewed mask's m is made in the loop: KP must end before it
        const auto viewed = std::ranges::find(s.masks, mask_view_id_, &Mask::id);
        if (kp_key_ && kp_key_->frame == mask_frame_ && kp_key_->uw == mask_uw_ && kp_key_->uh == mask_uh_ &&
            kp_key_->before.size() <= size_t(viewed - s.masks.begin()) &&
            std::equal(kp_key_->before.begin(), kp_key_->before.end(), s.masks.begin())) {
            gpu::ProfileScope sc_(ctx_, "kp");
            start = kp_key_->before.size();
            gpu::copy_buffer(ctx_, *kp_, out, rgb);
        }
        drag_masks_ = s.masks;
    }
    for (size_t i = start; i < s.masks.size(); ++i) {
        const Mask& mk = s.masks[i];
        if (drag && i == keep && i > start) {
            uint64_t usage = 0, budget = 0;
            if ((kp_ && kp_->size() >= rgb) || !ctx_.memory_budget(usage, budget) || usage + rgb + kGpuHeadroom <= budget) {
                grow(ctx_, kp_, rgb);
                gpu::copy_buffer(ctx_, out, *kp_, rgb);
                kp_key_ = KpKey{{s.masks.begin(), s.masks.begin() + ptrdiff_t(i)}, mask_frame_, mask_uw_, mask_uh_};
            }
        }
        if (!mask_runs(mk, mask_view_id_)) continue;   // a skipped mask stamps and holds no plane
        const bool view = mk.id == mask_view_id_, blend = mask_blends(mk);
        std::unique_ptr<gpu::Buffer>& mb = view ? mask_view_ : mask_m_;
        grow(ctx_, mb, px * sizeof(float));
        gpu::Buffer& m = *mb;
        fold_mask(mk, m, width, height);
        if (view) mask_view_ready_ = true;
        if (!blend) continue;
        {   // tmp = out with the mask's adjustments: the global passes' kernels with the mask's tables
            gpu::ProfileScope sc_(ctx_, "mask_edit");
            gpu::copy_buffer(ctx_, out, tmp, rgb);
            if (!mk.edit.pointwise_identity()) {
                const EditLayerPush ep{uint32_t(width), uint32_t(height)};
                gpu::Buffer* eb[] = {&tmp, mask_tabs_[i].edit.buf.get()};
                edit_layer_kernel_.dispatch(eb, &ep, groups(width), groups(height));
            }
            if (!mk.edit.detail_identity() && std::max(width, height) >= 8) {
                grow(ctx_, dir_tmp_, rgb);   // B7: the blur target (film None may have none; record frees it there without masks)
                edit_detail(tmp, *dir_tmp_, width, height, mk.edit);
            }
            if (!mk.tone_curve.identity()) {
                const ToneCurvePush tp{uint32_t(width), uint32_t(height)};
                gpu::Buffer* tb[] = {&tmp, mask_tabs_[i].curve.buf.get()};
                tone_curve_kernel_.dispatch(tb, &tp, groups(width), groups(height));
            }
        }
        {
            gpu::ProfileScope sc_(ctx_, "mask_blend");
            const MaskBlendPush bp{uint32_t(width), uint32_t(height), float(mk.amount / 100)};
            gpu::Buffer* b[] = {&out, &tmp, &m};
            mask_blend_kernel_->dispatch(b, &bp, groups(width), groups(height));
        }
    }
}

}  // namespace otaru
