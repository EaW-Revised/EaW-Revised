#pragma once

// Host state of the FoC tactical AI shared by the bindings and the engine side (#79, #449):
// the completed tick as the scripts read it, and the host's static tables. Private to
// eawr_script_foc.

#include "eawr/script/foc/tactical_ai.hpp"
#include "story_plot_bindings.hpp"
#include "ai_equations.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "ai_world.hpp"
#include "ai_find_target.hpp"

#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/world.hpp"

#include <unordered_map>
#include <algorithm>
#include <atomic>
#include <bit>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::script::foc {
namespace ai {
class Engine;
}
namespace detail {

namespace tactical = sim::tactical;
namespace math = sim::math;
using authoritative::Binding;
using authoritative::BindingContext;
using authoritative::Handle;
using authoritative::ScriptEvent;
using authoritative::ScriptScheduler;
using authoritative::Value;
using authoritative::ValueList;
using numeric::LuaNumber;

inline core::Diagnostic make_error(std::string_view code, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(code);
    diagnostic.message = std::move(message);
    return diagnostic;
}

inline core::Result<ValueList> fail(std::string message) {
    return core::Result<ValueList>::failure(make_error(authoritative::codes::invalid_request, std::move(message)));
}

inline core::Result<ValueList> fail_turn_read(std::string message) {
    return core::Result<ValueList>::failure(make_error(authoritative::fatal_binding_failure, std::move(message)));
}

inline core::Result<ValueList> none() { return core::Result<ValueList>::success(ValueList{}); }

// L-61: a script error the original raises. The call reports it, sets the script's exit flag and answers nothing; the
// thread runs on to its yield or return, no other thread of the script is pumped after it, and the script then ends.
inline core::Result<ValueList> script_error_exit(authoritative::BindingContext& context, std::string message) {
    context.report(authoritative::codes::invalid_request, std::move(message));
    context.request_exit();
    return none();
}

inline core::Result<ValueList> one(Value value) {
    ValueList values;
    values.push_back(std::move(value));
    return core::Result<ValueList>::success(std::move(values));
}

inline Value boolean(bool value) { return Value{value}; }
inline Value number(LuaNumber value) { return Value::number(value); }
inline Value handle(std::uint32_t kind, std::uint64_t id) { return Value{Handle{kind, id}}; }

inline std::string upper(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    }
    return out;
}

// RGC-113: the planets by upper-cased authored name for FindPlanet in the galactic AI hosts; a repeated name answers the
// newest planet (identities are given in creation order).
template<class Planets>
[[nodiscard]] std::shared_ptr<const std::map<std::string, std::uint64_t>> newest_planets_by_name(const Planets& planets) {
    auto out = std::make_shared<std::map<std::string, std::uint64_t>>();
    for (const auto& [name, id] : planets) {
        const auto found = out->emplace(upper(name), id);
        if (!found.second && found.first->second < id) found.first->second = id;
    }
    return out;
}

inline const Handle* as_handle(const Value& value, std::uint32_t kind) {
    const auto* found = std::get_if<Handle>(&value.data);
    return found != nullptr && found->kind == kind ? found : nullptr;
}

inline const std::string* as_text(const Value& value) { return std::get_if<std::string>(&value.data); }

// ---- Host state shared by the bindings and the engine -------------------------------------

// One friendly entry of a contrast list: a category mask or an exact type, and its weight.
struct ContrastEntry {
    std::uint64_t category_bits{};
    std::optional<tactical::TypeId> type;
    LuaNumber weight{};
};

// GOL-22: the reads of a host that has no goal system, the one world scripts run evaluator scripts in. The caller of the
// running evaluation answers them from the completed world.
struct WorldScriptReads {
    virtual ~WorldScriptReads() = default;
    [[nodiscard]] virtual std::optional<Value> global_value(const std::string& name) const = 0;
    // `object`: the game object passed as the target, zero without one.
    [[nodiscard]] virtual std::optional<ai::Real> perception(const std::string& equation, tactical::PlayerId,
        std::uint64_t object) const = 0;
};

// TL-28: what a script waits on after an object's Move_To, Attack_Move, Guard_Target, Attack_Target or Turn_To_Face.
struct OrderBlock {
    sim::EntityId object{}; // as the script named it: an entity ID or a script reference
    tactical::PlayerId owner{};
    sim::EntityId target{}; // the order's target object, zero for a point
    tactical::PlayerId target_owner{};
    std::uint64_t tick{};   // the service that gave the order; the battle runs it in the next tick
    std::uint64_t before{}; // the object's order stamp at that service
    std::uint64_t issued{}; // this order's stamp, zero until it ran
    std::uint64_t ended{};  // the tick it finished at, zero while it waits
};
// A finished block answers its Result this long; then it is forgotten and still counts as finished.
inline constexpr std::uint64_t order_block_result_ticks = 900;

