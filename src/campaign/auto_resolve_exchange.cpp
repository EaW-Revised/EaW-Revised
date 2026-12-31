#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "auto_resolve_settings.inl"

#include "eawr/sim/tactical/combat_modifiers.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <map>
#include <limits>
#include <tuple>
#include <utility>

namespace eawr::campaign {
namespace {
using Q = sim::math::Fixed;
constexpr Q one = auto_resolve_one, zero{}, quantum = Q::from_raw(1);
struct Rescale {};
Q addq(Q a, Q b) {
    Q v;
    if (!sim::math::try_add(a, b, v)) throw Rescale{};
    return v;
}
Q mul(Q a, Q b) {
    Q v;
    if (!sim::math::try_multiply(a, b, v)) throw Rescale{};
    return v;
}
Q ratio(Q a, Q b) {
    if (b <= zero) return zero;
    Q v;
    if (!sim::math::try_divide(a, b, v)) throw Rescale{};
    return v;
}
// Convert a partial hull debit to strength, or vice versa. Dividing first
// rounds a fraction on every hit and magnifies the error by the full rank.
// Prefer rounding in the destination units. Fall back to the bounded share
// form only when the dimensional product exceeds the Q24 range.
Q convert(Q amount, Q from, Q to) {
    if (amount == zero || to == zero) return zero;
    if (amount == from) return to;
    Q product;
    if (sim::math::try_multiply(amount, to, product) && product > zero)
        return ratio(product, from);
    return mul(to, ratio(amount, from));
}
Q less(Q a, Q b) { return a > b ? Q::from_raw(a.raw() - b.raw()) : zero; }
Q number(std::uint32_t n) { return Q::from_raw(static_cast<std::int64_t>(n) * Q::scale); }
Q scaled(Q v, unsigned shift) { return Q::from_raw(std::max(v.raw(), std::int64_t{}) >> shift); }
Q root(Q v) {
    Q r;
    if (!sim::math::try_sqrt(v, r)) throw Rescale{};
    return r;
}
Q cell(const std::vector<std::vector<Q>>& table, std::uint32_t row, std::uint32_t col, Q fallback) {
    return row < table.size() && col < table[row].size() ? std::max(zero, table[row][col]) : fallback;
}

// Group batteries share a target solution. Keep shield pressure and its corresponding
// hull damage together so that the fraction of a volley left after collapse carries over.
struct Shot {
    Q shield{}, normal{}, bypass{}, pulse{};
    void accumulate(const Shot& s, Q factor) {
        shield = addq(shield, mul(s.shield, factor));
        normal = addq(normal, mul(s.normal, factor));
        bypass = addq(bypass, mul(s.bypass, factor));
        pulse = addq(pulse, mul(s.pulse, factor));
    }
};
struct Unit {
    const ExchangeEntry* entry{};
    const AutoResolveProfile* profile{};
    Q maximum{}, hull{}, shield{}, shield_max{}, attack{}, rank{}, value{};
    Q taken{one};
    Q recharge{}, balance{}, distance{};
    Q combined{}, air{}, air_start{}, air_dead{};
    std::size_t bay{};
    bool deployed{}, crippled{}, craft{};
    bool launched{}, struck{};
    Q start_hull{}, direct{}, paid{}, prior_hull{}, prior_balance{};
    bool ranked() const { return !craft && !profile->transport && !profile->station && !profile->immune; }
    bool hero() const { return profile->hero || entry->unit.named_hero; }
    bool active() const { return deployed && hull > zero && !profile->transport; }
    Q fraction() const { return ratio(hull, maximum); }
    // A company's members die one by one, and those still alive fire at full rate.
    Q living() const {
        const auto members = std::min<std::uint64_t>(std::uint64_t{profile->members} * (craft ? 1 : entry->count),
            std::numeric_limits<std::uint32_t>::max());
        if (members <= 1) return one;
        const auto all = number(static_cast<std::uint32_t>(members));
        const auto alive = std::max<std::int64_t>(1, mul(fraction(), all).ceil_to_integer());
        return std::min(one, ratio(number(static_cast<std::uint32_t>(alive)), all));
    }
};
struct Bay {
    std::size_t owner{};
    const AutoResolveCraft* craft{};
    std::uint32_t reserve{}, full{};
    Q next{}, rank{};
};
struct Group {
    const AutoResolveProfile* profile{};
    std::vector<std::size_t> members;
    std::uint32_t active{};
    Q power{}, durability{}, weight{};

    std::size_t front{};
    Q rate{};
};
struct Volley {
    const AutoResolveProfile* profile{};
    const AutoResolveWeapon* weapon{};
    Q power{};
};
struct Force {
    std::vector<Volley> volleys;
    std::vector<Unit> units;
    std::vector<Bay> bays;
    std::size_t roster{};
    std::vector<Group> groups;
    std::vector<std::size_t> order;
    std::vector<std::size_t> queue; // land: the companies still in orbit, in the order they come down
    std::size_t ashore{};           // how many of them have landed
    Q start{}, remaining{}, range{}, speed{}, fire{one}, bomber_attack{};
    bool leaving{}, super{}, counter{}, screened{};
    std::int64_t countdown{};

};

Group& group(Force& f, const AutoResolveProfile& p) {
    for (auto& g : f.groups) if (g.profile == &p) return g;
    f.groups.emplace_back();
    f.groups.back().profile = &p;
    return f.groups.back();
}

struct Exchange {
    const ExchangeBattle& battle;
    const AutoResolveProfiles& profiles;
    const AutoResolveTuning& t;
    unsigned shift;
    std::array<Force, 2> forces{};
    ExchangeOutcome result{};

