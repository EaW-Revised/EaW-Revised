#pragma once

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <map>
#include <span>
#include <unordered_set>
#include <vector>

// #82 P2-19: the local player's battle selection (docs/behaviour/foc-battle-selection.md). Picking,
// click, box, type and control-group selection follow the FoC debug build's in-battle UI and player
// rules; where the remake stands in for an engine query (a model's collision mesh, the render scene's
// rectangle query) the note says so. Presentation only: nothing here enters a command, the replay or a
// hash. Orders leave through OrderInput (command_sink.hpp), which this selection feeds.
//
// Geometry is in the source basis (+Z up, the battle plane is Z = 0) and screen positions are
// viewport pixels with +Y down, as the host's pointer reports them.
namespace eawr::presentation::ui {

// ADR-020: presentation authority is independent of faction colour. With the
// opt-in policy absent, callers keep their existing ownership/visibility gates.
[[nodiscard]] bool can_control(sim::SeatId local, const sim::tactical::TacticalInstance& instance,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy, bool shared_authorized = false) noexcept;
// #8822 row 6: whether this viewer seat hears the speech/GUI feedback of an ability on `instance`. Policy ON (a campaign
// battle with controller seats): the controlling seat only, the same rule as can_control, so a co-op mate or a joiner
// hears its own units and not its mate's. Policy OFF: the legacy rule, the viewer's own battle player.
[[nodiscard]] bool hears_unit_feedback(sim::SeatId local, sim::tactical::PlayerId local_player,
    const sim::tactical::TacticalInstance& instance, const std::optional<sim::tactical::BattleControllerPolicy>& policy,
    bool shared_authorized = false) noexcept;
[[nodiscard]] std::vector<sim::SeatId> gift_recipients(sim::SeatId local,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy);
// Inputs are command roots, including selected offscreen roots; instances are ID sorted.
[[nodiscard]] std::vector<std::vector<sim::EntityId>> gift_chunks(sim::SeatId local,
    std::span<const sim::EntityId> selected, std::span<const sim::tactical::TacticalInstance> instances,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy);

// Player.cpp NUM_CONTROL_GROUPS; keys 1..9 and 0 (group 0).
inline constexpr std::size_t control_group_count = 10;
// G-3: a second of logical frames, independent of wall time and playback speed.
inline constexpr double control_group_double_tap_frames = sim::tactical::logical_frames_per_second;

using Vec3f = std::array<float, 3>;

struct PickRay {
    Vec3f origin{};
    Vec3f direction{};
};

// Drawn bounds and the model-to-world transform (row-major 3x4). Point picking can use
// different geometry in this same frame without changing the box used by the UI.
struct UnitBox {
    std::array<float, 12> model_to_world{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    Vec3f low{};
    Vec3f high{};
    // #8313: the box over the hull's own pieces (shield bubble, cloak and gate meshes left out); only the
    // world-UI bar anchor reads it.
    Vec3f hull_low{};
    Vec3f hull_high{};
    bool has_hull{};
};

// #665 (WSU-11): a type's collidable triangles in the model space of its UnitBox frame, with
// their bounds, which a ray must enter before the triangles are tested.
struct PickMesh {
    // A box over a run of triangles. The nodes stand in depth-first order: a ray that misses the box goes on at `next`,
    // one that meets it goes on at the following node, after the run's own triangles when it is a leaf (`count` > 0).
    struct Node {
        Vec3f low{};
        Vec3f high{};
        std::uint32_t next{};
        std::uint32_t first{};
        std::uint32_t count{};
    };
    std::vector<std::array<Vec3f, 3>> triangles;
    Vec3f low{};
    Vec3f high{};
    std::vector<Node> nodes;     // over the triangles from `loose` on; empty: every triangle is tested
    bool indexed{};              // index_pick_mesh has run (a mesh of only loose triangles has no nodes either)
    std::uint32_t loose{};       // the first triangles, in no node: without a usable area, so always tested
    bool authored_box{};         // FD-10: low/high are the collision primitive itself
};
// The mesh with its bounds filled in; empty triangles give an empty mesh.
[[nodiscard]] PickMesh make_pick_mesh(std::vector<std::array<Vec3f, 3>> triangles);
// Adds the nodes (triangles without a usable area move to the front). A pick gives the same answer without them, only slower,
// so a mesh is worth this once something with it can be pointed at.
void index_pick_mesh(PickMesh& mesh);
// The ray parameter where the ray first meets the placed triangles or authored box (row-major 3x4), or nothing.
[[nodiscard]] std::optional<double> mesh_contact(const PickRay& ray, const std::array<float, 12>& model_to_world,
                                                 const PickMesh& mesh) noexcept;

// One unit the local player sees this frame. A squadron is one unit (#424, FoC's team container):
// each of its craft is a pick volume whose `entity` and `type` are the squadron's container and
// squadron type, and whose `part` is the craft, so the squadron selects and orders as one unit
// while the pointer can still point at one craft.
struct BattleUnit {
    sim::EntityId entity{sim::invalid_entity_id};
    sim::tactical::TypeId type{};
    sim::EntityId part{sim::invalid_entity_id}; // the craft of a squadron; invalid for other units
    sim::tactical::TypeId part_type{};          // that craft's own type (WSU-38); `type` is the squadron's
    bool own{};     // owned by the local player: the only selectable units
    bool hostile{}; // ordinary combat relationship: a right click attacks it
    // #4919 (deliberate deviation): an allied structure the local player does not own. A click inspects it
    // (viewer-local, never in the selection); it takes no command, build menu or ability.
    bool allied_inspectable{};
    bool selectable{true};
    bool unloading{}; // LR5-14: not selectable for now, but a host of an unloading company can still be boarded
    bool locomotion{true}; // WSU-21: behaviour presence, independent of speed
    bool decoration{};
    UnitBox box{};
    // #665 (WSU-10 to WSU-12): the pick volume. The type's collision mesh in the box's frame
    // (null requests the legacy box, an empty mesh has no contact), and its
    // Mouse_Collide_Override_Sphere_Radius (0: none), a sphere around `position` that the ray hits
    // when it misses the mesh.
    const PickMesh* mesh{};
    float sphere_radius{};
    Vec3f position{};
    // WSU-15: the projected model origin in viewport pixels; empty behind the camera.
    std::optional<std::array<float, 2>> screen{};
    bool neutral{}; // WSU-63: no selection or combat overlays for neutral scenery
    bool mouse_sensitive{true}; // WSU-13: admission before testing the pick geometry
    bool controlled{true}; // ADR-020: separate from faction ownership and colour.
    bool hero{}; // SH-01: authored unit/team hero identity.
    std::optional<std::array<float, 4>> selection_bounds{}; // projected footprint: left, top, right, bottom
    bool selection_denied{}; // SEL-MOD-01: independent of selectable behavior and mouse/reticle admission.
};

struct ScreenRect {
    float min_x{};
    float min_y{};
    float max_x{};
    float max_y{};
    [[nodiscard]] bool contains(const std::array<float, 2>& point) const noexcept {
        return point[0] >= min_x && point[0] <= max_x && point[1] >= min_y && point[1] <= max_y;
    }
    [[nodiscard]] bool contains_origin(const std::array<float, 2>& point) const noexcept {
        return point[0] >= min_x && point[0] < max_x && point[1] >= min_y && point[1] < max_y;
    }
    [[nodiscard]] bool contains_quad(const ScreenRect& quad) const noexcept {
        return quad.min_x >= min_x && quad.min_y >= min_y && quad.max_x <= max_x && quad.max_y <= max_y;
    }
};

struct SquadronIcon {
    sim::EntityId entity{sim::invalid_entity_id};
    bool own{};
    bool selectable{true};
    ScreenRect rect{};
};

// The rectangle a drag from `start` to `end` spans, and its larger side (FoC measures drags by it).
[[nodiscard]] ScreenRect drag_rect(std::array<float, 2> start, std::array<float, 2> end) noexcept;
[[nodiscard]] float drag_extent(std::array<float, 2> start, std::array<float, 2> end) noexcept;
// S-2: a preview while the selection is empty can still resolve to a click.
enum class SelectionDrag { none, preview, box };
[[nodiscard]] SelectionDrag selection_drag(bool moved, bool empty, float extent, float threshold) noexcept;

// Where the ray enters the box (world coordinates), or nothing when it misses or the box is empty.
[[nodiscard]] std::optional<Vec3f> ray_box_contact(const PickRay& ray, const UnitBox& box) noexcept;
// Where the ray first meets the unit's pick volume (world coordinates), WSU-10: its collision mesh
// or authored collision box, or else its override sphere.
[[nodiscard]] std::optional<Vec3f> pick_contact(const PickRay& ray, const BattleUnit& unit) noexcept;

// The unit under the ray (WSU-10): FoC keeps the hit with the highest contact Z. Ties keep the
// lower ID (then the lower craft of a squadron), project policy for FoC's first collected.
[[nodiscard]] std::optional<sim::EntityId> pick_unit(const PickRay& ray, std::span<const BattleUnit> units) noexcept;
// The same pick as an index into `units`, which also tells the craft of a squadron (#424 hover).
// `work`, when given, adds up what the pick had to test.
struct PickWork {
    std::uint64_t volumes{};   // units whose mesh or box the ray was taken into
    std::uint64_t triangles{}; // triangles tested
};
[[nodiscard]] std::optional<std::size_t> pick_index(const PickRay& ray, std::span<const BattleUnit> units,
                                                    PickWork* work = nullptr) noexcept;

// WSU-65: the bodies a hover brightens: the selectable unit under the pointer, or for a member of a
// team or squadron every selectable member of it that is on the pick list. `hovered` indexes `units`.
[[nodiscard]] std::vector<sim::EntityId> hover_highlight_targets(std::span<const BattleUnit> units,
                                                                 std::optional<std::size_t> hovered);

// Where the ray meets the battle plane Z = 0 (FoC's order point in space); nothing when parallel.
[[nodiscard]] std::optional<Vec3f> battle_plane_point(const PickRay& ray) noexcept;

// A right-button release (O-1, O-2). Only a release whose press was seen is a gesture: `press` is
// empty after the host cancelled it (focus loss, pointer exit) and for a release that arrives alone,
// and such a release does nothing. By the press-to-release extent (the larger screen side): up to
// MinimumDragDistance is a click (the order is decided at the release point); past it and below
// MinimumDragSelectDistance is the compass (a move is ordered at the press point); MinimumDragSelectDistance
// or more cancels a move (an attack or guard is not affected).
// GameConstants.xml (FoC): MinimumDragSelectDistance and MinimumDragDistance, in cursor pixels. A
// left drag whose larger side exceeds the select distance box-selects on release; anything smaller
// is a click. The box is drawn once the drag passes the select distance, or at once while nothing
// is selected.
enum class RightRelease : std::uint8_t { ignored, compass, click, cancel };
[[nodiscard]] RightRelease right_release(std::optional<std::array<float, 2>> press,
                                         std::array<float, 2> release, float drag_select_distance,
                                         float drag_click_distance) noexcept;

// OF-06: use the submitted point action and the terrain hit for this gesture.
// The upper drag limit cancels moves, but a point guard still uses the press.
[[nodiscard]] inline std::optional<Vec3f> land_order_feedback_hit(OrderMode point_order, RightRelease gesture,
    const std::optional<Vec3f>& press, const Vec3f& release) noexcept {
    if (point_order == OrderMode::none) return std::nullopt;
    if (gesture == RightRelease::click) return release;
    if (gesture == RightRelease::compass || (gesture == RightRelease::cancel && point_order == OrderMode::guard))
        return press;
    return std::nullopt;
}

// O-6 / MV-40: shared group heading in [0, 360), rounded to a tenth of a degree.
[[nodiscard]] std::optional<sim::math::Fixed> compass_yaw(const Vec3f& press, const Vec3f& release) noexcept;
// O-2: the hold gates the authored arrow only; quick flicks still order.
[[nodiscard]] bool compass_visible(std::optional<std::array<float, 2>> press,
    std::array<float, 2> cursor, double held_seconds, float drag_select_distance, float drag_click_distance) noexcept;

// O-2, O-4: the point a facing-only drag turns the selected ships towards: from `press` (the battle
// plane point of the press) along the direction to `release`, rounded to 0.1 degree like the retail
// heading, `range` units out. One far target keeps the ships' headings parallel until the rules carry a
// heading of their own: a ship `d` units from the press point is off by about d / range radians
// (2000 units out at the default range is 0.8 degree). The target must stay inside what the simulation
// accepts (the motion planner drops a target past its coordinate limit and the ships just stop), so the
// range is cut to keep it within `facing_target_limit` on both axes. Empty when the two points coincide
// or are not finite, when `press` itself is outside the limit, and when the cut leaves less than
// `facing_target_min_range` (the heading would no longer be shared by the ships).
inline constexpr float facing_target_range = 150000.0F;
inline constexpr float facing_target_limit = 200000.0F;  // below the simulation's 2^18 unit coordinate limit
inline constexpr float facing_target_min_range = 10000.0F;
[[nodiscard]] std::optional<Vec3f> facing_point(const Vec3f& press, const Vec3f& release,
                                                float range = facing_target_range) noexcept;

// O-2, O-4: what a right release between the two drag limits (RightRelease::compass) orders, decided on the
// battle plane points. `press` is empty when the press ray met no ground: the gesture is then cancelled
// (nothing is ordered; the release point must not stand in for the press). Otherwise a move at `press`, or
// in space with the press on a selected ship (`on_selected`) a turn in place towards `toward`.
struct CompassPlan {
    enum class Kind : std::uint8_t { cancel, move, face };
    Kind kind{Kind::cancel};
    Vec3f press{};
    Vec3f toward{};
};
[[nodiscard]] CompassPlan compass_plan(const std::optional<Vec3f>& press, const Vec3f& release, bool on_selected,
                                       bool space) noexcept;

// What a right click with a selection does (O-1, O-3), given the armed mode and the unit under the
// pointer (`over`, null on empty space). Attack mode attacks an enemy and is disarmed by any other
// right click; move mode always moves; with no mode a selected own unit or an ally takes no order.
enum class RightClick : std::uint8_t { nothing, disarm, order };
[[nodiscard]] RightClick right_click(OrderMode mode, const BattleUnit* over, bool over_selected, bool face_drag = false) noexcept;
// #7192: the unit a right click orders against: a neutral, non-hostile, not locally owned map object (`map_object`: a
// capture point the squad is sent onto) is no target, so the click is the ground order under it (null); every other pick stays.
[[nodiscard]] const BattleUnit* right_click_target(const BattleUnit* over, bool map_object) noexcept;

struct Modifiers {
    bool shift{};
    bool ctrl{};
    bool alt{};
};

// #4919: whether an allied object may be inspected. Ownership and alliance only, never a type name:
// a neutral, own, hostile, squadron-part, mobile or decoration unit never is.
[[nodiscard]] bool allied_inspectable(const BattleUnit& unit, bool ally_of_local) noexcept;
// #4919: the unit a plain left click inspects, or null (armed mode, a modifier or no inspectable hit).
[[nodiscard]] const BattleUnit* inspect_click(std::span<const BattleUnit> units,
                                              std::optional<sim::EntityId> picked, bool armed, Modifiers modifiers) noexcept;

class Selection final {
public:
    [[nodiscard]] const std::vector<sim::EntityId>& units() const noexcept { return selected_; }
    // #1067: membership is a hash set kept beside the ordered vector, so every path that adds or
    // removes many units does one set probe per unit instead of a scan of the selection. The vector
    // alone decides order (selection order leads the unit cards and the group recall).
    [[nodiscard]] bool contains(sim::EntityId entity) const noexcept { return members_.contains(entity); }
    [[nodiscard]] bool empty() const noexcept { return selected_.empty(); }
    void clear() noexcept {
        selected_.clear();
        members_.clear();
    }
    // #1067: how many membership-structure operations (set probe, insert, erase or one element of a
    // bulk pass, or a retain_sorted binary-search comparison) the mutating calls have made so far.
    // A counter, not a timer: tests bound bulk selection calls by
    // N (or N log N) for a large box, type or group call. contains() is not counted.
    [[nodiscard]] std::uint64_t membership_operations() const noexcept { return membership_operations_; }

