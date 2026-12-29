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

}  // namespace otaru::gpu
