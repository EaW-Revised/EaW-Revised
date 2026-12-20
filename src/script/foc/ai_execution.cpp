#include "ai_engine_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace eawr::script::foc::ai {

using namespace engine_internal;

// EX-11: every 0.1 s each unfinished build task takes a free store object of its type, the one
// the plan's potential plan reserved first; a type the free store no longer holds fails.
void Engine::prepare_producers(const sim::PartitionExecutor* executor) const {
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
    producer_work_.entities += census;
    input_counts_.producer_entities += census;
    ++input_counts_.producer_prepasses;
    if (player_inputs_active_) ++input_counts_.late_prepasses;
    producers_prepared_ = true;
}

sim::EntityId Engine::producer(const tactical::PlayerId player, const tactical::TypeId type, const sim::EntityId preferred) const {
    prepare_producers();
    const auto found = producers_.find({player, type});
    if (found == producers_.end()) return 0;
    auto* turn = staged();
    for (const auto id : found->second) {
        if (turn != nullptr) ++turn->producer_candidates; else ++producer_work_.candidates;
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

void Engine::service_execution(PlayerAi& player, const bool direct_pad_only) {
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
    std::set<std::uint64_t> touched;
    for (BuildTask& task : player.tasks) {
        if (direct_pad_only && !task.direct_pad) continue;
        if (task.finished) { touched.insert(task.block); continue; }
        auto tf = taskforces_.find(task.taskforce);
        if (tf == taskforces_.end()) {
            task.finished = task.failed = true;
            continue;
        }
        // A TaskForce another player owns is changed through typed operations the commit applies (S-T3b).
        const bool foreign = foreign_row(RuntimeTable::taskforces, task.taskforce);
        const auto join = [&](const sim::EntityId unit, const bool first) {
            if (foreign) operate({CrossOwnerOp::Kind::taskforce_join, tf->second.id, unit, 0, first});
            else { tf->second.units.push_back(unit); if (first) tf->second.had_units = true; }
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
                task.prepaid = player.reserved_credits.contains(plan->goal);
                if (option == nullptr || (!task.prepaid && host_->credits(player.player) < option->price)
                    || !host_->ai_world->build_allowed(player.player, task.producer, task.type)) {
                    task.finished = task.failed = true; continue;
                }
                task.pad_build = option->kind == tactical::BuildKind::structure;
                if (task.pad_build) {
                    const auto* reservation = pad_claim(task.producer);
                    if (task.prepaid && (reservation == nullptr || reservation->consumed
                        || reservation->player != player.player || reservation->goal != plan->goal
                        || reservation->type != task.type)) {
                        task.finished = task.failed = true; continue;
                    }
                    if (!host_->ai_world->construction_allowed(player.player, task.producer)) {
                        task.finished = task.failed = true; continue;
                    }
                }
                const auto* info = host_->type(task.type);
                task.generic_cost = fixed(info != nullptr && info->tactical_cost ? *info->tactical_cost : option->price);
                if (task.pad_build && task.prepaid) {
                    auto& funds = player.reserved_credits.at(plan->goal);
                    funds = std::max(Real{}, funds - task.generic_cost);
                    auto claim = *pad_claim(task.producer);
                    claim.consumed = true;
                    claim.issued = static_cast<std::uint64_t>(frame_);
                    set_pad_claim(task.producer, claim);
                }
                if (task.direct_pad) {
                    for (std::size_t index = 0; index < tf->second.types.size(); ++index) {
                        if (tf->second.types[index] == task.type && tf->second.producers[index] == task.producer) {
                            if (foreign) operate({CrossOwnerOp::Kind::taskforce_consume, tf->second.id, task.type, task.producer, false});
                            else tf->second.types[index] = 0;
                            break;
                        }
                    }
                }
                task.completion = 1;
                if (const auto built = account->lifetime.find(task.type); built != account->lifetime.end()) task.completion += built->second;
                for (const auto& queue : account->queues) for (const auto& entry : queue) if (entry.type == task.type) ++task.completion;
                for (const auto& other : player.tasks) {
                    if (&other != &task && other.type == task.type && other.issued == static_cast<std::uint64_t>(frame_)) ++task.completion;
                }
                authoritative::ScriptCommand buy;
                buy.issuer = plan->instance;
                buy.verb = std::string(option->kind == tactical::BuildKind::structure ? verb_pad_build : verb_buy);
                buy.arguments = {Value::number(real(player.player)), Value{authoritative::Handle{handle_game_object, task.producer}},
                    Value{authoritative::Handle{handle_type, task.type}}};
                if (!task.pad_build) buy.arguments.push_back(Value{task.prepaid});
                queue_order(std::move(buy));
                task.issued = static_cast<std::uint64_t>(frame_);
                task.child_floor = host_->ai_world->next_entity_id();
                record(plan, player.player, "buy", std::to_string(task.type));
            } else if (task.pad_build) {
                const auto pad = host_->ai_world->pads().find(task.producer);
                const auto* profile = host_->ai_world->economy().pads.child(task.type);
                const auto* child = pad != host_->ai_world->pads().end() ? host_->view->find(pad->second.constructed) : nullptr;
                if (pad != host_->ai_world->pads().end() && pad->second.constructed >= task.child_floor
                    && child != nullptr && profile != nullptr && child->type == profile->constructed && child->owner == player.player) {
                    // WBP-54: the finished structure joins no TaskForce and, having no locomotor, no free store.
                    task.finished = true;
                } else if (task.issued < static_cast<std::uint64_t>(frame_)
                    && !host_->ai_world->constructing_for(pad != host_->ai_world->pads().end() ? pad->second.under_construction : 0, player.player)) {
                    // WBP-18/27/48: rejection, cancellation or death clears the constructor
                    // link. The production block must fail and relinquish its pad.
                    task.finished = task.failed = true;
                }
                if (task.finished) release_plan_pad(tf->second.plan, task.producer);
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
    for (const std::uint64_t id : touched) {
        auto block = blocks_.find(id);
        if (block == blocks_.end()) continue;
        bool done = true;
        bool any = false;
        for (const BuildTask& task : player.tasks) {
            if (task.block != id) continue;
            done = done && task.finished;
            any = any || (task.finished && !task.failed);
        }
        if (!done) continue;
        const auto tf = taskforces_.find(block->second.taskforce);
        const bool result = any || (tf != taskforces_.end() && (!tf->second.units.empty() || !tf->second.pooled.empty()));
        if (foreign_row(RuntimeTable::blocks, id)) {
            operate({CrossOwnerOp::Kind::block_finish, id, 0, 0, result});
        } else {
            block->second.finished = true;
            block->second.result = result;
        }
        if (tf != taskforces_.end()) {
            if (const Plan* plan = this->plan(tf->second.plan)) {
                record(plan, player.player, "produced", tf->second.name + " " + std::to_string(tf->second.units.size()) + " units"
                    + members_of(tf->second.units));
                if (!any && tf->second.units.empty()) emit_call(*plan, tf->second, "No_Units_Remaining", {});
            }
        }
    }
    // WBP-48: an early refusal retains the allocation as well as its refundable funds.
    for (const auto& task : player.tasks) if (task.finished && task.source == 2 && task.issued != 0
        && (!direct_pad_only || task.direct_pad)) {
        release_pad_claim(task.producer);
        const auto tf = taskforces_.find(task.taskforce);
        if (tf != taskforces_.end()) release_plan_pad(tf->second.plan, task.producer);
    }
    // A pad-only service must leave other finished tasks for ordinary execution
    // to settle their blocks, including station refusals observed earlier this tick.
    std::erase_if(player.tasks, [direct_pad_only](const BuildTask& task) {
        return task.finished && (!direct_pad_only || task.direct_pad);
    });
    if (!direct_pad_only) service_reinforcements(player);
}

std::optional<math::Vec3> reinforcement_candidate(const math::Vec3& requested, const std::uint32_t attempt,
    const math::Fixed yaw, const std::optional<std::array<math::Fixed, 4>>& bounds) {
    return tactical::reinforcement_search_candidate(requested, attempt, yaw, bounds);
}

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
                tf->second.units.push_back(arrived->id);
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
