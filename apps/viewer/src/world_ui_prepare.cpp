#include "world_ui_view.hpp"
#include "healing_blob_admission.hpp"
#include "land_hardpoint_ui.hpp"
#include "menu_timeline.hpp"
#include "eawr/vfs/vfs.hpp"
#include "family_textures.hpp"

#include "ui/theme_builder.hpp"

#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/faction_display.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "world_ui_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace world_ui_detail;

namespace {

[[nodiscard]] std::string trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return std::string(text);
}

[[nodiscard]] std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    return result;
}

[[nodiscard]] std::string tag(const data::EffectiveObject& object, const std::string_view name) {
    const data::EffectiveValue* value = object.value(name);
    return value == nullptr ? std::string{} : trim(value->value.raw_text);
}

// A number as FoC's XML writes it ("1.0f" included); empty or malformed text is none.
[[nodiscard]] std::optional<float> number(const std::string& text) {
    if (text.empty()) return std::nullopt;
    char* end = nullptr;
    const float value = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(value)) return std::nullopt;
    return value;
}

[[nodiscard]] bool yes(const std::string& text) {
    const std::string value = lower(text);
    return value == "yes" || value == "true" || value == "1";
}

// "0,255,0,255" (Selection_Blob_RGBA).
[[nodiscard]] std::optional<ui::Rgb> rgba(const std::string& text) {
    ui::Rgb result{};
    std::size_t start = 0;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const std::size_t comma = text.find(',', start);
        const auto value = number(text.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (!value || *value < 0.0F || *value > 255.0F) return std::nullopt;
        result[channel] = static_cast<std::uint8_t>(*value);
        if (comma == std::string::npos) return channel == 2 ? std::optional<ui::Rgb>(result) : std::nullopt;
        start = comma + 1;
    }
    return result;
}
} // namespace

Ref<ImageTexture> WorldUiView::standalone(const vfs::Vfs& filesystem, const std::string& name) {
    if (const auto* icon = assets::loose_icons(filesystem)->find(name)) {
        std::string failure;
        auto loaded = icon->load(filesystem);
        const Ref<Image> image = loaded ? texture_image(loaded.value(), failure) : Ref<Image>();
        if (image.is_valid()) return ImageTexture::create_from_image(image);
        unresolved_.push_back(icon->path + ": " + (loaded ? failure : core::format_diagnostic(loaded.error())));
    }
    // ANR-01: the shared name rule picks one file. RGC-123: when that file does not decode, no sibling replaces it.
    const std::string path = assets::resolve_texture(filesystem, assets::dds_first_name(name), "world UI");
    if (path.empty()) {
        unresolved_.push_back("texture " + name + " not found");
        return {};
    }
    auto loaded = icon_read_ahead_ ? icon_read_ahead_->acquire(path) : assets::load_texture(filesystem, path);
    if (!loaded) {
        unresolved_.push_back(path + ": " + core::format_diagnostic(loaded.error()));
        return {};
    }
    std::string failure;
    const Ref<Image> image = texture_image(loaded.value(), failure);
    if (image.is_null()) {
        unresolved_.push_back(path + ": " + failure);
        return {};
    }
    return ImageTexture::create_from_image(image);
}

void WorldUiView::start_icon_read_ahead(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                                        TypeTextures extra_textures) {
    const units::UnitTables* tables = live.tables();
    if (tables == nullptr || icon_read_ahead_) return;
    try {
        scene::TexturePrefetchOptions options;
        options.fixed_readers = 2;
        icon_read_ahead_ = std::make_unique<scene::TexturePrefetch>(filesystem, options);
        // The icon each unit type will ask for (the same name the type steps derive), in type order. The atlas regions are
        // complete by now and read-only until the types are done; a name the atlas holds needs no file.
        icon_read_ahead_offers_ = std::async(std::launch::async, [this, &filesystem, &catalog, tables, extra = std::move(extra_textures)] {
            // The file standalone() will ask for; it reports a miss, this does not.
            const auto offer = [&](const std::string& name) {
                const std::string path = assets::probe_texture(filesystem, assets::dds_first_name(name));
                if (!path.empty()) icon_read_ahead_->offer(path, 0);
            };
            for (const units::UnitType& type : tables->units) {
                const auto object = catalog.resolve(type.id, data::Category::game_object);
                if (object) {
                    std::string name = lower(ui::object_icon_name(object.value(), catalog));
                    if (name.empty()) name = identity_fallback_icon_;
                    if (!name.empty() && !atlas_regions_.contains(lower(name))) offer(name);
                }
                if (extra) for (const std::string& texture : extra(type)) offer(texture);
            }
        });
    } catch (const std::exception&) {
        icon_read_ahead_offers_ = {};
        icon_read_ahead_.reset(); // no reader thread: the type steps decode as before
    }
}

void WorldUiView::finish_icon_read_ahead() {
    if (icon_read_ahead_offers_.valid()) icon_read_ahead_offers_.wait();
    if (icon_read_ahead_) icon_read_ahead_->finish();
    icon_read_ahead_.reset();
}

std::optional<Rect2> WorldUiView::atlas_region(const std::string& name) const {
    const auto found = atlas_regions_.find(lower(name));
    if (found != atlas_regions_.end()) return found->second;
    const auto standalone = component_textures_.find(lower(name));
    if (standalone == component_textures_.end() || standalone->second.is_null()) return std::nullopt;
    return Rect2(0, 0, static_cast<float>(standalone->second->get_width()), static_cast<float>(standalone->second->get_height()));
}

