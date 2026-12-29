#pragma once
#include <filesystem>
#include <span>

namespace otaru {

// 8bit sRGB PNG (Windows WIC). rgb = H*W*3 float (encoded sRGB). Each value: clip(0,1)*255, then truncated toward
// zero (same as the Python export). Throws std::runtime_error if `path` already exists (it is left untouched) or the
// write fails; the file is written next to `path` under a temporary name and renamed only on success, so a failed
// write never leaves a partial PNG.
// COM: initialised inside this call (CoInitializeEx, apartment-threaded) and uninitialised before returning; if the
// calling thread already initialised COM in another mode, that is kept and left alone. No setup needed by callers.
void write_png8(const std::filesystem::path& path, std::span<const float> rgb, int width, int height);

}  // namespace otaru
