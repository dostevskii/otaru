#include "engine/mask_planes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>

namespace otaru {

namespace {

constexpr int kMaxSide = 4096;

// mask_stamp.comp's Dab, scratch texel and push block
struct GpuDab {
    int32_t ci, cj;
    float ox, oy, rt, flow, hard, density;
    uint32_t erase, tag;
};
struct Push {
    int32_t x0, y0;
    uint32_t rw, rh, w, first, count, clear;
};
constexpr size_t kScratchTexel = 8;   // Cov: uint tag, float c
static_assert(sizeof(GpuDab) == 40 && sizeof(Push) == 32);

bool same_brush(const Stroke& a, const Stroke& b) {
    return a.r == b.r && a.feather == b.feather && a.flow == b.flow && a.density == b.density && a.erase == b.erase;
}

}  // namespace

MaskPlanes::MaskPlanes(gpu::Context& ctx, size_t limit_bytes, int batch_dabs)
    : ctx_(ctx), limit_(limit_bytes), batch_(std::max(batch_dabs, 1)) {}

std::array<int, 2> MaskPlanes::plane_size(int uw, int uh) {
    const int L = std::max(uw, uh), l = std::min(kMaxSide, L);
    const auto side = [&](int s) { return s == L ? l : std::max(1, int(std::lround(double(s) * l / L))); };
    return {side(uw), side(uh)};
}

const gpu::Buffer& MaskPlanes::plane(const MaskPart& part, int upright_w, int upright_h) {
    if (part.kind != PartKind::brush) throw std::invalid_argument("MaskPlanes::plane: part " + std::to_string(part.id) + " is not a brush");
    if (upright_w <= 0 || upright_h <= 0)
        throw std::invalid_argument("MaskPlanes::plane: upright size " + std::to_string(upright_w) + " x " + std::to_string(upright_h));
    const std::array<int, 2> sz = plane_size(upright_w, upright_h);
    const auto key = std::make_pair(part.id, sz);
    auto it = planes_.find(key);
    if (it == planes_.end()) {
        const size_t bytes = size_t(sz[0]) * size_t(sz[1]) * sizeof(float);
        Entry e;
        const auto spare = std::find_if(spare_.begin(), spare_.end(), [&](const auto& b) { return b->size() == bytes; });
        if (spare != spare_.end()) {   // a dropped plane's: no free and no new allocation in the middle of a render
            e.buf = std::move(*spare);
            spare_.erase(spare);
        } else {
            e.buf = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
        }
        e.w = sz[0], e.h = sz[1];
        it = planes_.emplace(key, std::move(e)).first;
        counters_.plane_bytes += bytes;
    }
    Entry& e = it->second;
    bool clear = e.fresh;   // a new plane (or one whose stamp threw): baked from scratch, not a rebake
    e.used = ++tick_;
    const double aspect = double(e.w) / e.h;
    const std::vector<StrokeRef>& now = part.strokes;
    const std::vector<StrokeRef>& old = e.strokes;
    std::vector<Dab> dabs;
    size_t last = e.last_dabs, from = 0;
    const auto add = [&](const Stroke& s, size_t skip) {
        const std::vector<Dab> d = stroke_dabs(s, aspect);
        if (skip < d.size()) dabs.insert(dabs.end(), d.begin() + std::ptrdiff_t(skip), d.end());
        last = d.size();
    };
    if (!clear) {
        // P24-R6's prefix rule: all old strokes but the last the same objects; the old last the same object, or a stroke with the
        // same brush whose points continue its points (a drag's new object). New strokes after it are new dabs.
        bool inc = now.size() >= old.size();
        for (size_t i = 0; inc && i + 1 < old.size(); ++i) inc = now[i].get() == old[i].get();
        if (inc && !old.empty()) {
            const Stroke &o = *old.back(), &n = *now[old.size() - 1];
            if (&o == &n) {
                from = old.size();
            } else if (same_brush(o, n) && n.pts.size() >= o.pts.size() && std::equal(o.pts.begin(), o.pts.end(), n.pts.begin()) &&
                       e.serial == serial_) {   // plan 29: and the scratch still holds that stroke's c (no stroke stamped since)
                add(n, e.last_dabs);   // its dabs begin with the old one's (stroke_dabs)
                from = old.size();
            } else {
                inc = false;
            }
        }
        if (!inc) {
            clear = true;
            ++counters_.rebakes;
        }
    }
    if (clear) {
        dabs.clear();
        from = 0, last = 0;
    }
    for (size_t i = from; i < now.size(); ++i) add(*now[i], 0);
    if (clear || !dabs.empty()) {
        try {
            stamp(e, dabs, clear);
        } catch (...) {   // the content is unknown: kept (plane() never frees), baked from scratch next time
            e.strokes.clear();
            e.last_dabs = 0;
            e.fresh = true;
            ++serial_;   // and no stroke goes on from the scratch
            throw;
        }
    }
    e.fresh = false;
    e.strokes = now;
    e.last_dabs = last;
    counters_.dabs_stamped += dabs.size();
    return *e.buf;
}

void MaskPlanes::stamp(Entry& e, const std::vector<Dab>& dabs, bool clear) {
    if (!kernel_) kernel_ = std::make_unique<gpu::Kernel>(ctx_, gpu::shader_path("mask_stamp"), 3, uint32_t(sizeof(Push)));
    const size_t need = std::max<size_t>(dabs.size(), 64) * sizeof(GpuDab);
    if (!dabs_ || dabs_->size() < need) {
        const size_t bytes = std::max<size_t>(need, dabs_ ? size_t(dabs_->size()) * 2 : 0);
        dabs_.reset();
        dabs_ = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Host);
    }
    // plan 29: the scratch (each texel's stroke tag and c) holds at least this plane's texels; a new one is cleared to tag 0 (no
    // stroke), and no stroke goes on from the old one
    const size_t texels = size_t(e.w) * size_t(e.h);
    bool wipe = false;
    if (!scratch_ || scratch_texels_ < texels) {
        scratch_.reset();
        counters_.scratch_bytes = 0;
        scratch_ = std::make_unique<gpu::Buffer>(ctx_, texels * kScratchTexel, gpu::Memory::Device);
        scratch_texels_ = texels;
        scratch_w_ = e.w, scratch_h_ = e.h;
        counters_.scratch_bytes = texels * kScratchTexel;
        ++serial_;
        wipe = true;
    }
    // data() waits for the commands recorded so far: an earlier call's dispatches have read the old dabs
    GpuDab* g = static_cast<GpuDab*>(dabs_->data());
    const double L = std::max(e.w, e.h);
    std::vector<std::array<int, 4>> rect(dabs.size());   // stamp_cpu's rectangle of each dab: i0, j0, i1, j1
    for (size_t k = 0; k < dabs.size(); ++k) {
        const Dab& d = dabs[k];
        if (d.start) {   // a stroke's own tag: the scratch's c of any other reads 0
            if (uint32_t(++serial_) == 0) ++serial_, wipe = true;   // the tags came round (2^32 strokes): every old one cleared
            e.serial = serial_;
        }
        const double cx = d.x * L, cy = d.y * L, rt = d.r * L, fi = std::floor(cx), fj = std::floor(cy);
        g[k] = {int32_t(fi), int32_t(fj), float(0.5 - (cx - fi)), float(0.5 - (cy - fj)), float(rt), d.flow, d.hard, d.density,
                d.erase ? 1u : 0u, uint32_t(serial_)};
        rect[k] = {int(std::clamp(std::floor(cx - rt), 0.0, e.w - 1.0)), int(std::clamp(std::floor(cy - rt), 0.0, e.h - 1.0)),
                   int(std::clamp(std::ceil(cx + rt), 0.0, e.w - 1.0)), int(std::clamp(std::ceil(cy + rt), 0.0, e.h - 1.0))};
    }
    gpu::Buffer* bufs[3] = {dabs_.get(), e.buf.get(), scratch_.get()};
    const auto run = [&](const Push& p) { kernel_->dispatch(bufs, &p, (p.rw + 15) / 16, (p.rh + 15) / 16); };
    if (wipe) run({0, 0, uint32_t(scratch_w_), uint32_t(scratch_h_), uint32_t(scratch_w_), 0, 0, 2});
    if (clear) run({0, 0, uint32_t(e.w), uint32_t(e.h), uint32_t(e.w), 0, 0, 1});
    // one dispatch a batch, over the batch's joined rectangle
    for (size_t b = 0; b < dabs.size(); b += size_t(batch_)) {
        const size_t n = std::min(dabs.size() - b, size_t(batch_));
        std::array<int, 4> u = rect[b];
        for (size_t k = b + 1; k < b + n; ++k)
            u = {std::min(u[0], rect[k][0]), std::min(u[1], rect[k][1]), std::max(u[2], rect[k][2]), std::max(u[3], rect[k][3])};
        run({u[0], u[1], uint32_t(u[2] - u[0] + 1), uint32_t(u[3] - u[1] + 1), uint32_t(e.w), uint32_t(b), uint32_t(n), 0});
    }
}

