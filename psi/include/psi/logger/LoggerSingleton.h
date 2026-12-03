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
 * concurrent callers never block each other.  Finished records are pushed to
 * an in-memory queue under a short lock; a dedicated writer thread drains the
 * queue in batches, prints them to stdout and delivers them via `LoggerProxy`
 * to the logger IPC server.
 *
 * `LVL_ERROR` records are written synchronously: the caller waits until the
 * writer has printed them, so a crash report is not lost if the process dies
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

    /**
     * @brief Construct, connect to the logger IPC service and start the writer thread.
     * @param ctx  Short context label (e.g. `"HTTP"`) included in every record.
     */
    LoggerSingleton(const char *ctx);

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

private:
    /// @brief A finished record waiting for the writer thread.
    struct Record {
        uint64_t id = 0;  ///< Sequence id; 0 for short (header-less) records.
        std::string text; ///< Record without the leading sequence id.
    };

    /// @brief React to logger-service availability changes (connect/disconnect).
    void onLoggerServiceStatusUpdate(bool);

    void enqueue(std::string &&text, bool isShort, bool waitWritten);
    void writerLoop();
    void writeBatch(std::vector<Record> &batch, std::string &out);
    void sendToServer(std::string &&);

private:
    ThreadMap m_threadMap;
    const std::string m_ctx;
    const std::string m_processId;
    std::atomic<LogLevel> m_level = LogLevel::LVL_TRACE;

    std::unique_ptr<LoggerProxy> m_loggerProxy;
    std::atomic<uint16_t> m_clientId = 0;
    comm::Subscription m_loggerServiceAvailability;

    /// @brief Guards everything below up to (and including) m_isStopped.
    std::mutex m_queueMtx;
    std::condition_variable m_queueCv;
    std::condition_variable m_writtenCv;
    std::vector<Record> m_pending;
    uint64_t m_timestampId = 0;
    uint64_t m_enqueuedCount = 0;
    uint64_t m_writtenCount = 0;
    bool m_isStopping = false;
    bool m_isStopped = false;

    /// @brief Serializes output (writer thread, or callers after shutdown).
    std::mutex m_outputMtx;
    /// @brief Messages waiting for the server; accessed only under m_outputMtx.
    std::queue<std::string> m_msgQueue;

    std::thread m_writerThread;
};

} // namespace psi::logger
