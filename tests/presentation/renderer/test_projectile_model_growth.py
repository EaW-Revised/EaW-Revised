"""Execute the production proxy admission transaction against failing backend stand-ins."""
import os
import re
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, fixture_directory, select_toolchain

POPULATION = r'''
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "eawr/presentation/proxy_reservation.hpp"
using namespace eawr::presentation;
namespace sim { using EntityId = std::uint64_t; using AssetId = std::uint64_t; }
namespace scene {
struct Placement { std::size_t scene_ordinal{}; sim::EntityId entity_id{}; std::uint32_t record_ordinal{}; };
struct SpacePlacementDecision { std::size_t scene_ordinal{}; };
struct Scene { std::vector<Placement> placements; };
}
namespace space {
struct PopulationIndex {
    std::vector<std::vector<std::size_t>> rows;
    std::span<const std::size_t> pieces(std::size_t ship) const { return rows.at(ship); }
    std::size_t ship_count() const { return rows.size(); }
    void truncate(std::size_t ships) { if (rows.size() > ships) rows.resize(ships); }
};
struct AttachmentMarks {
    std::size_t size{};
    template<class T> void extend(const T& states) { size = states.size(); }
    std::size_t decisions() const { return size; }
    void truncate(std::size_t decisions) { if (size > decisions) size = decisions; }
};
template<class Entry> std::span<const Entry> entries_of(const std::vector<Entry>& entries, const sim::EntityId entity) {
    const auto [first, last] = std::ranges::equal_range(entries, entity, {}, &Entry::entity);
    return {first, last};
}
}
std::uint32_t placement_start_frame(const scene::Placement& placement, const std::uint32_t frames) {
    return placement.record_ordinal % frames;
}
template<class Vector> void reserve_geometric(Vector& values, const std::size_t wanted) {
    if (wanted > values.capacity()) values.reserve(std::max(wanted, values.capacity() * 2));
}
struct GodotRenderer {
    using ProxyOutcome = ::ProxyOutcome;
    using ProxyResult = ::ProxyResult;
    struct ProxyInstance { sim::EntityId entity{}, source{}; sim::AssetId asset{}; bool fixed_projectile_pose{}; };
    std::vector<ProxyInstance> live;
    ProxyOutcome outcome{ProxyOutcome::reserved};
    ProxyResult reserve_proxy_instances(std::span<const ProxyInstance> entries) {
        if (outcome != ProxyOutcome::reserved) return {outcome, entries.size() * 128, "injected"};
        live.insert(live.end(), entries.begin(), entries.end());
        return {outcome, entries.size() * 128, {}};
    }
    void forget_instance_pose(sim::EntityId entity) {
        std::erase_if(live, [&](const auto& entry) { return entry.entity == entity; });
    }
};
struct SpacePopulation {
    struct Ship { std::string object_id; bool projectile_slot{}; sim::EntityId live_entity{};
        bool launch_slot{}, death_clone{}, breakoff{}; };
    struct Options { using PlacedShip = Ship; std::vector<Ship> placed_ships; } options_;
    struct Piece { struct { sim::EntityId entity_id{}; sim::AssetId asset_id{}; } instance;
        std::optional<std::size_t> live; struct Gate { std::size_t decision{}; }; std::optional<Gate> gate; };
    using GatedInstance = Piece;
    struct LiveClipInstance { std::size_t ship{}; sim::EntityId entity{}; sim::AssetId asset{}; };
    struct AnimatedInstance { sim::EntityId entity{}; sim::AssetId asset{}; std::size_t idle{}; };
    std::vector<Piece> pieces_;
    std::vector<LiveClipInstance> live_clip_instances_;
    std::vector<AnimatedInstance> animated_instances_;
    struct IdlePlacement { std::size_t clip{}; std::uint32_t start_frame{}; };
    std::vector<IdlePlacement> idle_placements_;
    std::vector<std::uint8_t> idle_clean_;
    std::vector<int> idle_last_palette_;
    struct Clip { int value{}; std::uint32_t playable_frames() const { return 90; } };
    std::vector<std::shared_ptr<const Clip>> clips_;
    std::size_t map_placements_{};
    std::map<std::size_t, std::size_t> idle_live_ships_;
    struct TurretBinding { std::optional<std::size_t> idle, applied; };
    std::vector<std::optional<TurretBinding>> turret_bindings_, parent_hardpoint_turret_bindings_;
    std::vector<std::map<std::uint32_t, TurretBinding>> hardpoint_turret_bindings_;
    std::vector<std::vector<int>> contact_bones_;
    std::vector<bool> live_death_clone_, backdrop_ships_;
    std::vector<scene::SpacePlacementDecision> decisions_;
    std::vector<std::vector<int>> hardpoint_states_;
    std::vector<std::vector<sim::AssetId>> hull_surface_assets_;
    std::vector<int> live_mesh_names_, live_damage_stages_, live_has_alternates_, live_effect_alternates_;
    std::vector<std::optional<std::size_t>> live_decisions_, live_models_, live_clips_, live_alternate_clips_, live_bounds_, live_hull_bounds_, live_alternate_counts_;
    std::map<std::size_t, int> capture_clips_, base_power_clips_;
    std::optional<scene::Scene> scene_{scene::Scene{}};
    space::PopulationIndex piece_index_;
    space::AttachmentMarks attachment_marks_;
    sim::EntityId next_arrival_piece_{500};
    bool composed_{true};
    int scheduled{};
    void schedule_arrival_sample() { ++scheduled; }
    bool pending_append_{};
    void complete_live_append() {}
    void prepare_compose_slots(bool) {
        const auto size = options_.placed_ships.size();
        live_decisions_.resize(size); hull_surface_assets_.resize(size); live_models_.resize(size); live_mesh_names_.resize(size);
        live_clips_.resize(size); live_alternate_clips_.resize(size); live_bounds_.resize(size); live_hull_bounds_.resize(size); live_alternate_counts_.resize(size); live_damage_stages_.resize(size);
        live_has_alternates_.resize(size); live_effect_alternates_.resize(size);
        turret_bindings_.resize(size); parent_hardpoint_turret_bindings_.resize(size); hardpoint_turret_bindings_.resize(size);
        contact_bones_.resize(size); live_death_clone_.resize(size); backdrop_ships_.resize(size);
    }
    void rebuild_piece_index() {
        piece_index_.rows.assign(options_.placed_ships.size(), {});
        for (std::size_t index = 0; index < pieces_.size(); ++index) piece_index_.rows[*pieces_[index].live].push_back(index);
    }
    void append_piece_index(std::size_t first_piece, std::size_t) {
        piece_index_.rows.resize(options_.placed_ships.size());
        for (std::size_t index = first_piece; index < pieces_.size(); ++index) piece_index_.rows[*pieces_[index].live].push_back(index);
    }
    ProxyResult append_model_proxies(GodotRenderer&, std::size_t, std::span<const Ship>);
};
__FUNCTIONS__
int main() {
    GodotRenderer renderer;
    SpacePopulation population;
    population.options_.placed_ships.push_back({"authored_missile", true, 100});
    population.prepare_compose_slots(true);
    population.live_decisions_[0] = 0;
    population.hull_surface_assets_[0] = {77};
    population.scene_->placements.push_back({0,1});
    population.decisions_.push_back({0});
    population.hardpoint_states_.push_back({1,2});
    population.pieces_.push_back({{10,77},0,{}});
    population.live_clip_instances_.push_back({0,10,77});
    population.animated_instances_.push_back({10,77,9});
    population.idle_placements_.resize(10);
    population.idle_live_ships_.emplace(9, 0);
    population.rebuild_piece_index();
    std::vector<SpacePopulation::Ship> ships(32, {"authored_missile", true, 101});
    for (const auto failure : {ProxyOutcome::refused_budget, ProxyOutcome::allocation_failed}) {
        renderer.outcome = failure;
        auto result = population.append_model_proxies(renderer, 0, ships);
        assert(result.outcome == failure && result.bytes == 32 * 128);
        assert(population.options_.placed_ships.size() == 1 && population.pieces_.size() == 1);
        assert(population.live_decisions_.size() == 1 && population.scene_->placements.size() == 1);
        assert(population.piece_index_.rows.size() == 1 && population.hardpoint_states_.size() == 1);
        assert(population.next_arrival_piece_ == 500 && population.scheduled == 0 && renderer.live.empty());
        assert(population.pieces_[0].instance.entity_id == 10 && population.hull_surface_assets_[0][0] == 77);
    }
    renderer.outcome = ProxyOutcome::reserved;
    auto result = population.append_model_proxies(renderer, 0, ships);
    assert(result.outcome == ProxyOutcome::reserved && result.first_slot == 1);
    assert(population.options_.placed_ships.size() == 33 && population.pieces_.size() == 33);
    assert(renderer.live.size() == 32 && population.next_arrival_piece_ == 532 && population.scheduled == 1);
    for (std::size_t index = 1; index < 33; ++index) {
        assert(population.pieces_[index].instance.asset_id == 77);
        assert(population.pieces_[index].instance.entity_id == 499 + index && population.pieces_[index].live == index);
        assert(population.live_clip_instances_[index].ship == index);
        assert(population.animated_instances_[index].idle == 9 + index);
        assert(population.hull_surface_assets_[index][0] == 77);
        assert(renderer.live[index - 1].source == 10 && !renderer.live[index - 1].fixed_projectile_pose);
    }
    assert(population.attachment_marks_.size == 33);
    std::vector<SpacePopulation::Ship> wrong{{"different_model", true, 900}};
    result = population.append_model_proxies(renderer, 0, wrong);
    assert(result.outcome == ProxyOutcome::invalid_recipe && population.pieces_.size() == 33);
}
'''

