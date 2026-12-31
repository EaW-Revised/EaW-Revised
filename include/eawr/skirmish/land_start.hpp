#pragma once

#include "eawr/skirmish/setup.hpp"
#include "eawr/skirmish/land_terrain.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/tactical/economy.hpp"

#include <array>
#include <map>
#include <set>
#include <span>

namespace eawr::skirmish {

// LC-64..68: a faction's orbital bombardment rows. Absent when its first Bombardment_Required_Orbital_Ships entry names no
// object: the original's skirmish start then gives its players no bombardment.
struct LandBombardmentFaction {
    std::vector<std::string> projectiles; // Bombardment_Projectile; rows of LandStartInputs::strike_projectiles
    std::uint32_t salvos{}, shots_per_salvo{};
    sim::math::Fixed initial_delay, shot_delay, salvo_delay; // seconds
    sim::math::Fixed blob_size;
};
// LC-58: the bomber a faction's Skirmish_Land_Bomber names and the rows of it a bombing run reads. Absent when the tag names
// no object: the original's skirmish start then gives its players no bombing run.
struct LandBombingFaction {
    std::string bomber;
    sim::math::Fixed speed, lift, hover, attack_range;   // Max_Speed, Max_Lift, Hover_Offset, Targeting_Max_Attack_Distance
    sim::math::Fixed turn;                               // Max_Rate_Of_Turn
    std::string projectile;                              // the first Projectile_Types entry; a row of strike_projectiles
    std::uint32_t pulses{1};                             // Projectile_Fire_Pulse_Count
    sim::math::Fixed pulse_delay, recharge;              // Projectile_Fire_Pulse_Delay_Seconds, Projectile_Fire_Recharge_Seconds
};
struct LandFactionStart {
    std::string faction;
    std::optional<LandBombardmentFaction> bombardment;
    std::optional<LandBombingFaction> bombing;
    std::vector<std::string> forces;
    bool forces_authored{true}; // false means the tag was absent, distinct from an authored empty list.
    // Vehicles-only start: the stock vehicle companies a human of this faction starts with instead of
    // `forces` (see set_land_vehicles_only). Empty = this faction has no vehicle set; its defaults stay.
    std::vector<std::string> vehicle_forces;
    std::vector<sim::galactic::IncomeCurvePoint> company_cap;
    bool company_cap_duplicate_x{};
};
// WLEN-16: the modifier tables of weathermodifiers.xml, one map of upper-case category to modifier per weather type.
struct LandWeatherTables {
    using Table = std::map<std::string, sim::math::Fixed, std::less<>>;
    std::array<Table, sim::tactical::land_weather_type_count> sight, accuracy;
    friend bool operator==(const LandWeatherTables&, const LandWeatherTables&) = default;
};
struct LandStartInputs {
    StartInputs common;
    assets::Map map;
    std::vector<LandFactionStart> factions;
    bool human_vehicles_only{}; // one-switch vehicles-only land start for human slots; land only, no rules change
    // Physical rows live in land_static_objects. The units vector holds only
    // isolated menus for placed capture producers, never physical bindings.
    units::UnitTables static_tables;
    // LE-LOADER: the build pads of static_tables (a type with TACTICAL_BUILD_OBJECTS) decoded as land types with their
    // menus, prices, construction children and constructed types, plus the cards sold at placed capture points.
    // A caller that builds the physical bindings from its own tables adds these rows to them (see merge_land_pad_types).
    units::UnitTables pad_tables;
    // LC-44..52 (#5894): the GameConstants rows the land reinforcement reads, filled by read_land_start_inputs. The
    // per-type rows are built from the loaded tables when the start is built.
    sim::tactical::LandReinforcementRules reinforcement_constants;
    // LC-45 candidates only. The start checks the actual structure offers, bodies and static overrides.
    std::map<sim::tactical::TypeId, sim::math::Fixed> pad_prevention_radii;
    std::optional<sim::math::Fixed> domination_seconds{}; // LC-71
    // LC-64..68: the lobby factions' bombardment projectiles, decoded apart from the battle tables, and the GameConstants rows.
    units::UnitTables strike_projectiles;
    sim::math::Fixed bombard_interval_seconds; // Min_Bombard_Interval_Seconds
    sim::math::Vec3 bombardment_offset;        // Bombardment_Offset
    std::vector<std::int32_t> bombardment_distribution; // Bombardment_Distribution
    std::vector<sim::tactical::LandWeatherScenario> weather; // WLEN-06/07: the scenarios the map's environments name
    LandWeatherTables weather_tables;                        // WLEN-16
    std::vector<std::string> weather_notes;                  // what the weather data left out, carried into the start's notes
    // LC-58..63: Max_Bombing_Run_Interval_Seconds and every loaded type's positive Bombing_Run_Prevention_Radius. The bombers'
    // projectiles are rows of strike_projectiles.
    sim::math::Fixed bombing_interval_seconds;
    std::map<sim::tactical::TypeId, sim::math::Fixed> bombing_prevention_radii;
    // LC-58: the lobby factions' bombers decoded as land types, so that their health, shields, armor and category reach the
    // battle. A caller that builds the physical bindings from its own tables adds these rows (merge_land_pad_types).
    units::UnitTables bomber_tables;
};
// R-SEL-03: the map's lights as the start's pick reads them, one row per decoded environment record in the map's order.
[[nodiscard]] std::vector<sim::tactical::LandLight> land_lights(const assets::Map& map);
// Decode isolated capture research from directly placed points. `bodies` names placed points that the pad load holds only as
// destructible bodies (WLEN-42): they keep that body and sell the same isolated menu, not their full pad-load list.
[[nodiscard]] core::Result<void> load_land_capture_menus(
    LandStartInputs& inputs, units::LoadInput load, std::span<const std::string> bodies = {});
// The pad types of `pads` that `tables` does not already hold, appended in `pads` order. Needed so the durability, combat and
// sensor rows of pads, construction children and constructed structures reach the physical bindings.
void merge_land_pad_types(units::UnitTables& tables, const units::UnitTables& pads);
// LC-66: the Damage_To_Armor_Mod rows of the strike damage types (LandStartInputs::strike_projectiles) the battle's tables
// lack, so the strike shots are indexed and meet the authored armor multipliers.
void merge_land_strike_types(units::UnitTables& tables, const units::UnitTables& strikes);
// LC-46/93: keep land player rows (cap, tech, credits, difficulty) and take pad rules, menus, sales,
// income, queue capacity and supported upgrade profiles from the shared economy builder.
void merge_land_pad_rules(sim::tactical::EconomyRules& land, sim::tactical::EconomyRules&& builder);

struct LandStaticBinding {
    sim::tactical::TypeId type{};
    sim::math::Fixed width, height, x_offset, y_offset;
    std::optional<sim::math::Fixed> z_extent;
    std::uint32_t primary_passability{}, secondary_passability{}, water_bit{};
    bool fine_tune{true}, model_present{};
    sim::math::Fixed scale_factor{sim::math::Fixed::from_raw(sim::math::Fixed::scale)};
    std::vector<units::CollisionMesh> collision_meshes;
};

// Setup-only WLAB-17 / WBP-06 data. The live member owns its pose and any future child links.
struct LandDeployedSeller {
    struct Offer {
        sim::tactical::FactionId faction{};
        sim::tactical::TypeId unfinished{}, replacement{};
        std::optional<sim::math::Fixed> credits, seconds;
        sim::tactical::BuildRequirements requirements;
        std::optional<sim::tactical::PadSaleProfile> sale;
        bool valid_terms{};
    };
    sim::tactical::TypeId type{};
    units::LandDeployment::Clip deploy, undeploy;
    sim::math::Fixed rate{};
    sim::math::Vec3 attachment{}; // held DEPLOY point in the member's local frame
    bool auto_deploys{true}; // WLAB-90
    std::optional<sim::math::Fixed> blocking_radius;
    std::optional<bool> child_persists, visible_when_empty;
    std::vector<Offer> offers;
    [[nodiscard]] std::optional<sim::math::Vec3> attachment_at(const sim::tactical::UnitState& member) const;
};
using LandDeployedSellers = std::map<sim::tactical::TypeId, LandDeployedSeller>;

// L2b supplies effective profiles, movement masks, static occupations and their digest.
// No stock locomotion, geometry, passability or capacity defaults are inferred here.
struct LandStartBindings {
    sim::tactical::LandSessionContent land;
    std::vector<sim::tactical::LandMovementMask> movement_masks;
    std::optional<sim::tactical::LandBounds> bounds;
    std::map<sim::tactical::PlayerId, std::uint32_t> last_known_capacity;
    std::array<std::uint8_t, 32> identity{};
    std::vector<LandStaticBinding> static_objects;
    std::vector<std::string> static_notes;
    // The land types' combat and durability rows (empty when the tables carry none),
    // applied by the land step and included in content identity.
    sim::tactical::DurabilityTable durability;
    sim::tactical::CombatTable combat;
    // WLAB-01 (#3238): the land ability rows of the selected companies, their members and the unlisted types. Bound to the
    // session's ability table; empty when no land row authors a kind of the vocabulary.
    sim::tactical::AbilityTable abilities;
    LandDeployedSellers deployed_sellers; // optional, reconciled with product rules and live body profiles at setup
};
struct LandStart {
    SkirmishStart start;
    sim::tactical::TacticalContent content;
    std::vector<std::string> notes;
};

// WLEN-01: the map's environment records as the simulation reads them (name, 0x13 category, 0x29 scenario); empty for a space map.
[[nodiscard]] std::vector<sim::tactical::LandEnvironment> land_environments(const assets::Map& map);

// WLEN-06/07: the scenarios of data/xml/weatherscenarios.xml that these environments name, in file order. A scenario without
// patterns, or with one whose strength or duration cannot be read, is left out: the battle then has no weather. What was
// left out or stood in for is added to `notes`.
[[nodiscard]] std::vector<sim::tactical::LandWeatherScenario> read_land_weather(const data::XmlNode& root,
    std::span<const sim::tactical::LandEnvironment> environments, std::vector<std::string>& notes);
// WLEN-16: the sight and accuracy tables of data/xml/weathermodifiers.xml. Speed rows are not read: nothing uses them (U-LEN-01).
[[nodiscard]] LandWeatherTables read_land_weather_modifiers(const data::XmlNode& root, std::vector<std::string>& notes);
// WLEN-15..19: the tables resolved for the types of this battle. `categories` holds each type's authored Weather_Category.
[[nodiscard]] sim::tactical::LandWeatherEffects land_weather_effects(const LandWeatherTables& tables,
    std::span<const sim::tactical::SensorProfile> sensors, const std::map<sim::tactical::TypeId, std::string>& categories);

// WLEN-55: discovery uses the map header and authored Team_NN_ spawn markers.
[[nodiscard]] core::Result<std::vector<SetupMap>> land_setup_maps(
    const vfs::Vfs&, const data::Catalog&, SetupMapQuery query = {});
// The same list with a stated number of decode workers (at most 8 are used; 1 reads serially). The list, its order and
// its entries do not depend on the number.
[[nodiscard]] core::Result<std::vector<SetupMap>> land_setup_maps(
    const vfs::Vfs&, const data::Catalog&, SetupMapQuery query, unsigned requested_workers);
// With a facts store (setup_facts.hpp), as setup_maps: a map whose header facts and finished entry are stored under this
// view's fingerprint is listed without opening or decoding it. The list is the same either way.
[[nodiscard]] core::Result<std::vector<SetupMap>> land_setup_maps(
    const vfs::Vfs&, const data::Catalog&, SetupMapQuery query, unsigned requested_workers, SetupMapFactsStore* facts);
// #10946: the menu's list. Each eligible map is listed from its header (or its stored finished entry) without a decode;
// an entry without a stored one is `pending` (setup.hpp) until land_setup_resolver() reads that one map.
[[nodiscard]] core::Result<std::vector<SetupMap>> land_setup_map_headers(
    const vfs::Vfs&, const data::Catalog&, SetupMapQuery query, unsigned requested_workers, SetupMapFactsStore* facts);
// Reads pending land entries one at a time. It keeps the catalog-wide indexes and the resolved entries, never a decoded
// map. `model_bytes`: how much collision geometry of the maps' models it may keep from one map to the next (maps share
// most of them); a reader that lives on keeps none. Caller thread only.
[[nodiscard]] std::shared_ptr<SetupMapResolver> land_setup_resolver(std::shared_ptr<const vfs::Vfs>,
    std::shared_ptr<const data::Catalog>, std::shared_ptr<SetupMapFactsStore> facts, std::uint64_t model_bytes = 0);
[[nodiscard]] core::Result<LandStartInputs> read_land_start_inputs(
    const Fixture&, const vfs::Vfs&, const data::Catalog&, const units::UnitTables&);
// The same read for a caller that reads many land maps against one mounted view (the setup list): the map-independent
// facts and the catalog's object-type index are built once and reused through `cache`, and the data identity is
// the caller's. The result is the one the overload above returns.
[[nodiscard]] core::Result<LandStartInputs> read_land_start_inputs(
    const Fixture&, const vfs::Vfs&, const data::Catalog&, const units::UnitTables&, const DataIdentity&,
    CampaignStartInputsCache& cache);
// The stock vehicle companies a vehicles-only human start gives `faction` (empty for a faction without a set,
// e.g. a mod faction). Names only; build_land_start checks each loaded company.
[[nodiscard]] std::vector<std::string> land_vehicle_start_forces(std::string_view faction);
// True for independent ground vehicles or a generic team whose members all carry a vehicle collision
// class (Vehicle, Large Vehicle, Giant Vehicle): no infantry container team, no air or empty member list.
[[nodiscard]] bool is_land_vehicle_company(const units::LandCompany& company) noexcept;
// Turns the switch on: sets human_vehicles_only and fills every faction's vehicle_forces.
void set_land_vehicles_only(LandStartInputs& inputs, bool enabled);
// The unit tables of a start with these inputs: the starting companies of its factions, then their members. A mod can author
// empty lists for every faction (WBF-07 then creates no company); the tables hold the shared rows only and the battle
// starts with what the map places. `load` brings the mounted assets and leaves with the selection the tables were read with.
[[nodiscard]] core::Result<units::UnitTables> load_land_start_tables(const LandStartInputs& inputs, units::LoadInput& load);
// LC-86 (#6183): the sensor rows of the placed static types that are in the session (`session_types`, any order). A row exists
// for a type that reveals (REVEAL with its authored range, 0 when absent) or samples the fog (Multisample_FOW_Check); a type
// outside `session_types` (census-only: never a session object) gets none. Sorted strictly ascending by type id.
[[nodiscard]] std::vector<sim::tactical::SensorProfile> land_static_sensor_table(
    const std::vector<units::LandStaticObject>& rows, std::span<const sim::tactical::TypeId> session_types);
// WLEN-53..56, LC-46: pure start construction. L5 validates/places company members
// through L2 plans and L4. Unbound scene objects remain census-only, with named notes.
[[nodiscard]] core::Result<LandStart> build_land_start(
    const Fixture&, const LandStartInputs&, const LandStartBindings&);
// LC-64..68: each lobby player's bombardment into `bindings`, its shots indexed by `tables` (the tables the bindings came
// from, after merge_land_strike_types). The authored build does this; an explicit-bindings caller that wants the same
// content does it too.
void bind_land_bombardment(const Fixture&, const LandStartInputs&, const units::UnitTables& tables, LandStartBindings& bindings);
// LC-58..63: each lobby player's bombing run into `bindings`, as bind_land_bombardment does for the bombardment.
void bind_land_bombing(const Fixture&, const LandStartInputs&, const units::UnitTables& tables, LandStartBindings& bindings);

struct LandContentInputs;
// #6993: the companies the structures' menus sell (decoded with the pad types) that `selected` does not name, in the pad load's order.
// The authored build binds them after the selected ones (build_land_bindings, optional list). An explicit-bindings caller that wants the
// same content passes the same list and gates (add_offered_collision_classes).
[[nodiscard]] std::vector<std::string> land_offered_companies(const LandStartInputs&, std::span<const std::string> selected);
// The collision ordering gate lists the classes of the selected companies only; the classes the offered companies add follow it in sorted
// order (the assignment is unverified either way, see authored_land_content_inputs). A class of a selected company is not added.
void add_offered_collision_classes(LandContentInputs& gates, const LandStartInputs&, std::span<const std::string> offered);

// Pass the merged company and pad tables with the same mounted assets that supplied them.
[[nodiscard]] LandDeployedSellers bind_land_deployed_sellers(const units::UnitTables&, const units::LoadInput&);

// Authored path: derive physical bindings from the land tables; explicit test path stays above.
[[nodiscard]] core::Result<LandStart> build_land_start(
    const Fixture&, const LandStartInputs&, const LandContentInputs&);
// Compile clocks, held attachment and eligible offers into land content. Also return the raw seller inputs.
[[nodiscard]] core::Result<LandStart> build_land_start(
    const Fixture&, const LandStartInputs&, const LandContentInputs&, const units::LoadInput&, LandDeployedSellers&);

// #10887: for the local console host. Bind mounted companies beyond the selected
// forces and pad menus as optional content. Call merge_land_console_types on the
// presentation tables after the pads. Neither function grants permission or adds offers.
[[nodiscard]] core::Result<LandStart> build_land_console_start(const Fixture&, const LandStartInputs&,
    const LandContentInputs&, units::LoadInput load, units::UnitTables& extra, LandDeployedSellers&);
void merge_land_console_types(units::UnitTables& tables, const units::UnitTables& extra);
// The companies of a console extension that can be offered. Transport-only flags are cleared first, as the original
// places every listed member; a member without a land model still drops its company.
void admit_land_console_companies(units::UnitTables& mounted, const std::set<sim::tactical::TypeId>& known,
    const units::UnitTables& paid, const units::UnitTables& pads, const std::vector<std::string>& placement_bodies);

} // namespace eawr::skirmish
