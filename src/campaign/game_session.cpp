#include "campaign_battle_globals.hpp"
#include "game_session_impl.hpp"
#include "eawr/core/text.hpp"
#include "story_battle.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "story_tray.hpp"
#include "game_session_diagnostic.hpp"
#include "eawr/campaign/story_gui_request.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/trace_file.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/script/authoritative/tray_api.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/decimal.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "battle_return_internal.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <span>
#include <sstream>
#include <algorithm>
#include <set>
#include <exception>
#include <map>
#include <mutex>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace eawr::campaign {
using game_session_detail::fail;
namespace galactic = sim::galactic;
namespace tactical = sim::tactical;
namespace authoritative = script::authoritative;
namespace {
std::string corruption_name(galactic::corruption_fixture::Type type) {
    const std::array<std::string_view, 9> names{"CORRUPTION_NONE", "CORRUPTION_INTIMIDATION", "CORRUPTION_PIRACY", "CORRUPTION_KIDNAPPING", "CORRUPTION_RACKETEERING", "CORRUPTION_CORRUPT_MILITIA", "CORRUPTION_BRIBERY", "CORRUPTION_BLACK_MARKET", "CORRUPTION_BONDED_CITIZENS"};
    return std::string(names[static_cast<std::size_t>(type)]);
}
} // namespace

std::uint64_t child_seed(const std::uint64_t seed, const sim::EntityId conflict) {
    std::vector<std::uint8_t> bytes;
    put(bytes, seed, 8); put(bytes, conflict, 8);
    const auto digest = core::sha256(bytes);
    std::uint64_t result{};
    for (std::size_t i = 0; i < 8; ++i) result |= static_cast<std::uint64_t>(digest[i]) << (8U * i);
    return result;
}
namespace game_session_detail {
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, const std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) { bytes.push_back(static_cast<std::uint8_t>(value & 255U)); value >>= 8U; }
}
void overwrite(std::vector<std::uint8_t>& bytes, const std::size_t offset, std::uint64_t value, const std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) { bytes[offset + i] = static_cast<std::uint8_t>(value & 255U); value >>= 8U; }
}
void put_digest(std::vector<std::uint8_t>& bytes, const std::string& digest) {
    const auto nibble = [](const char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i < digest.size(); i += 2)
        bytes.push_back(static_cast<std::uint8_t>((nibble(digest[i]) << 4) | nibble(digest[i + 1])));
}
core::Result<std::string> conflict_hash(const ConflictRecord& record) {
    tactical::TacticalReplay replay; replay.setup = record.tactical;
    auto setup = tactical::write_replay(replay);
    if (!setup) return core::Result<std::string>::failure(setup.error());
    std::vector<std::uint8_t> bytes;
    const auto scalar = [&](const auto value) { put(bytes, value, 8); };
    const auto flag = [&](const bool value) { put(bytes, value ? 1 : 0, 1); };
    const auto blob = [&](const auto& value) {
        scalar(value.size()); bytes.insert(bytes.end(), value.begin(), value.end());
    };
    scalar(record.id); flag(record.layer == BattleLayer::land); scalar(record.planet);
    scalar(record.invader); scalar(record.defender);
    flag(record.raid); flag(record.corruption_mission); flag(record.tutorial); flag(record.ai_tactical_credits); scalar(record.corruption_request);
    scalar(record.forces.size());
    for (const auto& force : record.forces) {
        scalar(force.id); scalar(force.type); scalar(force.owner); scalar(force.parent);
        scalar(static_cast<unsigned>(force.role)); scalar(force.tactical_type); scalar(force.carrier); scalar(force.purchase_type);
        flag(force.destroy_after_tactical); flag(force.hero);
    }
    scalar(record.seats.size());
    for (const auto& seat : record.seats) { scalar(seat.seat.value); scalar(seat.player); }
    scalar(record.station); scalar(record.superweapon); scalar(record.station_owner); scalar(record.station_type);
    scalar(record.station_level); scalar(record.terrain_index);
    scalar(record.structure_markers.size());
    for (const auto& [id, marker] : record.structure_markers) { scalar(id); scalar(marker); }
    scalar(record.upgrades.size());
    for (const auto& row : record.upgrades) { scalar(row.type); scalar(row.holder); scalar(row.owner); }
    blob(record.map_identity); blob(record.story_plot); blob(record.linked_mission_options); blob(setup.value());
    return core::Result<std::string>::success(core::sha256_hex(bytes));
}
bool native_oracle_requested() {
    static const bool requested = [] {
#ifdef _MSC_VER
        char* option{}; std::size_t length{};
        const bool set = _dupenv_s(&option, &length, "EAWR_GALACTIC_NATIVE_ORACLE") == 0 && option && *option;
        std::free(option); return set;
#else
        const auto* option = std::getenv("EAWR_GALACTIC_NATIVE_ORACLE"); return option && *option;
#endif
    }();
    return requested;
}
std::string combined_hash(const std::string& galaxy, const std::string& world,
    const std::string& scripts, const std::string& context) {
    // ADR-014: coordinator-reserved domain followed by four raw digests.
    constexpr std::string_view domain = "eawr-game-state-v1";
    std::vector<std::uint8_t> bytes(domain.begin(), domain.end());
    for (const auto* digest : {&galaxy, &world, &scripts, &context}) put_digest(bytes, *digest);
    return core::sha256_hex(bytes);
}
} // namespace game_session_detail

GameSession::Impl::Impl(galactic::GalacticSession session) : galaxy(std::move(session)) {
    layer(BattleLayer::land).services.tactical_refusal = "land tactical provider is unavailable";
    // WGM-187: bind a stateless return writer for automatic and future land children.
    layer(BattleLayer::land).services.apply = [](auto& world, const auto& conflict, const auto& result) {
        return world.fix_tactical_built_structures(conflict.planet, result.winner);
    };
    galaxy.defer_victory_tail(galaxy.setup().victory.has_value());
    // A multiplayer observer is local presentation, never synchronized policy.
    interactive_seat = galaxy.multiplayer() ? galactic::SeatId{} : galaxy.setup().interactive_seat;
}

core::Result<void> GameSession::Impl::update_galaxy_timeline(const std::optional<galactic::PlayerEconomySetup>& inputs) {
    // Missing tech owner is a named seam, never an invented zero input list.
    if (!inputs) return core::Result<void>::success();
    // WGA-378: the original only asserts 0..5 here and stores the value; a session is never stopped for it (#10793).
    std::int64_t value{};
    for (const auto& row : inputs->players) value = std::max(value, row.current_tech);
    timelines->galaxy.value = static_cast<std::int32_t>(value);
    timelines->galaxy.completed_tick = tick + 1;
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::update_child_timeline() {
    if (!child || !timelines->child) return fail<void>("WGA-380: missing active child mode");
    timelines->child->completed_tick = tick + 1;
    const auto global_snapshot = world().snapshot();
    if (!child_tech) {
        // WGA-390..399: this is the shared canonical player-tech owner,
        // not the child purchasing roster or the parent's timeline scalar.
        // Missing tech ownership remains a named seam, never a zero row.
        const auto& tech = global_snapshot->player_economy();
        if (!tech) {
            timelines->child_slot->snapshot = *timelines->child;
            return core::Result<void>::success();
        }
        const auto players = global_snapshot->players();
        if (tech->players.size() != players.size()) return fail<void>("WGA-399: incomplete shared player tech");
        std::int64_t value{};
        for (std::size_t i = 0; i < players.size(); ++i) {
            if (tech->players[i].player != players[i].player_id) return fail<void>("WGA-391: shared tech index mismatch");
            value = std::max(value, tech->players[i].current_tech);
        }
        timelines->child->value = static_cast<std::int32_t>(value);
        timelines->child_slot->snapshot = *timelines->child;
        return core::Result<void>::success();
    }
    const auto players = global_snapshot->players();
    auto inputs = child_tech(timelines->child->mode, players);
    if (!inputs) return core::Result<void>::failure(inputs.error());
    if (inputs.value().size() != players.size())
        return fail<void>("WGA-377: incomplete global current player tech list");
    std::int64_t value{};
    for (const auto tech : inputs.value()) value = std::max(value, tech);
    timelines->child->value = static_cast<std::int32_t>(value);
    timelines->child->completed_tick = tick + 1;
    timelines->child_slot->snapshot = *timelines->child;
    return core::Result<void>::success();
}

std::string GameSession::Impl::with_timeline(const std::string& base, const TimelinePublication& publication, bool ai_sync) {
    constexpr std::string_view domain = "eawr-mode-timeline-v1";
    std::vector<std::uint8_t> bytes(domain.begin(), domain.end()); put_digest(bytes, base);
    put(bytes, static_cast<std::uint32_t>(publication.galaxy.value), 4);
    const auto append = [&](const auto& row) {
        put(bytes, row ? 1 : 0, 1);
        if (row) { put(bytes, row->mode.conflict, 8); put(bytes, row->completed_tick, 8); put(bytes, static_cast<std::uint32_t>(row->value), 4); }
    };
    append(publication.child); append(publication.historical);
    auto digest = core::sha256_hex(bytes);
    // Fixed 64 lowercase hex characters: EA/galactic domain 47, sync ABI 0101.
    if (ai_sync) digest.replace(0, 8, "ea470101");
    return digest;
}

std::optional<std::uint64_t> GameSession::Impl::replayed_reward() const {
    return story_reward_of_repeated_effect(world().repeated_native_effects());
}
core::Result<void> GameSession::Impl::tell_reward_notices(std::span<HeldStoryNotice> notices) {
    for (auto& row : notices) {
        if (row.landing) {
            if (auto told = story_landing(*row.landing); !told) return core::Result<void>::failure(told.error());
        } else if (auto told = row.notice ? story_notice(std::move(*row.notice)) : tech_assigned(row.player, row.tech, row.tech); !told) return told;
    }
    return core::Result<void>::success();
}

// WST-118: a landing order asks the plots first, in the original's order: for each landing transport, whether an armed
// LINK_TACTICAL deploy or land-on event takes the landing over (for the type it represents, and the deploy events for
// each type it carries), then the transport is reported as landed (STORY_LAND_ON with its fleet, STORY_DEPLOY for the
// named hero it represents and each named hero it carries). When no transport was taken over, the planet alone is asked:
// a match refuses the invasion (STORY_INVASION_BOUNCED).
core::Result<bool> GameSession::Impl::story_landing(const galactic::GalacticSession::LandingStoryNotice& landing) {
    namespace st = galactic::story;
    if (const auto reward = replayed_reward()) { // the recording holds the answer (operation 7); the plots hear the landing with the reward
        reward_notices[*reward].replayed.push_back({std::nullopt, {}, {}, landing});
        return core::Result<bool>::success(false);
    }
    if (scripts && !reconstructing_native_notices)
        if (auto order = answered_scripted_invasion(world().repeated_native_effects())) { // so does operation 8; its script runs later
            script_landings.push_back({world().completed_tick(), order->planet, std::move(order->transports), landing});
            return core::Result<bool>::success(false);
        }
    const auto at = story_planets.find(landing.planet);
    if (at == story_planets.end() || !story_engine) return core::Result<bool>::success(false);
    const auto& planet = at->second;
    const auto& engine = *story_engine;
    const auto name_of = [&](const galactic::TypeId type) {
        const auto known = story_types.find(type);
        return known == story_types.end() ? std::string{} : known->second;
    };
    st::Fleet fleet;
    fleet.owner = landing.owner; fleet.direct_members = landing.direct_members;
    for (const auto type : landing.fleet_types) if (auto name = name_of(type); !name.empty()) fleet.types.push_back(std::move(name));
    const auto send = [&](const st::Travel kind, std::optional<std::string> hero) {
        return story_notice({std::nullopt, st::TravelNotice{kind, planet, fleet, std::move(hero)}, 0, 0, landing.planet});
    };
    bool taken = false;
    for (const auto& transport : landing.transports) {
        const auto represented = name_of(transport.represented);
        const bool named = story_heroes.count(transport.represented) != 0;
        if (engine.landing_blocked(planet, represented, !named)) taken = true;
        for (const auto type : transport.carried)
            if (const auto name = name_of(type); !name.empty() && engine.landing_blocked(planet, name, false)) taken = true;
        if (auto told = send(st::Travel::land, std::nullopt); !told) return core::Result<bool>::failure(told.error());
        if (named && !represented.empty())
            if (auto told = send(st::Travel::deploy_hero, represented); !told) return core::Result<bool>::failure(told.error());
        for (const auto type : transport.carried) {
            if (story_heroes.count(type) == 0) continue;
            if (auto told = send(st::Travel::deploy_hero, name_of(type)); !told) return core::Result<bool>::failure(told.error());
        }
    }
    if (!taken && engine.landing_blocked(planet, std::nullopt, true)) {
        if (auto told = send(st::Travel::invasion_bounced, std::nullopt); !told) return core::Result<bool>::failure(told.error());
        return core::Result<bool>::success(true);
    }
    return core::Result<bool>::success(taken);
}

core::Result<bool> GameSession::Impl::repeat_script_landing(const galactic::PlanetId planet, const std::span<const sim::EntityId> transports) {
    if (!repeats_recording()) return core::Result<bool>::success(false);
    pass_repeated_invasion(world(), planet, transports);
    const auto held = std::find_if(script_landings.begin(), script_landings.end(),
        [&](const auto& row) { return row.frontier == world().completed_tick() && row.planet == planet && std::ranges::equal(row.transports, transports); });
    if (held == script_landings.end()) return core::Result<bool>::success(true);
    const auto landing = std::move(held->landing);
    script_landings.erase(held);
    if (auto told = story_landing(landing); !told) return told;
    return core::Result<bool>::success(true);
}
core::Result<void> GameSession::Impl::tell_script_landings(const bool all) {
    const auto waiting = std::stable_partition(script_landings.begin(), script_landings.end(),
        [&](const auto& row) { return all || row.frontier < world().completed_tick(); });
    const std::vector<HeldScriptLanding> due(std::make_move_iterator(script_landings.begin()), std::make_move_iterator(waiting));
    script_landings.erase(script_landings.begin(), waiting);
    for (const auto& row : due)
        if (auto told = story_landing(row.landing); !told) return core::Result<void>::failure(told.error());
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::story_notice(GameStoryNotice notice) {
    if (const auto reward = replayed_reward()) {
        reward_notices[*reward].replayed.push_back({std::move(notice), {}, {}});
        return core::Result<void>::success();
    }
    world().note_story_notice();
    world().note_native_output_published(); // notice history and plot notification are already published output
    story_notices.push_back(std::move(notice));
    // The plot engine rebuilds its state from the same notices when a session is reconstructed, so it
    // sees them even while the UI handler is held back.
    if (story_engine) {
        const auto& stored = story_notices.back();
        if (auto told = story_engine->notify(stored.player, stored.payload); !told) return told;
        if (reconstructing_native_notices) static_cast<void>(story_engine->take_script_calls()); // the scripts are restored, not called again
    }
    if (story_handler && !reconstructing_native_notices) {
        world().note_native_output_published();
        return story_handler(story_notices.back());
    }
    return core::Result<void>::success();
}

// Whoever acts, every active plot hears STORY_LAND_ON, which names no fleet, and then STORY_DEPLOY.
core::Result<void> GameSession::Impl::story_hero_landed(const galactic::PlayerId player, const galactic::PlanetId planet, std::string hero) {
    const auto name = story_planets.find(planet);
    galactic::story::TravelNotice landed;
    landed.kind = galactic::story::Travel::land;
    landed.planet = name == story_planets.end() ? std::string{} : name->second;
    landed.fleet.owner = player; landed.fleet.absent = true;
    if (auto told = story_notice({std::nullopt, landed, 0, 0, planet}); !told || hero.empty()) return told;
    landed.kind = galactic::story::Travel::deploy_hero; landed.hero = std::move(hero);
    return story_notice({std::nullopt, std::move(landed), 0, 0, planet});
}

namespace {
[[nodiscard]] bool is_objective_reward(std::string_view type) noexcept {
    return type == "ADD_OBJECTIVE" || type == "REMOVE_OBJECTIVE" || type == "OBJECTIVE_COMPLETE" || type == "OBJECTIVE_FAILED"
        || type == "UPDATE_OBJECTIVE" || type == "REMOVE_ALL_OBJECTIVES" || type == "ENABLE_OBJECTIVE_DISPLAY";
}
[[nodiscard]] std::string trimmed_token(const galactic::story::Triggered& record, std::size_t slot) {
    if (slot >= record.reward_params.size() || record.reward_params[slot].empty()) return {};
    return core::trim(record.reward_params[slot].front());
}
} // namespace

// How many drains of rewards that other rewards cause may nest (speech kills, WST-109; orbit links, WST-31; other notices, WST-20)
// before the rest waits for the enclosing drain.
constexpr unsigned max_nested_reward_drains = 8;

core::Result<void> GameSession::Impl::story_fleet_notice(const galactic::GalacticSession::FleetStoryNotice& arrival,
    const std::optional<unsigned> drain) {
    using Link = galactic::GalacticSession::FleetStoryNotice;
    const auto name = story_planets.find(arrival.planet);
    galactic::story::TravelNotice notice;
    notice.kind = arrival.kind == Link::Kind::arrived ? galactic::story::Travel::enter : galactic::story::Travel::fleet_bounced;
    notice.planet = name == story_planets.end() ? std::string{} : name->second;
    notice.fleet.owner = arrival.owner; notice.fleet.stealth = arrival.stealth; notice.fleet.direct_members = arrival.direct_members;
    if (arrival.cyclic) { // reported once, with the next step's diagnostics
        std::string text = "a fleet's contents form a containment cycle (malformed data); the story saw each object once";
        if (story_reported.insert(text).second) story_notes.push_back(std::move(text));
    }
    std::vector<std::string> heroes; // STORY_MOVE: once per hero type; arrival.types is sorted and unique, so ascending id
    for (const auto type : arrival.types) {
        const auto known = story_types.find(type);
        if (known == story_types.end()) continue;
        notice.fleet.types.push_back(known->second);
        if (arrival.kind == Link::Kind::arrived && story_heroes.count(type) != 0) heroes.push_back(known->second);
    }
    const auto tell = [&](galactic::story::TravelNotice told) -> core::Result<void> {
        if (auto done = story_notice({std::nullopt, std::move(told), 0, 0, arrival.planet}); !done) return done;
        return drain && *drain < max_nested_reward_drains ? apply_story_rewards(*drain + 1) : core::Result<void>::success();
    };
    auto moves = galactic::story::hero_moves(notice, heroes);
    if (auto done = tell(std::move(notice)); !done) return done;
    for (auto& moved : moves) if (auto done = tell(std::move(moved)); !done) return done;
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::story_construct_notice(const galactic::GalacticSession::ConstructStoryNotice& built) {
    const auto name = story_planets.find(built.planet);
    const auto type = story_types.find(built.type);
    galactic::story::EconomyNotice notice;
    const bool level = built.kind == galactic::GalacticSession::ConstructStoryNotice::Kind::base_level;
    notice.kind = level ? galactic::story::Economy::construct_level : galactic::story::Economy::construct;
    notice.value = level ? built.level : 1;
    notice.type = type == story_types.end() ? std::string{} : type->second;
    notice.planet = name == story_planets.end() ? std::string{} : name->second;
    notice.base = built.space ? galactic::story::BaseKind::space : galactic::story::BaseKind::ground;
    notice.object_owner = built.owner;
    return story_notice({std::nullopt, std::move(notice), 0, 0, built.planet});
}

core::Result<void> GameSession::Impl::story_creation_notice(const galactic::GalacticSession::StoryCreationNotice& notice,
    const std::optional<unsigned> drain) {
    if (const auto* link = std::get_if<galactic::GalacticSession::FleetStoryNotice>(&notice)) return story_fleet_notice(*link, drain);
    if (auto told = story_construct_notice(std::get<galactic::GalacticSession::ConstructStoryNotice>(notice)); !told) return told;
    return drain && *drain < max_nested_reward_drains ? apply_story_rewards(*drain + 1) : core::Result<void>::success();
}

// The engine's queue is applied only here, at the end of the galaxy step's story service, never from inside a notice
// (the world is mid-service then). A reward can notify the engine again (a tech change), so the queue is drained until
// it is empty. A record already refused, or run by the engine itself, is only published. `depth` counts the speech kills,
// orbit links and other notices of rewards this drain runs inside (story_speech_request, story_fleet_notice).
core::Result<void> GameSession::Impl::apply_story_rewards(const unsigned depth) {
    constexpr unsigned max_rounds = 64;
    for (unsigned round = 0; round < max_rounds; ++round) {
        if (auto forwarded = forward_story_calls(); !forwarded) return forwarded;
        auto batch = story_engine->take_triggered();
        if (batch.empty()) {
            if (depth == 0) { clicked_triggers.clear(); movie_end_triggers = {}; } // a nested drain leaves the outer batch's rows
            return core::Result<void>::success();
        }
        const bool replaying = repeats_recording();
        bool lock_batch = false;
        const auto finish_locks = [&] {
            if (lock_batch) { lock_batch = false; world().end_production_lock_batch(); }
        };
        try {
            for (auto& record : batch) {
                struct Running { // WST-20: the notices this reward causes are its own
                    galactic::story::Engine* engine;
                    Running(galactic::story::Engine& value, const galactic::story::Triggered& reward)
                        : engine(galactic::story::reward_tells_at_once(reward.reward_type) ? &value : nullptr) {
                        if (engine) engine->begin_reward(reward.sequence);
                    }
                    ~Running() { if (engine) engine->end_reward(); }
                } running(*story_engine, record);
                const auto triggered = story_engine->triggered_sequence();
                const auto effects = world().native_effects().size();
                const bool lock_reward = !record.engine_applied && record.refusal.empty() && !replaying
                    && (record.reward_type == "LOCK_UNIT" || record.reward_type == "BUILDABLE_UNIT") && story_rewards && executor;
                if (lock_reward && !lock_batch) { world().begin_production_lock_batch(); lock_batch = true; }
                else if (!lock_reward) finish_locks();
                bool declined = false;
                if (record.engine_applied) record.outcome = "applied by the engine";
                else if (!record.refusal.empty()) record.outcome = "refused: " + record.refusal; // already diagnosed by the engine
                else if (record.reward_type.empty()) record.outcome = "no reward";
                else if (is_objective_reward(record.reward_type)) declined = !story_objective_request(record); // WST-47/65/66: story state, applied in a replay too like the holocron goals
                else if (record.reward_type == "STORY_GOAL_COMPLETED" || record.reward_type == "REMOVE_STORY_GOAL")
                    declined = !story_goal_request(record); // WST-47/58/68: holocron goal state, applied in a replay too
                else if (record.reward_type == "FORCE_CLICK_GUI" && galactic::is_pause_control(record.reward_params[0].empty() ? std::string_view{} : std::string_view{record.reward_params[0].front()}))
                    declined = !story_pause_request(record, replaying); // #7826: the session's own clock change, in a replay too
                else if (record.reward_type == "VICTORY" || record.reward_type == "ENABLE_VICTORY") {
                    declined = !story_victory_request(record, replaying); // WST-45: the victory monitor, in a replay too
                    if (failure) { finish_locks(); return core::Result<void>::failure(*failure); }
                }
                else if (record.reward_type == "SPEECH" || record.reward_type == "MULTIMEDIA") {
                    auto spoken = story_speech_request(record, replaying, depth); // WST-108: the speech queue is story state, in a replay too
                    if (!spoken) { finish_locks(); return core::Result<void>::failure(spoken.error()); }
                    declined = !spoken.value();
                }
                else if (record.reward_type == "PAUSE_GALACTIC" || record.reward_type == "UNPAUSE_GALACTIC") {
                    // WST-49: a nesting counter, world state applied in a replay too like the pause control above.
                    const bool pause = record.reward_type == "PAUSE_GALACTIC";
                    const bool pending = admission.has_value() || (conflict_pause && !child) || summary_conflict != 0;
                    auto changed = world().story_set_pause(pause, pending);
                    declined = !changed || !changed.value();
                    record.outcome = !changed ? "refused: " + changed.error().message
                        : declined ? "refused: the galaxy has no story pause to end" : replaying ? "applied (replay)" : "applied";
                }
                else if (record.reward_type == "START_MOVIE") declined = !story_full_movie_request(record, replaying); // WST-73: the movie that plays is story state, in a replay too
                else if (record.reward_type == "LINK_TACTICAL" && galactic::story::upper(trimmed_token(record, 1)) != "SPACE") {
                    auto skipped = skip_story_mission(record); // WST-116: story state only, in a replay too
                    if (!skipped) { finish_locks(); return core::Result<void>::failure(skipped.error()); }
                    declined = !skipped.value();
                }
                else if (record.reward_type == "LINK_TACTICAL") declined = !request_story_battle(record, replaying); // WST-50
                else if (record.reward_type == "SELECT_PLANET") { // WST-38: it is a story notice too, in a replay as well
                    auto selected = story_select_planet(record, replaying);
                    if (!selected) { finish_locks(); return core::Result<void>::failure(selected.error()); }
                    declined = !selected.value();
                }
                else if (record.reward_type == "FORCE_RESPAWN") declined = !story_force_respawn(record, replaying); // WST-143: the return queue, in a replay too
                else if (replaying) {
                    record.outcome = "replayed from the native journal";
                    pass_repeated_technology_reward(world(), record, story_factions, story_types); // WST-126: its entry is not a script's
                    pass_repeated_fleet_reward(world(), record, story_planets); // #13340: nor are these
                }
                else if (record.reward_type == "LOAD_CAMPAIGN") declined = !campaign_switch_request(record); // WST-95: the host acts on it
                else if (record.reward_type == "SCREEN_TEXT") declined = !story_text_request(record); // WST-48: the HUD shows the line
                else if (record.reward_type == "COMMANDBAR_MOVIE" || record.reward_type == "STOP_COMMANDBAR_MOVIE")
                    declined = !story_movie_reward(record); // WST-48: the HUD plays the command-bar movie
                else if (record.reward_type == "FORCE_CLICK_GUI") declined = !force_click_request(record); // WST-75: the HUD owns the click
                else if (record.reward_type == "DISABLE_EVENT" || record.reward_type == "ENABLE_EVENT")
                    declined = !input_gate_request(record); // WST-136: the HUD owns the gate
                else if (record.reward_type == "FLASH_GUI" || record.reward_type == "LOCK_CONTROLS" || record.reward_type == "SCROLL_LOCK"
                    || record.reward_type == "FLASH_PLANET_GUI" || record.reward_type == "FLASH_PRODUCTION_CHOICE"
                    || record.reward_type == "HIDE_TUTORIAL_CURSOR" || record.reward_type == "POSITION_CAMERA"
                    || record.reward_type == "ZOOM_OUT" || record.reward_type == "ZOOM_IN" || record.reward_type == "ENABLE_FLEET_COMBINE"
                    || record.reward_type == "LOCK_PLANET_SELECTION" || record.reward_type == "SHOW_SPECIAL_SLOT")
                    declined = !story_hud_request(record); // WST-75, WST-76, WST-124, WST-142, WST-145, WST-147: local HUD state, never simulation state
                else if (!story_rewards || !executor) { record.outcome = "refused: no reward provider is bound"; declined = true; }
                else {
                    world().note_native_output_published();
                    auto applied = story_rewards(world(), record, *executor);
                    if (!applied) { finish_locks(); return core::Result<void>::failure(applied.error()); }
                    record.outcome = applied.value().applied ? "applied" : "refused: " + applied.value().note;
                    declined = !applied.value().applied;
                }
                auto held = reward_notices.extract(record.sequence);
                if (held) if (auto told = tell_reward_notices(held.mapped().replayed); !told) { finish_locks(); return told; }
                // WST-20/33/34: so are its payment and the starbases it cost. A reward that changed the world wrote a journal entry; an
                // unlock pays nothing, and its batch publishes the world only at its end.
                if (story_step && !lock_reward && (replaying || world().native_effects().size() != effects)) {
                    if (auto told = story_step_changes(*story_step, reward_telling | record.sequence,
                            held ? &held.mapped() : nullptr); !told) {
                        finish_locks(); return core::Result<void>::failure(told.error());
                    }
                }
                // WST-20: what the reward's notices triggered runs inside it, before the next reward.
                if (running.engine && story_engine->triggered_sequence() != triggered && depth < max_nested_reward_drains) {
                    finish_locks();
                    if (auto nested = apply_story_rewards(depth + 1); !nested) return nested;
                }
                if (const auto links = world().take_reward_links(record.sequence); !links.empty()) { // WST-31/33, in a replay too
                    finish_locks();
                    for (const auto& link : links) if (auto told = story_creation_notice(link, depth); !told) return told;
                }
                if (declined && record.reward_type == "LOAD_CAMPAIGN") { // a script warning, once per reason
                    auto text = campaign_switch_warning(record.outcome.substr(std::string_view("refused: ").size()));
                    if (story_reported.insert(text).second) script_warnings.push_back(std::move(text));
                } else if (declined) { // once per reward type and reason, not once per event
                    auto text = record.reward_type + " not applied: " + record.outcome.substr(std::string_view("refused: ").size());
                    if (story_reported.insert(text).second) story_notes.push_back(std::move(text));
                }
                world().note_native_output_published(); // dialog/triggered reports leave this story phase
                if (!record.dialog.empty()) {
                    finish_locks(); // Dialog callbacks observe the preceding rewards.
                    apply_story_dialog(record); // WST-20 (6): the dialog follows the reward
                }
                story_triggers.push_back(std::move(record));
            }
            finish_locks();
        } catch (...) { finish_locks(); throw; }
    }
    story_notes.push_back("reward chain exceeds " + std::to_string(max_rounds) + " rounds; the rest waits for the next step");
    return core::Result<void>::success();
}

namespace {
class StoryPresentationQueue final : public galactic::story::PresentationSink {
public:
    explicit StoryPresentationQueue(std::vector<galactic::story::PresentationEvent>& events) : events_(events) {}
    void receive(const galactic::story::PresentationEvent& event) override { events_.push_back(event); }
private:
    std::vector<galactic::story::PresentationEvent>& events_;
};
} // namespace

// WST-58: a triggered event with a Story_Dialog adds a holocron goal for the plot's owner. Whether the summary is
// already open is the local renderer's fact, so quiet requests defer refresh versus flash to that local state.
// In the quiet branch the local presentation gives the advisor its own faction's transmission line and mission-added sound.
void GameSession::Impl::apply_story_dialog(const galactic::story::Triggered& record) {
    namespace st = galactic::story;
    auto at = story_goals.try_emplace(record.owner, record.owner).first;
    StoryPresentationQueue queue(story_presentation);
    st::LocalPresentation local; local.defer_summary_state = true;
    static_cast<void>(at->second.dialog(st::Dialog{record.dialog, record.variable, record.tag, record.chapter, record.popup, record.sound,
        record.remove_after_viewed, record.subplot, record.event}, local, queue));
}

// WST-95: LOAD_CAMPAIGN (Reward_Param1 campaign, 2 side, 3 difficulty, 4 technology marker) only records the request. The
// session never restarts itself: the request leaves in the step's output and the host settles it between ticks. A
// multiplayer game refuses the reward; a request already pending keeps the first one.
bool GameSession::Impl::campaign_switch_request(galactic::story::Triggered& record) {
    if (world().multiplayer()) {
        record.outcome = "refused: a multiplayer game cannot switch campaigns";
        return false;
    }
    if (campaign_switch) {
        record.outcome = "refused: a switch to campaign " + campaign_switch->campaign + " is already pending";
        return false;
    }
    CampaignSwitchRequest request;
    request.campaign = trimmed_token(record, 0);
    request.side = trimmed_token(record, 1);
    request.difficulty = trimmed_token(record, 2);
    request.tech = trimmed_token(record, 3);
    request.tick = tick + 1;
    if (request.campaign.empty()) {
        record.outcome = "refused: the reward names no campaign (Reward_Param1)";
        return false;
    }
    if (request.side.empty()) {
        record.outcome = "refused: the reward names no faction index (Reward_Param2)";
        return false;
    }
    campaign_switch = request;
    campaign_switch_fresh = std::move(request);
    record.outcome = "applied";
    return true;
}

// WST-136: DISABLE_EVENT and ENABLE_EVENT switch an input kind (parameter 1) for one component (parameter 2, may be empty).
// The gate is the local HUD's: like a forced click it is a presentation event for the plot owner's seat, never saved,
// hashed or simulated. Without a kind nothing happens.
bool GameSession::Impl::input_gate_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    const auto token = [&](const std::size_t index) {
        return record.reward_params[index].empty() ? std::string{} : core::trim(record.reward_params[index].front());
    };
    auto kind = token(0);
    auto component = token(1);
    if (kind.empty() || component.size() > galactic::max_gui_component_name) {
        record.outcome = "refused: " + record.reward_type + " needs an input kind as parameter 1";
        return false;
    }
    story_presentation.push_back({record.owner,
        st::ConsumerRequest{st::Consumer::gui, record.reward_type, {std::move(kind), std::move(component)}}});
    record.outcome = "applied";
    return true;
}

// WST-49/75: FORCE_CLICK_GUI names one HUD component (parameter 1). The click itself belongs to the local HUD, which
// presses its own authored control and so sends the click on the seat's command stream like a human press; here the
// request becomes a presentation event for the plot owner's seat. Local rendering input only: never saved, hashed or
// replayed (a replayed step carries the clicks in its command stream already). A request without a component is refused.
bool GameSession::Impl::force_click_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    std::string component;
    if (!record.reward_params[0].empty()) component = core::trim(record.reward_params[0].front());
    if (component.empty() || component.size() > galactic::max_gui_component_name) {
        record.outcome = "refused: FORCE_CLICK_GUI needs one component name as parameter 1";
        return false;
    }
    std::vector<std::string> parameters{std::move(component)};
    // #10521: a press that a click caused is for the clicking seat's screen only, whoever owns the plot; other seats keep theirs.
    for (const auto& clicked : clicked_triggers)
        if (record.sequence > clicked.after && record.sequence <= clicked.through) {
            parameters.push_back(std::to_string(clicked.seat));
            break;
        }
    story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::gui, "FORCE_CLICK_GUI", std::move(parameters)}});
    record.outcome = "applied";
    return true;
}

