#include "psi/logger/LoggerProxy.h"
#include "psi/logger/LoggerSingleton.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <iostream>

#ifdef _WIN32
#include <Windows.h>
#else
#include <unistd.h>
#endif

using namespace std::chrono;

namespace psi::logger {

const char LoggerSingleton::RECORD_SEPARATOR = ','; // '\036';
const size_t LoggerSingleton::MAX_MSG_QUEUE_SZ = 1000;

const char *asString(LogLevel lvl) noexcept
{
    switch (lvl) {
    case LogLevel::LVL_DEBUG:
        return "DEBUG";
    case LogLevel::LVL_ERROR:
        return "ERROR";
    case LogLevel::LVL_WARNING:
        return " WARN";
    case LogLevel::LVL_TRACE:
        return "TRACE";
    case LogLevel::LVL_INFO:
        return " INFO";
    }
    return "?????";
}

namespace {

/// @brief Set on the writer thread so that it never waits for itself.
thread_local bool t_isWriterThread = false;

/// @brief Per-thread formatting state: records are built here without any lock.
struct ThreadLogState {
    std::ostringstream stream;
    const std::ios_base::fmtflags defaultFlags = stream.flags();
    LogLevel level = LogLevel::LVL_INFO;

    /// @brief "YYYY-MM-DDTHH:MM:SS" of the last formatted second (gmtime/strftime once per second).
    int64_t cachedSecond = -1;
    char secondText[24] = {};
    size_t secondTextLen = 0;
};

ThreadLogState &threadState()
{
    // The destructor is required, not accidental: it frees the thread's stream buffer when the
    // thread exits (a trivially destructible pointer here would leak one buffer per thread).
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wexit-time-destructors"
    thread_local ThreadLogState t_state;
#pragma clang diagnostic pop
    return t_state;
}

/// @brief Empty the thread's stream and restore default formatting.
std::ostringstream &prepareStream(ThreadLogState &st)
{
    auto &os = st.stream;
    os.clear();
    if (!os.view().empty()) {
        // Left over from a record that was never flushed (e.g. an exception while streaming it).
        os.str(std::string {});
    }
    os.flags(st.defaultFlags);
    os.precision(6);
    os.width(0);
    os.fill(' ');
    return os;
}

/// @brief Historical formatting of the message body: floating point as fixed with 3 decimals.
void applyBodyFormat(std::ostringstream &os)
{
    os << std::fixed << std::setprecision(3);
}

/// @brief Write an ISO-8601 UTC timestamp with millisecond precision, e.g. "2026-05-06T00:32:26.347Z".
void writeTimestamp(std::ostringstream &os, ThreadLogState &st)
{
    const int64_t msTotal = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    const int64_t second = msTotal / 1000;
    const int ms = static_cast<int>(msTotal % 1000);

    if (second != st.cachedSecond) {
        const auto t = static_cast<std::time_t>(second);
        std::tm tmBuf {};
#ifdef _WIN32
        gmtime_s(&tmBuf, &t);
#else
        gmtime_r(&t, &tmBuf);
#endif
        st.secondTextLen = std::strftime(st.secondText, sizeof(st.secondText), "%Y-%m-%dT%H:%M:%S", &tmBuf);
        st.cachedSecond = second;
    }

    const char msText[5] = {'.',
                            static_cast<char>('0' + ms / 100),
                            static_cast<char>('0' + ms / 10 % 10),
                            static_cast<char>('0' + ms % 10),
                            'Z'};
    os.write(st.secondText, static_cast<std::streamsize>(st.secondTextLen));
    os.write(msText, sizeof(msText));
}

/// @brief Write "0x" + lowercase hex with leading zero bytes stripped (same as tools::to_hex_string).
void writeAddress(std::ostringstream &os, size_t address)
{
    char hex[2 * sizeof(size_t)];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    const auto [end, ec] = std::to_chars(hex, hex + sizeof(hex), address, 16);
#pragma clang diagnostic pop
    const auto len = static_cast<std::streamsize>(end - hex);
    os << "0x";
    if (len % 2) {
        os << '0';
    }
    os.write(hex, len);
}

std::string currentProcessId()
{
#ifdef _WIN32
    return std::to_string(GetCurrentProcessId());
#else
    return std::to_string(getpid());
#endif
}

} // namespace

LoggerSingleton::LoggerSingleton(const char *ctx)
    : m_ctx(ctx)
    , m_processId(currentProcessId())
{
    m_loggerProxy = std::make_unique<LoggerProxy>();
    m_loggerProxy->connect();
    m_loggerServiceAvailability = m_loggerProxy->isServerAvailableAttribute().subscribeAndGet(
        [this](auto, bool isAvailable) { onLoggerServiceStatusUpdate(isAvailable); });

    m_writerThread = std::thread(&LoggerSingleton::writerLoop, this);
}

LoggerSingleton::~LoggerSingleton()
{
    shutdown();
    m_loggerServiceAvailability.reset();
    m_loggerProxy.reset();
}

void LoggerSingleton::onLoggerServiceStatusUpdate(bool isAvailable)
{
    std::cout << "[LoggerServer] isAvailable: " << std::boolalpha << isAvailable << std::endl;
    if (isAvailable) {
        m_loggerProxy->registerClient(m_ctx, [this](uint16_t /*err*/, std::string /*err_msg*/, uint16_t clientId) {
            m_clientId = clientId;
        });
    } else {
        m_clientId = 0;
    }
}

bool LoggerSingleton::needLog(LogLevel lvl) const
{
    const auto currentLvl = static_cast<uint8_t>(m_level.load(std::memory_order_relaxed));
    const auto targetLvl = static_cast<uint8_t>(lvl);

    return currentLvl <= targetLvl;
}

void LoggerSingleton::setLogLevel(LogLevel lvl)
{
    m_level.store(lvl, std::memory_order_relaxed);
}

std::ostringstream &LoggerSingleton::logStream(LogLevel level, const char *fileName, const char *fnName, int line, size_t thisAddress)
{
    auto &st = threadState();
    st.level = level;
    auto &os = prepareStream(st);

    // The sequence id (first field) is prepended by the writer, in queue order.
    writeTimestamp(os, st);
    os << RECORD_SEPARATOR << asString(level) << RECORD_SEPARATOR << m_processId << RECORD_SEPARATOR
       << m_threadMap.currentThreadName() << RECORD_SEPARATOR;
    if (thisAddress) {
        writeAddress(os, thisAddress);
    } else {
        os << " static";
    }
    os << RECORD_SEPARATOR << fileName << ':' << line << RECORD_SEPARATOR << fnName << RECORD_SEPARATOR;

    applyBodyFormat(os);
    return os;
}

std::ostringstream &LoggerSingleton::logStreamShort()
{
    auto &st = threadState();
    st.level = LogLevel::LVL_INFO;
    auto &os = prepareStream(st);
    applyBodyFormat(os);
    return os;
}

void LoggerSingleton::flush(bool isShort)
{
    auto &st = threadState();
    if (!isShort) {
        st.stream << RECORD_SEPARATOR << '\n';
    }

    // Moves the buffer out (no copy) and leaves the stream empty.
    std::string text = std::move(st.stream).str();
    enqueue(std::move(text), isShort, !isShort && st.level >= LogLevel::LVL_ERROR);
}

void LoggerSingleton::enqueue(std::string &&text, bool isShort, bool waitWritten)
{
    std::unique_lock<std::mutex> lock(m_queueMtx);
    const uint64_t id = isShort ? 0 : ++m_timestampId;

    if (m_isStopped) {
        // No writer thread any more (shutdown or process exit): write synchronously.
        lock.unlock();
        std::vector<Record> single;
        single.push_back(Record {id, std::move(text)});
        std::string out;
        writeBatch(single, out);
        return;
    }

    m_pending.push_back(Record {id, std::move(text)});
    const uint64_t seq = ++m_enqueuedCount;
    m_queueCv.notify_one();

    if (!waitWritten || t_isWriterThread) {
        return;
    }

    m_writtenCv.wait(lock, [this, seq]() { return m_writtenCount >= seq || m_isStopped; });
}

void LoggerSingleton::writerLoop()
{
    t_isWriterThread = true;

    std::vector<Record> batch;
    std::string out;
    while (true) {
        uint64_t taken = 0;
        {
            std::unique_lock<std::mutex> lock(m_queueMtx);
            m_queueCv.wait(lock, [this]() { return !m_pending.empty() || m_isStopping; });
            if (m_pending.empty()) {
                // Stopping and fully drained. Set under the lock so no record can slip in unwritten.
                m_isStopped = true;
                break;
            }
            batch.swap(m_pending);
            taken = m_enqueuedCount;
        }

        writeBatch(batch, out);

        {
            std::lock_guard<std::mutex> lock(m_queueMtx);
            m_writtenCount = taken;
        }
        m_writtenCv.notify_all();
    }

    m_writtenCv.notify_all();
}

void LoggerSingleton::writeBatch(std::vector<Record> &batch, std::string &out)
{
    std::lock_guard<std::mutex> lock(m_outputMtx);

    out.clear();
    for (auto &record : batch) {
        if (record.id) {
            char prefix[24];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
            auto [end, ec] = std::to_chars(prefix, prefix + sizeof(prefix) - 1, record.id);
            *end++ = RECORD_SEPARATOR;
#pragma clang diagnostic pop
            record.text.insert(0, prefix, static_cast<size_t>(end - prefix));
        }
        out += record.text;
    }

    std::cout.write(out.data(), static_cast<std::streamsize>(out.size()));
    std::cout.flush();

    for (auto &record : batch) {
        sendToServer(std::move(record.text));
    }
    batch.clear();
}

void LoggerSingleton::sendToServer(std::string &&str)
{
    const uint16_t clientId = m_clientId;
    if (!clientId || !m_loggerProxy) {
        if (m_msgQueue.size() > MAX_MSG_QUEUE_SZ) {
            m_msgQueue.pop();
        }

        m_msgQueue.emplace(std::move(str));
        return;
    }

    while (!m_msgQueue.empty()) {
        m_loggerProxy->log(clientId, std::move(m_msgQueue.front()));
        m_msgQueue.pop();
    }

    m_loggerProxy->log(clientId, std::move(str));
}

void LoggerSingleton::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(m_queueMtx);
        m_isStopping = true;
    }
    m_queueCv.notify_all();

    if (m_writerThread.joinable() && m_writerThread.get_id() != std::this_thread::get_id()) {
        m_writerThread.join();
    }
}

namespace {
LoggerSingleton *g_mainLogger = nullptr;
}

ILoggerSingleton &getLoggerInstance(const char *ctx)
{
    // Intentionally never freed: the logger must survive static destructors that still log.
    // At exit the writer thread is drained and stopped; later records are written synchronously.
    static LoggerSingleton *mainLogger = [ctx]() {
        auto *logger = new LoggerSingleton(ctx);
        g_mainLogger = logger;
        std::atexit([]() { g_mainLogger->shutdown(); });
        return logger;
    }();

    // One logger per process: a later ctx is ignored. That is the normal case (the application
    // names the logger at startup, then every logging macro passes LOG_CTX), so no warning.
    return *mainLogger;
}

} // namespace psi::logger
