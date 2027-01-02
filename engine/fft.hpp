#pragma once
#include "engine/gpu/vk.hpp"

#include <memory>
#include <vector>

namespace otaru {

int fft_size(int n);   // smallest 2^a 3^b 5^c >= n (n >= 1); std::invalid_argument for n < 1 or n > 2^30

// In-place 2D complex FFT of a Memory::Device buffer of ny*nx complex64 (re, im interleaved, row-major, ny rows of
// nx), nx and ny of the form 2^a 3^b 5^c >= 1; otherwise std::invalid_argument. numpy.fft.fft2 sign convention.
// Mixed-radix Stockham (P5-R9): rows, then columns; per axis the stages of radix 5, then 3, then 2, one dispatch per
// stage that reads and writes the whole grid once, ping-ponging with an owned Device scratch buffer (grown on demand).
// After an odd stage count of an axis its last stage runs in place (the last of an axis, where each invocation writes
// exactly the elements it reads), so the result always lands in `data` without a copy. The twiddles and the r-point
// DFT constants are computed on the CPU in double and rounded to float, in a Device table per (axis length, direction)
// that is cached. The buffer may be larger.
//
// lines (the mist's, engine/mist.hpp: it does its columns as rows of a small buffer, so it never needs a scratch as
// large as its grid): the 1D FFTs of `count` contiguous rows of length n in place, n of the form 2^a 3^b 5^c >= 2. All
// the stages of a row run in shared memory, one dispatch (fft_line.comp, the same stages and twiddle tables), when
// n <= line_max(); longer rows take the per-stage Stockham passes above, kBand bytes of rows at a time.
class Fft2d {
public:
    static constexpr int kLineMax = 6144;   // fft_line.comp's shared array, complex64
    static constexpr VkDeviceSize kBand = VkDeviceSize(64) << 20;

    explicit Fft2d(gpu::Context& ctx);   // ctx must outlive the Fft2d
    void forward(gpu::Buffer& data, int nx, int ny);
    void inverse(gpu::Buffer& data, int nx, int ny);   // includes the 1/(nx*ny) scale (numpy.fft.ifft2)
    void lines(gpu::Buffer& data, int n, int count, bool inverse, float scale = 1.0f);   // the result times scale
    // The rows of n complex64 that kBand holds (at least 1), and the scratch bytes lines(n, count) needs
    static int band_rows(int n) { return kBand > row_bytes(n) ? int(kBand / row_bytes(n)) : 1; }
    static VkDeviceSize lines_scratch(int n, int count, int line_max) {
        return n <= line_max ? 0 : VkDeviceSize(count < band_rows(n) ? count : band_rows(n)) * row_bytes(n);
    }
    // The longest line fft_line.comp takes: its shared array (6144 complex64 = 48 KiB) when the device's
    // maxComputeSharedMemorySize holds it and the device takes its 512-invocation workgroup (maxComputeWorkGroupInvocations
    // and maxComputeWorkGroupSize[0] >= 512), else 0 (every pass then takes the per-stage fallback).
    int line_max() const { return line_ ? kLineMax : 0; }
    VkDeviceSize scratch_bytes() const { return tmp_ ? tmp_->size() : 0; }
    void reserve_scratch(VkDeviceSize bytes);   // grown to bytes, the smaller one freed first
    // Frees the scratch buffer (the twiddle tables stay); the next transform allocates it again (plan 23b, P23b-R3).
    void release_scratch() { tmp_.reset(); }

private:
    struct Table {
        int n;
        bool inverse;
        std::unique_ptr<gpu::Buffer> buf;
    };
    static VkDeviceSize row_bytes(int n) { return VkDeviceSize(n) * 2 * sizeof(float); }
    void run(gpu::Buffer& data, int nx, int ny, bool inverse);
    // The 1D FFTs of `lines` rows of length n (radices rad, twiddle table tw) of data from row `first` on, in place, one
    // fft_stockham dispatch per stage with tmp_ (at least those rows) as the ping-pong partner, the last stage scaled.
    // columns: along y of an n-row grid of `lines` columns instead (first 0).
    void stages(gpu::Buffer& data, int first, int n, int lines, bool columns, const std::vector<int>& rad, gpu::Buffer& tw,
                float scale);
    gpu::Buffer& table(int n, const std::vector<int>& radices, bool inverse);
    gpu::Context& ctx_;
    gpu::Kernel stage_;
    std::unique_ptr<gpu::Kernel> line_;   // null when the device's shared memory is smaller than fft_line.comp's array
    std::unique_ptr<gpu::Buffer> tmp_;    // ping-pong partner of data
    std::vector<Table> tw_;               // twiddle tables in use
};

}  // namespace otaru
