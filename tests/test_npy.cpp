#include "check.hpp"
#include "engine/ndarray.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// Writes a v1.0 npy file by hand: preamble + padded header + raw payload.
static void write_raw_npy(const fs::path& p, std::string header, const void* payload, size_t bytes) {
    size_t total = 10 + header.size() + 1;
    header.append((64 - total % 64) % 64, ' ');
    header += '\n';
    std::ofstream f(p, std::ios::binary);
    f.write("\x93NUMPY\x01\x00", 8);
    const uint16_t len = static_cast<uint16_t>(header.size());
    f.write(reinterpret_cast<const char*>(&len), 2);
    f.write(header.data(), static_cast<std::streamsize>(header.size()));
    f.write(static_cast<const char*>(payload), static_cast<std::streamsize>(bytes));
}

template <class F>
static bool throws_runtime_error(F f) {
    try { f(); } catch (const std::runtime_error&) { return true; } catch (...) {}
    return false;
}

int main() {
    using namespace otaru;
    const fs::path tmp = fs::temp_directory_path() / "otaru-test-npy";
    fs::remove_all(tmp);
    fs::create_directories(tmp);

    // 1) round trip
    std::vector<float> v(18);
    std::iota(v.begin(), v.end(), 0.0f);
    write_npy(tmp / "rt.npy", {2, 3, 3}, v);
    auto a = read_npy(tmp / "rt.npy");
    CHECK(a.shape == std::vector<size_t>{2, 3, 3});
    CHECK_EQ(a.size(), 18u);
    CHECK_EQ(a.at(1, 2, 2), 17.0);
    CHECK_EQ(a.at(1, 0, 1), 10.0);
    CHECK_EQ(fs::file_size(tmp / "rt.npy") % 64, (18u * 4u) % 64);  // data offset multiple of 64

    // 2) f2 bytes
    const uint16_t h[3] = {0x3C00, 0xC000, 0x7BFF};
    write_raw_npy(tmp / "f2.npy", "{'descr': '<f2', 'fortran_order': False, 'shape': (3,), }", h, sizeof h);
    auto f2 = read_npy(tmp / "f2.npy");
    CHECK_EQ(f2.at(0), 1.0);
    CHECK_EQ(f2.at(1), -2.0);
    CHECK_EQ(f2.at(2), 65504.0);
    CHECK_EQ(half_to_double(0x0001), std::ldexp(1.0, -24));
    CHECK_EQ(half_to_double(0x03FF), 1023.0 * std::ldexp(1.0, -24));
    CHECK_EQ(half_to_double(0x0400), std::ldexp(1.0, -14));
    CHECK_EQ(half_to_double(0x0000), 0.0);
    CHECK(std::signbit(half_to_double(0x8000)));
    CHECK(std::isinf(half_to_double(0x7C00)) && half_to_double(0x7C00) > 0);
    CHECK(std::isinf(half_to_double(0xFC00)) && half_to_double(0xFC00) < 0);
    CHECK(std::isnan(half_to_double(0x7E00)));
    // the same bytes as u2 (grain_counts.npy): plain uint16
    write_raw_npy(tmp / "u2.npy", "{'descr': '<u2', 'fortran_order': False, 'shape': (3,), }", h, sizeof h);
    auto u2 = read_npy(tmp / "u2.npy");
    CHECK_EQ(u2.at(0), 15360.0);
    CHECK_EQ(u2.at(1), 49152.0);
    CHECK_EQ(u2.at(2), 31743.0);

    // 3) f8
    const double d[2] = {0.1, -1e300};
    write_raw_npy(tmp / "f8.npy", "{'descr': '<f8', 'fortran_order': False, 'shape': (2,), }", d, sizeof d);
    auto f8 = read_npy(tmp / "f8.npy");
    CHECK_EQ(f8.at(0), 0.1);
    CHECK_EQ(f8.at(1), -1e300);

    // scalar shape () and 2-D indexing
    const float one = 5.0f;
    write_raw_npy(tmp / "sc.npy", "{'descr': '<f4', 'fortran_order': False, 'shape': (), }", &one, sizeof one);
    auto sc = read_npy(tmp / "sc.npy");
    CHECK(sc.shape.empty());
    CHECK_EQ(sc.size(), 1u);
    CHECK_EQ(sc.at(0), 5.0);
    write_npy(tmp / "m.npy", {2, 3}, std::span<const float>(v).first(6));
    CHECK_EQ(read_npy(tmp / "m.npy").at(1, 2), 5.0);

    // 4) 5) 6) errors
    const float z[2] = {0, 0};
    write_raw_npy(tmp / "fo.npy", "{'descr': '<f4', 'fortran_order': True, 'shape': (2,), }", z, sizeof z);
    CHECK(throws_runtime_error([&] { read_npy(tmp / "fo.npy"); }));
    write_raw_npy(tmp / "be.npy", "{'descr': '>f4', 'fortran_order': False, 'shape': (2,), }", z, sizeof z);
    CHECK(throws_runtime_error([&] { read_npy(tmp / "be.npy"); }));
    write_raw_npy(tmp / "i4.npy", "{'descr': '<i4', 'fortran_order': False, 'shape': (2,), }", z, sizeof z);
    CHECK(throws_runtime_error([&] { read_npy(tmp / "i4.npy"); }));
    write_raw_npy(tmp / "sz.npy", "{'descr': '<f4', 'fortran_order': False, 'shape': (3,), }", z, sizeof z);
    CHECK(throws_runtime_error([&] { read_npy(tmp / "sz.npy"); }));
    CHECK(throws_runtime_error([&] { read_npy(tmp / "missing.npy"); }));

    // 7) real spectral LUT
    auto lut = read_npy(data_dir() / "luts/spectral_upsampling/hanatos2025_irradiance_xy_tc.npy");
    CHECK(lut.shape == std::vector<size_t>{192, 192, 81});
    CHECK_EQ(lut.at(0, 0, 40), 0.00788116455078125);
    CHECK_EQ(lut.at(96, 96, 40), 0.3349609375);
    CHECK_EQ(lut.at(191, 191, 80), 2.4437904357910156e-06);
    CHECK_EQ(lut.at(10, 150, 0), 13.6328125);

    fs::remove_all(tmp);
    return check_result();
}
