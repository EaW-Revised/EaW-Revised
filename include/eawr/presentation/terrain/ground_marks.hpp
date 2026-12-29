#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data {
struct XmlNode;
struct EffectiveObject;
} // namespace eawr::data

namespace eawr::vfs {
class Vfs;
}

// Land ground marks (LGM-01..16 in docs/behaviour/land-ground-marks.md, legacy #11893): the scorch marks and walker
// footprints that are terrain decals, and the tank treads and infantry footprints that are unit tracks. Presentation
// only: the original lays and fades them on each machine for itself and nothing in the simulation reads them, so this
// model never feeds a checkpoint, a replay or the battle hash.
namespace eawr::presentation::terrain {

// LGM-05: the surface numbers of Surface_Settings blocks. Surfaces 0..17 have settings; SPACE (18) has none.
inline constexpr std::int32_t mark_surface_count = 18;
inline constexpr std::int32_t mark_surface_good_ground = 12;
inline constexpr std::int32_t mark_surface_hidden = 17;
[[nodiscard]] std::optional<std::int32_t> mark_surface_from_name(std::string_view name) noexcept;

// LGM-03: the render mode number of a Render_Mode name (ASCII case-insensitive); 0 (OPAQUE) for any other name.
[[nodiscard]] std::int32_t mark_render_mode(std::string_view name) noexcept;

// LGM-03: one Decal entry of TerrainDecalFX.xml.
struct DecalKind final {
    std::string name; // upper case
    std::int32_t render_mode{};
    float intensity{1.0F};
    float width{100.0F};
    float height{100.0F};
    float fadeout_seconds{10.0F};
    bool permanent{};
    std::int32_t slot_scale{1};
    bool random_rotate{};
    float size_variation{};
    std::vector<std::array<float, 2>> uv_slots; // column, row
};

// LGM-04: one DynamicTrack entry of DynamicTrackFX.xml.
struct TrackKind final {
    std::string name; // upper case
    float half_width{20.0F};
    std::string texture;
    float opacity{1.0F};
    // xml-fallback: segment_length; load: src/presentation/terrain/ground_marks.cpp#read_track_kinds (LGM-04)
    float segment_length{10.0F};
    std::int32_t render_mode{2};
    float min_geometry_lod{};
    // xml-fallback: fade_begin_distance; load: src/presentation/terrain/ground_marks.cpp#read_track_kinds (LGM-04)
    float fade_begin_distance{40.0F};
    // xml-fallback: fade_end_distance; load: src/presentation/terrain/ground_marks.cpp#read_track_kinds (LGM-04)
    float fade_end_distance{80.0F};
    // xml-fallback: fade_distance_per_second; load: src/presentation/terrain/ground_marks.cpp#read_track_kinds (LGM-04)
    float fade_distance_per_second{20.0F};
};

// LGM-05: the mark settings of one SurfaceFX entry, per surface. Empty names mean none.
struct SurfaceMarkSettings final {
    std::string decal;
    std::string track;
    std::string left_bone;
    std::string right_bone;
};
struct SurfaceMarkEffect final {
    std::string name; // upper case
    std::array<SurfaceMarkSettings, mark_surface_count> surfaces;
};

// LGM-02: the mark tables of one battle's data.
struct GroundMarkData final {
    std::map<std::string, DecalKind, std::less<>> decals;           // by upper-case name; the first entry stays
    std::map<std::string, TrackKind, std::less<>> tracks;           // by upper-case name; the first entry stays
    std::map<std::string, std::uint64_t, std::less<>> triggers;     // upper-case SurfaceFXTriggerType name -> value
    std::map<std::uint64_t, SurfaceMarkEffect> effects;             // by trigger value; a later entry replaces
    // xml-fallback: Master_Decal_Slot_Count; load: src/presentation/terrain/ground_marks.cpp#read_decal_slot_count (LGM-07)
    std::int32_t decal_slot_count{16};
    std::vector<std::string> notes;                                 // entries the loader could not use

