// FoC tactical space AI host (#79, docs/behaviour/foc-tactical-ai.md "#79 host").
// Engine rules cite the host rules FH-xx of that note; each names its evidence.

#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include "serial_request.hpp"
#include "tactical_ai_internal.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace eawr::script::foc {
namespace tactical_ai_detail {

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

using namespace detail;

namespace {

Binding missing(std::string name) {
    return [name = std::move(name)](BindingContext&, const ValueList&) -> core::Result<ValueList> {
        return core::Result<ValueList>::failure(make_error(authoritative::codes::missing_api,
            name + " is a FoC engine API this host does not implement (#79, the #78 fallback trigger)"));
    };
}

} // namespace

Binding noop() {
    return [](BindingContext&, const ValueList&) { return none(); };
}

namespace {

// TL-28: the block of the order this call issues next.
Value next_order_block(const BindingContext& context) {
    return handle(handle_order_block, ai::block_id(context.instance(), context.command_sequence()));
}

// EX-31: Move_To, Attack_Move, Guard_Target, Turn_To_Face, Teleport and an accepted Attack_Target give the object new
// orders, which take it out of the movement blocks holding it (debug build); Divert does not.
void new_orders(BindingContext& context, const ViewUnit& unit) {
    context.issue_command(std::string(ai::verb_ai), {Value::text("new_orders"), handle(handle_game_object, unit.id)});
}

void issue_move(BindingContext& context, const ViewUnit& unit, const math::Vec3& target) {
    ValueList arguments;
    arguments.push_back(number(LuaNumber(static_cast<std::int64_t>(unit.owner))));
    arguments.push_back(handle(handle_game_object, unit.id));
    arguments.push_back(number(numeric::from_fixed(target.x)));
    arguments.push_back(number(numeric::from_fixed(target.y)));
    arguments.push_back(number(numeric::from_fixed(target.z)));
    context.issue_command(std::string(verb_move), std::move(arguments));
}

// FH-41 (L-61): an object's Move_To, Attack_Move or Guard_Target without a usable destination is a script error; the
// call answers nothing and the calling handler runs on.
core::Result<ValueList> no_destination(const Host& host, BindingContext& context, std::string_view name, const ViewUnit& unit,
    const ValueList& arguments) {
    if (arguments.size() < 2)
        return script_error_exit(context, std::string(name) + " -- invalid number of parameters.  Expected 1 or 2, got 0.");
    if (as_handle(arguments[1], handle_game_object) != nullptr || as_handle(arguments[1], ai::handle_ai_target) != nullptr)
        return script_error_exit(context, std::string(name) + " -- Target is already dead.");
    const AiType* type = host.type(unit.type);
    return script_error_exit(context, std::string(name) + " -- Parameter 1 is not a valid destination for unit "
        + (type != nullptr ? type->name : std::string()));
}

// FH-20: a properties or category mask names one or more values separated by '|', spaces,
// commas, tabs or newlines ("Structure | Capital"), each case-insensitive; the mask is their
// union, and one unknown name fails the whole mask.
std::optional<std::uint64_t> mask_of(const std::map<std::string, std::uint64_t, std::less<>>& values, std::string_view text) {
    const std::vector<std::string> names = ai::split_names(text, "| ,\t\n");
    if (names.empty()) return std::nullopt;
    std::uint64_t mask = 0;
    for (const std::string& name : names) {
        const auto found = values.find(upper(name));
        if (found == values.end()) return std::nullopt;
        mask |= found->second;
    }
    return mask;
}

// FH-20: Find_Nearest.
core::Result<ValueList> find_nearest(const Host& host, BindingContext& context, const ValueList& arguments) {
    if (arguments.empty() || arguments.size() > 4) return fail("Find_Nearest expects 1 to 4 arguments");
    // Parameter 1: a game object, an AI target or a TaskForce (#449), the source position; an
    // object source is left out of the search.
    std::optional<math::Vec3> origin;
    sim::EntityId excluded{};
    if (const ViewUnit* object = live_object(host, arguments[0])) {
        origin = object->position;
        excluded = object->id;
    } else if (const Handle* target = as_handle(arguments[0], ai::handle_ai_target); target != nullptr && host.engine != nullptr) {
        if (const ai::Target* entry = host.engine->target(target->id)) {
            if (entry->object != 0) {
                if (const ViewUnit* unit = host.view->find(entry->object)) {
                    origin = unit->position;
                    excluded = unit->id;
                }
            } else {
                origin = math::Vec3{};
                if (auto x = numeric::to_fixed(entry->x)) origin->x = x.value();
                if (auto y = numeric::to_fixed(entry->y)) origin->y = y.value();
            }
        }
    } else if (const Handle* taskforce = as_handle(arguments[0], ai::handle_taskforce); taskforce != nullptr && host.engine != nullptr) {
        if (const ai::TaskForce* entry = host.engine->taskforce(taskforce->id)) {
            ai::Real x{}, y{}, z{};
            std::int64_t count = 0;
            for (const sim::EntityId member : entry->units) {
                const ViewUnit* unit = host.view->find(member);
                if (unit == nullptr) continue;
                x = x + numeric::from_fixed(unit->position.x);
                y = y + numeric::from_fixed(unit->position.y);
                z = z + numeric::from_fixed(unit->position.z);
                ++count;
            }
            origin = math::Vec3{};
            if (count > 0) {
                if (auto value = numeric::to_fixed(ai::to_single(x / ai::real(count)))) origin->x = value.value();
                if (auto value = numeric::to_fixed(ai::to_single(y / ai::real(count)))) origin->y = value.value();
                if (auto value = numeric::to_fixed(ai::to_single(z / ai::real(count)))) origin->z = value.value();
            }
        }
    }
    if (!origin) {
        // RS-01, L-61 (debug build): a first argument that is no game object, AI target or TaskForce at all is a script
        // error. A handle of the right kind that no longer resolves keeps its own error (unverified).
        if (as_handle(arguments[0], handle_game_object) == nullptr && as_handle(arguments[0], ai::handle_ai_target) == nullptr
            && as_handle(arguments[0], ai::handle_taskforce) == nullptr)
            return script_error_exit(context, "Find_Nearest - invalid type for parameter 1; expected game object, ai target or taskforce.");
        return script_error_exit(context, "Find_Nearest - parameter 1 is already dead; cannot extract a position from it.");
    }
    const AiType* type_filter = nullptr;
    std::uint64_t property_mask = 0;
    std::uint64_t category_mask = ~std::uint64_t{0};
    std::optional<tactical::PlayerId> player_filter;
    bool ally = true;
    std::size_t next = 1;
    if (arguments.size() > 1) {
        if (const std::string* name = as_text(arguments[1])) {
            const std::string key = upper(*name);
            if (const auto properties = mask_of(host.setup.content.properties, *name)) {
                property_mask = *properties;
            } else if (const auto categories = mask_of(host.setup.content.categories, *name)) {
                category_mask = *categories;
            } else if (const auto type = host.types_by_name.find(key); type != host.types_by_name.end()) {
                type_filter = type->second;
            } else {
                // RS-01, L-61 (debug build): the unknown name is a script error (the original's spelling of the text).
                return script_error_exit(context, "Find_Nearest - unknown game object type, properties mask or catefory " + *name + ".");
            }
            next = 2;
        }
        if (next + 1 < arguments.size()) {
            if (const Handle* player = as_handle(arguments[next], handle_player)) player_filter = static_cast<tactical::PlayerId>(player->id);
            if (const bool* flag = std::get_if<bool>(&arguments[next + 1].data)) ally = *flag;
        }
    }
    if (host.in_object_turn && player_filter)
        return fail_turn_read("object turn dynamic-read tripwire: Find_Nearest raw fog");
    // FH-20/PG-03: the search walks each player's combat-perception list, which only objects with UNIT_AI behaviour
    // join, so neither a build pad nor a skirmish's starting station is returned (the station's upgrade is). Land
    // keeps every object: its UNIT_AI is authored in LandBehavior, which the unit tables do not read yet.
    const bool unit_ai_only = host.setup.domain == tactical::BattleDomain::space;
    const ViewUnit* nearest = nullptr;
    std::optional<math::Fixed> best;
    // The original creates a script's object at once, so a search right after Spawn_Unit finds it: the caller's own staged
    // creations join the rows.
    const auto created = pending_created_objects(host, context);
    std::vector<const ViewUnit*> rows;
    rows.reserve(host.view->units.size() + created.size());
    for (const ViewUnit& unit : host.view->units) rows.push_back(&unit);
    for (const ViewUnit& unit : created) rows.push_back(&unit);
    for (const ViewPlayer& player : host.view->players) {
        if (host.neutral(player.id)) continue;
        if (player_filter && host.allied(*player_filter, player.id) != ally) continue;
        for (const ViewUnit* row : rows) {
            const ViewUnit& unit = *row;
            // WSW-01: persistent planetary sources are attachment handles, not combat targets.
            if (unit.owner != player.id || unit.id == excluded || unit.planetary_weapon) continue;
            const AiType* type = host.type(unit.type);
            if (unit_ai_only && (type == nullptr || !type->unit_ai
                    || (host.engine != nullptr && host.engine->grid().excludes_setup_station(host, *type, unit.id))))
                continue;
            if (type_filter != nullptr && type != type_filter) continue;
            const std::uint64_t properties = type != nullptr ? type->property_bits : 0;
            const std::uint64_t categories = type != nullptr ? type->category_bits : 0;
            if (property_mask != 0 && (property_mask & properties) == 0) continue;
            if ((category_mask & categories) == 0) continue;
            // WNO-11: this query forces raw object fog; SK-45 only relaxes unforced planning.
            // A staged creation has no fog row yet; its own side always sees it.
            if (player_filter && !((unit.id & tactical::script_creation_namespace) != 0 && host.allied(*player_filter, player.id))
                && object_fogged(*host.view, unit, *player_filter, never_fogged(type))) continue;
            const auto length = distance(*origin, unit.position);
            if (!length) continue;
            if (!best || *length < *best) {
                best = length;
                nearest = &unit;
            }
        }
    }
    if (nearest == nullptr) return none();
    return one(handle(handle_game_object, nearest->id));
}

// FH-22 EvaluatePerception: the equations the freestore evaluates.
core::Result<ValueList> evaluate_perception(const Host& host, BindingContext& context, const ValueList& arguments, bool evaluator) {
    if (arguments.size() < 2 || as_text(arguments[0]) == nullptr) return fail("EvaluatePerception expects a name and a player");
    const Handle* player = as_handle(arguments[1], handle_player);
    if (player == nullptr) return fail("EvaluatePerception: parameter 2 is not a player");
    // A galactic player's starting free-store units reach the added hook before its AI is initialized: no value then, which the
    // stock free-store helpers read as 'no destination'. Only a galactic engine arms this window, and only for the player's own
    // free-store instance: tactical calls, plans and other scripts never see it.
    // An evaluator asks for any player: no value while that player's AI has not initialized (the stock evaluators count it as 0).
    // Its instance id is a module rank that can equal a player id, so the free-store window is not its question.
    if (host.engine != nullptr) {
        const auto asked = static_cast<tactical::PlayerId>(player->id);
        if (evaluator ? host.engine->ai_pending(asked) : host.engine->startup_perception_pending(asked, context.instance()))
            return none();
    }
    if (host.world_reads != nullptr) {
        // GOL-22: an evaluator a world script reached asks back; a failed evaluation is its script error, never 0.
        const Handle* object = arguments.size() > 2 ? as_handle(arguments[2], handle_game_object) : nullptr;
        if (arguments.size() > 2 && !object) return fail("EvaluatePerception: parameter 3 is not a game object");
        const auto value = host.world_reads->perception(*as_text(arguments[0]), static_cast<tactical::PlayerId>(player->id),
            object ? object->id : 0);
        if (!value) return fail("EvaluatePerception(" + *as_text(arguments[0]) + ") failed");
        return one(number(*value));
    }
    if (host.ai_world && host.ai_world->goal_mode() == "GALACTIC") {
        const auto immediate = context.query_immediate("galactic.markup_perception", arguments);
        if (immediate && !immediate.value().empty()) {
            if (std::get_if<LuaNumber>(&immediate.value().front().data)) return immediate;
            context.report(authoritative::codes::unsupported_api, "EvaluatePerception(" + *as_text(arguments[0]) + ") failed; 0");
            return one(number(LuaNumber(0)));
        }
    }
    if (host.engine != nullptr) {
        // PE-30: the equation for the player, with the object or AI target as Target.
        const ai::Target* target = nullptr;
        if (arguments.size() > 2) {
            if (const Handle* object = as_handle(arguments[2], handle_game_object)) {
                target = host.engine->target_of_object(object->id);
            } else if (const Handle* location = as_handle(arguments[2], ai::handle_ai_target)) {
                target = host.engine->target(location->id);
            }
        }
        // #9731: see FindTarget; a request leaves before the failure report and its zero.
        std::optional<::eawr::script::foc::detail::SerialRequestScope> serial_request;
        if (context.serial_continuation_eligible()) serial_request.emplace();
        // SSU-08: a script that creates its force and asks in the same service sees it, as with the object queries.
        const auto created = pending_created_objects(host, context);
        const auto value = host.engine->evaluate(*as_text(arguments[0]), static_cast<tactical::PlayerId>(player->id), target,
            created);
        if (serial_request && serial_request->raised()) {
            context.request_serial();
            return none();
        }
        if (!value) {
            context.report(authoritative::codes::unsupported_api, "EvaluatePerception(" + *as_text(arguments[0]) + ") failed; 0");
            return one(number(LuaNumber(0)));
        }
        return one(number(*value));
    }
    const std::string name = upper(*as_text(arguments[0]));
    const AiPerception& perception = host.setup.perception;
    if (name == "ALLOWED_AS_DEFENDER_LAND") {
        // basiclandequations.xml: (IsCampaignGame == 0) + (IsCampaignGame == 1) * ((1 - IsDefender)
        // + IsDefender * (BaseLevel == 0) + IsDefender * (BaseLevel > 0) * (force test)).
        const bool defender = perception.campaign_defender
            ? player->id == *perception.campaign_defender : perception.defender;
        if (!perception.campaign_game || !defender || perception.base_level == 0) {
            return one(number(LuaNumber(1)));
        }
        context.report(authoritative::codes::unsupported_api,
            "EvaluatePerception(Allowed_As_Defender_Land) needs Variable_Self.FriendlyForceUnnormalized; the force term is 0");
        return one(number(LuaNumber(0)));
    }
    context.report(authoritative::codes::unsupported_api, "EvaluatePerception(" + *as_text(arguments[0]) + ") returned 0: no perception equation evaluator");
    return one(number(LuaNumber(0)));
}

// #10229 (SOS-48): EvaluatePerception from an object script's turn, as the original answers it. In order: a wrong argument is
// a script error that ends the script and answers no value; an equation the data does not define is the same; a player with
// no AI is the same; an AI that is not initialized yet is a warning and answers nil (the script goes on and asks again); the
// equation answers a number, and a failed evaluation is a script error that ends the script. Nothing answers 0. The ended script
// is the host's exit request (the calling instance exits at the end of its invocation, its staged output kept).
core::Result<ValueList> script_error_and_exit(BindingContext& context, std::string message) {
    context.report(authoritative::codes::script_error, std::move(message));
    context.request_exit();
    return none();
}

// WGA-80/81: the retained parent's number for the equation and the passed player. An object's script takes every refusal as a script
// error, which ends it (SOS-48); a plan gets no value and a note.
core::Result<ValueList> evaluate_in_galactic_context(Host& host, BindingContext& context, const ValueList& arguments, const bool object_script) {
    const auto wrong = [&](const char* text) {
        const auto message = "Evaluate_In_Galactic_Context" + std::string(text);
        return object_script ? script_error_and_exit(context, message) : fail(message);
    };
    if (arguments.size() != 2 || as_text(arguments[0]) == nullptr) return wrong(" expects an equation name and player");
    const auto* player = as_handle(arguments[1], handle_player);
    if (!player || player->id > std::numeric_limits<tactical::PlayerId>::max()) return wrong(": parameter 2 is not a player");
    using Refusal = GalacticContextAnswer::Refusal;
    const GalacticContextAnswer answer = host.setup.perception.campaign_game && host.setup.evaluate_in_galactic_context
        ? host.setup.evaluate_in_galactic_context(*as_text(arguments[0]), static_cast<tactical::PlayerId>(player->id))
        : GalacticContextAnswer(Refusal::no_parent);
    if (answer) return one(number(*answer.value));
    if (!object_script) {
        context.report(authoritative::codes::unsupported_api,
            "Evaluate_In_Galactic_Context requires its retained campaign parent, manager and conflict planet");
        return none();
    }
    const auto why = [&]() -> std::string {
        switch (answer.refusal) {
        case Refusal::no_parent: return "the battle has no galactic manager to ask";
        case Refusal::unknown_equation: return "unrecognised perception function " + *as_text(arguments[0]);
        case Refusal::no_profile: return "cannot evaluate perceptions for a player with no AI";
        case Refusal::no_manager: return "the player's galactic manager is missing";
        case Refusal::failed: break;
        }
        return "error evaluating the perception function " + *as_text(arguments[0]);
    };
    return script_error_and_exit(context, "Evaluate_In_Galactic_Context -- " + why());
}

// The serial round of an object turn reads the completed view; the turn's staged rows come back afterwards.
struct CompletedScope {
    Host& host;
    std::shared_ptr<const WorldView> turn;
    explicit CompletedScope(Host& value) : host(value), turn(std::move(value.view)) {
        host.view = host.completed_view;
        host.in_object_turn = false;
    }
    ~CompletedScope() {
        host.view = std::move(turn);
        host.in_object_turn = true;
    }
    CompletedScope(const CompletedScope&) = delete;
    CompletedScope& operator=(const CompletedScope&) = delete;
};

// Runs only in the serial round of an object turn (Host::object_turn_serial_round): the equation is evaluated alone, in
// ascending instance order, on the completed view the AI turn built, with the completed world readable, so a lookup that reads
// the threat grid, the economy or a Script_ evaluator answers what it answers in the AI turn. The turn's staged rows come back
// afterwards for the rest of the instance's service.
core::Result<ValueList> evaluate_perception_in_turn(Host& host, BindingContext& context, const ValueList& arguments) {
    if (!host.completed_view) return fail_turn_read("object turn dynamic-read tripwire: EvaluatePerception has no completed view");
    const CompletedScope scope(host);
    if (arguments.size() != 2 && arguments.size() != 3)
        return script_error_and_exit(context, "EvaluatePerception -- expected 2 or 3 parameters, got " + std::to_string(arguments.size()));
    const std::string* name = as_text(arguments[0]);
    if (name == nullptr) return script_error_and_exit(context, "EvaluatePerception -- parameter 1 is not a string");
    // Without the goal system there is no perception data to name an equation from: the AI manager is not there.
    if (host.engine != nullptr && host.engine->data().equations.find(*name) == nullptr)
        return script_error_and_exit(context, "EvaluatePerception -- unrecognised perception function " + *name);
    const Handle* player = as_handle(arguments[1], handle_player);
    if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max())
        return script_error_and_exit(context, "EvaluatePerception -- parameter 2 is not a player");
    const auto player_id = static_cast<tactical::PlayerId>(player->id);
    const ai::Target* target = nullptr;
    if (arguments.size() == 3) {
        if (const Handle* object = as_handle(arguments[2], handle_game_object)) {
            if (host.view->find(object->id) == nullptr && scope.turn->find(object->id) == nullptr)
                return script_error_and_exit(context, "EvaluatePerception -- parameter 3 is a dead object");
            if (host.engine != nullptr) target = host.engine->target_of_object(object->id);
        } else if (const Handle* location = as_handle(arguments[2], ai::handle_ai_target)) {
            if (host.engine != nullptr) target = host.engine->target(location->id);
        } else {
            return script_error_and_exit(context, "EvaluatePerception -- parameter 3 is neither an object nor a target");
        }
    }
    // The computer plays the side, or a human does and the side holds an AI player type (a profile) all the same: the campaign
    // assigned the human one, or the human took the side over. A side with neither has no AI.
    const auto found = host.players.find(player_id);
    const bool played = found != host.players.end() && found->second->ai && !host.ai_controller_taken(player_id);
    if (!played && (found == host.players.end() || !found->second->profile))
        return script_error_and_exit(context, "EvaluatePerception -- cannot evaluate perceptions for a player with no AI");
    if (host.engine == nullptr || (played ? !host.ai_admitted(player_id) || !host.engine->has_ai_player(player_id)
            : host.engine->kept_enemy(player_id) == nullptr)) {
        context.report(authoritative::codes::script_warning, "EvaluatePerception -- the AI is not initialized yet; ask again later");
        return none();
    }
    const auto value = played ? host.engine->evaluate(*name, player_id, target) : host.engine->evaluate_profile(*name, player_id, target);
    if (!value) return script_error_and_exit(context, "EvaluatePerception(" + *name + ") -- error evaluating the perception function");
    return one(number(*value));
}

} // namespace

