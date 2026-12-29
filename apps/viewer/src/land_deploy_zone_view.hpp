#pragma once

#include "eawr/sim/tactical/land_terrain.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <cstddef>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::data { class Catalog; }

namespace eawr::presentation::godot_backend {

// #7190, #13089: the ground a land player may call a company down on: one overlay per allied reinforcement point, the point
// type's own art laid on the ground at twice its enabling radius (docs/land-live-view.md, LDZ-01..04). Presentation only: it
// reads positions and radii the session already published and writes nothing back, so state, hash and replay are unchanged.
class LandDeployZoneView final {
public:
    struct Ring {
        double x{}, y{}, radius{};
        sim::tactical::TypeId type{};
        friend bool operator==(const Ring&, const Ring&) = default;
    };

    explicit LandDeployZoneView(godot::Node3D& host);
    ~LandDeployZoneView();
    LandDeployZoneView(const LandDeployZoneView&) = delete;
    LandDeployZoneView& operator=(const LandDeployZoneView&) = delete;

    // Loads the art each point type names (Reinforcement_Region_Blob_Name, a material of ShadowBlobMaterials.xml). A type whose
    // art does not resolve draws nothing and is listed in the report.
    void prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog,
        std::span<const std::pair<sim::tactical::TypeId, std::string>> types);
    // The rings to show now; an empty list hides the drawing. The meshes are rebuilt only when the list changes.
    void frame(std::span<const Ring> rings, const sim::tactical::LandTerrain& terrain);
    [[nodiscard]] bool shown() const noexcept { return !drawn_.empty(); }
    [[nodiscard]] std::size_t ring_count() const noexcept { return rings_.size(); }
    // The largest number of overlays drawn at once, and the art and the load failures, for the rig report.
    [[nodiscard]] std::size_t most_drawn() const noexcept { return most_drawn_; }
    [[nodiscard]] std::string report() const;
    void release();

private:
    struct Drawn { godot::RID mesh, instance; };
    void clear_meshes();

    godot::RID scenario_;
    std::map<sim::tactical::TypeId, godot::Ref<godot::StandardMaterial3D>> materials_;
    std::map<std::string, std::string> art_; // point type name to texture, for the report
    std::vector<std::string> unresolved_;
    std::vector<Drawn> drawn_;
    std::vector<Ring> rings_;
    std::size_t most_drawn_{};
};

} // namespace eawr::presentation::godot_backend
