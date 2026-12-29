// gui_selftest_busy (the 2026-11-14 incident): while another process holds the self-test lock (app/platform_win.cpp,
// the same mutex name), `otaru --selftest-shell --report <file>` exits at once with code 3 and the busy line, before any
// window or GPU work. This test holds the mutex itself and starts exactly one otaru.exe, waiting for it.
// test_selftest_lock <otaru.exe> <report file>
#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <string>

#include "tests/check.hpp"

int main() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 3) {
        std::fprintf(stderr, "usage: test_selftest_lock <otaru.exe> <report file>\n");
        return 1;
    }
    const std::filesystem::path exe = argv[1], report = argv[2];

    HANDLE lock = CreateMutexW(nullptr, FALSE, L"Local\\OTARU-selftest");
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS) {
        std::fprintf(stderr, "another self-test is running (or the lock cannot be made): not starting otaru.exe\n");
        return 1;
    }
    std::error_code ec;
    std::filesystem::remove(report, ec);

    std::wstring command = L"\"" + exe.wstring() + L"\" --selftest-shell --report \"" + report.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const auto t0 = std::chrono::steady_clock::now();
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "CreateProcessW failed: %lu\n", GetLastError());
        return 1;
    }
    // Waits, unlike PowerShell's `&` for a GUI exe. A guard that is missing runs the GPU-free shell test (a few s).
    const DWORD waited = WaitForSingleObject(pi.hProcess, 25000);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);   // only the child this test started
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(lock);

    std::string line;
    std::getline(std::ifstream(report), line);
    std::printf("exit=%lu ms=%.0f report: %s\n", code, ms, line.c_str());
    CHECK(waited == WAIT_OBJECT_0);
    CHECK(code == 3);
    CHECK(line == "selftest-shell: busy: another OTARU self-test is running");
    CHECK(ms < 5000);
    std::filesystem::remove(report, ec);
    return check_result();
}
