
#include "psi/logger/LoggerProxy.h"

#include "psi/logger/Wire.h"

namespace psi::logger {

LoggerProxy::LoggerProxy(const std::string &service)
    : LoggerClient(nullptr, service.empty() ? std::string(SERVICE_NAME) : service)
{
}

void LoggerProxy::add(uint16_t clientId, std::string_view record)
{
    const size_t needed = wire::LENGTH_BYTES + record.size();
    if (needed <= wire::RECORDS_DATA_MAX) {
        if (m_block.size() + needed > wire::RECORDS_DATA_MAX) {
            send(clientId);
        }
        wire::appendRecord(m_block, record);
        return;
    }

    // Bigger than a call: in pieces, after the records taken before it.
    send(clientId);
    const auto total = static_cast<uint32_t>(record.size());
    for (size_t at = 0; at < record.size(); at += wire::PIECE_DATA_MAX) {
        piece(clientId, m_number++, total, std::string(record.substr(at, wire::PIECE_DATA_MAX)));
    }
}

void LoggerProxy::send(uint16_t clientId)
{
    if (m_block.empty()) {
        return;
    }
    records(clientId, m_number++, m_block);
    m_block.clear();
}

} // namespace psi::logger
