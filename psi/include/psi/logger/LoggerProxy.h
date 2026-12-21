
#pragma once

#include <string_view>

#include "LoggerClient.h"

namespace psi::logger {

/**
 * @brief IPC transport layer between `LoggerSingleton` and the logger server.
 *
 * `LoggerProxy` wraps the generated `LoggerClient` and packs records into as few calls as
 * they fit into: short records go several in one call, a record that is bigger than a call
 * goes in pieces, which the server puts together again.
 *
 * A `LoggerProxy` instance is owned by `LoggerSingleton` and has a `nullptr` event loop
 * (fire-and-forget, no response required). add() and send() are not thread-safe: the owner
 * calls them from one thread at a time.
 */
class LoggerProxy : public LoggerClient
{
public:
    /**
     * @brief The name of the logger service for the IPC configuration this library is built for:
     * "LoggerService" (psi-logger), "LoggerService-32k" (psi-logger-32k), "LoggerService-1m"
     * (psi-logger-1m).
     *
     * Programs of different configurations cannot be clients of one service, so each
     * configuration has a logger service, and a logger server, of its own.
     */
    static std::string defaultService();

    /// @brief Construct the client of the logger IPC service.
    /// @param service the name of the service, if the server runs under another one than defaultService()
    explicit LoggerProxy(const std::string &service = {});

    /**
     * @brief Take one record for the server. It leaves with send(), or before it when the
     *        records taken so far fill a call.
     * @param clientId the number the server gave in `registerClient`.
     */
    void add(uint16_t clientId, std::string_view record);

    /// @brief Send the records that add() has taken and that have not left yet.
    void send(uint16_t clientId);

    /// @brief Calls made with records so far.
    uint32_t callsMade() const
    {
        return m_number;
    }

private:
    /// Records that go in the next records() call, each behind its length.
    std::string m_block;
    /// The number of the next call (see Logger.psi).
    uint32_t m_number = 0;
};

} // namespace psi::logger
