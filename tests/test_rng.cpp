// GPU Philox4x32-10 and the Poisson / lognormal samplers (engine/shaders/rng.glsl, plan 4 P4-R8), through tests/shaders/rng_probe.comp.
#include "check.hpp"
#include "engine/gpu/vk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace otaru::gpu;

struct Push {
    uint32_t mode, n, base, c1, c2, c3, key0, key1;
    float mu, mu_ln, sigma_ln;
};
static_assert(sizeof(Push) <= 128);

struct Probe {
    Context& ctx;
    Kernel k;
    explicit Probe(Context& c) : ctx(c), k(c, shader_path("rng_probe"), 1, sizeof(Push)) {}

    // Runs `p` over `threads` threads (chunks of 4M, thread index continues across chunks) into a zeroed device
    // buffer of `words` uints and returns them. Per-sample outputs need a single chunk (threads <= 4M).
    std::vector<uint32_t> run(Push p, uint32_t words, uint32_t threads) {
        Buffer dev(ctx, words * 4ull, Memory::Device), host(ctx, words * 4ull);
        std::memset(host.data(), 0, words * 4ull);
        copy_buffer(ctx, host, dev, words * 4ull);
        Buffer* bufs[] = {&dev};
        const uint32_t chunk = 4u << 20, base0 = p.base;
        for (uint32_t done = 0; done < threads; done += chunk) {
            p.n = std::min(chunk, threads - done);
            p.base = base0 + done;
            k.dispatch(bufs, &p, (p.n + 255) / 256);
        }
        copy_buffer(ctx, dev, host, words * 4ull);
        auto* d = static_cast<uint32_t*>(host.data());
        return std::vector<uint32_t>(d, d + words);
    }
};