ELIGIBILITY = r'''
#include "eawr/core/flat_id_map.hpp"
#include <functional>
#include <memory>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>
enum class Render { model, laser, none };
struct ModelPool;
struct ProjectileLook { Render render{Render::model}; std::string projectile{"authored"}; ModelPool* pool{}; };
namespace tactical {
using TypeId = unsigned;
struct Projectile { std::uint64_t id{}, muzzle_delay_until{}; const ProjectileLook* look{}; unsigned shooter{}; bool reflected{}; std::optional<unsigned> profile_key{}; };
struct AbilitySpawnState { std::uint64_t id{}; };
}
namespace sim { namespace tactical = ::tactical; }
namespace live {
struct ProjectileModelSlots {
    enum class GrowthStatus { refused_budget, invalid_recipe };
    GrowthStatus status{GrowthStatus::refused_budget};
    const auto& last_growth() const { return *this; }
};
bool projectile_faces(const tactical::Projectile& shot) { return shot.id != 3; }
__PRESENTED__
__RETAIN__
}
live::PresentedFlights presented_flights_;
struct Snapshot {
    std::vector<tactical::Projectile> shots;
    std::vector<tactical::AbilitySpawnState> spawns{};
    std::span<const tactical::Projectile> projectiles() const { return shots; }
    std::span<const tactical::Projectile> render_projectiles() const { return shots; }
    std::span<const tactical::AbilitySpawnState> ability_spawns() const { return spawns; }
    std::uint64_t completed_tick() const { return 100; }
};
struct ProjectileVisibility {
    struct {
        bool visible{};
        float alpha{};
        bool drawn() const { return visible; }
        float opacity() const { return alpha; }
    } hide;
    const ProjectileLook* look{};
    std::optional<unsigned> look_profile{};
    bool model_denied{};
    std::uint64_t* last_model_tick{};
};
std::map<std::uint64_t, ProjectileVisibility> projectile_visibility_;
struct ModelFlight {
    const tactical::Projectile* current;
    const tactical::Projectile* before;
    ProjectileVisibility* visibility;
    std::optional<double> birth;
};
struct ModelPool { std::vector<ModelFlight> flights; };
std::map<std::string, ModelPool> model_pools_;
struct ProjectileSample { struct Stamp { std::uint64_t projectile, tick; }; };
std::map<std::uint64_t, std::uint64_t> model_last_posed_tick_;
__HISTORY__
namespace core = eawr::core;
namespace tactical { using TacticalSnapshot = Snapshot; }
struct BoundPool {
    struct Slots {
        std::optional<std::uint64_t> id;
        std::optional<std::uint64_t> bound(std::size_t) const { return id; }
    } slots;
};
struct BoundSlot { BoundPool* pool; std::size_t index; };
std::map<std::size_t, BoundSlot> model_ship_slot_;
std::map<std::uint64_t, double> model_births_;
using SnapshotAt = std::function<std::shared_ptr<const Snapshot>(std::uint64_t)>;
__SAMPLES__
__READ_OPACITY__
__READ_BIRTH__
const ProjectileLook* look_of(const tactical::Projectile& shot) { return shot.look; }
__FLIGHT_LOOK__
auto collect(const Snapshot& previous, const Snapshot& latest) {
    presented_flights_.select(previous, latest, 100.0);
__LOOP__
return model_pools_;
}
int main() {
    // A model type no pool was planned for asks for no slot.
    ProjectileLook model{Render::model,"authored",&model_pools_["authored"]}, laser{Render::laser,"beam"}, unplanned{Render::model,"unplanned"};
    {
        ProjectileVisibility state;
        state.look = &model;
        tactical::Projectile changed{1,0,&laser};
        assert(flight_look(changed, state) == &laser); // unkeyed state is mutable
        changed.profile_key = 3;
        assert(flight_look(changed, state) == &laser);
        state.look_profile = 3;
        changed.reflected = true;
        assert(flight_look(changed, state) == &model); // exact profile survives reflection
        changed.profile_key = 4;
        assert(flight_look(changed, state) == &laser);
        changed.look = nullptr;
        assert(!flight_look(changed, state));
        changed.profile_key.reset();
        assert(!flight_look(changed, state));
    }
    Snapshot latest;
    for (std::uint64_t id = 1; id <= 33; ++id) { latest.shots.push_back({id,0,&model}); projectile_visibility_[id].hide.visible = true; }
    latest.shots.push_back({34,100,&model}); projectile_visibility_[34].hide.visible = true;
    latest.shots.push_back({35,0,&model}); projectile_visibility_[35].hide.visible = false;
    latest.shots.push_back({36,0,&laser}); projectile_visibility_[36].hide.visible = true;
    latest.shots.push_back({37,0,nullptr}); projectile_visibility_[37].hide.visible = true;
    latest.shots.push_back({38,0,&model}); // no observer record
    projectile_visibility_[39].hide.visible = true; // ended flight absent from latest
    latest.shots.push_back({40,0,&unplanned}); projectile_visibility_[40].hide.visible = true;
    Snapshot previous{{{2},{3},{7},{10},{31},{33},{35}}};
    model_births_ = {{1,0.0}, {3,20.0}, {5,73.0}, {35,100.0}};
    auto wanted = collect(previous, latest);
    assert(wanted.size() == 1 && wanted.at("authored").flights.size() == 33);
    for (std::size_t i=0; i<33; ++i) {
        const auto& flight = wanted.at("authored").flights[i];
        assert(flight.current == &latest.shots[i]);
        const tactical::Projectile* before = nullptr;
        for (const auto& shot : previous.shots) if (shot.id == i+1) before = &shot;
        assert(flight.before == before && flight.visibility == &projectile_visibility_.at(i+1));
    }
    {
        // Exercise the real post-bind loops: ID 2 is denied, 3 cannot
        // interpolate and 4 cannot be placed. Slot order differs from ID order.
        struct Pool {
            live::ProjectileModelSlots slots;
            std::vector<std::size_t> ships{70,40,90,80};
            unsigned unique_denied_flights{}, budget_refusals{}, recipe_refusals{}, allocation_failures{};
            std::vector<ModelFlight> flights;
            struct Plain { float reach; bool bare; };
            std::optional<Plain> plain;
            bool plain_read{};
            std::vector<int> late;
            std::vector<std::optional<float>> opacities;
        } pool;
        // A model that needs only a place waits for the final camera; the population says which one does.
        struct Surfaces {
            std::optional<Pool::Plain> answer;
            std::size_t asked{};
            std::optional<Pool::Plain> plain_surfaces(std::size_t ship) { asked = ship; return answer; }
        } surfaces;
        Surfaces* late_population_ = nullptr;
        struct Placed {
            std::size_t ship;
            bool pieces_later{};
            bool operator==(const Placed&) const = default;
        };
        struct Late { const tactical::Projectile* current; const tactical::Projectile* before; Pool* pool; std::size_t slot; };
        std::vector<Late> late_shots_;
        double late_alpha_{};
        const double alpha = 0.5;
        struct Models {
            struct PosedModel { std::size_t ship; float opacity; };
            std::vector<PosedModel> rows;
            const auto& posed_model_ships() const { return rows; }
        } models;
        using Calls = std::vector<std::pair<std::size_t,float>>;
        struct Population {
            Calls calls;
            void set_live_opacity(int, std::size_t ship, float alpha) { calls.emplace_back(ship, alpha); }
        } population;
        int renderer{};
        auto* projectile_models_ = &models;
        auto& posed_ships_ = models.rows;
        pool.flights = wanted.at("authored").flights;
        const std::string name = "authored";
        const std::vector<std::uint64_t> ids{1,2,3,4,5};
        std::vector<std::optional<std::size_t>> slots{2,std::nullopt,0,1,3};
        std::vector<Placed> live;
        std::vector<std::uint64_t> modelled_now_;
        std::map<std::uint64_t, unsigned> ability_projectiles_, barrage_projectiles_;
        std::map<std::string, unsigned> ability_shots_drawn_, reflected_shots_drawn_;
        const auto live_pose = [](std::size_t ship, int) -> std::optional<Placed> {
            if (ship == 40) return std::nullopt;
            return Placed{ship};
        };
        auto present = [&] {
            live.clear(); posed_ships_.clear(); modelled_now_.clear(); population.calls.clear();
__RESET__
__ASSIGN__
            std::optional<int> pose;
            if (projectile.id != 3) pose = 1;
__PUBLISH__
__OPACITY__
        };
        projectile_visibility_.at(1).hide.alpha = 0.25f;
        projectile_visibility_.at(5).hide.alpha = 0.75f;
        record_projectile_pose({1, 120}); // catch-up already wrote the later tick
        present();
        assert((live == std::vector<Placed>{{90},{80}} && modelled_now_ == std::vector<std::uint64_t>{1,5}));
        assert((population.calls == Calls{{90,0.25f},{80,0.75f}}));
        assert(model_last_posed_tick_.size() == 2 && model_last_posed_tick_.at(1) == 120
            && model_last_posed_tick_.at(5) == 100 && !projectile_visibility_.at(2).last_model_tick);
        assert(model_emitter_samples_.size() == 2);
        // No slot records yet. Both callbacks must be able to use only the ordered sample.
        assert(projectile_model_opacity(90) == 0.25f && projectile_model_opacity(80) == 0.75f);
        using Birth = std::pair<double, std::uint64_t>;
        assert((projectile_model_birth(90, latest, {}) == Birth{0.0,1}));
        assert((projectile_model_birth(80, latest, {}) == Birth{73.0,5}));
        assert(projectile_model_opacity(40) == 1.0f && !projectile_model_birth(40, latest, {}));
        const auto* cached = projectile_visibility_.at(1).last_model_tick;
        assert(cached == &model_last_posed_tick_.at(1));
        for (std::uint64_t id=40; id<400; ++id) record_projectile_pose({id, 1});
        record_projectile_pose({1, 130});
        projectile_visibility_.at(1).hide.alpha = 0.5f;
        present();
        assert(cached == projectile_visibility_.at(1).last_model_tick && *cached == 130);
        assert((population.calls == Calls{{90,0.5f}})); // slot 80 already shows its shot's opacity
        assert(pool.unique_denied_flights == 1 && pool.budget_refusals == 2);
        // A retry gets a reused ship. Its opacity and report belong to the new ID.
        slots[0].reset();
        slots[1] = 2;
        projectile_visibility_.at(2).hide.alpha = 1.0f;
        present();
        assert((population.calls == Calls{{90,1.0f}}));
        assert(model_last_posed_tick_.at(2) == 100 && *cached == 130);
        assert(projectile_model_opacity(90) == 1.0f && !projectile_model_birth(90, latest, {}));
        // A newly bound flight has no birth in the pose table yet. Discover it
        // through the slot, then reuse the authoritative birth on another query.
        BoundPool bound{{2}};
        model_ship_slot_[90] = {&bound,0};
        unsigned queries = 0;
        SnapshotAt lookup = [&](std::uint64_t) { ++queries; return std::shared_ptr<const Snapshot>{}; };
        assert((projectile_model_birth(90, latest, lookup) == Birth{99.0,2} && queries == 1));
        assert((projectile_model_birth(90, latest, lookup) == Birth{99.0,2} && queries == 1));
        slots[1].reset();
        bound.slots.id.reset();
        present();
        assert(!model_emitter_samples_.contains(90) && projectile_model_opacity(90) == 0.0f);
        assert(!projectile_model_birth(90, latest, {}));
        // The first shot comes back to the slot another one left at a different opacity: named again.
        slots[0] = 2;
        present();
        assert((population.calls == Calls{{90,0.5f}}));
        // A model with clips or parts stays with the posed scene, and the type is asked about once.
        late_population_ = &surfaces;
        present();
        assert(late_shots_.empty() && surfaces.asked == 70 && (live == std::vector<Placed>{{90},{80}}));
        surfaces = {Pool::Plain{2.0f, false}};
        present();
        assert(late_shots_.empty() && surfaces.asked == 0);
        // One that effects follow is posed for them, but its surfaces wait. A shot no pose was found for waits for nothing.
        pool.plain_read = false;
        present();
        assert((live == std::vector<Placed>{{90,true},{80,true}}) && surfaces.asked == 70);
        assert(late_shots_.size() == 2 && late_shots_[0].slot == 2 && late_shots_[1].slot == 3);
        assert(model_emitter_samples_.contains(90) && model_emitter_samples_.contains(80));
        // A bare one leaves the posed scene but keeps its slot, opacity and records. A shot without a facing is not
        // drawn either way, and an ability's object still takes its spawn's pose, whole.
        surfaces = {Pool::Plain{2.0f, true}};
        pool.plain_read = false;
        projectile_visibility_.at(5).hide.alpha = 0.875f;
        latest.spawns = {{4}};
        slots[2] = 1; slots[3] = 0;
        present();
        assert((live == std::vector<Placed>{{70}}));
        assert(late_shots_.size() == 2 && late_shots_[0].current == &latest.shots[0] && late_shots_[0].slot == 2
            && late_shots_[1].current == &latest.shots[4] && late_shots_[1].slot == 3 && late_shots_[1].pool == &pool);
        assert((modelled_now_ == std::vector<std::uint64_t>{1,4,5}));
        assert((population.calls == Calls{{70,0.0f},{80,0.875f}}));
        assert(!model_emitter_samples_.contains(90) && model_emitter_samples_.contains(70));
        assert(model_last_posed_tick_.at(4) == 100 && *cached == 130);
        assert(pool.late.size() == 4);
        latest.spawns.clear();
    }
    latest.shots.clear();
    assert(collect(previous,latest).at("authored").flights.empty());

    // Preserve the launch type through reflection or shooter removal, including flights
    // hidden by delay, missing observer rows, fog and unavailable model slots.
    latest.shots = {{1,100,&model,1}, {2,0,&model,1}, {3,0,&model,4}, {4,0,&model,2},
                    {5,0,&model,9}, {6,0,nullptr,9}, {7,0,&laser,2}, {8,0,&laser,9}, {9,0,&model,1}};
    projectile_visibility_.erase(2);
    projectile_visibility_[3].hide.visible = false;
    const std::vector<std::uint64_t> modelled_now_{1,4,9};
    const std::map<unsigned,unsigned> entity_types_{{1,11},{2,22}};
    using Shooters = std::map<std::uint64_t,tactical::TypeId>;
    const Shooters original{{0,1},{4,15},{8,19},{11,31}};
    auto projectile_shooters_ = original;
    const auto* survivor = &projectile_shooters_.at(4);
    const auto draw = [&](bool interrupt) {
        presented_flights_.select(previous, latest, 100.0);
        unsigned projectiles_hidden_=0, models_drawn_=0;
        std::map<std::string,unsigned> not_drawn_;
__DRAW_START__
            // Stand in for geometry submission, including a failure after processing new IDs.
            if (projectile.id == 7) {
                assert(before == &previous.shots[2] && shooter_type == 22);
                if (interrupt) return false;
            } else {
                assert(projectile.id == 8 && !before && shooter_type == 19);
            }
        }
        assert(projectiles_hidden_==3 && models_drawn_==2);
        assert(not_drawn_.size()==2 && not_drawn_.at("authored")==1 && not_drawn_.at("<unknown weapon>")==1);
__DRAW_END__
    };
    assert(!draw(true) && projectile_shooters_ == original);
    assert(draw(false) && &projectile_shooters_.at(4) == survivor);
    assert((projectile_shooters_ == Shooters{{1,11},{2,11},{4,15},{7,22},{8,19},{9,11}}));
}
'''

