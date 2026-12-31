#include "map_mode_internal.hpp"
#include "backdrop_depth.hpp"
#include "render_profile_viewport.hpp"
#include "viewer_load_notes.hpp"

namespace eawr::presentation::godot_backend {

map_mode_detail::MapParticleProvider::MapParticleProvider(Node3D& host, const vfs::Vfs& filesystem,
        GodotRenderer* renderer, FogMode* fog)
        : filesystem_(&filesystem), backend_(std::make_unique<GodotParticleBackend>(host,
              [this](const std::string_view name) { return resolve_texture(name); },
              renderer && fog ? GodotParticleBackend::FogCallbacks{
                  .register_material = [renderer](const RID& material, const RID& shader) {
                      return renderer->register_external_fog_material(material, shader);
                  },
                  .unregister_material = [renderer](const std::uint64_t handle) {
                      renderer->unregister_external_fog_material(handle);
                  },
                  .attenuation_at_source_xy = [fog](float x, float y) {
                      const auto* grid = fog->source().find(fog->team());
                      return grid ? presentation::fog::attenuation_at(*grid, {x, y}) : std::uint8_t{0};
                  },
              } : GodotParticleBackend::FogCallbacks{})),
          registry_(std::make_unique<particles::EffectRegistry>(*backend_)) {
        // Hundreds of effects stay for the whole map, most of them far below their full reserve.
        registry_->set_storage(particles::ParticleStorage::needed);
    }

MapMode::State::State(Options value) : options(std::move(value)) {}

MapMode::State::~State() {
        // L1.3: first of all, before any owner a particle lane job reads (units, effects, audio, the population)
        // dies: join a job in flight, then stop and join the lane thread. Never a static: this is the only place the
        // thread is joined on the normal path, while the engine and the extension are fully alive.
        shutdown_trace::mark("joining the particle lane");
        if (particle_lane) particle_lane->shutdown();
        else if (particle_workers) particle_workers->shutdown();
        shutdown_trace::mark("particle lane joined");
        // #10067: a load still in flight (the menu backdrop) blocks here until its workers return from the disk.
        if (ready_load) shutdown_trace::mark("waiting for the unfinished map load");
        ready_load.reset();
        // That load may have left its emitter data stage running: it reads the filesystem, which goes before the emitters.
        if (unit_emitters) unit_emitters->drop_prepare_ahead();
        // The battle is over: the interface is shown again for whatever comes next (TOGGLE_INTERFACE); the HUD must not outlive
        // its subscription.
        interface_follow.reset();
        InterfaceSwitch::instance().reset();
        // The HUD nodes may already have left their viewport during engine shutdown. The battle is
        // ending, so release its HUD owner without restoring a view that will never be drawn again.
        hud.reset();
        free_game_menu();
        shutdown_trace::mark("map mode teardown begins");
        land_overlay.reset();
        collision_overlay.reset();
        nav_overlay.reset();
        land_deploy_zones.reset();
        // Join any unfinished land cue scan while the catalog and session still exist.
        if (live_options.land && battle_audio) battle_audio->release();
        if (live_options.land && debris_props) debris_props->release();
        if (land_population && renderer) {
            if (live_session) live_session->finish();
            if (battle_effects) battle_effects->release();
            if (unit_emitters) unit_emitters->release();
            land_population->release(*renderer);
            land_population.reset();
        }
        space.reset();
        shutdown_trace::mark("space view freed");
        release_particles();
        particles.reset();
        shutdown_trace::mark("particles freed");
        renderer.reset();
        shutdown_trace::mark("renderer freed");
        if (render_scene_entered) leave_render_scene();
    }

void MapMode::State::refresh_fog_snapshots() {
        if (!fog || !snapshot) return;
        std::vector<sim::RenderInstance> all(snapshot->instances().begin(), snapshot->instances().end());
        snapshot = fog->snapshot(std::move(all));
        if (terrain_snapshot) {
            std::vector<sim::RenderInstance> terrain(
                terrain_snapshot->instances().begin(), terrain_snapshot->instances().end());
            terrain_snapshot = fog->snapshot(std::move(terrain));
        }
        if (fog_renderer_stream != fog->stream()) {
            renderer->reset_fog_stream(fog->stream());
            fog_renderer_stream = fog->stream();
        }
    }

void MapMode::State::build_attached_plan(scene::VfsAssetCache& cache, const SpacePopulation* hardpoints) {
        struct Candidate final {
            const assets::Model* model{};
            const scene::Placement* placement{};
            std::vector<std::optional<sim::math::Mat3x4>> frames;
            std::vector<particles::EffectEvidence> effects;
            particles::VisibilityEvidence visibility{particles::VisibilityEvidence::unknown};
            std::vector<std::uint8_t> hardpoint_hidden;
            bool backdrop{};
        };
        const scene::ObjectResolver resolve = [this](const std::string_view id, const data::Category category) -> std::optional<data::EffectiveObject> {
            if (!catalog) return std::nullopt;
            auto resolved = catalog->resolve(id, category);
            if (!resolved) return std::nullopt;
            return std::move(resolved.value());
        };
        std::vector<Candidate> candidates;
        candidates.reserve(scene->placements.size());
        std::map<std::string, particles::EffectKind> kinds;
        std::map<std::string, std::size_t> capacities;
        // Land asks for what each effect's own data needs, without a minimum (#12302). Space keeps its sizing: its ambient
        // fields were matched with it, and a different reserve changes which particles are born.
        const bool land = map_kind != "space";
        const bool authored = land && !options.attached_capacity_explicit;
        // An every-vertex effect needs one share per vertex of the mesh it is bound to, so its need differs per host. That
        // holds in space too: the haze round a planet of a mod has one glow on each of 732 vertices (legacy #13548).
        std::map<std::string, particles::SystemDefinition> vertex_effects;
        std::map<std::tuple<std::string, std::size_t, std::string>, std::size_t> vertex_requests; // by effect point: names repeat
        for (const scene::Placement& placement : scene->placements) {
            if (placement.model_path.empty()) continue;
            if (hardpoints && hardpoints->is_marker(placement.scene_ordinal)) continue;
            // In a space battle UnitEmitters runs the effects of the units; the objects of the background are left (legacy #13548).
            if (!land && live_session && !(hardpoints && hardpoints->environment_draws(placement.record_ordinal))) continue;
            const assets::Model* model = cache.model(placement.model_path);
            if (model == nullptr || model->proxies.empty()) continue;
            Candidate candidate;
            candidate.model = model;
            candidate.placement = &placement;
            candidate.frames.resize(model->bones.size());
            candidate.effects.resize(model->proxies.size());
            if (auto player = animation::Player::create(*model)) {
                if (auto pose = player.value().sample({}); pose && pose.value().bones.size() == model->bones.size()) {
                    candidate.visibility = particles::VisibilityEvidence::bind_pose;
                    for (std::size_t bone = 0; bone < model->bones.size(); ++bone) {
                        candidate.frames[bone] = particles::fixed_model_frame(
                            pose.value().bones[bone].model_asset, scene::fixed_from_binary32);
                    }
                }
            }
            for (std::size_t ordinal = 0; ordinal < model->proxies.size() && ordinal < placement.effects.size(); ++ordinal) {
                const std::string& path = placement.effects[ordinal].resolved;
                if (path.empty()) continue;
                auto found = kinds.find(path);
                if (found == kinds.end()) {
                    particles::EffectKind kind = particles::EffectKind::unknown;
                    if (auto bytes = filesystem->open(path)) {
                        if (auto system = particles::load_alo(bytes.value(), path); system && !system.value().emitters.empty()) {
                            kind = particles::EffectKind::particle;
                            if (authored) capacities[path] = particles::authored_request(system.value());
                            else if (!options.attached_capacity_explicit)
                                capacities[path] = particles::continuous_capacity(system.value(), options.attached_capacity);
                            if (!options.attached_capacity_explicit
                                && std::any_of(system.value().emitters.begin(), system.value().emitters.end(),
                                    [](const particles::EmitterDefinition& emitter) {
                                        return emitter.creator_id == 35
                                            && emitter.mesh_mode == particles::MeshSpawnMode::every_vertex;
                                    }))
                                vertex_effects.emplace(path, std::move(system.value()));
                        } else if (cache.model(path)) {
                            kind = particles::EffectKind::non_particle;
                        }
                    }
                    found = kinds.emplace(path, kind).first;
                }
                const auto capacity = capacities.find(path);
                std::size_t requested = capacity == capacities.end() ? options.attached_capacity : capacity->second;
                if (const auto effect = vertex_effects.find(path); effect != vertex_effects.end()) {
                    const auto [known, inserted] = vertex_requests.try_emplace(
                        std::tuple{placement.model_path, ordinal, path}, requested);
                    if (inserted) {
                        if (const auto bound = particles::bind_proxy_mesh(*model, ordinal)) {
                            std::size_t vertices{};
                            for (const auto& submesh : bound.value().binding.geometry.submeshes)
                                vertices += submesh.vertices.size();
                            const std::size_t needed = particles::authored_request(effect->second, vertices);
                            known->second = land ? needed
                                : std::max(requested, std::min(needed, particles::map_effect_particle_limit));
                        }
                    }
                    requested = known->second;
                }
                candidate.effects[ordinal] = particles::limited_effect_evidence(found->second, requested,
                    authored ? particles::map_effect_particle_limit : std::numeric_limits<std::size_t>::max());
            }
            if (!land && !placement.object_id.empty()) {
                if (const auto object = resolve(placement.object_id, data::Category::game_object)) {
                    const scene::SpaceObjectTags tags = scene::space_object_tags(*object, resolve);
                    // A placed ship is drawn with its real depth, whatever its type says.
                    candidate.backdrop = in_backdrop_band(tags, *model) && (!hardpoints || hardpoints->environment_draws(placement.record_ordinal));
                    if (hardpoints) candidate.hardpoint_hidden = scene::hidden_hardpoint_proxies(*model, tags.hardpoints,
                        hardpoints->hardpoint_states(placement.scene_ordinal));
                }
            }
            candidates.push_back(std::move(candidate));
        }
        std::vector<particles::MapEffectPlacementInput> inputs;
        inputs.reserve(candidates.size());
        for (const Candidate& candidate : candidates) {
            std::optional<std::uint32_t> alternate = options.effect_alt;
            std::optional<std::uint32_t> level = options.effect_lod;
            if (land) {
                // #12343: the effects follow the state and the detail level the map's own objects are drawn in.
                if (!alternate) alternate = scene::static_effect_alternate;
                if (!level) level = scene::effect_detail_level(*candidate.model, mesh_detail);
            }
            inputs.push_back({candidate.model, candidate.placement, candidate.frames, candidate.effects,
                candidate.visibility, alternate, level, candidate.hardpoint_hidden});
        }
        const std::size_t ordinary = static_cast<std::size_t>(scene->count(scene::Cause::model_particle_system));
        std::size_t budget = options.particle_capacity > ordinary
            ? options.particle_capacity - ordinary : 0;
        if (land && !options.particle_capacity_explicit) {
            // The share of the map's own particle placements stays outside it (prepare_ready_particles).
            budget = particles::land_attached_budget(options.particle_capacity, ordinary, false);
        } else if (map_kind == "space" && !options.particle_capacity_explicit) {
            // What the effects ask for together, so that no later one is left out: the original has no total for a
            // scene (PS-20), and each effect is bounded by itself. Explicit capture controls still exercise exhaustion.
            std::size_t requested = 0;
            for (const auto& candidate : candidates)
                for (const auto& effect : candidate.effects)
                    requested += std::min(effect.requested_capacity, std::numeric_limits<std::size_t>::max() - requested);
            budget = std::max(budget, requested);
        }
        attached_plan = particles::plan_map_effects(inputs, options.particle_seed, budget);
        std::set<std::uint64_t> backdrops;
        for (const Candidate& candidate : candidates)
            if (candidate.backdrop) backdrops.insert(candidate.placement->scene_ordinal);
        for (particles::MapEffectRecord& record : attached_plan.records) record.backdrop = backdrops.contains(record.scene_ordinal);
        attached_budget = budget;
        // Space plans again whenever its population changes; a map reports its loss once.
        if (!attached_budget_reported) {
            auto notes = particles::map_effect_budget_notes(attached_plan, options.map_path, map_layer_id());
            attached_budget_reported = !notes.empty();
            if (attached_budget_reported) publish_viewer_load_notes(std::move(notes), {}, true);
        }
        if (effect_animation_idle()) bind_attached_clips(candidates);
        // legacy #13548: what the environment view moves carries its effects along. A clip that the loader refuses or that
        // does not bind leaves the object in its bind pose there, with a load note, and so its effects here.
        attached_rides.clear();
        std::map<std::pair<const assets::Model*, std::string>, std::shared_ptr<const animation::Player>> players;
        for (const Candidate& candidate : candidates) {
            const scene::Placement& placement = *candidate.placement;
            if (land || !hardpoints || !hardpoints->environment_draws(placement.record_ordinal)
                || placement.idle_animation.empty() || !placement.transform) continue;
            AttachedRide ride;
            for (std::size_t index = 0; index < attached_plan.records.size(); ++index) {
                const particles::MapEffectRecord& record = attached_plan.records[index];
                if (record.scene_ordinal == placement.scene_ordinal && record.status == particles::MapEffectStatus::admitted)
                    ride.bones.emplace(index, candidate.model->proxies[record.proxy_ordinal].bone);
            }
            if (ride.bones.empty()) continue;
            const auto [player, first] = players.try_emplace(std::pair{candidate.model, placement.idle_animation});
            if (first) {
                if (const auto clip = assets::load_animation(*filesystem, placement.idle_animation)) {
                    if (auto bound = animation::Player::create(*candidate.model, &clip.value()))
                        player->second = std::make_shared<const animation::Player>(std::move(bound.value()));
                }
            }
            if (!player->second) continue;
            ride.player = player->second;
            ride.start_frame = placement_start_frame(placement, ride.player->playable_frames());
            if (const auto object = resolve(placement.object_id, data::Category::game_object))
                ride.playback = declared_idle(scene::idle_tags(*object, assets::MapKind::space)).playback;
            ride.placement = placement.transform->matrix;
            attached_rides.push_back(std::move(ride));
        }
    }

std::string MapMode::State::map_layer_id() const {
        if (!filesystem) return {};
        const auto record = filesystem->stat(options.map_path);
        return record ? record.value().layer_id : std::string{};
    }

void MapMode::State::release_particles() {
        if (!particles) return;
        particles->release();
        particle_rids_after_release = particles->live_rids();
        particle_resources_after_release = particles->live_resources();
        if (renderer) particle_fog_consumers_after_release = renderer->fog_status().external_consumers;
    }

std::uint64_t map_mode_detail::OwnerProbeBackend::create_emitter(const particles::EmitterRenderPlan& plan) {
        if (!plan.drawable) { cause_ = "plan is not drawable: " + plan.cause; return 0U; }
        if (const auto valid = validate_material(GodotParticleBackend::material_for(plan)); !valid) {
            cause_ = valid.error().message;
            return 0U;
        }
        if (resolver_(plan.texture) == nullptr) {
            cause_ = "colour texture '" + plan.texture + "' did not resolve";
            return 0U;
        }
        return next_++;
    }

void map_mode_detail::MapParticleProvider::follow_lighting(const GodotRenderer& renderer) {
        const auto& lighting = renderer.lighting();
        if (!lighting) return;
        backend_->set_lighting({.toward_light = lighting->toward_light, .diffuse = lighting->sun_diffuse,
            .specular = lighting->specular, .fill = lighting->sph_fill});
    }

void map_mode_detail::MapParticleProvider::capture_fog_evidence(const GodotRenderer& renderer, const FogMode& fog) {
        const auto resources = backend_->fog_emitter_evidence();
        const auto consumers = renderer.external_fog_consumers();
        const auto selected = fog.source().find(fog.team());
        const auto& sources = fog.sources();
        const auto source = std::find_if(sources.begin(), sources.end(),
            [&](const auto& entry) { return entry.team == fog.team(); });
        for (ParticlePlacement& placement : placements_) {
            for (auto& emitter : placement.emitters) {
                emitter.fog_source_sha256 = source == sources.end() ? "" : source->sha256;
                emitter.fog_team = fog.team();
                emitter.fog_tick = fog.tick();
                emitter.fog_revision = selected ? selected->revision() : 0;
                const auto resource = std::find_if(resources.begin(), resources.end(),
                    [&](const auto& item) { return item.resource == emitter.resource; });
                // The logical resource survives empty spans, while a recreated
                // material owns a new fog-consumer registration.
                emitter.fog_handle = resource == resources.end() ? 0 : resource->fog_handle;
                const auto consumer = std::find_if(consumers.begin(), consumers.end(),
                    [&](const auto& item) { return item.handle == emitter.fog_handle; });
                emitter.quads = 0;
                emitter.minimum_attenuation = emitter.maximum_attenuation = 0;
                if (resource != resources.end()) {
                    emitter.quads = resource->quads;
                    emitter.minimum_attenuation = resource->minimum_attenuation;
                    emitter.maximum_attenuation = resource->maximum_attenuation;
                }
                emitter.fog_bound = consumer != consumers.end() && consumer->bound;
            }
        }
    }

} // namespace eawr::presentation::godot_backend