void MaskPlanes::trim(const std::vector<Mask>& live) {
    spare_.clear();
    std::set<int> ids;
    for (const Mask& m : live)
        for (const MaskPart& p : m.parts)
            if (p.kind == PartKind::brush) ids.insert(p.id);
    const auto drop = [&](auto it) {
        counters_.plane_bytes -= size_t(it->second.buf->size());
        return planes_.erase(it);
    };
    for (auto it = planes_.begin(); it != planes_.end();) it = ids.count(it->first.first) ? std::next(it) : drop(it);
    // the soft cap: the least recently used first
    while (counters_.plane_bytes > limit_ && !planes_.empty())
        drop(std::min_element(planes_.begin(), planes_.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; }));
    if (planes_.empty()) end_strokes();   // plan 29: no plane, no scratch
}

void MaskPlanes::trim_to_cap() {
    while (counters_.plane_bytes > limit_) {
        auto newest = planes_.end();
        for (auto it = planes_.begin(); it != planes_.end(); ++it)
            if (!(scratch_ && it->second.serial == serial_) && (newest == planes_.end() || it->second.used > newest->second.used)) newest = it;
        if (newest == planes_.end()) return;
        counters_.plane_bytes -= size_t(newest->second.buf->size());
        spare_.push_back(std::move(newest->second.buf));
        planes_.erase(newest);
    }
}

void MaskPlanes::end_strokes() {
    scratch_.reset();
    scratch_texels_ = 0;
    counters_.scratch_bytes = 0;
    ++serial_;   // the next stroke's dabs find a new (wiped) scratch: no plane goes on from this one
}

Counters MaskPlanes::counters() const { return counters_; }

}  // namespace otaru
