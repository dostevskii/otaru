#include "app/preview_codec.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace otaru::app {
namespace {

constexpr int kThreads = 4;       // a write during a drag must not take every core (plan 22c)
constexpr int kStripRows = 64;
constexpr int kGroup = 16;        // values with one Rice parameter
constexpr int kMaxQuotient = 24;  // the longest code: 24 zeros, the 1, 7 bits
constexpr size_t kHeader = 16;
constexpr size_t kPad = 256;      // a group of broken codes reads at most 41 + 7 bits for each value
constexpr char kMagic[4] = {'O', 'T', 'P', '1'};
using Lengths = std::array<uint32_t, 3>;

// The mean of the neighbours' mean and the clamped gradient
inline int predict(int left, int up, int up_left) {
    const int hi = std::max(left, up), lo = std::min(left, up);
    return (((left + up) >> 1) + std::clamp(left + up - up_left, lo, hi) + 1) >> 1;
}

inline int unfold(int z) { return (z >> 1) ^ -(z & 1); }

struct BitWriter {
    uint8_t* p;
    uint64_t bits = 0;
    int count = 0;
    void put(uint64_t x, int n) {   // n <= 32
        bits |= x << count;
        count += n;
        if (count >= 32) {
            const uint32_t word = uint32_t(bits);
            std::memcpy(p, &word, 4);
            p += 4;
            bits >>= 32;
            count -= 32;
        }
    }
    void end() {
        for (; count > 0; count -= 8, bits >>= 8) *p++ = uint8_t(bits);
    }
};

struct BitReader {
    const uint8_t* p;
    uint64_t bits = 0;
    int count = 0;
    void fill() {   // at least 56 bits after it
        uint64_t next;
        std::memcpy(&next, p, 8);
        bits |= next << count;
        p += (63 - count) >> 3;
        count |= 56;
    }
    int parameter() {
        fill();
        const int k = int(bits & 7);
        bits >>= 3;
        count -= 3;
        return k;
    }
    int value(int k) {
        fill();
        const int q = std::countr_zero(bits | (uint64_t(1) << 40));   // a broken file's endless zeros stop at 40
        bits >>= q + 1;
        const int low = int(bits & ((1u << k) - 1));
        bits >>= k;
        count -= q + 1 + k;
        return (q << k) | low;
    }
    const uint8_t* at() const { return p - count / 8; }   // the first byte not begun
};

// f(strip, own) for every strip on kThreads threads, own a State that the thread keeps; the first exception comes out here
template <class State, class F>
void for_strips(int strips, F f) {
    std::atomic<int> next{0};
    std::mutex mu;
    std::exception_ptr error;
    const auto run = [&] {
        try {
            State own;
            for (int s; (s = next++) < strips;) f(s, own);
        } catch (...) {
            next = strips;
            std::lock_guard lk(mu);
            if (!error) error = std::current_exception();
        }
    };
    {
        std::vector<std::jthread> threads;
        for (int i = 1; i < std::min(kThreads, strips); ++i) threads.emplace_back(run);
        run();
    }
    if (error) std::rethrow_exception(error);
}

struct Rows {   // the row and the one above it, for the three streams, each with room for the value left of it and a whole last group
    explicit Rows(int w) : stride(size_t(w) + 2 * kGroup), data(stride * 6) {
        for (int c = 0; c < 3; ++c) {
            cur[c] = &data[stride * size_t(c) + kGroup];
            up[c] = &data[stride * size_t(c + 3) + kGroup];
        }
    }
    size_t stride;
    std::vector<uint8_t> data;
    uint8_t *cur[3], *up[3];
};

struct Streams {   // a strip's codes before their lengths are known: one block for each thread, not cleared (a write is quicker by a third)
    std::unique_ptr<uint8_t[]> data;
};
struct Nothing {};

int strips_of(int h) { return (h + kStripRows - 1) / kStripRows; }

}  // namespace

