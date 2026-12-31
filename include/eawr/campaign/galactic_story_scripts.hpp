#pragma once

// The Lua side of a galactic campaign's story (WST-53..55, docs/behaviour/walks/gc-story.md): each loaded
// sub-plot that names a `Lua_Script` gets one script instance in the story scheduler, and the plot engine's
// triggers reach it as `Story_Event_Trigger(event)` calls. The engine and its XML events stay in
// sim/galactic/story_engine; this host only loads, starts and feeds the scripts.

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/galactic/types.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace eawr::units { struct GalacticTypeTable; }
namespace eawr::campaign {
class GalacticStoryLink;
class CampaignSetupPlan;
class GameSession;
struct FleetTypeBinding;
struct GalacticWorldImmediateRules;
class GalacticObjectPerception;
class GalacticScriptWorld;

// Instance identities of story scripts. They start far above the AI scheduler's player and plan instances, so the
// two scheduler sets stay disjoint (ADR-012).
inline constexpr std::uint64_t first_story_script_instance = 1'000'000'000;

// WST-90..93: immutable lookup inputs, rebound from loaded factions and the campaign's player table on load.
// The faction database includes names with no registered player. `local_player` is the recorded canonical observer's
// player; multiplayer schedulers deliberately expose no local player (docs/lua-sandbox.md).
struct GalacticObjectQueryCatalog;
struct StoryGuiLookup;

struct GalacticStoryPlayers {
    struct Player {
        sim::galactic::PlayerId id{};
        std::string faction;
        std::string difficulty{"Normal"};
        // #7102: Player.Is_Human by the setup's seats; SWITCH_CONTROL never changes it (WGS-136). A campaign with the seat-control
        // policy answers who controls the faction now instead (WGS-P10).
        bool human{};
        // GA-10: Player.Is_Neutral, the faction's authored Is_Neutral flag.
        bool neutral{};
        // RGC-126: the stored player display name, independent of the faction identifier.
        std::string name{};
        // WST-133: the player has a galactic AI, the only kind FindTarget.Reachable_Target takes.
        bool ai{};
        // WGA-02/WGS-136: the campaign's AI_Player_Control gives the faction an authored AI player type. A human holds one
        // too (SandboxHuman), and Find_Path answers from its point of view. The same on every peer.
        bool ai_player{};
    };
    std::vector<std::string> factions;
    std::vector<Player> players;
    std::optional<sim::galactic::PlayerId> local_player;
    std::vector<std::pair<std::string, sim::galactic::PlanetId>> planets;
    std::vector<std::pair<std::string, sim::galactic::TypeId>> types{};
    // Project deviation (co-op design D5): the one faction every human seat holds in a networked single-player-rules
    // session. Derived from the agreed roster, so it is the same on every peer; a multiplayer scheduler exposes
    // `Find_Player("local")` as this player only, never a per-peer local one.
    std::optional<sim::galactic::PlayerId> shared_local_player{};
    // The session is a multiplayer one: the object-script host then has no per-peer `Find_Player("local")` and its Free_Random
    // uses the synchronised stream (RGC-196). The story host takes the same mode as an argument.
    bool multiplayer{};
    // Authored galactic prices, keyed by the same original-type identities as `types`.
    std::map<sim::galactic::TypeId, sim::math::Fixed> type_build_costs{};
    // WBF-45: Type.Get_Score_Cost_Credits, the authored Score_Cost_Credits of the same identities; absent = 0.
    std::map<sim::galactic::TypeId, sim::math::Fixed> type_score_costs{};
    // GA-20: Type.Get_Tech_Level, the authored Tech_Level of the same identities (placed and unplaced); absent = 0.
    std::map<sim::galactic::TypeId, std::int64_t> type_tech_levels{};
    // GA-12: Type.Get_Combat_Rating, the type's combat power metric (the AI's force estimate reads the same value).
    std::map<sim::galactic::TypeId, script::numeric::LuaNumber> type_combat_ratings{};
    // GA-14: Type.Get_Max_Range and Type.Get_Min_Range, the type's targeting reach values (the AI's type facts hold the same two).
    struct TypeReach { script::numeric::LuaNumber max{}, min{}; };
    std::map<sim::galactic::TypeId, TypeReach> type_reach{};
    // GA-23: Planet.Get_Next_Starbase_Type. Each star base type's level and Next_Level_Base (zero at the end of its chain),
    // and the first star base of the factions the original names one for (keyed by upper-case faction name).
    struct Starbase { sim::galactic::TypeId next{}; std::int64_t level{}; };
    std::map<sim::galactic::TypeId, Starbase> starbases{};
    std::map<std::string, sim::galactic::TypeId, std::less<>> first_starbases{};
    // Every other game-object type the catalog defines (structures, upgrades, markers a script names before any exists in the
    // galaxy), with identities above every placed type's. A script can look such a type up by name and count its objects (none);
    // build costs and combat ratings stay unavailable for it. Filled by assign_unplaced_object_types.
    std::vector<std::pair<std::string, sim::galactic::TypeId>> unplaced_types{};
    // Planet.Get_Type: each planet's original type (name and identity). The identity is the one Find_Object_Type answers for that
    // name (the placed or unplaced identity where one exists, else one above every other source), so the type a planet reports
    // is the type its name looks up. Filled by assign_planet_object_types.
    std::map<sim::galactic::PlanetId, std::pair<std::string, sim::galactic::TypeId>> planet_types{};
    // GA-13: the story scripts' EvaluatePerception. The mounted equations and the campaign facts they read that the
    // completed world does not hold (each planet's normalized authored base income); null equations refuse the call.
    std::shared_ptr<const GalacticObjectPerception> perception{};
    // GOL-17: the lookups of those equations that the script resolver leaves to the AI's perception code; null refuses them.
    std::shared_ptr<const GalacticScriptWorld> script_world{};
    std::uint32_t logical_fps{sim::galactic::galactic_frames_per_second};
    std::map<sim::galactic::PlanetId, script::numeric::LuaNumber> planet_base_income{};
    // WST-133: what the AI's execution routes read beside the completed world (WGA-126..140), and the tolerances of the
    // Low_Threat, Medium_Threat and High_Threat reach policies (FT-09). No fleet distance: a policy that weighs threat finds nothing.
    std::optional<script::numeric::LuaNumber> maximum_fleet_distance{};
    std::map<sim::galactic::PlanetId, script::numeric::LuaNumber> route_z_adjust{};
    std::array<script::numeric::LuaNumber, 3> threat_tolerances{};
    // GOL-11: the type, category and property vocabulary the story scripts' Find_All_Objects_Of_Type filters with. Null when no mounted
    // story or library module names it (the call then stays unbound, as before); the scripted-campaign setup fills it otherwise.
    std::shared_ptr<const GalacticObjectQueryCatalog> object_query_catalog{};
    // SSU-01: each type's authored Base_Level; a type without a row has level 0.
    std::map<sim::galactic::TypeId, std::uint32_t> type_base_levels{};
    std::uint64_t seed{};
    // The campaign's authored name: the map name of the scoring module's Galactic mode-start event (#8532).
    std::string campaign_name{};
    // Optional synchronized view of the active command-bar component and text inventories.
    std::shared_ptr<const StoryGuiLookup> gui_lookup{};
};

struct GalacticObjectQueryType {
    sim::galactic::TypeId id{};
    std::string name;
    std::uint64_t categories{}, properties{};
    bool qualified{true};
    // WTA-36: Type.Is_Hero, asked of the type this one builds.
    bool hero{};
};
struct GalacticObjectQueryCatalog {
    std::map<sim::galactic::TypeId, GalacticObjectQueryType> types;
    std::map<std::string, sim::galactic::TypeId, std::less<>> names;
    std::map<std::string, std::uint64_t, std::less<>> categories, properties;
};
struct GalacticObjectFilter {
    std::optional<sim::galactic::PlayerId> player;
    std::optional<sim::galactic::TypeId> type;
    std::optional<std::uint64_t> categories, properties;
};
// Build the query vocabulary from the mounted type data rather than from
// mod-specific names. Missing loaded types keep their identity but their
// category/property flags remain unavailable. `types` answers Is_Hero (WTA-36); without it no type is a hero.
[[nodiscard]] core::Result<GalacticObjectQueryCatalog> make_galactic_object_query_catalog(
    const units::UnitTables&, std::span<const std::pair<std::string, sim::galactic::TypeId>>,
    std::span<const std::pair<std::string, sim::galactic::TypeId>> unplaced = {}, const units::GalacticTypeTable* types = nullptr);
// Give every active game-object type of the catalog that `players.types` does not name an identity above the placed ones
// (sorted by upper-case name, so every peer derives the same table) and store it in `players.unplaced_types`.
// `id_floor` is the highest type identity any source (plan bindings, planet types, selection content) has handed out; the
// new identities start above both it and every type in `players.types`. A name that `bindings` (the plan's own) already
// identifies keeps that identity. Returns how many names got none because the identities ran out; the caller reports it.
[[nodiscard]] std::size_t assign_unplaced_object_types(std::span<const std::string> names, sim::galactic::TypeId id_floor,
    GalacticStoryPlayers& players, std::span<const FleetTypeBinding> bindings);
[[nodiscard]] std::size_t assign_unplaced_object_types(const data::Catalog& catalog, sim::galactic::TypeId id_floor,
    GalacticStoryPlayers& players, std::span<const FleetTypeBinding> bindings);
// The highest identity the plan's bindings and one identity per planet location can take; fails when they run out.
[[nodiscard]] core::Result<sim::galactic::TypeId> object_type_identity_floor(std::span<const FleetTypeBinding> bindings, std::size_t planets);
// Fills `players.planet_types` from the planets' authored original type names (`players.planets`): a name that already has a
// placed or unplaced identity keeps it; any other distinct name gets the next identity above `id_floor` and every identity in use,
// in sorted name order. Run after assign_unplaced_object_types, with the same floor. Returns how many names got none, as above.
[[nodiscard]] std::size_t assign_planet_object_types(sim::galactic::TypeId id_floor, GalacticStoryPlayers& players);
// RGC-112: parse in authored argument order; the world owner applies this
// immutable filter to its current actor view, including staged births.
[[nodiscard]] core::Result<GalacticObjectFilter> parse_galactic_object_filter(
    const script::authoritative::ValueList&, const GalacticObjectQueryCatalog&);
[[nodiscard]] core::Result<bool> matches_galactic_object_filter(const GalacticObjectFilter&,
    const sim::galactic::CensusObject&, const GalacticObjectQueryType* qualified_flags);
// Query an immutable, identity-ordered actor view. The effect owner supplies
// its projected rows so a script can see births made earlier in its call.
[[nodiscard]] core::Result<script::authoritative::ValueList> query_galactic_object_view(
    std::string_view, const script::authoritative::ValueList&,
    std::span<const sim::galactic::CensusObject>, const GalacticObjectQueryCatalog&, const sim::PartitionExecutor&);
// Extend PR5's world host; staged removals remain private until publication.
// `perception` answers EvaluatePerception for the scripts (GOL-17); without it the call is refused as unavailable.
void add_galactic_object_world_rules(GalacticWorldImmediateRules&, std::shared_ptr<const GalacticObjectQueryCatalog>,
    const sim::PartitionExecutor&, std::shared_ptr<const GalacticObjectPerception> perception = {},
    std::uint32_t logical_fps = sim::galactic::galactic_frames_per_second,
    std::vector<std::pair<std::string, sim::galactic::PlanetId>> planets = {},
    std::shared_ptr<const GalacticScriptWorld> script_world = {});
// #7132: the script removal verb (`galactic.object_despawn`) and the story scripts' Is_Valid query (`galactic.story_object_valid`, GA-15), for the
// story scripts' world host; the object-script rules above add them too.
void add_galactic_despawn_rule(GalacticWorldImmediateRules&);
// The story's Find_All_Objects_Of_Type over the batch's view of the world (SSU-06, RGC-113).
void add_galactic_story_find_all_rule(GalacticWorldImmediateRules&, std::shared_ptr<const GalacticObjectQueryCatalog>);
// WGCH-223: the story scripts' galactic Activate_Ability, over the story batch.
void add_galactic_activate_ability_rule(GalacticWorldImmediateRules&);
// WST-98: the story scripts' Assemble_Fleet, over the story batch.
void add_galactic_assemble_rule(GalacticWorldImmediateRules&);
void add_galactic_owner_rule(GalacticWorldImmediateRules&);
// WST-57: the value a story script's galactic fleet Move_To answers (id: the fleet; aux: the destination planet).
inline constexpr std::uint32_t handle_story_movement = 22;
// WST-133: the AI target a story script's FindTarget.Reachable_Target answers (id: its planet). A kind of its own: the AI's
// target handles carry identities of the AI engine.
inline constexpr std::uint32_t handle_story_ai_target = 23;
// WGCH-94: the neutralizer a scoring script's Galactic_Neutralized_Event receives (id: its owner's player id, aux: its
// type). The hero is gone by the time the script runs, so the handle keeps what scripts ask of it, Get_Owner and Get_Type.
inline constexpr std::uint32_t handle_story_neutralizer = 24;
// WGEP-131/132, WGP-104: what a scoring call says about one of its objects (a planet, a created or a destroyed object) at the moment
// the engine raised it. The call runs in the next story service, when the object may be gone or owned by another player. While it
// runs, the object methods Is_Valid, Get_Owner, Get_Type, Get_Game_Scoring_Type and Get_Final_Blow_Player answer these facts.
struct ScoringCallFact {
    sim::EntityId object{};
    sim::galactic::PlayerId owner{}, killer{}; // killer zero: not said
    sim::galactic::TypeId type{};              // zero: not said
};
// WST-57: the story scripts' galactic fleet Move_To, its movement block's polls and Invade, over the story batch.
// `conflict_pending` is true while a space or land battle is pending or running anywhere: a block then holds its fleet.
// Invade answers the planet and the fleet's transports (or a warning); the order itself is a story command (verb_story_invade).
void add_galactic_fleet_move_rules(GalacticWorldImmediateRules&, std::function<bool()> conflict_pending);

// Mounted GameObject modules and their authored type bindings. This inventory
// is independent of story plots and of the galactic AI scheduler.
class GalacticObjectScripts final {
public:
    // An object script's instance is its actor id in this separate namespace (AI and story hosts use lower instances).
    static constexpr std::uint64_t instance_base = std::uint64_t{1} << 40;
    [[nodiscard]] static core::Result<std::shared_ptr<const GalacticObjectScripts>> load(
        const vfs::Vfs&, std::span<const std::pair<sim::galactic::TypeId, std::string>> scripts,
        std::span<const std::pair<sim::galactic::TypeId, std::string>> type_names = {});
    [[nodiscard]] const std::map<sim::galactic::TypeId, std::string>& types() const noexcept { return types_; }
    // #9050: the XML names of the types that carry a script, for log lines only (never part of the fingerprint or a save).
    [[nodiscard]] const std::map<sim::galactic::TypeId, std::string>& type_names() const noexcept { return type_names_; }
    [[nodiscard]] const script::ScriptModules& modules() const noexcept { return modules_; }
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept { return notes_; }
    // The mounted perception equations the scripts may evaluate (GOL-17); null when no script is attached.
    [[nodiscard]] const std::shared_ptr<const GalacticObjectPerception>& perception() const noexcept { return perception_; }
    [[nodiscard]] std::string fingerprint() const;
    [[nodiscard]] core::Result<script::authoritative::ScriptScheduler> create_scheduler(
        script::authoritative::SessionConfig) const;
    // The attachments the actor records ask for, in actor order (a pure function of the records and this content).
    [[nodiscard]] core::Result<std::vector<script::authoritative::ObjectScript>> attachments(
        std::span<const sim::galactic::CensusObject>, const sim::PartitionExecutor&) const;
    // attachments(), then the scheduler's reconcile of them.
    [[nodiscard]] core::Result<std::vector<script::authoritative::ScriptDiagnostic>> reconcile(
        script::authoritative::ScriptScheduler&, std::span<const sim::galactic::CensusObject>,
        const sim::PartitionExecutor&) const;
    [[nodiscard]] core::Result<script::authoritative::ServiceReport> service(
        script::authoritative::ScriptScheduler&, std::uint64_t galactic_frame,
        const sim::PartitionExecutor&) const;
    // #9050: prefix each object script diagnostic with its script module and the type's XML name. The object id and the
    // tick stay in the row's own fields, so the publisher can still count one fault of many objects as one line.
    // `actors` ascending by id. Log text only.
    void describe_diagnostics(std::vector<script::authoritative::ScriptDiagnostic>&,
        std::span<const sim::galactic::CensusObject> actors) const;

private:
    std::map<sim::galactic::TypeId, std::string> types_;
    std::map<sim::galactic::TypeId, std::string> type_names_;
    script::ScriptModules modules_;
    std::vector<std::string> notes_;
    std::shared_ptr<const GalacticObjectPerception> perception_;
};

// #9050: the published lines of a step's object script diagnostics. The same code and text from several objects is one line
// with a count; each line names its first object (lowest id) and that row's tick. Log text only.
[[nodiscard]] std::vector<core::Diagnostic> publish_object_script_diagnostics(
    std::span<const script::authoritative::ScriptDiagnostic> rows);

// Resolve the same authored attachments without constructing an AI runtime.
[[nodiscard]] core::Result<std::shared_ptr<const GalacticObjectScripts>> load_world_object_scripts(
    const vfs::Vfs&, const data::Catalog&, const CampaignSetupPlan&);
[[nodiscard]] core::Result<std::shared_ptr<const GalacticObjectScripts>> load_world_object_scripts(
    const vfs::Vfs&, const data::Catalog&, std::span<const FleetTypeBinding>);

// Bind the engine primitives used by data-authored GameObject libraries. The
// caller installs the authoritative immediate-effect owner before attachment.
[[nodiscard]] core::Result<void> register_galactic_object_bindings(
    script::authoritative::ScriptScheduler&, const GalacticStoryPlayers&, const std::shared_ptr<GalacticStoryLink>& = {},
    script::authoritative::GlobalValueReader = {});
using GalacticObjectEffectsFactory = std::function<core::Result<std::shared_ptr<script::authoritative::ImmediateEffectHost>>(
    sim::galactic::GalacticSession&, const sim::PartitionExecutor&)>;
[[nodiscard]] std::shared_ptr<script::authoritative::GalacticObjectScriptEngine> make_galactic_object_engine(
    std::shared_ptr<const GalacticObjectScripts>, GalacticObjectEffectsFactory = {},
    std::size_t max_instances = sim::galactic::galactic_max_objects);
// Fresh setup and checkpoint reconstruction are world-owned; neither requires
// a native AI adapter. The same bound content/link must be supplied on restore.
[[nodiscard]] core::Result<void> configure_world_object_scripts(GameSession&,
    std::shared_ptr<const GalacticObjectScripts>, const std::shared_ptr<GalacticStoryLink>&,
    GalacticObjectEffectsFactory, std::size_t max_instances = sim::galactic::galactic_max_objects);
[[nodiscard]] core::Result<void> install_world_object_scripts(GameSession&,
    std::shared_ptr<const GalacticObjectScripts>, script::authoritative::SessionConfig,
    const GalacticStoryPlayers&, const std::shared_ptr<GalacticStoryLink>&,
    GalacticObjectEffectsFactory, std::size_t max_instances = sim::galactic::galactic_max_objects);

// Immutable content of one campaign start: the pinned script modules and which sub-plot runs which one.
class GalacticStoryScripts final {
public:
    struct Entry {
        std::string subplot;   // the sub-plot file name as written (the plot engine's key)
        std::string script;    // the authored `Lua_Script` text
        std::string module;    // logical module path; empty when the script text names nothing
        std::uint64_t instance{};
    };