    [[nodiscard]] const DecalKind* decal(std::string_view name) const;
    [[nodiscard]] const TrackKind* track(std::string_view name) const;
    // LGM-02: the entry of a trigger name, through the trigger enum; null when the name is no trigger or the trigger
    // has no entry.
    [[nodiscard]] const SurfaceMarkEffect* effect(std::string_view trigger) const;
};

// LGM-02..05: the readers, one per file root. A null root leaves that table empty (the slot count keeps 16).
void read_decal_kinds(const data::XmlNode& root, GroundMarkData& data);
void read_track_kinds(const data::XmlNode& root, GroundMarkData& data);
void read_surface_triggers(const data::XmlNode& root, GroundMarkData& data);
void read_surface_mark_effects(const data::XmlNode& root, GroundMarkData& data);
void read_decal_slot_count(const data::XmlNode& game_constants, GroundMarkData& data);
// The five files through the VFS winner: TerrainDecalFX.xml, DynamicTrackFX.xml, Enum/SurfaceFXTriggerType.xml,
// SurfaceFX.xml and GameConstants.xml. A missing file is a note, not a failure.
[[nodiscard]] GroundMarkData load_ground_marks(const vfs::Vfs& filesystem);

// LGM-01: the trigger an object type plays once where an object of it is created (Explosion_Scorch_Mark), upper case;
// nullopt when the type has none.
[[nodiscard]] std::optional<std::string> scorch_mark_trigger(const data::EffectiveObject& object);

// LGM-06/07: the free stream of local draws (the original's is shared with other local effects, so its sequence is
// not reproduced; one battle's marks repeat for one seed).
class MarkRandom final {
public:
    explicit MarkRandom(std::uint64_t seed = 0xF0F0F0F0ULL) noexcept : state_(seed) {}
    [[nodiscard]] std::int32_t between(std::int32_t low, std::int32_t high) noexcept; // inclusive
    [[nodiscard]] float between(float low, float high) noexcept;

private:
    std::uint64_t next() noexcept;
    std::uint64_t state_;
};

// LGM-07: a decal on the ground.
struct GroundDecal final {
    std::string kind;
    std::array<float, 3> center{};  // on the ground
    float angle{};                  // radians about Z
    float width{};
    float height{};
    float intensity{};
    std::int32_t slot_column{};
    std::int32_t slot_row{};
    std::int32_t slot_count{};
    std::int32_t slot_scale{};
    float fadeout_seconds{};
    bool permanent{};
    std::int32_t render_mode{};
    double created{};               // terrain clock

    // LGM-08
    [[nodiscard]] bool expired(double clock) const noexcept;
    [[nodiscard]] float opacity(double clock) const noexcept;
    // LGM-07: the point (X and Y only) lies on the decal's rectangle; false once expired.
    [[nodiscard]] bool contains(double clock, float x, float y) const noexcept;
};

// LGM-12/13: a unit track: its centre line points and the distance each was added at.
struct GroundTrack final {
    std::uint64_t id{};
    std::string kind;
    float half_width{};
    std::string texture;
    float opacity{};
    float segment_length{};
    std::int32_t render_mode{};
    float fade_begin_distance{};
    float fade_end_distance{};
    float fade_distance_per_second{};
    bool released{};
    float distance{};
    std::vector<std::array<float, 3>> points;
    std::vector<float> distances;
    // LGM-17: per point, 1 once the point has been a mitred corner; it stays set while the point lasts.
    std::vector<std::uint8_t> mitred;

    void add_point(const std::array<float, 3>& point);
    // LGM-13/17: the opacity of the quads starting at point `index`.
    [[nodiscard]] float point_opacity(std::size_t index) const noexcept;
};

// LGM-17: whether the corner at `point` between its neighbours is mitred: the angle between the directions from the
// point to each neighbour (in three dimensions) is 90 degrees or less.
[[nodiscard]] bool track_corner_mitred(const std::array<float, 3>& before, const std::array<float, 3>& point,
                                       const std::array<float, 3>& after) noexcept;

// LGM-06: where and how a one-shot effect plays.
struct MarkPlacement final {
    std::array<float, 3> position{};
    std::array<float, 3> x_axis{1.0F, 0.0F, 0.0F}; // the transform's X axis (its facing)
    float ground_height{};                          // the terrain surface under position
    std::int32_t surface{};                         // LGM-06: the surface the effect uses
};

// The local view conditions of a one-shot effect.
struct MarkView final {
    bool on_screen{true};   // the point lies inside the camera's view
    bool fogged{false};     // fog of war is on and the point is fogged for the local player
    std::int32_t graphics_detail{2};
};

// LGM-10: one frame of a unit's running surface effect.
struct UnitMarkFrame final {
    std::array<float, 3> position{};
    float ground_height{};
    float cull_half_height{};   // the Z extent (half height) of the unit's cull box
    std::int32_t surface{};     // the terrain surface under the unit (water override included)
    bool model_hidden{};
    // Both bones named by the effect's DEFAULT block, when the model has both: left, then right.
    std::optional<std::array<std::array<float, 3>, 2>> bones;
    std::int32_t graphics_detail{2};
    float environment_detail{1.0F};
};

// LGM-10/11: what one unit's surface effect holds between frames.
struct UnitTrackState final {
    std::int32_t previous_surface{-1};
    std::optional<std::uint64_t> left;  // the single track, or the left one
    std::optional<std::uint64_t> right;
};

// The live marks of one battle.
class GroundMarks final {
public:
    explicit GroundMarks(std::uint64_t seed = 0xF0F0F0F0ULL) noexcept : random_(seed) {}

