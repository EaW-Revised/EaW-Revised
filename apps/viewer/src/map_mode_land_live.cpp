#include "map_mode_internal.hpp"
#include "land_battle_camera.hpp"
#include "land_battle_scene.hpp"
#include "land_damage_assets.hpp"
#include "land_minimap.hpp"
#include "clone_emitter_pose.hpp"
#include "emitter_asset_inputs.hpp"
#include "battle_effects.hpp"
#include "frame_timer.hpp"
#include "gpu_memory_trace.hpp"
#include "particle_ground.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/land_flag.hpp"
#include "eawr/presentation/ui/placement_verdict.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "viewer_light_scale.hpp"
#include <godot_cpp/classes/viewport.hpp>
#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <map>
#include <set>

namespace eawr::presentation::godot_backend {

namespace {
// Owner pathing diagnosis: one stderr line per rows re-map and per turn-in-place change (rate-limited). Logging only; the
// simulation never reads it (docs/land-live-view.md, "Land movement debug overlay").
void write_land_move_trace(const sim::tactical::LandMoveTrace& event) {
    static sim::tactical::LandMoveTraceLimiter limiter;
    const auto line = limiter.line(event);
    if (!line.empty()) std::fprintf(stderr, "%s\n", line.c_str());
}
} // namespace

void MapMode::State::install_land_move_trace_log() { sim::tactical::set_land_move_trace_sink(&write_land_move_trace); }

bool MapMode::State::begin_land_session(Node3D& host, const assets::Map& map) {
    if (!skirmish::land_session_allowed(static_cast<bool>(options.borrowed_battle)))
        return fail_ready(std::string(presentation::ui::setup_notice(presentation::ui::SetupNotice::land_not_built)));
    live_options.land = true;
    live_options.real_time = options.interactive;
    live_options.warmup_frames = options.warmup_frames;
    // BLD-11/12/13: a land battle waits behind the loading screen's Begin like space does. A hosted
    // screen sets the barrier itself; otherwise `--eawr-live-begin` or the interactive default decides.
    open_loading_screen(host, map);
    load_report(presentation::ui::load_stage_map, 1, 1);
    if (!catalog) return fail_ready("land live battle requires the XML catalog");
    return true;
}

bool MapMode::State::ready_land_session(Node3D& host, const assets::Map& map) {
    if (live_session) return true;
    if (!begin_land_session(host, map)) return false;
    live_session = std::make_unique<LiveSessionView>(live_options);
    std::string error;
    if (!live_session->prepare(*filesystem, *catalog, options.map_path, error) || !live_session->start(error))
        return fail_ready(error);
    load_report(presentation::ui::load_stage_session, 1, 1);
    return true;
}

bool MapMode::State::ready_land_live(Node3D& host, const assets::Map& map,
    std::vector<sim::RenderInstance>& instances, sim::AssetId& next_asset, sim::EntityId& next_entity,
    const EnqueueLoadStep* enqueue) {
    if (!ready_land_session(host, map)) return false;
    // MM-22: map mini chunks 5 and 6 are the playable box; the original ignores a zero vector.
    minimap_land_playable.reset();
    for (const auto& volume : map.volumes) {
        const auto zero = [](const assets::SourceVec3& value) { return value.x == 0 && value.y == 0 && value.z == 0; };
        if (volume.min_field_id == 5 && !zero(volume.minimum) && !zero(volume.maximum))
            minimap_land_playable = {volume.minimum.x, volume.minimum.y, volume.maximum.x, volume.maximum.y};
    }
    // MM-23: map header mini chunk 6 is the environment number.
    minimap_land_environment = -1;
    for (const auto& field : map.root_fields) {
        if (field.id != 6 || field.bytes.size() != 4) continue;
        std::uint32_t value = 0;
        for (unsigned byte = 0; byte < 4; ++byte)
            value |= std::to_integer<std::uint32_t>(field.bytes[byte]) << (8U * byte);
        minimap_land_environment = static_cast<std::int32_t>(value);
    }
    std::string error;
    if (options.interactive && !map_camera) {
        if (!map.terrain || !tactical || !live_session->start_data())
            return fail_ready("interactive land battle needs terrain and tactical camera constants");
        // Project camera policy: the existing land XML pose, bounded by the terrain,
        // starts on the local player's prepared company members instead of a fixed player marker.
        eawr::viewer::MapCameraConfig config;
        config.mode = camera::Mode::land;
        config.map_path = options.map_path;
        config.map_sha256 = map_hash;
        config.bindings_path = "map-camera-bindings.json";
        config.bounds = {0.0F, static_cast<float>(map.terrain->width - 1) * map.terrain->cell_spacing,
            0.0F, static_cast<float>(map.terrain->height - 1) * map.terrain->cell_spacing,
            options.map_path, "land-skirmish-terrain-extent", "project-authored"};
        double x = 0.0, y = 0.0;
        std::size_t count = 0;
        const auto& start_units = live_session->start_data()->units;
        // The squads, not the base building: it can stand far from them. A start without squads keeps every unit.
        const auto is_squad = [](const eawr::battle::StartUnit& unit) {
            return unit.role == eawr::battle::UnitRole::free_unit || unit.role == eawr::battle::UnitRole::craft;
        };
        const bool has_squads = std::any_of(start_units.begin(), start_units.end(), [&](const auto& unit) {
            return unit.state.owner == live_session->local_player() && is_squad(unit);
        });
        for (const auto& unit : start_units) {
            if (unit.state.owner != live_session->local_player()) continue;
            if (has_squads && !is_squad(unit)) continue;
            x += static_cast<double>(unit.state.position.x.raw()) / static_cast<double>(sim::math::Fixed::scale);
            y += static_cast<double>(unit.state.position.y.raw()) / static_cast<double>(sim::math::Fixed::scale);
            ++count;
        }
        if (count == 0) return fail_ready("interactive land camera has no local starting members");
        const auto target = requested_target.value_or(std::array<float, 2>{
            static_cast<float>(x / static_cast<double>(count)), static_cast<float>(y / static_cast<double>(count))});
        config.target_x = std::clamp(target[0], config.bounds.min_x, config.bounds.max_x);
        config.target_y = std::clamp(target[1], config.bounds.min_y, config.bounds.max_y);
        config.zoom = tactical->zoom;
        config.yaw_degrees = tactical->yaw_degrees;
        auto source = load_map_camera(camera::Mode::land, error, &config);
        if (!source) return fail_ready(error);
        if (!activate_land_camera(host, map, std::move(*source))) return false;
        renderer->set_camera(camera);
    }
    particle_workers = std::make_unique<ParticleWorkers>(live_options.particle_workers.value_or(
        ParticleWorkers::default_count(platform::ThreadWorkerAdapter::hardware_worker_count())));
    if (particles) particles->set_workers(particle_workers.get());
    live_session->set_pose_workers(particle_workers.get());
    live_session->prepare_land_models(*filesystem, *catalog);
    // #5835 PR1: the land shots, hits and ground impacts. Presentation only: it reads the published snapshots
    // (combat events and projectiles), including the launch position chosen by the weapon service.
    battle_effects = std::make_unique<BattleEffects>(host, *filesystem, *catalog);
    battle_effects->set_workers(particle_workers.get());
    battle_effects->set_land_battle();
    if (auto detail = battle_effects->set_particle_detail(live_options.particle_detail); !detail)
        return fail_ready(core::format_diagnostic(detail.error()));
    battle_effects->collect_axis_diagnostics(!options.report_path.empty());
    // BP-60, BP-77: projectile and construction slots still load on demand.
    // Only the starting structures' damage stages are prepared here.
    if (options.map_effects) {
        unit_emitters = std::make_unique<UnitEmitters>(host, *filesystem, live_session->durability()->profiles);
        unit_emitters->set_workers(particle_workers.get());
        if (auto detail = unit_emitters->set_particle_detail(live_options.particle_detail); !detail)
            return fail_ready(core::format_diagnostic(detail.error()));
    }
    battle_effects->set_land_muzzle_lookup([this](sim::EntityId shooter, std::uint32_t bone,
        const sim::tactical::TacticalSnapshot& prefire) -> std::optional<particles::Vec3> {
        const auto root = live_session->land_birth_pose(shooter, prefire);
        if (!root) return std::nullopt;
        const auto posed = land_population->live_bone_frame(shooter, bone, {}, &*root);
        // The muzzle marker can hide its attached geometry while its transform still places the shot.
        if (!posed) return std::nullopt;
        return particles::source_emitter_frame(posed->transform).origin;
    });
    battle_effects->set_unit_light([this](const sim::EntityId unit) { return live_session->unit_light(unit); });
    battle_effects->set_death_clone_draw([this](const sim::EntityId unit, const std::uint64_t death_tick) {
        return live_session->death_clone_draw(unit, death_tick);
    });
    battle_effects->prepare(*live_session->tables(), *live_session->effects_combat());
    // Reserve authored breakoffs before the projectile pool takes its slots.
    debris_props = std::make_unique<DebrisProps>(host, *filesystem, *catalog);
    debris_props->set_workers(particle_workers.get());
    if (auto detail = debris_props->set_particle_detail(live_options.particle_detail); !detail)
        return fail_ready(core::format_diagnostic(detail.error()));
    if (auto terrain = live_session->land_terrain()) {
        const auto ground = std::make_shared<const ParticleGround>(std::move(terrain));
        battle_effects->set_ground(ground);
        debris_props->set_ground(ground);
        if (unit_emitters) unit_emitters->set_ground(ground);
        if (particles) particles->set_ground(ground);
    }
    live_session->attach_debris(*debris_props);
    // The land session feeds the projectile observer (fog and visibility of each shot) and the model projectile pool
    // the way a space session does: without this call no land shot ever gets a visibility entry, so every flying shot
    // is counted hidden and only its ground impact is drawn (#5835 PR2, 11-15 capture: 4560 hidden, 0 drawn).
    live_session->attach_projectile_models(*battle_effects);
    land_overlay = std::make_unique<LandOverlayView>(host);
    land_deploy_zones = std::make_unique<LandDeployZoneView>(host);
    land_deploy_zones->prepare(*filesystem, *catalog, live_session->land_deploy_types());
    install_land_move_trace_log();
    battle = std::make_unique<BattleInput>(host);
    battle->prepare(*filesystem, *catalog, *live_session, options.shaders);
    battle->set_move_feedback([this](const sim::math::Vec3& point, const ui::OrderMode mode,
                                     const bool double_click, const std::uint64_t tick) {
        // OF-06/07: use the submitted local squads. A selection of buildings alone cannot move.
        const auto* input = live_session->order_input();
        const auto terrain = live_session->land_terrain();
        if (!input || !terrain || !std::any_of(input->selection().begin(), input->selection().end(), [this](const auto id) {
            const auto* unit = live_session->snapshot_index().instance(id);
            return unit && unit->owner == live_session->local_player() && live_session->squadron_members().contains(id);
        })) return;
        if (!battle_effects->move_feedback(point, mode, double_click, tick)) return;
        if (hud && hud->minimap()) {
            constexpr double unit = static_cast<double>(sim::math::Fixed::scale);
            const auto centre = ui::minimap_point(land_minimap_extents(*terrain, minimap_land_playable),
                static_cast<double>(point.x.raw()) / unit, static_cast<double>(point.y.raw()) / unit);
            hud->minimap()->move_feedback(centre, mode, double_click);
        }
    });
    // Before the scene, as in space: what the interface takes on the card is then part of the count of the battle's memory
    // (#13761), and it differs a lot between mods.
    // Retail land and space share one tactical shell. Land fills its selection cards from the squad roster and, since
    // #7190, its reinforcement pane from the pool. The shared radar is updated after the land camera and poses.
    load_report(presentation::ui::load_stage_interface, 0, 1);
    if (!build_hud(host, map.context_name, enqueue, false)) return fail_ready(failure);
    if (enqueue) {
        (*enqueue)([this, &host, &map, &instances, &next_asset, &next_entity, enqueue] {
            return compose_land_live(host, map, instances, next_asset, next_entity, enqueue);
        });
        return true;
    }
    return compose_land_live(host, map, instances, next_asset, next_entity, nullptr);
}

bool MapMode::State::compose_land_live(Node3D& host, const assets::Map& map,
    std::vector<sim::RenderInstance>& instances, sim::AssetId& next_asset, sim::EntityId& next_entity,
    const EnqueueLoadStep* enqueue) {
    load_report(presentation::ui::load_stage_interface, 1, 1);
    SpacePopulation::Options population;
    population.map_sha256 = map_hash; population.catalog = &*catalog;
    population.mesh_detail = mesh_detail;
    population.policy = policy; population.shadows = shadows;
    population.environment_source = environment_choice;
    population.environment = environment; // the light of this battle, not the map's first
    population.sets_light = false;
    population.animation_frames = options.particle_frames; population.live_clock = true;
    population.team_colour = [](const scene::Placement& placement) { return placement.team_colour; };
    population.placed_ships = live_session->placed_ships();
    land_population = std::make_unique<LandBattleScene>(std::move(population), live_session->land_terrain());
    live_session->trace_frames(perf_trace.has_value());
    land_population->trace_frames(perf_trace.has_value());
    assets::Map members;
    members.source = map.source; members.kind = assets::MapKind::land;
    land_population->on_files_counted([this](const BattleFiles& files) { expect_battle_memory(files); });
    if (!land_population->compose(*renderer, members, *filesystem, camera, {}, next_asset, next_entity))
        return fail_ready(land_population->failure());
    bool preparing_damage = false;
    if (const auto* start = live_session->start_data()) {
        LandDamageAssets damage;
        std::set<sim::tactical::TypeId> structures;
        for (const auto& unit : start->units) {
            // Both the prebuilt structure and its hidden parent pad have their own slot.
            if (unit.role != eawr::battle::UnitRole::station && unit.role != eawr::battle::UnitRole::map_object
                && unit.role != eawr::battle::UnitRole::placed) continue;
            const auto ship = live_session->composed_ship(unit.state.entity_id);
            if (!ship) continue;
            const auto* type = live_session->tables()->find(unit.type);
            if (!type || type->under_construction) continue;
            structures.insert(unit.state.type_id);
            damage.add(*ship, type->damage_stages, land_population->live_highest_alternate(*ship));
        }
        land_population->prefetch_damage_textures(*renderer, damage);
        if (unit_emitters) {
            EmitterAssetInputs inputs;
            for (const auto& [ship, alternates] : damage.alternates()) {
                const auto view = land_population->live_ship_emitter_assets(ship);
                if (view && view->placement) inputs.add_damage(*view->placement, alternates);
            }
            if (!inputs.recipes().empty()) {
                try {
                    unit_emitters->start_prepare(std::move(inputs), filesystem);
                    preparing_damage = true;
                } catch (const std::exception& problem) {
                    return fail_ready(std::string("land damage worker failed: ") + problem.what());
                }
            }
        }
        if (!structures.empty() && !battle_effects->prepare_death_effects(structures, *particle_workers))
            return fail_ready("land death effect preparation failed");
    }
    load_report(presentation::ui::load_stage_scene, 1, 1);
    land_static_instances = instances;
    // The composed roster has both armies. Wait for the first filtered frame before submitting it.
    if (!land_fog) instances.insert(instances.end(), land_population->instances().begin(), land_population->instances().end());
    if (preparing_damage) {
        try {
            unit_emitters->take_prepare();
            unit_emitters->finish_prepare_assets();
        } catch (const std::exception& problem) {
            return fail_ready(std::string("land damage preparation failed: ") + problem.what());
        }
    }
    // Both loading paths finish the cue scan and publish the streams before Begin.
    prepare_battle_audio(host, enqueue ? *enqueue : EnqueueLoadStep{}, &map);
    battle_audio->trace_frames(perf_trace.has_value());
    const auto& session_options = live_session->options();
    if (!session_options.ability_demo && !session_options.borrowed_battle && !session_options.borrowed_feed
        && !live_session->observer_multiplayer()) {
        battle->set_abilities(&live_session->abilities(), &live_session->abilities());
    }
    host.set_process_input(true); host.set_process_unhandled_input(true);
    // The interface was built before the scene; its buttons and cards are tied to the battle here.
    const auto finish = [this, &host](const bool complete_loading) {
        return (!hud || finish_build_hud(host)) && finish_ready_land_live(complete_loading);
    };
    if (!enqueue) return finish(true);
    (*enqueue)([finish] { return finish(false); });
    return true;
}

bool MapMode::State::finish_ready_land_live(const bool complete_loading) {
    if (complete_loading) complete_land_loading();
    return true;
}

void MapMode::State::complete_land_loading() {
    battle_audio->finish_loading();
    live_session->loading_complete();
    if (live_session->phase() == LiveSessionView::Phase::ready) battle_audio->loading_complete();
    load_progress.complete();
    if (loading) {
        if (live_session->phase() == LiveSessionView::Phase::ready) loading->show_ready();
        else loading->dismiss();
    }
    sync_battle_hud();
}

// WLEN-44: each game frame, every WIND_DISTURBANCE object that moved from the frame before last to the last frame adds a
// disturbance at its current position (debug build); the battle's particle owners read the list as they step.
bool MapMode::State::feed_land_wind() {
    const auto& wind_frame = live_session->battle_frame();
    if (!wind_frame.latest || !catalog) return true;
    const auto tick = wind_frame.latest->completed_tick();
    if (land_wind_tick == tick) return true;
    land_wind_tick = tick;
    if (!land_wind_sources_read && live_session->tables()) {
        land_wind_sources_read = true;
        for (const auto& unit : live_session->tables()->units) {
            std::optional<particles::WindDisturbanceSource> source;
            const auto object = catalog->resolve(unit.id, data::Category::game_object);
            if (object && live::wind_disturbance_behavior(object.value().single_text("Behavior"),
                    object.value().single_text("LandBehavior"))) {
                auto& values = source.emplace();
                const auto authored = [&](const std::string_view tag, float& value) {
                    const auto text = object.value().single_text(tag);
                    if (text.empty()) return;
                    if (const auto parsed = data::retail::float_value(text))
                        value = static_cast<float>(static_cast<double>(parsed->value.raw()) / sim::math::Fixed::scale);
                };
                authored("Wind_Disturbance_Strength", values.strength);
                authored("Wind_Disturbance_Radius", values.radius);
                authored("Wind_Disturbance_Sphere_Alpha", values.sphere_alpha);
            }
            land_wind_sources.emplace(eawr::battle::type_id(unit.id), source);
        }
    }
    land_wind.clear();
    const auto previous = tick >= 1 ? live_session->snapshot_at(tick - 1) : nullptr;
    const auto before = tick >= 2 ? live_session->snapshot_at(tick - 2) : nullptr;
    const auto real = [](const sim::math::Fixed value) {
        return static_cast<float>(static_cast<double>(value.raw()) / sim::math::Fixed::scale);
    };
    const auto column = [&](const sim::math::Mat3x4& transform, const std::size_t index) {
        return particles::Vec3{real(transform.rows[0][index]), real(transform.rows[1][index]), real(transform.rows[2][index])};
    };
    if (previous && before) {
        using Positions = std::vector<std::pair<sim::EntityId, particles::Vec3>>;
        const auto positions = [&](const sim::tactical::TacticalSnapshot& snapshot) {
            Positions rows;
            for (const auto& instance : snapshot.instances()) rows.emplace_back(instance.entity_id, column(instance.fixed_transform, 3));
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            return rows;
        };
        const auto find = [](const Positions& rows, const sim::EntityId id) -> const particles::Vec3* {
            const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, const sim::EntityId key) { return row.first < key; });
            return at != rows.end() && at->first == id ? &at->second : nullptr;
        };
        std::optional<Positions> last, earlier;
        for (const auto& instance : wind_frame.latest->instances()) {
            const auto source = land_wind_sources.find(instance.type_id);
            if (source == land_wind_sources.end() || !source->second) continue;
            if (!last) { last = positions(*previous); earlier = positions(*before); }
            const auto* moved_to = find(*last, instance.entity_id);
            const auto* moved_from = find(*earlier, instance.entity_id);
            if (!moved_to || !moved_from) continue;
            if (const auto disturbance = particles::object_wind_disturbance(column(instance.fixed_transform, 3),
                    column(instance.fixed_transform, 0), *moved_to, *moved_from, *source->second))
                land_wind.push_back(*disturbance);
        }
    }
    const auto refused = [this](const core::Result<void>& set) {
        if (!set) failure = core::format_diagnostic(set.error());
        return !set;
    };
    if (battle_effects && refused(battle_effects->set_wind_disturbances(land_wind))) return false;
    if (unit_emitters && refused(unit_emitters->set_wind_disturbances(land_wind))) return false;
    if (debris_props && refused(debris_props->set_wind_disturbances(land_wind))) return false;
    if (particles && refused(particles->set_wind_disturbances(land_wind))) return false;
    return true;
}

