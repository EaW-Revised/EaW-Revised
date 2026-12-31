#pragma once

#include "eawr/sim/tactical/economy.hpp"
#include "eawr/data/xml.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// #530 (docs/behaviour/space-purchasing.md, PU-60 to PU-75): the local player's station production
// in the tactical command bar. Engine-free and presentation only: the layouts read the last
// snapshot's economy view and the station's menu, and a click becomes a buy, cancel or reinforce
// command through the live session (never a change here).
//
// The build buttons take the unit card slots (`s_select_00` on) while the player's own station is
// the selection; the two build queues are the `tqueue` slots (upgrades 00 to 04, units 05 to 09);
// the reinforcement pool is the pane `i_main_reinforce` with its `r_RRCC` slots (CommandBarComponents.xml).
namespace eawr::presentation::ui {

// Loss of reinforcement eligibility closes the pane and stops a pending drag.
template <typename Close, typename CancelDrag>
void apply_reinforcement_availability(bool allowed, Close close, CancelDrag cancel_drag) {
    if (!allowed) { close(); cancel_drag(); }
}

struct ProductionHover final {
    std::uint64_t identity{};
    std::string type;
    bool queue{};
    std::optional<std::int64_t> refund{};
    bool operator==(const ProductionHover&) const = default;
};

// PU-73: polling borrows a retained value; only changed admission owns new text.
class ProductionHoverCache final {
public:
    [[nodiscard]] const ProductionHover* get() const noexcept { return present_ ? &value_ : nullptr; }
    [[nodiscard]] std::uint64_t publications() const noexcept { return publications_; }
    void publish(const std::uint64_t identity, const std::string_view type, const bool queue,
                 const std::optional<std::int64_t> refund = std::nullopt) {
        if (present_ && value_.identity == identity && value_.type == type && value_.queue == queue && value_.refund == refund) return;
        value_.type = type;
        value_.identity = identity;
        value_.queue = queue;
        value_.refund = refund;
        present_ = true;
        ++publications_;
    }
    void clear() noexcept {
        if (!present_) return;
        present_ = false;
        ++publications_;
    }
    template <typename Present>
    void invalidate_unless(Present&& present) {
        // No-hover publications do not visit the queue or pool at all.
        if (present_ && !present(value_)) clear();
    }
private:
    ProductionHover value_;
    bool present_{};
    std::uint64_t publications_{};
};

// PU-71: consume authoritative addition metadata, including arrivals consumed between frames.
// No pool or snapshot history is visited, even when presentation skips simulation ticks.
struct PoolNotifications {
    std::uint64_t additions{};
    std::uint64_t frame{};
    void observe(const sim::tactical::EconomyView& economy) noexcept {
        additions = economy.pool_additions;
        // Production services zero-based frames; snapshots count completed ticks.
        frame = additions != 0 ? economy.pool_addition_frame + 1 : 0;
    }
};

// LC-48: the projected ledger includes pending clicks and finalized shares.
// A land transport holds the whole charge between those two states.
struct PoolPopulation {
    std::uint32_t displayed{};
    std::uint32_t for_slots{};
};

// LC-46..48: the population a skirmish player may field right now: what the held objects grant (`rules.capacities`), never more
// than the faction's own curve. `held` answers whether a unit's owner counts for the player.
template <typename Rules, typename Units, typename Held>
[[nodiscard]] std::int64_t land_population_ceiling(const Rules& rules, const Units& units, const std::int64_t curve, Held held) {
    std::int64_t capacity = rules.base_capacity;
    for (const auto& unit : units) {
        const auto granted = rules.capacity(unit.type_id);
        if (granted != 0 && held(unit.owner) && !(unit.durability && unit.durability->hull.raw() <= 0)) capacity += granted;
    }
    return std::min(capacity, curve);
}

[[nodiscard]] inline PoolPopulation land_pool_population(const sim::tactical::EconomyView& economy,
    const std::uint64_t in_flight, const std::optional<std::int64_t> curve, const sim::math::Fixed allow_fraction) {
    const auto used = economy.population + static_cast<std::uint32_t>(std::min<std::uint64_t>(
        in_flight, std::numeric_limits<std::uint32_t>::max() - economy.population));
    // A lower start ceiling or different rounding can understate actual room.
    // Preserve the existing pick gate in that case, even while showing the flight.
    const bool comparable = curve && *curve <= economy.population_cap && allow_fraction.raw() == 0;
    return {used, comparable ? used : economy.population};
}

struct PoolLayoutCache {
    std::optional<std::uint64_t> version;
    std::uint64_t pending_key{};
    std::uint32_t population{};
    std::uint32_t cap{};
    std::uint64_t rebuilds{};
    std::vector<sim::tactical::ReserveView> reserves;
    [[nodiscard]] bool refresh(const sim::tactical::EconomyView& economy, const std::uint64_t pending = 0,
        const std::optional<std::uint32_t> slot_population = {}) {
        const auto used = slot_population.value_or(economy.population);
        if (version && *version == economy.pool_version && pending_key == pending
            && population == used && cap == economy.population_cap
            && reserves == economy.reserves)
            return false;
        version = economy.pool_version;
        pending_key = pending;
        population = used;
        cap = economy.population_cap;
        reserves = economy.reserves;
        ++rebuilds;
        return true;
    }
};
// WR-14: stored RGB times 1.5; authored alpha is validated but never used as opacity.
using ReinforcementColours = std::array<std::array<float, 3>, 2>; // good, bad
[[nodiscard]] core::Result<ReinforcementColours> reinforcement_colours(const vfs::Vfs& filesystem);

// PU-61: a button's state, the parameter the command bar gives it (3 normal, 0 queue full,
// 2 unaffordable). A button that cannot be produced is disabled without its own state.
enum class BuildButtonState : std::uint8_t { queue_full = 0, unaffordable = 2, normal = 3 };

// PU-11: match whole names in the resolved purchase type's Affiliation.
[[nodiscard]] bool station_card_affiliated(std::string_view affiliation, sim::tactical::FactionId buyer) noexcept;

struct BuildOptionState {
    bool visible{true};
    bool enabled{true};
};

// WPR-61..63: the same core query supplies visibility (completed ownership) and
// reservation feedback (completed plus queued). No world or pool census in presentation.
template <typename Counts>
[[nodiscard]] BuildOptionState build_option_state(const sim::tactical::BuildOption& option, Counts&& counts) {
    const auto count = counts(option.type);
    const auto within = [](const std::optional<std::uint32_t>& limit, const std::uint64_t value) {
        return !limit || value < *limit;
    };
    const auto held = [](const std::uint64_t current, const std::uint64_t queued) {
        return current - std::min(current, queued);
    };
    const auto& r = option.requirements;
    BuildOptionState result;
    result.visible = within(r.lifetime_player, count.lifetime_player)
        && within(r.lifetime_allies, count.lifetime_allies)
        && within(r.current_player, held(count.current_player, count.queued_player))
        && within(r.current_allies, held(count.current_allies, count.queued_allies));
    result.enabled = option.available && result.visible && within(r.current_player, count.current_player)
        && within(r.current_allies, count.current_allies);
    for (const auto type : r.prerequisites) {
        const auto prerequisite = counts(type);
        result.visible = result.visible && held(prerequisite.current_allies, prerequisite.queued_allies) != 0;
    }
    for (const auto type : option.higher_upgrades) {
        const auto higher = counts(type);
        result.visible = result.visible && held(higher.current_allies, higher.queued_allies) == 0;
    }
    result.enabled = result.enabled && result.visible;
    return result;
}
using BuildOptionStateOf = std::function<BuildOptionState(const sim::tactical::BuildOption&)>;

struct BuildButton {
    std::size_t slot{};                 // s_select_<slot>
    std::size_t option{};               // index into the station menu's options
    sim::tactical::TypeId type{};
    std::int64_t price{};               // PU-62: the price shown, whole credits rounded to nearest
    std::uint32_t build_frames{};       // WPR-50: authored duration for the build tooltip
    bool enabled{};                     // PU-61: producible, affordable and its queue has room
    bool room{};                        // PU-62: its queue has room (the price's colour)
    BuildButtonState state{BuildButtonState::normal};
    std::string disabled_reason{};       // RG-04: the reason carried to its tooltip
    bool pad{};                        // WBP-36: full-alpha white/gray, independent of queue state
    double cooldown_progress{1.0};
    friend bool operator==(const BuildButton&, const BuildButton&) = default;
};

// Retain button storage and distinguish card layout changes from scalar state.
// The card sync checks this before constructing names or temporary card vectors.
struct BuildMenuCache {
    std::vector<BuildButton> buttons;
    bool active{};
    bool layout_changed{};
    std::uint64_t layout_rebuilds{};
    std::uint64_t state_updates{};
    [[nodiscard]] bool refresh(std::span<const BuildButton> next) {
        layout_changed = false;
        if (active && std::equal(next.begin(), next.end(), buttons.begin(), buttons.end())) return false;
        layout_changed = !active || !std::equal(next.begin(), next.end(), buttons.begin(), buttons.end(),
            [](const auto& a, const auto& b) { return a.slot == b.slot && a.type == b.type && a.pad == b.pad; });
        buttons.assign(next.begin(), next.end());
        if (layout_changed) ++layout_rebuilds;
        else ++state_updates;
        active = true;
        return true;
    }
    void close() noexcept { active = false; }
};

// WBP-36: six authored card slots, UC menu order, no producer queue/population gates.
// Availability comes from the shared menu gate. Occupancy/proximity are opening/request gates.
inline constexpr std::size_t pad_slot_count = 6;
[[nodiscard]] std::vector<BuildButton> layout_pad_buttons(const sim::tactical::StationMenu& menu,
    sim::math::Fixed credits, std::uint64_t frame, std::uint64_t cooldown_until,
    std::size_t slots = pad_slot_count, std::span<const std::uint32_t> rows = {},
    std::uint64_t cooldown_start = 0);

// Keep the six-button storage across snapshots, including unchanged owned reasons.
void update_pad_buttons(std::vector<BuildButton>& buttons, const sim::tactical::StationMenu& menu,
    sim::math::Fixed credits, std::uint64_t frame, std::uint64_t cooldown_until,
    std::size_t slots = pad_slot_count, std::span<const std::uint32_t> rows = {},
    std::uint64_t cooldown_start = 0);

// PU-60, PU-61, WPR-60..63: visible options in authored order, in `slots` card slots. An option the
// session never builds (PU-20) shows disabled. `credits` and `queue_sizes` are the local player's.
// Under pay-as-you-go no option is unaffordable (PU-15).
[[nodiscard]] std::vector<BuildButton> layout_build_buttons(const sim::tactical::StationMenu& menu,
    sim::math::Fixed credits, const std::array<std::size_t, sim::tactical::build_queue_count>& queue_sizes,
    std::size_t max_queue, std::size_t slots, const BuildOptionStateOf& state_of = {}, bool pay_as_you_go = false);

// Update existing storage across snapshots without copying unchanged owning reasons.
void update_build_buttons(std::vector<BuildButton>& buttons, const sim::tactical::StationMenu& menu,
    sim::math::Fixed credits, const std::array<std::size_t, sim::tactical::build_queue_count>& queue_sizes,
    std::size_t max_queue, std::size_t slots, const BuildOptionStateOf& state_of = {}, bool pay_as_you_go = false);

inline constexpr std::size_t queue_slot_count = 5; // per queue: tqueue00..04, tqueue05..09

// PU-63: the tqueue component of entry `index` of `queue` (upgrades 0 to 4, units 5 to 9), or
// nothing past its five slots.
[[nodiscard]] std::optional<std::size_t> queue_component(sim::tactical::BuildQueue queue, std::size_t index) noexcept;

struct QueueSlot {
    std::size_t component{};            // tqueue<component>
    sim::tactical::BuildQueue queue{sim::tactical::BuildQueue::units};
    std::size_t index{};                // first entry of the run
    sim::tactical::TypeId type{};
    double progress{1.0};               // PU-64: the front's completed fraction, 1 for the others
    std::optional<std::string> percent; // PU-64: "<n>%" on the front entry only
    std::uint64_t entry_id{};           // PU-17: the cancel command's stable identity
    std::size_t count{1}, hidden{};
    std::int64_t refund{};
};

// PU-63, PU-64: the queued entries at `frame` (the snapshot's completed tick), front first.
[[nodiscard]] std::vector<QueueSlot> layout_build_queue(
    const std::array<std::vector<sim::tactical::QueueEntry>, sim::tactical::build_queue_count>& queues,
    std::uint64_t frame, std::size_t maximum = queue_slot_count);

inline constexpr std::size_t pool_columns = 4;   // r_RR00..r_RR03
inline constexpr std::size_t pool_row_limit = 5; // r_00CC..r_04CC

struct PoolSlot {
    std::size_t slot{};                 // row * 4 + column: r_<row><column>
    sim::tactical::TypeId type{};
    std::uint32_t count{};
    std::string text;                   // PU-66: "x<n>" when more than one, else empty
    bool enabled{};                     // PU-66: its population fits the room
    std::uint64_t token{};              // WGM-48: exact displayed campaign identity, zero for ordinary pools
};

// WR-08/EUS-14: count by definition identity, then traverse TypeId keys up to `slots`.
// Completion order does not choose slots; exact retail order across loads is unverified.
// `population_of` gives a type's population value.
[[nodiscard]] std::vector<PoolSlot> layout_pool(std::span<const sim::tactical::TypeId> pool,
    std::uint32_t population, std::uint32_t population_cap,
    const std::function<std::uint32_t(sim::tactical::TypeId)>& population_of,
    std::size_t slots = pool_columns * pool_row_limit);
[[nodiscard]] std::vector<PoolSlot> layout_campaign_pool(std::span<const sim::tactical::ReserveView> reserves,
    std::uint32_t population, std::uint32_t population_cap,
    std::size_t slots = pool_columns * pool_row_limit);

// PU-67: the pane's extra rows past the first for `filled` slots (0 to 4).
[[nodiscard]] std::size_t pool_rows(std::size_t filled) noexcept;

// PU-07, PU-65: whole credits, rounded down; the population "<used>/<cap>".
[[nodiscard]] std::string credits_text(sim::math::Fixed credits);
[[nodiscard]] std::string population_text(std::uint32_t population, std::uint32_t cap);

// #7190: the plain label of a reason the simulation gave when it refused a land company's call-down. The reason is the
// simulation's own (RejectReason); the words only name it. Empty for a reason a drop does not raise.
[[nodiscard]] constexpr std::string_view reinforcement_refusal_label(sim::tactical::RejectReason reason) noexcept {
    using sim::tactical::RejectReason;
    switch (reason) {
    case RejectReason::invalid_position: return "Cannot land there";
    case RejectReason::no_population_room: return "No room for this company";
    case RejectReason::not_in_pool: return "Company not available";
    case RejectReason::cannot_produce: return "Company cannot be called down";
    case RejectReason::battle_decided: return "The battle is decided";
    default: break;
    }
    return {};
}

// How long a refusal stays on the pane, in logical frames (4 s).
inline constexpr std::uint64_t reinforcement_refusal_frames = 120;

} // namespace eawr::presentation::ui
