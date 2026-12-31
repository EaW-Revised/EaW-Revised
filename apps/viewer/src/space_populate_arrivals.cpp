#include "space_populate.hpp"
#include "menu_timeline.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/presentation/hull_surface_diagnostic.hpp"
#include "frame_timer.hpp"
#include "render_profile_viewport.hpp"
#include "surface_texture_plan.hpp"

#include "family_textures.hpp"
#include "missing_texture.hpp"
#include "space_populate_internal.hpp"
#include "shield_shell.hpp"
#include "compose_texture_cache.hpp"
#include "texture_prefetch_policy.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/vfs/vfs.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/land_holster.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/presentation/animation/land_presence.hpp"
#include "eawr/presentation/live/base_shield_dome.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "surface_bind_poses.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <new>
#include <memory>
#include <exception>
#include <set>
#include <sstream>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

#include <godot_cpp/variant/utility_functions.hpp>

namespace eawr::presentation::godot_backend {
namespace {
// One place for the attachment model lookup, shared by the read-ahead plan and the placement.
[[nodiscard]] std::string probe_model(scene::VfsAssetCache& cache, const std::string_view name) {
    return probe(cache, "data/art/models/", name, model_suffixes);
}

using space::reserve_geometric;

using TeamColour = std::optional<std::array<std::uint8_t, 3>>;

[[nodiscard]] float to_float(const sim::math::Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
}

[[nodiscard]] std::array<float, 3> apply(const sim::math::Mat3x4& matrix, const std::array<float, 3>& point) {
    std::array<float, 3> result{};
    for (std::size_t row = 0; row < 3; ++row) {
        result[row] = to_float(matrix.rows[row][0]) * point[0] + to_float(matrix.rows[row][1]) * point[1]
            + to_float(matrix.rows[row][2]) * point[2] + to_float(matrix.rows[row][3]);
    }
    return result;
}

// Distance from the eye to a render-basis point, and whether the point lies in
// a slightly widened view frustum of the camera.
struct ViewTest final {
    std::array<float, 3> eye{};
    std::array<float, 3> forward{};
    std::array<float, 3> right{};
    std::array<float, 3> up{};
    float tan_half_fov{};
    float aspect{};

    explicit ViewTest(const FixedCamera& camera) : eye(camera.eye) {
        const auto sub = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
            return std::array<float, 3>{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
        };
        const auto cross = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
            return std::array<float, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        };
        const auto normal = [](std::array<float, 3> v) {
            const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (length > 0.0F) for (float& c : v) c /= length;
            return v;
        };
        forward = normal(sub(camera.target, camera.eye));
        right = normal(cross(forward, camera.up));
        up = cross(right, forward);
        tan_half_fov = std::tan(camera.vertical_fov_degrees * 0.5F * 3.14159265F / 180.0F);
        aspect = static_cast<float>(camera.width) / static_cast<float>(std::max<std::uint32_t>(camera.height, 1));
    }
    [[nodiscard]] float distance(const std::array<float, 3>& point) const {
        const float dx = point[0] - eye[0], dy = point[1] - eye[1], dz = point[2] - eye[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    [[nodiscard]] bool visible(const std::array<float, 3>& point) const {
        const std::array<float, 3> d{point[0] - eye[0], point[1] - eye[1], point[2] - eye[2]};
        const float depth = d[0] * forward[0] + d[1] * forward[1] + d[2] * forward[2];
        if (depth <= 0.0F) return false;
        const float x = (d[0] * right[0] + d[1] * right[1] + d[2] * right[2]) / (depth * tan_half_fov * aspect);
        const float y = (d[0] * up[0] + d[1] * up[1] + d[2] * up[2]) / (depth * tan_half_fov);
        return std::abs(x) <= 1.25F && std::abs(y) <= 1.25F;
    }
};




// The main-thread time one slice of the initial load's piece commit may use before it hands the frame back (checked
// between pieces, so a slice runs at most this long plus one piece).
constexpr double commit_slice_ms = 8.0;

// One line per initial compose: what the model pins cost (and, with the release on, saved).
void report_compose_models(const scene::VfsAssetCache::ModelStats& stats, const bool release) {
    godot::UtilityFunctions::print("EAWR compose models: pin_release=", release ? "on" : "off",
        " calls=", static_cast<std::int64_t>(stats.calls), " hits=", static_cast<std::int64_t>(stats.hits),
        " misses=", static_cast<std::int64_t>(stats.misses), " unique_loads=", static_cast<std::int64_t>(stats.unique_loads),
        " cache_retained_bytes=", static_cast<std::int64_t>(stats.cache_retained_bytes),
        " cache_evictions=", static_cast<std::int64_t>(stats.cache_evictions),
        " pin_releases=", static_cast<std::int64_t>(stats.raw_pin_releases),
        " pins_released=", static_cast<std::int64_t>(stats.raw_pins_released),
        " release_refused=", static_cast<std::int64_t>(stats.raw_pin_release_refused));
}

// One line per initial compose: what the texture hold cost and what the budget cost in repeat decodes.
void report_compose_textures(const ComposeTextureCache::Stats& stats) {
    godot::UtilityFunctions::print("EAWR compose textures: budget_bytes=",
        static_cast<std::int64_t>(std::min(stats.budget_bytes,
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))),
        " peak_held_bytes=", static_cast<std::int64_t>(stats.peak_held_bytes),
        " held_bytes=", static_cast<std::int64_t>(stats.held_bytes),
        " decodes=", static_cast<std::int64_t>(stats.decodes), " hits=", static_cast<std::int64_t>(stats.hits),
        " evictions=", static_cast<std::int64_t>(stats.evictions), " redecodes=", static_cast<std::int64_t>(stats.redecodes),
        " redecodes_after_drain=", static_cast<std::int64_t>(stats.redecodes_after_drain),
        " redecodes_planned_later=", static_cast<std::int64_t>(stats.redecodes_planned_later),
        " reoffered=", static_cast<std::int64_t>(stats.reoffered));
}

// One line per initial compose with a model read-ahead.
void report_models_ahead(const scene::ModelPrefetchStats& stats) {
    std::ostringstream out;
    out << "readers=" << stats.readers << " readers_peak=" << stats.readers_peak << " planned=" << stats.planned
        << " decoded=" << stats.decoded << " served_ready=" << stats.served_ready << " served_inflight=" << stats.served_inflight
        << " served_unstarted=" << stats.served_unstarted << " unplanned=" << stats.unplanned << " unrequested=" << stats.unrequested
        << " skipped=" << stats.skipped << " window_bytes=" << stats.window_bytes << " held_bytes_peak=" << stats.held_bytes_peak;
    godot::UtilityFunctions::print(godot::String("EAWR compose model read-ahead: ") + godot::String::utf8(out.str().c_str()));
}
// One line per initial compose with a texture read-ahead: what the readers did and what the compose steps waited for.
void report_texture_prefetch(const scene::TexturePrefetchStats& stats) {
    std::ostringstream out;
    out << "readers=" << stats.readers << " readers_peak=" << stats.readers_peak << " planned=" << stats.planned
        << " decoded=" << stats.decoded << " failed=" << stats.failed << " served_ready=" << stats.served_ready
        << " served_inflight=" << stats.served_inflight << " served_unstarted=" << stats.served_unstarted
        << " unplanned=" << stats.unplanned << " unplanned_taken=" << stats.unplanned_taken << " unrequested=" << stats.unrequested << " skipped=" << stats.skipped
        << " window_bytes=" << stats.window_bytes << " held_bytes_peak=" << stats.held_bytes_peak
        << " reader_decode_ms=" << stats.reader_decode_ms << " wait_ms=" << stats.wait_ms
        << " chained=" << stats.chained << " chain_added_bytes=" << stats.chain_added_bytes << " chain_ms=" << stats.chain_ms
        << " chained_by_loader=" << stats.chained_by_loader;
    godot::UtilityFunctions::print(godot::String("EAWR compose texture prefetch: ") + godot::String::utf8(out.str().c_str()));
    MenuTimeline::note("menu_texture_prefetch", out.str());
}
} // namespace

struct SpacePopulation::ComposeBatch final {
    // The budget covers both ordinary and translated textures, including live arrivals.
    ComposeTextureCache textures;
    SurfaceTexturePlan planned_surfaces;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::string>> shader_waits;
    // The initial load's texture read-ahead; declared after `textures` so it is joined first when the batch goes.
    std::unique_ptr<scene::TexturePrefetch> prefetch;
    sim::AssetId next_asset{};
    // One visible submesh through its legacy selector with its authored
    // values; nullopt (recorded) when the renderer refuses it.
    // #427: a SHIELD submesh with its MeshShield.fx material and its three textures (BP-22).
    // Nullopt with `status` set when a texture does not resolve or the renderer refuses it.
    std::map<std::pair<std::string, std::uint32_t>, std::optional<SurfaceUpload>> shell_uploads;

    // Everything drawn: one upload (shared) at one source-basis matrix.
    struct Piece final {
        const SurfaceUpload* upload{};
        sim::math::Mat3x4 source{};
        std::optional<std::size_t> idle;    // index into idle_placements_
        std::optional<HardpointGate> gate;  // hardpoint art, drawn per its state
        std::optional<std::size_t> live;    // a live ship's piece (#80)
        sim::math::Mat3x4 local{sim::math::identity_matrix()};  // its frame in the ship's model space
        bool live_clip{};                   // posed by its ship's PlacedShip::clip (#81)
        bool shield{};                      // its ship's shield shell (#427)
        std::optional<bool> dome_upgraded{}; // LBS-12: that shell is a base shield's dome, in this colour
        std::optional<std::uint32_t> alternate{};
        bool cloak{};                       // its ship's STEALTH sub-object (WST-12)
        bool cloak_hidden{};                // hidden while its ship is cloaked (WST-12)
        bool cloak_shown{};                 // shown only then: a STEALTH surface with an ordinary effect
        std::optional<bool> blast_charged{};
        // GM-03: its team colour, set on its instance; the upload is colour-free.
        TeamColour colour{};
        bool colorizable{};
        std::string diagnostic_model{};
        render_categories::HullPart diagnostic_part{render_categories::HullPart::unclassified};
        std::optional<std::uint32_t> model_mesh{};
        std::int32_t skin_attachment{-1};
    };
    std::vector<Piece> pieces;
    // Keep each map placement together, including its attached art. Live slots have their own piece index.
    struct MapRange final { std::size_t decision, first, end; };
    std::vector<MapRange> map_ranges;
    // A one-ship scene has a fixed catalog, mount, mesh detail and domain for this load. The pose, colours and animation
    // are bound separately: a battle repeats every reserve type for each player at that player's own pose. (The pose is
    // part of the key only without Options::share_ship_builds.) Keep indices only across vector growth.
    using Appearance = std::tuple<std::string, std::array<std::uint32_t, 4>, bool, bool, bool, bool, bool, bool>;
    struct Layout final {
        std::size_t ship{};
        std::size_t first{};
        std::size_t hull_end{};
        std::size_t attachments_begin{};
        std::size_t end{};
        bool hull_ready{};
        bool attachments_ready{};
        std::vector<std::string> attachment_issues; // what the build could not attach: true of every ship of the type
    };
    std::map<Appearance, Layout> layouts;
    std::vector<Layout*> layout_by_ship;
    std::vector<std::optional<std::size_t>> ship_by_decision;
    std::size_t placement_issues{}; // attachment issues that name their placement or are logged for each ship
    [[nodiscard]] bool takes_build(const std::size_t decision) const {
        const auto ship = ship_by_decision[decision];
        const auto* layout = ship && *ship < layout_by_ship.size() ? layout_by_ship[*ship] : nullptr;
        return layout != nullptr && layout->ship != *ship;
    }

    void index_ships(const std::vector<std::optional<std::size_t>>& decisions, std::size_t count) {
        ship_by_decision.resize(count);
        for (std::size_t ship = 0; ship < decisions.size(); ++ship)
            if (decisions[ship]) ship_by_decision[*decisions[ship]] = ship;
    }

    // The same pieces for another ship, at its own transform `root`. False, and nothing added, when an attachment does not
    // compose there: the ship is then built like the first of its type.
    [[nodiscard]] bool bind_pieces(std::size_t first, std::size_t end, std::size_t ship, std::size_t decision, TeamColour colour,
                                   const sim::math::Mat3x4& root) {
        const std::size_t before = pieces.size();
        reserve_geometric(pieces, before + (end - first));
        // The pieces of one attachment follow each other and share its frame.
        std::optional<std::pair<sim::math::Mat3x4, sim::math::Mat3x4>> attached;
        for (; first < end; ++first) {
            Piece piece = pieces[first];
            piece.source = root;
            if (piece.gate && piece.gate->art == HardpointGate::Art::attached_model) {
                if (!attached || attached->first != piece.local) {
                    const auto placed = sim::math::compose(root, piece.local);
                    if (!placed) {
                        pieces.resize(before);
                        return false;
                    }
                    attached.emplace(piece.local, placed.value());
                }
                piece.source = attached->second;
            }
            piece.live = ship;
            if (piece.gate) piece.gate->decision = decision;
            if (piece.colorizable) piece.colour = colour;
            piece.idle.reset();
            piece.live_clip = false;
            pieces.push_back(std::move(piece));
        }
        return true;
    }
    std::map<std::size_t, animation::land_treads::Drive> treads;
    // A drawn surface the renderer refused: no piece, but its geometry still counts for its live unit's pick volume.
    struct UnuploadedBounds final {
        std::size_t live{};
        sim::math::Mat3x4 local{sim::math::identity_matrix()};
        std::array<float, 3> minimum{};
        std::array<float, 3> maximum{};
        bool hull{};
    };
    std::vector<UnuploadedBounds> unuploaded_bounds;
    SurfaceBindPoses surface_poses;
    // Keyed by model path, mesh and submesh: a model shared by placements or
    // hardpoints is uploaded once.
    std::map<std::tuple<std::string, std::uint32_t, std::uint32_t, TeamColour>, std::optional<SurfaceUpload>> uploads;
    // Menu-only. Pointers are into uploads (a node map), never the raw model pins
    // that the next ship releases. The actual pieces always belong to their ship.
    struct AttachmentSurface final {
        const SurfaceUpload* upload{};
        bool colorizable{};
    };
    struct AttachmentPlan final {
        std::map<std::string, std::string> paths;
        std::map<std::string, std::vector<AttachmentSurface>> surfaces;
        std::unique_ptr<scene::ModelPrefetch> readers;
        std::size_t reuses{};

        void offer(ComposeContext& context, const scene::SpacePlacementDecision& decision) {
            if (decision.role != scene::SpaceRole::drawn) return;
            for (const auto& attachment : decision.hardpoints) {
                if (!attachment.resolved || attachment.model.empty()) continue;
                auto [it, inserted] = paths.try_emplace(attachment.model);
                if (!inserted) continue;
                auto& path = it->second;
                path = probe_model(context.cache, attachment.model);
                if (!readers || path.empty()) continue;
                // Do not admit an oversized file to this speculative window.
                const auto record = context.filesystem.stat(path);
                if (record && record.value().size <= (4U << 20U)) readers->offer(path);
            }
        }
    };
    std::unique_ptr<AttachmentPlan> attachments;
    // A battle's initial load: the models the decisions after the current one will ask the store for, in that order. The
    // store keeps far less than a big mod's ships, so it is asked for the same files again here; without this the main
    // thread reads, parses and builds each of them itself.
    struct ModelsAhead final {
        static constexpr std::size_t decisions_ahead = 48;
        static constexpr unsigned reader_count = 4;
        std::unique_ptr<scene::ModelPrefetch> readers;
        std::map<std::string, std::string> paths; // an attached model's declared name -> its file
        std::size_t next{};                       // the first decision not yet offered
        std::string last_object;
        std::map<std::string, std::size_t> named;                 // a file -> the last decision that named it
        std::map<std::size_t, std::vector<std::string>> offered;  // a decision -> the files offered for it

