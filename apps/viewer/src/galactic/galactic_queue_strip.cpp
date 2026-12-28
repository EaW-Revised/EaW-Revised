#include "galactic_queue_strip.hpp"
#include "galactic_mode_internal.hpp"
#include "command_bar_scale.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/build_tray_geometry.hpp"
#include "ui/build_queue_dial.hpp"
#include "ui/hud_icon_text.hpp"
#include "ui/tactical_hud_internal.hpp"

#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace tray = presentation::ui::build_tray;
namespace {

// Project presentation values of the strip, UI reference units unless named otherwise (GBT-19).
constexpr float side_pad = 4.0F;
constexpr float slot_gap = 3.5F;
constexpr float percent_half_width = 25.0F, percent_half_height = 6.0F; // the bar's own percentage box (PU-64)
constexpr float card_half = 25.0F;   // half a build card: the lights never reach past the cards' top
constexpr float slot_half = 27.0F;   // half a queue slot: where the lights start under a place
constexpr float count_scale = 1.35F; // the "x3" and "+N" text against the percentage's size
constexpr float more_scale = 1.8F;
constexpr std::uint64_t behind_interval_msec = 250;
// An interface element larger than this is a full-screen layer, not something an icon lies over (reference units).
constexpr float behind_max_width = 640.0F, behind_max_height = 356.0F;
// A bar that paints at least this share of the area behind its queue places has a panel there, not lights under them.
constexpr float panel_share = 0.5F;
// What counts as showing under the places: this opacity, over this share of a row of the cells (a stray texel is not
// art). A rail reaching this high in its cell holds the icons above it; lower art (a line, a low glow) lies behind icons
// that rest on the tray.
constexpr float light_opacity = 0.15F, light_row = 0.2F, full_rail = 0.75F;

std::size_t queue_domain(const std::size_t lane) { return lane == 0 ? 1U : 0U; } // State::queue_buttons is land, space

std::string first_of(const data::ui::CommandBarComponent& component, const data::ui::Field field) {
    const auto list = component.list(field);
    return list.empty() ? std::string{} : list.front();
}

Vector2 anchor_point(const data::ui::ShellAnchor& anchor) {
    const auto origin = anchor.origin.value_or(assets::Vec2f{
        anchor.rect.x + anchor.rect.width * 0.5F, anchor.rect.y + anchor.rect.height * 0.5F});
    return Vector2(origin.x, origin.y);
}

std::string_view stem(std::string_view name) {
    if (const auto slash = name.find_last_of("/\\"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    if (const auto dot = name.find_last_of('.'); dot != std::string_view::npos) name = name.substr(0, dot);
    return name;
}

void set_text_if_changed(EawrHudText& label, const String& value) {
    if (label.get_text() != value) label.set_text(value);
}

void set_visible_if_changed(Control& control, const bool visible) {
    if (control.is_visible() != visible) control.set_visible(visible);
}

const std::vector<viewer::galactic::ProductionItem> no_items;

std::vector<tray::QueueKey> keys_of(const std::vector<sim::galactic::ProductionEntry>& queue) {
    std::vector<tray::QueueKey> keys;
    keys.reserve(queue.size());
    for (const auto& entry : queue) keys.push_back({entry.type, entry.builder, entry.build_id});
    return keys;
}

// The planet's queue of one lane in the newest publication, or none.
const std::vector<sim::galactic::ProductionEntry>* published_queue(const GalacticMode::State& state, const std::size_t lane) {
    if (!state.published_snapshot || !state.published_snapshot->production()) return nullptr;
    for (const auto& planet : state.published_snapshot->production()->planets) {
        if (planet.planet != state.selected_planet) continue;
        const auto domain = lane == 0 ? sim::galactic::ProductionDomain::space : sim::galactic::ProductionDomain::ground;
        return &planet.queues[static_cast<std::size_t>(domain)];
    }
    return nullptr;
}

// The queue the HUD may show of one lane, empty when there is none to show.
const std::vector<viewer::galactic::ProductionItem>& shown_queue(const GalacticMode::State& state, const std::size_t lane) {
    const auto facts = state.hud_facts.find(state.selected_planet);
    if (facts == state.hud_facts.end() || !state.selected_hud.queues_enabled) return no_items;
    const auto& queue = lane == 0 ? facts->second.space_queue : facts->second.ground_queue;
    return queue ? *queue : no_items;
}

// A command bar layer of `texture` centred on a control of `size` (GHUD-R04 / PU-63: its own size times the component's
// Scale), the control's own box when there is no texture.
Rect2 centred_layer(const Vector2 size, const Ref<Texture2D>& texture, const float scale) {
    if (texture.is_null()) return Rect2(Vector2(), size);
    const Vector2 layer = Vector2(static_cast<float>(texture->get_width()), static_cast<float>(texture->get_height())) * scale;
    return Rect2((size - layer) * 0.5F, layer);
}

struct Triangles final {
    PackedVector2Array points, uvs;
    PackedColorArray colours;
    PackedInt32Array indices;
    void add(const Vector2 point, const Vector2 uv) {
        indices.push_back(static_cast<int32_t>(points.size()));
        points.push_back(point);
        uvs.push_back(uv);
        colours.push_back(Color(1, 1, 1, 1));
    }
    // A rectangle `at` showing the texture coordinates of `uv`.
    void quad(const Rect2& at, const Rect2& uv) {
        const Vector2 a = at.position, b(at.get_end().x, at.position.y), c = at.get_end(), d(at.position.x, at.get_end().y);
        const Vector2 ua = uv.position, ub(uv.get_end().x, uv.position.y), uc = uv.get_end(), ud(uv.position.x, uv.get_end().y);
        add(a, ua); add(b, ub); add(c, uc);
        add(a, ua); add(c, uc); add(d, ud);
    }
};

// Where the bar shows at least `opacity` on a grid of points over `areas` (shell units, y up): the share of the points,
// and how high in the areas the highest row that shows lies (0 none, 1 the top). A mesh can lie there and show nothing:
// clear texels, or an additive mesh's black.
struct Paint final {
    float share{}, top{};
};
// `read` keeps each texture's picture: reading one back waits for the render thread, so each is read once.
Paint paint_over(const std::vector<EawrTacticalHud::Mesh>& meshes, const std::optional<std::uint32_t> alternate,
    const std::vector<presentation::ui::ShellRect>& areas, const float opacity, const int rows,
    std::map<std::uint64_t, Ref<Image>>& read) {
    constexpr int columns = 5;
    int covered{}, total{};
    std::vector<int> row_hits(static_cast<std::size_t>(rows));
    std::vector<std::pair<const EawrTacticalHud::Mesh*, Ref<Image>>> images;
    for (const auto& mesh : meshes) {
        if (mesh.texture.is_null() || (mesh.alternate && mesh.alternate != alternate)) continue;
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) continue;
        images.emplace_back(&mesh, Ref<Image>());
    }
    for (const auto& area : areas) {
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const float x = area.x0 + (area.x1 - area.x0) * (static_cast<float>(column) + 0.5F) / columns;
                const float y = area.y0 + (area.y1 - area.y0) * (static_cast<float>(row) + 0.5F) / static_cast<float>(rows);
                ++total;
                for (auto& [mesh, image] : images) {
                    const auto map = tray::uv_map_at(mesh->triangles, x, y);
                    if (!map) continue;
                    if (image.is_null()) {
                        const auto id = static_cast<std::uint64_t>(mesh->texture->get_instance_id());
                        if (const auto kept = read.find(id); kept != read.end()) image = kept->second;
                        else {
                            image = mesh->texture->get_image();
                            if (image.is_valid() && image->is_compressed()) image->decompress();
                            read.emplace(id, image);
                        }
                        if (image.is_null()) continue;
                    }
                    const auto [u, v] = map->at(x, y);
                    const auto wrap = [](const double value, const int size) {
                        return std::clamp(static_cast<int>((value - std::floor(value)) * size), 0, size - 1);
                    };
                    const Color texel = image->get_pixel(wrap(u, image->get_width()), wrap(v, image->get_height()));
                    const float seen = mesh->blend == presentation::ui::ShellBlend::additive
                        ? texel.a * std::max({texel.r, texel.g, texel.b}) : texel.a;
                    if (seen > opacity) {
                        ++covered;
                        ++row_hits[static_cast<std::size_t>(row)];
                        break;
                    }
                }
            }
        }
    }
    if (total == 0) return {};
    const float enough = light_row * static_cast<float>(columns) * static_cast<float>(areas.size());
    int highest{};
    for (int row = 0; row < rows; ++row)
        if (static_cast<float>(row_hits[static_cast<std::size_t>(row)]) >= enough) highest = row + 1;
    return {static_cast<float>(covered) / static_cast<float>(total), static_cast<float>(highest) / static_cast<float>(rows)};
}

