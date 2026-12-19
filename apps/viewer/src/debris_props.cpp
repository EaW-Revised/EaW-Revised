#include "eawr/core/json_text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "particle_detail_threshold.hpp"
#include "debris_props.hpp"
#include "particle_texture_load.hpp"
#include "eawr/presentation/particles/lane_guard.hpp"
#include "presentation_constants.hpp"

#include "eawr/scene/scene.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/presentation/space/tsw.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cmath>
#include <chrono>
#include <set>
#include <limits>
#include <random>

namespace eawr::presentation::godot_backend {
namespace {

namespace tactical = sim::tactical;

// A detached effect that never reports finished is released after this many further samples.
constexpr std::uint32_t drain_limit_frames = 300;
// The report keeps this many spawn and expiry rows.
constexpr std::size_t row_limit = 1024;
// Breakoff props are live ships of their own, never session units: their IDs sit far above
// the session's and apart from the death clones' (max - unit).
constexpr sim::EntityId first_prop_entity = std::numeric_limits<sim::EntityId>::max() / 2U;
// The breakoff props count down from first_prop_entity (one per ready hardpoint), the TSW replacement props from
// first_prop_entity - tsw_replacement_gap. A battle has far fewer than the gap in either set, so the two id ranges
// cannot meet (checked at prepare time, prepare_tsw).
constexpr sim::EntityId tsw_replacement_gap = 0x100000U;

[[nodiscard]] std::string trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return std::string(text);
}

[[nodiscard]] std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(character == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

[[nodiscard]] std::string json(const std::string_view text) {
    return eawr::core::json_quote_space_controls(text);
}

[[nodiscard]] std::string tag(const data::EffectiveObject& object, const std::string_view name) {
    const data::EffectiveValue* value = object.value(name);
    return value == nullptr ? std::string{} : trim(value->value.raw_text);
}

[[nodiscard]] double to_double(const sim::math::Fixed value) {
    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
}

[[nodiscard]] std::string number(const double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", value);
    return text;
}

[[nodiscard]] bool visible_land_point(const space::DebrisPose& pose, const sim::EntityId unit,
    const tactical::PlayerId owner, const DebrisProps::Visible& visible) {
    const auto x = scene::fixed_from_binary32(static_cast<float>(pose.position[0]));
    const auto y = scene::fixed_from_binary32(static_cast<float>(pose.position[1]));
    const auto z = scene::fixed_from_binary32(static_cast<float>(pose.position[2]));
    return x && y && z && visible(unit, owner, {x.value(), y.value(), z.value()});
}

} // namespace

DebrisProps::DebrisProps(godot::Node3D& host, const vfs::Vfs& filesystem, const data::Catalog& catalog)
    : host_(&host), filesystem_(&filesystem), catalog_(&catalog),
      backend_(std::make_unique<GodotParticleBackend>(
          host, [this](const std::string_view name) { return resolve_texture(name); })),
      registry_(std::make_unique<particles::EffectRegistry>(*backend_)) {
    backend_->set_churn_owner(render_churn::Owner::debris_particle);
    backend_->set_merge_additive(GodotParticleBackend::merge_additive_default());
    backend_->set_instanced(GodotParticleBackend::instanced_default());
    // #638: nothing here reads the streams' hashes, so the frames do not compute them.
    registry_->set_stream_hashes(false);
}

DebrisProps::~DebrisProps() { release(); }

const assets::Texture* DebrisProps::resolve_texture(const std::string_view authored) {
    const std::size_t slash = authored.find_last_of("/\\");
    const std::string name = lower(slash == std::string_view::npos ? authored : authored.substr(slash + 1));
    auto found = textures_.find(name);
    if (found == textures_.end()) {
        std::optional<assets::Texture> decoded;
        std::string stem = name;
        for (const std::string_view suffix : {std::string_view(".tga"), std::string_view(".dds")}) {
            if (stem.ends_with(suffix)) stem.resize(stem.size() - suffix.size());
        }
        for (const std::string& candidate : {"data/art/textures/" + name, "data/art/textures/" + stem + ".tga",
                                             "data/art/textures/" + stem + ".dds"}) {
            if (!filesystem_->stat(candidate)) continue;
            if (auto loaded = load_particle_texture(*filesystem_, candidate)) {
                decoded = std::move(loaded.value());
                break;
            }
        }
        found = textures_.emplace(name, std::move(decoded)).first;
    }
    return found->second ? &*found->second : nullptr;
}

const DebrisProps::ParticleType* DebrisProps::particle_type(const std::string& name) {
    if (name.empty()) return nullptr;
    auto found = particle_types_.find(name);
    if (found != particle_types_.end()) return &found->second;
    ParticleType type;
    auto object = catalog_->resolve(name, data::Category::game_object);
    if (!object) {
        type.cause = "not in the XML catalog";
    } else {
        // Land props can reference the same particle objects as space.
        std::string model = land_ ? tag(object.value(), "Land_Model_Name") : std::string{};
        if (model.empty()) model = tag(object.value(), "Space_Model_Name");
        const auto lifetime = space::debris_seconds(tag(object.value(), "Particle_Lifetime_Frames"));
        type.minimum_detail = particle_detail_threshold(object.value());
        type.lifetime_frames = lifetime && *lifetime > 0 ? static_cast<std::uint32_t>(*lifetime) : 0U;
        if (model.empty()) {
            type.cause = "no Space_Model_Name";
        } else {
            const std::string path = "data/art/models/" + lower(model);
            auto bytes = filesystem_->open(path);
            if (!bytes) {
                type.cause = core::format_diagnostic(bytes.error());
            } else if (auto system = particles::load_alo(bytes.value(), path); !system) {
                type.cause = core::format_diagnostic(system.error());
            } else if (system.value().emitters.empty()) {
                type.cause = "particle system declares no emitters";
            } else {
                type.system = std::make_shared<const particles::SystemDefinition>(std::move(system).value());
            }
        }
    }
    return &particle_types_.emplace(name, std::move(type)).first->second;
}

std::vector<DebrisProps::Staged> DebrisProps::stage(const units::UnitType& unit_type, const tactical::CombatTable& combat,
                                                   const SpacePopulation::Options::PlacedShip& owner) {
    std::vector<Staged> staged;
    const tactical::CombatProfile* profile = land_ ? nullptr : combat.find(battle::type_id(unit_type.id));
    for (std::uint32_t hardpoint = 0; hardpoint < unit_type.hardpoints.size(); ++hardpoint) {
        const auto& part = unit_type.hardpoints[hardpoint];
        const std::string& id = part.id;
        if (land_ && (!part.destroyable || !part.health || part.health->raw() <= 0)) continue;
        auto object = catalog_->resolve(id, data::Category::hardpoint);
        const std::string prop_type = object ? tag(object.value(), "Death_Breakoff_Prop") : std::string{};
        if (prop_type.empty()) continue;
        std::string status = "ready";
        Prop prop{.unit = owner.live_entity, .hardpoint = hardpoint, .ship = 0, .type = prop_type, .fire = {}, .explosion = {}};
        auto prop_object = catalog_->resolve(prop_type, data::Category::game_object);
        std::optional<std::array<double, 3>> mount;
        if (land_) {
            mount = space::land_debris_mount(part.destroyable, part.model_to_attach, part.attachment.position,
                unit_type.scale_factor.value_or(sim::math::Fixed::from_raw(sim::math::Fixed::scale)));
        } else if (profile != nullptr) {
            for (const tactical::TargetHardpoint& entry : profile->hardpoints) {
                if (entry.hardpoint == hardpoint)
                    mount = std::array{to_double(entry.position.x), to_double(entry.position.y), to_double(entry.position.z)};
            }
        }
        if (!prop_object) {
            status = "prop type not in the catalog";
        } else if (const auto* error = space::debris_prop_error(land_,
                [&](const std::string_view name) { return tag(prop_object.value(), name); })) {
            status = error;
        } else if (!mount) {
            // FoC falls back to Fire_Bone_A without an attachment bone; the M2 roster's
            // breakoff hardpoints all have one (fidelity list).
            status = "hardpoint has no attachment point";
        } else {
            const data::EffectiveObject& value = prop_object.value();
            const auto vector = [&](const std::string_view name) {
                const std::string text = tag(value, name);
                return text.empty() ? std::array<double, 3>{} : space::debris_vector(text).value_or(std::array<double, 3>{});
            };
            prop.motion.movement = vector("Debris_Movement_Vector");
            prop.motion.rotation = vector("Debris_Facing_Rotate_Vector");
            prop.motion.min_lifetime_seconds = space::debris_seconds(tag(value, "Debris_Min_Lifetime_Seconds")).value_or(0);
            prop.motion.max_lifetime_seconds = space::debris_seconds(tag(value, "Debris_Max_Lifetime_Seconds")).value_or(0);
            prop.attachment = *mount;
            prop.fire = tag(value, "Debris_Attached_Particle");
            // Death_Explosions may list alternatives; the first is shown, as for units.
            const std::string explosions = tag(value, "Death_Explosions");
            prop.explosion = trim(std::string_view(explosions).substr(0, explosions.find(',')));
        }
        // A land roster includes unseen opponents and slot placeholders. Report observed losses only.
        if (!land_) prepared_rows_.push_back("{\"unit\": " + std::to_string(owner.live_entity) + ", \"hardpoint\": " + std::to_string(hardpoint)
            + ", \"hardpoint_type\": " + json(id) + ", \"prop\": " + json(prop_type) + ", \"fire\": " + json(prop.fire)
            + ", \"explosion\": " + json(prop.explosion) + ", \"status\": " + json(status) + "}");
        if (status != "ready") continue;
        SpacePopulation::Options::PlacedShip ship;
        ship.object_id = prop_type;
        ship.position = owner.position;
        ship.yaw_degrees = owner.yaw_degrees;
        ship.breakoff = true;
        staged.push_back({std::move(prop), std::move(ship)});
    }
    return staged;
}

void DebrisProps::prepare(const units::UnitTables& tables, const tactical::CombatTable& combat,
                          std::vector<SpacePopulation::Options::PlacedShip>& placed_ships, const std::size_t units,
                          const tactical::TswSetup* tsw) {
    land_ = tables.domain == tactical::BattleDomain::land;
    std::map<std::string, const units::UnitType*> types;
    for (const units::UnitType& type : tables.units) types.emplace(lower(type.id), &type);
    const std::size_t count = std::min(units, placed_ships.size());
    const std::size_t composed = placed_ships.size();
    std::set<std::string> slot_types;
    for (std::size_t index = 0; index < composed; ++index) {
        // #10721: after the start's units, the first model slot of each type a later unit can take.
        const bool slot = index >= count;
        if (land_ && (slot || placed_ships[index].placement_preview || placed_ships[index].death_clone)) continue;
        if (slot && (!placed_ships[index].launch_slot || placed_ships[index].death_clone)) continue;
        const SpacePopulation::Options::PlacedShip owner = placed_ships[index];
        const auto type = types.find(lower(owner.object_id));
        if (owner.live_entity == 0 || type == types.end() || (slot && !slot_types.insert(type->first).second)) continue;
        for (Staged& staged : stage(*type->second, combat, owner)) {
            staged.prop.host_ship = index;
            staged.prop.ship = placed_ships.size();
            staged.ship.live_entity = first_prop_entity - props_.size();
            prop_ships_.try_emplace(staged.prop.type, placed_ships.size());
            if (slot) {
                auto& sets = slots_[index];
                if (sets.empty()) sets.emplace_back();
                sets.front().props.push_back(props_.size());
            } else prop_of_.emplace(std::pair{staged.prop.unit, staged.prop.hardpoint}, props_.size());
            placed_ships.push_back(std::move(staged.ship));
            props_.push_back(std::move(staged.prop));
        }
    }
    if (tsw != nullptr) prepare_tsw(*tsw, placed_ships);
    // Populate from the battle's authored references, before any presentation clock starts.
    const auto warm_start=std::chrono::steady_clock::now();
    std::set<std::string> particles_to_warm;
    for (const TswTarget& target : tsw_targets_) particles_to_warm.insert(target.explosions.begin(), target.explosions.end());
    for(const auto& prop:props_){
        if(!prop.fire.empty())particles_to_warm.insert(prop.fire);
        if(!prop.explosion.empty())particles_to_warm.insert(prop.explosion);
    }
    for(const auto& name:particles_to_warm){
        const auto* type=particle_type(name);
        if(!type||!type->system)continue;
        for(const auto& plan:particles::plan_system(*type->system)){
            if(plan.drawable)static_cast<void>(backend_->prewarm_emitter(plan));
        }
    }
    warm_emitters_=backend_->prewarmed_emitters();
    warm_texture_bytes_=backend_->prewarmed_texture_bytes();
    prewarm_ms_+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-warm_start).count();
}

