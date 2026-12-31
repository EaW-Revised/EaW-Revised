#pragma once

#include "eawr/campaign/auto_resolve_profile.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/sim/tactical/ai_level.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/load_note.hpp"

#include <span>
#include <string>
#include <vector>

namespace eawr::units { struct GalacticType; struct GalacticTypeTable; }
namespace eawr::campaign {
class StockSpaceEntry;
// The session-independent, immutable inputs of the stock auto-resolver (unit-table flags, category enum, terrain, bounty,
// type facts). Opaque: built by prepare_auto_resolver_inputs, shared read-only by every adapter set of one campaign.
class AutoResolverInputs;
class SharedUnitTables;
// WAR-48 / CGS-22: the type an AI learns a combatant under (see the definition).
[[nodiscard]] std::string auto_resolve_learning_type(const units::GalacticTypeTable&, const units::GalacticType&);
// Rebuild the derived object flags in both queues after decoding the resolver checkpoint.
void restore_auto_resolve_transport_flags(AutoResolveStrength&, AutoResolveRoundState&, const AutoResolveRoster&);
[[nodiscard]] std::array<AutoResolveProgress::SideRoster, 2> live_auto_resolve_progress_roster(
    const AutoResolveStrength&, const AutoResolveRoster&, const AutoResolveRoundState&);
struct LiveConflictAdapters {
    std::shared_ptr<const AutoResolverInputs> inputs;
    GameSession::AutoResolver resolve;
    GameSession::ForecastService forecast;
    GameSession::RoomForecastService room_forecast; // #14121: the same solve for a networked battle prompt
    GameSession::ConflictViability viability; // #9636 follow-up: the resolver's initiate check (WAR-18) as a question
    GameSession::ConflictService admission;
    GameSession::NativeConflictService native_admission;
    // WST-50: a space story battle's conflict, its persistent forces from the admission's own roster.
    GameSession::StoryBattleService story_battle;
    AutoResolveOutcomeServices outcomes;
    GameSession::AutoResolveProgressReader progress;
    GameSession::AutoResolveWithdrawal withdraw;
    sim::galactic::GalacticSession::MovementAccessProvider access;
    // WAR-127: the bounty value of a bound type (authored override, else the largest category default).
    std::function<core::Result<sim::math::Fixed>(std::string_view)> bounty_value;
};
// WAR-13/14: canonical manifest of the selected layer and raid participants.
[[nodiscard]] std::vector<ConflictForce> live_conflict_force_manifest(const ConflictRecord&, const LayerPresence&);
// WST-120: the story battle's seat bindings. A side's seats play that side; a single player who is neither side plays as
// their own faction; every other seat stays out.
[[nodiscard]] std::vector<BattleSeat> story_battle_seats(std::span<const sim::galactic::Seat> seats,
    sim::galactic::PlayerId invader, sim::galactic::PlayerId defender, bool single_player);
// WAR-86/WAR-U04: true when an authored `Abilities` subtree holds a damage-triggered (`Take_Damage`)
// handler of a kind not sourced as inert for an auto-resolve request. The blaster redirect and absorb kinds
// (and anything under them) accept only a projectile damage source (WAR-126) and do not count.
[[nodiscard]] bool has_unqualified_damage_handler(const data::XmlNode& abilities);
using AutoResolveTimeProvider = std::function<core::Result<sim::math::Fixed>(const sim::galactic::GalacticSnapshot&)>;
// The heavy, session-independent half of make_stock_auto_resolver (the full unit-table load of every bound type, the
// effective XML/Lua reads): depends only on the files, catalog, data, type table and plan, so it may run before the
// session exists and be shared by every adapter set built for that plan. Immutable once returned.
// #14030: `owner` is the shared owner of the files. With it, a solo campaign that starts with the original rules prepares
// nothing for the modern ones, and the inputs keep the owner, not the shared unit tables: a caller that builds the modern
// profiles during the load holds `shared` until then, else they are loaded again. Without it the inputs hold what they need.
// `saved`: a save is loading and may use the modern rules, so tables this call loads itself are kept until the load tells
// (release_auto_resolver_tables).
[[nodiscard]] core::Result<std::shared_ptr<const AutoResolverInputs>> prepare_auto_resolver_inputs(
    const vfs::Vfs&, const data::Catalog&, const data::galactic::GalacticData&,
    const units::GalacticTypeTable&, const CampaignSetupPlan&,
    std::shared_ptr<const SharedUnitTables> shared = {}, std::shared_ptr<const vfs::Vfs> owner = {}, bool saved = false);
// #3148: the per-type combat profiles of the modern solver. The first call builds them on `executor` (null: the calling
// thread) and keeps them; preparing the inputs builds none. Equal for any worker count. A campaign that uses the modern
// solver calls this while it loads, so no battle waits for it. A call during a build waits for it.
[[nodiscard]] const AutoResolveProfiles& auto_resolver_profiles(
    const AutoResolverInputs&, const sim::PartitionExecutor* executor = nullptr);
// #14111: the same for land battles. This call builds the space side first when it is missing; with workers the land load
// runs beside it. The space call never builds land and never waits for it.
[[nodiscard]] const AutoResolveProfiles& auto_resolver_land_profiles(
    const AutoResolverInputs&, const sim::PartitionExecutor* executor = nullptr);
// #14131: what the land map of a planet adds to a ground battle.
struct AutoResolveGround {
    struct Natives {
        std::string type, faction;
        std::uint32_t count{};
        friend bool operator==(const Natives&, const Natives&) = default;
    };
    std::vector<sim::math::Fixed> landing; // LC-48/49: what each landing point holds, from the invader's entry onwards
    std::vector<Natives> natives;          // WGT-103..107: what the map's spawners release, in map order
    std::string note;                      // why nothing could be read
    friend bool operator==(const AutoResolveGround&, const AutoResolveGround&) = default;
};
// By the upper-case name of the map, one for each planet of the campaign. Read with the land profiles, which this call builds
// when they are missing.
[[nodiscard]] const std::map<std::string, AutoResolveGround>& auto_resolver_ground(
    const AutoResolverInputs&, const sim::PartitionExecutor* executor = nullptr);
// Starts that build on a thread of its own and returns at once: the player switched to the modern solver during play.
// Destroying the inputs stops the thread at its next safe point and waits for it. Only when it runs differs, never what
// it builds.
void begin_auto_resolver_profiles(const AutoResolverInputs&);
// True once both sides are built (or their build failed for good); asking never waits.
[[nodiscard]] bool auto_resolver_profiles_ready(const AutoResolverInputs&) noexcept;
// Drops unit tables kept for a build during a load that turned out to use the original rules; a later build loads them.
void release_auto_resolver_tables(const AutoResolverInputs&);
[[nodiscard]] std::uint64_t auto_resolver_file_fingerprint(const AutoResolverInputs&);
// What reading RevisedAutoResolve.xml reported; builds nothing.
[[nodiscard]] const std::vector<core::LoadNote>& auto_resolver_settings_notes(const AutoResolverInputs&);
// What building them reported, for the session's load notes; joins the same one-time build.
[[nodiscard]] const std::vector<core::LoadNote>& auto_resolver_load_notes(const AutoResolverInputs&);
struct AutoResolveDifficultySeat {
    sim::galactic::PlayerId player{};
    bool human{};
};
// WTA-46, WGT-128: the modifiers a fought battle at the campaign's difficulty `level` would give each of the two sides.
// A human side, and a faction without an AI player type, keep one.
[[nodiscard]] AutoResolveDifficulty auto_resolver_difficulty(const AutoResolverInputs&,
    const std::array<AutoResolveDifficultySeat, 2>&, sim::tactical::AiLevel level, bool enabled = true);
// True when two inputs hold the same derived rows: each type's flags (targeting, unit_ai, selectable), the category enum,
// contrast list, movement classes, immune and unqualified sets, bounty values, terrain table, planet types and terrain and
// the per-id type facts. For tests: a shared unit-table load and an own load must not differ in any of them.
[[nodiscard]] bool auto_resolver_inputs_equivalent(const AutoResolverInputs&, const AutoResolverInputs&);
// What the contrast library's load reported (owner rule 2026-12-08): one line per script fault, empty for a library that loaded.
// A fault does not refuse the inputs; the fight then runs with the contrast the library set before it failed.
[[nodiscard]] const std::vector<std::string>& auto_resolver_script_notes(const AutoResolverInputs&) noexcept;
// Frozen effective XML/Lua inputs; each invocation reads the supplied live snapshot. `prepared` must come from
// prepare_auto_resolver_inputs with the same files, catalog, data, types and plan: inputs built for anything else are
// refused with an error (never rebuilt here); absent, they are built here.
[[nodiscard]] core::Result<LiveConflictAdapters> make_stock_auto_resolver(
    const vfs::Vfs&, const data::Catalog&, const data::galactic::GalacticData&,
    const units::GalacticTypeTable&, const CampaignSetupPlan&,
    std::span<const sim::galactic::CensusObject> originals = {}, AutoResolveTimeProvider time = {},
    std::pair<GameSession::AutoResolveStateWriter, GameSession::AutoResolveStateReader>* checkpoint = nullptr,
    std::shared_ptr<const AutoResolverInputs> prepared = {},
    std::shared_ptr<const StockSpaceEntry> space = {}, AutoResolveBattleTables tables = {},
    std::shared_ptr<const AutoResolveSolver> solver = {}, std::function<GameSession::BattleAiTypes()> controllers = {},
    std::shared_ptr<const sim::PartitionExecutor> forecast_workers = {});
// ControlOutcomeApplication: the stock `AutoResolveOutcomeServices::control` service. It reads only the live snapshot and
// the application, so it needs no resolver inputs.
[[nodiscard]] core::Result<void> apply_auto_resolve_control_return(sim::galactic::GalacticSession&, const AutoResolveOutcomeApplication&);
[[nodiscard]] core::Result<AutoResolveRoster> collect_live_auto_resolve_roster(
    const ConflictRecord&, const sim::galactic::GalacticSnapshot&, const CampaignSetupPlan&,
    const units::GalacticTypeTable&, std::span<const sim::galactic::CensusObject> originals = {});
// Tactical map/marker construction remains with the child-content owner.
[[nodiscard]] core::Result<void> install_live_conflict_adapters(GameSession&, const vfs::Vfs&,
    const data::Catalog&, const data::galactic::GalacticData&, const units::GalacticTypeTable&,
    const CampaignSetupPlan&, GameSession::ContentResolver content = {}, AutoResolveTimeProvider time = {},
    std::shared_ptr<const StockSpaceEntry> space = {}, std::shared_ptr<const AutoResolverInputs> prepared = {},
    AutoResolveBattleTables tables = {});
} // namespace eawr::campaign
