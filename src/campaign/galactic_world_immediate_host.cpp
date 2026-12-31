#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/text.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "../script/foc/galactic_ai_economic_replay.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <utility>

namespace eawr::campaign {
namespace {
namespace auth = script::authoritative;
namespace gc = sim::galactic;
namespace ga = script::foc::galactic_ai;
using Values = core::Result<auth::ValueList>;
template<class T> core::Result<T> refused(std::string message, std::string_view code = auth::codes::invalid_request) {
    core::Diagnostic error; error.code = std::string(code); error.message = std::move(message);
    return core::Result<T>::failure(std::move(error));
}
std::optional<std::uint64_t> handle_id(const auth::Value& value, std::uint32_t kind) {
    const auto* handle = std::get_if<auth::Handle>(&value.data);
    return handle && handle->kind == kind && handle->id ? std::optional(handle->id) : std::nullopt;
}
auth::Value object_value(std::uint64_t id) { return auth::Value{auth::Handle{script::foc::handle_game_object, id}}; }

// Field `index` of a creation's or a payment's entry: version, player, then a creation's planet, type, count and objects or a
// payment's amount.
std::uint64_t word(const gc::NativeEffect& effect, const std::size_t index) { return journal_field(effect, index * 8, 8); }
// The order of a journaled fleet command.
std::optional<gc::CommandPayload> fleet_order(const gc::NativeEffect& effect) {
    constexpr std::size_t opcode_at = 4 + 8 + 8 + 1, body_at = opcode_at + 2 + 4;
    if (effect.kind != gc::NativeEffectKind::fleet || effect.payload.size() < body_at) return std::nullopt;
    const auto length = journal_field(effect, opcode_at + 2, 4);
    if (length > effect.payload.size() - body_at) return std::nullopt;
    const auto body = std::span(effect.payload).subspan(body_at, length);
    return gc::decode_payload(gc::CommandLayer::galactic, static_cast<std::uint16_t>(journal_field(effect, opcode_at, 2)),
        std::vector<std::uint8_t>(body.begin(), body.end()));
}
// The receipt after the order's bytes: whether the world took it, and its object.
struct OrderReceipt { bool admitted{}; std::uint64_t object{}; };
OrderReceipt order_receipt(const gc::NativeEffect& effect) {
    constexpr std::size_t tail = 1 + 8 + 2;
    if (effect.payload.size() < tail) return {};
    const auto at = effect.payload.size() - tail;
    return {effect.payload[at] != 0, journal_field(effect, at + 1, 8)};
}
constexpr std::uint8_t site_operation = 9, departure_operation = 10; // the two entries of a script's Change_Owner (story_reward)

// #12995: what the calls of one replayed script service can have written, of the entries at the completed tick that no call of an
// earlier service has repeated yet. Where the recording names the writers (#13296, RepeatedAuthors), those are the service's own entries and
// no others. Else the kind of an entry does not say who wrote it: the AI writes creations, payments and fleet orders
// before the scripts, and what the story does after them can write any kind. Two facts bound the service: its own technology writes and
// landings follow its calls, and those of earlier services are passed by now, so nothing after the next open one is the service's. And
// the story runs after the step's script service and before the resident scripts, so the first ends at the story's first entry and
// for a resident script everything up to the story's last entry is past. The other entries stay open, whoever wrote them; a call takes
// only one that says exactly what the call asked for.
struct Recorded {
    std::vector<gc::NativeEffect> entries;
    std::uint64_t told{};     // of a resident script: the sequence of the last entry that surely stood there before it, as the story's last
    std::uint64_t repeated{}; // the last entry that an earlier service repeated
    std::uint64_t scripted{std::numeric_limits<std::uint64_t>::max()}; // from this sequence on no entry is the AI's
    // #13296: how many entries of the tick the service found, and how many follow those, when the recording says it.
    std::optional<std::size_t> found, later;
};
bool owner_change(const gc::NativeEffect& effect) {
    const auto operation = effect.kind == gc::NativeEffectKind::story_reward ? journal_field(effect, 0, 1) : 0U;
    return operation == site_operation || operation == departure_operation;
}
// The entries at the completed tick, those of the running step's barrier.
std::span<const gc::NativeEffect> entries_now(const gc::GalacticSession& world) {
    const auto effects = world.native_effects();
    auto first = effects.size();
    while (first != 0 && effects[first - 1].frontier == world.completed_tick()) --first;
    return effects.subspan(first);
}
// A script's capture credits follow its departures. They do not end the script
// portion of the frontier, and no Give_Money call should consume them.
bool script_award(const gc::GalacticSession& world, const gc::NativeEffect& effect) {
    if (effect.kind != gc::NativeEffectKind::story_reward || journal_field(effect, 0, 1) != 2) return false;
    const auto writer = world.native_author(effect.sequence).writer;
    return writer == gc::NativeWriter::script || writer == gc::NativeWriter::resident;
}
constexpr std::uint64_t landing_operation = 8; // a script's Invade
bool story_entry(const gc::NativeEffect& effect) {
    return effect.kind == gc::NativeEffectKind::story_changes || (effect.kind == gc::NativeEffectKind::story_reward && !owner_change(effect)
        && journal_field(effect, 0, 1) != landing_operation);
}
// The bounds of the running service among the entries at the completed tick, without the entries themselves.
Recorded service_bounds(const gc::GalacticSession& world, const std::set<gc::PlayerId>& ai) {
    using Kind = gc::NativeEffectKind;
    constexpr std::uint64_t contested = 2; // a script's contested-space check
    const auto effects = entries_now(world);
    const bool resident = world.completed_tick() == world.repeated_frontier();
    Recorded out;
    out.found = RepeatedAuthors(world, world.next_script_service()).found();
    if (out.found) out.later = effects.size() - *out.found;
    for (const auto& effect : effects) {
        const auto writer = world.native_author(effect.sequence).writer;
        if (effect.phase != gc::NativeEffectPhase::barrier || writer == gc::NativeWriter::ai) continue;
        if (resident && story_entry(effect) && !script_award(world, effect)) out.told = effect.sequence;
        bool scripted = world.repeated_entry_passed(effect.sequence);
        if (scripted) out.repeated = effect.sequence;
        scripted = scripted || writer != gc::NativeWriter::unknown;
        switch (effect.kind) {
        case Kind::object_despawn: case Kind::story_ai_usage: case Kind::player_stance: case Kind::script_deploy: scripted = true; break;
        case Kind::story_reward: scripted = scripted || owner_change(effect); break;
        case Kind::ability_lifecycle: scripted = scripted || journal_field(effect, 0, 1) == contested; break;
        case Kind::magic: case Kind::cash: scripted = scripted || !ai.contains(static_cast<gc::PlayerId>(word(effect, 1))); break;
        case Kind::launch: case Kind::fleet: case Kind::orbit_recheck: {
            // A straight hop is a movement block's: the AI and the story order routes.
            const auto order = fleet_order(effect);
            const auto* move = order ? std::get_if<gc::MoveFleet>(&*order) : nullptr;
            scripted = scripted || (move && move->straight) || !ai.contains(static_cast<gc::PlayerId>(journal_field(effect, 0, 4)));
            break;
        }
        default: break;
        }
        if (scripted) out.scripted = std::min(out.scripted, effect.sequence);
    }
    // #13070: so is everything up to a technology or type-lock entry that no script call writes, in the journal's room and in the reads.
    out.told = std::max(out.told, entries_before_resident(world));
    if (out.found && *out.found) out.told = std::max(out.told, effects[*out.found - 1].sequence);
    if (out.told) out.scripted = std::min(out.scripted, out.told + 1); // the AI writes before the story
    return out;
}
// The kinds of entry that a world call of a script writes, or the AI.
bool repeated_by_calls(const gc::NativeEffectKind kind) {
    using Kind = gc::NativeEffectKind;
    switch (kind) {
    case Kind::magic: case Kind::cash: case Kind::object_despawn: case Kind::launch: case Kind::fleet: case Kind::story_ai_usage:
    case Kind::player_stance: case Kind::script_deploy: case Kind::ability_lifecycle: case Kind::orbit_recheck: return true;
    default: return false;
    }
}
// The last entry at the completed tick that the running service found in the world. Everything up to the last one that a script, a
// commit of its orders or the story has passed; before that, the AI's, which end at the first entry that is a script's or the story's.
// An entry that an order of the running service has found (#13070) is not among them: the live game writes it when the service has ended,
// so the service's own reads after the order still see the world without it. It counts from the ordered commit on, which passes it.
// `certain`: without those of the AI that a later call of a script can have written as well (#13477).
std::uint64_t reached_entry(const gc::GalacticSession& world, const std::set<gc::PlayerId>& ai, const bool certain = false) {
    using Kind = gc::NativeEffectKind;
    const auto effects = entries_now(world);
    const auto bounds = service_bounds(world, ai);
    if (bounds.found) return *bounds.found ? effects[*bounds.found - 1].sequence : 0;
    auto passed = std::max(bounds.told, bounds.repeated);
    if (!effects.empty() && world.repeated_order() >= effects.front().sequence) passed = std::max(passed, world.repeated_order());
    if (passed) return passed;
    std::uint64_t last{};
    for (const auto& effect : effects) {
        if (world.native_author(effect.sequence).writer == gc::NativeWriter::ai) { last = effect.sequence; continue; }
        const bool order = effect.kind == Kind::technology || effect.kind == Kind::production_lock || effect.kind == Kind::story_reward;
        if (effect.phase == gc::NativeEffectPhase::barrier && (effect.sequence >= bounds.scripted || order || story_entry(effect))) break;
        if (!certain || !repeated_by_calls(effect.kind)) last = effect.sequence;
    }
    return last;
}
std::shared_ptr<const Recorded> recorded_service(const gc::GalacticSession& world, const std::set<gc::PlayerId>& ai) {
    using Kind = gc::NativeEffectKind;
    constexpr std::uint64_t script_lock = 2; // the flag of a script's Lock_Tech
    const auto effects = entries_now(world);
    const bool resident = world.completed_tick() == world.repeated_frontier();
    auto out = std::make_shared<Recorded>(service_bounds(world, ai));
    const RepeatedAuthors authors(world, world.next_script_service());
    for (const auto& effect : effects) {
        if (effect.phase != gc::NativeEffectPhase::barrier || effect.sequence <= out->told || world.repeated_entry_passed(effect.sequence)) continue;
        if (script_award(world, effect)) continue;
        if (story_entry(effect)) break; // of the step's script service: the story comes after it
        if (authors.elsewhere(effect)) continue;
        const bool open = effect.sequence > world.repeated_order(); // of a landing or a technology write: no order of a script has passed it
        switch (effect.kind) {
        case Kind::technology: case Kind::production_lock: {
            // After the story of the step, one that no script wrote may stay open.
            const bool own = effect.kind == Kind::production_lock && (journal_field(effect, 4 + 8 + 8, 1) & script_lock) != 0;
            if (open && (!resident || own || !out->entries.empty())) return out;
            break;
        }
        case Kind::story_reward:
            if (owner_change(effect)) out->entries.push_back(effect);
            else if (open) return out;
            break;
        default:
            if (repeated_by_calls(effect.kind)) out->entries.push_back(effect);
            break;
        }
    }
    return out;
}

struct Shared {
    gc::GalacticSession* world{};
    GalacticWorldImmediateRules rules;
    std::size_t max_requests{};
};

struct WorldBatch final : auth::ImmediateEffectState, GalacticWorldBatch {
    std::shared_ptr<const Shared> shared;
    gc::GalacticSession::NativeActionShadow batch;
    std::vector<std::pair<gc::NativeEffectKind, ga::economic_replay::Bytes>> effects;
    std::vector<gc::GalacticSession::CreditNotification> credits;
    std::vector<std::function<core::Result<void>(gc::GalacticSession&)>> publish_writes;
    // #6819: the stances this batch has written but not published, so the same script step reads them back.
    std::map<std::pair<gc::PlayerId, gc::PlayerId>, bool> stances;
    mutable std::uint64_t scanned{};
    mutable std::shared_ptr<const GalacticActorIndex> index; // derived from the published world; a clone shares it
    // The shadow as captured and every admitted action since, in order: what a refused creation is taken back to.
    gc::GalacticSession::NativeActionShadow captured;
    std::vector<std::pair<std::string, auth::ValueList>> admitted;
    // #12995: set in a step that repeats a recording. The shadow then holds only what the scripts read back: publication commits
    // nothing of it, and the entries that the calls repeated are passed.
    std::shared_ptr<const Recorded> recorded;
    bool departure_first{};
    std::set<std::uint64_t> passed;                      // the sequences of the entries that this service has repeated so far
    std::vector<std::uint64_t> taken;                    // those of the running call
    mutable std::map<gc::FleetId, gc::Fleet> fleets_now; // what fleet() answered in a replay
    WorldBatch(std::shared_ptr<const Shared> owner, gc::GalacticSession::NativeActionShadow shadow)
        : shared(std::move(owner)), batch(shadow), captured(std::move(shadow)),
          recorded(shared->world->repeats_recording() ? recorded_service(*shared->world, players_of_ai()) : nullptr) {}
    // Without a birth probe no AI plays, whatever players could have one.
    mutable std::shared_ptr<const gc::GalacticSnapshot> found; // found_world() of a replay, for the whole service
    std::shared_ptr<const gc::GalacticSnapshot> found_world() const override {
        if (!recorded) return found ? found : shared->world->snapshot(); // `found`: of the batch that live() opens
        if (!found) found = galactic_world_as_found(*shared->world, players_of_ai());
        return found;
    }
    std::optional<std::vector<sim::EntityId>> repeated_births() const override {
        if (!recorded) return std::nullopt;
        std::vector<sim::EntityId> born;
        for (const auto& effect : recorded->entries)
            if (effect.kind == gc::NativeEffectKind::magic && passed.contains(effect.sequence)) {
                const auto made = shared->world->repeated_births(effect.sequence);
                born.insert(born.end(), made.begin(), made.end());
            }
        std::ranges::sort(born);
        return born;
    }
    // #13298, #13341: this service's batch as the live game had it: opened on the world that the service found, with the calls it has
    // taken so far. It says what the live game answered a call that has no entry, and never publishes. Built when a call first asks
    // and carried on from there; a clone of the batch shares it, as it is replaced and not changed.
    struct Live {
        std::shared_ptr<const WorldBatch> batch;
        std::size_t calls{};  // of `admitted`
        std::uint64_t last{}; // the last entry that the service found in the world
    };
    mutable Live lived;
    mutable std::optional<std::uint64_t> reached; // before any call of this service
    mutable bool explained{};                     // the running call has asked it
    // `entry`: one that the running call can have written. It and what this service has repeated were not in the world yet, even when
    // an AI could have written them too.
    const WorldBatch* live(const gc::NativeEffect* const entry) const {
        const auto& world = *shared->world;
        if (!reached) reached = reached_entry(world, players_of_ai());
        auto last = *reached;
        if (!passed.empty()) last = std::min(last, *passed.begin() - 1);
        if (entry) last = std::min(last, entry->sequence - 1);
        if (!lived.batch || lived.last != last) {
            auto view = last == *reached ? found_world() : world.repeated_snapshot_before(last + 1);
            auto shadow = world.begin_repeated_actions(shared->max_requests, last, view);
            if (!shadow) return nullptr;
            auto opened = std::make_shared<WorldBatch>(shared, std::move(shadow).value());
            opened->recorded.reset(); opened->found = std::move(view);
            opened->reached = last;
            lived = {std::move(opened), 0, last};
        }
        if (lived.calls < admitted.size()) { // one copy for all calls since the last time
            auto next = std::make_shared<WorldBatch>(*lived.batch);
            next->hops = hops_made();
            for (; lived.calls < admitted.size(); ++lived.calls)
                if (const auto& [action, args] = admitted[lived.calls]; next->act(action, args)) next->admitted.emplace_back(action, args);
            next->settle();
            lived.batch = std::move(next);
        }
        return lived.batch.get();
    }
    // #13575: the hops that the scripts' movement blocks have ordered in this service, by fleet. The batch of live() orders these again: they
    // are what the live game ordered, and no battle held them then, whatever is pending in the finished world.
    std::map<gc::FleetId, gc::MoveFleet> hops; // of the batch of live()
    std::map<gc::FleetId, gc::MoveFleet> hops_made() const {
        std::map<gc::FleetId, gc::MoveFleet> made;
        for (const auto& effect : recorded->entries) {
            if (!passed.contains(effect.sequence)) continue;
            const auto order = fleet_order(effect);
            const auto* move = order ? std::get_if<gc::MoveFleet>(&*order) : nullptr;
            if (move && script_move(effect, move->fleet)) made.insert_or_assign(move->fleet, *move);
        }
        return made;
    }
    // What a batch keeps only for its publication, and for taking back a refused creation, goes: the calls so far are for good.
    void settle() {
        captured = batch; admitted.clear(); effects.clear(); credits.clear(); publish_writes.clear(); publish_journal = 0;
    }
    std::set<gc::PlayerId> players_of_ai() const { return shared->rules.birth_probe ? shared->rules.ai_players : std::set<gc::PlayerId>{}; }

