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
#include <mutex>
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

    /// One record in a call of its own.
    void write(const std::string &record)
    {
        proxy.add(id, record);
        proxy.send(id);
    }
};

/// A record as it stands in the data of a records() call: 4 bytes of its length, the lowest
/// first, then its text.
std::string framed(const std::string &record)
{
    std::string data;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        data.push_back(static_cast<char>((record.size() >> shift) & 0xffu));
    }
    return data + record;
}

/// Keeps what is printed to std::cout; several threads may print at once.
struct CoutCapture {
    CoutCapture()
        : m_old(std::cout.rdbuf(&m_kept))
    {
    }
    ~CoutCapture()
    {
        std::cout.rdbuf(m_old);
    }
    std::string text()
    {
        const std::lock_guard<std::mutex> lock(m_kept.mtx);
        return m_kept.text;
    }

private:
    struct Kept final : std::streambuf {
        int_type overflow(int_type c) override
        {
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                const std::lock_guard<std::mutex> lock(mtx);
                text.push_back(traits_type::to_char_type(c));
            }
            return traits_type::not_eof(c);
        }
        std::streamsize xsputn(const char *data, std::streamsize n) override
        {
            const std::lock_guard<std::mutex> lock(mtx);
            text.append(data, static_cast<size_t>(n));
            return n;
        }
        std::mutex mtx;
        std::string text;
    };
    Kept m_kept;
    std::streambuf *m_old;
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
    client.write("1,first,\n");
    client.write("2,second,\n");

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
    // around every place where the client cuts a record (a call holds 476 bytes of one), and big ones
    for (const size_t size : {size_t(2), size_t(474), size_t(475), size_t(476), size_t(477), size_t(478), size_t(479), size_t(480),
                              size_t(481), size_t(951), size_t(952), size_t(953), size_t(1100), size_t(1428), size_t(1429),
                              size_t(5000), size_t(300000), size_t(3)}) {
        std::string record(size, static_cast<char>('a' + count % 26));
        record[size - 2] = ',';
        record[size - 1] = '\n';
        client.write(record);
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
    client.write("no line break");
    client.write("next,\n");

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
    client.write("1,\n");
    RawClient nameless(place, "");
    nameless.write("1,\n");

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
    client.proxy.add(stranger, "1,who,\n");
    client.proxy.send(stranger);

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 1; }));
    server.stop();
    EXPECT_EQ(place.text(), "?" + std::to_string(stranger) + ",1,who,\n");
    EXPECT_EQ(server.stats().callsOfUnknownClients, uint64_t(1));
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
    client.write("1,\n");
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
    client.write("1,\n");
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
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    constexpr int COUNT = 3000;
    const std::vector<std::string> names = {"ONE", "TWO", "THREE"};
    bool arrived = false;
    {
        QuietCout quiet;
        std::vector<std::unique_ptr<LoggerSingleton>> loggers;
        for (const auto &name : names) {
            loggers.push_back(std::make_unique<LoggerSingleton>(name.c_str(), place.service));
        }
        // Registered first: before that a logger keeps only its last 1000 records for the server.
        for (auto &logger : loggers) {
            waitFor([&logger]() { return logger->serverClientId() != 0; });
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
        arrived = waitFor([&server]() { return server.stats().records == uint64_t(3 * COUNT); });
    }
    EXPECT_TRUE(arrived) << server.stats().records << " records of " << server.stats().clients << " clients, lost calls: " << server.stats().lostCalls;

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
            const std::string tool = std::string(".\\") + PSI_LOGGER_TEST_WRITER + ".exe";
#else
            const std::string tool = std::string("./") + PSI_LOGGER_TEST_WRITER;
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

TEST(LogServerTests, records_that_share_calls_are_all_written_in_order)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "PACK");
    ASSERT_TRUE(client.id != 0);
    std::string expected;
    constexpr uint64_t COUNT = 2000;
    for (uint64_t i = 0; i < COUNT; ++i) {
        // short ones, now and then one that needs pieces, and an empty one
        std::string record = std::to_string(i) + "," + std::string(i % 97 == 0 ? 1500 : i % 40, 'r') + ",\n";
        if (i == 7) {
            record.clear();
        }
        client.proxy.add(client.id, record);
        expected += "PACK," + (record.empty() ? std::string("\n") : record);
    }
    client.proxy.send(client.id);
    // far fewer calls than records
    EXPECT_TRUE(client.proxy.callsMade() < COUNT / 4);

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == COUNT; }));
    server.stop();
    EXPECT_TRUE(place.text() == expected);
    EXPECT_EQ(server.stats().lostCalls, uint64_t(0));
    EXPECT_EQ(server.stats().damagedCalls, uint64_t(0));
}

TEST(LogServerTests, calls_that_did_not_come_are_named_in_the_file)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "GAP");
    ASSERT_TRUE(client.id != 0);
    // the calls of a program are numbered one after another, from whatever number
    client.proxy.records(client.id, 10, framed("1,a,\n") + framed("2,b,\n"));
    client.proxy.records(client.id, 11, framed("3,c,\n"));
    // 12, 13 and 14 never come
    client.proxy.records(client.id, 15, framed("9,d,\n"));
    client.proxy.records(client.id, 16, framed("10,e,\n"));

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 6; }));
    server.stop();
    EXPECT_EQ(place.text(),
              std::string("GAP,1,a,\nGAP,2,b,\nGAP,3,c,\n"
                          "GAP,0,, LOST,,,,,,3 call(s) with records did not reach the server,\n"
                          "GAP,9,d,\nGAP,10,e,\n"));
    EXPECT_EQ(server.stats().lostCalls, uint64_t(3));
}

