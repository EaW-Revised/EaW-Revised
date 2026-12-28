#include "gpu_debug_labels.hpp"
#include "overview_fade_view.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <mutex>
#include <sstream>
#include <utility>

namespace eawr::presentation::godot_backend {

using namespace godot;

struct OverviewFadeView::Held {
    // Set before the first job is queued, then only read.
    RID material;
    // The texture the quad draws: a placeholder until the first copy, then a view of `copy`.
    RID texture;
    // Render thread only.
    RID copy;
    std::int64_t format{-1};
    std::int32_t width{};
    std::int32_t height{};
    // Written on the render thread, read by the report.
    mutable std::mutex mutex;
    std::uint64_t images{};
    std::string capture{"none"};

    void set_capture(std::string value) {
        const std::lock_guard lock(mutex);
        capture = std::move(value);
    }
};

namespace {

using Held = OverviewFadeView::Held;

// The held image replaces what is under it by its opacity; its own alpha channel is ignored, so a
// render target that keeps alpha below one draws the same. `held` is the render thread's: 1 once the
// last copy succeeded, so a refused copy draws nothing whatever the main thread shows.
constexpr const char* fade_shader = R"(shader_type canvas_item;
render_mode blend_mix, unshaded;
uniform float opacity = 0.0;
uniform float held = 0.0;
void fragment() {
	COLOR = vec4(texture(TEXTURE, UV).rgb, opacity * held);
}
)";

struct HoldJob {
    std::shared_ptr<Held> held;
    RID shown;
    bool labels{};
};

struct ReleaseJob {
    std::shared_ptr<Held> held;
};

// Queues `job` for the render thread; the callback there owns it.
template <class Job>
void queue(RenderingServer& rendering, void (*run)(std::int64_t), Job job) {
    auto owned = std::make_unique<Job>(std::move(job));
    rendering.call_on_render_thread(callable_mp_static(run).bind(reinterpret_cast<std::int64_t>(owned.release())));
}

// Render thread. Copies the image `source` shows into the held texture; returns what the report says.
[[nodiscard]] const char* copy_shown(RenderingServer& rendering, Held& held, const RID& shown, const bool labels) {
    RenderingDevice* device = rendering.get_rendering_device();
    if (device == nullptr) return "unavailable: no RenderingDevice backend";
    const RID source = shown.is_valid() ? rendering.texture_get_rd_texture(shown) : RID();
    if (!source.is_valid() || !device->texture_is_valid(source))
        return "unavailable: the viewport has no RenderingDevice texture";
    const Ref<RDTextureFormat> format = device->texture_get_format(source);
    if (format.is_null() || (format->get_usage_bits() & RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT) == 0)
        return "unavailable: the viewport texture cannot be copied";
    const auto width = static_cast<std::int32_t>(format->get_width());
    const auto height = static_cast<std::int32_t>(format->get_height());
    const auto data_format = static_cast<std::int64_t>(format->get_format());
    if (!held.copy.is_valid() || width != held.width || height != held.height || data_format != held.format) {
        Ref<RDTextureFormat> wanted;
        wanted.instantiate();
        wanted->set_format(format->get_format());
        wanted->set_width(static_cast<uint32_t>(width));
        wanted->set_height(static_cast<uint32_t>(height));
        wanted->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT);
        Ref<RDTextureView> view;
        view.instantiate();
        const RID copy = device->texture_create(wanted, view);
        if (!copy.is_valid()) return "unavailable: the held texture was not created";
        // The quad's texture lets go of the old copy before that is freed.
        rendering.texture_replace(held.texture, rendering.texture_rd_create(copy));
        if (held.copy.is_valid()) device->free_rid(held.copy);
        held.copy = copy;
        held.width = width;
        held.height = height;
        held.format = data_format;
    }
    // The render target still holds the last drawn frame: the frame that asked has not drawn yet.
    const GpuDebugLabel label(rendering, *device, "EAWR/BLIT/OverviewFadeHold", labels);
    if (device->texture_copy(source, held.copy, Vector3(), Vector3(),
                             Vector3(static_cast<float>(width), static_cast<float>(height), 1.0F), 0, 0, 0, 0) != OK)
        return "unavailable: the copy failed";
    return nullptr;
}

