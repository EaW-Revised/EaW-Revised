#pragma once

#include "eawr/battle/start.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/ai_level.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/victory.hpp"
#include "eawr/sim/tactical/visibility.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <utility>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Tick zero of the pinned FoC space skirmish (P2-04, #67;
// plan/phase-2/m2-skirmish.md SK-01 to SK-24 and SK-30 to SK-36). The start is
// built in two steps: read_start_inputs() reads the map and the XML facts it
// needs from a mounted FoC view, and build_start() turns the fixture and those
// plain inputs into the tactical setup and its census. build_start() is a pure
// function of its inputs; nothing here reads a clock, a thread or host files.
// The rules are in docs/skirmish-start.md.
namespace eawr::skirmish {

using sim::math::Fixed;
using sim::math::Vec3;

// One lobby slot of the fixture (SK-10). The slot number is also the player ID.
struct LobbySlot final {
    std::uint32_t slot{};
    std::string faction;
    std::uint32_t team{}; // team t starts on the Team_tt markers (SK-03)
    bool human{};
    std::vector<std::string> fleet; // SK-22, after the free starting units
    std::optional<std::uint32_t> colour_index{}; // WSS-20: absent retains the pinned slot palette.
    sim::tactical::AiLevel difficulty{}; // WTA-47: a lobby AI's level (#735); ignored for a human
    bool abilities_autofire{true}; // AB-45: this player's profile preference for its new units
    friend bool operator==(const LobbySlot&, const LobbySlot&) = default;
};

using battle::MatchOptions;

[[nodiscard]] inline sim::tactical::SkirmishMatchPolicy replay_policy(const MatchOptions& options) noexcept {
    return {options.allow_heroes, options.allow_superweapons, options.free_starting_units, options.pre_built_base};
}

// WSS-27..30: reconstruct the applied flags, retaining other authored options.
[[nodiscard]] inline MatchOptions replay_match_options(const sim::tactical::TacticalSetup& setup,
    MatchOptions defaults) {
    if (setup.skirmish) return setup.skirmish->match;
    const auto policy = setup.match_policy.value_or(sim::tactical::SkirmishMatchPolicy{});
    defaults.allow_heroes = policy.allow_heroes;
    defaults.allow_superweapons = policy.allow_superweapons;
    defaults.free_starting_units = policy.free_starting_units;
    defaults.pre_built_base = policy.pre_built_base;
    return defaults;
}

[[nodiscard]] core::Result<MatchOptions> read_match_defaults(const vfs::Vfs& filesystem);
[[nodiscard]] core::Result<MatchOptions> read_match_defaults(const data::XmlNode& constants);

// WSS-25: the staging's credits slider bounds, the GameConstants Min_Skirmish_Credits and
// Max_Skirmish_Credits.
struct CreditsBounds final {
    std::int64_t minimum{};
    std::int64_t maximum{};
};
[[nodiscard]] core::Result<CreditsBounds> read_credits_bounds(const vfs::Vfs& filesystem);
[[nodiscard]] core::Result<CreditsBounds> read_credits_bounds(const data::XmlNode& constants);

// MAT-08, MAT-09 (docs/behaviour/main-menu-attract.md): the start of a demo map. There is no
// lobby: the forces are the map's own placed objects, each kept for the editor player its owner
// index names (no ownership deletion), and no player buys anything. `ai` names the player type
// an editor player index runs; every other player runs none.
struct PlacedForces final {
    std::vector<std::pair<std::uint32_t, std::string>> ai;

