// The engine APIs of the FoC space plans (#449, docs/behaviour/foc-tactical-ai.md "Plans and
// TaskForces"): TaskForce objects, blocking objects, AI targets and the global functions the
// plans and their libraries call. Default bindings stage commands for after_service.
// Qualified GC magic uses the bounded native shadow for request-time creation;
// block completion remains owned by the later execution service (GFD-A08).

#include "ai_engine.hpp"
#include "game_random.hpp"
#include "galactic_ai_actions.hpp"
#include "serial_request.hpp"
#include "story_plot_bindings.hpp"

#include "eawr/script/numeric/binary64.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>

namespace eawr::script::foc::detail {
namespace {

using ai::Engine;
using ai::Real;
using HostPtr = std::shared_ptr<Host>;

std::uint64_t names_to_bits(const Host& host, const std::string& text, bool& ok);

const ai::TaskForce* taskforce_of(const Host& host, const Value& value) {
    const Handle* found = as_handle(value, ai::handle_taskforce);
    if (found == nullptr || host.engine == nullptr) return nullptr;
    return host.engine->taskforce(found->id);
}

const ai::Target* target_of(const Host& host, const Value& value) {
    const Handle* found = as_handle(value, ai::handle_ai_target);
    if (found == nullptr || host.engine == nullptr) return nullptr;
    return host.engine->target(found->id);
}

// EX-50: a TaskForce's position is the average position of its live members, 0 without any.
math::Vec3 taskforce_position(const Host& host, const ai::TaskForce& taskforce) {
    Real x{}, y{}, z{};
    std::int64_t count = 0;
    for (const sim::EntityId member : taskforce.units) {
        const ViewUnit* unit = host.view->find(member);
        if (unit == nullptr) continue;
        x = x + numeric::from_fixed(unit->position.x);
        y = y + numeric::from_fixed(unit->position.y);
        z = z + numeric::from_fixed(unit->position.z);
        ++count;
    }
    math::Vec3 out{};
    if (count == 0) return out;
    const Real n = ai::real(count);
    if (auto value = numeric::to_fixed(ai::to_single(x / n))) out.x = value.value();
    if (auto value = numeric::to_fixed(ai::to_single(y / n))) out.y = value.value();
    if (auto value = numeric::to_fixed(ai::to_single(z / n))) out.z = value.value();
    return out;
}

math::Vec3 point(Real x, Real y) {
    math::Vec3 out{};
    if (auto value = numeric::to_fixed(x)) out.x = value.value();
    if (auto value = numeric::to_fixed(y)) out.y = value.value();
    return out;
}

Value list_of(std::vector<Value> values) { return Value{std::move(values)}; }

void stage(BindingContext& context, std::string operation, std::vector<Value> rest) {
    ValueList arguments;
    arguments.push_back(Value::text(std::move(operation)));
    for (Value& value : rest) arguments.push_back(std::move(value));
    context.issue_command(std::string(ai::verb_ai), std::move(arguments));
}

// #11911: the TaskForce as the calling script sees it. Add_Force acts at the call in the original, here with the other orders of the
// service, so what this script has added since is laid over the engine's TaskForce. A release takes back only such an addition: the
// rest of the list changes with the ordered commit, as before.
class ForceNow {
public:
    explicit ForceNow(const ai::TaskForce* at) : at_(at) {}
    [[nodiscard]] explicit operator bool() const { return at_ != nullptr; }
    [[nodiscard]] const ai::TaskForce& operator*() const { return own_ ? *own_ : *at_; }
    [[nodiscard]] const ai::TaskForce* operator->() const { return &**this; }
    [[nodiscard]] std::size_t settled() const { return at_->units.size(); } // the entries before this script's own additions
    void take(const std::string_view operation, const ValueList& order) {
        const auto* object = order.size() > 2 ? as_handle(order[2], handle_game_object) : nullptr;
        if (operation == "add_force" && object != nullptr && order.size() >= 5) {
            const auto* fleet = as_handle(order[3], handle_game_object);
            const auto* is_fleet = std::get_if<bool>(&order[4].data);
            if (fleet == nullptr || is_fleet == nullptr) return;
            if (!own_) own_ = *at_;
            ai::add_to_force(*own_, object->id, fleet->id, {*is_fleet, std::nullopt}); // temporary script view
        } else if (own_ && ((operation == "release" && object != nullptr) || operation == "release_all")) {
            const auto added = own_->units.begin() + static_cast<std::ptrdiff_t>(at_->units.size());
            own_->units.erase(std::remove_if(added, own_->units.end(),
                [&](const sim::EntityId unit) { return operation == "release_all" || unit == object->id; }), own_->units.end());
            std::erase_if(own_->last_target, [&](const auto& mark) {
                return std::find(own_->units.begin(), own_->units.end(), mark.first) == own_->units.end(); });
        }
    }

private:
    const ai::TaskForce* at_;
    std::optional<ai::TaskForce> own_;
};
bool in_galaxy(const Host& host) { return host.ai_world && host.ai_world->goal_mode() == "GALACTIC"; }
ForceNow force_now(const BindingContext& context, const Host& host, const Value& value) {
    ForceNow out(taskforce_of(host, value));
    if (!out || !in_galaxy(host)) return out;
    for (const auto& order : context.staged_commands()) {
        if (order.verb != ai::verb_ai || order.arguments.size() < 2) continue;
        const auto* operation = as_text(order.arguments[0]);
        const auto* force = as_handle(order.arguments[1], ai::handle_taskforce);
        if (operation != nullptr && force != nullptr && force->id == out->id) out.take(*operation, order.arguments);
    }
    return out;
}
// A list that Add_Force filled gives no fleet by itself when only fleets, or units outside one, were added.
bool added_without_fleet(const ai::TaskForce& force) { return !force.units.empty() && !force.galactic_fleet && !force.last_target.empty(); }

// The movers of a TaskForce order (EX-30): its live members that move.
bool has_movers(const Host& host, const ai::TaskForce& taskforce) {
    for (const sim::EntityId member : taskforce.units) {
        const ViewUnit* unit = host.view->find(member);
        if (unit == nullptr) continue;
        const AiType* type = host.type(unit->type);
        if (type != nullptr && type->locomotor) return true;
    }
    return false;
}

// EX-30: Move_To, Attack_Move, Attack_Target, Guard_Target and Explore_Area stage a movement
// block; the returned block is nil when the order has nothing to do.
Binding taskforce_move(HostPtr host, std::string kind, bool position_only) {
    return [host, kind, position_only](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        if (!taskforce) return none();
        if (arguments.size() < 2) return fail("TaskForce order: no destination");
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            if (kind == "move" && added_without_fleet(*taskforce)) return script_error_exit(context, "TaskForce Move_To: the TaskForce has no fleet");
            if (kind != "move" || taskforce->units.empty() || !taskforce->galactic_fleet) return none();
            const auto* plan = host->engine->plan(taskforce->plan);
            if (!plan || !host->engine->galactic_movement_reach(plan->id)) return fail("galactic Move_To requires retained goal reachability");
            const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host->galactic_execution.get());
            if (!actions || !actions->supports(galactic_ai::ActionKind::move)) return fail("galactic Move_To requires its rebuilt movement owner");
            std::optional<sim::EntityId> destination;
            if (const auto* target = target_of(*host, arguments[1])) destination = target->object;
            else if (const auto* object = as_handle(arguments[1], handle_game_object)) destination = object->id;
            if (!destination || !*destination || !host->view || !host->view->find(*destination)) return none();
            const auto sequence = context.command_sequence();
            stage(context, "galactic_move", {arguments[0], handle(handle_game_object, *destination)});
            return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
        }
        Value destination;
        const ViewUnit* object = nullptr;
        if (as_handle(arguments[1], ai::handle_ai_target) != nullptr) {
            const ai::Target* target = target_of(*host, arguments[1]);
            if (target == nullptr) return none(); // EX-32: an expired target returns nil
            if (target->object != 0) {
                object = host->view->find(target->object);
                if (object == nullptr) return none(); // the target is already dead
            } else {
                destination = position_value(point(target->x, target->y));
            }
        } else if (as_handle(arguments[1], handle_game_object) != nullptr) {
            object = live_object(*host, arguments[1]);
            if (object == nullptr) return none();
        } else if (kind == "guard" && taskforce_of(*host, arguments[1]) != nullptr) {
            // EX-32: guard follows a random member, rather than the force's centroid.
            const auto* guarded = taskforce_of(*host, arguments[1]);
            if (guarded->units.empty()) return none();
            const auto index = context.random().next_below(guarded->units.size());
            object = host->view->find(guarded->units[static_cast<std::size_t>(index)]);
            if (object == nullptr) return none();
        } else if (const auto position = (kind == "guard" || kind == "attack") ? std::optional<math::Vec3>{}
                : position_of(*host, arguments[1])) {
            destination = position_value(*position);
        } else {
            std::string description = "nil";
            if (const auto* value = std::get_if<Handle>(&arguments[1].data)) {
                description = "handle kind=" + std::to_string(value->kind) + " id=" + std::to_string(value->id);
            } else if (std::holds_alternative<std::vector<Value>>(arguments[1].data)) description = "position/table";
            else if (std::holds_alternative<LuaNumber>(arguments[1].data)) description = "number";
            else if (std::holds_alternative<std::string>(arguments[1].data)) description = "string";
            else if (std::holds_alternative<bool>(arguments[1].data)) description = "boolean";
            const auto* plan = host->engine->plan_of_instance(context.instance());
            if (plan != nullptr && plan->definition < host->engine->plans().size())
                description += " plan=" + host->engine->plans()[plan->definition].name;
            return fail("TaskForce order: parameter 1 is not a valid destination (" + description + ")");
        }
        if (object != nullptr) {
            destination = position_only ? position_value(object->position) : handle(handle_game_object, object->id);
        }
        if (!has_movers(*host, *taskforce)) return none();
        const std::uint64_t sequence = context.command_sequence();
        stage(context, "move", {handle(ai::handle_taskforce, taskforce->id), Value::text(kind), std::move(destination)});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    };
}

Binding taskforce_produce(HostPtr host, bool builds_pads = false) {
    return [host, builds_pads](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        if (!taskforce) return none();
        const auto sequence = context.command_sequence();
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            const auto* plan = host->engine->plan(taskforce->plan);
            if (!plan || plan->definition >= host->engine->plans().size()) return none();
            if (arguments.size() > 3) return fail("Produce_Force accepts only staging and synchronized staging");
            sim::EntityId requested_stage{};
            if (arguments.size() > 1 && !std::holds_alternative<std::monostate>(arguments[1].data)) {
                if (const auto* target = target_of(*host, arguments[1])) requested_stage = target->object;
                else if (const auto* object = as_handle(arguments[1], handle_game_object)) requested_stage = object->id;
                const auto* world = dynamic_cast<const ai::GalacticWorld*>(host->ai_world.get());
                if (!requested_stage || !world || world->containing_planet(requested_stage) != requested_stage)
                    return fail("Produce_Force staging must resolve to a live planet");
            }
            bool synchronized{};
            if (arguments.size() > 2) {
                const auto* supplied = std::get_if<bool>(&arguments[2].data);
                if (!supplied) return fail("Produce_Force synchronized staging must be Boolean");
                synchronized = *supplied;
            }
            if (!host->engine->plans()[plan->definition].magic) {
                if (!host->galactic_execution || !host->engine->galactic_goal_for_plan(plan->player, plan->id)
                    || (!taskforce->sources.empty() && taskforce->types.size() != taskforce->sources.size())
                    || taskforce->sources.size() != taskforce->producers.size()
                    || std::find(taskforce->sources.begin(), taskforce->sources.end(), 1) != taskforce->sources.end())
                    return core::Result<ValueList>::failure(make_error(authoritative::codes::missing_api,
                        "galactic paid production requires selected retained sources and the native goal owner"));
                stage(context, "produce", {arguments[0], handle(handle_game_object, requested_stage), Value{synchronized}});
                return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
            }
            sim::EntityId staging = plan->target_object;
            if (arguments.size() > 1 && !std::holds_alternative<std::monostate>(arguments[1].data)) {
                if (const auto* target = target_of(*host, arguments[1])) staging = target->object;
                else if (const auto* object = as_handle(arguments[1], handle_game_object)) staging = object->id;
                else return fail("magic Produce_Force requires a live staging planet");
            }
            std::vector<Value> types;
            if (!taskforce->sources.empty())
                for (const auto type : taskforce->types) if (type) types.push_back(handle(handle_type, type));
            // WGA-99/351: without a place nothing is created, and each requested type fails.
            std::vector<Value> refused;
            if (!staging) for (const auto& type : types) refused.push_back(Value{std::vector<Value>{type}});
            auto made = !staging || types.empty() ? core::Result<ValueList>::success({Value{std::vector<Value>{}}, Value{std::move(refused)}})
                : context.apply_immediate("galactic.magic_force", {handle(handle_player, plan->player),
                    handle(handle_game_object, staging), Value{std::move(types)}, arguments[0]});
            if (!made) return made;
            if (made.value().size() != 2 || !std::holds_alternative<std::vector<Value>>(made.value()[0].data)
                || !std::holds_alternative<std::vector<Value>>(made.value()[1].data))
                return fail("native magic provider returned no actor list");
            auto creations = std::move(made.value()[1]);
            // This command adopts already-created identities. It cannot spawn
            // again, and is rolled back alongside the private native writes.
            stage(context, "native_magic", {arguments[0], std::move(made).value()[0],
                handle(handle_game_object, requested_stage), Value{synchronized}, std::move(creations)});
        } else stage(context, builds_pads ? "build_all" : "produce", {handle(ai::handle_taskforce, taskforce->id)});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    };
}

