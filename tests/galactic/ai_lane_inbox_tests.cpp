#include "galactic_support.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "eawr/core/degradation_ledger.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <array>
#include <atomic>
#include <future>
#include <chrono>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// Async AI A2.1: the sim->AI inbox keeps every delivery kind in arrival order, and its saved block reloads to the same queue.
namespace {
namespace cp = eawr::campaign;
namespace ga = eawr::script::foc::galactic_ai;
namespace gc = eawr::sim::galactic;
using galactic_test::expect;
using Change = gc::GalacticSession::NativeActorChange;
static_assert(!std::is_default_constructible_v<cp::GalacticAiStageLosses::Held>, "an empty held test must be asked for by name");

cp::GalacticAiLaneInbox::Entry outcome(gc::PlayerId player, std::uint64_t build, bool completed) {
    return ga::NativeActions::Delivery{gc::GalacticSession::NativeProductionOutcome{player, build, completed ? build + 1000 : 0, completed}};
}
cp::GalacticAiLaneInbox::Entry movement(std::uint64_t tick, gc::PlayerId player, eawr::sim::EntityId fleet) {
    gc::GalacticEvent event; event.tick = tick; event.kind = gc::GalacticEventKind::movement_finished;
    event.producer = gc::SeatId{player}; event.subject = fleet; event.sequence = tick * 10 + player; event.value = 3;
    return ga::NativeActions::Delivery{event};
}
cp::GalacticAiLaneInbox::Entry actors(gc::PlayerId player, eawr::sim::EntityId actor) {
    ga::NativeActions::ActorChangesDelivery batch;
    batch.changes = {{Change::Kind::created, actor, 0, {}, {}, {}, {}, {}}, {Change::Kind::changed, actor + 1, 0, true, false, std::nullopt, true, false},
        {Change::Kind::lost, actor + 2, 0, {}, {}, {}, {}, {}}};
    for (const auto id : {actor, actor + 1}) {
        ga::FreestoreFacts facts; facts.object.id = id; facts.object.type = 7; facts.object.owner = player; facts.object.planet = 2;
        facts.object.kind = ga::FreestoreKind::fleet; facts.object.safe = id % 2 == 0; facts.current_type = 7; facts.parent = 2;
        facts.parent_is_planet = true; facts.ai_usable = true; facts.qualified = true; facts.prefer_ground = id % 2 == 1;
        batch.facts.emplace_back(id, facts);
    }
    return ga::NativeActions::Delivery{std::move(batch)};
}
cp::GalacticAiLaneInbox::Entry battle(std::uint64_t tick, gc::PlayerId player, bool returned) {
    cp::GalacticAiBattleFacts facts;
    facts.kind = returned ? cp::GalacticAiBattleKind::returned : cp::GalacticAiBattleKind::entered;
    facts.synchronization_tick = tick; facts.auto_resolve = returned;
    facts.conflict.id = 500 + tick; facts.conflict.planet = 2; facts.conflict.layer = cp::BattleLayer::space;
    cp::ConflictForce force; force.id = 60 + player; force.owner = player; force.parent = 50 + player; facts.conflict.forces = {force};
    if (returned) {
        cp::BattleResult result; result.conflict = facts.conflict.id; result.winner = player; result.retreat_player = player;
        result.forces = {{force.id, cp::ForceDisposition::retreated}, {force.id + 1, cp::ForceDisposition::despawned}};
        facts.result = result;
    }
    facts.fleets = {50 + static_cast<eawr::sim::EntityId>(player)};
    facts.orbiting = {40, 50 + static_cast<eawr::sim::EntityId>(player)};
    return facts;
}
std::vector<std::uint8_t> saved(const cp::GalacticAiLaneInbox& inbox) {
    std::vector<std::uint8_t> bytes; inbox.encode(bytes); return bytes;
}
std::size_t kind_of(const cp::GalacticAiLaneInbox::Entry& entry) {
    if (std::holds_alternative<cp::GalacticAiBattleFacts>(entry)) return 3;
    return std::get<ga::NativeActions::Delivery>(entry).index();
}

// Async step 2: a refused hop or purchase waits in the inbox as a consequence and survives a save.
void refusal_entries_save() {
    using Consequence = ga::refusal::Consequence;
    cp::GalacticAiLaneInbox inbox;
    inbox.push(Consequence{Consequence::Kind::movement, 2, 77, {5, 9}});
    inbox.push(outcome(1, 100, true));
    inbox.push(Consequence{Consequence::Kind::purchase, 1, 5000000001ULL, {}});
    const auto bytes = saved(inbox);
    cp::GalacticAiLaneInbox restored;
    expect(restored.restore(bytes) && restored.entries().size() == 3 && saved(restored) == bytes, "refusal consequences round-trip in arrival order");
    const auto* movement = std::get_if<Consequence>(&restored.entries().front());
    expect(movement && movement->kind == Consequence::Kind::movement && movement->player == 2 && movement->id == 77
        && movement->requests == std::vector<std::uint64_t>{5, 9}, "a movement consequence keeps the block identities it was queued for");
    // Exact layout of a one-entry block: tag length, tag, version, count, then kind, consequence kind, player, id, request count, requests.
    cp::GalacticAiLaneInbox single;
    single.push(Consequence{Consequence::Kind::movement, 2, 77, {5}});
    const auto block = saved(single);
    constexpr std::size_t tag = std::string_view("eawr-gcai-lane-inbox").size();
    const std::size_t version = 8 + tag, count = version + 8, kind = count + 8, refusal_kind = kind + 8, requests = refusal_kind + 8 * 3;
    const auto word = [&](std::vector<std::uint8_t> copy, std::size_t at, std::uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) copy[at + i] = static_cast<std::uint8_t>(value >> (i * 8U));
        return copy;
    };
    const auto refused_block = [&](const std::vector<std::uint8_t>& copy) { cp::GalacticAiLaneInbox probe; return !probe.restore(copy); };
    expect(!refused_block(block), "the one-entry block restores");
    expect(refused_block(word(block, version, 3)), "the previous block version (v3: control switches, no refusal entries) is refused");
    expect(refused_block(word(block, refusal_kind, 2)), "an unknown consequence kind is refused");
    expect(refused_block(word(block, requests, 1ULL << 40)), "an absurd request count is refused");
    expect(refused_block(word(block, requests, 0)), "a movement consequence without its blocks is refused");
    auto truncated = block; truncated.pop_back();
    auto trailing = block; trailing.push_back(0);
    expect(refused_block(truncated) && refused_block(trailing), "a truncated block and trailing bytes are refused");
}

// #12990: a refusal raised inside a window is saved at once, but the hash and the queue meet it only when the window's body tick ends, so
// neither depends on when its hook ran.
void held_refusals_wait_for_the_body_tick() {
    using Consequence = ga::refusal::Consequence;
    const auto hashed = [](const cp::GalacticAiLaneInbox& inbox) { std::vector<std::uint8_t> bytes; inbox.encode_hashed(bytes); return bytes; };
    const auto release = [](cp::GalacticAiLaneInbox& inbox) { for (auto& row : inbox.take_held()) inbox.push(std::move(row)); };
    const Consequence hop{Consequence::Kind::movement, 2, 77, {5, 9}}, purchase{Consequence::Kind::purchase, 1, 5000000001ULL, {}};
    cp::GalacticAiLaneInbox alone;
    alone.hold(hop);
    expect(hashed(alone).empty() && !saved(alone).empty() && alone.empty(), "a held refusal alone is saved, not hashed and not in the queue");

    // The hook of `early` runs on the refusal's own tick (a body run at its cut, or a save), the hook of `late` at the end of the body tick.
    cp::GalacticAiLaneInbox early, late, plain;
    for (auto* inbox : {&early, &late, &plain}) inbox->push(outcome(1, 100, true));
    early.hold(hop);
    expect(hashed(early) == hashed(late) && hashed(early) == saved(plain), "the hash does not see a held refusal");
    for (auto* inbox : {&early, &late}) inbox->push(movement(3, 1, 51));
    early.hold(purchase);
    expect(hashed(early) == hashed(late), "deliveries after the refusal hash the same");

    // A save inside the window: the block restores, the refusals go back to waiting, and the restored inbox saves and hashes the same.
    cp::GalacticAiLaneInbox restored;
    expect(static_cast<bool>(restored.restore(saved(early))) && restored.entries().size() == 4, "the block holds the queue and the held refusals");
    restored.hold_restored_refusals();
    expect(restored.entries().size() == 2 && restored.held() == early.held() && saved(restored) == saved(early) && hashed(restored) == hashed(early),
        "a restored inbox holds the same refusals");

    late.hold(hop); late.hold(purchase);
    for (auto* inbox : {&early, &late, &restored}) release(*inbox);
    expect(early.held().empty() && hashed(early) == saved(early) && early.entries().size() == 4, "released refusals are in the queue and in the hash");
    expect(saved(early) == saved(late) && saved(restored) == saved(late), "the queue is the same whenever the hooks ran");
    const auto* last = std::get_if<Consequence>(&early.entries().back());
    expect(last && *last == purchase, "the released refusals stand behind the window's deliveries, in the order they were raised");
    restored.hold(hop);
    expect(static_cast<bool>(restored.restore({})) && restored.held().empty(), "a restore drops what the inbox held");
}

