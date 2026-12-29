#pragma once
// Plan 32 (R7, R8, R9, R13): a new OTARU catalog out of a resolved source, written through OTARU's own stores only.
#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "convert/model.hpp"
#include "convert/report.hpp"
#include "convert/resolve.hpp"

namespace otaru::convert {

std::wstring collection_name(const std::vector<std::wstring>& sets, const std::wstring& name);   // R7, 1..64 characters
std::filesystem::path suggested_catalog(const std::filesystem::path& documents);                 // R13
std::optional<app::Str> target_refusal(const std::filesystem::path& dir, const SourceCatalog&, const Resolved&);   // nullopt: may be made
// Writes the catalog at dir and conversion-report.txt in it (in app::language()); adds to the report. The photo list is written last. Throws
// ConvertError or Cancelled; then everything this call made in `dir` is gone again (what would not go is named in a ConvertError).
void write_catalog(const SourceCatalog&, const Resolved&, const std::filesystem::path& dir, Report&, const std::atomic<bool>& stop, const Progress&);

}  // namespace otaru::convert
