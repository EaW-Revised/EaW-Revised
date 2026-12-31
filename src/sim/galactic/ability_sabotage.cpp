#include "session_impl.hpp"
#include "ability_notices.hpp"
#include "encoding.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"
#include "eawr/sim/galactic/hero_actions.hpp"

#include <algorithm>
#include <limits>

// WGCH-27..31/96..99/135: live special-structure sabotage on the shared ability host. The prepared choice carries the
// structure identity and the displayed escalated price; execution resolves actor and structure again.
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
constexpr std::array<ProductionDomain, 2> layers{ProductionDomain::ground, ProductionDomain::space};
}

void GalacticSession::set_ability_story_handler(AbilityStoryHandler handler) { impl_->ability_story_handler = std::move(handler); }

// WGCH-77/97: a corrupted planet, an enabled service and a non-allied target allegiance.
bool GalacticSession::Impl::sabotage_admitted(const CensusObject& actor, const PlanetId planet) const {
    const auto* profile = find(setup.ability_host->profiles, actor.current_type, [](const auto& r) { return r.type; });
    const auto* service = find(ability_host->actors, actor.id, [](const auto& r) { return r.actor; });
    if (!profile || !profile->sabotage || !service || !service->sabotage_enabled || service->sabotage_cancelled
        || !control || !economy_corruption || !production) return false;
    const auto* surface = find(control->planets, planet, [](const auto& r) { return r.planet; });
    const auto* economic = find(economy_corruption->planets, planet, [](const auto& r) { return r.planet; });
    if (!surface || surface->destroyed || !economic || !planets.contains(planet)
        || economic->corruption == corruption_fixture::Type::none) return false;
    const auto index = static_cast<std::size_t>(surface - control->planets.data());
    if (index >= production->planets.size() || production->planets[index].planet != planet) return false;
    const auto target = control->state[index].target_player;
    if (target) {
        if (target == actor.owner) return false;
        for (const auto& relation : control->relations)
            if (relation.player == actor.owner && relation.other == target && relation.allied) return false;
    }
    return true;
}

void GalacticSession::Impl::capture_saboteur(const CensusObject& actor, const PlanetId planet, const std::uint64_t preparation,
    GalacticEvent event, std::vector<GalacticEvent>& events) {
    // WGCH-31/95: this capture destroys the actor directly, not through the shared removal that takes its transport and
    // everything aboard. A last passenger's empty carrier goes in the same loss commit, a carrier with another passenger stays.
    auto captured = prepare_ability_defeat(actor, {}, false);
    if (!captured || !ability_consumption_handler) {
        event.reason = GalacticRejectReason::unknown_value; events.push_back(event); return;
    }
    // The return skips the check for living companions (WGM-79). It is set here, not asked for above, because the preparation would then
    // also remove the transport with everyone aboard.
    captured->bypass_companions = true;
    if (movement_inputs && actor.container) {
        const auto* contents = find(movement_inputs->contents, actor.container, [](const auto& r) { return r.container; });
        const auto parent = actor_records.find(actor.container);
        if (contents && contents->children.size() == 1 && contents->children.front().id == actor.id
            && parent != actor_records.end() && parent->second.combat_role == ActorCombatRole::transport)
            captured->removed_objects.push_back(actor.container);
    }
    // WGCH-31: the capture counts as a success, so the return is scheduled as after a direct sabotage (WGCH-77), for a human's saboteur
    // too: after the ability's own time, and zero or less, as without the tags, selects the default time.
    const auto* profile = find(setup.ability_host->profiles, actor.current_type, [](const auto& r) { return r.type; });
    if (profile && profile->sabotage) {
        const auto absence = draw_ability_absence(profile->sabotage->respawn_minimum, profile->sabotage->respawn_maximum);
        if (!absence) return stop(absence.error());
        captured->seconds = absence.value();
    }
    if (auto lost = ability_consumption_handler(*captured); !lost) return stop(lost.error());
    if (auto* retained = find(ability_host->preparations, actor.id, [](const auto& p) { return p.actor; })) retained->open = false;
    // "Refused" records that no structure was sabotaged; the settled event below is WGCH-31's true result.
    AbilityResult result{ability_host->next_request++, preparation, actor.id, planet, actor.owner, 0, AbilityOutcome::refused};
    result.kind = AbilityKind::structure_sabotage;
    put(ability_host->results, std::move(result), [](const auto& r) { return r.actor; });
    touch_abilities();
    advise_vigilance(AbilityKind::structure_sabotage, actor.owner, planet, events.size()); // WGUI-187-S8
    event.kind = GalacticEventKind::ability_settled; event.value = preparation; events.push_back(event);
}

