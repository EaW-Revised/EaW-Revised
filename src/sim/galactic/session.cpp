#include "eawr/sim/galactic/session.hpp"
#include "eawr/core/gc_profile.hpp"


#include "encoding.hpp"
#include "../replay_internal.hpp"
#include "session_impl.hpp"
#include "eawr/sim/galactic/movement.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "emptied_transports.hpp"
#include "session_diagnostic.hpp"
#include "checkpoint_fields_internal.hpp"
#include "checkpoint_commands_internal.hpp"
#include "restore_validation_internal.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"
#include "eawr/sim/galactic/ability_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace eawr::sim::galactic {
using session_detail::fail;

using session_detail::FleetData;
using session_detail::GatheredObject;
using session_detail::ObjectKind;
using session_detail::PlanetData;
using session_detail::RouteData;
using session_detail::StableId;

namespace {

// The archive retains authoritative owners and ordered sparse service indexes. Process-local
// adapters, hash caches, immutable content and publication caches are rebound or rebuilt.
template <class A, class T> void checkpoint_owner(A& a, T& v) {
    a(v.completed_tick, v.next_id, v.clock, v.seats, v.seat_control,
        v.economy, v.production, v.income, v.economy_corruption, v.ability_host, v.score_ledger, v.history_archive,
        v.victory, v.control, v.control_effects, v.observer, v.planet_access, v.movement_inputs, v.detached_units,
        v.production_originals, v.actor_records, v.pending_actor_changes, v.population,
        v.population_stale, v.live_object_count, v.applied_outcomes,
        v.pending, v.last_submitted, v.executed,
        v.next_native_invasion, v.native_invasions, v.native_invasion_queue,
        v.native_replay, v.native_replay_cursor, v.native_sequence, v.executed_dropped, v.native_dropped,
        v.native_replay_end, v.native_replaying,
        v.corruption_due, v.active_producers, v.original_owned_counts, v.owned_planet_counts,
        v.income_blocker_next_expiry, v.carried_conflicts, v.event_frames);
}

// Below this many objects the gather's small copies cost less on one partition than spread over
// the pool (the tactical gather's measured cutoff, #892). Scheduling only: never a result.
constexpr std::size_t gather_single_partition_below = 256;
[[nodiscard]] std::string command_context(const GameCommand& command) {
    return "command (tick " + std::to_string(command.key.tick) + ", seat " + std::to_string(command.key.seat.value)
        + ", sequence " + std::to_string(command.key.sequence) + ")";
}

} // namespace

std::size_t GalacticSession::load_note_count() const noexcept { return impl_->load_note_count; }
std::vector<core::LoadNote> GalacticSession::load_notes() const {
    return impl_->load_note_collector.snapshot();
}
void GalacticSession::add_runtime_load_notes(std::span<const core::LoadNote> notes) {
    if (notes.empty()) return;
    core::LoadNoteBuffer buffer;
    for (const auto& note : notes) buffer.runtime(note);
    impl_->merge_load_notes(buffer);
}

core::Result<std::vector<std::uint8_t>> GalacticSession::save_checkpoint_state(OfferPool* const pool) const {
    using namespace checkpoint_detail;
    try {
        if (impl_->failed || impl_->native_applying) throw Invalid("owner is not at a healthy save barrier");
        Writer out;
        out.offers = pool;
        out(impl_->sorted_planets(), impl_->sorted_routes(), impl_->sorted_fleets());
        checkpoint_owner(out, *impl_);
        // The applied journal is history: the recording section carries it, so the owner keeps only its length (#4058).
        // The not yet applied part of a staged recording (native_replay) stays here: no recording carries it.
        out(static_cast<std::uint64_t>(impl_->native_effects.size()));
        out(impl_->snapshot->events());
        std::vector<PlanetId> terminated;
        if (impl_->control) for (const auto& row : impl_->control->planets)
            if (row.income_ability_terminated) terminated.push_back(row.planet);
        if (!terminated.empty()) out(terminated); // sparse tail preserves the released owner layout
        return core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
    } catch (const Invalid& error) {
        return fail<std::vector<std::uint8_t>>(diagnostic_codes::invalid_setup, error.what());
    }
}

core::Result<void> GalacticSession::load_checkpoint_state(std::span<const std::uint8_t> bytes, OfferPool* const pool) {
    using namespace checkpoint_detail;
    try {
        if (impl_->completed_tick || impl_->failed) throw Invalid("direct restore requires a fresh private owner");
        Reader in(bytes, pool);
        std::vector<Planet> planets; std::vector<Route> routes; std::vector<Fleet> fleets;
        in(planets, routes, fleets);
        // The recording the session was built from staged the applied journal; direct restore adopts it as applied.
        auto journal = std::move(impl_->native_replay);
        impl_->native_replay.clear();
        // The owner's own staged entries, those of a replay that was saved on its way, come back without their writers (#13296).
        auto authors = std::exchange(impl_->native_replay_authors, {});
        checkpoint_owner(in, *impl_);
        const auto player_rows_match = [&](const auto& rows) {
            if (rows.size() != impl_->setup.players.size()) return false;
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (rows[i].player != impl_->setup.players[i].player_id) return false;
            return true;
        };
        const auto planet_rows_match = [&](const auto& rows) {
            if (rows.size() != impl_->setup.planets.size()) return false;
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (rows[i].planet != impl_->setup.planets[i].id) return false;
            return true;
        };
        if (impl_->economy.has_value() != impl_->setup.player_economy.has_value()
            || impl_->production.has_value() != impl_->setup.production.has_value()
            || impl_->income.has_value() != impl_->setup.income.has_value()
            || impl_->economy_corruption.has_value() != impl_->setup.economy_corruption.has_value()
            || impl_->control.has_value() != impl_->setup.control.has_value()
            || impl_->observer.has_value() != impl_->setup.observer.has_value())
            throw Invalid("restored service tables differ from setup");
        if (impl_->economy) {
            if (!player_rows_match(impl_->economy->players))
                throw Invalid("restored economy roster differs from setup");
            if (impl_->setup.fiscal && std::any_of(impl_->economy->players.begin(), impl_->economy->players.end(),
                [](const auto& row) { return row.credit_cap.raw() < 0; }))
                throw Invalid("restored economy has a negative fiscal credit cap");
        }
        if (impl_->production && (!player_rows_match(impl_->production->players)
            || !planet_rows_match(impl_->production->planets)))
            throw Invalid("restored production tables differ from setup");
        if (!impl_->production && !impl_->active_producers.empty())
            throw Invalid("restored production index has no service");
        if (impl_->production) {
            const auto& production = *impl_->production;
            for (const auto index : impl_->active_producers)
                if (index >= production.planets.size()) throw Invalid("restored production index is out of range");
            for (const auto& planet : production.planets) {
                if (!std::is_sorted(planet.offers.begin(), planet.offers.end(),
                    [](const auto& a, const auto& b) { return a.type < b.type; }))
                    throw Invalid("restored production offers are unordered");
                for (const auto& queue : planet.queues) for (const auto& entry : queue) {
                    const auto found = std::lower_bound(planet.offers.begin(), planet.offers.end(), entry.type,
                        [](const auto& offer, auto type) { return offer.type < type; });
                    if (found == planet.offers.end() || found->type != entry.type)
                        throw Invalid("restored production queue names an absent offer");
                }
            }
        }
        if (impl_->income && !planet_rows_match(impl_->income->inputs.planets))
            throw Invalid("restored income table differs from setup");
        if (impl_->economy_corruption && (!player_rows_match(impl_->economy_corruption->players)
            || !planet_rows_match(impl_->economy_corruption->planets)))
            throw Invalid("restored corruption tables differ from setup");
        if (impl_->control && (impl_->control->players != impl_->setup.control->players
            || !planet_rows_match(impl_->control->planets) || !planet_rows_match(impl_->control->state)))
            throw Invalid("restored control roster differs from setup");
        // The rest of the live-state invariants, after the identity and shape checks above they rely on.
        if (impl_->production)
            if (const auto problem = restore_detail::production_problem(impl_->setup, impl_->seats, *impl_->production)) throw Invalid(*problem);
        if (impl_->income)
            if (const auto problem = restore_detail::income_problem(impl_->setup, *impl_->income, impl_->income_blocker_next_expiry))
                throw Invalid(*problem);
        if (impl_->economy_corruption)
            if (const auto problem = restore_detail::corruption_problem(impl_->setup, *impl_->economy_corruption)) throw Invalid(*problem);
        if (impl_->control)
            if (const auto problem = restore_detail::control_problem(impl_->setup, *impl_->control)) throw Invalid(*problem);
        if (impl_->observer) {
            const auto& o = *impl_->observer;
            if (o.players.size() != impl_->setup.players.size() || o.planets.empty()
                || o.planets.size() != impl_->setup.planets.size()
                || o.records.size() != o.players.size() * o.planets.size())
                throw Invalid("restored observer table shape differs from setup");
            if (!player_rows_match(o.players) || !planet_rows_match(o.planets))
                throw Invalid("restored observer roster differs from setup");
            for (std::size_t i = 0; i < o.records.size(); ++i)
                if (o.records[i].player != o.players[i / o.planets.size()].player
                    || o.records[i].planet != o.planets[i % o.planets.size()].planet)
                    throw Invalid("restored observer records differ from roster");
            if (const auto problem = restore_detail::observer_problem(impl_->setup, o)) throw Invalid(*problem);
        }
        if (impl_->seat_control && impl_->seat_control->battle)
            if (const auto problem = restore_detail::battle_roles_problem(impl_->setup, impl_->seats, *impl_->seat_control->battle))
                throw Invalid(*problem);
        if (impl_->history_archive.size() != impl_->setup.players.size()) throw Invalid("History archive player roster differs");
        for (const auto& player : impl_->setup.players) {
            const auto at = impl_->history_archive.find(player.player_id);
            if (at == impl_->history_archive.end()) throw Invalid("History archive player is missing");
            for (const auto& row : at->second)
                if (row.frame > galactic_max_ticks || row.planets > galactic_max_objects || row.technology < 0
                    || !row.economy.finite() || !row.military.finite())
                    throw Invalid("invalid stored History field");
        }
        std::uint64_t journal_entries{}; in(journal_entries);
        if (journal_entries != journal.size() || impl_->native_sequence != impl_->native_dropped + journal.size() + 1U
            || (!journal.empty() && (journal.front().sequence != impl_->native_dropped + 1U
                || journal.back().frontier > impl_->completed_tick)))
            throw Invalid("owner journal differs from the recording it restores");
        impl_->native_effects = std::move(journal); impl_->native_authors = std::move(authors);
        std::vector<GalacticEvent> events; in(events);
        if (in.remaining()) {
            std::vector<PlanetId> terminated; in(terminated);
            if (terminated.empty() || !impl_->control || !std::is_sorted(terminated.begin(), terminated.end())
                || std::adjacent_find(terminated.begin(), terminated.end()) != terminated.end())
                throw Invalid("invalid terminated income ability tail");
            for (const auto planet : terminated) {
                auto at = std::lower_bound(impl_->control->planets.begin(), impl_->control->planets.end(), planet,
                    [](const auto& row, auto id) { return row.planet < id; });
                if (at == impl_->control->planets.end() || at->planet != planet)
                    throw Invalid("terminated income ability names an absent planet");
                at->income_ability_terminated = true;
            }
        }
        if (in.remaining() || impl_->completed_tick > galactic_max_ticks
            || !impl_->next_id || impl_->next_id < impl_->setup.first_free_entity_id // CGS-10: a cleared identity stays used
            || impl_->applied_outcomes > impl_->setup.outcomes.size()
            || impl_->native_replay_cursor > impl_->native_replay.size()) throw Invalid("inconsistent owner barrier");
        std::set<PlanetId> carried_planets;
        for (const auto& conflict : impl_->carried_conflicts)
            if (!carried_planets.insert(conflict.planet).second
                || std::none_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == conflict.planet; })
                || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(), [&](const auto& row) { return row.player_id == conflict.invader; }))
                throw Invalid("invalid carried conflict");
        const auto past = [&](const std::optional<std::uint64_t>& frame) { return !frame || *frame <= impl_->completed_tick; };
        PlanetId last_planet{};
        for (const auto& row : impl_->event_frames.planets) {
            if (row.planet <= last_planet || !past(row.space_conflict_end) || !past(row.ground_conflict_end) || !past(row.owner_change)
                || std::none_of(planets.begin(), planets.end(), [&](const auto& planet) { return planet.id == row.planet; }))
                throw Invalid("invalid planet event frames");
            last_planet = row.planet;
        }
        PlayerId last_player{};
        for (const auto& row : impl_->event_frames.players) {
            if (row.player <= last_player || !past(row.space_defender) || !past(row.space_attacker) || !past(row.ground_defender)
                || !past(row.ground_attacker)
                || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(), [&](const auto& player) { return player.player_id == row.player; }))
                throw Invalid("invalid player conflict frames");
            last_player = row.player;
        }
        ++impl_->event_frames_generation;
        std::set<EntityId> ids;
        const auto identity = [&](EntityId id) {
            if (!id || id >= impl_->next_id || !ids.insert(id).second) throw Invalid("invalid live object identity");
        };
        impl_->registry.clear(); impl_->planets.clear(); impl_->routes.clear(); impl_->fleets.clear();
        impl_->incident_route_cache.reset();
        for (const auto& row : planets) { identity(row.id); impl_->insert(row); }
        for (const auto& row : routes) { identity(row.id); impl_->insert(row); }
        for (const auto& row : fleets) {
            if (row.raid_destination && (!*row.raid_destination || !impl_->movement_inputs || !impl_->movement_inputs->raid
                || !impl_->planets.contains(*row.raid_destination))) throw Invalid("invalid retained raid destination");
            identity(row.id); impl_->insert(row, Impl::FleetSource::stored);
        }
        if (impl_->setup.rules.maximum_fleet_movement_distance) {
            auto graph = PlanetGraph::build(planets, routes, *impl_->setup.rules.maximum_fleet_movement_distance);
            if (!graph) return core::Result<void>::failure(graph.error());
            impl_->graph = std::move(graph).value();
        }
        impl_->native_invasion_transport_count = 0;
        for (const auto id : impl_->native_invasion_queue) {
            const auto at = impl_->native_invasions.find(id);
            if (at == impl_->native_invasions.end()) throw Invalid("invasion queue names an absent request");
            impl_->native_invasion_transport_count += at->second.transports.size();
        }
        impl_->rebuild_technology_price_expiry();
        impl_->published_actor_records.reset(); impl_->published_production_originals.reset();
        impl_->production_offer_hashes.reset(); impl_->production_offer_rows.reset(); impl_->view_publications.clear();
        impl_->published_economy_input_generation.reset();
        impl_->income_forecast_cache.reset(); impl_->gathered_income_inputs.reset(); impl_->shared_offer_basis.reset();
        impl_->income_inputs_stored = 0; impl_->income_order_generation = 0; impl_->shown_income.reset();
        impl_->reduction_sources_key.reset(); impl_->reduction_sources_cache.clear();
        impl_->movement_access_generation = std::numeric_limits<std::uint64_t>::max();
        impl_->control_stealth_inputs.clear(); impl_->control_stealth_generation = 0;
        impl_->dirty.fill(true); impl_->cached_hash_present = false;
        impl_->invalidate_observer_projection();
        // Immediate on purpose (#6933): this is the checkpoint load, which rebuilds every cache and never runs inside an AI batch.
        impl_->snapshot = impl_->make_snapshot(std::move(events));
        // Re-encoding through the same pool finds each table where it was saved; an equal table under another index
        // (a pool that is not canonical) re-encodes differently and is refused here.
        auto canonical = save_checkpoint_state(pool);
        if (!canonical || !std::equal(bytes.begin(), bytes.end(), canonical.value().begin(), canonical.value().end()))
            throw Invalid("noncanonical owner barrier");
        return core::Result<void>::success();
    } catch (const Invalid& error) {
        return fail<void>(diagnostic_codes::invalid_setup, error.what());
    }
}

bool GalacticSession::Impl::human_controls(const PlayerId player) const {
    if (!seat_control) return false;
    const auto& controllers = seat_control->control.controllers;
    return std::any_of(controllers.begin(), controllers.end(), [&](const auto& row) { return row.player == player && row.kind == FactionControl::human; });
}
const Seat* GalacticSession::Impl::seat(const SeatId id) const noexcept {
    const auto found = std::lower_bound(
        seats.begin(), seats.end(), id, [](const Seat& row, const SeatId value) { return row.seat_id < value; });
    return found != seats.end() && found->seat_id == id ? &*found : nullptr;
}

std::optional<std::string> GalacticSession::Impl::seat_admission_problem(const SeatId id, const SeatAdmit& admit) const {
    if (!seat_control) return "seat admission needs the seat-control policy";
    if (id.value == 0 || (!seats.empty() && !(seats.back().seat_id < id))) return "an admitted seat id must be above every existing seat id";
    // Rows of a running match whose person never came in use up ids too. A replay, and the offer of a loaded save, take none further above
    // the setup's seats than this, so a seat past it could play but not be saved.
    if (!setup.seats.empty() && id.value > setup.seats.back().seat_id.value + galactic_max_human_seats) return "no seat id is left for another human";
    if (seats.size() >= galactic_max_seats) return "too many seats";
    if (!std::any_of(setup.players.begin(), setup.players.end(), [&](const GalacticPlayer& row) { return row.player_id == admit.player; }))
        return "the admitted seat names no listed player";
    const auto& controllers = seat_control->control.controllers;
    if (std::none_of(controllers.begin(), controllers.end(), [&](const FactionController& row) { return row.player == admit.player; }))
        return "the admitted faction has no controller";
    std::size_t humans = 0;
    std::set<HumanSideId> sides;
    std::optional<HumanSideId> own_side;
    for (const auto& row : seats) {
        if (row.kind != SeatKind::human) continue;
        ++humans; sides.insert(row.human_side_id);
        if (row.player == admit.player) own_side = row.human_side_id;
    }
    if (humans >= galactic_max_human_seats) return "too_many_human_seats";
    if (own_side) {
        // A faction that already has humans is a shared seat: same side as them, whatever the lobby asked for.
        if (admit.human_side != *own_side) return "an admitted seat joins the side of its faction";
    } else {
        // Every human side holds at least one human seat, so the seat cap above is also the cap on sides (DEV-54).
        static_assert(galactic_max_human_sides >= galactic_max_human_seats);
        if (sides.contains(admit.human_side)) return "the faction has no human seat, so it cannot join an existing side";
    }
    return std::nullopt;
}

std::optional<std::string> GalacticSession::seat_admission_refusal(const SeatId seat, const SeatAdmit& admit) const {
    return impl_->seat_admission_problem(seat, admit);
}

