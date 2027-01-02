#include "engine/gpu/card_use.hpp"

#include <mach/mach.h>

namespace otaru::gpu {

const char* const kWindowSurface = "VK_EXT_metal_surface";

// The graphics share the Mac's memory: there is no card of its own to read
CardUse::CardUse(const uint8_t (&)[8]) {}
CardUse::~CardUse() = default;
std::optional<uint64_t> CardUse::read() { return std::nullopt; }

std::optional<uint64_t> shared_memory_free() {
    vm_statistics64_data_t v{};
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&v), &n) != KERN_SUCCESS) return std::nullopt;
    const uint64_t pages = uint64_t(v.free_count) + v.inactive_count + v.purgeable_count;   // free_count holds the speculative pages
    const uint64_t bytes = pages * vm_kernel_page_size, keep = uint64_t(2) << 30;
    return bytes > keep ? bytes - keep : 0;
}

bool system_memory_for(uint64_t bytes) {
    const std::optional<uint64_t> f = shared_memory_free();
    return f && *f >= bytes;
}

}  // namespace otaru::gpu