std::vector<uint8_t> encode_preview(const std::vector<uint8_t>& bgra, int w, int h) {
    if (w <= 0 || h <= 0 || bgra.size() != size_t(w) * size_t(h) * 4) throw std::runtime_error("preview size");
    const int strips = strips_of(h);
    std::vector<std::vector<uint8_t>> parts(static_cast<size_t>(strips));
    std::vector<Lengths> lengths(static_cast<size_t>(strips));
    const size_t most_bytes = (size_t(w) + kGroup - 1) / kGroup * kStripRows * (kGroup * 4 + 1) + 8;   // a stream: 32 bits a value and 3 a group at most
    for_strips<Streams>(strips, [&](int s, Streams& own) {
        const int y0 = s * kStripRows, y1 = std::min(h, y0 + kStripRows);
        if (!own.data) own.data = std::make_unique_for_overwrite<uint8_t[]>(most_bytes * 3);
        Rows rows(w);
        std::vector<uint8_t> folded(size_t(w) + kGroup);   // zeros after the row's end
        BitWriter out[3];
        for (int c = 0; c < 3; ++c) out[c].p = own.data.get() + most_bytes * size_t(c);
        for (int y = y0; y < y1; ++y) {
            const uint8_t* px = &bgra[size_t(y) * size_t(w) * 4];
            for (int x = 0; x < w; ++x, px += 4) {
                rows.cur[0][x] = px[1];
                rows.cur[1][x] = uint8_t(px[2] - px[1] + 128);
                rows.cur[2][x] = uint8_t(px[0] - px[1] + 128);
            }
            for (int c = 0; c < 3; ++c) {
                uint8_t *cur = rows.cur[c], *up = rows.up[c];
                if (y == y0)   // nothing above: the row is predicted from the left
                    for (int x = 0; x < w; ++x) up[x] = x ? cur[x - 1] : 128;
                cur[-1] = up[-1] = up[0];
                for (int x = 0; x < w; ++x) {
                    const int8_t e = int8_t(cur[x] - predict(cur[x - 1], up[x], up[x - 1]));
                    folded[size_t(x)] = uint8_t((e << 1) ^ (e >> 7));
                }
                for (int x = 0; x < w; x += kGroup) {
                    const uint8_t* z = &folded[size_t(x)];
                    int sum = 0, most = 0;
                    for (int i = 0; i < kGroup; ++i) sum += z[i], most = std::max<int>(most, z[i]);
                    int k = sum < 12 ? 0 : std::min(7, int(std::bit_width(unsigned(sum * 11 / 256))));   // 2^k near 0.69 x the mean
                    while ((most >> k) > kMaxQuotient) ++k;
                    out[c].put(uint64_t(k), 3);
                    for (int i = 0; i < kGroup; ++i) {
                        const int q = z[i] >> k;
                        out[c].put(((uint64_t(z[i] & ((1 << k) - 1)) << 1) | 1) << q, q + 1 + k);
                    }
                }
                std::swap(rows.cur[c], rows.up[c]);
            }
        }
        std::vector<uint8_t>& part = parts[size_t(s)];
        size_t bytes = 0;
        for (int c = 0; c < 3; ++c) {
            out[c].end();
            lengths[size_t(s)][size_t(c)] = uint32_t(out[c].p - (own.data.get() + most_bytes * size_t(c)));
            bytes += lengths[size_t(s)][size_t(c)];
        }
        part.reserve(bytes);
        for (int c = 0; c < 3; ++c) part.insert(part.end(), own.data.get() + most_bytes * size_t(c), out[c].p);
    });
    size_t at = kHeader + lengths.size() * sizeof(Lengths), total = at;
    for (const auto& part : parts) total += part.size();
    std::vector<uint8_t> file(total);
    const int32_t size[2] = {w, h};
    std::memcpy(&file[0], kMagic, 4);
    std::memcpy(&file[4], size, 8);
    std::memcpy(&file[kHeader], lengths.data(), lengths.size() * sizeof(Lengths));
    for (auto& part : parts) {
        std::memcpy(&file[at], part.data(), part.size());
        at += part.size();
        std::vector<uint8_t>().swap(part);
    }
    return file;
}

