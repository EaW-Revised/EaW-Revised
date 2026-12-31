#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "eawr/sim/galactic/graph.hpp"
#include "eawr/sim/math/geometry.hpp"

#include "galactic_ai_runtime.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::campaign {
namespace gc = sim::galactic;
namespace st = sim::galactic::story;
using Outcome = GameSession::StoryRewardOutcome;
using Fixed = sim::math::Fixed;

namespace {
// Journal payloads of native effect kind 20 (story_reward): an operation byte, then little-endian fields.
constexpr std::uint8_t op_spawn = 1;   // uint32 player, uint64 planet, uint64 type
constexpr std::uint8_t op_credits = 2; // uint32 player, int64 Q24 raw amount
constexpr std::uint8_t op_switch_control = 3; // uint32 player, uint32 type length, the type name's bytes (#6917)
constexpr std::uint8_t op_planet_faction = 4; // uint32 new owner player, uint64 planet
constexpr std::uint8_t op_black_market = 5; // uint32 player, uint32 item id (its 1-based registration ordinal)
constexpr std::uint8_t op_planet_access = 6; // uint32 player (unused), uint64 planet, uint8 operation (0 reveal, 1 restrict, 2 invasion enabled), uint8 flag
constexpr std::uint8_t op_invade = 7; // uint32 player, uint64 planet, uint64 transport, then uint8 1 only when a plot took the landing over (WST-43 INVADE_PLANET)
constexpr std::uint8_t op_invade_fleet = 8; // uint32 player, uint64 planet, uint32 count, count uint64 transports, uint8 whether a plot took the landing over (WST-57 Invade)
constexpr std::uint8_t op_planet_site = 9;       // uint32 new owner player, uint64 planet: site and owner only (GA-25)
constexpr std::uint8_t op_planet_departure = 10; // uint32 old owner player, uint64 planet: that owner's forces leave
constexpr std::uint8_t op_change_owner = 17;     // uint32 new owner player, uint64 object (WST-40 CHANGE_OWNER)
constexpr std::uint8_t op_story_removal = 18; // uint32 player, uint64 planet (0: DESTROY_OBJECT, else SABOTAGE_STRUCTURE), uint64 object
constexpr std::uint8_t op_links = 19; // uint32 player, uint64 the reward's sequence, uint32 count: the orbit links and constructions it raised (WST-31/33)
constexpr std::uint8_t op_notices = 20; // uint32 player, uint64 the reward's sequence, uint32 count: the entries before this one whose notices are the reward's (WST-20)
// Every number is a case label of Rewards::replay's one switch, so using a number twice does not compile.
constexpr std::uint8_t op_buildable_switch = 11; // uint32 player, uint64 type, uint8 disabled (WST-40)
constexpr std::uint8_t op_tutorial_player = 21; // uint32 player (WST-146 TUTORIAL_PLAYER)

template<class T> core::Result<T> failure(std::string message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = "story rewards: " + std::move(message); return core::Result<T>::failure(std::move(d));
}
// Why a write is declined, word for word as the note tells it.
template<class T> core::Result<T> no_write(std::string reason) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = std::move(reason); return core::Result<T>::failure(std::move(d));
}
core::Result<Outcome> declined(std::string note) { return core::Result<Outcome>::success(Outcome{false, std::move(note)}); }
core::Result<Outcome> applied() { return core::Result<Outcome>::success(Outcome{true, {}}); }

std::string upper(std::string_view text) { return core::to_upper(text); }
std::string_view trimmed(std::string_view text) { return core::trim_view(text); }
// WST-40/41/42: the counts, levels and flags of the rewards are the whole number their text starts with, 0 without one.
std::int64_t integer(std::string_view text) { return data::retail::integer_constant(text); }
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, unsigned size) {
    for (unsigned i = 0; i < size; ++i) { bytes.push_back(static_cast<std::uint8_t>(value)); value >>= 8U; }
}
struct Cursor {
    std::span<const std::uint8_t> bytes;
    std::size_t at{};
    bool read(std::uint64_t& value, unsigned size) {
        if (size > bytes.size() - at) return false;
        value = 0;
        for (unsigned i = 0; i < size; ++i) value |= static_cast<std::uint64_t>(bytes[at++]) << (i * 8U);
        return true;
    }
    [[nodiscard]] bool done() const noexcept { return at == bytes.size(); }
};

// #13530: a level that a script sets, not a reward of the story.
bool of_script(const st::Triggered& record) { return record.subplot.empty() && record.event.starts_with(script_effect_event); }
std::int64_t held_level(const std::int64_t level, const gc::GalacticPlayerEconomy& account) {
    return std::clamp(level, std::int64_t{0}, std::max(account.maximum_tech, std::int64_t{0}));
}

// Operation 0 reveals (WGUI-130), 1 restricts (WST-52), 2 enables or disables invasion; the rest of the access row is kept.
core::Result<bool> apply_planet_access(gc::GalacticSession& world, gc::PlanetId planet, unsigned operation, bool flag) {
    if (operation == 0) return world.reveal_planet(planet, flag);
    if (operation == 2) return world.set_planet_invasion(planet, flag);
    const auto snapshot = world.snapshot();
    const auto* state = snapshot->planet_access();
    if (!state) return failure<bool>("the galaxy has no planet access owner");
    const auto row = std::find_if(state->planets.begin(), state->planets.end(), [&](const auto& r) { return r.planet == planet; });
    if (row == state->planets.end()) return failure<bool>("the galaxy has no planet access row for that planet");
    return world.set_planet_access(planet, flag, row->local_revealed);
}

// WST-43/57: the player of a story invasion order: the local one, or 0, who owns no fleet, when there is none or the session
// has no owner for the invasion queue.
gc::PlayerId ordering_player(const gc::GalacticSession& world, const std::optional<gc::PlayerId> local_player) {
    return world.native_invasion_available() ? local_player.value_or(0) : 0;
}

// The first token of one reward parameter slot (WST-05), or empty.
std::string_view token(const st::Triggered& record, std::size_t slot) {
    return record.reward_params[slot].empty() ? std::string_view{} : trimmed(record.reward_params[slot].front());
}

// Journaled before it runs, so rewards the notices set off are recorded after it.
core::Result<void> story_removal(gc::GalacticSession& world, const gc::PlayerId player, const gc::PlanetId planet,
    const sim::EntityId object, const sim::PartitionExecutor& executor) {
    std::vector<std::uint8_t> bytes{op_story_removal};
    put(bytes, player, 4); put(bytes, planet, 8); put(bytes, object, 8);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return recorded;
    return planet ? world.sabotage_script_structure(planet, object) : world.destroy_script_object(object, executor);
}

core::Result<void> journal_capture(gc::GalacticSession&, gc::PoliticalControlEffect&);

struct Rewards {
    CampaignSetupPlan plan;
    std::map<std::string, gc::TypeId> types;    // upper-case original name -> runtime type (every registered original)
    std::map<std::string, gc::PlanetId> planets; // upper-case planet name -> its first instance (lowest id)
    std::string good_side;                       // GameConstants Good_Side_Name (WST-64)
    std::vector<std::string> black_market_items; // registered item names in registration order (WGEP-138)
    std::shared_ptr<const StartingForceInputs> force; // rebuilt from the live authoring on first use
    std::shared_ptr<GameSession::AiControlSwitch> ai_control; // filled when a native AI is installed (#6917)

    GameSession::RewardConquestHandler conquest;
    std::function<void(std::uint64_t)> end_group;
    struct HeldTransfer {
        std::uint64_t frontier, site_sequence;
        gc::GalacticSession::ScriptConquest transfer;
    };
    std::vector<HeldTransfer> transfers{}; // replay only, until the corresponding script service

    void note_script_credit(const gc::GalacticSession& world, gc::PlayerId player) {
        // Both journal orders write awards in transfer order. Retain the
        // paid view before a later call can touch the account or another site.
        for (auto& row : transfers) {
            auto& pending = row.transfer;
            if (!pending.effect.first_capture || pending.balance) continue;
            if (row.frontier == world.completed_tick() && pending.effect.new_owner == player)
                for (const auto& account : world.snapshot()->player_economy()->players)
                    if (account.player == player) {
                        pending.balance = account.credits;
                        if (pending.at_count) pending.at_balance = world.snapshot();
                    }
            return;
        }
    }

    core::Result<void> deliver(const gc::GalacticSession& world, std::optional<gc::NativeAuthor> service,
            const gc::GalacticSession::ScriptConquestHandler& tell) {
        auto next = transfers.begin();
        for (; next != transfers.end(); ++next) {
            const auto author = world.native_author(next->site_sequence);
            if (service && (next->frontier != world.completed_tick() || author != *service)) break;
            // The next step's resident scripts share this step's final frontier.
            if (!service && author.writer == gc::NativeWriter::resident && next->frontier > world.repeated_frontier()) break;
            if (next->transfer.effect.first_capture && !next->transfer.balance)
                return failure<void>("recorded script capture is missing its credit");
            if (auto told = tell(next->transfer, true); !told) return told;
        }
        transfers.erase(transfers.begin(), next);
        return core::Result<void>::success();
    }

    core::Result<void> keep_conquests(gc::GalacticSession& world, std::uint64_t sequence, std::size_t first,
            bool claim) const {
        if (!sequence) return core::Result<void>::success();
        const auto snapshot = world.snapshot();
        for (auto effect : snapshot->control_effects().subspan(first)) {
            if (!effect.owner_changed) continue;
            if (claim) world.record_story_capture(effect);
            // Group the credit with its reward before the notices marker. The
            // live account itself changes only after the count.
            if (effect.first_capture && !world.repeats_recording())
                if (auto saved = journal_capture(world, effect); !saved) return saved;
            conquest(sequence, effect);
        }
        return core::Result<void>::success();
    }

    [[nodiscard]] std::optional<gc::TypeId> type(std::string_view name) const {
        const auto at = types.find(upper(trimmed(name)));
        return at == types.end() ? std::nullopt : std::optional(at->second);
    }
    [[nodiscard]] const std::string* faction(gc::PlayerId player) const {
        for (const auto& row : plan.player_bindings()) if (row.player.player_id == player) return &row.faction;
        return nullptr;
    }
    [[nodiscard]] std::optional<gc::PlayerId> player_of(std::string_view faction_name) const {
        for (const auto& row : plan.player_bindings())
            if (row.active && upper(row.faction) == upper(trimmed(faction_name))) return row.player.player_id;
        return std::nullopt;
    }
    core::Result<void> ensure_force(const gc::GalacticSnapshot& snapshot) {
        if (force) return core::Result<void>::success();
        auto rebuilt = rebuild_starting_force_inputs(snapshot, plan);
        if (!rebuilt) return core::Result<void>::failure(rebuilt.error());
        force = std::move(rebuilt).value();
        return core::Result<void>::success();
    }