        const std::string& path(ComposeContext& context, const std::string& declared) {
            const auto [found, inserted] = paths.try_emplace(declared);
            if (inserted) found->second = probe_model(context.cache, declared);
            return found->second;
        }
        // Decision `next`, whose placement is `placed`. A battle holds many copies of a ship, mostly in a row: only the
        // first asks for anything, and a model the last decisions named is still in the store.
        // `built`: an earlier ship's build is taken, so its attached models are not asked for again.
        void offer(ComposeContext& context, const scene::SpacePlacementDecision& decision, const scene::Placement& placed,
                   const bool built) {
            if (decision.role != scene::SpaceRole::drawn || placed.object_id == last_object) return;
            last_object = placed.object_id;
            const auto one = [this](const std::string& file) {
                if (file.empty()) return;
                const auto [found, inserted] = named.try_emplace(file, next);
                const bool recent = !inserted && next - found->second <= decisions_ahead;
                found->second = next;
                if (recent) return;
                readers->offer(file);
                offered[next].push_back(file);
            };
            one(placed.model_path);
            if (built) return;
            for (const auto& attachment : decision.hardpoints)
                if (attachment.resolved && !attachment.model.empty()) one(path(context, attachment.model));
        }
        // The decision is composed: what was offered for it and not asked for (a bone its model lacks) frees its place.
        void close(const std::size_t decision_index) {
            const auto found = offered.find(decision_index);
            if (found == offered.end()) return;
            for (const auto& file : found->second) readers->skipped(file);
            offered.erase(found);
        }
    };
    std::unique_ptr<ModelsAhead> models_ahead;
    std::map<std::string, std::optional<std::vector<animation::BonePose>>> bind_poses;
    std::optional<std::pair<std::size_t, std::size_t>> debug_piece_range;
    // Where commit_composed_pieces stopped when it ran out of its time budget: the next piece, the entity id it takes,
    // and what the pieces so far gave (the pick bounds of the unuploaded surfaces are grown once).
    struct CommitProgress final {
        std::size_t next_piece{};
        std::size_t next_map_range{};
        std::optional<MapObject> pending_camera_object;
        std::optional<sim::EntityId> entity;
        bool bounds_done{};
        float farthest{};
    };
    CommitProgress commit;
};

// One line over everything the initial compose made, before the renderer takes it: every placement with its transform,
// colour, detail level, surfaces with their materials, effects and issues, every hardpoint's art, every piece with its
// matrices, and every ship's bind bones, mesh names, turrets, damage stages and alternate meshes. Two runs of one start
// with equal lines composed the same scene.
void SpacePopulation::report_compose_digest(const ComposeBatch& batch) const {
    std::uint64_t digest = 14695981039346656037ULL;
    const auto number = [&](const std::uint64_t value) { digest = (digest ^ value) * 1099511628211ULL; digest ^= digest >> 32U; };
    const auto text = [&](const std::string& value) {
        number(value.size());
        for (const char character : value) number(static_cast<unsigned char>(character));
    };
    const auto matrix = [&](const sim::math::Mat3x4& value) {
        for (const auto& row : value.rows) for (const auto cell : row) number(static_cast<std::uint64_t>(cell.raw()));
    };
    const auto optional = [&](const auto& value) { number(value ? static_cast<std::uint64_t>(*value) + 1U : 0U); };
    const auto colour = [&](const TeamColour& value) { number(value ? 1U + (*value)[0] + 256U * (*value)[1] + 65536U * (*value)[2] : 0U); };
    for (const auto& decision : decisions_) {
        const auto& placement = scene_->placements[decision.scene_ordinal];
        number(static_cast<std::uint64_t>(decision.role)); number(decision.scene_ordinal);
        number(placement.entity_id); number(placement.record_ordinal);
        text(placement.object_id); text(placement.model_path);
        colour(placement.team_colour); text(placement.team_colour_status);
        if (placement.transform) {
            for (const auto raw : placement.transform->position_raw) number(static_cast<std::uint64_t>(raw));
            number(static_cast<std::uint64_t>(placement.transform->yaw_degrees_raw));
            matrix(placement.transform->matrix);
        }
        number(static_cast<std::uint64_t>(static_cast<std::int64_t>(placement.highest_lod)));
        number(static_cast<std::uint64_t>(placement.scale_raw)); text(placement.idle_animation);
        number(placement.surfaces.size());
        for (const auto& surface : placement.surfaces) {
            number(surface.mesh_index); number(surface.submesh_index); text(surface.mesh_name);
            text(surface.shader); text(surface.technique); text(surface.pass);
            number((surface.supported ? 1U : 0U) | (surface.effect_missing ? 2U : 0U) | (surface.translated ? 4U : 0U)
                | (surface.planet_effect ? 8U : 0U));
            for (const auto& texture : surface.textures) { text(texture.parameter); text(texture.resolved); }
        }
        number(placement.effects.size());
        for (const auto& effect : placement.effects) { text(effect.proxy_name); text(effect.resolved); number(effect.bone); }
        number(decision.drawn_surfaces.size()); number(decision.shadow_volume_surfaces);
        for (const auto surface : decision.drawn_surfaces) number(surface);
        for (const auto& decal : decision.damage_decals) {
            number(decal.surface); number(decal.hardpoint); number(decal.selected_lod ? 1U : 0U);
        }
        number(decision.hardpoints.size()); number(decision.missing.size());
        for (const auto& hardpoint : decision.hardpoints) {
            text(hardpoint.hardpoint); text(hardpoint.model); text(hardpoint.bone); text(hardpoint.damage_decal);
            text(hardpoint.damage_particles); text(hardpoint.engine_particles); text(hardpoint.attached_model);
            number((hardpoint.resolved ? 1U : 0U) | (hardpoint.hide_engine_particles_on_death ? 2U : 0U));
        }
        for (const auto& issue : decision.missing) text(issue);
    }
    for (const auto& piece : batch.pieces) {
        number(piece.upload->renderer_asset);
        matrix(piece.source); matrix(piece.local);
        optional(piece.idle); optional(piece.live); optional(piece.alternate); optional(piece.model_mesh); optional(piece.blast_charged);
        if (piece.gate) {
            number(piece.gate->decision + 1U); number(piece.gate->hardpoint); number(static_cast<std::uint64_t>(piece.gate->art));
            optional(piece.gate->bone);
        }
        number((piece.live_clip ? 1U : 0U) | (piece.shield ? 2U : 0U) | (piece.cloak ? 4U : 0U) | (piece.cloak_hidden ? 8U : 0U)
            | (piece.colorizable ? 16U : 0U) | (piece.cloak_shown ? 32U : 0U)
            | (piece.dome_upgraded ? (*piece.dome_upgraded ? 128U : 64U) : 0U));
        colour(piece.colour);
    }
    std::size_t turrets = 0;
    for (std::size_t ship = 0; ship < options_.placed_ships.size(); ++ship) {
        optional(live_decisions_[ship]); optional(live_models_[ship]);
        number((live_damage_stages_[ship] != 0 ? 1U : 0U) | (live_has_alternates_[ship] != 0 ? 2U : 0U)
            | (backdrop_ships_[ship] ? 4U : 0U));
        number(live_alternate_counts_[ship]); number(live_effect_alternates_[ship]);
        number(contact_bones_[ship].size());
        for (const auto& bone : contact_bones_[ship]) for (const float cell : bone.model_asset) number(std::bit_cast<std::uint32_t>(cell));
        if (live_mesh_names_[ship]) for (const auto& name : *live_mesh_names_[ship]) text(name);
        for (const auto& [hardpoint, turret] : hardpoint_turret_bindings_[ship]) {
            ++turrets;
            number(hardpoint); number(turret.turret); optional(turret.barrel); optional(turret.muzzle); optional(turret.idle);
            number(turret.parent_model ? 1U : 0U); number(turret.bind_bones.size());
            optional(turret.attachment_bone);
        }
    }
    std::size_t builds = 0;
    for (std::size_t ship = 0; ship < batch.layout_by_ship.size(); ++ship)
        if (batch.layout_by_ship[ship] == nullptr || batch.layout_by_ship[ship]->ship == ship) ++builds;
    std::ostringstream out;
    out << "EAWR compose digest: shared=" << (options_.share_ship_builds ? 1 : 0) << " digest=" << std::hex << digest << std::dec
        << " ships=" << options_.placed_ships.size() << " decisions=" << decisions_.size() << " pieces=" << batch.pieces.size()
        << " turrets=" << turrets << " unuploaded=" << batch.unuploaded_bounds.size() << " builds=" << builds;
    godot::UtilityFunctions::print(godot::String::utf8(out.str().c_str()));
}

void SpacePopulation::prepare_compose_slots(bool appending) {
    if (!appending) {
        bind_players_.clear();
        live_decisions_.clear(); hull_surface_assets_.clear(); live_models_.clear(); live_shown_.clear(); live_pieces_later_.clear();
        posed_ships_.clear(); posed_known_ = false;
        camera_objects_.clear();
        camera_faded_ships_.clear();
        model_mesh_names_.clear(); live_mesh_names_.clear(); live_script_hidden_meshes_.clear();
        land_treads_.clear();
        land_holster_bones_.clear();
        live_defend_.clear(); live_stealth_.clear(); live_blast_charging_.clear(); live_blast_charged_.clear();
        live_clips_.clear(); capture_clips_.clear(); land_clips_.clear(); land_attacks_.clear(); land_idle_.clear(); land_clip_bindings_.clear(); land_clip_stems_.clear(); live_clip_bindings_.clear(); turret_bindings_.clear(); live_alternate_clips_.clear(); live_retired_.clear();
        hardpoint_turret_bindings_.clear();
        parent_hardpoint_turret_bindings_.clear();
        base_power_clips_.clear();
        live_death_clone_.clear(); live_alternates_.clear(); live_alternate_counts_.clear();
        live_damage_stages_.clear(); live_alternate_fell_.clear(); live_has_alternates_.clear(); live_effect_alternates_.clear();
        live_bounds_.clear(); live_hull_bounds_.clear(); live_transforms_.clear(); backdrop_ships_.clear();
        hardpoint_states_.clear();
        shadow_receiving_ = shadow_variant_failures_ = 0;
    }
    live_decisions_.resize(options_.placed_ships.size(), std::nullopt);
    hull_surface_assets_.resize(options_.placed_ships.size(), {});
    live_models_.resize(options_.placed_ships.size(), std::nullopt);
    live_mesh_names_.resize(options_.placed_ships.size());
    live_script_hidden_meshes_.resize(options_.placed_ships.size());
    live_shown_.resize(options_.placed_ships.size(), !appending);
    live_pieces_later_.resize(options_.placed_ships.size(), false);
    live_defend_.resize(options_.placed_ships.size(), false);
    live_stealth_.resize(options_.placed_ships.size(), false);
    live_blast_charging_.resize(options_.placed_ships.size(), false);
    live_blast_charged_.resize(options_.placed_ships.size(), false);
    live_clips_.resize(options_.placed_ships.size(), std::nullopt);
    // Only land-motion placements own a clip table. On rollback discard any
    // removed rows so reusing their indices cannot revive old animations.
    if (land_clips_.size() > options_.placed_ships.size()) land_clips_.resize(options_.placed_ships.size());
    if (land_attacks_.size() > options_.placed_ships.size()) land_attacks_.resize(options_.placed_ships.size());
    if (land_idle_.size() > options_.placed_ships.size()) land_idle_.resize(options_.placed_ships.size());
    capture_clips_.erase(capture_clips_.lower_bound(options_.placed_ships.size()), capture_clips_.end());
    land_treads_.erase(land_treads_.lower_bound(options_.placed_ships.size()), land_treads_.end());
    land_holster_bones_.erase(land_holster_bones_.lower_bound(options_.placed_ships.size()), land_holster_bones_.end());
    base_power_clips_.erase(base_power_clips_.lower_bound(options_.placed_ships.size()), base_power_clips_.end());
    contact_bones_.resize(options_.placed_ships.size());
    turret_bindings_.resize(options_.placed_ships.size());
    hardpoint_turret_bindings_.resize(options_.placed_ships.size());
    parent_hardpoint_turret_bindings_.resize(options_.placed_ships.size());
    live_alternate_clips_.resize(options_.placed_ships.size(), std::nullopt);
    live_retired_.resize(options_.placed_ships.size(), false);
    live_death_clone_.resize(options_.placed_ships.size(), false);
    live_alternates_.resize(options_.placed_ships.size(), 0);
    live_alternate_counts_.resize(options_.placed_ships.size(), 0);
    live_damage_stages_.resize(options_.placed_ships.size(), 0);
    live_alternate_fell_.resize(options_.placed_ships.size(), 0);
    live_has_alternates_.resize(options_.placed_ships.size(), 0);
    live_effect_alternates_.resize(options_.placed_ships.size(), 0);
    live_bounds_.resize(options_.placed_ships.size(), std::nullopt);
    live_hull_bounds_.resize(options_.placed_ships.size(), std::nullopt);
    live_transforms_.resize(options_.placed_ships.size(), std::nullopt);
    backdrop_ships_.resize(options_.placed_ships.size(), false);
}

// #8799: one godot.log line for a live unit left without a drawn placement (see undrawn_live_log.hpp for the throttle).
void SpacePopulation::log_undrawn(const Options::PlacedShip& ship, const UndrawnRow row, const std::string& detail) {
    const char* kind = ship.projectile_slot ? "projectile slot" : ship.launch_slot ? "launch slot" : "unit";
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (const auto line = undrawn_log_.note(kind, row, ship.object_id, ship.live_entity, detail, now))
        godot::UtilityFunctions::print(godot::String::utf8(line->c_str()));
}

// One godot.log line per shader and model whose surfaces nothing draws (legacy #11430): the report names them too, but a
// player's run writes no report.
void SpacePopulation::log_unknown_shaders(const std::string& type, const std::string& model,
    const std::map<std::string, std::size_t>& surfaces) {
    for (const auto& [shader, count] : surfaces)
        if (const auto line = undrawn_log_.note_unknown_shader(shader, type, model, count))
            godot::UtilityFunctions::print(godot::String::utf8(line->c_str()));
}

void SpacePopulation::log_unknown_shaders(const scene::Placement& placement) {
    std::map<std::string, std::size_t> unknown;
    for (const scene::Surface& surface : placement.surfaces)
        if (!surface.supported
            && scene::is_dropped_on_objects(scene::shader_route(surface.shader, surface.effect_missing, surface.translated)))
            ++unknown[surface.shader];
    log_unknown_shaders(placement.object_id, placement.model_path, unknown);
}

namespace {
constexpr animation::IdlePlayback sword_spin_playback{
    .loop = true, .random_start = false, .rate = {sim::tactical::LandAttackProfile::sword_throw_rate, 1}};

// Where the scene builder places a composed ship.
template <typename PlacedShip>
[[nodiscard]] assets::Placement live_source(const PlacedShip& ship) {
    assets::Placement source;
    source.position = ship.position;
    source.orientation_degrees = assets::SourceVec3{0.0F, 0.0F, ship.yaw_degrees};
    source.orientation_status = assets::OrientationStatus::yaw_only;
    return source;
}
} // namespace

bool SpacePopulation::classify_arrival(ComposeContext& context, const std::size_t ship_index, ComposeBatch* initial) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    const data::Catalog& catalog = *options_.catalog;
    const auto& ship = options_.placed_ships[ship_index];
    live_death_clone_[ship_index] = ship.death_clone;
    if (scene::space_live_record_owner(ship.live_entity, options_.battle_start, environment_records)
        == scene::SpaceRecordOwner::environment) return true;
    // A land transport uses a live model slot without a simulation entity.
    const bool live = ship.live_entity != 0 || (ship.launch_slot && domain() == sim::tactical::BattleDomain::land);
    // Only the queued initial space load. A colour record depends on other placements.
    // Failed or undrawn variants never become templates. Each copy owns its full scene data.
    std::optional<ComposeBatch::Appearance> appearance;
    if (initial && live && domain() == sim::tactical::BattleDomain::space && !ship.land_motion && !ship.colour_record) {
        const auto bits = [](float value) { return std::bit_cast<std::uint32_t>(value); };
        const auto pose = options_.share_ship_builds ? std::array<std::uint32_t, 4>{}
            : std::array{bits(ship.position.x), bits(ship.position.y), bits(ship.position.z), bits(ship.yaw_degrees)};
        appearance.emplace(ship.object_id, pose, ship.construction, ship.placement_preview,
            ship.ability_proxy_owner, ship.projectile_slot, ship.stealth_shell, ship.defend_shell);
        const auto found = initial->layouts.find(*appearance);
        std::optional<scene::Transform> transform;
        if (found != initial->layouts.end()) {
            const auto& built = scene_->placements[decisions_[*live_decisions_[found->second.ship]].scene_ordinal];
            if (built.transform) transform = scene::transform_at(built, live_source(ship));
            if (!transform) appearance.reset(); // this pose takes the full path, and the type keeps its first build
        }
        if (transform) {
            initial->layout_by_ship[ship_index] = &found->second;
            const auto source = found->second.ship;
            auto decision = decisions_[*live_decisions_[source]];
            auto placed = scene_->placements[decision.scene_ordinal];
            placed.transform = *transform;
            placed.record_ordinal = static_cast<std::uint32_t>(map_placements_ + ship_index);
            placed.team_colour = ship.team_colour;
            placed.team_colour_status = ship.team_colour ? "live_session_owner" : "owner_absent";
            decision.scene_ordinal = placed.scene_ordinal = scene_->placements.size();
            placed.entity_id = static_cast<sim::EntityId>(placed.scene_ordinal + 1);
            live_decisions_[ship_index] = decisions_.size();
            live_models_[ship_index] = live_models_[source];
            live_damage_stages_[ship_index] = live_damage_stages_[source];
            live_has_alternates_[ship_index] = live_has_alternates_[source];
            live_alternate_counts_[ship_index] = live_alternate_counts_[source];
            live_effect_alternates_[ship_index] = live_effect_alternates_[source];
            backdrop_ships_[ship_index] = backdrop_ships_[source];
            log_unknown_shaders(placed);
            scene_->placements.push_back(std::move(placed));
            decisions_.push_back(std::move(decision));
            return true;
        }
    }
    // A land frame without fog can submit the initial composition before pose_live.
    if (ship.breakoff && domain() == sim::tactical::BattleDomain::land) live_shown_[ship_index] = false;
    const std::string live_name = "live unit " + std::to_string(ship.live_entity) + " (" + ship.object_id + ")";
    const data::Definition* definition = catalog.find(ship.object_id, data::Category::game_object);
    auto effective = catalog.resolve(ship.object_id, data::Category::game_object);
    if (live && (definition == nullptr || !effective)) {
        (ship.projectile_slot ? projectile_slots_undrawn_ : ship.launch_slot ? launch_slots_undrawn_ : live_undrawn_).push_back(live_name + ": not in the catalog");
        log_undrawn(ship, UndrawnRow::not_in_catalog, "not in the catalog");
        return true;
    }
    if (ship.projectile_slot && effective) {
        projectile_idle_playbacks_[ship.object_id] = declared_idle(scene::space_object_tags(effective.value()).idle).playback;
    }
    if (!live && (definition == nullptr || !effective || effective.value().type_name != "SpaceUnit")) {
        failure_ = "--eawr-space-place-at: " + ship.object_id + " is not a FoC SpaceUnit";
        return false;
    }
    assets::Map placed_map;
    placed_map.source = map.source;
    placed_map.kind = domain() == sim::tactical::BattleDomain::land ? assets::MapKind::land : assets::MapKind::space;
    assets::Placement source = live_source(ship);
    // Ownership was checked against the authored start above; the composed placement
    // has its own identity past the map's records. Record 0 for a ship placed by --eawr-space-place-at would be the map's
    // own record 0: where that is the planet, finish_classify took the ship for it and dropped the hull.
    source.key = {map.source, static_cast<std::uint32_t>(map_placements_ + ship_index)};
    source.type_crc = 0U; // A synthetic placement; the XML identity is explicit.
    source.type_resolution = assets::TypeResolution::unique;
    source.type_candidates.push_back({.logical_name = definition->id, .source = definition->root.source, .model_name = {}, .land_model_name = {}, .space_model_name = {}});
    placed_map.placements.push_back(std::move(source));
    scene::BuildInput placed_input = input;
    placed_input.extra_placements = nullptr; // a one-ship scene: the remains props belong to the map's scene only
    placed_input.map = &placed_map;
    placed_input.live_objects = live;
    auto placements = scene::build_placements(placed_input);
    if (placements.size() == 1) {
        // MM-17: no model path is a known model-free placement. A model that
        // is currently hidden or has no drawable surface still has a model identity.
        live_models_[ship_index] = !placements.front().model_path.empty();
    }
    if (placements.size() != 1
        || (!placements.front().composable()
            && !((ship.projectile_slot || ship.ability_proxy_owner || placements.front().particle_root)
                && scene::drawable_projectile_effects(placements.front())))) {
        if (live) {
            (ship.projectile_slot ? projectile_slots_undrawn_ : ship.launch_slot ? launch_slots_undrawn_ : live_undrawn_).push_back(live_name + ": no drawable FoC model");
            // A unit that names no model is model-free by design (a squadron container, a marker): only a named model that
            // cannot be drawn is worth a line. A model file that does not exist leaves no model path on the placement, so the
            // object's own Space_Model_Name decides.
            if (effective && (!effective.value().single_text("Space_Model_Name").empty()
                              || (live_models_[ship_index].has_value() && *live_models_[ship_index])))
                log_undrawn(ship, UndrawnRow::no_drawable_model, "no drawable FoC model");
            return true;
        }
        failure_ = "--eawr-space-place-at: " + ship.object_id + " has no drawable FoC model";
        return false;
    }
    scene::Placement placed = std::move(placements.front());
    // WLAB-56: the flying object loops its own spin in the model slot. Keep an ordinary
    // projectile's idle binding if the named model has no spin clip.
    if (ship.projectile_slot && domain() == sim::tactical::BattleDomain::land && effective
        && core::iequals(effective.value().single_text("Projectile_Category"), "LIGHT_SABER")) {
        const auto spin = animation::model_clip_paths(placed.model_path, animation::clip_types::sword_spin,
            [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); },
            effective.value().single_text("Land_Model_Anim_Override_Name"));
        if (!spin.empty()) {
            placed.idle_animation = spin.front();
            placed.idle_animation_status = "corpus_naming_observed";
            placed.idle_animation_provenance.tag = "SWORDSPIN";
            projectile_idle_playbacks_[ship.object_id] = sword_spin_playback;
        }
    }
    // WBS-01: a type with damage stages needs every alternate's meshes, as a construction child does. A space construction
    // child keeps its own effects (BP-77).
    live_damage_stages_[ship_index] = (domain() == sim::tactical::BattleDomain::land || !ship.construction) && effective
        && !effective.value().single_text("Land_Damage_Thresholds").empty();
    if (ship.construction || live_damage_stages_[ship_index]) {
        placed.surfaces = scene::construction_surfaces(cache.access(), placed.model_path);
        // WBS-03: effects count as well: a turret or a vehicle authors its damage stages as effects alone.
        const auto access = cache.access();
        const assets::Model* model = access.model ? access.model(placed.model_path) : nullptr;
        const auto highest = model != nullptr ? scene::highest_alternate(*model) : std::nullopt;
        live_has_alternates_[ship_index] = highest.has_value();
        live_alternate_counts_[ship_index] = highest.value_or(0U);
    }
    if (live_damage_stages_[ship_index]) {
        for (const auto& effect : placed.effects)
            if (const auto alternate = scene::mesh_alternate(effect.proxy_name); alternate && *alternate < 32U)
                live_effect_alternates_[ship_index] |= 1U << *alternate;
    }
    if (ship.placement_preview) placed.effects.clear(); // WR-12: preview clones never emit particles
    if (live) {
        placed.team_colour = ship.team_colour;
        placed.team_colour_status = ship.team_colour ? "live_session_owner" : "owner_absent";
        for (std::size_t index = 0; !ship.team_colour && ship.colour_record && index < scene_->placements.size(); ++index) {
            const scene::Placement& mapped = scene_->placements[index];
            if (mapped.record_ordinal != *ship.colour_record) continue;
            placed.team_colour = mapped.team_colour;
            placed.team_colour_status = mapped.team_colour_status;
        }
    }
    placed.scene_ordinal = scene_->placements.size();
    placed.entity_id = static_cast<sim::EntityId>(placed.scene_ordinal + 1);
    scene_->placements.push_back(std::move(placed));
    // BP-75: backdrop reporting is separate from the unit draw policy. The
    // background-scene pass, depth clear and far plane remain unimplemented.
    backdrop_ships_[ship_index] = scene::space_object_tags(effective.value()).background;
    auto decision = classify_composed_unit(scene_->placements.back(), effective.value(), resolve, ship.ability_proxy_owner, options_.mesh_detail, *placed_map.kind);
    decision.scene_ordinal = scene_->placements.size() - 1;
    if (decision.role != scene::SpaceRole::drawn) {
        if (live) {
            (ship.projectile_slot ? projectile_slots_undrawn_ : ship.launch_slot ? launch_slots_undrawn_ : live_undrawn_).push_back(live_name + ": " + std::string(scene::to_string(decision.role)));
            log_undrawn(ship, UndrawnRow::role_not_drawn, std::string("role ") + std::string(scene::to_string(decision.role)));
            scene_->placements.pop_back();
            return true;
        }
        failure_ = "--eawr-space-place-at: " + ship.object_id + " has no supported visible hull";
        return false;
    }
    if (live) live_decisions_[ship_index] = decisions_.size();
    if (appearance) {
        auto& layout = initial->layouts[std::move(*appearance)];
        layout.ship = ship_index;
        initial->layout_by_ship[ship_index] = &layout;
    }
    log_unknown_shaders(scene_->placements.back());
    decisions_.push_back(std::move(decision));
    return true;
}

bool SpacePopulation::finish_classify(ComposeContext& context, const std::size_t first_decision) {
    const auto& environment_records = context.environment_records;
    for (auto& decision : std::span(decisions_).subspan(first_decision)) {
        const auto record = scene_->placements[decision.scene_ordinal].record_ordinal;
        if (scene::space_record_owner(record, environment_records, options_.session_records)
            == scene::SpaceRecordOwner::environment) {
            decision.role = scene::SpaceRole::environment;
            decision.drawn_surfaces.clear();
            decision.hardpoints.clear();
            decision.damage_decals.clear();
            decision.missing.clear();
        }
    }

    return true;
}


bool SpacePopulation::classify_arrivals(ComposeContext& context, std::size_t first_ship, std::size_t first_decision) {
    for (std::size_t ship_index = first_ship; ship_index < options_.placed_ships.size(); ++ship_index) {
        if (!classify_arrival(context, ship_index)) return false;
    }
    return finish_classify(context, first_decision);
}

std::optional<std::size_t> SpacePopulation::bind_composed_idle(ComposeContext& context, ComposeBatch&,
    const scene::Placement& placement, const assets::Model& model) {
    const auto& filesystem = context.filesystem;
    auto& clip_bindings = idle_clip_bindings_;
    using ClipBinding = IdleClipBinding;
    if (placement.idle_animation_status != "corpus_naming_observed" || placement.idle_animation.empty()) {
        ++animation_status_["clip_absent"];
        static_hulls_[placement.object_id] = "clip_absent";
        return std::nullopt;
    }
    const auto key = std::make_pair(placement.model_path, placement.idle_animation);
    auto found = clip_bindings.find(key);
    if (found == clip_bindings.end()) {
        ClipBinding binding{std::nullopt, "bound"};
        auto decoded = assets::load_animation(filesystem, placement.idle_animation);
        if (!decoded) binding.status = "clip_decode_failed";
        else if (auto player = animation::Player::create(model, &decoded.value()); !player) {
            binding.status = "clip_binding_failed";
        } else if (!particles::map_owner_sample(player.value(), options_.animation_frames - 1U)) {
            binding.status = "clip_rate_unsupported";
        } else {
            binding.clip = clips_.size();
            clips_.push_back(std::make_shared<const animation::Player>(std::move(player.value())));
        }
        // Failures are not cached: a later arrival retries the create.
        if (!binding.clip) {
            ++animation_status_[binding.status];
            static_hulls_[placement.object_id] = binding.status;
            return std::nullopt;
        }
        found = clip_bindings.emplace(key, std::move(binding)).first;
    }
    ++animation_status_[found->second.status];
    bound_idle_hulls_[placement.object_id] = placement.idle_animation;
    return found->second.clip;
}

// WBP-55: a type with a Faction_Anim_Subindex table loops its owner's idle variant and, while it changes hands, a
// transition variant; bind them all so the frame can switch between them.
bool SpacePopulation::bind_capture_point_clips(ComposeContext& context, const std::size_t ship,
    const scene::Placement& placement, const assets::Model& model) {
    const auto object = context.resolve(placement.object_id, data::Category::game_object);
    if (!object) return false;
    CapturePointClips set;
    // A resolved object keeps one occurrence of this tag, so read the rows from its definitions: the most derived
    // one that authors the table.
    for (const std::string& id : object->chain) {
        const data::Definition* layer = context.input.catalog == nullptr
            ? nullptr : context.input.catalog->find(id, data::Category::game_object);
        if (layer == nullptr) continue;
        for (const data::XmlNode& node : layer->root.children) {
            if (!core::iequals(node.name, "Faction_Anim_Subindex")) continue;
            std::string_view text = node.raw_text;
            const auto next = [&]() -> std::string_view {
                constexpr std::string_view separators = ", \t\r\n";
                const auto first = text.find_first_not_of(separators);
                if (first == std::string_view::npos) return {};
                text.remove_prefix(first);
                const auto token = text.substr(0, text.find_first_of(separators));
                text.remove_prefix(token.size());
                return token;
            };
            const auto faction = next();
            const auto number = next();
            std::uint32_t index{};
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), index);
            if (!faction.empty() && parsed.ec == std::errc{}) set.factions.emplace_back(faction, index);
        }
        if (!set.factions.empty()) break;
    }
    if (set.factions.empty()) return false;
    const auto* override_tag = object->value(domain() == sim::tactical::BattleDomain::land
        ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name");
    const std::string override_name = override_tag
        ? std::string(core::trim_view(override_tag->value.raw_text, core::xml_whitespace)) : std::string{};
    const auto exists = [&](const std::string& path) { return static_cast<bool>(context.filesystem.stat(path)); };
    const auto bind = [&](const std::size_t type) {
        std::vector<std::shared_ptr<const animation::Player>> bank;
        for (const auto& path : animation::model_clip_paths(placement.model_path, type, exists, override_name)) {
            const auto bound = bind_composed_clip(context, placement, model, path, false);
            bank.push_back(bound ? clips_[*bound] : nullptr);
        }
        return bank;
    };
    set.idle = bind(animation::clip_types::idle);
    if (std::none_of(set.idle.begin(), set.idle.end(), [](const auto& clip) { return clip != nullptr; })) return false;
    set.transition = bind(animation::clip_types::transition);
    capture_clips_.insert_or_assign(ship, std::move(set));
    return true;
}

