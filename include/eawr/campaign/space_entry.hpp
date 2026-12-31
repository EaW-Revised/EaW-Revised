#pragma once
#include "eawr/diagnostics/gc_memory.hpp"

#include "eawr/campaign/conflict_entry.hpp"
#include "eawr/campaign/preparation_ahead.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/campaign_battle_view.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include "eawr/data/xml.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/prepared_content.hpp"

#include <array>
#include <map>
#include <memory>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::sim::tactical { class TacticalSession; }

namespace eawr::campaign {

[[nodiscard]] std::vector<core::ContentLayerIdentity> prepared_content_layers(
    std::span<const std::string> ordered_layers, std::span<const core::ContentInputReceipt> inputs);

// WGT-07/08: explicit GC-to-tactical binding, never an equality of numeric domains.
struct SpaceEntryType {
    sim::galactic::TypeId galactic{};
    std::string tactical;
    sim::math::Fixed population{};
    bool transport{}, squadron{}, superweapon{}, space_allowed{true};
    bool attach_to_flagship{}, named_hero{}, generic_hero{}, orbital{}, special_weapon{};
    std::string unique_space_unit, additional_structure, every_marker_type, base_position;
    std::optional<sim::math::Fixed> hover_offset;
    sim::tactical::TypeId purchase_type{}; // original tactical CRC when deployed type differs
    std::vector<std::string> escorts;
    // WGT-119: rated in the parent object's source context, before deployment substitution.
    std::optional<sim::math::Fixed> source_flagship_rating;
};
struct SpaceEntrySide {
    sim::galactic::PlayerId player{};
    std::string faction;
    sim::math::Fixed cap{};
    bool human{};
};
struct SpaceEntryRider {
    ConflictForce force;
    std::string tactical;
    sim::EntityId transport{};
    std::vector<sim::tactical::CarriedObject> members;
    std::vector<ConflictForce> member_forces; // campaign identities of the nested tree
};
struct SpaceEntryStructure {
    sim::EntityId id{};
    sim::galactic::TypeId type{};
    sim::galactic::PlayerId owner{};
    std::optional<std::uint32_t> remembered_marker;
};
// Ordered, frozen provider inputs. Planet lists may include noncombatants (WGT-118).
struct SpaceEntryUpgradePlayer {
    sim::galactic::PlayerId player{};
    std::string faction;
    bool playable{true};
    std::vector<sim::galactic::PlayerId> allies;
    std::vector<std::string> galaxy, planet;
    std::vector<std::string> nonfirst_galaxy; // explicit Previous_Upgrade_Level_Type provider fact
};
// WGT-123: frozen directed relationships, independent of retail numeric teams.
struct SpaceEntryRelation {
    sim::galactic::PlayerId player{}, other{};
    bool allied{}, enemy{};
};
// Frozen content is prepared before live ownership. Choice-time work below has no I/O.
// No health or ability state is accepted here (WGT-24).
struct SpaceEntryInputs {
    skirmish::StartInputs map;
    std::vector<SpaceEntryType> types;
    std::vector<SpaceEntrySide> sides;
    std::vector<SpaceEntryRider> riders;
    std::vector<sim::EntityId> pathfinders; // WGT-06/40: frozen flags; only the invader consumes them
    std::optional<sim::galactic::TypeId> preferred_pathfinder_type; // story provider seam; land selection belongs to its provider
    bool use_pathfinder{true};
    std::vector<sim::EntityId> roster_order; // live fleet/member order before canonical ID sorting
    std::vector<SpaceEntryStructure> structures;
    std::string station_type;
    sim::galactic::TypeId station_galactic_type{};
    sim::galactic::PlayerId planet_owner{};
    std::vector<sim::galactic::TacticalBuiltStructure> built_structures; // the conflict planet's records, in build order (WGT-84)
    std::vector<SpaceEntryUpgradePlayer> upgrade_players;
    std::optional<sim::math::Vec3> invader_target; // WGT-23/45: presence only admits intro, supplied by scene provider
    std::vector<SpaceEntryRelation> relations{};
    bool in_game_cinematics{}; // OA-02: the In_Game_Cinematics constant (off when the data omits it)
};

struct SpaceEntryPlan;
// ADR-020: final setup only; stage_battle derives the policy from active human seats.
[[nodiscard]] core::Result<void> prepare_battle_controllers(sim::tactical::TacticalSetup&,
    const sim::tactical::TacticalContent&);
// Retained rows whose type has no upgrade object in `tables` (planetary corruption markers, a mod's galactic-only
// upgrade). Entry skips them without refusing; the return keeps them untouched, like another layer's rows (WGT-14).
[[nodiscard]] std::vector<ReturnedUpgrade> space_entry_unbound_upgrades(const ConflictRecord&, const units::UnitTables& tables);
// WGT-113/116..118: resolve the three families against the pre-force scene only.
[[nodiscard]] core::Result<std::vector<sim::tactical::CampaignUpgrade>> space_entry_upgrades(
    const ConflictRecord&, const SpaceEntryInputs&, const SpaceEntryPlan&, battle::BattleStart&);
struct SpaceEntryPlan {
    ConflictRecord conflict;
    skirmish::Fixture fixture;
    skirmish::StartInputs map;
    std::vector<ForcePlacement> placements;
    std::vector<SpaceEntryRider> riders;
    std::vector<std::pair<sim::EntityId, std::uint32_t>> structure_markers;
    std::vector<std::pair<sim::EntityId, skirmish::MapPlacement>> fixed_poses;
    sim::EntityId first_free{};
    std::uint64_t marker_draws{};
    std::vector<sim::EntityId> reserve_order{}; // WGT-07: transport source order, then bucket leftovers forward
    std::vector<std::string> notes{};           // passengers left out of the entry because their transport is not in it
    // WGT-17/18: the facing (marker yaw, degrees) each owner's reinforcements arrive with; an owner absent keeps 0.
    std::vector<std::pair<sim::galactic::PlayerId, sim::math::Fixed>> reinforcement_facing{};
};

struct SpaceFormationResult {
    bool attacker_cinematic_admitted{};
    std::vector<sim::EntityId> arriving{}; // OA-01: the invader's form-up members, ascending (a squadron by its container)
    std::vector<std::string> notes{}; // form-up data that fell back instead of refusing the entry
};
// WGT-45..48: load-time registration/formation. Optional target coordinates do not affect poses.
[[nodiscard]] core::Result<SpaceFormationResult> form_space_entry(battle::BattleStart&,
    const SpaceEntryInputs&, const SpaceEntryPlan&, std::optional<sim::math::Vec3> invader_target);

// Pure split and marker/defence preparation; allocations are committed only by staging
// the returned conflict. A failure consumes no parent allocator or random stream.
// WGT-119: the type a flagship rating reads, in the source context. A type whose Tactical_Health tag is absent rates by
// the object type's default hull of 100 (#6076, the debug build, WGT-119), scaled by the mode multiplier like any
// authored hull. Fighter squadrons are not rated at all (WGT-119).
[[nodiscard]] units::UnitType flagship_rating_source(const units::UnitType& source);
// The rating of a source type that has no durability row: an authored non-positive hull adds nothing (the
// debug-build rating is maximum health plus maximum shields, WGT-119), so only its shields count. Zero without shields.
[[nodiscard]] sim::math::Fixed flagship_shield_rating(const units::UnitType& rated);

// WGT-08: the order in which a side's population split (WGT-07) walks its type buckets. `keys` holds each bucket's key,
// the 32-bit name CRC of its type, in the order the side's fleets first list the type; the result is the indices of
// `keys` in walk order.
[[nodiscard]] std::vector<std::size_t> population_bucket_order(std::span<const std::uint32_t> keys);

[[nodiscard]] core::Result<SpaceEntryPlan> prepare_space_entry(const ConflictRecord&,
    const SpaceEntryInputs&, sim::EntityId first_free, std::uint64_t session_seed);
[[nodiscard]] core::Result<ConflictEntry> build_space_entry(const ConflictRecord&,
    const SpaceEntryInputs&, sim::EntityId first_free, std::uint64_t session_seed);
[[nodiscard]] core::Result<sim::tactical::TacticalContent> space_entry_content(
    const sim::tactical::TacticalSetup&, const skirmish::StartInputs&);

// The debug console's spawn types: `names` (sorted, unique) bind as a set when `refusal` says nothing about it; a refused set is split in
// halves, in order, down to the single types that do not bind, each left out with a note. A refused union of the halves, or more
// refused types than `budget` set checks can isolate, yields no types at all.
template <class Refusal>
[[nodiscard]] std::vector<std::string> admit_by_halves(std::vector<std::string> names, const Refusal& refusal, std::size_t budget,
    std::vector<core::LoadNote>* notes) {
    std::vector<std::string> admitted;
    std::size_t refused_unchecked = 0;
    bool any_refused = false;
    const auto bind = [&](auto&& self, std::vector<std::string> set) -> void {
        if (set.empty()) return;
        if (budget == 0) { refused_unchecked += set.size(); return; }
        --budget;
        const auto why = refusal(set);
        if (!why) { admitted.insert(admitted.end(), std::make_move_iterator(set.begin()), std::make_move_iterator(set.end())); return; }
        any_refused = true;
        if (set.size() == 1) {
            if (notes) {
                core::LoadNote note;
                note.code = "EAWR-LOAD-0452";
                note.object = set.front();
                note.tag = "Debug_Spawn_Types";
                note.authored_value = set.front();
                note.action = core::LoadAction::skipped_object;
                note.effective_value = "not offered to the debug console's spawn";
                note.diagnostic_code = why->code;
                note.message = "the type '" + set.front() + "' only joins the debug console's spawn types, and its data cannot build battle "
                    "content, so the console leaves it out: " + why->message;
                notes->push_back(std::move(note));
            }
            return;
        }
        const auto middle = set.begin() + static_cast<std::ptrdiff_t>(set.size() / 2);
        self(self, std::vector<std::string>(std::make_move_iterator(set.begin()), std::make_move_iterator(middle)));
        self(self, std::vector<std::string>(std::make_move_iterator(middle), std::make_move_iterator(set.end())));
    };
    bind(bind, std::move(names));
    if (refused_unchecked != 0) {
        // Too many refused types to isolate within the budget: no debug types rather than an unchecked set.
        if (notes) {
            core::LoadNote note;
            note.code = "EAWR-LOAD-0452";
            note.tag = "Debug_Spawn_Types";
            note.action = core::LoadAction::skipped_object;
            note.effective_value = "not offered to the debug console's spawn";
            note.message = "too many types cannot build battle content to isolate them, so the debug console's spawn offers no other types";
            notes->push_back(std::move(note));
        }
        return {};
    }
    // The halves that bind alone bind together too, or the console offers nothing: a battle never stops for the extras.
    if (any_refused && !admitted.empty() && refusal(admitted)) return {};
    return admitted;
}

// Display metadata projected from the immutable record for a fresh restored provider.
// Does not rerun placement, supply gameplay policies, or invent unsaved marker IDs.
[[nodiscard]] core::Result<battle::BattleStart> space_entry_presentation_start(
    const ConflictRecord&, const skirmish::StartInputs&);

struct AutoResolveBattleContext;
struct AutoResolveBattleSide;
// Project a prepared side through the same deployment, retreat and difficulty rules as space entry.
bool populate_space_solver_side(const ConflictRecord&, const SpaceEntryInputs&, const SpaceEntrySide&,
    const PendingRetreatRules*, std::span<const std::string> station_levels,
    const script::foc::AiDifficultyAdjustment*, AutoResolveBattleSide&, std::vector<std::string>& notes);
[[nodiscard]] core::Result<std::vector<sim::EntityId>> select_initial_force_ids(const ConflictRecord&,
    const SpaceEntryInputs&, const SpaceEntrySide&, std::vector<std::string>& notes);

class StockSpaceEntry final {
public:
    // Immutable simulation closure, evaluated once for new multiplayer preparation; SP/restore never pay this cost.
    [[nodiscard]] const core::PreparedContentIdentity& prepared_identity(const vfs::Vfs&) const;
    void auto_resolve_context(const ConflictRecord&, const sim::galactic::GalacticSnapshot&, AutoResolveBattleContext&,
        const GameSession::BattleAiTypes& switched = {}) const;
    // #14131: the same difficulty modifiers and controller switches for a ground battle. It needs nothing else of a space entry.
    void auto_resolve_land_difficulty(const ConflictRecord&, AutoResolveBattleContext&,
        const GameSession::BattleAiTypes& switched = {}) const;
    void memory_inventory(diagnostics::GcMemory&) const;
    [[nodiscard]] std::vector<core::LoadNote> load_notes() const;
    [[nodiscard]] core::Result<ResolvedConflictEntry> resolve(const ConflictRecord&,
        const sim::galactic::GalacticSnapshot&, sim::EntityId first_free, const GameSession::BattleAiTypes& switched = {}) const;
    [[nodiscard]] core::Result<sim::tactical::TacticalContent> content(const ConflictRecord&) const;
    [[nodiscard]] core::Result<void> decorate_result(const ConflictRecord&,
        const sim::tactical::TacticalSession&, BattleResult&) const;
    // WGT-84: what the battle's last step finished on the map's pads and what it lost there, see tactical_built_changes.
    [[nodiscard]] core::Result<TacticalBuiltChanges> built_changes(const ConflictRecord&,
        const sim::tactical::TacticalSession&, std::span<const sim::tactical::StandingPadChild> before,
        std::span<const std::pair<sim::EntityId, sim::tactical::PlayerId>> gone) const;
    // `globals`: the campaign's GlobalValue link (L-55, #8532); none for a battle outside a campaign registry.
    // `story`: the plot hooks of a story battle (GameSession::story_battle_hooks); none for every other battle.
    [[nodiscard]] core::Result<script::foc::PreparedAiSession> prepare_ai(const ConflictRecord&, GalacticParentQuery = {},
        std::shared_ptr<script::foc::AiJournal> journal = {}, std::shared_ptr<script::foc::CampaignGlobals> globals = {},
        const GameSession::StoryBattleHooks* story = nullptr) const;
    [[nodiscard]] core::Result<void> bind_game(GameSession&) const;
    // DEV-43 (#9634): the retreat rules of a pending conflict, from the frozen conflict and the prepared unit tables: no battle
    // is entered. An enemy unit that authors an INTERDICT ability (WIN-03) or a side's own retreat-prevention ability (WRP-01/02)
    // blocks the retreat; both are read from the effective XML tables, never from a unit list.
    [[nodiscard]] core::Result<PendingRetreatRules> pending_retreat(const ConflictRecord&) const;
    // WGCH-126 / WGP-168 (#7357): the queued space battle of an accepted solo space corruption mission, on the choice's
    // own map with that map's placed units. The actor's owner invades, the planet's owner defends, no galactic force
    // enters (no persistence) and the route is forced tactical. Nullopt (the mission is refused, nothing changes) when the
    // choice is not a space mission or its map was not prepared. The choice's tactical plot is carried in story_plot
    // and runs in the battle (WGCH-197, WST-45).
    [[nodiscard]] core::Result<std::optional<RecordedAdmission>> corruption_mission(const sim::galactic::GalacticSnapshot&,
        const sim::galactic::LiveCorruptionMission&, const sim::galactic::CorruptionChoice&, sim::EntityId first_free) const;
    // WGCH-197: the pure readiness check behind the corruption menu and the pre-debit probe. True when corruption_mission
    // can build the battle for this choice, invader and defender: a space choice whose map was prepared without a
    // refusal, and both factions have tactical caps. No snapshot, no state.
    [[nodiscard]] bool corruption_mission_ready(const sim::galactic::CorruptionChoice&, sim::galactic::PlayerId invader,
        sim::galactic::PlayerId defender) const;
    // Frozen map/cap/type closure diagnostics. Snapshot-dependent placement and
    // current station/passenger checks remain authoritative in resolve().
    [[nodiscard]] core::Result<void> availability(const ConflictRecord&) const;
    [[nodiscard]] bool available(const ConflictRecord&) const noexcept;
    // CGS-28: the planet's authored space map is absent from the mounted view, so this battle can never be entered.
    [[nodiscard]] bool map_absent(const ConflictRecord&) const;
    [[nodiscard]] core::Result<std::shared_ptr<const platform::PreparedCampaignBattle>> presentation(
        const ConflictRecord&, const sim::tactical::TacticalContent& resolved_content) const;
private:
    struct Impl;
    explicit StockSpaceEntry(std::shared_ptr<const Impl>);
    [[nodiscard]] std::optional<script::foc::AiDifficultyAdjustment> solver_adjustment(const AutoResolveBattleContext&,
        const AutoResolveBattleSide&, const std::string& faction, const std::string& map_name, const GameSession::BattleAiTypes& switched) const;
    std::shared_ptr<const Impl> impl_;
    friend core::Result<std::shared_ptr<const StockSpaceEntry>> prepare_stock_space_entry(
        const vfs::Vfs&, const data::Catalog&, const data::galactic::GalacticData&,
        const units::GalacticTypeTable&, const CampaignSetupPlan&, std::string_view, const PreparationAhead*);
};
// CGS-22: only an absent variant base (EAWR-XML-0008) lets stock preparation skip a named object type; every other
// resolve failure still refuses the campaign start.
[[nodiscard]] bool stock_name_skippable(const core::Diagnostic&);
[[nodiscard]] sim::tactical::StoryDifficulty campaign_battle_scales(const script::foc::AiDifficultyAdjustment&);
// Combat and economy share the current campaign controller's adjustment at battle entry.
[[nodiscard]] std::optional<script::foc::AiDifficultyAdjustment> campaign_battle_adjustment(
    const script::foc::AiDifficultyTable&, sim::tactical::PlayerId, sim::tactical::AiLevel,
    const GameSession::BattleAiTypes& initial, const GameSession::BattleAiTypes& switched);

// D10 / #8171: a multiplayer room agrees ONE difficulty entry name, but every AI player type authors its own entry names
// per level (stock: Easy_Default/Normal_Default/Hard_Default; a skirmish-style type: other names). The agreed name is
// therefore turned into a LEVEL once, and each AI slot then looks that level up in its own player type. Nothing requires
// a name to match across player types, and no step refuses.
using MpLevelEntries = std::array<std::string, 3>; // the entry a player type names for Easy, Normal and Hard; empty = none
struct MpAgreedLevel {
    sim::tactical::AiLevel level{sim::tactical::AiLevel::normal};
    bool assumed{}; // no source knew the name: Normal, the engine default level
};
// The level an agreed entry name stands for: the entry the campaign's own lobby list offers for a level; else the one level
// every player type that authors the name maps it to (none or a disagreement is not a match); else the stock names; else
// Normal with `assumed` set. An empty or unmatched name never fails.
[[nodiscard]] MpAgreedLevel agreed_mp_level(std::string_view agreed_entry, const MpLevelEntries& campaign_entries,
    std::span<const MpLevelEntries> type_entries);
// What one AI slot runs at, from its player type's entries for the agreed level.
struct MpAiDifficulty {
    enum class Source : std::uint8_t { level_entry, normal_entry, engine_default };
    sim::tactical::AiLevel level{sim::tactical::AiLevel::normal}; // the level recorded in the conflict slot
    std::string adjustment; // the authored entry the slot runs at; empty for the engine default (every multiplier 1)
    Source source{Source::level_entry};
};
// The type's own entry for the level; a type with none for it uses its Normal entry, and a type with neither runs the
// engine default. Never a refusal.
[[nodiscard]] MpAiDifficulty choose_mp_ai_difficulty(const MpLevelEntries& type_entries, sim::tactical::AiLevel agreed);
// The names skipped under CGS-22, computed once per preparation. Resolution of a stock-content name goes through
// resolve_stock_name: an absent variant base leaves the name out (one load note per name, however many sites ask),
// every later site consults the same set via `contains`, and any other failure is returned unchanged.
struct StockNameSkips {
    std::vector<core::LoadNote> notes;
    std::set<std::string> names; // upper-cased, trimmed
    [[nodiscard]] bool contains(std::string_view name) const;
};
// Success holding nullopt means the name was skipped (noted in `skips`); failure is any other resolve error.
[[nodiscard]] core::Result<std::optional<data::EffectiveObject>> resolve_stock_name(const data::Catalog&,
    std::string_view name, data::Category, std::string_view tag, StockNameSkips& skips);
// CGS-28: the original opens no planet map at campaign start, so the number of space maps never refuses a campaign. Each
// planet names at most one, so the campaign's planet limit bounds them; the check names the count and the limit it passed.
inline constexpr std::size_t space_entry_max_maps = campaign_max_planets;
[[nodiscard]] core::Result<void> space_entry_preparation_limit(std::size_t maps, std::size_t types);
[[nodiscard]] core::Result<std::shared_ptr<const StockSpaceEntry>> prepare_stock_space_entry(
    const vfs::Vfs&, const data::Catalog&, const data::galactic::GalacticData&,
    const units::GalacticTypeTable&, const CampaignSetupPlan&, std::string_view difficulty = {},
    const PreparationAhead* ahead = nullptr);
// What a battle's AI preparation refuses for the modules the entry could not read (`refusals`, by logical path). An absent file
// is no refusal when it is an object root nothing else requires or a freestore an authored AI player names: the script is left
// unloaded and reported, and the battle is fought (owner rule 2026-12-08: never stricter than retail). Any other read error, and
// an absent stock library, still refuse. Nullopt = no refusal.
[[nodiscard]] std::optional<core::Diagnostic> space_entry_ai_module_refusal(
    const std::map<std::string, core::Diagnostic>& refusals, const script::foc::AiSetup& setup);
struct SpaceEntryScriptServices {
    GameSession::ScriptFactory scripts;
    GameSession::ChildConfigurator bind;
};
// Keep this pair together for a live child and its restored scripts: both closures
// refer to the same prepared host. Recreating the pair never re-runs placement.
// `globals` reads the campaign's GlobalValue link when each child is prepared (GameSession::child_globals, #8532).
// `story` asks the session for a story battle's plot hooks when the child is made (fresh or restored).
using StoryBattleHookProvider = std::function<core::Result<std::optional<GameSession::StoryBattleHooks>>(const ConflictRecord&)>;
[[nodiscard]] SpaceEntryScriptServices space_entry_script_services(std::shared_ptr<const StockSpaceEntry>, GalacticParentQueryFactory = {},
    std::shared_ptr<script::foc::AiJournal> journal = {},
    std::function<std::shared_ptr<script::foc::CampaignGlobals>()> globals = {}, StoryBattleHookProvider story = {});

} // namespace eawr::campaign
