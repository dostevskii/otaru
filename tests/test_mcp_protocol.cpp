// mcp_protocol (plan 33 task 2, R2..R4): the server's lines in this process: both kinds of revision from the start to a tool call, every error of the
// protocol, lines that are no message, cancel, ping and progress while a tool runs. The tools are stand-ins but for the list. No window, no file.
#include <QByteArray>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "mcp/protocol.hpp"
#include "tests/check.hpp"

using namespace otaru::mcp;
using namespace std::chrono_literals;
using Json = nlohmann::json;

namespace {

std::atomic<bool> go{false};        // lets the "wait" tool end
std::atomic<int> started{0}, ended{0};

std::vector<Tool> stand_ins() {
    const Json any = {{"type", "object"}}, none = Json::object();
    return {
        {"echo", "e", {{"type", "object"}, {"properties", {{"say", {{"type", "string"}}}}}, {"required", {"say"}}, {"additionalProperties", false}}, none,
         [](const Json& a, ToolContext&) { return ToolResult{{{"said", a["say"]}}, {}, false, {}}; }},
        {"picture", "p", any, none, [](const Json&, ToolContext&) { return ToolResult{{{"width", 2}}, {0xFF, 0xD8, 0xFF}, false, {}}; }},
        {"throws", "t", any, none, [](const Json&, ToolContext&) -> ToolResult { throw std::runtime_error("C:\\SECRETDIR\\x.json"); }},
        {"wait", "w", any, none,
         [](const Json&, ToolContext& c) {
             ++started;
             for (int i = 1; !go && !c.cancelled; ++i) {
                 c.progress(i, 0);
                 std::this_thread::sleep_for(1ms);
             }
             ++ended;
             return ToolResult{{{"waited", true}}, {}, false, {}};
         }},
    };
}

struct Client {
    std::mutex m;
    std::condition_variable cv;
    std::vector<Json> got;
    std::vector<std::string> raw;
    Server server;

    explicit Client(std::vector<Tool> tools = stand_ins())
        : server(std::move(tools), [this](const std::string& line) {
              CHECK(line.find('\n') == std::string::npos);
              const std::lock_guard lock(m);
              raw.push_back(line);
              got.push_back(Json::parse(line));   // throws for anything but one JSON text in UTF-8
              cv.notify_all();
          }) {}
    void say(const std::string& line) { server.feed(line + "\n"); }
    void say(const Json& message) { say(message.dump()); }
    size_t count() {
        const std::lock_guard lock(m);
        return got.size();
    }
    // The next message that is the answer to id (null: one without an id), taken out; null after 10 s
    Json answer(const Json& id) {
        std::unique_lock lock(m);
        Json found;
        cv.wait_for(lock, 10s, [&] {
            for (size_t i = 0; i < got.size(); ++i)
                if (!got[i].contains("method") && got[i].value("id", Json()) == id) {
                    found = got[i];
                    got.erase(got.begin() + ptrdiff_t(i));
                    return true;
                }
            return false;
        });
        CHECK(!found.is_null() && found.at("jsonrpc") == "2.0" && found.contains("result") != found.contains("error"));
        return found;
    }
    Json ask(const Json& message) {
        say(message);
        return answer(message.at("id"));
    }
};

const Json kMeta = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                    {"io.modelcontextprotocol/clientInfo", {{"name", "test"}, {"version", "1"}}},
                    {"io.modelcontextprotocol/clientCapabilities", Json::object()}};

Json request(const Json& id, const std::string& method, Json params = Json::object(), bool modern = false) {
    if (modern) params["_meta"] = kMeta;
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}
Json initialize(const std::string& version) {
    return request(0, "initialize", {{"protocolVersion", version}, {"capabilities", Json::object()}, {"clientInfo", {{"name", "test"}, {"version", "1"}}}});
}
int code(const Json& answer) { return answer.contains("error") ? answer["error"]["code"].get<int>() : 0; }

