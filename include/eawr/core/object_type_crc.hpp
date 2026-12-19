#pragma once

#include <cstdint>
#include <string_view>

namespace eawr::core {

// The same case-insensitive object key at data load and tactical content admission.
[[nodiscard]] inline std::uint32_t object_type_crc(const std::string_view logical_name) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char raw : logical_name) {
        const std::uint8_t byte = raw >= 'a' && raw <= 'z' ? static_cast<std::uint8_t>(raw - ('a' - 'A')) : raw;
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    return ~crc;
}

} // namespace eawr::core