// The bar's picture inside `cell` (shell units, y up) as `width` x `height` premultiplied colour (row 0 on top), one
// sample a unit across: the meshes laid over each other in order, an additive one adding its light.
std::vector<float> light_picture(const std::vector<EawrTacticalHud::Mesh>& meshes, const std::optional<std::uint32_t> alternate,
    const presentation::ui::ShellRect& cell, int& width, int& height, std::map<std::uint64_t, Ref<Image>>& read) {
    width = std::max(1, static_cast<int>(std::lround(cell.x1 - cell.x0)));
    height = std::max(1, static_cast<int>(std::lround(cell.y1 - cell.y0)));
    std::vector<float> rgb(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3U);
    for (const auto& mesh : meshes) {
        if (mesh.texture.is_null() || (mesh.alternate && mesh.alternate != alternate)) continue;
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) continue;
        Ref<Image> image;
        for (int row = 0; row < height; ++row) {
            for (int column = 0; column < width; ++column) {
                const float x = cell.x0 + (cell.x1 - cell.x0) * (static_cast<float>(column) + 0.5F) / static_cast<float>(width);
                const float y = cell.y1 - (cell.y1 - cell.y0) * (static_cast<float>(row) + 0.5F) / static_cast<float>(height);
                const auto map = tray::uv_map_at(mesh.triangles, x, y);
                if (!map) continue;
                if (image.is_null()) {
                    const auto id = static_cast<std::uint64_t>(mesh.texture->get_instance_id());
                    if (const auto kept = read.find(id); kept != read.end()) image = kept->second;
                    else {
                        image = mesh.texture->get_image();
                        if (image.is_valid() && image->is_compressed()) image->decompress();
                        read.emplace(id, image);
                    }
                    if (image.is_null()) break;
                }
                const auto [u, v] = map->at(x, y);
                const auto wrap = [](const double value, const int size) {
                    return std::clamp(static_cast<int>((value - std::floor(value)) * size), 0, size - 1);
                };
                const Color texel = image->get_pixel(wrap(u, image->get_width()), wrap(v, image->get_height()));
                float* out = &rgb[(static_cast<std::size_t>(row) * static_cast<std::size_t>(width) + static_cast<std::size_t>(column)) * 3U];
                const float colour[3] = {texel.r, texel.g, texel.b};
                for (int channel = 0; channel < 3; ++channel) {
                    if (mesh.blend == presentation::ui::ShellBlend::additive) out[channel] += colour[channel] * texel.a;
                    else out[channel] = out[channel] * (1.0F - texel.a) + colour[channel] * texel.a;
                }
            }
        }
    }
    return rgb;
}

// The squares around every other queue place: what a framed panel paints.
std::vector<presentation::ui::ShellRect> around_places(const std::vector<tray::QueuePlace>& places) {
    constexpr float reach = 22.0F;
    std::vector<presentation::ui::ShellRect> areas;
    for (std::size_t index = 0; index < places.size(); index += 2)
        areas.push_back({places[index].x - reach, places[index].y - reach, places[index].x + reach, places[index].y + reach});
    return areas;
}