void test_modern() {
    Client c;
    const Json d = c.ask(request("d", "server/discover", {}, true)).at("result");
    CHECK(d.at("resultType") == "complete" && d.at("supportedVersions")[0] == "2026-07-28" && d.at("capabilities").at("tools").is_object());
    CHECK(d.at("ttlMs").is_number_integer() && d.at("cacheScope") == "public" && d.at("instructions").is_string());
    CHECK(d.at("_meta").at("io.modelcontextprotocol/serverInfo").at("name") == "otaru-mcp");

    const Json list = c.ask(request(1, "tools/list", {}, true)).at("result");
    CHECK(list.at("resultType") == "complete" && list.at("ttlMs") >= 0 && list.at("cacheScope") == "public" && list.at("tools").size() == 4);
    CHECK(list.at("tools")[0].at("inputSchema").at("type") == "object");

    const Json r = c.ask(request(2, "tools/call", {{"name", "echo"}, {"arguments", {{"say", "안녕 \xF0\x9F\x8E\x9E\n\"줄\""}}}}, true)).at("result");
    CHECK(r.at("resultType") == "complete" && r.at("isError") == false);
    CHECK(r.at("structuredContent").at("said") == "안녕 \xF0\x9F\x8E\x9E\n\"줄\"");
    CHECK(Json::parse(r.at("content")[0].at("text").get<std::string>()) == r.at("structuredContent"));
    CHECK(r.at("_meta").contains("io.modelcontextprotocol/serverInfo"));

    const Json picture = c.ask(request(3, "tools/call", {{"name", "picture"}}, true)).at("result").at("content");
    CHECK(picture.size() == 2 && picture[1] == Json({{"type", "image"}, {"data", "/9j/"}, {"mimeType", "image/jpeg"}}));

    // the revision and the capabilities are needed in every request
    Json old = request(4, "tools/list", {}, true);
    old["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] = "1900-01-01";
    const Json unsupported = c.ask(old);
    CHECK_EQ(code(unsupported), -32022);
    CHECK(unsupported["error"]["data"]["requested"] == "1900-01-01");
    const Json known = unsupported["error"]["data"]["supported"];
    CHECK(known == Json({"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"}));
    old["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] = 7;
    CHECK_EQ(code(c.ask(old)), -32602);
    old["params"]["_meta"] = kMeta;
    old["params"]["_meta"].erase("io.modelcontextprotocol/clientCapabilities");
    CHECK_EQ(code(c.ask(old)), -32602);
    CHECK_EQ(code(c.ask(request(5, "tools/list"))), -32602);            // no revision, no initialize
    CHECK_EQ(code(c.ask(request(6, "initialize", {}, true))), -32601);   // methods of the older ones
    CHECK_EQ(code(c.ask(request(7, "ping", {}, true))), -32601);
    CHECK_EQ(code(c.ask(request(8, "tools/call", {{"name", "echo"}, {"arguments", {{"say", "x"}}}}))), -32602);
}

void test_legacy() {
    for (const char* version : {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", "2099-01-01"}) {
        Client c;
        CHECK(c.ask(request("early", "ping")).at("result") == Json::object());
        const Json i = c.ask(initialize(version)).at("result");
        CHECK(i.at("protocolVersion") == (std::string(version) == "2099-01-01" ? "2025-11-25" : version));
        CHECK(i.at("serverInfo").at("name") == "otaru-mcp" && i.at("capabilities").at("tools").is_object());
        c.say(Json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
        const Json list = c.ask(request(1, "tools/list")).at("result");
        CHECK(list.at("tools").size() == 4 && !list.contains("resultType") && !list.contains("ttlMs") && !list.contains("cacheScope") && !list.contains("_meta"));
        const Json r = c.ask(request(2, "tools/call", {{"name", "echo"}, {"arguments", {{"say", "x"}}}})).at("result");
        CHECK(r.at("structuredContent").at("said") == "x" && r.at("isError") == false && !r.contains("resultType"));
        CHECK(c.ask(request(3, "ping")).at("result") == Json::object());
        CHECK_EQ(code(c.ask(request(4, "server/discover"))), -32601);
        CHECK(c.ask(request(5, "tools/list", {}, true)).at("result").at("resultType") == "complete");   // a request that says the new revision gets it
        // an array of messages: 2025-03-26 only
        c.say(Json::array({request(6, "ping"), request(7, "ping")}));
        if (std::string(version) == "2025-03-26") CHECK(c.answer(6).contains("result") && c.answer(7).contains("result"));
        else CHECK_EQ(code(c.answer(nullptr)), -32600);
        CHECK_EQ(c.count(), size_t(0));   // nothing else was said: no answer to the notification
    }
    Client c;
    CHECK_EQ(code(c.ask(request(1, "initialize"))), -32602);
}

void test_errors() {
    Client c;
    auto alive = [&, n = 100]() mutable {   // the next request is answered, and nothing else came
        CHECK(c.ask(request(++n, "ping")).contains("result"));
        CHECK_EQ(c.count(), size_t(0));
    };
    c.ask(initialize("2025-11-25"));
    CHECK_EQ(code(c.ask(request(1, "nope"))), -32601);
    CHECK_EQ(code(c.ask(request(2, "tools/call", {{"name", "nope"}}))), -32602);
    CHECK_EQ(code(c.ask(request(3, "tools/call"))), -32602);
    CHECK_EQ(code(c.ask(request(4, "tools/call", {{"name", "echo"}, {"arguments", 5}}))), -32602);
    CHECK_EQ(code(c.ask(request(5, "tools/list", {{"cursor", "x"}}))), -32602);
    CHECK_EQ(code(c.ask({{"jsonrpc", "2.0"}, {"id", 6}, {"method", "ping"}, {"params", {1, 2}}})), -32602);
    CHECK_EQ(code(c.ask({{"id", 7}, {"method", "ping"}})), -32600);
    CHECK_EQ(code(c.ask({{"jsonrpc", "2.0"}, {"id", 8}, {"method", 5}})), -32600);
    for (const char* no_id : {R"({"jsonrpc":"2.0","id":null,"method":"ping"})", R"({"jsonrpc":"2.0","id":1.5,"method":"ping"})", R"({"jsonrpc":"2.0","id":{},"method":"ping"})", "5", "[]", "null"}) {
        c.say(std::string(no_id));
        CHECK_EQ(code(c.answer(nullptr)), -32600);
    }
    alive();
    // wrong arguments and a tool that throws are results the AI reads, and no text of an exception is in them
    for (const Json& args : {Json::object(), Json{{"say", 5}}, Json{{"say", "x"}, {"more", 1}}}) {
        const Json r = c.ask(request(9, "tools/call", {{"name", "echo"}, {"arguments", args}})).at("result");
        CHECK(r.at("isError") == true && !r.at("content")[0].at("text").get<std::string>().empty() && !r.contains("structuredContent"));
    }
    const Json thrown = c.ask(request(10, "tools/call", {{"name", "throws"}}));
    CHECK(thrown.at("result").at("isError") == true && thrown.at("result").at("content")[0].at("text") == "OTARU could not do this");
    CHECK(thrown.dump().find("SECRETDIR") == std::string::npos);

    // lines that are no message
    for (const char* line : {"{", "nope", "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"", "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"\xFF\xC3\"}", "1e999"}) {
        c.say(std::string(line));
        CHECK_EQ(code(c.answer(nullptr)), -32700);
        alive();
    }
    c.server.feed("\n\r\n  \n");
    alive();
    c.server.feed(request("crlf", "ping").dump() + "\r\n");
    CHECK(c.answer("crlf").contains("result"));
    for (const std::string& deep : {std::string(100'000, '['), std::string(100'000, '[') + std::string(100'000, ']'), "{\"a\":" + std::string(64, '[') + std::string(64, ']') + "}"}) {
        c.say(deep);
        CHECK_EQ(code(c.answer(nullptr)), -32600);
        alive();
    }
    c.say(request("braces", "ping", {{"text", std::string(1000, '[') + "\\\""}}).dump());   // brackets in a text are no depth
    CHECK(c.answer("braces").contains("result"));
    // 4 MiB: just fits; one more byte does not, in one piece and in many
    std::string line = request("big", "ping", {{"text", ""}}).dump();
    line.insert(line.find("\"\"") + 1, std::string(kMaxLine - line.size(), 'x'));
    CHECK_EQ(line.size(), kMaxLine);
    c.say(line);
    CHECK(c.answer("big").contains("result"));
    c.say(line + " ");
    CHECK_EQ(code(c.answer(nullptr)), -32600);
    alive();
    for (int i = 0; i < 9; ++i) c.server.feed(std::string(1024 * 1024, 'y'));
    CHECK_EQ(code(c.answer(nullptr)), -32600);   // said once, before the line ends
    c.server.feed("tail\n");
    alive();
    for (const char ch : request("bytes", "ping").dump() + "\n") c.server.feed({&ch, 1});   // any cut
    CHECK(c.answer("bytes").contains("result"));
    // notifications of any kind, and answers to questions never asked, get no answer
    c.say(Json{{"jsonrpc", "2.0"}, {"method", "nope"}});
    c.say(Json{{"jsonrpc", "2.0"}, {"method", "tools/call"}, {"params", {{"name", "echo"}}}});
    c.say(Json{{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}});
    c.say(Json{{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", 999}}}});
    c.say(Json{{"jsonrpc", "2.0"}, {"id", 5}, {"result", Json::object()}});
    alive();
}

void test_cancel_and_progress() {
    go = false;
    started = ended = 0;
    const auto until = [](const auto& done) {
        for (int i = 0; i < 10'000 && !done(); ++i) std::this_thread::sleep_for(1ms);
        CHECK(done());
    };
    const auto cancel = [](const Json& id) { return Json{{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", id}, {"reason", "x"}}}}; };
    Client c;
    c.ask(initialize("2025-11-25"));
    c.say(request("w", "tools/call", {{"name", "wait"}, {"_meta", {{"progressToken", "t"}}}}));
    until([] { return started == 1; });
    CHECK(c.ask(request(1, "ping")).contains("result"));            // answered while the tool runs
    CHECK_EQ(code(c.ask(request("w", "tools/call", {{"name", "wait"}}))), -32600);   // the id is in use
    until([&] { return c.count() >= 3; });                          // progress: under the token, always more
    c.say(request("queued", "tools/call", {{"name", "wait"}}));
    c.say(cancel("queued"));
    c.say(cancel("w"));
    until([] { return ended == 1; });
    const size_t before = c.count();
    CHECK(c.ask(request(2, "tools/call", {{"name", "echo"}, {"arguments", {{"say", "x"}}}})).contains("result"));   // the tool thread is free again
    CHECK_EQ(c.count(), before);   // no answer to "w" nor "queued", no progress after the cancel
    CHECK_EQ(started.load(), 1);
    double last = 0;
    for (const Json& m : c.got) {
        CHECK(m.at("method") == "notifications/progress" && m.at("params").at("progressToken") == "t" && !m.contains("id"));
        CHECK(m.at("params").at("progress") > last && !m.at("params").contains("total"));
        last = m.at("params").at("progress");
    }
    // too many calls waiting
    c.got.clear();
    for (size_t i = 0; i < kMaxWaiting; ++i) c.say(request(1000 + i, "tools/call", {{"name", "wait"}}));
    CHECK_EQ(c.count(), size_t(0));
    CHECK_EQ(code(c.ask(request(5000, "tools/call", {{"name", "wait"}}))), -32600);
    go = true;
    for (size_t i = 0; i < kMaxWaiting; ++i) CHECK(c.answer(1000 + i).contains("result"));

    // the end of stdin while a tool runs: it is cancelled, waited for, and not answered
    go = false;
    std::vector<std::string> said;
    const int runs = started;
    {
        Server s(stand_ins(), [&](const std::string& line) { said.push_back(line); });
        s.feed(request("w", "tools/call", {{"name", "wait"}}, true).dump() + "\n");
        until([&] { return started == runs + 1; });
    }
    CHECK(said.empty() && ended == started);
}

void test_real_list() {
    std::string first;
    for (int run = 0; run < 2; ++run) {
        Client c(make_tools(read_options({L"--config", L"C:\\no such folder\\app.json"})));   // every catalog of nobody
        const std::string a = c.ask(request(1, "tools/list", {}, true)).dump(), b = c.ask(request(1, "tools/list", {}, true)).dump();
        CHECK(a == b);
        if (run) CHECK(a == first);
        first = a;
        if (run) continue;
        std::vector<std::string> names;
        const Json list = Json::parse(a)["result"]["tools"];
        for (const Json& t : list) {
            names.push_back(t.at("name"));
            CHECK(!t.at("description").get<std::string>().empty() && t.at("inputSchema").at("type") == "object" && t.at("annotations").at("destructiveHint") == false);
        }
        CHECK(names == std::vector<std::string>({"list_catalogs", "find_photos", "get_photo", "list_settings", "render_photo", "export_photos", "get_current_photo", "change_settings"}));
        for (size_t i = 6; i < names.size(); ++i) {
            CHECK(list[i].at("description").get<std::string>().find("available yet") == std::string::npos);
            const Json args = i == 6 ? Json::object() : Json{{"photo_id", "x"}, {"changes", Json::object()}};
            const Json r = c.ask(request(2, "tools/call", {{"name", names[i]}, {"arguments", args}}, true)).at("result");
            CHECK(r.at("isError") == true && r.at("content")[0].at("text") == "OTARU has opened no catalog on this PC yet; ask the user to open one in OTARU");
        }
    }
}

}  // namespace

int main() {
    test_modern();
    test_legacy();
    test_errors();
    test_cancel_and_progress();
    test_real_list();
    return check_result();
}
