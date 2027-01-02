#include "app/platform.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <QDir>
#include <QProcess>
#include <QString>

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "app/library.hpp"   // crc32c
#include "export/icc.hpp"

namespace otaru::app {

namespace {

template <class T>
struct Com {   // releases on scope exit
    T* p = nullptr;
    ~Com() {
        if (p) p->Release();
    }
    T* operator->() const { return p; }
};

}  // namespace

ProcessFacts process_facts() {
    ProcessFacts f;
    f.per_monitor_v2 =
        AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    f.acp = GetACP();
    if (HMODULE cc = LoadLibraryW(L"comctl32.dll")) {   // the manifest's activation context picks version 6
        auto get = reinterpret_cast<DLLGETVERSIONPROC>(reinterpret_cast<void*>(GetProcAddress(cc, "DllGetVersion")));
        DLLVERSIONINFO v{};
        v.cbSize = sizeof v;
        if (get && SUCCEEDED(get(&v))) f.comctl32_major = int(v.dwMajorVersion);
        FreeLibrary(cc);
    }
    return f;
}

std::optional<bool> dark_frame(uintptr_t native_window) {
    BOOL on = FALSE;
    if (FAILED(DwmGetWindowAttribute(reinterpret_cast<HWND>(native_window), DWMWA_USE_IMMERSIVE_DARK_MODE, &on,
                                     sizeof on)))
        return std::nullopt;
    return on != FALSE;
}

void show_minimised(uintptr_t native_window, bool minimised) {
    ShowWindow(reinterpret_cast<HWND>(native_window), minimised ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE);
}

double peak_working_set_mib() {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return -1;
    return double(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
}

double working_set_mib() {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return -1;
    return double(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

double peak_commit_mib() {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return -1;
    return double(pmc.PeakPagefileUsage) / (1024.0 * 1024.0);
}

PcMemory pc_memory() {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    if (!GlobalMemoryStatusEx(&m)) return {};
    return {m.ullTotalPhys, m.ullAvailPhys, m.ullAvailPageFile};
}

int drag_threshold() {
    const int w = GetSystemMetricsForDpi(SM_CXDRAG, USER_DEFAULT_SCREEN_DPI);
    const int h = GetSystemMetricsForDpi(SM_CYDRAG, USER_DEFAULT_SCREEN_DPI);
    return w > h ? w : h;
}

void lowest_thread_priority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); }

bool left_button_down() {
    return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
}

bool cleartype_on() {
    UINT type = 0;
    return SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0) && type == FE_FONTSMOOTHINGCLEARTYPE;
}

bool exe_has_icon() {
    const HANDLE h = LoadImageW(GetModuleHandleW(nullptr), L"IDI_ICON1", IMAGE_ICON, 32, 32, 0);
    if (h) DestroyIcon(static_cast<HICON>(h));
    return h != nullptr;
}

// The M6 read-back (plan 6 Task 10), moved here from main.cpp. COM is the UI thread's, initialised by Qt.
Exported read_export(const std::filesystem::path& p, bool tiff, bool codes) {
    const auto check = [](HRESULT hr, const char* what) {
        if (FAILED(hr)) throw std::runtime_error(std::string("WIC ") + what);
    };
    Com<IWICImagingFactory> f;
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> fr;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f.p)), "factory");
    check(f->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec.p),
          "open");
    check(dec->GetFrame(0, &fr.p), "frame");
    Exported e;
    UINT w = 0, h = 0;
    check(fr->GetSize(&w, &h), "size");
    e.w = w, e.h = h;
    check(fr->GetResolution(&e.dpi_x, &e.dpi_y), "resolution");
    UINT n = 0, len = 0;
    Com<IWICColorContext> cc;
    if (SUCCEEDED(fr->GetColorContexts(0, nullptr, &n)) && n == 1 && SUCCEEDED(f->CreateColorContext(&cc.p))) {
        IWICColorContext* list[1] = {cc.p};
        if (SUCCEEDED(fr->GetColorContexts(1, list, &n)) && SUCCEEDED(cc->GetProfileBytes(0, nullptr, &len))) {
            std::vector<uint8_t> bytes(len);
            if (SUCCEEDED(cc->GetProfileBytes(len, bytes.data(), &len))) e.icc = std::move(bytes);
            e.icc_ok = e.icc == otaru::icc_srgb_v2();
        }
    }
    Com<IWICMetadataQueryReader> q;
    const HRESULT has_q = fr->GetMetadataQueryReader(&q.p);
    if (!codes) check(has_q, "metadata");
    const std::wstring ifd = tiff ? L"/ifd" : L"/app1/ifd";
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(has_q)) {
        if (SUCCEEDED(q->GetMetadataByName((ifd + L"/{ushort=271}").c_str(), &v)) && v.vt == VT_LPSTR) e.make = v.pszVal;
        PropVariantClear(&v);
        if (SUCCEEDED(q->GetMetadataByName((ifd + L"/{ushort=274}").c_str(), &v)))
            e.orientation = v.vt == VT_UI2 ? long(v.uiVal) : v.vt == VT_UI4 ? long(v.ulVal) : -2;
        PropVariantClear(&v);
        e.serial = SUCCEEDED(q->GetMetadataByName((ifd + L"/exif/{ushort=42033}").c_str(), &v));
        PropVariantClear(&v);
    }
    WICPixelFormatGUID fmt{};
    check(fr->GetPixelFormat(&fmt), "pixel format");
    if (codes) {   // either depth; the samples as R, G, B
        const bool wide = IsEqualGUID(fmt, GUID_WICPixelFormat48bppRGB);
        if (!wide && !IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)) throw std::runtime_error("WIC: not 24bpp BGR or 48bpp RGB");
        e.wide = wide;
        e.codes.resize(size_t(e.w) * e.h * 3);
        if (wide) {
            check(fr->CopyPixels(nullptr, UINT(e.w * 6), UINT(e.codes.size() * 2), reinterpret_cast<BYTE*>(e.codes.data())), "pixels");
        } else {
            std::vector<uint8_t> b(e.codes.size());
            check(fr->CopyPixels(nullptr, UINT(e.w * 3), UINT(b.size()), b.data()), "pixels");
            for (size_t i = 0; i < b.size(); i += 3) e.codes[i] = b[i + 2], e.codes[i + 1] = b[i + 1], e.codes[i + 2] = b[i];
        }
        uint64_t sum = 0;
        for (uint16_t s : e.codes) sum += s;
        e.mean = double(sum) / double(e.codes.size()) / (wide ? 65535.0 : 255.0);
        return e;
    }
    const auto mean = [&]<class T>(T max) {   // T: one sample
        std::vector<T> px(size_t(e.w) * e.h * 3);
        check(fr->CopyPixels(nullptr, UINT(e.w * 3 * sizeof(T)), UINT(px.size() * sizeof(T)),
                             reinterpret_cast<BYTE*>(px.data())),
              "pixels");
        uint64_t sum = 0;
        for (T s : px) sum += s;
        return double(sum) / double(px.size()) / double(max);
    };
    if (tiff) {
        if (!IsEqualGUID(fmt, GUID_WICPixelFormat48bppRGB)) throw std::runtime_error("WIC: not 48bpp RGB");
        e.mean = mean(uint16_t(65535));
    } else {
        if (!IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)) throw std::runtime_error("WIC: not 24bpp BGR");
        e.mean = mean(BYTE(255));
    }
    return e;
}

