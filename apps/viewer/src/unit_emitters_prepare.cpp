#include "unit_emitter_types.hpp"
#include "unit_emitters.hpp"
#include "particle_texture_load.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/geometry_stripped.hpp"

#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/particles/map_effect_plan.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"
#include "eawr/presentation/particles/proxy_binding.hpp"
#include "eawr/presentation/space/debris.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <set>
#include <utility>

#include "unit_emitters_internal.hpp"
#include "particle_prewarm.hpp"
#include "space_populate_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace unit_emitters_detail;

namespace {

// The per-emitter particle allocation of the static space map's attached plan
// (--eawr-map-attached-capacity default), raised for independent continuous emitters.
constexpr std::size_t fallback_capacity = 256;
// The plan's seed: every ship's emitters draw from their own record seed.
constexpr std::uint64_t plan_seed = 394;

// #4218: a reused source slot seeds its emitters from the slot the session's reservation policy bound the unit to
// (view.identity is the ship's own placement unless the slot was reused early). Attached models keep their own
// record ordinal; only the scene ordinal they inherit from the ship follows the identity.
void apply_seed_identity(scene::Placement& local, const SpacePopulation::LiveShipEmitterView& view, const bool root) {
    if (view.identity == nullptr) return;
    local.scene_ordinal = view.identity->scene_ordinal;
    if (root) local.record_ordinal = view.identity->record_ordinal;
}

[[nodiscard]] std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(character == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

// `alternate` is the damage look a land wreck shows (UA-18): the effects of that look run too.
[[nodiscard]] const char* clone_proxy_skip(const assets::Proxy& proxy, const assets::Model& model,
                                           const std::optional<std::uint32_t> alternate = std::nullopt) {
    if (!proxy.visible) return "hidden by its proxy flag";
    std::string upper = proxy.name;
    for (char& character : upper) character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    const bool shown_look = alternate && scene::mesh_alternate(proxy.name) == alternate;
    if ((upper.find("_ALT") != std::string::npos && !shown_look) || upper.find("_LOD") != std::string::npos) {
        return "alternate or LOD proxy (not modelled on a death clone)";
    }
    if (proxy.bone >= model.bones.size()) return "bone out of range";
    return nullptr;
}

// An EnhancedMesh system (legacy v1, CPU ready, creator 35) emits from a bound mesh.
template<class System>
[[nodiscard]] bool mesh_emitter(const System& system) {
    return system.system && std::any_of(system.system->emitters.begin(), system.system->emitters.end(), [&](const auto& emitter) {
        return system.system->version == particles::AloParticleVersion::legacy_v1 && emitter.cpu_ready
            && emitter.creator_id == 35;
    });
}
} // namespace

EmitterAssetInputs UnitEmitters::asset_inputs(const SpacePopulation& population) {
    EmitterAssetInputs inputs;
    for (std::size_t ship = 0; ship < population.live_ship_count(); ++ship) {
        const auto view = population.live_ship_emitter_assets(ship);
        if (!view || !view->placement) continue;
        inputs.add(*view->placement, view->hardpoints, view->death_clone, view->projectile && view->idle_playback.has_value());
    }
    return inputs;
}

void UnitEmitters::prepare_assets(const SpacePopulation& population) {
    drop_prepare_ahead();
    viewer::AheadControl control;
    prepare_assets_data(asset_inputs(population), control);
    finish_prepare_assets();
}

void UnitEmitters::start_prepare(EmitterAssetInputs inputs, std::shared_ptr<const vfs::Vfs> filesystem) {
    drop_prepare_ahead();
    if (assets_prepared_) return;
    ahead_inputs_ = std::move(inputs);
    ahead_job_ = std::make_unique<viewer::AheadJob<bool>>(
        [this, filesystem = std::move(filesystem)](viewer::AheadControl& control) {
            prepare_assets_data(ahead_inputs_, control);
            return true;
        });
}

bool UnitEmitters::prepare_done() {
    return !ahead_job_ || ahead_job_->done();
}

void UnitEmitters::take_prepare() {
    if (!ahead_job_) return;
    const auto job = std::move(ahead_job_);
    static_cast<void>(job->take()); // throws what the work threw
}

void UnitEmitters::drop_prepare_ahead() {
    if (!ahead_job_) return;
    ahead_job_.reset(); // stops the work and joins its thread
    ahead_inputs_ = {};
    emitter_models_.clear();
    emitter_bindings_.clear();
    ahead_textures_.clear();
    frames_.clear();
    projectile_idle_clips_.clear();
    projectile_idle_failures_ = 0;
    prewarm_reachable_systems_.clear();
    systems_.clear();
    model_paths_.clear();
    prepared_model_requests_ = prepared_models_ = prepared_system_requests_ = prepared_systems_ = prepared_source_bytes_ = 0;
    asset_prepare_ms_ = 0.0;
}

void UnitEmitters::prepare_assets_data(const EmitterAssetInputs& inputs, const viewer::AheadControl& control) {
    if (assets_prepared_) return;
    const auto began = std::chrono::steady_clock::now();
    std::set<std::string> models, frames, systems, sources, attached_models;
    std::map<std::string, std::string> attached_paths;
    prewarm_reachable_systems_.clear();
    const auto source = [&](const std::string& path) {
        if (sources.insert(path).second) {
            if (const auto entry = filesystem_->stat(path)) prepared_source_bytes_ += entry.value().size;
        }
    };
    const auto prepare_system = [&](const std::string& path) {
        if (path.empty() || !systems.insert(path).second) return;
        ++prepared_system_requests_;
        source(path);
        const EffectSystem& prepared = effect_system(path);
        if (prepared.system) {
            ++prepared_systems_;
            prewarm_reachable_systems_.push_back(&prepared);
        }
    };
    const auto prepare_model = [&](const std::string& path, const std::vector<std::string>& effects, const bool death_clone) {
        if (path.empty()) return;
        const assets::Model* model = emitter_model(path);
        if (models.insert(path).second) {
            ++prepared_model_requests_;
            source(path);
            if (model) ++prepared_models_;
        }
        if (!death_clone && model && frames.insert(path).second) static_cast<void>(model_frames(path, model));
        if (!model && !death_clone) prepare_system(path); // A particle-system model can own a projectile slot.
        for (std::size_t ordinal = 0; ordinal < effects.size(); ++ordinal) {
            if (death_clone && (!model || ordinal >= model->proxies.size()
                || clone_proxy_skip(model->proxies[ordinal], *model))) continue;
            const std::string& effect = effects[ordinal];
            if (inputs.partial() && effect.empty()) continue;
            prepare_system(effect);
            // EnhancedMesh emitters bind a mesh at plan time; decode it here, never on the frame path.
            if (model && ordinal < model->proxies.size() && mesh_emitter(effect_system(effect))) {
                static_cast<void>(emitter_binding(path, ordinal));
            }
            // Non-particle model proxies use the same cached classification as plan_model.
            if (!effect.empty() && !effect_system(effect).system) {
                if (models.insert(effect).second) {
                    ++prepared_model_requests_;
                    source(effect);
                    if (emitter_model(effect)) ++prepared_models_;
                }
            }
        }
    };
    for (const EmitterAssetRecipe& recipe : inputs.recipes()) {
        if (control.stopped()) return;
        prepare_model(recipe.model_path, recipe.effects, recipe.death_clone);
        // BP-76: a model projectile's idle clip is loaded and bound here, not on the frame of its first shot.
        static_cast<void>(projectile_idle_clip(recipe.model_path, recipe.projectile_idle_animation));
        for (const std::string& hardpoint_model : recipe.hardpoint_models) {
            if (control.stopped()) return;
            auto [path, inserted] = attached_paths.try_emplace(hardpoint_model);
            if (inserted) path->second = probe(cache_, "data/art/models/", hardpoint_model, model_suffixes);
            if (path->second.empty() || !attached_models.insert(path->second).second) continue;
            std::vector<std::string> effects;
            if (const auto* model = emitter_model(path->second)) {
                for (auto& effect : scene::model_proxy_effects(cache_.access(), *model)) effects.push_back(std::move(effect.resolved));
            }
            prepare_model(path->second, effects, false);
        }
    }
    // The textures the prewarm below will ask for are decoded (and their mip chains made) here, on the data thread. The
    // prewarm admits warm emitters up to the backend's policy and texture-byte limits, in this order; the same budget class
    // runs here (without the render pass priority, so it can only admit more), and a plan it would refuse decodes nothing
    // ahead: its texture is not asked for by the prewarm and would only sit in memory until finish_prepare_assets.
    detail::ParticleWarmBudget warm_budget(warm_policy_limit, warm_texture_limit);
    const auto ahead = [this](const std::string& authored) -> const assets::Texture* {
        const std::size_t slash = authored.find_last_of("/\\");
        const std::string key = lower(slash == std::string::npos ? authored : authored.substr(slash + 1));
        auto found = ahead_textures_.find(key);
        if (found == ahead_textures_.end() && textures_.find(key) == textures_.end()) {
            found = ahead_textures_.emplace(key, decode_particle_texture(key)).first;
        }
        return found != ahead_textures_.end() && found->second ? &*found->second : nullptr;
    };
    const auto bytes_of = [](const assets::Texture& texture) {
        std::uint64_t bytes{};
        for (const assets::MipLevel& mip : texture.mips) bytes += mip.bytes.size();
        return bytes;
    };
    for (const EffectSystem* system : prewarm_reachable_systems_) {
        for (const auto& plan : particles::plan_system(*system->system)) {
            if (control.stopped()) return;
            if (!plan.drawable) continue;
            const std::string normal = plan.blend == particles::Blend::bump_alpha ? plan.normal_texture : std::string{};
            const detail::ParticleWarmPolicy policy{plan.texture, normal,
                GodotParticleBackend::material_for(plan, false).program, 0};
            if (warm_budget.contains(policy)) continue; // its textures were decoded with the first plan of the policy
            if (warm_budget.emitters() >= warm_budget.policy_limit()) continue;
            std::vector<detail::ParticleWarmBudget::TextureCharge> charges;
            for (const std::string* name : {&plan.texture, &normal}) {
                if (name->empty()) continue;
                if (const assets::Texture* texture = ahead(*name)) charges.emplace_back(*name, bytes_of(*texture));
            }
            if (warm_budget.admits(policy, charges)) warm_budget.commit(policy, charges);
        }
    }
    asset_prepare_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
}

void UnitEmitters::finish_prepare_assets() {
    if (assets_prepared_) return;
    const std::uint64_t digest = prepared_digest();
    // Warm the same authored closure before Begin, in population reference order.
    // Dormant backend holds pin shared textures/programs, without spawning
    // logical effects or consuming their entity seeds, ages or live draw order.
    const auto warm_began = std::chrono::steady_clock::now();
    std::vector<particles::EmitterRenderPlan> reachable_plans;
    for (const EffectSystem* system : prewarm_reachable_systems_) {
        auto plans = particles::plan_system(*system->system);
        for (auto& plan : plans) {
            if (!plan.drawable) continue;
            backend_->inventory_prewarm_emitter(plan);
            reachable_plans.push_back(std::move(plan));
        }
    }
    // A refused plan keeps the synchronous create at spawn, but its shader is
    // warmed here (shader-only hold, drawn from the adapter's shared 32-program
    // budget; battle-effects warm first and may fill it, then these are refused) so no first-use
    // compile lands mid-battle. Identical output; load cost only.
    const auto coverage = detail::prewarm_particle_plans(reachable_plans, [this](const auto& plan) {
        return ahead_inputs_.partial() ? backend_->prewarm_resources(plan) : backend_->prewarm_emitter(plan);
    }, [this](const auto& plan) {
        return backend_->prewarm_program(plan);
    });
    backend_warm_requested_ += coverage.requested;
    backend_warm_admitted_ += coverage.admitted;
    backend_warm_refused_ += coverage.refused;
    backend_warm_refused_programs_ += coverage.refused_program_warmed;
    if (auto* os = OS::get_singleton(); os != nullptr
        && os->get_cmdline_user_args().has("--eawr-emitter-prewarm-zero-holders")) {
        backend_->retain_prewarm_cache_only();
    }
    backend_warm_work_ = backend_->emitter_prewarm_work();
    backend_warm_policies_ = backend_->prewarmed_emitters();
    backend_warm_texture_bytes_ = backend_->prewarmed_texture_bytes();
    backend_warm_ms_ = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - warm_began).count();
    prewarm_reachable_systems_.clear();
    ahead_textures_.clear(); // what the prewarm did not ask for is decoded again on demand, as before
    // Only a complete inventory can turn off planned_binding's lazy fallback.
    assets_prepared_ = !ahead_inputs_.partial();
    ahead_inputs_ = {};
    UtilityFunctions::print("EAWR emitter assets: digest=", String::num_uint64(digest, 16), " models=", prepared_models_,
        " systems=", prepared_systems_, " bindings=", static_cast<std::uint64_t>(emitter_bindings_.size()),
        " clips=", static_cast<std::uint64_t>(projectile_idle_clips_.size()), " warm_requested=", backend_warm_requested_,
        " warm_admitted=", backend_warm_admitted_, " warm_policies=", static_cast<std::uint64_t>(backend_warm_policies_),
        " warm_texture_bytes=", backend_warm_texture_bytes_, " cpu_ms=", asset_prepare_ms_);
}

