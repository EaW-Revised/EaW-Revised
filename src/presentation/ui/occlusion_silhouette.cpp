#include "eawr/presentation/ui/occlusion_silhouette.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/data/xml.hpp"

namespace eawr::presentation::ui {

bool occlusion_silhouette_type_enabled(const data::EffectiveObject& object) {
    // OS-01: no tag keeps the type default (off). single_text is empty for an absent tag and for an empty or TBD value.
    const std::string text = object.single_text("Occlusion_Silhouette_Enabled");
    return data::retail::boolean(text).value_or(false);
}

std::optional<OcclusionSilhouetteStyle> occlusion_silhouette_style(const OcclusionSilhouetteInput& input) {
    if (!input.type_enabled || !input.constant_enabled || input.death_clone || input.dead) return std::nullopt;
    const auto& colour = input.multiplayer_mode ? input.lobby_colour : input.faction_colour;
    if (!colour) return std::nullopt;
    return OcclusionSilhouetteStyle{*colour, occlusion_silhouette_alpha};
}

} // namespace eawr::presentation::ui
