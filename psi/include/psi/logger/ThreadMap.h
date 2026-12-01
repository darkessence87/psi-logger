#pragma once

#include <cstddef>
#include <string_view>

namespace psi::logger {

/**
 * @brief Maps OS threads to short sequential display names.
 *
 * Assigns a short zero-padded sequential identifier (e.g. `"0001"`) to each
 * thread the first time it asks for its name.  The name is cached in
 * thread-local storage, so every later lookup is O(1), lock-free and
 * allocation-free.  Numbering is process-wide: a thread has the same name
 * regardless of which `ThreadMap` instance is asked.
 */
class ThreadMap
{
public:
    /// @brief Minimum number of digits in a generated name (shorter numbers are zero-padded).
    static constexpr size_t NAME_WIDTH = 4;

    /**
     * @brief Return the display name for the calling thread.
     *
     * If the thread is seen for the first time it is assigned the next
     * available name.  The returned view stays valid for the lifetime of
     * the calling thread.
     *
     * @return Short thread label (e.g. `"0001"`).
     */
    std::string_view currentThreadName() const;
};

} // namespace psi::logger
