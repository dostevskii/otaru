#pragma once
#include <cstddef>
#include <vector>

namespace otaru {

// C-order array; every value is stored as double.
struct NdArray {
    std::vector<size_t> shape;
    std::vector<double> data;

    size_t size() const {
        size_t n = 1;
        for (size_t s : shape) n *= s;
        return n;
    }
    double at(size_t i) const { return data[i]; }
    double at(size_t i, size_t j) const { return data[i * shape[1] + j]; }
    double at(size_t i, size_t j, size_t k) const { return data[(i * shape[1] + j) * shape[2] + k]; }
};

}  // namespace otaru