std::uint64_t UnitEmitters::prepared_digest() const {
    std::uint64_t hash = 14695981039346656037ULL; // FNV-1a
    const auto byte = [&hash](const std::uint8_t value) { hash = (hash ^ value) * 1099511628211ULL; };
    const auto number = [&byte](const std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8) byte(static_cast<std::uint8_t>(value >> shift));
    };
    const auto text = [&](const std::string_view value) {
        number(value.size());
        for (const char character : value) byte(static_cast<std::uint8_t>(character));
    };
    std::map<const EffectSystem*, std::string_view> names;
    number(systems_.size());
    for (const auto& [path, system] : systems_) {
        names.emplace(&system, path);
        text(path);
        text(system.cause);
        number(system.capacity);
        number(system.system ? system.system->emitters.size() + 1U : 0U);
    }
    // The prewarm's own order, not the map's.
    number(prewarm_reachable_systems_.size());
    for (const EffectSystem* system : prewarm_reachable_systems_) text(names.at(system));
    number(model_paths_.size());
    for (const std::string& path : model_paths_) text(path);
    number(emitter_models_.size());
    for (const auto& [path, model] : emitter_models_) {
        text(path);
        number(model ? model->bones.size() + 1U : 0U);
        number(model ? model->proxies.size() : 0U);
    }
    number(emitter_bindings_.size());
    for (const auto& [key, binding] : emitter_bindings_) {
        text(key.first);
        number(key.second);
        byte(binding ? 1U : 0U);
    }
    number(frames_.size());
    for (const auto& [path, frames] : frames_) {
        text(path);
        byte(frames.bind_pose ? 1U : 0U);
        number(frames.bones.size());
        for (const auto& bone : frames.bones) {
            byte(bone ? 1U : 0U);
            if (!bone) continue;
            for (const auto& row : bone->rows) for (const auto& cell : row) number(static_cast<std::uint64_t>(cell.raw()));
        }
        number(frames.blast_phases.size());
        for (const auto& phase : frames.blast_phases) byte(!phase ? 0U : *phase ? 2U : 1U);
    }
    number(projectile_idle_clips_.size());
    for (const auto& [key, clip] : projectile_idle_clips_) {
        text(key.first);
        text(key.second);
        number(clip ? clip->playable_frames() + 1U : 0U);
    }
    number(ahead_textures_.size());
    for (const auto& [name, texture] : ahead_textures_) {
        text(name);
        number(texture ? texture->mips.size() + 1U : 0U);
        if (texture) for (const assets::MipLevel& mip : texture->mips) number(mip.bytes.size());
    }
    for (const std::uint64_t counter : {prepared_model_requests_, prepared_models_, prepared_system_requests_,
                                        prepared_systems_, prepared_source_bytes_, projectile_idle_failures_}) number(counter);
    return hash;
}

