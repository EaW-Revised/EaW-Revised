#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"

// The tactical space HUD shell in Godot (ticket P2-20a, #83; docs/ui/ui-layer.md
// sections 1.3, 3.3 and 3.4). The engine-free presentation::ui::HudShell says
// what to draw; this draws it on a canvas layer over the 3D view:
//
// - the shell art (faceplate, help droid) as textured canvas triangles with
//   their repeating UVs, MeshAlpha alpha-blended and the radar's MeshAdditive
//   scan lines added, farthest first;
// - the options button as a state-textured button (it counts presses and runs
//   the options handler, the in-game menu);
// - the time panel: help and holocron as inert normal-state art, pause and
//   fast forward as toggle buttons (#459, docs/behaviour/tactical-time-controls.md);
// - the battle overlay (#453, #459): the win/lose message, the pause banner and
//   the end panel (battle_overlay.hpp);
// Button art is drawn at its texture's size around the component's bone
// (HudShell button_quad), as the original does, not stretched to its mesh.
// - the planet name in its component font (UI-F1 size, GDI text cell, outline).
//
// The root is an EawrUiHitMask whose hit test is HudViewModel::hit_test_screen
// (UI-I2), so the pointer stops only on component rects and opaque faceplate
// texels. Placement follows UI-L1/UI-L2 for the viewport's current size, so a
// resize re-lays the HUD out.

#include "ui/ability_buttons_view.hpp"
#include "ui/battle_overlay.hpp"
#include "eawr/presentation/ui/reinforcement_release.hpp"
#include "ui/font_provider.hpp"
#include "ui/hero_tray_view.hpp"
#include "ui/input_routing.hpp"
#include "ui/kit.hpp"
#include "ui/minimap_view.hpp"
#include "ui/production_view.hpp"
#include "ui/objective_panel.hpp"
#include "ui/unit_cards_view.hpp"

#include "eawr/presentation/ui/hud.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/shell_art_edit.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"
#include "eawr/presentation/ui/team_dock.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/presentation/ui/retreat_button.hpp"
#include "eawr/presentation/ui/superweapon_switch.hpp"
#include "eawr/presentation/ui/superlaser_switch.hpp"
#include "eawr/presentation/ui/special_weapon.hpp"
#include "eawr/vfs/vfs_fwd.hpp"
#include "bink_movie.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture_button.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data {
class Catalog;
}

namespace eawr::presentation::godot_backend {

// The HUD's drawing surface: shell art, then the options button and the planet
// name as children. It covers the viewport and ignores the pointer; the
// EawrUiHitMask above it decides where the HUD stops input.
class EawrTacticalHud final : public godot::Control {
    GDCLASS(EawrTacticalHud, godot::Control)

public:
    struct Mesh final {
        presentation::ui::ShellBlend blend{presentation::ui::ShellBlend::alpha};
        godot::Ref<godot::Texture2D> texture;
        std::vector<data::ui::ShellTriangle> triangles;
        // An authored _ALT<n> mesh is drawn only while set_alternate() holds n.
        std::optional<std::uint32_t> alternate;
        // MeshAlphaScroll (#9689): the first UV moves by effect time x this rate; (0, 0) draws the mesh unscrolled.
        std::array<float, 2> uv_scroll_rate{0.0F, 0.0F};
    };
    struct Setup final {
        presentation::ui::LayoutRules rules{presentation::ui::LayoutRules::aspect_correct};
        presentation::ui::HudViewModel view;
        std::vector<Mesh> meshes;
        // The options button's quad in shell units (button_quad).
        std::optional<data::ui::ReferenceRect> options_quad;
        // Its interactive rect: the component's mesh extent, the same rect the
        // hit mask (HudViewModel) holds; FoC picks the mesh, not the art.
        std::optional<data::ui::ReferenceRect> options_hit;
        struct Art final {
            godot::Ref<godot::Texture2D> texture;
            data::ui::ReferenceRect quad;
        };
        std::vector<Art> panel;
        // #459: the pause and fast-forward buttons, placed like the options button.
        struct Placed final {
            godot::TextureButton* button{};
            data::ui::ReferenceRect quad;
            data::ui::ReferenceRect hit;
        };
        std::vector<Placed> time_buttons;
        std::optional<presentation::ui::HudShellText> planet;
        godot::String planet_text;
        // The planet name's face (UI-F3) and its GDI text cell at a glyph
        // height; the size follows the layout (UI-F1).
        godot::Ref<godot::Font> planet_font;
        std::function<presentation::ui::TextCell(std::int32_t glyph_height)> planet_cell;
    };