    Q opening{}, closing{};
    using Trace = void(*)(std::uint32_t, std::size_t, std::size_t, std::size_t, Q, Q, Q, Q);
    Trace trace{};
    std::uint32_t trace_tick{};
    std::size_t trace_side{};
    enum class Fault { none, discard, overkill, old_conversion, overshoot, drop_unused, rounding,
        skip_own, strongest_first, single_hits };
    Fault fault{};
    bool previous_rule{}; // Round 4 comparison in the sweep only.
    std::uint32_t elapsed{};
    // Snapshot deltas translate handed-down hull into the payer's units.
    // Gross fire counts the same power again at each new target. Keep the
    // carry until re-aims cancel, then narrow only the net loss to Q24.
    struct Gross {
        std::uint64_t high{}, low{};
        void add(Q amount) {
            const auto prior = low;
            low += static_cast<std::uint64_t>(amount.raw());
            high += low < prior;
        }
        Q minus(Gross other) const {
            if (std::tie(high, low) < std::tie(other.high, other.low)) return zero;
            const auto diff = low - other.low;
            if (high - other.high != static_cast<std::uint64_t>(low < other.low) ||
                diff > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) throw Rescale{};
            return Q::from_raw(static_cast<std::int64_t>(diff));
        }
    };
    Q redirected_in{};
    // Stands in for a land unit without a usable profile. A transport neither fires nor is shot at.
    const AutoResolveProfile& profile_of(const ExchangeEntry& entry) const {
        static const AutoResolveProfile absent = [] { AutoResolveProfile p; p.transport = true; return p; }();
        if (battle.land && entry.idle) return absent;
        if (entry.profile >= profiles.types.size()) throw ExchangeOutcome::Error::invalid_profile;
        return profiles.types[entry.profile];
    }
    // Losses come from the weakest first, heroes last.
    static bool sooner(const Force& f, std::size_t i, std::size_t j) {
        const auto& a = f.units[i];
        const auto& b = f.units[j];
        return std::tuple(a.hero(), a.combined, i) < std::tuple(b.hero(), b.combined, j);
    }
    void gather(std::size_t side, AutoResolveDifficulty::Side difficulty) {
        const auto& input = battle.sides[side];
        auto& f = forces[side];
        for (const auto& entry : input.roster) {
            Unit u;
            u.entry = &entry;
            u.profile = &profile_of(entry);
            f.units.push_back(u);
        }
        std::sort(f.units.begin(), f.units.end(), [](const Unit& a, const Unit& b) {
            return a.entry->unit.id < b.entry->unit.id;
        });
        auto faction = input.faction;
        if (!faction) for (const auto& [player, id] : profiles.player_factions)
            if (player == input.owner) faction = id;
        std::vector<std::pair<const ExchangeEntry*, const AutoResolveBonus*>> bonuses;
        for (const auto& army : battle.sides) for (const auto& entry : army.roster) {
            // Tactical sources are independent of the legacy strength bonus flag.
            const auto* source = &profile_of(entry);
            const auto& type = entry.unit.bonus_type;
            // A company's land profile already holds what its members give.
            if (!battle.land && !type.empty() && !core::iequals(type, source->type)) {
                const auto it = std::find_if(profiles.types.begin(), profiles.types.end(),
                    [&](const auto& candidate) { return core::iequals(candidate.type, type); });
                if (it == profiles.types.end()) throw ExchangeOutcome::Error::invalid_profile;
                source = &*it;
            }
            for (const auto& b : source->bonuses) {
                bool enabled = b.enabled;
                for (const auto& [player, state] : b.player_overrides) if (player == army.owner) enabled = state;
                if (enabled && (b.faction ? b.faction == faction : &army == &input)) bonuses.emplace_back(&entry, &b);
            }
        }
        f.roster = f.units.size();
        for (std::size_t i = 0; i < f.roster; ++i) {
            const auto* p = f.units[i].profile;
            const auto* entry = f.units[i].entry;
            if (p->transport) continue;
            const auto& complement = input.tech
                ? p->tier_craft[std::min<std::size_t>(*input.tech, p->tier_craft.size() - 1)] : p->craft;
            for (const auto& c : complement) {
                if (c.type >= profiles.types.size()) throw ExchangeOutcome::Error::invalid_profile;
                const auto& craft = profiles.types[c.type];
                if (craft.speed <= zero || !c.starting) continue;
                // FL-02: the largest count means unlimited. On land that would outweigh every army, and its building seldom
                // lasts that long. A reserve the data limits stays as it is.
                constexpr auto unlimited = std::numeric_limits<std::uint32_t>::max();
                const auto reserve = !battle.land || c.reserve != unlimited ? c.reserve : static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(unlimited, std::uint64_t{c.starting} * battle.land_rules.reserve_waves));
                f.bays.push_back({i, &c, reserve, reserve, {}, {}});
                Unit slot;
                slot.craft = true;
                slot.entry = entry;
                slot.profile = &craft;
                slot.bay = f.bays.size() - 1;
                f.units.insert(f.units.end(), c.starting, slot);
            }
        }
        // What the side's bonuses give one unit. `p` is one of profiles.types; `own` is its entry, null for what an entry sent.
        const auto bonus_of = [&](const AutoResolveProfile& p, const ExchangeEntry* own) {
            std::map<std::uint32_t, sim::tactical::CombatBonuses> stacks;
            const auto recipient = static_cast<std::uint32_t>(&p - profiles.types.data());
            for (const auto& [source, b] : bonuses) {
                if ((!b->self && own && source == own)
                    || (!b->player_wide && !std::binary_search(b->recipients.begin(), b->recipients.end(), recipient))) continue;
                auto contribution = b->percentages;
                // Even all 2^32 distinct categories at the tactical bound fit signed Q24.
                for (auto& value : contribution) value = sim::tactical::bounded_command_bonus(value);
                if (p.shields <= zero) contribution[3] = {};
                sim::tactical::accumulate_combat_bonus(stacks[b->stacking_category], contribution);
            }
            std::vector<sim::tactical::CombatBonuses> categories;
            for (const auto& row : stacks) categories.push_back(row.second);
            return sim::tactical::sum_combat_bonus_categories(categories);
        };
        if (battle.land && input.bomber) {
            if (*input.bomber >= profiles.types.size()) throw ExchangeOutcome::Error::invalid_profile;
            const auto& p = profiles.types[*input.bomber];
            f.bomber_attack = mul(mul(std::max(p.attack, zero), addq(one, bonus_of(p, nullptr)[1])), std::max(zero, difficulty.damage));
        }
        for (std::size_t i = 0; i < f.units.size(); ++i) {
            auto& u = f.units[i];
            const auto& p = *u.profile;
            if (battle.land && u.entry->idle) { // its profile is no row of the table, so no bonus can name it
                u.maximum = u.hull = quantum;
                f.counter |= u.entry->unit.contains_superweapon_killer;
                continue;
            }
            result.used_fallback |= p.fallback;
            const auto bonus = bonus_of(p, u.craft ? nullptr : u.entry);
            const Q health = mul(std::max(p.durability, zero), addq(one, bonus[0]));
            const Q capacity = mul(std::max(p.durability, zero), addq(one, bonus[3]));
            u.taken = Q::from_raw(one.raw() - std::max(bonus[4], Q::from_raw(-4 * Q::scale)).raw());
            u.attack = mul(std::max(p.attack, zero), addq(one, bonus[1]));
            u.recharge = scaled(p.recharge, shift);
            u.attack = mul(u.attack, std::max(zero, difficulty.damage));
            u.maximum = u.hull = std::max(quantum, mul(mul(scaled(p.hull, shift), health), std::max(zero, difficulty.health)));
            u.shield_max = u.shield = mul(mul(scaled(p.shields, shift), capacity), std::max(zero, difficulty.shield));
            u.value = scaled(p.build_cost > zero ? p.build_cost : p.combat_power, shift);
            if (battle.land && !u.craft && u.entry->count > 1) {
                const auto count = number(u.entry->count);
                for (auto* value : {&u.maximum, &u.hull, &u.shield_max, &u.shield, &u.recharge, &u.attack, &u.value})
                    *value = mul(*value, count);
            }
            f.counter |= p.counters_superweapon || u.entry->unit.contains_superweapon_killer;
            if (p.transport) continue;
            u.deployed = !u.craft && (!u.entry->waiting || !u.ranked());
            f.super |= p.superweapon;
            if (battle.land || u.deployed || u.craft) {
                f.range = std::max(f.range, p.range);
                for (const auto& w : p.weapons) f.range = std::max(f.range, w.range);
            }
            if (!u.craft) f.speed = std::max(f.speed, p.speed);
            group(f, p).members.push_back(i);
        }
        f.countdown = input.countdown.ceil_to_integer();
    }