    // Reads every Library and Story module of the mounted data (a script may require any of them) and binds
    // each scripted sub-plot, in sub-plot order, to the Story-directory module of its `Lua_Script`. A script
    // that names no module of the mounted data is listed in notes(); its sub-plot simply runs no Lua.
    [[nodiscard]] static core::Result<std::shared_ptr<const GalacticStoryScripts>> load(
        const vfs::Vfs&, std::span<const sim::galactic::story::SubPlotDef>);

    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }
    [[nodiscard]] const script::ScriptModules& modules() const noexcept { return modules_; }
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept { return notes_; }
    // #7073: what the effective scoring module's Base_Definitions set through GlobalValue.Set, once, in its own fresh script
    // instance (FS-44: a fresh scoring attachment runs the definitions before any plot script exists). Filled when a story
    // scheduler is made from this content (`create_galactic_story_scheduler`), because the definitions look up the campaign's
    // object types (a mod's MOD_ID comes from a dummy type). The story scripts read these as the registry's starting values, so
    // a plot's own chunk and Base_Definitions already see them; a write by any script replaces the value. Empty when no module
    // is named or authored, or it sets nothing. Its `main`/service is not started (#7075).
    [[nodiscard]] const std::map<std::string, script::authoritative::Value>& initial_globals() const noexcept { return initial_globals_; }
    // #9324: the scoring module's resident instance in the campaign story scheduler (the engine calls its handlers by name for the
    // whole campaign, e.g. Reset_Tactical_Stats when an auto-resolve begins; its globals persist across those calls). The id is
    // fixed, below every plot instance; absent (0) when no module is named or authored.
    [[nodiscard]] std::uint64_t scoring_instance() const noexcept { return scoring_module_.empty() ? 0 : first_story_script_instance; }
    [[nodiscard]] std::size_t immediate_instance_limit() const noexcept {
        const auto count = entries_.size() + (scoring_instance() != 0 ? 1 : 0);
        return count == 0 ? 1 : count;
    }
    [[nodiscard]] const std::string& scoring_module() const noexcept { return scoring_module_; }
    // #9324: the campaign runs Lua in its story scheduler: a plot script, or the scoring module alone (a scoring-only campaign).
    [[nodiscard]] bool runs_scripts() const noexcept { return !entries_.empty() || !scoring_module_.empty(); }
    [[nodiscard]] const script::ScriptModules& scoring_modules() const noexcept { return scoring_modules_; }
    // Notes of that run (a fault in the definitions), listed by name; start_galactic_story_scripts adds them to its notes.
    [[nodiscard]] const std::vector<std::string>& scoring_notes() const noexcept { return scoring_notes_; }
    // Runs the pinned scoring module's definitions once for a scheduler about to be made (called by the factory; deterministic in
    // the content and the players). Replaces initial_globals() and scoring_notes().
    void evaluate_scoring_definitions(const script::authoritative::SessionConfig& base, bool multiplayer, const GalacticStoryPlayers& players,
        script::authoritative::GalacticSnapshotReader reader = {}) const;
    // True when any pinned module names Spawn_Unit, Prevent_AI_Usage or Give_Money (a lexical scan at load, comments included, so
    // it only errs toward true). Only such a campaign runs its story instances through the ordered native shadow;
    // every other campaign keeps the partitioned story service and its previous hashes.
    [[nodiscard]] bool uses_immediate_effects() const noexcept { return uses_immediate_effects_; }
    // GA-13: a mounted story or library module names EvaluatePerception, so the story host needs the perception equations.
    [[nodiscard]] bool uses_perception() const noexcept { return uses_perception_; }
    // A mounted story or library module names Find_All_Objects_Of_Type, so the story host needs the object query vocabulary.
    [[nodiscard]] bool uses_object_query() const noexcept { return uses_object_query_; }
    // docs/ui/tray-lua-api.md, by the same lexical scan: a mounted story or library module names EawrTray, or one of the
    // two functions a mod defines. Without the name the engine queues no call and the HUD sends no refresh order.
    [[nodiscard]] bool uses_tray() const noexcept { return uses_tray_; }
    [[nodiscard]] bool uses_tray_click() const noexcept { return uses_tray_click_; }
    [[nodiscard]] bool uses_tray_refresh() const noexcept { return uses_tray_refresh_; }
    // The entry of the sub-plot with this file name, or null.
    [[nodiscard]] const Entry* find(std::string_view subplot) const noexcept;
    // The sub-plot file names of these script instances (ascending IDs in, document order out; unknown IDs are skipped).
    [[nodiscard]] std::vector<std::string> subplots_of(std::span<const std::uint64_t> instances) const;
    // Stable text over module paths and bytes and the sub-plot bindings, for the content identity.
    [[nodiscard]] std::string fingerprint() const;

private:
    // Pins the scoring module named by the effective Game_Scoring_Script_Name and the Miscellaneous modules it may require; an absent
    // constant or module is not an error.
    [[nodiscard]] static core::Result<void> pin_scoring_module(const vfs::Vfs&, GalacticStoryScripts&);