bool SpacePopulation::bind_base_power_clips(ComposeContext& context, const std::size_t ship,
    const scene::Placement& placement, const assets::Model& model) {
    const auto& slot = options_.placed_ships[ship];
    if (slot.death_clone || slot.projectile_slot || slot.placement_preview) return false;
    const auto object = context.resolve(placement.object_id, data::Category::game_object);
    if (!object) return false;
    const auto text = [&](const std::string_view tag) {
        const auto* value = object->value(tag);
        return value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
    };
    const bool power = !slot.land_motion && data::retail::boolean(text("Requires_Base_Power")).value_or(false);
    const bool shield = domain() == sim::tactical::BattleDomain::land && !slot.construction
        && live::has_base_shield_dome(text("Behavior"), text("LandBehavior"), text("Base_Shield_Always_Off"));
    if (!power && !shield) return false;
    const auto* override_tag = object->value(domain() == sim::tactical::BattleDomain::land
        ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name");
    const std::string override_name = override_tag
        ? std::string(core::trim_view(override_tag->value.raw_text, core::xml_whitespace)) : std::string{};
    const auto exists = [&](const std::string& path) { return static_cast<bool>(context.filesystem.stat(path)); };
    const auto bind = [&](const std::size_t type) -> std::shared_ptr<const animation::Player> {
        const auto paths = animation::model_clip_paths(placement.model_path, type, exists, override_name);
        const auto bound = paths.empty() ? std::nullopt : bind_composed_clip(context, placement, model, paths.front());
        return bound ? clips_[*bound] : nullptr;
    };
    BasePowerClipSet set;
    if (power) {
        set.down = bind(animation::clip_types::power_down);
        set.up = bind(animation::clip_types::power_up);
    }
    if (shield) {
        const auto on = animation::clip_type_index(text("Shield_On_Anim"));
        const auto off = animation::clip_type_index(text("Shield_Off_Anim"));
        if (on && off) {
            set.shield_on = bind(*on);
            set.shield_off = bind(*off);
        }
    }
    if (!set.down && !set.up && !set.shield_on && !set.shield_off) return false;
    base_power_clips_.insert_or_assign(ship, std::move(set));
    return true;
}

// #81: a live ship's own clip (a death clone's DIE clip), bound like an
// idle clip but posed by pose_live_clips() on the live session's clock.
std::optional<std::size_t> SpacePopulation::bind_composed_clip(ComposeContext& context,
    const scene::Placement& placement, const assets::Model& model, const std::string& path, const bool deployment) {
    const auto& filesystem = context.filesystem;
    const std::string key = placement.object_id + " " + path;
    // A Player is immutable after create() and the same model path with the same clip file always makes the same one, so
    // every placed ship of a type shares one (#3858: a Player per ship held ~0.5 GB of copied keyframe tracks in a TR battle).
    // The key is the two paths and the rate rule; failures are not cached, so a later ship retries like before.
    const auto shared_key = std::make_tuple(placement.model_path, path, deployment);
    if (const auto shared = live_clip_bindings_.find(shared_key); shared != live_clip_bindings_.end()) {
        live_clip_status_[key] = shared->second.status;
        const auto clip = clips_.size();
        clips_.push_back(shared->second.player);
        return clip;
    }
    std::optional<std::size_t> clip;
    std::string status = "bound";
    auto decoded = assets::load_animation(filesystem, path);
    if (!decoded) status = "clip_decode_failed: " + core::format_diagnostic(decoded.error());
    else if (auto player = animation::Player::create(model, &decoded.value()); !player) {
        status = "clip_binding_failed: " + core::format_diagnostic(player.error());
    } else if (const float rate = player.value().frames_per_second();
               !deployment && (!(rate >= 1.0F) || std::floor(rate) != rate)) {
        // Deployment samples an explicit position from the mounted clock, including fractional FPS.
        status = "clip_rate_unsupported";
    } else {
        clip = clips_.size();
        clips_.push_back(std::make_shared<const animation::Player>(std::move(player.value())));
    }
    live_clip_status_[key] = status;
    if (clip) live_clip_bindings_.emplace(shared_key, LiveClipBinding{clips_[*clip], status});
    return clip;
}

const SpacePopulation::SurfaceUpload* SpacePopulation::upload_composed_surface(ComposeContext& context,
    ComposeBatch& batch, const std::string& path, std::uint32_t mesh_index,
    std::uint32_t submesh_index, const scene::LegacySelector& selector, const std::string& texture_path) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& uploads = batch.uploads;
    auto& textures = batch.textures;
    auto& next_asset = batch.next_asset;
    // GM-03: one upload per surface for every team colour; the colour is per instance.
    const auto key = std::make_tuple(path, mesh_index, submesh_index, TeamColour{});
    auto found = uploads.find(key);
    if (found == uploads.end()) {
        found = uploads.emplace(key, upload_surface(renderer, filesystem, cache, textures, batch.surface_poses,
            next_asset, path, mesh_index, submesh_index, selector, texture_path, TeamColour{},
            path + " mesh " + std::to_string(mesh_index) + " submesh " + std::to_string(submesh_index))).first;
    }
    return found->second ? &*found->second : nullptr;
}

const SpacePopulation::SurfaceUpload* SpacePopulation::upload_composed_planet_surface(ComposeContext& context,
    ComposeBatch& batch, const std::string& path, std::uint32_t mesh_index, std::uint32_t submesh_index,
    const std::span<const scene::TextureBinding> resolved, std::string& skipped) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& uploads = batch.uploads;
    // The same key as upload_composed_surface: a surface is one or the other, so the two never share an entry.
    const auto key = std::make_tuple(path, mesh_index, submesh_index, TeamColour{});
    auto found = uploads.find(key);
    if (found == uploads.end()) {
        auto uploaded = upload_planet_surface(renderer, filesystem, cache, batch.textures, batch.next_asset, path,
            mesh_index, submesh_index, resolved,
            path + " mesh " + std::to_string(mesh_index) + " submesh " + std::to_string(submesh_index), skipped);
        // A refused plan is not cached: it is cheap to repeat and its reason belongs to every surface that asks.
        if (!uploaded && !skipped.empty()) return nullptr;
        found = uploads.emplace(key, std::move(uploaded)).first;
    }
    return found->second ? &*found->second : nullptr;
}

void SpacePopulation::count_files(ComposeContext& context, FileCount& count, const std::size_t first, const std::size_t last) {
    const auto size_of = [&](const std::string& path) -> std::uint64_t {
        const auto file = context.filesystem.stat(path);
        return file ? file.value().size : 0;
    };
    // The files an upload of the surface asks for: those its material samples, not every texture the model names for it. A
    // translated effect can also sample a default of its own (plan_shader_sampler).
    const auto sampled = [&](const scene::Surface& drawn) {
        std::vector<std::string> paths;
        const auto* selector = scene::material_selector(drawn);
        const bool all = drawn.planet_effect || (!drawn.translated && selector == nullptr);
        std::vector<std::string_view> names{"BaseTexture"};
        if (selector != nullptr) for (const SampledBinding& slot : sampled_bindings(*selector)) names.emplace_back(slot.name);
        for (const scene::TextureBinding& binding : drawn.textures)
            if (all || std::any_of(names.begin(), names.end(), [&](const std::string_view name) { return ieq(binding.parameter, name); }))
                paths.push_back(binding.resolved);
        if (context.renderer.shader_translation_enabled())
            context.renderer.visit_shader_samplers(drawn.shader, [&](const std::string_view parameter, const std::string_view declared) {
                paths.push_back(ComposeTextureCache::shader_file(context.filesystem, drawn.textures, parameter, declared));
            });
        return paths;
    };
    for (std::size_t index = first; index < std::min(last, decisions_.size()); ++index) {
        const scene::SpacePlacementDecision& decision = decisions_[index];
        if (decision.role != scene::SpaceRole::drawn) continue;
        const scene::Placement& placement = scene_->placements[decision.scene_ordinal];
        // Ships of one type with one model need the same files. Two types can share a model and mount different ones.
        if (!count.types.emplace(core::to_lower(decision.object_id), core::to_lower(placement.model_path)).second) continue;
        const auto model = core::to_lower(placement.model_path);
        if (count.models.insert(model).second) ++count.files.models;
        // The textures of what is mounted on a ship are known only when its model is read: they are not in the sum.
        for (const auto& attachment : decision.hardpoints)
            if (!attachment.model.empty())
                if (const auto path = probe_model(context.cache, attachment.model); !path.empty())
                    if (const auto [entry, added] = count.mounted.try_emplace(core::to_lower(path)); added) entry->second = size_of(path);
        const auto surface = [&](const std::size_t which) {
            const scene::Surface& drawn = placement.surfaces[which];
            if (!count.surfaces.emplace(model, which).second) return;
            // With the stream of binormals, which some materials do without: the most it can be.
            count.files.model_bytes += surface_gpu_bytes(drawn.vertices, drawn.indices, drawn.skinned, true);
            for (const std::string& path : sampled(drawn)) {
                if (path.empty() || !count.textures.insert(core::to_lower(path)).second) continue;
                const auto bytes = size_of(path);
                if (bytes == 0) continue;
                count.files.texture_bytes += texture_card_bytes(path, bytes);
                ++count.files.textures;
            }
        };
        for (const std::size_t which : decision.drawn_surfaces) surface(which);
        for (const auto& decal : decision.damage_decals) if (decal.selected_lod) surface(decal.surface); // as the upload does
    }
}

void SpacePopulation::start_texture_prefetch(ComposeContext& context, ComposeBatch& batch) {
    begin_texture_prefetch(context, batch);
    offer_texture_prefetch(context, batch, 0, decisions_.size());
}

void SpacePopulation::begin_texture_prefetch(ComposeContext& context, ComposeBatch& batch) {
    if (!scene_) return;
    batch.index_ships(live_decisions_, decisions_.size());
    scene::TexturePrefetchOptions prefetch_options;
    prefetch_options.fixed_readers = options_.texture_prefetch_readers;
    prefetch_options.solid_state = options_.texture_prefetch_solid_state;
    // The compose cache hands back a texture it evicted before a later planned use (compose_texture_cache.hpp).
    prefetch_options.reoffer_taken = true;
    batch.prefetch = std::make_unique<scene::TexturePrefetch>(context.filesystem, prefetch_options);
    batch.textures.set_prefetch(batch.prefetch.get());
}

void SpacePopulation::offer_texture_prefetch(ComposeContext& context, ComposeBatch& batch,
    const std::size_t first, const std::size_t last) {
    if (!scene_ || !batch.prefetch) return;
    // The order the compose steps ask in: decisions in order, then each decision's drawn surfaces in order (the
    // prewarm unit of every surface decodes its base texture first). The same texture rule as compose_hull_pieces.
    for (std::size_t decision_index = first; decision_index < std::min(last, decisions_.size()); ++decision_index) {
        const scene::SpacePlacementDecision& decision = decisions_[decision_index];
        if (decision.role != scene::SpaceRole::drawn) continue;
        const scene::Placement& placement = scene_->placements[decision.scene_ordinal];
        const auto ship = batch.ship_by_decision[decision_index];
        const bool cloak_ship = ship && options_.placed_ships[*ship].stealth_shell;
        const auto offer = [&](const std::string& path, const scene::TextureProcessing processing) {
            batch.textures.plan_use(path, processing, decision_index);
            batch.prefetch->offer(path, decision_index, processing);
        };
        for (const std::size_t index : decision.drawn_surfaces) {
            const scene::Surface& surface = placement.surfaces[index];
            if (!batch.planned_surfaces.needs_textures(placement.model_path, surface, cloak_ship)) continue;
            std::string texture_path;
            for (const scene::TextureBinding& binding : surface.textures) {
                if (ieq(binding.parameter, "BaseTexture")) texture_path = binding.resolved;
            }
            const scene::LegacySelector* const selector = scene::material_selector(surface);
            // The planet material's textures take the plain colour chain, as every environment texture does.
            const scene::TextureProcessing processing = surface.planet_effect ? scene::TextureProcessing::colour_mip_chain
                : selector != nullptr ? space_base_processing_for(*selector) : scene::TextureProcessing::none;
            offer(texture_path, processing);
            if (surface.planet_effect) {
                for (const scene::TextureBinding& binding : surface.textures)
                    if (!ieq(binding.parameter, "BaseTexture") && !binding.resolved.empty())
                        offer(binding.resolved, scene::TextureProcessing::colour_mip_chain);
            }
            // The same material's other sampled bindings (normal maps, gloss, specular, wave, distortion, cloud), asked for
            // by upload_surface as family textures.
            if (selector != nullptr) {
                for (const SampledBinding& slot : sampled_bindings(*selector)) {
                    for (const scene::TextureBinding& binding : surface.textures)
                        if (ieq(binding.parameter, slot.name) && !binding.resolved.empty())
                            offer(binding.resolved, binding_processing_for(slot.normal));
                }
            }
            // The hand material is still built for fallback. Ask the same admitted programs
            // as the upload about any other samplers, including defaults absent from the model.
            if (context.renderer.shader_translation_enabled()) {
                context.renderer.visit_shader_samplers(surface.shader, [&](std::string_view parameter, std::string_view name) {
                    auto path = batch.textures.plan_shader_sampler(context.filesystem, surface.textures,
                        parameter, name, decision_index);
                    if (!path.empty()) batch.shader_waits[{decision_index, index}].push_back(std::move(path));
                });
            }
        }
    }
    if (last >= decisions_.size()) batch.planned_surfaces.clear();
}

bool SpacePopulation::prewarm_composed_texture_waits(ComposeBatch& batch, const std::string& path,
    std::uint32_t mesh_index, std::uint32_t submesh_index, const scene::LegacySelector& selector,
    const std::string& texture_path) {
    // The conditions of prewarm_composed_texture: where it would not decode, it does not wait either.
    if (texture_path.empty() || selector.program == scene::missing_effect_selector().program) return false;
    if (batch.uploads.find(std::make_tuple(path, mesh_index, submesh_index, TeamColour{})) != batch.uploads.end()) return false;
    return batch.textures.would_wait(texture_path, space_base_processing_for(selector));
}

void SpacePopulation::prewarm_composed_texture(ComposeContext& context, ComposeBatch& batch, const std::string& path,
    std::uint32_t mesh_index, std::uint32_t submesh_index, const scene::LegacySelector& selector,
    const std::string& texture_path) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    // The same conditions under which upload_surface decodes the base texture, so the cache sees the same requests.
    if (texture_path.empty() || selector.program == scene::missing_effect_selector().program) return;
    if (batch.uploads.find(std::make_tuple(path, mesh_index, submesh_index, TeamColour{})) != batch.uploads.end()) return;
    // The decision's first step pinned this model with cache.model() (Cursor::model, raw_models_), and release_raw_pins()
    // only runs at the next decision's first step, so even under a finite load budget the entry is alive here and this
    // lookup is a hit; the discarded shared_ptr costs no extra decode or memory.
    if (!cache.shared_model(path)) return;
    core::load_profile::Scope scope(core::load_profile::Phase::surface_texture_prepare);
    if (MenuTimeline::enabled()) MenuTimeline::detail_add("prewarm texture " + texture_path);
    const scene::TextureProcessing processing = space_base_processing_for(selector);
    static_cast<void>(batch.textures.get(batch.textures.adapter_key(texture_path, processing), [&]() -> std::optional<assets::Texture> {
        auto decoded = batch.textures.decode(filesystem, texture_path, processing);
        return decoded ? std::move(decoded.value()) : report_missing_texture(texture_path);
    }));
}

// Retail starts a created object's Idle_Anim_00 at Idle_Anim_00_Rate_Mod
// from a random frame, looping when Loop_Idle_Anim_00 is set (#145). The
// random frame is taken from the placement's identity, so captures repeat.
IdlePlacement SpacePopulation::composed_idle_placement(ComposeContext& context, const scene::Placement& placement,
    std::size_t clip) {
    const auto& resolve = context.resolve;
    IdlePlacement idle{.clip = clip};
    if (auto object = resolve(placement.object_id, data::Category::game_object)) {
        const DeclaredIdle declared = declared_idle(domain() == sim::tactical::BattleDomain::land
            ? scene::idle_tags(*object, assets::MapKind::land) : scene::space_object_tags(*object).idle);
        idle.playback = declared.playback;
        if (declared.rejected_rate) idle_rate_rejected_[placement.object_id] = *declared.rejected_rate;
    }
    if (placement.idle_animation_provenance.tag == "SWORDSPIN") {
        idle.playback = sword_spin_playback;
        idle.start_frame = 0;
    } else idle.start_frame = placement_start_frame(placement, clips_[clip]->playable_frames());
    idle_playbacks_[placement.object_id] = idle.playback;
    return idle;
}

void SpacePopulation::keep_unuploaded_bounds(ComposeBatch& batch, scene::VfsAssetCache& cache,
    const std::string_view model_path, const std::uint32_t mesh_index, const std::uint32_t submesh_index,
    const std::optional<std::size_t>& live_ship, const sim::math::Mat3x4& local, const bool hull) {
    if (!live_ship) return;
    // The surface's own load steps may run after the cache dropped its raw model pointers: take a held copy, as the upload does.
    const auto loaded = cache.shared_model(model_path);
    if (!loaded) return;
    const SurfaceUpload extent = measure_surface(loaded.value(), mesh_index, submesh_index, &batch.surface_poses);
    if (extent.minimum[0] > extent.maximum[0]) return;  // a surface with no vertices has no extent
    batch.unuploaded_bounds.push_back({*live_ship, local, extent.minimum, extent.maximum, hull});
}

