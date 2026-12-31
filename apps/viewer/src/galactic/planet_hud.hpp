#pragma once

#include <cstddef>
#include "command_bar_scale.hpp"
#include "galaxy_view.hpp"

#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/icon_fit.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <functional>
#include <optional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::assets { struct MegaTexture; }

namespace eawr::viewer::galactic {

enum class CommandMenuAction { none, story_summary, options, cinematic_camera };

[[nodiscard]] inline CommandMenuAction command_menu_action(const std::string_view name) {
    const auto matches = [name](const std::string_view expected) {
        return name.size() == expected.size() && std::equal(name.begin(), name.end(), expected.begin(),
            [](const char a, const char b) { return std::tolower(static_cast<unsigned char>(a)) == b; });
    };
    if (matches("b_story_arc_g")) return CommandMenuAction::story_summary;
    if (matches("b_option_g")) return CommandMenuAction::options;
    if (matches("b_camera_g")) return CommandMenuAction::cinematic_camera;
    return CommandMenuAction::none;
}

// WGUI-36: the goal feed controls story admission. The unpublished HUD-movie gate stays with GHUD-S34.
[[nodiscard]] inline bool command_menu_disabled(CommandMenuAction action, bool authored_disabled, bool has_goals) noexcept {
    return authored_disabled || (action == CommandMenuAction::story_summary && !has_goals);
}

// HCB-67a: the control that requested the art or anchor supplies the diagnostic's source.
[[nodiscard]] inline core::LoadNote command_control_note(const data::ui::CommandBarComponent& component,
    std::string tag, std::string value, std::string message) {
    core::LoadNote note;
    note.code = command_menu_action(component.name) == CommandMenuAction::none
        ? "EAWR-LOAD-UI-FILTER" : "EAWR-LOAD-UI-COMMAND";
    note.file = component.logical_path;
    if (!component.layer_id.empty()) note.layer.mod_id = component.layer_id;
    note.line = component.line;
    note.object = component.name;
    note.tag = std::move(tag);
    note.authored_value = std::move(value);
    note.action = core::LoadAction::runtime_degraded;
    note.message = std::move(message);
    return note;
}

[[nodiscard]] inline std::vector<std::string> command_menu_names(const data::ui::CommandBarCatalog& catalog) {
    std::vector<std::string> names;
    for (const auto& component : catalog.components())
        if ((component.type == data::ui::ComponentType::button || component.type == data::ui::ComponentType::text_button)
            && command_menu_action(component.name) != CommandMenuAction::none) names.push_back(component.name);
    return names;
}

[[nodiscard]] inline bool is_command_filter(const data::ui::CommandBarComponent& component) {
    if (component.type != data::ui::ComponentType::button) return false;
    for (const auto& group : component.groups) {
        constexpr std::string_view prefix = "filter_";
        if (group.size() <= prefix.size()) continue;
        bool match = true;
        for (std::size_t i = 0; i < prefix.size(); ++i)
            if (static_cast<char>(std::tolower(static_cast<unsigned char>(group[i]))) != prefix[i]) match = false;
        constexpr std::string_view tab = "tab_";
        bool map_tab = group.size() >= prefix.size() + tab.size();
        for (std::size_t i = 0; map_tab && i < tab.size(); ++i)
            if (static_cast<char>(std::tolower(static_cast<unsigned char>(group[prefix.size() + i]))) != tab[i]) map_tab = false;
        if (match && !map_tab) return true;
    }
    return false;
}

// GHUD-S91: the number of a production card, from its name `b_Create_NN` (at least two digits, no other spelling). A filter
// button is never a card, whatever it is called: a mod names its unit filters b_Create_26 and up.
[[nodiscard]] std::optional<std::size_t> production_slot_index(const data::ui::CommandBarComponent& component);
// Whether the bar builds this component as one of its `slots` production cards (production_slot_count) or as a queue slot.
[[nodiscard]] bool is_production_component(const data::ui::CommandBarComponent& component, std::size_t slots);

[[nodiscard]] inline std::vector<std::string> command_filter_names(const data::ui::CommandBarCatalog& catalog) {
    std::vector<std::string> names;
    for (const auto& component : catalog.components())
        if (is_command_filter(component)) names.push_back(component.name);
    return names;
}

// A UI texture that neither the mounted atlas nor a loose file supplies: the control keeps its authored data and
// draws without the picture. Retail's handling of a missing atlas entry is unverified, so nothing stands in for it.
[[nodiscard]] inline core::LoadNote unresolved_ui_texture_note(const std::string_view texture) {
    core::LoadNote note; note.code = "EAWR-LOAD-UI-TEXTURE"; note.file = "command-bar mega texture";
    note.object = std::string(texture); note.tag = "Texture_Name"; note.authored_value = std::string(texture);
    note.action = core::LoadAction::runtime_degraded; note.phase = core::LoadPhase::runtime;
    note.message = "UI texture is in neither the mounted atlas nor a loose file; the control draws without it";
    return note;
}

// The same note with the place that authored the name (#8880): the tag, file, line and layer of the first command-bar
// component that lists the texture, so a mod's own bar is not reported as stock. `component` limits the search to that
// component. A name no component lists (a shell mesh texture, a production icon) keeps the plain note.
[[nodiscard]] inline core::LoadNote unresolved_ui_texture_note(const std::string_view texture,
    const data::ui::CommandBarCatalog& catalog, const std::string_view component = {}) {
    auto note = unresolved_ui_texture_note(texture);
    for (const auto& row : catalog.components()) {
        if (!component.empty() && !core::iequals(row.name, component)) continue;
        for (const auto& entry : row.fields) {
            // Bar overlays are lists of textures too, despite the shorter tag spelling.
            const auto tag = data::ui::to_string(entry.field);
            if (entry.field != data::ui::Field::bar_overlay_name && !tag.ends_with("_Texture_Name")) continue;
            const auto names = row.list(entry.field);
            if (std::none_of(names.begin(), names.end(), [&](const auto& name) { return core::iequals(name, texture); })) continue;
            note.tag = std::string(tag);
            note.file = row.logical_path; note.line = entry.line;
            if (!row.layer_id.empty()) note.layer.mod_id = row.layer_id;
            return note;
        }
    }
    return note;
}

// HCB-66a: a decorative mesh names its own BaseTexture. The component XML may have
// no such entry, or a different control may happen to use the same name.
[[nodiscard]] inline core::LoadNote unresolved_shell_texture_note(const std::string_view texture,
    const vfs::AssetRecord& model, const bool found) {
    auto note = unresolved_ui_texture_note(texture);
    note.file = model.canonical_path;
    if (!model.layer_id.empty()) note.layer.mod_id = model.layer_id;
    note.tag = "BaseTexture";
    note.effective_value = "placeholder";
    note.message = found ? "The selected shell texture could not be loaded"
                         : "The shell texture is missing from the mounted atlas and standalone files";
    return note;
}

// A production tab group draws every tab. Stock authors one composite art per tab that already depicts the
// other tab as selected, with no Selected_Texture_Name, so the selected tab is hidden there. A mod that authors
// Selected_Texture_Name (RaW) gets its selected tab drawn with that art instead (#5490).
[[nodiscard]] inline bool selected_tab_hidden(const data::ui::CommandBarComponent& tab) {
    return tab.list(data::ui::Field::selected_texture_name).empty();
}

struct CommandButtonGeometry final {
    data::ui::ReferenceRect art, hit;
    std::vector<std::array<float, 2>> mesh; // the hit mesh's triangles in shell units; empty: the whole of `hit`
};

// HCB-66: Scale resizes the artwork (texture size times Scale, centred on the bone origin plus Icon_Offset). The hit
// rectangle is the shell mesh rectangle moved by the same offset and never scaled: a mod that draws hi-res textures
// authors a small Scale (0.125 for Remake 4.0's filter buttons) to bring them back to the mesh size, so scaling the mesh
// too leaves a click area a fraction of the drawn button (legacy #6757). Composite tabs keep their mesh rectangle where it is.
// Inside that rectangle only the mesh's triangles answer (moved the same way): the droid help mesh is L-shaped and its
// rectangle covers most of the story button beside it (legacy #10766).
[[nodiscard]] inline CommandButtonGeometry command_button_geometry(const data::ui::ShellAnchor& anchor,
    data::ui::Vec2 offset, float width, float height, float scale, bool composite_tab = false) {
    const auto origin = anchor.origin.value_or(assets::Vec2f{
        anchor.rect.x + anchor.rect.width * 0.5F, anchor.rect.y + anchor.rect.height * 0.5F});
    width *= scale; height *= scale;
    const data::ui::ReferenceRect hit{anchor.rect.x + offset.x, anchor.rect.y + offset.y,
         anchor.rect.width, anchor.rect.height};
    const data::ui::Vec2 moved = composite_tab ? data::ui::Vec2{} : offset;
    std::vector<std::array<float, 2>> mesh;
    mesh.reserve(anchor.triangles.size() * 3);
    for (const auto& triangle : anchor.triangles)
        for (const auto& vertex : triangle.vertices)
            mesh.push_back({vertex.position.x + moved.x, vertex.position.y + moved.y});
    return {{origin.x + offset.x - width * 0.5F, origin.y + offset.y - height * 0.5F, width, height},
        composite_tab ? anchor.rect : hit, std::move(mesh)};
}

// HCB-66 for the radar (#11433): its mesh's triangles in fractions of the anchor's rectangle, whatever size it is drawn at.
// A mod's radar is a disc whose rectangle also covers most of the buttons around its rim; stock's is the whole square.
// Shell y points up, the control's y down: 0 is the top edge. Empty (no mesh): the whole rectangle.
[[nodiscard]] inline std::vector<std::array<float, 2>> radar_hit_mesh(const data::ui::ShellAnchor& anchor) {
    std::vector<std::array<float, 2>> mesh;
    if (anchor.rect.width <= 0 || anchor.rect.height <= 0) return mesh;
    mesh.reserve(anchor.triangles.size() * 3);
    for (const auto& triangle : anchor.triangles)
        for (const auto& vertex : triangle.vertices)
            mesh.push_back({(vertex.position.x - anchor.rect.x) / anchor.rect.width,
                (anchor.rect.y + anchor.rect.height - vertex.position.y) / anchor.rect.height});
    return mesh;
}

// Each retained layer uses its own texture dimensions, centred on the button artwork (#8366: the one icon rule,
// presentation::ui::fit_icon_rect, natural mode; EawrHudButton::set_icon_fit draws slots the same way).
[[nodiscard]] inline data::ui::ReferenceRect command_layer_rect(float width, float height,
    float texture_width, float texture_height, float scale) noexcept {
    const auto rect = presentation::ui::fit_icon_rect(width, height, texture_width, texture_height, scale,
        presentation::ui::IconFitMode::natural);
    return {rect.x, rect.y, rect.width, rect.height};
}

// GHUD-S73/HCB-12g: a button that does not swap its textures draws its blank, icon and state art each at that texture's own
// size, whatever the button is called: a mod may give a clock button a 1 x 1 blank and leave the picture to its icon.
// The bar's `slots` production cards and its queue slots have their own icon rule (GHUD-S74, PU-63).
[[nodiscard]] inline bool command_layers_keep_size(const data::ui::CommandBarComponent& component, const std::size_t slots) {
    return !component.flag(data::ui::Field::swap_texture) && !is_production_component(component, slots);
}

// GCF-02/WST-144: where a button's flash is drawn, relative to the button. `texture` sizes are those of the picture the flash shows.
// With a picture of its own (`own_picture`: Flash_Texture_Name, loaded) it has that picture's size at the shell's scale, without
// the component's Scale. Without one it shows the selected art or the icon at that layer's size. Empty: it covers the button.
[[nodiscard]] inline std::optional<data::ui::ReferenceRect> command_flash_rect(const data::ui::CommandBarComponent& component,
    const std::size_t slots, const float width, const float height, const bool own_picture,
    const float texture_width, const float texture_height, const float shell_scale) {
    if (texture_width <= 0.0F || texture_height <= 0.0F) return std::nullopt;
    if (own_picture) return command_layer_rect(width, height, texture_width, texture_height, shell_scale);
    if (!command_layers_keep_size(component, slots)) return std::nullopt;
    return command_layer_rect(width, height, texture_width, texture_height, command_bar_component_scale(component, shell_scale));
}

// GHUD-R01..R03: nonnegative balances truncate; income previews still round.
// Negative truncation is current EAWR policy pending the inventory's
// "Negative credit balance display seam" retail captures.
[[nodiscard]] std::string credit_balance(sim::math::Fixed value);
// GHUD-S63: the reserve readout is "$ " plus the engine's localized whole number: digits grouped by thousands with
// the host locale's separator, which the engine replaces by '.' for French, Spanish and Italian. The host-locale part
// comes from the user's Windows locale (the language rule is the fallback elsewhere). `digits` may lead with '-'.
// The explicit overload takes the host separator as data (tests); an empty optional falls back to the language rule.
[[nodiscard]] std::string grouped_number(std::string_view digits, std::string_view language);
[[nodiscard]] std::string grouped_number(std::string_view digits, std::string_view language, std::optional<char> host_separator);

// TM-03..TM-06: the galactic clock's fast-forward button. A live single-human campaign has the factor and
// the clock controls; the synthetic HUD fixture keeps its own.
[[nodiscard]] bool clock_controls_admitted(std::size_t active_humans, bool fixture, bool lan_match, bool lan_gameplay) noexcept; // TM-04, TP-MP01
// Every input to the galactic clock's admission, read by the clock bar and by the Space key alike.
struct ClockGates final {
    bool tutorial_locked{}, world_allowed{}, lan_battle{};
    std::size_t active_humans{};
    bool fixture{}, lan_match{}, lan_gameplay{};
};
// The clock bar's pause button is enabled exactly when this is true: not tutorial-locked, world allowed, no LAN battle
// child holding the clock, then the solo or LAN admission above. A LAN match never switches the pause button off by
// itself (#4552).
[[nodiscard]] bool clock_controls_open(const ClockGates& gates) noexcept;
// Whether a pause/resume press is admitted: the bar's own flag when a bar exists; a bar-less view keeps the plain key
// outside a LAN match, and a LAN match keeps every gate above.
[[nodiscard]] bool pause_press_admitted(bool has_command_bar, bool bar_clock_enabled, const ClockGates& gates) noexcept;
// #7798: a pause request is always admitted; a resume request is refused while a battle prompt is pending (the original freezes
// time under the prompt until the player decides). Every presentation route (Space, the bar's button, the pause banner) asks this.
[[nodiscard]] bool pause_request_admitted(bool pause, bool battle_prompt_pending) noexcept;
// The fast-forward button is admitted exactly when the clock controls are open (#5355). Its factor: a solo campaign
// fast-forwards at 4x (TM-03); a multiplayer campaign (a LAN match or several humans) shares 2x through the agreed
// speed command, the debug build's network maximum (MP-06), since the 4x button is refused there (TM-04).
[[nodiscard]] std::optional<sim::math::Fixed> live_fast_forward_factor(bool fixture, bool live_game, bool multiplayer) noexcept;
// TM-06: the button is disabled, and its press does nothing, while paused or without a factor.
[[nodiscard]] bool fast_forward_available(bool controls_enabled, bool paused, bool has_factor) noexcept;
// TM-06: a press turns fast forward on, and off again to the normal speed (1x).
[[nodiscard]] sim::math::Fixed fast_forward_target(sim::math::Fixed current, sim::math::Fixed factor) noexcept;
// TM-05: pausing from fast forward ends it, so play returns at the normal speed.
[[nodiscard]] bool pause_ends_fast_forward(sim::math::Fixed current, std::optional<sim::math::Fixed> factor) noexcept;

// Published observer-filtered facts, copied at the presentation boundary. An
// absent value means unavailable, not zero. No scene placement/owner adapter
// is allowed to supply economic or intelligence facts here.
struct ProductionItem final {
    std::string type;
    std::string icon;
    std::string temporary_icon;
    int progress_percent{};
    sim::galactic::TypeId type_id{};
    sim::EntityId build_id{};
    std::optional<std::int64_t> price{}; // Admitted queue cost, independent of current offers.
    PlayerId builder{};                  // who bought it: only their own entry is cancellable, and only theirs stacks
    friend bool operator==(const ProductionItem&, const ProductionItem&) = default;
};

// #3931 galaxy reveal: one planet's production queues as HUD rows, ground and space apart. `describe` names a
// type and its icon (empty when the art is unknown).
struct ProductionQueueItems final {
    std::vector<ProductionItem> ground, space;
};
using DescribeProductionType = std::function<std::pair<std::string, std::string>(sim::galactic::TypeId)>;
[[nodiscard]] ProductionQueueItems production_queue_items(const sim::galactic::PlanetProduction& production,
    const DescribeProductionType& describe);

// PU-64 / WGEP-44: truncate the published retained time ratio once, exactly.
[[nodiscard]] int production_percent(std::int64_t full, std::int64_t remaining) noexcept;

// GHUD-S57: the price against the authored base price, compared as the whole credits the card shows.
enum class PriceState : std::uint8_t { normal, discounted, raised };
[[nodiscard]] PriceState build_card_price_state(const std::optional<sim::math::Fixed>& price,
    const std::optional<sim::math::Fixed>& base) noexcept;
// GHUD-S57: normal white-200, discounted green, raised red; the dark half-strength variant when the card cannot take
// another queue entry or its population does not fit (credits do not darken the text).
[[nodiscard]] std::array<std::uint8_t, 4> build_card_price_colour(PriceState state, bool buildable) noexcept;

struct ProductionChoice final {
    std::string type;
    bool current{};
    std::optional<bool> eventual;
    bool already_in_production{};
    bool base_type{};
    bool build_disabled{};
    bool space{};
    std::int64_t gui_row{-1};
    sim::galactic::TypeId type_id{};
    std::string icon;
    std::optional<sim::math::Fixed> price, base_price;
    sim::galactic::ProductionAdmission admission{sim::galactic::ProductionAdmission::unavailable};
    bool build_tab{true}; // GHUD-S90: an authored build category admits the choice.
    bool population_fits{true}; // GHUD-S57: published apart from admission, which reports credits first
    friend bool operator==(const ProductionChoice&, const ProductionChoice&) = default;
};

// WGUI-170: consume the observer's capability and purchase permission separately.
[[nodiscard]] ProductionChoice production_choice_facts(const sim::galactic::ObservedProductionOffer& row);

// #7177 / WGSI-8/9: a named hero the hover tooltip of the planet's hero icons may list (the observer's admitted heroes).
struct PlanetHeroTip final {
    PlayerId owner{};
    sim::galactic::TypeId type{};
    bool allied{};
    bool stealth{}; // GHUD-S102: the hero skips space combat, so its tooltip cell carries the stealth mark
    friend bool operator==(const PlanetHeroTip&, const PlanetHeroTip&) = default;
};

struct PlanetHudFacts final {
    ObjectId planet{};
    // Active planet effects. No sim producer publishes these yet (H062), so
    // they stay false and the icons stay absent until one does.
    bool siphon_source{}, bounty_hunter_active{}, siphon_smuggled{};
    // WGSI-11: the whole credits the local player's own siphon takes here per income calculation (smuggler tooltip).
    std::optional<std::int64_t> siphoned_credits;
    // #4375 / WGSI-1..4: named heroes the local player sees here. The ally and foreign icons belong to the red/green
    // look, the three faction icons (the command bar's good, evil and corrupt sides) to the other.
    bool hero_ally{}, hero_foreign{}, hero_good{}, hero_evil{}, hero_corrupt{}, hero_red_green{};
    std::vector<PlanetHeroTip> hero_tips;
    // #2987 / WGFI-3: a corruption transition under way shows its progress as text next to the planet (whole percent).
    std::optional<int> corruption_percent;
    bool corruption_removing{};
    bool discovered{};
    std::optional<PlayerId> observed_owner;
    // WGUI-100 tooltip/trade readers are separate from current ownership tint.
    std::optional<PlayerId> apparent_owner, apparent_allegiance_owner;
    bool apparent_allegiance_none{}; // a visible planet with no controller: the Neutral badge (empty owner alone means unknown)
    bool locally_controlled{};
    bool local_allegiance{};
    // #3931: another player's queue, shown read-only because the galaxy reveal is on.
    bool queue_revealed{};
    bool surface_accessible{};
    std::string display_name;
    std::string observed_faction;
    Rgb name_colour;
    std::optional<double> visible_income;
    std::string income_overlay;
    std::optional<std::vector<ProductionItem>> space_queue;
    std::optional<std::vector<ProductionItem>> ground_queue;
    std::vector<ProductionChoice> choices;
    std::size_t maximum_queue{};
    std::optional<std::int64_t> ground_level, space_level;
    std::optional<std::int64_t> ground_capacity, space_capacity;
    // Authored Max_Ground_Forces_On_Planet; the advanced map's unit-cap readout (name match, uncaptured).
    std::optional<std::int64_t> unit_capacity;
    std::optional<std::size_t> structures, landed_companies;
    std::optional<double> political_control;
    // #680/#682: source breakdown and visible income are separate publications.
    bool political_breakdown_known{};
    bool structures_known{}, ground_level_known{}, space_level_known{};
    // WGUI-188: quantity admitted by ground-base-level knowledge, independently of structure identity knowledge.
    std::optional<std::size_t> ground_structure_count;
    // GHUDL-15: the planet's own corruption state and the local faction's
    // corruption benefit select the status-row corruption icon.
    bool corrupted{}, local_benefits_from_corruption{};
    // Published corruption type of a corrupted planet: 0 none, else 1 + the authored per-type icon index.
    std::uint8_t corruption_type{};
    friend bool operator==(const PlanetHudFacts&, const PlanetHudFacts&) = default;
};

// #4315: a digest of every fact the planet name, income, level, status-icon and fleet-badge placement reads. The
// production queue rows (progress ticks every day) and the build choices (prices) are not read by the planet labels,
// so only whether the planet shows production activity enters. The digest is a 64-bit hash of those facts: equal
// digests mean the labels read the same facts, up to the hash's collision odds (about 2^-64 per pair).
[[nodiscard]] std::uint64_t label_placement_digest(const PlanetHudFacts& facts);

// Fills the queue rows of a planet the local observation controls and knows the production of, and, with
// the #3931 galaxy reveal on, of any planet whose production the (revealed) observation knows: those rows
// are marked `queue_revealed` and stay read-only. Returns whether the rows were published.
[[nodiscard]] bool publish_production_queue(PlanetHudFacts& facts, const sim::galactic::ObservedPlanet& observation,
    const sim::galactic::PlanetProduction* production, bool reveal, const DescribeProductionType& describe);

// WGUI-06..18/33/38/39: publish only what the local observation admits.
// Raw snapshot payloads never imply knowledge, and missing payloads stay absent.
[[nodiscard]] PlanetHudFacts observed_hud_facts(const sim::galactic::ObservedPlanet& observation,
    const sim::galactic::ObserverPlanet* planet, const sim::galactic::PlanetProduction* production,
    PlayerId observer_player, std::optional<double> basic_income = {},
    std::optional<double> actual_income = {});
// Named text adapter: localized detail wording/layout remains GPH-01's seam.
[[nodiscard]] std::string unverified_intelligence_text(const PlanetHudFacts& facts);

struct PlanetHoverLevels final {
    std::int64_t space_max{}, space_filled{}, ground_max{}, ground_filled{};
    friend bool operator==(const PlanetHoverLevels&, const PlanetHoverLevels&) = default;
};
// WGUI-188: current station level / current ground structure count, each under its own base-level knowledge gate.
// Live capacity wins; authored capacity is a local fallback and never changes the shared HUD facts.
[[nodiscard]] std::optional<std::int64_t> planet_label_ground_filled(const PlanetHudFacts&);
[[nodiscard]] PlanetHoverLevels planet_hover_levels(const PlanetHudFacts&, std::optional<std::int64_t> space_max,
    std::optional<std::int64_t> ground_max);

// #10311: Godot re-tests the hovered control on pointer motion only, so a camera pan under a still pointer left the planet
// encyclopedia on a label that had slid away (and never opened it for a label that slid under the pointer). The planet
// hover therefore re-tests the visible labels' rectangles every frame; a pointer over any other control still blocks it.
struct PlanetHoverCandidate final {
    ObjectId id{};
    float x{}, y{}, width{}, height{};
};
// `other_control_hovered`: the native hovered control exists and is not a planet name label (a button, panel or badge).
// Returns the first candidate whose rectangle contains the pointer (half-open), or 0.
[[nodiscard]] ObjectId planet_hover_under_pointer(std::span<const PlanetHoverCandidate> candidates, float pointer_x,
    float pointer_y, bool other_control_hovered);

struct QueueComponent final {
    std::string type;
    std::string icon;
    double dial{1.0};
    std::optional<int> percent;
    bool space{};
    bool visible{};
    sim::galactic::TypeId type_id{};
    sim::EntityId build_id{};
    std::uint32_t index{};
    std::optional<std::int64_t> price{};
    PlayerId builder{};
    friend bool operator==(const QueueComponent&, const QueueComponent&) = default;
};
// The queue row of the entry at `index` of one planet queue (the bar's slots and the build tray's stacks).
[[nodiscard]] QueueComponent queue_component(const ProductionItem& item, std::size_t index, bool space);

struct BuildChoiceComponent final {
    std::string type;
    std::int64_t row{-1};
    bool enabled{};
    sim::galactic::TypeId type_id{};
    std::string icon;
    std::optional<sim::math::Fixed> price;
    std::optional<bool> eventual;
    bool space{};
    sim::galactic::ProductionAdmission admission{sim::galactic::ProductionAdmission::unavailable};
    // GHUD-S57: the card's price colour (RGBA bytes) from the price-vs-base state and the buildable flag.
    std::array<std::uint8_t, 4> price_colour{255, 255, 255, 200};
    friend bool operator==(const BuildChoiceComponent&, const BuildChoiceComponent&) = default;
};

struct PlanetHudView final {
    ObjectId selected{};
    std::string name;
    Rgb name_colour;
    std::string income;
    bool ground_enabled{};
    bool space_tab{};
    bool queues_enabled{};
    bool accepts_queue{};
    std::vector<QueueComponent> queues;
    std::vector<BuildChoiceComponent> choices;
    // The planet offered at least one card before the script filter (docs/ui/tray-lua-api.md): a filter that hides
    // everything keeps the tray's handle.
    bool has_choices{};
    friend bool operator==(const PlanetHudView&, const PlanetHudView&) = default;
};

// The space and ground production tabs of the command bar: one choice for the whole campaign, not one per planet.
class ProductionTabs final {
public:
    [[nodiscard]] bool space() const noexcept { return space_; }
    // Whether the ground tab takes a press.
    [[nodiscard]] bool ground_enabled() const noexcept { return ground_enabled_; }
    void press_space() noexcept { space_ = true; }
    // False when the tab is disabled and the press did nothing.
    bool press_ground() noexcept {
        if (!ground_enabled_) return false;
        space_ = false;
        return true;
    }
    // The bar shows this planet, or none. A planet without a surface disables the ground tab and presses the space tab, so
    // space stays on for the next planet too. No planet, or an undiscovered one, leaves both tabs as they were (WGUI-34).
    void show(const PlanetHudFacts* selected) noexcept {
        if (!selected || !selected->discovered) return;
        ground_enabled_ = selected->surface_accessible;
        if (!ground_enabled_) space_ = true;
    }
private:
    bool space_{}, ground_enabled_{true};
};

struct ObjectNameComponent final {
    bool present{};
    Rgb colour;
};
// WGP-05/06 and WGUI-97: changes an existing object HUD name only. This
// does not create a name or recolour the ordinary overview name/material.
void update_object_name_colour(ObjectNameComponent& name, const Rgb* secondary, bool observed_owner) noexcept;
[[nodiscard]] double overview_name_alpha(double zoom_alpha) noexcept;

// WGUI-33/34/43..45/91. Capacity comes from component groups, never a
// simulation queue limit. Rebuilding clears every unused component/type.
// `hidden` holds upper-case type names the seat's story scripts filtered out (EawrTray.Hide_Types): they get no card on
// the bar or in the tray. Nothing else changes; the type stays buildable.
[[nodiscard]] PlanetHudView planet_hud_view(const PlanetHudFacts* selected,
    bool space_tab, std::size_t space_components, std::size_t ground_components,
    const std::set<std::string>* hidden = nullptr);
// GPD-13: show a count only when both it and the authored maximum are known.
[[nodiscard]] inline std::string advanced_map_capacity_text(const PlanetHudFacts* facts, const bool buildings) {
    if (!facts) return {};
    const auto& capacity = buildings ? facts->ground_capacity : facts->unit_capacity;
    const auto& count = buildings ? facts->structures : facts->landed_companies;
    if (!capacity || !count || *capacity <= 0) return {};
    return std::to_string(*count) + "/" + std::to_string(*capacity);
}
// GHUD-R45: the Planet Info dialog title is "<caption> <localized planet name>"; the name is the planet
// HUD fact (display_name), never the campaign location id. An undiscovered planet has no name: caption only.
[[nodiscard]] inline std::string planet_info_title(const std::string& caption, const PlanetHudFacts* facts) {
    return facts && !facts->display_name.empty() ? caption + " " + facts->display_name : caption;
}
// Planet Info dialog geometry (#5854): the panel is sized from the window (half its width, clamped so small windows
// still fit it), scrolls vertically only, and CLOSE keeps a fixed size whose whole rectangle is its hit area.
struct PlanetInfoLayout { float panel_width{}, panel_height{}, close_width{}, close_height{}, panel_x{}, panel_y{}; };
[[nodiscard]] inline PlanetInfoLayout planet_info_layout(float window_width, float window_height) {
    const float width = std::min(window_width, std::max(360.0F, std::min(960.0F, window_width * 0.5F)));
    const float height = std::max(200.0F, window_height * 0.8F);
    const float panel_height = std::min(height, window_height);
    return {width, panel_height, 160.0F, 32.0F, (window_width - width) * 0.5F,
        (window_height - panel_height) * 0.5F};
}
// GHUD-S91..92: row zero starts at slot 1, all other rows at slot 0;
// each advances by two, preserves input order and drops overflow.
[[nodiscard]] std::vector<std::optional<std::size_t>> production_choice_slots(
    const std::vector<BuildChoiceComponent>& choices, std::size_t component_count);
// GHUD-S91/S92: how many numbered production slots the layer authors: one past the highest `b_Create_NN` (two digits, NN below
// `limit`, the row-count constant) among its components, in whatever group the layer files them. A mod may file the slots past
// the sixteenth under another group; one retail capture of a Remake build bar (Calamari, space tab: 20 icons in each row, no
// scroll control, #7905) shows the original drawing them all and cutting what does not fit.
[[nodiscard]] std::size_t production_slot_count(const data::ui::CommandBarCatalog& catalog, std::size_t limit);

// WGUI-40: local allegiance only, space queue before ground queue. The icon is
// the status component's own authored texture, not the queued object's icon.
[[nodiscard]] bool production_activity(const PlanetHudFacts& planet);

// GHUDL-15: the status-icon row under a planet's name. Icons keep the
// authored component order and sit left to right; only icons whose facts the
// viewer publishes are listed (the conflict icon has no producer yet and is absent, never guessed; the bounty
// hunter icon waits for the sim's bounty effect, #4375).
enum class PlanetStatusIcon : std::uint8_t { build, corruption_info, corruption_type, smuggler, bounty_hunter, smuggled,
    hero_ally, hero_foreign, hero_good, hero_evil, hero_corrupt };
// The per-type icon shows only while the corruption filter is on; the information icon is not gated by it.
[[nodiscard]] std::vector<PlanetStatusIcon> planet_status_icons(const PlanetHudFacts& planet, bool corruption_layer = false);
// Texture name an icon kind draws from the authored lists: the first build
// icon token, or the corruption list entry after the per-type icons. Empty
// when the list is shorter than authored data requires (a mod may author
// fewer entries); the row then draws nothing for that kind.
inline constexpr std::size_t corruption_information_icon_index = 8;
// GHUD-S99: reference units the galactic build bar keeps between its right edge and the screen's right edge (and its left
// edge once the bar has to move).
inline constexpr float command_bar_right_margin_units = 6.0F;
// Effect icons (GHUD-S55 order: build, smuggler, bounty, smuggled, corruption).
// Each draws the first icon of its own authored component (`g_smuggler`,
// `g_bounty_hunter`, `g_smuggled`); empty when that component has no icon.
[[nodiscard]] std::string status_effect_component_name(PlanetStatusIcon kind);
// WGSI-3: a hero icon draws one alternate texture of the authored `g_hero` list: 0 you, 1 enemy, 2..4 the good,
// evil and corrupt side. Empty when a mod authors a shorter list.
[[nodiscard]] bool is_hero_status_icon(PlanetStatusIcon kind) noexcept;
// WGSI-4: which of the command bar's three sides a faction name is, ASCII case-insensitive. A side the data does not
// name (an empty name) matches nothing, so a mod faction without a side name never takes a hero icon.
enum class HeroSide : std::uint8_t { none, good, evil, corrupt };
[[nodiscard]] HeroSide hero_side(std::string_view faction, std::string_view good, std::string_view evil,
    std::string_view corrupt) noexcept;
[[nodiscard]] std::string hero_status_icon_name(PlanetStatusIcon kind, const std::vector<std::string>& alternates);
// WGSI-9: the hero types, in listing order, the tooltip of a hero icon shows. The ally icon lists the allied heroes, the
// foreign icon the heroes that are not allied, a faction icon the heroes whose owner is of that command bar side
// (`side_of` names the side of an owner). Any other icon kind lists nothing.
[[nodiscard]] std::vector<sim::galactic::TypeId> hero_tooltip_types(const std::vector<PlanetHeroTip>& heroes,
    PlanetStatusIcon kind, const std::function<HeroSide(PlayerId)>& side_of);
// The same listing as the heroes themselves (the tooltip cells need each one's stealth flag).
[[nodiscard]] std::vector<PlanetHeroTip> hero_tooltip_heroes(const std::vector<PlanetHeroTip>& heroes,
    PlanetStatusIcon kind, const std::function<HeroSide(PlayerId)>& side_of);
// WGSI-8: the slot grid of an icon tooltip. Items are placed in reverse listing order, each into the first free slot of
// a six-per-row grid (at most 36), so the last item takes the first slot. `slots[i]` is item i's column and row (rows
// run downward); `columns` is the widest occupied row and `rows` the occupied row count.
struct TooltipSlot final {
    std::size_t column{}, row{};
    friend bool operator==(const TooltipSlot&, const TooltipSlot&) = default;
};
struct TooltipSlots final {
    std::vector<TooltipSlot> slots;
    std::size_t columns{}, rows{};
};
inline constexpr std::size_t tooltip_slot_columns = 6, tooltip_slot_capacity = 36;
[[nodiscard]] TooltipSlots tooltip_icon_slots(std::size_t count);
[[nodiscard]] std::string status_effect_icon_name(PlanetStatusIcon kind, const std::vector<std::string>& component_icons);
// Previous/next planet buttons (`b_planet_left`/`b_planet_right`): step through
// an ordered list of planet ids with wrap-around. The list order and filter
// are not yet confirmed against retail (#5628 Q6). Returns the current id when
// the list is empty or has one entry, and the first (next) or last (previous)
// entry when the current id is not in the list.
enum class PlanetStep : std::uint8_t { previous, next };
[[nodiscard]] ObjectId step_planet(const std::vector<ObjectId>& ordered, ObjectId current, PlanetStep step) noexcept;
[[nodiscard]] std::string status_icon_texture_name(PlanetStatusIcon kind,
    const std::vector<std::string>& build_tokens, const std::vector<std::string>& corruption_icons,
    std::uint8_t corruption_type = 0);
// Row anchor in HUD units, Y up, from the projected planet point: the
// conflict component's offset X, and its offset Y shifted by the credit
// row's offset while the credit layer is on and the base icon's default
// offset while the level layer is on.
struct StatusRowOrigin final { double x{}, y{}; };
[[nodiscard]] StatusRowOrigin status_row_origin(double conflict_x, double conflict_y,
    std::optional<double> credit_offset_y, std::optional<double> base_icon_offset_y) noexcept;
// Centres of icons of the given widths laid out edge to edge from origin_x.
[[nodiscard]] std::vector<double> status_row_centres(double origin_x, const std::vector<double>& widths);

// WGFI-3: the transition's progress as the whole percent the text shows (truncated, clamped to 0..100).
[[nodiscard]] int corruption_transition_percent(float fraction) noexcept;

// WGSI-11: the smuggler icon's tooltip fills its authored text's %d with the siphoned credits rounded to the nearest
// whole credit (halves away from zero).
[[nodiscard]] std::int64_t siphon_tooltip_credits(sim::math::Fixed siphoned) noexcept;

// WGCI-1: the encyclopedia popup of a per-type corruption icon. `type` is the published corruption type (0 none, then the
// eight authored types in order), so the authored lists are read at `type - 1`. The header icon is the type's entry of the
// mission-requirement icon list, the title the type's entry of the planet-icon encyclopedia name list and the body its
// entry of the description list; a list that is too short for the type leaves that part empty (a mod may author fewer),
// and a type without a name opens nothing.
struct CorruptionIconEncyclopedia final {
    std::string icon, name_key, description_key;
    friend bool operator==(const CorruptionIconEncyclopedia&, const CorruptionIconEncyclopedia&) = default;
};
[[nodiscard]] std::optional<CorruptionIconEncyclopedia> corruption_icon_encyclopedia(std::uint8_t type,
    const std::vector<std::string>& requirement_icons, const std::vector<std::string>& names,
    const std::vector<std::string>& descriptions);
// WGCI-2: the plain tooltip line of the information icon (an uncorrupted planet while the local faction benefits from
// corruption); the per-type icon has no plain tooltip.
inline constexpr std::string_view corruption_information_tooltip_key = "TEXT_TOOLTIP_CLICK_FOR_INFO";

// GHUDL-18: the filter controls the authored icon; unknown ownership uses grey. #6053: retail builds the icon from
// the command-bar mega texture only (debug build: no atlas entry, no quad), so a
// name outside it draws nothing; an atlas entry keeps its own size.
// Insert a new overlay below the name, while keeping a ring at the front. `name_index`
// is the existing name's index, or the child count when there is no name yet.
[[nodiscard]] inline std::size_t planet_overlay_slot(bool ring, std::size_t children, std::size_t name_index) noexcept {
    return ring ? 0 : (name_index < children ? name_index : children);
}

struct BonusIconStyle final { bool visible{}; Rgb tint{}; };
[[nodiscard]] BonusIconStyle planet_bonus_icon_style(bool layer_visible, const std::string& icon, bool in_command_atlas,
    float alpha, const Rgb* owner_colour) noexcept;

// #9397: the ring drawn around each overview planet (`g_planet_ring`): the owner's colour (Neutral while ownership is
// unknown: the caller passes the observed name colour) and the component's authored colour alpha (0..255) times the overview
// fade. The authored RGB is not used.
struct PlanetRingStyle final { bool visible{}; Rgb tint{}; float alpha{}; };
[[nodiscard]] PlanetRingStyle planet_ring_style(const Rgb* owner_colour, int component_alpha, float fade) noexcept;

// #6756 (same rule as #6053): every command-bar icon component (the planet bonus icon, the weather icon on the opened map
// and in the planet card header) is set from the command-bar mega texture, so a name that is not an entry of it draws
// nothing, whatever other texture the mod ships under that name (a mod may author a full-screen loading picture there).
// A missing atlas holds no entry.
using CommandBarIconAtlasCache = std::map<std::string, bool, std::less<>>;
// Cache belongs to one mounted atlas; clear it when that atlas changes.
[[nodiscard]] bool command_bar_icon_in_atlas(const assets::MegaTexture* atlas, std::string_view icon,
                                            CommandBarIconAtlasCache& cache);

// #6756: a text component's authored Scale sizes its glyphs (the Remake chain's population readout authors 0.7): the
// glyph raster height at the natural size, scaled and rounded, never below one pixel; no scale (1) keeps the natural size.
[[nodiscard]] inline int scaled_glyph_pixels(const int natural_pixels, const float scale) noexcept {
    return std::max(1, static_cast<int>(static_cast<float>(natural_pixels) * scale + 0.5F));
}

// GPI-10 (legacy #6756): the Planet Info dialog's weather picture is the planet's weather icon name with its first four characters
// replaced by the loading-picture prefix, whatever the name: a stock `i_pa_weather_sun.tga` reads
// `load_weather_sun.tga`, and a name authored as `Loadscreens/<file>` reads the same path.
[[nodiscard]] inline std::string planet_info_weather_picture(const std::string& icon) {
    return icon.empty() ? std::string{} : "load" + icon.substr(std::min<std::size_t>(4, icon.size()));
}

// GHUDL-18: centre of a texture of the given size
// placed at the authored offset (x right, y up) from the planet anchor, scaled by the UI scale.
// Component scale sizes the artwork independently; it never scales the offset.
struct BonusIconRect final { double x{}, y{}, width{}, height{}; };
[[nodiscard]] BonusIconRect planet_bonus_icon_rect(double anchor_x, double anchor_y, double offset_x, double offset_y,
    double ui_scale, double texture_width, double texture_height, double component_scale = 1.0) noexcept;

[[nodiscard]] std::string production_denial_text(sim::galactic::ProductionAdmission admission);

struct PlayerHudFacts final {
    std::optional<std::uint64_t> fiscal_cycle;
    std::optional<double> next_income;
    std::optional<std::uint64_t> population_with_production;
    std::optional<std::uint64_t> population_capacity;
    std::optional<std::int64_t> displayed_tech;
    bool hide_tech{};
};
struct PlayerHudView final {
    std::string cycle;
    std::string next_income;
    std::string population;
    std::string technology;
    friend bool operator==(const PlayerHudView&, const PlayerHudView&) = default;
};
[[nodiscard]] PlayerHudFacts published_player_hud_facts(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId observer_player);
// HCB-61: the campaign tactical technology label shows the highest DISPLAYED technology (internal current technology
// plus the faction's Displayed_Tech_Level_Adjustment, WGEP-99) among the local player and the players allied to it.
// Gameplay keeps the raw value. Absent when the local player has no account or faction row.
[[nodiscard]] std::optional<std::int64_t> allied_displayed_tech(const sim::galactic::PlayerEconomySetup& accounts,
    const sim::galactic::EconomyCorruptionState& factions, const std::vector<sim::galactic::ControlRelation>& relations,
    PlayerId local);
[[nodiscard]] std::optional<std::int64_t> allied_displayed_tech(const sim::galactic::GalacticSnapshot& snapshot, PlayerId local);
// The value the host hands a campaign space battle (MapMode::Options::campaign_displayed_tech). A LAN/co-op campaign is a
// multiplayer game, and multiplayer space hides the label (HCB-61): no value.
[[nodiscard]] inline std::optional<std::int64_t> campaign_battle_displayed_tech(
    const sim::galactic::GalacticSnapshot* snapshot, PlayerId local, bool multiplayer) {
    if (multiplayer || !snapshot) return std::nullopt;
    return allied_displayed_tech(*snapshot, local);
}
[[nodiscard]] std::string income_forecast_text(const sim::galactic::EconomyForecast* forecast);
[[nodiscard]] std::string income_overlay_text(double income);

// #2909: a build card's authored Blank_/Disabled_Texture_Name list is indexed by the production tab (ground 0,
// space 1); an index past the list has no entry, never a fallback to the first.
[[nodiscard]] std::string_view build_card_pad(std::span<const std::string> authored, bool space_tab) noexcept;

// WGUI-35: previews are already computed immutable inputs, never ledger reads
// or collection calls. Unknown values clear rather than retaining stale text.
[[nodiscard]] PlayerHudView player_hud_view(const PlayerHudFacts& facts, std::string_view cycle_label,
    std::string_view technology_label = {});

} // namespace eawr::viewer::galactic