void GalacticSession::Impl::prepare_sabotage(const GameCommand& command, const CensusObject& actor,
    const std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto target = std::get<PrepareGalacticAbility>(command.payload).planet;
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!economy || !sabotage_admitted(actor, target)) return reject();
    const auto* account = find(economy->players, actor.owner, [](const auto& p) { return p.player; });
    if (!account) return reject();
    const auto* purchaser = find(economy_corruption->players, actor.owner, [](const auto& p) { return p.player; });
    const bool direct = purchaser && !purchaser->human;
    const auto* profile = find(setup.ability_host->profiles, actor.current_type, [](const auto& r) { return r.type; });
    const auto& names = setup.ability_host->activated_sabotage_abilities;
    if (!direct && std::find(names.begin(), names.end(), profile->sabotage->name) == names.end()) return reject();
    const auto* surface = find(control->planets, target, [](const auto& r) { return r.planet; });
    const auto& row = production->planets[static_cast<std::size_t>(surface - control->planets.data())];
    // WGCH-27/31: a generic actor on a planet that auto-captures minor heroes is captured when it would act on a planet with a
    // special structure: scheduled and removed before any offer, price or menu.
    if (planet_captures(actor, target) && std::any_of(row.objects.begin(), row.objects.end(), [](const auto& object) {
            return object.kind == ProductionKind::structure && std::find(layers.begin(), layers.end(), object.domain) != layers.end(); }))
        return capture_saboteur(actor, target, 0, event, events);
    const auto* history = find(ability_host->sabotage_history, target, [](const auto& r) { return r.planet; });
    const auto prior = history ? history->count : 0U;
    // WGCH-77: a computer player's saboteur opens no menu. It draws one of the structures its credits cover and acts at once.
    AbilityPreparation prepared; prepared.actor = actor.id; prepared.planet = target;
    prepared.kind = AbilityKind::structure_sabotage; prepared.open = true;
    // WGCH-97: ground specials first, then space; prices below one are not targets; escalation is per planet history.
    for (const auto layer : layers) for (const auto& object : row.objects) {
        if (object.kind != ProductionKind::structure || object.domain != layer) continue;
        const auto* cost = find(setup.ability_host->sabotage_costs, object.type, [](const auto& r) { return r.type; });
        if (!cost || cost->cost < corruption_fixture::one) {
            // WGCH-77: only the menu leaves out a structure without a price; the direct route finds it always affordable.
            if (direct) prepared.target_choices.push_back({object.id, 0, Fixed{}, Fixed{}, Fixed{}, true});
            continue;
        }
        auto price = hero_actions::sabotage_price(cost->cost, profile->sabotage->cost_factor, prior);
        // #13514: a price too large for our numbers disables the menu's row; a computer player only lists what it can afford.
        const auto shown = price ? price.value() : unworkable_price;
        if (direct && !affords(account->credits, shown)) continue;
        prepared.target_choices.push_back({object.id, 0, shown, Fixed{}, Fixed{}, true}); // WGCH-77: menu absence zero
    }
    if (prepared.target_choices.empty()) return reject();
    std::uint32_t selected = 0;
    if (direct) {
        // Preparation and execution each allocate one request in this command.
        if (ability_host->next_request >= std::numeric_limits<std::uint64_t>::max() - 1) return reject();
        auto draw = economy_draw(*economy_corruption, setup.seed);
        if (!draw) return stop(draw.error());
        dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        const auto count = static_cast<std::int64_t>(prepared.target_choices.size());
        selected = static_cast<std::uint32_t>(std::min(count - 1, draw.value().raw() * count / Fixed::scale));
    }
    prepared.id = ability_host->next_request++;
    if (auto* menu = find(economy_corruption->menus, actor.id, [](const auto& m) { return m.buyer; }); menu && menu->active) {
        menu->active = false; dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    const auto choice = prepared_ability(prepared, selected);
    event.kind = GalacticEventKind::ability_prepared; event.value = prepared.id;
    put(ability_host->preparations, std::move(prepared), [](const auto& p) { return p.actor; });
    touch_abilities();
    if (direct) { ++ability_work.executions; execute_sabotage(command, actor, choice, tick, events); return; }
    events.push_back(event);
    // WST-113: the human player's own sabotage menu opened.
    if (const auto* issuer = seat(command.key.seat); ability_story_handler && issuer && issuer->kind == SeatKind::human)
        if (auto told = ability_story_handler({AbilityStoryNotice::Kind::sabotage_opened, actor.owner, target, 0, {}}); !told) stop(told.error());
}