void DebrisProps::bind(const sim::EntityId unit, const std::size_t ship, const units::UnitTables& tables,
                       const tactical::CombatTable& combat, std::vector<SpacePopulation::Options::PlacedShip>& placed_ships,
                       BattleScene& population, GodotRenderer& renderer, const vfs::Vfs& filesystem,
                       const std::span<const platform::LiveTickEvents> reached) {
    if (released_ || ship >= placed_ships.size()) return;
    auto& sets = slots_[ship];
    const auto available = std::find_if(sets.begin(), sets.end(), [&](const Slot& candidate) {
        return !land_ || candidate.unit == unit || flights_.reusable(candidate.unit, candidate.props, reached);
    });
    const bool fresh = available == sets.end();
    Slot& slot = fresh ? sets.emplace_back() : *available;
    if (fresh) {
        const SpacePopulation::Options::PlacedShip owner = placed_ships[ship];
        const std::string name = lower(owner.object_id);
        const auto type = std::find_if(tables.units.begin(), tables.units.end(),
            [&](const units::UnitType& row) { return lower(row.id) == name; });
        if (type != tables.units.end()) {
            for (Staged& staged : stage(*type, combat, owner)) {
                if (land_ && !population.live_attachment_bound(ship, staged.prop.hardpoint)) continue;
                const std::size_t at = placed_ships.size();
                staged.prop.ship = at;
                staged.prop.host_ship = ship;
                staged.ship.live_entity = first_prop_entity - (land_ ? at : props_.size());
                if (const auto recipe = prop_ships_.find(staged.prop.type); recipe != prop_ships_.end()) {
                    // Shares the standing prop's assets: nothing is read or decoded in this frame.
                    if (population.append_model_proxies(renderer, recipe->second, std::span(&staged.ship, 1)).outcome
                        != GodotRenderer::ProxyOutcome::reserved) continue;
                    placed_ships.push_back(std::move(staged.ship));
                } else {
                    placed_ships.push_back(std::move(staged.ship));
                    if (!population.append_live_ships(renderer, filesystem, std::span(placed_ships).subspan(at))
                        || !population.live_ship_drawn(at)) continue;
                    prop_ships_.emplace(staged.prop.type, at);
                }
                slot.props.push_back(props_.size());
                props_.push_back(std::move(staged.prop));
            }
        }
    }
    if (slot.unit == unit) return;
    for (const std::size_t index : slot.props) {
        Prop& prop = props_[index];
        prop_of_.erase({slot.unit, prop.hardpoint});
        prop.unit = unit;
        prop_of_[{unit, prop.hardpoint}] = index;
    }
    slot.unit = unit;
}