    std::vector<Entry> entries_;
    script::ScriptModules modules_;
    std::vector<std::string> notes_;
    std::string scoring_module_;                          // logical path of the pinned scoring module, empty when none
    script::ScriptModules scoring_modules_;  // the Miscellaneous modules pinned for that run
    mutable std::map<std::string, script::authoritative::Value> initial_globals_;
    mutable std::vector<std::string> scoring_notes_;
    bool uses_immediate_effects_{};
    bool uses_perception_{};
    bool uses_object_query_{};
    bool uses_tray_{};
    bool uses_tray_click_{};
    bool uses_tray_refresh_{};
};

// What the story scripts reach in the plot engine while a campaign runs (WST-37, WST-49, WST-55, WST-56): Get_Story_Plot
// and the event edits, Story_Event, and the TRIGGER_AI flags Check_Story_Flag reads. The scheduler is built before the
// game session exists, so the scripts hold this empty link and `bind` fills it at install, before the first step. A
// link that was never bound answers "no plot engine" to the plot calls and "not set" to every flag.
class GalacticStorySink {
public:
    virtual ~GalacticStorySink() = default;
    // Commits one plot edit, a broadcast notification and a flag clear to the plot engine; the flag read.
    [[nodiscard]] virtual core::Result<void> plot(const sim::galactic::story::PlotCommand&) = 0;
    [[nodiscard]] virtual core::Result<void> notify(const sim::galactic::story::TextNotice&) = 0;
    virtual void clear_flag(sim::galactic::story::Player, std::uint64_t planet, std::string_view name) = 0;
    [[nodiscard]] virtual bool flag(sim::galactic::story::Player, std::uint64_t planet, std::string_view name) const = 0;
};

