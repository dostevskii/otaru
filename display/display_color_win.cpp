#include "display/display_color.hpp"
#include "display/display_color_win.hpp"

#include <icm.h>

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

}  // namespace otaru::display