def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', source.index('{', start)) + 2]


class ProjectileProxyGrowth(unittest.TestCase):
    def run_fixture(self, harness, expected_success=True):
        toolchain = select_toolchain()
        if toolchain is None:
            if os.name == 'nt':
                self.fail('Windows contract requires the native MSVC fixture toolchain')
            self.skipTest('requires C++ compiler')
        harness = harness.replace('"eawr/', '"' + (ROOT / 'include/eawr').as_posix() + '/')
        with fixture_directory('eawr-projectile-proxy-') as directory:
            cpp = directory / 'proxy_growth.cpp'
            exe = directory / ('proxy_growth.exe' if os.name == 'nt' else 'proxy_growth')
            cpp.write_text(harness)
            include_key = 'INCLUDE' if toolchain.msvc else 'CPLUS_INCLUDE_PATH'
            toolchain.environment[include_key] = str(ROOT / 'include') + os.pathsep + toolchain.environment.get(include_key, '')
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / "src/presentation/godot",))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            if expected_success:
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            else:
                self.assertNotEqual(run.returncode, 0, "mutant unexpectedly passed")

    def test_world_bar_anchor_ignores_effect_mesh_bounds(self):
        bars = (ROOT / 'apps/viewer/src/world_ui_bars.cpp').read_text()
        bounds = bars[bars.index('struct Bounds final'):bars.index('} // namespace', bars.index('struct Bounds final'))]
        arrivals = (ROOT / 'apps/viewer/src/space_populate_arrivals.cpp').read_text()
        start = arrivals.index('    const auto grow_pick_bounds =')
        helper = arrivals[start:arrivals.index('\n    };', start) + len('\n    };')]
        start = arrivals.index('        if (piece.live) grow_pick_bounds(')
        call = arrivals[start:arrivals.index('\n', start)]
        harness = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>
