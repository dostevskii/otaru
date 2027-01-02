#include "engine/mist.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace otaru {

namespace {

// model/diffusion.py:185-258 (_DIFFUSION_FILTER_SHAPES, _DIFFUSION_FAMILY_TOTAL_GAIN). Every group has n >= 2 and
// spread > 1, so _expand_group's single-component branch never applies.
struct Group {
    double lambda_um, spread;
    int n;
    double alpha;   // bloom only
};
struct Family {
    const char* name;
    Group core, halo, bloom;
    double w_c, w_h, w_b, warmth_base, gain;
};
constexpr Family kFamilies[] = {
    {"glimmerglass", {10, 1.5, 2, 0}, {50, 2.0, 3, 0}, {260, 2.5, 4, 3.2}, 0.60, 0.30, 0.10, 0.0, 0.65},
    {"black_pro_mist", {16, 1.5, 2, 0}, {95, 2.0, 3, 0}, {380, 2.5, 4, 3.5}, 0.40, 0.47, 0.13, 0.65, 0.75},
    {"pro_mist", {14, 1.5, 2, 0}, {150, 2.0, 3, 0}, {650, 2.5, 4, 2.9}, 0.28, 0.42, 0.30, 0.40, 1.05},
    {"cinebloom", {20, 1.5, 2, 0}, {200, 2.0, 3, 0}, {1000, 2.5, 4, 2.5}, 0.22, 0.30, 0.48, 0.85, 1.00},
};
constexpr int kMaxN = 4;
constexpr double kWarmthAxis[3] = {1.30, 0.15, -1.45};   // _HALO_CHANNEL_WARMTH_AXIS

// _strength_to_scatter (267-288): np.interp of log2(strength) on log2 of 1/8 .. 2 (exactly -3 .. 1), times the gain.
double strength_to_scatter(double strength, double gain) {
    if (strength <= 0) return 0;
    static constexpr double xp[5] = {-3, -2, -1, 0, 1}, fp[5] = {0.10, 0.20, 0.35, 0.55, 0.75};
    const double x = std::log2(std::max(strength, 1e-6));
    double t = fp[4];
    if (x < xp[0]) t = fp[0];
    else if (x < xp[4]) {
        int j = 0;
        while (x >= xp[j + 1]) ++j;
        t = x == xp[j] ? fp[j] : (fp[j + 1] - fp[j]) / (xp[j + 1] - xp[j]) * (x - xp[j]) + fp[j];
    }
    return std::clamp(t * gain, 0.0, 0.99);
}

// _expand_group (291-318): lambdas exp(np.linspace(ln(l / spread), ln(l * spread), n)); weights 1 (core, halo) or
// lambda^(2 - alpha) (bloom), normalised to sum 1.
void expand(const Group& g, bool bloom, double* lam, double* w) {
    const double lo = std::log(g.lambda_um / g.spread), hi = std::log(g.lambda_um * g.spread);
    const double step = (hi - lo) / (g.n - 1);
    double sum = 0;
    for (int k = 0; k < g.n; ++k) {
        lam[k] = std::exp(k == g.n - 1 ? hi : k * step + lo);
        w[k] = bloom ? std::pow(lam[k], 2.0 - g.alpha) : 1.0;
        sum += w[k];
    }
    for (int k = 0; k < g.n; ++k) w[k] /= sum;
}

const Family& family(const std::string& name) {
    for (const Family& f : kFamilies)
        if (name == f.name) return f;
    throw std::runtime_error("unknown mist family '" + name + "'");
}

// One group of exponentials at pixel scale: sum_k w_k exp(-r / l_k) / (2 pi l_k^2) as _radial_components (470-489).
struct Exps {
    int n = 0;
    double lam[kMaxN], den[kMaxN];   // l_k px = max(l_k um * scale / px, 1e-6), 2 pi l_k^2
};
Exps exps(const Group& g, const double* lam_um, double scale, double px) {
    Exps e;
    e.n = g.n;
    for (int k = 0; k < g.n; ++k) {
        e.lam[k] = std::max(lam_um[k] * scale / px, 1e-6);
        e.den[k] = 2.0 * std::numbers::pi * (e.lam[k] * e.lam[k]);
    }
    return e;
}

// fn(i) for i in [0, n) on up to hardware_concurrency threads; thread t takes t, t + T, ... (the rows differ in length).
template <class Fn>
void parallel(int n, Fn fn) {
    const int t = std::clamp(int(std::thread::hardware_concurrency()), 1, std::max(n, 1));
    std::vector<std::jthread> pool;   // joined on destruction, also when a thread fails to start
    for (int s = 1; s < t; ++s)
        pool.emplace_back([&fn, n, t, s] {
            for (int i = s; i < n; i += t) fn(i);
        });
    for (int i = 0; i < n; i += t) fn(i);
}

double scatter(const MistSettings& m) {   // p_s; 0: the filter is off (diffusion.py:594-605)
    if (!m.active || m.strength <= 0 || m.spatial_scale <= 0) return 0;
    return std::max(strength_to_scatter(m.strength, family(m.family).gain), 0.0);
}

// 614-618: 8 lambda of the largest bloom component (at least 5), capped by the image
int reach_px(const MistSettings& m, double px, int width, int height) {
    const Family& f = family(m.family);
    const double reach = std::ceil(std::max(8.0 * (f.bloom.lambda_um * f.bloom.spread * m.spatial_scale / px), 5.0));
    const int cap = std::max(std::min(height, width) / 2 - 1, 1);
    return reach < cap ? int(reach) : cap;
}

VkDeviceSize spectra_size(int nx, int ny) { return VkDeviceSize(nx / 2 + 1) * VkDeviceSize(ny / 2 + 1) * 3 * sizeof(float); }   // a quadrant

int band_pairs(int nx, int ny) { return std::clamp(Fft2d::band_rows(ny) / 2, 1, nx / 2 + 1); }   // the pairs (kx, -kx) of a band

struct GridBytes {
    VkDeviceSize grid, band, scratch;
};
GridBytes grid_bytes(int nx, int ny, int height, int radius, int line_max) {
    const int rows = std::max(height, radius + 1), band = 2 * band_pairs(nx, ny);   // the image's rows, or the kernel's 0 .. R
    const auto size = [](int w, int h) { return VkDeviceSize(w) * VkDeviceSize(h) * 2 * sizeof(float); };
    return {size(nx, rows), size(ny, band), std::max(Fft2d::lines_scratch(nx, rows, line_max), Fft2d::lines_scratch(ny, band, line_max))};
}

}  // namespace