struct Host {
    AiSetup setup;
    // Written serially by the engine between services; the bindings only read it.
    std::map<std::uint64_t, OrderBlock> order_blocks;
    // SOS-46: immutable after preparation; rejected roots never get attachment retries.
    std::set<std::string> omitted_object_scripts;
    // HA-03: the objects whose attached script has ended (SOS-31) or never started, ascending. Rebuilt from the scheduler by
    // every service_objects, before the goals select units; never saved.
    std::vector<sim::EntityId> ended_object_scripts;
    bool ai_suspended{}; // FD-72: ordered host gate, never written from a Lua worker.
    bool suspension_used{};
    bool in_object_turn{}; // bindings read staged rows; completed-world queries trip a diagnostic
    // #10229: the serial round of an object turn (ScriptScheduler::service_turn's serial continuation): the instances that
    // suspended at EvaluatePerception finish alone, in ascending instance order. Written only by the turn's serial scope.
    bool object_turn_serial_round{};
    // The view the last barrier built, which the object turn replaces with its staged rows for the partitioned phase. The
    // serial round evaluates perception on it, as the AI turn that built the threat grid did. Set for the turn only.
    std::shared_ptr<const WorldView> completed_view;
    mutable std::atomic<bool> rejected_turn_read{false};
    // True while the main script scheduler services its (partitioned) instances; perception that
    // runs serial-only Lua (Script_* evaluators, #1702) refuses then.
    mutable std::atomic<bool> script_service_active{false};
    [[nodiscard]] bool allow_dynamic_read() const noexcept {
        if (!in_object_turn) return true;
        rejected_turn_read.store(true, std::memory_order_relaxed);
        return false;
    }
    std::shared_ptr<const ai::World> ai_world;
    // FT-05/07: immutable selected-manager/source/execution queries during Lua.
    std::shared_ptr<const ai::FindTargetQueries> find_target_queries;
    // Ordered native owner only. Partitioned Lua bindings must retain the
    // immediate-action scheduler seam rather than mutate this capability.
    std::shared_ptr<galactic_ai::Actions> galactic_execution;
    // WST-56: the loaded plots and the sink for Lua plot requests; null where no plot engine is hosted. Set by the
    // campaign before the first service and then only read.
    std::shared_ptr<const StoryPlotLink> story_plots;
    // The galactic planets by upper-cased authored name (the newest, highest ID of a repeated name), for FindPlanet in the galactic
    // AI hosts. Null in a battle, which answers FindPlanet from its own objects. Set by the campaign before the first
    // service and then only read.
    std::shared_ptr<const std::map<std::string, std::uint64_t>> galactic_planets_by_name;
    // SAE-02/03: borrowed immutable world during the barrier's script service.
    const tactical::TacticalSession* world{};
    std::shared_ptr<const tactical::TacticalSnapshot> snapshot;
    // Looked up per object and evaluation (never iterated): a hash table, not an ordered tree (TR has thousands of types).
    std::unordered_map<tactical::TypeId, const AiType*> types;
    std::map<std::string, const AiType*, std::less<>> types_by_name;
    std::map<tactical::PlayerId, const AiPlayer*> players;
    // Enemy category bit -> friendly weights (FH-30).
    std::map<std::uint64_t, std::vector<ContrastEntry>> contrast;
    // The enemy categories in EnemyContrastTypes order (PL-31).
    std::vector<std::uint64_t> contrast_order;
    // Written serially by the engine before each service; the bindings only read it.
    std::shared_ptr<const WorldView> view;
    // The goal system engine (#449); null when only the freestore runs. The bindings only read it.
    const ai::Engine* engine{};
    // GOL-22: set only in a world script's evaluator host, for the length of one evaluation; null everywhere else.
    const WorldScriptReads* world_reads{};
    std::map<tactical::PlayerId, math::Fixed> credit_changes; // current barrier's ordered wallet changes
    // TSW-07: the super weapon objects one script instance already asked to fire in its current tick, so a second call in
    // that tick answers false. Keyed by instance and written only by that instance's own calls; the lock covers the map.
    struct TswStaged {
        std::uint64_t tick{};
        std::set<sim::EntityId> units;
    };
    mutable std::mutex tsw_staged_lock;
    mutable std::map<std::uint64_t, TswStaged> tsw_staged;
    // True the first time `instance` asks for `unit` in `tick`, false when it already did.
    [[nodiscard]] bool stage_tsw_once(std::uint64_t instance, std::uint64_t tick, sim::EntityId unit) const {
        const std::scoped_lock lock(tsw_staged_lock);
        auto& entry = tsw_staged[instance];
        if (entry.tick != tick) entry = TswStaged{tick, {}};
        return entry.units.insert(unit).second;
    }
    void clear_barrier_state() {
        credit_changes.clear();
    }
    // S-T3b: raw wallet changes staged by player turns that have not committed yet (stacked reads); zero
    // outside the engine's player loop. The engine answers and counts reads of other players' deltas.
    [[nodiscard]] std::int64_t uncommitted_credits(tactical::PlayerId id) const noexcept;

