#include "eawr/platform/saved_games.hpp"

#include "save_repository.hpp"

#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/checkpoint/skirmish.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/build_identity.hpp"

#include <algorithm>

namespace eawr::platform {
namespace {
// The session API uses UTF-8; preserve every native path character at this seam.
std::string utf8_directory(const std::filesystem::path& directory) {
    const auto encoded = directory.generic_u8string();
    return std::string(encoded.begin(), encoded.end());
}
} // namespace

core::Result<std::vector<LiveSaveSlot>> list_saved_games(const std::filesystem::path& directory) {
    return save_detail::list(utf8_directory(directory));
}

core::Result<std::vector<std::string>> list_saved_game_names(const std::filesystem::path& directory) {
    return save_detail::list_names(utf8_directory(directory));
}

core::Result<sim::tactical::TacticalSetup> skirmish_save_setup(const std::span<const std::uint8_t> bytes) {
    using Result = core::Result<sim::tactical::TacticalSetup>;
    auto parsed = checkpoint::parse_checkpoint(bytes);
    if (!parsed) return Result::failure(parsed.error());
    const auto* section = parsed.value().find(checkpoint::SectionId::child_log);
    if (!section || !parsed.value().find(checkpoint::SectionId::tactical_host)) {
        core::Diagnostic error; error.code = "EAWR-SAVE-0101"; error.message = "This is not a skirmish battle save.";
        return Result::failure(std::move(error));
    }
    // Before anything the caller compares with the setup: a save of another version is refused for that, not for its data.
    if (auto version = checkpoint::check_skirmish_save_version(parsed.value()); !version) return Result::failure(version.error());
    auto child = checkpoint::decode_child_log(section->bytes);
    if (!child) return Result::failure(child.error());
    if (!child.value().log.setup.skirmish) {
        core::Diagnostic error; error.code = "EAWR-SAVE-0101"; error.message = "The save has no skirmish setup.";
        return Result::failure(std::move(error));
    }
    return Result::success(std::move(child.value().log.setup));
}

core::Result<void> write_battle_save(const std::filesystem::path& directory, const std::string_view name,
    const std::span<const std::uint8_t> checkpoint, const std::span<const std::uint8_t> hints, const bool overwrite,
    const std::span<const std::uint8_t> mod_list) {
    if (!save_detail::valid_name(name)) {
        core::Diagnostic error; error.code = "EAWR-SAVE-0101"; error.message = "Choose a valid save name and directory.";
        return core::Result<void>::failure(std::move(error));
    }
    auto parsed = checkpoint::parse_checkpoint(checkpoint);
    if (!parsed) return core::Result<void>::failure(parsed.error());
    auto& sections = parsed.value().sections;
    const auto hints_id = static_cast<std::uint16_t>(checkpoint::SectionId::presentation_hints);
    const auto build_id = static_cast<std::uint16_t>(checkpoint::SectionId::build_identity);
    std::erase_if(sections, [&](const checkpoint::Section& section) { return section.id == hints_id || section.id == build_id; });
    if (!hints.empty()) sections.push_back(checkpoint::Section{hints_id, 1, false, {hints.begin(), hints.end()}});
    const auto mods_id = static_cast<std::uint16_t>(checkpoint::SectionId::mod_list);
    std::erase_if(sections, [&](const checkpoint::Section& section) { return section.id == mods_id; });
    if (!mod_list.empty()) {
        // Sections are written in ascending order.
        const auto at = std::find_if(sections.begin(), sections.end(), [&](const checkpoint::Section& section) { return section.id > mods_id; });
        sections.insert(at, checkpoint::Section{mods_id, checkpoint::mod_list_section_version, false, {mod_list.begin(), mod_list.end()}});
    }
    sections.push_back(checkpoint::encode_build_identity(core::build_identity()));
    auto bytes = checkpoint::write_checkpoint(parsed.value());
    if (!bytes) return core::Result<void>::failure(bytes.error());
    return save_detail::write(utf8_directory(directory), name, bytes.value(), overwrite);
}

core::Result<void> delete_saved_game(const std::filesystem::path& directory, const std::string_view name) {
    return save_detail::erase(utf8_directory(directory), name);
}

bool valid_saved_game_name(const std::string_view name) noexcept { return save_detail::valid_name(name); }

} // namespace eawr::platform
