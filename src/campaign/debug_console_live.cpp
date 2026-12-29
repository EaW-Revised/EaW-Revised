#include "eawr/campaign/debug_console_live.hpp"

#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace eawr::campaign {
namespace gc = sim::galactic;
using Fixed = sim::math::Fixed;

namespace {
// Journal payloads of native effect kind 24 (debug_console): an operation byte, then little-endian fields.
constexpr std::uint8_t op_credits = 1; // uint32 player, int64 Q24 raw amount
constexpr std::uint8_t op_complete = 3;
constexpr std::uint8_t op_victory = 4;
constexpr std::uint8_t op_spawn = 2;   // uint32 player, uint64 planet, uint64 type (one entry per object)
constexpr std::uint8_t op_instant_build = 5; // uint32 player, uint8 the resulting state (a flip is decided live, never by a replay)

template<class T> core::Result<T> refused(std::string message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_command);
    d.message = "debug command refused: " + std::move(message); return core::Result<T>::failure(std::move(d));
}
template<class T> core::Result<T> malformed(std::string message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = "debug console journal: " + std::move(message); return core::Result<T>::failure(std::move(d));
}
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, const unsigned size) {
    for (unsigned i = 0; i < size; ++i) { bytes.push_back(static_cast<std::uint8_t>(value)); value >>= 8U; }
}
struct Cursor {
    std::span<const std::uint8_t> bytes;
    std::size_t at{};
    bool read(std::uint64_t& value, const unsigned size) {
        if (size > bytes.size() - at) return false;
        value = 0;
        for (unsigned i = 0; i < size; ++i) value |= static_cast<std::uint64_t>(bytes[at++]) << (i * 8U);
        return true;
    }
    [[nodiscard]] bool done() const noexcept { return at == bytes.size(); }
};

bool has_account(const gc::GalacticSnapshot& snapshot, const gc::PlayerId player) {
    const auto& economy = snapshot.player_economy();
    return economy && std::any_of(economy->players.begin(), economy->players.end(), [&](const auto& row) { return row.player == player; });
}

core::Result<void> credit(gc::GalacticSession& world, const gc::PlayerId player, const Fixed amount) {
    auto one = Fixed::from_integer(1);
    if (!one) return core::Result<void>::failure(one.error());
    // A debug grant is a windfall at multiplier one: the AI's positive multiplier does not apply to it.
    auto added = world.add_credits(player, amount, one.value());
    return added ? core::Result<void>::success() : core::Result<void>::failure(added.error());
}

// #9970: a console spawn is a cheat, not a retail script call (retail's Spawn_Unit makes no battle test, GOL-08). The spawned
// fleet is the arrival: when its owner has a potential conflict at the planet (an enemy fleet or starbase already there), the
// SAME orbit test an arriving fleet runs (the journaled native orbit recheck, WGM-154) queues the battle prompt. The first new
// fleet carries the test; the rest of the spawn shares its orbit, so one battle covers them. Nothing is journaled or changed
// when the owner has no potential conflict at the planet. The effect is journaled after the spawn entries, so replay repeats it.
core::Result<void> recheck_spawned_orbit(gc::GalacticSession& world, const gc::DebugSpawnArgs& spawn, const sim::EntityId first_new_id,
    const sim::PartitionExecutor& executor) {
    const auto snapshot = world.snapshot();
    if (!snapshot->movement()) return core::Result<void>::success();
    const auto& access = snapshot->movement()->access;
    const auto row = std::find_if(access.begin(), access.end(), [&](const auto& value) {
        return value.player == spawn.player && value.planet == spawn.planet;
    });
    if (row == access.end() || !row->accessible || !row->potential_conflict) return core::Result<void>::success();
    gc::FleetId fleet{};
    for (const auto& candidate : snapshot->fleets()) {
        if (candidate.id < first_new_id || candidate.owner != spawn.player || candidate.orbit != spawn.planet || candidate.motion.transit) continue;
        if (!fleet || candidate.id < fleet) fleet = candidate.id;
    }
    if (!fleet) return core::Result<void>::success();
    return world.recheck_native_orbit_for_next_step(spawn.player, fleet, executor);
}

