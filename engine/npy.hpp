#pragma once
#include "engine/ndarray.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace otaru {

// IEEE 754 binary16 to double (exact). Handles subnormals, +-0, +-inf, NaN.
double half_to_double(uint16_t h);

// Reads .npy v1.0/v2.0 with dtype '<f2', '<f4', '<f8' or '<u2' (uint16, exact as double). Throws std::runtime_error otherwise.
NdArray read_npy(const std::filesystem::path& p);

// Writes .npy v1.0, dtype '<f4'. data.size() must equal the product of shape.
void write_npy(const std::filesystem::path& p, const std::vector<size_t>& shape, std::span<const float> data);
// The same with dtype '<u2' (plan 17 task 3: the decoded codes of an image file)
void write_npy(const std::filesystem::path& p, const std::vector<size_t>& shape, std::span<const uint16_t> data);

}  // namespace otaru