    Shot battery(const AutoResolveProfile& p, const AutoResolveProfile& target, const AutoResolveWeapon* only = nullptr) const {
        Shot s;
        for (const auto& w : p.weapons) {
            if ((only && only != &w) || !auto_resolve_matches(w, target.category, target.role_mask)) continue;
            const Q hit = target.category < w.hit_share.size() ? std::max(zero, w.hit_share[target.category]) : one;
            const auto repeat = auto_resolve_repeat(p, w, target);
            const Q d = mul(mul(scaled(w.dps, shift), hit), repeat);
            const Q h = mul(d, cell(profiles.armour, w.damage_type, target.armour_type, t.default_cell));
            const Q sh = mul(d, cell(profiles.shields, w.damage_type, target.shield_type, t.default_cell));
            if (w.shield_only) s.pulse = addq(s.pulse, sh);
            else if (w.ignores_shields) s.bypass = addq(s.bypass, h);
            else {
                s.normal = addq(s.normal, h);
                s.shield = addq(s.shield, sh);
            }
        }
        return s;
    }

    void rank(Force& f, const Force& enemy) {
        for (auto& g : f.groups) {
            Q output{};
            std::uint32_t count{};
            for (const auto& target : enemy.groups) {
                const auto s = battery(*g.profile, *target.profile);
                for (auto i : target.members) {
                    const auto& u = enemy.units[i];
                    // The opposite rank pass may already have emptied launch slots.
                    const Q shield_share = ratio(u.shield_max, addq(u.maximum, u.shield_max));
                    output = addq(output, mul(u.taken, addq(s.bypass, addq(mul(s.normal, less(one, shield_share)),
                        mul(addq(s.pulse, s.shield), shield_share)))));
                    ++count;
                }
            }
            const Q dps = ratio(output, number(count));
            for (auto i : g.members) f.units[i].rank = dps;
        }
        for (std::size_t i = 0; i < f.units.size(); ++i) {
            auto& u = f.units[i];
            if (u.profile->transport) continue;
            // Geometric mean avoids multiplying two large dimensional quantities.
            // Keep a representable hull fraction for non-firing profiles.
            // A one-quantum total rank cannot encode a partly paid hand-down.
            u.rank = std::max(quantum, mul(root(addq(u.maximum, u.shield)), root(std::max(quantum, mul(u.rank, u.attack)))));
            u.combined = u.balance = u.rank;
            if (u.craft) {
                u.hull = u.balance = zero;
                continue;
            }
            if (u.value == zero) u.value = u.rank;
            if (u.ranked()) (battle.land && !u.deployed ? f.queue : f.order).push_back(i);
        }
        for (const auto& u : f.units) if (u.craft) {
            const auto& bay = f.bays[u.bay];
            auto& carrier = f.units[bay.owner];
            carrier.air_start = addq(carrier.air_start, u.rank);
        }
        for (auto& bay : f.bays) {
            auto& carrier = f.units[bay.owner];
            const auto& craft = *std::find_if(f.units.begin(), f.units.end(), [&](const Unit& u) {
                return u.craft && &f.bays[u.bay] == &bay;
            });
            bay.rank = craft.rank;
            carrier.air_start = addq(carrier.air_start, mul(number(bay.reserve), craft.rank));
        }
        for (std::size_t i = 0; i < f.roster; ++i) {
            auto& u = f.units[i];
            u.air = u.air_start;
            u.combined = addq(u.rank, u.air);
            f.start = addq(f.start, u.combined);
        }
        f.remaining = f.start;
        for (auto* list : {&f.order, &f.queue})
            std::sort(list->begin(), list->end(), [&](auto i, auto j) { return sooner(f, i, j); });
    }

    // Companies come down while the ground has room for them. A company larger than the whole landing zone comes alone.
    void land(std::size_t side, std::uint32_t tick, Q used) {
        auto& f = forces[side];
        const auto& input = battle.sides[side];
        auto cap = input.capacity;
        if (!input.landing.empty()) {
            const auto step = battle.land_rules.advance_seconds;
            const auto held = step ? std::min<std::size_t>(input.landing.size(), std::size_t{1} + tick / step) : input.landing.size();
            Q room{};
            for (std::size_t i = 0; i < held; ++i) room = addq(room, std::max(zero, input.landing[i]));
            cap = cap ? std::min(*cap, room) : room;
        }
        for (; f.ashore < f.queue.size(); ++f.ashore) {
            const auto i = f.queue[f.ashore];
            auto& u = f.units[i];
            const auto need = std::max(zero, u.entry->population.value_or(number(t.default_population)));
            if (cap && used > zero && need > less(*cap, used)) break;
            u.deployed = true;
            used = addq(used, need);
            f.order.insert(std::upper_bound(f.order.begin(), f.order.end(), i,
                [&](auto a, auto b) { return sooner(f, a, b); }), i);
        }
    }

