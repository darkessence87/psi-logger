#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "psi/shared/ipc/Limits.h"

/// How records travel in the calls of the logger service (see Logger.psi).
namespace psi::logger::wire {

/// In front of every record of a records() call: its length, the lowest byte first.
inline constexpr size_t LENGTH_BYTES = 4;

/// What the other arguments of a call leave for its data: a number takes its own size, a
/// string 8 bytes and its characters.
inline constexpr size_t RECORDS_DATA_MAX = ipc::limits::MAX_CALL_ARGS - sizeof(uint16_t) - sizeof(uint32_t) - 8u;
inline constexpr size_t PIECE_DATA_MAX = ipc::limits::MAX_CALL_ARGS - sizeof(uint16_t) - 2u * sizeof(uint32_t) - 8u;
static_assert(ipc::limits::MAX_CALL_ARGS >= 64);

inline void appendRecord(std::string &data, std::string_view record)
{
    const auto length = static_cast<uint32_t>(record.size());
    for (unsigned shift = 0; shift < 32; shift += 8) {
        data.push_back(static_cast<char>((length >> shift) & 0xffu));
    }
    data.append(record);
}

/// @return false if no whole record starts at @p at; otherwise the record, and @p at is behind it.
inline bool nextRecord(std::string_view data, size_t &at, std::string_view &record)
{
    if (data.size() - at < LENGTH_BYTES) {
        return false;
    }
    uint32_t length = 0;
    for (unsigned i = 0; i < LENGTH_BYTES; ++i) {
        length |= static_cast<uint32_t>(static_cast<unsigned char>(data[at + i])) << (8u * i);
    }
    if (data.size() - at - LENGTH_BYTES < length) {
        return false;
    }
    record = data.substr(at + LENGTH_BYTES, length);
    at += LENGTH_BYTES + length;
    return true;
}

} // namespace psi::logger::wire