const assets::Model* UnitEmitters::emitter_model(const std::string& path) {
    if (model_paths_.insert(path).second && assets_prepared_) ++unprepared_models_[path];
    const auto found = emitter_models_.find(path);
    if (found != emitter_models_.end()) return found->second.get();
    std::unique_ptr<const assets::Model> metadata;
    if (auto loaded = cache_.shared_model(path)) {
        metadata = std::make_unique<const assets::Model>(assets::geometry_stripped_copy(*loaded.value()));
    }
    return emitter_models_.emplace(path, std::move(metadata)).first->second.get();
}

const core::Result<particles::ProxyMeshBinding>& UnitEmitters::emitter_binding(const std::string& path,
                                                                                const std::size_t ordinal) {
    auto key = std::make_pair(path, ordinal);
    const auto found = emitter_bindings_.find(key);
    if (found != emitter_bindings_.end()) return found->second;
    using Binding = core::Result<particles::ProxyMeshBinding>;
    auto loaded = cache_.shared_model(path);
    Binding binding = loaded ? particles::bind_proxy_mesh(*loaded.value(), ordinal)
                             : Binding::failure(loaded.error());
    return emitter_bindings_.emplace(std::move(key), std::move(binding)).first->second;
}

const core::Result<particles::ProxyMeshBinding>* UnitEmitters::planned_binding(const std::string& path,
                                                                                const std::size_t ordinal) {
    // Prepared bindings only once preparation is done: a late miss is counted and skipped, not decoded.
    if (!assets_prepared_) return &emitter_binding(path, ordinal);
    const auto found = emitter_bindings_.find(std::make_pair(path, ordinal));
    if (found != emitter_bindings_.end()) return &found->second;
    ++unprepared_bindings_[path + "#" + std::to_string(ordinal)];
    return nullptr;
}

