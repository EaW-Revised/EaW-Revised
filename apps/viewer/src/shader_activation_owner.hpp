#pragma once
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/shader_helper.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/scene/checked_effects.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/vfs/vfs.hpp"
#include <atomic>
#include <memory>
#include <optional>
#include <iosfwd>
#include <span>
#include <string_view>

namespace eawr::scene { class VfsAssetCache; }

namespace eawr::presentation::godot_backend {
struct ShaderActivationReceipt final {
    shader_material::Work work;
    std::size_t snapshot_bytes{}, resident_bytes{}, effects{};
    std::uint64_t elapsed_us{};
    std::string details;
    GodotRenderer::BattleFilters filters{};
};
// What one mounted chain asks of the native translation (SAC-12): the policy and, for `gaps`, the effects no other route draws
// and those whose mounted file our own shader was not checked against (CEV-07). Nothing to translate means no runtime, no
// cache, no renderer work.
struct ShaderSelection final {
    scene::TranslationPolicy policy{scene::TranslationPolicy::off};
    std::vector<std::string> gaps;
    std::vector<scene::MountedEffect> unchecked;
    std::uint64_t effects_read{}; // effect files read for this
    std::uint64_t elapsed_us{};
    GodotRenderer::BattleFilters filters{};
    [[nodiscard]] bool any() const noexcept { // translation work only
        return policy == scene::TranslationPolicy::all
            || (policy == scene::TranslationPolicy::gaps && (!gaps.empty() || !unchecked.empty()));
    }
};
// `--eawr-shader-translation[=off|gaps|all]`;
// scene::default_translation_policy without it, or `off` when the install lacks the translator package (SAC-41). An unknown value is
// reported and reads as off.
[[nodiscard]] scene::TranslationPolicy requested_shader_policy();
// Only what the command line names.
[[nodiscard]] std::optional<scene::TranslationPolicy> named_shader_policy();
// Any thread: `gaps` reads the chain's effect files, anew at every start (CEV-06); the other policies read nothing.
[[nodiscard]] ShaderSelection select_mod_shaders(scene::TranslationPolicy policy, const vfs::Vfs& mounted);
void write_shader_activation_report(std::ostream& output, const ShaderActivationReceipt* receipt);
// Main-thread mod-load owner. Routes receive only generation(), never this
// compiler/job owner. step() must finish before battle construction begins.
class ShaderActivationOwner final {
public:
    ~ShaderActivationOwner();
    [[nodiscard]] core::Result<void> begin(const ShaderSelection& selection, const vfs::Vfs& mounted,
        std::string chain_identity, std::span<const shader_activation::LayerPolicy> layers,
        godot::Node3D& host, std::shared_ptr<GodotShaderCache> shaders);
    [[nodiscard]] bool step(std::size_t budget);
    void cancel();
    // Evidence only (the #3824 probe): print each translated program before it goes to the renderer prewarm.
    void set_trace(bool on) noexcept { trace_ = on; }
    [[nodiscard]] std::shared_ptr<const shader_activation::Generation> generation() const;
    [[nodiscard]] std::shared_ptr<const ShaderActivationReceipt> receipt() const { return receipt_; }
    [[nodiscard]] shader_material::Work work() const noexcept { return work_; }
    // Where the time of the last activation went: translating (stored results count too), making the programs, drawing each one.
    struct Times final { std::atomic<std::uint64_t> translate_us{}; std::uint64_t make_us{}, draw_us{}; std::size_t together{}; };
    [[nodiscard]] const Times& times() const noexcept { return *times_; }
    // Whether the store beside the user data takes files; else everything is translated at every start.
    [[nodiscard]] bool can_store() const noexcept { return can_store_; }
    // Whether a shader is being translated right now.
    [[nodiscard]] bool translating() const noexcept { return helper_ && helper_->busy(); }
    // How far the running activation is; both zero when none runs.
    struct EffectCount final { std::size_t done{}, total{}; };
    [[nodiscard]] EffectCount effect_count() const noexcept {
        return job_ ? EffectCount{job_->finished_effects(), job_->progress().effects} : EffectCount{};
    }
    [[nodiscard]] const std::optional<shader_report::Report>& report() const noexcept { return report_; }
    // Evidence only: the compiler's refusal rows, kept after the compiler is released.
    [[nodiscard]] const std::vector<shader_material::Compiler::Refusal>& refusal_log() const noexcept { return refusal_log_; }
private:
    shader_activation::Publisher publisher_;
    std::uint64_t id_{};
    std::shared_ptr<shader_runtime::Helper> helper_;
    std::shared_ptr<std::string> helper_problem_; // why no helper gets ready; written while an effect is prepared, read between two
    std::unique_ptr<shader_material::Compiler> compiler_;
    std::unique_ptr<shader_activation::Job> job_;
    shader_material::Work work_;
    std::shared_ptr<Times> times_{std::make_shared<Times>()};
    std::shared_ptr<const ShaderActivationReceipt> receipt_;
    std::size_t snapshot_bytes_{}, effects_{};
    std::uint64_t started_us_{};
    shader_techniques::Settings selection_;
    ShaderSelection request_;
    std::optional<shader_report::Report> report_;
    std::string prewarm_refusals_;
    bool trace_{};
    std::size_t prewarm_count_{};
    bool can_store_{true};
    bool drawable_{true}; // false: a `gaps` generation that admitted nothing, never handed to a renderer
    std::vector<shader_material::Compiler::Refusal> refusal_log_;
};
// Shared loading-only adapters; no compiler is exposed to routes.
[[nodiscard]] core::Result<void> begin_mod_shaders(ShaderActivationOwner& owner, const vfs::Vfs& mounted,
    std::span<const vfs::LayerRoot> roots, std::string_view profile, godot::Node3D& host,
    std::shared_ptr<GodotShaderCache> shaders, const ShaderSelection& selection);
// environment_textures: the renderer draws an environment (sky, nebula, planet backdrop), so the translated
// materials' textures load through load_environment_texture (SKY-6358-07).
void install_mod_shaders(GodotRenderer& renderer, std::shared_ptr<const shader_activation::Generation> generation,
    std::shared_ptr<const vfs::Vfs> mounted, bool environment_textures = false);
// Unit preview owns its VFS before its renderer; that VFS must outlive renderer.
void install_mod_shaders(GodotRenderer& renderer, std::shared_ptr<const shader_activation::Generation> generation,
    const vfs::Vfs& mounted, bool environment_textures = false);
// Reads the fog curves of the mounted effect files for a scene that has distance fog (R-FOG-07); logs once what it found. `ground` names the
// ground's and the water's effects the map draws; a space map has none.
void install_fog_curves(GodotRenderer& renderer, const vfs::Vfs& mounted, std::span<const std::string_view> ground = {});
// The report's "distance_fog" object: the shared fog values as the frame draws them.
void write_distance_fog_report(std::ostream& output);
void admit_scene_shaders(scene::VfsAssetCache& cache, GodotRenderer& renderer);
void write_shader_route_report(std::ostream& output, const GodotRenderer* renderer);
} // namespace eawr::presentation::godot_backend