core::Result<void> GalacticSession::Impl::remove_sabotaged_structure(const std::size_t index, const ProductionObject structure,
    const PlayerId saboteur, const bool told) {
    auto& row = production->planets[index];
    const auto planet = row.planet;
    release_structure_object(row, structure);
    std::erase_if(row.objects, [&](const auto& value) { return value.id == structure.id; });
    std::erase_if(control->planets[index].ground_layout, [&](const auto& value) { return value.object == structure.id; });
    if (structure.domain == ProductionDomain::ground) refresh_ground_base_level(index); // WGM-188
    std::erase_if(control->planets[index].transition_modifiers, [&](const auto& m) { return m.source == structure.id; });
    dirty[static_cast<std::size_t>(StateSection::production)] = true;
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
    population_stale = true;
    invalidate_observer_projection();
    reconcile_income_source_order();
    const std::array<EntityId, 1> gone{structure.id};
    detach_observer_sources(gone);
    // WST-113: the sabotaged structure's type reaches the story after its removal and before the payment.
    if (told && ability_story_handler)
        if (auto heard = ability_story_handler({AbilityStoryNotice::Kind::structure_sabotaged, saboteur, planet, structure.type, {}}); !heard) return heard;
    if (ability_host) {
        const auto* history = find(ability_host->sabotage_history, planet, [](const auto& r) { return r.planet; });
        SabotageHistory updated{planet, (history ? history->count : 0U) + 1U};
        put(ability_host->sabotage_history, updated, [](const auto& r) { return r.planet; });
    }
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::sabotage_script_structure(const PlanetId planet, const EntityId structure) {
    auto& impl = *impl_;
    const auto refuse = [](const char* text) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, text));
    };
    if (impl.failed || !impl.production || !impl.control) return refuse("script sabotage has no live planet owner");
    const auto* surface = find(impl.control->planets, planet, [](const auto& r) { return r.planet; });
    if (!surface) return refuse("script sabotage names no planet");
    const auto index = static_cast<std::size_t>(surface - impl.control->planets.data());
    if (index >= impl.production->planets.size() || impl.production->planets[index].planet != planet)
        return refuse("script sabotage names no production planet");
    const auto& objects = impl.production->planets[index].objects;
    const auto found = std::find_if(objects.begin(), objects.end(), [&](const auto& object) {
        return object.id == structure && object.kind == ProductionKind::structure && object.domain == ProductionDomain::ground;
    });
    if (found == objects.end()) return refuse("script sabotage requires a ground special structure on the planet");
    if (!impl.remove_sabotaged_structure(index, *found, PlayerId{}, true)) {
        impl.failed = true; return refuse("the sabotage story notice failed");
    }
    if (impl.ability_host) impl.touch_abilities();
    impl.refresh_snapshot();
    impl.show_ability_effect(AbilityKind::structure_sabotage, planet, impl.snapshot->events().size(), false);
    return impl.hold_script_delivery ? core::Result<void>::success() : impl.deliver_actor_changes();
}