const assets::Texture* UnitEmitters::resolve_texture(const std::string_view authored) {
    const std::size_t slash = authored.find_last_of("/\\");
    const std::string name = lower(slash == std::string_view::npos ? authored : authored.substr(slash + 1));
    auto found = textures_.find(name);
    if (found == textures_.end()) {
        std::optional<assets::Texture> decoded;
        if (const auto ahead = ahead_textures_.find(name); ahead != ahead_textures_.end()) {
            decoded = std::move(ahead->second);
            ahead_textures_.erase(ahead);
        } else {
            decoded = decode_particle_texture(name);
        }
        found = textures_.emplace(name, std::move(decoded)).first;
    }
    return found->second ? &*found->second : nullptr;
}

std::optional<assets::Texture> UnitEmitters::decode_particle_texture(const std::string& name) const {
    return load_authored_particle_texture(*filesystem_, name, "unit emitter");
}

const UnitEmitters::EffectSystem& UnitEmitters::effect_system(const std::string& path) {
    auto found = systems_.find(path);
    if (found != systems_.end()) return found->second;
    if (assets_prepared_) ++unprepared_systems_[path];
    EffectSystem entry;
    if (auto bytes = filesystem_->open(path); !bytes) {
        entry.cause = core::format_diagnostic(bytes.error());
    } else if (auto system = particles::load_alo(bytes.value(), path); !system) {
        entry.cause = core::format_diagnostic(system.error());
    } else if (system.value().emitters.empty()) {
        entry.cause = "particle system declares no emitters";
    } else {
        entry.capacity = particles::continuous_capacity(system.value(), fallback_capacity);
        entry.system = std::move(system).value();
    }
    return systems_.emplace(path, std::move(entry)).first->second;
}

