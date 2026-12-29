#include "engine/npy.hpp"
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>

namespace otaru {

double half_to_double(uint16_t h) {
    const double sign = (h & 0x8000) ? -1.0 : 1.0;
    const int exp = (h >> 10) & 0x1F;
    const int man = h & 0x3FF;
    if (exp == 0) return sign * std::ldexp(static_cast<double>(man), -24);
    if (exp == 31) return man ? std::nan("") : sign * HUGE_VAL;
    return sign * std::ldexp(static_cast<double>(man | 0x400), exp - 25);
}

namespace {

// Text after `'key':` in the header dict.
std::string dict_value(const std::string& hdr, const std::string& key) {
    const auto k = hdr.find("'" + key + "'");
    if (k == std::string::npos) throw std::runtime_error("npy: missing header key " + key);
    const auto c = hdr.find(':', k);
    if (c == std::string::npos) throw std::runtime_error("npy: malformed header");
    return hdr.substr(c + 1);
}

std::vector<size_t> parse_shape(const std::string& hdr) {
    const std::string v = dict_value(hdr, "shape");
    const auto open = v.find('(');
    const auto close = v.find(')');
    if (open == std::string::npos || close == std::string::npos || close < open)
        throw std::runtime_error("npy: malformed shape");
    std::vector<size_t> shape;
    size_t i = open + 1;
    while (i < close) {
        if (v[i] >= '0' && v[i] <= '9') {
            size_t used = 0;
            shape.push_back(std::stoull(v.substr(i, close - i), &used));
            i += used;
        } else {
            ++i;
        }
    }
    return shape;
}

}  // namespace

NdArray read_npy(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("npy: cannot open " + p.string());
    unsigned char pre[10];
    f.read(reinterpret_cast<char*>(pre), 8);
    if (!f || std::memcmp(pre, "\x93NUMPY", 6) != 0) throw std::runtime_error("npy: bad magic");
    size_t hlen = 0;
    if (pre[6] == 1) {
        f.read(reinterpret_cast<char*>(pre + 8), 2);
        hlen = pre[8] | (pre[9] << 8);
    } else if (pre[6] == 2) {
        unsigned char l[4];
        f.read(reinterpret_cast<char*>(l), 4);
        hlen = l[0] | (l[1] << 8) | (l[2] << 16) | (static_cast<size_t>(l[3]) << 24);
    } else {
        throw std::runtime_error("npy: unsupported version");
    }
    std::string hdr(hlen, '\0');
    f.read(hdr.data(), static_cast<std::streamsize>(hlen));
    if (!f) throw std::runtime_error("npy: truncated header");

    const std::string descr = dict_value(hdr, "descr");
    const auto q = descr.find('\'');
    const auto q2 = q == std::string::npos ? q : descr.find('\'', q + 1);
    if (q2 == std::string::npos) throw std::runtime_error("npy: malformed descr");
    const std::string dt = descr.substr(q + 1, q2 - q - 1);
    size_t width = 0;
    if (dt == "<f2" || dt == "<u2") width = 2;
    else if (dt == "<f4") width = 4;
    else if (dt == "<f8") width = 8;
    else throw std::runtime_error("npy: unsupported dtype " + dt);

    const std::string fo = dict_value(hdr, "fortran_order");
    const auto fo_pos = fo.find_first_not_of(' ');
    if (fo_pos != std::string::npos && fo.compare(fo_pos, 4, "True") == 0)
        throw std::runtime_error("npy: fortran_order not supported");

    NdArray a;
    a.shape = parse_shape(hdr);
    const size_t n = a.size();
    std::vector<char> raw(n * width);
    f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    if (static_cast<size_t>(f.gcount()) != raw.size() || f.peek() != std::ifstream::traits_type::eof())
        throw std::runtime_error("npy: data size does not match shape");

    a.data.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const char* s = raw.data() + i * width;
        if (width == 2) {
            uint16_t h;
            std::memcpy(&h, s, 2);
            a.data[i] = dt == "<u2" ? double(h) : half_to_double(h);
        } else if (width == 4) {
            float x;
            std::memcpy(&x, s, 4);
            a.data[i] = x;
        } else {
            std::memcpy(&a.data[i], s, 8);
        }
    }
    return a;
}

namespace {
template <class T>
void write_npy_as(const std::filesystem::path& p, const std::vector<size_t>& shape, std::span<const T> data, const char* descr) {
    size_t n = 1;
    std::string shp = "(";
    for (size_t i = 0; i < shape.size(); ++i) {
        n *= shape[i];
        shp += (i ? ", " : "") + std::to_string(shape[i]);
    }
    if (shape.size() == 1) shp += ",";
    shp += ")";
    if (n != data.size()) throw std::runtime_error("npy: data size does not match shape");

    std::string hdr = std::string("{'descr': '") + descr + "', 'fortran_order': False, 'shape': " + shp + ", }";
    hdr.append((64 - (10 + hdr.size() + 1) % 64) % 64, ' ');
    hdr += '\n';

    std::ofstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("npy: cannot write " + p.string());
    f.write("\x93NUMPY\x01\x00", 8);
    const uint16_t len = static_cast<uint16_t>(hdr.size());
    f.write(reinterpret_cast<const char*>(&len), 2);
    f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size_bytes()));
    if (!f) throw std::runtime_error("npy: write failed");
}
}  // namespace

void write_npy(const std::filesystem::path& p, const std::vector<size_t>& shape, std::span<const float> data) {
    write_npy_as(p, shape, data, "<f4");
}

void write_npy(const std::filesystem::path& p, const std::vector<size_t>& shape, std::span<const uint16_t> data) {
    write_npy_as(p, shape, data, "<u2");
}

}  // namespace otaru
