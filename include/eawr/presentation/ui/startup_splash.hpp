#pragma once

#include "eawr/assets/asset_names.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::ui {

[[nodiscard]] inline core::Result<data::XmlDocument> startup_constants(const vfs::Vfs& filesystem) {
    return data::load_document(filesystem, "data/xml/gameconstants.xml");
}

namespace detail {
// One Localized_Splash_Screen / Localized_UK_English_Splash_Screen entry: the UK entry is the whole text, the other
// is "<language>, <name>" and counts only for the asked language. The last matching entry wins (SPL-01).
inline void take_splash_entry(std::string& name, const bool uk_tag, const std::string_view raw,
    const std::string_view language, const bool uk) {
    if (uk && uk_tag) {
        name = core::trim(raw);
    } else if (!uk && !uk_tag) {
        const auto comma = raw.find(',');
        if (comma != std::string_view::npos && core::iequals(core::trim_view(raw.substr(0, comma)), language))
            name = core::trim(raw.substr(comma + 1));
    }
}
} // namespace detail

[[nodiscard]] inline std::string startup_splash_name(const data::XmlNode& root,
    std::string_view language, bool uk) {
    std::string name;
    for (const auto& node : root.children) {
        if (core::iequals(node.name, "Localized_UK_English_Splash_Screen"))
            detail::take_splash_entry(name, true, node.raw_text, language, uk);
        else if (core::iequals(node.name, "Localized_Splash_Screen"))
            detail::take_splash_entry(name, false, node.raw_text, language, uk);
    }
    return name;
}

// The same selection read straight from the text of a GameConstants file, without the XML loader or a mount: comments
// are skipped, a tag is matched case-insensitively. Only for the cache-warming hint below; the mounted file is what the
// splash is really chosen from, so a text this scan reads differently only costs the hint.
[[nodiscard]] inline std::string startup_splash_name_in_text(const std::string_view text,
    const std::string_view language, const bool uk) {
    std::string name;
    std::size_t at = 0;
    while ((at = text.find('<', at)) != std::string_view::npos) {
        if (text.substr(at).starts_with("<!--")) {
            const auto end = text.find("-->", at + 4);
            if (end == std::string_view::npos) break;
            at = end + 3;
            continue;
        }
        const auto close = text.find('>', at);
        if (close == std::string_view::npos) break;
        const auto tag = core::trim_view(text.substr(at + 1, close - at - 1));
        const bool plain = core::iequals(tag, "Localized_Splash_Screen");
        const bool uk_tag = core::iequals(tag, "Localized_UK_English_Splash_Screen");
        at = close + 1;
        if (!plain && !uk_tag) continue;
        const auto end = text.find('<', at);
        if (end == std::string_view::npos) break;
        detail::take_splash_entry(name, uk_tag, text.substr(at, end - at), language, uk);
        at = end;
    }
    return name;
}

// Probe each mounted layer before moving to the next: a DDS in a higher layer
// must beat a TGA in a lower one. The probe can reject unreadable candidates.
template <typename Layers, typename Accept>
[[nodiscard]] bool select_startup_splash(const Layers& layers, std::string_view name, Accept&& accept) {
    if (name.empty()) name = "Splash.TGA";
    for (const auto& layer : layers) {
        const auto path = assets::resolve_texture_name("data/art/textures/", name,
            [&](const std::string& candidate) { return accept(layer, candidate); });
        if (!path.empty()) return true;
    }
    return false;
}

// #6181: where the splash will come from when a layer ships it as a loose file, found WITHOUT the mount, so a worker can
// read it into the OS file cache while the mount runs (the cold read of a large mod TGA is then not paid after the
// mount). The layers are the mount's, highest precedence first; the first layer with a loose GameConstants file decides
// the name, then the texture-name rules run against the loose files of every layer in order, like select_startup_splash
// does on the mount. A layer whose constants or splash sit inside an archive gives no hint. The hint never decides
// anything: the mount's own selection still runs, so a wrong or missing hint changes timing only.
struct StartupSplashHint {
    std::size_t layer{};
    std::string logical_path;
};

[[nodiscard]] inline std::optional<StartupSplashHint> startup_splash_loose_hint(
    const std::span<const vfs::MountSpec> layers, const std::string_view language, const bool uk) {
    constexpr std::size_t constants_limit = 8U << 20U;
    std::vector<std::string> ids;
    ids.reserve(layers.size());
    for (const auto& layer : layers) ids.push_back(layer.layer_id);
    for (const auto& layer : layers) {
        const auto text = vfs::read_loose_text(layer, "data/xml/gameconstants.xml", constants_limit);
        if (!text) continue;
        std::optional<StartupSplashHint> hint;
        static_cast<void>(select_startup_splash(ids, startup_splash_name_in_text(*text, language, uk),
            [&](const std::string& id, const std::string& candidate) {
                const auto at = static_cast<std::size_t>(std::find(ids.begin(), ids.end(), id) - ids.begin());
                if (at >= layers.size() || !vfs::loose_file_size(layers[at], candidate)) return false;
                hint = StartupSplashHint{at, candidate};
                return true;
            }));
        return hint;
    }
    return std::nullopt;
}

} // namespace eawr::presentation::ui