    friend bool operator==(const PlacedForces&, const PlacedForces&) = default;
};

struct Fixture final {
    std::string map;        // logical TED path (SK-01)
    std::string map_sha256; // lower-case hex
    std::vector<LobbySlot> slots;
    bool pre_built_base{true};      // MP_Default_Pre_Built_Base (SK-20)
    bool free_starting_units{true}; // MP_Default_Free_Starting_Units (SK-21)
    std::uint64_t seed{};
    std::optional<sim::tactical::VictoryCondition> victory_condition{};
    std::optional<MatchOptions> match{};
    // Set for a demo map's start (MAT-08): `slots` is then empty and build_start keeps the placed
    // forces instead of running the lobby start.
    std::optional<PlacedForces> placed{};
    // DC-7 #8374: the agreed setup's host "cheats permitted" flag, copied from FixtureOptions. A network match records it
    // as the battle's debug permission (lan_recording_setup, replay header tag 21); single player permits them anyway.
    bool cheats_permitted{};
    bool space_fleet_grouping{};
    bool fitted_space_fog{true}; // Restored from tag 29 when resuming a saved skirmish.
};

// The M2 fixture: Coruscant, slot 1 Rebel human on team 0, slot 2 Empire AI on
// team 1, the retail lobby defaults and the owner's SK-22 fleet.
[[nodiscard]] const Fixture& m2_fixture();

// #908: project lobby options. Omitted fields retain the pinned M2 values;
// an explicit slot list replaces the lobby, including each slot's fleet.
struct FixtureOptions final {
    std::optional<std::string> map;
    std::optional<std::vector<LobbySlot>> slots;
    std::optional<std::uint64_t> seed;
    std::optional<sim::tactical::VictoryCondition> victory_condition{};
    std::optional<MatchOptions> match{};
    // Editable network staging only. Vacancies never become simulation players.
    std::vector<std::uint32_t> open_slots{};
    // #3776 L3: the battle domain the setup selected (a land map under the land skirmish build option).
    // Space is the default and the only domain fixture_from_options starts.
    sim::tactical::BattleDomain domain{sim::tactical::BattleDomain::space};
    // DC-7 #8374: the lobby host's "cheats permitted" setting, the ONE input for a multiplayer skirmish's debug-command
    // permission. Off by default; carried to every peer in the staging options (LAN staging since v4) and fixed at Start.
    bool cheats_permitted{};
    bool space_fleet_grouping{};
    friend bool operator==(const FixtureOptions&, const FixtureOptions&) = default;
};

// Reads and validates the selected space map and binds its actual SHA-256.
// The pinned map retains its expected hash; no options returns M2 unchanged.
[[nodiscard]] core::Result<Fixture> fixture_from_options(
    const FixtureOptions& options, const vfs::Vfs& filesystem, const data::Catalog& catalog);

// MAT-08: the fixture of a demo map's start. Reads the space map at the logical path `map`, binds
// its SHA-256 and returns a fixture with no lobby slots, no victory condition (MAT-17), the free
// forces and base off, and `forces` as its placed-forces rules.
[[nodiscard]] core::Result<Fixture> placed_fixture(std::string_view map, PlacedForces forces, std::uint64_t seed,
    const vfs::Vfs& filesystem, const data::Catalog& catalog);

// WGT-121: campaign preparation and the actual placement read the same table.
[[nodiscard]] std::vector<battle::MapSpawnChoice> map_load_spawns(const data::EffectiveObject& object);

using battle::MarkerCandidate;
using battle::MapPlacement;

// Outside StartFaction: std::optional<StartFactionRelations> asks whether it is default constructible while StartFaction is
// still incomplete, and a nested class's member initializers are not yet known there.
struct StartFactionRelations { std::vector<std::string> allies{}, enemies{}; };

// A faction in editor player index order (scene::faction_order) with the flags the
// retail map-object ownership pass reads.
struct StartFaction final {
    std::string name{};
    bool playable{};           // Is_Playable
    bool multiplayer_player{}; // Create_Player_In_Multiplayer_Games
    bool neutral{};            // Is_Neutral
    // #530 PU-21: Space_Tactical_Unit_Cap, the faction's population cap in a space skirmish.
    std::optional<std::uint32_t> space_unit_cap{};
    std::string basic_ai{}; // WSS-35: authored Basic_AI player type; absent means no controller.
    std::array<std::string, 2> standalone_special_weapons{}; // WSW-01/02: faction A/B mappings.
    std::optional<sim::tactical::TacticalSetup::BeaconRule> beacon{};
    bool can_control_planets{}; // WGT-121: independent of Is_Playable.
    // WGCH-204: authored pair order is corrupted, uncorrupted. Pad time is not a reader (WBP-11).
    using CorruptionPair = std::array<Fixed, 2>;
    CorruptionPair corruption_production_price{Fixed::from_raw(Fixed::scale), Fixed::from_raw(Fixed::scale)};
    CorruptionPair corruption_production_time{Fixed::from_raw(Fixed::scale), Fixed::from_raw(Fixed::scale)};
    CorruptionPair corruption_pad_price{Fixed::from_raw(Fixed::scale), Fixed::from_raw(Fixed::scale)};
    std::optional<sim::math::Fixed> flight_step{}; // TL-22: Space_Retreat_Flight_Move_Increment
    std::optional<StartFactionRelations> relations{}; // absent for a hand-built start with only team labels
};

struct FactionForces final {
    std::string faction{};
    std::vector<std::string> space_skirmish_default_forces{}; // Space_Skirmish_AI_Default_Forces
    std::optional<std::uint32_t> garrison_delay_frames{}; // Garrison_Reinforcement_Delay_Seconds x 30
};

using battle::LobbyColour;

inline constexpr std::uint32_t multiplayer_colour_count = 9; // WSS-20.
[[nodiscard]] core::Result<std::vector<LobbyColour>> read_lobby_colours(const vfs::Vfs& filesystem);
[[nodiscard]] core::Result<std::vector<LobbyColour>> read_lobby_colours(const data::XmlNode& constants);

} // namespace eawr::skirmish
namespace eawr::script::foc { class AiDifficultyTable; }
namespace eawr::skirmish {

// The map's bounds record (chunk 259 inside mode chunk 1): x and y of the map box's corners (minis 4 and 5) and of the
// camera box's corners (minis 7 and 8), minimum corner first, as binary32 bit patterns. A camera box given as all zeros
// counts as none (GS-10a).
struct MapBoundsBits final {
    std::optional<std::array<std::uint32_t, 4>> map_box;
    std::optional<std::array<std::uint32_t, 4>> camera_box;
    // LC-60: a land map's camera bounds (minis 5 and 6: x, y, z of the minimum corner, then of the maximum), kept when both
    // corners are finite and neither is all zeros.
    std::optional<std::array<std::uint32_t, 6>> land_camera_box;
};

using SharedIdTechLevels = std::map<std::string, std::optional<std::int32_t>, std::less<>>;

struct StartInputs final {
    std::string map{};
    std::string map_sha256{};
    std::vector<MapPlacement> placements{};      // TED record order
    std::vector<core::LoadNote> placement_load_notes{}; // diagnostic sidecar
    std::vector<StartFaction> factions{};        // editor player index order (scene::faction_order)
    std::vector<FactionForces> faction_forces{}; // the fixture's lobby factions
    std::vector<LobbyColour> lobby_colours{};    // MP_Color_* in gameconstants.xml order
    const units::UnitTables* tables{};
    // The content identity of `*identity_tables`, when the code that holds that table already hashed it (the hash encodes the whole
    // closure; a modded GC battle entry ran it nine times, #9742). Read it only through tables_identity(): it answers from this
    // field while `tables` still points at `identity_tables`, so repointing `tables` never reads a digest of another table.
    // Two rules keep that sound: call remember_tables_identity() only on a function-local StartInputs that dies with its table
    // (never on a stored or cached one such as a prepared skirmish or a provider's map content), and tables are const and never
    // mutated in place once their identity was remembered.
    const units::UnitTables* identity_tables{};
    std::array<std::uint8_t, 32> identity_digest{};
    // The map's declared extents (root fields 0x10 and 0x11) as binary32 bit patterns, when its
    // header has them (#449).
    std::optional<std::pair<std::uint32_t, std::uint32_t>> map_extents{};
    // The map's bounds record (GS-10a): the camera box the space AI lays its cell targets over.
    MapBoundsBits map_bounds{};
    // gameconstants.xml's DesiredSpaceFOWCellSize and SpaceFOWRegrowTime (FoC: 100 and 6 s), the
    // fog grid's cell and regrow time (#495).
    sim::math::Fixed fog_cell_size{sim::math::Fixed::from_raw(std::int64_t{100} * sim::math::Fixed::scale)};
    sim::math::Fixed fog_regrow_seconds{sim::math::Fixed::from_raw(std::int64_t{6} * sim::math::Fixed::scale)};
    bool fitted_space_fog{true}; // Live or resumed skirmish. Replays and campaign children supply their own context.
    // DesiredLandFOWCellSize and LandFOWRegrowTime from gameconstants.xml: the land fog grid's requested cell size and
    // regrow time (LC-85). The XML reader fills an omitted one with the code default; zero (synthetic inputs, or an
    // authored value that is not a positive number) is refused by land_fog_rules.
    sim::math::Fixed land_fog_cell_size{};
    sim::math::Fixed land_fog_regrow_seconds{};
    sim::tactical::VictoryCondition space_victory_condition{sim::tactical::VictoryCondition::enemy_starbase_destroyed};
    sim::tactical::VictoryCondition land_victory_condition{sim::tactical::VictoryCondition::none};
    MatchOptions match_defaults{};
    std::vector<sim::tactical::TypeId> named_heroes{}, superweapons{};
    // WGT-57 (interim): a campaign space battle at a destroyed planet drops the planet backdrop (the nearest
    // DUMMY_TACTICAL_SUPER_WEAPON_TARGET placement to the origin) instead of replacing it by its Death_By_TSW_Replacements.
    bool destroyed_planet_backdrop{};
    // Effective mounted data closure; synthetic inputs use canonical empty digests.
    std::string script_manifest_digest{}, ai_data_digest{};
    // Test seam: the Lua sandbox policy identity this start claims in the match identity, to stand in for a peer on
    // another build. Empty (always, in production): this build's script::authoritative::sandbox_policy_identity.
    std::string sandbox_policy{};
    // WTA-46 (#735): the mounted AI player types' level -> difficulty entry table; absent for synthetic inputs and
    // data without difficulty entries. Read it through skirmish::player_difficulty().
    std::shared_ptr<const script::foc::AiDifficultyTable> difficulty{};
    // RGC-112: registered names beyond the battle/render/production type closure.
    std::shared_ptr<const std::vector<std::pair<std::string, sim::tactical::TypeId>>> catalog_types{};
    // GA-20: every registered type's effective Tech_Level, one row per id, sorted by id; a type whose variant chain is a cycle
    // has no row. Names that share an id: the first in catalog order, as for a placement.
    std::shared_ptr<const std::vector<std::pair<sim::tactical::TypeId, std::int32_t>>> catalog_tech_levels{};
    // The same by canonical name, only for names that share an id (none for a cycle): ai_setup takes the selected unit's.
    std::shared_ptr<const SharedIdTechLevels> shared_id_tech_levels{};
    std::shared_ptr<const std::set<std::string>> sfx_event_names; // Frozen mounted sound-event names for tactical Lua.
    bool new_markers{true}; // WSS-19/54: authored map-header branch; synthetic team starts default to new.
    // SSU-02: explicit view seat for noninteractive fixtures; ordinary local starts use their human seat.
    std::optional<sim::tactical::PlayerId> local_player;
};

// Sound-event names from the same registry candidates covered by the match identity.
[[nodiscard]] std::set<std::string> identity_sfx_event_names(const vfs::Vfs& filesystem);

// The options a recording's map and content are read with (#1705): the recorded map and the recorded seats, so a mod
// without Rebel and Empire reopens its own battle. Without recorded skirmish seats, for a campaign battle, or when a
// recorded faction is not in the catalog, the seats stay the default ones.
[[nodiscard]] FixtureOptions recorded_fixture_options(const sim::tactical::TacticalSetup& setup, std::string map,
    const data::Catalog& catalog);

// Rebuild lobby/faction bindings from recorded players; human ownership remains
// the caller's fixture contract, as for legacy replays.
[[nodiscard]] core::Result<Fixture> replay_fixture(const Fixture& base, const StartInputs& inputs,
    const sim::tactical::TacticalSetup& setup, bool check_identity = true);

// A TED map's declared extents (root minis 0x10 and 0x11) as binary32 bit patterns, read from
// each mini's payload in `ted`, the map's bytes. Nullopt without both or when a mini is not the
// 4-byte field the decoder reported.
[[nodiscard]] std::optional<std::pair<std::uint32_t, std::uint32_t>> declared_extent_bits(
    std::span<const std::uint8_t> ted, const assets::Map& map);

// The map's bounds record (GS-10a). A box is kept only when both corners have all three values finite.
[[nodiscard]] MapBoundsBits map_bounds_bits(const assets::Map& map);

// GS-10a, MV-51: the camera box a space battle's bounds record gives: its own camera box, else its map box with
// `inset` set (less 400 on each side in x and y). None when the record gives neither.
struct CameraBoxBits final {
    std::array<std::uint32_t, 4> corners{};
    bool inset{};
};
[[nodiscard]] std::optional<CameraBoxBits> camera_box_bits(const MapBoundsBits& bounds) noexcept;

struct DataIdentity {
    std::string script_manifest_digest, ai_data_digest;
    // One note per data/scripts .lua file the read left out (unreadable, or a path the manifest cannot name). The
    // script digest already carries each skipped path and reason, so peers with different files still differ.
    std::vector<core::LoadNote> notes;
    std::string revised_fixes_digest{}; // Merged settings for the room's layer-only content check.
};

// One campaign Start, with a fixed mounted view, tables and lobby factions.
// The first successful map supplies the common facts; failures retain the
// ordinary reader's diagnostic order.
struct CampaignStartInputsCache {
    const assets::ObjectTypeCatalog* object_types{};
    std::optional<StartInputs> common{};
    // The decoded `fixture.map` when the caller holds it (the same file read with `object_types`); null: decoded here.
    const assets::Map* decoded_map{};
};
[[nodiscard]] core::Result<DataIdentity> read_data_identity(const vfs::Vfs& filesystem);
// Optional preparation receipts from the same byte reads; existing identities and reader/refusal order are unchanged.
[[nodiscard]] core::Result<DataIdentity> read_data_identity(const vfs::Vfs& filesystem,
    std::vector<units::InputFile>* consumed_inputs);

// Reads the fixture's map (checking its SHA-256), its placements, the lobby
// factions' starting forces and the lobby colours from a mounted FoC view.
[[nodiscard]] core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables);

