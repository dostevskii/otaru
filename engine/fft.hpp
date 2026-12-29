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
// The transposed path (plan 23, P23-R8; the mist uses it for every render): forward_t leaves the spectrum TRANSPOSED in
// `data` (nx rows of ny: frequency (ky, kx) at kx * ny + ky), inverse_t takes that layout and returns the natural one
// with the 1/(nx*ny) scale. forward_t = FFTs along x (the rows) -> transpose -> FFTs along y (now rows); inverse_t = along y
// -> transpose -> along x. A row pass runs all its stages in shared memory, one dispatch (fft_line.comp, the same stages
// and twiddle tables), when its line length n <= line_max(); a longer line falls back to the per-stage Stockham passes
// above. The transpose (transpose.comp) writes into the scratch buffer, so the memory is the same as forward / inverse.
class Fft2d {
public:
    explicit Fft2d(gpu::Context& ctx);   // ctx must outlive the Fft2d
    void forward(gpu::Buffer& data, int nx, int ny);
    void inverse(gpu::Buffer& data, int nx, int ny);   // includes the 1/(nx*ny) scale (numpy.fft.ifft2)
    void forward_t(gpu::Buffer& data, int nx, int ny);   // natural ny x nx in, the transposed spectrum (nx x ny) out
    void inverse_t(gpu::Buffer& data, int nx, int ny);   // transposed spectrum in, natural ny x nx out, 1/(nx*ny) scaled
    // The longest line fft_line.comp takes: its shared array (6144 complex64 = 48 KiB) when the device's
    // maxComputeSharedMemorySize holds it and the device takes its 512-invocation workgroup (maxComputeWorkGroupInvocations
    // and maxComputeWorkGroupSize[0] >= 512), else 0 (every pass then takes the per-stage fallback).
    int line_max() const { return line_ ? kLineMax : 0; }
    // Frees the scratch buffer (the twiddle tables stay); the next transform allocates it again (plan 23b, P23b-R3).
    void release_scratch() { tmp_.reset(); }

private:
    static constexpr int kLineMax = 6144;   // fft_line.comp's shared array, complex64
    struct Table {
        int n;
        bool inverse;
        std::unique_ptr<gpu::Buffer> buf;
    };
    void run(gpu::Buffer& data, int nx, int ny, bool inverse);
    void run_t(gpu::Buffer& data, int nx, int ny, bool inverse);
    // The 1D FFTs of `lines` contiguous rows of length n (radices rad, twiddle table tw) from src into dst (src == dst
    // allowed; src is scratch afterwards), the last stage scaled: one fft_line dispatch when n <= line_max(), else
    // stages() with tmp_ as the partner.
    void rows(gpu::Buffer& src, gpu::Buffer& dst, int n, int lines, const std::vector<int>& rad, gpu::Buffer& tw,
              float scale);
    // The same, one fft_stockham dispatch per stage (columns: along y of an n-row grid of `lines` columns instead), with
    // partner as the ping-pong buffer when src == dst.
    void stages(gpu::Buffer& src, gpu::Buffer& dst, gpu::Buffer& partner, int n, int lines, bool columns,
                const std::vector<int>& rad, gpu::Buffer& tw, float scale);
    gpu::Buffer& table(int n, const std::vector<int>& radices, bool inverse);
    gpu::Buffer& scratch(VkDeviceSize bytes);   // tmp_, grown to bytes
    gpu::Context& ctx_;
    gpu::Kernel stage_, transpose_;
    std::unique_ptr<gpu::Kernel> line_;   // null when the device's shared memory is smaller than fft_line.comp's array
    std::unique_ptr<gpu::Buffer> tmp_;    // ping-pong partner of data; the transpose target of the transposed path
    std::vector<Table> tw_;               // twiddle tables in use
};

}  // namespace otaru
