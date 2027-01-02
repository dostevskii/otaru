#pragma once
#include "engine/settings.hpp"
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace otaru::cli {

struct RenderOptions {
    RenderSettings settings;
    bool dump_taps = false;
    std::string dump_dir;
    bool timings = false;
    OutputGamut output_gamut = OutputGamut::Oklch;   // --output-gamut oklch|cam16_classic (P10-R2)
};
// opts = the arguments after <in> <out>. --settings FILE is applied first, then the other flags on top of it,
// whatever their position. nullopt = usage error (unknown flag, missing value, bad number).
// Throws std::runtime_error for an unreadable or invalid --settings file.
std::optional<RenderOptions> parse_render_options(const std::vector<std::string>& opts);

// args exclude the program name; all strings are UTF-8. Returns the process exit code and never throws.
int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);

// This process, the most RAM it has held so far, in bytes (bench)
uint64_t peak_working_set();

}  // namespace otaru::cli
