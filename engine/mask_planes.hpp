#pragma once
// Brush planes (plan 24 task 4, P24-R6): one float32 plane per brush part, S aligned, long side min(4096, the upright long
// side). Stamped on the GPU (mask_stamp.comp): a thread owns a texel and applies a batch's dabs in order (with its stroke's c in
// the scratch, plan 29), so a plane stamped in any split of its dabs equals the plane baked in one go, bit for bit. The CPU
// reference is stamp_cpu (engine/mask.hpp): equal within 1e-5 except on edge texels, where some dab with h >= 0.95 has |rho - 1|
// < 1e-5 (rho in double), which may differ by up to F D (the two sides' float rho may fall either side of the hard step).
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "engine/gpu/vk.hpp"
#include "engine/mask.hpp"

namespace otaru {

struct Counters {
    uint64_t dabs_stamped = 0;   // dabs dispatched, all planes
    uint64_t rebakes = 0;        // an existing plane cleared and stamped again from its first stroke
    size_t plane_bytes = 0;      // the planes held now
    size_t scratch_bytes = 0;    // plan 29: the stamping scratch held now (8 bytes a texel of the largest plane stamped)
};

class MaskPlanes {
public:
    // limit_bytes: the soft cap trim() and trim_to_cap() keep (P24-R6). batch_dabs: dabs a dispatch (one dispatch over their joined rectangle).
    explicit MaskPlanes(gpu::Context& ctx, size_t limit_bytes = 768 << 20, int batch_dabs = 16);
    // The plane of a brush part for a photo of full upright size upright_w x upright_h (P24-R3), keyed by (part id, plane size).
    // Strokes compared to the strokes stamped: the prefix rule (P24-R6) stamps only the new dabs, anything else bakes from
    // scratch. Records the dispatches (they run at the next flush). A call that stamps first flushes the commands recorded so far
    // (it writes the host dab buffer), so call it for every brush part before recording a render's passes. Never frees a plane:
    // only trim() does; a call that throws keeps the plane and bakes it from scratch at the next call. std::invalid_argument for
    // a part that is not a brush or an upright size not above 0.
    const gpu::Buffer& plane(const MaskPart& part, int upright_w, int upright_h);
    // Frees the planes of parts not in live, then the least recently used ones while the planes exceed the limit. Call it
    // between renders (no recorded command may still read a plane).
    void trim(const std::vector<Mask>& live);
    // In the middle of a render, after a mask's passes are recorded: while the planes exceed the limit, the MOST recently used one
    // goes (its buffer is kept for the next new plane until trim()). Masks are folded in the same order every render, so the least recently used
    // plane is the next one needed. The plane of the last stroke stamped stays (its stroke may go on from the scratch).
    void trim_to_cap();
    size_t limit() const { return limit_; }
    // plan 29 task 5 fix round 1: frees the stamping scratch (no stroke goes on from it: the next dab of a stroke stamped before rebakes
    // its plane). Call it between renders once no stroke is being drawn (a stroke's let-go has its full render).
    void end_strokes();
    Counters counters() const;
    // {w, h}: long side min(4096, upright long side), the other side rounded in proportion (at least 1).
    static std::array<int, 2> plane_size(int upright_w, int upright_h);

private:
    struct Entry {
        std::unique_ptr<gpu::Buffer> buf;
        int w = 0, h = 0;
        std::vector<StrokeRef> strokes;   // the strokes stamped, in order
        size_t last_dabs = 0;             // dabs of the last of them
        uint64_t used = 0;                // LRU tick
        bool fresh = true;                // the content unknown: the next call clears it and stamps every stroke
        uint64_t serial = 0;              // plan 29: the serial of the last stroke stamped into it
    };
    void stamp(Entry& e, const std::vector<Dab>& dabs, bool clear);
    gpu::Context& ctx_;
    size_t limit_;
    int batch_;
    std::unique_ptr<gpu::Kernel> kernel_;   // made at the first stamp: nothing without a brush part
    std::unique_ptr<gpu::Buffer> dabs_;   // host: the dabs of one plane() call
    // Plan 29 (decision 9): a stroke's c on each texel, and the stroke it is of (its serial's low 32 bits, 0 none), shared by the
    // planes: a stroke goes on (the prefix rule's longer last stroke) only while it is the last one stamped (serial == serial_)
    std::unique_ptr<gpu::Buffer> scratch_;
    size_t scratch_texels_ = 0;
    int scratch_w_ = 0, scratch_h_ = 0;
    uint64_t serial_ = 0;   // the last stroke stamped (or a new scratch's bump)
    std::map<std::pair<int, std::array<int, 2>>, Entry> planes_;
    std::vector<std::unique_ptr<gpu::Buffer>> spare_;   // buffers trim_to_cap() dropped, for the next new planes; freed by trim()
    uint64_t tick_ = 0;
    Counters counters_;
};

}  // namespace otaru