    [[nodiscard]] bool object_script_omitted(const AiType& value) const {
        return !omitted_object_scripts.empty() && omitted_object_scripts.contains(
            "Data/Scripts/GameObject/" + upper(value.lua_script) + ".lua");
    }
    // Take_Damage(amount, hardpoint): the type with the LOWEST TypeId whose hardpoint list names `wanted` (upper case), and
    // the mesh of its first such hardpoint. `types` is a hash table, so the order is taken from the ids, never the iteration.
    [[nodiscard]] std::optional<std::string> hardpoint_mesh(const std::string& wanted) const {
        const AiType* best{};
        tactical::TypeId best_id{};
        std::size_t best_index{};
        for (const auto& [id, candidate] : types) {
            if (best != nullptr && id >= best_id) continue;
            for (std::size_t i = 0; i < candidate->hardpoint_ids.size(); ++i)
                if (candidate->hardpoint_ids[i] == wanted) { best = candidate; best_id = id; best_index = i; break; }
        }
        if (best == nullptr) return std::nullopt;
        return best->hardpoint_meshes[best_index];
    }
    [[nodiscard]] const AiType* type(tactical::TypeId id) const {
        const auto found = types.find(id);
        return found == types.end() ? nullptr : found->second;
    }
    [[nodiscard]] const tactical::EconomyView* economy(tactical::PlayerId id) const {
        if (!allow_dynamic_read()) return nullptr;
        if (ai_world) return ai_world->account(id);
        if (!snapshot) return nullptr;
        for (const auto& account : snapshot->economy()) if (account.player == id) return &account;
        return nullptr;
    }
    [[nodiscard]] math::Fixed credits(tactical::PlayerId id) const {
        const auto* account = economy(id);
        if (account == nullptr) return {};
        const auto change = credit_changes.find(id);
        return math::Fixed::from_raw(account->credits.raw()
            + (change != credit_changes.end() ? change->second.raw() : 0)
            + uncommitted_credits(id));
    }
    [[nodiscard]] bool neutral(tactical::PlayerId id) const {
        const auto found = players.find(id);
        return found != players.end() && found->second->neutral;
    }
    std::set<std::string> switch_types; // validated against the frozen battle data
    std::set<tactical::PlayerId> switch_pending; // AiSetup::switch_players the plot has not switched yet (WGS-136)
    // A seat holds the faction: it took it over, or its human has not left the battle yet (MP-37). The AI does not play it.
    [[nodiscard]] bool ai_controller_taken(tactical::PlayerId id) const {
        if (std::find(setup.departure_players.begin(), setup.departure_players.end(), id) != setup.departure_players.end()) {
            if (world == nullptr) return true;
            const auto left = world->basic_ai_players(); // changes only at the world's tick commit, between the turns and the script service
            if (std::find(left.begin(), left.end(), id) == left.end()) return true;
        }
        if (snapshot && snapshot->controller_policy()) {
            for (const auto& row : snapshot->controller_policy()->factions)
                if (row.player == id && row.mode != tactical::FactionController::ai) return true;
        }
        return false;
    }
    [[nodiscard]] bool ai_admitted(tactical::PlayerId id) const {
        if (ai_controller_taken(id) || switch_pending.contains(id)) return false;
        const auto start = setup.player_ai_start_ticks.find(id);
        return start == setup.player_ai_start_ticks.end() || start->second == 0
            || (view != nullptr && start->second <= view->tick);
    }
    [[nodiscard]] bool ai(tactical::PlayerId id) const {
        const auto found = players.find(id);
        return found != players.end() && found->second->ai && ai_admitted(id);
    }
    [[nodiscard]] bool enemy(tactical::PlayerId a, tactical::PlayerId b) const {
        if (neutral(a) || neutral(b)) return false;
        if (snapshot && world && (!world->combat().campaign_relations.empty() || !world->combat().script_stances.empty()))
            return tactical::players_hostile(snapshot->players(), a, b, &world->combat());
        return !allied(a, b);
    }
    [[nodiscard]] bool allied(tactical::PlayerId a, tactical::PlayerId b) const {
        if (snapshot && world && (!world->combat().campaign_relations.empty() || !world->combat().script_stances.empty()))
            return tactical::players_allied(snapshot->players(), a, b, &world->combat());
        const ViewPlayer* left = view->player(a);
        const ViewPlayer* right = view->player(b);
        return left != nullptr && right != nullptr && left->team == right->team;
    }
};

// Ordinary completed-view reads remain available without the opt-in provider.
// Once installed, private GC writes are consulted before that view.
inline core::Result<ValueList> galactic_immediate_query(BindingContext& context, const Host& host,
    std::string_view name, const ValueList& arguments) {
    if (!host.ai_world || host.ai_world->goal_mode() != "GALACTIC") return none();
    auto result = context.query_immediate(name, arguments);
    if (!result && result.error().code == authoritative::codes::missing_api) return none();
    return result;
}

struct PendingScope;
inline const ViewUnit* pending_unit(const Host& host, sim::EntityId id);

// A committed object by ID or script reference, else (inside a binding call) one of the caller's own staged creations.
inline const ViewUnit* unit_by_id(const Host& host, const sim::EntityId id) {
    if (const ViewUnit* unit = host.view->find(id)) return unit;
    return (id & tactical::script_creation_namespace) != 0 ? pending_unit(host, id) : nullptr;
}

// TL-27: a script's engine-only order on an object (its owner, visibility, position, flags) goes out in the owner's name
// when the owner is commandable, else in the first commandable player's name. These orders do not check who owns the
// object. (A background side issues its unit orders itself.)
inline tactical::PlayerId script_issuer(const Host& host, const tactical::PlayerId owner) {
    if (host.world == nullptr) return owner;
    const auto players = host.world->players();
    if (std::any_of(players.begin(), players.end(), [&](const tactical::Player& entry) { return entry.player_id == owner && entry.commandable(); }))
        return owner;
    const auto first = std::find_if(players.begin(), players.end(), [](const tactical::Player& entry) { return entry.commandable(); });
    return first == players.end() ? owner : first->player_id;
}

// SSU-08: the name a script's unit creation goes out in: the name its object's engine-only orders use (script_issuer), so
// the battle, which runs a tick's commands by issuer first, runs those orders after it. A player that has quit issues
// nothing, so then the first commandable player that has not; none when there is no such player.
inline std::optional<tactical::PlayerId> script_creation_issuer(const Host& host, const tactical::PlayerId owner) {
    if (host.world == nullptr) return owner;
    const auto quits = host.snapshot ? host.snapshot->quits() : std::span<const tactical::PlayerQuit>{};
    const auto active = [&](const tactical::Player& entry) {
        return entry.commandable()
            && std::none_of(quits.begin(), quits.end(), [&](const tactical::PlayerQuit& quit) { return quit.player == entry.player_id; });
    };
    const auto players = host.world->players();
    const auto issuer = script_issuer(host, owner);
    const auto named = std::find_if(players.begin(), players.end(), [&](const tactical::Player& entry) { return entry.player_id == issuer; });
    if (named != players.end() && active(*named)) return issuer;
    const auto first = std::find_if(players.begin(), players.end(), active);
    if (first == players.end()) return std::nullopt;
    return first->player_id;
}

