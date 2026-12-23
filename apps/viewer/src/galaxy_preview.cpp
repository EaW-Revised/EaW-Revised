#include "galaxy_preview.hpp"

#include "ui/kit.hpp"
#include "ui/theme_builder.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/campaign/start_owners.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/galaxy_extents.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/theme.hpp"

#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/core/memory.hpp>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;
namespace {

// WGP-73: the preview's backdrop is the shared galactic backdrop texture; a texture reference is
// looked up as a .tga or a .dds of its stem (as the menu overlay's is). A mod's own file wins by the VFS.
constexpr std::string_view backdrop = "galactic_back";
// The dot drawn when the data has no radar glyph.
constexpr float plain_dot_size = 4.0F;
constexpr std::string_view glyph_component = "g_radar_blip";

Color colour_of(const data::ui::Rgba8 value) {
    return Color(static_cast<float>(value.r) / 255.0F, static_cast<float>(value.g) / 255.0F,
                 static_cast<float>(value.b) / 255.0F, 1.0F);
}

} // namespace

void GalaxyPreview::build(Control& parent, const Rect2& rect, const Resources& resources) {
    resources_ = resources;
    // A rebuilt preview starts empty: its first show_campaign must draw, not match what the old nodes showed.
    campaign_.clear();
    local_faction_.clear();
    simplified_colours_ = false;
    glyph_.unref();
    glyph_loaded_ = false;
    colours_.reset();
    auto* frame = memnew(EawrUiFrame);
    frame->set_name("EawrCampaignPreviewFrame");
    frame->set_small(true);
    frame->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    frame->set_position(rect.position);
    frame->set_size(rect.size);
    frame->hide();
    parent.add_child(frame);
    frame_ = frame;
    image_ = memnew(TextureRect);
    image_->set_name("EawrCampaignPreview");
    image_->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    image_->set_stretch_mode(TextureRect::STRETCH_SCALE);
    image_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    image_->set_position(Vector2(2, 2));
    image_->set_size(Vector2(std::max(0.0F, rect.size.x - 4.0F), std::max(0.0F, rect.size.y - 4.0F)));
    frame->add_child(image_);
    dots_ = memnew(Control);
    dots_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    dots_->set_position(image_->get_position());
    dots_->set_size(image_->get_size());
    frame->add_child(dots_);
    const std::string stem(backdrop);
    for (const char* extension : {".tga", ".dds"}) {
        auto texture = assets::load_texture(*resources_.filesystem, "data/art/textures/" + stem + extension);
        if (!texture) continue;
        std::string problem;
        Ref<Image> picture = texture_image(texture.value(), problem);
        if (picture.is_valid()) {
            image_->set_texture(ImageTexture::create_from_image(picture));
            break;
        }
    }
}

void GalaxyPreview::set_visible(const bool visible) {
    if (frame_ != nullptr) frame_->set_visible(visible);
}

// The galaxy radar's own planet glyph (its command-bar component's icon), cut from the command-bar atlas; the atlas
// page is not kept. A failure leaves the plain dot.
void GalaxyPreview::load_glyph() {
    glyph_loaded_ = true;
    auto loaded = data::ui::load_command_bar(*resources_.filesystem);
    if (!loaded) return;
    const data::ui::CommandBarCatalog& catalog = loaded.value().catalog;
    const auto* component = catalog.find(glyph_component);
    if (component == nullptr) return;
    const std::string_view name = component->text(data::ui::Field::icon_texture_name);
    auto atlas = UiTextures::load_atlas(*resources_.filesystem, presentation::ui::command_bar_mega_texture(catalog));
    if (name.empty() || !atlas) return;
    const auto slot = presentation::ui::resolve_ui_texture(name, &atlas.value().atlas.directory,
        presentation::ui::vfs_standalone_textures(*resources_.filesystem, false));
    glyph_ = atlas.value().textures->texture(slot, 1.0, 1.0);
}

// WGP-73: a glyph at each planet of the campaign's authored locations, in a window fitted to them (WGUI-177).
void GalaxyPreview::show_campaign(const std::string_view name, const std::string_view local_faction,
                                  const bool simplified_colours) {
    if (dots_ == nullptr || resources_.tables == nullptr) return;
    if (name == campaign_ && local_faction == local_faction_ && simplified_colours == simplified_colours_
        && !campaign_.empty()) return;
    campaign_ = name;
    local_faction_ = local_faction;
    simplified_colours_ = simplified_colours;
    while (dots_->get_child_count() > 0) {
        Node* child = dots_->get_child(0);
        dots_->remove_child(child);
        memdelete(child);
    }
    if (campaign_.empty()) return;
    const data::galactic::Campaign* campaign = resources_.tables->campaign(campaign_);
    if (campaign == nullptr) return;
    if (!glyph_loaded_) load_glyph();
    if (!colours_) colours_ = model::minimap_settings(*resources_.filesystem);
    const auto number = [](const sim::math::Fixed value) {
        return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
    };
    const std::vector<std::string> owners
        = campaign::campaign_start_owners(*resources_.tables, *resources_.catalog, *campaign);
    struct Dot { std::pair<float, float> position; std::string_view owner; };
    std::vector<Dot> planets;
    for (std::size_t i = 0; i < campaign->planets.size(); ++i) {
        const data::galactic::Planet* planet = resources_.tables->planet(campaign->planets[i]);
        if (planet == nullptr || !planet->galactic_position) continue;
        planets.push_back({{number(planet->galactic_position->x), number(planet->galactic_position->y)}, owners[i]});
    }
    const auto extents = model::fit_galaxy_extents(model::campaign_preview_extents, planets,
        [](const Dot& dot) { return dot.position; });
    const bool simplified = simplified_colours || campaign->tutorial.value_or(false);
    const Color neutral = colour_of(model::neutral_faction_colour(*colours_));
    const Vector2 size = dots_->get_size();
    for (const Dot& planet : planets) {
        Color colour = neutral;
        if (!planet.owner.empty()) {
            if (const auto resolved = model::resolved_faction_colour(*colours_, planet.owner, local_faction, simplified))
                colour = colour_of(*resolved);
        }
        const auto [x, y] = model::galaxy_window_point(extents, planet.position);
        Control* dot{};
        Vector2 extent(plain_dot_size, plain_dot_size);
        if (glyph_.is_valid()) {
            auto* glyph = memnew(TextureRect);
            glyph->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            glyph->set_stretch_mode(TextureRect::STRETCH_SCALE);
            glyph->set_texture(glyph_);
            glyph->set_self_modulate(colour);
            extent = glyph_->get_size();
            dot = glyph;
        } else {
            auto* plain = memnew(ColorRect);
            plain->set_color(colour);
            dot = plain;
        }
        dot->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        dot->set_size(extent);
        // Each icon is centred on its point.
        dot->set_position(Vector2(x * size.x, y * size.y) - extent * 0.5F);
        dots_->add_child(dot);
    }
}

} // namespace eawr::presentation::godot_backend
