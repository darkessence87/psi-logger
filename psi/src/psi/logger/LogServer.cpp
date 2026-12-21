#include "psi/logger/LogServer.h"

#include "psi/logger/LoggerServer.h"

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <utility>

namespace psi::logger {

namespace {

/// A piece of a record that is not its last one is this long and ends with a line break
/// (see LoggerProxy::log()).
constexpr size_t PIECE_SIZE = 480;
/// A record that never ends is written as it is when it gets this long.
constexpr size_t MAX_RECORD_BYTES = 16u * 1024u * 1024u;
/// Records waiting for the file are written at once when there are this many bytes of them.
constexpr size_t MAX_WAITING_BYTES = 1024u * 1024u;
constexpr size_t MAX_NAME_SIZE = 64;

/// The name as it stands in front of every record: nothing in it may end the field or the line.
std::string cleanName(const std::string &name)
{
    std::string clean;
    clean.reserve(name.size() < MAX_NAME_SIZE ? name.size() : MAX_NAME_SIZE);
    for (const char c : name) {
        if (clean.size() == MAX_NAME_SIZE) {
            break;
        }
        const auto u = static_cast<unsigned char>(c);
        clean.push_back(u < 0x20 || u == 0x7f || c == ',' ? '_' : c);
    }
    if (clean.empty()) {
        clean = "?";
    }
    return clean;
}

/// The file and the records on their way to it.
class Output final
{
public:
    ~Output()
    {
        close();
    }

    bool open(const std::string &path, std::chrono::milliseconds flushInterval)
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        m_file = std::fopen(path.c_str(), "ab");
#pragma clang diagnostic pop
        if (!m_file) {
            return false;
        }
        m_isClosing = false;
        m_flusher = std::thread([this, flushInterval]() {
            std::string taken;
            std::unique_lock<std::mutex> lock(m_mtx);
            while (!m_isClosing) {
                m_cv.wait_for(lock, flushInterval);
                taken.clear();
                taken.swap(m_waiting);
                lock.unlock();
                write(taken);
                lock.lock();
            }
        });
        return true;
    }

    void close()
    {
        if (!m_file) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(m_mtx);
            m_isClosing = true;
        }
        m_cv.notify_all();
        if (m_flusher.joinable()) {
            m_flusher.join();
        }
        std::string rest;
        {
            const std::lock_guard<std::mutex> lock(m_mtx);
            rest.swap(m_waiting);
        }
        write(rest);
        std::fclose(m_file);
        m_file = nullptr;
    }

    /// One line: the name, the record and a line break if the record has none.
    void add(const std::string &name, const std::string &record)
    {
        bool isFull = false;
        {
            const std::lock_guard<std::mutex> lock(m_mtx);
            m_waiting.append(name);
            m_waiting.push_back(',');
            m_waiting.append(record);
            if (record.empty() || record.back() != '\n') {
                m_waiting.push_back('\n');
            }
            ++m_records;
            m_bytes += record.size();
            isFull = m_waiting.size() >= MAX_WAITING_BYTES;
        }
        if (isFull) {
            m_cv.notify_all();
        }
    }

    void count(uint64_t &records, uint64_t &bytes) const
    {
        const std::lock_guard<std::mutex> lock(m_mtx);
        records = m_records;
        bytes = m_bytes;
    }

private:
    void write(const std::string &text)
    {
        const std::lock_guard<std::mutex> lock(m_fileMtx);
        if (!text.empty()) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
            std::fwrite(text.data(), 1, text.size(), m_file);
#pragma clang diagnostic pop
            std::fflush(m_file);
        }
    }

    std::FILE *m_file = nullptr;
    std::mutex m_fileMtx;
    mutable std::mutex m_mtx;
    std::condition_variable m_cv;
    std::string m_waiting;
    uint64_t m_records = 0;
    uint64_t m_bytes = 0;
    bool m_isClosing = false;
    std::thread m_flusher;
};

/// The service itself: its methods run on the server's thread, one call after another.
class Collector final : public LoggerServer
{
public:
    Collector(const std::string &service, Output &output)
        : LoggerServer(nullptr, service.empty() ? std::string(SERVICE_NAME) : service)
        , m_output(output)
    {
        // The numbers start somewhere else every time: a record sent with a number that the
        // server before this one gave out is then not taken for a record of another program.
        std::random_device device;
        m_nextId = static_cast<uint16_t>(1u + device() % 60000u);
    }