// SC-01: selected fleet, faction forces and affiliated station-marker candidates
// outside the loaded closure. Shared by CLI and viewer; names come from the data.
[[nodiscard]] std::set<std::string> missing_start_types(
    const Fixture& fixture, const StartInputs& inputs, const units::UnitTables& tables);

// Load-local campaign preparation may reuse the identity of the same immutable
// mounted view across its maps. All per-map reads and strict checks still run.
[[nodiscard]] core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables,
    const DataIdentity& identity);
// One start that reads its inputs more than once (a replay: the options' fixture, then the recorded one). The first call
// reads the data identity into `identity`, the later ones reuse it. Keep `identity` to one start over one mounted view.
[[nodiscard]] core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables,
    std::optional<DataIdentity>& identity);

[[nodiscard]] core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture, const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const units::UnitTables& tables, const DataIdentity& identity, CampaignStartInputsCache& cache);

// `skipped_types` (skipped_type_ids): a start whose content skipped unit types (#4589) names them in the
// "skipped-types" domain, so peers and replays with another skip set refuse each other; none adds nothing.
[[nodiscard]] sim::MatchIdentity match_identity(const StartInputs& inputs, std::span<const std::string> skipped_types = {});
// The same with the units digest the caller already has (units::content_identity of *inputs.tables).
[[nodiscard]] sim::MatchIdentity match_identity(const StartInputs& inputs, std::span<const std::string> skipped_types,
    const std::array<std::uint8_t, 32>& units_digest);