void DebrisProps::prepare_tsw(const tactical::TswSetup& setup, std::vector<SpacePopulation::Options::PlacedShip>& placed_ships) {
    // TSW-15: the target props the super weapon can destroy. A target's type is found by its CRC among the catalog's
    // objects (the setup keeps the CRC); one that does not resolve still has its record hidden at the destruction.
    std::map<tactical::TypeId, std::string> names;
    for (const data::Definition& definition : catalog_->definitions()) {
        if (definition.category == data::Category::game_object) names.emplace(battle::type_id(definition.id), definition.id);
    }
    const auto binary32 = [](const sim::math::Fixed value) {
        return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
    };
    std::uint32_t first_record = battle::replacement_prop_record_base;
    // The breakoff prop ids (first_prop_entity - 0..props_.size()-1) end far above this start, so the replacement ids
    // below cannot collide with them; the first loop's prop count is the only thing that could close the gap.
    assert(props_.size() < tsw_replacement_gap);
    sim::EntityId next_entity = first_prop_entity - tsw_replacement_gap;
    for (const tactical::TswTargetSetup& source : setup.targets) {
        TswTarget target;
        target.record = source.record;
        target.position = {to_double(source.position.x), to_double(source.position.y), to_double(source.position.z)};
        target.yaw_degrees = to_double(source.yaw_degrees);
        target.fixed_position = source.position;
        target.fixed_yaw = source.yaw_degrees;
        std::string type_name;
        std::vector<std::string> replacements;
        if (const auto found = names.find(source.type); found != names.end()) {
            type_name = found->second;
            if (auto object = catalog_->resolve(type_name, data::Category::game_object)) {
                target.explosions = space::tsw_split_names(tag(object.value(), "Death_Explosions"));
                replacements = space::tsw_split_names(tag(object.value(), "Death_By_TSW_Replacements"));
            }
        }
        // WGT-57/101: the same function the destroyed-planet battle start stands its props with.
        battle::MapPlacement placement;
        placement.record = source.record;
        const auto props = battle::replace_target_prop(placement, replacements, source.position,
            battle::Vec3{sim::math::Fixed{}, sim::math::Fixed{}, source.yaw_degrees}, first_record);
        first_record += static_cast<std::uint32_t>(props.size());
        for (const battle::ReplacementProp& prop : props) {
            SpacePopulation::Options::PlacedShip ship;
            ship.object_id = prop.type;
            ship.position = assets::SourceVec3{binary32(prop.position.x), binary32(prop.position.y), binary32(prop.position.z)};
            ship.yaw_degrees = binary32(prop.orientation_degrees.z);
            ship.live_entity = next_entity--;
            ship.breakoff = true;
            target.ships.push_back(placed_ships.size());
            placed_ships.push_back(std::move(ship));
        }
        tsw_prepared_rows_.push_back("{\"record\": " + std::to_string(source.record) + ", \"type\": " + json(type_name)
            + ", \"explosions\": " + std::to_string(target.explosions.size()) + ", \"replacements\": "
            + std::to_string(target.ships.size()) + "}");
        tsw_targets_.push_back(std::move(target));
    }
}

