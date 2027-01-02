// otaru-mcp.exe (plan 33): OTARU for AI programs, a Model Context Protocol server on stdin and stdout. An AI program starts it and ends it by closing
// stdin. Nothing but protocol messages goes to stdout; what a person may want to know goes to stderr.
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "mcp/protocol.hpp"
#include "mcp/system.hpp"
#include "mcp/tools.hpp"

int main(int argc, char** argv) {
    const std::vector<std::wstring> args = otaru::mcp::arguments(argc, argv);
    const int out = otaru::mcp::protocol_out();

    const otaru::mcp::Options options = otaru::mcp::read_options(args);
    if (!options.problem.empty()) std::cerr << "otaru-mcp: " << options.problem << std::endl;   // the server starts all the same: the tools say it (R1)
    std::thread folder([&options] { otaru::mcp::check_export_dir(options); });   // beside the server: its first answer does not wait for a drive
    {
        otaru::mcp::Server server(otaru::mcp::make_tools(options), [out](const std::string& line) {
            const std::string text = line + "\n";
            for (size_t done = 0; done < text.size();) {
                const int n = otaru::mcp::write_some(out, text.data() + done, text.size() - done);
                if (n <= 0) return;   // the client is gone; stdin ends too
                done += size_t(n);
            }
        });
        std::vector<char> bytes(64 * 1024);
        for (int n; (n = otaru::mcp::read_some(bytes.data(), bytes.size())) > 0;) server.feed({bytes.data(), size_t(n)});
        // What runs is cancelled and waited for below. A client that keeps stdout open and reads nothing would hold a write, and this process, for good.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::minutes(1));
            std::_Exit(1);
        }).detach();
    }   // stdin ended: what runs is cancelled and waited for
    folder.join();
    return 0;
}
