// Battle-only object methods of the tactical script host (docs/behaviour/foc-tactical-ai.md, rules TL-04..TL-08).
// Each method validates its arguments like the original and then either applies its effect or, where the battle has
// nothing to apply it to yet, accepts the call and records an unsupported_api note (the rule says which).

#include "tactical_ai_internal.hpp"
#include "discrete_distribution.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace eawr::script::foc::tactical_ai_detail {

using namespace detail;

namespace {

using authoritative::Binding;
using authoritative::BindingContext;
using authoritative::ValueList;
using numeric::LuaNumber;

core::Result<ValueList> object_call_error(std::string_view method, std::string message) {
    return fail(std::string(method) + ": " + std::move(message));
}

// The shared argument check of the one-Boolean object methods: exactly one argument, a Boolean.
core::Result<bool> one_boolean(std::string_view method, const ValueList& arguments) {
    const std::size_t count = arguments.size() - 1;
    if (count != 1) {
        return core::Result<bool>::failure(make_error(authoritative::codes::invalid_request,
            std::string(method) + ": invalid number of parameters.  Expected 1, got " + std::to_string(count) + "."));
    }
    const auto* flag = std::get_if<bool>(&arguments[1].data);
    if (flag == nullptr) {
        return core::Result<bool>::failure(make_error(authoritative::codes::invalid_request,
            std::string(method) + ": invalid type for parameter 1.  Expected boolean."));
    }
    return core::Result<bool>::success(*flag);
}

} // namespace

// The shared staging of a script creation: validates, then queues one ordered, replayed creation command and answers
// its base reference (the staged objects take base + k; see pending_created_objects). `units` selects what the
// creation may name: false, the original factory's footprint types and ordinary upgrade objects; true, also a squadron
// or lone craft type (the ordered commit accepts these on purpose: it is wider than the original factory pre-check).
core::Result<std::uint64_t> stage_script_creation(const HostPtr& host, BindingContext& context, const std::string& verb,
    const AiType* type, const std::optional<sim::math::Vec3>& position, const Handle* owner, const bool units,
    const std::uint32_t reinforcement) {
    const auto refuse = [](std::string message) { return core::Result<std::uint64_t>::failure(fail(std::move(message)).error()); };
    if (!type || !position || !owner || owner->id > std::numeric_limits<tactical::PlayerId>::max()
        || !host->players.contains(static_cast<tactical::PlayerId>(owner->id)))
        return refuse(verb + ": invalid type, position or player");
    const auto* profile = host->world ? host->world->economy().upgrade(type->type_id) : nullptr;
    // An ordinary upgrade object is a hidden economy object; any other data-defined object with a footprint is a
    // unit the ordered commit places at the nearest free spot, as a reinforcement is. A hero company is created as its
    // deployed space body (SSU-06).
    const auto* hero = host->world != nullptr ? host->world->economy().hero(type->type_id) : nullptr;
    const tactical::TypeId body = hero != nullptr ? hero->deployed : type->type_id;
    const bool upgrade = type->upgrade_object && profile != nullptr && profile->script_creatable();
    const bool unit = !type->upgrade_object && host->world != nullptr
        && (host->world->economy().footprint_of(body) != nullptr
            || (units && (host->world->motion().squadrons.find_squadron(body) != nullptr
                          || host->world->motion().squadrons.find_craft(body) != nullptr)));
    if (host->setup.domain != tactical::BattleDomain::space || !(upgrade || unit)
        || host->world->economy().disabled_types.contains(type->type_id))
        return refuse(verb + ": " + type->name + ": this host supports ordinary space upgrade objects and space units only");
    const auto layout = host->world->motion().squadrons.spawn_layout(body);
    if (!layout || layout->members == 0 || layout->members > tactical::script_reference_member_limit
        || layout->teams.size() > tactical::script_reference_member_limit - layout->members)
        return refuse(verb + ": creation has an invalid or oversized squadron layout");
    // SSU-08: a unit's creation goes out in the name its object's same-step orders use (script_creation_issuer). An upgrade
    // object is created in its owner's name and needs the owner's economy account (a missing one would abort the tick after
    // the wrapper is returned).
    auto player = static_cast<tactical::PlayerId>(owner->id);
    if (upgrade) {
        const auto ledgers = host->world->ledgers();
        const auto found = host->players.find(player);
        if (found == host->players.end() || found->second->neutral || !host->world->economy().player(player)
            || std::none_of(ledgers.begin(), ledgers.end(), [&](const tactical::PlayerEconomy& account) { return account.player == player; }))
            return refuse(verb + ": the creation owner has no economy account");
    } else {
        const auto issuer = script_creation_issuer(*host, player);
        if (!issuer) return refuse(verb + ": no commandable creation owner");
        player = *issuer;
    }
    // Project reference namespace: bounded, injective (instance, command sequence), retained in replay/state.
    constexpr unsigned sequence_bits = 20;
    constexpr unsigned low_bits = sequence_bits + tactical::script_reference_member_bits;
    // The last instances are the battle console's own (console_spawn_reference).
    if (context.instance() > tactical::console_spawn_instance - tactical::console_spawn_issuer_limit
        || context.command_sequence() >= (std::uint64_t{1} << sequence_bits))
        return refuse(verb + ": script creation identity space exhausted");
    const auto identity = tactical::script_creation_namespace | (context.instance() << low_bits)
        | (context.command_sequence() << tactical::script_reference_member_bits);
    if (identity == tactical::script_creation_namespace) return refuse(verb + ": invalid creation identity");
    ValueList created{number(LuaNumber(static_cast<std::int64_t>(player))), handle(handle_type, type->type_id),
        position_value(*position), handle(handle_player, owner->id), handle(handle_game_object, identity)};
    // WGS-P11 (legacy #10527): in a battle with shared sides an object script's creation names its object, so the ordered
    // commit can give the new units to the seat that controls it.
    const ViewUnit* source = nullptr;
    if (!upgrade && host->view != nullptr && context.instance() >= first_object_instance && host->world->controller_policy()) {
        const auto allocation = context.instance() - first_object_instance;
        const auto found = std::find_if(host->view->units.begin(), host->view->units.end(), [&](const auto& row) {
            return (row.script_object_id != 0 ? row.script_object_id : row.id) == allocation;
        });
        if (found != host->view->units.end()) source = &*found;
    }
    if (reinforcement != 0 || source != nullptr) created.push_back(number(LuaNumber(static_cast<std::int64_t>(reinforcement))));
    if (source != nullptr) created.push_back(handle(handle_game_object, source->id));
    context.issue_command(std::string(verb_create_object), std::move(created));
    return core::Result<std::uint64_t>::success(identity);
}

