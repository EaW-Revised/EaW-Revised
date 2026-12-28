#include "eawr/sim/galactic/scoring.hpp"

#include "emptied_transports.hpp"
#include "encoding.hpp"
#include "session_impl.hpp"
#include "../replay_internal.hpp"

#include <algorithm>

namespace eawr::sim::galactic::detail {
namespace {
// Row widths: build owner u32 + planet u64 + type u64 + count u64, death owner u32 + killer u32 +
// type u64 + count u64, change planet u64 + old u32 + new u32 + count u64, quit player u32.
constexpr std::size_t build_row = 28, death_row = 24, change_row = 24, quit_row = 4;
} // namespace

void encode_score_ledger(std::vector<std::uint8_t>& bytes, const CampaignScoreLedger& ledger) {
    put_u32(bytes, static_cast<std::uint32_t>(ledger.builds.size()));
    for (const auto& [key, count] : ledger.builds) {
        put_u32(bytes, key.owner); put_u64(bytes, key.planet); put_u64(bytes, key.type); put_u64(bytes, count);
    }
    put_u32(bytes, static_cast<std::uint32_t>(ledger.deaths.size()));
    for (const auto& [key, count] : ledger.deaths) {
        put_u32(bytes, key.owner); put_u32(bytes, key.killer); put_u64(bytes, key.type); put_u64(bytes, count);
    }
    put_u32(bytes, static_cast<std::uint32_t>(ledger.changes.size()));
    for (const auto& [key, count] : ledger.changes) {
        put_u64(bytes, key.planet); put_u32(bytes, key.old_owner); put_u32(bytes, key.new_owner); put_u64(bytes, count);
    }
    put_u32(bytes, static_cast<std::uint32_t>(ledger.quits.size()));
    for (const auto player : ledger.quits) put_u32(bytes, player);
}

std::optional<CampaignScoreLedger> decode_score_ledger(const std::span<const std::uint8_t> bytes) {
    sim::detail::Reader in(bytes);
    CampaignScoreLedger out;
    std::uint32_t count{};
    const auto bounded = [&](const std::size_t row) {
        return in.read_u32(count) && count <= galactic_max_objects && std::size_t{count} * row <= in.remaining();
    };
    if (!bounded(build_row)) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CampaignScoreLedger::BuildKey key; std::uint64_t value{};
        if (!in.read_u32(key.owner) || !in.read_u64(key.planet) || !in.read_u64(key.type) || !in.read_u64(value) || !value)
            return {};
        if (!out.builds.emplace(key, value).second) return {};
    }
    if (!bounded(death_row)) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CampaignScoreLedger::DeathKey key; std::uint64_t value{};
        if (!in.read_u32(key.owner) || !in.read_u32(key.killer) || !in.read_u64(key.type) || !in.read_u64(value) || !value)
            return {};
        if (!out.deaths.emplace(key, value).second) return {};
    }
    if (!bounded(change_row)) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CampaignScoreLedger::ChangeKey key; std::uint64_t value{};
        if (!in.read_u64(key.planet) || !in.read_u32(key.old_owner) || !in.read_u32(key.new_owner)
            || !in.read_u64(value) || !value || key.old_owner == key.new_owner) return {};
        if (!out.changes.emplace(key, value).second) return {};
    }
    if (!bounded(quit_row)) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        PlayerId player{};
        if (!in.read_u32(player) || !out.quits.insert(player).second) return {};
    }
    if (in.remaining() != 0) return {};
    return out;
}

} // namespace eawr::sim::galactic::detail