// WST-55/57: the verb of a story script's Invade (arguments: the planet, the table of transports). Not a seat order: the link's
// commit lands it at the call's place among the script's Story_Events and plot edits, so an event before it can arm the mission
// that takes the landing over, and one after it cannot.
inline constexpr std::string_view verb_story_invade = "galactic.story_invade_order";
// Who lands it: the local player's invasion order for the transports, journaled. True when an invasion was queued.
using GalacticStoryInvasion = std::function<core::Result<bool>(sim::galactic::PlanetId, std::span<const sim::EntityId>)>;

// legacy #6634: the verb a story script's Letter_Box_In / Letter_Box_Out stages (arguments: "in" or "out", then the seconds as
// text). Not a plot-engine verb: the session turns it into a local presentation request for the plot owner's seat, in the
// ordered commit of the story service (see GameSession::connect_story_link).
inline constexpr std::string_view verb_letter_box = "galactic.letter_box";
inline constexpr std::string_view verb_stop_all_music = "galactic.stop_all_music";
// OPC-23: a story script's Resume_Mode_Based_Music, presented like the stop (no arguments).
inline constexpr std::string_view verb_resume_mode_music = "galactic.resume_mode_music";
// Transient story GUI output; the session routes it to the calling plot's owner.
inline constexpr std::string_view verb_story_gui = "galactic.story_gui";
// GOL-21: a story script's particle object on a planet or object (arguments: the object's identity, the upper-case type name).
// Presentation only: the session publishes it beside the step, outside the world, saves and hashes.
inline constexpr std::string_view verb_particle_attach = "galactic.particle_attach";
// WGUI-115: an object or story script's Game_Message (argument: the text key). Presentation only, like the particle requests.
inline constexpr std::string_view verb_game_message = "galactic.game_message";
// WGUI-104: player.Enable_Advisor_Hints(mode, flag) as a presentation request {player handle, mode name, flag}.
inline constexpr std::string_view verb_advisor_hints = "galactic.advisor_hints";
// The story host's per-instance, per-service bound on staged commands and on staged presentation requests (GUI requests count after
// coalescing: one per call kind and component). A bound against a runaway loop, not a rule: past it commands end the script's service
// with a named quota fault and presentation requests are dropped with one warning per service. The Tactics Reborn selector menu stages
// 5,564 story commands in its busiest service (headless walk of its menu campaign), so the bound is about six times that.
inline constexpr std::uint32_t story_staged_limit = 32'768;