    gc::GalacticSession::NativeActionShadow& shadow() noexcept override { return batch; }
    const gc::GalacticSession::NativeActionShadow& shadow() const noexcept override { return batch; }
    const gc::GalacticSession& world() const noexcept override { return *shared->world; }
    std::size_t publish_journal{};
    void on_publish(std::function<core::Result<void>(gc::GalacticSession&)> write, std::size_t journal, const JournaledWrite& wrote) override {
        if (recorded && journal) { // the replay applied the recorded write already
            if (!wrote || !take(wrote)) { repeated_orders += journal; silent = true; } // counted against the journal's bound, but nothing came of it
            return;
        }
        publish_writes.push_back(std::move(write)); publish_journal += journal;
    }
    std::size_t repeated_orders{}; // the entries that this batch of a replay counts and has not found: its orders, and writes without effect
    // #13070: in a replay, the entries of this batch's orders in the live game, by sequence; whether an order or a write has none; and
    // whether the running call has asked for an order, which looks at the room itself.
    std::set<std::uint64_t> order_entries;
    bool silent{}, order_asked{};
    // #13530: the tech levels that this batch's calls have set, by player. The ordered commit writes them later; the scripts read them at once.
    std::map<gc::PlayerId, std::int64_t> levels;
    core::Result<void> keep_order_entry(const GalacticScriptOrder& order) override {
        auto kept = count_order_entry(order);
        if (kept)
            if (const auto set = script_technology_level(*shared->world, *found_world(), order)) levels.insert_or_assign(set->player, set->level);
        return kept;
    }
    core::Result<void> count_order_entry(const GalacticScriptOrder& order) {
        if (!recorded) {
            on_publish([](gc::GalacticSession& world) { world.reserve_journal_entry(); return core::Result<void>::success(); }, 1, {});
            return core::Result<void>::success();
        }
        order_asked = true;
        const auto& world = *shared->world;
        const auto last = last_repeated();
        if (recorded->later) {
            if (full_as_recorded(repeated_orders)) return refused<void>("the galactic command journal is full");
            const auto entry = writes_no_entry(world, order) ? std::nullopt : repeated_order_entry(world, order, last, order_entries);
            if (entry) order_entries.insert(*entry);
            ++repeated_orders;
            return core::Result<void>::success();
        }
        if (writes_no_entry(world, order)) {
            if (repeated_orders >= room_after(surely_found())) return refused<void>("the galactic command journal is full");
            silent = true; ++repeated_orders;
            return core::Result<void>::success();
        }
        const auto entry = repeated_order_entry(world, order, last, order_entries);
        // With an entry, the count that leaves open what may be a later call's; else the full one.
        const auto room = entry ? repeated_journal_room(world, last) : repeated_order_room(world, last, order_entries);
        // What wrote no entry gives its room back when the service ends: a later entry can then be another service's, and does not say
        // that this order, which should have one, found room.
        const bool proved = later_entry(last) && !silent;
        if (repeated_orders >= room && !proved) return refused<void>("the galactic command journal is full");
        if (entry) order_entries.insert(*entry); else silent = true;
        ++repeated_orders;
        return core::Result<void>::success();
    }
    core::Result<void> keep_technology_entry(const auth::ValueList& args) {
        const auto* call = args.size() == 4 ? std::get_if<std::string>(&args[0].data) : nullptr;
        const auto player = args.size() == 4 ? handle_id(args[1], script::foc::handle_player) : std::nullopt;
        const auto* name = args.size() == 4 ? std::get_if<std::string>(&args[2].data) : nullptr;
        const auto* level = args.size() == 4 ? std::get_if<std::string>(&args[3].data) : nullptr;
        if (!call || !player || *player > std::numeric_limits<gc::PlayerId>::max() || !name || !level)
            return refused<void>("a kept journal entry requires a call, a player, a name and a level");
        GalacticScriptOrder order; order.call = *call; order.player = static_cast<gc::PlayerId>(*player);
        order.name = *name; order.level = *level;
        return keep_order_entry(order);
    }
    void note_query_work(std::uint64_t records) const noexcept override { scanned += records; }
    std::uint64_t take_query_work() noexcept override { return std::exchange(scanned, 0); }
    std::shared_ptr<const GalacticActorIndex>& actor_index() const noexcept override { return index; }
    std::unique_ptr<auth::ImmediateEffectState> clone() const override { return std::make_unique<WorldBatch>(*this); }
    // The rows a clone shares and then copies on its first write are those this batch already changed, beside the
    // staged effects, notifications and publication writes it carries.
    std::uint64_t clone_units() const noexcept override {
        return 1 + 4 * (effects.size() + credits.size() + publish_writes.size() + stances.size() + levels.size() + batch.actor_changes().size());
    }

