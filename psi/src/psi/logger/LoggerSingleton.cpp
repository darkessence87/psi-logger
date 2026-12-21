#include "psi/logger/LoggerProxy.h"
#include "psi/logger/LoggerSingleton.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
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
const size_t LoggerSingleton::MAX_PENDING_BYTES = 16u * 1024u * 1024u;

namespace {
/// How long a program that ends waits for the server's answer to its registration.
constexpr auto REGISTRATION_WAIT = std::chrono::milliseconds(500);
/// How long a program that ends waits for the server to take the records it has not taken yet.
constexpr auto UNSENT_WAIT = std::chrono::seconds(3);
} // namespace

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
    /// @brief The stream has a buffer: the next record starts by going back to its beginning.
    bool used = false;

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

/// @brief A thread keeps the buffer of its stream from record to record, up to this size.
constexpr size_t KEPT_STREAM_BYTES = 64u * 1024u;

/// @brief Start a new record in the thread's stream and restore default formatting.
/// The buffer is kept: the record is written over the previous one, nothing is allocated.
std::ostringstream &prepareStream(ThreadLogState &st)
{
    auto &os = st.stream;
    os.clear();
    if (st.used) {
        os.seekp(0);
        if (os.fail()) {
            os.clear();
            os.str(std::string {});
        }
    }
    st.used = true;
    os.flags(st.defaultFlags);
    os.precision(6);
    os.width(0);
    os.fill(' ');
    return os;
}

/// @brief The record written since prepareStream(): the stream's buffer up to the write position
/// (what lies after it is left over from a longer record before).
std::string_view writtenRecord(std::ostringstream &os)
{
    os.clear(); // a failed stream gives no position
    const std::string_view all = os.view();
    const auto pos = static_cast<std::streamoff>(os.tellp());
    if (pos < 0) {
        return all;
    }
    const auto len = static_cast<size_t>(pos);
    return all.substr(0, len < all.size() ? len : all.size());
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

std::string currentProcessId()
{
#ifdef _WIN32
    return std::to_string(GetCurrentProcessId());
#else
    return std::to_string(getpid());
#endif
}

} // namespace

LoggerSingleton::LoggerSingleton(const char *ctx, const std::string &service)
    : m_ctx(ctx)
    , m_processId(currentProcessId())
{
    m_loggerProxy = std::make_unique<LoggerProxy>(service);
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
            {
                // The records kept while there was no server go to it now, not with the next record:
                // there may be none, or the program may end before it.
                const std::lock_guard<std::mutex> lock(m_outputMtx);
                m_clientId = clientId;
                while (clientId && !m_msgQueue.empty()) {
                    m_loggerProxy->add(clientId, m_msgQueue.front());
                    m_msgQueue.pop();
                }
                if (clientId) {
                    m_loggerProxy->send(clientId);
                }
            }
            m_registeredCv.notify_all();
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

void LoggerSingleton::setConsoleOutput(ConsoleOutput output)
{
    m_console.store(output, std::memory_order_relaxed);
}

std::ostringstream &LoggerSingleton::logStream(LogLevel level, const char *fileName, const char *fnName, int line, size_t thisAddress)
{
    auto &st = threadState();
    st.level = level;
    auto &os = prepareStream(st);

    // The sequence id (first field) is prepended by the writer, in queue order.
    // The fields of a known size are put together here and given to the stream at once:
    // every operator<< costs a sentry and a virtual call.
    char head[96];
    size_t n = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
    const auto put = [&head, &n](const char *data, size_t len) {
        std::memcpy(head + n, data, len);
        n += len;
    };

    writeTimestamp(os, st);

    head[n++] = RECORD_SEPARATOR;
    put(asString(level), 5);
    head[n++] = RECORD_SEPARATOR;
    put(m_processId.data(), m_processId.size() < 16 ? m_processId.size() : 16);
    head[n++] = RECORD_SEPARATOR;
    const auto threadName = m_threadMap.currentThreadName();
    put(threadName.data(), threadName.size());
    head[n++] = RECORD_SEPARATOR;
    if (thisAddress) {
        // "0x" + lowercase hex with leading zero bytes stripped (same as tools::to_hex_string)
        char hex[2 * sizeof(size_t)];
        const auto [end, ec] = std::to_chars(hex, hex + sizeof(hex), thisAddress, 16);
        const auto len = static_cast<size_t>(end - hex);
        put("0x", 2);
        if (len % 2) {
            head[n++] = '0';
        }
        put(hex, len);
    } else {
        put(" static", 7);
    }
    head[n++] = RECORD_SEPARATOR;
    os.write(head, static_cast<std::streamsize>(n));

    os.write(fileName, static_cast<std::streamsize>(std::strlen(fileName)));
    n = 0;
    head[n++] = ':';
    const auto [lineEnd, lineEc] = std::to_chars(head + n, head + sizeof(head) - 1, line);
    n = static_cast<size_t>(lineEnd - head);
    head[n++] = RECORD_SEPARATOR;
    os.write(head, static_cast<std::streamsize>(n));
    os.write(fnName, static_cast<std::streamsize>(std::strlen(fnName)));
    os.put(RECORD_SEPARATOR);
#pragma clang diagnostic pop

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
        const char tail[2] = {RECORD_SEPARATOR, '\n'};
        st.stream.clear();
        st.stream.write(tail, sizeof(tail));
    }

    const std::string_view record = writtenRecord(st.stream);
    enqueue(record.data(), record.size(), isShort, !isShort && st.level >= LogLevel::LVL_ERROR);

    if (record.size() > KEPT_STREAM_BYTES) {
        // one huge record must not keep its memory for the rest of the thread's life
        st.stream.str(std::string {});
        st.used = false;
    }
}