// #7826: FORCE_CLICK_GUI on the play/pause control. The story engine runs at the agreed tick on every peer, so the
// clock change is applied here, by the session, instead of by a pause command from a seat: no seat debounce meets or
// restarts, and no client can send the exemption. It is world state (the pause depth), so a replay applies it too; the HUD
// gets no press for it and follows the agreed clock.
bool GameSession::Impl::story_pause_request(galactic::story::Triggered& record, const bool replaying) {
    // #7798: a pending battle owns the last pause level until the player decides (a seat's resume is refused the same way).
    // A story toggle at that level is refused: under a prompt the toggle can only be a resume, so a script's unpause +
    // re-pause dance is a no-op (nothing unpauses the galaxy and no pause level is left behind once the prompt is decided).
    // The same holds for an open battle summary (a human resume is refused there too, single player included).
    if (world().clock().pause_depth <= 1 && ((conflict_pause && !child) || summary_conflict != 0)) {
        record.outcome = summary_conflict != 0 ? "refused: an open battle summary keeps the galaxy paused until it is acknowledged"
                                                : "refused: a pending battle keeps the galaxy paused until it is decided";
        return false;
    }
    const bool pending = admission.has_value() || summary_conflict != 0;
    if (auto toggled = world().story_toggle_pause(pending); !toggled) { record.outcome = "refused: " + toggled.error().message; return false; }
    record.outcome = replaying ? "applied (replay)" : "applied";
    return true;
}

// WST-45, WGS-172..174: a galactic plot's VICTORY (1 faction, 2 suppress text) and ENABLE_VICTORY (1: 0 adds a victory wait,
// non-zero removes one) act on the campaign's victory monitor. The countdown starts at the tick the plot decides, so a replay
// applies the reward at the same place in the story pass instead of from the journal, like the pause control above.
bool GameSession::Impl::story_victory_request(galactic::story::Triggered& record, const bool replaying) {
    namespace st = galactic::story;
    if (!executor) { record.outcome = "refused: no reward provider is bound"; return false; }
    // The original reads the leading integer; text without one is zero.
    const auto number = [&](const std::size_t slot) {
        const auto text = trimmed_token(record, slot);
        int value = 0;
        static_cast<void>(std::from_chars(text.data(), text.data() + text.size(), value));
        return value;
    };
    const st::Reward reward = record.reward_type == "VICTORY" ? st::Reward{st::VictoryReward{trimmed_token(record, 0), number(1) != 0}}
        : st::Reward{st::VictoryWaitReward{number(0) != 0, !trimmed_token(record, 0).empty()}};
    const auto result = apply_victory_reward(reward, *executor);
    if (result.status == st::RewardStatus::applied) { record.outcome = replaying ? "applied (replay)" : "applied"; return true; }
    record.outcome = "refused: " + (result.diagnostic.empty() ? std::string("the parameter is empty (WGS-173/174)") : result.diagnostic);
    return false;
}

// WST-47/65/66: the objective rewards change the plot owner's objective list (story state: saved in the owner tail,
// outside the state digest like the holocron goals). Parameter 1 is the text identity (UPDATE_OBJECTIVE: 1 old, 2 new);
// ENABLE_OBJECTIVE_DISPLAY: empty shows, integer zero hides, any other integer shows. A missing identity is refused with
// the reason (the original does nothing); an identity that matches no entry changes nothing and is not an error.
bool GameSession::Impl::story_objective_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    st::ObjectiveReward reward;
    const auto& type = record.reward_type;
    const auto first = trimmed_token(record, 0);
    if (type == "ADD_OBJECTIVE") { reward.action = st::ObjectiveAction::add; reward.objective.text_id = first; } // append, suggestion false
    else if (type == "REMOVE_OBJECTIVE") { reward.action = st::ObjectiveAction::remove; reward.identity = first; }
    else if (type == "OBJECTIVE_COMPLETE") { reward.action = st::ObjectiveAction::complete; reward.identity = first; }
    else if (type == "OBJECTIVE_FAILED") { reward.action = st::ObjectiveAction::fail; reward.identity = first; }
    else if (type == "UPDATE_OBJECTIVE") {
        reward.action = st::ObjectiveAction::replace; reward.identity = first; reward.objective.text_id = trimmed_token(record, 1);
        if (reward.objective.text_id.empty()) { record.outcome = "refused: UPDATE_OBJECTIVE needs the new identity as parameter 2"; return false; }
    } else if (type == "REMOVE_ALL_OBJECTIVES") reward.action = st::ObjectiveAction::remove_all;
    else {
        reward.action = st::ObjectiveAction::display;
        if (!first.empty()) {
            std::int64_t value{};
            const auto* end = first.data() + first.size();
            const auto* begin = first.data() + (first.front() == '+' ? 1 : 0);
            const auto [stop, error] = std::from_chars(begin, end, value);
            if (error != std::errc{} || stop != end) { record.outcome = "refused: ENABLE_OBJECTIVE_DISPLAY needs an integer or nothing as parameter 1"; return false; }
            reward.visible = value != 0;
        }
    }
    if (reward.action != st::ObjectiveAction::remove_all && reward.action != st::ObjectiveAction::display && first.empty()) {
        record.outcome = "refused: " + type + " needs a text identity as parameter 1";
        return false;
    }
    auto at = story_goals.try_emplace(record.owner, record.owner).first;
    StoryPresentationQueue queue(story_presentation);
    record.outcome = at->second.apply(reward, queue) ? "applied" : "applied: no objective matched";
    return true;
}

// WST-47/58/68: STORY_GOAL_COMPLETED marks the plot owner's holocron goal with the tag in parameter 1 completed (it is kept and
// moves to the Completed tab); REMOVE_STORY_GOAL deletes it. The first exact tag match from the newest goal is used; a tag that
// matches nothing changes nothing and is not an error (the original does nothing). An empty tag is refused with the reason.
bool GameSession::Impl::story_goal_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    const auto tag = trimmed_token(record, 0);
    if (tag.empty()) { record.outcome = "refused: " + record.reward_type + " needs a goal tag as parameter 1"; return false; }
    st::GoalReward reward;
    reward.action = record.reward_type == "REMOVE_STORY_GOAL" ? st::GoalAction::remove : st::GoalAction::complete;
    reward.tag = tag;
    auto at = story_goals.try_emplace(record.owner, record.owner).first;
    StoryPresentationQueue queue(story_presentation);
    record.outcome = at->second.apply(reward, queue) ? "applied" : "applied: no goal matched";
    return true;
}

// WST-48, WST-135: SCREEN_TEXT is a request to the local HUD, whoever owns the plot (local presentation, never saved,
// hashed or replayed). Positional parameters 1 text id, 2 seconds, 3 object type for the text variable, 4 any text removes the
// line, 5 teletype, 6 colour (three numbers), 7 style word; the HUD reads them, empty ones keep their defaults.
bool GameSession::Impl::story_text_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    std::vector<std::string> parameters;
    for (std::size_t slot = 0; slot < 7; ++slot) parameters.push_back(trimmed_token(record, slot));
    if (parameters.front().empty()) { record.outcome = "refused: SCREEN_TEXT needs a text id as parameter 1"; return false; }
    story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::text, "SCREEN_TEXT", std::move(parameters)}});
    record.outcome = "applied";
    return true;
}

// WST-74/108: SPEECH names its speech event in parameter 1. MULTIMEDIA shows the screen text of parameters 1..7 when parameter 1 is
// set (the SCREEN_TEXT request), then speaks parameter 8, then plays the command-bar movie of parameter 9 (loop flag 10). A speech
// name first kills the story's queued lines: each one is reported done at once, in queue order, and the rewards each report
// triggers run before the next report and before the new line is queued, as in the original. The queue is story state, so a
// replay applies it too; the screen text is local presentation and is not shown again in a replay.
core::Result<bool> GameSession::Impl::story_speech_request(galactic::story::Triggered& record, const bool replaying, const unsigned depth) {
    const bool multimedia = record.reward_type == "MULTIMEDIA";
    const auto name = trimmed_token(record, multimedia ? 7 : 0);
    if (!multimedia && name.empty()) {
        record.outcome = "refused: SPEECH needs a speech event name as parameter 1";
        return core::Result<bool>::success(false);
    }
    const auto note = [&](std::string text) { if (story_reported.insert(text).second) story_notes.push_back(std::move(text)); };
    if (multimedia && !trimmed_token(record, 0).empty() && !replaying) static_cast<void>(story_text_request(record));
    if (!name.empty()) {
        for (const auto& line : story_engine->kill_speech()) { // WST-109: each killed line's rewards run before the next line's
            if (auto done = story_speech_done(line); !done) return core::Result<bool>::failure(done.error());
            if (depth < max_nested_reward_drains)
                if (auto applied = apply_story_rewards(depth + 1); !applied) return core::Result<bool>::failure(applied.error());
        }
        if (!story_engine->queue_speech(record.owner, name))
            note(record.reward_type + ": speech event " + name + " is not in the speech table; it never plays or completes (WST-108)");
    }
    if (const auto movie = trimmed_token(record, 8); multimedia && !movie.empty() && !replaying)
        story_movie_request(record, movie, trimmed_token(record, 9));
    record.outcome = "applied";
    return core::Result<bool>::success(true);
}

// WST-48: the command-bar movie (the speaker's hologram) of MULTIMEDIA (parameter 9, loop flag parameter 10) and COMMANDBAR_MOVIE
// (parameter 1, loop flag parameter 2) is a HUD request: the movie plays in the command bar's movie slot, looping while the flag's
// leading number is not zero, else once, until another movie replaces it or STOP_COMMANDBAR_MOVIE ends it. Local presentation, not
// shown again in a replay.
void GameSession::Impl::story_movie_request(const galactic::story::Triggered& record, std::string movie, const std::string_view loop) {
    namespace st = galactic::story;
    const bool looping = !loop.empty() && std::strtol(std::string(loop).c_str(), nullptr, 10) != 0;
    story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::movie, "COMMANDBAR_MOVIE",
        {std::move(movie), looping ? "1" : "0"}}});
}

// WST-73: START_MOVIE's full-screen movie (parameter 1). The story waits for its end, which the presentation reports with
// StoryMovieDone, so the end is a recorded order like a finished speech line. The original stops its frame clock when a movie
// starts and lets it run again after the events of a movie's end: a movie which such an event starts plays over a running
// galaxy, any other one holds it. The presentation is told which (the request's third parameter); the live session does the
// holding. A multiplayer game plays no movie and sends no end (the original's movie start).
bool GameSession::Impl::story_full_movie_request(galactic::story::Triggered& record, const bool replaying) {
    namespace st = galactic::story;
    if (world().multiplayer()) {
        record.outcome = "refused: a multiplayer game plays no full-screen movie";
        return false;
    }
    story_engine->start_movie(record.sequence);
    const bool holds = record.sequence <= movie_end_triggers.first || record.sequence > movie_end_triggers.second;
    if (auto movie = trimmed_token(record, 0); !movie.empty() && !replaying)
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::movie, std::string(st::full_movie_request),
            {std::move(movie), std::to_string(record.sequence), holds ? "1" : "0"}}});
    record.outcome = replaying ? "applied (replay)" : "applied";
    return true;
}

// WST-39/73: the movie the story waits for ended. The rewards its events trigger run in this step's story service. The end of a
// movie that another one replaced meanwhile, or that ended before, changes nothing.
core::Result<void> GameSession::Impl::story_movie_done(const std::uint64_t movie) {
    if (!story_engine || !story_engine->finish_movie(movie)) return core::Result<void>::success();
    const auto before = story_engine->triggered_sequence();
    if (auto told = story_notice({std::nullopt, galactic::story::MovieDoneNotice{}}); !told) return told;
    movie_end_triggers = {before, story_engine->triggered_sequence()};
    return core::Result<void>::success();
}

// Nobody can report a movie's end in a game without a human seat, so it ends by itself in the step after the one that asked for it.
core::Result<void> GameSession::Impl::end_unwatched_story_movie() {
    if (!story_engine || story_engine->movie() == 0) return core::Result<void>::success();
    for (const auto& seat : world().snapshot()->seats())
        if (seat.kind == galactic::SeatKind::human && seat.active) return core::Result<void>::success();
    return story_movie_done(story_engine->movie());
}

bool GameSession::Impl::story_movie_reward(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    if (record.reward_type == "STOP_COMMANDBAR_MOVIE") {
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::movie, "STOP_COMMANDBAR_MOVIE", {}}});
        record.outcome = "applied";
        return true;
    }
    auto movie = trimmed_token(record, 0);
    if (movie.empty()) { record.outcome = "refused: COMMANDBAR_MOVIE needs a movie name as parameter 1"; return false; }
    story_movie_request(record, std::move(movie), trimmed_token(record, 1));
    record.outcome = "applied";
    return true;
}

// WST-116 (the remake's land deviation): a land mission, which the remake cannot fight yet, is played as won by `winner`, the
// story owner's side of the mission (skip_story_mission). The mission's plot runs only its winning path: its events whose reward
// is VICTORY for the winner trigger as TRIGGER_EVENT makes them (WST-46), then STORY_VICTORY for the winner is sent (WST-115). The flags the plot sets go back to the one table every
// story shares (WST-62); its other rewards are dropped. Then the battle-end screen closes (WST-114). Story state only, so a
// replay plays it too.
core::Result<void> GameSession::Impl::play_story_mission_won(const std::string& winner_faction, const std::string& file) {
    namespace st = galactic::story;
    using R = core::Result<void>;
    const auto note = [&](std::string text) { if (story_reported.insert(text).second) story_notes.push_back(std::move(text)); };
    const auto plots = file.empty() ? story_missions.end() : story_missions.find(st::upper(file));
    if (plots != story_missions.end() && !plots->second.empty()) {
        st::Player owner{};
        if (const auto at = story_config.factions.find(st::upper(winner_faction)); at != story_config.factions.end()) owner = at->second;
        for (const auto& seat : world().snapshot()->seats())
            if (seat.kind == galactic::SeatKind::human && seat.active) { owner = seat.player; break; } // loaded for the local player
        auto subplots = plots->second;
        for (auto& sub : subplots) sub.owner = owner;
        auto config = story_config;
        config.tactical_plot = true; // WST-34
        auto created = st::Engine::create(config, {{owner, file}}, std::move(subplots));
        if (!created) return R::failure(created.error());
        auto& mission = created.value();
        for (const auto& [name, value] : story_engine->state().flags) mission.set_flag(name, value);
        const auto winner = st::upper(winner_faction);
        for (const auto& sub : mission.definitions())
            for (const auto& event : sub.events)
                if (event.reward_type == "VICTORY" && !event.reward_params[0].empty() && st::upper(event.reward_params[0].front()) == winner)
                    if (auto done = mission.force_trigger(sub.name, event.name); !done) return R::failure(done.error());
        st::BattleNotice won; won.kind = st::Battle::victory; won.faction = winner_faction;
        if (auto told = mission.notify(std::nullopt, won); !told) return told;
        for (const auto& [name, value] : mission.state().flags)
            if (story_engine->flag(name) != std::optional<std::int64_t>(value)) story_engine->set_flag(name, value);
        for (const auto& row : mission.state().ability_locks) story_engine->set_ability_lock(row); // WST-41
    } else {
        note("story mission " + file + " has no loaded plot; it is played as won without the flags it would set");
    }
    note("land story missions are played as won by the story owner's side until land battles exist (WST-116)");
    pending_battle_end = true; // WST-114: the skipped screen closes at the next story service
    return core::Result<void>::success();
}

// WST-50: a LINK_TACTICAL to a space mission (1 planet, 2 SPACE, 3 attacker, 4 map, 5 defender, 6 pathfinder type, 7 plot, 8
// persistence, 9 cinematic mode, 10 fade, 11 letterbox, 12 resolution, 13 pending dialog, 14 user pathfinder) asks for one
// story battle, which the conflict tail of the next step queues (one at a time, like the original's single pending battle). A
// replay queues the recorded battle instead. Only a solo game hosts story battles.
bool GameSession::Impl::request_story_battle(galactic::story::Triggered& record, bool replaying) {
    namespace st = galactic::story;
    // The world ends its replay inside the recording's last step: a battle asked for there began after the recording ended, so it
    // waits here like a live one.
    if (replaying && world().replaying_native_effects()) { record.outcome = "applied: the recorded story battle replays"; return true; }
    const auto refuse = [&](std::string why) { record.outcome = "refused: " + std::move(why); return false; };
    if (world().multiplayer()) return refuse("a multiplayer game hosts no story battles");
    if (!story_battle_service) return refuse("no story battle service is bound");
    if (pending_story_battle) return refuse("a story battle is already pending");
    const auto planet = story_config.planets.find(st::upper(trimmed_token(record, 0)));
    const auto invader = story_config.factions.find(st::upper(trimmed_token(record, 2)));
    const auto defender = story_config.factions.find(st::upper(trimmed_token(record, 4)));
    if (planet == story_config.planets.end()) return refuse("planet " + trimmed_token(record, 0) + " is not in the galaxy");
    if (invader == story_config.factions.end() || defender == story_config.factions.end() || invader->second == defender->second)
        return refuse("the attacker and defender must be two factions of this game");
    if (trimmed_token(record, 3).empty()) return refuse("LINK_TACTICAL names no map");
    const auto flag = [&](std::size_t slot, std::uint8_t absent) -> std::uint8_t {
        const auto text = trimmed_token(record, slot);
        if (text.empty()) return absent;
        try { return static_cast<std::uint8_t>(std::stoll(text) != 0 ? 1 : 0); } catch (...) { return absent; }
    };
    std::uint8_t cinematic = 1;
    if (const auto text = trimmed_token(record, 8); text == "0") cinematic = 0; else if (text == "2") cinematic = 2;
    const auto resolution_text = st::upper(trimmed_token(record, 11));
    const std::uint8_t resolution = resolution_text == "RETREAT_PLAYER" ? 1 : resolution_text == "RETREAT_AI" ? 2 : 0;
    StoryBattleRequest request;
    request.planet = planet->second; request.invader = invader->second; request.defender = defender->second;
    request.map = trimmed_token(record, 3); request.plot = trimmed_token(record, 6);
    request.options = {1, flag(7, 0), cinematic, flag(9, 0), flag(10, 0), resolution, flag(12, 1), flag(13, 1)};
    pending_story_battle = std::move(request);
    record.outcome = "applied: the story battle at " + trimmed_token(record, 0) + " is queued";
    return true;
}

// WST-45/55: the plot of a story battle's child, made when the child is made (fresh or restored).
core::Result<std::optional<GameSession::StoryBattleHooks>> GameSession::story_battle_hooks(const ConflictRecord& record) {
    return impl_->story_battle_hooks(record);
}
std::function<core::Result<std::optional<GameSession::StoryBattleHooks>>(const ConflictRecord&)> GameSession::story_battle_hook_provider() {
    return [impl = impl_.get()](const ConflictRecord& record) { return impl->story_battle_hooks(record); }; // the session's heap state
}
core::Result<std::optional<GameSession::StoryBattleHooks>> GameSession::Impl::story_battle_hooks(const ConflictRecord& record) {
    using R = core::Result<std::optional<StoryBattleHooks>>;
    auto& impl = *this;
    StoryBattleHooks hooks;
    if (impl.battle_ai_types) hooks.switched_types = impl.battle_ai_types();
    const auto without_plot = [&] {
        if (hooks.switched_types.empty()) return R::success(std::nullopt);
        return R::success(std::move(hooks));
    };
    impl.child_story.reset();
    // WGT-31: a battle the story did not launch (no LINK_TACTICAL, no corruption mission) loads the battle objectives plot.
    const bool sandbox = record.layer == BattleLayer::space && record.story_plot.empty() && !record.corruption_mission
        && !impl.world().multiplayer();
    if ((!record.tactical.story && !sandbox) || !impl.story_engine) return without_plot();
    StoryBattleRuntime::Spec spec;
    spec.config = impl.story_config;
    const auto load = [&](const std::string& file, std::optional<galactic::PlayerId> owner) {
        const auto plots = impl.story_missions.find(galactic::story::upper(file));
        if (plots == impl.story_missions.end() || plots->second.empty()) {
            auto text = "story battle plot " + file + " is not loaded; the battle runs without it";
            if (impl.story_reported.insert(text).second) impl.story_notes.push_back(std::move(text));
            return false;
        }
        for (auto sub : plots->second) {
            if (owner) sub.owner = *owner;
            spec.subplots.push_back(std::move(sub));
        }
        return true;
    };
    // WST-50: a story mission's own plot (solo only), then WST-35: the plots the battle's start asked for, each for the
    // player whose plot asked.
    if (!record.story_plot.empty() && !impl.world().multiplayer() && load(record.story_plot, std::nullopt))
        spec.plot = record.story_plot;
    for (const auto& asked : impl.story_engine->state().battle_plots) {
        if (!load(asked.file, asked.owner)) continue;
        auto text = "story battle loads the plot " + asked.file + " (WST-35)";
        if (impl.story_reported.insert(text).second) impl.story_notes.push_back(std::move(text));
    }
    const auto loaded_before_sandbox = spec.subplots.size();
    if (sandbox && impl.story_missions.contains(galactic::story::upper(sandbox_plot_file)))
        static_cast<void>(load(std::string(sandbox_plot_file), std::nullopt));
    if (spec.subplots.empty()) return without_plot();
    spec.flags = impl.story_engine->state().flags;
    // A reward naming a faction acts on the battle's own side of that faction. The galactic table holds the lowest active player of
    // each faction, which is not a side of this battle when the campaign holds two players of the faction.
    for (auto& [name, player] : spec.config.factions) {
        const auto& sides = record.tactical.players;
        const auto is_side = [&](const auto& side) { return side.player_id == player; };
        if (std::any_of(sides.begin(), sides.end(), is_side)) continue;
        const auto holder = std::find_if(sides.begin(), sides.end(), [&, id = battle::faction_id(name)](const auto& side) {
            return side.faction_id == id;
        });
        if (holder != sides.end()) player = holder->player_id;
    }
    for (const auto& seat : impl.world().snapshot()->seats())
        if (seat.kind == galactic::SeatKind::human && seat.active) { spec.owner = seat.player; break; }
    if (!spec.owner) return without_plot();
    if (spec.subplots.size() > loaded_before_sandbox) {
        // WGT-31: the primary objective is to defend when the local player defends, else to attack; it is complete when the
        // local player's faction wins.
        namespace st = galactic::story;
        const auto& sub = spec.subplots[loaded_before_sandbox].name;
        const auto text = std::string("TEXT_TACTICAL_PRIMARY_SPACE_") + (record.defender == spec.owner ? "DEFEND" : "ATTACK");
        std::string faction;
        for (const auto& [name, player] : spec.config.factions) if (player == spec.owner) { faction = name; break; }
        using Op = st::PlotCommand::Op;
        auto& edits = spec.config.sandbox_objectives;
        edits.push_back({Op::reward_param, sub, "SANDBOX_OBJECTIVE_1", 0, {text}});
        edits.push_back({Op::reward_param, sub, "SANDBOX_OBJECTIVE_1_COMPLETE", 0, {text}});
        if (!faction.empty()) edits.push_back({Op::event_param, sub, "SANDBOX_OBJECTIVE_1_COMPLETE", 0, {faction}});
    }
    auto runtime = StoryBattleRuntime::create(std::move(spec));
    if (!runtime) return R::failure(runtime.error());
    impl.child_story = runtime.value();
    hooks.link = runtime.value()->link();
    hooks.switches_control = runtime.value()->switches_control();
    hooks.wrap = [owned = runtime.value()](script::authoritative::ScriptedTacticalSession& session,
        std::shared_ptr<script::authoritative::ScriptEngine> inner) { return owned->wrap(session, std::move(inner)); };
    hooks.types = [owned = runtime.value()](auto types) { owned->set_types(std::move(types)); };
    return R::success(std::move(hooks));
}