std::vector<uint16_t> read_tiff16(const std::filesystem::path& p, unsigned& w, unsigned& h) {
    const auto check = [](HRESULT hr, const char* what) {
        if (FAILED(hr)) throw std::runtime_error(std::string("WIC ") + what);
    };
    Com<IWICImagingFactory> f;
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> fr;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f.p)), "factory");
    check(f->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec.p), "open");
    check(dec->GetFrame(0, &fr.p), "frame");
    UINT uw = 0, uh = 0;
    check(fr->GetSize(&uw, &uh), "size");
    WICPixelFormatGUID fmt{};
    check(fr->GetPixelFormat(&fmt), "pixel format");
    if (!IsEqualGUID(fmt, GUID_WICPixelFormat48bppRGB)) throw std::runtime_error("WIC: not 48bpp RGB");
    std::vector<uint16_t> px(size_t(uw) * uh * 3);
    check(fr->CopyPixels(nullptr, UINT(uw * 3 * sizeof(uint16_t)), UINT(px.size() * sizeof(uint16_t)), reinterpret_cast<BYTE*>(px.data())),
          "pixels");
    w = uw, h = uh;
    return px;
}

bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to, std::wstring& error) {
    const auto fail = [&](DWORD code) {
        wchar_t* text = nullptr;   // the system's message in the user's language, allocated by FormatMessageW
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
        error = text ? text : L"";
        if (text) LocalFree(text);
        while (!error.empty() && (error.back() == L'\n' || error.back() == L'\r' || error.back() == L' '))
            error.pop_back();
        error += L" (error " + std::to_wstring(code) + L")";
        return false;
    };
    // Fix round 1 (M2): the new file's data on the disk before it takes the old one's name, so a power loss cannot
    // leave a zero-filled file in its place.
    const HANDLE h = CreateFileW(from.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(GetLastError());
    const bool flushed = FlushFileBuffers(h);
    const DWORD flush_error = GetLastError();
    CloseHandle(h);
    if (!flushed) return fail(flush_error);
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail(GetLastError());
    return true;
}

void reveal_file(const std::filesystem::path& file) {
    wchar_t dir[MAX_PATH + 1] = {};
    const UINT n = GetWindowsDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) throw std::runtime_error("GetWindowsDirectoryW failed");
    QProcess::startDetached(QString::fromStdWString((std::filesystem::path(dir) / L"explorer.exe").wstring()),
                            {QStringLiteral("/select,"), QDir::toNativeSeparators(QString::fromStdWString(file.wstring()))});
}