    // The actor as this batch sees it: an existing actor of the world, or one the batch created.
    const gc::CensusObject* actor(std::uint64_t id) const {
        if (batch.script_removed(id)) return nullptr;
        if (const auto* row = object(id)) return row;
        return batch.created_object(id);
    }

    // #12995, a step that repeats a recording: `row` is how an entry found an object. Whether it has come to that entry: an earlier
    // service or an earlier call has repeated it, it is the story's before a resident script, or it is the AI's. The AI's
    // orders come first at a frontier; one that joins the fleet of the running assembly is taken for the script's.
    bool come_to(const gc::GalacticSession::RepeatedRow& row, const Assembled into) const {
        if (shared->world->repeated_entry_passed(row.sequence) || row.sequence <= recorded->told) return true;
        if (passed.contains(row.sequence)) return !row.late;
        if (shared->world->native_author(row.sequence).writer == gc::NativeWriter::ai) return true;
        if (row.sequence >= scripted()) return false;
        for (const auto& effect : entries_now(*shared->world)) if (effect.sequence == row.sequence) return !into || !joins(effect, *into);
        return true;
    }
    // From this sequence on no entry is the AI's: the first that only a script writes, or that a call has repeated.
    std::uint64_t scripted() const { return passed.empty() ? recorded->scripted : std::min(recorded->scripted, *passed.begin()); }
    static bool joins(const gc::NativeEffect& effect, const gc::FleetId fleet) {
        if (effect.kind == gc::NativeEffectKind::launch) return journal_field(effect, 12, 8) == fleet;
        const auto order = fleet_order(effect);
        const auto* merge = order ? std::get_if<gc::MergeFleets>(&*order) : nullptr;
        return merge && merge->target == fleet;
    }
    const gc::GalacticSession::RepeatedRow* row_before(const sim::EntityId id, const Assembled into = {}) const {
        if (recorded) for (const auto& row : shared->world->repeated_rows(id)) if (!come_to(row, into)) return &row;
        return nullptr;
    }
    const gc::CensusObject* object(const sim::EntityId id, const Assembled into) const override {
        if (const auto* before = row_before(id, into)) {
            if (before->absent) return nullptr;
            if (before->object) return &*before->object;
        }
        return batch.actor(id); // it knows what the batch has deleted, a birth included
    }
    const gc::CensusObject* object(const sim::EntityId id) const { return object(id, {}); }
    const gc::Fleet* fleet(const gc::FleetId id, const Assembled into) const override {
        if (!recorded) return batch.fleet(id);
        const auto* before = row_before(id, into);
        const auto* row = before && before->absent ? nullptr : before && before->fleet ? &*before->fleet : batch.fleet(id);
        if (!row) return nullptr;
        // Every entry that takes a ship away kept the fleet with it; what a later entry brings in stood elsewhere.
        auto now = *row;
        std::erase_if(now.members, [&](const auto& member) {
            if (const auto* earlier = row_before(member.id, into); earlier && earlier->absent) return true;
            const auto* ship = object(member.id, into);
            return ship && ship->container != id;
        });
        return &fleets_now.insert_or_assign(id, std::move(now)).first->second;
    }
    gc::PlayerId planet_owner(const gc::PlanetId planet) const override {
        if (recorded) {
            const auto world = found_world();
            const auto rows = world->planets();
            const auto at = std::ranges::find(rows, planet, &gc::Planet::id);
            return at != rows.end() ? at->owner : 0;
        }
        const auto* row = batch.planet(planet);
        return row ? row->owner : 0;
    }
    const gc::GalacticSession::RepeatedRow* departing(const sim::EntityId id) const override {
        const auto* row = batch.script_removed(id) ? nullptr : row_before(id);
        return row && !row->absent ? row : nullptr;
    }
    core::Result<FleetReceipt> lift(const gc::PlayerId player, const sim::EntityId unit, const gc::FleetId target) override {
        if (!recorded || !batch.script_orders_open()) return batch.stage_script_launch(player, unit, target);
        // The unit's first open lift: if it went elsewhere, the live game refused this one.
        const auto* entry = next_entry([&](const auto& effect) {
            return effect.kind == gc::NativeEffectKind::launch && journal_field(effect, 4, 8) == unit && order_receipt(effect).admitted; });
        if (!entry || journal_field(*entry, 0, 4) != player || journal_field(*entry, 12, 8) != target)
            return core::Result<FleetReceipt>::success({false, 0, gc::GalacticRejectReason::none});
        const auto* row = object(unit, target);
        const auto from = row ? row->planet : gc::PlanetId{};
        pass(*entry);
        batch.repeat_script_lift(from);
        return core::Result<FleetReceipt>::success({true, order_receipt(*entry).object, gc::GalacticRejectReason::none});
    }
    core::Result<FleetReceipt> order_fleet(const gc::PlayerId player, const gc::CommandPayload& order) override {
        const auto* merge = std::get_if<gc::MergeFleets>(&order);
        const auto* move = std::get_if<gc::MoveFleet>(&order);
        if (const auto made = move ? hops.find(move->fleet) : hops.end(); made != hops.end()) return batch.stage_script_fleet(player, made->second);
        if (!recorded || !batch.script_orders_open()) return batch.stage_script_fleet(player, order);
        if (merge && (batch.script_removed(merge->source) || batch.script_removed(merge->target)))
            return refused<FleetReceipt>("a script fleet merge requires two live fleets");
        if (move && batch.script_removed(move->fleet)) return refused<FleetReceipt>("a script fleet move requires a live fleet");
        const auto* entry = merge ? next_entry([&](const auto& effect) {
                const auto written = fleet_order(effect);
                const auto* same = written ? std::get_if<gc::MergeFleets>(&*written) : nullptr;
                return same && same->source == merge->source && same->target == merge->target && order_receipt(effect).admitted; })
            : move ? next_entry([&](const auto& effect) { return script_move(effect, move->fleet).has_value(); }) : nullptr;
        if (entry && move) {
            // #13600: the whole path, as the call worked it out on the world that its service found. A hop that is shorter or longer is
            // another call's, and the live game refused this one.
            if (script_move(*entry, move->fleet)->path != move->path) entry = nullptr;
        }
        if (!entry || journal_field(*entry, 0, 4) != player || (move && hop_refused(player, move->fleet, *entry)))
            return core::Result<FleetReceipt>::success({false, 0, gc::GalacticRejectReason::none});
        pass(*entry);
        batch.repeat_script_fleet_order();
        return core::Result<FleetReceipt>::success({true, order_receipt(*entry).object, gc::GalacticRejectReason::none});
    }
    // #13575: whether the live game refused this hop at the running call, so that a later call of the step wrote the entry: as for a creation
    // (ask_first), when another open entry stands before it. The fleet rules refuse without an error, so their receipt says it. They are asked
    // for the recorded order, which is this call's if the entry is. A pause is no matter of the world that the service found.
    bool hop_refused(const gc::PlayerId player, const gc::FleetId fleet, const gc::NativeEffect& entry) const {
        const auto* batch_then = another_before(entry) ? live(&entry) : nullptr;
        if (!batch_then) return false;
        auto then = batch_then->batch;
        const auto receipt = then.stage_script_fleet(player, *script_move(entry, fleet));
        return receipt && !receipt.value().admitted && receipt.value().reason != gc::GalacticRejectReason::paused;
    }
    bool movement_held{};
    void hold_movement() override { movement_held = true; }
    bool movement_conflict_pending() const override {
        if (movement_held) return true;
        if (recorded && !reached) reached = reached_entry(world(), players_of_ai());
        return world().has_carried_conflict(reached);
    }
    std::optional<gc::PlanetId> repeated_hop(const gc::FleetId fleet) const override {
        const auto planet = [](const gc::MoveFleet& move) { return move.path.size() == 2 ? move.path[1] : gc::PlanetId{}; };
        if (const auto made = hops.find(fleet); made != hops.end()) return planet(made->second);
        const auto* entry = next_entry([&](const auto& effect) { return script_move(effect, fleet).has_value()
            || (effect.kind == gc::NativeEffectKind::orbit_recheck && journal_field(effect, 4, 8) == fleet); });
        if (!entry) return std::nullopt;
        const auto move = script_move(*entry, fleet);
        return move ? planet(*move) : gc::PlanetId{};
    }
    // A script's movement block orders one hop straight from planet to planet, or a run through held planets; the AI's own
    // one-hop orders are not straight.
    static std::optional<gc::MoveFleet> script_move(const gc::NativeEffect& effect, const gc::FleetId fleet) {
        auto order = fleet_order(effect);
        const auto* move = order ? std::get_if<gc::MoveFleet>(&*order) : nullptr;
        return move && move->fleet == fleet && move->path.size() >= 2 && (move->straight || move->path.size() > 2)
            && order_receipt(effect).admitted ? std::optional(*move) : std::nullopt;
    }
    // The first entry not repeated yet that `takes` accepts.
    template<class Takes> const gc::NativeEffect* next_entry(const Takes& takes) const {
        if (!recorded) return nullptr;
        for (const auto& effect : recorded->entries) if (!passed.contains(effect.sequence) && takes(effect)) return &effect;
        return nullptr;
    }
    void pass(const gc::NativeEffect& effect) { if (passed.insert(effect.sequence).second) taken.push_back(effect.sequence); }
    template<class Takes> bool take(const Takes& takes) {
        const auto* entry = next_entry(takes);
        if (entry) pass(*entry);
        return entry != nullptr;
    }
    // #13296: whether the live game's journal was full before the running call, when the recording says what the service found in it: the
    // room it had then, against the entries that its earlier calls have repeated and those that they counted without one.
    bool full_as_recorded(const std::size_t orders) const {
        return passed.size() - taken.size() + orders >= shared->world->native_journal_room() + *recorded->later;
    }
    // Whether the live game's journal was full at a call that has no entry. A journal only grows, so an entry of a later call says
    // that it was not. Until a call has repeated its entry, a creation, a payment or a fleet order can be the AI's.
    // #13477: after a call of this service that wrote none, what that call kept is free again when the service ends. A later entry
    // can then be a later service's and says nothing. `after_silent`: such a call stands before the running one, which itself may just
    // have found no entry.
    bool repeated_journal_full(const std::size_t orders, const bool after_silent) const {
        if (after_silent) return orders >= room_after(surely_found());
        const auto last = last_repeated();
        return !later_entry(last) && orders >= repeated_journal_room(*shared->world, last);
    }
    // The room of a journal that ends with this entry of the completed frontier; 0: with the last one before that frontier.
    std::size_t room_after(const std::uint64_t sequence) const {
        const auto effects = entries_now(*shared->world);
        const auto after = std::ranges::upper_bound(effects, sequence, {}, &gc::NativeEffect::sequence);
        return shared->world->native_journal_room() + static_cast<std::size_t>(effects.end() - after);
    }
    // The last entry that surely stands before the running call: one that a call has repeated or that no script can have written. An
    // entry that the AI or a later call can have written is not counted: without its writer nothing says which.
    std::uint64_t surely_found() const { return std::max(reached_entry(*shared->world, players_of_ai(), true), last_repeated()); }
    // The last entry that a call of this service or of an earlier one has repeated.
    std::uint64_t last_repeated() const { return std::max(recorded->repeated, passed.empty() ? std::uint64_t{} : *passed.rbegin()); }
    bool later_entry(const std::uint64_t last) const {
        return std::ranges::any_of(recorded->entries, [&](const auto& effect) { return effect.sequence > last && effect.sequence >= scripted(); });
    }
    // What the live game answered this call, as far as the world that the service found says it.
    Values attempt(const std::string_view action, const auth::ValueList& args, const gc::NativeEffect* const entry = nullptr) const {
        explained = true;
        const auto* batch_then = live(entry);
        if (!batch_then) return Values::success({});
        auto copy = *batch_then;
        return copy.act(action, args);
    }
    // Another open entry comes before the one that says what this call asks for: the live game can have declined this call, and taken the
    // same call after that change, wherever it was (#13341). Without one nothing changed between the two, so the entry is this call's.
    Values ask_first(const std::string_view action, const auth::ValueList& args, const gc::NativeEffect& entry) const {
        return another_before(entry) ? attempt(action, args, &entry) : Values::success({});
    }
    bool another_before(const gc::NativeEffect& entry) const {
        return next_entry([&](const auto& effect) { return effect.sequence < entry.sequence; }) != nullptr;
    }
    // The live game declined a call: it has no entry. apply() asks for the reason; a call that attempt() takes is declined with this text.
    static Values decline(const std::string_view name) {
        return refused<auth::ValueList>(std::string(name) + ": the recorded game declined this call");
    }
    // Whether an open script entry before a creation's changes the planet: another creation, a removal, a lift, a departure or a change
    // of its owner. The journal keeps the calls in order, so the creation came after that change, and this call, which comes before it,
    // is not the one that wrote it.
    bool waits_for_change(const gc::NativeEffect& creation, const gc::PlanetId planet) const {
        using Kind = gc::NativeEffectKind;
        return next_entry([&](const auto& effect) {
            if (effect.sequence >= creation.sequence || effect.sequence < scripted()) return false;
            if (effect.kind == Kind::story_reward) return journal_field(effect, 5, 8) == planet;
            if (effect.kind == Kind::magic) return word(effect, 2) == planet;
            if (effect.kind != Kind::object_despawn && effect.kind != Kind::launch && effect.kind != Kind::fleet) return false;
            const auto order = fleet_order(effect);
            const auto* move = order ? std::get_if<gc::MoveFleet>(&*order) : nullptr;
            if (move) return !move->path.empty() && move->path.front() == planet;
            if (effect.kind == Kind::fleet) return false;
            const auto rows = shared->world->repeated_rows(journal_field(effect, effect.kind == Kind::launch ? 4 : 0, 8));
            return std::ranges::any_of(rows, [&](const auto& row) {
                return row.sequence == effect.sequence && row.object && row.object->planet == planet; });
        }) != nullptr;
    }
    Values repeat_spawn(const std::string_view action, const auth::ValueList& args) {
        const auto player = args.size() == 3 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto planet = args.size() == 3 ? handle_id(args[1], script::foc::handle_game_object) : std::nullopt;
        const auto type = args.size() == 3 ? handle_id(args[2], script::foc::handle_type) : std::nullopt;
        const auto* entry = player && planet && type ? next_entry([&](const auto& effect) { return effect.kind == gc::NativeEffectKind::magic
            && !(word(effect, 4) & ga::economic_replay::magic_cancels_returns)
            && word(effect, 1) == *player && word(effect, 2) == *planet && word(effect, 3) == *type; }) : nullptr;
        if (!entry || !batch.script_creations_open(*planet) || waits_for_change(*entry, *planet)) return decline("Spawn_Unit");
        if (auto tried = ask_first(action, args, *entry); !tried) return tried;
        pass(*entry);
        batch.repeat_script_request();
        constexpr std::size_t count_at = 4, first_at = 5;
        if ((word(*entry, count_at) & ga::economic_replay::magic_count_mask) == 0) return Values::success({});
        return Values::success({auth::Value{std::vector<auth::Value>{object_value(word(*entry, first_at))}}});
    }
    Values repeat_removal(const auth::ValueList& args) {
        const auto id = args.size() == 1 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        // What an earlier call of this service removed stays removed: the second call is no error.
        if (id && batch.script_removed(*id)) return Values::success({});
        if (const auto* row = id ? fleet(*id, {}) : nullptr; row && !row->members.empty()
            && std::ranges::all_of(row->members, [&](const auto& member) { return batch.script_removed(member.id); })) {
            batch.repeat_script_removal(std::span(&*id, 1)); // without a ship left the fleet goes without an entry
            return Values::success({});
        }
        const auto* entry = id ? next_entry([&](const auto& effect) {
            return effect.kind == gc::NativeEffectKind::object_despawn && journal_field(effect, 0, 8) == *id; }) : nullptr;
        if (!entry || !batch.script_removals_open()) return decline("Despawn");
        pass(*entry);
        batch.repeat_script_request();
        batch.repeat_script_removal(shared->world->repeated_losses(entry->sequence));
        return Values::success({});
    }
    Values repeat_payment(const std::string_view action, const auth::ValueList& args) {
        const auto player = args.size() == 2 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto* number = args.size() == 2 ? std::get_if<script::numeric::LuaNumber>(&args[1].data) : nullptr;
        const auto amount = number ? script::numeric::to_fixed(*number) : refused<sim::math::Fixed>("");
        const auto* entry = player && amount ? next_entry([&](const auto& effect) { return effect.kind == gc::NativeEffectKind::cash
            && word(effect, 1) == *player && word(effect, 2) == static_cast<std::uint64_t>(amount.value().raw()); }) : nullptr;
        // A payment only needs room among the service's requests, as a creation at no planet does.
        if (!entry || !batch.script_creations_open(gc::PlanetId{})) return decline("Give_Money");
        if (auto tried = ask_first(action, args, *entry); !tried) return tried;
        pass(*entry);
        batch.repeat_script_request();
        return Values::success({}); // as give_money
    }
    // An AI-usage write: its entry names the actor and both flags, 0 for the one that the call leaves alone, else 1 or 2.
    Values repeat_usage(const std::string_view action, const auth::ValueList& args) {
        auto answer = act(action, args);
        const bool prevents = action == "galactic.story_prevent_ai_usage";
        const auto* written = answer && prevents ? std::get_if<bool>(&answer.value().front().data) : nullptr;
        if (!answer || (prevents && !(written && *written))) return answer;
        const auto value = std::get<bool>(args[1].data) ? 2U : 1U;
        // None for an actor that a later call of the service removes.
        static_cast<void>(take([&, actor = std::get<auth::Handle>(args[0].data).id](const auto& effect) {
            return effect.kind == gc::NativeEffectKind::story_ai_usage && journal_field(effect, 0, 8) == actor
                && journal_field(effect, 8, 1) == (prevents ? value : 0U) && journal_field(effect, 9, 1) == (prevents ? 0U : value); }));
        return answer;
    }
    Values repeat_owner(const std::string_view action, const auth::ValueList& args) {
        const auto planet = args.size() == 2 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        const auto player = args.size() == 2 ? handle_id(args[1], script::foc::handle_player) : std::nullopt;
        if (!planet || !player || !batch.planet(*planet)) return act(action, args);
        auto tried = attempt(action, args);
        if (!tried) return tried;
        const auto owner = static_cast<gc::PlayerId>(*player);
        const auto previous = batch.script_planet_owner(*planet).value_or(planet_owner(*planet));
        if (previous == owner) return tried;
        const auto next = [&](const std::uint64_t operation) { return next_entry([&](const auto& effect) {
            return effect.kind == gc::NativeEffectKind::story_reward && journal_field(effect, 0, 1) == operation && journal_field(effect, 5, 8) == *planet; }); };
        const auto* site = next(site_operation);
        const auto* departure = next(departure_operation);
        // Older recordings can contain a transfer between players of the same faction.
        // Honour that entry, but a silent call must leave a later transfer alone.
        if (!site || journal_field(*site, 1, 4) != owner) {
            if (gc::same_planet_faction(found_world()->players(), previous, owner)) return tried;
            return decline("Change_Owner");
        }
        if (!departure) return decline("Change_Owner");
        departure_first = departure->sequence < site->sequence;
        pass(*site); pass(*departure);
        batch.repeat_script_planet_owner(*planet, owner, shared->world->repeated_losses(departure->sequence));
        return tried;
    }
    Values repeat(const std::string_view action, const auth::ValueList& args) {
        if (action == "galactic.spawn_unit") return repeat_spawn(action, args);
        if (action == "galactic.object_despawn") return repeat_removal(args);
        if (action == "galactic.give_money") return repeat_payment(action, args);
        if (action == "galactic.story_prevent_ai_usage" || action == "galactic.prefer_ground") return repeat_usage(action, args);
        if (action == "galactic.story_change_owner") return repeat_owner(action, args);
        return act(action, args); // these ask lift, order_fleet and on_publish for their entries
    }

