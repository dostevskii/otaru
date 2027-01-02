// pipe_peer (plan 33 task 4, R14): the pipe between otaru.exe and otaru-mcp.exe: its name, the check of the program at the other end, the message limits,
// and AiChannel, the listening end, against peers that send too much, broken JSON, half a message or nothing, or never read. No window, no GPU.
// The peers are this program itself, started again (`--client`, `--serve`, `--hold`), and a copy of it under another name and in another folder. Every pipe
// has a name of its own for this run: never the one a real OTARU uses.
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/ai_channel.hpp"
#include "app/pipe_peer.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <poll.h>
#include <unistd.h>
#include "app/files.hpp"
#endif

using namespace otaru::app;
using Json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
const std::wstring kSelf = L"test_pipe_peer.exe";
#else
const std::wstring kSelf = L"test_pipe_peer";
#endif
const std::wstring kOther = L"test_pipe_peer_other.exe";

bool until(const std::function<bool()>& done, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

std::wstring user_sid() {
#ifndef _WIN32
    return std::to_wstring(getuid());
#else
    HANDLE token = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    std::vector<char> b(1024);
    DWORD n = 0;
    GetTokenInformation(token, TokenUser, b.data(), DWORD(b.size()), &n);
    CloseHandle(token);
    wchar_t* text = nullptr;
    ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(b.data())->User.Sid, &text);
    const std::wstring sid = text;
    LocalFree(text);
    return sid;
#endif
}

void test_name() {
    const std::wstring sid = L"S-1-5-21-1111111111-2222222222-3333333333-1001";
    const std::wstring a = pipe_name(sid, L"C:\\Program Files\\OTARU");
    CHECK(a == pipe_name(sid, L"C:\\Program Files\\OTARU") && a == pipe_name(sid, L"c:\\program files\\otaru"));
    CHECK(a.starts_with(L"otaru-ai-") && a.size() == 9 + 32);
    CHECK(a.find(sid) == a.npos && a.find(L"1111111111") == a.npos && a.find(L"1001") == a.npos);
    CHECK(a != pipe_name(L"S-1-5-21-1111111111-2222222222-3333333333-1002", L"C:\\Program Files\\OTARU"));
    CHECK(a != pipe_name(sid, L"C:\\Other\\OTARU"));
    CHECK(!pipe_name().empty() && pipe_name() == pipe_name());
    CHECK(pipe_name() == pipe_name(user_sid(), this_program().parent_path()));
    CHECK(pipe_name().find(user_sid()) == std::wstring::npos);
    CHECK(fs::exists(this_program()) && this_program().filename() == kSelf);
}

PipeRead read_of(const QByteArray& b, qint64 max_picture = 0) {
    Json j;
    QByteArray p;
    return read_pipe_message(b, max_picture, j, p);
}
QByteArray raw_message(const QByteArray& text, quint32 text_size, quint32 picture_size) {
    QByteArray b;
    for (const quint32 n : {text_size, picture_size})
        for (int i = 0; i < 4; ++i) b.append(char(n >> (8 * i)));
    return b + text;
}

void test_messages() {
    const Json j = {{"op", "current"}, {"name", "서울"}};
    const QByteArray picture("\xff\xd8\0abc", 6);
    const QByteArray b = pipe_message(j, picture);
    Json got;
    QByteArray pic;
    CHECK(read_pipe_message(b, 100, got, pic) == PipeRead::Whole && got == j && pic == picture);
    for (const qsizetype n : {0, 3, 7, 8, 20}) CHECK(read_of(b.left(n), 100) == PipeRead::More);
    CHECK(read_of(b.left(b.size() - 1), 100) == PipeRead::More);
    CHECK(read_of(b + "x", 100) == PipeRead::Bad);      // more than one message
    CHECK(read_of(b, 5) == PipeRead::Bad);              // a picture over the limit, refused from its size alone
    CHECK(read_of(b.left(8), 5) == PipeRead::Bad);
    CHECK(read_of(raw_message({}, quint32(kMaxPipeText) + 1, 0)) == PipeRead::Bad);
    CHECK(read_of(raw_message({}, 0xffffffffu, 0xffffffffu), kMaxPipeAnswer) == PipeRead::Bad);
    CHECK(read_of(raw_message({}, quint32(kMaxPipeText), 0)) == PipeRead::More);
    for (const char* text : {"{", "[1]", "3", "null", "", "{\"a\":\"\xff\"}"}) CHECK(read_of(raw_message(text, quint32(strlen(text)), 0)) == PipeRead::Bad);
    const auto deep = [](int n) { return "{\"a\":" + QByteArray(n, '[') + QByteArray(n, ']') + "}"; };
    CHECK(read_of(raw_message(deep(63), quint32(deep(63).size()), 0)) == PipeRead::Whole);
    CHECK(read_of(raw_message(deep(64), quint32(deep(64).size()), 0)) == PipeRead::Bad);
    CHECK(read_of(raw_message(deep(500'000), quint32(deep(500'000).size()), 0)) == PipeRead::Bad);   // no stack overflow
}