// Every shown interface element under `node` that an icon above `edge` (global y) can lie over; `skip` is the tray's layer.
void collect_behind(const Node& node, const Node* skip, const float edge, const Vector2 limit, std::vector<Rect2>& out) {
    for (int index = 0; index < node.get_child_count(); ++index) {
        const Node* child = node.get_child(index);
        if (child == skip) continue;
        if (const auto* control = Object::cast_to<Control>(child)) {
            if (!control->is_visible()) continue;
            const String kind = control->get_class();
            const Rect2 rect = control->get_global_rect();
            if ((kind.contains("Button") || kind.contains("Label") || kind.contains("TextureRect") || kind.contains("Panel")
                    || kind.contains("Text") || kind.contains("NinePatch") || kind.contains("List"))
                && rect.size.x > 2.0F && rect.size.y > 2.0F && rect.size.x <= limit.x && rect.size.y <= limit.y
                && rect.position.y < edge - 2.0F)
                out.push_back(rect);
        }
        collect_behind(*child, skip, edge, limit, out);
    }
}

} // namespace

GalacticQueueStrip::GalacticQueueStrip() = default;
// The controls are children of the HUD and go with it; only the canvas items are the strip's own.
GalacticQueueStrip::~GalacticQueueStrip() { clear_art(); }

void GalacticQueueStrip::clear_art() {
    if (RenderingServer* rendering = RenderingServer::get_singleton())
        for (const RID& item : items_) rendering->free_rid(item);
    items_.clear();
}

void GalacticQueueStrip::release() {
    clear_art();
    if (root_) { root_->hide(); root_->queue_free(); }
    root_ = nullptr;
    art_ = nullptr;
    panels_ = {};
    slots_ = {};
    art_key_.reset();
    row_.reset();
    lights_.reset();
    icon_alpha_.clear();
    hover_key_.reset();
}

void GalacticQueueStrip::build(GalacticMode::State& state, Control& layer) {
    release();
    root_ = memnew(Control);
    root_->set_name("GalacticBuildTrayQueue");
    root_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    layer.add_child(root_);
    art_ = memnew(Control);
    art_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    root_->add_child(art_);
    for (auto*& panel : panels_) {
        panel = memnew(Control);
        panel->set_mouse_filter(Control::MOUSE_FILTER_STOP);
        panel->set_force_pass_scroll_events(false);
        panel->hide();
        root_->add_child(panel);
    }
    // Every shadow lies under every slot, so a shadow never darkens the neighbour's icon.
    for (auto& lane : slots_) {
        for (auto& slot : lane) {
            slot.shadow = memnew(TextureRect);
            slot.shadow->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            slot.shadow->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            slot.shadow->hide();
            root_->add_child(slot.shadow);
            slot.more_shadow = memnew(Label);
            slot.more_shadow->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            slot.more_shadow->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
            slot.more_shadow->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
            slot.more_shadow->add_theme_color_override("font_color", Color(0, 0, 0, 0.9F));
            slot.more_shadow->add_theme_color_override("font_outline_color", Color(0, 0, 0, 0.7F));
            slot.more_shadow->hide();
            root_->add_child(slot.more_shadow);
        }
    }
    for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
        const auto& names = state.queue_buttons[queue_domain(lane)];
        if (names.empty()) continue; // a bar with no queue slot of this kind has no queue to show
        for (std::size_t index = 0; index < slots_[lane].size(); ++index) {
            auto& slot = slots_[lane][index];
            slot.component = names[std::min(index, names.size() - 1)];
            const auto* component = state.command_catalog.find(slot.component);
            slot.button = memnew(EawrHudButton);
            slot.button->set_name(String("build_tray_queue_") + (lane == 0 ? "space_" : "ground_") + String::num_int64(static_cast<int64_t>(index)));
            slot.button->hide();
            slot.button->set_force_pass_scroll_events(false);
            slot.button->set_button_mask(MOUSE_BUTTON_MASK_RIGHT);
            slot.button->set_order_icon({}, false);
            const auto blank = state.command_texture(first_of(*component, data::ui::Field::blank_texture_name));
            slot.button->set_texture_normal(blank);
            slot.button->set_texture_disabled(blank);
            slot.dial = memnew(EawrBuildQueueDial);
            slot.dial->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            slot.dial->set_texture(state.command_texture(first_of(*component, data::ui::Field::build_texture_name)));
            slot.button->add_child(slot.dial);
            slot.percent = memnew(EawrHudText);
            slot.percent->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            slot.button->add_child(slot.percent);
            slot.count = memnew(EawrHudText);
            slot.count->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            const auto hover = state.command_texture(first_of(*component, data::ui::Field::mouse_over_texture_name));
            if (!component->flag(data::ui::Field::swap_texture)) slot.button->set_special_overlays(hover, {}, {}, false, true);
            else slot.button->set_texture_hover(hover);
            slot.button->add_child(slot.count); // over the hover art
            // As the bar's queue slot: the cancel is a right release, the story hears the left release of the slot at this
            // place (a place the bar does not have raises nothing).
            if (index < names.size())
                slot.button->set_left_release_action([this, lane, index, &state, name = slot.component] {
                    // "+N" is not the bar's queue place: the story hears only a real stack.
                    if (!slots_[lane][index].hidden) state.raise_story_click(name);
                });
            slot.button->set_action([this, lane, index] { if (state_) cancel(*state_, lane, index); });
            slot.button->set_sounds(*component, [&state](const std::string& sfx) { if (state.audio) state.audio->ui_sound(sfx); });
            root_->add_child(slot.button);
        }
    }
    built_for_ = state.command_bar->get_instance_id();
}

float GalacticQueueStrip::place(GalacticMode::State& state, Control& layer, const tray::TrayLayout& layout, const Place& place) {
    state_ = &state;
    if (!state.command_bar) return 0.0F;
    if (!root_ || built_for_ != state.command_bar->get_instance_id() || root_->get_parent() != &layer) build(state, layer);
    // The art depends on the layout alone and the slots on what is queued, so a publication that changes neither costs a
    // comparison and nothing else.
    const ArtKey key{built_for_, state.command_bar->alternate(), state.command_bar->placement(), place.left, place.right,
        place.edge, place.centre_gap, place.bordered, state.hud->get_size()};
    const bool laid_out = !art_key_ || !(*art_key_ == key);
    if (laid_out) {
        art_key_ = key;
        arrange(state, layout, place);
    }
    if (row_ && (laid_out || planet_ != state.selected_planet || content_[0] != shown_queue(state, 0)
            || content_[1] != shown_queue(state, 1)))
        fill(state, place);
    // A tray with no room for the strip, or a bar with no queue slots, keeps the bar's own queue.
    placed_ = height_ > 0.0F;
    return height_;
}