// WBP-48: the pairs the plan still holds, for every script function that asks. The engine takes the orders after the script service,
// so those the script has given (`orders`) are taken off here; one that the pad refuses only warns and uses nothing up.
std::vector<ai::PadPair> left_pad_pairs(const std::span<const authoritative::ScriptCommand> orders, const Host& host, const ai::Plan& plan) {
    auto pairs = host.engine->pad_pairs(plan);
    const auto takes_construction = [&](const sim::EntityId id) { return host.engine->pad_takes_construction(plan.player, id); };
    for (const auto& earlier : orders) {
        const auto& given = earlier.arguments;
        if (earlier.verb != ai::verb_ai || given.size() < 2) continue;
        const auto* operation = as_text(given[0]);
        const auto* force = as_handle(given[1], ai::handle_taskforce);
        if (operation == nullptr || force == nullptr) continue;
        if (*operation == "build_pad" && given.size() == 4) {
            const auto* site = as_handle(given[2], handle_game_object);
            const auto* ordered = as_handle(given[3], handle_type);
            if (site != nullptr && ordered != nullptr && takes_construction(site->id))
                static_cast<void>(ai::take_pad_pair(pairs, static_cast<sim::tactical::TypeId>(ordered->id), site->id));
        } else if (*operation == "build_all") {
            const auto* builder = host.engine->taskforce(force->id);
            if (builder == nullptr) continue;
            for (const auto& own : std::vector<ai::PadPair>(pairs))
                if (own.of(*builder) && takes_construction(own.pad)) static_cast<void>(ai::take_pad_pair(pairs, own.type, own.pad));
        }
    }
    return pairs;
}

// Before the engine adopts the command, both Lua queries must agree about
// immediate creation, requests with no work and Build_All with no willing pad.
bool staged_production_finished(const BindingContext& context, const Host& host, const std::uint64_t block) {
    if (host.engine == nullptr || host.ai_world == nullptr || !host.ai_world->available()) return false;
    const auto orders = context.staged_commands();
    const auto produces = [](const authoritative::ScriptCommand& order) {
        const auto* operation = order.verb == ai::verb_ai && order.arguments.size() >= 2 ? as_text(order.arguments[0]) : nullptr;
        return operation != nullptr && (*operation == "produce" || *operation == "build_all" || *operation == "native_magic") ? as_handle(order.arguments[1], ai::handle_taskforce) : nullptr;
    };
    const auto order = std::find_if(orders.begin(), orders.end(), [&](const auto& row) {
        return produces(row) != nullptr && ai::block_id(row.issuer, row.sequence) == block; });
    if (order == orders.end()) return false;
    const auto* taskforce = host.engine->taskforce(produces(*order)->id);
    const auto* plan = taskforce != nullptr ? host.engine->plan(taskforce->plan) : nullptr;
    if (!plan) return false;
    const auto& operation = *as_text(order->arguments[0]);
    if (operation == "native_magic") return true;
    const auto before = orders.first(static_cast<std::size_t>(order - orders.begin()));
    const bool consumed = std::any_of(before.begin(), before.end(), [&](const auto& row) {
        const auto* force = produces(row);
        return force && force->id == taskforce->id;
    });
    const bool pads = operation == "build_all" && host.engine->selected_for_pad(*taskforce);
    if (!consumed) for (const auto type : std::span(taskforce->types).first(taskforce->pending_orders()))
        if (type && (!pads || !host.ai_world->economy().pads.child(type))) return false;
    if (!pads) return true;
    const auto pairs = left_pad_pairs(before, host, *plan);
    return std::none_of(pairs.begin(), pairs.end(), [&](const ai::PadPair& pair) {
        return pair.of(*taskforce) && host.engine->pad_takes_construction(plan->player, pair.pad); });
}

// The TaskForce's fleet and its units, which find the fleet again when an Assemble_Fleet of the same service merged it away (WST-98).
ValueList fleet_and_units(const ai::TaskForce& force) {
    ValueList out{handle(handle_game_object, force.galactic_fleet)};
    for (const auto unit : force.units) out.push_back(handle(handle_game_object, unit));
    return out;
}

