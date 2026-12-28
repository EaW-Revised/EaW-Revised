#pragma once

// A surface of a galaxy backdrop or layer model that the view cannot draw is one degradation note, never silent
// (docs/behaviour/walks/gc-presentation.md, WGP-02a). Same code and layer rule as a refused asset (ASD-01). No Godot types,
// so a plain test can run it.

#include "eawr/assets/asset_degrade.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/vfs/vfs.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

[[nodiscard]] inline core::LoadNote surface_skipped_note(const vfs::Vfs& filesystem, const std::string_view path,
                                                         const std::string_view mesh, const std::string_view shader,
                                                         const std::string_view cause) {
    core::LoadNote note;
    note.code = std::string(assets::asset_degraded_code);
    note.classification = core::LoadCategory::unknown_degrade;
    note.file = std::string(path);
    note.layer.mod_id = std::string(core::LoadLayer{}.mod_id);
    if (const auto record = filesystem.stat(path)) {
        // The layer that supplied the model: the ledger reads the mod from here.
        if (!record.value().canonical_path.empty()) note.file = record.value().canonical_path;
        if (!record.value().layer_id.empty()) note.layer.mod_id = record.value().layer_id;
    }
    note.object = std::string(path) + " / " + std::string(mesh);
    note.tag = "surface";
    note.authored_value = std::string(shader);
    note.action = core::LoadAction::skipped_object;
    note.phase = core::LoadPhase::load;
    note.effective_value = "the surface is not drawn; the rest of the model is";
    note.message = "surface " + std::string(mesh) + " (" + std::string(shader) + ") is not drawn: " + std::string(cause);
    return note;
}

// The same for a surface that is drawn but loses a part (a sky's cloud layer): the rest of the surface is drawn.
[[nodiscard]] inline core::LoadNote surface_part_skipped_note(const vfs::Vfs& filesystem, const std::string_view path,
                                                              const std::string_view mesh, const std::string_view shader,
                                                              const std::string_view cause) {
    core::LoadNote note = surface_skipped_note(filesystem, path, mesh, shader, cause);
    note.tag = "surface-part";
    note.action = core::LoadAction::default_used;
    note.effective_value = "the surface is drawn without that part";
    note.message = "surface " + std::string(mesh) + " (" + std::string(shader) + ") is drawn without a part: " + std::string(cause);
    return note;
}

// A planet none of whose surfaces is drawn shows the plain placeholder sphere in its owner's colour: grey for a neutral one.
// Each surface then gets the note that says why it was left out. A planet that keeps at least one surface gets none.
template <typename Surfaces>
[[nodiscard]] std::vector<core::LoadNote> undrawn_planet_notes(const vfs::Vfs& filesystem, const std::string_view path,
                                                               const Surfaces& surfaces) {
    std::vector<core::LoadNote> notes;
    for (const auto& surface : surfaces) {
        if (surface.status == "drawn") return {};
        auto note = surface_skipped_note(filesystem, path, surface.mesh, surface.shader, surface.cause);
        note.effective_value = "no surface of the planet is drawn; a plain sphere stands in for it";
        notes.push_back(std::move(note));
    }
    if (notes.empty()) {
        notes.push_back(surface_skipped_note(filesystem, path, "(none)", {}, "the model has no visible surface"));
        notes.back().effective_value = "nothing of the planet is drawn; a plain sphere stands in for it";
    }
    return notes;
}

} // namespace eawr::viewer::galactic
