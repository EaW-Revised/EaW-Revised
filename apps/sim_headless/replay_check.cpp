#include "replay_check.hpp"

#include "eawr/core/json_text.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string_view>
#include <vector>

namespace sim_headless::cli {
namespace {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using eawr::core::json_quote;
using eawr::sim::EntityId;

constexpr std::size_t max_listed = 60;

// Collects "field: live != replay" lines of one object.
class Fields {
public:
    template <class T> void number(const std::string_view name, const T& live, const T& replay) {
        if (live == replay) return;
        std::ostringstream line;
        line << name << ": " << +live << " != " << +replay;
        lines_.push_back(line.str());
    }
    void fixed(const std::string_view name, const math::Fixed live, const math::Fixed replay) {
        number(name, live.raw(), replay.raw());
    }
    void point(const std::string& name, const math::Vec3& live, const math::Vec3& replay) {
        fixed(name + ".x", live.x, replay.x);
        fixed(name + ".y", live.y, replay.y);
        fixed(name + ".z", live.z, replay.z);
    }
    void changed(const std::string_view name, const bool differs) {
        if (differs) lines_.emplace_back(name);
    }
    [[nodiscard]] const std::vector<std::string>& lines() const noexcept { return lines_; }

private:
    std::vector<std::string> lines_;
};

void compare_abilities(Fields& out, const tactical::AbilityState& live, const tactical::AbilityState& replay,
    const tactical::UnitAbilityProfile* profile) {
    for (std::size_t index = 0; index < std::min(live.slots.size(), replay.slots.size()); ++index) {
        const auto& a = live.slots[index];
        const auto& b = replay.slots[index];
        if (a == b) continue;
        const auto name = "ability." + (profile != nullptr && index < profile->abilities.size()
            ? std::string(tactical::to_string(profile->abilities[index].kind)) : std::to_string(index));
        out.number(name + ".active", a.active, b.active);
        out.number(name + ".autofire", a.autofire, b.autofire);
        out.number(name + ".started_tick", a.started_tick, b.started_tick);
        out.number(name + ".expires_tick", a.expires_tick, b.expires_tick);
        out.number(name + ".ready_tick", a.ready_tick, b.ready_tick);
        out.number(name + ".target", a.target, b.target);
        out.changed(name, true);
    }
    out.changed("ability.special", !(live.special == replay.special));
    out.number("ability.stealth_on", live.stealth_on, replay.stealth_on);
    out.number("ability.replan_due", live.replan_due, replay.replan_due);
    out.number("ability.self_destruct_script", live.self_destruct_script.has_value(), replay.self_destruct_script.has_value());
    out.number("ability.mc30_script", live.mc30_script.has_value(), replay.mc30_script.has_value());
    out.changed("abilities", true);
}

std::vector<std::string> compare_unit(const tactical::TacticalSession& live, const tactical::TacticalSession& replay, const EntityId id) {
    Fields out;
    const auto a = live.unit_state(id);
    const auto b = replay.unit_state(id);
    if (!a || !b) {
        out.number("exists", a.has_value(), b.has_value());
        return out.lines();
    }
    if (!(*a == *b)) {
        out.point("position", a->position, b->position);
        out.number("owner", a->owner, b->owner);
        out.number("order.kind", static_cast<int>(a->order.kind), static_cast<int>(b->order.kind));
        out.number("order.target", a->order.target, b->order.target);
        out.changed("unit", true);
    }
    if (const auto x = live.durability_state(id), y = replay.durability_state(id); x != y) {
        if (x && y) {
            out.fixed("hull", x->hull, y->hull);
            out.fixed("shields", x->shields, y->shields);
            out.fixed("energy", x->energy, y->energy);
            out.fixed("window_damage", x->window_damage, y->window_damage);
            out.fixed("damage_rate", x->damage_rate, y->damage_rate);
        }
        out.changed("durability", true);
    }
    if (const auto x = live.combat_state(id), y = replay.combat_state(id); x != y) {
        if (x && y) {
            out.number("combat.attack_target", x->attack_target, y->attack_target);
            out.number("combat.attack_hardpoint", x->attack_hardpoint, y->attack_hardpoint);
            out.number("combat.next_scan_frame", x->next_scan_frame, y->next_scan_frame);
            out.number("combat.handed_target", x->handed_target, y->handed_target);
            out.number("combat.formationless", x->formationless, y->formationless);
            out.changed("combat.weapons", x->weapons != y->weapons);
        }
        out.changed("combat", true);
    }
    if (const auto x = live.motion_state(id), y = replay.motion_state(id); x != y) {
        if (x && y) {
            out.number("motion.kind", static_cast<int>(x->kind), static_cast<int>(y->kind));
            out.number("motion.start_tick", x->start_tick, y->start_tick);
            out.point("motion.target", x->target, y->target);
            out.changed("motion.nodes", x->nodes != y->nodes);
        }
        out.changed("motion", true);
    }
    if (const auto x = live.ability_state(id), y = replay.ability_state(id); x != y) {
        if (x && y) compare_abilities(out, *x, *y, live.abilities().find(a->type_id));
        else out.changed("abilities", true);
    }
    if (const auto x = live.craft_state(id), y = replay.craft_state(id); x != y) {
        if (x && y) out.number("craft.chase", x->chase, y->chase);
        out.changed("craft", true);
    }
    if (const auto x = live.squadron_state(id), y = replay.squadron_state(id); x != y) {
        if (x && y) {
            out.number("squadron.mode", static_cast<int>(x->mode), static_cast<int>(y->mode));
            out.number("squadron.target", x->target, y->target);
            out.number("squadron.escorted", x->escorted, y->escorted);
        }
        out.changed("squadron", true);
    }
    return out.lines();
}

// The block tags of the canonical state are four capitals; the last one before the first differing byte names its block.
std::string canonical_block(const std::vector<std::uint8_t>& bytes, const std::size_t offset) {
    const auto capital = [](const std::uint8_t value) { return value >= 'A' && value <= 'Z'; };
    for (std::size_t at = std::min(offset, bytes.size()); at >= 4; --at) {
        if (capital(bytes[at - 4]) && capital(bytes[at - 3]) && capital(bytes[at - 2]) && capital(bytes[at - 1]))
            return std::string(bytes.begin() + static_cast<std::ptrdiff_t>(at) - 4, bytes.begin() + static_cast<std::ptrdiff_t>(at));
    }
    return "header";
}

void write_strings(std::ostringstream& out, const std::vector<std::string>& values) {
    out << '[';
    for (std::size_t index = 0; index < values.size(); ++index) out << (index ? "," : "") << json_quote(values[index]);
    out << ']';
}

} // namespace

eawr::core::Result<ReplayCheckResult> check_replay(const ReplayCheckInput& input) {
    using Result = eawr::core::Result<ReplayCheckResult>;
    const auto ticks = input.live_hashes.size();
    std::uint64_t first = 0;
    {
        auto replay = input.sessions.replay();
        if (!replay) return Result::failure(replay.error());
        for (std::size_t index = 0; index < ticks && first == 0; ++index) {
            auto tick = replay.value().step(input.executor);
            if (!tick) return Result::failure(tick.error());
            if (tick.value().state_sha256 != input.live_hashes[index]) first = index + 1;
        }
    }
    std::ostringstream out;
    out << "{\"ticks\":" << ticks << ",\"commands\":" << input.recording.commands.size() << ",\"object_turns\":"
        << input.recording.object_turns.size() << ",\"searched_ticks\":" << input.recording.searched_ticks.size()
        << ",\"live_sha256\":" << json_quote(ticks == 0 ? std::string() : input.live_hashes.back()) << ",\"equal\":" << (first == 0 ? "true" : "false");
    if (first == 0) {
        out << "}\n";
        return Result::success({true, out.str()});
    }

    auto replay = input.sessions.replay();
    if (!replay) return Result::failure(replay.error());
    auto live = input.sessions.live();
    if (!live) return Result::failure(live.error());
    std::uint64_t repeat = 0;
    const eawr::sim::InlineExecutor serial; // the repeat runs on one worker: a worker-count fault shows here too
    for (std::uint64_t tick = 1; tick <= first; ++tick) {
        auto played = replay.value().step(input.executor);
        if (!played) return Result::failure(played.error());
        auto stepped = live.value().step(serial);
        if (!stepped) return Result::failure(stepped.error());
        if (repeat == 0 && stepped.value().world.state_sha256 != input.live_hashes[tick - 1]) repeat = tick;
    }
    const auto& world = live.value().world();
    const auto& played = replay.value();
    const auto a = world.canonical_state_bytes();
    const auto b = played.canonical_state_bytes();
    const auto mismatch = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    const auto offset = static_cast<std::size_t>(mismatch.first - a.begin());
    out << ",\"first_tick\":" << first << ",\"live_repeats\":" << (repeat == 0 ? "true" : "false") << ",\"live_repeat_first_tick\":" << repeat
        << ",\"canonical\":{\"live_bytes\":" << a.size() << ",\"replay_bytes\":" << b.size() << ",\"offset\":" << offset
        << ",\"block\":" << json_quote(canonical_block(a, offset)) << '}';

    std::vector<std::string> session;
    if (world.rng_state() != played.rng_state()) session.emplace_back("rng_state");
    if (world.next_entity_id() != played.next_entity_id()) session.emplace_back("next_entity_id");
    if (!std::ranges::equal(world.ledgers(), played.ledgers())) session.emplace_back("ledgers");
    if (!std::ranges::equal(world.projectiles(), played.projectiles())) session.emplace_back("projectiles");
    if (!std::ranges::equal(world.squadrons(), played.squadrons())) session.emplace_back("squadrons");
    if (world.arrivals() != played.arrivals()) session.emplace_back("arrivals");
    if (world.pads() != played.pads()) session.emplace_back("pads");
    if (world.construction() != played.construction()) session.emplace_back("construction");
    out << ",\"session\":";
    write_strings(out, session);

    std::map<EntityId, tactical::UnitIdentity> identities;
    for (const auto& unit : world.unit_identities()) identities.emplace(unit.entity_id, unit);
    for (const auto& unit : played.unit_identities()) identities.emplace(unit.entity_id, unit);
    const auto name_of = [&](const tactical::TypeId type) {
        const auto name = input.type_names.find(type);
        return name == input.type_names.end() ? std::to_string(type) : name->second;
    };
    const auto unit_name = [&](const EntityId id) {
        const auto unit = identities.find(id);
        return unit == identities.end() ? std::string() : name_of(unit->second.type_id);
    };
    std::size_t differing = 0;
    out << ",\"units\":[";
    for (const auto& [id, unit] : identities) {
        const auto lines = compare_unit(world, played, id);
        if (lines.empty() || ++differing > max_listed) continue;
        out << (differing > 1 ? "," : "") << "\n{\"id\":" << id << ",\"type\":" << json_quote(unit_name(id)) << ",\"owner\":"
            << unit.owner << ",\"fields\":";
        write_strings(out, lines);
        out << '}';
    }
    out << "],\"differing_units\":" << differing;

    // What the recording holds for the differing tick and the two before it (input keyed t runs in the step that completes t + 1).
    const auto from = first > 3 ? first - 3 : 0;
    std::size_t listed = 0;
    out << ",\"commands_near\":[";
    for (const auto& command : input.recording.commands) {
        if (command.key.tick < from || command.key.tick >= first || ++listed > max_listed) continue;
        out << (listed > 1 ? "," : "") << "\n{\"tick\":" << command.key.tick << ",\"player\":" << command.key.player_id << ",\"sequence\":"
            << command.key.sequence << ",\"opcode\":" << +tactical::command_body_opcode(command) << ",\"units\":[";
        for (std::size_t index = 0; index < command.units.size(); ++index) out << (index ? "," : "") << command.units[index];
        out << "]}";
    }
    listed = 0;
    out << "],\"object_turns_near\":[";
    for (const auto& record : input.recording.object_turns) {
        if (record.tick < from || record.tick >= first || ++listed > max_listed) continue;
        out << (listed > 1 ? "," : "") << "\n{\"tick\":" << record.tick << ",\"unit\":" << record.use.unit << ",\"type\":"
            << json_quote(unit_name(record.use.unit)) << ",\"ability\":" << json_quote(tactical::to_string(record.use.ability))
            << ",\"action\":" << static_cast<int>(record.use.action) << ",\"target\":" << record.use.target << '}';
    }
    // The types whose built-in script decisions differ between the two sessions.
    listed = 0;
    out << "],\"script_decision_types\":[";
    for (const auto& profile : played.abilities().profiles) {
        const auto* bound = world.abilities().find(profile.type_id);
        if (bound == nullptr || (bound->defend_script == profile.defend_script && bound->self_destruct_script == profile.self_destruct_script
            && bound->mc30_script == profile.mc30_script)) continue;
        out << (listed++ ? "," : "") << json_quote(name_of(profile.type_id));
    }
    out << "]}\n";
    return Result::success({false, out.str()});
}

} // namespace sim_headless::cli