std::optional<space::TswClipWindow> DebrisProps::tsw_clip(const sim::EntityId unit) const {
    const auto found = tsw_clips_.find(unit);
    if (found == tsw_clips_.end()) return std::nullopt;
    return found->second;
}

bool DebrisProps::tsw_event(const std::uint64_t tick, const tactical::Event& event) {
    const auto row = [&](const char* what, const std::uint64_t target) {
        if (tsw_event_rows_.size() < row_limit) {
            tsw_event_rows_.push_back("{\"tick\": " + std::to_string(tick) + ", \"event\": \"" + what + "\", \"unit\": "
                + std::to_string(event.unit) + ", \"target\": " + std::to_string(target) + "}");
        }
    };
    switch (event.kind) {
    case tactical::EventKind::tsw_attack_started:
        // S6: the attack clip runs from here until the target goes (S8 ends it).
        tsw_clips_[event.unit] = space::TswClipWindow{tick, std::nullopt};
        row("attack_started", event.sequence);
        return true;
    case tactical::EventKind::tsw_target_destroyed: {
        if (const auto clip = tsw_clips_.find(event.unit); clip != tsw_clips_.end() && !clip->second.end_tick) {
            clip->second.end_tick = tick;
        }
        row("target_destroyed", event.sequence);
        if (event.sequence == 0 || event.sequence > tsw_targets_.size()) return true;
        TswTarget& target = tsw_targets_[event.sequence - 1U];
        if (target.destroyed) return true;
        target.destroyed = true;
        if (std::find(tsw_hidden_.begin(), tsw_hidden_.end(), target.record) == tsw_hidden_.end()) {
            tsw_hidden_.push_back(target.record);
        }
        // One of the prop's death explosions, picked by the viewer's own random stream (never the simulation's): a
        // generator local to the presentation, seeded by the target and the tick so a replayed view repeats itself.
        std::mt19937 stream(0x5EED0000U ^ static_cast<std::uint32_t>(event.sequence * 2654435761U) ^ static_cast<std::uint32_t>(tick));
        if (const auto pick = space::tsw_pick_explosion(target.explosions.size(), static_cast<std::uint32_t>(stream()))) {
            space::DebrisPose pose;
            pose.position = target.position;
            pose.facing_degrees = {0.0, 0.0, target.yaw_degrees};
            pending_.push_back({target.explosions[*pick], static_cast<double>(tick) - 1.0, pose});
        }
        return true;
    }
    case tactical::EventKind::tsw_debris_created:
        row("debris_created", event.sequence);
        if (event.sequence != 0 && event.sequence <= tsw_targets_.size()) tsw_targets_[event.sequence - 1U].debris = true;
        return true;
    default: return false;
    }
}