void LoggerSingleton::enqueue(const char *text, size_t len, bool isShort, bool waitWritten)
{
    std::unique_lock<std::mutex> lock(m_queueMtx);

    // The output is slower than the callers: wait for the writer instead of growing without a limit.
    // (Never on the writer thread itself: it is the one that makes room.)
    if (!t_isWriterThread) {
        while (!m_isStopped && m_pending.text.size() > MAX_PENDING_BYTES) {
            ++m_spaceWaiters;
            m_spaceCv.wait(lock);
            --m_spaceWaiters;
        }
    }

    const uint64_t id = isShort ? 0 : ++m_timestampId;

    if (m_isStopped) {
        // No writer thread any more (shutdown or process exit): write synchronously.
        lock.unlock();
        Batch single;
        single.text.assign(text, len);
        single.entries.push_back(Entry {id, 0, len});
        std::string out;
        writeBatch(single, out);
        return;
    }

    m_pending.entries.push_back(Entry {id, m_pending.text.size(), len});
    m_pending.text.append(text, len);
    const uint64_t seq = ++m_enqueuedCount;

    // Only the record that finds the writer asleep wakes it; the ones behind it do not pay for that.
    const bool wake = m_writerWaiting;
    m_writerWaiting = false;

    if (!waitWritten || t_isWriterThread) {
        lock.unlock();
        if (wake) {
            m_queueCv.notify_one();
        }
        return;
    }

    if (wake) {
        m_queueCv.notify_one();
    }
    ++m_writtenWaiters;
    m_writtenCv.wait(lock, [this, seq]() { return m_writtenCount >= seq || m_isStopped; });
    --m_writtenWaiters;
}

void LoggerSingleton::writerLoop()
{
    t_isWriterThread = true;

    Batch batch;
    std::string out;
    while (true) {
        uint64_t taken = 0;
        bool wakeSpaceWaiters = false;
        {
            std::unique_lock<std::mutex> lock(m_queueMtx);
            while (m_pending.entries.empty() && !m_isStopping) {
                m_writerWaiting = true;
                m_queueCv.wait(lock);
            }
            m_writerWaiting = false;
            if (m_pending.entries.empty()) {
                // Stopping and fully drained. Set under the lock so no record can slip in unwritten.
                m_isStopped = true;
                break;
            }
            // The whole block is taken at once; the emptied one of the last round goes back, with its memory.
            batch.text.swap(m_pending.text);
            batch.entries.swap(m_pending.entries);
            taken = m_enqueuedCount;
            wakeSpaceWaiters = m_spaceWaiters != 0;
        }
        if (wakeSpaceWaiters) {
            m_spaceCv.notify_all();
        }

        writeBatch(batch, out);
        batch.text.clear();
        batch.entries.clear();

        bool wakeWrittenWaiters = false;
        {
            std::lock_guard<std::mutex> lock(m_queueMtx);
            m_writtenCount = taken;
            wakeWrittenWaiters = m_writtenWaiters != 0;
        }
        if (wakeWrittenWaiters) {
            m_writtenCv.notify_all();
        }
    }

    m_writtenCv.notify_all();
    m_spaceCv.notify_all();
}

