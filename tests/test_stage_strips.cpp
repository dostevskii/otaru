// stage_strips (plan 17b review I1): the Pipeline's Host staging buffer holds at most Pipeline::kStageBytes (64 MiB) and
// moves a larger picture in strips without changing a byte. A 2400x2400 input (65.9 MiB: two strips, the second 2 MB):
// set_input, render_gpu and read_output raise the context's Host peak by at most 64 MiB, the Device input holds exactly
// the bytes given, and read_output gives exactly the bytes of output(). Oracle-free.
// Plan 17c task 2 (P17c-R2, R4, R10): code_value is float(c) / 65535.0f for every code, and set_input_codes (the codes up
// through the strips, widen.comp's 65,536-float table) leaves the Device input bit for bit code_value of each code: all
// 65,536 codes, odd sizes (half a last word), a 3500x3500 picture whose codes need two strips, and a render and a
// downscale of it the same bytes as set_input of the widened floats.
// Plan 17d task 2 (P17d-R5, R9): set_input_fill (a picture's floats made by raw::to_aces_into on every core straight into the
// staging buffer, strip by strip) leaves the Device input set_input of those floats, byte for byte: all 16-bit codes, odd sizes,
// three strips cut on pixels (Host peak within kStageBytes + 1 MiB), a fill that throws in its second strip, and a render.
// Plan 17d task 4: --files <picture>... is picture_render_same (file_render_same below).
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/code_value.hpp"
#include "engine/geometry.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "raw/image_decode.hpp"
#include "raw/image_meta.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

// The Device buffer's first `bytes` copied whole into a new Host buffer (not through the Pipeline's staging).
std::vector<unsigned char> device_bytes(otaru::gpu::Context& ctx, const otaru::gpu::Buffer& b, size_t bytes) {
    otaru::gpu::Buffer host(ctx, bytes);
    otaru::gpu::copy_buffer(ctx, const_cast<otaru::gpu::Buffer&>(b), host, bytes);
    const auto* p = static_cast<const unsigned char*>(host.data());
    return {p, p + bytes};
}

std::vector<float> widened(const std::vector<uint16_t>& codes) {
    std::vector<float> f(codes.size());
    for (size_t i = 0; i < codes.size(); ++i) f[i] = otaru::code_value(codes[i]);
    return f;
}

std::vector<uint16_t> random_codes(size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> u(0, 65535);
    std::vector<uint16_t> c(n);
    for (auto& v : c) v = uint16_t(u(rng));
    return c;
}

// The Device input after set_input_codes is code_value of each code, byte for byte.
bool input_is_widened(otaru::gpu::Context& ctx, const otaru::Pipeline& pipe, const std::vector<uint16_t>& codes) {
    const std::vector<float> want = widened(codes);
    const auto dev = device_bytes(ctx, pipe.input(), want.size() * sizeof(float));
    return std::memcmp(dev.data(), want.data(), dev.size()) == 0;
}

// Plan 17d (P17d-R5): a made-up picture transform (tables of 2^bits entries, a mixing 3x3); fixed, so the floats are fixed
otaru::PictureTransform test_transform(int bits) {
    otaru::PictureTransform t;
    const size_t n = size_t(1) << bits;
    for (size_t k = 0; k < 3; ++k) {
        t.lut[k].resize(n);
        for (size_t c = 0; c < n; ++c) t.lut[k][c] = float(std::pow(double(c) / double(n - 1), 2.2 + 0.1 * double(k)) * 1.7 - 0.01);
    }
    t.to_aces = {0.71, 0.2, 0.09, -0.04, 1.03, 0.01, 0.02, -0.11, 1.09};
    return t;
}

// The reference floats: picture_value of each sample (P17d-R4's one expression)
template <class T>
std::vector<float> picture_floats(const std::vector<T>& codes, const otaru::PictureTransform& t) {
    std::vector<float> f(codes.size());
    for (size_t i = 0; i < codes.size(); ++i) f[i] = otaru::picture_value(t, codes.data() + (i - i % 3), int(i % 3));
    return f;
}

template <class T>
std::vector<T> random_picture(size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> u(0, int(std::numeric_limits<T>::max()));
    std::vector<T> c(n);
    for (auto& v : c) v = T(u(rng));
    return c;
}

