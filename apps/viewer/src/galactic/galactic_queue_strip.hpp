#pragma once
#include "galactic_mode.hpp"
#include "planet_hud.hpp"
#include "eawr/presentation/ui/build_tray_files.hpp"
#include "eawr/presentation/ui/build_tray_queue.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
class EawrHudButton;
class EawrHudText;
class EawrBuildQueueDial;

// The build tray's queue strip (docs/ui/galactic-build-tray.md, GBT-19 to GBT-23): five or seven slots per lane on
// the tray's top edge, in place of the bar's own queue slots while the tray replaces the bar. A slot is a copy of the
// bar's queue button (the mod's art, dial and sounds) scaled to fit. On the extended strip consecutive equals share a slot
// with a count, and the seventh slot counts what does not fit. Presentation only: a right-click sends the bar's own
// cancel order for one entry.
class GalacticQueueStrip final {
public:
    // Where the tray stands, in the command bar's coordinates (the tray layer's).
    struct Place final {
        float left{}, right{};  // the tray's span
        float edge{};           // the first pixel row of the tray's top border: the strip stands on it
        float centre_gap{};     // kept free in the middle for the tray's handle tab
        bool bordered{};        // the bar draws a border line along its top, which the tray draws on its own edge
        bool stacked{};
    };

    GalacticQueueStrip();
    ~GalacticQueueStrip();
    GalacticQueueStrip(const GalacticQueueStrip&) = delete;
    GalacticQueueStrip& operator=(const GalacticQueueStrip&) = delete;

    // Draws the strip on `place`, under `layer` (the tray's own HUD layer). Call it on every HUD update while the tray
    // replaces the bar. Returns the height the strip takes above `place.edge`, pixels.
    float place(GalacticMode::State& state, godot::Control& layer, const presentation::ui::build_tray::TrayLayout& layout,
        const Place& place);
    // Once per HUD update, after any `place`: a strip nobody placed in this update goes away and the bar's queue slots
    // come back.
    void end_update(GalacticMode::State& state);
    [[nodiscard]] bool active() const { return active_; }
    // The height of the last placed strip (0 while there is none).
    [[nodiscard]] float height() const { return active_ ? height_ : 0.0F; }
    // The queued entry the slot under `control` stands for (the one a right-click would remove), for the shared queue
    // hover. Valid until the next call; none over the "+N" slot or any other control.
    [[nodiscard]] const viewer::galactic::QueueComponent* row_under(GalacticMode::State& state, const godot::Control* control);
    struct Overflow {
        std::vector<std::pair<sim::galactic::TypeId, std::size_t>> counts;
        std::uint64_t planet{}, build_id{};
        sim::galactic::TypeId type{};
        std::optional<std::int64_t> price;
        bool cancellable{};
        bool operator==(const Overflow&) const = default;
    };
    // GBT-21: what stands behind the "+N" slot under `control` (type and count, first seen first), for its hover card.
    // Empty over any other control or when "+N" is gone.
    [[nodiscard]] const Overflow* overflow_under(const godot::Control* control) const;
    // The slot standing for the queued entry `build_id` (a story arrow on a hidden bar queue slot points there), or none.
    [[nodiscard]] godot::Control* slot_holding(std::uint64_t build_id) const;
    // The pointer is over a slot or a mod's queue panel.
    [[nodiscard]] bool holds(godot::Vector2 point) const;
    [[nodiscard]] std::string report_json() const;

private:
    struct Slot final {
        EawrHudButton* button{};
        EawrBuildQueueDial* dial{};
        EawrHudText* percent{};
        EawrHudText* count{};
        godot::TextureRect* shadow{};
        godot::Label* more_shadow{};
        std::string component;  // the bar queue component this slot copies
        // What it shows: nothing, one stack, or "+N".
        bool shown{};
        presentation::ui::build_tray::QueuePress pressed;
        Overflow overflow;
        std::size_t hidden{};
        std::size_t stacked{};
        std::vector<std::uint64_t> build_ids;
        viewer::galactic::QueueComponent front;  // the stack's first entry: its icon, dial and percentage
        float scale{1.0F};
        godot::Rect2 box;  // the shown icon in the layer's coordinates
        std::vector<std::uint8_t> shadow_key;
    };

