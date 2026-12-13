#pragma once
#include "eawr/data/ui/cursors.hpp"
#include "load_job.hpp"
#include <godot_cpp/classes/image.hpp>
#include <functional>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <cstdint>
#include <map>
#include <ostream>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {
// CU-01..03: one set of decoded install art, hardware frame swaps, and diagnostics.
class BattleCursor final {
public:
    ~BattleCursor();
    // With `enqueue` the pointers are decoded in load steps of a few milliseconds each (the filesystem must outlive them).
    void prepare(const vfs::Vfs& filesystem, const EnqueueLoadStep* enqueue = nullptr);
    // CU-03/CU-15: the art scale for the next update (ui::cursor_scale); a change re-installs the pointer.
    void set_scale(double scale);
    // CU-15: the scale of the player's pointer size (Options > Tweaks, ActiveSettings) for a viewport of `size` pixels.
    // Cheap when nothing changed: set_scale only acts on a different scale.
    void fit(godot::Vector2 size);
    void update(std::string_view id, double delta);
    // The front end's pointer: the same, but only while no other BattleCursor (a battle, the galaxy) holds the OS pointer.
    void update_menu(std::string_view id, double delta);
    void suspend();
    void write_report(std::ostream& output) const;
    void composite(godot::Ref<godot::Image> image, godot::Vector2 point) const;
    void capture_overlay(godot::Node& host, godot::Vector2 point, bool enabled);
private:
    struct Pointer {
        data::ui::CursorDefinition definition;
        std::vector<godot::Ref<godot::Image>> images;
        std::vector<godot::Ref<godot::ImageTexture>> textures;
        // The frames at `scaled_for` (the art itself at 1), made when the pointer is first shown at that scale.
        std::vector<godot::Ref<godot::Image>> scaled_images;
        std::vector<godot::Ref<godot::ImageTexture>> scaled_textures;
        godot::Vector2 scaled_hot;
        double scaled_for{};
    };
    void rescale(Pointer& pointer) const;
    void update_pointer(std::string_view id, double delta);
    [[nodiscard]] bool holds_pointer() const noexcept;
    void prepare_pointer(const vfs::Vfs& filesystem, const std::string& name, data::ui::CursorDefinition definition);
    std::map<std::string, Pointer, std::less<>> pointers_;
    const Pointer* active_{};
    std::vector<std::string> problems_;
    std::string id_;
    std::size_t frame_{};
    double elapsed_{};
    double scale_{1.0};
    bool installed_{};
    std::uint64_t system_restores_{};
    godot::CanvasLayer* capture_layer_{};
    std::int64_t capture_layer_id_{}; // the host frees its children before a member destructor runs: check before freeing
    godot::TextureRect* capture_pointer_{};
};
}
