#include "cli/cli.hpp"

#include <sys/resource.h>

uint64_t otaru::cli::peak_working_set() {
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return uint64_t(u.ru_maxrss);   // bytes on macOS
}
