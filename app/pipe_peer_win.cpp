// The pipe's two ends as Windows knows them
#include "app/pipe_peer.hpp"

#include "app/library.hpp"   // fold_case

#include <windows.h>
#include <sddl.h>

namespace otaru::app {

const std::wstring kAppProgram = L"otaru.exe", kMcpProgram = L"otaru-mcp.exe";

namespace {

std::filesystem::path program_of(HANDLE process) {   // empty: Windows does not say
    std::wstring s(32768, L'\0');
    DWORD n = DWORD(s.size());
    if (!QueryFullProcessImageNameW(process, 0, s.data(), &n)) return {};
    s.resize(n);
    return s;
}

int64_t value(const FILETIME& t) { return int64_t(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime); }

}  // namespace

std::wstring pipe_name() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    alignas(TOKEN_USER) char user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD n = 0;
    wchar_t* sid = nullptr;
    const bool known = GetTokenInformation(token, TokenUser, user, sizeof user, &n) && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid);
    CloseHandle(token);
    if (!known) return {};
    const std::wstring name = pipe_name(sid, this_program().parent_path());
    LocalFree(sid);
    return name;
}

std::filesystem::path this_program() { return program_of(GetCurrentProcess()); }

int64_t now_filetime() {
    FILETIME t;
    GetSystemTimePreciseAsFileTime(&t);
    return value(t);
}

bool is_peer(qintptr socket, PipeEnd other, const std::wstring& exe, int64_t before) {
    void* const pipe = reinterpret_cast<void*>(socket);
    ULONG id = 0;
    if (!(other == PipeEnd::Client ? GetNamedPipeClientProcessId(pipe, &id) : GetNamedPipeServerProcessId(pipe, &id))) return false;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
    if (!process) return false;
    FILETIME started, ended, kernel, user;
    const std::filesystem::path theirs = program_of(process), ours = this_program();
    const bool ok = WaitForSingleObject(process, 0) == WAIT_TIMEOUT && GetProcessTimes(process, &started, &ended, &kernel, &user) && value(started) < before &&
                    !ours.empty() && fold_case(theirs.wstring()) == fold_case((ours.parent_path() / exe).wstring());
    CloseHandle(process);
    return ok;
}

void drop_dead_pipe(const std::wstring&) {}   // a pipe ends with its program

}  // namespace otaru::app
