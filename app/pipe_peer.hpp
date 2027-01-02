#pragma once
// The pipe between otaru.exe and otaru-mcp.exe (plan 33, R14), what both ends share: its name, the check of the program at the other end, and the
// messages. No window; needs no event loop.
#include <cstdint>
#include <filesystem>
#include <string>

#include <QByteArray>

#include <nlohmann/json.hpp>

namespace otaru::app {

inline constexpr qint64 kMaxPipeText = 1024 * 1024;           // the JSON of one message
inline constexpr qint64 kMaxPipeAnswer = 8 * 1024 * 1024;     // an answer with its picture

// "otaru-ai-<32 hex digits>" from a hash of the user's SID and the folder of the program (any case): the SID is not in it, and two OTARUs in two folders
// (an installed one and a test build) never meet.
std::wstring pipe_name(const std::wstring& user_sid, const std::filesystem::path& folder);
std::wstring pipe_name();   // this user's, this program's folder; empty when Windows does not say who the user is

extern const std::wstring kAppProgram, kMcpProgram;   // the two programs' file names
// What a program that crashed left of the pipe `name`, which nobody listens to now (hold_name): taken away, or listening would fail.
void drop_dead_pipe(const std::wstring& name);

std::filesystem::path this_program();   // its exe, as Windows names a process's image
int64_t now_filetime();                 // 100 ns since 1601, the clock of a process's start

enum class PipeEnd { Client, Server };
// True only when the process at the pipe's other end (`other` says which one that is) lives, is the file `exe` in this program's own folder and was started
// before `before`: a process id that was given to a new program after the connection was made is not taken for the one that connected.
bool is_peer(qintptr socket, PipeEnd other, const std::wstring& exe, int64_t before);

// One message: the sizes of its two parts (4 bytes each, little endian), the JSON, the picture.
QByteArray pipe_message(const nlohmann::json& json, const QByteArray& picture = {});
enum class PipeRead { More, Whole, Bad };   // Bad: over a limit, more than one message, broken JSON, not an object, or nested over 64 deep
PipeRead read_pipe_message(const QByteArray& bytes, qint64 max_picture, nlohmann::json& json, QByteArray& picture);

}  // namespace otaru::app
