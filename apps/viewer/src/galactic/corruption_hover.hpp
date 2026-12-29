#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/ui/theme.hpp"

#include <optional>
#include <string_view>
#include <utility>

namespace eawr::viewer::galactic {
// WGCH-218: the choice lightens its icon with the authored hover overlay.
// Compatibility fallback for a replacement sheet that omits it. Retail's
// cross-layer behaviour is unverified. Never replace a selected mod asset
// (even an unreadable one) or use the lower region on the active page.
[[nodiscard]] inline std::optional<assets::MegaTextureAtlas> corruption_hover_fallback(
    const vfs::Vfs& files, const assets::MegaTexture* active, const std::string_view name) {
    if (!active || active->source.logical_path.empty() || name.empty()) return std::nullopt;
    // ANR-01 / DEV-10 and SMP-15: exhaust the ordinary sources without logging a speculative miss.
    const auto slot = presentation::ui::resolve_ui_texture(name, active,
        presentation::ui::vfs_standalone_textures(files, false));
    if (slot.origin != presentation::ui::TextureOrigin::missing) return std::nullopt;
    auto lower = assets::load_shadowed_atlas_entry(files, active->source.logical_path, name);
    if (!lower) return std::nullopt;
    return std::move(lower.value());
}
} // namespace eawr::viewer::galactic