TEST(LogServerTests, a_record_whose_pieces_did_not_all_come_is_written_as_far_as_it_got)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "PART");
    ASSERT_TRUE(client.id != 0);
    client.proxy.piece(client.id, 0, 1000, "1,begin");
    client.proxy.piece(client.id, 1, 1000, "-middle");
    // the piece 2 is lost
    client.proxy.records(client.id, 3, framed("2,next,\n"));
    // and one whose end never comes at all
    client.proxy.piece(client.id, 4, 50, "3,open");

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 3; }));
    server.stop();
    EXPECT_EQ(place.text(),
              std::string("PART,1,begin-middle\n"
                          "PART,0,, LOST,,,,,,1 call(s) with records did not reach the server,\n"
                          "PART,2,next,\n"
                          "PART,3,open\n"));
}

TEST(LogServerTests, data_that_is_not_records_does_no_harm)
{
    Place place;
    LogServer server(place.options());
    ASSERT_TRUE(server.run());

    RawClient client(place, "BAD");
    ASSERT_TRUE(client.id != 0);
    client.proxy.records(client.id, 0, std::string("\xff\xff\xff\xff", 4) + "abc");
    client.proxy.records(client.id, 1, framed("1,good,\n") + "x");
    client.proxy.records(client.id, 2, "");
    client.proxy.piece(client.id, 3, 0xffffffffu, "2,huge");
    client.proxy.piece(client.id, 4, 0, "");
    client.proxy.records(client.id, 5, framed("3,last,\n"));

    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 3; }));
    server.stop();
    // the piece that says "nothing in all" ends the record that was open
    EXPECT_EQ(place.text(), std::string("BAD,1,good,\nBAD,2,huge\nBAD,3,last,\n"));
    EXPECT_EQ(server.stats().damagedCalls, uint64_t(2));
}

TEST(LogServerTests, a_logger_prints_or_not_as_it_is_told)
{
    Place place;
    LogServer server(place.options());
    // what the tests themselves print is kept too while the capture lives: the checks come after it
    bool printed[5] = {};
    bool served = false;
    {
        CoutCapture capture;
        LoggerSingleton logger("CONSOLE", place.service);
        const auto error = [&logger](int i) {
            // an error: it is written when flush() returns
            logger.logStream(LogLevel::LVL_ERROR, "LogServerTests.cpp", "test", i, 0) << '#' << i << '#';
            logger.flush();
        };
        const auto isPrinted = [&capture](int i) { return capture.text().find("#" + std::to_string(i) + "#") != std::string::npos; };

        // no server yet
        logger.setConsoleOutput(psi::logger::ConsoleOutput::NEVER);
        error(1);
        logger.setConsoleOutput(psi::logger::ConsoleOutput::WITHOUT_SERVER);
        error(2);
        printed[1] = isPrinted(1);
        printed[2] = isPrinted(2);

        served = server.run() && waitFor([&logger]() { return logger.serverClientId() != 0; });
        error(3);
        logger.setConsoleOutput(psi::logger::ConsoleOutput::ALWAYS);
        error(4);
        printed[3] = isPrinted(3);
        printed[4] = isPrinted(4);
    }
    ASSERT_TRUE(served);
    EXPECT_FALSE(printed[1]);
    EXPECT_TRUE(printed[2]);
    EXPECT_FALSE(printed[3]);
    EXPECT_TRUE(printed[4]);

    // printed or not, everything is in the file
    ASSERT_TRUE(waitFor([&server]() { return server.stats().records == 4; }));
    server.stop();
    expectAllRecords(place.text(), {"CONSOLE"}, 4);
}

TEST(LogServerTests, the_library_is_built_for_the_configuration_of_the_program)
{
    // What psi-shared says when a program and a library do not agree goes to std::cerr.
    struct Kept final : std::streambuf {
        int_type overflow(int_type c) override
        {
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                const std::lock_guard<std::mutex> lock(mtx);
                text.push_back(traits_type::to_char_type(c));
            }
            return traits_type::not_eof(c);
        }
        std::streamsize xsputn(const char *data, std::streamsize n) override
        {
            const std::lock_guard<std::mutex> lock(mtx);
            text.append(data, static_cast<size_t>(n));
            return n;
        }
        std::mutex mtx;
        std::string text;
    };
    Kept kept;
    std::streambuf *const old = std::cerr.rdbuf(&kept);

    Place place;
    bool registered = false;
    {
        QuietCout quiet;
        // the logger's own service, as every program has it, and a server and a logger of the test
        LoggerProxy own;
        LogServer server(place.options());
        registered = server.run();
        LoggerSingleton logger("CONFIG", place.service);
        registered = registered && waitFor([&logger]() { return logger.serverClientId() != 0; });
    }
    std::cerr.rdbuf(old);

    EXPECT_TRUE(registered);
    EXPECT_TRUE(kept.text.find("is not usable") == std::string::npos) << kept.text;
#if defined(PSI_IPC_CONFIG_1M)
    EXPECT_EQ(LoggerProxy::defaultService(), std::string("LoggerService-1m"));
#elif defined(PSI_IPC_CONFIG_32K)
    EXPECT_EQ(LoggerProxy::defaultService(), std::string("LoggerService-32k"));
#else
    EXPECT_EQ(LoggerProxy::defaultService(), std::string("LoggerService"));
#endif
}