// WST-51/62: when a story battle ends its plot hands its flags back to the one flag table; a mission the local player did not
// win tells the parent's plots STORY_MISSION_LOST. Its skipped battle-end screen (WGP-81) is closed by the battle's return.
core::Result<void> GameSession::Impl::finish_story_battle(const BattleResult& result, const BattleAiTypes& controllers) {
    namespace st = galactic::story;
    auto runtime = std::exchange(child_story, nullptr);
    if (story_engine) story_engine->clear_battle_plots();
    if (!runtime || !story_engine) return core::Result<void>::success();
    for (auto& text : runtime->take_notes()) if (story_reported.insert(text).second) story_notes.push_back(std::move(text));
    for (const auto& [name, value] : runtime->engine().state().flags)
        if (story_engine->flag(name) != std::optional<std::int64_t>(value)) story_engine->set_flag(name, value);
    // WST-41: and the ability locks it set; the original keeps them on the player (debug build: no reset between modes).
    for (const auto& row : runtime->engine().state().ability_locks) story_engine->set_ability_lock(row);
    story_engine->take_battle_switches(runtime->engine().state()); // WST-42/43: the next battles keep them
    // Return the final controller once per side, before the parent can react to a lost mission.
    // The native inbox owns both queued and applied profiles across campaign checkpoints.
    for (const auto& [player, type] : controllers) {
        std::string refusal = "no native AI is installed";
        if (*ai_control_switch) {
            auto handed = (*ai_control_switch)(player, type);
            if (!handed) return core::Result<void>::failure(handed.error());
            refusal = std::move(handed).value();
        }
        if (!refusal.empty()) {
            auto note = "battle controller " + type + " for player " + std::to_string(player) + " not retained: " + refusal;
            if (story_reported.insert(note).second) story_notes.push_back(std::move(note));
        }
    }
    galactic::PlayerId local{};
    for (const auto& seat : world().snapshot()->seats())
        if (seat.kind == galactic::SeatKind::human && seat.active) { local = seat.player; break; }
    if (!runtime->plot().empty() && result.winner != local) {
        st::BattleNotice lost; lost.kind = st::Battle::mission_lost; lost.plot = runtime->plot();
        if (auto told = story_notice({std::nullopt, lost}); !told) return told;
    }
    return core::Result<void>::success();
}

// WST-44, WST-116: a LINK_TACTICAL to a land mission. The side that wins is the story owner's side of the mission (owner decision
// 2026-12-01): the defender (parameter 5) when the plot owner's faction is the defender's and not the attacker's, otherwise the
// attacker (parameter 3). A mission whose player defends (the Empire's Carida mission: Rebel attacks, Empire defends) would
// otherwise be lost and the plot that waits for its win flag would stall.
core::Result<bool> GameSession::Impl::skip_story_mission(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    const auto attacker = trimmed_token(record, 2);
    if (attacker.empty()) {
        record.outcome = "refused: LINK_TACTICAL needs the attacking faction as parameter 3";
        return core::Result<bool>::success(false);
    }
    const auto defender = trimmed_token(record, 4);
    const auto own = story_factions.find(record.owner);
    const bool defending = own != story_factions.end() && !defender.empty() && st::upper(own->second) == st::upper(defender)
        && st::upper(own->second) != st::upper(attacker);
    const auto& winner = defending ? defender : attacker;
    if (auto played = play_story_mission_won(winner, trimmed_token(record, 6)); !played) return core::Result<bool>::failure(played.error());
    record.outcome = "applied: the land mission is played as won by " + winner + (defending ? ", the plot owner's side, defending" : "")
        + " (WST-116)";
    return core::Result<bool>::success(true);
}

// WST-109: a story line left the queue (it finished, could not start, or was killed). Its STORY_SPEECH_DONE reaches every plot,
// then the HUD drops the line's TEXT_SPEECH_<name> screen text (local presentation, WST-135).
core::Result<void> GameSession::Impl::story_speech_done(const galactic::story::SpeechLine& line) {
    namespace st = galactic::story;
    if (auto told = story_notice({std::nullopt, st::TextNotice{st::Text::speech_done, line.name, std::nullopt}}); !told) return told;
    story_presentation.push_back({line.owner, st::ConsumerRequest{st::Consumer::text, "SCREEN_TEXT",
        {"TEXT_SPEECH_" + line.name, {}, {}, "Remove", {}, {}, {}}}});
    return core::Result<void>::success();
}

// WST-49/75: FLASH_GUI (parameter 1 the component name, optional parameter 2 an auxiliary string), LOCK_CONTROLS and
// SCROLL_LOCK (parameter 1 an integer, zero unlocks, nonzero locks) are requests to the local HUD for the plot owner's
// seat. Like FORCE_CLICK_GUI they are local presentation input: never saved, hashed or replayed, so a locked HUD or a
// flashing button can never change a simulation result or consume Lua's random numbers. A request the original would not
// act on (no component, no integer) is refused with the reason, never an abort; a component the HUD does not have is
// reported by the HUD. ENABLE_FLEET_COMBINE (WST-142, parameter 1 an integer, zero disables, none enables) and
// LOCK_PLANET_SELECTION (WST-147, parameter 1 an integer like LOCK_CONTROLS) are two more.
// DUAL_FLASH and the other WST-49 HUD rewards stay declined until their effects are read (WST-U09).
bool GameSession::Impl::story_hud_request(galactic::story::Triggered& record) {
    namespace st = galactic::story;
    const auto first = [&](std::size_t slot) { return record.reward_params[slot].empty() ? std::string() : core::trim(record.reward_params[slot].front()); };
    // WST-145: SHOW_SPECIAL_SLOT (1 planet type, 2 slot keyword, 3 optional integer: zero clears) shows that ability slot
    // on the planet's display, whatever is dragged, until a plot clears it. The keyword is matched as spelled; a number
    // that does not parse counts as zero, as the original reads it.
    if (record.reward_type == "SHOW_SPECIAL_SLOT") {
        static constexpr std::array<std::string_view, 7> slots{"RAID_SLOT", "SMUGGLE_SLOT", "STEAL_SLOT", "BLACK_MARKET_SLOT",
            "SABOTAGE_SLOT", "CORRUPTION_SLOT", "REMOVE_CORRUPTION_SLOT"};
        const auto planet = first(0), slot = first(1), flag = first(2);
        if (planet.empty() || slot.empty()) {
            record.outcome = "refused: SHOW_SPECIAL_SLOT needs a planet and a slot type";
            return false;
        }
        if (std::none_of(story_planets.begin(), story_planets.end(), [&](const auto& row) { return core::iequals(row.second, planet); })) {
            record.outcome = "refused: SHOW_SPECIAL_SLOT names no planet: " + planet;
            return false;
        }
        if (std::find(slots.begin(), slots.end(), slot) == slots.end()) {
            record.outcome = "refused: SHOW_SPECIAL_SLOT names no slot type: " + slot;
            return false;
        }
        std::int64_t value{1};
        if (!flag.empty()) {
            const auto* begin = flag.data() + (flag.front() == '+' ? 1 : 0);
            if (std::from_chars(begin, flag.data() + flag.size(), value).ec != std::errc{}) value = 0;
        }
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::gui, "SHOW_SPECIAL_SLOT", {planet, slot, value != 0 ? "1" : "0"}}});
        record.outcome = "applied";
        return true;
    }
    // WST-124: the tutorial cursor. FLASH_PLANET_GUI (1 planet type, 2 region keyword, 3 index, 4 label, 5 keep) and
    // FLASH_PRODUCTION_CHOICE (1 object type, 2 label) put an arrow on a planet or a build button; HIDE_TUTORIAL_CURSOR
    // (1 label, optional) takes one away.
    if (record.reward_type == "FLASH_PLANET_GUI" || record.reward_type == "FLASH_PRODUCTION_CHOICE"
        || record.reward_type == "HIDE_TUTORIAL_CURSOR") {
        std::vector<std::string> parameters;
        const std::size_t count = record.reward_type == "FLASH_PLANET_GUI" ? 5 : record.reward_type == "FLASH_PRODUCTION_CHOICE" ? 2 : 1;
        for (std::size_t slot = 0; slot < count; ++slot) parameters.push_back(first(slot));
        if ((record.reward_type == "FLASH_PLANET_GUI" && (parameters[0].empty() || parameters[1].empty()))
            || (record.reward_type == "FLASH_PRODUCTION_CHOICE" && parameters[0].empty())) {
            record.outcome = "refused: " + record.reward_type + " needs its target as its first parameters";
            return false;
        }
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::gui, record.reward_type, std::move(parameters)}});
        record.outcome = "applied";
        return true;
    }
    // WST-76: the camera and selection rewards. POSITION_CAMERA (1 object, 2 x,y,z offset) moves the galaxy camera to the
    // object, SELECT_PLANET (1 planet) selects it, ZOOM_OUT and ZOOM_IN (WST-142) have no parameter. An empty parameter 1
    // of POSITION_CAMERA uses the event's Reward_Position (the origin when the event has none), which travels as a third
    // parameter.
    const bool zoom = record.reward_type == "ZOOM_OUT" || record.reward_type == "ZOOM_IN";
    if (record.reward_type == "POSITION_CAMERA" || record.reward_type == "SELECT_PLANET" || zoom) {
        std::vector<std::string> parameters;
        if (!zoom) {
            parameters.push_back(first(0));
            if (parameters.front().empty() && record.reward_type == "SELECT_PLANET") {
                record.outcome = "refused: " + record.reward_type + " needs its object as parameter 1";
                return false;
            }
        }
        if (record.reward_type == "POSITION_CAMERA") {
            std::string offset;
            for (const auto& token : record.reward_params[1]) offset += (offset.empty() ? "" : ",") + core::trim(token);
            parameters.push_back(std::move(offset));
            if (parameters.front().empty()) {
                std::string at;
                for (const auto& token : record.reward_position) at += (at.empty() ? "" : ",") + core::trim(token);
                parameters.push_back(std::move(at));
            }
        }
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::camera, record.reward_type, std::move(parameters)}});
        record.outcome = "applied";
        return true;
    }
    if (record.reward_type == "FLASH_GUI") {
        auto component = first(0);
        if (component.empty() || component.size() > galactic::max_gui_component_name) {
            record.outcome = "refused: FLASH_GUI needs one component name as parameter 1";
            return false;
        }
        std::vector<std::string> parameters{std::move(component)};
        if (auto aux = first(1); !aux.empty()) parameters.push_back(std::move(aux));
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::gui, "FLASH_GUI", std::move(parameters)}});
    } else {
        // WST-142: ENABLE_FLEET_COMBINE without a parameter enables combining. It holds no lock of its plot: a plot that
        // ends leaves combining as it set it.
        const bool combine = record.reward_type == "ENABLE_FLEET_COMBINE";
        const auto text = combine && first(0).empty() ? std::string("1") : first(0);
        std::int64_t value{};
        const auto* begin = text.data();
        const auto* end = begin + text.size();
        if (begin != end && *begin == '+') ++begin;
        const auto [stop, error] = std::from_chars(begin, end, value);
        if (text.empty() || error != std::errc{} || stop != end) {
            record.outcome = "refused: " + record.reward_type + " needs an integer as parameter 1";
            return false;
        }
        story_presentation.push_back({record.owner, st::ConsumerRequest{st::Consumer::control, record.reward_type, {value != 0 ? "1" : "0"}}});
        if (combine) { record.outcome = "applied"; return true; }
        // The lock belongs to the plot that set it; an explicit unlock from any plot clears the claim.
        std::erase_if(story_locks, [&](const auto& held) { return std::get<0>(held) == record.owner && std::get<2>(held) == record.reward_type; });
        if (value != 0) story_locks.emplace(record.owner, record.subplot, record.reward_type);
    }
    record.outcome = "applied";
    return true;
}

// WST-76/38: SELECT_PLANET goes through the ordinary selection, which raises STORY_SELECT_PLANET with no player on every
// machine. The galaxy raises it here, once for the reward however many seats watch; the viewer's scripted selection sends
// nothing. A parameter naming no planet raises nothing (the original stops there).
core::Result<bool> GameSession::Impl::story_select_planet(galactic::story::Triggered& record, const bool replaying) {
    if (replaying) record.outcome = "replayed from the native journal";
    else if (!story_hud_request(record)) return core::Result<bool>::success(false);
    const auto name = trimmed_token(record, 0);
    for (const auto& [id, planet] : story_planets) {
        if (!core::iequals(planet, name)) continue;
        if (auto told = story_notice({std::nullopt, galactic::story::ViewNotice{galactic::story::View::select_planet, planet}}); !told)
            return core::Result<bool>::failure(told.error());
        break;
    }
    return core::Result<bool>::success(true);
}

// WST-143: FORCE_RESPAWN (1 hero type) makes every queued return of that type due now, wherever it waits; the next
// return service brings the hero back as at its own time. The queue is campaign state with no journal entry, so the
// reward changes it in a replay too. A type nobody waits for changes nothing; a missing or unknown type is refused.
bool GameSession::Impl::story_force_respawn(galactic::story::Triggered& record, const bool replaying) {
    const auto name = trimmed_token(record, 0);
    if (name.empty()) { record.outcome = "refused: FORCE_RESPAWN needs a hero type as parameter 1"; return false; }
    std::set<galactic::TypeId> types;
    for (const auto& [id, type] : story_types) if (core::iequals(type, name)) types.insert(id);
    if (types.empty()) { record.outcome = "refused: FORCE_RESPAWN names no type: " + name; return false; }
    const auto now = world().clock().galactic_frame;
    std::size_t due{};
    for (auto& row : return_state.heroes) {
        if (!types.contains(row.type)) continue;
        row.deadline = std::max({now, row.start_frame, std::uint64_t{1}});
        ++due;
    }
    if (due != 0) world().sync_victory_hero_returns(return_state.heroes);
    record.outcome = std::string(replaying ? "applied (replay)" : "applied") + ": " + std::to_string(due) + " queued return(s) due now";
    return true;
}

// #236: a lock never outlives the plot that set it. When the plot has been suspended or is gone, the seat gets the same
// release request an explicit unlock publishes (parameter 0), once. Local presentation, like the lock itself.
void GameSession::Impl::release_ended_story_locks() {
    namespace st = galactic::story;
    if (story_locks.empty() || !story_engine) return;
    const auto& plots = story_engine->state().subplots;
    // A sub-plot whose script was retired (budget or quota fault) or had a thread end in an uncaught error will not
    // unlock what it locked: the lock ends with the script (thread), like one whose plot ended. A script that merely
    // finished keeps its plot's locks.
    std::set<std::string> retired_plots = std::move(failed_story_plots);
    failed_story_plots.clear();
    if (scripts && story_scripts) {
        for (const auto id : scripts->story_scheduler().retired_instances())
            for (const auto& entry : story_scripts->entries())
                if (entry.instance == id) retired_plots.insert(entry.subplot);
    }
    for (auto held = story_locks.begin(); held != story_locks.end();) {
        const auto plot = std::find_if(plots.begin(), plots.end(), [&](const auto& row) { return row.name == std::get<1>(*held); });
        if (plot != plots.end() && plot->active && !retired_plots.contains(std::get<1>(*held))) { ++held; continue; }
        story_presentation.push_back({std::get<0>(*held), st::ConsumerRequest{st::Consumer::control, std::get<2>(*held), {"0"}}});
        held = story_locks.erase(held);
    }
}

core::Result<void> GameSession::Impl::forward_story_calls() {
    auto calls = story_engine->take_script_calls();
    if (calls.empty() || reconstructing_native_notices || !story_scripts || !scripts) return core::Result<void>::success();
    return forward_galactic_story_calls(scripts->story_scheduler(), *story_scripts, story_engine->definitions(), calls, story_call_sequence);
}

core::Result<void> GameSession::Impl::forward_tray_call(const galactic::PlayerId player, const sim::SeatId seat,
    const std::string* component) {
    if (reconstructing_native_notices || !story_engine || !story_scripts || !scripts
        || !(component ? story_scripts->uses_tray_click() : story_scripts->uses_tray_refresh()))
        return core::Result<void>::success();
    namespace lua = script::authoritative;
    lua::ValueList arguments;
    if (component) arguments.push_back(lua::Value::text(*component));
    arguments.push_back(lua::Value{lua::Handle{script::foc::handle_player, player}});
    arguments.push_back(lua::Value::number(script::numeric::LuaNumber(seat.value)));
    return forward_galactic_tray_call(scripts->story_scheduler(), *story_scripts, story_engine->definitions(), player,
        component ? lua::tray_click_callback : lua::tray_refresh_callback, arguments, story_call_sequence);
}

bool GameSession::Impl::has_scoring_script() const noexcept { return scripts && story_scripts && story_scripts->scoring_instance() != 0; }

// #9324: the scoring script's resident instance in the story scheduler gets the call; it runs in the next story service, against the
// campaign's registry, and its commands take the story service's normal commit.
core::Result<void> GameSession::Impl::call_scoring_reset() {
    if (!has_scoring_script() || reconstructing_native_notices) return core::Result<void>::success();
    return submit_galactic_scoring_call(scripts->story_scheduler(), *story_scripts, "Reset_Tactical_Stats", {}, story_call_sequence);
}

core::Result<void> GameSession::Impl::call_scoring_neutralized(const galactic::TypeId victim, const galactic::PlayerId neutralizer,
    const galactic::TypeId neutralizer_type) {
    if (!has_scoring_script() || reconstructing_native_notices) return core::Result<void>::success();
    namespace lua = script::authoritative;
    return submit_galactic_scoring_call(scripts->story_scheduler(), *story_scripts, "Galactic_Neutralized_Event",
        {lua::Value{lua::Handle{script::foc::handle_type, victim}}, lua::Value{lua::Handle{handle_story_neutralizer, neutralizer, static_cast<std::uint32_t>(neutralizer_type)}}},
        story_call_sequence);
}

// #7075 / #12096 (WGEP-131/132, WGP-104): the original calls these handlers at the notification itself; here they run in the next story
// service, like the other calls of the scoring script, in the order the galaxy committed them. Each call carries what the galaxy knew of
// its objects at the notification.
core::Result<void> GameSession::Impl::call_scoring_notices() {
    const auto notices = std::exchange(scoring_notices, {});
    if (!has_scoring_script() || reconstructing_native_notices) return core::Result<void>::success();
    namespace lua = script::authoritative;
    using Kind = galactic::GalacticSession::ScoringNotice::Kind;
    const auto handle = [](const std::uint32_t kind, const std::uint64_t id) { return lua::Value{lua::Handle{kind, id}}; };
    const auto object = [&](const std::uint64_t id) { return handle(script::foc::handle_game_object, id); };
    const auto player = [&](const galactic::PlayerId id) { return handle(script::foc::handle_player, id); };
    const auto type = [&](const galactic::TypeId id) { return handle(script::foc::handle_type, id); };
    for (const auto& notice : notices) {
        std::string name;
        lua::ValueList arguments;
        std::vector<ScoringCallFact> facts;
        if (notice.planet) { arguments.push_back(object(notice.planet)); facts.push_back({notice.planet, notice.planet_owner, {}, {}}); }
        switch (notice.kind) {
        case Kind::production_begin: name = "Galactic_Production_Begin_Event"; arguments.push_back(type(notice.type)); break;
        case Kind::production_cancelled: name = "Galactic_Production_Canceled_Event"; arguments.push_back(type(notice.type)); break;
        case Kind::production_finished:
            name = "Galactic_Production_End_Event";
            if (notice.object) facts.push_back({notice.object, notice.object_owner, {}, notice.type});
            arguments.push_back(notice.object ? object(notice.object) : type(notice.type));
            break;
        case Kind::starbase_changed: // a missing new type is no argument, a missing old one is nil
            name = "Galactic_Starbase_Level_Change";
            facts.front().killer = notice.killer;
            arguments.push_back(notice.old_type ? type(notice.old_type) : lua::Value{});
            if (notice.type) arguments.push_back(type(notice.type));
            break;
        case Kind::object_destroyed:
            name = "Galactic_Unit_Destroyed_Event";
            facts.push_back({notice.object, notice.object_owner, notice.killer, notice.type});
            arguments = {object(notice.object), player(notice.killer)};
            break;
        case Kind::planet_changed:
            name = "Galactic_Planet_Faction_Change";
            arguments.push_back(player(notice.new_owner)); arguments.push_back(player(notice.old_owner));
            break;
        }
        if (auto queued = submit_galactic_scoring_call(scripts->story_scheduler(), *story_scripts, std::move(name), std::move(arguments),
                story_call_sequence, facts); !queued) return queued;
    }
    return core::Result<void>::success();
}

// WGEP-130/147: the assigned level reaches the story before the unlocks it causes. Not a UI notice.
core::Result<void> GameSession::Impl::tech_assigned(galactic::PlayerId player, std::int64_t level, std::int64_t previous) {
    if (!story_engine) return core::Result<void>::success();
    if (const auto reward = replayed_reward()) {
        if (!story_engine->started()) starting_tech.try_emplace(player, previous);
        reward_notices[*reward].replayed.push_back({std::nullopt, player, level});
        return core::Result<void>::success();
    }
    world().note_story_notice();
    galactic::story::EconomyNotice notice;
    notice.kind = galactic::story::Economy::tech_level; notice.value = level; notice.object_owner = player;
    return story_engine->notify(player, notice);
}

namespace {
std::vector<std::uint64_t> story_change_words(std::span<const std::uint8_t> payload) {
    std::vector<std::uint64_t> words(payload.size() / 8);
    for (std::size_t i = 0; i < words.size() * 8; ++i) words[i / 8] |= std::uint64_t{payload[i]} << (i % 8 * 8);
    if (payload.size() % 8 || words.size() < 5 || words.size() % 2 == 0 || words[2] > (words.size() - 3) / 2)
        return {};
    return words;
}
} // namespace

GameSession::Impl::StoryStepStart GameSession::Impl::story_step_start() {
    StoryStepStart start;
    world().mark_repeated_step(world().replaying_native_effects());
    static_cast<void>(world().take_credit_changes()); // older than this step: already in the balances read here
    if (!story_engine) return start;
    const auto snapshot = world().snapshot();
    if (story_engine->has_event_type("STORY_ACCUMULATE") && snapshot->player_economy())
        for (const auto& row : snapshot->player_economy()->players) start.credits.emplace(row.player, row.credits);
    if (story_engine->has_event_type("STORY_DESTROY_BASE") && snapshot->control())
        for (const auto& row : snapshot->control()->planets)
            if (row.starbase.level) start.starbases.emplace(row.planet, StoryStepStart::Starbase{row.starbase.owner, row.starbase.level});
    // Older recordings told transfer losses in round zero, after control. Leave just those
    // planets to the journal. Control runs before the replay barrier has applied the entry.
    if (!start.starbases.empty()) for (const auto& effect : world().pending_step_effects()) {
        if (effect.kind != galactic::NativeEffectKind::story_changes) continue;
        const auto words = story_change_words(effect.payload);
        if (words.empty() || words[0] != tick || words[1] != 0) continue;
        for (std::size_t i = 0; i < words[2]; ++i) start.starbases.erase(words[3 + 2 * i]);
        break;
    }
    return start;
}

GameSession::Impl::StoryStepChanges GameSession::Impl::take_story_step_changes(StoryStepStart& start) {
    const auto accounts = world().take_credit_changes();
    StoryStepChanges changed;
    if (start.credits.empty() && start.starbases.empty()) return changed;
    const auto snapshot = world().snapshot();
    if (!start.starbases.empty() && snapshot->control())
        for (const auto& row : snapshot->control()->planets) {
            const auto before = start.starbases.find(row.planet);
            if (before == start.starbases.end() || row.starbase.level) continue;
            changed.lost_starbases.emplace_back(row.planet, before->second.owner);
            start.starbases.erase(before);
        }
    if (!start.credits.empty() && snapshot->player_economy())
        for (const auto& row : snapshot->player_economy()->players) {
            const auto before = start.credits.find(row.player);
            if (before == start.credits.end()) continue;
            auto balance = std::exchange(before->second, row.credits);
            if (const auto cut = accounts.cap_cuts.find(row.player); cut != accounts.cap_cuts.end()) // WGEP-126: a cap refresh tells nothing
                if (const auto lowered = sim::math::subtract(balance, cut->second)) balance = lowered.value();
            if (balance != row.credits || accounts.credited.contains(row.player))
                changed.balances.emplace_back(row.player, row.credits.raw() / sim::math::Fixed::scale);
        }
    return changed;
}

// WST-34 / WGEP-53: a starbase whose level went from positive to zero in this step reaches every plot as STORY_DESTROY_BASE, with
// the owner it had. WST-33 / WGEP-16/126: a player whose account changed in this step (or took an addition the cap swallowed)
// hears its whole balance, without the fraction, as STORY_ACCUMULATE. Bases first, then credits, each in ascending id.
// Like the technology notice these are not UI notices.
core::Result<void> GameSession::Impl::tell_story_step_changes(const StoryStepChanges& changed) {
    for (const auto& [planet, owner] : changed.lost_starbases) {
        const auto name = story_planets.find(planet);
        galactic::story::LossNotice lost;
        lost.kind = galactic::story::Loss::destroy_base; lost.base = galactic::story::BaseKind::space;
        lost.planet = name == story_planets.end() ? std::string{} : name->second;
        lost.object_owner = owner;
        if (auto told = story_engine->notify(std::nullopt, lost); !told) return told;
    }
    for (const auto& [player, whole] : changed.balances) {
        galactic::story::EconomyNotice balance;
        balance.kind = galactic::story::Economy::credits; balance.object_owner = player; balance.value = whole;
        if (auto told = story_engine->notify(player, balance); !told) return told;
    }
    return core::Result<void>::success();
}

// One telling of the step's story service: `round` 0 before the events are evaluated, then one inside each reward that changed the
// world (reward_telling with the reward's sequence) and one after each run of the rewards for what no reward told, so nothing waits
// over a save. A replay applies the journaled effects of a step before its story service, so it cannot find out
// again what was new at which moment: the live step journals each telling and the replay repeats it. True when a plot was told.
core::Result<bool> GameSession::Impl::story_step_changes(StoryStepStart& start, const std::uint64_t round,
        const RewardNotices* reward) {
    const auto conquests = reward ? std::span(reward->conquests) : std::span<const galactic::PoliticalControlEffect>{};
    using Told = core::Result<bool>;
    auto changed = take_story_step_changes(start);
    if (repeats_recording()) {
        story_step_journal.erase(story_step_journal.begin(), story_step_journal.lower_bound({tick, 0}));
        auto recorded = story_step_journal.extract({tick, round});
        changed = recorded.empty() ? StoryStepChanges{} : std::move(recorded.mapped());
        // The replay snapshot can already contain a later replacement when a reward tells its loss.
        for (const auto& loss : changed.lost_starbases) start.starbases.erase(loss.first);
    }
    // Keep a single telling for this reward. Losses precede ownership, balances follow
    // the count. Older recordings have no capture credit and must never infer one.
    if (!conquests.empty()) {
        if (auto told = tell_story_step_changes({changed.lost_starbases, {}}); !told) return Told::failure(told.error());
        if (auto told = world().with_conquest_view(reward->at_count, [&] { return conquest_notices(conquests); }); !told)
            return Told::failure(told.error());
        const bool replay = repeats_recording();
        for (const auto& effect : conquests) {
            if (!replay) {
                if (auto paid = pay_story_capture(world(), effect); !paid) return Told::failure(paid.error());
            }
            if (auto told = world().with_conquest_view(reward->at_balance, [&] {
                    world().note_capture_reward(effect, world().snapshot()->events().size());
                    return core::Result<void>::success();
                }); !told) return Told::failure(told.error());
        }
        if (!replay) {
            auto payments = take_story_step_changes(start);
            changed.balances.insert(changed.balances.end(), payments.balances.begin(), payments.balances.end());
        }
    }
    if (changed.lost_starbases.empty() && changed.balances.empty()) return Told::success(false);
    if (!repeats_recording()) {
        std::vector<std::uint8_t> payload;
        const auto put = [&](const std::uint64_t value) {
            for (unsigned shift = 0; shift < 64; shift += 8) payload.push_back(static_cast<std::uint8_t>(value >> shift));
        };
        put(tick); put(round); put(changed.lost_starbases.size());
        for (const auto& [planet, owner] : changed.lost_starbases) { put(planet); put(owner); }
        for (const auto& [player, whole] : changed.balances) { put(player); put(static_cast<std::uint64_t>(whole)); }
        if (auto saved = world().append_native_effect(galactic::NativeEffectKind::story_changes, std::move(payload)); !saved)
            return Told::failure(saved.error());
    }
    if (!conquests.empty()) changed.lost_starbases.clear(); // already told before conquest
    if (auto told = tell_story_step_changes(changed); !told) return Told::failure(told.error());
    return Told::success(true);
}