void hold_on_render_thread(const std::int64_t address) {
    const std::unique_ptr<HoldJob> job(reinterpret_cast<HoldJob*>(address));
    Held& held = *job->held;
    RenderingServer& rendering = *RenderingServer::get_singleton();
    const char* refused = copy_shown(rendering, held, job->shown, job->labels);
    rendering.material_set_param(held.material, "held", refused == nullptr ? 1.0F : 0.0F);
    const std::lock_guard lock(held.mutex);
    held.capture = refused == nullptr ? "gpu copy" : refused;
    if (refused == nullptr) ++held.images;
}

void release_on_render_thread(const std::int64_t address) {
    const std::unique_ptr<ReleaseJob> job(reinterpret_cast<ReleaseJob*>(address));
    Held& held = *job->held;
    RenderingServer& rendering = *RenderingServer::get_singleton();
    if (held.texture.is_valid()) rendering.free_rid(held.texture);
    RenderingDevice* device = rendering.get_rendering_device();
    if (device != nullptr && held.copy.is_valid()) device->free_rid(held.copy);
    held.texture = RID();
    held.copy = RID();
}

} // namespace

OverviewFadeView::OverviewFadeView(Node& host) : held_(std::make_shared<Held>()) {
    // Over the HUD (layer 1) and the battle overlay, below the F3 performance overlay (layer 100),
    // a project tool FoC does not have.
    layer_ = memnew(CanvasLayer);
    layer_->set_name("EawrOverviewFadeLayer");
    layer_->set_layer(99);
    Ref<Shader> shader;
    shader.instantiate();
    name_canvas_shader(*shader.ptr(), "EAWR/UI/OverviewFade");
    shader->set_code(fade_shader);
    material_.instantiate();
    material_->set_shader(shader);
    host.add_child(layer_);

    RenderingServer& rendering = *RenderingServer::get_singleton();
    held_->material = material_->get_rid();
    held_->texture = rendering.texture_2d_placeholder_create();
    item_ = rendering.canvas_item_create();
    rendering.canvas_item_set_parent(item_, layer_->get_canvas());
    rendering.canvas_item_set_material(item_, held_->material);
    rendering.canvas_item_set_visible(item_, false);
}

OverviewFadeView::~OverviewFadeView() {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr) return;
    // The quad goes first: nothing draws the held texture when the queued job frees it.
    rendering->free_rid(item_);
    queue(*rendering, &release_on_render_thread, ReleaseJob{held_});
}

void OverviewFadeView::lay_out() {
    const Viewport* viewport = layer_->get_viewport();
    if (viewport == nullptr) return;
    const Vector2 size = viewport->get_visible_rect().size;
    if (size == size_) return;
    size_ = size;
    RenderingServer& rendering = *RenderingServer::get_singleton();
    rendering.canvas_item_clear(item_);
    rendering.canvas_item_add_texture_rect(item_, Rect2(Vector2(), size), held_->texture);
}

void OverviewFadeView::request(Viewport& viewport) {
    fade_.request();
    held_->set_capture("pending");
    const Ref<ViewportTexture> shown = viewport.get_texture();
    const bool labels = OS::get_singleton()->get_cmdline_user_args().has("--eawr-gpu-labels");
    queue(*RenderingServer::get_singleton(), &hold_on_render_thread,
          HoldJob{held_, shown.is_valid() ? shown->get_rid() : RID(), labels});
}

void OverviewFadeView::frame() {
    opacity_ = fade_.next_frame();
    const bool shown = opacity_.has_value();
    if (shown) {
        lay_out();
        material_->set_shader_parameter("opacity", *opacity_);
    }
    if (shown_ == shown) return;
    shown_ = shown;
    RenderingServer::get_singleton()->canvas_item_set_visible(item_, shown);
}

std::string OverviewFadeView::report_json() const {
    const std::lock_guard lock(held_->mutex);
    std::ostringstream output;
    output << "{\"requests\": " << fade_.requests() << ", \"drawn_frames\": " << fade_.drawn_frames()
           << ", \"held_images\": " << held_->images << ", \"capture\": \"" << held_->capture << "\""
           << ", \"frames_per_fade\": " << presentation::ui::overview_fade_frames << "}";
    return output.str();
}

} // namespace eawr::presentation::godot_backend