static float as_float(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

struct Moments { double mean, var, skew; };
template <class F> Moments moments(size_t n, F get) {
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += get(i);
    const double m = s / n;
    double m2 = 0, m3 = 0;
    for (size_t i = 0; i < n; ++i) { const double d = get(i) - m; m2 += d * d; m3 += d * d * d; }
    m2 /= n; m3 /= n;
    return {m, m2, m3 / std::pow(m2, 1.5)};
}

int main() {
    Context ctx(true);
    std::printf("GPU: %s\n", ctx.device_name().c_str());
    {
        Probe pr(ctx);

        {  // Random123 known-answer vectors (the probe's counter x word is base + thread 0)
            struct Kat { uint32_t c[4], k[2], want[4]; };
            const Kat kats[] = {
                {{0, 0, 0, 0}, {0, 0}, {0x6627e8d5, 0xe169c58d, 0xbc57ac4c, 0x9b00dbd8}},
                {{~0u, ~0u, ~0u, ~0u}, {~0u, ~0u}, {0x408f276d, 0x41c83b0e, 0xa20bc7c6, 0x6d5451fd}},
                {{0x243f6a88, 0x85a308d3, 0x13198a2e, 0x03707344}, {0xa4093822, 0x299f31d0},
                 {0xd16cfe09, 0x94fdcceb, 0x5001e420, 0x24126ea1}}};
            for (const Kat& t : kats) {
                auto o = pr.run({0, 1, t.c[0], t.c[1], t.c[2], t.c[3], t.k[0], t.k[1], 0, 0, 0}, 4, 1);
                for (int j = 0; j < 4; ++j) CHECK_EQ(o[j], t.want[j]);
            }
        }

        {  // u01 is never 0 and at most 1 (P4-R11: the maximum rounds to exactly 1.0f)
            auto o = pr.run({1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 2, 1);
            CHECK(as_float(o[0]) > 0.0f && as_float(o[0]) <= 1.0f);
            CHECK(as_float(o[1]) > 0.0f && as_float(o[1]) <= 1.0f);
        }

        {  // same counter -> same value; other key -> other value
            Push p{0, 1, 77, 3, 0, 0, 5, 0, 0, 0, 0};
            auto a = pr.run(p, 4, 1), b = pr.run(p, 4, 1);
            CHECK(a == b);
            p.key0 = 6;
            CHECK(a != pr.run(p, 4, 1));
            const uint32_t N = 4096;
            Push q{2, 1, 77, 3, 0, 0, 5, 0, 2.6f, 0, 0}, r = q;
            r.key0 = 6;
            auto s1 = pr.run(q, N, N), s2 = pr.run(r, N, N);
            uint32_t differ = 0;
            for (uint32_t i = 0; i < N; ++i) differ += s1[i] != s2[i];
            CHECK(differ > N / 4);
            CHECK(pr.run(q, N, N) == s1);
        }

        {  // Poisson moments, N = 400,000 per mean
            const uint32_t N = 400000;
            std::printf("%-8s %-10s %-10s %-10s %-10s %-9s %-9s\n", "mu", "mean", "var", "skew", "exact skew", "mean tol", "skew/exact");
            for (float mu : {0.002f, 0.3f, 2.6f, 7.0f, 29.9f, 30.0f, 31.0f, 200.0f, 15000.0f}) {
                auto o = pr.run({2, N, 0, 0, 0, 0, 12345, 0, mu, 0, 0}, N, N);
                const Moments m = moments(N, [&](size_t i) { return static_cast<double>(o[i]); });
                const double tol = 4.0 * std::sqrt(mu / N) / mu, exact = 1.0 / std::sqrt(mu);
                std::printf("%-8g %-10.5g %-10.5g %-10.4g %-10.4g %-9.3g %-9.3g\n", mu, m.mean, m.var, m.skew, exact, tol, m.skew / exact);
                CHECK(std::fabs(m.mean - mu) / mu <= tol);
                if (mu >= 1.0f) CHECK(std::fabs(m.var - mu) / mu <= 0.02);
                // P4-R10: skew SE at N = 400k is 0.0039 (exact skew 0.0082 at mu = 15000), so mu = 15000 is information only
                if (mu >= 30.0f && mu <= 200.0f) CHECK(m.skew / exact >= 0.5 && m.skew / exact <= 1.1);
            }
        }

        {  // no hot pixels: mu = 2.6, 20,000,000 samples reduced on the GPU to a max and a count above 30 (research E14)
            const uint32_t N = 20000000;
            auto o = pr.run({4, N, 0, 0, 0, 0, 12345, 0, 2.6f, 0, 0}, 2, N);
            std::printf("hot pixel: mu=2.6 N=%u max K=%u (count above 30: %u)\n", N, o[0], o[1]);
            CHECK(o[0] <= 30u);   // K is unsigned: a negative sample would show up as a huge max
            CHECK_EQ(o[1], 0u);
        }

        {  // directed stall sweep (P4-R12): u = 1.0 and 1 - 2^-23 for mu = 0.01 ... 30.00 step 0.01; every dispatch must end
            const uint32_t M = 3000, N = 2 * M;
            auto o = pr.run({5, N, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 2 * N, N);
            uint32_t stalled = 0, bad = 0;
            for (uint32_t i = 0; i < N; ++i) {
                const double mu = static_cast<float>(i / 2 + 1) * 0.01f;
                bad += o[2 * i] > mu + 10.0 * std::sqrt(mu) + 10.0;   // K is unsigned, so K >= 0 holds
                stalled += o[2 * i + 1];
            }
            std::printf("stall sweep: %u of %u (mu, u) pairs took the stall exit; %u K out of bound\n", stalled, N, bad);
            CHECK_EQ(bad, 0u);
            CHECK(stalled > 0u);   // the stall guard must stay exercised
        }

        {  // mu beyond 2^31 stays finite and un-wrapped; mu = 1e10 saturates at the largest float below 2^32
            const uint32_t N = 1000;
            auto a = pr.run({2, N, 0, 0, 0, 0, 12345, 0, 3.0e9f, 0, 0}, N, N);
            auto b = pr.run({2, N, 0, 0, 0, 0, 12345, 0, 1.0e10f, 0, 0}, N, N);
            for (uint32_t i = 0; i < N; ++i) {
                CHECK(a[i] >= (1u << 31) && std::fabs(static_cast<double>(a[i]) - 3.0e9) < 1.0e6);   // sd = 5.5e4
                CHECK_EQ(b[i], 4294967040u);
            }
        }

        {  // std_normal stays finite at the top u values and at 0
            auto o = pr.run({6, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 4, 4);
            for (int j = 0; j < 4; ++j) CHECK(std::isfinite(as_float(o[j])));
        }

        {  // lognormal, mean 0.03, std 0.021
            const double mean = 0.03, sd = 0.021, s2 = std::log1p(sd * sd / (mean * mean));
            const uint32_t N = 400000;
            auto o = pr.run({3, N, 0, 9, 0, 0, 12345, 0, 0, static_cast<float>(std::log(mean) - s2 / 2),
                             static_cast<float>(std::sqrt(s2))}, N, N);
            const Moments m = moments(N, [&](size_t i) { return static_cast<double>(as_float(o[i])); });
            std::printf("lognormal: mean %.5g (want %g) std %.5g (want %g)\n", m.mean, mean, std::sqrt(m.var), sd);
            CHECK(std::fabs(m.mean - mean) <= 0.01 * mean);
            CHECK(std::fabs(std::sqrt(m.var) - sd) <= 0.01 * sd);
        }
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
    return check_result();
}
