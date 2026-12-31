#include "session_impl.hpp"
#include "encoding.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/corruption_actions.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "observer_internal.hpp"

#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

namespace eawr::sim::galactic {
namespace {
using math::Fixed;
using CorruptionType = corruption_fixture::Type;
template<class Rows, class Id, class Key> auto find(Rows& rows, Id id, Key key) {
    const auto at = std::lower_bound(rows.begin(), rows.end(), id,
        [&](const auto& row, auto value) { return key(row) < value; });
    return at != rows.end() && key(*at) == id ? &*at : nullptr;
}
template<class Rows, class Value, class Key> void put(Rows& rows, Value value, Key key) {
    const auto at = std::lower_bound(rows.begin(), rows.end(), key(value),
        [&](const auto& row, auto id) { return key(row) < id; });
    if (at != rows.end() && key(*at) == key(value)) *at = std::move(value);
    else rows.insert(at, std::move(value));
}
core::Result<void> invalid(const char* message) {
    return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command, message));
}
void add(std::vector<TypeId>& rows, TypeId id) {
    if (!id) return;
    const auto at = std::lower_bound(rows.begin(), rows.end(), id);
    if (at == rows.end() || *at != id) rows.insert(at, id);
}
void remove(std::vector<TypeId>& rows, TypeId id) {
    const auto at = std::lower_bound(rows.begin(), rows.end(), id);
    if (at != rows.end() && *at == id) rows.erase(at);
}
}
std::span<const TypeId> GalacticSession::Impl::corruption_local_unlocks(PlanetId planet, PlayerId player) const {
    const auto* row = ability_host ? find(ability_host->planet_entitlements, std::pair{planet, player},
        [](const auto& r) { return std::pair{r.planet, r.player}; }) : nullptr;
    return row ? std::span<const TypeId>(row->build_unlocks) : std::span<const TypeId>{};
}
std::optional<EntityId> GalacticSession::Impl::corruption_counted_unit(const EntityId id, const CensusObject& live) const {
    if (live.dead || live.delete_pending) return {};
    const auto* policy = find(setup.ability_host->corruption_prerequisites, live.original_type, [](const auto& r) { return r.type; });
    if (policy && policy->consumable && !planets.contains(live.planet)) return {};
    if (live.container && movement_inputs) {
        const auto parent = actor_records.find(live.container);
        const auto* carrier = parent == actor_records.end() ? nullptr : find(movement_inputs->types, parent->second.current_type, [](const auto& r) { return r.type; });
        if (carrier && carrier->transport) return live.container;
    }
    return id;
}
std::size_t GalacticSession::Impl::corruption_unit_count(std::span<const TypeId> alternatives, PlayerId player) const {
    // WGCH-49: eligibility pools the owner's alternatives, unlike the representative consumer.
    std::set<EntityId> identities;
    for (const auto& [id, live] : actor_records) {
        if (live.owner != player || std::find(alternatives.begin(), alternatives.end(), live.original_type) == alternatives.end()) continue;
        if (const auto counted = corruption_counted_unit(id, live)) identities.insert(*counted);
    }
    return identities.size();
}
GalacticSession::Impl::CorruptionDisplayRequirements GalacticSession::Impl::corruption_display_requirements(const PlayerId local) const {
    CorruptionDisplayRequirements result;
    // One actor and one planet pass for the whole publication, never one per planet/slot.
    for (const auto& [id, live] : actor_records) {
        // WGCH-124 / WGCI-3: representative art looks at every owner's live actors; the counts stay owner-scoped.
        if (!live.dead && !live.delete_pending) result.present_types.insert(live.original_type);
        if (live.owner != local) continue;
        if (const auto counted = corruption_counted_unit(id, live)) result.units[live.original_type].push_back(*counted);
    }
    for (const auto& planet : setup.ability_host->corruption_planets) {
        result.planet_types.insert(planet.type);
        const auto entity = planets.find(planet.planet);
        if (entity != planets.end() && registry.get<session_detail::PlanetData>(entity->second).owner == local)
            result.owned_planet_types.insert(planet.type);
    }
    return result;
}
bool GalacticSession::corruption_dialog_prepared(const PlayerId player, const PlanetId planet) const {
    if (!player || !planet || !impl_->ability_host) return false;
    for (const auto& preparation : impl_->ability_host->preparations) {
        if (!preparation.open || preparation.kind != AbilityKind::corruption || preparation.planet != planet) continue;
        const auto actor = impl_->actor_records.find(preparation.actor);
        if (actor != impl_->actor_records.end() && actor->second.owner == player
            && !actor->second.dead && !actor->second.delete_pending) return true;
    }
    return false;
}
bool GalacticSession::corruption_dialog_admitted(const PlayerId player, const PlanetId planet) const {
    if (!player || !planet || !impl_->ability_host) return false;
    if (corruption_dialog_prepared(player, planet)) return true;
    if (!impl_->observer || !impl_->setup.ability_host || !impl_->economy_corruption) return false;
    const auto* beneficiary = find(impl_->economy_corruption->players, player, [](const auto& row) { return row.player; });
    const auto* discovered = find(impl_->observer->records, std::pair{player, planet},
        [](const auto& row) { return std::pair{row.player, row.planet}; });
    return beneficiary && beneficiary->benefits && discovered && discovered->discovered
        && find(impl_->setup.ability_host->corruption_planets, planet, [](const auto& row) { return row.planet; });
}
CorruptionMenu GalacticSession::Impl::corruption_display_menu(const PlayerId local, const PlanetId planet,
    const AbilityPreparation* preparation, CorruptionDisplayRequirements& requirements) const {
    CorruptionMenu result; result.player = local; result.planet = planet;
    result.information_only = preparation == nullptr;
    if (preparation) { result.actor = preparation->actor; result.preparation = preparation->id; }
    const auto* location = find(setup.ability_host->corruption_planets, planet, [](const auto& r) { return r.planet; });
    const auto* account = economy ? find(economy->players, local, [](const auto& r) { return r.player; }) : nullptr;
    const auto* usage = find(ability_host->corruption_usage, local, [](const auto& r) { return r.player; });
    if (!location || !account || !usage) return result;
    for (std::size_t slot = 0; slot < location->slots.size(); ++slot) {
        const auto& choice = location->slots[slot];
        if (choice.type == CorruptionType::none) continue;
        ObservedCorruptionChoice row; row.slot = static_cast<unsigned>(slot + 1); row.live_choice = choice;
        if (preparation) {
            const auto at = std::find_if(preparation->corruption_choices.begin(), preparation->corruption_choices.end(),
                [slot](const auto& value) { return value.slot == slot; });
            if (at == preparation->corruption_choices.end()) continue;
            row.live_prepared = prepared_ability(*preparation, static_cast<std::uint32_t>(at - preparation->corruption_choices.begin()));
        }
        row.prepared.choice.type = choice.type;
        row.prepared.choice.credits = row.live_prepared ? row.live_prepared->price : choice.price;
        row.affordable = account->credits >= row.prepared.choice.credits;
        row.completed_missions = usage->uses[static_cast<std::size_t>(choice.required_mission_type)];
        row.missions_satisfied = choice.required_mission_type == CorruptionType::none || row.completed_missions >= choice.mission_count;
        auto& live_choice = *row.live_choice;
        std::erase_if(live_choice.planet_types, [&](const auto type) { return !requirements.planet_types.contains(type); });
        row.planets_satisfied = live_choice.planet_types.empty() || std::any_of(live_choice.planet_types.begin(), live_choice.planet_types.end(),
            [&](const auto type) { return requirements.owned_planet_types.contains(type); });
        row.units_satisfied = !choice.unit_count || choice.unit_types.empty();
        if (!choice.unit_types.empty()) {
            // Representative art: first authored alternative that exists anywhere (independent of the pooled count).
            row.required_unit_type = choice.unit_types.front();
            for (const auto type : choice.unit_types) if (requirements.present_types.contains(type)) { row.required_unit_type = type; break; }
            auto alternatives = choice.unit_types;
            std::sort(alternatives.begin(), alternatives.end());
            alternatives.erase(std::unique(alternatives.begin(), alternatives.end()), alternatives.end());
            const auto [at, inserted] = requirements.unit_counts.try_emplace(alternatives, 0);
            if (inserted) {
                std::set<EntityId> identities;
                for (const auto type : alternatives) if (const auto units = requirements.units.find(type); units != requirements.units.end())
                    identities.insert(units->second.begin(), units->second.end());
                at->second = identities.size();
            }
            row.available_units = at->second;
            row.units_satisfied = !choice.unit_count || row.available_units >= choice.unit_count;
        }
        // WGCH-199: a mission whose battle can't be built takes the direct route, so every row has a route. The field
        // stays for presentation fixtures; a live host now always offers the row.
        row.mission_available = true;
        result.choices.push_back(std::move(row));
    }
    return result;
}
std::shared_ptr<const CorruptionMenu> GalacticSession::Impl::publish_corruption_menu(const PlayerId local, std::span<const ObservedPlanet> observations) const {
    if (!ability_host || !setup.ability_host || !observer || !local || !economy) return {};
    for (const auto& menu : ability_host->preparations) {
        if (!menu.open || menu.kind != AbilityKind::corruption) continue;
        const auto actor = actor_records.find(menu.actor);
        if (actor == actor_records.end() || actor->second.owner != local || actor->second.dead || actor->second.delete_pending) continue;
        if (std::none_of(observations.begin(), observations.end(), [&](const auto& row) {
            return row.player == local && row.planet == menu.planet && row.discovered;
        })) continue;
        auto requirements = corruption_display_requirements(local);
        const auto result = corruption_display_menu(local, menu.planet, &menu, requirements);
        return std::make_shared<const CorruptionMenu>(std::move(result));
    }
    return {};
}
std::shared_ptr<const std::vector<CorruptionMenu>> GalacticSession::Impl::publish_corruption_information(
    const PlayerId local, std::span<const ObservedPlanet> observations) const {
    std::vector<CorruptionMenu> menus;
    if (!ability_host || !setup.ability_host || !economy_corruption || !local) return {};
    const auto* player = find(economy_corruption->players, local, [](const auto& r) { return r.player; });
    if (!player || !player->benefits) return {};
    auto requirements = corruption_display_requirements(local);
    // WGCH-121/122: inspection has no actor, preparation, mutation or synchronized draw. Empty planets remain inspectable.
    for (const auto& observation : observations) {
        if (observation.player != local || !observation.discovered) continue;
        if (find(setup.ability_host->corruption_planets, observation.planet, [](const auto& row) { return row.planet; }))
            menus.push_back(corruption_display_menu(local, observation.planet, nullptr, requirements));
    }
    // Sorted by planet: GalacticSnapshot::corruption_information binary-searches it once per frame per hovered planet.
    std::stable_sort(menus.begin(), menus.end(), [](const auto& a, const auto& b) { return a.planet < b.planet; });
    return std::make_shared<const std::vector<CorruptionMenu>>(std::move(menus));
}
bool GalacticSession::Impl::corruption_choice_tactical(const CorruptionChoice& choice, const PlayerId owner) const {
    const auto* player = economy_corruption ? find(economy_corruption->players, owner, [](const auto& r) { return r.player; }) : nullptr;
    // WGCH-198: a mission choice with a map can take the mission route; a land one does when its host offers one (a story
    // game's land mission waits for its Begin, WST-123), and otherwise takes the timed route (owner decisions).
    return !choice.map.empty() && (choice.mode == 2 || choice.mode == 1) && player && player->human
        && ability_host && setup.ability_host && !setup.ability_host->multiplayer && !setup.ability_host->fast_corruption;
}
bool GalacticSession::Impl::corruption_mission_route(const CorruptionChoice& choice, const PlayerId owner,
    const PlanetId target, const std::optional<std::uint64_t> request) const {
    if (!corruption_choice_tactical(choice, owner)) return false;
    if (!corruption_mission_handler || ability_host->missions.size() >= galactic_max_objects) return false;
    if (!corruption_mission_probe) return choice.mode == 2; // only a host that probes can offer a land mission
    const auto planet = planets.find(target);
    if (planet == planets.end()) return false;
    const auto defender = registry.get<session_detail::PlanetData>(planet->second).owner;
    // #7499: an execution's mission is built from the published snapshot. When the owner changed earlier in this tick, that
    // battle would have the wrong defender, or be refused after the charge, so the choice takes the direct route (WGCH-199).
    if (request && snapshot) {
        const auto published = std::find_if(snapshot->planets().begin(), snapshot->planets().end(),
            [&](const auto& row) { return row.id == target; });
        if (published == snapshot->planets().end() || published->owner != defender) return false;
    }
    return corruption_mission_probe(choice, owner, defender, request);
}
core::Result<bool> GalacticSession::Impl::begin_corruption(PlanetId planet, CorruptionType type, Fixed seconds, const bool story) {
    using R = core::Result<bool>;
    auto* row = ability_host ? find(ability_host->transitions, planet, [](const auto& r) { return r.planet; }) : nullptr;
    const auto* economic = economy_corruption ? find(economy_corruption->planets, planet, [](const auto& r) { return r.planet; }) : nullptr;
    if (!row || !economic || economic->destroyed) return R::success(false);
    auto changed = row->transition;
    changed.current = economic->corruption;
    auto started = corruption_fixture::begin(changed, type, seconds, galactic_frames_per_second, clock.galactic_frame);
    if (!started || !started.value()) return started;
    row->transition = changed; corruption_due[changed.end].push_back(planet); touch_abilities();
    // WST-141: told where the transition starts, so a resimulated game tells its story at the same point.
    if (story && ability_story_handler) {
        const AbilityStoryNotice begun{type == CorruptionType::none ? AbilityStoryNotice::Kind::corruption_removal_begun
            : AbilityStoryNotice::Kind::corruption_begun, 0, planet, static_cast<std::uint64_t>(type), {}};
        if (auto told = ability_story_handler(begun); !told) return R::failure(told.error());
    }
    return R::success(true);
}
// WGCH-18/19/189: admission and transition precede payment; consumption is success-only.
void GalacticSession::Impl::execute_removal(const GameCommand& command, const CensusObject& live,
    const GalacticAbilityProfile& profile, PlanetId target, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto actor = live; // successful consumption can erase the canonical actor
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    const auto* service = ability_host ? find(ability_host->actors, actor.id, [](const auto& row) { return row.actor; }) : nullptr;
    const auto* surface = control ? find(control->planets, target, [](const auto& row) { return row.planet; }) : nullptr;
    const auto* content = setup.ability_host ? find(setup.ability_host->corruption_planets, target, [](const auto& row) { return row.planet; }) : nullptr;
    auto* account = economy ? find(economy->players, actor.owner, [](const auto& row) { return row.player; }) : nullptr;
    const auto* policy = ability_host ? find(ability_host->transitions, target, [](const auto& row) { return row.planet; }) : nullptr;
    if (!policy || policy->restricted || !service || !surface || !content || !account || !profile.removal
        || !ground_ability_enabled(profile, *service, AbilityKind::remove_corruption)) return reject();
    const auto index = static_cast<std::size_t>(surface - control->planets.data());
    if (control->state[index].target_player != actor.owner) return reject();
    const auto& ability = *profile.removal;
    if (ability_host->next_request == std::numeric_limits<std::uint64_t>::max()
        || (ability_host->results.size() >= galactic_max_objects
            && !find(ability_host->results, actor.id, [](const auto& row) { return row.actor; }))) return reject();
    const auto cost = math::multiply(content->removal_base_cost, ability.cost_multiplier);
    if (!cost) return reject();
    const auto price = std::max(Fixed{}, cost.value());
    if (price > Fixed{} && account->credits < price) return reject();
    const auto balance = math::subtract(account->credits, price), delta = math::negate(price);
    if (!balance || !delta) return reject();
    std::optional<HeroDefeat> defeat;
    if (ability.causes_despawn) {
        if (!ability_consumption_handler) return reject();
        defeat = prepare_ability_defeat(actor, {}, false);
        if (!defeat) return reject();
        defeat->takes_emptied_transport = true; // #12279
    }
    auto started = begin_corruption(target, CorruptionType::none, ability.seconds);
    if (!started) return stop(started.error());
    if (!started.value()) return reject();
    if (price > Fixed{}) {
        if (credit_notification_handler) {
            const auto notice = credit_notification_handler({CreditNotification::Kind::windfall,
                actor.owner, balance.value(), delta.value(), {}});
            if (!notice) return stop(notice.error());
        }
        account->credits = balance.value(); dirty[static_cast<std::size_t>(StateSection::players)] = true;
    }
    if (ground_ability_story_handler) {
        const auto told = ground_ability_story_handler(actor.owner, target, ability.text_identity);
        if (!told) return stop(told.error());
    }
    events.push_back({tick, GalacticEventKind::corruption_removal_started, command.key.seat,
        target, command.key.sequence, actor.current_type});
    // WGUI-187-S8 (legacy #9823): the begun removal names the planet, in the planet owner's colour, to the acting owner.
    advise_planet_action(GalacticFeedbackNotice::Advisor::removal_begin, AbilityKind::remove_corruption, actor.owner, target, events.size());
    if (defeat) if (auto lost = ability_consumption_handler(*defeat); !lost) return stop(lost.error());
    AbilityResult result{ability_host->next_request++, 0, actor.id, target, actor.owner, 0, AbilityOutcome::purchased};
    result.kind = AbilityKind::remove_corruption;
    put(ability_host->results, std::move(result), [](const auto& row) { return row.actor; });
    touch_abilities(); ++ability_work.executions;
    event.kind = GalacticEventKind::ability_settled; events.push_back(event);
}
core::Result<void> GalacticSession::Impl::capture_corruption(PlanetId planet, PlayerId before, PlayerId after) {
    auto* row = ability_host ? find(ability_host->transitions, planet, [](const auto& r) { return r.planet; }) : nullptr;
    auto* economic = economy_corruption ? find(economy_corruption->planets, planet, [](const auto& r) { return r.planet; }) : nullptr;
    if (!row || !economic) return core::Result<void>::success();
    const auto benefits = [&](PlayerId player) {
        const auto* account = find(economy_corruption->players, player, [](const auto& r) { return r.player; }); return account && account->benefits;
    };
    if (economic->siphon.active && economic->siphon.recipient == after) {
        economic->siphon.active = false; dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    const auto abort = [&] {
        const auto at = corruption_due.find(row->transition.end);
        if (at != corruption_due.end()) { std::erase(at->second, planet); if (at->second.empty()) corruption_due.erase(at); }
        row->transition.target = CorruptionType::none; row->transition.increasing = row->transition.decreasing = false;
        row->transition.start = row->transition.end = 0; touch_abilities();
    };
    bool request = false; CorruptionType target{};
    if (!benefits(before) && benefits(after) && !row->transition.increasing) {
        abort(); request = economic->corruption == CorruptionType::none; target = CorruptionType::racketeering;
    } else if (benefits(before) && !benefits(after)) {
        abort(); request = economic->corruption != CorruptionType::none;
    }
    if (!request) return core::Result<void>::success();
    auto begun = begin_corruption(planet, target, Fixed::from_integer(10).value(), false); // WGCH-168/WGM-195 code duration
    return begun ? core::Result<void>::success() : core::Result<void>::failure(begun.error());
}
core::Result<void> GalacticSession::Impl::finish_corruption_mission(std::uint64_t request, CorruptionMissionState state) {
    auto* mission = ability_host ? find(ability_host->missions, request, [](const auto& r) { return r.request; }) : nullptr;
    if (mission && native_replaying && mission->state == state && state != CorruptionMissionState::queued) return core::Result<void>::success();
    if (!mission || mission->state != CorruptionMissionState::queued || state == CorruptionMissionState::queued
        || state > CorruptionMissionState::cancelled) return invalid("corruption mission result requires an unsettled saved request");
    if (state == CorruptionMissionState::succeeded) {
        auto* usage = find(ability_host->corruption_usage, mission->player, [](const auto& r) { return r.player; });
        if (!usage || usage->uses[static_cast<std::size_t>(mission->choice.type)] == std::numeric_limits<std::uint32_t>::max())
            return invalid("corruption mission recipient or usage is unavailable");
        auto began = begin_corruption(mission->planet, mission->choice.type, Fixed::from_integer(5).value()); // WGCH-10
        if (!began) return core::Result<void>::failure(began.error());
        if (!began.value()) return core::Result<void>::success(); // WGCH-10 ordinary late transition refusal leaves the request unsettled
        ++usage->uses[static_cast<std::size_t>(mission->choice.type)];
    }
    mission->state = state;
    // WGM-81, SND-69: a corruption mission's result voices the chosen slot's authored speech to the local acting owner,
    // the same filter as the direct path (WGCH-09/128). A cancelled request voices nothing. "When permitted" is unverified.
    if (feedback_notice_handler && observer && state != CorruptionMissionState::cancelled && std::find(observer->human_observers.begin(),
            observer->human_observers.end(), mission->player) != observer->human_observers.end()) {
        GalacticFeedbackNotice notice{state == CorruptionMissionState::succeeded ? GalacticFeedbackNotice::Kind::corruption_success_voiced
            : GalacticFeedbackNotice::Kind::corruption_failure_voiced, mission->player, mission->planet, 0};
        notice.slot = static_cast<std::uint8_t>(mission->choice.slot);
        feedback_notice_handler(notice);
    }
    if (corruption_result_handler) {
        auto notified = corruption_result_handler(*mission);
        if (!notified) return notified;
    }
    if (auto* receipt = find(ability_host->results, mission->actor, [](const auto& r) { return r.actor; })) {
        receipt->outcome = state == CorruptionMissionState::succeeded ? AbilityOutcome::purchased
            : state == CorruptionMissionState::cancelled ? AbilityOutcome::cancelled : AbilityOutcome::refused;
    }
    touch_abilities(); return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::service_corruption(const PartitionExecutor& executor, const std::uint64_t tick,
    std::vector<GalacticEvent>& events) {
    const std::size_t preceding_events = events.size();
    if (!ability_host || corruption_due.empty() || corruption_due.begin()->first > clock.galactic_frame)
        return core::Result<void>::success();
    struct Completion { PlanetId planet{}; corruption_fixture::Transition before, after; bool destroyed{}; };
    std::vector<Completion> copied;
    for (auto at = corruption_due.begin(); at != corruption_due.end() && at->first <= clock.galactic_frame; ++at)
        for (const auto id : at->second) {
            const auto* row = find(ability_host->transitions, id, [](const auto& r) { return r.planet; });
            const auto* economic = find(economy_corruption->planets, id, [](const auto& r) { return r.planet; });
            if (row && economic && row->transition.active() && row->transition.end == at->first)
                copied.push_back({id, row->transition, {}, economic->destroyed});
        }
    std::sort(copied.begin(), copied.end(), [](const auto& a, const auto& b) { return a.planet < b.planet; });
    auto staged = copied;
    const auto partitions = std::min(executor.worker_count(), std::max(std::size_t{1}, copied.size()));
    auto phase = executor.execute_phase("galactic-corruption-completion", partitions, [&](std::size_t partition) {
        const auto range = PartitionRange{partition * copied.size() / partitions, (partition + 1) * copied.size() / partitions};
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& input = copied[i];
            staged[i].after = {input.destroyed ? CorruptionType::none : input.before.target,
                CorruptionType::none, false, false, 0, 0, clock.galactic_frame};
        }
    });
    if (!phase) return phase;
    corruption_due.erase(corruption_due.begin(), corruption_due.upper_bound(clock.galactic_frame));
    for (const auto& item : staged) {
        auto* row = find(ability_host->transitions, item.planet, [](const auto& r) { return r.planet; });
        row->transition = item.after;
        if (item.destroyed) continue; // ruins abort; no reward or repeat callback
        auto applied = apply_corruption_completion(item.planet, item.before.current, item.after.current, {}, preceding_events, &events, tick);
        if (!applied) return applied;
    }
    touch_abilities(); return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::apply_corruption_completion(PlanetId planet, CorruptionType old, CorruptionType next,
    std::optional<PlayerId> recipient, std::optional<std::size_t> preceding_events, std::vector<GalacticEvent>* revolt_events,
    const std::uint64_t revolt_tick) {
    auto* economic = find(economy_corruption->planets, planet, [](const auto& r) { return r.planet; });
    if (!economic || economic->destroyed) return invalid("corruption completion planet unavailable");
    economic->corruption = next;
    if (old == CorruptionType::intimidation || next == CorruptionType::intimidation)
        if (auto refreshed = refresh_planet_technology_price(planet); !refreshed) return refreshed;
    dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    // Publish the same authoritative type to existing movement/visibility inputs.
    // These are action commits, never an idle rescan or a second corruption owner.
    const bool corrupted = next != CorruptionType::none;
    if (movement_inputs) {
        const auto* before = find(movement_inputs->planets, planet, [](const auto& r) { return r.planet; });
        if (before && before->corrupted != corrupted) {
            auto updated = std::make_shared<MovementSetup>(*movement_inputs);
            find(updated->planets, planet, [](const auto& r) { return r.planet; })->corrupted = corrupted;
            movement_inputs = std::move(updated); dirty[static_cast<std::size_t>(StateSection::movement)] = true;
        }
    }
    if (observer) {
        auto* location = find(observer->planets, planet, [](const auto& r) { return r.planet; });
        if (location) {
            location->corrupted = corrupted;
            const auto presence = observer_detail::presence(*observer, sorted_fleets(), movement_inputs.get(), actor_inputs());
            for (auto& record : observer->records) if (record.planet == planet) {
                const auto* player = find(observer->players, record.player, [](const auto& r) { return r.player; });
                if (player) observer_detail::refresh(record, *player, *location, presence, clock.galactic_frame);
            }
            dirty[static_cast<std::size_t>(StateSection::observer)] = true;
        }
    }
    invalidate_observer_projection();
    const auto* authored = find(setup.ability_host->corruption_planets, planet, [](const auto& r) { return r.planet; });
    const auto reward = [&](CorruptionType type) -> const CorruptionChoice* {
        if (!authored || type == CorruptionType::none) return nullptr;
        const auto at = std::find_if(authored->slots.begin(), authored->slots.end(), [&](const auto& s) { return s.type == type; });
        return at == authored->slots.end() ? nullptr : &*at;
    };
    if (corruption_completion_handler) {
        auto notified = corruption_completion_handler(planet, old, next, CorruptionCompletionPhase::state_committed, ability_host->planet_entitlements);
        if (!notified) return notified;
    }
    const auto* added = reward(next); const auto* removed = reward(old);
    const auto beneficiary = std::find_if(economy_corruption->players.begin(), economy_corruption->players.end(),
        [&](const auto& p) { return recipient ? p.player == *recipient : p.benefits; }); // WGCH-161: current first beneficiary, never retained actor owner
    // WGP-54/WGCH-75: a due completion voices the local owner first, otherwise
    // the designated beneficiary if local. Startup and ruins cleanup are silent.
    if (preceding_events && feedback_notice_handler && observer) {
        const auto location = planets.find(planet);
        const auto owner = location == planets.end() ? 0 : registry.get<session_detail::PlanetData>(location->second).owner;
        for (const auto local : observer->human_observers) if (owner == local || (beneficiary != economy_corruption->players.end() && beneficiary->player == local))
            feedback_notice_handler({next == CorruptionType::none ? GalacticFeedbackNotice::Kind::corruption_removed
                : GalacticFeedbackNotice::Kind::planet_corrupted, local, planet, *preceding_events});
    }
    for (const auto& player : setup.ability_host->corruption_players) {
        const auto key = std::pair{planet, player.player};
        auto* entitlements = find(ability_host->planet_entitlements, key, [](const auto& r) { return std::pair{r.planet, r.player}; });
        if (!entitlements) {
            put(ability_host->planet_entitlements, PlanetAbilityEntitlements{planet, player.player, {}, {}, {}},
                [](const auto& r) { return std::pair{r.planet, r.player}; });
            entitlements = find(ability_host->planet_entitlements, key, [](const auto& r) { return std::pair{r.planet, r.player}; });
        }
        add(entitlements->automatic_upgrades, player.automatic_upgrades[static_cast<std::size_t>(next)]);
        remove(entitlements->automatic_upgrades, player.automatic_upgrades[static_cast<std::size_t>(old)]);
    }
    if (corruption_completion_handler) {
        auto notified = corruption_completion_handler(planet, old, next, CorruptionCompletionPhase::automatic_upgrades, ability_host->planet_entitlements);
        if (!notified) return notified;
    }
    if (beneficiary != economy_corruption->players.end()) {
        const auto* player = find(setup.ability_host->corruption_players, beneficiary->player, [](const auto& r) { return r.player; });
        if (!player) return invalid("corruption beneficiary missing authored inputs");
        auto* entitlements = find(ability_host->planet_entitlements, std::pair{planet, player->player}, [](const auto& r) { return std::pair{r.planet, r.player}; });
        if (added && added->credit_reward > Fixed{}) {
            auto* account = find(economy->players, player->player, [](const auto& r) { return r.player; });
            if (!account) return invalid("corruption reward recipient unavailable");
            auto paid = adjusted_credits(account->credits, added->credit_reward, credit_multiplier(player->player), account->credit_cap);
            if (!paid) return core::Result<void>::failure(paid.error());
            auto delta = math::subtract(paid.value(), account->credits);
            if (!delta) return core::Result<void>::failure(delta.error());
            if (credit_notification_handler) {
                auto notice = credit_notification_handler({CreditNotification::Kind::windfall, player->player, paid.value(), delta.value(), {}});
                if (!notice) return notice;
            }
            account->credits = paid.value();
            dirty[static_cast<std::size_t>(StateSection::players)] = true;
        }
        if (added) {
            add(entitlements->tactical_upgrades, added->tactical_upgrade);
            if (added->unlock_build_cost > Fixed{}) add(entitlements->build_unlocks, added->build_unlock);
        }
        if (removed) {
            remove(entitlements->tactical_upgrades, removed->tactical_upgrade);
            remove(entitlements->build_unlocks, removed->build_unlock);
        }
    }
    if (corruption_completion_handler) {
        auto notified = corruption_completion_handler(planet, old, next, CorruptionCompletionPhase::rewards, ability_host->planet_entitlements);
        if (!notified) return notified;
    }
    // WGCH-13/17: the revolt is the last completion effect, and only the removal of a corrupt-militia type enters it.
    if (revolt_events && old == CorruptionType::militia && next == CorruptionType::none) {
        auto revolted = corruption_revolt(planet, revolt_tick, *revolt_events);
        if (!revolted) return revolted;
    }
    touch_abilities(); return core::Result<void>::success();
}
void GalacticSession::Impl::clear_planet_site(std::size_t index) {
    auto& presence = control->planets[index];
    presence.starbase = {}; presence.special_control.clear(); presence.production_owner = {};
    clear_control_structures(index);
    refresh_ground_base_level(index);
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
}
core::Result<void> GalacticSession::Impl::retreat_landed_forces(PlanetId planet, std::size_t index, PlayerId owner,
    std::vector<GalacticEvent>& events) {
    const auto& landed = control->planets[index].landed;
    if (std::none_of(landed.begin(), landed.end(), [&](const auto& force) { return force.owner == owner; }))
        return core::Result<void>::success();
    auto destination = select_retreat_destination(sorted_planets(), &*control, sorted_fleets(), movement_inputs.get(), actor_inputs(), planet, owner, true);
    if (!destination) return core::Result<void>::failure(destination.error());
    // WGM-140/141: where the destination is this planet the force still leaves the surface, into a fleet that stays in this orbit.
    return retreat_departure(owner, planet, destination.value(), true, {}, {}, events);
}
core::Result<void> GalacticSession::Impl::retreat_orbiting_forces(PlanetId planet, PlayerId owner, std::vector<GalacticEvent>& events) {
    // WGM-61: the reverse of the order in which the fleets entered the orbit.
    std::vector<std::pair<std::uint64_t, FleetId>> orbiting;
    for (const auto& [id, handle] : fleets) {
        const auto& fleet = registry.get<session_detail::FleetData>(handle);
        if (fleet.owner == owner && fleet.orbit == planet && !fleet.motion.transit) orbiting.emplace_back(fleet.motion.orbit_entry, id);
    }
    if (orbiting.empty()) return core::Result<void>::success();
    std::sort(orbiting.rbegin(), orbiting.rend());
    std::vector<FleetId> leaving;
    for (const auto& row : orbiting) leaving.push_back(row.second);
    auto destination = select_retreat_destination(sorted_planets(), &*control, sorted_fleets(), movement_inputs.get(), actor_inputs(), planet, owner, false);
    if (!destination) return core::Result<void>::failure(destination.error());
    if (destination.value() == planet) { count_retreats(leaving); return core::Result<void>::success(); } // WGM-99 cancels the equal-endpoint orbital fallback
    return retreat_departure(owner, planet, destination.value(), false, leaving, {}, events);
}
core::Result<void> GalacticSession::Impl::revolt_planet_forces(PlanetId planet, std::size_t index, std::vector<GalacticEvent>& events) {
    // A galaxy without live movement inputs has no movement system to retreat through (the departure needs them).
    if (!setup.movement || !setup.fleet_control || !graph) return core::Result<void>::success();
    // WGCH-17: the distinct owners, from the orbit in the order the fleets entered it, then from the ground.
    std::vector<std::tuple<std::uint64_t, FleetId, PlayerId>> orbiting;
    for (const auto& [id, handle] : fleets) {
        const auto& fleet = registry.get<session_detail::FleetData>(handle);
        if (fleet.orbit == planet && !fleet.motion.transit) orbiting.emplace_back(fleet.motion.orbit_entry, id, fleet.owner);
    }
    std::sort(orbiting.begin(), orbiting.end());
    std::vector<PlayerId> owners;
    const auto note = [&](PlayerId owner) { if (owner && std::find(owners.begin(), owners.end(), owner) == owners.end()) owners.push_back(owner); };
    for (const auto& row : orbiting) note(std::get<2>(row));
    for (const auto& force : control->planets[index].landed) note(force.owner);
    for (const auto owner : owners) {
        // Surface first (#7983): a lifted force that stays in this orbit leaves with the orbital retreat.
        if (auto left = retreat_landed_forces(planet, index, owner, events); !left) return left;
        if (auto left = retreat_orbiting_forces(planet, owner, events); !left) return left;
    }
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::faction_change_forces(PlanetId planet, std::size_t index, PlayerId previous,
    std::vector<GalacticEvent>& events) {
    if (!previous || !setup.movement || !setup.fleet_control || !graph) return core::Result<void>::success();
    // WST-42 (#7983): orbit first, so a lifted force stays in the orbit when nobody else holds it.
    if (auto left = retreat_orbiting_forces(planet, previous, events); !left) return left;
    return retreat_landed_forces(planet, index, previous, events);
}
core::Result<void> GalacticSession::Impl::depart_planet_forces(PlanetId planet, std::size_t index, PlayerId previous,
    std::vector<GalacticEvent>& events, PlayerId incoming) {
    const auto& landed = control->planets[index].landed;
    const bool reserved = std::any_of(landed.begin(), landed.end(), [&](const auto& force) { return force.owner == previous; });
    const auto before = next_id;
    const auto owner = incoming ? incoming : registry.get<session_detail::PlanetData>(planets.at(planet)).owner;
    if (auto left = remove_planet_forces(planet, index, previous, owner, events); !left) return left;
    if (reserved && next_id == before) ++next_id;
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::remove_planet_forces(PlanetId planet, std::size_t index, PlayerId previous,
    PlayerId new_owner, std::vector<GalacticEvent>& events) {
    // Retail asks whether the previous owner is the local player. A galaxy session has no local machine, so this is a
    // human seat, which every peer agrees on. A session without the hero facts and the return owner (a bare galaxy, never a
    // campaign) has nobody to schedule a destroyed hero's return, so it only sends the old owner's forces away.
    if (!setup.ability_host || !ability_consumption_handler || std::any_of(seats.begin(), seats.end(),
            [&](const Seat& row) { return row.kind == SeatKind::human && row.player == previous; }))
        return faction_change_forces(planet, index, previous, events);
    const auto& landed = control->planets[index].landed;
    bool forces = std::any_of(landed.begin(), landed.end(), [&](const auto& force) { return force.owner != new_owner; });
    for (const auto& fleet : sorted_fleets())
        forces = forces || (fleet.orbit == planet && !fleet.motion.transit && fleet.owner != new_owner);
    if (!forces) return core::Result<void>::success();
    std::vector<HeroDefeat> losses;
    // Landed transports first, then the fleets: the order the heroes are queued in (debug build).
    bool planned = true;
    for (auto at = landed.rbegin(); planned && at != landed.rend(); ++at)
        if (at->owner != new_owner) planned = plan_container_loss(at->id, at->type, at->owner, losses, {});
    planned = planned && plan_orbit_loss(planet, {}, losses, new_owner);
    if (!planned) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
        "a planet change could not plan the removal of its forces"));
    for (const auto& loss : losses)
        if (auto lost = ability_consumption_handler(loss); !lost) return lost;
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::corruption_revolt(PlanetId planet, const std::uint64_t tick, std::vector<GalacticEvent>& events) {
    // WGCH-17 (debug build GCH-E08): clear the special structures and the starbase, then request each distinct owner's
    // surface and orbital retreat (owners from the orbital fleets first, then the landed forces), then clear the
    // political modifiers and process neutral allegiance at 1. The destinations are WGM-61..63; a departure is
    // ordinary movement, so the forces leave over time and the next control service sees them until they do.
    // The allegiance change is an ordinary change of owner (WGA-513 stamps it), so it takes the shared owner commit.
    if (!control) return core::Result<void>::success();
    const auto row = find(control->planets, planet, [](const auto& r) { return r.planet; });
    if (!row) return core::Result<void>::success();
    const auto index = static_cast<std::size_t>(row - control->planets.data());
    auto& presence = control->planets[index];
    clear_planet_site(index);
    // WGUI-187-S8 (legacy #9823): the planetary revolt line, in the colour of the planet's owner before the revolt, for every
    // human observer (the viewer keeps it to a planet its player has discovered).
    if (const auto owned = planets.find(planet); owned != planets.end() && feedback_notice_handler && observer) {
        GalacticFeedbackNotice line{}; line.planet = planet; line.advisor = GalacticFeedbackNotice::Advisor::planetary_revolt;
        line.colour_player = registry.get<session_detail::PlanetData>(owned->second).owner;
        advise(line, 0, events.size());
    }
    if (auto retreated = revolt_planet_forces(planet, index, events); !retreated) return retreated;
    presence.transition_modifiers.clear();
    const auto neutral = std::find_if(control->players.begin(), control->players.end(), [](const auto& player) { return player.neutral; });
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
    invalidate_observer_projection();
    if (neutral == control->players.end() || index >= control->state.size() || !planets.contains(planet))
        return core::Result<void>::success();
    record_planet_change(planet, registry.get<session_detail::PlanetData>(planets.at(planet)).owner, neutral->player); // WGP-101
    return force_planet_owner(planet, neutral->player, tick, events, Fixed::from_integer(1).value());
}
core::Result<void> GalacticSession::Impl::story_planet_faction(PlanetId planet, PlayerId new_owner, std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool departures) {
    // WST-42: clear the special structures and the starbase, remove the previous owner's forces (remove_planet_forces),
    // remove the political-control modifiers, then give the planet to the named faction's player at full control.
    const auto row = find(control->planets, planet, [](const auto& r) { return r.planet; });
    if (!row || !planets.contains(planet)) return core::Result<void>::success();
    const auto index = static_cast<std::size_t>(row - control->planets.data());
    const auto previous = registry.get<session_detail::PlanetData>(planets.at(planet)).owner;
    clear_planet_site(index);
    if (departures && previous != new_owner)
        if (auto removed = remove_planet_forces(planet, index, previous, new_owner, events); !removed) return removed;
    control->planets[index].transition_modifiers.clear();
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
    const auto one = Fixed::from_integer(1);
    if (!one) return core::Result<void>::failure(one.error());
    return force_planet_owner(planet, new_owner, tick, events, one.value());
}
core::Result<void> GalacticSession::Impl::initialize_corruption() {
    if (!ability_host) return core::Result<void>::success();
    for (const auto& request : setup.ability_host->initial_corruption) {
        auto applied = apply_corruption_completion(request.planet, CorruptionType::none, request.type, request.recipient);
        if (!applied) return applied;
        auto* row = find(ability_host->transitions, request.planet, [](const auto& r) { return r.planet; });
        row->transition = {request.type, CorruptionType::none, false, false, 0, 0, 0};
    }
    return core::Result<void>::success();
}

void GalacticSession::Impl::prepare_corruption(const GameCommand& command, const CensusObject& actor,
    std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto& request = std::get<PrepareGalacticAbility>(command.payload);
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    const auto* target = find(setup.ability_host->corruption_planets, request.planet, [](const auto& r) { return r.planet; });
    const auto* economic = find(economy_corruption->planets, request.planet, [](const auto& r) { return r.planet; });
    const auto* state = find(ability_host->transitions, request.planet, [](const auto& r) { return r.planet; });
    const auto* profile = find(setup.ability_host->profiles, actor.current_type, [](const auto& r) { return r.type; });
    if (!target || !economic || !state || !profile || !profile->corruption || !control || state->restricted
        || economic->destroyed || economic->corruption != CorruptionType::none || state->transition.active()
        || !target->retains_influence || std::find(setup.ability_host->activated_corruption_abilities.begin(),
            setup.ability_host->activated_corruption_abilities.end(), profile->corruption->name) == setup.ability_host->activated_corruption_abilities.end()) return reject();
    const auto* political = find(control->planets, request.planet, [](const auto& r) { return r.planet; });
    const auto planet_entity = planets.find(request.planet);
    if (planet_entity == planets.end()) return reject();
    const auto object_owner = registry.get<session_detail::PlanetData>(planet_entity->second).owner;
    const auto* owner_player = find(control->players, object_owner, [](const auto& r) { return r.player; });
    if (!political || !owner_player || owner_player->neutral || object_owner == actor.owner) return reject();
    for (const auto& relation : control->relations)
        if (relation.player == actor.owner && relation.other == object_owner && relation.allied) return reject();
    if (actor.container) {
        EntityId parent = actor.container; std::set<EntityId> ancestry;
        while (parent) {
            if (!ancestry.insert(parent).second || ancestry.size() > galactic_max_objects) return reject();
            const auto fleet = fleets.find(parent);
            if (fleet != fleets.end()) {
                const auto& members = registry.get<session_detail::FleetData>(fleet->second).members;
                std::vector<FleetMember> pending_members(members.begin(), members.end()); std::set<EntityId> visited;
                std::size_t count{};
                while (!pending_members.empty()) {
                    const auto member = pending_members.back(); pending_members.pop_back();
                    if (!visited.insert(member.id).second || visited.size() > galactic_max_objects) return reject();
                    const auto* traits = movement_inputs ? find(movement_inputs->types, member.type, [](const auto& r) { return r.type; }) : nullptr;
                    if (movement_inputs && !traits) return reject();
                    if (traits && (traits->squadron || traits->fleet_container)) {
                        const auto* contents = find(movement_inputs->contents, member.id, [](const auto& r) { return r.container; });
                        if (!contents) return reject();
                        pending_members.insert(pending_members.end(), contents->children.begin(), contents->children.end());
                    } else if (++count > 1) return reject(); // WGCH-02: transport payloads are a separate lookup
                }
                break;
            }
            const auto contained = actor_records.find(parent);
            if (contained == actor_records.end()) return reject();
            parent = contained->second.container;
        }
    }
    AbilityPreparation prepared; prepared.actor = actor.id;
    prepared.planet = request.planet; prepared.kind = AbilityKind::corruption; prepared.open = true;
    for (std::size_t i = 0; i < target->slots.size(); ++i) {
        const auto& choice = target->slots[i];
        if (choice.type == CorruptionType::none) continue;
        prepared.corruption_choices.push_back({choice.type, static_cast<std::uint8_t>(i)});
        prepared.offers.push_back({static_cast<std::uint32_t>(i + 1), choice.price, false});
    }
    if (prepared.corruption_choices.empty()) return reject();
    const auto* player = find(economy_corruption->players, actor.owner, [](const auto& r) { return r.player; });
    if (!player) return reject();
    std::optional<std::uint32_t> selected;
    if (!player->human) {
        // Preparation and execution each allocate one request in this command.
        if (ability_host->next_request >= std::numeric_limits<std::uint64_t>::max() - 1) return reject();
        // WGCH-03/49/50: AI checks every prerequisite before sampling in slot order.
        const auto* account = economy ? find(economy->players, actor.owner, [](const auto& r) { return r.player; }) : nullptr;
        const auto* usage = find(ability_host->corruption_usage, actor.owner, [](const auto& r) { return r.player; });
        if (!account || !usage) return reject();
        std::vector<std::pair<std::uint32_t, Fixed>> options;
        Fixed total;
        for (std::uint32_t i = 0; i < prepared.corruption_choices.size(); ++i) {
            const auto& choice = target->slots[prepared.corruption_choices[i].slot];
            if (account->credits < choice.price
                || (choice.required_mission_type != CorruptionType::none
                    && usage->uses[static_cast<std::size_t>(choice.required_mission_type)] < choice.mission_count)
                || (choice.unit_count && !choice.unit_types.empty()
                    && corruption_unit_count(choice.unit_types, actor.owner) < choice.unit_count)) continue;
            bool active_requirement = false, owned_requirement = false;
            for (const auto& location : setup.ability_host->corruption_planets) {
                if (std::find(choice.planet_types.begin(), choice.planet_types.end(), location.type) == choice.planet_types.end()) continue;
                active_requirement = true;
                const auto entity = planets.find(location.planet);
                if (entity != planets.end() && registry.get<session_detail::PlanetData>(entity->second).owner == actor.owner)
                    owned_requirement = true;
            }
            if (active_requirement && !owned_requirement) continue;
            const auto weight = corruption_actions::ai_score(choice.type, usage->uses[static_cast<std::size_t>(choice.type)]);
            if (weight <= Fixed{}) continue;
            options.emplace_back(i, weight);
            auto sum = math::add(total, weight);
            if (!sum) return stop(sum.error());
            total = sum.value();
        }
        if (options.empty()) return reject();
        auto draw = economy_draw(*economy_corruption, setup.seed);
        if (!draw) return stop(draw.error());
        dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        auto threshold = math::multiply(total, draw.value());
        if (!threshold) return stop(threshold.error());
        const auto limit = std::min(threshold.value(), Fixed::from_raw(total.raw() - 1));
        Fixed cumulative;
        for (const auto& [index, weight] : options) {
            auto sum = math::add(cumulative, weight);
            if (!sum) return stop(sum.error());
            cumulative = sum.value();
            if (limit < cumulative) { selected = index; break; }
        }
        if (!selected) return stop("no corruption choice was drawn");
    }
    prepared.id = ability_host->next_request++;
    const auto choice = selected ? std::optional{prepared_ability(prepared, *selected)} : std::nullopt;
    put(ability_host->preparations, std::move(prepared), [](const auto& r) { return r.actor; }); touch_abilities();
    if (choice) {
        ++ability_work.executions;
        execute_corruption(command, actor, *choice, tick, events); return;
    }
    event.kind = GalacticEventKind::ability_prepared; event.value = ability_host->next_request - 1; events.push_back(event);
}
void GalacticSession::Impl::execute_corruption(const GameCommand& command, const CensusObject& actor,
    const PreparedAbility& prepared, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    auto* account = economy ? find(economy->players, actor.owner, [](const auto& r) { return r.player; }) : nullptr;
    auto* usage = find(ability_host->corruption_usage, actor.owner, [](const auto& r) { return r.player; });
    const auto* target = find(setup.ability_host->corruption_planets, prepared.planet, [](const auto& r) { return r.planet; });
    const auto* economic = find(economy_corruption->planets, prepared.planet, [](const auto& r) { return r.planet; });
    const auto* transition = find(ability_host->transitions, prepared.planet, [](const auto& r) { return r.planet; });
    if (!account || !usage || !target || !economic || !transition || transition->restricted || economic->destroyed || transition->transition.active()
        || economic->corruption != CorruptionType::none || prepared.corruption.slot >= 3 || account->credits < prepared.price
        || !ability_consumption_handler) return reject();
    auto defeat = prepare_ability_defeat(actor, Fixed{}, true);
    if (!defeat) return reject();
    const auto& choice = target->slots[prepared.corruption.slot];
    if (choice.type != prepared.corruption.type) return reject();
    // WGCH-199 (owner-requested deviation): a mission whose battle this host can't build takes the direct route (the one
    // the original uses for AI and multiplayer) instead of being refused. The route is decided before the debit, the
    // prerequisite consumption and the RNG draws, by the same pure predicate the menu asks.
    const bool tactical = corruption_mission_route(choice, actor.owner, prepared.planet, ability_host->next_request);
    // WGCH-05/72: charge before the stale unit recheck, with no refund on later refusal.
    if (prepared.price > Fixed{}) {
        auto balance = math::subtract(account->credits, prepared.price), delta = math::negate(prepared.price);
        if (!balance || !delta) return stop(balance ? delta.error() : balance.error());
        if (credit_notification_handler) {
            auto notice = credit_notification_handler({CreditNotification::Kind::windfall, actor.owner, balance.value(), delta.value(), {}});
            if (!notice) return stop(notice.error());
        }
        account->credits = balance.value(); dirty[static_cast<std::size_t>(StateSection::players)] = true;
    }
    if (choice.unit_count && !choice.unit_types.empty() && corruption_unit_count(choice.unit_types, actor.owner) < choice.unit_count) return reject();
    struct Candidate { CensusObject actor; EntityId removal{}; bool consume{}, named{}; std::uint32_t weight{}; };
    std::vector<Candidate> candidates;
    // WGCH-124: the representative getter has no ownership filter; an enemy instance can select it.
    TypeId representative = choice.unit_types.empty() ? 0 : choice.unit_types.front();
    for (const auto type : choice.unit_types) {
        if (std::any_of(actor_records.begin(), actor_records.end(), [&](const auto& entry) {
            return entry.second.original_type == type && !entry.second.dead && !entry.second.delete_pending;
        })) { representative = type; break; }
    }
    if (representative && choice.unit_count) {
        const auto type = representative;
        std::set<EntityId> seen;
        const auto* policy = find(setup.ability_host->corruption_prerequisites, type, [](const auto& r) { return r.type; });
        for (const auto& [id, row] : actor_records) {
            if (row.owner != actor.owner || row.original_type != type || row.dead || row.delete_pending
                || (policy && policy->consumable && !planets.contains(row.planet))) continue;
            EntityId removal = id;
            if (policy && !policy->named && row.container && movement_inputs) {
                const auto parent = actor_records.find(row.container);
                const auto* carrier = parent == actor_records.end() ? nullptr : find(movement_inputs->types,
                    parent->second.current_type, [](const auto& r) { return r.type; });
                if (carrier && carrier->transport) removal = row.container;
            }
            if (seen.insert(removal).second) candidates.push_back({row, removal, policy && policy->consumable, policy && policy->named, 0});
        }
    }
    const auto count = std::min(candidates.size(), static_cast<std::size_t>(choice.unit_count));
    if (count && candidates.front().consume && !candidates.front().named) {
        // WGCH-212: a 15-bit draw (the weight is four times it over 32767); equal weights consume the larger identity first.
        for (auto& candidate : candidates) {
            auto draw = economy_draw(*economy_corruption, setup.seed);
            if (!draw) return stop(draw.error());
            candidate.weight = static_cast<std::uint32_t>(draw.value().raw() * 32768 / Fixed::scale);
        }
        dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.weight != b.weight ? a.weight > b.weight : a.removal > b.removal;
        });
    }
    if (count && candidates.front().consume && candidates.front().named && candidates.size() != 1) return reject(); // named-instance ambiguity seam
    for (std::size_t i = 0; i < count; ++i) {
        const auto& candidate = candidates[i]; if (!candidate.consume) continue;
        if (candidate.named) {
            auto prerequisite = prepare_ability_defeat(candidate.actor, Fixed{}, true);
            if (!prerequisite) return reject();
            // Named prerequisites remove only that instance, never siblings; a transport it empties goes with it (#12279).
            prerequisite->companions.clear(); prerequisite->removed_objects.clear(); prerequisite->parent = HeroParent::none;
            prerequisite->takes_emptied_transport = true;
            if (auto consumed = ability_consumption_handler(*prerequisite); !consumed) return stop(consumed.error());
        } else {
            HeroDefeat consumed; consumed.id = candidate.removal; consumed.type = consumed.respawn_type = candidate.actor.original_type; consumed.owner = candidate.actor.owner;
            std::vector<EntityId> nested{candidate.removal}; std::set<EntityId> visited;
            while (!nested.empty()) {
                const auto id = nested.back(); nested.pop_back();
                if (!visited.insert(id).second) continue;
                if (visited.size() > galactic_max_objects) return stop("a container holds too many nested objects");
                consumed.removed_objects.push_back(id);
                const auto* contents = movement_inputs ? find(movement_inputs->contents, id, [](const auto& r) { return r.container; }) : nullptr;
                if (contents) for (const auto& child : contents->children) nested.push_back(child.id);
            }
            auto lost = ability_consumption_handler(consumed);
            if (!lost) return stop(lost.error());
        }
    }
    const auto request = ability_host->next_request++;
    if (tactical) {
        // WGCH-72/127: a failed mission queue can follow the debit and prerequisite consumption; the refusal is retail
        // order. The handler and the table room were checked before the debit by corruption_mission_route (#7466).
        LiveCorruptionMission mission{request, actor.id, prepared.planet, actor.owner, prepared.corruption, CorruptionMissionState::queued};
        auto queued = corruption_mission_handler(mission, choice);
        if (!queued) return stop(queued.error());
        if (!queued.value()) { touch_abilities(); return reject(); }
        ability_host->missions.push_back(mission);
        // An accepted mission begins: the chosen slot's authored commencing speech reaches the local acting owner.
        if (feedback_notice_handler && observer && std::find(observer->human_observers.begin(), observer->human_observers.end(),
                actor.owner) != observer->human_observers.end()) {
            GalacticFeedbackNotice notice{GalacticFeedbackNotice::Kind::corruption_commencing_voiced, actor.owner, prepared.planet, events.size()};
            notice.slot = static_cast<std::uint8_t>(prepared.corruption.slot);
            feedback_notice_handler(notice);
        }
    } else {
        if (usage->uses[static_cast<std::size_t>(choice.type)] == std::numeric_limits<std::uint32_t>::max()) { touch_abilities(); return reject(); }
        auto started = begin_corruption(prepared.planet, choice.type, Fixed::from_integer(5).value());
        if (!started) return stop(started.error());
        if (!started.value()) { touch_abilities(); return reject(); }
        ++usage->uses[static_cast<std::size_t>(choice.type)];
        // WGCH-128: the direct route reports the landing whoever plants. A choice the original plays as a mission reports none,
        // so neither does its timed stand-in here (WGCH-198/199).
        if (ability_story_handler && !corruption_choice_tactical(choice, actor.owner))
            if (auto told = ability_story_handler({AbilityStoryNotice::Kind::hero_landed, actor.owner, prepared.planet, actor.current_type, {}}); !told) return stop(told.error());
        // WST-116: a human's land mission on the timed route (WGCH-198) is played as won for its story.
        const auto* buyer = economy_corruption ? find(economy_corruption->players, actor.owner, [](const auto& r) { return r.player; }) : nullptr;
        if (ability_story_handler && choice.mode == 1 && !choice.map.empty() && !choice.script.empty() && buyer && buyer->human
            && !setup.ability_host->multiplayer && !setup.ability_host->fast_corruption) {
            AbilityStoryNotice skipped{AbilityStoryNotice::Kind::land_mission_skipped, actor.owner, prepared.planet, 0, choice.script};
            if (auto told = ability_story_handler(skipped); !told) return stop(told.error());
        }
    }
    if (auto consumed = ability_consumption_handler(*defeat); !consumed) return stop(consumed.error());
    auto* retained = find(ability_host->preparations, actor.id, [](const auto& r) { return r.actor; }); retained->open = false;
    AbilityResult receipt{request, prepared.preparation, actor.id, prepared.planet, actor.owner, 0, AbilityOutcome::purchased};
    receipt.kind = AbilityKind::corruption;
    put(ability_host->results, std::move(receipt), [](const auto& r) { return r.actor; }); touch_abilities();
    // WGCH-128: a direct start asks every human player for the bearer's activation, as a siphon does (WGCH-207). A choice the
    // original plays as a mission asks for none, so neither does its timed stand-in here (WGCH-198/199). Which ability block the
    // type used, and so whether there is a sound, is the presentation's to read from the data.
    if (!tactical && !corruption_choice_tactical(choice, actor.owner))
        show_ability_effect(AbilityKind::corruption, prepared.planet, events.size(), false, &actor);
    // WGCH-09/128: a direct (non-mission) corruption that began voices the chosen slot's authored success
    // speech/hologram to the local acting owner. Mission successes are voiced from their result, not here.
    // "When permitted" is unverified beyond the local-owner filter; the least visible reading is kept.
    if (!tactical && feedback_notice_handler && observer && std::find(observer->human_observers.begin(),
            observer->human_observers.end(), actor.owner) != observer->human_observers.end()) {
        GalacticFeedbackNotice notice{GalacticFeedbackNotice::Kind::corruption_success_voiced, actor.owner, prepared.planet, events.size()};
        notice.slot = static_cast<std::uint8_t>(prepared.corruption.slot);
        feedback_notice_handler(notice);
    }
    event.kind = GalacticEventKind::ability_settled; event.value = prepared.preparation; events.push_back(event);
}
void GalacticSession::set_corruption_mission_handler(CorruptionMissionHandler handler) { impl_->corruption_mission_handler = std::move(handler); }
void GalacticSession::set_corruption_mission_probe(CorruptionMissionProbe probe) { impl_->corruption_mission_probe = std::move(probe); }
void GalacticSession::set_corruption_completion_handler(CorruptionCompletionHandler handler) { impl_->corruption_completion_handler = std::move(handler); }
void GalacticSession::set_corruption_result_handler(CorruptionResultHandler handler) { impl_->corruption_result_handler = std::move(handler); }
core::Result<bool> GalacticSession::set_corruption_flag(const PlanetId planet, const CorruptionPlanetFlag flag, const bool enabled) {
    using Result = core::Result<bool>;
    if (!planet || flag > CorruptionPlanetFlag::black_market_restricted)
        return Result::failure(detail::diagnostic(diagnostic_codes::invalid_command, "invalid corruption policy input"));
    auto* row = impl_->ability_host ? find(impl_->ability_host->transitions, planet, [](const auto& r) { return r.planet; }) : nullptr;
    if (!row) return Result::success(false);
    auto& value = flag == CorruptionPlanetFlag::restricted ? row->restricted
        : flag == CorruptionPlanetFlag::hologram ? row->hologram_enabled : row->black_market_restricted;
    if (value == enabled) return Result::success(true);
    if (!impl_->native_replaying) {
        std::vector<std::uint8_t> payload;
        detail::put_u8(payload, static_cast<std::uint8_t>(2U + static_cast<unsigned>(flag))); // operations 2 to 4
        detail::put_u64(payload, planet); detail::put_u8(payload, enabled ? 1 : 0);
        auto recorded = append_native_effect(NativeEffectKind::corruption_lifecycle, std::move(payload));
        if (!recorded) return Result::failure(recorded.error());
    }
    value = enabled; impl_->touch_abilities();
    return Result::success(true);
}
core::Result<bool> GalacticSession::begin_corruption(PlanetId planet, CorruptionType type, Fixed seconds) {
    if (!planet || type > CorruptionType::bonded_citizens || seconds < Fixed{}) return core::Result<bool>::failure(detail::diagnostic(diagnostic_codes::invalid_command, "invalid corruption transition input"));
    const auto* row = impl_->ability_host ? find(impl_->ability_host->transitions, planet, [](const auto& r) { return r.planet; }) : nullptr;
    const auto* economic = impl_->economy_corruption ? find(impl_->economy_corruption->planets, planet, [](const auto& r) { return r.planet; }) : nullptr;
    if (!row || !economic || economic->destroyed) return core::Result<bool>::success(false);
    auto probe = row->transition;
    probe.current = economic->corruption;
    auto admission = corruption_fixture::begin(probe, type, seconds, galactic_frames_per_second, impl_->clock.galactic_frame);
    if (!admission || !admission.value()) return admission; // a refused transition writes no native journal
    if (!impl_->native_replaying) {
        std::vector<std::uint8_t> payload; detail::put_u8(payload, 0); detail::put_u64(payload, planet);
        detail::put_u8(payload, static_cast<std::uint8_t>(type)); detail::put_i64(payload, seconds.raw());
        auto recorded = append_native_effect(NativeEffectKind::corruption_lifecycle, std::move(payload));
        if (!recorded) return core::Result<bool>::failure(recorded.error());
    }
    return impl_->begin_corruption(planet, type, seconds);
}
core::Result<void> GalacticSession::finish_corruption_mission(std::uint64_t request, CorruptionMissionState state) {
    const auto* mission = impl_->ability_host ? find(impl_->ability_host->missions, request, [](const auto& r) { return r.request; }) : nullptr;
    if (mission && impl_->native_replaying && mission->state == state && state != CorruptionMissionState::queued) return core::Result<void>::success();
    if (!mission || mission->state != CorruptionMissionState::queued || state == CorruptionMissionState::queued || state > CorruptionMissionState::cancelled)
        return invalid("corruption mission result requires an unsettled saved request");
    if (!impl_->native_replaying) {
        std::vector<std::uint8_t> payload; detail::put_u8(payload, 1); detail::put_u64(payload, request);
        detail::put_u8(payload, static_cast<std::uint8_t>(state));
        auto recorded = append_native_effect(NativeEffectKind::corruption_lifecycle, std::move(payload));
        if (!recorded) return recorded;
    }
    return impl_->finish_corruption_mission(request, state);
}
} // namespace eawr::sim::galactic
