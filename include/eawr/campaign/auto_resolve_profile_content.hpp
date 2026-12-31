#pragma once

#include "eawr/campaign/auto_resolve_profile.hpp"

#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/units/unit_tables.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Building the profiles of auto_resolve_profile.hpp from the loaded data (#3148, spec 3.2): the unit tables a fought
// battle is built from, read through the same combat, durability and hangar tables (DG-13, DG-23, DG-24, HD-21, FL-02).
// docs/behaviour/walks/gc-autoresolve-profiles.md lists what each field is read from and what is left out.
namespace eawr::vfs { class Vfs; }

namespace eawr::campaign {

// The numbers of the profile rules that are not authored by the data.
struct AutoResolveProfileTuning {
    // A target's half width, as a share of the size its selection box is drawn at.
    sim::math::Fixed half_width_share{sim::math::Fixed::from_raw(sim::math::Fixed::scale / 4)};
    // Below this a type's authored size is a placeholder and not counted (a mod's base type may author 1).
    sim::math::Fixed minimum_half_width{sim::math::Fixed::from_raw(2 * sim::math::Fixed::scale)};
    // The half width when no type of the whole set authors a selection box.
    sim::math::Fixed default_half_width{sim::math::Fixed::from_raw(20 * sim::math::Fixed::scale)};
};

// The same for land battles (#14111). Every value is provisional: none is calibrated against fought land battles yet.
struct AutoResolveLandTuning {
    // A target's half width, as a share of its authored ground footprint (half extents, else the soft radius).
    sim::math::Fixed half_width_share{auto_resolve_one};
    // The same as a share of the size its selection box is drawn at, for a type that authors no footprint.
    sim::math::Fixed select_box_share{sim::math::Fixed::from_raw(sim::math::Fixed::scale / 4)};
    // Below this a type's authored size is a placeholder and not counted.
    sim::math::Fixed minimum_half_width{sim::math::Fixed::from_raw(sim::math::Fixed::scale / 2)};
    // The half width when no type of the whole set authors a size.
    sim::math::Fixed default_half_width{sim::math::Fixed::from_raw(8 * sim::math::Fixed::scale)};
    // The share of its blast radius by which a shot that harms through its blast alone may miss and still count as a hit.
    sim::math::Fixed blast_share{sim::math::Fixed::from_raw(sim::math::Fixed::scale / 2)};
};

// What the profiles are built from: a copy of the rows of the types that can fight in space (and of what they launch),
// so the campaign's unit tables need not be kept. Nothing is derived yet.
struct AutoResolveProfileSource;
// `immune` holds the galactic names the data marks as never taking damage, in any case. A type takes part when it is not a
// land type and has AI_Combat_Power, or is a hull or squadron with a price, a hero, a station or a superweapon counter.
// `executor` copies the rows (null: the calling thread); the source is the same for any worker count.
[[nodiscard]] std::shared_ptr<AutoResolveProfileSource> prepare_auto_resolve_profiles(
    const units::UnitTables&, const units::GalacticTypeTable&, const std::set<std::string>& immune,
    const AutoResolveProfileTuning& = {}, const sim::PartitionExecutor* executor = nullptr);
// Each taken type's Select_Box_Scale from the effective XML; a type without one takes its class's mean.
void read_auto_resolve_sizes(AutoResolveProfileSource&, const data::Catalog&);
// The same value set by hand (tables built without XML).
void set_auto_resolve_select_box(AutoResolveProfileSource&, std::string_view type, sim::math::Fixed value);

// The land side (#14111). It has its own unit tables: no campaign step loads land bodies, and the space tables hold none.
// Which types to load: every company of the galactic table and every other type with a land model that is no mere scenery, then
// what their spawn lists name. Mods' own types come in the same way; nothing is chosen by name.
// `executor` reads the types in fixed ranges (null: the calling thread); the list is the same for any worker count. Once
// `cancel` is set it ends early and the list means nothing.
[[nodiscard]] std::vector<std::string> auto_resolve_land_types(const data::Catalog&, const units::GalacticTypeTable&,
    const sim::PartitionExecutor* executor = nullptr, const std::atomic<bool>* cancel = nullptr);
// Takes the tables over, so the land load is never held twice. `requested` is the list they were loaded for: a requested
// company without usable data still gets a (fallback) profile. A building's garrison is read from the type table.
[[nodiscard]] std::shared_ptr<AutoResolveProfileSource> prepare_auto_resolve_land_profiles(units::UnitTables land,
    const units::GalacticTypeTable&, const std::vector<std::string>& requested, const std::set<std::string>& immune,
    const AutoResolveLandTuning& = {});
// How a spawning building replaces its garrison, set by hand (tables built without XML): seconds between two companies, and
// for each tech level the replacements it holds of each type; negative is unlimited.
void set_auto_resolve_garrison(AutoResolveProfileSource&, std::string_view building, sim::math::Fixed delay_seconds,
    std::array<std::vector<units::GalacticSpawn>, 6> reserves);
// The rest from the mounted data, without models, for the types `requested` lists: the load, the garrison replacements, the sizes and the type-wide
// inaccuracy radius the land unit loader does not read. Fails only when the unit tables cannot be loaded at all, or
// once `cancel` is set. Runs on the calling thread alone, so a caller with workers can do it beside other work.
[[nodiscard]] core::Result<std::shared_ptr<AutoResolveProfileSource>> load_auto_resolve_land_source(const vfs::Vfs&,
    const data::Catalog&, const units::GalacticTypeTable&, std::vector<std::string> requested,
    const std::set<std::string>& immune, const AutoResolveLandTuning& = {}, const std::atomic<bool>* cancel = nullptr);

// One profile per type taking part, in the galactic table's order, then one per carried squadron that is not among them. A
// missing hull is estimated from AI_Combat_Power. Only a wholly missing tactical definition also gets estimated
// weapons. One note per estimate. The result does not depend on the worker count.
[[nodiscard]] core::Result<AutoResolveProfiles> build_auto_resolve_profiles(
    const AutoResolveProfileSource&, const sim::PartitionExecutor&, std::vector<core::LoadNote>* notes = nullptr);

// What one profile's weapons do to another per second, after hit share and the damage tables, abilities and hero bonuses
// apart: to its shields while they hold, and to its hull (with what ignores shields named apart).
struct AutoResolveAttack {
    sim::math::Fixed shields{}, hull{}, bypass{};
    sim::math::Fixed startup_seconds{}, first_hit_credit{}; // seconds of sustained fire
};
[[nodiscard]] AutoResolveAttack auto_resolve_attack(
    const AutoResolveProfiles&, const AutoResolveProfile& attacker, const AutoResolveProfile& target, std::uint32_t elapsed_frames = 0);

// WGT-128: one side's modifiers. A human side and a side without an AI player type are unscaled; in multiplayer the
// campaign's level is looked up in the side's own player type (#8171).
[[nodiscard]] AutoResolveDifficulty::Side auto_resolve_side_difficulty(const script::foc::AiDifficultyTable&,
    std::string_view ai_player_type, sim::tactical::AiLevel level, bool human, bool multiplayer);

// The profile of a type (case-insensitive); nullptr when there is none.
[[nodiscard]] const AutoResolveProfile* find_auto_resolve_profile(const AutoResolveProfiles&, std::string_view type) noexcept;

// WTA-46, WGT-128: what a difficulty adjustment changes about an AI player's objects in a battle. A campaign battle
// (space_entry_stock.cpp) and auto-resolve read it through this one function.
[[nodiscard]] sim::tactical::DifficultyScale campaign_difficulty_scale(
    const script::foc::AiDifficultyAdjustment&, sim::tactical::PlayerId);

// Per type: attack per target class with its hit share (before armour), durability, role, craft, fallback and reason, then
// one line per weapon group. The damage tables follow once.
[[nodiscard]] std::string describe_auto_resolve_profiles(const AutoResolveProfiles&);

} // namespace eawr::campaign
