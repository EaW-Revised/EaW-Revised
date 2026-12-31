#include "galactic_ai_world.hpp"
#include "eawr/campaign/game_session.hpp"

namespace eawr::script::foc::ai {
Context GalacticWorld::goal_context(const PlayerAi& who, const Target* target) const {
    Context out; out.player = who.player; out.target = target;
    const auto* self = player(who.player);
    const bool chosen = self && self->enemy_chosen;
    if (chosen) out.enemy = self->enemy; // WGA-431: never chosen again
    for (const auto& other : setup_.players) {
        if (!chosen && !out.enemy && !other.neutral && !allied(who.player, other.player)) out.enemy = other.player;
        if (!out.human && other.human && !other.neutral) out.human = other.player;
    }
    return out;
}
namespace {
// The frame a planet's age token reads, or nothing for any other token.
std::optional<std::uint64_t> galactic::PlanetEventFrames::* planet_event(std::string_view token) {
    if (token == "TIMESINCESPACECONFLICT") return &galactic::PlanetEventFrames::space_conflict_end;
    if (token == "TIMESINCEGROUNDCONFLICT") return &galactic::PlanetEventFrames::ground_conflict_end;
    if (token == "TIMESINCECONVERSION") return &galactic::PlanetEventFrames::owner_change;
    return nullptr;
}
std::optional<std::uint64_t> galactic::PlayerConflictFrames::* player_event(std::string_view token) {
    if (token == "TIMESINCESPACEDEFENDER") return &galactic::PlayerConflictFrames::space_defender;
    if (token == "TIMESINCESPACEATTACKER") return &galactic::PlayerConflictFrames::space_attacker;
    if (token == "TIMESINCEGROUNDDEFENDER") return &galactic::PlayerConflictFrames::ground_defender;
    if (token == "TIMESINCEGROUNDATTACKER") return &galactic::PlayerConflictFrames::ground_attacker;
    return nullptr;
}
}
// GOL-17: a store bound only for scripts collects no stamps, so the ages come from the frames the galaxy itself keeps. They are
// the same for every player, a human one too.
std::optional<Real> GalacticWorld::script_event_age(const Context& context, std::optional<galactic::PlanetId> at, const Lookup& wanted) const {
    const auto* frames = bound().snapshot_->event_frames();
    if (!frames || wanted.tokens.size() != 2) return {};
    const auto& root = wanted.tokens[0];
    const auto now = bound().synchronized_frame_;
    if (const auto event = planet_event(wanted.tokens[1])) {
        if (root != "VARIABLE_TARGET" || !at || !planet(*at)) return {};
        const auto row = std::find_if(frames->planets.begin(), frames->planets.end(), [&](const auto& value) { return value.planet == *at; });
        return planet_event_age(row == frames->planets.end() ? std::nullopt : (*row).*event, now, setup_.logical_fps);
    }
    const auto event = player_event(wanted.tokens[1]);
    const auto who = root == "VARIABLE_SELF" ? std::optional{context.player} : root == "VARIABLE_ENEMY" ? context.enemy
        : root == "VARIABLE_HUMAN" ? context.human : std::nullopt;
    if (!event || !who || !player(*who)) return {};
    const auto row = std::find_if(frames->players.begin(), frames->players.end(), [&](const auto& value) { return value.player == *who; });
    return player_event_age(row == frames->players.end() ? std::nullopt : (*row).*event, now, setup_.logical_fps);
}
std::optional<Real> GalacticWorld::script_lookup(tactical::PlayerId owner, std::optional<galactic::PlanetId> at,
    const Lookup& wanted, const std::vector<Binding>& bindings) const {
    const auto reads = sequential_reads();
    if (wanted.tokens.size() < 2 || !bound().snapshot_ || !player(owner) || !refresh_economy_runtime()) return {};
    // Story flags and markup values are written into a campaign's own store as it plays. A store bound only for scripts holds
    // none of them, so these stay unavailable rather than reading as "never happened".
    const auto& head = wanted.tokens[1];
    if (head == "STORYTRIGGER" || head == "MARKUP") return {}; // Hints are authored markup (WGA-428): every store holds them.
    PlayerAi selected; selected.player = owner;
    const auto context = goal_context(selected, nullptr);
    if (planet_event(head) || player_event(head)) return script_event_age(context, at, wanted);
    auto& mine = shard(owner);
    const auto token = intern_token(mine, wanted.tokens, wanted.compiled);
    return read(GalacticQueryKey{context.player, context.enemy, context.human, at.value_or(0), token_of(mine, token).tokens,
        bindings, token}, ReadMode::read_only);
}
std::optional<Real> GalacticWorld::evaluate(const Engine& engine, std::string_view name,
    tactical::PlayerId owner, const Target* target) const {
    if (!player(owner)) return {};
    PlayerAi selected; selected.player = owner;
    const auto context = goal_context(selected, target);
    return evaluate(engine, name, context);
}
std::optional<Real> GalacticWorld::evaluate(const Engine& engine, std::string_view name, const Context& context) const {
    if (!player(context.player)) return {};
    const auto* equation = engine.data().equations.find(name); if (!equation) return {};
    AiRandom random;
    random.set_seed(setup_.seed + (context.player + 1U) * 0x83U + 0x12345678U + crc32(equation->name)
        + crc32(context.target ? context.target->name : "")); // PE-12
    return perception(engine, *equation, context, random);
}
std::optional<Real> GalacticWorld::evaluate_read_only(const Engine& engine, std::string_view name,
    tactical::PlayerId owner, const Target* target) const {
    if (!player(owner)) return {};
    PlayerAi selected; selected.player = owner;
    return evaluate_read_only(engine, name, goal_context(selected, target));
}
std::optional<Real> GalacticWorld::evaluate_read_only(const Engine& engine, std::string_view name, const Context& context) const {
    if (!player(context.player)) return {};
    const auto* equation = engine.data().equations.find(name); if (!equation) return {};
    AiRandom random;
    random.set_seed(setup_.seed + (context.player + 1U) * 0x83U + 0x12345678U + crc32(equation->name)
        + crc32(context.target ? context.target->name : "")); // PE-12
    return perception_read_only(engine, *equation, context, random);
}
bool GalacticWorld::has_profile(tactical::PlayerId owner) const {
    const auto* seat = player(owner);
    return seat && (seat->ai || seat->profile);
}
// WGA-65/80/81: reads the retained parent only; nothing is published there and no service runs. A human seat with an assigned
// type is asked the same way as a computer player: its context comes from the parent's setup, not from an engine player.
GalacticContextAnswer evaluate_in_galactic_context(const GalacticParentContext& parent,
    std::string_view name, tactical::PlayerId owner) {
    using Refusal = GalacticContextAnswer::Refusal;
    if (!parent.campaign_child || !parent.manager || !parent.world || !parent.conflict_planet) return Refusal::no_parent;
    if (!parent.manager->data().equations.find(name)) return Refusal::unknown_equation;
    if (!parent.manager->target_list(owner)) { // not a player the computer plays here
        if (!parent.world->has_profile(owner)) return Refusal::no_profile;
        if (parent.world->seated_ai(owner) || !parent.manager->galactic_players_ready()) return Refusal::no_manager;
    }
    const auto* target = parent.manager->target_of_object(parent.conflict_planet);
    if (!target) return Refusal::failed;
    if (parent.timeline_value) return parent.world->evaluate_with_timeline(*parent.manager, name, owner, target, *parent.timeline_value);
    if (parent.timeline) {
        if (parent.timeline->mode.mode != campaign::SessionMode::battle || !parent.timeline->mode.conflict) return Refusal::failed;
        return parent.world->evaluate_with_timeline(*parent.manager, name, owner, target, parent.timeline->value);
    }
    return parent.world->evaluate_read_only(*parent.manager, name, owner, target);
}
core::Result<Real> GalacticQueries::equation(std::string_view name, const galactic_ai::QueryContext& query) const {
    if (query.manager != galactic_ai::Mode::galactic || !world_.available())
        return core::Result<Real>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic equation requires its retained manager"));
    const auto* equation = manager_.data().equations.find(name);
    const auto* target = query.target ? manager_.target_of_object(*query.target) : nullptr;
    if (!equation || (query.target && !target))
        return core::Result<Real>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic equation or target is absent"));
    PlayerAi selected; selected.player = query.self;
    auto context = world_.goal_context(selected, target);
    if (query.enemy) context.enemy = query.enemy;
    if (query.human) context.human = query.human;
    const Engine::DecidingPlayer deciding(manager_, query.self); // WGA-525
    const auto value = world_.evaluate(manager_, name, context);
    if (value) return core::Result<Real>::success(*value);
    return core::Result<Real>::failure(detail::make_error(authoritative::codes::missing_api, "galactic equation needs an unavailable token or context capability: " + std::string(name)));
}
} // namespace eawr::script::foc::ai
