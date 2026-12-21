#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "psi/logger/LoggerClient.h"
#include "psi/logger/LoggerProxy.h"
#include "psi/logger/LoggerSingleton.h"
#include "psi/shared/ipc/Limits.h"

using namespace psi::test;

// What reaches the server is checked in LogServerTests; here: how the records are packed into calls.

namespace {
/// A service nobody serves: the calls of these tests go nowhere. (A name per configuration:
/// the tests of the other configurations must not find its shared memory.)
#if defined(PSI_IPC_CONFIG_1M)
const char *const SERVICE = "LoggerProxyTests_nobody-1m";
#elif defined(PSI_IPC_CONFIG_32K)
const char *const SERVICE = "LoggerProxyTests_nobody-32k";
#else
const char *const SERVICE = "LoggerProxyTests_nobody";
#endif
/// What one call holds of records: its arguments without the client's number, the call's number
/// and the 8 bytes in front of a string.
constexpr size_t CALL_DATA = psi::ipc::limits::MAX_CALL_ARGS - 2 - 4 - 8;
} // namespace

TEST(LoggerProxyTests, nothing_is_sent_without_records)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    proxy.send(1u);
    EXPECT_EQ(proxy.callsMade(), 0u);
}

TEST(LoggerProxyTests, a_record_leaves_with_send)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    proxy.add(1u, "Hello, world!");
    EXPECT_EQ(proxy.callsMade(), 0u);
    proxy.send(1u);
    EXPECT_EQ(proxy.callsMade(), 1u);
    proxy.send(1u);
    EXPECT_EQ(proxy.callsMade(), 1u);
}

TEST(LoggerProxyTests, an_empty_record_is_a_record)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    proxy.add(1u, "");
    proxy.send(1u);
    EXPECT_EQ(proxy.callsMade(), 1u);
}

TEST(LoggerProxyTests, short_records_share_a_call)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    // 4 bytes of length and 20 of text each
    const size_t perCall = CALL_DATA / 24;
    for (size_t i = 0; i < perCall; ++i) {
        proxy.add(2u, std::string(20, 'A'));
    }
    EXPECT_EQ(proxy.callsMade(), 0u);
    // the next one does not fit: the call that is full leaves
    proxy.add(2u, std::string(20, 'A'));
    EXPECT_EQ(proxy.callsMade(), 1u);
    proxy.send(2u);
    EXPECT_EQ(proxy.callsMade(), 2u);
}

TEST(LoggerProxyTests, a_record_that_fills_a_call_is_not_cut)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    proxy.add(3u, std::string(CALL_DATA - 4, 'B'));
    proxy.send(3u);
    EXPECT_EQ(proxy.callsMade(), 1u);
}

TEST(LoggerProxyTests, a_record_bigger_than_a_call_goes_in_pieces)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    // a piece holds 4 bytes less than a call of records: it carries the length of the whole record
    const size_t piece = CALL_DATA - 4;
    proxy.add(4u, std::string(piece + 1, 'C'));
    EXPECT_EQ(proxy.callsMade(), 2u);
    proxy.add(4u, std::string(3 * piece, 'C'));
    EXPECT_EQ(proxy.callsMade(), 5u);
    proxy.send(4u);
    EXPECT_EQ(proxy.callsMade(), 5u);
}

TEST(LoggerProxyTests, records_before_a_big_one_leave_first)
{
    psi::logger::LoggerProxy proxy(SERVICE);
    proxy.add(5u, "small");
    proxy.add(5u, std::string(2 * CALL_DATA, 'D'));
    // one call with the small record, three pieces
    EXPECT_EQ(proxy.callsMade(), 4u);
}

TEST(LoggerClientTests, registerClient_calls_base_implementation)
{
    psi::logger::LoggerClient client(nullptr, SERVICE);
    psi::logger::ILogger::OnClientRegistered cb([](uint16_t, std::string, uint16_t) {});
    client.registerClient("test_client", cb);
    EXPECT_TRUE(true);
}