// #7132: the verb a story script's Player.Set_Tech_Level / Lock_Tech / Unlock_Tech stages. Arguments (all text): the story reward type
// the effect is (SET_TECH_LEVEL, LOCK_TECH, UNLOCK_TECH), the owning player's id, then the first and second parameter
// (a faction and a level, or a type name, or empty). The session applies it through the story reward provider, in the step's ordered
// commit; SET_TECH_LEVEL is that story reward held at the player's maximum, LOCK_TECH and UNLOCK_TECH only move the type between the
// player's lock lists. The scripts never write the state themselves.
inline constexpr std::string_view verb_story_effect = "galactic.story_effect";

class GalacticStoryLink final {
public:
    GalacticStoryLink();
    ~GalacticStoryLink();
    GalacticStoryLink(const GalacticStoryLink&) = delete;
    GalacticStoryLink& operator=(const GalacticStoryLink&) = delete;
    // Before the first step only: the scripts read the link from the service threads without a lock.
    void bind(std::span<const sim::galactic::story::SubPlotDef> definitions, std::unique_ptr<GalacticStorySink> sink);
    void set_invasion(GalacticStoryInvasion);
    // Asked before the owner above: a replay has landed the order from its journal already, so it only tells the plots of the
    // landing at the order's place among the script's events. True when the order needs no landing of its own.
    void set_repeated_invasion(GalacticStoryInvasion);
    // The ordered commit of the commands the scripts staged in one service (see ScriptedGalacticSession::
    // set_story_command_committer). Consumes the story verbs it commits, in command order.
    [[nodiscard]] core::Result<void> commit(script::authoritative::ServiceReport&) const;
    struct Impl;
    [[nodiscard]] Impl& impl() const noexcept { return *impl_; }
private:
    std::unique_ptr<Impl> impl_;
};

