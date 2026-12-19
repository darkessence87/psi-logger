// Speed of the logger. Results go to stderr; the records themselves go to stdout, so run it as
//   PSI_EXAMPLE_2_Logger_Benchmark > NUL            (or > /dev/null)
//   PSI_EXAMPLE_2_Logger_Benchmark > log.txt        to include the cost of a file
// Parts (all when none is named): off caller threads text long error burst

#include "psi/logger/Logger.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"

namespace {

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

/// Returns when everything logged so far has been written: an ERROR record waits for the writer.
void waitWritten()
{
    LOG_ERROR_STATIC("barrier");
}

bool wanted(int argc, char **argv, const char *part)
{
    if (argc < 2) {
        return true;
    }
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], part)) {
            return true;
        }
    }
    return false;
}

/// @p threads threads log @p perThread records each; prints the cost for the caller and the rate
/// at which the records really got written.
void produce(const char *what, size_t threads, size_t perThread, const std::string &body, bool withNumber = true)
{
    waitWritten();
    std::atomic<bool> go {false};
    std::vector<double> callerSeconds(threads, 0.0);
    std::vector<std::thread> pool;
    for (size_t t = 0; t < threads; ++t) {
        pool.emplace_back([&, t]() {
            while (!go.load()) {
                std::this_thread::yield();
            }
            const auto start = Clock::now();
            if (withNumber) {
                for (size_t i = 0; i < perThread; ++i) {
                    LOG_INFO_STATIC(body << i);
                }
            } else {
                for (size_t i = 0; i < perThread; ++i) {
                    LOG_INFO_STATIC(body);
                }
            }
            callerSeconds[t] = secondsSince(start);
        });
    }
    const auto start = Clock::now();
    go = true;
    for (auto &thread : pool) {
        thread.join();
    }
    const double produced = secondsSince(start);
    waitWritten();
    const double written = secondsSince(start);

    double callerTotal = 0;
    for (const double s : callerSeconds) {
        callerTotal += s;
    }
    const double total = double(threads * perThread);
    std::fprintf(stderr, "%-34s %2zu thr  caller %7.3f us/record  produced %8.0f rec/s  written %8.0f rec/s\n", what,
                 threads, callerTotal / total * 1e6, total / produced, total / written);
}

} // namespace

int main(int argc, char **argv)
{
    using namespace psi;
    auto &log = logger::getLoggerInstance("BENCH");
    log.setLogLevel(logger::LogLevel::LVL_INFO);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const std::string shortBody = "order accepted, id=";
    const std::string longBody = std::string(2000, 'x') + " id=";

    if (wanted(argc, argv, "off")) {
        // a record below the level: what a disabled LOG_TRACE costs
        const size_t n = 50'000'000;
        const auto start = Clock::now();
        for (size_t i = 0; i < n; ++i) {
            LOG_TRACE_STATIC("never built " << i);
        }
        std::fprintf(stderr, "%-34s          caller %7.4f us/record\n", "record below the level", secondsSince(start) / double(n) * 1e6);
    }

    if (wanted(argc, argv, "caller")) {
        produce("short record", 1, 300'000, shortBody);
        struct Local {
            void run(size_t n)
            {
                const auto start = Clock::now();
                for (size_t i = 0; i < n; ++i) {
                    LOG_INFO("with this, id=" << i << " price=" << 1.5 * double(i));
                }
                std::fprintf(stderr, "%-34s  1 thr  caller %7.3f us/record\n", "record with this and a double", secondsSince(start) / double(n) * 1e6);
            }
        } local;
        waitWritten();
        local.run(300'000);
    }

    if (wanted(argc, argv, "threads")) {
        for (const size_t threads : {2u, 4u, 8u, 16u}) {
            produce("short record", threads, 600'000 / threads, shortBody);
        }
    }

    if (wanted(argc, argv, "text")) {
        // no number in the body: the stream's number formatting is not used at all
        for (const size_t threads : {1u, 4u, 8u, 16u}) {
            produce("short record, text only", threads, 600'000 / threads, shortBody, false);
        }
    }

    if (wanted(argc, argv, "long")) {
        produce("2000-byte record", 1, 50'000, longBody);
        produce("2000-byte record", 4, 12'500, longBody);
    }

    if (wanted(argc, argv, "error")) {
        // an ERROR returns only when it is written
        waitWritten();
        const size_t n = 20'000;
        const auto start = Clock::now();
        for (size_t i = 0; i < n; ++i) {
            LOG_ERROR_STATIC("failed, id=" << i);
        }
        std::fprintf(stderr, "%-34s  1 thr  caller %7.3f us/record\n", "ERROR record (waits for the write)", secondsSince(start) / double(n) * 1e6);

        std::vector<std::thread> pool;
        const auto start4 = Clock::now();
        for (size_t t = 0; t < 4; ++t) {
            pool.emplace_back([&]() {
                for (size_t i = 0; i < n / 4; ++i) {
                    LOG_ERROR_STATIC("failed, id=" << i);
                }
            });
        }
        for (auto &thread : pool) {
            thread.join();
        }
        std::fprintf(stderr, "%-34s  4 thr  caller %7.3f us/record\n", "ERROR record (waits for the write)", secondsSince(start4) / double(n) * 4e6);
    }

    if (wanted(argc, argv, "burst")) {
        // producers faster than the writer: how far behind does the writer get?
        waitWritten();
        const size_t n = 2'000'000;
        const auto start = Clock::now();
        for (size_t i = 0; i < n; ++i) {
            LOG_INFO_STATIC(shortBody << i);
        }
        const double produced = secondsSince(start);
        waitWritten();
        const double written = secondsSince(start);
        std::fprintf(stderr, "%-34s  1 thr  produced in %.2f s, written in %.2f s (records waiting in memory at the end of production: about %.0f)\n",
                     "burst of 2 000 000 records", produced, written, double(n) * (1.0 - produced / written));
    }

    return 0;
}

#pragma clang diagnostic pop
