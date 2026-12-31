#pragma once

#include "ground_sheet_mesh.hpp"
#include "live_session_view.hpp"
#include "path_line_view.hpp"
#include "script_highlight_view.hpp"
#include "squadron_pick_index.hpp"

#include "eawr/data/xml_fwd.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/text_line.hpp>
#include <godot_cpp/classes/plane_mesh.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace eawr::presentation::godot_backend {

// #424: FoC's battle UI in the world (docs/behaviour/foc-battle-world-ui.md), drawn for the live
// battle's local player: the selection circle lying flat under each selected own unit (a 3D quad,
// so the ship hides the part of the ring behind it), and on the battle input's canvas the shield
// and health bars, the squadron icons and the hardpoint reticles of the hovered ship. The rules are
// presentation::ui::world_ui; this class resolves the art and the per-type data and draws. It only
// reads the live view (snapshots, the start's squadrons and colours); nothing reaches the session.
class WorldUiView final {
public:
    explicit WorldUiView(godot::Node3D& host);
    ~WorldUiView();
    WorldUiView(const WorldUiView&) = delete;
    WorldUiView& operator=(const WorldUiView&) = delete;

    // Resolves the art (the faction's selection ring, the command bar atlas, the reticle textures)
    // and each unit type's GUI tags. Never fails the view: what does not resolve is reported.
    // With `enqueue` the work is load steps queued in order (the unit types in slices of a few milliseconds); the
    // filesystem, catalog and live view must outlive them.
    void prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                 const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue = nullptr);
    void set_group_fonts(godot::Ref<godot::Font> icon, godot::Ref<godot::Font> bracket);

    struct Frame final {
        const std::vector<ui::BattleUnit>* units{};
        const ui::Selection* selection{};
        std::optional<std::size_t> hovered;      // index into units: the unit (or craft) under the pointer
        std::optional<sim::EntityId> hovered_icon; // the squadron whose icon is under the pointer
        std::optional<std::array<float, 2>> pointer;
        std::optional<camera::TacticalFrame> camera;
        std::array<float, 2> viewport{};
        std::function<std::optional<std::array<float, 2>>(const ui::Vec3f&)> project;
        const BattleScene* scene{};
        std::function<std::optional<ui::PickRay>(std::array<float, 2>)> ray;
        const LiveSessionView* live{};
        const ui::AbilityState* abilities{}; // the same provider as the unit cards
        struct AreaPreview final { std::array<float, 3> position; float radius; };
        std::optional<AreaPreview> area_preview;
        struct StrikePreview {
            sim::tactical::LandStrikeKind kind;
            std::array<float, 2> centre;
            bool valid{};
        };
        std::optional<StrikePreview> strike_preview;
        // #848 V-5d: false while either overview level is on: no unit bracket (health and shield
        // bars) draws. Circles, squadron icons and reticles do not read it (V-5e).
        bool waypoints{};
        bool brackets{true};
        bool visible{true}; // movie mode hides all world UI, including existing circle instances
    };
    // Poses the circles and draws the rest into `canvas_item` (already cleared by the caller).
    void draw(const Frame& frame, godot::RID canvas_item);
    void follow_waypoint_lighting(const GodotRenderer& renderer);
    // OPC-18: keeps a battle script's Highlight / Highlight_Small call for the marker view; false for any other call.
    bool stage_script_highlight(const platform::LivePresentationCall& call) { return highlights_->stage(call); }
    // The squadron whose icon the last drawn frame put under `point`.
    [[nodiscard]] std::optional<sim::EntityId> icon_at(std::array<float, 2> point) const;
    // The centre of squadron `squadron`'s icon in the last drawn frame.
    [[nodiscard]] std::optional<std::array<float, 2>> icon_centre(sim::EntityId squadron) const;
    // WU-41: entity owns the HardPoints slot. Selection can belong to a land squad instead.
    struct ReticleHit final {
        sim::EntityId entity{};
        std::uint32_t hardpoint{};
        sim::EntityId selection{};
    };
    void refresh_land_reticles(const LiveSessionView& live, const BattleScene& scene,
                               const std::vector<ui::BattleUnit>& units);
    [[nodiscard]] std::optional<ReticleHit> reticle_at(std::array<float, 2> point) const;
    // The centre of that hardpoint's reticle in the last drawn frame.
    [[nodiscard]] std::optional<std::array<float, 2>> reticle_centre(sim::EntityId entity, std::uint32_t hardpoint) const;
    // WU-42: an attack order on a hardpoint flashes its reticle for 60 render services.
    void flash_reticle(sim::EntityId entity, std::uint32_t hardpoint);
    // One render service: counts the flash down. Called once per frame, not per draw.
    void service();
    // #550: the last drawn frame's icons as selectable units (the squadron, its type, the icon's
    // centre as its screen point), so a double click on an icon selects by icon like a unit's by model.
    [[nodiscard]] std::vector<ui::BattleUnit> icon_units() const;
    [[nodiscard]] std::vector<ui::SquadronIcon> box_icons() const;
    [[nodiscard]] std::optional<ui::BattleUnit> icon_hit(std::array<float, 2> point) const;
    // The report's "world_ui" member, followed by ",\n".
    void write_report(std::ostream& output) const;
    // What the last drawn frame drew (#848's per-level samples).
    struct Drawn final {
        std::size_t circles{};
        std::size_t health_bars{};
        std::size_t shield_bars{};
        std::size_t icons{};
        std::size_t reticles{};
    };
    // The path line's counters for the report (zero while the tag is off).
    [[nodiscard]] const PathLineView* path_line_view() const noexcept { return path_lines_.get(); }
    [[nodiscard]] Drawn drawn() const {
        return {circles_drawn_, health_bars_, shield_bars_, icons_.size(), reticles_drawn_};
    }