// set_input_fill through raw::to_aces_into on every core (the app's fill); the strips it was given are recorded
template <class T>
void fill_input(otaru::Pipeline& pipe, const std::vector<T>& codes, const otaru::PictureTransform& t, int w, int h,
                std::vector<std::pair<size_t, size_t>>* strips = nullptr) {
    pipe.set_input_fill(w, h, std::nullopt, [&](size_t first, size_t count, float* out) {
        if (strips) strips->emplace_back(first, count);
        otaru::raw::to_aces_into(std::span<const T>(codes), t, first, count, out, 0);
    });
}

// The Device inputs of set_input_fill and of set_input of the floats are the same bytes (one pipeline, one after the other)
template <class T>
bool fill_is_set_input(otaru::gpu::Context& ctx, otaru::Pipeline& pipe, const std::vector<T>& codes,
                       const otaru::PictureTransform& t, int w, int h) {
    fill_input(pipe, codes, t, w, h);
    if (pipe.width() != w || pipe.height() != h) return false;
    const size_t bytes = codes.size() * sizeof(float);
    const auto filled = device_bytes(ctx, pipe.input(), bytes);
    pipe.set_input(picture_floats(codes, t), w, h);
    const auto set = device_bytes(ctx, pipe.input(), bytes);
    return std::memcmp(filled.data(), set.data(), bytes) == 0;
}

void code_value_exact() {
    int bad = 0;
    for (uint32_t c = 0; c <= 65535; ++c)
        if (std::bit_cast<uint32_t>(otaru::code_value(uint16_t(c))) != std::bit_cast<uint32_t>(float(c) / 65535.0f)) ++bad;
    CHECK_EQ(bad, 0);
    CHECK(otaru::code_value(0) == 0.0f);
    CHECK(otaru::code_value(65535) == 1.0f);
}

