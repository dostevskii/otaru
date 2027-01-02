#pragma once
// What the app's file code asks of the system (files_win.cpp, files_mac.cpp); there too: disk_root, network_place, free_bytes, normal_path, real_folder
// and crc32c of library.hpp.
#include <filesystem>
#include <string>

#include <QString>

namespace otaru::app {

std::filesystem::path long_path(const std::filesystem::path& p);   // the long form of an 8.3 name; empty: none

// save_file.cpp. `why`: what Qt says of the failure.
bool in_use(const std::filesystem::path& file, const QString& why, bool at_commit);   // a save failed because another program has `file` open
bool read_passes(const QString& why);   // a read failed for a moment only
// "<name>.XXXXXX" (a save's temp file) or "<name>.lock" (a record's, held while it is written) beside `file`: a save of it is under way.
bool being_saved(const std::filesystem::path& file);

// A name of this computer that one program at a time holds, until release_name or its end (a crash included). nullptr: another one has it.
void* hold_name(const std::wstring& name);
void release_name(void* held);

}  // namespace otaru::app
