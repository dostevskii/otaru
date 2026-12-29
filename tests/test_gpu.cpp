#include "check.hpp"
#include "engine/gpu/vk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

using otaru::gpu::choose_device;

int main() {
    CHECK_EQ(choose_device({{"Intel(R) Graphics", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_API_VERSION_1_4, true},
                            {"NVIDIA GeForce RTX 3080 Ti", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, VK_API_VERSION_1_4, true}}), 1);
    CHECK_EQ(choose_device({{"d", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, VK_API_VERSION_1_4, false}}), -1);
    CHECK_EQ(choose_device({{"i", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_API_VERSION_1_2, true}}), -1);
    CHECK_EQ(choose_device({{"llvmpipe", VK_PHYSICAL_DEVICE_TYPE_CPU, VK_API_VERSION_1_3, true},
                            {"i", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_API_VERSION_1_3, true}}), 1);
    {
        otaru::gpu::Context ctx(true);
        std::printf("GPU: %s\n", ctx.device_name().c_str());
        const uint32_t n = 1048577;  // not a multiple of 256: checks the tail guard
        const float a = 1.5f, b = -0.25f;
        {  // buffers and kernel are destroyed before the final validation check
        otaru::gpu::Buffer in(ctx, n * sizeof(float)), out(ctx, (n + 256) * sizeof(float));
        auto* x = static_cast<float*>(in.data());
        auto* y = static_cast<float*>(out.data());
        for (uint32_t i = 0; i < n; ++i) { x[i] = static_cast<float>(i) * 0.001f - 3.0f; y[i] = 0.0f; }
        const float sentinel = -12345.0f;  // past n: only an unguarded shader would overwrite it
        for (uint32_t i = n; i < n + 256; ++i) y[i] = sentinel;
        otaru::gpu::Kernel k(ctx, otaru::gpu::shader_path("scale_add"), 2, 12);
        struct { float a, b; uint32_t n; } push{a, b, n};
        otaru::gpu::Buffer* bufs[] = {&in, &out};
        k.dispatch(bufs, &push, (n + 255) / 256);
        y = static_cast<float*>(out.data());   // the dispatch was only recorded; data() runs it, and y was taken before
        uint32_t bad = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (std::fabs(y[i] - (a * x[i] + b)) > 1e-6f * std::max(1.0f, std::fabs(y[i]))) ++bad;
        CHECK_EQ(bad, 0u);
        uint32_t clobbered = 0;
        for (uint32_t i = n; i < n + 256; ++i)
            if (y[i] != sentinel) ++clobbered;
        CHECK_EQ(clobbered, 0u);

        {  // device_dispatch: the same kernel on Device buffers gives the Host-buffer result
            using otaru::gpu::Memory;
            otaru::gpu::Buffer din(ctx, n * sizeof(float), Memory::Device), dout(ctx, (n + 256) * sizeof(float), Memory::Device);
            CHECK(din.data() == nullptr);
            CHECK(din.memory() == Memory::Device);
            otaru::gpu::copy_buffer(ctx, in, din, n * sizeof(float));
            {  // seed dout with zeros and sentinels from a fresh Host buffer, so only a real Device write can match
                otaru::gpu::Buffer seed(ctx, (n + 256) * sizeof(float));
                auto* sp = static_cast<float*>(seed.data());
                for (uint32_t i = 0; i < n; ++i) sp[i] = 0.0f;
                for (uint32_t i = n; i < n + 256; ++i) sp[i] = sentinel;
                otaru::gpu::copy_buffer(ctx, seed, dout, (n + 256) * sizeof(float));
            }
            otaru::gpu::Buffer* dbufs[] = {&din, &dout};
            k.dispatch(dbufs, &push, (n + 255) / 256);
            otaru::gpu::Buffer back(ctx, (n + 256) * sizeof(float));
            otaru::gpu::copy_buffer(ctx, dout, back, (n + 256) * sizeof(float));
            CHECK_EQ(std::memcmp(back.data(), y, (n + 256) * sizeof(float)), 0);
        }
        }
        {  // device_roundtrip: 1,048,576 floats Host -> Device -> Host, bit for bit
            using otaru::gpu::Memory;
            const uint32_t m = 1048576;
            otaru::gpu::Buffer h1(ctx, m * sizeof(float)), h2(ctx, m * sizeof(float)), dev(ctx, m * sizeof(float), Memory::Device);
            auto* p = static_cast<uint32_t*>(h1.data());
            for (uint32_t i = 0; i < m; ++i) p[i] = i * 2654435761u;
            std::memset(h2.data(), 0, m * sizeof(float));
            otaru::gpu::copy_buffer(ctx, h1, dev, m * sizeof(float));
            otaru::gpu::copy_buffer(ctx, dev, h2, m * sizeof(float));
            CHECK_EQ(std::memcmp(h1.data(), h2.data(), m * sizeof(float)), 0);
            CHECK(dev.data() == nullptr);
        }
        {  // batching: dispatches and copies are only recorded; the host access submits once
            using otaru::gpu::Memory;
            const uint32_t m = 1000, rounds = 5000;   // 5000 dispatches use more descriptor sets than the pool holds (4096)
            otaru::gpu::Buffer ha(ctx, m * sizeof(float)), hb(ctx, m * sizeof(float)), da(ctx, m * sizeof(float), Memory::Device),
                db(ctx, m * sizeof(float), Memory::Device);
            auto* pa = static_cast<float*>(ha.data());
            for (uint32_t i = 0; i < m; ++i) pa[i] = static_cast<float>(i);
            otaru::gpu::Kernel add(ctx, otaru::gpu::shader_path("scale_add"), 2, 12);
            struct { float a, b; uint32_t n; } step{1.0f, 1.0f, m};   // out = in + 1, exact for these small integers
            const uint64_t submits0 = ctx.counters().submits;
            otaru::gpu::copy_buffer(ctx, ha, da, m * sizeof(float));
            otaru::gpu::Buffer* ab[] = {&da, &db};
            otaru::gpu::Buffer* ba[] = {&db, &da};
            for (uint32_t r = 0; r < rounds; ++r) add.dispatch(r % 2 == 0 ? ab : ba, &step, (m + 255) / 256);
            CHECK(ctx.pending());
            otaru::gpu::copy_buffer(ctx, da, hb, m * sizeof(float));   // an even number of rounds ends in da
            const uint64_t before_read = ctx.counters().submits;
            CHECK(before_read - submits0 >= 1);   // the pool filled up and flushed on its own
            const auto* pb = static_cast<const float*>(hb.data());
            CHECK(!ctx.pending());
            CHECK_EQ(ctx.counters().submits - before_read, uint64_t(1));
            CHECK(ctx.counters().submits - submits0 >= 2);
            uint32_t wrong = 0;
            for (uint32_t i = 0; i < m; ++i)
                if (pb[i] != static_cast<float>(i) + static_cast<float>(rounds)) ++wrong;
            CHECK_EQ(wrong, 0u);
            ctx.flush();   // nothing recorded: no submit
            CHECK_EQ(ctx.counters().submits - before_read, uint64_t(1));
        }
        {  // oversize: rejected before any allocation
            const uint64_t big = ctx.max_storage_buffer_range() + 1;
            const std::string want = "buffer of " + std::to_string(big) + " bytes exceeds maxStorageBufferRange " +
                                     std::to_string(ctx.max_storage_buffer_range());
            std::string got;
            try { otaru::gpu::Buffer huge(ctx, big, otaru::gpu::Memory::Device); } catch (const std::runtime_error& e) { got = e.what(); }
            CHECK_EQ(got, want);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    }
    return check_result();
}