    void muster(std::size_t side, std::uint32_t tick) {
        auto& f = forces[side];
        const auto cap = battle.sides[side].capacity;
        auto population = [&](const Unit& u) {
            return std::max(zero, u.entry->population.value_or(number(t.default_population)));
        };
        Q used{};
        for (auto& u : f.units) {
            if (u.active() && !u.craft && (battle.land || !u.crippled)) used = addq(used, population(u));
            if (u.active() && tick && (profiles.recharge_seconds > zero || t.recharge_seconds)) {
                const auto interval = profiles.recharge_seconds > zero ? static_cast<std::uint64_t>(profiles.recharge_seconds.raw())
                    : static_cast<std::uint64_t>(t.recharge_seconds) * Q::scale;
                const auto count = [&](std::uint64_t seconds) { return seconds * Q::scale / interval; };
                const auto pulses = static_cast<std::uint32_t>(std::min<std::uint64_t>(count(tick) - count(tick - t.step_seconds),
                    std::numeric_limits<std::uint32_t>::max()));
                u.shield = addq(u.shield, std::min(less(u.shield_max, u.shield), mul(u.recharge, number(pulses))));
            }
        }
        if (battle.land) land(side, tick, used);
        else for (auto i : f.order) {
            auto& u = f.units[i];
            if (u.deployed || u.hull == zero) continue;
            if (cap && population(u) > less(*cap, used)) continue;
            u.deployed = true;
            used = addq(used, population(u));
        }
        for (auto& u : f.units) if (u.craft) {
            auto& bay = f.bays[u.bay];
            if (u.active()) {
                u.distance = less(u.distance, mul(u.profile->speed, number(t.step_seconds)));
                continue;
            }
            if (!f.units[bay.owner].active()) continue;
            if (u.launched) {
                if (!bay.reserve || number(tick) < bay.next) continue;
                --bay.reserve;
            }
            bay.next = addq(number(tick), std::max(zero, bay.craft->release_seconds));
            u.launched = u.deployed = true;
            u.hull = u.maximum;
            u.balance = u.rank;
            u.shield = u.shield_max;
            u.distance = less(opening, mul(closing, number(tick)));
            ++result.launches[side];
        }
        for (auto& g : f.groups) {
            g.power = zero;
            for (auto i : g.members) {
                const auto& u = f.units[i];
                if (!u.active()) continue;
                g.power = addq(g.power, mul(u.attack, firing(f, u)));
            }
        }
    }

    // A damaged ship loses guns, a company loses members.
    Q firing(const Force& f, const Unit& u) const {
        const bool back = u.crippled || pulled_back(f, u);
        if (battle.land) return back ? std::min(t.minimum_fire, u.living()) : u.living();
        return back ? t.minimum_fire : addq(t.minimum_fire, mul(less(one, t.minimum_fire), u.fraction()));
    }

    // Match hit(): weaker balances, then shared spare hull, then the
    // weakest remaining balance once the whole side reaches the floor.
    bool pulled_back(const Force& f, const Unit& u) const {
        if (previous_rule || !u.ranked() || spare(u) > zero) return false;
        bool before = true;
        for (auto i : f.order) {
            const auto& payer = f.units[i];
            if (&payer == &u) {
                before = false;
                continue;
            }
            if (payer.balance == zero) continue;
            if (weaker(payer, u) || (f.screened && (before || spare(payer) > zero))) return true;
            if (!f.screened) break;
        }
        return false;
    }

    // Freeze simultaneous fire before either side takes casualties.
    void prepare(Force& source, const Force& target, std::uint32_t tick) const {
        source.volleys.clear();
        const auto distance = less(opening, mul(closing, number(tick)));
        const auto step = number(std::min(t.step_seconds, t.seconds - tick));
        const Q fire = mul(step, mul(source.fire, target.leaving ? t.retreat_fire : one));
        for (const auto& g : source.groups) {
            if (!g.power.raw()) continue;
            for (const auto& weapon : g.profile->weapons) {
                Q power{};
                const auto reach = weapon.range > zero ? weapon.range : g.profile->range;
                for (auto i : g.members) {
                    const auto& u = source.units[i];
                    if (!u.active() || (u.craft ? u.distance : distance) > reach) continue;
                    power = addq(power, mul(u.attack, firing(source, u)));
                }
                if (power > zero) source.volleys.push_back({g.profile, &weapon, mul(power, fire)});
            }
        }
    }

    // Each weapon selects the first exposed member it can damage. This also
    // finds the next shield when the stripped hull has a zero modifier.
    Q select(const Volley& v, Group& g, const Force& f, bool& skipped, bool expose) const {
        g.active = 0;
        if (g.profile->immune) return zero;
        const auto shot = battery(*v.profile, *g.profile, v.weapon);
        Q rate{};
        for (auto index : g.members) {
            const auto& u = f.units[index];
            if (!u.active()) continue;
            const auto layer = v.weapon->shield_only ? (u.shield > zero ? shot.pulse : zero) :
                v.weapon->ignores_shields ? shot.bypass : u.shield > zero ? shot.shield : shot.normal;
            if (layer == zero) continue;
            if (previous_rule ? u.struck : !expose && pulled_back(f, u)) {
                skipped = true;
                continue;
            }
            if (!g.active++) {
                g.front = index;
                g.durability = addq(u.hull, u.shield);
                rate = mul(layer, u.taken);
            }
        }
        return rate;
    }

    bool weaker(const Unit& a, const Unit& b) const {
        if (a.hero() != b.hero()) return !a.hero();
        return a.combined < mul(b.combined, less(one, t.equal));
    }

    // Hull is stored in strength units during settlement. Convert back to
    // profile units only for targeting, fire rates and the campaign result.
    void debit(Unit& u, Q& debt, Q limit) {
        const auto amount = std::min(debt, limit);
        if (amount == zero) return;
        debt = less(debt, amount);
        u.balance = less(u.balance, amount);
        u.hull = u.balance == zero ? zero :
            std::clamp(convert(u.balance, u.rank, u.maximum), quantum, u.maximum);
    }

    Q spare(const Unit& u) const {
        return less(u.balance, std::max(quantum, mul(u.rank, t.cripple)));
    }

    void hit(Force& f, Unit& u, Q& debt) {
        if (!u.ranked() || debt < u.balance) {
            debit(u, debt, u.balance);
            return;
        }
        if (fault != Fault::skip_own) debit(u, debt, spare(u));
        u.crippled = true;
        const Q original = debt;
        if (fault == Fault::strongest_first) {
            for (auto it = f.order.rbegin(); it != f.order.rend(); ++it) {
                auto& payer = f.units[*it];
                if (weaker(payer, u)) debit(payer, debt, payer.balance);
            }
        }
        for (auto i : f.order) {
            auto& payer = f.units[i];
            if (payer.balance == zero) continue;
            if (!weaker(payer, u)) break;
            debit(payer, debt, payer.balance);
            if (debt == zero) break;
        }
        result.transferred = addq(result.transferred, less(original, debt));
        // The debt is exact. Partial payment leaves the target alive
        // below its floor with just the strength others could cover.
        if (!f.screened) {
            debit(u, debt, u.balance);
            return;
        }
        // Split the remaining hit proportionally, carrying rounding forward
        // to the last contributor. Only then can peers and heroes be sunk.
        Q pool{};
        for (auto i : f.order) pool = addq(pool, spare(f.units[i]));
        for (auto i : f.order) {
            auto& payer = f.units[i];
            const Q room = spare(payer);
            if (room == zero || debt == zero) continue;
            const auto part = debt >= pool ? room : room == pool ? debt :
                std::min(room, convert(debt, pool, room));
            debit(payer, debt, part);
            if (spare(payer) == zero) payer.crippled = true;
            pool = less(pool, room);
        }
        for (auto i : f.order) {
            if (debt == zero) break;
            auto& payer = f.units[i];
            debit(payer, debt, payer.balance);
            if (u.balance == zero) break;
        }
    }

