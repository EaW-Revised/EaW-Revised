#pragma once

#include "eawr/sim/galactic/fleet_intelligence.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// GHUD-S97: a whole stack carries its count; an ordinary member carries one
// and leaves the authored remainder. This never changes fleet membership.
inline std::pair<std::size_t, std::size_t> fleet_drag_counts(const std::size_t count,
    const bool single_member, const bool should_ghost) {
    const auto carried = single_member ? std::min(count, std::size_t{1}) : count;
    return {carried, should_ghost ? count - carried : 0};
}

// WGUI-166: one cell of the stack icon's hover encyclopedia, one per unit type
// with its count. A count-only group has no type: its cell is the unknown-unit picture (GHUD-S104)
// with the count and never names the units (WGUI-73/74).
struct FleetStackEntry final {
    std::optional<sim::galactic::TypeId> type;
    std::size_t count{};
    // GHUD-S102: the type's first listed unit skips space combat, so its popup cell carries the stealth mark.
    bool stealth{};
    // GHUD-S104: the unknown unit's number at this planet and the look its type leaves behind.
    std::optional<std::uint32_t> unknown{};
    sim::galactic::UnknownUnitLook look{};
    friend bool operator==(const FleetStackEntry&, const FleetStackEntry&) = default;
};

// GHUD-S104: the picture of a unit whose type the observer may not know. The original names both files itself; a type
// that authors no icon shows the missing-icon picture here too.
[[nodiscard]] inline std::string_view unknown_unit_art(const sim::galactic::UnknownUnitLook& look) noexcept {
    return look.no_icon ? "i_button_temporary.tga" : "i_button_unknown.tga";
}

// The population badge of a hover card: the total of the listed units, 0 for no badge. `population` answers the
// per-unit value of a named type, or nothing when it has no art row (then the total is unknown). Unknown units count
// too: the original shows the total of a fleet or ground force whose contents are hidden (GHUD-S104, owner 2026-12-22).
using StackPopulation = std::function<std::optional<std::int64_t>(sim::galactic::TypeId)>;
[[nodiscard]] inline std::int64_t stack_population(const std::span<const FleetStackEntry> contents,
    const StackPopulation& population) {
    std::int64_t total = 0;
    for (const auto& entry : contents) {
        const auto unit = entry.type ? population(*entry.type)
            : entry.unknown ? std::optional<std::int64_t>{entry.look.population} : std::nullopt;
        if (!unit) return 0;
        total += std::max<std::int64_t>(0, *unit) * static_cast<std::int64_t>(entry.count);
    }
    return total;
}

// GHUD-S65 / GHUDL-16: the planet's per-fleet presence icons. Each of the three
// orbit icons (left, centre, right) is one stack ellipse chosen by ship count
// with the fleet's best ship inside it.
struct FleetStackIcon final {
    std::uint8_t icon{};                // 0 left, 1 centre, 2 right
    sim::galactic::PlayerId owner{};
    std::optional<sim::galactic::FleetId> fleet; // first fleet of the icon, for drag/merge
    std::size_t count{};
    std::size_t texture{};              // index into the authored stack textures
    std::optional<sim::galactic::TypeId> best;
    bool local{};
    bool stealth{};                     // WGUI-92: every fleet of the icon is all-stealth
    std::vector<FleetStackEntry> contents; // WGUI-166 hover encyclopedia cells
    // #10014: the fleets the icon stands for, in card order, only those the observer card names (a count-only card names none).
    // Read by the debug ID viewer; nothing else uses it. Filled only when fleet_stack_icons is asked to collect it (the hover popup, viewer
    // on), so the cached planet icons keep it empty and an icon rebuild never depends on a fleet id.
    std::vector<sim::galactic::FleetId> fleets;
    friend bool operator==(const FleetStackIcon&, const FleetStackIcon&) = default;
};

// WGUI-166: the hover encyclopedia lists every fleet of the icon's orbit
// slots, also where the icon itself shows only the first fleet. Typed groups
// of the same type merge across fleets in first-seen order, and so do unknown
// units of one number (GHUD-S104).
inline void add_stack_contents(std::vector<FleetStackEntry>& contents, const sim::galactic::ObservedFleet& card) {
    for (const auto& group : card.groups) {
        if (group.count == 0) continue;
        const auto same = group.type || group.unknown ? std::find_if(contents.begin(), contents.end(),
            [&](const FleetStackEntry& entry) { return entry.type == group.type && entry.unknown == group.unknown; }) : contents.end();
        if (same != contents.end()) same->count += group.count;
        else contents.push_back({group.type, group.count, group.type.has_value() && group.stealth, group.unknown, group.look});
    }
}