void GalacticSession::Impl::execute(const GameCommand& command, const std::uint64_t tick, std::vector<GalacticEvent>& events,
    const bool pending_local_conflict) {
    GalacticEvent event{tick, GalacticEventKind::command_executed, command.key.seat, invalid_entity_id,
        command.key.sequence, 0, GalacticRejectReason::none};
    const auto reject = [&](const GalacticRejectReason reason) {
        event.kind = GalacticEventKind::command_rejected;
        event.reason = reason;
        events.push_back(event);
    };
    if (const auto* console = std::get_if<DebugConsoleCommand>(&command.payload)) {
        // DC-3 #8377: the gate ran at submit and, with the latch, in the campaign layer. The envelope's world effect is the
        // opcode-62/63 body it names; a verb with another executor (campaign layer) has no world effect here.
        auto effect = debug_console_world_effect(*console);
        if (!effect) return reject(GalacticRejectReason::unknown_value);
        return execute(GameCommand{command.key, std::move(*effect)}, tick, events, pending_local_conflict);
    }
    const auto* issuer = seat(command.key.seat);
    const auto session_dirty = [&] { dirty[static_cast<std::size_t>(StateSection::session)] = true; };
    if (const auto* admit = std::get_if<SeatAdmit>(&command.payload)) {
        // The load prologue validated the whole batch (seat_admission_problem); a refusal here is a programming error
        // that must not change state, so it is rejected like any other command.
        if (issuer || seat_admission_problem(command.key.seat, *admit)) return reject(GalacticRejectReason::not_authorized);
        seats.push_back({command.key.seat, admit->player, SeatKind::human, admit->lobby_slot, true, admit->human_side});
        auto& teams = seat_control->control.teams;
        const auto team = std::lower_bound(teams.begin(), teams.end(), admit->human_side,
            [](const TeamLead& row, const HumanSideId value) { return row.side < value; });
        if (team == teams.end() || team->side != admit->human_side) teams.insert(team, TeamLead{admit->human_side, SeatId{}, false});
        const bool human_before = human_controls(admit->player);
        update_seat_control_policy(*seat_control, seats);
        // The faction's AI issuer acts only while its controller is the AI: a taken-over faction freezes it in place
        // (its configuration and state stay in seat_control), and the last human leaving wakes the same AI again.
        for (auto& row : seats) if (row.kind == SeatKind::ai && row.player == admit->player) {
            const auto& controllers = seat_control->control.controllers;
            const auto controller = std::find_if(controllers.begin(), controllers.end(), [&](const auto& value) { return value.player == row.player; });
            row.active = controller != controllers.end() && controller->kind == FactionControl::ai;
        }
        events.push_back(event);
        follow_faction_control(admit->player, human_before, tick, events);
        admit_observer(admit->player);
        // TM-04/#5355: a second active human lowers a faster shared clock to the multiplayer maximum, as a rejoin does.
        if (std::count_if(seats.begin(), seats.end(), [](const Seat& row) { return row.active && row.kind == SeatKind::human; }) > 1)
            for (const bool tactical : {false, true}) {
                auto& setting = tactical ? clock.tactical_speed : clock.strategic_speed;
                if (setting.raw() <= multiplayer_speed_max_raw) continue;
                setting = math::Fixed::from_raw(multiplayer_speed_max_raw);
                event.kind = GalacticEventKind::speed_changed; event.subject = tactical ? 1U : 0U;
                event.value = static_cast<std::uint64_t>(setting.raw());
                events.push_back(event);
            }
        session_dirty(); return;
    }
    if (const auto* kick = std::get_if<SeatKick>(&command.payload)) {
        if (!issuer || issuer->kind != SeatKind::human) return reject(GalacticRejectReason::not_authorized);
        if (!issuer->active) return reject(GalacticRejectReason::inactive_seat);
        const auto target = std::find_if(seats.begin(), seats.end(), [&](const Seat& row) { return row.seat_id == kick->seat; });
        if (target == seats.end() || target->kind != SeatKind::human || target->active)
            return reject(GalacticRejectReason::unknown_subject);
        event.kind = GalacticEventKind::seat_removed; event.subject = kick->seat.value;
        events.push_back(event); return;
    }
    if (std::holds_alternative<SeatLeave>(command.payload) || std::holds_alternative<SeatRejoin>(command.payload)) {
        if (!seat_control || !issuer || issuer->kind != SeatKind::human)
            return reject(GalacticRejectReason::not_authorized);
        const bool active = std::holds_alternative<SeatRejoin>(command.payload);
        if (issuer->active == active) return reject(GalacticRejectReason::inactive_seat);
        const auto index = static_cast<std::size_t>(issuer - seats.data());
        seats[index].active = active;
        if (!active && multiplayer_flag() && std::none_of(seats.begin(), seats.end(), [](const auto& row) {
            return row.active && row.kind == SeatKind::human;
        })) clock.pause_depth = pending_local_conflict ? std::min(clock.pause_depth, 1U) : 0U;
        const bool human_before = human_controls(issuer->player);
        update_seat_control_policy(*seat_control, seats);
        // Only the departing/rejoining faction's fallback issuers change activity.
        for (auto& row : seats) if (row.kind == SeatKind::ai && row.player == issuer->player) {
            const auto& controllers = seat_control->control.controllers;
            const auto controller = std::find_if(controllers.begin(), controllers.end(), [&](const auto& value) { return value.player == row.player; });
            row.active = controller != controllers.end() && controller->kind == FactionControl::ai;
        }
        events.push_back(event);
        follow_faction_control(issuer->player, human_before, tick, events);
        // TM-04/#5355: a rejoin that makes the session multi-human lowers a faster strategic or tactical speed to the
        // shared multiplayer maximum (2x) here, in order (strategic first, as subject 0, then tactical, subject 1).
        if (active && std::count_if(seats.begin(), seats.end(), [](const Seat& row) { return row.active && row.kind == SeatKind::human; }) > 1)
            for (const bool tactical : {false, true}) {
                auto& setting = tactical ? clock.tactical_speed : clock.strategic_speed;
                if (setting.raw() <= multiplayer_speed_max_raw) continue;
                setting = math::Fixed::from_raw(multiplayer_speed_max_raw);
                event.kind = GalacticEventKind::speed_changed; event.subject = tactical ? 1U : 0U;
                event.value = static_cast<std::uint64_t>(setting.raw());
                events.push_back(event);
            }
        session_dirty(); return;
    }
    if (const auto* join = std::get_if<JoinBattleSide>(&command.payload)) {
        if (!seat_control || !seat_control->battle || seat_control->battle->conflict != join->conflict)
            return reject(GalacticRejectReason::unknown_subject);
        if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
        auto& battle = *seat_control->battle;
        // D11 / #9635: an uninvolved human seat starts on stay_out and may switch between stay_out and spectate until the battle
        // starts (the tactical-start transition closes the window). Joining a fighting side is one decision and never
        // changes; a legacy row (`pending`, saved before #9635) takes any choice once.
        // Owner 12-08: the side choice has a timeout (the battle's deadline tick, the same tick resolve_battle_roles decides on).
        // A fighting join at or after it is refused on every peer: the command's lockstep tick decides, never wall-clock time, so
        // a click sent just before the timeout that lands on a later tick is refused everywhere. stay_out and spectate stay open.
        // Owner 12-08 (#9966): a bystander that made no choice before the timeout may still switch between stay_out and spectate
        // for the whole battle, until end_battle_roles drops the row (then unknown_subject); a fighting join stays refused once the
        // battle has started.
        const bool join_window_closed = tick >= battle.deadline_tick;
        const auto row = std::find_if(battle.joins.begin(), battle.joins.end(), [&](const BattleJoin& value) { return value.seat == issuer->seat_id; });
        const bool fighting = join->side == BattleJoinSide::first || join->side == BattleJoinSide::second;
        if (issuer->kind != SeatKind::human || row == battle.joins.end() || (fighting && battle.resolved && battle.ready_resolved)
            || (fighting && join_window_closed)
            || row->side == BattleJoinSide::first || row->side == BattleJoinSide::second
            || (!fighting && join->side != BattleJoinSide::stay_out && join->side != BattleJoinSide::spectate))
            return reject(GalacticRejectReason::not_authorized);
        // A fighter that joins inside the window of a room with the readiness gate (the roles are decided from the start there)
        // becomes a readiness participant (a legacy row is added when the roles resolve), so the child waits for its battle view
        // like for any other fighter. No fighting join reaches this point once the window closed.
        if (fighting && battle.resolved && !battle.ready_resolved
            && std::none_of(battle.ready.begin(), battle.ready.end(), [&](const BattleReady& value) { return value.seat == issuer->seat_id; })) {
            battle.ready.push_back({issuer->seat_id, false});
            std::sort(battle.ready.begin(), battle.ready.end(), [](const BattleReady& a, const BattleReady& b) { return a.seat < b.seat; });
            // A battle that held its window for bystanders only (no fighter to wait for) had a short deadline: the new
            // fighter gets the full time to load its battle view.
            battle.ready_deadline_tick = std::max(battle.ready_deadline_tick, tick + battle_ready_timeout_ticks);
        }
        row->side = join->side; event.subject = battle.conflict; event.value = static_cast<std::uint64_t>(row->side);
        session_dirty(); events.push_back(event); return;
    }
    if (const auto* ready = std::get_if<BattleViewReady>(&command.payload)) {
        // #8449: one report per active human seat, before the battle starts; anything else changes nothing.
        if (!seat_control || !seat_control->battle || seat_control->battle->conflict != ready->conflict)
            return reject(GalacticRejectReason::unknown_subject);
        if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
        auto& battle = *seat_control->battle;
        const auto row = std::find_if(battle.ready.begin(), battle.ready.end(), [&](const BattleReady& value) { return value.seat == issuer->seat_id; });
        if (issuer->kind != SeatKind::human || row == battle.ready.end() || battle.ready_resolved || row->ready)
            return reject(GalacticRejectReason::not_authorized);
        row->ready = true; event.subject = battle.conflict;
        session_dirty(); events.push_back(event); return;
    }
    if (const auto* fixup = std::get_if<PostLoadFixup>(&command.payload)) {
        clock.pause_depth = fixup->resume ? 1U : fixup->pause_depth;
        // WGS-61: the single-player zero-depth load uses the normal resume path.
        if (fixup->resume) execute({command.key, ResumeGalaxy{}}, tick, events);
        session_dirty();
        event.kind = GalacticEventKind::load_fixup_completed;
        event.subject = fixup->pending_battle ? 1U : 0U;
        event.value = fixup->autosave ? 1U : 0U;
        events.push_back(event);
        return;
    }
    if (const auto* deployment = std::get_if<DeployGroundAbility>(&command.payload)) {
        const auto before = events.size();
        dispatch_ground_ability(deployment->actor, deployment->planet, command.key.seat, command.key.sequence, tick, events, true);
        // The subject names the supplied object, so the issuing seat can say which drop was refused.
        if (events.size() == before) { event.kind = GalacticEventKind::command_rejected; event.reason = GalacticRejectReason::ability_not_usable_here; event.subject = deployment->actor; events.push_back(event); }
        return;
    }
    if (std::holds_alternative<ObserverCommand>(command.payload)) {
        execute_observer(command, tick, events); return;
    }
    if (std::holds_alternative<PrepareBlackMarket>(command.payload) || std::holds_alternative<BuyBlackMarket>(command.payload)) {
        if (ability_host) { execute_ability(command, tick, events); return; }
        execute_black_market(command, tick, events); return;
    }
    if (std::holds_alternative<PrepareGalacticAbility>(command.payload)
        || std::holds_alternative<ExecutePreparedAbility>(command.payload)
        || std::holds_alternative<CancelGalacticAbility>(command.payload)) {
        execute_ability(command, tick, events); return;
    }
    if (const auto* save = std::get_if<SaveRequest>(&command.payload)) {
        const bool allowed = issuer && issuer->active && issuer->kind == SeatKind::human
            // WGS-33: quick-save and autosave do nothing in multiplayer mode; the ordinary save stays admitted.
            // Deviation (#7852): the prebattle autosave is admitted in multiplayer too.
            && (!(save->quick || save->autosave) || !multiplayer_flag() || (save->autosave && save->prebattle))
            // WGS-99/142/143: a prebattle autosave is the producer at Begin, issued from the conflict's own
            // pause with the conflict still pending and no child staged; every other state refuses it.
            && (!save->prebattle || prebattle_autosave_window);
        event.kind = allowed ? GalacticEventKind::save_requested : GalacticEventKind::save_rejected;
        event.value = static_cast<std::uint64_t>(save->slot);
        event.subject = save->prebattle ? 1U : 0U;
        events.push_back(event);
        return;
    }
    if (std::holds_alternative<PauseGalaxy>(command.payload) || std::holds_alternative<ResumeGalaxy>(command.payload)
        || std::holds_alternative<SetSpeed>(command.payload)) {
        // Any active seat, in coop and versus alike, until the multiplayer vote rules land.
        if (issuer == nullptr || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
    }
    // TP-MP02: one shared human hold; system conflict/summary holds are separate.
    const std::uint32_t protected_pause = pending_local_conflict ? 1U : 0U;
    if (multiplayer_flag() && (std::holds_alternative<PauseGalaxy>(command.payload)
        || std::holds_alternative<ResumeGalaxy>(command.payload)) && issuer->kind != SeatKind::human)
        return reject(GalacticRejectReason::not_authorized);
    if (std::holds_alternative<PauseGalaxy>(command.payload)) {
        if (multiplayer_flag() && clock.pause_depth > protected_pause) { events.push_back(event); return; }
        events.push_back(event);
        // WGM-05: nested; only the first pause has first-pause effects.
        ++clock.pause_depth;
        session_dirty();
        if (clock.pause_depth == 1 || (multiplayer_flag() && clock.pause_depth == protected_pause + 1)) {
            event.kind = GalacticEventKind::galaxy_paused;
            events.push_back(event);
        }
        return;
    }
    if (std::holds_alternative<ResumeGalaxy>(command.payload)) {
        // WGM-06: a resume needs a positive counter; only the decrement to zero resumes.
        if (clock.pause_depth == 0 || (multiplayer_flag() && clock.pause_depth <= protected_pause))
            return reject(GalacticRejectReason::not_paused);
        events.push_back(event);
        if (multiplayer_flag()) clock.pause_depth = protected_pause;
        else --clock.pause_depth;
        session_dirty();
        if (clock.pause_depth == 0 || (multiplayer_flag() && clock.pause_depth == protected_pause)) {
            event.kind = GalacticEventKind::galaxy_resumed;
            events.push_back(event);
        }
        return;
    }
    if (const auto* speed = std::get_if<SetSpeed>(&command.payload)) {
        // TM-04/#5355: with several active human seats the shared strategic and battle-child speeds go up to 2x
        // (MP-06's setting 4); 4x fast forward and anything above 2x is refused here, not only hidden by the HUD.
        if (speed->factor.raw() > multiplayer_speed_max_raw
            && std::count_if(seats.begin(), seats.end(), [](const Seat& row) { return row.active && row.kind == SeatKind::human; }) > 1)
            return reject(GalacticRejectReason::not_authorized);
        event.subject = speed->tactical ? 1U : 0U;
        event.value = static_cast<std::uint64_t>(speed->factor.raw());
        events.push_back(event);
        auto& setting = speed->tactical ? clock.tactical_speed : clock.strategic_speed;
        if (setting == speed->factor) return;
        setting = speed->factor;
        event.kind = GalacticEventKind::speed_changed;
        events.push_back(event);
        return;
    }
    if (const auto* order = std::get_if<DebugSetPlanetOwner>(&command.payload)) {
        event.subject = order->planet;
        event.value = order->owner;
        if (issuer == nullptr || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
        const auto planet = planets.find(order->planet);
        const auto& players = setup.players;
        if (planet == planets.end()) return reject(GalacticRejectReason::unknown_subject);
        if (std::none_of(players.begin(), players.end(), [&](const GalacticPlayer& row) { return row.player_id == order->owner; })) {
            return reject(GalacticRejectReason::unknown_value);
        }
        events.push_back(event);
        auto& data = registry.get<PlanetData>(planet->second);
        if (data.owner == order->owner) return;
        // #8378: with a political-control row the console's `owner` is a real change of control, the routine the story's
        // SET_PLANET_FACTION uses (WST-42): the previous owner's special structures, starbase, ground units and orbit
        // fleets leave, the control modifiers go, and the planet is given at full control (control state, production
        // gate, visibility, victory tests, corruption, income). Only a galaxy without a control model keeps the field write.
        if (control && std::any_of(control->planets.begin(), control->planets.end(), [&](const auto& row) { return row.planet == order->planet; })) {
            // Unlike the story gift, a console change of hands records a conquest (WGP-101).
            record_planet_change(order->planet, data.owner, order->owner);
            if (auto changed = story_planet_faction(order->planet, order->owner, tick, events); !changed) return stop(changed.error());
            // #9970: the new control can leave opposing forces in the orbit; the planet form of the orbit test (WGM-154) queues the battle.
            if (movement_inputs) if (auto tested = recheck_movement_orbit(order->planet, tick, events); !tested) reject(GalacticRejectReason::unknown_value);
            return;
        }
        --owned_planet_counts[data.owner];
        ++owned_planet_counts[order->owner];
        record_planet_change(order->planet, data.owner, order->owner); // WGP-101
        tell_scoring_planet(order->planet, data.owner, order->owner);
        const auto previous_owner = data.owner;
        rebind_income_sources(order->planet, previous_owner, order->owner);
        data.owner = order->owner;
        if (control) for (auto& row : control->planets) if (row.planet == order->planet) {
            row.ground_layout.clear(); dirty[static_cast<std::size_t>(StateSection::control)] = true;
            invalidate_observer_projection(); break;
        }
        if (auto refreshed = refresh_planet_technology_price(order->planet, true); !refreshed) return stop(refreshed.error());
        transfer_planet_spies(order->planet, previous_owner, data.owner);
        invalidate_income_inputs();
        reconcile_income_source_order();
        relocate_actor(order->planet, data.owner, order->planet, 0);
        population_stale = true;
        refresh_credit_caps();
        dirty[static_cast<std::size_t>(StateSection::planets)] = true;
        event.kind = GalacticEventKind::planet_owner_changed;
        events.push_back(event);
        announce_owner_change(events.back());
        if (movement_inputs) if (auto tested = recheck_movement_orbit(order->planet, tick, events); !tested) reject(GalacticRejectReason::unknown_value);
        return;
    }
    if (const auto* order = std::get_if<DebugSetFleetOrbit>(&command.payload)) {
        event.subject = order->fleet;
        event.value = order->planet;
        if (issuer == nullptr || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
        const auto fleet = fleets.find(order->fleet);
        if (fleet == fleets.end()) return reject(GalacticRejectReason::unknown_subject);
        auto& data = registry.get<FleetData>(fleet->second);
        // ADR-020: a seat commands what its player owns; the seat itself never owns anything.
        if (data.owner != issuer->player) return reject(GalacticRejectReason::not_authorized);
        if (!planets.contains(order->planet)) return reject(GalacticRejectReason::unknown_value);
        events.push_back(event);
        if (data.orbit == order->planet) return;
        data.orbit = order->planet;
        relocate_actor(order->fleet, data.owner, data.orbit, data.orbit);
        for (const auto& member : data.members) relocate_actor(member.id, data.owner, data.orbit, order->fleet);
        population_stale = true;
        if (setup.movement) {
            place_fleet_in_orbit(data.motion, registry.get<PlanetData>(planets.at(data.orbit)).position).value();
            std::uint64_t latest = 0;
            for (const auto& [id, handle] : fleets) {
                (void)id; latest = std::max(latest, registry.get<FleetData>(handle).motion.orbit_entry);
            }
            data.motion.orbit_entry = latest + 1;
            dirty[static_cast<std::size_t>(StateSection::movement)] = true;
        }
        dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
        invalidate_observer_projection();
        reconcile_income_source_order();
        event.kind = GalacticEventKind::fleet_orbit_changed;
        events.push_back(event);
        // #9970: the console puts the fleet into the orbit as an arrival; the same orbit test as any arrival queues the battle.
        // A test that cannot run (no movement access row) leaves the move done and says so, like a refused launch continuation.
        if (movement_inputs) if (auto tested = recheck_movement_orbit(order->fleet, tick, events); !tested) reject(GalacticRejectReason::unknown_value);
        return;
    }
    if (std::holds_alternative<SetGroundLayout>(command.payload)) {
        execute_ground_layout(command, tick, events, pending_local_conflict); return;
    }
    if (std::holds_alternative<LandUnits>(command.payload) || std::holds_alternative<LandFleet>(command.payload)) {
        const auto* fleet = std::get_if<LandFleet>(&command.payload);
        const auto planet = fleet ? fleet->planet : std::get<LandUnits>(command.payload).planet;
        if (human_invasion_refused(issuer, planet)) {
            event.subject = fleet ? fleet->fleet : planet;
            return reject(GalacticRejectReason::movement_blocked);
        }
    }
    if (std::holds_alternative<LandUnits>(command.payload)) {
        execute_land_units(command, tick, events, pending_local_conflict); return;
    }
    if (std::holds_alternative<LandFleet>(command.payload)) {
        execute_landing(command, tick, events, pending_local_conflict); return;
    }
    if (std::holds_alternative<LaunchFromSurface>(command.payload)) {
        // WGM-13 (#2880): the seat launch reuses the native launch gates and ordinary fleet admission.
        execute_launch(command, tick, events, pending_local_conflict, true); return;
    }
    if (std::holds_alternative<LaunchFleet>(command.payload)) {
        execute_launch_fleet(command, tick, events, pending_local_conflict); return;
    }
    if (const auto* transfer = std::get_if<TransferSurface>(&command.payload)) {
        execute_launch_fleet({command.key, LaunchFleet{transfer->units, transfer->path, {}, 0}},
            tick, events, pending_local_conflict, true); return;
    }
    if (const auto* order = std::get_if<RecheckOrbit>(&command.payload)) {
        event.subject = order->target;
        if (!issuer || issuer->kind != SeatKind::script || !issuer->active) return reject(GalacticRejectReason::not_authorized);
        if (auto tested = recheck_movement_orbit(order->target, tick, events); !tested)
            return reject(GalacticRejectReason::unknown_subject);
        events.push_back(event); return;
    }
    if (std::holds_alternative<MoveFleet>(command.payload)) {
        execute_movement(command, tick, events, pending_local_conflict);
        if (dirty[static_cast<std::size_t>(StateSection::fleets)]) population_stale = true;
        return;
    }
    if (layer_of(command.payload) == CommandLayer::galactic) {
        if (std::holds_alternative<SellObject>(command.payload)) {
            execute_object_sale(command, tick, events); return;
        }
        if (std::holds_alternative<ProductionCommand>(command.payload)) {
            execute_production(command, tick, events);
            return;
        }
        execute_fleet(command, tick, events, pending_local_conflict);
        return;
    }
    // Tactical-layer commands never reach the galaxy: submit() refuses them.
    reject(GalacticRejectReason::unknown_subject);
}

core::Result<void> GalacticSession::Impl::journal_native_receipt(GalacticSession& world,
    NativeEffectKind kind, PlayerId player, EntityId actor, EntityId target, bool conflict_pending,
    const CommandPayload* command, const NativeFleetReceipt& receipt) {
    if (native_applying) return core::Result<void>::success();
    std::vector<std::uint8_t> payload;
    detail::put_u32(payload, player); detail::put_u64(payload, actor); detail::put_u64(payload, target);
    // Reconstruction can run before the campaign summary owner is restored. Preserve the effective
    // admission gate in the existing journal input, including a summary-only system pause.
    const bool admission_held = conflict_pending || (system_hold && clock.pause_depth && kind != NativeEffectKind::orbit_recheck);
    detail::put_u8(payload, admission_held ? 1 : 0); detail::put_u16(payload, command ? opcode_of(*command) : 0);
    const auto body = command ? encode_payload(*command) : std::vector<std::uint8_t>{};
    detail::put_u32(payload, static_cast<std::uint32_t>(body.size())); detail::put_bytes(payload, body);
    detail::put_u8(payload, receipt.admitted ? 1 : 0); detail::put_u64(payload, receipt.object);
    detail::put_u16(payload, static_cast<std::uint16_t>(receipt.reason));
    return world.append_native_effect(kind, std::move(payload));
}

core::Result<void> GalacticSession::reserve_native_identity_frontier(EntityId expected, EntityId next) {
    return reserve_native_frontiers(expected, next, impl_->next_native_invasion, impl_->next_native_invasion);
}
core::Result<void> GalacticSession::reserve_native_frontiers(EntityId expected, EntityId next,
    std::uint64_t expected_invasion, std::uint64_t next_invasion) {
    return reserve_native_frontiers_inner(expected, next, expected_invasion, next_invasion, false);
}
core::Result<void> GalacticSession::reserve_native_frontiers_rewindable(EntityId expected, EntityId next,
    std::uint64_t expected_invasion, std::uint64_t next_invasion) {
    return reserve_native_frontiers_inner(expected, next, expected_invasion, next_invasion, true);
}
core::Result<void> GalacticSession::reserve_native_frontiers_inner(EntityId expected, EntityId next,
    std::uint64_t expected_invasion, std::uint64_t next_invasion, bool allow_rewind) {
    auto& impl = *impl_;
    // Async AI: one down step (a rewind into the lane range) is allowed, then the counter may only come back up to the
    // value it left, which closes the rewind. The sim never allocates in between (a readmission is one serial call).
    const bool rewind = allow_rewind && next < expected && next && !impl.native_rewound_next && !impl.native_rewound_invasion && next_invasion == expected_invasion;
    const bool restore = impl.native_rewound_next && next == impl.native_rewound_next && next > expected;
    const bool rewind_invasion = allow_rewind && next == expected && next_invasion < expected_invasion && next_invasion
        && !impl.native_rewound_next && !impl.native_rewound_invasion;
    const bool restore_invasion = impl.native_rewound_invasion && next_invasion == impl.native_rewound_invasion
        && next_invasion > expected_invasion;
    if (impl.failed || native_shadow() || expected != impl.next_id || (next < expected && !rewind)
        || next == std::numeric_limits<EntityId>::max() || !expected_invasion
        || expected_invasion != impl.next_native_invasion || (next_invasion < expected_invasion && !rewind_invasion)
        || next_invasion == std::numeric_limits<std::uint64_t>::max()
        || (impl.native_rewound_next && !restore && next > impl.native_rewound_next)
        || (impl.native_rewound_invasion && !restore_invasion && next_invasion > impl.native_rewound_invasion))
        return fail<void>(diagnostic_codes::invalid_setup, "native identity reservation requires its current ordered frontiers");
    // A readmitted span that ends exactly at the value the counter was rewound from closes the rewind without moving it;
    // the no-op reservation is journaled all the same so a replay clears the flag at the same point.
    const bool closes_rewind = impl.native_rewound_next && next == impl.native_rewound_next && next == expected;
    const bool closes_rewind_invasion = impl.native_rewound_invasion && next_invasion == impl.native_rewound_invasion
        && next_invasion == expected_invasion;
    if (next == expected && next_invasion == expected_invasion && !closes_rewind && !closes_rewind_invasion)
        return core::Result<void>::success();
    std::vector<std::uint8_t> payload;
    detail::put_u64(payload, expected); detail::put_u64(payload, next);
    detail::put_u64(payload, expected_invasion); detail::put_u64(payload, next_invasion);
    if (auto recorded = append_native_effect(NativeEffectKind::identity_reservation, std::move(payload)); !recorded)
        return recorded;
    if (next != expected) impl.dirty[static_cast<std::size_t>(StateSection::session)] = true;
    if (next_invasion != expected_invasion) impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    impl.next_id = next; impl.next_native_invasion = next_invasion;
    if (rewind) impl.native_rewound_next = expected; else if (restore || closes_rewind) impl.native_rewound_next = 0;
    if (rewind_invasion) impl.native_rewound_invasion = expected_invasion;
    else if (restore_invasion || closes_rewind_invasion) impl.native_rewound_invasion = 0;
    return core::Result<void>::success();
}

std::size_t GalacticSession::native_journal_room() const noexcept {
    const auto& impl = *impl_;
    const std::size_t used = impl.native_dropped + impl.native_effects.size() + impl.executed_dropped + impl.executed.size()
        + impl.pending.size() + impl.journal_reserved;
    return used >= impl.journal_bound ? 0 : impl.journal_bound - used;
}
void GalacticSession::reserve_journal_entry() noexcept { ++impl_->journal_reserved; }
void GalacticSession::take_reserved_journal_entry() noexcept { if (impl_->journal_reserved) --impl_->journal_reserved; }
void GalacticSession::drop_reserved_journal_entries() noexcept { impl_->journal_reserved = 0; }
bool GalacticSession::native_journal_can_take(std::size_t entries) const noexcept {
    const auto& impl = *impl_;
    if (entries == 0 || impl.native_applying) return true;
    if (impl.failed || impl.native_replaying || entries > native_journal_room()
        || impl.native_sequence > std::numeric_limits<std::uint64_t>::max() - entries) return false;
    if (!impl.native_effects.empty()) {
        const auto& last = impl.native_effects.back();
        if (impl.completed_tick < last.frontier
            || (impl.completed_tick == last.frontier && NativeEffectPhase::barrier < last.phase)) return false;
    }
    return true;
}
void GalacticSession::set_command_journal_bound(std::uint64_t bound) noexcept {
    impl_->journal_bound = std::min(bound, galactic_max_commands);
}
void GalacticSession::set_live_object_bound(const std::size_t bound) noexcept {
    impl_->live_object_bound = std::min<std::size_t>(bound, galactic_max_objects);
}
std::size_t GalacticSession::live_objects() const noexcept { return impl_->live_object_count; }

core::Result<void> GalacticSession::append_native_effect(NativeEffectKind kind, std::vector<std::uint8_t> payload,
    NativeEffectPhase phase) {
    auto& impl = *impl_;
    if (impl.native_applying) return core::Result<void>::success();
    if (auto* shadow = native_shadow()) return stage_native_effect(*shadow, kind, std::move(payload), phase);
    if (impl.failed || impl.native_replaying || kind < NativeEffectKind::fleet || kind > last_native_effect_kind
        || phase > NativeEffectPhase::world_service || payload.size() > galactic_replay_max_payload
        || impl.native_dropped + impl.native_effects.size() + impl.executed_dropped + impl.executed.size() + impl.pending.size() >= impl.journal_bound
        || impl.native_sequence == std::numeric_limits<std::uint64_t>::max()) {
        impl.failed = true;
        return fail<void>(diagnostic_codes::invalid_command, "native journal requires a live ordered owner and bounded payload");
    }
    if (!impl.native_effects.empty()) {
        const auto& last = impl.native_effects.back();
        if (impl.completed_tick < last.frontier || (impl.completed_tick == last.frontier && phase < last.phase)) {
            impl.failed = true; return fail<void>(diagnostic_codes::command_order, "native journal phase rewound");
        }
    }
    impl.native_effects.push_back({impl.completed_tick, impl.native_sequence++, phase, kind, std::move(payload)});
    impl.note_native_author(impl.native_effects.back().sequence, impl.native_author);
    return core::Result<void>::success();
}
namespace {
NativeAuthor author_in(const std::vector<NativeAuthorRun>& runs, const std::uint64_t sequence) {
    const auto after = std::upper_bound(runs.begin(), runs.end(), sequence, [](const auto value, const auto& run) { return value < run.first; });
    if (after == runs.begin() || sequence - std::prev(after)->first >= std::prev(after)->count) return {};
    return std::prev(after)->by;
}
} // namespace
void GalacticSession::Impl::note_native_author(const std::uint64_t sequence, const NativeAuthor by) {
    if (by.writer == NativeWriter::unknown) return;
    if (!native_authors.empty() && native_authors.back().by == by && native_authors.back().first + native_authors.back().count == sequence)
        ++native_authors.back().count;
    else native_authors.push_back({sequence, 1, by});
}
void GalacticSession::Impl::drop_native_authors(const std::uint64_t from) noexcept {
    while (!native_authors.empty() && native_authors.back().first >= from) native_authors.pop_back();
    if (!native_authors.empty()) native_authors.back().count = std::min(native_authors.back().count, from - native_authors.back().first);
}
NativeAuthor GalacticSession::set_native_author(const NativeAuthor by) noexcept { return std::exchange(impl_->native_author, by); }
NativeAuthor GalacticSession::last_script_service() const noexcept {
    // A step's own script services run after its galactic mode, those of the resident scripts at the frontier where the step began.
    const auto writer = impl_->completed_tick == impl_->repeated_frontier ? NativeWriter::resident : NativeWriter::script;
    const bool same = impl_->script_service.writer == writer && impl_->script_service_frontier == impl_->completed_tick;
    return {writer, same ? impl_->script_service.service : 0};
}
NativeAuthor GalacticSession::next_script_service() const noexcept {
    auto next = last_script_service(); ++next.service;
    return next;
}
NativeAuthor GalacticSession::count_script_service() noexcept {
    impl_->script_service = next_script_service(); impl_->script_service_frontier = impl_->completed_tick;
    ++impl_->repeated_revision; // the next service can find another world
    return impl_->script_service;
}
NativeAuthor GalacticSession::running_author() const noexcept {
    return impl_->native_author.writer == NativeWriter::unknown ? next_script_service() : impl_->native_author;
}
NativeAuthor GalacticSession::native_author(const std::uint64_t sequence) const noexcept { return author_in(impl_->native_authors, sequence); }
std::vector<NativeAuthorRun> GalacticSession::native_authors() const {
    auto runs = impl_->native_authors;
    for (auto& run : runs) run.first -= impl_->native_dropped;
    return runs;
}
void GalacticSession::set_native_effect_replayer(NativeEffectKind kind, NativeEffectReplayer replay) {
    if (replay) impl_->native_replayers[kind] = std::move(replay); else impl_->native_replayers.erase(kind);
}
void GalacticSession::set_script_technology_rule(ScriptTechnologyRule rule) { impl_->script_technology_rule = std::move(rule); }
const GalacticSession::ScriptTechnologyRule& GalacticSession::script_technology_rule() const noexcept { return impl_->script_technology_rule; }
core::Result<void> GalacticSession::stage_native_replay(std::span<const NativeEffect> effects, std::uint64_t final_tick) {
    return stage_native_replay(effects, final_tick, 0);
}
core::Result<void> GalacticSession::stage_native_replay(std::span<const NativeEffect> effects, std::uint64_t final_tick,
    std::uint64_t sequence_base, std::span<const NativeAuthorRun> authors) {
    auto& impl = *impl_;
    // A fresh world adopts a recording window that starts at sequence_base + 1 (#4058); a rebased world takes the
    // window that continues its own journal. Either way the effects arrive numbered from 1 within the window.
    if (impl.failed || !impl.native_effects.empty() || impl.native_replaying
        || (impl.completed_tick && sequence_base != impl.native_dropped))
        return fail<void>(diagnostic_codes::invalid_setup, "native reconstruction requires a fresh or rebased world");
    GalacticReplay probe{impl.setup, final_tick, {}, std::vector<NativeEffect>(effects.begin(), effects.end()),
        std::vector<NativeAuthorRun>(authors.begin(), authors.end())};
    if (auto valid = validate_replay(probe); !valid) return valid;
    for (auto& effect : probe.native_effects) effect.sequence += sequence_base;
    for (auto& run : probe.native_authors) run.first += sequence_base;
    impl.native_replay = std::move(probe.native_effects); impl.native_replay_cursor = 0;
    impl.native_replay_authors = std::move(probe.native_authors);
    impl.repeated_rows.clear(); impl.repeated_passed.clear(); impl.repeated_changes.clear(); ++impl.repeated_revision;
    impl.native_replay_end = final_tick; impl.native_replaying = !impl.native_replay.empty();
    return core::Result<void>::success();
}
bool GalacticSession::replaying_native_effects() const noexcept { return impl_->native_replaying; }
void GalacticSession::mark_repeated_step(const bool repeated) noexcept {
    impl_->repeated_step = repeated; impl_->repeated_frontier = impl_->completed_tick; ++impl_->repeated_revision;
    impl_->script_service = {}; // each step counts its services anew, so that a game goes on as its save does
}
std::uint64_t GalacticSession::repeated_frontier() const noexcept { return impl_->repeated_frontier; }
std::uint64_t GalacticSession::repeated_order() const noexcept { return impl_->repeated_order; }
void GalacticSession::pass_repeated_order(const std::uint64_t sequence) noexcept {
    impl_->repeated_order = sequence; ++impl_->repeated_revision;
}
bool GalacticSession::repeats_recording() const noexcept { return impl_->repeated_step || impl_->native_replaying; }
std::span<const NativeEffect> GalacticSession::pending_step_effects() const noexcept {
    const auto& impl = *impl_;
    if (!impl.native_replaying) return {};
    const auto rest = std::span<const NativeEffect>(impl.native_replay).subspan(impl.native_replay_cursor);
    const auto end = std::find_if(rest.begin(), rest.end(), [&](const NativeEffect& effect) {
        return effect.frontier > impl.completed_tick + 1
            || (effect.frontier == impl.completed_tick + 1 && effect.phase != NativeEffectPhase::barrier);
    });
    return {rest.begin(), end};
}
std::span<const NativeEffect> GalacticSession::repeated_native_effects() const noexcept {
    const auto& impl = *impl_;
    if (!impl.native_replaying || !impl.native_applying || impl.native_replay_cursor >= impl.native_replay.size()) return {};
    const auto rest = std::span<const NativeEffect>(impl.native_replay).subspan(impl.native_replay_cursor);
    if (rest.front().frontier != impl.completed_tick || rest.front().phase != NativeEffectPhase::barrier) return {};
    return rest;
}
void GalacticSession::note_story_notice() noexcept { ++impl_->noted_story_notices; }
std::uint64_t GalacticSession::noted_story_notices() const noexcept { return impl_->noted_story_notices; }
std::span<const NativeEffect> GalacticSession::native_effects() const noexcept { return impl_->native_effects; }
void GalacticSession::rebase_history() noexcept {
    auto& impl = *impl_;
    // Every executed command ran before the boundary, and the applied journal is in the saved window (#4058).
    impl.executed_dropped += impl.executed.size(); impl.executed.clear();
    impl.native_dropped += impl.native_effects.size(); impl.native_effects.clear();
    impl.native_authors.clear();
}
std::uint64_t GalacticSession::executed_dropped() const noexcept { return impl_->executed_dropped; }
std::uint64_t GalacticSession::native_dropped() const noexcept { return impl_->native_dropped; }
core::Result<void> GalacticSession::finish_native_replay() {
    auto& impl = *impl_;
    if (impl.native_replay_cursor != impl.native_replay.size())
        return fail<void>(diagnostic_codes::invalid_setup, "native reconstruction left unapplied effects");
    impl.native_replaying = false; impl.native_replay.clear(); impl.native_replay_cursor = 0;
    impl.native_replay_authors.clear();
    return core::Result<void>::success();
}
core::Result<std::vector<std::uint8_t>> GalacticSession::consume_native_effect(NativeEffectKind kind) {
    using Result = core::Result<std::vector<std::uint8_t>>;
    auto& impl = *impl_;
    if (!impl.native_replaying || impl.native_replay_cursor >= impl.native_replay.size())
        return fail<std::vector<std::uint8_t>>(diagnostic_codes::invalid_setup, "native notice has no recorded outcome");
    const auto& effect = impl.native_replay[impl.native_replay_cursor];
    if (effect.frontier != impl.completed_tick || effect.phase != NativeEffectPhase::world_service || effect.kind != kind)
        return fail<std::vector<std::uint8_t>>(diagnostic_codes::invalid_setup, "native notice differs from its recorded owner order");
    impl.native_effects.push_back(effect); impl.native_sequence = effect.sequence + 1; ++impl.native_replay_cursor;
    impl.note_native_author(effect.sequence, author_in(impl.native_replay_authors, effect.sequence));
    return Result::success(effect.payload);
}
namespace {
// The entries that a script or the story can have written after a script read the world. The AI's other kinds all come before the scripts.
bool read_by_scripts(const NativeEffectKind kind) {
    using Kind = NativeEffectKind;
    switch (kind) {
    case Kind::magic: case Kind::cash: case Kind::object_despawn: case Kind::launch: case Kind::fleet: case Kind::orbit_recheck:
    case Kind::story_ai_usage: case Kind::player_stance: case Kind::script_deploy: case Kind::ability_lifecycle: case Kind::technology:
    case Kind::production_lock: case Kind::story_reward: case Kind::story_changes: return true;
    default: return false;
    }
}
} // namespace
core::Result<void> GalacticSession::replay_native_barrier(const PartitionExecutor& executor) {
    return replay_barrier_with_history(executor, 0, 0);
}
core::Result<void> GalacticSession::replay_barrier_with_history(const PartitionExecutor& executor,
    const std::uint64_t history_after_sequence, const std::uint64_t history_tick) {
    auto& impl = *impl_;
    if (!impl.native_replaying) return core::Result<void>::success();
    while (impl.native_replay_cursor < impl.native_replay.size()) {
        const auto& effect = impl.native_replay[impl.native_replay_cursor];
        if (effect.frontier > impl.completed_tick || (effect.frontier == impl.completed_tick && effect.phase != NativeEffectPhase::barrier)) break;
        if (effect.frontier != impl.completed_tick || effect.phase != NativeEffectPhase::barrier)
            return fail<void>(diagnostic_codes::invalid_setup, "native reconstruction missed its recorded phase");
        const auto handler = impl.native_replayers.find(effect.kind);
        if (effect.kind != NativeEffectKind::identity_reservation && handler == impl.native_replayers.end())
            return fail<void>(diagnostic_codes::invalid_setup, "native effect requires its typed reconstruction owner");
        struct Applying {
            bool& flag;
            explicit Applying(bool& value) : flag(value) { flag = true; }
            ~Applying() { flag = false; }
        } applying(impl.native_applying);
        auto before = impl.repeated_rows_before(effect); // #12995
        const auto world_before = impl.repeated_step && read_by_scripts(effect.kind) ? snapshot() : nullptr; // #13295
        Impl::RepeatedChange change; change.sequence = effect.sequence;
        change.carried_before = !impl.carried_conflicts.empty();
        change.next_id = impl.next_id; change.live_objects = impl.live_object_count; change.planet_access = impl.planet_access;
        auto applied = [&]() -> core::Result<void> {
            if (effect.kind != NativeEffectKind::identity_reservation) return handler->second(*this, effect, executor);
            if (effect.payload.size() != 32)
                return fail<void>(diagnostic_codes::invalid_setup, "native identity reservation payload is invalid");
            const auto read = [&](std::size_t offset) {
                std::uint64_t value{};
                for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t{effect.payload[offset + i]} << (i * 8);
                return value;
            };
            // A rewind into ids already in use cannot come from a live run: refuse the replay instead of reusing them.
            if (read(8) < read(0) && native_lane_identity_in_use(read(8)))
                return fail<void>(diagnostic_codes::invalid_setup, "native identity rewind reaches an identity in use");
            if (read(24) < read(16) && impl.native_invasions.contains(read(24)))
                return fail<void>(diagnostic_codes::invalid_setup, "native invasion rewind reaches a handle in use");
            return reserve_native_frontiers_rewindable(read(0), read(8), read(16), read(24));
        }();
        if (!applied) { impl.failed = true; return applied; }
        impl.keep_repeated_rows(effect.sequence, std::move(before));
        if (world_before) impl.keep_repeated_change(std::move(change), *world_before, *snapshot());
        impl.native_effects.push_back(effect); impl.native_sequence = effect.sequence + 1; ++impl.native_replay_cursor;
        impl.note_native_author(effect.sequence, author_in(impl.native_replay_authors, effect.sequence));
        if (effect.sequence == history_after_sequence) {
            if (auto recorded = service_admitted_history(history_tick, executor); !recorded) return recorded;
            if (impl.dirty[static_cast<std::size_t>(StateSection::history)]) impl.refresh_snapshot();
        }
    }
    if (impl.completed_tick >= impl.native_replay_end && impl.native_replay_cursor == impl.native_replay.size())
        return finish_native_replay();
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::submit(const GameCommand& command) {
    if (std::holds_alternative<PostLoadFixup>(command.payload) || std::holds_alternative<SeatAdmit>(command.payload))
        return fail<void>(diagnostic_codes::invalid_command, "load fixups are internal restore commands");
    const auto context = command_context(command);
    const auto& key = command.key;
    if (impl_->seat(key.seat) == nullptr) return fail<void>(diagnostic_codes::unknown_issuer, context + ": no such seat");
    const auto layer = layer_of(command.payload);
    if (layer == CommandLayer::tactical) {
        return fail<void>(diagnostic_codes::invalid_command, context + ": a tactical command goes to its battle, not the galaxy");
    }
    const auto opcode = opcode_of(command.payload);
    if (decode_payload(layer, opcode, encode_payload(command.payload)) != std::optional(command.payload)) {
        return fail<void>(diagnostic_codes::invalid_command, context + ": malformed payload");
    }
    const bool debug = layer == CommandLayer::session
        && (opcode == session_opcodes::debug_set_planet_owner || opcode == session_opcodes::debug_set_fleet_orbit);
    if (debug && !impl_->setup.debug_commands) {
        return fail<void>(diagnostic_codes::invalid_command, context + ": debug commands are off in this session");
    }
    if (const auto* console = std::get_if<DebugConsoleCommand>(&command.payload)) {
        if (const auto problem = debug_console_admission_problem(impl_->setup, console->verb, console->version, console->args.size());
            !problem.empty())
            return fail<void>(diagnostic_codes::invalid_command, context + ": " + std::string(problem));
    }
    if (key.tick >= galactic_max_ticks) {
        return fail<void>(diagnostic_codes::resource_limit, context + ": tick exceeds the galactic tick limit");
    }
    if (key.tick < impl_->completed_tick) {
        return fail<void>(diagnostic_codes::late_command, context + ": tick " + std::to_string(key.tick)
                + " has already executed; the next tick to execute is " + std::to_string(impl_->completed_tick));
    }
    const std::pair order{key.tick, key.sequence};
    const auto previous = impl_->last_submitted.find(key.seat);
    if (previous != impl_->last_submitted.end() && !(previous->second < order)) {
        return fail<void>(diagnostic_codes::command_order, context + ": does not follow the seat's previous command (tick "
                + std::to_string(previous->second.first) + ", sequence " + std::to_string(previous->second.second) + ")");
    }
    if (impl_->executed_dropped + impl_->executed.size() + impl_->pending.size() >= galactic_max_commands) {
        return fail<void>(diagnostic_codes::resource_limit, context + ": session command count limit reached");
    }
    impl_->pending.emplace(key, command);
    impl_->last_submitted.insert_or_assign(key.seat, order);
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::service_tick_control(GalacticSession& session, const PartitionExecutor& executor,
    const std::uint64_t executing, std::vector<GalacticEvent>& events, GalacticTick& tick) {
    auto& impl = *this;
    // GFD-02/05: committed ownership listeners and immediate credit-cap clamp
    // precede fiscal; its consumer must gather fresh post-control inputs.
    // GFD-01 / GFS-U01 retain arrival-to-control admission as a scheduling seam.
    if (auto completed = impl.service_corruption(executor, executing, events); !completed) {
        impl.failed = true; return core::Result<void>::failure(completed.error());
    }
    if (auto controlled = impl.service_control(executor, executing, events, tick.work); !controlled) {
        impl.failed = true;
        return core::Result<void>::failure(controlled.error());
    }
    if (auto access = session.refresh_movement_access(executor); !access) {
        impl.failed = true; return core::Result<void>::failure(access.error());
    }
    if (impl.control_handler.ordinary && !impl.control_effects.empty()) {
        const auto current_planets = impl.sorted_planets();
        auto applied = impl.control_handler.ordinary(impl.control_effects, current_planets);
        if (!applied) { impl.failed = true; return core::Result<void>::failure(applied.error()); }
    }
    // WGM-75/76: conquest listeners see the committed owner and clamped
    // caps before the first-capture windfall. History was recorded by control.
    if (impl.economy) for (const auto& effect : impl.control_effects) {
        if (!effect.first_capture) continue;
        auto& accounts = impl.economy->players;
        const auto account = std::lower_bound(accounts.begin(), accounts.end(), effect.new_owner,
            [](const auto& row, PlayerId player) { return row.player < player; });
        if (account == accounts.end() || account->player != effect.new_owner) continue;
        auto balance = adjusted_credits(account->credits, effect.capture_reward, impl.credit_multiplier(effect.new_owner), account->credit_cap);
        if (!balance) { impl.failed = true; return core::Result<void>::failure(balance.error()); }
        auto delta = math::subtract(balance.value(), account->credits);
        if (!delta) { impl.failed = true; return core::Result<void>::failure(delta.error()); }
        if (impl.credit_notification_handler) {
            auto notified = impl.credit_notification_handler({CreditNotification::Kind::windfall,
                effect.new_owner, balance.value(), delta.value(), {}});
            if (!notified) { impl.failed = true; return core::Result<void>::failure(notified.error()); }
        }
        account->credits = balance.value();
        impl.dirty[static_cast<std::size_t>(StateSection::players)] = true;
        session.note_capture_reward(effect, events.size());
        if (auto tested = impl.test_credit_condition(effect.new_owner, executing, events); !tested) {
            impl.failed = true; return core::Result<void>::failure(tested.error());
        }
    }
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::service_tick_objects(GalacticSession& session, const PartitionExecutor& executor,
    const std::uint64_t executing, std::vector<GalacticEvent>& events, GalacticTick& tick,
    const bool pending_local_conflict) {
    auto& impl = *this;
    tick.work.serviced = true;
    // galactic-gather: every object's state copied into its ascending-ID slot, the immutable
    // input of the per-object phases that follow it (galactic architecture, section 10).
    std::optional<gc_profile::Scope> stage_scope(std::in_place, gc_profile::Phase::tick_gather);
    const auto objects = impl.sorted_objects();
    std::vector<GatheredObject> gathered(objects.size());
    const auto partitions = objects.size() < gather_single_partition_below ? std::size_t{1} : tick_partition_count;
    const auto phase = executor.execute_phase("galactic-gather", partitions, [&](const std::size_t partition) {
        const auto range = partitions == 1 ? PartitionRange{0, objects.size()} : partition_range(partition, objects.size());
        for (auto index = range.begin; index < range.end; ++index) {
            gathered[index] = impl.gather(objects[index].first, objects[index].second);
        }
    });
    if (!phase) {
        impl.failed = true;
        return fail<void>(diagnostic_codes::worker_failure, "galactic-gather failed: " + phase.error().message);
    }
    tick.work.gathered_objects = gathered.size();
    stage_scope.emplace(gc_profile::Phase::tick_movement);
    // WGM-89: movement object service precedes fiscal processing.
    if (auto access = session.refresh_movement_access(executor); !access) {
        impl.failed = true; return core::Result<void>::failure(access.error());
    }
    if (auto moved = impl.service_movement(gathered, executor, executing, events); !moved) {
        impl.failed = true;
        return core::Result<void>::failure(moved.error());
    }
    if (impl.dirty[static_cast<std::size_t>(StateSection::fleets)]) impl.population_stale = true;
    stage_scope.emplace(gc_profile::Phase::tick_control);

    if (auto result = impl.service_tick_control(session, executor, executing, events, tick); !result)
        return core::Result<void>::failure(result.error());
    // GFD-03/08: command purchases precede collection; production placement
    // commits before fresh fiscal reads. GFD-04 keeps all reads before timer advance.
    // GFS-19/GFC-09: object ability service precedes fiscal.
    // income_production_turn_order: gambling sample before production is
    // placed in the GFS-19 ability turn; RNG/source lifecycle remains GFS-U05.
    // Its order against production completion is unqualified.
    stage_scope.emplace(gc_profile::Phase::tick_income);
    if (auto serviced = impl.service_income(executor, executing, events); !serviced) {
        impl.failed = true;
        return fail<void>(diagnostic_codes::worker_failure, serviced.error().message);
    }
    stage_scope.emplace(gc_profile::Phase::tick_production);
    if (auto serviced = impl.service_production(executor, executing, events, pending_local_conflict); !serviced) {
        impl.failed = true;
        return core::Result<void>::failure(serviced.error());
    }
    tick.work.production_producers = impl.production_producers;
    tick.work.production_entries = impl.production_entries;
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::service_tick_fiscal(const PartitionExecutor& executor, const std::uint64_t executing,
    std::vector<GalacticEvent>& events, GalacticTick& tick, const std::uint32_t duration) {
    auto& impl = *this;
    // This ordered reduction consumes stable planet/player order, independent of
    // executor partitions. Only diagnostics are deduplicated; values are pure state.
    const auto degraded = [&](std::string_view code, PlayerId player, const core::Diagnostic& error, math::Fixed effective) {
        core::LoadNote note; note.code = code; note.object = std::to_string(player);
        note.tag = "Fiscal_Income"; note.phase = core::LoadPhase::runtime;
        note.action = core::LoadAction::runtime_degraded;
        note.diagnostic_code = error.code; note.message = error.message;
        note.effective_value = std::to_string(effective.raw());
        core::LoadNoteBuffer buffer; buffer.runtime(std::move(note)); impl.merge_load_notes(buffer);
    };

    auto& tick_clock = impl.clock;
    gc_profile::Scope fiscal_scope(gc_profile::Phase::tick_fiscal);
    if (impl.setup.fiscal) {
        const auto& fiscal = *impl.setup.fiscal;
        // GFD-02/05/08: current owners and sources after political/production commits.
        const auto income_planets = impl.sorted_planets();
        auto contributions = impl.income_contributions(executor);
        if (!contributions) {
            impl.failed = true;
            return fail<void>(diagnostic_codes::worker_failure, contributions.error().message);
        }
        // WGEP-177: the payment is one actual calculation of every earning planet.
        for (std::size_t i = 0; i < income_planets.size(); ++i) {
            const auto& row = contributions.value()[i];
            if (row.blocked) continue;
            const auto owner = std::lower_bound(fiscal.players.begin(), fiscal.players.end(), income_planets[i].owner,
                [](const auto& value, auto id) { return value.player < id; });
            if (owner == fiscal.players.end() || owner->player != income_planets[i].owner || !owner->earns_planet_income) continue;
            impl.refresh_income_modifiers(income_planets[i].id, row);
        }
        // WGEP-75: only actual fiscal evaluation commits the retained source.
        if (impl.control && fiscal.contributions) for (std::size_t i = 0; i < income_planets.size(); ++i) {
            // WGEP-05: a blocked collection returns before the refresh, so the retained source stays.
            if (contributions.value()[i].blocked) continue;
            const auto owner = std::lower_bound(fiscal.players.begin(), fiscal.players.end(), income_planets[i].owner,
                [](const auto& row, auto id) { return row.player < id; });
            if (owner == fiscal.players.end() || owner->player != income_planets[i].owner || !owner->earns_planet_income) continue;
            auto& source = impl.control->state[i].political_income;
            if (source == contributions.value()[i].political) continue;
            source = contributions.value()[i].political;
            impl.dirty[static_cast<std::size_t>(StateSection::control)] = true;
            ++impl.income_control_generation;
        }
        std::vector<math::Fixed> totals(fiscal.players.size());
        // Ordered owner reduction of the partitioned per-planet result.
        if (impl.economy_corruption) {
            std::vector<math::Fixed> values;
            for (const auto& row : contributions.value()) values.push_back(row.total);
            auto paid = corruption_payments(*impl.economy_corruption, income_planets, fiscal.players,
                values, tick_clock.galactic_frame, executor, true);
            if (!paid) { impl.failed = true; return core::Result<void>::failure(paid.error()); }
            totals = std::move(paid).value();
            impl.dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        } else for (std::size_t i = 0; i < income_planets.size(); ++i) {
            const auto player = std::lower_bound(fiscal.players.begin(), fiscal.players.end(), income_planets[i].owner,
                [](const auto& row, PlayerId id) { return row.player < id; });
            if (player == fiscal.players.end() || player->player != income_planets[i].owner || !player->earns_planet_income) continue;
            const auto index = static_cast<std::size_t>(player - fiscal.players.begin());
            auto sum = math::add(totals[index], contributions.value()[i].total);
            if (!sum) {
                const auto saturated = math::Fixed::from_raw(contributions.value()[i].total.raw() < 0
                    ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max());
                degraded("EAWR-LOAD-1110", player->player, sum.error(), saturated);
                totals[index] = saturated;
            } else totals[index] = sum.value();
        }
        // WGEP-03/15/16: one nonzero aggregate per player, no maintenance/tax
        // debit. WGEP-112/WGA-13..15: commit the account first, then
        // deliver gross income independently of multiplier and cap.
        auto& ledger = *impl.economy;
        for (std::size_t i = 0; i < totals.size(); ++i) {
            // WGEP-112/WGA-14: zero aggregate skips account addition
            // and the AI callback, including its goal-time decrement.
            if (totals[i].raw() == 0) continue;
            const auto multiplier = impl.credit_multiplier(ledger.players[i].player);
            auto result = adjusted_credits(ledger.players[i].credits, totals[i], multiplier, ledger.players[i].credit_cap);
            if (!result) {
                // Saturate each failed arithmetic consumer before the normal account clamp.
                auto delta = totals[i];
                if (delta.raw() > 0 && !math::try_multiply(delta, multiplier, delta))
                    delta = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
                math::Fixed total{};
                if (!math::try_add(ledger.players[i].credits, delta, total))
                    total = math::Fixed::from_raw(delta.raw() < 0 ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max());
                const auto effective = std::clamp(total, math::Fixed{}, ledger.players[i].credit_cap);
                degraded("EAWR-LOAD-1111", ledger.players[i].player, result.error(), effective);
                result = core::Result<math::Fixed>::success(effective);
            }
            if (ledger.players[i].credits != result.value()) {
                ledger.players[i].credits = result.value();
                impl.dirty[static_cast<std::size_t>(StateSection::players)] = true;
            }
            if (impl.credit_notification_handler) {
                const auto seconds = math::Fixed::from_ratio(duration, 30);
                if (!seconds) {
                    impl.failed = true; return core::Result<void>::failure(seconds.error());
                }
                auto notified = impl.credit_notification_handler({CreditNotification::Kind::fiscal,
                    ledger.players[i].player, result.value(), totals[i], seconds.value()});
                if (!notified) {
                    impl.failed = true; return core::Result<void>::failure(notified.error());
                }
            }
            // WGEP-16: each player's account callback precedes cycle increment.
            if (totals[i].raw() != 0) {
                if (auto v = impl.test_credit_condition(ledger.players[i].player, executing, events); !v) {
                    impl.failed = true; return core::Result<void>::failure(v.error());
                }
            }
        }
    }
    if (impl.economy_corruption) {
        auto rolled = reroll_planet_income(*impl.economy_corruption, impl.setup.seed);
        if (!rolled) { impl.failed = true; return core::Result<void>::failure(rolled.error()); }
        impl.income_forecast_cache.reset();
        impl.dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
    }
    tick_clock.fiscal_start = tick_clock.fiscal_end;
    tick_clock.fiscal_end += duration;
    ++tick_clock.fiscal_cycle;
    ++tick.work.fiscal_cycles;
    events.push_back({executing, GalacticEventKind::fiscal_cycle_completed, {0}, invalid_entity_id, 0,
        tick_clock.fiscal_cycle, GalacticRejectReason::none});
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::service_tick_clock(const PartitionExecutor& executor, const std::uint64_t executing,
    std::vector<GalacticEvent>& events, GalacticTick& tick, const bool frame_admitted,
    const bool step_timer) {
    auto& impl = *this;
    auto& tick_clock = impl.clock;
    // Legacy clock-only streams keep their frame convention. Configured fiscal
    // reads current mode time (WGEP-59/GFD-04). The conflict-aware mode manager
    // advances the active timer at its final outer tail (GFD-26/GFSC-18).
    if (step_timer && !impl.setup.fiscal && !impl.victory) ++tick_clock.galactic_frame;
    // WGM-03, WGEP-01: one `if`, not a catch-up loop: at most one fiscal cycle per service. The
    // payment (WGEP-03..17) hooks in here with the fiscal ledger.
    const auto duration = impl.setup.rules.fiscal_cycle_frames;
    if (duration != 0 && tick_clock.galactic_frame >= tick_clock.fiscal_end) {
        if (auto result = impl.service_tick_fiscal(executor, executing, events, tick, duration); !result)
            return core::Result<void>::failure(result.error());
    }
    // WGM-04: after fiscal work, the periodic checks on every frame divisible by 30 (leader-death
    // victory and destroyed-planet notices hook in here with their tickets).
    if (frame_admitted && tick_clock.galactic_frame % periodic_check_frames == 0) ++tick.work.periodic_checks;
    if (impl.victory) {
        gc_profile::Scope victory_scope(gc_profile::Phase::tick_victory);
        // WGM-03/04: fiscal and leader callbacks are distinct admissions.
        if (tick.work.fiscal_cycles) {
            const std::array kinds{VictoryKind::cycles};
            if (auto v = impl.test_conditions(executor, kinds, executing, events); !v) {
                impl.failed = true; return core::Result<void>::failure(v.error());
            }
        }
        if (frame_admitted && tick_clock.galactic_frame % periodic_check_frames == 0) {
            // WGS-171: this producer requests only kill-enemy-leader.
            const std::array kinds{VictoryKind::kill_leader};
            if (auto v = impl.test_conditions(executor, kinds, executing, events); !v) {
                impl.failed = true; return core::Result<void>::failure(v.error());
            }
        }
        // GFS-15/GFD-04: countdown after fiscal, before active-mode timer advance.
        if (!impl.victory_tail_deferred) impl.service_victory_tail(executing, events);
    }
    if ((impl.setup.fiscal || impl.victory) && step_timer && !impl.victory_tail_deferred) ++tick_clock.galactic_frame;
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::commit_tick_commands(const PartitionExecutor& executor, const std::uint64_t executing,
    std::vector<GalacticEvent>& events, const bool pending_local_conflict) {
    auto& impl = *this;
    std::optional<gc_profile::Scope> commands_scope(std::in_place, gc_profile::Phase::tick_commands);
    while (!impl.pending.empty() && impl.pending.begin()->first.tick == executing) {
        auto command = std::move(impl.pending.begin()->second);
        impl.pending.erase(impl.pending.begin());
        // GFS-01: admission reads state left by earlier synchronized commands.
        if (auto refreshed = impl.refresh_population(executor); !refreshed) {
            impl.failed = true; return core::Result<void>::failure(refreshed.error());
        }
        impl.execute(command, executing, events, pending_local_conflict);
        if (impl.failed) {
            // #13514: the step names the order and what stopped it.
            auto cause = impl.failure_cause ? *impl.failure_cause
                : detail::diagnostic(diagnostic_codes::resource_limit, "no cause was recorded");
            cause.message = "order " + std::to_string(command.key.sequence) + " of seat " + std::to_string(command.key.seat.value)
                + " could not be carried out: " + cause.message;
            return core::Result<void>::failure(std::move(cause));
        }
        impl.executed.push_back(std::move(command));
    }

    commands_scope.reset();
    return core::Result<void>::success();
}

void GalacticSession::set_prebattle_autosave_window(const bool open) noexcept { impl_->prebattle_autosave_window = open; }
void GalacticSession::set_system_hold(const bool held) noexcept { impl_->system_hold = held; }

core::Result<GalacticTick> GalacticSession::step(const PartitionExecutor& executor,
    const bool pending_local_conflict) {
    auto& impl = *impl_;
    if (impl.completed_tick >= galactic_max_ticks) {
        return fail<GalacticTick>(diagnostic_codes::simulation_complete, "the galaxy reached its tick limit");
    }
    if (impl.failed) {
        return fail<GalacticTick>(diagnostic_codes::worker_failure, "an earlier phase failed; the session cannot continue");
    }
    if (native_barrier()) {
        return fail<GalacticTick>(diagnostic_codes::invalid_command, "galactic service requires a completed native action barrier");
    }
    if (auto replayed = replay_native_barrier(executor); !replayed) {
        impl.failed = true; return core::Result<GalacticTick>::failure(replayed.error());
    }
    // #8524: a step that fails after its lean conflict-tail publication leaves the full snapshot, not the lean one.
    struct LeanTail {
        Impl& owner; bool armed{};
        ~LeanTail() { if (armed) try { owner.snapshot = owner.make_snapshot(owner.current_snapshot_events()); } catch (...) {} }
    } lean_tail{impl};
    GalacticTick tick;
    const auto projection_records_before = impl.observer_projection_records;
    const auto income_sources_before = impl.income_sources_gathered;
    const auto income_modifiers_before = impl.income_modifier_rebuilds;
    const auto offer_rebuilds_before = impl.production_offer_rebuilds;
    impl.population_objects = 0; impl.population_producers = 0;
    impl.control_effects.clear();

    // Commands of this tick, canonical order, serial commit.
    const auto executing = impl.completed_tick;
    std::vector<CarriedConflict> carried;
    if (!pending_local_conflict) carried = std::exchange(impl.carried_conflicts, {});
    if (!carried.empty()) {
        if (auto refreshed = refresh_movement_access(executor); !refreshed) {
            impl.failed = true; return core::Result<GalacticTick>::failure(refreshed.error());
        }
    }
    std::vector<GalacticEvent> events = impl.carried_conflict_events(carried, executing);
    auto carried_events = static_cast<std::ptrdiff_t>(events.size());
    auto committed = impl.commit_tick_commands(executor, executing, events, pending_local_conflict);
    impl.prebattle_autosave_window = false; // one step only: session controls during a child never see it
    if (!committed) return core::Result<GalacticTick>::failure(committed.error());
    // While a battle is pending, keep the command event and the waiting request at the same
    // planet. The conflict tail can ignore new events as a battle opens.
    const auto after_commands = events.size();
    // GFS-02: scoring is an outer service after admitted commands, before the active mode.
    if (impl.pre_mode_service) {
        bool published = false;
        const auto publish = [&] {
            if (!published) { impl.snapshot = impl.make_snapshot(events, &executor, {}, false); published = true; }
        };
        if (auto result = impl.pre_mode_service(executor, publish); !result) {
            impl.failed = true;
            return core::Result<GalacticTick>::failure(result.error());
        }
        if (published) events.assign(impl.snapshot->events().begin(), impl.snapshot->events().end());
        // #11580: a resident script's orbit test carries its conflict like one after the step, but this step's conflict tail is still to
        // come. The conflict has one event, of the kind a replay raises for it, and not a second one in the next step. A pending battle
        // holds it as it holds any carried conflict.
        if (!impl.carried_conflicts.empty()) {
            const auto at_one_of = [](const std::vector<CarriedConflict>& rows, const std::uint64_t planet) {
                return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == planet; });
            };
            if (!pending_local_conflict)
                for (const auto& row : std::exchange(impl.carried_conflicts, {}))
                    if (!at_one_of(carried, row.planet)) carried.push_back(row);
            const auto& held = pending_local_conflict ? impl.carried_conflicts : carried;
            const auto first = pending_local_conflict ? static_cast<std::ptrdiff_t>(after_commands) : 0;
            events.erase(std::remove_if(events.begin() + first, events.end(), [&](const GalacticEvent& event) {
                return event.kind == GalacticEventKind::movement_conflict && at_one_of(held, event.value);
            }), events.end());
            const auto raised = impl.carried_conflict_events(carried, executing);
            events.insert(events.begin(), raised.begin(), raised.end());
            carried_events = static_cast<std::ptrdiff_t>(raised.size());
        }
    }
    // GFD-23 / GFSC-13: discovery reads prior committed presence before movement.
    // WGUI-01: paused passes reset orbit counters; allied/corruption reveal still qualifies.
    if (auto result = gc_profile::timed(gc_profile::Phase::tick_discovery, [&] { return impl.service_discovery(executor, executing, events); }); !result) {
        impl.failed = true; return core::Result<GalacticTick>::failure(result.error());
    }
    tick.work.discovery_records = impl.discovery_records;
    tick.work.discovery_targets = impl.discovery_targets;

    // A paused galaxy runs no service: no phase, no frame, no fiscal or periodic check (WGM-05/06).
    const bool frame_admitted = impl.clock.pause_depth == 0;
    const auto history_tick = impl.clock.galactic_frame;
    if (frame_admitted) {
        if (auto result = impl.service_tick_objects(*this, executor, executing, events, tick, pending_local_conflict); !result)
            return core::Result<GalacticTick>::failure(result.error());
    }
    // WGM-89: shared-object conflict tail follows movement/control and precedes fiscal.
    // It also progresses paused pending/auto-resolve states; no ordinary object service
    // is admitted by that progression (WGT-02, WGM-47).
    if (impl.conflict_tail) {
        gc_profile::Scope tail_scope(gc_profile::Phase::tick_conflict_tail);
        const auto forecast_before = impl.income_forecast_rebuilds;
        if (!carried.empty()) { // this step may have moved, merged or destroyed the fleets the carried events name
            // Paused steps skip the normal access refresh. Commands can still change presence.
            if (auto refreshed = refresh_movement_access(executor); !refreshed) {
                impl.failed = true; return core::Result<GalacticTick>::failure(refreshed.error());
            }
            const auto settled = impl.carried_conflict_events(carried, executing);
            events.erase(events.begin(), events.begin() + carried_events);
            events.insert(events.begin(), settled.begin(), settled.end());
        }
        // A later order or revolt can invalidate even this tick's requests. Keep the
        // original fleet identity: a repeated drop creates its own replacement request.
        std::erase_if(events, [&](const GalacticEvent& event) {
            if (event.kind != GalacticEventKind::movement_conflict && event.kind != GalacticEventKind::land_conflict_requested)
                return false;
            if (!impl.planets.contains(event.value)) return false; // admission diagnoses an unknown planet
            const auto found = impl.fleets.find(event.subject);
            if (found == impl.fleets.end()) return true;
            const auto& fleet = impl.registry.get<FleetData>(found->second);
            return fleet.orbit != event.value || fleet.motion.transit;
        });
        // The end of the step publishes the presented projections (#8524); the tail reads only the sim-facing sections.
        impl.snapshot = impl.make_snapshot(events, &executor, {}, false);
        lean_tail.armed = true;
        tick.work.income_forecast_rebuilds = impl.income_forecast_rebuilds - forecast_before;
        tick.work.income_sources_gathered = impl.income_sources_gathered - income_sources_before;
        tick.work.income_modifier_rebuilds = impl.income_modifier_rebuilds - income_modifiers_before;
        auto serviced = impl.conflict_tail(*this);
        if (!serviced) { impl.failed = true; return core::Result<GalacticTick>::failure(serviced.error()); }
        events.assign(impl.snapshot->events().begin(), impl.snapshot->events().end());
    }
    // GFS-A18/GFD-A13/WGA-379: object service, including the conflict tail,
    // completes before timeline reduction and later fiscal/AI readers. The
    // separate presentation/collision/movement-support phases remain seams.
    // Mode pause does not gate an admitted shared-mode invocation.
    if (impl.timeline_service) {
        auto updated = impl.timeline_service(impl.economy);
        if (!updated) { impl.failed = true; return core::Result<GalacticTick>::failure(updated.error()); }
    }
    // A tail without the outer timer keeps the tail-free frame convention (admitted frames only).
    const bool step_timer = frame_admitted && !(impl.conflict_tail && impl.conflict_tail_outer_timer);
    if (frame_admitted || impl.conflict_tail) {
        if (auto result = impl.service_tick_clock(executor, executing, events, tick, frame_admitted, step_timer); !result)
            return core::Result<GalacticTick>::failure(result.error());
    }

    // WGP-146: live scripts sample after AI and before story. A recording replayed
    // without the script host must wait for that frame's AI writes too. Older
    // journals without writer tags retain their original world-step sample.
    std::uint64_t history_after_sequence{};
    if (frame_admitted && !impl.history_service_deferred && impl.native_replaying) {
        for (const auto& effect : pending_step_effects())
            if (effect.frontier == impl.completed_tick + 1 && effect.phase == NativeEffectPhase::barrier
                && author_in(impl.native_replay_authors, effect.sequence).writer == NativeWriter::ai)
                history_after_sequence = effect.sequence;
    }
    if (frame_admitted && !impl.history_service_deferred && !history_after_sequence) {
        if (auto recorded = service_admitted_history(history_tick, executor); !recorded) {
            impl.failed = true; return core::Result<GalacticTick>::failure(recorded.error());
        }
    }
    impl.expire_technology_prices();
    impl.expire_income_blockers();
    const auto forecast_before = impl.income_forecast_rebuilds;
    // WGEP-179: after this step's services and before its hash; a paused galaxy is still shown.
    gc_profile::timed(gc_profile::Phase::tick_income, [&] { impl.refresh_shown_income_modifiers(executor); return 0; });
    ++impl.completed_tick;
    // GFS-09/GFC-08: publish after actual queue service, not on a fiscal cadence.
    if (impl.dirty[static_cast<std::size_t>(StateSection::planets)]
        || impl.dirty[static_cast<std::size_t>(StateSection::fleets)]
        || impl.dirty[static_cast<std::size_t>(StateSection::production)]) impl.population_stale = true;
    if (auto refreshed = gc_profile::timed(gc_profile::Phase::tick_population, [&] { return impl.refresh_population(executor); }); !refreshed) {
        impl.failed = true; return core::Result<GalacticTick>::failure(refreshed.error());
    }
    tick.work.population_objects = impl.population_objects;
    tick.work.population_producers = impl.population_producers;
    impl.dirty[static_cast<std::size_t>(StateSection::session)] = true;

    // #8432: a solo session that compares no tick hash parks the changed sections instead of encoding them.
    if (impl.hash_policy == StateHashPolicy::on_demand && !impl.verify_cached_hash && !impl.native_replaying) {
        gc_profile::timed(gc_profile::Phase::tick_state_hash, [&] { impl.defer_hash(); return 0; });
    } else {
        tick.state_hash = gc_profile::timed(gc_profile::Phase::tick_state_hash, [&] { return impl.refresh_hash(&tick.work); });
        if (!impl.hasher) tick.state_sha256 = tick.state_hash.get();
    }
    tick.completed_tick = impl.completed_tick;
    lean_tail.armed = false;
    impl.snapshot = impl.make_snapshot(std::move(events), &executor);
    if (auto delivered = gc_profile::timed(gc_profile::Phase::tick_actor_delivery, [&] { return impl.deliver_actor_changes(); }); !delivered)
        return core::Result<GalacticTick>::failure(delivered.error());
    // Project reconstruction: external native admissions see the completed
    // ordinary publication. Their census invalidation belongs to the next
    // refresh, exactly as it does when admitted after a live step returns.
    if (impl.native_replaying) {
        if (auto replayed = replay_barrier_with_history(executor, history_after_sequence, history_tick); !replayed) {
            impl.failed = true; return core::Result<GalacticTick>::failure(replayed.error());
        }
        tick.state_hash = impl.refresh_hash(&tick.work);
        if (!impl.hasher) tick.state_sha256 = tick.state_hash.get();
    }
    tick.work.observer_projection_records = impl.observer_projection_records - projection_records_before;
    tick.work.production_offer_rebuilds = impl.production_offer_rebuilds - offer_rebuilds_before;
    tick.work.income_forecast_rebuilds = impl.income_forecast_rebuilds - forecast_before;
    tick.work.income_sources_gathered = impl.income_sources_gathered - income_sources_before;
    tick.work.income_modifier_rebuilds = impl.income_modifier_rebuilds - income_modifiers_before;
    tick.snapshot = impl.snapshot;
    return core::Result<GalacticTick>::success(std::move(tick));
}

core::Result<void> GalacticSession::apply_session_controls(const std::span<const GameCommand> commands,
    const bool pending_local_conflict, const bool append_events,
    const std::optional<std::pair<std::uint64_t, std::uint32_t>> observer_load_clock) {
    if (observer_load_clock && observer_load_clock->second == 0)
        return fail<void>(diagnostic_codes::invalid_command, "observer load clock needs a logical frame rate");
    // Validate the whole batch before executing any control.
    for (const auto& command : commands) {
        const auto opcode = opcode_of(command.payload);
        // #7869: an admitted seat does not exist yet; its verdict is taken in order, below, against the table the
        // earlier admissions of this batch produced.
        const bool admission = std::holds_alternative<SeatAdmit>(command.payload);
        if ((admission ? impl_->seat(command.key.seat) != nullptr : impl_->seat(command.key.seat) == nullptr)
            || layer_of(command.payload) != CommandLayer::session
            || opcode == session_opcodes::debug_set_planet_owner || opcode == session_opcodes::debug_set_fleet_orbit
            || opcode == session_opcodes::debug_console
            || decode_payload(CommandLayer::session, opcode, encode_payload(command.payload)) != std::optional(command.payload)) {
            return fail<void>(diagnostic_codes::invalid_command, "battle service accepts only valid session controls");
        }
    }
    std::vector<GalacticEvent> events;
    if (append_events && impl_->snapshot) events.assign(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
    for (const auto& command : commands) {
        if (const auto* admit = std::get_if<SeatAdmit>(&command.payload))
            if (const auto problem = impl_->seat_admission_problem(command.key.seat, *admit))
                return fail<void>(diagnostic_codes::invalid_command, "seat admission refused: " + *problem);
        if (std::holds_alternative<PostLoadFixup>(command.payload)) {
            const auto [frame, fps] = observer_load_clock.value_or(std::pair{impl_->clock.galactic_frame,
                impl_->observer ? impl_->observer->logical_fps : galactic_frames_per_second});
            impl_->refresh_observers_for_load(frame, fps);
        }
        impl_->execute(command, command.key.tick, events, pending_local_conflict);
    }
    impl_->snapshot = impl_->make_snapshot(std::move(events));
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::apply_held_command(const GameCommand& command, const PartitionExecutor& executor,
    const EntityId entity_limit) {
    auto& impl = *impl_;
    if (impl.failed) return fail<void>(diagnostic_codes::worker_failure, "an earlier phase failed; the session cannot continue");
    if (native_barrier()) return fail<void>(diagnostic_codes::invalid_command, "galactic service requires a completed native action barrier");
    if (!impl.pending.empty()) return fail<void>(diagnostic_codes::invalid_command, "a held order needs an empty galaxy command queue");
    if (impl.next_id == invalid_entity_id || impl.next_id > entity_limit || entity_limit - impl.next_id < galactic_stayout_order_headroom)
        return fail<void>(diagnostic_codes::resource_limit, "the identities reserved for orders during the battle are used up");
    auto held = command;
    held.key.tick = impl.completed_tick;
    if (auto submitted = submit(held); !submitted) return submitted;
    std::vector<GalacticEvent> events;
    if (impl.snapshot) events.assign(impl.snapshot->events().begin(), impl.snapshot->events().end());
    // A paused galaxy admits what its pause policy admits; the child battle's system hold must not widen the refusal for these
    // orders, because the verdict that kept them off the battle's targets was already taken by the caller.
    const bool hold = std::exchange(impl.system_hold, false);
    auto committed = impl.commit_tick_commands(executor, impl.completed_tick, events, false);
    impl.system_hold = hold;
    if (!committed) { impl.failed = true; return fail<void>(diagnostic_codes::worker_failure, committed.error().message); }
    if (impl.next_id > entity_limit) { impl.failed = true; return fail<void>(diagnostic_codes::worker_failure, "a held order crossed the child's identity block"); }
    impl.snapshot = impl.make_snapshot(std::move(events));
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::reconcile_battle(const EntityId first_free,
    const std::uint64_t session_tick, const std::uint64_t tactical_frame) {
    if (first_free == invalid_entity_id || impl_->next_id == invalid_entity_id || first_free < impl_->next_id) {
        return fail<void>(diagnostic_codes::invalid_setup, "battle return cannot rewind the shared allocator");
    }
    if (session_tick < impl_->completed_tick || session_tick > galactic_max_ticks || !impl_->pending.empty()) {
        return fail<void>(diagnostic_codes::invalid_setup, "battle return requires an ordered session frontier and no galaxy-owned pending input");
    }
    impl_->next_id = first_free;
    // WGT-01: no galaxy service happened during the child, but the shared session frontier
    // advanced. Seal it at reconciliation so late-command validation and the no-child hash
    // still describe the whole game, including the elapsed tactical frames (WGS-42).
    impl_->completed_tick = session_tick;
    impl_->clock.session_tick = session_tick;
    impl_->clock.tactical_frame = tactical_frame;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    const auto previous = impl_->snapshot->events();
    std::vector<GalacticEvent> events;
    // Only controls issued on this return step belong to its publication.
    // Earlier galaxy events can remain in the frozen snapshot throughout a child.
    for (const auto& event : previous)
        if (session_tick == 0 || event.tick >= session_tick - 1) events.push_back(event);
    impl_->snapshot = impl_->make_snapshot(std::move(events));
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::apply_battle_losses(const std::span<const EntityId> destroyed) {
    return apply_battle_losses(destroyed, {});
}

const CampaignScoreLedger& GalacticSession::score_ledger() const noexcept { return impl_->score_ledger; }

core::Result<void> GalacticSession::record_player_quit(const PlayerId player) {
    const auto& players = impl_->setup.players;
    if (impl_->failed || std::none_of(players.begin(), players.end(),
        [&](const GalacticPlayer& row) { return row.player_id == player; }))
        return fail<void>(diagnostic_codes::invalid_setup, "player quit names no listed player");
    if (impl_->score_ledger.quits.insert(player).second) impl_->touch_score_ledger();
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::apply_battle_losses(const std::span<const EntityId> destroyed,
    const std::span<const BattleKiller> killers) {
    return remove_actors(destroyed, killers, true);
}

core::Result<void> GalacticSession::apply_battle_return_losses(const std::span<const EntityId> destroyed,
    const std::span<const BattleKiller> killers, const std::span<const EntityId> despawned) {
    return remove_actors(destroyed, killers, true, true, true, despawned);
}

core::Result<void> GalacticSession::regroup_companies(const std::span<const CompanyArrival> arrivals) {
    auto& impl = *impl_;
    if (arrivals.empty()) return core::Result<void>::success();
    if (impl.failed || !impl.movement_inputs || arrivals.size() > galactic_max_objects)
        return fail<void>(diagnostic_codes::invalid_setup, "invalid company return");
    auto movement = std::make_shared<MovementSetup>(*impl.movement_inputs);
    const auto cargo = [&](EntityId id) -> MovementContents* {
        auto& rows = movement->contents;
        const auto at = std::lower_bound(rows.begin(), rows.end(), id,
            [](const auto& row, auto key) { return row.container < key; });
        return at != rows.end() && at->container == id ? &*at : nullptr;
    };
    // Validate against the post-loss roster and stage both sides of each transfer before publishing any change.
    auto next = impl.next_id;
    std::vector<CensusObject> passengers;
    for (const auto& arrival : arrivals) {
        const auto* carrier = impl.loss_record(arrival.transport);
        auto* target = cargo(arrival.transport);
        if (!carrier || !target || carrier->combat_role != ActorCombatRole::transport || !arrival.type)
            return fail<void>(diagnostic_codes::invalid_setup, "missing company transport");
        if (arrival.passenger) {
            const auto* actor = impl.loss_record(arrival.passenger);
            auto* source = actor ? cargo(actor->container) : nullptr;
            if (!source || source == target || actor->owner != carrier->owner || actor->planet != carrier->planet
                || actor->current_type != arrival.type || std::erase_if(source->children,
                    [&](const auto& row) { return row.id == arrival.passenger; }) != 1)
                return fail<void>(diagnostic_codes::invalid_setup, "invalid company transfer");
            passengers.push_back(*actor);
            passengers.back().container = carrier->id;
        } else {
            if (next == std::numeric_limits<EntityId>::max() || next - impl.next_id + impl.live_object_count >= galactic_max_objects)
                return fail<void>(diagnostic_codes::resource_limit, "company refill exceeds object budget");
            CensusObject actor;
            actor.id = next++;
            actor.owner = carrier->owner;
            actor.planet = carrier->planet;
            actor.container = carrier->id;
            actor.original_type = actor.current_type = arrival.type;
            passengers.push_back(actor);
        }
        target->children.push_back({passengers.back().id, arrival.type});
    }
    impl.movement_inputs = std::move(movement);
    for (const auto& actor : passengers) {
        const bool created = actor.id >= impl.next_id;
        impl.record_actor(actor, created ? NativeActorChange::Kind::created : NativeActorChange::Kind::changed);
        if (created) impl.production_originals.push_back(impl.actor_records.at(actor.id));
    }
    impl.live_object_count += next - impl.next_id;
    impl.next_id = next;
    impl.published_production_originals.reset();
    impl.population_stale = true;
    impl.dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    impl.dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl.refresh_snapshot();
    return impl.deliver_actor_changes();
}

core::Result<void> GalacticSession::apply_battle_despawns(const std::span<const EntityId> despawned) {
    return remove_actors(despawned, {}, false, true, true);
}

core::Result<void> GalacticSession::despawn_script_object(EntityId id, bool emptied_transports) {
    if (impl_->failed || !impl_->actor_records.contains(id) || impl_->planets.contains(id) || impl_->routes.contains(id))
        return fail<void>(diagnostic_codes::invalid_setup, "script despawn requires a live non-planet actor");
    if (!impl_->native_replaying) {
        std::vector<std::uint8_t> payload;
        detail::put_u64(payload, id);
        // #8552: the flag byte marks a journal written under the emptied-transport rule; the older eight-byte entry
        // replays without it, so a save written before the rule still reconstructs the world it saved.
        if (emptied_transports) payload.push_back(1);
        if (auto saved = append_native_effect(NativeEffectKind::object_despawn, std::move(payload)); !saved) return saved;
    }
    const auto family = script_removal_family(id, emptied_transports);
    auto& impl = *impl_;
    const auto* repeated = impl.repeated_effect();
    if (!repeated || repeated->kind != NativeEffectKind::object_despawn) return remove_actors(family, {}, false);
    // #12995: the script that made this call runs later in the step and still names these objects.
    Impl::RepeatedRows rows;
    std::set<EntityId> kept(family.begin(), family.end());
    for (const auto member : family)
        if (const auto holder = impl.actor_records.at(member).container; impl.fleets.contains(holder)) kept.insert(holder);
    for (const auto row : kept) impl.add_repeated_row(rows, row, true);
    if (auto removed = remove_actors(family, {}, false); !removed) return removed;
    // A fleet that this leaves without a ship goes too, but the script has not removed the fleet.
    for (auto& [row, before] : rows) before.gone = std::binary_search(family.begin(), family.end(), row);
    impl.keep_repeated_rows(repeated->sequence, std::move(rows));
    return core::Result<void>::success();
}
const NativeEffect* GalacticSession::Impl::repeated_effect() const noexcept {
    return native_replaying && native_applying && native_replay_cursor < native_replay.size() ? &native_replay[native_replay_cursor] : nullptr;
}
void GalacticSession::Impl::add_repeated_row(RepeatedRows& rows, const EntityId id, const bool late) const {
    GalacticSession::RepeatedRow row; row.late = late;
    if (const auto at = actor_records.find(id); at != actor_records.end()) row.object = at->second;
    if (const auto at = fleets.find(id); at != fleets.end()) {
        const auto& data = registry.get<session_detail::FleetData>(at->second);
        row.fleet = Fleet{id, data.owner, data.orbit, data.members, data.orbit_slot, data.motion, data.raid_destination, data.retreats};
    }
    if (row.object || row.fleet) rows.emplace_back(id, std::move(row));
}
GalacticSession::Impl::RepeatedRows GalacticSession::Impl::repeated_rows_before(const NativeEffect& effect) const {
    // Fields as journal_native_receipt and deploy_script_ability write them: a player, an actor, then an order's opcode and bytes.
    RepeatedRows rows;
    const auto read = [&](const std::size_t at, const unsigned width) {
        std::uint64_t value{};
        if (at + width <= effect.payload.size()) for (unsigned i = 0; i < width; ++i) value |= std::uint64_t{effect.payload[at + i]} << (i * 8);
        return value;
    };
    constexpr std::size_t actor_at = 4, opcode_at = 4 + 8 + 8 + 1, length_at = opcode_at + 2, body_at = length_at + 4;
    if (effect.kind == NativeEffectKind::launch) {
        add_repeated_row(rows, read(actor_at, 8), false);
    } else if (effect.kind == NativeEffectKind::script_deploy) {
        // The ships deploy when the service publishes.
        const auto actor = actor_records.find(read(actor_at, 8));
        if (actor == actor_records.end()) return rows;
        add_repeated_row(rows, actor->first, true);
        if (movement_inputs) {
            const auto& contents = movement_inputs->contents;
            const auto at = std::lower_bound(contents.begin(), contents.end(), actor->first, [](const auto& row, auto id) { return row.container < id; });
            if (at != contents.end() && at->container == actor->first) for (const auto& child : at->children) add_repeated_row(rows, child.id, true);
        }
        if (fleets.contains(actor->second.container)) add_repeated_row(rows, actor->second.container, true);
    } else if (effect.kind == NativeEffectKind::fleet) {
        const auto length = read(length_at, 4);
        if (effect.payload.size() < body_at || length > effect.payload.size() - body_at) return rows;
        const auto body = effect.payload.begin() + static_cast<std::ptrdiff_t>(body_at);
        const auto order = decode_payload(CommandLayer::galactic, static_cast<std::uint16_t>(read(opcode_at, 2)),
            std::vector<std::uint8_t>(body, body + static_cast<std::ptrdiff_t>(length)));
        if (!order) return rows;
        if (const auto* merge = std::get_if<MergeFleets>(&*order)) {
            add_repeated_row(rows, merge->source, false);
            if (const auto at = fleets.find(merge->source); at != fleets.end())
                for (const auto& member : registry.get<session_detail::FleetData>(at->second).members) add_repeated_row(rows, member.id, false);
        } else if (const auto* move = std::get_if<MoveFleet>(&*order)) {
            // A script's hop, or a route: of the AI, whose orders the scripts find made, or of a MOVE_FLEET reward, which comes after them.
            add_repeated_row(rows, move->fleet, false);
            if (const auto at = fleets.find(move->fleet); at != fleets.end())
                for (const auto& member : registry.get<session_detail::FleetData>(at->second).members) add_repeated_row(rows, member.id, false);
        }
    }
    return rows;
}
void GalacticSession::Impl::keep_repeated_rows(const std::uint64_t sequence, RepeatedRows rows) {
    if (rows.empty()) return;
    open_repeated_frontier();
    for (auto& [id, row] : rows) { row.sequence = sequence; repeated_rows[id].push_back(std::move(row)); }
}
void GalacticSession::Impl::open_repeated_frontier() {
    if (repeated_rows_frontier == completed_tick) return;
    repeated_rows_frontier = completed_tick; repeated_rows.clear(); repeated_passed.clear(); repeated_changes.clear(); ++repeated_revision;
}
std::span<const GalacticSession::RepeatedRow> GalacticSession::repeated_rows(const EntityId id) const noexcept {
    if (impl_->repeated_rows_frontier != impl_->completed_tick) return {};
    const auto at = impl_->repeated_rows.find(id);
    return at == impl_->repeated_rows.end() ? std::span<const RepeatedRow>{} : std::span<const RepeatedRow>(at->second);
}
std::vector<EntityId> GalacticSession::repeated_losses(const std::uint64_t sequence) const {
    std::vector<EntityId> lost;
    if (impl_->repeated_rows_frontier == impl_->completed_tick)
        for (const auto& [id, rows] : impl_->repeated_rows)
            if (std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.sequence == sequence && row.gone; })) lost.push_back(id);
    return lost;
}
std::vector<EntityId> GalacticSession::repeated_births(const std::uint64_t sequence) const {
    if (impl_->repeated_rows_frontier != impl_->completed_tick) return {};
    std::vector<EntityId> born;
    for (const auto& change : impl_->repeated_changes) if (change.sequence == sequence)
        for (const auto& [id, before] : change.actors) if (!before) born.push_back(id);
    return born;
}
math::Fixed GalacticSession::repeated_credit_change(const std::uint64_t sequence, const PlayerId player) const {
    const auto& impl = *impl_;
    if (impl.repeated_rows_frontier != impl.completed_tick || !impl.economy) return {};
    const auto balance = [&](const std::vector<GalacticPlayerEconomy>& rows) -> std::optional<math::Fixed> {
        const auto at = std::ranges::find(rows, player, &GalacticPlayerEconomy::player);
        return at == rows.end() ? std::nullopt : std::optional(at->credits);
    };
    // The account just before the first entry from `first` on: as the next one that changed it kept it, else as it is now.
    const auto before = [&](const std::uint64_t first) -> std::optional<math::Fixed> {
        for (const auto& change : impl.repeated_changes) {
            if (change.sequence < first) continue;
            if (change.accounts.whole) return balance(*change.accounts.whole);
            for (const auto& [at, row] : change.accounts.rows) if (row.player == player) return row.credits;
        }
        return balance(impl.economy->players);
    };
    const auto found = before(sequence), left = before(sequence + 1);
    return found && left ? math::Fixed::from_raw(left->raw() - found->raw()) : math::Fixed{};
}
namespace {
// What differs between two tables of a snapshot, as the first one holds it. Tables that publications share are not walked.
template<class Row, class Kept> void keep_rows(Kept& kept, const std::span<const Row> before, const std::span<const Row> after) {
    if (before.data() == after.data() && before.size() == after.size()) return;
    if (before.size() != after.size()) { kept.whole.emplace(before.begin(), before.end()); return; }
    for (std::size_t at = 0; at < before.size(); ++at) if (!(before[at] == after[at])) kept.rows.emplace_back(at, before[at]);
}
EntityId identity(const CensusObject& row) { return row.id; }
EntityId identity(const Fleet& row) { return row.id; }
EntityId identity(const MovementContents& row) { return row.container; }
// The same for tables in ascending identity whose rows come and go.
template<class Row> void keep_identities(std::vector<std::pair<EntityId, std::optional<Row>>>& kept, const std::span<const Row> before,
    const std::span<const Row> after) {
    if (before.data() == after.data() && before.size() == after.size()) return;
    auto old = before.begin();
    auto now = after.begin();
    while (old != before.end() || now != after.end()) {
        if (now == after.end() || (old != before.end() && identity(*old) < identity(*now))) { kept.emplace_back(identity(*old), *old); ++old; }
        else if (old == before.end() || identity(*now) < identity(*old)) { kept.emplace_back(identity(*now), std::nullopt); ++now; }
        else { if (!(*old == *now)) kept.emplace_back(identity(*old), *old); ++old; ++now; }
    }
}
template<class Row, class Kept> void put_back(std::vector<Row>& table, const Kept& kept) {
    if (kept.whole) { table = *kept.whole; return; }
    for (const auto& [at, row] : kept.rows) if (at < table.size()) table[at] = row;
}
template<class Kept> bool holds(const Kept& kept) { return kept.whole || !kept.rows.empty(); }
template<class Row> std::vector<Row> merged(const std::span<const Row> now, const std::map<EntityId, const std::optional<Row>*>& before) {
    std::vector<Row> rows; rows.reserve(now.size() + before.size());
    auto kept = before.begin();
    const auto add = [&] { if (*kept->second) rows.push_back(**kept->second); ++kept; };
    for (const auto& row : now) {
        while (kept != before.end() && kept->first < identity(row)) add();
        if (kept != before.end() && kept->first == identity(row)) add(); else rows.push_back(row);
    }
    while (kept != before.end()) add();
    return rows;
}
} // namespace
void GalacticSession::Impl::keep_repeated_change(RepeatedChange change, const GalacticSnapshot& before, const GalacticSnapshot& after) {
    const auto sequence = change.sequence;
    keep_identities(change.actors, before.actor_records(), after.actor_records());
    keep_identities(change.fleets, before.fleets(), after.fleets());
    if (const auto *was = before.movement(), *now = after.movement(); was && now && was != now) {
        keep_identities<MovementContents>(change.contents, was->contents, now->contents);
        keep_rows<MovementAccess>(change.movement_access, was->access, now->access);
    }
    keep_rows<Planet>(change.planets, before.planets(), after.planets());
    if (const auto &was = before.player_economy(), &now = after.player_economy(); was && now)
        keep_rows<GalacticPlayerEconomy>(change.accounts, was->players, now->players);
    if (const auto &was = before.production(), &now = after.production(); was && now && &*was != &*now) {
        keep_rows<PlanetProduction>(change.production_planets, was->planets, now->planets);
        keep_rows<ProductionPlayer>(change.production_players, was->players, now->players);
        if (was->nested_creation && now->nested_creation)
            keep_rows<NestedCreationRelation>(change.creation_relations, was->nested_creation->relations, now->nested_creation->relations);
    }
    if (const auto *was = before.control(), *now = after.control(); was && now && was != now) {
        keep_rows<ControlPlanet>(change.control_planets, was->planets, now->planets);
        keep_rows<PlanetControl>(change.control_state, was->state, now->state);
        keep_rows<ControlRelation>(change.control_relations, was->relations, now->relations);
    }
    if (change.planet_access == planet_access) change.planet_access.reset();
    if (const auto &was = before.observer(), &now = after.observer(); was && now && &*was != &*now)
        keep_rows<ObserverRecord>(change.observer_records, was->records, now->records);
    open_repeated_frontier();
    // Before the entry that created it an object was not there.
    std::set<EntityId> born;
    for (const auto& [id, row] : change.actors) if (!row) born.insert(id);
    for (const auto& [id, row] : change.fleets) if (!row) born.insert(id);
    for (const auto id : born) {
        GalacticSession::RepeatedRow row; row.sequence = sequence; row.absent = true;
        repeated_rows[id].push_back(std::move(row));
    }
    repeated_changes.push_back(std::move(change)); ++repeated_revision;
}
std::shared_ptr<const GalacticSnapshot> GalacticSession::Impl::snapshot_after(const std::shared_ptr<const GalacticSnapshot> now,
    const std::uint64_t last) const {
    std::map<EntityId, const std::optional<CensusObject>*> actors;
    std::map<FleetId, const std::optional<Fleet>*> fleets;
    std::map<EntityId, const std::optional<MovementContents>*> contents;
    NativeSnapshotChanges view;
    std::shared_ptr<MovementSetup> movement;
    // From the last entry back to the first one that the service had not seen: the earliest row stays.
    for (auto change = repeated_changes.rbegin(); change != repeated_changes.rend() && change->sequence > last; ++change) {
        for (const auto& [id, row] : change->actors) actors.insert_or_assign(id, &row);
        for (const auto& [id, row] : change->fleets) fleets.insert_or_assign(id, &row);
        for (const auto& [id, row] : change->contents) contents.insert_or_assign(id, &row);
        if (holds(change->planets)) {
            if (!view.planets) view.planets.emplace(now->planets().begin(), now->planets().end());
            put_back(*view.planets, change->planets);
        }
        if (holds(change->accounts)) {
            if (!view.economy) view.economy = now->player_economy();
            put_back(view.economy->players, change->accounts);
        }
        if (holds(change->production_planets) || holds(change->production_players) || holds(change->creation_relations)) {
            if (!view.production) view.production = now->production();
            put_back(view.production->planets, change->production_planets);
            put_back(view.production->players, change->production_players);
            if (view.production->nested_creation) put_back(view.production->nested_creation->relations, change->creation_relations);
        }
        if (holds(change->control_planets) || holds(change->control_state) || holds(change->control_relations)) {
            if (!view.control) view.control = *now->control();
            put_back(view.control->planets, change->control_planets);
            put_back(view.control->state, change->control_state);
            put_back(view.control->relations, change->control_relations);
        }
        if (change->planet_access) view.planet_access = change->planet_access;
        if (holds(change->movement_access)) {
            if (!movement) movement = std::make_shared<MovementSetup>(*now->movement());
            put_back(movement->access, change->movement_access);
        }
        if (holds(change->observer_records)) {
            if (!view.observer) view.observer = now->observer();
            put_back(view.observer->records, change->observer_records);
        }
    }
    const bool columns = view.planets || view.economy || view.production || view.control || view.observer || view.planet_access || movement;
    if (!actors.empty()) view.actors = std::make_shared<const std::vector<CensusObject>>(merged(now->actor_records(), actors));
    if (!fleets.empty()) view.fleets = merged(now->fleets(), fleets);
    if (!contents.empty()) {
        if (!movement) movement = std::make_shared<MovementSetup>(*now->movement());
        movement->contents = merged<MovementContents>(now->movement()->contents, contents);
    }
    view.movement = std::move(movement);
    if (actors.empty() && fleets.empty() && contents.empty() && !columns) return now;
    // A reader takes one generation object for one economy and keeps the rows that it has bound: this view needs an object of its own.
    if (const auto& generation = now->economy_input_generation()) view.economy_generation = std::make_shared<const EconomyInputGeneration>(*generation);
    return GalacticSnapshot::native_view(now, std::move(view));
}
std::shared_ptr<const GalacticSnapshot> GalacticSession::repeated_snapshot(const std::function<std::uint64_t()>& reached) const {
    const auto now = snapshot();
    const auto& impl = *impl_;
    if (!repeats_recording() || impl.repeated_rows_frontier != impl.completed_tick || impl.repeated_changes.empty()) return now;
    auto& cache = impl.repeated_view;
    const std::lock_guard lock(cache.guard);
    if (cache.view && cache.of == now && cache.revision == impl.repeated_revision) return cache.view;
    cache.view = impl.snapshot_after(now, reached());
    cache.of = now; cache.revision = impl.repeated_revision;
    return cache.view;
}
std::shared_ptr<const GalacticSnapshot> GalacticSession::repeated_snapshot_before(const std::uint64_t sequence) const {
    return impl_->repeated_rows_frontier == impl_->completed_tick ? impl_->snapshot_after(snapshot(), sequence - 1) : snapshot();
}
void GalacticSession::pass_repeated_entry(const std::uint64_t sequence) {
    impl_->open_repeated_frontier(); impl_->repeated_passed.insert(sequence); ++impl_->repeated_revision;
}
bool GalacticSession::repeated_entry_passed(const std::uint64_t sequence) const noexcept {
    return impl_->repeated_rows_frontier == impl_->completed_tick && impl_->repeated_passed.contains(sequence);
}

std::vector<EntityId> GalacticSession::script_removal_family(EntityId id, bool emptied_transports) const {
    std::map<EntityId, std::vector<EntityId>> children;
    for (const auto& [child, actor] : impl_->actor_records)
        if (actor.container != child) children[actor.container].push_back(child);
    std::set<EntityId> family{id};
    std::vector<EntityId> pending{id};
    while (!pending.empty()) {
        const auto parent = pending.back(); pending.pop_back();
        const auto found = children.find(parent);
        if (found == children.end()) continue;
        for (const auto child : found->second) if (family.insert(child).second) pending.push_back(child);
    }
    if (emptied_transports) {
        const auto* nested = impl_->production && impl_->production->nested_creation ? &*impl_->production->nested_creation : nullptr;
        session_detail::add_emptied_company_transports(family, nested,
            [&](EntityId actor) -> const CensusObject* {
                const auto at = impl_->actor_records.find(actor);
                return at == impl_->actor_records.end() ? nullptr : &at->second;
            },
            [&](EntityId parent, auto&& visit) {
                const auto found = children.find(parent);
                if (found == children.end()) return;
                for (const auto child : found->second) visit(impl_->actor_records.at(child));
            });
    }
    return {family.begin(), family.end()};
}

void GalacticSession::set_script_kill_handler(ScriptKillHandler handler) { impl_->script_kill_handler = std::move(handler); }

core::Result<void> GalacticSession::destroy_script_object(EntityId id, const PartitionExecutor& executor) {
    if (impl_->failed || !impl_->actor_records.contains(id) || impl_->planets.contains(id) || impl_->routes.contains(id))
        return fail<void>(diagnostic_codes::invalid_setup, "script kill requires a live non-planet actor");
    auto family = script_removal_family(id, false);
    const auto with_transports = script_removal_family(id, true);
    // Carried objects die first, so a hero sees only the companions that are still alive (WGM-79).
    const auto depth = [&](EntityId at) {
        std::size_t steps = 0;
        for (auto found = impl_->actor_records.find(at); at != id && found != impl_->actor_records.end()
            && steps <= impl_->actor_records.size(); found = impl_->actor_records.find(at), ++steps) at = found->second.container;
        return steps;
    };
    std::vector<std::pair<std::size_t, EntityId>> order;
    for (const auto member : family) order.emplace_back(depth(member), member);
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    const auto live = [&](EntityId member) {
        const auto found = impl_->actor_records.find(member);
        return found != impl_->actor_records.end() && !found->second.dead && !found->second.delete_pending;
    };
    const auto was_kill = std::exchange(impl_->script_kill, true);
    struct Restore { bool& flag; bool value; ~Restore() { flag = value; } } restore{impl_->script_kill, was_kill};
    for (const auto& [level, member] : order) {
        (void)level;
        if (!live(member)) continue;
        std::optional<HeroDefeat> defeat;
        if (impl_->setup.ability_host && impl_->script_kill_handler)
            defeat = impl_->prepare_ability_defeat(impl_->actor_records.at(member), math::Fixed{}, false);
        if (defeat && (defeat->named || defeat->structure)) {
            if (auto killed = impl_->script_kill_handler(*defeat, executor); !killed) return killed;
        } else {
            const std::array<EntityId, 1> lost{member};
            if (auto removed = remove_actors(lost, {}, true); !removed) return removed;
        }
    }
    // A transport left empty is bookkeeping for the story. For the scoring it is the one death of its company: the units that died
    // inside it were none (WGP-104).
    const auto* nested = impl_->production && impl_->production->nested_creation ? &*impl_->production->nested_creation : nullptr;
    std::vector<EntityId> emptied;
    for (const auto member : with_transports) {
        if (std::binary_search(family.begin(), family.end(), member) || !live(member)) continue;
        emptied.push_back(member);
        const auto& actor = impl_->actor_records.at(member);
        if (session_detail::is_company_original(nested, actor.original_type) && impl_->scored_as_itself(actor))
            impl_->score_death(member, actor.owner, actor.original_type, {});
    }
    return emptied.empty() ? core::Result<void>::success() : remove_actors(emptied, {}, false);
}

core::Result<void> GalacticSession::remove_actors(const std::span<const EntityId> destroyed,
    const std::span<const BattleKiller> killers, bool score, bool deliver, bool with_emptied_transports,
    const std::span<const EntityId> still_aboard) {
    if (impl_->failed || destroyed.size() > galactic_max_objects
        || !std::is_sorted(destroyed.begin(), destroyed.end())
        || std::adjacent_find(destroyed.begin(), destroyed.end()) != destroyed.end()
        || !std::is_sorted(killers.begin(), killers.end(), [](const auto& a, const auto& b) { return a.id < b.id; })
        || std::any_of(destroyed.begin(), destroyed.end(), [&](const auto id) {
            return id == 0 || id >= impl_->next_id || impl_->planets.contains(id) || impl_->routes.contains(id);
        })) return fail<void>(diagnostic_codes::invalid_setup, "invalid ordered battle casualty identities");
    if (destroyed.empty()) return core::Result<void>::success();
    const auto emptied = with_emptied_transports ? impl_->emptied_transports(destroyed, still_aboard) : std::vector<EntityId>{};
    std::vector<EntityId> with_emptied;
    if (!emptied.empty()) std::merge(destroyed.begin(), destroyed.end(), emptied.begin(), emptied.end(), std::back_inserter(with_emptied));
    const std::span<const EntityId> leaving = emptied.empty() ? destroyed : std::span<const EntityId>(with_emptied);
    const auto dead = [&](const EntityId id) { return std::binary_search(leaving.begin(), leaving.end(), id); };
    // WGP-98: the victim's owner and original type are read before the removal below. One
    // bounded pass per source; a loss without a represented type is not a scoring death.
    // WST-34: the same pass collects the story's loss notices (ascending object id), delivered after the commit.
    std::vector<LossStoryNotice> story_losses;
    if (score) {
        std::map<EntityId, std::pair<PlayerId, TypeId>> victims;
        std::map<EntityId, PlanetId> places; // where a victim stood, for the story's planet lists
        for (const auto& [fleet_id, handle] : impl_->fleets) {
            (void)fleet_id;
            const auto& fleet = impl_->registry.get<FleetData>(handle);
            for (const auto& member : fleet.members) if (dead(member.id)) {
                victims.emplace(member.id, std::pair{fleet.owner, member.type});
                if (impl_->loss_story_handler) places.emplace(member.id, fleet.orbit);
            }
        }
        for (const auto& [id, unit] : impl_->detached_units) if (dead(id)) {
            victims.emplace(id, std::pair{unit.owner, unit.member.type});
            if (impl_->loss_story_handler) places.emplace(id, unit.planet);
        }
        if (impl_->production) for (const auto& planet : impl_->production->planets)
            for (const auto& object : planet.objects) if (dead(object.id)) {
                victims.emplace(object.id, std::pair{object.owner, object.type});
                if (impl_->loss_story_handler) places.emplace(object.id, planet.planet);
            }
        // The final blow on a company, when none is named for it, is its units': the player with the most of them, and of equals the
        // one of the first unit.
        std::map<EntityId, PlayerId> blows;
        for (const auto& row : killers) blows.emplace(row.id, row.killer);
        std::map<EntityId, std::vector<std::pair<PlayerId, std::size_t>>> unit_blows;
        for (const auto& row : killers) {
            const auto* actor = row.killer ? impl_->loss_record(row.id) : nullptr;
            if (!actor || !actor->container || impl_->scored_as_itself(*actor)) continue;
            auto& counts = unit_blows[actor->container];
            const auto known = std::find_if(counts.begin(), counts.end(), [&](const auto& count) { return count.first == row.killer; });
            if (known == counts.end()) counts.emplace_back(row.killer, std::size_t{1}); else ++known->second;
        }
        for (const auto& [company, counts] : unit_blows)
            if (auto& blow = blows[company]; !blow)
                blow = std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
        for (const auto id : leaving) {
            std::pair<PlayerId, TypeId> victim{};
            PlanetId where{}; TypeId current{};
            const auto* actor = impl_->loss_record(id);
            if (actor) {
                victim = {actor->owner, actor->original_type};
                where = actor->planet; current = actor->current_type;
            } else if (const auto found = victims.find(id); found != victims.end()) victim = found->second;
            if (!victim.second) continue;
            // An emptied transport goes without a story event, like the one a script's kills empty; its company is still a death.
            const bool only_emptied = std::binary_search(emptied.begin(), emptied.end(), id);
            if (only_emptied && (!actor || actor->combat_role != ActorCombatRole::transport)) continue;
            if (impl_->loss_story_handler && !only_emptied) {
                if (!where) if (const auto at = places.find(id); at != places.end()) where = at->second;
                story_losses.push_back({victim.first, where, current ? current : victim.second, victim.second, id});
            }
            if (actor && !impl_->scored_as_itself(*actor)) continue;
            const auto blow = blows.find(id);
            impl_->score_death(id, victim.first, victim.second, blow == blows.end() ? PlayerId{} : blow->second);
        }
        for (const auto id : destroyed) impl_->return_losses.erase(id); // told once
    }
    if (impl_->script_kill) for (auto& row : story_losses) row.from_battle = false;
    // WAR-45: this is a bounded conflict-return commit, not per-frame entity work.
    std::set<EntityId> removed_fleets;
    for (auto it = impl_->fleets.begin(); it != impl_->fleets.end();) {
        auto& fleet = impl_->registry.get<FleetData>(it->second);
        std::erase_if(fleet.members, [&](const auto& member) { return dead(member.id); });
        if (dead(it->first) || fleet.members.empty()) {
            removed_fleets.insert(it->first);
            impl_->registry.destroy(it->second); it = impl_->fleets.erase(it); --impl_->live_object_count;
        } else {
            if (fleet.motion.transit) std::erase_if(fleet.motion.transit->packed, dead);
            ++it;
        }
    }
    std::erase_if(impl_->detached_units, [&](const auto& row) { return dead(row.first); });
    for (auto id : leaving) impl_->lose_actor(id);
    if (impl_->control) for (std::size_t index = 0; index < impl_->control->planets.size(); ++index) {
        auto& planet = impl_->control->planets[index];
        if (std::erase_if(planet.ground_layout, [&](const auto& row) { return dead(row.object); }))
            impl_->dirty[static_cast<std::size_t>(StateSection::control)] = true;
        // A landed surface force is also an actor: its row, the planet's landed count and the observer's reference leave with it
        // (the same cleanup as the conflict return), so no row names a removed actor (#6704).
        std::vector<EntityId> departed;
        for (const auto& force : planet.landed) if (dead(force.id)) departed.push_back(force.id);
        if (departed.empty()) continue;
        std::erase_if(planet.landed, [&](const auto& force) { return dead(force.id); });
        impl_->dirty[static_cast<std::size_t>(StateSection::control)] = true;
        impl_->unpublish_surface_departures(planet.planet, departed);
        std::vector<GalacticEvent> unused;
        impl_->update_production_control(index, impl_->completed_tick, unused, false);
        impl_->sync_observer_control(index);
    }
    for (auto id : removed_fleets) impl_->lose_actor(id);
    if (impl_->movement_inputs) {
        auto movement = std::make_shared<MovementSetup>(*impl_->movement_inputs);
        std::erase_if(movement->contents, [&](auto& row) {
            std::erase_if(row.children, [&](const auto& member) { return dead(member.id); });
            return dead(row.container);
        });
        impl_->movement_inputs = std::move(movement);
    }
    // WGT-115: persistent orbital sources share the ordinary battle-loss commit.
    if (impl_->production) {
        bool removed{};
        for (std::size_t index = 0; index < impl_->production->planets.size(); ++index) {
            auto& planet = impl_->production->planets[index];
            const bool ground_special = std::any_of(planet.objects.begin(), planet.objects.end(), [&](const auto& object) {
                return dead(object.id) && object.domain == ProductionDomain::ground && object.kind == ProductionKind::structure;
            });
            const auto count = std::erase_if(planet.objects, [&](const auto& object) { return dead(object.id); });
            impl_->live_object_count -= count; removed |= count != 0;
            if (ground_special) impl_->refresh_ground_base_level(index); // WGM-188
        }
        if (removed) impl_->dirty[static_cast<std::size_t>(StateSection::production)] = true;
    }
    if (std::erase_if(impl_->production_originals, [&](const auto& row) { return dead(row.id) || removed_fleets.contains(row.id); }))
        impl_->published_production_originals.reset();
    impl_->population_stale = true;
    if (impl_->setup.census) impl_->dirty[static_cast<std::size_t>(StateSection::census)] = true;
    impl_->dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
    impl_->invalidate_observer_projection();
    impl_->reconcile_income_source_order();
    if (impl_->setup.fleet_control) impl_->dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
    if (impl_->setup.movement) impl_->dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    impl_->refresh_snapshot();
    for (const auto& row : story_losses) // WST-34: after the commit, in ascending object id
        if (auto told = impl_->loss_story_handler(row); !told) return told;
    return deliver && !impl_->hold_script_delivery ? impl_->deliver_actor_changes() : core::Result<void>::success();
}
GalacticSession::CreditChanges GalacticSession::take_credit_changes() { return std::exchange(impl_->credit_changes, {}); }
void GalacticSession::set_loss_story_handler(LossStoryHandler handler) { impl_->loss_story_handler = std::move(handler); }

std::span<const OutcomeJournalEntry> GalacticSession::pending_outcomes() const noexcept {
    return std::span(impl_->setup.outcomes).subspan(impl_->applied_outcomes);
}
void GalacticSession::append_outcome_events(const PlanetId planet, const EntityId conflict, const PlayerId winner, const PlayerId loser) {
    std::vector<GalacticEvent> events(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
    events.push_back({impl_->completed_tick, GalacticEventKind::auto_resolve_won, {}, planet, 0, winner, GalacticRejectReason::none});
    events.push_back({impl_->completed_tick, GalacticEventKind::auto_resolve_lost, {}, planet, 0, loser, GalacticRejectReason::none});
    events.push_back({impl_->completed_tick, GalacticEventKind::auto_resolve_completed, {}, conflict, 0, winner, GalacticRejectReason::none});
    impl_->snapshot = impl_->make_snapshot(std::move(events));
}
core::Result<void> GalacticSession::stage_outcome(OutcomeJournalEntry entry) {
    if (impl_->failed || entry.completed_tick <= impl_->completed_tick || entry.completed_tick > galactic_max_ticks
        || !entry.conflict || entry.payload.empty() || entry.payload.size() > 1'048'576
        || impl_->setup.outcomes.size() >= galactic_max_objects
        || (!impl_->setup.outcomes.empty() && entry.completed_tick < impl_->setup.outcomes.back().completed_tick)
        || std::any_of(impl_->setup.outcomes.begin(), impl_->setup.outcomes.end(),
            [&](const auto& row) { return row.conflict == entry.conflict; }))
        return fail<void>(diagnostic_codes::invalid_setup, "invalid trusted outcome journal entry");
    impl_->setup.outcomes.push_back(std::move(entry));
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::commit_outcome(const OutcomeJournalEntry& entry, const OutcomeCommit& apply,
    const PartitionExecutor& executor) {
    const auto pending = pending_outcomes();
    if (impl_->failed || pending.empty() || pending.front() != entry || entry.completed_tick != impl_->completed_tick || !apply)
        return fail<void>(diagnostic_codes::invalid_setup, "outcome requires its recorded campaign return boundary");
    if (auto committed = apply(entry); !committed) {
        // As with a failed service phase, a failed effect delivery seals the session.
        impl_->failed = true; return committed;
    }
    // This selected return can change ownership, fleet membership and production
    // after the ordinary galaxy service. Seal its derived census before publication.
    if (auto refreshed = refresh_movement_access(executor); !refreshed) return refreshed;
    if (impl_->setup.census) {
        impl_->population_stale = true;
        if (auto refreshed = impl_->refresh_population(executor); !refreshed) {
            impl_->failed = true; return refreshed;
        }
    }
    impl_->refresh_snapshot();
    ++impl_->applied_outcomes;
    impl_->dirty[static_cast<std::size_t>(StateSection::outcomes)] = true;
    return core::Result<void>::success();
}

void GalacticSession::set_state_hasher(std::shared_ptr<StateHasher> hasher) noexcept { impl_->hasher = std::move(hasher); }
void GalacticSession::set_state_hash_policy(const StateHashPolicy policy) noexcept { impl_->hash_policy = policy; }
StateHashPolicy GalacticSession::state_hash_policy() const noexcept { return impl_->hash_policy; }
const EconomyCorruptionState* GalacticSession::economy_corruption() const noexcept {
    return impl_->economy_corruption ? &*impl_->economy_corruption : nullptr;
}

void GalacticSession::enable_conflict_requests(bool enabled) { impl_->conflict_requests_enabled = enabled; }
void GalacticSession::set_conflict_tail_handler(ConflictTailHandler handler, const bool outer_timer) {
    impl_->conflict_tail = std::move(handler);
    impl_->conflict_tail_outer_timer = outer_timer;
}

core::Result<void> GalacticSession::notify_credit(const CreditNotification& notice) {
    return impl_->credit_notification_handler ? impl_->credit_notification_handler(notice) : core::Result<void>::success();
}
void GalacticSession::note_capture_reward(const PoliticalControlEffect& effect, const std::size_t preceding_events) {
    const auto& impl = *impl_;
    if (!effect.first_capture || !impl.feedback_notice_handler || !impl.observer) return;
    const auto& humans = impl.observer->human_observers;
    if (std::binary_search(humans.begin(), humans.end(), effect.new_owner))
        impl.feedback_notice_handler({GalacticFeedbackNotice::Kind::capture_reward, effect.new_owner, effect.planet, preceding_events});
}
void GalacticSession::note_hero_respawned(const PlayerId owner, const PlanetId planet, const TypeId scheduled_type) {
    auto& impl = *impl_;
    if (!impl.feedback_notice_handler || !impl.observer
        || !std::binary_search(impl.observer->human_observers.begin(), impl.observer->human_observers.end(), owner)) return;
    impl.feedback_notice_handler({GalacticFeedbackNotice::Kind::hero_respawned, owner, planet,
        impl.snapshot->events().size(), scheduled_type, impl.clock.galactic_frame});
}
void GalacticSession::set_neutralization_handler(NeutralizationHandler handler) {
    impl_->neutralization_handler = std::move(handler);
}
void GalacticSession::set_scoring_notice_handler(ScoringNoticeHandler handler) {
    impl_->scoring_notice_handler = std::move(handler);
}
void GalacticSession::set_credit_notification_handler(CreditNotificationHandler handler) {
    impl_->credit_notification_handler = std::move(handler);
}
void GalacticSession::set_feedback_notice_handler(FeedbackNoticeHandler handler) {
    impl_->feedback_notice_handler = std::move(handler);
}

void GalacticSession::set_faction_taken_handler(FactionTakenHandler handler) { impl_->faction_taken_handler = std::move(handler); }
void GalacticSession::set_native_production_outcome_handler(NativeProductionOutcomeHandler handler) {
    impl_->native_production_outcome_handler = std::move(handler);
}
void GalacticSession::set_native_actor_changes_handler(NativeActorChangesHandler handler) {
    impl_->native_actor_changes_handler = std::move(handler);
}

core::Result<math::Fixed> GalacticSession::add_credits(PlayerId player, math::Fixed delta,
    math::Fixed positive_multiplier) {
    if (impl_->failed || !impl_->economy)
        return fail<math::Fixed>(diagnostic_codes::invalid_setup, "credit addition requires a live account");
    auto& accounts = impl_->economy->players;
    const auto at = std::lower_bound(accounts.begin(), accounts.end(), player,
        [](const auto& row, PlayerId id) { return row.player < id; });
    if (at == accounts.end() || at->player != player)
        return fail<math::Fixed>(diagnostic_codes::invalid_setup, "credit addition names a missing player");
    if (auto* shadow = native_shadow()) return stage_native_credits(*shadow, player, delta, positive_multiplier);
    auto balance = adjusted_credits(at->credits, delta, credit_factor(player, positive_multiplier), at->credit_cap);
    if (!balance) return balance;
    auto actual = math::subtract(balance.value(), at->credits);
    if (!actual) return actual;
    // Validate the retained ledger transaction before committing the account.
    if (impl_->credit_notification_handler) {
        auto notified = impl_->credit_notification_handler({CreditNotification::Kind::windfall,
            player, balance.value(), actual.value(), {}});
        if (!notified) return core::Result<math::Fixed>::failure(notified.error());
    }
    at->credits = balance.value();
    impl_->dirty[static_cast<std::size_t>(StateSection::players)] = true;
    const auto events = impl_->snapshot->events();
    std::vector<GalacticEvent> published(events.begin(), events.end());
    auto victory = impl_->test_credit_condition(player, impl_->completed_tick, published);
    if (!victory) {
        impl_->failed = true; return core::Result<math::Fixed>::failure(victory.error());
    }
    impl_->snapshot = impl_->publish_native_snapshot(std::move(published));
    return actual;
}
core::Result<void> GalacticSession::with_conquest_view(std::shared_ptr<const GalacticSnapshot> view,
    const std::function<core::Result<void>()>& tell) {
    if (!view) return tell();
    auto& current = impl_->control_handler.notice_view;
    struct RestoreConquestView {
        std::shared_ptr<const GalacticSnapshot>& slot;
        std::shared_ptr<const GalacticSnapshot> saved;
        ~RestoreConquestView() { slot = std::move(saved); }
    } restore{current, std::exchange(current, std::move(view))};
    return tell();
}
bool GalacticSession::has_starbase(const PlanetId planet, const PlayerId owner) const {
    if (!impl_->control) return false;
    const auto& view = impl_->control_handler.notice_view;
    const auto& rows = view && view->control() ? view->control()->planets : impl_->control->planets;
    const auto at = std::lower_bound(rows.begin(), rows.end(), planet,
        [](const auto& row, PlanetId id) { return row.planet < id; });
    return at != rows.end() && at->planet == planet && at->starbase.level && at->starbase.owner == owner;
}

bool same_planet_faction(std::span<const GalacticPlayer> players, PlayerId current, PlayerId requested) {
    const auto owner = std::ranges::find(players, current, &GalacticPlayer::player_id);
    const auto recipient = std::ranges::find(players, requested, &GalacticPlayer::player_id);
    return owner != players.end() && recipient != players.end() && owner->faction_id == recipient->faction_id;
}

core::Result<bool> GalacticSession::set_planet_faction(PlanetId planet, PlayerId new_owner) {
    if (impl_->failed) return fail<bool>(diagnostic_codes::invalid_setup, "planet faction change requires a live session");
    // Nothing changes (and the session stays healthy) when the galaxy cannot take it: no political model, an unknown planet
    // or player, a planet without a control row, or an open native barrier, whose staged view has no planet owner change.
    if (!impl_->control || !impl_->planets.contains(planet) || native_shadow()
        || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(),
            [&](const GalacticPlayer& row) { return row.player_id == new_owner; })
        || std::none_of(impl_->control->planets.begin(), impl_->control->planets.end(),
            [&](const auto& row) { return row.planet == planet; }))
        return core::Result<bool>::success(false);
    const auto current = impl_->snapshot->events();
    std::vector<GalacticEvent> events(current.begin(), current.end());
    if (auto changed = impl_->story_planet_faction(planet, new_owner, impl_->completed_tick, events); !changed) {
        impl_->failed = true; return core::Result<bool>::failure(changed.error());
    }
    impl_->snapshot = impl_->publish_native_snapshot(std::move(events));
    return core::Result<bool>::success(true);
}
bool GalacticSession::planet_site_can_change(PlanetId planet) const noexcept {
    return !impl_->failed && impl_->control && impl_->planets.contains(planet) && !native_shadow();
}
core::Result<bool> GalacticSession::set_planet_site_owner(PlanetId planet, PlayerId new_owner) {
    if (impl_->failed) return fail<bool>(diagnostic_codes::invalid_setup, "planet faction change requires a live session");
    if (!planet_site_can_change(planet)) return core::Result<bool>::success(false);
    const auto current = impl_->snapshot->events();
    std::vector<GalacticEvent> events(current.begin(), current.end());
    if (auto changed = impl_->story_planet_faction(planet, new_owner, impl_->completed_tick, events, false); !changed) {
        impl_->failed = true; return core::Result<bool>::failure(changed.error());
    }
    impl_->snapshot = impl_->publish_native_snapshot(std::move(events));
    return core::Result<bool>::success(true);
}
core::Result<bool> GalacticSession::send_planet_forces_away(PlanetId planet, PlayerId previous, PlayerId incoming) {
    if (impl_->failed) return fail<bool>(diagnostic_codes::invalid_setup, "planet force departure requires a live session");
    if (!impl_->control || !impl_->planets.contains(planet) || native_shadow()) return core::Result<bool>::success(false);
    const auto current = impl_->snapshot->events();
    std::vector<GalacticEvent> events(current.begin(), current.end());
    const auto& rows = impl_->control->planets;
    const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == planet; });
    if (at == rows.end()) return core::Result<bool>::success(false);
    // #12995: in a replay the script whose owner change this was runs later in the step and still names the forces that leave.
    const auto* repeated = impl_->repeated_effect();
    Impl::RepeatedRows before;
    if (repeated && repeated->kind == NativeEffectKind::story_reward) {
        std::set<EntityId> here;
        for (const auto& [id, row] : impl_->actor_records) if (row.planet == planet) here.insert(id);
        for (const auto& [id, handle] : impl_->fleets)
            if (impl_->registry.get<session_detail::FleetData>(handle).orbit == planet) here.insert(id);
        for (const auto id : here) impl_->add_repeated_row(before, id, true);
    }
    const auto index = static_cast<std::size_t>(at - rows.begin());
    if (incoming) {
        const auto base = at->starbase;
        impl_->clear_planet_site(index);
        impl_->refresh_snapshot();
        // Playback holds the loss with the corresponding script service.
        if (!repeated && base.level && impl_->control_handler.script) {
            ScriptConquest loss{};
            loss.effect.planet = planet;
            loss.lost_base = base.owner;
            if (auto told = impl_->control_handler.script(loss, false); !told)
                return core::Result<bool>::failure(told.error());
        }
    }
    if (auto left = impl_->depart_planet_forces(planet, index, previous, events, incoming); !left) {
        impl_->failed = true; return core::Result<bool>::failure(left.error());
    }
    if (!before.empty()) {
        std::erase_if(before, [&](auto& kept) {
            Impl::RepeatedRows after;
            impl_->add_repeated_row(after, kept.first, true);
            kept.second.gone = after.empty();
            return !after.empty() && after.front().second.object == kept.second.object && after.front().second.fleet == kept.second.fleet;
        });
        impl_->keep_repeated_rows(repeated->sequence, std::move(before));
    }
    impl_->snapshot = impl_->publish_native_snapshot(std::move(events));
    return core::Result<bool>::success(true);
}
core::Result<bool> GalacticSession::set_script_object_owner(EntityId object, PlayerId new_owner) {
    if (impl_->failed) return fail<bool>(diagnostic_codes::invalid_setup, "object owner change requires a live session");
    auto at = impl_->actor_records.find(object);
    if (at == impl_->actor_records.end() || at->second.dead || at->second.delete_pending || at->second.owner == new_owner
        || impl_->planets.contains(object) || impl_->routes.contains(object) || native_shadow()
        || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(),
            [&](const GalacticPlayer& row) { return row.player_id == new_owner; }))
        return core::Result<bool>::success(false);
    // The original walks a team both ways: a member moves its parent team, a team moves each member.
    const auto squadron = [&](EntityId id) {
        const auto row = impl_->actor_records.find(id);
        if (row == impl_->actor_records.end()) return false;
        const auto* nested = impl_->production && impl_->production->nested_creation ? &*impl_->production->nested_creation : nullptr;
        return row->second.combat_role == ActorCombatRole::squadron || (nested && nested->squadron_type && row->second.current_type == nested->squadron_type);
    };
    EntityId top = object;
    for (auto parent = at->second.container; parent && parent != top && squadron(parent); parent = impl_->actor_records.at(top).container)
        top = parent;
    std::vector<EntityId> team{top};
    if (squadron(top))
        for (const auto& [id, actor] : impl_->actor_records)
            if (id != top && actor.container == top && !actor.dead && !actor.delete_pending) team.push_back(id);
    std::sort(team.begin(), team.end());
    // The original changes only the unit and its squadron (debug build). Ours keeps one owner per fleet, landed force and
    // loose orbital unit, as every reader of them assumes, so whatever carries a changed unit goes over with all aboard.
    std::set<EntityId> whole;
    std::map<FleetId, std::set<EntityId>> taken;
    for (const auto id : team) {
        EntityId carrier = id;
        for (std::size_t depth = 0; depth < impl_->actor_records.size(); ++depth) {
            const auto above = impl_->actor_records.at(carrier).container;
            if (!above || above == carrier || impl_->fleets.contains(above) || impl_->planets.contains(above)
                || !impl_->actor_records.contains(above)) break;
            carrier = above;
        }
        const auto container = impl_->actor_records.at(carrier).container;
        const bool landed = impl_->control && std::any_of(impl_->control->planets.begin(), impl_->control->planets.end(), [&](const auto& planet) {
            return std::any_of(planet.landed.begin(), planet.landed.end(), [&](const auto& force) { return force.id == carrier; });
        });
        if (impl_->fleets.contains(container)) taken[container].insert(carrier);
        else whole.insert(landed || impl_->detached_units.contains(carrier) ? carrier : id);
    }
    const auto members_of = [&](FleetId id) -> std::vector<FleetMember>& { return impl_->registry.get<FleetData>(impl_->fleets.at(id)).members; };
    const auto splits = [&](FleetId id) {
        return std::any_of(members_of(id).begin(), members_of(id).end(), [&](const auto& member) { return !taken.at(id).contains(member.id); });
    };
    // Every new fleet is checked for room before the first change.
    std::size_t created = 0;
    for (const auto& [id, carriers] : taken) created += splits(id);
    if (created && (impl_->live_object_count + created > galactic_max_objects
            || impl_->next_id >= std::numeric_limits<EntityId>::max() - created)) return core::Result<bool>::success(false);
    const auto snapshot_events = impl_->snapshot->events();
    std::vector<GalacticEvent> events(snapshot_events.begin(), snapshot_events.end());
    const auto emit = [&](GalacticEventKind kind, EntityId subject, std::uint64_t value) {
        events.push_back({impl_->completed_tick, kind, {}, subject, 0, value, GalacticRejectReason::none});
    };
    const auto move = [&](EntityId id, EntityId parent) {
        const auto row = impl_->actor_records.at(id);
        impl_->relocate_actor(id, new_owner, row.planet, parent);
    };
    for (const auto id : whole) {
        move(id, impl_->actor_records.at(id).container);
        if (const auto loose = impl_->detached_units.find(id); loose != impl_->detached_units.end()) loose->second.owner = new_owner;
        if (!impl_->control) continue;
        for (auto& planet : impl_->control->planets)
            for (auto& force : planet.landed)
                if (force.id == id) {
                    force.owner = new_owner; impl_->dirty[static_cast<std::size_t>(StateSection::control)] = true;
                }
    }
    for (const auto& [id, carriers] : taken) {
        const bool split = splits(id);
        auto& source = impl_->registry.get<FleetData>(impl_->fleets.at(id));
        if (!split) {
            source.owner = new_owner; source.motion.land_on_arrival = false; source.raid_destination.reset();
            if (impl_->actor_records.contains(id)) move(id, impl_->actor_records.at(id).container);
            for (const auto& member : source.members) move(member.id, id);
        } else {
            // A part of the fleet leaves it for a new fleet of the new owner, in the same place and on the same way.
            const auto target = impl_->next_id++;
            Fleet fleet{target, new_owner, source.orbit, {}, source.orbit_slot};
            fleet.motion = source.motion; fleet.motion.land_on_arrival = false;
            std::vector<FleetMember> kept;
            for (const auto& member : source.members) (carriers.contains(member.id) ? fleet.members : kept).push_back(member);
            source.members = std::move(kept);
            if (fleet.motion.transit) std::erase_if(fleet.motion.transit->packed, [&](const auto packed) { return !carriers.contains(packed); });
            if (source.motion.transit) std::erase_if(source.motion.transit->packed, [&](const auto packed) { return carriers.contains(packed); });
            impl_->insert(fleet); ++impl_->live_object_count;
            impl_->record_fleet_shell(target, new_owner, fleet.orbit);
            impl_->declare_fresh_fleet_blocker(target);
            emit(GalacticEventKind::fleet_created, target, fleet.orbit);
            for (const auto& member : fleet.members) {
                emit(GalacticEventKind::member_detached, member.id, id);
                move(member.id, target);
                emit(GalacticEventKind::member_attached, member.id, target);
            }
            impl_->refresh_fleet_combat_skip(target);
        }
        impl_->refresh_fleet_combat_skip(id);
    }
    if (!taken.empty()) {
        impl_->population_stale = true;
        impl_->invalidate_observer_projection();
        impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
        impl_->dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
        impl_->dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
        if (impl_->setup.movement) impl_->dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    }
    impl_->snapshot = impl_->publish_native_snapshot(std::move(events));
    return core::Result<bool>::success(true);
}
core::Result<bool> GalacticSession::grant_black_market_item(PlayerId player, std::uint32_t item) {
    if (impl_->failed) return fail<bool>(diagnostic_codes::invalid_setup, "black-market grant requires a live session");
    auto& state = impl_->economy_corruption;
    if (!state || native_shadow()) return core::Result<bool>::success(false);
    const auto holder = std::find_if(state->players.begin(), state->players.end(),
        [&](auto& row) { return row.player == player; });
    if (holder == state->players.end()
        || std::none_of(state->items.begin(), state->items.end(), [&](const auto& row) { return row.id == item; }))
        return core::Result<bool>::success(false);
    if (holder->unlocks.insert(item).second) {
        impl_->dirty[static_cast<std::size_t>(StateSection::economy_corruption)] = true;
        impl_->refresh_snapshot();
    }
    return core::Result<bool>::success(true);
}
void GalacticSession::finish_conflict_frame_timer() {
    if (impl_->clock.pause_depth) return;
    ++impl_->clock.galactic_frame;
    impl_->expire_technology_prices();
    impl_->expire_income_blockers();
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
}
core::Result<void> GalacticSession::adjust_conflict_pause(bool begin) {
    // WGM-05/06, WGT-02: the conflict service owns one nested pause, independent of
    // player pauses. A player may already have consumed that level with ResumeGalaxy.
    if (begin && impl_->clock.pause_depth == std::numeric_limits<std::uint32_t>::max())
        return fail<void>(diagnostic_codes::resource_limit, "conflict pause depth overflow");
    if (begin) ++impl_->clock.pause_depth;
    else if (impl_->clock.pause_depth) --impl_->clock.pause_depth;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::story_toggle_pause(const bool pending_local_conflict) {
    auto& galaxy_clock = impl_->clock;
    const bool multiplayer = impl_->multiplayer_flag();
    const std::uint32_t protected_pause = pending_local_conflict ? 1U : 0U;
    const bool paused = multiplayer ? galaxy_clock.pause_depth > protected_pause : galaxy_clock.pause_depth != 0;
    if (paused) {
        if (multiplayer) galaxy_clock.pause_depth = protected_pause;
        else --galaxy_clock.pause_depth;
    } else {
        if (galaxy_clock.pause_depth == std::numeric_limits<std::uint32_t>::max())
            return fail<void>(diagnostic_codes::resource_limit, "story pause depth overflow");
        ++galaxy_clock.pause_depth;
    }
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<bool> GalacticSession::story_set_pause(const bool pause, const bool pending_local_conflict) {
    auto& galaxy_clock = impl_->clock;
    // A pending battle's (or an open summary's) level is never the story's to take.
    if (!pause && galaxy_clock.pause_depth <= (pending_local_conflict ? 1U : 0U)) return core::Result<bool>::success(false);
    if (pause && galaxy_clock.pause_depth == std::numeric_limits<std::uint32_t>::max())
        return fail<bool>(diagnostic_codes::resource_limit, "story pause depth overflow");
    if (pause) ++galaxy_clock.pause_depth;
    else --galaxy_clock.pause_depth;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return core::Result<bool>::success(true);
}
core::Result<void> GalacticSession::reserve_conflict_entities(EntityId first_free) {
    if (!first_free || !impl_->next_id || first_free < impl_->next_id)
        return fail<void>(diagnostic_codes::invalid_setup, "conflict reservation rewinds the shared allocator");
    impl_->next_id = first_free;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return core::Result<void>::success();
}
void GalacticSession::publish_conflict_events(std::span<const GalacticEvent> incoming) {
    if (incoming.empty()) return;
    std::vector<GalacticEvent> events(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
    events.insert(events.end(), incoming.begin(), incoming.end());
    impl_->snapshot = impl_->make_snapshot(std::move(events));
}

std::uint64_t GalacticSession::completed_tick() const noexcept { return impl_->completed_tick; }
GalacticClock GalacticSession::clock() const noexcept {
    auto result = impl_->clock;
    result.session_tick = impl_->completed_tick;
    return result;
}
EntityId GalacticSession::next_entity_id() const noexcept { if (const auto* shadow = native_shadow()) return shadow->next_entity_id(); return impl_->next_id; }
const std::optional<VictoryState>& GalacticSession::victory() const noexcept { return impl_->victory; }
bool GalacticSession::multiplayer() const noexcept { return impl_->multiplayer_flag(); }
const GalacticSetup& GalacticSession::setup() const noexcept { return impl_->setup; }
std::span<const Seat> GalacticSession::seats() const noexcept { return impl_->seats; }
const std::optional<SeatControlState>& GalacticSession::seat_control() const noexcept { return impl_->seat_control; }
bool GalacticSession::human_took_over(const PlayerId player) const { return impl_->human_took_over(player); }
math::Fixed GalacticSession::credit_multiplier(const PlayerId player) const { return impl_->credit_multiplier(player); }
math::Fixed GalacticSession::credit_factor(const PlayerId player, const math::Fixed ai_factor) const {
    return impl_->human_took_over(player) ? math::Fixed::from_raw(math::Fixed::scale) : ai_factor;
}
PlayerId battle_player_team(const std::span<const Seat> seats, const PlayerId invader, const PlayerId defender) noexcept {
    const auto human_side = [&](const PlayerId player) {
        const auto found = std::find_if(seats.begin(), seats.end(), [&](const auto& seat) {
            return seat.kind == SeatKind::human && seat.active && seat.player == player;
        });
        return found == seats.end() ? HumanSideId{} : found->human_side_id;
    };
    const auto invader_side = human_side(invader), defender_side = human_side(defender);
    return defender_side != 0 && (invader_side == 0 || defender_side < invader_side) ? defender : invader;
}
core::Result<void> GalacticSession::begin_battle_roles(const EntityId conflict, const PlayerId invader, const PlayerId defender,
    const std::uint64_t started_tick, const std::uint64_t deadline_tick, const std::optional<std::uint64_t> ready_deadline_tick) {
    if (!impl_->seat_control) return core::Result<void>::success();
    if (impl_->seat_control->battle || conflict == 0 || invader == defender || deadline_tick < started_tick)
        return fail<void>(diagnostic_codes::invalid_setup, "battle role context is already active or invalid");
    // D11: every active human seat whose faction is neither fighter chooses a side; a seat of a fighting faction is in the battle.
    BattleRoleChoice choice;
    choice.conflict = conflict; choice.started_tick = started_tick; choice.deadline_tick = deadline_tick;
    for (const auto& seat : impl_->seats)
        if (seat.kind == SeatKind::human && seat.active && seat.player != invader && seat.player != defender)
            choice.joins.push_back({seat.seat_id, BattleJoinSide::stay_out}); // #9635: stays out from the first tick, in every room
    // #8449: open the multiplayer gate for fighting seats. Joiners are added when their choices resolve.
    if (ready_deadline_tick) {
        for (const auto& seat : impl_->seats)
            if (seat.kind == SeatKind::human && seat.active && (seat.player == invader || seat.player == defender))
                choice.ready.push_back({seat.seat_id, false});
        choice.ready_deadline_tick = *ready_deadline_tick; choice.ready_resolved = false;
        // A battle without a human fighter (nothing to load) holds the window for the bystanders until the join countdown
        // (capped at the readiness time), as the join countdown did before #9635; resolve_battle_ready closes it earlier
        // when every bystander chose to watch.
        if (choice.ready.empty()) choice.ready_deadline_tick = std::min(*ready_deadline_tick, std::max(started_tick, deadline_tick));
    }
    if (choice.joins.empty() && choice.ready.empty()) return core::Result<void>::success();
    std::sort(choice.joins.begin(), choice.joins.end(), [](const BattleJoin& left, const BattleJoin& right) { return left.seat < right.seat; });
    std::sort(choice.ready.begin(), choice.ready.end(), [](const BattleReady& left, const BattleReady& right) { return left.seat < right.seat; });
    // #9635: every uninvolved seat already stays out, so no row is open and the roles are decided at once in a room with the
    // readiness gate (every multi-human launch); the seats switch between stay_out and spectate (or join a side) until that gate
    // resolves, which is the tactical start. A room without the gate has no gate to hold: its roles resolve on the next tick,
    // and that resolution (the tactical start) closes the window the same way.
    choice.resolved = ready_deadline_tick.has_value() || choice.joins.empty();
    // The player team (the friendly side), decided from the agreed roster alone.
    choice.first_player = battle_player_team(impl_->seats, invader, defender);
    choice.second_player = choice.first_player == invader ? defender : invader;
    impl_->seat_control->battle = std::move(choice);
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    std::vector<GalacticEvent> events;
    if (impl_->snapshot) events.assign(impl_->snapshot->events().begin(), impl_->snapshot->events().end());
    impl_->snapshot = impl_->make_snapshot(std::move(events));
    return core::Result<void>::success();
}
bool GalacticSession::resolve_battle_roles(const std::uint64_t tick, const BattleJoinSide deadline_side) {
    if (!impl_->seat_control || !impl_->seat_control->battle || impl_->seat_control->battle->resolved) return false;
    auto& battle = *impl_->seat_control->battle;
    // A seat that left (or never returned) has nothing to decide; the rest decide, or the deadline decides for them.
    const bool undecided = std::any_of(battle.joins.begin(), battle.joins.end(), [&](const BattleJoin& join) {
        if (join.side != BattleJoinSide::pending) return false;
        const auto seat = std::find_if(impl_->seats.begin(), impl_->seats.end(), [&](const Seat& row) { return row.seat_id == join.seat; });
        return seat != impl_->seats.end() && seat->active;
    });
    if (undecided && tick < battle.deadline_tick) return false;
    // O1: the one agreed default for a seat that has not chosen (battle_join_deadline_default); pending is never a decision.
    const auto decided = deadline_side == BattleJoinSide::pending ? battle_join_deadline_default : deadline_side;
    for (auto& join : battle.joins) if (join.side == BattleJoinSide::pending) join.side = decided;
    // Add only humans who chose to control a side, in canonical seat order.
    if (!battle.ready_resolved) {
        for (const auto& join : battle.joins) {
            if (join.side != BattleJoinSide::first && join.side != BattleJoinSide::second) continue;
            const auto seat = std::find_if(impl_->seats.begin(), impl_->seats.end(), [&](const Seat& row) { return row.seat_id == join.seat; });
            if (seat != impl_->seats.end() && seat->active) battle.ready.push_back({join.seat, false});
        }
        std::sort(battle.ready.begin(), battle.ready.end(), [](const BattleReady& a, const BattleReady& b) { return a.seat < b.seat; });
    }
    battle.resolved = true;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return true;
}
bool GalacticSession::resolve_battle_ready(const std::uint64_t tick) {
    if (!impl_->seat_control || !impl_->seat_control->battle) return false;
    auto& battle = *impl_->seat_control->battle;
    if (!battle.resolved || battle.ready_resolved) return false;
    // A seat that left (or never returned) has nothing to report; the rest report, or the deadline decides for them.
    const bool waiting = std::any_of(battle.ready.begin(), battle.ready.end(), [&](const BattleReady& row) {
        if (row.ready) return false;
        const auto seat = std::find_if(impl_->seats.begin(), impl_->seats.end(), [&](const Seat& value) { return value.seat_id == row.seat; });
        return seat != impl_->seats.end() && seat->active;
    });
    if (waiting && tick < battle.ready_deadline_tick) return false;
    const auto seat_active = [&](const SeatId id) {
        const auto seat = std::find_if(impl_->seats.begin(), impl_->seats.end(), [&](const Seat& value) { return value.seat_id == id; });
        return seat != impl_->seats.end() && seat->active;
    };
    if (!waiting && tick < battle.ready_deadline_tick
        && std::none_of(battle.ready.begin(), battle.ready.end(), [&](const BattleReady& row) { return seat_active(row.seat); })) {
        // #9635: no fighter's view to wait for (an AI-only battle): the bystanders keep their choice until the countdown ends,
        // or until every bystander chose to watch (then there is nothing left to wait for).
        std::size_t bystanders = 0, watching = 0;
        for (const auto& join : battle.joins) {
            if (!seat_active(join.seat)) continue;
            ++bystanders; if (join.side == BattleJoinSide::spectate) ++watching;
        }
        if (bystanders && bystanders != watching) return false;
    }
    battle.ready_resolved = true;
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
    return true;
}
bool GalacticSession::battle_ready_pending() const noexcept {
    return impl_->seat_control && impl_->seat_control->battle && impl_->seat_control->battle->resolved
        && !impl_->seat_control->battle->ready_resolved;
}
void GalacticSession::end_battle_roles() {
    if (!impl_->seat_control || !impl_->seat_control->battle) return;
    impl_->seat_control->battle.reset();
    impl_->dirty[static_cast<std::size_t>(StateSection::session)] = true;
    impl_->refresh_snapshot();
}
const PlanetGraph* GalacticSession::graph() const noexcept { return impl_->graph ? &*impl_->graph : nullptr; }
std::size_t GalacticSession::pending_command_count() const noexcept { return impl_->pending.size(); }
std::span<const GameCommand> GalacticSession::executed_commands() const noexcept { return impl_->executed; }

GalacticReplay GalacticSession::record() const {
    // The replay format numbers its journal from 1; after a history rebase the window follows the dropped entries (#4058).
    GalacticReplay replay{impl_->setup, impl_->completed_tick, impl_->executed, impl_->native_effects, native_authors()};
    for (auto& effect : replay.native_effects) effect.sequence -= impl_->native_dropped;
    return replay;
}
std::shared_ptr<const GalacticSnapshot> GalacticSession::snapshot() const noexcept {
    if (impl_->control_handler.notice_view) return impl_->control_handler.notice_view;
    if (const auto* shadow = native_shadow()) return shadow->snapshot();
    return impl_->snapshot;
}
void GalacticSession::begin_snapshot_batch() noexcept { impl_->begin_snapshot_batch(); }
void GalacticSession::end_snapshot_batch() { impl_->end_snapshot_batch(); }
void GalacticSession::begin_tick_scope() noexcept { impl_->begin_tick_scope(); }
void GalacticSession::end_tick_scope(const PartitionExecutor* executor) { impl_->end_tick_scope(executor); }
std::shared_ptr<const GalacticSnapshot> GalacticSession::view_snapshot(ObserverViewContext view) const {
    if (!view.player || !impl_->observer || !std::binary_search(impl_->observer->human_observers.begin(), impl_->observer->human_observers.end(), view.player)) return {};
    if (view.player == impl_->observer->solo_reference_human) {
        // Not for use inside a tick scope: a snapshot published there is lean (no forecast, previous offer rows), and this path
        // shares its columns. Callers read after the step, when the scope has closed.
        // The completed solo snapshot already publishes this reference human's
        // offers, forecast and services. Share those immutable columns; only its
        // all-player observation rows need the explicit private-view filter.
        auto& cache = impl_->view_publications[view.player];
        if (!cache.observer_projection || cache.observer_projection_generation != impl_->snapshot->observer_input_generation()) {
            auto observations = std::make_shared<std::vector<ObservedPlanet>>();
            observations->reserve(impl_->observer->planets.size());
            for (const auto& row : impl_->snapshot->observations())
                if (row.player == view.player) observations->push_back(row);
            cache.observer_projection = std::move(observations);
            cache.observer_projection_generation = impl_->snapshot->observer_input_generation();
        }
        NativeSnapshotChanges projection;
        projection.observations = cache.observer_projection;
        return GalacticSnapshot::native_view(impl_->snapshot, std::move(projection));
    }
    return impl_->make_snapshot(std::vector<GalacticEvent>(impl_->snapshot->events().begin(), impl_->snapshot->events().end()), nullptr, view);
}

core::Result<bool> GalacticSession::set_planet_access(PlanetId planet, bool restricted,
    std::optional<bool> local_revealed) {
    if (!impl_->planet_access) return fail<bool>(diagnostic_codes::invalid_setup, "planet access owner is absent");
    const auto& rows = impl_->planet_access->planets;
    const auto at = std::lower_bound(rows.begin(), rows.end(), planet, [](const auto& row, auto id) { return row.planet < id; });
    if (at == rows.end() || at->planet != planet) return fail<bool>(diagnostic_codes::invalid_setup, "unknown planet access identity");
    const PlanetAccess value{planet, restricted, local_revealed, at->invasion_disabled};
    if (*at == value) return core::Result<bool>::success(false);
    if (impl_->planet_access->generation == std::numeric_limits<std::uint64_t>::max())
        return fail<bool>(diagnostic_codes::invalid_setup, "planet access generation exhausted");
    auto next = std::make_shared<PlanetAccessState>(*impl_->planet_access);
    next->planets[static_cast<std::size_t>(at - rows.begin())] = value; ++next->generation;
    impl_->planet_access = std::move(next);
    impl_->dirty[static_cast<std::size_t>(StateSection::planet_access)] = true;
    impl_->invalidate_observer_projection();
    impl_->refresh_snapshot();
    return core::Result<bool>::success(true);
}
core::Result<bool> GalacticSession::set_planet_invasion(const PlanetId planet, const bool enabled) {
    if (!impl_->planet_access) return fail<bool>(diagnostic_codes::invalid_setup, "planet access owner is absent");
    const auto& rows = impl_->planet_access->planets;
    const auto at = std::lower_bound(rows.begin(), rows.end(), planet, [](const auto& row, auto id) { return row.planet < id; });
    if (at == rows.end() || at->planet != planet) return fail<bool>(diagnostic_codes::invalid_setup, "unknown planet access identity");
    if (at->invasion_disabled != enabled) return core::Result<bool>::success(false);
    // The generation stays: it versions the AI's access inputs, and the AI does not read this flag.
    auto next = std::make_shared<PlanetAccessState>(*impl_->planet_access);
    next->planets[static_cast<std::size_t>(at - rows.begin())].invasion_disabled = !enabled;
    impl_->planet_access = std::move(next);
    impl_->dirty[static_cast<std::size_t>(StateSection::planet_access)] = true;
    impl_->invalidate_observer_projection();
    impl_->refresh_snapshot();
    return core::Result<bool>::success(true);
}
core::Result<void> GalacticSession::restore_planet_access(std::span<const std::uint8_t> bytes) {
    auto restored = detail::decode_planet_access(bytes);
    if (!restored || !impl_->planet_access || restored->planets.size() != impl_->planets.size())
        return fail<void>(diagnostic_codes::invalid_setup, "invalid planet access state");
    std::size_t index{};
    for (const auto& [id, handle] : impl_->planets) {
        static_cast<void>(handle);
        if (restored->planets[index++].planet != id)
            return fail<void>(diagnostic_codes::invalid_setup, "planet access identity table differs");
    }
    impl_->planet_access = std::make_shared<const PlanetAccessState>(std::move(*restored));
    impl_->dirty[static_cast<std::size_t>(StateSection::planet_access)] = true;
    impl_->invalidate_observer_projection();
    impl_->refresh_snapshot();
    return core::Result<void>::success();
}

void GalacticSession::set_timeline_service(TimelineService service) { impl_->timeline_service = std::move(service); }
void GalacticSession::set_pre_mode_service(PreModeService service) { impl_->pre_mode_service = std::move(service); }
void GalacticSession::scramble_storage_for_testing() { impl_->rebuild(true); }

} // namespace eawr::sim::galactic
