#pragma once

// The galaxy preview (WGP-73): one reusable picture of a campaign's galaxy, drawn from the campaign data alone (no
// galaxy load): the data's Galactic_Back art and the galaxy radar's planet glyph at each planet of the campaign's
// locations, in the colour of the faction that holds it at the start. Used by the custom campaign staging dialog;
// other staging screens embed the same component.
//
// Not a Node: the owner keeps the object and the parent control owns the nodes it adds.

#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/presentation/ui/minimap.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture_rect.hpp>

#include <string>
#include <string_view>
#include <optional>

namespace eawr::vfs { class Vfs; }
namespace eawr::data { class Catalog; }

namespace eawr::presentation::godot_backend {

class GalaxyPreview final {
public:
    // What the preview reads. The pointers outlive it.
    struct Resources final {
        const vfs::Vfs* filesystem{};
        const data::Catalog* catalog{};
        const data::galactic::GalacticData* tables{};
    };

    // Adds the framed preview, hidden, under `parent` at `rect` (the parent's coordinates) and loads the backdrop.
    void build(godot::Control& parent, const godot::Rect2& rect, const Resources& resources);
    // Draws the campaign of that definition name; an empty or unknown name leaves the plain backdrop. `local_faction`
    // is the side the viewer would play (empty: none) and `simplified_colours` the profile option: together they pick
    // the faction colours the galaxy radar would (WGUI-187). A repeated call with the same arguments does nothing.
    void show_campaign(std::string_view name, std::string_view local_faction = {}, bool simplified_colours = false);
    void set_visible(bool visible);

private:
    void load_glyph();

    Resources resources_;
    std::optional<presentation::ui::MinimapSettings> colours_; // Factions.xml and GameConstants, read on first use
    godot::Ref<godot::Texture2D> glyph_;
    bool glyph_loaded_{};
    godot::Control* frame_{};
    godot::TextureRect* image_{};
    godot::Control* dots_{};
    std::string campaign_;
    std::string local_faction_;
    bool simplified_colours_{};
};

} // namespace eawr::presentation::godot_backend