struct Executor {
    DebugCreation creation;

    core::Result<void> apply(gc::GalacticSession& world, const gc::DebugConsoleCommand& command, const sim::PartitionExecutor& executor) const {
        if (const auto complete = gc::decode_debug_complete(command)) {
            if (!has_account(*world.snapshot(), complete->player) || !world.snapshot()->production()) return refused<void>("unknown player or no production");
            std::vector<std::uint8_t> bytes{op_complete}; put(bytes, complete->player, 4);
            if (auto recorded = world.append_native_effect(gc::NativeEffectKind::debug_console, std::move(bytes)); !recorded) return recorded;
            return world.debug_complete_production(complete->player);
        }
        if (const auto build = gc::decode_debug_instant_build(command)) {
            if (!has_account(*world.snapshot(), build->player) || !world.snapshot()->production()) return refused<void>("unknown player or no production");
            const auto& held = world.instant_build_players();
            const bool on = build->mode == gc::debug_switch_flip ? !std::binary_search(held.begin(), held.end(), build->player) : build->mode != 0;
            std::vector<std::uint8_t> bytes{op_instant_build}; put(bytes, build->player, 4); put(bytes, on ? 1U : 0U, 1);
            if (auto recorded = world.append_native_effect(gc::NativeEffectKind::debug_console, std::move(bytes)); !recorded) return recorded;
            world.set_instant_build(build->player, on);
            return core::Result<void>::success();
        }
        if (const auto victory = gc::decode_debug_victory(command)) {
            const auto snapshot = world.snapshot();
            const auto& monitor = snapshot->victory();
            if (!monitor || monitor->pending || monitor->installed.size() >= gc::galactic_max_objects ||
                std::none_of(monitor->context.players.begin(), monitor->context.players.end(),
                [&](const auto& row) { return row.player == victory->player; })) return refused<void>("victory unavailable or winner already pending");
            const auto& relations = snapshot->control() ? snapshot->control()->relations : monitor->context.relations;
            std::vector<sim::EntityId> victims;
            for (const auto& actor : snapshot->actor_records()) {
                const bool enemy = actor.owner != victory->player && std::any_of(relations.begin(), relations.end(),
                    [&](const auto& row) { return row.player == victory->player && row.other == actor.owner && !row.allied; });
                const bool location = std::any_of(snapshot->planets().begin(), snapshot->planets().end(),
                    [&](const auto& row) { return row.id == actor.id; }) ||
                    std::any_of(snapshot->routes().begin(), snapshot->routes().end(), [&](const auto& row) { return row.id == actor.id; });
                if (enemy && !location && !actor.dead && !actor.delete_pending) victims.push_back(actor.id);
            }
            // RCC-117: each despawn records its own effect before op_victory, so replay applies the same ordered removals.
            // Preflight above covers known monitor, player and capacity refusals before any removal is recorded.
            for (const auto id : victims) {
                const auto current = world.snapshot();
                if (std::none_of(current->actor_records().begin(), current->actor_records().end(), [id](const auto& actor) { return actor.id == id; })) continue;
                if (auto killed = world.despawn_script_object(id); !killed) return killed;
            }
            std::vector<std::uint8_t> bytes{op_victory}; put(bytes, victory->player, 4);
            if (auto recorded = world.append_native_effect(gc::NativeEffectKind::debug_console, std::move(bytes)); !recorded) return recorded;
            auto applied = world.debug_story_victory(victory->player, executor);
            return applied ? core::Result<void>::success() : core::Result<void>::failure(applied.error());
        }
        if (const auto money = gc::decode_debug_money(command)) {
            if (money->amount == 0) return refused<void>("money needs a non-zero amount");
            if (!has_account(*world.snapshot(), money->player)) return refused<void>("the faction has no credit account");
            auto value = Fixed::from_integer(money->amount);
            if (!value) return refused<void>("the amount is out of range");
            std::vector<std::uint8_t> bytes{op_credits};
            put(bytes, money->player, 4); put(bytes, static_cast<std::uint64_t>(value.value().raw()), 8);
            if (auto recorded = world.append_native_effect(gc::NativeEffectKind::debug_console, std::move(bytes)); !recorded) return recorded;
            return credit(world, money->player, value.value());
        }
        if (const auto spawn = gc::decode_debug_spawn(command)) {
            if (!creation.stage || !creation.place) return refused<void>("this galaxy has no creation inputs");
            const auto snapshot = world.snapshot();
            if (!has_account(*snapshot, spawn->player)) return refused<void>("the faction is not a player of this galaxy");
            const auto planets = snapshot->planets();
            if (std::none_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == spawn->planet; }))
                return refused<void>("unknown planet");
            const gc::GalacticSession::NativeProductionRequest request{spawn->player, spawn->planet, spawn->type, {}};
            const auto first_new_id = world.next_entity_id();
            for (unsigned i = 0; i < spawn->count; ++i) {
                // Each object is staged on the world as it stands before its entry is written: a builder refusal or a
                // placement without a primary object refuses here, with nothing journaled for it.
                auto staged = creation.stage(world, request);
                if (!staged) return refused<void>(staged.error().message);
                if (!staged.value()) return refused<void>("the placement would make no object");
                std::vector<std::uint8_t> bytes{op_spawn};
                put(bytes, spawn->player, 4); put(bytes, spawn->planet, 8); put(bytes, spawn->type, 8);
                if (auto recorded = world.append_native_effect(gc::NativeEffectKind::debug_console, std::move(bytes)); !recorded) return recorded;
                auto placed = creation.place(world, request, executor);
                if (!placed) return core::Result<void>::failure(placed.error());
                // Staged but no primary (the commit's own validation): a live diagnostic; the journal entry replays the same.
                if (!placed.value()) return refused<void>("the placement made no object");
            }
            return recheck_spawned_orbit(world, *spawn, first_new_id, executor);
        }
        if (const auto kill = gc::decode_debug_kill(command)) return world.despawn_script_object(kill->object);
        if (const auto tech = gc::decode_debug_tech(command)) {
            if (!has_account(*world.snapshot(), tech->player)) return refused<void>("the faction has no technology account");
            if (const auto supported = gc::supported_tech_level(world.setup()); tech->level > supported)
                return refused<void>("tech level " + std::to_string(tech->level) + " is past the highest supported level "
                    + std::to_string(supported));
            gc::GalacticSession::TechnologyWrite write;
            write.player = tech->player; write.target = tech->level;
            write.maximum = gc::GalacticSession::TechnologyMaximum::keep; // WGEP-42: the level clamps to the player's maximum
            auto written = world.set_technology(write);
            return written ? core::Result<void>::success() : core::Result<void>::failure(written.error());
        }
        return refused<void>("the verb's arguments do not decode");
    }

    core::Result<void> replay(gc::GalacticSession& world, const gc::NativeEffect& effect, const sim::PartitionExecutor& executor) const {
        Cursor in{effect.payload};
        std::uint64_t op{}, player{}, a{}, b{};
        if (!in.read(op, 1) || !in.read(player, 4)) return malformed<void>("truncated entry");
        if (op == op_complete && in.done()) return world.debug_complete_production(static_cast<gc::PlayerId>(player));
        if (op == op_instant_build) {
            if (!in.read(a, 1) || a > 1 || !in.done()) return malformed<void>("invalid instant build entry");
            world.set_instant_build(static_cast<gc::PlayerId>(player), a != 0);
            return core::Result<void>::success();
        }
        if (op == op_victory && in.done()) {
            auto applied = world.debug_story_victory(static_cast<gc::PlayerId>(player), executor);
            return applied ? core::Result<void>::success() : core::Result<void>::failure(applied.error());
        }
        if (op == op_credits) {
            if (!in.read(a, 8) || !in.done()) return malformed<void>("invalid credits entry");
            return credit(world, static_cast<gc::PlayerId>(player), Fixed::from_raw(static_cast<std::int64_t>(a)));
        }
        if (op == op_spawn) {
            if (!in.read(a, 8) || !in.read(b, 8) || !in.done()) return malformed<void>("invalid spawn entry");
            if (!creation.place) return malformed<void>("a spawn entry needs creation inputs");
            // A placement that made no primary object was only a diagnostic live, so it is accepted here too.
            auto placed = creation.place(world, {static_cast<gc::PlayerId>(player), a, b, {}}, executor);
            return placed ? core::Result<void>::success() : core::Result<void>::failure(placed.error());
        }
        return malformed<void>("unknown operation");
    }
};

} // namespace

