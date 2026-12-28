#include "tactical_hud_internal.hpp"

#include "legacy/mesh_alpha_scroll.hpp"

namespace eawr::presentation::godot_backend {
using tactical_hud_detail::text;
using tactical_hud_detail::rect2;
using tactical_hud_detail::colour;

namespace {

// #9689: the HUD draws the MeshAlphaScroll program through canvas items, so only its vertex stage is a shader: the
// first UV plus effect time x UVScrollRate.xy, taken from the world adapter's own declarations and statement
// (legacy::mesh_alpha_scroll) so the two draws cannot drift. The alpha blend and the texture sampling are the canvas
// item's own, as for every other alpha shell mesh.
godot::Ref<godot::Shader> scroll_shader() {
    godot::Ref<godot::Shader> shader;
    shader.instantiate();
    std::string code = "shader_type canvas_item;\n";
    code += legacy::mesh_alpha_scroll::scroll_declarations;
    code += "void vertex() {\n";
    code += legacy::mesh_alpha_scroll::scroll_vertex_line;
    code += "}\n";
    shader->set_code(godot::String::utf8(code.c_str()));
    return shader;
}

// HCB-09a: the shell's own items lie below every child node (a node's draw index is its child index, from 0): the meshes in
// their order, then the panel art, then the planet name. The engine sorts siblings by draw index alone and, above 16 of
// them, leaves equal ones in any order, so each item needs an index of its own.
constexpr int planet_draw_index = -1;
constexpr int panel_draw_index = -2;
int mesh_draw_index(const std::size_t mesh, const std::size_t meshes) {
    return panel_draw_index - static_cast<int>(meshes - mesh);
}

} // namespace

EawrTacticalHud::EawrTacticalHud() {
    set_mouse_filter(MOUSE_FILTER_IGNORE);
    set_focus_mode(FOCUS_NONE);
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
}

EawrTacticalHud::~EawrTacticalHud() {
    if (RenderingServer* rendering = RenderingServer::get_singleton()) {
        for (const RID& item : items_) rendering->free_rid(item);
        if (panel_item_.is_valid()) rendering->free_rid(panel_item_);
    }
}

void EawrTacticalHud::setup(Setup setup, TextureButton* options) {
    setup_ = std::move(setup);
    RenderingServer* rendering = RenderingServer::get_singleton();
    for (Mesh& mesh : setup_.meshes) {
        if (mesh.blend == model::ShellBlend::opaque && mesh.texture.is_valid()) {
            // The texture's alpha is a gloss mask, not transparency: keep the colour alone.
            Ref<Image> image = mesh.texture->get_image();
            if (image.is_valid() && !image->is_empty()) {
                image->convert(Image::FORMAT_RGB8);
                mesh.texture = ImageTexture::create_from_image(image);
            }
        }
        const RID item = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(item, get_canvas_item());
        rendering->canvas_item_set_draw_index(item, mesh_draw_index(items_.size(), setup_.meshes.size()));
        // Faceplate UVs repeat (UI-L2); the shell is scaled, so sample linearly.
        rendering->canvas_item_set_default_texture_repeat(item, RenderingServer::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
        rendering->canvas_item_set_default_texture_filter(item, RenderingServer::CANVAS_ITEM_TEXTURE_FILTER_LINEAR);
        if (mesh.blend == model::ShellBlend::additive) {
            if (additive_.is_null()) {
                Ref<CanvasItemMaterial> material;
                material.instantiate();
                material->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
                additive_ = material;
            }
            rendering->canvas_item_set_material(item, additive_->get_rid());
        }
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) {
            const Ref<ShaderMaterial> material = make_scroll_material(mesh.uv_scroll_rate);
            rendering->canvas_item_set_material(item, material->get_rid());
            scroll_materials_.push_back(material);
        }
        items_.push_back(item);
    }
    panel_item_ = rendering->canvas_item_create();
    rendering->canvas_item_set_parent(panel_item_, get_canvas_item());
    rendering->canvas_item_set_draw_index(panel_item_, panel_draw_index);
    planet_.set_draw_index(planet_draw_index);
    rendering->canvas_item_set_default_texture_filter(panel_item_, RenderingServer::CANVAS_ITEM_TEXTURE_FILTER_LINEAR);
    update_processing();
    options_ = options;
    if (options_ != nullptr) add_child(options_);
    for (const Setup::Placed& placed : setup_.time_buttons) add_child(placed.button);
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrTacticalHud::set_layout_hook(LayoutHook hook) {
    layout_hook_ = std::move(hook);
    if (layout_hook_ && laid_out_.x > 0.0F) layout_hook_(placement(), space());
}

void EawrTacticalHud::set_alternate(const std::optional<std::uint32_t> index, const float alpha) {
    if (index == alternate_ && alpha == alternate_alpha_) return;
    alternate_ = index;
    alternate_alpha_ = alpha;
    laid_out_ = Vector2(-1.0F, -1.0F);
    relayout();
}

void EawrTacticalHud::update_processing() {
    set_process(static_cast<bool>(probe_) || static_cast<bool>(movie_warmup_) || !scroll_materials_.empty());
}

// The HUD's own free-running clock: the retail GC HUD scroll keeps moving while the game is paused (retail capture,
// AotCW, #9689), so it is not the galaxy's held animation clock.
void EawrTacticalHud::advance_effect_time(const double delta) {
    if (scroll_materials_.empty()) return;
    effect_time_ = model::advance_shell_effect_time(effect_time_, delta);
    for (const auto& material : scroll_materials_) {
        material->set_shader_parameter("eawr_effect_time", static_cast<float>(effect_time_));
    }
}

godot::Ref<godot::ShaderMaterial> EawrTacticalHud::make_scroll_material(const std::array<float, 2>& rate) {
    if (scroll_shader_.is_null()) scroll_shader_ = scroll_shader();
    Ref<ShaderMaterial> material;
    material.instantiate();
    material->set_shader(scroll_shader_);
    material->set_shader_parameter("eawr_uv_scroll_rate", Vector2(rate[0], rate[1]));
    material->set_shader_parameter("eawr_effect_time", static_cast<float>(effect_time_));
    return material;
}

void EawrTacticalHud::set_probe(std::function<void()> probe) {
    probe_ = std::move(probe);
    update_processing();
}

void EawrTacticalHud::set_movie_warmup(std::function<bool()> warmup) {
    movie_warmup_ = std::move(warmup);
    update_processing();
}

void EawrTacticalHud::_notification(const int what) {
    if (what == NOTIFICATION_RESIZED || what == NOTIFICATION_READY || what == NOTIFICATION_ENTER_TREE) relayout();
    if (what == NOTIFICATION_PROCESS) advance_effect_time(get_process_delta_time());
    if (what == NOTIFICATION_PROCESS && movie_warmup_ && movie_warmup_()) movie_warmup_ = nullptr;
    if (what == NOTIFICATION_PROCESS && probe_ && laid_out_.x > 0.0F) {
        const std::function<void()> probe = std::move(probe_);
        probe_ = nullptr;
        probe();
    }
    if (what == NOTIFICATION_PROCESS) update_processing();
}

void EawrTacticalHud::_draw() {}

model::ReferenceSpace EawrTacticalHud::space() const {
    const Vector2 size = get_size();
    return model::reference_space(
        {static_cast<std::uint32_t>(std::max(0.0F, size.x)), static_cast<std::uint32_t>(std::max(0.0F, size.y))},
        setup_.rules);
}

model::ShellPlacement EawrTacticalHud::placement() const { return setup_.view.placement(space()); }

bool EawrTacticalHud::hit(const double x, const double y) const {
    if (!art_holes_.empty()) {
        const model::ShellPlacement shell = placement();
        if (shell.scale > 0.0) {
            const auto sx = static_cast<float>((x - shell.left) / shell.scale);
            const auto sy = static_cast<float>((shell.bottom - y) / shell.scale);
            for (const auto& hole : art_holes_)
                if (hole.contains(sx, sy)) return false;
        }
    }
    return authored_hit(x, y);
}

bool EawrTacticalHud::authored_hit(const double x, const double y) const {
    return setup_.view.hit_test_screen({x, y}, space());
}

bool EawrTacticalHud::authored_art_solid(const double x, const double y) const {
    const model::ShellPlacement shell = placement();
    return shell.scale > 0.0 && setup_.view.art_solid({(x - shell.left) / shell.scale, (shell.bottom - y) / shell.scale});
}

void EawrTacticalHud::set_art_holes(std::vector<model::ShellRect> holes) {
    if (holes == art_holes_) return;
    art_holes_ = std::move(holes);
    if (laid_out_.x <= 0.0F || items_.size() != setup_.meshes.size()) return;
    const model::ShellPlacement shell = placement();
    for (std::size_t index = 0; index < setup_.meshes.size(); ++index) draw_mesh(index, shell);
}

void EawrTacticalHud::draw_mesh(const std::size_t index, const model::ShellPlacement& shell) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const Mesh& mesh = setup_.meshes[index];
    const RID item = items_[index];
    rendering->canvas_item_clear(item);
    if (mesh.texture.is_null()) return;
    if (mesh.alternate && mesh.alternate != alternate_) return;
    const float tint = mesh.alternate ? alternate_alpha_ : 1.0F;
    PackedVector2Array points;
    PackedVector2Array uvs;
    PackedColorArray colours;
    PackedInt32Array indices;
    std::vector<data::ui::ShellTriangle> cut;
    if (!art_holes_.empty()) cut = model::outside_rects(mesh.triangles, art_holes_);
    for (const data::ui::ShellTriangle& triangle : art_holes_.empty() ? mesh.triangles : cut) {
        for (const data::ui::ShellVertex& vertex : triangle.vertices) {
            const model::ReferencePoint point = model::shell_point_to_screen(vertex.position.x, vertex.position.y, shell);
            indices.push_back(static_cast<int32_t>(points.size()));
            points.push_back(Vector2(static_cast<float>(point.x), static_cast<float>(point.y)));
            uvs.push_back(Vector2(vertex.uv.x, vertex.uv.y));
            colours.push_back(Color(1, 1, 1, tint));
        }
    }
    if (indices.is_empty()) return;
    rendering->canvas_item_add_triangle_array(item, indices, points, colours, uvs, PackedInt32Array(),
                                              PackedFloat32Array(), mesh.texture->get_rid());
}

void EawrTacticalHud::set_mesh_triangles(const std::size_t index, std::vector<data::ui::ShellTriangle> triangles) {
    if (index >= setup_.meshes.size()) return;
    setup_.meshes[index].triangles = std::move(triangles);
    // Before the first layout the next relayout() draws it; afterwards only this mesh's canvas item is rebuilt.
    if (laid_out_.x > 0.0F && items_.size() == setup_.meshes.size()) draw_mesh(index, setup_.view.placement(space()));
}

void EawrTacticalHud::relayout() {
    const Vector2 size = get_size();
    // Nothing to lay out before setup() has made the canvas items.
    if (size.x <= 0.0F || size.y <= 0.0F || size == laid_out_ || !panel_item_.is_valid()
        || items_.size() != setup_.meshes.size()) {
        return;
    }
    laid_out_ = size;
    const model::ReferenceSpace reference = space();
    const model::ShellPlacement shell = setup_.view.placement(reference);
    RenderingServer* rendering = RenderingServer::get_singleton();
    for (std::size_t index = 0; index < setup_.meshes.size(); ++index) draw_mesh(index, shell);
    rendering->canvas_item_clear(panel_item_);
    for (const Setup::Art& art : setup_.panel) {
        if (art.texture.is_null()) continue;
        rendering->canvas_item_add_texture_rect(panel_item_, rect2(model::shell_to_screen(art.quad, shell)),
                                                art.texture->get_rid());
    }
    if (options_ != nullptr && setup_.options_quad) {
        const Rect2 rect = rect2(model::shell_to_screen(*setup_.options_quad, shell));
        options_->set_position(rect.position);
        options_->set_size(rect.size);
        if (auto* button = Object::cast_to<EawrHudButton>(options_); button != nullptr && setup_.options_hit) {
            const Rect2 hit = rect2(model::shell_to_screen(*setup_.options_hit, shell));
            button->set_hit_rect(Rect2(hit.position - rect.position, hit.size));
        }
    }
    for (const Setup::Placed& placed : setup_.time_buttons) {
        const Rect2 rect = rect2(model::shell_to_screen(placed.quad, shell));
        placed.button->set_position(rect.position);
        placed.button->set_size(rect.size);
        if (auto* button = Object::cast_to<EawrHudButton>(placed.button); button != nullptr) {
            button->set_order_shift_pixels(static_cast<float>(shell.scale));
            const Rect2 hit = rect2(model::shell_to_screen(placed.hit, shell));
            button->set_hit_rect(Rect2(hit.position - rect.position, hit.size));
        }
    }
    if (setup_.planet) {
        planet_rect_ = rect2(model::shell_to_screen(setup_.planet->rect, shell));
        const model::FontPixels pixels = model::font_pixels({setup_.planet->point_size, false, 1.0},
                                                            model::font_screen_height(reference));
        planet_pixels_ = pixels.glyph_height;
        KitTextStyle style;
        style.font = setup_.planet_font;
        style.size = pixels.glyph_height;
        style.top = style.bottom = colour(setup_.planet->colour);
        style.emboss = setup_.planet->emboss;
        style.outline = setup_.planet->outline;
        if (setup_.planet_cell) {
            const model::TextCell cell = setup_.planet_cell(pixels.glyph_height);
            style.cell_ascent = cell.ascent;
            style.cell_descent = cell.descent;
        }
        planet_.draw(*this, style, setup_.planet_text, planet_rect_, HORIZONTAL_ALIGNMENT_CENTER, true, false,
                     static_cast<float>(shell.scale), 1.0F);
    }
    if (layout_hook_) layout_hook_(shell, reference);
}


} // namespace eawr::presentation::godot_backend
