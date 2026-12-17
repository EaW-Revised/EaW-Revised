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
[[nodiscard]] RidingPlan plan_riding(std::span<const Box> candidates, const Box& grid, const Box& covered, float margin,
    float view_top = 0.0F, const BarPicture* art = nullptr);

// GBT-18: how far a single control (the planet info button) moves up (0 or more) to clear every box of `obstacles` it
// meets, with `gap` kept between; never past `view_top`.
[[nodiscard]] float lift_clear(const Box& control, std::span<const Box> obstacles, float gap, float view_top = 0.0F);

} // namespace eawr::presentation::ui::build_tray