void register_taskforce(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    const auto method = [&](std::string_view name, Binding binding) {
        if (name == "Withdraw_Units") binding = [host, call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            if (host->in_object_turn) return fail_turn_read("object turn dynamic-read tripwire: Withdraw_Units");
            return call(context, arguments);
        };
        if (auto added = scripts.register_method(ai::handle_taskforce, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // EX-10 Produce_Force: a block over one build task per selected unit.
    method("Produce_Force", taskforce_produce(host));
    method("Attack_Move", taskforce_move(host, "attack_move", false));
    method("Build_All", taskforce_produce(host, true));
    method("Get_Reserved_Build_Pads", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        const auto* plan = taskforce != nullptr && host->engine != nullptr ? host->engine->plan(taskforce->plan) : nullptr;
        std::vector<Value> pads;
        if (plan != nullptr) for (const auto& pair : left_pad_pairs(context.staged_commands(), *host, *plan))
            if (pair.of(*taskforce)) pads.push_back(handle(handle_game_object, pair.pad));
        return one(Value{std::move(pads)});
    });
    method("Build", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        const auto* plan = taskforce != nullptr && host->engine != nullptr ? host->engine->plan(taskforce->plan) : nullptr;
        if (plan == nullptr || arguments.size() != 3 || as_text(arguments[1]) == nullptr) return none();
        const auto type = host->types_by_name.find(upper(*as_text(arguments[1])));
        const auto* pad = as_handle(arguments[2], handle_game_object);
        if (pad == nullptr) return none();
        auto pairs = left_pad_pairs(context.staged_commands(), *host, *plan);
        // A TaskForce that has no pad build of its own left may order none; nothing is asked about the pad then.
        if (std::none_of(pairs.begin(), pairs.end(), [&](const ai::PadPair& row) { return row.of(*taskforce); }))
            return script_error_exit(context, "TaskForce Build: no build pads are available for TaskForce " + taskforce->name);
        // The plan must still hold this type and this pad, whichever of its TaskForces the type was selected for.
        const bool pad_open = std::any_of(pairs.begin(), pairs.end(), [&](const ai::PadPair& row) { return row.pad == pad->id; });
        if (type == host->types_by_name.end() || !ai::take_pad_pair(pairs, type->second->type_id, pad->id)) {
            // A pad that is no longer friendly, takes no construction or cools down only warns, and an order that is still on its way
            // blocks the pad like a construction site.
            if (!host->engine->pad_takes_construction(plan->player, pad->id) || (!pad_open && host->engine->pad_order_waits(*plan, pad->id))) return none();
            // A mod's plan may reserve one structure and order another; that is a script error, so the plan ends (L-61) and
            // gives its pad and money back.
            return script_error_exit(context, "TaskForce Build: the plan holds no build reservation for "
                + *as_text(arguments[1]) + " on this pad");
        }
        stage(context, "build_pad", {handle(ai::handle_taskforce, taskforce->id), arguments[2],
            handle(handle_type, type->second->type_id)});
        return none();
    });
    method("Attack_Target", taskforce_move(host, "attack", false));
    method("Move_To", taskforce_move(host, "move", true));
    // LR8-19: true when any one of the TaskForce's units could enter the host, not when all of them fit.
    method("Can_Garrison", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        const ViewUnit* target = arguments.size() >= 2 ? destination_object(*host, arguments[1]) : nullptr;
        if (taskforce == nullptr || target == nullptr) return one(boolean(false));
        return one(boolean(std::any_of(taskforce->units.begin(), taskforce->units.end(), [&](const sim::EntityId member) {
            const ViewUnit* unit = host->view->find(member);
            return unit != nullptr && can_garrison(*host, *unit, *target);
        })));
    });
    // GAR-01: composition query only; a target's ownership is not part of capability.
    method("Is_Raid_Capable", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto force = force_now(context, *host, arguments[0]);
        if (!force || !force->galactic_fleet) return one(boolean(false));
        return context.query_immediate("galactic.fleet_raid_capable", fleet_and_units(*force));
    });
    method("Raid", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto force = force_now(context, *host, arguments[0]);
        if (!force || !force->galactic_fleet || force->units.empty()) return fail("Raid: No units in TaskForce");
        const auto* world = dynamic_cast<const ai::GalacticWorld*>(host->ai_world.get());
        if (!world || !world->containing_planet(force->galactic_fleet)) return fail("Raid: fleet is not at a planet");
        const auto capable = context.query_immediate("galactic.fleet_raid_capable", fleet_and_units(*force));
        if (!capable) return capable;
        if (capable.value().size() != 1 || !std::get_if<bool>(&capable.value()[0].data)) return fail("Raid: capability reader did not answer");
        if (!std::get<bool>(capable.value()[0].data)) return script_error_exit(context, "Raid: TaskForce is not raid capable");
        if (arguments.size() < 2) return fail("Raid: no destination");
        std::optional<sim::EntityId> destination;
        if (const auto* target = target_of(*host, arguments[1])) destination = target->object;
        else if (const auto* object = as_handle(arguments[1], handle_game_object)) destination = object->id;
        if (!destination || world->containing_planet(*destination) != destination) return fail("Raid: destination is not a live planet");
        const auto* plan = host->engine->plan(force->plan);
        if (!plan || !host->engine->galactic_movement_reach(plan->id)) return fail("Raid requires retained goal reachability");
        if (!host->galactic_execution || !host->galactic_execution->supports(galactic_ai::ActionKind::raid))
            return fail("Raid requires its rebuilt movement owner");
        const auto sequence = context.command_sequence();
        stage(context, "galactic_raid", {arguments[0], handle(handle_game_object, *destination)});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    method("Guard_Target", taskforce_move(host, "guard", false));
    // Fidelity list: the exploration block's sweep is not hosted; the TaskForce moves to the area.
    method("Explore_Area", taskforce_move(host, "move", true));
    // EX-35 Prepare_Ambush(target, direction, distance, threat tolerance).
    method("Prepare_Ambush", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        if (arguments.size() != 5) return script_error_exit(context, "Prepare_Ambush -- Invalid number of parameters.  Expected 4");
        const ViewUnit* object = nullptr;
        if (const ai::Target* target = target_of(*host, arguments[1])) {
            if (target->object == 0) return fail("Prepare_Ambush -- AI targets must represent game objects");
            object = host->view->find(target->object);
        } else {
            object = live_object(*host, arguments[1]);
        }
        if (object == nullptr) return none();
        const std::string* direction = as_text(arguments[2]);
        if (direction == nullptr) return none();
        const std::string side = upper(*direction);
        std::int64_t offset = 0;
        if (side == "LEFT") {
            offset = 1;
        } else if (side == "RIGHT") {
            offset = 2;
        } else if (side == "FRONT") {
            offset = 0;
        } else if (side == "BACK") {
            offset = 3;
        } else {
            return none();
        }
        const auto* distance = std::get_if<LuaNumber>(&arguments[3].data);
        if (distance == nullptr || !(LuaNumber(0) < *distance)) return script_error_exit(context, "Prepare_Ambush -- Parameter 3 is not a positive number.");
        const auto* tolerance = std::get_if<LuaNumber>(&arguments[4].data);
        if (tolerance == nullptr) return script_error_exit(context, "Prepare_Ambush -- Parameter 4 is not a valid number.");
        const std::uint64_t sequence = context.command_sequence();
        stage(context, "ambush", {handle(ai::handle_taskforce, taskforce->id), handle(handle_game_object, object->id),
                                     number(LuaNumber(offset)), number(ai::to_single(*distance)), number(ai::to_single(*tolerance))});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    // SAE-03: reserve members stay pooled until their plan asks for reinforcement.
    method("Reinforce", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr || arguments.size() < 2) return none();
        const auto* plan = host->engine->plan(taskforce->plan);
        // SAE-03: a fixed-force session without an economy has no reinforcement pool.
        if (plan == nullptr || host->economy(plan->player) == nullptr) return none();
        const auto position = position_of(*host, arguments[1]);
        if (!position) return none();
        const auto sequence = context.command_sequence();
        stage(context, "reinforce", {handle(ai::handle_taskforce, taskforce->id), position_value(*position)});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    method("Get_Stage", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return none();
        const auto* force = taskforce_of(*host, arguments[0]);
        if (!force || !force->galactic_stage || !host->ai_world || host->ai_world->goal_mode() != "GALACTIC") return none();
        if (const auto* target = host->engine->target_of_object(force->galactic_stage)) return one(handle(ai::handle_ai_target, target->id));
        return host->view && host->view->find(force->galactic_stage) ? one(handle(handle_game_object, force->galactic_stage)) : none();
    });
    const auto containment = [host](std::string operation, galactic_ai::ActionKind kind) -> Binding {
        return [host, operation, kind](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            if (arguments.empty() || !host->ai_world || host->ai_world->goal_mode() != "GALACTIC") return none();
            const auto force = force_now(context, *host, arguments[0]);
            if (!force || force->units.empty()) return none();
            if (kind == galactic_ai::ActionKind::regroup && added_without_fleet(*force))
                return script_error_exit(context, "TaskForce Form_Units: the TaskForce has no fleet");
            if (!host->galactic_execution || !host->galactic_execution->supports(kind)) return fail("galactic containment requires its live world owner");
            if (kind == galactic_ai::ActionKind::land && !force->galactic_fleet) return none();
            const auto sequence = context.command_sequence(); stage(context, operation, {arguments[0]});
            return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
        };
    };
    method("Form_Units", containment("galactic_form", galactic_ai::ActionKind::regroup));
    method("Land_Units", containment("galactic_land", galactic_ai::ActionKind::land));
    method("Invade", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty() || !host->ai_world || host->ai_world->goal_mode() != "GALACTIC") return none();
        const auto force = force_now(context, *host, arguments[0]);
        if (!force || !force->galactic_fleet) return none();
        if (!host->galactic_execution || !host->galactic_execution->supports(galactic_ai::ActionKind::invade)) return fail("Invade requires its retained campaign queue owner");
        const auto sequence = context.command_sequence(); stage(context, "galactic_invade", {arguments[0]});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    method("Withdraw_Units", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return none();
        const auto* force = taskforce_of(*host, arguments[0]);
        const auto* plan = force ? host->engine->plan(force->plan) : nullptr;
        const auto& setup = host->setup;
        if (!plan || !setup.perception.campaign_game || !setup.campaign_can_retreat
            || !setup.campaign_retreat_order || !host->snapshot || !setup.campaign_can_retreat(*host->snapshot, plan->player))
            return none();
        context.issue_command(std::string(verb_campaign_retreat), {number(LuaNumber(plan->player))});
        return one(boolean(true));
    });
    method("Launch_Units", containment("galactic_launch", galactic_ai::ActionKind::launch));
    // EX-52: the largest combat power metric of the members.
    method("Get_Self_Threat_Max", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        if (!taskforce) return none();
        Real top{};
        for (const sim::EntityId member : taskforce->units) {
            const ViewUnit* unit = host->view->find(member);
            const AiType* type = unit == nullptr ? nullptr : host->type(unit->type);
            if (type != nullptr && top < type->combat_power) top = type->combat_power;
        }
        return one(number(top));
    });
    // EX-54: preserve the single-precision fold in force membership order.
    method("Get_Self_Threat_Sum", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        if (!taskforce) return none();
        Real total{};
        for (const sim::EntityId member : taskforce->units) {
            const auto* unit = host->view->find(member);
            const auto* type = unit == nullptr ? nullptr : host->type(unit->type);
            if (type != nullptr) total = ai::to_single(total + type->combat_power);
        }
        return one(number(total));
    });
    // #11911: Add_Force(object) appends one object to the list and does nothing else to it. A fleet stays one entry, a unit of another
    // plan is shared, and the same object may stand there twice. Anything that is not a live object of the galaxy is a script error.
    method("Add_Force", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (!in_galaxy(*host)) return fail("TaskForce Add_Force: only a plan of the galaxy is served");
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        const auto* object = arguments.size() < 2 ? nullptr : as_handle(arguments[1], handle_game_object);
        if (object == nullptr) return script_error_exit(context, "TaskForce Add_Force: parameter 1 is not a game object");
        // The ordered native view of this service knows what it created and which fleets it merged away; the view of the last commit
        // stands in without one. That view gives a fleet no type.
        const auto place = context.query_immediate("galactic.fleet_of", {arguments[1]});
        if (!place && place.error().code != authoritative::codes::missing_api) return place;
        const bool placed = place && place.value().size() == 2;
        const auto* seen = host->view->find(object->id);
        bool is_fleet = seen != nullptr && seen->type == 0;
        if (!placed && (seen == nullptr || (place && is_fleet)))
            return script_error_exit(context, "TaskForce Add_Force: parameter 1 is a dead object");
        auto fleet = handle(handle_game_object, 0);
        if (placed) { fleet = place.value()[0]; is_fleet = std::get<bool>(place.value()[1].data); }
        ValueList order{arguments[0], arguments[1], std::move(fleet), boolean(is_fleet)};
        if (!seen) { // A same-service creation has no owner in the completed view yet.
            auto owner = context.query_immediate("galactic.created_owner", {arguments[1]});
            if (!owner) return owner;
            if (!owner.value().empty()) order.push_back(owner.value().front());
        }
        stage(context, "add_force", std::move(order));
        return none();
    });
    method("Get_Force_Count", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        auto immediate = galactic_immediate_query(context, *host, "galactic.taskforce_units", {arguments[0]});
        if (!immediate) return immediate;
        const auto extra = immediate.value().empty() ? 0 : std::get<std::vector<Value>>(immediate.value()[0].data).size();
        return one(number(LuaNumber(static_cast<std::int64_t>((taskforce ? taskforce->units.size() : 0) + extra))));
    });
    method("Is_Valid", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        auto immediate = galactic_immediate_query(context, *host, "galactic.taskforce_units", {arguments[0]});
        if (!immediate) return immediate;
        const bool created = !immediate.value().empty() && !std::get<std::vector<Value>>(immediate.value()[0].data).empty();
        return one(boolean(taskforce && (!taskforce->units.empty() || created)));
    });
    method("Get_Unit_Table", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto taskforce = force_now(context, *host, arguments[0]);
        std::vector<Value> units;
        if (taskforce) {
            for (std::size_t index = 0; index < taskforce->units.size(); ++index) {
                // What this script has added since the last commit was live at the call; the view may not show it yet.
                const auto member = taskforce->units[index];
                if (index < taskforce.settled() && host->view->find(member) == nullptr) continue;
                if (in_galaxy(*host) && ai::added_fleet(*taskforce, member)) { // merged away in this service
                    const auto place = context.query_immediate("galactic.fleet_of", {handle(handle_game_object, member)});
                    if (place && place.value().empty()) continue;
                }
                units.push_back(handle(handle_game_object, member));
            }
        }
        auto immediate = galactic_immediate_query(context, *host, "galactic.taskforce_units", {arguments[0]});
        if (!immediate) return immediate;
        if (!immediate.value().empty()) {
            auto& created = std::get<std::vector<Value>>(immediate.value()[0].data);
            units.insert(units.end(), created.begin(), created.end());
        }
        return one(list_of(std::move(units)));
    });
    method("Get_Distance", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        if (arguments.size() != 2) return script_error_exit(context, "Get_Distance -- Invalid number of parameters.  Expected 1");
        const auto position = position_of(*host, arguments[1]);
        if (!position) return script_error_exit(context, "Get_Distance -- could not extract a position from parameter 1.");
        const auto length = distance(taskforce_position(*host, *taskforce), *position);
        if (!length) return fail("Get_Distance: distance out of range");
        return one(number(ai::to_single(numeric::from_fixed(*length))));
    });
    method("Set_Plan_Result", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2 || !std::holds_alternative<bool>(arguments[1].data)) {
            return script_error_exit(context, "Set_Plan_Result - invalid type for parameter 1.  Expected boolean.");
        }
        stage(context, "result", {arguments[1]});
        return none();
    });
    method("Set_As_Goal_System_Removable", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() < 2 || !std::holds_alternative<bool>(arguments[1].data)) {
            return fail("Set_As_Goal_System_Removable -- Invalid parameter 1, expected boolean");
        }
        stage(context, "removable", {arguments[1]});
        return none();
    });
    // PL-46: TaskForce.Test_Target_Contrast(boolean) switches the contrast test of the plan's goal on or off. One boolean parameter is
    // required (a wrong count or type is a script error); a TaskForce whose plan has no goal or potential plan only warns.
    method("Test_Target_Contrast", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2)
            return script_error_exit(context, "Test_Target_Contrast - invalid number of parameters; expected 1, got " + std::to_string(arguments.size() - 1));
        if (!std::holds_alternative<bool>(arguments[1].data))
            return script_error_exit(context, "Test_Target_Contrast - invalid type for parameter 1.  Expected boolean.");
        stage(context, "test_contrast", {arguments[1]});
        return none();
    });
    // PL-47: TaskForce.Get_Goal_Type_Name() returns the authored name of the goal type the TaskForce's plan serves (the plan's
    // own goal, not its category); the empty string when the TaskForce has no plan or its goal is gone. It reads no parameters.
    method("Get_Goal_Type_Name", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        return one(Value::text(taskforce && host->engine ? host->engine->goal_type_name(taskforce->plan) : std::string{}));
    });
    method("Release_Unit", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr || arguments.size() < 2 || as_handle(arguments[1], handle_game_object) == nullptr) return none();
        stage(context, "release", {handle(ai::handle_taskforce, taskforce->id), arguments[1]});
        return none();
    });
    method("Release_Forces", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        stage(context, "release_all", {handle(ai::handle_taskforce, taskforce->id)});
        return none();
    });
    method("Collect_All_Free_Units", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1 && arguments.size() != 2)
            return fail("Collect_All_Free_Units expects zero or one category argument");
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        std::uint64_t mask = std::numeric_limits<std::uint64_t>::max();
        if (arguments.size() == 2) {
            const auto* category = as_text(arguments[1]);
            if (category == nullptr) return fail("Collect_All_Free_Units expects a category string");
            bool valid = false;
            mask = names_to_bits(*host, *category, valid);
            if (!valid || ai::split_names(*category, "|").empty())
                return fail("Collect_All_Free_Units has an unrecognized category");
        }
        // EX-12: preserve all 64 category bits across the staged command.
        stage(context, "collect", {handle(ai::handle_taskforce, taskforce->id), Value::text(std::to_string(mask))});
        return none();
    });
    method("Block_Goal_Proposal", [](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        stage(context, "block_proposal", {});
        return none();
    });
    // EX-55: remove the calling goal's holders, leaving other goals blocked.
    method("Unblock_Goal_Proposal", [](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        stage(context, "unblock_proposal", {});
        return none();
    });
    method("Are_All_Units_On_Free_Store", [host](BindingContext&, const ValueList& arguments) {
        const auto* taskforce = taskforce_of(*host, arguments[0]);
        const auto* plan = taskforce != nullptr && host->engine != nullptr ? host->engine->plan(taskforce->plan) : nullptr;
        return one(boolean(plan != nullptr && !plan->requires_production));
    });
    // FH-24 (#76): Activate_Ability(name, on) asks each of the TaskForce's units in turn, as the
    // unit call does (AB-44). Retail returns a block that finishes as the units' abilities do;
    // the M2 plans never block on it, so the remake returns nil.
    method("Activate_Ability", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        // WGCH-130/167: unnamed galactic activation uses each member's authored
        // ground abilities at its containing planet, including transported heroes.
        // Keep the request value-owned: the async outbox releases it to the
        // ordinary command barrier, where ownership and location are rechecked.
        if (arguments.size() == 1 && host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            const auto* plan = host->engine->plan(taskforce->plan);
            const auto* world = dynamic_cast<const ai::GalacticWorld*>(host->ai_world.get());
            if (!plan || !world) return none();
            for (const auto member : taskforce->units) {
                if (const auto planet = world->containing_planet(member))
                    context.issue_command("galactic.ground_ability", {handle(handle_player, plan->player),
                        handle(handle_game_object, member), handle(handle_game_object, *planet)});
            }
            return none();
        }
        if (arguments.size() < 2 || as_text(arguments[1]) == nullptr) return none();
        const std::string ability = upper(*as_text(arguments[1]));
        for (const sim::EntityId id : taskforce->units) {
            if (const ViewUnit* unit = host->view->find(id)) {
                const auto before = context.command_sequence();
                static_cast<void>(request_ability(context, *host, *unit, ability, arguments.size() >= 3 ? &arguments[2] : nullptr));
                // WAB-34: a member whose switch fails has finished at once, so a plan waiting for it goes on.
                if (context.command_sequence() == before)
                    stage(context, "ability_refused", {handle(ai::handle_taskforce, taskforce->id), handle(handle_game_object, id)});
            }
        }
        return none();
    });
    method("Fire_Special_Weapon", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 3 || as_text(arguments[1]) == nullptr)
            return fail("Fire_Special_Weapon expects a type name and an object target");
        const auto found = host->types_by_name.find(upper(*as_text(arguments[1])));
        if (found == host->types_by_name.end()) return fail("Fire_Special_Weapon: unknown type");
        const ViewUnit* target = destination_object(*host, arguments[2]);
        if (as_handle(arguments[2], handle_game_object) == nullptr &&
            as_handle(arguments[2], ai::handle_ai_target) == nullptr)
            return fail("Fire_Special_Weapon: expected an object or AI target");
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        const ai::Plan* plan = taskforce != nullptr ? host->engine->plan(taskforce->plan) : nullptr;
        // WSW-41: unavailable weapon/permission/category answers false, successful fire its handle.
        if (plan == nullptr || target == nullptr || !found->second->space_special_weapon) return one(boolean(false));
        for (const sim::EntityId member : taskforce->units) {
            const ViewUnit* source = host->view->find(member);
            if (source == nullptr || source->type != found->second->type_id ||
                !planetary_fire_ready(*host, *source, *target, plan->player)) continue;
            issue_special_fire(context, *source, *target, plan->player, tactical::SpecialFireAdmission::ai_taskforce);
            return one(handle(handle_game_object, source->id));
        }
        return one(boolean(false));
    });
    // WTA-23: Enable_Attack_Positioning(on) sets the members' attack-positioning flag (Lua truth).
    method("Enable_Attack_Positioning", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        const Value* flag = arguments.size() >= 2 ? &arguments[1] : nullptr;
        const bool on = flag != nullptr && !std::holds_alternative<std::monostate>(flag->data)
            && !(std::holds_alternative<bool>(flag->data) && !std::get<bool>(flag->data));
        stage(context, "attack_positioning", {handle(ai::handle_taskforce, taskforce->id), boolean(on)});
        return none();
    });
    // WTA-21 (debug build ETA-09): Set_Targeting_Priorities(set[, filter]) takes one or two arguments. An unknown set name is a
    // script error, and so is a filter that is neither a category mask nor a type name. At the commit every member whose type
    // matches the filter (a squadron is judged by its first craft's type) takes the set as an override of its type's set.
    method("Set_Targeting_Priorities", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2 && arguments.size() != 3)
            return fail("Set_Targeting_Priorities expects a targeting set name and an optional filter");
        const auto* name = as_text(arguments[1]);
        if (name == nullptr) return fail("Set_Targeting_Priorities expects a targeting set name");
        const auto set = host->setup.content.priority_sets.find(upper(*name));
        if (set == host->setup.content.priority_sets.end()) return script_error_exit(context, "Set_Targeting_Priorities -- unknown targeting priority set " + *name);
        std::string kind = "none", filter;
        if (arguments.size() == 3) {
            const auto* text = as_text(arguments[2]);
            if (text == nullptr) return fail("Set_Targeting_Priorities expects a category or type name filter");
            bool valid = false;
            const auto mask = names_to_bits(*host, *text, valid);
            if (valid && !ai::split_names(*text, "|").empty()) {
                kind = "mask";
                filter = std::to_string(mask);
            } else if (host->types_by_name.contains(upper(*text))) {
                kind = "type";
                filter = upper(*text);
            } else {
                return fail("Set_Targeting_Priorities -- unknown filter " + *text);
            }
        }
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr) return none();
        stage(context, "targeting_priorities", {handle(ai::handle_taskforce, taskforce->id),
            number(LuaNumber(static_cast<std::int64_t>(set->second))), Value::text(kind), Value::text(filter)});
        return none();
    });
    // WTA-24: the TaskForce form locks the current movement of each member that takes a lock (an AI player's mobile object
    // that is not locked yet); the others are left alone. Unverified in the debug build (U-03): whether the original
    // raises for a member that refuses.
    method("Lock_Current_Orders", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::TaskForce* taskforce = taskforce_of(*host, arguments[0]);
        if (taskforce == nullptr || host->engine == nullptr) return none();
        for (const sim::EntityId member : taskforce->units) {
            if (host->engine->order_lock_check(member) != ai::OrderLockCheck::ok) continue;
            context.issue_command(std::string(ai::verb_ai), {Value::text("lock_orders"), handle(handle_game_object, member)});
        }
        return none();
    });
}

