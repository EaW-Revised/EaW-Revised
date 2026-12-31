#pragma once

// The tactical space HUD shell (ticket P2-20a, #83; design docs/ui/ui-layer.md
// section 1.3). Engine-free: what the shell draws for one faction, read from
// the active mod's data. The shell model (`i_main_skirmish`'s Model_Name)
// supplies the geometry, and CommandBarComponents.xml the looks of the bound
// components. P2-20a draws four parts:
//
// - the shell's visible decorative art (the faction faceplate and the help
//   droid) as textured triangles, MeshAlpha alpha-blended;
// - the minimap frame: the `radar` mesh's MeshAdditive scan lines over the
//   faceplate's minimap well (the minimap itself is P2-20c);
// - the options button `b_option_t` with its four state textures;
// - the time panel's buttons (help, holocron, pause, fast forward) as inert
//   art in their normal state: FoC draws them over the faceplate's panel,
//   whose texture carries divider lines that only these buttons hide;
// - the planet name `Text_Planet_tactical` in its component font.
//
// Units are shell units (UI-L1 reference units), origin bottom-left, y up.

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/hud.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/encyclopedia_timing.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data {
class Catalog;
struct EffectiveObject;
}
namespace eawr::data::ui {
struct TextDatabase;
}

namespace eawr::presentation::ui {

namespace diagnostic_codes {
inline constexpr std::string_view hud_shell_part = "EAWR-UI-0320";   // a P2-20a part is missing from shell or catalogue
inline constexpr std::string_view hud_planet_name = "EAWR-UI-0321";  // the planet name falls back or is unavailable
} // namespace diagnostic_codes

// The local player's faction picks the `_ALT<n>` shell variant (section 1.3).
enum class HudFaction : std::uint8_t { empire, rebel, underworld };
[[nodiscard]] std::uint32_t alt_variant(HudFaction faction) noexcept;
[[nodiscard]] std::string_view to_string(HudFaction faction) noexcept;
[[nodiscard]] std::optional<HudFaction> hud_faction_from(std::string_view text) noexcept;

// GHUD-S63: the galactic planet block's allegiance emblem is entry `allegiance_emblem_index` of the component's
// `Icon_Alternate_Texture_Name` list. The three side names are GameConstants `Good_Side_Name`, `Evil_Side_Name` and
// `Corrupt_Side_Name` (entries 0, 1, 2, so a mod that renames a side keeps its emblem); the engine's own literal
// "Pirates" is entry 3 and every other faction entry 4. An empty side name matches nothing.
struct SideNames {
    std::string good;
    std::string evil;
    std::string corrupt;
};
inline constexpr std::string_view pirates_faction_name = "Pirates";
[[nodiscard]] std::size_t allegiance_emblem_index(std::string_view faction, const SideNames& sides) noexcept;
// WGUI-35, HCB-61: the Consortium's readouts hide the technology level. Project rule (#9163): the Consortium is the side that
// `Corrupt_Side_Name` names, "Underworld" when the data names none. Every other faction, a mod's own included, shows it.
[[nodiscard]] bool hides_technology(std::string_view faction, const SideNames& sides) noexcept;

// The tactical HUD's shell component and the model it names. Retail:
// `i_main_skirmish`, `i_tactical_controls.alo`.
inline constexpr std::string_view tactical_shell_component = "i_main_skirmish";
inline constexpr std::string_view tactical_shell_fallback_model = "i_tactical_controls.alo";
[[nodiscard]] std::string tactical_shell_model(const data::ui::CommandBarCatalog& catalog);
// The command bar's mega-texture (the first component that names one; retail
// `MT_CommandBar`) as the logical path of its `.mtd`.
[[nodiscard]] std::string command_bar_mega_texture(const data::ui::CommandBarCatalog& catalog);

enum class ShellBlend : std::uint8_t { alpha, additive, opaque };
// How a shell mesh's shader blends it. The alpha family (MeshAlpha and its gloss variant, which a mod's
// shell may use for its panels) blends by alpha; MeshAdditive adds; MeshGloss draws opaque (its texture's alpha
// is the gloss mask, not transparency: the stock advanced-map backdrop is one). MeshAlphaScroll (#9689) is the alpha
// program with its first UV scrolled by time x UVScrollRate.xy (CEM-17). Any other shader draws nothing here.
[[nodiscard]] std::optional<ShellBlend> shell_blend(std::string_view shader);
// The UV scroll a shell mesh's shader applies: the mesh's authored UVScrollRate.xy for MeshAlphaScroll.fx (initializer
// (0, 0) when none is authored); (0, 0) for every other shader, whose HUD draw does not scroll.
[[nodiscard]] std::array<float, 2> shell_uv_scroll(const data::ui::ShellAnchor& anchor);

// One textured shell mesh, drawn as its triangles with their authored
// (repeating) UVs; the texture is a file under Data/Art/Textures.
struct HudShellMesh {
    std::string name;
    ShellBlend blend{ShellBlend::alpha};
    std::string texture;
    float z{};
    std::vector<data::ui::ShellTriangle> triangles;
    // Set only by hud_shell(..., keep_alternates): the mesh's authored _ALT<n> index.
    std::optional<std::uint32_t> alternate;
    // First UV offset per second of the HUD effect clock (shell_uv_scroll); (0, 0) is a static mesh.
    std::array<float, 2> uv_scroll_rate{0.0F, 0.0F};
    [[nodiscard]] bool scrolls() const noexcept { return uv_scroll_rate[0] != 0.0F || uv_scroll_rate[1] != 0.0F; }
};
// The HUD effect clock (HCB-M5) `delta` seconds after `seconds`; it wraps where the environment's effect clock does.
[[nodiscard]] double advance_shell_effect_time(double seconds, double delta) noexcept;
// HCB-M1: a mesh's first UV at `seconds` on that clock, for art drawn without the scroll material (one canvas item holding
// several meshes). The texture repeats, so whole turns are dropped.
[[nodiscard]] assets::Vec2f scrolled_shell_uv(assets::Vec2f uv, const std::array<float, 2>& rate, double seconds) noexcept;

// TM-09: the mounted pause shell held at the final frame of its first idle clip.
struct PauseShell final {
    std::string model;
    std::string animation;
    data::ui::ShellAnchors anchors;
    std::optional<assets::Vec2f> text_origin;
    std::vector<HudShellMesh> meshes;
};
[[nodiscard]] core::Result<PauseShell> pause_shell(const vfs::Vfs& filesystem,
    const data::ui::CommandBarCatalog& catalog);
// HCB-11c: validated authored fraction for each movie letterbox band.
[[nodiscard]] core::Result<float> movie_letterbox_height(const vfs::Vfs& filesystem);
[[nodiscard]] std::optional<double> beacon_place_delay(const vfs::Vfs& filesystem);

struct HudShellButton {
    std::string name;
    data::ui::ReferenceRect rect; // the mesh's extent
    // Where the engine centres the button's state art: the component bone's
    // origin (the mesh centre when the shell gives no bone).
    assets::Vec2f origin;
    float scale{1.0F}; // the component's Scale
    // CommandBarComponents.xml state textures (the MT_CommandBar atlas, then
    // texture files); empty when the component names none.
    std::string normal;
    std::string mouse_over;
    std::string pressed;
    std::string disabled;
    std::string blank;
    std::string flash;
    bool click_shift{};
    bool selected_alpha{};
    bool drag_and_drop{}; // CU-13: the pointer over the shown, enabled control is the open hand
    std::string tooltip; // text-DB key
    std::vector<std::string> alternates; // Icon_Alternate_Texture_Name (a card border's pieces)
};

// WSW-28: the tactical button uses its HUD alternate, independently of weapon/build icons.
[[nodiscard]] std::string_view special_weapon_icon(const HudShellButton& button, HudFaction faction) noexcept;

// #425: a Bar component (a unit card's health or shield). The engine draws the level's back and
// overlay quads at their textures' size times Scale around the bone plus Offset; a smooth bar
// narrows the overlay to its percent and keeps its left edge.
struct HudBar {
    std::string name;
    assets::Vec2f origin; // the bone's origin (the mesh centre without one)
    data::ui::Vec2 offset;
    float scale{1.0F};
    std::vector<std::string> back;    // Bar_Texture_Name per level
    std::vector<std::string> overlay; // Bar_Overlay_Name per level
    std::int32_t max_level{10};       // xml-fallback: Max_Bar_Level: levels 0 to max_level; load: src/presentation/ui/hud_shell.cpp#shell_bar
    bool smooth{};
};

// #425: one unit card slot `s_select_NN` with its `s_health_NN` and `s_shield_NN` bars. The card's
// portrait (the type's Icon_Name) is its base quad at texture size around the bone; the count text
// (text 2, "x<n>") sits at the bone plus Text_Offset2 in the card's font.
// #454: where a card draws its ability marks (docs/behaviour/foc-ability-buttons.md CBA-08): the first
// ability's icon, dial and autofire box at Icon_Offset, Build_Dial_Offset and Overlay_Offset, the
// second's at Upper_Effect_Offset, Build_Dial2_Offset and Overlay2_Offset, all from the bone.
struct HudCardMarks {
    data::ui::Vec2 icon;
    data::ui::Vec2 dial;
    data::ui::Vec2 overlay;
    data::ui::Vec2 second_icon;
    data::ui::Vec2 second_dial;
    data::ui::Vec2 second_overlay;
    std::string build;    // Build_Texture_Name: the recharge dial
    std::string overlay_texture;  // Overlay_Texture_Name: the autofire box
    std::string overlay2_texture; // Overlay2_Texture_Name
};

struct HudCardSlot {
    HudShellButton card;
    HudCardMarks marks;
    data::ui::Vec2 count_offset;
    std::string face;
    std::int32_t point_size{};
    data::ui::Rgba8 colour{255, 255, 255, 255};
    bool outline{};
    std::optional<HudBar> health;
    std::optional<HudBar> shield;
};

// #454: an ability button `special_button_NN` (CBA-05..CBA-07): its base, the icon drawn over it, the
// press flash (`pressed`), the disabled art, the recharge dial and the autofire outline frames
// (`alternates`) it cycles at Anim_FPS.
struct HudAbilityButton {
    HudShellButton button;
    std::string blank;     // Blank_Texture_Name
    std::string build;     // Build_Texture_Name
    float anim_fps{5.0F};  // Anim_FPS
};

struct HudShellText {
    std::string name;
    data::ui::ReferenceRect rect;
    std::string face;
    std::int32_t point_size{};
    data::ui::Rgba8 colour{255, 255, 255, 255};
    bool outline{};
    bool emboss{};
    std::optional<std::int32_t> max_text_width;
};

// #530 (space-purchasing PU-63, PU-64): a build queue slot `tqueueNN`. The queued type's icon is its
// base quad at texture size around the bone, tinted; a TextButton slot (the queues' first, 00 and
// 05) draws the front's "<n>%" at the bone plus Text_Offset.
struct HudQueueSlot {
    HudShellButton button;
    std::string build;           // Build_Texture_Name: the build progress art
    bool text{};                 // a TextButton
    data::ui::Vec2 text_offset;  // Text_Offset
    std::string face;
    std::int32_t point_size{};
    data::ui::Rgba8 colour{255, 255, 255, 255};
    bool outline{};
};

// #530 (PU-65): a text with an icon (`Text_Credits_tactical`): Icon_Texture_Name at texture size
// around the bone, the text right-justified at the bone plus Text_Offset when Right_Justified.
struct HudIconText {
    HudShellText text;
    assets::Vec2f origin;
    std::string icon;
    data::ui::Vec2 text_offset;
    bool right_justified{};
    double blink_duration{};
    double blink_rate{};
    data::ui::Vec2 icon_offset{};
    bool left_justified{};
};

// HCB-61: the caller supplies the highest allied, same-faction displayed
// level (including any campaign adjustment), independently of this presenter.
struct TacticalTechView {
    std::int32_t displayed_level{};
    bool consortium{}; // hides_technology() of the local faction
    bool multiplayer{true};
    bool space{true};
    bool operator==(const TacticalTechView&) const = default;
};
[[nodiscard]] std::string tactical_tech_text(std::string_view localized_label, const TacticalTechView& view);

// HCB-62: independent no-shell timer art, reusable by tactical/campaign callers.
// Admission, deadline and placement belong to the caller; these are not card counts.
struct HudTimerStyle {
    HudShellButton button;
    std::string build;
    data::ui::Rgba8 colour{255, 255, 255, 255};
    double blink_duration{};
    double blink_rate{};
    bool blink_fade{};
};
// Shared XML text/icon style, with caller-owned placement for No_Shell controls.
[[nodiscard]] std::optional<HudIconText> hud_readout_style(
    const data::ui::CommandBarCatalog& catalog, std::string_view component,
    const data::ui::ShellAnchor& anchor = {});
[[nodiscard]] std::optional<HudTimerStyle> hud_timer_style(
    const data::ui::CommandBarCatalog& catalog, std::string_view component);
[[nodiscard]] std::optional<double> hud_timer_progress(std::uint64_t frame,
    std::optional<std::uint64_t> due_frame, std::uint32_t duration_frames) noexcept;
// WSL-29: the one moment a player's free-garrison countdown runs out. Feed it the timer published
// with `frame`; it answers true once for each countdown that reached its deadline, and never for one
// that was dropped early (the player left the battle).
class GarrisonReadyCue final {
public:
    [[nodiscard]] bool service(std::uint64_t frame, std::optional<std::uint64_t> due_frame) noexcept;

private:
    std::optional<std::uint64_t> due_;
};

struct HudShell {
    std::string model;
    HudFaction faction{HudFaction::rebel};
    // Visible decorative MeshAlpha/MeshAdditive meshes of the variant plus the
    // radar scan lines, in draw order: farthest (lowest z) first, then shell order.
    std::vector<HudShellMesh> meshes;
    std::optional<data::ui::ReferenceRect> minimap;
    std::optional<HudShellButton> options;
    std::optional<HudShellButton> movie_camera; // HCB-11: shared tactical movie control
    std::optional<HudShellButton> beacon; // HCB-12: point-placement control.
    // The time panel's buttons in shell order, drawn as art only (their
    // behaviour is decision D7 and later tickets).
    std::vector<HudShellButton> panel_buttons;
    std::vector<HudShellButton> order_buttons;
    std::optional<HudAbilityButton> special_weapon; // WSW-28/29: one tactical slot
    std::optional<HudAbilityButton> retreat;        // HCB-15: b_retreat, its lockout dial art in `build`
    // HCB-47: the Death Star switch (a shell anchor; icon = base art, `alternates` = the click animation, Anim_FPS in
    // `anim_fps`, three tooltip keys in `button.tooltip` order) and its countdown readout style (the component carries
    // the font, the text offset and the dial art; the readout has no shell anchor, the caller places it).
    // HCB-46/63: independent ship-targeted SUPER_LASER control and horizontal recharge bar.
    std::optional<HudShellButton> bombardment_switch;
    std::optional<HudBar> bombardment_recharge;
    std::optional<HudAbilityButton> superlaser_switch;
    std::optional<HudBar> superlaser_recharge;
    std::optional<HudAbilityButton> deathstar_switch;
    std::vector<std::string> deathstar_tooltips; // Tooltip_Text keys: too far, ready, fired
    // The countdown readout's style; its origin is the shell's own bone of that name (a bone without a mesh, like the
    // hero health bars) when `deathstar_countdown_anchored`, else the caller places it (top centre of the viewport).
    std::optional<HudIconText> deathstar_countdown;
    bool deathstar_countdown_anchored{};
    std::optional<HudShellText> planet_name;
    // #425: the unit card slots in component order (s_select_00, 01, ...; a column is two slots)
    // and the column borders (special_border_00, 01, ...). Empty when the shell has none.
    std::vector<HudCardSlot> card_slots;
    std::vector<HudShellButton> card_borders;
    // #454: the ability buttons special_button_00, 01, ... (two per column border, 24 in FoC).
    std::vector<HudAbilityButton> ability_buttons;
    // #530: the build queue slots tqueue00..09 (empty when the shell lacks any), the credits text
    // and the reinforcements button (b_reinforcement), which opens the reinforcement pane.
    std::vector<HudQueueSlot> queue_slots;
    std::optional<HudIconText> credits;
    std::optional<HudIconText> population;
    std::optional<HudIconText> tactical_tech;
    std::optional<HudTimerStyle> reinforcement_counter;
    std::optional<HudTimerStyle> garrison_respawn_counter;
    std::optional<HudShellButton> reinforcement;
    std::vector<core::Diagnostic> diagnostics;
};

// #530 (space-purchasing PU-66, PU-67): the skirmish reinforcement pane, the shell of the
// `i_main_reinforce` component: its decorative meshes, the pool slots `r_RRCC` (row RR, column CC;
// row-major, 4 per row), the close button `r_close` and the population text `r_pop_text`.
struct HudReinforcePane {
    std::string model;
    // PU-67: these alternates encode occupied rows, independently of faction.
    std::array<std::vector<HudShellMesh>, 5> meshes;
    std::vector<HudShellButton> slots;
    std::optional<HudShellButton> close;
    std::optional<HudIconText> close_text;
    std::string close_text_key;
    std::string close_label;
    bool close_swap_texture{};
    std::optional<HudIconText> population;
    std::string slot_face;
    std::int32_t slot_point_size{};
    data::ui::Rgba8 slot_colour{255, 255, 255, 255};
    data::ui::Vec2 slot_text_offset;
    std::vector<core::Diagnostic> diagnostics;
};

// The pane's model: the Model_Name of the `i_main_reinforce` Shell component, else
// `i_main_reinforce.alo`.
[[nodiscard]] std::string reinforce_pane_model(const data::ui::CommandBarCatalog& catalog);
// Never fails: a missing part is left out with one EAWR-UI-0320 warning.
[[nodiscard]] HudReinforcePane reinforce_pane(const data::ui::ShellAnchors& shell, const data::ui::CommandBarCatalog& catalog,
                                              const data::ui::TextDatabase* text = nullptr);

// HCB-65/78 (#9082): the faces and point sizes of the production panel's texts, from their components
// (command_component_font): the queue slots' percentages, and the pane's pool counts, population and close label.
struct BattleMessageLooks;
void apply_production_fonts(std::vector<HudQueueSlot>& queue, const data::ui::CommandBarCatalog& catalog,
                            const BattleMessageLooks& looks);
void apply_production_fonts(HudReinforcePane& pane, const data::ui::CommandBarCatalog& catalog, const BattleMessageLooks& looks);

// #944 (WHE-44, HCB-44): a hero tray frame. Each side is its own centred manual shell
// (`good_hero_frame`/`evil_hero_frame`, Hidden, Manual_Offset: the caller places it); its art has one
// `_ALT<n>` variant per shown hero count, its bones are the hero slots `hero_slot_<side>NN` and their
// health bars `hero_hb_<side>NN`. A slot is a TextButton: `blank` is the ring drawn over the portrait.
enum class HeroSide : std::uint8_t { good, evil };
[[nodiscard]] std::string_view to_string(HeroSide side) noexcept;
struct HudHeroSlot {
    HudShellButton button;
    std::optional<HudBar> health;
};
struct HudHeroFrame {
    std::string model;
    HeroSide side{HeroSide::good};
    CommandBarPlacement placement;
    // The frame art per hero-count variant (index = the ALT index the model carries); at least one entry.
    std::vector<std::vector<HudShellMesh>> meshes;
    std::vector<HudHeroSlot> slots;
    std::vector<core::Diagnostic> diagnostics;
};
inline constexpr std::size_t hero_slot_limit = 11; // hero_slot_<side>00 to 10 (WHE-44 code capacity)
// The frame art variant for a shown hero count: the art carries one `_ALT<n>` variant per icon of the first row,
// ALT0 for one icon up to the last for six or more (the count is clamped to the art); variant 0 for none.
[[nodiscard]] std::size_t hero_frame_variant(const HudHeroFrame& frame, std::size_t count) noexcept;
// The model of the frame component, else the retail model name of the side.
[[nodiscard]] std::string hero_frame_model(const data::ui::CommandBarCatalog& catalog, HeroSide side);
// Never fails: a missing part is left out with one EAWR-UI-0320 warning.
[[nodiscard]] HudHeroFrame hero_frame(const data::ui::ShellAnchors& shell, const data::ui::CommandBarCatalog& catalog,
                                      HeroSide side);

// The placement of a hero frame that puts its first slot's bone `edge_inset` reference units from the safe area's
// left or right edge and `top_inset` from the top; the art and the other slots follow the bones.
[[nodiscard]] ShellPlacement hero_frame_placement(const ReferenceSpace& space, const HudHeroFrame& frame,
                                                  double edge_inset, double top_inset, bool left_edge);

// Where the hero strip puts its heroes. Every hero gets a place: no count is a ceiling, nothing pages or scrolls.
// Up to the frame's authored slot count each hero sits exactly on its slot's bone. Past it the heroes are split evenly
// over two rows in the authored style (the row pitch and row spacing are the frame's own, a later row is centred under
// the first, as the authored second row is); when the rows do not fit between the first slot and `bounds`, rows are
// added, and when no row count fits the pitches shrink, so a hero is never dropped. Pixels, y down.
struct HeroStripBounds {
    double far_x{};   // the screen x the row must not pass, in the direction the slots run (the top bar, left)
    double bottom{};  // the screen y no hero centre may pass (the panels below the strip)
};
struct HeroStripLayout {
    std::vector<ReferencePoint> centres; // one per hero, in slot order
    std::size_t rows{};
};
// Writes the layout into `out` and keeps its storage: the galaxy map lays the strip out every frame.
void hero_strip_layout(const HudHeroFrame& frame, const ShellPlacement& placement, std::size_t heroes,
                       const HeroStripBounds& bounds, double fallback_pitch, HeroStripLayout& out);

// The time panel's buttons, in draw order.
inline constexpr std::array<std::string_view, 4> tactical_panel_buttons{
    "b_droid_help_tactical", "b_story_arc_t", "b_play_pause_t", "b_fast_forward_t"};
inline constexpr std::array<std::string_view, 6> tactical_order_buttons{
    "c_button00", "c_button01", "c_button02", "c_button03", "c_button04", "c_button05"};

// Never fails: a part the shell or catalogue lacks is left out with one
// EAWR-UI-0320 warning.
// `keep_alternates` (GHUD-S rows for the focused organize shell): the shell's alternate index is chosen by the
// caller at run time (the planet's Zoomed_Terrain_Index), not by faction, so every _ALT<n> mesh is kept and
// carries its index in HudShellMesh::alternate instead of being filtered by the faction's variant.
[[nodiscard]] HudShell hud_shell(const data::ui::ShellAnchors& shell, const data::ui::CommandBarCatalog& catalog,
                                 HudFaction faction, bool keep_alternates = false);

// A button's state art at its texture's size, not the mesh's: the engine sizes
// each state quad to the texture's texel width and height times the
// component's Scale, in shell units, and centres it on the component's bone.
// So `b_option_t`'s 36 x 25 art overhangs its 24 x 24 mesh.
[[nodiscard]] data::ui::ReferenceRect button_quad(const HudShellButton& button, float texel_width,
                                                  float texel_height) noexcept;

// A shell point on the screen (UI-L2): origin bottom-left and y up in the
// shell, top-left and y down on the screen, in pixels.
[[nodiscard]] ReferencePoint shell_point_to_screen(double x, double y, const ShellPlacement& shell) noexcept;

// Faceplate alpha masks read from Data/Art/Textures (`<stem>.tga`, then
// `.dds`), cached per texture name; an unreadable texture yields null, which
// hud_view_model diagnoses. `filesystem` must outlive the lookup.
[[nodiscard]] ShellMaskLookup vfs_shell_masks(const vfs::Vfs& filesystem);

// The planet name the HUD shows. A tactical map names its planet in root
// field 0x09 (assets::Map::context_name, e.g. `Coruscant`); the planet's
// `Text_ID` (TEXT_OBJECT_STAR_SYSTEM_CORUSCANT) is looked up in the text DB.
enum class PlanetNameSource : std::uint8_t {
    text,         // the planet object's Text_ID, resolved in the text DB
    context_name, // no object, Text_ID or text entry: the map's context name as written
    none,         // the map names no planet: nothing is shown
};
[[nodiscard]] std::string_view to_string(PlanetNameSource source) noexcept;
struct PlanetName {
    std::string text; // UTF-8
    PlanetNameSource source{PlanetNameSource::none};
    std::string context;
    std::string text_id;
    std::vector<core::Diagnostic> diagnostics;
};
[[nodiscard]] PlanetName planet_name(const std::optional<std::string>& context_name, const data::Catalog* objects,
                                     const data::ui::TextDatabase* text);

// The Icon_Name the battle UI shows for an object type (unit card, production and hero buttons, the world
// icon): the type's own authored icon, else the icon authored on the team container it creates
// (Create_Team_Type), else empty (the caller applies the card fallback, L-7). The icon names are not
// altered: atlas and file lookups compare them ASCII case-insensitively. One level only: a container's own
// Create_Team_Type is not followed.
[[nodiscard]] std::string object_icon_name(const data::EffectiveObject& object, const data::Catalog& objects);

// #425: what a unit card shows for an object type: its Icon_Name (empty without one) and its
// display name, the Text_ID through the text DB (the type name when either is missing).
struct UnitCardLooks {
    std::string icon;
    std::string name; // UTF-8
    // #530 PU-62: Tactical_Build_Cost_Multiplayer, the price a build button shows for a type the
    // session does not build (an upgrade object in M2, PU-20).
    std::optional<std::int64_t> build_cost;
    std::string description;
    std::string unit_class;
    // P-4: unresolved entries occupy their slot; at most three entries per column.
    std::vector<std::string> good_against_icons;
    std::vector<std::string> vulnerable_to_icons;
    std::vector<std::string> ability_icons;
    std::int32_t population{}; // negative usage, positive added capacity (CARD-17)
    // WGUI-166 fleet encyclopedia: the header icon sits on `icon_back` (the
    // hovered stack texture, tinted), and one cell per unit type follows the
    // header. A cell without an icon is count-only knowledge: it names no type.
    struct Cell {
        std::string icon;
        std::uint32_t count{};
        // GHUD-S102: overlay art drawn over the icon (the stealth mark): its whole canvas centred on the cell at the
        // cell icon's scale. Empty draws none.
        std::string mark;
        friend bool operator==(const Cell&, const Cell&) = default;
    };
    std::string icon_back;
    std::optional<data::ui::Rgba8> icon_back_tint;
    float icon_scale{}; // header icon scale; 0 keeps the encyclopedia_icon Size X
    std::vector<Cell> cells;
    enum class RowStyle : std::uint8_t { body, planet_income, total_income };
    RowStyle row_style{RowStyle::body};
    std::optional<data::ui::Rgba8> row_accent;
    // #9399: a two-column list under the description (the income hover panels): the label at the left edge indented by
    // `indent` steps, the amount right-aligned; `gap_before` leaves one blank line first (the total row).
    struct Row {
        std::string label; // UTF-8
        std::string amount;
        std::uint8_t indent{};
        bool gap_before{};
        bool faction_colour{};
        friend bool operator==(const Row&, const Row&) = default;
    };
    std::vector<Row> rows;
};
// WGUI-166: the fleet encyclopedia starts a new cell row after six cells.
inline constexpr std::size_t encyclopedia_cell_columns = 6;
[[nodiscard]] UnitCardLooks ability_card_looks(std::string_view type, std::uint32_t ability,
    const data::Catalog* objects, const data::ui::TextDatabase* text);
[[nodiscard]] UnitCardLooks unit_card_looks(std::string_view type, const data::Catalog* objects,
                                            const data::ui::TextDatabase* text, bool multiplayer = true);
// CARD-19: one reader for timing and header offsets. Missing/malformed globals
// warn and retain defaults; incomplete timing still disables hover admission.
struct EncyclopediaConstants final {
    std::optional<EncyclopediaTiming> timing;
    float population_offset{}, name_offset{}, cost_offset{};
    float icon_x_offset{}, icon_y_offset{}, class_y_offset{};
    std::vector<core::Diagnostic> diagnostics;
};
[[nodiscard]] EncyclopediaConstants encyclopedia_constants(const vfs::Vfs& filesystem);
[[nodiscard]] std::optional<EncyclopediaTiming> encyclopedia_timing(const vfs::Vfs& filesystem);
[[nodiscard]] std::optional<data::ui::Rgba8> production_queue_tint(const vfs::Vfs& filesystem);
// PU-70: debug-build press-overlay timing; no XML duration tag exists.
inline constexpr double command_bar_press_fade_seconds = 0.2;

} // namespace eawr::presentation::ui