    EawrTacticalHud();
    ~EawrTacticalHud() override;
    // Takes the model; `options` (already carrying its textures) becomes a child.
    void setup(Setup setup, godot::TextureButton* options);
    void _notification(int what);
    void _draw() override;

    [[nodiscard]] presentation::ui::ReferenceSpace space() const;
    [[nodiscard]] presentation::ui::ShellPlacement placement() const;
    [[nodiscard]] bool hit(double x, double y) const;
    [[nodiscard]] godot::TextureButton* options_button() const { return options_; }
    [[nodiscard]] godot::Rect2 planet_rect() const { return planet_rect_; }
    [[nodiscard]] int planet_pixels() const { return planet_pixels_; }
    // Runs `probe` once, on the first frame after the HUD is laid out.
    void set_probe(std::function<void()> probe);
    // Loading-only work; callback returns true when complete and is discarded.
    void set_movie_warmup(std::function<bool()> warmup);
    // The shell's alternate index: meshes with an _ALT<n> suffix show only when n matches (none when unset).
    // `alpha` tints those meshes (the unseen-contents dimming of the focused diorama).
    void set_alternate(std::optional<std::uint32_t> index, float alpha = 1.0F);
    [[nodiscard]] std::optional<std::uint32_t> alternate() const { return alternate_; }
    // The shell meshes as drawn (an opaque mesh's texture already without its gloss alpha), for art drawn to match.
    [[nodiscard]] const std::vector<Mesh>& meshes() const { return setup_.meshes; }
    // The HUD's MeshAlphaScroll clock (seconds), and a material that scrolls a copy of a scrolling mesh's art as the shell
    // does: a caller that draws that art again (the build tray's back) keeps its own materials and sets
    // `eawr_effect_time` to effect_time() each frame, so the copy moves in step with the bar (#10058).
    [[nodiscard]] double effect_time() const { return effect_time_; }
    [[nodiscard]] godot::Ref<godot::ShaderMaterial> make_scroll_material(const std::array<float, 2>& rate);
    // Replaces the geometry of mesh `index` (its position in setup().meshes) and redraws that mesh alone: the shell clip
    // that moves a bone's art (#9289). A shell-unit triangle list like Mesh::triangles; an index out of range is ignored.
    void set_mesh_triangles(std::size_t index, std::vector<data::ui::ShellTriangle> triangles);
    // Areas (shell units) where the shell's art is not drawn and the HUD does not take the pointer: the galactic build
    // tray's narrowed bar plate and the art that moves with the controls riding on it (GBT-18). meshes() stays whole.
    void set_art_holes(std::vector<presentation::ui::ShellRect> holes);
    [[nodiscard]] const std::vector<presentation::ui::ShellRect>& art_holes() const { return art_holes_; }
    // The shell as authored, art holes aside (screen pixels): whether it takes the pointer there, and whether its picture
    // is solid there. The build tray asks both about the art it moved.
    [[nodiscard]] bool authored_hit(double x, double y) const;
    [[nodiscard]] bool authored_art_solid(double x, double y) const;
    // A caller's placement of its own shell-unit controls: run now and after every relayout with the placement and the
    // reference space (the Death Star readout, which has no button of its own).
    using LayoutHook = std::function<void(const presentation::ui::ShellPlacement&, const presentation::ui::ReferenceSpace&)>;
    void set_layout_hook(LayoutHook hook);

protected:
    static void _bind_methods() {}

private:
    void relayout();
    void draw_mesh(std::size_t index, const presentation::ui::ShellPlacement& shell);
    void update_processing();
    void advance_effect_time(double delta);

