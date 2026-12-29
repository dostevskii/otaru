// otaru-mcp.exe (plan 33): OTARU for AI programs, a Model Context Protocol server on stdin and stdout. An AI program starts it and ends it by closing
// stdin. Nothing but protocol messages goes to stdout; what a person may want to know goes to stderr.
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "mcp/protocol.hpp"
#include "mcp/tools.hpp"

#include <windows.h>
#include <shellapi.h>

int main() {
    std::vector<std::wstring> args;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
        LocalFree(argv);
    }

    // The messages keep the real stdout for themselves; whatever else prints to stdout (a library) lands in stderr.
    const int out = _dup(1);
    _dup2(2, 1);
    _setmode(out, _O_BINARY);
    _setmode(0, _O_BINARY);

    const otaru::mcp::Options options = otaru::mcp::read_options(args);
    if (!options.problem.empty()) std::cerr << "otaru-mcp: " << options.problem << std::endl;   // the server starts all the same: the tools say it (R1)
    std::thread folder([&options] { otaru::mcp::check_export_dir(options); });   // beside the server: its first answer does not wait for a drive
    {
        otaru::mcp::Server server(otaru::mcp::make_tools(options), [out](const std::string& line) {
            const std::string text = line + "\n";
            for (size_t done = 0; done < text.size();) {
                const int n = _write(out, text.data() + done, unsigned(text.size() - done));
                if (n <= 0) return;   // the client is gone; stdin ends too
                done += size_t(n);
            }
        });
        std::vector<char> bytes(64 * 1024);
        for (int n; (n = _read(0, bytes.data(), unsigned(bytes.size()))) > 0;) server.feed({bytes.data(), size_t(n)});
        // What runs is cancelled and waited for below. A client that keeps stdout open and reads nothing would hold a write, and this process, for good.
        std::thread([] {
            Sleep(60'000);
            _exit(1);
        }).detach();
    }   // stdin ended: what runs is cancelled and waited for
    folder.join();
    return 0;
}
