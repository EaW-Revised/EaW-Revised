#include "eawr/presentation/live/projectiles.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <new>
#include <stdexcept>

namespace eawr::presentation::live {
namespace {

[[nodiscard]] double to_double(const sim::math::Fixed value) noexcept {
    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
}

[[nodiscard]] std::array<double, 3> vec(const sim::math::Vec3& value) noexcept {
    return {to_double(value.x), to_double(value.y), to_double(value.z)};
}

[[nodiscard]] double degrees(const double radians) noexcept { return radians * 180.0 / std::numbers::pi; }

// [0, 360).
[[nodiscard]] double wrap(const double value) noexcept {
    double wrapped = std::fmod(value, 360.0);
    if (wrapped < 0.0) wrapped += 360.0;
    return wrapped >= 360.0 ? 0.0 : wrapped;
}

// A fixed 64-bit finalizer (splitmix64's), so each key spreads over the whole range.
[[nodiscard]] std::uint64_t mix(std::uint64_t value) noexcept {
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

[[nodiscard]] std::uint64_t bits(const sim::math::Fixed value) noexcept { return static_cast<std::uint64_t>(value.raw()); }

} // namespace

std::optional<std::array<double, 3>> projectile_screen_axis(
    const std::array<double, 3>& eye, const std::array<double, 3>& forward,
    const std::array<double, 3>& centre, const std::array<double, 3>& direction) noexcept {
    std::array<double, 3> ray{};
    double depth = 0.0;
    double depth_step = 0.0;
    for (std::size_t i = 0; i < 3; ++i) {
        ray[i] = centre[i] - eye[i];
        depth += ray[i] * forward[i];
        depth_step += direction[i] * forward[i];
    }
    if (!(depth > 1.0e-6) || !std::isfinite(depth)) return std::nullopt;
    // Differentiating ray / view-depth removes motion along this position's sight ray,
    // rather than along the global camera forward vector (BP-68).
    std::array<double, 3> tangent{};
    for (std::size_t i = 0; i < 3; ++i) tangent[i] = direction[i] - ray[i] * (depth_step / depth);
    const double size = std::hypot(tangent[0], tangent[1], tangent[2]);
    if (!(size > 1.0e-6) || !std::isfinite(size)) return std::nullopt;
    for (double& value : tangent) value /= size;
    return tangent;
}

std::optional<std::array<double, 2>> projectile_facing(const sim::tactical::Projectile& projectile) noexcept {
    // WPJ-44: a grenade that stuck where it landed has no step either.
    const bool stuck = projectile.locked && projectile.step == sim::math::Vec3{};
    if (projectile.homing || stuck) return std::array<double, 2>{wrap(to_double(projectile.yaw)), to_double(projectile.pitch)};
    const auto step = vec(projectile.step);
    const double across = std::hypot(step[0], step[1]);
    if (across == 0.0 && step[2] == 0.0) return std::nullopt;
    const double yaw = across == 0.0 ? 0.0 : wrap(degrees(std::atan2(step[1], step[0])));
    return std::array<double, 2>{yaw, -degrees(std::atan2(step[2], across))};
}

std::array<double, 3> interpolate_projectile_position(const sim::tactical::Projectile* before,
                                                      const sim::tactical::Projectile& latest, const double alpha) noexcept {
    auto position = vec(latest.position);
    if (before == nullptr) return position;
    const double t = std::clamp(alpha, 0.0, 1.0);
    const auto from = vec(before->position);
    for (std::size_t axis = 0; axis < 3; ++axis) position[axis] = from[axis] + (position[axis] - from[axis]) * t;
    return position;
}

std::optional<ProjectilePose> interpolate_projectile(const sim::tactical::Projectile* before,
                                                     const sim::tactical::Projectile& latest, const double alpha) noexcept {
    const auto facing = projectile_facing(latest);
    if (!facing) return std::nullopt;
    ProjectilePose pose{interpolate_projectile_position(before, latest, alpha), (*facing)[0], (*facing)[1]};
    if (before == nullptr) return pose;
    // A straight shot with the same exact displacement has the same facing.
    // Keep all interpolation arithmetic, including wrapping and signed zero.
    const auto start = !before->homing && !latest.homing && before->step == latest.step
        ? facing : projectile_facing(*before);
    const double t = std::clamp(alpha, 0.0, 1.0);
    if (start) {
        double turn = std::fmod(pose.yaw_degrees - (*start)[0], 360.0);
        if (turn > 180.0) turn -= 360.0;
        if (turn <= -180.0) turn += 360.0;
        pose.yaw_degrees = wrap((*start)[0] + turn * t);
        pose.pitch_degrees = (*start)[1] + (pose.pitch_degrees - (*start)[1]) * t;
    }
    return pose;
}

std::optional<std::uint64_t> hit_projectile(const std::span<const sim::tactical::Projectile> before,
                                            const sim::tactical::CombatEvent& event) noexcept {
    if (event.kind != sim::tactical::CombatEventKind::projectile_hit) return std::nullopt;
    for (const sim::tactical::Projectile& projectile : before) {
        if (projectile.shooter == event.shooter && projectile.weapon == event.weapon && projectile.position == event.origin) {
            return projectile.id;
        }
    }
    return std::nullopt;
}

TerminalParticle terminal_particle(const sim::tactical::CombatEvent& expired) noexcept {
    if (expired.kind != sim::tactical::CombatEventKind::projectile_expired) return TerminalParticle::lifetime;
    using Reason = sim::tactical::ProjectileExpiryReason;
    if (expired.outcome == static_cast<std::uint32_t>(Reason::ground_contact)) return TerminalParticle::ground;
    if (expired.outcome == static_cast<std::uint32_t>(Reason::base_shield_contact)) return TerminalParticle::base_shield;
    return TerminalParticle::lifetime;
}

std::uint64_t hit_event_key(const sim::tactical::CombatEvent& event) noexcept {
    std::uint64_t key = mix(event.tick);
    for (const std::uint64_t part : {static_cast<std::uint64_t>(event.shooter), static_cast<std::uint64_t>(event.weapon),
                                     static_cast<std::uint64_t>(event.target), bits(event.origin.x), bits(event.origin.y),
                                     bits(event.origin.z)}) {
        key = mix(key ^ part);
    }
    return key;
}

std::size_t hit_particle_pick(const std::uint64_t key, const HitParticleList list, const std::size_t count) noexcept {
    if (count <= 1U) return 0U;
    return static_cast<std::size_t>(mix(key ^ (static_cast<std::uint64_t>(list) << 56U)) % count);
}

ProjectileModelSlots::ProjectileModelSlots(const std::size_t count) : slots_(count), before_bind_(count) {}

std::vector<std::optional<std::size_t>> ProjectileModelSlots::bind(const std::span<const std::uint64_t> ids) {
    return bind(ids, {});
}

std::vector<std::optional<std::size_t>> ProjectileModelSlots::bind(
    const std::span<const std::uint64_t> ids, const Reserve& reserve) {
    std::vector<std::optional<std::size_t>> result(ids.size());
    requested_ = ids.size();
    assigned_ = 0;
    const bool retry_ready = growth_retry_frames_ == 0;
    if (growth_retry_frames_ != 0) --growth_retry_frames_;
    // Save each slot's pre-bind identity for historical samples. A single lookup
    // distinguishes continuing flights from those that must rest this frame.
    std::size_t resting = 0;
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        Slot& slot = slots_[index];
        before_bind_[index] = slot.projectile;
        slot.resting = false;
        if (!slot.projectile) continue;
        const auto held = std::lower_bound(ids.begin(), ids.end(), *slot.projectile);
        if (held == ids.end() || *held != *slot.projectile) {
            slot.projectile.reset();
            slot.resting = true;
            ++resting;
            continue;
        }
        result[static_cast<std::size_t>(held - ids.begin())] = index;
        ++assigned_;
    }
    // Quarantined slots still own historical trail samples for this frame.
    // Reserve logical storage before publishing backend proxies, so no later
    // vector allocation can orphan a successfully created proxy.
    const bool needs_growth = ids.size() > slots_.size() || resting > slots_.size() - ids.size();
    if (needs_growth && !reserve) last_growth_ = {GrowthStatus::invalid_recipe, slots_.size(), 0};
    if (reserve && retry_ready && needs_growth) {
        ++growth_attempts_;
        const auto maximum = std::min(slots_.max_size(), before_bind_.max_size());
        if (ids.size() > maximum || resting > maximum - ids.size()) {
            last_growth_ = {GrowthStatus::allocation_failed, slots_.size(), 0};
        } else {
            const auto minimum = ids.size() + resting;
            const auto doubled = slots_.size() > maximum / 2 ? maximum : slots_.size() * 2;
            auto preferred = std::max(minimum, doubled);
            if (slots_.size() >= growth_step_cap_from)
                preferred = std::max(minimum, std::min(preferred, slots_.size() + growth_step_cap));
            try {
                slots_.reserve(preferred);
                before_bind_.reserve(preferred);
                last_growth_ = reserve({minimum, preferred});
                if (last_growth_.status == GrowthStatus::admitted) {
                    if (last_growth_.capacity < minimum || last_growth_.capacity > preferred)
                        throw std::logic_error("projectile proxy reserve returned invalid capacity");
                    slots_.resize(last_growth_.capacity);
                    before_bind_.resize(last_growth_.capacity);
                }
            } catch (const std::bad_alloc&) {
                last_growth_ = {GrowthStatus::allocation_failed, slots_.size(), 0};
            }
        }
        if (last_growth_.status != GrowthStatus::admitted)
            growth_retry_frames_ = growth_retry_interval - 1;
    }
    std::size_t next_free = 0;
    for (std::size_t index = 0; index < ids.size(); ++index) {
        if (result[index]) continue;
        while (next_free < slots_.size() && (slots_[next_free].projectile || slots_[next_free].resting)) ++next_free;
        if (next_free == slots_.size()) {
            ++refused_;
            continue;
        }
        slots_[next_free].projectile = ids[index];
        result[index] = next_free++;
        ++bindings_;
        ++assigned_;
    }
    max_bound_ = std::max(max_bound_, assigned_);
    return result;
}

std::optional<std::uint64_t> ProjectileModelSlots::bound(const std::size_t slot) const noexcept {
    return slot < slots_.size() ? slots_[slot].projectile : std::nullopt;
}

std::optional<std::uint64_t> ProjectileModelSlots::bound_before(const std::size_t slot) const noexcept {
    return slot < before_bind_.size() ? before_bind_[slot] : std::nullopt;
}

} // namespace eawr::presentation::live