const UnitEmitters::ModelFrames* UnitEmitters::model_frames(const std::string& path, const assets::Model*& model) {
    model = emitter_model(path);
    if (model == nullptr) return nullptr;
    auto found = frames_.find(path);
    if (found != frames_.end()) return &found->second;
    if (assets_prepared_) ++unprepared_frames_[path];
    // The bind pose, as the static attached plan reads it: capital ships run no idle clip that
    // moves their proxy bones.
    ModelFrames frames;
    frames.bones.resize(model->bones.size());
    // BP-74/PS-03: a proxy can be on a child bone of the exact charge mesh's bone.
    // Cache that ancestry once per model; phase replanning only reads the proxy ordinal.
    frames.blast_phases.resize(model->proxies.size());
    for (const auto& mesh : model->meshes) {
        const auto name = lower(mesh.name);
        if ((name != "buildup" && name != "charged") || mesh.bone < 0) continue;
        for (std::size_t ordinal = 0; ordinal < model->proxies.size(); ++ordinal) {
            auto bone = static_cast<std::int32_t>(model->proxies[ordinal].bone);
            for (std::size_t depth = 0; bone >= 0 && depth < model->bones.size(); ++depth) {
                if (bone == mesh.bone) { frames.blast_phases[ordinal] = name == "charged"; break; }
                bone = model->bones[static_cast<std::size_t>(bone)].parent;
            }
        }
    }
    if (auto player = animation::Player::create(*model)) {
        if (auto pose = player.value().sample({}); pose && pose.value().bones.size() == model->bones.size()) {
            frames.bind_pose = true;
            for (std::size_t bone = 0; bone < model->bones.size(); ++bone) {
                frames.bones[bone] = particles::fixed_model_frame(pose.value().bones[bone].model_asset,
                                                                  scene::fixed_from_binary32);
            }
        }
    }
    return &frames_.emplace(path, std::move(frames)).first->second;
}

const animation::Player* UnitEmitters::projectile_idle_clip(const SpacePopulation::LiveShipEmitterView& view) {
    return view.idle_playback ? projectile_idle_clip(view.placement->model_path, view.placement->idle_animation) : nullptr;
}

const animation::Player* UnitEmitters::projectile_idle_clip(const std::string& model_path, const std::string& idle_animation) {
    if (idle_animation.empty()) return nullptr;
    const auto key = std::make_pair(model_path, idle_animation);
    auto found = projectile_idle_clips_.find(key);
    if (found == projectile_idle_clips_.end()) {
        std::optional<animation::Player> bound;
        const assets::Model* model = emitter_model(model_path);
        auto clip = assets::load_animation(*filesystem_, idle_animation);
        if (model != nullptr && clip) {
            if (auto player = animation::Player::create(*model, &clip.value())) bound = std::move(player.value());
        }
        if (!bound) ++projectile_idle_failures_;
        found = projectile_idle_clips_.emplace(key, std::move(bound)).first;
    }
    return found->second ? &*found->second : nullptr;
}

void UnitEmitters::plan(Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
                        const std::span<const scene::HardpointState> states, const Modes modes) {
    ship.entity = view.entity;
    ship.planned = true;
    ship.states.assign(states.begin(), states.end());
    ship.modes = modes;
    ship.attack_clip = view.attack_clip;
    ship.wanted.clear();
    ship.alternate = view.alternate;
    if (view.build_clip) {
        ship.build_visibility.resize(view.build_bones.size());
        std::transform(view.build_bones.begin(), view.build_bones.end(), ship.build_visibility.begin(),
            [](const animation::BonePose& bone) { return static_cast<std::uint8_t>(bone.visible); });
    }
    ++plans_;
    ship.idle_clip = view.projectile ? projectile_idle_clip(view) : nullptr;
    if (view.idle_playback) ship.idle_playback = *view.idle_playback;
    plan_model(ship, view, *view.placement, sim::math::identity_matrix(), 0, view.hardpoints, states, modes);
    if (view.land_construction || view.land_stage) return; // Land runs the root model alone: posed by BUILD, or its damage stage.
    // BP-67: attached models participate in the same emitter visibility switches as the root.
    // Resolve and bind once per ship; state replans reuse the model-local frames and references.
    if (!ship.attachments_planned) {
        ship.attachments_planned = true;
        const assets::Model* owner = nullptr;
        const ModelFrames* owner_frames = model_frames(view.placement->model_path, owner);
        if (owner != nullptr && owner_frames != nullptr) {
            std::size_t proxy_base = owner->proxies.size();
            for (std::size_t index = 0; index < view.hardpoints.size(); ++index) {
                const auto& hardpoint = view.hardpoints[index];
                if (!hardpoint.resolved || hardpoint.model.empty()) continue;
                const auto bone = std::find_if(owner->bones.begin(), owner->bones.end(),
                    [&](const assets::Bone& entry) { return ieq(entry.name, hardpoint.bone); });
                if (bone == owner->bones.end()) continue;
                const std::size_t bone_index = static_cast<std::size_t>(bone - owner->bones.begin());
                if (!bone->visible || bone_index >= owner_frames->bones.size() || !owner_frames->bones[bone_index]) continue;
                scene::Placement placement;
                placement.model_path = probe(cache_, "data/art/models/", hardpoint.model, model_suffixes);
                const assets::Model* attached = emitter_model(placement.model_path);
                if (attached == nullptr || attached->proxies.empty()) continue;
                placement.effects = scene::model_proxy_effects(cache_.access(), *attached);
                placement.map_logical_path = view.placement->map_logical_path;
                placement.scene_ordinal = view.placement->scene_ordinal;
                placement.record_ordinal = static_cast<std::uint32_t>(index + 1);
                ship.attachments.push_back({index, proxy_base, std::move(placement), *owner_frames->bones[bone_index]});
                // Identity is independent of which hardpoints are currently destroyed.
                proxy_base += attached->proxies.size();
            }
        }
    }
    for (const auto& attached : ship.attachments) {
        const auto state = attached.hardpoint < states.size() ? states[attached.hardpoint] : scene::HardpointState::intact;
        if (!scene::hardpoint_art(state).attached_model) continue;
        plan_model(ship, view, attached.placement, attached.local, attached.proxy_base, {}, {}, modes);
    }
}