// Only the creating instance can see a request before its ordered commit.
// The read view cannot expose other players' pending writes (WGA-498/499).
core::Result<std::optional<ai::DesireRequest>> staged_desire_request(
    BindingContext& context, const ai::Engine& engine, std::uint64_t block) {
    const auto commands = context.staged_commands();
    context.charge_host_work(commands.size());
    for (auto at = commands.rbegin(); at != commands.rend(); ++at) {
        if (at->issuer != context.instance()) return core::Result<std::optional<ai::DesireRequest>>::failure(
            make_error(authoritative::codes::invalid_request, "staged command view contains another instance"));
        if (at->verb != ai::verb_ai || ai::block_id(at->issuer, at->sequence) != block || at->arguments.size() != 6) continue;
        const auto& args = at->arguments;
        if (std::get<std::string>(args[0].data) != "galactic_desire") continue;
        const auto* player = as_handle(args[1], handle_player);
        const auto* target = as_handle(args[3], ai::handle_ai_target);
        const auto request = engine.make_desire_request(static_cast<tactical::PlayerId>(player->id),
            std::get<std::string>(args[2].data), target->id, std::get<Real>(args[4].data), std::get<Real>(args[5].data));
        if (!request) return core::Result<std::optional<ai::DesireRequest>>::failure(request.error());
        return core::Result<std::optional<ai::DesireRequest>>::success(request.value());
    }
    return core::Result<std::optional<ai::DesireRequest>>::success({});
}

void register_blocks(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    const auto method = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(ai::handle_block, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // EX-20: staged production may already be finished. A movement block also ends when its TaskForce has no units left.
    method("IsFinished", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const Handle* found = as_handle(arguments[0], ai::handle_block);
        const ai::Block* block = found == nullptr || host->engine == nullptr ? nullptr : host->engine->block(found->id);
        std::optional<ai::DesireRequest> pending;
        if (found && !block && host->engine) {
            auto request = staged_desire_request(context, *host->engine, found->id);
            if (!request) return core::Result<ValueList>::failure(request.error());
            pending = std::move(request).value();
        }
        const auto* request = block && block->desire_request ? &*block->desire_request : pending ? &*pending : nullptr;
        if (request) {
            const auto* proposal = host->engine->proposed_desire_goal(*request);
            if (proposal) stage(context, "galactic_desire_poll", {arguments[0], Value::text(std::to_string(proposal->id))});
            return one(boolean(proposal || host->engine->frame() >= request->expiry));
        }
        if (block == nullptr) return one(boolean(found != nullptr && staged_production_finished(context, *host, found->id)));
        if (block->kind == ai::Block::Kind::galactic_starbase) {
            const auto level = context.query_immediate("galactic.starbase_level", {handle(handle_game_object, block->destination_object)});
            if (!level) return level;
            if (level.value().size() != 1 || !std::get_if<LuaNumber>(&level.value()[0].data)) return fail("WaitForStarbase lost its base reader");
            return one(boolean(std::get<LuaNumber>(level.value()[0].data) >= LuaNumber(block->side)));
        }
        if (block->kind == ai::Block::Kind::galactic_invade && block->galactic_request) {
            const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host->galactic_execution.get());
            const auto* invasion = actions ? actions->invasion_status(block->galactic_request) : nullptr;
            // Absent from the world: still coming while the lane holds it, otherwise refused, a finished (failed) invasion.
            if (!invasion) return actions ? one(boolean(!actions->invasion_pending(block->galactic_request)))
                                          : fail("invasion block requires its native action owner");
            if (invasion->state == sim::galactic::GalacticSession::NativeInvasion::State::completed)
                stage(context, "galactic_retire_invasion", {arguments[0]});
            return one(boolean(invasion->state == sim::galactic::GalacticSession::NativeInvasion::State::completed));
        }
        if (block->galactic_request) {
            const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host->galactic_execution.get());
            if (!actions || !actions->movements().contains(block->galactic_request)) return fail("galactic block lost its native movement owner");
            const auto& movement = actions->movements().at(block->galactic_request);
            if (!movement.finished) stage(context, "galactic_poll", {arguments[0]});
            return one(boolean(movement.finished || !movement.actor || !actions->movement_actor_exists(movement.actor)));
        }
        bool finished = block->finished;
        if (block->kind == ai::Block::Kind::move) {
            const ai::TaskForce* taskforce = host->engine->taskforce(block->taskforce);
            finished = finished || taskforce == nullptr || taskforce->units.empty();
        }
        return one(boolean(finished));
    });
    method("Result", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const Handle* found = as_handle(arguments[0], ai::handle_block);
        const ai::Block* block = found == nullptr || host->engine == nullptr ? nullptr : host->engine->block(found->id);
        if (!block) return found && staged_production_finished(context, *host, found->id) ? one(boolean(true)) : none();
        if (block->kind == ai::Block::Kind::produce && block->finished) return one(boolean(true));
        if (block->kind == ai::Block::Kind::galactic_starbase || block->kind == ai::Block::Kind::galactic_desire) return none();
        if (block->kind == ai::Block::Kind::galactic_invade && !block->galactic_request) return one(boolean(block->result));
        if (block->kind == ai::Block::Kind::galactic_invade && block->galactic_request) {
            const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host->galactic_execution.get());
            const auto* invasion = actions ? actions->invasion_status(block->galactic_request) : nullptr;
            // A refused (or not yet applied) invasion has no success.
            if (!invasion) return actions ? one(boolean(false)) : fail("invasion result requires its native action owner");
            return one(boolean(invasion->success));
        }
        const bool galactic = host->ai_world && host->ai_world->goal_mode() == "GALACTIC";
        if (galactic && (block->kind == ai::Block::Kind::move || block->kind == ai::Block::Kind::galactic_land
            || block->kind == ai::Block::Kind::galactic_launch || block->kind == ai::Block::Kind::galactic_form)) {
            auto actor = block->galactic_actor;
            if (block->galactic_request) {
                const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host->galactic_execution.get());
                if (!actions || !actions->movements().contains(block->galactic_request)) return fail("galactic result lost its native movement owner");
                actor = actions->movements().at(block->galactic_request).actor;
            }
            return actor ? one(handle(handle_game_object, actor)) : none();
        }
        if (block->kind == ai::Block::Kind::move) return none();
        if (block->kind == ai::Block::Kind::ambush) return one(boolean(block->ready));
        return one(boolean(block->result));
    });
}