// The replay owner of NativeEffectKind::story_changes: keeps the telling for the step's story service.
core::Result<void> GameSession::Impl::replay_story_step_changes(const std::span<const std::uint8_t> payload) {
    const auto words = story_change_words(payload);
    if (words.empty()) return fail<void>("invalid story changes journal");
    const auto id = [](const std::uint64_t word) { return word <= std::numeric_limits<galactic::PlayerId>::max(); };
    StoryStepChanges changed;
    for (std::size_t i = 3; i < words.size(); i += 2) {
        const bool base = (i - 3) / 2 < words[2];
        if (!id(words[base ? i + 1 : i])) return fail<void>("invalid story changes journal");
        if (base) changed.lost_starbases.emplace_back(words[i], static_cast<galactic::PlayerId>(words[i + 1]));
        else changed.balances.emplace_back(static_cast<galactic::PlayerId>(words[i]), static_cast<std::int64_t>(words[i + 1]));
    }
    if (!story_step_journal.emplace(std::pair{words[0], words[1]}, std::move(changed)).second)
        return fail<void>("a story changes journal entry repeats");
    return core::Result<void>::success();
}

// GFS-15: the plot story is serviced once the hosted AI/story work of a galaxy step is done, with the
// mode time before the frame timer advances. The tech levels set up before the first service reach
// the plots first (WGS-140: plots load before the authored forces, credits and tech).
core::Result<void> GameSession::Impl::service_story(StoryStepStart& start) {
    if (!story_engine) return core::Result<void>::success();
    auto begun = world().begin_native_output_phase();
    if (!begun) return core::Result<void>::failure(begun.error());
    auto output = std::move(begun).value();
    struct PublishedException {
        galactic::GalacticSession::NativeOutputPhase& output;
        int exceptions{std::uncaught_exceptions()};
        ~PublishedException() { if (std::uncaught_exceptions() > exceptions) output.record_fault(); }
    } exceptional{*output};
    const galactic::GalacticSession::NativeAuthorScope author(world(), {galactic::NativeWriter::story, 0}); // #13296
    const auto run = [&]() -> core::Result<void> {
        if (!story_engine->started()) {
            // WGS-140, WST-31/33: the plots are loaded when the starting forces are placed: each placed fleet links to its orbit and
            // each placement is a construction.
            for (const auto& notice : std::exchange(story_start_notices, {}))
                if (auto told = story_creation_notice(notice, std::nullopt); !told) return told;
            if (const auto& economy = world().snapshot()->player_economy())
                for (const auto& row : economy->players) {
                    // A replay has already repeated the rewards of this step: the plots start from the level before them.
                    const auto before = starting_tech.find(row.player);
                    const auto level = before == starting_tech.end() ? row.current_tech : before->second;
                    if (auto told = tech_assigned(row.player, level, level); !told) return told;
                }
            starting_tech.clear();
            story_engine->mark_started();
        }
        if (auto told = world().deliver_orbit_links(); !told) return told; // the links since the movement service, before the poll
        if (auto told = story_step_changes(start, 0); !told) return core::Result<void>::failure(told.error()); // WST-33/34
        const auto& clock = world().clock();
        auto time = sim::math::Fixed::from_ratio(static_cast<std::int64_t>(clock.galactic_frame), galactic::galactic_frames_per_second);
        if (!time) return core::Result<void>::failure(time.error());
        if (auto served = story_engine->service(time.value(), clock.pause_depth != 0); !served) return served;
        // WST-114: a battle-end screen that was skipped (a linked battle, a mission played as won) closes now, after the flag
        // poll, so the events that wait for both the mission's flag and the screen can follow.
        if (std::exchange(pending_battle_end, false))
            if (auto told = story_notice({std::nullopt, galactic::story::TextNotice{galactic::story::Text::generic, "battle_end_closed", std::nullopt}}); !told) return told;
        // WST-33: each reward told its own payment; what changed the accounts outside a reward is told here, and may trigger more.
        for (std::uint64_t round = 1; round <= 64; ++round) {
            if (auto applied = apply_story_rewards(); !applied) return applied;
            auto told = story_step_changes(start, round);
            if (!told) return core::Result<void>::failure(told.error());
            if (!told.value()) break;
        }
        release_ended_story_locks();
        return core::Result<void>::success();
    };
    auto result = run();
    if (!result) output->record_fault();
    return result;
}

std::string GameSession::Impl::with_story(const std::string& base, const std::string& story) {
    if (story.empty()) return base;
    constexpr std::string_view domain = "eawr-game-story-v1";
    std::vector<std::uint8_t> bytes(domain.begin(), domain.end());
    put_digest(bytes, base); put_digest(bytes, story); return core::sha256_hex(bytes);
}

core::Result<void> GameSession::Impl::conquest_notices(std::span<const galactic::PoliticalControlEffect> effects) {
    for (const auto& effect : effects) if (effect.owner_changed) {
        // The control service runs before the step comparison, in a replay too. Consume only this
        // planet's loss so a listener activated by conquest cannot hear it later in the step.
        if (story_step) {
            auto& bases = story_step->starbases;
            const auto base = bases.find(effect.planet);
            if (base != bases.end() && !world().has_starbase(effect.planet, base->second.owner)) {
                const auto owner = base->second.owner;
                bases.erase(base);
                if (auto told = tell_story_step_changes({{{effect.planet, owner}}, {}}); !told) return told;
            }
        }
        const auto at = story_planets.find(effect.planet);
        const auto name = at == story_planets.end() ? std::string{} : at->second;
        // WGM-192: both broadcasts follow caps, before the ordinary reward.
        if (auto delivered = story_notice({{}, galactic::story::ConquestNotice{
            name, effect.new_owner, effect.old_owner, effect.planet}, effect.old_owner, effect.new_owner}); !delivered) return delivered;
        if (auto delivered = story_notice({{}, galactic::story::ConquestCountNotice{
            name, effect.planet}, effect.old_owner, effect.new_owner}); !delivered) return delivered;
    }
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::control_notices(std::span<const galactic::PoliticalControlEffect> effects,
        std::span<const galactic::Planet> planets) {
    if (auto told = conquest_notices(effects); !told) return told;
    if (control_observer) {
        world().note_native_output_published();
        return control_observer(effects, planets);
    }
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::battle_story(galactic::PlanetId planet, BattleLayer layer,
        galactic::PlayerId winner, galactic::PlayerId loser) {
    const auto at = story_planets.find(planet);
    const auto name = at == story_planets.end() ? std::string{} : at->second;
    const auto base = layer == BattleLayer::land ? galactic::story::BaseKind::ground : galactic::story::BaseKind::space;
    for (const auto& [player, kind] : {std::pair{winner, galactic::story::Battle::won},
        std::pair{loser, galactic::story::Battle::lost}}) {
        const auto faction = story_factions.find(player);
        if (auto delivered = story_notice({player, galactic::story::BattleNotice{kind, name,
            faction == story_factions.end() ? std::string{} : faction->second, {}, base, player, {}, planet},
            0, 0}); !delivered) return delivered;
    }
    return core::Result<void>::success();
}

core::Result<void> GameSession::Impl::battle_notice(GalacticAiBattleKind kind, const ConflictRecord& conflict,
        const BattleResult* result, bool automatic) {
    // The scripts' own record (GOL-17), with or without an AI. The same rule as record_galactic_ai_conflict: a conflict begins
    // when its battle is entered, or when it is resolved without one.
    const bool ground = conflict.layer == BattleLayer::land;
    if (kind == GalacticAiBattleKind::entered || automatic) world().note_conflict_began(conflict.defender, conflict.invader, ground, tick);
    if (kind == GalacticAiBattleKind::returned) world().note_conflict_ended(conflict.planet, ground, tick);
    if (!native_ai.battle) return core::Result<void>::success();
    const auto snapshot = world().snapshot();
    world().note_native_output_published();
    // Borrowed for the call only: the AI runtime copies the facts it needs, and its own inbox decides when the AI applies them
    // (at once on the reference schedule, at the next window start on the async one).
    return native_ai.battle(GalacticAiBattleNotice{kind, tick, conflict, *snapshot, result, automatic});
}

core::Result<void> GameSession::Impl::bind_battle_galaxy() {
    if (!child || !native_ai.bind_battle_galaxy) return core::Result<void>::success();
    // An AI window's body that still runs reads and writes the same world: it finishes first, as before a save.
    if (scripts) if (auto settled = scripts->settle_ai(); !settled) return settled;
    if (auto bound = native_ai.bind_battle_galaxy(); !bound) return bound;
    // The parent's galaxy hash covers the AI's synchronization digest, which the bind can move.
    auto hash = galaxy_hash();
    if (!hash) return core::Result<void>::failure(hash.error());
    child->galaxy_hash = std::move(hash).value();
    return core::Result<void>::success();
}

core::Result<std::string> GameSession::Impl::native_hash() const {
    if (!native_ai.state) return core::Result<std::string>::success({});
    // Contributors may cache their canonical digest across unchanged
    // barriers. Do not copy every goal/cache/ledger on every session tick.
    auto digest = native_ai.state->sync_hash();
    if (!digest) return digest;
    if (digest.value().size() != 64 || digest.value().find_first_not_of("0123456789abcdef") != std::string::npos)
        return fail<std::string>("native AI contributor returned an invalid synchronization digest");
    // Opt-in correctness evidence, deliberately separate from profiling.
    // Captures full canonical state, so a changed sync format can be checked
    // against its parent at every tick and across a fresh restore owner.
    const auto oracle_path = [] {
#ifdef _MSC_VER
        char* option{}; std::size_t length{};
        if (_dupenv_s(&option, &length, "EAWR_GALACTIC_NATIVE_ORACLE") != 0 || !option) return std::string{};
        std::string path(option); std::free(option); return path;
#else
        const auto* option = std::getenv("EAWR_GALACTIC_NATIVE_ORACLE"); return option ? std::string(option) : std::string{};
#endif
    }();
    // Async AI step 2c-3 (R5): on the async schedule the full capture belongs to the ticks where the AI ran (its windows); the trace
    // carries the tick, so a parent and a child trace line up on those. The synchronous reference schedule captures every tick.
    if (!oracle_path.empty() && native_ai.state->oracle_capture_due(world().completed_tick())) {
        static std::atomic<std::uint64_t> sessions{};
        if (!native_oracle_session) native_oracle_session = sessions.fetch_add(1, std::memory_order_relaxed);
        auto captured = native_ai.state->capture(); if (!captured) return core::Result<std::string>::failure(captured.error());
        auto full = script::foc::galactic_ai::native_state_hash(captured.value()); if (!full) return full;
        const auto goals = captured.value().components.find("galactic-goals");
        std::vector<std::uint8_t> events;
        for (const auto& event : world().snapshot()->events()) {
            put(events, event.tick, 8); put(events, static_cast<std::uint64_t>(event.kind), 8);
            put(events, event.producer.value, 8); put(events, event.subject, 8); put(events, event.sequence, 8);
            put(events, event.value, 8); put(events, static_cast<std::uint64_t>(event.reason), 8);
        }
        std::ostringstream trace;
        trace << *native_oracle_session << ',' << tick << ',' << world().completed_tick() << ',' << full.value() << ',' << world().state_sha256()
            << ',' << (goals == captured.value().components.end() ? std::string{} : core::sha256_hex(goals->second))
            << ',' << core::sha256_hex(events) << ',' << digest.value();
        if (!core::append_trace_line(oracle_path, trace.str())) return fail<std::string>("native oracle trace could not be written");
    }
    return digest;
}

std::string GameSession::Impl::with_native(const std::string& base, const std::string& native) {
    if (native.empty()) return base;
    constexpr std::string_view domain = "eawr-game-native-ai-v1";
    std::vector<std::uint8_t> bytes(domain.begin(), domain.end());
    put_digest(bytes, base); put_digest(bytes, native); return core::sha256_hex(bytes);
}

const galactic::GalacticSession& GameSession::Impl::world() const { return scripts ? scripts->world() : galaxy; }

galactic::GalacticSession& GameSession::Impl::world() { return scripts ? scripts->parent_world() : galaxy; }

core::Result<std::string> GameSession::Impl::galaxy_hash(bool final_barrier) {
    auto digest = core::Result<std::string>::success(world().cached_state_hash().get());
    if (scripts) {
        auto script_digest = final_barrier ? scripts->script_hash_for_final_barrier(scripts->uses_sync_hash())
            : scripts->uses_sync_hash() ? scripts->script_sync_hash() : scripts->script_state_hash();
        if (!script_digest) return script_digest;
        digest = core::Result<std::string>::success(authoritative::authoritative_state_sha256(
            world().completed_tick(), digest.value(), script_digest.value()));
    }
    if (conflict_services) {
        constexpr std::string_view domain = "eawr-conflict-service-v1";
        std::vector<std::uint8_t> bytes(domain.begin(), domain.end()); put_digest(bytes, digest.value());
        return core::Result<std::string>::success(core::sha256_hex(bytes));
    }
    return digest;
}

std::string GameSession::Impl::Child::context_hash() const {
    std::vector<std::uint8_t> bytes;
    put_digest(bytes, conflict_hash);
    put(bytes, sequences.size(), 8);
    for (const auto& [player, sequence] : sequences) { put(bytes, player, 8); put(bytes, sequence, 8); }
    put(bytes, killers.size(), 8);
    for (const auto& [id, killer] : killers) { put(bytes, id, 8); put(bytes, killer, 8); }
    if (owns_pause) put(bytes, 1, 1);
    if (conflict.tactical.controllers) {
        put(bytes, 0x4c525443U, 4); put(bytes, 4, 4); put(bytes, controller_inputs.size(), 8);
        for (const auto& input : controller_inputs) {
            put(bytes, input.outer.tick, 8); put(bytes, input.outer.seat.value, 4); put(bytes, input.outer.sequence, 8);
            put(bytes, input.producer_sequence, 8); put(bytes, input.body.size(), 8);
            bytes.insert(bytes.end(), input.body.begin(), input.body.end());
        }
    }
    if (!story_reinforcements.empty()) { // TL-20
        put(bytes, 0x46525453U, 4); put(bytes, 1, 4); put(bytes, story_reinforcements.size(), 8);
        for (const auto& row : story_reinforcements) { put(bytes, row.identity, 8); put(bytes, row.object, 8); put(bytes, row.kept ? 1 : 0, 1); }
    }
    return core::sha256_hex(bytes);
}

GameSession::Impl::Layer& GameSession::Impl::layer(BattleLayer value) { return layers[value == BattleLayer::land ? 1 : 0]; }

const GameSession::Impl::Layer& GameSession::Impl::layer(BattleLayer value) const { return layers[value == BattleLayer::land ? 1 : 0]; }

bool GameSession::Impl::assembling_layers() {
    if (std::none_of(layers.begin(), layers.end(), [](const auto& value) { return value.installed; })) return true;
    failure = fail<void>("conflict layer assembly cannot replace installed services").error();
    return false;
}

GameSession::ConflictLayerServices& GameSession::Impl::services(const ConflictRecord& value) { return layer(value.layer).services; }

core::Result<bool> GameSession::Impl::tactical_selection(const ConflictRecord& record, bool requested, bool forced) const {
    const auto& refusal = layer(record.layer).services.tactical_refusal;
    if (!requested || refusal.empty()) return core::Result<bool>::success(requested);
    if (forced) return fail<bool>(refusal, unavailable_conflict_tactical);
    return core::Result<bool>::success(false);
}

core::Result<authoritative::ScriptScheduler> GameSession::Impl::scripts_for(const ConflictRecord& record,
        ScriptRequirement requirement) {
    if (auto allowed = tactical_selection(record, true, true); !allowed)
        return core::Result<authoritative::ScriptScheduler>::failure(allowed.error());
    const auto& service = services(record);
    if (service.scripts) return service.scripts(record);
    if ((layer(record.layer).installed || requirement == ScriptRequirement::required)
        && service.script_requirement == ScriptRequirement::required)
        return fail<authoritative::ScriptScheduler>("conflict layer requires a script factory", missing_conflict_scripts);
    authoritative::SessionConfig config; config.seed = child_seed(world().setup().seed, record.id);
    return authoritative::ScriptScheduler::create(config, {});
}

void GameSession::Impl::refresh_system_hold() {
    world().set_system_hold(conflict_pause || summary_conflict != 0 || child.has_value());
}

core::Result<void> GameSession::Impl::release_summary() {
    if (!summary_conflict) return core::Result<void>::success();
    auto released = world().adjust_conflict_pause(false);
    if (released) { summary_conflict = 0; refresh_system_hold(); }
    return released;
}

core::Result<void> GameSession::Impl::hold_summary(sim::EntityId conflict, galactic::PlayerId invader, galactic::PlayerId defender) {
    // WGP-81/89: the modal belongs to the involved solo observer, in either battle mode.
    const auto* observer = seat(interactive_seat);
    if (!observer || !observer->active || observer->kind != galactic::SeatKind::human
        || (observer->player != invader && observer->player != defender)
        || world().multiplayer()
        || admission || staged || child || !waiting_admissions.empty()) return core::Result<void>::success();
    if (summary_conflict == conflict) return core::Result<void>::success();
    if (auto released = release_summary(); !released) return released;
    auto held = world().adjust_conflict_pause(true);
    if (held) { summary_conflict = conflict; refresh_system_hold(); }
    return held;
}

std::string GameSession::Impl::with_summary(const std::string& base, galactic::SeatId observer, sim::EntityId conflict) {
    if (!observer.value) return base;
    std::vector<std::uint8_t> bytes;
    constexpr std::string_view domain = "eawr-summary-hold-v1";
    bytes.insert(bytes.end(), domain.begin(), domain.end());
    put_digest(bytes, base); put(bytes, observer.value, 4); put(bytes, conflict, 8);
    return core::sha256_hex(bytes);
}

const galactic::Seat* GameSession::Impl::seat(const galactic::SeatId id) const {
    const auto seats = world().seats();
    const auto found = std::lower_bound(seats.begin(), seats.end(), id,
        [](const auto& value, const auto key) { return value.seat_id < key; });
    return found == seats.end() || found->seat_id != id ? nullptr : &*found;
}
bool GameSession::Impl::human_side(const galactic::PlayerId owner) const {
    const auto seats = world().seats();
    return std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
        return seat.active && seat.kind == galactic::SeatKind::human && seat.player == owner;
    });
}

bool GameSession::Impl::room_auto_resolves() const {
    return world().multiplayer() && world().setup().auto_resolve_always && admission && !admission->arbitration.forced_tactical;
}

galactic::AutoResolveSelection GameSession::Impl::auto_resolve_rule(const sim::EntityId conflict) const {
    const auto pinned = pinned_rules.find(conflict);
    return pinned != pinned_rules.end() ? pinned->second : solver_override.value_or(world().setup().auto_resolve_selection);
}

bool GameSession::Impl::land_prompt(const ConflictRecord& conflict) const {
    if (conflict.layer != BattleLayer::land || layer(BattleLayer::land).services.tactical_refusal.empty()
        || conflict.corruption_mission || !conflict.story_plot.empty() || !conflict.linked_mission_options.empty()
        || auto_resolve_rule(conflict.id).solver != galactic::AutoResolveSolverId::modern) return false;
    // "Always", of the campaign or of the room. The admission, the vote recompute, the choices and the view all read this answer.
    if (layer(BattleLayer::land).services.auto_resolve_always
        || (world().multiplayer() && world().setup().auto_resolve_always)) return false;
    return human_side(conflict.invader) || human_side(conflict.defender);
}

void GameSession::Impl::settle_land_route(const ConflictRecord& conflict, Arbitration& arbitration) const {
    const auto waits = std::exchange(arbitration.land_prompt, std::nullopt);
    if (!waits || !land_prompt(conflict)) return;
    if (*waits) arbitration.route = ConflictRoute::pending_tactical;
    else if (arbitration.route == ConflictRoute::pending_tactical || arbitration.route == ConflictRoute::vote)
        arbitration.route = ConflictRoute::instant_auto;
}

bool GameSession::Impl::pending_retreat_room_off() const {
    return world().multiplayer() && !world().setup().pending_retreat_allowed;
}

PendingRetreatOffer GameSession::Impl::pending_retreat_offer(const galactic::Seat* issuer, std::vector<sim::EntityId>* roster,
    PendingRetreatRules* rules_out) const {
    using Refusal = PendingRetreatRefusal;
    // DEV-43: a multiplayer room offers Retreat at the prompt only when its agreed rule says so (a solo prompt follows the local tweak,
    // which the viewer applies; the session stays as it was). Decided first, from the setup every peer agreed on.
    // Calling off a landing (#14112) is no such retreat: it belongs to every land prompt of the modern rules.
    const bool landing = admission && land_prompt(admission->conflict);
    if (!landing && pending_retreat_room_off()) return {false, Refusal::room_off, 0};
    // Decided only from the agreed session state (the open prompt, the seat table, the recorded votes) and the frozen conflict,
    // so every peer reaches the same answer at the same tick. A fought battle (route tactical) can no longer be left this way.
    if (!admission || !conflict_pause || child || staged) return {false, Refusal::not_pending, 0};
    const auto route = admission->arbitration.route;
    if (route != ConflictRoute::vote && route != ConflictRoute::pending_tactical) return {false, Refusal::not_pending, 0};
    const auto& conflict = admission->conflict;
    if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human
        || (issuer->player != conflict.invader && issuer->player != conflict.defender)) return {false, Refusal::not_a_side, 0};
    if (votes.contains(issuer->player)) return {false, Refusal::already_chose, 0};
    if (landing) return issuer->player == conflict.invader ? PendingRetreatOffer{true, Refusal::none, 0}
        : PendingRetreatOffer{false, Refusal::unavailable, 0};
    // A corruption mission and a story-linked battle must be fought: their plots settle the result, not a withdrawal.
    if (conflict.corruption_mission || !conflict.story_plot.empty()
        || (!world().multiplayer() && !conflict.linked_mission_options.empty())) return {false, Refusal::unavailable, 0};
    const auto& planner = layer(conflict.layer).services.pending_retreat;
    if (!planner) return {false, Refusal::unavailable, 0};
    auto rules = planner(conflict);
    if (!rules) return {false, Refusal::unavailable, 0};
    auto offer = pending_retreat_gate(rules.value(), issuer->player, roster);
    if (rules_out) *rules_out = std::move(rules).value();
    return offer;
}

bool GameSession::Impl::untimed_votes() const {
    const auto& state = world().seat_control();
    return multiplayer_vote_timeout && state && state->control.teams.size() <= 1;
}

tactical::PlayerId GameSession::Impl::player(const galactic::SeatId id) const {
    if (!child) return 0;
    const auto& seats = child->conflict.seats;
    const auto found = std::lower_bound(seats.begin(), seats.end(), id,
        [](const auto& value, const auto key) { return value.seat < key; });
    return found == seats.end() || found->seat != id ? 0 : found->player;
}

tactical::CampaignReserveAdmission GameSession::Impl::reserve_admission(const tactical::PlayerId owner) const {
    if (!child || !child->conflict.tactical.campaign || owner == 0) return {};
    const auto snapshot = child->session.world().snapshot();
    const auto accounts = snapshot->economy();
    const auto account = std::find_if(accounts.begin(), accounts.end(),
        [&](const auto& row) { return row.player == owner; });
    if (account == accounts.end()) return {};
    // These views belong to the active trusted child and its completed snapshot.
    // Neither the human envelope nor a standalone tactical route creates them.
    return {true, owner, child->conflict.tactical.campaign->reserves, account->pool_tokens};
}

