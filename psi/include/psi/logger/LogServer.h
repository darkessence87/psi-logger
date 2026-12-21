#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace psi::logger {

/**
 * @brief The logger server: takes the records of every program on the machine that logs with
 * psi-logger and writes them into one file.
 *
 * A program registers under its name (see `getLoggerInstance()`); every record it sends is
 * written as one line that starts with that name:
 *
 *     <name>,<sequence id>,<time>,<level>,<process>,<thread>,<address>,<file:line>,<function>,<text>,
 *
 * The records of one program stay in the order in which it wrote them; records of different
 * programs follow each other in the order in which they reached the server. A record that the
 * program had to send in several pieces is put together again before it is written. Where
 * records of a program did not reach the server, the file has a line of the level LOST.
 *
 * One server per machine and IPC configuration: with two of them the programs would spread
 * their records over both. Programs built for another configuration of psi-shared
 * (PSI_IPC_CONFIG_32K, PSI_IPC_CONFIG_1M) have a logger service of their own, served by the
 * server built for that configuration (psi-logger-server-32k, psi-logger-server-1m).
 */
class LogServer final
{
public:
    struct Options final {
        /// The file the records go to. They are added to what it holds already.
        std::string file = "psi.log";
        /// The name of the service, if it is to run under another one than LoggerProxy::defaultService().
        std::string service;
        /// The records are in the file at most this long after they came.
        std::chrono::milliseconds flushInterval {200};
    };

    struct Stats final {
        /// Programs that registered since the server was started.
        uint64_t clients = 0;
        /// Records written to the file (those still on their way to it included), and their bytes.
        uint64_t records = 0;
        uint64_t bytes = 0;
        /// Client numbers that the server did not give out and that calls came with.
        uint64_t callsOfUnknownClients = 0;
        /// Calls with records that the programs made and that did not reach the server (a program
        /// logged more than the server took for too long). The file has a line for each such gap.
        uint64_t lostCalls = 0;
        /// Calls whose data was not what a program sends.
        uint64_t damagedCalls = 0;
    };

    explicit LogServer(Options options);
    /// @brief stop()
    ~LogServer();

    LogServer(const LogServer &) = delete;
    LogServer &operator=(const LogServer &) = delete;

    /**
     * @brief Open the file and start to serve.
     * @return false if the file cannot be opened or the service has no free place for a server
     *         (see error()); true also if the server runs already.
     */
    bool run();

    /// @brief Stop to serve and write everything that came to the file. Calling it twice is harmless.
    void stop();

    /// @brief Why run() returned false.
    const std::string &error() const;

    /// @brief May be called from any thread.
    Stats stats() const;

    /// @brief To be told about every program that registers. Set it before run(); it is called
    ///        on the server's thread.
    void setClientListener(std::function<void(uint16_t clientId, const std::string &name)> listener);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace psi::logger