    Values spawn(const auth::ValueList& args) {
        // RGC-176..178: Spawn_Unit(player, planet, type) through the journaled native creation; the script receives the new object
        // of the requested type (a fleet creation yields its first ship); an empty list is a null creation.
        const auto player = args.size() == 3 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto planet = args.size() == 3 ? handle_id(args[1], script::foc::handle_game_object) : std::nullopt;
        const auto type = args.size() == 3 ? handle_id(args[2], script::foc::handle_type) : std::nullopt;
        if (!player || !planet || !type || *player > std::numeric_limits<gc::PlayerId>::max())
            return refused<auth::ValueList>("Spawn_Unit requires a player, planet and type");
        if (!shared->rules.placement) return refused<auth::ValueList>("Spawn_Unit requires the campaign's creation placement");
        ga::ActionRequest request; request.kind = ga::ActionKind::magic; request.player = static_cast<gc::PlayerId>(*player);
        request.target = *planet; request.type = *type;
        const sim::InlineExecutor inline_executor;
        const auto* chosen = shared->rules.executor ? shared->rules.executor() : nullptr;
        const auto& executor = chosen ? *chosen : static_cast<const sim::PartitionExecutor&>(inline_executor);
        const auto& placement = shared->rules.placement;
        const auto first_birth = batch.actor_changes().size();
        // The creation writes into this batch before the refusals below can look at it; a refused spawn gives the batch back
        // as it was, by replaying the admitted actions (restore_admitted). No copy is kept from before each creation: that
        // made every creation copy the whole batch, a cost growing with the creations before it (#10829).
        std::optional<gc_profile::Scope> part(std::in_place, gc_profile::Phase::spawn_create);
        auto made = batch.create_force({request.player, request.target, request.type, {}}, [&](const auto& view, auto frontier) {
            auto placed = placement(request, view, frontier);
            if (placed) placed.value().announce_construction = true; // RGC-91
            return placed;
        }, executor);
        if (!made) return Values::failure(made.error());
        // The AI reads these births' facts when the batch publishes; a type it cannot represent would fail that handler after
        // the world began to change, so the spawn is refused here, on this private copy, as an error of the script.
        // In the batch of live() the new objects have the identities of the recorded ones. An AI that plays beside the replay holds those
        // already and would refuse them as born twice, so it is not asked about a creation when the finished world has given one of them out.
        part.emplace(gc_profile::Phase::spawn_probe);
        const auto births = batch.actor_changes().subspan(first_birth);
        const bool given_out = found && std::ranges::any_of(births, [&](const auto& birth) { return birth.actor < shared->world->next_entity_id(); });
        if (shared->rules.birth_probe && !given_out) {
            const auto base = found_world();
            if (auto probed = shared->rules.birth_probe(*base, batch, births, executor); !probed) {
                if (auto restored = restore_admitted(); !restored) return Values::failure(restored.error());
                return refused<auth::ValueList>("Spawn_Unit: the AI cannot take this creation: " + probed.error().message);
            }
        }
        part.reset();
        auto payload = ga::economic_replay::magic(request, made.value(), true);
        // One journal entry carries at most this many bytes; a creation that returns more objects is refused here, on the
        // batch's private copy, instead of failing after the world began to change at publication.
        if (payload.size() > gc::galactic_replay_max_payload) {
            if (auto restored = restore_admitted(); !restored) return Values::failure(restored.error());
            return refused<auth::ValueList>("Spawn_Unit creates more objects than one journal entry can carry");
        }
        batch.stage_script_journal(gc::NativeEffectKind::magic, payload);
        effects.emplace_back(gc::NativeEffectKind::magic, std::move(payload));
        if (made.value().empty()) return Values::success({});
        if (!made.value().front()) return refused<auth::ValueList>("magic identity exceeds the Lua handle range");
        return Values::success({auth::Value{std::vector<auth::Value>{object_value(made.value().front())}}});
    }
    // The account as this batch's calls have left it. In a replay the world has every payment of the step already: this is the account
    // that the service found, with what its own entries since then have paid in and, for a bribed hop, taken out (#13601).
    std::optional<sim::math::Fixed> credits_now(const gc::PlayerId player) const {
        if (!recorded) return batch.credits(player);
        // A cash grant may have been clamped differently when published after
        // a capture. Script reads still see the private, pre-publication batch.
        if (departure_first) {
            if (const auto* staged = live(nullptr)) return staged->batch.credits(player);
        }
        const auto& economy = found_world()->player_economy();
        if (!economy) return std::nullopt;
        const auto account = std::ranges::find(economy->players, player, &gc::GalacticPlayerEconomy::player);
        if (account == economy->players.end()) return std::nullopt;
        auto raw = account->credits.raw();
        constexpr std::size_t paid_at = 4;
        if (!reached) reached = reached_entry(*shared->world, players_of_ai());
        for (const auto& effect : recorded->entries) {
            // An entry that an older recording leaves to the AI is in the found account already.
            if (effect.sequence <= *reached || !passed.contains(effect.sequence)) continue;
            if (effect.kind == gc::NativeEffectKind::cash && word(effect, 1) == player) raw += static_cast<std::int64_t>(word(effect, paid_at));
            if (effect.kind == gc::NativeEffectKind::fleet) raw += shared->world->repeated_credit_change(effect.sequence, player).raw();
        }
        return sim::math::Fixed::from_raw(raw);
    }
    // The same for the tech level (#13530).
    std::optional<std::int64_t> level_now(const gc::PlayerId player) const {
        if (const auto set = levels.find(player); set != levels.end()) return set->second;
        const auto world = found_world();
        const auto& economy = world->player_economy();
        if (!economy) return std::nullopt;
        const auto account = std::ranges::find(economy->players, player, &gc::GalacticPlayerEconomy::player);
        return account == economy->players.end() ? std::nullopt : std::optional(account->current_tech);
    }
    Values prevent(const auth::ValueList& args) {
        // RGC-178 / L-57: only an actor whose owner has an AI pool; any other owner (a human seat) is a warning without effect,
        // never a script error. The second element names the refusal: "actor" (no such actor) or "pool" (no AI pool).
        const auto id = args.size() == 2 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        const auto* value = args.size() == 2 ? std::get_if<bool>(&args[1].data) : nullptr;
        if (!id || !value) return refused<auth::ValueList>("Prevent_AI_Usage requires an actor and Boolean");
        const auto* row = actor(*id);
        if (!row) return Values::success({auth::Value{false}, auth::Value{std::string("actor")}});
        if (!shared->rules.ai_players.contains(row->owner)) return Values::success({auth::Value{false}, auth::Value{std::string("pool")}});
        if (recorded) return Values::success({auth::Value{true}});
        if (auto staged = batch.stage_actor_ai_usage(*id, *value, std::nullopt); !staged) return Values::failure(staged.error());
        return Values::success({auth::Value{true}});
    }
    Values prefer_ground(const auth::ValueList& args) {
        const auto id = args.size() == 2 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        const auto* value = args.size() == 2 ? std::get_if<bool>(&args[1].data) : nullptr;
        if (!id || !value) return refused<auth::ValueList>("Set_Prefer_Ground_Over_Space requires an actor and Boolean");
        const auto* row = actor(*id);
        if (!row || row->dead || row->delete_pending)
            return refused<auth::ValueList>("Set_Prefer_Ground_Over_Space requires a live actor");
        if (recorded) return Values::success({});
        if (auto staged = batch.stage_actor_ai_usage(*id, std::nullopt, *value); !staged) return Values::failure(staged.error());
        return Values::success({});
    }
    Values give_money(const auth::ValueList& args) {
        const auto player_id = args.size() == 2 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto* number = args.size() == 2 ? std::get_if<script::numeric::LuaNumber>(&args[1].data) : nullptr;
        if (!player_id || !number) return refused<auth::ValueList>("Give_Money requires a player and numeric amount");
        if (*player_id > std::numeric_limits<gc::PlayerId>::max()) return refused<auth::ValueList>("cash player exceeds identity range");
        const auto player = static_cast<gc::PlayerId>(*player_id);
        const auto& table = shared->rules.live_credit_multipliers ? *shared->rules.live_credit_multipliers : shared->rules.credit_multipliers;
        const auto multiplier = table.find(player);
        if (multiplier == table.end()) return refused<auth::ValueList>("cash requires the player's selected multiplier");
        auto amount = script::numeric::to_fixed(*number);
        if (!amount) return Values::failure(amount.error());
        // WGA-100: the difficulty's factor is a computer player's only, so not while a human plays its faction.
        const auto factor = batch.credit_factor(player, multiplier->second);
        auto actual = batch.add_credits(player, amount.value(), factor);
        if (!actual) return Values::failure(actual.error());
        const auto balance = batch.credits(player);
        if (!balance) return refused<auth::ValueList>("cash names a player without an account");
        credits.push_back({gc::GalacticSession::CreditNotification::Kind::windfall, player, *balance, actual.value(), {}});
        auto payload = ga::economic_replay::cash(player, amount.value(), factor, actual.value());
        batch.stage_script_journal(gc::NativeEffectKind::cash, payload,
            [player, delta = amount.value(), factor](sim::math::Fixed paid) {
                return ga::economic_replay::cash(player, delta, factor, paid);
            });
        effects.emplace_back(gc::NativeEffectKind::cash, std::move(payload));
        return Values::success({});
    }

