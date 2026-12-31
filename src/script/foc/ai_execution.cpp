#include "ai_engine_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <stdexcept>

namespace eawr::script::foc::ai {

using namespace engine_internal;

void Engine::reset_producers() {
    producers_prepared_ = false;
    for (auto& [key, candidates] : producers_) {
        static_cast<void>(key);
        candidates.clear();
    }
    producer_entities_ = 0;
    producer_candidates_.store(0, std::memory_order_relaxed);
}

// EX-11: every 0.1 s each unfinished build task takes a free store object of its type, the one
// the plan's potential plan reserved first; a type the free store no longer holds fails.
void Engine::prepare_producers(const sim::PartitionExecutor* executor) {
    if (producers_prepared_ || !host_->ai_world->available() || host_->view == nullptr) return;
    const auto& world = *host_->ai_world;
    using Key = std::pair<tactical::PlayerId, tactical::TypeId>;
    std::vector<const ViewUnit*> inputs;
    inputs.reserve(world.pads().size() + host_->view->units.size());
    // Preserve the original pad-first, then ascending-view census and counters.
    for (const auto& [id, state] : world.pads()) {
        static_cast<void>(state);
        inputs.push_back(host_->view->find(id));
    }
    for (const auto& unit : host_->view->units) {
        const auto* info = host_->type(unit.type);
        if (world.pads().contains(unit.id)) continue;
        // WAS-27: ordinary tactical factories are authored by their menus, not
        // by the starbase behavior. The galactic provider keeps its own census.
        const auto& menus = world.economy().menus;
        const auto menu = std::lower_bound(menus.begin(), menus.end(), unit.type,
            [](const auto& entry, const auto type) { return entry.station < type; });
        if ((info && info->star_base)
            || (host_->world && menu != menus.end() && menu->station == unit.type)) inputs.push_back(&unit);
    }
    std::vector<std::vector<Key>> rows(inputs.size());
    const auto prepare = [&](const std::size_t index) {
        const auto* unit = inputs[index];
        if (!unit) return;
        const bool pad = world.pads().contains(unit->id);
        const auto players = world.players();
        const auto owner = std::find_if(players.begin(), players.end(),
            [&](const auto& player) { return player.player_id == unit->owner; });
        if (owner == players.end()) return;
        for (const auto& player : players) {
            // Registration sees the AI faction's menu; queue admission below
            // still uses the producer owner's faction (WAS-27, WPR-30/33).
            const auto* info = host_->type(unit->type);
            if (!pad && host_->world && !(info && info->star_base)) {
                const auto* visible = world.economy().menu(unit->type, player.faction_id);
                if (!visible || visible->options.empty()) continue;
            }
            const auto* menu = world.economy().menu(unit->type, pad ? player.faction_id : owner->faction_id);
            if (!menu) continue;
            for (const auto& option : menu->options) {
                if (build_option(player.player_id, option.type, unit->id))
                    rows[index].emplace_back(player.player_id, option.type);
            }
        }
    };
    // Galactic providers can own mutable admission memos; only tactical snapshot
    // rows use the pool. The fixed threshold never depends on measured duration.
    constexpr std::size_t parallel_producer_rows = 256;
    if (executor && host_->world && inputs.size() >= parallel_producer_rows) {
        const auto prepared = executor->execute_phase("ai-producers", sim::tick_partition_count,
            [&](const std::size_t partition) {
                const auto range = sim::partition_range(partition, inputs.size());
                for (auto index = range.begin; index < range.end; ++index) prepare(index);
            });
        if (!prepared) throw std::runtime_error("AI producer preparation failed: " + prepared.error().message);
    } else for (std::size_t index = 0; index < inputs.size(); ++index) prepare(index);
    for (std::size_t index = 0; index < rows.size(); ++index) {
        for (const auto& key : rows[index]) {
            auto& candidates = producers_[key];
            if (candidates.empty() || candidates.back() != inputs[index]->id)
                candidates.push_back(inputs[index]->id);
        }
    }
    const auto census = world.pads().size() + host_->view->units.size();
    producer_entities_ += census;
    input_counts_.producer_entities += census;
    ++input_counts_.producer_prepasses;
    if (player_inputs_active_) ++input_counts_.late_prepasses;
    producers_prepared_ = true;
}

sim::EntityId Engine::producer(const tactical::PlayerId player, const tactical::TypeId type, const sim::EntityId preferred) const {
    if (!host_->ai_world->available() || host_->view == nullptr) return 0;
    if (!producers_prepared_) throw std::logic_error("AI producer lookup before the barrier prepared its index");
    const auto found = producers_.find({player, type});
    if (found == producers_.end()) return 0;
    auto* turn = staged();
    for (const auto id : found->second) {
        if (turn != nullptr) ++turn->producer_candidates;
        else producer_candidates_.fetch_add(1, std::memory_order_relaxed);
        if (host_->ai_world->pads().contains(id)) {
            if (preferred != 0 && preferred != id) continue;
            bool reserved = pad_claim(id) != nullptr;
            // An existential reservation read has no ordering side effects.
            for (const auto& owner : players_) for (const auto& [plan_id, plan] : owner.running) {
                static_cast<void>(plan_id);
                if (reserved) continue;
                reserved = std::find(plan.reserved_pads.begin(), plan.reserved_pads.end(), id) != plan.reserved_pads.end();
                if (reserved && turn != nullptr && owner.player != turn->owner) ++turn->reads.pad_rows;
            }
            if (reserved) continue;
        }
        if (host_->ai_world->build_allowed(player, id, type)) return id;
    }
    return 0;
}

const tactical::BuildOption* Engine::build_option(const tactical::PlayerId player, const tactical::TypeId type,
    const sim::EntityId producer_id) const {
    if (!host_->ai_world->available()) return nullptr;
    return host_->ai_world->build_option(player, producer_id, type);
}

const tactical::ConstructionProfile* Engine::unlisted_structure(const tactical::PlayerId player, const sim::EntityId pad,
    const tactical::TypeId type) const {
    if (!host_->ai_world->available() || !host_->ai_world->pads().contains(pad)) return nullptr;
    const auto& economy = host_->ai_world->economy();
    const auto* site = host_->view != nullptr ? host_->view->find(pad) : nullptr;
    const auto* point = site != nullptr ? economy.pads.point(site->type) : nullptr;
    if (point == nullptr || !point->build_pad || economy.disabled_types.contains(type)) return nullptr;
    const auto players = host_->ai_world->players();
    const auto builder = std::find_if(players.begin(), players.end(), [&](const auto& row) { return row.player_id == player; });
    if (builder == players.end()) return nullptr;
    const auto* menu = economy.menu(site->type, builder->faction_id);
    return menu != nullptr && menu->find(type) != nullptr ? nullptr : economy.pads.child(type);
}

void Engine::observe_purchases(PlayerAi& player, const World& world) {
    auto taskforces_ = all_taskforces();
    auto running_ = all_plans();
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {4, 13, 14, 15, 16, 17, 21, 22, 23, 32});
    mark_native_state_changed();
    // WAS-26/WBP-48: consume only accepted station work. A pad consumes its
    // reservation after precheck; a request yielding no child refunds that cost once.
    // Read every tick, so queue cancellation before the next execution service cannot
    // be mistaken for an unstarted purchase and refunded a second time on release.
    for (const auto& event : world.events()) {
        if ((event.kind != tactical::EventKind::order_accepted && event.kind != tactical::EventKind::order_rejected)
            || (event.order != tactical::OrderKind::buy && event.order != tactical::OrderKind::pad_build)) continue;
        if (event.player != player.player) continue;
        const auto task = std::find_if(player.tasks.begin(), player.tasks.end(), [&](const auto& entry) {
            return entry.source == 2 && entry.issued == event.tick && !entry.acknowledged
                && entry.producer == event.unit && entry.pad_build == (event.order == tactical::OrderKind::pad_build);
        });
        if (task == player.tasks.end()) continue;
        task->acknowledged = true;
        const auto force = taskforces_.find(task->taskforce);
        const auto* plan = force != taskforces_.end() ? this->plan(force->second.plan) : nullptr;
        if (event.kind == tactical::EventKind::order_rejected) {
            if (task->pad_build && task->prepaid) change_wallet(event.player, task->generic_cost);
            if (task->pad_build) {
                release_pad_claim(task->producer);
                if (plan != nullptr) if (auto running = running_.find(plan->id); running != running_.end())
                    std::erase(running->second.reserved_pads, task->producer);
            }
            task->finished = task->failed = true;
        } else if (!task->pad_build && task->prepaid && plan != nullptr) {
            const auto funds = player.reserved_credits.find(plan->goal);
            if (funds != player.reserved_credits.end())
                funds->second = std::max(Real{}, funds->second - task->generic_cost);
        }
    }
}

