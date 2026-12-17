#include "pending_battle_hud.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "ui/theme_builder.hpp"
#include "ui/hud_icon_text.hpp"
#include "ui/kit.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "battle_dialog_model.hpp"
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/texture_button.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <utility>
#include <vector>
#include <cctype>
#include <cmath>
#include <limits>

using namespace godot;
namespace eawr::presentation::godot_backend {
BuiltPendingBattleHud build_pending_battle_hud(const vfs::Vfs& filesystem,
    const data::ui::CommandBarCatalog& catalog, FontProvider& fonts, presentation::ui::HudFaction faction,
    Vector2 size, bool single, bool passive, bool join, const std::function<Ref<Texture2D>(std::string_view)>& texture,
    const std::function<Ref<Texture2D>(std::string_view)>& shell_texture,
    const std::function<std::string(std::string_view)>& text,
    const std::function<void(const std::string&)>& sound) {
    BuiltPendingBattleHud built;
    const auto pending_colour = presentation::ui::battle_message_looks(filesystem).pending;
    built.shell = single ? "story_pending_battle_shell" : "pending_battle_shell";
    const auto* shell = catalog.find(built.shell); if (!shell) return built;
    const auto model_path = "data/art/models/" + std::string(shell->text(data::ui::Field::model_name));
    auto model = assets::load_model(filesystem, model_path);
    if (!model) return built;
    // GHUD-S75: the alert plays the first authored shell animation and holds
    // its shown pose. Bind-pose bones park the controls above the viewport.
    // Reuse the same model-derived idle binding as the shared pause shell.
    built.animation = model_path.substr(0, model_path.find_last_of('.')) + "_idle_00.ala";
    std::optional<assets::Animation> animation;
    auto loaded_animation = assets::load_animation(filesystem, built.animation);
    if (loaded_animation) animation = std::move(loaded_animation).value();
    auto player = presentation::animation::Player::create(model.value(), animation ? &*animation : nullptr);
    if (!player) return built;
    auto pose = player.value().sample_position(player.value().playable_frames(), 1); if (!pose) return built;
    built.animated_pose = animation.has_value();
    std::vector<data::ui::ShellTransform> transforms;
    transforms.reserve(pose.value().bones.size());
    for (const auto& bone : pose.value().bones) transforms.push_back(bone.model_asset);
    auto anchors = data::ui::shell_anchors(model.value(), transforms).shell;
    // Text-only bones are authored attachment points too.
    for (std::size_t index = 0; index < model.value().bones.size(); ++index) {
        const auto& name = model.value().bones[index].name;
        if (anchors.find(name) || !catalog.find(name)) continue;
        const auto& transform = pose.value().bones[index].model_asset;
        data::ui::ShellAnchor anchor; anchor.name = name; anchor.alt = data::ui::split_alt(name);
        anchor.rect = {transform[12], transform[13], 0, 0};
        anchor.origin = assets::Vec2f{transform[12], transform[13]}; anchors.add(std::move(anchor));
    }
    EawrTacticalHud::Setup setup;
    setup.view = presentation::ui::hud_view_model(anchors, catalog, presentation::ui::alt_variant(faction),
        presentation::ui::vfs_shell_masks(filesystem), presentation::ui::ShellOrigin::centre);
    auto shell_look = presentation::ui::hud_shell(anchors, catalog, faction);
    const auto space = presentation::ui::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
    setup.view.shell_placement.manual_translation = {0.0, space.height / 2.0};
    const auto placement = presentation::ui::place_command_bar(space, 0, setup.view.shell_placement);
    const auto variants = anchors.for_variant(presentation::ui::alt_variant(faction));
    // The extra buttons under the shell's two, copies of an authored button moved there: the pending prompt's Retreat, or a
    // join prompt's "Stay out" and "Watch battle" (#10375).
    std::vector<std::pair<std::string, data::ui::ShellAnchor>> extras;
    // #10375: whether the moved copy has its source button's shell art, so it draws like the join buttons.
    bool stay_out_art = false;
    // Else the baked art of a join button, cut out of the backdrop and drawn under the copy.
    std::optional<presentation::ui::HudShellMesh> stay_out_frame;
    if (!passive) {
        const data::ui::ShellAnchor* left = nullptr; const data::ui::ShellAnchor* right = nullptr;
        const data::ui::ShellAnchor* back = nullptr;
        for (const auto* anchor : variants) {
            if (anchor->name == "choice_button_left" || (single && anchor->name == "attack_button_single")) left = anchor;
            if (anchor->name == "choice_button_right") right = anchor;
        }
        const auto usable = [&](const data::ui::ShellAnchor* anchor) {
            if (!anchor || anchor->rect.width <= 0 || anchor->rect.height <= 0) return false;
            const auto* entry = catalog.find(anchor->name);
            // Some shells bake the normal button art into the backdrop and
            // leave an invisible attachment mesh for the component's states.
            return entry && presentation::ui::hud_readout_style(catalog, anchor->name, *anchor).has_value();
        };
        const auto* source = usable(left) ? left : usable(right) ? right : nullptr;
        bool named_back = false;
        for (const auto* anchor : variants) {
            if (!source || anchor == left || anchor == right || !anchor->visible || anchor->triangles.empty()) continue;
            const auto contains = [&](const data::ui::ShellAnchor* button) {
                if (!button) return true;
                const auto x = button->rect.x + button->rect.width / 2;
                const auto y = button->rect.y + button->rect.height / 2;
                return x >= anchor->rect.x && x <= anchor->rect.right() && y >= anchor->rect.y && y <= anchor->rect.top();
            };
            if (!contains(left) || !contains(right)) continue;
            auto name = anchor->name;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const bool named = name.find("back") != std::string::npos;
            if (!back || (named && !named_back) || (named == named_back &&
                anchor->rect.width * anchor->rect.height > back->rect.width * back->rect.height)) {
                back = anchor; named_back = named;
            }
        }
        // A shell's backdrop can consist of several separate decorative meshes.
        // Use the bounds of the meshes the shell actually draws in that case.
        std::optional<data::ui::ReferenceRect> background_rect;
        if (back) background_rect = back->rect;
        else for (const auto* anchor : variants) {
            if (!anchor->visible || anchor->rect.width <= 0 || anchor->rect.height <= 0) continue;
            if (std::none_of(shell_look.meshes.begin(), shell_look.meshes.end(),
                    [&](const auto& mesh) { return mesh.name == anchor->name; })) continue;
            if (!background_rect) { background_rect = anchor->rect; continue; }
            const auto x = std::min(background_rect->x, anchor->rect.x);
            const auto y = std::min(background_rect->y, anchor->rect.y);
            const auto right = std::max(background_rect->right(), anchor->rect.right());
            const auto top = std::max(background_rect->top(), anchor->rect.top());
            *background_rect = {x, y, right - x, top - y};
        }
        if (source && background_rect && placement.scale > 0 && catalog.find(source->name)) {
            const auto first = presentation::ui::shell_to_screen((left ? left : source)->rect, placement);
            const auto second = presentation::ui::shell_to_screen((right ? right : source)->rect, placement);
            const auto background = presentation::ui::shell_to_screen(*background_rect, placement);
            double gap = std::numeric_limits<double>::infinity();
            const auto is_button = [&](const data::ui::ShellAnchor* anchor) {
                const auto* entry = catalog.find(anchor->name);
                return entry && (entry->type == data::ui::ComponentType::button || entry->type == data::ui::ComponentType::text_button);
            };
            for (const auto* upper : variants) for (const auto* lower : variants) {
                if (upper == lower || upper == back || lower == back || upper->rect.width <= 0 || upper->rect.height <= 0 ||
                    lower->rect.width <= 0 || lower->rect.height <= 0 || !is_button(upper) || !is_button(lower)) continue;
                const auto a = presentation::ui::shell_to_screen(upper->rect, placement);
                const auto b = presentation::ui::shell_to_screen(lower->rect, placement);
                const auto separation = b.y - (a.y + a.height);
                if (separation > 0 && a.x < b.x + b.width && b.x < a.x + a.width) gap = std::min(gap, separation);
            }
            if (!std::isfinite(gap)) gap = 0;
            const auto source_rect = presentation::ui::shell_to_screen(source->rect, placement);
            const auto place = [&](std::string id, const presentation::ui::PixelRect& rect) {
                const auto dx = static_cast<float>((rect.x - source_rect.x) / placement.scale);
                const auto dy = static_cast<float>((source_rect.y - rect.y) / placement.scale);
                auto copy = *source;
                copy.rect.x += dx; copy.rect.y += dy;
                for (auto& triangle : copy.triangles) for (auto& vertex : triangle.vertices) {
                    vertex.position.x += dx; vertex.position.y += dy;
                }
                if (copy.origin) { copy.origin->x += dx; copy.origin->y += dy; }
                extras.emplace_back(std::move(id), std::move(copy));
            };
            if (join) {
                // The lowest thing the shell draws: its own meshes, the two buttons and the centre graphs.
                double bottom = std::max(first.y + first.height, second.y + second.height);
                for (const auto* anchor : variants) {
                    const bool drawn = anchor->name == "graph_left" || anchor->name == "graph_right"
                        || std::any_of(shell_look.meshes.begin(), shell_look.meshes.end(),
                            [&](const auto& mesh) { return mesh.name == anchor->name; });
                    if (!drawn) continue;
                    const auto rect = presentation::ui::shell_to_screen(anchor->rect, placement);
                    bottom = std::max(bottom, rect.y + rect.height);
                }
                place("stay_out", viewer::galactic::stay_out_button_rect(first, second, source_rect, bottom, gap));
                stay_out_art = source->visible && presentation::ui::shell_blend(source->shader).has_value()
                    && !source->base_texture.empty() && !source->triangles.empty();
                if (const auto blend = back ? presentation::ui::shell_blend(back->shader) : std::nullopt;
                    !stay_out_art && blend && !back->base_texture.empty()) {
                    const auto& moved = extras.back().second.rect;
                    auto art = viewer::galactic::button_frame_art(back->triangles, back->rect, source->rect,
                        moved.x - source->rect.x, moved.y - source->rect.y);
                    if (!art.empty()) {
                        stay_out_frame = presentation::ui::HudShellMesh{"stay_out", *blend, back->base_texture, back->z_min,
                            std::move(art), {}, presentation::ui::shell_uv_scroll(*back)};
                    }
                }
            } else place("pending_retreat",
                viewer::galactic::spectate_button_rect(first, second, source_rect, background, gap));
        }
        if (extras.empty()) {
            const auto describe = [&](const data::ui::ShellAnchor* anchor) {
                if (!anchor) return String("missing");
                const auto* entry = catalog.find(anchor->name);
                return String("visible=") + String::num_int64(anchor->visible) + " triangles="
                    + String::num_int64(static_cast<int64_t>(anchor->triangles.size())) + " texture="
                    + String::utf8(anchor->base_texture.c_str()) + " blend="
                    + String::num_int64(presentation::ui::shell_blend(anchor->shader).has_value())
                    + " component=" + String::num_int64(entry != nullptr)
                    + " normal=" + String::num_int64(entry ? static_cast<int64_t>(entry->list(data::ui::Field::icon_texture_name).size()) : 0)
                    + " blank=" + String::num_int64(entry ? static_cast<int64_t>(entry->list(data::ui::Field::blank_texture_name).size()) : 0);
            };
            UtilityFunctions::push_warning("Spectate unavailable: left ", describe(left), " right ", describe(right),
                " backdrop=", background_rect.has_value(), " shell meshes=", static_cast<int64_t>(shell_look.meshes.size()),
                " scale=", placement.scale);
        }
    }
    // The tactical helper excludes bound meshes because its separate button
    // builder supplies normal art. These pending buttons use their authored mesh.
    for (const auto* anchor : anchors.for_variant(presentation::ui::alt_variant(faction))) {
        if (passive) break; // #8353: a view-only prompt draws no button art
        if (anchor->name != "choice_button_left" && anchor->name != "choice_button_right"
            && anchor->name != "attack_button_single") continue;
        const auto blend = presentation::ui::shell_blend(anchor->shader);
        if (!anchor->visible || !blend || anchor->base_texture.empty() || anchor->triangles.empty()) continue;
        shell_look.meshes.push_back({anchor->name, *blend, anchor->base_texture, anchor->z_min, anchor->triangles, {}, presentation::ui::shell_uv_scroll(*anchor)});
    }
    if (stay_out_art) for (const auto& [id, anchor] : extras)
        shell_look.meshes.push_back({id, *presentation::ui::shell_blend(anchor.shader), anchor.base_texture, anchor.z_min,
            anchor.triangles, {}, presentation::ui::shell_uv_scroll(anchor)});
    if (stay_out_frame) { shell_look.meshes.push_back(std::move(*stay_out_frame)); stay_out_art = true; }
    std::stable_sort(shell_look.meshes.begin(), shell_look.meshes.end(), [](const auto& left, const auto& right) { return left.z < right.z; });
    for (const auto& mesh : shell_look.meshes) {
        // The caller shares shell resolution, placeholder and unresolved-texture notes.
        setup.meshes.push_back({mesh.blend, shell_texture(mesh.texture), mesh.triangles, {}, mesh.uv_scroll_rate});
    }
    // GHUD-S75: the alert caller supplies half the UI camera height, moving
    // the authored centre origin to the top of the viewport. Manual_Offset
    // alone does not supply this translation; the shell's axis flags still apply.
    auto* frame = memnew(Control); built.frame = frame;
    frame->set_name(String::utf8(built.shell.c_str())); frame->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    frame->set_size(size);
    auto* panel = memnew(EawrTacticalHud); built.surface = panel; frame->add_child(panel); panel->setup(std::move(setup), nullptr);
    panel->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    const auto add = [&](std::string id, const data::ui::ShellAnchor& anchor, Control* control, const char* kind) {
        frame->add_child(control);
        const auto rect = presentation::ui::shell_to_screen(anchor.rect, placement);
        control->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
        control->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
        if (auto* button = Object::cast_to<EawrHudButton>(control)) button->set_hit_rect({{}, control->get_size()});
        control->set_name(String::utf8(anchor.name.c_str()));
        built.gadgets.push_back({std::move(id), anchor.name, "", kind, "", "", control, rect});
    };
    auto components = variants;
    for (const auto& [id, anchor] : extras) components.push_back(&anchor);
    for (const auto* anchor : components) {
        const auto* component = catalog.find(anchor->name); if (!component) continue;
        const auto added = std::find_if(extras.begin(), extras.end(), [&](const auto& row) { return &row.second == anchor; });
        const bool extra = added != extras.end();
        const bool begin = anchor->name == "choice_button_left" || anchor->name == "attack_button_single";
        const bool resolve = anchor->name == "choice_button_right";
        const bool title = anchor->name == "text_attack_choice" || anchor->name == "text_attack_single";
        if (!begin && !resolve && !title) continue;
        if (passive && !title) continue; // #8353: no choice buttons and no captions for them
        const std::string id = extra ? added->first : begin ? "fight" : resolve ? "auto" : "pending_title";
        const char* extra_key = !extra ? "" : id == "stay_out" ? "TEXT_EAWR_STAY_OUT" : "TEXT_EAWR_PENDING_RETREAT";
        if (begin || resolve) {
            auto* button = memnew(EawrHudButton);
            const bool kit_face = extra && !(id == "stay_out" && stay_out_art);
            if (kit_face) {
                // Match the tactical Gift control: the input owner carries a
                // stateful push-button face from the active mod's kit.
                button->set_kit_face(memnew(EawrUiButton));
                button->set_kit_text(String::utf8(text(extra_key).c_str()));
            }
            // The accepted-choice callback owns click feedback; hover still
            // uses this component's authored event.
            button->set_sounds({}, std::string(component->text(data::ui::Field::mouse_over_sfx)), sound);
            button->set_action([] {});
            button->set_focus_mode(Control::FOCUS_NONE); button->set_mouse_filter(Control::MOUSE_FILTER_STOP);
            const auto hover = component->list(data::ui::Field::mouse_over_texture_name);
            if (!kit_face && !hover.empty()) {
                const auto source = texture(hover.front());
                if (source.is_valid()) {
                    if (component->flag(data::ui::Field::swap_texture)) {
                        button->set_texture_hover(source);
                    } else {
                        // HCB-76 / GCF-01: add rollover RGB over the shell,
                        // independently of alpha, without modifying shared art.
                        auto image = source->get_image();
                        if (image.is_valid()) {
                            image->convert(Image::FORMAT_RGB8);
                            button->set_texture_hover(ImageTexture::create_from_image(image));
                            Ref<CanvasItemMaterial> additive;
                            additive.instantiate();
                            additive->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
                            button->set_material(additive);
                        }
                    }
                }
            }
            button->set_meta("battle_caption", String::utf8(text(extra ? extra_key : begin ? "TEXT_BUTTON_BEGIN" : "TEXT_BUTTON_RESOLVE_BATTLE").c_str()));
            add(id, *anchor, button, "button");
            if (extra) button->set_name(id.c_str());
            if (kit_face) continue; // the kit face owns the Push_Button caption
        }
        auto* label = memnew(EawrHudText);
        auto look = presentation::ui::hud_readout_style(catalog, anchor->name, *anchor);
        if (!look) { memdelete(label); continue; }
        // GHUD-S75: the alert writer overrides the component's text tint
        // with the shared GameConstants pending-message colour.
        if (title) look->text.colour = pending_colour;
        const auto face = fonts.resolve({look->text.face, look->text.point_size}, "english");
        const auto pixels = std::max(1, presentation::ui::font_pixel_height(face.point_size, static_cast<std::uint32_t>(size.y)));
        label->set_style(*look, fonts.command_font(face, pixels), [&fonts, face](std::int32_t height) {
            return presentation::ui::gdi_text_cell(fonts.cache(), face, height);
        }, pixels, static_cast<float>(placement.scale), 1.0F / static_cast<float>(placement.scale));
        const auto alignment = look->left_justified ? HORIZONTAL_ALIGNMENT_LEFT
            : look->right_justified ? HORIZONTAL_ALIGNMENT_RIGHT : HORIZONTAL_ALIGNMENT_CENTER;
        label->set_horizontal_alignment(alignment);
        add(title ? id : id + "_caption", *anchor, label, "label");
        // GHUD-S75 / GHUD-S63: text is centred vertically on the bone plus
        // Text_Offset; justification controls which horizontal edge sits there.
        const auto point = presentation::ui::shell_point_to_screen(look->origin.x + look->text_offset.x,
            look->origin.y + look->text_offset.y, placement);
        label->set_meta("battle_text_anchor", Vector2(static_cast<float>(point.x), static_cast<float>(point.y)));
        if (!title) {
            const String caption = String::utf8(text(extra ? extra_key : begin ? "TEXT_BUTTON_BEGIN" : "TEXT_BUTTON_RESOLVE_BATTLE").c_str());
            label->set_text(caption); label->set_meta("battle_caption", caption);
            const float width = label->get_minimum_size().x;
            const float shift = alignment == HORIZONTAL_ALIGNMENT_LEFT ? 0.0F
                : alignment == HORIZONTAL_ALIGNMENT_RIGHT ? width : width * 0.5F;
            label->set_size(Vector2(width, label->get_size().y));
            label->set_position(Vector2(static_cast<float>(point.x) - shift,
                static_cast<float>(point.y) - label->get_size().y * 0.5F));
        }
    }
    // WGUI-176: the centre graphs between the choice buttons (left = the local side, right = its opponent). Each is
    // a stack texture picked by unit count with the side's best ship on it; the dialog fills them from its view.
    for (const char* graph : {"graph_left", "graph_right"}) {
        const auto* anchor = anchors.find(graph);
        const auto* component = catalog.find(graph);
        if (!anchor || !component) continue;
        auto* box = memnew(Control);
        box->set_name(graph); box->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        frame->add_child(box);
        const auto rect = presentation::ui::shell_to_screen(anchor->rect, placement);
        box->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
        box->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
        for (const char* part : {"stack", "ship"}) {
            auto* image = memnew(TextureRect);
            image->set_name(part); image->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            image->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            image->set_stretch_mode(TextureRect::STRETCH_SCALE);
            box->add_child(image);
        }
        PackedStringArray stacks;
        for (const auto& name : component->list(data::ui::Field::blank_texture_name)) stacks.push_back(String::utf8(name.c_str()));
        box->set_meta("graph_stacks", stacks);
        box->set_meta("graph_icon_scale", component->vec2(data::ui::Field::size).value_or(data::ui::Vec2{1.0F, 0.0F}).x);
        box->set_meta("graph_layer", component->vec2(data::ui::Field::offset).value_or(data::ui::Vec2{}).x);
        box->set_meta("graph_scale", static_cast<float>(placement.scale));
        box->hide();
        built.gadgets.push_back({graph, graph, "", "graph", "", "", box, rect});
    }
    return built;
}
}
