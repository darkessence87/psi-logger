// A program that logs, for the tests of the logger server:
//   psi-logger-test-writer <service> <name> <records>
// Record i has the text "#i#" and, every tenth one, a long tail that the client sends in pieces.

#include "psi/logger/LoggerSingleton.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <streambuf>
#include <string>
#include <thread>

namespace {

/// Keeps nothing, so several threads may write to it at once.
struct Nowhere final : std::streambuf {
    int_type overflow(int_type c) override
    {
        return traits_type::not_eof(c);
    }
    std::streamsize xsputn(const char *, std::streamsize n) override
    {
        return n;
    }
};

} // namespace

int main(int argc, char *argv[])
{
    if (argc != 4) {
        return 2;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    const std::string service = argv[1];
    const std::string name = argv[2];
    const int records = std::atoi(argv[3]);
#pragma clang diagnostic pop

    // What the logger prints is of no use here. The buffer is never freed: std::cout is written
    // to and flushed until the very end of the program, from several threads.
    std::cout.rdbuf(new Nowhere);

    psi::logger::LoggerSingleton logger(name.c_str(), service);
    const auto write = [&logger](int i) {
        auto &os = logger.logStream(psi::logger::LogLevel::LVL_INFO, "LogWriterMain.cpp", "main", i, 0);
        os << '#' << i << '#';
        if (i % 10 == 0) {
            os << std::string(static_cast<size_t>(300 + i % 1700), static_cast<char>('a' + i % 26));
        }
        logger.flush();
    };

    // the first ones are written before the server has answered the registration
    int i = 1;
    for (; i <= records && i <= 20; ++i) {
        write(i);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!logger.serverClientId() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (; i <= records; ++i) {
        write(i);
    }
    return logger.serverClientId() ? 0 : 1;
}