void Engine::service_execution(PlayerAi& player, const bool pads_only) {
    auto taskforces_ = all_taskforces();
    auto blocks_ = all_blocks();
    auto running_ = all_plans();
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {4, 13, 14, 15, 16, 17, 21, 22, 23, 32});
    mark_native_state_changed();
    if (player.galactic) { service_galactic_execution(player); return; }
    // A pad a plan holds is released on the plan's row: typed when another player owns the plan.
    const auto release_plan_pad = [&](const std::uint64_t plan_id, const sim::EntityId pad) {
        auto running = running_.find(plan_id);
        if (running == running_.end()) return;
        if (foreign_row(RuntimeTable::plans, plan_id)) operate({CrossOwnerOp::Kind::plan_release_pad, plan_id, pad, 0, false});
        else std::erase(running->second.reserved_pads, pad);
    };
    // A task gives back the claim of its own plan only: while Build_All waited, another plan can have claimed the pad.
    const auto give_back_pad = [&](const BuildTask& task) {
        const auto tf = taskforces_.find(task.taskforce);
        const auto* plan = tf != taskforces_.end() ? this->plan(tf->second.plan) : nullptr;
        if (plan == nullptr) return; // the end of a plan releases its claims itself
        if (const auto* claim = pad_claim(task.producer); claim != nullptr && claim->player == plan->player && claim->goal == plan->goal)
            release_pad_claim(task.producer);
        if (std::find(plan->reserved_pads.begin(), plan->reserved_pads.end(), task.producer) != plan->reserved_pads.end())
            release_plan_pad(tf->second.plan, task.producer);
    };
    // A structure on a build pad, whether it was ordered yet or not; every other purchase brings a unit or an upgrade.
    const auto builds_on_pad = [&](const BuildTask& task) {
        return task.direct_pad || task.pad_build || (task.source == 2 && host_->ai_world->available()
            && host_->ai_world->economy().pads.child(task.type) != nullptr);
    };
    // The service that follows a script's own order starts pad builds alone; it has no producer index to find a pad with.
    const auto served = [&](const BuildTask& task) { return !pads_only || (builds_on_pad(task) && task.producer != 0); };
    std::set<std::uint64_t> touched;
    for (BuildTask& task : player.tasks) {
        if (!served(task)) continue;
        if (task.finished) { touched.insert(task.block); continue; }
        auto tf = taskforces_.find(task.taskforce);
        if (tf == taskforces_.end()) {
            task.finished = task.failed = true;
            continue;
        }
        // A TaskForce another player owns is changed through typed operations the commit applies (S-T3b).
        const bool foreign = foreign_row(RuntimeTable::taskforces, task.taskforce);
        const auto join = [&](const sim::EntityId unit, const bool first) {
            if (foreign) operate({CrossOwnerOp::Kind::taskforce_join, tf->second.id, unit, task.type, first});
            else { tf->second.join_tactical(unit, task.type); if (first) tf->second.had_units = true; }
        };
        const Plan* plan = this->plan(tf->second.plan);
        const auto* account = host_->economy(player.player);
        touched.insert(task.block);
        if (task.source == 1) {
            if (foreign) operate({CrossOwnerOp::Kind::taskforce_pool, tf->second.id, task.type, task.pool_token, false});
            else tf->second.pooled.push_back({task.type, task.pool_token});
            task.finished = true;
            continue;
        }
        if (task.source == 2) {
            if (plan == nullptr || account == nullptr) { task.finished = task.failed = true; continue; }
            if (task.issued == 0) {
                if (task.producer == 0) task.producer = producer(player.player, task.type);
                const auto* option = build_option(player.player, task.type, task.producer);
                // WBP-48: an order that crosses two reservations can bring a structure to a pad whose menu does not offer it.
                const auto* unlisted = option == nullptr ? unlisted_structure(player.player, task.producer, task.type) : nullptr;
                task.prepaid = player.reserved_credits.contains(plan->goal);
                if (option == nullptr && unlisted == nullptr) { task.finished = task.failed = true; continue; }
                const auto price = option != nullptr ? option->price : unlisted->price;
                if ((!task.prepaid && host_->credits(player.player) < price)
                    || !(option != nullptr ? host_->ai_world->build_allowed(player.player, task.producer, task.type)
                        : pad_takes_construction(player.player, task.producer))) {
                    task.finished = task.failed = true; continue;
                }
                task.pad_build = unlisted != nullptr || option->kind == tactical::BuildKind::structure;
                if (task.pad_build) {
                    const auto* reservation = pad_claim(task.producer);
                    // WBP-48: a direct order takes any type and any pad of the plan; a Build_All order has taken its own already.
                    auto pairs = task.direct_pad ? pad_pairs(*plan) : std::vector<PadPair>{};
                    if (task.prepaid && (reservation == nullptr || reservation->consumed
                        || reservation->player != player.player || reservation->goal != plan->goal
                        || (task.direct_pad ? !take_pad_pair(pairs, task.type, task.producer) : reservation->type != task.type))) {
                        task.finished = task.failed = true; continue;
                    }
                    if (!host_->ai_world->construction_allowed(player.player, task.producer)) {
                        task.finished = task.failed = true; continue;
                    }
                }
                const auto* info = host_->type(task.type);
                task.generic_cost = fixed(info != nullptr && info->tactical_cost ? *info->tactical_cost : price);
                if (task.pad_build && task.prepaid) {
                    auto& funds = player.reserved_credits.at(plan->goal);
                    funds = std::max(Real{}, funds - task.generic_cost);
                    if (task.direct_pad) static_cast<void>(take_pad_claim(*plan, task.type, task.producer));
                    auto claim = *pad_claim(task.producer);
                    claim.consumed = true;
                    claim.issued = static_cast<std::uint64_t>(frame_);
                    set_pad_claim(task.producer, claim);
                }
                task.completion = 1;
                if (const auto built = account->lifetime.find(task.type); built != account->lifetime.end()) task.completion += built->second;
                for (const auto& queue : account->queues) for (const auto& entry : queue) if (entry.type == task.type) ++task.completion;
                for (const auto& other : player.tasks) {
                    if (&other != &task && other.type == task.type && other.issued == static_cast<std::uint64_t>(frame_)) ++task.completion;
                }
                authoritative::ScriptCommand buy;
                buy.issuer = plan->instance;
                buy.verb = std::string(task.pad_build ? verb_pad_build : verb_buy);
                buy.arguments = {Value::number(real(player.player)), Value{authoritative::Handle{handle_game_object, task.producer}},
                    Value{authoritative::Handle{handle_type, task.type}}};
                if (!task.pad_build) buy.arguments.push_back(Value{task.prepaid});
                queue_order(std::move(buy));
                task.issued = static_cast<std::uint64_t>(frame_);
                task.child_floor = host_->ai_world->next_entity_id();
                record(plan, player.player, "buy", std::to_string(task.type));
            } else if (task.pad_build) {
                const auto pad = host_->ai_world->pads().find(task.producer);
                if (pad != host_->ai_world->pads().end() && pad->second.constructed != 0 && pad->second.constructed >= task.child_floor) {
                    // WBP-48: any construction that finishes on the pad after the order ends the wait, whatever its type and owner.
                    // WBP-54: the finished structure joins no TaskForce and, having no locomotor, no free store.
                    task.finished = true;
                } else if (task.issued < static_cast<std::uint64_t>(frame_)
                    && !host_->ai_world->constructing_for(pad != host_->ai_world->pads().end() ? pad->second.under_construction : 0, player.player)) {
                    // WBP-18/27/48: cancellation or death clears the constructor link. The plan has used its pad up and gives it
                    // back; Build_All goes on waiting while that pad lives. An order that no pad took, and a single Build that
                    // nothing waits for, are over.
                    const bool pad_lives = pad != host_->ai_world->pads().end() && host_->view->find(task.producer) != nullptr;
                    if (task.direct_pad || !task.acknowledged || !pad_lives) task.finished = task.failed = true;
                    else give_back_pad(task);
                }
                if (task.finished) give_back_pad(task);
            } else if (const auto built = account->lifetime.find(task.type); built != account->lifetime.end() && built->second >= task.completion) {
                task.finished = true;
                // SAE-03: new tactical purchases finish their build task without a
                // TaskForce reservation. Other plans may select them from the pool.
            } else {
                bool queued = false;
                for (const auto& queue : account->queues) for (const auto& entry : queue) queued = queued || entry.type == task.type;
                if (!queued && task.issued < static_cast<std::uint64_t>(frame_)) task.finished = task.failed = true;
            }
            continue;
        }
        const ViewUnit* chosen = nullptr;
        for (const ViewUnit& unit : host_->view->units) {
            if (unit.type != task.type || !in_freestore(unit, player.player)) continue;
            const auto reservation = player.reserved.find(unit.id);
            if (plan != nullptr && reservation != player.reserved.end() && reservation->second == plan->goal) {
                chosen = &unit;
                break;
            }
        }
        if (chosen == nullptr) {
            for (const ViewUnit& unit : host_->view->units) {
                if (unit.type != task.type || !in_freestore(unit, player.player) || player.reserved.contains(unit.id)) continue;
                chosen = &unit;
                break;
            }
        }
        touched.insert(task.block);
        if (chosen == nullptr) {
            task.finished = task.failed = true;
            continue;
        }
        task.object = chosen->id;
        task.finished = true;
        join(chosen->id, true);
        player.assigned[chosen->id] = tf->second.id;
    }
    // Free choices all settle in this service. Before the tasks go away,
    // put their slots and ordinary purchases back in the plan's task order.
    // A missing free ship has a type for the failure walk but no member.
    std::set<std::uint64_t> settled;
    if (!pads_only) for (const auto& task : player.tasks) {
        if (task.source != 0 || !settled.insert(task.taskforce).second) continue;
        const auto tf = taskforces_.find(task.taskforce);
        if (tf == taskforces_.end() || foreign_row(RuntimeTable::taskforces, task.taskforce)) continue;
        auto& force = tf->second;
        std::vector<tactical::TypeId> types;
        std::vector<std::uint8_t> sources;
        std::size_t joined{};
        for (const auto& entry : player.tasks) {
            if (entry.taskforce != force.id || entry.source == 1 || builds_on_pad(entry)) continue;
            const bool member = entry.source == 0 && !entry.failed;
            joined += member;
            types.push_back(entry.type);
            sources.push_back(member ? 0 : 2);
        }
        if (joined == types.size() || joined > force.units.size()) continue;
        const auto prefix = force.units.size() - joined;
        if (prefix > force.types.size()) continue;
        force.types.resize(prefix);
        force.types.insert(force.types.end(), types.begin(), types.end());
        if (joined || prefix) {
            force.sources.assign(prefix, 0);
            force.sources.insert(force.sources.end(), sources.begin(), sources.end());
        }
    }
    // Settle each ordinary refusal once, including a station rejection observed before this service.
    // Ignore pad work here: it has its own notices and may be serviced in the order's barrier.
    for (const auto& task : player.tasks) {
        if (!task.failed || !task.finished || task.source == 1 || builds_on_pad(task) || pads_only) continue;
        const auto tf = taskforces_.find(task.taskforce);
        if (tf == taskforces_.end()) continue;
        auto& force = tf->second;
        const auto* running = plan(force.plan);
        if (!running) continue;
        if (foreign_row(RuntimeTable::taskforces, force.id)) {
            operate({CrossOwnerOp::Kind::taskforce_failed_type, force.id, task.type});
        } else {
            // Older saves kept only members. Rebuild the outstanding purchases in task order.
            if (!force.mixed_roster() && force.types.size() <= force.units.size() + force.sources.size()) {
                const auto missing = force.untyped_members();
                for (auto i = missing; i > 0; --i) {
                    const auto* member = host_->view->find(force.units[i - 1]);
                    force.types.insert(force.types.begin() + force.sources.size(), member ? member->type : 0);
                }
                for (const auto& pending : player.tasks)
                    if (pending.taskforce == force.id && pending.source == 2 && !builds_on_pad(pending))
                        force.types.push_back(pending.type);
            }
            force.fail_type(task.type);
        }
        emit_call(*running, force, "Production_Failed", {Value{authoritative::Handle{handle_type, task.type}}});
        if (!force.has_types() && !selected_for_pad(force)) signal_no_units(force);
    }
    for (const std::uint64_t id : touched) {
        auto block = blocks_.find(id);
        if (block == blocks_.end()) continue;
        bool done = true;
        for (const BuildTask& task : player.tasks) {
            if (task.block != id) continue;
            done = done && task.finished;
        }
        if (!done) continue;
        const auto tf = taskforces_.find(block->second.taskforce);
        // Produce_Force and Build_All report completion.
        if (foreign_row(RuntimeTable::blocks, id)) {
            operate({CrossOwnerOp::Kind::block_finish, id, 0, 0, true});
        } else {
            block->second.finished = true;
            block->second.result = true;
        }
        if (tf != taskforces_.end()) {
            if (const Plan* plan = this->plan(tf->second.plan)) {
                record(plan, player.player, "produced", tf->second.name + " " + std::to_string(tf->second.units.size()) + " units"
                    + members_of(tf->second.units));
            }
        }
    }
    // WBP-48: an early refusal retains the allocation as well as its refundable funds.
    for (const auto& task : player.tasks) if (task.finished && task.source == 2 && task.issued != 0
        && served(task)) give_back_pad(task);
    // A pad-only service must leave other finished tasks for ordinary execution
    // to settle their blocks, including station refusals observed earlier this tick.
    std::erase_if(player.tasks, [&](const BuildTask& task) {
        return task.finished && served(task);
    });
    if (!pads_only) service_reinforcements(player);
}