RID WorldUiView::art_texture(const std::string& name) const {
    const auto found = component_textures_.find(lower(name));
    return found != component_textures_.end() ? found->second->get_rid() : atlas_.is_valid() ? atlas_->get_rid() : RID{};
}

void WorldUiView::refresh_owner_roster(const LiveSessionView& live) {
    owner_shown_ = nullptr;
    owner_gate_.mark(live.roster_policy());
    owner_roster_ = live.observer_owners();
    owner_lines_.clear();
    owner_pixels_ = 0; // the next hover shapes every line again
    for (auto& owner : owner_roster_) {
        Ref<TextLine> line;
        line.instantiate();
        owner_lines_.push_back(line);
        if (const auto named = owner_faction_names_.find(owner.faction); !owner.faction.empty() && named != owner_faction_names_.end())
            owner.name = named->second;
        else if (const auto* entry = owner_text_ && !owner.text_key.empty() ? owner_text_->find(owner.text_key) : nullptr)
            owner.name = data::ui::to_utf8(entry->value);
    }
}

// WU-02b: a land selection ring's visible pass: `ring` in the faction's tint, not drawn over a marked disc.
static Ref<ShaderMaterial> land_ring_draw(const Ref<ImageTexture>& ring, const Color& tint) {
    return ground_ring_material(GroundRingLook{.art = ring, .tint = tint, .blend = "blend_mix",
        .stencil = "stencil_mode read, compare_not_equal, 32;", .sampling = "source_color, repeat_disable, filter_linear_mipmap",
        .body = "ALBEDO = texel.rgb * tint.rgb; ALPHA = texel.a * tint.a;", .priority = 0});
}

// WU-02b (ShadowBlobMaterials.xml, BlobStencilMasked.fx): a land ring is two passes. The first marks the stencil over the
// material's cut-out disc (inside the ring art), the second draws the ring where no selected unit's disc is, so the rings
// of neighbouring squads merge into one outline. The mark sorts after the occlusion silhouettes (-3, -2), so it cannot
// disturb their value.
Ref<ShaderMaterial> WorldUiView::land_ring_material(const vfs::Vfs& filesystem, const std::string& material,
                                                    std::string* texture_name) {
    const auto load = [&](const std::string_view texture_tag, std::string* name) -> Ref<ImageTexture> {
        const auto texture = ui::selection_blob_texture(filesystem, material, texture_tag);
        if (!texture) return {};
        auto art = standalone(filesystem, *texture);
        if (art.is_valid()) {
            land_ring_art_.push_back(art);
            if (name) *name = *texture;
        }
        return art;
    };
    const auto ring = load("Texture_Name_2", texture_name);
    if (ring.is_null()) return {};
    auto draw = land_ring_draw(ring, colour(ring_tint_));
    const auto cutout = load("Texture_Name", nullptr);
    if (cutout.is_null()) return draw;
    auto mask = ground_ring_material(GroundRingLook{.art = cutout, .tint = Color(1.0F, 1.0F, 1.0F, 1.0F), .blend = "blend_mix",
        .stencil = "stencil_mode write, compare_always, 32;", .sampling = "repeat_disable, filter_linear",
        .body = "if (texel.a < 0.5) { discard; } ALBEDO = vec3(0.0); ALPHA = 0.0;", .priority = -1});
    mask->set_next_pass(draw);
    return mask;
}