std::vector<uint8_t> decode_preview(std::vector<uint8_t> file, int w, int h) {
    if (w <= 0 || h <= 0) throw std::runtime_error("preview size");
    const int strips = strips_of(h);
    std::vector<Lengths> lengths(static_cast<size_t>(strips));
    const size_t head = kHeader + lengths.size() * sizeof(Lengths), whole = file.size();
    int32_t size[2];
    if (whole < head || std::memcmp(file.data(), kMagic, 4) != 0) throw std::runtime_error("preview header");
    std::memcpy(size, &file[4], 8);
    if (size[0] != w || size[1] != h) throw std::runtime_error("preview size");
    std::memcpy(lengths.data(), &file[kHeader], lengths.size() * sizeof(Lengths));
    std::vector<uint64_t> starts;
    uint64_t at = head;
    for (const Lengths& l : lengths) {
        starts.push_back(at);
        at += uint64_t(l[0]) + l[1] + l[2];
    }
    if (at != whole) throw std::runtime_error("preview length");
    file.resize(whole + kPad);
    std::vector<uint8_t> bgra(size_t(w) * size_t(h) * 4);
    for_strips<Nothing>(strips, [&](int s, Nothing&) {
        const int y0 = s * kStripRows, y1 = std::min(h, y0 + kStripRows);
        Rows rows(w);
        std::vector<uint8_t> folded[3];
        BitReader in[3];
        const uint8_t* ends[3];
        const uint8_t* p = file.data() + starts[size_t(s)];
        for (int c = 0; c < 3; ++c) {
            folded[c].resize(size_t(w) + kGroup);
            in[c].p = p;
            ends[c] = p += lengths[size_t(s)][size_t(c)];
        }
        const uint8_t *z0 = folded[0].data(), *z1 = folded[1].data(), *z2 = folded[2].data();
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; x += kGroup) {
                BitReader a = in[0], b = in[1], d = in[2];   // the three streams side by side: the processor works on them at once
                if (a.at() > ends[0] || b.at() > ends[1] || d.at() > ends[2]) throw std::runtime_error("preview cut");   // no group begins past the padding
                const int ka = a.parameter(), kb = b.parameter(), kd = d.parameter();
                for (int i = x; i < x + kGroup; ++i) {
                    folded[0][size_t(i)] = uint8_t(a.value(ka));
                    folded[1][size_t(i)] = uint8_t(b.value(kb));
                    folded[2][size_t(i)] = uint8_t(d.value(kd));
                }
                in[0] = a, in[1] = b, in[2] = d;
            }
            uint8_t *c0 = rows.cur[0], *c1 = rows.cur[1], *c2 = rows.cur[2];
            if (y == y0) {
                for (int c = 0; c < 3; ++c) {
                    int left = 128, up_left = 128;
                    for (int x = 0; x < w; ++x) {
                        const int up = left;
                        left = uint8_t(predict(left, up, up_left) + unfold(folded[c][size_t(x)]));
                        up_left = up;
                        rows.cur[c][x] = uint8_t(left);
                    }
                }
            } else {
                const uint8_t *u0 = rows.up[0], *u1 = rows.up[1], *u2 = rows.up[2];
                int l0 = u0[0], l1 = u1[0], l2 = u2[0], ul0 = l0, ul1 = l1, ul2 = l2;
                for (int x = 0; x < w; ++x) {
                    l0 = uint8_t(predict(l0, u0[x], ul0) + unfold(z0[x]));
                    l1 = uint8_t(predict(l1, u1[x], ul1) + unfold(z1[x]));
                    l2 = uint8_t(predict(l2, u2[x], ul2) + unfold(z2[x]));
                    ul0 = u0[x], ul1 = u1[x], ul2 = u2[x];
                    c0[x] = uint8_t(l0), c1[x] = uint8_t(l1), c2[x] = uint8_t(l2);
                }
            }
            uint8_t* px = &bgra[size_t(y) * size_t(w) * 4];
            for (int x = 0; x < w; ++x, px += 4) {
                px[0] = uint8_t(c2[x] + c0[x] - 128);
                px[1] = c0[x];
                px[2] = uint8_t(c1[x] + c0[x] - 128);
                px[3] = 255;
            }
            for (int c = 0; c < 3; ++c) std::swap(rows.cur[c], rows.up[c]);
        }
        for (int c = 0; c < 3; ++c)
            if (in[c].at() != ends[c]) throw std::runtime_error("preview stream");   // whole streams end where their lengths say
    });
    return bgra;
}

}  // namespace otaru::app
