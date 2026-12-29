#include "mcp/app_client.hpp"

#include <QElapsedTimer>
#include <QLocalSocket>

#include "app/pipe_peer.hpp"
#include "mcp/tools.hpp"   // Refusal

namespace otaru::mcp {

using Json = nlohmann::json;
using namespace app;

namespace {
constexpr const char* kNoApp = "OTARU is not running, or Settings > Allow AI Control is off";
constexpr const char* kBroken = "the connection to OTARU broke; call get_current_photo to see how the photo is now";
}  // namespace

AppAnswer ask_app(const Json& request, const std::atomic<bool>& cancelled) { return ask_app(request, cancelled, pipe_name(), L"otaru.exe"); }

AppAnswer ask_app(const Json& request, const std::atomic<bool>& cancelled, const std::wstring& pipe, const std::wstring& exe, int ms) {
    const QByteArray message = pipe_message(request);
    if (message.size() > kMaxPipeText) throw Refusal("too much at a time");
    QLocalSocket s;
    const int64_t before = now_filetime();
    s.connectToServer(QString::fromStdWString(pipe));   // Windows gives the end at once, or says there is none
    if (s.state() != QLocalSocket::ConnectedState || !is_peer(reinterpret_cast<void*>(s.socketDescriptor()), PipeEnd::Server, exe, before)) throw Refusal(kNoApp);
    s.write(message);
    QElapsedTimer t;
    t.start();
    QByteArray bytes, picture;
    for (Json answer;;) {
        const PipeRead r = read_pipe_message(bytes, kMaxPipeAnswer, answer, picture);
        if (r == PipeRead::Bad) throw Refusal(kBroken);
        if (r == PipeRead::Whole) {
            if (const auto why = answer.find("problem"); why != answer.end() && why->is_string()) throw Refusal(why->get<std::string>());
            if (!answer.value("result", Json()).is_object()) throw Refusal(kBroken);
            return {std::move(answer["result"]), std::move(picture)};
        }
        if (cancelled) throw Refusal("cancelled");
        if (t.elapsed() > ms) throw Refusal("OTARU did not answer in time; call get_current_photo to see how the photo is now");
        s.waitForReadyRead(50);
        const QByteArray more = s.readAll();
        bytes += more;
        if (more.isEmpty() && s.state() != QLocalSocket::ConnectedState) throw Refusal(kBroken);
    }
}

}  // namespace otaru::mcp
