#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <vector>

namespace eawr::presentation::godot_backend {

// The one mesh every debug overlay draws with (F4's land movement lines, `collision`, `navmesh`): unshaded vertex colours. Lines
// ignore depth, so they read through terrain and models. Ground triangles are translucent and hidden by what stands more than
// 10 world units in front of them, except those uploaded as `through`. Each upload replaces the mesh; nothing exists before the
// first one.
class DebugDrawMesh final {
public:
    enum class Kind { lines, ground_triangles };
    DebugDrawMesh(godot::Node3D& host, Kind kind);
    ~DebugDrawMesh();
    DebugDrawMesh(const DebugDrawMesh&) = delete;
    DebugDrawMesh& operator=(const DebugDrawMesh&) = delete;

    [[nodiscard]] bool ready() const noexcept { return scenario_.is_valid(); }
    // Two (lines) or three (triangles) vertices per primitive, one colour each; empty draws nothing. `through` (ground triangles,
    // one per vertex or none): not 0 when models and hills do not hide it.
    void upload(const std::vector<godot::Vector3>& positions, const std::vector<godot::Color>& colours,
                const std::vector<float>& through = {});
    void release();

private:
    Kind kind_;
    godot::RID scenario_, shader_, material_, mesh_, instance_;
};

} // namespace eawr::presentation::godot_backend
