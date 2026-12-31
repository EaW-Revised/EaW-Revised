#pragma once

#include "eawr/sim/math/fixed.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace eawr::campaign {

inline constexpr auto auto_resolve_one = sim::math::Fixed::from_raw(sim::math::Fixed::scale);

struct AutoResolveWeapon {
    friend bool operator==(const AutoResolveWeapon&, const AutoResolveWeapon&) = default;
    std::uint32_t damage_type{};
    std::vector<std::uint32_t> targets; // category indices, empty means unrestricted
    sim::math::Fixed range{}, dps{};
    bool shield_only{}, ignores_shields{};
    std::uint64_t exclusions{};
    sim::math::Fixed shots{}, ready_frames{}, travel_frames{}, first_damage{};
    bool diminishing{};
    std::vector<sim::math::Fixed> repeat_factor;
    std::vector<sim::math::Fixed> hit_share; // by category, missing entries default to one
};

struct AutoResolveCraft {
    friend bool operator==(const AutoResolveCraft&, const AutoResolveCraft&) = default;
    std::uint32_t type{}; // index in AutoResolveProfiles::types
    std::uint32_t starting{}, reserve{};
    sim::math::Fixed release_seconds{};
};

struct AutoResolveBonus {
    friend bool operator==(const AutoResolveBonus&, const AutoResolveBonus&) = default;
    std::vector<std::uint32_t> recipients; // resolved profile indices
    std::uint32_t stacking_category{}, faction{};
    bool self{};
    std::array<sim::math::Fixed, 7> percentages{};
    bool player_wide{}, enabled{true};
    std::vector<std::pair<std::uint32_t, bool>> player_overrides;
};

struct AutoResolveProfile {
    friend bool operator==(const AutoResolveProfile&, const AutoResolveProfile&) = default;
    std::string type;
    std::uint32_t category{}, armour_type{}, shield_type{};
    std::uint64_t role_mask{};
    std::vector<AutoResolveWeapon> weapons;
    struct Mount {
        sim::math::Fixed shots{}, bearing_shots{};
        friend bool operator==(const Mount&, const Mount&) = default;
    };
    std::vector<Mount> mounts;
    sim::math::Fixed first_factor{auto_resolve_one};
    std::uint64_t repeat_mask{};
    std::map<std::pair<std::uint32_t, std::uint64_t>, sim::math::Fixed> mixed_repeat;
    sim::math::Fixed hull{}, shields{}, recharge{}, range{}, speed{}; // recharge per pulse, speed per second
    // A ship's hangar, or the companies a land building spawns; the complement at tech level 0.
    std::vector<AutoResolveCraft> craft;
    // The complement by the carrier owner's tech level, as a campaign battle picks it: tier_craft[min(tech, 5)] stands
    // in for `craft`. All six are empty for a type that carries none.
    std::array<std::vector<AutoResolveCraft>, 6> tier_craft;
    std::vector<AutoResolveBonus> bonuses;
    // A land company's soldiers and vehicles: the values above are their sum, and damage kills them one by one. One for
    // every other type, a space squadron included.
    std::uint32_t members{1};
    bool hero{}, station{}, transport{}, immune{}, superweapon{}, counters_superweapon{};
    sim::math::Fixed attack{auto_resolve_one}, durability{auto_resolve_one};
    sim::math::Fixed build_cost{}, combat_power{};
    bool fallback{};
    std::string fallback_reason;
};

inline bool auto_resolve_matches(const AutoResolveWeapon& w, std::uint32_t category, std::uint64_t roles) {
    return !(w.exclusions & roles) && (w.targets.empty()
        || std::find(w.targets.begin(), w.targets.end(), category) != w.targets.end());
}

inline sim::math::Fixed auto_resolve_repeat(const AutoResolveProfile& source, const AutoResolveWeapon& w,
    const AutoResolveProfile& target) {
    if (w.diminishing && source.repeat_mask) {
        const auto it = source.mixed_repeat.find({target.category, target.role_mask & source.repeat_mask});
        if (it != source.mixed_repeat.end()) return it->second;
    }
    return target.category < w.repeat_factor.size() ? w.repeat_factor[target.category] : auto_resolve_one;
}

struct AutoResolveProfiles {
    friend bool operator==(const AutoResolveProfiles&, const AutoResolveProfiles&) = default;
    std::vector<AutoResolveProfile> types;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> player_factions; // player id and faction CRC
    // Names behind the indices, in index order. A category index is a position in `categories`, the data's category
    // enum; categories.size() means a type with none.
    std::vector<std::string> categories, damage_types, armour_types;
    sim::math::Fixed recharge_seconds{}; // the shield recharge interval `recharge` belongs to
    // Whether these are the profiles of land battles. Their type indices are their own, never those of the space profiles.
    bool land{};
    // By category, the target half width the hit shares were reckoned against.
    std::vector<sim::math::Fixed> half_widths;
    // [damage_type][armour_type or shield_type], absent cells default to one.
    std::vector<std::vector<sim::math::Fixed>> armour, shields;
};

struct AutoResolveDifficulty {
    struct Side {
        sim::math::Fixed health{auto_resolve_one}, shield{auto_resolve_one}, damage{auto_resolve_one};
    };
    std::array<Side, 2> sides{};
    bool enabled{true};
};

} // namespace eawr::campaign
