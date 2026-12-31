#include "encoding.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "../replay_internal.hpp"

namespace eawr::sim::galactic::detail {
namespace {
void text_value(std::vector<std::uint8_t>& out, const std::string& value) {
    put_u32(out, static_cast<std::uint32_t>(value.size())); out.insert(out.end(), value.begin(), value.end());
}
bool text_value(sim::detail::Reader& in, std::string& value) {
    std::uint32_t count{}; if (!in.read_u32(count) || count > 4096 || count > in.remaining()) return false;
    for (std::uint32_t i = 0; i < count; ++i) { std::uint8_t c{}; if (!in.read_u8(c) || !c) return false; value.push_back(static_cast<char>(c)); }
    return true;
}
void identities(std::vector<std::uint8_t>& out, const std::vector<TypeId>& rows) {
    put_u32(out, static_cast<std::uint32_t>(rows.size())); for (const auto id : rows) put_u64(out, id);
}
bool identities(sim::detail::Reader& in, std::vector<TypeId>& rows) {
    std::uint32_t count{}; if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 8) return false;
    for (std::uint32_t i = 0; i < count; ++i) { TypeId id{}; if (!in.read_u64(id) || !id) return false; rows.push_back(id); }
    return true;
}
void corruption_choice(std::vector<std::uint8_t>& out, const CorruptionChoice& c) {
    put_u8(out, static_cast<std::uint8_t>(c.type)); put_u8(out, static_cast<std::uint8_t>(c.required_mission_type));
    put_i64(out, c.price.raw()); put_i64(out, c.credit_reward.raw()); put_i64(out, c.unlock_build_cost.raw());
    put_u32(out, c.unit_count); put_u32(out, c.mission_count); identities(out, c.unit_types); identities(out, c.planet_types);
    text_value(out, c.briefing); text_value(out, c.map); text_value(out, c.script); put_u8(out, c.mode);
    put_u64(out, c.tactical_upgrade); put_u64(out, c.build_unlock);
}
bool corruption_choice(sim::detail::Reader& in, CorruptionChoice& c) {
    std::uint8_t type{}, required{}; std::int64_t price{}, reward{}, cost{};
    if (!in.read_u8(type) || type > 8 || !in.read_u8(required) || required > 8
        || !in.read_i64(price) || price < 0 || !in.read_i64(reward) || !in.read_i64(cost)
        || !in.read_u32(c.unit_count) || !in.read_u32(c.mission_count) || !identities(in, c.unit_types) || !identities(in, c.planet_types)
        || !text_value(in, c.briefing) || !text_value(in, c.map) || !text_value(in, c.script)
        || !in.read_u8(c.mode) || c.mode > 2 || !in.read_u64(c.tactical_upgrade) || !in.read_u64(c.build_unlock)) return false;
    c.type = static_cast<corruption_fixture::Type>(type); c.required_mission_type = static_cast<corruption_fixture::Type>(required);
    c.price = math::Fixed::from_raw(price); c.credit_reward = math::Fixed::from_raw(reward); c.unlock_build_cost = math::Fixed::from_raw(cost); return true;
}
void curve(std::vector<std::uint8_t>& out, const std::vector<AbilityCurvePoint>& values) {
    put_u32(out, static_cast<std::uint32_t>(values.size()));
    for (const auto& p : values) { put_i64(out, p.x.raw()); put_i64(out, p.y.raw()); }
}
bool curve(sim::detail::Reader& in, std::vector<AbilityCurvePoint>& values, bool allow_duplicate_x = false) {
    std::uint32_t count{};
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 16) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::int64_t x{}, y{};
        if (!in.read_i64(x) || !in.read_i64(y) || (!values.empty()
            && (x < values.back().x.raw() || (!allow_duplicate_x && x == values.back().x.raw())))) return false;
        values.push_back({math::Fixed::from_raw(x), math::Fixed::from_raw(y)});
    }
    return true;
}
void names(std::vector<std::uint8_t>& out, const std::vector<std::string>& rows) {
    put_u32(out, static_cast<std::uint32_t>(rows.size())); for (const auto& name : rows) text_value(out, name);
}
bool names(sim::detail::Reader& in, std::vector<std::string>& rows) {
    std::uint32_t count{};
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 4) return false;
    for (std::uint32_t i = 0; i < count; ++i) { std::string name; if (!text_value(in, name) || name.empty()) return false; rows.push_back(std::move(name)); }
    return true;
}
void target(std::vector<std::uint8_t>& out, const PreparedTarget& t) {
    put_u64(out, t.target); put_u64(out, t.company); put_i64(out, t.price.raw()); put_i64(out, t.absence.raw());
    put_i64(out, t.target_absence.raw()); put_u8(out, t.valid ? 1 : 0);
}
void theft(std::vector<std::uint8_t>& out, const PreparedTheft& t) {
    put_u64(out, t.technology); put_i64(out, t.price.raw()); put_i64(out, t.chance.raw());
    put_i64(out, t.absence.raw()); put_u8(out, t.advance ? 1 : 0);
}
}
void encode_prepared_ability(std::vector<std::uint8_t>& out, const PreparedAbility& p) {
    put_u64(out, p.preparation); put_u64(out, p.actor); put_u64(out, p.planet);
    put_u8(out, static_cast<std::uint8_t>(p.kind)); put_u32(out, p.choice); put_u32(out, p.item);
    put_i64(out, p.price.raw()); put_i64(out, p.absence.raw()); put_u8(out, p.owned ? 1 : 0);
    if (p.kind == AbilityKind::technology_theft) {
        put_u64(out, p.theft.technology); put_i64(out, p.theft.price.raw());
        put_i64(out, p.theft.chance.raw()); put_i64(out, p.theft.absence.raw()); put_u8(out, p.theft.advance ? 1 : 0);
    }
    if (p.kind == AbilityKind::corruption) { put_u8(out, static_cast<std::uint8_t>(p.corruption.type)); put_u8(out, p.corruption.slot); }
    if (p.kind == AbilityKind::structure_sabotage || p.kind == AbilityKind::hero_neutralization) {
        put_u64(out, p.target); put_u64(out, p.company); put_i64(out, p.target_absence.raw()); put_u8(out, p.valid ? 1 : 0);
    }
}
std::optional<PreparedAbility> decode_prepared_ability(std::span<const std::uint8_t> bytes) {
    sim::detail::Reader in(bytes); PreparedAbility p; std::uint8_t kind{}, owned{}; std::int64_t price{}, absence{};
    if (!in.read_u64(p.preparation) || !in.read_u64(p.actor) || !p.actor
        || !in.read_u64(p.planet) || !p.planet || !in.read_u8(kind) || kind < 1 || kind > 7
        || !in.read_u32(p.choice) || !in.read_u32(p.item) || !in.read_i64(price) || price < 0
        || !in.read_i64(absence) || absence < 0 || !in.read_u8(owned) || owned > 1) return {};
    // WGCH-155/156: only a queued strategic drop carries no host-issued preparation (zero).
    if (!p.preparation && kind != 5) return {};
    if (kind == 1 && !p.item) return {};
    if (kind == 2) {
        std::int64_t theft_price{}, chance{}, theft_absence{}; std::uint8_t advance{};
        if (p.item || owned || !in.read_u64(p.theft.technology) || !p.theft.technology
            || !in.read_i64(theft_price) || theft_price != price || !in.read_i64(chance) || chance < 0 || chance > math::Fixed::scale
            || !in.read_i64(theft_absence) || theft_absence != absence || !in.read_u8(advance) || advance > 1) return {};
        p.theft.price = math::Fixed::from_raw(theft_price); p.theft.chance = math::Fixed::from_raw(chance);
        p.theft.absence = math::Fixed::from_raw(theft_absence); p.theft.advance = advance != 0;
    }
    if (kind == 3) {
        std::uint8_t type{};
        if (p.item || owned || absence || !in.read_u8(type) || type < 1 || type > 8 || !in.read_u8(p.corruption.slot) || p.corruption.slot > 2) return {};
        p.corruption.type = static_cast<corruption_fixture::Type>(type);
    }
    if ((kind == 4 || kind == 5) && (p.item || owned || absence)) return {};
    if (kind == 6 || kind == 7) {
        std::int64_t target_absence{}; std::uint8_t valid{};
        if (p.item || owned || !in.read_u64(p.target) || (kind == 6 && !p.target) || !in.read_u64(p.company) || (kind == 7 && !p.company)
            || !in.read_i64(target_absence) || target_absence < 0 || !in.read_u8(valid) || valid > 1
            || (kind == 6 && (!valid || target_absence || p.company))) return {};
        p.target_absence = math::Fixed::from_raw(target_absence); p.valid = valid != 0;
    }
    if (kind == 5 && price) return {};
    if (in.remaining()) return {};
    p.kind = static_cast<AbilityKind>(kind); p.price = math::Fixed::from_raw(price);
    p.absence = math::Fixed::from_raw(absence); p.owned = owned != 0; return p;
}
namespace {
bool own_absence(const SabotageAbilityProfile& s) {
    return s.respawn_minimum.raw() || s.respawn_maximum.raw();
}
bool sabotage_absence(const GalacticAbilitySetup& setup) {
    return std::any_of(setup.profiles.begin(), setup.profiles.end(), [](const auto& p) { return p.sabotage && own_absence(*p.sabotage); });
}
} // namespace
void encode_ability_setup(std::vector<std::uint8_t>& out, const GalacticAbilitySetup& setup) {
    const bool prevented = !setup.siphon_preventing_types.empty(), absence = prevented || sabotage_absence(setup);
    put_u32(out, prevented ? ability_setup_version : absence ? sabotage_absence_setup : oldest_ability_setup); put_i64(out, setup.default_hero_absence.raw()); // WGCH-200: per-planet policy replaces tutorial admission
    put_u32(out, static_cast<std::uint32_t>(setup.profiles.size()));
    for (const auto& p : setup.profiles) {
        put_u8(out, static_cast<std::uint8_t>(p.ground_activated.size()));
        for (const auto kind : p.ground_activated) put_u8(out, static_cast<std::uint8_t>(kind));
        put_u8(out, p.removal ? 1 : 0);
        if (p.removal) {
            const auto& r = *p.removal;
            text_value(out, r.name); text_value(out, r.text_identity); text_value(out, r.activation_sfx);
            put_i64(out, r.cost_multiplier.raw()); put_i64(out, r.seconds.raw());
            put_u8(out, r.initially_enabled ? 1 : 0); put_u8(out, r.causes_despawn ? 1 : 0); put_u8(out, r.hero ? 1 : 0);
        }
        put_u8(out, p.siphon ? 1 : 0);
        if (p.siphon) {
            const auto& s = *p.siphon;
            text_value(out, s.name); text_value(out, s.text_identity);
            put_i64(out, s.minimum.raw()); put_i64(out, s.maximum.raw()); put_u32(out, s.cycles);
            put_i64(out, s.respawn_minimum.raw()); put_i64(out, s.respawn_maximum.raw());
            put_u8(out, s.initially_enabled ? 1 : 0); put_u8(out, s.causes_despawn ? 1 : 0); put_u8(out, s.hero ? 1 : 0);
        }
        put_u8(out, p.spy ? 1 : 0);
        if (p.spy) {
            const auto& s = *p.spy; text_value(out, s.name); text_value(out, s.text_identity);
            put_u64(out, s.identity); put_i64(out, s.duration.raw()); put_u32(out, s.mask);
            put_u8(out, s.initially_enabled ? 1 : 0); put_u8(out, s.causes_despawn ? 1 : 0); put_u8(out, s.hero ? 1 : 0);
        }
        put_u8(out, static_cast<std::uint8_t>(p.auto_spies.size()));
        for (const auto& a : p.auto_spies) {
            text_value(out, a.text_identity); put_u64(out, a.identity); put_i64(out, a.duration.raw());
            put_i64(out, a.influence_range.raw()); put_u32(out, a.mask);
        }
        put_u64(out, p.type); put_i64(out, p.market.price_modifier.raw()); put_u8(out, p.market.causes_despawn ? 1 : 0);
        put_u8(out, p.named ? 1 : 0); put_u8(out, p.respawn_whole_team ? 1 : 0); put_u8(out, p.initially_enabled ? 1 : 0); put_u64(out, p.respawn_structure);
        put_u32(out, static_cast<std::uint32_t>(p.market.absence_min.size()));
        for (std::size_t i = 0; i < p.market.absence_min.size(); ++i) {
            put_i64(out, p.market.absence_min[i].raw()); put_i64(out, p.market.absence_max[i].raw());
        }
        put_u8(out, p.has_market ? 1 : 0); put_u8(out, p.theft ? 1 : 0);
        if (p.theft) {
            const auto& t = *p.theft;
            curve(out, t.availability); curve(out, t.ground); curve(out, t.space); curve(out, t.difficulty);
            put_i64(out, t.affinity_price.raw()); put_i64(out, t.affinity_chance.raw()); put_u8(out, t.initially_enabled ? 1 : 0);
            put_u32(out, static_cast<std::uint32_t>(t.absence_min.size()));
            for (std::size_t i = 0; i < t.absence_min.size(); ++i) { put_i64(out, t.absence_min[i].raw()); put_i64(out, t.absence_max[i].raw()); }
        }
        put_u8(out, p.corruption ? 1 : 0); put_u8(out, p.lifecycle_only ? 1 : 0);
        if (p.corruption) { text_value(out, p.corruption->name); put_u8(out, p.corruption->initially_enabled ? 1 : 0); }
        put_u8(out, p.hack ? 1 : 0);
        if (p.hack) { text_value(out, p.hack->name); put_u8(out, p.hack->initially_enabled ? 1 : 0); }
        put_u8(out, p.destruction ? 1 : 0);
        if (p.destruction) { text_value(out, p.destruction->name); put_u8(out, p.destruction->initially_enabled ? 1 : 0); }
        put_u8(out, p.sabotage ? 1 : 0);
        if (p.sabotage) { text_value(out, p.sabotage->name); put_u8(out, p.sabotage->initially_enabled ? 1 : 0); put_i64(out, p.sabotage->cost_factor.raw()); }
        if (p.sabotage && absence) { put_i64(out, p.sabotage->respawn_minimum.raw()); put_i64(out, p.sabotage->respawn_maximum.raw()); }
        put_u8(out, p.neutralize ? 1 : 0);
        if (p.neutralize) {
            const auto& n = *p.neutralize;
            text_value(out, n.name); put_u8(out, n.initially_enabled ? 1 : 0);
            curve(out, n.base_curve); curve(out, n.history_curve); curve(out, n.corruption_curve);
            put_i64(out, n.minor_modifier.raw()); put_i64(out, n.major_modifier.raw());
            put_i64(out, n.actor_absence_min.raw()); put_i64(out, n.actor_absence_max.raw());
            put_i64(out, n.target_absence_min.raw()); put_i64(out, n.target_absence_max.raw());
            put_u8(out, n.can_minor ? 1 : 0); put_u8(out, n.can_major ? 1 : 0);
        }
    }
    put_u32(out, static_cast<std::uint32_t>(setup.technologies.size()));
    for (const auto& t : setup.technologies) { put_u64(out, t.type); put_i64(out, t.price.raw()); put_u8(out, t.space ? 1 : 0); }
    put_u32(out, static_cast<std::uint32_t>(setup.theft_planets.size()));
    for (const auto& p : setup.theft_planets) {
        put_u64(out, p.planet); put_i64(out, p.availability.raw()); put_i64(out, p.difficulty.raw());
        put_u8(out, p.auto_capture_minor ? (*p.auto_capture_minor ? 2 : 1) : 0);
        put_u32(out, static_cast<std::uint32_t>(p.affinity_types.size()));
        for (const auto id : p.affinity_types) put_u64(out, id);
    }
    put_u32(out, static_cast<std::uint32_t>(setup.activated_corruption_abilities.size()));
    for (const auto& name : setup.activated_corruption_abilities) text_value(out, name);
    put_u32(out, static_cast<std::uint32_t>(setup.corruption_planets.size()));
    for (const auto& p : setup.corruption_planets) {
        put_u64(out, p.planet); put_u64(out, p.type); put_u8(out, p.retains_influence ? 1 : 0);
        put_i64(out, p.removal_base_cost.raw());
        for (const auto& c : p.slots) corruption_choice(out, c);
    }
    put_u32(out, static_cast<std::uint32_t>(setup.corruption_players.size()));
    for (const auto& p : setup.corruption_players) { put_u32(out, p.player); for (const auto id : p.automatic_upgrades) put_u64(out, id); }
    put_u32(out, static_cast<std::uint32_t>(setup.corruption_prerequisites.size()));
    for (const auto& t : setup.corruption_prerequisites) { put_u64(out, t.type); put_u8(out, t.consumable ? 1 : 0); put_u8(out, t.named ? 1 : 0); }
    put_u32(out, static_cast<std::uint32_t>(setup.initial_corruption.size()));
    for (const auto& r : setup.initial_corruption) { put_u64(out, r.planet); put_u8(out, static_cast<std::uint8_t>(r.type)); put_u32(out, r.recipient); }
    put_u8(out, setup.multiplayer ? 1 : 0); put_u8(out, setup.fast_corruption ? 1 : 0);
    put_u32(out, static_cast<std::uint32_t>(setup.ruined_income.size()));
    for (const auto& r : setup.ruined_income) { put_u64(out, r.planet); put_i64(out, r.credits.raw()); }
    put_u64(out, setup.hack_required_type); put_i64(out, setup.hack_cost.raw());
    put_u32(out, static_cast<std::uint32_t>(setup.activated_hack_abilities.size()));
    for (const auto& name : setup.activated_hack_abilities) text_value(out, name);
    put_u32(out, static_cast<std::uint32_t>(setup.activated_destruction_abilities.size()));
    for (const auto& name : setup.activated_destruction_abilities) text_value(out, name);
    names(out, setup.activated_spy_abilities);
    names(out, setup.activated_removal_abilities);
    names(out, setup.activated_siphon_abilities);
    names(out, setup.activated_sabotage_abilities); names(out, setup.activated_neutralize_abilities);
    put_u32(out, static_cast<std::uint32_t>(setup.sabotage_costs.size()));
    for (const auto& c : setup.sabotage_costs) { put_u64(out, c.type); put_i64(out, c.cost.raw()); }
    put_u32(out, static_cast<std::uint32_t>(setup.neutralization_targets.size()));
    for (const auto& t : setup.neutralization_targets) {
        put_u64(out, t.type); put_i64(out, t.cost.raw()); put_u8(out, t.major_allowed ? 1 : 0); put_u8(out, t.minor_allowed ? 1 : 0);
    }
    put_u32(out, static_cast<std::uint32_t>(setup.generic_hero_types.size()));
    for (const auto type : setup.generic_hero_types) put_u64(out, type);
    if (prevented) {
        put_u32(out, static_cast<std::uint32_t>(setup.siphon_preventing_types.size()));
        for (const auto type : setup.siphon_preventing_types) put_u64(out, type);
    }
}
std::optional<GalacticAbilitySetup> decode_ability_setup(std::span<const std::uint8_t> bytes) {
    sim::detail::Reader in(bytes); GalacticAbilitySetup result; std::uint32_t version{}, count{}; std::int64_t value{};
    if (!in.read_u32(version) || version < oldest_ability_setup || version > ability_setup_version || !in.read_i64(value)
        || !in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 32) return {};
    result.default_hero_absence = math::Fixed::from_raw(value); TypeId previous{};
    for (std::uint32_t i = 0; i < count; ++i) {
        GalacticAbilityProfile p; std::uint8_t group_count{};
        if (!in.read_u8(group_count) || group_count > 10) return {};
        for (std::uint8_t j = 0; j < group_count; ++j) {
            std::uint8_t value_kind{};
            if (!in.read_u8(value_kind) || value_kind < 1 || value_kind > 10) return {};
            const auto kind = static_cast<AbilityKind>(value_kind);
            if (std::find(p.ground_activated.begin(), p.ground_activated.end(), kind) != p.ground_activated.end()) return {};
            p.ground_activated.push_back(kind);
        }
        std::uint8_t has_removal{};
        if (!in.read_u8(has_removal) || has_removal > 1) return {};
        if (has_removal) {
            auto& r = p.removal.emplace(); std::int64_t multiplier{}, seconds{}; std::uint8_t enabled{}, consumes{}, hero{};
            if (!text_value(in, r.name) || r.name.empty() || !text_value(in, r.text_identity) || r.text_identity.size() > 1024
                || !text_value(in, r.activation_sfx) || !in.read_i64(multiplier) || multiplier < 0
                || !in.read_i64(seconds) || seconds <= 0 || !in.read_u8(enabled) || enabled > 1
                || !in.read_u8(consumes) || consumes > 1 || !in.read_u8(hero) || hero > 1) return {};
            r.cost_multiplier = math::Fixed::from_raw(multiplier); r.seconds = math::Fixed::from_raw(seconds);
            r.initially_enabled = enabled != 0; r.causes_despawn = consumes != 0; r.hero = hero != 0;
        }
        std::uint8_t has_siphon{};
        if (!in.read_u8(has_siphon) || has_siphon > 1) return {};
        if (has_siphon) {
            auto& s = p.siphon.emplace(); std::int64_t low{}, high{}, absence_low{}, absence_high{}; std::uint8_t enabled{}, consumes{}, hero{};
            if (!text_value(in, s.name) || s.name.empty() || !text_value(in, s.text_identity) || s.text_identity.size() > 1024
                || !in.read_i64(low) || !in.read_i64(high) || low > high
                || !in.read_u32(s.cycles) || !in.read_i64(absence_low) || !in.read_i64(absence_high) || absence_low > absence_high
                || !in.read_u8(enabled) || enabled > 1
                || !in.read_u8(consumes) || consumes > 1 || !in.read_u8(hero) || hero > 1) return {};
            s.minimum = math::Fixed::from_raw(low); s.maximum = math::Fixed::from_raw(high);
            s.respawn_minimum = math::Fixed::from_raw(absence_low); s.respawn_maximum = math::Fixed::from_raw(absence_high);
            s.initially_enabled = enabled != 0; s.causes_despawn = consumes != 0; s.hero = hero != 0;
        }
        std::uint8_t has_spy{};
        if (!in.read_u8(has_spy) || has_spy > 1) return {};
        if (has_spy) {
            auto& s = p.spy.emplace(); std::int64_t duration{}; std::uint8_t enabled{}, consumes{}, hero{};
            if (!text_value(in, s.name) || s.name.empty() || !text_value(in, s.text_identity) || s.text_identity.size() > 1024
                || !in.read_u64(s.identity) || !s.identity || !in.read_i64(duration) || duration <= 0
                || !in.read_u32(s.mask) || (s.mask & ~all_intelligence)
                || !in.read_u8(enabled) || enabled > 1 || !in.read_u8(consumes) || consumes > 1 || !in.read_u8(hero) || hero > 1) return {};
            s.duration = math::Fixed::from_raw(duration); s.initially_enabled = enabled != 0; s.causes_despawn = consumes != 0; s.hero = hero != 0;
        }
        std::uint8_t auto_count{};
        if (!in.read_u8(auto_count) || auto_count > 8) return {};
        for (std::uint8_t j = 0; j < auto_count; ++j) {
            AutoSpyProfile a; std::int64_t duration{}, range{};
            if (!text_value(in, a.text_identity) || a.text_identity.size() > 1024 || !in.read_u64(a.identity) || !a.identity
                || !in.read_i64(duration) || duration >= 0 || !in.read_i64(range) || !in.read_u32(a.mask) || (a.mask & ~all_intelligence)) return {};
            a.duration = math::Fixed::from_raw(duration); a.influence_range = math::Fixed::from_raw(range);
            p.auto_spies.push_back(std::move(a));
        }
        std::uint8_t despawn{}, named{}, whole{}, enabled{}; std::uint32_t ranges{};
        if (!in.read_u64(p.type) || p.type <= previous || !in.read_i64(value) || value < 0
            || !in.read_u8(despawn) || despawn > 1 || !in.read_u8(named) || named > 1
            || !in.read_u8(whole) || whole > 1 || !in.read_u8(enabled) || enabled > 1 || !in.read_u64(p.respawn_structure)
            || !in.read_u32(ranges) || (ranges != 0 && ranges != 5) || ranges > in.remaining() / 16) return {};
        previous = p.type; p.market.price_modifier = math::Fixed::from_raw(value);
        p.market.causes_despawn = despawn != 0; p.named = named != 0; p.respawn_whole_team = whole != 0; p.initially_enabled = enabled != 0;
        for (std::uint32_t j = 0; j < ranges; ++j) {
            std::int64_t low{}, high{};
            if (!in.read_i64(low) || low < 0 || !in.read_i64(high) || high < low) return {};
            p.market.absence_min.push_back(math::Fixed::from_raw(low)); p.market.absence_max.push_back(math::Fixed::from_raw(high));
        }
        std::uint8_t market{}, has_theft{};
        if (!in.read_u8(market) || market > 1 || !in.read_u8(has_theft) || has_theft > 1) return {};
        p.has_market = market != 0;
        if (has_theft) {
            auto& t = p.theft.emplace(); std::int64_t price{}, chance{}; std::uint8_t theft_enabled{};
            if (!curve(in, t.availability) || !curve(in, t.ground) || !curve(in, t.space) || !curve(in, t.difficulty)
                || !in.read_i64(price) || !in.read_i64(chance) || !in.read_u8(theft_enabled) || theft_enabled > 1
                || !in.read_u32(ranges) || (ranges && ranges != 5) || ranges > in.remaining() / 16) return {};
            t.affinity_price = math::Fixed::from_raw(price); t.affinity_chance = math::Fixed::from_raw(chance); t.initially_enabled = theft_enabled != 0;
            for (std::uint32_t j = 0; j < ranges; ++j) {
                std::int64_t low{}, high{};
                if (!in.read_i64(low) || low < 0 || !in.read_i64(high) || high < low) return {};
                t.absence_min.push_back(math::Fixed::from_raw(low)); t.absence_max.push_back(math::Fixed::from_raw(high));
            }
        }
        std::uint8_t corruption{}, lifecycle{};
        if (!in.read_u8(corruption) || corruption > 1 || !in.read_u8(lifecycle) || lifecycle > 1) return {};
        p.lifecycle_only = lifecycle != 0;
        if (corruption) {
            auto& c = p.corruption.emplace(); std::uint8_t flag{};
            if (!text_value(in, c.name) || c.name.empty() || !in.read_u8(flag) || flag > 1) return {};
            c.initially_enabled = flag != 0;
        }
        std::uint8_t has_hack{}, has_destruction{};
        if (!in.read_u8(has_hack) || has_hack > 1) return {};
        if (has_hack) {
            auto& h = p.hack.emplace(); std::uint8_t flag{};
            if (!text_value(in, h.name) || h.name.empty() || !in.read_u8(flag) || flag > 1) return {};
            h.initially_enabled = flag != 0;
        }
        if (!in.read_u8(has_destruction) || has_destruction > 1) return {};
        if (has_destruction) {
            auto& d = p.destruction.emplace(); std::uint8_t flag{};
            if (!text_value(in, d.name) || d.name.empty() || !in.read_u8(flag) || flag > 1) return {};
            d.initially_enabled = flag != 0;
        }
        std::uint8_t has_sabotage{}, has_neutralize{};
        if (!in.read_u8(has_sabotage) || has_sabotage > 1) return {};
        if (has_sabotage) {
            auto& s = p.sabotage.emplace(); std::uint8_t flag{}; std::int64_t factor{};
            if (!text_value(in, s.name) || s.name.empty() || !in.read_u8(flag) || flag > 1 || !in.read_i64(factor)) return {};
            s.initially_enabled = flag != 0; s.cost_factor = math::Fixed::from_raw(factor);
            if (version >= sabotage_absence_setup) {
                std::int64_t absence_low{}, absence_high{};
                if (!in.read_i64(absence_low) || !in.read_i64(absence_high) || absence_low > absence_high) return {};
                s.respawn_minimum = math::Fixed::from_raw(absence_low); s.respawn_maximum = math::Fixed::from_raw(absence_high);
            }
        }
        if (!in.read_u8(has_neutralize) || has_neutralize > 1
            || (!market && !has_theft && !corruption && !lifecycle && !has_hack && !has_destruction && !has_sabotage && !has_neutralize && !has_spy && !has_removal && !has_siphon && p.auto_spies.empty())) return {};
        if (has_neutralize) {
            auto& n = p.neutralize.emplace(); std::uint8_t flag{}, minor{}, major{};
            std::int64_t minor_mod{}, major_mod{}, a_lo{}, a_hi{}, t_lo{}, t_hi{};
            if (!text_value(in, n.name) || n.name.empty() || !in.read_u8(flag) || flag > 1
                || !curve(in, n.base_curve, true) || !curve(in, n.history_curve, true) || !curve(in, n.corruption_curve, true)
                || !in.read_i64(minor_mod) || !in.read_i64(major_mod) || !in.read_i64(a_lo) || !in.read_i64(a_hi)
                || !in.read_i64(t_lo) || !in.read_i64(t_hi) || !in.read_u8(minor) || minor > 1 || !in.read_u8(major) || major > 1) return {};
            n.initially_enabled = flag != 0; n.minor_modifier = math::Fixed::from_raw(minor_mod); n.major_modifier = math::Fixed::from_raw(major_mod);
            n.actor_absence_min = math::Fixed::from_raw(a_lo); n.actor_absence_max = math::Fixed::from_raw(a_hi);
            n.target_absence_min = math::Fixed::from_raw(t_lo); n.target_absence_max = math::Fixed::from_raw(t_hi);
            n.can_minor = minor != 0; n.can_major = major != 0;
        }
        result.profiles.push_back(std::move(p));
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 17) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        TheftTechnology t; std::uint8_t space{};
        if (!in.read_u64(t.type) || !t.type || !in.read_i64(value) || !in.read_u8(space) || space > 1) return {};
        t.price = math::Fixed::from_raw(value); t.space = space != 0; result.technologies.push_back(t);
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 29) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        TheftPlanet p; std::int64_t difficulty{}; std::uint8_t capture{}; std::uint32_t affinities{};
        if (!in.read_u64(p.planet) || !p.planet || (!result.theft_planets.empty() && p.planet <= result.theft_planets.back().planet)
            || !in.read_i64(value) || !in.read_i64(difficulty) || !in.read_u8(capture) || capture > 2
            || !in.read_u32(affinities) || affinities > galactic_max_objects || affinities > in.remaining() / 8) return {};
        p.availability = math::Fixed::from_raw(value); p.difficulty = math::Fixed::from_raw(difficulty);
        if (capture) p.auto_capture_minor = capture == 2;
        TypeId last{};
        for (std::uint32_t j = 0; j < affinities; ++j) { TypeId id{}; if (!in.read_u64(id) || id <= last) return {}; last = id; p.affinity_types.push_back(id); }
        result.theft_planets.push_back(std::move(p));
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 4) return {};
    for (std::uint32_t i = 0; i < count; ++i) { std::string name; if (!text_value(in, name) || name.empty()) return {}; result.activated_corruption_abilities.push_back(std::move(name)); }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 17) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CorruptionPlanet p; std::uint8_t retained{};
        if (!in.read_u64(p.planet) || !p.planet || !in.read_u64(p.type) || !p.type || !in.read_u8(retained) || retained > 1) return {};
        if (!in.read_i64(value)) return {};
        p.removal_base_cost = math::Fixed::from_raw(value); p.retains_influence = retained != 0;
        for (auto& c : p.slots) if (!corruption_choice(in, c)) return {};
        result.corruption_planets.push_back(std::move(p));
    }
    if (!in.read_u32(count) || count > galactic_max_players || count > in.remaining() / 76) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CorruptionPlayer p; if (!in.read_u32(p.player) || !p.player) return {};
        for (auto& id : p.automatic_upgrades) if (!in.read_u64(id)) return {};
        result.corruption_players.push_back(p);
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 10) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        CorruptionPrerequisiteType p; std::uint8_t consume{}, named{};
        if (!in.read_u64(p.type) || !p.type || !in.read_u8(consume) || consume > 1 || !in.read_u8(named) || named > 1) return {};
        p.consumable = consume != 0; p.named = named != 0; result.corruption_prerequisites.push_back(p);
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 13) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        InitialCorruption r; std::uint8_t type{};
        if (!in.read_u64(r.planet) || !r.planet || !in.read_u8(type) || type > 8 || !in.read_u32(r.recipient) || !r.recipient) return {};
        r.type = static_cast<corruption_fixture::Type>(type); result.initial_corruption.push_back(r);
    }
    std::uint8_t multiplayer{}, fast{};
    if (!in.read_u8(multiplayer) || multiplayer > 1 || !in.read_u8(fast) || fast > 1) return {};
    result.multiplayer = multiplayer != 0; result.fast_corruption = fast != 0;
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 16) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        RuinedPlanetIncome r; std::int64_t credits{};
        if (!in.read_u64(r.planet) || !r.planet || (!result.ruined_income.empty() && r.planet <= result.ruined_income.back().planet)
            || !in.read_i64(credits) || credits < 0) return {};
        r.credits = math::Fixed::from_raw(credits); result.ruined_income.push_back(r);
    }
    std::int64_t hack_cost{};
    if (!in.read_u64(result.hack_required_type) || !in.read_i64(hack_cost) || hack_cost < 0 || !in.read_u32(count)
        || count > galactic_max_objects || count > in.remaining() / 4) return {};
    result.hack_cost = math::Fixed::from_raw(hack_cost);
    for (std::uint32_t i = 0; i < count; ++i) { std::string name; if (!text_value(in, name) || name.empty()) return {}; result.activated_hack_abilities.push_back(std::move(name)); }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 4) return {};
    for (std::uint32_t i = 0; i < count; ++i) { std::string name; if (!text_value(in, name) || name.empty()) return {}; result.activated_destruction_abilities.push_back(std::move(name)); }
    if (!names(in, result.activated_spy_abilities) || !names(in, result.activated_removal_abilities)
        || !names(in, result.activated_siphon_abilities) || !names(in, result.activated_sabotage_abilities) || !names(in, result.activated_neutralize_abilities)) return {};
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 16) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        SabotageStructureCost c; std::int64_t cost{};
        if (!in.read_u64(c.type) || !c.type || (!result.sabotage_costs.empty() && c.type <= result.sabotage_costs.back().type)
            || !in.read_i64(cost) || cost < 0) return {};
        c.cost = math::Fixed::from_raw(cost); result.sabotage_costs.push_back(c);
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 18) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        NeutralizationTarget t; std::int64_t cost{}; std::uint8_t major{}, minor{};
        if (!in.read_u64(t.type) || !t.type || (!result.neutralization_targets.empty() && t.type <= result.neutralization_targets.back().type)
            || !in.read_i64(cost) || !in.read_u8(major) || major > 1 || !in.read_u8(minor) || minor > 1) return {};
        t.cost = math::Fixed::from_raw(cost); t.major_allowed = major != 0; t.minor_allowed = minor != 0;
        result.neutralization_targets.push_back(t);
    }
    if (!in.read_u32(count) || count > galactic_max_objects || count > in.remaining() / 8) return {};
    for (std::uint32_t i = 0; i < count; ++i) {
        TypeId type{};
        if (!in.read_u64(type) || !type || (!result.generic_hero_types.empty() && type <= result.generic_hero_types.back())) return {};
        result.generic_hero_types.push_back(type);
    }
    if (version == sabotage_absence_setup && !sabotage_absence(result)) return {}; // it would have been written as 15
    if (version > sabotage_absence_setup) {
        // An empty list would have been written as 15 or 16.
        if (!in.read_u32(count) || !count || count > galactic_max_objects || count > in.remaining() / 8) return {};
        for (std::uint32_t i = 0; i < count; ++i) {
            TypeId type{};
            if (!in.read_u64(type) || !type
                || (!result.siphon_preventing_types.empty() && type <= result.siphon_preventing_types.back())) return {};
            result.siphon_preventing_types.push_back(type);
        }
    }
    return in.remaining() ? std::nullopt : std::optional(std::move(result));
}
void encode_ability_state(std::vector<std::uint8_t>& out, const GalacticAbilityState& s) {
    put_u32(out, 11); put_u64(out, s.next_request); // encoding 11 adds siphon service flags
    put_u32(out, static_cast<std::uint32_t>(s.actors.size()));
    for (const auto& a : s.actors) {
        put_u64(out, a.actor); put_u64(out, a.type); put_u8(out, a.enabled ? 1 : 0); put_u8(out, a.cancelled ? 1 : 0);
        put_u8(out, a.theft_enabled ? 1 : 0); put_u8(out, a.theft_cancelled ? 1 : 0);
        put_u8(out, a.corruption_enabled ? 1 : 0); put_u8(out, a.corruption_cancelled ? 1 : 0);
        put_u8(out, a.hack_enabled ? 1 : 0); put_u8(out, a.hack_cancelled ? 1 : 0);
        put_u8(out, a.destruction_enabled ? 1 : 0); put_u8(out, a.destruction_cancelled ? 1 : 0);
        put_u8(out, a.sabotage_enabled ? 1 : 0); put_u8(out, a.sabotage_cancelled ? 1 : 0);
        put_u8(out, a.neutralize_enabled ? 1 : 0); put_u8(out, a.neutralize_cancelled ? 1 : 0);
        put_u8(out, a.spy_enabled ? 1 : 0); put_u8(out, a.spy_cancelled ? 1 : 0);
        put_u32(out, static_cast<std::uint32_t>(a.spy_targets.size()));
        for (const auto planet : a.spy_targets) put_u64(out, planet);
        put_u8(out, a.contested_check_disabled ? 1 : 0);
        put_u8(out, a.removal_enabled ? 1 : 0); put_u8(out, a.removal_cancelled ? 1 : 0);
        put_u8(out, a.siphon_enabled ? 1 : 0); put_u8(out, a.siphon_cancelled ? 1 : 0);
    }
    put_u32(out, static_cast<std::uint32_t>(s.preparations.size()));
    for (const auto& p : s.preparations) {
        put_u64(out, p.id); put_u64(out, p.actor); put_u64(out, p.planet); put_i64(out, p.absence.raw());
        put_u8(out, p.open ? 1 : 0); put_u32(out, static_cast<std::uint32_t>(p.offers.size()));
        for (const auto& offer : p.offers) { put_u32(out, offer.item); put_i64(out, offer.price.raw()); put_u8(out, offer.owned ? 1 : 0); }
        put_u8(out, static_cast<std::uint8_t>(p.kind)); put_u32(out, static_cast<std::uint32_t>(p.theft_choices.size()));
        for (const auto& t : p.theft_choices) theft(out, t);
        put_u32(out, static_cast<std::uint32_t>(p.corruption_choices.size()));
        for (const auto& c : p.corruption_choices) { put_u8(out, static_cast<std::uint8_t>(c.type)); put_u8(out, c.slot); }
        put_u32(out, static_cast<std::uint32_t>(p.target_choices.size()));
        for (const auto& t : p.target_choices) target(out, t);
    }
    put_u32(out, static_cast<std::uint32_t>(s.results.size()));
    for (const auto& r : s.results) {
        put_u64(out, r.request); put_u64(out, r.preparation); put_u64(out, r.actor); put_u64(out, r.planet);
        put_u32(out, r.player); put_u32(out, r.item); put_u8(out, static_cast<std::uint8_t>(r.outcome));
        put_u8(out, static_cast<std::uint8_t>(r.kind)); put_u64(out, r.technology);
    }
    put_u32(out, static_cast<std::uint32_t>(s.transitions.size()));
    for (const auto& r : s.transitions) {
        put_u64(out, r.planet); const auto& t = r.transition;
        put_u8(out, static_cast<std::uint8_t>(t.current)); put_u8(out, static_cast<std::uint8_t>(t.target));
        put_u8(out, t.increasing ? 1 : 0); put_u8(out, t.decreasing ? 1 : 0);
        put_u64(out, t.start); put_u64(out, t.end); put_u64(out, t.last_change);
        // The second bit is the black-market restriction (WGEP-139), so a planet without one hashes as before.
        put_u8(out, static_cast<std::uint8_t>((r.restricted ? 1U : 0U) | (r.black_market_restricted ? 2U : 0U)));
        put_u8(out, r.hologram_enabled ? 1 : 0);
    }
    put_u32(out, static_cast<std::uint32_t>(s.missions.size()));
    for (const auto& m : s.missions) {
        put_u64(out, m.request); put_u64(out, m.actor); put_u64(out, m.planet); put_u32(out, m.player);
        put_u8(out, static_cast<std::uint8_t>(m.choice.type)); put_u8(out, m.choice.slot); put_u8(out, static_cast<std::uint8_t>(m.state));
    }
    put_u32(out, static_cast<std::uint32_t>(s.corruption_usage.size()));
    for (const auto& p : s.corruption_usage) { put_u32(out, p.player); for (const auto count : p.uses) put_u32(out, count); }
    put_u32(out, static_cast<std::uint32_t>(s.planet_entitlements.size()));
    for (const auto& p : s.planet_entitlements) { put_u64(out, p.planet); put_u32(out, p.player); identities(out, p.automatic_upgrades); identities(out, p.tactical_upgrades); identities(out, p.build_unlocks); }
    put_u32(out, static_cast<std::uint32_t>(s.sabotage_history.size()));
    for (const auto& h : s.sabotage_history) { put_u64(out, h.planet); put_u32(out, h.count); }
    put_u32(out, static_cast<std::uint32_t>(s.neutralization_history.size()));
    for (const auto& h : s.neutralization_history) { put_u64(out, h.company); put_u32(out, h.attacker); put_u32(out, h.count); }
}
} // namespace eawr::sim::galactic::detail