// WGUI-92: debug build resets the ships-per-stack constant to 5; the authored
// ships-per-stack tag is never read (foc-ignores in the tag registry), so a mod
// cannot change it either.
inline constexpr std::size_t ships_per_stack = 5;

// WGUI-92: ceiling of count / ships per stack, capped at the last texture.
[[nodiscard]] constexpr std::size_t stack_texture_index(const std::size_t count, const std::size_t textures) noexcept {
    if (textures == 0) return 0;
    return std::min((count + ships_per_stack - 1) / ships_per_stack, textures - 1);
}

// Per-type Max tactical health from the authored object; absent when unknown.
using StackHealth = std::function<std::optional<float>(sim::galactic::TypeId)>;

// GHUD-S76: binary32's integer order key preserves every finite authored
// health comparison, including negative values and equal signed zeroes.
// Only this presentation adapter handles floating point; the observer
// projection receives the integer key with no new numeric range bound.
[[nodiscard]] inline std::optional<std::uint32_t> stack_health_rank(const std::optional<float> value) {
    if (!value || !std::isfinite(*value)) return std::nullopt;
    const auto bits = *value == 0.0F ? std::uint32_t{0} : std::bit_cast<std::uint32_t>(*value);
    return (bits & 0x80000000U) ? ~bits : (bits ^ 0x80000000U);
}

// The "bring heroes to front" bit (the debug build's best-ship helper, GHUDL-16): with it set, the lowest
// Ranking_In_Category among hero types wins the image, the first group on a tie (strict less-than), and the health
// winner is only the fallback when the fleet holds no hero. `rank` returns the ranking of a type that is a named hero,
// or a generic hero with an icon, and nothing for any other type (#6122). A named hero carried inside another ship
// is not a group of its own: the observer card publishes it as `overview_hero_type` (#6745, the original's helper
// asks every ship whether it holds a named hero), and a foreign fleet's card is ranked the same way (the original
// has no owner branch in the helper).
using StackHeroRank = std::function<std::optional<std::int64_t>(sim::galactic::TypeId)>;
struct StackHeroPreference final {
    bool prefer{};
    StackHeroRank rank;
};

// The lowest-ranked hero type among the visible groups, the first group on a tie; nothing when the hero preference
// is off or no group is a hero.
[[nodiscard]] inline std::optional<sim::galactic::TypeId> ranked_group_hero(
    std::span<const sim::galactic::ObservedFleetGroup* const> groups, const StackHeroPreference& hero) {
    std::optional<sim::galactic::TypeId> hero_type;
    if (!hero.prefer || !hero.rank) return hero_type;
    std::int64_t lowest{};
    for (const auto* group : groups) {
        if (!group || !group->type) continue;
        const auto rank = hero.rank(*group->type);
        if (rank && (!hero_type || *rank < lowest)) { hero_type = group->type; lowest = *rank; }
    }
    return hero_type;
}

// GHUDL-16 best ship: the greatest max tactical health among the visible groups
// (debug build best-ship helper with the hero-category filter clear). Unknown
// health everywhere falls back to the observer's first typed group (GHUD-R11).
// With the hero preference set, the ranked hero comes first (see StackHeroPreference).
// Anonymous count-only groups carry no type, so nothing is chosen for them.
[[nodiscard]] inline std::optional<sim::galactic::TypeId> best_stack_ship(
    std::span<const sim::galactic::ObservedFleetGroup* const> groups, const StackHealth& health,
    const StackHeroPreference& hero = {}) {
    if (const auto hero_type = ranked_group_hero(groups, hero)) return hero_type;
    std::optional<sim::galactic::TypeId> best, first;
    float greatest = 0.0F;
    bool measured = false;
    for (const auto* group : groups) {
        if (!group || !group->type) continue;
        if (!first) first = group->type;
        const auto value = health ? health(*group->type) : std::nullopt;
        if (!value) continue;
        if (!measured || *value > greatest) { greatest = *value; best = group->type; measured = true; }
    }
    return measured ? best : first;
}

namespace detail {
struct StackAccumulator final {
    bool used{};
    sim::galactic::PlayerId owner{};
    std::optional<sim::galactic::FleetId> fleet;
    std::size_t count{};
    bool local{};
    bool stealth{true};
    std::vector<const sim::galactic::ObservedFleetGroup*> groups;
    std::vector<FleetStackEntry> contents;
    std::vector<sim::galactic::FleetId> fleets; // #10014
    std::optional<sim::galactic::TypeId> overview_type;
    std::optional<sim::galactic::TypeId> overview_hero; // lowest-ranked hero among the merged cards (#6745)
};
} // namespace detail

