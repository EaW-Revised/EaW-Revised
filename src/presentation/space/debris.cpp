#include "eawr/presentation/space/debris.hpp"
#include "eawr/presentation/space/shield_hits.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace eawr::presentation::space {
namespace {

[[nodiscard]] std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

[[nodiscard]] std::optional<double> number(std::string_view text) {
    text = trim(text);
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.remove_suffix(1);
    const std::string owned(text);
    char* end = nullptr;
    const double value = std::strtod(owned.c_str(), &end);
    if (owned.empty() || end != owned.c_str() + owned.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

[[nodiscard]] double wrap_degrees(const double degrees) {
    const double wrapped = std::fmod(degrees, 360.0);
    return wrapped < 0.0 ? wrapped + 360.0 : wrapped;
}

// SplitMix64: a fixed, portable mix of the event's identity.
[[nodiscard]] std::uint64_t mix(std::uint64_t value) {
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

} // namespace

bool has_debris_behaviour(const std::string_view behaviours) {
    std::string token;
    for (const char character : behaviours) {
        const auto value = static_cast<unsigned char>(character);
        if (character == ',' || std::isspace(value)) {
            if (token == "debris") return true;
            token.clear();
        } else {
            token.push_back(static_cast<char>(std::tolower(value)));
        }
    }
    return token == "debris";
}

std::optional<std::array<double, 3>> land_debris_mount(const bool destroyable, const std::string_view model,
    const std::optional<sim::math::Vec3>& bind, const sim::math::Fixed scale) {
    if (!destroyable || trim(model).empty() || !bind) return {};
    const auto x = sim::math::multiply(bind->x, scale);
    const auto y = sim::math::multiply(bind->y, scale);
    const auto z = sim::math::multiply(bind->z, scale);
    if (!x || !y || !z) return {};
    // PointPlacement's model-to-unit turn. debris_spawn applies the event facing once.
    constexpr double divisor = static_cast<double>(sim::math::Fixed::scale);
    return std::array{-static_cast<double>(y.value().raw()) / divisor,
        static_cast<double>(x.value().raw()) / divisor, static_cast<double>(z.value().raw()) / divisor};
}

std::optional<std::int64_t> debris_seconds(const std::string_view text) {
    const auto value = number(text);
    if (!value || std::abs(*value) > 1.0e9) return std::nullopt;
    return static_cast<std::int64_t>(std::trunc(*value));
}

std::optional<std::array<double, 3>> debris_vector(const std::string_view text) {
    std::array<double, 3> result{};
    std::size_t start = 0;
    for (std::size_t axis = 0; axis < result.size(); ++axis) {
        const std::size_t comma = text.find(',', start);
        if ((axis < 2) == (comma == std::string_view::npos)) return std::nullopt;
        const auto value = number(text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
        if (!value) return std::nullopt;
        result[axis] = *value;
        start = comma + 1;
    }
    return result;
}

std::optional<std::uint64_t> debris_lifetime_frames(const DebrisMotion& motion, const sim::EntityId unit,
                                                   const std::uint32_t hardpoint, const std::uint64_t tick,
                                                   const std::uint32_t frames_per_second) {
    if (motion.max_lifetime_seconds <= 0) return std::nullopt;
    const std::int64_t low = std::min(motion.min_lifetime_seconds, motion.max_lifetime_seconds);
    const std::int64_t high = std::max(motion.min_lifetime_seconds, motion.max_lifetime_seconds);
    const auto span = static_cast<std::uint64_t>(high - low) + 1U;
    const std::uint64_t draw = mix(mix(mix(unit) ^ hardpoint) ^ tick) % span;
    const std::int64_t seconds = low + static_cast<std::int64_t>(draw);
    if (seconds < 1) return std::nullopt;
    return static_cast<std::uint64_t>(seconds) * frames_per_second;
}

DebrisPose debris_spawn(const std::array<double, 3>& ship_position, const double ship_yaw_degrees,
                        const double ship_roll_degrees, const std::array<double, 3>& attachment,
                        const double ship_pitch_degrees) {
    DebrisPose pose;
    pose.position = live_unit_point(attachment, ship_position, ship_yaw_degrees,
                                    ship_roll_degrees, ship_pitch_degrees);
    pose.facing_degrees = {wrap_degrees(ship_roll_degrees), wrap_degrees(ship_pitch_degrees),
                           wrap_degrees(ship_yaw_degrees)};
    return pose;
}

DebrisPose debris_pose(const DebrisPose& spawn, const DebrisMotion& motion, const double frames) {
    DebrisPose pose;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        pose.position[axis] = spawn.position[axis] + motion.movement[axis] * frames;
        pose.facing_degrees[axis] = wrap_degrees(spawn.facing_degrees[axis] + motion.rotation[axis] * frames);
    }
    return pose;
}

std::vector<SelfDestructHardpoint> self_destruct_hardpoints(const sim::tactical::TacticalSnapshot* const before,
                                                            const sim::EntityId unit,
                                                            const std::span<const sim::tactical::Event> events) {
    std::vector<SelfDestructHardpoint> hardpoints;
    if (before == nullptr) return hardpoints;
    const auto instances = before->instances();
    const auto found = std::find_if(instances.begin(), instances.end(),
                                    [unit](const auto& instance) { return instance.entity_id == unit; });
    if (found == instances.end() || !found->durability) return hardpoints;
    const auto& statuses = found->durability->hardpoints;
    for (std::size_t index = 0; index < statuses.size(); ++index) {
        if (statuses[index].max_health.raw() <= 0) continue;
        const bool hit_now = std::any_of(events.begin(), events.end(), [&](const sim::tactical::Event& event) {
            return event.kind == sim::tactical::EventKind::hardpoint_destroyed && event.unit == unit
                && event.hardpoint == index;
        });
        hardpoints.push_back({static_cast<std::uint32_t>(index), statuses[index].health.raw() > 0 && !hit_now});
    }
    return hardpoints;
}

std::optional<live::LiveUnitPose> debris_ship_at(const sim::tactical::TacticalSnapshot* const snapshot,
                                           const sim::EntityId unit, const sim::tactical::PlayerId viewer,
                                           const bool reveal, const std::optional<std::uint32_t> land_slot) {
    if (snapshot == nullptr) return std::nullopt;
    for (const live::LiveUnitPose& pose : live::interpolate_units(*snapshot, *snapshot, 1.0, viewer, reveal)) {
        if (pose.entity != unit) continue;
        if (land_slot) {
            const auto* body = pose.instance;
            if (!body || body->script_hidden || body->stealth_on || !body->durability
                || *land_slot >= body->durability->hardpoints.size()
                || body->durability->hardpoints[*land_slot].max_health.raw() <= 0) return {};
        }
        return pose;
    }
    return std::nullopt;
}

double debris_clock_start(const double presented_tick, const std::optional<std::uint64_t> oldest_reached_tick) {
    if (!oldest_reached_tick) return presented_tick;
    return std::min(presented_tick, static_cast<double>(*oldest_reached_tick) - 1.0);
}

bool debris_effect_ended(const std::uint64_t born, const std::uint32_t lifetime, const std::uint64_t due) {
    return lifetime > 0 && born <= due && due - born >= lifetime;
}

std::optional<double> debris_death_tick(const DebrisFlight& flight) {
    if (!flight.lifetime) return std::nullopt;
    return static_cast<double>(flight.tick) - 1.0 + static_cast<double>(*flight.lifetime);
}

void DebrisFlights::expire(const double presented_tick, std::vector<Ended>& ended) {
    for (auto entry = flights_.begin(); entry != flights_.end();) {
        const auto death = debris_death_tick(entry->second);
        if (!death || presented_tick + 1.0e-9 < *death) {
            ++entry;
            continue;
        }
        ended.push_back({entry->first, entry->second, *death});
        entry = flights_.erase(entry);
    }
}

std::optional<std::uint64_t> DebrisFlights::launch(const DebrisFlight& flight, std::vector<Ended>& ended) {
    expire(static_cast<double>(flight.tick) - 1.0, ended);
    if (std::any_of(flights_.begin(), flights_.end(), [&](const auto& entry) { return entry.second.prop == flight.prop; })) {
        return std::nullopt;
    }
    flights_.emplace(next_serial_, flight);
    return next_serial_++;
}

} // namespace eawr::presentation::space
