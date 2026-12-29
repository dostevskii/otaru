#include "app/ai_channel.hpp"

#include <exception>
#include <iostream>
#include <memory>
#include <utility>

#include <QLocalSocket>
#include <QPointer>

#include <windows.h>

namespace otaru::app {

using Json = nlohmann::json;

AiChannel::AiChannel(Handler handler, QObject* parent, std::wstring name, std::wstring client, int life_ms)
    : QObject(parent), handler_(std::move(handler)), name_(std::move(name)), client_(std::move(client)), life_ms_(life_ms) {
    server_.setSocketOptions(QLocalServer::UserAccessOption);   // this Windows user only; Qt refuses other computers
    connect(&server_, &QLocalServer::newConnection, this, [this] { accept(); });
    connect(&again_, &QTimer::timeout, this, [this] { listen(); });
}

AiChannel::~AiChannel() { stop(); }

void AiChannel::set_on(bool on) {
    if (on == again_.isActive()) return;
    if (!on) return stop();
    again_.start(kTryAgainMs);   // stays: the pipe may be held by another OTARU that ends later
    listen();
}

void AiChannel::listen() {
    if (server_.isListening() || name_.empty()) return;
    if (!first_) {
        // The mutex is only looked at for its being there: a name that is taken means another OTARU of this folder listens, and it ends with that process
        const HANDLE m = CreateMutexW(nullptr, FALSE, (L"Global\\" + name_).c_str());
        if (m && GetLastError() == ERROR_ALREADY_EXISTS) CloseHandle(m);
        else first_ = m;
        if (!first_) return;
    }
    server_.listen(QString::fromStdWString(name_));
}

void AiChannel::stop() {
    again_.stop();
    for (QLocalSocket* s : server_.findChildren<QLocalSocket*>()) {
        s->abort();
        s->deleteLater();
    }
    server_.close();
    if (first_) CloseHandle(std::exchange(first_, nullptr));
}

void AiChannel::accept() {
    const int64_t noticed = now_filetime();
    while (QLocalSocket* const s = server_.nextPendingConnection()) {
        if (server_.findChildren<QLocalSocket*>().size() > kMaxOpen ||
            !is_peer(reinterpret_cast<void*>(s->socketDescriptor()), PipeEnd::Client, client_, noticed)) {
            s->abort();
            delete s;
            continue;
        }
        connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
        QTimer::singleShot(life_ms_, s, [s] { s->abort(); });   // it says nothing, or does not read its answer
        read(s);
    }
}

// The asker closes the connection when it has the answer: closing it here would throw away what it has not read yet.
void AiChannel::read(QLocalSocket* s) {
    const auto bytes = std::make_shared<QByteArray>();
    const auto asked = std::make_shared<bool>(false);
    const auto more = [this, s, bytes, asked] {
        if (s->state() != QLocalSocket::ConnectedState) return;
        const QByteArray b = s->read(kMaxPipeText + 1024 - bytes->size());   // one message at most, whatever is sent
        if (b.isEmpty()) return;
        *bytes += b;
        Json request;
        QByteArray none;
        const PipeRead r = *asked ? PipeRead::Bad : read_pipe_message(*bytes, 0, request, none);
        if (r == PipeRead::More) return;
        if (r == PipeRead::Bad) return s->abort();
        *asked = true;
        Reply reply = [to = QPointer(s), answered = std::make_shared<bool>(false)](const Json& answer, const QByteArray& picture) {
            if (to && to->state() == QLocalSocket::ConnectedState && !std::exchange(*answered, true)) to->write(pipe_message(answer, picture));
        };
        try {
            handler_(request, reply);
        } catch (const std::exception& e) {   // its text may hold a path
            std::cerr << "AI request: " << e.what() << std::endl;
            reply({{"problem", "OTARU could not do this"}}, {});
        }
    };
    connect(s, &QLocalSocket::readyRead, this, more);
    more();   // what came before
}

}  // namespace otaru::app
