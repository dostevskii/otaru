#pragma once
#include "engine/fft.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/settings.hpp"

#include <memory>
#include <vector>

namespace otaru {

// P23b-R10: Device memory left free beside a mist's new buffers for the desktop's composition, the driver and Qt (an
// estimate; plan 23b task 4 may change the value). Plan 31 (R9): the least beside an export run's pipeline too.
inline constexpr uint64_t kGpuHeadroom = uint64_t(512) << 20;

// spektrafilm's diffusion filter ("mist", research B.3) for a width x height image at pixel_size_um, CPU double in
// spektrafilm's order: p_s from the strength table, R = ceil(max(8 lambda_bloom,max px, 5)) capped at
// max(min(H, W) / 2 - 1, 1), the per-channel PSF on the (2R+1)^2 square, each channel normalised to sum 1 there.
// The (2R+1)^2 evaluations and the row sums run on std::threads; every addition keeps the serial order (bit-identical k).
// Throws std::runtime_error for an unknown family. one_lane: every lane gets lane 0's (R) halo warmth, so the three
// lanes are the same kernel: a BW (1-channel) image upstream is convolved with channel 0's PSF only
// (diffusion.py:726-729@28bf883), repeated here in OTARU's three BW lanes (P13-R2).
struct MistKernel {
    int radius = 0;          // 0: filter off (inactive, strength <= 0, spatial_scale <= 0 or p_s <= 0)
    double p_s = 0;
    std::vector<double> k;   // (2R+1)^2 x 3, row-major [i][j][c], each channel normalised to sum 1 on the square
};
MistKernel mist_kernel(const MistSettings& m, double pixel_size_um, int width, int height, bool one_lane = false);

// The bytes a full-size Mist::apply takes, without making the kernel: the FFT's buffers (grid, band and scratch, below), the spectra, and
// the kernel's upload while they are built. line_max: Mist::line_max(). Zeros: off
struct MistBytes {
    uint64_t grid = 0, spectra = 0, kernel = 0;
    bool in_system = false;   // on_card()'s: some spectra are in system memory
};
MistBytes mist_bytes(const MistSettings& m, double pixel_size_um, int width, int height, int line_max = Fft2d::kLineMax);

// out = (1 - p_s) img + p_s (K * reflect-padded img) in place on an H*W*3 float32 Device buffer (research B.3, C.5,
// G.3, P5-R9) by an ny x nx = fft_size(H + 2R) x fft_size(W + 2R) complex FFT, used twice. First Z = R + iG; mist_mul.comp
// splits its spectrum by symmetry (X_R = (Z[k] + conj(Z[-k])) / 2, X_G = (Z[k] - conj(Z[-k])) / (2i)) into
// Y = K_R X_R + i K_G X_G in place (k and -k by one invocation); mist_blend.comp takes the blurs Re Y, Im Y into R and G.
// Then B the same way, multiplied by K_B, its blur Re B into B (the pad reads B, which the first blend left as it was).
// one_lane (a BW image): one pass, R alone times K_B (= K_R), blended into R, G and B: equal lanes.
// The whole ny x nx grid is never in memory: the rows the padding adds are copies of the image's rows (or 0), so their
// FFTs along x are too, and of the result only the image's rows are read. The grid is H rows of nx (the image padded
// along x, mist_pad.comp). FFTs along x in place; then for a band of columns at a time (Fft2d::kBand bytes, kx and
// -kx in the same one) mist_cols.comp pads them along y as rows of ny in band_, FFTs along y, mist_mul.comp, inverse
// FFTs along y, mist_cols.comp puts the image's rows back into the grid; then inverse FFTs along x and the blend. The
// same operations on the same values as on the whole grid, so the same bits.
// The kernel spectra are real and even (the PSF is even on both axes), so one quadrant holds them (P23b-R2):
// Q = (nx/2 + 1) x (ny/2 + 1) float32 per channel, channel c at c * Q, frequency (ky, kx) with kx <= nx/2, ky <= ny/2 at
// kx * (ny/2 + 1) + ky; mist_mul.comp reads (ky, kx) at (min(ky, ny - ky), min(kx, nx - kx)). They are built (mist_kernel,
// the kernel wrapped around the origin, a forward FFT the same way, of its rows 0 .. R, mist_real.comp) only when (m, pixel_size_um, width, height)
// matches no cached entry of either slot (one entry serves both slots when their keys are the same). The cache is kept
// per slot (P8-R31, A): besides the entry it uses now, a slot keeps at most one older entry, and that only while the two
// hold at most 128 MiB together (preview-sized ones; two full-size spectra of one slot, up to 0.55 GB at 33 MP, never
// sit side by side, while the camera's and the enlarger's both stay). An apply with inactive settings frees its slot's
// entries. A build throws std::runtime_error when a channel's largest imaginary part (over kx <= nx/2) exceeds 1e-5
// of its largest real part. The grid, the band and the FFT's scratch are owned and grow-only by bytes (Memory::Device)
// until release_grid() frees them (P23b-R3), so a call with cached settings and size allocates nothing after one that left
// them. A full-size apply (scale 1) ends with ctx.flush(): each mist of a full render is its own submit (P23b-R4, well
// inside the driver's 2 s timeout); a drag frame (scale > 1) does not flush.
// GPU memory budget (P23b-R10): before an apply allocates new Device buffers (spectra, grid, band, FFT scratch; an apply that
// reuses what it holds asks nothing) it needs usage + need + 512 MiB <= budget (Context::memory_budget; without
// VK_EXT_memory_budget it allocates as before). Short: every cached entry of another key is freed (either slot's) and
// usage lowered by their bytes (our count), then asked again; still short: gpu::GpuMemoryShort, with nothing allocated
// and buf untouched.
class Mist {
public:
    explicit Mist(gpu::Context& ctx);   // ctx must outlive the Mist
    // slot: the cache slot of the caller, 0 the camera mist, 1 the enlarger mist (P8-R31). Inactive settings (radius 0)
    // change no pixel and free the slot's spectra. Throws std::invalid_argument for width or height <= 0, a buffer
    // smaller than H*W*3 floats or a slot other than 0 and 1, std::runtime_error for an unknown family,
    // gpu::GpuMemoryShort when the budget is short (above). one_lane: as
    // mist_kernel's (a BW image), part of the cache key.
    // scale (plan 23, P23-R2: drag frames, kMistDragScale): s > 1 computes the blur on a picture s times smaller,
    // w2 = ceil(W / s) x h2 = ceil(H / s) at pixel_size_um * max(W, H) / max(w2, h2): mist_pad.comp averages each s x s block
    // (the valid pixels of an edge block), the kernel and its spectra are those of the small picture (their own cache entry,
    // kept beside the full-size one by the rule above), and mist_blend.comp reads the blur bilinearly at the full pixel's
    // centre ((x + 0.5) / s - 0.5, clamped to the small picture); the (1 - p_s) img term stays full size. s == 1 is the exact
    // filter above, the same commands and bits. std::invalid_argument for scale < 1.
    // lean (plan 31 task 8, the caller's word that the card is short; scale 1): the spectra, this one's and every cached one over 128 MiB,
    // are in system memory, where the same shaders read and write them (the same bits), and each pass is its own submit. When the PC has no
    // room for them (Context::host_room, or the allocation fails) they stay on the card. Without lean an entry left there comes back to the card.
    void apply(gpu::Buffer& buf, int width, int height, const MistSettings& m, double pixel_size_um, int slot = 0,
               bool one_lane = false, int scale = 1, bool lean = false);
    // apply's spectra and grid for this picture size, without a picture: the next apply with the same arguments builds none.
    void warm(const MistSettings& m, int width, int height, double pixel_size_um, int slot, bool one_lane, int scale) {
        run(nullptr, width, height, m, pixel_size_um, slot, one_lane, scale, false);
    }
    // Frees the grid, the band and the FFT's scratch (P23b-R3; the spectra cache and the twiddle tables stay); the next
    // apply allocates them again.
    void release_grid();
    MistBytes on_card() const;   // what it holds there now, every cached spectrum
    int line_max() const { return fft_.line_max(); }

private:
    struct Spectra {   // a cache entry
        MistSettings m;
        double px;
        int width, height, radius, nx, ny;
        bool one_lane;
        double p_s;
        unsigned holders;                 // bit s: slot s holds it
        std::unique_ptr<gpu::Buffer> k;   // K_R, K_G, K_B: 3 x (nx/2 + 1) x (ny/2 + 1) float32 (a quadrant, transposed)
    };
    // The slot's entries other than `now` lose the slot, but for the most recent one whose bytes and now_bytes fit
    // kMistKeepTwo when keep_older; an entry no slot holds any more is freed.
    void trim(unsigned bit, const Spectra* now, VkDeviceSize now_bytes, bool keep_older);
    // spec: a Host Buffer for the spectra (lean), null: on the card
    void build(const MistKernel& k, const MistSettings& m, double px, int width, int height, bool one_lane, unsigned bit, std::unique_ptr<gpu::Buffer> spec);
    void place(Spectra& e, std::unique_ptr<gpu::Buffer> to);   // e's spectra copied there, then the old ones freed
    void run(gpu::Buffer* buf, int width, int height, const MistSettings& m, double px, int slot, bool one_lane, int scale,
             bool lean);   // apply; buf null: warm
    void reserve_grid(int nx, int ny, int height, int radius);   // grid_, band_ and the FFT's scratch, grown to this size
    gpu::Context& ctx_;
    Fft2d fft_;
    gpu::Kernel pad_, cols_, real_, mul_, blend_;
    std::vector<Spectra> cache_;                // most recently used first
    // The image's rows of nx complex64: Z = R + iG, then B (in build a kernel channel's rows 0 .. R); columns of it as
    // rows of ny. Null after release_grid()
    std::unique_ptr<gpu::Buffer> grid_, band_;
};

}  // namespace otaru