void register_targets(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    const auto method = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(ai::handle_ai_target, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    method("Get_Game_Object", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::Target* target = target_of(*host, arguments[0]);
        if (target == nullptr || target->object == 0 || host->view->find(target->object) == nullptr) return none();
        return one(handle(handle_game_object, target->object));
    });
    method("Is_Valid", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const ai::Target* target = target_of(*host, arguments[0]);
        return one(boolean(target != nullptr && (target->object == 0 || host->view->find(target->object) != nullptr)));
    });
    method("Get_Position", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const auto position = position_of(*host, arguments[0]);
        if (!position) return none();
        return one(position_object(*position));
    });
    // The stock evaluators measure from their Target (GetDistanceToNearestSpaceField, EX-51): the
    // distance from the target's object or region centre to an object, AI target, TaskForce or position.
    method("Get_Distance", [host](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() < 2) return none();
        const auto origin = position_of(*host, arguments[0]);
        if (!origin) return none();
        const auto other = position_of(*host, arguments[1]);
        if (!other) return fail("Get_Distance: parameter 1 is not a live object or a position");
        const auto length = distance(*origin, *other);
        if (!length) return fail("Get_Distance: distance out of range");
        return one(number(numeric::from_fixed(*length)));
    });
}

// DT-03 FindDeadlyEnemy(taskforce | object | AI target of an object).
core::Result<ValueList> find_deadly_enemy(const Host& host, BindingContext& context, const ValueList& arguments) {
    if (arguments.size() != 1 && arguments.size() != 3) return script_error_exit(context, "FindDeadlyEnemy - invalid number of parameters.");
    if (host.engine == nullptr) {
        context.report(authoritative::codes::unsupported_api, "FindDeadlyEnemy returned nil: the goal system is not hosted");
        return none();
    }
    std::vector<sim::EntityId> objects;
    if (const ai::TaskForce* taskforce = taskforce_of(host, arguments[0])) {
        objects = taskforce->units;
    } else if (const ai::Target* target = target_of(host, arguments[0])) {
        if (target->object != 0) objects.push_back(target->object);
    } else if (const ViewUnit* unit = live_object(host, arguments[0])) {
        objects.push_back(unit->id);
    } else if (arguments.size() == 1) {
        return script_error_exit(context, "FindDeadlyEnemy - invalid type for parameter 1. Expected taskforce or AI ship target location.");
    }
    const sim::EntityId enemy = host.engine->deadly_enemy(objects);
    if (enemy == 0) return none();
    return one(handle(handle_game_object, enemy));
}

// Project_By_Unit_Range(object, position): the position moved on, away from the object, by the
// object's reach (its Targeting_Max_Attack_Distance or its longest live weapon hardpoint),
// clamped to the map.
core::Result<ValueList> project_by_unit_range(const Host& host, BindingContext& context, const ValueList& arguments) {
    if (arguments.size() != 2) return script_error_exit(context, "Project_By_Unit_Range -- invalid number of parameters.  Expected 2");
    if (as_handle(arguments[0], handle_game_object) == nullptr) {
        return script_error_exit(context, "Project_By_Unit_Range -- invalid type for parameter 1.  Expected game object.");
    }
    const ViewUnit* unit = live_object(host, arguments[0]);
    if (unit == nullptr) return none();
    const auto position = position_of(host, arguments[1]);
    if (!position) return script_error_exit(context, "Project_By_Unit_Range -- unable to extract a position from parameter 2.");
    const Real px = numeric::from_fixed(position->x), py = numeric::from_fixed(position->y), pz = numeric::from_fixed(position->z);
    const Real dx = px - numeric::from_fixed(unit->position.x);
    const Real dy = py - numeric::from_fixed(unit->position.y);
    const Real dz = pz - numeric::from_fixed(unit->position.z);
    if (dx == Real{} && dy == Real{} && dz == Real{}) {
        context.report(authoritative::codes::unsupported_api, "Project_By_Unit_Range -- unable to project: positions are identical.");
        return none();
    }
    const Real length = ai::square_root(ai::to_single(dx * dx + dy * dy + dz * dz));
    const ViewUnit* leader = unit;
    if (unit->container) {
        leader = nullptr;
        for (const sim::EntityId member : unit->members) {
            if ((leader = host.view->find(member)) != nullptr) break;
        }
    }
    if (leader == nullptr) return one(position_value(*position));
    const AiType* type = host.type(leader->type);
    Real reach = type == nullptr ? Real{} : type->max_attack_distance;
    if (type != nullptr) {
        for (const AiWeapon& weapon : type->weapons) {
            const bool destroyed = weapon.hardpoint < leader->hardpoint_destroyed.size() && leader->hardpoint_destroyed[weapon.hardpoint];
            if (weapon.destroyable && destroyed) continue;
            if (reach < weapon.range) reach = weapon.range;
        }
    }
    Real x = ai::to_single(px + reach * ai::to_single(dx / length));
    Real y = ai::to_single(py + reach * ai::to_single(dy / length));
    const Real z = ai::to_single(pz + reach * ai::to_single(dz / length));
    if (host.setup.bounds) {
        const AiBounds& bounds = *host.setup.bounds;
        x = std::clamp(x, bounds.left, bounds.right);
        y = std::clamp(y, bounds.bottom, bounds.top);
    }
    std::vector<Value> out{number(x), number(y), number(z)};
    return one(Value{std::move(out)});
}

// FT-07/13: a single policy; manager selection is independent of source.
enum class TargetReach { friendly, ignore_threat, enemy_destination, enemy_undefended, single_hop,
    any, no_threat, low, medium, high, any_threat };
std::optional<TargetReach> target_reach(std::string_view text) {
    const std::string name = ai::upper_case(ai::trimmed(text));
    static const std::map<std::string, TargetReach, std::less<>> names{
        {"FRIENDLY_ONLY", TargetReach::friendly}, {"FRIENDLY_IGNORE_THREAT", TargetReach::ignore_threat},
        {"ENEMY_DESTINATION", TargetReach::enemy_destination}, {"ENEMY_UNDEFENDED", TargetReach::enemy_undefended},
        {"SINGLE_HOP_DISCONNECTED", TargetReach::single_hop}, {"ANY", TargetReach::any},
        {"NO_THREAT", TargetReach::no_threat}, {"LOW_THREAT", TargetReach::low},
        {"MEDIUM_THREAT", TargetReach::medium}, {"HIGH_THREAT", TargetReach::high},
        {"ANY_THREAT", TargetReach::any_threat}};
    const auto found = names.find(name);
    return found == names.end() ? std::nullopt : std::optional{found->second};
}
bool galactic_reach(TargetReach reach) { return reach <= TargetReach::any; }

// FT-08/09/15: decoded execution cost is only a reachability gate; never a score.
Real target_path_cost(const ai::FindTargetPath& path, TargetReach reach, const ai::Constants& constants) {
    const Real unreachable = ai::to_single(ai::real(1000000000000000000LL));
    if (!path.source_valid || (path.service == ai::FindTargetService::land && galactic_reach(reach))) return unreachable;
    if (path.same_target && path.service == ai::FindTargetService::galactic) return Real{};
    const Real strict = path.service == ai::FindTargetService::galactic
        ? ai::to_single(ai::real(1) / ai::real(10000)) : Real{};
    Real tolerance = strict;
    switch (reach) {
    case TargetReach::ignore_threat: case TargetReach::any: case TargetReach::any_threat: tolerance = unreachable; break;
    case TargetReach::low: tolerance = ai::to_single(constants.low_threat_tolerance); break;
    case TargetReach::medium: tolerance = ai::to_single(constants.medium_threat_tolerance); break;
    case TargetReach::high: tolerance = ai::to_single(constants.high_threat_tolerance); break;
    default: break;
    }
    const Real threat = path.empty ? ai::real(6553500)
        : ai::to_single(reach == TargetReach::single_hop ? path.prefix_threat : path.threat);
    if (!(threat <= tolerance)) return unreachable;
    return path.empty ? ai::to_single(ai::real(65535) / ai::real(10)) : ai::to_single(path.distance);
}

