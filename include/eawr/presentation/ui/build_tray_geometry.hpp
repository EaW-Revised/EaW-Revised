#pragma once

#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/build_tray_model.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// Galactic build tray geometry (docs/ui/galactic-build-tray.md, GBT-02, GBT-03, GBT-06). Engine-free and
// presentation only: it turns the packed rows of the grouping model into rectangles for the panel, the
// group headers, the entries and the dividers, and counts what the bar omits for the handle. It never
// changes the choice list or the bar's own mapping.
namespace eawr::presentation::ui::build_tray {

struct Box final {
    float x{}, y{}, width{}, height{};
    [[nodiscard]] float right() const noexcept { return x + width; }
    [[nodiscard]] float bottom() const noexcept { return y + height; }
    friend bool operator==(const Box&, const Box&) = default;
};

struct PlacedEntry final {
    std::size_t choice{};  // index into the choice list
    Box box;
};

struct PlacedHeader final {
    std::size_t group{};   // index into Packed::groups
    Box box;
};

struct TrayGeometry final {
    Box panel;
    std::vector<PlacedEntry> entries;
    std::vector<PlacedHeader> headers;
    // Zero width: centred on the gap between two groups of one row, the full height of the row. The
    // caller sets the width from its divider texture.
    std::vector<Box> dividers;
};

// GBT-06: the panel's left edge is `left`, its bottom edge sits on `bottom` and it grows upward. Rows are
// placed top to bottom in the order of `packed.rows`; `metrics` must be the ones the rows were packed with.
[[nodiscard]] TrayGeometry place(const Packed& packed, const Metrics& metrics, float left, float bottom);

// GBT-02: the number of choices the bar omits, which the handle shows. `slots` is the bar's slot mapping
// (one entry per slot, holding the choice it shows or nothing); `choice_count` the length of the choice list.
// The bar never shows a choice twice, so this is the list length minus the slots in use.
[[nodiscard]] std::size_t omitted_by_bar(std::size_t choice_count,
    std::span<const std::optional<std::size_t>> slots) noexcept;

// GBT-14 (owner pick B, 2026-11-19): how far a production queue strip (the space or the land one) moves up, in
// pixels (0 or more), so that neither the open tray nor the handle covers it. `strip` is the strip's box where the bar
// puts it; `panel` the open tray (none while it is closed); `handle` the handle (none when it is not shown); `gap` the
// space kept between the strip and what it clears. A strip that meets neither stays where it is. A strip the open tray
// would cover moves above the tray's top; a strip that would cover the handle moves above the handle's top. The strip
// never moves past the top of the view (`view_top`).
// GBT-06 (#7952): the widest the open tray may be when its left edge is `left` (pixels): `share` of the view's width
// `view`, never past the view's right edge, and never into the planet info card, whose left edge is `clear_from` (none
// when the mod has no card; a card that starts left of the tray does not limit it). Never negative.
[[nodiscard]] float widest_panel(float view, float left, float share, std::optional<float> clear_from) noexcept;

// GBT-10 (#7952): the pieces a backdrop band is drawn in: `target` (left x, width) cut into pieces of at most `span` (the
// sampled span's width), left to right; each piece shows the sampled span from its start, so the art repeats and never
// reaches past what was sampled. A span under one pixel is not repeated: the band is one piece, the sample stretched.
// Empty when either width is not positive.
struct BandPiece final {
    float x{}, width{};
};
[[nodiscard]] std::vector<BandPiece> band_pieces(float target_x, float target_width, float span);
// The same cut counted from the END of the target (#10058): each piece but the first is `span` long and the first, which may
// be shorter, starts at `target_x`; returned in target order. A repeating pattern drawn upward from the bar's top edge keeps
// a whole tile against the bar and loses only part of the topmost one.
[[nodiscard]] std::vector<BandPiece> band_pieces_from_end(float target_x, float target_width, float span);

[[nodiscard]] float queue_strip_lift(const Box& strip, const std::optional<Box>& panel, const std::optional<Box>& handle,
    float gap, float view_top = 0.0F) noexcept;

// GBT-10, Back_Source Bar: the texture coordinates a shell mesh gives a point, as the affine map of the
// triangle that holds the point. The panel's back and frame are drawn with these coordinates, so they show the
// bar's own art and colour from the same shell data the bar is drawn from.
struct UvMap final {
    double x0{}, y0{};          // the sampled point, shell units (y up)
    double u0{}, v0{};          // its texture coordinates
    double du_dx{}, du_dy{}, dv_dx{}, dv_dy{};
    // The extent of the triangle the map is from (shell units, y up). The map holds only there: past it the same texture
    // coordinates run into other art of the sheet (#7952), so a caller samples inside it. The box of the one triangle
    // stands for the quad it is half of, which holds when its sibling triangle shares the same map (a flat-mapped quad).
    double x_min{}, x_max{}, y_min{}, y_max{};
    [[nodiscard]] std::pair<double, double> at(double x, double y) const noexcept {
        return {u0 + du_dx * (x - x0) + du_dy * (y - y0), v0 + dv_dx * (x - x0) + dv_dy * (y - y0)};
    }
};

// The map of the first triangle of `triangles` that holds (`x`, `y`) (shell units, y up; edges count); none when
// no triangle holds it or each that does is degenerate.
[[nodiscard]] std::optional<UvMap> uv_map_at(std::span<const data::ui::ShellTriangle> triangles, double x, double y) noexcept;

// GBT-10, GBT-18, GBT-23: the draw index of picture `layer` of `layers` that lie on one control, back to front. Each has an
// index of its own, below every child node of the control (a node's draw index is its child index, from 0): the engine sorts
// siblings by that index alone and, above 16 of them, leaves equal ones in any order (HCB-09a in
// docs/behaviour/hud-command-bar.md). A mod's bar decides how many layers there are.
[[nodiscard]] constexpr int layer_draw_index(const std::size_t layer, const std::size_t layers) noexcept {
    return static_cast<int>(layer) - static_cast<int>(layers);
}

} // namespace eawr::presentation::ui::build_tray