// The distinct non-local owners that have a card at one planet, ascending. Two or more split the foreign side of the
// planet's stack icons into one icon per owner (see fleet_stack_icons); foreign_sides_split is the same test for the HUD's
// drag mapping.
[[nodiscard]] inline std::vector<sim::galactic::PlayerId> foreign_card_owners(
    std::span<const sim::galactic::ObservedFleet* const> cards) {
    std::vector<sim::galactic::PlayerId> owners;
    for (const auto* card : cards) if (card && !card->local) owners.push_back(card->owner);
    std::sort(owners.begin(), owners.end());
    owners.erase(std::unique(owners.begin(), owners.end()), owners.end());
    return owners;
}

// Whether foreign_card_owners would name two or more owners, without building the list: the HUD asks this for every planet
// with cards on each rebuild (#8832).
[[nodiscard]] inline bool foreign_sides_split(const std::span<const sim::galactic::ObservedFleet* const> cards) {
    const sim::galactic::ObservedFleet* first{};
    for (const auto* card : cards) {
        if (!card || card->local) continue;
        if (!first) first = card;
        else if (card->owner != first->owner) return true;
    }
    return false;
}

// #3072: the local orbit slots whose fleets a drag from stack icon `icon` carries. `mixed`: another owner is present
// (the right icon gathers local slots 0 and 2, the centre is slot 1); `split_foreign`: two or more other owners have
// cards, so the centre icon holds every local slot and the left and right icons are foreign (nothing to drag).
// Without another owner icon s is slot s.
[[nodiscard]] inline std::vector<std::uint8_t> stack_icon_local_slots(
    const bool mixed, const bool split_foreign, const std::uint8_t icon) {
    if (split_foreign) return icon == 1 ? std::vector<std::uint8_t>{0, 1, 2} : std::vector<std::uint8_t>{};
    if (!mixed) return icon <= 2 ? std::vector<std::uint8_t>{icon} : std::vector<std::uint8_t>{};
    if (icon == 1) return {1};
    if (icon == 2) return {0, 2};
    return {};
}

