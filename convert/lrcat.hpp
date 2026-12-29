#pragma once
// Plan 32 (R2, R3, R4): a Lightroom Classic catalog (.lrcat, SQLite) read into a SourceCatalog. SQLite only ever opens a copy in a temp folder: the
// catalog and its folder are read as plain files, and nothing is made beside it.
#include <atomic>
#include <filesystem>

#include "app/platform.hpp"   // CopyHooks
#include "convert/model.hpp"
#include "convert/report.hpp"

namespace otaru::convert {

// The names beside a catalog that say it is open, and that belong to its state (R2).
bool lightroom_lock(const std::filesystem::path& lrcat);   // <name>.lrcat.lock is there
// R2: `lrcat` and its -wal / -journal into `dir` (a new temp folder). Returns the copy's path. ConvertError: in use, changed while copying, no space,
// unreadable. Cancelled. What was copied by then is left in `dir`, for the caller to delete with it.
std::filesystem::path copy_source(const std::filesystem::path& lrcat, const std::filesystem::path& dir, const std::atomic<bool>& stop, const Progress&,
                                  const app::CopyHooks& hooks = {});
// The whole read, on the calling thread (its own QSqlDatabase connection, closed and removed before the temp folder goes). Needs a QCoreApplication (Qt
// loads the SQLite plugin). Throws ConvertError or Cancelled; the report is added to only when it returns.
SourceCatalog read_lrcat(const std::filesystem::path& lrcat, Report&, const std::atomic<bool>& stop, const Progress&);

}  // namespace otaru::convert
