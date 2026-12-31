#pragma once

#include "render_profile.hpp"
#include "eawr/presentation/godot/device_budget.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

// #13663: what a battle will need on the graphics card, added up before the first texture of a ship is made; the sky, the
// background and the ground of a land map are on the card by then. Plain arithmetic, no engine.
// Its log line and report entry are always there. What follows from it (plan_battle_memory) is off by default.
namespace eawr::presentation::godot_backend {

// The files behind the ships, stations and other objects a battle starts with, each counted once.
struct BattleFiles final {
    std::size_t textures{}, models{};
    std::uint64_t texture_bytes{}; // as the card holds them
    std::uint64_t model_bytes{};   // as the card holds them
};

// A DDS file holds its picture and its smaller copies as the card takes them. Any other file is taken for three bytes per
// pixel without smaller copies: the card gets four bytes per pixel, and the copies add a third.
[[nodiscard]] constexpr std::uint64_t texture_card_bytes(const std::string_view path, const std::uint64_t file_bytes) noexcept {
    const auto end = path.size() >= 4 ? path.substr(path.size() - 4) : std::string_view{};
    const bool dds = end.size() == 4 && end[0] == '.' && (end[1] | 0x20) == 'd' && (end[2] | 0x20) == 'd' && (end[3] | 0x20) == 's';
    return dds ? file_bytes : file_bytes / 9 * 16;
}

// A model that is not read yet, for what is mounted on a ship: a quarter of its file. A file spends at least 128 bytes on a
// vertex and the card at most 60, and the file also holds what is never drawn (collision, shadow and damage meshes). Measured
// over all models of a battle: a fifth with a large mod, a quarter with the game's own. The ships' own models are read by then
// and count with their vertices and indices.
[[nodiscard]] constexpr std::uint64_t unread_model_card_bytes(const std::uint64_t file_bytes) noexcept { return file_bytes / 4; }

// The models that are only mounted on ships join the count last: one that is also a ship of its own is counted there already.
[[nodiscard]] inline BattleFiles with_mounted_models(BattleFiles files, const std::set<std::string>& read,
    const std::map<std::string, std::uint64_t>& mounted) {
    for (const auto& [model, bytes] : mounted) {
        if (bytes == 0 || read.contains(model)) continue;
        ++files.models;
        files.model_bytes += unread_model_card_bytes(bytes);
    }
    return files;
}

// The size a 3D view is drawn at, before it is brought to the size of the screen.
struct BattlePicture final {
    std::uint64_t width{}, height{};
    [[nodiscard]] constexpr std::uint64_t pixels() const noexcept { return width * height; }
};
[[nodiscard]] constexpr BattlePicture battle_picture(const RenderSettings& settings, const std::uint32_t width,
    const std::uint32_t height) noexcept {
    const auto twice_scale = static_cast<std::uint64_t>(settings.supersampling * 2.0F);
    return {(width * twice_scale + 1) / 2, (height * twice_scale + 1) / 2};
}

// The picture targets of one 3D view. aa_target_bytes() in render_profile.hpp is not this figure: the limit on anti-aliasing is
// set for that one, and the owner keeps the limit as it is. This one is for adding up what is really needed. Per pixel drawn: 16
// bytes for every sample (8 of colour, 5 of depth and stencil padded to 8), 16 for smoothing, and 32 for the picture itself, less
// 8 per pixel of the screen. The sum is measured, within 2 % at 1920x1080 and 2560x1600 without anti-aliasing, with High, with
// Medium at 1.5 times and with High at twice the resolution.
[[nodiscard]] constexpr std::uint64_t battle_target_bytes(const RenderSettings& settings, const std::uint32_t width,
    const std::uint32_t height) noexcept {
    return battle_picture(settings, width, height).pixels() * (32U + 16U * settings.msaa_samples + (settings.smaa ? 16U : 0U))
        - std::uint64_t{width} * height * 8U;
}

// The engine's lists of lights for one 3D view: 11,520 bytes for every square of 32 by 32 pixels drawn (512 lights and decals of
// each of five kinds, the engine's own limit).
[[nodiscard]] constexpr std::uint64_t battle_light_list_bytes(const BattlePicture& picture) noexcept {
    return (picture.width + 31U) / 32U * ((picture.height + 31U) / 32U) * 11520U;
}

// What the engine makes for a battle besides the picture targets and the files.
struct BattleEngineParts final {
    RenderSettings settings{};
    std::uint32_t width{}, height{};
    std::uint32_t shadow_atlas{}; // its edge; 0: no shadows
    bool screen_copy{};           // heat effects and water read the picture drawn so far
    std::uint32_t mirror_edge{};  // of the mirror picture of water; 0: none
    bool ground{};                // a land battle
};

// A land battle uploads its ground just before the count, and the engine still holds that upload memory at the first picture.
// Measured on Naboo and Kamino: up to 11 MiB more than battle_growth_bytes and the other parts count.
inline constexpr std::uint64_t battle_ground_bytes = std::uint64_t{16} << 20U;

// Measured, not computed: 16 bytes per pixel drawn for the copy of the picture with its smaller copies, and 64 bytes per pixel of
// the mirror picture (17 MB at 512, docs/behaviour/land-water-draw.md).
[[nodiscard]] constexpr std::uint64_t battle_engine_bytes(const BattleEngineParts& parts) noexcept {
    const auto picture = battle_picture(parts.settings, parts.width, parts.height);
    auto bytes = battle_light_list_bytes(picture);
    if (parts.screen_copy) bytes += picture.pixels() * 16U;
    bytes += std::uint64_t{parts.mirror_edge} * parts.mirror_edge * 64U;
    if (parts.ground) bytes += battle_ground_bytes;
    return bytes + std::uint64_t{parts.shadow_atlas} * parts.shadow_atlas * 2U;
}

// What still grows while a battle loads and runs: the engine's upload memory, which grows with what is uploaded up to its limit of
// 128 MiB, and what nothing above counts (textures of effects and of what is mounted on ships, the shells of shields and charging
// weapons). Measured: about 5 MiB in a battle with 50 MiB of files, 40 to 85 with 900.
[[nodiscard]] constexpr std::uint64_t battle_growth_bytes(const BattleFiles& files) noexcept {
    constexpr std::uint64_t mib = std::uint64_t{1} << 20U;
    const auto grown = 16U * mib + (files.texture_bytes + files.model_bytes) / 16U;
    return grown < 128U * mib ? grown : 128U * mib;
}

// The picture targets, light lists and shadow map of a battle stay with the engine when it ends, and the next battle draws into
// them again. Known from the first picture of a battle on, and only as long as the main view has not changed since: with a resize
// or another anti-aliasing (`changes` counts them) the engine frees them.
struct KeptBattlePicture final {
    std::uint64_t bytes{}, changes{};
    [[nodiscard]] constexpr std::uint64_t reusable(const std::uint64_t changes_now) const noexcept {
        return changes_now == changes ? bytes : 0;
    }
};

struct BattleMemoryNeed final {
    std::uint64_t card_bytes{};     // what the driver offers this process; 0 when it does not say
    std::uint64_t in_use_bytes{};   // on the card already: interface, menu, galaxy map, the ground of a land map
    std::uint64_t reused_bytes{};   // of that, what the battle before has left and this one draws into again
    std::uint64_t target_bytes{};
    std::uint64_t engine_bytes{};   // battle_engine_bytes and battle_growth_bytes
    BattleFiles files;

