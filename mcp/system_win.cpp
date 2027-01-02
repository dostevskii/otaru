#include "mcp/system.hpp"

#include <future>
#include <memory>
#include <system_error>

#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>

namespace otaru::mcp {

std::vector<std::wstring> arguments(int, char**) {   // main's are in the system's code page
    std::vector<std::wstring> args;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
        LocalFree(argv);
    }
    return args;
}

int protocol_out() {
    const int out = _dup(1);
    _dup2(2, 1);
    _setmode(out, _O_BINARY);
    _setmode(0, _O_BINARY);
    return out;
}

int read_some(char* to, size_t size) { return _read(0, to, unsigned(size)); }
int write_some(int out, const char* text, size_t size) { return _write(out, text, unsigned(size)); }

void* take_turn(const std::atomic<bool>& cancelled) {
    const HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\OTARU-mcp-render");
    if (!m) throw std::system_error(int(GetLastError()), std::system_category(), "CreateMutex");
    for (;;) {
        if (cancelled) break;
        const DWORD r = WaitForSingleObject(m, 50);
        if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) return m;   // abandoned: its holder was killed. What it guards is the GPU's load, nothing half written
        if (r == WAIT_FAILED) {
            const std::system_error e(int(GetLastError()), std::system_category(), "WaitForSingleObject");
            CloseHandle(m);
            throw e;
        }
    }
    CloseHandle(m);
    return nullptr;
}

void end_turn(void* held) {
    ReleaseMutex(held);
    CloseHandle(held);
}

namespace {
constexpr UINT kEnd = WM_APP + 1;

LRESULT CALLBACK window_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CLOSE: return 0;   // another program's (taskkill without /F): stdin's end ends the server
        case kEnd: DestroyWindow(h); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: return DefWindowProcW(h, m, w, l);
    }
}
}  // namespace

// The window lives on a thread of its own that does nothing but take messages: a window whose thread waits elsewhere makes every program that sends to all
// windows wait too, and this one stays for as long as the AI program runs.
HiddenWindow::HiddenWindow() {
    const auto made = std::make_shared<std::promise<HWND>>();   // shared: the thread may still be inside set_value when this end has the answer
    thread_ = std::thread([made] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"otaru_mcp_render";
        RegisterClassW(&wc);   // fails when it is there from an earlier one: the same class
        const HWND h = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"OTARU MCP", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr,
                                       nullptr, wc.hInstance, nullptr);
        made->set_value(h);
        MSG msg;
        while (h && GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    });
    native = reinterpret_cast<uintptr_t>(made->get_future().get());
}

HiddenWindow::~HiddenWindow() {
    if (native) PostMessageW(reinterpret_cast<HWND>(native), kEnd, 0, 0);
    thread_.join();
}

}  // namespace otaru::mcp