MistBytes mist_bytes(const MistSettings& m, double px, int width, int height, int line_max) {
    if (scatter(m) == 0) return {};
    const int r = reach_px(m, px, width, height), nx = fft_size(width + 2 * r), ny = fft_size(height + 2 * r);
    const GridBytes g = grid_bytes(nx, ny, height, r, line_max);
    return {g.grid + g.band + g.scratch, spectra_size(nx, ny), uint64_t(2 * r + 1) * uint64_t(2 * r + 1) * 3 * sizeof(float)};
}

MistKernel mist_kernel(const MistSettings& m, double px, int width, int height, bool one_lane) {
    MistKernel out;
    const double p_s = scatter(m);
    if (p_s == 0) return out;
    const Family& f = family(m.family);
    const int r = reach_px(m, px, width, height);

    double cl[kMaxN], cw[kMaxN], hl[kMaxN], hw[kMaxN], bl[kMaxN], bw[kMaxN];
    expand(f.core, false, cl, cw);
    expand(f.halo, false, hl, hw);
    expand(f.bloom, true, bl, bw);
    // _halo_channel_weights (335-380): per-channel halo weights, energy-conserving
    const int nh = f.halo.n;
    const double warmth = std::clamp(f.warmth_base + m.halo_warmth, -1.5, 1.5);
    double g[kMaxN], gw = 0, wsum = 0, hwc[3][kMaxN];
    for (int k = 0; k < nh; ++k) {
        g[k] = k == nh - 1 ? 1.0 : k * (2.0 / (nh - 1)) + -1.0;   // np.linspace(-1, 1, n)
        gw += g[k] * hw[k];
        wsum += hw[k];
    }
    const double avg = gw / wsum;   // np.average(g, weights=w)
    for (int c = 0; c < 3; ++c) {
        double raw[kMaxN], s = 0;
        for (int k = 0; k < nh; ++k) {
            raw[k] = std::max(hw[k] * (1.0 + warmth * kWarmthAxis[one_lane ? 0 : c] * (g[k] - avg)), 0.0);
            s += raw[k];
        }
        for (int k = 0; k < nh; ++k) hwc[c][k] = s > 0.0 ? raw[k] * (wsum / s) : hw[k];
    }
    const double scale = std::max(m.spatial_scale, 1e-6);
    const Exps ce = exps(f.core, cl, scale, px), he = exps(f.halo, hl, scale, px), be = exps(f.bloom, bl, scale, px);

    // diffusion_filter_psf (542-582) on the (2r+1)^2 square: r = sqrt(i^2 + j^2) depends only on (|i|, |j|) up to
    // their order, so each value is computed once and written to its (up to) 8 mirror positions. Each (a, b) owns its
    // positions, so the rows a run on threads.
    const int n = 2 * r + 1;
    out.k.assign(size_t(n) * size_t(n) * 3, 0.0);
    const auto put = [&](int y, int x, const double* v) {
        double* p = &out.k[(size_t(y) * size_t(n) + size_t(x)) * 3];
        p[0] = v[0];
        p[1] = v[1];
        p[2] = v[2];
    };
    parallel(r + 1, [&](int a) {
        for (int b = 0; b <= a; ++b) {
            const double rad = std::sqrt(double(a * a + b * b));
            double core = 0, bloom = 0, e[kMaxN];
            for (int k = 0; k < ce.n; ++k) core += cw[k] * std::exp(-rad / ce.lam[k]) / ce.den[k];
            for (int k = 0; k < be.n; ++k) bloom += bw[k] * std::exp(-rad / be.lam[k]) / be.den[k];
            for (int k = 0; k < he.n; ++k) e[k] = std::exp(-rad / he.lam[k]);
            double v[3];
            for (int c = 0; c < 3; ++c) {
                double halo = 0;
                for (int k = 0; k < he.n; ++k) halo += hwc[c][k] * e[k] / he.den[k];
                v[c] = f.w_c * core + f.w_h * halo + f.w_b * bloom;
            }
            for (int y : {r - a, r + a})
                for (int x : {r - b, r + b}) {
                    put(y, x, v);
                    put(x, y, v);
                }
        }
    });
    // psf[..., c] /= psf[..., c].sum(); row sums keep the rounding near 1e-16. Each row's sum (x ascending) runs on a
    // thread; the rows are added in order (y ascending) on this one, the same additions as one serial loop.
    const size_t row_len = size_t(n) * 3;
    std::vector<double> rows(size_t(n) * 3);   // [y][c]
    parallel(n, [&](int y) {
        const double* p = &out.k[size_t(y) * row_len];
        for (int c = 0; c < 3; ++c) {
            double row = 0;
            for (int x = 0; x < n; ++x) row += p[size_t(x) * 3 + size_t(c)];
            rows[size_t(y) * 3 + size_t(c)] = row;
        }
    });
    double sum[3] = {0, 0, 0};
    for (int y = 0; y < n; ++y)
        for (int c = 0; c < 3; ++c) sum[c] += rows[size_t(y) * 3 + size_t(c)];
    parallel(n, [&](int y) {
        double* p = &out.k[size_t(y) * row_len];
        for (size_t i = 0; i < row_len; ++i) p[i] /= sum[i % 3];
    });
    out.radius = r;
    out.p_s = p_s;
    return out;
}