void LoggerSingleton::writeBatch(Batch &batch, std::string &out)
{
    std::lock_guard<std::mutex> lock(m_outputMtx);

    // The text to print: every record with its sequence id in front. The entries are turned to
    // point into it, for the server.
    out.clear();
    out.reserve(batch.text.size() + batch.entries.size() * 12u);
    for (auto &entry : batch.entries) {
        const size_t start = out.size();
        if (entry.id) {
            char prefix[24];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
            auto [end, ec] = std::to_chars(prefix, prefix + sizeof(prefix) - 1, entry.id);
            *end++ = RECORD_SEPARATOR;
#pragma clang diagnostic pop
            out.append(prefix, static_cast<size_t>(end - prefix));
        }
        out.append(batch.text, entry.offset, entry.len);
        entry.offset = start;
        entry.len = out.size() - start;
    }

    const ConsoleOutput console = m_console.load(std::memory_order_relaxed);
    if (console == ConsoleOutput::ALWAYS || (console == ConsoleOutput::WITHOUT_SERVER && !m_clientId)) {
        std::cout.write(out.data(), static_cast<std::streamsize>(out.size()));
        std::cout.flush();
    }

    sendToServer(out, batch.entries);
}

void LoggerSingleton::sendToServer(const std::string &out, const std::vector<Entry> &records)
{
    const uint16_t clientId = m_clientId;
    if (!clientId || !m_loggerProxy) {
        // No server: the last MAX_MSG_QUEUE_SZ + 1 records are kept for it. Older ones of this
        // batch would be pushed out again at once, so they are not even copied.
        const size_t keep = MAX_MSG_QUEUE_SZ + 1u;
        const size_t first = records.size() > keep ? records.size() - keep : 0;
        if (first) {
            std::queue<std::string>().swap(m_msgQueue);
        }
        for (size_t i = first; i < records.size(); ++i) {
            if (m_msgQueue.size() > MAX_MSG_QUEUE_SZ) {
                m_msgQueue.pop();
            }
            m_msgQueue.emplace(out, records[i].offset, records[i].len);
        }
        return;
    }

    while (!m_msgQueue.empty()) {
        m_loggerProxy->add(clientId, m_msgQueue.front());
        m_msgQueue.pop();
    }

    // short records share a call, a long one goes in pieces: LoggerProxy packs them
    const std::string_view text = out;
    for (const auto &record : records) {
        m_loggerProxy->add(clientId, text.substr(record.offset, record.len));
    }
    m_loggerProxy->send(clientId);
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

        // A server is there but has not answered the registration yet (the program ends right
        // after it started): its answer is waited for, shortly, so that the records reach it.
        std::unique_lock<std::mutex> lock(m_outputMtx);
        if (m_loggerProxy && m_loggerProxy->isServerAvailable() && !m_clientId) {
            m_registeredCv.wait_for(lock, REGISTRATION_WAIT, [this]() { return m_clientId != 0; });
        }
        lock.unlock();

        // Records that the server has not made room for yet wait in the client, and a client that
        // goes away takes them with it: they are given the time to leave.
        const auto deadline = steady_clock::now() + UNSENT_WAIT;
        while (m_loggerProxy && m_clientId && m_loggerProxy->isServerAvailable() && m_loggerProxy->callBacklog().waiting
               && steady_clock::now() < deadline) {
            std::this_thread::sleep_for(milliseconds(1));
        }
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
