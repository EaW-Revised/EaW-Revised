#pragma once

#include "eawr/presentation/particles/map_effect_plan.hpp"

#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend::unit_emitters_detail {

// The model's emitter types are proxy-name prefixes, compared case-insensitively over the
// prefix's length (BP-42, BP-43).
[[nodiscard]] inline bool has_prefix(const std::string_view name, const std::string_view prefix) {
    if (name.size() < prefix.size()) return false;
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        if (std::tolower(static_cast<unsigned char>(name[index])) != prefix[index]) return false;
    }
    return true;
}
// Hidden when the object is created: turbo engines, power to weapons, missile shield.
[[nodiscard]] inline bool hidden_at_creation(const std::string_view name) {
    return has_prefix(name, "pte") || has_prefix(name, "pptw") || has_prefix(name, "prs") || has_prefix(name, "pem");
}
[[nodiscard]] inline bool engine_emitter(const std::string_view name) { return has_prefix(name, "pe"); }
[[nodiscard]] inline bool turbo_emitter(const std::string_view name) { return has_prefix(name, "pte"); }
[[nodiscard]] inline bool power_to_weapons_emitter(const std::string_view name) { return has_prefix(name, "pptw"); }
[[nodiscard]] inline bool ion_stun_emitter(const std::string_view name) { return has_prefix(name, "pi"); }
[[nodiscard]] inline bool invulnerability_emitter(const std::string_view name) { return has_prefix(name, "pem"); }
[[nodiscard]] inline bool gravity_well_emitter(const std::string_view name) { return has_prefix(name, "pgw"); }
[[nodiscard]] inline bool missile_shield_emitter(const std::string_view name) { return has_prefix(name, "prs"); }

// BP-42, AB-31: why an engine emitter stays off, for the report; null for an engine that runs and for any other type.
[[nodiscard]] inline const char* engine_refusal(const std::string_view name, const bool online, const bool turbo) {
    if (!engine_emitter(name)) return nullptr;
    if (!online) return "engines off-line";
    return turbo ? "turbo engines stand in" : nullptr;
}

// The report's line for an effect the plan did not admit, whatever the cause, a hardpoint's state included (BP-41);
// nullopt when it runs.
[[nodiscard]] inline std::optional<std::string> plan_refusal(const particles::MapEffectRecord& record) {
    if (record.status == particles::MapEffectStatus::admitted && record.emitter_frame) return std::nullopt;
    return record.proxy_name + ": " + record.detail;
}

} // namespace eawr::presentation::godot_backend::unit_emitters_detail
