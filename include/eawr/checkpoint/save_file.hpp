#pragma once

#include "eawr/checkpoint/checkpoint.hpp"

namespace eawr::checkpoint {

// Disk publication may wrap a canonical checkpoint in a level-1 zlib stream. The lobby transfers this file unchanged.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> write_save_file(const Checkpoint&);
[[nodiscard]] bool compressed_save_file(std::span<const std::uint8_t>) noexcept;
[[nodiscard]] core::Result<std::vector<std::uint8_t>> expand_save_file(std::span<const std::uint8_t>, std::string_view path);

} // namespace eawr::checkpoint
