#include "galactic_ai_intent_commit.hpp"
#include "ai_engine.hpp"
#include "galactic_ai_economic_replay.hpp"

#include "eawr/script/foc/tactical_ai.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eawr::script::foc::galactic_ai {
namespace {
using Shadow = sim::galactic::GalacticSession::NativeActionShadow;

constexpr auto one = sim::math::Fixed::from_raw(sim::math::Fixed::scale);

template<class T> core::Result<T> invalid(std::string message) {
    core::Diagnostic error; error.code = std::string(authoritative::codes::invalid_request);
    error.message = std::move(message); return core::Result<T>::failure(std::move(error));
}

// What the derived journal rows that follow an intent must do. The player's turn journals
// through the same shadow as its effects, so a row can only follow the intent it belongs to.
struct Gate {
    bool present{};
    bool admitted{};
    bool world_journaled{};  // the readmission appended the actual row itself
};

void tally(IntentCommitReport& report, const IntentOutcome& outcome) {
    switch (outcome.fate) {
    case IntentFate::admitted: ++report.admitted; break;
    case IntentFate::adjusted: ++report.adjusted; break;
    case IntentFate::refused: ++report.refused; break;
    case IntentFate::journaled: ++report.journaled; break;
    case IntentFate::dropped: ++report.dropped; break;
    }
    if (outcome.consequence) ++report.consequences;
    if (outcome.stale_identity) ++report.stale;
}

// An allocating intent whose first identity the world has already passed. Non-allocating kinds
// (cash, finish, journal, orbit recheck, release) carry equal first and next identities.
bool stale_identities(const sim::galactic::GalacticSession& session, const IntentRecord& record, std::uint64_t identity_floor,
    std::uint64_t invasion_floor) {
    return (record.next_id != record.first_id && record.first_id < (identity_floor ? identity_floor : session.next_entity_id()))
        || (record.next_invasion != record.first_invasion
            && record.first_invasion < (invasion_floor ? invasion_floor : session.next_native_invasion_id()));
}

// The journal row a creation or cash intent left behind it in its player's stream: the next one for a production, after the
// batch's other intents for a script batch's magic force or payment. Matched by content, so a row always belongs to its own
// intent. The force's journal row keeps both creation flags even when a save omits the projected placement.
std::optional<std::pair<sim::galactic::NativeEffectKind, std::vector<std::uint8_t>>> derived_row(
    const IntentRecord& record, bool announces, bool plan_creation = false) {
    using Kind = sim::galactic::NativeEffectKind;
    if (const auto* made = std::get_if<Shadow::ProductionRequest>(&record.request); made && made->request.mark_cost)
        return std::pair{Kind::production, economic_replay::production(made->request, made->receipt)};
    if (const auto* made = std::get_if<Shadow::ForceRequest>(&record.request); made && made->force) {
        ActionRequest request; request.kind = ActionKind::magic;
        request.player = made->force->request.player; request.target = made->force->request.planet; request.type = made->force->request.type;
        return std::pair{Kind::magic, economic_replay::magic(request, made->actors, announces, plan_creation)};
    }
    if (const auto* paid = std::get_if<Shadow::CashRequest>(&record.request))
        return std::pair{Kind::cash, economic_replay::cash(paid->player, paid->delta, paid->multiplier, paid->actual)};
    return std::nullopt;
}

// WGA-100: the factor a finish refunds at now. The refund goes to the planet's owner of this moment, and the AI's factor is the AI's only.
sim::math::Fixed finish_factor(const sim::galactic::GalacticSession& session, const Shadow::FinishRequest& finish) {
    const auto snapshot = session.snapshot();
    if (snapshot->production()) for (const auto& producer : snapshot->production()->planets) for (const auto& queue : producer.queues)
        if (std::any_of(queue.begin(), queue.end(), [&](const auto& entry) { return entry.build_id == finish.build; }))
            for (const auto& planet : snapshot->planets()) if (planet.id == producer.planet) return session.credit_factor(planet.owner, finish.multiplier);
    return finish.multiplier;
}

core::Result<void> settle(IntentCommitReport& report, const IntentHooks& hooks, IntentOutcome outcome) {
    if (outcome.fate == IntentFate::refused) {
        if (hooks.on_refused) {
            auto applied = hooks.on_refused(outcome);
            if (!applied) return core::Result<void>::failure(applied.error());
            outcome.consequence = applied.value();
        }
    } else if (outcome.fate == IntentFate::admitted || outcome.fate == IntentFate::adjusted) {
        if (hooks.on_admitted) if (auto done = hooks.on_admitted(outcome); !done) return done;
    }
    tally(report, outcome);
    report.outcomes.push_back(std::move(outcome));
    return core::Result<void>::success();
}
} // namespace