void WorldUiView::prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                          const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue) {
    // What the parts share. With `enqueue` each part is a load step (the unit types in slices of a few milliseconds);
    // without it they run here in the same order, so the result is the same.
    struct BlobMaterial { std::string texture; bool modulate{}; };
    struct Run final {
        std::optional<data::ui::TextDatabase> text_database;
        decltype(ui::hardpoint_reticle_art(std::declval<const vfs::Vfs&>())) reticle_art;
        std::set<std::string> attempted_art;
        std::map<std::string, BlobMaterial> blob_textures;
        std::function<void(const std::string&)> cache_art;
        std::size_t next_type{};
        // The command bar atlas's stored file, read on a worker while the earlier steps run (a staged load only).
        std::future<core::Result<UiTextures::StoredAtlas>> atlas_read;
    };
    static constexpr const char* command_bar_atlas_path = "Data/Art/Textures/MT_CommandBar.mtd";
    const auto run = std::make_shared<Run>();
    if (enqueue != nullptr) {
        try {
            run->atlas_read = std::async(std::launch::async, [&filesystem] {
                return UiTextures::read_atlas(filesystem, command_bar_atlas_path);
            });
        } catch (const std::exception&) {
            run->atlas_read = {}; // no worker: the atlas step reads it itself
        }
    }
    const auto head = [this, run, &filesystem, &catalog, &live, shaders]() {
    identity_quads_.clear(); // report views borrow the style strings refreshed below
    prepare_waypoints(filesystem, shaders);
    highlights_->prepare(filesystem, catalog, shaders);
    settings_ = ui::world_ui_settings(filesystem);
    unresolved_.insert(unresolved_.end(), settings_.diagnostics.begin(), settings_.diagnostics.end());
    // LC-02: even a vehicle with no team has a command wrapper. Only an
    // actual team uses the team offset and the container's bracket settings.
    land_team_bars_.clear();
    if (live.land_terrain() && live.tables()) {
        for (const auto& company : live.tables()->land_companies) {
            if (company.members.empty() || !company.members.front().create_team) continue;
            auto& style = land_team_bars_[battle::type_id(company.id)];
            if (company.team_type.empty()) continue;
            if (const auto team = catalog.resolve(company.team_type, data::Category::game_object)) {
                if (const auto size = number(tag(team.value(), "GUI_Bracket_Size")); size && *size >= 0 && *size <= 2)
                    style.size = ui::bar_size({}, static_cast<int>(*size));
                style.hide_health_bar = yes(tag(team.value(), "GUI_Hide_Health_Bar"));
                style.bounds_scale = number(tag(team.value(), "GUI_Bounds_Scale")).value_or(1.0F);
                if (const auto box = number(tag(team.value(), "Select_Box_Scale")))
                    style.circle_side = ui::selection_circle_side(*box, number(tag(team.value(), "Scale_Factor")).value_or(1.0F));
            }
        }
    }
    // WU-51/52: resolve text and fonts once; the reticle pass only selects a cached name.
    auto& text_database = run->text_database;
    if (auto loaded = data::ui::load_language_text_database(filesystem, "ENGLISH")) {
        text_database.emplace(std::move(loaded.value()));
    } else {
        unresolved_.push_back("hardpoint text: " + core::format_diagnostic(loaded.error()));
    }
    owner_text_ = text_database;
    // A solo story campaign names its AI sides by faction (the faction's caption); resolved here, where the catalog is.
    owner_faction_names_.clear();
    {
        std::optional<data::ui::TextLookup> lookup;
        if (text_database) lookup.emplace(*text_database);
        for (const auto& owner : live.observer_owners())
            if (!owner.faction.empty() && !owner_faction_names_.contains(owner.faction))
                owner_faction_names_.emplace(owner.faction, ui::faction_display_name(catalog, lookup ? &*lookup : nullptr, owner.faction));
    }
    refresh_owner_roster(live);
    std::string tooltip_face, tooltip_small_face;
    run->reticle_art = ui::hardpoint_reticle_art(filesystem);
    reticle_sizes_ = ui::hardpoint_reticle_sizes(filesystem);
    if (!reticle_sizes_) unresolved_.push_back("hardpoint reticle screen sizes: missing/invalid GameConstants; reticles disabled");
    // WSU-36: validated VFS XML controls render admission, independently of the sim grid.
    if (auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml")) {
        for (const auto& node : constants.value().root.children) {
            const auto name = lower(node.name);
            if (name == "tool_tip_font_name") tooltip_face = trim(node.raw_text);
            if (name == "tool_tip_small_font_name") tooltip_small_face = trim(node.raw_text);
            if (name == "tool_tip_font_size" || name == "tool_tip_small_font_size") {
                if (const auto value = number(trim(node.raw_text)); value && *value > 0.0F && *value <= 128.0F) {
                    (name == "tool_tip_font_size" ? tooltip_points_ : tooltip_small_points_) = static_cast<int>(*value);
                } else unresolved_.push_back(node.name + ": expected a positive font size");
            }
            if (lower(node.name) != "grippercombatgridsnapdistance") continue;
            if (const auto value = number(trim(node.raw_text)); value && *value >= 0.0F) gripper_snap_distance_ = *value;
            else unresolved_.push_back("GripperCombatGridSnapDistance: expected a nonnegative finite number");
        }
    } else {
        unresolved_.push_back("gameconstants.xml: " + core::format_diagnostic(constants.error()));
    }
    // WU-46: compare identical world frames with/without ability art, including
    // the moving background seen through translucent squadron identity pixels.
    ability_art_enabled_ = OS::get_singleton()->get_environment("EAWR_WORLD_ABILITY_ART_CONTROL") != String("off");
    // WU-43..WU-45: validated component data, with the UI's existing missing-font fallback.
    const Ref<Font> fallback_font = ThemeDB::get_singleton()->get_fallback_font();
    FontProvider tooltip_fonts(ui::load_font_cache(filesystem));
    tooltip_font_ = tooltip_fonts.font(tooltip_fonts.resolve({tooltip_face, tooltip_points_}, "ENGLISH"));
    tooltip_small_font_ = tooltip_fonts.font(tooltip_fonts.resolve({tooltip_small_face, tooltip_small_points_}, "ENGLISH"));
    icon_group_.font = fallback_font;
    bracket_group_.font = fallback_font;
    if (auto components = data::ui::load_command_bar(filesystem)) {
        using Field = data::ui::Field;
        const auto read_text = [&](const char* name, GroupText& text) {
            const auto* component = components.value().catalog.find(name);
            if (component == nullptr) return;
            text.points = component->integer(Field::font_point_size).value_or(9);
            text.outline = component->flag(Field::text_outline);
            if (const auto offset = component->vec2(Field::text_offset)) text.offset = {offset->x, offset->y};
            if (const auto tint = component->color(Field::text_color)) {
                text.colour = Color(tint->r / 255.0F, tint->g / 255.0F, tint->b / 255.0F, tint->a / 255.0F);
            }
        };
        read_text("st_grab_bar", icon_group_);
        read_text("st_control_group", bracket_group_);
        if (const auto* component = components.value().catalog.find("st_grab_bar")) {
            identity_pixel_align_ = component->flag(Field::pixel_align, true);
            identity_scale_ = component->number(Field::scale).value_or(ui::HudBar{}.scale);
            if (!component->number(Field::scale)) unresolved_.push_back("st_grab_bar Scale missing/invalid; shared component default used");
            const auto first = [&](Field field) {
                const auto names = component->list(field);
                return names.empty() ? std::string{} : names.front();
            };
            identity_blank_ = first(Field::blank_texture_name);
            identity_hover_ = first(Field::mouse_over_texture_name);
            identity_selected_ = first(Field::selected_texture_name);
            identity_fallback_icon_ = first(Field::icon_texture_name);
            if (const auto offset = component->vec2(Field::upper_effect_offset)) identity_upper_offset_ = {offset->x, offset->y};
            else unresolved_.push_back("st_grab_bar Upper_Effect_Offset missing/invalid; zero offset used");
            // WU-43: active squadron art belongs to the separate lower effect quad.
            if (const auto offset = component->vec2(Field::lower_effect_offset)) squadron_ability_offset_ = {offset->x, offset->y};
        } else unresolved_.push_back("st_grab_bar missing; identity frame disabled");
        if (const auto* component = components.value().catalog.find("st_health_bar")) {
            identity_bar_.scale = component->number(Field::scale).value_or(ui::HudBar{}.scale);
            if (!component->number(Field::scale)) unresolved_.push_back("st_health_bar Scale missing/invalid; shared component default used");
            if (const auto offset = component->vec2(Field::offset)) identity_bar_.offset = {offset->x, offset->y};
            const auto back = component->list(Field::bar_texture_name);
            identity_bar_.back.assign(back.begin(), back.end());
            const auto overlay = component->list(Field::bar_overlay_name);
            identity_bar_.overlay.assign(overlay.begin(), overlay.end());
            identity_bar_.max_level = component->integer(Field::max_bar_level).value_or(ui::HudBar{}.max_level);
            if (!component->integer(Field::max_bar_level)) unresolved_.push_back("st_health_bar Max_Bar_Level missing/invalid; shared component default used");
            identity_bar_.smooth = component->flag(Field::smooth_bar);
            identity_bar_.pixel_align = component->flag(Field::pixel_align, true);
            if (identity_bar_.scale <= 0.0F || identity_bar_.max_level < 0 || identity_bar_.overlay.empty())
                unresolved_.push_back("st_health_bar missing/invalid art, Scale or Max_Bar_Level; bar disabled");
        } else unresolved_.push_back("st_health_bar missing; bar disabled");
        if (const auto* component = components.value().catalog.find("garrison_slot_icon")) {
            const auto empty = component->list(Field::icon_texture_name);
            const auto filled = component->list(Field::icon_alternate_texture_name);
            if (!empty.empty()) slot_empty_ = empty.front();
            if (!filled.empty()) slot_filled_ = filled.front();
            slot_scale_ = component->number(Field::scale).value_or(1.0F);
        }
        if (const auto* component = components.value().catalog.find("st_garrison_icon")) {
            const auto icons = component->list(Field::icon_texture_name);
            if (!icons.empty()) garrison_icon_ = icons.front();
            else unresolved_.push_back("st_garrison_icon Icon_Texture_Name missing; flag disabled");
        } else unresolved_.push_back("st_garrison_icon missing; flag disabled");
        if (const auto* component = components.value().catalog.find("st_ability_icon")) {
            bracket_icon_scale_ = component->number(Field::scale).value_or(1.0F);
            // WU-44: the additional active bracket slot uses the lower effect too.
            if (const auto offset = component->vec2(Field::lower_effect_offset)) second_ability_offset_ = {offset->x, offset->y};
        }
    } else unresolved_.push_back("world UI components: " + core::format_diagnostic(components.error()));
    // WU-01 (debug build; Factions.xml, ShadowBlobMaterials.xml): the local player's
    // faction names its space selection material; the ring is that material's second texture,
    // tinted by the faction's Selection_Blob_RGBA.
    const std::string faction = live.local_faction();
    std::string material = "Selection_Rebel_Space";
    std::string land_material; // #7191: a land battle names its own material (Land_Mode_)
    if (auto object = catalog.resolve(faction, data::Category::faction)) {
        if (const std::string named = tag(object.value(), "Space_Mode_Selection_Blob_Material_Name"); !named.empty()) {
            material = named;
        }
        land_material = tag(object.value(), "Land_Mode_Selection_Blob_Material_Name");
        if (live.options().land) {
            // HCB-46b: the bombing field gives the side, the orbital field the half-side.
            const auto strike_art = [&](const char* material_tag, const char* size_tag, sim::tactical::LandStrikeKind kind) {
                const auto named = tag(object.value(), material_tag);
                const auto size = number(tag(object.value(), size_tag));
                if (!size || *size <= 0.0F || named.empty()) return;
                const auto texture = ui::selection_blob_texture(filesystem, named, "Texture_Name");
                if (!texture) return;
                const auto image = standalone(filesystem, *texture);
                if (image.is_null()) return;
                const auto mode = lower(ui::selection_blob_texture(filesystem, named, "Render_Mode").value_or("modulate"));
                GroundRingLook look;
                look.art = image;
                if (mode == "modulate") look.blend = "blend_mul";
                else if (mode == "additive") look.blend = "blend_add";
                const bool orbital = kind == sim::tactical::LandStrikeKind::bombardment;
                auto& art = orbital ? bombardment_art_ : bombing_art_;
                art.side = orbital ? *size * 2.0F : *size;
                look.tint = Color(0.0F, 1.0F, 0.0F);
                art.valid = ground_ring_material(look);
                look.tint = Color(1.0F, 0.0F, 0.0F);
                art.blocked = ground_ring_material(look);
            };
            strike_art("Bombing_Run_Shadow_Blob_Material_Name", "Bombing_Run_Blob_Size", sim::tactical::LandStrikeKind::bombing_run);
            strike_art("Bombardment_Shadow_Blob_Material_Name", "Bombardment_Blob_Size", sim::tactical::LandStrikeKind::bombardment);
        }
        if (const auto tint = rgba(tag(object.value(), "Selection_Blob_RGBA"))) ring_tint_ = *tint;
    } else if (lower(faction) == "empire") {
        material = "Selection_Empire_Space";
    }
    // WU-01: the named material's own ring texture. A material or picture that does not resolve keeps the stock ring.
    const auto authored_ring = ui::selection_blob_texture(filesystem, material);
    std::string ring = authored_ring.value_or(std::string{});
    ring_ = authored_ring ? standalone(filesystem, ring) : Ref<ImageTexture>();
    if (ring_.is_null()) {
        ring = std::string(ui::stock_space_ring_texture(material));
        unresolved_.push_back("space selection material " + material + " or its texture did not resolve; " + ring + " used");
        ring_ = standalone(filesystem, ring);
    }
    ring_source_ = faction + ":" + material + ":" + ring;
    if (ring_.is_valid()) {
        ring_material_.instantiate();
        ring_material_->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
        ring_material_->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
        ring_material_->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
        ring_material_->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, ring_);
        ring_material_->set_albedo(colour(ring_tint_));
        ring_material_->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
        ring_mesh_.instantiate();
        ring_mesh_->set_size(Vector2(1.0F, 1.0F));
        ring_mesh_->set_material(ring_material_);
    }
    // WU-02a: the land ring's own art (the material's ring texture), drawn on the ground under it. A
    // faction that names no land material, or art that does not resolve, uses the space ring.
    land_ring_art_.clear();
    land_ring_source_ = land_material;
    land_ring_texture_.clear();
    land_ring_material_ = land_ring_material(filesystem, land_material, &land_ring_texture_);
    land_ring_fallback_ = land_ring_material_.is_null();
    if (land_ring_fallback_) {
        if (ring_.is_valid()) land_ring_material_ = land_ring_draw(ring_, colour(ring_tint_));
        unresolved_.push_back("land selection material " + (land_material.empty() ? std::string("missing") : land_material)
            + " or its texture did not resolve; space ring used");
    }
    // WU-02c: the faction's land material for garrison units.
    land_garrison_material_.unref();
    if (auto object = catalog.resolve(faction, data::Category::faction)) {
        const auto named = tag(object.value(), "Land_Mode_Garrison_Selection_Blob_Material_Name");
        if (!named.empty()) {
            land_garrison_material_ = land_ring_material(filesystem, named, nullptr);
            if (land_garrison_material_.is_null())
                unresolved_.push_back("land garrison selection material " + named + " did not resolve; ordinary ring used");
        }
    }

    area_ground_material_.unref();
    // The target-area overlay uses the local faction's named material and its own scale and tint.
    if (auto object = catalog.resolve(faction, data::Category::faction)) {
        const auto name = tag(object.value(), "Land_Area_Effect_Range_Overlay_Material_Name");
        const auto tint_text = tag(object.value(), "Land_Area_Effect_Range_Overlay_RGBA");
        const auto tint = rgba(tint_text);
        const auto comma = tint_text.rfind(',');
        const auto alpha = comma == std::string::npos ? std::nullopt : number(tint_text.substr(comma + 1));
        area_preview_scale_ = number(tag(object.value(), "Land_Area_Effect_Range_Overlay_Scale_Factor")).value_or(1.0F);
        std::string texture;
        if (auto document = data::load_document(filesystem, "Data/XML/ShadowBlobMaterials.xml")) {
            for (const auto& material : document.value().root.children) {
                if (lower(material.name) != "material") continue;
                const auto attribute = std::find_if(material.attributes.begin(), material.attributes.end(),
                    [&](const auto& entry) { return lower(entry.name) == "name" && lower(entry.value) == lower(name); });
                if (attribute == material.attributes.end()) continue;
                for (const auto& child : material.children) if (lower(child.name) == "texture_name") texture = trim(child.raw_text);
                break;
            }
        }
        if (!texture.empty() && tint && alpha && *alpha >= 0.0F && *alpha <= 255.0F && area_preview_scale_ > 0.0F) {
            const auto image = standalone(filesystem, texture);
            if (image.is_valid()) {
                area_preview_material_.instantiate();
                area_preview_material_->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
                area_preview_material_->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
                area_preview_material_->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
                area_preview_material_->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, image);
                area_preview_material_->set_albedo(colour(*tint, *alpha / 255.0F));
                area_preview_material_->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
                area_preview_mesh_.instantiate();
                area_preview_mesh_->set_size(Vector2(1.0F, 1.0F));
                area_preview_mesh_->set_material(area_preview_material_);
            }
        }
    }

    };
    const auto atlas_and_art = [this, run, &filesystem]() {
    // The command bar atlas holds the squadron icon frames and the unit icons.
    // The page is the engine image the command bar screen shares (#8579): not decoded or kept a second time here.
    auto loaded_atlas = [&]() -> core::Result<UiTextures::Loaded> {
        if (!run->atlas_read.valid()) return UiTextures::load_atlas(filesystem, command_bar_atlas_path);
        auto stored = run->atlas_read.get();
        if (!stored) return core::Result<UiTextures::Loaded>::failure(stored.error());
        return UiTextures::load_atlas(filesystem, command_bar_atlas_path, std::move(stored.value()));
    }();
    if (auto atlas = std::move(loaded_atlas)) {
        const Ref<Image> page = atlas.value().textures->page();
        const std::string& failure = atlas.value().textures->page_failure();
        if (page.is_valid()) {
            atlas_ = ImageTexture::create_from_image(page);
            for (const assets::MegaTextureEntry& entry : atlas.value().atlas.directory.entries) {
                // A submod's own icon goes before the sheet.
                if (atlas.value().atlas.directory.loose_icon(entry.name)) {
                    if (auto own = standalone(filesystem, entry.name); own.is_valid()) {
                        component_textures_[lower(entry.name)] = own;
                        continue;
                    }
                }
                const auto& rect = entry.rectangle;
                atlas_regions_[lower(entry.name)] = Rect2(static_cast<float>(rect.x), static_cast<float>(rect.y),
                                                          static_cast<float>(rect.width), static_cast<float>(rect.height));
            }
        } else {
            unresolved_.push_back("MT_CommandBar page: " + failure);
        }
    } else {
        unresolved_.push_back("MT_CommandBar: " + core::format_diagnostic(atlas.error()));
    }

    // Named component art may be a mod's loose texture rather than an atlas entry.
    run->cache_art = [this, fs = &filesystem, &attempted_art = run->attempted_art](const std::string& name) {
        const vfs::Vfs& filesystem = *fs;
        if (name.empty() || atlas_region(name) || !attempted_art.insert(lower(name)).second) return;
        if (auto texture = standalone(filesystem, name); texture.is_valid()) component_textures_[lower(name)] = texture;
    };
    const auto& cache_art = run->cache_art;
    for (const auto* name : {&identity_blank_, &identity_hover_, &identity_selected_, &garrison_icon_, &slot_empty_, &slot_filled_})
        cache_art(*name);
    for (const auto& name : identity_bar_.back) cache_art(name);
    for (const auto& name : identity_bar_.overlay) cache_art(name);

    auto& blob_textures = run->blob_textures;
    if (auto materials = data::load_document(filesystem, "data/xml/shadowblobmaterials.xml")) {
        for (const auto& material_node : materials.value().root.children) {
            if (lower(material_node.name) != "material") continue;
            std::string name, texture = "w_shadow_blob.tga", mode = "modulate";
            for (const auto& attribute : material_node.attributes)
                if (lower(attribute.name) == "name") name = lower(trim(attribute.value));
            for (const auto& child : material_node.children) {
                if (lower(child.name) == "texture_name") texture = trim(child.raw_text);
                if (lower(child.name) == "render_mode") mode = lower(trim(child.raw_text));
            }
            if (!name.empty() && !texture.empty()) {
                if (mode == "alpha" || mode == "modulate") blob_textures[name] = {texture, mode == "modulate"};
            }
        }
    }
    };
    // Returns true when every unit type is done; a budget (milliseconds, 0 = none) is checked between types.
    const auto types = [this, run, &filesystem, &catalog, &live](const double budget_ms) -> bool {
        const auto started = std::chrono::steady_clock::now();
        const units::UnitTables* tables = live.tables();
        const sim::tactical::CombatTable* combat = live.effects_combat();
        const sim::tactical::DurabilityTable* durability = live.world_durability();
        if (tables == nullptr) return true;
        auto& blob_textures = run->blob_textures;
        for (; run->next_type < tables->units.size(); ++run->next_type) {
            if (budget_ms > 0.0 && run->next_type > 0
                && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() >= budget_ms)
                return false;
            const units::UnitType& type = tables->units[run->next_type];
        const sim::tactical::TypeId id = battle::type_id(type.id);
        TypeUi ui_type;
        ui_type.selectable = type.selectable && !type.selection_denied;
        ui_type.team = type.ability_team_dispatch;
        ui_type.bar_admitted = type.bar_admitted;
        ui_type.name = type.id;
        ui_type.shielded = type.shielded;
        ui_type.layer_z = to_float(type.movement.layer_z_adjust.value_or(sim::math::Fixed{}));
        ui_type.max_thrust = to_float(type.movement.max_thrust.value_or(sim::math::Fixed{}));
        for (const auto& blob : type.healing_blobs) {
            if (!viewer::healing_blob_admitted(*tables, blob.style)) continue;
            const auto blob_material = blob_textures.find(lower(blob.material));
            if (blob_material == blob_textures.end() || blob.range.raw() <= 0) continue;
            const auto texture = standalone(filesystem, blob_material->second.texture);
            if (texture.is_null()) continue;
            Ref<StandardMaterial3D> art;
            art.instantiate();
            art->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
            art->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
            if (blob_material->second.modulate) art->set_blend_mode(BaseMaterial3D::BLEND_MODE_MUL);
            art->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
            art->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
            art->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, texture);
            art->set_albedo(Color(blob.colour[0] / 255.0F, blob.colour[1] / 255.0F,
                blob.colour[2] / 255.0F, blob.colour[3] / 255.0F));
            Ref<PlaneMesh> mesh;
            mesh.instantiate();
            mesh->set_size(Vector2(1.0F, 1.0F));
            mesh->set_material(art);
            ui_type.healing_blobs.push_back({mesh, {}, 2.0F * to_float(blob.range), blob.material, blob.colour});
        }
        for (std::size_t slot = 0; slot < std::min(type.abilities.size(), ui_type.abilities.size()); ++slot) {
            ui_type.abilities[slot] = ui::ability_index(type.abilities[slot].type);
            // WU-44: the unit's authored Alternate_Icon_Name, as on its button and card.
            run->cache_art(ui::ability_card_looks(type.id, ui_type.abilities[slot], &catalog, nullptr).icon);
            auto& icon = ui_type.ability_icons[slot];
            icon = ui::resolved_ability_icon(type.id, ui_type.abilities[slot], &catalog,
                [this](const std::string_view name) { return atlas_region(std::string(name)).has_value(); });
            ui_type.ability_regions[slot] = atlas_region(icon);
            ui_type.ability_textures[slot] = art_texture(icon);
        }
        std::string ship_class;
        std::optional<int> bracket;
        if (auto object = catalog.resolve(type.id, data::Category::game_object)) {
            const auto scale = type.scale_factor ? to_float(*type.scale_factor) : number(tag(object.value(), "Scale_Factor")).value_or(1.0F);
            if (const auto box = number(tag(object.value(), "Select_Box_Scale"))) {
                ui_type.circle_side = ui::selection_circle_side(*box, scale);
            }
            ship_class = lower(tag(object.value(), "Ship_Class"));
            if (const auto size = number(tag(object.value(), "GUI_Bracket_Size"))) bracket = static_cast<int>(*size);
            ui_type.bounds_scale = number(tag(object.value(), "GUI_Bounds_Scale")).value_or(1.0F);
            ui_type.hide_health_bar = yes(tag(object.value(), "GUI_Hide_Health_Bar"));
            ui_type.icon = lower(ui::object_icon_name(object.value(), catalog));
            run->cache_art(ui_type.icon.empty() ? identity_fallback_icon_ : ui_type.icon);
            ui_type.hero_head = ui::hero_world_identity(type.named_hero, yes(tag(object.value(), "Show_Hero_Head")));
        } else {
            unresolved_.push_back("type " + type.id + ": " + core::format_diagnostic(object.error()));
        }
        ui_type.bar = live.land_terrain()
            ? ui::land_bar_size(type.category_mask, type.named_hero || type.generic_hero, bracket)
            : ui::bar_size(ship_class, bracket);
        const auto* profile = combat ? combat->find(id) : nullptr;
        const sim::tactical::DurabilityProfile* health = durability != nullptr ? durability->find(id) : nullptr;
        for (std::size_t index = 0; index < type.hardpoints.size(); ++index) {
            const units::Hardpoint& source = type.hardpoints[index];
            HardpointUi hardpoint;
            if (auto object = catalog.resolve(source.id, data::Category::hardpoint)) {
                const auto key = trim(tag(object.value(), "Tooltip_Text"));
                if (const auto* entry = run->text_database ? run->text_database->find(key) : nullptr) {
                    hardpoint.tooltip = data::ui::to_utf8(entry->value);
                } else {
                    hardpoint.tooltip = key;
                    if (!key.empty()) unresolved_.push_back("hardpoint Tooltip_Text unresolved: " + key);
                }
            }
            if (const auto art = run->reticle_art.find(trim(source.type_name)); art != run->reticle_art.end()) {
                hardpoint.art = art->second;
            }
            hardpoint.targetable = source.targetable;
            if (tables->domain == sim::tactical::BattleDomain::land) {
                if (source.attachment.position) {
                    hardpoint.land_bone = land_reticle_bone(profile, health, index, source.attachment.owner_bone_index);
                }
            } else if (profile != nullptr) {
                for (const auto& point : profile->hardpoints) {
                    if (point.hardpoint != index) continue;
                    hardpoint.local = {to_float(point.position.x), to_float(point.position.y), to_float(point.position.z)};
                }
            }
            for (const auto* name : {&hardpoint.art.enemy, &hardpoint.art.enemy_tracked,
                    &hardpoint.art.friendly, &hardpoint.art.friendly_tracked, &hardpoint.art.repairing,
                    &hardpoint.art.disabled, &hardpoint.art.disabled_tracked}) {
                for (const auto& texture : *name) {
                    if (!reticles_.contains(texture)) reticles_[texture] = standalone(filesystem, texture);
                }
            }
            ui_type.hardpoints.push_back(std::move(hardpoint));
        }
        types_.emplace(id, std::move(ui_type));
        }
        return true;
    };
    if (enqueue == nullptr) {
        head();
        atlas_and_art();
        static_cast<void>(types(0.0));
        return;
    }
    const EnqueueLoadStep queue = *enqueue;
    queue([head]() -> bool { MenuTimeline::detail("world ui settings and fonts"); head(); return true; });
    queue([atlas_and_art]() -> bool { MenuTimeline::detail("world ui atlas and art"); atlas_and_art(); return true; });
    queue([this, &filesystem, &catalog, &live, run]() -> bool {
        MenuTimeline::detail("world ui icon read-ahead");
        // The reticle art a type's hardpoints ask for in the type step (run->reticle_art is complete and read-only from here).
        start_icon_read_ahead(filesystem, catalog, live, [run](const units::UnitType& type) {
            std::vector<std::string> textures;
            for (const units::Hardpoint& source : type.hardpoints) {
                const auto art = run->reticle_art.find(trim(source.type_name));
                if (art == run->reticle_art.end()) continue;
                for (const auto* names : {&art->second.enemy, &art->second.enemy_tracked, &art->second.friendly,
                         &art->second.friendly_tracked, &art->second.repairing, &art->second.disabled,
                         &art->second.disabled_tracked}) {
                    textures.insert(textures.end(), names->begin(), names->end());
                }
            }
            return textures;
        });
        return true;
    });
    struct TypeStep final {
        WorldUiView* view;
        std::function<bool(double)> types;
        EnqueueLoadStep enqueue;
        bool operator()() const {
            MenuTimeline::detail("world ui unit types");
            if (types(6.0)) {
                view->finish_icon_read_ahead();
                return true;
            }
            enqueue(*this); // the pump's own budget decides whether the next slice runs in this frame
            return true;
        }
    };
    queue(TypeStep{this, types, queue});
}