space::DebrisPose DebrisProps::pose_at(const space::DebrisFlight& flight, const double presented_tick) const {
    const double frames = std::max(0.0, presented_tick - (static_cast<double>(flight.tick) - 1.0));
    return space::debris_pose(flight.spawn, props_[flight.prop].motion, frames);
}

void DebrisProps::stop_fire(const std::uint64_t serial) {
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (effect->follows != serial) {
            ++effect;
            continue;
        }
        static_cast<void>(registry_->release(effect->handle));
        effect = effects_.erase(effect);
    }
}

void DebrisProps::retire(const space::DebrisFlights::Ended& ended, const Visible& visible) {
    // BP-34: the lifetime has run out. FoC destroys the attached fire and kills the prop, which
    // shows its Death_Explosions and is removed (Remove_Upon_Death).
    const Prop& prop = props_[ended.flight.prop];
    stop_fire(ended.serial);
    const auto pose = pose_at(ended.flight, ended.death_tick);
    if (land_ && !visible_land_point(pose, prop.unit, prop.owner, visible)) return;
    pending_.push_back({prop.explosion, ended.death_tick, pose});
    if (expired_rows_.size() < row_limit) {
        expired_rows_.push_back("{\"unit\": " + std::to_string(prop.unit) + ", \"hardpoint\": "
            + std::to_string(prop.hardpoint) + ", \"tick\": " + std::to_string(ended.flight.tick) + ", \"death_tick\": "
            + number(ended.death_tick + 1.0) + "}");
    }
}

void DebrisProps::pose(const std::span<const platform::LiveTickEvents> reached, const SnapshotAt& snapshot_at,
                       const tactical::PlayerId viewer, const double presented_tick,
                       std::vector<SpacePopulation::LivePose>& live, const bool reveal, const BattleScene& population,
                       const Visible& visible) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    if (released_) return;
    // #401 review 2: the effect clock starts at the first frame, or at the birth of the oldest
    // tick that frame reaches, so an effect born before the first frame keeps its age.
    if (!clock_start_) {
        clock_start_ = space::debris_clock_start(
            presented_tick, reached.empty() ? std::nullopt : std::optional<std::uint64_t>(reached.front().tick));
    }
    std::vector<space::DebrisFlights::Ended> ended;
    // Throws the prop of `found` at `tick`, from where the local player saw its ship in
    // `snapshot`. Once that snapshot has left the history, what the player saw is unknown and no
    // prop is thrown; a later frame's visibility never stands in for it (#401 review 1).
    const auto throw_prop = [&](const auto found, const std::uint64_t tick,
                                const std::shared_ptr<const tactical::TacticalSnapshot>& snapshot,
                                const bool self_destruct) {
        Prop& prop = props_[found->second];
        if (!snapshot) {
            ++unknown_;
            return;
        }
        if (land_ && (!population.live_attachment_bound(prop.host_ship, prop.hardpoint)
            || !population.live_ship_drawn(prop.ship) || population.live_hull_entities(prop.ship).empty())) return;
        const auto ship = space::debris_ship_at(snapshot.get(), prop.unit, viewer, reveal,
            land_ ? std::optional{prop.hardpoint} : std::nullopt);
        if (!ship) {
            ++not_seen_;
            return;
        }
        space::DebrisFlight flight;
        flight.prop = found->second;
        flight.tick = tick;
        flight.spawn = space::debris_spawn(ship->position, ship->yaw_degrees, ship->roll_degrees, prop.attachment, ship->pitch_degrees);
        if (land_ && !visible_land_point(flight.spawn, prop.unit, ship->owner, visible)) return;
        flight.lifetime = space::debris_lifetime_frames(prop.motion, prop.unit, prop.hardpoint, tick,
                                                        tactical::logical_frames_per_second);
        // The flights that ran out before this event's birth end first, in tick order, so a
        // stall that reaches a destroy, repair and destroy again throws both (#401 review 3).
        const auto serial = flights_.launch(flight, ended);
        for (const space::DebrisFlights::Ended& gone : ended) retire(gone, visible);
        ended.clear();
        if (!serial) {
            // A repaired hardpoint destroyed again while its first prop still flies.
            ++busy_;
            return;
        }
        prop.owner = ship->owner;
        max_live_ = std::max<std::uint64_t>(max_live_, flights_.flights().size());
        if (spawn_rows_.size() < row_limit) {
            spawn_rows_.push_back("{\"unit\": " + std::to_string(prop.unit) + ", \"hardpoint\": "
                + std::to_string(prop.hardpoint) + ", \"prop\": " + json(prop.type) + ", \"tick\": "
                + std::to_string(tick) + ", \"self_destruct\": " + (self_destruct ? "true" : "false")
                + ", \"lifetime_frames\": "
                + (flight.lifetime ? std::to_string(*flight.lifetime) : std::string("null")) + ", \"position\": ["
                + number(flight.spawn.position[0]) + ", " + number(flight.spawn.position[1]) + ", "
                + number(flight.spawn.position[2]) + "]}");
        }
    };
    for (const platform::LiveTickEvents& record : reached) {
        for (const tactical::Event& event : record.events) {
            if (tsw_event(record.tick, event)) continue;
            if (event.kind == tactical::EventKind::hardpoint_destroyed) {
                const auto found = prop_of_.find({event.unit, event.hardpoint});
                if (found != prop_of_.end()) {
                    const bool killed = std::any_of(record.events.begin(), record.events.end(),
                        [&](const tactical::Event& candidate) {
                            return candidate.kind == tactical::EventKind::unit_destroyed
                                && candidate.unit == event.unit;
                        });
                    // BP-37: a hit immediately before the hull kill still throws its prop.
                    // The kill snapshot omits the ship, so use the same last pose and visibility
                    // as the self-destruct, without throwing this hardpoint a second time.
                    const auto snapshot = killed && record.tick > 0
                        ? snapshot_at(record.tick - 1) : snapshot_at(record.tick);
                    throw_prop(found, record.tick, snapshot, false);
                }
                continue;
            }
            if (event.kind != tactical::EventKind::unit_destroyed) continue;
            // WCC-71 (BP-37): the hardpoints still standing at the kill are destroyed and throw
            // their props too. The kill tick's snapshot no longer lists the unit, so its ship and
            // its hardpoints are the tick before's.
            const auto lower = prop_of_.lower_bound({event.unit, 0U});
            if (lower == prop_of_.end() || lower->first.first != event.unit) continue;
            const auto before = record.tick > 0 ? snapshot_at(record.tick - 1) : nullptr;
            if (!before) {
                ++unknown_;
                continue;
            }
            for (const space::SelfDestructHardpoint& hardpoint :
                 space::self_destruct_hardpoints(before.get(), event.unit, record.events)) {
                if (!hardpoint.standing) continue;
                const auto found = prop_of_.find({event.unit, hardpoint.hardpoint});
                if (found != prop_of_.end()) throw_prop(found, record.tick, before, true);
            }
        }
    }
    // TSW-15: the replacement props stand from the sim's debris event on, for the rest of the battle.
    for (const TswTarget& target : tsw_targets_) {
        if (!target.debris) continue;
        for (const std::size_t ship : target.ships) {
            SpacePopulation::LivePose placed;
            placed.ship = ship;
            placed.position = target.fixed_position;
            placed.yaw_degrees = target.fixed_yaw;
            live.push_back(std::move(placed));
        }
    }
    flights_.expire(presented_tick, ended);
    for (const space::DebrisFlights::Ended& gone : ended) retire(gone, visible);
    std::vector<std::uint64_t> lost;
    for (const auto& entry : flights_.flights()) {
        const space::DebrisFlight& flight = entry.second;
        const Prop& prop = props_[flight.prop];
        const space::DebrisPose now = pose_at(flight, presented_tick);
        SpacePopulation::LivePose placed;
        placed.ship = prop.ship;
        std::array<sim::math::Fixed, 6> values{};
        const std::array<double, 6> source{now.position[0], now.position[1], now.position[2], now.facing_degrees[2],
                                           now.facing_degrees[1], now.facing_degrees[0]};
        bool finite = true;
        for (std::size_t index = 0; index < values.size(); ++index) {
            auto fixed = scene::fixed_from_binary32(static_cast<float>(source[index]));
            finite = finite && static_cast<bool>(fixed);
            if (fixed) values[index] = fixed.value();
        }
        if (land_ && (!finite || !visible(prop.unit, prop.owner, {values[0], values[1], values[2]}))) {
            lost.push_back(entry.first);
        } else if (finite) {
            placed.position = {values[0], values[1], values[2]};
            placed.yaw_degrees = values[3];
            placed.pitch_degrees = values[4];
            placed.roll_degrees = values[5];
            live.push_back(std::move(placed));
        }
    }
    for (const auto serial : lost) {
        stop_fire(serial);
        flights_.discard(serial);
    }
}

