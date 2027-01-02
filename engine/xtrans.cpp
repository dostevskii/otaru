#include "engine/xtrans.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <exception>
#include <mutex>

#include "engine/gpu/vk.hpp"
#include "engine/mist.hpp"
#include "engine/parallel.hpp"

namespace otaru {
namespace {
constexpr int kTile = 512;                       // LIBRAW_AHD_TILE, xtrans.glsl's N
constexpr size_t kChunk = size_t(32) << 20;      // the photo goes up and down in pieces: no second copy of it in memory
struct Tables {                                  // xtrans.glsl's T
    int32_t hex_image[72], hex_tile[72], pattern[36];
    float xyz_cam[12], cbrt[65536];
};
struct Push {
    int32_t width, height, wave, first_band, sgrow, sgcol, base;
};

struct Card {
    gpu::Context ctx{false};
    gpu::Kernel green = kernel("xtrans_green"), copy = kernel("xtrans_copy"), again = kernel("xtrans_again"), lone = kernel("xtrans_lone"),
                rb = kernel("xtrans_rb"), four = kernel("xtrans_four"), lab = kernel("xtrans_lab"), drv = kernel("xtrans_drv"),
                homo = kernel("xtrans_homo"), avg = kernel("xtrans_avg");
    gpu::Kernel kernel(const char* name) { return gpu::Kernel(ctx, gpu::shader_path(name), 6, sizeof(Push)); }

    bool run(const XtransJob& j) {
        // ponytail: a card of its own only; a processor's built-in graphics is not measured and may be slower than the CPU
        if (ctx.device_type() != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) return false;
        const uint64_t bytes = uint64_t(j.width) * uint64_t(j.height) * 8, tiles = uint64_t(j.most) * kTile * kTile;
        uint64_t usage = 0, budget = 0;
        if (ctx.memory_budget(usage, budget) && usage + bytes + tiles * (64 + 64 + 32 + 4) + kGpuHeadroom > budget) return false;
        using gpu::Memory;
        gpu::Buffer image(ctx, bytes, Memory::Device), rgb(ctx, tiles * 64, Memory::Device), labs(ctx, tiles * 64, Memory::Device),
            drvs(ctx, tiles * 32, Memory::Device), homos(ctx, tiles * 4, Memory::Device), tables(ctx, sizeof(Tables)), chunk(ctx, kChunk);
        auto& t = *static_cast<Tables*>(tables.data());
        for (int i = 0; i < 9; ++i) {
            for (int d = 0; d < 8; ++d) {
                t.hex_image[i * 8 + d] = j.hex[i * 16 + d];
                t.hex_tile[i * 8 + d] = j.hex[i * 16 + 8 + d];
            }
        }
        std::copy_n(j.pattern, 36, t.pattern);
        std::copy_n(j.xyz_cam, 12, t.xyz_cam);
        std::copy_n(j.cbrt, 65536, t.cbrt);

        auto* const host = reinterpret_cast<std::byte*>(j.image);
        const auto move = [](void* to, const void* from, uint64_t n) {
            parallel_chunks(n, 4, [=](uint64_t a, uint64_t b) { std::memcpy(static_cast<std::byte*>(to) + a, static_cast<const std::byte*>(from) + a, b - a); });
        };
        for (uint64_t at = 0; at < bytes; at += kChunk) {
            const uint64_t n = std::min<uint64_t>(kChunk, bytes - at);
            move(chunk.data(), host + at, n);
            gpu::copy_buffer(ctx, chunk, image, n, 0, at);
        }
        gpu::Buffer* const buffers[] = {&image, &rgb, &labs, &drvs, &homos, &tables};
        // the CPU's waves (xtrans_demosaic.cpp): no two tiles of one touch, and each reads what the earlier ones wrote
        for (int wave = 0; wave < j.columns + 2 * (j.bands - 1); ++wave) {
            const int first = std::max(0, (wave - j.columns + 2) / 2), last = std::min(j.bands - 1, wave / 2);
            if (first > last) continue;
            Push p{j.width, j.height, wave, first, j.sgrow, j.sgcol, 0};
            const auto go = [&](gpu::Kernel& k) { k.dispatch(buffers, &p, kTile / 16, kTile / 16, uint32_t(last - first + 1)); };
            go(green);
            for (int pass = 0; pass < 3; ++pass) {
                if (pass == 1) {
                    go(copy);
                    p.base = 4;
                }
                if (pass) go(again);
                go(lone);
                go(rb);
                go(four);
            }
            go(lab);
            go(drv);
            go(homo);
            go(avg);
            ctx.flush();   // a few ms each: the frames of a drag come in between
        }
        for (uint64_t at = 0; at < bytes; at += kChunk) {
            const uint64_t n = std::min<uint64_t>(kChunk, bytes - at);
            gpu::copy_buffer(ctx, image, chunk, n, at, 0);
            move(host + at, chunk.data(), n);
        }
        return true;
    }
};
}  // namespace

bool xtrans_on_card(const XtransJob& job) noexcept {
    static std::mutex one;
    static Card* card = nullptr;   // never freed: the driver may be gone when a program's statics are
    static bool off = false;
    try {
        const std::lock_guard lock(one);
        if (off) return false;
        try {
            if (!card) card = new Card;
            return card->run(job);
        } catch (const gpu::GpuMemoryShort&) {
            return false;   // the next photo may find room
        } catch (const std::exception&) {
            off = true;   // no such card, or it is lost
            return false;
        }
    } catch (...) {
        return false;
    }
}

}  // namespace otaru
