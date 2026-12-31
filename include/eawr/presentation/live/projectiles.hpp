#pragma once

#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/damage.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// Presentation of a live tactical session's projectiles beyond the laser batches (#456,
// docs/behaviour/battle-presentation.md BP-60 to BP-65): where a model projectile is drawn and
// how it faces, which projectile a hit event ended, and the presentation draw that picks one of
// a target type's hit particles. It reads immutable snapshots and events only and never writes
// sim state; no draw here touches the simulation's random streams.
namespace eawr::presentation::live {

// WLAN-27: the appended ability flights and the caster's hand change ownership on the
// same presented tick. Keep the newer position for interpolation only for continuing
// flights. Ordinary combat projectiles always use the newer snapshot as before.
class PresentedFlights final {
public:
    using Shot = sim::tactical::Projectile;
    using Rows = std::span<const Shot>;

    PresentedFlights() = default;
    PresentedFlights(const PresentedFlights&) = delete;
    PresentedFlights& operator=(const PresentedFlights&) = delete;

    template <class Snapshot>
    const Snapshot& select(const Snapshot& previous, const Snapshot& latest, const double presented_tick) {
        const auto& presented = presented_tick < static_cast<double>(latest.completed_tick()) ? previous : latest;
        tick_ = presented.completed_tick();
        const auto presented_abilities = presented.render_projectiles().subspan(presented.projectiles().size());
        first_ability_ = presented_abilities.empty() ? std::nullopt
            : std::optional{presented_abilities.front().id};
        const auto combat = latest.projectiles();
        const auto next = latest.render_projectiles().subspan(combat.size());
        // Borrow the snapshot in steady flight. Only a change of ownership with
        // other flights still on screen can require a mixed list.
        mixed_.clear();
        if (presented_abilities.empty()) {
            rows_ = combat;
        } else if (std::ranges::equal(presented_abilities, next, {}, &Shot::id, &Shot::id)) {
            rows_ = latest.render_projectiles();
        } else if (combat.empty() && next.empty()) {
            rows_ = presented_abilities;
        } else {
            mixed_.reserve(combat.size() + presented_abilities.size());
            mixed_.assign(combat.begin(), combat.end());
            auto future = next.begin();
            for (const auto& flight : presented_abilities) {
                while (future != next.end() && future->id < flight.id) ++future;
                mixed_.push_back(future != next.end() && future->id == flight.id ? *future : flight);
            }
            rows_ = mixed_;
        }
        return presented;
    }

    // The snapshots must remain alive through this frame's draw.
    [[nodiscard]] Rows rows() const noexcept { return rows_; }
    [[nodiscard]] bool ability(const std::uint64_t id) const noexcept {
        return first_ability_ && id >= *first_ability_;
    }
    [[nodiscard]] std::uint64_t tick() const noexcept { return tick_; }

private:
    Rows rows_;
    std::vector<Shot> mixed_;
    std::optional<std::uint64_t> first_ability_;
    std::uint64_t tick_{};
};

// BP-01: the tag value a battle's projectiles and effect objects take their model from. Each battle reads
// its own tag and never the other one: an object without it has no model there.
[[nodiscard]] constexpr std::string_view battle_model_name(const std::string_view land_model,
                                                           const std::string_view space_model, const bool land) noexcept {
    return land ? land_model : space_model;
}

// What the presentation keeps per flight, one contiguous row each in ascending flight ID, with the part of std::map's
// surface its users need. Every frame walks all rows, and a new flight has the highest ID so far, so it is appended.
// A row moves when one before it comes or goes: no pointer or iterator survives try_emplace, emplace or retain.
template <class State>
class FlightTable final {
public:
    using value_type = std::pair<std::uint64_t, State>;
    using iterator = typename std::vector<value_type>::iterator;
    using const_iterator = typename std::vector<value_type>::const_iterator;

