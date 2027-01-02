// The two ends of the pipe (a Unix socket) as macOS knows them
#include "app/pipe_peer.hpp"

#include "app/library.hpp"   // fold_case

#include <libproc.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <QLocalServer>

namespace otaru::app {

const std::wstring kAppProgram = L"otaru", kMcpProgram = L"otaru-mcp";

namespace {

constexpr int64_t kEpoch = 116'444'736'000'000'000;   // 1970 in 100 ns since 1601

std::filesystem::path program_of(pid_t id) {
    char s[PROC_PIDPATHINFO_MAXSIZE];
    const int n = proc_pidpath(id, s, sizeof s);
    return n > 0 ? std::filesystem::path(std::string(s, size_t(n))) : std::filesystem::path();
}

}  // namespace

std::wstring pipe_name() { return pipe_name(std::to_wstring(getuid()), this_program().parent_path()); }

std::filesystem::path this_program() { return program_of(getpid()); }

int64_t now_filetime() {
    timeval t;
    gettimeofday(&t, nullptr);
    return kEpoch + int64_t(t.tv_sec) * 10'000'000 + int64_t(t.tv_usec) * 10;
}

bool is_peer(qintptr socket, PipeEnd, const std::wstring& exe, int64_t before) {
    pid_t id = 0;
    socklen_t n = sizeof id;
    uid_t user;
    gid_t group;
    if (getsockopt(int(socket), SOL_LOCAL, LOCAL_PEERPID, &id, &n) != 0 || getpeereid(int(socket), &user, &group) != 0 || user != getuid()) return false;
    proc_bsdinfo b;
    if (proc_pidinfo(id, PROC_PIDTBSDINFO, 0, &b, sizeof b) != int(sizeof b)) return false;   // it has ended
    const int64_t started = kEpoch + int64_t(b.pbi_start_tvsec) * 10'000'000 + int64_t(b.pbi_start_tvusec) * 10;
    const std::filesystem::path theirs = program_of(id), ours = this_program();
    return started < before && !ours.empty() && fold_case(theirs.wstring()) == fold_case((ours.parent_path() / exe).wstring());
}

void drop_dead_pipe(const std::wstring& name) { QLocalServer::removeServer(QString::fromStdWString(name)); }

}  // namespace otaru::app