#include "eawr/presentation/ui/selection.hpp"
namespace sim::math { using Mat3x4 = int; }
using Vec3 = std::array<float, 3>;
namespace ui = eawr::presentation::ui;
__BOUNDS__
struct Piece { bool shield{}, cloak{}, gate{}; int local{}; std::optional<std::size_t> live{0}; };
Vec3 apply(int, Vec3 v) { return v; }
int main() {
    std::vector<std::optional<std::pair<Vec3, Vec3>>> live_bounds_(1), live_hull_bounds_(1);
__HELPER__
    auto add = [&](Piece piece, Vec3 low, Vec3 high) {
__CALL__
    };
    add({}, {-2,-2,-1}, {2,2,1});
    add({true,false,false}, {-20,-20,-20}, {20,20,20});
    add({false,true,false}, {-30,-30,-30}, {30,30,30});
    add({false,false,true}, {-40,-40,-40}, {40,40,40});
    auto& bounds = live_bounds_[0];
    auto& hull_bounds = live_hull_bounds_[0];
    ui::UnitBox box; box.low = bounds->first; box.high = bounds->second;
    box.hull_low = hull_bounds->first; box.hull_high = hull_bounds->second; box.has_hull = true;
    auto hull = world_bounds(box);
    assert(hull.centre[2] + hull.half[2] == 1.0F);
    assert(box.high[2] == 40.0F);
    box.has_hull = false;
    auto fallback = world_bounds(box);
    assert(fallback.centre[2] + fallback.half[2] == 40.0F);
}
'''
        harness = harness.replace('__BOUNDS__', bounds).replace('__HELPER__', helper).replace('__CALL__', call)
        self.run_fixture(harness)
        for effect in ('shield', 'cloak', 'gate'):
            with self.subTest(mutant=effect):
                predicate = f'!piece.{effect}'
                self.assertEqual(call.count(predicate), 1)
                self.run_fixture(harness.replace(predicate, 'true', 1), expected_success=False)

    def test_shared_idle_detach_restores_exact_bones(self):
        source = (ROOT / 'src/presentation/godot/renderer_instances.cpp').read_text()
        harness = Path(__file__).with_name('shared_idle_skeleton_harness.hpp').read_text()
        header = (ROOT / 'src/presentation/godot/renderer_internal.hpp').read_text()
        start = header.index('    [[nodiscard]] static bool shown(')  # apply_visibility asks it and follows it
        end = header.index('\n    }', header.index('    void request_visibility(', start)) + 6
        harness = harness.replace('__VISIBILITY__', header[start:end])
        translation = (ROOT / 'src/presentation/godot/renderer_translation.cpp').read_text()
        self.assertIn('follow_pose(target, resource->second);', function(source, 'void GodotRenderer::Impl::copy_instance_pose('))
        harness = harness.replace('__FUNCTIONS__', function(translation, 'void GodotRenderer::Impl::follow_pose(') + '\n' + '\n'.join(
            function(source, signature) for signature in (
            'GodotRenderer::Impl::SharedIdleSkeleton::~SharedIdleSkeleton(',
            'void GodotRenderer::Impl::prepare_shared_idle_surface(',
            'void GodotRenderer::Impl::release_instance_skeleton(',
            'void GodotRenderer::Impl::retire_replaced_skeleton(',
            'bool GodotRenderer::Impl::detach_shared_idle(',
            'void GodotRenderer::Impl::give_skeleton(',
            'core::Result<void> GodotRenderer::Impl::bind_skin_pose(',
            'void GodotRenderer::Impl::track_idle_binding(',
            'core::Result<void> GodotRenderer::Impl::bind_skin_pose_body(',
            '[[nodiscard]] bool GodotRenderer::Impl::apply_skin_pose(',
            'void GodotRenderer::Impl::bind_instance_skin(',
            'void GodotRenderer::Impl::clear_skin_pose(',
            'void GodotRenderer::Impl::set_instance_visible(',
            'void GodotRenderer::Impl::fading_part_returned(',
            'GodotRenderer::Impl::InstanceMap::iterator GodotRenderer::Impl::remove_instance(')))
        opening = '} else if (transition == detail::InstanceTransition::replace) {\n'
        self.assertEqual(source.count(opening), 1)
        start = source.index(opening) + len(opening)
        harness = harness.replace('__REPLACE__', source[start:source.index('\n        }\n', start)])
        # Both batching states: sharing must work with hull batching on (the default) and off.
        off, harness = harness.replace('__BATCHING__', 'false'), harness.replace('__BATCHING__', 'true')
        self.run_fixture(off)
        self.run_fixture(harness)
        self.run_fixture("#define NDEBUG 1\n" + harness)
        mutants = {
            "last_owner_free": "if (auto* rendering = RenderingServer::get_singleton(); rendering && rid.is_valid()) rendering->free_rid(rid);",
            "detach_attach": "rendering.instance_attach_skeleton(instance.rid, replacement);",
            "join_attach": "shared_rendering->instance_attach_skeleton(existing->second.rid, shared->second.skeleton->rid);",
            "compose_mark": "if (pose_moved) batch_mark(entity_id);",
            "used_bone_filter": "if (skin_changes_[bone] && used[bone]) { pose_moved = true; break; }",
            "replace_detach": "rendering.instance_attach_skeleton(instance.rid, RID());",
            "refused_bind_rollback": "pending.prepared = std::move(previous_prepared);",
            "forget_on_removal": "batch_forget(rendering, instance->first, instance->second);",
            "order_when_shown_again": "if (returns) fading_part_returned(entity);",
            "matrix_after_short_pose": "if (changed && translation_) follow_pose(entity_id, resource);",
            "matrix_after_long_pose": "if (result && translation_ && resource.rigid_bone >= 0) follow_pose(entity_id, resource);",
            "matrix_after_clearing": "follow_pose(entity_id, rested->second);",
            "matrix_of_a_skeleton": "if (saved && saved->bone == instance->second.bone_transform) return;",
        }
        replacements = {"used_bone_filter": "{ pose_moved = true; break; }", "matrix_after_clearing": "{}",
                        "matrix_of_a_skeleton": "if (instance->second.rigid_bone < 0) return;"}
        for name, statement in mutants.items():
            with self.subTest(mutant=name):
                self.assertEqual(harness.count(statement), 1)
                self.run_fixture(harness.replace(statement, replacements.get(name, "/* mutant */"), 1), expected_success=False)
        # The old gate (sharing off whenever hull batching is on) must fail the batching-on fixture.
        gate = "const bool shared_request = skin_batch_active_"
        with self.subTest(mutant="batching_disables_sharing"):
            self.assertEqual(harness.count(gate), 1)
            self.run_fixture(harness.replace(gate, "const bool shared_request = !hull_batching::enabled && skin_batch_active_", 1),
                             expected_success=False)

    def test_33_population_proxies_share_recipe_and_failure_keeps_old_visuals(self):
        source = (ROOT / 'apps/viewer/src/space_populate_arrivals.cpp').read_text()
        self.run_fixture(POPULATION.replace('__FUNCTIONS__', function(source,
                         'GodotRenderer::ProxyResult SpacePopulation::append_model_proxies(')))

    def test_only_projectile_pieces_with_fixed_bone_poses_can_skip_skeletons(self):
        source = (ROOT / 'apps/viewer/src/space_populate_arrivals.cpp').read_text()
        harness = POPULATION[:POPULATION.index('int main() {')] + r'''int main() {
    GodotRenderer renderer;
    SpacePopulation population;
    population.options_.placed_ships.push_back({"mod_projectile", true, 100});
    population.prepare_compose_slots(true);
    population.live_decisions_[0] = 0;
    population.scene_->placements.push_back({0, 1});
    population.decisions_.push_back({0});
    population.hardpoint_states_.push_back({});
    population.pieces_.push_back({{10, 77}, 0, {}});
    population.pieces_.push_back({{11, 78}, 0, {}});
    population.pieces_.push_back({{12, 79}, 0, {}});
    population.idle_placements_.push_back({0});
    population.animated_instances_.push_back({10, 77, 0});
    population.live_clip_instances_.push_back({0, 11, 78});
    population.rebuild_piece_index();
    const auto check = [&](bool fixed_piece_eligible) {
        const auto start = renderer.live.size();
        const std::vector<SpacePopulation::Ship> ships{{"mod_projectile", true, 101 + start}};
        const auto result = population.append_model_proxies(renderer, 0, ships);
        assert(result.outcome == ProxyOutcome::reserved && renderer.live.size() == start + 3);
        assert(!renderer.live[start].fixed_projectile_pose);      // idle only
        assert(!renderer.live[start + 1].fixed_projectile_pose);  // live clip only
        assert(renderer.live[start + 2].fixed_projectile_pose == fixed_piece_eligible);
    };
    check(true);
    population.turret_bindings_[0].emplace();
    check(false);
    population.turret_bindings_[0].reset();
    population.parent_hardpoint_turret_bindings_[0].emplace();
    check(false);
    population.parent_hardpoint_turret_bindings_[0].reset();
    population.hardpoint_turret_bindings_[0].try_emplace(2);
    check(false);
}
'''
        self.run_fixture(harness.replace('__FUNCTIONS__', function(source,
                         'GodotRenderer::ProxyResult SpacePopulation::append_model_proxies(')))

    def test_launch_and_clone_copies_preserve_private_animation_and_rollback(self):
        source = (ROOT / 'apps/viewer/src/space_populate_arrivals.cpp').read_text()
        harness = POPULATION[:POPULATION.index('int main() {')] + r'''int main() {
    GodotRenderer renderer;
    SpacePopulation population;
    population.options_.placed_ships.push_back({"mod_hangar_member", false, 100, true, false});
    population.prepare_compose_slots(true);
    population.live_decisions_[0] = 0;
    population.scene_->placements.push_back({0, 1});
    population.decisions_.push_back({0});
    population.hardpoint_states_.push_back({3});
    population.pieces_.push_back({{10, 77}, 0, {{0}}});
    population.live_clip_instances_.push_back({0, 10, 77});
    population.animated_instances_.push_back({10, 77, 0});
    population.idle_placements_.push_back({0});
    population.idle_live_ships_.emplace(0, 0);
    population.contact_bones_[0] = {6, 7};
    population.clips_ = {std::make_shared<const SpacePopulation::Clip>(SpacePopulation::Clip{77}),
        std::make_shared<const SpacePopulation::Clip>(SpacePopulation::Clip{88})};
    population.live_clips_[0] = 0;
    population.live_alternate_clips_[0] = 1;
    population.turret_bindings_[0] = SpacePopulation::TurretBinding{0, 9};
    population.parent_hardpoint_turret_bindings_[0] = SpacePopulation::TurretBinding{0, 9};
    population.hardpoint_turret_bindings_[0].emplace(2, SpacePopulation::TurretBinding{0, 9});
    population.rebuild_piece_index();
    std::vector<SpacePopulation::Ship> ships(2, {"mod_hangar_member", false, 101, true, false});
    renderer.outcome = ProxyOutcome::allocation_failed;
    auto failed = population.append_model_proxies(renderer, 0, ships);
    assert(failed.outcome == ProxyOutcome::allocation_failed);
    assert(population.idle_placements_.size() == 1 && population.idle_live_ships_.size() == 1);
    assert(population.options_.placed_ships.size() == 1 && population.contact_bones_.size() == 1);
    renderer.outcome = ProxyOutcome::reserved;
    auto result = population.append_model_proxies(renderer, 0, ships);
    assert(result.outcome == ProxyOutcome::reserved && result.first_slot == 1);
    for (std::size_t ship = 1; ship < 3; ++ship) {
        assert(population.animated_instances_[ship].idle == ship);
        assert(population.idle_live_ships_.at(ship) == ship);
        assert(population.scene_->placements[ship].record_ordinal == ship);
        assert(population.idle_placements_[ship].start_frame == ship);
        assert(population.turret_bindings_[ship]->idle == ship && !population.turret_bindings_[ship]->applied);
        assert(population.parent_hardpoint_turret_bindings_[ship]->idle == ship);
        assert(population.hardpoint_turret_bindings_[ship].at(2).idle == ship);
        assert(population.pieces_[ship].gate->decision == ship);
        assert(population.live_clip_instances_[ship].ship == ship);
        assert(population.contact_bones_[ship] == population.contact_bones_[0]);
        assert(population.live_clips_[ship] != population.live_clips_[0]);
        assert(population.live_alternate_clips_[ship] != population.live_alternate_clips_[0]);
        assert(population.clips_[*population.live_clips_[ship]]->value == 77);
    }
    population.clips_[*population.live_clips_[1]].reset();
    assert(population.clips_[*population.live_clips_[2]]->value == 77 && population.clips_[0]->value == 77);
    population.contact_bones_[1][0] = 99;
    assert(population.contact_bones_[0][0] == 6);
    population.options_.placed_ships[0].launch_slot = false;
    population.options_.placed_ships[0].death_clone = true;
    std::vector<SpacePopulation::Ship> wrecks{{"mod_hangar_member", false, 999, false, true}};
    result = population.append_model_proxies(renderer, 0, wrecks);
    assert(result.outcome == ProxyOutcome::reserved && population.live_death_clone_[result.first_slot]);
    for (const auto& copy : renderer.live) assert(!copy.fixed_projectile_pose);
}
'''
        self.run_fixture(harness.replace('__FUNCTIONS__', function(source,
                         'GodotRenderer::ProxyResult SpacePopulation::append_model_proxies(')))

    def test_projectile_streams_have_one_vertex_writer(self):
        # #8484: the kept bounds (live::push_vertex, tested in projectiles_tests.cpp) are exact only while nothing else
        # writes vertices or bounds.
        source = (ROOT / 'apps/viewer/src/battle_effects_projectiles.cpp').read_text()
        code = re.sub(r'//[^\n]*', '', source)
        self.assertEqual(code.count('live::push_vertex('), 1)
        self.assertGreater(len(re.findall(r'(?<![\w:])push\(', code)), 1)
        self.assertEqual(re.findall(r'vertices\s*(?:\.|->)\s*(?:push_back|emplace_back|emplace|insert|resize|assign|append_range|swap)\b'
                                    r'|\.vertices\s*=[^=]|bounds_(?:valid|min|max)', code), [])

    def test_skipped_birth_uses_firing_snapshot_and_rejoins_first_step(self):
        source = (ROOT / 'apps/viewer/src/battle_effects_projectiles.cpp').read_text()
        start = source.index('        const V now = vec(projectile.position);', source.index('bool BattleEffects::draw_flying_projectiles'))
        end = source.index('        const auto direction =', start)
        harness = r'''