private:
    void prepare_waypoints(const vfs::Vfs& filesystem, const std::shared_ptr<GodotShaderCache>& shaders);
    void draw_waypoints(const Frame& frame, godot::RID canvas_item);
    void draw_path_lines(const Frame& frame);
    // #8454 debug aid: `--eawr-debug-height-stalks` draws a stalk from each unit to Z = 0 with an id, type and Z label.
    void draw_height_stalks(const Frame& frame, godot::RID canvas_item);
    void draw_owner_name(const Frame& frame);
    // #8872: (re)build the owner rows from the live controller policy, for the battle side every seat fights for.
    void refresh_owner_roster(const LiveSessionView& live);
    ui::OwnerRosterGate owner_gate_;
    std::optional<data::ui::TextDatabase> owner_text_;
    std::map<std::string, std::string> owner_faction_names_; // faction -> its caption, for the owner rows
    godot::CanvasLayer* owner_layer_{};
    godot::RID owner_canvas_;
    std::vector<ui::ObserverOwner> owner_roster_;
    std::vector<godot::Ref<godot::TextLine>> owner_lines_;
    int owner_pixels_{};
    const ui::ObserverOwner* owner_shown_{};
    sim::EntityId owner_entity_{};
    std::unique_ptr<GodotRenderer> waypoint_renderer_;
    std::unique_ptr<ScriptHighlightView> highlights_; // OPC-18
    // PL-01..PL-04: the selected-ship path line; present only while GameConstants sets
    // ShouldDisplayPredictionPaths.
    std::unique_ptr<PathLineView> path_lines_;
    std::vector<ui::PathLineShip> path_line_ships_;
    godot::Color path_line_texel_{1.0F, 1.0F, 1.0F, 1.0F};
    std::vector<sim::AssetId> waypoint_assets_;
    std::string waypoint_model_, waypoint_texture_;
    godot::Color waypoint_colour_{128.0F / 255.0F, 128.0F / 255.0F, 128.0F / 255.0F, 1.0F};
    float waypoint_dash_{}, waypoint_gap_{}, waypoint_velocity_{};
    ui::WaypointDashClock waypoint_clock_;
    std::size_t waypoint_paths_{}, waypoint_flags_{}, waypoint_lines_{}, waypoint_loops_{};
    std::size_t waypoint_stubs_omitted_{};
    std::size_t max_waypoint_paths_{}, max_waypoint_flags_{};
    struct HardpointUi final {
        ui::HardpointReticleArt art; // independent authored art for each marker state
        std::string tooltip; // WU-51: localised HardPoint Tooltip_Text
        bool targetable{};
        std::array<float, 3> local{};
        std::optional<std::uint32_t> land_bone;
    };
    struct TypeUi final {
        std::string name;
        std::optional<float> circle_side;
        ui::BarSize bar{ui::BarSize::medium};
        float bounds_scale{1.0F};
        bool hide_health_bar{};
        bool bar_admitted{};
        bool shielded{};
        bool selectable{};
        std::string icon;  // Icon_Name
        bool team{}; // WSU-54: team brackets use the authored lift
        bool hero_head{}; // WU-47: named identity or Show_Hero_Head
        float layer_z{};   // Layer_Z_Adjust: the height of a combat cell point of this craft type (WU-26)
        float max_thrust{}; // WSU-34: the leader type accelerates the icon's world anchor
        struct HealingBlob final {
            godot::Ref<godot::PlaneMesh> mesh;
            godot::Ref<godot::ShaderMaterial> ground_material; // the same art on land ground, made when first drawn there
            float diameter{};
            std::string material;
            std::array<std::uint8_t, 4> colour{};
        };
        std::vector<HealingBlob> healing_blobs;
        std::vector<HardpointUi> hardpoints;
        std::array<std::uint32_t, 2> abilities{};
        std::array<std::optional<godot::Rect2>, 2> ability_regions{};
        std::array<godot::RID, 2> ability_textures{}; // the atlas, or a mod's loose icon
        std::array<std::string, 2> ability_icons{};
    };
    struct GroupText final {
        godot::Ref<godot::Font> font;
        int points{9};
        int pixels{};
        std::array<float, 2> offset{};
        godot::Color colour{1, 1, 1, 1};
        bool outline{true};
        std::array<godot::Ref<godot::TextLine>, ui::control_group_count> digits;
    };
    struct OverlayRow final {
        sim::EntityId entity{};
        std::uint32_t ability{};
        bool squadron{};
        float x{}, y{}, width{}, height{};
        std::string icon{};
    };
    struct GroupRow final {
        sim::EntityId entity{};
        std::size_t group{};
        bool squadron{};
        float x{}, y{};
    };
    struct Icon final {
        sim::EntityId squadron{};
        sim::tactical::TypeId type{};
        bool own{};
        bool hostile{};
        bool selectable{};
        float min_x{}, min_y{}, max_x{}, max_y{};
    };
    struct Reticle final {
        sim::EntityId entity{};
        std::uint32_t hardpoint{};
        float min_x{}, min_y{}, max_x{}, max_y{};
        sim::EntityId selection{};
    };
    struct Flash final {
        sim::EntityId entity{};
        std::uint32_t hardpoint{};
        std::uint32_t services{};
    };
    static constexpr std::uint32_t flash_frames = 60;
    [[nodiscard]] godot::Ref<godot::ImageTexture> standalone(const vfs::Vfs& filesystem, const std::string& name);
    // The unit types' icon files are decoded on reader threads while the type steps run; standalone() takes what a reader
    // has finished (the same texture assets::load_texture returns) and decodes the rest itself. Load steps, main thread.
    // `extra_textures` names more standalone textures a type's step will ask for (its hardpoints' reticles), offered after the
    // type's icon; it runs on the offering worker and must only read data nothing writes during the type steps.
    using TypeTextures = std::function<std::vector<std::string>(const units::UnitType&)>;
    void start_icon_read_ahead(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                               TypeTextures extra_textures = {});
    void finish_icon_read_ahead();
    [[nodiscard]] std::optional<godot::Rect2> atlas_region(const std::string& name) const;
    void place_circles(const Frame& frame);
    void draw_garrison_flag(godot::RID canvas_item, sim::EntityId entity, std::array<float, 2> bracket, float width,
                            float bounds_scale, float ui_scale);
    void place_healing_blobs(const Frame& frame);
    void draw_bars(const Frame& frame, godot::RID canvas_item, float ui_scale);
    void draw_icons(const Frame& frame, godot::RID canvas_item, float ui_scale);
    void draw_identity(const Frame& frame, godot::RID canvas_item, sim::EntityId entity,
                       const TypeUi& type, sim::tactical::PlayerId owner, bool hostile,
                       std::array<float, 2> screen, float health, float ui_scale);
    void prepare_digits(GroupText& text, float ui_scale);
    void draw_group(const Frame& frame, godot::RID canvas_item, sim::EntityId entity,
                    std::array<float, 2> anchor, bool squadron, float ui_scale);
    void draw_abilities(const Frame& frame, godot::RID canvas_item, sim::EntityId entity,
                        const TypeUi& type, bool ally, std::array<float, 2> anchor,
                        bool squadron, float bar_height_pixels, float ui_scale);
    // WU-25: the dogfighting squadrons' combat cells from the latest snapshot.
    void update_grid(const Frame& frame);
    void draw_reticles(const Frame& frame, godot::RID canvas_item);
    [[nodiscard]] std::optional<ui::Vec3f> land_anchor(const LiveSessionView& live, const BattleScene& scene,
        const ui::BattleUnit& unit, const HardpointUi& part, std::size_t slot) const;

    godot::Node3D* host_{};
    std::map<sim::tactical::TypeId, TypeUi> types_;
    struct LandTeamStyle {
        ui::BarSize size{ui::BarSize::small};
        bool hide_health_bar{};
        std::optional<float> circle_side; // WU-02b: one ring round the whole team
        float bounds_scale{1.0F};         // WU-39a: the flag's scale
    };
    std::map<sim::tactical::TypeId, LandTeamStyle> land_team_bars_;
    godot::Ref<godot::ImageTexture> ring_;
    ui::Rgb ring_tint_{0, 255, 0};
    godot::Ref<godot::StandardMaterial3D> ring_material_;
    godot::Ref<godot::PlaneMesh> ring_mesh_;
    godot::Ref<godot::PlaneMesh> area_preview_mesh_;
    godot::Ref<godot::StandardMaterial3D> area_preview_material_;
    godot::RID area_preview_instance_;
    godot::Ref<godot::ShaderMaterial> area_ground_material_; // the same art on land ground, made when first drawn there
    GroundRing area_ground_;
    struct StrikeArt {
        float side{};
        godot::Ref<godot::ShaderMaterial> valid, blocked;
    };
    StrikeArt bombing_art_, bombardment_art_;
    GroundRing strike_ground_;
    godot::RID strike_instance_;
    std::optional<bool> strike_preview_valid_;
    float strike_preview_side_{};
    float area_preview_scale_{1.0F};
    std::optional<float> area_preview_side_drawn_;
    godot::RID scenario_;
    std::size_t healing_blobs_drawn_{};
    std::vector<TypeUi::HealingBlob> healing_blobs_last_;
    std::vector<godot::RID> healing_blob_instances_;
    std::vector<GroundRing> healing_blob_grounds_; // parallel to healing_blob_instances_
    struct Circle final {
        std::array<float, 3> at{};
        float side{};
        bool garrison{}; // WU-02c: a land garrison unit's own ring material
    };
    std::vector<Circle> circle_scratch_;
    std::vector<godot::RID> circles_;  // RenderingServer instances of ring_mesh_ (or of a ground ring)
    std::vector<GroundRing> ground_circles_; // WU-02a: the land rings, parallel to circles_
    // WU-02b: the land ring materials. Each is the cut-out mask pass chained to the ring pass.
    godot::Ref<godot::ShaderMaterial> land_ring_material_, land_garrison_material_;
    std::vector<godot::Ref<godot::ImageTexture>> land_ring_art_;
    bool land_ring_fallback_{}; // the faction's land art did not resolve, so the land ring shows the space ring's picture
    [[nodiscard]] godot::Ref<godot::ShaderMaterial> land_ring_material(const vfs::Vfs& filesystem, const std::string& material,
        std::string* texture_name);
    godot::Ref<godot::ImageTexture> atlas_;
    std::map<std::string, godot::Rect2> atlas_regions_;
    std::map<std::string, godot::Ref<godot::ImageTexture>> component_textures_;
    [[nodiscard]] godot::RID art_texture(const std::string& name) const;
    std::map<std::string, godot::Ref<godot::ImageTexture>> reticles_;
    GroupText icon_group_;
    GroupText bracket_group_;
    float bracket_icon_scale_{1.0F};
    std::array<float, 2> squadron_ability_offset_{};
    bool ability_art_enabled_{true}; // WU-46: presentation-only GPU regression control.
    std::array<float, 2> second_ability_offset_{};
    std::vector<OverlayRow> ability_rows_;
    std::vector<GroupRow> group_rows_;
    std::vector<Icon> icons_;
    std::vector<Reticle> reticle_rects_;  // the hovered unit's reticles of the last drawn frame
    std::optional<ui::HardpointReticleSizes> reticle_sizes_;
    std::optional<Flash> flash_;
    godot::Ref<godot::Font> tooltip_font_;
    godot::Ref<godot::Font> tooltip_small_font_;
    int tooltip_points_{7};
    bool height_stalks_{};                                   // the debug flag, read once; OFF costs one branch
    std::vector<godot::Ref<godot::TextLine>> stalk_labels_;  // pooled label lines, grown on demand
    int tooltip_small_points_{5};
    godot::Ref<godot::TextLine> tooltip_line_;
    std::string tooltip_text_;
    const HardpointUi* tooltip_source_{};
    int tooltip_percent_{-1};
    int tooltip_pixels_{};
    std::optional<ReticleHit> tooltip_hit_;
    float tooltip_health_{};
    std::array<float, 4> tooltip_rect_{};
    std::size_t flashes_started_{};
    ui::CombatGrid grid_;
    ui::CombatIconGrid icon_grid_;
    float gripper_snap_distance_{};
    struct AuthoredQuad final {
        std::string_view role, texture;
        std::array<float, 4> rect{};
    };
    std::vector<AuthoredQuad> identity_quads_;
    struct BarGeometry final {
        sim::EntityId entity{};
        float x{}, y{}, width{}, height{}, lift{}, spacing{};
    };
    std::vector<BarGeometry> bar_geometry_;
    ui::WorldUiSettings settings_;
    float identity_scale_{};
    std::string identity_blank_, identity_hover_, identity_selected_, identity_fallback_icon_, garrison_icon_;
    std::string slot_empty_, slot_filled_;
    float slot_scale_{1.0F};
    std::array<float, 2> identity_upper_offset_{};
    struct IdentityBar final {
        float scale{};
        std::array<float, 2> offset{};
        std::vector<std::string> back, overlay;
        int max_level{};
        bool smooth{}, pixel_align{};
    } identity_bar_;
    void draw_identity_bar(godot::RID canvas_item, std::array<float, 2> centre, float fraction, float ui_scale);
    bool identity_pixel_align_{true};
    struct IdentityGeometry final {
        sim::EntityId entity{};
        std::array<float, 2> centre{};
        ui::SquadronIconRect frame{}, inner{};
        ui::Rgb tint{}; // WU-21: the unselected frame's owner tint
        sim::tactical::PlayerId owner{};
        ui::Rgb icon_tint{}; // WU-21a (#9033): the icon image's modulate (owner colour, or white: frame only)
    };
    std::vector<IdentityGeometry> identity_geometry_;
    struct GridSample final {
        double tick{};
        ui::CombatCell cell{};
        std::array<float, 2> screen{};
    };
    struct ArrivalIconSample final {
        double tick{};
        std::array<float, 3> desired{};
        std::array<float, 3> craft_centre{};
        std::array<float, 3> anchor{};
        bool arriving{};
        bool drawn{};
    };
    struct IconSample final {
        std::uint64_t frame{};
        double tick{};
        std::array<float, 2> screen{};
        bool drawn{};
        bool grid{};
        std::array<float, 3> anchor{}, desired{};
        bool resumed{};
        bool admitted{};
    };
    struct Gripper final {
        ui::SquadronIconAnchor motion{};
        ui::Vec3f desired{};
        std::uint64_t last_drawn_frame{};
        std::optional<std::uint64_t> slid_frame; // WSU-34: the live frame whose step the anchor has taken.
        bool idle{}; // WSU-34: idle-grid ownership, not the craft locomotor's idle state.
        std::optional<ui::CombatCell> settled_cell;
        std::array<GridSample, 256> grid_samples{};
        std::size_t grid_sample_count{};
        std::array<IconSample, 256> icon_samples{};
        std::size_t icon_sample_count{};
        std::uint64_t last_arrival_tick{};
        std::array<ArrivalIconSample, 512> arrival_samples{};
        std::size_t arrival_sample_count{};
        std::size_t arrival_samples_dropped{};
    };
    SquadronPickIndex squadron_picks_;
    std::map<sim::EntityId, Gripper> grippers_;
    std::uint64_t icon_frame_{};
    std::size_t grid_icons_{};
    std::size_t max_grid_icons_{};
    std::vector<std::string> unresolved_;
    std::string ring_source_;
    std::string land_ring_source_, land_ring_texture_;
    // Report evidence: what the last frame drew, and the most at once.
    std::size_t circles_drawn_{};
    std::size_t health_bars_{};
    std::size_t shield_bars_{};
    std::size_t reticles_drawn_{};
    std::size_t tracked_reticles_{};
    std::vector<std::string> bar_rows_;   // entity:health level:shield level, last frame
    std::vector<std::string> icon_rows_;  // squadron:state:level, last frame
    std::vector<std::string> flag_rows_;  // squadron:x=,y= of a launched squadron's flag, last frame (#632)
    std::set<std::string> flags_seen_;    // every squadron that showed the flag
    std::vector<std::string> bracket_flag_rows_;  // unit:x=,y= of the flag on a marked ally's bracket, last frame (#6931)
    std::set<std::string> bracket_flags_seen_;    // every unit whose bracket showed the flag
    std::size_t max_circles_{};
    std::size_t max_reticles_{};
    std::array<float, 2> reticle_size_{};  // the last reticle drawn, pixels (WU-31)
    std::size_t max_health_bars_{};
    // Declared last: the offering worker ends before the read-ahead it feeds is destroyed.
    std::unique_ptr<scene::TexturePrefetch> icon_read_ahead_;
    std::future<void> icon_read_ahead_offers_;
};

} // namespace eawr::presentation::godot_backend