core::Result<void> bind_debug_console_verbs(GameSession& game, DebugCreation creation) {
    auto state = std::make_shared<const Executor>(Executor{std::move(creation)});
    game.set_debug_verbs([state](gc::GalacticSession& world, const gc::DebugConsoleCommand& command, const sim::PartitionExecutor& executor) {
        return state->apply(world, command, executor);
    });
    return game.configure_native_replay_owners([state](gc::GalacticSession& world) {
        world.set_native_effect_replayer(gc::NativeEffectKind::debug_console,
            [state](gc::GalacticSession& owner, const gc::NativeEffect& effect, const sim::PartitionExecutor& executor) {
                return state->replay(owner, effect, executor);
            });
        return core::Result<void>::success();
    });
}

core::Result<void> bind_stock_debug_console_verbs(GameSession& game, const CampaignSetupPlan& plan) {
    // The creation inputs are rebuilt from the live authoring on first use, like the story rewards' (#683).
    struct Inputs {
        CampaignSetupPlan plan;
        std::shared_ptr<const StartingForceInputs> force;
        core::Result<void> ensure(const gc::GalacticSnapshot& snapshot) {
            if (force) return core::Result<void>::success();
            auto rebuilt = rebuild_starting_force_inputs(snapshot, plan);
            if (!rebuilt) return core::Result<void>::failure(rebuilt.error());
            force = std::move(rebuilt).value();
            return core::Result<void>::success();
        }
    };
    auto inputs = std::make_shared<Inputs>(Inputs{plan, {}});
    DebugCreation creation;
    creation.stage = [inputs](const gc::GalacticSession& world, const gc::GalacticSession::NativeProductionRequest& request)
        -> core::Result<bool> {
        const auto snapshot = world.snapshot();
        if (auto ready = inputs->ensure(*snapshot); !ready) return core::Result<bool>::failure(ready.error());
        if (std::none_of(inputs->force->bindings.begin(), inputs->force->bindings.end(), [&](const auto& row) { return row.id == request.type; }))
            return refused<bool>("the type is not part of the creation inputs");
        // The builder place_due_hero runs, on the same snapshot and id frontier, without committing anything.
        auto staged = stock_native_force_builder(inputs->force, request)(*snapshot, world.next_entity_id());
        if (!staged) return core::Result<bool>::failure(staged.error());
        return core::Result<bool>::success(staged.value().primary != 0);
    };
    creation.place = [inputs](gc::GalacticSession& world, const gc::GalacticSession::NativeProductionRequest& request,
        const sim::PartitionExecutor& executor) -> core::Result<bool> {
        if (auto ready = inputs->ensure(*world.snapshot()); !ready) return core::Result<bool>::failure(ready.error());
        auto placed = world.place_due_hero(request, stock_native_force_builder(inputs->force, request), executor);
        if (!placed) return core::Result<bool>::failure(placed.error());
        return core::Result<bool>::success(placed.value().primary != 0);
    };
    return bind_debug_console_verbs(game, std::move(creation));
}

} // namespace eawr::campaign
