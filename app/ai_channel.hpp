#pragma once
// otaru.exe's end of the pipe to otaru-mcp.exe (plan 33, R14). It listens only while it is on, answers only the otaru-mcp.exe of this program's folder,
// and never waits: every read and write is the event loop's, and a peer that sends nothing or reads nothing is cut off.
#include <functional>
#include <string>

#include <QByteArray>
#include <QLocalServer>
#include <QObject>
#include <QTimer>

#include <nlohmann/json.hpp>

#include "app/pipe_peer.hpp"

namespace otaru::app {

struct AiAnswer {
    std::string problem;     // one English line of ours, never a path; empty: `result` is the answer
    nlohmann::json result;
};

class AiChannel : public QObject {
public:
    // Any time later, on this thread, at most once; nothing happens when the asker is gone.
    using Reply = std::function<void(const nlohmann::json& answer, const QByteArray& picture)>;
    using Handler = std::function<void(const nlohmann::json& request, Reply reply)>;
    static constexpr int kMaxOpen = 4;           // connections at one time
    static constexpr int kLifeMs = 15'000;       // one connection, from its start to its end: a request and its answer
    static constexpr int kTryAgainMs = 5'000;    // while another OTARU of this folder holds the pipe

    AiChannel(Handler handler, QObject* parent, std::wstring name = pipe_name(), std::wstring client = L"otaru-mcp.exe", int life_ms = kLifeMs);
    ~AiChannel() override;

    void set_on(bool on);   // off: every connection ends at once
    bool listening() const { return server_.isListening(); }

private:
    void listen();
    void accept();
    void read(QLocalSocket* socket);
    void stop();

    const Handler handler_;
    const std::wstring name_, client_;
    const int life_ms_;
    QLocalServer server_;
    QTimer again_;
    void* first_ = nullptr;   // the mutex: the first OTARU to make it listens
};

}  // namespace otaru::app
