#pragma once
#include <cstdint>
#include <optional>

namespace otaru::gpu {

// The bytes in use of a GPU's own memory, all programs together (Windows' counter "GPU Adapter Memory / Dedicated Usage"; plan 31 task 5). The
// constructor takes about 150 ms, read() 0.05 ms (measured). luid: VkPhysicalDeviceIDProperties::deviceLUID. One thread at a time
class CardUse {
public:
    explicit CardUse(const uint8_t (&luid)[8]);
    ~CardUse();
    CardUse(const CardUse&) = delete;
    CardUse& operator=(const CardUse&) = delete;
    std::optional<uint64_t> read();   // nullopt: Windows has no such counter, or it failed

private:
    void *query_ = nullptr, *counter_ = nullptr;
};

// True when `bytes` more of this PC's memory leave Windows and the other programs 2 GiB, of the RAM and of what can be committed (plan 31 task 8)
bool system_memory_for(uint64_t bytes);

// Where the graphics share the computer's memory (a Mac): how much more they may take, 2 GiB left for the system and the other programs.
// nullopt: the card has its own memory
std::optional<uint64_t> shared_memory_free();

extern const char* const kWindowSurface;   // the Vulkan extension that shows a picture in one of this system's windows

}  // namespace otaru::gpu