void WorldUiView::prepare_waypoints(const vfs::Vfs& filesystem, const std::shared_ptr<GodotShaderCache>& shaders) {
    waypoint_assets_.clear();
    path_lines_.reset();
    path_line_texel_ = Color(1.0F, 1.0F, 1.0F, 1.0F);
    bool prediction_paths = false;
    if (auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml")) {
        for (const auto& node : constants.value().root.children) {
            const auto name = lower(node.name);
            if (name == "waypointflagmodelname" || name == "waypointlinetexturename") {
                data::tag_trace::used(node);
                (name == "waypointflagmodelname" ? waypoint_model_ : waypoint_texture_) = trim(node.raw_text);
            } else if (name == "shoulddisplaypredictionpaths") {
                // PL-01: the one switch of the selected-ship path line; retail data has it false.
                data::tag_trace::used(node);
                prediction_paths = yes(trim(node.raw_text));
            } else if (name == "waypointlinelanddashlength" || name == "waypointlinelandgaplength"
                || name == "waypointlinelanddashvelocity") {
                const auto value = number(trim(node.raw_text));
                if (!value || *value < 0.0F) { unresolved_.push_back(node.name + ": invalid waypoint dash value"); continue; }
                data::tag_trace::used(node);
                if (name == "waypointlinelanddashlength") waypoint_dash_ = *value;
                else if (name == "waypointlinelandgaplength") waypoint_gap_ = *value;
                else waypoint_velocity_ = *value;
            }
        }
    }
    if (!waypoint_texture_.empty()) {
        const auto image = standalone(filesystem, waypoint_texture_);
        if (image.is_valid()) {
            const auto pixel = image->get_image()->get_pixel(0, 0);
            waypoint_colour_ *= pixel; // OF-05: line-list UVs are all (0,0).
            path_line_texel_ = pixel;  // PL-04: the path line reads the same texel
        }
    }
    if (prediction_paths) {
        path_lines_ = std::make_unique<PathLineView>(*host_);
        // PL-04: the constant colour (128, 255, 128, 128) times the line texture's first texel.
        path_lines_->set_colour(Color(128.0F / 255.0F, 1.0F, 128.0F / 255.0F, 128.0F / 255.0F) * path_line_texel_);
    }
    if (waypoint_model_.empty()) return;
    auto loaded = assets::load_model(filesystem, "data/art/models/" + waypoint_model_);
    if (!loaded) { unresolved_.push_back("waypoint flag: " + core::format_diagnostic(loaded.error())); return; }
    waypoint_renderer_ = std::make_unique<GodotRenderer>(*host_, shaders, false);
    const auto& model = loaded.value();
    for (const auto& mesh : model.meshes) for (const auto& submesh : mesh.submeshes) {
        if (!mesh.visible || scene::is_shadow_volume_shader(submesh.shader)) continue;
        const auto [selector, effect_missing] = scene::mounted_selector(filesystem, submesh.shader);
        if (!selector) { unresolved_.push_back("waypoint flag shader: " + submesh.shader); continue; }
        MaterialDescription material;
        material.program = std::string(selector->program);
        material.technique = std::string(selector->technique);
        material.pass_name = std::string(selector->pass);
        material.pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
        std::string texture;
        if (!effect_missing) for (const auto& parameter : submesh.parameters) {
            material.bindings.push_back({parameter.name, parameter.value});
            if (parameter.name == "BaseTexture" && std::holds_alternative<std::string>(parameter.value))
                texture = std::get<std::string>(parameter.value);
        }
        std::optional<assets::Texture> texels;
        if (effect_missing) texels = family_placeholder_texture(legacy::TexturePlaceholder::black);
        if (!effect_missing) {
            if (const auto path = assets::resolve_texture(filesystem, texture, "waypoint flag"); !path.empty())
                if (auto value = assets::load_texture(filesystem, path)) texels = std::move(value).value();
        }
        if (!texels) { unresolved_.push_back("waypoint flag texture: " + texture); continue; }
        auto geometry = model;
        geometry.meshes = {mesh};
        geometry.meshes.front().submeshes = {submesh};
        const auto asset = static_cast<sim::AssetId>(waypoint_assets_.size() + 1);
        if (auto uploaded = waypoint_renderer_->upload(asset, geometry, *texels, material); !uploaded) {
            unresolved_.push_back("waypoint flag: " + core::format_diagnostic(uploaded.error())); continue;
        }
        waypoint_renderer_->set_casts_shadows(asset, false);
        waypoint_assets_.push_back(asset);
    }
}

} // namespace eawr::presentation::godot_backend
