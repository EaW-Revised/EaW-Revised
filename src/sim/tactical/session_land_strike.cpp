#include "combat_internal.hpp"
#include "session_impl.hpp"
#include "session_land_internal.hpp"

#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <limits>

namespace eawr::sim::tactical {
namespace {

using math::Fixed;

constexpr std::uint32_t land_strike_slot = 0xfffe001dU; // LC-64/67: a bombardment's keyed draws

// LC-67: the synchronised float draw: one 15-bit draw spread linearly from `low` to `high`.
[[nodiscard]] Fixed spread(CombatRandom& random, const Fixed low, const Fixed high) noexcept {
    const auto step = static_cast<std::int64_t>(random.uniform(0, 32767));
    return Fixed::from_raw(low.raw() + (high.raw() - low.raw()) * step / 32767);
}

} // namespace

std::optional<std::size_t> TacticalSession::Impl::land_bombardment_index(const PlayerId player) const noexcept {
    const auto& records = land->bombardments;
    const auto found = std::lower_bound(records.begin(), records.end(), player,
        [](const session_detail::LandBombardment& record, const PlayerId key) { return record.player < key; });
    if (found == records.end() || found->player != player) return std::nullopt;
    return static_cast<std::size_t>(found - records.begin());
}

Event TacticalSession::Impl::land_strike_command(const std::vector<LiveUnit>& live, const PlayerCommand& command,
    const LandStrikePayload& strike, const std::uint64_t tick) {
    const auto issuer = command.key.player_id;
    Event event{tick, EventKind::order_rejected, issuer, command.key.sequence, invalid_entity_id, OrderKind::land_strike,
        RejectReason::ability_unavailable};
    if (strike.kind != LandStrikeKind::bombardment) return event;
    const auto* player = player_of(issuer);
    const auto index = land_bombardment_index(issuer);
    if (!player || !index) return event;
    // LC-65: a fogged or shielded point is refused before availability is read. A raised base shield whose radius exceeds
    // the 3D distance to the point shields it, whoever owns it.
    const auto seat = static_cast<std::size_t>(player - setup.players.data());
    if ((fog && !fog->revealed(seat, strike.target)) || land_base_shield_covers(live, strike.target)) {
        event.reason = RejectReason::invalid_position;
        return event;
    }
    // LC-64: the superweapons option, the previous service's verdict and no bombardment under way.
    auto& record = land->bombardments[*index];
    if ((setup.match_policy && !setup.match_policy->allow_superweapons) || record.active || !record.available) return event;
    const auto& row = *land->content.bombardment.row(issuer);
    const auto& rules = land->content.bombardment;
    record.available = false;
    record.active = true;
    record.shot = 0;
    record.salvo = 0;
    record.next_shot_frame = tick + row.shot_frames + row.initial_frames;
    record.target = strike.target;
    CombatRandom random(setup.seed, tick, issuer, land_strike_slot);
    record.distribution_index = rules.distribution.empty() ? 0U
        : random.uniform(0, static_cast<std::uint32_t>(rules.distribution.size() - 1));
    event.kind = EventKind::order_accepted;
    event.reason = RejectReason::none;
    return event;
}

core::Result<void> TacticalSession::Impl::land_strike_service(const std::vector<LiveUnit>& live,
    std::vector<Projectile>& spawned, std::vector<PlayerId>& spent) {
    const auto tick = completed_tick;
    const auto& rules = land->content.bombardment;
    // LC-68: the allowed terms each held card adds for its owner, or with Apply_To_All_Allies for every ally of the owner.
    // A card counts while an allied holder of it lives, as the held deploy card does (LR5-10).
    const auto allowed = [&](const PlayerId player) {
        for (const auto& account : ledgers) for (const auto& held : account.completed) {
            const auto* card = economy.upgrade(held.type);
            if (!card || !card->bombard_term || held.script_identity
                || (card->bombard_all_allies ? !allied(account.player, player) : account.player != player)) continue;
            const auto holder = std::lower_bound(live.begin(), live.end(), held.station,
                [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
            if (holder == live.end() || holder->state.entity_id != held.station
                || (holder->durability && holder->durability->hull.raw() <= 0)
                || !allied(account.player, holder->state.owner)) continue;
            return true;
        }
        return false;
    };
    for (std::size_t index = 0; index < land->bombardments.size(); ++index) {
        auto& record = land->bombardments[index];
        const auto& row = rules.players[index];
        if (row.shots.empty()) continue;
        if (!record.active) {
            // LC-68: a network game needs no recharge; any other battle waits for the recharge frame.
            record.available = allowed(record.player) && (setup.departure_policy || record.available_frame <= tick);
            continue;
        }
        if (tick <= record.next_shot_frame) continue;
        const auto& shot = row.shots[std::min<std::size_t>(record.salvo, row.shots.size() - 1)];
        auto point = record.target;
        // LC-67: every shot of a salvo after the very first lands in the next authored quarter at a drawn angle and range.
        if (row.shots_per_salvo > 1 && (record.shot != 0 || record.salvo != 0) && !rules.distribution.empty()) {
            const auto slot = record.distribution_index < rules.distribution.size() ? record.distribution_index : 0U;
            record.distribution_index = slot + 1;
            const auto quarter = ((rules.distribution[slot] % 4) + 4) % 4;
            CombatRandom random(setup.seed, tick, record.player, land_strike_slot);
            const auto degrees = spread(random, Fixed::from_raw(std::int64_t{quarter} * 90 * Fixed::scale),
                Fixed::from_raw((std::int64_t{quarter} * 90 + 89) * Fixed::scale));
            const auto radius = spread(random, std::max(Fixed{}, shot.blast_range), row.blob_size);
            const auto turn = math::divide(degrees, Fixed::from_raw(360 * Fixed::scale));
            if (!turn) return core::Result<void>::failure(turn.error());
            const auto direction = math::sin_cos_turn(turn.value());
            const auto dx = math::multiply(direction.cosine, radius);
            const auto dy = math::multiply(direction.sine, radius);
            if (!dx || !dy) return core::Result<void>::failure(!dx ? dx.error() : dy.error());
            const auto x = math::add(point.x, dx.value());
            const auto y = math::add(point.y, dy.value());
            if (!x || !y) return core::Result<void>::failure(!x ? x.error() : y.error());
            point.x = x.value();
            point.y = y.value();
        }
        const auto ox = math::add(point.x, rules.offset.x);
        const auto oy = math::add(point.y, rules.offset.y);
        const auto oz = math::add(point.z, rules.offset.z);
        if (!ox || !oy || !oz) return core::Result<void>::failure(!ox ? ox.error() : !oy ? oy.error() : oz.error());
        if (next_projectile == std::numeric_limits<std::uint64_t>::max())
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                "land bombardment projectile identity exhausted"));
        CombatEvent fired;
        fired.tick = tick;
        fired.shooter = invalid_entity_id;
        fired.weapon = object_weapon;
        fired.target = invalid_entity_id;
        fired.origin = {ox.value(), oy.value(), oz.value()};
        fired.aim = point;
        auto projectile = detail::launch_projectile(fired, shot.profile, record.player, false, next_projectile, {});
        if (!projectile) return core::Result<void>::failure(projectile.error());
        ++next_projectile;
        spawned.push_back(std::move(projectile).value());
        ++record.shot;
        if (record.shot < row.shots_per_salvo) {
            record.next_shot_frame += row.shot_frames;
            continue;
        }
        ++record.salvo;
        if (record.salvo < row.salvos) {
            record.shot = 0;
            record.next_shot_frame += row.salvo_frames;
            continue;
        }
        // LC-68: the recharge starts at the last shot and the player's bombardment cards are used up.
        record.available_frame = tick + rules.recharge_frames;
        record.active = false;
        spent.push_back(record.player);
    }
    return core::Result<void>::success();
}

void TacticalSession::Impl::land_strike_spend(const std::vector<PlayerId>& spent) {
    for (const auto player : spent) {
        auto* account = ledger_of(ledgers, player);
        if (!account) continue;
        std::vector<CompletedBuild> removed;
        std::erase_if(account->completed, [&](const CompletedBuild& held) {
            const auto* card = economy.upgrade(held.type);
            if (!card || !card->consume_after_bombard) return false;
            removed.push_back(held);
            return true;
        });
        for (const auto& held : removed) retire_income_modifier(*account, held);
    }
}

void TacticalSession::Impl::initialize_land_strikes() {
    const auto& rules = land->content.bombardment;
    land->bombardments.clear();
    for (const auto& row : rules.players) {
        session_detail::LandBombardment record;
        record.player = row.player;
        record.available_frame = completed_tick + rules.recharge_frames;
        land->bombardments.push_back(record);
    }
}

} // namespace eawr::sim::tactical