// legacy #1713 (RGC-119, RGC-113): the first live object whose current type is the named one, any owner. The original walks
// the same object list as Find_All_Objects_Of_Type from its head, so the newest match answers. nil when nothing matches or
// the name is unknown. The scan stops at the first match, so it is charged by the units it visited.
core::Result<ValueList> first_object_of_type(Host& host, BindingContext& context, const std::string& name) {
    const auto key = upper(name);
    std::optional<tactical::TypeId> type;
    if (const auto found = host.types_by_name.find(key); found != host.types_by_name.end()) {
        type = found->second->type_id;
    } else if (const auto& names = host.setup.content.catalog_types) {
        const auto registered = std::lower_bound(names->begin(), names->end(), key,
            [](const auto& entry, const std::string& value) { return entry.first < value; });
        if (registered != names->end() && registered->first == key) type = registered->second;
    }
    if (!type) return none();
    std::uint64_t visited = 0;
    sim::EntityId match{};
    const auto newest = [&](const std::vector<ViewUnit>& rows) {
        for (auto unit = rows.rbegin(); unit != rows.rend(); ++unit) {
            ++visited;
            if (unit->type != *type) continue;
            match = unit->id;
            return true;
        }
        return false;
    };
    // The caller's staged creations, the units, a hero company's member riding in a transport, then (BHR-07) a map object
    // that is no unit (a marker, a backdrop planet), which is an object of the battle too and older than its units.
    const bool found = newest(pending_created_objects(host, context)) || newest(host.view->units)
        || newest(host.view->passengers) || (host.view->hint_rows && newest(*host.view->hint_rows));
    context.charge_host_work(visited);
    return found ? one(handle(handle_game_object, match)) : none();
}