inline const ViewUnit* live_object(const Host& host, const Value& value) {
    const Handle* found = as_handle(value, handle_game_object);
    return found == nullptr ? nullptr : unit_by_id(host, found->id);
}

inline Value position_value(const math::Vec3& position) {
    std::vector<Value> list;
    list.push_back(number(numeric::from_fixed(position.x)));
    list.push_back(number(numeric::from_fixed(position.y)));
    list.push_back(number(numeric::from_fixed(position.z)));
    return Value{std::move(list)};
}

// A position wrapper (Find_Best_Local_Threat_Center, Get_Position, Create_Position): x and y as binary32 bits in
// the handle id and z as binary32 bits in its third word, so it round-trips exactly (a retail Vector3 is three
// floats); z is 0 when omitted, which keeps the planar wrappers as they were.
inline Value position_handle(LuaNumber x, LuaNumber y, LuaNumber z = LuaNumber(0)) {
    Handle wrapper{handle_position, (std::uint64_t{ai::binary32_bits(x)} << 32U) | ai::binary32_bits(y)};
    wrapper.aux = ai::binary32_bits(z);
    return Value{wrapper};
}

// What a script sees for a position it asked an object for: the retail wrapper, not a plain list.
inline Value position_object(const math::Vec3& position) {
    return position_handle(numeric::from_fixed(position.x), numeric::from_fixed(position.y), numeric::from_fixed(position.z));
}

inline std::optional<math::Vec3> position_of_handle(const Handle& wrapper) {
    auto x = numeric::to_fixed(ai::binary32_value(static_cast<std::uint32_t>(wrapper.id >> 32U)));
    auto y = numeric::to_fixed(ai::binary32_value(static_cast<std::uint32_t>(wrapper.id & 0xffffffffU)));
    auto z = numeric::to_fixed(ai::binary32_value(wrapper.aux));
    if (!x || !y || !z) return std::nullopt;
    return math::Vec3{x.value(), y.value(), z.value()};
}

// EX-51: every call that takes a position reads it here (plan_bindings.cpp): a game object, an AI target (its object, or a
// region's centre), a TaskForce (its position), a position wrapper or a position list {x, y, z}.
std::optional<math::Vec3> position_of(const Host& host, const Value& value);

// SSU-03/FH-40: a caller sees its own creation facts before ordered world commit.
// No other script instance reads or mutates this transaction's commands.
// A creation command stages every object the commit will make, under the references the commit hands out: the command's
// base reference plus k, members first in creation order, then the team containers, grouped by the one rule the commit
// uses (tactical::SquadronTable::spawn_layout). A staged object answers its type, owner and the creation point; where the
// ordered commit finally puts it is not known before the commit. A story battle's Reinforce_Unit creation (its flags
// word, a sixth argument) is left out unless `reinforcements` asks for it.
inline std::vector<ViewUnit> pending_created_objects(const Host& host, const BindingContext& context, const bool reinforcements = false) {
    std::vector<ViewUnit> result;
    for (const auto& command : context.staged_commands()) {
        if (command.verb != verb_create_object) continue;
        // A Reinforce_Unit creation (its reinforcement flags in a sixth argument) answers through its own block unless
        // `reinforcements` asks for it; a Spawn_Unit creation that faces the map origin (SSU-06) carries that flag there and
        // is staged like any other, and so is one that only takes population.
        if (command.arguments.size() >= 6) {
            const auto* flags = std::get_if<LuaNumber>(&command.arguments[5].data);
            if (flags == nullptr) continue;
            const auto value = numeric::to_exact_integer(*flags);
            if (!value || (!reinforcements
                    && (value.value() & ~std::int64_t{tactical::script_creation_faces_origin | tactical::script_creation_population}) != 0))
                continue;
        } else if (command.arguments.size() != 5) continue;
        const auto* identity = as_handle(command.arguments[4], handle_game_object);
        const auto* type = as_handle(command.arguments[1], handle_type);
        const auto* owner = as_handle(command.arguments[3], handle_player);
        const auto point = position_of(host, command.arguments[2]);
        if (!identity || !type || !owner || !point) continue;
        // SSU-06: a hero company is created as its deployed space body.
        const auto* hero = host.world != nullptr ? host.world->economy().hero(static_cast<tactical::TypeId>(type->id)) : nullptr;
        const tactical::TypeId body = hero != nullptr ? hero->deployed : static_cast<tactical::TypeId>(type->id);
        const auto layout = host.world != nullptr ? host.world->motion().squadrons.spawn_layout(body)
                                                  : std::optional<tactical::SpawnLayout>(tactical::SpawnLayout{1, {}});
        if (!layout) continue;
        const auto* squadron = layout->teams.empty() || host.world == nullptr ? nullptr
            : host.world->motion().squadrons.find_squadron(body);
        const auto first = identity->id;
        const auto team_id = [&](const std::size_t member) -> sim::EntityId {
            std::size_t end = 0;
            for (std::size_t team = 0; team < layout->teams.size(); ++team) {
                end += layout->teams[team];
                if (member < end) return first + layout->members + team;
            }
            return 0;
        };
        const auto base = [&](const sim::EntityId id, const tactical::TypeId kind) {
            ViewUnit unit;
            unit.id = id;
            unit.type = kind;
            unit.owner = static_cast<tactical::PlayerId>(owner->id);
            unit.position = *point;
            return unit;
        };
        for (std::size_t member = 0; member < layout->members; ++member) {
            auto unit = base(first + member, squadron != nullptr && member < squadron->members.size() ? squadron->members[member] : body);
            if (squadron != nullptr) { unit.craft = true; unit.squadron = team_id(member); }
            result.push_back(std::move(unit));
        }
        std::size_t begin = 0;
        for (std::size_t team = 0; team < layout->teams.size(); ++team) {
            auto unit = base(first + layout->members + team, body);
            unit.container = true;
            for (std::size_t member = begin; member < begin + layout->teams[team]; ++member) unit.members.push_back(first + member);
            begin += layout->teams[team];
            result.push_back(std::move(unit));
        }
    }
    return result;
}