namespace {

// Push constants (std430) of mist_pad.comp, mist_cols.comp, mist_real.comp, mist_mul.comp, mist_blend.comp.
struct PadPush {
    uint32_t nx, rows, sw, sh, r, c, mode, s;   // s: the image made s times smaller first (P23-R2), 1: as it is
};
static_assert(sizeof(PadPush) == 32);
struct ColsPush {
    uint32_t nx, ny, h, r, first, m, rows, mode;   // mode 0: image columns out, 1: the kernel's, 2: the image's back
};
static_assert(sizeof(ColsPush) == 32);
struct RealPush {
    uint32_t ny, rows, first, q, c;
};
static_assert(sizeof(RealPush) == 20);
struct MulPush {
    uint32_t ny, m, first, q, mode;   // 0: Z = R + iG into Y, 1: B times K_B
};
static_assert(sizeof(MulPush) == 20);
struct BlendPush {
    float keep, add;
    uint32_t width, height, nx, r, mode;   // 0: Re, Im into R, G; 1: Re into B; 2: Re into R, G, B (one lane)
    uint32_t s;                            // the grid is of the s times smaller image (P23-R2), 1: of the image
};
static_assert(sizeof(BlendPush) == 32);

uint32_t groups(int n) { return uint32_t((n + 15) / 16); }   // 16x16 workgroups
uint32_t tiles(int n) { return uint32_t((n + 31) / 32); }    // mist_cols.comp's

// P8-R31: a slot's two cached spectra entries only within this many bytes: a 3000-px preview's CineBloom and
// Glimmerglass hold ~93 MB, two full-size entries of a 12 MP photo ~163 MB and more, of a 33 MP one up to 0.55 GB
// (quadrant spectra, P23b-R5).
constexpr VkDeviceSize kMistKeepTwo = VkDeviceSize(128) << 20;

// Grow-only by bytes; the smaller buffer is freed before allocating.
void reserve(gpu::Context& ctx, std::unique_ptr<gpu::Buffer>& b, VkDeviceSize bytes) {
    if (b && b->size() >= bytes) return;
    b.reset();
    b = std::make_unique<gpu::Buffer>(ctx, bytes, gpu::Memory::Device);
}

}  // namespace