    std::optional<PlayerStanceRead> stance(const auth::ValueList& args, gc::PlayerId& player, gc::PlayerId& other) const {
        const auto first = args.size() >= 2 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto second = args.size() >= 2 ? handle_id(args[1], script::foc::handle_player) : std::nullopt;
        constexpr auto limit = std::numeric_limits<gc::PlayerId>::max();
        if (!first || !second || *first > limit || *second > limit) return std::nullopt;
        player = static_cast<gc::PlayerId>(*first); other = static_cast<gc::PlayerId>(*second);
        auto read = read_player_stance(*found_world(), player, other);
        if (const auto staged = stances.find({player, other}); read && staged != stances.end())
            read = PlayerStanceRead{staged->second, !staged->second};
        return read;
    }
    // #6819 / TL-24: Make_Ally and Make_Enemy set one player's stance toward the other, one direction only.
    Values set_stance(const auth::ValueList& args) {
        gc::PlayerId player{}, other{};
        const auto* ally = args.size() == 3 ? std::get_if<bool>(&args[2].data) : nullptr;
        if (!ally || !stance(args, player, other)) return refused<auth::ValueList>("a stance requires two players of the galaxy");
        if (player == other) return Values::success({}); // a player stays its own ally
        const auto value = *ally ? gc::GalacticSession::PlayerStance::ally : gc::GalacticSession::PlayerStance::enemy;
        stances[{player, other}] = *ally;
        on_publish([player, other, value](gc::GalacticSession& world) { return world.set_player_stance(player, other, value); }, 1,
            [player, other, value](const gc::NativeEffect& effect) {
                return effect.kind == gc::NativeEffectKind::player_stance && journal_field(effect, 0, 4) == player
                    && journal_field(effect, 4, 4) == other && journal_field(effect, 8, 1) == static_cast<std::uint64_t>(value); });
        return Values::success({});
    }

