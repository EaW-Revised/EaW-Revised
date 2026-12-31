#include "space_populate.hpp"
#include "land_damage_assets.hpp"
#include "map_prop_textures.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/presentation/space/script_mesh_hide.hpp"
#include "frame_timer.hpp"
#include "render_profile_viewport.hpp"

#include "family_textures.hpp"
#include "space_populate_internal.hpp"
#include "shield_shell.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

namespace eawr::presentation::godot_backend {
namespace {

} // namespace

// SpacePopulation::SpacePopulation and ~SpacePopulation are in space_populate_arrivals.cpp, where PendingAppend is complete.

void SpacePopulation::prewarm_map_textures(GodotRenderer& renderer, const std::span<const sim::EntityId> props) const {
    const auto surfaces = map_prop_surfaces(options_.placed_ships, hull_surface_assets_, props);
    if (!surfaces.empty()) renderer.prewarm_textures(surfaces);
}

void SpacePopulation::prefetch_damage_textures(GodotRenderer& renderer, const LandDamageAssets& damage) const {
    // Composition already chose and uploaded each surface's material. Only streamed
    // textures can still be pending. Their ordinary submit path installs them in order.
    renderer.prewarm_textures(damage.surfaces(pieces_));
}

std::optional<lighting::Environment> SpacePopulation::environment(
    const assets::Map& map, const std::string_view choice, std::string& failure) {
    if (choice != "map") return lighting::alo_viewer_default_environment();
    if (map.environments.empty()) {
        failure = "--eawr-environment map: the map declares no environment record";
        return std::nullopt;
    }
    std::vector<lighting::RawField> fields;
    for (const auto& field : map.environments.front().fields) fields.push_back({field.id, field.bytes});
    auto candidate = lighting::candidate_environment(fields);
    if (!candidate) failure = "--eawr-environment map: environment 0 does not decode under the candidate mapping";
    return candidate;
}

std::optional<RenderPass> SpacePopulation::pass(const sim::AssetId asset) const {
    const auto found = passes_.find(asset);
    if (found == passes_.end()) return std::nullopt;
    return found->second;
}



std::size_t SpacePopulation::hidden_decals(const std::size_t decision) const {
    if (decision >= decisions_.size() || decision >= hardpoint_states_.size()) return 0;
    const auto& states = hardpoint_states_[decision];
    return static_cast<std::size_t>(std::count_if(decisions_[decision].damage_decals.begin(),
        decisions_[decision].damage_decals.end(), [&](const auto& decal) {
            return decal.hardpoint >= states.size() || !scene::hardpoint_art(states[decal.hardpoint]).damage_decal;
        }));
}

bool SpacePopulation::set_hardpoint_state(const std::uint64_t scene_ordinal, const std::string_view hardpoint,
                                          const scene::HardpointState state) {
    bool found = false;
    bool changed = false;
    for (std::size_t index = 0; index < decisions_.size() && index < hardpoint_states_.size(); ++index) {
        const scene::SpacePlacementDecision& decision = decisions_[index];
        if (decision.scene_ordinal != scene_ordinal) continue;
        for (std::size_t entry = 0; entry < decision.hardpoints.size() && entry < hardpoint_states_[index].size(); ++entry) {
            if (!ieq(decision.hardpoints[entry].hardpoint, hardpoint)) continue;
            changed = changed || hardpoint_states_[index][entry] != state;
            hardpoint_states_[index][entry] = state;
            found = true;
        }
    }
    if (!found) return false;
    refresh_instances();
    if (changed && composed_ && options_.attached_effects && !options_.attached_effects(*this)) {
        failure_ = "hardpoint " + std::string(hardpoint) + ": the attached effects could not follow its state";
        return false;
    }
    return true;
}

std::span<const scene::HardpointState> SpacePopulation::hardpoint_states(const std::uint64_t scene_ordinal) const {
    for (std::size_t index = 0; index < decisions_.size() && index < hardpoint_states_.size(); ++index) {
        if (decisions_[index].scene_ordinal == scene_ordinal) return hardpoint_states_[index];
    }
    return {};
}

bool SpacePopulation::is_marker(const std::uint64_t scene_ordinal) const {
    return std::any_of(decisions_.begin(), decisions_.end(), [&](const scene::SpacePlacementDecision& decision) {
        return decision.scene_ordinal == scene_ordinal && decision.role == scene::SpaceRole::marker;
    });
}

bool SpacePopulation::attached_art_shown(const GatedInstance& piece) const {
    if (!piece.gate || piece.gate->art != HardpointGate::Art::attached_model || !piece.live) return true;
    const std::size_t ship = *piece.live;
    if (ship >= contact_bones_.size()) return true;
    return animation::attached_art_shown(piece.gate->bone, contact_bones_[ship]);
}

void SpacePopulation::reuse_attachments(const std::size_t ship, const std::size_t source) {
    hardpoint_turret_bindings_[ship] = hardpoint_turret_bindings_[source];
    // Its decision was copied before the art of `source` was made (WST-12 asks for these files).
    const auto& made = decisions_[*live_decisions_[source]].hardpoints;
    auto& own = decisions_[*live_decisions_[ship]].hardpoints;
    for (std::size_t index = 0; index < std::min(own.size(), made.size()); ++index)
        own[index].attached_model = made[index].attached_model;
}

bool SpacePopulation::switched_off_by_cloak(const GatedInstance& piece, const bool cloaked) const {
    if (!cloaked) return piece.cloak_shown;
    if (!piece.cloak_hidden || !piece.gate || piece.gate->art != HardpointGate::Art::attached_model) return piece.cloak_hidden;
    const HardpointGate& gate = *piece.gate;
    return scene::cloak_hides_hardpoint(decisions_[gate.decision].hardpoints, hardpoint_states_[gate.decision], gate.hardpoint);
}

// Admission at loss uses the composed socket, independent of the last camera
// sample. The current frame is about to hide the original attachment.
bool SpacePopulation::live_attachment_bound(const std::size_t ship, const std::size_t slot) const {
    if (!live_ship_drawn(ship) || live_retired_[ship] || live_death_clone_[ship]
        || options_.placed_ships[ship].placement_preview) return false;
    for (const auto index : piece_index_.pieces(ship)) {
        const auto& piece = pieces_[index];
        if (piece.gate && piece.gate->art == HardpointGate::Art::attached_model && piece.gate->hardpoint == slot
            && (!piece.model_mesh || !live_script_hidden_meshes_[ship].contains(*piece.model_mesh))) return true;
    }
    return false;
}

std::optional<sim::math::Vec3> SpacePopulation::live_hardpoint_anchor(
    const sim::EntityId entity, const std::size_t slot, const std::uint32_t bone) const {
    // Use the occupying model's submitted attachment and posed socket. A retired slot,
    // a hidden attachment or a death clone must never stand in for the live body.
    const auto found = contact_live_ships_.find(entity);
    if (found == contact_live_ships_.end()) return std::nullopt;
    const auto ship = found->second;
    if (!live_ship_drawn(ship) || !live_shown_[ship] || live_death_clone_[ship] || live_stealth_[ship]
        || options_.placed_ships[ship].placement_preview) return std::nullopt;
    const auto decision = *live_decisions_[ship];
    if (slot >= decisions_[decision].hardpoints.size()) return std::nullopt;
    const auto& attachment = decisions_[decision].hardpoints[slot];
    if (!attachment.resolved || (!attachment.model.empty() && !attachment_marks_.shown(decision, slot)))
        return std::nullopt;
    const auto frame = live_bone_frame(entity, bone);
    if (!frame || !frame->visible) return std::nullopt;
    const auto& rows = frame->transform.rows;
    return sim::math::Vec3{rows[0][3], rows[1][3], rows[2][3]};
}

bool SpacePopulation::hide_sub_object(const sim::EntityId entity, const std::string_view name, const bool hidden) {
    const auto found = contact_live_ships_.find(entity);
    if (found == contact_live_ships_.end()) return false;
    const auto ship = found->second;
    if (ship >= live_mesh_names_.size() || !live_mesh_names_[ship]) return false;
    space::set_script_mesh_hidden(*live_mesh_names_[ship], live_script_hidden_meshes_[ship], name, hidden);
    return true;
}

void SpacePopulation::rebuild_piece_index() {
    idle_instance_index_dirty_ = true;
    piece_index_.rebuild(live_decisions_.size(), pieces_, live_clip_instances_, [](const GatedInstance& piece) {
        return !piece.shield && !piece.cloak && (!piece.gate || piece.gate->art != HardpointGate::Art::attached_model);
    });
}

void SpacePopulation::append_piece_index(const std::size_t first_piece, const std::size_t first_clip) {
    idle_instance_index_dirty_ = true;
    piece_index_.append(live_decisions_.size(), pieces_, first_piece, live_clip_instances_, first_clip,
        [](const GatedInstance& piece) {
            return !piece.shield && !piece.cloak && (!piece.gate || piece.gate->art != HardpointGate::Art::attached_model);
        });
}

void SpacePopulation::gather_frame_pieces() {
    piece_index_.gather(pieces_.size(),
        [this](const std::size_t ship) {
            return ship >= live_shown_.size() || (live_shown_[ship] && !live_pieces_later_[ship]);
        }, frame_pieces_);
}

void SpacePopulation::refresh_instances(const particles::StepExecutor* workers, const bool pieces_gathered) {
    FrameTimer timer(trace_frames_ ? &refresh_ms_ : nullptr);
    instances_.clear();
    std::uint64_t shells = 0;
    std::uint64_t cloaks = 0;
    std::uint64_t domes = 0;
    std::uint64_t dome_surfaces = 0;
    // A placement's dome and cone are adjacent, and all their surfaces belong to one shield.
    std::optional<std::size_t> last_dome;
    const auto count_dome = [&](const std::optional<std::size_t> ship) {
        ++dome_surfaces;
        if (last_dome != ship) ++domes;
        last_dome = ship;
    };
    attachment_marks_.clear();
    if (!pieces_gathered) gather_frame_pieces();
    if (!workers) {
        for (const std::size_t index : frame_pieces_) {
            const GatedInstance& piece = pieces_[index];
            if (piece.live && *piece.live < live_shown_.size() && !live_shown_[*piece.live]) continue;
            if (piece.live && piece.model_mesh && *piece.live < live_script_hidden_meshes_.size()
                && live_script_hidden_meshes_[*piece.live].contains(*piece.model_mesh)) continue;
            if (piece.live && piece.alternate && *piece.alternate != live_alternates_[*piece.live]) continue;
            if (piece.shield) {
                if (piece.dome_upgraded) {
                    const auto dome = piece.live ? live_domes_.find(*piece.live) : live_domes_.end();
                    if (dome == live_domes_.end() || dome->second != *piece.dome_upgraded) continue;
                    count_dome(piece.live);
                } else if (!piece.live || *piece.live >= live_defend_.size() || !live_defend_[*piece.live]) continue;
                ++shells;
            }
            // WST-12: the cloak swaps the hull and hardpoints for the STEALTH sub-object.
            const bool cloaked = piece.live && *piece.live < live_stealth_.size() && live_stealth_[*piece.live];
            if (piece.cloak) {
                if (!cloaked) continue;
                ++shells;
                ++cloaks;
            }
            if (switched_off_by_cloak(piece, cloaked)) continue;
            if (piece.blast_charged) {
                const auto& shown = *piece.blast_charged ? live_blast_charged_ : live_blast_charging_;
                if (!piece.live || *piece.live >= shown.size() || !shown[*piece.live]) continue;
                ++blast_meshes_shown_[*piece.blast_charged ? "charged" : "buildup"];
            }
            if (piece.gate) {
                const HardpointGate& gate = *piece.gate;
                const scene::HardpointArt art = scene::hardpoint_art(hardpoint_states_[gate.decision][gate.hardpoint]);
                const bool visible = gate.art == HardpointGate::Art::attached_model ? art.attached_model
                    : gate.art == HardpointGate::Art::damage_decal ? art.damage_decal
                    : hardpoint_states_[gate.decision][gate.hardpoint] != scene::HardpointState::destroyed;
                if (!visible || !attached_art_shown(piece)) continue;
                if (gate.art == HardpointGate::Art::attached_model) attachment_marks_.mark(gate.decision, gate.hardpoint);
            }
            instances_.push_back(piece.instance);
        }
    } else {
        piece_counts_.assign(frame_pieces_.size(), 0);
        auto& counts = piece_counts_;
        const auto visible = [&](const std::size_t slot) {
            const auto& piece = pieces_[frame_pieces_[slot]];
            if (piece.live && *piece.live < live_shown_.size() && !live_shown_[*piece.live]) return false;
            if (piece.live && piece.model_mesh && *piece.live < live_script_hidden_meshes_.size()
                && live_script_hidden_meshes_[*piece.live].contains(*piece.model_mesh)) return false;
            if (piece.live && piece.alternate && *piece.alternate != live_alternates_[*piece.live]) return false;
            if (piece.shield) {
                if (piece.dome_upgraded) {
                    const auto dome = piece.live ? live_domes_.find(*piece.live) : live_domes_.end();
                    if (dome == live_domes_.end() || dome->second != *piece.dome_upgraded) return false;
                    counts[slot] |= 16;
                } else if (!piece.live || *piece.live >= live_defend_.size() || !live_defend_[*piece.live]) return false;
                counts[slot] |= 1;
            }
            // WST-12: the cloak swaps the hull and hardpoints for the STEALTH sub-object.
            const bool cloaked = piece.live && *piece.live < live_stealth_.size() && live_stealth_[*piece.live];
            if (piece.cloak) {
                if (!cloaked) return false;
                counts[slot] |= 2;
            }
            if (switched_off_by_cloak(piece, cloaked)) return false;
            if (piece.blast_charged) {
                const auto& shown = *piece.blast_charged ? live_blast_charged_ : live_blast_charging_;
                if (!piece.live || *piece.live >= shown.size() || !shown[*piece.live]) return false;
                counts[slot] |= *piece.blast_charged ? 4 : 8;
            }
            if (piece.gate) {
                const HardpointGate& gate = *piece.gate;
                const scene::HardpointArt art = scene::hardpoint_art(hardpoint_states_[gate.decision][gate.hardpoint]);
                const bool gate_visible = gate.art == HardpointGate::Art::attached_model ? art.attached_model
                    : gate.art == HardpointGate::Art::damage_decal ? art.damage_decal
                    : hardpoint_states_[gate.decision][gate.hardpoint] != scene::HardpointState::destroyed;
                if (!gate_visible || !attached_art_shown(piece)) return false;
            }
            return true;
        };
        if (!space::prepare_population_visibility(frame_pieces_.size(), piece_visibility_, workers, visible))
            static_cast<void>(space::prepare_population_visibility(frame_pieces_.size(), piece_visibility_, nullptr, visible));
        for (std::size_t slot = 0; slot < frame_pieces_.size(); ++slot) {
            if (counts[slot] & 1) ++shells;
            if (counts[slot] & 16) count_dome(pieces_[frame_pieces_[slot]].live);
            if (counts[slot] & 2) { ++shells; ++cloaks; }
            if (counts[slot] & 4) ++blast_meshes_shown_["charged"];
            if (counts[slot] & 8) ++blast_meshes_shown_["buildup"];
            if (!piece_visibility_[slot]) continue;
            const auto& piece = pieces_[frame_pieces_[slot]];
            if (piece.gate && piece.gate->art == HardpointGate::Art::attached_model)
                attachment_marks_.mark(piece.gate->decision, piece.gate->hardpoint);
            instances_.push_back(piece.instance);
        }
    }
    instance_count_ = instances_.size() - shells;
    attachments_drawn_ = attachment_marks_.count();
    shield_shells_shown_ = std::max(shield_shells_shown_, shells - cloaks - dome_surfaces);
    base_shield_domes_shown_ = std::max(base_shield_domes_shown_, domes);
    stealth_shells_shown_ = std::max(stealth_shells_shown_, cloaks);
}

void SpacePopulation::release(GodotRenderer& renderer) {
    composed_ = false;
    for (const auto& [entity, model] : fog_models_) {
        static_cast<void>(entity);
        for (const auto& piece : model) {
            renderer.forget_instance_pose(piece.instance.entity_id);
            static_cast<void>(renderer.release(piece.instance.asset_id));
        }
    }
    fog_models_.clear();
    fog_drawn_entities_.clear();
    pending_unit_sample_.reset();
    for (const GatedInstance& piece : pieces_) renderer.forget_instance_pose(piece.instance.entity_id);
    for (const sim::AssetId asset : uploaded_) static_cast<void>(renderer.release(asset));
    uploaded_.clear();
    effect_clock_assets_.clear();
    effect_sample_.reset();
    pieces_.clear();
    piece_index_.clear();
    instances_.clear();
    live_clip_instances_.clear();
    clip_rest_.clear();
    held_clips_.clear();
    prepared_clips_.clear();
    pending_clip_poses_ = {};
    parked_ships_.clear();
}



} // namespace eawr::presentation::godot_backend