Mist::Mist(gpu::Context& ctx)
    : ctx_(ctx), fft_(ctx), pad_(ctx, gpu::shader_path("mist_pad"), 2, sizeof(PadPush)),
      cols_(ctx, gpu::shader_path("mist_cols"), 2, sizeof(ColsPush)),
      real_(ctx, gpu::shader_path("mist_real"), 3, sizeof(RealPush)),
      mul_(ctx, gpu::shader_path("mist_mul"), 2, sizeof(MulPush)),
      blend_(ctx, gpu::shader_path("mist_blend"), 2, sizeof(BlendPush)) {}

void Mist::trim(unsigned bit, const Spectra* now, VkDeviceSize now_bytes, bool keep_older) {
    for (Spectra& e : cache_) {
        if (&e == now || !(e.holders & bit)) continue;
        if (keep_older && e.k->size() + now_bytes <= kMistKeepTwo) keep_older = false;   // the one older entry kept
        else e.holders &= ~bit;
    }
    std::erase_if(cache_, [](const Spectra& e) { return e.holders == 0; });
}

void Mist::reserve_grid(int nx, int ny, int height, int radius) {
    const GridBytes g = grid_bytes(nx, ny, height, radius, fft_.line_max());
    reserve(ctx_, grid_, g.grid);
    reserve(ctx_, band_, g.band);
    fft_.reserve_scratch(g.scratch);
}

