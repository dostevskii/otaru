#pragma once
// The system calls of the app (P7-R7), for the self-tests and the drag threshold; in platform_win.cpp and platform_mac.mm.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace otaru::app {

// What the manifest sets: per-monitor DPI v2, UTF-8 as the ANSI code page, Common Controls 6.
struct ProcessFacts {
    bool per_monitor_v2 = false;
    unsigned acp = 0;
    int comctl32_major = 0;   // DllGetVersion of comctl32.dll, loaded here with LoadLibraryW (Qt does not load it)
};
ProcessFacts process_facts();

// Whether DWMWA_USE_IMMERSIVE_DARK_MODE is on for that top-level window; nullopt when DWM does not report it.
std::optional<bool> dark_frame(uintptr_t native_window);

// Self-tests (gui_mist, final fix 2 M1): that top-level window minimised (SW_SHOWMINNOACTIVE) or restored
// (SW_SHOWNOACTIVATE) as the taskbar would, never activated (QWidget::showMinimized / showNormal activate a window).
void show_minimised(uintptr_t native_window, bool minimised);

double peak_working_set_mib();   // this process's peak working set (GetProcessMemoryInfo), MiB; -1 when that fails
double working_set_mib();        // this process's working set now (GetProcessMemoryInfo), MiB; -1 when that fails (plan 21b task 5: gui_upright samples it during a press)
double peak_commit_mib();        // this process's peak private commit (GetProcessMemoryInfo PeakPagefileUsage), MiB; -1 when that fails

struct PcMemory {   // bytes, of the whole PC
    uint64_t ram = 0, ram_free = 0;
    uint64_t commit_free = 0;   // what this process can still commit (RAM + page file)
};
PcMemory pc_memory();   // now (GlobalMemoryStatusEx: returns at once); zeros when that fails

// The calling thread to THREAD_PRIORITY_LOWEST (QThread::LowestPriority), for a thread that is no QThread: an OpenMP worker (plan 31 task 3)
void lowest_thread_priority();

// Windows' drag threshold (P8-R9, Task 7 fix round 1): the larger of SM_CXDRAG and SM_CYDRAG at 96 dpi, logical px (4
// by default; the user's DragWidth / DragHeight). Qt 6.11.3 never reads it (qwindowsintegration.cpp:516-521) and uses
// its own 10 (qplatformtheme.cpp:613-614), so main() hands it to QApplication::setStartDragDistance.
int drag_threshold();

// Whether the primary mouse button is physically down now (GetAsyncKeyState of VK_LBUTTON, or VK_RBUTTON when Windows swaps the
// buttons). Qt's own state follows processed events and can still say "down" for a button already let go (owner H3: a drag that
// followed the pointer until the next click).
bool left_button_down();

// Whether Windows smooths fonts with ClearType (SPI_GETFONTSMOOTHINGTYPE == FE_FONTSMOOTHINGCLEARTYPE): written on the
// shell self-test's line only (P8-R16), it decides nothing.
bool cleartype_on();

// Whether the exe carries an icon resource named IDI_ICON1 (what Explorer and Qt's window classes use).
bool exe_has_icon();

// An exported JPEG (24bpp BGR) or TIFF (48bpp RGB) as WIC reads it back (--selftest-export). std::runtime_error when it
// cannot be read or has another pixel format.
struct Exported {
    unsigned w = 0, h = 0;
    bool icc_ok = false;   // exactly one embedded profile, byte-identical to icc_srgb_v2()
    std::vector<uint8_t> icc;   // that one profile's bytes (P10-R23: another space's), empty when not exactly one
    std::string make;
    long orientation = -1;
    bool serial = false;   // BodySerialNumber (0xA431) present
    double mean = -1;      // all samples / 255 (JPEG) or / 65535 (TIFF)
    double dpi_x = 0, dpi_y = 0;   // the frame's resolution (WIC GetResolution), plan 15b task 2
    bool wide = false;             // codes: 48bpp RGB (16 bit), else 24bpp BGR (8 bit)
    std::vector<uint16_t> codes;   // codes = true: every sample as the file holds it, R, G, B per pixel
};
// `codes` (plan 30 task 4, the picture files of the export dialog's self-test): a PNG or an 8-bit TIFF too (either depth, tiff only picks the EXIF
// query path), the samples in `codes`, `mean` over them; a missing metadata reader is no error. Else as before: JPEG 24bpp BGR / TIFF 48bpp RGB only.
Exported read_export(const std::filesystem::path& p, bool tiff, bool codes = false);
// plan 15 task 8 (--selftest-m7j's canvas_equals_export): a 48bpp RGB TIFF's samples as WIC reads them back, row after row; w and h its size.
// std::runtime_error as read_export.
std::vector<uint16_t> read_tiff16(const std::filesystem::path& p, unsigned& w, unsigned& h);