    core::Result<Outcome> apply(gc::GalacticSession&, const st::Triggered&, const sim::PartitionExecutor&);
    core::Result<Outcome> run(gc::GalacticSession&, const st::Triggered&, const sim::PartitionExecutor&);
    core::Result<void> replay(gc::GalacticSession&, const gc::NativeEffect&, const sim::PartitionExecutor&);
    // #13477: the player whose account a script's technology call writes; none when run() declines it.
    std::optional<gc::PlayerId> script_technology(const gc::GalacticSession&, const gc::GalacticSession::ScriptTechnologyCall&) const;

private:
    core::Result<Outcome> spawn(gc::GalacticSession&, const st::Triggered&, const sim::PartitionExecutor&);
    core::Result<Outcome> buildable(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> lock(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> script_tech(gc::GalacticSession&, const st::Triggered&, bool unlock);
    core::Result<Outcome> buildable_switch(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> tech(gc::GalacticSession&, const st::Triggered&, bool maximum_only);
    // The write of a level reward or of a script's type lock, or why it is declined.
    core::Result<gc::GalacticSession::TechnologyWrite> level_write(const gc::GalacticSession&, const st::Triggered&, bool maximum_only) const;
    core::Result<gc::GalacticSession::ProductionLockWrite> script_lock_write(const st::Triggered&, bool unlock) const;
    core::Result<Outcome> credits(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> tutorial_player(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> switch_control(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> planet_faction(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> black_market(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> corruption(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> planet_access(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> reveal_all(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> enable_invasion(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> remove_unit(gc::GalacticSession&, const st::Triggered&, const sim::PartitionExecutor&);
    core::Result<Outcome> sabotage_structure(gc::GalacticSession&, const st::Triggered&, const sim::PartitionExecutor&);
    core::Result<Outcome> change_owner(gc::GalacticSession&, const st::Triggered&);
    core::Result<bool> take_planet(gc::GalacticSession&, gc::PlanetId, gc::PlayerId);
    core::Result<Outcome> invade(gc::GalacticSession&, const st::Triggered&);
    core::Result<Outcome> move_fleets(gc::GalacticSession&, const st::Triggered&);
    core::Result<std::optional<gc::PlanetId>> destination(const gc::GalacticSnapshot&, gc::PlayerId,
        std::optional<gc::PlanetId> named, std::string& reason) const;
    core::Result<bool> spawn_one(gc::GalacticSession&, gc::PlayerId, gc::PlanetId, gc::TypeId, const sim::PartitionExecutor&);
};

// WST-20/31: the story hears the notices and orbit links a reward raises as that reward's own. The journal says which ones they
// are: a replay repeats the world effects of a step's rewards together, before the story reaches the first of them. A script's
// tech call comes this way too, without a trigger: its notices are nobody's.
core::Result<Outcome> Rewards::apply(gc::GalacticSession& world, const st::Triggered& record, const sim::PartitionExecutor& executor) {
    const auto before = world.waiting_orbit_links();
    const auto notices = world.noted_story_notices();
    const auto effects = world.native_effects().size();
    const auto controls = world.snapshot()->control_effects().size();
    auto outcome = run(world, record, executor);
    if (!outcome) return outcome;
    if (record.reward_type == "PLANET_FACTION" || record.reward_type == "CHANGE_OWNER")
        if (auto kept = keep_conquests(world, record.sequence, controls, true); !kept)
            return core::Result<Outcome>::failure(kept.error());
    if (record.sequence && world.noted_story_notices() != notices && world.native_effects().size() != effects) {
        std::vector<std::uint8_t> bytes{op_notices};
        put(bytes, record.owner, 4); put(bytes, record.sequence, 8); put(bytes, world.native_effects().size() - effects, 4);
        if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
            return core::Result<Outcome>::failure(recorded.error());
    }
    const auto after = world.waiting_orbit_links();
    if (after <= before) return outcome;
    const auto raised = after - before;
    std::vector<std::uint8_t> bytes{op_links};
    put(bytes, record.owner, 4); put(bytes, record.sequence, 8); put(bytes, raised, 4);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    if (auto kept = world.keep_reward_links(record.sequence, raised); !kept) return core::Result<Outcome>::failure(kept.error());
    return outcome;
}
core::Result<Outcome> Rewards::run(gc::GalacticSession& world, const st::Triggered& record, const sim::PartitionExecutor& executor) {
    const std::string_view kind = record.reward_type;
    if (kind == "SPAWN_HERO" || kind == "UNIQUE_UNIT") return spawn(world, record, executor);
    if (kind == "BUILDABLE_UNIT") return buildable(world, record);
    if (kind == "LOCK_UNIT") return lock(world, record);
    if (kind == "LOCK_TECH" || kind == "UNLOCK_TECH") return script_tech(world, record, kind == "UNLOCK_TECH");
    if (kind == "DISABLE_BUILDABLE" || kind == "ENABLE_BUILDABLE") return buildable_switch(world, record);
    if (kind == "SET_TECH_LEVEL") return tech(world, record, false);
    if (kind == "SET_MAX_TECH_LEVEL") return tech(world, record, true);
    if (kind == "CREDITS") return credits(world, record);
    if (kind == "TUTORIAL_PLAYER") return tutorial_player(world, record);
    if (kind == "SWITCH_CONTROL") return switch_control(world, record);
    if (kind == "RESTRICT_CORRUPTION" || kind == "RESTRICT_BLACK_MARKET" || kind == "REMOVE_CORRUPTION" || kind == "ENABLE_GALACTIC_CORRUPTION_HOLOGRAM")
        return corruption(world, record);
    if (kind == "PLANET_FACTION") return planet_faction(world, record);
    if (kind == "REVEAL_PLANET" || kind == "SET_PLANET_RESTRICTED") return planet_access(world, record);
    if (kind == "REVEAL_ALL_PLANETS") return reveal_all(world, record);
    if (kind == "ENABLE_INVASION") return enable_invasion(world, record);
    if (kind == "GIVE_BLACK_MARKET") return black_market(world, record);
    if (kind == "REMOVE_UNIT" || kind == "DESTROY_OBJECT") return remove_unit(world, record, executor);
    if (kind == "SABOTAGE_STRUCTURE") return sabotage_structure(world, record, executor);
    if (kind == "CHANGE_OWNER") return change_owner(world, record);
    if (kind == "INVADE_PLANET") return invade(world, record);
    if (kind == "MOVE_FLEET") return move_fleets(world, record);
    return declined("this reward type has no live owner yet");
}

// WST-40 placement: the named planet's first instance; when the galaxy has no such planet, the first planet the
// owner holds (ascending id: the enumeration order is unverified, WST-U15, interim). The anchor then gives way to the
// nearest planet the owner keeps: its current and its target owner (the anchor itself when kept). When another player occupies
// that orbit (WGM-C01: the station's owner, whatever fleets are there; without a station the first fleet), the unit goes to the
// kept planet nearest to the anchor that nobody else occupies; without one it stays. Nearest = squared distance, then the
// planet created last (WGM-211/212).
core::Result<std::optional<gc::PlanetId>> Rewards::destination(const gc::GalacticSnapshot& snapshot, gc::PlayerId owner,
    std::optional<gc::PlanetId> named, std::string& reason) const {
    using Result = core::Result<std::optional<gc::PlanetId>>;
    const auto planets_now = snapshot.planets();
    const auto* control = snapshot.control();
    const auto held = [&](const gc::Planet& planet) { return planet.owner == owner; };
    const auto kept = [&](const gc::Planet& planet) {
        return held(planet) && (!control || std::none_of(control->state.begin(), control->state.end(),
            [&](const auto& row) { return row.planet == planet.id && row.target_player != owner; }));
    };
    const auto find = [&](gc::PlanetId id) {
        return std::find_if(planets_now.begin(), planets_now.end(), [&](const auto& row) { return row.id == id; });
    };
    auto anchor = named ? find(*named) : planets_now.end();
    if (anchor == planets_now.end()) anchor = std::find_if(planets_now.begin(), planets_now.end(), held);
    if (anchor == planets_now.end()) { reason = "the owner holds no planet (WST-40)"; return Result::success(std::nullopt); }
    const auto nearest = [&](const gc::Planet& from, const auto& allowed) -> core::Result<const gc::Planet*> {
        const gc::Planet* best = nullptr; Fixed best_distance;
        for (auto at = planets_now.rbegin(); at != planets_now.rend(); ++at) {
            const auto& planet = *at;
            if (!allowed(planet)) continue;
            const auto x = sim::math::subtract(planet.position.x, from.position.x);
            const auto y = sim::math::subtract(planet.position.y, from.position.y);
            const auto z = sim::math::subtract(planet.position.z, from.position.z);
            if (!x || !y || !z) return failure<const gc::Planet*>("planet distance overflows");
            const sim::math::Vec3 delta{x.value(), y.value(), z.value()};
            const auto distance = sim::math::dot(delta, delta);
            if (!distance) return core::Result<const gc::Planet*>::failure(distance.error());
            if (!best || distance.value() < best_distance) { best = &planet; best_distance = distance.value(); }
        }
        return core::Result<const gc::Planet*>::success(best);
    };
    const gc::Planet* site = &*anchor;
    if (!kept(*site)) {
        auto owned = nearest(*anchor, kept);
        if (!owned) return Result::failure(owned.error());
        site = owned.value();
    }
    if (!site) { reason = "the owner holds no planet (WST-40)"; return Result::success(std::nullopt); }
    const auto free_orbit = [&](gc::PlanetId id) -> core::Result<bool> {
        const auto occupant = gc::orbital_occupation(control, id, snapshot.fleets(), snapshot.movement(), snapshot.actor_records());
        if (!occupant) return core::Result<bool>::failure(occupant.error());
        return core::Result<bool>::success(!occupant.value() || occupant.value() == owner);
    };
    const auto stays = free_orbit(site->id);
    if (!stays) return Result::failure(stays.error());
    if (!stays.value()) {
        std::set<gc::PlanetId> safe;
        for (const auto& planet : planets_now) {
            if (!kept(planet)) continue;
            const auto open = free_orbit(planet.id);
            if (!open) return Result::failure(open.error());
            if (open.value()) safe.insert(planet.id);
        }
        const auto moved = nearest(*anchor, [&](const gc::Planet& planet) { return safe.contains(planet.id); });
        if (!moved) return Result::failure(moved.error());
        if (moved.value()) site = moved.value();
    }
    return Result::success(std::optional(site->id));
}

core::Result<bool> Rewards::spawn_one(gc::GalacticSession& world, gc::PlayerId player, gc::PlanetId planet, gc::TypeId type,
    const sim::PartitionExecutor& executor) {
    std::vector<std::uint8_t> bytes{op_spawn};
    put(bytes, player, 4); put(bytes, planet, 8); put(bytes, type, 8);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<bool>::failure(recorded.error());
    const gc::GalacticSession::NativeProductionRequest request{player, planet, type, {}};
    // The new unit's link, and its construction after it (WST-33), stay with the reward, in a replay too.
    const gc::GalacticSession::OrbitLinkHold hold(world);
    const auto placement = stock_native_force_builder(force, request);
    auto placed = world.place_due_hero(request, [&](const gc::GalacticSnapshot& view, const sim::EntityId first_free) {
        auto made = placement(view, first_free);
        if (made) made.value().announce_construction = true;
        return made;
    }, executor);
    if (!placed) return core::Result<bool>::failure(placed.error());
    return core::Result<bool>::success(placed.value().primary != 0);
}

// WST-40: after a unit reward the first fleet in the planet's orbit list that fights in space, whoever owns it, leaves the
// orbit and links again without a named slot: it moves to the end of the list, takes the open slot of WGM-35 and can start a space
// battle. The reward's owner is that battle's invader, also when the relinked fleet is an enemy's (debug build). Rewards run after
// the step's conflict tail, so the next step starts the battle (#11377). The recheck journals itself after the spawns, so a replay
// repeats it.
core::Result<void> relink_first_combat_fleet(gc::GalacticSession& world, const gc::PlayerId owner, const gc::PlanetId planet,
    const sim::PartitionExecutor& executor) {
    const auto snapshot = world.snapshot();
    std::vector<const gc::Fleet*> orbit;
    for (const auto& fleet : snapshot->fleets()) if (fleet.orbit == planet && !fleet.motion.transit) orbit.push_back(&fleet);
    std::sort(orbit.begin(), orbit.end(), [](const auto* a, const auto* b) {
        return std::pair(a->motion.orbit_entry, a->id) < std::pair(b->motion.orbit_entry, b->id); });
    for (const auto* fleet : orbit) {
        const auto skips = snapshot->fleet_combat_skip(fleet->id);
        if (!skips) return core::Result<void>::failure(skips.error());
        if (!skips.value()) return world.recheck_native_orbit_for_next_step(owner, fleet->id, executor);
    }
    return core::Result<void>::success();
}

core::Result<void> credit(gc::GalacticSession& world, gc::PlayerId player, Fixed amount) {
    auto one = Fixed::from_integer(1);
    if (!one) return core::Result<void>::failure(one.error());
    auto added = world.add_credits(player, amount, one.value());
    return added ? core::Result<void>::success() : core::Result<void>::failure(added.error());
}

core::Result<void> journal_credit(gc::GalacticSession& world, gc::PlayerId player, Fixed value) {
    std::vector<std::uint8_t> bytes{op_credits};
    put(bytes, player, 4); put(bytes, static_cast<std::uint64_t>(value.raw()), 8);
    return world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes));
}

core::Result<void> record_credit(gc::GalacticSession& world, gc::PlayerId player, Fixed value) {
    if (auto saved = journal_credit(world, player, value); !saved) return saved;
    return credit(world, player, value);
}

// WST-40: SPAWN_HERO and UNIQUE_UNIT run the same code (1 type, 2 planet, 3 count, default 1).
core::Result<Outcome> Rewards::spawn(gc::GalacticSession& world, const st::Triggered& record, const sim::PartitionExecutor& executor) {
    if (token(record, 0).empty()) return declined("names no unit type (WST-40)");
    const auto unit = type(token(record, 0));
    if (!unit) return declined("unit type " + std::string(token(record, 0)) + " is not a registered original type");
    // The event gives up when it names no planet and was triggered without an object; plot triggers carry none.
    if (token(record, 1).empty()) return declined("names no planet and was triggered without an object (WST-40)");
    // A count of 0 or less creates nothing and still relinks the orbit below. The upper bound is ours: it keeps one reward finite.
    const std::int64_t count = token(record, 2).empty() ? 1 : integer(token(record, 2));
    if (count > 1024) return declined("count " + std::string(token(record, 2)) + " is past our bound of 1024 units for one reward");
    auto snapshot = world.snapshot();
    if (auto ready = ensure_force(*snapshot); !ready) return core::Result<Outcome>::failure(ready.error());
    if (std::none_of(force->bindings.begin(), force->bindings.end(), [&](const auto& row) { return row.id == *unit; }))
        return declined("unit type " + std::string(token(record, 0)) + " is not part of the live creation inputs");
    std::optional<gc::PlanetId> named;
    if (const auto at = planets.find(upper(token(record, 1))); at != planets.end()) named = at->second;
    std::string reason;
    auto site = destination(*snapshot, record.owner, named, reason);
    if (!site) return core::Result<Outcome>::failure(site.error());
    if (!site.value()) return declined(reason);
    bool produced = true;
    for (std::int64_t i = 0; produced && i < count; ++i) {
        auto placed = spawn_one(world, record.owner, *site.value(), *unit, executor);
        if (!placed) return core::Result<Outcome>::failure(placed.error());
        produced = placed.value();
    }
    // Once per reward, after all its units, also when the creation returned nothing.
    if (auto relinked = relink_first_combat_fleet(world, record.owner, *site.value(), executor); !relinked) return core::Result<Outcome>::failure(relinked.error());
    return produced ? applied() : declined("the placement produced no unit (WGM-132)");
}

// WST-40: REMOVE_UNIT (1 type, 2 any text: every one) removes the first live object whose original type matches (lowest
// identity first), or every one with parameter 2 set, with everything it carries; a carrier left holding nothing goes too
// (WST-119). The removals are scripted despawns (journaled, no battle death). Cancelling a scheduled respawn of the type is
// not wired yet: with no live object the reward is declined by name. DESTROY_OBJECT (1 type) takes the first one only and
// kills it (destroy_script_object): losses, hero respawn and the death notices run.
core::Result<Outcome> Rewards::remove_unit(gc::GalacticSession& world, const st::Triggered& record,
    const sim::PartitionExecutor& executor) {
    const auto removed = token(record, 0).empty() ? std::nullopt : type(token(record, 0));
    if (!removed) return declined("names no registered original type (WST-40)");
    const bool every = record.reward_type == "REMOVE_UNIT" && !token(record, 1).empty();
    std::vector<sim::EntityId> matches;
    for (const auto& actor : world.snapshot()->actor_records())
        if (!actor.dead && !actor.delete_pending && actor.original_type == *removed) matches.push_back(actor.id);
    std::sort(matches.begin(), matches.end());
    if (matches.empty())
        return declined(record.reward_type == "REMOVE_UNIT"
            ? "no live object of that type; cancelling its scheduled respawn is not wired yet (WST-40)"
            : "no live object of that type (WST-40)");
    if (!every) matches.erase(matches.begin() + 1, matches.end()); // not resize: gcc 14 reports a false array-bounds on it
    const auto live = [&](const gc::GalacticSnapshot& snapshot, sim::EntityId id) -> const gc::CensusObject* {
        for (const auto& actor : snapshot.actor_records()) if (actor.id == id && !actor.dead && !actor.delete_pending) return &actor;
        return nullptr;
    };
    for (const auto id : matches) {
        auto snapshot = world.snapshot();
        const auto* object = live(*snapshot, id);
        if (!object) continue; // already gone with an earlier match's carrier
        auto container = object->container;
        if (record.reward_type == "DESTROY_OBJECT") {
            if (auto killed = story_removal(world, record.owner, {}, id, executor); !killed)
                return core::Result<Outcome>::failure(killed.error());
        } else if (auto gone = world.despawn_script_object(id); !gone) return core::Result<Outcome>::failure(gone.error());
        while (container) { // WST-119: a transport or team left empty goes too; fleets and planets keep their own rules
            snapshot = world.snapshot();
            const auto fleets = snapshot->fleets();
            const auto planets_now = snapshot->planets();
            if (std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == container; })
                || std::any_of(planets_now.begin(), planets_now.end(), [&](const auto& planet) { return planet.id == container; })) break;
            const auto* carrier = live(*snapshot, container);
            if (!carrier) break;
            const auto actors = snapshot->actor_records();
            if (std::any_of(actors.begin(), actors.end(), [&](const auto& actor) {
                    return actor.container == container && actor.id != container && !actor.dead && !actor.delete_pending; })) break;
            const auto next = carrier->container;
            if (auto gone = world.despawn_script_object(container); !gone) return core::Result<Outcome>::failure(gone.error());
            container = next;
        }
    }
    return applied();
}

// WST-42: SABOTAGE_STRUCTURE (1 planet, 2 structure type; both required) sabotages the first such ground special
// structure on the planet, as the original searches only that list.
core::Result<Outcome> Rewards::sabotage_structure(gc::GalacticSession& world, const st::Triggered& record,
    const sim::PartitionExecutor& executor) {
    const auto planet = planets.find(upper(token(record, 0)));
    if (planet == planets.end()) return declined("names no planet in the galaxy (WST-42)");
    const auto structure = token(record, 1).empty() ? std::nullopt : type(token(record, 1));
    if (!structure) return declined("names no registered structure type (WST-42)");
    sim::EntityId match{};
    const auto snapshot = world.snapshot();
    if (const auto& production = snapshot->production())
        for (const auto& row : production->planets) {
            if (row.planet != planet->second) continue;
            for (const auto& object : row.objects)
                if (!match && object.kind == gc::ProductionKind::structure && object.domain == gc::ProductionDomain::ground
                    && object.type == *structure) match = object.id;
        }
    if (!match) return declined("the planet holds no such structure (WST-42)");
    if (auto done = story_removal(world, record.owner, planet->second, match, executor); !done)
        return core::Result<Outcome>::failure(done.error());
    return applied();
}

// WST-64: the unlock type of parameter 1, then the lock type of parameter 2 (an empty or unresolved one skips its
// half), then the faction post-check, which runs even when both are absent.
core::Result<Outcome> Rewards::buildable(gc::GalacticSession& world, const st::Triggered& record) {
    gc::GalacticSession::ProductionLockWrite write;
    write.player = record.owner;
    if (const auto unlock = token(record, 0).empty() ? std::nullopt : type(token(record, 0))) write.unlock = *unlock;
    if (const auto lock_type = token(record, 1).empty() ? std::nullopt : type(token(record, 1))) write.lock = *lock_type;
    const auto* faction_name = faction(record.owner);
    write.slicer_check = faction_name && !good_side.empty() && upper(*faction_name) == upper(good_side);
    auto written = world.apply_production_lock(write);
    if (!written) return core::Result<Outcome>::failure(written.error());
    return applied();
}

core::Result<Outcome> Rewards::lock(gc::GalacticSession& world, const st::Triggered& record) {
    const auto locked = token(record, 0).empty() ? std::nullopt : type(token(record, 0));
    if (!locked) return declined("names no registered original type (WST-40)");
    auto written = world.apply_production_lock({record.owner, 0, *locked, false});
    if (!written) return core::Result<Outcome>::failure(written.error());
    return applied();
}

// A script's Lock_Tech / Unlock_Tech (WST-126): no story reward and no post-check.
core::Result<gc::GalacticSession::ProductionLockWrite> Rewards::script_lock_write(const st::Triggered& record, bool unlock) const {
    const auto named = token(record, 0).empty() ? std::nullopt : type(token(record, 0));
    if (!named) return no_write<gc::GalacticSession::ProductionLockWrite>("names no registered original type");
    return core::Result<gc::GalacticSession::ProductionLockWrite>::success(gc::GalacticSession::script_tech_write(record.owner, *named, unlock));
}
core::Result<Outcome> Rewards::script_tech(gc::GalacticSession& world, const st::Triggered& record, bool unlock) {
    const auto write = script_lock_write(record, unlock);
    if (!write) return declined(write.error().message);
    auto written = world.apply_production_lock(write.value());
    if (!written) return core::Result<Outcome>::failure(written.error());
    return applied();
}
std::optional<gc::PlayerId> Rewards::script_technology(const gc::GalacticSession& world, const gc::GalacticSession::ScriptTechnologyCall& call) const {
    st::Triggered record; record.event = std::string(script_effect_event) + std::string(call.call);
    record.reward_type = std::string(call.call); record.owner = call.player;
    record.reward_params[0] = {std::string(call.name)}; record.reward_params[1] = {std::string(call.level)};
    if (record.reward_type == "SET_TECH_LEVEL") {
        const auto write = level_write(world, record, false);
        return write && world.check_technology(write.value()) ? std::optional(write.value().player) : std::nullopt;
    }
    const auto write = script_lock_write(record, record.reward_type == "UNLOCK_TECH");
    return write && world.check_production_lock(write.value()) ? std::optional(write.value().player) : std::nullopt;
}

// WST-40: DISABLE_BUILDABLE and ENABLE_BUILDABLE (1 type) put the type on the plot owner's disabled list or take it off; it is
// not the build lock. Nothing already queued changes.
core::Result<Outcome> Rewards::buildable_switch(gc::GalacticSession& world, const st::Triggered& record) {
    const auto named = token(record, 0).empty() ? std::nullopt : type(token(record, 0));
    if (!named) return declined("names no registered original type (WST-40)");
    const bool disable = record.reward_type == "DISABLE_BUILDABLE";
    auto written = world.set_production_disabled(record.owner, *named, disable);
    if (!written) return core::Result<Outcome>::failure(written.error());
    std::vector<std::uint8_t> bytes{op_buildable_switch};
    put(bytes, record.owner, 4); put(bytes, *named, 8); put(bytes, disable ? 1U : 0U, 1);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    return applied();
}

// WST-41: SET_TECH_LEVEL (1 faction, 2 level) raises the maximum when needed, then sets the level;
// SET_MAX_TECH_LEVEL sets the maximum alone. Both parameters are required. LSA-48: SET_TECH_LEVEL reads its level as an
// integer field (a fraction is cut, text is 0) and holds a negative one at 0. #13530: a script's Set_Tech_Level does not raise the
// maximum. Its level is held there before it is written, so its journal entry is that of a reward with this level.
core::Result<gc::GalacticSession::TechnologyWrite> Rewards::level_write(const gc::GalacticSession& world, const st::Triggered& record, bool maximum_only) const {
    using Write = gc::GalacticSession::TechnologyWrite;
    if (token(record, 0).empty() || token(record, 1).empty()) return no_write<Write>("needs a faction and a level (WST-41)");
    const auto player = player_of(token(record, 0));
    if (!player) return no_write<Write>("no active player of faction " + std::string(token(record, 0)));
    auto level = integer(token(record, 1));
    if (!maximum_only) level = std::max<std::int64_t>(level, 0); // LSA-48: SET_TECH_LEVEL holds a negative level at 0
    if (level < 0) return no_write<Write>("level " + std::string(token(record, 1)) + " is not a non-negative number");
    const bool script = !maximum_only && of_script(record);
    const auto supported = gc::supported_tech_level(world.setup());
    if (!script && level > supported) return no_write<Write>("level " + std::to_string(level) + " is past the highest supported tech level "
        + std::to_string(supported));
    const auto snapshot = world.snapshot();
    const gc::GalacticPlayerEconomy* account = nullptr;
    if (const auto& economy = snapshot->player_economy())
        for (const auto& row : economy->players) if (row.player == *player) account = &row;
    if (!account) return no_write<Write>("the faction has no technology account");
    if (maximum_only && level < account->current_tech) return no_write<Write>("a maximum below the current level " + std::to_string(account->current_tech) + " is refused");
    Write write;
    write.player = *player; write.target = script ? held_level(level, *account) : level;
    write.process_unlocks = !maximum_only; write.request_sound = !maximum_only;
    write.maximum = maximum_only ? gc::GalacticSession::TechnologyMaximum::set_only : gc::GalacticSession::TechnologyMaximum::raise_to_target;
    return core::Result<Write>::success(write);
}
core::Result<Outcome> Rewards::tech(gc::GalacticSession& world, const st::Triggered& record, bool maximum_only) {
    const auto write = level_write(world, record, maximum_only);
    if (!write) return declined(write.error().message);
    auto written = world.set_technology(write.value());
    if (!written) return core::Result<Outcome>::failure(written.error());
    return applied();
}

// WST-146: TUTORIAL_PLAYER (1 faction) makes that faction's player the tutorial player; no faction, an unknown one and one
// without a player do nothing.
core::Result<Outcome> Rewards::tutorial_player(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty()) return declined("needs a faction (WST-146)");
    const auto player = player_of(token(record, 0));
    if (!player) return declined("no active player of faction " + std::string(token(record, 0)));
    std::vector<std::uint8_t> bytes{op_tutorial_player};
    put(bytes, *player, 4);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    if (auto set = world.set_tutorial_player(*player); !set) return core::Result<Outcome>::failure(set.error());
    return applied();
}

core::Result<Outcome> Rewards::credits(gc::GalacticSession& world, const st::Triggered& record) {
    // WST-41: the decimal number the text starts with. Without one the original adds 0; ours says so instead.
    const auto amount = data::retail::leading_number(token(record, 0));
    if (!amount) return declined("amount " + std::string(token(record, 0)) + " is not a number in range");
    const auto value = amount->value;
    if (auto added = record_credit(world, record.owner, value); !added) return core::Result<Outcome>::failure(added.error());
    return applied();
}

// WGEP-139: GIVE_BLACK_MARKET (1 item name) adds the first registered item of that name to the owning player's unlock
// list, deduplicated. It is neither a purchase nor a production grant: no debit, no despawn, no purchase feedback. An
// unregistered name or a galaxy without the item's owner declines; the request is journaled only once it applied.
core::Result<Outcome> Rewards::black_market(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty()) return declined("names no item (WGEP-139)");
    const auto wanted = upper(token(record, 0));
    const auto at = std::find_if(black_market_items.begin(), black_market_items.end(), [&](const auto& name) { return upper(name) == wanted; });
    if (at == black_market_items.end()) return declined("item " + std::string(token(record, 0)) + " is not a registered black-market item");
    const auto item = static_cast<std::uint32_t>(at - black_market_items.begin()) + 1U;
    auto granted = world.grant_black_market_item(record.owner, item);
    if (!granted) return core::Result<Outcome>::failure(granted.error());
    if (!granted.value()) return declined("the galaxy cannot take the item now: unknown player or item, or a native barrier is open (WGEP-139)");
    std::vector<std::uint8_t> bytes{op_black_market};
    put(bytes, record.owner, 4); put(bytes, item, 4);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    return applied();
}

// WGCH-200/201/203, WGEP-139: every one of these rewards resolves the first object of the authored planet type.
core::Result<Outcome> Rewards::corruption(gc::GalacticSession& world, const st::Triggered& record) {
    const auto at = planets.find(upper(token(record, 0)));
    if (at == planets.end()) return declined("corruption reward needs a planet in this galaxy");
    core::Result<bool> changed = core::Result<bool>::success(false);
    if (record.reward_type == "REMOVE_CORRUPTION") {
        auto seconds = Fixed::from_decimal(token(record, 1).empty() ? std::string_view{"10"} : token(record, 1));
        if (!seconds || seconds.value() < Fixed{}) return declined("corruption removal duration is not a nonnegative number");
        changed = world.begin_corruption(at->second, gc::corruption_fixture::Type::none, seconds.value());
    } else {
        const bool flag = token(record, 1).empty() || integer(token(record, 1)) != 0;
        changed = world.set_corruption_flag(at->second, record.reward_type == "RESTRICT_CORRUPTION"
            ? gc::CorruptionPlanetFlag::restricted : record.reward_type == "RESTRICT_BLACK_MARKET"
            ? gc::CorruptionPlanetFlag::black_market_restricted : gc::CorruptionPlanetFlag::hologram, flag);
    }
    if (!changed) return core::Result<Outcome>::failure(changed.error());
    return changed.value() ? applied() : declined("corruption reward has no admissible planet state");
}

// WST-42, WGUI-130: REVEAL_PLANET (1 planet, 2 flag; both required) sets or clears the local player's discovery of the planet.
// SET_PLANET_RESTRICTED (1 planet, 2 on/off; both required) sets its access restriction (WST-52), which stays until the
// reward runs again; its third parameter (restrict all abilities) is not applied yet and is noted.
core::Result<Outcome> Rewards::planet_access(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty() || token(record, 1).empty()) return declined("needs a planet and a flag (WST-42)");
    const auto at = planets.find(upper(token(record, 0)));
    if (at == planets.end()) return declined("planet " + std::string(token(record, 0)) + " is not in the galaxy");
    const bool flag = integer(token(record, 1)) != 0;
    const bool reveal = record.reward_type == "REVEAL_PLANET";
    if (auto changed = apply_planet_access(world, at->second, reveal ? 0 : 1, flag); !changed) return core::Result<Outcome>::failure(changed.error());
    std::vector<std::uint8_t> bytes{op_planet_access};
    put(bytes, record.owner, 4); put(bytes, at->second, 8); put(bytes, reveal ? 0U : 1U, 1); put(bytes, flag ? 1U : 0U, 1);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    if (!reveal && integer(token(record, 2)) != 0)
        return core::Result<Outcome>::success(Outcome{true, "the restriction applied; restricting all abilities (parameter 3) is not applied yet"});
    return applied();
}

// WST-42: REVEAL_ALL_PLANETS takes no parameter: every planet of the galaxy is discovered for the local player, as one
// REVEAL_PLANET with flag 1 per planet would (journaled as such).
core::Result<Outcome> Rewards::reveal_all(gc::GalacticSession& world, const st::Triggered& record) {
    const auto snapshot = world.snapshot();
    const auto* access = snapshot->planet_access();
    if (!access) return declined("the galaxy has no planet access owner");
    // One snapshot rebuild for the whole galaxy, not two per planet.
    struct Batch {
        gc::GalacticSession& world;
        explicit Batch(gc::GalacticSession& value) : world(value) { world.begin_snapshot_batch(); }
        ~Batch() { world.end_snapshot_batch(); }
        Batch(const Batch&) = delete;
        Batch& operator=(const Batch&) = delete;
    } batch(world);
    for (const auto& row : access->planets) {
        if (auto changed = world.reveal_planet(row.planet, true); !changed) return core::Result<Outcome>::failure(changed.error());
        std::vector<std::uint8_t> bytes{op_planet_access};
        put(bytes, record.owner, 4); put(bytes, row.planet, 8); put(bytes, 0U, 1); put(bytes, 1U, 1);
        if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
            return core::Result<Outcome>::failure(recorded.error());
    }
    return applied();
}

// WST-42: ENABLE_INVASION (1 planet, required; 2 on/off, default on) disables or enables the human's own invasion of the planet.
core::Result<Outcome> Rewards::enable_invasion(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty()) return declined("needs a planet (WST-42)");
    const auto at = planets.find(upper(token(record, 0)));
    if (at == planets.end()) return declined("planet " + std::string(token(record, 0)) + " is not in the galaxy");
    const bool flag = token(record, 1).empty() || integer(token(record, 1)) != 0;
    if (auto changed = apply_planet_access(world, at->second, 2, flag); !changed) return core::Result<Outcome>::failure(changed.error());
    std::vector<std::uint8_t> bytes{op_planet_access};
    put(bytes, record.owner, 4); put(bytes, at->second, 8); put(bytes, 2U, 1); put(bytes, flag ? 1U : 0U, 1);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    return applied();
}

// WST-42: PLANET_FACTION (1 planet, 2 faction; both required) gives the named planet to the named faction's player
// after clearing its structures, starbase, previous owner's forces and political modifiers. Any planet and faction
// the galaxy knows are valid: no name is special. An empty planet parameter is refused rather than guessed (its
// event-object meaning is unverified, WST-U19). A request is journaled once it has applied, never when it was refused.
core::Result<Outcome> Rewards::planet_faction(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty() || token(record, 1).empty()) return declined("needs a planet and a faction (WST-42)");
    const auto planet = planets.find(upper(token(record, 0)));
    if (planet == planets.end()) return declined("planet " + std::string(token(record, 0)) + " is not in the galaxy");
    const auto owner = player_of(token(record, 1));
    if (!owner) return declined("no active player of faction " + std::string(token(record, 1)));
    // Older recorded gifts still clear the site, even within a faction.
    const auto snapshot = world.snapshot();
    for (const auto& row : snapshot->planets())
        if (row.id == planet->second && gc::same_planet_faction(snapshot->players(), row.owner, *owner)) return applied();
    // Apply first and journal only what applied: a refused reward leaves no journal entry for a replay to trip over.
    auto changed = world.set_planet_faction(planet->second, *owner);
    if (!changed) return core::Result<Outcome>::failure(changed.error());
    if (!changed.value()) return declined("the galaxy cannot give the planet away now: no political control for it, or a native barrier is open (WST-42)");
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward,
            story_planet_faction_journal(*owner, planet->second)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    return applied();
}

// WST-40, the planet half of CHANGE_OWNER: everything the old owner has there goes (orbiting fleets and landed transports with
// what they carry, structures, starbase), with no retreat and no hero respawn, then the planet is forced to the new owner. The
// original does this even when the new owner is the old one.
core::Result<bool> Rewards::take_planet(gc::GalacticSession& world, const gc::PlanetId planet, const gc::PlayerId owner) {
    auto snapshot = world.snapshot();
    gc::PlayerId previous{};
    for (const auto& row : snapshot->planets()) if (row.id == planet) previous = row.owner;
    const auto* control = snapshot->control();
    if (!control || !world.planet_site_can_change(planet)
        || std::none_of(control->planets.begin(), control->planets.end(), [&](const auto& row) { return row.planet == planet; }))
        return core::Result<bool>::success(false);
    std::set<sim::EntityId> roots;
    for (const auto& fleet : snapshot->fleets())
        if (fleet.orbit == planet && !fleet.motion.transit && fleet.owner == previous)
            for (const auto& actor : snapshot->actor_records())
                if (actor.container == fleet.id && actor.id != fleet.id && !actor.dead && !actor.delete_pending) roots.insert(actor.id);
    for (const auto& row : control->planets)
        if (row.planet == planet)
            for (const auto& force : row.landed) if (force.owner == previous) roots.insert(force.id);
    for (const auto id : roots) {
        const auto now = world.snapshot();
        const auto actors = now->actor_records();
        if (std::none_of(actors.begin(), actors.end(), [&](const auto& actor) { return actor.id == id && !actor.dead && !actor.delete_pending; }))
            continue;
        if (auto gone = world.despawn_script_object(id); !gone) return core::Result<bool>::failure(gone.error());
    }
    auto changed = world.set_planet_site_owner(planet, owner);
    if (!changed || !changed.value()) return changed;
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, story_planet_site_journal(owner, planet)); !recorded)
        return core::Result<bool>::failure(recorded.error());
    return changed;
}

// WST-40: CHANGE_OWNER (1 type, 2 faction, 3 count). The count is 1 when two or more objects match and parameter 3 is empty;
// parameter 3 is read as a leading whole number, 0 meaning all, and a negative one does nothing. A planet is taken as above;
// any other object keeps its place and changes owner (with its fleet, or into a new one: set_script_object_owner). Objects are taken in ascending identity order (the original's object
// list order is unverified).
core::Result<Outcome> Rewards::change_owner(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty() || token(record, 1).empty()) return declined("needs a type and a faction (WST-40)");
    const auto owner = player_of(token(record, 1));
    if (!owner) return declined("no active player of faction " + std::string(token(record, 1)));
    const auto name = upper(token(record, 0));
    std::vector<sim::EntityId> matches;
    const bool planet = planets.contains(name);
    if (planet) {
        for (const auto& location : plan.locations())
            if (location.planet && upper(location.original_type) == name) matches.push_back(location.planet->id);
    } else {
        const auto wanted = type(name);
        if (!wanted) return declined("names no registered original type (WST-40)");
        for (const auto& actor : world.snapshot()->actor_records())
            if (!actor.dead && !actor.delete_pending && actor.original_type == *wanted) matches.push_back(actor.id);
    }
    std::sort(matches.begin(), matches.end());
    matches.resize(change_owner_count(token(record, 2), matches.size()));
    for (const auto id : matches) {
        if (planet) {
            auto taken = take_planet(world, id, *owner);
            if (!taken) return core::Result<Outcome>::failure(taken.error());
            if (!taken.value()) return declined("the galaxy cannot give the planet away now (WST-40)");
            continue;
        }
        auto changed = world.set_script_object_owner(id, *owner);
        if (!changed) return core::Result<Outcome>::failure(changed.error());
        if (!changed.value()) continue; // already that owner (the original does nothing), or an earlier match's team took it
        std::vector<std::uint8_t> bytes{op_change_owner};
        put(bytes, *owner, 4); put(bytes, id, 8);
        if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
            return core::Result<Outcome>::failure(recorded.error());
    }
    return applied();
}

