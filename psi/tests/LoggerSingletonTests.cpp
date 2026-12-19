#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "psi/logger/LoggerSingleton.h"
#include "psi/logger/ThreadMap.h"

#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace psi::test;
using psi::logger::LoggerSingleton;
using psi::logger::LogLevel;

namespace {

/// Redirects std::cout into a string for the lifetime of the object.
struct CoutCapture {
    CoutCapture()
        : m_old(std::cout.rdbuf(m_buffer.rdbuf()))
    {
    }
    ~CoutCapture()
    {
        std::cout.rdbuf(m_old);
    }
    std::string text() const
    {
        return m_buffer.str();
    }

private:
    std::ostringstream m_buffer;
    std::streambuf *m_old;
};

std::vector<std::string> splitLines(const std::string &text)
{
    std::vector<std::string> lines;
    std::istringstream is(text);
    for (std::string line; std::getline(is, line);) {
        lines.push_back(line);
    }
    return lines;
}

std::vector<std::string> splitFields(const std::string &line)
{
    std::vector<std::string> fields;
    std::istringstream is(line);
    for (std::string field; std::getline(is, field, LoggerSingleton::RECORD_SEPARATOR);) {
        fields.push_back(field);
    }
    return fields;
}

void logRecord(LoggerSingleton &logger, LogLevel level, const std::string &msg, size_t address = 0, int line = 42)
{
    logger.logStream(level, "File.cpp", "fn", line, address) << msg;
    logger.flush();
}

} // namespace

TEST(ThreadMapTests, same_thread_gets_same_name)
{
    psi::logger::ThreadMap map;
    const auto name1 = map.currentThreadName();
    const auto name2 = map.currentThreadName();
    EXPECT_TRUE(name1.data() == name2.data());
    EXPECT_EQ(name1.size(), psi::logger::ThreadMap::NAME_WIDTH);
}

TEST(ThreadMapTests, different_threads_get_different_names)
{
    psi::logger::ThreadMap map;
    constexpr size_t THREADS = 16;
    std::vector<std::string> names(THREADS);
    std::vector<std::thread> threads;
    for (size_t i = 0; i < THREADS; ++i) {
        threads.emplace_back([&map, &names, i]() { names[i] = std::string(map.currentThreadName()); });
    }
    for (auto &t : threads) {
        t.join();
    }

    std::set<std::string> unique(names.begin(), names.end());
    unique.insert(std::string(map.currentThreadName()));
    EXPECT_EQ(unique.size(), THREADS + 1);
}

TEST(LoggerSingletonTests, record_format)
{
    LoggerSingleton logger("FormatCtx");
    std::string text;
    {
        CoutCapture capture;
        logRecord(logger, LogLevel::LVL_INFO, "hello 1.5", 0xabc);
        logRecord(logger, LogLevel::LVL_WARNING, "static one");
        logger.shutdown();
        text = capture.text();
    }

    const auto lines = splitLines(text);
    EXPECT_EQ(lines.size(), size_t(2));
    if (lines.size() != 2) {
        return;
    }

    // id, timestamp, level, pid, thread, address, file:line, function, message, ""
    const auto f1 = splitFields(lines[0]);
    EXPECT_EQ(f1.size(), size_t(9));
    if (f1.size() == 9) {
        EXPECT_EQ(f1[0], std::string("1"));
        EXPECT_EQ(f1[1].size(), size_t(24)); // 2026-05-06T00:32:26.347Z
        EXPECT_TRUE(f1[1].back() == 'Z');
        EXPECT_EQ(f1[2], std::string(" INFO"));
        EXPECT_EQ(f1[4], std::string(psi::logger::ThreadMap().currentThreadName()));
        EXPECT_EQ(f1[5], std::string("0x0abc"));
        EXPECT_EQ(f1[6], std::string("File.cpp:42"));
        EXPECT_EQ(f1[7], std::string("fn"));
        EXPECT_EQ(f1[8], std::string("hello 1.5"));
    }
    EXPECT_TRUE(lines[0].back() == LoggerSingleton::RECORD_SEPARATOR);

    const auto f2 = splitFields(lines[1]);
    EXPECT_EQ(f2.size(), size_t(9));
    if (f2.size() == 9) {
        EXPECT_EQ(f2[0], std::string("2"));
        EXPECT_EQ(f2[2], std::string(" WARN"));
        EXPECT_EQ(f2[5], std::string(" static"));
    }
}

