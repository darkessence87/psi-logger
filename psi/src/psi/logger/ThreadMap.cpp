#include "psi/logger/ThreadMap.h"

#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>

namespace psi::logger {

namespace {

std::atomic<uint32_t> g_lastThreadId {0};

/// @brief Trivially destructible storage, so the thread_local needs no destructor.
struct ThreadName {
    char data[16];
    uint8_t len;
};

void makeThreadName(ThreadName &name)
{
    const uint32_t id = ++g_lastThreadId;

    char digits[10];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
    const auto [end, ec] = std::to_chars(digits, digits + sizeof(digits), id);
    const auto len = static_cast<size_t>(end - digits);
    const size_t pad = len < ThreadMap::NAME_WIDTH ? ThreadMap::NAME_WIDTH - len : 0;

    std::memset(name.data, '0', pad);
    std::memcpy(name.data + pad, digits, len);
#pragma clang diagnostic pop
    name.len = static_cast<uint8_t>(pad + len);
}

} // namespace

std::string_view ThreadMap::currentThreadName() const
{
    thread_local ThreadName t_name {};
    if (t_name.len == 0) {
        makeThreadName(t_name);
    }
    return {t_name.data, t_name.len};
}

} // namespace psi::logger
