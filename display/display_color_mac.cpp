#include "display/display_color.hpp"

#include <stdexcept>

namespace otaru::display {

MonitorInfo monitor_info(uintptr_t) { return {}; }

DisplayLut build_display_lut(const std::filesystem::path&, int) { throw std::runtime_error("macOS matches the colours to the monitor itself"); }

}  // namespace otaru::display