    // The part left after a lethal hit belongs to the gun. Only the
    // strength actually paid while this target lives is a hand-down.
    Q damage(Force& f, Unit& u, Q amount, bool exposed, Gross& redirected_out) {
        if (amount < u.hull) {
            u.hull = less(u.hull, amount);
            u.balance = std::max(quantum, convert(u.hull, u.maximum, u.rank));
            return zero;
        }
        // Only repeated, fully funded hits leave the same target in the
        // same state. At the floor, eligible payers cover all of each hit.
        // Earlier units can spend their floors in phase c, later ones only
        // their spare. Leave a partly funded last hit to normal settlement.
        std::int64_t hits = 1;
        if (exposed && u.ranked() && spare(u) == zero && fault != Fault::single_hits) {
            Q funds{};
            bool before = true;
            for (auto i : f.order) {
                const auto& payer = f.units[i];
                if (&payer == &u) before = false;
                else if (weaker(payer, u) || (f.screened && before)) funds = addq(funds, payer.balance);
                else if (f.screened) funds = addq(funds, spare(payer));
            }
            hits = std::max(hits, std::min(amount.raw() / u.hull.raw(), funds.raw() / u.balance.raw()));
        }
        // Each product is bounded by the dividend used to choose hits.
        const auto excess = less(amount, Q::from_raw(hits * u.hull.raw()));
        u.struck = true;
        for (auto& payer : f.units) {
            payer.prior_balance = payer.balance;
            payer.prior_hull = payer.hull;
        }
        Q debt = Q::from_raw(hits * u.balance.raw());
        if (fault == Fault::overshoot)
            debt = addq(debt, convert(excess, u.maximum, u.rank));
        hit(f, u, debt);

        // Audit independently of debit. Other hulls can pay only the part
        // of the struck ship's initial balance that it still holds.
        Q others{};
        for (auto& payer : f.units) {
            if (&payer == &u || payer.prior_balance == payer.balance) continue;
            const auto cost = less(payer.prior_balance, payer.balance);
            others = addq(others, cost);
            const auto hull = less(payer.prior_hull, payer.hull);
            const auto allowance = addq(addq(quantum, quantum), convert(quantum, payer.rank, payer.maximum));
            if (less(hull, convert(cost, payer.rank, payer.maximum)) > allowance)
                ++result.ledger_errors;
            payer.paid = addq(payer.paid, hull);
            redirected_in = addq(redirected_in, hull);
        }
        // Reconstruct the mandatory weakest-first prefix from snapshots.
        // Once exhausted, screened ships may also share the rest.
        if (u.ranked()) {
            auto due = Q::from_raw((hits - 1) * u.prior_balance.raw());
            due = addq(due, std::min(u.prior_balance, std::max(quantum, mul(u.rank, t.cripple))));
            for (auto i : f.order) {
                const auto& payer = f.units[i];
                if (due == zero || !weaker(payer, u)) break;
                const auto expected = std::min(due, payer.prior_balance);
                if (less(payer.prior_balance, payer.balance) != expected) ++result.ledger_errors;
                due = less(due, expected);
            }
        }
        if (spare(u) > zero || u.balance > u.prior_balance ||
            others.raw() != (hits - 1) * u.prior_balance.raw() + u.balance.raw()) ++result.ledger_errors;
        redirected_out.add(Q::from_raw((hits - 1) * u.prior_hull.raw() + u.hull.raw()));
        return fault == Fault::overshoot ? zero : excess;
    }

    struct Ledger {
        Gross aimed{}, carried{};
        Q overkill{}, rounding{};
    };

    // Price an aimed fraction in the current receiver's units. Shield and
    // armour modifiers may differ, including on successive ships in a group.
    Q deliver(Force& f, const Group& g, const Volley& v, Q power, Ledger& book, Q& returned, bool exposed) {
        const auto shot = battery(*v.profile, *g.profile, v.weapon);
        auto& u = f.units[g.front];
        const bool shield = !v.weapon->ignores_shields && u.shield > zero;
        Q rate = g.rate;
        Q amount = mul(rate, power);
        // Earlier simultaneous allocations may have killed this member
        // through a hand-down. Return its entire share in that case.
        if (u.active()) {
            if (shield) {
                const auto block = std::min(u.shield, amount);
                u.shield = less(u.shield, block);
                amount = less(amount, block);
            }
            const auto hull_rate = mul(v.weapon->ignores_shields ? shot.bypass : shot.normal, u.taken);
            if (!v.weapon->shield_only && amount > zero && hull_rate > zero) {
                if (rate != hull_rate) {
                    book.carried.add(amount);
                    amount = convert(amount, rate, hull_rate);
                    rate = hull_rate;
                    book.aimed.add(amount);
                }
                u.direct = addq(u.direct, std::min(amount, u.hull));
                amount = damage(f, u, amount, exposed, book.carried);
            }
        }
        if (fault == Fault::discard || amount == zero) return zero;
        if (fault == Fault::old_conversion) {
            const auto& dead = f.units[g.front];
            Q debt = convert(amount, dead.maximum, dead.rank);
            for (auto& other : f.units) if (other.active() && debt > zero) hit(f, other, debt);
            return zero;
        }
        const auto left = std::min(power, convert(amount, rate, one));
        // At most one power quantum at this layer can be unrepresentable.
        if (left == zero && amount <= addq(quantum, mul(quantum, rate))) {
            book.rounding = addq(book.rounding, amount);
            return zero;
        }
        returned = addq(returned, amount);
        return left;
    }