// ---- this program as a peer

int client(const QString& name) {   // connects, asks, prints the answer's text or "no answer"
    QLocalSocket s;
    s.connectToServer(name);
    if (!s.waitForConnected(1000)) return 3;
    const QByteArray ask = pipe_message({{"op", "hello"}});
    s.write(ask);
    QByteArray b;
    Json j;
    QByteArray p;
    while (read_pipe_message(b, kMaxPipeAnswer, j, p) == PipeRead::More && s.waitForReadyRead(5000)) b += s.readAll();
    printf("%s\n", j.is_object() ? j.dump().c_str() : "no answer");
    return 0;
}

int hold(const std::wstring& name) {   // an OTARU that took the mutex first
#ifdef _WIN32
    CreateMutexW(nullptr, FALSE, (L"Global\\" + name).c_str());
#else
    CHECK(hold_name(name));
#endif
    printf("held\n");
    fflush(stdout);
    char c;
    fread(&c, 1, 1, stdin);
    return 0;
}

QString run(const fs::path& exe, const QStringList& args) {
    QProcess p;
    p.start(QString::fromStdWString(exe.wstring()), args);
    CHECK(p.waitForStarted(5000));
    CHECK(until([&] { return p.state() == QProcess::NotRunning; }, 15'000));
    if (p.state() != QProcess::NotRunning) p.kill(), p.waitForFinished(3000);
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

const std::wstring kRun = L"otaru-ai-test-" + std::to_wstring(QCoreApplication::applicationPid()) + L"-";
QString q(const std::wstring& s) { return QString::fromStdWString(s); }

void test_who(const fs::path& other_name, const fs::path& other_folder) {
    int asked = 0;
    AiChannel channel(
        [&](const Json& r, AiChannel::Reply reply) {
            ++asked;
            reply({{"you", r.at("op")}}, {});
        },
        nullptr, kRun + L"who", kSelf);
    CHECK(!channel.listening());   // off until it is told
    CHECK_EQ(run(this_program(), {"--client", q(kRun + L"who")}).toStdString(), std::string());   // nobody there
    channel.set_on(true);
    CHECK(channel.listening());
    CHECK_EQ(run(this_program(), {"--client", q(kRun + L"who")}).toStdString(), std::string("{\"you\":\"hello\"}"));
    CHECK(asked == 1);
    // another program of this folder; a program of the right name in another folder: dropped without an answer, the handler not asked
    CHECK_EQ(run(other_name, {"--client", q(kRun + L"who")}).toStdString(), std::string("no answer"));
    CHECK_EQ(run(other_folder, {"--client", q(kRun + L"who")}).toStdString(), std::string("no answer"));
    CHECK(asked == 1 && channel.listening());
    channel.set_on(false);
    CHECK(!channel.listening());
    CHECK_EQ(run(this_program(), {"--client", q(kRun + L"who")}).toStdString(), std::string());

    // the check itself, on both ends of one pipe, and the process id that was given away: a process started after the connection is not the peer
    QLocalServer server;
    CHECK(server.listen(q(kRun + L"id")));
    QLocalSocket s;
    s.connectToServer(server.serverName());
    CHECK(until([&] { return server.hasPendingConnections(); }));
    QLocalSocket* const end = server.nextPendingConnection();
    const qintptr at_server = end->socketDescriptor();
    const qintptr at_client = s.socketDescriptor();
    const int64_t now = now_filetime();
    CHECK(is_peer(at_server, PipeEnd::Client, kSelf, now) && is_peer(at_client, PipeEnd::Server, kSelf, now));
    CHECK(!is_peer(at_server, PipeEnd::Client, L"otaru-mcp.exe", now) && !is_peer(at_client, PipeEnd::Server, L"otaru.exe", now));
    CHECK(!is_peer(at_server, PipeEnd::Client, kSelf, now - 10'000'000ll * 3600));   // this process did not run an hour ago
    CHECK(!is_peer(at_client, PipeEnd::Server, kSelf, now - 10'000'000ll * 3600));
    CHECK(!is_peer(qintptr(-1), PipeEnd::Client, kSelf, now));   // no pipe (INVALID_HANDLE_VALUE)
}

void test_bad_peers() {
    int asked = 0;
    AiChannel::Reply kept;
    AiChannel channel(
        [&](const Json& r, AiChannel::Reply reply) {
            ++asked;
            const std::string op = r.value("op", "");
            if (op == "later") kept = std::move(reply);
            else if (op == "throw") throw std::runtime_error("C:\\SECRETDIR");
            else reply({{"ok", true}}, op == "big" ? QByteArray(6 * 1024 * 1024, 'x') : QByteArray());
        },
        nullptr, kRun + L"bad", kSelf, 1500);
    channel.set_on(true);
    const auto connected = [&] {
        auto s = std::make_unique<QLocalSocket>();
        s->connectToServer(q(kRun + L"bad"));
        CHECK(s->state() == QLocalSocket::ConnectedState);
        return s;
    };
    const auto answer = [&](QLocalSocket& s, int ms = 3000) {   // null: the connection was cut without one
        QByteArray b, p;
        Json j;
        until([&] {
            b += s.readAll();
            return read_pipe_message(b, kMaxPipeAnswer, j, p) != PipeRead::More || s.state() == QLocalSocket::UnconnectedState;
        }, ms);
        return j;
    };
    const auto good = [&] {   // the app still listens
        const auto s = connected();
        s->write(pipe_message({{"op", "x"}}));
        const Json j = answer(*s);
        CHECK(j == Json({{"ok", true}}));
    };
    good();
    const auto cut = [&](const QByteArray& bytes) {
        const int before = asked;
        const auto s = connected();
        s->write(bytes);
        CHECK(until([&] { return s->state() == QLocalSocket::UnconnectedState; }, 1000));   // at once, not by the timer
        CHECK(asked == before);
        good();
    };
    cut(raw_message(QByteArray(2 * 1024 * 1024, 'x'), 2 * 1024 * 1024, 0));   // over 1 MiB
    cut(pipe_message({{"op", "x"}}, "picture"));                              // a request has no picture
    cut(raw_message("{broken", 7, 0));
    cut(raw_message("[]", 2, 0));
    cut(raw_message(QByteArray(400'000, '['), 400'000, 0));
    cut(pipe_message({{"op", "x"}}) + "more");
    {   // dropped in the middle of a message
        const int before = asked;
        for (int i = 0; i < 100; ++i) {
            const auto s = connected();
            s->write(raw_message("{\"op\"", 100, 0));
            s->abort();
            if (i % 20 == 19) until([] { return false; }, 5);   // both ends are this thread: it must listen now and then (Qt keeps 50 places)
        }
        good();
        CHECK(asked == before + 1);
    }
    {   // the asker is gone before the answer
        auto s = connected();
        s->write(pipe_message({{"op", "later"}}));
        CHECK(until([&] { return bool(kept); }));
        s.reset();
        until([] { return false; }, 50);
        kept({{"ok", true}}, {});
        kept = nullptr;
        good();
    }
    {   // a second answer is not sent
        const auto s = connected();
        s->write(pipe_message({{"op", "later"}}));
        CHECK(until([&] { return bool(kept); }));
        kept({{"n", 1}}, {});
        kept({{"n", 2}}, {});
        kept = nullptr;
        until([] { return false; }, 100);
        CHECK(s->readAll() == pipe_message({{"n", 1}}));
    }
    {   // the handler throws: a sentence of ours, never the exception's own
        const auto s = connected();
        s->write(pipe_message({{"op", "throw"}}));
        const Json j = answer(*s);
        CHECK(j.contains("problem") && j.dump().find("SECRETDIR") == std::string::npos);
    }
    {   // one that never reads its 6 MiB: this thread is never held up, and it is cut off by the timer
        QLocalSocket s;
        s.setReadBufferSize(1);
        s.connectToServer(q(kRun + L"bad"));
        s.write(pipe_message({{"op", "big"}}));
        QElapsedTimer t, gap;
        t.start();
        gap.start();
        qint64 longest = 0;
        const auto open_still = [&] {   // the other end has not hung up
#ifdef _WIN32
            return PeekNamedPipe(reinterpret_cast<HANDLE>(s.socketDescriptor()), nullptr, 0, nullptr, nullptr, nullptr) != 0;
#else
            pollfd f{int(s.socketDescriptor()), POLLOUT, 0};
            return poll(&f, 1, 0) >= 0 && !(f.revents & POLLHUP);
#endif
        };
        while (open_still() && t.elapsed() < 5000) {   // Qt's own state stands still: it does not read
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            longest = std::max(longest, gap.restart());
            QThread::msleep(1);
        }
        CHECK(t.elapsed() >= 1000 && t.elapsed() < 3500);
        CHECK(longest < 100);
        std::cout << "a peer that never reads: cut off after " << t.elapsed() << " ms, the longest gap " << longest << " ms\n";
        good();
    }
    {   // four that say nothing: a fifth is refused; the four are cut off by the timer, then there is room again
        until([] { return false; }, 50);   // the one before is gone
        std::vector<std::unique_ptr<QLocalSocket>> idle;
        for (int i = 0; i < AiChannel::kMaxOpen; ++i) idle.push_back(connected());
        until([] { return false; }, 100);
        const auto s = connected();
        CHECK(until([&] { return s->state() == QLocalSocket::UnconnectedState; }, 500));
        CHECK(std::ranges::all_of(idle, [](const auto& i) { return i->state() == QLocalSocket::ConnectedState; }));
        CHECK(until([&] { return std::ranges::all_of(idle, [](const auto& i) { return i->state() == QLocalSocket::UnconnectedState; }); }, 4000));
        good();
    }
    {   // off: every connection ends at once
        const auto s = connected();
        s->write(pipe_message({{"op", "later"}}));
        CHECK(until([&] { return bool(kept); }));
        channel.set_on(false);
        CHECK(until([&] { return s->state() == QLocalSocket::UnconnectedState; }, 500));
        kept({{"ok", true}}, {});   // nobody there
        channel.set_on(true);
        good();
    }
}

void test_first_holder() {
    QProcess holder;
    holder.start(q(this_program().wstring()), {"--hold", q(kRun + L"first")});
    CHECK(until([&] { return holder.bytesAvailable() > 0; }));
    const auto handler = [](const Json&, AiChannel::Reply reply) { reply({{"ok", true}}, {}); };
    AiChannel channel(handler, nullptr, kRun + L"first", kSelf);
    channel.set_on(true);
    CHECK(!channel.listening());   // another OTARU was first
    QLocalSocket s;
    s.connectToServer(q(kRun + L"first"));
    CHECK(s.state() == QLocalSocket::UnconnectedState);
    holder.write("x");
    CHECK(until([&] { return holder.state() == QProcess::NotRunning; }));
    CHECK(until([&] { return channel.listening(); }, AiChannel::kTryAgainMs + 2000));   // that one ended: this one takes over by itself
    AiChannel second(handler, nullptr, kRun + L"first", kSelf);
    second.set_on(true);
    CHECK(!second.listening() && channel.listening());
    channel.set_on(false);
    second.set_on(false);
    second.set_on(true);
    CHECK(second.listening());
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() == 3 && args[1] == "--client") return client(args[2]);
    if (args.size() == 3 && args[1] == "--hold") return hold(args[2].toStdWString());

    // Copies that start: the DLLs are beside this exe, so the other name is beside it too, and the other folder's copy gets them through PATH.
    const fs::path here = this_program().parent_path(), other_name = here / kOther;
    QTemporaryDir tmp;
    const fs::path other_folder = fs::path(tmp.path().toStdWString()) / kSelf;
    std::error_code ec;
    fs::copy_file(this_program(), other_name, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    fs::copy_file(this_program(), other_folder, ec);
    CHECK(!ec);
#ifdef _WIN32
    qputenv("PATH",QFileInfo(app.applicationFilePath()).absolutePath().replace('/', '\\').toLocal8Bit() + ";" + qgetenv("PATH"));
#endif

    test_name();
    test_messages();
    test_who(other_name, other_folder);
    test_bad_peers();
    test_first_holder();
    fs::remove(other_name, ec);
    QDir tmp_dir(QDir::tempPath());   // a Mac's app::hold_name keeps a file for each name, and these names are this run's own
    for (const QString& f : tmp_dir.entryList({QString::fromStdWString(kRun) + QStringLiteral("*.lock")}, QDir::Files)) tmp_dir.remove(f);
    return check_result();
}
