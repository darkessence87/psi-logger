#include "psi/logger/LogServer.h"
#include "psi/logger/LoggerProxy.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stop {false};

extern "C" void onSignal(int);
extern "C" void onSignal(int)
{
    g_stop = true;
}

int usage()
{
    std::cout << "psi-logger-server: writes the records of every program that logs with psi-logger into one file.\n"
                 "\n"
                 "usage: psi-logger-server [--file <path>]\n"
                 "\n"
                 "The records are added to the file (psi.log in the current directory unless --file is given),\n"
                 "one line each, the name of the program first. Ctrl+C stops the server.\n";
    return 2;
}

} // namespace

int main(int argc, char *argv[])
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    const std::vector<std::string> args(argv + 1, argv + argc);
#pragma clang diagnostic pop

    psi::logger::LogServer::Options options;
    for (size_t i = 0; i < args.size(); ++i) {
        if ((args[i] == "--file" || args[i] == "-f") && i + 1 < args.size()) {
            options.file = args[++i];
        } else {
            return usage();
        }
    }

    psi::logger::LogServer server(options);
    server.setClientListener([](uint16_t clientId, const std::string &name) {
        std::cout << "client " << clientId << ": " << name << std::endl;
    });
    if (!server.run()) {
        std::cerr << "psi-logger-server: " << server.error() << std::endl;
        return 1;
    }
    std::cout << "psi-logger-server: serving " << psi::logger::LoggerProxy::defaultService() << ", writing to " << options.file << std::endl;

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    server.stop();
    const auto stats = server.stats();
    std::cout << "psi-logger-server: stopped; " << stats.records << " records of " << stats.clients << " clients" << std::endl;
    return 0;
}