#include <cassert>
#include <map>
#include <optional>
using V = float;
V vec(V x) { return x; }
V add(V a, V b) { return a + b; }
V sub(V a, V b) { return a - b; }
V scale(V a, float b) { return a * b; }
struct Distance { int value; int raw() const { return value; } };
struct Projectile { int id; V position; Distance travelled; };
struct Snapshot { int tick; int completed_tick() const { return tick; } };
struct Visual { std::optional<V> land_launch; int launch_tick{}; };
int main() {
    const Projectile fired{8, 10, {0}}, step{8, 30, {20}}, second{8, 50, {40}};
    const Snapshot birth{21}, next{22}, later{23};
    std::map<int, Visual> visibility_by_id{{8, {}}};
    const auto visibility = visibility_by_id.find(8);
    const std::optional<int> shooter_type{19};
    bool land_muzzle_lookup_ = true;
    bool bone_available = true;
    const Snapshot prefire{20};
    int lookups = 0;
    const auto posed_land_launch = [&](const Projectile& shot, int type, const Snapshot& snapshot, const Snapshot& pose) {
        ++lookups;
        assert(&shot == &fired && type == 19 && &snapshot == &birth && &pose == &prefire);
        return bone_available ? std::optional<V>(2) : std::nullopt;
    };
    const auto draw = [&](const Projectile* before, const Projectile& projectile, const Snapshot& previous,
                          const Snapshot& latest, double alpha) {
__DRAW__
        return centre;
    };
    // Missing the pre-recoil sample keeps the simulated origin, even when
    // the first frame lands exactly on the restart.
    assert(draw(nullptr, fired, prefire, birth, 1.0) == 10 && lookups == 0);
    for (double alpha : {0.0, 0.25, 1.0}) {
        visibility->second = {};
        assert(draw(&fired, step, birth, next, alpha) == static_cast<V>(10 + 20 * alpha));
    }
    assert(draw(&step, second, next, later, 0.5) == 40 && lookups == 0);
    bone_available = false;
    visibility->second = {};
    assert(draw(nullptr, fired, prefire, birth, 0.0) == 10 && lookups == 1);
    assert(draw(&fired, step, birth, next, 0.25) == 15 && lookups == 1);
    // Take the selected muzzle once. Neither a fractional draw nor the
    // restarted firing layer may pull that origin back with the barrel.
    bone_available = true;
    visibility->second = {};
    assert(draw(nullptr, fired, prefire, birth, 0.0) == 2 && lookups == 2);
    assert(draw(nullptr, fired, prefire, birth, 0.5) == 2 && lookups == 2);
    assert(draw(&fired, step, birth, next, 0.0) == 2 && lookups == 2);
    assert(draw(&fired, step, birth, next, 0.5) == 16 && lookups == 2);
    assert(draw(&fired, step, birth, next, 1.0) == 30 && lookups == 2);
}
'''
        self.run_fixture(harness.replace('__DRAW__', source[start:end]))

    def test_land_launch_moves_emitter_root_and_all_render_pieces(self):
        source = (ROOT / 'apps/viewer/src/space_populate_animation.cpp').read_text()
        shift = function(source, 'void SpacePopulation::shift_live_projectiles(')
        effects = (ROOT / 'apps/viewer/src/battle_effects_projectiles.cpp').read_text()
        offset = function(effects, 'std::optional<V> BattleEffects::ProjectileVisibility::launch_offset(')
        place = function(effects, 'void BattleEffects::place_land_launches(')
        sample = function(effects, 'std::optional<ProjectileSample> BattleEffects::projectile_model_pose_at(')
        # Exercise the catch-up path with a known binding and no special spawn transform.
        trail = (sample[sample.index('    const auto base ='):sample.index('    const auto spawns =')]
                 + sample[sample.index('    if (!pose) return'):sample.index('    const auto placed =')])
        harness = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
#include <optional>
#include <span>
#include <vector>
#include "eawr/sim/math/geometry.hpp"
namespace sim = eawr::sim;
namespace eawr::sim {
using EntityId = int;
struct RenderInstance { int entity_id; math::Mat3x4 fixed_transform{}; };
}
using namespace sim::math;
namespace particles::lane { void guard_main() {} }
namespace scene {
std::optional<Fixed> fixed_from_binary32(float value) { return Fixed::from_raw(static_cast<int>(value)); }
}
struct SpacePopulation {
    struct ProjectileShift { std::size_t ship; struct { float x, y, z; } offset; };
    struct Slot { bool projectile_slot; };
    struct { Slot placed_ships[2]{{true}, {false}}; } options_;
    bool live_shown_[2]{true, true};
    std::optional<Mat3x4> live_transforms_[2]{Mat3x4{}, Mat3x4{}};
    bool live_ship_drawn(std::size_t ship) const { return ship < 2; }
    std::array<int, 2> live_ship_entities(std::size_t ship) const { assert(ship == 0); return {7, 9}; }
    void shift_live_projectiles(std::span<const ProjectileShift>, std::span<sim::RenderInstance>);
};
__SHIFT__
struct V { float x{}, y{}, z{}; };
V vec(V p) { return p; }
V sub(V a, V b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
V scale(V a, float b) { return {a.x*b, a.y*b, a.z*b}; }
namespace tactical {
struct Projectile { std::uint64_t id; V position; Fixed travelled; std::uint64_t muzzle_delay_until{}; int shooter{1}; };
struct TacticalSnapshot {
    std::uint64_t tick;
    std::span<const Projectile> rows;
    std::uint64_t completed_tick() const { return tick; }
    auto projectiles() const { return rows; }
    auto render_projectiles() const { return rows; }
};
}
namespace live {
struct Pose { float position[3]; };
std::optional<Pose> interpolate_projectile(const tactical::Projectile* a, const tactical::Projectile& b, double alpha) {
    const auto start = a ? a->position.x : b.position.x;
    return Pose{{static_cast<float>(start + (b.position.x - start) * alpha), 0, 0}};
}
}
// Outside BattleEffects: std::pair<int, Sample> asks whether Sample is default constructible as soon as it is
// declared, and a nested class's member initializer is not yet known there.
struct Sample { std::uint64_t projectile{8}; };
struct BattleEffects {
    struct ProjectileVisibility {
        std::optional<V> land_launch;
        std::uint64_t launch_tick{};
        std::optional<V> launch_offset(const tactical::Projectile&, std::uint64_t, double) const;
    };
    struct Samples {
        std::pair<int, Sample> row{};
        bool empty() const { return false; }
        const auto* find(std::size_t) const { return &row; }
    } model_emitter_samples_;
    bool land_muzzle_lookup_{true};
    std::map<std::size_t, int> model_ship_slot_{{0, 0}};
    std::map<int, int> entity_types_{{1, 7}};
    std::map<std::uint64_t, ProjectileVisibility> projectile_visibility_{{8, {}}};
    V posed_land_launch(const tactical::Projectile&, int, const tactical::TacticalSnapshot& birth,
                        const tactical::TacticalSnapshot& prefire) {
        assert(birth.tick == 21 && prefire.tick == 20);
        return {2, 0, 0};
    }
    void place_land_launches(SpacePopulation&, const tactical::TacticalSnapshot&, const tactical::TacticalSnapshot&,
                             double, std::span<sim::RenderInstance>);
};
__OFFSET__
__PLACE__
int main() {
    SpacePopulation population;
    const SpacePopulation::ProjectileShift shifts[]{{0, {3, -4, 5}}, {1, {7, 8, 9}}};
    sim::RenderInstance pieces[]{{7}, {8}, {9}};
    pieces[2].fixed_transform.rows[0][3] = Fixed::from_raw(10);
    population.shift_live_projectiles(shifts, pieces);
    const auto& root = population.live_transforms_[0]->rows;
    assert(root[0][3].raw() == 3 && root[1][3].raw() == -4 && root[2][3].raw() == 5);
    assert(population.live_transforms_[1] == Mat3x4{} && pieces[1].fixed_transform == Mat3x4{});
    const auto& mesh = pieces[0].fixed_transform.rows;
    assert(mesh[0][3].raw() == 3 && mesh[1][3].raw() == 5 && mesh[2][3].raw() == 4);
    assert(pieces[2].fixed_transform.rows[0][3].raw() == 13);
    BattleEffects effects;
    const tactical::Projectile launch[]{{8, {10, 0, 0}, {}}}, step[]{{8, {30, 0, 0}, Fixed::from_raw(20)}};
    const tactical::TacticalSnapshot frames[]{{20, {}}, {21, launch}, {22, step}};
    const auto snapshot_at = [&](std::uint64_t t) { return &frames[t-20]; };
    const auto trail = [&](double tick) -> std::optional<float> {
        const std::optional<std::uint64_t> projectile{8};
        const auto visibility = effects.projectile_visibility_.find(*projectile);
__TRAIL__
        return pose->position[0];
    };
    const auto present = [&](int index, double alpha, int unshifted, int expected) {
        // The renderer supplies fresh interpolated transforms on each pass.
        auto& root_x = population.live_transforms_[0]->rows[0][3];
        auto& mesh_x = pieces[0].fixed_transform.rows[0][3];
        root_x = mesh_x = Fixed::from_raw(unshifted);
        effects.place_land_launches(population, frames[index], frames[index+1], alpha, pieces);
        assert(root_x.raw() == expected && mesh_x.raw() == expected);
        assert(trail(20.0 + index + alpha) == static_cast<float>(expected));
    };
    present(0, 0.5, 10, 2);
    present(1, 0.0, 10, 2);
    present(1, 0.5, 20, 16);
    present(1, 0.75, 25, 23);
    effects.projectile_visibility_.at(8) = {};
    present(1, 0.5, 20, 20);
}
'''
        self.run_fixture(harness.replace('__SHIFT__', shift).replace('__OFFSET__', offset)
                         .replace('__PLACE__', place).replace('__TRAIL__', trail))

    def test_fog_delay_and_ended_flights_do_not_request_slots(self):
        source = (ROOT / 'apps/viewer/src/battle_effects_projectiles.cpp').read_text()
        start = source.index('    for (auto& [name, pool] : model_pools_) pool.flights.clear();', source.index('void BattleEffects::pose_projectile_models'))
        end = source.index('    auto& ids = model_flight_ids_;', start)
        draw = function(source, 'bool BattleEffects::draw_flying_projectiles(')
        draw_start = draw[draw.index('    const auto earlier ='):draw.index('        const V now =')]
        draw_end = draw[draw.index('    live::retain_flying_projectiles('):draw.rindex('}')]
        header = (ROOT / 'include/eawr/presentation/live/projectiles.hpp').read_text()
        retain = function(header, 'template <class State>\nvoid retain_flying_projectiles(std::map<')
        assign = source.index('        for (std::size_t index = 0; index < slots.size();', end)
        interpolate = source.index('            auto pose = live::interpolate_projectile(', assign)
        publish = source.index('            if (!pose) continue;', interpolate)
        finish = source.index('\n        }\n    }\n    std::sort(modelled_now_', publish)
        history = function(source, 'void BattleEffects::record_projectile_pose(').replace('BattleEffects::', '')
        effects = (ROOT / 'apps/viewer/src/battle_effects.hpp').read_text()
        end_samples = effects.index('model_emitter_samples_;') + len('model_emitter_samples_;')
        samples = effects[effects.index('    struct EmitterSample final {'):end_samples]
        read_opacity = function(source, 'float BattleEffects::projectile_model_opacity(').replace('BattleEffects::', '').replace(') const {', ') {')
        read_birth = function(source, 'std::optional<std::pair<double, std::uint64_t>> BattleEffects::projectile_model_birth(').replace('BattleEffects::', '')
        reset = source[source.index('    posed_ships_.clear();') + len('    posed_ships_.clear();'):source.index('    if (released_', source.index('    posed_ships_.clear();'))]
        frame = (ROOT / 'apps/viewer/src/live_session_frame.cpp').read_text()
        opacity = frame.index('        for (const auto& model : projectile_models_->posed_model_ships())')
        flight_look = function(source, 'const BattleEffects::ProjectileLook* BattleEffects::flight_look(').replace('BattleEffects::', '').replace(') const {', ') {')
        self.run_fixture(ELIGIBILITY.replace('__LOOP__', source[start:end]).replace('__RETAIN__', retain)
                         .replace('__PRESENTED__', function(header, 'class PresentedFlights final {') + ';')
                         .replace('__FLIGHT_LOOK__', flight_look)
                         .replace('__ASSIGN__', source[assign:interpolate])
                         .replace('__PUBLISH__', source[publish:finish] + '\n        }')
                         .replace('__HISTORY__', history)
                         .replace('__SAMPLES__', samples).replace('__RESET__', reset)
                         .replace('__READ_OPACITY__', read_opacity).replace('__READ_BIRTH__', read_birth)
                         .replace('__OPACITY__', frame[opacity:frame.index(';', opacity)+1])
                         .replace('__DRAW_START__', draw_start).replace('__DRAW_END__', draw_end))

    def test_backend_budget_failure_rollback_and_33_shared_proxies(self):
        toolchain = select_toolchain()
        if toolchain is None:
            if os.name == 'nt':
                self.fail('Windows contract requires the native MSVC fixture toolchain')
            self.skipTest('requires C++ compiler')
        source = (ROOT / 'src/presentation/godot/renderer_instances.cpp').read_text()
        harness = Path(__file__).with_name('projectile_proxy_harness.hpp').read_text()
        harness = harness.replace('__FUNCTIONS__', '\n'.join(function(source, signature) for signature in (
            'bool GodotRenderer::set_proxy_budget(', 'ResourceBudgetSnapshot GodotRenderer::proxy_budget(',
            'bool GodotRenderer::Impl::skeleton_free_piece(',
            'void GodotRenderer::Impl::bind_instance_skin(',
            'GodotRenderer::ProxyResult GodotRenderer::reserve_proxy_instances(',
            'void GodotRenderer::Impl::forget_instance_pose(',
            'GodotRenderer::Impl::InstanceMap::iterator GodotRenderer::Impl::remove_instance(')))
        # Includes resolve to the production accounting interface, not copies.
        self.run_fixture(harness)


if __name__ == '__main__':
    unittest.main()