// The story scheduler of a galactic campaign: the content's modules pinned, the Library and Story directories on
// the script path, Find_Player (WST-90..94), DiscreteDistribution, GameRandom and GameRandom.Free_Random (RGC-190..199) bound, and every other
// galactic engine function this host does not implement bound to a named EAWR-SCRIPT-0215 fault. `base` supplies seed
// and clock. `multiplayer`: the game mode is a multiplayer one (RGC-196: Free_Random uses the synchronised stream).
[[nodiscard]] core::Result<script::authoritative::ScriptScheduler> create_galactic_story_scheduler(
    const GalacticStoryScripts&, script::authoritative::SessionConfig base, bool multiplayer = false,
    const GalacticStoryPlayers& players = {}, script::authoritative::GalacticSnapshotReader = {},
    script::authoritative::GlobalValueReader = {}, const std::shared_ptr<GalacticStoryLink>& link = {},
    const std::shared_ptr<std::map<std::string, script::authoritative::Value>>& deferred_seed = {});

// A fresh campaign start: one instance per bound sub-plot, then the engine's initialization events
// (`Base_Definitions`, then the `main` thread) for the first service. A script whose chunk fails is left out and
// its reason appended to `notes`; the campaign goes on without it.
[[nodiscard]] core::Result<void> start_galactic_story_scripts(
    script::authoritative::ScriptScheduler&, const GalacticStoryScripts&, std::vector<std::string>& notes,
    const std::string& campaign_name = {});