    ~Collector() override
    {
        stop();
    }

    void registerClient(std::string name, OnClientRegistered done) override
    {
        uint16_t id = 0;
        std::string clean = cleanName(name);
        {
            const std::lock_guard<std::mutex> lock(m_mtx);
            id = m_nextId;
            m_nextId = static_cast<uint16_t>(m_nextId == 0xffffu ? 1u : m_nextId + 1u);
            m_clients[id] = Client {clean, {}};
            ++m_registered;
        }
        if (m_listener) {
            m_listener(id, clean);
        }
        done.success(id);
    }

    void log(uint16_t clientId, std::string text) override
    {
        const std::lock_guard<std::mutex> lock(m_mtx);
        const auto found = m_clients.find(clientId);
        if (found == m_clients.end()) {
            ++m_unknown;
            m_output.add("?" + std::to_string(clientId), text);
            return;
        }

        Client &client = found->second;
        const bool isPiece = text.size() == PIECE_SIZE && text.back() == '\n';
        if (isPiece && client.pieces.size() < MAX_RECORD_BYTES) {
            // the line break is the sender's mark of "more follows", not a part of the record
            client.pieces.append(text, 0, PIECE_SIZE - 1);
            return;
        }
        if (client.pieces.empty()) {
            m_output.add(client.name, text);
            return;
        }
        client.pieces.append(text);
        m_output.add(client.name, client.pieces);
        client.pieces.clear();
    }

    /// Records whose last piece never came are written as far as they got.
    void writeUnfinished()
    {
        const std::lock_guard<std::mutex> lock(m_mtx);
        for (auto &[id, client] : m_clients) {
            if (!client.pieces.empty()) {
                m_output.add(client.name, client.pieces);
                client.pieces.clear();
            }
        }
    }

    void count(uint64_t &clients, uint64_t &unknown) const
    {
        const std::lock_guard<std::mutex> lock(m_mtx);
        clients = m_registered;
        unknown = m_unknown;
    }

    std::function<void(uint16_t, const std::string &)> m_listener;

private:
    struct Client {
        std::string name;
        /// The pieces of a record that came so far.
        std::string pieces;
    };

    Output &m_output;
    mutable std::mutex m_mtx;
    std::unordered_map<uint16_t, Client> m_clients;
    uint16_t m_nextId = 1;
    uint64_t m_registered = 0;
    uint64_t m_unknown = 0;
};

} // namespace

struct LogServer::Impl {
    Options options;
    std::string error;
    std::function<void(uint16_t, const std::string &)> listener;
    Output output;
    std::unique_ptr<Collector> collector;
    /// What the server counted until it was stopped.
    Stats stopped;
    mutable std::mutex mtx;
};

LogServer::LogServer(Options options)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->options = std::move(options);
}

LogServer::~LogServer()
{
    stop();
}

bool LogServer::run()
{
    if (m_impl->collector) {
        return true;
    }
    m_impl->error.clear();
    if (!m_impl->output.open(m_impl->options.file, m_impl->options.flushInterval)) {
        m_impl->error = "the file " + m_impl->options.file + " cannot be opened for writing";
        return false;
    }

    auto collector = std::make_unique<Collector>(m_impl->options.service, m_impl->output);
    collector->m_listener = m_impl->listener;
    collector->run();
    if (!collector->slot()) {
        collector.reset();
        m_impl->output.close();
        m_impl->error = "the service has no free place for one more server";
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    m_impl->collector = std::move(collector);
    return true;
}

void LogServer::stop()
{
    if (!m_impl->collector) {
        return;
    }
    m_impl->collector->stop();
    m_impl->collector->writeUnfinished();
    const Stats last = stats();
    {
        const std::lock_guard<std::mutex> lock(m_impl->mtx);
        m_impl->stopped = last;
        m_impl->collector.reset();
    }
    m_impl->output.close();
}

const std::string &LogServer::error() const
{
    return m_impl->error;
}

LogServer::Stats LogServer::stats() const
{
    const std::lock_guard<std::mutex> lock(m_impl->mtx);
    if (!m_impl->collector) {
        return m_impl->stopped;
    }
    Stats result;
    m_impl->collector->count(result.clients, result.recordsOfUnknownClients);
    m_impl->output.count(result.records, result.bytes);
    return result;
}

void LogServer::setClientListener(std::function<void(uint16_t, const std::string &)> listener)
{
    m_impl->listener = std::move(listener);
}

} // namespace psi::logger