core::Result<void> GameSession::Impl::refresh_battle_seats(const bool initial_policy) {
    if (!child || !world().seat_control()) return core::Result<void>::success();
    auto& record = child->conflict;
    record.seats.clear();
    const auto& state = *world().seat_control();
    // The side a seat joined: nullopt for a seat with no join row (it is in the battle by its own faction, or not at all);
    // 0 while the join is still open.
    const auto join_player = [&](const galactic::SeatId seat) -> std::optional<tactical::PlayerId> {
        if (!state.battle) return std::nullopt;
        const auto found = std::find_if(state.battle->joins.begin(), state.battle->joins.end(),
            [&](const auto& join) { return join.seat == seat; });
        if (found == state.battle->joins.end()) return std::nullopt;
        if (!state.battle->resolved) return tactical::PlayerId{};
        return found->side == galactic::BattleJoinSide::first ? state.battle->first_player
            : found->side == galactic::BattleJoinSide::second ? state.battle->second_player : tactical::PlayerId{};
    };
    for (const auto& row : world().seats()) {
        if (!row.active) continue;
        tactical::PlayerId player{};
        if (row.player == record.invader || row.player == record.defender) player = row.player;
        // D11/D12: an uninvolved human seat fights for the side it joined. Until the join is resolved it has no battle player.
        if (row.kind == galactic::SeatKind::human) if (const auto joined = join_player(row.seat_id)) player = *joined;
        if (row.kind == galactic::SeatKind::ai) {
            // D12: an AI side that human seats joined is commanded by them alone; the AI stops commanding it.
            if (state.battle && state.battle->resolved && std::any_of(world().seats().begin(), world().seats().end(), [&](const auto& seat) {
                    return seat.active && seat.kind == galactic::SeatKind::human && join_player(seat.seat_id) == std::optional(row.player);
                })) continue;
            if (player == 0) continue;
        }
        if (row.kind == galactic::SeatKind::script && player == 0) continue;
        record.seats.push_back({row.seat_id, player});
    }
    if (initial_policy && record.tactical.controllers && !restoring_child && !role_pending()
        && child->session.completed_tick() == 0 && child->controller_inputs.empty()) {
        auto policy = *record.tactical.controllers;
        const auto previous = policy.seats;
        policy.seats.clear();
        // #10368: a human who joins the side of a departed faction brings it back into the policy (it was listed for no seat).
        for (const auto& row : record.seats) {
            const auto* source = seat(row.seat);
            if (source && source->active && source->kind == sim::SeatKind::human
                && (row.player == record.invader || row.player == record.defender)
                && std::none_of(policy.factions.begin(), policy.factions.end(), [&](const auto& f) { return f.player == row.player; }))
                policy.factions.push_back({row.player, tactical::FactionController::humans});
        }
        std::sort(policy.factions.begin(), policy.factions.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        // ADR-020: only the agreed effective battle mapping chooses controllers.
        // Retain inactive bindings so a spectator cannot erase the opt-in roster.
        for (const auto& source : world().seats()) {
            const auto effective = std::find_if(record.seats.begin(), record.seats.end(),
                [&](const auto& row) { return row.seat == source.seat_id; });
            const auto old = std::find_if(previous.begin(), previous.end(), [&](const auto& row) { return row.seat == source.seat_id; });
            const bool active = source.active && effective != record.seats.end() && effective->player != 0;
            const auto owner = active ? effective->player : old != previous.end() ? old->player : source.player;
            if ((source.kind == sim::SeatKind::human || source.kind == sim::SeatKind::ai)
                && std::any_of(policy.factions.begin(), policy.factions.end(), [&](const auto& row) { return row.player == owner; }))
                policy.seats.push_back({source.seat_id, owner, source.kind, active});
        }
        for (const auto& row : previous)
            if (is_battle_fallback_seat(row.seat)) policy.seats.push_back({row.seat, row.player, row.kind, false});
        std::sort(policy.seats.begin(), policy.seats.end(), [](const auto& a, const auto& b) { return a.seat < b.seat; });
        for (auto& faction : policy.factions) {
            const bool human = std::any_of(policy.seats.begin(), policy.seats.end(), [&](const auto& row) {
                return row.player == faction.player && row.active && row.kind == sim::SeatKind::human;
            });
            if (human) faction.mode = tactical::FactionController::humans;
            else {
                const auto fallback = std::find_if(state.control.controllers.begin(), state.control.controllers.end(),
                    [&](const auto& row) { return row.player == faction.player; });
                faction.mode = fallback != state.control.controllers.end() && fallback->dropout == galactic::FactionControl::passive
                    ? tactical::FactionController::passive : tactical::FactionController::ai;
            }
            for (auto& binding : policy.seats) if (binding.player == faction.player && binding.kind == sim::SeatKind::ai) {
                const auto* source = seat(binding.seat);
                binding.active = !human && (is_battle_fallback_seat(binding.seat) || (source && source->active));
            }
        }
        if (policy != *record.tactical.controllers) {
            if (auto installed = child->session.set_initial_controller_policy(std::move(policy)); !installed) return installed;
            record.tactical = child->session.world().record().setup;
            child->world_hash = sim::StateHash(child->session.world().state_sha256());
        }
    }
    auto digest = conflict_hash(record);
    if (!digest) return core::Result<void>::failure(digest.error());
    child->conflict_hash = std::move(digest).value();
    return core::Result<void>::success();
}

std::uint64_t GameSession::Impl::join_timeout_ticks() const {
    constexpr std::uint64_t default_seconds = 30; // owner 11-23 (D11): the join countdown of a session with no vote timeout (the battle vote reads its own data tag, owner 2026-11-30)
    return multiplayer_vote_timeout.value_or(default_seconds * galactic::galactic_frames_per_second);
}

bool GameSession::Impl::role_pending() const {
    const auto& state = world().seat_control();
    return state && state->battle && !state->battle->resolved;
}

std::string GameSession::Impl::queued_context(std::string digest) const {
    if (waiting_admissions.empty() && return_state == TacticalReturnState{}) return digest;
    std::vector<std::uint8_t> bytes; put_digest(bytes, digest); put(bytes, waiting_admissions.size(), 8);
    const auto returned = encode_tactical_return_state(return_state);
    put(bytes, returned.size(), 8); bytes.insert(bytes.end(), returned.begin(), returned.end());
    for (const auto& entry : waiting_admissions) {
        put_digest(bytes, campaign::conflict_hash(entry.conflict).value());
        put(bytes, entry.entry_tick, 8); put(bytes, static_cast<std::uint8_t>(entry.arbitration.route), 1);
        put(bytes, entry.arbitration.forced_tactical ? 1 : 0, 1); put(bytes, static_cast<std::uint8_t>(entry.arbitration.overrun), 1);
    }
    return core::sha256_hex(bytes);
}

std::string GameSession::Impl::child_context_hash() const {
    if (!world().seat_control()) return queued_context(child->context_hash());
    std::vector<std::uint8_t> bytes;
    put_digest(bytes, child->context_hash()); put(bytes, tick, 8);
    return queued_context(core::sha256_hex(bytes));
}

core::Result<std::string> GameSession::Impl::base_hash(bool final_barrier) {
    if (!child) {
        auto galaxy_digest = galaxy_hash(final_barrier);
        if (!galaxy_digest) return galaxy_digest;
        if (!admission) return core::Result<std::string>::success(queued_context(galaxy_digest.value()));
        auto record_digest = campaign::conflict_hash(admission->conflict);
        if (!record_digest) return record_digest;
        std::vector<std::uint8_t> bytes;
        constexpr std::string_view domain = "eawr-pending-conflict-v2";
        bytes.insert(bytes.end(), domain.begin(), domain.end());
        put_digest(bytes, galaxy_digest.value()); put_digest(bytes, record_digest.value());
        put(bytes, static_cast<std::uint8_t>(admission->arbitration.route), 1);
        put(bytes, admission->arbitration.forced_tactical ? 1 : 0, 1);
        put(bytes, static_cast<std::uint8_t>(admission->arbitration.overrun), 1);
        put(bytes, admission->entry_tick, 8); put(bytes, conflict_pause ? 1 : 0, 1);
        // Withdrawal is command-reconstructed on restore; include its owner fact
        // while the aggregate solver remains outside the galaxy hash.
        put(bytes, withdrawing_player, 4);
        put(bytes, votes.size(), 8);
        for (const auto& [owner, yes] : votes) { put(bytes, owner, 4); put(bytes, yes ? 1 : 0, 1); }
        if (multiplayer_vote_timeout) {
            put(bytes, *multiplayer_vote_timeout, 8);
            put(bytes, vote_started.has_value() ? 1 : 0, 1);
            if (vote_started) put(bytes, *vote_started, 8);
            put(bytes, tick, 8);
        }
        return core::Result<std::string>::success(queued_context(core::sha256_hex(bytes)));
    }
    return core::Result<std::string>::success(combined_hash(child->galaxy_hash, child->world_hash.get(), child->script_hash, child_context_hash()));
}

core::Result<std::string> GameSession::Impl::hash() {
    auto base = base_hash(); if (!base) return base;
    auto native = native_hash(); if (!native) return native;
    const auto native_hashed = with_native(base.value(), native.value());
    const auto story = story_engine ? with_story(native_hashed, story_engine->digest()) : native_hashed;
    auto digest = with_timeline(with_summary(story, interactive_seat, summary_conflict), *timelines, bool(native_ai.state));
    if (solver_override) {
        constexpr std::string_view domain = "eawr-solo-auto-resolve-v1";
        std::vector<std::uint8_t> bytes(domain.begin(), domain.end());
        put_digest(bytes, digest);
        const auto put_rule = [&](const auto& rule) {
            put(bytes, static_cast<std::uint8_t>(rule.solver), 1); put(bytes, rule.version, 4);
            put(bytes, rule.fingerprint, 8); put(bytes, rule.difficulty_modifiers, 1);
        };
        put_rule(*solver_override);
        for (const auto& [id, rule] : pinned_rules) {
            put(bytes, id, 8);
            put_rule(rule);
        }
        const bool ai_sync = digest.rfind("ea470101", 0) == 0;
        digest = core::sha256_hex(bytes);
        if (ai_sync) digest.replace(0, 8, "ea470101");
    }
    if (debug_used.used()) {
        // A clean game never reaches here: its hash bytes stay exactly as before.
        constexpr std::string_view domain = "eawr-debug-used-v1";
        std::vector<std::uint8_t> bytes(domain.begin(), domain.end()); put_digest(bytes, digest);
        put(bytes, debug_used.first_tick, 8); put(bytes, debug_used.count, 4); put(bytes, debug_used.last_verb, 2);
        if (const auto& holders = world().instant_build_players(); !holders.empty()) { // #13445
            constexpr std::string_view standing = "eawr-instant-build-v1";
            bytes.insert(bytes.end(), standing.begin(), standing.end()); put(bytes, holders.size(), 4);
            for (const auto player : holders) put(bytes, player, 4);
        }
        const bool ai_sync = digest.rfind("ea470101", 0) == 0; // keep the sync-ABI prefix a timeline digest carries
        digest = core::sha256_hex(bytes);
        if (ai_sync) digest.replace(0, 8, "ea470101");
    }
    return core::Result<std::string>::success(std::move(digest));
}

std::string GameSession::Impl::hash_components() {
    const auto part = [](const char* name, const std::string& value) {
        return std::string(" ") + name + "=" + (value.empty() ? std::string("none") : value.substr(0, 12));
    };
    const auto text = [](auto&& result) { return result ? std::string(result.value()) : std::string{}; };
    std::string out;
    if (child) {
        out += part("child.galaxy", child->galaxy_hash) + part("parent.now", text(galaxy_hash())) + part("child.world", child->world_hash.get())
            + part("child.script", child->script_hash) + part("child.context", child_context_hash());
    } else {
        out += part("galaxy", text(galaxy_hash()));
    }
    out += part("base", text(base_hash())) + part("native", text(native_hash())) + part("story", story_engine ? story_engine->digest() : std::string{})
        + part("conflict_service", conflict_services ? "yes" : "");
    out += std::string(" timeline.galaxy=") + std::to_string(timelines->galaxy.value) + " child_timeline=" + (timelines->child ? "1" : "0")
        + " historical=" + (timelines->historical ? "1" : "0") + part("total", text(hash()));
    return out;
}

std::map<sim::EntityId, bool> GameSession::Impl::squadron_refill() const {
    std::map<sim::EntityId, bool> out;
    const auto& world = child->session.world();
    const auto& conflict = child->conflict;
    if (conflict.layer != BattleLayer::space) return out;
    const auto& table = world.motion().squadrons;
    // The squadrons with living craft, in the battle's own teams (every team of a split squadron).
    std::map<sim::EntityId, std::uint32_t> live;
    for (const auto& team : world.squadrons())
        live[team.company ? team.company : team.container] += static_cast<std::uint32_t>(team.members.size());
    const auto snapshot = this->world().snapshot();
    std::map<sim::EntityId, std::tuple<std::uint64_t, std::uint64_t, std::size_t>> order;
    for (const auto& fleet : snapshot->fleets()) {
        if (fleet.orbit != conflict.planet || fleet.motion.transit) continue;
        for (std::size_t i = 0; i < fleet.members.size(); ++i)
            order.emplace(fleet.members[i].id, std::tuple{fleet.motion.orbit_entry, fleet.id, i});
    }
    // Only a force that is itself a squadron object in the galaxy. A company that deploys as a squadron (Darth_Team) and a
    // transport that arrives as its passenger's squadron are other types: they neither give nor take craft.
    const auto squadron_object = [&](const galactic::TypeId type) {
        if (!snapshot->movement()) return false;
        const auto& types = snapshot->movement()->types;
        const auto at = std::lower_bound(types.begin(), types.end(), type,
            [](const auto& row, const galactic::TypeId id) { return row.type < id; });
        return at != types.end() && at->type == type && at->squadron;
    };
    std::map<std::pair<galactic::PlayerId, sim::tactical::TypeId>, std::uint64_t> groups;
    std::vector<std::pair<std::tuple<std::uint64_t, std::uint64_t, std::size_t>, SquadronStrength>> rows;
    for (const auto& force : conflict.forces) {
        const auto type = force.tactical_type ? force.tactical_type : force.type;
        const auto* profile = table.find_squadron(type);
        const auto craft = live.find(force.id);
        // A squadron with no living craft is already lost, or never arrived and is full.
        if (!profile || craft == live.end() || craft->second == 0 || force.destroy_after_tactical
            || !squadron_object(force.type)) continue;
        const auto group = groups.emplace(std::pair{force.owner, type}, groups.size()).first->second;
        const auto at = order.find(force.id);
        rows.emplace_back(at == order.end() ? std::tuple{std::numeric_limits<std::uint64_t>::max(), force.id, std::size_t{}} : at->second,
            SquadronStrength{force.id, group, craft->second, static_cast<std::uint32_t>(profile->members.size())});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<SquadronStrength> squadrons;
    squadrons.reserve(rows.size());
    for (const auto& row : rows) squadrons.push_back(row.second);
    refill_squadrons(squadrons, table.refill_threshold);
    for (const auto& row : squadrons) out.emplace(row.id, row.live != 0);
    return out;
}

BattleResult GameSession::Impl::result() const {
    BattleResult out;
    const auto& world = child->session.world();
    const auto& conflict = child->conflict;
    out.conflict = conflict.id; out.winner = world.outcome()->winner;
    out.station_level = conflict.station_level;
    out.tactical_frames = world.completed_tick();
    out.planet_destroyed = world.tsw_planet_destroyed();
    const auto units = world.units();
    const auto squadron_survivors = squadron_refill();
    for (const auto& force : conflict.forces) {
        const auto squadron = squadron_survivors.find(force.id);
        const auto killer = child->killers.find(force.id);
        // #8670 / WGT-12: a script despawn (Object.Despawn on a mod's stand-in) is neither a survivor nor a casualty. The rule is
        // the tactical session's own record of the removal, never a type, tag or mod name.
        const bool despawned = killer != child->killers.end() && killer->second == tactical::despawned_marker;
        // TL-22: a unit that hyperspaced away is a casualty without a final blow when it kept its galactic link, and its galactic
        // object stays when the link was cut.
        const bool unlinked = killer != child->killers.end() && killer->second == tactical::unlinked_marker;
        const bool survived = !despawned && (unlinked || (squadron != squadron_survivors.end() ? squadron->second
            : (force.role == ForceRole::reinforcement && killer == child->killers.end()) || tactical_force_alive(force, units)));
        ForceResult row;
        row.id = force.id;
        row.disposition = force.destroy_after_tactical ? ForceDisposition::destroy_after_tactical
            : despawned ? ForceDisposition::despawned
            : (survived ? ForceDisposition::survived : ForceDisposition::destroyed);
        // FL-23: a squadron whose first team died but which is refilled has no final blow.
        const bool refilled = survived && squadron != squadron_survivors.end();
        if (!refilled && killer != child->killers.end() && !tactical::is_leave_marker(killer->second)) row.final_blow_player = killer->second;
        row.hero_defeated = force.hero && !survived && !despawned;
        if (force.id == conflict.station && !survived) out.station_level = 0;
        // #8766: a superweapon a script removed was not destroyed (the station line above is harmless: the galaxy drops it).
        if (force.id == conflict.superweapon && !survived && !despawned) {
            out.superweapon_destroyed = true; out.superweapon_killer = row.final_blow_player;
        }
        out.forces.push_back(row);
        if (!survived && !despawned) out.casualties.push_back({force.id, force.tactical_type ? force.tactical_type : force.type,
            force.type, force.owner, row.final_blow_player});
    }
    if (world.retreat_state().phase == tactical::RetreatPhase::escaped) {
        out.retreat_player = world.retreat_state().player;
        for (std::size_t i = 0; i < out.forces.size(); ++i)
            if (conflict.forces[i].owner == *out.retreat_player && out.forces[i].disposition == ForceDisposition::survived)
                out.forces[i].disposition = ForceDisposition::retreated;
    }
    if (conflict.tactical.campaign) for (const auto& ledger : world.ledgers()) out.credits.push_back({ledger.player, ledger.credits});
    return out;
}

namespace {
// #10031: the one line a hero death leaves in the log. The reason of a refusal repeats the scheduling gates of WGM-79 (named hero,
// duplicate record, living companion, a location) so a hero that never comes back can be traced from its defeat.
std::string hero_defeat_note(const galactic::HeroDefeat& defeat, const galactic::HeroSchedule& scheduled,
    const std::span<const galactic::HeroReturnRecord> records, const std::uint64_t frame) {
    std::string line = "hero respawn: object " + std::to_string(defeat.id) + " of type " + std::to_string(defeat.type)
        + " (player " + std::to_string(defeat.owner) + ", planet " + std::to_string(defeat.planet) + ") ";
    if (scheduled.scheduled) {
        const auto row = std::find_if(records.begin(), records.end(), [&](const auto& value) { return value.defeated == defeat.id; });
        line += "scheduled as type " + std::to_string(defeat.respawn_type);
        if (row != records.end()) line += " at planet " + std::to_string(row->planet) + ", frame " + std::to_string(row->start_frame)
            + " due " + std::to_string(row->deadline);
        return line;
    }
    line += "NOT scheduled at frame " + std::to_string(frame) + ": ";
    if (defeat.multiplayer_tactical) return line + "standalone multiplayer tactical rules (WGM-79)";
    if (!defeat.named && !defeat.structure) return line + "not a named hero and no respawn structure (WGM-79)";
    if (defeat.structure && defeat.owned_structures <= defeat.owned_instances) return line + "no spare backing structure (WGM-79)";
    if (std::any_of(records.begin(), records.end(), [&](const auto& row) { return row.owner == defeat.owner && row.type == defeat.respawn_type; }))
        return line + "type " + std::to_string(defeat.respawn_type) + " already waits to return (WGM-79)";
    if (!defeat.bypass_companions && !defeat.respawn_whole_team) {
        std::size_t living = 0;
        for (const auto& member : defeat.companions) if (member.id != defeat.id && !(member.dead && member.deletion_pending)) ++living;
        if (living) return line + std::to_string(living) + " companion(s) of the same carrier still alive (WGM-79)";
    }
    return line + "no location to return to, or a negative delay (WGM-80)";
}
} // namespace

GameSession::GameSession(galactic::GalacticSession galaxy) : impl_(std::make_unique<Impl>(std::move(galaxy))) {
    if (const auto* host = impl_->world().ability_state()) for (const auto& row : host->planet_entitlements)
        for (const auto* values : {&row.automatic_upgrades, &row.tactical_upgrades}) for (const auto type : *values)
            impl_->return_state.upgrades.push_back({row.planet, {type, row.planet, row.player}});
    auto& initial_upgrades = impl_->return_state.upgrades;
    const auto upgrade_key = [](const auto& row) { return std::tuple{row.planet, row.upgrade.owner, row.upgrade.type, row.upgrade.holder}; };
    std::sort(initial_upgrades.begin(), initial_upgrades.end(), [&](const auto& a, const auto& b) { return upgrade_key(a) < upgrade_key(b); });
    initial_upgrades.erase(std::unique(initial_upgrades.begin(), initial_upgrades.end(), [&](const auto& a, const auto& b) { return upgrade_key(a) == upgrade_key(b); }), initial_upgrades.end());
    // WGCH-70/GFS-C-04: one saved return owner for tactical death and ability consumption.
    const auto consume_hero = [](Impl* owner, const galactic::HeroDefeat& defeat,
        const sim::PartitionExecutor* executor) -> core::Result<void> {
        const auto snapshot = owner->world().snapshot();
        auto scheduled = galactic::schedule_hero_return(owner->return_state.heroes, defeat,
            owner->world().clock().galactic_frame, snapshot->planets());
        if (!scheduled) return core::Result<void>::failure(scheduled.error());
        owner->hero_notes.push_back(hero_defeat_note(defeat, scheduled.value(), owner->return_state.heroes, owner->world().clock().galactic_frame));
        auto removed = scheduled.value().destroyed_companions;
        removed.insert(removed.end(), defeat.removed_objects.begin(), defeat.removed_objects.end());
        removed.push_back(defeat.id); std::sort(removed.begin(), removed.end());
        removed.erase(std::unique(removed.begin(), removed.end()), removed.end());
        // WGM-78: a killed leader is checked for victory before the removal, as after a battle.
        if (executor)
            if (auto admitted = owner->world().apply_hero_defeat_victory(defeat, owner->return_state.heroes, *executor); !admitted)
                return admitted;
        // Bounded action commit reuses canonical loss cleanup; never an idle/tick scan.
        // WGP-98: the defeated hero is credited to its recorded killer.
        const std::array killers{galactic::BattleKiller{defeat.id, defeat.killer}};
        const auto blows = defeat.killer ? std::span<const galactic::BattleKiller>(killers) : std::span<const galactic::BattleKiller>();
        return defeat.takes_emptied_transport ? owner->world().apply_battle_return_losses(removed, blows)
            : owner->world().apply_battle_losses(removed, blows);
    };
    impl_->world().set_free_creation_handler([owner = impl_.get()](galactic::TypeId type) {
        auto& returns = owner->return_state.heroes;
        // WGA-158: a plan cancels every pending return of this type across players and planets.
        const auto cancelled = std::erase_if(returns, [&](const auto& record) { return record.type == type; });
        if (cancelled) owner->world().sync_victory_hero_returns(returns);
    });
    impl_->world().set_ability_consumption_handler([owner = impl_.get(), consume_hero](const galactic::HeroDefeat& defeat) {
        return consume_hero(owner, defeat, nullptr);
    });
    impl_->world().set_script_kill_handler(
        [owner = impl_.get(), consume_hero](const galactic::HeroDefeat& defeat, const sim::PartitionExecutor& executor) {
            return consume_hero(owner, defeat, &executor);
        });
    impl_->world().set_corruption_mission_handler([owner = impl_.get()](const auto& mission, const auto& choice) -> core::Result<bool> {
        using R = core::Result<bool>;
        const auto entries = owner->replay_admissions.equal_range(owner->tick);
        for (auto at = entries.first; at != entries.second; ++at)
            if (at->second.conflict.corruption_request == mission.request && at->second.conflict.corruption_mission)
                return R::success(true); // the recorded tail owns admission and allocator reservation
        // WST-123: a land mission in a story game waits behind its banner until Begin plays it as won (WST-116).
        if (choice.mode == 1) {
            if (!owner->story_engine || choice.script.empty() || owner->pending_land_mission) return R::success(false);
            const auto snapshot = owner->world().snapshot();
            const auto planet = std::find_if(snapshot->planets().begin(), snapshot->planets().end(),
                [&](const auto& row) { return row.id == mission.planet; });
            const auto faction = owner->story_factions.find(mission.player);
            if (planet == snapshot->planets().end() || faction == owner->story_factions.end()) return R::success(false);
            owner->pending_land_mission = PendingLandMission{mission.request, mission.planet, mission.player, planet->owner,
                faction->second, choice.script};
            return R::success(true);
        }
        if (!owner->corruption_mission_service || choice.mode != 2) return R::success(false); // the space mission builder seam
        auto built = owner->corruption_mission_service(*owner->world().snapshot(), mission, choice, owner->world().next_entity_id());
        if (!built) return R::failure(built.error());
        if (!built.value()) return R::success(false);
        auto admission = std::move(*built.value());
        if (!admission.conflict.corruption_mission || admission.conflict.planet != mission.planet
            || admission.conflict.invader != mission.player || admission.conflict.layer != BattleLayer::space
            || admission.conflict.map_identity != choice.map || !admission.arbitration.forced_tactical
            || (admission.arbitration.route != ConflictRoute::tactical && admission.arbitration.route != ConflictRoute::pending_tactical))
            return R::success(false); // WGCH-219: a stock mission waits behind its banner (pending), a fixture's may start at once
        admission.conflict.corruption_request = mission.request;
        auto queued = owner->queue_conflict(std::move(admission.conflict), admission.arbitration);
        return queued ? R::success(true) : R::success(false); // WGCH-08: prepaid queue refusal, not campaign failure
    });
    impl_->world().set_corruption_mission_probe([owner = impl_.get()](const auto& choice, const galactic::PlayerId invader,
        const galactic::PlayerId defender, const std::optional<std::uint64_t> request) {
        if (request) {
            const auto entries = owner->replay_admissions.equal_range(owner->tick);
            for (auto at = entries.first; at != entries.second; ++at)
                if (at->second.conflict.corruption_request == *request && at->second.conflict.corruption_mission) return true;
        }
        // WST-123: a story game's land mission waits for its Begin; one at a time, and only in a solo story game.
        if (choice.mode == 1)
            return owner->story_engine && !choice.script.empty() && !owner->pending_land_mission && invader && defender
                && invader != defender && !owner->world().multiplayer() && owner->story_factions.contains(invader);
        // A space mission the entry cannot build (an unprepared or refused map, a missing faction cap) takes the direct route
        // instead (WGCH-199).
        // A battle needs two different sides: queue_conflict refuses a record whose invader is its defender (a stale
        // preparation against a planet the player has since taken), and that refusal is not one of the original's (#7466).
        if (!owner->corruption_mission_service || choice.mode != 2 || !invader || !defender || invader == defender
            || (owner->corruption_mission_readiness && !owner->corruption_mission_readiness(choice, invader, defender))) return false;
        // #7466: at execution (a request is named) the service's other input is the conflict allocator, which must have room
        // for the mission's record. The sim has already found the target planet. Checked here, before the debit, so the
        // only refusal left after the charge is the original's own queue refusal (WGCH-72/127).
        return !request || owner->world().next_entity_id() != std::numeric_limits<sim::EntityId>::max();
    });
    impl_->world().set_corruption_completion_handler([owner = impl_.get()](galactic::PlanetId planet, galactic::corruption_fixture::Type old, galactic::corruption_fixture::Type next, galactic::CorruptionCompletionPhase phase, std::span<const galactic::PlanetAbilityEntitlements> entitlements) -> core::Result<void> {
        if (phase == galactic::CorruptionCompletionPhase::state_committed) {
            const auto name = owner->story_planets.find(planet);
            return owner->story_notice({std::nullopt, galactic::story::CorruptionNotice{galactic::story::Corruption::changed,
                name == owner->story_planets.end() ? std::string{} : name->second, corruption_name(next)}, 0, 0});
        }
        // WGCH-162/163: planet-held entries, independent of global player upgrades.
        auto& upgrades = owner->return_state.upgrades;
        for (const auto& row : entitlements) {
            if (row.planet != planet) continue;
            std::vector<galactic::TypeId> replaced;
            const auto& inputs = *owner->world().setup().ability_host;
            for (const auto& player : inputs.corruption_players) if (player.player == row.player)
                replaced.push_back(player.automatic_upgrades[static_cast<std::size_t>(old)]);
            if (phase == galactic::CorruptionCompletionPhase::rewards) for (const auto& location : inputs.corruption_planets) if (location.planet == planet)
                for (const auto& slot : location.slots) if (slot.type == old) replaced.push_back(slot.tactical_upgrade);
            replaced.insert(replaced.end(), row.automatic_upgrades.begin(), row.automatic_upgrades.end());
            replaced.insert(replaced.end(), row.tactical_upgrades.begin(), row.tactical_upgrades.end());
            upgrades.erase(std::remove_if(upgrades.begin(), upgrades.end(), [&](const auto& entry) {
                return entry.planet == planet && entry.upgrade.owner == row.player && entry.upgrade.holder == planet
                    && std::find(replaced.begin(), replaced.end(), entry.upgrade.type) != replaced.end();
            }), upgrades.end());
            for (const auto* values : {&row.automatic_upgrades, &row.tactical_upgrades}) for (const auto type : *values)
                upgrades.push_back({planet, {type, planet, row.player}});
        }
        std::sort(upgrades.begin(), upgrades.end(), [](const auto& a, const auto& b) {
            return std::tie(a.planet, a.upgrade.owner, a.upgrade.type, a.upgrade.holder) < std::tie(b.planet, b.upgrade.owner, b.upgrade.type, b.upgrade.holder);
        });
        upgrades.erase(std::unique(upgrades.begin(), upgrades.end()), upgrades.end());
        return core::Result<void>::success();
    });
    impl_->world().set_corruption_result_handler([owner = impl_.get()](const galactic::LiveCorruptionMission& mission) -> core::Result<void> {
        if (mission.state == galactic::CorruptionMissionState::cancelled) return core::Result<void>::success();
        const auto name = owner->story_planets.find(mission.planet);
        return owner->story_notice({mission.player, galactic::story::CorruptionNotice{
            mission.state == galactic::CorruptionMissionState::succeeded ? galactic::story::Corruption::complete : galactic::story::Corruption::failed,
            name == owner->story_planets.end() ? std::string{} : name->second, corruption_name(mission.choice.type)}, 0, 0, mission.planet});
    });
    // WGCH-103/108/190: a successful spy, credit siphon or corruption removal tells the story before the hero is consumed.
    impl_->world().set_ground_ability_story_handler([owner = impl_.get()](galactic::PlayerId player, galactic::PlanetId planet,
        const std::string& hero) -> core::Result<void> { return owner->story_hero_landed(player, planet, hero); });
    // WGCH-140: announce destruction before cleanup or flag writes.
    // WGCH-94: the scoring script's Galactic_Neutralized_Event, in the next story service like its other calls.
    impl_->world().set_neutralization_handler([owner = impl_.get()](galactic::TypeId victim, galactic::PlayerId neutralizer,
            galactic::TypeId neutralizer_type) -> core::Result<void> {
        return owner->call_scoring_neutralized(victim, neutralizer, neutralizer_type);
    });
    // WGEP-132: a native reconstruction restores the script with the calls it had, so nothing is told again.
    impl_->world().set_scoring_notice_handler([owner = impl_.get()](const galactic::GalacticSession::ScoringNotice& notice) {
        if (owner->has_scoring_script() && !owner->reconstructing_native_notices) owner->scoring_notices.push_back(notice);
    });
    impl_->world().set_planet_ruins_story_handler([owner = impl_.get()](galactic::PlanetId planet) -> core::Result<void> {
        const auto name = owner->story_planets.find(planet);
        galactic::story::TravelNotice notice;
        notice.kind = galactic::story::Travel::planet_destroyed;
        notice.planet = name == owner->story_planets.end() ? std::string{} : name->second;
        return owner->story_notice({std::nullopt, std::move(notice), 0, 0, planet});
    });
    impl_->world().set_technology_notice_handler([owner = impl_.get()](const auto& notice) -> core::Result<void> {
        if (notice.kind == galactic::GalacticSession::TechnologyNotice::Kind::assigned)
            if (auto told = owner->tech_assigned(notice.player, notice.tech, notice.previous); !told) return told;
        if (owner->technology_handler) {
            owner->world().note_native_output_published();
            return owner->technology_handler(notice);
        }
        return core::Result<void>::success();
    });
    // The Impl address survives moves and script ownership transfers.
    impl_->world().set_control_effects_handler([owner = impl_.get()](const auto effects, const auto planets) {
        return owner->control_notices(effects, planets);
    });
    impl_->world().set_script_conquest_handler([owner = impl_.get()](const auto& transfer, bool replay) -> core::Result<void> {
        const auto& effect = transfer.effect;
        if (transfer.lost_base && owner->story_engine) {
            if (owner->story_step) owner->story_step->starbases.erase(effect.planet);
            if (auto told = owner->tell_story_step_changes({{{effect.planet, transfer.lost_base}}, {}}); !told) return told;
        }
        if (!effect.owner_changed) return core::Result<void>::success(); // loss before departure
        auto& world = owner->world();
        if (auto told = world.with_conquest_view(transfer.at_count, [&] {
                return owner->conquest_notices(std::span(&effect, 1));
            }); !told) return told;
        if (!effect.first_capture) return core::Result<void>::success();
        auto balance = transfer.balance;
        if (!replay) {
            if (auto paid = pay_story_capture(world, effect, true); !paid) return paid;
            const auto snapshot = world.snapshot();
            for (const auto& account : snapshot->player_economy()->players)
                if (account.player == effect.new_owner) balance = account.credits;
        }
        if (!balance) return fail<void>("script capture has no balance");
        return world.with_conquest_view(transfer.at_balance, [&] {
            world.note_capture_reward(effect, world.snapshot()->events().size());
            // Compare subsequent changes against the balance just told, even at the cap.
            world.consume_story_credit(effect.new_owner);
            if (owner->story_step) {
                auto& credits = owner->story_step->credits;
                if (credits.contains(effect.new_owner)) credits.at(effect.new_owner) = *balance;
            }
            if (!owner->story_engine) return core::Result<void>::success();
            return owner->tell_story_step_changes({{}, {{effect.new_owner, balance->raw() / sim::math::Fixed::scale}}});
        });
    });
}
GameSession::GameSession(GameSession&&) noexcept = default;
GameSession& GameSession::operator=(GameSession&&) noexcept = default;
GameSession::~GameSession() = default;
core::Result<GameSession> GameSession::create(const galactic::GalacticSetup& setup) {
    for (const auto& entry : setup.outcomes) {
        auto application = decode_auto_resolve_outcome(entry.payload);
        if (!application || application.value().result.conflict != entry.conflict)
            return fail<GameSession>("unknown or malformed campaign outcome input");
    }
    auto galaxy = [&] {
        if (setup.interactive_seat.value && setup.uses_network_transport()) {
            auto canonical = setup; canonical.interactive_seat = {};
            return galactic::GalacticSession::create(canonical);
        }
        return galactic::GalacticSession::create(setup);
    }();
    if (!galaxy) return core::Result<GameSession>::failure(galaxy.error());
    return core::Result<GameSession>::success(GameSession(std::move(galaxy).value()));
}
core::Result<void> GameSession::check_replay_rules(const galactic::GalacticReplay& replay,
    std::uint64_t local_auto_resolve_fingerprint) const {
    const auto differs = [&](const galactic::AutoResolveSelection& rule) {
        return rule.solver == galactic::AutoResolveSolverId::modern && rule.fingerprint != local_auto_resolve_fingerprint;
    };
    // The room agrees its rules once, in the setup. A recorded change has no effect there (its execution refuses it), so only the
    // setup decides.
    if (galaxy().multiplayer())
        return differs(replay.setup.auto_resolve_selection)
            ? fail<void>("RevisedAutoResolve.xml differs from the multiplayer replay") : core::Result<void>::success();
    if (differs(replay.setup.auto_resolve_selection) ||
        std::any_of(replay.commands.begin(), replay.commands.end(), [&](const auto& command) {
            const auto* change = std::get_if<galactic::SetAutoResolve>(&command.payload);
            return change && differs(change->selection);
        }))
        return fail<void>("RevisedAutoResolve.xml differs from the solo replay");
    return core::Result<void>::success();
}
core::Result<GameSession> GameSession::from_replay(const galactic::GalacticReplay& replay, std::uint64_t local_auto_resolve_fingerprint) {
    if (auto valid = galactic::validate_replay(replay); !valid) return core::Result<GameSession>::failure(valid.error());
    auto created = create(replay.setup);
    if (!created) return created;
    if (auto checked = created.value().check_replay_rules(replay, local_auto_resolve_fingerprint); !checked)
        return core::Result<GameSession>::failure(checked.error());
    for (const auto& command : replay.commands)
        if (auto submitted = created.value().submit(command); !submitted) return core::Result<GameSession>::failure(submitted.error());
    if (auto staged = created.value().impl_->world().stage_native_replay(replay.native_effects, replay.final_tick_count, 0,
            replay.native_authors); !staged)
        return core::Result<GameSession>::failure(staged.error());
    return created;
}
core::Result<void> GameSession::set_galactic_ai_services(GalacticAiServices services) {
    if (impl_->failure || impl_->native_ai.state || !services.state)
        return fail<void>("native AI services need one owned state contributor at an inactive boundary");
    auto saved = services.state->capture();
    if (!saved) return core::Result<void>::failure(saved.error());
    auto encoded = script::foc::galactic_ai::encode_native_state(saved.value());
    if (!encoded) return core::Result<void>::failure(encoded.error());
    impl_->native_ai = std::move(services);
    return core::Result<void>::success();
}
core::Result<void> GameSession::configure_galactic_ai_services(GalacticAiFactory factory) {
    if (impl_->failure || impl_->native_ai.state || !factory)
        return fail<void>("native AI configuration requires a fresh owned boundary and factory");
    auto services = factory(impl_->world());
    if (!services) return core::Result<void>::failure(services.error());
    return set_galactic_ai_services(std::move(services).value());
}
core::Result<void> GameSession::restore_planet_access(std::span<const std::uint8_t> bytes) {
    if (impl_->failure || impl_->native_ai.state) return fail<void>("planet access must precede native AI reconstruction");
    auto restored = impl_->world().restore_planet_access(bytes);
    // Planet access is part of the parent's galaxy hash: a child kept the value from before it, so re-read it.
    if (restored && impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    return restored;
}
core::Result<void> GameSession::configure_native_replay_owners(NativeReplayConfigurator configure) {
    if (impl_->failure || !configure) return fail<void>("native reconstruction requires a typed owner configurator");
    return configure(impl_->world());
}
void GameSession::begin_native_reconstruction() noexcept { impl_->reconstructing_native_notices = true; }
core::Result<void> GameSession::finish_native_reconstruction(const sim::PartitionExecutor& executor) {
    if (auto applied = impl_->world().replay_native_barrier(executor); !applied) return applied;
    if (auto finished = impl_->world().finish_native_replay(); !finished) return finished;
    impl_->reconstructing_native_notices = false;
    // The effects applied here can reach a galaxy under a child (TL-20's removals), so re-read the child's copy.
    if (impl_->child) {
        auto hash = impl_->galaxy_hash();
        if (!hash) return core::Result<void>::failure(hash.error());
        impl_->child->galaxy_hash = std::move(hash).value();
    }
    return core::Result<void>::success();
}
bool GameSession::native_ai_installed() const noexcept { return impl_->native_ai.state && impl_->native_ai.controllers_installed; }
void GameSession::settle_scripts() noexcept {
    // A failure only concerns the session that is being thrown away.
    try { if (impl_ && impl_->scripts) static_cast<void>(impl_->scripts->settle_ai()); } catch (...) {}
}
core::Result<GalacticAiSave> GameSession::save_galactic_ai() const {
    if (impl_->failure) return core::Result<GalacticAiSave>::failure(*impl_->failure);
    GalacticAiSave save{impl_->tick, impl_->world().clock().galactic_frame, {}};
    // The late inline test schedule: a window body that is cut but not run finishes before its state is read.
    if (impl_->scripts)
        if (auto settled = impl_->scripts->settle_ai(); !settled) return core::Result<GalacticAiSave>::failure(settled.error());
    if (impl_->native_ai.state) {
        auto captured = impl_->native_ai.state->capture();
        if (!captured) return core::Result<GalacticAiSave>::failure(captured.error());
        save.state = std::move(captured).value();
    }
    return core::Result<GalacticAiSave>::success(std::move(save));
}
core::Result<void> GameSession::restore_galactic_ai(const GalacticAiSave& save) {
    if (impl_->failure || save.completed_tick != impl_->tick || save.galactic_frame != impl_->world().clock().galactic_frame
        || save.state.has_value() != static_cast<bool>(impl_->native_ai.state))
        return fail<void>("native AI restore boundary or adapter presence differs (tick "
            + std::to_string(save.completed_tick) + "/" + std::to_string(impl_->tick) + ", frame "
            + std::to_string(save.galactic_frame) + "/" + std::to_string(impl_->world().clock().galactic_frame)
            + ", adapter " + std::to_string(save.state.has_value()) + "/" + std::to_string(static_cast<bool>(impl_->native_ai.state))
            + ", failed " + std::to_string(static_cast<bool>(impl_->failure)) + ")");
    if (!save.state) return core::Result<void>::success();
    auto encoded = script::foc::galactic_ai::encode_native_state(*save.state);
    if (!encoded) return core::Result<void>::failure(encoded.error());
    auto restored = impl_->native_ai.state->restore(*save.state);
    // The parent's galaxy hash covers the AI's synchronization digest, which the restore above just replaced: a child kept the
    // value from before it, so re-read it (the other restore steps that move the parent do the same).
    if (restored && impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    // A save from inside a battle: its battle asks about the galaxy the machines that ran on bound when they made that save.
    if (restored) if (auto bound = impl_->bind_battle_galaxy(); !bound) return bound;
    return restored;
}
std::map<std::string, std::vector<std::uint8_t>> GameSession::restored_galactic_ai_components() const {
    return impl_->native_ai.state ? impl_->native_ai.state->restored_components() : std::map<std::string, std::vector<std::uint8_t>>{};
}
core::Result<void> GameSession::install_galactic_scripts(authoritative::ScriptScheduler ai,
    authoritative::ScriptScheduler story, const std::optional<authoritative::GalacticScriptSave>& saved,
    std::optional<authoritative::ScriptScheduler> objects) {
    if (impl_->scripts || impl_->failure || (!saved && impl_->tick != 0))
        return fail<void>("install galactic scripts once at creation or at a restored barrier");
    auto fresh = galactic::GalacticSession::create(impl_->galaxy.setup());
    if (!fresh) return core::Result<void>::failure(fresh.error());
    auto host = saved ? authoritative::ScriptedGalacticSession::restore_preserving(
                            impl_->galaxy, std::move(ai), std::move(story), *saved,
                            impl_->conflict_pause || impl_->summary_conflict != 0 || impl_->child.has_value() || impl_->staged.has_value(), std::move(objects))
                      : authoritative::ScriptedGalacticSession::create(std::move(fresh).value(), std::move(ai), std::move(story), std::move(objects));
    if (!host) return core::Result<void>::failure(host.error());
    if (!saved) host.value().parent_world() = std::move(impl_->galaxy);
    // WGP-146: bind service ownership to the adopted world as well as the shell.
    // The hosted barrier records History after AI; the world step must defer it.
    host.value().parent_world().defer_history_service(true);
    host.value().set_state_hasher(impl_->hasher);
    impl_->scripts.emplace(std::move(host).value());
    impl_->refresh_system_hold();
    impl_->world().enable_conflict_requests(impl_->conflict_services);
    impl_->world().defer_victory_tail(impl_->world().setup().victory.has_value());
    if (impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    return core::Result<void>::success();
}
bool GameSession::wants_tray_refresh() const noexcept {
    return impl_->story_engine && impl_->story_scripts && impl_->story_scripts->uses_tray_refresh();
}
void GameSession::bind_story_scripts(std::shared_ptr<const GalacticStoryScripts> scripts) noexcept {
    impl_->story_scripts = std::move(scripts);
}
authoritative::ScriptedGalacticSession* GameSession::galactic_scripts() noexcept {
    return impl_->scripts ? &*impl_->scripts : nullptr;
}
core::Result<std::optional<authoritative::ScriptAnswers>> GameSession::ask_scoring_script(
    const galactic::PlayerId player, const std::span<const std::string_view> controls) const {
    using Answers = core::Result<std::optional<authoritative::ScriptAnswers>>;
    auto& impl = *impl_;
    if (!impl.has_scoring_script()) return Answers::success({});
    auto& scripts = impl.scripts->story_scheduler();
    const auto instance = impl.story_scripts->scoring_instance();
    const auto running = scripts.instances();
    if (!std::binary_search(running.begin(), running.end(), instance)) return Answers::success({});
    namespace lua = authoritative;
    const auto handle = [](const galactic::PlayerId id) { return lua::Value{lua::Handle{script::foc::handle_player, id}}; };
    // No producer tells the resident script of a quit (WGP-180), so the question brings the recorded ones along.
    std::vector<lua::ScriptQuestion> questions;
    for (const auto quitter : impl.world().score_ledger().quits) questions.push_back({"Player_Quit_Event", {handle(quitter)}});
    const auto quits = questions.size();
    for (const auto control : controls)
        questions.push_back({"Get_Game_Stat_For_Control_ID", {handle(player), lua::Value::text(std::string(control)), lua::Value{false}}});
    auto asked = scripts.ask(instance, questions);
    if (!asked) return Answers::failure(asked.error());
    auto answers = std::move(asked).value();
    answers.values.erase(answers.values.begin(), answers.values.begin() + static_cast<std::ptrdiff_t>(quits));
    return Answers::success(std::move(answers));
}
core::Result<std::optional<authoritative::GalacticScriptSave>> GameSession::save_galactic_scripts() const {
    using Save = std::optional<authoritative::GalacticScriptSave>;
    if (impl_->failure) return core::Result<Save>::failure(*impl_->failure);
    if (!impl_->scripts) return core::Result<Save>::success({});
    auto saved = impl_->scripts->save_scripts();
    if (!saved) return core::Result<Save>::failure(saved.error());
    return core::Result<Save>::success(std::move(saved).value());
}
void GameSession::set_state_hasher(std::shared_ptr<sim::StateHasher> hasher) noexcept {
    if (impl_->scripts) impl_->scripts->set_state_hasher(hasher);
    else impl_->world().set_state_hasher(hasher);
    if (impl_->child) impl_->child->session.set_state_hasher(hasher);
    if (impl_->staged) impl_->staged->session.set_state_hasher(hasher);
    impl_->hasher = std::move(hasher);
}
void GameSession::set_state_hash_policy(const sim::StateHashPolicy policy) noexcept { impl_->hash_policy = policy; }
sim::StateHashPolicy GameSession::state_hash_policy() const noexcept { return impl_->hash_policy; }
void GameSession::set_control_effects_handler(galactic::GalacticSession::ControlEffectsHandler handler) { impl_->control_observer = std::move(handler); }
void GameSession::set_story_notice_handler(StoryNoticeHandler handler) { impl_->story_handler = std::move(handler); }
void GameSession::set_story_identities(std::map<galactic::PlanetId, std::string> planets,
    std::map<galactic::PlayerId, std::string> factions, std::map<galactic::TypeId, std::string> types, std::set<galactic::TypeId> heroes,
    std::set<galactic::TypeId> destroy_noticed) {
    impl_->story_planets = std::move(planets); impl_->story_factions = std::move(factions);
    impl_->story_types = std::move(types); impl_->story_heroes = std::move(heroes);
    impl_->story_destroy_noticed = std::move(destroy_noticed);
}
void GameSession::set_story_market_items(std::vector<std::string> names) { impl_->story_market_items = std::move(names); }
void GameSession::set_story_missions(std::map<std::string, std::vector<galactic::story::SubPlotDef>> plots) {
    impl_->story_missions = std::move(plots);
}
std::vector<GameStoryNotice> GameTick::observer_story_notices(galactic::PlayerId player) const {
    std::vector<GameStoryNotice> notices;
    if (!player) return notices;
    for (const auto& notice : story_notices) {
        if (notice.observer_planet && (!galaxy || std::none_of(galaxy->observations().begin(), galaxy->observations().end(), [&](const auto& row) {
            return row.player == player && row.planet == notice.observer_planet && row.discovered;
        }))) continue;
        if (notice.player ? *notice.player == player : notice.old_owner == player || notice.new_owner == player)
            notices.push_back(notice);
    }
    return notices;
}
void GameSession::set_movement_access_provider(galactic::GalacticSession::MovementAccessProvider provider) { impl_->world().set_movement_access_provider(std::move(provider)); }
void GameSession::set_entry_resolver(EntryResolver resolver) { if (impl_->assembling_layers()) impl_->layer(BattleLayer::space).services.entry = std::move(resolver); }
void GameSession::set_manual_ability_players(std::vector<sim::galactic::PlayerId> players) {
    impl_->manual_ability_players = std::move(players);
}
const std::vector<sim::galactic::PlayerId>& GameSession::manual_ability_players() const noexcept { return impl_->manual_ability_players; }
void GameSession::set_result_applier(ResultApplier applier) {
    if (!impl_->assembling_layers()) return;
    auto& target = impl_->layer(BattleLayer::space).services.apply;
    target = {};
    if (applier) target = [applier = std::move(applier)](auto& world, const auto&, const auto& result) {
        return applier(world, result);
    };
}
void GameSession::set_hero_defeat_resolver(HeroDefeatResolver resolver) { impl_->hero_resolver = std::move(resolver); }
core::Result<galactic::HeroSchedule> GameSession::schedule_hero_defeat(const galactic::HeroDefeat& defeat,
    const sim::PartitionExecutor& executor) {
    if (impl_->failure) return core::Result<galactic::HeroSchedule>::failure(*impl_->failure);
    auto scheduled = galactic::schedule_hero_return(impl_->return_state.heroes, defeat,
        impl_->world().clock().galactic_frame, impl_->world().snapshot()->planets());
    if (!scheduled) return scheduled;
    impl_->hero_notes.push_back(hero_defeat_note(defeat, scheduled.value(), impl_->return_state.heroes, impl_->world().clock().galactic_frame));
    if (auto admitted = impl_->world().apply_hero_defeat_victory(defeat, impl_->return_state.heroes, executor); !admitted)
        return core::Result<galactic::HeroSchedule>::failure(admitted.error());
    return scheduled;
}
void GameSession::set_hero_placement(galactic::HeroPlacement placement) { impl_->hero_placement = std::move(placement); }
void GameSession::set_live_hero_returns(LiveHeroReturns services) { impl_->live_hero_returns = std::move(services); }
void GameSession::set_story_spawner(StorySpawner spawner) { impl_->story_spawner = std::move(spawner); }
GameSession::RewardConquestHandler GameSession::reward_conquest_handler() {
    return [owner = impl_.get()](std::uint64_t sequence, const galactic::PoliticalControlEffect& effect) {
        auto& notices = owner->reward_notices[sequence];
        notices.conquests.push_back(effect);
        if (owner->repeats_recording()) notices.at_count = owner->world().snapshot();
        owner->world().note_story_notice(); // the existing notice entry gives replay the reward sequence
    };
}
std::function<void(std::uint64_t)> GameSession::reward_group_end_handler() {
    return [owner = impl_.get()](std::uint64_t sequence) {
        // A plot without a balance or base listener writes no story_changes entry.
        // Keep the paid view before another reward can change the account or cap.
        const auto reward = owner->reward_notices.find(sequence);
        if (reward != owner->reward_notices.end() && reward->second.at_count)
            reward->second.at_balance = owner->world().snapshot();
    };
}
void GameSession::set_story_rewards(StoryRewardApplier applier) { impl_->story_rewards = std::move(applier); }
void GameSession::set_debug_verbs(DebugVerbApplier applier) { impl_->debug_verbs = std::move(applier); }
void GameSession::set_battle_ai_types(std::function<BattleAiTypes()> read) { impl_->battle_ai_types = std::move(read); }
std::function<GameSession::BattleAiTypes()> GameSession::battle_ai_type_provider() const {
    // Layer services can be bound before the native AI and survive moves of the session.
    return [impl = impl_.get()] { return impl->battle_ai_types ? impl->battle_ai_types() : BattleAiTypes{}; };
}
std::shared_ptr<GameSession::AiControlSwitch> GameSession::ai_control_switch_slot() { return impl_->ai_control_switch; }
const std::optional<CampaignSwitchRequest>& GameSession::pending_campaign_switch() const noexcept { return impl_->campaign_switch; }
std::optional<CampaignSwitchRequest> GameSession::settle_campaign_switch() noexcept {
    return std::exchange(impl_->campaign_switch, std::nullopt);
}
const TacticalReturnState& GameSession::return_state() const noexcept { return impl_->return_state; }
core::Result<std::vector<std::uint8_t>> GameSession::save_return_state() const {
    if (impl_->failure) return core::Result<std::vector<std::uint8_t>>::failure(*impl_->failure);
    return core::Result<std::vector<std::uint8_t>>::success(encode_tactical_return_state(impl_->return_state));
}
core::Result<void> GameSession::restore_return_state(const std::span<const std::uint8_t> bytes) {
    auto saved = decode_tactical_return_state(bytes);
    if (!saved) return core::Result<void>::failure(saved.error());
    impl_->return_state = std::move(saved).value();
    impl_->world().sync_victory_hero_returns(impl_->return_state.heroes);
    // The hero returns move the parent world: a child kept its galaxy hash from before them, so re-read it.
    if (impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    return core::Result<void>::success();
}
core::Result<void> GameSession::set_interactive_seat(galactic::SeatId observer) {
    if (!observer.value && !impl_->interactive_seat.value) return core::Result<void>::success();
    const auto* seat = impl_->seat(observer);
    if (!seat || !seat->active || seat->kind != galactic::SeatKind::human)
        return fail<void>("interactive observer requires a fresh active human seat");
    const auto policy = impl_->world().multiplayer() ? galactic::SeatId{} : observer;
    if (policy == impl_->interactive_seat) return core::Result<void>::success();
    if (impl_->tick || impl_->summary_conflict)
        return fail<void>("interactive observer requires a fresh active human seat");
    impl_->interactive_seat = policy;
    return core::Result<void>::success();
}
sim::EntityId GameSession::battle_summary_hold() const noexcept { return impl_->summary_conflict; }
const BattleResult* GameSession::latest_tactical_result() const noexcept { return impl_->latest_result ? &*impl_->latest_result : nullptr; }
const ConflictRecord* GameSession::latest_tactical_context() const noexcept { return impl_->latest_context ? &*impl_->latest_context : nullptr; }
core::Result<void> GameSession::restore_latest_tactical_result(ConflictRecord context, BattleResult result) {
    if (!context.id || context.id != result.conflict || context.forces.size() != result.forces.size())
        return fail<void>("saved tactical summary does not match its context");
    for (std::size_t i = 0; i < context.forces.size(); ++i)
        if (context.forces[i].id != result.forces[i].id) return fail<void>("saved tactical summary force identity differs");
    impl_->latest_context = std::move(context); impl_->latest_result = std::move(result);
    return core::Result<void>::success();
}
void GameSession::clear_latest_tactical_result() noexcept { impl_->latest_result.reset(); impl_->latest_context.reset(); }
core::Result<void> GameSession::stage_auto_resolve_outcome(const AutoResolveOutcomeApplication& application) {
    if (impl_->failure || impl_->child || impl_->staged) return fail<void>("auto-resolve return needs an idle campaign boundary");
    auto bytes = encode_auto_resolve_outcome(application);
    if (!bytes) return core::Result<void>::failure(bytes.error());
    return impl_->world().stage_outcome({impl_->tick + 1, application.result.conflict, std::move(bytes).value()});
}
void GameSession::set_auto_resolve_outcome_services(AutoResolveOutcomeServices services) { impl_->outcome_services = std::move(services); }
std::vector<AutoResolveOutcomeApplication> GameSession::auto_resolve_history() const {
    std::vector<AutoResolveOutcomeApplication> records;
    for (std::size_t i = 0; i < impl_->outcome_history.size(); ++i) {
        const auto& entry = impl_->outcome_history[(impl_->outcome_record_index + i) % impl_->outcome_history.size()];
        if (entry) records.push_back(*entry);
    }
    return records;
}
void GameSession::clear_auto_resolve_history(bool keep_recorded) noexcept {
    for (auto& row : impl_->outcome_history)
        if (!keep_recorded || !row || !row->solver_record) row.reset();
    if (!keep_recorded) impl_->outcome_record_index = 0;
    if (!keep_recorded || !impl_->latest_auto_outcome || !impl_->latest_auto_outcome->solver_record)
        impl_->latest_auto_outcome.reset();
}
std::shared_ptr<const AutoResolveOutcomeApplication> GameSession::latest_auto_resolve_outcome() const noexcept { return impl_->latest_auto_outcome; }
void GameSession::set_auto_resolve_withdrawal(AutoResolveWithdrawal withdraw) { impl_->auto_withdraw = std::move(withdraw); }
void GameSession::set_auto_resolve_progress_reader(AutoResolveProgressReader reader) { impl_->auto_progress = std::move(reader); }
std::optional<AutoResolveProgress> GameSession::auto_resolve_progress() const {
    auto progress = auto_resolve_needs_service() && impl_->auto_progress ? impl_->auto_progress() : std::nullopt;
    // Solver attrition can clear retreat when no forces remain (WAR-46).
    // The session's first admitted command still owns this conflict's admission.
    if (progress && impl_->withdrawing_player) progress->withdraw_admitted = false;
    return progress;
}
bool GameSession::auto_resolve_needs_service() const noexcept {
    return impl_->auto_resolver && impl_->admission && (impl_->admission->arbitration.route == ConflictRoute::instant_auto
        || impl_->admission->arbitration.route == ConflictRoute::dialog_auto);
}
void GameSession::set_child_configurator(ChildConfigurator configure) { if (impl_->assembling_layers()) impl_->layer(BattleLayer::space).services.configure = std::move(configure); }
core::Result<void> GameSession::set_child_script_services(ScriptFactory scripts, ChildConfigurator configure) {
    return set_child_script_services(BattleLayer::space, std::move(scripts), std::move(configure));
}
core::Result<void> GameSession::set_child_script_services(BattleLayer layer, ScriptFactory scripts, ChildConfigurator configure) {
    if (impl_->child) return fail<void>("cannot replace child script services while a tactical child is active");
    if (!scripts || !configure) return fail<void>("child script services require a paired factory and configurator");
    auto& target = impl_->layer(layer);
    if (target.installed || impl_->staged || impl_->failure) return fail<void>("child script assembly cannot replace installed layer services");
    target.services.scripts = std::move(scripts); target.services.configure = std::move(configure);
    return core::Result<void>::success();
}
void GameSession::set_native_conflict_service(NativeConflictService service) {
    if (!impl_->assembling_layers()) return;
    impl_->layer(BattleLayer::land).services.native_admission = std::move(service);
    impl_->conflict_services = impl_->conflict_services || static_cast<bool>(impl_->layer(BattleLayer::land).services.native_admission);
    impl_->world().enable_native_invasions(static_cast<bool>(impl_->layer(BattleLayer::land).services.native_admission));
    impl_->world().enable_conflict_requests(impl_->conflict_services);
}
bool GameSession::has_pending_conflict_for_admission() const noexcept { return impl_->staged || impl_->admission; }
GameSession::NativeConflictReaders GameSession::native_conflict_readers() const {
    return {[owner = impl_.get()] { return owner->staged || owner->admission; },
        [owner = impl_.get()] { return owner->child || owner->staged || owner->admission || !owner->queued_admissions.empty()
            || !owner->waiting_admissions.empty() || (owner->world().pending_native_invasion() && !landing_to_come(owner->world())); }};
}
void GameSession::set_pending_retreat_planner(BattleLayer layer, PendingRetreatPlanner planner) {
    impl_->layer(layer).services.pending_retreat = std::move(planner);
}
void GameSession::set_conflict_service(ConflictService service, ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement) {
    if (!impl_->assembling_layers()) return;
    for (auto& layer : impl_->layers) {
        layer.services.admission = service;
    }
    auto& space = impl_->layer(BattleLayer::space).services;
    space.content = std::move(content); space.scripts = std::move(scripts); space.script_requirement = requirement;
    impl_->conflict_services = impl_->conflict_services || static_cast<bool>(service);
    impl_->world().enable_conflict_requests(impl_->conflict_services);
    impl_->world().defer_victory_tail(impl_->world().setup().victory.has_value());
}
core::Result<void> GameSession::install_conflict_layer(BattleLayer layer, ConflictLayerServices services) {
    auto& target = impl_->layer(layer);
    if (target.installed || impl_->child || impl_->staged || impl_->failure)
        return fail<void>("conflict layer services need one install before child construction");
    // Checkpoint assembly can supply an optional return consumer before the stock installer.
    if (!services.apply) services.apply = std::move(target.services.apply);
    target.services = std::move(services);
    target.installed = true;
    impl_->conflict_services = impl_->conflict_services || static_cast<bool>(target.services.admission)
        || static_cast<bool>(target.services.native_admission);
    impl_->world().enable_conflict_requests(impl_->conflict_services);
    impl_->world().enable_native_invasions(static_cast<bool>(impl_->layer(BattleLayer::land).services.native_admission));
    impl_->world().defer_victory_tail(impl_->world().setup().victory.has_value());
    return core::Result<void>::success();
}
core::Result<void> GameSession::add_conflict_parent_queries(BattleLayer layer, GalacticParentQueryFactory queries) {
    auto& target = impl_->layer(layer);
    if (!queries || target.queries_installed || impl_->child || impl_->staged)
        return fail<void>("conflict parent queries need one binding before child construction");
    *target.parent_queries = std::move(queries);
    target.queries_installed = true;
    return core::Result<void>::success();
}
bool GameSession::has_conflict_parent_queries(BattleLayer layer) const noexcept {
    return impl_->layer(layer).queries_installed;
}
GalacticParentQueryFactory GameSession::conflict_parent_queries(BattleLayer layer) const {
    return [queries = impl_->layer(layer).parent_queries](const ConflictRecord& record) {
        return *queries ? (*queries)(record) : GalacticParentQuery{};
    };
}
void GameSession::set_auto_resolve_registry_reset(AutoResolveRegistryReset reset) { impl_->auto_resolve_reset = std::move(reset); }
void GameSession::set_child_globals(ChildGlobals globals) {
    *impl_->child_globals = std::move(globals);
    if (impl_->late_globals) impl_->late_globals->bind(impl_->child_globals->link);
}
std::function<std::shared_ptr<script::foc::CampaignGlobals>()> GameSession::child_globals() const {
    if (!impl_->late_globals) impl_->late_globals = std::make_shared<LateCampaignGlobals>();
    return [globals = impl_->child_globals, late = impl_->late_globals]() -> std::shared_ptr<script::foc::CampaignGlobals> {
        if (globals->link) return globals->link;
        return late;
    };
}
AutoResolveForecast::Status forecast_status(const PendingConflictView& view, const galactic::AutoResolveSelection& rule) {
    using Status = AutoResolveForecast::Status;
    Status hidden = Status::ready;
    // A side that voted and waits for its opponent keeps its card (#14121), though its button is spent.
    const bool closed = view.alert && !view.alert->resolve_admitted
        && (view.alert->single_button || !view.alert->waiting_for_opponent);
    if (view.conflict.layer != BattleLayer::space && !view.land.active) hidden = Status::land; // no prompt that could show it
    else if (closed && !view.alert->single_button && !view.arbitration.forced_tactical)
        hidden = Status::unavailable;
    else if (view.arbitration.forced_tactical || closed)
        hidden = view.conflict.story_plot.empty() ? Status::forced : Status::story;
    else if (rule.solver != galactic::AutoResolveSolverId::modern) hidden = Status::original;
    else if (view.arbitration.overrun != OverrunLoser::none) hidden = Status::fallback;
    return hidden;
}

void GameSession::set_forecast_service(ForecastService service) { impl_->forecast_service = std::move(service); }
void GameSession::set_room_forecast_service(RoomForecastService service) { impl_->room_forecast_service = std::move(service); }
void GameSession::set_room_forecast_check(std::function<void(const std::string&)> report) { impl_->room_forecast_check = std::move(report); }

std::function<void(const std::string&)> GameSession::Impl::default_room_forecast_check() {
#ifndef NDEBUG
    return [](const std::string& message) { std::fprintf(stderr, "%s\n", message.c_str()); };
#else
    return {};
#endif
}
GameSession::Impl::RoomPrompt::Control GameSession::Impl::room_control(const ConflictRecord& conflict,
    const galactic::AutoResolveSelection& rule) const {
    return {conflict.id, rule, {human_side(conflict.invader), human_side(conflict.defender)},
        battle_ai_types ? battle_ai_types() : BattleAiTypes{}};
}
void GameSession::Impl::close_room_forecast() {
    room_prompt.reset();
    if (room_solve && room_solve->finished()) room_solve.reset();
}
ForecastPoll GameSession::Impl::room_forecast(const ConflictRecord& conflict, const galactic::AutoResolveSelection& rule,
    const galactic::PlayerId player) {
    auto control = room_control(conflict, rule);
    // The open prompt freezes the galaxy, so the fleets should never differ. If they do, the card follows them.
    std::vector<RoomPrompt::Fleet> fleets;
    for (const auto& fleet : world().snapshot()->fleets())
        if (fleet.orbit == conflict.planet && (fleet.owner == conflict.invader || fleet.owner == conflict.defender))
            fleets.push_back({fleet.id, fleet.owner, fleet.members});
    if (!room_prompt || room_prompt->control != control || room_prompt->forces != conflict.forces || room_prompt->fleets != fleets) {
        room_prompt.reset();
        room_prompt.emplace(RoomPrompt{std::move(control), conflict.forces, std::move(fleets), {}, {}});
    }
    if (!room_prompt->solve) {
        // One solve runs at a time and only the newest inputs wait, however often a seat drops and returns. This is asked again
        // on every published tick, so the waiting one starts by itself and nothing here waits.
        if (room_solve && !room_solve->finished()) return [] { return ForecastTicket{}; };
        room_solve = room_forecast_service(conflict, world().snapshot(), rule);
        if (!room_solve) return {};
        room_prompt->solve = room_solve;
    }
    auto& poll = room_prompt->cards[player];
    if (!poll) {
        struct Card { std::mutex mutex; ForecastTicket ticket; };
        auto view = world().view_snapshot({player});
        if (!view) view = world().snapshot(); // a game without map intelligence: the card finds no row and shows the enemy as unknown
        poll = [solve = room_prompt->solve, view = std::move(view), player, card = std::make_shared<Card>()] {
            if (!solve->finished()) return ForecastTicket{};
            const std::lock_guard lock(card->mutex);
            if (!card->ticket) card->ticket = solve->card(player, view);
            return card->ticket;
        };
    }
    return poll;
}
void GameSession::Impl::check_room_forecast(const ConflictRecord& conflict, const galactic::AutoResolveSelection& rule,
    const AutoResolveOutcomeApplication& outcome) const {
    // Never waits. A seat that left or returned in this very tick had no time to get a new card, so there is nothing to compare.
    if (!room_forecast_check || !room_prompt || !room_prompt->solve || !room_prompt->solve->finished()
        || room_prompt->control != room_control(conflict, rule) || room_prompt->solve->agrees(outcome)) return;
    room_forecast_check("auto-resolve forecast: the shared result of battle " + std::to_string(conflict.id)
        + " differs from the forecast shown on this machine");
}

bool GameSession::validate_forecast(sim::EntityId conflict, const ForecastTicket& ticket) const {
    if (impl_->world().multiplayer()) return true; // no local ticket decides whether a networked vote counts
    const auto view = pending_conflict_view();
    if (!view || !view->choice_ready || view->conflict.id != conflict) return true; // normal choice refusal owns closed conflicts
    if (!view->forecast || !ticket || view->forecast() != ticket)
        return false;
    const auto pinned = impl_->pinned_rules.find(conflict);
    const auto rule = pinned == impl_->pinned_rules.end()
        ? impl_->solver_override.value_or(impl_->world().setup().auto_resolve_selection) : pinned->second;
    return bool(impl_->forecast_service(view->conflict, impl_->world().snapshot(), rule, view->required.front(), ticket));
}

void GameSession::set_auto_resolver(AutoResolver resolve) { impl_->auto_resolver = std::move(resolve); }
void GameSession::set_conflict_viability(ConflictViability viability) { impl_->conflict_viability = std::move(viability); }
bool GameSession::has_auto_resolver() const noexcept { return static_cast<bool>(impl_->auto_resolver); }
void GameSession::set_auto_resolver_inputs(std::shared_ptr<const AutoResolverInputs> inputs) {
    impl_->resolver_inputs = std::move(inputs);
}
sim::galactic::AutoResolveSelection GameSession::auto_resolve_selection() const {
    return impl_->solver_override.value_or(impl_->world().setup().auto_resolve_selection);
}
const AutoResolverInputs* GameSession::auto_resolver_inputs() const {
    return impl_->resolver_inputs.get();
}
bool GameSession::saved_auto_resolve_rules_differ(std::uint64_t local_fingerprint) const {
    if (impl_->world().multiplayer()) return false;
    const auto differs = [&](const galactic::AutoResolveSelection& rule) {
        return rule.solver == galactic::AutoResolveSolverId::modern && rule.fingerprint != local_fingerprint;
    };
    return differs(impl_->solver_override.value_or(impl_->world().setup().auto_resolve_selection))
        || std::any_of(impl_->pinned_rules.begin(), impl_->pinned_rules.end(), [&](const auto& row) { return differs(row.second); });
}
std::vector<core::LoadNote> GameSession::report_auto_resolver_notes(const sim::PartitionExecutor& workers) {
    if (const auto* modern = modern_auto_resolver_inputs()) {
        static_cast<void>(auto_resolver_land_profiles(*modern, &workers)); // both sides
        impl_->resolver_notes_reported = true;
        return auto_resolver_load_notes(*modern);
    }
    if (!impl_->resolver_inputs) return {};
    release_auto_resolver_tables(*impl_->resolver_inputs);
    return auto_resolver_settings_notes(*impl_->resolver_inputs);
}
std::vector<core::LoadNote> GameSession::take_late_auto_resolver_notes() {
    if (!impl_->resolver_notes_wanted || impl_->resolver_notes_reported
        || !auto_resolver_profiles_ready(*impl_->resolver_inputs)) return {};
    impl_->resolver_notes_reported = true;
    auto notes = auto_resolver_load_notes(*impl_->resolver_inputs);
    for (const auto& read : auto_resolver_settings_notes(*impl_->resolver_inputs)) // the load reported these
        if (const auto at = std::find(notes.begin(), notes.end(), read); at != notes.end()) notes.erase(at);
    return notes;
}
const AutoResolverInputs* GameSession::modern_auto_resolver_inputs() const {
    const auto modern = sim::galactic::AutoResolveSolverId::modern;
    if (impl_->solver_override.value_or(impl_->world().setup().auto_resolve_selection).solver == modern
        || std::any_of(impl_->pinned_rules.begin(), impl_->pinned_rules.end(),
            [&](const auto& pin) { return pin.second.solver == modern; }))
        return impl_->resolver_inputs.get();
    return nullptr;
}
void GameSession::set_auto_resolve_checkpoint_services(AutoResolveStateWriter writer, AutoResolveStateReader reader) {
    impl_->auto_state_writer = std::move(writer); impl_->auto_state_reader = std::move(reader);
}
void GameSession::set_vote_progress(VoteProgress progress) { impl_->vote_progress = std::move(progress); }
core::Result<void> GameSession::configure_multiplayer_votes(std::uint64_t timeout_ticks) {
    if (!impl_->world().multiplayer() || impl_->tick || timeout_ticks >= galactic::galactic_max_ticks)
        return fail<void>("multiplayer voting needs an authored timeout at campaign creation");
    impl_->multiplayer_vote_timeout = timeout_ticks;
    set_vote_progress([impl = impl_.get()](const ConflictRecord& conflict, const auto& votes) {
        // GCMP-06 policy (owner rule of 2026-11-28, "Fight trumps Auto-Resolve"): the first Begin from any voting side
        // starts the battle at once; Auto-Resolve happens only when every voting side chose it; otherwise keep waiting
        // (the timeout turns missing votes into Begin). Only sides with an active human seat vote (a human fighting
        // the AI is a one-side vote).
        // DEV-43 (#9634): in a room whose agreed rule offers Retreat at the prompt, a Begin no longer starts the battle alone: every
        // voting side gets to decide first (Begin, Auto-Resolve or Retreat), or the timeout fills the missing votes; Retreat is a
        // command that ends the prompt at its own tick, so it beats a pending Begin. Fight still trumps Auto-Resolve once every
        // voting side has decided. With the rule off this is the policy above, unchanged. The voting sides are re-read from the live
        // seat table on every call, so a side whose last human left is no longer waited for.
        const bool wait_for_every_side = impl->world().setup().pending_retreat_allowed;
        bool missing = false, any_human = false, any_begin = false;
        for (const auto owner : {conflict.invader, conflict.defender}) {
            if (!impl->human_side(owner)) continue;
            any_human = true;
            const auto vote = votes.find(owner);
            if (vote == votes.end()) { missing = true; continue; }
            if (vote->second) {
                if (!wait_for_every_side) return core::Result<std::optional<bool>>::success(std::optional<bool>{true});
                any_begin = true;
            }
        }
        if (wait_for_every_side && !missing && any_begin) return core::Result<std::optional<bool>>::success(std::optional<bool>{true});
        // No voting side at all keeps the old answer (Begin); every voting side on Auto-Resolve selects it.
        return core::Result<std::optional<bool>>::success(missing ? std::optional<bool>{} : std::optional<bool>{!any_human});
    });
    return core::Result<void>::success();
}
void GameSession::set_auto_resolve_tags(const bool vote_default_tactical, const bool bypass_auto_resolve) noexcept {
    impl_->vote_default_tactical = vote_default_tactical; impl_->bypass_auto_resolve = bypass_auto_resolve;
}
void GameSession::set_conflict_gate(ConflictGate gate) { impl_->conflict_gate = std::move(gate); }
// #9377, #10158: the single-player pending-battle Begin starts the camera flight for either local side, for a space battle
// and a land invasion alike (WGUI-129).
bool GameSession::Impl::conflict_zoom_applies(const ConflictRecord& conflict) const {
    if (multiplayer_vote_timeout) return false;
    return human_side(conflict.invader) || human_side(conflict.defender);
}
bool GameSession::Impl::conflict_zoom_waiting() const {
    // The recorded Begin choice and route survive a checkpoint; an unfinished camera flight runs again after restore.
    if (!interactive_seat.value || !admission || !conflict_pause || zoom_released == admission->conflict.id
        || admission->arbitration.route != ConflictRoute::tactical || !conflict_zoom_applies(admission->conflict)) return false;
    const auto* local = seat(interactive_seat);
    if (!local) return false;
    const auto vote = votes.find(local->player);
    return vote != votes.end() && vote->second;
}
bool GameSession::Impl::unprompted_battle_waiting() const noexcept {
    return admission && conflict_pause && !staged && !child && votes.empty()
        && admission->arbitration.route == ConflictRoute::tactical;
}
bool GameSession::battle_entry_needs_service() const noexcept { return impl_->unprompted_battle_waiting(); }
const ConflictRecord* GameSession::pending_conflict() const noexcept { return impl_->admission ? &impl_->admission->conflict : nullptr; }
std::optional<PendingConflictView> GameSession::pending_conflict_view(galactic::SeatId observer) const {
    if (!impl_->admission) { impl_->close_room_forecast(); return std::nullopt; }
    const auto route = impl_->admission->arbitration.route;
    const bool choice_ready = impl_->conflict_pause
        && (route == ConflictRoute::pending_tactical || route == ConflictRoute::vote);
    PendingConflictView view{impl_->admission->conflict, impl_->admission->arbitration, choice_ready, {}, {}, {}, {}, false, {}};
    // WAR-08: AlwaysBypassAutoResolve shows the single-button alert (a presentation fact; the recorded arbitration is untouched).
    if (impl_->bypass_auto_resolve) view.arbitration.forced_tactical = true;
    // #14112: nothing can force a fight that has no Begin; Auto-Resolve stays its way out.
    view.land.active = (route == ConflictRoute::pending_tactical || route == ConflictRoute::vote) && impl_->land_prompt(view.conflict);
    if (view.land.active) view.arbitration.forced_tactical = false;
    for (const auto& [player, choice] : impl_->votes) view.votes.emplace_back(player, choice);
    for (const auto owner : {view.conflict.invader, view.conflict.defender})
        if (impl_->human_side(owner)) view.required.push_back(owner);
    view.vote_started = impl_->vote_started;
    view.zoom_wait = impl_->conflict_zoom_waiting();
    // DEV-43 (#9634): the retreat choice of the observing seat's side. An observer outside the fight sees it refused.
    view.retreat = choice_ready ? impl_->pending_retreat_offer(impl_->seat(observer))
        : PendingRetreatOffer{false, !view.land.active && impl_->pending_retreat_room_off() ? PendingRetreatRefusal::room_off : PendingRetreatRefusal::not_pending, 0};
    if (view.land.active && choice_ready) {
        const auto* seat = impl_->seat(observer);
        const bool chooses = seat && seat->active && seat->kind == galactic::SeatKind::human
            && (seat->player == view.conflict.invader || seat->player == view.conflict.defender) && !impl_->votes.contains(seat->player);
        view.land.auto_resolve = !observer.value || chooses;
        view.land.call_off = view.retreat.offered;
    }
    if (impl_->pending_alert) if (auto inputs = impl_->pending_alert(view.conflict)) {
        if (view.land.active) inputs->always_bypass = inputs->linked_tactical = inputs->tutorial_player
            = inputs->tutorial_forced = inputs->story_prevented = false;
        const auto vote = impl_->votes.find(inputs->local);
        view.alert = pending_battle_alert_view(view.conflict, *inputs, choice_ready,
            vote == impl_->votes.end() ? std::optional<bool>{} : vote->second);
    }
    if (impl_->multiplayer_vote_timeout) {
        view.alert.reset();
        const auto* seat = impl_->seat(observer);
        const bool fighting_side = seat && (seat->player == view.conflict.invader || seat->player == view.conflict.defender);
        // #8353: an active human outside the fight gets the same alert projection (same timer, same shell) to show
        // its read-only prompt, but only while a human side is actually voting; it carries no authority to answer.
        const bool passive_observer = seat && !fighting_side
            && (impl_->human_side(view.conflict.invader) || impl_->human_side(view.conflict.defender));
        if (seat && seat->active && seat->kind == galactic::SeatKind::human && (fighting_side || passive_observer)) {
            PendingBattleAlertInputs inputs;
            inputs.local = seat->player; inputs.active_mode = inputs.queue_tactical = inputs.multiplayer = true;
            inputs.authorized_issuer = fighting_side;
            inputs.always_bypass = view.arbitration.forced_tactical;
            inputs.untimed = impl_->untimed_votes();
            inputs.timeout_ms = *impl_->multiplayer_vote_timeout * 1000 / galactic::galactic_frames_per_second;
            inputs.elapsed_wall_ms = impl_->vote_started ? (impl_->tick - *impl_->vote_started) * 1000 / galactic::galactic_frames_per_second : 0;
            const auto vote = impl_->votes.find(seat->player);
            view.alert = pending_battle_alert_view(view.conflict, inputs, choice_ready,
                vote == impl_->votes.end() ? std::optional<bool>{} : vote->second);
            // The canonical session service owns MP defaults. Presentation never injects a second local timeout.
            view.alert->timeout_due = false;
        }
    }
    if (view.land.active && view.alert) view.alert->begin_admitted = view.alert->timeout_due = false;
    const auto* viewer = impl_->seat(observer);
    const bool playing = viewer && viewer->active && viewer->kind == galactic::SeatKind::human;
    // #14121: in a networked game every seat of a fighting side has its side's card. Everybody else has none.
    const bool room = impl_->world().multiplayer();
    const bool offered = room ? impl_->room_forecast_service && playing
            && std::find(view.required.begin(), view.required.end(), viewer->player) != view.required.end()
        : view.required.size() == 1 && impl_->forecast_service
            && (!observer.value || (playing && viewer->player == view.required.front()));
    if (choice_ready && offered) {
        const auto pinned = impl_->pinned_rules.find(view.conflict.id);
        const auto rule = pinned == impl_->pinned_rules.end()
            ? impl_->solver_override.value_or(impl_->world().setup().auto_resolve_selection) : pinned->second;
        using Status = AutoResolveForecast::Status;
        const auto hidden = forecast_status(view, rule);
        if (hidden != Status::ready) {
            auto result = std::make_shared<AutoResolveForecast>();
            result->status = hidden;
            view.forecast = [result] { return result; };
        } else if (room) {
            // The AI still acts in the tick that opens the vote (GFS-37), so the solve reads the state of the tick after it.
            // `vote_started` is that tick's number before it completed, `tick` counts the completed ones.
            if (impl_->vote_started && impl_->tick > *impl_->vote_started + 1)
                view.forecast = impl_->room_forecast(view.conflict, rule, viewer->player);
            else view.forecast = [] { return ForecastTicket{}; };
        } else view.forecast = impl_->forecast_service(view.conflict, impl_->world().snapshot(), rule, view.required.front(), {});
    }
    return view;
}
std::uint64_t GameSession::completed_tick() const noexcept { return impl_->tick; }
SessionMode GameSession::mode() const noexcept { return impl_->child ? SessionMode::battle : SessionMode::galaxy; }
const galactic::GalacticSession& GameSession::galaxy() const noexcept { return impl_->world(); }
const galactic::DebugUsedLatch& GameSession::debug_used() const noexcept { return impl_->debug_used; }
void GameSession::restore_debug_used(const galactic::DebugUsedLatch& latch) noexcept { impl_->debug_used = latch; }
void GameSession::restore_instant_build(const std::span<const galactic::PlayerId> players) {
    for (const auto player : players) impl_->world().set_instant_build(player, true);
}
galactic::story::RewardResult GameSession::apply_story_reward(const galactic::story::Reward& reward,
    const sim::PartitionExecutor& executor) {
    return impl_->apply_victory_reward(reward, executor);
}
galactic::story::RewardResult GameSession::Impl::apply_victory_reward(const galactic::story::Reward& reward,
    const sim::PartitionExecutor& workers) {
    namespace story = galactic::story;
    if (failure) return {story::RewardStatus::invalid, "game session has failed", {}};
    if (child) return {story::RewardStatus::unverified,
        "active tactical story monitor provider is unbound; parent victory is not addressed", {}};
    const bool pending = world().victory() && world().victory()->pending.has_value();
    auto result = story::apply(world(), reward, workers);
    const auto& monitor = world().victory();
    // WGS-179: registration notification is kind-gated, before maturation.
    if (!pending && monitor && monitor->pending && monitor->pending->kind == galactic::VictoryKind::story_forced) {
        const auto winner = monitor->pending->player;
        const auto found = std::find_if(monitor->context.players.begin(), monitor->context.players.end(),
            [&](const auto& p) { return p.player == winner; });
        story::BattleNotice notice; notice.kind = story::Battle::victory; notice.actor = winner;
        if (found != monitor->context.players.end()) notice.faction = found->faction;
        if (auto delivered = story_notice({std::nullopt, std::move(notice), 0, 0}); !delivered) {
            failure = delivered.error();
            return {story::RewardStatus::invalid, delivered.error().message, {}};
        }
    }
    return result;
}
core::Result<void> GameSession::restore_victory_state(const galactic::VictoryState& state) {
    auto restored = impl_->world().restore_victory_state(state);
    if (restored && impl_->child) {
        auto hash = impl_->galaxy_hash();
        if (!hash) return core::Result<void>::failure(hash.error());
        impl_->child->galaxy_hash = std::move(hash).value();
    }
    return restored;
}
core::Result<void> GameSession::restore_actor_representations(std::span<const std::uint8_t> census_section) {
    auto restored = impl_->world().restore_actor_representations(census_section);
    if (restored && impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    return restored;
}
std::string GameSession::hash_components() const { return impl_->hash_components(); }
std::string GameSession::state_sha256() const { core::work::bump(core::work::Kind::state_hash); auto hash = impl_->hash(); return hash ? std::move(hash).value() : std::string{}; }
core::Result<int> GameSession::timeline(ModeId id) const {
    if (id == ModeId{SessionMode::galaxy, 0}) return core::Result<int>::success(impl_->timelines->galaxy.value);
    const auto& child = impl_->timelines->child;
    if (child && child->mode == id) return core::Result<int>::success(child->value);
    return fail<int>("WGA-380: missing or mismatched timeline mode");
}
core::Result<int> GameSession::active_timeline() const {
    return timeline(impl_->timelines->child ? impl_->timelines->child->mode : ModeId{});
}
std::function<core::Result<int>()> GameSession::active_timeline_reader() const {
    return [weak = std::weak_ptr<Impl::TimelinePublication>(impl_->timelines)] {
        const auto owner = weak.lock();
        if (!owner) return fail<int>("WGA-380: timeline owner expired");
        return core::Result<int>::success(owner->child ? owner->child->value : owner->galaxy.value);
    };
}
std::shared_ptr<const ModeTimelineSnapshot> GameSession::historical_child_timeline() const {
    const auto& row = impl_->timelines->child ? impl_->timelines->child : impl_->timelines->historical;
    return row ? std::make_shared<const ModeTimelineSnapshot>(*row) : nullptr;
}
GameSession::ChildTimelineReaderFactory GameSession::child_timeline_reader_factory() const {
    return [weak = std::weak_ptr<Impl::TimelinePublication>(impl_->timelines)](ModeId id) -> ChildTimelineValueReader {
        const auto owner = weak.lock();
        auto slot = owner ? owner->child_slot : nullptr;
        if ((!slot || slot->snapshot.mode != id) && owner) slot = owner->historical_slot;
        if (slot && slot->snapshot.mode != id) slot.reset();
        return [weak, id, slot = std::move(slot)]() mutable -> core::Result<ModeTimelineSnapshot> {
            const auto current = weak.lock();
            if (!slot && current) {
                slot = current->child_slot;
                if (!slot || slot->snapshot.mode != id) slot = current->historical_slot;
                if (slot && slot->snapshot.mode != id) slot.reset();
            }
            if (!slot || (!slot->retired && !current)) return fail<ModeTimelineSnapshot>("WGA-380: child timeline missing, mismatched or expired");
            return core::Result<ModeTimelineSnapshot>::success(slot->snapshot);
        };
    };
}
GameSession::ChildTimelineReader GameSession::child_timeline_reader(ModeId id) const {
    return [reader = child_timeline_reader_factory()(id)]() mutable {
        using Snapshot = std::shared_ptr<const ModeTimelineSnapshot>;
        auto value = reader();
        if (!value) return core::Result<Snapshot>::failure(value.error());
        return core::Result<Snapshot>::success(std::make_shared<const ModeTimelineSnapshot>(std::move(value).value()));
    };
}
ModeTimelineState GameSession::save_timeline() const { return {impl_->timelines->galaxy.value, impl_->timelines->historical}; }
core::Result<void> GameSession::restore_timeline(const ModeTimelineState& saved) {
    if (saved.galaxy < 0 || (saved.historical_child &&
        (saved.historical_child->mode.mode != SessionMode::battle || !saved.historical_child->mode.conflict ||
         saved.historical_child->completed_tick > impl_->tick || saved.historical_child->value < 0)))
        return fail<void>("WGA-381: invalid saved mode timeline");
    impl_->timelines->galaxy = {{SessionMode::galaxy, 0}, impl_->tick, saved.galaxy};
    impl_->timelines->historical = saved.historical_child;
    impl_->timelines->historical_slot = saved.historical_child
        ? std::make_shared<Impl::ChildTimelinePublication>(Impl::ChildTimelinePublication{*saved.historical_child, true}) : nullptr;
    return core::Result<void>::success();
}
void GameSession::set_child_timeline_tech(ChildTimelineTech provider) { impl_->child_tech = std::move(provider); }
core::Result<void> GameSession::change_actor_current_type(sim::EntityId actor, sim::galactic::TypeId type) {
    return impl_->world().change_actor_current_type(actor, type);
}
core::Result<void> GameSession::set_ability_lifecycle(sim::EntityId actor, bool enabled, bool cancelled, galactic::AbilityKind kind) {
    return impl_->world().set_ability_lifecycle(actor, enabled, cancelled, kind);
}
void GameSession::set_corruption_mission_service(CorruptionMissionService service) { impl_->corruption_mission_service = std::move(service); }
void GameSession::set_story_battle_service(StoryBattleService service) { impl_->story_battle_service = std::move(service); }
void GameSession::set_corruption_mission_readiness(CorruptionMissionReadiness readiness) {
    impl_->corruption_mission_readiness = std::move(readiness);
}
core::Result<bool> GameSession::request_planet_ruins(galactic::PlanetId planet, bool destroy) {
    return impl_->world().request_planet_ruins(planet, destroy);
}
core::Result<void> GameSession::finish_corruption_mission(std::uint64_t request, galactic::CorruptionMissionState state) {
    return impl_->world().finish_corruption_mission(request, state);
}
void GameSession::set_technology_notice_handler(sim::galactic::GalacticSession::TechnologyNoticeHandler handler) {
    impl_->technology_handler = std::move(handler); // the session's own world handler forwards to it
}
core::Result<void> GameSession::apply_handoff_starting_tech(const std::int64_t level) {
    if (impl_->failure || impl_->tick != 0 || impl_->child || level < 0 || level > 5)
        return fail<void>("handoff technology needs a fresh campaign and a level in 0..5");
    const auto snapshot = impl_->world().snapshot();
    if (!snapshot || !snapshot->player_economy() || !snapshot->production())
        return fail<void>("handoff technology needs the campaign's player and production owners");
    std::vector<galactic::PlayerId> players;
    for (const auto& account : snapshot->player_economy()->players) players.push_back(account.player);
    std::sort(players.begin(), players.end());
    for (const auto player : players) {
        auto applied = impl_->world().set_technology({player, level, true, true});
        if (!applied) return core::Result<void>::failure(applied.error());
    }
    return core::Result<void>::success();
}
void GameSession::set_story_start(std::vector<galactic::GalacticSession::StoryCreationNotice> notices) {
    impl_->story_start_notices = std::move(notices);
}
core::Result<void> GameSession::install_story(galactic::story::Config config, std::vector<galactic::story::PlotRecord> plots,
    std::vector<galactic::story::SubPlotDef> subplots, std::vector<std::string> notes) {
    if (impl_->failure || impl_->story_engine || impl_->tick != 0)
        return fail<void>("install the story plots once, before the first step");
    if (subplots.empty()) return core::Result<void>::success(); // no plot, no engine: hashes stay as without a story
    impl_->story_config = config; // WST-44: a story mission's engine uses the same tables
    auto engine = galactic::story::Engine::create(config, std::move(plots), std::move(subplots));
    if (!engine) return core::Result<void>::failure(engine.error());
    impl_->story_engine.emplace(std::move(engine).value());
    // WST-31: orbit links and bounces reach the plots as STORY_ENTER / STORY_FLEET_BOUNCED, already in a fixed order;
    // a link also reaches them once per hero in the fleet or its transports as STORY_MOVE (heroes in ascending type id).
    // The world hook is installed only when a plot holds such an event, so a game without them pays nothing per link and
    // publishes no notice for it.
    const auto& installed = *impl_->story_engine;
    impl_->world().set_native_effect_replayer(galactic::NativeEffectKind::story_changes,
        [owner = impl_.get()](galactic::GalacticSession&, const galactic::NativeEffect& effect, const sim::PartitionExecutor&) {
            return owner->replay_story_step_changes(effect.payload);
        });
    if (installed.has_event_type("STORY_ENTER") || installed.has_event_type("STORY_MOVE") || installed.has_event_type("STORY_FLEET_BOUNCED")
        || installed.has_event_type("STORY_INVASION_BOUNCED"))
        impl_->world().set_fleet_story_handler([owner = impl_.get()](const galactic::GalacticSession::FleetStoryNotice& link) {
            return owner->story_fleet_notice(link, std::nullopt);
        });
    // WST-118: a landing order asks the plots first (story_landing). Installed only when a plot holds such an event.
    if (installed.has_event_type("STORY_LAND_ON") || installed.has_event_type("STORY_DEPLOY") || installed.has_event_type("STORY_INVASION_BOUNCED"))
        impl_->world().set_landing_story_handler([owner = impl_.get()](const galactic::GalacticSession::LandingStoryNotice& landing) {
            return owner->story_landing(landing);
        });
    // WST-33 / RGC-91: a completed build, a scripted creation, a reward's unit or a starting force reaches the plots as
    // STORY_CONSTRUCT and, for a starbase, as STORY_CONSTRUCT_LEVEL (both to every plot; the owner filter reads the planet's
    // owner). Installed only when a plot holds such an event.
    if (installed.has_event_type("STORY_CONSTRUCT") || installed.has_event_type("STORY_CONSTRUCT_LEVEL"))
        impl_->world().set_construct_story_handler([owner = impl_.get()](const galactic::GalacticSession::ConstructStoryNotice& built) {
            return owner->story_construct_notice(built);
        });
    // The start's orbit links; bind_story_rewards, which knows the campaign's plan, replaces them with the whole placement.
    for (auto& made : impl_->world().story_creations()) if (made.link) impl_->story_start_notices.push_back(std::move(*made.link));
    // WST-34: a battle loss reaches the plots as STORY_DESTROY once for the type and once more for the original type
    // when they differ (every plot, the owner filter decides); WST-35: a lost named hero also reaches them as
    // STORY_DEFEAT_HERO; WST-34: a lost hero or selectable object then reaches them as STORY_TACTICAL_DESTROY, again for
    // both types and with no planet. Installed only when a plot holds one of those events.
    const bool tactical_destroys = installed.has_event_type("STORY_TACTICAL_DESTROY");
    if (installed.has_event_type("STORY_DESTROY") || installed.has_event_type("STORY_DEFEAT_HERO") || tactical_destroys)
        impl_->world().set_loss_story_handler([owner = impl_.get(), tactical_destroys](const galactic::GalacticSession::LossStoryNotice& lost) -> core::Result<void> {
            const auto name = owner->story_planets.find(lost.planet);
            const auto type = owner->story_types.find(lost.type), original = owner->story_types.find(lost.original_type);
            const auto text = [&](const auto& at) { return at == owner->story_types.end() ? std::string{} : at->second; };
            if (lost.from_battle) for (auto& notice : galactic::story::destruction(text(type), text(original),
                    name == owner->story_planets.end() ? std::string{} : name->second, lost.owner))
                if (auto told = owner->story_notice({std::nullopt, std::move(notice), 0, 0, lost.planet}); !told) return told;
            if (owner->story_heroes.count(lost.original_type) != 0 && original != owner->story_types.end()) {
                galactic::story::LossNotice hero;
                hero.kind = galactic::story::Loss::hero_defeat; hero.type = original->second; hero.object_owner = lost.owner;
                hero.planet = name == owner->story_planets.end() ? std::string{} : name->second;
                if (auto told = owner->story_notice({std::nullopt, std::move(hero), 0, 0, lost.planet}); !told) return told;
            }
            if (tactical_destroys && owner->story_destroy_noticed.count(lost.type) != 0)
                for (auto& notice : galactic::story::tactical_destruction(text(type), text(original), lost.owner))
                    if (auto told = owner->story_notice({std::nullopt, std::move(notice), 0, 0, lost.planet}); !told) return told;
            return core::Result<void>::success();
        });
    // WST-111/113: the black-market and sabotage moments reach every plot: the menus opening as STORY_GENERIC
    // ("open_black_market_menu", "open_galactic_sabotage_menu"), a purchase as STORY_BUY_BLACK_MARKET (the item's name) and a
    // sabotaged structure as STORY_GALACTIC_SABOTAGE (its type); WST-141: a begun corruption or removal as STORY_GENERIC
    // ("increase_corruption", "decrease_corruption"). Installed only when a plot holds one of those events, or one
    // that hears a hero action land (WGCH-134); with only the latter the other moments stay untold.
    const bool ability_texts = installed.has_event_type("STORY_GENERIC") || installed.has_event_type("STORY_BUY_BLACK_MARKET")
        || installed.has_event_type("STORY_GALACTIC_SABOTAGE");
    if (ability_texts || installed.has_event_type("STORY_LAND_ON") || installed.has_event_type("STORY_DEPLOY"))
        impl_->world().set_ability_story_handler([owner = impl_.get(), ability_texts](
            const galactic::GalacticSession::AbilityStoryNotice& moment) -> core::Result<void> {
            using Kind = galactic::GalacticSession::AbilityStoryNotice::Kind;
            if (!ability_texts && moment.kind != Kind::hero_neutralized && moment.kind != Kind::hero_landed) return core::Result<void>::success();
            galactic::story::TextNotice notice;
            switch (moment.kind) {
            case Kind::black_market_opened: notice = {galactic::story::Text::generic, "open_black_market_menu", std::nullopt}; break;
            case Kind::sabotage_opened: notice = {galactic::story::Text::generic, "open_galactic_sabotage_menu", std::nullopt}; break;
            case Kind::hero_landed:
            case Kind::hero_neutralized: {
                // WGCH-134: every plot hears the hero land (land-on names no fleet, then deploy with its type); after a neutralization
                // the name follows (WST-84).
                const auto hero = owner->story_types.find(static_cast<galactic::TypeId>(moment.subject));
                if (owner->story_planets.contains(moment.planet))
                    if (auto told = owner->story_hero_landed(moment.player, moment.planet,
                            hero == owner->story_types.end() ? std::string{} : hero->second); !told) return told;
                if (!ability_texts || moment.kind == Kind::hero_landed) return core::Result<void>::success();
                notice = {galactic::story::Text::generic, "hero_neutralized", std::nullopt};
                break;
            }
            case Kind::corruption_begun: notice = {galactic::story::Text::generic, "increase_corruption", std::nullopt}; break; // WST-141
            case Kind::corruption_removal_begun: notice = {galactic::story::Text::generic, "decrease_corruption", std::nullopt}; break;
            case Kind::black_market_bought:
                if (moment.subject == 0 || moment.subject > owner->story_market_items.size()) return core::Result<void>::success();
                notice = {galactic::story::Text::black_market, owner->story_market_items[moment.subject - 1], std::nullopt};
                break;
            case Kind::structure_sabotaged: {
                const auto type = owner->story_types.find(static_cast<galactic::TypeId>(moment.subject));
                if (type == owner->story_types.end()) return core::Result<void>::success();
                notice = {galactic::story::Text::sabotage, type->second, std::nullopt};
                break;
            }
            case Kind::land_mission_skipped: { // WST-116
                const auto faction = owner->story_factions.find(moment.player);
                return owner->play_story_mission_won(faction == owner->story_factions.end() ? std::string{} : faction->second, moment.plot);
            }
            }
            return owner->story_notice({std::nullopt, std::move(notice), 0, 0, moment.planet});
        });
    // One line per loader note and engine refusal; refused or evaluator-less events are counted per kind and reason.
    impl_->story_notes = std::move(notes);
    for (const auto& row : impl_->story_engine->diagnostics())
        impl_->story_notes.push_back(row.subplot + " / " + row.event + ": " + row.what + ": " + row.reason);
    std::map<std::string, std::size_t> refused;
    for (const auto& row : impl_->story_engine->unavailable()) ++refused[row.what + ": " + row.reason];
    for (const auto& [text, count] : refused) impl_->story_notes.push_back(std::to_string(count) + " not run, " + text);
    return core::Result<void>::success();
}
const galactic::story::GoalsState* GameSession::story_goals(const galactic::story::Player owner) const noexcept {
    const auto at = impl_->story_goals.find(owner);
    return at == impl_->story_goals.end() ? nullptr : &at->second.state();
}
const std::set<galactic::TypeId>& GameSession::story_heroes() const noexcept { return impl_->story_heroes; }
const galactic::story::Engine* GameSession::story_engine() const noexcept {
    return impl_->story_engine ? &*impl_->story_engine : nullptr;
}
bool GameSession::fog_switched_off() const noexcept {
    // The battle takes its plot's reward a tick later, and a load can leave it without fog after the switch is on again.
    if (impl_->child && impl_->child_story)
        if (const auto& own = impl_->child_story->engine().state().fog_off) return *own;
    return impl_->story_engine && impl_->story_engine->state().fog_off.value_or(false);
}
const galactic::story::SpeechQueue* GameSession::battle_story_speech() const noexcept {
    return impl_->child && impl_->child_story ? &impl_->child_story->engine().speech() : nullptr;
}
const galactic::story::Engine* GameSession::battle_story_engine() const noexcept {
    return impl_->child && impl_->child_story ? &impl_->child_story->engine() : nullptr;
}
const GameSession::PendingLandMission* GameSession::pending_land_mission() const noexcept {
    return impl_->pending_land_mission ? &*impl_->pending_land_mission : nullptr;
}
core::Result<void> GameSession::apply_story_plot(const galactic::story::PlotCommand& command) {
    return story_plot_applier()(command);
}
std::function<core::Result<void>(const galactic::story::PlotCommand&)> GameSession::story_plot_applier() {
    // Threading precondition: the weak_ptr only detects a session that is already gone; it does not keep Impl alive (~Impl frees
    // regardless of token holders), so expired()-then-deref is safe only because this applier never runs concurrently with
    // session teardown. It is invoked solely from the ordered command commit of the AI service report
    // (foc::detail::commit_story_plot from ai_service.cpp, in command order on the session's own step thread), never from a
    // Lua worker or producer thread; teardown happens on that same owner thread.
    return [impl = impl_.get(), alive = std::weak_ptr<const bool>(impl_->story_plot_alive)](const galactic::story::PlotCommand& command) -> core::Result<void> {
        if (alive.expired()) {
            core::Diagnostic gone; gone.code = "EAWR-SCRIPT-0215"; gone.message = "the game session that owned this plot applier no longer exists";
            return core::Result<void>::failure(std::move(gone));
        }
        if (!impl->story_engine) {
            core::Diagnostic missing; missing.code = "EAWR-SCRIPT-0215"; missing.message = "no plot engine is installed for Get_Story_Plot";
            return core::Result<void>::failure(std::move(missing));
        }
        impl->world().note_native_output_published();
        return impl->story_engine->apply(command);
    };
}
namespace {
// What the sub-plot Lua scripts commit to the plot engine from the story service (WST-37, WST-55, WST-56). Like the plot
// applier it is bound to the session's heap state and runs only in the ordered commit of a story service, never on a
// Lua worker.
class StoryScriptSink final : public GalacticStorySink {
public:
    using Plot = std::function<core::Result<void>(const galactic::story::PlotCommand&)>;
    StoryScriptSink(galactic::story::Engine& engine, Plot plot, std::function<void()> published, std::weak_ptr<const bool> alive)
        : engine_(engine), plot_(std::move(plot)), published_(std::move(published)), alive_(std::move(alive)) {}
    core::Result<void> plot(const galactic::story::PlotCommand& command) override { return plot_(command); }
    core::Result<void> notify(const galactic::story::TextNotice& notice) override {
        if (alive_.expired()) return core::Result<void>::success();
        published_();
        return engine_.notify(std::nullopt, notice); // WST-14: absence broadcasts
    }
    void clear_flag(galactic::story::Player player, std::uint64_t planet, std::string_view name) override {
        if (alive_.expired()) return;
        published_();
        engine_.clear_ai_flag(player, planet, name);
    }
    bool flag(galactic::story::Player player, std::uint64_t planet, std::string_view name) const override {
        return !alive_.expired() && engine_.ai_flag(player, planet, name);
    }
private:
    galactic::story::Engine& engine_;
    Plot plot_;
    std::function<void()> published_;
    std::weak_ptr<const bool> alive_;
};

// A campaign with no story plot: there is no sub-plot an event, a flag or a plot edit could reach.
class NoStoryPlotSink final : public GalacticStorySink {
public:
    core::Result<void> plot(const galactic::story::PlotCommand&) override { return core::Result<void>::success(); }
    core::Result<void> notify(const galactic::story::TextNotice&) override { return core::Result<void>::success(); }
    void clear_flag(galactic::story::Player, std::uint64_t, std::string_view) override {}
    bool flag(galactic::story::Player, std::uint64_t, std::string_view) const override { return false; }
};
} // namespace

core::Result<void> GameSession::connect_story_link(const std::shared_ptr<GalacticStoryLink>& link) {
    if (!link || !impl_->scripts)
        return fail<void>("the story link needs the installed galactic schedulers");
    if (impl_->story_engine)
        link->bind(impl_->story_engine->definitions(), std::make_unique<StoryScriptSink>(*impl_->story_engine, story_plot_applier(),
            [impl = impl_.get()] { impl->world().note_native_output_published(); }, std::weak_ptr<const bool>(impl_->story_plot_alive)));
    else link->bind({}, std::make_unique<NoStoryPlotSink>());
    link->set_repeated_invasion([impl = impl_.get()](const auto planet, const auto transports) {
        return impl->repeat_script_landing(planet, transports);
    });
    impl_->scripts->set_story_command_committer([link, impl = impl_.get()](script::authoritative::ServiceReport& report) {
        // WST-57: a replayed landing of an earlier frontier has had every service that could order it.
        if (auto told = impl->tell_script_landings(false); !told) return told;
        // A story script thread that ended in an error releases the control locks its plot set (the plot's own lock
        // list is local presentation state; the failure list is deterministic, in ascending instance order).
        if (!report.thread_failures.empty() && impl->story_scripts)
            for (auto& plot : impl->story_scripts->subplots_of(report.thread_failures)) impl->failed_story_plots.insert(std::move(plot));
        // GUI requests are presentation only: route each one to the calling plot's owner, never to the world or a replay. One
        // request kind for one component of one issuer in this report supersedes an earlier one (the last value wins, the first
        // appearance keeps its place), so a script that repeats a request adds no rows; the plots of an issuer and the owners of
        // a plot are looked up once per report, not once per request.
        if (impl->story_scripts && impl->story_engine && !impl->repeats_recording()) {
            struct GuiRequest { std::uint64_t issuer{}; std::string name; std::vector<std::string> parameters; };
            std::vector<GuiRequest> requests;
            std::unordered_map<std::string, std::size_t> latest; // issuer + coalescing key -> index in `requests`
            for (const auto& command : report.presentation) {
                if (command.verb != verb_story_gui || command.arguments.size() < 2) continue;
                const auto* name = std::get_if<std::string>(&command.arguments[0].data);
                if (!name) continue;
                std::vector<std::string> parameters;
                bool valid = true;
                for (std::size_t i = 1; i < command.arguments.size(); ++i) {
                    const auto& value = command.arguments[i].data;
                    if (const auto* text = std::get_if<std::string>(&value)) parameters.push_back(*text);
                    else if (const auto* flag = std::get_if<bool>(&value)) parameters.push_back(*flag ? "1" : "0");
                    else if (const auto* number = std::get_if<script::numeric::LuaNumber>(&value))
                        parameters.push_back(script::numeric::decimal::format_shortest(script::numeric::ActiveBackend::to_binary64(number->repr)));
                    else { valid = false; break; }
                }
                if (!valid) continue;
                // The call name is the request's first argument and the component its first parameter.
                auto key = std::to_string(command.issuer) + '/' + story_gui_coalesce_key(*name, parameters.front());
                if (const auto found = latest.find(key); found != latest.end()) {
                    requests[found->second].name = *name;
                    requests[found->second].parameters = std::move(parameters);
                    continue;
                }
                latest.emplace(std::move(key), requests.size());
                requests.push_back({command.issuer, *name, std::move(parameters)});
            }
            if (!requests.empty()) {
                std::unordered_map<std::string, std::vector<galactic::story::Player>> owners_of_plot;
                for (const auto& definition : impl->story_engine->definitions()) owners_of_plot[definition.name].push_back(definition.owner);
                std::unordered_map<std::uint64_t, std::vector<galactic::story::Player>> owners_of_issuer;
                for (const auto& request : requests) {
                    auto found = owners_of_issuer.find(request.issuer);
                    if (found == owners_of_issuer.end()) {
                        std::vector<galactic::story::Player> owners;
                        const std::uint64_t issuer[]{request.issuer};
                        for (const auto& plot : impl->story_scripts->subplots_of(issuer))
                            if (const auto plots = owners_of_plot.find(plot); plots != owners_of_plot.end())
                                owners.insert(owners.end(), plots->second.begin(), plots->second.end());
                        found = owners_of_issuer.emplace(request.issuer, std::move(owners)).first;
                    }
                    for (const auto owner : found->second)
                        impl->story_presentation.push_back({owner, galactic::story::ConsumerRequest{
                            galactic::story::Consumer::gui, request.name, request.parameters}});
                }
            }
        }
        // WGUI-115: script advisor messages, for every player's HUD. Presentation only.
        if (!impl->repeats_recording()) {
            for (const auto& command : report.presentation) {
                if (command.verb != verb_game_message || command.arguments.size() != 1) continue;
                if (const auto* key = std::get_if<std::string>(&command.arguments[0].data))
                    impl->story_presentation.push_back({galactic::story::Player{}, galactic::story::ConsumerRequest{
                        galactic::story::Consumer::text, std::string(galactic::story::game_message_request), {*key}}});
            }
        }
        // WGUI-104: a script's advisor hint switch, for the HUD of the player it names. Presentation only.
        if (!impl->repeats_recording()) {
            for (const auto& command : report.presentation) {
                if (command.verb != verb_advisor_hints || command.arguments.size() != 3) continue;
                const auto* player = std::get_if<script::authoritative::Handle>(&command.arguments[0].data);
                const auto* mode = std::get_if<std::string>(&command.arguments[1].data);
                const auto* enabled = std::get_if<bool>(&command.arguments[2].data);
                if (!player || !mode || !enabled) continue;
                impl->story_presentation.push_back({static_cast<galactic::story::Player>(player->id), galactic::story::ConsumerRequest{
                    galactic::story::Consumer::control, std::string(galactic::story::advisor_hints_request), {*mode, *enabled ? "1" : "0"}}});
            }
        }
        // GOL-21: script particle objects, for every player to see. Presentation only.
        if (!impl->repeats_recording()) {
            std::optional<std::uint64_t> frame;
            for (const auto& command : report.presentation) {
                if (command.verb != verb_particle_attach || command.arguments.size() != 2) continue;
                const auto* object = std::get_if<std::string>(&command.arguments[0].data);
                const auto* type = std::get_if<std::string>(&command.arguments[1].data);
                if (!object || !type) continue;
                if (!frame) frame = impl->world().snapshot()->clock().galactic_frame;
                impl->particle_attaches.push_back({std::strtoull(object->c_str(), nullptr, 10), *type, *frame});
            }
        }
        // docs/ui/tray-lua-api.md: EawrTray requests, in call order, for the player each one names. Presentation only.
        if (!impl->repeats_recording())
            publish_story_tray_requests(report.presentation, impl->story_presentation);
        // legacy #6634: Letter_Box_In / Letter_Box_Out become a local presentation request for the calling plot's owner (the
        // viewer draws the bands). Unhashed, unsaved and not made in a replay, like the other story HUD requests; the commands
        // leave the report here, in command order, so the plot verbs below are unaffected.
        std::erase_if(report.commands, [&](const script::authoritative::ScriptCommand& command) {
            if (command.verb == verb_story_effect) {
                // #7132: Set_Tech_Level / Lock_Tech / Unlock_Tech, applied by the reward provider (SET_TECH_LEVEL as that story reward, but
                // held at the player's maximum, the other two as list moves of their own). A replay carries them in the native journal, so a
                // replayed script applies nothing.
                const auto& args = command.arguments;
                const auto text = [&](std::size_t at) { const auto* value = at < args.size() ? std::get_if<std::string>(&args[at].data) : nullptr; return value ? *value : std::string{}; };
                if (args.size() != 4) return true;
                galactic::story::Triggered record;
                record.event = std::string(script_effect_event) + text(0);
                record.reward_type = text(0);
                record.owner = static_cast<galactic::story::Player>(std::strtoull(text(1).c_str(), nullptr, 10));
                for (std::size_t slot = 0; slot < 2; ++slot) if (!text(2 + slot).empty()) record.reward_params[slot] = {text(2 + slot)};
                if (impl->repeats_recording()) {
                    const auto name = text(2), level = text(3);
                    pass_repeated_script_technology(impl->world(), {record.reward_type, record.owner, name, level});
                    return true;
                }
                // WST-126: the call kept the entry of its write. Without an ordered world host nothing was kept, and a full journal
                // refuses the write here: it must not end the session.
                impl->world().take_reserved_journal_entry();
                if (!impl->story_rewards || !impl->executor) {
                    impl->story_notes.push_back(record.reward_type + " from a script not applied: no reward provider is bound");
                    return true;
                }
                std::string note = "the galactic command journal is full";
                if (impl->world().native_journal_room() != 0) {
                    impl->world().note_native_output_published();
                    auto applied = impl->story_rewards(impl->world(), record, *impl->executor);
                    note = !applied ? applied.error().message : (applied.value().applied ? std::string{} : applied.value().note);
                }
                if (!note.empty()) {
                    auto line = record.reward_type + " from a script not applied: " + note;
                    if (impl->story_reported.insert(line).second) impl->story_notes.push_back(std::move(line));
                }
                return true;
            }
            if (command.verb == verb_stop_all_music || command.verb == verb_resume_mode_music) {
                const char* call = command.verb == verb_stop_all_music ? "STOP_ALL_MUSIC" : "RESUME_MODE_BASED_MUSIC";
                if (!impl->repeats_recording())
                    for (const auto& seat : impl->world().snapshot()->seats())
                        if (seat.kind == galactic::SeatKind::human && seat.active)
                            impl->story_presentation.push_back({seat.player,
                                galactic::story::ConsumerRequest{galactic::story::Consumer::control, call, {}}});
                return true;
            }
            if (command.verb != verb_letter_box) return false;
            const auto* direction = command.arguments.size() == 2 ? std::get_if<std::string>(&command.arguments[0].data) : nullptr;
            const auto* seconds = command.arguments.size() == 2 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
            if (!direction || !seconds || !impl->story_scripts || !impl->story_engine || impl->repeats_recording()) return true;
            const std::uint64_t issuer[]{command.issuer};
            for (const auto& plot : impl->story_scripts->subplots_of(issuer))
                for (const auto& definition : impl->story_engine->definitions())
                    if (definition.name == plot)
                        impl->story_presentation.push_back({definition.owner, galactic::story::ConsumerRequest{
                            galactic::story::Consumer::camera, *direction == "in" ? "LETTER_BOX_IN" : "LETTER_BOX_OUT", {*seconds}}});
            return true;
        });
        auto committed = link->commit(report);
        impl->world().drop_reserved_journal_entries(); // every order of this service has written its entry
        return committed;
    });
    return core::Result<void>::success();
}
void GameSession::set_feedback_notice_handler(sim::galactic::GalacticSession::FeedbackNoticeHandler handler) {
    impl_->world().set_feedback_notice_handler(std::move(handler));
}
core::Result<sim::math::Fixed> GameSession::set_technology_price_modifier(const sim::galactic::GalacticSession::TechnologyPriceWrite& write) {
    return impl_->world().set_technology_price_modifier(write);
}
core::Result<sim::galactic::GalacticSession::IncomeBlockerReceipt> GameSession::halt_planet_credits(
    sim::EntityId actor, sim::galactic::PlanetId planet) {
    return impl_->world().halt_planet_credits(actor, planet);
}
core::Result<bool> GameSession::remove_income_blocker(sim::galactic::PlanetId planet, sim::EntityId source) {
    return impl_->world().remove_income_blocker(planet, source);
}
core::Result<sim::galactic::GalacticSession::ProductionLockReceipt> GameSession::apply_production_lock(
    const sim::galactic::GalacticSession::ProductionLockWrite& write) {
    return impl_->world().apply_production_lock(write);
}
core::Result<std::int64_t> GameSession::set_technology(const sim::galactic::GalacticSession::TechnologyWrite& write) {
    return impl_->world().set_technology(write);
}
core::Result<std::int64_t> GameSession::increment_technology(sim::galactic::PlayerId player) {
    return impl_->world().increment_technology(player);
}
galactic::GalacticReplay GameSession::record() const {
    auto commands = impl_->executed;
    std::sort(commands.begin(), commands.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    const auto effects = impl_->world().native_effects();
    auto setup = impl_->world().setup(); setup.interactive_seat = impl_->interactive_seat;
    // The replay format numbers its journal from 1; a bounded session's window follows the dropped entries (#4058).
    std::vector<galactic::NativeEffect> window(effects.begin(), effects.end());
    for (auto& effect : window) effect.sequence -= impl_->world().native_dropped();
    // #10201: a paused-frame call-in of the tick that has not run yet is a command of that tick, so the recording ends after it.
    auto final_tick = impl_->tick;
    for (const auto& command : commands)
        if (const auto* order = std::get_if<galactic::TacticalLayerCommand>(&command.payload); order && order->paused)
            final_tick = std::max(final_tick, command.key.tick + 1);
    return {std::move(setup), final_tick, std::move(commands), std::move(window), impl_->world().native_authors()};
}
GameRecording GameSession::recording() const {
    return {record(), impl_->conflicts, impl_->load_fixups, impl_->admissions, impl_->conflict_services, impl_->history,
        impl_->multiplayer_vote_timeout};
}
const ConflictRecord* GameSession::conflict() const noexcept { return impl_->child ? &impl_->child->conflict : nullptr; }
const tactical::TacticalSession* GameSession::battle() const noexcept { return impl_->child ? &impl_->child->session.world() : nullptr; }
std::weak_ptr<const void> GameSession::battle_lifetime() const noexcept {
    return impl_->child ? std::weak_ptr<const void>(impl_->child->lifetime) : std::weak_ptr<const void>{};
}
std::optional<tactical::TacticalReplay> GameSession::battle_record() const {
    return impl_->child ? std::optional(impl_->child->session.record()) : impl_->last_battle;
}
core::Result<SeatBattleView> seat_battle_view(const GameTick& tick, const sim::SeatId id) {
    if (!tick.galaxy || !tick.battle) return fail<SeatBattleView>("seat has no battle view");
    const auto seats = tick.galaxy->seats();
    const auto seat = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == id; });
    const auto binding = std::find_if(tick.battle_seats.begin(), tick.battle_seats.end(), [&](const auto& row) { return row.seat == id; });
    const auto& state = tick.galaxy->seat_control();
    // A seat in a battle fights on a side; a seat whose join is still open, or that stayed on the galaxy (no battle player), has no view.
    if (seat == seats.end() || !seat->active || binding == tick.battle_seats.end() || binding->player == 0
        || (state && state->battle && !state->battle->resolved))
        return fail<SeatBattleView>("seat has no ready battle view");
    SeatBattleView view; view.completed_tick = tick.battle->completed_tick();
    view.perspective = binding->player; view.commandable = true;
    const auto players = tick.battle->players();
    const auto perspective = std::find_if(players.begin(), players.end(), [&](const auto& player) { return player.player_id == view.perspective; });
    if (perspective == players.end()) return fail<SeatBattleView>("battle perspective is absent");
    const auto mask = std::uint64_t{1} << static_cast<unsigned>(perspective - players.begin());
    for (const auto& instance : tick.battle->instances()) if ((instance.visible_to & mask) != 0) view.instances.push_back(instance);
    return core::Result<SeatBattleView>::success(std::move(view));
}
core::Result<SeatBattleView> GameSession::battle_view(const sim::SeatId id) const {
    if (!impl_->child) return fail<SeatBattleView>("seat has no battle view");
    GameTick tick; tick.galaxy = impl_->world().snapshot(); tick.battle = impl_->child->session.world().snapshot();
    tick.battle_seats = impl_->child->conflict.seats;
    return seat_battle_view(tick, id);
}
galactic::FactionControl GameSession::battle_controller(const galactic::PlayerId player) const noexcept {
    if (!impl_->child) return galactic::FactionControl::passive;
    if (const auto& policy = impl_->child->session.world().controller_policy(); policy) {
        for (const auto& faction : policy->factions) if (faction.player == player)
            return faction.mode == tactical::FactionController::humans ? galactic::FactionControl::human
                : faction.mode == tactical::FactionController::ai ? galactic::FactionControl::ai : galactic::FactionControl::passive;
    }
    for (const auto& binding : impl_->child->conflict.seats) {
        const auto* seat = impl_->seat(binding.seat);
        if (binding.player == player && seat && seat->active && seat->kind == galactic::SeatKind::human)
            return galactic::FactionControl::human;
    }
    const auto& state = impl_->world().seat_control();
    if (!state) return galactic::FactionControl::ai;
    const auto& controllers = state->control.controllers;
    const auto controller = std::find_if(controllers.begin(), controllers.end(), [&](const auto& row) { return row.player == player; });
    return controller == controllers.end() ? galactic::FactionControl::passive : controller->kind;
}
void GameSession::scramble_storage_for_testing() {
    impl_->world().scramble_storage_for_testing();
    if (impl_->child) impl_->child->session.scramble_storage_for_testing();
}
} // namespace eawr::campaign