void GalacticQueueStrip::arrange(GalacticMode::State& state, const tray::TrayLayout& layout, const Place& place) {
    const float ui = static_cast<float>(state.command_bar->placement().scale);
    clear_art();
    art_source_ = "none";
    rail_ = {};
    height_ = 0.0F;
    edge_ = place.edge;
    row_.reset();
    shadows_stale_ = true;
    ++art_builds_;
    for (auto* panel : panels_) panel->hide();
    // The bar's own size of a queued entry: its build dial, which covers the icon.
    float native{};
    for (const auto& lane : slots_) {
        const auto& slot = lane.front();
        if (!slot.button) continue;
        const auto* component = state.command_catalog.find(slot.component);
        const auto dial = state.command_texture(first_of(*component, data::ui::Field::build_texture_name));
        const float width = dial.is_valid()
            ? static_cast<float>(dial->get_width()) * viewer::galactic::command_bar_component_scale(*component, ui)
            : state.command_buttons.at(slot.component)->get_size().x * 0.65F;
        native = std::max(native, width);
    }
    const auto row = tray::queue_strip_row(place.left, place.right, place.centre_gap, side_pad * ui, slot_gap * ui, native);
    if (!row) {
        for (auto& lane : slots_)
            for (auto& slot : lane) { slot.shown = false; if (slot.button) slot.button->hide(); }
        return;
    }
    centre_up_ = draw_art(state, layout, place, *row, native);
    height_ = std::max(height_, centre_up_ + 0.5F * row->size + 4.0F * ui);
    row_ = *row;
}