void register_globals(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors, bool install_type_lists,
    bool tactical_world_queries, bool evaluator) {
    const auto add = [&](std::string_view name, Binding binding) {
        // Dynamic manager/parent queries read a completed barrier, their caches among it. In an object turn they run in its serial
        // round (SOS-48): in the partitioned phase the thread suspends here before the call stages, draws or reports anything; a
        // call that cannot be suspended (a pcall, a metamethod, a callback) keeps the tripwire.
        if (name == "EvaluatePerception" || name == "Evaluate_In_Galactic_Context") {
            const bool galactic = name == "Evaluate_In_Galactic_Context";
            binding = [host, tactical_world_queries, galactic, name = std::string(name), call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
                // A battle without a parent galaxy answers the galactic call at once: it reads nothing.
                if (!host->in_object_turn || (galactic && tactical_world_queries && !host->setup.perception.campaign_game))
                    return call(context, arguments);
                if (host->object_turn_serial_round) {
                    if (!galactic) return evaluate_perception_in_turn(*host, context, arguments);
                    const CompletedScope scope(*host);
                    return call(context, arguments); // WGA-80: the number a plan's call gets
                }
                if (context.serial_continuation_eligible()) {
                    context.request_serial();
                    return none();
                }
                return fail_turn_read("object turn dynamic-read tripwire: " + name + " (not at a suspendable call)");
            };
        }
        // Lookups inside the call see the caller's own staged creations.
        binding = [call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            const PendingScope scope(context);
            return call(context, arguments);
        };
        if (auto added = scripts.register_binding(name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // FindPlanet(name) in a galactic AI host: the planet of that authored name (case does not matter; a repeated name
    // answers its newest, highest ID: RGC-113), or nil when none matches. A missing or non-string name is a script error. The battle host
    // answers FindPlanet from its own objects instead (register_battle_object_bindings).
    if (host->galactic_planets_by_name) {
        add("FindPlanet", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            if (arguments.empty()) return script_error_exit(context, "FindPlanet -- No planet name set");
            const std::string* name = as_text(arguments[0]);
            if (name == nullptr) return script_error_exit(context, "FindPlanet -- Parameter 1 is not a valid string");
            const auto found = host->galactic_planets_by_name->find(ai::upper_case(*name));
            if (found == host->galactic_planets_by_name->end()) return none();
            return one(handle(handle_game_object, found->second));
        });
    }
    add("Suspend_AI", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* value = arguments.size() == 1 ? std::get_if<LuaNumber>(&arguments[0].data) : nullptr;
        if (value == nullptr) return fail("Suspend_AI expects one number");
        context.issue_command("tactical-suspend-ai", {number(*value)});
        return none();
    });
    // legacy #6634 (HCB-75): the cinematic bands of the battle HUD; presentation only, see verb_letter_box.
    add("Letter_Box_In", authoritative::letter_box_binding("Letter_Box_In", "in", std::string(verb_letter_box)));
    add("Letter_Box_Out", authoritative::letter_box_binding("Letter_Box_Out", "out", std::string(verb_letter_box)));
    // OA-05: takes no argument; only a battle holding its arrival has anything to release.
    add("Resume_Hyperspace_In", [](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        context.issue_command(std::string(verb_resume_arrival), {});
        return none();
    });
    // #7977 family 5 (story flags and events), battle hosts. A battle hosts no story plot, no flag store, no advisor text and
    // no objective list (the galactic session owns them), so each call validates its arguments like the galactic bindings
    // (galactic_story_scripts.cpp) where the original agrees; the effect a battle has no state for reports unsupported_api.
    // TL-S1/S2: the original sends the event to the active mode's own story mode, which hands it to that battle plot's active
    // sub-plots (WST-55). A story battle stages it for its story runtime with the object's type name; a battle without a plot
    // validates the call and notes that it reaches no sub-plot, never quietly.
    add("Story_Event", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty() || arguments.size() > 2 || as_text(arguments[0]) == nullptr)
            return fail("Story_Event expects a name and an optional object");
        const auto* object = arguments.size() == 2 ? as_handle(arguments[1], handle_game_object) : nullptr;
        if (arguments.size() == 2 && !std::holds_alternative<std::monostate>(arguments[1].data) && object == nullptr)
            return fail("Story_Event: the second argument must be a game object");
        if (!host->story_plots) {
            context.report(authoritative::codes::unsupported_api, "Story_Event(" + *as_text(arguments[0]) + ") reaches no sub-plot: this battle hosts no story plot");
            return none();
        }
        Value named;
        if (object != nullptr && host->view) {
            if (const auto* row = host->view->find(object->id)) {
                const auto type = host->types.find(row->type);
                if (type != host->types.end()) named = Value::text(type->second->name);
            }
        }
        context.issue_command(std::string(verb_story_event), {arguments[0], std::move(named)});
        return none();
    });
    // TL-S3: the original takes exactly (player, flag, object or nil, reset Boolean) and reads the battle's own AI flag store,
    // never the galactic story state. A story battle's plot sets those flags (its TRIGGER_AI rewards, WST-49), and `reset` clears
    // the one it reads. A battle without a plot has none, so the answer is false, reported with a note.
    add("Check_Story_Flag", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 4) return script_error_exit(context, "Check_AI_Story_Flag -- invalid number of parameters.  Expected between 4, got " + std::to_string(arguments.size()) + ".");
        if (as_handle(arguments[0], handle_player) == nullptr) return script_error_exit(context, "Check_AI_Story_Flag -- invalid type for parameter 1.  Expected player");
        if (as_text(arguments[1]) == nullptr) return script_error_exit(context, "Check_AI_Story_Flag -- invalid type for parameter 2.  Expected string");
        if (!std::holds_alternative<std::monostate>(arguments[2].data) && as_handle(arguments[2], handle_game_object) == nullptr)
            return script_error_exit(context, "Check_AI_Story_Flag -- target is not a game object; unable to check story flag.");
        if (!std::holds_alternative<bool>(arguments[3].data)) return script_error_exit(context, "Check_AI_Story_Flag -- invalid type for parameter 4; expected boolean.");
        if (host->story_plots && host->story_plots->flag) {
            // A flag set for a planet is keyed by a galactic object, which no object of the battle is.
            const bool set = std::holds_alternative<std::monostate>(arguments[2].data)
                && check_story_flag(context, *host->story_plots, static_cast<sim::galactic::story::Player>(as_handle(arguments[0], handle_player)->id),
                    *as_text(arguments[1]), std::get<bool>(arguments[3].data));
            return one(boolean(set));
        }
        context.report(authoritative::codes::unsupported_api, "Check_Story_Flag(" + *as_text(arguments[1]) + ") answers false: this battle hosts no story plot to set it");
        return one(boolean(false));
    });
    // WGUI-115: urgent advisor text. A battle stages it for the viewer; the galactic AI host's call is only noted.
    add("Game_Message", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1 || as_text(arguments[0]) == nullptr) return fail("Game_Message requires exactly one text key");
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            context.report(authoritative::codes::unsupported_api, "Game_Message: a galactic AI script's message is not shown; script continues");
            return none();
        }
        context.issue_presentation(std::string(verb_presentation_call), {Value::text("Game_Message"), Value::text(*as_text(arguments[0]))});
        return none();
    });
    // OPC-26: Add_Objective(text key[, battle information]) appends to the battle's objective list. A campaign battle stages the call
    // for the viewer, in command order with the story's objective rewards; no other host has an objective list, and notes it.
    add("Add_Objective", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty() || as_text(arguments[0]) == nullptr) return fail("Add_Objective expects a text key");
        if ((host->ai_world && host->ai_world->goal_mode() == "GALACTIC") || !host->setup.perception.campaign_game) {
            context.report(authoritative::codes::unsupported_api, "Add_Objective: no objective list is hosted here; script continues");
            return none();
        }
        const auto* information = arguments.size() > 1 ? std::get_if<bool>(&arguments[1].data) : nullptr;
        context.issue_command(std::string(verb_presentation_call), {Value::text("Add_Objective"), Value::text(*as_text(arguments[0])),
            Value::text(information != nullptr && *information ? "1" : "0")});
        return none();
    });
    for (const std::string_view name : {"Add_Planet_Highlight", "Remove_Planet_Highlight"})
        add(name, [name = std::string(name)](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            if (arguments.size() != 1 || as_handle(arguments[0], handle_game_object) == nullptr) return fail(name + " expects a planet");
            context.report(authoritative::codes::unsupported_api, name + " is unavailable: a battle has no galactic map");
            return none();
        });
    // OPC-17: Remove_All_Text() takes every story text line (the lines a SCREEN_TEXT reward shows) off the HUD; it reads no
    // argument. A battle stages the call for the viewer; the galactic AI host has no battle HUD and notes it.
    add("Remove_All_Text", [host](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            context.report(authoritative::codes::unsupported_api, "Remove_All_Text: no script text is hosted here; script continues");
            return none();
        }
        context.issue_command(std::string(verb_presentation_call), {Value::text("Remove_All_Text")});
        return none();
    });
    if (auto added = authoritative::register_string_compare(scripts); !added) errors.push_back(added.error());
    // L-51: the active mode's name. The galactic AI host shares these globals and has no battle.
    add("Get_Game_Mode", [host](BindingContext&, const ValueList&) {
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") return one(Value::text("Galactic"));
        const auto domain = host->world != nullptr ? host->world->domain() : tactical::BattleDomain::space;
        return one(Value::text(domain == tactical::BattleDomain::land ? "Land" : "Space"));
    });
    // L-51: the galactic mode is always a campaign game; a tactical battle is one only when it has a galactic parent.
    add("Is_Campaign_Game", [host, galactic = !tactical_world_queries](BindingContext&, const ValueList&) {
        return one(boolean(galactic || host->setup.perception.campaign_game));
    });
    // A player filter reads raw fog, which only the completed view holds: in an object turn the thread suspends and the
    // search runs in the turn's serial round, like EvaluatePerception (SOS-48).
    add("Find_Nearest", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const bool filtered = std::any_of(arguments.begin(), arguments.end(),
            [](const Value& value) { return as_handle(value, handle_player) != nullptr; });
        if (!host->in_object_turn || !filtered) return find_nearest(*host, context, arguments);
        if (host->object_turn_serial_round && host->completed_view) {
            const CompletedScope scope(*host);
            return find_nearest(*host, context, arguments);
        }
        if (!host->object_turn_serial_round && context.serial_continuation_eligible()) {
            context.request_serial();
            return none();
        }
        return find_nearest(*host, context, arguments); // trips the raw-fog tripwire
    });
    // legacy #1713 (RGC-119, RGC-113): the newest live object whose current type is the named one, any owner (see
    // first_object_of_type). nil when nothing matches or the name is unknown; a missing or non-string first argument is
    // an error and extra arguments are ignored.
    if (tactical_world_queries) add("Find_First_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const std::string* name = arguments.empty() ? nullptr : as_text(arguments[0]);
        // RS-01, L-61 (debug build): a first argument that is no string is a script error (under the original's lookup name).
        if (name == nullptr) return script_error_exit(context, "FindPlanet -- Parameter 1 is not a valid string");
        return first_object_of_type(*host, context, *name);
    });
    add("EvaluatePerception", [host, evaluator](BindingContext& context, const ValueList& arguments) {
        return evaluate_perception(*host, context, arguments, evaluator);
    });
    // WGA-80/81: preserve skirmish bindings when no real parent was supplied.
    if (tactical_world_queries || host->setup.evaluate_in_galactic_context) {
        add("Evaluate_In_Galactic_Context", [host, tactical_world_queries](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            if (tactical_world_queries && !host->setup.perception.campaign_game) {
                context.report(authoritative::codes::script_warning,
                    "Evaluate_In_Galactic_Context is only available in tactical games spawned from campaign mode");
                return none();
            }
            return evaluate_in_galactic_context(*host, context, arguments, tactical_world_queries && context.instance() >= first_object_instance);
        });
    }
    add("Find_Object_Type", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1 || as_text(arguments[0]) == nullptr) return fail("Find_Object_Type expects a name");
        const auto found = host->types_by_name.find(upper(*as_text(arguments[0])));
        if (found == host->types_by_name.end()) return none();
        return one(handle(handle_type, found->second->type_id));
    });
    // The staging itself (validation and the ordered creation command) is shared with Spawn_Unit and
    // Spawn_Special_Weapon, which a battle scheduler binds in tactical_object_bindings.cpp.
    if (tactical_world_queries) add("Create_Generic_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 3) return fail("Create_Generic_Object expects type, position and player");
        auto position = position_of(*host, arguments[1]);
        if (!position) if (const auto pending = pending_created_object(*host, context, arguments[1])) position = pending->position;
        const auto identity = stage_script_creation(host, context, "Create_Generic_Object", named_type(*host, arguments[0]), position,
            as_handle(arguments[2], handle_player), false);
        if (!identity) return core::Result<ValueList>::failure(identity.error());
        return one(handle(handle_game_object, identity.value()));
    });
    add("Script.Debug_Should_Issue_Event_Alert", [](BindingContext&, const ValueList&) { return one(boolean(false)); });
    // Debug output only (PGDebug): no effect on the game. The message of a script that ends itself with the library's
    // ScriptError is reported once (GOL-20).
    auto error_sinks = authoritative::script_error_sinks();
    add("_OuputDebug", noop());
    add("_ScriptMessage", std::move(error_sinks.script_message));
    add("_CustomScriptMessage", noop());
    add("_MessagePopup", noop());
    add("DumpCallStack", std::move(error_sinks.dump_call_stack));
    add("FogOfWar.Reveal_All", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        // V-20: tactical only, at least one argument, a player, and no returned value.
        if (!host->view) return fail("FogOfWar.Reveal_All: command only valid in a tactical game");
        if (arguments.empty()) return fail("FogOfWar.Reveal_All: requires a player argument");
        const Handle* player = as_handle(arguments[0], handle_player);
        if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max()
            || host->view->player(static_cast<tactical::PlayerId>(player->id)) == nullptr)
            return fail("FogOfWar.Reveal_All: expected a player object as first argument");
        auto issuer = static_cast<tactical::PlayerId>(player->id);
        // Project routing: retain the plan owner as issuer even when it reveals for the local player.
        if (host->engine != nullptr) {
            if (const ai::Plan* plan = host->engine->plan_of_instance(context.instance())) issuer = plan->player;
        }
        if (host->world != nullptr) {
            const auto players = host->world->players();
            const auto found = std::find_if(players.begin(), players.end(),
                [&](const tactical::Player& entry) { return entry.player_id == issuer && entry.commandable(); });
            if (found == players.end()) {
                const auto commandable = std::find_if(players.begin(), players.end(),
                    [](const tactical::Player& entry) { return entry.commandable(); });
                if (commandable == players.end()) return fail("FogOfWar.Reveal_All: tactical game has no command issuer");
                issuer = commandable->player_id;
            }
        }
        context.issue_command(std::string(verb_reveal_all),
            {number(LuaNumber(static_cast<std::int64_t>(issuer))), arguments[0]});
        return none();
    });
    // V-25: a fog command goes out in the recipient's name, or the plan owner's for a plan script; when that player cannot
    // issue commands (a story battle's background side), in the first commandable player's name.
    const auto fog_issuer = [host](BindingContext& context, std::optional<tactical::PlayerId> preferred)
        -> std::optional<tactical::PlayerId> {
        if (host->engine != nullptr)
            if (const ai::Plan* plan = host->engine->plan_of_instance(context.instance())) preferred = plan->player;
        if (host->world == nullptr) return preferred;
        const auto players = host->world->players();
        if (preferred && std::any_of(players.begin(), players.end(),
                [&](const tactical::Player& entry) { return entry.player_id == *preferred && entry.commandable(); }))
            return preferred;
        const auto commandable = std::find_if(players.begin(), players.end(),
            [](const tactical::Player& entry) { return entry.commandable(); });
        if (commandable == players.end()) return std::nullopt;
        return commandable->player_id;
    };
    // A reveal's command sequence names it: sequences never repeat within an instance.
    const auto fog_reveal_id = [](const BindingContext& context) -> std::optional<std::uint64_t> {
        constexpr unsigned sequence_bits = 20;
        if (context.instance() >= (std::uint64_t{1} << (63 - sequence_bits)) || context.command_sequence() >= (std::uint64_t{1} << sequence_bits))
            return std::nullopt;
        return ((context.instance() << sequence_bits) | context.command_sequence()) + 1;
    };
    // V-25: FogOfWar.Reveal(player, object or position, radius[, outer radius]) holds a circle of cells in that player's grid
    // until Undo_Reveal on the object it answers releases them. The radius is the outer one too when none is given.
    add("FogOfWar.Reveal", [host, fog_issuer, fog_reveal_id](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (!host->view) return fail("FogOfWar.Reveal: command only valid in a tactical game");
        if (arguments.size() < 2) return fail("FogOfWar.Reveal: requires at least 2 parameters: (player, object)");
        const Handle* player = as_handle(arguments[0], handle_player);
        if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max()
            || host->view->player(static_cast<tactical::PlayerId>(player->id)) == nullptr)
            return fail("FogOfWar.Reveal: expected a player object as first parameter");
        // The object form (an object and no radius) reveals what the object sees. No stock script uses it: it is noted and
        // answers an object whose Undo_Reveal does nothing.
        if (arguments.size() <= 2 && as_handle(arguments[1], handle_game_object) != nullptr) {
            context.report(authoritative::codes::unsupported_api, "FogOfWar.Reveal: the object form (what the object sees) is not hosted yet");
            return one(handle(handle_fog_reveal, 0));
        }
        if (arguments.size() < 3) return fail("FogOfWar.Reveal: expected a 3rd parameter for the reveal radius");
        const auto* inner = std::get_if<LuaNumber>(&arguments[2].data);
        const auto* outer = arguments.size() > 3 ? std::get_if<LuaNumber>(&arguments[3].data) : inner;
        if (inner == nullptr || outer == nullptr) return fail("FogOfWar.Reveal: the reveal radii must be numbers");
        const auto position = position_of(*host, arguments[1]);
        if (!position) return fail("FogOfWar.Reveal: unable to get a valid position from parameter 2");
        const auto issuer = fog_issuer(context, static_cast<tactical::PlayerId>(player->id));
        if (!issuer) return fail("FogOfWar.Reveal: tactical game has no command issuer");
        const auto id = fog_reveal_id(context);
        if (!id) return fail("FogOfWar.Reveal: reveal handle space exhausted");
        context.issue_command(std::string(verb_fog_reveal), {number(LuaNumber(static_cast<std::int64_t>(*issuer))), arguments[0],
            number(numeric::from_fixed(position->x)), number(numeric::from_fixed(position->y)), number(*inner), number(*outer),
            handle(handle_fog_reveal, *id)});
        return one(handle(handle_fog_reveal, *id));
    });
    // V-26: FogOfWar.Temporary_Reveal(player, object or position, radius) shows the circle once and holds nothing: the reveal and its
    // release go out together, so the cells clear and then regrow like ones a passing unit left (V-15). It answers nothing.
    add("FogOfWar.Temporary_Reveal", [host, fog_issuer, fog_reveal_id](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (!host->view) return script_error_exit(context, "FogOfWar.Temporary_Reveal: command only valid in a tactical game");
        if (arguments.size() < 2) return fail("FogOfWar.Temporary_Reveal: requires at least 2 parameters: (player, object)");
        const Handle* player = as_handle(arguments[0], handle_player);
        if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max()
            || host->view->player(static_cast<tactical::PlayerId>(player->id)) == nullptr)
            return fail("FogOfWar.Temporary_Reveal: expected a player object as first parameter");
        if (arguments.size() == 2) {
            context.report(authoritative::codes::unsupported_api, "FogOfWar.Temporary_Reveal: the form without a radius is not hosted yet");
            return none();
        }
        const auto* radius = std::get_if<LuaNumber>(&arguments[2].data);
        if (radius == nullptr) return fail("FogOfWar.Temporary_Reveal: the reveal radius must be a number");
        const auto position = position_of(*host, arguments[1]);
        if (!position) return fail("FogOfWar.Temporary_Reveal: unable to get a valid position from parameter 2");
        const auto issuer = fog_issuer(context, static_cast<tactical::PlayerId>(player->id));
        if (!issuer) return fail("FogOfWar.Temporary_Reveal: tactical game has no command issuer");
        const auto id = fog_reveal_id(context);
        if (!id) return fail("FogOfWar.Temporary_Reveal: reveal handle space exhausted");
        const auto by = number(LuaNumber(static_cast<std::int64_t>(*issuer)));
        context.issue_command(std::string(verb_fog_reveal), {by, arguments[0], number(numeric::from_fixed(position->x)),
            number(numeric::from_fixed(position->y)), number(*radius), number(*radius), handle(handle_fog_reveal, *id)});
        context.issue_command(std::string(verb_fog_undo_reveal), {by, handle(handle_fog_reveal, *id)});
        return none();
    });
    // V-25: Undo_Reveal() releases the reveal's cells; a second undo, or one on the object form's answer, does nothing.
    if (auto added = scripts.register_method(handle_fog_reveal, "Undo_Reveal",
            [fog_issuer](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
                const Handle* reveal = arguments.empty() ? nullptr : as_handle(arguments[0], handle_fog_reveal);
                if (reveal == nullptr || reveal->id == 0) return none();
                const auto issuer = fog_issuer(context, std::nullopt);
                if (!issuer) return fail("Undo_Reveal: tactical game has no command issuer");
                context.issue_command(std::string(verb_fog_undo_reveal),
                    {number(LuaNumber(static_cast<std::int64_t>(*issuer))), arguments[0]});
                return none();
            }); !added)
        errors.push_back(added.error());
    // WLEN-13: Force_Weather() puts the land battle's weather on its next pattern at once. A space battle has no weather.
    add("Force_Weather", [host, fog_issuer](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        if (host->setup.domain != tactical::BattleDomain::land) return none();
        const auto issuer = fog_issuer(context, std::nullopt);
        if (!issuer) return fail("Force_Weather: tactical game has no command issuer");
        context.issue_command(std::string(verb_force_weather), {number(LuaNumber(static_cast<std::int64_t>(*issuer)))});
        return none();
    });
    // Cancel_Fast_Forward(): ends the player's fast-forward of a cinematic; the battle has no cinematic fast-forward, so there
    // is nothing to end.
    add("Cancel_Fast_Forward", [](BindingContext&, const ValueList&) -> core::Result<ValueList> { return none(); });
    // Select_Object(object): the local selection, presentation only; the battle HUD does not take a script selection yet.
    add("Select_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1 || as_handle(arguments[0], handle_game_object) == nullptr) return fail("Select_Object expects a game object");
        context.report(authoritative::codes::unsupported_api, "Select_Object: the battle HUD does not take a script selection yet");
        return none();
    });
    // WHE-68 (debug build): parameter 1 is a table of objects, parameter 2 the radius.
    // Entries that are not objects warn; dead objects are skipped; the rest are
    // taken in ID order. Answers a position wrapper and its threat, or nil when
    // no center has positive threat. The initial centers draw from the
    // instance stream, the existing per-instance RNG seam.
    add("Find_Best_Local_Threat_Center", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2) return script_error_exit(context, "Find_Best_Local_Threat_Center -- invalid number of parameters. Expected 2");
        const auto* list = std::get_if<std::vector<Value>>(&arguments[0].data);
        if (list == nullptr) return script_error_exit(context, "Find_Best_Local_Threat_Center -- invalid type for parameter 1. Expected table.");
        const auto* radius = std::get_if<LuaNumber>(&arguments[1].data);
        if (radius == nullptr) return script_error_exit(context, "Find_Best_Local_Threat_Center -- invalid type for parameter 2. Expected number.");
        std::vector<const ViewUnit*> objects;
        for (const Value& entry : *list) {
            if (as_handle(entry, handle_game_object) == nullptr) {
                context.report(authoritative::codes::script_error, "Find_Best_Local_Threat_Center -- invalid type for entry in object table");
                continue;
            }
            if (const ViewUnit* unit = live_object(*host, entry)) objects.push_back(unit);
        }
        std::stable_sort(objects.begin(), objects.end(), [](const ViewUnit* a, const ViewUnit* b) { return a->id < b->id; });
        if (objects.empty()) {
            // WHE-68: an empty sample warns and returns nil; the next update
            // must still run (IG-2000 reaches this before its first sample).
            context.report(authoritative::codes::script_warning, "Find_Best_Local_Threat_Center -- no objects supplied");
            return none();
        }
        auto& random = context.random();
        const auto center = ai::local_threat_center(objects, *radius * *radius,
            [&](const ViewUnit& unit) {
                // The company type's power: a team's own (squadron) type, else the object's.
                const AiType* type = host->type(unit.type);
                return type != nullptr ? type->combat_power : LuaNumber{};
            },
            [&](LuaNumber low, LuaNumber high) {
                if (high < low) std::swap(low, high);
                const auto fraction = ai::to_single(LuaNumber(random.next_in_range(0, 32767)) / LuaNumber(32767));
                return ai::to_single(low + ai::to_single(fraction * ai::to_single(high - low)));
            });
        if (!(LuaNumber(0) < center.threat)) return none();
        return core::Result<ValueList>::success(ValueList{position_handle(center.x, center.y), number(center.threat)});
    });
    register_plan_bindings(scripts, host, errors);
    // A plan's definition load (PGAICommands Set_Contrast_Values) builds its contrast lists. The
    // lists feed the goal system's contrast sizing, which is not hosted: the handle is opaque
    // and Parse only checks its arguments (the host's own contrast weights, FH-30, come from
    // the same function through load_contrast).
    if (install_type_lists) add("WeightedTypeList.Create", [](BindingContext&, const ValueList&) { return one(handle(handle_type_list, 1)); });
    // OPC-C2 (#8641): EvaluateTypeList(player, AI target, weighted type list) answers, in the original, a table of one Boolean per list
    // entry (the perception system's enemy-units bitfield at the target for the entry's type or category). The argument checks follow
    // the original (debug build): a count other than three, a first parameter that is no player, a target whose object is gone and a
    // third parameter that is no weighted type list are script errors; a second parameter that is no AI target answers nothing without an
    // error. The type lists of this host are opaque (Parse keeps no entries) and the perception bitfield is not hosted, so the call
    // notes that and answers nil, which the stock hero-plan scripts read as a weight of zero (Get_Target_Weight). Open on the fidelity
    // list: real entries and the bitfield, with the hero plan attachment that is their only consumer.
    if (install_type_lists) add("EvaluateTypeList", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 3)
            return fail("EvaluateTypeList: expected 3 parameters, got " + std::to_string(arguments.size()) + ".");
        if (as_handle(arguments[0], handle_player) == nullptr)
            return fail("EvaluateTypeList: parameter 1 must be a player.");
        const Handle* target = as_handle(arguments[1], ai::handle_ai_target);
        if (target == nullptr) return none();
        if (host->engine != nullptr && host->engine->target(target->id) == nullptr)
            return fail("EvaluateTypeList: the AI target no longer exists.");
        if (as_handle(arguments[2], handle_type_list) == nullptr)
            return fail("EvaluateTypeList: parameter 3 must be a weighted type list.");
        context.report(authoritative::codes::unsupported_api,
            "EvaluateTypeList: the type lists and the perception bitfield are not hosted; the call answers nil (a weight of zero)");
        return none();
    });
}