inline std::optional<ViewUnit> pending_created_object(const Host& host, const BindingContext& context, const Value& value) {
    const auto* object = as_handle(value, handle_game_object);
    if (!object || (object->id & tactical::script_creation_namespace) == 0) return std::nullopt;
    for (auto& unit : pending_created_objects(host, context))
        if (unit.id == object->id) return std::move(unit);
    return std::nullopt;
}

// The binding call in progress, so the shared object lookups (live_object) see the caller's own staged creations the way
// the dedicated queries do. Set around every object method and global; the cache keeps the rows a lookup handed out
// valid until the call ends.
struct PendingScope {
    explicit PendingScope(const BindingContext& context) noexcept : previous_(current_) {
        if (current_ == nullptr) cache_.clear();
        current_ = &context;
    }
    ~PendingScope() { current_ = previous_; }
    PendingScope(const PendingScope&) = delete;
    PendingScope& operator=(const PendingScope&) = delete;
    [[nodiscard]] static const ViewUnit* find(const Host& host, const sim::EntityId id) {
        if (current_ == nullptr) return nullptr;
        const auto staged = current_->staged_commands().size();
        if (staged != staged_seen_ || cache_.empty()) {
            for (auto& unit : pending_created_objects(host, *current_)) cache_.push_back(std::move(unit));
            staged_seen_ = staged;
        }
        for (auto at = cache_.rbegin(); at != cache_.rend(); ++at) if (at->id == id) return &*at;
        return nullptr;
    }
private:
    const BindingContext* previous_;
    static inline thread_local const BindingContext* current_ = nullptr;
    static inline thread_local std::size_t staged_seen_ = 0;
    static inline thread_local std::deque<ViewUnit> cache_;
};

inline const ViewUnit* pending_unit(const Host& host, const sim::EntityId id) { return PendingScope::find(host, id); }

struct UnitDestination {
    sim::EntityId object{};
    math::Vec3 position{};
};

// FH-42: attack-target accepts objects directly or through an AI target.
const ViewUnit* destination_object(const Host& host, const Value& value);

// WSW-13/14/16: planetary admission is category-only, independent of fog and range.
inline bool planetary_fire_ready(const Host& host, const ViewUnit& source, const ViewUnit& target,
    tactical::PlayerId player) {
    const auto* permission = host.economy(player);
    const auto* target_type = host.type(target.type);
    return source.planetary_weapon && permission != nullptr && permission->special_weapons_enabled &&
        source.planetary_weapon->readiness.raw() >= math::Fixed::scale && target_type != nullptr &&
        (!target.hull || target.hull->raw() > 0) &&
        !host.allied(source.owner, target.owner) &&
        (source.planetary_weapon->valid_targets & target_type->category_bits) != 0;
}

inline void issue_special_fire(BindingContext& context, const ViewUnit& source, const ViewUnit& target,
    tactical::PlayerId player, tactical::SpecialFireAdmission admission) {
    context.issue_command(std::string(verb_special_fire), {
        number(LuaNumber(static_cast<std::int64_t>(player))), handle(handle_game_object, source.id),
        handle(handle_game_object, target.id), number(LuaNumber(static_cast<std::int64_t>(admission)))});
}

// TSW-07: the script call's request for the shared switch command, issuer = the object's owner, AI admission.
inline void issue_tsw_request(BindingContext& context, const ViewUnit& unit, tactical::TswStage stage) {
    context.issue_command(std::string(verb_tactical_superweapon), {
        number(LuaNumber(static_cast<std::int64_t>(unit.owner))), handle(handle_game_object, unit.id),
        number(LuaNumber(static_cast<std::int64_t>(stage)))});
}

// FH-41: movement takes a point; attack-move and guard may retain an object.
std::optional<UnitDestination> unit_destination(const Host& host, const ViewUnit& mover,
    const Value& value, bool follow_object, bool guard);

inline std::optional<math::Fixed> distance(const math::Vec3& a, const math::Vec3& b) {
    auto x = math::subtract(b.x, a.x);
    auto y = math::subtract(b.y, a.y);
    auto z = math::subtract(b.z, a.z);
    if (!x || !y || !z) return std::nullopt;
    auto length = math::length(math::Vec3{x.value(), y.value(), z.value()});
    if (!length) return std::nullopt;
    return length.value();
}

// FH-30: the average contrast factor of a type against an enemy category (no plan).
inline constexpr std::string_view unknown_faction_prefix = "Find_Player -- unknown faction ";
void register_plan_bindings(ScriptScheduler& scripts, const std::shared_ptr<Host>& host, std::vector<core::Diagnostic>& errors);

