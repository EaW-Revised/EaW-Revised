#pragma once
// What EAWR.exe carries so that the game knows, before it starts it, that this file can be the helper of this very build.
#include "../godot/ui/bink_protocol.hpp" // include-guard: keep (the version in the record)
#include "helper_protocol.hpp" // include-guard: keep (the versions in the record)
#include "role_switch.hpp" // include-guard: keep (one header for both sides of a start)

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace eawr::presentation::shader_runtime::helper {
inline constexpr std::uint32_t role_version = 2U; // role_number says the same; 1 had no film player
struct RoleRecord {
    std::array<char, 24> mark{'E', 'A', 'W', 'R', '-', 'H', 'E', 'L', 'P', 'E', 'R', '-', 'R', 'O', 'L', 'E'};
    std::uint32_t role{role_version}, exchange{exchange_version}, checks{stage_check_version}, films{godot_backend::bink_exchange_version}, build_size{};
    std::array<char, 96> build{};
};
static_assert(sizeof(RoleRecord) == 140U);
// `build`: the whole identity of the build (cmake/EawrBuildIdentity.cmake): its label, the commit and what follows. The label alone would
// let two builds of one version pass as each other.
[[nodiscard]] constexpr RoleRecord role_record(const std::string_view build) {
    RoleRecord record;
    record.build_size = static_cast<std::uint32_t>(build.size());
    for (std::size_t index = 0U; index < build.size() && index < record.build.size(); ++index) record.build[index] = build[index];
    return record;
}
// Whether the bytes of a program hold the record of this build: the same role, exchanges and checks as this side has.
[[nodiscard]] inline bool offers_role(const std::span<const std::byte> program, const std::string_view build) {
    const auto record = role_record(build);
    std::array<std::byte, sizeof(record)> wanted{};
    std::memcpy(wanted.data(), &record, sizeof(record));
    return !build.empty() && build.size() <= record.build.size() && std::search(program.begin(), program.end(), wanted.begin(), wanted.end()) != program.end();
}
} // namespace eawr::presentation::shader_runtime::helper
