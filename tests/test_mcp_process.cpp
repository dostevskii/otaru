// mcp_process (plan 33 task 2): the real otaru-mcp.exe over its pipes: both kinds of revision, the three reading tools, one JSON-RPC message on each line
// of stdout, exit code 0 soon after stdin closes, a reason when there is no catalog, and a catalog folder that is the same to the byte afterwards. The
// catalog is made in a QTemporaryDir. argv: <otaru-mcp.exe>; --show prints the exchange.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QTemporaryDir>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

QString exe;
bool show = false;

struct Child {   // ended with this object, whatever the test does
    QProcess p;
    std::string rest;
    explicit Child(const QStringList& args) {
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.start(exe, args);
        CHECK(p.waitForStarted(10'000));
    }
    ~Child() {
        if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(5'000);
        }
    }
    void say(const Json& m) {
        const std::string line = m.dump() + "\n";
        if (show) std::cout << "-> " << line.substr(0, 600) << (line.size() > 600 ? "...\n" : "");
        p.write(line.data(), qint64(line.size()));
        CHECK(p.waitForBytesWritten(10'000));
    }
    Json read() {   // the next line of stdout; every one must be a JSON-RPC message
        size_t end;
        while ((end = rest.find('\n')) == std::string::npos) {
            if (!p.waitForReadyRead(20'000)) {
                CHECK(!"no answer");
                return Json::object();
            }
            rest += p.readAllStandardOutput().toStdString();
        }
        const std::string line = rest.substr(0, end);
        rest.erase(0, end + 1);
        if (show) std::cout << "<- " << line.substr(0, 1500) << (line.size() > 1500 ? "..." : "") << "\n";
        const Json m = Json::parse(line, nullptr, false);
        CHECK(m.is_object() && m.value("jsonrpc", "") == "2.0" && line.back() != '\r');
        return m;
    }
    Json ask(const Json& m) {
        say(m);
        const Json a = read();
        CHECK(a.value("id", Json()) == m.at("id"));
        return a;
    }
    void close() {   // R3: stdin's end ends it
        QElapsedTimer t;
        t.start();
        p.closeWriteChannel();
        CHECK(p.waitForFinished(10'000));
        CHECK(t.elapsed() < 2'000);
        CHECK(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
        CHECK(rest.empty() && p.readAllStandardOutput().isEmpty());
        if (show) std::cout << "ended " << t.elapsed() << " ms after stdin closed, exit code " << p.exitCode() << "\n\n";
    }
};

Json request(int id, const char* method, Json params, bool modern) {
    if (modern)
        params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}, {"io.modelcontextprotocol/clientCapabilities", Json::object()}};
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

std::map<std::wstring, std::string> bytes_of(const fs::path& dir) {   // folders too, and each file's time
    std::map<std::wstring, std::string> m;
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        std::ifstream in(e.path(), std::ios::binary);
        m[e.path().wstring()] = e.is_directory() ? "folder" : std::to_string(static_cast<long long>(e.last_write_time().time_since_epoch().count())) + "\n" + std::string(std::istreambuf_iterator<char>(in), {});
    }
    return m;
}

void run(const QStringList& args, bool modern, const std::string& id) {
    Child c(args);
    if (modern) {
        CHECK(c.ask(request(1, "server/discover", Json::object(), true)).at("result").at("supportedVersions")[0] == "2026-07-28");
    } else {
        const Json hello = {{"protocolVersion", "2025-11-25"}, {"capabilities", Json::object()}, {"clientInfo", {{"name", "test"}, {"version", "1"}}}};
        CHECK(c.ask(request(1, "initialize", hello, false)).at("result").at("protocolVersion") == "2025-11-25");
        c.say({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
    }
    CHECK(c.ask(request(2, "tools/list", Json::object(), modern)).at("result").at("tools").size() == 7);
    const auto tool = [&](int n, const char* name, const Json& arguments) {
        const Json r = c.ask(request(n, "tools/call", {{"name", name}, {"arguments", arguments}}, modern)).at("result");
        CHECK(r.at("isError") == false && r.contains("resultType") == modern);
        return r.value("structuredContent", Json::object());
    };
    const Json found = tool(3, "find_photos", {{"text", narrow(L"밤")}});
    CHECK(found.at("total") == 1 && found.at("photos")[0].at("id") == id && found.at("photos")[0].at("name") == narrow(L"서울 🎞 밤.ARW"));
    const Json photo = tool(4, "get_photo", {{"id", id}});
    CHECK(photo.at("rating") == 4 && photo.at("available") == false);
    CHECK(tool(5, "list_settings", {{"section", "Exposure"}}).at("sections")[0].at("settings")[0].at("id") == "exposure_ev");
    c.close();
}

void refused(const QStringList& args, const std::string& why) {   // the server lives and the tool says it
    Child c(args);
    const Json r = c.ask(request(1, "tools/call", {{"name", "find_photos"}}, true)).at("result");
    CHECK(r.at("isError") == true && r.at("content")[0].at("text").get<std::string>().find(why) != std::string::npos);
    c.close();
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 2) return 2;
    exe = QString::fromLocal8Bit(argv[1]);
    show = argc > 2;
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const fs::path root = normal_path(tmp.path().toStdWString()), dir = root / L"시험.otaru";
    const PhotoRef photo{root / L"none" / L"서울 🎞 밤.ARW", 5, 7, 0};
    {
        const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos({photo});
        EditStore edits(c->edits_dir());
        PhotoRecord r;
        r.photo = photo;
        r.start_meta.rating = 4;
        edits.save(r);
        edits.flush();
    }
    const QStringList args{"--catalog", QString::fromStdWString(dir.wstring()), "--config", QString::fromStdWString((root / L"app.json").wstring())};
    std::ofstream(root / L"app.json") << R"({"ai_all_catalogs":true})";
    const auto before = bytes_of(root);
    CHECK(before.size() > 4);
    run(args, true, photo_key(photo));
    run(args, false, photo_key(photo));
    refused({"--config", QString::fromStdWString((root / L"none.json").wstring())}, "has opened no catalog");
    refused({"--catalog", "\\\\server\\folder\\x.otaru"}, "network folder");
    refused({"--catalog", QString::fromStdWString((root / L"no.otaru").wstring()), args[2], args[3]}, "the catalog was not found");
    {   // stdin closed right after a call, and by a client that says nothing at all
        Child c(args);
        c.say(request(1, "tools/call", {{"name", "list_settings"}}, true));
        c.p.closeWriteChannel();
        CHECK(c.p.waitForFinished(10'000) && c.p.exitCode() == 0);
        Child silent(args);
        silent.close();
    }
    CHECK(bytes_of(root) == before);
    return check_result();
}
