"""Ships of one type that share a build: the production steps around it, against engine-free stand-ins."""
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, fixture_directory, select_toolchain

ARRIVALS = 'apps/viewer/src/space_populate_arrivals.cpp'


def read(path):
    return (ROOT / path).read_text(encoding='utf-8')


def cut(path, first, end):
    """The production lines from `first` up to `end`, each named by text that starts there once."""
    source = read(path)
    if source.count(first) != 1:
        raise AssertionError(f'{path}: {source.count(first)} places for {first!r}')
    start = source.index(first)
    return source[start:source.index(end, start + len(first))]


def function(path, signature):
    source = read(path)
    start = source.index(signature)
    return source[start:source.index('\n}', source.index('{', start)) + 2]


HARNESS = r'''
#include "eawr/sim/math/geometry.hpp"
#include "eawr/core/result.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#define CHECK(condition) do { if (!(condition)) { std::printf("line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

namespace core { using eawr::core::Result; }
namespace core::load_profile {
enum class Phase { compose_hardpoints };
struct Scope { explicit Scope(Phase) {} };
}
namespace sim {
using EntityId = std::uint64_t; using AssetId = std::uint64_t;
namespace math = eawr::sim::math;
namespace tactical { enum class BattleDomain { space, land }; }
struct RenderInstance { EntityId entity_id{}; AssetId asset_id{}; };
}
namespace render_categories { enum class HullPart { unclassified }; }
namespace particles {
struct StepExecutor {
    virtual ~StepExecutor() = default;
    virtual bool run(std::size_t, const std::function<void(std::size_t)>&) const = 0;
};
}
namespace space {
template<class Visible>
__VISIBILITY__
}
namespace presentation::ui {
std::optional<std::uint32_t> admitted_alternate(std::optional<std::uint32_t> picked, std::optional<std::uint32_t> highest) {
    return picked && highest && *picked <= *highest ? picked : std::nullopt;
}
std::optional<std::uint32_t> construction_alternate(int, std::optional<std::uint32_t>) { return std::nullopt; }
}
struct MenuTimeline { static void mark(const char*) {} };
struct FrameTimer { explicit FrameTimer(double*) {} };
using TeamColour = std::optional<std::array<std::uint8_t, 3>>;
using Fixed = eawr::sim::math::Fixed;
using Matrix = eawr::sim::math::Mat3x4;
struct SurfaceUpload { sim::AssetId renderer_asset{}; };
template<class Vector> void reserve_geometric(Vector& values, std::size_t wanted) {
    if (wanted > values.capacity()) values.reserve(std::max(wanted, values.capacity() * 2));
}
template<class T> std::int64_t source_to_render(const T& matrix) { return matrix.rows[2][3].raw(); }
Matrix at(std::int64_t x, std::int64_t z, std::int64_t scale) {
    Matrix matrix{};
    for (std::size_t axis = 0; axis < 3; ++axis) matrix.rows[axis][axis] = Fixed::from_raw(scale * Fixed::scale);
    matrix.rows[0][3] = Fixed::from_raw(x * Fixed::scale);
    matrix.rows[2][3] = Fixed::from_raw(z);
    return matrix;
}

struct PlacedShip {
    std::string object_id;
    struct { float x{}, y{}, z{}; } position;
    float yaw_degrees{};
    TeamColour team_colour{};
    sim::EntityId live_entity{};
    bool construction{}, placement_preview{}, ability_proxy_owner{}, projectile_slot{}, stealth_shell{}, defend_shell{}, land_motion{};
    std::optional<int> colour_record{};
};
namespace scene {
enum class HardpointState : std::uint8_t { intact, damaged, destroyed };
struct HardpointArt { bool attached_model{}, damage_decal{}, damage_particles{}; };
__HARDPOINT_ART__
struct Transform { Matrix matrix{}; };
struct Placement {
    std::uint64_t scene_ordinal{}; sim::EntityId entity_id{}; std::uint32_t record_ordinal{};
    std::string object_id; std::optional<Transform> transform; TeamColour team_colour{}; std::string team_colour_status;
};
struct HardpointAttachment { std::string hardpoint, model, bone, attached_model; };
bool ieq(const std::string& left, const std::string& right) { return left == right; }
__CLOAK_HARDPOINT__
struct SpacePlacementDecision {
    std::uint64_t scene_ordinal{}; std::vector<HardpointAttachment> hardpoints; std::vector<std::string> missing;
};
struct Scene { std::vector<Placement> placements; };
const PlacedShip& live_source(const PlacedShip& ship) { return ship; }
// The model scale is 2, as a type's Scale_Factor gives it; `z` is in raw fixed units.
std::optional<Transform> transform_at(const Placement&, const PlacedShip& ship) {
    return Transform{at(static_cast<std::int64_t>(ship.position.x), static_cast<std::int64_t>(ship.position.z), 2)};
}
}
using scene::live_source;

struct ComposeContext {};
using Step = std::function<bool()>;
struct SpacePopulation {
    struct HardpointGate {
        enum class Art : std::uint8_t { attached_model, damage_decal, engine_particle };
        std::size_t decision{}, hardpoint{}; Art art{Art::attached_model}; std::optional<std::uint32_t> bone{};
    };
    struct GatedInstance {
        sim::RenderInstance instance; std::int64_t render{}; std::optional<HardpointGate> gate; std::optional<std::size_t> live;
        std::optional<std::uint32_t> alternate; std::optional<bool> blast_charged; TeamColour colour{};
        std::optional<std::uint32_t> model_mesh{}; bool shield{}, cloak{}, cloak_hidden{}, cloak_shown{};
        std::optional<bool> dome_upgraded{};
    };
    struct TurretBinding { int pose{}; std::optional<int> applied; std::optional<std::size_t> attachment_bone{}; };
    struct LivePose {
        std::size_t ship{}; std::vector<scene::HardpointState> hardpoints;
        std::optional<std::uint32_t> damage_alternate; std::optional<int> construction_hull;
    };
    struct ComposeBatch {
__BATCH__
        std::vector<int> unuploaded_bounds;
        struct Ahead { struct Readers {}; std::unique_ptr<Readers> readers; void close(std::size_t) {} };
        std::unique_ptr<Ahead> models_ahead;
        std::optional<std::pair<std::size_t, std::size_t>> debug_piece_range;
        struct AttachmentSurface { const SurfaceUpload* upload{}; bool colorizable{}; };
    };
    struct Options { std::vector<PlacedShip> placed_ships; bool share_ship_builds{true}, debug_ship{}; } options_;
    std::optional<scene::Scene> scene_{scene::Scene{}};
    std::vector<scene::SpacePlacementDecision> decisions_;
    std::size_t map_placements_{};
    std::vector<std::optional<std::size_t>> live_decisions_, live_alternate_counts_;
    std::vector<std::uint8_t> live_models_, live_damage_stages_, live_has_alternates_, live_effect_alternates_, live_stealth_, live_defend_,
        live_blast_charged_, live_blast_charging_, live_shown_, live_alternate_fell_;
    std::vector<std::uint32_t> live_alternates_;
    std::vector<bool> backdrop_ships_;
    std::vector<int> live_mesh_names_;
    std::vector<std::set<std::uint32_t>> live_script_hidden_meshes_;
    std::vector<std::map<std::uint32_t, TurretBinding>> hardpoint_turret_bindings_;
    std::vector<std::optional<TurretBinding>> parent_hardpoint_turret_bindings_;
    std::vector<std::vector<scene::HardpointState>> hardpoint_states_;
    std::vector<GatedInstance> pieces_;
    std::vector<sim::RenderInstance> instances_;
    std::vector<std::size_t> frame_pieces_;
    std::vector<std::uint8_t> piece_visibility_, piece_counts_;
    std::map<std::string, int> blast_meshes_shown_;
    struct { std::vector<std::vector<std::size_t>> rows; const std::vector<std::size_t>& pieces(std::size_t ship) const { return rows[ship]; } } piece_index_;
    struct { std::set<std::pair<std::size_t, std::size_t>> values; void clear() { values.clear(); }
        void mark(std::size_t a, std::size_t b) { values.emplace(a, b); } std::size_t count() const { return values.size(); } } attachment_marks_;
    bool trace_frames_{};
    double refresh_ms_{};
    std::uint64_t instance_count_{}, attachments_drawn_{}, base_shield_domes_shown_{}, shield_shells_shown_{}, stealth_shells_shown_{};
    unsigned hull_builds{}, attachment_builds{};
    bool frame_missing{};                       // the model has no such bind frame at any pose
    Matrix frame_of_gun{at(3, 0, 1)};
    std::map<int, SurfaceUpload> uploads_{{0, {100}}, {1, {101}}, {2, {102}}, {3, {103}}};

    sim::tactical::BattleDomain domain() const { return sim::tactical::BattleDomain::space; }
    std::uint32_t live_highest_alternate(std::size_t) const { return 1; }
    bool attached_art_shown(const GatedInstance&) const { return true; }
    void log_unknown_shaders(const scene::Placement&) {}
    void gather_frame_pieces() { frame_pieces_.resize(pieces_.size()); for (std::size_t i = 0; i < pieces_.size(); ++i) frame_pieces_[i] = i; }
    std::map<std::size_t, bool> live_domes_;
    void refresh_instances(const particles::StepExecutor* workers = nullptr, bool pieces_gathered = false);
    void reuse_attachments(std::size_t ship, std::size_t source);
    bool switched_off_by_cloak(const GatedInstance& piece, bool cloaked) const;
    void size_slots() {
        const auto n = options_.placed_ships.size();
        live_decisions_.resize(n); live_alternate_counts_.resize(n); live_models_.resize(n); live_damage_stages_.resize(n);
        live_has_alternates_.resize(n); live_effect_alternates_.resize(n); live_stealth_.resize(n); live_defend_.resize(n);
        live_blast_charged_.resize(n); live_blast_charging_.resize(n); live_shown_.assign(n, 1); live_alternate_fell_.resize(n);
        live_alternates_.resize(n); backdrop_ships_.resize(n); live_mesh_names_.resize(n); live_script_hidden_meshes_.resize(n);
        hardpoint_turret_bindings_.resize(n); parent_hardpoint_turret_bindings_.resize(n);
    }

    bool classify_arrival(const std::size_t ship_index, ComposeBatch* initial) {
        const PlacedShip& ship = options_.placed_ships[ship_index];
        const bool live = true;
__TAKE_BUILD__
        // The full path of a first ship.
        scene::Placement placed;
        placed.scene_ordinal = scene_->placements.size();
        placed.entity_id = placed.scene_ordinal + 1;
        placed.object_id = ship.object_id;
        placed.transform = scene::transform_at(placed, ship);
        placed.team_colour = ship.team_colour;
        placed.team_colour_status = "live_session_owner";
        scene_->placements.push_back(placed);
        scene::SpacePlacementDecision decision;
        decision.scene_ordinal = placed.scene_ordinal;
        decision.hardpoints = {{"HP_Gun", "gun", "HP_Bone", {}}};
        live_models_[ship_index] = live_damage_stages_[ship_index] = live_has_alternates_[ship_index] = 1;
        live_alternate_counts_[ship_index] = 2;
        live_decisions_[ship_index] = decisions_.size();
__KEEP_BUILD__
        decisions_.push_back(std::move(decision));
        return true;
    }

    // Two damage stages of the hull and the decal of its gun.
    void compose_hull(ComposeBatch& batch, std::size_t decision, std::size_t ship, const Matrix& root, const TeamColour& colour) {
        ++hull_builds;
        for (std::uint32_t stage = 0; stage < 2; ++stage) {
            typename ComposeBatch::Piece piece;
            piece.upload = &uploads_.at(static_cast<int>(stage)); piece.source = root; piece.live = ship;
            piece.alternate = stage; piece.colour = colour; piece.colorizable = true;
            batch.pieces.push_back(piece);
        }
        typename ComposeBatch::Piece decal;
        decal.upload = &uploads_.at(2); decal.source = root; decal.live = ship;
        decal.gate = HardpointGate{decision, 0, HardpointGate::Art::damage_decal, std::nullopt};
        batch.pieces.push_back(decal);
    }

    void compose_hardpoint_pieces(ComposeContext&, ComposeBatch& batch, scene::SpacePlacementDecision& decision, std::size_t decision_index,
        const scene::Placement& placement, const int*, const std::optional<std::size_t>& live_ship, const TeamColour& colour,
        bool cloak_ship, std::size_t first_hardpoint, std::size_t end_hardpoint) {
        auto& pieces = batch.pieces;
        for (std::size_t hardpoint_index = first_hardpoint; hardpoint_index < end_hardpoint; ++hardpoint_index) {
            ++attachment_builds;
            const auto& hardpoint = decision.hardpoints[hardpoint_index];
            const std::string who = "hardpoint " + hardpoint.hardpoint + ": ";
            const std::size_t attachment_index = 7;
            const std::string path = "gun.alo";
            std::optional<sim::math::Mat3x4> frame;
            if (!frame_missing) frame = frame_of_gun;
__PLACE_ATTACHMENT__
            hardpoint_turret_bindings_[*live_ship].emplace(static_cast<std::uint32_t>(hardpoint_index), TurretBinding{0, std::nullopt, attachment_index});
__ADD_PIECE__
            add_piece({&uploads_.at(3), true});
        }
    }

    struct Cursor {
        TeamColour colour{}; std::optional<std::size_t> live_ship{}; const int* model{}; std::size_t first_piece{};
        bool cloak_ship{}, drawn{}; ComposeBatch::Layout* layout{};
        std::size_t missing_before{}, bounds_before{}, attachment_issues{}, placement_issues{};
    };
    struct Owner { ComposeContext context; };
    struct Range { std::shared_ptr<Owner> owner{std::make_shared<Owner>()}; ComposeBatch batch; };

    bool hull_step(const std::shared_ptr<Range>& range, const std::shared_ptr<Cursor>& cursor, const std::size_t decision_index) {
        auto& batch = range->batch;
        auto& pieces = batch.pieces;
        auto& decision = decisions_[decision_index];
        const auto& placement = scene_->placements[decision.scene_ordinal];
        hardpoint_states_[decision_index].assign(decision.hardpoints.size(), scene::HardpointState::intact);
        cursor->colour = placement.team_colour;
        auto& live_ship = cursor->live_ship;
        live_ship = batch.ship_by_decision[decision_index];
        cursor->layout = batch.layout_by_ship[*live_ship];
        cursor->first_piece = pieces.size();
        cursor->drawn = true;
        const auto& colour = cursor->colour;
        cursor->missing_before = decision.missing.size();
        cursor->bounds_before = batch.unuploaded_bounds.size();
__BIND_HULL__
        compose_hull(batch, decision_index, *live_ship, placement.transform->matrix, colour);
        return true;
    }

    std::shared_ptr<Range> compose() {
        size_slots();
        auto range = std::make_shared<Range>();
        range->batch.layout_by_ship.resize(options_.placed_ships.size());
        for (std::size_t ship = 0; ship < options_.placed_ships.size(); ++ship) CHECK(classify_arrival(ship, &range->batch));
        range->batch.index_ships(live_decisions_, decisions_.size());
        hardpoint_states_.resize(decisions_.size());
        for (std::size_t decision_index = 0; decision_index < decisions_.size(); ++decision_index) {
            auto steps = std::make_shared<std::deque<Step>>();
            const auto enqueue = [steps](Step step) { steps->push_back(std::move(step)); };
            auto cursor = std::make_shared<Cursor>();
            CHECK(hull_step(range, cursor, decision_index));
            {
                auto& batch = range->batch;
                auto& decision = decisions_[decision_index];
__KEEP_HULL__
            }
__ATTACHMENT_STEPS__
            while (!steps->empty()) { auto step = std::move(steps->front()); steps->pop_front(); CHECK(step()); }
        }
        piece_index_.rows.assign(options_.placed_ships.size(), {});
        sim::EntityId next = 1;
        for (const auto& piece : range->batch.pieces) {
            piece_index_.rows[*piece.live].push_back(pieces_.size());
            pieces_.push_back({{next++, piece.upload->renderer_asset}, source_to_render(piece.source), piece.gate, piece.live,
                piece.alternate, piece.blast_charged, piece.colour, piece.model_mesh, piece.shield, piece.cloak, piece.cloak_hidden, piece.cloak_shown});
        }
        refresh_instances();
        return range;
    }

    void pose_live(const std::vector<LivePose>& poses) {
        for (const auto& pose : poses) {
            const std::size_t decision = *live_decisions_[pose.ship];
__DAMAGE__
        }
        refresh_instances();
    }

    // What a player sees of one ship: the drawn uploads with their colours, and its turrets.
    using Seen = std::tuple<std::set<std::pair<sim::AssetId, TeamColour>>, std::vector<scene::HardpointState>, std::uint32_t, std::vector<int>>;
    Seen seen(std::size_t ship) const {
        Seen result;
        for (const auto& instance : instances_) for (const auto index : piece_index_.pieces(ship))
            if (pieces_[index].instance.entity_id == instance.entity_id)
                std::get<0>(result).emplace(instance.asset_id, pieces_[index].colour);
        std::get<1>(result) = hardpoint_states_[*live_decisions_[ship]];
        std::get<2>(result) = live_alternates_[ship];
        for (const auto& [slot, turret] : hardpoint_turret_bindings_[ship]) {
            std::get<3>(result).push_back(static_cast<int>(slot)); std::get<3>(result).push_back(turret.pose);
            std::get<3>(result).push_back(turret.applied.value_or(-1));
        }
        return result;
    }
};
__REFRESH__
__REUSE__
__CLOAKED__

const TeamColour red{{200, 20, 20}}, blue{{20, 20, 200}};
PlacedShip ship(const char* type, float x, float z, TeamColour colour) {
    PlacedShip result;
    result.object_id = type; result.position = {x, 0.0F, z}; result.yaw_degrees = x; result.team_colour = colour;
    return result;
}

void one_players_damage_stays_on_its_own_ship(const bool share, const std::size_t hit) {
    using scene::HardpointState;
    SpacePopulation population;
    population.options_.share_ship_builds = share;
    population.options_.placed_ships = {ship("Cruiser", 100, 0, red), ship("Cruiser", -400, 50, blue)};
    static_cast<void>(population.compose());
    CHECK(population.hull_builds == (share ? 1U : 2U) && population.attachment_builds == (share ? 1U : 2U));
    const std::size_t other = 1 - hit;
    const std::array<TeamColour, 2> colours{red, blue};
    using Drawn = std::set<std::pair<sim::AssetId, TeamColour>>;
    for (std::size_t index = 0; index < 2; ++index) {
        const auto whole = population.seen(index);
        CHECK((std::get<0>(whole) == Drawn{{100, colours[index]}, {103, colours[index]}}));
        CHECK((std::get<1>(whole) == std::vector{HardpointState::intact} && std::get<2>(whole) == 0));
        CHECK((std::get<3>(whole) == std::vector<int>{0, 0, -1}));
        CHECK(population.decisions_[*population.live_decisions_[index]].hardpoints[0].attached_model == "gun.alo");
        for (const auto row : population.piece_index_.pieces(index))
            if (const auto& gate = population.pieces_[row].gate) CHECK(gate->decision == *population.live_decisions_[index]);
    }
    CHECK(population.pieces_[population.piece_index_.pieces(0)[3]].render != population.pieces_[population.piece_index_.pieces(1)[3]].render);
    const auto before = population.seen(other);
    // The gun is lost, its decal shows, the hull is at its second stage and the turret had turned.
    auto& turret = population.hardpoint_turret_bindings_[hit].at(0);
    turret.pose = 45; turret.applied = 45;
    population.pose_live({{hit, {HardpointState::destroyed}, 1U, std::nullopt}, {other, {HardpointState::intact}, 0U, std::nullopt}});
    const auto damaged = population.seen(hit);
    CHECK((std::get<0>(damaged) == Drawn{{101, colours[hit]}, {102, TeamColour{}}}));
    CHECK((std::get<1>(damaged) == std::vector{HardpointState::destroyed} && std::get<2>(damaged) == 1));
    CHECK(population.seen(other) == before);
}

// 2^38 along Z at the model scale 2 is just past the signed Q24 range; one raw step lower fits (issue #12764).
void a_pose_that_cannot_hold_an_attachment_does_not_cost_the_others_theirs() {
    SpacePopulation population;
    population.frame_of_gun = at(0, 0, 1);
    population.frame_of_gun.rows[2][3] = Fixed::from_raw(std::int64_t{1} << 62);
    population.options_.placed_ships = {ship("Cruiser", 0, 0, red), ship("Cruiser", 0, -1, blue), ship("Cruiser", 0, 0, red)};
    static_cast<void>(population.compose());
    const auto gun = [&](std::size_t index) { return std::get<0>(population.seen(index)).size() == 2; };
    const auto turrets = [&](std::size_t index) { return population.hardpoint_turret_bindings_[index].size(); };
    const auto issues = [&](std::size_t index) { return population.decisions_[*population.live_decisions_[index]].missing.size(); };
    CHECK(!gun(0) && turrets(0) == 0 && issues(0) == 1);
    CHECK(gun(1) && turrets(1) == 1 && issues(1) == 0);
    CHECK(!gun(2) && turrets(2) == 0 && issues(2) == 1);
    CHECK(population.hull_builds == 1 && population.attachment_builds == 3);
}

void a_frame_the_model_does_not_have_is_missing_for_every_ship_and_looked_for_once() {
    SpacePopulation population;
    population.frame_missing = true;
    population.options_.placed_ships = {ship("Cruiser", 0, 0, red), ship("Cruiser", 9, 9, blue)};
    static_cast<void>(population.compose());
    CHECK(population.attachment_builds == 1);
    CHECK(population.decisions_[0].missing.size() == 1 && population.decisions_[1].missing == population.decisions_[0].missing);
}

int main() {
    for (const bool share : {true, false}) for (const std::size_t hit : {0U, 1U}) one_players_damage_stays_on_its_own_ship(share, hit);
    a_pose_that_cannot_hold_an_attachment_does_not_cost_the_others_theirs();
    a_frame_the_model_does_not_have_is_missing_for_every_ship_and_looked_for_once();
    std::puts("ship builds ok");
}
'''