    void aim(const Volley& v, Force& f, Ledger& book) {
        Q power = v.power, returned{};
        bool expose{};
        // Shield, floor, funded batch, partial payment and death, each
        // with a possible exposure scan, plus the final empty scan.
        const auto limit = 10 * f.units.size() + 1;
        for (std::size_t pass = 0; power > zero && pass < limit; ++pass) {
            result.max_aim_passes = std::max<std::uint64_t>(result.max_aim_passes, pass + 1);
            bool skipped{};
            Q total{}, best{};
            Group* focus{};
            for (auto& g : f.groups) {
                const auto rate = select(v, g, f, skipped, expose);
                g.rate = rate;
                g.weight = zero;
                if (rate == zero) continue;
                const auto score = std::max(quantum, ratio(rate, addq(g.durability, rate)));
                g.weight = mul(number(g.active), score);
                total = addq(total, g.weight);
                if (score > best) {
                    focus = &g;
                    best = score;
                }
            }
            if (!focus && skipped) {
                // No exposed target for this weapon. Let it fire on the
                // protected group, then check protection again on surplus.
                if (previous_rule) {
                    for (auto& u : f.units) u.struck = false;
                }
                expose = true;
                continue;
            }
            if (!focus || (returned > zero && fault == Fault::overkill)) {
                if (focus) result.invalid_overkill = true;
                book.overkill = addq(book.overkill, returned);
                return;
            }
            const bool exposed = expose;
            expose = false;
            book.carried.add(returned);
            returned = zero;
            Q unused{}, allocated{};
            for (auto& g : f.groups) if (g.weight > zero) {
                const auto spread = mul(less(one, t.focus), ratio(g.weight, total));
                const auto share = &g == focus ? addq(t.focus, spread) : spread;
                const auto aimed = mul(power, share);
                allocated = addq(allocated, aimed);
                book.aimed.add(mul(aimed, g.rate));
                const auto unspent = deliver(f, g, v, aimed, book, returned, exposed);
                if (trace) trace(trace_tick, trace_side,
                    static_cast<std::size_t>(v.profile - profiles.types.data()),
                    static_cast<std::size_t>(g.profile - profiles.types.data()), aimed, unspent,
                    result.transferred, f.units[g.front].hull);
                if (fault != Fault::drop_unused && fault != Fault::rounding)
                    unused = addq(unused, unspent);
            }
            // Compare shares to the frozen battery, allowing two rounded
            // share products and a final power quantum per target group.
            const auto tolerance = mul(number(static_cast<std::uint32_t>(f.groups.size())),
                addq(quantum, mul(power, addq(quantum, quantum))));
            if (less(power, allocated) > tolerance || less(allocated, power) > tolerance)
                ++result.ledger_errors;
            if (returned == zero) return;
            if (unused == zero) {
                const Q allowance = addq(quantum, quantum);
                if (fault == Fault::rounding) book.rounding = addq(book.rounding, returned);
                if (returned > allowance) ++result.ledger_errors;
                else book.rounding = addq(book.rounding, returned);
                return;
            }
            power = unused;
        }
        ++result.ledger_errors;
        result.invalid_overkill = true;
        book.overkill = addq(book.overkill, returned);
    }

    void settle(std::size_t side, std::uint32_t tick) {
        auto& f = forces[side];
        Ledger book;
        redirected_in = zero;
        Q before{};
        for (auto& u : f.units) {
            before = addq(before, addq(u.hull, u.shield));
            u.struck = false;
            u.start_hull = u.hull;
            u.direct = u.paid = zero;
        }
        trace_tick = tick;
        trace_side = side;
        for (const auto& v : forces[1-side].volleys) aim(v, f, book);
        Q after{};
        f.remaining = zero;
        for (auto& u : f.units) {
            after = addq(after, addq(u.hull, u.shield));
            if (less(u.start_hull, u.hull) > addq(u.direct, u.paid)) ++result.ledger_errors;
            if (!u.craft) {
                u.air = u.air_dead = zero;
                f.remaining = addq(f.remaining, u.balance);
                continue;
            }
            auto& bay = f.bays[u.bay];
            auto& carrier = f.units[bay.owner];
            if (u.deployed && !u.active()) {
                bay.next = std::max(bay.next, addq(number(tick), std::max(zero, bay.craft->release_seconds)));
                u.deployed = false;
                ++result.craft_kills[side];
            }
            const auto live = !u.launched && carrier.hull > zero ? u.rank : u.balance;
            carrier.air = addq(carrier.air, live);
            if (u.launched && !u.active()) carrier.air_dead = addq(carrier.air_dead, u.rank);
            f.remaining = addq(f.remaining, live);
        }
        for (const auto& bay : f.bays) {
            auto& carrier = f.units[bay.owner];
            const auto reserves = mul(bay.rank, number(bay.reserve));
            if (carrier.hull > zero) {
                carrier.air = addq(carrier.air, reserves);
                f.remaining = addq(f.remaining, reserves);
            }
            carrier.air_dead = addq(carrier.air_dead, mul(bay.rank, number(bay.full - bay.reserve)));
        }
        // Per-step conservation against the independent hull/shield snapshot.
        // For hand-downs only, translate the aimed hull into payer hull.
        book.aimed.add(redirected_in);
        const auto aimed = book.aimed.minus(book.carried);
        const auto missing = less(before, after);
        const auto actual = addq(missing, book.overkill);
        const auto tolerance = addq(book.rounding, Q::from_raw(before.raw() / Q::scale + 1));
        if (less(aimed, actual) > tolerance || less(actual, aimed) > tolerance) ++result.ledger_errors;
        result.committed[side] = addq(result.committed[side], aimed);
        result.missing[side] = addq(result.missing[side], missing);
        result.overkill[side] = addq(result.overkill[side], book.overkill);
    }

    bool can_leave(std::size_t side) const {
        if (!battle.sides[side].can_retreat) return false;
        for (const auto& u : forces[side].units)
            if (u.hull > zero && !u.craft && !u.profile->station && u.entry->can_leave) return true;
        return false;
    }

    // WAR-16: the invader's bombers fly one run before the armies meet.
    void bombard(std::size_t side) {
        const auto& bomber = battle.sides[side].bomber;
        if (!bomber || !battle.land_rules.bombing_seconds) return;
        if (*bomber >= profiles.types.size()) throw ExchangeOutcome::Error::invalid_profile;
        const auto& p = profiles.types[*bomber];
        auto& f = forces[side];
        f.volleys.clear();
        const auto power = mul(number(battle.land_rules.bombing_seconds), mul(f.bomber_attack, f.fire));
        for (const auto& weapon : p.weapons) if (power > zero) f.volleys.push_back({&p, &weapon, power});
        settle(1-side, 0);
    }

    std::size_t fight() {
        for (std::size_t i = 0; i < 2 && !battle.land; ++i) if (forces[i].super && !forces[1-i].counter && !forces[1-i].super) {
            forces[1-i].leaving = can_leave(1-i);
            return i;
        }
        for (std::uint32_t tick = 0; tick < t.seconds; tick += std::min(t.step_seconds, t.seconds - tick)) {
            if (forces[0].remaining == zero || forces[1].remaining == zero) break;
            for (std::size_t i = 0; i < 2; ++i) {
                auto& f = forces[i];
                if (f.leaving && !can_leave(i)) f.leaving = false;
                if (f.leaving && f.countdown <= 0) return 1-i;
                if (f.leaving) f.countdown -= t.step_seconds;
                muster(i, tick);
            }
            if (battle.land && !tick) for (std::size_t i = 0; i < 2; ++i) bombard(i);
            elapsed = tick + std::min(t.step_seconds, t.seconds - tick);
            prepare(forces[0], forces[1], tick);
            prepare(forces[1], forces[0], tick);
            settle(0, tick);
            settle(1, tick);
            for (std::size_t i = 0; i < 2; ++i) {
                auto& f = forces[i];
                if (f.remaining > zero && f.remaining < mul(f.start, t.quit) && can_leave(i)
                    && f.remaining < mul(forces[1-i].remaining, less(one, t.equal)) && !forces[1-i].leaving)
                    f.leaving = true;
            }
        }
        if (battle.land && forces[0].remaining > zero && forces[1].remaining > zero) {
            // Out of time with both sides left. Only who stands on the ground can hold it, and a tie leaves it to the defender.
            const auto ashore = [](const Force& f) {
                Q held{};
                for (const auto& u : f.units) if (u.active()) held = addq(held, u.balance);
                return held;
            };
            const auto invader = 1 - battle.defender;
            return ashore(forces[invader]) > ashore(forces[battle.defender]) ? invader : battle.defender;
        }
        if (forces[0].remaining == forces[1].remaining) return battle.defender;
        return forces[0].remaining > forces[1].remaining ? 0 : 1;
    }