// TL-20: a poll of a Reinforce_Unit block that has not arrived, the original's one try. The polls one script makes in a
// service for the same issuer share one command, in poll order, while that order ascends (a command lists its references
// ascending) and only other issuers' polls came between: the battle runs a tick's commands by issuer. A repeated block
// starts another command, so it is tried again.
void poll_creation(const Host& host, BindingContext& context, const std::uint64_t reference) {
    if (host.world == nullptr) return;
    auto owner = host.world->waiting_creation_owner(reference);
    const auto staged = context.staged_commands();
    if (!owner) for (const auto& command : staged) {
        if (command.verb != verb_create_object || command.arguments.size() < 5) continue;
        const auto* identity = as_handle(command.arguments[4], handle_game_object);
        const auto* player = as_handle(command.arguments[3], handle_player);
        if (identity != nullptr && player != nullptr && identity->id == reference) owner = static_cast<tactical::PlayerId>(player->id);
    }
    if (!owner) return;
    const auto issuer = script_creation_issuer(host, *owner);
    if (!issuer) return;
    const auto name = number(LuaNumber(static_cast<std::int64_t>(*issuer)));
    for (auto index = staged.size(); index-- > 0 && staged[index].verb == verb_poll_creations;) {
        if (std::get<LuaNumber>(staged[index].arguments[0].data).repr != std::get<LuaNumber>(name.data).repr) continue;
        const auto& listed = std::get<std::vector<Value>>(staged[index].arguments[1].data);
        if (listed.size() < tactical::max_units_per_command && as_handle(listed.back(), handle_reinforce_block)->id < reference
            && context.extend_command(index, handle(handle_reinforce_block, reference))) return;
        break;
    }
    context.issue_command(std::string(verb_poll_creations), {name, Value{std::vector<Value>{handle(handle_reinforce_block, reference)}}});
}

const AiType* named_type(const Host& host, const Value& value) {
    if (const auto* name = as_text(value)) {
        const auto found = host.types_by_name.find(upper(*name));
        return found != host.types_by_name.end() ? found->second : nullptr;
    }
    const auto* value_handle = as_handle(value, handle_type);
    return value_handle != nullptr ? host.type(value_handle->id) : nullptr;
}