// units::content_identity(*inputs.tables), from the digest remembered for exactly that table when there is one.
[[nodiscard]] std::array<std::uint8_t, 32> tables_identity(const StartInputs& inputs);
// Remember `digest` (units::content_identity of *inputs.tables) for the table `inputs.tables` points at now.
void remember_tables_identity(StartInputs& inputs, const std::array<std::uint8_t, 32>& digest);

[[nodiscard]] core::Result<void> validate_replay_identity(const sim::tactical::TacticalSetup& setup,
    const StartInputs& inputs);

using battle::UnitRole;
using battle::MarkerUse;
using battle::to_string;
using battle::StartPlayer;
using battle::StartUnit;
using battle::StartMarker;
using battle::Launch;
using battle::Removal;
using battle::RemovedObject;
using SkirmishStart = battle::BattleStart;

// Attach recording metadata after building a live start; fixture builders retain their pins.
[[nodiscard]] sim::tactical::TacticalSetup recording_setup(const Fixture& fixture, const SkirmishStart& start);

using battle::type_id;
using battle::faction_id;
using battle::layer_position;
using battle::TacticalSuperWeaponStart;
using battle::tactical_super_weapon_start;
using battle::tactical_super_weapon_targets;
using battle::destroyed_backdrop_record;
using battle::replace_target_prop;
using battle::ReplacementProp;
using battle::tactical_super_weapon_setup;