    [[nodiscard]] double clock() const noexcept { return clock_; }
    [[nodiscard]] const std::vector<GroundDecal>& decals() const noexcept { return decals_; }
    [[nodiscard]] const std::vector<GroundTrack>& tracks() const noexcept { return tracks_; }
    [[nodiscard]] const GroundTrack* track(std::uint64_t id) const noexcept;

    // LGM-09/13/08: one render step of the terrain clock (at most 1 s). Tracks fade and lose their old points; a
    // released track without points and every expired decal are dropped.
    void advance(double seconds);

    // LGM-06/07: plays a one-shot effect's decal. True when a decal was laid.
    bool play(const GroundMarkData& data, const SurfaceMarkEffect& effect, const MarkPlacement& at, const MarkView& view);
    // LGM-07: lays a decal of `kind` (skips on height and coverage). True when laid.
    bool place_decal(const GroundMarkData& data, const DecalKind& kind, const MarkPlacement& at);

    // LGM-10/11: one logic frame of a unit's surface effect. `fogged(point)` answers whether fog of war is on and the
    // point is fogged for the local player.
    template<typename Fogged>
    void update_unit(const GroundMarkData& data, const SurfaceMarkEffect& effect, UnitTrackState& state,
                     const UnitMarkFrame& frame, Fogged&& fogged);
    // LGM-11: the unit's effect ends (it leaves the battle): its tracks are released.
    void release_unit(UnitTrackState& state) noexcept;

private:
    void follow(const GroundMarkData& data, const SurfaceMarkEffect& effect, std::optional<std::uint64_t>& slot,
                const std::array<float, 3>& point, std::int32_t surface, std::int32_t previous, bool fogged,
                float environment_detail);
    GroundTrack* find(std::uint64_t id) noexcept;

    MarkRandom random_;
    double clock_{};
    std::uint64_t next_track_{1};
    std::vector<GroundDecal> decals_;
    std::vector<GroundTrack> tracks_;
};

// LGM-10: the effect surface of a frame and the surface its tracks use.
[[nodiscard]] std::int32_t unit_effect_surface(std::int32_t surface, bool model_hidden) noexcept;
[[nodiscard]] bool unit_off_ground(const UnitMarkFrame& frame) noexcept;

template<typename Fogged>
void GroundMarks::update_unit(const GroundMarkData& data, const SurfaceMarkEffect& effect, UnitTrackState& state,
                              const UnitMarkFrame& frame, Fogged&& fogged) {
    const std::int32_t effect_surface = unit_effect_surface(frame.surface, frame.model_hidden);
    const std::int32_t previous = state.previous_surface;
    state.previous_surface = effect_surface;
    if (frame.graphics_detail == 0 || effect_surface < 0 || effect_surface >= mark_surface_count) return;
    const std::int32_t surface = unit_off_ground(frame) ? 0 : effect_surface;
    if (frame.bones) {
        const auto& [left, right] = *frame.bones;
        follow(data, effect, state.right, right, surface, previous, fogged(right), frame.environment_detail);
        follow(data, effect, state.left, left, surface, previous, fogged(left), frame.environment_detail);
        return;
    }
    const std::array<float, 3> centre{frame.position[0], frame.position[1], frame.ground_height};
    follow(data, effect, state.left, centre, surface, previous, fogged(centre), frame.environment_detail);
}

} // namespace eawr::presentation::terrain