void UnitEmitters::plan_model(Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
                              const scene::Placement& placement, const sim::math::Mat3x4& attachment,
                              const std::size_t proxy_base, const std::span<const scene::HardpointAttachment> hardpoints,
                              const std::span<const scene::HardpointState> states, const Modes modes) {
    const assets::Model* model = nullptr;
    const ModelFrames* frames = model_frames(placement.model_path, model);
    if (view.build_clip && !model) return; // A BUILD pose only drives authored model proxies.
    // BP-70: root particle projectiles and units have no mesh or proxy bone; their emitter
    // uses the object's model transform, including Scale_Factor.
    if (model == nullptr && (view.projectile || (!view.death_clone && &placement == view.placement)) && cache_.particle_system(placement.model_path)) {
        const EffectSystem& system = effect_system(placement.model_path);
        Wanted wanted{proxy_base, placement.model_declared, placement.model_path,
            attachment, static_cast<std::uint32_t>(plan_seed) + static_cast<std::uint32_t>(view.entity), system.capacity, {}, {}};
        if (system.system) wanted.definition = &*system.system;
        if (!system.system) {
            wanted.failed = true;
            ++start_failed_[wanted.effect + ": " + system.cause];
        }
        ship.wanted.push_back(std::move(wanted));
        return;
    }
    if (model == nullptr || frames == nullptr || model->proxies.empty()) return;
    std::vector<particles::EffectEvidence> effects(model->proxies.size());
    for (std::size_t ordinal = 0; ordinal < model->proxies.size() && ordinal < placement.effects.size(); ++ordinal) {
        const std::string& path = placement.effects[ordinal].resolved;
        if (path.empty()) continue;
        const EffectSystem& system = effect_system(path);
        effects[ordinal] = {system.system ? particles::EffectKind::particle
                                : emitter_model(path) ? particles::EffectKind::non_particle
                                                     : particles::EffectKind::unknown,
                            system.capacity};
    }
    // BP-41 to BP-43: the hardpoint states decide which damage and engine emitters run.
    std::vector<std::uint8_t> hidden = scene::hidden_hardpoint_proxies(*model, hardpoints, states);
    // BP-74: these are exact charge-state mesh/bone names, not emitter type prefixes.
    // Their ordinary descendant proxies inherit the owning mesh's visibility (WHE-35/36, FD-55).
    for (std::size_t ordinal = 0; ordinal < model->proxies.size(); ++ordinal) {
        const auto phase = frames->blast_phases[ordinal];
        if (phase && !(*phase ? modes.blast_charged : modes.blast_charging)) {
            hidden[ordinal] = 1U;
        }
    }
    // BP-43, AB-31/32, IS-09: the emitter-type switch clears the same code-hidden flag
    // the model's authored visibility sets. The Tartan's hidden pptw_ptwsa must therefore
    // run while POWER_TO_WEAPONS is active, just like its hidden ion-stun proxy.
    std::vector<std::uint8_t> shown(model->proxies.size(), 0U);
    for (std::size_t ordinal = 0; ordinal < shown.size(); ++ordinal) {
        const std::string& name = model->proxies[ordinal].name;
        shown[ordinal] = ((modes.ion_stunned && ion_stun_emitter(name))
            || (modes.power_to_weapons && power_to_weapons_emitter(name))
            || (modes.invulnerability && invulnerability_emitter(name))
            || (modes.gravity_well && gravity_well_emitter(name))
            || (modes.missile_shield && missile_shield_emitter(name))
            || (modes.turbo && modes.engines_online && turbo_emitter(name))) ? 1U : 0U;
    }
    // Planned in the ship's model space: the identity placement makes each record's frame the
    // proxy bone's bind frame; the ship's pose is composed with it every sample.
    scene::Placement local = placement;
    apply_seed_identity(local, view, &placement == view.placement);
    local.transform = scene::Transform{};
    local.transform->matrix = attachment;
    local.scale_raw = sim::math::Fixed::scale;
    particles::MapEffectPlacementInput input{model, &local, frames->bones, effects,
        frames->bind_pose ? particles::VisibilityEvidence::bind_pose : particles::VisibilityEvidence::unknown,
        &placement == view.placement ? view.alternate : std::nullopt, std::nullopt, hidden, shown};
    if (view.build_clip && &placement == view.placement) input.posed_bone_visibility = ship.build_visibility;
    const particles::MapEffectPlan planned = particles::plan_map_effects({&input, 1}, plan_seed, SIZE_MAX / 2);
    for (const particles::MapEffectRecord& record : planned.records) {
        if (const auto refusal = plan_refusal(record)) {
            ++not_admitted_[*refusal];
            continue;
        }
        // WBS-05: a finished land building runs its damage stage's effects only; its untagged ones are not compared yet.
        if (view.land_stage && !view.construction_child && record.proxy_name.find("_ALT") == std::string::npos) {
            ++not_admitted_[record.proxy_name + ": a land building's effect outside its damage stages"];
            continue;
        }
        if (view.alternate && &placement == view.placement && record.proxy_ordinal < model->proxies.size()
            && ui::alternate_effect_held(model->proxies[record.proxy_ordinal].alternate_decrease_stays_hidden,
                record.proxy_name.find("_ALT") != std::string::npos, view.construction_child, view.alternate_fell)) {
            ++not_admitted_[record.proxy_name + ": held while the alternate fell or during construction"];
            continue;
        }
        // IS-09: the ion-stun behaviour initializes its emitters hidden, even when
        // the model authors them visible. Only a live stun shows them; expiry hides them again.
        if (modes.ion_stun_effect && !modes.ion_stunned && ion_stun_emitter(record.proxy_name)) {
            ++not_admitted_[record.proxy_name + ": ion stun inactive"];
            continue;
        }
        // BP-43: hidden by type when the object is created, until an ability shows the type:
        // TURBO and SPOILER_LOCK the turbo engines, POWER_TO_WEAPONS its effect (AB-31, AB-32).
        // The authored-hidden flag is overridden by the same type switch above (BP-43).
        const bool shown_by_ability = (modes.turbo && modes.engines_online && turbo_emitter(record.proxy_name))
            || (modes.power_to_weapons && power_to_weapons_emitter(record.proxy_name))
            || (modes.invulnerability && invulnerability_emitter(record.proxy_name))
            || (modes.gravity_well && gravity_well_emitter(record.proxy_name))
            || (modes.missile_shield && missile_shield_emitter(record.proxy_name));
        if (hidden_at_creation(record.proxy_name) && !shown_by_ability) {
            ++not_admitted_[record.proxy_name + ": emitter type hidden at creation"];
            continue;
        }
        // BP-42: engine emitters stop once the engines are permanently off-line, and while the
        // turbo engines stand in for them (AB-31).
        if (const char* refusal = engine_refusal(record.proxy_name, modes.engines_online, modes.turbo)) {
            ++not_admitted_[record.proxy_name + ": " + refusal];
            continue;
        }
        Wanted wanted{proxy_base + record.proxy_ordinal, record.proxy_name, record.effect_logical_path, *record.emitter_frame,
                      record.seed + static_cast<std::uint32_t>(view.entity), record.capacity, {}, {}};
        // BP-45: the brightness goes to the engine type in use.
        wanted.engine = engine_emitter(record.proxy_name) || turbo_emitter(record.proxy_name);
        wanted.ion_stun = ion_stun_emitter(record.proxy_name);
        wanted.power_to_weapons = power_to_weapons_emitter(record.proxy_name);
        wanted.invulnerability = invulnerability_emitter(record.proxy_name);
        wanted.gravity_well = gravity_well_emitter(record.proxy_name);
        wanted.missile_shield = missile_shield_emitter(record.proxy_name);
        wanted.blast_effect = frames->blast_phases[record.proxy_ordinal].has_value();
        // Only the projectile's own model plays its idle clip; attached models (proxy_base > 0) keep their bind frames.
        const bool rides_idle_clip = ship.idle_clip != nullptr && proxy_base == 0;
        if (rides_idle_clip) wanted.idle_bone = model->proxies[record.proxy_ordinal].bone;
        const EffectSystem& system = effect_system(wanted.effect);
        if (system.system) wanted.definition = &*system.system;
        if (!system.system) {
            wanted.failed = true;
            ++start_failed_[wanted.effect + ": " + system.cause];
        } else if (std::any_of(system.system->emitters.begin(), system.system->emitters.end(), [&](const auto& emitter) {
                       return system.system->version == particles::AloParticleVersion::legacy_v1 && emitter.cpu_ready
                           && emitter.creator_id == 35;
                   })) {
            // The static attached plan's mesh binding: the first mesh on the proxy bone's parent,
            // found by the proxy's index, as a model may name several proxies alike (the X-wing's
            // and Z-95's twin pe_Z95engines).
            const auto* found_binding = planned_binding(placement.model_path, record.proxy_ordinal);
            if (found_binding == nullptr) {
                wanted.failed = true;
                ++start_failed_[wanted.effect + ": mesh binding: not prepared"];
                ship.wanted.push_back(std::move(wanted));
                continue;
            }
            auto binding = *found_binding;
            if (binding && binding.value().owner_bone < frames->bones.size() && frames->bones[binding.value().owner_bone]) {
                if (view.build_clip && &placement == view.placement) wanted.build_mesh_bone = binding.value().owner_bone;
                wanted.mesh = std::move(binding.value().binding);
                // Some engines of the stock game glow on each of up to 384 vertices, more than the flat reserve (PS-18).
                wanted.capacity = particles::vertex_capacity(*system.system, wanted.mesh->geometry, wanted.capacity);
                const auto frame = sim::math::compose(attachment, *frames->bones[binding.value().owner_bone]);
                if (frame) wanted.mesh_local = frame.value();
                else wanted.failed = true;
            } else {
                wanted.failed = true;
                ++start_failed_[wanted.effect + ": mesh binding: "
                                + (binding ? std::string("owner bone has no bind frame")
                                           : core::format_diagnostic(binding.error()))];
            }
        }
        ship.wanted.push_back(std::move(wanted));
    }
}