IntentKind intent_kind(const IntentRecord& record) noexcept {
    const auto& request = record.request;
    if (std::holds_alternative<Shadow::FleetRequest>(request)) return IntentKind::fleet;
    if (std::holds_alternative<Shadow::ControlRequest>(request)) return IntentKind::control;
    if (std::holds_alternative<Shadow::CashRequest>(request)) return IntentKind::cash;
    if (std::holds_alternative<Shadow::ForceRequest>(request)) return IntentKind::force;
    if (std::holds_alternative<Shadow::ProductionRequest>(request)) return IntentKind::production;
    if (std::holds_alternative<Shadow::FinishRequest>(request)) return IntentKind::finish;
    if (const auto* invasion = std::get_if<Shadow::InvasionRequest>(&request))
        return invasion->retire ? IntentKind::invasion_release : IntentKind::invasion;
    if (std::holds_alternative<Shadow::JournalRequest>(request)) return IntentKind::journal;
    return IntentKind::orbit_recheck;
}

const char* intent_kind_name(IntentKind kind) noexcept {
    switch (kind) {
    case IntentKind::fleet: return "fleet";
    case IntentKind::control: return "control";
    case IntentKind::cash: return "cash";
    case IntentKind::force: return "force";
    case IntentKind::production: return "production";
    case IntentKind::finish: return "finish";
    case IntentKind::invasion: return "invasion";
    case IntentKind::invasion_release: return "invasion-release";
    case IntentKind::journal: return "journal";
    case IntentKind::orbit_recheck: return "orbit-recheck";
    }
    return "unknown";
}

IntentLedger::IntentLedger(std::span<const sim::galactic::PlayerId> players) {
    slots_.reserve(players.size());
    for (const auto player : players)
        if (!find(player)) slots_.push_back({player, {}, {}});
}
IntentLedger::Slot* IntentLedger::find(sim::galactic::PlayerId player) noexcept {
    for (auto& slot : slots_) if (slot.player == player) return &slot;
    return nullptr;
}
void IntentLedger::bind_hooks(sim::galactic::PlayerId player, HookFactory factory) {
    if (auto* slot = find(player)) slot->factory = std::move(factory);
    else ++unknown_;
}
void IntentLedger::submit(sim::galactic::PlayerId player, IntentRecord record, IntentHooks hooks) {
    auto* slot = find(player);
    if (!slot) { ++unknown_; return; }
    if (!hooks.on_refused && !hooks.on_admitted && !hooks.force_builder && !hooks.production_preflight && slot->factory)
        hooks = slot->factory(record, slot->intents.size());
    slot->intents.push_back({player, std::move(record), std::move(hooks)});
}
IntentSink IntentLedger::sink() {
    return [this](sim::galactic::PlayerId player, IntentRecord record) { submit(player, std::move(record)); };
}
std::size_t IntentLedger::size() const noexcept {
    std::size_t total{};
    for (const auto& slot : slots_) total += slot.intents.size();
    return total;
}
std::vector<PlayerIntent> IntentLedger::take_ordered() {
    std::vector<Slot*> order;
    order.reserve(slots_.size());
    for (auto& slot : slots_) order.push_back(&slot);
    std::sort(order.begin(), order.end(), [](const Slot* a, const Slot* b) { return a->player < b->player; });
    std::vector<PlayerIntent> ordered;
    ordered.reserve(size());
    for (auto* slot : order) {
        for (auto& intent : slot->intents) ordered.push_back(std::move(intent));
        slot->intents.clear();
    }
    return ordered;
}

core::Result<IntentCommitReport> commit_ordered_intents(sim::galactic::GalacticSession& session,
    IntentLedger& ledger, const sim::PartitionExecutor& executor, const IntentCommitOptions& options) {
    if (ledger.unknown_players())
        return invalid<IntentCommitReport>("an AI intent came from a player that is not part of this barrier");
    return commit_ordered_intents(session, ledger.take_ordered(), executor, options);
}

void order_slice_intents(std::vector<PlayerIntent>& intents) {
    // Ascending player ID wins every tie; stable, so each player's own order is untouched.
    std::stable_sort(intents.begin(), intents.end(),
        [](const PlayerIntent& a, const PlayerIntent& b) { return a.player < b.player; });
}

bool slice_step_stale(const sim::galactic::GalacticSession& session, const IntentRecord& record, const IntentCommitOptions& options) {
    return options.refuse_stale_identities && stale_identities(session, record, options.identity_floor, options.invasion_floor);
}

