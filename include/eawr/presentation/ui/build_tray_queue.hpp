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

// The queue strip of the galactic build tray (docs/ui/galactic-build-tray.md, GBT-19 to GBT-23): seven space and seven
// ground slots on the tray's top edge. Engine-free and presentation only: it stacks a copy of the published queue,
// picks the entry a cancel click removes and turns the tray's span into slot places. The sim's queue, its cap and its
// cancel rules are never changed.
namespace eawr::presentation::ui::build_tray {

// Slots of one lane (space or ground).
inline constexpr std::size_t queue_strip_slots = 7;

// What the strip reads of one queued entry.
struct QueueKey final {
    std::uint64_t type{};
    std::uint64_t builder{};
    std::uint64_t build_id{};
};

// GBT-20: entries of the same type and builder directly behind each other.
struct QueueRun final {
    std::size_t first{};  // queue index of the run's first entry
    std::size_t count{};
    friend bool operator==(const QueueRun&, const QueueRun&) = default;
};

// The runs of `queue`, front first. X, X, Y, X is three runs.
[[nodiscard]] std::vector<QueueRun> queue_runs(std::span<const QueueKey> queue);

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
    std::span<const std::uint64_t> shown_build_ids);

// GBT-22: the entry a right-click removes: `queue_stack_entry` when `player` built it, otherwise nothing. The queue's
// front is picked only when its run is the front alone, since the last entry of a longer run is behind it.
[[nodiscard]] std::optional<std::size_t> queue_cancel_target(std::span<const QueueKey> now,
    std::span<const std::uint64_t> shown_build_ids, std::uint64_t player);

// GBT-19: the horizontal places of the 7 + 7 slots over a tray from `left` to `right`, pixels. `centre_gap` stays free in
// the middle for the tray's handle, `side_pad` at each end. An entry is `native` (the bar's own entry size) or, when the
// pitch is narrower, the pitch less `slot_gap`; `scale` is that size over `native` (never above 1).
struct QueueStripRow final {
    float pitch{}, size{}, scale{};
    std::array<std::array<float, queue_strip_slots>, 2> centre_x{};  // [space, ground]
    std::array<std::pair<float, float>, 2> lane{};                   // [space, ground]: each lane's span, tray side to handle gap
};
[[nodiscard]] std::optional<QueueStripRow> queue_strip_row(float left, float right, float centre_gap, float side_pad,
    float slot_gap, float native);

// GBT-23: the bar's queue lights. Cell i is what the bar paints directly under queue place i, one place pitch wide, at
// most 32 units deep and never past the top of the build cards. `centres` are one lane's authored queue places (shell
// units, left to right). The seven cells keep the end cells at the ends and repeat the middle ones. Empty when the places
// are not level or there is no room under them.
struct QueuePlace final {
    float x{}, y{};
};
[[nodiscard]] std::vector<presentation::ui::ShellRect> queue_light_cells(std::span<const QueuePlace> centres, float card_top);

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
