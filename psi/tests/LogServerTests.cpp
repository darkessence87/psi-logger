#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "psi/logger/LogServer.h"
#include "psi/logger/LoggerProxy.h"
#include "psi/logger/LoggerSingleton.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace psi::test;
using psi::logger::LoggerProxy;
using psi::logger::LoggerSingleton;
using psi::logger::LogLevel;
using psi::logger::LogServer;

namespace {

template <typename Pred>
bool waitFor(Pred pred, int timeoutMs = 15000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

int processId()
{
#ifdef _WIN32
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

/// What the loggers of a test print is of no use in the output of the tests.
struct QuietCout {
    QuietCout()
        : m_old(std::cout.rdbuf(&m_nowhere))
    {
    }
    ~QuietCout()
    {
        std::cout.rdbuf(m_old);
    }

private:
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
    Nowhere m_nowhere;
    std::streambuf *m_old;
};

/// A service and a file of its own for every test: neither another test nor a logger server
/// that runs on the machine gets in the way.
struct Place {
    std::string service;
    std::filesystem::path file;

    Place()
    {
        static std::atomic<int> s_count {0};
        const std::string id = std::to_string(processId()) + "_" + std::to_string(++s_count);
        service = "LogSrvTest_" + id;
        file = std::filesystem::temp_directory_path() / ("psi_log_server_test_" + id + ".log");
        std::filesystem::remove(file);
    }

    ~Place()
    {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }

    LogServer::Options options() const
    {
        LogServer::Options result;
        result.file = file.string();
        result.service = service;
        result.flushInterval = std::chrono::milliseconds(20);
        return result;
    }

    std::string text() const
    {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream os;
        os << in.rdbuf();
        return os.str();
    }
};

std::vector<std::string> linesOf(const std::string &text)
{
    std::vector<std::string> lines;
    std::istringstream is(text);
    for (std::string line; std::getline(is, line);) {
        lines.push_back(line);
    }
    return lines;
}

/// A client that talks to the server directly, the way LoggerSingleton does.
struct RawClient {
    LoggerProxy proxy;
    std::atomic<uint16_t> id {0};

    RawClient(const Place &place, const std::string &name)
        : proxy(place.service)
    {
        proxy.connect();
        waitFor([this]() { return proxy.isServerAvailable(); });
        proxy.registerClient(name, [this](uint16_t, std::string, uint16_t clientId) { id = clientId; });
        waitFor([this]() { return id != 0; });
    }
};

void writeRecord(LoggerSingleton &logger, int i)
{
    auto &os = logger.logStream(LogLevel::LVL_INFO, "LogServerTests.cpp", "test", i, 0);
    os << '#' << i << '#';
    if (i % 10 == 0) {
        os << std::string(static_cast<size_t>(300 + i % 1700), static_cast<char>('a' + i % 26));
    }
    logger.flush();
}

/// What record i of writeRecord() (and of psi-logger-test-writer) ends with.
std::string tailOf(int i)
{
    std::string tail = "#" + std::to_string(i) + "#";
    if (i % 10 == 0) {
        tail += std::string(static_cast<size_t>(300 + i % 1700), static_cast<char>('a' + i % 26));
    }
    return tail + ",";
}

bool endsWith(const std::string &text, const std::string &tail)
{
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

/// Every line of @p text belongs to one of @p names, and each of them has its records 1..count
/// whole and in order.
void expectAllRecords(const std::string &text, const std::vector<std::string> &names, int count)
{
    std::map<std::string, int> seen;
    size_t strangers = 0;
    size_t wrong = 0;
    for (const auto &line : linesOf(text)) {
        const auto comma = line.find(',');
        const std::string name = line.substr(0, comma);
        bool known = false;
        for (const auto &candidate : names) {
            known = known || candidate == name;
        }
        if (!known) {
            ++strangers;
            continue;
        }
        const int next = ++seen[name];
        // name, sequence id: the logger counts its records from 1
        if (line.compare(comma + 1, std::to_string(next).size() + 1, std::to_string(next) + ",") != 0 || !endsWith(line, tailOf(next))) {
            ++wrong;
        }
    }
    EXPECT_EQ(strangers, size_t(0));
    EXPECT_EQ(wrong, size_t(0));
    for (const auto &name : names) {
        EXPECT_EQ(seen[name], count) << name;
    }
}

} // namespace

TEST(LogServerTests, a_record_is_written_with_the_name_of_its_program)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "HTTP");
    ASSERT_TRUE(client.id != 0);
    client.proxy.log(client.id, "1,first,\n");
    client.proxy.log(client.id, "2,second,\n");

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 2; }));
    server.stop();
    EXPECT_EQ(place.text(), std::string("HTTP,1,first,\nHTTP,2,second,\n"));
    EXPECT_EQ(server.stats().clients, uint64_t(1));
    EXPECT_EQ(server.stats().records, uint64_t(2));
}