void SpacePopulation::compose_hull_pieces(ComposeContext& context, ComposeBatch& batch,
    scene::SpacePlacementDecision& decision, std::size_t decision_index, const scene::Placement& placement,
    const assets::Model* model, const std::optional<std::size_t>& live_ship,
    const std::optional<std::array<std::uint8_t, 3>>& colour, bool cloak_ship, const EnqueueLoadStep* split,
    std::shared_ptr<void> keepalive) {
    // One unit = one surface upload, in the order the inline loop ran them. With `split` the units become load steps
    // (inserted before the caller's continuation), so the upload order, asset ids and results are unchanged and a
    // frame can run between surfaces; without it they run here at once.
    struct Plan final {
        std::vector<std::size_t> diagnostic_turret_roots;
        bool diagnostic_roots_complete{true};
        scene::HardpointOwnerArt owner_art;
        std::vector<std::function<void()>> units;
        // By unit index: true while the unit would wait for a texture a reader is decoding. The unit's step then lets a
        // frame pass and asks again (the decode ends by itself), so the frame is not held for the reader.
        std::map<std::size_t, std::function<bool()>> waits;
    };
    auto plan = std::make_shared<Plan>();
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& pieces = batch.pieces;
    auto& diagnostic_turret_roots = plan->diagnostic_turret_roots;
    bool& diagnostic_roots_complete = plan->diagnostic_roots_complete;
    if (live_ship) {
        auto& names = model_mesh_names_[placement.model_path];
        if (!names) {
            auto made = std::make_shared<std::vector<std::string>>();
            made->reserve(model->meshes.size());
            for (const auto& mesh : model->meshes) made->push_back(mesh.name);
            names = std::move(made);
        }
        live_mesh_names_[*live_ship] = names;
        live_script_hidden_meshes_[*live_ship].clear();
    }
    if (render_categories::ablation != "off") {
        const auto add_roots = [&](const auto& definition) {
            if (!definition) { diagnostic_roots_complete = false; return; }
            for (const auto tag : {"Turret_Bone_Name", "Barrel_Bone_Name"}) {
                const auto* value = definition->value(tag);
                const auto name = value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
                if (name.empty()) continue;
                const auto found = std::find_if(model->bones.begin(), model->bones.end(),
                    [&](const auto& bone) { return ieq(bone.name, name); });
                if (found == model->bones.end()) diagnostic_roots_complete = false;
                else diagnostic_turret_roots.push_back(static_cast<std::size_t>(found - model->bones.begin()));
            }
        };
        add_roots(resolve(placement.object_id, data::Category::game_object));
        for (const auto& hardpoint : decision.hardpoints)
            if (hardpoint.model.empty()) add_roots(resolve(hardpoint.hardpoint, data::Category::hardpoint));
    }
    // `live_ship` and `colour` are held by reference: in split mode they refer to the decision's Cursor, which the
    // shell step (the decision's last step) still holds, so it outlives every unit. Inline they are the caller's.
    // `plan` is deliberately not captured here or by the unit lambdas: plan->units holds them, so a capture would be a
    // self-cycle. The step closures keep `plan` alive in split mode; the local shared_ptr does in inline mode.
    const auto add_surface = [&, cloak_ship, model](const std::size_t index, const std::optional<HardpointGate> gate) {
        const scene::Surface& surface = placement.surfaces[index];
        // WST-12: a STEALTH sub-object with a shield effect is drawn only as the cloak below.
        if (cloak_ship && cloak_shell_surface(surface.mesh_name, surface.shader)) return;
        std::string texture_path;
        for (const scene::TextureBinding& binding : surface.textures) {
            if (ieq(binding.parameter, "BaseTexture")) texture_path = binding.resolved;
        }
        std::string planet_skipped;
        const SurfaceUpload* upload = surface.planet_effect
            ? upload_composed_planet_surface(context, batch, placement.model_path, surface.mesh_index,
                  surface.submesh_index, surface.textures, planet_skipped)
            : upload_composed_surface(context, batch, placement.model_path, surface.mesh_index,
                  surface.submesh_index, *scene::material_selector(surface), texture_path);
        if (upload != nullptr) {
            pieces.push_back({upload, placement.transform->matrix, std::nullopt, gate, live_ship,
                              sim::math::identity_matrix()});
            pieces.back().model_mesh = surface.mesh_index;
            const auto& mesh = model->meshes.at(surface.mesh_index);
            if (mesh.bone > 0 && !mesh.submeshes.at(surface.submesh_index).skin_bones.empty())
                pieces.back().skin_attachment = mesh.bone;
            if (live_ship && !gate && !surface.effect_missing && !texture_path.empty()
                && domain() == sim::tactical::BattleDomain::land && options_.placed_ships[*live_ship].land_motion
                && !options_.placed_ships[*live_ship].death_clone && animation::land_treads::tread_mesh(surface.mesh_name)
                && !renderer.translated_asset(upload->renderer_asset)) {
                const auto& bones = contact_bones_[*live_ship];
                const auto definition = resolve(placement.object_id, data::Category::game_object);
                if (definition && mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < bones.size()
                    && (animation::land_treads::enabled(definition->single_text("LandBehavior"))
                        || animation::land_treads::enabled(definition->single_text("Behavior")))) {
                    if (const auto drive = animation::land_treads::bind(mesh.submeshes.at(surface.submesh_index),
                            bones[static_cast<std::size_t>(mesh.bone)].model_asset, definition->single_text("Tread_Scroll_Rate")))
                        batch.treads.emplace(pieces.size() - 1, *drive);
                }
            }
            if (render_categories::ablation != "off") {
                pieces.back().diagnostic_part = render_categories::hull_part(mesh, mesh.submeshes.at(surface.submesh_index),
                    model->bones, diagnostic_turret_roots, diagnostic_roots_complete);
            }
            // A translated program takes the team colour when it declares the Colorization parameter (no effect-name list).
            if (!surface.effect_missing
                && (scene::colorizes(surface.shader) || context.renderer.translated_colorizes(upload->renderer_asset))) {
                pieces.back().colorizable = true;
                pieces.back().colour = colour;
            }
            pieces.back().cloak_hidden = cloak_ship && cloak_switches(surface.mesh_name, cloak_base_mesh_name);
            pieces.back().cloak_shown = cloak_ship && cloak_switches(surface.mesh_name, stealth_mesh_name);
            if (ieq(surface.mesh_name, "buildup") || ieq(surface.mesh_name, "charged")) {
                pieces.back().blast_charged = ieq(surface.mesh_name, "charged");
            }
            if (live_ship && (options_.placed_ships[*live_ship].construction || live_damage_stages_[*live_ship])) {
                pieces.back().alternate = scene::mesh_alternate(surface.mesh_name);
            }
        }
        else if (!planet_skipped.empty()) {
            // The environment planet adapter refused this surface (an unexpected field, vertex format or texture): it
            // stays undrawn and reported, like any surface the scene has no material for. A mod's planet-shaded unit
            // must not stop the battle from loading.
            decision.missing.push_back("placement " + std::to_string(decision.scene_ordinal) + " (" + decision.object_id
                + ") surface " + std::to_string(index) + " planet_material_skipped " + planet_skipped);
            keep_unuploaded_bounds(batch, cache, placement.model_path, surface.mesh_index, surface.submesh_index,
                live_ship, sim::math::identity_matrix(), !gate);
        }
        else {
            const std::string where = "placement " + std::to_string(decision.scene_ordinal) + " ("
                + decision.object_id + ") surface " + std::to_string(index);
            decision.missing.push_back(where + " upload_failed " + surface.shader);
            // Only what is drawn changes: the unit keeps the pick volume its model's geometry gives it.
            keep_unuploaded_bounds(batch, cache, placement.model_path, surface.mesh_index, surface.submesh_index,
                live_ship, sim::math::identity_matrix(), !gate);
        }
    };
    // In split mode each surface's base texture is decoded by its own unit first (the upload unit then hits the cache),
    // so a slow decode and the renderer upload no longer share one load step.
    const auto prewarm = [&, cloak_ship](const std::size_t index) {
        const scene::Surface& surface = placement.surfaces[index];
        if (cloak_ship && cloak_shell_surface(surface.mesh_name, surface.shader)) return;
        std::string texture_path;
        for (const scene::TextureBinding& binding : surface.textures) {
            if (ieq(binding.parameter, "BaseTexture")) texture_path = binding.resolved;
        }
        // The planet material's textures are decoded by its own upload (the read-ahead already holds them).
        if (surface.planet_effect) return;
        prewarm_composed_texture(context, batch, placement.model_path, surface.mesh_index, surface.submesh_index,
            *scene::material_selector(surface), texture_path);
    };
    const auto prewarm_waits = [&, cloak_ship](const std::size_t index) -> bool {
        const scene::Surface& surface = placement.surfaces[index];
        if (cloak_ship && cloak_shell_surface(surface.mesh_name, surface.shader)) return false;
        if (surface.planet_effect) return false;
        std::string texture_path;
        for (const scene::TextureBinding& binding : surface.textures) {
            if (ieq(binding.parameter, "BaseTexture")) texture_path = binding.resolved;
        }
        return prewarm_composed_texture_waits(batch, placement.model_path, surface.mesh_index, surface.submesh_index,
            *scene::material_selector(surface), texture_path);
    };
    // The surface's other sampled textures (normal, gloss, specular...): upload_surface asks for them as family textures, so
    // its unit is deferred by frames while a reader is still decoding one of them, as the prewarm unit is for the base.
    const auto family_waits = [&, cloak_ship, decision_index](const std::size_t index) -> bool {
        if (batch.prefetch == nullptr) return false;
        const scene::Surface& surface = placement.surfaces[index];
        if (surface.effect_missing || surface.planet_effect) return false;
        if (cloak_ship && cloak_shell_surface(surface.mesh_name, surface.shader)) return false;
        if (const auto extra = batch.shader_waits.find({decision_index, index}); extra != batch.shader_waits.end()) {
            for (const auto& path : extra->second)
                if (batch.textures.would_wait(path, batch.textures.shader_processing(path))) return true;
        }
        const scene::LegacySelector* const selector = scene::material_selector(surface);
        if (selector == nullptr) return false;
        for (const SampledBinding& slot : sampled_bindings(*selector))
            for (const scene::TextureBinding& binding : surface.textures)
                if (ieq(binding.parameter, slot.name) && !binding.resolved.empty()
                    && batch.prefetch->decoding(binding.resolved, binding_processing_for(slot.normal))) return true;
        return false;
    };
    const auto surface_unit_waits = [&](const std::size_t index) {
        if (split == nullptr) return;
        plan->waits[plan->units.size()] = [=] { return family_waits(index); };
    };
    const auto prewarm_unit = [&](const std::size_t index) {
        if (split == nullptr) return;
        plan->waits[plan->units.size()] = [=] { return prewarm_waits(index); };
        plan->units.emplace_back([=] { prewarm(index); });
    };
    plan->owner_art = scene::hardpoint_owner_art(*model, decision.hardpoints);
    const scene::HardpointOwnerArt& owner_art = plan->owner_art;
    for (const std::size_t index : decision.drawn_surfaces) {
        const std::size_t mesh = placement.surfaces[index].mesh_index;
        const std::size_t hardpoint = mesh < owner_art.engine_mesh_hardpoint.size()
            ? owner_art.engine_mesh_hardpoint[mesh] : scene::HardpointOwnerArt::none;
        prewarm_unit(index);
        surface_unit_waits(index);
        if (hardpoint == scene::HardpointOwnerArt::none) plan->units.emplace_back([=] { add_surface(index, std::nullopt); });
        else plan->units.emplace_back([=] {
            add_surface(index, HardpointGate{decision_index, hardpoint, HardpointGate::Art::engine_particle, std::nullopt});
        });
    }
    // BP-74/WHE-35/36: hidden charge meshes are admitted once, then gated by the
    // published BLAST phase, including FD-55's delayed charged cleanup.
    if (live_ship) for (std::uint32_t mesh_index = 0; mesh_index < model->meshes.size(); ++mesh_index) {
        const auto& mesh = model->meshes[mesh_index];
        if (!ieq(mesh.name, "buildup") && !ieq(mesh.name, "charged")) continue;
        if (std::any_of(decision.drawn_surfaces.begin(), decision.drawn_surfaces.end(), [&](const auto index) {
            return placement.surfaces[index].mesh_index == mesh_index;
        })) continue;
        for (std::uint32_t submesh_index = 0; submesh_index < mesh.submeshes.size(); ++submesh_index)
        plan->units.emplace_back([&, cloak_ship, model, mesh_index, submesh_index] {
            const auto& charge_mesh = model->meshes[mesh_index];
            const auto& submesh = charge_mesh.submeshes[submesh_index];
            const auto drawn = scene::mounted_selector(context.filesystem, submesh.shader);
            const bool effect_missing = drawn.effect_missing;
            const auto* selector = drawn.selector ? drawn.selector
                : context.renderer.usable_shader(submesh, batch.textures.for_mount(context.filesystem)) ? &scene::translated_material_selector() : nullptr;
            if (selector == nullptr) {
                decision.missing.push_back("charge mesh " + charge_mesh.name + " unsupported shader " + submesh.shader);
                return;
            }
            std::string texture_path;
            if (!effect_missing) for (const auto& parameter : submesh.parameters) {
                if (!ieq(parameter.name, "BaseTexture")) continue;
                if (const auto* name = std::get_if<std::string>(&parameter.value))
                    texture_path = probe(cache, "data/art/textures/", *name, texture_suffixes);
            }
            const auto* upload = upload_composed_surface(context, batch, placement.model_path, mesh_index, submesh_index,
                *selector, texture_path);
            if (upload == nullptr) {
                keep_unuploaded_bounds(batch, cache, placement.model_path, mesh_index, submesh_index, live_ship,
                    sim::math::identity_matrix(), true);
                return;
            }
            pieces.push_back({upload, placement.transform->matrix, std::nullopt, std::nullopt, live_ship,
                              sim::math::identity_matrix()});
            pieces.back().blast_charged = ieq(charge_mesh.name, "charged");
            pieces.back().cloak_hidden = cloak_ship;
        });
    }
    // Each Damage_Decal surface is uploaded as well and drawn once its
    // hardpoint is destroyed.
    for (const auto& decal : decision.damage_decals) {
        if (!decal.selected_lod) continue;
        prewarm_unit(decal.surface);
        surface_unit_waits(decal.surface);
        plan->units.emplace_back([=] {
            add_surface(decal.surface, HardpointGate{decision_index, decal.hardpoint, HardpointGate::Art::damage_decal, std::nullopt});
        });
    }
    if (split == nullptr) {
        for (auto& unit : plan->units) unit();
        return;
    }
    struct UnitStep final {
        std::shared_ptr<Plan> plan;
        std::shared_ptr<void> keepalive;
        std::size_t unit;
        EnqueueLoadStep enqueue;
        bool operator()() const {
            if (const auto wait = plan->waits.find(unit); wait != plan->waits.end() && wait->second()) {
                enqueue(*this);
                wait_load_worker();
                return true;
            }
            plan->units[unit]();
            return true;
        }
    };
    const EnqueueLoadStep queue = *split;
    for (std::size_t unit = 0; unit < plan->units.size(); ++unit) queue(UnitStep{plan, keepalive, unit, queue});
}

void SpacePopulation::compose_shell_pieces(ComposeContext& context, ComposeBatch& batch,
    scene::SpacePlacementDecision& decision, const scene::Placement& placement, const assets::Model* model,
    const std::optional<std::size_t>& live_ship, bool cloak_ship) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& pieces = batch.pieces;
    auto& shell_uploads = batch.shell_uploads;
    auto& next_asset = batch.next_asset;
    using Piece = ComposeBatch::Piece;
    // #427: the SHIELD sub-object of a live ship with a DEFEND ability, drawn while the
    // ability runs (BP-22). The ALO hides it; qualified shield submeshes are drawn.
    std::string land_shell;
    if (live_ship && options_.placed_ships[*live_ship].land_motion) {
        const auto object = resolve(placement.object_id, data::Category::game_object);
        if (const auto* tag = object ? object->value("Shield_Sub_Mesh") : nullptr)
            land_shell = core::trim_view(tag->value.raw_text, core::xml_whitespace);
    }
    if (live_ship && (options_.placed_ships[*live_ship].defend_shell || !land_shell.empty())) {
        std::string& status = shield_shells_[decision.object_id];
        const auto shield = land_shell.empty() ? shield_mesh_index(*model) : shield_mesh_index(*model, land_shell);
        if (!shield) status = "no SHIELD sub-object";
        for (std::uint32_t submesh = 0; shield && submesh < model->meshes[*shield].submeshes.size(); ++submesh) {
            const std::string& shader = model->meshes[*shield].submeshes[submesh].shader;
            if (!shield_program(shader)) {
                status = "SHIELD submesh " + std::to_string(submesh) + " shader " + shader + " not drawn";
                continue;
            }
            auto found = shell_uploads.find({placement.model_path, submesh});
            if (found == shell_uploads.end()) {
                std::string cause;
                found = shell_uploads.emplace(std::pair{placement.model_path, submesh},
                                              upload_shell(renderer, filesystem, cache, batch.textures, next_asset, placement.model_path, *shield, submesh, cause)).first;
                if (!found->second) status = cause;
            }
            if (!found->second) continue;
            if (status.empty()) status = "composed";
            Piece piece{&*found->second, placement.transform->matrix, std::nullopt, std::nullopt, live_ship,
                        sim::math::identity_matrix()};
            piece.shield = true;
            piece.model_mesh = *shield;
            pieces.push_back(piece);
        }
    }
    if (live_ship && domain() == sim::tactical::BattleDomain::land)
        compose_dome_pieces(context, batch, decision, placement, *model, *live_ship);
    // WST-12: the STEALTH sub-object of a live ship with a STEALTH ability, drawn with its
    // qualified shield material while the cloak is on.
    if (cloak_ship) {
        std::string& status = stealth_shells_[decision.object_id];
        const auto cloaks = stealth_mesh_indices(*model, scene::placement_mesh_lod(placement, options_.mesh_detail));
        if (cloaks.empty()) status = "no STEALTH sub-object at this level of detail";
        for (const std::uint32_t cloak : cloaks)
        for (std::uint32_t submesh = 0; submesh < model->meshes[cloak].submeshes.size(); ++submesh) {
            const std::string& shader = model->meshes[cloak].submeshes[submesh].shader;
            if (!shield_program(shader)) { // one of the unit's own surfaces, shown while the cloak is on
                const bool drawn = std::any_of(pieces.begin(), pieces.end(), [&](const Piece& piece) {
                    return piece.cloak_shown && piece.live == live_ship && piece.model_mesh == cloak;
                });
                if (status.empty()) status = drawn ? "composed" : "STEALTH submesh " + std::to_string(submesh) + " shader " + shader + " not drawn";
                continue;
            }
            auto found = shell_uploads.find({placement.model_path, ((cloak + 1U) << 16U) | submesh});
            if (found == shell_uploads.end()) {
                std::string cause;
                found = shell_uploads.emplace(std::pair{placement.model_path, ((cloak + 1U) << 16U) | submesh},
                                              upload_shell(renderer, filesystem, cache, batch.textures, next_asset, placement.model_path, cloak, submesh, cause, true)).first;
                if (!found->second || !cause.empty()) status = cause;
            }
            if (!found->second) continue;
            if (status.empty()) status = "composed";
            Piece piece{&*found->second, placement.transform->matrix, std::nullopt, std::nullopt, live_ship,
                        sim::math::identity_matrix()};
            piece.cloak = true;
            piece.model_mesh = cloak;
            pieces.push_back(piece);
        }
    }
}

// LBS-12: the shell and its animated cone share a colour. Only the shell determines the reach.
void SpacePopulation::compose_dome_pieces(ComposeContext& context, ComposeBatch& batch,
    const scene::SpacePlacementDecision& decision, const scene::Placement& placement, const assets::Model& model,
    const std::size_t ship) {
    const auto& slot = options_.placed_ships[ship];
    if (slot.placement_preview || slot.death_clone || slot.projectile_slot || slot.construction) return;
    const auto object = context.resolve(placement.object_id, data::Category::game_object);
    if (!object) return;
    const auto text = [&](const std::string_view tag) {
        const auto* value = object->value(tag);
        return value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
    };
    if (!live::has_base_shield_dome(text("Behavior"), text("LandBehavior"), text("Base_Shield_Always_Off"))) return;
    std::string& status = base_shield_domes_[decision.object_id];
    const auto shield = shield_mesh_index(model);
    if (!shield) {
        status = "no SHIELD sub-object";
        return;
    }
    const auto normal = live::parse_dome_colour(text("Shield_Normal_Color"));
    const auto upgraded_colour = live::parse_dome_colour(text("Shield_Upgraded_Color"));
    const assets::Mesh& mesh = model.meshes[*shield];
    std::string problem;
    const auto compose = [&](const std::uint32_t index) {
        const auto& surface = model.meshes[index];
        for (std::uint32_t submesh = 0; submesh < surface.submeshes.size(); ++submesh) {
            const std::string& shader = surface.submeshes[submesh].shader;
            if (!shield_program(shader)) {
                problem = surface.name + " submesh " + std::to_string(submesh) + " shader " + shader + " not drawn";
                continue;
            }
            for (const bool upgraded : {false, true}) {
                const auto colour = live::dome_colour(upgraded, normal, upgraded_colour);
                // Generators of several types share a model, so the key carries the colour. No model path has a '|'.
                std::string key = placement.model_path + "|dome|" + std::to_string(index);
                for (const float channel : colour) key += ' ' + std::to_string(std::bit_cast<std::uint32_t>(channel));
                auto found = batch.shell_uploads.find({key, submesh});
                if (found == batch.shell_uploads.end()) {
                    std::string cause;
                    found = batch.shell_uploads.emplace(std::pair{key, submesh},
                        upload_shell(context.renderer, context.filesystem, context.cache, batch.textures, batch.next_asset,
                            placement.model_path, index, submesh, cause, false, colour)).first;
                    if (!found->second) problem = cause;
                }
                if (!found->second) continue;
                ComposeBatch::Piece piece{&*found->second, placement.transform->matrix, std::nullopt, std::nullopt, ship,
                                          sim::math::identity_matrix()};
                piece.shield = true;
                piece.dome_upgraded = upgraded;
                piece.model_mesh = index;
                batch.pieces.push_back(piece);
            }
        }
    };
    compose(*shield);
    if (const auto cone = shield_mesh_index(model, "shield_cone")) compose(*cone);
    if (!problem.empty()) {
        status = problem;
        return;
    }
    const auto& matrix = placement.transform->matrix.rows;
    const float scale = std::hypot(to_float(matrix[0][0]), to_float(matrix[1][0]), to_float(matrix[2][0]));
    status = "composed; reaches " + std::to_string(live::dome_reach({mesh.bounds_min.x, mesh.bounds_min.y},
        {mesh.bounds_max.x, mesh.bounds_max.y}, scale)) + " of radius " + std::string(text("Base_Shield_Radius"));
}

