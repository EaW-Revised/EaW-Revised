#pragma once

#include <array>
#include <cstdint>

namespace eawr::presentation::godot_backend {
// Shared by both viewer modes. Column order matches TranslationWork::counters().
inline constexpr std::array translation_trace_names{
    "translated_scene_updates", "translated_cpu_transform_updates", "translated_object_updates",
    "translated_computed_writes", "translated_parameter_calls", "translated_cached", "translated_cpu_surfaces",
    "translated_grouped_at_entry", "translated_model_surfaces", "translated_mirrored", "translated_singular",
    "translated_evaluations", "translated_scene_camera_calls", "translated_material_calls",
    "translated_instance_calls", "translated_group_creation_calls"};
using TranslationCounters = std::array<std::uint64_t, translation_trace_names.size()>;
} // namespace eawr::presentation::godot_backend
