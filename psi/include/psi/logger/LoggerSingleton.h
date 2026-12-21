#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "ThreadMap.h"
#include "psi/comm/Subscription.h"

#include "LoggerBase.h"

namespace psi::logger {

class LoggerProxy;

/**
 * @brief Concrete, process-wide `ILoggerSingleton` implementation.
 *
 * One `LoggerSingleton` is created per process (see `getLoggerInstance()`).
 * It formats log records with a standard header (sequence id, timestamp,
 * level, process, thread, address, file:line, function).
 *
 * Formatting happens on the calling thread in a thread-local stream, so
 * concurrent callers never block each other.  A finished record is copied to
 * the end of one shared block of text under a short lock (no memory is
 * allocated per record); a dedicated writer thread takes the whole block,
 * prints it to stdout and delivers the records via `LoggerProxy` to the logger
 * IPC server.
 *
 * If the callers log faster than the output takes it, at most
 * `MAX_PENDING_BYTES` of records wait in memory: a caller that finds more
 * waits until the writer has taken them, so memory stays bounded and no record
 * is dropped.
 *
 * `LVL_ERROR` records are written synchronously: the caller waits until the
 * writer has printed them and handed them to the logger server, so a crash report is not lost if the process dies
 * right after logging it.
 *
 * While the server is unavailable, messages are buffered in a bounded
 * in-memory queue (up to `MAX_MSG_QUEUE_SZ` entries) and flushed once the
 * server reconnects.
 */
class LoggerSingleton final : public ILoggerSingleton
{
public:
    /// @brief Separator character used between fields in a log record.
    static const char RECORD_SEPARATOR;

    /// @brief Maximum number of messages to buffer when the server is unavailable.
    static const size_t MAX_MSG_QUEUE_SZ;

    /// @brief Text of records that may wait for the writer thread before callers have to wait.
    static const size_t MAX_PENDING_BYTES;

    /**
     * @brief Construct, connect to the logger IPC service and start the writer thread.
     * @param ctx  Short context label (e.g. `"HTTP"`): the name the program has for the logger server.
     * @param service  The name of the logger service, if the server runs under another one.
     */
    explicit LoggerSingleton(const char *ctx, const std::string &service = {});

    /// @brief Write all pending records, stop the writer thread and disconnect.
    ~LoggerSingleton() override;

    /// @copydoc ILoggerSingleton::needLog
    bool needLog(LogLevel) const override;

    /// @copydoc ILoggerSingleton::logStream
    std::ostringstream &logStream(LogLevel level, const char *file, const char *function, int line, size_t address) override;

    /// @copydoc ILoggerSingleton::logStreamShort
    std::ostringstream &logStreamShort() override;

    /// @copydoc ILoggerSingleton::flush
    void flush(bool isShort = false) override;

    /// @copydoc ILoggerSingleton::setLogLevel
    void setLogLevel(LogLevel level) override;

    /// @copydoc ILoggerSingleton::setConsoleOutput
    void setConsoleOutput(ConsoleOutput output) override;

    /// @brief The application name this logger registers under with the logger server.
    const std::string &context() const
    {
        return m_ctx;
    }

    /**
     * @brief Write all pending records and stop the writer thread.
     *
     * Idempotent.  Records logged after shutdown are written synchronously
     * by the calling thread.  Called by the destructor and, for the
     * process-wide instance, at process exit.
     */
    void shutdown();

    /// @brief The number the logger server gave this program, 0 while it is not registered with one.
    uint16_t serverClientId() const
    {
        return m_clientId;
    }

private:
    /// @brief Where a record is in the text of its batch.
    struct Entry {
        uint64_t id = 0;   ///< Sequence id; 0 for short (header-less) records.
        size_t offset = 0; ///< First byte of the record.
        size_t len = 0;    ///< Its length.
    };

    /// @brief Records waiting for the writer thread, one after another in one block of text.
    struct Batch {
        std::string text;
        std::vector<Entry> entries;
    };

    /// @brief React to logger-service availability changes (connect/disconnect).
    void onLoggerServiceStatusUpdate(bool);

    void enqueue(const char *text, size_t len, bool isShort, bool waitWritten);
    void writerLoop();
    void writeBatch(Batch &batch, std::string &out);
    void sendToServer(const std::string &out, const std::vector<Entry> &records);

private:
    ThreadMap m_threadMap;
    const std::string m_ctx;
    const std::string m_processId;
    std::atomic<LogLevel> m_level = LogLevel::LVL_TRACE;
    std::atomic<ConsoleOutput> m_console = ConsoleOutput::ALWAYS;

    std::unique_ptr<LoggerProxy> m_loggerProxy;
    std::atomic<uint16_t> m_clientId = 0;
    comm::Subscription m_loggerServiceAvailability;

    /// @brief Guards everything below up to (and including) m_isStopped.
    std::mutex m_queueMtx;
    std::condition_variable m_queueCv;
    std::condition_variable m_writtenCv;
    /// @brief Callers waiting because more than MAX_PENDING_BYTES are pending.
    std::condition_variable m_spaceCv;
    Batch m_pending;
    /// @brief The writer thread sleeps and has not been woken yet: the next record wakes it.
    bool m_writerWaiting = false;
    size_t m_spaceWaiters = 0;
    size_t m_writtenWaiters = 0;
    uint64_t m_timestampId = 0;
    uint64_t m_enqueuedCount = 0;
    uint64_t m_writtenCount = 0;
    bool m_isStopping = false;
    bool m_isStopped = false;

    /// @brief Serializes output (writer thread, or callers after shutdown).
    std::mutex m_outputMtx;
    /// @brief Messages waiting for the server; accessed only under m_outputMtx.
    std::queue<std::string> m_msgQueue;
    /// @brief Told when the server has answered the registration.
    std::condition_variable m_registeredCv;

    std::thread m_writerThread;
};

} // namespace psi::logger