    void forecast(std::size_t win, std::size_t count) {
        const auto w = forces[win].start, l = forces[1-win].start, loss = result.value_lost[win];
        if (w == l && forces[0].remaining == forces[1].remaining) result.verdict = ExchangeVerdict::close;
        else if ((w <= mul(l, t.heroic_strength) && loss <= t.heroic_loss) ||
            (w <= mul(l, t.upset_strength) && loss <= t.upset_loss)) result.verdict = ExchangeVerdict::heroic;
        else if (w >= mul(l, t.decisive_strength) && loss <= t.decisive_loss) result.verdict = ExchangeVerdict::decisive;
        // A dead heat decided only by possession has no costly winning edge.
        else if (count >= t.pyrrhic_units && loss > t.pyrrhic_loss &&
            (w != l || loss != result.value_lost[1-win])) result.verdict = ExchangeVerdict::pyrrhic;
        result.even = std::max(result.share[0], result.share[1]) <= std::min(t.even_high, less(one, t.even_low));
    }

    void finish(std::size_t win) {
        auto& round = result.round;
        round.winner = battle.sides[win].owner;
        round.fix_land_structures = battle.land;
        round.superweapon_victory = forces[1-win].super && forces[win].counter;
        const Q total = addq(forces[0].start, forces[1].start);
        std::size_t count{};
        std::vector<AutoResolveAllocation> ordinary;
        std::optional<AutoResolveAllocation> deferred;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& f = forces[i];
            const auto& enemy = forces[1-i];
            const auto& input = battle.sides[i];
            const auto& opponent = battle.sides[1-i];
            // WAR-38/39 cover non-playable factions and WAR-46 losing survivors.
            // Losing interdicted survivors is our rule (DEV-71).
            const bool retreat = i != win && can_leave(i);
            const Unit* strongest{};
            bool survivor{};
            Q catches{};
            std::vector<std::size_t> transports;
            for (std::size_t j = 0; j < f.roster; ++j) {
                const auto& u = f.units[j];
                if (u.entry->local) continue; // the planet's own units cannot hold it for the winner
                // The last survivor follows the same ordering as hand-downs.
                // A hero ranks above ordinary ships even after mutual destruction.
                if (!strongest || std::tuple(u.ranked() && u.hero(), u.combined) >
                        std::tuple(strongest->ranked() && strongest->hero(), strongest->combined)) strongest = &u;
                survivor |= u.hull > zero && !u.profile->transport;
                if (retreat && u.entry->can_leave && !battle.land && u.profile->transport && !u.profile->immune) {
                    transports.push_back(j);
                    if (enemy.speed > u.profile->speed)
                        catches = addq(catches, mul(t.pursuit, less(one, ratio(u.profile->speed, enemy.speed))));
                }
            }
            // WAR-38 gives the available escape slots to named heroes first.
            std::stable_sort(transports.begin(), transports.end(), [&](auto a, auto b) {
                return f.units[a].hero() > f.units[b].hero();
            });
            std::vector<bool> caught(f.roster);
            while (!transports.empty() && catches >= t.catch_threshold) {
                caught[transports.back()] = true;
                transports.pop_back();
                catches = less(catches, t.catch_threshold);
            }
            auto& remaining = round.remaining[i];
            remaining.resize(2 + battle.category_bits.size());
            const auto total_index = battle.land ? 0U : 1U;
            const auto owner = battle.sides[i].owner;
            result.strength[i] = f.start;
            result.share[i] = total > zero ? ratio(f.start, total) : t.empty_share;
            Q value{}, lost{}, sunk{}, damaged{};
            bool escaped = false;
            for (std::size_t j = 0; j < f.roster; ++j) {
                const auto& u = f.units[j];
                const auto& p = *u.profile;
                const auto& unit = u.entry->unit;
                if (!p.transport) ++count;
                AutoResolveAllocation a;
                a.owner = owner;
                a.id = unit.id;
                a.type = unit.type;
                const bool saved = i == win && ((!survivor && &u == strongest) || (battle.land && p.station));
                // Nothing leaves the ground of a lost invasion. The companies that never came down are still in orbit.
                const bool afloat = battle.land && i != battle.defender && !u.deployed;
                const bool dead = !saved && !p.immune && !afloat &&
                    (u.hull == zero || caught[j] || (i != win && (!retreat || !u.entry->can_leave || p.station)));
                const Q hull = saved && u.hull == zero ? std::max(quantum, mul(u.maximum, t.cripple)) : u.hull;
                if (dead) {
                    a.final_blow_player = opponent.owner;
                    a.killer = opponent.first_combatant;
                    if (!a.killer && !opponent.roster.empty()) a.killer = opponent.roster.front().unit.id;
                } else {
                    const auto balance = addq(u.air, saved && u.balance == zero ?
                        std::max(quantum, mul(u.rank, t.cripple)) : u.balance);
                    remaining[total_index] = addq(remaining[total_index], balance);
                    for (std::size_t k = 0; k < battle.category_bits.size(); ++k) {
                        if (p.category != k && !(p.role_mask & battle.category_bits[k])) continue;
                        auto& category = remaining[2 + k];
                        category = addq(category, balance);
                    }
                }
                std::uint32_t levels{};
                Q fraction_lost = dead ? one : zero;
                if (p.station) {
                    const auto& types = u.entry->station_levels;
                    const auto n = static_cast<std::uint32_t>(types.size());
                    levels = dead ? n : battle.land || !n ? 0U : std::min(n - 1,
                        static_cast<std::uint32_t>(mul(number(n), less(one, ratio(hull, u.maximum))).floor_to_integer()));
                    a.base_destroyed = dead;
                    a.base_changed = dead || levels != 0;
                    if (levels < n) a.retained_base_type = types[n-levels-1];
                    if (n) fraction_lost = ratio(number(levels), number(n));
                } else a.killed = dead;
                const bool left = retreat && u.entry->can_leave && !dead && !p.station;
                escaped |= left;
                a.escaped_transport = left && p.transport;
                result.units[i].push_back({a.id, dead ? zero : hull, u.combined, levels, dead, left, dead ? u.maximum : less(u.maximum, hull)});
                value = addq(value, u.value);
                lost = addq(lost, mul(u.value, fraction_lost));
                sunk = addq(sunk, dead ? u.combined : addq(mul(u.rank, fraction_lost), u.air_dead));
                damaged = addq(damaged, dead ? u.combined : less(u.combined, addq(u.balance, u.air)));
                if (!dead) {
                    auto& retained = round.retained_queues[i].emplace_back(unit);
                    if (!a.retained_base_type.empty()) retained.type = a.retained_base_type;
                }
                if (input.computer && (!p.transport || battle.land) && !u.entry->learning_type.empty())
                    round.learning.push_back({owner, a.id, u.entry->learning_type, !dead});
                if (p.transport && !battle.land) round.allocations.push_back(std::move(a));
                else if (i == win && &u == strongest) deferred = std::move(a);
                else ordinary.push_back(std::move(a));
            }
            if (escaped) round.retreating_player = owner;
            result.value_lost[i] = ratio(lost, value);
            result.strength_lost[i] = ratio(sunk, f.start);
            result.hull_lost[i] = ratio(damaged, f.start);
            result.losses[i] = t.casualty_level(result.value_lost[i]);
        }
        for (auto& a : ordinary) round.allocations.push_back(std::move(a));
        if (deferred) round.allocations.push_back(std::move(*deferred));
        forecast(win, count);
    }