// #9324: queue one call of the scoring module's resident instance (the engine calls its handlers by name; its state persists in the
// story scheduler, saved and restored with it). It runs in the story scheduler's next service, its GlobalValue writes and
// commands through that service's normal commit. No module, no resident instance (a save from before it) or no such handler:
// nothing happens. `sequence` is the caller's strictly increasing event counter.
[[nodiscard]] core::Result<void> submit_galactic_scoring_call(script::authoritative::ScriptScheduler&, const GalacticStoryScripts&,
    std::string event, script::authoritative::ValueList arguments, std::uint64_t& sequence, std::span<const ScoringCallFact> facts = {});

// WST-20 (3)/55: deliver the plot engine's callbacks. `definitions` is the engine's sub-plot table the calls index.
// A call for a sub-plot whose script is not running (never started, finished or detached) is dropped.
// `sequence` is the caller's strictly increasing event counter.
[[nodiscard]] core::Result<void> forward_galactic_story_calls(script::authoritative::ScriptScheduler&,
    const GalacticStoryScripts&, std::span<const sim::galactic::story::SubPlotDef> definitions,
    std::span<const sim::galactic::story::ScriptCall> calls, std::uint64_t& sequence);

// docs/ui/tray-lua-api.md: queue one tray callback (EawrTray_On_Click or EawrTray_On_Refresh) for every running script
// of a sub-plot `player` owns, in sub-plot order. It runs in the story scheduler's next service, which is this step's
// when the call is queued while the step's orders execute, so a paused galaxy needs no second order. A script that does
// not define the function ignores it.
[[nodiscard]] core::Result<void> forward_galactic_tray_call(script::authoritative::ScriptScheduler&,
    const GalacticStoryScripts&, std::span<const sim::galactic::story::SubPlotDef> definitions, sim::galactic::PlayerId player,
    std::string_view callback, const script::authoritative::ValueList& arguments, std::uint64_t& sequence);

} // namespace eawr::campaign