    // A left click (no drag) on `picked`, or on nothing. An own unit: Shift toggles it, Ctrl adds
    // every own unit of its type on screen, otherwise it becomes the selection. Another player's
    // unit leaves the selection as it is; empty space clears it. Returns whether it changed.
    bool click(std::optional<sim::EntityId> picked, Modifiers modifiers, std::span<const BattleUnit> units,
               const ScreenRect& viewport);
    // A left double click on `picked`: adds every own unit of its type on screen; on a squadron's
    // craft, every own squadron with a craft of that craft type on screen (WSU-18).
    bool double_click(std::optional<sim::EntityId> picked, std::span<const BattleUnit> units,
                      const ScreenRect& viewport);
    // WSU-19, WSU-21: add own icon quads first; the first eligible model replaces that
    // selection without Shift. A structure-only box preserves it, like an empty box.
    bool box(const ScreenRect& rect, bool shift, std::span<const BattleUnit> units,
             std::span<const SquadronIcon> icons = {});
    // S-5a: replaces the selection with all own selectable mobile units, including off screen.
    // Repeated craft volumes contribute their squadron container only once.
    bool all(std::span<const BattleUnit> units);
    // SH-01: own mobile units; any overlap with the viewport includes partial units. Heroes (named,
    // generic and team heroes) join unless the action's Include_Heroes data turns them off.
    bool bulk(std::span<const BattleUnit> units, std::optional<ScreenRect> viewport = std::nullopt,
              bool include_heroes = true);
    // Adds the own units of `type` on screen.
    bool type_on_screen(sim::tactical::TypeId type, std::span<const BattleUnit> units, const ScreenRect& viewport);
    // WSU-38 (#550): the same test for a craft type: adds every own squadron with a craft of
    // `craft_type` on screen, whether or not its icon is. Returns whether it added any.
    bool craft_type_on_screen(sim::tactical::TypeId craft_type, std::span<const BattleUnit> units, const ScreenRect& viewport);
    // Drops destroyed selection/group members. The caller's alive IDs must be sorted ascending
    // (SnapshotIndex::alive already is). Probes only stored members, with no allocation or alive scan.
    void retain_sorted(std::span<const sim::EntityId> alive);
    // TL-15: removes `refused` (ascending IDs) from the selection only; control groups keep their members, so a unit
    // made selectable again rejoins on recall. Returns whether the selection changed.
    bool remove_sorted(std::span<const sim::EntityId> refused);
    // #425: the selection becomes `units` (a unit card click, unit_cards.hpp), in that order and
    // without repeats. Returns whether it changed.
    bool replace(std::span<const sim::EntityId> units);
    // WPR-52: transfer membership even when the replaced unit is not selected.
    void replace_entity(sim::EntityId previous, sim::EntityId replacement);
    // WNO-23/42: only the previous owner's memberships leave on a real transfer.
    void owner_changed(sim::EntityId entity, sim::tactical::PlayerId previous,
                       sim::tactical::PlayerId current, sim::tactical::PlayerId observer);
    void controller_changed(sim::EntityId entity, sim::SeatId previous,
                            sim::SeatId current, sim::SeatId observer);