def production_maths():
    """The fixed-point matrices in one translation unit: the files' own `error` helpers get a name each."""
    return '\n'.join(re.sub(r'(?<![.\w>])error\(', f'{name}_error(', read(f'src/sim/math/{name}.cpp')) for name in ('wide', 'fixed', 'geometry'))


def harness():
    animation = 'apps/viewer/src/space_populate_animation.cpp'
    parts = {
        '__HARDPOINT_ART__': function('src/scene/space_population.cpp', 'HardpointArt hardpoint_art('),
        '__BATCH__': cut(ARRIVALS, '    // Everything drawn: one upload (shared) at one source-basis matrix.',
                         '    std::map<std::size_t, animation::land_treads::Drive> treads;'),
        '__TAKE_BUILD__': cut(ARRIVALS, '    std::optional<ComposeBatch::Appearance> appearance;',
                              '    // A land frame without fog can submit'),
        '__KEEP_BUILD__': cut(ARRIVALS, '    if (appearance) {\n', '    log_unknown_shaders('),
        '__PLACE_ATTACHMENT__': cut(ARRIVALS, '        const auto placed = frame ? sim::math::compose(', '        // WAD-40:'),
        '__ADD_PIECE__': cut(ARRIVALS, '        const auto add_piece = [&](const ComposeBatch::AttachmentSurface& surface) {',
                             '        if (plan) {'),
        '__BIND_HULL__': cut(ARRIVALS, '                if (const auto* layout = cursor->layout; layout && layout->hull_ready',
                             '                {\n'),
        '__KEEP_HULL__': cut(ARRIVALS, '                if (auto* layout = cursor->layout; layout && layout->ship == cursor->live_ship) {\n'
                             '                    layout->first = ', '                {\n'),
        '__ATTACHMENT_STEPS__': cut(ARRIVALS, '            const auto hardpoint_pass = [this, range, cursor, decision_index]',
                                    '        }\n        enqueue([this, range, appending] {'),
        '__DAMAGE__': cut(animation, '        std::optional<std::uint32_t> alternate;\n        if (pose.construction_hull) {',
                          '    }\n    return true;\n}\n\nbool SpacePopulation::compose_live_pieces('),
        '__VISIBILITY__': function('include/eawr/presentation/space/population_index.hpp',
                                   '[[nodiscard]] bool prepare_population_visibility('),
        '__CLOAK_HARDPOINT__': function('src/scene/space_population.cpp', 'bool cloak_hides_hardpoint('),
        '__REUSE__': function('apps/viewer/src/space_populate.cpp', 'void SpacePopulation::reuse_attachments('),
        '__CLOAKED__': function('apps/viewer/src/space_populate.cpp', 'bool SpacePopulation::switched_off_by_cloak('),
        '__REFRESH__': function('apps/viewer/src/space_populate.cpp', 'void SpacePopulation::refresh_instances('),
    }
    text = HARNESS
    for marker, body in parts.items():
        text = text.replace(marker, body)
    return text


class ShipBuilds(unittest.TestCase):
    def test_shared_builds_keep_every_ships_own_state(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        with fixture_directory('eawr-ship-builds-') as directory:
            cpp = directory / 'ship_builds.cpp'
            exe = directory / ('ship_builds.exe' if os.name == 'nt' else 'ship_builds')
            cpp.write_text(production_maths() + harness(), encoding='utf-8')
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include', ROOT / 'src/sim/math'))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('ship builds ok', run.stdout)


if __name__ == '__main__':
    unittest.main()