// True when a TED placement can become a map-object unit (add_map_objects): it names a catalog
// type, is not a designer marker, and is not a SpaceProp-family decoration (SpaceProp, SpaceProp_*). Map-object units are not in
// the unit tables, so this is also how a replay resolves their type_id back to a name (#501).
[[nodiscard]] bool is_map_object_placement(const MapPlacement& placement) noexcept;

// MAT-08: the types a demo map's start tries to make units of: every map-object placement that
// is not a space hazard and not a SpaceProp-family element, minus the types the roster gate disables, sorted and
// without duplicates. The caller loads them into the unit tables before build_start.
[[nodiscard]] std::vector<std::string> placed_force_types(const std::vector<MapPlacement>& placements);

// The type name of every placement is_map_object_placement() admits, keyed by type_id(). The live
// path (add_map_objects) places map objects straight from these placements; a replay has no unit
// table entry for them, so it resolves the same way from the same placements (#501).
[[nodiscard]] std::map<sim::tactical::TypeId, std::string> map_object_type_names(
    const std::vector<MapPlacement>& placements);

// The sensor table of the unit tables (#68, #271): one profile per type with a
// units::sensor_range (REVEAL types with their own range, squadrons with their
// team container's), keyed by type_id() and sorted by it. It is content the
// tables' identity names, not replay data.
[[nodiscard]] std::vector<sim::tactical::SensorProfile> sensor_table(const units::UnitTables& tables, core::LoadNoteBuffer* load_notes = nullptr);