namespace {
// The records that make the world do something new for the player; the others settle what it already did.
bool orders_world(const IntentRecord& record) noexcept {
    switch (intent_kind(record)) {
    case IntentKind::fleet: case IntentKind::control: case IntentKind::force: case IntentKind::production: case IntentKind::invasion: return true;
    default: return false;
    }
}
bool stood_down(const PlayerIntent& intent, const IntentCommitOptions& options) {
    return orders_world(intent.record)
        && std::find(options.stood_down.begin(), options.stood_down.end(), ordering_player(intent)) != options.stood_down.end();
}
} // namespace

sim::galactic::PlayerId ordering_player(const PlayerIntent& intent) noexcept {
    const auto& request = intent.record.request;
    if (const auto* fleet = std::get_if<Shadow::FleetRequest>(&request)) return fleet->player;
    if (const auto* control = std::get_if<Shadow::ControlRequest>(&request)) return control->player;
    if (const auto* invasion = std::get_if<Shadow::InvasionRequest>(&request); invasion && !invasion->retire) return invasion->player;
    if (const auto* production = std::get_if<Shadow::ProductionRequest>(&request)) return production->request.player;
    if (const auto* force = std::get_if<Shadow::ForceRequest>(&request); force && force->force) return force->force->request.player;
    if (const auto* cash = std::get_if<Shadow::CashRequest>(&request)) return cash->player;
    if (const auto* recheck = std::get_if<Shadow::OrbitRecheckRequest>(&request)) return recheck->player;
    return intent.player;
}

bool slice_step_refused(const sim::galactic::GalacticSession& session, const PlayerIntent& intent, const IntentCommitOptions& options) {
    return stood_down(intent, options) || slice_step_stale(session, intent.record, options);
}

std::vector<PlannedIntent> plan_slice(const std::vector<PlayerIntent>& intents) {
    // The order of order_slice_intents (ascending player, stable), as a view: the overlay plans pending slices it must not move.
    std::vector<const PlayerIntent*> view;
    view.reserve(intents.size());
    for (const auto& intent : intents) view.push_back(&intent);
    std::stable_sort(view.begin(), view.end(), [](const PlayerIntent* a, const PlayerIntent* b) { return a->player < b->player; });
    std::vector<PlannedIntent> plan;
    plan.reserve(view.size());
    sim::galactic::PlayerId current{};
    std::size_t index{};
    for (const auto* intent : view) {
        const bool first = plan.empty() || intent->player != current;
        if (first) { current = intent->player; index = 0; }
        plan.push_back({intent, index++, first});
    }
    return plan;
}

