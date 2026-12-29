// The Akima interpolation is scipy's Akima1DInterpolator ("akima" method, scipy 1.18) read and written again: slopes of
// the five-point Akima rule, then one cubic Hermite piece per interval.
#include "engine/camera_filter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>

namespace otaru {

std::vector<double> akima_interp(std::span<const double> x, std::span<const double> y, std::span<const double> xq) {
    const size_t n = x.size();
    if (n < 2 || y.size() != n) throw std::invalid_argument("akima_interp: x and y need the same length, at least 2");
    for (size_t i = 0; i + 1 < n; ++i)
        if (!(x[i + 1] > x[i])) throw std::invalid_argument("akima_interp: x must be strictly increasing");

    // m[k + 2] = slope of interval k; two more slopes on each side by linear extension (scipy's m[0], m[1], m[-2], m[-1]).
    std::vector<double> m(n + 3);
    for (size_t k = 0; k + 1 < n; ++k) m[k + 2] = (y[k + 1] - y[k]) / (x[k + 1] - x[k]);
    // slope at each point; two points: the one line (scipy's special case)
    std::vector<double> t(n);
    if (n == 2) {
        t[0] = t[1] = m[2];
    } else {
        m[1] = 2.0 * m[2] - m[3];
        m[0] = 2.0 * m[1] - m[2];
        m[n + 1] = 2.0 * m[n] - m[n - 1];
        m[n + 2] = 2.0 * m[n + 1] - m[n];
        std::vector<double> f12(n);
        for (size_t i = 0; i < n; ++i) {
            const double f1 = std::abs(m[i + 3] - m[i + 2]), f2 = std::abs(m[i + 1] - m[i]);
            f12[i] = f1 + f2;
            t[i] = 0.5 * (m[i + 3] + m[i]);   // where the slope is undefined
        }
        const double cut = 1e-9 * *std::max_element(f12.begin(), f12.end());
        for (size_t i = 0; i < n; ++i)
            if (f12[i] > cut) {
                const double f2 = std::abs(m[i + 1] - m[i]);
                t[i] = m[i + 1] + (f2 / f12[i]) * (m[i + 2] - m[i + 1]);
            }
    }

    std::vector<double> out(xq.size(), std::numeric_limits<double>::quiet_NaN());
    for (size_t q = 0; q < xq.size(); ++q) {
        const double v = xq[q];
        if (!(v >= x.front() && v <= x.back())) continue;
        // interval i: x[i] <= v < x[i + 1]; the last point belongs to the last interval
        size_t i = size_t(std::upper_bound(x.begin(), x.end(), v) - x.begin());
        i = i == 0 ? 0 : std::min(i - 1, n - 2);
        const double h = x[i + 1] - x[i], s = (y[i + 1] - y[i]) / h;
        const double c2 = (3.0 * s - 2.0 * t[i] - t[i + 1]) / h, c3 = (t[i] + t[i + 1] - 2.0 * s) / (h * h);
        const double dx = v - x[i];
        out[q] = ((c3 * dx + c2) * dx + t[i]) * dx + y[i];
    }
    return out;
}

NdArray camera_filter_transmittance(const std::filesystem::path& filters_dir, std::string_view name,
                                    const NdArray& wavelengths) {
    if (std::find(std::begin(kCameraFilters), std::end(kCameraFilters), name) == std::end(kCameraFilters))
        throw std::invalid_argument("unknown camera filter '" + std::string(name) + "'");
    NdArray t;
    t.shape = {wavelengths.size()};
    if (name == "none") {
        t.data.assign(wavelengths.size(), 1.0);
        return t;
    }
    const std::filesystem::path path = filters_dir / "colored" / "hoya" / (std::string(name.substr(5)) + ".csv");
    std::ifstream in(path);
    if (!in) throw std::runtime_error("camera filter data missing: " + path.string());
    std::vector<std::pair<double, double>> rows;
    for (std::string line; std::getline(in, line);) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        char* e = nullptr;
        const double wl = std::strtod(line.c_str(), &e);
        if (*e != ',') throw std::runtime_error("camera filter csv: bad line in " + path.string());
        rows.emplace_back(wl, std::strtod(e + 1, nullptr));
    }
    // np.unique(data[:, 0], return_index=True): sorted, the first row of each wavelength
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    rows.erase(std::unique(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first == b.first; }),
               rows.end());
    std::vector<double> x, y;
    for (const auto& [wl, tr] : rows) x.push_back(wl), y.push_back(tr);
    t.data = akima_interp(x, y, wavelengths.data);
    return t;
}

}  // namespace otaru