std::optional<math::Vec3> reinforcement_candidate(const math::Vec3& requested, const std::uint32_t attempt,
    const math::Fixed yaw, const std::optional<std::array<math::Fixed, 4>>& bounds) {
    return tactical::reinforcement_search_candidate(requested, attempt, yaw, bounds);
}

namespace {
// WLAI-24: validate the whole purchase before publishing any assignments. The
// movement roster distinguishes a direct object's body from its same-type root.
std::vector<sim::EntityId> landed_force(const Host& host, const PlayerAi& player, const Block& block) {
    const auto* binding = host.world->land_company_binding(block.reinforcing);
    const auto* movement = host.world->land_movement();
    if (!binding || !movement || !block.pool_token) return {};
    if (binding->company.direct_object && (binding->members.size() != 1 || binding->members.front().type != binding->type))
        return {};
    if (binding->company.members.size() != binding->members.size()) return {};
    const auto members = movement->members();
    const auto squads = movement->squads();
    const auto& rows = host.view->units;
    const auto available = [&](const ViewUnit& unit) {
        return unit.id > block.entity_floor && unit.owner == player.player && unit.purchase_token == block.pool_token
            && !unit.craft && !unit.ai_excluded && (!unit.hull || unit.hull->raw() > 0)
            && !player.assigned.contains(unit.id) && !player.reserved.contains(unit.id);
    };
    std::vector<sim::EntityId> result;
    std::size_t index = 0;
    // Member IDs follow the binding's creation order, even when wrappers interleave.
    auto row = std::upper_bound(rows.begin(), rows.end(), block.entity_floor,
        [](sim::EntityId key, const ViewUnit& unit) { return key < unit.id; });
    for (; row != rows.end(); ++row) {
        if (row->owner != player.player || row->purchase_token != block.pool_token) continue;
        const auto member = std::lower_bound(members.begin(), members.end(), row->id,
            [](const auto& entry, sim::EntityId key) { return entry.object < key; });
        if (member == members.end() || member->object != row->id) continue;
        if (!available(*row) || index >= binding->members.size() || row->type != binding->members[index].type
            || member->squad >= squads.size()) return {};
        const auto& squad = squads[member->squad];
        const auto* root = host.view->find(squad.object);
        if (!root || root->id != squad.object || !available(*root) || root->type != block.reinforcing) return {};
        // LR5-11: each entry asks for a team itself. A team joins as its root, a lone entry as its body.
        if (binding->company.members[index].create_team && !binding->company.direct_object) {
            if (!result.empty() && result.back() > squad.object) return {};
            if (result.empty() || result.back() != squad.object) result.push_back(squad.object);
        } else {
            result.push_back(row->id);
        }
        ++index;
    }
    if (index != binding->members.size()) return {};
    return result;
}
} // namespace

