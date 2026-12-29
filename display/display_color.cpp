#include "display/display_color.hpp"

#include <icm.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <stdexcept>
#include <string>

namespace otaru::display {

namespace {

// icm.h's LCS_sRGB is the multi-character constant 'sRGB'; GCC warns about it, so spell the value.
constexpr DWORD kStandardSrgb = 0x73524742;

[[noreturn]] void fail(const char* what) { throw std::runtime_error(std::string(what) + " failed, error " + std::to_string(GetLastError())); }

std::filesystem::path in_color_directory(const std::filesystem::path& p) {
    if (p.has_parent_path()) return p;
    wchar_t dir[MAX_PATH];
    DWORD size = sizeof dir;
    if (!GetColorDirectoryW(nullptr, dir, &size)) fail("GetColorDirectoryW");
    return std::filesystem::path(dir) / p;
}

struct Profile {
    HPROFILE h = nullptr;
    explicit Profile(const std::filesystem::path& file) {
        std::wstring path = file.wstring();
        PROFILE p{PROFILE_FILENAME, PVOID(path.c_str()), DWORD((path.size() + 1) * sizeof(wchar_t))};
        h = OpenColorProfileW(&p, PROFILE_READ, FILE_SHARE_READ, OPEN_EXISTING);
        if (!h) fail("OpenColorProfileW");
    }
    ~Profile() { CloseColorProfile(h); }
    Profile(const Profile&) = delete;
    Profile& operator=(const Profile&) = delete;
};

bool monitor_device_name(HMONITOR monitor, wchar_t (&device)[CCHDEVICENAME]) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(monitor, &mi)) return false;
    std::wcscpy(device, mi.szDevice);
    return true;
}

}  // namespace

std::filesystem::path monitor_profile(HMONITOR monitor) {
    wchar_t device[CCHDEVICENAME];
    if (!monitor_device_name(monitor, device)) return {};
    HDC dc = CreateDCW(L"DISPLAY", device, nullptr, nullptr);
    if (!dc) return {};
    wchar_t name[MAX_PATH];
    DWORD size = MAX_PATH;
    BOOL ok = GetICMProfileW(dc, &size, name);
    DeleteDC(dc);
    if (!ok || !name[0]) return {};
    return in_color_directory(name);
}

ColorMode monitor_color_mode(HMONITOR monitor) {
    wchar_t device[CCHDEVICENAME];
    if (!monitor_device_name(monitor, device)) return ColorMode::Sdr;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return ColorMode::Sdr;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return ColorMode::Sdr;
    for (UINT32 i = 0; i < np; ++i) {
        const auto& p = paths[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof src, p.sourceInfo.adapterId, p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || std::wcscmp(src.viewGdiDeviceName, device) != 0) continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 ac{};
        ac.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof ac, p.targetInfo.adapterId, p.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&ac.header) != ERROR_SUCCESS) return ColorMode::Sdr;
        if (ac.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR) return ColorMode::Hdr;
        if (ac.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG || ac.wideColorUserEnabled) return ColorMode::AutoColor;
        return ColorMode::Sdr;
    }
    return ColorMode::Sdr;
}

MonitorInfo monitor_info(uintptr_t native_window) {
    const HMONITOR m = MonitorFromWindow(reinterpret_cast<HWND>(native_window), MONITOR_DEFAULTTONEAREST);
    return {reinterpret_cast<uintptr_t>(m), monitor_profile(m), monitor_color_mode(m)};
}

DisplayLut identity_lut(int n) {
    DisplayLut lut;
    lut.n = n;
    lut.rgba.assign(size_t(n) * n * n * 4, 1.f);
    size_t k = 0;
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r, k += 4) {
                lut.rgba[k] = float(r) / float(n - 1);
                lut.rgba[k + 1] = float(g) / float(n - 1);
                lut.rgba[k + 2] = float(b) / float(n - 1);
            }
    return lut;
}

DisplayLut build_display_lut(const std::filesystem::path& monitor_icc, int n) {
    wchar_t srgb_name[MAX_PATH];
    DWORD size = sizeof srgb_name;
    if (!GetStandardColorSpaceProfileW(nullptr, kStandardSrgb, srgb_name, &size)) fail("GetStandardColorSpaceProfileW");
    Profile src(in_color_directory(srgb_name)), dst(monitor_icc);

    HPROFILE profiles[2] = {src.h, dst.h};
    DWORD intents[2] = {INTENT_RELATIVE_COLORIMETRIC, INTENT_RELATIVE_COLORIMETRIC};
    // BEST_MODE: NORMAL_MODE quantises the output to 8 bits.
    HTRANSFORM t = CreateMultiProfileTransform(profiles, 2, intents, 2, BEST_MODE, INDEX_DONT_CARE);
    if (!t) fail("CreateMultiProfileTransform");

    DisplayLut lut = identity_lut(n);
    const size_t count = size_t(n) * n * n;
    std::vector<COLOR> in(count), out(count);
    for (size_t i = 0; i < count; ++i)
        in[i].rgb = {WORD(std::lround(lut.rgba[4 * i] * 65535.f)), WORD(std::lround(lut.rgba[4 * i + 1] * 65535.f)),
                     WORD(std::lround(lut.rgba[4 * i + 2] * 65535.f))};
    BOOL ok = TranslateColors(t, in.data(), DWORD(count), COLOR_RGB, out.data(), COLOR_RGB);
    DWORD err = GetLastError();
    DeleteColorTransform(t);
    if (!ok) {
        SetLastError(err);
        fail("TranslateColors");
    }
    for (size_t i = 0; i < count; ++i) {
        lut.rgba[4 * i] = out[i].rgb.red / 65535.f;
        lut.rgba[4 * i + 1] = out[i].rgb.green / 65535.f;
        lut.rgba[4 * i + 2] = out[i].rgb.blue / 65535.f;
    }
    return lut;
}