void GalacticSession::Impl::execute_sabotage(const GameCommand& command, const CensusObject& actor,
    const PreparedAbility& prepared, const std::uint64_t tick, std::vector<GalacticEvent>& events) {
    GalacticEvent event{tick, GalacticEventKind::command_rejected, command.key.seat, actor.id, command.key.sequence};
    const auto reject = [&] { event.reason = GalacticRejectReason::unknown_value; events.push_back(event); };
    if (!economy || !production || !control || !ability_consumption_handler || !planets.contains(prepared.planet)) return reject();
    auto* account = find(economy->players, actor.owner, [](const auto& p) { return p.player; });
    const auto* surface = find(control->planets, prepared.planet, [](const auto& r) { return r.planet; });
    // WGCH-96: no repriced escalation, corruption or opposing-planet check; the structure must still be listed here.
    // WGCH-77: a computer player only has to be able to afford the price, which its choice already checked. It pays nothing.
    const auto* buyer = economy_corruption ? find(economy_corruption->players, actor.owner, [](const auto& r) { return r.player; }) : nullptr;
    const bool paid_route = !buyer || buyer->human;
    if (!account || !surface || prepared.price.raw() < 0 || prepared.price == unworkable_price
        || (paid_route && account->credits < prepared.price)) return reject();
    const auto index = static_cast<std::size_t>(surface - control->planets.data());
    if (index >= production->planets.size() || production->planets[index].planet != prepared.planet) return reject();
    auto& row = production->planets[index];
    const ProductionObject* found = nullptr;
    // WGCH-29: the same identity in the ground specials first, then the space specials.
    for (const auto layer : layers) {
        for (const auto& object : row.objects)
            if (object.id == prepared.target && object.kind == ProductionKind::structure && object.domain == layer) { found = &object; break; }
        if (found) break;
    }
    if (!found) return reject();
    // WGCH-31: a menu left open in a save made before the capture existed does not get past it.
    if (planet_captures(actor, prepared.planet)) return capture_saboteur(actor, prepared.planet, prepared.preparation, event, events);
    const auto* history = find(ability_host->sabotage_history, prepared.planet, [](const auto& r) { return r.planet; });
    if (history && history->count == std::numeric_limits<std::uint32_t>::max()) return reject();
    // WGCH-30/77: a human's prepared choice has the menu's absence of zero. WGCH-70/77: after a computer player's direct sabotage the
    // ability's own pair decides. Zero or less selects the default absence when the return is scheduled.
    const auto* profile = paid_route ? nullptr : find(setup.ability_host->profiles, actor.current_type, [](const auto& r) { return r.type; });
    const auto* own = profile && profile->sabotage ? &*profile->sabotage : nullptr;
    auto defeat = prepare_ability_defeat(actor, prepared.absence, true);
    if (!defeat) return reject();
    if (own) {
        // The structure is drawn before the absence: the consumption follows the action.
        const auto absence = draw_ability_absence(own->respawn_minimum, own->respawn_maximum);
        if (!absence) return stop(absence.error());
        defeat->seconds = absence.value();
    }
    auto balance = math::subtract(account->credits, prepared.price), delta = math::negate(prepared.price);
    if (!balance || !delta) return stop(balance ? delta.error() : balance.error());
    const auto structure_type = found->type; // the removal below frees the row
    // WGCH-29/30: the structure leaves first; payment, history and the actor follow only after removal.
    if (auto removed = remove_sabotaged_structure(index, *found, actor.owner, paid_route); !removed) return stop(removed.error());
    if (paid_route) {
        if (credit_notification_handler) {
            auto notice = credit_notification_handler({CreditNotification::Kind::windfall, actor.owner, balance.value(), delta.value(), {}});
            if (!notice) return stop(notice.error());
        }
        account->credits = balance.value(); dirty[static_cast<std::size_t>(StateSection::players)] = true;
    }
    // WGCH-77/134: only a computer player's route reports the landing; the human's paid menu route reports the structure alone.
    if (ability_story_handler && !paid_route)
        if (auto told = ability_story_handler({AbilityStoryNotice::Kind::hero_landed, actor.owner, prepared.planet, actor.current_type, {}}); !told) return stop(told.error());
    auto consumed = ability_consumption_handler(*defeat);
    if (!consumed) return stop(consumed.error());
    if (auto* retained = find(ability_host->preparations, actor.id, [](const auto& p) { return p.actor; })) retained->open = false;
    AbilityResult result{ability_host->next_request++, prepared.preparation, actor.id, prepared.planet,
        actor.owner, 0, AbilityOutcome::purchased};
    result.kind = AbilityKind::structure_sabotage;
    put(ability_host->results, std::move(result), [](const auto& p) { return p.actor; });
    touch_abilities();
    // WGCH-77/135: the planet's owner hears and sees it too; a computer player's is kept to those who have discovered the planet.
    voice_to_every_human(feedback_notice_handler, observer, GalacticFeedbackNotice::Kind::sabotage_success, actor.owner,
        prepared.planet, events.size(), !paid_route);
    const auto* saboteur = economy_corruption ? find(economy_corruption->players, actor.owner, [](const auto& p) { return p.player; }) : nullptr;
    show_ability_effect(AbilityKind::structure_sabotage, prepared.planet, events.size(), saboteur && !saboteur->human);
    // WGUI-187-S8, WGCH-135: a computer player's sabotage is told to the player the planet now belongs to, by its text alone. An
    // unowned planet has nobody to tell (recipient 0 would mean every human).
    if (const auto victim = control->state[index].current_player; !paid_route && victim && victim != actor.owner) {
        GalacticFeedbackNotice line{}; line.planet = prepared.planet; line.ability = AbilityKind::structure_sabotage;
        line.advisor = GalacticFeedbackNotice::Advisor::sabotage_victim; line.colour_player = actor.owner;
        line.actor_type = actor.current_type; line.target_type = structure_type;
        advise(line, victim, events.size());
    }
    event.kind = GalacticEventKind::ability_settled; event.value = prepared.preparation; events.push_back(event);
}
} // namespace eawr::sim::galactic