bool window_enabled(uintptr_t native_window) { return IsWindowEnabled(reinterpret_cast<HWND>(native_window)); }

uintptr_t canvas_surface(uintptr_t native_window) { return native_window; }
void fit_canvas_surface(uintptr_t) {}

std::filesystem::path documents_folder() {
    wchar_t* p = nullptr;
    std::filesystem::path d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &p)) && p) d = p;
    CoTaskMemFree(p);   // freed on a failure too (null is fine)
    return d;
}

// A named kernel mutex: made atomically, and Windows drops it when the process ends however it ends, so it is never
// stale. tests/test_selftest_lock.cpp uses the same name.
bool claim_selftest_lock() {
    HANDLE h = CreateMutexW(nullptr, FALSE, L"Local\\OTARU-selftest");   // this logon session
    if (!h) return false;                                                // cannot tell: refuse
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return false;
    }
    return true;   // never closed: released when the process ends
}

namespace {

// The system's message for a Win32 error, in the user's language, without the line break at its end.
std::wstring system_text(DWORD code) {
    wchar_t* text = nullptr;   // allocated by FormatMessageW
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring s = text ? text : L"";
    if (text) LocalFree(text);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    return s;
}

struct File {   // a file handle, closed on scope exit; never copied
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    bool close() {
        const bool ok = h == INVALID_HANDLE_VALUE || CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
        return ok;
    }
    ~File() { close(); }
};

}  // namespace