float GalacticQueueStrip::draw_art(GalacticMode::State& state, const tray::TrayLayout& layout, const Place& place,
    const tray::QueueStripRow& row, const float native) {
    const float ui = static_cast<float>(state.command_bar->placement().scale);
    const auto& meshes = state.command_bar->meshes();
    const auto alternate = state.command_bar->alternate();
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto submit = [&](const EawrTacticalHud::Mesh& mesh, const Triangles& triangles) {
        if (triangles.points.is_empty()) return;
        const RID item = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(item, art_->get_canvas_item());
        rendering->canvas_item_set_default_texture_repeat(item, RenderingServer::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
        rendering->canvas_item_set_default_texture_filter(item, RenderingServer::CANVAS_ITEM_TEXTURE_FILTER_LINEAR);
        if (mesh.blend == presentation::ui::ShellBlend::additive) {
            if (additive_.is_null()) {
                additive_.instantiate();
                additive_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
            }
            rendering->canvas_item_set_material(item, additive_->get_rid());
        }
        rendering->canvas_item_add_triangle_array(item, triangles.indices, triangles.points, triangles.colours, triangles.uvs,
            PackedInt32Array(), PackedFloat32Array(), mesh.texture->get_rid());
        items_.push_back(item);
    };
    const auto places_of = [&](const std::size_t lane) {
        std::vector<tray::QueuePlace> places;
        for (const auto& name : state.queue_buttons[queue_domain(lane)])
            if (const auto* anchor = state.command_anchors.find(name)) {
                const Vector2 point = anchor_point(*anchor);
                places.push_back({point.x, point.y});
            }
        return places;
    };

    // A framed panel of the bar's own, named by the layout for this faceplate (GBT-23).
    for (const auto& panel : layout.queue_panels) {
        for (const auto& mesh : meshes) {
            if (mesh.texture.is_null() || (mesh.alternate && mesh.alternate != alternate)) continue;
            if (static_cast<double>(mesh.texture->get_width()) != panel.texture_width
                || static_cast<double>(mesh.texture->get_height()) != panel.texture_height) continue;
            if (std::none_of(mesh.triangles.begin(), mesh.triangles.end(),
                    [&](const auto& triangle) { return core::iequals(stem(triangle.base_texture), stem(panel.texture)); })) continue;
            Triangles triangles;
            float centre_up{};
            for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
                const auto& box = lane == 0 ? panel.space : panel.ground;
                const auto places = places_of(lane);
                const auto u = [&](const double x) { return static_cast<float>(x / panel.texture_width); };
                const auto v = [&](const double y) { return static_cast<float>(y / panel.texture_height); };
                // The box's corners on the bar, sampled half a texel inside it.
                const auto top_left = tray::shell_point_at_uv(mesh.triangles, u(box[0] + 0.5), v(box[1] + 0.5));
                const auto bottom_right = tray::shell_point_at_uv(mesh.triangles, u(box[0] + box[2] - 0.5), v(box[1] + box[3] - 0.5));
                if (!top_left || !bottom_right || places.empty()) continue;
                const float units_wide = (bottom_right->first - top_left->first) * static_cast<float>(box[2] / (box[2] - 1.0));
                const float units_high = (top_left->second - bottom_right->second) * static_cast<float>(box[3] / (box[3] - 1.0));
                if (!(units_wide > 0.0F) || !(units_high > 0.0F)) continue;
                const float height = units_high * ui;
                const float cap = static_cast<float>(panel.end) * units_wide / static_cast<float>(box[2]) * ui;
                // From the tray's side to the handle gap.
                const float left = row.lane[lane].first - (lane == 0 ? 1.0F : 0.0F);
                const float right = row.lane[lane].second + (lane == 1 ? 1.0F : 0.0F);
                const float top = place.edge - height;
                const auto piece = [&](const float x0, const float x1, const double from, const double to) {
                    if (x1 > x0) triangles.quad(Rect2(x0, top, x1 - x0, height),
                        Rect2(u(from), v(box[1]), u(to) - u(from), v(box[3])));
                };
                const float ends = std::min(cap, 0.5F * (right - left));
                piece(left, left + ends, box[0], box[0] + panel.end);
                piece(left + ends, right - ends, box[0] + panel.end, box[0] + box[2] - panel.end);
                piece(right - ends, right, box[0] + box[2] - panel.end, box[0] + box[2]);
                panels_[lane]->set_position(Vector2(left, top));
                panels_[lane]->set_size(Vector2(right - left, height));
                panels_[lane]->show();
                // The icons keep their authored height inside the panel.
                const float bottom_units = bottom_right->second - 0.5F * units_high / static_cast<float>(box[3]);
                centre_up = std::max(centre_up, (places.front().y - bottom_units) * ui);
                height_ = std::max(height_, height);
            }
            if (centre_up <= 0.0F) continue;
            submit(mesh, triangles);
            art_source_ = "panel";
            return centre_up;
        }
    }

    // Otherwise the bar's queue lights, copied from what the bar paints under its queue places (GBT-23).
    // What the bar shows is read once for a bar and faceplate; the tray moving or widening reads nothing again.
    if (!lights_ || lights_->alternate != alternate) {
        Lights lights{alternate, {}, {}};
        if (const auto* card = state.command_anchors.find(layout.entry_template)) {
            const float card_top = anchor_point(*card).y + card_half;
            // The bar's other buttons: art under one of them is its plate, which the bar still shows (GBT-23).
            std::vector<presentation::ui::ShellRect> controls;
            for (const auto& [name, button] : state.command_buttons) {
                const auto* component = state.command_catalog.find(name);
                const auto* anchor = state.command_anchors.find(name);
                if (!component || !anchor || name == "b_scroll_left" || name == "b_scroll_right"
                    || viewer::galactic::is_production_component(*component, state.choice_buttons.size())) continue;
                controls.push_back({anchor->rect.x, anchor->rect.y, anchor->rect.right(), anchor->rect.top()});
            }
            std::map<std::uint64_t, Ref<Image>> read;
            for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
                const auto places = places_of(lane);
                if (paint_over(meshes, alternate, around_places(places), 0.5F, 5, read).share >= panel_share) continue;
                const auto authored = tray::queue_authored_light_cells(places, card_top);
                if (tray::light_cells_hold_controls(authored, controls)) continue;
                // Each authored cell against its own mirror image: the middle ones can be flipped to hide the joins (#10332).
                std::vector<tray::QueueLightFit> fits(authored.size());
                for (std::size_t index = 0; authored.size() == 5 && index < authored.size(); ++index) {
                    int width{}, height{};
                    const auto picture = light_picture(meshes, alternate, authored[index], width, height, read);
                    fits[index] = tray::queue_light_fit(picture, width, height);
                }
                lights.cells[lane] = tray::queue_light_sequence(authored, fits);
                std::vector<presentation::ui::ShellRect> areas;
                for (const auto& cell : lights.cells[lane]) areas.push_back(cell.rect);
                lights.rail[lane] = paint_over(meshes, alternate, areas, light_opacity, 32, read).top;
                if (lights.rail[lane] <= 0.0F) lights.cells[lane].clear();
            }
        }
        lights_ = std::move(lights);
        ++bar_art_reads_;
    }
    const auto& cells = lights_->cells;
    rail_ = lights_->rail;
    float centre_up{};
    for (const auto& mesh : meshes) {
        if (mesh.texture.is_null() || (mesh.alternate && mesh.alternate != alternate)) continue;
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) continue;
        Triangles triangles;
        for (std::size_t lane = 0; lane < cells.size(); ++lane) {
            // Low art under the places of a bar with a border line is that line, which the tray itself draws (GBT-26).
            if (place.bordered && rail_[lane] < full_rail) continue;
            for (std::size_t index = 0; index < cells[lane].size() && index < tray::queue_strip_slots; ++index) {
                const auto& cell = cells[lane][index].rect;
                const bool flip = cells[lane][index].mirrored;
                const float width = cell.x1 - cell.x0, depth = cell.y1 - cell.y0;
                const float rail = std::max(1.0F, depth * row.pitch / width);
                const float left = row.centre_x[lane][index] - 0.5F * row.pitch;
                for (const auto& triangle : presentation::ui::inside_rect(mesh.triangles, cell, 0.0F, 0.0F)) {
                    for (const auto& vertex : triangle.vertices) {
                        const float across = (vertex.position.x - cell.x0) / width;
                        const Vector2 point(left + (flip ? 1.0F - across : across) * row.pitch,
                            place.edge - (vertex.position.y - cell.y0) / depth * rail);
                        triangles.add(point, Vector2(vertex.uv.x, vertex.uv.y));
                    }
                }
                if (rail_[lane] >= full_rail) centre_up = std::max(centre_up, rail + slot_half * ui * row.scale);
            }
        }
        if (!triangles.points.is_empty()) art_source_ = "lights";
        submit(mesh, triangles);
    }
    // The dial and the percentage never reach under the tray's edge; with no full rail under the slots they rest on it.
    const auto* component = state.command_catalog.find(slots_[0][0].component.empty() ? slots_[1][0].component : slots_[0][0].component);
    const auto offset = component ? component->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{}) : data::ui::Vec2{};
    const float resting = std::max(0.5F * native, (percent_half_height - offset.y) * ui) * row.scale;
    return std::max(centre_up, resting);
}

