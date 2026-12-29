#include "app/pipe_peer.hpp"

#include <utility>

#include <QCryptographicHash>
#include <QString>

#include "app/library.hpp"   // fold_case

#include <windows.h>
#include <sddl.h>

namespace otaru::app {

using Json = nlohmann::json;

namespace {

constexpr int kMaxDepth = 64;
constexpr qsizetype kHead = 8;   // the two sizes

std::filesystem::path program_of(HANDLE process) {   // empty: Windows does not say
    std::wstring s(32768, L'\0');
    DWORD n = DWORD(s.size());
    if (!QueryFullProcessImageNameW(process, 0, s.data(), &n)) return {};
    s.resize(n);
    return s;
}

int64_t value(const FILETIME& t) { return int64_t(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime); }

quint32 size_at(const QByteArray& b, int at) {
    quint32 n = 0;
    for (int i = 0; i < 4; ++i) n |= quint32(uchar(b[at + i])) << (8 * i);
    return n;
}

}  // namespace

std::wstring pipe_name(const std::wstring& user_sid, const std::filesystem::path& folder) {
    const std::wstring text = user_sid + L"|" + fold_case(folder.wstring());
    const QByteArray hash = QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char*>(text.data()), qsizetype(text.size() * sizeof(wchar_t))),
                                                     QCryptographicHash::Sha256);
    return L"otaru-ai-" + QString::fromLatin1(hash.toHex().left(32)).toStdWString();
}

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

bool is_peer(void* pipe, PipeEnd other, const std::wstring& exe, int64_t before) {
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

QByteArray pipe_message(const Json& json, const QByteArray& picture) {
    const std::string text = json.dump(-1, ' ', false, Json::error_handler_t::replace);
    QByteArray b;
    b.reserve(kHead + qsizetype(text.size()) + picture.size());
    for (const quint32 n : {quint32(text.size()), quint32(picture.size())})
        for (int i = 0; i < 4; ++i) b.append(char(n >> (8 * i)));
    b.append(text.data(), qsizetype(text.size()));
    return b.append(picture);
}

PipeRead read_pipe_message(const QByteArray& bytes, qint64 max_picture, Json& json, QByteArray& picture) {
    if (bytes.size() < kHead) return PipeRead::More;
    const qint64 text_size = size_at(bytes, 0), picture_size = size_at(bytes, 4), whole = kHead + text_size + picture_size;
    if (text_size > kMaxPipeText || picture_size > max_picture || bytes.size() > whole) return PipeRead::Bad;
    if (bytes.size() < whole) return PipeRead::More;
    struct TooDeep {};
    Json j;
    try {   // the parser itself does not recurse; a tree this deep would, when it is destroyed
        j = Json::parse(bytes.constData() + kHead, bytes.constData() + kHead + text_size,
                        [](int depth, Json::parse_event_t e, Json&) {
                            if (depth >= kMaxDepth && (e == Json::parse_event_t::object_start || e == Json::parse_event_t::array_start)) throw TooDeep();
                            return true;
                        });
    } catch (const TooDeep&) {
        return PipeRead::Bad;
    } catch (const Json::exception&) {
        return PipeRead::Bad;
    }
    if (!j.is_object()) return PipeRead::Bad;
    json = std::move(j);
    picture = bytes.sliced(kHead + text_size);
    return PipeRead::Whole;
}

}  // namespace otaru::app