TEST(LogServerTests, a_record_sent_in_pieces_is_whole_again)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "LONG");
    ASSERT_TRUE(client.id != 0);
    std::string expected;
    uint64_t count = 0;
    // around every place where the client cuts a record: 479 bytes a piece
    for (const size_t size : {size_t(2), size_t(478), size_t(479), size_t(480), size_t(481), size_t(957), size_t(958), size_t(959),
                              size_t(960), size_t(1100), size_t(1437), size_t(1438), size_t(5000), size_t(3)}) {
        std::string record(size, static_cast<char>('a' + count % 26));
        record[size - 2] = ',';
        record[size - 1] = '\n';
        client.proxy.log(client.id, record);
        expected += "LONG," + record;
        ++count;
    }

    ASSERT_TRUE(waitFor([&server, count]() { return server.stats().records == count; }));
    server.stop();
    EXPECT_TRUE(place.text() == expected);
}

TEST(LogServerTests, a_record_without_a_line_break_gets_a_line_of_its_own)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "SHORT");
    client.proxy.log(client.id, "no line break");
    client.proxy.log(client.id, "next,\n");

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 2; }));
    server.stop();
    EXPECT_EQ(place.text(), std::string("SHORT,no line break\nSHORT,next,\n"));
}

TEST(LogServerTests, a_name_cannot_break_the_line)
{
    Place place;
    LogServer server(place.options());
    std::string registered;
    server.setClientListener([&registered](uint16_t, const std::string &name) { registered = name; });
    ASSERT_TRUE(server.run());

    RawClient client(place, "a,b\nc\td" + std::string(200, 'x'));
    client.proxy.log(client.id, "1,\n");
    RawClient nameless(place, "");
    nameless.proxy.log(nameless.id, "1,\n");

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 2; }));
    server.stop();
    const std::string name = "a_b_c_d" + std::string(57, 'x');
    EXPECT_EQ(place.text(), name + ",1,\n?,1,\n");
    EXPECT_EQ(registered, std::string("?"));
}

TEST(LogServerTests, a_record_of_a_client_that_did_not_register_is_kept)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "KNOWN");
    const auto stranger = static_cast<uint16_t>(client.id + 1);
    client.proxy.log(stranger, "1,who,\n");

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 1; }));
    server.stop();
    EXPECT_EQ(place.text(), "?" + std::to_string(stranger) + ",1,who,\n");
    EXPECT_EQ(server.stats().recordsOfUnknownClients, uint64_t(1));
}

TEST(LogServerTests, records_are_added_to_the_file)
{
    Place place;
    {
        std::ofstream out(place.file, std::ios::binary);
        out << "what was there\n";
    }
    LogServer server(place.options());
    ASSERT_TRUE(server.run());
    EXPECT_TRUE(server.run());

    RawClient client(place, "ADD");
    client.proxy.log(client.id, "1,\n");
    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 1; }));
    server.stop();
    server.stop();
    EXPECT_EQ(place.text(), std::string("what was there\nADD,1,\n"));
}

TEST(LogServerTests, the_records_are_in_the_file_while_the_server_runs)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "LIVE");
    client.proxy.log(client.id, "1,\n");
    EXPECT_TRUE(waitFor([&place]() { return place.text() == "LIVE,1,\n"; }));
}