// Plan 17d task 4 (picture_render_same): a picture file rendered the app's way - decode_as_shot keeps its codes, and
// RenderThread::load_inputs's input: the fill (with_samples into to_aces_into), or through a geometry apply_geometry_samples - and the
// way of plan 17c - decode_image_codes, to_aces, set_input of those floats or of apply_geometry<float> of them - gives the same output bytes.
bool file_render_same(otaru::gpu::Context& ctx, const otaru::Baked& baked, const std::filesystem::path& p) {
    const otaru::raw::LinearImage img = otaru::raw::decode_as_shot(p);
    const otaru::raw::ImageCodes c = otaru::raw::decode_image_codes(p);
    otaru::raw::InputTransform t = otaru::raw::input_transform(c.icc, c.bits, c.exif.colour_space, c.exif.interop_r03);
    otaru::raw::undo_tone(t);   // as decode_as_shot
    const std::vector<float> old = otaru::raw::to_aces(c.rgb, t);
    const bool codes = img.rgb.empty() && img.picture && (c.bits == 8 ? !img.codes8.empty() : !img.codes.empty());
    bool same = img.width == c.width && img.height == c.height && img.as_shot_xy == t.white_xy;
    otaru::Geometry crop;   // a turn, a mirror, a straighten and a crop
    crop.turn = 1, crop.mirror = true, crop.angle = 7.3, crop.cx = 0.45, crop.cy = 0.55, crop.w = 0.7, crop.h = 0.6;
    for (const otaru::Geometry& g : {otaru::Geometry{}, crop}) {
        otaru::Pipeline a(ctx, baked), b(ctx, baked);
        a.configure(otaru::RenderSettings{});
        b.configure(otaru::RenderSettings{});
        const otaru::PxSize o = otaru::geometry_size(c.width, c.height, g);
        if (g.identity()) {
            a.set_input_fill(img.width, img.height, img.as_shot_xy, [&](size_t first, size_t count, float* out) {
                otaru::raw::with_samples(img, [&](auto s) {
                    if constexpr (!std::is_floating_point_v<typename decltype(s.px)::value_type>)
                        otaru::raw::to_aces_into(s.px, *s.picture, first, count, out, 0);
                });
            });
            b.set_input(old, c.width, c.height, t.white_xy);
        } else {
            a.set_input(otaru::raw::with_samples(img, [&](auto s) { return otaru::apply_geometry_samples(s, img.width, img.height, g); }),
                        o.w, o.h, img.as_shot_xy);
            b.set_input(otaru::apply_geometry<float>(old, c.width, c.height, 3, g), o.w, o.h, t.white_xy);
        }
        a.render_gpu();
        b.render_gpu();
        std::vector<float> oa(size_t(o.w) * size_t(o.h) * 3), ob(oa.size());
        a.read_output(oa);
        b.read_output(ob);
        double mean = 0;   // a picture, not an empty output alike on both sides
        for (float v : oa) mean += double(v) / double(oa.size());
        const bool one = std::memcmp(oa.data(), ob.data(), oa.size() * sizeof(float)) == 0 && std::isfinite(mean) && mean > 0.01;
        std::printf("picture_render_same %s: %dx%d %d-bit, %s %dx%d, codes kept %s, output mean %.4f %s\n", p.filename().string().c_str(),
                    img.width, img.height, c.bits, g.identity() ? "whole" : "cropped", o.w, o.h, codes ? "yes" : "NO", mean,
                    one ? "same" : "DIFFERENT");
        same = same && one;
    }
    return codes && same;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--files") == 0) {   // picture_render_same <file>...: each that exists (a sample may be absent)
        try {
            const auto baked = otaru::load_baked(otaru::data_root());
            otaru::gpu::Context ctx(true);
            int done = 0;
            for (int i = 2; i < argc; ++i) {
                if (!std::filesystem::exists(argv[i])) {
                    std::printf("picture_render_same: %s absent\n", argv[i]);
                    continue;
                }
                CHECK(file_render_same(ctx, baked, argv[i]));
                ++done;
            }
            CHECK(done >= 1);
            CHECK(ctx.validation_errors() == 0);
        } catch (const std::exception& e) {
            std::printf("picture_render_same: %s\n", e.what());
            return 1;
        }
        return check_result();
    }
    try {
        code_value_exact();
        const auto baked = otaru::load_baked(otaru::data_root());
        otaru::gpu::Context ctx(true);
        {
            constexpr int w = 2400, h = 2400;
            constexpr size_t n = size_t(w) * h * 3;
            static_assert(n * sizeof(float) > size_t(otaru::Pipeline::kStageBytes), "the picture must need more than one strip");
            std::vector<float> in(n);
            for (size_t i = 0; i < n; ++i) in[i] = 0.02f + float(i % 99991) * 4e-6f + float(i / 99991) * 1e-7f;   // no two strips alike
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(otaru::RenderSettings{});
            ctx.flush();
            ctx.reset_peaks();
            const uint64_t host0 = ctx.counters().host_bytes;
            pipe.set_input(in, w, h);
            pipe.render_gpu();
            std::vector<float> out(n);
            pipe.read_output(out);
            const uint64_t grown = ctx.counters().host_peak - host0;
            std::printf("stage_strips: %dx%d, %zu bytes; Host peak grew %llu bytes (limit %llu)\n", w, h, n * sizeof(float),
                        static_cast<unsigned long long>(grown), static_cast<unsigned long long>(otaru::Pipeline::kStageBytes));
            CHECK(grown <= uint64_t(otaru::Pipeline::kStageBytes));
            const auto dev_in = device_bytes(ctx, pipe.input(), n * sizeof(float));
            CHECK(std::memcmp(dev_in.data(), in.data(), dev_in.size()) == 0);
            const auto dev_out = device_bytes(ctx, pipe.output(), n * sizeof(float));
            CHECK(std::memcmp(dev_out.data(), out.data(), dev_out.size()) == 0);
        }
        {   // widen_all_codes: 256 x 256 x 3, every code three times
            std::vector<uint16_t> codes(size_t(256) * 256 * 3);
            for (size_t i = 0; i < codes.size(); ++i) codes[i] = uint16_t(i % 65536);
            otaru::Pipeline pipe(ctx, baked);
            pipe.set_input_codes(codes, 256, 256);
            CHECK(input_is_widened(ctx, pipe, codes));
            CHECK(pipe.width() == 256 && pipe.height() == 256);
        }
        {   // widen_odd: 9 and 45 codes leave half a last word; widths not a multiple of 16
            otaru::Pipeline pipe(ctx, baked);
            unsigned seed = 11;
            for (const auto& [w, h] : {std::pair{1, 1}, std::pair{3, 5}, std::pair{17, 1}}) {
                const std::vector<uint16_t> codes = random_codes(size_t(w) * size_t(h) * 3, seed++);
                pipe.set_input_codes(codes, w, h);
                CHECK(input_is_widened(ctx, pipe, codes));
            }
            bool threw = false;
            try {
                pipe.set_input_codes(std::vector<uint16_t>(5), 1, 2);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            CHECK(threw);
        }
        {   // widen_strips: 3500 x 3500, the codes (73.5 MB) need two strips; a gradient over every code
            constexpr int w = 3500, h = 3500;
            constexpr size_t n = size_t(w) * h * 3;
            static_assert(n * sizeof(uint16_t) > size_t(otaru::Pipeline::kStageBytes), "the codes must need more than one strip");
            std::vector<uint16_t> codes(n);
            for (size_t i = 0; i < n; ++i) codes[i] = uint16_t(uint64_t(i) * 65535 / (n - 1));
            otaru::Pipeline pipe(ctx, baked);
            ctx.flush();
            ctx.reset_peaks();
            const uint64_t host0 = ctx.counters().host_bytes;
            pipe.set_input_codes(codes, w, h);
            ctx.flush();
            const uint64_t grown = ctx.counters().host_peak - host0;
            const uint64_t limit = uint64_t(otaru::Pipeline::kStageBytes) + (uint64_t(1) << 20);
            std::printf("widen_strips: %dx%d, %zu code bytes; Host peak grew %llu bytes (limit %llu)\n", w, h,
                        n * sizeof(uint16_t), static_cast<unsigned long long>(grown), static_cast<unsigned long long>(limit));
            CHECK(grown <= limit);
            CHECK(input_is_widened(ctx, pipe, codes));
        }
        {   // codes_render_same: set_input_codes and set_input of the widened floats render the same bytes
            constexpr int w = 64, h = 48;
            const std::vector<uint16_t> codes = random_codes(size_t(w) * h * 3, 5);
            const std::vector<float> f = widened(codes);
            otaru::Pipeline a(ctx, baked), b(ctx, baked);
            a.configure(otaru::RenderSettings{});
            b.configure(otaru::RenderSettings{});
            a.set_input_codes(codes, w, h);
            b.set_input(f, w, h);
            a.render_gpu();
            b.render_gpu();
            std::vector<float> oa(f.size()), ob(f.size());
            a.read_output(oa);
            b.read_output(ob);
            CHECK(std::memcmp(oa.data(), ob.data(), oa.size() * sizeof(float)) == 0);
            otaru::Pipeline da(ctx, baked), db(ctx, baked);
            da.set_input_downscaled(a, 32);
            db.set_input_downscaled(b, 32);
            CHECK(da.width() == db.width() && da.height() == db.height());
            const size_t bytes = size_t(da.width()) * size_t(da.height()) * 3 * sizeof(float);
            const auto ia = device_bytes(ctx, da.input(), bytes), ib = device_bytes(ctx, db.input(), bytes);
            CHECK(std::memcmp(ia.data(), ib.data(), bytes) == 0);
        }
        // Plan 17d task 2 (P17d-R5): set_input_fill leaves the Device input set_input of the fill's floats, byte for byte
        const otaru::PictureTransform t8 = test_transform(8), t16 = test_transform(16);
        {   // fill_all: 256 x 256 16-bit, every code
            std::vector<uint16_t> codes(size_t(256) * 256 * 3);
            for (size_t i = 0; i < codes.size(); ++i) codes[i] = uint16_t(i % 65536);
            otaru::Pipeline pipe(ctx, baked);
            CHECK(fill_is_set_input(ctx, pipe, codes, t16, 256, 256));
        }
        {   // fill_odd: 1 x 1, 3 x 5, 17 x 1 of random 8-bit codes
            otaru::Pipeline pipe(ctx, baked);
            unsigned seed = 31;
            for (const auto& [w, h] : {std::pair{1, 1}, std::pair{3, 5}, std::pair{17, 1}})
                CHECK(fill_is_set_input(ctx, pipe, random_picture<uint8_t>(size_t(w) * size_t(h) * 3, seed++), t8, w, h));
        }
        {   // fill_strips: 3500 x 3500 8-bit (147 MB of floats: three strips; 64 MiB is not a whole number of pixels)
            constexpr int w = 3500, h = 3500;
            constexpr size_t px = size_t(w) * h;
            static_assert(px * 12 > 2 * size_t(otaru::Pipeline::kStageBytes), "the floats must need three strips");
            static_assert(size_t(otaru::Pipeline::kStageBytes) % 12 != 0, "a strip in bytes would split a pixel");
            const std::vector<uint8_t> codes = random_picture<uint8_t>(px * 3, 41);
            otaru::Pipeline pipe(ctx, baked);
            ctx.flush();
            ctx.reset_peaks();
            const uint64_t host0 = ctx.counters().host_bytes;
            std::vector<std::pair<size_t, size_t>> strips;
            fill_input(pipe, codes, t8, w, h, &strips);
            ctx.flush();
            const uint64_t grown = ctx.counters().host_peak - host0;
            const uint64_t limit = uint64_t(otaru::Pipeline::kStageBytes) + (uint64_t(1) << 20);
            std::printf("fill_strips: %dx%d, %zu strips; Host peak grew %llu bytes (limit %llu)\n", w, h, strips.size(),
                        static_cast<unsigned long long>(grown), static_cast<unsigned long long>(limit));
            CHECK(grown <= limit);
            CHECK_EQ(strips.size(), size_t(3));
            size_t next = 0;
            for (const auto& [first, count] : strips) {   // in order, no gap, no overlap, each within the staging buffer
                CHECK_EQ(first, next);
                CHECK(count > 0 && count * 12 <= size_t(otaru::Pipeline::kStageBytes));
                next = first + count;
            }
            CHECK_EQ(next, px);
            const auto filled = device_bytes(ctx, pipe.input(), px * 12);
            pipe.set_input(picture_floats(codes, t8), w, h);
            const auto set = device_bytes(ctx, pipe.input(), px * 12);
            CHECK(std::memcmp(filled.data(), set.data(), px * 12) == 0);
        }
        {   // fill_throw: a fill that throws in the second strip leaves no input; the next set_input is whole
            constexpr int w = 2400, h = 2400;   // 69 MB of floats: two strips
            const std::vector<uint8_t> codes = random_picture<uint8_t>(size_t(w) * h * 3, 43);
            otaru::Pipeline pipe(ctx, baked);
            bool threw = false;
            try {
                pipe.set_input_fill(w, h, std::nullopt, [&](size_t first, size_t count, float* out) {
                    if (first > 0) throw std::runtime_error("fill_throw");
                    otaru::raw::to_aces_into(std::span<const uint8_t>(codes), t8, first, count, out, 0);
                });
            } catch (const std::runtime_error& e) {
                threw = std::string(e.what()) == "fill_throw";
            }
            CHECK(threw);
            CHECK(pipe.width() == 0 && pipe.height() == 0);
            const std::vector<float> f = picture_floats(codes, t8);
            pipe.set_input(f, w, h);
            CHECK(pipe.width() == w && pipe.height() == h);
            const auto dev = device_bytes(ctx, pipe.input(), f.size() * sizeof(float));
            CHECK(std::memcmp(dev.data(), f.data(), dev.size()) == 0);
        }
        {   // fill_render_same: set_input_fill and set_input of the floats render the same bytes
            constexpr int w = 64, h = 48;
            const std::vector<uint16_t> codes = random_picture<uint16_t>(size_t(w) * h * 3, 47);
            const std::vector<float> f = picture_floats(codes, t16);
            otaru::Pipeline a(ctx, baked), b(ctx, baked);
            a.configure(otaru::RenderSettings{});
            b.configure(otaru::RenderSettings{});
            fill_input(a, codes, t16, w, h);
            b.set_input(f, w, h);
            const auto ia = device_bytes(ctx, a.input(), f.size() * sizeof(float));
            CHECK(std::memcmp(ia.data(), f.data(), ia.size()) == 0);
            a.render_gpu();
            b.render_gpu();
            std::vector<float> oa(f.size()), ob(f.size());
            a.read_output(oa);
            b.read_output(ob);
            CHECK(std::memcmp(oa.data(), ob.data(), oa.size() * sizeof(float)) == 0);
        }
        CHECK(ctx.validation_errors() == 0);
    } catch (const std::exception& e) {
        std::printf("stage_strips: %s\n", e.what());
        return 1;
    }
    return check_result();
}