TEST(LoggerSingletonTests, floating_point_is_fixed_3_and_flags_do_not_leak)
{
    LoggerSingleton logger("FlagsCtx");
    std::string text;
    {
        CoutCapture capture;
        logger.logStream(LogLevel::LVL_INFO, "File.cpp", "fn", 1, 0) << std::hex << 255 << ' ' << 3.14159;
        logger.flush();
        logger.logStream(LogLevel::LVL_INFO, "File.cpp", "fn", 2, 0) << 255;
        logger.flush();
        logger.shutdown();
        text = capture.text();
    }

    const auto lines = splitLines(text);
    EXPECT_EQ(lines.size(), size_t(2));
    if (lines.size() == 2) {
        EXPECT_EQ(splitFields(lines[0])[8], std::string("ff 3.142"));
        EXPECT_EQ(splitFields(lines[1])[8], std::string("255"));
    }
}

TEST(LoggerSingletonTests, error_is_written_before_flush_returns)
{
    LoggerSingleton logger("ErrorCtx");
    CoutCapture capture;
    logRecord(logger, LogLevel::LVL_ERROR, "boom");
    const auto text = capture.text();
    logger.shutdown();

    EXPECT_TRUE(text.find(",boom,") != std::string::npos);
}

TEST(LoggerSingletonTests, records_after_shutdown_are_written_synchronously)
{
    LoggerSingleton logger("ShutdownCtx");
    CoutCapture capture;
    logger.shutdown();
    logger.shutdown(); // idempotent
    logRecord(logger, LogLevel::LVL_INFO, "late record");

    EXPECT_TRUE(capture.text().find(",late record,") != std::string::npos);
}

TEST(LoggerSingletonTests, short_record_has_no_header)
{
    LoggerSingleton logger("ShortCtx");
    std::string text;
    {
        CoutCapture capture;
        logger.logStreamShort() << "raw";
        logger.flush(true);
        logger.shutdown();
        text = capture.text();
    }
    EXPECT_EQ(text, std::string("raw"));
}

TEST(LoggerSingletonTests, concurrent_records_are_complete_and_ordered)
{
    constexpr int THREADS = 8;
    constexpr int N = 500;

    LoggerSingleton logger("ConcurrentCtx");
    std::string text;
    {
        CoutCapture capture;
        std::vector<std::thread> threads;
        for (int t = 0; t < THREADS; ++t) {
            threads.emplace_back([&logger, t]() {
                for (int i = 0; i < N; ++i) {
                    logRecord(logger, LogLevel::LVL_INFO, "t" + std::to_string(t) + "_" + std::to_string(i));
                }
            });
        }
        for (auto &th : threads) {
            th.join();
        }
        logger.shutdown();
        text = capture.text();
    }

    const auto lines = splitLines(text);
    EXPECT_EQ(lines.size(), size_t(THREADS * N));

    // Ids are 1..THREADS*N in output order; each thread's own records keep their order.
    uint64_t expectedId = 1;
    bool idsInOrder = true;
    std::map<std::string, int> lastIndexPerThread;
    bool perThreadInOrder = true;
    for (const auto &line : lines) {
        const auto fields = splitFields(line);
        if (fields.size() != 9 || std::stoull(fields[0]) != expectedId++) {
            idsInOrder = false;
            break;
        }
        const auto &msg = fields[8];
        const auto sep = msg.find('_');
        const auto thread = msg.substr(0, sep);
        const int index = std::stoi(msg.substr(sep + 1));
        auto it = lastIndexPerThread.find(thread);
        if (it != lastIndexPerThread.end() && it->second + 1 != index) {
            perThreadInOrder = false;
        }
        lastIndexPerThread[thread] = index;
    }
    EXPECT_TRUE(idsInOrder);
    EXPECT_TRUE(perThreadInOrder);
    EXPECT_EQ(lastIndexPerThread.size(), size_t(THREADS));
}

// One logger per process: every ctx gets the same instance, and the name given by the first call stays.
TEST(LoggerSingletonTests, getLoggerInstance_is_one_per_process)
{
    auto &first = psi::logger::getLoggerInstance("ProcessCtxA");
    auto &second = psi::logger::getLoggerInstance("ProcessCtxB");
    EXPECT_EQ(&first, &second);

    const auto &name = dynamic_cast<LoggerSingleton &>(first).context();
    EXPECT_FALSE(name.empty());
    EXPECT_EQ(dynamic_cast<LoggerSingleton &>(psi::logger::getLoggerInstance("ProcessCtxC")).context(), name);
}