inline LuaNumber average_contrast(const Host& host, const AiType& self, std::uint64_t category) {
    const auto list = host.contrast.find(category);
    if (list == host.contrast.end()) return LuaNumber(0);
    LuaNumber sum(0);
    int counted = 0;
    bool matched = false;
    for (const ContrastEntry& entry : list->second) {
        if (entry.type) {
            if (*entry.type == self.type_id) return entry.weight;
            continue;
        }
        if ((entry.category_bits & self.category_bits) == 0) continue;
        matched = true;
        if (!(entry.weight == LuaNumber(1))) {
            sum += entry.weight;
            ++counted;
        }
    }
    if (counted == 0) return matched ? LuaNumber(1) : LuaNumber(0);
    return sum / LuaNumber(counted);
}

// ---- Land garrisons (FH-26, docs/research/land/R8-garrison-edge-cases.md) -----------------

// The physical host the named object stands for, when the unit may enter that kind of host by behaviour and category
// (LC-37); invalid_entity_id otherwise. No owner or slot question.
inline sim::EntityId garrison_holder(const Host& host, const ViewUnit& unit, const ViewUnit& target) {
    if (host.world == nullptr || host.setup.domain != tactical::BattleDomain::land) return sim::invalid_entity_id;
    const auto* entrant = host.world->land_garrison_rule(unit.type);
    if (entrant == nullptr || !entrant->entrant) return sim::invalid_entity_id;
    const auto holder = host.world->land_garrison_host(target.id);
    const ViewUnit* physical = holder != sim::invalid_entity_id ? host.view->find(holder) : nullptr;
    const auto* rule = physical != nullptr ? host.world->land_garrison_rule(physical->type) : nullptr;
    return rule != nullptr && units::land_garrison_compatible(*rule, *entrant) ? holder : sim::invalid_entity_id;
}

// LR8-18: the unit is not already inside something, the host is ownerless, allied or a neutral faction's, and the free
// slots minus the pending entrants exceed the unit's value. An exact fit is refused.
inline bool can_garrison(const Host& host, const ViewUnit& unit, const ViewUnit& target) {
    if (unit.carrier != 0) return false;
    if (target.owner != 0 && !host.allied(unit.owner, target.owner) && !host.neutral(target.owner)) return false;
    const auto holder = garrison_holder(host, unit, target);
    if (holder == sim::invalid_entity_id) return false;
    const auto room = host.world->land_garrison_room(holder);
    return room && *room > static_cast<std::int64_t>(host.world->land_garrison_rule(unit.type)->value);
}

// ---- Unit abilities (#76, docs/behaviour/space-abilities.md AB-44) ------------------------

// The kind a script's ability name reaches: the space kinds in space, the whole vocabulary on land (WLAB-01, WLAB-80).
// AB-72: SPREAD_OUT is modelled for scripts in space only; in a land battle the calls answer as for any unmodelled ability.
inline tactical::AbilityKind script_ability_kind(const Host& host, std::string_view name) {
    if (host.setup.domain != tactical::BattleDomain::land) return tactical::ability_kind(name);
    const auto kind = tactical::land_ability_kind(name);
    return kind == tactical::AbilityKind::spread_out ? tactical::AbilityKind::none : kind;
}

// A land squad as a script sees it: the commanded squad object and the soldiers or vehicle it moves (WLAB-03). Nothing
// outside a land battle. The unit may be the squad or one of its members.
struct LandSquadView {
    sim::EntityId root{};
    std::vector<const ViewUnit*> members;
};
inline std::optional<LandSquadView> land_squad_view(const Host& host, const ViewUnit& unit) {
    const auto* movement = host.world != nullptr ? host.world->land_movement() : nullptr;
    if (movement == nullptr) return std::nullopt;
    const auto squads = movement->squads();
    const auto members = movement->members();
    auto squad = static_cast<std::size_t>(std::find_if(squads.begin(), squads.end(),
        [&](const auto& row) { return row.object == unit.id; }) - squads.begin());
    if (squad == squads.size()) {
        const auto member = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == unit.id; });
        if (member == members.end()) return std::nullopt;
        squad = member->squad;
    }
    LandSquadView result{squads[squad].object, {}};
    for (const auto& member : members)
        if (member.squad == squad)
            if (const ViewUnit* body = host.view->find(member.object)) result.members.push_back(body);
    return result;
}

// One modelled ability of a unit as the Lua ability calls read it. A squadron container stands
// for its live craft that have it (AB-15): it has the ability when one does, is ready when all
// are, and is on or on autofire when all are.
struct AbilityView {
    bool has{};
    bool ready{true};
    bool active{true};
    bool autofire{true};
};

inline AbilityView ability_view(const Host& host, const ViewUnit& unit, tactical::AbilityKind kind) {
    AbilityView result;
    const auto add = [&](const ViewUnit& holder) {
        for (const tactical::AbilityStatus& status : holder.abilities) {
            if (status.kind != kind) continue;
            result.has = true;
            result.ready = result.ready && status.ready;
            result.active = result.active && status.active;
            result.autofire = result.autofire && status.autofire;
        }
    };
    if (unit.container && kind == tactical::AbilityKind::buzz_droids) {
        add(unit); // WAB-70: a team ability the container holds itself (AB-60)
    } else if (unit.container) {
        for (const sim::EntityId member : unit.members) {
            if (const ViewUnit* craft = host.view->find(member)) add(*craft);
        }
    } else if (const auto squad = land_squad_view(host, unit);
               squad && squad->root == unit.id && !tactical::ability_kind_flags(kind).team) {
        for (const ViewUnit* member : squad->members) add(*member); // WLAB-03: only a team ability is the squad's own
    } else {
        add(unit);
    }
    if (!result.has) return AbilityView{false, false, false, false};
    return result;
}

