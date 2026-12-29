#pragma once
// otaru-mcp's end of the pipe to the running OTARU (plan 33, R14): one question, one answer. The other end is app/ai_channel.hpp.
#include <atomic>
#include <string>

#include <QByteArray>

#include <nlohmann/json.hpp>

namespace otaru::mcp {

struct AppAnswer {
    nlohmann::json result;
    QByteArray picture;   // a JPEG; empty: none
};

inline constexpr int kAskMs = 15'000;   // OTARU answers within 3 s of looking at the question; its window may be busy before that

// Sends nothing before it knows that the pipe's owner is the `exe` of this program's own folder. Throws Refusal: OTARU is not there or the switch is off,
// OTARU's own reason, no answer in time, or cancelled. Any thread; the thread needs no event loop.
AppAnswer ask_app(const nlohmann::json& request, const std::atomic<bool>& cancelled);
AppAnswer ask_app(const nlohmann::json& request, const std::atomic<bool>& cancelled, const std::wstring& pipe, const std::wstring& exe, int ms = kAskMs);

}  // namespace otaru::mcp
