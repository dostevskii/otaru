#pragma once
// Plan 32 (R11): a Lightroom smart collection's rules (the Lua table in AgLibraryCollectionContent.content) as OTARU's. All of them or none: a rule left
// out would show other photos. Only the conditions seen in a real catalog are known.
#include <optional>
#include <string>
#include <string_view>

#include "app/photo_filter.hpp"   // SmartRules

namespace otaru::convert {

struct SmartOutcome { std::optional<app::SmartRules> rules; std::wstring why; bool approximate = false; };   // rules empty: skipped, and why
// Never runs anything: `name = value` tables are read, anything else is unreadable. why: the condition's name, or a text of the current language; with
// approximate it says what differs.
SmartOutcome smart_from_lua(std::string_view content);

}  // namespace otaru::convert
