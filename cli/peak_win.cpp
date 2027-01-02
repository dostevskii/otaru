#include "cli/cli.hpp"

#include <windows.h>
#include <psapi.h>

uint64_t otaru::cli::peak_working_set() {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
    return pmc.PeakWorkingSetSize;
}