void SpacePopulation::compose_piece_animation(ComposeContext& context, ComposeBatch& batch,
    const scene::Placement& placement, const assets::Model* model, const std::optional<std::size_t>& live_ship,
    std::size_t first_piece) {
    const auto& resolve = context.resolve;
    auto& pieces = batch.pieces;
    using Piece = ComposeBatch::Piece;
    if (std::any_of(pieces.begin() + static_cast<std::ptrdiff_t>(first_piece), pieces.end(),
            [](const Piece& piece) { return piece.upload->pose != nullptr; })) {
        const std::string live_clip_path = live_ship ? options_.placed_ships[*live_ship].clip : std::string{};
        // #6554: a SUPER_LASER's attack clip plays over the model's idle clip, which both stay bound.
        const bool clip_over_idle = live_ship && !live_clip_path.empty() && options_.placed_ships[*live_ship].clip_over_idle;
        const auto clip = live_clip_path.empty() || clip_over_idle ? bind_composed_idle(context, batch, placement, *model) : std::nullopt;
        if (live_ship && options_.placed_ships[*live_ship].land_motion) {
            const auto ships = options_.placed_ships.size();
            if (land_clips_.size() < ships) land_clips_.resize(ships);
            if (land_attacks_.size() < ships) land_attacks_.resize(ships);
            if (land_idle_.size() < ships) land_idle_.resize(ships);
            auto& land = land_clips_[*live_ship];
            const auto& duel_clips = options_.placed_ships[*live_ship].duel_clips;
            land.resize(animation::clip_type_names.size() + duel_clips.size());
            land[animation::clip_types::idle] = clip;
            // The idle clip's sound rows play under its own stem (a walker's motor sits on idle_01).
            if (clip) {
                std::string stem = core::to_lower(placement.idle_animation);
                if (const auto slash = stem.rfind('/'); slash != std::string::npos) stem.erase(0, slash + 1);
                if (const auto dot = stem.rfind('.'); dot != std::string::npos) stem.erase(dot);
                land_clip_stems_.try_emplace(*clip, std::move(stem));
            }
            if (clip) land_idle_[*live_ship] = composed_idle_placement(context, placement, *clip);
            const auto object = resolve(placement.object_id, data::Category::game_object);
            const auto* override_tag = object ? object->value("Land_Model_Anim_Override_Name") : nullptr;
            const std::string override_name = override_tag
                ? std::string(core::trim_view(override_tag->value.raw_text, core::xml_whitespace)) : std::string{};
            auto& attacks = land_attacks_[*live_ship];
            attacks = {};
            const auto* layered = object ? object->value("Attack_Animation_Is_Overlay") : nullptr;
            attacks.layered = layered && data::retail::boolean(layered->value.raw_text).value_or(false);
            const auto exists = [&](const std::string& path) { return static_cast<bool>(context.filesystem.stat(path)); };
            // WLAN-03..05, 10, 11: every clip type the land presenter can select, as named in clip_types.
            namespace clips = animation::clip_types;
            constexpr std::array<std::size_t, 35> types{clips::walk, clips::move, clips::turn_left, clips::turn_right, clips::turn_left_begin,
                clips::turn_left_end, clips::turn_right_begin, clips::turn_right_end, clips::move_start, clips::move_end_first,
                clips::move_end_first + 1, clips::move_end_first + 2, clips::move_end_last, clips::turn_left_half,
                clips::turn_left_quarter, clips::turn_right_half, clips::turn_right_quarter, clips::walk_move, clips::crouch_move,
                clips::crouch_idle, clips::attack, clips::attack_idle, clips::deploy, clips::undeploy,
                clips::rope_drop, clips::troopdrop, clips::rope_lift, clips::ropeslide, clips::ropeland,
                clips::force_lightning_attack, clips::hacking, clips::repairing, clips::sword_throw, clips::sword_control, clips::sword_catch};
            const auto bind_land_clip = [&](const std::string& path, const bool deployment) -> std::optional<std::size_t> {
                const auto key = std::make_pair(placement.model_path, path);
                auto found = land_clip_bindings_.find(key);
                if (found == land_clip_bindings_.end()) {
                    const auto bound = bind_composed_clip(context, placement, *model, path, deployment);
                    if (!bound) return {};
                    found = land_clip_bindings_.emplace(key, *bound).first;
                }
                // All clips admitted for one placement must share a skeleton.
                const auto existing = std::find_if(land.begin(), land.end(), [](const auto& item) { return item.has_value(); });
                if (existing != land.end() && !clips_[**existing]->blend_compatible(*clips_[found->second])) return {};
                // AnimationSFXMaps.txt keys its rows by the clip file's stem.
                std::string stem = core::to_lower(path);
                if (const auto slash = stem.rfind('/'); slash != std::string::npos) stem.erase(0, slash + 1);
                if (stem.ends_with(".ala")) stem.resize(stem.size() - 4);
                land_clip_stems_.try_emplace(found->second, std::move(stem));
                return found->second;
            };
            for (const auto type : types) {
                auto paths = animation::model_clip_paths(placement.model_path, type, exists, override_name);
                // UA-16: a shot draws among all ATTACK clips. Every other type here plays its first one.
                if (type != clips::attack && paths.size() > 1) paths.resize(1);
                for (const std::string& path : paths) {
                    const auto bound = bind_land_clip(path, type == clips::deploy || type == clips::undeploy);
                    if (!bound) continue;
                    if (!land[type]) land[type] = *bound;
                    else attacks.further.push_back(*bound);
                }
            }
            // LR7-14: an exchange names its clip type and index itself, so these never join the ATTACK draw.
            for (std::size_t row = 0; row < duel_clips.size(); ++row) {
                const auto& names = animation::clip_type_names;
                const auto kind = std::find(names.begin(), names.end(), duel_clips[row].first);
                if (kind == names.end()) continue;
                const auto paths = animation::model_clip_paths(placement.model_path,
                    static_cast<std::size_t>(kind - names.begin()), exists, override_name);
                if (duel_clips[row].second < paths.size())
                    land[names.size() + row] = bind_land_clip(paths[duel_clips[row].second], false);
            }
            // WLAN-20: a HOLSTER_WEAPON type's bone, the first of that name in the model.
            land_holster_bones_.erase(*live_ship);
            if (const auto holster = object ? animation::holster_type(*object) : animation::HolsterType{}; holster.holster) {
                for (std::size_t index = 0; index < model->bones.size(); ++index) {
                    if (!core::iequals(model->bones[index].name, holster.bone)) continue;
                    land_holster_bones_[*live_ship] = index;
                    break;
                }
            }
            // With no IDLE asset a missing opposite clip or release must still clear
            // the last deployment palette. Sample the model's own bind pose as idle.
            // A firing layer needs that pose below it as well.
            if (!clip && (land[clips::deploy] || land[clips::undeploy] || (attacks.layered && land[clips::attack]))) {
                if (auto rest = bind_players_.bind(placement.model_path, *model)) {
                    land[clips::idle] = clips_.size();
                    clips_.push_back(std::move(rest));
                }
            }
            // WLAN-14: the clip types the type's Presence_Induced_Animations name.
            const auto presence = object ? animation::presence_type(*object) : animation::PresenceType{};
            for (const auto& group : presence.animations) {
                const auto type = group.clip_type;
                if (type >= land.size() || land[type]) continue;
                const auto paths = animation::model_clip_paths(placement.model_path, type, exists, override_name);
                if (!paths.empty()) land[type] = bind_land_clip(paths.front(), false);
            }
            // LBS-12: a generator in a motion slot can still have its own shield clips.
            if (std::any_of(pieces.begin() + static_cast<std::ptrdiff_t>(first_piece), pieces.end(),
                    [](const Piece& piece) { return piece.dome_upgraded.has_value(); }))
                bind_base_power_clips(context, *live_ship, placement, *model);
            for (std::size_t index = first_piece; index < pieces.size(); ++index)
                if (pieces[index].upload->pose) pieces[index].live_clip = true;
        } else if (live_ship && placement.capture_point
            && bind_capture_point_clips(context, *live_ship, placement, *model)) {
            for (std::size_t index = first_piece; index < pieces.size(); ++index)
                if (pieces[index].upload->pose) pieces[index].live_clip = true;
        } else {
            // The idle placement of a unit that plays its idle clip: always when no live clip is bound, and beside a
            // SUPER_LASER's attack clip. If that clip does not bind, the unit keeps its idle (#6554 review F1).
            const auto bind_idle = [&] {
                ++animated_placements_;
                const std::size_t idle = idle_placements_.size();
                idle_placements_.push_back(composed_idle_placement(context, placement, *clip));
                if (live_ship) idle_live_ships_.emplace(idle, *live_ship);
                for (std::size_t index = first_piece; index < pieces.size(); ++index) {
                    if (pieces[index].upload->pose) pieces[index].idle = idle;
                }
            };
            if (!live_clip_path.empty()) {
                if (const auto bound = bind_composed_clip(context, placement, *model, live_clip_path)) {
                    live_clips_[*live_ship] = *bound;
                    if (const std::string& alternate = options_.placed_ships[*live_ship].alternate_clip; !alternate.empty()) {
                        live_alternate_clips_[*live_ship] = bind_composed_clip(context, placement, *model, alternate);
                    }
                    for (std::size_t index = first_piece; index < pieces.size(); ++index) {
                        if (pieces[index].upload->pose) pieces[index].live_clip = true;
                    }
                }
            }
            if (clip && (live_clip_path.empty() || clip_over_idle)) bind_idle();
            // UA-05, LBS-12: power transitions and shield clips can take over from idle.
            if (live_ship && bind_base_power_clips(context, *live_ship, placement, *model)) {
                for (std::size_t index = first_piece; index < pieces.size(); ++index)
                    if (pieces[index].upload->pose) pieces[index].live_clip = true;
            }
        }
    }

    if (live_ship) {
        const auto object = resolve(placement.object_id, data::Category::game_object);
        const auto text = [&](std::string_view tag) -> std::string_view {
            const auto* value = object ? object->value(tag) : nullptr;
            auto result = value ? std::string_view(value->value.raw_text) : std::string_view{};
            const auto trimmed = core::trim_view(result, core::xml_whitespace);
            return trimmed.empty() ? std::string_view{} : trimmed;
        };
        if (!text("Turret_Bone_Name").empty()) {
            const auto bone_index = [&](std::string_view name) -> std::optional<std::size_t> {
                for (std::size_t index = 0; index < model->bones.size(); ++index)
                    if (ieq(model->bones[index].name, name)) return index;
                return std::nullopt;
            };
            if (const auto turret = bone_index(text("Turret_Bone_Name"))) {
                TurretBinding binding;
                binding.turret = *turret;
                binding.barrel = bone_index(text("Barrel_Bone_Name"));
                for (const auto& [idle, ship] : idle_live_ships_) {
                    if (ship == *live_ship) {
                        binding.idle = idle;
                        binding.player = clips_[idle_placements_[idle].clip];
                        break;
                    }
                }
                if (!binding.player) binding.player = bind_players_.bind(placement.model_path, *model);
                if (binding.player) {
                    if (auto sampled = binding.player->sample({})) {
                        binding.pose = std::move(sampled.value());
                        if (!binding.idle) binding.bind_bones = binding.pose.bones;
                        turret_bindings_[*live_ship] = std::move(binding);
                    }
                }
            }
        }
    }
}

void SpacePopulation::compose_hardpoint_pieces(ComposeContext& context, ComposeBatch& batch,
    scene::SpacePlacementDecision& decision, std::size_t decision_index, const scene::Placement& placement,
    const assets::Model* model, const std::optional<std::size_t>& live_ship,
    const std::optional<std::array<std::uint8_t, 3>>& colour, bool cloak_ship,
    const std::size_t first_hardpoint, const std::size_t end_hardpoint) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& pieces = batch.pieces;
    auto& bind_poses = batch.bind_poses;
    // Model_To_Attach at the owner's Attachment_Bone in its bind pose,
    // drawn while the hardpoint's state shows it. Anything that cannot
    // attach is listed, not guessed. The range lets queued work run one hardpoint per step.
    const std::size_t last_hardpoint = std::min(end_hardpoint, decision.hardpoints.size());
    for (std::size_t hardpoint_index = first_hardpoint; hardpoint_index < last_hardpoint; ++hardpoint_index) {
        const scene::HardpointAttachment& hardpoint = decision.hardpoints[hardpoint_index];
        const std::string who = "hardpoint " + hardpoint.hardpoint + ": ";
        if (!hardpoint.resolved) {
            decision.missing.push_back(who + "not in the catalog");
            continue;
        }
        if (hardpoint.model.empty()) {
            // HPT-07: inline hardpoints share one parent palette, with independently bound bones.
            if (live_ship) {
                const auto definition = resolve(hardpoint.hardpoint, data::Category::hardpoint);
                const auto text = [&](std::string_view tag) {
                    const auto* value = definition ? definition->value(tag) : nullptr;
                    return value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
                };
                const auto bone_index = [&](std::string_view name) -> std::optional<std::size_t> {
                    if (name.empty()) return std::nullopt;
                    for (std::size_t index = 0; index < model->bones.size(); ++index)
                        if (ieq(model->bones[index].name, name)) return index;
                    return std::nullopt;
                };
                if (const auto turret = bone_index(text("Turret_Bone_Name"))) {
                    auto& parent = parent_hardpoint_turret_bindings_[*live_ship];
                    if (!parent) {
                        if (auto shared = bind_players_.bind(placement.model_path, *model)) {
                            TurretBinding binding;
                            binding.player = std::move(shared);
                            for (const auto& [idle, ship] : idle_live_ships_) {
                                if (ship != *live_ship) continue;
                                binding.idle = idle;
                                binding.player = clips_[idle_placements_[idle].clip];
                                break;
                            }
                            if (auto sampled = binding.player->sample({})) {
                                binding.pose = std::move(sampled.value());
                                binding.bind_bones = binding.pose.bones;
                                parent = std::move(binding);
                            }
                        }
                    }
                    if (parent) {
                        TurretBinding binding;
                        binding.parent_model = true;
                        binding.turret = *turret;
                        binding.barrel = bone_index(text("Barrel_Bone_Name"));
                        binding.muzzle = bone_index(text("Fire_Bone_A"));
                        hardpoint_turret_bindings_[*live_ship].emplace(static_cast<std::uint32_t>(hardpoint_index),
                            std::move(binding));
                    }
                }
            }
            continue;
        }
        const auto bone = std::find_if(model->bones.begin(), model->bones.end(),
            [&](const assets::Bone& entry) { return ieq(entry.name, hardpoint.bone); });
        if (bone == model->bones.end()) {
            decision.missing.push_back(who + "attachment bone " + hardpoint.bone + " is not in the model");
            continue;
        }
        auto* const plan = batch.attachments.get();
        const auto path = [&]() -> std::string {
            if (plan) {
                const auto found = plan->paths.find(hardpoint.model);
                if (found != plan->paths.end()) return found->second;
            }
            if (batch.models_ahead) return batch.models_ahead->path(context, hardpoint.model);
            return probe_model(cache, hardpoint.model);
        }();
        const assets::Model* attached = path.empty() ? nullptr : cache.model(path);
        if (plan && plan->readers && !path.empty()) plan->readers->taken(path);
        if (batch.models_ahead && !path.empty()) batch.models_ahead->readers->taken(path);
        if (attached == nullptr) {
            decision.missing.push_back(who + (path.empty() ? "model_not_in_vfs " : "model_failed_to_load ")
                                       + hardpoint.model);
            continue;
        }
        auto pose = bind_poses.find(placement.model_path);
        if (pose == bind_poses.end()) {
            std::optional<std::vector<animation::BonePose>> bones;
            if (auto player = animation::Player::create(*model)) {
                if (auto sampled = player.value().sample({})) bones = std::move(sampled.value().bones);
            }
            pose = bind_poses.emplace(placement.model_path, std::move(bones)).first;
        }
        const std::size_t attachment_index = static_cast<std::size_t>(bone - model->bones.begin());
        // Start at the bind frame until the owner has a live pose. Every
        // FoC Model_To_Attach is authored about its own root, also those
        // whose skeleton repeats owner bone names; an identity frame
        // stacked them at the hull origin (#136; docs/asset-formats.md,
        // "Hardpoint state art").
        std::optional<sim::math::Mat3x4> frame;
        if (pose->second && attachment_index < pose->second->size()) {
            frame = particles::fixed_model_frame((*pose->second)[attachment_index].model_asset, scene::fixed_from_binary32);
        }
        const auto placed = frame ? sim::math::compose(placement.transform->matrix, *frame)
                                  : core::Result<sim::math::Mat3x4>::failure({});
        if (!placed) {
            decision.missing.push_back(who + "attachment bone " + hardpoint.bone + " has no bind frame");
            if (frame) ++batch.placement_issues; // the frame is there, this pose does not hold it: another pose can
            continue;
        }
        decision.hardpoints[hardpoint_index].attached_model = path; // WST-12: the cloak looks for it by its file
        // WAD-40: the manual cannon is an authored hardpoint, not an object turret.
        // Bind its own model skeleton once, reusing the ordinary procedural pose path.
        if (live_ship) {
            const auto definition = resolve(hardpoint.hardpoint, data::Category::hardpoint);
            const auto text = [&](std::string_view tag) {
                const auto* value = definition ? definition->value(tag) : nullptr;
                return value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
            };
            const auto bone_index = [&](std::string_view name) -> std::optional<std::size_t> {
                if (name.empty()) return std::nullopt;
                for (std::size_t index = 0; index < attached->bones.size(); ++index)
                    if (ieq(attached->bones[index].name, name)) return index;
                return std::nullopt;
            };
            if (const auto turret = bone_index(text("Turret_Bone_Name"))) {
                if (auto shared = bind_players_.bind(path, *attached)) {
                    TurretBinding binding;
                    binding.turret = *turret;
                    binding.attachment_bone = attachment_index;
                    binding.barrel = bone_index(text("Barrel_Bone_Name"));
                    binding.muzzle = bone_index(text("Fire_Bone_A"));
                    binding.player = std::move(shared);
                    if (auto sampled = binding.player->sample({})) {
                        binding.pose = std::move(sampled.value());
                        binding.bind_bones = binding.pose.bones;
                        hardpoint_turret_bindings_[*live_ship].emplace(static_cast<std::uint32_t>(hardpoint_index),
                            std::move(binding));
                    }
                }
            }
        }
        const auto add_piece = [&](const ComposeBatch::AttachmentSurface& surface) {
            pieces.push_back({surface.upload, placed.value(), std::nullopt,
                              HardpointGate{decision_index, hardpoint_index, HardpointGate::Art::attached_model,
                                           static_cast<std::uint32_t>(attachment_index)},
                              live_ship, *frame});
            pieces.back().cloak_hidden = cloak_ship;
            if (surface.colorizable) {
                pieces.back().colorizable = true;
                pieces.back().colour = colour;
            }
        };
        if (plan) {
            if (const auto found = plan->surfaces.find(path); found != plan->surfaces.end()) {
                for (const auto& surface : found->second) add_piece(surface);
                ++plan->reuses;
                continue;
            }
        }
        const auto issues_before = decision.missing.size();
        std::vector<ComposeBatch::AttachmentSurface> prepared;
        std::map<std::string, std::size_t> unknown_shaders;
        for (std::uint32_t mesh_index = 0; mesh_index < attached->meshes.size(); ++mesh_index) {
            const assets::Mesh& mesh = attached->meshes[mesh_index];
            if (!mesh.visible) continue;
            for (std::uint32_t submesh_index = 0; submesh_index < mesh.submeshes.size(); ++submesh_index) {
                const assets::Submesh& submesh = mesh.submeshes[submesh_index];
                if (scene::is_shadow_volume_shader(submesh.shader)) continue;
                const auto drawn = scene::mounted_selector(context.filesystem, submesh.shader);
                const bool effect_missing = drawn.effect_missing;
                const scene::LegacySelector* selector = drawn.selector ? drawn.selector
                    : context.renderer.usable_shader(submesh, batch.textures.for_mount(context.filesystem)) ? &scene::translated_material_selector() : nullptr;
                if (selector == nullptr) {
                    decision.missing.push_back(who + "shader_unsupported " + submesh.shader);
                    ++batch.placement_issues;
                    if (scene::is_dropped_on_objects(scene::shader_route(submesh.shader, effect_missing)))
                        ++unknown_shaders[submesh.shader];
                    continue;
                }
                std::string texture_path;
                if (!effect_missing) for (const assets::MaterialParameter& parameter : submesh.parameters) {
                    const auto* name = std::get_if<std::string>(&parameter.value);
                    if (!ieq(parameter.name, "BaseTexture") || name == nullptr) continue;
                    texture_path = probe(cache, "data/art/textures/", *name, texture_suffixes);
                    if (texture_path.empty()) decision.missing.push_back(who + "texture_unresolved " + *name);
                }
                const SurfaceUpload* upload
                    = upload_composed_surface(context, batch, path, mesh_index, submesh_index, *selector, texture_path);
                if (upload == nullptr) {
                    const std::string where = "placement " + std::to_string(decision.scene_ordinal) + " ("
                        + decision.object_id + ") hardpoint " + hardpoint.hardpoint + " mesh "
                        + std::to_string(mesh_index) + " submesh " + std::to_string(submesh_index);
                    decision.missing.push_back(where + " upload_failed " + submesh.shader);
                    ++batch.placement_issues;
                    keep_unuploaded_bounds(batch, cache, path, mesh_index, submesh_index, live_ship, *frame, false);
                    continue;
                }
                const ComposeBatch::AttachmentSurface surface{upload, !effect_missing
                    && (scene::colorizes(submesh.shader) || context.renderer.translated_colorizes(upload->renderer_asset))};
                add_piece(surface);
                if (plan) prepared.push_back(surface);
            }
        }
        log_unknown_shaders(decision.object_id, path, unknown_shaders);
        // A missing texture, rejected shader or failed upload has diagnostics and
        // bounds per hardpoint. Keep those on the full path, even on a repeat.
        if (plan && decision.missing.size() == issues_before)
            plan->surfaces.emplace(path, std::move(prepared));
    }
}

void SpacePopulation::compose_draw_pieces(ComposeContext& context, ComposeBatch& batch, std::size_t first_decision,
    bool appending) {
    auto& [renderer, map, filesystem, camera, environment_records, cache, input, resolve] = context;
    auto& pieces = batch.pieces;
    auto& bind_poses = batch.bind_poses;
    auto& debug_piece_range = batch.debug_piece_range;
    hardpoint_states_.resize(decisions_.size());
    // Initial load only: the pointers cache.model() returns below are used inside one decision, so the pins of the
    // scene build and classification, and then of each finished decision, are dropped before the next one.
    const bool release_pins = !appending && options_.release_compose_pins;
    for (std::size_t decision_index = first_decision; decision_index < decisions_.size(); ++decision_index) {
        if (!appending && options_.progress) options_.progress(decision_index, decisions_.size());
        // As the attract load does at each decision: hints for the decisions before this one that nobody asked for (stealth
        // meshes, skipped surfaces) are dead; left held they would fill the read-ahead window and stall its readers.
        if (batch.prefetch) {
            batch.textures.begin_decision(decision_index, options_.attract_texture_plan);
            batch.prefetch->advance(decision_index);
        }
        if (release_pins) static_cast<void>(cache.release_raw_pins());
        scene::SpacePlacementDecision& decision = decisions_[decision_index];
        if (decision.role != scene::SpaceRole::drawn) continue;
        hardpoint_states_[decision_index].assign(decision.hardpoints.size(), scene::HardpointState::intact);
        const scene::Placement& placement = scene_->placements[decision.scene_ordinal];
        const TeamColour colour = options_.team_colour ? options_.team_colour(placement) : TeamColour{};
        std::optional<std::size_t> live_ship;
        for (std::size_t ship = 0; ship < live_decisions_.size(); ++ship) {
            if (live_decisions_[ship] == decision_index) live_ship = ship;
        }
        ++team_colour_status_[placement.team_colour_status];
        const assets::Model* model = cache.model(placement.model_path);
        if (model == nullptr) continue;  // drawn implies loaded; kept defensive
        if (live_ship) {
            core::load_profile::Scope bind_scope(core::load_profile::Phase::compose_bind_pose);
            auto pose = bind_poses.find(placement.model_path);
            if (pose == bind_poses.end()) {
                std::optional<std::vector<animation::BonePose>> bones;
                if (auto player = animation::Player::create(*model)) {
                    if (auto sampled = player.value().sample({})) bones = std::move(sampled.value().bones);
                }
                pose = bind_poses.emplace(placement.model_path, std::move(bones)).first;
            }
            if (pose->second) contact_bones_[*live_ship] = *pose->second;
        }
        const std::size_t first_piece = pieces.size();
        const bool cloak_ship = live_ship && options_.placed_ships[*live_ship].stealth_shell;
        {
            core::load_profile::Scope scope(core::load_profile::Phase::compose_hull);
            const core::load_profile::DetailModelScope compose_timer(placement.model_path,
                core::load_profile::ModelField::compose);
            core::load_profile::detail_composed(placement.model_path);
            compose_hull_pieces(context, batch, decision, decision_index, placement, model, live_ship, colour, cloak_ship);
        }
        if (appending && live_ship && renderer.play_uploads()) {
            prefetch_arrival_hull(options_.placed_ships[*live_ship], std::span(std::as_const(pieces)).subspan(first_piece),
                [&](const sim::AssetId asset) { renderer.prefetch_textures(std::span(&asset, 1)); });
        }
        {
            core::load_profile::Scope scope(core::load_profile::Phase::compose_shell);
            compose_shell_pieces(context, batch, decision, placement, model, live_ship, cloak_ship);
        }
        {
            core::load_profile::Scope scope(core::load_profile::Phase::compose_animation);
            compose_piece_animation(context, batch, placement, model, live_ship, first_piece);
        }
        {
            core::load_profile::Scope scope(core::load_profile::Phase::compose_hardpoints);
            compose_hardpoint_pieces(context, batch, decision, decision_index, placement, model, live_ship, colour, cloak_ship);
        }
        if (!live_ship && first_piece < pieces.size())
            batch.map_ranges.push_back({decision_index, first_piece, pieces.size()});
        if (render_categories::ablation != "off")
            for (std::size_t p = first_piece; p < pieces.size(); ++p) pieces[p].diagnostic_model = placement.model_path;
        // One line per distinct reason.
        std::sort(decision.missing.begin(), decision.missing.end());
        decision.missing.erase(std::unique(decision.missing.begin(), decision.missing.end()), decision.missing.end());
        if (options_.debug_ship && decision.scene_ordinal == scene_->placements.size() - 1)
            debug_piece_range = std::pair{first_piece, pieces.size()};
    }
    if (release_pins) static_cast<void>(cache.release_raw_pins());
    if (!appending && options_.progress) options_.progress(decisions_.size(), decisions_.size());
}