    // The command-journal entries publication will write: the batch's journal steps and removals, the publication writes'
    // entries, and one for each AI-usage write on an actor that survives the batch.
    std::size_t journal_entries() const {
        std::size_t entries = batch.script_journal_entries() + publish_journal;
        if (!batch.has_script_removals()) return entries + batch.script_usage_entries();
        // Whether an actor was removed is a walk over the batch, so it is asked only of the changes that write.
        for (const auto& change : batch.actor_changes())
            if ((change.prevent_ai_usage || change.prefer_ground) && !batch.script_removed(change.actor)) ++entries;
        return entries;
    }
    // journal_entries() >= room, asked before every action. A removal only takes AI-usage writes off the count, so while
    // the count with all of them fits, none has to be looked up (IB3: a step that spawns thousands asks this each time).
    bool journal_full() const {
        const auto& world = *shared->world;
        const auto room = world.native_journal_room();
        if (batch.script_journal_entries() + publish_journal + batch.script_usage_entries() < room) return false;
        return journal_entries() >= room;
    }

    Values apply(std::string_view action, const auth::ValueList& args) override {
        // Every action may add a command-journal entry. A full journal is a refusal of this action (a script error for
        // the caller), checked here so that publication cannot be the place a limit is first met.
        if (recorded) {
            taken.clear(); order_asked = explained = false;
            const auto orders = repeated_orders;
            const auto stances_before = stances;
            const bool silent_before = silent;
            const bool held_before = movement_held;
            auto answer = repeat(action, args);
            // #13477: with an entry, the call found all entries before that one or wrote them itself, now or later, and what its
            // service had kept beside them. Where that leaves no room, the live game refused this call, and the entry is a later one's.
            const bool full = !order_asked && (recorded->later ? full_as_recorded(orders) : taken.empty() ? repeated_journal_full(orders, silent_before)
                : orders >= room_after(*std::ranges::min_element(taken) - 1));
            if (answer && !full) {
                admitted.emplace_back(action, args);
                return answer;
            }
            for (const auto sequence : taken) passed.erase(sequence); // a call that fails wrote nothing
            repeated_orders = orders; stances = stances_before; silent = silent_before;
            movement_held = held_before;
            if (full) return refused<auth::ValueList>("the galactic command journal is full");
            // #13298: the reason of the live game. An order that found no room has given its own.
            if (!explained && !order_asked)
                if (auto tried = attempt(action, args); !tried) return tried;
            return answer;
        }
        if (journal_full())
            return refused<auth::ValueList>("the galactic command journal is full");
        auto result = act(action, args);
        if (result) admitted.emplace_back(action, args);
        return result;
    }
    core::Result<void> restore_admitted() {
        batch = captured;
        movement_held = false;
        effects.clear(); credits.clear(); publish_writes.clear(); publish_journal = 0; stances.clear(); index.reset();
        for (const auto& [action, args] : admitted)
            if (auto again = act(action, args); !again) return core::Result<void>::failure(again.error());
        return core::Result<void>::success();
    }
    Values act(std::string_view action, const auth::ValueList& args) {
        if (action == "galactic.story_prevent_ai_usage") return prevent(args);
        if (action == "galactic.prefer_ground") return prefer_ground(args);
        if (action == "galactic.spawn_unit") return spawn(args);
        if (action == "galactic.give_money") return give_money(args);
        if (action == "galactic.set_stance") return set_stance(args);
        if (action == verb_keep_journal_entry) {
            const auto kept = keep_technology_entry(args);
            return kept ? Values::success({}) : Values::failure(kept.error());
        }
        if (const auto extension = shared->rules.verbs.find(action); extension != shared->rules.verbs.end()) return extension->second(*this, args);
        return refused<auth::ValueList>("unknown world immediate action " + std::string(action), auth::codes::missing_api);
    }
    Values query(std::string_view name, const auth::ValueList& args) const override {
        if (const auto extension = shared->rules.queries.find(name); extension != shared->rules.queries.end()) return extension->second(*this, args);
        if (name == "galactic.player_stance") {
            gc::PlayerId player{}, other{};
            const auto read = stance(args, player, other);
            return read ? Values::success({auth::Value{read->allied}, auth::Value{read->enemy}})
                : refused<auth::ValueList>("a stance requires two players of the galaxy");
        }
        if (name == "galactic.human_controls") { // no value: the campaign has no seat-control policy
            const auto player = args.size() == 1 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
            if (!player || *player > std::numeric_limits<gc::PlayerId>::max()) return refused<auth::ValueList>("invalid human control query player");
            const auto human = gc::human_controls(*shared->world->snapshot(), static_cast<gc::PlayerId>(*player));
            return human ? Values::success({auth::Value{*human}}) : Values::success({});
        }
        if (name == "galactic.credits" || name == "galactic.tech_level") {
            const auto player = args.size() == 1 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
            if (!player || *player > std::numeric_limits<gc::PlayerId>::max()) return refused<auth::ValueList>("invalid credit query player");
            if (name == "galactic.tech_level") {
                const auto level = level_now(static_cast<gc::PlayerId>(*player));
                return level ? Values::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(*level)))})
                    : refused<auth::ValueList>("tech level query has no account");
            }
            const auto amount = credits_now(static_cast<gc::PlayerId>(*player));
            return amount ? Values::success({auth::Value::number(script::numeric::from_fixed(*amount))})
                : refused<auth::ValueList>("credit query has no account");
        }
        if (name != "galactic.created_valid" && name != "galactic.created_type" && name != "galactic.created_owner"
            && name != "galactic.created_position")
            return refused<auth::ValueList>("unknown world immediate query " + std::string(name), auth::codes::missing_api);
        const auto id = args.size() == 1 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        const auto* object = id ? batch.created_object(*id) : nullptr;
        if (!object) return Values::success({}); // existing and dead handles use the ordinary completed view
        if (name == "galactic.created_valid") return Values::success({auth::Value{true}});
        if (name == "galactic.created_type") return Values::success({auth::Value{auth::Handle{script::foc::handle_type, object->original_type}}});
        if (name == "galactic.created_owner") return Values::success({auth::Value{auth::Handle{script::foc::handle_player, object->owner}}});
        const auto* planet = batch.planet(object->planet);
        if (!planet) return refused<auth::ValueList>("created object has no planet");
        std::vector<auth::Value> position{auth::Value::number(script::numeric::from_fixed(planet->position.x)),
            auth::Value::number(script::numeric::from_fixed(planet->position.y)), auth::Value::number(script::numeric::from_fixed(planet->position.z))};
        return Values::success({auth::Value{std::move(position)}});
    }
};

