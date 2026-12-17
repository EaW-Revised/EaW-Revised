#pragma once

#include "script_highlights.hpp"

#include "eawr/data/xml_fwd.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/idle_playback.hpp"
#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/node3d.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

class LiveSessionView;

// OPC-18 (docs/behaviour/object-presentation-calls.md): the highlight markers that battle scripts put on objects. Each marker is
// the model of the Object_Highlight (Object_Highlight_Small) special effect at that effect's own scale, playing its idle clip,
// riding on the object's root at the script's height along the object's up axis. It is drawn whenever the object is, cinematics
// included. Nothing reaches the session.
class ScriptHighlightView final {
public:
    explicit ScriptHighlightView(godot::Node3D& host);
    ~ScriptHighlightView();
    ScriptHighlightView(const ScriptHighlightView&) = delete;
    ScriptHighlightView& operator=(const ScriptHighlightView&) = delete;

    // Resolves both effects' models, materials and idle clips. Never fails the view: what does not resolve is reported.
    void prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, const std::shared_ptr<GodotShaderCache>& shaders);
    // Keeps a Highlight / Highlight_Small presentation call; false for any other call.
    bool stage(const platform::LivePresentationCall& call) { return markers_.stage(call); }
    void follow_lighting(const GodotRenderer& renderer);
    // Applies the calls the presented frame has reached, drops the markers of objects that left the battle and draws the rest.
    void draw(const LiveSessionView& live, const std::optional<camera::TacticalFrame>& camera);
    // The report's "script_highlights" member, followed by ",\n".
    void write_report(std::ostream& output) const;

private:
    struct Surface final {
        sim::AssetId asset{};
        std::optional<animation::Player> player;
        animation::Pose pose;
    };
    struct Effect final {
        std::string name;
        std::vector<Surface> surfaces;
        double scale{1.0};
        animation::IdlePlayback playback{};
        std::uint32_t frames{};
    };

    void prepare_effect(const vfs::Vfs& filesystem, const data::Catalog& catalog, Effect& effect);

    godot::Node3D* host_{};
    std::unique_ptr<GodotRenderer> renderer_;
    std::array<Effect, 2> effects_{}; // Object_Highlight, Object_Highlight_Small
    viewer::ScriptHighlights markers_;
    std::map<std::uint64_t, std::uint64_t> born_; // marker serial -> the presented tick its idle clip starts at
    std::vector<std::string> unresolved_;
    std::size_t drawn_{}, max_drawn_{};
};

} // namespace eawr::presentation::godot_backend