// WST-43: INVADE_PLANET (1 planet, 2 company type; empty means any) orders one invasion with the first transport of the plot
// owner's or an ally's fleets in orbit that represents the company and carries a combat passenger. Nothing when the planet is
// the owner's or an ally's. The order is the local player's: the plots hear the landing first (WST-118: a deploy or land-on
// mission takes it over), then that player's own transport joins the invasion queue, which the next step serves.
core::Result<Outcome> Rewards::invade(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty()) return declined("names no planet (WST-43)");
    const auto planet = planets.find(upper(token(record, 0)));
    if (planet == planets.end()) return declined("planet " + std::string(token(record, 0)) + " is not in the galaxy");
    gc::TypeId company{};
    if (!token(record, 1).empty()) {
        const auto named = type(token(record, 1));
        if (!named) return declined("unit type " + std::string(token(record, 1)) + " is not a registered original type");
        company = *named;
    }
    const auto transport = world.story_invasion_transport(record.owner, planet->second, company);
    if (!transport) return declined("no allied transport in orbit carries the company, or the planet is allied (WST-43)");
    const std::array<sim::EntityId, 1> landing{*transport};
    const auto shared = shared_story_local_player(plan);
    const auto player = ordering_player(world, shared ? shared : plan.solo_reference_human());
    std::optional<bool> taken_over;
    auto queued = world.queue_story_invasion(player, planet->second, landing, &taken_over);
    if (!queued) return core::Result<Outcome>::failure(queued.error());
    // Written also when nothing was queued: the plots heard the landing, so a replay has to tell them again. Their answer is written
    // too: a replay queues the invasion before its story has caught up with the plots that gave it.
    std::vector<std::uint8_t> bytes{op_invade};
    put(bytes, player, 4); put(bytes, planet->second, 8); put(bytes, *transport, 8);
    if (taken_over.value_or(false)) bytes.push_back(1);
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    if (!player) return declined("no local player or land battle owner can invade; only the plots heard the landing (WST-43)");
    return applied();
}