void GalacticQueueStrip::fill(GalacticMode::State& state, const Place& place) {
    const tray::QueueStripRow& row = *row_;
    planet_ = state.selected_planet;
    ++fills_;
    const auto placement = state.command_bar->placement();
    const float ui = static_cast<float>(placement.scale);
    for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
        content_[lane] = shown_queue(state, lane);
        const auto& queue = content_[lane];
        std::vector<tray::QueueKey> keys;
        keys.reserve(queue.size());
        for (const auto& item : queue) keys.push_back({item.type_id, item.builder, item.build_id});
        const auto items = tray::queue_items(tray::queue_runs(keys));
        for (std::size_t index = 0; index < slots_[lane].size(); ++index) {
            auto& slot = slots_[lane][index];
            // What the shadows depend on: whether there is one, its icon and where that stands.
            const bool was_shown = slot.shown;
            const auto was_hidden = slot.hidden;
            const auto was_box = slot.box;
            const std::string was_icon = slot.front.icon;
            slot.shown = slot.button && index < items.size();
            slot.hidden = slot.shown ? items[index].hidden : 0;
            slot.stacked = slot.shown ? items[index].run.count : 0;
            slot.build_ids.clear();
            slot.front = {};
            if (!slot.shown) {
                if (slot.button) slot.button->hide();
                shadows_stale_ |= was_shown;
                continue;
            }
            const auto& run = items[index].run;
            for (std::size_t entry = run.first; entry < run.first + run.count; ++entry) slot.build_ids.push_back(keys[entry].build_id);
            if (!slot.hidden) slot.front = viewer::galactic::queue_component(queue[run.first], run.first, lane == 0);

            const auto* component = state.command_catalog.find(slot.component);
            const auto* anchor = state.command_anchors.find(slot.component);
            const float scale = viewer::galactic::command_bar_component_scale(*component, ui);
            const Vector2 size = state.command_buttons.at(slot.component)->get_size();
            const auto dial_texture = state.command_texture(first_of(*component, data::ui::Field::build_texture_name));
            const float own = dial_texture.is_valid() ? static_cast<float>(dial_texture->get_width()) * scale : size.x * 0.65F;
            slot.scale = own > 0.0F ? row.size / own : row.scale;
            const Vector2 centre(row.centre_x[lane][index], place.edge - centre_up_);
            const Vector2 position = centre - size * (0.5F * slot.scale);
            slot.button->set_size(size);
            slot.button->set_scale(Vector2(slot.scale, slot.scale));
            slot.button->set_position(position);
            // The slot's own square takes the pointer, not the wide art around it, so neighbours never overlap.
            slot.button->set_hit_rect(Rect2((size - Vector2(own, own)) * 0.5F, Vector2(own, own)));
            slot.button->set_disabled(false); // "+N" takes the pointer too: its hover lists what is behind it, a right-click cancels the last
            slot.button->show();

            const Ref<Texture2D> icon = slot.hidden ? Ref<Texture2D>() : state.command_texture(slot.front.icon);
            Rect2 icon_box = centred_layer(size, icon, scale);
            // A mod's unit icon can be larger than its build dial; in the strip it stays inside the dial's square.
            if (const float widest = std::max(icon_box.size.x, icon_box.size.y); icon.is_valid() && widest > own) {
                const Vector2 fitted = icon_box.size * (own / widest);
                icon_box = Rect2((size - fitted) * 0.5F, fitted);
            }
            slot.button->set_icon_texture(icon);
            slot.button->set_cell_portrait_box(icon_box);
            const Rect2 dial_box = centred_layer(size, dial_texture, scale);
            slot.dial->set_position(dial_box.position);
            slot.dial->set_size(dial_box.size);
            slot.dial->set_percent(slot.hidden ? 100 : slot.front.percent.value_or(100));
            slot.box = Rect2(position + icon_box.position * slot.scale, icon_box.size * slot.scale);
            if (slot.hidden) slot.box = Rect2(centre - Vector2(row.size, row.size) * 0.5F, Vector2(row.size, row.size));

            // PU-64: the percentage centred on the bone plus Text_Offset (shell y up); the icon sits on the bone plus Icon_Offset.
            const auto text_offset = component->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
            const auto icon_offset = component->vec2(data::ui::Field::icon_offset).value_or(data::ui::Vec2{});
            set_text_if_changed(*slot.percent, !slot.hidden && slot.front.percent
                ? String::num_int64(*slot.front.percent) + "%" : String{});
            state.configure_command_bar_text(placement, *slot.percent, *component, *anchor);
            const Vector2 percent_size = Vector2(2.0F * percent_half_width * ui, 2.0F * percent_half_height * ui)
                .max(slot.percent->get_minimum_size());
            slot.percent->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
            slot.percent->set_size(percent_size);
            slot.percent->set_position(size * 0.5F
                + Vector2(text_offset.x - icon_offset.x, icon_offset.y - text_offset.y) * ui - percent_size * 0.5F);

            // GBT-20: the count at the icon's top right; GBT-21: "+N" centred on its own slot.
            String count;
            if (slot.hidden) count = String("+") + String::num_int64(static_cast<int64_t>(slot.hidden));
            else if (slot.stacked > 1) count = String::utf8("\xC3\x97") + String::num_int64(static_cast<int64_t>(slot.stacked));
            set_text_if_changed(*slot.count, count);
            state.configure_command_bar_text(placement, *slot.count, *component, *anchor);
            slot.count->set_colour(Color(1, 1, 1, 1));
            const float text_scale = slot.hidden ? more_scale : count_scale;
            const auto font = slot.count->font();
            const float line = font.is_valid() ? font->get_height(slot.count->glyph_pixels())
                                               : static_cast<float>(std::max(slot.count->glyph_pixels(), 1));
            slot.count->set_scale(Vector2(text_scale, text_scale));
            if (slot.hidden) {
                const Vector2 box(size.x / text_scale, line);
                slot.count->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
                slot.count->set_size(box);
                slot.count->set_position((size - box * text_scale) * 0.5F);
            } else {
                const Vector2 box(icon_box.size.x / text_scale, line);
                slot.count->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_RIGHT);
                slot.count->set_size(box);
                slot.count->set_position(icon_box.position);
            }
            if (slot.hidden && font.is_valid()) {
                const int pixels = std::max(1, static_cast<int>(std::lround(
                    static_cast<float>(slot.count->glyph_pixels()) * text_scale * slot.scale)));
                slot.more_shadow->add_theme_font_override("font", font);
                slot.more_shadow->add_theme_font_size_override("font_size", pixels);
                slot.more_shadow->add_theme_constant_override("outline_size", std::max(2, pixels / 3));
                slot.more_shadow->set_text(count);
                slot.more_shadow->set_position(slot.box.position + Vector2(0.0F, 1.0F));
                slot.more_shadow->set_size(slot.box.size);
            }
            shadows_stale_ |= !was_shown || was_hidden != slot.hidden || was_box != slot.box || was_icon != slot.front.icon;
        }
    }
}

void GalacticQueueStrip::end_update(GalacticMode::State& state) {
    state_ = &state;
    const bool placed = placed_;
    placed_ = false;
    if (root_) set_visible_if_changed(*root_, placed);
    if (placed != active_) {
        active_ = placed;
        state.hud_command_key.reset(); // the bar's next update shows or hides its own queue slots
        if (!placed) art_key_.reset();
    }
    if (!active_) return;
    follow_bar(state);
    draw_shadows(state);
}