core::Result<IntentCommitReport> commit_ordered_intents(sim::galactic::GalacticSession& session,
    std::vector<PlayerIntent> intents, const sim::PartitionExecutor& executor, const IntentCommitOptions& options) {
    using Report = core::Result<IntentCommitReport>;
    const auto plan = plan_slice(intents);
    IntentCommitReport report;
    report.outcomes.reserve(intents.size());
    Gate gate;
    // An intent owns its derived journal row. A creation's is written with the creation when it is admitted, dropped when it is
    // not. A payment's is always dropped: the commit writes the row with the actual delta itself (journal_cash). So is every
    // finish row: the commit writes one for each finish that cancels its build here, so the journal has no cancellation the live game lacks.
    enum class Row : std::uint8_t { free, dropped, written };
    std::vector<Row> rows(plan.size(), Row::free);
    for (std::size_t at = 0; at < plan.size(); ++at) {
        const auto& step = plan[at];
        const auto& intent = *step.intent;
        if (step.first_of_player) gate = {};
        IntentOutcome outcome;
        outcome.player = intent.player; outcome.index = step.index;
        outcome.kind = intent_kind(intent.record);
        const auto& record = intent.record;
        const auto failed = [](const auto& error) { return Report::failure(error); };
        const auto done = [&](IntentOutcome&& result) -> core::Result<void> {
            if (result.fate == IntentFate::refused)
                if (auto told = session.report_refused_native_intent(record); !told) return told;
            return settle(report, intent.hooks, std::move(result));
        };
        sim::galactic::GalacticSession::NativeCreationJournal journal;
        bool announces = false;
        bool plan_creation = false;
        if (const auto wanted = derived_row(record, false); wanted && (outcome.kind != IntentKind::cash || options.journal_cash)) {
            const auto announced = derived_row(record, true);
            std::optional<std::vector<std::uint8_t>> unscaled; // the row of a payment to a faction a human played when the AI decided it
            if (const auto* paid = std::get_if<Shadow::CashRequest>(&record.request))
                unscaled = economic_replay::cash(paid->player, paid->delta, one, paid->actual);
            for (std::size_t next = at + 1; next < plan.size() && plan[next].intent->player == intent.player; ++next) {
                const auto* row = std::get_if<Shadow::JournalRequest>(&plan[next].intent->record.request);
                if (!row || rows[next] != Row::free || row->kind != wanted->first) continue;
                announces = row->payload != wanted->second && row->payload == announced->second;
                if (!announces && row->payload != wanted->second && row->payload != unscaled) {
                    if (outcome.kind != IntentKind::force || row->payload != derived_row(record, true, true)->second) continue;
                    plan_creation = true;
                    announces = true;
                }
                rows[next] = Row::dropped;
                journal = [&session, &rows, next, row]() -> core::Result<void> {
                    if (auto recorded = session.append_native_effect(row->kind, row->payload, row->phase); !recorded) return recorded;
                    rows[next] = Row::written;
                    return core::Result<void>::success();
                };
                break;
            }
        }
        if (slice_step_refused(session, intent, options)) {
            outcome.fate = IntentFate::refused; outcome.stale_identity = !stood_down(intent, options);
            gate = {true, false, true};
        } else switch (outcome.kind) {
        case IntentKind::fleet: {
            auto admitted = session.readmit_native_fleet(record);
            if (!admitted) return failed(admitted.error());
            outcome.fate = admitted.value().admitted ? IntentFate::admitted : IntentFate::refused;
            outcome.reason = admitted.value().reason; outcome.object = admitted.value().object;
            gate = {true, admitted.value().admitted, true};
            break;
        }
        case IntentKind::control: {
            auto admitted = session.readmit_native_control(record);
            if (!admitted) return failed(admitted.error());
            const auto& event = admitted.value().event;
            outcome.fate = event.admitted ? IntentFate::admitted : IntentFate::refused;
            outcome.reason = event.reason; outcome.object = event.object;
            gate = {true, event.admitted, true};
            break;
        }
        case IntentKind::invasion: {
            auto admitted = session.readmit_native_invasion(record, options.invasion_floor != 0);
            if (!admitted) return failed(admitted.error());
            outcome.fate = admitted.value().admitted ? IntentFate::admitted : IntentFate::refused;
            outcome.reason = admitted.value().reason; outcome.request = admitted.value().request;
            gate = {true, admitted.value().admitted, true};
            break;
        }
        case IntentKind::invasion_release: {
            // A speculative reader that was refused (or already released) is a retained refusal.
            auto released = session.readmit_native_invasion_release(record);
            if (!released) return failed(released.error());
            outcome.fate = released.value() ? IntentFate::admitted : IntentFate::refused;
            outcome.request = std::get<Shadow::InvasionRequest>(record.request).number;
            gate = {true, released.value(), true};
            break;
        }
        case IntentKind::orbit_recheck: {
            auto admitted = session.readmit_native_orbit_recheck(record);
            if (!admitted) return failed(admitted.error());
            outcome.fate = admitted.value() ? IntentFate::admitted : IntentFate::refused;
            gate = {true, admitted.value(), true};
            break;
        }
        case IntentKind::cash: {
            const auto& cash = std::get<Shadow::CashRequest>(record.request);
            const auto factor = session.credit_factor(cash.player, cash.multiplier);
            auto actual = session.readmit_native_cash(record);
            if (!actual) return failed(actual.error());
            outcome.actual = actual.value();
            outcome.fate = actual.value() == cash.actual ? IntentFate::admitted : IntentFate::adjusted;
            if (options.journal_cash) {
                if (auto recorded = session.append_native_effect(sim::galactic::NativeEffectKind::cash,
                    economic_replay::cash(cash.player, cash.delta, factor, actual.value())); !recorded)
                    return failed(recorded.error());
            }
            gate = {true, true, false};
            break;
        }
        case IntentKind::force: {
            if (!intent.hooks.force_builder)
                return invalid<IntentCommitReport>("a force intent needs the player's placement builder to be readmitted");
            const auto builder = [&](const auto& view, auto first) {
                auto placed = intent.hooks.force_builder(view, first);
                if (placed && placed.value()) placed.value()->announce_construction = announces;
                return placed;
            };
            // A saved outbox retains the journal, but only the ordinary production fields of the force request.
            // Rebuild its transient plan mark without changing the saved record or copying a live placement.
            std::optional<IntentRecord> restored;
            const auto& force = std::get<Shadow::ForceRequest>(record.request).force;
            if (plan_creation && force && !force->request.plan_creation) {
                restored = record;
                auto input = force->request;
                input.plan_creation = true;
                std::get<Shadow::ForceRequest>(restored->request).force = std::make_shared<const Shadow::Force>(Shadow::Force{input, {}});
            }
            auto made = session.readmit_native_force(restored ? *restored : record, builder, executor, journal);
            if (!made) return failed(made.error());
            outcome.fate = made.value().admitted ? IntentFate::admitted : IntentFate::refused;
            outcome.actors = std::move(made.value().actors);
            gate = {true, made.value().admitted, false};
            break;
        }
        case IntentKind::production: {
            auto made = session.readmit_native_production(record, executor, intent.hooks.production_preflight, journal);
            if (!made) return failed(made.error());
            const bool allowed = made.value().admission == sim::galactic::ProductionAdmission::allowed;
            outcome.fate = allowed ? IntentFate::admitted : IntentFate::refused;
            outcome.admission = made.value().admission; outcome.object = made.value().build;
            outcome.actual = made.value().price; outcome.seconds = made.value().seconds;
            gate = {true, allowed, false};
            break;
        }
        case IntentKind::finish: {
            // A refused speculative build never had a queue entry, and a human who pays at the order keeps the build: no fake finish is journaled.
            const auto& finish = std::get<Shadow::FinishRequest>(record.request);
            const auto factor = finish_factor(session, finish); // read before the finish takes the entry off its queue
            auto finished = session.readmit_native_finish(record);
            if (!finished) return failed(finished.error());
            outcome.fate = finished.value() ? IntentFate::admitted : IntentFate::refused;
            outcome.object = finish.build;
            if (finished.value())
                if (auto recorded = session.append_native_effect(sim::galactic::NativeEffectKind::production_finish,
                    economic_replay::finish(finish.build, finish.salvage, factor)); !recorded)
                    return failed(recorded.error());
            gate = {}; // its row is written; a row of another kind that follows is not this finish's
            break;
        }
        case IntentKind::journal: {
            const auto& row = std::get<Shadow::JournalRequest>(record.request);
            // The journal records actual admissions only, in the player's own order.
            const bool covered = gate.present && gate.world_journaled;
            const bool refused = gate.present && !gate.admitted;
            if (rows[at] == Row::written) {
                outcome.fate = IntentFate::journaled;
            } else if (rows[at] == Row::dropped || covered || refused || row.kind == sim::galactic::NativeEffectKind::production_finish) {
                outcome.fate = IntentFate::dropped;
            } else {
                if (auto recorded = session.append_native_effect(row.kind, row.payload, row.phase); !recorded)
                    return failed(recorded.error());
                outcome.fate = IntentFate::journaled;
            }
            break;
        }
        }
        if (auto settled = done(std::move(outcome)); !settled) return failed(settled.error());
    }
    return Report::success(std::move(report));
}