// WST-43: MOVE_FLEET (1 from planet, 2 to planet, 3 filter; all three required). The fleets in orbit of the source are taken in
// orbit order: FILTER_FRIENDLY_ONLY takes the local player's allies', FILTER_ENEMY_ONLY everyone else's (an enemy or a neutral).
// They merge into the first, which is then ordered along the path the ordering player (the local one, or its first enemy) would
// get: a fleet that skips space combat passes hostile and defended planets, and it or a neutral player passes neutral ones. Both
// orders are the world's own fleet commands under the fleet's owner, which journals them like a player's (no reward entry).
core::Result<Outcome> Rewards::move_fleets(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty() || token(record, 1).empty() || token(record, 2).empty())
        return declined("needs a source planet, a destination planet and a filter (WST-43)");
    const auto from = planets.find(upper(token(record, 0)));
    const auto to = planets.find(upper(token(record, 1)));
    if (from == planets.end() || to == planets.end())
        return declined("planet " + std::string(token(record, from == planets.end() ? 0 : 1)) + " is not in the galaxy");
    const auto filter = upper(token(record, 2));
    const bool enemies = filter == "FILTER_ENEMY_ONLY";
    if (!enemies && filter != "FILTER_FRIENDLY_ONLY") return declined("the filter " + filter + " takes no fleet (WST-43)");
    const auto shared = shared_story_local_player(plan);
    const auto local = shared ? shared : plan.solo_reference_human();
    if (!local) return declined("there is no local player to take the fleets of (WST-43)");
    const auto snapshot = world.snapshot();
    const auto& victory = snapshot->victory();
    const gc::VictoryPlayer* mover = nullptr;
    if (victory) for (const auto& row : victory->context.players) if (row.player == *local) mover = &row;
    if (enemies) {
        // The original's Get_Enemy: the first player of the list that the relationship table holds as this one's enemy.
        mover = nullptr;
        if (victory) for (const auto& row : victory->context.players) {
            const auto stance = read_player_stance(*snapshot, *local, row.player);
            if (!mover && stance && stance->enemy) mover = &row;
        }
    }
    if (!mover) return declined("the local player has no enemy to order the fleets (WST-43)");
    const auto allied = [&](gc::PlayerId other) {
        if (other == *local) return true;
        if (const auto* control = snapshot->control())
            for (const auto& row : control->relations) if (row.player == *local && row.other == other) return row.allied;
        return false;
    };
    std::vector<gc::Fleet> taken;
    for (const auto& fleet : snapshot->fleets())
        if (fleet.orbit == from->second && !fleet.motion.transit && allied(fleet.owner) != enemies) taken.push_back(fleet);
    if (taken.empty()) return declined("no fleet the filter takes is in orbit of the source planet (WST-43)");
    std::stable_sort(taken.begin(), taken.end(), [](const auto& a, const auto& b) { return a.motion.orbit_entry < b.motion.orbit_entry; });
    const auto id = taken.front().id;
    const auto owner = taken.front().owner;
    for (std::size_t i = 1; i < taken.size(); ++i) {
        if (taken[i].owner != owner) continue; // the fleet rules merge one player's fleets only
        const auto receipt = world.admit_native_fleet(owner, gc::MergeFleets{taken[i].id, id});
        if (!receipt) return core::Result<Outcome>::failure(receipt.error());
    }
    // The outcome answers for the move: merges made before a refused one stay, as their own journaled orders.
    const auto done = [](std::string note) { return declined(std::move(note)); };
    const auto current = world.snapshot();
    const auto fleets = current->fleets();
    const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == id; });
    const auto* movement = current->movement();
    const auto* graph = world.graph();
    if (fleet == fleets.end() || !movement || !graph) return done("the galaxy has no fleet movement (WST-43)");
    if (from->second == to->second) return done("the fleets are already at the destination (WST-43)");
    const bool skips = world.fleet_skips_space_combat(id);
    gc::PathOptions options;
    // An AI is not held to what it has revealed, like multiplayer; the AI's own planet classification is not available here, so
    // the search is otherwise the one a player's order gets.
    options.multiplayer = victory->context.multiplayer || mover->ai;
    options.ai_restrictions = false;
    options.allow_bad_final = true;
    options.allow_neutral = mover->neutral || skips;
    options.allow_hostile = options.allow_defended = skips;
    const auto& observer = current->observer();
    for (const auto& row : movement->players)
        if (row.player == mover->player) options.benefits_from_corruption = row.benefits_from_corruption;
    std::vector<gc::PathPlanet> access;
    for (const auto& node : graph->nodes()) {
        gc::PathPlanet row; row.id = node.id;
        const auto permitted = std::find_if(movement->access.begin(), movement->access.end(),
            [&](const auto& at) { return at.player == mover->player && at.planet == node.id; });
        const auto discovered = observer && std::any_of(observer->records.begin(), observer->records.end(),
            [&](const auto& at) { return at.player == mover->player && at.planet == node.id && at.discovered; });
        row.revealed = discovered && permitted != movement->access.end() && permitted->accessible;
        row.fleet_presence_visible = true;
        row.nonallied_fleet = permitted == movement->access.end() || permitted->potential_conflict;
        row.corrupted = std::any_of(movement->planets.begin(), movement->planets.end(),
            [&](const auto& at) { return at.planet == node.id && at.corrupted; });
        access.push_back(row);
    }
    auto path = gc::find_planet_path(*graph, from->second, to->second, access, options);
    if (!path) return core::Result<Outcome>::failure(path.error());
    if (path.value().planets.size() < 2) return done("there is no path to the destination for the ordering player (WST-43)");
    const auto ordered = world.admit_native_fleet(owner, gc::MoveFleet{id, std::move(path).value().planets, {}, false});
    if (!ordered) return core::Result<Outcome>::failure(ordered.error());
    if (!ordered.value().admitted)
        return done("the fleet rules refused the move order, reason " + std::to_string(static_cast<int>(ordered.value().reason)));
    return applied();
}