void UnitEmitters::plan_clone(Ship& ship, const SpacePopulation::LiveShipEmitterView& view, const bool rest) {
    ship.clone_planned = true;
    ++clone_ships_;
    const assets::Model* model = emitter_model(view.placement->model_path);
    if (model == nullptr) {
        ++clone_not_run_[view.placement->model_path + ": model not loaded"];
        return;
    }
    if (rest && !clone_rest_bones_.contains(view.placement->model_path)) {
        if (auto player = animation::Player::create(*model)) {
            if (auto sampled = player.value().sample({})) {
                clone_rest_bones_.emplace(view.placement->model_path, std::move(sampled.value().bones));
            }
        }
    }
    for (std::size_t ordinal = 0; ordinal < model->proxies.size(); ++ordinal) {
        const assets::Proxy& proxy = model->proxies[ordinal];
        const auto skip = [&](const std::string& cause) { ++clone_not_run_[proxy.name + ": " + cause]; };
        // FoC hides a proxy with its hidden flag set for good (BP-46, the debug build).
        if (const char* cause = clone_proxy_skip(proxy, *model, view.wreck_alternate)) {
            skip(cause);
            continue;
        }
        // A copy in its rest pose is a new object: the types hidden at creation stay hidden
        // (BP-43), and nothing drives engines or stuns it.
        if (rest && (engine_emitter(proxy.name) || turbo_emitter(proxy.name) || ion_stun_emitter(proxy.name)
                || power_to_weapons_emitter(proxy.name) || gravity_well_emitter(proxy.name)
                || missile_shield_emitter(proxy.name))) {
            skip("hidden on a new object");
            continue;
        }
        const std::string path = ordinal < view.placement->effects.size() ? view.placement->effects[ordinal].resolved
                                                                             : std::string{};
        if (path.empty()) {
            skip("effect unresolved");
            continue;
        }
        const EffectSystem& system = effect_system(path);
        if (!system.system) {
            skip(system.cause);
            continue;
        }
        // Every clone draws from its own seeds: the unit, then the proxy's index.
        const auto seed = static_cast<std::uint32_t>((plan_seed * 0x9e3779b9ULL) ^ (view.entity * 0x85ebca6bULL)
                                                     ^ (ordinal * 0xc2b2ae35ULL)) | 1U;
        CloneProxy entry{ordinal, proxy.name, proxy.bone, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
        const particles::SystemDefinition* definition = &*system.system;
        if (std::any_of(system.system->emitters.begin(), system.system->emitters.end(), [&](const auto& emitter) {
                return system.system->version == particles::AloParticleVersion::legacy_v1 && emitter.cpu_ready
                    && emitter.creator_id == 35;
            })) {
            // An EnhancedMesh system emits from the first mesh on the proxy bone's parent, bound as
            // the engine emitters bind theirs (BP-42), by the proxy's index.
            const auto* found_binding = planned_binding(view.placement->model_path, ordinal);
            if (found_binding == nullptr) {
                skip("mesh binding: not prepared");
                continue;
            }
            auto binding = *found_binding;
            if (!binding || binding.value().owner_bone >= model->bones.size()) {
                skip("mesh binding: " + (binding ? std::string("owner bone out of range")
                                                 : core::format_diagnostic(binding.error())));
                continue;
            }
            entry.mesh_bone = binding.value().owner_bone;
            // Read before the capture below moves the mesh: the order of the captures is not fixed.
            const std::size_t reserve = particles::vertex_capacity(*definition, binding.value().binding.geometry, system.capacity);
            entry.life.emplace(*registry_,
                [definition, capacity = reserve, mesh = std::move(binding.value().binding)](
                    particles::EffectRegistry& registry, const std::uint32_t draw) {
                    return registry.spawn(*definition, draw, capacity, mesh);
                },
                seed, clone_reappearance);
        } else {
            entry.life.emplace(*registry_,
                [definition, capacity = system.capacity](particles::EffectRegistry& registry, const std::uint32_t draw) {
                    return registry.spawn(*definition, draw, capacity);
                },
                seed, clone_reappearance);
        }
        ship.clone.push_back(std::move(entry));
    }
}

} // namespace eawr::presentation::godot_backend