// FT-01..09/12..15: selected-manager goal targets, optional resolved source,
// execution-path safety, perception evaluation, source radius, then score draw.
core::Result<ValueList> find_target(const Host& host, BindingContext& context, const ValueList& arguments, bool reachable) {
    if (host.engine == nullptr && !(reachable && host.find_target_queries)) {
        if (reachable) return fail("FindTarget -- selected manager is unavailable");
        context.report(authoritative::codes::unsupported_api, "FindTarget returned nil: the goal system is not hosted");
        return none();
    }
    if ((reachable && (arguments.size() < 4 || arguments.size() > 7))
        || (!reachable && (arguments.size() < 4 || arguments.size() > 5)))
        return script_error_exit(context, "FindTarget -- invalid number of parameters");
    const ai::TaskForce* taskforce = reachable ? nullptr : taskforce_of(host, arguments[0]);
    tactical::PlayerId player{};
    if (taskforce != nullptr) {
        if (const ai::Plan* plan = host.engine->plan(taskforce->plan)) player = plan->player;
    } else if (reachable) {
        const Handle* owner = as_handle(arguments[0], handle_player);
        if (!owner || owner->id > std::numeric_limits<tactical::PlayerId>::max()) return fail("FindTarget -- invalid player");
        player = static_cast<tactical::PlayerId>(owner->id);
    } else return script_error_exit(context, "FindTarget -- Parameter 1 is not a valid taskforce.");
    const std::string* function = as_text(arguments[1]);
    const std::string* flag_text = as_text(arguments[2]);
    if (!function || !flag_text) return fail("FindTarget -- invalid function or application");
    std::set<std::string> flags;
    for (const std::string& name : ai::split_names(*flag_text, "|")) flags.insert(upper(name));
    const ai::Engine* engine = host.engine;
    // RS-01, L-61 (debug build): an unknown perception name on the plain form is a script error, whatever the targets.
    if (!reachable && !engine->data().equations.find(*function))
        return script_error_exit(context, "FindTarget -- unrecognized perception function " + *function + ".");
    std::optional<TargetReach> reach;
    if (reachable) {
        const auto* text = as_text(arguments[3]);
        if (!text || !(reach = target_reach(*text))) return fail("FindTarget -- unknown reach policy");
        const auto selected = galactic_reach(*reach) ? ai::FindTargetManager::galactic : ai::FindTargetManager::current;
        engine = host.find_target_queries ? host.find_target_queries->manager(selected)
            : (selected == ai::FindTargetManager::current ? host.engine : nullptr);
        if (!engine) return fail("FindTarget -- selected manager is unavailable");
        static const std::set<std::string> applications{"ENEMY", "FRIENDLY", "NEUTRAL", "TACTICAL_LOCATION",
            "ENEMY_UNIT", "FRIENDLY_UNIT", "ENEMY_STRUCTURE", "FRIENDLY_STRUCTURE",
            "ENEMY_BUILD_PAD", "FRIENDLY_BUILD_PAD", "ENEMY_REINFORCEMENT_POINT", "FRIENDLY_REINFORCEMENT_POINT"};
        if (flags.empty() || !std::all_of(flags.begin(), flags.end(), [](const auto& flag) { return applications.contains(flag); }))
            return fail("FindTarget -- unknown or global application");
        if (!engine->target_list(player)) return fail("FindTarget -- player has no AI manager");
        if (!engine->data().equations.find(*function)) return fail("FindTarget -- unknown perception function");
    }
    Real ratio{};
    const std::size_t probability_index = reachable ? 4 : 3;
    if (arguments.size() > probability_index) {
        const auto* probability = std::get_if<LuaNumber>(&arguments[probability_index].data);
        if (!probability || !(Real{} < *probability && *probability <= ai::real(1)))
            return fail("FindTarget -- probability must be in (0, 1]");
        ratio = ai::to_single(ai::to_single(ai::real(1) / ai::to_single(*probability)) - ai::real(1));
    }
    const auto* selected_view = engine->completed_view();
    const ai::Target* source = nullptr;
    if (reachable && arguments.size() > 5) {
        if (const Handle* value = as_handle(arguments[5], ai::handle_ai_target)) {
            source = engine->target(value->id);
            if (!source || (source->object && (!selected_view || !selected_view->find(source->object))))
                return fail("FindTarget -- invalid source target");
        } else if (const Handle* object_source = as_handle(arguments[5], handle_game_object)) {
            if (!selected_view || !selected_view->find(object_source->id)) return fail("FindTarget -- invalid source object");
            source = host.find_target_queries ? host.find_target_queries->source_target(*engine, object_source->id)
                : engine->target_of_object(object_source->id);
        } else return fail("FindTarget -- source must be a live object or AI target");
    }
    Real max_distance{};
    const std::size_t distance_index = reachable ? 6 : 4;
    if (arguments.size() > distance_index) {
        const auto* distance = std::get_if<LuaNumber>(&arguments[distance_index].data);
        if (!distance) return fail("FindTarget -- distance must be numeric");
        const Real single = ai::to_single(*distance);
        max_distance = ai::to_single(single * single);
    }
    const auto* targets = engine->target_list(player);
    if (!targets) return none();
    const auto target_position = [selected_view](const ai::Target& target) -> std::optional<math::Vec3> {
        if (!target.object) return point(target.x, target.y);
        const auto* unit = selected_view ? selected_view->find(target.object) : nullptr;
        return unit ? std::optional{unit->position} : std::nullopt;
    };
    const auto source_position = source ? target_position(*source) : std::optional<math::Vec3>{};
    const math::Vec3 origin = taskforce ? taskforce_position(host, *taskforce) : source_position.value_or(math::Vec3{});
    const Real unreachable = ai::to_single(ai::real(1000000000000000000LL));
    const auto in_radius = [&](const ai::Target& target) {
        if (!(taskforce || source) || max_distance == Real{}) return true;
        const auto position = target_position(target);
        if (!position) return false;
        Real dx = numeric::from_fixed(origin.x) - numeric::from_fixed(position->x);
        Real dy = numeric::from_fixed(origin.y) - numeric::from_fixed(position->y);
        Real dz = numeric::from_fixed(origin.z) - numeric::from_fixed(position->z);
        if (!reachable) return !(max_distance < ai::to_single(dx * dx + dy * dy + dz * dz));
        dx = ai::to_single(dx); dy = ai::to_single(dy); dz = ai::to_single(dz);
        const Real square = ai::to_single(ai::to_single(ai::to_single(dx * dx) + ai::to_single(dy * dy)) + ai::to_single(dz * dz));
        return !(max_distance < square);
    };
    // #9731: a call the scheduler may suspend scores under a request scope. A Script_ evaluator term, which the partitioned
    // service cannot run (PE-29), then raises the scope instead of refusing, and the call asks for the serial round before it
    // counts, reports, draws or stages anything; the scheduler runs this same binding again there, evaluators admitted.
    std::optional<SerialRequestScope> serial_request;
    if (context.serial_continuation_eligible()) serial_request.emplace();
    std::vector<const ai::Target*> candidates;
    std::vector<Real> scores;
    std::size_t unavailable{};
    for (const auto id : *targets) {
        const ai::Target* target = engine->target(id);
        if (!engine->target_matches(player, flags, target)) continue;
        if (reachable && source && host.find_target_queries) {
            const auto path = host.find_target_queries->execution_path(*engine, player, *source, *target);
            if (path && target_path_cost(*path, *reach, engine->data().constants) == unreachable) continue;
        }
        // Preserve plain FindTarget's early radius optimization; FT-06 places
        // the reachable form's source-radius test after perception evaluation.
        if (!reachable && !in_radius(*target)) continue;
        const auto score = engine->evaluate(*function, player, target);
        if (serial_request && serial_request->raised()) {
            context.request_serial();
            return none();
        }
        if (!score) { ++unavailable; continue; }
        // FT-06: only the radius test of a scored candidate reads the source, so a missing one is a fault here and not before.
        if (reachable && max_distance != Real{} && !source_position) {
            const Handle* named = arguments.size() > 5 ? as_handle(arguments[5], handle_game_object) : nullptr;
            const auto* unit = named && selected_view ? selected_view->find(named->id) : nullptr;
            const AiType* type = unit ? host.type(unit->type) : nullptr;
            return fail("FindTarget -- nonzero distance requires a source target" + (type ? " (" + type->name + " has none)" : std::string{}));
        }
        if (reachable && !in_radius(*target)) continue;
        candidates.push_back(target);
        scores.push_back(*score);
    }
    if (unavailable != 0) context.report(authoritative::codes::unsupported_api,
        "FindTarget(" + *function + ") skipped " + std::to_string(unavailable) + " candidates: perception unavailable");
    const auto chosen = ai::choose_target(scores, ratio, [&context] {
        return ai::real(static_cast<std::int64_t>(context.random().next_below(std::uint64_t{1} << 24))) /
            ai::real(std::int64_t{1} << 24);
    });
    if (!chosen) return none();
    const ai::Target* answer = candidates[*chosen];
    if (answer->object != 0) {
        if (!selected_view || selected_view->find(answer->object) == nullptr) return none();
        if (!reachable) return one(handle(handle_game_object, answer->object));
    }
    return one(handle(ai::handle_ai_target, answer->id));
}

std::uint64_t names_to_bits(const Host& host, const std::string& text, bool& ok) {
    std::uint64_t bits = 0;
    ok = true;
    std::string current;
    const auto flush = [&] {
        std::string name;
        for (const char character : current) {
            if (character != ' ' && character != '\t') name.push_back(character);
        }
        current.clear();
        if (name.empty()) return;
        const auto found = host.setup.content.categories.find(upper(name));
        if (found == host.setup.content.categories.end()) {
            ok = false;
            return;
        }
        bits |= found->second;
    };
    for (const char character : text) {
        if (character == '|') {
            flush();
        } else {
            current.push_back(character);
        }
    }
    flush();
    return bits;
}

