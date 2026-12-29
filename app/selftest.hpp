#pragma once
// GUI self-tests (P7-R11): the real app driven from inside, shown without activation, closed by itself. One result
// line `selftest-<mode>: ...` in English; exit 0 pass, 1 fail or timeout, 2 the photo could not be loaded, 3 another
// OTARU self-test is running (claim_selftest_lock: one at a time, the 2026-11-14 incident; the line then reads
// `selftest-<mode>: busy: another OTARU self-test is running`). A --data-dir that catalog_dir_refusal refuses ends it
// before anything else: `selftest-<mode>: data-dir refused: <why>`, exit 1 (P9-R16, F1, P9-R26); an accepted one is a
// test catalog the mode opens (open_catalog(<d>, true); a failure: `selftest-<mode>: catalog: <why>`, exit 1). The
// user's app.json and catalogs are neither read nor written.
#include <filesystem>
#include <string>

#include "app/options.hpp"

namespace otaru::app {

int run_selftest(const Options& o);   // o.selftest is set and a QApplication exists
// One result line to stdout (std::fputs + std::fflush) and, when report is not empty, to that file.
void print_line(const std::string& line, const std::filesystem::path& report);

}  // namespace otaru::app