bool SpacePopulation::commit_composed_pieces(ComposeContext& context, ComposeBatch& batch, sim::EntityId& next_entity,
                                             const double budget_ms) {
    auto& renderer = context.renderer;
    const auto& camera = context.camera;
    auto& pieces = batch.pieces;
    auto& debug_piece_range = batch.debug_piece_range;
    using Piece = ComposeBatch::Piece;
    const ViewTest view(camera);
    float& debug_farthest = batch.commit.farthest;
    const auto started = std::chrono::steady_clock::now();
    // #82: a ship's pick box grows by the corners of each surface in the ship's model space.
    const auto grow_pick_bounds = [&](const std::size_t ship, const sim::math::Mat3x4& frame,
                                      const std::array<float, 3>& low, const std::array<float, 3>& high, const bool hull) {
        if (ship >= live_bounds_.size()) return;
        auto& bounds = live_bounds_[ship];
        auto& hull_bounds = live_hull_bounds_[ship];
        for (int corner = 0; corner < 8; ++corner) {
            const std::array<float, 3> local = apply(frame, {(corner & 1) ? high[0] : low[0],
                (corner & 2) ? high[1] : low[1], (corner & 4) ? high[2] : low[2]});
            if (!bounds) bounds = std::pair{local, local};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                bounds->first[axis] = std::min(bounds->first[axis], local[axis]);
                bounds->second[axis] = std::max(bounds->second[axis], local[axis]);
            }
            if (!hull) continue;
            if (!hull_bounds) hull_bounds = std::pair{local, local};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                hull_bounds->first[axis] = std::min(hull_bounds->first[axis], local[axis]);
                hull_bounds->second[axis] = std::max(hull_bounds->second[axis], local[axis]);
            }
        }
    };
    // A surface that did not upload is not drawn, but it still belongs to its unit's selection volume.
    if (!batch.commit.bounds_done) {
        for (const auto& kept : batch.unuploaded_bounds) grow_pick_bounds(kept.live, kept.local, kept.minimum, kept.maximum, kept.hull);
        batch.commit.bounds_done = true;
    }
    // An append takes its ids before its first piece: if it fails half way, what comes next still gets higher ones, and the
    // clip and idle lists stay ascending (space::entries_of).
    if (composed_) next_arrival_piece_ = std::max(next_arrival_piece_, next_entity + (pieces.size() - batch.commit.next_piece));

    const auto begin_camera_object = [&](const ComposeBatch::MapRange& range) {
        const auto& decision = decisions_[range.decision];
        const auto& placement = scene_->placements[decision.scene_ordinal];
        if (!placement.transform) return;
        // Some background models use ordinary hull surfaces and belong to this population.
        if (const auto object = context.resolve(decision.object_id, data::Category::game_object)) {
            const auto tags = scene::space_object_tags(*object);
            if (tags.background || tags.nebula) return;
        }
        auto& object = batch.commit.pending_camera_object.emplace();
        object.position = apply(placement.transform->matrix, {});
        object.parts.reserve(range.end - range.first);
    };

    for (std::size_t piece_index = batch.commit.next_piece; piece_index < pieces.size(); ++piece_index) {
        // A budgeted commit (the initial load) hands the frame back between pieces; the pieces keep their order.
        if (budget_ms > 0.0 && piece_index > batch.commit.next_piece
            && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() >= budget_ms) {
            batch.commit.next_piece = piece_index;
            return false;
        }
        const Piece& piece = pieces[piece_index];
        const sim::EntityId entity = next_entity++;
        const auto* owner = piece.live ? &options_.placed_ships[*piece.live] : nullptr;
        if (owner) renderer.set_object_type(entity, owner->object_id);
        if (const auto drive = batch.treads.find(piece_index); drive != batch.treads.end())
            land_treads_[*piece.live].push_back({entity, *piece.model_mesh, drive->second, {}});
        if (render_categories::ablation != "off" && piece.live && owner && !owner->death_clone
            && !owner->breakoff && !owner->projectile_slot)
        {
            if (render_categories::ablation == "hull-census" || render_categories::fighter_experiment()) {
                const auto effective = options_.catalog->resolve(owner->object_id, data::Category::game_object);
                if (render_categories::fighter_experiment()) {
                    diagnostic_fighters_.resize(options_.placed_ships.size());
                    diagnostic_fighters_[*piece.live] = effective && render_categories::authored_fighter(effective.value().single_text("CategoryMask"));
                }
                renderer.set_diagnostic_owner(entity, *piece.live + 1, piece.diagnostic_model, piece.diagnostic_part,
                    owner->object_id, effective ? effective.value().single_text("Space_Layer") : "",
                    effective ? effective.value().single_text("CategoryMask") : "",
                    effective ? effective.value().type_name : "",
                    piece.shield ? "shield" : piece.cloak ? "cloak" : piece.blast_charged.has_value() ? "charged_weapon"
                        : piece.gate ? (piece.gate->art == HardpointGate::Art::damage_decal ? "damage_decal"
                            : piece.gate->art == HardpointGate::Art::engine_particle ? "engine_particle_mesh" : "attached_hardpoint")
                        : "hull");
            } else renderer.set_diagnostic_owner(entity, *piece.live + 1, piece.diagnostic_model, piece.diagnostic_part);
        }
        renderer.set_render_category(entity, owner && owner->death_clone ? render_categories::Role::wreck
            : owner && owner->breakoff ? render_categories::Role::debris
            : piece.gate ? render_categories::Role::hardpoint
            : (piece.shield || piece.cloak || piece.blast_charged.has_value()) ? render_categories::Role::effect
            : owner && owner->projectile_slot ? render_categories::Role::unknown
            : render_categories::Role::hull);
        pieces_.push_back({{entity, piece.upload->renderer_asset, source_to_render(piece.source)}, piece.gate,
                           piece.live, piece.local, piece.shield, piece.dome_upgraded, piece.alternate, piece.cloak, piece.cloak_hidden,
                           piece.blast_charged, piece.colour, piece.colorizable, piece.model_mesh,
                           piece.upload->pose != nullptr, piece.cloak_shown});
        // Ranges follow piece order. Keep a partial object in the batch until its last piece.
        if (batch.commit.next_map_range < batch.map_ranges.size()) {
            const auto& range = batch.map_ranges[batch.commit.next_map_range];
            auto& pending = batch.commit.pending_camera_object;
            if (piece_index == range.first) begin_camera_object(range);
            if (pending) pending->parts.push_back(entity);
            if (piece_index + 1 == range.end) {
                if (pending) camera_objects_.push_back(std::move(*pending));
                pending.reset();
                ++batch.commit.next_map_range;
            }
        }
        if (piece.live && !piece.shield && !piece.cloak && !piece.gate
            && (!piece.alternate || *piece.alternate == 0))
            hull_surface_assets_[*piece.live].push_back(piece.upload->renderer_asset);
        if (piece.colour) {
            // GM-03: the colour the shared upload's material would have carried, stored 0..1 as the
            // colorize shaders' instance colour expects (they linearise it where their material does).
            const auto& rgb = *piece.colour;
            renderer.set_unit_colorization(entity, {static_cast<float>(rgb[0]) / 255.0F,
                static_cast<float>(rgb[1]) / 255.0F, static_cast<float>(rgb[2]) / 255.0F});
            ++team_colour_variants_;
        }
        if (piece.upload->pose) {
            if (!piece.shield && !piece.cloak) ++skinned_instances_;
            const auto posed = renderer.set_skin_pose(entity, piece.upload->renderer_asset, *piece.upload->pose);
            if (!posed) upload_failures_.push_back("entity " + std::to_string(entity) + " bind pose: "
                                                   + core::format_diagnostic(posed.error()));
            if (piece.idle) animated_instances_.push_back({entity, piece.upload->renderer_asset, *piece.idle});
            if (piece.live_clip) {
                live_clip_instances_.push_back({*piece.live, entity, piece.upload->renderer_asset, piece.skin_attachment});
                clip_rest_.insert_or_assign(piece.upload->renderer_asset, *piece.upload->pose);
            }
        }
        const auto& low = piece.upload->minimum;
        const auto& high = piece.upload->maximum;
        if (low[0] > high[0]) continue;
        if (piece.live) grow_pick_bounds(*piece.live, piece.local, low, high, !piece.shield && !piece.cloak && !piece.gate);
        for (int corner = 0; corner < 8; ++corner) {
            const std::array<float, 3> source_corner{(corner & 1) ? high[0] : low[0], (corner & 2) ? high[1] : low[1],
                                                     (corner & 4) ? high[2] : low[2]};
            const std::array<float, 3> world = apply(piece.source, source_corner);
            const std::array<float, 3> render{world[0], world[2], -world[1]};
            const float distance = view.distance(render);
            if (debug_piece_range && piece_index >= debug_piece_range->first && piece_index < debug_piece_range->second)
                debug_farthest = std::max(debug_farthest, distance);
        }
    }
    batch.commit.next_piece = pieces.size();
    return true;
}

void SpacePopulation::apply_camera_fade(GodotRenderer& renderer, const viewer::SpaceCameraFade& fade,
                                        const std::set<std::size_t>& retreat_slots) {
    for (auto& object : camera_objects_) {
        const float opacity = fade.opacity(object.position, false);
        if (object.opacity == opacity) continue;
        renderer.set_object_opacity(object.parts, opacity);
        object.opacity = opacity;
    }

    // Leave the cached fog/cloak opacity intact. Reapply the camera factor after the live step,
    // restoring the current base even for a slot that just left the frame or joined the retreat.
    std::set<std::size_t> faded;
    for (const auto ship : posed_ships_) {
        if (!live_transforms_[ship] || retreat_slots.contains(ship)) continue;
        const float factor = fade.opacity(apply(*live_transforms_[ship], {}), backdrop_ships_[ship]);
        if (factor >= 1.0F) continue;
        renderer.set_object_opacity(piece_index_.entities(ship), factor * piece_index_.opacity(ship));
        faded.insert(ship);
    }
    for (const auto ship : camera_faded_ships_) {
        if (!faded.contains(ship))
            renderer.set_object_opacity(piece_index_.entities(ship), piece_index_.opacity(ship));
    }
    camera_faded_ships_.swap(faded);
}

bool SpacePopulation::finish_composed_range(ComposeContext& context, bool appending, sim::AssetId next_asset,
    sim::EntityId next_entity, std::size_t receiving_before, std::size_t variant_failures_before, float debug_farthest,
    const std::size_t first_piece, const std::size_t first_clip) {
    auto& renderer = context.renderer;
    const auto& camera = context.camera;
    std::optional<core::load_profile::DetailScope> finish_phase; // detail only: the parts of the closing pass
    finish_phase.emplace(core::load_profile::Phase::finish_piece_index);
    if (appending) {
        // An appended ship adds rows and changes no earlier ship's pieces, clips or marks (what append_model_proxies relies
        // on too): the index is extended, not rebuilt over every piece composed so far for each arriving slot.
        append_piece_index(first_piece, first_clip);
        attachment_marks_.extend(hardpoint_states_);
    } else {
        rebuild_piece_index();
        attachment_marks_.configure(hardpoint_states_);
    }
    instances_.reserve(pieces_.size());
    finish_phase.emplace(core::load_profile::Phase::finish_refresh_instances);
    refresh_instances();
    finish_phase.reset();
    if (appending) {
        next_arrival_asset_ = next_asset;
        next_arrival_piece_ = next_entity;
        schedule_arrival_sample();
    }
    finish_phase.emplace(core::load_profile::Phase::finish_lighting);
    shadow_receiving_ += renderer.shadow_receiving_materials() - receiving_before;
    shadow_variant_failures_ += renderer.shadow_variant_failures() - variant_failures_before;
    if (options_.policy != lighting::Policy::off && options_.sets_light) {
        shadow_max_distance_ = space_shadow_reach(active_render_profile(), debug_farthest, camera.far_plane);
        lighting_.shadow_max_distance = shadow_max_distance_;
        renderer.set_lighting(lighting_);
    }
    // The first attached-effect plan: every placement, the debug ship
    // included, with every hardpoint intact (#136).
    finish_phase.emplace(core::load_profile::Phase::finish_attached_effects);
    if (options_.attached_effects && !options_.attached_effects(*this)) {
        failure_ = "space attached effect preparation failed";
        return false;
    }
    finish_phase.reset();
    composed_ = true;
    // The debug ship's states then go through the hook #72 drives, so each
    // one starts or stops emitters as a live change would, before the first
    // frame.
    if (!appending && options_.debug_ship) {
        for (const auto& [hardpoint, state] : options_.debug_ship->hardpoint_states) {
            if (!set_hardpoint_state(scene_->placements.size() - 1, hardpoint, state)) {
                if (failure_.empty()) {
                    failure_ = "--eawr-space-hardpoint-state: " + hardpoint + " is not a hardpoint of "
                        + options_.debug_ship->object_id;
                }
                return false;
            }
        }
    }
    return true;
}