// The sensor table of a revealed map (the fixed-force recordings stage fog revealed,
// docs/traces.md): every listed type sees revealed_sensor_range, so fog never hides a unit from
// targeting (space-targeting R-08). Sorted by type ID, duplicates removed.
inline constexpr std::int64_t revealed_sensor_range = std::int64_t{1} << 17; // whole source units
[[nodiscard]] std::vector<sim::tactical::SensorProfile> revealed_sensor_table(
    std::span<const sim::tactical::TypeId> types);

// The content tables a tactical session of the tables' types runs with: the sensor table
// (#68), the durability table (#72), the motion table (#70) and the combat table (#73, bound
// since #80 so live units fire). None of them is replay data; the setup's content identity
// names them. Fails when the durability, motion or combat table does.
// Since #76 it also holds the ability table, whose human players are `humans` (like the victory
// rules', not replay data).
struct SessionContent final {
    std::vector<sim::tactical::SensorProfile> sensors;
    sim::tactical::DurabilityTable durability;
    sim::tactical::MotionTable motion;
    sim::tactical::CombatTable combat;
    sim::tactical::AbilityTable abilities;
    // #495: the map's fog grid (space-visibility V-11 to V-19), set by the caller from the start
    // inputs (fog_rules); none for a revealed map, whose sensors see everything.
    std::optional<sim::tactical::FogRules> fog;
    // WDF-05: the space map's box, the fighter grids' low corner (map_box); the world origin when unset.
    sim::tactical::MapBox map_box;
    std::vector<core::LoadNote> load_notes; // diagnostic sidecar, excluded from content identity
};
[[nodiscard]] core::Result<SessionContent> session_content(
    const units::UnitTables& tables, std::span<const sim::tactical::PlayerId> humans = {},
    const units::SpawnPolicy& spawn_policy = {},
    // #4589: skip_object leaves out a unit type whose combat rows fail and reports it in `skipped`.
    units::ContentErrors errors = units::ContentErrors::strict, std::vector<core::Diagnostic>* skipped = nullptr);

// #4589: the unit type IDs a lenient load skipped (the "skipped unit type '<id>'" diagnostics), sorted, unique.
[[nodiscard]] std::vector<std::string> skipped_type_ids(std::span<const core::Diagnostic> skipped);
// Unique rejected types and retained types with warnings; other content warnings stay separate.
[[nodiscard]] std::string content_load_summary(std::span<const core::Diagnostic> diagnostics);
// The same for tables loaded leniently here (a replay checks its recorded "skipped-types" identity domain).
[[nodiscard]] std::vector<std::string> skipped_type_ids_of(const units::UnitTables& tables);
// AG-11: omit rejected placements/launches, retaining the IDs of surviving units. A rejected
// squadron container or member removes that whole placement; garrison references follow it.
void drop_skipped_starts(SkirmishStart& start, std::span<const core::Diagnostic> skipped,
    std::vector<core::LoadNote>* notes = nullptr);
void drop_skipped_setup(sim::tactical::TacticalSetup& setup, std::span<const core::Diagnostic> skipped,
    std::vector<core::LoadNote>* notes = nullptr);
// Removes the menu entries of skipped types from the build menus; one line per removal goes to `log`.
// Returns the number removed.
std::size_t drop_skipped_menu_options(
    sim::tactical::EconomyRules& rules, std::span<const std::string> skipped, std::vector<std::string>* log);