// The thread's stream keeps its buffer from record to record: nothing of a longer record may show
// in a shorter one after it, whatever the sizes.
TEST(LoggerSingletonTests, a_short_record_after_a_long_one_has_nothing_left_of_it)
{
    LoggerSingleton logger("ReuseCtx");
    const std::vector<size_t> sizes = {300, 5, 0, 70'000, 1, 200'000, 12, 64 * 1024, 3, 1000, 2};
    std::string text;
    {
        CoutCapture capture;
        for (size_t i = 0; i < sizes.size(); ++i) {
            logRecord(logger, LogLevel::LVL_INFO, std::string(sizes[i], char('a' + i)));
        }
        logger.logStreamShort() << "short";
        logger.flush(true);
        logger.logStreamShort() << "s\n";
        logger.flush(true);
        logger.shutdown();
        text = capture.text();
    }

    const auto lines = splitLines(text);
    EXPECT_EQ(lines.size(), sizes.size() + 1);
    for (size_t i = 0; i < sizes.size() && i < lines.size(); ++i) {
        const auto fields = splitFields(lines[i]);
        // an empty message is one more separator: "fn,," gives an empty field
        EXPECT_EQ(fields.size(), size_t(9));
        if (fields.size() == 9) {
            EXPECT_EQ(fields[0], std::to_string(i + 1));
            EXPECT_EQ(fields[7], std::string("fn"));
            EXPECT_TRUE(fields[8] == std::string(sizes[i], char('a' + i)));
        }
        EXPECT_TRUE(lines[i].back() == LoggerSingleton::RECORD_SEPARATOR);
    }
    if (!lines.empty()) {
        EXPECT_EQ(lines.back(), std::string("shorts"));
    }
}

// A record that was started and never flushed (an exception while its message was built) is
// dropped by the next one.
TEST(LoggerSingletonTests, a_record_never_flushed_does_not_show_in_the_next_one)
{
    LoggerSingleton logger("AbandonCtx");
    std::string text;
    {
        CoutCapture capture;
        logger.logStream(LogLevel::LVL_INFO, "File.cpp", "fn", 1, 0) << std::string(500, 'Q');
        logRecord(logger, LogLevel::LVL_INFO, "next");
        // a stream left in a failed state is usable again
        logger.logStream(LogLevel::LVL_INFO, "File.cpp", "fn", 1, 0).setstate(std::ios::failbit);
        logger.flush();
        logRecord(logger, LogLevel::LVL_INFO, "after failure");
        logger.shutdown();
        text = capture.text();
    }

    EXPECT_TRUE(text.find('Q') == std::string::npos);
    const auto lines = splitLines(text);
    EXPECT_EQ(lines.size(), size_t(3));
    if (lines.size() == 3) {
        const auto first = splitFields(lines[0]);
        EXPECT_EQ(first.size(), size_t(9));
        if (first.size() == 9) {
            EXPECT_EQ(first[8], std::string("next"));
        }
        const auto last = splitFields(lines[2]);
        EXPECT_EQ(last.size(), size_t(9));
        if (last.size() == 9) {
            EXPECT_EQ(last[8], std::string("after failure"));
        }
    }
}

// More text than MAX_PENDING_BYTES is logged at once from several threads: the callers wait for the
// writer instead of the memory growing, and every record arrives, whole and in order.
TEST(LoggerSingletonTests, more_than_the_pending_limit_is_written_whole_and_in_order)
{
    constexpr size_t THREADS = 4;
    constexpr size_t RECORD = 8 * 1024;
    const size_t perThread = LoggerSingleton::MAX_PENDING_BYTES * 3 / (THREADS * RECORD);

    LoggerSingleton logger("LimitCtx");
    std::string text;
    {
        CoutCapture capture;
        std::vector<std::thread> threads;
        for (size_t t = 0; t < THREADS; ++t) {
            threads.emplace_back([&logger, t, perThread]() {
                const std::string filler(RECORD, char('A' + t));
                for (size_t i = 0; i < perThread; ++i) {
                    logRecord(logger, LogLevel::LVL_INFO, filler + std::to_string(i));
                }
            });
        }
        for (auto &th : threads) {
            th.join();
        }
        logger.shutdown();
        text = capture.text();
    }

    EXPECT_TRUE(text.size() > LoggerSingleton::MAX_PENDING_BYTES * 3);

    size_t count = 0;
    bool whole = true;
    std::vector<size_t> next(THREADS, 0);
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t end = text.find('\n', pos);
        if (end == std::string::npos) {
            whole = false;
            break;
        }
        ++count;
        // "<id>,...,fn,<RECORD letters><index>,"
        const size_t body = text.find(",fn,", pos);
        if (body == std::string::npos || body > end || text.compare(pos, std::to_string(count).size() + 1, std::to_string(count) + ",") != 0) {
            whole = false;
            break;
        }
        const size_t fillerStart = body + 4;
        const char letter = text[fillerStart];
        const size_t thread = size_t(letter - 'A');
        if (thread >= THREADS || text.find_first_not_of(letter, fillerStart) != fillerStart + RECORD) {
            whole = false;
            break;
        }
        const size_t index = std::stoull(text.substr(fillerStart + RECORD, end - 1 - (fillerStart + RECORD)));
        if (index != next[thread]++) {
            whole = false;
            break;
        }
        pos = end + 1;
    }
    EXPECT_TRUE(whole);
    EXPECT_EQ(count, THREADS * perThread);
}