bool SpacePopulation::enqueue_compose_range(std::shared_ptr<ComposeOwner> owner,
    const sim::AssetId first_asset_id, const sim::EntityId first_entity_id, const EnqueueLoadStep& enqueue,
    const AppendRange* append_range, ComposeBatch* shared_batch) {
    // #5097 PR 2: the same steps also run a live append (`append_range`), spread over the frames of a battle. It adds ships
    // after the first_ship / first_decision it names, has no load progress, texture budget, read-ahead start or pin release,
    // and closes with the appending form of the finish pass. `shared_batch` is the append's own batch (its texture cache
    // already points at the read-ahead of its ticket).
    const bool appending = append_range != nullptr;
    struct Range final {
        std::shared_ptr<ComposeOwner> owner;
        ComposeBatch own_batch;
        ComposeBatch& batch;
        std::size_t receiving_before{};
        std::size_t variant_failures_before{};
        AppendRange append{};
        explicit Range(ComposeBatch* shared) : batch(shared ? *shared : own_batch) {}
    };
    struct Cursor final {
        TeamColour colour{};
        std::optional<std::size_t> live_ship{};
        const assets::Model* model{};
        std::size_t first_piece{};
        bool cloak_ship{};
        bool drawn{};
        ComposeBatch::Layout* layout{};
        std::size_t missing_before{};
        std::size_t bounds_before{};
        std::size_t attachment_issues{}; // the decision's issues before its attachments
        std::size_t placement_issues{};
    };
    auto range = std::make_shared<Range>(shared_batch);
    range->owner = std::move(owner);
    if (appending) range->append = *append_range;
    std::function<void(const BattleFiles&)> counted;
    if (!appending) counted = std::exchange(on_files_counted_, {}); // goes with the steps when the load is dropped
    prepare_compose_slots(appending);
    if (!appending) range->batch.layout_by_ship.resize(options_.placed_ships.size());
    // Initial compose only: the ships' models decode on reader threads while the classification steps run. The steps ask the
    // model store for each ship's model in ship order; a model a reader has or will have is waited for by frames (as the
    // environment's placements do), not read, parsed and hashed by the main thread. `ship_models[i]` is the file offered for
    // ship i (empty: none), `taken` once the ship's step has asked the store for it.
    struct ModelAhead final {
        std::unique_ptr<scene::ModelPrefetch> readers;
        std::vector<std::string> ship_models;
    };
    std::shared_ptr<ModelAhead> model_ahead;
    if (!appending && options_.model_prefetch && options_.catalog != nullptr) {
        try {
            auto ahead = std::make_shared<ModelAhead>();
            scene::ModelPrefetchOptions model_options;
            model_options.solid_state = options_.model_prefetch_solid_state;
            ahead->readers = std::make_unique<scene::ModelPrefetch>(range->owner->context.filesystem, model_options);
            const scene::AssetAccess access = range->owner->context.cache.access();
            const assets::MapKind kind = domain() == sim::tactical::BattleDomain::land ? assets::MapKind::land : assets::MapKind::space;
            std::map<std::string, std::string> model_of_object;
            ahead->ship_models.reserve(options_.placed_ships.size());
            for (const auto& ship : options_.placed_ships) {
                const auto [found, inserted] = model_of_object.try_emplace(ship.object_id);
                if (inserted) found->second = scene::placement_model_path(*options_.catalog, access, ship.object_id, kind);
                ahead->ship_models.push_back(found->second);
                if (!found->second.empty()) ahead->readers->offer(found->second);
            }
            model_ahead = std::move(ahead);
        } catch (const std::exception&) {
            model_ahead.reset(); // no reader thread: the steps decode as before
        }
    }
    // The classification is one step per ship and a closing pass; the rest of the set-up and the per-decision steps
    // follow in a step of their own, which queues them behind the classification. Same order and results as inline.
    struct ClassifyStep final {
        SpacePopulation* population;
        std::shared_ptr<Range> range;
        std::size_t ship_index;
        bool appending;
        std::shared_ptr<ModelAhead> model_ahead;
        EnqueueLoadStep enqueue;
        std::chrono::steady_clock::time_point since{std::chrono::steady_clock::now()};
        bool operator()() const {
            const std::string& ahead_model = model_ahead && ship_index < model_ahead->ship_models.size()
                ? model_ahead->ship_models[ship_index] : std::string{};
            // A reader is decoding this ship's model now (or is next in line for it): wait by frames. A wait that outlasts
            // every plausible decode falls through to the step's own decode.
            if (!ahead_model.empty() && model_ahead->readers->pending(ahead_model)
                && std::chrono::steady_clock::now() - since < std::chrono::seconds(60)) {
                enqueue(*this);
                wait_load_worker();
                return true;
            }
            core::load_profile::Scope scope(core::load_profile::Phase::compose_classify);
            const auto decisions_before = population->decisions_.size();
            const bool ok = population->classify_arrival(range->owner->context, ship_index,
                appending ? nullptr : &range->batch);
            if (appending) {
                // A proxy copy appended between steps pushes its own hardpoint states at the end: keep them aligned with
                // the decisions, and size this ship's now (its attachment marks are taken from them).
                population->hardpoint_states_.resize(population->decisions_.size());
                for (std::size_t decision = decisions_before; decision < population->decisions_.size(); ++decision)
                    population->hardpoint_states_[decision].assign(population->decisions_[decision].hardpoints.size(), scene::HardpointState::intact);
            }
            if (!ahead_model.empty()) model_ahead->readers->taken(ahead_model);
            return ok;
        }
    };
    for (std::size_t ship_index = appending ? range->append.first_ship : 0; ship_index < options_.placed_ships.size(); ++ship_index) {
        enqueue(ClassifyStep{this, range, ship_index, appending, model_ahead, enqueue});
    }
    enqueue([this, range, appending, model_ahead] {
        core::load_profile::Scope scope(core::load_profile::Phase::compose_classify);
        const bool ok = finish_classify(range->owner->context, appending ? range->append.first_decision : 0);
        // Every ship's model has been asked for: the readers are idle; stop them (this joins) and drop any model nobody took.
        if (model_ahead) model_ahead->readers->finish();
        if (!appending) {
            if (const auto classified = std::exchange(on_classified_, {}); ok && classified) classified();
        }
        return ok;
    });
    // Ahead of the steps that make the first texture of a ship. Most decisions repeat a type and cost one lookup.
    if (counted) {
        struct CountStep final {
            SpacePopulation* population;
            std::shared_ptr<Range> range;
            std::shared_ptr<FileCount> count;
            std::function<void(const BattleFiles&)> counted;
            EnqueueLoadStep enqueue;
            std::size_t first{};
            bool operator()() const {
                constexpr std::size_t decisions_per_step = 2048;
                const std::size_t last = first + decisions_per_step;
                population->count_files(range->owner->context, *count, first, last);
                if (last < population->decisions_.size()) {
                    CountStep next = *this;
                    next.first = last;
                    enqueue(std::move(next));
                } else {
                    counted(with_mounted_models(count->files, count->models, count->mounted));
                }
                return true;
            }
        };
        enqueue(CountStep{this, range, std::make_shared<FileCount>(), counted, enqueue});
    }
    enqueue([this, range, first_asset_id, first_entity_id, enqueue, appending] {
        auto& initial_context = range->owner->context;
        auto& initial_renderer = initial_context.renderer;
        range->receiving_before = initial_renderer.shadow_receiving_materials();
        range->variant_failures_before = initial_renderer.shadow_variant_failures();
        // A live append keeps the lighting the scene already has: resetting it here would widen the shadow distance to the far
        // plane for every frame between this step and the closing one (the whole compose), about 1.4 times the draw calls.
        if (!appending && options_.policy != lighting::Policy::off && options_.sets_light) {
            lighting_ = space_populate_detail::lighting_state(options_, initial_context.camera.far_plane);
            initial_renderer.set_lighting(lighting_);
        }
        range->batch.next_asset = std::max(first_asset, first_asset_id);
        if (!appending) {
            range->batch.textures.set_budget(options_.compose_texture_budget_bytes);
            if (options_.texture_prefetch) {
                // The offers are a stat and a few string compares per surface: a slice of decisions per step, ahead of the
                // decisions' own steps (queued below), keeps this step short on a battle of thousands of ships.
                begin_texture_prefetch(range->owner->context, range->batch);
                if (options_.attract_texture_plan && options_.model_prefetch && options_.model_prefetch_solid_state) {
                    auto& plan = range->batch.attachments;
                    plan = std::make_unique<ComposeBatch::AttachmentPlan>();
                    // The hull readers have joined. Read a small number of attachment
                    // models beside the existing texture work, in first-use order.
                    scene::ModelPrefetchOptions options;
                    options.solid_state = true;
                    options.fixed_readers = 2;
                    options.window_bytes = 16U << 20U;
                    try {
                        plan->readers = std::make_unique<scene::ModelPrefetch>(initial_context.filesystem, options);
                    } catch (const std::exception&) {
                        // Normal demand loading remains authoritative.
                    }
                }
                constexpr std::size_t offers_per_step = 96;
                for (std::size_t first = 0; first < decisions_.size(); first += offers_per_step) {
                    enqueue([this, range, first] {
                        offer_texture_prefetch(range->owner->context, range->batch, first, first + offers_per_step);
                        if (auto& plan = range->batch.attachments) {
                            const auto last = std::min(first + offers_per_step, decisions_.size());
                            for (auto index = first; index < last; ++index)
                                plan->offer(range->owner->context, decisions_[index]);
                        }
                        return true;
                    });
                }
            }
        }
        if (!appending && options_.compose_models_ahead && options_.model_prefetch_solid_state) {
            scene::ModelPrefetchOptions options; // the default window: at most 64 MiB of models read and not yet asked for
            options.solid_state = true;
            options.fixed_readers = ComposeBatch::ModelsAhead::reader_count;
            options.reoffer_taken = true;
            try {
                auto ahead = std::make_unique<ComposeBatch::ModelsAhead>();
                ahead->readers = std::make_unique<scene::ModelPrefetch>(initial_context.filesystem, options);
                range->batch.models_ahead = std::move(ahead);
            } catch (const std::exception&) {
                // No reader thread: every step reads its own model, as before.
            }
        }
        hardpoint_states_.resize(decisions_.size());
        if (!range->batch.prefetch) range->batch.index_ships(live_decisions_, decisions_.size());
        MenuTimeline::mark("attract_load_population_classified");
        // The decisions to compose: all of them for the load; for an append only its own ships' (a proxy copy appended since
        // the classification has decisions after them that are already composed).
        std::vector<std::size_t> to_compose;
        if (appending) {
            for (std::size_t ship = range->append.first_ship; ship < range->append.first_ship + range->append.ship_count; ++ship)
                if (ship < live_decisions_.size() && live_decisions_[ship]) to_compose.push_back(*live_decisions_[ship]);
        } else {
            for (std::size_t decision = 0; decision < decisions_.size(); ++decision) to_compose.push_back(decision);
        }
        // Runs before a decision's own steps: offers the models of the decisions up to `decisions_ahead` further on, then
        // waits by frames while a reader is on this decision's hull. A hull no reader has started is the next step's own.
        struct ModelsAheadStep final {
            SpacePopulation* population;
            std::shared_ptr<Range> range;
            std::size_t decision_index;
            EnqueueLoadStep enqueue;
            std::chrono::steady_clock::time_point since{};
            bool operator()() const {
                auto& ahead = *range->batch.models_ahead;
                const auto& decisions = population->decisions_;
                const auto placed = [&](const std::size_t index) -> const scene::Placement& {
                    return population->scene_->placements[decisions[index].scene_ordinal];
                };
                const std::size_t end = std::min(decision_index + 1 + ComposeBatch::ModelsAhead::decisions_ahead, decisions.size());
                for (; ahead.next < end; ++ahead.next) ahead.offer(range->owner->context, decisions[ahead.next], placed(ahead.next),
                    range->batch.takes_build(ahead.next));
                const auto now = std::chrono::steady_clock::now();
                const auto began = since == std::chrono::steady_clock::time_point{} ? now : since;
                if (decisions[decision_index].role == scene::SpaceRole::drawn && ahead.readers->decoding(placed(decision_index).model_path)
                    && now - began < std::chrono::seconds(60)) {
                    ModelsAheadStep again = *this;
                    again.since = began;
                    enqueue(std::move(again));
                    wait_load_worker();
                }
                return true;
            }
        };
        for (const std::size_t decision_index : to_compose) {
            auto cursor = std::make_shared<Cursor>();
            if (range->batch.models_ahead) enqueue(ModelsAheadStep{this, range, decision_index, enqueue});
            enqueue([this, range, cursor, decision_index, enqueue, appending] {
                auto& context = range->owner->context;
                auto& batch = range->batch;
                auto& cache = context.cache;
                auto& bind_poses = batch.bind_poses;
                auto& pieces = batch.pieces;
                if (!appending && options_.progress) options_.progress(decision_index, decisions_.size());
                // Hints for the decisions before this one that nobody asked for (stealth meshes, skipped surfaces) are dead.
                if (batch.prefetch) {
                    batch.textures.begin_decision(decision_index, options_.attract_texture_plan);
                    batch.prefetch->advance(decision_index);
                }
                // The previous decision's steps (hull units, shell) are done: drop its pins (and, first time, the scene build's).
                if (!appending && options_.release_compose_pins) static_cast<void>(cache.release_raw_pins());
                scene::SpacePlacementDecision& decision = decisions_[decision_index];
                if (decision.role != scene::SpaceRole::drawn) return true;
                hardpoint_states_[decision_index].assign(decision.hardpoints.size(), scene::HardpointState::intact);
                const scene::Placement& placement = scene_->placements[decision.scene_ordinal];
                if (MenuTimeline::enabled()) MenuTimeline::detail("compose hull " + placement.model_path);
                cursor->colour = options_.team_colour ? options_.team_colour(placement) : TeamColour{};
                auto& live_ship = cursor->live_ship;
                live_ship = batch.ship_by_decision[decision_index];
                if (!appending && live_ship) cursor->layout = batch.layout_by_ship[*live_ship];
                ++team_colour_status_[placement.team_colour_status];
                cursor->model = cache.model(placement.model_path);
                if (batch.models_ahead) batch.models_ahead->readers->taken(placement.model_path);
                const auto* model = cursor->model;
                if (model == nullptr) return true;  // drawn implies loaded; kept defensive
                if (live_ship) {
                    core::load_profile::Scope bind_scope(core::load_profile::Phase::compose_bind_pose);
                    auto pose = bind_poses.find(placement.model_path);
                    if (pose == bind_poses.end()) {
                        std::optional<std::vector<animation::BonePose>> bones;
                        if (auto player = animation::Player::create(*model)) {
                            if (auto sampled = player.value().sample({})) bones = std::move(sampled.value().bones);
                        }
                        pose = bind_poses.emplace(placement.model_path, std::move(bones)).first;
                    }
                    if (pose->second) contact_bones_[*live_ship] = *pose->second;
                }
                cursor->first_piece = pieces.size();
                cursor->cloak_ship = live_ship && options_.placed_ships[*live_ship].stealth_shell;
                cursor->drawn = true;
                const auto& colour = cursor->colour;
                const bool cloak_ship = cursor->cloak_ship;
                cursor->missing_before = decision.missing.size();
                cursor->bounds_before = batch.unuploaded_bounds.size();
                if (const auto* layout = cursor->layout; layout && layout->hull_ready
                    && batch.bind_pieces(layout->first, layout->hull_end, *live_ship, decision_index, colour, placement.transform->matrix)) {
                    live_mesh_names_[*live_ship] = live_mesh_names_[layout->ship];
                    return true;
                }
                {
                    core::load_profile::Scope scope(core::load_profile::Phase::compose_hull);
                    const core::load_profile::DetailModelScope compose_timer(placement.model_path,
                        core::load_profile::ModelField::compose);
                    core::load_profile::detail_composed(placement.model_path);
                    compose_hull_pieces(context, batch, decision, decision_index, placement, model, live_ship, colour, cloak_ship,
                        &enqueue, range);
                }
                // Runs after the per-surface steps the call above inserted.
                enqueue([] { MenuTimeline::mark("attract_load_hull"); return true; });
                return true;
            });
            enqueue([this, range, cursor, decision_index] {
                if (!cursor->drawn) return true;
                auto& context = range->owner->context;
                auto& batch = range->batch;
                auto& decision = decisions_[decision_index];
                const auto& placement = scene_->placements[decision.scene_ordinal];
                const auto* model = cursor->model;
                const auto live_ship = cursor->live_ship;
                const bool cloak_ship = cursor->cloak_ship;
                if (auto* layout = cursor->layout; layout && layout->ship == cursor->live_ship) {
                    layout->first = cursor->first_piece;
                    layout->hull_end = batch.pieces.size();
                    layout->hull_ready = decision.missing.size() == cursor->missing_before
                        && batch.unuploaded_bounds.size() == cursor->bounds_before;
                }
                {
                    core::load_profile::Scope scope(core::load_profile::Phase::compose_shell);
                    compose_shell_pieces(context, batch, decision, placement, model, live_ship, cloak_ship);
                }
                MenuTimeline::mark("attract_load_shell");
                return true;
            });
            enqueue([this, range, cursor, decision_index] {
                if (!cursor->drawn) return true;
                auto& context = range->owner->context;
                auto& batch = range->batch;
                auto& decision = decisions_[decision_index];
                const auto& placement = scene_->placements[decision.scene_ordinal];
                const auto* model = cursor->model;
                const auto live_ship = cursor->live_ship;
                const auto first_piece = cursor->first_piece;
                {
                    core::load_profile::Scope scope(core::load_profile::Phase::compose_animation);
                    compose_piece_animation(context, batch, placement, model, live_ship, first_piece);
                }
                MenuTimeline::mark("attract_load_animation");
                return true;
            });
            // A capital ship has dozens of hardpoints, each with its own attached surfaces.
            // Run one hardpoint per step for both initial loads and live appends.
            const auto hardpoint_pass = [this, range, cursor, decision_index](const std::size_t first, const std::size_t end) {
                auto& context = range->owner->context;
                auto& batch = range->batch;
                auto& decision = decisions_[decision_index];
                const auto& placement = scene_->placements[decision.scene_ordinal];
                core::load_profile::Scope scope(core::load_profile::Phase::compose_hardpoints);
                compose_hardpoint_pieces(context, batch, decision, decision_index, placement, cursor->model, cursor->live_ship,
                    cursor->colour, cursor->cloak_ship, first, end);
            };
            const auto hardpoint_close = [this, range, cursor, decision_index] {
                auto& batch = range->batch;
                auto& decision = decisions_[decision_index];
                auto& pieces = batch.pieces;
                auto& debug_piece_range = batch.debug_piece_range;
                if (auto* layout = cursor->layout; layout && layout->ship == cursor->live_ship) {
                    layout->end = pieces.size();
                    // A parent turret can depend on the slot's own idle player. Bind it normally.
                    layout->attachments_ready = layout->hull_ready && !parent_hardpoint_turret_bindings_[layout->ship]
                        && cursor->attachment_issues == cursor->missing_before
                        && (options_.share_ship_builds ? batch.placement_issues == cursor->placement_issues
                                                       : decision.missing.size() == cursor->missing_before)
                        && batch.unuploaded_bounds.size() == cursor->bounds_before;
                    if (layout->attachments_ready)
                        layout->attachment_issues.assign(decision.missing.begin()
                            + static_cast<std::ptrdiff_t>(cursor->attachment_issues), decision.missing.end());
                }
                if (!cursor->live_ship && cursor->first_piece < pieces.size())
                    batch.map_ranges.push_back({decision_index, cursor->first_piece, pieces.size()});
                if (batch.models_ahead) batch.models_ahead->close(decision_index);
                // One line per distinct reason.
                std::sort(decision.missing.begin(), decision.missing.end());
                decision.missing.erase(std::unique(decision.missing.begin(), decision.missing.end()), decision.missing.end());
                if (options_.debug_ship && decision.scene_ordinal == scene_->placements.size() - 1)
                    debug_piece_range = std::pair{cursor->first_piece, pieces.size()};
                MenuTimeline::mark("attract_load_hardpoints");
            };
            enqueue([this, range, cursor, decision_index, enqueue, hardpoint_pass, hardpoint_close] {
                if (!cursor->drawn) return true;
                auto& batch = range->batch;
                auto& missing = decisions_[decision_index].missing;
                cursor->attachment_issues = missing.size();
                cursor->placement_issues = batch.placement_issues;
                if (auto* layout = cursor->layout) {
                    if (layout->ship == cursor->live_ship) layout->attachments_begin = batch.pieces.size();
                    if (layout->attachments_ready
                        && batch.bind_pieces(layout->attachments_begin, layout->end, *cursor->live_ship, decision_index, cursor->colour,
                                             scene_->placements[decisions_[decision_index].scene_ordinal].transform->matrix)) {
                        const auto ship = *cursor->live_ship;
                        missing.insert(missing.end(), layout->attachment_issues.begin(), layout->attachment_issues.end());
                        reuse_attachments(ship, layout->ship);
                        hardpoint_close();
                        return true;
                    }
                }
                const std::size_t count = decisions_[decision_index].hardpoints.size();
                for (std::size_t index = 0; index < count; ++index)
                    enqueue([hardpoint_pass, index] { hardpoint_pass(index, index + 1); return true; });
                enqueue([hardpoint_close] { hardpoint_close(); return true; });
                return true;
            });
        }
        enqueue([this, range, appending] {
            if (!appending && options_.release_compose_pins) static_cast<void>(range->owner->context.cache.release_raw_pins());
            if (!appending && options_.progress) options_.progress(decisions_.size(), decisions_.size());
            if (!appending && options_.compose_digest) report_compose_digest(range->batch);
            if (auto& plan = range->batch.attachments) {
                if (plan->readers) plan->readers->finish();
                if (MenuTimeline::enabled()) {
                    const auto stats = plan->readers ? plan->readers->stats() : scene::ModelPrefetchStats{};
                    MenuTimeline::note("menu_attachments", "reuses=" + std::to_string(plan->reuses)
                        + " models=" + std::to_string(stats.planned) + " ready=" + std::to_string(stats.served_ready)
                        + " peak_bytes=" + std::to_string(stats.held_bytes_peak));
                }
                plan.reset();
            }
            if (auto& ahead = range->batch.models_ahead) {
                ahead->readers->finish();
                report_models_ahead(ahead->readers->stats());
                ahead.reset();
            }
            if (auto& prefetch = range->batch.prefetch) {
                prefetch->finish();
                report_texture_prefetch(prefetch->stats());
                range->batch.textures.set_prefetch(nullptr);
                prefetch.reset();
            }
            MenuTimeline::mark("attract_load_draw_pieces");
            return true;
        });
        // The commit of the composed pieces: the initial load does it in slices of a few milliseconds (one load step
        // each, run again until every piece is committed); a live append commits in one step as before.
        struct CommitStep final {
            SpacePopulation* self;
            std::shared_ptr<Range> range;
            sim::EntityId first_entity_id;
            bool appending;
            EnqueueLoadStep enqueue;
            bool operator()() const {
                auto& context = range->owner->context;
                auto& batch = range->batch;
                if (!batch.commit.entity) {
                    // An append takes its entity ids and piece range now, after any proxy copies appended while it composed.
                    if (appending) {
                        range->append.first_piece = self->pieces_.size();
                        range->append.first_clip = self->live_clip_instances_.size();
                    }
                    batch.commit.entity = appending ? std::max(self->first_entity, self->next_arrival_piece_)
                                                    : std::max(self->first_entity, first_entity_id);
                }
                sim::EntityId next_entity = *batch.commit.entity;
                bool committed = false;
                {
                    core::load_profile::Scope scope(core::load_profile::Phase::compose_commit);
                    committed = self->commit_composed_pieces(context, batch, next_entity, appending ? 0.0 : commit_slice_ms);
                }
                batch.commit.entity = next_entity;
                if (!committed) {
                    enqueue(*this); // the pump's own budget decides whether the next slice runs in this frame
                    return true;
                }
                const float debug_farthest = batch.commit.farthest;
                core::load_profile::Scope scope(core::load_profile::Phase::compose_finish);
                if (appending) {
                    batch.textures.set_prefetch(nullptr);
                    return self->finish_composed_range(context, true, batch.next_asset, next_entity, range->receiving_before,
                        range->variant_failures_before, debug_farthest, range->append.first_piece, range->append.first_clip);
                }
                report_compose_textures(batch.textures.stats());
                report_compose_models(context.cache.model_stats(), self->options_.release_compose_pins);
                const bool ready = self->finish_composed_range(context, false, batch.next_asset, next_entity,
                    range->receiving_before, range->variant_failures_before, debug_farthest);
                if (ready) MenuTimeline::mark("attract_load_population_committed");
                return ready;
            }
        };
        enqueue(CommitStep{this, range, first_entity_id, appending, enqueue});
        return true;
    });
    return true;
}

bool SpacePopulation::compose_range(ComposeContext& context, const std::size_t first_ship,
    const std::size_t first_decision, const sim::AssetId first_asset_id, const sim::EntityId first_entity_id) {
    auto& renderer = context.renderer;
    const auto& camera = context.camera;
    const bool appending = composed_;
    const auto first_piece = pieces_.size();
    const auto first_clip = live_clip_instances_.size();
    prepare_compose_slots(appending);
    std::function<void(const BattleFiles&)> counted;
    if (!appending) counted = std::exchange(on_files_counted_, {}); // also gone when the compose fails
    {
        core::load_profile::Scope scope(core::load_profile::Phase::compose_classify);
        if (!classify_arrivals(context, first_ship, first_decision)) return false;
    }
    if (counted) {
        FileCount count;
        count_files(context, count, 0, decisions_.size());
        counted(with_mounted_models(count.files, count.models, count.mounted));
    }
    // The light exists before any hull upload, so with shadows on every hull
    // compiles the shadow-receiving variant. The distance is refined below.
    const std::size_t receiving_before = renderer.shadow_receiving_materials();
    const std::size_t variant_failures_before = renderer.shadow_variant_failures();
    if (options_.policy != lighting::Policy::off && options_.sets_light) {
        lighting_ = space_populate_detail::lighting_state(options_, camera.far_plane);
        renderer.set_lighting(lighting_);
    }

    ComposeBatch batch;
    batch.next_asset = std::max(first_asset, first_asset_id);
    // Live appends with translated samplers share the initial load's byte limit.
    if (!appending) batch.textures.set_budget(options_.compose_texture_budget_bytes);
    else if (renderer.shader_translation_enabled())
        batch.textures.set_budget(std::min(options_.compose_texture_budget_bytes, compose_texture_default_budget_bytes));
    // The initial compose starts readers. An arrival may borrow an existing read-ahead.
    if (!appending && options_.texture_prefetch) start_texture_prefetch(context, batch);
    // #5097: an arrival whose textures were read ahead takes them from the session's read-ahead (not owned by the batch).
    else if (appending && ahead_in_use_ != nullptr) batch.textures.set_prefetch(ahead_in_use_);
    compose_draw_pieces(context, batch, first_decision, appending);
    if (auto& prefetch = batch.prefetch) {
        prefetch->finish();
        report_texture_prefetch(prefetch->stats());
        batch.textures.set_prefetch(nullptr);
        prefetch.reset();
    }
    auto& next_asset = batch.next_asset;
    sim::EntityId next_entity = std::max(first_entity, first_entity_id);
    {
        core::load_profile::Scope scope(core::load_profile::Phase::compose_commit);
        static_cast<void>(commit_composed_pieces(context, batch, next_entity));
    }
    const float debug_farthest = batch.commit.farthest;
    core::load_profile::Scope scope(core::load_profile::Phase::compose_finish);
    if (!appending) {
        report_compose_textures(batch.textures.stats());
        report_compose_models(context.cache.model_stats(), options_.release_compose_pins);
    }
    return finish_composed_range(context, appending, next_asset, next_entity, receiving_before,
        variant_failures_before, debug_farthest, first_piece, first_clip);
}
GodotRenderer::ProxyResult SpacePopulation::append_model_proxies(GodotRenderer& renderer,
    const std::size_t recipe_ship, const std::span<const Options::PlacedShip> ships) {
    // Copies interleave with a pending live append (their entities, pieces and ships come after its own); only a vector
    // move under the pending steps' references forces it to finish first.
    if (pending_append_ && (scene_->placements.capacity() < scene_->placements.size() + ships.size()
            || decisions_.capacity() < decisions_.size() + ships.size()))
        complete_live_append();
    using Outcome = GodotRenderer::ProxyOutcome;
    if (ships.empty()) return {};
    if (!composed_ || !scene_ || recipe_ship >= live_decisions_.size() || !live_decisions_[recipe_ship]
        || !(options_.placed_ships[recipe_ship].projectile_slot || options_.placed_ships[recipe_ship].launch_slot
            || options_.placed_ships[recipe_ship].death_clone || options_.placed_ships[recipe_ship].breakoff))
        return {Outcome::invalid_recipe, 0, "model_recipe_unavailable"};
    for (const auto& ship : ships) {
        const auto& recipe = options_.placed_ships[recipe_ship];
        if (ship.object_id != recipe.object_id || ship.projectile_slot != recipe.projectile_slot
            || ship.launch_slot != recipe.launch_slot || ship.death_clone != recipe.death_clone
            || ship.breakoff != recipe.breakoff)
            return {Outcome::invalid_recipe, 0, "model_recipe_mismatch"};
    }
    const auto first_ship = options_.placed_ships.size();
    const auto first_piece = pieces_.size();
    const auto first_clip = live_clip_instances_.size();
    const auto first_animated = animated_instances_.size();
    const auto first_decision = decisions_.size();
    const auto first_placement = scene_->placements.size();
    const auto recipe_decision = *live_decisions_[recipe_ship];
    // Turrets can edit a pose independently of clips, including through the parent hull.
    const bool projectile_without_turrets = options_.placed_ships[recipe_ship].projectile_slot
        && !turret_bindings_[recipe_ship] && !parent_hardpoint_turret_bindings_[recipe_ship]
        && hardpoint_turret_bindings_[recipe_ship].empty();
    const auto first_idle = idle_placements_.size();
    const auto first_player = clips_.size();
    std::vector<GodotRenderer::ProxyInstance> proxies;
    std::vector<GatedInstance> pieces;
    std::vector<LiveClipInstance> clips;
    std::vector<AnimatedInstance> animated;
    std::vector<std::map<std::size_t, std::size_t>> idle_maps;
    std::vector<Options::PlacedShip> placements;
    std::vector<scene::Placement> scenes;
    std::vector<scene::SpacePlacementDecision> decisions;
    auto next_entity = next_arrival_piece_;
    GodotRenderer::ProxyResult result;
    bool backend_reserved = false;
    const auto first_index_ships = piece_index_.ship_count();
    const auto first_mark_decisions = attachment_marks_.decisions();
    bool staged_state = false;
    const auto rollback = [&] {
        if (!staged_state) return;
        if (backend_reserved) for (const auto& proxy : proxies) renderer.forget_instance_pose(proxy.entity);
        pieces_.resize(first_piece);
        live_clip_instances_.resize(first_clip);
        animated_instances_.resize(first_animated);
        decisions_.resize(first_decision);
        hardpoint_states_.resize(first_decision);
        idle_placements_.resize(first_idle);
        // Index-keyed idle upload state must not carry over to a placement appended at a reused index.
        if (idle_clean_.size() > first_idle) idle_clean_.resize(first_idle);
        if (idle_last_palette_.size() > first_idle) idle_last_palette_.resize(first_idle);
        clips_.resize(first_player);
        std::erase_if(idle_live_ships_, [&](const auto& entry) { return entry.first >= first_idle; });
        scene_->placements.resize(first_placement);
        options_.placed_ships.resize(first_ship);
        prepare_compose_slots(true);
        piece_index_.truncate(first_index_ships);
        attachment_marks_.truncate(first_mark_decisions);
    };
    try {
        staged_state = true;
        placements.assign(ships.begin(), ships.end());
        idle_maps.resize(ships.size());
        for (std::size_t offset = 0; offset < ships.size(); ++offset) {
            auto& idles = idle_maps[offset];
            const auto copy_idle = [&](const std::size_t source) {
                auto [found, inserted] = idles.emplace(source, idle_placements_.size());
                if (inserted) {
                    auto idle = idle_placements_[source];
                    if (!options_.placed_ships[recipe_ship].projectile_slot)
                        idle.start_frame = placement_start_frame(scenes.back(), clips_[idle.clip]->playable_frames());
                    idle_placements_.push_back(idle);
                    if (idle_live_ships_.contains(source)) idle_live_ships_.emplace(found->second, first_ship + offset);
                }
                return found->second;
            };
            scenes.push_back(scene_->placements[decisions_[recipe_decision].scene_ordinal]);
            scenes.back().scene_ordinal = first_placement + offset;
            scenes.back().entity_id = static_cast<sim::EntityId>(first_placement + offset + 1);
            if (!options_.placed_ships[recipe_ship].projectile_slot)
                scenes.back().record_ordinal = static_cast<std::uint32_t>(map_placements_ + first_ship + offset);
            decisions.push_back(decisions_[recipe_decision]);
            decisions.back().scene_ordinal = first_placement + offset;
            for (const auto index : piece_index_.pieces(recipe_ship)) {
                auto piece = pieces_[index];
                if (next_entity == std::numeric_limits<sim::EntityId>::max()) {
                    rollback();
                    return {Outcome::allocation_failed, 0, "proxy_identity_overflow"};
                }
                const auto source_entity = piece.instance.entity_id;
                piece.instance.entity_id = next_entity++;
                piece.live = first_ship + offset;
                if (piece.gate) piece.gate->decision = first_decision + offset;
                // A fixed bone pose still follows the moving projectile root.
                bool fixed_projectile_pose = projectile_without_turrets;
                for (const auto& entry : space::entries_of(live_clip_instances_, source_entity)) {
                    clips.push_back({first_ship + offset, piece.instance.entity_id, entry.asset});
                    fixed_projectile_pose = false;
                }
                for (const auto& entry : space::entries_of(animated_instances_, source_entity)) {
                    animated.push_back({piece.instance.entity_id, entry.asset, copy_idle(entry.idle)});
                    fixed_projectile_pose = false;
                }
                proxies.push_back({piece.instance.entity_id, source_entity, piece.instance.asset_id, fixed_projectile_pose});
                pieces.push_back(std::move(piece));
            }
            const auto map_binding_idle = [&](const auto& binding) {
                if (binding && binding->idle) static_cast<void>(copy_idle(*binding->idle));
            };
            map_binding_idle(turret_bindings_[recipe_ship]);
            map_binding_idle(parent_hardpoint_turret_bindings_[recipe_ship]);
            for (const auto& [index, binding] : hardpoint_turret_bindings_[recipe_ship]) {
                static_cast<void>(index);
                if (binding.idle) static_cast<void>(copy_idle(*binding.idle));
            }
        }
        // Everything mutable is staged; uploaded assets and immutable clips are shared.
        // Geometric: an exact-size reserve would reallocate and move every existing element on each growth.
        reserve_geometric(pieces_, first_piece + pieces.size());
        reserve_geometric(live_clip_instances_, first_clip + clips.size());
        reserve_geometric(animated_instances_, first_animated + animated.size());
        reserve_geometric(decisions_, first_decision + ships.size());
        reserve_geometric(scene_->placements, first_placement + ships.size());
        reserve_geometric(hardpoint_states_, first_decision + ships.size());
        reserve_geometric(options_.placed_ships, first_ship + ships.size());
        for (auto& placed : placements) options_.placed_ships.push_back(std::move(placed));
        prepare_compose_slots(true);
        for (std::size_t offset = 0; offset < ships.size(); ++offset) {
            const auto ship = first_ship + offset;
            live_decisions_[ship] = first_decision + offset;
            hull_surface_assets_[ship] = hull_surface_assets_[recipe_ship];
            live_models_[ship] = live_models_[recipe_ship];
            live_mesh_names_[ship] = live_mesh_names_[recipe_ship];
            // Retirement clears a ship's clip indices. Give each copy its own
            // shared owner so retiring one never clears a sibling's animation.
            const auto copy_clip = [&](const auto index) -> std::optional<std::size_t> {
                if (!index) return std::nullopt;
                const auto player = clips_[*index];
                const auto copied = clips_.size();
                clips_.push_back(player);
                return copied;
            };
            live_clips_[ship] = copy_clip(live_clips_[recipe_ship]);
            if (const auto recipe = capture_clips_.find(recipe_ship); recipe != capture_clips_.end())
                capture_clips_.insert_or_assign(ship, recipe->second);
            else capture_clips_.erase(ship);
            if (const auto recipe = base_power_clips_.find(recipe_ship); recipe != base_power_clips_.end())
                base_power_clips_.insert_or_assign(ship, recipe->second);
            else base_power_clips_.erase(ship);
            live_alternate_clips_[ship] = copy_clip(live_alternate_clips_[recipe_ship]);
            live_bounds_[ship] = live_bounds_[recipe_ship];
            live_hull_bounds_[ship] = live_hull_bounds_[recipe_ship];
            live_alternate_counts_[ship] = live_alternate_counts_[recipe_ship];
            live_damage_stages_[ship] = live_damage_stages_[recipe_ship];
            live_has_alternates_[ship] = live_has_alternates_[recipe_ship];
            live_effect_alternates_[ship] = live_effect_alternates_[recipe_ship];
            live_death_clone_[ship] = options_.placed_ships[ship].death_clone;
            backdrop_ships_[ship] = backdrop_ships_[recipe_ship];
            contact_bones_[ship] = contact_bones_[recipe_ship];
            const auto copy_binding = [&](auto binding) {
                if (binding) {
                    binding->applied.reset();
                    if (binding->idle) binding->idle = idle_maps[offset].at(*binding->idle);
                }
                return binding;
            };
            turret_bindings_[ship] = copy_binding(turret_bindings_[recipe_ship]);
            parent_hardpoint_turret_bindings_[ship] = copy_binding(parent_hardpoint_turret_bindings_[recipe_ship]);
            hardpoint_turret_bindings_[ship] = hardpoint_turret_bindings_[recipe_ship];
            for (auto& [index, binding] : hardpoint_turret_bindings_[ship]) {
                static_cast<void>(index);
                binding.applied.reset();
                if (binding.idle) binding.idle = idle_maps[offset].at(*binding.idle);
            }
            decisions_.push_back(std::move(decisions[offset]));
            scene_->placements.push_back(std::move(scenes[offset]));
            hardpoint_states_.push_back(hardpoint_states_[recipe_decision]);
        }
        pieces_.insert(pieces_.end(), pieces.begin(), pieces.end());
        live_clip_instances_.insert(live_clip_instances_.end(), clips.begin(), clips.end());
        animated_instances_.insert(animated_instances_.end(), animated.begin(), animated.end());
        append_piece_index(first_piece, first_clip);
        attachment_marks_.extend(hardpoint_states_);
        result = renderer.reserve_proxy_instances(proxies);
        if (result.outcome != Outcome::reserved) { rollback(); return result; }
        backend_reserved = true;
        // Only non-allocating publication remains after successful backend admission.
        next_arrival_piece_ = next_entity;
        schedule_arrival_sample();
        result.first_slot = first_ship;
        return result;
    } catch (const std::bad_alloc&) {
        rollback();
        return {Outcome::allocation_failed, result.bytes, "proxy_population_allocation"};
    }
}