    Setup setup_;
    godot::TextureButton* options_{};
    std::vector<godot::RID> items_;
    godot::RID panel_item_;
    godot::Ref<godot::Material> additive_;
    // MeshAlphaScroll: one material per scrolling mesh, sharing a single shader.
    std::vector<godot::Ref<godot::ShaderMaterial>> scroll_materials_;
    godot::Ref<godot::Shader> scroll_shader_;
    // Seconds on the HUD's own clock (MeshAlphaScroll's TIME), wrapped at the retail effect clock's 28800 s.
    double effect_time_{};
    KitText planet_;
    godot::Rect2 planet_rect_;
    int planet_pixels_{};
    godot::Vector2 laid_out_{-1.0F, -1.0F};
    std::optional<std::uint32_t> alternate_;
    float alternate_alpha_{1.0F};
    std::function<void()> probe_;
    std::function<bool()> movie_warmup_;
    LayoutHook layout_hook_;
    std::vector<presentation::ui::ShellRect> art_holes_;
};

// Owns the HUD: loads the shell, its textures, fonts and the planet name from
// the mounted game (and mod) data and builds the node tree.
class TacticalHud final {
public:
    struct Options final {
        presentation::ui::HudFaction faction{presentation::ui::HudFaction::rebel};
        presentation::ui::LayoutRules rules{presentation::ui::LayoutRules::aspect_correct};
        // The UI-05 font cache (the viewer mounts out/fonts), and how its directory was chosen.
        presentation::ui::FontCache font_cache;
        std::string font_cache_source;
        std::string language{"ENGLISH"};
        // --eawr-hud-probe: once laid out, pushes left clicks at named points
        // through the viewport (GUI first, then the world, UI-I1) and reports
        // where each one went.
        bool probe{};
        bool land_radar{};
        bool bombardment{};
    };

    explicit TacticalHud(Options options);
    ~TacticalHud();
    TacticalHud(const TacticalHud&) = delete;
    TacticalHud& operator=(const TacticalHud&) = delete;

