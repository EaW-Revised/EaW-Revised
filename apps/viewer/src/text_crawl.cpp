#include "text_crawl.hpp"

#include "gpu_debug_labels.hpp"
#include "ui/font_provider.hpp"

#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/ui/movie.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/presentation/ui/text_crawl.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"
#include "family_textures.hpp"
#include "shown_pictures.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/font_variation.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/text_server_manager.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/world2d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;
namespace {

constexpr std::uint32_t frame_subdivisions = 65536;

// The letters of one crawl font at its size, as coverage pictures (TCR-07).
class Letters final : public model::CharacterWidths {
public:
    Letters(FontProvider& fonts, const data::ui::TextCrawlText& style, const std::string& language) {
        const auto resolved = fonts.resolve({style.font, style.size}, language);
        const Ref<Font> base = fonts.font(resolved, true); // always bold
        // The authored size is the height of the line cell. A stretched font is asked for once more with the new height and
        // the average letter width of the first.
        const auto authored = std::clamp(style.size, 1, largest_cell);
        const bool stretched = std::abs(style.stretch - 1.0F) > 0.0001F;
        const double tall = std::floor(static_cast<double>(authored) * static_cast<double>(style.stretch) + 0.5);
        const auto height = static_cast<std::int32_t>(std::clamp(tall, 1.0, static_cast<double>(largest_cell)));
        auto size = fonts.device_size(resolved, authored);
        if (size && stretched) size = fonts.device_size(resolved, height, std::max(1, size->average));
        if (!size) { // a face without a readable file: the engine's own measures
            const double full = base->get_ascent(measured) + base->get_descent(measured);
            const auto em = [&](const std::int32_t cell) { return full > 0 ? cell * static_cast<double>(measured) / full : static_cast<double>(cell); };
            const auto top = static_cast<std::int32_t>(std::lround(base->get_ascent(measured) * em(height) / measured));
            size = model::DeviceSize{std::max(1, static_cast<std::int32_t>(std::lround(em(height)))), em(authored), {top, height - top}, 0};
        }
        cell_ = size->cell.ascent + size->cell.descent;
        ascent_ = size->cell.ascent;
        across_ = size->across;
        pixels_ = std::clamp(static_cast<int>(std::lround(across_)), 1, largest_cell);
        const auto stretch = static_cast<float>(size->pixels) / static_cast<float>(pixels_);
        face_.instantiate();
        face_->set_base_font(base);
        if (size->pixels != pixels_) face_->set_variation_transform(Transform2D(1, 0, 0, stretch, 0, 0));
        faces_ = face_->get_rids();
    }

    [[nodiscard]] std::int32_t cell() const noexcept { return cell_; }
    [[nodiscard]] std::int32_t width(const char16_t character) override { return letter(character).advance; }

    // Writes the coverage of `line` into an RGBA picture, all four channels alike, its line cell's top left corner at (x, y).
    void draw(assets::MipLevel& out, const model::TextCrawlLine& line, const std::int32_t padding, std::int32_t x, const std::int32_t y) {
        for (const char16_t character : line.text) {
            const Letter& glyph = letter(character);
            for (std::int32_t row = 0; row < glyph.height; ++row) {
                const std::int32_t to_y = y + ascent_ + glyph.top + row;
                if (to_y < y || to_y < 0 || to_y >= static_cast<std::int32_t>(out.height)) continue;
                for (std::int32_t column = 0; column < glyph.width; ++column) {
                    const std::int32_t to_x = x + glyph.left + column;
                    if (to_x < 0 || to_x >= static_cast<std::int32_t>(out.width)) continue;
                    auto* pixel = out.bytes.data() + static_cast<std::size_t>(to_y) * out.row_pitch + static_cast<std::size_t>(to_x) * 4;
                    const auto coverage = std::max(pixel[0], glyph.coverage[static_cast<std::size_t>(row * glyph.width + column)]);
                    std::fill_n(pixel, 4, coverage);
                }
            }
            x += glyph.advance + padding + (character == u' ' ? line.space : 0);
        }
    }

private:
    static constexpr std::int32_t largest_cell = 1024;
    static constexpr int measured = 256; // the size the letters' unrounded widths are read at
    struct Letter final {
        std::int32_t advance{}, left{}, top{}, width{}, height{}; // top: from the baseline, down
        std::vector<std::byte> coverage;
    };

    const Letter& letter(const char16_t character) {
        const auto [entry, fresh] = letters_.try_emplace(character);
        if (fresh) read(character, entry->second);
        return entry->second;
    }