// WST-49/75 (SWITCH_CONTROL), WGS-136: parameter 1 the faction, 2 the AI player type name. The sim side only records the change and hands
// it to the AI runtime, which applies it at its next window start; it never touches the AI's own state here. A faction without an
// active player, a missing parameter, or no native AI installed leaves everything as it is (declined by name).
core::Result<Outcome> Rewards::switch_control(gc::GalacticSession& world, const st::Triggered& record) {
    if (token(record, 0).empty() || token(record, 1).empty()) return declined("needs a faction and an AI player type (WGS-136)");
    const auto player = player_of(token(record, 0));
    if (!player) return declined("no active player of faction " + std::string(token(record, 0)));
    if (!ai_control || !*ai_control) return declined("no native AI is installed");
    const std::string type(token(record, 1));
    if (type.size() > 256) return declined("the AI player type name is too long");
    // A declined switch changed nothing, so it leaves no journal entry; an accepted one is journaled right after the hand-over, within the
    // same reward, so a replay that binds the slot hands the same change over in the same order.
    auto handed = (*ai_control)(*player, type);
    if (!handed) return core::Result<Outcome>::failure(handed.error());
    if (!handed.value().empty()) return declined(std::move(handed).value());
    std::vector<std::uint8_t> bytes{op_switch_control};
    put(bytes, *player, 4); put(bytes, type.size(), 4);
    bytes.insert(bytes.end(), type.begin(), type.end());
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<Outcome>::failure(recorded.error());
    return applied();
}