    // Loads the data and adds the HUD (a CanvasLayer) under `parent`. `objects`
    // and `context_name` (the map's root field 0x09) name the planet; either may
    // be absent. The unit cards (#425) keep reading `objects` (Icon_Name, Text_ID),
    // so a given catalogue must outlive the HUD. A false return means the shell itself could not be read;
    // failure() says why and nothing was added. Missing parts, textures and
    // fonts are diagnosed and drawn without.
    [[nodiscard]] bool build(const vfs::Vfs& filesystem, const data::Catalog* objects,
                             const std::optional<std::string>& context_name, godot::Node& parent);
    using BuildQueue = std::function<void(std::function<bool()>)>;
    void build_in_steps(const vfs::Vfs& filesystem, const data::Catalog* objects,
                        const std::optional<std::string>& context_name, godot::Node& parent,
                        BuildQueue enqueue, std::function<void()> yield_frame, std::function<bool()> on_failure);

    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    [[nodiscard]] const std::string& failure() const noexcept;
    [[nodiscard]] int options_presses() const noexcept;
    [[nodiscard]] EawrTacticalHud* hud() const noexcept;
    void prepare_command_bar_movie(const vfs::Vfs&, std::string_view movie, BinkSourceFactory decoder_factory,
        std::function<void(std::string, std::string, std::string)> failure_sink);
    [[nodiscard]] bool play_command_bar_movie(std::string_view speech);
    // WST-48: a story's command-bar movie (the speaker's hologram) in the same slot; it replaces the slot's movie.
    void play_story_movie(const vfs::Vfs&, std::string_view movie, bool loop, BinkSourceFactory decoder_factory,
        std::function<void(std::string, std::string, std::string)> failure_sink);
    void stop_story_movie();
    void service_command_bar_movie(bool speech_present, bool paused);
    [[nodiscard]] bool command_bar_movie_playing() const;
    [[nodiscard]] bool command_bar_movie_active() const;
    [[nodiscard]] std::string_view command_bar_movie_speech() const;
    void write_command_bar_movie_report(std::ostream&) const;
    [[nodiscard]] std::string localized_text(std::string_view key, std::string_view fallback) const;
    // WGUI-115: queues a script's Game_Message as urgent advisor text: the key's localized text, or the key itself when the text
    // files have no entry for it.
    void advisor_message(std::string_view key);
    // Runs the advisor popup for one frame; true when a new line's popup opened, for its sound. `seconds_per_character` is
    // GameConstants Advisor_Hint_Duration.
    [[nodiscard]] bool service_advisor(double seconds, double seconds_per_character);
    // The host saw `event` reach the world (it passed the GUI and the policy).
    void world_input(const godot::Ref<godot::InputEvent>& event);
    // #425: the command bar's unit cards; null before build() or when the shell has no card slots.
    [[nodiscard]] EawrUnitCards* unit_cards() const noexcept;
    // #944 (WHE-44): the battle hero tray, drawn in the two hero frame shells; null before build() or when
    // the shell data has no hero frame. It hides with the command bar. The icons are the model's roster
    // (presentation::ui::collect_heroes) resolved for drawing; the HUD redraws only when they change.
    [[nodiscard]] EawrHeroTray* hero_tray() const noexcept;
    void set_hero_tray(std::vector<EawrHeroTray::Icon> friendly, std::vector<EawrHeroTray::Icon> hostile);
    // WSU-33, WSU-55: world group text shares the command bar's cached font provider.
    [[nodiscard]] godot::Ref<godot::Font> world_group_font(bool squadron) const;
    // WGP-207: how a story's screen text rows look, from the command bar's tutorial text components (the text component's
    // font, outline and height, the backing component's width, blank texture and colour). Empty before build() or when
    // the data lacks either component.
    struct StoryTextLook final {
        godot::Ref<godot::Font> font;
        presentation::ui::ResolvedFont face;
        bool outline{};
        double line_height{};
        double back_width{};
        double text_offset_x{}, text_offset_y{}; // the text component's Text_Offset, y up
        godot::Ref<godot::Texture2D> back; // null: no blank texture; a plain dark panel stands in
        godot::Color back_colour{1, 1, 1, 1};
    };
    [[nodiscard]] const std::optional<StoryTextLook>& story_text_look() const noexcept;
    // WGP-209..212: how the story's objective list looks, from the command bar's objective components (back, header text,
    // text and icon). Distances are reference units. Empty before build() or when the data lacks one of the four.
    struct ObjectivePanelLook final {
        double anchor_x{}, anchor_y{};                 // the back's default offset
        std::optional<std::array<double, 2>> wide_anchor; // the back's widescreen default offset, when authored
        double width{}, pad_x{}, pad_y{};              // the back's width and offset
        double header_row{}, header_gap{};             // the header text's height and width
        double row{};                                  // the text's height
        std::size_t wrap{};                            // the text's width: the row limit in characters
        double icon{};                                 // the icon's width
        godot::Ref<godot::Font> header_font, text_font;
        presentation::ui::ResolvedFont header_face, text_face;
        bool header_outline{}, text_outline{};
        godot::Color header_colour{1, 1, 1, 1}, failed_colour{1, 0, 0, 1}, text_colour{1, 1, 1, 1}, complete_colour{0.5F, 0.5F, 0.5F, 1};
        godot::Ref<godot::Texture2D> back;             // null: a plain panel of the back's colour stands in
        godot::Color back_colour{1, 1, 1, 1};
        godot::Ref<godot::Texture2D> divider, complete_icon, failed_icon; // null: not drawn
    };
    [[nodiscard]] const std::optional<ObjectivePanelLook>& objective_panel_look() const noexcept;
    // WGP-212: the holocron button; disabled while the story has no objectives. A click runs the handler.
    void set_story_arc_handler(std::function<void()> handler);
    void set_story_arc_enabled(bool enabled);
    // #530: the build queue, the credits and the reinforcement pane; null before build() or when
    // the shell has none of them.
    [[nodiscard]] EawrProductionPanel* production() const noexcept;
    // #9404: the Mission Objectives panel; null before build() or when the data lacks the three objective components.
    [[nodiscard]] EawrObjectivePanel* objectives() const noexcept;
    // The panel's primary line for a campaign battle: its master-text key (presentation::ui::objective_primary_key)
    // resolved here, numbered "1. <text>" under the localized header. Empty text clears the panel.
    void set_objective(std::string_view text_key);
    // #530 PU-62: a type's Tactical_Build_Cost_Multiplayer from the object catalog, for a build
    // button whose type the session does not build (price 0 in the menu).
    [[nodiscard]] std::optional<std::int64_t> listed_build_cost(const std::string& type) const;
    // The selection's cards (unit_cards.hpp) to draw; the HUD redraws only when they change.
    void set_unit_cards(const presentation::ui::CardLayout& layout, std::span<const presentation::ui::CardUnit> units);
    // #454 (docs/behaviour/foc-ability-buttons.md): the ability buttons and the cards' ability marks;
    // null before build() or when the shell has no ability buttons.
    [[nodiscard]] EawrAbilityButtons* ability_buttons() const noexcept;
    [[nodiscard]] const std::string& ability_button_icon(const std::string& type, std::uint32_t ability);
    void set_ability_bar(const presentation::ui::AbilityBar& bar);
    [[nodiscard]] bool team_dock_hovered() const;
    // The multiplayer roster strip and its P panel (presentation/ui/mp_roster.hpp). False when no layered
    // Data/XML/RevisedMpRoster.xml (or a disabled one) exists, or the mounted skin lacks the entry template.
    [[nodiscard]] bool mp_roster_available() const;
    // Draws the rows (empty hides it). `shown` is the interface switch: the roster hides with the rest of the shell.
    void set_mp_roster(std::span<const presentation::ui::mp_roster::Row> rows, bool panel_open, bool shown);
    // Report path: what the roster drew last (rows, panel, placement, candidate used).
    [[nodiscard]] std::string mp_roster_report_json() const;
    void set_team_dock(const presentation::ui::TeamResearchView& view,
        std::span<const sim::tactical::UpgradeProfile> upgrades,
        const std::map<sim::tactical::TypeId, std::string>& names);
    void set_world_hover(const std::optional<std::pair<std::uint64_t, std::string>>& hovered);
    void set_production_hover(const EawrProductionPanel::Hover* hovered);
    void set_ability_hover(const std::string& type, std::uint32_t ability, std::size_t component);
    // #455 (docs/behaviour/foc-minimap.md): the command bar's minimap; null before build() or when the
    // shell has no radar mesh. Each frame the live battle hands it what the local player sees; the
    // blips and the camera outline follow every frame, the fog layer a few rows a frame (MM-04).
    [[nodiscard]] EawrMinimap* minimap() const noexcept;
    struct MinimapView final {
        presentation::ui::MinimapExtents extents;
        std::vector<presentation::ui::MinimapUnit> units;
        std::vector<presentation::ui::MinimapMemory> memories;
        std::vector<presentation::ui::MinimapHazard> hazards;
        std::vector<presentation::ui::MinimapBlip> backgrounds;
        struct RadarWarning final { double x{}; double y{}; double age{}; };
        std::vector<RadarWarning> warnings;
        std::optional<std::array<std::array<double, 2>, 4>> ground; // MM-09, source X/Y
        std::vector<presentation::ui::MinimapRevealer> revealers;
        // #494: the local player's fog cells; when set, the fog layer reads them, not `revealers`.
        std::optional<presentation::ui::MinimapFogCells> cells;
        bool fog{true};
    };
    void set_minimap(const MinimapView& view);
    [[nodiscard]] presentation::ui::PixelRect ping_free_view() const;
    // What a left press or drag (look; true as the third argument for a double click's press) and a right click (move) on the minimap do, in source X/Y.
    void set_minimap_handlers(std::function<void(double, double, bool)> look, std::function<void(double, double, bool)> move);
    // MM-07: a faction's colour from Factions.xml, for owners without a lobby colour.
    [[nodiscard]] std::optional<data::ui::Rgba8> faction_colour(std::string_view faction, bool no_colorization = false) const;
    // MM-23: the radar's passability colours for a map's environment number.
    [[nodiscard]] presentation::ui::MinimapPassabilityColours minimap_passability(std::int32_t environment) const;
    // MM-06: a type's minimap looks from its XML (cached).
    [[nodiscard]] const presentation::ui::MinimapTypeLooks& minimap_looks(std::string_view type);
    // A minimap point (x, y from -1 to 1) in viewport pixels while the minimap is shown.
    [[nodiscard]] std::optional<std::array<float, 2>> minimap_point(double x, double y) const;
    // #459: what the time panel's buttons and the pause banner's Resume Game do, and #453's
    // end panel button (quit). Without handlers the buttons stay inert.
    struct TimeHandlers final {
        std::function<void()> pause;
        std::function<void()> fast_forward;
        std::function<void()> resume;
        std::function<void()> quit;
    };
    void set_time_handlers(TimeHandlers handlers);
    void set_order_handler(std::function<void(std::string_view)> handler);
    void set_movie_handler(std::function<void()> handler);
    // WST-37: told the authored name of each command-bar control the player clicks (the story plots listen by name).
    void set_click_listener(std::function<void(const std::string&)> listener);
    // The options button (b_option_t, tooltip TEXT_BUTTON_MAIN_MENU): what a press does, the in-game menu.
    // Without a handler the press only counts.
    void set_options_handler(std::function<void()> handler);
    void set_gift_handler(std::function<void(sim::SeatId)> handler);
    void set_gift(bool policy, bool enabled, const std::vector<presentation::ui::ObserverOwner>& recipients);
    // #8182: the battle view commands nothing (a spectating seat): the order, ability, build, card, hero, special-weapon,
    // retreat, beacon, superweapon and gift controls are hidden. The caller repeats it every sync, as layout can show them.
    void set_view_only(bool on);
    [[nodiscard]] bool view_only() const noexcept;
    // Re-docks the Gift control when the hero tray, the production pane or the order row moved under it.
    void refresh_gift_layout();
    void set_beacon_handler(std::function<void()> handler);
    void set_beacon(bool enabled, bool targeting, double cooldown);
    void set_movie_mode(bool on, bool immediate = false);
    void advance_movie_bands(double delta);
    // legacy #6634 (HCB-75): Letter_Box_In (on) / Letter_Box_Out (off) of a tactical script over `seconds` (0 = at once).
    void set_script_letterbox(bool on, double seconds);
    // TSC-16: a script ended the cinematic: no owner asks for the bands any more; they slide out, or go at once (`immediate`).
    void release_letterbox(bool immediate);
    // Whether the letterbox bands are asked for (the battle camera's movie mode or a script): a cinematic holds the screen.
    [[nodiscard]] bool letterbox_wanted() const noexcept;
    // TSC-11: a tactical script's Fade_Screen_Out / Fade_Screen_In (over `seconds`), Fade_On / Fade_Off (at once). `op` is "out", "in",
    // "on" or "off"; anything else is ignored. advance_script_fade is the per-frame step in render time.
    void set_script_fade(std::string_view op, double seconds);
    // TSC-01: a running story cinematic hides the game GUI (command bar, radar, overlay) without raising the letterbox bands, which
    // the script asks for itself (Letter_Box_In).
    void set_story_cinematic(bool on);
    void advance_script_fade(double delta);
    void set_order_mode(std::string_view active, bool enabled);
    void set_order_shortcut(std::string_view order, std::string_view caption);
    void set_bombardment_handler(std::function<void()> handler);
    void set_bombardment(const presentation::ui::SpecialWeaponButton& view);
    void set_special_weapon_handler(std::function<void()> handler);
    void set_special_weapon(const presentation::ui::SpecialWeaponButton& view);
    // HCB-15: the authored b_retreat slot; a disabled glyph until a campaign caller publishes a view.
    void set_retreat_handler(std::function<void()> handler);
    void set_retreat(const presentation::ui::RetreatButtonView& view);
    [[nodiscard]] const presentation::ui::RetreatButtonView& retreat() const noexcept;
    // HCB-47: the authored deathstar_switch slot and its countdown readout. The view is the presenter's
    // (presentation/ui/superweapon_switch.hpp); the press runs the handler, which owns the sound and the command.
    void set_superlaser_handler(std::function<void()> handler);
    void set_superlaser_switch(const presentation::ui::SuperlaserSwitchView& view);
    void set_superweapon_handler(std::function<void()> handler);
    // Counts the answer a click on the switch earned (the report's `clicks`), for the handler that runs the click.
    void note_superweapon_click(presentation::ui::SuperweaponSwitchFeedback feedback);
    // Arms a one-shot pointer probe over the lever panel (centre, corners just inside the hit rect and the rim just outside
    // it), run on the first frame after the layout; the report lists the presses it caused.
    void probe_superweapon_switch();
    void set_superweapon_switch(const presentation::ui::SuperweaponSwitchView& view);
    [[nodiscard]] const presentation::ui::SuperweaponSwitchView& superweapon_switch() const noexcept;
    // The component's alternates count and Anim_FPS, for the click animation (both from the data).
    [[nodiscard]] presentation::ui::SuperweaponSwitchArt superweapon_art() const noexcept;
    // The panel's state each frame (TM-05, TM-06, TM-08, TM-09).
    struct TimeView final {
        bool paused{};
        bool fast_forward{};
        bool pause_enabled{true};
        bool fast_forward_enabled{true};
        bool multiplayer{};
        std::uint32_t speed_step{2};
    };
    void set_time_view(const TimeView& view);
    void set_pause_notice(const std::string& text);
    // #453: the local player's result (true: victory) once decided, and whether the battle ended.
    void set_battle(std::optional<bool> won, bool ended);
    void set_results(const presentation::ui::BattleResults& results);
    using ReplayWriter = std::function<std::vector<std::uint8_t>(std::string&)>;
    void set_replay_writer(bool allowed, ReplayWriter writer, ReplayWriter session_writer = {});
    void set_begin(bool ready);
    // RP-06..RP-08: the retreat countdown line (already built, localized) in the retreating faction's
    // colour; an empty line hides it. The position is the tactical countdown share of GameConstants.
    void set_retreat_countdown(const std::string& line, const std::array<std::uint8_t, 4>& colour);
    // #848 (docs/behaviour/foc-battle-selection.md V-5b): while either overview level is on, the
    // tactical shell with everything on it and, while paused, the pause banner hide; the win/lose
    // message and the end panel stay (V-5e).
    void set_overview(bool on);
    // TOGGLE_INTERFACE (retail index 88, owner 12-02; ui/interface_visibility.hpp): the command shell (command bar with its tray, and
    // the radar inside it) hides while set. It composes with the overview and the cinematic reasons: it never un-hides what they
    // hide, and clearing it leaves their hiding in place. The pause banner follows it; win/lose and end panels stay.
    void set_interface_hidden(bool hidden);
    // Whether the shell and the pause banner draw this frame.
    [[nodiscard]] bool shell_shown() const;
    [[nodiscard]] bool pause_banner_shown() const;
    // WR-93, WR-94: what `point` (viewport pixels) is over for a held reinforcement: a pool control, another HUD part
    // or the battle.
    [[nodiscard]] presentation::ui::DropSurface drop_surface(const godot::Vector2& point) const;
    // A control's centre in viewport pixels while it is shown: pause, fast_forward, resume, quit, options.
    [[nodiscard]] std::optional<std::array<float, 2>> control_point(const std::string& name) const;
    // The "hud" object of a viewer report: what was drawn, from where, and the
    // pixel rects at the current viewport size.
    [[nodiscard]] std::string report_json() const;

private:
    struct BuildTask;
    [[nodiscard]] BuildTask build_task(const vfs::Vfs&, const data::Catalog*,
                                       const std::optional<std::string>&, godot::Node&, bool incremental);
    void refresh_cinematic();
    void apply_shell_visibility();
    void apply_pause_visibility();
    struct State;
    std::unique_ptr<State> state_;
};

// Registers the HUD classes with ClassDB (scene initialisation level).
void register_tactical_hud_classes();

// WGP-209..212: the objective panel's look from the command bar's objective components, shared by the battle and the
// galaxy map. `texture` finds a command-bar texture by name (`use` names it in a report). Empty when one of the four
// components, a size or the font provider is missing.
using ObjectiveTextureLookup = std::function<godot::Ref<godot::Texture2D>(const std::string& name, const char* use)>;
[[nodiscard]] std::optional<TacticalHud::ObjectivePanelLook> objective_panel_look(const data::ui::CommandBarCatalog& catalog,
    FontProvider& fonts, std::string_view language, const ObjectiveTextureLookup& texture);

} // namespace eawr::presentation::godot_backend