namespace {

// FH-23: the health bar's value. A type that dies with its last destroyable hardpoint shows the lower of its hull share and its
// destroyable hardpoints' health share, which is 0 once every one is destroyed.
LuaNumber hull_share(const tactical::DurabilityProfile* profile, const math::Fixed hull, const math::Fixed max_hull,
    const std::span<const std::pair<math::Fixed, math::Fixed>> hardpoint_health) {
    auto fraction = math::divide(hull, max_hull);
    if (!fraction) return LuaNumber(1);
    auto share = std::clamp(fraction.value(), math::Fixed{}, math::Fixed::from_raw(math::Fixed::scale));
    if (profile != nullptr && profile->destroyed_with_hardpoints) {
        math::Fixed health{}, maximum{};
        bool destroyable = false, summed = true;
        for (std::size_t index = 0; index < profile->hardpoints.size() && index < hardpoint_health.size(); ++index) {
            if (!profile->hardpoints[index].destroyable) continue;
            destroyable = true;
            summed = summed && math::try_add(health, std::max(hardpoint_health[index].first, math::Fixed{}), health)
                && math::try_add(maximum, hardpoint_health[index].second, maximum);
        }
        math::Fixed hardpoints{};
        if (destroyable && summed && (health.raw() <= 0 || maximum.raw() <= 0 || math::try_divide(health, maximum, hardpoints)))
            share = std::min(share, std::clamp(hardpoints, math::Fixed{}, math::Fixed::from_raw(math::Fixed::scale)));
    }
    return numeric::from_fixed(share);
}

// TL-09: the original applies Take_Damage at once, so a script that damages an object and then reads it in the same service
// reads the damaged object (FH-23). The calls reach the sim as queued commands; this instance's own staged Take_Damage calls on the
// object (with its staged Set_Cannot_Be_Killed state at each call) stand in for them here, applied to a copy of the object's
// health the way the command applies them. Not in an object turn, and not for an object the world does not hold yet.
std::optional<tactical::TacticalSession::ScriptedDamagePreview> staged_damage(const Host& host, BindingContext& context,
    const ViewUnit& unit) {
    if (host.world == nullptr || host.in_object_turn) return std::nullopt;
    const auto staged = context.staged_commands();
    context.charge_host_work(staged.size());
    std::vector<tactical::TacticalSession::ScriptedHit> hits;
    std::optional<bool> cannot_be_killed;
    for (const auto& command : staged) {
        const bool damage = command.verb == verb_take_damage;
        if ((!damage && command.verb != verb_set_cannot_be_killed) || command.arguments.size() < 3) continue;
        const auto* object = as_handle(command.arguments[1], handle_game_object);
        if (object == nullptr || unit_by_id(host, object->id) != &unit) continue;
        if (!damage) {
            if (const auto* flag = std::get_if<bool>(&command.arguments[2].data)) cannot_be_killed = *flag;
            continue;
        }
        const auto* amount = std::get_if<LuaNumber>(&command.arguments[2].data);
        if (amount == nullptr) continue;
        const auto fixed = numeric::to_fixed(*amount);
        if (!fixed || fixed.value().raw() < 0) continue;
        tactical::TacticalSession::ScriptedHit hit{fixed.value(), tactical::hull_target, cannot_be_killed};
        if (command.arguments.size() == 4) {
            const auto* index = std::get_if<LuaNumber>(&command.arguments[3].data);
            if (index == nullptr) continue;
            const auto value = numeric::to_exact_integer(*index);
            if (!value || value.value() < 0 || value.value() >= std::numeric_limits<std::uint32_t>::max()) continue;
            hit.target = static_cast<std::uint32_t>(value.value());
        }
        hits.push_back(hit);
    }
    if (hits.empty()) return std::nullopt;
    context.charge_host_work(hits.size());
    return host.world->preview_scripted_damage(unit.id, hits);
}

// The object's shield share (0 without shields), with this instance's own Take_Damage calls of the service applied (TL-09).
LuaNumber shield_share(const Host& host, BindingContext& context, const ViewUnit& unit) {
    if (const auto damaged = staged_damage(host, context, unit); damaged && unit.max_shields && unit.max_shields->raw() > 0)
        return numeric::from_fixed(damaged->state.shields) / numeric::from_fixed(*unit.max_shields);
    return unit.shield;
}

// FH-25: the object that stands for a squad in Should_Switch_Weapons: its first living member, or nothing when none is left.
// Any other object stands for itself.
const ViewUnit* switch_member(const Host& host, const ViewUnit& unit) {
    if (const auto squad = land_squad_view(host, unit); squad && squad->root == unit.id)
        return squad->members.empty() ? nullptr : squad->members.front();
    return projectile_leader(host, unit);
}

// FH-25: whether another projectile type of the shooter would do strictly more to the layer the target shows now. `current`
// is the caller's own projectile index and `skipped` its first member's: they differ only for a squad after a swap.
bool better_projectile(const Host& host, const AiType& shooter, const std::size_t current, const std::size_t skipped,
    const std::string& armor, const bool shield_up) {
    const auto& projectiles = shooter.switch_projectiles;
    const auto score = [&](const AiProjectile& projectile, const math::Fixed damage) {
        const auto& multipliers = host.setup.content.armor_multipliers;
        const auto found = multipliers.find({projectile.damage_type, armor});
        return numeric::from_fixed(damage) * (found == multipliers.end() ? LuaNumber(1) : numeric::from_fixed(found->second));
    };
    const auto hits = [&](const AiProjectile& projectile) { return shield_up ? projectile.shield_damage : projectile.hitpoint_damage; };
    // The projectile in use counts with its direct damage only, every other one with the larger of its two damages.
    const auto& used = projectiles[current];
    const LuaNumber held = hits(used) ? score(used, used.damage) : LuaNumber(0);
    for (std::size_t index = 0; index < projectiles.size(); ++index) {
        if (index == skipped || !hits(projectiles[index])) continue;
        if (held < score(projectiles[index], std::max(projectiles[index].damage, projectiles[index].blast_damage))) return true;
    }
    return false;
}

// FH-23, DT-04: a team object (a squadron's container, not a lone flyer) answers the health queries for its live members.
std::vector<const ViewUnit*> team_members(const Host& host, const ViewUnit& unit) {
    std::vector<const ViewUnit*> members;
    if (!unit.is_team() || host.view == nullptr) return members;
    for (const sim::EntityId id : unit.members)
        if (const ViewUnit* member = host.view->find(id)) members.push_back(member);
    return members;
}

// DT-04: a team's summed health and summed rate of damage taken, over its DAMAGE_TRACKING members.
std::pair<math::Fixed, math::Fixed> team_damage(const std::vector<const ViewUnit*>& members) {
    std::int64_t health = 0, rate = 0;
    constexpr std::int64_t top = std::numeric_limits<std::int64_t>::max();
    for (const ViewUnit* member : members) {
        if (!member->damage_tracking) continue;
        const std::int64_t hull = member->hull ? std::max<std::int64_t>(0, member->hull->raw()) : 0;
        const std::int64_t taken = std::max<std::int64_t>(0, member->damage_rate.raw());
        health = hull > top - health ? top : health + hull;
        rate = taken > top - rate ? top : rate + taken;
    }
    return {math::Fixed::from_raw(health), math::Fixed::from_raw(rate)};
}

} // namespace

Binding hull_query(const HostPtr& host) {
    return [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (unit->is_team()) {
            const auto members = team_members(*host, *unit);
            if (members.empty()) return one(number(LuaNumber(0)));
            LuaNumber total(0);
            for (const ViewUnit* member : members) {
                const auto damaged = staged_damage(*host, context, *member);
                total += damaged && damaged->profile.max_hull.raw() > 0
                    ? hull_share(nullptr, damaged->state.hull, damaged->profile.max_hull, {})
                    : member->health;
            }
            return one(number(total / LuaNumber(static_cast<std::int64_t>(members.size()))));
        }
        if (const auto damaged = staged_damage(*host, context, *unit); damaged && damaged->profile.max_hull.raw() > 0) {
            std::vector<std::pair<math::Fixed, math::Fixed>> hardpoints;
            for (std::size_t index = 0; index < damaged->profile.hardpoints.size() && index < damaged->state.hardpoints.size(); ++index)
                hardpoints.emplace_back(damaged->state.hardpoints[index], damaged->profile.hardpoints[index].max_health);
            return one(number(hull_share(&damaged->profile, damaged->state.hull, damaged->profile.max_hull, hardpoints)));
        }
        if (!unit->hull || !unit->max_hull || unit->max_hull->raw() <= 0) return one(number(LuaNumber(1)));
        const auto* profile = host->world != nullptr ? host->world->durability().find(unit->type) : nullptr;
        return one(number(hull_share(profile, *unit->hull, *unit->max_hull, unit->hardpoint_health)));
    };
}

