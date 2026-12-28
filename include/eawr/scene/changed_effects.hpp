#pragma once

// Effects a mod ships in a version that our own shader of that name was not checked against (scene/checked_effects.hpp). The
// original game runs whatever effect file is mounted, so our own shader may show something else than the mod intends. The load
// check names them (EAWR-LOAD-2001) and says what draws them.

#include "eawr/core/load_note.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::scene {

struct ChangedEffect final {
    std::string shader;        // first spelling seen in the models
    std::string layer;         // the mounted layer whose file wins
    std::string file;          // that file's logical path
    std::string example_model; // one model that names it on a visible mesh
    std::uint64_t meshes{};    // visible mesh layers that name it, in either spelling
    std::string fingerprint;   // of its content; empty when the file cannot be read or described
};

// The effects of `audit` (collected with its routes) that one of our own shaders would draw, whose winning file comes from a
// layer outside `stock_layers` and is not a checked version. Ordered by meshes, then file.
[[nodiscard]] std::vector<ChangedEffect> changed_effects(const vfs::Vfs& filesystem, const ShaderAudit& audit,
                                                         std::span<const std::string> stock_layers);

// One class C note per effect, action accepted: the layers are drawn. By what depends on `policy`: with the translation off the
// standard shader draws them, else the mod's file does wherever it can be translated.
[[nodiscard]] std::vector<core::LoadNote> changed_effect_notes(std::span<const ChangedEffect> effects,
                                                               TranslationPolicy policy = default_translation_policy);

inline constexpr std::string_view changed_effect_code = "EAWR-LOAD-2001";

} // namespace eawr::scene