    // All the strip's art and slot sizes depend on.
    struct ArtKey final {
        std::uint64_t bar{};
        std::optional<std::uint32_t> alternate;
        presentation::ui::ShellPlacement placement;
        float left{}, right{}, edge{}, gap{};
        bool bordered{}, stacked{};
        godot::Vector2 view;
        friend bool operator==(const ArtKey&, const ArtKey&) = default;
    };
    // What the bar shows under its queue places, read once for a bar and faceplate.
    struct Lights final {
        std::optional<std::uint32_t> alternate;
        std::array<std::vector<presentation::ui::build_tray::QueueLightCell>, 2> cells;  // the cells of a lane, mirrored or not
        std::array<float, 2> rail{};
    };
    struct HoverKey final {
        const void* publication{};
        std::uint64_t facts{}, fills{};
        const void* button{};
        friend bool operator==(const HoverKey&, const HoverKey&) = default;
    };

    void build(GalacticMode::State& state, godot::Control& layer);
    void release();
    void clear_art();
    // Gives the art its order, back to front as it was made (HCB-09a), once all of it is there.
    void order_art();
    void arrange(GalacticMode::State& state, const presentation::ui::build_tray::TrayLayout& layout, const Place& place);
    // The mod's own queue panels (GBT-23), or the bar's queue lights; returns the slot centres' height above the edge.
    [[nodiscard]] float draw_art(GalacticMode::State& state, const presentation::ui::build_tray::TrayLayout& layout,
        const Place& place, const presentation::ui::build_tray::QueueStripRow& row, float native);
    // The slots' icons, dials and texts for what is queued now.
    void fill(GalacticMode::State& state, const Place& place);
    // An icon's alpha at a drawn size, read once.
    [[nodiscard]] const std::vector<std::uint8_t>* icon_alpha(const godot::Ref<godot::Texture2D>& icon, int width, int height);
    void draw_shadows(GalacticMode::State& state);
    void follow_bar(GalacticMode::State& state);
    void cancel(GalacticMode::State& state, std::size_t lane, std::size_t index);

    godot::Control* root_{};
    godot::Control* art_{};
    std::array<godot::Control*, 2> panels_{};  // the pointer blocks over a mod's queue panels
    std::array<std::array<Slot, presentation::ui::build_tray::queue_strip_slots>, 2> slots_;  // [space, ground]
    std::vector<godot::RID> items_;
    godot::Ref<godot::CanvasItemMaterial> additive_;
    GalacticMode::State* state_{};
    std::uint64_t built_for_{};
    std::optional<ArtKey> art_key_;
    std::optional<presentation::ui::build_tray::QueueStripRow> row_;  // none: no room for the strip
    float centre_up_{};  // the slot centres' height above the edge
    std::optional<Lights> lights_;
    std::uint64_t planet_{};
    std::array<std::vector<viewer::galactic::ProductionItem>, 2> content_;  // the queues the slots show, [space, ground]
    std::map<std::tuple<std::uint64_t, int, int>, std::vector<std::uint8_t>> icon_alpha_;
    std::uint64_t art_builds_{}, bar_art_reads_{}, fills_{};
    bool placed_{};
    bool active_{};
    float height_{};
    float edge_{};
    std::string art_source_;  // panel, lights or none, for the report
    std::array<float, 2> rail_{};  // how high in its cells each lane's art shows, 0 none to 1; for the report
    std::vector<godot::Rect2> behind_, shadow_probe_;  // the interface elements a slot can lie over, layer coordinates
    std::uint64_t behind_msec_{};
    bool shadows_stale_{};
    viewer::galactic::QueueComponent hover_row_;
    std::optional<HoverKey> hover_key_;
    bool hover_found_{};
    std::uint64_t cancels_{};
};

} // namespace eawr::presentation::godot_backend