    [[nodiscard]] constexpr std::uint64_t total() const noexcept {
        return in_use_bytes - (reused_bytes < in_use_bytes ? reused_bytes : in_use_bytes) + target_bytes + engine_bytes + files.texture_bytes + files.model_bytes;
    }
};

// --eawr-battle-memory-estimate: the files count as this many percent of what they are, to see what a wrong estimate does.
[[nodiscard]] inline std::uint64_t& battle_estimate_percent() noexcept {
    static std::uint64_t percent{100};
    return percent;
}

[[nodiscard]] inline std::string battle_memory_line(const BattleMemoryNeed& need) {
    const auto mib = [](const std::uint64_t bytes) { return std::to_string((bytes + (1U << 19U)) >> 20U); };
    return "EAWR battle memory, expected (MiB): card=" + (need.card_bytes ? mib(need.card_bytes) : std::string{"unknown"})
        + " in_use=" + mib(need.in_use_bytes) + " reused=" + mib(need.reused_bytes) + " targets=" + mib(need.target_bytes)
        + " engine=" + mib(need.engine_bytes)
        + " textures=" + mib(need.files.texture_bytes) + " (" + std::to_string(need.files.textures) + " files)"
        + " meshes=" + mib(need.files.model_bytes) + " (" + std::to_string(need.files.models) + " files)"
        + " total=" + mib(need.total());
}

// The rule for cards with little memory (#13663): less detail is chosen before the battle loads, and nothing is made smaller
// while it runs. Anti-aliasing has no part in it. Main memory can be allowed to hold a part, but is not by default: on a card
// with 2 GB about 65 MiB too much made every frame take three times as long.
struct BattleMemoryPlan final {
    std::uint64_t overflow_bytes{}; // how much of what the battle needs may lie in main memory
    std::uint32_t texture_drop{};   // levels every texture of the battle is made smaller by
    bool fits_card{true};           // the card holds everything, or says nothing about itself
    std::uint64_t needed_bytes{};   // with the detail that was chosen
};

// --eawr-battle-memory-overflow: the most that may lie in main memory, for a run that asks for a size of its own.
[[nodiscard]] inline std::optional<std::uint64_t>& battle_overflow_switch() noexcept {
    static std::optional<std::uint64_t> bytes;
    return bytes;
}

// The most that may lie in main memory: the switch decides if it was given, otherwise the player's option (#13761), which is
// off by default. 512 MiB is our own choice.
[[nodiscard]] constexpr std::uint64_t battle_overflow_limit(const std::optional<std::uint64_t>& by_switch, const bool option) noexcept {
    return by_switch ? *by_switch : option ? std::uint64_t{512} << 20U : 0;
}

// Of that, no more than a quarter of the main memory that is free above 2 GiB, for PCs with little of it (our own choice).
// Nothing when unknown.
[[nodiscard]] constexpr std::uint64_t battle_overflow_bytes(const std::uint64_t limit, const std::uint64_t free_main_memory) noexcept {
    constexpr std::uint64_t kept = std::uint64_t{2} << 30U;
    if (free_main_memory <= kept) return 0;
    const auto quarter = (free_main_memory - kept) / 4;
    return quarter < limit ? quarter : limit;
}

// Two levels leave a sixteenth of a texture. A third would free less than a twentieth of what the textures took.
inline constexpr std::uint32_t battle_most_levels = 2;

[[nodiscard]] constexpr BattleMemoryPlan plan_battle_memory(const BattleMemoryNeed& need, const std::uint64_t overflow_bytes) noexcept {
    BattleMemoryPlan plan{.overflow_bytes = overflow_bytes, .needed_bytes = need.total()};
    const auto card = usable_device_budget_bytes(need.card_bytes);
    if (need.card_bytes == 0 || need.total() <= card) return plan;
    plan.fits_card = false;
    while (plan.needed_bytes > card + overflow_bytes && plan.texture_drop < battle_most_levels) {
        ++plan.texture_drop;
        plan.needed_bytes = need.total() - need.files.texture_bytes + (need.files.texture_bytes >> (2U * plan.texture_drop));
    }
    return plan;
}

[[nodiscard]] inline std::string battle_memory_line(const BattleMemoryPlan& plan, const BattleMemoryNeed& need) {
    const auto mib = [](const std::uint64_t bytes) { return std::to_string((bytes + (1U << 19U)) >> 20U); };
    std::string why = "everything fits on the card";
    if (plan.texture_drop != 0) why = "too much for the card with full detail";
    else if (!plan.fits_card) why = "a part may lie in main memory";
    if (need.card_bytes == 0) why = "the card does not say how much it has";
    return "EAWR battle memory, chosen (MiB): card=" + (need.card_bytes ? mib(usable_device_budget_bytes(need.card_bytes)) : std::string{"unknown"})
        + " needed=" + mib(need.total()) + " main_memory_allowed=" + mib(plan.overflow_bytes) + " levels_less="
        + std::to_string(plan.texture_drop) + " needed_then=" + mib(plan.needed_bytes) + " (" + why + ")";
}

} // namespace eawr::presentation::godot_backend
