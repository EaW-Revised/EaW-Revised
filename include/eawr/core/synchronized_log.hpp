#pragma once

#include <mutex>
#include <ostream>
#include <string_view>

namespace eawr::core {

// A complete diagnostic is emitted under one shared lock, including its newline.
inline void write_synchronized(std::ostream& stream, std::string_view text) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

} // namespace eawr::core