void Engine::service_reinforcements(PlayerAi& player) {
    auto taskforces_ = all_taskforces();
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {4, 13, 14, 15, 16, 17, 21, 22, 23, 32});
    mark_native_state_changed();
    if (!host_->ai_world->available()) return;
    const auto players = host_->ai_world->players();
    const auto owner = std::lower_bound(players.begin(), players.end(), player.player,
        [](const tactical::Player& entry, const tactical::PlayerId id) { return entry.player_id < id; });
    if (owner == players.end() || owner->player_id != player.player) return;
    for (auto& [id, row] : ordered_runtime(&PlayerAi::blocks)) {
        auto& block = *row;
        static_cast<void>(id);
        if (block.kind != Block::Kind::reinforce || block.finished) continue;
        const auto tf = taskforces_.find(block.taskforce);
        const auto* plan = tf != taskforces_.end() ? this->plan(tf->second.plan) : nullptr;
        if (plan == nullptr || plan->player != player.player) continue;
        if (block.reinforcing != 0) {
            if (const auto result = host_->ai_world->reinforcement_search_result(player.player, block.id)) {
                block.reinforcement_attempt = result->next_attempt;
                work().reinforcement_candidates += result->candidates;
                work().reinforcement_search_ns += result->nanoseconds;
            }
        }
        auto& purchases = tf->second.pooled;
        const bool land = host_->world && host_->world->domain() == tactical::BattleDomain::land
            && !host_->ai_world->economy().campaign;
        if (land && block.reinforcing != 0) {
            // A stale request must never claim or discard a different queued purchase.
            if (purchases.empty() || purchases.front().token != block.pool_token || purchases.front().type != block.reinforcing) {
                block.result = false;
                block.reinforcing = 0;
                block.reinforcement_attempt = 0;
            } else if (host_->world->land_purchase_pending(player.player, block.pool_token)) {
                continue;
            }
        }
        if (land) {
            // Check before the first order and every retry. A refund has a new
            // token and is available only through a new selection.
            const auto* account = host_->economy(player.player);
            using Tokens = std::span<const std::uint64_t>;
            const auto tokens = account ? Tokens{account->pool_tokens} : Tokens{};
            while (!purchases.empty()) {
                const auto purchase = purchases.front();
                const auto held = player.reserved_pool_tokens.find(purchase.token);
                const bool owns = purchase.token && held != player.reserved_pool_tokens.end() && held->second == plan->goal;
                const auto token = std::find(tokens.begin(), tokens.end(), purchase.token);
                const auto index = static_cast<std::size_t>(token - tokens.begin());
                if (owns && account && token != tokens.end() && index < account->pool.size()
                    && account->pool[index] == purchase.type) {
                    if (block.reinforcing && block.issued < static_cast<std::uint64_t>(frame_))
                        block.reinforcing = 0; // refused before consumption, retry the same reserved token
                    break;
                }
                const auto arrived = owns && account && block.reinforcing && token == tokens.end()
                    ? landed_force(*host_, player, block) : std::vector<sim::EntityId>{};
                if (arrived.empty()) block.result = false;
                for (const auto unit : arrived) {
                    // landed_force returns the company root for a team and the body for a lone vehicle.
                    tf->second.join_tactical(unit, host_->view->find(unit)->type);
                    tf->second.had_units = true;
                    player.assigned[unit] = tf->second.id;
                    record(plan, player.player, "reinforced", std::to_string(unit));
                }
                if (owns) {
                    auto& count = player.reserved_pool[purchase.type];
                    if (count != 0) --count;
                    player.reserved_pool_tokens.erase(held);
                }
                purchases.erase(purchases.begin());
                block.reinforcing = 0;
                block.reinforcement_attempt = 0;
            }
        } else if (block.reinforcing != 0) {
            const auto& units = host_->view->units;
            const auto* account = host_->economy(player.player);
            const bool consumed = account != nullptr
                && std::find(account->pool_tokens.begin(), account->pool_tokens.end(), block.pool_token) == account->pool_tokens.end();
            const auto first = std::upper_bound(units.begin(), units.end(), block.entity_floor,
                [](sim::EntityId key, const ViewUnit& unit) { return key < unit.id; });
            const auto arrived = std::find_if(first, units.end(), [&](const ViewUnit& unit) {
                return consumed && unit.owner == player.player
                    && unit.purchase_token == block.pool_token
                    && (unit.purchase_type != 0 ? unit.purchase_type : unit.type) == block.reinforcing
                    && !unit.craft && !player.assigned.contains(unit.id)
                    // EX-13: the arrival signal attaches the ship, not its hyperspace spawn.
                    && !host_->ai_world->arriving(unit.id);
            });
            if (arrived != units.end()) {
                // A space arrival joins the roster without contributing a requested type.
                // Campaign land arrivals also take this path and keep their landing type.
                tf->second.join_tactical(arrived->id, host_->setup.domain == tactical::BattleDomain::land ? arrived->type : 0);
                tf->second.had_units = true;
                player.assigned[arrived->id] = tf->second.id;
                const auto pooled = std::find_if(tf->second.pooled.begin(), tf->second.pooled.end(),
                    [&](const auto& purchase) { return purchase.token == block.pool_token; });
                if (pooled != tf->second.pooled.end()) tf->second.pooled.erase(pooled);
                auto& count = player.reserved_pool[block.reinforcing];
                if (count != 0) --count;
                player.reserved_pool_tokens.erase(block.pool_token);
                record(plan, player.player, "reinforced", std::to_string(arrived->id));
                block.reinforcing = 0;
                block.reinforcement_attempt = 0;
            } else if (!consumed && block.issued < static_cast<std::uint64_t>(frame_)) {
                block.reinforcing = 0; // rejected command: keep the pooled reservation and retry
            }
        }
        if (block.reinforcing != 0) continue;
        if (tf->second.pooled.empty()) {
            block.finished = std::none_of(tf->second.units.begin(), tf->second.units.end(),
                [&](const auto unit) { return host_->ai_world->arriving(unit); });
            continue;
        }
        const auto purchase = tf->second.pooled.front();
        const auto type = purchase.type;
        // SAE-03/10: the live search is evaluated on workers in the authoritative tick.
        // The replay retains only its resolved ordinary command, with the usual admission.
        authoritative::ScriptCommand reinforce;
        reinforce.issuer = plan->instance;
        reinforce.verb = std::string(verb_reinforce);
        reinforce.arguments = {Value::number(real(player.player)), Value{authoritative::Handle{handle_game_object, 0}},
            Value{authoritative::Handle{handle_type, type}}, detail::position_value(block.destination),
            Value{authoritative::Handle{handle_type, purchase.token}},
            Value{authoritative::Handle{handle_block, block.id}}, Value::number(real(block.reinforcement_attempt))};
        queue_order(std::move(reinforce));
        block.entity_floor = host_->ai_world->next_entity_id() - 1;
        block.reinforcing = type;
        block.pool_token = purchase.token;
        block.issued = static_cast<std::uint64_t>(frame_);
    }
}

} // namespace eawr::script::foc::ai