void register_functions(ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    const auto add = [&](std::string_view name, Binding binding) {
        if (name == "FindTarget" || name == "FindTarget.Reachable_Target") {
            binding = [host, name = std::string(name), call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
                if (host->in_object_turn) return fail_turn_read("object turn dynamic-read tripwire: " + name);
                return call(context, arguments);
            };
        }
        // Lookups inside the call see the caller's own staged creations.
        binding = [call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            const PendingScope scope(context);
            return call(context, arguments);
        };
        if (auto added = scripts.register_binding(name, std::move(binding)); !added) errors.push_back(added.error());
    };
    register_story_plot_bindings(scripts, host, errors); // Get_Story_Plot (#5495)
    // GAR-03: exactly two arguments, inclusive numeric bounds, then truncate.
    add("WaitForStarbase", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2) return fail("WaitForStarbase expects a planet and level");
        const auto* planet = as_handle(arguments[0], handle_game_object);
        const auto* world = dynamic_cast<const ai::GalacticWorld*>(host->ai_world.get());
        if (!planet || !world || world->containing_planet(planet->id) != planet->id)
            return fail("WaitForStarbase parameter 1 must be a live planet");
        const auto* level = std::get_if<LuaNumber>(&arguments[1].data);
        if (!level || !(*level >= LuaNumber(0) && *level <= LuaNumber(5)))
            return fail("WaitForStarbase parameter 2 must be a number between 0 and 5");
        if (!host->engine || !host->engine->plan_of_instance(context.instance())) return fail("WaitForStarbase requires a live plan");
        const auto sequence = context.command_sequence();
        stage(context, "galactic_starbase", {arguments[0], number(LuaNumber(ai::truncate(*level)))});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    add("GiveDesireBonus", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        // WGA-497..500: proposal-search block; creation never changes desire.
        if (arguments.size() != 5) return fail("GiveDesireBonus expects a player, goal, target, bonus and duration");
        const auto* player = as_handle(arguments[0], handle_player);
        const auto* goal = std::get_if<std::string>(&arguments[1].data);
        const auto* target = as_handle(arguments[2], ai::handle_ai_target);
        const auto* object = as_handle(arguments[2], handle_game_object);
        const auto* bonus = std::get_if<Real>(&arguments[3].data);
        const auto* duration = std::get_if<Real>(&arguments[4].data);
        if (!host->engine || !player || !goal || !bonus || !duration
            || player->id > std::numeric_limits<tactical::PlayerId>::max()
            || !host->players.contains(static_cast<tactical::PlayerId>(player->id))
            || !host->engine->data().goals.contains(ai::upper_case(*goal))
            || (!target && !object) || (target && !host->engine->target(target->id))
            || (object && !host->engine->target_of_object(object->id)))
            return fail("GiveDesireBonus requires a registered player, goal and live AI target");
        const auto* plan = host->engine->plan_of_instance(context.instance());
        if (!plan || !host->engine->galactic_goal(plan->player, plan->goal)) {
            context.report(authoritative::codes::unsupported_api,
                "GiveDesireBonus requires a retained galactic plan owner");
            return none();
        }
        const auto target_id = target ? target->id : host->engine->target_of_object(object->id)->id;
        const auto request = host->engine->make_desire_request(static_cast<tactical::PlayerId>(player->id), *goal,
            target_id, *bonus, *duration);
        if (!request) return core::Result<ValueList>::failure(request.error());
        const auto sequence = context.command_sequence();
        stage(context, "galactic_desire", {arguments[0], Value::text(request.value().goal_type),
            handle(ai::handle_ai_target, target_id), number(request.value().bonus), number(ai::to_single(*duration))});
        return one(handle(ai::handle_block, ai::block_id(context.instance(), sequence)));
    });
    add("FindDeadlyEnemy", [host](BindingContext& context, const ValueList& arguments) {
        return find_deadly_enemy(*host, context, arguments);
    });
    add("Project_By_Unit_Range", [host](BindingContext& context, const ValueList& arguments) {
        return project_by_unit_range(*host, context, arguments);
    });
    // L-54 forms/ranges; GR-01: all GameRandom forms draw on the instance's own
    // seeded stream (fidelity list: the retail synchronized generator is shared by the game).
    const Binding random_forms = [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return game_random::no_argument_draw(context);
        const std::size_t count = std::min<std::size_t>(arguments.size(), 2); // RGC-195: later arguments are not read
        std::int32_t a = 0, b = 0;
        bool invalid = false;
        for (std::size_t index = 0; index < count; ++index) {
            const auto* value = std::get_if<LuaNumber>(&arguments[index].data);
            if (value == nullptr) {
                context.report(authoritative::codes::invalid_request, "GameRandom expects numbers");
                invalid = true;
            }
            // RGC-195: a non-number second argument draws over 0 to the first number.
            // Out-of-int32 numeric bounds follow LuaNumber's INT32_MIN conversion;
            // its use for this API is inferred, not an independently observed L-54 rule.
            const auto bound = value == nullptr ? 0 : static_cast<std::int32_t>(*value);
            if (count == 2 && index == 0) a = bound;
            else b = bound;
        }
        if (!std::holds_alternative<LuaNumber>(arguments[0].data)) return game_random::no_argument_draw(context); // RGC-195
        const std::int64_t lo = std::min(a, b), hi = std::max(a, b);
        if (lo == hi && !invalid) return one(number(LuaNumber(lo)));
        // L-54: supplied ranges have at most 32766 steps.
        std::int64_t steps = hi - lo;
        if (steps > 32766) {
            context.report(authoritative::codes::invalid_request, "GameRandom range exceeds 32766 steps; clamped");
            steps = 32766;
        }
        const std::uint64_t span = static_cast<std::uint64_t>(steps) + 1U;
        return one(number(LuaNumber(lo + static_cast<std::int64_t>(context.random().next_below(span)))));
    };
    add("GameRandom", random_forms);
    // RGC-195/199: a battle script's GameRandom.Free_Random takes GameRandom's forms and draws on the same stream (the
    // original's free stream leaves the game stream alone; in single player either is safe, RGC-199). That holds for a first
    // argument that is no number too: a battle's instance has this one stream only.
    if (auto added = scripts.register_free_random(random_forms); !added) errors.push_back(added.error());
    // Create_Position(x, y, z): the retail global takes three numbers (fewer is one script error, a non-number among
    // the first three another; extra arguments are ignored) and answers a position wrapper holding them as floats.
    add("Create_Position", [](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() < 3) return fail("Create_Position: Expected 3 float parameters.");
        const auto* x = std::get_if<LuaNumber>(&arguments[0].data);
        const auto* y = std::get_if<LuaNumber>(&arguments[1].data);
        const auto* z = std::get_if<LuaNumber>(&arguments[2].data);
        if (x == nullptr || y == nullptr || z == nullptr) return fail("Create_Position: Invalid parameter, expected 3 floats.");
        return one(position_handle(*x, *y, *z));
    });
    add("GameRandom.Get_Float", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() > 2) return fail("GameRandom.Get_Float expects zero, one or two numbers");
        LuaNumber low(0), high(1);
        bool invalid = false;
        for (std::size_t index = 0; index < arguments.size(); ++index) {
            const auto* value = std::get_if<LuaNumber>(&arguments[index].data);
            if (value == nullptr) {
                context.report(authoritative::codes::invalid_request, "GameRandom.Get_Float expects numbers");
                invalid = true;
            }
            // L-54: a non-number second argument draws over 0 to the first number.
            const LuaNumber bound = value == nullptr ? LuaNumber(0) : *value;
            if (arguments.size() == 2 && index == 0) low = bound;
            else high = bound;
        }
        // L-54: a non-number first argument draws over 0 to 1, whatever follows.
        if (!arguments.empty() && !std::holds_alternative<LuaNumber>(arguments[0].data)) { low = LuaNumber(0); high = LuaNumber(1); }
        // Inferred/unverified from the shared range path: floats swap reversed
        // bounds and return a valid equal bound without consuming a draw.
        if (high < low) std::swap(low, high);
        if (low == high && !invalid) return one(number(low));
        const std::uint64_t draw = context.random().next_below(std::uint64_t{1} << 15);
        return one(number(low + (high - low) * LuaNumber(draw) / LuaNumber(32767)));
    });
    add("Find_All_Objects_Of_Type", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        // RGC-112/113: filters are recognized in order and intersect; a player
        // may appear alone or on either side of the name/type filter.
        const Handle* player = nullptr;
        std::optional<sim::tactical::TypeId> type;
        std::optional<std::uint64_t> categories, properties;
        const auto unrestricted = [](const std::optional<std::uint64_t> bits) {
            return !bits || *bits == std::numeric_limits<std::uint64_t>::max();
        };
        const auto mask = [](const auto& names, const std::string& text) -> std::optional<std::uint64_t> {
            std::uint64_t bits = 0;
            std::string name;
            bool valid = true;
            const auto flush = [&] {
                const auto found = names.find(upper(name));
                if (name.empty() || found == names.end()) valid = false;
                else bits |= found->second;
                name.clear();
            };
            for (const char ch : text) {
                if (ch == '|') flush();
                else if (ch != ' ' && ch != '\t') name.push_back(ch);
            }
            flush();
            return valid ? std::optional<std::uint64_t>{bits} : std::nullopt;
        };
        std::size_t filter_index = 0;
        for (const auto& argument : arguments) {
            ++filter_index;
            if (const auto* owner = as_handle(argument, handle_player)) { player = owner; continue; }
            if (const auto* wrapped = as_handle(argument, handle_type); wrapped != nullptr && !type) {
                if (const auto* info = host->type(wrapped->id)) { type = info->type_id; continue; }
            }
            if (const auto* name = as_text(argument)) {
                if (unrestricted(properties)) {
                    properties = mask(host->setup.content.properties, *name);
                    if (properties) continue;
                }
                if (unrestricted(categories)) {
                    categories = mask(host->setup.content.categories, *name);
                    if (categories) continue;
                }
                if (!type) {
                    const auto key = upper(*name);
                    const auto found = host->types_by_name.find(key);
                    if (found != host->types_by_name.end()) { type = found->second->type_id; continue; }
                    if (const auto& names = host->setup.content.catalog_types) {
                        const auto registered = std::lower_bound(names->begin(), names->end(), key,
                            [](const auto& entry, const std::string& value) { return entry.first < value; });
                        if (registered != names->end() && registered->first == key) { type = registered->second; continue; }
                    }
                }
            }
            // RS-01, L-61 (debug build): an unresolved filter is a script error, reported by position.
            return script_error_exit(context, "FindAllObjectsOfType -- unknown filter parameter " + std::to_string(filter_index) + ".");
        }
        if (player == nullptr && !type && unrestricted(categories) && unrestricted(properties))
            return script_error_exit(context, "FindAllObjectsOfType -- Expected a filter parameter.");
        // The scan visits every unit of the view whatever the filters keep, so it is charged by the units visited.
        context.charge_host_work(host->view->units.size());
        std::vector<Value> out;
        const auto keep = [&](const ViewUnit& unit) {
            if (player != nullptr && unit.owner != player->id) return;
            const AiType* info = host->type(unit.type);
            // RGC-113a: a squadron with a Create_Team_Type container answers by the container's type, not its own.
            if (type && (info != nullptr && info->represented_type != 0 ? info->represented_type : unit.type) != *type) return;
            if (!unrestricted(categories) && (info == nullptr || (info->category_bits & *categories) == 0)) return;
            if (!unrestricted(properties) && (info == nullptr || (info->property_bits & *properties) == 0)) return;
            out.push_back(handle(handle_game_object, unit.id));
        };
        // RGC-113: the original puts each new battle object at the head of its one object list and walks it from the head,
        // so the newest object answers first. Scripts take element 1 (the nearest enemy station of a mod's evaluator).
        // The caller's own staged creations are the newest, then the view's units (ascending identity is creation order).
        const auto staged = pending_created_objects(*host, context);
        for (auto unit = staged.rbegin(); unit != staged.rend(); ++unit) {
            context.charge_host_work(1);
            keep(*unit);
        }
        for (auto unit = host->view->units.rbegin(); unit != host->view->units.rend(); ++unit) keep(*unit);
        // BHR-08: the original's map markers and props are ordinary battle objects, so a type scan lists them too. Ours are
        // the view's hidden rows (BHR-01, BHR-07), owned by no player. They are older than the battle's units, so they
        // answer after them, newest first: descending reference, the same on every worker count and peer. A player filter
        // never matches one (owner 0).
        if (const auto& rows = host->view->hint_rows) for (auto row = rows->rbegin(); row != rows->rend(); ++row) {
            context.charge_host_work(1);
            keep(*row);
        }
        return one(Value{std::move(out)});
    });
    // BHR-01..03. The original keeps one list of hint objects per battle (HINT-behavior objects: map markers and
    // props, script-spawned teams) in creation order. Find_Hint(type or type name [, hint]) answers the first object of
    // that original type, and with a non-empty hint string the first whose hint matches without case; nil when none.
    // Find_All_Objects_With_Hint(hint) answers every object whose hint matches, as a table (empty when none).
    // Debug build: a missing or mistyped argument, and a type name that does not resolve, are script errors.
    // The map's hint objects are hidden rows of the world view (hint_object_namespace), filled from the placements' hint
    // strings; until a host sets hint_objects_hosted every call notes that map hints are not hosted.
    add("Find_Hint", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return fail("Find_Hint -- Invalid number of parameters.");
        std::optional<sim::tactical::TypeId> type;
        if (const auto* wrapped = as_handle(arguments[0], handle_type)) {
            if (const auto* info = host->type(wrapped->id)) type = info->type_id;
        } else if (const auto* name = as_text(arguments[0])) {
            const auto key = upper(*name);
            if (const auto found = host->types_by_name.find(key); found != host->types_by_name.end()) type = found->second->type_id;
            else if (const auto& names = host->setup.content.catalog_types) {
                const auto registered = std::lower_bound(names->begin(), names->end(), key,
                    [](const auto& entry, const std::string& value) { return entry.first < value; });
                if (registered != names->end() && registered->first == key) type = registered->second;
            }
        } else {
            return fail("Find_Hint -- Expected type or name for parameter 1");
        }
        if (!type) return fail("Find_Hint -- Unable to resolve type name");
        const std::string* hint = arguments.size() > 1 ? as_text(arguments[1]) : nullptr;
        if (!host->setup.hint_objects_hosted)
            context.report(authoritative::codes::unsupported_api, "Find_Hint: map hint objects are not hosted; the answer covers only objects listed by the host");
        context.charge_host_work(host->setup.hint_objects.size());
        for (const AiHintObject& object : host->setup.hint_objects) {
            if (object.type != *type || host->view->find(object.entity) == nullptr) continue;
            if (hint != nullptr && !hint->empty() && upper(*hint) != upper(object.hint)) continue;
            return one(handle(handle_game_object, object.entity));
        }
        return none();
    });
    add("Find_All_Objects_With_Hint", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1) return script_error_exit(context, "Find_All_Objects_With_Hint -- invalid number of parameters.  Expected 1, got "
            + std::to_string(arguments.size()) + ".");
        const std::string* hint = as_text(arguments[0]);
        if (hint == nullptr) return script_error_exit(context, "Find_All_Objects_With_Hint -- invalid type for parameter 1.  Expected string.");
        if (!host->setup.hint_objects_hosted)
            context.report(authoritative::codes::unsupported_api, "Find_All_Objects_With_Hint: map hint objects are not hosted; the answer covers only objects listed by the host");
        context.charge_host_work(host->setup.hint_objects.size());
        const std::string wanted = upper(*hint);
        std::vector<Value> out;
        for (const AiHintObject& object : host->setup.hint_objects) {
            if (host->view->find(object.entity) != nullptr && upper(object.hint) == wanted)
                out.push_back(handle(handle_game_object, object.entity));
        }
        return one(Value{std::move(out)});
    });
    // BHR-04/05 radar blips (tactical form). The original puts a permanent blip at a position (or on an object) under the CRC of the
    // name, and removes it by that name. A battle host stages one presentation request per call (OPC-11: the name as written, the
    // position as three raw fixed-point integers, the object ID or "-"); the viewer keeps the blips, outside the simulation state. A
    // galactic plan host has no battle radar: it checks the arguments and notes that nothing is drawn.
    add("Add_Radar_Blip", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2) return script_error_exit(context, "Add_Radar_Blip -- invalid number of parameters.  Expected 2, got "
            + std::to_string(arguments.size()) + ".");
        const auto position = position_of(*host, arguments[0]);
        if (!position) return script_error_exit(context, "Add_Radar_Blip -- could not deduce a position from parameter 1.");
        const std::string* name = as_text(arguments[1]);
        if (name == nullptr) return fail("Add_Radar_Blip -- invalid type for parameter 2.  Expected string.");
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            context.report(authoritative::codes::unsupported_api, "Add_Radar_Blip: the battle radar blip layer is not hosted here; no blip is drawn");
            return none();
        }
        // The object word is the battle object's own ID (a script reference resolves to the object it names), so the radar
        // can follow it; an object not in the battle yet (a creation this step) leaves the blip at the position.
        const ViewUnit* object = as_handle(arguments[0], handle_game_object) != nullptr ? live_object(*host, arguments[0]) : nullptr;
        const bool placed = object != nullptr && (object->id & tactical::script_creation_namespace) == 0;
        context.issue_command(std::string(verb_presentation_call), {Value::text("Add_Radar_Blip"), Value::text(*name),
            Value::text(std::to_string(position->x.raw())), Value::text(std::to_string(position->y.raw())),
            Value::text(std::to_string(position->z.raw())), Value::text(placed ? std::to_string(object->id) : std::string("-"))});
        return none();
    });
    add("Remove_Radar_Blip", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1) return script_error_exit(context, "Remove_Radar_Blip -- invalid number of parameters.  Expected 1, got "
            + std::to_string(arguments.size()) + ".");
        const std::string* name = as_text(arguments[0]);
        if (name == nullptr) return fail("Remove_Radar_Blip -- invalid type for parameter 1.  Expected string.");
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") {
            context.report(authoritative::codes::unsupported_api, "Remove_Radar_Blip: the battle radar blip layer is not hosted here; nothing to remove");
            return none();
        }
        context.issue_command(std::string(verb_presentation_call), {Value::text("Remove_Radar_Blip"), Value::text(*name)});
        return none();
    });
    add("Find_Player", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        // RS-01, L-61, WST-90..92 (debug build): a wrong argument count or type and a faction name the content does not define
        // are script errors; a defined faction without a player answers nil in silence.
        if (arguments.size() != 1)
            return script_error_exit(context, "Find_Player -- invalid number of parameters.  Expected 1, got " + std::to_string(arguments.size()) + ".");
        const std::string* name = as_text(arguments[0]);
        if (name == nullptr) return script_error_exit(context, "Find_Player -- invalid type for parameter 1.  Expected string.");
        const auto key = upper(*name);
        if (key == "LOCAL") {
            const auto local = host->setup.local_player;
            if (!local) return none();
            const auto present = std::find_if(host->setup.players.begin(), host->setup.players.end(),
                [&](const AiPlayer& player) { return player.player == *local; });
            return present == host->setup.players.end() ? none() : one(handle(handle_player, *local));
        }
        // SSU-11: lobby order need not be ID order. Map owners participate even without a controller.
        std::optional<sim::tactical::PlayerId> first;
        for (const auto& player : host->setup.players)
            if ((!first || player.player < *first) && upper(player.faction) == key) first = player.player;
        for (const auto& player : host->setup.campaign_players)
            if ((!first || player.player < *first) && player.faction == key) first = player.player;
        if (first) return one(handle(handle_player, *first));
        const auto& known = host->setup.faction_names;
        if (!known.empty() && !known.contains(key))
            return script_error_exit(context, std::string(unknown_faction_prefix) + *name + ".");
        return none();
    });
    add("FindTarget", [host](BindingContext& context, const ValueList& arguments) {
        return find_target(*host, context, arguments, false);
    });
    add("FindTarget.Reachable_Target", [host](BindingContext& context, const ValueList& arguments) {
        return find_target(*host, context, arguments, true);
    });
    add("Is_Multiplayer_Mode", [host](BindingContext&, const ValueList&) { return one(boolean(host->setup.multiplayer)); });
    // No weather fields and no defended-position search in the M2 map (fidelity list).
    // Find_Nearest_Space_Field(source[, kinds]) (retail debug build): space mode only; source is anything with a position; kinds is a
    // string of Asteroid, Ion_Storm, Nebula (also Moving, Static, All, None, which select no field) joined by '|', default the
    // three field kinds. Answers the matching map field whose position is nearest by planar distance (the first in map order on
    // a tie), nil when none. The fields are the live objects of the world view whose type footprint is a field (setup.space_field_kinds).
    add("Find_Nearest_Space_Field", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (host->setup.domain != sim::tactical::BattleDomain::space
            || (host->ai_world && host->ai_world->goal_mode() == "GALACTIC"))
            return script_error_exit(context, "Find_Nearest_Space_Field -- this function may only be used in space mode.");
        if (arguments.empty() || arguments.size() > 2)
            return fail("Find_Nearest_Space_Field -- invalid number of parameters.  Expected 1 or 2, got " + std::to_string(arguments.size()) + ".");
        const auto source = position_of(*host, arguments[0]);
        if (!source) return script_error_exit(context, "Find_Nearest_Space_Field -- could not deduce source position from parameter 1");
        std::uint8_t wanted = ai_space_field_asteroid | ai_space_field_ion_storm | ai_space_field_nebula;
        if (arguments.size() == 2) {
            const std::string* text = as_text(arguments[1]);
            if (text == nullptr) return script_error_exit(context, "Find_Nearest_Space_Field -- invalid type for parameter 2.  Expected string.");
            static const std::map<std::string, std::uint8_t> names{{"NONE", 0}, {"MOVING", 0}, {"STATIC", 0},
                {"ASTEROID", ai_space_field_asteroid}, {"ION_STORM", ai_space_field_ion_storm}, {"NEBULA", ai_space_field_nebula},
                {"ALL", ai_space_field_asteroid | ai_space_field_ion_storm | ai_space_field_nebula}};
            wanted = 0;
            std::string name;
            bool valid = true;
            const auto flush = [&] {
                const auto found = names.find(upper(name));
                if (name.empty() || found == names.end()) valid = false;
                else wanted = static_cast<std::uint8_t>(wanted | found->second);
                name.clear();
            };
            for (const char ch : *text) {
                if (ch == '|') flush();
                else if (ch != ' ' && ch != '\t') name.push_back(ch);
            }
            flush();
            if (!valid) return script_error_exit(context, "Find_Nearest_Space_Field -- unknown field type " + *text + ".");
        }
        // Retail walks the static-object layer only: the physical rows of the view (a hidden script-held row is no map object) whose
        // type is a field of the static layer (setup.space_field_kinds). The squared planar distance is compared in 128 bits, so
        // a far source cannot overflow the Q24 value and drop a candidate.
        const std::size_t physical_rows = host->view->units.size() - std::min(host->view->script_objects, host->view->units.size());
        context.charge_host_work(physical_rows);
        const ViewUnit* best = nullptr;
        numeric::binary64::detail::U128 best_squared{};
        for (std::size_t row = 0; row < physical_rows; ++row) {
            const ViewUnit& unit = host->view->units[row];
            const auto kinds = host->setup.space_field_kinds.find(unit.type);
            if (kinds == host->setup.space_field_kinds.end() || (kinds->second & wanted) == 0) continue;
            const auto dx = math::subtract(unit.position.x, source->x);
            const auto dy = math::subtract(unit.position.y, source->y);
            if (!dx || !dy) continue;
            const auto magnitude = [](const std::int64_t raw) {
                return raw < 0 ? ~static_cast<std::uint64_t>(raw) + 1U : static_cast<std::uint64_t>(raw);
            };
            const auto xx = numeric::binary64::detail::multiply_64x64(magnitude(dx.value().raw()), magnitude(dx.value().raw()));
            const auto yy = numeric::binary64::detail::multiply_64x64(magnitude(dy.value().raw()), magnitude(dy.value().raw()));
            numeric::binary64::detail::U128 squared{xx.high + yy.high, xx.low + yy.low};
            if (squared.low < xx.low) ++squared.high;
            const bool nearer = best == nullptr || squared.high < best_squared.high
                || (squared.high == best_squared.high && squared.low < best_squared.low);
            if (nearer) { best = &unit; best_squared = squared; }
        }
        if (best == nullptr) return none();
        return one(handle(handle_game_object, best->id));
    });
    // WTA-39: the centre, at height 0, of the best-defended threat cell in the evaluator region around the position. The
    // coin is the calling script's own stream (project choice, U-04), and no cell answers nil, which sends the caller to
    // its nearest-friendly fallback as the original's far sentinel is not recorded.
    add("Get_Most_Defended_Position", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 2) return script_error_exit(context, "Get_Most_Defended_Position -- invalid number of parameters.  Expected 2");
        const auto* player = as_handle(arguments[1], handle_player);
        if (player == nullptr) return script_error_exit(context, "Get_Most_Defended_Position -- invalid type for parameter 2.  Expected a player.");
        const auto position = position_of(*host, arguments[0]);
        if (!position) return script_error_exit(context, "Get_Most_Defended_Position -- unable to extract a position from parameter 1.");
        // WTA-39 covers the space evaluator's square only; the region of a land battle is not recorded (U-04).
        if (host->setup.domain != sim::tactical::BattleDomain::space) return none();
        if (host->engine == nullptr || host->view == nullptr) return none();
        const auto& grid = host->engine->grid();
        const Real size = host->engine->data().constants.region_size;
        const ai::Rect region{ai::to_single(numeric::from_fixed(position->x) - size / ai::real(2)),
            ai::to_single(numeric::from_fixed(position->y) - size / ai::real(2)), size, size};
        // The scan reads every entry of the region's cells, at most a few per object of the view.
        context.charge_host_work(host->view->units.size());
        const auto cell = grid.most_defended(*host, *host->view, region, static_cast<tactical::PlayerId>(player->id), [&context] {
            constexpr std::uint64_t steps = std::uint64_t{1} << 24;
            return context.random().next_below(steps) > steps / 2;
        });
        if (!cell) return none();
        return one(Value{std::vector<Value>{number(cell->x), number(cell->y), number(Real{})}});
    });
    // PL-45: the calling plan's other removable plans are abandoned (staged for the engine).
    add("Purge_Goals", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1) return script_error_exit(context, "Purge_Goals -- invalid number of parameters.  Expected 1");
        if (as_handle(arguments[0], handle_player) == nullptr) return script_error_exit(context, "Purge_Goals -- invalid type for parameter 1.  Expected a player.");
        stage(context, "purge", {});
        return none();
    });
    if (auto added = authoritative::register_shared_global_values(scripts, [host](const std::string& name) {
            if (host->engine) return host->engine->global_value(name);
            return host->world_reads ? host->world_reads->global_value(name) : std::nullopt; // GOL-22
        }); !added) errors.push_back(added.error());
}

} // namespace

