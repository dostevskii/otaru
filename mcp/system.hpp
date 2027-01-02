#pragma once
// What otaru-mcp asks of the system (system_win.cpp, system_mac.mm)
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace otaru::mcp {

std::vector<std::wstring> arguments(int argc, char** argv);   // without the program's own name
// The messages keep the real stdout for themselves (what this returns, for write_some); whatever else prints to stdout (a library) lands in stderr.
int protocol_out();
int read_some(char* to, size_t size);   // stdin: the bytes read; 0 or less at its end
int write_some(int out, const char* text, size_t size);

// R13's right to render on this computer: waits for it; nullptr when `cancelled` comes first. It ends with its holder's process. Both on one thread.
void* take_turn(const std::atomic<bool>& cancelled);
void end_turn(void* held);

// What the render thread draws for, never shown. native 0: it could not be made.
struct HiddenWindow {
    HiddenWindow();
    ~HiddenWindow();
    HiddenWindow(const HiddenWindow&) = delete;
    uintptr_t native = 0;

private:
    std::thread thread_;
};

}  // namespace otaru::mcp