// Binds the skip set into the start's match identity (and a setup that already carries it); none changes nothing.
void bind_skipped_types(SkirmishStart& start, std::span<const std::string> skipped);

// WTA-46 (#735): bind each non-Normal AI slot's health, shield and damage scales into `content.durability.difficulty`
// (sorted by player). Humans, Normal slots and neutral adjustments add nothing, so Normal sessions are unchanged.
[[nodiscard]] core::Result<void> bind_difficulty(
    SessionContent& content, const SkirmishStart& start, const StartInputs& inputs);

// #3207 G1-c (WLAI-56): the health, shield and damage scale of one start player, or none when the slot is a human, a
// Normal slot, or its adjustment is neutral. `bind_difficulty` and the land start share it.
[[nodiscard]] core::Result<std::optional<sim::tactical::DifficultyScale>> player_difficulty_scale(
    const StartInputs& inputs, const StartPlayer& player);

// #3207 G1-c (WLAI-56): a land AI player's Credit_Multiplier and Land_Build_Time_Multiplier, converted and range
// checked as the space economy does (out-of-range values go to `notes`); neutral for a human or a player without
// difficulty data.
struct AiLandEconomy final {
    sim::math::Fixed credit_multiplier;
    sim::math::Fixed build_time_multiplier;
};
[[nodiscard]] core::Result<AiLandEconomy> land_ai_economy(
    const StartInputs& inputs, const StartPlayer& player, core::LoadNoteBuffer& notes);

// #495 (space-visibility V-18): FoC's fog grid of a skirmish map. It spans the map's declared
// extents centred on the origin (Coruscant: 130 x 130 cells of 100 from (-6500, 6500), as
// recorded), fitting at most 512 square cells per axis, serviced every 16 frames
// with the SpaceFOWRegrowTime ramp. None when the map declares no extents.
// V-22: a battle launched from the campaign keeps the dense mask of its hazards; skirmish setup drops it.
struct SpaceFogContext {
    enum Origin { skirmish, campaign };
    Origin origin;
    bool fitted;
};
[[nodiscard]] core::Result<SpaceFogContext> replay_fog_context(const sim::tactical::TacticalSetup& setup);
[[nodiscard]] core::Result<std::optional<sim::tactical::FogRules>> fog_rules(const StartInputs& inputs,
    SpaceFogContext context);
[[nodiscard]] inline core::Result<std::optional<sim::tactical::FogRules>> fog_rules(const StartInputs& inputs,
    SpaceFogContext::Origin origin = SpaceFogContext::skirmish) {
    return fog_rules(inputs, {origin, inputs.fitted_space_fog});
}
// WDF-05: the space map's box for the fighter grids, its low corner at minus half the declared
// extents about the origin (the box the fog grid and the playable bounds span, PU-31). A map that
// declares no usable extents gives the world origin. MV-51: it carries the map's move bounds.
[[nodiscard]] sim::tactical::MapBox map_box(const StartInputs& inputs);
[[nodiscard]] sim::tactical::MapBox map_box_of_extents(
    const std::optional<std::pair<std::uint32_t, std::uint32_t>>& extents);
// The same for a map read from `filesystem` (a fixed-force scenario's map, which has no start).
[[nodiscard]] core::Result<sim::tactical::MapBox> map_box_of(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string_view map);

// The victory rules of a skirmish of these tables (#77, docs/behaviour/space-victory.md): FoC's
// default space win condition (SK-33), the tables' stations that are Victory_Relevant (every FoC
// StarBase type authors DUMMY_STAR_BASE), the setup's commandable players as the contenders (the
// lobby players; the non-playable factions' players have no command flag, OW-E3) and `humans`
// among them. Like the other content tables it is neither replay data nor state.
[[nodiscard]] sim::tactical::VictoryRules victory_rules(const sim::tactical::TacticalSetup& setup,
    const units::UnitTables& tables, std::span<const sim::tactical::PlayerId> humans,
    sim::tactical::VictoryCondition condition = sim::tactical::VictoryCondition::enemy_starbase_destroyed);
// The start's own human lobby players.
[[nodiscard]] sim::tactical::VictoryRules victory_rules(const SkirmishStart& start, const units::UnitTables& tables);