    void read(const char16_t character, Letter& out) const {
        auto* server = TextServerManager::get_singleton()->get_primary_interface().ptr();
        // The first face that has the character, else the first face's own picture for a missing one.
        RID face;
        for (int64_t index = 0; index < faces_.size(); ++index) {
            const RID candidate = faces_[index];
            if (index == 0 || server->font_has_char(candidate, character)) {
                face = candidate;
                if (server->font_has_char(candidate, character)) break;
            }
        }
        if (!face.is_valid()) return;
        const auto glyph = server->font_get_glyph_index(face, pixels_, character, 0);
        const Vector2i size(pixels_, 0);
        out.advance = static_cast<std::int32_t>(std::lround(server->font_get_glyph_advance(face, measured, glyph).x * across_ / measured));
        server->font_render_glyph(face, size, glyph);
        const auto page = server->font_get_glyph_texture_idx(face, size, glyph);
        const Rect2 box = server->font_get_glyph_uv_rect(face, size, glyph);
        if (page < 0 || !box.has_area()) return; // a blank
        const Ref<Image> image = server->font_get_texture_image(face, size, page);
        if (image.is_null()) return;
        const Vector2 offset = server->font_get_glyph_offset(face, size, glyph);
        out.left = static_cast<std::int32_t>(std::lround(offset.x));
        out.top = static_cast<std::int32_t>(std::lround(offset.y));
        const Rect2i source(Vector2i(box.position.round()), Vector2i(box.size.round()));
        out.width = source.size.x;
        out.height = source.size.y;
        out.coverage.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
        for (std::int32_t row = 0; row < out.height; ++row)
            for (std::int32_t column = 0; column < out.width; ++column) {
                const Vector2i at = source.position + Vector2i(column, row);
                if (at.x < 0 || at.y < 0 || at.x >= image->get_width() || at.y >= image->get_height()) continue;
                out.coverage[static_cast<std::size_t>(row * out.width + column)]
                    = static_cast<std::byte>(std::clamp(static_cast<int>(std::lround(image->get_pixelv(at).a * 255.0F)), 0, 255));
            }
    }

    Ref<FontVariation> face_;
    TypedArray<RID> faces_;
    int pixels_{};
    double across_{}; // the em's width, of which pixels_ is the nearest whole size
    std::int32_t cell_{}, ascent_{};
    std::map<char16_t, Letter> letters_;
};

// TCR-07, TCR-08: the picture of one text: the body's lines fill the width, the header's stand in the middle.
assets::Texture text_texture(const data::ui::TextCrawlText& style, const bool header, const MovieTexts& texts) {
    assets::MipLevel picture;
    picture.width = static_cast<std::uint32_t>(style.texture_width);
    picture.height = static_cast<std::uint32_t>(style.texture_height);
    picture.row_pitch = picture.width * 4;
    picture.bytes.assign(static_cast<std::size_t>(picture.row_pitch) * picture.height, std::byte{});
    std::vector<std::u16string> paragraphs;
    for (const auto& id : style.ids) paragraphs.push_back(texts.lookup ? texts.lookup->text(id) : std::u16string(id.begin(), id.end()));
    Letters letters(*texts.fonts, style, texts.language);
    const auto pitch = model::text_crawl_pitch(letters.cell());
    std::int32_t y = 0;
    for (const auto& line : model::text_crawl_lines(paragraphs, style, !header, letters)) {
        if (y >= style.texture_height) break;
        const auto x = header ? (style.texture_width - model::text_crawl_width(line, style.padding, letters)) / 2 : 0;
        letters.draw(picture, line, style.padding, x, y);
        y += pitch;
    }
    // The last row stays empty, so the text never bleeds over the mesh's edge.
    std::fill_n(picture.bytes.end() - static_cast<std::ptrdiff_t>(picture.row_pitch), picture.row_pitch, std::byte{});
    assets::Texture out;
    out.width = picture.width;
    out.height = picture.height;
    out.format = assets::PixelFormat::rgba8;
    out.has_alpha = true;
    out.mips.push_back(std::move(picture));
    return out;
}

std::optional<assets::Texture> model_texture(const vfs::Vfs& filesystem, const std::string_view name) {
    const std::string logical = assets::resolve_texture(filesystem, name, "text crawl texture");
    if (logical.empty()) return std::nullopt;
    auto loaded = assets::load_texture(filesystem, logical);
    if (!loaded) return std::nullopt;
    auto normalized = space::normalize_texture(std::move(loaded.value()));
    if (!normalized) return std::nullopt;
    return std::move(normalized.value());
}

std::string_view without_extension(const std::string_view program) { return program.substr(0, program.find_last_of('.')); }

// TCR-06: the sun and the ambient light of the crawl's own scene.
GodotRenderer::LightingState crawl_light() {
    constexpr float degree = std::numbers::pi_v<float> / 180.0F;
    lighting::Environment environment;
    environment.lights[0] = {lighting::retail_light_direction(0.0F, 45.0F * degree), {1, 1, 1, 0.5F}};
    environment.ambient = {0.05F, 0.05F, 0.05F, 1};
    GodotRenderer::LightingState light;
    light.sph = lighting::source_to_render(lighting::sph_light_all(environment)).rgb;
    light.sph_fill = lighting::source_to_render(lighting::sph_light_fill(environment)).rgb;
    light.ambient = {0.05F, 0.05F, 0.05F};
    light.sun_diffuse = {0.5F, 0.5F, 0.5F};
    light.specular = {0, 0, 0};
    const auto travel = lighting::source_to_render(environment.lights[0].direction);
    light.toward_light = {-travel.x, -travel.y, -travel.z};
    return light;
}

} // namespace

