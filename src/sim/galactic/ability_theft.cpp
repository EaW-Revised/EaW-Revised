#include "session_impl.hpp"
#include "encoding.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"

#include <algorithm>
#include <initializer_list>
#include <limits>

namespace eawr::sim::galactic {
namespace {
using math::Fixed;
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
}
// WGCH-56/70/108: unpriced, current-owner visibility insertion, then success-only consumption.
void GalacticSession::Impl::execute_spy(const GameCommand& command, const CensusObject& live,
    const GalacticAbilityProfile& profile, PlanetId target, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto actor = live; // the consumption callback removes canonical actor records
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!profile.spy || !observer || !control || !ability_host) return reject();
    const auto* planet = find(control->planets, target, [](const auto& row) { return row.planet; });
    const auto* service = find(ability_host->actors, actor.id, [](const auto& row) { return row.actor; });
    if (!planet || !service || !ground_ability_enabled(profile, *service, AbilityKind::system_spy)) return reject();
    const auto index = static_cast<std::size_t>(planet - control->planets.data());
    const auto allegiance = control->state[index].target_player;
    if (allegiance == actor.owner || std::any_of(control->relations.begin(), control->relations.end(), [&](const auto& row) {
        return row.player == actor.owner && row.other == allegiance && row.allied;
    })) return reject();
    if (ability_host->next_request == std::numeric_limits<std::uint64_t>::max()
        || (ability_host->results.size() >= galactic_max_objects
            && !find(ability_host->results, actor.id, [](const auto& row) { return row.actor; }))) return reject();
    const auto& ability = *profile.spy;
    std::optional<HeroDefeat> defeat;
    if (ability.causes_despawn) {
        if (!ability_consumption_handler) return reject();
        defeat = prepare_ability_defeat(actor, {}, false);
        if (!defeat) return reject();
        // A consumed last passenger leaves no transport or fleet to fight. Include
        // its empty carrier in the ordinary loss commit; retain non-empty carriers.
        if (movement_inputs && actor.container) {
            const auto* contents = find(movement_inputs->contents, actor.container,
                [](const auto& row) { return row.container; });
            const auto parent = actor_records.find(actor.container);
            if (contents && contents->children.size() == 1 && contents->children.front().id == actor.id
                && parent != actor_records.end() && parent->second.combat_role == ActorCombatRole::transport)
                defeat->removed_objects.push_back(actor.container);
        }
    }
    // GFS-01/GFD-03: galaxy commands execute before mode service. Child modes retain
    // galactic orders in their queue, so this entry uses the active galaxy clock.
    ObserverCommand effect; effect.action = ObserverAction::add; effect.player = actor.owner; effect.planet = target;
    effect.gameplay_frame = clock.galactic_frame; effect.logical_fps = observer->logical_fps;
    effect.spy_effect = true; // WGCH-108/WGUI-21: refresh every observer after insertion.
    effect.source = {actor.id, ability.identity, ability.text_identity, ability.mask, 0}; effect.duration = ability.duration;
    const auto begin = events.size(); apply_observer({command.key, effect}, tick, events);
    const bool success = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(begin), events.end(), [](const auto& row) {
        return row.kind == GalacticEventKind::command_executed;
    });
    // WGCH-108: registration follows the attempt, including insertion refusal.
    auto* retained = find(ability_host->actors, actor.id, [](const auto& row) { return row.actor; });
    if (!retained) return stop("the spy's ability actor is missing");
    const auto at = std::lower_bound(retained->spy_targets.begin(), retained->spy_targets.end(), target);
    if (at == retained->spy_targets.end() || *at != target) retained->spy_targets.insert(at, target);
    if (success && ground_ability_story_handler) {
        const auto told = ground_ability_story_handler(actor.owner, target, ability.text_identity);
        if (!told) return stop(told.error());
    }
    if (success && defeat) {
        consuming_spy = actor.id;
        const auto consumed = ability_consumption_handler(*defeat);
        consuming_spy = 0;
        if (!consumed) return stop(consumed.error());
    }
    AbilityResult result{ability_host->next_request++, 0, actor.id, target, actor.owner, 0,
        success ? AbilityOutcome::purchased : AbilityOutcome::refused};
    result.kind = AbilityKind::system_spy;
    put(ability_host->results, std::move(result), [](const auto& row) { return row.actor; });
    touch_abilities(); ++ability_work.executions;
    event.kind = GalacticEventKind::ability_settled; events.push_back(event);
}
// WGCH-39/103..107: ground-activated credit siphon. Admission repeats the opposing-planet predicate, an existing siphon
// refuses before any draw, and consumption is success-only. The siphon record itself is the planetary economy owner's
// (WGEP-12/115): this installs its recipient, sampled fraction and deadline and leaves income and expiry to that service.
void GalacticSession::Impl::execute_siphon(const GameCommand& command, const CensusObject& live,
    const GalacticAbilityProfile& profile, PlanetId target, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto actor = live; // successful consumption can erase the canonical actor record
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!profile.siphon || !control || !ability_host || !economy_corruption || !setup.ability_host) return reject();
    const auto* service = find(ability_host->actors, actor.id, [](const auto& row) { return row.actor; });
    if (!service || !ground_ability_enabled(profile, *service, AbilityKind::credit_siphon)) return reject();
    const auto* surface = find(control->planets, target, [](const auto& row) { return row.planet; });
    auto* economic = find(economy_corruption->planets, target, [](const auto& row) { return row.planet; });
    if (!surface || !economic || economic->destroyed) return reject();
    const auto index = static_cast<std::size_t>(surface - control->planets.data());
    if (index >= control->state.size()) return reject();
    const auto& allegiance = control->state[index];
    // WGCH-55/103: not an ally of the planet's target allegiance, and its current allegiance has a playable faction.
    if (allegiance.target_player == actor.owner || std::any_of(control->relations.begin(), control->relations.end(), [&](const auto& row) {
        return row.player == actor.owner && row.other == allegiance.target_player && row.allied;
    })) return reject();
    const auto* current = find(economy_corruption->players, allegiance.current_player, [](const auto& row) { return row.player; });
    if (!current || !current->playable) return reject();
    // WGCH-103: any new siphon is refused while the planet already carries one; this precedes the percentage draw.
    if (economic->siphon.active) return reject();
    if (ability_host->next_request == std::numeric_limits<std::uint64_t>::max()
        || (ability_host->results.size() >= galactic_max_objects
            && !find(ability_host->results, actor.id, [](const auto& row) { return row.actor; }))) return reject();
    // WGCH-104: the creation helper needs a source with an immediate parent transport; without one nothing is installed
    // and the hero is not consumed.
    const auto parent = actor.container ? actor_records.find(actor.container) : actor_records.end();
    if (parent == actor_records.end() || parent->second.combat_role != ActorCombatRole::transport) return reject();
    const auto& ability = *profile.siphon;
    const auto* original = find(setup.ability_host->profiles, actor.original_type, [](const auto& row) { return row.type; });
    if (!original) return reject();
    // WGCH-70/40: a consumed bearer is scheduled with the ability's own absence. An authored pair with a nonpositive
    // endpoint, or none, selects the default hero absence (WGCH-21); equal endpoints are that value and take no draw; a wider
    // pair is sampled after the percentage draw below (that draw order is unverified: no stock siphon authors a wider pair).
    const bool absence_authored = ability.respawn_minimum.raw() > 0 && ability.respawn_maximum.raw() > 0;
    const bool absence_sampled = absence_authored && ability.respawn_minimum != ability.respawn_maximum;
    std::optional<HeroDefeat> defeat;
    if (ability.causes_despawn) {
        if (!ability_consumption_handler) return reject();
        defeat = prepare_ability_defeat(actor, absence_authored ? ability.respawn_minimum : math::Fixed{}, false);
        if (!defeat) return reject();
        // WGCH-70/210: the consumption schedules the return with the force flag, which skips the living-companion check of
        // WGM-79 (a teammate in the same carrier does not block it). The removal stays the hero and, as before, an emptied
        // carrier; whether the teammate leaves with the hero is unverified.
        defeat->bypass_companions = true;
        // A consumed last passenger leaves no transport or fleet to fight. Include its empty carrier in the ordinary
        // loss commit; retain non-empty carriers.
        if (movement_inputs) {
            const auto* contents = find(movement_inputs->contents, actor.container, [](const auto& row) { return row.container; });
            if (contents && contents->children.size() == 1 && contents->children.front().id == actor.id)
                defeat->removed_objects.push_back(actor.container);
        }
    }
    // WGCH-39: a generic actor on a planet that auto-captures minor heroes is captured instead: scheduled and removed,
    // no siphon, deployment false. A planet with no authored flag does not capture (off by default, debug build).
    if (planet_captures(actor, target)) {
        auto captured = prepare_ability_defeat(actor, {}, true);
        if (!captured || !ability_consumption_handler) return reject();
        if (auto lost = ability_consumption_handler(*captured); !lost) return stop(lost.error());
        AbilityResult result{ability_host->next_request++, 0, actor.id, target, actor.owner, 0, AbilityOutcome::refused};
        result.kind = AbilityKind::credit_siphon;
        put(ability_host->results, std::move(result), [](const auto& row) { return row.actor; });
        touch_abilities(); ++ability_work.executions;
        advise_vigilance(AbilityKind::credit_siphon, actor.owner, target, events.size()); // WGUI-187-S8
        event.kind = GalacticEventKind::ability_settled; events.push_back(event);
        return;
    }
    // WGCH-105: current galactic frame + authored cycles x the fiscal cycle length in frames.
    const std::uint64_t cycle = setup.rules.fiscal_cycle_frames;
    if (ability.cycles && cycle > (std::numeric_limits<std::uint64_t>::max() - clock.galactic_frame) / ability.cycles) return reject();
    // WGCH-39: sample Min..Max (a synchronized draw, taken even for a fixed percentage as the stock smuggler authors).
    auto draw = economy_draw(*economy_corruption, setup.seed);
    if (!draw) return stop(draw.error());
    dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    auto width = math::subtract(ability.maximum, ability.minimum);
    if (!width) return reject(); // #13514: percentages too far apart for our numbers install nothing, and the hero stays
    auto scaled = math::multiply(width.value(), draw.value());
    if (!scaled) return stop(scaled.error());
    auto fraction = math::add(ability.minimum, scaled.value());
    if (!fraction) return stop(fraction.error());
    if (defeat && absence_sampled) {
        auto second = economy_draw(*economy_corruption, setup.seed);
        if (!second) return stop(second.error());
        auto span = math::subtract(ability.respawn_maximum, ability.respawn_minimum);
        if (!span) return stop(span.error());
        auto scaled_absence = math::multiply(span.value(), second.value());
        if (!scaled_absence) return stop(scaled_absence.error());
        auto sampled = math::add(ability.respawn_minimum, scaled_absence.value());
        if (!sampled) return stop(sampled.error());
        defeat->seconds = sampled.value();
    }
    if (ground_ability_story_handler) {
        const auto told = ground_ability_story_handler(actor.owner, target, ability.text_identity);
        if (!told) return stop(told.error());
    }
    economic->siphon.active = true; economic->siphon.recipient = actor.owner; economic->siphon.fraction = fraction.value();
    economic->siphon.end = clock.galactic_frame + cycle * ability.cycles;
    // WGCH-105: the source leaves, so the record keeps what a later neutralization needs of it.
    economic->siphon.source_type = actor.current_type; economic->siphon.company_type = parent->second.original_type;
    // The deployment is the committed fact: an income service or a later status icon reads the planetary record.
    if (defeat) if (auto lost = ability_consumption_handler(*defeat); !lost) return stop(lost.error());
    AbilityResult result{ability_host->next_request++, 0, actor.id, target, actor.owner, 0, AbilityOutcome::purchased};
    result.kind = AbilityKind::credit_siphon;
    put(ability_host->results, std::move(result), [](const auto& row) { return row.actor; });
    touch_abilities(); ++ability_work.executions;
    // WGCH-207: the bearer's activation reaches every human player, whoever acts; only the text line below is private.
    show_ability_effect(AbilityKind::credit_siphon, target, events.size(), false, &actor);
    // WGUI-187-S8: the begun siphon names the planet, in the planet owner's colour, to the acting hero's owner.
    advise_planet_action(GalacticFeedbackNotice::Advisor::siphon_begin, AbilityKind::credit_siphon, actor.owner, target, events.size());
    event.kind = GalacticEventKind::ability_settled; events.push_back(event);
}
std::vector<const TheftTechnology*> theft_offer_candidates(const GalacticAbilitySetup& host,
    const ProductionSetup& production, const ProductionPlayer& player, PlayerId actor, std::int64_t current_tech) {
    std::vector<const TheftTechnology*> result;
    for (const auto& type : host.technologies) {
        const auto registered = std::lower_bound(production.technology_types.begin(), production.technology_types.end(), type.type,
            [](const auto& row, TypeId id) { return row.type < id; });
        if (registered == production.technology_types.end() || registered->type != type.type) continue;
        if (!registered->initially_locked || !registered->slicer_unlockable || registered->tech > current_tech
            || !std::binary_search(registered->affiliated_players.begin(), registered->affiliated_players.end(), actor)
            || std::binary_search(player.locked.begin(), player.locked.end(), type.type)
            || std::binary_search(player.unlocked.begin(), player.unlocked.end(), type.type)) continue;
        result.push_back(&type);
    }
    return result;
}
namespace {
// What a curve gives at `x`. `evaluate_income_curve` refuses a value only where the distance between the two points around `x`,
// or the difference of their values, does not fit our numbers. The value then lies somewhere between those two.
struct CurveRange { Fixed low, high; };
CurveRange curve_range(const std::vector<AbilityCurvePoint>& curve, const Fixed x) {
    if (const auto value = evaluate_income_curve(curve, x)) return {value.value(), value.value()};
    const auto upper = std::lower_bound(curve.begin(), curve.end(), x, [](const auto& point, const Fixed at) { return point.x < at; });
    const auto [low, high] = std::minmax((upper - 1)->y, upper->y);
    return {low, high};
}
// The exact sum, clamped to 0..1 (WGCH-33). No part sum can leave the number range: the halves of each term are added apart.
Fixed clamped_sum(const std::initializer_list<Fixed> terms) {
    constexpr std::int64_t low_half = 0xffff'ffff;
    std::int64_t high = 0, low = 0;
    for (const auto term : terms) { high += term.raw() >> 32; low += term.raw() & low_half; }
    high += low >> 32; low &= low_half;
    if (high < 0) return {};
    return Fixed::from_raw(high > 0 ? Fixed::scale : std::min(low, std::int64_t{Fixed::scale}));
}
} // namespace
void GalacticSession::Impl::prepare_theft(const GameCommand& command, const CensusObject& actor,
    const GalacticAbilityProfile& profile, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto target = std::get<PrepareGalacticAbility>(command.payload).planet;
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!profile.theft || !production || !control || !economy) return reject();
    const auto* planet = find(control->planets, target, [](const auto& p) { return p.planet; });
    const auto* content = find(setup.ability_host->theft_planets, target, [](const auto& p) { return p.planet; });
    if (!planet || !content) return reject();
    const auto index = static_cast<std::size_t>(planet - control->planets.data());
    const auto& state = control->state[index];
    bool allied = actor.owner == state.target_player;
    for (const auto& relation : control->relations)
        if (relation.player == actor.owner && relation.other == state.target_player) allied |= relation.allied;
    const auto* owner = find(economy_corruption->players, state.current_player, [](const auto& p) { return p.player; });
    const auto* player = find(production->players, actor.owner, [](const auto& p) { return p.player; });
    const auto* account = find(economy->players, actor.owner, [](const auto& p) { return p.player; });
    const auto* purchaser = find(economy_corruption->players, actor.owner, [](const auto& p) { return p.player; });
    if (allied || !owner || !owner->playable || !player || !account || !purchaser) return reject();
    const auto& ability = *profile.theft;
    const auto availability = evaluate_income_curve(ability.availability, content->availability);
    const auto difficulty = curve_range(ability.difficulty, content->difficulty);
    // A base level always fits our numbers.
    const auto ground_chance = curve_range(ability.ground, Fixed::from_integer(planet->ground_base.level).value());
    const auto space_chance = curve_range(ability.space, Fixed::from_integer(planet->starbase.level).value());
    const auto price_of = [&](const TheftTechnology& type, const bool affinity) -> std::optional<Fixed> {
        if (!availability) return {};
        const auto factor = math::add(availability.value(), affinity ? ability.affinity_price : Fixed{});
        if (!factor) return {};
        const auto price = math::multiply(type.price, factor.value());
        if (!price) return {};
        const auto scaled = math::multiply(price.value(), purchaser->tech_purchase_multiplier);
        if (!scaled) return {};
        return std::max(Fixed{}, scaled.value());
    };
    const auto chance_of = [&](const TheftTechnology& type, const bool affinity) -> std::optional<Fixed> {
        const auto& base = type.space ? space_chance : ground_chance;
        const auto adjustment = affinity ? ability.affinity_chance : Fixed{};
        const auto one = Fixed::from_raw(Fixed::scale);
        // #13565: a sum too large for our numbers is certain success, one too small certain failure. A curve value that cannot be
        // worked out leaves no chance either, unless every value it can have clamps to the same one.
        const auto least = clamped_sum({one, base.low, difficulty.low, adjustment});
        if (least != clamped_sum({one, base.high, difficulty.high, adjustment})) return {};
        return least;
    };
    AbilityPreparation prepared; prepared.actor = actor.id; prepared.planet = target;
    prepared.kind = AbilityKind::technology_theft; prepared.open = true;
    // WGCH-54: registration order, exact current player affiliation and locks.
    ability_work.registered_types += setup.ability_host->technologies.size();
    for (const auto* offered : theft_offer_candidates(*setup.ability_host, *production, *player, actor.owner, account->current_tech)) {
        const auto& type = *offered;
        const bool affinity = std::binary_search(content->affinity_types.begin(), content->affinity_types.end(), type.type);
        // #13514: a price too large for our numbers, or a chance that cannot be worked out, disables the row. It stays in the list, so the others gain no free
        // advancement by it (WGCH-64).
        const auto price = price_of(type, affinity), chance = chance_of(type, affinity);
        const bool workable = price && chance;
        prepared.theft_choices.push_back({type.type, workable ? *price : unworkable_price, workable ? *chance : Fixed{}, {}, false});
    }
    // WGCH-101: ordinary empty-list admission cannot grant free advancement.
    if (prepared.theft_choices.empty()) return reject();
    // WGCH-32: an AI keeps only choices its credits cover, weights each 1.0 and samples one
    // (synchronized draw); nothing affordable leaves the droid in place, before any state change.
    std::vector<std::uint32_t> affordable;
    if (!purchaser->human) {
        for (std::uint32_t i = 0; i < prepared.theft_choices.size(); ++i)
            if (affords(account->credits, prepared.theft_choices[i].price)) affordable.push_back(i);
        if (affordable.empty()) return reject();
    }
    Fixed absence;
    if (account->current_tech >= 0 && account->current_tech < 5
        && static_cast<std::size_t>(account->current_tech) < ability.absence_min.size()) {
        const auto slot = static_cast<std::size_t>(account->current_tech);
        auto draw = economy_draw(*economy_corruption, setup.seed);
        if (!draw) return stop(draw.error());
        auto width = math::subtract(ability.absence_max[slot], ability.absence_min[slot]);
        if (!width) return stop(width.error());
        auto scaled = math::multiply(width.value(), draw.value());
        if (!scaled) return stop(scaled.error());
        auto sampled = math::add(ability.absence_min[slot], scaled.value());
        if (!sampled) return stop(sampled.error());
        absence = sampled.value(); dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    for (auto& choice : prepared.theft_choices) { choice.absence = absence; choice.advance = prepared.theft_choices.size() == 1; }
    prepared.id = ability_host->next_request++;
    if (auto* menu = find(economy_corruption->menus, actor.id, [](const auto& m) { return m.buyer; }); menu && menu->active) {
        menu->active = false; dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    std::optional<std::uint32_t> selected;
    if (!purchaser->human) {
        auto draw = economy_draw(*economy_corruption, setup.seed);
        if (!draw) return stop(draw.error());
        dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        const auto pick = std::min<std::size_t>(affordable.size() - 1,
            static_cast<std::size_t>(draw.value().raw() * static_cast<std::int64_t>(affordable.size()) / Fixed::scale));
        selected = affordable[pick];
    }
    const auto chosen = selected ? std::optional{prepared_ability(prepared, *selected)} : std::nullopt;
    if (chosen) {
        put(ability_host->preparations, std::move(prepared), [](const auto& p) { return p.actor; });
        touch_abilities(); ++ability_work.executions;
        auto* retained = find(ability_host->preparations, actor.id, [](const auto& p) { return p.actor; });
        PreparedAbility request = *chosen; request.preparation = retained->id;
        execute_theft(command, actor, request, tick, events); return;
    }
    event.kind = GalacticEventKind::ability_prepared; event.value = prepared.id;
    put(ability_host->preparations, std::move(prepared), [](const auto& p) { return p.actor; });
    touch_abilities(); events.push_back(event);
}
void GalacticSession::Impl::execute_theft(const GameCommand& command, const CensusObject& live_actor,
    const PreparedAbility& prepared, std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto actor = live_actor; // consumption can remove the live actor record
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!economy || !production || !ability_consumption_handler || !planets.contains(prepared.planet)) return reject();
    auto* account = find(economy->players, actor.owner, [](const auto& p) { return p.player; });
    auto* player = find(production->players, actor.owner, [](const auto& p) { return p.player; });
    const auto* original = find(setup.ability_host->profiles, actor.original_type, [](const auto& p) { return p.type; });
    const auto* target = find(setup.ability_host->theft_planets, prepared.planet, [](const auto& p) { return p.planet; });
    const auto* technology = find(production->technology_types, prepared.theft.technology, [](const auto& t) { return t.type; });
    if (!account || !player || !original || !target || !technology || !affords(account->credits, prepared.price)) return reject();
    // WGCH-100: no fresh affiliation, locks, tech, opposing or price filters.
    const bool captured = planet_captures(actor, prepared.planet);
    auto defeat = prepare_ability_defeat(actor, captured ? Fixed{} : prepared.absence, true);
    if (!defeat) return reject();
    bool success = false, pay = false;
    int failure_branch = 0; // WGUI-187-S8: 1 captured, 2 escaped detection, 3 cheated (the roll's failure draw)
    if (!captured) {
        auto draw = economy_draw(*economy_corruption, setup.seed);
        if (!draw) return stop(draw.error());
        // WGCH-34/35: synchronized bounded choices; counter-stream equivalence
        // remains the same explicit fidelity seam as the market owner.
        const auto outcome = draw.value().raw() * 1000 / Fixed::scale;
        auto sampled = Fixed::from_ratio(outcome, 1000);
        if (!sampled) return stop(sampled.error());
        success = sampled.value() < prepared.theft.chance; pay = success;
        if (!success) {
            auto failure = economy_draw(*economy_corruption, setup.seed);
            if (!failure) return stop(failure.error());
            const auto branch = 1 + failure.value().raw() * 3 / Fixed::scale;
            failure_branch = static_cast<int>(branch);
            pay = branch == 3;
            if (branch == 1) {
                auto doubled = math::add(defeat->seconds, defeat->seconds);
                if (!doubled) return stop(doubled.error());
                defeat->seconds = doubled.value();
            }
        }
        dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    if (pay) {
        auto balance = math::subtract(account->credits, prepared.price), delta = math::negate(prepared.price);
        if (!balance || !delta) return stop(balance ? delta.error() : balance.error());
        if (credit_notification_handler) {
            auto notice = credit_notification_handler({CreditNotification::Kind::windfall, actor.owner, balance.value(), delta.value(), {}});
            if (!notice) return stop(notice.error());
        }
        account->credits = balance.value(); dirty[static_cast<std::size_t>(StateSection::players)] = true;
    }
    if (success) {
        const auto at = std::lower_bound(player->unlocked.begin(), player->unlocked.end(), prepared.theft.technology);
        if (at == player->unlocked.end() || *at != prepared.theft.technology) player->unlocked.insert(at, prepared.theft.technology);
        dirty[static_cast<std::size_t>(StateSection::production)] = true;
        if (prepared.theft.advance && account->current_tech < account->maximum_tech) {
            auto advanced = assign_technology({actor.owner, account->current_tech + 1, true, true});
            if (!advanced) return stop(advanced.error());
        }
    }
    // WGCH-102: false ordinary outcomes also consume; scheduling precedes loss.
    auto consumed = ability_consumption_handler(*defeat);
    if (!consumed) return stop(consumed.error());
    auto* retained = find(ability_host->preparations, actor.id, [](const auto& p) { return p.actor; });
    retained->open = false;
    AbilityResult result{ability_host->next_request++, prepared.preparation, actor.id, prepared.planet,
        actor.owner, 0, success ? AbilityOutcome::purchased : AbilityOutcome::refused};
    result.kind = AbilityKind::technology_theft; result.technology = success ? prepared.theft.technology : 0;
    put(ability_host->results, std::move(result), [](const auto& p) { return p.actor; });
    touch_abilities();
    // WGP-204: the roll's result voices the owner faction cue; an automatic capture of a minor hero rolls nothing.
    if (!captured) voice_ability_result(success ? GalacticFeedbackNotice::Kind::slice_success : GalacticFeedbackNotice::Kind::slice_failure,
        actor.owner, prepared.planet, events.size());
    // WGUI-187-S8 (legacy #9823): the advisor line of the slice, in the acting hero's owner's colour.
    if (captured) advise_vigilance(AbilityKind::technology_theft, actor.owner, prepared.planet, events.size());
    else {
        GalacticFeedbackNotice line{}; line.planet = prepared.planet; line.colour_player = actor.owner;
        line.ability = AbilityKind::technology_theft;
        line.advisor = success ? GalacticFeedbackNotice::Advisor::slice_success
            : failure_branch == 1 ? GalacticFeedbackNotice::Advisor::slice_captured
            : failure_branch == 2 ? GalacticFeedbackNotice::Advisor::slice_lost_effort : GalacticFeedbackNotice::Advisor::slice_cheated;
        if (success) line.target_type = prepared.theft.technology;
        advise(line, actor.owner, events.size());
    }
    event.kind = GalacticEventKind::ability_settled; event.value = prepared.preparation; events.push_back(event);
}
} // namespace eawr::sim::galactic