struct WorldHost final : auth::ImmediateEffectHost {
    std::shared_ptr<const Shared> shared;
    explicit WorldHost(std::shared_ptr<const Shared> owner) : shared(std::move(owner)) {}
    core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
        using Result = core::Result<std::unique_ptr<auth::ImmediateEffectState>>;
        auto shadow = shared->world->begin_native_actions(shared->max_requests);
        if (!shadow) return Result::failure(shadow.error());
        return Result::success(std::make_unique<WorldBatch>(shared, std::move(shadow).value()));
    }
    core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState> state) override {
        const auto* batch = dynamic_cast<const WorldBatch*>(state.get());
        if (!batch || batch->shared != shared) return refused<void>("world immediate publication requires its own batch");
        auto& world = *shared->world;
        // #13296: what the publication writes is this script service's. A replay counts the services as the live game did.
        const gc::GalacticSession::NativeAuthorScope author(world, world.count_script_service());
        // Publication below changes the world step by step: everything a script's data can make fail is settled before
        // the first step. The journal is that: its bound, sequence and phase order for every entry the batch will write.
        // A replay has the batch's entries in the journal already.
        if (!batch->recorded && !world.native_journal_can_take(batch->journal_entries()))
            return refused<void>("the galactic command journal cannot take this batch");
        // From here the world changes step by step. What can still fail is a violated internal invariant of the world
        // (a commit that disagrees with its own admission, a handler without its owner): not reachable from script data.
        // Such a failure may leave the world half published, so it is reported with the session-abort code, which the
        // scheduler keeps terminal. Only the refusal above fails a script instance.
        const gc_profile::Scope publish_scope(gc_profile::Phase::native_publish);
        // Each step below republishes the snapshot, and a batch of hundreds of creations then built it hundreds of times, the
        // cost growing with the objects (the first galactic step of a mod start). Inside a snapshot batch a write only marks it
        // stale: it is built once on the next read, so every reader sees what an immediate build would have shown.
        struct SnapshotBatch {
            gc::GalacticSession& session; bool open{true};
            explicit SnapshotBatch(gc::GalacticSession& value) noexcept : session(value) { session.begin_snapshot_batch(); }
            void finish() { if (open) { open = false; session.end_snapshot_batch(); } }
            ~SnapshotBatch() { if (open) { try { session.end_snapshot_batch(); } catch (...) {} } }
        } snapshot_batch(world);
        auto result = publish_steps(world, batch);
        snapshot_batch.finish();
        if (!result) {
            auto error = result.error();
            error.code = std::string(auth::codes::session_abort);
            return core::Result<void>::failure(std::move(error));
        }
        return result;
    }
    static core::Result<void> publish_steps(gc::GalacticSession& world, const WorldBatch* batch) {
        if (batch->recorded) {
            // #12995: the entries that this service repeated are passed, each by itself, so that no later call of the replay takes them
            // again and an entry before them that nobody has repeated yet stays open.
            if (auto committed = world.commit_native_actions(batch->captured, false, true); !committed) return committed;
            for (const auto sequence : batch->passed) world.pass_repeated_entry(sequence);
            if (auto told = world.deliver_script_conquests(world.running_author()); !told) return told;
            for (const auto& write : batch->publish_writes)
                if (auto written = write(world); !written) return written;
            return core::Result<void>::success();
        }
        // Births reach the AI as ordinary actor-change notifications (not prepared here), with the staged AI-usage writes in
        // call order among them.
        if (auto committed = world.commit_native_actions(batch->batch, false, true); !committed) return committed;
        if (!batch->batch.has_script_removals() && !batch->batch.has_script_launches()) for (const auto& [kind, payload] : batch->effects)
            if (auto recorded = world.append_native_effect(kind, payload); !recorded) return recorded;
        for (const auto& change : batch->batch.actor_changes()) {
            if ((change.prevent_ai_usage || change.prefer_ground) && !batch->batch.script_removed(change.actor))
                if (auto saved = world.set_story_ai_usage(change.actor, change.prevent_ai_usage, change.prefer_ground); !saved) return saved;
        }
        // A transfer batch already notified at each cash step with the then-current cap.
        if (!batch->batch.has_script_conquests()) for (const auto& notice : batch->credits)
            if (auto notified = world.notify_credit(notice); !notified) return notified;
        for (const auto& write : batch->publish_writes)
            if (auto written = write(world); !written) return written;
        return core::Result<void>::success();
    }
};
} // namespace

