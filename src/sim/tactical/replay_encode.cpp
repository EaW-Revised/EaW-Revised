#include "replay_internal.hpp"

#include <optional>


namespace eawr::sim::tactical {
using namespace replay_detail;

namespace {
[[nodiscard]] std::vector<std::uint8_t> skirmish_body(const ReplaySkirmishSetup& setup) {
    std::vector<std::uint8_t> bytes;
    const auto text = [&](const std::string& value) {
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    };
    text(setup.map);
    text(setup.map_sha256);
    const auto& match = setup.match;
    const SkirmishMatchPolicy policy{match.allow_heroes, match.allow_superweapons,
        match.free_starting_units, match.pre_built_base};
    sim::detail::append_u32(bytes, policy.disabled_flags() | (match.allow_random_events ? 16U : 0U)
        | (setup.campaign_origin ? 32U : 0U));
    sim::detail::append_i64(bytes, match.credits.raw());
    for (const auto value : {match.start_tech, match.max_tech, match.game_timer, match.win_integer, match.auto_resolve})
        sim::detail::append_i64(bytes, value);
    sim::detail::append_i64(bytes, match.win_float.raw());
    text(match.win_condition);
    text(match.tactical_win_condition);
    sim::detail::append_u32(bytes, setup.victory_condition);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(setup.slots.size()));
    for (const auto& slot : setup.slots) {
        sim::detail::append_u32(bytes, slot.player);
        sim::detail::append_u32(bytes, (slot.human ? 1U : 0U) | (static_cast<std::uint32_t>(slot.difficulty) << 1U));
        sim::detail::append_u32(bytes, slot.colour_index.value_or(std::numeric_limits<std::uint32_t>::max()));
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(slot.fleet.size()));
        for (const auto& type : slot.fleet) text(type);
    }
    return bytes;
}

// #3644 OBJT record, 64 bytes: tick, unit, sequence, ability, action, flags (bit 0: position), zero word,
// target, position (zero without the flag).
void append_object_turn(std::vector<std::uint8_t>& bytes, const ObjectTurnRecord& record) {
    const auto& use = record.use;
    sim::detail::append_u64(bytes, record.tick);
    sim::detail::append_u64(bytes, use.unit);
    sim::detail::append_u64(bytes, use.sequence);
    bytes.push_back(static_cast<std::uint8_t>(use.ability));
    bytes.push_back(static_cast<std::uint8_t>(use.action));
    sim::detail::append_u16(bytes, use.position ? 1U : 0U);
    sim::detail::append_u32(bytes, 0);
    sim::detail::append_u64(bytes, use.target);
    const math::Vec3 position = use.position.value_or(math::Vec3{});
    sim::detail::append_i64(bytes, position.x.raw());
    sim::detail::append_i64(bytes, position.y.raw());
    sim::detail::append_i64(bytes, position.z.raw());
}
} // namespace

std::optional<std::uint16_t> peek_replay_format_version(
    const std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() < replay_magic.size() + 2
        || !std::equal(replay_magic.begin(), replay_magic.end(), bytes.begin())) {
        return std::nullopt;
    }
    return static_cast<std::uint16_t>(
        bytes[8] | static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[9]) << 8U));
}