void drop_stood_down_commands(std::vector<authoritative::ScriptCommand>& commands, const std::span<const sim::galactic::PlayerId> stood_down,
    const std::span<const sim::galactic::PlayerId> slots) {
    if (stood_down.empty()) return;
    std::erase_if(commands, [&](const authoritative::ScriptCommand& command) {
        std::uint64_t player = command.issuer; // a free-store instance carries its player's identity
        if (command.issuer >= ai::first_plan_instance) {
            const auto slot = static_cast<std::size_t>(ai::galactic_instance_slot(command.issuer));
            if (slot >= slots.size()) return false;
            player = slots[slot];
        }
        return std::find(stood_down.begin(), stood_down.end(), player) != stood_down.end();
    });
}

core::Result<void> apply_script_despawns(sim::galactic::GalacticSession& session, const std::span<const authoritative::ScriptCommand> commands) {
    for (const auto& command : commands) {
        if (command.verb != verb_despawn) continue;
        const auto* object = command.arguments.size() == 2 ? std::get_if<authoritative::Handle>(&command.arguments[1].data) : nullptr;
        if (!object || object->kind != handle_game_object) continue;
        const auto snapshot = session.snapshot(); // an earlier Despawn may have taken this object with its container
        if (!snapshot->current_type(object->id)
            || std::ranges::any_of(snapshot->planets(), [&](const auto& planet) { return planet.id == object->id; })) continue;
        if (auto gone = session.despawn_script_object(object->id); !gone) return gone;
    }
    return core::Result<void>::success();
}

} // namespace eawr::script::foc::galactic_ai
