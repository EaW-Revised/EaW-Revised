#include "encoding.hpp"
#include "../replay_internal.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"

namespace eawr::sim::galactic::detail {
namespace {
using Reader = sim::detail::Reader;
bool fixed(Reader& in, math::Fixed& value) { std::int64_t raw{}; if (!in.read_i64(raw)) return false; value = math::Fixed::from_raw(raw); return true; }
bool flag(Reader& in, bool& value) { std::uint8_t raw{}; if (!in.read_u8(raw) || raw > 1) return false; value = raw != 0; return true; }
bool count(Reader& in, std::uint32_t& n, std::size_t minimum) {
    return in.read_u32(n) && n <= galactic_max_objects && n <= in.remaining() / minimum;
}
} // namespace
void encode_income(std::vector<std::uint8_t>& bytes, const IncomeSetup& income, OfferPool* const pool) {
    put_u8(bytes, pool ? income_pooled_version : income_encoding_version); // 3: owner-qualified production reduction targets
    put_u32(bytes, static_cast<std::uint32_t>(income.types.size()));
    for (const auto& type : income.types) {
        // 0: no mining block, 1: one block at position 0 (the stock shape), 2: block positions and further blocks follow.
        const bool plain = type.mining && !type.mining_ability && type.more_mining.empty();
        put_u64(bytes, type.type); put_u8(bytes, !type.mining ? 0 : plain ? 1 : 2);
        if (type.mining) for (auto n : {type.mining->percentage, type.mining->absolute, type.mining->colony_multiplier}) put_i64(bytes, n.raw());
        if (type.mining && !plain) {
            put_u32(bytes, type.mining_ability); put_u32(bytes, static_cast<std::uint32_t>(type.more_mining.size()));
            for (const auto& row : type.more_mining) {
                put_u32(bytes, row.ability);
                for (auto n : {row.profile.percentage, row.profile.absolute, row.profile.colony_multiplier}) put_i64(bytes, n.raw());
            }
        }
        put_u8(bytes, type.gambling ? 1 : 0);
        if (type.gambling) {
            for (auto n : {type.gambling->chance, type.gambling->minimum, type.gambling->maximum}) put_i64(bytes, n.raw());
            put_u32(bytes, type.gambling->interval_frames);
        }
        put_u32(bytes, static_cast<std::uint32_t>(type.reductions.size()));
        for (const auto& row : type.reductions) {
            put_u64(bytes, row.type); put_u32(bytes, row.category); put_i64(bytes, row.reduction.raw());
            put_u8(bytes, row.price ? 1 : 0); put_u8(bytes, row.galaxy_wide ? 1 : 0);
            put_u8(bytes, row.source_owner ? 1 : 0);
            if (row.source_owner) put_u32(bytes, *row.source_owner);
        }
        put_u8(bytes, type.credit_halt ? 1 : 0); // WGEP-163 authored halt profile
        if (type.credit_halt) put_i64(bytes, type.credit_halt->seconds.raw());
        put_u8(bytes, type.technology_price_reduction ? 1 : 0);
        if (type.technology_price_reduction) put_i64(bytes, type.technology_price_reduction->raw());
    }
    put_u32(bytes, static_cast<std::uint32_t>(income.planets.size()));
    for (const auto& row : income.planets) {
        put_u64(bytes, row.planet); put_u8(bytes, row.mining_colony ? 1 : 0);
        put_u8(bytes, row.destroyed ? 1 : 0); put_u8(bytes, row.intimidation ? 1 : 0);
    }
    put_u32(bytes, static_cast<std::uint32_t>(income.sources.size()));
    for (const auto& row : income.sources) {
        put_u64(bytes, row.id); put_u64(bytes, row.type); put_u64(bytes, row.planet); put_u32(bytes, row.owner);
        put_u8(bytes, row.planet_source ? 1 : 0); put_u8(bytes, row.enabled ? 1 : 0);
    }
    if (pool) { put_u32(bytes, pool->intern(income.offers)); return; }
    put_u32(bytes, static_cast<std::uint32_t>(income.offers.size()));
    for (const auto& row : income.offers) {
        put_u64(bytes, row.planet); put_u64(bytes, row.type); put_i64(bytes, row.price.raw()); put_i64(bytes, row.seconds.raw());
    }
}
void encode_income_state(std::vector<std::uint8_t>& bytes, const IncomeState& state, OfferPool* const pool) {
    encode_income(bytes, state.inputs, pool); put_u64(bytes, state.random_draws);
    put_u32(bytes, static_cast<std::uint32_t>(state.gambling.size()));
    for (const auto& row : state.gambling) {
        put_u64(bytes, row.source); put_u64(bytes, row.planet); put_u64(bytes, row.deadline);
        put_i64(bytes, row.income.raw()); put_u8(bytes, row.scheduled ? 1 : 0); put_u32(bytes, row.planet_owner);
    }
    // WGEP-164: saved source-scoped blockers, ascending (planet, source); unexpired rows only.
    put_u32(bytes, static_cast<std::uint32_t>(state.blockers.size()));
    for (const auto& row : state.blockers) {
        put_u64(bytes, row.planet); put_u64(bytes, row.source);
        put_u64(bytes, row.first_frame); put_u64(bytes, row.first_expired_frame);
    }
    put_u32(bytes, static_cast<std::uint32_t>(state.modifier_order.size()));
    for (const auto& row : state.modifier_order) {
        put_u64(bytes, row.planet); put_u64(bytes, row.source); put_u8(bytes, row.kind);
    }
    // WGEP-10: a sparse tail; a campaign with no withdrawn source keeps its bytes.
    if (!state.withdrawn.empty()) {
        put_u32(bytes, static_cast<std::uint32_t>(state.withdrawn.size()));
        for (const auto& row : state.withdrawn) { put_u64(bytes, row.planet); put_u64(bytes, row.source); }
    }
}
std::optional<IncomeSetup> decode_income(std::span<const std::uint8_t> bytes, const OfferPool* const pool) {
    Reader in(bytes); IncomeSetup result; std::uint32_t n{};
    std::uint8_t version{};
    if (!in.read_u8(version) || version != (pool ? income_pooled_version : income_encoding_version)) return std::nullopt;
    if (!count(in, n, 15)) return std::nullopt;
    for (std::uint32_t i = 0; i < n; ++i) {
        EconomicType type; bool has{};
        std::uint8_t shape{};
        if (!in.read_u64(type.type) || !in.read_u8(shape) || shape > 2) return std::nullopt;
        if (shape) {
            type.mining.emplace();
            if (!fixed(in, type.mining->percentage) || !fixed(in, type.mining->absolute) || !fixed(in, type.mining->colony_multiplier)) return std::nullopt;
        }
        if (shape == 2) {
            std::uint32_t more{};
            if (!in.read_u32(type.mining_ability) || !count(in, more, 28)) return std::nullopt;
            for (std::uint32_t k = 0; k < more; ++k) {
                EconomicMining row;
                if (!in.read_u32(row.ability) || !fixed(in, row.profile.percentage) || !fixed(in, row.profile.absolute)
                    || !fixed(in, row.profile.colony_multiplier)) return std::nullopt;
                type.more_mining.push_back(row);
            }
        }
        if (!flag(in, has)) return std::nullopt;
        if (has) {
            type.gambling.emplace();
            if (!fixed(in, type.gambling->chance) || !fixed(in, type.gambling->minimum) || !fixed(in, type.gambling->maximum)
                || !in.read_u32(type.gambling->interval_frames)) return std::nullopt;
        }
        std::uint32_t reductions{};
        if (!count(in, reductions, 23)) return std::nullopt;
        for (std::uint32_t j = 0; j < reductions; ++j) {
            EconomicReduction row;
            if (!in.read_u64(row.type) || !in.read_u32(row.category) || !fixed(in, row.reduction)
                || !flag(in, row.price) || !flag(in, row.galaxy_wide)) return std::nullopt;
            bool qualified{};
            if (!flag(in, qualified)) return std::nullopt;
            if (qualified) {
                row.source_owner.emplace();
                if (!in.read_u32(*row.source_owner)) return std::nullopt;
            }
            type.reductions.push_back(row);
        }
        if (!flag(in, has)) return std::nullopt;
        if (has) {
            type.credit_halt.emplace();
            if (!fixed(in, type.credit_halt->seconds)) return std::nullopt;
        }
        if (!flag(in, has)) return std::nullopt;
        if (has) {
            type.technology_price_reduction.emplace();
            if (!fixed(in, *type.technology_price_reduction)) return std::nullopt;
        }
        result.types.push_back(std::move(type));
    }
    if (!count(in, n, 11)) return std::nullopt;
    for (std::uint32_t i = 0; i < n; ++i) {
        EconomicPlanet row;
        if (!in.read_u64(row.planet) || !flag(in, row.mining_colony) || !flag(in, row.destroyed) || !flag(in, row.intimidation)) return std::nullopt;
        result.planets.push_back(row);
    }
    if (!count(in, n, 30)) return std::nullopt;
    for (std::uint32_t i = 0; i < n; ++i) {
        EconomicSource row;
        if (!in.read_u64(row.id) || !in.read_u64(row.type) || !in.read_u64(row.planet) || !in.read_u32(row.owner)
            || !flag(in, row.planet_source) || !flag(in, row.enabled)) return std::nullopt;
        result.sources.push_back(row);
    }
    if (pool) {
        const auto* table = in.read_u32(n) ? pool->income_table(n) : nullptr;
        if (!table || in.remaining()) return std::nullopt;
        result.offers = *table; // the setup, the live state and the owner share the pool's rows
        return result;
    }
    if (!count(in, n, 32)) return std::nullopt;
    for (std::uint32_t i = 0; i < n; ++i) {
        IncomeSetup::OfferBasis row;
        if (!in.read_u64(row.planet) || !in.read_u64(row.type) || !fixed(in, row.price) || !fixed(in, row.seconds)) return std::nullopt;
        result.offers.push_back(row);
    }
    if (in.remaining()) return std::nullopt;
    return result;
}
} // namespace eawr::sim::galactic::detail
