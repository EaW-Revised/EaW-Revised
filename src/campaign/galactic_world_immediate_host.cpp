#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "../script/foc/galactic_ai_economic_replay.hpp"

#include <algorithm>
#include <limits>
#include <optional>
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
    WorldBatch(std::shared_ptr<const Shared> owner, gc::GalacticSession::NativeActionShadow shadow)
        : shared(std::move(owner)), batch(shadow), captured(std::move(shadow)) {}

    gc::GalacticSession::NativeActionShadow& shadow() noexcept override { return batch; }
    const gc::GalacticSession::NativeActionShadow& shadow() const noexcept override { return batch; }
    const gc::GalacticSession& world() const noexcept override { return *shared->world; }
    std::size_t publish_journal{};
    void on_publish(std::function<core::Result<void>(gc::GalacticSession&)> write, std::size_t journal) override {
        publish_writes.push_back(std::move(write)); publish_journal += journal;
    }
    std::size_t repeated_orders{}; // this batch's landing orders in a replay: publication writes no entry for them
    void keep_order_entry() override {
        if (shared->world->repeats_recording()) ++repeated_orders;
        else on_publish([](gc::GalacticSession& world) { world.reserve_journal_entry(); return core::Result<void>::success(); }, 1);
    }
    void note_query_work(std::uint64_t records) const noexcept override { scanned += records; }
    std::uint64_t take_query_work() noexcept override { return std::exchange(scanned, 0); }
    std::shared_ptr<const GalacticActorIndex>& actor_index() const noexcept override { return index; }
    std::unique_ptr<auth::ImmediateEffectState> clone() const override { return std::make_unique<WorldBatch>(*this); }
    // The rows a clone shares and then copies on its first write are those this batch already changed, beside the
    // staged effects, notifications and publication writes it carries.
    std::uint64_t clone_units() const noexcept override {
        return 1 + 4 * (effects.size() + credits.size() + publish_writes.size() + stances.size() + batch.actor_changes().size());
    }

    // The actor as this batch sees it: an existing actor of the world, or one the batch created.
    const gc::CensusObject* actor(std::uint64_t id) const {
        if (batch.script_removed(id)) return nullptr;
        if (const auto* row = batch.actor(id)) return row;
        return batch.created_object(id);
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
        part.emplace(gc_profile::Phase::spawn_probe);
        if (shared->rules.birth_probe) {
            const auto base = shared->world->snapshot();
            if (auto probed = shared->rules.birth_probe(*base, batch, batch.actor_changes().subspan(first_birth), executor); !probed) {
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
    Values prevent(const auth::ValueList& args) {
        // RGC-178 / L-57: only an actor whose owner has an AI pool; any other owner (a human seat) is a warning without effect,
        // never a script error. The second element names the refusal: "actor" (no such actor) or "pool" (no AI pool).
        const auto id = args.size() == 2 ? handle_id(args[0], script::foc::handle_game_object) : std::nullopt;
        const auto* value = args.size() == 2 ? std::get_if<bool>(&args[1].data) : nullptr;
        if (!id || !value) return refused<auth::ValueList>("Prevent_AI_Usage requires an actor and Boolean");
        const auto* row = actor(*id);
        if (!row) return Values::success({auth::Value{false}, auth::Value{std::string("actor")}});
        if (!shared->rules.ai_players.contains(row->owner)) return Values::success({auth::Value{false}, auth::Value{std::string("pool")}});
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
        batch.stage_script_journal(gc::NativeEffectKind::cash, payload);
        effects.emplace_back(gc::NativeEffectKind::cash, std::move(payload));
        return Values::success({});
    }

    std::optional<PlayerStanceRead> stance(const auth::ValueList& args, gc::PlayerId& player, gc::PlayerId& other) const {
        const auto first = args.size() >= 2 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
        const auto second = args.size() >= 2 ? handle_id(args[1], script::foc::handle_player) : std::nullopt;
        constexpr auto limit = std::numeric_limits<gc::PlayerId>::max();
        if (!first || !second || *first > limit || *second > limit) return std::nullopt;
        player = static_cast<gc::PlayerId>(*first); other = static_cast<gc::PlayerId>(*second);
        auto read = read_player_stance(*shared->world->snapshot(), player, other);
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
        on_publish([player, other, value](gc::GalacticSession& world) { return world.set_player_stance(player, other, value); }, 1);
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
        if (batch.script_journal_entries() + publish_journal + batch.script_usage_entries() + repeated_orders < room) return false;
        // A replay has this step's recorded entries in the journal already, so its room is never more than the live game had here.
        return journal_entries() + repeated_orders >= (world.repeats_recording() ? repeated_journal_room(world) : room);
    }

    Values apply(std::string_view action, const auth::ValueList& args) override {
        // Every action may add a command-journal entry. A full journal is a refusal of this action (a script error for
        // the caller), checked here so that publication cannot be the place a limit is first met.
        if (journal_full())
            return refused<auth::ValueList>("the galactic command journal is full");
        auto result = act(action, args);
        if (result) admitted.emplace_back(action, args);
        return result;
    }
    core::Result<void> restore_admitted() {
        batch = captured;
        effects.clear(); credits.clear(); publish_writes.clear(); publish_journal = 0; repeated_orders = 0; stances.clear(); index.reset();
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
        if (name == "galactic.credits") {
            const auto player = args.size() == 1 ? handle_id(args[0], script::foc::handle_player) : std::nullopt;
            if (!player || *player > std::numeric_limits<gc::PlayerId>::max()) return refused<auth::ValueList>("invalid credit query player");
            const auto amount = batch.credits(static_cast<gc::PlayerId>(*player));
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
        // Publication below changes the world step by step: everything a script's data can make fail is settled before
        // the first step. The journal is that: its bound, sequence and phase order for every entry the batch will write.
        if (!world.native_journal_can_take(batch->journal_entries()))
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
        // Births reach the AI as ordinary actor-change notifications (not prepared here), with the staged AI-usage writes in
        // call order among them.
        if (auto committed = world.commit_native_actions(batch->batch, false, true); !committed) return committed;
        if (!batch->batch.has_script_removals() && !batch->batch.has_script_launches()) for (const auto& [kind, payload] : batch->effects)
            if (auto recorded = world.append_native_effect(kind, payload); !recorded) return recorded;
        for (const auto& change : batch->batch.actor_changes()) {
            if ((change.prevent_ai_usage || change.prefer_ground) && !batch->batch.script_removed(change.actor))
                if (auto saved = world.set_story_ai_usage(change.actor, change.prevent_ai_usage, change.prefer_ground); !saved) return saved;
        }
        for (const auto& notice : batch->credits)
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

std::shared_ptr<script::authoritative::ImmediateEffectHost> make_galactic_world_immediate_host(
    sim::galactic::GalacticSession& world, GalacticWorldImmediateRules rules, std::size_t max_requests) {
    auto shared = std::make_shared<Shared>();
    shared->world = &world; shared->rules = std::move(rules); shared->max_requests = max_requests;
    return std::make_shared<WorldHost>(std::move(shared));
}
} // namespace eawr::campaign