std::optional<PlayerStanceRead> read_player_stance(const sim::galactic::GalacticSnapshot& snapshot,
    const sim::galactic::PlayerId player, const sim::galactic::PlayerId other) {
    const auto* control = snapshot.control();
    if (!control) return std::nullopt;
    const auto find = [&](sim::galactic::PlayerId id) {
        return std::find_if(control->players.begin(), control->players.end(), [&](const auto& row) { return row.player == id; });
    };
    const auto self = find(player), at = find(other);
    if (self == control->players.end() || at == control->players.end()) return std::nullopt;
    if (player == other) return PlayerStanceRead{true, false};
    const auto same = [&](const auto& row) { return row.player == player && row.other == other; };
    PlayerStanceRead read;
    read.allied = std::any_of(control->relations.begin(), control->relations.end(),
        [&](const auto& row) { return same(row) && row.allied; });
    // The creation rules hold the enemy flag; a world without them calls two non-neutral, unallied players enemies.
    if (const auto& production = snapshot.production(); production && production->nested_creation) {
        read.enemy = std::any_of(production->nested_creation->relations.begin(), production->nested_creation->relations.end(),
            [&](const auto& row) { return same(row) && row.enemy; });
    } else {
        read.enemy = !read.allied && !self->neutral && !at->neutral;
    }
    return read;
}

std::shared_ptr<const sim::galactic::GalacticSnapshot> galactic_world_as_found(const sim::galactic::GalacticSession& world,
    const std::set<sim::galactic::PlayerId>& ai) {
    if (!world.repeats_recording()) return world.snapshot();
    return world.repeated_snapshot([&] { return reached_entry(world, ai); });
}
void pass_repeated_fleet_reward(sim::galactic::GalacticSession& world, const sim::galactic::story::Triggered& reward,
    const std::map<sim::galactic::PlanetId, std::string>& planets) {
    if (reward.reward_type != "MOVE_FLEET") return;
    const auto planet = [&](const std::size_t slot) -> gc::PlanetId {
        const auto name = reward.reward_params[slot].empty() ? std::string{} : core::to_lower(reward.reward_params[slot].front());
        for (const auto& [id, called] : planets) if (!name.empty() && core::to_lower(called) == name) return id;
        return 0;
    };
    const auto from = planet(0), to = planet(1);
    if (!from || !to) return;
    // The story runs after the step's scripts, so its entries follow every one that is passed. The step's own next entries can only be
    // those of the resident scripts, which have not run yet.
    const auto effects = entries_now(world);
    const RepeatedAuthors authors(world, world.running_author());
    std::uint64_t after = world.repeated_order();
    for (const auto& effect : effects) if (world.repeated_entry_passed(effect.sequence)) after = std::max(after, effect.sequence);
    const auto orbit = [&](const gc::GalacticSnapshot& at, const gc::FleetId id) -> const gc::Fleet* {
        const auto rows = at.fleets();
        const auto row = std::ranges::find(rows, id, &gc::Fleet::id);
        return row != rows.end() && row->orbit == from && !row->motion.transit ? &*row : nullptr;
    };
    std::vector<std::uint64_t> merges, whole; // the running run, and the last one that ends with the reward's move
    gc::FleetId target{};
    std::size_t expected{};
    for (const auto& effect : effects) {
        if (effect.sequence <= after || effect.phase != gc::NativeEffectPhase::barrier || effect.kind != gc::NativeEffectKind::fleet
            || authors.elsewhere(effect)) continue;
        const auto order = fleet_order(effect);
        if (const auto* merge = order ? std::get_if<gc::MergeFleets>(&*order) : nullptr) {
            if (merges.empty() || merge->target != target) {
                const auto found = world.repeated_snapshot_before(effect.sequence);
                const auto* first = orbit(*found, merge->target);
                if (!first || !orbit(*found, merge->source)) { merges.clear(); continue; }
                merges.clear(); target = merge->target;
                // The reward takes every fleet that this owner has at the planet.
                expected = static_cast<std::size_t>(std::ranges::count_if(found->fleets(), [&](const auto& fleet) {
                    return fleet.owner == first->owner && fleet.orbit == from && !fleet.motion.transit && fleet.id != target; }));
            }
            merges.push_back(effect.sequence);
        } else if (const auto* move = order ? std::get_if<gc::MoveFleet>(&*order) : nullptr; move && !move->straight && move->path.size() >= 2
            && move->path.front() == from && move->path.back() == to && (merges.empty() || move->fleet == target)) {
            whole = std::exchange(merges, {}); // an AI's orders of the same form can only stand before the reward's
            whole.push_back(effect.sequence);
        }
    }
    // The merges stay when the reward then found no path or its move was refused.
    if (whole.empty() && merges.size() == expected) whole = std::move(merges);
    for (const auto sequence : whole) world.pass_repeated_entry(sequence);
}
std::shared_ptr<script::authoritative::ImmediateEffectHost> make_galactic_world_immediate_host(
    sim::galactic::GalacticSession& world, GalacticWorldImmediateRules rules, std::size_t max_requests) {
    auto shared = std::make_shared<Shared>();
    shared->world = &world; shared->rules = std::move(rules); shared->max_requests = max_requests;
    return std::make_shared<WorldHost>(std::move(shared));
}
} // namespace eawr::campaign