core::Result<void> Rewards::replay(gc::GalacticSession& world, const gc::NativeEffect& effect, const sim::PartitionExecutor& executor) {
    Cursor in{effect.payload};
    std::uint64_t op{}, player{}, a{}, b{};
    if (!in.read(op, 1)) return failure<void>("missing story reward journal operation");
    if (op == op_planet_site && effect.payload.size() != 13 && effect.payload.size() != 14)
        return failure<void>("invalid story planet site length: expected 13 or 14 bytes");
    if (!in.read(player, 4)) return failure<void>("invalid story reward journal");
    switch (op) {
    case op_spawn: {
        if (!in.read(a, 8) || !in.read(b, 8) || !in.done()) return failure<void>("invalid story spawn journal");
        if (auto ready = ensure_force(*world.snapshot()); !ready) return ready;
        auto placed = spawn_one(world, static_cast<gc::PlayerId>(player), a, b, executor); // the journal is already applying
        return placed ? core::Result<void>::success() : core::Result<void>::failure(placed.error());
    }
    case op_links: {
        if (!in.read(a, 8) || !in.read(b, 4) || !b || !in.done()) return failure<void>("invalid story orbit link journal");
        return world.keep_reward_links(a, static_cast<std::size_t>(b));
    }
    case op_notices: // the effects before it have read it (story_reward_of_repeated_effect)
        if (!in.read(a, 8) || !a || !in.read(b, 4) || !b || !in.done()) return failure<void>("invalid story notice journal");
        end_group(a);
        return core::Result<void>::success();
    case op_tutorial_player: {
        if (!in.done()) return failure<void>("invalid story tutorial player journal");
        return world.set_tutorial_player(static_cast<gc::PlayerId>(player));
    }
    case op_credits: {
        if (!in.read(a, 8) || !in.done()) return failure<void>("invalid story credits journal");
        const auto recipient = static_cast<gc::PlayerId>(player);
        auto paid = credit(world, recipient, Fixed::from_raw(static_cast<std::int64_t>(a)));
        if (paid) note_script_credit(world, recipient);
        return paid;
    }
    case op_buildable_switch: {
        std::uint64_t disable{};
        if (!in.read(a, 8) || !in.read(disable, 1) || disable > 1 || !in.done()) return failure<void>("invalid story buildable journal");
        auto written = world.set_production_disabled(static_cast<gc::PlayerId>(player), a, disable != 0);
        return written ? core::Result<void>::success() : core::Result<void>::failure(written.error());
    }
    case op_planet_faction: case op_planet_site: {
        if (!in.read(a, 8)) return failure<void>("invalid story planet owner journal length");
        const bool scripted = op == op_planet_site && !in.done();
        if (scripted && (!in.read(b, 1) || b != gc::GalacticSession::script_conquest_marker))
            return failure<void>("invalid script conquest marker on story planet site");
        if (!in.done()) return failure<void>("invalid story planet owner journal length");
        const auto before = world.snapshot();
        const auto controls = before->control_effects().size();
        gc::PlayerId lost{};
        if (scripted && before->control())
            for (const auto& site : before->control()->planets)
                if (site.planet == a && site.starbase.level) lost = site.starbase.owner;
        auto changed = op == op_planet_site ? world.set_planet_site_owner(a, static_cast<gc::PlayerId>(player))
            : world.set_planet_faction(a, static_cast<gc::PlayerId>(player));
        if (!changed) return core::Result<void>::failure(changed.error());
        if (scripted) {
            const auto effects = world.snapshot()->control_effects();
            if (effects.size() <= controls || !effects.back().owner_changed)
                return failure<void>("script conquest marker without an ownership change");
            auto change = effects.back();
            world.record_story_capture(change);
            if (!transfers.empty() && transfers.back().site_sequence == effect.sequence) {
                auto& transfer = transfers.back().transfer;
                transfer.effect = change;
                transfer.at_count = world.snapshot();
            } else {
                // Older batches changed all sites before telling the first conquest.
                transfers.push_back({world.completed_tick(), effect.sequence, {change, lost}});
            }
            return core::Result<void>::success();
        }
        const auto entries = world.repeated_native_effects();
        if (const auto reward = story_reward_of_repeated_effect(entries)) {
            // Older planet rewards had a notices group but no credit inside it.
            // A later CREDITS reward must not claim this planet's type.
            for (const auto& entry : entries.subspan(1)) {
                if (entry.kind != gc::NativeEffectKind::story_reward || entry.payload.empty()) continue;
                if (entry.payload.front() == op_notices) break;
                if (entry.payload.front() == op_credits)
                    return keep_conquests(world, *reward, controls, true);
            }
            return keep_conquests(world, *reward, controls, false);
        }
        return core::Result<void>::success();
    }
    case op_planet_departure: {
        if (!in.read(a, 8) || !in.done()) return failure<void>("invalid story planet owner journal");
        // A departure before the marked site still has its old owner. In the
        // older site/departure order that owner has already been replaced.
        const auto entries = world.repeated_native_effects();
        const auto before = world.snapshot();
        const auto planet = std::ranges::find(before->planets(), a, &gc::Planet::id);
        gc::PlayerId incoming{};
        if (planet != before->planets().end() && planet->owner == player && entries.size() > 1
            && entries[1].frontier == effect.frontier && entries[1].kind == gc::NativeEffectKind::story_reward) {
            Cursor site{entries[1].payload};
            std::uint64_t operation{}, owner{}, id{}, mark{};
            if (site.read(operation, 1) && operation == op_planet_site && site.read(owner, 4)
                && site.read(id, 8) && id == a && site.read(mark, 1) && mark == gc::GalacticSession::script_conquest_marker
                && site.done() && before->control()) {
                incoming = static_cast<gc::PlayerId>(owner);
                gc::GalacticSession::ScriptConquest transfer{};
                for (const auto& row : before->control()->planets)
                    if (row.planet == a && row.starbase.level) transfer.lost_base = row.starbase.owner;
                transfers.push_back({effect.frontier, entries[1].sequence, std::move(transfer)});
            }
        }
        auto changed = world.send_planet_forces_away(a, static_cast<gc::PlayerId>(player), incoming);
        return changed ? core::Result<void>::success() : core::Result<void>::failure(changed.error());
    }
    case op_change_owner: {
        if (!in.read(a, 8) || !in.done()) return failure<void>("invalid story object owner journal");
        auto changed = world.set_script_object_owner(a, static_cast<gc::PlayerId>(player));
        return changed ? core::Result<void>::success() : core::Result<void>::failure(changed.error());
    }
    case op_story_removal: {
        if (!in.read(a, 8) || !in.read(b, 8) || !b || !in.done()) return failure<void>("invalid story removal journal");
        return a ? world.sabotage_script_structure(a, b) : world.destroy_script_object(b, executor);
    }
    case op_planet_access: {
        std::uint64_t operation{}, flag{};
        if (!in.read(a, 8) || !in.read(operation, 1) || operation > 2 || !in.read(flag, 1) || flag > 1 || !in.done())
            return failure<void>("invalid story planet access journal");
        auto changed = apply_planet_access(world, a, static_cast<unsigned>(operation), flag != 0);
        return changed ? core::Result<void>::success() : core::Result<void>::failure(changed.error());
    }
    case op_invade: {
        std::uint64_t taken{};
        if (!in.read(a, 8) || !in.read(b, 8) || (!in.done() && (!in.read(taken, 1) || taken != 1 || !in.done())))
            return failure<void>("invalid story invasion journal");
        // The plots hear the landing when the story reaches the reward (operation 20 follows), so the recorded answer decides here.
        // A recording from before operation 20 has none: its plots are asked now.
        std::optional<bool> taken_over;
        if (taken || story_reward_of_repeated_effect(world.repeated_native_effects())) taken_over = taken != 0;
        const std::array<sim::EntityId, 1> landing{b};
        auto queued = world.queue_story_invasion(static_cast<gc::PlayerId>(player), a, landing, &taken_over);
        return queued ? core::Result<void>::success() : core::Result<void>::failure(queued.error());
    }
    case op_invade_fleet: return replay_scripted_invasion(world, effect);
    case op_black_market: {
        if (!in.read(a, 4) || !in.done()) return failure<void>("invalid story black-market journal");
        auto granted = world.grant_black_market_item(static_cast<gc::PlayerId>(player), static_cast<std::uint32_t>(a));
        return granted ? core::Result<void>::success() : core::Result<void>::failure(granted.error());
    }
    case op_switch_control: {
        if (!in.read(a, 4)) return failure<void>("invalid story control-switch journal");
        const auto size = static_cast<std::size_t>(a);
        if (size > 256 || size != effect.payload.size() - in.at) return failure<void>("invalid story control-switch journal");
        const std::string type(reinterpret_cast<const char*>(effect.payload.data()) + in.at, size);
        // The journal carries the AI's decisions: a pure replay (no native AI bound) applies nothing; a bound runtime takes the
        // change through its own inbox like a live reward.
        if (ai_control && *ai_control) {
            auto handed = (*ai_control)(static_cast<gc::PlayerId>(player), type);
            if (!handed) return core::Result<void>::failure(handed.error());
        }
        return core::Result<void>::success();
    }
    default: break;
    }
    return failure<void>("unknown story reward journal operation");
}
} // namespace

std::optional<std::uint64_t> story_reward_of_repeated_effect(const std::span<const gc::NativeEffect> effects) {
    for (std::size_t i = 1; i < effects.size() && effects[i].frontier == effects[0].frontier && effects[i].phase == effects[0].phase; ++i) {
        if (effects[i].kind != gc::NativeEffectKind::story_reward) continue;
        Cursor in{effects[i].payload};
        std::uint64_t op{}, player{}, reward{}, count{};
        if (!in.read(op, 1) || op != op_notices || !in.read(player, 4) || !in.read(reward, 8) || !in.read(count, 4)) continue;
        return i <= count ? std::optional(reward) : std::nullopt; // a later entry's own effects come after this one
    }
    return std::nullopt;
}

