#pragma once
// otaru-mcp's tools (plan 33): one table that both the tool list and the calls are made from, and the checks every call goes through. The program that
// calls may have been tricked by a text it read, so every input is hostile here. What leaves holds no path, no GPS, no serial number and none of the
// place, creator and copyright fields (R6, R7).
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace otaru::mcp {

struct ToolContext {
    std::function<void(double done, double total)> progress;   // any time, from the tool's thread; the protocol leaves out what is too often
    const std::atomic<bool>& cancelled;                        // look at it in every long loop, and return anything: the answer is not sent
};
struct ToolResult {
    nlohmann::json structured;    // an object; its text is sent too
    std::vector<uint8_t> jpeg;    // a picture beside it, when not empty
    bool error = false;
    std::string text;             // an error's sentence
};
struct Tool {
    std::string name, description;
    nlohmann::json input_schema;   // what `call` checks the arguments with: type, enum, minimum, maximum, maxLength, items, minItems, maxItems, properties, required
    nlohmann::json hints;          // the protocol's tool annotations
    std::function<ToolResult(const nlohmann::json&, ToolContext&)> run;
};

// A refusal in our own words, sent as it is: never a path, never another exception's what() (R6).
struct Refusal : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Options {
    std::filesystem::path catalog, export_dir, config;   // empty: not given
    // no catalog: every one that OTARU has opened on this PC (owner 2026-12-31), as app.json knows them
    std::string problem;                                 // the arguments cannot be used: every tool but list_settings answers this
};
// R1: [--catalog <folder.otaru>] [--export-dir <folder>] [--config <app.json>]. Never throws and looks at no file.
Options read_options(const std::vector<std::wstring>& args);
// R11 at the start, for the person who registers the server: says on stderr when export_photos will refuse the folder (it looks again itself). Reads the
// catalogs and may wait for a sleeping drive: on a thread of its own. Never throws.
void check_export_dir(const Options& options);

// The seven tools, always in the same order, and list_catalogs before them when no catalog was given. A catalog is opened by the first call that needs it.
// The first answer that tells something of the user's photos carries "notice": where it goes, for the AI to pass on.
std::vector<Tool> make_tools(const Options& options);

// One line for each argument that does not fit the schema, all of them.
std::vector<std::string> argument_problems(const nlohmann::json& args, const nlohmann::json& schema);

// Checks the arguments and runs the tool. Never throws: an exception is a fixed sentence (R6), its own text goes to stderr.
ToolResult call(const Tool& tool, const nlohmann::json& args, ToolContext& context);

}  // namespace otaru::mcp