core::Result<std::vector<std::uint8_t>> write_replay(const TacticalReplay& replay) {
    using Bytes = std::vector<std::uint8_t>;
    const auto validated = validate_replay(replay);
    if (!validated) {
        return core::Result<Bytes>::failure(validated.error());
    }
    const auto metadata = replay.setup.skirmish ? skirmish_body(*replay.setup.skirmish) : std::vector<std::uint8_t>{};
    Bytes native;
    if (replay.setup.native_scene) {
        const auto& scene = *replay.setup.native_scene;
        sim::detail::append_u32(native, 1);
        sim::detail::append_u32(native, scene.multiplayer ? 1U : 0U);
        for (const auto* names : {&scene.source_types, &scene.source_obstacles, &scene.battle_types}) {
            sim::detail::append_u32(native, static_cast<std::uint32_t>(names->size()));
            for (const auto& name : *names) {
                sim::detail::append_u16(native, static_cast<std::uint16_t>(name.size()));
                native.insert(native.end(), name.begin(), name.end());
            }
        }
    }
    Bytes controllers;
    if (replay.setup.controllers) {
        detail::append_controller_policy(controllers, *replay.setup.controllers);
        sim::detail::append_u32(controllers, static_cast<std::uint32_t>(replay.setup.units.size()));
        for (const auto& unit : replay.setup.units) detail::append_controller_unit(controllers, unit);
        if (controllers.size() > std::numeric_limits<std::uint16_t>::max())
            return fail<Bytes>(diagnostic_codes::resource_limit, "controller extension exceeds header framing limit", {});
    }
    Bytes campaign;
    Bytes market_purchases;
    Bytes tsw_bytes; // TSW-03/04
    Bytes story_bytes; // WST-45
    if (replay.setup.story) sim::detail::append_u32(story_bytes, 1);
    Bytes opening_bytes; // OA-01..05
    if (replay.setup.opening_arrival) {
        sim::detail::append_u32(opening_bytes, 1); // opening-arrival extension version
        sim::detail::append_u32(opening_bytes, replay.setup.opening_arrival->held ? 1U : 0U);
        for (const auto id : replay.setup.opening_arrival->units) sim::detail::append_u64(opening_bytes, id);
    }
    Bytes carriers;
    const auto carrier_count = std::count_if(replay.setup.units.begin(), replay.setup.units.end(),
        [](const auto& unit) { return unit.purchase_type != 0 || !unit.contained.empty(); });
    const auto node = [&](auto&& self, Bytes& body, const CarriedObject& object) -> void {
        sim::detail::append_u64(body, object.entity_id);
        sim::detail::append_u64(body, object.type_id);
        sim::detail::append_u64(body, object.parent);
        sim::detail::append_u32(body, (object.named_hero ? 1U : 0U) | (object.generic_hero ? 2U : 0U)
            | (object.combat_preserved ? 4U : 0U));
        sim::detail::append_u32(body, static_cast<std::uint32_t>(object.members.size()));
        for (const auto& member : object.members) self(self, body, member);
    };
    if (carrier_count != 0) {
        sim::detail::append_u32(carriers, 1);
        sim::detail::append_u32(carriers, static_cast<std::uint32_t>(carrier_count));
        for (const auto& unit : replay.setup.units) if (unit.purchase_type != 0 || !unit.contained.empty()) {
            sim::detail::append_u64(carriers, unit.entity_id);
            sim::detail::append_u64(carriers, unit.purchase_type);
            sim::detail::append_u32(carriers, static_cast<std::uint32_t>(unit.contained.size()));
            for (const auto& object : unit.contained) node(node, carriers, object);
        }
    }
    if (replay.setup.tsw) {
        const auto& tsw = *replay.setup.tsw;
        sim::detail::append_u32(tsw_bytes, 1);
        sim::detail::append_u32(tsw_bytes, static_cast<std::uint32_t>(tsw.targets.size()));
        for (const auto& target : tsw.targets) {
            sim::detail::append_u32(tsw_bytes, target.record);
            sim::detail::append_u32(tsw_bytes, 0);
            sim::detail::append_u64(tsw_bytes, target.faction);
            sim::detail::append_u64(tsw_bytes, target.type);
            sim::detail::append_i64(tsw_bytes, target.position.x.raw());
            sim::detail::append_i64(tsw_bytes, target.position.y.raw());
            sim::detail::append_i64(tsw_bytes, target.position.z.raw());
            sim::detail::append_i64(tsw_bytes, target.yaw_degrees.raw());
        }
        sim::detail::append_u32(tsw_bytes, tsw.conflict
            ? 1U | (tsw.conflict->planet_destroyable ? 2U : 0U) | (tsw.conflict->planet_destroyed ? 4U : 0U)
                | (tsw.conflict->leader_kill_winner != 0 ? 8U : 0U) : 0U);
        sim::detail::append_u32(tsw_bytes, tsw.conflict ? tsw.conflict->defender : 0U);
        if (tsw.conflict && tsw.conflict->leader_kill_winner != 0) sim::detail::append_u32(tsw_bytes, tsw.conflict->leader_kill_winner);
    }
    if (replay.setup.campaign) {
        const auto& binding = *replay.setup.campaign;
        // 7 = base, + 1 with the reserve order, + 2 with the retreat heading (WR-90), + 4 with difficulty scales (WGT-128),
        // + 8 with ability locks (WST-41), + 16 with the retreat blocks (WST-43), + 32 with the defender a neutral healer
        // serves (WSH-01), + 64 with the reinforcement blocks (WST-43), + 128 with the fog off (WST-42), + 256 with the
        // network marks (WGT-30), + 512 with directed starting relations (SSU-11).
        sim::detail::append_u32(campaign, 7U + (binding.reserve_order.empty() ? 0U : 1U) + (binding.retreat_heading ? 2U : 0U)
            + (binding.difficulty.empty() ? 0U : 4U) + (binding.ability_locks.empty() ? 0U : 8U)
            + (binding.retreat_blocked.empty() ? 0U : 16U) + (binding.defender ? 32U : 0U)
            + (binding.reinforcement_blocked.empty() ? 0U : 64U) + (binding.fog_off ? 128U : 0U)
            + (binding.network_conflict ? 256U : 0U) + (binding.relations.empty() ? 0U : 512U));
        // The location flags: 1 corrupted (WGCH-204), 2 the planet was destroyed before the battle (WSW-07).
        sim::detail::append_u32(campaign, (binding.corrupted ? 1U : 0U) | (binding.planet_destroyed ? 2U : 0U));
        sim::detail::append_i64(campaign, binding.corruption_price_multiplier.raw());
        sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.players.size()));
        for (const auto& p : binding.players) {
            sim::detail::append_u32(campaign, p.player);
            sim::detail::append_i64(campaign, p.credits.raw());
            sim::detail::append_u32(campaign, p.population_cap);
            sim::detail::append_u32(campaign, (p.ai ? 1U : 0U) | (p.strategic_credits ? 2U : 0U) | (p.tutorial ? 4U : 0U));
            sim::detail::append_i64(campaign, p.reinforcement_yaw.raw());
            sim::detail::append_u32(campaign, p.start_tech);
            sim::detail::append_u32(campaign, p.max_tech);
            sim::detail::append_i64(campaign, p.credit_multiplier.raw());
            sim::detail::append_i64(campaign, p.ai_build_time_multiplier.raw());
            sim::detail::append_i64(campaign, p.credit_cap->raw());
            sim::detail::append_i64(campaign, p.strategic_credits.value_or(math::Fixed{}).raw());
        }
        sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.reserves.size()));
        for (const auto& r : binding.reserves) {
            sim::detail::append_u64(campaign, r.id);
            sim::detail::append_u64(campaign, r.type);
            sim::detail::append_u32(campaign, r.owner);
            sim::detail::append_u32(campaign, r.restricted ? 1U : 0U);
            sim::detail::append_u64(campaign, r.purchase_type);
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(r.contained.size()));
            for (const auto& object : r.contained) node(node, campaign, object);
        }
        sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.upgrades.size()));
        for (const auto& u : binding.upgrades) {
            sim::detail::append_u64(campaign, u.type);
            sim::detail::append_u64(campaign, u.holder);
            sim::detail::append_u32(campaign, u.owner);
        }
        sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.population_registered.size()));
        for (const auto id : binding.population_registered) sim::detail::append_u64(campaign, id);
        sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.victory_leaders.size()));
        for (const auto id : binding.victory_leaders) sim::detail::append_u64(campaign, id);
        sim::detail::append_u64(campaign, binding.victory_station);
        if (!binding.reserve_order.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.reserve_order.size()));
            for (const auto id : binding.reserve_order) sim::detail::append_u64(campaign, id);
        }
        if (binding.retreat_heading) sim::detail::append_i64(campaign, binding.retreat_heading->raw());
        if (!binding.difficulty.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.difficulty.size()));
            for (const auto& scale : binding.difficulty) {
                sim::detail::append_u32(campaign, scale.player);
                sim::detail::append_i64(campaign, scale.health.raw());
                sim::detail::append_i64(campaign, scale.shield.raw());
                sim::detail::append_i64(campaign, scale.damage.raw());
            }
        }
        if (!binding.ability_locks.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.ability_locks.size()));
            for (const auto& lock : binding.ability_locks) {
                sim::detail::append_u32(campaign, lock.player);
                sim::detail::append_u64(campaign, lock.type);
                sim::detail::append_u32(campaign, lock.locked ? 1U : 0U);
                sim::detail::append_u32(campaign, static_cast<std::uint32_t>(lock.ability.size()));
                campaign.insert(campaign.end(), lock.ability.begin(), lock.ability.end());
            }
        }
        if (!binding.retreat_blocked.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.retreat_blocked.size()));
            for (const auto player : binding.retreat_blocked) sim::detail::append_u32(campaign, player);
        }
        if (binding.defender) sim::detail::append_u32(campaign, *binding.defender);
        if (!binding.reinforcement_blocked.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.reinforcement_blocked.size()));
            for (const auto player : binding.reinforcement_blocked) sim::detail::append_u32(campaign, player);
        }
        if (const auto& network = binding.network_conflict) {
            sim::detail::append_u32(campaign, network->overrun_off ? 1U : 0U);
            sim::detail::append_u32(campaign, network->invader);
            sim::detail::append_u32(campaign, network->defender);
        }
        if (!binding.relations.empty()) {
            sim::detail::append_u32(campaign, static_cast<std::uint32_t>(binding.relations.size()));
            for (const auto& row : binding.relations) {
                sim::detail::append_u64(campaign, row.defined);
                sim::detail::append_u64(campaign, row.allies);
                sim::detail::append_u64(campaign, row.enemies);
            }
        }
        if (binding.market_abilities) {
            sim::detail::append_u32(market_purchases, 1);
            sim::detail::append_u32(market_purchases, static_cast<std::uint32_t>(binding.market_abilities->items.size()));
            for (const auto& item : binding.market_abilities->items) {
                sim::detail::append_u32(market_purchases, item.item);
                sim::detail::append_u32(market_purchases, static_cast<std::uint32_t>(item.abilities.size()));
                for (const auto& name : item.abilities) {
                    sim::detail::append_u32(market_purchases, static_cast<std::uint32_t>(name.size()));
                    market_purchases.insert(market_purchases.end(), name.begin(), name.end());
                }
            }
            sim::detail::append_u32(market_purchases, static_cast<std::uint32_t>(binding.market_abilities->owners.size()));
            for (const auto& owner : binding.market_abilities->owners) {
                sim::detail::append_u32(market_purchases, owner.player);
                sim::detail::append_u32(market_purchases, static_cast<std::uint32_t>(owner.purchased.size()));
                for (const auto item : owner.purchased) sim::detail::append_u32(market_purchases, item);
            }
        }
    }
    auto identity = replay.setup.match_identity ? sim::canonical_match_identity(*replay.setup.match_identity)
        : std::vector<std::uint8_t>{};
    if (replay.setup.match_identity) identity.insert(identity.end(),
        replay.setup.match_identity->sha256.begin(), replay.setup.match_identity->sha256.end());
    std::size_t garrison_size = replay.setup.free_garrisons.empty() ? 0U : 8U;
    for (const auto& binding : replay.setup.free_garrisons)
        garrison_size += 16U + 8U * (binding.templates.size() + binding.registered.size());
    std::vector<EntityId> disabled_garrisons;
    for (const auto& unit : replay.setup.units) {
        if (!unit.garrison_enabled) disabled_garrisons.push_back(unit.entity_id);
    }
    std::vector<EntityId> marked_garrisons;
    for (const auto& unit : replay.setup.units) if (unit.garrison_unit) marked_garrisons.push_back(unit.entity_id);
    // The total native header is wide; every other variable-size body still has a u16 length.
    const std::array narrow_bodies{
        std::pair{replay_extension_skirmish_setup, metadata.size()},
        std::pair{replay_extension_garrison_disabled, 8U * disabled_garrisons.size()},
        std::pair{replay_extension_free_garrison, garrison_size},
        std::pair{replay_extension_match_identity, identity.size()},
        std::pair{replay_extension_multiplayer_departure,
            replay.setup.departure_policy ? 8U + 4U * replay.setup.departure_policy->humans.size() : std::size_t{}},
        std::pair{replay_extension_beacon_rules, 8U + 16U * replay.setup.beacon_rules.size()},
        std::pair{replay_extension_campaign, campaign.size()},
        std::pair{replay_extension_market_purchases, market_purchases.size()},
        std::pair{replay_extension_tactical_superweapon, tsw_bytes.size()},
        std::pair{replay_extension_story_battle, story_bytes.size()},
        std::pair{replay_extension_opening_arrival, opening_bytes.size()},
        std::pair{replay_extension_carriers, carriers.size()},
        std::pair{replay_extension_garrison_marked, 4U + 8U * marked_garrisons.size()},
        std::pair{replay_extension_paused_frame, replay.paused_frame.empty() ? std::size_t{} : 8U + 20U * replay.paused_frame.size()},
        std::pair{replay_extension_cinematic_seats, 8U + 8U * replay.setup.cinematic_seats.size()},
        std::pair{replay_extension_attract_pool,
            replay.setup.attract_pool ? 8U + 8U * replay.setup.attract_pool->types.size() : std::size_t{}}};
    for (const auto& [tag, body_size] : narrow_bodies) {
        if (body_size > std::numeric_limits<std::uint16_t>::max())
            return fail<Bytes>(diagnostic_codes::resource_limit, "replay extension " + std::to_string(tag)
                + " body size " + std::to_string(body_size) + " exceeds the 65535-byte limit", {});
    }
    const bool transition = replay.parking_transition && *replay.parking_transition < max_ticks;
    // A last-tick fragment can contain just a move, long after the live
    // edit that identified a value 3 battle. Keep its header on every tick.
    const bool parking_tag = replay.setup.space_fleet_grouping || replay.setup.legacy_fleet_wheel
        || replay.setup.legacy_fleet_places || transition
        || (!replay.parking_transition && edits_movement(replay));
    if (replay.turn_transition && (!parking_tag || !replay.setup.legacy_fleet_wheel
        || *replay.turn_transition >= max_ticks || (transition && *replay.turn_transition < *replay.parking_transition)))
        return fail<Bytes>(diagnostic_codes::malformed, "invalid fleet turn transition", {});
    const auto fleet_size = (transition ? 12U : 4U) + (replay.turn_transition ? 8U : 0U);
    const bool extensions = replay.setup.match_policy.has_value() || replay.setup.skirmish.has_value()
        || !disabled_garrisons.empty() || replay.setup.queue_identities || garrison_size != 0
        || replay.setup.first_free_entity_id.has_value() || replay.setup.campaign.has_value() || !carriers.empty()
        || !replay.setup.cinematic_seats.empty() || !identity.empty()
        || replay.setup.departure_policy.has_value() || !replay.setup.beacon_rules.empty()
        || replay.setup.attract_pool.has_value() || replay.setup.native_scene.has_value()
        || !replay.object_turns.empty() || replay.setup.domain != BattleDomain::space || !controllers.empty() || !tsw_bytes.empty() || parking_tag || replay.setup.debug_permitted || !marked_garrisons.empty() || !story_bytes.empty() || !opening_bytes.empty()
        || !replay.paused_frame.empty() || !replay.searched_ticks.empty() || replay.setup.fitted_space_fog;
    const bool wide_header = replay.setup.native_scene.has_value();
    const auto header_size = replay_header_size + (wide_header ? 2U : 0U) + (extensions ? 4U : 0U)
        + (replay.setup.match_policy ? 8U : 0U) + (replay.setup.skirmish ? 4U + metadata.size() : 0U)
        + (disabled_garrisons.empty() ? 0U : 4U + 8U * disabled_garrisons.size())
        + (replay.setup.queue_identities ? 8U : 0U) + (garrison_size == 0 ? 0U : 4U + garrison_size)
        + (replay.setup.first_free_entity_id ? 12U : 0U) + (campaign.empty() ? 0U : 4U + campaign.size())
        + (carriers.empty() ? 0U : 4U + carriers.size())
        + (replay.setup.cinematic_seats.empty() ? 0U : 12U + 8U * replay.setup.cinematic_seats.size())
        + (identity.empty() ? 0U : 4U + identity.size())
        + (replay.setup.departure_policy ? 12U + 4U * replay.setup.departure_policy->humans.size() : 0U)
        + (replay.setup.beacon_rules.empty() ? 0U : 12U + 16U * replay.setup.beacon_rules.size())
        + (replay.setup.attract_pool ? 12U + 8U * replay.setup.attract_pool->types.size() : 0U)
        + (native.empty() ? 0U : 6U + native.size())
        + (replay.object_turns.empty() ? 0U : 12U)
        + (replay.setup.domain == BattleDomain::space ? 0U : 12U)
        + (controllers.empty() ? 0U : 4U + controllers.size())
        + (market_purchases.empty() ? 0U : 4U + market_purchases.size())
        + (tsw_bytes.empty() ? 0U : 4U + tsw_bytes.size())
        + (replay.setup.debug_permitted ? 8U : 0U)
        + (parking_tag ? fleet_size + 4U : 0U)
        + (marked_garrisons.empty() ? 0U : 8U + 8U * marked_garrisons.size())
        + (story_bytes.empty() ? 0U : 4U + story_bytes.size())
        + (opening_bytes.empty() ? 0U : 4U + opening_bytes.size())
        + (replay.paused_frame.empty() ? 0U : 12U + 20U * replay.paused_frame.size())
        + (replay.searched_ticks.empty() ? 0U : 12U) + (replay.setup.fitted_space_fog ? 8U : 0U);
    if (header_size > (wide_header ? replay_max_bytes : std::numeric_limits<std::uint16_t>::max())) {
        return fail<Bytes>(diagnostic_codes::resource_limit, "encoded replay header size " + std::to_string(header_size) + " exceeds the "
            + std::to_string(wide_header ? replay_max_bytes : std::numeric_limits<std::uint16_t>::max()) + "-byte limit", {});
    }
    std::size_t size = header_size + replay.setup.players.size() * detail::player_record_size
        + replay.setup.units.size() * detail::unit_record_size;
    const auto& squadrons = replay.setup.squadrons;
    for (const auto& squadron : squadrons) {
        size += 16U + 8U * squadron.members.size() + (squadron.company ? 8U : 0U);
    }
    if (size > replay_max_bytes) {
        return fail<Bytes>(diagnostic_codes::resource_limit, "encoded replay exceeds the 256 MiB output limit", {});
    }
    if (replay.object_turns.size() > max_commands
        || size > replay_max_bytes - replay.object_turns.size() * replay_object_turn_record_size) {
        return fail<Bytes>(diagnostic_codes::resource_limit, "encoded replay exceeds the 256 MiB output limit", {});
    }
    size += replay.object_turns.size() * replay_object_turn_record_size;
    // At most one record per tick, and max_ticks bounds the ticks.
    size += replay.searched_ticks.size() * replay_searched_tick_record_size;
    if (size > replay_max_bytes)
        return fail<Bytes>(diagnostic_codes::resource_limit, "encoded replay exceeds the 256 MiB output limit", {});
    for (const auto& command : replay.commands) {
        const auto record = 4 + detail::command_body_size(command);
        if (size > replay_max_bytes - record) {
            return fail<Bytes>(diagnostic_codes::resource_limit,
                "encoded replay exceeds the 256 MiB output limit", {});
        }
        size += record;
    }
    Bytes bytes;
    bytes.reserve(size);
    bytes.insert(bytes.end(), replay_magic.begin(), replay_magic.end());
    const auto format = wide_header
        ? (squadrons.empty() ? replay_format_version_native : replay_format_version_squadron_native)
        : extensions
        ? (squadrons.empty() ? replay_format_version_extensions : replay_format_version_squadron_extensions)
        : (squadrons.empty() ? replay_format_version : replay_format_version_squadrons);
    sim::detail::append_u16(bytes, format);
    if (wide_header) sim::detail::append_u32(bytes, static_cast<std::uint32_t>(header_size));
    else sim::detail::append_u16(bytes, static_cast<std::uint16_t>(header_size));
    sim::detail::append_u32(bytes, tactical_rules_version);
    sim::detail::append_u32(bytes, math_version);
    sim::detail::append_u32(bytes, fractional_bits);
    sim::detail::append_u32(bytes, tick_numerator);
    sim::detail::append_u32(bytes, tick_denominator);
    sim::detail::append_u64(bytes, replay.setup.seed);
    sim::detail::append_u64(bytes, replay.final_tick_count);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.players.size()));
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(squadrons.size()));
    sim::detail::append_u64(bytes, replay.setup.units.size());
    sim::detail::append_u64(bytes, replay.commands.size());
    bytes.insert(bytes.end(), replay.setup.content_identity.begin(), replay.setup.content_identity.end());
    if (extensions) {
        sim::detail::append_u32(bytes, (replay.setup.match_policy ? 1U : 0U) + (replay.setup.skirmish ? 1U : 0U)
            + (disabled_garrisons.empty() ? 0U : 1U) + (replay.setup.queue_identities ? 1U : 0U)
            + (garrison_size == 0 ? 0U : 1U) + (replay.setup.first_free_entity_id ? 1U : 0U)
            + (replay.setup.campaign ? 1U : 0U) + (carriers.empty() ? 0U : 1U)
            + (replay.setup.cinematic_seats.empty() ? 0U : 1U)
            + (identity.empty() ? 0U : 1U) + (replay.setup.departure_policy ? 1U : 0U)
            + (replay.setup.beacon_rules.empty() ? 0U : 1U) + (replay.setup.attract_pool ? 1U : 0U) + (replay.setup.native_scene ? 1U : 0U)
            + (replay.object_turns.empty() ? 0U : 1U)
            + (replay.setup.domain == BattleDomain::space ? 0U : 1U) + (controllers.empty() ? 0U : 1U)
            + (market_purchases.empty() ? 0U : 1U) + (tsw_bytes.empty() ? 0U : 1U)
            + (parking_tag ? 1U : 0U)
            + (replay.setup.debug_permitted ? 1U : 0U) + (marked_garrisons.empty() ? 0U : 1U) + (story_bytes.empty() ? 0U : 1U)
            + (opening_bytes.empty() ? 0U : 1U) + (replay.paused_frame.empty() ? 0U : 1U)
            + (replay.searched_ticks.empty() ? 0U : 1U) + (replay.setup.fitted_space_fog ? 1U : 0U));
    }
    if (replay.setup.match_policy) {
        sim::detail::append_u16(bytes, replay_extension_match_policy);
        sim::detail::append_u16(bytes, 4); // body length, excluding tag/length
        sim::detail::append_u32(bytes, replay.setup.match_policy->disabled_flags());
    }
    if (replay.setup.skirmish) {
        sim::detail::append_u16(bytes, replay_extension_skirmish_setup);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(metadata.size()));
        bytes.insert(bytes.end(), metadata.begin(), metadata.end());
    }
    if (!disabled_garrisons.empty()) {
        sim::detail::append_u16(bytes, replay_extension_garrison_disabled);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U * disabled_garrisons.size()));
        for (const auto id : disabled_garrisons) sim::detail::append_u64(bytes, id);
    }
    if (replay.setup.queue_identities) {
        sim::detail::append_u16(bytes, replay_extension_queue_identities);
        sim::detail::append_u16(bytes, 4);
        sim::detail::append_u32(bytes, 1); // QIDS extension version
    }
    if (garrison_size != 0) {
        sim::detail::append_u16(bytes, replay_extension_free_garrison);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(garrison_size));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.free_garrisons.size()));
        for (const auto& binding : replay.setup.free_garrisons) {
            sim::detail::append_u32(bytes, binding.player);
            sim::detail::append_u32(bytes, binding.delay_frames);
            sim::detail::append_u32(bytes, static_cast<std::uint32_t>(binding.templates.size()));
            sim::detail::append_u32(bytes, static_cast<std::uint32_t>(binding.registered.size()));
            for (const auto type : binding.templates) sim::detail::append_u64(bytes, type);
            for (const auto id : binding.registered) sim::detail::append_u64(bytes, id);
        }
    }
    if (replay.setup.first_free_entity_id) {
        sim::detail::append_u16(bytes, replay_extension_first_free_id);
        sim::detail::append_u16(bytes, 8);
        sim::detail::append_u64(bytes, *replay.setup.first_free_entity_id);
    }
    if (!identity.empty()) {
        sim::detail::append_u16(bytes, replay_extension_match_identity);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(identity.size()));
        bytes.insert(bytes.end(), identity.begin(), identity.end());
    }
    if (replay.setup.departure_policy) {
        sim::detail::append_u16(bytes, replay_extension_multiplayer_departure);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U + 4U * replay.setup.departure_policy->humans.size()));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.departure_policy->humans.size()));
        for (const auto id : replay.setup.departure_policy->humans) sim::detail::append_u32(bytes, id);
    }
    if (!replay.setup.beacon_rules.empty()) {
        sim::detail::append_u16(bytes, replay_extension_beacon_rules);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U + 16U * replay.setup.beacon_rules.size()));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.beacon_rules.size()));
        for (const auto& rule : replay.setup.beacon_rules) {
            sim::detail::append_u32(bytes, rule.player);
            sim::detail::append_u32(bytes, rule.lifetime_frames);
            sim::detail::append_u64(bytes, rule.type);
        }
    }
    if (!campaign.empty()) {
        sim::detail::append_u16(bytes, replay_extension_campaign);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(campaign.size()));
        bytes.insert(bytes.end(), campaign.begin(), campaign.end());
    }
    if (!carriers.empty()) {
        sim::detail::append_u16(bytes, replay_extension_carriers);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(carriers.size()));
        bytes.insert(bytes.end(), carriers.begin(), carriers.end());
    }
    if (!replay.setup.cinematic_seats.empty()) {
        sim::detail::append_u16(bytes, replay_extension_cinematic_seats);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U + 8U * replay.setup.cinematic_seats.size()));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.cinematic_seats.size()));
        for (const auto& seat : replay.setup.cinematic_seats) {
            sim::detail::append_u32(bytes, seat.player);
            sim::detail::append_u32(bytes, seat.cinematics_enabled ? 1U : 0U);
        }
    }
    if (replay.setup.attract_pool) {
        sim::detail::append_u16(bytes, replay_extension_attract_pool);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U + 8U * replay.setup.attract_pool->types.size()));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.attract_pool->types.size()));
        for (const auto type : replay.setup.attract_pool->types) sim::detail::append_u64(bytes, type);
    }
    if (!native.empty()) {
        sim::detail::append_u16(bytes, replay_extension_native_scene);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(native.size()));
        bytes.insert(bytes.end(), native.begin(), native.end());
    }
    if (!replay.object_turns.empty()) {
        sim::detail::append_u16(bytes, replay_extension_object_turn);
        sim::detail::append_u16(bytes, 8);
        sim::detail::append_u32(bytes, 1); // OBJT extension version
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.object_turns.size()));
    }
    if (replay.setup.domain != BattleDomain::space) {
        sim::detail::append_u16(bytes, replay_extension_battle_domain);
        sim::detail::append_u16(bytes, 8);
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.setup.domain));
    }
    if (!controllers.empty()) {
        sim::detail::append_u16(bytes, replay_extension_controllers);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(controllers.size()));
        bytes.insert(bytes.end(), controllers.begin(), controllers.end());
    }
    if (!market_purchases.empty()) {
        sim::detail::append_u16(bytes, replay_extension_market_purchases);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(market_purchases.size()));
        bytes.insert(bytes.end(), market_purchases.begin(), market_purchases.end());
    }
    if (!tsw_bytes.empty()) {
        sim::detail::append_u16(bytes, replay_extension_tactical_superweapon);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(tsw_bytes.size()));
        bytes.insert(bytes.end(), tsw_bytes.begin(), tsw_bytes.end());
    }
    if (replay.setup.debug_permitted) {
        sim::detail::append_u16(bytes, replay_extension_debug_permitted);
        sim::detail::append_u16(bytes, 4);
        sim::detail::append_u32(bytes, 1); // debug-permitted extension version
    }
    if (!marked_garrisons.empty()) {
        sim::detail::append_u16(bytes, replay_extension_garrison_marked);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(4U + 8U * marked_garrisons.size()));
        sim::detail::append_u32(bytes, 1); // escort-mark extension version
        for (const auto id : marked_garrisons) sim::detail::append_u64(bytes, id);
    }
    if (!story_bytes.empty()) {
        sim::detail::append_u16(bytes, replay_extension_story_battle);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(story_bytes.size()));
        bytes.insert(bytes.end(), story_bytes.begin(), story_bytes.end());
    }
    if (!opening_bytes.empty()) {
        sim::detail::append_u16(bytes, replay_extension_opening_arrival);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(opening_bytes.size()));
        bytes.insert(bytes.end(), opening_bytes.begin(), opening_bytes.end());
    }
    if (!replay.paused_frame.empty()) {
        // #10201: version 1, the count, then one (tick, player, sequence) key per paused-frame call-in.
        sim::detail::append_u16(bytes, replay_extension_paused_frame);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(8U + 20U * replay.paused_frame.size()));
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.paused_frame.size()));
        for (const auto& key : replay.paused_frame) {
            sim::detail::append_u64(bytes, key.tick);
            sim::detail::append_u32(bytes, key.player_id);
            sim::detail::append_u64(bytes, key.sequence);
        }
    }
    if (!replay.searched_ticks.empty()) {
        sim::detail::append_u16(bytes, replay_extension_searched_ticks);
        sim::detail::append_u16(bytes, 8);
        sim::detail::append_u32(bytes, 1); // searched-ticks extension version
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(replay.searched_ticks.size()));
    }
    if (parking_tag) {
        sim::detail::append_u16(bytes, replay_extension_space_fleet_grouping);
        sim::detail::append_u16(bytes, static_cast<std::uint16_t>(fleet_size));
        const auto version = transition ? (replay.setup.space_fleet_grouping ? 4U : 5U)
            : !replay.setup.space_fleet_grouping ? 3U : replay.setup.circle_parking ? 1U : 2U;
        // Layouts 2..5 repeat for current turns, for old saves upgraded mid-battle and, from 14, for
        // turns that exchange equal ships.
        const auto offset = version == 1 ? 0U : replay.turn_transition ? 8U : replay.setup.legacy_fleet_wheel ? 0U
            : replay.setup.legacy_fleet_places ? 4U : 12U;
        sim::detail::append_u32(bytes, version + offset);
        if (transition) sim::detail::append_u64(bytes, *replay.parking_transition);
        if (replay.turn_transition) sim::detail::append_u64(bytes, *replay.turn_transition);
    }
    if (replay.setup.fitted_space_fog) {
        sim::detail::append_u16(bytes, replay_extension_fitted_space_fog);
        sim::detail::append_u16(bytes, 4);
        sim::detail::append_u32(bytes, 1);
    }
    for (const auto& player : replay.setup.players) {
        detail::append_player(bytes, player);
    }
    for (const auto& unit : replay.setup.units) {
        detail::append_unit_record(bytes, unit);
    }
    for (const auto& squadron : squadrons) {
        sim::detail::append_u64(bytes, squadron.container);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(squadron.members.size()));
        sim::detail::append_u32(bytes, squadron.company ? 1U : 0U); // FL-23: a company ID follows the header
        if (squadron.company) sim::detail::append_u64(bytes, squadron.company);
        for (const auto member : squadron.members) {
            sim::detail::append_u64(bytes, member);
        }
    }
    for (const auto& command : replay.commands) {
        detail::append_command(bytes, command);
    }
    for (const auto& record : replay.object_turns) append_object_turn(bytes, record);
    for (const auto& entry : replay.searched_ticks) {
        sim::detail::append_u64(bytes, entry.tick);
        sim::detail::append_u32(bytes, entry.layers);
    }
    return core::Result<Bytes>::success(std::move(bytes));
}

} // namespace eawr::sim::tactical