core::Result<bool> land_scripted_invasion(gc::GalacticSession& world, const std::optional<gc::PlayerId> local_player,
    const gc::PlanetId planet, const std::span<const sim::EntityId> transports) {
    if (transports.empty() || transports.size() > (gc::galactic_replay_max_payload - 18) / 8)
        return failure<bool>("a scripted invasion needs between one transport and a journal entry's worth");
    const auto player = ordering_player(world, local_player);
    std::optional<bool> taken_over;
    auto queued = world.queue_story_invasion(player, planet, transports, &taken_over);
    if (!queued) return queued;
    // The plots' answer is written too: what armed them (a script's Story_Event, a plan's plot edit) is in no journal.
    std::vector<std::uint8_t> bytes{op_invade_fleet};
    put(bytes, player, 4); put(bytes, planet, 8); put(bytes, transports.size(), 4);
    for (const auto transport : transports) put(bytes, transport, 8);
    put(bytes, taken_over.value_or(false) ? 1U : 0U, 1);
    world.take_reserved_journal_entry();
    if (auto recorded = world.append_native_effect(gc::NativeEffectKind::story_reward, std::move(bytes)); !recorded)
        return core::Result<bool>::failure(recorded.error());
    return queued;
}

namespace {
struct ScriptedInvasion {
    gc::PlayerId player{};
    ScriptedInvasionOrder order;
    std::optional<bool> taken_over; // none in an older recording
};
core::Result<ScriptedInvasion> read_scripted_invasion(const gc::NativeEffect& effect) {
    Cursor in{effect.payload};
    std::uint64_t op{}, player{}, planet{}, count{};
    if (effect.kind != gc::NativeEffectKind::story_reward || !in.read(op, 1) || op != op_invade_fleet || !in.read(player, 4)
        || !in.read(planet, 8) || !in.read(count, 4) || count == 0 || (effect.payload.size() - in.at) % 8 > 1
        || count != (effect.payload.size() - in.at) / 8)
        return failure<ScriptedInvasion>("invalid story fleet invasion journal");
    ScriptedInvasion read{static_cast<gc::PlayerId>(player), {planet, std::vector<sim::EntityId>(static_cast<std::size_t>(count))}, {}};
    for (auto& transport : read.order.transports)
        if (!in.read(transport, 8)) return failure<ScriptedInvasion>("invalid story fleet invasion journal");
    if (!in.done()) {
        std::uint64_t taken{};
        if (!in.read(taken, 1) || taken > 1) return failure<ScriptedInvasion>("invalid story fleet invasion journal");
        read.taken_over = taken != 0;
    }
    return core::Result<ScriptedInvasion>::success(std::move(read));
}
} // namespace

core::Result<void> replay_scripted_invasion(gc::GalacticSession& world, const gc::NativeEffect& effect) {
    auto read = read_scripted_invasion(effect);
    if (!read) return core::Result<void>::failure(read.error());
    // The recorded answer decides, whatever the plots of the replay say. An older recording has none: its plots are asked now.
    auto& [player, order, taken_over] = read.value();
    auto queued = world.queue_story_invasion(player, order.planet, order.transports, &taken_over);
    return queued ? core::Result<void>::success() : core::Result<void>::failure(queued.error());
}

std::optional<ScriptedInvasionOrder> answered_scripted_invasion(const std::span<const gc::NativeEffect> effects) {
    if (effects.empty()) return std::nullopt;
    auto read = read_scripted_invasion(effects.front());
    if (!read || !read.value().taken_over) return std::nullopt;
    return std::move(read.value().order);
}

namespace {
std::size_t first_of_frontier(const std::span<const gc::NativeEffect> effects, const std::uint64_t frontier) {
    auto first = effects.size();
    while (first != 0 && effects[first - 1].frontier == frontier) --first;
    return first;
}
} // namespace

RepeatedAuthors::RepeatedAuthors(const gc::GalacticSession& world, const gc::NativeAuthor mine) : world_(&world), mine_(mine) {
    // The parts of a frontier in the order of the journal: the AI, the step's scripts, the story and the resident scripts.
    const auto part = [](const gc::NativeAuthor& by) {
        switch (by.writer) {
        case gc::NativeWriter::ai: return 0;
        case gc::NativeWriter::script: return 1;
        case gc::NativeWriter::story: return 2;
        default: return 3;
        }
    };
    const auto effects = world.native_effects();
    const auto first = first_of_frontier(effects, world.completed_tick());
    std::size_t before = 0;
    bool open = false, decided = false; // `open`: entries of unknown writers since the last one that stood before `mine`
    for (auto at = first; at < effects.size(); ++at) {
        const auto by = world.native_author(effects[at].sequence);
        if (by.writer == gc::NativeWriter::unknown) { open = true; continue; }
        const bool same_part = part(by) == part(mine);
        marked_ = marked_ || (part(by) == 3) == (part(mine) == 3);
        if (decided) continue;
        if (part(by) < part(mine) || (same_part && by.service < mine.service)) { before = at - first + 1; open = false; continue; }
        decided = true;
        // Nothing but its services writes within one part, so an unmarked entry directly before one of them stood before the part.
        if (!open || same_part) found_ = at - first;
    }
    if (!decided && !open) found_ = before;
}
bool RepeatedAuthors::elsewhere(const gc::NativeEffect& effect) const {
    const auto by = world_->native_author(effect.sequence);
    return by.writer == gc::NativeWriter::unknown ? marked_ : by != mine_;
}

bool landing_to_come(const gc::GalacticSession& world) {
    const auto* waiting = world.repeats_recording() ? world.pending_native_invasion() : nullptr;
    if (!waiting) return false;
    const auto effects = world.native_effects();
    return std::any_of(effects.begin() + static_cast<std::ptrdiff_t>(first_of_frontier(effects, world.completed_tick())), effects.end(),
        [&](const auto& effect) {
            if (effect.sequence <= world.repeated_order()) return false;
            const auto read = read_scripted_invasion(effect);
            return read && read.value().order.planet == waiting->planet
                && std::ranges::equal(read.value().order.transports, waiting->transports, {}, {}, &gc::FleetMember::id);
        });
}

void pass_repeated_invasion(gc::GalacticSession& world, const gc::PlanetId planet, const std::span<const sim::EntityId> transports) {
    const auto effects = world.native_effects();
    const RepeatedAuthors authors(world, world.running_author());
    for (auto at = first_of_frontier(effects, world.completed_tick()); at < effects.size(); ++at) {
        if (effects[at].sequence <= world.repeated_order() || authors.elsewhere(effects[at])) continue;
        const auto read = read_scripted_invasion(effects[at]);
        if (!read || read.value().order.planet != planet || !std::ranges::equal(read.value().order.transports, transports)) continue;
        world.pass_repeated_order(effects[at].sequence);
        return;
    }
}

namespace {
// The payloads of a technology and a production-lock entry, as set_technology and apply_production_lock write them.
struct TechnologyEntry {
    gc::PlayerId player{};
    bool level{};             // a technology entry; else a production lock
    std::int64_t target{};    // of a level
    std::uint8_t mode{};      // of a level: its TechnologyMaximum
    gc::TypeId unlock{}, lock{};
    std::uint8_t flags{};     // of a lock: 1 the slicer check, 2 a script's Lock_Tech
};
std::optional<TechnologyEntry> read_technology_entry(const gc::NativeEffect& effect) {
    TechnologyEntry entry; entry.level = effect.kind == gc::NativeEffectKind::technology;
    if (!entry.level && effect.kind != gc::NativeEffectKind::production_lock) return std::nullopt;
    Cursor in{effect.payload};
    std::uint64_t player{}, first{}, second{}, value{};
    if (!in.read(player, 4) || !in.read(first, 8)) return std::nullopt;
    entry.player = static_cast<gc::PlayerId>(player);
    if (entry.level) {
        entry.target = static_cast<std::int64_t>(first);
        // Two flags, the previous level and maximum; only a story write carries the mode after them.
        if (!in.read(value, 2) || !in.read(value, 8) || !in.read(value, 8)) return std::nullopt;
        if (!in.done()) { if (!in.read(value, 1)) return std::nullopt; entry.mode = static_cast<std::uint8_t>(value); }
        return entry;
    }
    if (!in.read(second, 8) || !in.read(value, 1)) return std::nullopt;
    entry.unlock = first; entry.lock = second; entry.flags = static_cast<std::uint8_t>(value);
    return entry;
}
// The first entry not passed yet that `relevant` takes; it is passed when it `matches`, and no entry after it is tried.
template<class Relevant, class Matches>
void pass_technology_entry(gc::GalacticSession& world, const Relevant& relevant, const Matches& matches) {
    const auto effects = world.native_effects();
    const RepeatedAuthors authors(world, world.running_author());
    for (auto at = first_of_frontier(effects, world.completed_tick()); at < effects.size(); ++at) {
        if (effects[at].sequence <= world.repeated_order() || authors.elsewhere(effects[at])) continue;
        const auto entry = read_technology_entry(effects[at]);
        if (!entry || !relevant(*entry)) continue;
        if (matches(*entry)) world.pass_repeated_order(effects[at].sequence);
        return;
    }
}
constexpr auto mode_of(gc::GalacticSession::TechnologyMaximum mode) { return static_cast<std::uint8_t>(mode); }
// The entries that a script's Set_Tech_Level, Lock_Tech and Unlock_Tech write.
bool raises_level(const TechnologyEntry& entry) { return entry.level && entry.mode == mode_of(gc::GalacticSession::TechnologyMaximum::raise_to_target); }
bool locks_type(const TechnologyEntry& entry) { return !entry.level && entry.flags == 2; }
bool unlocks_type(const TechnologyEntry& entry) { return !entry.level && entry.flags == 0 && entry.unlock && !entry.lock; }
bool written_by(const TechnologyEntry& entry, const std::string_view call, const gc::PlayerId player) {
    if (entry.player != player) return false;
    return call == "SET_TECH_LEVEL" ? raises_level(entry) : call == "LOCK_TECH" ? locks_type(entry) : call == "UNLOCK_TECH" && unlocks_type(entry);
}
bool is_landing(const gc::NativeEffect& effect) {
    return effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == op_invade_fleet;
}
// A technology or type-lock entry that no script call can have written.
bool foreign_technology(const gc::NativeEffect& effect) {
    const auto entry = read_technology_entry(effect);
    return entry && !raises_level(*entry) && !locks_type(*entry) && !unlocks_type(*entry);
}
bool resident_service(const gc::GalacticSession& world) { return world.completed_tick() == world.repeated_frontier(); }
// The first landing of the completed frontier that was not passed yet; the journal's end without one.
std::size_t next_landing(const gc::GalacticSession& world) {
    const auto effects = world.native_effects();
    auto at = first_of_frontier(effects, world.completed_tick());
    while (at < effects.size() && (effects[at].sequence <= world.repeated_order() || !is_landing(effects[at]))) ++at;
    return at;
}
// The next entry after `after` that this technology call can have written, without those in `orders`. A resident service's own entries
// stand before its landings and after every foreign one.
std::optional<std::uint64_t> next_script_technology(const gc::GalacticSession& world, const std::string_view call, const gc::PlayerId player,
    const std::uint64_t after, const std::set<std::uint64_t>& orders) {
    const auto effects = world.native_effects();
    const bool resident = resident_service(world);
    const RepeatedAuthors authors(world, world.running_author());
    const auto end = resident ? next_landing(world) : effects.size();
    std::optional<std::uint64_t> found;
    for (auto at = first_of_frontier(effects, world.completed_tick()); at < end; ++at) {
        if (effects[at].sequence <= std::max(after, world.repeated_order()) || authors.elsewhere(effects[at])) continue;
        if (resident && foreign_technology(effects[at])) { found.reset(); continue; }
        const auto entry = read_technology_entry(effects[at]);
        if (found || !entry || !written_by(*entry, call, player) || orders.contains(effects[at].sequence)) continue;
        found = effects[at].sequence;
    }
    return found;
}
// The player whose account this technology call wrote in the live game; none when its write was declined.
std::optional<gc::PlayerId> technology_account(const gc::GalacticSession& world, const gc::GalacticSession::ScriptTechnologyCall& call) {
    if (const auto& rule = world.script_technology_rule()) return rule(world, call);
    if (call.call != "SET_TECH_LEVEL") return call.player;
    gc::GalacticSession::TechnologyWrite write; write.player = call.player; write.target = integer(call.level);
    write.maximum = gc::GalacticSession::TechnologyMaximum::raise_to_target;
    return world.check_technology(write) ? std::optional(call.player) : std::nullopt;
}
gc::GalacticSession::ScriptTechnologyCall technology_call(const GalacticScriptOrder& order) {
    return {order.call, order.player, order.name, order.level};
}
} // namespace