std::optional<int> MapMode::State::process_land_live(double delta, const core::tick_profile::Recording& ui_recording) {
    // finish() already ran (or the session never started): a later frame must not touch the closed session.
    if (completed || !live_session) return std::nullopt;
    // Composition precedes the cursor update. Input may have ended or replaced the drag since that update.
    presentation::ui::discard_stale_placement(land_preview_type, battle->placing(), [this] {
        live_session->placement_preview(battle->placing(), std::nullopt);
    });
    // The trace's particle counts start over with every frame, as in the space view.
    if (perf_trace) GodotParticleBackend::begin_frame_measurement(true);
    const assets::Vec3f eye = space::source_from_render(camera.eye);
    live_session->set_silhouette_eye({eye.x, eye.y, eye.z});
    auto update = live_session->frame(*land_population, *renderer, delta);
    if (!update) {
        failure = core::format_diagnostic(update.error()); completed = true;
        live_session->finish(); status = "failed"; (void)write_report(); return 2;
    }
    const auto& state = update.value();
    if (!state.error && !feed_land_wind()) {
        completed = true; live_session->finish(); status = "failed"; (void)write_report(); return 2;
    }
    if (perf_trace) land_submit_ms = 0.0;  // draw_map_frame adds the renderer submit to this frame's snapshot copy
    if (state.instances) {
        FrameTimer copy_timer(perf_trace ? &land_submit_ms : nullptr, true);
        auto instances = land_static_instances;
        instances.insert(instances.end(), state.instances->begin(), state.instances->end());
        const auto& battle_data = live_session->battle_frame();
        if (battle_effects && battle_data.previous && battle_data.latest)
            battle_effects->place_land_launches(*land_population, *battle_data.previous, *battle_data.latest,
                battle_data.alpha, std::span(instances).subspan(land_static_instances.size()));
        if (land_fog && (!battle_data.latest || !land_fog->update(battle_data.fog,
                live_session->local_player(), battle_data.latest->completed_tick(), live_session->local_reveal()))) {
            failure = "missing or mismatched local land fog for the presented snapshot";
            live_session->finish(); completed = true; status = "failed"; (void)write_report(); return 2;
        }
        snapshot = std::make_shared<const sim::RenderSnapshot>(frame, std::move(instances),
            land_fog ? land_fog->grids : sim::fog::FogGridSet{});
    }
    if (battle_effects) {
        const auto& battle_data = live_session->battle_frame();
        if (!state.error && battle_data.latest && battle_data.previous) {
            const auto snapshot_at = [this](const std::uint64_t at) { return live_session->snapshot_at(at); };
            // Emitters run before the effects, as in space: the effects' frame forgets the flights that
            // ended, and a trail's last samples still read them.
            if (unit_emitters) {
                unit_emitters->follow_lighting(*renderer);
                unit_emitters->set_clone_ships(live_session->clone_ships());
                if (!unit_emitters->frame(*land_population, battle_data.reached, snapshot_at,
                        live_session->local_player(), *battle_data.previous, *battle_data.latest,
                        [this](const std::size_t ship, const double at) {
                            return clone_emitter_pose(*live_session, *land_population, *unit_emitters, ship, at);
                        },
                        // BP-60: a model projectile's flame and smoke ride its flight.
                        [this, &snapshot_at](const std::size_t ship, const double at) {
                            return battle_effects->projectile_model_pose_at(*land_population, ship, snapshot_at, at);
                        },
                        [this](const ProjectileSample::Stamp posed) { battle_effects->record_projectile_pose(posed); },
                        camera, battle_data.presented_tick, live_session->reveal_all(),
                        [this](const sim::EntityId entity) { return live_session->unit_opacity(entity); }, {},
                        [this](const std::size_t ship) { return battle_effects->projectile_model_opacity(ship); },
                        [this](const std::size_t ship) { return live_session->clone_birth_tick(ship); },
                        [this, &battle_data, &snapshot_at](const std::size_t ship) {
                            return battle_effects->projectile_model_birth(ship, *battle_data.latest, snapshot_at);
                        })) {
                    failure = unit_emitters->failure(); completed = true;
                    live_session->finish(); status = "failed"; (void)write_report(); return 2;
                }
            }
            battle_effects->note_wreck_ends(live_session->wreck_ends_after(battle_effects->wreck_ends_noted()));
            // As in space: an effect on a unit follows the bone it hangs on, and a dead unit's death clone takes it over. A
            // clone that retires at the end of this frame counts as gone already.
            const auto retiring = live_session->retiring_ships();
            battle_effects->set_clones([this, retiring](const sim::EntityId unit, const std::string& bone)
                    -> std::optional<BattleEffects::CloneBone> {
                const auto posed = land_population->clone_bone_frame(unit, bone, retiring);
                if (!posed) return std::nullopt;
                return BattleEffects::CloneBone{{particles::source_emitter_frame(posed->frame.transform), posed->frame.visible},
                    posed->named};
            });
            const bool shown = battle_effects->frame(battle_data.reached, *battle_data.previous, *battle_data.latest,
                battle_data.alpha,
                [this](const sim::EntityId entity) { return live_session->unit_frame(entity); },
                camera, battle_data.presented_tick, snapshot_at,
                [this, retiring](const sim::EntityId entity, const std::uint32_t bone)
                        -> std::optional<BattleEffects::ContactBoneFrame> {
                    const auto posed = land_population->live_bone_frame(entity, bone, retiring);
                    if (!posed) return std::nullopt;
                    return BattleEffects::ContactBoneFrame{particles::source_emitter_frame(posed->transform), posed->visible};
                });
            if (shown && debris_props && !debris_props->effects(camera, battle_data.presented_tick)) {
                failure = debris_props->failure(); completed = true;
                live_session->finish(); status = "failed"; (void)write_report(); return 2;
            }
            GodotParticleBackend::flush_merged();
            if (!shown) {
                failure = battle_effects->failure(); completed = true;
                live_session->finish(); status = "failed"; (void)write_report(); return 2;
            }
        }
    }
    // Service the listener and mixer even while held or paused. Only consume terminal
    // sounds when the Begin barrier has opened and the combat half can present them.
    if (!state.error && battle_audio) {
        FrameTimer timer(perf_trace ? &audio_ms : nullptr);
        if (battle_audio->frame_before_combat(*live_session, battle->take_acknowledgements(),
                live_session->take_ability_clicks(), camera, delta, live_session->take_reinforcement_feedback())) {
            battle_audio->frame_combat(*live_session, battle_effects->take_terminal_sounds());
        }
    }
    if (const auto failed = draw_map_frame(delta)) return failed;
    // The shared writer (space calls it too): sim tick phases, session and pose timings, effects, submit cost.
    record_frame_trace(delta, ui_recording);
    const auto tick = static_cast<std::uint64_t>(live_session->presented_tick());
    if (!options.report_path.empty() && land_clip_tick != tick) {
        land_clip_tick = tick;
        // The member trace can fill up before the first purchase. Keep the
        // same report budget separately for owner-only transport samples.
        const auto arrivals = live_session->land_transports(tick);
        std::vector<const LiveSessionView::LandTransportSlot*> submitted(arrivals.size());
        // Check the actual snapshot, including unused slots after departure.
        // A phase or even a composed model alone cannot prove submission.
        if (snapshot) for (const auto& slot : live_session->land_transport_slots()) {
            if (!slot.ship) continue;
            const auto hull = land_population->live_hull_entities(*slot.ship);
            const auto pieces = snapshot->instances();
            if (std::none_of(pieces.begin(), pieces.end(), [&](const auto& piece) {
                    return std::find(hull.begin(), hull.end(), piece.entity_id) != hull.end();
                })) continue;
            land_transport_last_submitted_tick = tick;
            if (slot.row && *slot.row < submitted.size()) submitted[*slot.row] = &slot;
        }
        for (std::size_t index = 0; index < arrivals.size(); ++index) {
            if (land_landing_trace.size() >= 8192) break;
            const auto& bound = arrivals[index];
            const auto& landing = bound.state;
            const auto& transport = *bound.transport;
            const auto* slot = submitted[index];
            const auto view = slot ? land_population->live_ship_emitter_view(*slot->ship) : std::nullopt;
            const auto* root = view && view->model_to_world ? &*view->model_to_world : nullptr;
            const auto world = [](sim::math::Fixed v) { return static_cast<double>(v.raw()) / sim::math::Fixed::scale; };
            std::ostringstream row;
            row << std::setprecision(12) << "{\"tick\":" << tick << ",\"owner\":" << landing.owner << ",\"company\":" << landing.company
                << ",\"transport\":" << json(transport.type) << ",\"model\":" << json(transport.model)
                << ",\"created_frame\":" << landing.created_frame << ",\"phase\":" << static_cast<unsigned>(landing.phase)
                << ",\"phase_frame\":" << landing.phase_frame << ",\"phase_length\":" << landing.phase_length
                << ",\"hold_until\":" << landing.hold_until << ",\"groups_done\":" << landing.groups_done
                << ",\"landing_clip_frames\":" << transport.landing_clip_frames
                << ",\"takeoff_clip_frames\":" << transport.takeoff_clip_frames
                << ",\"presented_tick\":" << live_session->presented_tick()
                << ",\"position\":[" << world(root ? root->rows[0][3] : landing.point.x) << ','
                << world(root ? root->rows[1][3] : landing.point.y) << ',' << world(root ? root->rows[2][3] : landing.transport_z)
                << "],\"yaw\":" << (root ? live::instance_yaw_degrees(*root) : world(landing.yaw))
                << ",\"submitted\":" << (slot ? "true" : "false");
            const auto* request = slot ? &live_session->transport_request(*slot) : nullptr;
            const auto* clip = request ? land_population->live_clip(request->ship, request->alternate) : nullptr;
            if (clip && root) {
                const auto& placed = land_population->placed_units()[request->ship];
                row << ",\"submitted_model\":" << json(view->placement->model_path)
                    << ",\"clip\":" << (request->alternate || !transport.landing_clip_frames ? "\"takeoff\"" : "\"land\"")
                    << ",\"clip_path\":" << json(request->alternate ? placed.alternate_clip : placed.clip)
                    << ",\"clip_frame\":" << static_cast<double>(request->position.position) / request->position.subdivisions
                    << ",\"clip_fps\":" << clip->frames_per_second();
            } else row << ",\"clip\":\"\",\"clip_frame\":null,\"clip_fps\":null";
            row << '}';
            land_landing_trace.push_back(row.str());
        }
        for (const auto& unit : live_session->visible_units()) {
            const auto clip = live_session->land_animation_sample(unit.entity);
            if (!clip) continue;
            if (eawr::presentation::live::clip_variant_type(clip->type) == eawr::presentation::animation::clip_types::attack)
                ++land_attack_samples;
            else if (clip->type == eawr::presentation::animation::clip_types::attack_idle) ++land_attack_idle_samples;
        }
    }
    if (!options.report_path.empty() && land_trace_tick != tick && land_pose_trace.size() < 8192) {
        // Match the clip's completed tick, even when the newer snapshot is ahead.
        const auto firing = live_session->snapshot_at(tick);
        std::map<sim::EntityId, const sim::tactical::Projectile*> launches;
        if (firing) for (const auto& bolt : firing->projectiles())
            if (bolt.weapon == sim::tactical::object_weapon && bolt.travelled.raw() == 0 && !bolt.muzzle_delay_until)
                launches.try_emplace(bolt.shooter, &bolt);
        // A presented frame can span several simulation ticks. Keep the retained
        // snapshots together so each local member uses the same terrain samples.
        std::vector<std::shared_ptr<const sim::tactical::TacticalSnapshot>> samples;
        if (firing) samples.push_back(firing);
        const auto previous_tick = land_trace_tick.value_or(tick);
        for (auto t = tick; t > 0 && t - 1 > previous_tick; ) {
            const auto prior = live_session->snapshot_at(--t);
            if (!prior) break;
            samples.push_back(prior);
        }
        land_trace_tick = tick;
        // The procedural turret uses the latest snapshot. Keep the first body shot per
        // shooter in that sample with its own event tick (distinct from presented time).
        std::map<sim::EntityId, const sim::tactical::CombatEvent*> body_shots;
        if (const auto& latest = live_session->battle_frame().latest) {
            for (const auto& event : latest->combat_events()) {
                if (event.kind == sim::tactical::CombatEventKind::weapon_fired && event.weapon == sim::tactical::object_weapon)
                    body_shots.try_emplace(event.shooter, &event);
            }
        }
        // A retained aim or earlier shot can name a target that has left sight
        // or been removed. Only expose IDs still shown in this frame.
        const auto& visible = live_session->visible_units();
        const auto visible_target = [&](const sim::EntityId id) {
            const auto row = std::lower_bound(visible.begin(), visible.end(), id,
                [](const auto& unit, const sim::EntityId target) { return unit.entity < target; });
            if (row == visible.end() || row->entity != id || live_session->snapshot_index().is_script_hidden(id)
                || !land_population->live_ship_drawn(row->ship)) return sim::invalid_entity_id;
            return id;
        };
        for (const auto& unit : visible) {
            if (land_pose_trace.size() >= 8192) break;
            const auto root = live_session->squadron_of().find(unit.entity);
            if (root == live_session->squadron_of().end()) continue;
            const auto field = live_session->land_terrain();
            const auto height = field->height_at(
                sim::math::Fixed::from_raw(static_cast<std::int64_t>(unit.position[0] * sim::math::Fixed::scale)),
                sim::math::Fixed::from_raw(static_cast<std::int64_t>(unit.position[1] * sim::math::Fixed::scale)));
            std::ostringstream row;
            row << std::setprecision(12) << "{\"tick\":" << tick << ",\"entity\":" << unit.entity
                << ",\"squad\":" << root->second << ",\"owner\":" << unit.owner << ",\"position\":["
                << unit.position[0] << ',' << unit.position[1] << ',' << unit.position[2] << "],\"yaw\":" << unit.yaw
                << ",\"drawn\":" << (land_population->live_ship_drawn(unit.ship) ? "true" : "false")
                << ",\"clip_type\":";
            if (const auto clip = live_session->land_animation_sample(unit.entity)) {
                namespace live = eawr::presentation::live;
                row << live::clip_variant_type(clip->type) << ",\"clip_index\":" << live::clip_variant_index(clip->type)
                    << ",\"clip_rate\":" << clip->rate << ",\"clip_position_1024\":" << clip->position;
                // UA-15: the shot playing on top of that clip.
                if (clip->layer) row << ",\"firing_layer\":{\"clip_index\":" << live::clip_variant_index(*clip->layer)
                    << ",\"position_1024\":" << clip->layer_position << '}';
            } else row << "null";
            if (const auto* aim = live_session->infantry_aim(unit.entity, tick)) {
                const auto view = land_population->live_ship_emitter_view(unit.ship);
                if (view && view->model_to_world && !live_session->snapshot_index().is_script_hidden(unit.entity)) {
                    // Report submitted world axes, independent of the requested yaw.
                    const auto world = [](sim::math::Fixed v) { return static_cast<double>(v.raw()) / sim::math::Fixed::scale; };
                    const auto& body = view->model_to_world->rows;
                    const auto& shown = live_session->visible_units();
                    const auto target = std::lower_bound(shown.begin(), shown.end(), aim->target,
                        [](const auto& entry, auto id) { return entry.entity < id; });
                    const bool tracked = target != shown.end() && target->entity == aim->target
                        && !live_session->snapshot_index().is_script_hidden(aim->target) && land_population->live_ship_drawn(target->ship);
                    row << ",\"infantry_aim\":{\"target\":" << (tracked ? aim->target : sim::invalid_entity_id)
                        << ",\"body\":[" << -world(body[0][1]) << ',' << -world(body[1][1]) << ']';
                    if (aim->bone) {
                        if (const auto bone = land_population->live_bone_frame(unit.entity, *aim->bone, {})) {
                            const auto& marker = bone->transform.rows;
                            row << ",\"rifle\":[" << world(marker[0][0]) << ',' << world(marker[1][0])
                                << "],\"muzzle\":[" << world(marker[0][3]) << ',' << world(marker[1][3]) << ']';
                        }
                    }
                    if (const auto bolt = launches.find(unit.entity); tracked && aim->fired && bolt != launches.end()
                        && bolt->second->target == aim->target) {
                        const auto& step = bolt->second->step;
                        row << ",\"bolt_step\":[" << world(step.x) << ',' << world(step.y) << ']';
                    }
                    row << '}';
                }
            }
            if (const auto view = land_population->live_ship_emitter_view(unit.ship); view && view->model_to_world) {
                const auto& axes = view->model_to_world->rows;
                row << ",\"wing_z\":" << static_cast<double>(axes[2][0].raw()) / sim::math::Fixed::scale;
            }
            row << ",\"ground_height\":";
            if (height) row << static_cast<double>(height->raw()) / static_cast<double>(sim::math::Fixed::scale);
            else row << "null";
            if (unit.owner == live_session->local_player()) {
                row << ",\"center_clearance_by_tick\":[";
                bool first = true;
                for (auto it = samples.rbegin(); it != samples.rend(); ++it) {
                    const auto* member = eawr::presentation::space::find_instance(**it, unit.entity);
                    if (!member || member->owner != unit.owner) continue;
                    const auto& pose = member->fixed_transform.rows;
                    const auto ground = field->height_at(pose[0][3], pose[1][3]);
                    if (!ground) continue;
                    if (!first) row << ',';
                    first = false;
                    row << '[' << (*it)->completed_tick() << ','
                        << (static_cast<double>(pose[2][3].raw()) - static_cast<double>(ground->raw()))
                            / sim::math::Fixed::scale << ']';
                }
                row << ']';
            }
            const auto* instance = live_session->snapshot_index().instance(unit.entity);
            if (instance && instance->object_turret) {
                const auto& turret = *instance->object_turret;
                row << ",\"turret\":{\"target\":" << visible_target(turret.target)
                    << ",\"ready\":" << (turret.ready ? "true" : "false")
                    << ",\"yaw\":" << static_cast<double>(turret.yaw.raw()) / sim::math::Fixed::scale << '}';
            }
            if (const auto shot = body_shots.find(unit.entity); shot != body_shots.end()) {
                row << ",\"body_shot\":{\"tick\":" << shot->second->tick
                    << ",\"target\":" << visible_target(shot->second->target);
                if (shot->second->presentation_muzzle) {
                    const auto& origin = shot->second->origin;
                    row << ",\"barrel\":" << *shot->second->presentation_muzzle
                        << ",\"launch_z\":" << static_cast<double>(origin.z.raw()) / sim::math::Fixed::scale;
                }
                // Compare actual land point launches, independent of flight time and impact effects.
                if ((shot->second->outcome & sim::tactical::fired_barrage_shot) != 0U) {
                    const auto write_point = [&](const sim::math::Vec3& v) {
                        const auto world = [](sim::math::Fixed n) { return static_cast<double>(n.raw()) / sim::math::Fixed::scale; };
                        row << '[' << world(v.x) << ',' << world(v.y) << ',' << world(v.z) << ']';
                    };
                    row << ",\"origin\":";
                    write_point(shot->second->origin);
                    row << ",\"aim\":";
                    write_point(shot->second->aim);
                }
                row << '}';
            }
            row << '}';
            land_pose_trace.push_back(row.str());
        }
    }
    // #7192: the simulation's pads and capture points (owner, capture progress and target) beside whether the view holds a
    // model slot for each, every 30 ticks, so a live run shows a capture reaching the view or a point the view never draws.
    if (!options.report_path.empty() && tick % 30 == 0 && land_pad_trace_tick != tick && land_pad_trace.size() < 16384
        && live_session->battle_frame().latest) {
        land_pad_trace_tick = tick;
        const auto& seen = live_session->snapshot_index().visible();
        for (const auto& instance : live_session->battle_frame().latest->instances()) {
            if (land_fog && !std::binary_search(seen.begin(), seen.end(), instance.entity_id)) continue;
            const auto* pad = live_session->pad_view(instance.entity_id);
            if (pad == nullptr || land_pad_trace.size() >= 16384) continue;
            std::ostringstream row;
            row << "{\"tick\":" << tick << ",\"entity\":" << instance.entity_id << ",\"type\":\""
                << live_session->unit_type_name(instance.type_id) << "\",\"owner\":" << instance.owner
                << ",\"target\":" << pad->state.target << ",\"progress\":"
                << static_cast<double>(pad->state.progress.raw()) / static_cast<double>(sim::math::Fixed::scale)
                << ",\"slot\":" << (live_session->has_model_slot(instance.entity_id) ? "true" : "false")
                << ",\"constructed\":" << (pad->state.constructed != sim::invalid_entity_id ? "true" : "false")
                << ",\"building\":" << (pad->state.under_construction != sim::invalid_entity_id ? "true" : "false");
            if (const auto* profile = live_session->capture_profile(instance.type_id))
                row << ",\"captures\":" << (profile->captures ? "true" : "false") << ",\"radius\":"
                    << static_cast<double>(profile->radius.raw()) / static_cast<double>(sim::math::Fixed::scale)
                    << ",\"seconds\":" << static_cast<double>(profile->transition_seconds.raw()) / static_cast<double>(sim::math::Fixed::scale)
                    << ",\"affiliation\":" << profile->affiliation.size();
            row << ",\"tint\":";
            if (const auto* tint = live_session->pad_tint(instance.entity_id))
                row << '[' << (*tint)[0] << ',' << (*tint)[1] << ',' << (*tint)[2] << ']';
            else row << "null";
            row << ",\"crest\":\"" << live_session->pad_crest(instance.entity_id) << '"';
            if (const auto slot = live_session->model_slot(instance.entity_id))
                row << ",\"crest_pose\":\"" << land_population->capture_point_state(*slot) << '"';
            row << ",\"position\":[" << static_cast<double>(instance.fixed_transform.rows[0][3].raw()) / sim::math::Fixed::scale
                << ',' << static_cast<double>(instance.fixed_transform.rows[1][3].raw()) / sim::math::Fixed::scale << "]}";
            land_pad_trace.push_back(row.str());
        }
    }
    if (land_overlay && land_overlay->shown()) {
        const auto data = live_session->land_overlay();
        if (data) land_overlay->frame(data.get(), *live_session->land_terrain(), *live_session);
    }
    sync_debug_draw();
    LandBattleCamera view(camera, map_camera.get());
    battle->frame(*live_session, *land_population, view, story_controls_locked);
    if (gpu_memory_trace.wants_picture()) note_battle_picture();
    gpu_memory_trace.at_tick(live_session->presented_tick());
    if (!story_controls_locked) static_cast<void>(battle->update_tether(*live_session, view)); // TT-7 (#9832)
    // #7190: the drag of a pool entry asks the simulation about the point under the cursor (the cursor shows its verdict).
    // Read-only; the drop itself is a Reinforce command.
    const auto placing = battle->placing();
    live_session->placement_preview(placing, battle->placement_point());
    if (land_deploy_zones) {
        // LDZ-01: the ground is marked while the reinforcement pane is open, dragging or not, and while the local player retreats.
        const bool marked = (hud && hud->production() && hud->production()->pane_open()) || live_session->local_player_retreating();
        // The list is built when the marking starts and again once a second of game time (an allied point can change hands),
        // not every frame.
        const auto now = static_cast<std::uint64_t>(std::max(0.0, live_session->presented_tick()));
        if (!marked) {
            land_deploy_cache.clear();
        } else if (!land_deploy_marked || now >= land_deploy_cache_tick + sim::tactical::logical_frames_per_second) {
            land_deploy_cache_tick = now;
            land_deploy_cache.clear();
            for (const auto& ring : live_session->land_deploy_rings()) land_deploy_cache.push_back({ring.x, ring.y, ring.radius, ring.type});
        }
        land_deploy_marked = marked;
        land_deploy_zones->frame(land_deploy_cache, *live_session->land_terrain());
        if (!land_deploy_cache.empty()) {
            ++land_deploy_zone_frames;
            land_deploy_zone_rings = std::max(land_deploy_zone_rings, land_deploy_cache.size());
        }
    }
    land_preview_type = placing;
    battle->cursor_frame(*live_session, view, delta, !options.capture_path.empty());
    live_session->retire_clones(*land_population, *renderer);
    if (hud) {
        sync_battle_hud();
        sync_cards();
        sync_production();
        sync_minimap();
    }
    const auto capture = [&](std::filesystem::path path) {
        auto result = renderer->capture(camera);
        if (!result) { failure = core::format_diagnostic(result.error()); return false; }
        std::error_code code;
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), code);
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(result.value().png_bytes.data()),
            static_cast<std::streamsize>(result.value().png_bytes.size()));
        if (!output) failure = "cannot write land live capture";
        return bool(output);
    };
    if (state.capture_suffix && !options.capture_path.empty()) {
        auto path = options.capture_path;
        path.replace_filename(path.stem().string() + *state.capture_suffix + path.extension().string());
        if (!capture(path)) { live_session->finish(); completed = true; status = "failed"; (void)write_report(); return 2; }
    }
    if (!state.quit && (options.interactive || state.hold || frame < options.warmup_frames + options.timed_frames))
        return std::nullopt;
    live_session->finish();
    if (!options.capture_path.empty() && !capture(options.capture_path)) {
        completed = true; status = "failed"; (void)write_report(); return 2;
    }
    completed = true;
    if (state.error) failure = *state.error;
    if (failure.empty() && !live_session->finished_successfully()) failure = "land live session or headless verification failed";
    status = failure.empty() ? "land_live_passed" : "failed";
    if (!write_report()) return 2;
    return failure.empty() ? 0 : 2;
}

} // namespace eawr::presentation::godot_backend
