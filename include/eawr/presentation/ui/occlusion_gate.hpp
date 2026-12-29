#pragma once

#include "eawr/presentation/ui/selection.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// OS-08 to OS-10 (docs/behaviour/occlusion-silhouettes.md): whether a unit's occlusion silhouette is drawn at all this
// frame. It is drawn while a model stands between the ground at the unit and the camera. The ground itself is no such
// model: neither a hill in front of a unit nor the ground over its lowest parts opens the gate.
namespace eawr::presentation::ui {

class OcclusionGate final {
public:
    static constexpr float lift = 2.0F;          // OS-08: how far above the ground vertex a segment starts
    static constexpr float ray_length = 256.0F; // OS-08: how far it goes towards the camera

    // The map's height vertices, row by row; vertex (x, y) stands at (x * spacing, y * spacing).
    struct Ground {
        std::uint32_t width{};
        std::uint32_t height{};
        float spacing{};
        std::vector<float> heights;
    };
    // A model that can hide a unit: the triangles of its collidable meshes and its place (row-major 3x4).
    struct Blocker {
        std::shared_ptr<const PickMesh> mesh;
        std::array<float, 12> model_to_world{};
    };

    // A ground without a usable size keeps every gate closed.
    void set_ground(Ground ground);
    // The blockers that never move. Needs the ground, whose extent sizes the search grid.
    void set_scenery(std::vector<Blocker> scenery);
    // Forgets the last frame's moving blockers and answers. Source coordinates, Z up.
    void begin_frame(const Vec3f& eye);
    // One of this frame's moving blockers. Units that carry a silhouette themselves are never blockers (OS-07).
    void add(Blocker blocker);
    // Whether the unit at `position` draws its silhouette. Answers are kept per ground vertex until the next frame.
    [[nodiscard]] bool open(const Vec3f& position);

    [[nodiscard]] std::size_t scenery_count() const noexcept { return scenery_.volumes.size(); }
    [[nodiscard]] std::uint64_t segments() const noexcept { return segments_; } // cast since the ground was set

private:
    struct Volume {
        Blocker blocker;
        Vec3f low{};
        Vec3f high{};
        std::uint32_t asked{}; // the last segment that looked at it: a volume can lie in several cells
    };
    // Volumes by the ground cells their upright box touches. What lies outside the map counts to the border cells.
    struct Field {
        std::vector<Volume> volumes;
        std::vector<std::vector<std::uint32_t>> cells;
        std::vector<std::uint32_t> used; // cells that are not empty
    };
    struct CellRange {
        std::uint32_t x0{}, y0{}, x1{}, y1{};
    };

    [[nodiscard]] CellRange cells_of(const Vec3f& low, const Vec3f& high) const noexcept;
    void insert(Field& field, Blocker blocker);
    static void clear(Field& field);
    [[nodiscard]] bool meets(Field& field, const PickRay& segment, const Vec3f& low, const Vec3f& high);
    [[nodiscard]] bool vertex_open(std::int64_t x, std::int64_t y);

    Ground ground_;
    std::uint32_t columns_{}, rows_{};
    Field scenery_, moving_;
    std::optional<Vec3f> eye_;
    std::vector<std::uint32_t> answered_; // per vertex: the frame its answer is from
    std::vector<std::uint8_t> answers_;
    std::uint32_t frame_{};
    std::uint32_t segment_{};
    std::uint64_t segments_{};
};

} // namespace eawr::presentation::ui