void GalacticQueueStrip::follow_bar(GalacticMode::State& state) {
    for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
        const auto& names = state.queue_buttons[queue_domain(lane)];
        for (std::size_t index = 0; index < names.size(); ++index) {
            const auto found = state.command_buttons.find(names[index]);
            if (found == state.command_buttons.end() || !found->second) continue;
            set_visible_if_changed(*found->second, false);
            // A story flash of a bar queue slot shows on the strip's slot at the same place.
            if (index < slots_[lane].size() && slots_[lane][index].button
                && slots_[lane][index].button->get_modulate() != found->second->get_modulate())
                slots_[lane][index].button->set_modulate(found->second->get_modulate());
        }
    }
}

const std::vector<std::uint8_t>* GalacticQueueStrip::icon_alpha(const Ref<Texture2D>& icon, const int width, const int height) {
    if (icon.is_null()) return nullptr;
    const std::tuple key{static_cast<std::uint64_t>(icon->get_instance_id()), width, height};
    if (const auto kept = icon_alpha_.find(key); kept != icon_alpha_.end()) return &kept->second;
    Ref<Image> image = icon->get_image();
    if (image.is_null()) return nullptr;
    image = image->duplicate();
    if (image->is_compressed()) image->decompress();
    image->resize(width, height, Image::INTERPOLATE_BILINEAR);
    std::vector<std::uint8_t> art(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            art[static_cast<std::size_t>(y * width + x)] = static_cast<std::uint8_t>(std::lround(image->get_pixel(x, y).a * 255.0F));
    return &icon_alpha_.emplace(key, std::move(art)).first->second;
}

void GalacticQueueStrip::draw_shadows(GalacticMode::State& state) {
    // A mod's panel hides whatever lies behind the queue, so there is no shadow on it.
    const auto now = Time::get_singleton()->get_ticks_msec();
    const auto* layer = root_ ? Object::cast_to<Control>(root_->get_parent()) : nullptr;
    if (!layer) return;
    if (shadows_stale_ || now - behind_msec_ >= behind_interval_msec) {
        behind_msec_ = now;
        std::vector<Rect2> found;
        if (art_source_ != "panel") {
            const float ui = static_cast<float>(state.command_bar->placement().scale);
            collect_behind(*state.hud, layer, layer->get_global_position().y + edge_,
                Vector2(behind_max_width, behind_max_height) * ui, found);
            for (auto& rect : found) rect.position -= layer->get_global_position();
        }
        if (found != behind_) {
            behind_ = std::move(found);
            shadows_stale_ = true;
        }
    }
    if (!shadows_stale_) return;
    shadows_stale_ = false;
    constexpr auto pad = static_cast<float>(tray::queue_shadow_pad);
    for (auto& lane : slots_) {
        for (auto& slot : lane) {
            if (!slot.shadow) continue;
            const int width = static_cast<int>(std::lround(slot.box.size.x));
            const int height = static_cast<int>(std::lround(slot.box.size.y));
            const Vector2 origin = (slot.box.position - Vector2(pad, pad - 1.0F)).round();
            const Rect2 reach(origin, Vector2(static_cast<float>(width) + 2.0F * pad, static_cast<float>(height) + 2.0F * pad));
            std::vector<tray::Box> boxes;
            if (slot.shown)
                for (const auto& rect : behind_)
                    if (rect.intersects(reach))
                        boxes.push_back({rect.position.x - origin.x, rect.position.y - origin.y, rect.size.x, rect.size.y});
            set_visible_if_changed(*slot.more_shadow, slot.shown && slot.hidden && !boxes.empty());
            if (!slot.shown || slot.hidden || boxes.empty() || width <= 0 || height <= 0) {
                slot.shadow->hide();
                slot.shadow_key.clear();
                continue;
            }
            // The key: the art and where something lies behind it.
            std::vector<std::uint8_t> key(sizeof(std::int64_t) + boxes.size() * sizeof(tray::Box));
            const Ref<Texture2D> icon = state.command_texture(slot.front.icon);
            const auto id = static_cast<std::int64_t>(icon.is_valid() ? icon->get_instance_id() : 0)
                ^ (static_cast<std::int64_t>(width) << 48);
            std::memcpy(key.data(), &id, sizeof(id));
            std::memcpy(key.data() + sizeof(id), boxes.data(), boxes.size() * sizeof(tray::Box));
            slot.shadow->set_position(origin);
            slot.shadow->show();
            if (key == slot.shadow_key) continue;
            slot.shadow_key = std::move(key);
            const std::vector<std::uint8_t>* art = icon_alpha(icon, width, height);
            if (!art) { slot.shadow->hide(); continue; }
            const auto alpha = tray::queue_shadow(*art, width, height, boxes);
            const int out_width = width + 2 * tray::queue_shadow_pad, out_height = height + 2 * tray::queue_shadow_pad;
            PackedByteArray pixels;
            pixels.resize(static_cast<int64_t>(alpha.size()) * 4);
            pixels.fill(0);
            for (std::size_t index = 0; index < alpha.size(); ++index) pixels[static_cast<int64_t>(index) * 4 + 3] = alpha[index];
            slot.shadow->set_texture(ImageTexture::create_from_image(
                Image::create_from_data(out_width, out_height, false, Image::FORMAT_RGBA8, pixels)));
            slot.shadow->set_size(Vector2(static_cast<float>(out_width), static_cast<float>(out_height)));
        }
    }
}

void GalacticQueueStrip::cancel(GalacticMode::State& state, const std::size_t lane, const std::size_t index) {
    const auto& slot = slots_[lane][index];
    if (!active_ || !slot.shown || !state.game || !state.galaxy) return;
    // GBT-22: the target comes from the newest publication, never from what the strip last drew. GBT-21: "+N" takes the
    // last entry of the queue as it is now, while "+N" still exists.
    const auto* queue = published_queue(state, lane);
    if (!queue) return;
    const auto keys = keys_of(*queue);
    const auto target = slot.hidden ? tray::queue_overflow_cancel_target(keys, state.galaxy->local.player)
                                    : tray::queue_cancel_target(keys, slot.build_ids, state.galaxy->local.player);
    if (!target) return;
    const auto& entry = (*queue)[*target];
    state.submit_queue_cancel(lane == 0 ? sim::galactic::ProductionDomain::space : sim::galactic::ProductionDomain::ground,
        static_cast<std::uint32_t>(*target), entry.type, entry.build_id);
    ++cancels_;
}

const viewer::galactic::QueueComponent* GalacticQueueStrip::row_under(GalacticMode::State& state, const Control* control) {
    if (!control || !active_) return nullptr;
    for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
        for (const auto& slot : slots_[lane]) {
            if (slot.button != control || !slot.shown || slot.hidden || !slot.button->is_visible_in_tree()) continue;
            // GBT-22: the hover shows the entry a right-click would remove, so its stored price is the refund. Asked every
            // frame, it is looked up again only when the publication or the slots changed.
            const HoverKey key{state.published_snapshot.get(), state.hud_fact_rebuilds, fills_, slot.button};
            if (hover_key_ && *hover_key_ == key) return hover_found_ ? &hover_row_ : nullptr;
            hover_key_ = key;
            hover_found_ = false;
            const auto* queue = published_queue(state, lane);
            if (!queue) return nullptr;
            const auto& items = shown_queue(state, lane);
            const auto entry = tray::queue_stack_entry(keys_of(*queue), slot.build_ids);
            if (!entry) return nullptr;
            const auto build_id = (*queue)[*entry].build_id;
            for (std::size_t at = 0; at < items.size(); ++at) {
                if (items[at].build_id != build_id) continue;
                hover_row_ = viewer::galactic::queue_component(items[at], at, lane == 0);
                hover_found_ = true;
                return &hover_row_;
            }
            return nullptr;
        }
    }
    return nullptr;
}