struct TextCrawl::State final {
    std::string problem;
    data::ui::MovieDefinition movie;
    data::ui::TextCrawlDefinition crawl;
    Control* parent{};
    SubViewport* viewport{};
    ColorRect* backing{};
    TextureRect* underlay{}; // the movie's picture, behind the crawl
    TextureRect* image{};    // the viewport's picture, over the movie
    std::unique_ptr<GodotRenderer> renderer;
    struct Surface final { sim::AssetId asset{}; animation::Player player; animation::Pose pose; };
    std::vector<Surface> surfaces;
    FixedCamera camera;
    std::int32_t frames{};
    bool shown{};

    [[nodiscard]] core::Result<void> build_crawl(const vfs::Vfs& filesystem, const MovieTexts& texts);
    void build_viewport();
    void set_shown(bool value);
};

TextCrawl::TextCrawl(Control& picture, const vfs::Vfs& filesystem, const data::ui::MovieDefinition& movie, const MovieTexts& texts)
    : state_(std::make_unique<State>()) {
    state_->movie = movie;
    state_->parent = &picture;
    if (const auto built = state_->build_crawl(filesystem, texts); !built) state_->problem = core::format_diagnostic(built.error());
}

TextCrawl::~TextCrawl() {
    auto& state = *state_;
    if (state.image) { state.image->set_texture({}); state.image->queue_free(); }
    state.renderer.reset();
    if (state.viewport) { state.viewport->set_update_mode(SubViewport::UPDATE_DISABLED); state.viewport->queue_free(); }
}

void TextCrawl::tree_gone() { state_->image = nullptr; state_->viewport = nullptr; }

const std::string& TextCrawl::problem() const { return state_->problem; }

