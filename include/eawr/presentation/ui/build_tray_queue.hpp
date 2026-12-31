#pragma once

#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/build_tray_geometry.hpp"
#include "eawr/presentation/ui/shell_art_edit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// The queue strip of the galactic build tray (docs/ui/galactic-build-tray.md, GBT-19 to GBT-23): five or seven space and as many
// ground slots on the tray's top edge. Engine-free and presentation only: it stacks a copy of the published queue,
// picks the entry a cancel click removes and turns the tray's span into slot places. The sim's queue, its cap and its
// cancel rules are never changed.
namespace eawr::presentation::ui::build_tray {

// Slots of one lane (space or ground).
inline constexpr std::size_t queue_strip_slots = 7;
inline constexpr std::size_t ordinary_queue_slots = 5;

[[nodiscard]] constexpr bool stack_queue(const std::size_t maximum) {
    return maximum > ordinary_queue_slots;
}

[[nodiscard]] constexpr std::size_t strip_slots(const bool stacked) {
    return stacked ? queue_strip_slots : ordinary_queue_slots;
}

// What the strip reads of one queued entry.
struct QueueKey final {
    std::uint64_t type{};
    std::uint64_t builder{};
    std::uint64_t build_id{};
    std::uint64_t station{};
};

// The button captures this on press. A refill may change every slot before release.
struct QueuePress final {
    std::uint64_t planet{}, build_id{};
    [[nodiscard]] std::optional<std::size_t> resolve(std::span<const QueueKey> now,
        std::uint64_t selected, std::uint64_t player) const {
        if (!build_id || selected != planet) return std::nullopt;
        for (std::size_t i = 0; i < now.size(); ++i)
            if (now[i].build_id == build_id && now[i].builder == player) return i;
        return std::nullopt;
    }
};

// GBT-20: entries of the same type and builder directly behind each other.
struct QueueRun final {
    std::size_t first{};  // queue index of the run's first entry
    std::size_t count{};
    friend bool operator==(const QueueRun&, const QueueRun&) = default;
};

// The runs of `queue`, front first. X, X, Y, X is three runs.
[[nodiscard]] std::vector<QueueRun> queue_runs(std::span<const QueueKey> queue, bool stacked = true);

// One shown item of a lane: a run, or (the last slot only) the count of the queued entries behind the shown runs.
struct QueueItem final {
    QueueRun run;
    std::size_t hidden{};  // non-zero: the "+N" item; `run` is empty
    friend bool operator==(const QueueItem&, const QueueItem&) = default;
};

// GBT-21: at most `slots` items. With more runs than slots the last slot is "+N", N the entries of every run it hides.
[[nodiscard]] std::vector<QueueItem> queue_items(std::span<const QueueRun> runs, std::size_t slots = queue_strip_slots);

// GBT-22: the entry of the queue as it is NOW that stands for a shown stack: the LAST entry of the run holding one of the
// stack's build ids. None when none of those entries is queued any more (a stale click does nothing).
[[nodiscard]] std::optional<std::size_t> queue_stack_entry(std::span<const QueueKey> now,
    std::span<const std::uint64_t> shown_build_ids, bool stacked = true);

// GBT-22: the entry a right-click removes: `queue_stack_entry` when `player` built it, otherwise nothing. The queue's
// front is picked only when its run is the front alone, since the last entry of a longer run is behind it.
[[nodiscard]] std::optional<std::size_t> queue_cancel_target(std::span<const QueueKey> now,
    std::span<const std::uint64_t> shown_build_ids, std::uint64_t player, bool stacked = true);

// GBT-21: where the "+N" item starts: the queue index of its first hidden entry in the queue as it is NOW, or none when
// the queue fits `slots` items (no "+N" then).
[[nodiscard]] std::optional<std::size_t> queue_overflow_first(std::span<const QueueKey> now,
    std::size_t slots = queue_strip_slots);

// What stands behind "+N": the hidden entries counted per type, in the order each type first appears. Empty without "+N".
struct QueueOverflowCount final {
    std::uint64_t type{};
    std::size_t count{};
    friend bool operator==(const QueueOverflowCount&, const QueueOverflowCount&) = default;
};
[[nodiscard]] std::vector<QueueOverflowCount> queue_overflow_counts(std::span<const QueueKey> now,
    std::size_t slots = queue_strip_slots);

// GBT-21: the entry a right-click on "+N" removes: the LAST entry of the queue as it is NOW, only while "+N" still exists
// and `player` built that entry (never another player's, and a stale click after the overflow is gone does nothing).
[[nodiscard]] std::optional<std::size_t> queue_overflow_cancel_target(std::span<const QueueKey> now,
    std::uint64_t player, std::size_t slots = queue_strip_slots);

// GBT-19: the horizontal places of the 7 + 7 slots over a tray from `left` to `right`, pixels. `centre_gap` stays free in
// the middle for the tray's handle, `side_pad` at each end. An entry is `native` (the bar's own entry size) or, when the
// pitch is narrower, the pitch less `slot_gap`; `scale` is that size over `native` (never above 1).
struct QueueStripRow final {
    float pitch{}, size{}, scale{};
    std::array<std::array<float, queue_strip_slots>, 2> centre_x{};  // [space, ground]
    std::array<std::pair<float, float>, 2> lane{};                   // [space, ground]: each lane's span, tray side to handle gap
};
[[nodiscard]] std::optional<QueueStripRow> queue_strip_row(float left, float right, float centre_gap, float side_pad,
    float slot_gap, float native, bool stacked = true);

// GBT-23: the bar's queue lights. A lane's authored cell i is what the bar paints directly under queue place i, one place
// pitch wide, at most 32 units deep and never past the top of the build cards. `centres` are one lane's authored queue
// places (shell units, left to right). Empty when the places are not level or there is no room under them.
struct QueuePlace final {
    float x{}, y{};
};
[[nodiscard]] std::vector<presentation::ui::ShellRect> queue_authored_light_cells(std::span<const QueuePlace> centres, float card_top);

// GBT-23: whether a control of the bar (`controls`, its buttons other than slots and queue places, shell units) stands in one
// of a lane's cells. What the bar paints there is then the plate of those buttons, not lights of the queue.
[[nodiscard]] bool light_cells_hold_controls(std::span<const presentation::ui::ShellRect> cells,
    std::span<const presentation::ui::ShellRect> controls) noexcept;

// How well one authored cell matches its own mirror image: what is left of the colour difference (relative to the lamp
// window's brightness, 0 = identical) at the best small sideways shift, and that shift as a share of the cell width.
struct QueueLightFit final {
    float shape{}, shift{};
};
inline constexpr float queue_light_shape_limit = 0.30F, queue_light_shift_limit = 0.12F;
// `rgb`: the cell's picture, `width` x `height` x 3 floats (premultiplied colour, row 0 on top). The lamp window is the
// middle 60% of the cell, the shift is looked for within 18% of its width.
[[nodiscard]] QueueLightFit queue_light_fit(std::span<const float> rgb, int width, int height);

// One of a lane's seven light cells: the authored cell to draw and whether it is drawn flipped left to right.
struct QueueLightCell final {
    presentation::ui::ShellRect rect;
    bool mirrored{};
};
// The seven cells of five authored ones (`fits` one per authored cell, the middle three count): 0 .. k, k mirrored, k,
// k+1 .. 4, so that every join is either authored or two identical pixel columns meeting. k is the middle cell that best
// matches its mirror image; it is mirrored only when it passes the limits above, otherwise repeated plain. Any other count
// of cells has no mirror: its middle cells repeat in order. Empty when `authored` is empty.
[[nodiscard]] std::vector<QueueLightCell> queue_light_sequence(std::span<const presentation::ui::ShellRect> authored,
    std::span<const QueueLightFit> fits, bool stacked = true);

// The shell point (units, y up) a mesh shows the texture coordinate (u, v) at; none when no triangle maps it.
[[nodiscard]] std::optional<std::pair<float, float>> shell_point_at_uv(std::span<const data::ui::ShellTriangle> triangles,
    float u, float v) noexcept;

// GBT-23, shadow: the soft shadow of one shown item. `art` is the item's alpha, `width` x `height` bytes, row 0 at the
// top. The result is `width + 2 * queue_shadow_pad` by `height + 2 * queue_shadow_pad` alpha bytes: the art grown by
// three pixels, blurred and kept only where one of `behind` (pixel boxes in the result's own coordinates) lies under it,
// so there is no shadow over the bare galaxy.
inline constexpr int queue_shadow_pad = 6;
[[nodiscard]] std::vector<std::uint8_t> queue_shadow(std::span<const std::uint8_t> art, int width, int height,
    std::span<const Box> behind);

} // namespace eawr::presentation::ui::build_tray