particles::EmitterFrame DebrisProps::frame_of(const space::DebrisPose& pose) {
    // The fire rides on the prop's root bone: the prop's own R-ROT-01 transform (BP-33).
    particles::EmitterFrame frame;
    frame.origin = {static_cast<float>(pose.position[0]), static_cast<float>(pose.position[1]),
                    static_cast<float>(pose.position[2])};
    const auto fixed = [](const double value) {
        return sim::math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * sim::math::Fixed::scale)));
    };
    const sim::math::Fixed zero = sim::math::Fixed::from_raw(0);
    const auto transform = scene::placement_transform(zero, zero, zero, fixed(pose.facing_degrees[2]),
        fixed(pose.facing_degrees[1]), fixed(pose.facing_degrees[0]), sim::math::Fixed::from_raw(sim::math::Fixed::scale));
    if (transform) {
        const auto& rows = transform.value().rows;
        const auto column = [&rows](const std::size_t index) {
            return particles::Vec3{static_cast<float>(to_double(rows[0][index])), static_cast<float>(to_double(rows[1][index])),
                                   static_cast<float>(to_double(rows[2][index]))};
        };
        frame.basis = {column(0), column(1), column(2)};
    }
    return frame;
}

bool DebrisProps::start(const std::string& particle, const space::DebrisPose& pose, const std::uint64_t born,
                        const std::uint64_t due, const std::optional<std::uint64_t> follows, const std::string& reason) {
    if (particle.empty()) return true;
    const std::string key = reason + ":" + particle;
    const ParticleType* type = particle_type(particle);
    if (type != nullptr && !(registry_->detail().global > type->minimum_detail)) {
        ++detail_suppressed_[key];
        return true;
    }
    if (type == nullptr || !type->system) {
        ++start_failed_[key];
        return true;
    }
    // #401 review 2: a frame that reaches the effect's birth only after its lifetime has run out
    // (a presentation stall) does not show it at all.
    if (space::debris_effect_ended(born, type->lifetime_frames, due)) {
        ++skipped_[key];
        return true;
    }
    auto handle = registry_->spawn_authored(type->system, seed_++);
    if (!handle || !registry_->set_frame(handle.handle, frame_of(pose))) {
        if (handle) static_cast<void>(registry_->release(handle.handle));
        ++start_failed_[key];
        return true;
    }
    ++started_[key];
    Effect effect{handle.handle, particle, born, 0U, type->lifetime_frames, false, follows};
    // Born before the clock's present: it catches up.
    bool gone = false;
    for (std::uint64_t sample = born; sample < samples_ && !gone;) {
        auto count = particles::EffectRegistry::catchup_folding_default() && samples_ - sample > 2 ? samples_ - sample : 1U;
        count = std::min<std::uint64_t>(count, std::numeric_limits<std::uint32_t>::max() - effect.age);
        if (!effect.detached) count = std::min<std::uint64_t>(count,
            effect.lifetime > effect.age ? effect.lifetime - effect.age : 1U);
        if (count == 0) break;
        if (!step(effect, sample, gone, static_cast<std::uint32_t>(count))) return false;
        sample += count;
    }
    if (!gone) effects_.push_back(std::move(effect));
    return true;
}