std::optional<std::uint64_t> SpacePopulation::live_copy_bytes(const GodotRenderer& renderer,
    const std::size_t ship) const {
    std::vector<sim::AssetId> assets;
    for (const auto index : piece_index_.pieces(ship)) assets.push_back(pieces_[index].instance.asset_id);
    return renderer.model_copy_bytes(assets);
}

// ---- #5097 PR 2: a live append spread over frames ---------------------------------------------------------------------
namespace {
// Placements and decisions kept free for appends that interleave with a pending live append.
constexpr std::size_t append_reserve = 4096;
} // namespace

struct SpacePopulation::PendingAppend final {
    // Declared in the order the pieces depend on each other: the steps (last) are dropped first, the batch before the
    // owner whose cache and map it borrows.
    assets::Map map;
    std::shared_ptr<ComposeOwner> owner;
    ComposeBatch batch;
    std::deque<LoadStep> steps;
    std::size_t inserted{};
    bool running{};
};

SpacePopulation::SpacePopulation(Options options) : options_(std::move(options)) {}

SpacePopulation::~SpacePopulation() = default;

bool SpacePopulation::begin_live_append(GodotRenderer& renderer, const vfs::Vfs& filesystem,
    const std::span<const Options::PlacedShip> ships, const std::uint64_t ticket) {
    if (ships.empty()) return true;
    if (!composed_ || !scene_ || !options_.catalog) {
        failure_ = "arrival slots require a composed population";
        return false;
    }
    complete_live_append();
    failure_.clear();
    auto pending = std::make_unique<PendingAppend>();
    AppendRange range;
    range.first_ship = options_.placed_ships.size();
    range.ship_count = ships.size();
    range.first_decision = decisions_.size();
    range.first_piece = pieces_.size();
    range.first_clip = live_clip_instances_.size();
    options_.placed_ships.insert(options_.placed_ships.end(), ships.begin(), ships.end());
    pending->map.source = compose_source_;
    pending->map.kind = domain() == sim::tactical::BattleDomain::land ? assets::MapKind::land : assets::MapKind::space;
    pending->owner = std::make_shared<ComposeOwner>(renderer, pending->map, filesystem, compose_camera_,
        environment_records_, *options_.catalog, options_.map_sha256);
    if (renderer.shader_translation_enabled())
        pending->batch.textures.set_budget(std::min(options_.compose_texture_budget_bytes, compose_texture_default_budget_bytes));
    if (ticket != 0 && ahead_prefetch_ && ahead_tickets_.contains(ticket)) pending->batch.textures.set_prefetch(ahead_prefetch_.get());
    // The steps hold references into these two vectors across frames, so a proxy copy appended meanwhile must not move
    // them: room is reserved here (append_model_proxies finishes the pending append first when it would run out).
    scene_->placements.reserve(scene_->placements.size() + append_reserve);
    decisions_.reserve(decisions_.size() + append_reserve);
    PendingAppend* const raw = pending.get();
    // Child steps run before the caller's continuation, like LoadJob::append.
    const EnqueueLoadStep enqueue = [raw](LoadStep step) {
        if (raw->running) {
            raw->steps.insert(raw->steps.begin() + static_cast<std::ptrdiff_t>(raw->inserted), std::move(step));
            ++raw->inserted;
        } else {
            raw->steps.push_back(std::move(step));
        }
    };
    pending_append_ = std::move(pending);
    last_append_ = AppendState::pending;
    if (!enqueue_compose_range(raw->owner, next_arrival_asset_, next_arrival_piece_, enqueue, &range, &raw->batch)) {
        pending_append_.reset();
        last_append_ = AppendState::failed;
        return false;
    }
    return true;
}

BattleScene::AppendState SpacePopulation::step_live_append(const double budget_ms) {
    if (!pending_append_) return last_append_;
    PendingAppend& pending = *pending_append_;
    const auto started = std::chrono::steady_clock::now();
    const auto fail = [&](const char* why) {
        if (failure_.empty()) failure_ = why;
        pending_append_.reset();
        last_append_ = AppendState::failed;
        return last_append_;
    };
    while (!pending.steps.empty()) {
        LoadStep step = std::move(pending.steps.front());
        pending.steps.pop_front();
        pending.inserted = 0;
        pending.running = true;
        bool ok = false;
        // Trace only (the viewer gives the pump a phase recording): a step over the hitch line says which phases it ran.
        core::load_profile::Recording* const recording = core::load_profile::active;
        std::array<core::load_profile::Cost, core::load_profile::names.size()> before{};
        if (recording != nullptr) before = recording->costs;
        const auto step_started = std::chrono::steady_clock::now();
        try {
            ok = step();
        } catch (...) {
            pending.running = false;
            return fail("a live append step failed");
        }
        pending.running = false;
        if (recording != nullptr) {
            const double step_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - step_started).count();
            if (step_ms >= 30.0) {
                std::vector<std::pair<double, std::size_t>> top;
                for (std::size_t phase = 0; phase < before.size(); ++phase) {
                    const double spent = recording->costs[phase].exclusive_ms - before[phase].exclusive_ms;
                    if (spent >= 3.0) top.emplace_back(spent, phase);
                }
                std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                std::string line;
                for (std::size_t i = 0; i < top.size() && i < 4; ++i)
                    line += std::string(core::load_profile::names[top[i].second]) + "=" + std::to_string(static_cast<long>(top[i].first)) + "ms ";
                godot::UtilityFunctions::print("EAWR live append slow step: ms=", step_ms, " left=",
                    static_cast<std::int64_t>(pending.steps.size()), " ", godot::String::utf8(line.c_str()));
            }
        }
        if (!ok) return fail("a live append step refused");
        if (budget_ms >= 0.0 && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() >= budget_ms)
            break;
    }
    if (!pending.steps.empty()) return AppendState::pending;
    pending_append_.reset();
    last_append_ = AppendState::done;
    return last_append_;
}

void SpacePopulation::complete_live_append() {
    if (!pending_append_) return;
    // Another append (a projectile pool's copies, a launch growth) needs the scene: the pending steps run now, in this frame.
    const auto left = pending_append_->steps.size();
    const auto started = std::chrono::steady_clock::now();
    static_cast<void>(step_live_append(-1.0));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (ms >= 20.0)
        godot::UtilityFunctions::print("EAWR live append flushed: ms=", ms, " steps=", static_cast<std::int64_t>(left));
}

bool SpacePopulation::append_live_ships(GodotRenderer& renderer, const vfs::Vfs& filesystem,
    const std::span<const Options::PlacedShip> ships) {
    if (ships.empty()) return true;
    complete_live_append();
    // The initial compose establishes the scene and stable ship/decision indices.
    if (!composed_ || !scene_ || !options_.catalog) {
        failure_ = "arrival slots require a composed population";
        return false;
    }
    failure_.clear(); // The caller retains any prior failed-type diagnostic separately.
    const auto first_ship = options_.placed_ships.size();
    const auto first_decision = decisions_.size();
    options_.placed_ships.insert(options_.placed_ships.end(), ships.begin(), ships.end());
    assets::Map map;
    map.source = compose_source_;
    map.kind = domain() == sim::tactical::BattleDomain::land ? assets::MapKind::land : assets::MapKind::space;
    std::optional<core::load_profile::DetailScope> cache_phase; // detail only
    cache_phase.emplace(core::load_profile::Phase::append_cache_setup);
    scene::VfsAssetCache cache(filesystem);
    admit_scene_shaders(cache, renderer);
    cache_phase.reset();
    scene::BuildInput input{&map, options_.map_sha256, options_.catalog, cache.access()};
    const scene::ObjectResolver resolve = [&](const std::string_view id, const data::Category category)
        -> std::optional<data::EffectiveObject> {
        auto object = options_.catalog->resolve(id, category);
        return object ? std::optional(std::move(object).value()) : std::nullopt;
    };
    ComposeContext context{renderer, map, filesystem, compose_camera_, environment_records_, cache, input, resolve};
    return compose_range(context, first_ship, first_decision, next_arrival_asset_, next_arrival_piece_);
}

// ---- #5097: the arrival read-ahead ------------------------------------------------------------------------------
namespace {
// Decoded textures of the arrival read-ahead that no append has taken yet. One session-long cap; a hull's textures
// (a few dozen MiB, up to ~250 MiB for the largest modded model) are read in the free time of a queued purchase.
constexpr std::uint64_t arrival_ahead_window_bytes = 640ULL << 20U;
} // namespace

std::uint64_t SpacePopulation::arrival_ahead_begin(const vfs::Vfs& filesystem, const std::span<const Options::PlacedShip> placed) {
    // Safe render thread, the read-ahead off switch and a population that is not a composed live battle: no ticket.
    if (!composed_ || !options_.catalog || !options_.texture_prefetch || placed.empty()) return 0;
    if (!ahead_prefetch_) {
        scene::TexturePrefetchOptions prefetch_options;
        prefetch_options.fixed_readers = options_.texture_prefetch_readers;
        prefetch_options.solid_state = options_.texture_prefetch_solid_state;
        prefetch_options.window_bytes = arrival_ahead_window_bytes;
        prefetch_options.reoffer_taken = true;
        ahead_prefetch_ = std::make_unique<scene::TexturePrefetch>(filesystem, prefetch_options);
    }
    const std::uint64_t ticket = next_ahead_ticket_++;
    // Everything the worker reads is copied here: it runs while the main thread keeps composing and posing.
    auto job = [filesystem = &filesystem, catalog = options_.catalog, source = compose_source_,
                land = domain() == sim::tactical::BattleDomain::land, sha = options_.map_sha256,
                first_record = map_placements_, mesh_detail = options_.mesh_detail,
                ships = std::vector<Options::PlacedShip>(placed.begin(), placed.end())]() -> AheadPlan {
        const auto started = std::chrono::steady_clock::now();
        AheadPlan plan;
        try {
            // No renderer here: the shader admission test stays out, so this plan names every surface the
            // renderer might draw (a superset); a surface only a translated shader draws is read by the append itself.
            plan.pin = std::make_shared<scene::VfsAssetCache>(*filesystem);
            auto& cache = *plan.pin;
            const scene::ObjectResolver resolve = [catalog](const std::string_view id, const data::Category category)
                -> std::optional<data::EffectiveObject> {
                auto object = catalog->resolve(id, category);
                return object ? std::optional(std::move(object).value()) : std::nullopt;
            };
            std::set<std::string> seen;
            const auto offer = [&](const std::string& path, const scene::TextureProcessing processing) {
                if (path.empty()) return;
                if (seen.insert(ComposeTextureCache::key(path, processing)).second) plan.textures.emplace_back(path, processing);
            };
            for (const auto& ship : ships) {
                const data::Definition* definition = catalog->find(ship.object_id, data::Category::game_object);
                auto effective = catalog->resolve(ship.object_id, data::Category::game_object);
                if (definition == nullptr || !effective) continue;
                assets::Map placed_map;
                placed_map.source = source;
                placed_map.kind = land ? assets::MapKind::land : assets::MapKind::space;
                assets::Placement origin;
                origin.key = {source, static_cast<std::uint32_t>(first_record)};
                origin.type_crc = 0U;
                origin.type_resolution = assets::TypeResolution::unique;
                origin.type_candidates.push_back({.logical_name = definition->id, .source = definition->root.source,
                    .model_name = {}, .land_model_name = {}, .space_model_name = {}});
                origin.position = ship.position;
                origin.orientation_degrees = assets::SourceVec3{0.0F, 0.0F, ship.yaw_degrees};
                origin.orientation_status = assets::OrientationStatus::yaw_only;
                placed_map.placements.push_back(std::move(origin));
                scene::BuildInput input{&placed_map, sha, catalog, cache.access()};
                input.live_objects = ship.live_entity != 0;
                scene::Scene built = scene::build(input);
                if (built.placements.size() != 1 || !built.placements.front().composable()) continue;
                scene::Placement placed_unit = std::move(built.placements.front());
                if (ship.construction || (*placed_map.kind == assets::MapKind::land
                        && !effective.value().single_text("Land_Damage_Thresholds").empty()))
                    placed_unit.surfaces = scene::construction_surfaces(cache.access(), placed_unit.model_path);
                placed_unit.scene_ordinal = 0;
                placed_unit.entity_id = 1;
                const auto decision = classify_composed_unit(placed_unit, effective.value(), resolve, ship.ability_proxy_owner, mesh_detail, *placed_map.kind);
                if (decision.role != scene::SpaceRole::drawn) continue;
                plan.drawn = true;
                // The surfaces the append draws, in its order: drawn surfaces, then the hidden damage decals.
                std::vector<std::size_t> surfaces = decision.drawn_surfaces;
                for (const auto& decal : decision.damage_decals)
                    if (decal.selected_lod) surfaces.push_back(decal.surface);
                for (const std::size_t index : surfaces) {
                    if (index >= placed_unit.surfaces.size()) continue;
                    const scene::Surface& surface = placed_unit.surfaces[index];
                    if (surface.effect_missing) continue;
                    if (ship.stealth_shell && cloak_shell_surface(surface.mesh_name, surface.shader)) continue;
                    std::string texture_path;
                    for (const scene::TextureBinding& binding : surface.textures)
                        if (ieq(binding.parameter, "BaseTexture")) texture_path = binding.resolved;
                    const scene::LegacySelector* const selector = scene::material_selector(surface);
                    offer(texture_path, selector != nullptr ? space_base_processing_for(*selector) : scene::TextureProcessing::none);
                    if (selector == nullptr) continue;
                    for (const SampledBinding& slot : sampled_bindings(*selector))
                        for (const scene::TextureBinding& binding : surface.textures)
                            if (ieq(binding.parameter, slot.name) && !binding.resolved.empty())
                                offer(binding.resolved, binding_processing_for(slot.normal));
                }
                // Attached hardpoint models are decoded now (pinned by `plan.pin` until the append used them).
                for (const auto& hardpoint : decision.hardpoints) {
                    if (hardpoint.model.empty()) continue;
                    const std::string path = assets::resolve_model(*filesystem, hardpoint.model, "arrival read-ahead");
                    const assets::Model* attached = path.empty() ? nullptr : cache.model(path);
                    if (attached == nullptr) continue;
                    plan.models.push_back(path);
                    // The textures the append reads for the attached model's surfaces (compose_hardpoint_pieces), so
                    // that no step decodes them (and builds their mip chains) on the main thread.
                    for (const assets::Mesh& mesh : attached->meshes) {
                        if (!mesh.visible) continue;
                        for (const assets::Submesh& submesh : mesh.submeshes) {
                            if (scene::is_shadow_volume_shader(submesh.shader)) continue;
                            const auto [selector, missing] = scene::mounted_selector(*filesystem, submesh.shader);
                            if (missing || selector == nullptr) continue;
                            for (const assets::MaterialParameter& parameter : submesh.parameters) {
                                const auto* name = std::get_if<std::string>(&parameter.value);
                                if (name == nullptr || name->empty()) continue;
                                if (ieq(parameter.name, "BaseTexture")) {
                                    offer(assets::resolve_texture(*filesystem, *name, "arrival read-ahead"), space_base_processing_for(*selector));
                                    continue;
                                }
                                for (const SampledBinding& slot : sampled_bindings(*selector))
                                    if (ieq(parameter.name, slot.name))
                                        offer(assets::resolve_texture(*filesystem, *name, "arrival read-ahead"), binding_processing_for(slot.normal));
                            }
                        }
                    }
                }
            }
        } catch (const std::exception&) {
            plan.drawn = false; // the append decodes everything itself, as before
        }
        plan.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return plan;
    };
    AheadTicket entry;
    entry.plan = std::async(std::launch::async, std::move(job));
    ahead_tickets_.emplace(ticket, std::move(entry));
    return ticket;
}

BattleScene::AheadState SpacePopulation::arrival_ahead_poll(const std::uint64_t ticket) {
    const auto found = ahead_tickets_.find(ticket);
    if (found == ahead_tickets_.end() || !ahead_prefetch_) return AheadState::failed;
    AheadTicket& entry = found->second;
    if (entry.state != AheadState::pending) return entry.state;
    if (!entry.offered) {
        // One ticket reads its textures at a time, the oldest first: "nothing pending" then means this ticket is done.
        if (found != ahead_tickets_.begin()) return AheadState::pending;
        if (entry.plan.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return AheadState::pending;
        try {
            entry.result = entry.plan.get();
        } catch (const std::exception&) {
            entry.state = AheadState::failed;
            return entry.state;
        }
        ahead_preflight_ms_ += entry.result.milliseconds;
        if (!entry.result.drawn) {
            entry.state = AheadState::failed;
            return entry.state;
        }
        for (const auto& [path, processing] : entry.result.textures) ahead_prefetch_->offer(path, found->first, processing);
        entry.offered = true;
    }
    if (ahead_prefetch_->pending_count() == 0) entry.state = AheadState::ready;
    return entry.state;
}

void SpacePopulation::arrival_ahead_use(const std::uint64_t ticket, const bool on) {
    ahead_in_use_ = on && ahead_prefetch_ && ahead_tickets_.contains(ticket) ? ahead_prefetch_.get() : nullptr;
}

void SpacePopulation::arrival_ahead_release(const std::uint64_t ticket) {
    ahead_in_use_ = nullptr;
    const auto found = ahead_tickets_.find(ticket);
    if (found == ahead_tickets_.end()) return;
    // Whatever this ticket offered and the append did not ask for (hidden or unsupported surfaces) is dropped.
    if (ahead_prefetch_) ahead_prefetch_->advance(ticket + 1U);
    // A ticket still pending its worker: the future's destructor waits for it; keep nothing past this call.
    ahead_tickets_.erase(found);
}

BattleScene::AheadStats SpacePopulation::arrival_ahead_stats() const {
    AheadStats result;
    result.preflight_ms = ahead_preflight_ms_;
    if (ahead_prefetch_) {
        const auto stats = ahead_prefetch_->stats();
        result.planned = stats.planned;
        result.decoded = stats.decoded;
        result.unplanned = stats.unplanned;
        result.held_bytes_peak = stats.held_bytes_peak;
    }
    return result;
}

} // namespace eawr::presentation::godot_backend