    // One draw keyed by stable owner identity, never by the position of a side.
    Q lucky(std::uint64_t owner, Q amplitude) const {
        auto x = battle.campaign_seed + 0x9e3779b97f4a7c15ULL * battle.conflict + owner * 0xd1342543de82ef95ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        x ^= x >> 31;
        const auto sample = Q::from_raw(static_cast<std::int64_t>(x % (2 * Q::scale + 1)));
        return addq(less(one, amplitude), mul(amplitude, sample));
    }

    void setup(const AutoResolveDifficulty& difficulty) {
        result.scale_shift = shift;
        for (std::size_t i = 0; i < 2; ++i)
            gather(i, t.difficulty && difficulty.enabled ? difficulty.sides[i] : AutoResolveDifficulty::Side{});
        opening = std::max(forces[0].range, forces[1].range);
        closing = std::max(forces[0].speed, forces[1].speed);
        rank(forces[0], forces[1]);
        rank(forces[1], forces[0]);
    }

    ExchangeOutcome run(const AutoResolveDifficulty& difficulty) {
        setup(difficulty);
        const std::size_t strong = forces[0].start > forces[1].start ? 0 : 1;
        const auto high = forces[strong].start, low = forces[1-strong].start;
        if (high > low && high >= mul(low, t.dominance)) {
            auto trial = *this;
            trial.forces[strong].fire = t.trial_fire;
            // The loss threshold classifies the reduced-fire trial only.
            // Neither exchange caps damage or exempts a ship from payment.
            trial.forces[strong].screened = true;
            const auto trial_winner = trial.fight();
            result.ledger_errors += trial.result.ledger_errors;
            result.max_aim_passes = trial.result.max_aim_passes;
            result.invalid_overkill |= trial.result.invalid_overkill;
            if (trial_winner == strong) {
                trial.finish(strong);
                const auto& units = trial.result.units[strong];
                bool hero_lost{};
                for (std::size_t i = 0; i < units.size(); ++i)
                    hero_lost |= units[i].destroyed && trial.forces[strong].units[i].hero();
                if (!hero_lost && trial.result.hull_lost[strong] <= t.one_sided_loss) {
                    result.one_sided = true;
                    forces[strong].screened = true;
                }
            }
        } else if (low > zero && t.luck > zero) {
            // Hold the draw fixed across the even band. Express its edge as
            // odds so the fade remains linear in the strength ratio.
            const Q edge = std::min(t.even_high, less(one, t.even_low));
            const Q edge_odds = edge == one ? t.dominance : ratio(edge, less(one, edge));
            const Q odds = ratio(high, low);
            const Q fade = odds <= edge_odds ? one :
                ratio(less(t.dominance, odds), less(t.dominance, edge_odds));
            for (std::size_t i = 0; i < 2; ++i)
                forces[i].fire = lucky(battle.sides[i].owner, mul(t.luck, fade));
        }
        finish(fight());
        return std::move(result);
    }
};
} // namespace

// Internal fault-injection seam. No campaign or tuning input selects a fault.
namespace testing {
ExchangeOutcome exchange_ledger_fault(const ExchangeBattle& battle, const AutoResolveProfiles& profiles,
    const AutoResolveTuning& tuning, unsigned fault) {
    Exchange exchange{battle, profiles, tuning, 0};
    exchange.fault = static_cast<Exchange::Fault>(fault);
    return exchange.run({});
}

// Counterfactual measurements share the actual exchange recurrence, without
// exposing experimental admission rules or trace output to the campaign.
ExchangeOutcome exchange_variant(const ExchangeBattle& battle, const AutoResolveProfiles& profiles,
    const AutoResolveTuning& tuning, std::size_t side, Q fire, bool share, Exchange::Trace trace, bool previous) {
    Exchange exchange{battle, profiles, tuning, 0};
    exchange.previous_rule = previous;
    exchange.setup({});
    exchange.forces[side].screened = share;
    exchange.forces[side].fire = fire;
    exchange.trace = trace;
    exchange.finish(exchange.fight());
    return std::move(exchange.result);
}

ExchangeOutcome measured_exchange(const ExchangeBattle& battle, const AutoResolveProfiles& profiles,
    const AutoResolveDifficulty& difficulty, const AutoResolveTuning& tuning,
    bool previous, std::uint32_t& seconds) {
    // Retry *both* fleets in the same smaller units on checked Q24 overflow.
    // Ratios, time, targeting and ordering never depend on machine word size.
    ExchangeOutcome failure;
    if (!tuning.step_seconds) {
        failure.error = ExchangeOutcome::Error::invalid_step;
        return failure;
    }
    for (unsigned shift = 0; shift < 63; ++shift) {
        try {
            Exchange exchange{battle, profiles, tuning, shift};
            exchange.previous_rule = previous;
            auto outcome = exchange.run(difficulty);
            seconds = exchange.elapsed;
            return outcome;
        } catch (ExchangeOutcome::Error error) {
            failure.error = error;
            return failure;
        } catch (const Rescale&) {}
    }
    failure.error = ExchangeOutcome::Error::overflow;
    return failure;
}
} // namespace testing

ExchangeOutcome auto_resolve_exchange(const ExchangeBattle& battle, const AutoResolveProfiles& profiles,
    const AutoResolveDifficulty& difficulty, const AutoResolveTuning& tuning) {
    std::uint32_t seconds{};
    return testing::measured_exchange(battle, profiles, difficulty, tuning, false, seconds);
}
} // namespace eawr::campaign