bool DebrisProps::follow(const Effect& effect, const std::uint64_t sample) {
    if (!effect.follows) return true;
    const auto flight = flights_.flights().find(*effect.follows);
    if (flight == flights_.flights().end()) return true;
    const double tick = *clock_start_ + static_cast<double>(sample);
    if (!registry_->set_frame(effect.handle, frame_of(pose_at(flight->second, tick)))) {
        failure_ = "breakoff fire " + effect.particle + ": its frame was refused";
        return false;
    }
    return true;
}

bool DebrisProps::step(Effect& effect, const std::uint64_t sample, bool& gone, const std::uint32_t elapsed) {
    gone = false;
    if (!follow(effect, sample + elapsed - 1U)) return false;
    auto advanced = registry_->advance(effect.handle, static_cast<float>(elapsed) * presentation_constants::logical_frame_seconds, camera_frame_);
    if (!advanced) {
        failure_ = "breakoff effect " + effect.particle + ": " + core::format_diagnostic(advanced.error());
        return false;
    }
    after_step(effect, advanced.value(), gone, elapsed);
    return true;
}

void DebrisProps::after_step(Effect& effect, const particles::EffectFrameStats& advanced, bool& gone, const std::uint32_t elapsed) {
    gone = false;
    effect.age += elapsed;
    if (!effect.detached && effect.age >= effect.lifetime) {
        // The particle object's lifetime ends: FoC detaches its system, which drains.
        auto detached = registry_->detach(effect.handle);
        effect.detached = true;
        gone = !detached || detached.value() == particles::EffectDetachState::released;
    } else if (effect.detached && (advanced.finished || effect.age >= effect.lifetime + drain_limit_frames)) {
        static_cast<void>(registry_->release(effect.handle));
        gone = true;
    }
}

bool DebrisProps::advance_until(const std::uint64_t target) {
    // Ordinary frames retain their exact sample path. A stalled frame folds all
    // elapsed time into at most two worker batches per effect: live, then drain.
    if (particles::EffectRegistry::catchup_folding_default() && target > samples_ && target - samples_ > 2) {
        std::vector<float> deltas;
        std::vector<std::uint32_t> elapsed;
        for (unsigned phase = 0; phase < 2; ++phase) {
            batch_handles_.clear();
            deltas.clear();
            elapsed.clear();
            for (const auto& effect : effects_) {
                const auto start = std::max(samples_, effect.born);
                const auto consumed = static_cast<std::uint64_t>(effect.age);
                const auto wanted = target > effect.born ? target - effect.born : 0U;
                if (start >= target || consumed >= wanted) continue;
                const auto room = std::numeric_limits<std::uint32_t>::max() - effect.age;
                auto count = std::min<std::uint64_t>(wanted - consumed, room);
                if (!effect.detached) count = std::min<std::uint64_t>(count,
                    effect.lifetime > effect.age ? effect.lifetime - effect.age : 1U);
                if (count == 0) continue;
                if (!follow(effect, effect.born + consumed + count - 1U)) return false;
                batch_handles_.push_back(effect.handle);
                elapsed.push_back(static_cast<std::uint32_t>(count));
                deltas.push_back(static_cast<float>(count) * presentation_constants::logical_frame_seconds);
            }
            if (auto advanced = registry_->advance_all(batch_handles_, deltas, camera_frame_, batch_stats_); !advanced) {
                failure_ = "folded effect: " + core::format_diagnostic(advanced.error());
                return false;
            }
            std::size_t next = 0;

            auto kept = effects_.begin();
            for (auto effect = effects_.begin(); effect != effects_.end(); ++effect) {
                bool gone = false;
                if (next != batch_handles_.size() && batch_handles_[next] == effect->handle) {
                    after_step(*effect, batch_stats_[next], gone, elapsed[next]);
                    ++next;
                }
                if (!gone) {
                    if (kept != effect) *kept = std::move(*effect);
                    ++kept;
                }
            }
            effects_.erase(kept, effects_.end());
        }
        samples_ = target;
        return true;
    }
    for (; samples_ < target; ++samples_) {
        // #638: the effects born by this sample stand at their frames, step in one batch on the
        // particle workers, then age, detach or go in effect order, as one step after another did.
        batch_handles_.clear();
        for (const Effect& effect : effects_) {
            if (effect.born > samples_) continue;
            if (!follow(effect, samples_)) return false;
            batch_handles_.push_back(effect.handle);
        }
        if (auto advanced = registry_->advance_all(batch_handles_, presentation_constants::logical_frame_seconds, camera_frame_, batch_stats_);
            !advanced) {
            failure_ = "breakoff effect: " + core::format_diagnostic(advanced.error());
            return false;
        }
        std::size_t next = 0;
        for (auto effect = effects_.begin(); effect != effects_.end();) {
            bool gone = false;
            if (effect->born <= samples_) after_step(*effect, batch_stats_[next++], gone);
            effect = gone ? effects_.erase(effect) : effect + 1;
        }
    }
    return true;
}