void pass_repeated_script_technology(gc::GalacticSession& world, const gc::GalacticSession::ScriptTechnologyCall& call) {
    const auto player = technology_account(world, call);
    if (!player) return;
    // The world calls of its service are passed by now, and their entries stand before it.
    std::uint64_t after{};
    const auto effects = world.native_effects();
    for (auto at = first_of_frontier(effects, world.completed_tick()); at < effects.size(); ++at)
        if (world.repeated_entry_passed(effects[at].sequence)) after = effects[at].sequence;
    if (const auto entry = next_script_technology(world, call.call, *player, after, {})) world.pass_repeated_order(*entry);
}

std::uint64_t entries_before_resident(const gc::GalacticSession& world) {
    if (!resident_service(world)) return 0;
    const auto effects = world.native_effects();
    const auto first = first_of_frontier(effects, world.completed_tick());
    for (auto at = next_landing(world); at > first; --at) if (foreign_technology(effects[at - 1])) return effects[at - 1].sequence;
    return 0;
}

bool writes_no_entry(const gc::GalacticSession& world, const GalacticScriptOrder& order) {
    return order.call != "INVADE" && !technology_account(world, technology_call(order));
}

std::optional<ScriptTechnologyLevel> script_technology_level(const gc::GalacticSession& world, const gc::GalacticSnapshot& found,
    const GalacticScriptOrder& order) {
    if (order.call != "SET_TECH_LEVEL") return std::nullopt;
    const auto player = technology_account(world, technology_call(order));
    const auto& economy = found.player_economy();
    if (!player || !economy) return std::nullopt;
    const auto account = std::ranges::find(economy->players, *player, &gc::GalacticPlayerEconomy::player);
    return account == economy->players.end() ? std::nullopt : std::optional(ScriptTechnologyLevel{*player, held_level(integer(order.level), *account)});
}

std::optional<std::uint64_t> repeated_order_entry(const gc::GalacticSession& world, const GalacticScriptOrder& order,
    const std::uint64_t after, const std::set<std::uint64_t>& orders) {
    if (order.call != "INVADE") {
        const auto player = technology_account(world, technology_call(order));
        return player ? next_script_technology(world, order.call, *player, after, orders) : std::nullopt;
    }
    const auto effects = world.native_effects();
    const RepeatedAuthors authors(world, world.running_author());
    for (auto at = next_landing(world); at < effects.size(); ++at) {
        if (effects[at].sequence <= after || orders.contains(effects[at].sequence) || authors.elsewhere(effects[at])) continue;
        const auto read = read_scripted_invasion(effects[at]);
        if (read && read.value().order.planet == order.planet && std::ranges::equal(read.value().order.transports, order.transports))
            return effects[at].sequence;
    }
    return std::nullopt;
}

std::size_t repeated_order_room(const gc::GalacticSession& world, const std::uint64_t after, const std::set<std::uint64_t>& orders) {
    if (!resident_service(world)) return repeated_journal_room(world, after);
    const auto effects = world.native_effects();
    const auto landing = next_landing(world);
    const auto own = static_cast<std::size_t>(std::count_if(effects.begin(), effects.begin() + static_cast<std::ptrdiff_t>(landing),
        [&](const auto& effect) { return orders.contains(effect.sequence); }));
    return world.native_journal_room() + (effects.size() - (landing - own));
}

void pass_repeated_technology_reward(gc::GalacticSession& world, const st::Triggered& reward,
    const std::map<gc::PlayerId, std::string>& factions, const std::map<gc::TypeId, std::string>& types) {
    const std::string_view kind = reward.reward_type;
    const bool maximum = kind == "SET_MAX_TECH_LEVEL", level = maximum || kind == "SET_TECH_LEVEL";
    if (!level && kind != "LOCK_UNIT" && kind != "BUILDABLE_UNIT") return;
    const auto named = [&](const auto& names, const auto id, const std::size_t slot) {
        const auto at = names.find(id);
        return at != names.end() && !token(reward, slot).empty() && upper(trimmed(at->second)) == upper(token(reward, slot));
    };
    // The half of a BUILDABLE_UNIT entry: its type, or none when the parameter names no type.
    const auto half = [&](const gc::TypeId id, const std::size_t slot) {
        if (id) return named(types, id, slot);
        return std::none_of(types.begin(), types.end(), [&](const auto& row) { return named(types, row.first, slot); });
    };
    // Rewards::tech reads both level parameters; an empty one declines the reward.
    const auto target = maximum ? integer(token(reward, 1)) : std::max<std::int64_t>(integer(token(reward, 1)), 0);
    pass_technology_entry(world, [&](const TechnologyEntry& entry) {
        return entry.level == level && (level ? named(factions, entry.player, 0) : entry.player == reward.owner);
    }, [&](const TechnologyEntry& entry) {
        if (level) return !token(reward, 1).empty() && entry.target == target
            && entry.mode == mode_of(maximum ? gc::GalacticSession::TechnologyMaximum::set_only : gc::GalacticSession::TechnologyMaximum::raise_to_target);
        if ((entry.flags & 2U) != 0) return false; // a script's Lock_Tech
        if (kind == "LOCK_UNIT") return entry.flags == 0 && !entry.unlock && entry.lock && named(types, entry.lock, 0);
        return half(entry.unlock, 0) && half(entry.lock, 1);
    });
}

std::size_t repeated_journal_room(const gc::GalacticSession& world, const std::uint64_t after) {
    const auto effects = world.native_effects();
    const auto first = first_of_frontier(effects, world.completed_tick()), none = effects.size();
    const auto technology = [&](const std::size_t at) {
        return effects[at].kind == gc::NativeEffectKind::technology || effects[at].kind == gc::NativeEffectKind::production_lock;
    };
    const bool resident = resident_service(world);
    const auto landing = next_landing(world);
    auto live = none; // the journal's length in the live game
    for (auto at = first; at < none; ++at) {
        const bool scripted = technology(at) || is_landing(effects[at]);
        if (effects[at].sequence <= after) live = none;
        else if (scripted && effects[at].sequence <= world.repeated_order()) live = none;
        else if (resident && at < landing && foreign_technology(effects[at])) live = none;
        else if (live == none && (scripted || (!resident && effects[at].kind == gc::NativeEffectKind::story_reward))) live = at;
    }
    return world.native_journal_room() + (none - live);
}

std::size_t change_owner_count(const std::string_view parameter, const std::size_t found) {
    if (trimmed(parameter).empty()) return found < 2 ? found : 1;
    const auto wanted = std::atoi(std::string(trimmed(parameter)).c_str());
    if (wanted == 0) return found;
    return wanted < 0 ? 0 : std::min(found, static_cast<std::size_t>(wanted));
}

namespace {
core::Result<void> journal_capture(gc::GalacticSession& world, gc::PoliticalControlEffect& effect) {
    // Like control, scale only positive awards. The credits journal takes the amount
    // before clamping and applies it with a unit multiplier, including for a debit.
    auto amount = effect.capture_reward;
    if (amount.raw() > 0) {
        auto scaled = sim::math::multiply(amount, world.credit_multiplier(effect.new_owner));
        if (!scaled) return core::Result<void>::failure(scaled.error());
        amount = scaled.value();
    }
    effect.capture_reward = amount;
    return journal_credit(world, effect.new_owner, amount);
}
} // namespace

core::Result<void> pay_story_capture(gc::GalacticSession& world, gc::PoliticalControlEffect effect, bool scripted) {
    if (!effect.first_capture) return core::Result<void>::success();
    if (scripted) if (auto saved = journal_capture(world, effect); !saved) return saved;
    return credit(world, effect.new_owner, effect.capture_reward);
}

std::vector<std::uint8_t> story_planet_site_journal(const gc::PlayerId player, const gc::PlanetId planet) {
    std::vector<std::uint8_t> bytes{op_planet_site};
    put(bytes, player, 4); put(bytes, planet, 8);
    return bytes;
}
std::vector<std::uint8_t> story_planet_departure_journal(const gc::PlayerId previous, const gc::PlanetId planet) {
    std::vector<std::uint8_t> bytes{op_planet_departure};
    put(bytes, previous, 4); put(bytes, planet, 8);
    return bytes;
}
std::vector<std::uint8_t> story_planet_faction_journal(const gc::PlayerId player, const gc::PlanetId planet) {
    std::vector<std::uint8_t> bytes{op_planet_faction};
    put(bytes, player, 4); put(bytes, planet, 8);
    return bytes;
}

core::Result<void> bind_story_rewards(GameSession& game, const CampaignSetupPlan& plan, const data::galactic::GalacticData& data,
    std::vector<std::string> black_market_items) {
    auto state = std::make_shared<Rewards>(Rewards{plan, {}, {}, {}, std::move(black_market_items), {},
        game.ai_control_switch_slot(), game.reward_conquest_handler(), game.reward_group_end_handler()});
    for (const auto& binding : plan.type_bindings()) state->types.emplace(upper(binding.original_type), binding.id);
    for (const auto& location : plan.locations()) {
        if (!location.planet) continue;
        const auto key = upper(location.original_type);
        const auto at = state->planets.find(key);
        if (at == state->planets.end()) state->planets.emplace(key, location.planet->id);
        else at->second = std::min(at->second, location.planet->id); // WST-40: the first instance
    }
    // Without a construction listener the start tells its orbit links only, which install_story has collected.
    if (game.story_engine() && game.galaxy().story_hears_constructions()) game.set_story_start(starting_creation_notices(plan, data, game.galaxy()));
    if (const auto* side = data.constant("Good_Side_Name")) state->good_side = std::string(trimmed(side->text));
    game.set_story_rewards([state](gc::GalacticSession& world, const st::Triggered& record, const sim::PartitionExecutor& executor) {
        return state->apply(world, record, executor);
    });
    return game.configure_native_replay_owners([state](gc::GalacticSession& world) {
        world.set_script_conquest_replay(
            [state](const auto& owner, auto service, const auto& tell) {
                return state->deliver(owner, service, tell);
            }, [state] { return !state->transfers.empty(); });
        world.set_script_technology_rule([state](const gc::GalacticSession& owner, const gc::GalacticSession::ScriptTechnologyCall& call) {
            return state->script_technology(owner, call);
        });
        world.set_native_effect_replayer(gc::NativeEffectKind::story_reward,
            [state](gc::GalacticSession& owner, const gc::NativeEffect& effect, const sim::PartitionExecutor& executor) {
                return state->replay(owner, effect, executor);
            });
        return core::Result<void>::success();
    });
}

} // namespace eawr::campaign