namespace eawr::sim::galactic {

void GalacticSession::Impl::record_build(const PlayerId owner, const PlanetId planet, const TypeId type) {
    if (!type) return;
    ++score_ledger.builds[{owner, planet, type}];
    touch_score_ledger();
}
void GalacticSession::Impl::record_death(const PlayerId owner, const PlayerId killer, const TypeId type) {
    if (!type) return;
    ++score_ledger.deaths[{owner, killer, type}];
    touch_score_ledger();
}
const CensusObject* GalacticSession::Impl::loss_record(const EntityId id) const {
    if (const auto live = actor_records.find(id); live != actor_records.end()) return &live->second;
    const auto gone = return_losses.find(id);
    return gone == return_losses.end() ? nullptr : &gone->second;
}
bool GalacticSession::Impl::scored_as_itself(const CensusObject& actor) const {
    if (actor.combat_role == ActorCombatRole::fleet) return false;
    const auto* holder = actor.container ? loss_record(actor.container) : nullptr;
    return !holder || (holder->combat_role != ActorCombatRole::transport && holder->combat_role != ActorCombatRole::squadron);
}
std::vector<EntityId> GalacticSession::Impl::emptied_transports(const std::span<const EntityId> destroyed,
    const std::span<const EntityId> still_aboard) const {
    return session_detail::emptied_by_losses(destroyed, [&](const EntityId id) { return loss_record(id); },
        [&](const EntityId id) -> const CensusObject* {
            const auto live = actor_records.find(id);
            return live == actor_records.end() ? nullptr : &live->second;
        },
        [&](auto&& visit) {
            for (const auto& row : actor_records) visit(row.second);
            for (const auto id : still_aboard) if (!actor_records.contains(id)) if (const auto* row = loss_record(id)) visit(*row);
        });
}
void GalacticSession::Impl::score_death(const EntityId object, const PlayerId owner, const TypeId type, const PlayerId killer) {
    record_death(owner, killer, type);
    tell_scoring_death(object, owner, type, killer);
}
void GalacticSession::Impl::record_planet_change(const PlanetId planet, const PlayerId old_owner, const PlayerId new_owner) {
    if (old_owner == new_owner) return;
    ++score_ledger.changes[{planet, old_owner, new_owner}];
    touch_score_ledger();
}
PlayerId GalacticSession::Impl::known_player(const PlayerId player) const {
    if (player || !control) return player;
    const auto neutral = std::find_if(control->players.begin(), control->players.end(), [](const auto& row) { return row.neutral; });
    return neutral == control->players.end() ? player : neutral->player;
}
PlayerId GalacticSession::Impl::planet_owner(const PlanetId planet) const {
    const auto at = planets.find(planet);
    return known_player(at == planets.end() ? PlayerId{} : registry.get<session_detail::PlanetData>(at->second).owner);
}
void GalacticSession::Impl::tell_scoring_production(const ScoringNotice::Kind kind, const PlanetId planet, const TypeId type,
    const EntityId object, const PlayerId object_owner) const {
    if (!scoring_notice_handler) return;
    ScoringNotice notice;
    notice.kind = kind; notice.planet = planet; notice.planet_owner = planet_owner(planet); notice.type = type;
    notice.object = object; notice.object_owner = object_owner;
    scoring_notice_handler(notice);
}
void GalacticSession::Impl::tell_scoring_starbase(const PlanetId planet, const TypeId old_type, const TypeId new_type) const {
    if (!scoring_notice_handler) return;
    ScoringNotice notice;
    notice.kind = ScoringNotice::Kind::starbase_changed; notice.planet = planet; notice.planet_owner = planet_owner(planet);
    notice.type = new_type; notice.old_type = old_type; notice.killer = known_player(starbase_killer);
    scoring_notice_handler(notice);
}
void GalacticSession::Impl::tell_scoring_death(const EntityId object, const PlayerId owner, const TypeId type, const PlayerId killer) const {
    if (!scoring_notice_handler || !type) return;
    ScoringNotice notice;
    notice.kind = ScoringNotice::Kind::object_destroyed; notice.type = type; notice.object = object;
    notice.object_owner = known_player(owner); notice.killer = known_player(killer);
    scoring_notice_handler(notice);
}
void GalacticSession::Impl::tell_scoring_planet(const PlanetId planet, const PlayerId old_owner, const PlayerId new_owner) const {
    if (!scoring_notice_handler || old_owner == new_owner) return;
    ScoringNotice notice;
    notice.kind = ScoringNotice::Kind::planet_changed; notice.planet = planet; notice.planet_owner = known_player(new_owner);
    notice.old_owner = known_player(old_owner); notice.new_owner = known_player(new_owner);
    scoring_notice_handler(notice);
}
void GalacticSession::Impl::retire_starbase_type(const std::size_t planet_index) {
    if (!production || !control || control->planets[planet_index].starbase.level) return;
    auto& row = production->planets[planet_index];
    if (!row.starbase_type) return;
    tell_scoring_starbase(row.planet, row.starbase_type, 0); // WGEP-131: the planet still has the owner it lost the base under
    row.starbase_type = 0;
    dirty[static_cast<std::size_t>(StateSection::production)] = true;
}

} // namespace eawr::sim::galactic