std::optional<math::Vec3> position_of(const Host& host, const Value& value) {
    if (const ai::TaskForce* taskforce = taskforce_of(host, value)) return taskforce_position(host, *taskforce);
    if (const ai::Target* target = target_of(host, value)) {
        if (target->object == 0) return point(target->x, target->y);
        const ViewUnit* unit = host.view->find(target->object);
        if (unit == nullptr) return std::nullopt;
        return unit->position;
    }
    if (const ViewUnit* unit = live_object(host, value)) return unit->position;
    if (const Handle* wrapper = as_handle(value, handle_position)) return position_of_handle(*wrapper);
    const auto* list = std::get_if<std::vector<Value>>(&value.data);
    if (list == nullptr || list->size() != 3) return std::nullopt;
    math::Vec3 out;
    math::Fixed* axes[] = {&out.x, &out.y, &out.z};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto* coordinate = std::get_if<LuaNumber>(&(*list)[axis].data);
        if (coordinate == nullptr) return std::nullopt;
        auto fixed = numeric::to_fixed(*coordinate);
        if (!fixed) return std::nullopt;
        *axes[axis] = fixed.value();
    }
    return out;
}

const ViewUnit* destination_object(const Host& host, const Value& value) {
    if (const auto* target = target_of(host, value))
        return target->object == 0 ? nullptr : host.view->find(target->object);
    return live_object(host, value);
}

std::optional<UnitDestination> unit_destination(const Host& host, const ViewUnit& mover,
    const Value& value, bool follow_object, bool guard) {
    const auto position = position_of(host, value);
    if (!position) return std::nullopt;
    UnitDestination destination{0, *position};
    if (!follow_object) return destination;
    const ViewUnit* object = destination_object(host, value);
    // FH-41: unit guard chooses the first member other than itself or its parent.
    if (guard) {
        if (const auto* force = taskforce_of(host, value)) {
            for (const auto member : force->units) {
                if (member == mover.id || (mover.squadron != 0 && member == mover.squadron)) continue;
                object = host.view->find(member);
                break;
            }
        }
    }
    // BHR-01: a map hint object is not a simulation entity, so it is never an order's target object; the order goes to its point.
    if (object != nullptr && !is_hint_object(object->id) && object->id != mover.id
        && (mover.squadron == 0 || object->id != mover.squadron))
        destination.object = object->id;
    return destination;
}

void register_plan_bindings(ScriptScheduler& scripts, const std::shared_ptr<Host>& host, std::vector<core::Diagnostic>& errors) {
    register_taskforce(scripts, host, errors);
    register_blocks(scripts, host, errors);
    register_targets(scripts, host, errors);
    register_functions(scripts, host, errors);
    // Budget is assigned after Base_Definitions. Protecting a global Budget
    // table would prevent stock scripts from clearing their instance variable.
    if (auto added = scripts.register_method(ai::handle_galactic_budget, "Flush_Category",
        [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
            if (arguments.size() != 2) return fail("Budget.Flush_Category expects exactly one category string");
            const auto* budget = as_handle(arguments[0], ai::handle_galactic_budget);
            const auto* category = std::get_if<std::string>(&arguments[1].data);
            const auto* plan = host->engine ? host->engine->plan_of_instance(context.instance()) : nullptr;
            if (!budget || !category || !plan || budget->id != plan->id
                || !host->engine->data().goal_categories.contains(ai::upper_case(*category)))
                return fail("Budget.Flush_Category requires its owning plan and a registered category");
            stage(context, "galactic_budget_flush", {Value::text(ai::upper_case(*category))});
            return none();
        }); !added) errors.push_back(added.error());
}

} // namespace eawr::script::foc::detail