std::vector<std::pair<sim::galactic::TypeId, std::size_t>> GalacticQueueStrip::overflow_under(
    GalacticMode::State& state, const Control* control) {
    std::vector<std::pair<sim::galactic::TypeId, std::size_t>> behind;
    if (!control || !active_) return behind;
    for (std::size_t lane = 0; lane < slots_.size(); ++lane) {
        for (const auto& slot : slots_[lane]) {
            if (slot.button != control || !slot.shown || !slot.hidden || !slot.button->is_visible_in_tree()) continue;
            // GBT-21: what stands behind "+N" in the newest publication, the queue a right-click would cancel from.
            const auto* queue = published_queue(state, lane);
            if (!queue) return behind;
            for (const auto& row : tray::queue_overflow_counts(keys_of(*queue)))
                behind.emplace_back(static_cast<sim::galactic::TypeId>(row.type), row.count);
            return behind;
        }
    }
    return behind;
}

Control* GalacticQueueStrip::slot_holding(const std::uint64_t build_id) const {
    if (!active_) return nullptr;
    for (const auto& lane : slots_)
        for (const auto& slot : lane)
            if (slot.shown && std::find(slot.build_ids.begin(), slot.build_ids.end(), build_id) != slot.build_ids.end())
                return slot.button;
    return nullptr;
}

bool GalacticQueueStrip::holds(const Vector2 point) const {
    if (!active_ || !root_ || !root_->is_visible_in_tree()) return false;
    for (const auto* panel : panels_)
        if (panel && panel->is_visible_in_tree() && panel->get_global_rect().has_point(point)) return true;
    for (const auto& lane : slots_) {
        for (const auto& slot : lane) {
            if (!slot.button || !slot.button->is_visible_in_tree()) continue;
            const Rect2& hit = slot.button->hit_rect();
            if (Rect2(slot.button->get_global_position() + hit.position * slot.scale, hit.size * slot.scale).has_point(point))
                return true;
        }
    }
    return false;
}

std::string GalacticQueueStrip::report_json() const {
    std::ostringstream out;
    // The slots of a lane drawn from a flipped light cell, as a list (the 12-10 mirrored cells, #10332).
    const auto mirrored_report = [this](const std::size_t lane) {
        std::string list;
        if (lights_)
            for (std::size_t index = 0; index < lights_->cells[lane].size(); ++index)
                if (lights_->cells[lane][index].mirrored) list += (list.empty() ? "" : ",") + std::to_string(index);
        return list;
    };
    const auto escaped = [](const std::string& text) {
        std::string result;
        for (const char c : text) { if (c == '"' || c == '\\') result += '\\'; result += c; }
        return result;
    };
    out << "{\"active\":" << (active_ ? "true" : "false") << ",\"height\":" << height() << ",\"art\":\"" << art_source_
        << "\",\"rail\":[" << rail_[0] << ',' << rail_[1] << "],\"mirrored\":[[" << mirrored_report(0) << "],[" << mirrored_report(1) << "]],\"cancels\":" << cancels_
        << ",\"art_builds\":" << art_builds_ << ",\"bar_art_reads\":" << bar_art_reads_ << ",\"fills\":" << fills_ << ",\"slots\":[";
    std::size_t written{};
    for (std::size_t lane = 0; active_ && lane < slots_.size(); ++lane) {
        for (std::size_t index = 0; index < slots_[lane].size(); ++index) {
            const auto& slot = slots_[lane][index];
            if (!slot.shown || !slot.button->is_visible_in_tree()) continue;
            const Vector2 origin = Object::cast_to<Control>(root_->get_parent())->get_global_position();
            out << (written++ ? "," : "") << "{\"space\":" << (lane == 0 ? "true" : "false") << ",\"slot\":" << index
                << ",\"count\":" << slot.stacked << ",\"more\":" << slot.hidden << ",\"type\":\"" << escaped(slot.front.type)
                << "\",\"build_ids\":[";
            for (std::size_t id = 0; id < slot.build_ids.size(); ++id) out << (id ? "," : "") << slot.build_ids[id];
            out << "],\"percent\":";
            if (!slot.hidden && slot.front.percent) out << *slot.front.percent; else out << "null";
            out << ",\"shadow\":" << ((slot.shadow->is_visible() || slot.more_shadow->is_visible()) ? "true" : "false")
                << ",\"rect\":[" << origin.x + slot.box.position.x << ',' << origin.y + slot.box.position.y << ','
                << slot.box.size.x << ',' << slot.box.size.y << "]}";
        }
    }
    out << "]}";
    return out.str();
}

} // namespace eawr::presentation::godot_backend