void register_methods(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors, bool install_type_lists) {
    const auto guard_dynamic_read = [host](std::string_view name, Binding binding) -> Binding {
        return [host, name = std::string(name), call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            if (host->in_object_turn) return fail_turn_read("object turn dynamic-read tripwire: " + name);
            return call(context, arguments);
        };
    };
    const auto object = [&](std::string_view name, Binding binding) {
        if (name == "Fire_Special_Weapon" || name == "Can_Move")
            binding = guard_dynamic_read(name, std::move(binding));
        // Lookups inside the call see the caller's own staged creations.
        binding = [call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            const PendingScope scope(context);
            return call(context, arguments);
        };
        if (auto added = scripts.register_method(handle_game_object, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    const auto player = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(handle_player, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    const auto type = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(handle_type, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // POF-01: Prevent_Opportunity_Fire(flag) on a dead object answers nothing; otherwise it takes exactly one boolean (a
    // script error otherwise) and queues one replay command for the next tick (the mark is simulation state). The sim sets
    // the mark on the object and, for a squadron, on each member.
    object("Prevent_Opportunity_Fire", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Prevent_Opportunity_Fire -- invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (!std::holds_alternative<bool>(arguments[1].data))
            return script_error_exit(context, "Prevent_Opportunity_Fire -- invalid type for parameter 1.  Expected boolean.");
        context.issue_command(std::string(verb_prevent_opportunity_fire),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Mark_Parent_Mode_Object_For_Death(): the object's galactic counterpart dies after the battle. A battle-only object (a
    // script's spawn) has no galactic counterpart and never returns to the galaxy, so there is nothing to mark.
    object("Mark_Parent_Mode_Object_For_Death", [](BindingContext&, const ValueList&) -> core::Result<ValueList> { return none(); });
    // TL-27: Enable_As_Actor() makes sure that the player keeps its battle AI, or gets one, until the battle ends; it switches
    // nothing off. The arguments are not checked. The player must hold an AI player type, with a side in the battle or without
    // one, or the script ends. A side that the computer plays keeps its AI here anyway. For the others the original creates a
    // battle AI and we do not: that is noted once for each script and player. What was noted is session memory, never saved: a
    // loaded battle notes it again, and a call costs the same either way.
    struct ActorNotes {
        std::mutex mutex; // scripts of one tick run on several workers
        std::set<std::pair<std::uint64_t, tactical::PlayerId>> made;
    };
    player("Enable_As_Actor", [host, notes = std::make_shared<ActorNotes>()](BindingContext& context, const ValueList& arguments)
            -> core::Result<ValueList> {
        const auto id = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const auto side = host->players.find(id);
        const std::string* faction = nullptr;
        bool played = false, profile = false;
        if (side != host->players.end()) {
            faction = &side->second->faction;
            played = side->second->ai && !host->ai_controller_taken(id) && !host->switch_pending.contains(id);
            profile = side->second->profile;
        } else {
            const auto& campaign = host->setup.campaign_players;
            const auto absent = std::find_if(campaign.begin(), campaign.end(), [&](const auto& entry) { return entry.player == id; });
            if (absent != campaign.end()) { faction = &absent->faction; profile = absent->profile; }
        }
        if (!played && !profile) return script_error_exit(context, "Enable_As_Actor -- the player has no AI player attached.");
        if (played) return none();
        const auto message = "Enable_As_Actor: no battle AI is created yet for " + upper(*faction) + ", which the computer does not play in this battle";
        const bool first = [&] {
            const std::lock_guard lock(notes->mutex);
            return notes->made.emplace(context.instance(), id).second;
        }();
        if (first) context.report(authoritative::codes::unsupported_api, message);
        else context.charge_host_work(1 + authoritative::codes::unsupported_api.size() + message.size()); // what the note costs
        return none();
    });
    // TL-26: player.Select_Object(object) puts the object in that player's selection. The battle HUD does not take a script
    // selection yet, so after the checks the call is noted.
    player("Select_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2)
            return fail("Select_Object -- invalid number of parameters.  Expected 1, got " + std::to_string(arguments.size() - 1) + ".");
        if (live_object(*host, arguments[1]) == nullptr) return fail("Select_Object -- invalid type for parameter 1.  Expected game object.");
        context.report(authoritative::codes::unsupported_api, "Select_Object: the battle HUD does not take a script selection yet");
        return none();
    });
    // Arguments start with the handle itself. A method on a dead object gives nothing (the
    // wrappers assert and return no value).
    object("Is_Valid", [host](BindingContext& context, const ValueList& arguments) {
        if (pending_created_object(*host, context, arguments[0])) return one(boolean(true));
        auto immediate = galactic_immediate_query(context, *host, "galactic.created_valid", {arguments[0]});
        if (!immediate || !immediate.value().empty()) return immediate;
        return one(boolean(live_object(*host, arguments[0]) != nullptr));
    });
    object("Get_Type", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (const auto unit = pending_created_object(*host, context, arguments[0])) return one(handle(handle_type, unit->type));
        auto immediate = galactic_immediate_query(context, *host, "galactic.created_type", {arguments[0]});
        if (!immediate || !immediate.value().empty()) return immediate;
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        return one(handle(handle_type, host->ai_world ? host->ai_world->script_type(unit->id, unit->type) : unit->type));
    });
    object("Get_Owner", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (const auto unit = pending_created_object(*host, context, arguments[0])) return one(handle(handle_player, unit->owner));
        auto immediate = galactic_immediate_query(context, *host, "galactic.created_owner", {arguments[0]});
        if (!immediate || !immediate.value().empty()) return immediate;
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        return one(handle(handle_player, unit->owner));
    });
    object("Get_Position", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (const auto unit = pending_created_object(*host, context, arguments[0])) return one(position_object(unit->position));
        auto immediate = galactic_immediate_query(context, *host, "galactic.created_position", {arguments[0]});
        if (!immediate || !immediate.value().empty()) return immediate;
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        // TL-17: the original cancel places the arriving object at its exit at once, so a script that cancels and then
        // reads the position (the eaw-layerz pattern: Cancel_Hyperspace, then Teleport(Get_Position() + height)) reads the
        // exit, not the lane point it is still flying from. The cancel itself reaches the sim as a queued command; this
        // instance's own staged cancel stands in for it here, when it is the caller's latest staged command that moves the
        // object. Only an arriving ship (the cancel binding already gates on the type; no squadron container or craft, as
        // the sim skips those).
        if (unit->arrival_exit && !unit->container && !unit->craft) {
            const auto* object = as_handle(arguments[0], handle_game_object);
            const auto staged = context.staged_commands();
            context.charge_host_work(staged.size());
            for (auto at = staged.rbegin(); object != nullptr && at != staged.rend(); ++at) {
                const bool cancel = at->verb == verb_cancel_hyperspace;
                if (!cancel && at->verb != verb_teleport_position && at->verb != verb_teleport_and_face && at->verb != verb_hyperspace_in)
                    continue;
                const auto* moved = at->arguments.size() >= 2 ? as_handle(at->arguments[1], handle_game_object) : nullptr;
                if (moved == nullptr || moved->id != object->id) continue;
                if (cancel) return one(position_object(*unit->arrival_exit));
                break;
            }
        }
        return one(position_object(unit->position));
    });
    object("Get_Distance", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || arguments.size() < 2) return none();
        // EX-51: use the same position extraction as movement and TaskForce
        // distance, including an AI target's live object or region centre.
        const auto other = unit_destination(*host, *unit, arguments[1], false, false);
        if (!other) return fail("Get_Distance: parameter 1 is not a live object or a position");
        const auto length = distance(unit->position, other->position);
        if (!length) return fail("Get_Distance: distance out of range");
        return one(number(numeric::from_fixed(*length)));
    });
    const auto has_bits = [host](bool categories) {
        return [host, categories](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
            const ViewUnit* unit = live_object(*host, arguments[0]);
            if (unit == nullptr) return none();
            if (arguments.size() != 2 || as_text(arguments[1]) == nullptr) return fail("expects one name");
            const auto& names = categories ? host->setup.content.categories : host->setup.content.properties;
            // EX-56: both APIs parse an authored bitmask and test any overlap.
            std::uint64_t requested{};
            const auto requested_names = ai::split_names(*as_text(arguments[1]), "|");
            if (requested_names.empty()) return fail("unknown name " + *as_text(arguments[1]));
            for (const auto& name : requested_names) {
                const auto bit = names.find(upper(name));
                if (bit == names.end()) return fail("unknown name " + name);
                requested |= bit->second;
            }
            const AiType* type = host->type(unit->type);
            const std::uint64_t bits = type == nullptr ? 0 : (categories ? type->category_bits : type->property_bits);
            return one(boolean((bits & requested) != 0));
        };
    };
    // OPC-18 (debug build): Highlight(on[, height]) / Highlight_Small(on[, height]) put the highlight marker on the object, raised
    // by the height along its up axis, or take the newest one off. One or two parameters, a Boolean and then a number; any other
    // shape is a script error. A dead receiver answers nothing. A battle stages the call for the viewer; the galactic AI host
    // has no battle scene and notes it.
    for (const std::string_view name : {"Highlight", "Highlight_Small"})
        object(name, [host, name = std::string(name)](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const ViewUnit* unit = live_object(*host, arguments[0]);
            if (unit == nullptr) return none();
            const std::size_t count = arguments.size() - 1;
            if (count < 1 || count > 2) return fail(name + " -- invalid number of parameters.  Expected 1 or 2.");
            const auto* on = std::get_if<bool>(&arguments[1].data);
            if (on == nullptr) return fail(name + " -- invalid type for parameter 1.  Expected boolean.");
            math::Fixed height{};
            if (count == 2) {
                const auto* number = std::get_if<LuaNumber>(&arguments[2].data);
                if (number == nullptr) return fail(name + " -- invalid type for parameter 2.  Expected number.");
                const auto fixed = numeric::to_fixed(*number);
                if (!fixed) return fail(name + " -- the height is outside the supported range.");
                height = fixed.value();
            }
            if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
                context.report(authoritative::codes::unsupported_api, name + ": no battle scene is hosted here; script continues");
                return none();
            }
            context.issue_command(std::string(verb_presentation_call), {Value::text(name), Value::text(std::to_string(unit->id)),
                Value::text(*on ? "1" : "0"), Value::text(std::to_string(height.raw()))});
            return none();
        });
    object("Is_Category", has_bits(true));
    object("Has_Property", has_bits(false));
    object("Get_Attack_Target", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto target = unit->formation_target != 0 ? unit->formation_target : unit->attack_target;
        if (target == 0 || host->view->find(target) == nullptr) return none();
        return one(handle(handle_game_object, target));
    });
    object("Get_Hull", hull_query(host));
    // TL-03 (debug build): Make_Invulnerable(enabled) takes exactly one boolean (a script error otherwise).
    // True sets the object's script-invulnerable behaviour unless it is already set (idempotent, no
    // stacking, no expiry); false clears it; a squadron applies it to each member. The flag is simulation
    // state, so a valid call queues a replay command for the next tick and answers nothing; a dead object
    // answers nothing like its siblings. The retail "active mode flag" gate is unverified (fidelity list).
    object("Make_Invulnerable", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Make_Invulnerable: invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (!std::holds_alternative<bool>(arguments[1].data))
            return script_error_exit(context, "Make_Invulnerable: invalid type for parameter 1.  Expected boolean.");
        const ViewUnit* unit = live_object(*host, arguments[0]);
        context.issue_command(std::string(verb_make_invulnerable),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // SCK-01 (debug build): Set_Cannot_Be_Killed(flag) takes exactly one boolean (a script error otherwise). A valid call
    // queues one replay command for the next tick (the flag is simulation state) and answers nothing; the sim applies it
    // to the object and, for a squadron, to each member. A dead object answers nothing like its siblings.
    object("Set_Cannot_Be_Killed", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Set_Cannot_Be_Killed -- invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (!std::holds_alternative<bool>(arguments[1].data))
            return script_error_exit(context, "Set_Cannot_Be_Killed -- invalid type for parameter 1.  Expected boolean.");
        if (unit == nullptr) return none();
        context.issue_command(std::string(verb_set_cannot_be_killed),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // MAT-23: Set_Importance(number) sets a rank for which no reader was found in the original, so a well-formed call changes nothing here;
    // without the name the calling thread of a mod's menu script would end here.
    // L-61 (debug build): the count is checked first, a dead object then answers nothing, and only then is the type checked.
    object("Set_Importance", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Set_Importance -- invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (live_object(*host, arguments[0]) == nullptr) return none();
        if (std::get_if<LuaNumber>(&arguments[1].data) == nullptr)
            return script_error_exit(context, "Set_Importance -- invalid type for parameter 1.  Expected number.");
        return none();
    });
    // SMS-01 (debug build): Override_Max_Speed(speed | false). No argument is a script error. A number sets the object's script
    // speed override (it replaces the type's Max_Speed before the other speed factors), false clears it, and any other value
    // (true, a string) changes nothing. A negative or out-of-range number is a script error here (the original takes any
    // float; a negative speed is unverified). The override is simulation state: a valid call queues one replay command for
    // the next tick and answers nothing; a dead object answers nothing. Only the object itself is touched, never a team's
    // members.
    object("Override_Max_Speed", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (arguments.size() < 2) return script_error_exit(context, "Override_Max_Speed -- Expected a number or boolean parameter.");
        if (unit == nullptr) return none();
        const auto* flag = std::get_if<bool>(&arguments[1].data);
        const auto* speed = std::get_if<LuaNumber>(&arguments[1].data);
        if (speed != nullptr) {
            const auto fixed = numeric::to_fixed(*speed);
            if (!fixed || fixed.value().raw() < 0) return fail("Override_Max_Speed -- the speed is outside the supported range.");
        } else if (flag == nullptr || *flag) {
            return none();
        }
        context.issue_command(std::string(verb_override_max_speed),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // HD-30 (debug build): Take_Damage(amount[, hardpoint name]) takes 1 or 2 arguments (a number, then a string).
    // The name must be a hardpoint some type defines (a script error otherwise); the retail call then passes the
    // hardpoint's collision mesh, and the object damages the hardpoint that owns that mesh when it has one and it
    // can be destroyed, else its hull. The damage is the debug-cheat kind: scripted damage that the sim applies
    // through the replay command queue (DamagePayload, shields first under the damage rules). A team applies it to
    // each member, each resolving the hardpoint from its own type. A dead object warns in retail and answers nothing
    // here. An amount outside the fixed-point range is a script error; a negative amount is not queued (the sim's
    // scripted damage takes amounts >= 0; retail's float path for a negative amount is unverified).
    object("Take_Damage", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const std::size_t count = arguments.size() - 1;
        if (count != 1 && count != 2)
            return script_error_exit(context, "Take_Damage: invalid number of parameters.  Expected 1 or 2, got " + std::to_string(count) + ".");
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (!std::holds_alternative<LuaNumber>(arguments[1].data))
            return script_error_exit(context, "Take_Damage: invalid type for parameter 1.  Expected number.");
        std::string mesh;
        if (count == 2) {
            const std::string* name = as_text(arguments[2]);
            if (name == nullptr) return script_error_exit(context, "Take_Damage: invalid type for parameter 2.  Expected string.");
            const auto upper = [](std::string text) { for (char& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A')); return text; };
            const std::string wanted = upper(*name);
            const auto found = host->hardpoint_mesh(wanted);
            if (!found) return script_error_exit(context, "Take_Damage: unknown hard point " + *name + ".");
            mesh = *found;
        }
        const auto fixed = numeric::to_fixed(std::get<LuaNumber>(arguments[1].data));
        if (!fixed) return fail("Take_Damage: invalid value for parameter 1.  The amount is out of range.");
        if (fixed.value().raw() < 0) return none();
        // The retail team loop damages each member by the mesh name, so every member resolves the hardpoint from its own
        // type: the first hardpoint with that collision mesh, and only when it can be destroyed (else the hull).
        const auto send = [&](const ViewUnit& target) {
            // A neutral land placement can damage itself before it has a commandable owner.
            const auto issuer = host->setup.domain == tactical::BattleDomain::land ? script_issuer(*host, target.owner) : target.owner;
            ValueList command{number(LuaNumber(static_cast<std::int64_t>(issuer))),
                handle(handle_game_object, target.id), arguments[1]};
            if (const AiType* type = host->type(target.type); type != nullptr && !mesh.empty()) {
                for (std::size_t i = 0; i < type->hardpoint_meshes.size(); ++i) {
                    if (type->hardpoint_meshes[i] != mesh) continue;
                    if (i < type->hardpoint_destroyable.size() && type->hardpoint_destroyable[i])
                        command.push_back(number(LuaNumber(static_cast<std::int64_t>(i))));
                    break;
                }
            }
            context.issue_command(std::string(verb_take_damage), std::move(command));
        };
        if (unit->container) {
            for (const sim::EntityId member : unit->members)
                if (const ViewUnit* craft = unit_by_id(*host, member)) send(*craft);
        } else {
            send(*unit);
        }
        return none();
    });
    // Prevent_All_Fire(enabled) (debug build): exactly one boolean (a script error otherwise). True disables every
    // weapon hardpoint, the targeting and fire behaviours of the object, and each member of a team; false enables them
    // again. The flag is simulation state: a valid call queues a replay command for the next tick and answers nothing;
    // a dead object answers nothing like its siblings.
    object("Prevent_All_Fire", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Prevent_All_Fire: invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (!std::holds_alternative<bool>(arguments[1].data))
            return script_error_exit(context, "Prevent_All_Fire: invalid type for parameter 1.  Expected boolean.");
        context.issue_command(std::string(verb_prevent_all_fire),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Teleport_And_Face(object) (debug build): exactly one game object (a script error for a position, another type or
    // a dead object). The caller leaves its garrison, moves to the object's position and takes its facing. The sim
    // applies it through the replay command queue and stops the unit where it lands; a squadron or one of its craft
    // is not moved (they fly by their squadron). A dead caller answers nothing.
    object("Teleport_And_Face", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Teleport_And_Face: invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        if (as_handle(arguments[1], handle_position) != nullptr)
            return script_error_exit(context, "Teleport_And_Face: Expected game object for parameter 1, got position instead.");
        if (as_handle(arguments[1], handle_game_object) == nullptr)
            return script_error_exit(context, "Teleport_And_Face: Expected game object for parameter 1.");
        const ViewUnit* target = live_object(*host, arguments[1]);
        if (target == nullptr) return script_error_exit(context, "Teleport_And_Face: Invalid game object given for parameter 1.");
        if (is_hint_object(target->id)) {
            // BHR-01, TL-10: a map marker is no simulation object, so the caller goes to its point and takes the facing the
            // map placed it with.
            const auto& facing = target->rotation;
            context.issue_command(std::string(verb_teleport_position),
                {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], number(numeric::from_fixed(target->position.x)),
                 number(numeric::from_fixed(target->position.y)), number(numeric::from_fixed(target->position.z)),
                 number(numeric::from_fixed(facing.x)), number(numeric::from_fixed(facing.y)), number(numeric::from_fixed(facing.z)),
                 number(numeric::from_fixed(facing.w))});
            return none();
        }
        context.issue_command(std::string(verb_teleport_and_face),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Teleport(position) (debug build): exactly one argument, resolved as a position (a position wrapper, an object or a
    // plain list; a script error otherwise), then the caller moves to the point (z included) keeping its facing and stops
    // there. Only in a tactical mode (a script error in the galactic host). The sim applies it through the replay command
    // queue; a squadron container takes its members along with their offsets, a craft alone is not moved. Garrisons are a
    // land-battle concept, so there is none to leave here. A dead caller answers nothing.
    object("Teleport", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC")
            return script_error_exit(context, "Teleport: this function may only be used in tactical modes.");
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Teleport: invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        const auto point = position_of(*host, arguments[1]);
        if (!point) return script_error_exit(context, "Teleport: unable to deduce a position from parameter 1.");
        context.issue_command(std::string(verb_teleport_position),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], number(numeric::from_fixed(point->x)),
             number(numeric::from_fixed(point->y)), number(numeric::from_fixed(point->z))});
        new_orders(context, *unit);
        return none();
    });
    // Hide(flag) (debug build): the flag is required and must be a boolean (a script error otherwise); the object's model
    // and attached sound are hidden or shown. A presentation flag the sim keeps and checkpoints; no combat effect. The
    // retail "object has no model" error is not hosted (the host has no model table); a dead caller answers nothing.
    object("Hide", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() < 2) return script_error_exit(context, "Hide: Missing required boolean parameter.");
        if (!std::holds_alternative<bool>(arguments[1].data)) return script_error_exit(context, "Hide: Expected bool parameter.");
        // The sounds know the battle's own ID, not the reference a script holds for a unit it created (SSU-12).
        context.issue_command(std::string(verb_hide_sound), {handle(handle_game_object, unit->id), arguments[1]});
        context.issue_command(std::string(verb_hide), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Set_Selectable(flag) (debug build): exactly one argument (a script error naming
    // the count otherwise), a dead object warns and answers nothing, a non-boolean is a script error, and an object
    // without the SELECTABLE behaviour warns ("not selectable") and changes nothing. Otherwise the object is deselected
    // (its team members too) and its selection data takes the flag: a false flag makes the unit refuse player selection.
    object("Set_Selectable", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() != 2)
            return script_error_exit(context, "Set_Selectable: invalid number of parameters.  Expected 1, got " + std::to_string(arguments.size() - 1) + ".");
        if (!std::holds_alternative<bool>(arguments[1].data)) return script_error_exit(context, "Set_Selectable: invalid type for parameter 1.  Expected boolean.");
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !type->selectable) {
            context.report(authoritative::codes::script_warning, "Set_Selectable: this object is not selectable.");
            return none();
        }
        context.issue_command(std::string(verb_selectable), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Cancel_Hyperspace() (TL-17, debug build): reads no argument and answers nothing. A dead object does nothing; outside a
    // space battle, or on an object without a fighter or simple space locomotor, the call does nothing. Otherwise the sim
    // ends the object's hyperspace arrival sequence at once (an object that is not arriving is left alone there).
    object("Cancel_Hyperspace", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if ((host->ai_world && host->ai_world->goal_mode() == "GALACTIC") || (host->world != nullptr ? host->world->domain() : tactical::BattleDomain::space) != tactical::BattleDomain::space)
            return none();
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !type->cancels_hyperspace) return none();
        context.issue_command(std::string(verb_cancel_hyperspace), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], number(LuaNumber(0))});
        return none();
    });
    // Cinematic_Hyperspace_In(frames) (debug build): one number (a script error otherwise: none given, or not a number),
    // an object that cannot move is a script error, and the sim starts the hyperspace arrival sequence at the object's
    // position. The "type is hyperspace capable" gate is not hosted (no per-type flag here): every mobile type starts it.
    object("Cinematic_Hyperspace_In", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if ((host->ai_world && host->ai_world->goal_mode() == "GALACTIC") || (host->world != nullptr ? host->world->domain() : tactical::BattleDomain::space) != tactical::BattleDomain::space)
            return script_error_exit(context, "Cinematic_Hyperspace_In: this function may only be used in space mode.");
        if (arguments.size() < 2) return script_error_exit(context, "Cinematic_Hyperspace_In: invalid number of parameters.  Expected interger value for delay frames");
        if (!std::holds_alternative<LuaNumber>(arguments[1].data)) return script_error_exit(context, "Cinematic_Hyperspace_In: invalid type for parameter 1.  Expected number.");
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !(type->moves || type->locomotor))
            return script_error_exit(context, "Cinematic_Hyperspace_In: object " + (type != nullptr ? type->name : std::string("object")) + " can't move, so it certainly can't hyperspace.");
        context.issue_command(std::string(verb_hyperspace_in), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // Change_Owner(player) (debug build): exactly one argument (a script error otherwise), then a dead object warns and
    // answers nothing, then a non-player argument is a script error. A valid call queues one replay command for the next
    // tick and answers nothing; the same owner is a no-op in the sim. Planets (a faction change on the planetary
    // behaviour) are galactic and not hosted here.
    object("Change_Owner", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return script_error_exit(context, "Change_Owner: invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const Handle* player = as_handle(arguments[1], handle_player);
        if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max())
            return script_error_exit(context, "Change_Owner: invalid type for parameter 1.  Expected player.");
        context.issue_command(std::string(verb_change_owner),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // #7886: Object.Despawn() takes no arguments (a script error otherwise) and removes the object from the battle without any
    // death effect; the simulation state changes, so a valid call queues a replay command for the next tick and answers
    // nothing. A dead object answers nothing like its siblings. The effect on a carried or squadron object and on objects
    // that other scripts still hold is unverified (fidelity list).
    object("Despawn", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 0)
            return fail("Despawn: invalid number of parameters.  Expected 0, got " + std::to_string(count) + ".");
        const ViewUnit* unit = live_object(*host, arguments[0]);
        context.issue_command(std::string(verb_despawn),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0]});
        return none();
    });
    // TL-21: Stop() stops the object as the player's stop order does (its arguments are not read); the next tick's order.
    object("Stop", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        context.issue_command(std::string(verb_stop), {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0]});
        return none();
    });
    // TL-22: Hyperspace_Away([keep_link]) works in space only and takes at most one Boolean (a script error otherwise); an
    // object that cannot move is a script error. The object keeps its link to the galactic object it came from unless the flag
    // is false: a linked galactic object is lost with the battle, as if the object had been shot down, an unlinked one stays.
    // The object flies out and leaves the battle 90 frames later.
    object("Hyperspace_Away", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (host->setup.domain != tactical::BattleDomain::space) return script_error_exit(context, "Hyperspace_Away -- this function may only be used in space mode.");
        const std::size_t count = arguments.size() - 1;
        if (count > 1) return script_error_exit(context, "Hyperspace_Away -- invalid number of parameters.  Expected 0 or 1, got " + std::to_string(count) + ".");
        if (count == 1 && !std::holds_alternative<bool>(arguments[1].data))
            return fail("Hyperspace_Away -- invalid type for parameter 1.  Expected boolean.");
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !(type->moves || type->locomotor)) return script_error_exit(context, "Hyperspace_Away -- object can't move, so it certainly can't hyperspace.");
        const bool keep_link = count == 0 || std::get<bool>(arguments[1].data);
        context.issue_command(std::string(verb_despawn), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))),
            arguments[0], boolean(keep_link)});
        return none();
    });
    // TL-23: Force_Ability_Recharge(name[, seconds]) needs an object with abilities and a known ability name (script errors
    // otherwise); the seconds, when given, must be a number of at least zero. The next tick's recharge order.
    object("Force_Ability_Recharge", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count < 1 || count > 2)
            return script_error_exit(context, "Force_Ability_Recharge -- invalid number of parameters.  Expected 1 or 2, got " + std::to_string(count) + ".");
        const AiType* type = host->type(unit->type);
        if (type == nullptr || type->abilities.empty())
            return fail("Force_Ability_Recharge -- " + (type != nullptr ? type->name : std::string("object")) + " has no ability timer; cannot force it to recharging state.");
        const auto* name = as_text(arguments[1]);
        if (name == nullptr) return script_error_exit(context, "Force_Ability_Recharge -- invalid type for parameter 1.  Expected string.");
        const auto kind = script_ability_kind(*host, upper(*name));
        if (kind == tactical::AbilityKind::none) return script_error_exit(context, "Force_Ability_Recharge -- unknown ability " + *name + ".");
        std::int64_t frames = -1;
        if (count == 2) {
            const auto* seconds = std::get_if<LuaNumber>(&arguments[2].data);
            if (seconds == nullptr) return script_error_exit(context, "Force_Ability_Recharge -- invalid type for parameter 2.  Expected number.");
            const auto fixed = numeric::to_fixed(*seconds);
            if (!fixed || fixed.value().raw() < 0)
                return script_error_exit(context, "Force_Ability_Recharge -- invalid value for parameter 2.  Expected non-negative number");
            frames = tactical::truncated_frames(fixed.value(), std::numeric_limits<std::uint32_t>::max());
        }
        auto issuer = static_cast<tactical::PlayerId>(unit->owner);
        if (host->world != nullptr) {
            const auto players = host->world->players();
            if (std::none_of(players.begin(), players.end(), [&](const tactical::Player& entry) { return entry.player_id == issuer && entry.commandable(); })) {
                const auto commandable = std::find_if(players.begin(), players.end(), [](const tactical::Player& entry) { return entry.commandable(); });
                if (commandable == players.end()) return fail("Force_Ability_Recharge: tactical game has no command issuer");
                issuer = commandable->player_id;
            }
        }
        context.issue_command(std::string(verb_force_recharge), {number(LuaNumber(static_cast<std::int64_t>(issuer))), arguments[0],
            number(LuaNumber(static_cast<std::int64_t>(kind))), number(LuaNumber(frames))});
        return none();
    });
    // WSU-21: stock object scripts call Is_Selectable() with no arguments to ask whether the
    // object carries the SELECTABLE behaviour; a dead object answers nothing like its siblings.
    // Dynamic Set_Selectable overrides are not hosted (fidelity list).
    object("Is_Selectable", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const AiType* type = host->type(unit->type);
        return one(boolean(type != nullptr && type->selectable));
    });
    // TL-02 (debug build): Play_Animation(name, loop[, index]) validates its 2 or 3 arguments
    // (string, boolean, number) with a script error per mismatch, then only sets the object's
    // target animation: a presentation state with no simulation effect. The AI script host has
    // no animation state, so a valid call is a silent no-op that answers nothing; a dead object
    // answers nothing like its siblings. The animation name is not checked against the model
    // animation names (no verified name table; fidelity list).
    object("Play_Animation", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 2 && count != 3)
            return script_error_exit(context, "Play_Animation: invalid number of parameters.  Expected 2 or 3, got " + std::to_string(count) + ".");
        if (as_text(arguments[1]) == nullptr)
            return script_error_exit(context, "Play_Animation: invalid type for parameter 1.  Expected string.");
        if (!std::holds_alternative<bool>(arguments[2].data))
            return script_error_exit(context, "Play_Animation: invalid type for parameter 2.  Expected boolean.");
        if (count == 3 && !std::holds_alternative<LuaNumber>(arguments[3].data))
            return script_error_exit(context, "Play_Animation: invalid type for parameter 3.  Expected number.");
        return none();
    });
    // EX-53: the completed object's engine-enabled state, not its speed.
    object("Are_Engines_Online", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) {
            context.report(authoritative::codes::script_error, "Are_Engines_Online -- this object is already dead");
            return none();
        }
        return one(boolean(unit->engines_online));
    });
    object("Can_Move", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) {
            context.report(authoritative::codes::script_error, "Can_Move -- this object is already dead");
            return none();
        }
        if (host->ai_world && host->ai_world->goal_mode() != "SPACE") return fail("Can_Move requires the SPACE movement projection");
        return one(boolean(unit->can_move));
    });
    // EX-59 / WTA-21 / #3844: Set_Targeting_Priorities(set) names one targeting set. An unknown name is a script error. A
    // valid call queues one replay command for the next tick (the override is simulation state); the sim puts the set on the
    // object and, for a squadron, on each member, where it replaces the type's Targeting_Priority_Set in every later target
    // choice. It answers nothing; a dead object answers nothing after a script-error note like its siblings.
    object("Set_Targeting_Priorities", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) {
            context.report(authoritative::codes::script_error, "Set_Targeting_Priorities -- this object is already dead");
            return none();
        }
        const auto* name = arguments.size() == 2 ? as_text(arguments[1]) : nullptr;
        if (name == nullptr) return fail("Set_Targeting_Priorities expects one targeting set name");
        const auto found = host->setup.content.priority_sets.find(upper(*name));
        if (found == host->setup.content.priority_sets.end())
            return script_error_exit(context, "Set_Targeting_Priorities -- unknown targeting priority set " + *name);
        context.issue_command(std::string(verb_set_targeting_set),
            {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0],
                number(LuaNumber(static_cast<std::int64_t>(found->second)))});
        return none();
    });
    // SOS-19: the immutable container view holds actual live members, including
    // its leader. Inherited script names never supply an absent ability.
    object("Get_Contained_Object_Count", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        std::int64_t count = 0;
        for (const auto member : unit->members) if (host->view->find(member) != nullptr) ++count;
        return one(number(LuaNumber(count)));
    });
    object("Has_Active_Orders", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto target = unit->formation_target != 0 ? unit->formation_target : unit->attack_target;
        if (target != 0 && host->view->find(target) != nullptr) return one(boolean(true));
        // FH-23b: an escort or guard counts until it holds its station (the original's formation arrival).
        if (unit->container) {
            return one(boolean(unit->formation_moving || unit->escort_underway ||
                (unit->order == tactical::OrderKind::attack && host->view->find(unit->order_target) != nullptr)));
        }
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !type->locomotor) return one(boolean(false));
        return one(boolean(unit->moving || unit->formation_moving));
    });
    object("Is_Good_Against", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const ViewUnit* target = arguments.size() == 2 ? live_object(*host, arguments[1]) : nullptr;
        if (target == nullptr) return script_error_exit(context, "Is_Good_Against: target is already dead");
        const AiType* self = host->type(unit->type);
        const AiType* other = host->type(target->type);
        LuaNumber best(0);
        if (self != nullptr && other != nullptr) {
            for (int bit = 0; bit < 64; ++bit) {
                const std::uint64_t category = std::uint64_t{1} << bit;
                if ((other->category_bits & category) == 0) continue;
                const LuaNumber factor = average_contrast(*host, *self, category);
                if (best < factor) best = factor;
            }
        }
        return one(boolean(LuaNumber(1) < best));
    });
    object("Activate_Ability", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() < 2 || as_text(arguments[1]) == nullptr) return fail("Activate_Ability expects an ability name");
        if (request_ability(context, *host, *unit, upper(*as_text(arguments[1])), arguments.size() >= 3 ? &arguments[2] : nullptr))
            return one(boolean(true));
        return none();
    });
    object("Should_Switch_Weapons", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        // FH-25: a squad asks with its first member's type; fewer than two projectile types never switch, whatever the target.
        const ViewUnit* shooter = switch_member(*host, *unit);
        const AiType* type = shooter != nullptr ? host->type(shooter->type) : nullptr;
        if (type == nullptr || type->switch_projectiles.size() < 2) return one(boolean(false));
        if (arguments.size() != 2)
            return script_error_exit(context, "Should_Switch_Weapons -- invalid number of parameters. Expected 1.");
        if (as_handle(arguments[1], handle_game_object) == nullptr && as_handle(arguments[1], ai::handle_ai_target) == nullptr)
            return script_error_exit(context, "Should_Switch_Weapons -- invalid type for parameter 1. Expected game object or AI target.");
        const ViewUnit* target = destination_object(*host, arguments[1]);
        if (target == nullptr)
            return script_error_exit(context, "Should_Switch_Weapons -- the target is dead or is not a game object.");
        if ((target = switch_member(*host, *target)) == nullptr) return one(boolean(false));
        // WLAB-19: the projectile index in use. A squad object has its own, which SWAP_WEAPONS on the squad never changes.
        const auto index = [&](const ViewUnit& holder) -> std::size_t {
            const auto motion = host->world != nullptr ? host->world->land_ability_motion(holder.id) : std::nullopt;
            return motion && motion->projectile < type->switch_projectiles.size() ? motion->projectile : 0U;
        };
        const bool shield_up = LuaNumber(0) < shield_share(*host, context, *target);
        const AiType* target_type = host->type(target->type);
        const std::string armor = target_type == nullptr ? std::string{} : shield_up ? target_type->shield_armor_type : target_type->armor_type;
        return one(boolean(better_projectile(*host, *type, index(*unit), index(*shooter), armor, shield_up)));
    });
    // FH-26: the squads inside a land garrison host, the last boarded first (LC-98); empty for everything else.
    const auto garrisoned_units = [](const Host& scripts_host, const ViewUnit& unit) {
        std::vector<const ViewUnit*> rows;
        if (scripts_host.world == nullptr || scripts_host.setup.domain != tactical::BattleDomain::land) return rows;
        const auto holder = scripts_host.world->land_garrison_host(unit.id);
        for (const auto& passenger : scripts_host.view->passengers)
            if (passenger.garrisoned && passenger.carrier == holder) rows.push_back(&passenger);
        std::sort(rows.begin(), rows.end(), [](const ViewUnit* left, const ViewUnit* right) {
            return left->carried_order > right->carried_order; });
        return rows;
    };
    object("Get_Garrisoned_Units", [host, garrisoned_units](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        std::vector<Value> squads;
        for (const ViewUnit* row : garrisoned_units(*host, *unit)) squads.push_back(handle(handle_game_object, row->id));
        return one(Value{std::move(squads)});
    });
    // FH-26a: Can_Garrison(host) is the strict query, not the order's admission (LR8-18).
    object("Can_Garrison", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const ViewUnit* target = arguments.size() >= 2 ? destination_object(*host, arguments[1]) : nullptr;
        return one(boolean(target != nullptr && can_garrison(*host, *unit, *target)));
    });
    // LR8-27: whether the host type has any garrison bones; no question about its occupants or a target.
    object("Can_Garrison_Fire", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto holder = host->world != nullptr ? host->world->land_garrison_host(unit->id) : sim::invalid_entity_id;
        const ViewUnit* physical = holder != sim::invalid_entity_id ? host->view->find(holder) : nullptr;
        const auto* rule = physical != nullptr ? host->world->land_garrison_rule(physical->type) : nullptr;
        return one(boolean(rule != nullptr && !rule->bones.empty()));
    });
    // FH-26b: Garrison(host) issues the ordinary approach. It asks for a current ally, a host and matching categories, not
    // for a free slot (LR8-19: that is Can_Garrison's question, and the entry service's when the squad arrives).
    object("Garrison", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const ViewUnit* target = arguments.size() >= 2 ? destination_object(*host, arguments[1]) : nullptr;
        if (target == nullptr) return fail("Garrison: the host is not a live object");
        if (unit->carrier != 0 || !host->allied(unit->owner, target->owner)) return none();
        const auto holder = garrison_holder(*host, *unit, *target);
        if (holder == sim::invalid_entity_id) return none();
        context.issue_command(std::string(verb_garrison_enter), {number(LuaNumber(static_cast<std::int64_t>(unit->owner))),
            handle(handle_game_object, unit->id), handle(handle_game_object, holder)});
        new_orders(context, *unit);
        return none();
    });
    // FH-26c, LR8-24: both request the ordinary exit; the unload button's space check is not theirs.
    object("Leave_Garrison", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || !unit->garrisoned) return none();
        context.issue_command(std::string(verb_garrison_leave), {number(LuaNumber(static_cast<std::int64_t>(unit->owner))),
            handle(handle_game_object, unit->carrier), handle(handle_game_object, unit->id)});
        return none();
    });
    object("Eject_Garrison", [host, garrisoned_units](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto rows = garrisoned_units(*host, *unit);
        if (rows.empty()) return none();
        context.issue_command(std::string(verb_garrison_leave), {number(LuaNumber(static_cast<std::int64_t>(unit->owner))),
            handle(handle_game_object, rows.front()->carrier), boolean(true)});
        return none();
    });
    // Orders (FH-40): the next tick's replay commands.
    const auto move_like = [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto target = arguments.size() < 2 ? std::nullopt : unit_destination(*host, *unit, arguments[1], false, false);
        if (!target) return no_destination(*host, context, "Move_To", *unit, arguments);
        auto block = next_order_block(context);
        issue_move(context, *unit, target->position);
        new_orders(context, *unit);
        return one(std::move(block));
    };
    object("Move_To", move_like);
    // TL-28: a block the engine has not taken yet (its order was given in this service) is not finished; one it no longer
    // holds is. Result is the object that got the order.
    for (const std::string_view name : {"IsFinished", "Result"}) {
        const bool finished_only = name == "IsFinished";
        auto added = scripts.register_method(handle_order_block, name,
            [host, finished_only](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
                const auto* block = as_handle(arguments[0], handle_order_block);
                if (block == nullptr) return fail("expects an order block");
                const auto found = host->order_blocks.find(block->id);
                if (!finished_only)
                    return found == host->order_blocks.end() ? none() : one(handle(handle_game_object, found->second.object));
                if (found != host->order_blocks.end()) return one(boolean(found->second.ended != 0));
                const auto staged = context.staged_commands();
                return one(boolean(std::none_of(staged.rbegin(), staged.rend(), [&](const auto& command) {
                    return ai::block_id(command.issuer, command.sequence) == block->id;
                })));
            });
        if (!added) errors.push_back(added.error());
    }
    // MV-50: an object without a locomotor answers nothing, before the argument checks (debug build).
    object("Suspend_Locomotor", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !(type->moves || type->locomotor)) return none();
        if (arguments.size() != 2 || !std::holds_alternative<bool>(arguments[1].data))
            return fail("Suspend_Locomotor expects one boolean");
        context.issue_command(std::string(verb_suspend_locomotor),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });
    // MV-20: face orders use the same ordered and replayed movement path as player face orders.
    object("Turn_To_Face", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() < 2) return fail("Turn_To_Face expects a target");
        const auto target = position_of(*host, arguments[1]);
        if (!target) return fail("Turn_To_Face cannot deduce a position");
        auto block = next_order_block(context);
        context.issue_command(std::string(verb_face),
            {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0],
             number(numeric::from_fixed(target->x)), number(numeric::from_fixed(target->y)), number(numeric::from_fixed(target->z))});
        new_orders(context, *unit);
        return one(std::move(block));
    });
    // FH-40, space-orders OR-12 and OR-14: an attack-move or guard of a live object keeps the
    // object as its target; any other position is an attack-move or guard of that point.
    const auto ordered = [host](std::string_view verb, std::string_view name) {
        return [host, verb, name](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const ViewUnit* unit = live_object(*host, arguments[0]);
            if (unit == nullptr) return none();
            auto target = arguments.size() < 2 ? std::nullopt : unit_destination(*host, *unit, arguments[1], true, verb == verb_guard);
            if (!target) return no_destination(*host, context, name, *unit, arguments);
            ValueList command;
            command.push_back(number(LuaNumber(static_cast<std::int64_t>(unit->owner))));
            command.push_back(handle(handle_game_object, unit->id));
            // FH-41 (debug build: only an enemy destination object is the formation's attack target): an attack-move
            // that names a friendly or neutral object has nothing to attack, so it is a move to the object.
            if (verb == verb_attack_move && target->object != 0) {
                if (const ViewUnit* named = host->view->find(target->object);
                    named != nullptr && !host->enemy(unit->owner, named->owner)) {
                    target->object = 0;
                }
            }
            if (target->object != 0) {
                command.push_back(handle(handle_game_object, target->object));
            } else {
                command.push_back(number(numeric::from_fixed(target->position.x)));
                command.push_back(number(numeric::from_fixed(target->position.y)));
                command.push_back(number(numeric::from_fixed(target->position.z)));
            }
            auto block = next_order_block(context);
            context.issue_command(std::string(verb), std::move(command));
            new_orders(context, *unit);
            return one(std::move(block));
        };
    };
    object("Attack_Move", ordered(verb_attack_move, "Attack_Move"));
    object("Guard_Target", ordered(verb_guard, "Guard_Target"));
    object("Attack_Target", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const ViewUnit* target = arguments.size() >= 2 ? destination_object(*host, arguments[1]) : nullptr;
        if (target == nullptr) return fail("Attack_Target: the target is not a live object");
        ValueList command;
        command.push_back(number(LuaNumber(static_cast<std::int64_t>(unit->owner))));
        command.push_back(handle(handle_game_object, unit->id));
        command.push_back(handle(handle_game_object, target->id));
        auto block = next_order_block(context);
        context.issue_command(std::string(verb_attack), std::move(command));
        // EX-31: attack admission refuses a target that is no enemy (WHZ-51), and an object that cannot move keeps its blocks.
        const AiType* type = host->type(unit->type);
        if (type != nullptr && type->locomotor && target->owner != 0 && host->enemy(unit->owner, target->owner)) new_orders(context, *unit);
        return one(std::move(block));
    });
    // #449 plan needs. GameObject.Get_Shield: the shield fraction (0 without shields).
    // TL-09: after this instance's own Take_Damage on the object in the same service, the shield it left (as Get_Hull).
    object("Get_Shield", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        return one(number(shield_share(*host, context, *unit)));
    });
    // FH-24 (#76): the ability calls read the snapshot's ability status (AB-44); a cut ability
    // (an unsupported kind) exists but is never ready or active.
    const auto ability_query = [host](std::string name, int field) {
        return [host, name = std::move(name), field](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const ViewUnit* unit = live_object(*host, arguments[0]);
            if (unit == nullptr) return none();
            if (arguments.size() < 2 || as_text(arguments[1]) == nullptr) return fail(name + " expects an ability name");
            const std::string ability = upper(*as_text(arguments[1]));
            const auto kind = unit_ability_kind(*host, *unit, ability);
            if (kind == tactical::AbilityKind::none) {
                const bool has = authored_ability(*host, *unit, ability);
                if (has && field != 0) {
                    context.report(authoritative::codes::unsupported_api, name + "(" + ability + ") returned false: the ability is cut (#76)");
                }
                return one(boolean(field == 0 && has));
            }
            const auto view = ability_view(*host, *unit, kind);
            const bool values[] = {view.has, view.has && view.ready, view.has && view.active, view.has && view.autofire};
            return one(boolean(values[field]));
        };
    };
    object("Has_Ability", ability_query("Has_Ability", 0));
    object("Is_Ability_Ready", ability_query("Is_Ability_Ready", 1));
    object("Is_Ability_Active", ability_query("Is_Ability_Active", 2));
    object("Is_Ability_Autofire", ability_query("Is_Ability_Autofire", 3));
    // FH-24a: asked of the victim, whoever the source is. Only these two abilities have an effect that can be asked for; every
    // other name, a valid ability included, is a script error. The object itself is read, never a squadron's members.
    object("Is_Under_Effects_Of_Ability", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() != 2)
            return script_error_exit(context, "Is_Under_Effects_Of_Ability -- invalid number of parameters. Expected 1.");
        const std::string* name = as_text(arguments[1]);
        if (name == nullptr)
            return script_error_exit(context, "Is_Under_Effects_Of_Ability -- invalid type for parameter 1. Expected string.");
        const auto ability = upper(*name);
        if (ability == "TRACTOR_BEAM") return one(boolean(unit->in_tractor_beam)); // WHE-27
        if (ability == "ION_CANNON_SHOT") return one(boolean(unit->ion_stunned)); // IS-03
        return script_error_exit(context, "Is_Under_Effects_Of_Ability -- no effect can be asked for ability " + *name + ".");
    });
    // FH-23a: the same target Get_Attack_Target answers, so a squadron reports its team's target.
    object("Has_Attack_Target", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto target = unit->formation_target != 0 ? unit->formation_target : unit->attack_target;
        return one(boolean(target != 0 && host->view->find(target) != nullptr));
    });
    object("Divert", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || arguments.size() < 2) return none();
        const auto target = position_of(*host, arguments[1]);
        if (!target) return one(boolean(false));
        issue_move(context, *unit, *target);
        return one(boolean(true));
    });
    // Diversions and weather are not simulated in M2 (fidelity list): nothing is in a field.
    for (const char* name : {"Is_On_Diversion", "Is_In_Asteroid_Field", "Is_In_Ion_Storm", "Is_In_Nebula"}) {
        object(name, [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
            if (live_object(*host, arguments[0]) == nullptr) return none();
            return one(boolean(false));
        });
    }
    object("Event_Object_In_Range", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        if (arguments.size() < 3 || std::get_if<LuaNumber>(&arguments[2].data) == nullptr)
            return fail("Event_Object_In_Range expects a function and numeric range");
        authoritative::ProximityQuery query;
        query.object = *as_handle(arguments[0], handle_game_object);
        query.extent = ai::to_single(*std::get_if<LuaNumber>(&arguments[2].data));
        for (std::size_t index = 3; index < std::min(arguments.size(), std::size_t{5}); ++index) {
            if (!query.player) if (const auto* player = as_handle(arguments[index], handle_player)) query.player = *player;
            if (!query.type) if (const auto* type = as_handle(arguments[index], handle_type)) query.type = *type;
        }
        const auto registered = context.register_proximity(std::move(query));
        if (!registered) return core::Result<ValueList>::failure(registered.error());
        return one(boolean(true));
    });
    object("Cancel_Event_Object_In_Range", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        const auto cancelled = context.cancel_proximity(*as_handle(arguments[0], handle_game_object));
        if (!cancelled) return core::Result<ValueList>::failure(cancelled.error());
        return none();
    });
    object("Service_Wrapper", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* object = as_handle(arguments[0], handle_game_object);
        if (object == nullptr) return none();
        // L-33 project policy: stable entity order over the immutable completed
        // world view. FC-58/UFS-27 names its post-movement sampling seam.
        const auto serviced = context.service_proximities(*object, [host](const authoritative::ProximityQuery& query) {
            std::vector<Handle> out;
            const auto* origin = host->view->find(query.object.id);
            if (origin == nullptr) return out;
            const std::array center_axes{numeric::from_fixed(origin->position.x), numeric::from_fixed(origin->position.y),
                numeric::from_fixed(origin->position.z)};
            const auto inside = [&](const ViewUnit& unit, const AiType* type) {
                auto low = unit.position;
                auto high = unit.position;
                if (unit.proximity_bounds) {
                    low = (*unit.proximity_bounds)[0];
                    high = (*unit.proximity_bounds)[1];
                } else if (type != nullptr && type->proximity_bounds) {
                    const auto matrix = math::to_matrix(unit.rotation, unit.position);
                    if (!matrix) return false;
                    bool first = true;
                    for (unsigned corner = 0; corner < 8; ++corner) {
                        const auto& bounds = *type->proximity_bounds;
                        const auto point = math::transform_point(matrix.value(), {bounds[corner & 1U].x,
                            bounds[(corner >> 1U) & 1U].y, bounds[(corner >> 2U) & 1U].z});
                        if (!point) continue;
                        if (first) { low = high = point.value(); first = false; }
                        else {
                            low = {std::min(low.x, point.value().x), std::min(low.y, point.value().y), std::min(low.z, point.value().z)};
                            high = {std::max(high.x, point.value().x), std::max(high.y, point.value().y), std::max(high.z, point.value().z)};
                        }
                    }
                }
                const std::array low_axes{numeric::from_fixed(low.x), numeric::from_fixed(low.y), numeric::from_fixed(low.z)};
                const std::array high_axes{numeric::from_fixed(high.x), numeric::from_fixed(high.y), numeric::from_fixed(high.z)};
                bool hit = true;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto middle = center_axes[axis];
                    hit = hit && low_axes[axis] <= middle + query.extent && high_axes[axis] >= middle - query.extent;
                }
                return hit;
            };
            const auto type_passes = [&](const ViewUnit& unit) { return !query.type || unit.type == query.type->id; };
            // L-32b: a transport's own carried objects, last taken in first (a company's members are not its carried objects).
            std::map<sim::EntityId, std::vector<const ViewUnit*>> carried;
            for (const auto& passenger : host->view->passengers)
                if (passenger.company == 0) carried[passenger.carrier].push_back(&passenger);
            for (auto& entry : carried)
                std::sort(entry.second.begin(), entry.second.end(), [](const ViewUnit* left, const ViewUnit* right) {
                    // FH-26: a garrisoned squad and its members are numbered apart, so equal numbers fall back to the id.
                    return left->carried_order != right->carried_order ? left->carried_order > right->carried_order : left->id < right->id; });
            // L-33 project policy: stable entity order over the immutable completed world view, battle objects and carried
            // objects together (L-32a: a carried object is collected on its own where it is held). FC-58/UFS-27 names its
            // post-movement sampling seam.
            std::vector<const ViewUnit*> rows;
            rows.reserve(host->view->units.size() + host->view->passengers.size());
            for (const auto& unit : host->view->units) rows.push_back(&unit);
            for (const auto& passenger : host->view->passengers) rows.push_back(&passenger);
            std::stable_sort(rows.begin(), rows.end(), [](const ViewUnit* left, const ViewUnit* right) { return left->id < right->id; });
            for (const auto* row : rows) {
                const auto& unit = *row;
                if (unit.id == origin->id) continue;
                const auto* type = host->type(unit.type);
                if (type != nullptr && (type->decoration || !type->proximity_candidate)) continue;
                if (query.player && !host->allied(unit.owner, static_cast<tactical::PlayerId>(query.player->id))) continue;
                if (!inside(unit, type)) continue;
                // L-32b: the player filter is the transport's alone; the type filter applies to each carried object.
                if (unit.carrier == 0)
                    if (const auto found = carried.find(unit.id); found != carried.end())
                        for (const auto* passenger : found->second)
                            if (type_passes(*passenger)) out.push_back({handle_game_object, passenger->id});
                if (type_passes(unit)) out.push_back({handle_game_object, unit.id});
            }
            return out;
        });
        if (!serviced) return core::Result<ValueList>::failure(serviced.error());
        return none();
    });
    // WTA-24, L-57: Lock_Current_Orders() holds the unit's current movement: the free store and the plans do not take the unit
    // back until the movement ends. Only an AI player's mobile object takes it (any other draws a script error) and a second
    // lock only warns. The lock itself lands in the ordered commit, in order with the unit's own move.
    object("Lock_Current_Orders", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (host->engine == nullptr) {
            context.report(authoritative::codes::unsupported_api, "Lock_Current_Orders skipped: this host runs no AI player");
            return none();
        }
        switch (host->engine->order_lock_check(unit->id)) {
        case ai::OrderLockCheck::ok: break;
        case ai::OrderLockCheck::dead: return none();
        case ai::OrderLockCheck::not_ai:
            return script_error_exit(context, "Lock_Current_Orders -- only an AI player's objects can lock their orders.");
        case ai::OrderLockCheck::immobile:
            return script_error_exit(context, "Lock_Current_Orders -- this object cannot move, so it has no orders to lock.");
        case ai::OrderLockCheck::already_locked:
            context.report(authoritative::codes::script_warning, "Lock_Current_Orders -- the object's orders are already locked.");
            return none();
        }
        context.issue_command(std::string(ai::verb_ai), {Value::text("lock_orders"), arguments[0]});
        return none();
    });
    // WTA-34: a team answers for its leader. Get_Current_Projectile_Type is the object weapon's
    // projectile (index 0 of Projectile_Types, the only one the tables keep); a unit without an
    // object weapon has no current projectile and answers nil.
    // Get_All_Projectile_Types lists the projectile of every standing hardpoint in HardPoints order,
    // then the object weapon's.
    object("Get_Current_Projectile_Type", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || (unit = projectile_leader(*host, *unit)) == nullptr) return none();
        const AiType* type = host->type(unit->type);
        if (type == nullptr || type->object_projectile == 0) return none();
        return one(handle(handle_type, type->object_projectile));
    });
    object("Get_All_Projectile_Types", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || projectile_leader(*host, *unit) == nullptr) return none();
        std::vector<Value> list;
        for (const auto projectile : projectile_types_of(*host, *unit)) list.push_back(handle(handle_type, projectile));
        return one(Value{std::move(list)});
    });
    // DT-04, WTA-32: the unit's remaining health (its destroyable hardpoints', else its hull, plus
    // its shield) over its rate of damage taken; 10^18 at a zero rate or without damage tracking.
    // A team: its tracked members' summed hull over their summed rate.
    object("Get_Time_Till_Dead", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (unit->is_team()) {
            const auto [health, rate] = team_damage(team_members(*host, *unit));
            math::Fixed time;
            if (rate.raw() <= 0 || !math::try_divide(health, rate, time))
                return one(number(LuaNumber(std::int64_t{1000000000000000000})));
            return one(number(numeric::from_fixed(time)));
        }
        if (!unit->time_till_dead) return one(number(LuaNumber(std::int64_t{1000000000000000000})));
        return one(number(numeric::from_fixed(*unit->time_till_dead)));
    });
    // DT-04, WTA-30: the hull and shield taken in the last 30-frame window, per second (a team: its tracked members' sum).
    object("Get_Rate_Of_Damage_Taken", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (unit->is_team()) return one(number(numeric::from_fixed(team_damage(team_members(*host, *unit)).second)));
        return one(number(numeric::from_fixed(unit->damage_rate)));
    });
    // WSW-37/40: the Empire online handler retries its attached planetary source here.
    object("Fire_Special_Weapon", [host](
                                      BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() != 3) return fail("Fire_Special_Weapon expects an object target and a player");
        const ViewUnit* target = destination_object(*host, arguments[1]);
        const Handle* player = as_handle(arguments[2], handle_player);
        if (player == nullptr || player->id > std::numeric_limits<tactical::PlayerId>::max() ||
            host->view->player(static_cast<tactical::PlayerId>(player->id)) == nullptr)
            return fail("Fire_Special_Weapon: expected a player");
        if (as_handle(arguments[1], handle_game_object) == nullptr && as_handle(arguments[1], ai::handle_ai_target) == nullptr)
            return fail("Fire_Special_Weapon: expected an object or AI target");
        if (target == nullptr) return none();
        if (unit->planetary_weapon) {
            const auto issuer = static_cast<tactical::PlayerId>(player->id);
            if (!planetary_fire_ready(*host, *unit, *target, issuer)) return none();
            issue_special_fire(context, *unit, *target, issuer, tactical::SpecialFireAdmission::ai_object);
            return one(handle(handle_game_object, unit->id));
        }
        const AiType* type = unit != nullptr ? host->type(unit->type) : nullptr;
        if (type != nullptr && type->star_base) {
            if (!host->snapshot) return none();
            const auto instances = host->snapshot->instances();
            const auto source = std::lower_bound(instances.begin(), instances.end(), unit->id,
                [](const auto& instance, sim::EntityId id) { return instance.entity_id < id; });
            if (source == instances.end() || source->entity_id != unit->id || source->manual_weapons.empty()) {
                // WSW-40: a station lacking the authored gun warns without staging an order.
                context.report(authoritative::codes::unsupported_api, "Station has no manual special gun");
                return none();
            }
            const auto issuer = static_cast<tactical::PlayerId>(player->id);
            const auto* permission = host->economy(issuer);
            if (permission == nullptr || !permission->special_weapons_enabled || !host->snapshot) return none();
            // WSW-40: frozen gun readiness/admission, independent of the human player clock.
            const auto admitted = tactical::manual_special_fire_admission(*host->snapshot, unit->id, target->id, true,
                host->world ? &host->world->combat() : nullptr);
            if (!admitted) return core::Result<ValueList>::failure(admitted.error());
            if (!admitted.value()) return none();
            issue_special_fire(context, *unit, *target, issuer, tactical::SpecialFireAdmission::ai_object);
            return one(handle(handle_game_object, unit->id));
        }
        return none();
    });
    // legacy #1713 (TSW-07): the readiness is the object's phase ready; it does not look at the gate or the owner. An
    // object whose type lacks the behaviour is a script error; an inert behaviour (a battle without the setup) is
    // never ready.
    object("Is_Tactical_Superweapon_Ready", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (!unit->tsw) return fail("Is_Tactical_Superweapon_Ready: not a tactical superweapon");
        return one(boolean(unit->tsw->active && unit->tsw->phase == tactical::TswPhase::ready));
    });
    // legacy #1713 (TSW-07): the power-up request. Accepted (true) when the object is ready and the gate is open: the
    // shared switch command is staged with the AI admission and the sequence starts at the next tick boundary, where
    // the command validator checks the same facts again. False when not ready, the gate is shut, or this instance
    // already asked for this object in this tick.
    object("Fire_Tactical_Superweapon", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (!unit->tsw) return fail("Fire_Tactical_Superweapon: not a tactical superweapon");
        if (!unit->tsw->active || unit->tsw->phase != tactical::TswPhase::ready || !unit->tsw->gate_open)
            return one(boolean(false));
        if (!host->stage_tsw_once(context.instance(), context.tick(), unit->id)) return one(boolean(false));
        issue_tsw_request(context, *unit, tactical::TswStage::start_power_up);
        return one(boolean(true));
    });
    // WBP-42. The pads are completed-world state: in an object script's turn the thread suspends and the read runs in the
    // turn's serial round, like EvaluatePerception (SOS-48); a call that cannot be suspended keeps the tripwire.
    object("Get_Build_Pad_Contents", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (host->in_object_turn && !host->object_turn_serial_round) {
            if (!context.serial_continuation_eligible())
                return fail_turn_read("object turn dynamic-read tripwire: Get_Build_Pad_Contents (not at a suspendable call)");
            context.request_serial();
            return none();
        }
        const auto* unit = live_object(*host, arguments[0]);
        if (unit == nullptr || host->world == nullptr) return none();
        const auto pad = host->world->pads().find(unit->id);
        if (pad == host->world->pads().end()) return none();
        const auto child = pad->second.constructed != 0 ? pad->second.constructed : pad->second.under_construction;
        return child != 0 ? one(handle(handle_game_object, child)) : none();
    });
    // EXP-E01 GameObject.Build(type[, check]): the object form of Build, on a build pad. One or two
    // arguments; the type is a name or a type handle, the optional Boolean adds the owner's faction-menu
    // and allow-construction checks (refusal answers false). The receiver needs build-pad behaviour and
    // neither an under-construction nor a completed child. It starts construction for the receiver's
    // owner, human or AI, with the local-debit and start-feedback flags false (WBP-09): no debit here. The mod's own
    // money adjustment (Give_Money after Build) and the TaskForce reservation (WBP-47/48) are the only
    // charges. Checks use the completed view; duplicate same-barrier starts answer true and are dropped
    // in ordered command resolution. A malformed call or an occupied or cooling pad reports an error and nil.
    // In an object script's turn (#12263) the call waits for the turn's serial round, as Get_Build_Pad_Contents does, and
    // checks the completed view there; a call that cannot be suspended keeps the tripwire.
    object("Build", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (host->in_object_turn && !host->object_turn_serial_round) {
            if (!context.serial_continuation_eligible())
                return fail_turn_read("object turn dynamic-read tripwire: Build (not at a suspendable call)");
            context.request_serial();
            return none();
        }
        std::optional<CompletedScope> scope;
        if (host->object_turn_serial_round) {
            if (!host->completed_view) return fail_turn_read("object turn dynamic-read tripwire: Build has no completed view");
            scope.emplace(*host);
        }
        const auto refuse = [&](const std::string& message) -> core::Result<ValueList> {
            context.report(authoritative::codes::script_error, "GameObject.Build -- " + message);
            return none();
        };
        if (arguments.size() < 2 || arguments.size() > 3) return refuse("invalid number of parameters. Expected 1 or 2");
        const ViewUnit* pad = live_object(*host, arguments[0]);
        if (pad == nullptr) return refuse("the receiver is not a live object");
        const AiType* type = nullptr;
        if (const std::string* name = as_text(arguments[1])) {
            const auto found = host->types_by_name.find(upper(*name));
            if (found != host->types_by_name.end()) type = found->second;
        } else if (const Handle* typed = as_handle(arguments[1], handle_type)) {
            type = host->type(static_cast<tactical::TypeId>(typed->id));
        }
        if (type == nullptr) return refuse("parameter 1 is not a valid game object type");
        bool checked = false;
        if (arguments.size() == 3) {
            const bool* flag = std::get_if<bool>(&arguments[2].data);
            if (flag == nullptr) return refuse("parameter 2 is not a boolean");
            checked = *flag;
        }
        if (!host->ai_world || !host->view) return refuse("no tactical world is hosted");
        const auto& world = *host->ai_world;
        const auto* profile = world.economy().pads.point(pad->type);
        if (profile == nullptr || !profile->build_pad) return refuse("the receiver has no build behavior");
        const auto state = world.pads().find(pad->id);
        if (state == world.pads().end()) return refuse("the receiver has no build-pad state");
        if (state->second.under_construction != 0 || state->second.constructed != 0)
            return refuse("the pad already holds, or has just been given, an under-construction or completed structure");
        const tactical::PlayerId owner = pad->owner;
        const auto* option = world.build_option(owner, pad->id, type->type_id);
        if (checked) {
            // The wrapper's refusal is an answer, not an error.
            if (option == nullptr || !option->available || !world.construction_allowed(owner, pad->id)) return one(boolean(false));
        }
        // The completed-view acceptance matches the pad order's checks in the simulation
        // (menu entry and availability even for the unchecked form, under-construction behavior, the roster
        // gate, the cooldown, the owner's fog). Anything the order would reject is an error and nil here.
        if (option == nullptr || !option->available) return refuse("the type is not available on the owner's faction menu");
        if (world.economy().pads.child(type->type_id) == nullptr) return refuse("the type has no under-construction behavior");
        if (world.economy().disabled_types.contains(type->type_id)) return refuse("the type is disabled in this match");
        if (host->view->tick < state->second.cooldown_until) return refuse("the pad is not ready for new construction");
        if (object_fogged(*host->view, *pad, owner, never_fogged(host->type(pad->type)))) return refuse("the pad is not revealed to its owner");
        const auto account = world.economy().player_at(owner, host->view->tick);
        if (!account) return refuse("the pad's owner has no account in this battle");
        ValueList order{number(LuaNumber(static_cast<std::int64_t>(owner))), arguments[0], handle(handle_type, type->type_id)};
        if (!account->ai || !host->ai(owner)) order.push_back(boolean(true)); // the unpaid start of a pad no AI runs
        context.issue_command(std::string(verb_pad_build), std::move(order));
        return one(boolean(true));
    });
    // SOS-16, WSD-10: a squadron craft's parent is its live team container; any
    // other space object has none (debug build: the parent-container query).
    object("Get_Parent_Object", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit != nullptr && unit->carrier != 0 && unit_by_id(*host, unit->carrier) != nullptr)
            return one(handle(handle_game_object, unit->carrier)); // a passenger's parent is its transport
        if (unit == nullptr || !unit->craft || unit_by_id(*host, unit->squadron) == nullptr) return none();
        return one(handle(handle_game_object, unit->squadron));
    });
    // Type.Get_Combat_Rating is the type method below, not this object namesake.
    object("Get_Combat_Rating", missing("GameObject.Get_Combat_Rating"));

    // TL-24: player.Make_Ally(other) / Make_Enemy(other) take exactly one player (script errors otherwise) and set this player's
    // stance toward the other; the next tick's stance order, issued by a commandable player.
    const auto stance = [host](bool ally) {
        return [host, ally](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const std::string name = ally ? "Make_Ally" : "Make_Enemy";
            if (arguments.size() != 2)
                return fail("Player." + name + " -- invalid number of parameters.  Expected 1, got " + std::to_string(arguments.size() - 1) + ".");
            const Handle* other = as_handle(arguments[1], handle_player);
            if (other == nullptr) return fail("Player." + name + " -- invalid type for parameter 1.  Expected player.");
            if (host->world == nullptr) return fail("Player." + name + " -- no tactical game");
            const auto players = host->world->players();
            const auto commandable = std::find_if(players.begin(), players.end(), [](const tactical::Player& entry) { return entry.commandable(); });
            if (commandable == players.end()) return fail("Player." + name + " -- tactical game has no command issuer");
            context.issue_command(std::string(verb_stance),
                {number(LuaNumber(static_cast<std::int64_t>(commandable->player_id))), arguments[0], arguments[1], boolean(ally)});
            return none();
        };
    };
    player("Make_Ally", stance(true));
    player("Make_Enemy", stance(false));
    player("Get_ID", [](BindingContext&, const ValueList& arguments) {
        return one(number(LuaNumber(static_cast<std::int64_t>(std::get<Handle>(arguments[0].data).id))));
    });
    // GOL-15: the data Lua TestValid calls it before a script uses the player it looked up. A player of the battle is valid, and
    // so is a campaign player that holds no side in it (SSU-11).
    player("Is_Valid", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto id = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const auto& campaign = host->setup.campaign_players;
        return one(boolean(host->players.contains(id)
            || std::any_of(campaign.begin(), campaign.end(), [&](const auto& entry) { return entry.player == id; })));
    });
    // RGC-126: the stored player name is a string, including when it is empty.
    player("Get_Name", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto found = host->players.find(static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id));
        if (found == host->players.end()) return none();
        return one(Value::text(found->second->name));
    });
    player("Get_Faction_Name", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto found = host->players.find(static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id));
        if (found == host->players.end()) return none();
        return one(Value::text(upper(found->second->faction))); // GA-10
    });
    // RGC-210: Player.Get_Team answers the player's team number, or -1 for a player the match does not know
    // (debug build: the player wrapper returns the player's team, and -1 without a player). Allies share it (Is_Ally).
    player("Get_Team", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewPlayer* found = host->view->player(static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id));
        return one(number(LuaNumber(found == nullptr ? std::int64_t{-1} : static_cast<std::int64_t>(found->team))));
    });
    // FH-21 Get_Space_Station: the first star base of an allied player.
    player("Get_Space_Station", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        for (const ViewPlayer& entry : host->view->players) {
            if (!host->allied(entry.id, self)) continue;
            for (const ViewUnit& unit : host->view->units) {
                const AiType* type = host->type(unit.type);
                if (unit.owner == entry.id && type != nullptr && type->star_base) return one(handle(handle_game_object, unit.id));
            }
        }
        return none();
    });
    // WTA-47: the AI player's level; a player that is not a lobby AI answers Normal.
    player("Get_Difficulty", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const auto found = host->players.find(self);
        const auto level = found == host->players.end() ? sim::tactical::AiLevel::normal : found->second->difficulty;
        return one(Value::text(std::string(sim::tactical::to_string(level))));
    });
    player("Is_Human", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const auto found = host->players.find(self);
        // WGS-P10: on the galaxy a faction a person took over is human while a person controls it.
        if (const auto human = found != host->players.end() && host->ai_world ? host->ai_world->human_controls(self) : std::nullopt)
            return one(boolean(*human));
        return one(boolean(found != host->players.end() && !host->ai(self) && !found->second->neutral));
    });
    // OPC-C1 (#8641): Is_Neutral() answers the player's faction neutral flag (FH-20; the same flag Is_Human and Is_Enemy read). A
    // player the battle does not know answers false, as Is_Human does.
    player("Is_Neutral", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        return one(boolean(host->neutral(static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id))));
    });
    player("Is_Ally", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const Handle* other = arguments.size() == 2 ? as_handle(arguments[1], handle_player) : nullptr;
        if (other == nullptr) {
            context.report(authoritative::codes::script_error, "Is_Ally expects one player");
            return one(boolean(false));
        }
        return one(boolean(host->allied(self, static_cast<tactical::PlayerId>(other->id))));
    });
    player("Is_Enemy", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        const Handle* other = arguments.size() > 1 ? as_handle(arguments[1], handle_player) : nullptr;
        if (other == nullptr) return fail("Is_Enemy expects a player");
        const auto id = static_cast<tactical::PlayerId>(other->id);
        return one(boolean(host->enemy(self, id)));
    });
    player("Get_Enemy", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto self = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        for (const AiPlayer& other : host->setup.players) {
            if (host->enemy(self, other.player)) return one(handle(handle_player, other.player));
        }
        return none();
    });
    player("Get_Credits", [host](BindingContext& context, const ValueList& arguments) {
        if (host->in_object_turn) {
            // SOS-T1: only this getter admits the immutable staged wallet; other economy reads stay guarded.
            const auto player = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
            const auto* row = host->view->player(player);
            return one(number(numeric::from_fixed(row != nullptr ? row->turn_credits.value_or(math::Fixed{}) : math::Fixed{})));
        }
        auto immediate = galactic_immediate_query(context, *host, "galactic.credits", {arguments[0]});
        if (!immediate || !immediate.value().empty()) return immediate;
        return one(number(numeric::from_fixed(host->credits(
            static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id)))));
    });
    player("Get_Tech_Level", [host](BindingContext&, const ValueList& arguments) {
        const auto id = static_cast<tactical::PlayerId>(std::get<Handle>(arguments[0].data).id);
        if (host->in_object_turn) {
            // SOS-T1, FD-87: the tick-start level. Build queues complete later in the frame, so it is the live value unless a
            // tech source was lost earlier in the same object pass (unverified).
            const ViewPlayer* row = nullptr;
            for (const auto& player : host->view->players) if (player.id == id) row = &player;
            return one(number(LuaNumber(static_cast<std::int64_t>(row != nullptr ? row->turn_tech_level : 0U))));
        }
        const auto* account = host->economy(id);
        return one(number(LuaNumber(account != nullptr ? account->tech_level : 0)));
    });
    player("Give_Money", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2 || std::get_if<LuaNumber>(&arguments[1].data) == nullptr) return fail("Give_Money expects a credit amount");
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC")
            return context.apply_immediate("galactic.give_money", arguments);
        const auto amount = numeric::to_fixed(std::get<LuaNumber>(arguments[1].data));
        if (!amount) return fail("Give_Money expects a credit amount in range");
        const auto player = std::get<Handle>(arguments[0].data).id;
        if (amount.value().raw() < 0) {
            // WGA-100: a negative amount is a debit with no affordability test, floored at zero credits.
            // Ordered command resolution clamps this request against earlier barrier wallet changes; an object
            // turn's request instead becomes a seam use of the same tick (SOS-T1).
            context.issue_command(std::string(pending_debit), {number(LuaNumber(static_cast<std::int64_t>(player))),
                handle(handle_game_object, 0), arguments[1]});
            return none();
        }
        // WGA-100 (#10144): any number is accepted; zero changes no balance.
        if (amount.value().raw() == 0) return none();
        context.issue_command(std::string(host->in_object_turn ? turn_grant : verb_credit_grant), {number(LuaNumber(static_cast<std::int64_t>(player))),
            handle(handle_game_object, 0), arguments[1]});
        return none();
    });
    // GOL-15: the data Lua TestValid calls the wrapper's Is_Valid. The stock damage response tests the attacker's projectile
    // type with it (PGEvents.lua), and some mods' library copies of SpawnList test each type before they spawn it.
    type("Is_Valid", [](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        return one(Value{std::get<Handle>(arguments[0].data).id != 0});
    });
    type("Get_Name", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (found == nullptr) return none();
        return one(Value::text(found->name));
    });
    type("Get_Base_Level", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        // SSU-01: authored unsigned Base_Level; the method ignores extra arguments.
        const auto* found = host->type(std::get<Handle>(arguments[0].data).id);
        return found == nullptr ? none() : one(number(LuaNumber(static_cast<std::int64_t>(found->base_level))));
    });
    type("Get_Tech_Level", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        // GA-20: the authored Tech_Level (0 without the tag), signed as the galactic hosts answer it; no parameter is checked.
        // A battle's setup holds the level of every registered type: a projectile or a map prop has no AiType row.
        const auto id = std::get<Handle>(arguments[0].data).id;
        if (const auto& levels = host->setup.content.catalog_tech_levels) {
            const auto level = std::lower_bound(levels->begin(), levels->end(), id,
                [](const auto& entry, const tactical::TypeId wanted) { return entry.first < wanted; });
            if (level != levels->end() && level->first == id) return one(number(LuaNumber(static_cast<std::int64_t>(level->second))));
        }
        // A host without that table (the galactic AI) answers from its rows. A type without a row, or in a land battle any type
        // the table holds no level for, is a named script error, never a guessed 0.
        const auto* found = host->type(id);
        if (found == nullptr || host->setup.domain == tactical::BattleDomain::land)
            return fail("Type.Get_Tech_Level: tech level metadata unavailable");
        return one(number(LuaNumber(static_cast<std::int64_t>(static_cast<std::int32_t>(found->tech_level)))));
    });
    type("Get_Build_Cost", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (found == nullptr) return none();
        // RGC-125 (#10144): the type's Build_Cost_Credits in every mode, without a producer's effective price; the
        // tactical prices answer Get_Tactical_Build_Cost.
        if (!found->build_cost) return fail("Get_Build_Cost: build cost metadata unavailable");
        return one(number(LuaNumber(static_cast<std::int64_t>(*found->build_cost))));
    });
    type("Get_Tactical_Build_Cost", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        // SSU-04: integer authored price; campaign uses a positive override, otherwise multiplayer price.
        const auto* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (!found) return none();
        auto cost = found->tactical_cost;
        if (host->setup.perception.campaign_game && found->tactical_campaign_cost
            && found->tactical_campaign_cost->raw() >= math::Fixed::scale) cost = found->tactical_campaign_cost;
        if (!cost) return fail("Get_Tactical_Build_Cost: tactical cost metadata unavailable");
        return one(number(LuaNumber(cost->raw() / math::Fixed::scale)));
    });
    // WST-127: exactly one player; a plain membership test of the player's faction in the type's list.
    type("Is_Affiliated_With", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* other = arguments.size() == 2 ? std::get_if<Handle>(&arguments[1].data) : nullptr;
        if (other == nullptr || other->kind != handle_player) return fail("Type.Is_Affiliated_With requires one player");
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        // A catalog-only type has no AI row, so its list is not read: a script error, never a silent false.
        if (found == nullptr || !found->affiliations) return fail("Type.Is_Affiliated_With: affiliation metadata unavailable");
        const auto id = static_cast<tactical::PlayerId>(other->id);
        const std::string* faction = nullptr;
        if (const auto player = host->players.find(id); player != host->players.end()) faction = &player->second->faction;
        else // SSU-11: a campaign player with no side in the battle still has its faction.
            for (const auto& absent : host->setup.campaign_players)
                if (absent.player == id) { faction = &absent.faction; break; }
        if (faction == nullptr) return one(Value{false});
        const auto& list = *found->affiliations;
        return one(Value{std::find(list.begin(), list.end(), upper(*faction)) != list.end()});
    });
    type("Get_Max_Range", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (found == nullptr) return none();
        return one(number(found->max_attack_distance));
    });
    // SOS-16, WSD-10: the type's AI_Combat_Power metric in single precision; a
    // squadron type's is its craft sum (PL-13).
    type("Get_Combat_Rating", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (found == nullptr) return none();
        return one(number(ai::to_single(found->combat_power)));
    });
    type("Get_Min_Range", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        if (found == nullptr) return none();
        return one(number(found->min_attack_distance));
    });
    type("Is_Hero", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const AiType* found = host->type(std::get<Handle>(arguments[0].data).id);
        return one(boolean(found != nullptr && found->hero));
    });
    // WTA-34: the defensive abilities test the projectile type's category. LASER_DEFENSE affects
    // MISSILE, ROCKET and MPTL_ROCKET; MISSILE_SHIELD only ROCKET and MPTL_ROCKET. A type that is not
    // a projectile answers false.
    const auto affected = [host](std::uint32_t mask) {
        return [host, mask](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
            return one(boolean(projectile_in_categories(*host, std::get<Handle>(arguments[0].data).id, mask)));
        };
    };
    type("Is_Affected_By_Laser_Defense", affected(laser_defense_categories));
    type("Is_Affected_By_Missile_Shield", affected(missile_shield_categories));
    // A position wrapper is valid unless it holds the unset value (1e18 on every
    // axis); a planar wrapper's z is 0, so it always is.
    const auto position = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(handle_position, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    position("Is_Valid", [](BindingContext&, const ValueList&) { return one(boolean(true)); });
    position("Get_XYZ", [](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto& wrapper = std::get<Handle>(arguments[0].data);
        return core::Result<ValueList>::success(ValueList{number(ai::binary32_value(static_cast<std::uint32_t>(wrapper.id >> 32U))),
            number(ai::binary32_value(static_cast<std::uint32_t>(wrapper.id & 0xffffffffU))), number(ai::binary32_value(wrapper.aux))});
    });
    if (install_type_lists) if (auto added = scripts.register_method(handle_type_list, "Parse", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const auto* names = arguments.size() == 3 ? std::get_if<std::vector<Value>>(&arguments[1].data) : nullptr;
            const auto* weights = arguments.size() == 3 ? std::get_if<std::vector<Value>>(&arguments[2].data) : nullptr;
            // Debug build (GOL-18): the names drive the pass, so surplus weights are ignored; a name without a weight logs one
            // warning and ends the pass, an entry that is not a text name with a number logs a warning and is skipped, and the
            // script goes on. This host keeps no entries; the warnings are the contract (the same texts as the other two hosts).
            if (names == nullptr || weights == nullptr) return fail("WeightedTypeList.Parse expects two lists");
            for (std::size_t index = 0; index < names->size(); ++index) {
                if (index >= weights->size()) {
                    context.report(authoritative::codes::script_warning, "WeightedTypeList.Parse: types and weights are mismatched");
                    break;
                }
                if (as_text((*names)[index]) == nullptr || !std::get_if<LuaNumber>(&(*weights)[index].data))
                    context.report(authoritative::codes::script_warning, "WeightedTypeList.Parse: invalid entry " + std::to_string(index + 1));
            }
            return none();
        });
        !added) {
        errors.push_back(added.error());
    }
}

} // namespace tactical_ai_detail

} // namespace eawr::script::foc
