#pragma once

#include "eawr/presentation/ui/build_tray_geometry.hpp"
#include "eawr/presentation/ui/build_tray_model.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The choices area of the galactic build tray when it replaces the bar (docs/ui/galactic-build-tray.md, GBT-15 to
// GBT-18). Engine-free and presentation only: the two collapsed rows, the width that follows the content, the slot grid
// the tray covers and the plan for the controls above the bar that ride on the tray's top edge. Nothing here changes
// the choice list, the bar's mapping or any game data.
namespace eawr::presentation::ui::build_tray {

// GBT-15: the space above a header row, as a share of the header's height (half of the space the add-on tray keeps).
inline constexpr float replace_header_gap_share = 0.375F;

struct Collapsed final {
    Packed packed;          // at most two rows
    std::size_t hidden{};   // choices the two rows do not show; expanding shows them
};

// GBT-15: the collapsed tray is two rows. With unit and building choices: the first row of the unit groups and the first
// row of the buildings group; with only one of the two, its first two rows. Nothing marks the choices left out: the
// handle expands the tray (legacy #10293).
[[nodiscard]] Collapsed pack_collapsed(const std::vector<Group>& groups, const Metrics& metrics);

// GBT-15: what the replacing tray's handle shows: "+N" while the collapsed rows leave N choices out, else nothing,
// which is the arrow (an open tray, or nothing left out).
[[nodiscard]] std::string handle_count(bool open, std::size_t hidden);

// GBT-27: the height of a collapsed tray with a unit row and a headed buildings row, for the empty tray to keep.
[[nodiscard]] float empty_collapsed_height(const Metrics& metrics) noexcept;

// GBT-16: the narrowest width from `normal` to `full` at which the collapsed rows hide nothing; `full` when none does.
// `metrics.panel_width` is ignored; `normal` above `full` reads as `full`. Whole pixels above `normal`.
[[nodiscard]] float content_width(const std::vector<Group>& groups, Metrics metrics, float normal, float full);

// GBT-25 (legacy #10296): the headings when the narrow (class) groups of `fine` do not all fit and the tray falls back to
// `broad`: start from `broad` and break out the narrow groups, the largest first and the earlier of `fine` on a tie, each
// one only while the layout gets no worse than with `broad`. A broken-out group stands before the broad group that held
// its choices; what is left of that group stays under its broad header.
// Whether two headers read the same but for case and a final "s": such a class is not worth a header of its own.
[[nodiscard]] bool headers_read_alike(std::string_view left, std::string_view right) noexcept;
// Collapsed: no more choices hidden by the two rows.
[[nodiscard]] std::vector<Group> break_out_collapsed(const std::vector<Group>& broad, const std::vector<Group>& fine,
    const Metrics& metrics);
// Expanded, the owner's rule for Other (legacy #10296): keep as many categories as the rows allow, the narrow groups of `fine`
// first (the largest first, the earlier of `fine` on a tie), then what is left of each broad group (the largest first); the
// choices that do not fit even under their broad heading go to Other. A narrow group stays a heading even when its broad
// group does not fit as a whole. Never more in Other or lost than with `broad`, no smaller entry size, and still within
// `available_height` when `broad` is. The groups it returns are pinned: fit_to_height on them gives the same rows.
[[nodiscard]] std::vector<Group> break_out_expanded(const std::vector<Group>& broad, const std::vector<Group>& fine,
    const Metrics& full, const Metrics& compact, const PackOptions& options, float available_height);

// GBT-24: the widest the replacing tray may be. A bar whose slot box, from `left` and `width` wide, runs on past
// `card_middle` (the middle of the planet information card) is drawn out under the card: the tray ends `gap` before
// `card_left`, the leftmost the card draws. A bar that ends before the card's middle keeps its whole width, as does a
// card that starts at or before the tray.
[[nodiscard]] float width_beside_card(float left, float width, float card_left, float card_middle, float gap) noexcept;

// GBT-17: the box of the production slots the tray covers: the slots whose size is within `tolerance` (a share) of the
// template slot's. A mod's extra small slots beside the grid do not move the tray. None when no slot matches.
[[nodiscard]] std::optional<Box> slot_grid(std::span<const Box> slots, float width, float height, float tolerance = 0.25F);

struct RidingPlan final {
    std::vector<std::size_t> members;  // indices into the candidates, ascending
    float dy{};                        // pixels they move, 0 or less (up)
    std::vector<Box> art;              // authored areas of the bar's art that move with them
};

// GBT-18: the controls above the bar that ride on the tray. `candidates` are the authored boxes of the bar's other
// controls (screen pixels, y down). One counts when it lies above the slot grid and its centre is inside the tray's
// width. The group is every such control that `covered` (the tray with its queue strip) reaches, plus those the moved
// group would then reach; it moves up as one rigid group until its lowest member's bottom edge sits on `covered`'s top.
// `art` is the authored area of each band of members (members whose vertical spans meet), widened by `margin`; a band
// wider than most of the tray (a status row) takes the tray's whole width. With `art` (the bar's picture) a narrower band also takes the art's own ends: each side grows while the picture goes on in
// the band's upper part, by less than the band's height; a plate that goes on past that keeps the side as it was.
class BarPicture {
public:
    [[nodiscard]] virtual bool solid(float x, float y) const = 0; // whether the picture is solid at a screen point
protected:
    ~BarPicture() = default;
};
// With `beside_reach` above 0 (GBT-29) the row moves whole: when one control inside the tray's width has to ride, all of them
// above the slots do, whatever their height; one that stands in a member's row but outside that width rides too when no more
// than `beside_reach` lies between the two; and that band reaches to the plate's own ends, however wide it is.
[[nodiscard]] RidingPlan plan_riding(std::span<const Box> candidates, const Box& grid, const Box& covered, float margin,
    float view_top = 0.0F, const BarPicture* art = nullptr, float beside_reach = 0.0F);

// GBT-28: a row of the bar's controls that the bar's own two queues stand on either side of.
struct RowBetweenQueues final {
    Box row;     // the box around the row's controls
    float gap{}; // what the tray's queue strip leaves free in its middle, so that its two halves stand beside the row
};
// The least room for one of the strip's fourteen places beside such a row, reference units (a project value).
inline constexpr float least_queue_pitch = 24.0F;

// GBT-28: `candidates` as for plan_riding, `tray` the box the tray takes without rising above the slots; `space` and
// `ground` the authored boxes of the bar's queue slots. The row is every control above the tray with its centre inside
// the tray's width that reaches down past the top of the queue slots. None when there is no such control, when one of
// them stands over, under or outside the queues instead of between the two, or when less than `least_pitch` pixels
// would be left for each place of the strip. `margin` stays free at each side of the row and, with `art` (the bar's
// picture), so do the ends of the plate it stands on, found as plan_riding finds them.
[[nodiscard]] std::optional<RowBetweenQueues> row_between_queues(std::span<const Box> candidates, const Box& tray,
    std::span<const Box> space, std::span<const Box> ground, float margin, float least_pitch,
    const BarPicture* art = nullptr, bool stacked = true);

// GBT-29: the row of controls that stands on the bar's own plate between the slot grid and the queue slots above it: every
// control above the tray with its centre inside the tray's width. None when there is none, or when one of them reaches
// up past the lower edge of the queue slots (`queues`, both lanes): then the row is not under the queues.
[[nodiscard]] std::optional<Box> row_under_queues(std::span<const Box> candidates, const Box& tray, std::span<const Box> queues);

// GBT-28, GBT-29: how far (0 or less) a row that keeps its place in the bar goes up for the tray's panel, whose top edge
// is `panel_top`, and its handle, which reaches up to `handle_top` (`panel_top` without one). The handle may reach into
// the `margin` of art under the row; a row that has to move clears the whole handle.
[[nodiscard]] float row_rise(const Box& row, float panel_top, float handle_top, float margin) noexcept;

// GBT-18: how far a single control (the planet info button) moves up (0 or more) to clear every box of `obstacles` it
// meets, with `gap` kept between; never past `view_top`.
[[nodiscard]] float lift_clear(const Box& control, std::span<const Box> obstacles, float gap, float view_top = 0.0F);

} // namespace eawr::presentation::ui::build_tray