bool DebrisProps::effects(const FixedCamera& camera, const double presented_tick) {
    if (released_) return true;
    // pose() starts the clock; this is for a frame that never posed.
    if (!clock_start_) clock_start_ = presented_tick;
    camera_frame_ = particles::camera_frame_from_render(camera.eye, camera.target, camera.up);
    const auto sample_of = [this](const double tick) {
        return static_cast<std::uint64_t>(std::max(0.0, std::ceil(tick - *clock_start_ - 1.0e-9)));
    };
    const auto due = static_cast<std::uint64_t>(std::max(0.0, std::floor(presented_tick - *clock_start_ + 1.0e-9)));
    const auto frame_uploads = registry_->defer_uploads(particles::EffectRegistry::defers_catchup_uploads(due, samples_));
    // BP-33: each new prop carries its fire from its birth.
    for (const auto& [serial, flight] : flights_.flights()) {
        if (serial <= fired_through_) continue;
        fired_through_ = serial;
        const double birth = static_cast<double>(flight.tick) - 1.0;
        if (!start(props_[flight.prop].fire, pose_at(flight, birth), sample_of(birth), due, serial, "fire")) return false;
    }
    for (const PendingExplosion& explosion : pending_) {
        if (!start(explosion.particle, explosion.pose, sample_of(explosion.birth_tick), due, std::nullopt, "death")) {
            return false;
        }
    }
    pending_.clear();
    return advance_until(due);
}

void DebrisProps::release() {
    if (released_) return;
    released_ = true;
    for (const Effect& effect : effects_) static_cast<void>(registry_->release(effect.handle));
    effects_.clear();
    registry_->evict_idle();
    backend_->release_prewarm();
    flights_.clear();
    pending_.clear();
}

void DebrisProps::write_report(std::ostream& output) const {
    const auto rows = [&output](const char* name, const std::vector<std::string>& values) {
        output << ", \"" << name << "\": [";
        for (std::size_t index = 0; index < values.size(); ++index) output << (index ? ", " : "") << values[index];
        output << "]";
    };
    const auto counts = [&output](const char* name, const std::map<std::string, std::uint64_t>& values) {
        output << ", \"" << name << "\": {";
        bool first = true;
        for (const auto& [key, value] : values) {
            output << (first ? "" : ", ") << json(key) << ": " << value;
            first = false;
        }
        output << "}";
    };
    if (land_) {
        output << "  \"breakoff_props\": {\"live\": " << flights_.flights().size();
        rows("spawned", spawn_rows_);
        rows("expired", expired_rows_);
        counts("effects_started", started_);
        counts("effects_failed", start_failed_);
        counts("detail_suppressed", detail_suppressed_);
        output << ", \"error\": " << (failure_.empty() ? std::string("null") : json(failure_)) << "},\n";
        return;
    }
    output << "  \"breakoff_props\": {\"props\": " << props_.size() << ", \"live\": " << flights_.flights().size()
           << ", \"max_live\": " << max_live_ << ", \"not_seen\": " << not_seen_ << ", \"unknown\": " << unknown_
           << ", \"busy\": " << busy_ << ", \"live_effects\": " << effects_.size()
           << ", \"clock_start\": " << (clock_start_ ? number(*clock_start_) : std::string("null"))
           << ", \"prewarm_ms\": " << number(prewarm_ms_)
           << ", \"warm_emitters\": " << warm_emitters_
           << ", \"warm_texture_bytes\": " << warm_texture_bytes_
           << ", \"backend_live_rids\": " << backend_->live_rids();
    rows("prepared", prepared_rows_);
    rows("tsw_prepared", tsw_prepared_rows_);
    rows("tsw_events", tsw_event_rows_);
    rows("spawned", spawn_rows_);
    rows("expired", expired_rows_);
    counts("effects_started", started_);
    counts("detail_suppressed", detail_suppressed_);
    output << ", \"effect_admission\": ";
    registry_->write_admission_report(output);
    counts("effects_failed", start_failed_);
    counts("effects_skipped", skipped_);
    output << ", \"particle_types\": {";
    bool first = true;
    for (const auto& [name, type] : particle_types_) {
        output << (first ? "" : ", ") << json(name) << ": " << json(type.system ? "ready" : type.cause);
        first = false;
    }
    output << "}, \"error\": " << (failure_.empty() ? std::string("null") : json(failure_)) << "},\n";
}

} // namespace eawr::presentation::godot_backend
