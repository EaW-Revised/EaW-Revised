#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/scene/scene.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::particles {

// Evidence is aligned by proxy ordinal. A resolved path alone does not prove
// that the referenced ALO is a particle system or establish its CPU budget.
enum class EffectKind : std::uint8_t { unknown, particle, non_particle };
struct EffectEvidence final {
    EffectKind kind{EffectKind::unknown};
    std::size_t requested_capacity{};
    // What the effect's own data asks for when the caller requests less (its protection limit); 0: nothing was cut.
    std::size_t authored_capacity{};
};
// The evidence of an effect that asks for `requested` particles while its caller grants at most `limit`.
[[nodiscard]] constexpr EffectEvidence limited_effect_evidence(
    const EffectKind kind, const std::size_t requested, const std::size_t limit) noexcept {
    return requested > limit ? EffectEvidence{kind, limit, requested} : EffectEvidence{kind, requested, 0};
}

enum class VisibilityEvidence : std::uint8_t { unknown, bind_pose };
struct MapEffectPlacementInput final {
    const assets::Model* model{};
    const scene::Placement* placement{};
    // Each supplied matrix is an independently validated, source Z-up model
    // frame for that bone. Missing entries remain unsupported; no frame is
    // inferred from an animation or from a proxy name.
    std::span<const std::optional<sim::math::Mat3x4>> bone_model_frames;
    std::span<const EffectEvidence> effects;
    VisibilityEvidence visibility{VisibilityEvidence::unknown};
    std::optional<std::uint32_t> selected_alt;
    std::optional<std::uint32_t> selected_lod;
    // Per proxy ordinal: 1 when the state of the owning hardpoint hides it.
    // Empty (the land path) hides nothing.
    std::span<const std::uint8_t> hardpoint_hidden_proxies{};
    // Per proxy ordinal: 1 when the unit's code shows its emitter type (an ion
    // stun's, BP-43, space-damage IS-09). The authored hidden flag is the same
    // flag the type switch clears, so such a proxy runs although authored
    // hidden. Empty shows nothing.
    std::span<const std::uint8_t> code_shown_proxies{};
    // BP-77: sampled visibility by bone index, when a live clip owns the
    // pose. Empty keeps bind visibility. No proxy or variant flag changes.
    std::span<const std::uint8_t> posed_bone_visibility{};
};

enum class MapEffectStatus : std::uint8_t { admitted, hidden, unresolved, unsupported };
enum class MapEffectCause : std::uint8_t {
    none, missing_placement, missing_model, model_mismatch, missing_transform,
    missing_reference, reference_mismatch, unresolved_reference, unknown_effect_kind,
    non_particle_reference, unknown_visibility, hidden_proxy, hidden_bone,
    malformed_variant_tag, missing_alt_selection, missing_lod_selection,
    alt_mismatch, lod_mismatch, missing_bone, missing_frame,
    zero_capacity, capacity_exhausted, frame_overflow,
    // A hardpoint's damage emitter while the hardpoint's state hides it
    // (scene::hidden_hardpoint_proxies).
    hardpoint_state
};

struct MapEffectRecord final {
    std::string map_logical_path;
    std::uint64_t scene_ordinal{};
    std::uint32_t record_ordinal{};
    std::size_t proxy_ordinal{};
    std::string proxy_name;
    std::string model_logical_path;
    assets::Source model_source;
    scene::Provenance model_provenance;
    std::string effect_logical_path;
    bool alternate_suffix_removed{};
    MapEffectStatus status{MapEffectStatus::unsupported};
    MapEffectCause cause{MapEffectCause::none};
    std::string detail;
    std::optional<sim::math::Mat3x4> emitter_frame;
    std::int64_t scale_raw{};
    std::uint32_t seed{};
    std::size_t capacity{};
    std::size_t authored_capacity{}; // EffectEvidence::authored_capacity
    bool backdrop{}; // belongs to a planet or nebula of the background scene (BP-75); the caller of the plan says so
};

struct MapEffectPlan final {
    std::vector<MapEffectRecord> records;
    std::size_t allocated_capacity{};
    std::size_t aggregate_capacity{};
};

// Pure admission snapshot. Inputs are already resolved and in scene source
// order; neither assets nor runtime state are opened or updated here.
[[nodiscard]] MapEffectPlan plan_map_effects(
    std::span<const MapEffectPlacementInput> placements,
    std::uint64_t seed, std::size_t aggregate_capacity);

// The load notes for effect points of a map that are not drawn as authored: never a silent loss (#12302). One note per map
// and reason, with how many points it concerns and the first names; the load report and the degradation ledger show it as
// a warning. `layer_id` is the mount layer that supplies the map.
inline constexpr std::string_view map_effect_points_code = "EAWR-LOAD-1242";
inline constexpr std::string_view map_effect_limited = "drawn with fewer particles than the effect asks for";
struct MapEffectPointsLoss final {
    // The note's tag, one per reason because a report keeps one note per map and tag: "particle-budget", "particle-limit",
    // "placement-limit" (the map's own particle placements), "unprepared", "incomplete" or "missing-model".
    std::string_view reason;
    std::string_view effect; // what the player gets instead
    std::vector<std::string> names; // one per point, in map order
    core::LoadAction action{core::LoadAction::skipped_placement};
    std::string_view noun{"effect point"}; // what `names` counts, in the singular
};
[[nodiscard]] std::optional<core::LoadNote> map_effect_points_note(
    std::string_view map_path, std::string_view layer_id, const MapEffectPointsLoss& loss);
// The points of `plan` that got no budget ("particle-budget") and those that got less than they ask ("particle-limit").
[[nodiscard]] std::vector<core::LoadNote> map_effect_budget_notes(
    const MapEffectPlan& plan, std::string_view map_path, std::string_view layer_id);

} // namespace eawr::presentation::particles