    [[nodiscard]] iterator begin() noexcept { return rows_.begin(); }
    [[nodiscard]] iterator end() noexcept { return rows_.end(); }
    [[nodiscard]] const_iterator begin() const noexcept { return rows_.begin(); }
    [[nodiscard]] const_iterator end() const noexcept { return rows_.end(); }
    [[nodiscard]] const_iterator cbegin() const noexcept { return rows_.cbegin(); }
    [[nodiscard]] const_iterator cend() const noexcept { return rows_.cend(); }
    [[nodiscard]] std::size_t size() const noexcept { return rows_.size(); }
    [[nodiscard]] bool empty() const noexcept { return rows_.empty(); }
    [[nodiscard]] iterator find(const std::uint64_t id) noexcept {
        const auto at = lower_bound(id);
        return at != rows_.end() && at->first == id ? at : rows_.end();
    }
    [[nodiscard]] const_iterator find(const std::uint64_t id) const noexcept {
        return const_cast<FlightTable*>(this)->find(id);
    }
    // `next` is the first row past `id`, as a walk in ID order meets it; `id` has no row yet.
    iterator try_emplace(const const_iterator next, const std::uint64_t id) { return rows_.emplace(next, id, State{}); }
    // Keeps the row `id` already has.
    void emplace(const std::uint64_t id, State state) {
        const auto at = lower_bound(id);
        if (at == rows_.end() || at->first != id) rows_.emplace(at, id, std::move(state));
    }
    // Drops every row whose flight is not among `flights` (ascending); the others keep their record.
    void retain(const std::span<const sim::tactical::Projectile> flights) {
        auto flight = flights.begin();
        std::erase_if(rows_, [&](const value_type& row) {
            while (flight != flights.end() && flight->id < row.first) ++flight;
            return flight == flights.end() || flight->id != row.first;
        });
    }

private:
    [[nodiscard]] iterator lower_bound(const std::uint64_t id) noexcept {
        return std::lower_bound(rows_.begin(), rows_.end(), id,
            [](const value_type& row, const std::uint64_t key) { return row.first < key; });
    }
    std::vector<value_type> rows_;
};

template <class State>
void retain_flying_projectiles(FlightTable<State>& cache, const std::span<const sim::tactical::Projectile> flights) {
    cache.retain(flights);
}

// Both the live caches and the snapshot are in ascending flight-ID order. Retire
// absent flights in one walk without replacing the state of surviving flights.
template <class State>
void retain_flying_projectiles(std::map<std::uint64_t, State>& cache,
                               std::span<const sim::tactical::Projectile> flights) {
    auto flight = flights.begin();
    for (auto entry = cache.begin(); entry != cache.end();) {
        while (flight != flights.end() && flight->id < entry->first) ++flight;
        if (flight == flights.end() || flight->id != entry->first) entry = cache.erase(entry);
        else ++entry;
    }
}

// The flights and what each looks like change with the tick, not with the frame. When a pass over one snapshot pair
// found every flight either hidden or posed as a model, and no hidden one that would draw anything else, later frames
// of that pair have nothing to add as long as the same flights are posed: a hidden flight that appears then can only
// appear as a model, which changes the posed list. It holds identities only and never reads the snapshots.
class SettledFlights final {
public:
    struct Pass final {
        std::uint64_t previous_tick{}, latest_tick{};
        const void* flights{};       // the newer snapshot's flight storage: a restarted session can reach the same ticks again
        std::size_t count{};
        std::optional<std::uint64_t> noted_through{};  // ability shots noted so far can change an unkeyed flight's look
        bool operator==(const Pass&) const = default;
    };
    void settle(const Pass& pass, const std::span<const std::uint64_t> posed) {
        posed_.assign(posed.begin(), posed.end());
        pass_ = pass;
    }
    void clear() noexcept { pass_.reset(); }
    [[nodiscard]] bool holds(const Pass& pass, const std::span<const std::uint64_t> posed) const {
        return pass_ && *pass_ == pass && std::ranges::equal(posed_, posed);
    }

private:
    std::optional<Pass> pass_;
    std::vector<std::uint64_t> posed_;
};

// Snapshots and the retained flight records ascend by ID. Fill gaps in the
// previous snapshot for terminal events, then always observe the new snapshot.
// The callback may update a record but must not remove entries from the cache (a FlightTable or a map).
template <class Cache, class Observe>
void observe_flying_projectiles(Cache& cache,
                                std::span<const sim::tactical::Projectile> previous,
                                std::span<const sim::tactical::Projectile> latest,
                                const Observe& observe) {
    const auto visit = [&](const auto flights, const bool historical) {
        auto cursor = cache.begin();
        for (const auto& flight : flights) {
            while (cursor != cache.end() && cursor->first < flight.id) ++cursor;
            if (cursor == cache.end() || cursor->first != flight.id)
                cursor = cache.try_emplace(cursor, flight.id);
            else if (historical) continue;
            observe(flight, cursor->second, historical);
        }
    };
    visit(previous, true);
    visit(latest, false);
}

// BP-68: the unit camera-plane axis whose perspective projection follows the flight
// tangent at `centre`. Eye, centre and direction use the same coordinate basis;
// `forward` is a unit view direction. Nullopt at/behind the eye or for radial/zero motion.
[[nodiscard]] std::optional<std::array<double, 3>> projectile_screen_axis(
    const std::array<double, 3>& eye, const std::array<double, 3>& forward,
    const std::array<double, 3>& centre, const std::array<double, 3>& direction) noexcept;

// A model projectile as drawn: source-basis position and its facing, yaw in degrees in [0, 360)
// (0 along source +X, counter-clockwise about +Z) and pitch in degrees, positive downward (the
// facing triple's y; R-ROT-01 draws it as Rz(yaw) Ry(pitch)).
struct ProjectilePose {
    std::array<double, 3> position{};
    double yaw_degrees{};
    double pitch_degrees{};
};

// BP-61: a projectile's facing. A homing projectile (MS-02 to MS-05) and a stuck grenade (WPJ-44) carry their own; any other
// flies along its step, so its facing is the step's heading and negated elevation. Nullopt for
// a non-homing projectile with no step.
[[nodiscard]] std::optional<std::array<double, 2>> projectile_facing(const sim::tactical::Projectile& projectile) noexcept;

// Whether projectile_facing() has an answer.
[[nodiscard]] inline bool projectile_faces(const sim::tactical::Projectile& projectile) noexcept {
    return projectile.homing || projectile.step.x.raw() != 0 || projectile.step.y.raw() != 0 || projectile.step.z.raw() != 0;
}

// Whether `latest` faces the way its step points all along the way from `before` (null when it is new): a straight shot
// that did not turn. Its facing then depends on the step alone, whatever the frame.
[[nodiscard]] inline bool projectile_holds_course(const sim::tactical::Projectile* before,
                                                  const sim::tactical::Projectile& latest) noexcept {
    return !latest.homing && (before == nullptr || (!before->homing && before->step == latest.step));
}

// The position part of interpolate_projectile().
[[nodiscard]] std::array<double, 3> interpolate_projectile_position(const sim::tactical::Projectile* before,
                                                                    const sim::tactical::Projectile& latest,
                                                                    double alpha) noexcept;

// BP-61: the pose `alpha` (clamped to [0, 1]) of the way from `before` (the same projectile a
// tick earlier, or null when it is new) to `latest`: the position straight between, the yaw the
// short way round, the pitch between. Nullopt when `latest` has no facing.
[[nodiscard]] std::optional<ProjectilePose> interpolate_projectile(const sim::tactical::Projectile* before,
                                                                  const sim::tactical::Projectile& latest,
                                                                  double alpha) noexcept;

// BP-64: the projectile a projectile_hit event ended, among the projectiles in flight at the end
// of the tick before the hit (ascending ID): the one from the event's shooter and weapon whose
// position is the event's origin (the flight's start that tick). Nullopt when none matches (a
// projectile launched and spent within one tick, or a tick that left the snapshot history).
[[nodiscard]] std::optional<std::uint64_t> hit_projectile(std::span<const sim::tactical::Projectile> before,
                                                          const sim::tactical::CombatEvent& event) noexcept;

// WPJ-31, LBS-05: terrain and base shield contacts each replace the lifetime particle once.
enum class TerminalParticle : std::uint8_t { lifetime, ground, base_shield };
[[nodiscard]] TerminalParticle terminal_particle(const sim::tactical::CombatEvent& expired) noexcept;

// BP-64: a stand-in key for a hit whose projectile is unknown: a mix of the event's tick,
// shooter, weapon, target and origin. The same event always gives the same key.
[[nodiscard]] std::uint64_t hit_event_key(const sim::tactical::CombatEvent& event) noexcept;

// BP-63, BP-64: which of a target type's hit particle lists a draw is for.
enum class HitParticleList : std::uint8_t { damage = 1, shield = 2 };

// BP-64: the presentation's uniform draw of one entry among `count` (at least 1) for the hit of
// projectile `key`: a fixed mix of the key and the list, so every run and every viewer shows the
// same entry for the same projectile. Never the simulation's random streams.
[[nodiscard]] std::size_t hit_particle_pick(std::uint64_t key, HitParticleList list, std::size_t count) noexcept;

// BP-62: reusable model slots for the projectiles of one type in flight. A projectile
// keeps its slot for its whole flight; a slot its projectile left rests for one bind() (one
// frame) before another takes it, so whatever ran on it (its particle proxies) stops before the
// slot is shown again elsewhere. A projectile that finds no free slot is refused and counted.
class ProjectileModelSlots final {
public:
    explicit ProjectileModelSlots(std::size_t count);