// WTA-34: a team answers the projectile queries for its leader, its first live craft.
inline const ViewUnit* projectile_leader(const Host& host, const ViewUnit& unit) {
    if (!unit.container) return &unit;
    return unit.members.empty() ? nullptr : host.view->find(unit.members.front());
}

// WTA-34, Get_All_Projectile_Types: the projectile of every standing hardpoint in HardPoints
// order, then the object weapon's.
inline std::vector<tactical::TypeId> projectile_types_of(const Host& host, const ViewUnit& unit) {
    std::vector<tactical::TypeId> types;
    const ViewUnit* leader = projectile_leader(host, unit);
    const AiType* type = leader != nullptr ? host.type(leader->type) : nullptr;
    if (type == nullptr) return types;
    for (std::size_t index = 0; index < type->hardpoint_projectiles.size(); ++index) {
        const bool destroyed = index < leader->hardpoint_destroyed.size() && leader->hardpoint_destroyed[index];
        if (!destroyed && type->hardpoint_projectiles[index] != 0) types.push_back(type->hardpoint_projectiles[index]);
    }
    if (type->object_projectile != 0) types.push_back(type->object_projectile);
    return types;
}

// WTA-34: whether a projectile type is in one of the categories an ability's query tests.
inline bool projectile_in_categories(const Host& host, tactical::TypeId projectile, std::uint32_t mask) {
    const auto& categories = host.setup.content.projectile_categories;
    const auto found = categories.find(projectile);
    return found != categories.end() && (found->second & mask) != 0;
}
inline constexpr std::uint32_t laser_defense_categories = ai_projectile_missile | ai_projectile_rocket | ai_projectile_mptl_rocket;
inline constexpr std::uint32_t missile_shield_categories = ai_projectile_rocket | ai_projectile_mptl_rocket;

// Whether the unit's type (or a container's craft's) authors the ability, cut ones included.
inline bool authored_ability(const Host& host, const ViewUnit& unit, const std::string& ability) {
    const auto has_type = [&](const ViewUnit& holder) {
        const AiType* type = host.type(holder.type);
        return type != nullptr && std::find(type->abilities.begin(), type->abilities.end(), ability) != type->abilities.end();
    };
    if (has_type(unit)) return true;
    for (const sim::EntityId member : unit.members) {
        if (const ViewUnit* craft = host.view->find(member); craft != nullptr && has_type(*craft)) return true;
    }
    if (const auto squad = land_squad_view(host, unit); squad && squad->root == unit.id)
        return std::any_of(squad->members.begin(), squad->members.end(), [&](const ViewUnit* member) { return has_type(*member); });
    return false;
}

// The kind the ability calls act on for this unit. On land an authored ability the battle bound no slot for answers as a
// cut one (AB-03) instead of as an ability the unit lacks.
inline tactical::AbilityKind unit_ability_kind(const Host& host, const ViewUnit& unit, const std::string& ability) {
    const auto kind = script_ability_kind(host, ability);
    if (kind == tactical::AbilityKind::none || host.setup.domain != tactical::BattleDomain::land
        || ability_view(host, unit, kind).has || !authored_ability(host, unit, ability)) return kind;
    return tactical::AbilityKind::none;
}

// WLAB-77, WLAB-80: Activate_Ability(name, value) in a land battle. True or false switches the ability; an object or a
// position is the target of a targeted ability, in the form that ability takes. The order goes to the whole squad (WLAB-03).
// Answers whether a targeted order was issued.
inline bool request_land_ability(BindingContext& context, const Host& host, const ViewUnit& unit, const std::string& ability,
    const tactical::AbilityKind kind, const Value* on) {
    const auto squad = land_squad_view(host, unit);
    const auto issue = [&](const tactical::AbilityAction action, ValueList target) {
        ValueList arguments;
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
        arguments.push_back(handle(handle_game_object, squad ? squad->root : unit.id));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(kind))));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(action))));
        for (auto& value : target) arguments.push_back(std::move(value));
        context.issue_command(std::string(verb_ability), std::move(arguments));
    };
    if (const bool* flag = on != nullptr ? std::get_if<bool>(&on->data) : nullptr) {
        issue(*flag ? tactical::AbilityAction::activate : tactical::AbilityAction::deactivate, {});
        return false;
    }
    const auto rule = host.world != nullptr ? host.world->land_ability_target_rule(kind) : tactical::AbilityTargetRule{false, false};
    const ViewUnit* object = on != nullptr ? destination_object(host, *on) : nullptr;
    if (object != nullptr && rule.object) {
        issue(tactical::AbilityAction::activate, {handle(handle_game_object, object->id)});
        return true;
    }
    const auto point = object != nullptr ? std::optional(object->position) : on != nullptr ? position_of(host, *on) : std::nullopt;
    if (point && rule.point) {
        issue(tactical::AbilityAction::activate, {number(numeric::from_fixed(point->x)), number(numeric::from_fixed(point->y)),
            number(numeric::from_fixed(point->z))});
        return true;
    }
    context.report(authoritative::codes::unsupported_api, "Activate_Ability(" + ability + ") ignored: expects "
        + (rule.object ? "a target object" : rule.point ? "a target position" : "true or false"));
    return false;
}