void inbox_order_and_save() {
    cp::GalacticAiLaneInbox empty;
    expect(saved(empty).empty(), "an empty inbox adds no saved bytes (the outbox state alone stays the component)");
    expect(empty.restore({}) && empty.empty(), "no block restores an empty inbox");

    // Three ticks, two players, four kinds, pushed in arrival order.
    cp::GalacticAiLaneInbox inbox;
    std::vector<std::size_t> kinds;
    for (std::uint64_t tick = 1; tick <= 3; ++tick)
        for (gc::PlayerId player = 1; player <= 2; ++player) {
            for (auto entry : {outcome(player, tick * 100 + player, tick % 2 == 1), movement(tick, player, 50 + player),
                     actors(player, tick * 1000 + player * 10), battle(tick, player, tick == 3)}) {
                kinds.push_back(kind_of(entry));
                inbox.push(std::move(entry));
            }
        }
    const auto bytes = saved(inbox);
    expect(!bytes.empty() && saved(inbox) == bytes, "the saved block is canonical");

    cp::GalacticAiLaneInbox reloaded;
    expect(reloaded.restore(bytes) && reloaded.entries().size() == inbox.entries().size() && saved(reloaded) == bytes,
        "a save in the middle of the queue reloads to the same entries");
    std::vector<std::size_t> reloaded_kinds;
    for (const auto& entry : reloaded.entries()) reloaded_kinds.push_back(kind_of(entry));
    expect(reloaded_kinds == kinds, "the reloaded queue keeps the arrival order across kinds");
    for (std::size_t i = 0; i < inbox.entries().size(); ++i)
        if (const auto* facts = std::get_if<cp::GalacticAiBattleFacts>(&inbox.entries()[i]))
            expect(std::get<cp::GalacticAiBattleFacts>(reloaded.entries()[i]) == *facts, "battle facts reload unchanged");
    {
        // #6378: a world script's AI-usage writes ride the actor notifications through a save.
        const auto& delivery = std::get<ga::NativeActions::Delivery>(reloaded.entries()[2]);
        const auto& change = std::get<ga::NativeActions::ActorChangesDelivery>(delivery).changes.at(1);
        expect(change.prevent_ai_usage == std::optional<bool>(true) && change.prefer_ground == std::optional<bool>(false)
            && !std::get<ga::NativeActions::ActorChangesDelivery>(delivery).changes.at(0).prevent_ai_usage,
            "the AI-usage writes of an actor notification reload unchanged");
    }

    const auto before = inbox.generation();
    const auto taken = inbox.take();
    expect(taken.size() == kinds.size() && inbox.empty() && inbox.generation() != before && saved(inbox).empty(),
        "taking the queue empties it, changes its generation and leaves no saved block");

    auto trailing = bytes; trailing.push_back(0);
    expect(!cp::GalacticAiLaneInbox{}.restore(trailing), "trailing bytes after the block are refused");
    auto cut = bytes; cut.pop_back();
    expect(!cp::GalacticAiLaneInbox{}.restore(cut), "a truncated block is refused");
    auto foreign = bytes; foreign[8] ^= 0x20;
    expect(!cp::GalacticAiLaneInbox{}.restore(foreign), "a block with another tag is refused");
    cp::GalacticAiLaneInbox untouched; untouched.push(outcome(1, 1, true));
    expect(!untouched.restore(cut) && untouched.entries().size() == 1, "a refused block leaves the queue as it was");
    expect(!untouched.restore(foreign) && untouched.entries().size() == 1, "a foreign block leaves the queue as it was");
}
// #6917: the story's AI control switches wait in the inbox like every other world notice, and the types the sim side applied are saved with it.
void type_switch_save() {
    cp::GalacticAiLaneInbox inbox;
    expect(saved(inbox).empty() && inbox.applied_types().empty(), "no switch, no saved bytes");
    inbox.push(outcome(1, 1, true));
    inbox.push(cp::GalacticAiTypeSwitch{2, "EmpireAI"});
    inbox.push(cp::GalacticAiTypeSwitch{3, "None"});
    inbox.note_type(2, "OLDTYPE");
    const auto bytes = saved(inbox);
    cp::GalacticAiLaneInbox reloaded;
    expect(reloaded.restore(bytes) && saved(reloaded) == bytes && reloaded.entries().size() == 3, "a queue with switches reloads to the same bytes");
    expect(std::get<cp::GalacticAiTypeSwitch>(reloaded.entries()[1]) == cp::GalacticAiTypeSwitch{2, "EmpireAI"}
        && std::get<cp::GalacticAiTypeSwitch>(reloaded.entries()[2]) == cp::GalacticAiTypeSwitch{3, "None"}, "the queued switches reload unchanged and in order");
    expect(reloaded.applied_types() == std::map<gc::PlayerId, std::string>{{2, "OLDTYPE"}}, "the applied types reload unchanged");
    auto cut = bytes; cut.pop_back();
    expect(!cp::GalacticAiLaneInbox{}.restore(cut), "a truncated switch block is refused");
    // Taking the queue keeps what was applied: the block stays, with no entries.
    static_cast<void>(inbox.take());
    const auto kept = saved(inbox);
    cp::GalacticAiLaneInbox only_types;
    expect(!kept.empty() && only_types.restore(kept) && only_types.entries().empty()
        && only_types.applied_types() == std::map<gc::PlayerId, std::string>{{2, "OLDTYPE"}}, "applied types outlive the drained queue in the saved block");
    inbox.note_type(2, "NEWTYPE"); inbox.note_type(5, "OTHER");
    cp::GalacticAiLaneInbox updated;
    expect(updated.restore(saved(inbox)) && updated.applied_types().size() == 2 && updated.applied_types().at(2) == "NEWTYPE"
        && updated.applied_types().at(5) == "OTHER", "a later switch of the same player replaces its applied type");
}
// W1 S3: the billing view. A bill between a window and its publication tick uses the older published budget; the newer one takes
// over at its tick with the log since its cut replayed; the saved block reloads to the same view.
gc::funding::Ledger budget(eawr::sim::math::Fixed capital) {
    gc::funding::Ledger ledger;
    ledger.categories[1].cash = eawr::sim::math::Fixed::from_raw(1000 * eawr::sim::math::Fixed::scale);
    gc::funding::Goal goal; goal.category = 1; goal.cost = eawr::sim::math::Fixed::from_raw(100 * eawr::sim::math::Fixed::scale);
    goal.capital = capital; ledger.goals[7] = goal;
    return ledger;
}
void billing_view_visibility_and_save() {
    using Fixed = eawr::sim::math::Fixed;
    const auto credits = [](std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
    const ga::BillRow row{1, 7, credits(100), {}, {}, credits(50), false};
    cp::GalacticAiBillingPublication first{0, 0, {{1, budget(credits(100))}}, {{900, row}}, {}, {}, {}, {}, {}, {}};
    cp::GalacticAiBillingPublication later{30, 0, {{1, budget(credits(0))}}, {{900, row}}, {}, {}, {}, {}, {}, {}}; // window 0 spent the goal's capital
    // W1 S4: each publication also carries the AI digests the per-tick hashes read from its tick on.
    first.ai_digests.emplace("galactic-goals", std::string(64, 'a')); first.scheduler_digest = std::string(64, 'b');
    later.ai_digests.emplace("galactic-goals", std::string(64, 'c')); later.scheduler_digest = std::string(64, 'd');
    // W1 S6: and the plot edits its window's plan scripts made, handed to the world once when it becomes visible.
    gc::story::PlotCommand plot; plot.op = gc::story::PlotCommand::Op::event_param; plot.subplot = "Story_Sub_Test.xml";
    plot.event = "Trigger_Test"; plot.index = 2; plot.values = {"Rebel", "Coruscant"};
    later.plot_commands.push_back(plot);
    later.diagnostics.push_back("galactic path coefficients: test note");
    // Review #6425: a script-supplied name longer than any fixed bound saves and reloads; the window's load notes ride along too.
    gc::story::PlotCommand long_plot = plot; long_plot.subplot = std::string(5000, 's');
    later.plot_commands.push_back(long_plot);
    eawr::core::LoadNote note; note.code = "EAWR-LOAD-1236"; note.object = "17"; note.tag = "battle_delivery";
    note.phase = eawr::core::LoadPhase::runtime; note.action = eawr::core::LoadAction::runtime_degraded; note.line = 4;
    note.layer.chain_position = 2; note.message = "test delivery note";
    later.load_notes.push_back(note);
    cp::GalacticAiBillingView view;
    using Digest = cp::GalacticAiBillingView::SchedulerDigest;
    expect(view.scheduler_digest_state() == Digest::none_visible, "before any publication is visible the hash may read the live scheduler (bootstrap)");
    view.capture(first); expect(static_cast<bool>(view.publish_due(0)) && view.active(), "the first publication is visible at once");
    expect(view.scheduler_digest_state() == Digest::published, "a visible publication with its digest is read as published");
    {   // Step 2c: a visible publication without its digest is reported as missing, never as the bootstrap (no live read).
        auto bare = first; bare.scheduler_digest.clear();
        cp::GalacticAiBillingView degraded;
        degraded.capture(bare);
        expect(static_cast<bool>(degraded.publish_due(0)) && degraded.scheduler_digest_state() == Digest::missing
            && !cp::GalacticAiBillingView::missing_scheduler_digest_marker.empty(),
            "a visible publication without its digest is missing, with a fixed marker to hash instead");
    }
    view.capture(later);
    const std::vector<gc::ProductionPlayer> players{gc::ProductionPlayer{}};
    gc::GalacticSession::NativeProductionNotice notice{gc::GalacticSession::NativeProductionNotice::Kind::billed, 1, 900, credits(30),
        credits(100), credits(40), 1};
    auto early = view.bill(notice, players);
    expect(early && *early && early->value().payment.accepted && early->value().payment.amount == credits(30),
        "a bill before the newer publication's tick is decided against the older budget");
    expect(view.rows().at(900).billed == credits(30) && view.log_end() == 1, "the bill is logged and applied to the view");
    const auto replayed = view.latest_replayed();
    auto expected = budget(credits(0));
    expected = gc::funding::spend(expected, 7, credits(30)).value();
    expect(replayed && replayed.value().first.at(1) == expected && replayed.value().second.at(900).billed == credits(30),
        "the newest publication with the log replayed is what the AI holds after its drain");
    std::vector<std::uint8_t> stored; expect(static_cast<bool>(view.encode(stored)) && !stored.empty(), "an active view saves a block");
    cp::GalacticAiBillingView reloaded;
    expect(static_cast<bool>(reloaded.restore(stored)) && reloaded.ledgers() == view.ledgers() && reloaded.rows() == view.rows()
        && reloaded.log_end() == view.log_end(), "the saved view reloads to the same budget, rows and log");
    std::vector<std::uint8_t> again; expect(static_cast<bool>(reloaded.encode(again)) && again == stored, "and saves the same bytes");
    expect(view.visible() && view.visible()->scheduler_digest == std::string(64, 'b')
        && view.visible()->ai_digests.at("galactic-goals") == std::string(64, 'a'), "before its tick the older publication's digests are visible");
    expect(reloaded.visible() && *reloaded.visible() == *view.visible(), "the saved view reloads the visible publication with its digests");
    cp::GalacticAiDueOutput handed;
    expect(static_cast<bool>(view.publish_due(30, &handed)), "the newer publication becomes visible at its tick");
    expect(handed.plot_commands.size() == 2 && handed.plot_commands.front() == plot && handed.plot_commands.back() == long_plot
        && view.visible()->plot_commands.empty()
        && handed.diagnostics == std::vector<std::string>{"galactic path coefficients: test note"} && view.visible()->diagnostics.empty()
        && handed.load_notes.size() == 1 && handed.load_notes.front().message == note.message && view.visible()->load_notes.empty(),
        "its plot edits, diagnostics and load notes are handed to the world once, in order, and the view keeps none");
    cp::GalacticAiDueOutput reloaded_handed;
    expect(static_cast<bool>(reloaded.publish_due(30, &reloaded_handed)) && reloaded_handed.plot_commands == handed.plot_commands
        && reloaded_handed.load_notes.size() == 1 && reloaded_handed.load_notes.front().line == note.line
        && reloaded_handed.load_notes.front().layer == note.layer && reloaded_handed.load_notes.front().code == note.code,
        "the reloaded view hands over the same edits and notes");
    cp::GalacticAiDueOutput again_handed;
    expect(static_cast<bool>(view.publish_due(31, &again_handed)) && again_handed.plot_commands.empty() && again_handed.diagnostics.empty()
        && again_handed.load_notes.empty(),
        "a later tick hands nothing again");
    expect(view.visible() && view.visible()->scheduler_digest == std::string(64, 'd')
        && view.visible()->ai_digests.at("galactic-goals") == std::string(64, 'c'), "from its tick the newer publication's digests are visible");
    expect(view.ledgers().at(1) == expected, "from then on the view is the newer budget with the logged bill replayed");
    auto late = view.bill(notice, players);
    expect(late && *late && !late->value().payment.accepted, "the same bill after the publication sees the spent capital");
    std::vector<std::uint8_t> empty; expect(static_cast<bool>(cp::GalacticAiBillingView{}.encode(empty)) && empty.empty(),
        "an inactive view adds no bytes");
    expect(cp::GalacticAiBillingView{}.visible() == nullptr, "an inactive view publishes no digests");
    cp::GalacticAiLaneInbox inbox;
    inbox.push(gc::GalacticSession::CreditNotification{gc::GalacticSession::CreditNotification::Kind::windfall, 1, credits(5), credits(5), {}});
    inbox.push(cp::GalacticAiRecordedBill{900, early->value().effect});
    std::vector<std::uint8_t> both; inbox.encode(both);
    const auto inbox_bytes = both.size();
    expect(static_cast<bool>(view.encode(both)), "the view block follows the inbox block");
    cp::GalacticAiLaneInbox read;
    const auto used = read.restore_prefix(both);
    expect(used && used.value() == inbox_bytes && saved(read) == std::vector<std::uint8_t>(both.begin(), both.begin() + static_cast<std::ptrdiff_t>(inbox_bytes)),
        "the inbox reads its own block and stops there");
}
// W1 S5: the story-owned GlobalValue store. The story writes it at once; an AI write reaches it only when its window's publication
// becomes visible (until then the AI's registry replays it); on the same key the AI's write, merged at that tick, wins.
void story_globals_split() {
    namespace auth = eawr::script::authoritative;
    using Number = eawr::script::numeric::LuaNumber;
    using Scalar = cp::GalacticStoryGlobals::Scalar;
    cp::GalacticStoryGlobals store;
    std::vector<std::uint8_t> nothing; store.encode(nothing);
    expect(nothing.empty() && !store.active(), "an inactive store adds no bytes");
    store.activate({});
    const auto set = [](std::string key, auth::Value value) {
        auth::ServiceReport report;
        report.commands.push_back(auth::ScriptCommand{1, 7, 1, std::string(auth::global_value_command), {auth::Value{std::move(key)}, std::move(value)}});
        return report;
    };
    auto story_write = set("Mission_Flag", auth::Value{Number(3)});
    store.commit(story_write);
    expect(story_write.commands.empty() && story_write.load_notes.empty() && store.values().at("Mission_Flag") == Scalar{Number(3)},
        "a story write reaches the store at once");
    cp::GalacticAiBillingView view;
    cp::GalacticAiBillingPublication now{0, 0, {}, {}, {}, {}, {}, {}, {}, {}};
    cp::GalacticAiBillingPublication window{30, 0, {}, {}, {}, {}, {}, {}, {}, {{"Mission_Flag", Scalar{Number(7)}}, {"AI_Only", Scalar{true}}}};
    view.capture(now);
    expect(static_cast<bool>(view.publish_due(0)), "the first publication is visible");
    view.capture(window);
    const auto pending = view.pending_global_writes();
    expect(pending.size() == 2 && pending.front().first == "Mission_Flag", "the AI's writes wait in the pending publication (its registry replays them)");
    expect(!store.values().contains("AI_Only"), "the story does not see an AI write before its publication's tick");
    auto later_story = set("Mission_Flag", auth::Value{Number(5)});
    store.commit(later_story);
    cp::GalacticAiDueOutput due;
    expect(static_cast<bool>(view.publish_due(30, &due)) && due.global_writes.size() == 2, "at its tick the publication hands its writes over");
    std::vector<eawr::core::LoadNote> notes;
    store.merge(due.global_writes, notes);
    expect(notes.empty() && store.values().at("Mission_Flag") == Scalar{Number(7)} && store.values().at("AI_Only") == Scalar{true},
        "merged in order at that tick: the AI's write wins over the story's earlier one on the same key");
    const std::vector<cp::GalacticStoryGlobals::Write> refused{
        {std::string(eawr::script::foc::galactic_ai::native_state_max_text_bytes + 1, 'k'), Scalar{Number(1)}}};
    store.merge(refused, notes);
    expect(notes.size() == 1 && notes.front().code == "EAWR-LOAD-1400", "an AI write the quotas refuse becomes a note at its tick");
    auto deleted = set("AI_Only", auth::Value{});
    store.commit(deleted);
    expect(!store.values().contains("AI_Only"), "a story delete removes the key");
    // L-55: a table is kept as its values and saved with the store.
    const auth::ValueList list{auth::Value::text("alpha"), auth::Value{auth::ValueList{auth::Value{Number(2)}}}};
    auto table_write = set("Hosts", auth::Value{list});
    store.commit(table_write);
    const auto* kept = std::get_if<auth::GlobalTable>(&store.values().at("Hosts"));
    expect(table_write.load_notes.empty() && kept && auth::decode_global_table(*kept), "a table write is stored");
    expect(!auth::decode_global_table(auth::GlobalTable{"junk"}), "bytes that are no table are refused");
    std::vector<std::uint8_t> stored; store.encode(stored);
    cp::GalacticStoryGlobals reloaded;
    const auto used = reloaded.restore_prefix(stored);
    expect(used && used.value() == stored.size() && reloaded.active() && reloaded.values() == store.values(), "the store saves and reloads");
}
// #6337: the async stage tells the AI freestore about a loss at once; the world applies it D ticks later. The world's own writes to the
// still-live actor in between, and a loss the world refused, are reconciled with the recorded stage loss; nothing else is relaxed.
void stage_losses_reconcile() {
    using Source = cp::GalacticAiStageLosses::Source;
    using Kind = Change::Kind;
    const auto no_held = cp::GalacticAiStageLosses::Held::none(); // the freestore holds none of the actors this case reconciles
    cp::GalacticAiStageLosses losses;
    std::vector<std::uint8_t> nothing; losses.encode(nothing);
    expect(nothing.empty() && losses.empty(), "an empty set adds no bytes (saves and digests without a pending stage loss do not move)");
    const auto facts = [](eawr::sim::EntityId id) {
        ga::FreestoreFacts row; row.object.id = id; row.object.type = 7; row.object.owner = 1; row.object.planet = 2;
        row.object.kind = ga::FreestoreKind::fleet; row.object.safe = true; row.current_type = 7; row.parent = 2;
        row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
        return row;
    };
    const eawr::sim::InlineExecutor executor;
    const auto reader = [&](eawr::sim::EntityId actor) { return eawr::core::Result<ga::FreestoreFacts>::success(facts(actor)); };
    const auto apply = [&](ga::QualifiedFreestore& store, const std::vector<Change>& changes) {
        return cp::apply_galactic_ai_actor_changes(store, changes, reader, executor);
    };
    const auto change = [](Kind kind, eawr::sim::EntityId actor) { return Change{kind, actor, 0, {}, {}, {}, {}, {}}; };
    ga::QualifiedFreestore store;
    expect(static_cast<bool>(apply(store, {change(Kind::created, 100), change(Kind::created, 101), change(Kind::created, 102)})),
        "the AI freestore holds the actors");
    // The window loses all three and says so at once; the world still holds them.
    expect(static_cast<bool>(apply(store, {change(Kind::lost, 100), change(Kind::lost, 101), change(Kind::lost, 102)})) && !store.facts(100),
        "the stage loss reaches the freestore at once");
    losses.record(100, {900, 3}); losses.record(101, {900, 4}); losses.record(102, {900, 5});
    expect(losses.size() == 3, "each stage loss is filed under the slice that holds it");
    // Without the set the freestore itself admits a located actor it was told is lost, when the world's change of it arrives (a refused
    // order that left the stage's loss standing); an actor it never held still refuses (below). The copy keeps the store for the set's cases.
    auto without_set = store.clone();
    expect(static_cast<bool>(apply(without_set, {change(Kind::changed, 100)})) && without_set.facts(100) && !without_set.was_lost(100),
        "without the set a change of an actor the AI dropped admits it again (the #6337 loss is corrected in the freestore)");
    const auto still = [](const Source& source) { return source.virtual_tick != 4; }; // slice 4 of batch 900 has applied
    // (b) the slice still waits: the world's change is ignored, the entry stays, and the world's later `lost` settles it.
    const auto ignored = losses.reconcile(std::vector<Change>{change(Kind::changed, 100)}, still, no_held);
    expect(ignored.empty() && losses.size() == 3, "a change while the loss is pending is ignored and the entry stays");
    expect(static_cast<bool>(apply(store, ignored)) && !store.facts(100), "the freestore still lacks it");
    const auto settled = losses.reconcile(std::vector<Change>{change(Kind::lost, 100)}, still, no_held);
    expect(settled.size() == 1 && settled.front().kind == Kind::lost && losses.size() == 2 && static_cast<bool>(apply(store, settled)) && !store.facts(100),
        "the world's lost clears the entry and is a no-op for the dropped actor");
    // (c) the slice applied but the world kept the actor: it is born again in the AI, from the delivery's facts.
    const auto reborn = losses.reconcile(std::vector<Change>{change(Kind::changed, 101)}, still, no_held);
    expect(reborn.size() == 1 && reborn.front().kind == Kind::created && losses.size() == 1, "a change after a refused loss is a fresh birth and clears the entry");
    expect(static_cast<bool>(apply(store, reborn)) && store.facts(101) && store.facts(101)->object.id == 101, "the AI knows the live actor again");
    // #8760: the actor born again in the AI (its identity was in the lost set) must leave that set, or the state main writes
    // names the id as live and lost and main's own restore refuses it.
    {
        const std::array players{gc::GalacticPlayer{1, 1, 0}};
        const auto written = store.encode();
        ga::QualifiedFreestore read_back;
        const auto restored = read_back.restore(written, 1000, players);
        expect(static_cast<bool>(restored) && read_back.encode() == written && read_back.facts(101),
            "a freestore with a refused-loss actor born again writes a state its own restore accepts");
    }
    expect(static_cast<bool>(apply(store, losses.reconcile(std::vector<Change>{change(Kind::lost, 101)}, still, no_held))) && !store.facts(101),
        "a world lost after the re-introduction removes it again (applied later in the same tick, after the relocation)");
    // Not relaxed: an actor without an entry still refuses; an AI-usage write alone is left to the applier; a pure query copy never mutates.
    const auto unknown = apply(store, losses.reconcile(std::vector<Change>{change(Kind::changed, 555)}, still, no_held));
    expect(!unknown, "an unknown actor without an entry still refuses");
    Change usage = change(Kind::changed, 102); usage.prevent_ai_usage = true;
    const auto kept = losses.reconcile(std::vector<Change>{usage}, still, no_held);
    expect(kept.size() == 1 && kept.front().kind == Kind::changed && losses.size() == 1, "an AI-usage write alone is passed on untouched");
    const auto applied_slice = [](const Source&) { return false; }; // the slice of 102 has applied: the world kept the actor
    const auto pure = losses.reconciled(std::vector<Change>{change(Kind::changed, 102)}, applied_slice, no_held);
    expect(pure.size() == 1 && pure.front().kind == Kind::created && losses.size() == 1, "the replay view rewrites a copy and keeps the set");
    // A newer window losing the same actor again replaces the source; an abandoned attempt gives back what it recorded.
    losses.begin_batch(); losses.record(102, {915, 2}); losses.record(103, {915, 2});
    losses.abandon_batch();
    expect(losses.size() == 1 && losses.entries().at(102) == Source{900, 5}, "an abandoned attempt restores the set it began with");
    losses.begin_batch(); losses.record(102, {915, 2}); losses.end_batch(); losses.abandon_batch();
    expect(losses.entries().at(102) == Source{900, 5} && losses.batch_waiting(),
        "a finished batch's records wait beside the set, and a late abandon leaves them");
    // Async step 3 exit: the finished window's records are not in what the world hashes; they save as v2 and join the set at adoption.
    std::vector<std::uint8_t> adopted_view, full_view; losses.encode_adopted(adopted_view); losses.encode(full_view);
    expect(adopted_view != full_view && full_view.size() > adopted_view.size(), "a waiting batch adds bytes to the save and none to the hashed set");
    cp::GalacticAiStageLosses waiting;
    expect(waiting.restore_prefix(full_view) && waiting.batch_waiting() && waiting.entries() == losses.entries(), "the waiting batch reloads with the set");
    std::vector<std::uint8_t> again; waiting.encode(again);
    expect(again == full_view, "a reloaded waiting batch saves the same bytes");
    waiting.adopt_batch(); losses.adopt_batch();
    expect(!losses.batch_waiting() && losses.entries().at(102) == Source{915, 2} && waiting.entries() == losses.entries(),
        "adoption joins the batch's records to the set (the newest source wins)");
    // Saved after the story globals: the block round-trips, stops where it ends, and refuses a damaged frame.
    losses.record(104, {915, 7});
    std::vector<std::uint8_t> bytes; losses.encode(bytes);
    auto framed = bytes; framed.push_back(0);
    cp::GalacticAiStageLosses reloaded;
    const auto used = reloaded.restore_prefix(framed);
    expect(used && used.value() == bytes.size() && reloaded.entries() == losses.entries(), "the block saves and reloads, reading only its own bytes");
    std::vector<std::uint8_t> other = {1, 0, 0, 0, 0, 0, 0, 0, 'x'};
    expect(reloaded.restore_prefix(other) && reloaded.empty(), "bytes of another block (or none) mean an empty set: an older save loads with no pending stage loss");
    auto damaged = bytes; damaged[8 + 22] = 3; // the version word
    expect(!reloaded.restore_prefix(damaged), "an unknown version is refused");
    auto empty_count = bytes; for (unsigned i = 0; i < 8; ++i) empty_count[8 + 22 + 8 + i] = 0;
    expect(!reloaded.restore_prefix(empty_count), "a block with no entries is refused (an empty set writes no block)");

    // A world birth of the same identity clears the entry; the birth applies as sent.
    cp::GalacticAiStageLosses births;
    births.record(200, {900, 3}); births.record(201, {900, 3});
    const auto world_birth = births.reconcile(std::vector<Change>{change(Kind::created, 200)}, still, no_held);
    expect(world_birth.size() == 1 && world_birth.front().kind == Kind::created && births.size() == 1 && !births.entries().contains(200),
        "a world birth clears the stage-loss entry of its actor");
    // The refused path keeps the AI-usage writes of the change: the actor is born again, then the writes apply to it.
    // A change that carries usage writes next to another field (a usage-only change alone passes through untouched).
    Change carrying = change(Kind::changed, 201); carrying.dead = false; carrying.prefer_ground = false; carrying.prevent_ai_usage = true;
    const auto reborn_with_usage = births.reconcile(std::vector<Change>{carrying}, applied_slice, no_held);
    expect(reborn_with_usage.size() == 2 && reborn_with_usage[0].kind == Kind::created && !reborn_with_usage[0].prefer_ground
            && !reborn_with_usage[0].prevent_ai_usage && reborn_with_usage[1].kind == Kind::changed && reborn_with_usage[1].actor == 201
            && reborn_with_usage[1].prefer_ground == false && reborn_with_usage[1].prevent_ai_usage == true && births.empty(),
        "a re-birth after a refused loss keeps the change's AI-usage writes as a following usage-only change");
    ga::QualifiedFreestore usage_store;
    expect(static_cast<bool>(apply(usage_store, reborn_with_usage)) && usage_store.facts(201),
        "the re-birth and its usage write apply to the freestore");

    // The set is bounded: over its capacity the oldest source is evicted when a batch's records join the set, and an abandoned attempt
    // never touched it.
    cp::GalacticAiStageLosses bounded(3);
    bounded.record(1, {10, 1}); bounded.record(2, {10, 2}); bounded.record(3, {11, 1});
    bounded.begin_batch(); bounded.record(4, {12, 1});
    expect(bounded.size() == 3 && bounded.entries().contains(1) && !bounded.entries().contains(4), "a batch's record waits outside the set");
    bounded.abandon_batch();
    expect(bounded.size() == 3 && bounded.entries().contains(1) && !bounded.entries().contains(4) && !bounded.batch_waiting(),
        "an abandoned attempt leaves the set as it was");
    bounded.begin_batch(); bounded.record(4, {12, 1}); bounded.end_batch(); bounded.adopt_batch();
    expect(bounded.size() == 3 && !bounded.entries().contains(1) && bounded.entries().contains(4), "over capacity the oldest source is evicted at adoption");
    bounded.record(5, {12, 2});
    expect(bounded.size() == 3 && bounded.entries().contains(5) && bounded.entries().contains(4), "a kept record evicts the oldest again");
}
// #8765: the stage lost an actor (the loss is recorded), a later change of it re-admitted it into the AI freestore (since the refused-order correction the freestore admits a located actor it was told is lost; formerly the async
// missing-birth admission), then the world's refused-loss change arrives. The rewrite used to turn that change into a second birth, which
// met the actor the freestore held and stopped the campaign ("fresh actor constructor rather than a repeated birth"). With the freestore's
// held test the change stays an ordinary change; an actor the AI really lacks is still born again, and a real repeated birth still refuses.
void stage_loss_rebirth_after_readmission() {
    using Kind = Change::Kind;
    using Source = cp::GalacticAiStageLosses::Source;
    const auto no_held = cp::GalacticAiStageLosses::Held::none();
    const auto facts = [](eawr::sim::EntityId id) {
        ga::FreestoreFacts row; row.object.id = id; row.object.type = 3457; row.object.owner = 15; row.object.planet = 2;
        row.object.kind = ga::FreestoreKind::fleet; row.object.safe = true; row.current_type = 3457; row.parent = 2;
        row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
        return row;
    };
    const eawr::sim::InlineExecutor executor;
    const auto reader = [&](eawr::sim::EntityId actor) { return eawr::core::Result<ga::FreestoreFacts>::success(facts(actor)); };
    const auto change = [](Kind kind, eawr::sim::EntityId actor) { return Change{kind, actor, 0, {}, {}, {}, {}, {}}; };
    const auto applied_slice = [](const Source&) { return false; }; // the slice of the loss has applied: the world kept the actor
    ga::QualifiedFreestore store;
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::created, 700), change(Kind::created, 701)}, reader, executor)),
        "the AI freestore holds the actors");
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::lost, 700), change(Kind::lost, 701)}, reader, executor))
        && !store.facts(700) && !store.facts(701), "the stage loses both at once");
    cp::GalacticAiStageLosses losses;
    losses.record(700, {900, 3}); losses.record(701, {900, 3});
    // 700 is admitted again by a later change (a missing-birth admission of the async lane); 701 stays gone.
    std::vector<ga::FreestoreFacts> admitted; std::vector<eawr::sim::EntityId> ignored;
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 700)}, reader, executor, true,
            &admitted, &ignored)) && store.facts(700) && !store.facts(701) && admitted.empty() && ignored.empty(),
        "the lane re-admits 700 after the stage loss (an actor told as lost is not a masked missing birth: not counted)");
    const auto held = [&store](eawr::sim::EntityId actor) { return store.facts(actor) != nullptr; };
    // Without the held test (the old behaviour) the refused-loss change becomes a second birth and the apply refuses it.
    const auto old_rewrite = losses.reconciled(std::vector<Change>{change(Kind::changed, 700)}, applied_slice, no_held);
    auto probe = store.clone();
    const auto old_apply = cp::apply_galactic_ai_actor_changes(probe, old_rewrite, reader, executor);
    expect(old_rewrite.size() == 1 && old_rewrite.front().kind == Kind::created && !old_apply
            && old_apply.error().message.find("repeated birth") != std::string::npos,
        "negative control: a refused-loss change of a re-held actor, rewritten as a birth, is the #8765 refusal");
    // With the held test the change stays a change and applies.
    const auto kept = losses.reconcile(std::vector<Change>{change(Kind::changed, 700)}, applied_slice, held);
    expect(kept.size() == 1 && kept.front().kind == Kind::changed && !losses.entries().contains(700) && losses.entries().contains(701),
        "a re-held actor keeps its change as an ordinary change and the entry settles");
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, kept, reader, executor)) && store.facts(700),
        "the ordinary change applies to the retained actor");
    // The held actor's delivered facts may differ (another owner and type): the change still applies as an ordinary change, and the
    // owner-change operation moves the pool membership.
    {
        const auto other_reader = [&](eawr::sim::EntityId actor) {
            auto row = facts(actor); row.object.owner = 16; row.object.type = 3458; row.current_type = 3458;
            return eawr::core::Result<ga::FreestoreFacts>::success(row);
        };
        cp::GalacticAiStageLosses different; different.record(700, {900, 3});
        const auto moved = different.reconcile(std::vector<Change>{change(Kind::changed, 700)}, applied_slice, held);
        expect(moved.size() == 1 && moved.front().kind == Kind::changed, "a re-held actor with other delivered facts stays an ordinary change");
        auto moved_store = store.clone();
        expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(moved_store, moved, other_reader, executor))
            && moved_store.facts(700) && moved_store.facts(700)->object.owner == 16 && moved_store.facts(700)->current_type == 3458,
            "the ordinary change moves the owner and the current type of the held actor");
    }
    // An actor the AI really lacks is still born again from the delivery's facts.
    const auto reborn = losses.reconcile(std::vector<Change>{change(Kind::changed, 701)}, applied_slice, held);
    expect(reborn.size() == 1 && reborn.front().kind == Kind::created && losses.empty(), "an actor the AI lacks is born again");
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, reborn, reader, executor)) && store.facts(701), "and the birth applies");
    // Not relaxed: a real repeated birth still refuses.
    expect(!cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::created, 700)}, reader, executor),
        "a repeated birth of a held actor still refuses");
}
// #8535 (masked fault, root cause open): a world `changed` of an actor the freestore never heard born is admitted as a fresh
// birth from the delivered facts and counted on the authoritative path, instead of failing the world's own commit. A normal
// change of a held actor is untouched (its retained flags survive), and a change that names a source still refuses.
void changed_without_birth_admitted() {
    using Kind = Change::Kind;
    const auto facts = [](eawr::sim::EntityId id) {
        ga::FreestoreFacts row; row.object.id = id; row.object.type = 3457; row.object.owner = 17; row.object.planet = 2;
        row.object.kind = ga::FreestoreKind::fleet; row.object.safe = true; row.current_type = 3457; row.parent = 2;
        row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
        return row;
    };
    const eawr::sim::InlineExecutor executor;
    const auto reader = [&](eawr::sim::EntityId actor) { return eawr::core::Result<ga::FreestoreFacts>::success(facts(actor)); };
    const auto change = [](Kind kind, eawr::sim::EntityId actor) { return Change{kind, actor, 0, {}, {}, {}, {}, {}}; };
    ga::QualifiedFreestore store;
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::created, 300)}, reader, executor)),
        "the AI holds actor 300 from its birth");
    auto held = *store.facts(300); held.ai_usable = false;
    expect(static_cast<bool>(store.update(held)), "actor 300 carries a retained flag (story: not AI-usable)");
    // Exercise the actual delivery callback in both modes, including the ledger adapter.
    auto world_result = gc::GalacticSession::create(gc::synthetic_galaxy());
    if (!world_result) throw std::runtime_error(world_result.error().message);
    auto world = std::move(world_result).value();
    ga::NativeActions actions(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {}, {}, &executor);
    bool lane = false;
    actions.bind_async_lane_enabled([&] { return lane; });
    cp::bind_galactic_ai_actor_changes(actions, [&](const auto&, auto actor) { return reader(actor); }, [&] { return &executor; });
    std::vector<std::string> warnings;
    actions.bind_runtime_warning_sink([&](const std::string& line) { warnings.push_back(line); });
    auto delivery = [&](std::vector<Change> changes) {
        ga::NativeActions::ActorChangesDelivery batch; batch.changes = std::move(changes);
        for (const auto& item : batch.changes) batch.facts.emplace_back(item.actor, facts(item.actor));
        return actions.apply_delivery(ga::NativeActions::Delivery{std::move(batch)});
    };
    const auto before = cp::galactic_ai_changed_without_birth_admitted();
    expect(!delivery({change(Kind::changed, 400)}) && !actions.qualified_freestore().facts(400)
        && warnings.empty() && cp::galactic_ai_changed_without_birth_admitted() == before,
        "classic delivery refuses a missing birth without diagnostics or count");
    lane = true;
    Change sourced = change(Kind::changed, 500); sourced.source = 300;
    expect(!delivery({change(Kind::changed, 400), sourced}) && !actions.qualified_freestore().facts(400)
        && warnings.empty() && cp::galactic_ai_changed_without_birth_admitted() == before,
        "failed async batch publishes no admission, warning or count");
    expect(static_cast<bool>(delivery({change(Kind::changed, 400)})) && actions.qualified_freestore().facts(400)
        && warnings.size() == 1 && cp::galactic_ai_changed_without_birth_admitted() == before + 1,
        "async delivery admits and counts one missing birth only after publication");
    eawr::core::degradation::reset_for_tests();
    expect(warnings.size() == 1 && eawr::core::degradation::record_runtime_line(warnings[0], "stock"),
        "published warning is accepted by the runtime ledger adapter");
    const auto ledger = eawr::core::degradation::snapshot();
    expect(ledger.classes.size() == 1 && ledger.classes[0].code == "EAWR-GCAI-RUNTIME-0002"
        && ledger.classes[0].occurrences == 1, "the ledger counts the admission warning");
    eawr::core::degradation::reset_for_tests();
    std::vector<ga::FreestoreFacts> admitted;
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 300)}, reader, executor, true, &admitted))
        && admitted.empty() && store.facts(300) && !store.facts(300)->ai_usable,
        "a held actor keeps its flags on normal change");
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 401)}, reader, executor, true))
        && store.facts(401) && cp::galactic_ai_changed_without_birth_admitted() == before + 1,
        "view replay admits without counting");

}
// #8547 (root cause narrowed): the stage created a fleet shell and destroyed it inside its own view, so the world never had the
// actor; a later stage view hands the same id out again as a `changed` whose facts have no location. The freestore took the loss,
// so it holds nothing for the actor. Admitting the row as a fresh birth would put an actor into the pool that does not exist: the
// change is ignored, counted and reported instead. A located missing-birth change is still admitted, and the classic path still refuses.
void changed_without_birth_unplaced_ignored() {
    using Kind = Change::Kind;
    const auto facts = [](eawr::sim::EntityId id) {
        ga::FreestoreFacts row; row.object.id = id; row.object.type = 3457; row.object.owner = 17; row.object.planet = 2;
        row.object.kind = ga::FreestoreKind::fleet; row.object.safe = true; row.current_type = 3457; row.parent = 2;
        row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
        if (id >= 700 && id < 900) { row.object.planet = 0; row.parent = 0; row.parent_is_planet = false; row.object.directly_parented_to_planet = false; }
        // 800..899: a top-level fleet in hyperspace transit (no container, no planet, its own motion row says it is en route).
        if (id >= 800 && id < 900) { row.enroute = true; row.object.transit = true; }
        return row;
    };
    const eawr::sim::InlineExecutor executor;
    const auto reader = [&](eawr::sim::EntityId actor) { return eawr::core::Result<ga::FreestoreFacts>::success(facts(actor)); };
    const auto change = [](Kind kind, eawr::sim::EntityId actor) { return Change{kind, actor, 0, {}, {}, {}, {}, {}}; };
    ga::QualifiedFreestore store;
    // The stage-only shell: born in the pool, destroyed (the loss reaches the pool), then handed out again without a location.
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::created, 700)}, reader, executor)) && store.facts(700),
        "the pool holds the stage-created shell 700");
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::lost, 700)}, reader, executor)) && !store.facts(700),
        "the stage's destruction of shell 700 reaches the pool");
    const auto bytes_before = store.encode();
    std::vector<ga::FreestoreFacts> admitted; std::vector<eawr::sim::EntityId> ignored;
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 700)}, reader, executor, true, &admitted, &ignored))
        && admitted.empty() && ignored == std::vector<eawr::sim::EntityId>{700} && !store.facts(700) && store.encode() == bytes_before,
        "an unplaced change of the destroyed shell is ignored: nothing admitted, pool bytes unchanged");
    admitted.clear(); ignored.clear();
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 800)}, reader, executor, true, &admitted, &ignored))
        && admitted.size() == 1 && admitted[0].object.id == 800 && ignored.empty() && store.facts(800),
        "a missing-birth change of a fleet in transit (no planet, no container, but en route) is admitted, not ignored");
    admitted.clear(); ignored.clear();
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(store, std::vector<Change>{change(Kind::changed, 400), change(Kind::changed, 701)}, reader, executor, true, &admitted, &ignored))
        && admitted.size() == 1 && admitted[0].object.id == 400 && ignored == std::vector<eawr::sim::EntityId>{701}
        && store.facts(400) && !store.facts(701),
        "in one batch a located missing-birth change is still admitted and the unplaced one ignored");
    // Delivery callback: classic mode still refuses, lane mode ignores with one warning and the counters.
    auto world_result = gc::GalacticSession::create(gc::synthetic_galaxy());
    if (!world_result) throw std::runtime_error(world_result.error().message);
    auto world = std::move(world_result).value();
    ga::NativeActions actions(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {}, {}, &executor);
    bool lane = false;
    actions.bind_async_lane_enabled([&] { return lane; });
    cp::bind_galactic_ai_actor_changes(actions, [&](const auto&, auto actor) { return reader(actor); }, [&] { return &executor; });
    std::vector<std::string> warnings;
    actions.bind_runtime_warning_sink([&](const std::string& line) { warnings.push_back(line); });
    auto delivery = [&](std::vector<Change> changes) {
        ga::NativeActions::ActorChangesDelivery batch; batch.changes = std::move(changes);
        for (const auto& item : batch.changes) batch.facts.emplace_back(item.actor, facts(item.actor));
        return actions.apply_delivery(ga::NativeActions::Delivery{std::move(batch)});
    };
    const auto admitted_before = cp::galactic_ai_changed_without_birth_admitted();
    const auto ignored_before = cp::galactic_ai_changed_without_birth_ignored();
    expect(!delivery({change(Kind::changed, 702)}) && warnings.empty() && cp::galactic_ai_changed_without_birth_ignored() == ignored_before,
        "classic delivery still refuses an unplaced missing birth, without warning or count");
    lane = true;
    Change sourced = change(Kind::changed, 500); sourced.source = 300;
    expect(!delivery({change(Kind::changed, 702), sourced}) && warnings.empty() && cp::galactic_ai_changed_without_birth_ignored() == ignored_before,
        "a failed async batch publishes no ignore, warning or count");
    expect(static_cast<bool>(delivery({change(Kind::changed, 702)})) && !actions.qualified_freestore().facts(702)
        && warnings.size() == 1 && warnings[0].find("ignored") != std::string::npos && warnings[0].find("702") != std::string::npos
        && cp::galactic_ai_changed_without_birth_ignored() == ignored_before + 1
        && cp::galactic_ai_changed_without_birth_admitted() == admitted_before,
        "async delivery ignores the unplaced change: one warning, ignored counter +1, nothing admitted, pool unchanged");
    expect(static_cast<bool>(delivery({change(Kind::changed, 702)})) && !actions.qualified_freestore().facts(702) && warnings.size() == 1
        && cp::galactic_ai_changed_without_birth_ignored() == ignored_before + 2,
        "the same actor ignored again in the session: counted again, warned only once");
    expect(static_cast<bool>(delivery({change(Kind::changed, 401)})) && actions.qualified_freestore().facts(401)
        && warnings.size() == 2 && cp::galactic_ai_changed_without_birth_admitted() == admitted_before + 1,
        "async delivery still admits a located missing birth (warning, admitted counter +1)");
    eawr::core::degradation::reset_for_tests();
    expect(warnings.size() == 2 && eawr::core::degradation::record_runtime_line(warnings[0], "stock"),
        "the ignore warning is accepted by the runtime ledger adapter");
    const auto ledger = eawr::core::degradation::snapshot();
    expect(ledger.classes.size() == 1 && ledger.classes[0].code == "EAWR-GCAI-RUNTIME-0002" && ledger.classes[0].occurrences == 1,
        "the ledger counts the ignore warning under the same class");
    eawr::core::degradation::reset_for_tests();
}
// #8599: the world's Spawn_Unit probe (NativeActions::probe_births) runs on the sim thread; while the lane body may write the AI's
// retained free store, the probe must read the frozen view the sim thread took before the body was handed over, never the live store
// (a torn std::map copy was the startup access violation). With the view up the probe sees the state the window was cut at whatever
// the live store does meanwhile; with no view (no body in flight) it reads the live store, which the sim thread owns alone.
void probe_reads_frozen_view_while_the_lane_writes() {
    using Kind = Change::Kind;
    const auto facts = [](eawr::sim::EntityId id) {
        ga::FreestoreFacts row; row.object.id = id; row.object.type = 3457; row.object.owner = 17; row.object.planet = 2;
        row.object.kind = ga::FreestoreKind::fleet; row.object.safe = true; row.current_type = 3457; row.parent = 2;
        row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
        return row;
    };
    const eawr::sim::InlineExecutor executor;
    const auto reader = [&](eawr::sim::EntityId actor) { return eawr::core::Result<ga::FreestoreFacts>::success(facts(actor)); };
    const auto change = [](Kind kind, eawr::sim::EntityId actor) { return Change{kind, actor, 0, {}, {}, {}, {}, {}}; };
    auto world_result = gc::GalacticSession::create(gc::synthetic_galaxy());
    if (!world_result) throw std::runtime_error(world_result.error().message);
    auto world = std::move(world_result).value();
    ga::NativeActions actions(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {}, {}, &executor);
    struct Seen { bool held_300{}; bool held_301{}; std::size_t actors{}; };
    std::vector<Seen> seen;
    actions.bind_freestore_validation([](const ga::QualifiedFreestore&) { return eawr::core::Result<void>::success(); });
    actions.bind_freestore_births([&](ga::QualifiedFreestore& retained, const gc::GalacticSnapshot&, const gc::GalacticSession::NativeActionShadow&,
        std::span<const Change>, const eawr::sim::PartitionExecutor&) {
        seen.push_back({retained.facts(300) != nullptr, retained.facts(301) != nullptr, retained.inventory().size()});
        return eawr::core::Result<void>::success();
    });
    auto shadow = world.begin_native_actions(4);
    if (!shadow) throw std::runtime_error(shadow.error().message);
    const auto base = world.snapshot();
    // #10829: the dry run holds what the changes name and no more, so they name every actor this case asks about: 300, 301 and
    // the first ones the writer below adds (a probe that read the live store would find those).
    std::vector<Change> births{change(Kind::created, 900), change(Kind::changed, 300), change(Kind::changed, 301)};
    for (eawr::sim::EntityId id = 1000; id < 1020; ++id) births.push_back(change(Kind::changed, id));
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(actions.qualified_freestore(), std::vector<Change>{change(Kind::created, 300)}, reader, executor)),
        "the AI's store holds actor 300");
    // 1. The window body is handed over: the sim thread freezes the store; the body (here: this test) then changes the live store.
    actions.begin_probe_view();
    expect(static_cast<bool>(cp::apply_galactic_ai_actor_changes(actions.qualified_freestore(), std::vector<Change>{change(Kind::lost, 300), change(Kind::created, 301)}, reader, executor))
        && !actions.qualified_freestore().facts(300) && actions.qualified_freestore().facts(301), "the body replaced actor 300 by 301 in the live store");
    expect(static_cast<bool>(actions.probe_births(*base, shadow.value(), births, executor)) && seen.size() == 1,
        "the probe runs while the body is in flight");
    expect(seen[0].held_300 && !seen[0].held_301 && seen[0].actors == 1, "the probe saw the store as the window was cut (300 held, 301 not), not the live store");
    // 2. The body is joined: no view, the probe reads the live store again.
    actions.end_probe_view();
    expect(static_cast<bool>(actions.probe_births(*base, shadow.value(), births, executor)) && seen.size() == 2
        && !seen[1].held_300 && seen[1].held_301, "after the join the probe reads the live store (301 held, 300 gone)");
    // 3. A body that keeps writing AND publishing the player's pool while the sim thread probes: every probe sees the identical frozen
    //    state (and never faults). Player 17 has an initialized store, so the probe's own births write (detach) the very Store the lane
    //    publishes into: the cached published pool of a shared Store must not be copied or assigned unsynchronized.
    seen.clear();
    expect(static_cast<bool>(actions.qualified_freestore().initialize(17, std::span<const eawr::sim::EntityId>{})), "player 17 has an initialized store");
    actions.begin_probe_view();
    std::atomic<bool> stop{false}; std::atomic<int> written{0};
    std::thread lane([&] {
        for (eawr::sim::EntityId id = 1000; !stop.load(std::memory_order_relaxed) && id < 1000 + 6000; ++id) {
            auto done = cp::apply_galactic_ai_actor_changes(actions.qualified_freestore(), std::vector<Change>{change(Kind::created, id)}, reader, executor);
            if (!done) break;
            static_cast<void>(actions.qualified_freestore().publish(17, executor));
            written.fetch_add(1, std::memory_order_relaxed);
        }
    });
    // The writer must be running while the sim thread probes: wait (bounded) until it has written, then probe while it keeps writing.
    for (int spin = 0; spin < 5000 && written.load(std::memory_order_relaxed) < 20; ++spin) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const int written_before_probes = written.load(std::memory_order_relaxed);
    bool all_probes_ok = true;
    for (int i = 0; i < 200; ++i) all_probes_ok = static_cast<bool>(actions.probe_births(*base, shadow.value(), births, executor)) && all_probes_ok;
    stop.store(true, std::memory_order_relaxed); lane.join();
    actions.end_probe_view();
    bool frozen = all_probes_ok && seen.size() == 200;
    for (const auto& one : seen) frozen = frozen && one.actors == seen.front().actors && one.held_301 == seen.front().held_301;
    expect(written_before_probes > 0, "the writer thread wrote while the probes ran");
    expect(all_probes_ok && seen.size() == 200, "all 200 probes during a writing lane body succeeded and ran the births callback");
    expect(frozen, "200 probes during a writing lane body all saw the one frozen state");
}
// #8655: two free stores share a player's store until one of them writes. While the lane publishes that player's pool into the shared
// store, the sim thread's write copies it, the cached pool included. A thread sanitizer build (EAWR_ENABLE_TSAN) reports the copy when
// that cache is not an atomic pointer; any build checks that both sides end with their own content.
void shared_store_is_copied_while_the_lane_publishes() {
    ga::FreestoreFacts row; row.object.id = 300; row.object.type = 3457; row.object.owner = 17; row.object.planet = 2;
    row.object.safe = true; row.current_type = 3457; row.parent = 2;
    row.parent_is_planet = true; row.object.directly_parented_to_planet = true; row.ai_usable = true; row.qualified = true;
    const std::array<eawr::sim::EntityId, 1> members{300};
    bool published = true, reserved = true, apart = true;
    for (int round = 0; round < 50; ++round) {
        ga::QualifiedFreestore live;
        expect(static_cast<bool>(live.update(row)) && static_cast<bool>(live.initialize(17, members)), "player 17 has an initialized store");
        auto view = live.clone();
        std::atomic<bool> go{false};
        std::shared_ptr<const ga::FreestorePool> pool;
        std::thread lane([&] {
            const eawr::sim::InlineExecutor executor;
            while (!go.load(std::memory_order_relaxed)) {}
            if (auto done = live.publish(17, executor)) pool = std::move(done).value();
        });
        go.store(true, std::memory_order_relaxed);
        const auto held = view.reserve(17, 300, 77);
        lane.join();
        published = published && pool && pool->objects.size() == 1 && pool->reservations.empty();
        reserved = reserved && held && held.value();
        apart = apart && live.reservations(17)->empty() && view.reservations(17)->contains(300);
    }
    expect(published, "the lane published the untouched store every time");
    expect(reserved && apart, "the sim thread's write went to its own copy every time");
}
// #6842 / CGS-19: while the view is the AI's budget, one AI player's refused fiscal cycle (here a tactical credit switch under a
// parent fiscal service, and a negative balance) is that player's: it is reported, skipped for that player (its ledger unchanged),
// the credit still succeeds, a negative income is simply applied, and the logged credit replays and reloads the same.
void billing_view_isolates_fiscal_refusal() {
    using Fixed = eawr::sim::math::Fixed;
    using Kind = gc::GalacticSession::CreditNotification::Kind;
    const auto credits = [](std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
    auto switched = budget(credits(100)); switched.tactical.switched = true;
    cp::GalacticAiBillingPublication first{0, 0, {{1, budget(credits(100))}, {2, switched}}, {}, {}, {}, {}, {}, {}, {}};
    cp::GalacticAiBillingView view;
    struct Recorder final : cp::GalacticAiBillingView::FaultObserver {
        void isolated_fault(gc::PlayerId player, const eawr::core::Diagnostic& fault) override { reported.emplace_back(player, fault.message); }
        std::vector<std::pair<gc::PlayerId, std::string>> reported;
    };
    const auto recorder = std::make_shared<Recorder>();
    auto& reported = recorder->reported;
    view.bind_fault_observer(recorder);
    view.capture(first);
    expect(static_cast<bool>(view.publish_due(0)) && view.active(), "the view is the AI's budget");
    const auto player_one = view.ledgers().at(1);
    expect(static_cast<bool>(view.credit({Kind::fiscal, 1, credits(900), credits(-30), credits(10)})) && reported.empty()
        && view.ledgers().at(1) != player_one && view.ledgers().at(1).last_service_income == credits(-3),
        "a negative income is applied to the view's ledger and is not a fault");
    const auto afterwards = view.ledgers();
    expect(static_cast<bool>(view.credit({Kind::fiscal, 2, credits(900), credits(30), credits(10)})) && reported.size() == 1
        && reported.front().first == 2 && view.ledgers() == afterwards,
        "a fiscal credit to a tactically switched player is skipped for that player and does not end the session");
    expect(static_cast<bool>(view.credit({Kind::fiscal, 1, credits(-1), credits(1), credits(10)})) && reported.size() == 2
        && reported.back().first == 1 && view.ledgers() == afterwards,
        "a refused fiscal cycle of another player is skipped for that player too");
    expect(view.log_end() == 3, "every credit stays logged");
    const auto replayed = view.latest_replayed();
    expect(replayed && replayed.value().first == view.ledgers(), "the logged credits replay to the same ledgers, the refused ones skipped again");
    std::vector<std::uint8_t> stored; expect(static_cast<bool>(view.encode(stored)), "the view saves");
    cp::GalacticAiBillingView reloaded;
    expect(static_cast<bool>(reloaded.restore(stored)) && reloaded.ledgers() == view.ledgers(), "and reloads to the same ledgers");
    // A load replaces the view's state, not its wiring: the bound observer still hears the next refusal, exactly once.
    const auto heard = reported.size();
    expect(static_cast<bool>(view.restore(stored)), "the bound view loads its own saved block");
    expect(static_cast<bool>(view.credit({Kind::fiscal, 2, credits(900), credits(30), credits(10)})) && reported.size() == heard + 1
        && reported.back().first == 2, "after a load a refused cycle is still skipped and reported exactly once");
    // The runtime says a refusal once per player and refusal for the session.
    cp::IsolatedFaultOnce once;
    eawr::core::Diagnostic fault; fault.code = "EAWR-GCFUND-0001"; fault.message = "refused";
    auto other = fault; other.message = "refused otherwise";
    expect(once.first(2, fault) && !once.first(2, fault) && once.first(3, fault) && once.first(2, other) && !once.first(2, other),
        "a refusal is said once per player and refusal");
}
// GA-24: a script's budget read never follows the live funding once the AI published its budget: the lane may be changing it.
void script_budgets_follow_the_publication() {
    using Fixed = eawr::sim::math::Fixed;
    const auto share = [](std::int64_t tenths) { gc::funding::Ledger ledger; ledger.categories[7].share = Fixed::from_raw(tenths * Fixed::scale / 10); return ledger; };
    const std::array<gc::PlayerId, 2> players{1, 2};
    eawr::script::foc::ai::GalacticFunding live;
    gc::funding::State state; state[1] = share(2);
    expect(static_cast<bool>(live.restore(std::move(state))), "the live funding loads");
    cp::GalacticAiBillingView view;
    const auto first = cp::script_budgets(view, live, players);
    expect(first.size() == 1 && first.at(1) == *live.ledger(1), "before the first publication a script reads the AI's budget");
    cp::GalacticAiBillingPublication shown; shown.ledgers = {{1, share(5)}};
    cp::GalacticAiBillingPublication later; later.visible_at = 30; later.ledgers = {{1, share(9)}};
    view.capture(shown);
    expect(static_cast<bool>(view.publish_due(0)), "the budget is published");
    view.capture(later);
    expect(static_cast<bool>(view.publish_due(29)) && cp::script_budgets(view, live, players).at(1) == share(5),
        "then it reads the published budget, not the live one and not a window that is not visible yet");
    expect(static_cast<bool>(view.publish_due(30)) && cp::script_budgets(view, live, players).at(1) == share(9),
        "and the next window's budget from its tick on");
}
// Async step 3b: a window finished and not adopted is saved as its own tagged block after the stage losses, and only while one waits.
void finished_window_save() {
    using Fixed = eawr::sim::math::Fixed;
    const auto schedule = ga::standard_async_schedule;
    ga::OutboxBatch::Contents batch{45, {9000, 300}, 812, {}};
    for (const std::uint32_t virtual_tick : {1U, 3U}) {
        ga::OutboxSlice slice; slice.snapshot_tick = 45; slice.virtual_tick = virtual_tick;
        slice.apply_tick = ga::apply_tick(schedule, 45, virtual_tick);
        batch.slices.push_back(std::move(slice));
    }
    cp::GalacticAiBillingPublication publication{75, 4, {{1, budget(Fixed::from_raw(12 * Fixed::scale))}}, {}, {}, {}, {}, {}, {}, {}};
    publication.diagnostics.push_back("window note");
    std::vector<std::uint8_t> bytes{1, 2, 3}; // what came before (the stage losses) stays untouched
    expect(static_cast<bool>(cp::encode_finished_window(bytes, 46, batch, publication)), "a finished window saves");
    expect(bytes[0] == 1 && bytes[1] == 2 && bytes[2] == 3, "the block is appended");
    const auto block = std::span<const std::uint8_t>(bytes).subspan(3);
    std::optional<cp::GalacticAiFinishedWindow> window;
    const auto used = cp::restore_finished_window_prefix(block, schedule, window);
    expect(used && used.value() == block.size() && window && window->adopt_at == 46 && window->batch.snapshot_tick == 45
        && window->batch.frontier.id == 9000 && window->batch.frontier.invasion == 300 && window->batch.floor == 812
        && window->batch.slices.size() == 2 && window->batch.slices[1].virtual_tick == 3 && window->publication
        && window->publication->visible_at == 75 && window->publication->log_cut == 4 && window->publication->diagnostics.size() == 1,
        "the finished window reloads whole");
    std::vector<std::uint8_t> again;
    expect(cp::encode_finished_window(again, window->adopt_at, window->batch, window->publication)
        && again == std::vector<std::uint8_t>(block.begin(), block.end()), "a reloaded finished window saves the same bytes");
    std::vector<std::uint8_t> bare;
    expect(static_cast<bool>(cp::encode_finished_window(bare, 46, batch, std::nullopt)), "a finished window without a publication saves");
    std::optional<cp::GalacticAiFinishedWindow> no_publication;
    const auto bare_used = cp::restore_finished_window_prefix(bare, schedule, no_publication);
    expect(bare_used && bare_used.value() == bare.size() && no_publication && !no_publication->publication, "and reloads without one");
    std::optional<cp::GalacticAiFinishedWindow> none = std::move(window);
    const std::vector<std::uint8_t> nothing;
    const auto none_used = cp::restore_finished_window_prefix(nothing, schedule, none);
    expect(none_used && none_used.value() == 0 && !none,
        "no block means no finished window (a save made without an adoption delay)");
    auto truncated = std::vector<std::uint8_t>(block.begin(), block.end()); truncated.pop_back();
    std::optional<cp::GalacticAiFinishedWindow> refused;
    expect(!cp::restore_finished_window_prefix(truncated, schedule, refused), "a truncated finished window is refused");
    // WGA-525: an evaluator can end a window with one GlobalValue write. A deletion is the shortest row, and any string is a key.
    using Scalar = cp::GalacticStoryGlobals::Scalar;
    const std::string beyond(ga::native_state_max_text_bytes + 1, 'k');
    const std::vector<cp::GalacticStoryGlobals::Write> writes{{"k", std::nullopt}, {"", std::nullopt}, {beyond, std::nullopt},
        {"", Scalar{eawr::script::numeric::LuaNumber(3)}}, {"k", Scalar{true}}, {"", Scalar{std::string{}}}};
    for (const auto& write : writes) {
        auto ending = publication; ending.global_writes = {write};
        std::vector<std::uint8_t> stored;
        expect(static_cast<bool>(cp::encode_finished_window(stored, 46, batch, ending)), "a window that ends with a global write saves");
        std::optional<cp::GalacticAiFinishedWindow> loaded;
        const auto read = cp::restore_finished_window_prefix(stored, schedule, loaded);
        expect(read && read.value() == stored.size() && loaded && loaded->publication && loaded->publication->global_writes == ending.global_writes,
            "a window that ends with one short global write reloads");
        stored.pop_back();
        std::optional<cp::GalacticAiFinishedWindow> cut;
        expect(!cp::restore_finished_window_prefix(stored, schedule, cut), "a cut global write is refused");
    }
    cp::GalacticStoryGlobals store; store.activate({});
    std::vector<eawr::core::LoadNote> notes;
    store.merge(std::vector<cp::GalacticStoryGlobals::Write>{{"", Scalar{eawr::script::numeric::LuaNumber(3)}}}, notes);
    std::vector<std::uint8_t> kept; store.encode(kept);
    cp::GalacticStoryGlobals reloaded;
    const auto kept_used = reloaded.restore_prefix(kept);
    expect(notes.empty() && kept_used && kept_used.value() == kept.size() && reloaded.values() == store.values() && reloaded.values().contains(""),
        "the story store saves and reloads the empty key");
}
// #9790: the AI lane shell is built at install on its own thread from a copy of the live setup. That build must equal the lazy build the
// first window cut used to do, before and after the same refresh from the live session.
void lane_shell_prebuilt_from_a_setup_copy_equals_the_lazy_build() {
    auto live_result = gc::GalacticSession::create(gc::synthetic_galaxy());
    if (!live_result) throw std::runtime_error(live_result.error().message);
    auto live = std::move(live_result).value();
    auto lazy = gc::GalacticSession::create_lane_shell(live);
    if (!lazy) throw std::runtime_error(lazy.error().message);
    auto pending = std::async(std::launch::async, [setup = live.setup()]() { return gc::GalacticSession::create(setup); });
    auto prebuilt = pending.get();
    if (!prebuilt) throw std::runtime_error(prebuilt.error().message);
    expect(prebuilt.value().canonical_state_bytes() == lazy.value().canonical_state_bytes(),
        "a lane shell built from a setup copy on another thread starts with the lazily built shell's state");
    auto refreshed_lazy = lazy.value().refresh_lane(live);
    auto refreshed_prebuilt = prebuilt.value().refresh_lane(live);
    expect(refreshed_lazy && refreshed_prebuilt, "both shells refresh from the live session");
    expect(prebuilt.value().canonical_state_bytes() == lazy.value().canonical_state_bytes(),
        "the two shells stay equal after the same refresh");
}
// #13153: which AI work a takeover makes void, and how long that is remembered. AI ticks on the schedule of a player's campaign: a window
// every 15 ticks, its slices due from 30 ticks after its cut.
void takeovers_void_and_save() {
    const auto schedule = ga::lane_async_schedule;
    cp::GalacticAiTakeovers takeovers;
    std::vector<std::uint8_t> bytes; takeovers.encode(bytes);
    expect(takeovers.empty() && bytes.empty() && !takeovers.voids(2, 0) && !takeovers.since_previous_cut(2, 15, schedule.batch_ticks), "without a takeover nothing is void or saved");
    // Cut at 0, taken before the service of tick 14, left again: at the cut of 15 and when the slice falls due at 30 the AI plays.
    takeovers.note(2, 14);
    expect(takeovers.voids(2, 0) && !takeovers.voids(2, 15) && !takeovers.voids(3, 0), "the player's work of the window before the takeover is void, later work and another player's is not");
    expect(takeovers.since_previous_cut(2, 15, schedule.batch_ticks) && !takeovers.since_previous_cut(2, 30, schedule.batch_ticks), "one cut starts the plans over, the next does not again");
    cp::GalacticAiTakeovers at_cut; at_cut.note(2, 15);
    expect(at_cut.voids(2, 0) && !at_cut.voids(2, 15) && at_cut.since_previous_cut(2, 15, schedule.batch_ticks)
        && !at_cut.since_previous_cut(2, 30, schedule.batch_ticks), "a takeover just before a cut counts for that cut alone");
    // A save while the human plays, or before the slice falls due.
    takeovers.note(4, 20); takeovers.encode(bytes);
    auto framed = bytes; framed.push_back(0);
    cp::GalacticAiTakeovers loaded;
    const auto used = loaded.restore_prefix(framed);
    std::vector<std::uint8_t> again; loaded.encode(again);
    expect(used && used.value() == bytes.size() && again == bytes && loaded.voids(2, 0) && loaded.voids(4, 15) && !loaded.voids(4, 30), "a save keeps every player's takeover");
    for (std::uint64_t tick = 14; tick < 14 + 45; ++tick) { takeovers.prune(tick, schedule); expect(takeovers.voids(2, 0), "kept while a slice from before it can still fall due"); }
    takeovers.prune(14 + 45, schedule);
    expect(!takeovers.voids(2, 0) && takeovers.voids(4, 15), "forgotten once none can, each player for itself");
    takeovers.prune(20 + 45, schedule);
    std::vector<std::uint8_t> none; takeovers.encode(none);
    expect(takeovers.empty() && none.empty(), "and then nothing is saved");
    expect(loaded.restore_prefix({}) && loaded.empty(), "a save from before the takeovers were kept loads without one");
    auto damaged = bytes; damaged.pop_back();
    expect(!loaded.restore_prefix(damaged), "a cut-off block is refused");
}
} // namespace

int case_galactic_ai_lane_inbox_tests() {
    try {
        refusal_entries_save();
        held_refusals_wait_for_the_body_tick();
        inbox_order_and_save();
        type_switch_save();
        billing_view_visibility_and_save();
        billing_view_isolates_fiscal_refusal();
        script_budgets_follow_the_publication();
        story_globals_split();
        stage_losses_reconcile();
        stage_loss_rebirth_after_readmission();
        changed_without_birth_admitted();
        changed_without_birth_unplaced_ignored();
        probe_reads_frozen_view_while_the_lane_writes();
        shared_store_is_copied_while_the_lane_publishes();
        finished_window_save();
        takeovers_void_and_save();
        lane_shell_prebuilt_from_a_setup_copy_equals_the_lazy_build();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