TEST(LogServerTests, a_file_that_cannot_be_opened_is_reported)
{
    Place place;
    auto options = place.options();
    options.file = (place.file.parent_path() / "psi_no_such_directory" / "x.log").string();
    LogServer server(options);
    EXPECT_FALSE(server.run());
    EXPECT_TRUE(server.error().find("cannot be opened") != std::string::npos);
    server.stop();
}

TEST(LogServerTests, a_logger_sends_what_it_wrote_before_the_server_answered)
{
    QuietCout quiet;
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    {
        // written and gone at once: the registration is not answered yet
        LoggerSingleton logger("EARLY", place.service);
        for (int i = 1; i <= 5; ++i) {
            writeRecord(logger, i);
        }
    }

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 5; }));
    server.stop();
    expectAllRecords(place.text(), {"EARLY"}, 5);
}

TEST(LogServerTests, loggers_that_write_at_the_same_time_keep_their_order)
{
    QuietCout quiet;
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    constexpr int COUNT = 3000;
    const std::vector<std::string> names = {"ONE", "TWO", "THREE"};
    {
        std::vector<std::unique_ptr<LoggerSingleton>> loggers;
        for (const auto &name : names) {
            loggers.push_back(std::make_unique<LoggerSingleton>(name.c_str(), place.service));
        }
        std::vector<std::thread> threads;
        for (auto &logger : loggers) {
            threads.emplace_back([&logger]() {
                for (int i = 1; i <= COUNT; ++i) {
                    writeRecord(*logger, i);
                }
            });
        }
        for (auto &thread : threads) {
            thread.join();
        }
        ASSERT_TRUE(waitFor([&server]() { return server.stats().records == uint64_t(3 * COUNT); }));
    }

    server.stop();
    expectAllRecords(place.text(), names, COUNT);
}

TEST(LogServerTests, a_logger_goes_on_with_the_next_server)
{
    QuietCout quiet;
    Place place;
    LoggerSingleton logger("STAYS", place.service);
    {
        LogServer first(place.options());
        ASSERT_TRUE(first.run());
        ASSERT_TRUE(waitFor([&logger]() { return logger.serverClientId() != 0; }));
        for (int i = 1; i <= 3; ++i) {
            writeRecord(logger, i);
        }
        ASSERT_TRUE(waitFor([&first]() { return first.stats().records == 3; }));
    }
    ASSERT_TRUE(waitFor([&logger]() { return logger.serverClientId() == 0; }));

    // nobody listens: the records are kept in the program
    for (int i = 4; i <= 6; ++i) {
        writeRecord(logger, i);
    }

    LogServer second(place.options());
    ASSERT_TRUE(second.run());
    ASSERT_TRUE(waitFor([&logger]() { return logger.serverClientId() != 0; }));
    for (int i = 7; i <= 9; ++i) {
        writeRecord(logger, i);
    }
    ASSERT_TRUE(waitFor([&second]() { return second.stats().records == 6; }));
    second.stop();
    expectAllRecords(place.text(), {"STAYS"}, 9);
}

TEST(LogServerTests, programs_that_log_at_the_same_time_are_all_in_the_file)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    constexpr int COUNT = 3000;
    const std::vector<std::string> names = {"APP_A", "APP_B", "APP_C"};
    std::vector<int> exitCodes(names.size(), -1);
    std::vector<std::thread> programs;
    for (size_t i = 0; i < names.size(); ++i) {
        programs.emplace_back([&place, &names, &exitCodes, i]() {
#ifdef _WIN32
            const std::string tool = ".\\psi-logger-test-writer.exe";
#else
            const std::string tool = "./psi-logger-test-writer";
#endif
            const std::string command = tool + " " + place.service + " " + names[i] + " " + std::to_string(COUNT);
            exitCodes[i] = std::system(command.c_str());
        });
    }
    for (auto &program : programs) {
        program.join();
    }
    for (const int code : exitCodes) {
        EXPECT_EQ(code, 0);
    }

    // the programs are gone; what they sent is still taken
    EXPECT_TRUE(waitFor([&server]() { return server.stats().records == uint64_t(3 * COUNT); }));
    server.stop();
    expectAllRecords(place.text(), names, COUNT);
}