// The kernel spectra of k into a new most-recent cache entry of the slot `bit`, grid_ as the FFT grid; the slot's other
// entries are trimmed first, before the new one is allocated. Flushes before the kernel upload (when commands are
// pending) and for the check's readback.
void Mist::build(const MistKernel& k, const MistSettings& m, double px, int width, int height, bool one_lane,
                 unsigned bit, std::unique_ptr<gpu::Buffer> spec) {
    const bool lean = spec != nullptr;
    const int r = k.radius, n = 2 * r + 1;
    const int ny = fft_size(height + 2 * r), nx = fft_size(width + 2 * r);
    const VkDeviceSize bytes = spectra_size(nx, ny);
    trim(bit, nullptr, bytes, true);
    reserve_grid(nx, ny, height, r);
    if (!spec) spec = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    gpu::ProfileScope sc_(ctx_, "fft_kernel");
    const VkDeviceSize kbytes = k.k.size() * sizeof(float), sbytes = 6 * sizeof(uint32_t);
    gpu::Buffer kstage(ctx_, kbytes);
    std::unique_ptr<gpu::Buffer> kdev;   // lean: none, the pad reads the kernel where it is
    gpu::Buffer stats(ctx_, sbytes, gpu::Memory::Device), sstage(ctx_, sbytes);   // max |Re|, max |Im| per channel
    auto* p = static_cast<float*>(kstage.data());
    for (size_t i = 0; i < k.k.size(); ++i) p[i] = float(k.k[i]);
    std::memset(sstage.data(), 0, sbytes);
    if (!lean) {
        kdev = std::make_unique<gpu::Buffer>(ctx_, kbytes, gpu::Memory::Device);
        gpu::copy_buffer(ctx_, kstage, *kdev, kbytes);
    }
    gpu::copy_buffer(ctx_, sstage, stats, sbytes);
    const uint32_t ux = uint32_t(nx), uy = uint32_t(ny), ur = uint32_t(r), q = uint32_t(bytes / (3 * sizeof(float)));
    for (uint32_t c = 0; c < 3; ++c) {
        const PadPush pk{ux, ur + 1, uint32_t(n), uint32_t(n), ur, c, 1, 1};
        gpu::Buffer* bk[] = {lean ? &kstage : kdev.get(), grid_.get()};
        pad_.dispatch(bk, &pk, groups(nx), groups(r + 1));
        fft_.lines(*grid_, nx, r + 1, false);
        for (int first = 0, band = 2 * band_pairs(nx, ny), end = nx / 2 + 1; first < end; first += band) {
            const int rows = std::min(band, end - first);
            const ColsPush pc{ux, uy, ur + 1, ur, uint32_t(first), uint32_t(rows), uint32_t(rows), 1};
            gpu::Buffer* bc[] = {grid_.get(), band_.get()};
            cols_.dispatch(bc, &pc, tiles(rows), tiles(ny));
            fft_.lines(*band_, ny, rows, false);
            const RealPush pr{uy, uint32_t(rows), uint32_t(first), q, c};
            gpu::Buffer* br[] = {band_.get(), spec.get(), &stats};
            real_.dispatch(br, &pr, groups(ny), groups(rows));
        }
    }
    gpu::copy_buffer(ctx_, stats, sstage, sbytes);
    const auto* s = static_cast<const uint32_t*>(sstage.data());
    for (int c = 0; c < 3; ++c) {
        const double re = std::bit_cast<float>(s[2 * c]), im = std::bit_cast<float>(s[2 * c + 1]);
        if (!(im <= 1e-5 * re))
            throw std::runtime_error("Mist: kernel spectrum of channel " + std::to_string(c) + " is not real (max |Im| " +
                                     std::to_string(im) + ", max |Re| " + std::to_string(re) + ")");
    }
    cache_.insert(cache_.begin(), Spectra{m, px, width, height, r, nx, ny, one_lane, k.p_s, bit, std::move(spec)});
}

void Mist::place(Spectra& e, std::unique_ptr<gpu::Buffer> to) {
    gpu::copy_buffer(ctx_, *e.k, *to, e.k->size());
    ctx_.flush();   // ~Buffer would only defer a failed submit; the entry keeps its old spectra unless the copy has run
    e.k = std::move(to);
}

MistBytes Mist::on_card() const {
    MistBytes n{(grid_ ? grid_->size() : 0) + (band_ ? band_->size() : 0) + fft_.scratch_bytes()};
    for (const Spectra& e : cache_)
        if (e.k->memory() == gpu::Memory::Device) n.spectra += e.k->size();
        else n.in_system = true;
    return n;
}

void Mist::apply(gpu::Buffer& buf, int width, int height, const MistSettings& m, double px, int slot, bool one_lane,
                 int scale, bool lean) {
    run(&buf, width, height, m, px, slot, one_lane, scale, lean);
}