// Activate_Ability(name, on) on one unit (FH-24, AB-13, AB-44): an ability the unit lacks draws
// only a script warning, a cut one (AB-03) is reported, and a modelled one that is ready is
// switched on or off by an ability command. The four power modes take no target; BARRAGE takes a target position
// (BARR-06), SUPER_LASER a target object (WSPL-10); the targeted ION_CANNON_SHOT (#561, AB-69) is not switched from Lua:
// its autofire serves the engine's players.
// Answers whether a BUZZ_DROIDS activation was issued (WAB-76: the unit call reports it to its script).
inline bool request_ability(BindingContext& context, const Host& host, const ViewUnit& unit, const std::string& ability,
    const Value* on) {
    const auto kind = unit_ability_kind(host, unit, ability);
    if (kind == tactical::AbilityKind::none) {
        if (authored_ability(host, unit, ability)) {
            context.report(authoritative::codes::unsupported_api, "Activate_Ability(" + ability + ") ignored: the ability is cut (#76)");
        }
        return false;
    }
    const auto view = ability_view(host, unit, kind);
    if (!view.has || !view.ready) return false;
    if (host.in_object_turn && !tactical::object_turn_supports(kind)) {
        context.report(authoritative::codes::unsupported_api,
            "Activate_Ability(" + ability + ") is not admitted at the object-turn seam");
        return false;
    }
    if (host.setup.domain == tactical::BattleDomain::land) return request_land_ability(context, host, unit, ability, kind, on);
    if (kind == tactical::AbilityKind::ion_cannon_shot) {
        context.report(authoritative::codes::unsupported_api,
            "Activate_Ability(" + ability + ") ignored: a targeted ability is not switched from Lua (#561)");
        return false;
    }
    if (kind == tactical::AbilityKind::buzz_droids || kind == tactical::AbilityKind::corrupt_systems
        || (kind == tactical::AbilityKind::weaken_enemy && on != nullptr && std::get_if<bool>(&on->data) == nullptr)) {
        // WAB-76: FoC turns the second argument into an area marker at its position (an object's
        // position or a point) and activates the ability there. WHE-61: Weaken Enemy
        // switches on at a supplied position; a boolean keeps the owner-position path.
        std::optional<math::Vec3> point;
        if (on != nullptr) {
            if (const ViewUnit* object = destination_object(host, *on)) point = object->position;
            else point = position_of(host, *on);
        }
        if (!point) {
            context.report(authoritative::codes::unsupported_api, "Activate_Ability(" + ability + ") ignored: expects a target position");
            return false;
        }
        ValueList arguments;
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
        arguments.push_back(handle(handle_game_object, unit.id));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(kind))));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(tactical::AbilityAction::activate))));
        arguments.push_back(number(numeric::from_fixed(point->x)));
        arguments.push_back(number(numeric::from_fixed(point->y)));
        arguments.push_back(number(numeric::from_fixed(point->z)));
        context.issue_command(std::string(verb_ability), std::move(arguments));
        return true;
    }
    if (kind == tactical::AbilityKind::barrage) {
        // BARR-06: BARRAGE from Lua takes a target position (an object's position or a point) and is fired there, as a
        // click of its button on that point (BARR-01); the stock AI's attack plans pass their attack target.
        std::optional<math::Vec3> point;
        if (on != nullptr) {
            if (const ViewUnit* object = destination_object(host, *on)) point = object->position;
            else point = position_of(host, *on);
        }
        if (!point) {
            context.report(authoritative::codes::unsupported_api, "Activate_Ability(" + ability + ") ignored: expects a target position");
            return false;
        }
        ValueList arguments;
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
        arguments.push_back(handle(handle_game_object, unit.id));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(kind))));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(tactical::AbilityAction::activate))));
        arguments.push_back(number(numeric::from_fixed(point->x)));
        arguments.push_back(number(numeric::from_fixed(point->y)));
        arguments.push_back(number(numeric::from_fixed(point->z)));
        context.issue_command(std::string(verb_ability), std::move(arguments));
        return false;
    }
    if (kind == tactical::AbilityKind::leech_shields) {
        // WLS-04: targeted Lua activation uses a live object; stock skirmish scripts do not call it.
        const bool* flag = on != nullptr ? std::get_if<bool>(&on->data) : nullptr;
        const auto* target = on != nullptr ? destination_object(host, *on) : nullptr;
        if (!target && (flag == nullptr || *flag)) return false;
        ValueList arguments;
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
        arguments.push_back(handle(handle_game_object, unit.id));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(kind))));
        arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(target
            ? tactical::AbilityAction::activate : tactical::AbilityAction::deactivate))));
        if (target) arguments.push_back(handle(handle_game_object, target->id));
        context.issue_command(std::string(verb_ability), std::move(arguments));
        return true;
    }
    const bool* flag = on != nullptr ? std::get_if<bool>(&on->data) : nullptr;
    // WSPL-10: SUPER_LASER from Lua takes the object to fire at, as a click of its button on that ship.
    const auto* laser_target = kind == tactical::AbilityKind::super_laser && on != nullptr ? destination_object(host, *on) : nullptr;
    if (flag == nullptr && laser_target == nullptr) {
        context.report(authoritative::codes::unsupported_api, "Activate_Ability(" + ability + ") ignored: expects "
            + (kind == tactical::AbilityKind::super_laser ? "a target object" : "true or false"));
        return false;
    }
    ValueList arguments;
    arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
    arguments.push_back(handle(handle_game_object, unit.id));
    arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(kind))));
    const auto action = laser_target || *flag ? tactical::AbilityAction::activate : tactical::AbilityAction::deactivate;
    arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(action))));
    if (laser_target) arguments.push_back(handle(handle_game_object, laser_target->id));
    context.issue_command(std::string(verb_ability), std::move(arguments));
    return false;
}

} // namespace detail
} // namespace eawr::script::foc