void TextCrawl::State::build_viewport() {
    viewport = memnew(SubViewport);
    viewport->set_name("TextCrawlViewport");
    viewport->set_world_3d(Ref<World3D>(memnew(World3D)));
    viewport->set_world_2d(Ref<World2D>(memnew(World2D)));
    viewport->set_update_mode(SubViewport::UPDATE_DISABLED);
    parent->add_child(viewport);
    auto* host = memnew(Node3D);
    viewport->add_child(host);
    // The texts blend over the movie's stored colours, so the movie's picture lies under the scene in the same viewport
    // (blending a finished transparent picture over the movie would weigh the letters' edges and the fades wrongly).
    auto* layer = memnew(CanvasLayer);
    layer->set_layer(-1);
    viewport->add_child(layer);
    backing = memnew(ColorRect); // a movie with an alpha plane stands on black here, as it does without a crawl
    backing->set_color(Color(0, 0, 0));
    layer->add_child(backing);
    underlay = memnew(TextureRect);
    underlay->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    if (RenderingServer::get_singleton()->get_rendering_device()) {
        // The 3D pass decodes the canvas under it; encoding it once more keeps the stored colours.
        Ref<Shader> shader(memnew(Shader));
        name_canvas_shader(*shader.ptr(), "EAWR/UI/TextCrawlCanvasEncode");
        shader->set_code(R"GODOT(shader_type canvas_item;
void fragment() {
    vec4 colour = texture(TEXTURE, UV);
    colour.rgb = mix(1.055 * pow(max(colour.rgb, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055,
                     colour.rgb * 12.92, lessThanEqual(colour.rgb, vec3(0.0031308)));
    COLOR = colour;
}
)GODOT");
        Ref<ShaderMaterial> material(memnew(ShaderMaterial));
        material->set_shader(shader);
        underlay->set_material(material);
    }
    layer->add_child(underlay);
    // First the renderer: it gives the world an environment of its own, which would draw the movie over the crawl.
    renderer = std::make_unique<GodotRenderer>(*host);
    Ref<Environment> environment(memnew(Environment));
    environment->set_background(Environment::BG_CANVAS);
    environment->set_canvas_max_layer(-1);
    environment->set_tonemapper(Environment::TONE_MAPPER_LINEAR);
    host->get_world_3d()->set_environment(environment);
    renderer->set_lighting(crawl_light());
    image = memnew(TextureRect);
    image->set_name("TextCrawl");
    show_picture(*viewport, *image, *viewport);
    image->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    image->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    image->set_visible(false);
    image->set_texture(viewport->get_texture());
    parent->add_child(image);
}

core::Result<void> TextCrawl::State::build_crawl(const vfs::Vfs& filesystem, const MovieTexts& texts) {
    using Result = core::Result<void>;
    const auto refuse = [&](std::string message) {
        return Result::failure(core::Diagnostic{std::string(data::ui::diagnostic_codes::text_crawl_unusable), core::Severity::error,
            "text crawl \"" + movie.text_crawl + "\": " + std::move(message), std::string(data::ui::text_crawls_xml_path), {}, {}, {}});
    };
    auto found = data::ui::resolve_text_crawl(filesystem, movie.text_crawl, texts.language);
    if (!found) return Result::failure(found.error());
    crawl = std::move(found.value());
    if (!texts.fonts) return refuse("no fonts are loaded");
    const auto path = assets::resolve_model(filesystem, crawl.model, "text crawl model");
    if (path.empty()) return refuse("the model " + crawl.model + " is missing");
    auto loaded = assets::load_model(filesystem, path);
    if (!loaded) return Result::failure(loaded.error());
    const auto& source = loaded.value();
    auto clip = assets::load_animation(filesystem, path.substr(0, path.find_last_of('.')) + "_idle_00.ala");
    if (!clip) return Result::failure(clip.error());

    // TCR-06: the camera stands at its bone's bind place for the whole crawl and looks along the bone's -Z, +Y up.
    const auto named = [&](const std::string_view name) {
        return std::find_if(source.bones.begin(), source.bones.end(), [&](const auto& bone) { return core::iequals(bone.name, name); });
    };
    const auto eye_bone = named(crawl.camera_bone);
    if (eye_bone == source.bones.end()) return refuse("its model has no bone \"" + crawl.camera_bone + "\"");
    auto rest = animation::Player::create(source);
    if (!rest) return Result::failure(rest.error());
    const auto bind = rest.value().sample({0, animation::PlaybackMode::clamp, 0});
    if (!bind) return Result::failure(bind.error());
    const auto& place = bind.value().bones[static_cast<std::size_t>(eye_bone - source.bones.begin())].model_asset;
    const auto column = [&](const std::size_t at, const float sign) {
        const auto value = space::render_from_source({sign * place[at], sign * place[at + 1], sign * place[at + 2]});
        return std::array<float, 3>{value.x, value.y, value.z};
    };
    const auto forward = column(8, -1.0F);
    camera.eye = column(12, 1.0F);
    camera.up = column(4, 1.0F);
    for (std::size_t axis = 0; axis < 3; ++axis) camera.target[axis] = camera.eye[axis] + forward[axis];
    camera.near_plane = model::text_crawl_near;
    camera.far_plane = model::text_crawl_far;
    camera.vertical_fov_degrees = 2.0F * std::atan(std::tan(model::text_crawl_horizontal_fov * 0.5F) / model::text_crawl_aspect)
        * 180.0F / std::numbers::pi_v<float>;

    build_viewport();
    std::vector<sim::RenderInstance> instances;
    sim::math::Mat3x4 identity;
    for (std::size_t axis = 0; axis < 3; ++axis) identity.rows[axis][axis] = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    for (const auto& mesh : source.meshes) {
        const bool body = core::iequals(mesh.name, "text"), header = core::iequals(mesh.name, "header");
        for (const auto& submesh : mesh.submeshes) {
            assets::Model geometry = source;
            geometry.meshes = {mesh};
            geometry.meshes.front().submeshes = {submesh};
            // The light-scale alpha that fades the texts multiplies stored colours, as the scrolling alpha adapter does: it is
            // the original's plain alpha program with a scroll of zero. Our MeshAlpha.fx adapter computes linear colours.
            const auto program = without_extension(submesh.shader);
            const auto* selector = core::iequals(program, "MeshAlpha") ? scene::find_legacy_selector("MeshAlphaScroll.fx")
                                                                       : scene::mounted_selector(filesystem, submesh.shader).selector;
            if (!selector) return refuse("its model uses the shader " + submesh.shader + ", which this build cannot draw here");
            MaterialDescription material;
            material.program = std::string(selector->program);
            material.technique = std::string(selector->technique);
            material.pass_name = std::string(selector->pass);
            material.pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
            std::string base_name;
            for (const auto& parameter : submesh.parameters) {
                material.bindings.push_back({parameter.name, parameter.value});
                if (const auto* name = std::get_if<std::string>(&parameter.value); name && core::iequals(parameter.name, "BaseTexture")) base_name = *name;
            }
            // TCR-03: the text goes onto the mesh of its name, if that has the crawl's shader.
            std::optional<assets::Texture> written, base;
            if ((body || (header && crawl.has_header)) && core::iequals(program, without_extension(crawl.shader)))
                written = text_texture(header ? crawl.header : crawl.text, header, texts);
            const bool onto_base = core::iequals(crawl.texture_parameter, "BaseTexture");
            if (written && onto_base) base = std::move(written);
            else base = model_texture(filesystem, base_name);
            if (!base) base = family_placeholder_texture(legacy::TexturePlaceholder::black);
            auto extra = family_binding_textures(material, [&](const std::string_view name) { return model_texture(filesystem, name); });
            if (written && !onto_base) for (auto& entry : extra)
                if (core::iequals(entry.binding, crawl.texture_parameter)) entry.texture = std::move(*written);
            const auto asset = static_cast<sim::AssetId>(surfaces.size() + 1);
            if (auto uploaded = renderer->upload(asset, geometry, *base, material, extra); !uploaded) return uploaded;
            auto player = animation::Player::create(geometry, &clip.value());
            if (!player) return Result::failure(player.error());
            Surface surface{asset, std::move(player.value()), {}};
            surface.pose.bones.resize(surface.player.bone_count());
            frames = static_cast<std::int32_t>(clip.value().stored_frame_count);
            surfaces.push_back(std::move(surface));
            instances.push_back({asset, asset, identity});
        }
    }
    if (surfaces.empty()) return refuse("its model has no mesh");
    renderer->submit(std::make_shared<const sim::RenderSnapshot>(0, std::move(instances)));
    return Result::success();
}

void TextCrawl::State::set_shown(const bool value) {
    if (shown == value) return;
    shown = value;
    image->set_visible(value);
    viewport->set_update_mode(value ? SubViewport::UPDATE_ALWAYS : SubViewport::UPDATE_DISABLED);
}

void TextCrawl::show(const std::uint32_t number, const Ref<Texture2D>& texture) {
    auto& state = *state_;
    if (!state.problem.empty()) return;
    const auto frame = model::text_crawl_frame(state.movie, number, state.frames);
    if (!frame) { state.set_shown(false); return; }
    // The original stretches its 4:3 view over the movie: the viewport has that shape and covers every pixel of the picture.
    const Vector2 area = state.parent->get_size();
    const auto width = std::max(1.0F, std::ceil(std::max(static_cast<float>(area.x), static_cast<float>(area.y) * model::text_crawl_aspect)));
    const Vector2i size(static_cast<std::int32_t>(width), static_cast<std::int32_t>(std::max(1.0F, std::round(width / model::text_crawl_aspect))));
    if (state.viewport->get_size() != size) state.viewport->set_size(size);
    if (state.camera.width != static_cast<std::uint32_t>(size.x) || state.camera.height != static_cast<std::uint32_t>(size.y) || !state.shown) {
        state.camera.width = static_cast<std::uint32_t>(size.x);
        state.camera.height = static_cast<std::uint32_t>(size.y);
        state.renderer->set_camera(state.camera);
    }
    state.underlay->set_texture(texture);
    state.backing->set_size(Vector2(size));
    state.underlay->set_size(Vector2(size));
    state.image->set_size(area);
    const float opacity = model::text_crawl_opacity(state.crawl, *frame, state.frames);
    std::vector<sim::EntityId> parts;
    for (auto& surface : state.surfaces) {
        const auto position = static_cast<std::uint64_t>(*frame) * frame_subdivisions;
        auto moved = surface.player.sample_position(position, frame_subdivisions, surface.pose);
        if (moved) moved = state.renderer->set_skin_pose(surface.asset, surface.asset, surface.pose.bones);
        if (!moved) {
            state.problem = core::format_diagnostic(moved.error());
            state.set_shown(false);
            return;
        }
        parts.push_back(surface.asset);
    }
    state.renderer->set_object_opacity(parts, opacity);
    state.set_shown(true);
}

} // namespace eawr::presentation::godot_backend