void Mist::run(gpu::Buffer* buf, int width, int height, const MistSettings& m, double px, int slot, bool one_lane,
               int scale, bool lean) {
    if (width <= 0 || height <= 0 || (buf && buf->size() < VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float)))
        throw std::invalid_argument("Mist::apply: bad image size or buffer");
    if (slot != 0 && slot != 1) throw std::invalid_argument("Mist::apply: slot must be 0 or 1");
    if (scale < 1) throw std::invalid_argument("Mist::apply: scale must be at least 1");
    const unsigned bit = 1u << slot;
    // the picture the blur is computed on: the image, or s times smaller at the pixel size that keeps the frame (P23-R2)
    const int kw = (width + scale - 1) / scale, kh = (height + scale - 1) / scale;
    const double kpx = scale == 1 ? px : px * std::max(width, height) / std::max(kw, kh);
    const auto same = [&](const Spectra& e) {
        return e.m == m && e.px == kpx && e.width == kw && e.height == kh && e.one_lane == one_lane;
    };
    auto hit = std::find_if(cache_.begin(), cache_.end(), same);
    MistKernel k;
    int nx, ny, radius;
    if (hit != cache_.end()) {
        nx = hit->nx;
        ny = hit->ny;
        radius = hit->radius;
    } else {
        k = mist_kernel(m, kpx, kw, kh, one_lane);
        if (k.radius == 0) {   // inactive: the slot needs no spectra
            trim(bit, nullptr, 0, false);
            return;
        }
        nx = fft_size(kw + 2 * k.radius);
        ny = fft_size(kh + 2 * k.radius);
        radius = k.radius;
    }
    const VkDeviceSize spectra = spectra_size(nx, ny);
    const bool back = !lean && hit != cache_.end() && hit->k->memory() == gpu::Memory::Host;
    std::unique_ptr<gpu::Buffer> spec;   // the new spectra's, when they go in system memory
    if (lean) {   // plan 31 task 8: this apply's spectra and the other slot's, if the PC has the room; the small ones of a drag stay
        const auto moves = [&](const Spectra& e) {   // an old one of this slot alone goes in build()
            return e.k->memory() == gpu::Memory::Device && (same(e) || ((e.holders & ~bit) && e.k->size() > kMistKeepTwo));
        };
        uint64_t bytes = hit == cache_.end() ? spectra : 0;
        for (const Spectra& e : cache_)
            if (moves(e)) bytes += e.k->size();
        lean = bytes == 0 || ctx_.host_room(bytes);
        const auto host = [&](VkDeviceSize n) {   // null: the PC has not the room after all, so the card must do
            std::unique_ptr<gpu::Buffer> b;
            try {
                b = std::make_unique<gpu::Buffer>(ctx_, n, gpu::Memory::Host);
            } catch (const std::runtime_error&) {
                lean = false;
            }
            return b;
        };
        if (lean && hit == cache_.end()) spec = host(spectra);
        for (Spectra& e : cache_)
            if (lean && moves(e))
                if (auto to = host(e.k->size())) place(e, std::move(to));
    }
    // P23b-R10: the new Device bytes, before any is allocated. A smaller grid, band or FFT scratch is freed before the
    // bigger one is allocated (reserve, Fft2d::reserve_scratch) while the driver's usage still holds it, so only the
    // growth counts.
    const GridBytes g = grid_bytes(nx, ny, kh, radius, fft_.line_max());
    const auto grows = [](VkDeviceSize want, VkDeviceSize held) { return want - std::min(want, held); };
    VkDeviceSize need = grows(g.grid, grid_ ? grid_->size() : 0) + grows(g.band, band_ ? band_->size() : 0) +
                        grows(g.scratch, fft_.scratch_bytes());
    if (back || (hit == cache_.end() && !spec)) need += spectra;
    uint64_t usage = 0, budget = 0;
    if (need && ctx_.memory_budget(usage, budget) && usage + need + kGpuHeadroom > budget) {
        // every other key's spectra go (either slot's); our count of the freed bytes, not the driver's (it may lag)
        for (const Spectra& e : cache_)
            if (!same(e) && e.k->memory() == gpu::Memory::Device) usage -= std::min<uint64_t>(usage, e.k->size());
        std::erase_if(cache_, [&](const Spectra& e) { return !same(e); });
        hit = std::find_if(cache_.begin(), cache_.end(), same);
        if (usage + need + kGpuHeadroom > budget)
            throw gpu::GpuMemoryShort("Mist: not enough GPU memory (usage " + std::to_string(usage >> 20) + " MiB + need " +
                                      std::to_string(need >> 20) + " MiB + headroom " +
                                      std::to_string(kGpuHeadroom >> 20) + " MiB > budget " +
                                      std::to_string(budget >> 20) + " MiB)");
    }
    if (hit != cache_.end()) {   // either slot's: the same key is the same spectra
        hit->holders |= bit;
        std::rotate(cache_.begin(), hit, hit + 1);   // most recently used first
        trim(bit, &cache_.front(), cache_.front().k->size(), true);
        if (back) place(cache_.front(), std::make_unique<gpu::Buffer>(ctx_, spectra, gpu::Memory::Device));
    } else {
        build(k, m, kpx, kw, kh, one_lane, bit, std::move(spec));
    }
    const Spectra& e = cache_.front();
    reserve_grid(nx, ny, kh, radius);
    if (!buf) return;
    const uint32_t ux = uint32_t(nx), uy = uint32_t(ny), w = uint32_t(width), h = uint32_t(height), uh = uint32_t(kh),
                   ur = uint32_t(radius), us = uint32_t(scale), q = uint32_t(spectra / (3 * sizeof(float)));
    // pass 0: Z = R + iG (pad mode 2 from channel 0) -> Y -> R, G; pass 1: B (pad mode 0, channel 2) -> B.
    // one_lane (a BW image, its lanes one value): a single pass, R alone (pad mode 0, channel 0) times K_B (= K_R),
    // blended into all three lanes, so the lanes stay equal bit for bit (P13-R2).
    for (uint32_t pass = 0; pass < (e.one_lane ? 1u : 2u); ++pass) {
        const bool single = e.one_lane || pass == 1;   // one channel in the real part, multiplied by K_B
        {
            gpu::ProfileScope sc_(ctx_, "pad");
            const PadPush pp{ux, uh, w, h, ur, e.one_lane || pass == 0 ? 0u : 2u, single ? 0u : 2u, us};
            gpu::Buffer* bp[] = {buf, grid_.get()};
            pad_.dispatch(bp, &pp, groups(nx), groups(kh));
        }
        {
            gpu::ProfileScope sc_(ctx_, "fft_image");
            fft_.lines(*grid_, nx, kh, false);
        }
        for (int first = 0, pairs = band_pairs(nx, ny), end = nx / 2 + 1; first < end; first += pairs) {
            const int m = std::min(pairs, end - first);
            ColsPush pc{ux, uy, uh, ur, uint32_t(first), uint32_t(m), uint32_t(2 * m), 0};
            {
                gpu::ProfileScope sc_(ctx_, "fft_image");
                gpu::Buffer* bc[] = {grid_.get(), band_.get()};
                cols_.dispatch(bc, &pc, tiles(2 * m), tiles(ny));
                fft_.lines(*band_, ny, 2 * m, false);
            }
            {
                gpu::ProfileScope sc_(ctx_, "mul");
                const MulPush pm{uy, uint32_t(m), uint32_t(first), q, single ? 1u : 0u};
                gpu::Buffer* bm[] = {band_.get(), e.k.get()};
                mul_.dispatch(bm, &pm, groups(ny), groups(m));
            }
            {
                gpu::ProfileScope sc_(ctx_, "ifft");
                fft_.lines(*band_, ny, 2 * m, true);
                pc.mode = 2;
                gpu::Buffer* bc[] = {band_.get(), grid_.get()};
                cols_.dispatch(bc, &pc, tiles(kh), tiles(2 * m));
            }
        }
        {
            gpu::ProfileScope sc_(ctx_, "ifft");
            fft_.lines(*grid_, nx, kh, true, float(1.0 / (double(nx) * double(ny))));
        }
        {
            gpu::ProfileScope sc_(ctx_, "blend");
            const BlendPush pb{float(1.0 - e.p_s), float(e.p_s), w, h, ux, ur, e.one_lane ? 2u : pass, us};
            gpu::Buffer* bb[] = {grid_.get(), buf};
            blend_.dispatch(bb, &pb, groups(width), groups(height));
        }
        if (lean) ctx_.flush();   // the spectra come over the bus: each pass well inside the driver's 2 s
    }
    if (scale == 1) ctx_.flush();   // P23b-R4: a full-size mist is its own submit; drag frames do not wait
}

void Mist::release_grid() {
    grid_.reset();
    band_.reset();
    fft_.release_scratch();
}

}  // namespace otaru