// WGUI-92 / debug build planet fleet display data. `cards` are the observer
// cards of one planet; `aware_other` is a non-local owner the observer knows is
// present there (a presence row), also when it has no card (count unknown).
//  - Only the local player's own fleets (observer sees no other owner): a local
//    fleet at slot s fills icon s. Slot 0 collects every fleet at that slot;
//    slots 1 and 2 show their first fleet only (a second fleet at the same
//    slot draws nothing).
//  - Exactly one other owner present: every non-local fleet merges into the left
//    icon; the local slot 1 fills the centre and local slots 0 and 2 merge into the
//    right icon. GHUD-S76: presence alone does not draw a stack; a card is
//    required, so an unknown count never produces an empty disk.
//  - Two or more other owners with cards (e.g. two hostile factions at a planet
//    the observer is not part of): each keeps its own icon so its colour, title
//    and unit list follow it. Owners are taken in ascending id order: the first
//    in the left icon, the second in the right icon; every local fleet merges
//    into the centre icon. With no local fleet the centre is free for the third
//    owner. Any owner beyond those (rare) shares an icon: the right one when local
//    fleets hold the centre, else the centre one. A shared icon keeps the lowest
//    owner id it holds.
// The raid overlay (no producer yet), true-type remapping and transported contents are
// not published yet and stay seams.
[[nodiscard]] inline std::vector<FleetStackIcon> fleet_stack_icons(
    std::span<const sim::galactic::ObservedFleet* const> cards, const StackHealth& health,
    const std::size_t textures, const std::optional<sim::galactic::PlayerId> aware_other = std::nullopt,
    const StackHeroPreference& hero = {}, const bool collect_fleets = false) {
    std::array<detail::StackAccumulator, 3> slots;
    const bool foreign = aware_other || std::any_of(cards.begin(), cards.end(),
        [](const auto* card) { return card && !card->local; });
    const auto add = [&health, &hero, collect_fleets](detail::StackAccumulator& slot, const sim::galactic::ObservedFleet& card,
                        const bool whole) {
        if (!slot.used) { slot.owner = card.owner; slot.local = card.local; slot.fleet = card.fleet; }
        slot.used = true;
        slot.stealth = slot.stealth && card.all_stealth;
        if (hero.prefer && hero.rank && card.overview_hero_type) {
            const auto rank = hero.rank(*card.overview_hero_type);
            const auto held = slot.overview_hero ? hero.rank(*slot.overview_hero) : std::nullopt;
            if (rank && (!held || *rank < *held)) slot.overview_hero = card.overview_hero_type;
        }
        if (!card.local && card.overview_type) {
            const auto candidate = health ? health(*card.overview_type) : std::nullopt;
            const auto current = health && slot.overview_type ? health(*slot.overview_type) : std::nullopt;
            if (!slot.overview_type || (candidate && (!current || *candidate > *current)))
                slot.overview_type = card.overview_type;
        }
        add_stack_contents(slot.contents, card);
        // #10014: the fleet ids the card publishes (a whole card: its first fleet and every group's; a single-fleet icon: its first).
        if (collect_fleets) {
            const auto add_fleet = [&slot](const std::optional<sim::galactic::FleetId>& fleet) {
                if (fleet && std::find(slot.fleets.begin(), slot.fleets.end(), *fleet) == slot.fleets.end()) slot.fleets.push_back(*fleet);
            };
            add_fleet(card.fleet);
            if (whole) for (const auto& group : card.groups) add_fleet(group.fleet);
        }
        if (whole) {
            slot.count += card.count;
            for (const auto& group : card.groups) slot.groups.push_back(&group);
            return;
        }
        // A local card merges every fleet of its slot; a single-fleet icon is
        // its first fleet only.
        std::size_t own{};
        for (const auto& group : card.groups) {
            if (group.fleet != card.fleet) continue;
            slot.groups.push_back(&group);
            own += group.count;
        }
        slot.count += card.groups.empty() ? card.count : own;
    };
    // Distinct non-local owners that have a card, ascending: two or more split the foreign side into one icon each.
    const auto foreign_owners = foreign_card_owners(cards);
    const bool local_drawn = std::any_of(cards.begin(), cards.end(), [](const auto* card) {
        return card && card->local && (!card->orbit_slot || *card->orbit_slot <= 2);
    });
    const bool split_foreign = foreign_owners.size() >= 2;
    // The icon of a foreign owner in the split layout: left, right, then the centre when no local fleet holds it,
    // else the right icon again.
    const auto foreign_slot = [&](const sim::galactic::PlayerId owner) -> std::size_t {
        const auto rank = static_cast<std::size_t>(std::find(foreign_owners.begin(), foreign_owners.end(), owner)
            - foreign_owners.begin());
        if (rank == 0) return 0;
        if (rank == 1 || local_drawn) return 2;
        return 1;
    };
    std::vector<const sim::galactic::ObservedFleet*> ordered;
    if (split_foreign) {
        // Owner order, so a merged icon takes the owner of its lowest-id fleet whatever order the cards arrive in.
        for (const auto* card : cards) if (card && !card->local) ordered.push_back(card);
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const auto* left, const auto* right) { return left->owner < right->owner; });
        for (const auto* card : cards) if (card && card->local) ordered.push_back(card);
    }
    for (const auto* card : split_foreign ? std::span<const sim::galactic::ObservedFleet* const>{ordered} : cards) {
        if (!card) continue;
        if (!card->local) { add(slots[split_foreign ? foreign_slot(card->owner) : 0], *card, true); continue; }
        const std::size_t slot = card->orbit_slot ? *card->orbit_slot : 0;
        if (slot > 2) continue;
        if (split_foreign) add(slots[1], *card, true);
        else if (foreign) add(slots[slot == 1 ? 1 : 2], *card, true);
        else if (slot == 0) add(slots[0], *card, true);
        else if (!slots[slot].used) add(slots[slot], *card, false);
    }
    std::vector<FleetStackIcon> icons;
    for (std::size_t index = 0; index < slots.size(); ++index) {
        const auto& slot = slots[index];
        if (!slot.used) continue;
        FleetStackIcon icon;
        icon.icon = static_cast<std::uint8_t>(index);
        icon.owner = slot.owner; icon.fleet = slot.fleet; icon.local = slot.local;
        icon.count = slot.count;
        icon.stealth = slot.stealth;
        icon.texture = stack_texture_index(slot.count, textures);
        icon.best = slot.overview_type ? slot.overview_type : best_stack_ship(slot.groups, health, hero);
        if (hero.prefer && hero.rank && slot.overview_hero) {
            // #6745: a carried or foreign hero joins the visible groups' heroes; the lowest rank wins, the groups first on a tie.
            const auto group_hero = ranked_group_hero(slot.groups, hero);
            const auto group_rank = group_hero ? hero.rank(*group_hero) : std::nullopt;
            const auto overview_rank = hero.rank(*slot.overview_hero);
            if (overview_rank && (!group_rank || *overview_rank < *group_rank)) icon.best = slot.overview_hero;
            else if (group_hero) icon.best = group_hero;
        }
        icon.contents = slot.contents;
        icon.fleets = slot.fleets;
        icons.push_back(std::move(icon));
    }
    return icons;
}

// icon_fleet0n Icon_Alternate_Texture_Name[0]: the stealth mark art of an all-stealth card, empty otherwise.
inline std::string_view stealth_mark_art(const bool all_stealth, const std::span<const std::string> alternates) {
    return all_stealth && !alternates.empty() ? std::string_view{alternates.front()} : std::string_view{};
}

} // namespace eawr::viewer::galactic
