#include "eawr/presentation/particles/map_effect_plan.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace eawr;
using namespace eawr::presentation::particles;
using sim::math::Fixed;
using sim::math::Mat3x4;

void expect(bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

Fixed integer(int value) { return Fixed::from_raw(static_cast<std::int64_t>(value) * Fixed::scale); }
Mat3x4 translated(int x, int y, int z) {
    auto matrix = sim::math::identity_matrix();
    matrix.rows[0][3] = integer(x);
    matrix.rows[1][3] = integer(y);
    matrix.rows[2][3] = integer(z);
    return matrix;
}

struct Fixture {
    assets::Model model;
    scene::Placement placement;
    std::vector<std::optional<Mat3x4>> frames;
    std::vector<EffectEvidence> effects;

    Fixture(std::initializer_list<std::string> names) {
        model.source.logical_path = "data/art/models/host.alo";
        model.source.source_id = "archive:unit-test";
        model.bones.push_back(assets::Bone{});
        frames.push_back(translated(2, 3, 4));
        placement.map_logical_path = "data/art/maps/test.ted";
        placement.scene_ordinal = 17;
        placement.record_ordinal = 23;
        placement.model_path = model.source.logical_path;
        placement.model_provenance = {"Model_Name", "HostObject", "data/xml/objects.xml", 42};
        scene::Transform transform;
        transform.matrix = translated(10, 20, 30);
        placement.transform = transform;
        for (const auto& name : names) add(name);
    }

    void add(const std::string& name, const std::size_t requested = 3,
             const std::size_t limit = std::numeric_limits<std::size_t>::max()) {
        model.proxies.push_back({name, 0, true, false});
        placement.effects.push_back({name, "data/art/models/" + name + ".alo", 0, false});
        effects.push_back(limited_effect_evidence(EffectKind::particle, requested, limit));
    }

    std::vector<std::uint8_t> hardpoint_hidden;
    std::vector<std::uint8_t> code_shown;

    MapEffectPlan run(std::size_t budget = 100, std::uint64_t seed = 99,
                      std::optional<std::uint32_t> alt = 0,
                      std::optional<std::uint32_t> lod = 0,
                      VisibilityEvidence visibility = VisibilityEvidence::bind_pose) {
        const MapEffectPlacementInput input{&model, &placement, frames, effects, visibility, alt, lod,
                                            hardpoint_hidden, code_shown};
        return plan_map_effects(std::span(&input, 1), seed, budget);
    }
};

void variants() {
    Fixture f{"Smoke_ALT0_LOD0", "Smoke_ALT1_LOD0", "Smoke_ALT0_LOD1", "Smoke"};
    auto p = f.run();
    expect(p.records.size() == 4 && p.allocated_capacity == 6, "source order and mutually exclusive variants");
    expect(p.records[0].status == MapEffectStatus::admitted && p.records[1].cause == MapEffectCause::alt_mismatch
        && p.records[2].cause == MapEffectCause::lod_mismatch && p.records[3].status == MapEffectStatus::admitted,
        "explicit ALT/LOD selection");
    expect(f.run(100, 99, std::nullopt).records[0].cause == MapEffectCause::missing_alt_selection,
        "ALT cannot be inferred from a resolved filename");
    expect(f.run(100, 99, 0, std::nullopt).records[0].cause == MapEffectCause::missing_lod_selection,
        "LOD cannot be inferred");
    f.model.proxies[0].name = "Smoke_ALTx";
    expect(f.run().records[0].cause == MapEffectCause::reference_mismatch, "reference mismatch explicit");
    f.placement.effects[0].proxy_name = "Smoke_ALTx";
    expect(f.run().records[0].cause == MapEffectCause::malformed_variant_tag, "malformed ALT explicit");
}

void visibility_and_resolution() {
    Fixture f{"Smoke", "Smoke", "Smoke", "Smoke"};
    f.model.proxies[0].visible = false;
    f.model.proxies[1].bone = 1;
    f.placement.effects[1].bone = 1;
    f.model.bones.push_back(assets::Bone{});
    f.model.bones[1].visible = false;
    f.placement.effects[2].resolved.clear();
    f.effects[3].kind = EffectKind::non_particle;
    auto p = f.run();
    expect(p.records[0].cause == MapEffectCause::hidden_proxy && p.records[1].cause == MapEffectCause::hidden_bone,
        "initial visibility decisions");
    expect(p.records[2].status == MapEffectStatus::unresolved && p.records[2].cause == MapEffectCause::unresolved_reference,
        "unresolved effect is retained");
    expect(p.records[3].cause == MapEffectCause::non_particle_reference, "nonparticle path is unsupported");
    expect(f.run(100, 99, 0, 0, VisibilityEvidence::unknown).records[0].cause == MapEffectCause::unknown_visibility,
        "unknown dynamic visibility is unsupported");
    f.effects[3].kind = EffectKind::unknown;
    expect(f.run().records[3].cause == MapEffectCause::unknown_effect_kind, "unknown classification unresolved");
}

// #136: a damage emitter of an intact hardpoint is hidden, neither admitted
// nor charged to the budget; an authored-hidden proxy keeps its own cause.
void hardpoint_states() {
    Fixture f{"Damage", "Damage", "Engine"};
    f.hardpoint_hidden = {1, 1};
    f.model.proxies[1].visible = false;
    auto p = f.run();
    expect(p.records.size() == 3 && p.records[0].status == MapEffectStatus::hidden
        && p.records[0].cause == MapEffectCause::hardpoint_state, "intact hardpoint hides its emitter");
    expect(p.records[1].cause == MapEffectCause::hidden_proxy, "authored hidden proxy keeps its cause");
    expect(p.records[2].status == MapEffectStatus::admitted && p.allocated_capacity == 3,
        "a proxy past the mask is admitted; hidden emitters take no capacity");
    f.hardpoint_hidden = {0, 0, 0};
    expect(f.run().records[0].status == MapEffectStatus::admitted, "a destroyed hardpoint's emitter is admitted");
}

// IS-09: a proxy whose type the code shows (an ion stun's) runs although authored hidden; a
// hidden bone and a hardpoint's state still hide it.
void code_shown_proxies() {
    Fixture f{"pi_Elec", "pi_Elec", "pi_Elec"};
    for (auto& proxy : f.model.proxies) proxy.visible = false;
    expect(f.run().records[0].cause == MapEffectCause::hidden_proxy, "authored hidden without the code flag");
    f.code_shown = {1, 1};
    f.hardpoint_hidden = {0, 1};
    auto p = f.run();
    expect(p.records[0].status == MapEffectStatus::admitted, "the code shows an authored-hidden proxy");
    expect(p.records[1].cause == MapEffectCause::hardpoint_state, "a hardpoint's state still hides it");
    expect(p.records[2].cause == MapEffectCause::hidden_proxy, "a proxy past the mask keeps its authored flag");
}

void identity_frames_budget_seed() {
    Fixture f{"Smoke", "Smoke", "Smoke"};
    f.placement.effects[1].alternate_suffix_removed = true;
    auto p = f.run(6);
    expect(p.records.size() == 3 && p.records[0].proxy_ordinal == 0 && p.records[1].proxy_ordinal == 1
        && p.records[2].proxy_ordinal == 2, "duplicate names retain original ordinals");
    expect(p.records[0].map_logical_path == "data/art/maps/test.ted" && p.records[0].record_ordinal == 23
        && p.records[0].model_logical_path == "data/art/models/host.alo"
        && p.records[0].model_source.source_id == "archive:unit-test"
        && p.records[0].model_provenance.logical_path == "data/xml/objects.xml"
        && p.records[1].alternate_suffix_removed, "source paths and provenance retained");
    expect(p.records[0].emitter_frame && p.records[0].emitter_frame->rows[0][3] == integer(12)
        && p.records[0].emitter_frame->rows[1][3] == integer(23)
        && p.records[0].emitter_frame->rows[2][3] == integer(34), "fixed placement plus proxy frame");
    expect(p.allocated_capacity == 6 && p.records[2].cause == MapEffectCause::capacity_exhausted
        && p.records[2].capacity == 0, "aggregate budget bounded in source order");
    auto repeat = f.run(6);
    expect(repeat.records[0].seed == p.records[0].seed && repeat.records[1].seed == p.records[1].seed
        && repeat.records[0].seed != p.records[1].seed && repeat.records[0].seed != f.run(6, 100).records[0].seed,
        "per-effect seeds are deterministic and ordinal-specific");
    f.placement.scene_ordinal = std::numeric_limits<std::uint64_t>::max();
    auto extreme = f.run(6, std::numeric_limits<std::uint64_t>::max());
    expect(extreme.records[0].seed != 0
        && extreme.records[0].seed == f.run(6, std::numeric_limits<std::uint64_t>::max()).records[0].seed,
        "maximal seed and ordinal are deterministic without signed overflow");
    f.effects[0].requested_capacity = 0;
    expect(f.run().records[0].cause == MapEffectCause::zero_capacity, "zero capacity never implies a default");
    f.effects[0].requested_capacity = 3;
    f.frames.clear();
    expect(f.run().records[0].cause == MapEffectCause::missing_frame, "missing bone frame diagnosed");
    f.frames.push_back(translated(2, 3, 4));
    f.model.proxies[0].bone = 2;
    f.placement.effects[0].bone = 2;
    expect(f.run().records[0].cause == MapEffectCause::missing_bone, "missing proxy bone diagnosed");
    f.model.proxies[0].bone = 0;
    f.placement.effects[0].bone = 0;
    f.placement.transform->matrix.rows[0][3] = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    expect(f.run().records[0].cause == MapEffectCause::frame_overflow, "fixed composition overflow diagnosed");
}
void attached_model_frame() {
    Fixture f{"Pulse"};
    // A rotated, scaled attachment bone in the owner's model space, rather than the hull origin.
    auto& attachment = f.placement.transform->matrix;
    attachment = translated(10, 20, 30);
    attachment.rows[0][0] = integer(0);
    attachment.rows[0][1] = integer(-2);
    attachment.rows[1][0] = integer(2);
    attachment.rows[1][1] = integer(0);
    attachment.rows[2][2] = integer(2);
    const auto p = f.run();
    expect(p.records[0].status == MapEffectStatus::admitted && p.records[0].emitter_frame,
        "attached-model pulse is admitted at its proxy bone");
    const auto& local = *p.records[0].emitter_frame;
    expect(local.rows[0][3] == integer(4) && local.rows[1][3] == integer(24)
        && local.rows[2][3] == integer(38), "attachment rotation and scale reach the proxy origin");
    const auto world = sim::math::compose(translated(100, -200, 300), local);
    expect(world && world.value().rows[0][3] == integer(104)
        && world.value().rows[1][3] == integer(-176) && world.value().rows[2][3] == integer(338),
        "live ship placement composes with attachment and proxy frames");
    f.model.proxies[0].visible = false;
    expect(f.run().records[0].cause == MapEffectCause::hidden_proxy,
        "attached model retains its authored proxy visibility");
    f.code_shown = {1};
    expect(f.run().records[0].status == MapEffectStatus::admitted,
        "recursive emitter-type visibility can show an attached proxy");
}

// #12302: a land map plans with what its points ask for. The viewer passes the protection limits; here they are small.
// The sizes the viewer uses: the request of the effect's own data and the budget of a land map with the default share of
// 8192 for its own placements. Either former rule fails here: at least 256 per effect, or 8192 for all of them.
void land_map_draws_every_point() {
    EmitterDefinition lamp;
    lamp.creator_id = 34; lamp.particles_per_interval = 1; lamp.spawn_interval = 1.0F; lamp.stop_time = 0.0F; lamp.lifetime = 1.0F;
    EmitterDefinition smoke = lamp;
    smoke.particles_per_interval = 100; smoke.lifetime = 3.0F;
    SystemDefinition light, chimney;
    light.emitters = {lamp};
    chimney.emitters = {smoke};
    const std::size_t small = authored_request(light), large = authored_request(chimney);
    expect(small < 10 && large > 300 && large < 500, "the two effects ask for what they keep alive");
    Fixture f{};
    for (int point = 0; point < 60; ++point) f.add("Light", small, map_effect_particle_limit);
    for (int point = 0; point < 40; ++point) f.add("Chimney", large, map_effect_particle_limit);
    const auto p = f.run(land_attached_budget(8192, 0, false));
    expect(p.records.size() == 100 && p.allocated_capacity == 60 * small + 40 * large && p.allocated_capacity > 8192,
        "a land map draws more than 32 points and more than 8192 particles");
    for (const auto& record : p.records)
        expect(record.status == MapEffectStatus::admitted && record.authored_capacity == 0, "every point gets what it asks for");
    expect(land_attached_budget(8192, 100, true) == 8092 && land_attached_budget(8192, 9000, true) == 0
        && land_attached_budget(8192, 9000, false) == land_map_particle_limit - 9000, "an explicit total stays a hard control");
    expect(map_effect_budget_notes(p, "data/art/maps/test.ted", "base").empty(), "a map without a loss reports nothing");
}

void points_without_budget_are_reported() {
    // One point too large for what is left does not take the smaller ones behind it along.
    Fixture f{"First", "Huge", "Huge", "Smoke", "Fire", "Steam", "Spark", "Dust", "Last"};
    for (std::size_t index = 1; index < 8; ++index) f.effects[index].requested_capacity = 50;
    const auto p = f.run(6);
    expect(p.records.front().status == MapEffectStatus::admitted && p.records.back().status == MapEffectStatus::admitted
        && p.allocated_capacity == 6, "the points that still fit are drawn");
    const auto notes = map_effect_budget_notes(p, "data/art/maps/test.ted", "a-mod");
    expect(notes.size() == 1, "one note per map and reason, however many points");
    const auto& note = notes.front();
    expect(note.code == "EAWR-LOAD-1242" && note.tag == "particle-budget" && note.layer.mod_id == "a-mod"
        && note.file == "data/art/maps/test.ted" && note.object == note.file, "the note names the map and its layer");
    expect(note.classification == core::LoadCategory::unknown_degrade && note.action == core::LoadAction::skipped_placement
        && note.phase == core::LoadPhase::load, "a warning about skipped placements");
    expect(note.authored_value == "7 effect points"
        && note.message == "7 effect points of the map: not drawn, the map's particle budget is used up"
                           " (Huge, Smoke, Fire, Steam, Spark)", "the count and the first five different names");
}

void protection_limits() {
    const auto kept = limited_effect_evidence(EffectKind::particle, 65536, 65536);
    expect(kept.requested_capacity == 65536 && kept.authored_capacity == 0, "an effect at the limit is not cut");
    Fixture f{};
    f.add("Absurd", std::numeric_limits<std::size_t>::max(), 65536);
    f.add("Absurd", 65537, 65536);
    f.add("Light", 2, 65536);
    const auto p = f.run(1048576);
    expect(p.records[0].status == MapEffectStatus::admitted && p.records[0].capacity == 65536
        && p.records[0].authored_capacity == std::numeric_limits<std::size_t>::max() && p.records[1].capacity == 65536
        && p.records[2].capacity == 2 && p.allocated_capacity == 131074, "an absurd effect gets the limit, not its request");
    const auto notes = map_effect_budget_notes(p, "data/art/maps/test.ted", {});
    expect(notes.size() == 1 && notes[0].tag == "particle-limit" && notes[0].layer.mod_id == "stock"
        && notes[0].message == "2 effect points of the map: drawn with fewer particles than the effect asks for (Absurd)",
        "the cut is reported, and a point that got its request is not");
    expect(notes[0].action == core::LoadAction::clamped, "an effect with fewer particles is drawn, not skipped");
    // Both protections at once: the reasons stay apart.
    const auto both = map_effect_budget_notes(f.run(65536), "data/art/maps/test.ted", {});
    expect(both.size() == 2 && both[0].tag == "particle-budget" && both[0].authored_value == "2 effect points"
        && both[1].tag == "particle-limit" && both[1].authored_value == "1 effect point", "one note per reason");
}

void reported_points_name_their_reason() {
    expect(!map_effect_points_note("map.ted", "base", {"unprepared", "not drawn", {}}), "no point, no note");
    const auto note = map_effect_points_note("map.ted", "base", {"unprepared", "not drawn", {"Smoke"}});
    expect(note && note->tag == "unprepared" && note->effective_value == "not drawn"
        && note->message == "1 effect point of the map: not drawn (Smoke)" && note->action == core::LoadAction::skipped_placement,
        "a single point reads as one");
    const auto models = map_effect_points_note("map.ted", "base",
        {"missing-model", "not drawn", {"Rock", "Rock"}, core::LoadAction::skipped_placement, "object"});
    expect(models && models->message == "2 objects of the map: not drawn (Rock)", "a missing model is not called an effect");
}
} // namespace

int main() {
    land_map_draws_every_point();
    points_without_budget_are_reported();
    protection_limits();
    reported_points_name_their_reason();
    variants();
    visibility_and_resolution();
    hardpoint_states();
    code_shown_proxies();
    identity_frames_budget_seed();
    attached_model_frame();
    std::cout << "map effect plan contracts passed\n";
}
