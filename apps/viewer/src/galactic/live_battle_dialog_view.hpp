#pragma once

#include "battle_click_state.hpp"
#include "battle_dialog_model.hpp"
#include "battle_seat_view.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/platform/live_game_session.hpp"

namespace eawr::viewer::galactic {
// Only acknowledge an actually published result. A result can occupy both
// slots after auto-resolve; closing its one summary dismisses both copies.
inline bool acknowledge_battle_summary(BattleSummaryAcknowledgements& acknowledged,
    const platform::LiveGameFrame& frame, std::uint64_t conflict) {
    if (!conflict) return false;
    bool found = false;
    if (frame.result && frame.result->conflict == conflict) {
        acknowledged.returned = conflict; found = true;
    }
    if (frame.auto_resolve_outcome && frame.auto_resolve_outcome->result.conflict == conflict) {
        acknowledged.automatic = conflict; found = true;
    }
    return found;
}
// WBF-45 / WGP-34: the losses of one played battle as its own tally counted them, every scored object destroyed in it (the
// ones its map or scripts placed and the craft its ships launched included), with the battle's local and enemy players.
// The campaign's persistent casualties are only the part of that tally that came from the galaxy.
struct BattleTally {
    std::uint64_t conflict{};
    std::uint32_t local{};
    std::vector<std::uint32_t> enemies;
    std::vector<CampaignRecordEntry> record;
};
struct LiveBattleDialogNames {
    std::function<std::string(std::uint64_t)> planet;
    std::function<BattleDialogSide(sim::galactic::PlayerId)> side;
    std::function<std::string(sim::galactic::TypeId)> force;
    std::function<std::string(sim::galactic::TypeId)> original_type;
    // WGUI-176: Icon_Name and Tactical_Health of a force's type, for the pending shell's centre graphs.
    std::function<std::string(sim::galactic::TypeId)> force_icon;
    std::function<std::optional<float>(sim::galactic::TypeId)> force_health;
    std::function<std::string(sim::tactical::TypeId)> tactical_type;
    std::function<CampaignResultType(std::string_view)> type;
    std::function<std::string(sim::galactic::PlayerId, bool)> space_picture;
    std::function<std::optional<CampaignBounty>(std::uint64_t, sim::galactic::PlayerId)> bounty;
    std::function<const BattleTally*(std::uint64_t)> tally; // the played battle's own tally of a conflict, when the view kept one
};

// A result is immutable until the live owner publishes another result or the
// metadata/local observer changes. Comparing the copied publication does not
// allocate; only a changed publication retains a new copy.
class LiveBattleSummaryPublication final {
public:
    bool reuse(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, BattleSummaryAcknowledgements acknowledged, std::uint64_t metadata,
        const campaign::ConflictRecord* fallback = nullptr) {
        // #10803: an open join is a view of the current tick (countdown, side buttons, closing), never a retained summary.
        // Without this an earlier battle's result froze a later battle's join prompt as it opened.
        if (frame.battle_join && (platform::battle_join_open(frame)
                || std::find(frame.battle_join->pending.begin(), frame.battle_join->pending.end(), seat) != frame.battle_join->pending.end())) {
            valid_ = false; return false;
        }
        const auto* context = frame.result_conflict ? frame.result_conflict.get() : fallback;
        const bool tactical = frame.result && context && frame.result->conflict == context->id
            && !acknowledged.contains(frame.result->conflict);
        const bool automatic = frame.auto_resolve_outcome && !acknowledged.contains(frame.auto_resolve_outcome->result.conflict);
        if (frame.pending_conflict || (!tactical && !automatic)) { valid_ = false; return false; }
        if (valid_ && result_ == frame.result && outcome_ == frame.auto_resolve_outcome && invasion_ == frame.invasion_offer
            && ((!context && !context_) || (context && context_ && *context_ == *context))
            && seat_ == seat && local_ == local && acknowledged_ == acknowledged
            && metadata_ == metadata && active_ == frame.conflict && available_ == frame.tactical_available
            && refusal_ == frame.tactical_refusal && refusal_code_ == frame.tactical_refusal_code) return true;
        valid_ = true; result_ = frame.result; outcome_ = frame.auto_resolve_outcome; invasion_ = frame.invasion_offer;
        if (context) context_ = *context; else context_.reset();
        seat_ = seat; local_ = local; acknowledged_ = acknowledged; metadata_ = metadata;
        active_ = frame.conflict; available_ = frame.tactical_available;
        refusal_ = frame.tactical_refusal; refusal_code_ = frame.tactical_refusal_code;
        ++builds_; return false;
    }
    [[nodiscard]] std::uint64_t builds() const noexcept { return builds_; }
private:
    std::optional<campaign::BattleResult> result_;
    std::shared_ptr<const platform::LiveAutoResolveOutcome> outcome_;
    std::shared_ptr<const campaign::ObservedInvasionOffer> invasion_;
    std::optional<campaign::ConflictRecord> context_;
    std::shared_ptr<const campaign::ConflictRecord> active_;
    std::string refusal_, refusal_code_;
    bool available_{};
    sim::galactic::SeatId seat_{};
    sim::galactic::PlayerId local_{};
    BattleSummaryAcknowledgements acknowledged_;
    std::uint64_t metadata_{}, builds_{};
    bool valid_{};
};
// Only the prompt may supply the ticket. Reading the latest frame here checks admission, never re-polls the exchange.
[[nodiscard]] inline std::optional<platform::LiveGameOrder> drawn_battle_order(const platform::LiveGameFrame& frame,
    sim::galactic::SeatId seat, std::uint64_t conflict, bool tactical, const BattleDialogView* drawn,
    const campaign::ForecastTicket* displayed = nullptr) {
    if (drawn && drawn->conflict != conflict) drawn = nullptr;
    if (drawn && drawn->pending_multiplayer) return platform::battle_choice_order(frame, seat, conflict, tactical, {});
    if (!tactical && drawn && drawn->forecast_waiting) return std::nullopt;
    auto ticket = drawn ? drawn->forecast : nullptr;
    if (!tactical && drawn && displayed && ticket) {
        if (*displayed) ticket = *displayed;
        else if (frame.pending_conflict && frame.pending_conflict->conflict.id == conflict && frame.pending_conflict->forecast) {
            ticket = frame.pending_conflict->forecast();
            if (!ticket) return std::nullopt;
        }
    }
    return platform::battle_choice_order(frame, seat, conflict, tactical, std::move(ticket));
}

// Pending/progress content is retained between immutable owner publications.
class LivePendingBattlePublication final {
public:
    [[nodiscard]] std::string_view forecast_status() const {
        if (!pending_ || !pending_->forecast) return "off";
        if (!ticket_) return "waiting";
        using Status = campaign::AutoResolveForecast::Status;
        switch (ticket_->status) {
        case Status::original: return "original";
        case Status::forced: return "forced";
        case Status::story: return "story";
        case Status::land: return "land";
        case Status::fallback: return "fallback";
        case Status::ready: return "ready";
        case Status::unavailable: return "unavailable";
        }
        return "unavailable";
    }
    bool reuse(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t metadata) {
        if (!frame.pending_conflict) { pending_.reset(); ticket_.reset(); return false; }
        // The exchange can finish while the owner is paused on this same publication.
        const auto ticket = frame.pending_conflict->forecast ? frame.pending_conflict->forecast() : nullptr;
        std::uint64_t response{};
        for (const auto& row : frame.battle_choice_responses)
            if (row.seat == seat && row.conflict == frame.pending_conflict->conflict.id) response = row.revision;
        if (ticket_ == ticket && pending_ == frame.pending_conflict && tick_ == frame.session_tick && response_ == response
            && seat_ == seat && local_ == local && metadata_ == metadata && available_ == frame.tactical_available
            && refusal_ == frame.tactical_refusal && code_ == frame.tactical_refusal_code) return true;
        ticket_ = ticket;
        pending_ = frame.pending_conflict; tick_ = frame.session_tick; response_ = response;
        seat_ = seat; local_ = local; metadata_ = metadata; available_ = frame.tactical_available;
        refusal_ = frame.tactical_refusal; code_ = frame.tactical_refusal_code;
        return false;
    }
private:
    campaign::ForecastTicket ticket_;
    std::shared_ptr<const campaign::PendingConflictView> pending_;
    sim::galactic::SeatId seat_{};
    sim::galactic::PlayerId local_{};
    std::uint64_t tick_{}, response_{}, metadata_{};
    std::string refusal_, code_;
    bool available_{};
};

// #5508: the planet whose radar blip flashes for a pending battle, 0 when none. Same audience as the pending alert
// (WGM-173): a solo conflict the local player is not part of resolves instantly and never alerts.
[[nodiscard]] inline sim::galactic::PlanetId pending_battle_radar_planet(const platform::LiveGameFrame& frame,
    sim::galactic::PlayerId local) {
    if (!frame.pending_conflict) return 0;
    const auto& entry = frame.pending_conflict->conflict;
    // #8300: a player who is not in the fight gets no alert for it, in multiplayer too.
    return local == entry.defender || local == entry.invader ? entry.planet : 0;
}
// #8823: the fighting side whose result a seat reads. A seat of a fighting faction reads its own; a seat whose faction takes
// no part in the fight and joined a side (D11/D12) reads that side's result, so it sees the same scoreboard the side's own
// players see. Any other seat (a bystander, a seat with no battle player) keeps `local`. Presentation only.
[[nodiscard]] inline sim::galactic::PlayerId result_perspective(const campaign::ConflictRecord& entry,
    const sim::galactic::SeatId seat, const sim::galactic::PlayerId local) {
    if (local == entry.invader || local == entry.defender) return local;
    const auto binding = std::find_if(entry.seats.begin(), entry.seats.end(), [&](const auto& row) { return row.seat == seat; });
    if (binding == entry.seats.end() || (binding->player != entry.invader && binding->player != entry.defender)) return local;
    return binding->player;
}
// Pure projection of the same publication used by command validation. Summary
// acknowledgement is presentation state, never a parent ResumeGalaxy command.
[[nodiscard]] inline BattleDialogView live_battle_dialog_view(const platform::LiveGameFrame& frame,
    sim::galactic::SeatId seat, sim::galactic::PlayerId local, BattleSummaryAcknowledgements acknowledged,
    const LiveBattleDialogNames& names, bool tactical_available = false,
    const campaign::ConflictRecord* returned_conflict = nullptr) {
    if (frame.result_conflict) returned_conflict = frame.result_conflict.get();
    BattleDialogView view;
    // D11: a seat whose faction is not in the active battle chooses a side before it starts.
    // #8821: while the join is open nobody loads the battle, so every other active human seat (a fighter, or a seat that
    // already chose) sees the same panel without buttons: "waiting for players to choose a side" and the countdown.
    const bool join_open = platform::battle_join_open(frame);
    const bool join_pending = frame.battle_join && frame.conflict && frame.battle_join->conflict == frame.conflict->id
        && std::find(frame.battle_join->pending.begin(), frame.battle_join->pending.end(), seat) != frame.battle_join->pending.end();
    bool join_waiting = false;
    if (join_open && !join_pending && frame.latest) {
        const auto seats = frame.latest->seats();
        const auto row = std::find_if(seats.begin(), seats.end(), [seat](const auto& value) { return value.seat_id == seat; });
        join_waiting = row != seats.end() && row->active && row->kind == sim::galactic::SeatKind::human;
    }
    if (join_pending || join_waiting) {
        const auto& join = *frame.battle_join;
        const auto& entry = *frame.conflict;
        view.join = true; view.conflict = join.conflict; view.phase = BattleDialogPhase::choice;
        view.choice_ready = true; view.pending_multiplayer = true; view.pending_visible = true;
        view.pending_land = entry.layer == campaign::BattleLayer::land;
        view.planet = names.planet(entry.planet);
        view.join_sides = {names.side(join.first_player), names.side(join.second_player)};
        // WGUI-176 centre graphs: per side, the unit count and the best ship, from the conflict's own forces.
        std::array<std::optional<float>, 2> best_health;
        for (const auto& force : entry.forces) {
            const std::size_t index = force.owner == join.first_player ? 0U : force.owner == join.second_player ? 1U : 2U;
            if (index == 2U) continue;
            ++view.join_sides[index].units;
            const auto icon = names.force_icon ? names.force_icon(force.type) : std::string{};
            if (icon.empty()) continue;
            const auto health = names.force_health ? names.force_health(force.type) : std::nullopt;
            const bool better = view.join_sides[index].best_icon.empty()
                || (health && (!best_health[index] || *health > *best_health[index]));
            if (better) { view.join_sides[index].best_icon = icon; if (health) best_health[index] = health; }
        }
        // Whole seconds left of the agreed deadline (session ticks); the session applies the default at the deadline.
        constexpr std::uint64_t fps = sim::galactic::galactic_frames_per_second;
        // #9635: a seat that stays out has nothing to wait for, so only a legacy row (saved before it) still counts down.
        if (!join.resolved)
            view.pending_countdown = join.deadline_tick > frame.session_tick
                ? (join.deadline_tick - frame.session_tick + fps - 1) / fps : 0U;
        if (frame.latest && frame.latest->seat_control() && frame.latest->seat_control()->battle) {
            const auto& rows = frame.latest->seat_control()->battle->joins;
            const auto row = std::find_if(rows.begin(), rows.end(), [seat](const auto& value) { return value.seat == seat; });
            if (row != rows.end()) {
                view.join_spectating = row->side == sim::galactic::BattleJoinSide::spectate;
                view.response_revision = static_cast<std::uint64_t>(row->side) + 1;
            }
        }
        view.join_sides_allowed = platform::battle_join_order(frame, seat, join.conflict, true).has_value();
        view.join_allowed = view.join_sides_allowed
            || platform::battle_join_order(frame, seat, join.conflict, sim::galactic::BattleJoinSide::spectate).has_value();
        // #9966: the session refuses a fighting join from its deadline tick on (same published tick, so every peer agrees).
        view.join_closed = !join_waiting && frame.session_tick >= join.deadline_tick;
        view.join_waiting = join_waiting;
        return view;
    }
    const auto* admission = frame.pending_conflict ? &frame.pending_conflict->conflict : frame.conflict.get();
    // #8822 row 9: a seat that joined a side is in the fight through its battle player, whatever its galactic faction is.
    const auto battle_side = battle_seat_view(frame, seat);
    const bool in_admission = admission && (local == admission->invader || local == admission->defender
        || (battle_side.enter && (battle_side.view_player == admission->invader || battle_side.view_player == admission->defender)));
    if (in_admission) {
        view.tactical_refusal = frame.tactical_refusal;
        view.tactical_refusal_code = frame.tactical_refusal_code;
    }
    // `viewer` is the side whose view the dialog shows: the local faction, or (#8823) the side a joiner commands.
    const auto describe = [&](std::uint64_t planet, sim::galactic::PlayerId defender, sim::galactic::PlayerId invader,
                               bool passive = false, sim::galactic::PlayerId viewer = 0) {
        if (viewer == 0) viewer = local;
        view.involved = viewer == defender || viewer == invader;
        view.local_invader = viewer == invader;
        view.passive = passive && !view.involved;
        const bool progress_observer = !view.involved && frame.auto_resolve_progress
            && admission && frame.auto_resolve_progress->conflict == admission->id;
        if (!progress_observer) view.planet = names.planet(planet);
        if (view.involved || view.passive) view.sides = {names.side(defender), names.side(invader)};
    };
    if (frame.pending_conflict) {
        const auto& pending = *frame.pending_conflict;
        const auto& entry = pending.conflict;
        // WGM-178: only the space initializer has the multiplayer bypass.
        // Read the pinned campaign mode; a live human-seat count is not that mode.
        const bool multiplayer = frame.latest && frame.latest->victory() && frame.latest->victory()->context.multiplayer;
        // WST-128: a linked battle that starts once loaded opens no battle-pending dialog; its load follows at once.
        // A multiplayer game keeps the prompt, where its sides vote.
        if (!multiplayer && campaign::linked_battle_starts_when_loaded(entry)) return {};
        if (entry.layer == campaign::BattleLayer::space && frame.auto_resolve_progress
            && frame.auto_resolve_progress->conflict == entry.id && multiplayer) return {};
        // WAR-02/WGM-173: a solo conflict the local player is not part of resolves instantly and bypasses the
        // pending alert and the progress dialog; nothing opens for it. In multiplayer a player who is not in the fight
        // gets no answerable prompt (owner rule 2026-11-23, #8300): the fighting humans alone decide the vote. It sees
        // the same panel without buttons instead (owner rule 2026-11-24, #8353), while a human side is voting (the
        // session publishes its alert for that player only then), and the passive progress dialog of a fight that is
        // being auto-resolved (WAR-66/67).
        const bool progress_for_conflict = frame.auto_resolve_progress && frame.auto_resolve_progress->conflict == entry.id;
        const bool passive_prompt = multiplayer && !progress_for_conflict && pending.alert && pending.alert->local == local
            && local != entry.defender && local != entry.invader;
        if (local != entry.defender && local != entry.invader && !passive_prompt && !(multiplayer && progress_for_conflict))
            return {};
        view.conflict = entry.id;
        view.pending_land = entry.layer == campaign::BattleLayer::land;
        view.pending_multiplayer = multiplayer;
        view.solo_story_link = !multiplayer && !entry.linked_mission_options.empty();
        describe(entry.planet, entry.defender, entry.invader, passive_prompt);
        view.phase = BattleDialogPhase::choice;
        view.choice_ready = pending.choice_ready && !view.passive;
        view.land_prompt = pending.land.active;
        if (view.involved) show_tactical_refusal(view, frame.tactical_refusal);
        for (const auto& response : frame.battle_choice_responses)
            if (response.conflict == entry.id && response.seat == seat) {
                view.response_revision = response.revision;
                view.forecast_changed = !view.passive && response.refusal_key == campaign::forecast_changed.key;
                if (!view.passive && !view.forecast_changed) view.refusal = response.refusal; // #8451: a bystander's panel has no advisor refusal
            }
        view.pending_retreat = pending.retreat;
        // DEV-43: the room's agreed rule, read from the session's own refusal (the session decides from the agreed setup).
        view.pending_retreat_room_rule = pending.retreat.refusal != campaign::PendingRetreatRefusal::room_off;
        if (pending.retreat.source) {
            const auto blocker = std::find_if(entry.forces.begin(), entry.forces.end(),
                [&](const auto& force) { return force.id == pending.retreat.source; });
            if (blocker != entry.forces.end()) view.pending_retreat_source = names.force(blocker->type);
        }
        view.tactical_available = tactical_available;
        view.fight_allowed = !view.passive && platform::battle_choice_order(frame, seat, entry.id, true).has_value();
        view.auto_allowed = !view.passive && platform::battle_choice_order(frame, seat, entry.id, false).has_value();
        view.single_button = pending.arbitration.forced_tactical;
        if (pending.alert && pending.alert->local == local) {
            view.pending_visible = pending.alert->visible;
            view.single_button = pending.alert->single_button;
            view.waiting_for_opponent = pending.alert->waiting_for_opponent;
            if (view.pending_multiplayer && !pending.alert->untimed) { // co-op votes have no countdown
                const auto timeout = pending.alert->timeout_ms / 1000;
                const auto elapsed = pending.alert->elapsed_wall_ms / 1000;
                view.pending_countdown = timeout > elapsed ? timeout - elapsed : 0;
            }
        }
        // #8802: the reason each button does nothing, from the same publication, so the prompt can say why a click is dead.
        {
            const auto prompt = battle_prompt_state(frame, seat, local);
            view.fight_refusal = view.passive ? BattleClickRefusal::read_only : prompt.begin_refusal;
            view.auto_refusal = view.passive ? BattleClickRefusal::read_only : prompt.auto_refusal;
        }
        if (view.involved && (!view.pending_land || view.land_prompt) && !view.single_button && view.choice_ready
            && !frame.auto_resolve_progress && pending.forecast) {
            const auto ticket = pending.forecast();
            if (!ticket) {
                view.forecast_waiting = true;
                // A networked vote never waits for the forecast of one machine.
                if (!multiplayer) {
                    view.auto_allowed = false;
                    view.auto_refusal = BattleClickRefusal::not_ready;
                }
            } else if (ticket->status == campaign::AutoResolveForecast::Status::ready) {
                view.forecast = ticket;
                for (const auto& unit : ticket->player.units)
                    view.forecast_icons.push_back(names.force_icon ? names.force_icon(unit.type) : std::string{});
            }
        }
        // H073/H074 remain WGM-BP-U01 seams; no extra modal or pending retreat.
        if (pending.arbitration.forced_tactical && !tactical_available && view.refusal.empty() && !view.passive)
            view.refusal = "This conflict requires a tactical battle.";
        if ((view.involved || view.passive) && !frame.auto_resolve_progress) {
            // WGUI-176: per side, the unit count and the best ship (greatest Tactical_Health, first on a tie).
            std::array<std::optional<float>, 2> best_health;
            for (const auto& force : entry.forces) {
                const auto index = force.owner == entry.defender ? 0U : 1U;
                view.sides[index].combatants.push_back(names.force(force.type));
                ++view.sides[index].units;
                const auto icon = names.force_icon ? names.force_icon(force.type) : std::string{};
                if (icon.empty()) continue;
                const auto health = names.force_health ? names.force_health(force.type) : std::nullopt;
                const bool better = view.sides[index].best_icon.empty()
                    || (health && (!best_health[index] || *health > *best_health[index]));
                if (better) { view.sides[index].best_icon = icon; if (health) best_health[index] = health; }
            }
        }
        if (frame.auto_resolve_progress && frame.auto_resolve_progress->conflict == entry.id) {
            const auto& progress = *frame.auto_resolve_progress;
            view.phase = BattleDialogPhase::progress;
            view.choice_ready = view.fight_allowed = view.auto_allowed = false;
            view.elapsed_seconds = progress.elapsed_seconds;
            view.display_seconds = progress.display_seconds;
            view.retreat_allowed = platform::auto_resolve_withdraw_order(frame, seat, entry.id).has_value();
            for (auto& side : view.sides) side.combatants.clear();
            view.roster_complete = progress.roster.has_value();
            const auto append = [&](const auto& combatant) {
                if (!view.involved || combatant.current_type.empty()
                    || (combatant.owner != entry.defender && combatant.owner != entry.invader)) return;
                const auto side = combatant.owner == entry.defender ? 0U : 1U;
                view.sides[side].combatants.push_back(names.type(combatant.current_type).name);
            };
            if (progress.roster) {
                // WAR-114/121: map by owner; current, escort, then every queue entry.
                for (const auto& roster : *progress.roster) {
                    if (roster.current) append(*roster.current);
                    if (roster.escort) append(*roster.escort);
                    for (const auto& combatant : roster.queue) append(combatant);
                }
            } else {
                // WGM-181 provider seam: legacy current-slot facts are not a full queue.
                for (const auto& combatant : progress.combatants) append(combatant);
            }
        }
    } else if (frame.result && returned_conflict && frame.result->conflict == returned_conflict->id
        && !acknowledged.contains(frame.result->conflict) && !campaign::battle_end_screen_skipped(*returned_conflict)) {
        // WGP-81: a story-linked or corruption-mission battle returns straight to the galaxy.
        const auto& entry = *returned_conflict;
        const auto& result = *frame.result;
        view.conflict = entry.id;
        // #8823: a joiner reads the scoreboard of the side it fought for, exactly as that side's own players do.
        const auto perspective = result_perspective(entry, seat, local);
        describe(entry.planet, entry.defender, entry.invader, false, perspective);
        if (!view.involved) return {};
        view.phase = BattleDialogPhase::summary;
        view.won = result.winner == perspective;
        if (names.bounty) view.bounty = names.bounty(view.conflict,local);
        if (names.space_picture && entry.layer == campaign::BattleLayer::space)
            view.picture = names.space_picture(perspective, view.won);
        // WGP-34 (retail story summary unmeasured): the galaxy table cannot have a row when no galactic force took part
        // (a mission map places both sides), so such a battle lists its own played tally; any other battle lists the galaxy's
        // own casualties (WGP-83).
        if (const auto* tally = entry.forces.empty() && names.tally ? names.tally(result.conflict) : nullptr) {
            view.results = campaign_record_results(tally->record, tally->local, [&](auto owner) {
                return std::find(tally->enemies.begin(), tally->enemies.end(), owner) != tally->enemies.end();
            }, names.type);
        } else {
            std::vector<CampaignRecordEntry> record;
            for (const auto& row : result.casualties) {
                const auto type = row.original_type && names.original_type ? names.original_type(row.original_type)
                    : names.tactical_type ? names.tactical_type(row.tactical_type) : std::string{};
                if (!type.empty()) record.push_back({type, row.owner});
            }
            view.results = campaign_record_results(record, perspective,
                [&](auto owner) { return owner == (perspective == entry.invader ? entry.defender : entry.invader); }, names.type);
        }
        // WGP-34: logical tactical time, independent of rendering and loading.
        view.results.elapsed_milliseconds = result.tactical_frames / 30 * 1000
            + result.tactical_frames % 30 * 1000 / 30;
        if (view.won && entry.layer == campaign::BattleLayer::space && frame.invasion_offer
            && frame.invasion_offer->conflict == entry.id && frame.invasion_offer->observer == local
            && frame.invasion_offer->visible_admitted && frame.invasion_offer->accept_permitted)
            for (const auto& offer : frame.invasion_offer->candidates) if (!offer.transports.empty()) {
                view.invasion_fleet = offer.fleet; view.invasion_planet = offer.planet;
                break;
            }
    } else if (frame.auto_resolve_outcome && !acknowledged.contains(frame.auto_resolve_outcome->result.conflict)) {
        const auto& outcome = *frame.auto_resolve_outcome;
        view.conflict = outcome.result.conflict;
        describe(outcome.planet, outcome.defender, outcome.invader);
        if (!view.involved) return {};
        view.phase = BattleDialogPhase::summary;
        view.auto_resolved = true;
        view.won = outcome.result.winner == local;
        if (names.bounty) view.bounty = names.bounty(view.conflict,local);
        if (names.space_picture && !outcome.land) view.picture = names.space_picture(local, view.won);
        std::vector<CampaignRecordEntry> record;
        record.reserve(outcome.record.size() + outcome.structure_losses.size());
        for (const auto& row : outcome.record) record.push_back({row.original_type, row.owner});
        // WAR-43a: the cleared space structures are scoring kills, listed like any other loss (the advisor reads only `record`).
        for (const auto& row : outcome.structure_losses) record.push_back({row.original_type, row.owner});
        view.results = campaign_record_results(record, local,
            [&](auto owner) { return owner == (local == outcome.invader ? outcome.defender : outcome.invader); }, names.type);
    }
    return view;
}
} // namespace eawr::viewer::galactic