// R7's five steps. Only the temp is ever deleted, and only once this call has made (or truncated) it.
CopyResult copy_verified(const std::filesystem::path& src, const std::filesystem::path& dst, const CopyHooks& hooks) {
    constexpr DWORD kChunk = 4u << 20;   // 4 MiB: a multiple of every sector size, so the uncached read-back asks for it as is
    const std::wstring part = dst.native() + L".otaru-part";
    CopyResult r;
    const auto failed = [&r](CopyOutcome o, DWORD e) {
        r.outcome = o;
        r.error = e;
        r.text = e ? system_text(e) : o == CopyOutcome::Mismatch ? L"size/CRC mismatch" : L"";
        return r;
    };
    // Never over a file (R5): nothing is written when dst is there.
    if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES)
        return failed(CopyOutcome::TargetExists, ERROR_FILE_EXISTS);
    // R2: the source for reading only.
    File in{CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (!in) return failed(CopyOutcome::SourceFailed, GetLastError());
    FILETIME created{}, written{};
    if (!GetFileTime(in.h, &created, nullptr, &written)) return failed(CopyOutcome::SourceFailed, GetLastError());
    // One page-aligned buffer (FILE_FLAG_NO_BUFFERING needs sector alignment) for the copy and the read-back.
    void* mem = VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return failed(CopyOutcome::TargetFailed, GetLastError());
    struct Release {
        void* p;
        ~Release() { VirtualFree(p, 0, MEM_RELEASE); }
    } release{mem};
    auto* const buf = static_cast<std::byte*>(mem);

    // 1. The temp, OTARU's own name: CREATE_ALWAYS also overwrites a stopped import's leftover of that name.
    File out{CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (!out) return failed(CopyOutcome::TargetFailed, GetLastError());
    File back;
    const auto drop = [&](CopyOutcome o, DWORD e) {   // from here on: close, delete the temp (only the temp)
        out.close();
        back.close();
        const bool deleted = DeleteFileW(part.c_str());
        const DWORD delete_error = deleted ? 0 : GetLastError();
        failed(o, e);
        if (!deleted) {   // never silent (review I2): the temp is still in the folder
            r.temp_left = true;
            r.temp_note = std::wstring(L"the temporary file ") + part + L" could not be deleted: " + system_text(delete_error);
        }
        return r;
    };

    // 2. 4 MiB at a time: read, CRC of what was read, write.
    uint32_t crc = 0;
    for (;;) {
        DWORD e = hooks.fault ? hooks.fault(false, r.bytes) : 0;
        DWORD got = 0;
        if (!e && !ReadFile(in.h, buf, kChunk, &got, nullptr)) e = GetLastError();
        if (e) return drop(CopyOutcome::SourceFailed, e);
        if (got == 0) break;   // the end of the source
        const std::span<std::byte> chunk(buf, got);
        crc = crc32c(chunk, crc);
        if (hooks.tamper) hooks.tamper(chunk, r.bytes);
        e = hooks.fault ? hooks.fault(true, r.bytes) : 0;
        DWORD put = 0;
        if (!e && !WriteFile(out.h, buf, got, &put, nullptr)) e = GetLastError();
        if (!e && put != got) e = ERROR_WRITE_FAULT;
        if (e) return drop(CopyOutcome::TargetFailed, e);
        r.bytes += got;
        if (hooks.on_chunk && !hooks.on_chunk(r.bytes)) return drop(CopyOutcome::Cancelled, 0);
    }
    in.close();

    // 3. The source's created and modified times, the data on the disk, closed.
    if (!SetFileTime(out.h, &created, nullptr, &written)) return drop(CopyOutcome::TargetFailed, GetLastError());
    if (!FlushFileBuffers(out.h)) return drop(CopyOutcome::TargetFailed, GetLastError());
    if (!out.close()) return drop(CopyOutcome::TargetFailed, GetLastError());

    // 4. Read back past the cache: the CRC and size of what is on the disk. Every read asks for whole sectors (kChunk);
    // only the bytes ReadFile gives count, and a short read is the end (a further uncached read there would be unaligned).
    back.h = CreateFileW(part.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (!back) return drop(CopyOutcome::TargetFailed, GetLastError());
    uint32_t crc_back = 0;
    uint64_t size_back = 0;
    for (DWORD got = kChunk; got == kChunk;) {
        if (!ReadFile(back.h, buf, kChunk, &got, nullptr)) return drop(CopyOutcome::TargetFailed, GetLastError());
        crc_back = crc32c(std::span<const std::byte>(buf, got), crc_back);
        size_back += got;
    }
    back.close();
    if (size_back != r.bytes || crc_back != crc) return drop(CopyOutcome::Mismatch, 0);

    // 5. The photo's name, never over a file (no MOVEFILE_REPLACE_EXISTING).
    if (!MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = GetLastError();
        // ponytail: only when another program makes the same name at the same moment; if needed, retry the temp
        // under R5's next number.
        return drop(e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS ? CopyOutcome::TargetExists
                                                                         : CopyOutcome::TargetFailed,
                    e);
    }
    return r;
}

std::vector<Drive> removable_drives() {
    std::vector<Drive> v;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (DWORD(1) << i))) continue;
        const wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        if (GetDriveTypeW(root) == DRIVE_REMOVABLE) v.push_back({root});
    }
    return v;
}

}  // namespace otaru::app