    enum class GrowthStatus { admitted, refused_budget, allocation_failed, invalid_recipe };
    struct GrowthRequest { std::size_t minimum{}, preferred{}; };
    struct GrowthResult {
        GrowthStatus status{GrowthStatus::admitted};
        std::size_t capacity{};
        std::uint64_t bytes{};
    };
    // The owner atomically creates valid proxies before returning admitted capacity.
    // It may choose any capacity in [minimum, preferred]. Failure publishes none.
    using Reserve = std::function<GrowthResult(GrowthRequest)>;
    // Failed growth retries use presented bind frames, never wall time.
    static constexpr std::size_t growth_retry_interval = 16;
    // A pool at or above `growth_step_cap_from` slots grows by at most `growth_step_cap` slots beyond what the
    // flights in hand need, so no frame creates (and no pool keeps idle) a whole doubling of proxies. Smaller
    // pools double as before: where the render thread is the bottleneck every growth is one fixed wait, so
    // fewer, larger growths are cheaper there, while only the big pools cost a frame in proxies created.
    static constexpr std::size_t growth_step_cap_from = 512;
    static constexpr std::size_t growth_step_cap = 128;

    // Binds the projectiles in flight this frame (`ids` ascending, no repeats) and returns, per
    // entry, its slot or nullopt when the pool is full. A projectile bound before keeps its
    // slot; a new one takes the lowest free slot that is not resting.
    [[nodiscard]] std::vector<std::optional<std::size_t>> bind(std::span<const std::uint64_t> ids);
    [[nodiscard]] std::vector<std::optional<std::size_t>> bind(std::span<const std::uint64_t> ids,
                                                              const Reserve& reserve);
    // The projectile slot `slot` holds now.
    [[nodiscard]] std::optional<std::uint64_t> bound(std::size_t slot) const noexcept;
    // The projectile slot `slot` held just before the most recent bind() call (nullopt before any
    // bind() has run). bind() runs once per presented frame, so this is the binding every
    // historical catch-up tick that frame samples actually saw: a slot's current occupant (from
    // this frame's own bind()) only takes effect from this frame's own presented tick on.
    [[nodiscard]] std::optional<std::uint64_t> bound_before(std::size_t slot) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return slots_.size(); }
    [[nodiscard]] std::uint64_t refused() const noexcept { return refused_; }
    [[nodiscard]] std::uint64_t bindings() const noexcept { return bindings_; }
    [[nodiscard]] std::size_t max_bound() const noexcept { return max_bound_; }
    [[nodiscard]] GrowthResult last_growth() const noexcept { return last_growth_; }
    [[nodiscard]] std::size_t requested() const noexcept { return requested_; }
    [[nodiscard]] std::size_t assigned() const noexcept { return assigned_; }
    [[nodiscard]] std::uint64_t growth_attempts() const noexcept { return growth_attempts_; }

private:
    struct Slot final {
        std::optional<std::uint64_t> projectile;
        bool resting{};
    };
    std::vector<Slot> slots_;
    // Each slot's `projectile` as of just before the most recent bind() call (bound_before()).
    std::vector<std::optional<std::uint64_t>> before_bind_;
    std::uint64_t refused_{};
    std::uint64_t bindings_{};
    std::size_t max_bound_{};
    GrowthResult last_growth_{};
    std::size_t requested_{}, assigned_{};
    std::uint64_t growth_attempts_{};
    std::size_t growth_retry_frames_{};
};

} // namespace eawr::presentation::live
