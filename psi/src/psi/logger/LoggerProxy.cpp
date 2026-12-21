
#include "psi/logger/LoggerProxy.h"

#include "psi/logger/Wire.h"

#include <type_traits>

namespace psi::logger {

std::string LoggerProxy::defaultService()
{
    std::string name = SERVICE_NAME;
    if constexpr (std::is_same_v<ipc::IPCConfig, ipc::IPCConfig_32K>) {
        name += "-32k";
    } else if constexpr (std::is_same_v<ipc::IPCConfig, ipc::IPCConfig_1M>) {
        name += "-1m";
    } else if constexpr (!std::is_same_v<ipc::IPCConfig, ipc::IPCConfig_Default>) {
        // a configuration of the program's own: told apart by its number
        static constexpr char HEX[] = "0123456789abcdef";
        name += '-';
        for (uint64_t id = ipc::detail::configId(); id; id >>= 4) {
            name += HEX[id & 0xfu];
        }
    }
    return name;
}

LoggerProxy::LoggerProxy(const std::string &service)
    : LoggerClient(nullptr, service.empty() ? defaultService() : service)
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
