// Presentation (P6-R6). `context` (no window): a Context made with present = true still runs a compute kernel.
// `gui` (P6-R14): a no-activate window, a Canvas test pattern through display::Presenter, a resize and a minimise,
// with validation on. The window never takes focus; messages are pumped here and no input is injected.
#ifdef _WIN32
#include <windows.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include "check.hpp"
#include "display/canvas.hpp"
#include "display/presenter.hpp"
#ifdef _WIN32
#include "display/display_color_win.hpp"
#endif

using namespace otaru;

namespace {

void test_context() {
    gpu::Context ctx(false, true);
    CHECK(ctx.instance() != VK_NULL_HANDLE);
    const uint32_t n = 4099;
    gpu::Buffer in(ctx, n * sizeof(float)), out(ctx, n * sizeof(float));
    auto* x = static_cast<float*>(in.data());
    for (uint32_t i = 0; i < n; ++i) x[i] = float(i) * 0.01f - 5.0f;
    gpu::Kernel k(ctx, gpu::shader_path("scale_add"), 2, 12);
    struct { float a, b; uint32_t n; } push{2.0f, 0.5f, n};
    gpu::Buffer* bufs[] = {&in, &out};
    k.dispatch(bufs, &push, (n + 255) / 256);
    const auto* y = static_cast<const float*>(out.data());
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (std::fabs(y[i] - (2.0f * x[i] + 0.5f)) > 1e-5f) ++bad;
    CHECK_EQ(bad, 0u);
}

#ifdef _WIN32   // the window half is Win32's; the Mac's presenting is looked at by the app's own window tests
LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

void pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

const DWORD kStyle = WS_OVERLAPPEDWINDOW, kExStyle = WS_EX_NOACTIVATE;

void set_client_size(HWND h, int w, int ht) {
    RECT r{0, 0, w, ht};
    AdjustWindowRectEx(&r, kStyle, FALSE, kExStyle);
    SetWindowPos(h, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
    pump();
}

void test_gui() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"otaru_test_presenter";
    RegisterClassW(&wc);
    RECT r{0, 0, 320, 240};
    AdjustWindowRectEx(&r, kStyle, FALSE, kExStyle);
    HWND hwnd = CreateWindowExW(kExStyle, wc.lpszClassName, L"OTARU presenter test", kStyle, 100, 100, r.right - r.left,
                                r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(hwnd != nullptr);
    if (!hwnd) return;
    const HWND fg = GetForegroundWindow();
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    pump();

    {   // the monitor under the window, read through the native handle as the GPU thread reads it
        const display::MonitorInfo mi = display::monitor_info(reinterpret_cast<uintptr_t>(hwnd));
        const HMONITOR m = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        CHECK(mi.id == reinterpret_cast<uintptr_t>(m));
        CHECK(mi.profile == display::monitor_profile(m));
        CHECK(mi.mode == display::monitor_color_mode(m));
    }

    {
        gpu::Context ctx(true, true);
        display::Presenter presenter(ctx, reinterpret_cast<uintptr_t>(hwnd));
        display::Canvas canvas(ctx);
        const int sw = 96, sh = 64;   // test pattern: red ramp, green ramp, a blue checker
        gpu::Buffer src(ctx, size_t(sw) * sh * 3 * sizeof(float));
        auto* s = static_cast<float*>(src.data());
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x) {
                float* p = s + (size_t(y) * sw + x) * 3;
                p[0] = float(x) / (sw - 1);
                p[1] = float(y) / (sh - 1);
                p[2] = ((x / 8 + y / 8) & 1) ? 0.8f : 0.1f;
            }
        const Mat3 ident{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};

        int shown = 0;
        const auto frame = [&] {
            pump();
            for (int attempt = 0; attempt < 3; ++attempt) {
                const VkExtent2D e = presenter.ensure_extent();
                if (e.width == 0 || e.height == 0) return;
                canvas.draw(src, display::CanvasSource::Encoded, sw, sh, 0, ident,
                            display::fit_view(sw, sh, int(e.width), int(e.height)), sw, sh, int(e.width), int(e.height));
                if (presenter.present(canvas.pixels(), e)) {   // pixels() read again after the draw: it may have grown
                    ++shown;
                    return;
                }
            }
        };

        VkExtent2D e = presenter.ensure_extent();
        std::printf("present mode %s, %u images\n", presenter.mode() == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" : "FIFO",
                    presenter.image_count());
        CHECK_EQ(e.width, 320u);
        CHECK_EQ(e.height, 240u);
        for (int i = 0; i < 10; ++i) frame();
        CHECK_EQ(shown, 10);

        set_client_size(hwnd, 200, 150);
        e = presenter.ensure_extent();
        CHECK_EQ(e.width, 200u);
        CHECK_EQ(e.height, 150u);
        for (int i = 0; i < 10; ++i) frame();
        CHECK_EQ(shown, 20);

        {   // a pixel buffer smaller than extent*4 bytes is refused
            gpu::Buffer small(ctx, 16);
            bool threw = false;
            try {
                presenter.present(small, e);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            CHECK(threw);
        }

        // Minimised top-level window: the surface reports 0x0 (research E7), so nothing is presented.
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        pump();
        Sleep(100);
        pump();
        e = presenter.ensure_extent();
        CHECK_EQ(e.width, 0u);
        CHECK_EQ(e.height, 0u);
        const int before = shown;
        for (int i = 0; i < 3; ++i) frame();
        CHECK_EQ(shown, before);

        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        pump();
        Sleep(100);
        pump();
        e = presenter.ensure_extent();
        CHECK_EQ(e.width, 200u);
        CHECK_EQ(e.height, 150u);
        for (int i = 0; i < 3; ++i) frame();
        CHECK_EQ(shown, before + 3);

        CHECK_EQ(ctx.validation_errors(), 0u);
        std::printf("presented %d frames, validation errors %u\n", shown, ctx.validation_errors());
    }

    const bool fg_same = GetForegroundWindow() == fg;
    std::printf("foreground window unchanged: %s\n", fg_same ? "yes" : "NO");
    CHECK(fg_same);
    DestroyWindow(hwnd);
    pump();
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    try {
        if (mode == "context") test_context();
#ifdef _WIN32
        else if (mode == "gui") test_gui();
#endif
        else {
            std::cerr << "usage: test_presenter context|gui\n";
            return 2;
        }
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
