#pragma once
// The Model Context Protocol over lines of JSON-RPC (plan 33, R2..R4). Both kinds of revision, and every difference between them, are in protocol.cpp:
// 2026-07-28 (no handshake: each request says its revision in _meta; server/discover) and the older ones (initialize: 2025-11-25, 2025-06-18,
// 2025-03-26, 2024-11-05).
//
// Threads: feed() is called by one thread, the reader, which answers everything but tool calls itself (ping and a cancel at once, also while a tool runs).
// Tool calls run on one thread of the server, one at a time, in the order they came.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "mcp/tools.hpp"

class QThread;

namespace otaru::mcp {

inline constexpr size_t kMaxLine = 4 * 1024 * 1024;   // R3
inline constexpr int kMaxDepth = 64;                  // R3
inline constexpr size_t kMaxWaiting = 64;             // tool calls not answered yet; one more is refused

class Server {
public:
    // write: one whole message without its line end, no '\n' inside, valid UTF-8; called from both threads, one at a time.
    Server(std::vector<Tool> tools, std::function<void(const std::string& line)> write);
    ~Server();   // the end of stdin: what runs is cancelled and waited for, nothing more is written
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void feed(std::string_view bytes);   // stdin as it comes, any cut. A line that cannot be used is answered with an error, and the next one read

private:
    using Json = nlohmann::json;
    struct Job {
        Json id;
        bool modern = false;
        const Tool* tool = nullptr;
        Json args;
        Json progress_token;   // null: none
        std::atomic<bool> cancelled{false};
    };
    void line(std::string_view text);
    void message(const Json& m);
    void request(const Json& id, const std::string& method, const Json& params);
    void call_tool(const Json& id, const Json& params, bool modern);
    void cancel(const Json& id);
    void answer(const Json& id, Json result, bool modern);
    void refuse(const Json& id, int code, const std::string& why, Json data = nullptr);   // a null id is left out (it could not be read)
    void send(const Json& m);
    void run();   // the tool thread

    const std::vector<Tool> tools_;
    const std::function<void(const std::string&)> write_;
    std::string buffer_;        // the reader's: a line not ended yet
    bool too_long_ = false;     // the reader's: the rest of a line over kMaxLine is dropped
    std::string legacy_;        // the reader's: the revision initialize agreed on; empty before
    std::mutex m_;              // jobs_, stop_ and every write
    std::condition_variable cv_;
    std::list<std::shared_ptr<Job>> jobs_;   // the first one is running
    bool running_ = false;
    bool stop_ = false;
    std::unique_ptr<QThread> thread_;   // last: started once everything above exists
};

}  // namespace otaru::mcp
