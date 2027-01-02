// mcp_app_client (plan 33 task 4, R14): otaru-mcp's question to the running OTARU, against a pretended one: this program with AiChannel, or with a plain
// pipe server that took the name first. No window. The pipe names are this run's own. The two tools end to end, with the real two programs, are gui_ai's.
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "app/ai_channel.hpp"
#include "mcp/app_client.hpp"
#include "mcp/tools.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Json = nlohmann::json;

namespace {

#ifdef _WIN32
const std::wstring kSelf = L"test_mcp_app_client.exe";
#else
const std::wstring kSelf = L"test_mcp_app_client";
#endif
const std::wstring kRun = L"otaru-ai-client-test-" + std::to_wstring(QCoreApplication::applicationPid()) + L"-";
constexpr const char* kNoApp = "OTARU is not running, or Settings > Allow AI Control is off";

struct Asked {
    std::string why;   // empty: answered
    mcp::AppAnswer answer;
    qint64 ms = 0;
};
// The client on its own thread, as in otaru-mcp, while this thread is the app's
Asked ask(const std::wstring& pipe, const Json& request, const std::wstring& exe = kSelf, int ms = 3000, int cancel_after = -1) {
    Asked r;
    std::atomic<bool> cancelled{false};
    const std::unique_ptr<QThread> t(QThread::create([&] {
        try {
            r.answer = mcp::ask_app(request, cancelled, pipe, exe, ms);
        } catch (const mcp::Refusal& e) {
            r.why = e.what();
        }
    }));
    QElapsedTimer clock;
    clock.start();
    t->start();
    while (!t->isFinished()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
        if (cancel_after >= 0 && clock.elapsed() > cancel_after) cancelled = true;
    }
    r.ms = clock.elapsed();
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const std::wstring name = kRun + L"a";
    CHECK_EQ(ask(name, Json::object()).why, std::string(kNoApp));   // nobody there

    Json seen;
    AiChannel channel(
        [&](const Json& r, AiChannel::Reply reply) {
            seen = r;
            const std::string op = r.value("op", "");
            if (op == "picture") reply({{"result", {{"n", 1}}}}, QByteArray(7 * 1024 * 1024, 'j'));
            else if (op == "too big") reply({{"result", {{"n", 1}}}}, QByteArray(9 * 1024 * 1024, 'j'));
            else if (op == "problem") reply({{"problem", "no photo is open"}}, {});
            else if (op == "odd") reply({{"result", 3}}, {});
            else if (op != "silent") reply({{"result", {{"you", op}}}}, {});
        },
        nullptr, name, kSelf, 4000);
    channel.set_on(true);
    Asked a = ask(name, {{"op", "x"}, {"name", "서울"}});
    CHECK(a.why.empty() && a.answer.result == Json({{"you", "x"}}) && a.answer.picture.isEmpty());
    CHECK(seen.at("name") == "서울");
    a = ask(name, {{"op", "picture"}});
    CHECK(a.why.empty() && a.answer.picture == QByteArray(7 * 1024 * 1024, 'j'));
    CHECK(ask(name, {{"op", "too big"}}).why.starts_with("the connection to OTARU broke"));
    CHECK_EQ(ask(name, {{"op", "problem"}}).why, std::string("no photo is open"));
    CHECK(ask(name, {{"op", "odd"}}).why.starts_with("the connection to OTARU broke"));
    a = ask(name, {{"op", "silent"}}, kSelf, 300);
    CHECK(a.why.starts_with("OTARU did not answer in time") && a.ms < 1500);
    a = ask(name, {{"op", "silent"}}, kSelf, 3000, 200);
    CHECK(a.why == "cancelled" && a.ms < 1500);
    a = ask(name, {{"op", "silent"}}, kSelf, 9000);   // the app cuts it off
    CHECK(a.why.starts_with("the connection to OTARU broke") && a.ms < 6000);
    seen = nullptr;
    CHECK_EQ(ask(name, {{"op", "x"}, {"text", std::string(2 * 1024 * 1024, 'x')}}).why, std::string("too much at a time"));
    CHECK(seen.is_null());
    CHECK(ask(name, {{"op", "x"}}).why.empty());

    // another program took the name first: it gets no byte
    QLocalServer thief;
    CHECK(thief.listen(QString::fromStdWString(kRun + L"b")));
    CHECK_EQ(ask(kRun + L"b", {{"op", "secret"}}, L"otaru.exe").why, std::string(kNoApp));
    for (int i = 0; i < 100 && !thief.hasPendingConnections(); ++i) thief.waitForNewConnection(10);
    CHECK(thief.hasPendingConnections());
    if (QLocalSocket* const s = thief.nextPendingConnection()) {
        s->waitForReadyRead(300);
        CHECK(s->bytesAvailable() == 0);
    }
    QDir tmp_dir(QDir::tempPath());   // a Mac's app::hold_name keeps a file for each name, and these names are this run's own
    for (const QString& f : tmp_dir.entryList({QString::fromStdWString(kRun) + QStringLiteral("*.lock")}, QDir::Files)) tmp_dir.remove(f);
    return check_result();
}