    // Control groups. Ctrl+n: the selection becomes group n. Alt+n: the selection joins group n,
    // which is then selected. A unit belongs to one group at most.
    void assign_group(std::size_t group);
    // Shift+n adds group n to the selection; n alone replaces the selection with it. The same group
    // selected again within control_group_double_tap_frames returns the point to focus the camera
    // on: the members' mean position. `alive` are the units standing now.
    std::optional<Vec3f> recall_group(std::size_t group, bool add, double logical_frame,
                                      std::span<const BattleUnit> alive);
    std::optional<Vec3f> add_to_group(std::size_t group, double logical_frame, std::span<const BattleUnit> alive);
    // BVS-02: a loaded battle's groups replace these, in their saved order; the selection stays. A damaged list cannot put
    // a unit in two groups: its first place counts.
    using Groups = std::array<std::vector<sim::EntityId>, control_group_count>;
    void restore_groups(Groups saved);
    [[nodiscard]] const Groups& groups() const noexcept { return groups_; }
    [[nodiscard]] const std::vector<sim::EntityId>& group(std::size_t index) const { return groups_.at(index); }
    // WSU-33, WSU-55: maintained on group edits, so drawing never scans group members.
    [[nodiscard]] std::optional<std::size_t> group_of(sim::EntityId entity) const noexcept;

private:
    void add(sim::EntityId entity);
    // Appends when absent; returns whether it did. One counted set probe.
    bool append(sim::EntityId entity);
    // Replaces the ordered vector (already free of repeats) and rebuilds the membership set.
    void adopt(std::vector<sim::EntityId> next);
    // Keeps the first occurrence of each entity, in order. One counted probe per element.
    void unique_in_order(std::vector<sim::EntityId>& members);
    std::optional<Vec3f> selected_group(std::size_t group, double logical_frame, std::span<const BattleUnit> alive);
    std::vector<sim::EntityId> selected_;
    std::unordered_set<sim::EntityId> members_; // exactly the entries of selected_
    std::uint64_t membership_operations_{};
    Groups groups_{};
    std::map<sim::EntityId, std::size_t> group_numbers_;
    std::optional<std::size_t> last_group_;
    double last_group_frame_{};
};

} // namespace eawr::presentation::ui