bool battle_bindings_enabled(const HostPtr& host) {
    return !host->ai_world || host->ai_world->goal_mode() != "GALACTIC";
}

void register_battle_distribution(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors) {
    if (!battle_bindings_enabled(host)) return;
    if (auto added = distribution::register_discrete_distribution(scripts); !added) errors.push_back(added.error());
}

// TL-04..TL-08. Registered only for a battle scheduler: the galactic scheduler binds Get_Planet_Location and
// Prevent_AI_Usage itself (the galactic free store), and the others do not apply to it.
void register_battle_object_bindings(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors) {
    if (!battle_bindings_enabled(host)) return;
    // SSU-12: a created unit stays the reference its creation answered, so the script's wrapper for it compares equal to
    // the object later queries and events hand out.
    if (auto set = scripts.set_handle_canonicalizer([host](const Handle& handle) {
            if (handle.kind != handle_game_object || !host->view) return handle;
            const auto reference = host->view->reference_of(handle.id);
            return reference ? Handle{handle.kind, *reference, handle.aux} : handle;
        }); !set) errors.push_back(set.error());
    const auto pending_scoped = [](Binding binding) -> Binding {
        // Lookups inside the call see the caller's own staged creations.
        return [call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            const PendingScope scope(context);
            return call(context, arguments);
        };
    };
    const auto method = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(handle_game_object, name, pending_scoped(std::move(binding))); !added) errors.push_back(added.error());
    };
    const auto global = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_binding(name, pending_scoped(std::move(binding))); !added) errors.push_back(added.error());
    };
    // Retail registers Get_Health to the same query as Get_Hull.
    method("Get_Health", hull_query(host));
    // FindPlanet(name): the original resolves the type by name and answers the first object of that type in the ACTIVE mode, so a
    // battle answers nil unless the battle itself holds an object of that planet type (debug build; static reading, no runtime
    // walk). A missing or non-string argument is a script error. FindPlanet.Get_All_Planets reads the FIRST mode's planet
    // objects: the galaxy in a campaign battle (every planet, newest first, as planet handles), nothing in a skirmish.
    global("FindPlanet", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return script_error_exit(context, "FindPlanet -- No planet name set");
        const std::string* name = as_text(arguments[0]);
        if (name == nullptr) return script_error_exit(context, "FindPlanet -- Parameter 1 is not a valid string");
        return first_object_of_type(*host, context, *name);
    });
    global("FindPlanet.Get_All_Planets", [host](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        std::vector<authoritative::Value> planets;
        planets.reserve(host->setup.galactic_planets.size());
        // GA-08, RGC-113: newest first; the setup carries the plan's planets in ascending identity.
        const auto& ids = host->setup.galactic_planets;
        for (auto id = ids.rbegin(); id != ids.rend(); ++id) planets.push_back(handle(handle_galactic_planet, *id));
        context.charge_host_work(planets.size());
        return one(authoritative::Value{std::move(planets)});
    });

    // BHR-11: the hint string the object holds (BHR-01), as the map stores it. It is setup data, so an object turn may read it.
    method("Get_Hint", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const auto& objects = host->setup.hint_objects;
        context.charge_host_work(objects.size());
        const auto found = std::find_if(objects.begin(), objects.end(), [&](const AiHintObject& object) { return object.entity == unit->id; });
        if (found != objects.end()) return one(authoritative::Value::text(found->hint));
        context.report(authoritative::codes::unsupported_api, host->setup.hint_objects_hosted
            ? "Get_Hint: the object carries no hint data" : "Get_Hint: map hint objects are not hosted");
        return none();
    });
    // WLAI-42, WBP-30..32: Sell() sells a finished pad structure, as its owner's own sale does: the owner gets the refund, the
    // pad is free again and the child leaves without dying. The simulation checks the pad's lock when the order runs.
    method("Sell", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (host->world == nullptr || host->world->economy().pad_sale(unit->type) == nullptr) {
            context.report(authoritative::codes::unsupported_api, "Sell: the object has no tactical sale");
            return none();
        }
        context.issue_command(std::string(verb_pad_sell), {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0]});
        return none();
    });
    // WGA-54: Release_Credits_For_Tactical([amount]) moves more of an AI player's saved campaign balance into its account of
    // the land battle; a negative amount releases the rest. It is an error outside a land battle, for a human and for an AI
    // without a campaign account.
    if (auto added = scripts.register_method(handle_player, "Release_Credits_For_Tactical",
            [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto refuse = [&](const std::string& message) { return script_error_exit(context, "Release_Credits_For_Tactical -- " + message); };
        const std::size_t count = arguments.size() - 1;
        if (count > 1) return refuse("invalid number of parameters.  Expected 0 or 1, got " + std::to_string(count) + ".");
        std::optional<sim::math::Fixed> amount;
        if (count == 1) {
            const auto* value = std::get_if<LuaNumber>(&arguments[1].data);
            if (value == nullptr) return refuse("invalid type for parameter 1.  Expected number.");
            const auto fixed = numeric::to_fixed(*value);
            if (!fixed) return refuse("parameter 1 is out of range.");
            amount = fixed.value();
        }
        if (host->setup.domain != tactical::BattleDomain::land || host->world == nullptr) return refuse("only valid in a land battle.");
        const auto id = std::get<Handle>(arguments[0].data).id;
        const auto& economy = host->world->economy();
        const auto account = std::find_if(economy.players.begin(), economy.players.end(), [&](const auto& row) { return row.player == id; });
        if (!economy.campaign || account == economy.players.end() || !account->ai || !account->strategic_credits)
            return refuse("the player has no galactic AI.");
        if (!amount) {
            context.report(authoritative::codes::unsupported_api, "Release_Credits_For_Tactical: the amount of a call without one is not known");
            return none();
        }
        context.issue_command(std::string(verb_campaign_credit_release), {number(LuaNumber(static_cast<std::int64_t>(id))), number(numeric::from_fixed(*amount))});
        return none();
    }); !added) errors.push_back(added.error());

    // Retail ignores arguments and shortens every running recharge countdown to one frame.
    method("Reset_Ability_Counter", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        context.issue_command(std::string(verb_reset_ability_counter),
            {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0], number(LuaNumber(0))});
        return none();
    });

    // The retail event switches an owned ability off; it does not restart its recharge.
    method("Cancel_Ability", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() != 2) return object_call_error("Cancel_Ability", "expected exactly one ability name");
        const auto* name = as_text(arguments[1]);
        if (name == nullptr) return object_call_error("Cancel_Ability", "expected a string ability name");
        const auto known = tactical::land_ability_kind(*name);
        if (known == tactical::AbilityKind::none) return object_call_error("Cancel_Ability", "unknown ability " + *name);
        const auto normalized = upper(*name);
        if (!authored_ability(*host, *unit, normalized)) {
            context.report(authoritative::codes::script_warning, "Cancel_Ability: object does not have ability " + normalized);
            return none();
        }
        const auto kind = script_ability_kind(*host, normalized);
        if (kind == tactical::AbilityKind::none) {
            context.report(authoritative::codes::unsupported_api, "Cancel_Ability(" + normalized + ") is not modelled");
            return none();
        }
        const auto view = ability_view(*host, *unit, kind);
        if (!view.has) {
            context.report(authoritative::codes::unsupported_api, "Cancel_Ability(" + normalized + ") has no modelled ability slot");
            return none();
        }
        if (host->in_object_turn && !tactical::object_turn_supports(kind)) {
            if (view.active) context.report(authoritative::codes::unsupported_api, "Cancel_Ability(" + normalized + ") is not admitted at the object-turn seam");
            return none();
        }
        // WLAB-03: a land order goes to the squad, also when the script holds one of its members.
        const auto squad = land_squad_view(*host, *unit);
        // Do not filter inactive slots here: a prior activation in this same turn must be cancelled in order.
        context.issue_command(std::string(verb_ability),
            {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), squad ? handle(handle_game_object, squad->root) : arguments[0],
             number(LuaNumber(static_cast<std::int64_t>(kind))),
             number(LuaNumber(static_cast<std::int64_t>(tactical::AbilityAction::deactivate)))});
        return none();
    });


    // TL-04: a script error in every battle; the call is valid only on an object owned by the galactic mode. A dead
    // object answers nothing (the receiver check comes first).
    method("Get_Planet_Location", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        if (live_object(*host, arguments[0]) == nullptr) return none();
        return object_call_error("Get_Planet_Location", "this function is only valid on galactic mode objects.");
    });

    // A position or object supplies the target; extra arguments are ignored (debug build).
    method("Face_Immediate", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() < 2) return object_call_error("Face_Immediate", "missing required position or game object");
        const auto point = position_of(*host, arguments[1]);
        if (!point) return object_call_error("Face_Immediate", "could not extract a position from parameter 1");
        context.issue_command(std::string(verb_face_immediate),
            {number(LuaNumber(static_cast<std::int64_t>(unit->owner))), arguments[0], number(numeric::from_fixed(point->x)),
             number(numeric::from_fixed(point->y)), number(numeric::from_fixed(point->z))});
        return none();
    });

    // TL-05: Play_SFX_Event(name[, number]) starts a sound event on the object (audio presentation only).
    method("Play_SFX_Event", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1 && count != 2)
            return object_call_error("Play_SFX_Event", "invalid number of parameters.  Expected 1 or 2, got " + std::to_string(count) + ".");
        if (as_text(arguments[1]) == nullptr)
            return object_call_error("Play_SFX_Event", "invalid type for parameter 1.  Expected string.");
        if (count == 2 && !std::holds_alternative<LuaNumber>(arguments[2].data))
            return object_call_error("Play_SFX_Event", "invalid type for parameter 2.  Expected number.");
        const auto& name = *as_text(arguments[1]);
        if (!host->setup.sfx_event_names || !host->setup.sfx_event_names->contains(upper(name)))
            return object_call_error("Play_SFX_Event", "unknown sound event " + name + ".");
        ValueList words{authoritative::Value::text("Play_SFX_Event"), authoritative::Value::text(name),
            authoritative::Value::text(std::to_string(unit->position.x.raw())),
            authoritative::Value::text(std::to_string(unit->position.y.raw())),
            authoritative::Value::text(std::to_string(unit->position.z.raw())),
            authoritative::Value::text(std::to_string(unit->id))};
        if (count == 2) words.push_back(authoritative::Value::text(std::to_string(std::get<LuaNumber>(arguments[2].data).repr)));
        context.issue_presentation(std::string(verb_presentation_call), std::move(words));
        return none();
    });

    // OPC-19: Stop_SFX_Event(name[, fade-out seconds]) ends the named sound event the object plays (audio presentation only). It checks
    // like Play_SFX_Event (one or two parameters, a string, an optional number, a known event name; each failure is a script error).
    // The original answers a script warning when the event was not playing; playback lives in the viewer and the battle keeps no
    // playback state, so that warning is not raised (it changes no script state).
    method("Stop_SFX_Event", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1 && count != 2)
            return object_call_error("Stop_SFX_Event", "invalid number of parameters.  Expected 1 or 2, got " + std::to_string(count) + ".");
        if (as_text(arguments[1]) == nullptr)
            return object_call_error("Stop_SFX_Event", "invalid type for parameter 1.  Expected string.");
        if (count == 2 && !std::holds_alternative<LuaNumber>(arguments[2].data))
            return object_call_error("Stop_SFX_Event", "invalid type for parameter 2.  Expected number.");
        const auto& name = *as_text(arguments[1]);
        if (!host->setup.sfx_event_names || !host->setup.sfx_event_names->contains(upper(name)))
            return object_call_error("Stop_SFX_Event", "unknown SFX event " + name + ".");
        ValueList words{authoritative::Value::text("Stop_SFX_Event"), authoritative::Value::text(name),
            authoritative::Value::text(std::to_string(unit->id))};
        if (count == 2) words.push_back(authoritative::Value::text(std::to_string(std::get<LuaNumber>(arguments[2].data).repr)));
        context.issue_presentation(std::string(verb_presentation_call), std::move(words));
        return none();
    });

    // TL-06: Disable_Capture(flag) needs the type's capture-point behaviour.
    method("Disable_Capture", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        auto flag = one_boolean("Disable_Capture", arguments);
        if (!flag) return core::Result<ValueList>::failure(flag.error());
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !type->capture_point) {
            return object_call_error("Disable_Capture", (type != nullptr ? type->name : std::string("object")) +
                " isn't captureable to begin with - no capture point behavior.");
        }
        // SCP-01: simulation state (the capture service reads it): one replayed command, applied next tick.
        context.issue_command(std::string(verb_disable_capture),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });

    // TL-29: Enable_Behavior(number, state) (debug build): exactly a number (truncated; 0 to 105) and a Boolean, each a script
    // error otherwise, checked in that order. It switches the numbered behaviour of the object and does nothing when the
    // object has no such behaviour. Only the reveal behaviour (24) has a switch in the battle; another number is noted.
    method("Enable_Behavior", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 2)
            return script_error_exit(context, "Enable_Behavior: invalid number of parameters.  Expected 2, got " + std::to_string(count) + ".");
        const auto* number_given = std::get_if<LuaNumber>(&arguments[1].data);
        if (number_given == nullptr)
            return script_error_exit(context, "Enable_Behavior: invalid type for behavior.  Expected number.");
        const auto behavior = static_cast<std::int64_t>(*number_given);
        constexpr std::int64_t last_behavior = 105;
        if (behavior < 0 || behavior > last_behavior) return script_error_exit(context, "Enable_Behavior: invalid behavior");
        if (!std::holds_alternative<bool>(arguments[2].data))
            return script_error_exit(context, "Enable_Behavior: invalid type for state.  Expected a bool.");
        if (behavior != tactical::script_behavior_reveal) {
            context.report(authoritative::codes::unsupported_api, "Enable_Behavior(" + std::to_string(behavior) + ") has no switch for this behaviour");
            return none();
        }
        context.issue_command(std::string(verb_enable_behavior),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], number(LuaNumber(behavior)), arguments[2]});
        return none();
    });

    // TL-07: Set_Garrison_Spawn(flag) needs the type's squadron-spawner behaviour.
    method("Set_Garrison_Spawn", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        auto flag = one_boolean("Set_Garrison_Spawn", arguments);
        if (!flag) return core::Result<ValueList>::failure(flag.error());
        const AiType* type = host->type(unit->type);
        if (type == nullptr || !type->spawns_squadrons) {
            return object_call_error("Set_Garrison_Spawn", (type != nullptr ? type->name : std::string("object")) +
                " has no squadron-spawning behavior, so it cannot spawn garrisons.");
        }
        // The flag is simulation state (the spawner's service reads it): one replayed command, applied next tick.
        context.issue_command(std::string(verb_garrison_spawn),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });

    // Get_Bone_Position(name) (debug build): exactly one string; the case-insensitive exact name of a bone of the
    // object's skeleton model (the root included, the first match winning). Answers a position of the bone's world
    // translation: the object's position and facing (roll included) applied to the bone's rest pose. Our sim has no
    // fixed-step animation pose, so animated bone motion is not modelled (deliberate deviation). A type with no
    // skeleton model and an unknown bone are script errors that answer nothing, never the object's own position.
    method("Get_Bone_Position", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count != 1)
            return object_call_error("Get_Bone_Position", "invalid number of parameters.  Expected 1, got " + std::to_string(count) + ".");
        const std::string* name = as_text(arguments[1]);
        if (name == nullptr) return object_call_error("Get_Bone_Position", "invalid type for parameter 1.  Expected string.");
        const AiType* type = host->type(unit->type);
        const std::string type_name = type != nullptr ? type->name : std::string("object");
        if (type == nullptr || type->bones.empty()) return object_call_error("Get_Bone_Position", "object " + type_name + " has no model");
        const std::string wanted = upper(*name);
        const auto bone = std::find_if(type->bones.begin(), type->bones.end(),
            [&](const auto& row) { return upper(row.first) == wanted; });
        if (bone == type->bones.end())
            return object_call_error("Get_Bone_Position", "could not find named bone " + *name + " in model for object " + type_name);
        const auto frame = math::to_matrix(unit->rotation, unit->position);
        const auto world = frame ? math::transform_point(frame.value(), bone->second) : core::Result<math::Vec3>::failure(frame.error());
        if (!world) return object_call_error("Get_Bone_Position", "bone position out of range");
        return one(position_object(world.value()));
    });

    // TL-08: Prevent_AI_Usage(flag). Without an AI player on the owner the original warns and does nothing; with one
    // it takes the object out of (true) or back into (false) the owner's free store: a replayed command (opcode 50)
    // sets the unit's hashed flag, and the AI's unit selection skips a flagged unit. Like the other engine-only orders it goes
    // out in script_issuer's name (TL-27), the name a same-step creation of the object goes out in (SSU-08).
    method("Prevent_AI_Usage", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        if (arguments.size() < 2 || !std::holds_alternative<bool>(arguments[1].data))
            return object_call_error("Prevent_AI_Usage", "Expected bool parameter.");
        if (host->engine == nullptr || !host->engine->runs_player(unit->owner)) {
            context.report(authoritative::codes::script_warning,
                "Prevent_AI_Usage -- No AI Player active on the owner of this object.");
            return none();
        }
        // The flag is simulation state (the AI's unit selection reads it): one replayed command, applied next tick.
        context.issue_command(std::string(verb_prevent_ai_usage),
            {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], arguments[1]});
        return none();
    });

    // Spawn_Unit(type, position, player): the type is an object type handle (a name string is a script error, as in the
    // original), the position anything that gives one, the player a player. The unit, or every member of a squadron or
    // company, is created at the nearest free spot to the position and answered as a list: the team containers when the
    // members form teams, else the members (SSU-06). The objects are created by the
    // ordered, replayed creation command at the next tick; the returned handles answer queries and take commands in this
    // script step (see pending_created_objects).
    // SSU-06: like the original, at least three arguments; extra trailing arguments are ignored.
    global("Spawn_Unit", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() < 3) return fail("Spawn_Unit expects type, position and player");
        const auto* kind = as_handle(arguments[0], handle_type);
        if (kind == nullptr) return fail("Spawn_Unit: parameter 1 is not an object type: " + (as_text(arguments[0]) ? *as_text(arguments[0]) : std::string("no type name given")));
        auto position = position_of(*host, arguments[1]);
        if (!position) if (const auto pending = pending_created_object(*host, context, arguments[1])) position = pending->position;
        // The original faces each created unit toward the map origin.
        const auto identity = stage_script_creation(host, context, "Spawn_Unit", host->type(kind->id), position, as_handle(arguments[2], handle_player), true,
            tactical::script_creation_faces_origin | tactical::script_creation_population);
        if (!identity) return core::Result<ValueList>::failure(identity.error());
        std::vector<Value> members, teams;
        for (const ViewUnit& unit : pending_created_objects(*host, context))
            if (unit.id >= identity.value() && unit.id < identity.value() + tactical::script_reference_member_limit)
                (unit.container ? teams : members).push_back(handle(handle_game_object, unit.id));
        return one(Value{teams.empty() ? std::move(members) : std::move(teams)});
    });
    // Reinforce_Unit(type, position, player[, flag[, flag]]) (debug build, #8632). At least three arguments; the player must be
    // a player and the type an object type handle (a name string is a script error), the position anything that gives one.
    // A battle with no parent galactic mode (a skirmish) takes the unit into the player's reinforcement pool and brings it
    // in at the position: here the same ordered creation Spawn_Unit makes (the nearest free spot), arriving through a
    // reinforcement's hyperspace arrival. The call answers a block and brings nothing in by itself: each IsFinished tries once while the unit
    // has not arrived, so a block no script polls never arrives. IsFinished is true once the unit's arrival flight is over, Result
    // then answers the units (a list of objects, a squadron by its team object). The fifth argument (obey the reinforcement rules; true unless the script passes false) marks the
    // creation script_creation_obey_rules: the unit arrives only at a point its owner may bring a unit in at, the requested
    // point or the first accepted point on the rings around it (TL-20). A `false` position (the pool-only form), a battle that has a parent
    // galactic mode and a land battle each answer nothing and report a counted unsupported_api note. A story battle (a
    // campaign battle that runs a mission plot, WST-45) creates the units the same way, so the stock missions' spawn library
    // brings its units in, and marks the creation as a reinforcement: the campaign return takes the owner's same-type galactic
    // object elsewhere out of the galaxy and cancels the type's scheduled returns, as the original does when it makes the
    // reinforcement's galactic object, and keeps a surviving unit in the galaxy only when the fourth argument (temporary,
    // default true) is false (TL-20).
    global("Reinforce_Unit", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() < 3) return fail("Reinforce_Unit -- Invalid number of parameters.");
        const auto* owner = as_handle(arguments[2], handle_player);
        if (owner == nullptr) return fail("Reinforce_Unit -- Invalid parameter for player.");
        const auto* kind = as_handle(arguments[0], handle_type);
        if (kind == nullptr) return fail("Reinforce_Unit -- Invalid parameter for type.");
        if (std::holds_alternative<bool>(arguments[1].data)) {
            context.report(authoritative::codes::unsupported_api,
                "Reinforce_Unit skipped: the pool-only form (a false position) is not hosted");
            return none();
        }
        auto position = position_of(*host, arguments[1]);
        if (!position) if (const auto pending = pending_created_object(*host, context, arguments[1])) position = pending->position;
        if (!position) return fail("Reinforce_Unit -- Invalid position parameter.");
        if ((host->setup.perception.campaign_game && !host->setup.story_plots) || host->setup.domain != tactical::BattleDomain::space) {
            context.report(authoritative::codes::unsupported_api, host->setup.domain != tactical::BattleDomain::space
                ? "Reinforce_Unit skipped: land reinforcement through a script is not hosted"
                : "Reinforce_Unit skipped: reinforcement in a battle with a parent galactic mode is not hosted");
            return none();
        }
        // The debug build reads the fifth argument only when it is a boolean; anything else keeps the default, true.
        const bool obey = arguments.size() < 5 || !std::holds_alternative<bool>(arguments[4].data) || std::get<bool>(arguments[4].data);
        std::uint32_t reinforcement = tactical::script_creation_population | (obey ? tactical::script_creation_obey_rules : 0U);
        if (host->setup.perception.campaign_game) {
            const bool temporary = arguments.size() < 4 || !std::holds_alternative<bool>(arguments[3].data) || std::get<bool>(arguments[3].data);
            reinforcement |= tactical::script_creation_reinforcement | (temporary ? 0U : tactical::script_creation_kept);
        }
        const auto identity = stage_script_creation(host, context, "Reinforce_Unit", host->type(kind->id), position, owner, true,
            reinforcement);
        if (!identity) return core::Result<ValueList>::failure(identity.error());
        // TL-20: a script's space reinforcement arrives outside its owner's AI free store; the AI takes it once a script calls
        // Prevent_AI_Usage(false). Here the same flag Prevent_AI_Usage(true) sets, on each object the block makes (a squadron's
        // team container, not its craft), queued after the creation in the creation's name, a story battle's included. An
        // owner without an AI player has no free store.
        if (host->engine != nullptr && host->engine->runs_player(static_cast<tactical::PlayerId>(owner->id))) {
            const auto issuer = script_creation_issuer(*host, static_cast<tactical::PlayerId>(owner->id))
                .value_or(static_cast<tactical::PlayerId>(owner->id));
            for (const auto& unit : pending_created_objects(*host, context, true)) {
                if (unit.craft || unit.id < identity.value() || unit.id >= identity.value() + tactical::script_reference_member_limit)
                    continue;
                context.issue_command(std::string(verb_prevent_ai_usage), {number(LuaNumber(static_cast<std::int64_t>(issuer))),
                    handle(handle_game_object, unit.id), boolean(true)});
            }
        }
        return one(handle(handle_reinforce_block, identity.value()));
    });
    // The reinforcement block's methods. It is finished once its unit's arrival flight is over (a squadron's: every craft's),
    // so a unit shot down on its way in never finishes it. Result answers false while the unit waits, true while it flies in.
    for (const std::string_view name : {"IsFinished", "Result"}) {
        const bool finished_only = name == "IsFinished";
        const auto block_method = [host, finished_only](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            const auto* block = as_handle(arguments[0], handle_reinforce_block);
            const bool standing = block != nullptr && host->view != nullptr && host->view->find(block->id) != nullptr;
            if (finished_only && block != nullptr && !standing) poll_creation(*host, context, block->id);
            if (!standing) return one(boolean(false));
            for (std::uint64_t member = 0; member < tactical::script_reference_member_limit; ++member)
                if (const ViewUnit* unit = host->view->find(block->id + member); unit != nullptr && unit->arrival_exit)
                    return one(boolean(!finished_only));
            if (finished_only) return one(boolean(true));
            std::vector<authoritative::Value> made;
            // TL-20: one entry per unit the block brought in, a squadron by its team object (never its craft), each by its
            // script reference (base + k), as Spawn_Unit's list does.
            for (std::uint64_t member = 0; member < tactical::script_reference_member_limit; ++member) {
                const ViewUnit* unit = host->view->find(block->id + member);
                if (unit != nullptr && !unit->craft) made.push_back(handle(handle_game_object, block->id + member));
            }
            return one(authoritative::Value{std::move(made)});
        };
        if (auto added = scripts.register_method(handle_reinforce_block, name, block_method); !added) errors.push_back(added.error());
    }
    // Spawn_Special_Weapon(type, player): exactly these two arguments, the type a name string. The object stands at the
    // battle's special-weapon source (the first source object in map data order; the origin when the map has none) and
    // the call answers that one object.
    global("Spawn_Special_Weapon", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2) return fail("Spawn_Special_Weapon expects type and player");
        if (as_text(arguments[0]) == nullptr) return fail("Spawn_Special_Weapon: parameter 1 is not a type name");
        const sim::math::Vec3 source = host->setup.special_weapon_source.value_or(sim::math::Vec3{});
        const auto identity = stage_script_creation(host, context, "Spawn_Special_Weapon", named_type(*host, arguments[0]), source,
            as_handle(arguments[1], handle_player), true);
        if (!identity) return core::Result<ValueList>::failure(identity.error());
        return one(handle(handle_game_object, identity.value()));
    });
}

} // namespace eawr::script::foc::tactical_ai_detail