std::array<float, 3> lut_lookup(const DisplayLut& lut, std::array<float, 3> rgb) {
    const int n = lut.n;
    float f[3];
    int i0[3];
    for (int c = 0; c < 3; ++c) {
        float x = std::clamp(rgb[c], 0.f, 1.f) * float(n - 1);
        i0[c] = std::min(int(x), n - 2);
        f[c] = x - float(i0[c]);
    }
    auto at = [&](int dr, int dg, int db, int c) {
        return lut.rgba[(size_t(((i0[2] + db) * n + i0[1] + dg) * n + i0[0] + dr)) * 4 + c];
    };
    const float fr = f[0], fg = f[1], fb = f[2];
    std::array<float, 3> o;
    for (int c = 0; c < 3; ++c) {
        float c000 = at(0, 0, 0, c), c111 = at(1, 1, 1, c);
        float a, b, w0, w1, w2;   // the two inner vertices of the tetrahedron, entered along the largest then the middle fraction
        if (fr >= fg) {
            if (fg >= fb) { a = at(1, 0, 0, c); b = at(1, 1, 0, c); w0 = fr; w1 = fg; w2 = fb; }
            else if (fr >= fb) { a = at(1, 0, 0, c); b = at(1, 0, 1, c); w0 = fr; w1 = fb; w2 = fg; }
            else { a = at(0, 0, 1, c); b = at(1, 0, 1, c); w0 = fb; w1 = fr; w2 = fg; }
        } else {
            if (fb >= fg) { a = at(0, 0, 1, c); b = at(0, 1, 1, c); w0 = fb; w1 = fg; w2 = fr; }
            else if (fb >= fr) { a = at(0, 1, 0, c); b = at(0, 1, 1, c); w0 = fg; w1 = fb; w2 = fr; }
            else { a = at(0, 1, 0, c); b = at(1, 1, 0, c); w0 = fg; w1 = fr; w2 = fb; }
        }
        o[c] = c000 + w0 * (a - c000) + w1 * (b - a) + w2 * (c111 - b);
    }
    return o;
}

std::optional<Mat3> icc_primaries(std::span<const uint8_t> icc) {
    const auto be32 = [&](uint64_t at) {
        return uint32_t(icc[at]) << 24 | uint32_t(icc[at + 1]) << 16 | uint32_t(icc[at + 2]) << 8 | icc[at + 3];
    };
    if (icc.size() < 132) return std::nullopt;   // the header and the tag count
    const uint64_t count = be32(128);
    if (132 + 12 * count > icc.size()) return std::nullopt;
    constexpr uint32_t kTags[3] = {0x7258595A, 0x6758595A, 0x6258595A}, kXyz = 0x58595A20;   // rXYZ gXYZ bXYZ, 'XYZ '
    Mat3 m;
    for (int c = 0; c < 3; ++c) {
        uint64_t e = 132;   // the first table entry with the tag's signature
        while (e < 132 + 12 * count && be32(e) != kTags[c]) e += 12;
        if (e == 132 + 12 * count) return std::nullopt;
        const uint64_t at = be32(e + 4);
        if (be32(e + 8) < 20 || at + 20 > icc.size() || be32(at) != kXyz) return std::nullopt;
        for (int r = 0; r < 3; ++r) m.m[r][c] = int32_t(be32(at + 8 + 4 * uint64_t(r))) / 65536.0;   // s15Fixed16
    }
    return m;
}

Mat3 ui_matrix(const Mat3& monitor_xyz_d50) {
    static const Mat3 kSrgbD50{
        {{{0.4360747, 0.3850649, 0.1430804}, {0.2225045, 0.7168786, 0.0606169}, {0.0139322, 0.0971045, 0.7141733}}}};
    return inverse(monitor_xyz_d50) * kSrgbD50;
}

uint32_t to_monitor(uint32_t rgb, const Mat3& m) {
    Vec3 lin;
    for (int k = 0; k < 3; ++k) {
        const double c = double((rgb >> (16 - 8 * k)) & 255u) / 255.0;
        lin[size_t(k)] = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    const Vec3 out = m * lin;
    uint32_t o = 0;
    for (int k = 0; k < 3; ++k) {
        const double l = out[size_t(k)] > 0 ? std::min(out[size_t(k)], 1.0) : 0.0;   // NaN (a degenerate profile): 0
        const double e = l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
        o |= uint32_t(std::lround(e * 255)) << (16 - 8 * k);
    }
    return o;
}

}  // namespace otaru::display