// P8-R33: FlushFileBuffers(from) (fix round 1, M2), then MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING |
// MOVEFILE_WRITE_THROUGH); false and the error's text on a failure (`to` untouched then).
bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to, std::wstring& error);

// P9-R26: the user's Documents folder (SHGetKnownFolderPath(FOLDERID_Documents)), where the default catalog lives;
// empty when Windows does not say. Only the path: nothing there is read or written.
std::filesystem::path documents_folder();

// `file` selected in its folder, in Explorer (by its full path: a bare name is also looked for in the current folder, where a photo folder from
// someone else could hold another explorer.exe) or in the Finder.
void reveal_file(const std::filesystem::path& file);

// False while a dialog of the system's own (a file dialog) keeps that top-level window from being used
bool window_enabled(uintptr_t native_window);

// The native window the GPU's picture shows in, from the canvas widget's own: the same HWND on Windows, a CAMetalLayer over the view on a Mac (the
// same one at every call). fit_canvas_surface: after the widget's size or its screen changed (nothing to do on Windows). The UI thread.
uintptr_t canvas_surface(uintptr_t native_window);
void fit_canvas_surface(uintptr_t native_window);

// One OTARU self-test at a time (the 2026-11-14 incident): true when this process now holds the session-wide self-test
// lock, kept until the process ends (a crash included); false when another process holds it.
bool claim_selftest_lock();

// plan 27 (R7): one photo copied for Import, verified. Hooks that are empty are never called.
struct CopyHooks {
    std::function<bool(uint64_t bytes_done)> on_chunk;       // after each chunk written; false = cancel. The app's progress.
    std::function<uint32_t(bool write, uint64_t at)> fault;  // tests: a Win32 error to act as if that read (write) at `at` failed; 0 = none
    std::function<void(std::span<std::byte>, uint64_t at)> tamper;   // tests: changes the bytes after the CRC, before the write
};
enum class CopyOutcome : uint8_t { Copied, Cancelled, SourceFailed, TargetFailed, Mismatch, TargetExists };
struct CopyResult {
    CopyOutcome outcome = CopyOutcome::Copied;
    uint32_t error = 0;     // the Win32 error behind SourceFailed / TargetFailed / TargetExists
    std::wstring text;      // FormatMessageW of it, or "size/CRC mismatch"
    std::wstring temp_note; // English diagnostic (path and Windows' reason) when temp_left; not for the user, kept out of text
    uint64_t bytes = 0;
    bool temp_left = false; // the temp could not be deleted (DeleteFileW failed): it is still there, dst still is not
};
// R7. dst must not exist (TargetExists, nothing written, when it does). The temp is dst + L".otaru-part"; on any outcome but Copied it is
// deleted and dst does not exist; only when that delete fails is the temp left, and temp_left says so (the next copy to that name overwrites
// it). src is opened for reading only (R2).
CopyResult copy_verified(const std::filesystem::path& src, const std::filesystem::path& dst, const CopyHooks& hooks = {});
struct Drive {
    std::filesystem::path root;   // L"E:\\"
};
std::vector<Drive> removable_drives();   // GetLogicalDrives + GetDriveTypeW == DRIVE_REMOVABLE, drive letter order

}  // namespace otaru::app
