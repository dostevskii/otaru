#include "engine/gpu/card_use.hpp"

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <cstring>
#include <cwchar>
#include <iterator>

namespace otaru::gpu {

const char* const kWindowSurface = "VK_KHR_win32_surface";

CardUse::CardUse(const uint8_t (&luid)[8]) {
    LUID id;
    std::memcpy(&id, luid, sizeof id);
    wchar_t path[128];
    std::swprintf(path, std::size(path), L"\\GPU Adapter Memory(luid_0x%08lX_0x%08lX_phys_0)\\Dedicated Usage", (unsigned long)(id.HighPart), id.LowPart);
    if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) query_ = nullptr;
    if (query_ && PdhAddEnglishCounterW(query_, path, 0, &counter_) != ERROR_SUCCESS) counter_ = nullptr;
}

CardUse::~CardUse() {
    if (query_) PdhCloseQuery(query_);
}

std::optional<uint64_t> CardUse::read() {
    PDH_FMT_COUNTERVALUE v{};
    if (!counter_ || PdhCollectQueryData(query_) != ERROR_SUCCESS || PdhGetFormattedCounterValue(counter_, PDH_FMT_LARGE, nullptr, &v) != ERROR_SUCCESS ||
        (v.CStatus != PDH_CSTATUS_VALID_DATA && v.CStatus != PDH_CSTATUS_NEW_DATA) || v.largeValue < 0)
        return std::nullopt;
    return uint64_t(v.largeValue);
}

bool system_memory_for(uint64_t bytes) {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    const uint64_t want = bytes + (uint64_t(2) << 30);
    return GlobalMemoryStatusEx(&m) && m.ullAvailPhys >= want && m.ullAvailPageFile >= want;
}

std::optional<uint64_t> shared_memory_free() { return std::nullopt; }

}  // namespace otaru::gpu