// The economy of a skirmish (#530, docs/behaviour/space-purchasing.md): every lobby player starts
// with the selected match credits (WSS-52; MP_Default_Credits supplies the default) and its
// faction's Space_Tactical_Unit_Cap (PU-21), and its
// reinforcements arrive facing its SK-11 spawn marker (PU-34); the non-lobby players have none.
// Each table station's Tactical_Buildable_Objects_Multiplayer becomes one menu per faction group
// (PU-10): a table type is a unit with its multiplayer price, build time in frames (times
// Tactical_Build_Time_Multiplier; the Normal AI's multiplier is 1, SK-42) and population, and
// anything else (the upgrades, #540) is listed but not available (PU-20). A station's
// Income_Stream_Ability pays its base value per interval per frame, and each
// Income_Stream_Mod_Ability of the same station adds its additive value while the hardpoint that
// enables it stands (PU-02 to PU-04). Every table type with a Reinforcement_Prevention_Radius
// keeps reinforcements out (PU-31); the playable bounds are the map's declared extents about the
// origin; the queue holds 5 (PU-14); an arrival is vulnerable for
// Space_Elevated_Vulnerability_Duration by Space_Elevated_Vulnerability_Factor (PU-38). Fails when
// normalized content violates an internal ordering, owner or binding invariant.
// Missing constants use stock defaults; unsupported values produce diagnostic sidecar notes.
// A land recharge purchase needs the effective ability and company bindings.
struct LandStartBindings;
[[nodiscard]] core::Result<sim::tactical::EconomyRules> economy_rules(
    const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables, bool campaign = false,
    const LandStartBindings* land_bindings = nullptr, std::span<const units::UnitType> placed_menus = {});
// WBP-01..05/50, WGT-03: capture services are shared by skirmish and campaign battles.
// Campaign purchasing/construction remains WGT-26's separate economy adapter.
[[nodiscard]] core::Result<sim::tactical::PadRules> capture_rules(
    const sim::tactical::TacticalSetup& setup, const StartInputs& inputs, const units::UnitTables& tables,
    core::LoadNoteBuffer* load_notes = nullptr);
// The fixture's human slots (also the fallback for recordings without SKSU).
[[nodiscard]] std::vector<sim::tactical::PlayerId> human_slots(const Fixture& fixture);

// Fails on a missing marker or station candidate, a type the tables lack, a
// record without a yaw-only transform, a map object without an owner index, an
// owner index past the factions without a neutral faction, or a type-ID collision.
[[nodiscard]] core::Result<SkirmishStart> build_start(const Fixture& fixture, const StartInputs& inputs);

// An already selected force and its authored marker. Selection/ownership policy belongs to
// the caller; the shared builder supplies transforms, craft, map objects and free-space placement.
struct SelectedStartUnit final {
    sim::tactical::PlayerId owner{};
    std::string type;
    UnitRole role{UnitRole::fleet};
    std::uint32_t marker{};
    bool garrison_enabled{true};
    bool escort_object{}; // WU-37 (#9433): marks the created unit as a garrison unit
};
// Optional admission after faction/player binding, before creation. Empty preserves skirmish.
using MapObjectFilter = std::function<bool(const MapPlacement&, const StartFaction&,
    sim::tactical::PlayerId)>;
[[nodiscard]] core::Result<SkirmishStart> build_selected_start(const Fixture& fixture,
    const StartInputs& inputs, std::span<const SelectedStartUnit> selected, bool map_first = false,
    const MapObjectFilter& map_filter = {});

struct CensusTickZero final {
    std::uint64_t completed_tick{};
    std::string state_sha256;
    std::string snapshot_sha256;
    std::uint64_t next_entity_id{};
};

// The tick-zero census as UTF-8 JSON (LF lines, no BOM). With `start`, it also
// lists names, markers, colours, powers and launches; without it, it lists only
// what the setup holds, so a census from a replay header alone can be compared
// with the census of the start that wrote it. `sensors` feeds the tick-zero
// snapshot visibility when no session is supplied. Supplied values must come from the
// session created from the same setup and sensors, before it advances.
[[nodiscard]] core::Result<std::string> census_json(
    const sim::tactical::TacticalSetup& setup,
    const SkirmishStart* start,
    std::span<const sim::tactical::SensorProfile> sensors = {},
    const CensusTickZero* tick_zero = nullptr);

namespace diagnostic_codes {
inline constexpr std::string_view input = "EAWR-SKIRMISH-0001";
inline constexpr std::string_view fixture = "EAWR-SKIRMISH-0002";
} // namespace diagnostic_codes

} // namespace eawr::skirmish
