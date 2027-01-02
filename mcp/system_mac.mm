#include "mcp/system.hpp"

#import <QuartzCore/QuartzCore.h>

#include <unistd.h>

#include <chrono>
#include <filesystem>

#include "app/files.hpp"

namespace otaru::mcp {

std::vector<std::wstring> arguments(int argc, char** argv) {
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.push_back(std::filesystem::path(argv[i]).wstring());
    return args;
}

int protocol_out() {
    const int out = dup(1);
    dup2(2, 1);
    return out;
}

int read_some(char* to, size_t size) { return int(read(0, to, size)); }
int write_some(int out, const char* text, size_t size) { return int(write(out, text, size)); }

void* take_turn(const std::atomic<bool>& cancelled) {
    while (!cancelled) {
        if (void* const held = app::hold_name(L"OTARU-mcp-render")) return held;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return nullptr;
}

void end_turn(void* held) { app::release_name(held); }

HiddenWindow::HiddenWindow() {   // a layer of no window is enough to draw for
    CAMetalLayer* const layer = [CAMetalLayer layer];
    layer.drawableSize = CGSizeMake(800, 600);
    native = reinterpret_cast<uintptr_t>(CFBridgingRetain(layer));
}

HiddenWindow::~HiddenWindow() { CFRelease(reinterpret_cast<CFTypeRef>(native)); }

}  // namespace otaru::mcp
