#include "scene_test_support.hpp"
#include "eawr/scene/space_population.hpp"
#include "eawr/presentation/camera/story_cinematic.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "../../apps/viewer/src/story_attachment.hpp"

namespace eawr::tests::scene_tests {

namespace {

// #13338 (TSC-06): where a story camera tied to a posed craft stands, its offset turned with the craft.
[[nodiscard]] std::array<double, 3> story_eye(const double yaw, const double pitch, const double roll, const Fixed scale,
                                              const std::array<double, 3>& offset) {
    namespace camera = eawr::presentation::camera;
    eawr::presentation::live::LiveUnitPose pose;
    pose.position = {1000.0, -500.0, 100.0};
    pose.yaw_degrees = yaw;
    pose.pitch_degrees = pitch;
    pose.roll_degrees = roll;
    const auto read = [&](std::uint64_t) -> std::optional<camera::StoryAttachment> {
        camera::StoryAttachment attached;
        attached.position = pose.position;
        attached.transform = eawr::presentation::live::drawn_model_axes(pose, scale);
        expect(attached.transform.has_value(), "TSC-06: a finite pose has a drawn transform");
        return attached;
    };
    const camera::StoryAttachmentReader reader(read);
    camera::StoryKeyInput key;
    key.distance = offset[0]; // without euler the three numbers are the offset itself
    key.pitch = offset[1];
    key.yaw = offset[2];
    key.object = 1;
    key.use_object_rotation = true;
    camera::StoryCinematic cinematic;
    cinematic.start(0.0, {0, 0, 0}, {0, 0, 0});
    cinematic.set_camera_key(0.0, key);
    const auto shown = cinematic.pose(1.0, reader);
    expect(shown.has_value(), "TSC-06: the cinematic has a pose");
    if (!shown) return {};
    return {shown->eye[0] - pose.position[0], shown->eye[1] - pose.position[1], shown->eye[2] - pose.position[2]};
}

void story_attachment_contracts() {
    const auto is = [](const std::array<double, 3>& at, const std::array<double, 3>& wanted) {
        return std::abs(at[0] - wanted[0]) < 0.01 && std::abs(at[1] - wanted[1]) < 0.01 && std::abs(at[2] - wanted[2]) < 0.01;
    };
    const Fixed one = Fixed::from_raw(Fixed::scale), half = Fixed::from_raw(Fixed::scale / 2);
    // Level: the yaw plus the model's quarter turn, and the scale, as before the craft's other angles were read.
    for (const double yaw : {0.0, 30.0, -135.0, 180.0}) {
        const double turn = (yaw + 90.0) * 3.14159265358979323846 / 180.0;
        const double c = std::cos(turn) * 0.5, s = std::sin(turn) * 0.5;
        expect(is(story_eye(yaw, 0.0, 0.0, half, {300.0, -15.0, 145.0}), {c * 300.0 + s * 15.0, s * 300.0 - c * 15.0, 72.5}),
               "TSC-06: a level craft turns the offset by its yaw and the quarter turn alone");
    }
    // The model's -Y is the nose, its +X the left side, its +Z up. At yaw 0 the nose looks along world +X, left is +Y.
    expect(is(story_eye(0.0, 0.0, 90.0, one, {0.0, 0.0, 40.0}), {0.0, -40.0, 0.0}),
           "TSC-06: a camera above a craft that banks by 90 degrees stands at its right side");
    expect(is(story_eye(0.0, 0.0, 90.0, one, {40.0, -10.0, 0.0}), {10.0, 0.0, 40.0}),
           "TSC-06: the bank lifts its left side and leaves the nose where it is");
    expect(is(story_eye(0.0, -90.0, 0.0, one, {0.0, -40.0, 0.0}), {0.0, 0.0, 40.0}),
           "TSC-06: a camera ahead of a craft that climbs straight up stands above it");
    expect(is(story_eye(90.0, -90.0, 0.0, half, {0.0, 0.0, 40.0}), {0.0, -20.0, 0.0}),
           "TSC-06: and one above it stands behind it, turned by the yaw and shortened by the scale");
}

} // namespace

void conversion_contracts() {
    story_attachment_contracts();
    const auto raw = [](const float value) -> std::optional<std::int64_t> {
        auto converted = eawr::scene::fixed_from_binary32(value);
        if (!converted) return std::nullopt;
        return converted.value().raw();
    };
    expect(raw(0.0F) == 0 && raw(-0.0F) == 0, "signed zero canonicalises to raw zero");
    expect(raw(1.0F) == Fixed::scale, "one converts exactly");
    expect(raw(-2.5F) == -5 * (Fixed::scale / 2), "negative halves convert exactly");
    expect(raw(20.0F) == 20 * Fixed::scale, "a TED cell spacing converts exactly");
    expect(raw(std::ldexp(1.0F, -24)) == 1, "one quantum converts to raw one");
    expect(raw(std::ldexp(1.0F, -25)) == 0, "a half quantum ties to even zero");
    expect(raw(std::ldexp(3.0F, -25)) == 2, "one and a half quanta tie to even two");
    expect(raw(-std::ldexp(3.0F, -25)) == -2, "rounding is symmetric for negatives");
    expect(raw(std::ldexp(5.0F, -26)) == 1, "a quantum and a quarter rounds down");
    expect(raw(std::numeric_limits<float>::denorm_min()) == 0, "a subnormal underflows to zero");
    expect(raw(std::ldexp(1.0F, 38)) == (std::int64_t{1} << 62), "2^38 fits");
    const auto code = [](const float value) {
        auto converted = eawr::scene::fixed_from_binary32(value);
        return converted ? std::string{} : converted.error().code;
    };
    expect(code(std::numeric_limits<float>::quiet_NaN()) == eawr::scene::diagnostic_codes::nonfinite, "NaN is rejected");
    expect(code(std::numeric_limits<float>::infinity()) == eawr::scene::diagnostic_codes::nonfinite, "infinity is rejected");
    expect(code(-std::numeric_limits<float>::infinity()) == eawr::scene::diagnostic_codes::nonfinite, "negative infinity is rejected");
    expect(code(std::ldexp(1.0F, 39)) == eawr::scene::diagnostic_codes::overflow, "2^39 overflows the raw range");
    expect(code(std::numeric_limits<float>::max()) == eawr::scene::diagnostic_codes::overflow, "FLT_MAX overflows");

    const Fixed one = Fixed::from_raw(Fixed::scale);
    const Fixed zero = Fixed::from_raw(0);
    // R-ROT-01: even a zero yaw carries the fixed +90 degree model turn, exactly.
    auto turned = eawr::scene::placement_transform(zero, zero, zero, zero, one);
    if (turned) {
        const auto& rows = turned.value().rows;
        expect(rows[0][0].raw() == 0 && rows[1][1].raw() == 0 && rows[0][1].raw() == -Fixed::scale
                   && rows[1][0].raw() == Fixed::scale && rows[2][2] == one,
               "zero yaw is exactly the quarter turn: model +X to +Y, model -Y to +X");
    } else {
        expect(false, "a zero-yaw placement transform builds");
    }
    auto quarter = eawr::scene::placement_transform(one, zero, zero, Fixed::from_raw(90 * Fixed::scale), one);
    if (quarter) {
        const auto& rows = quarter.value().rows;
        // Yaw 90 then the model turn: a half turn about +Z.
        expect(std::llabs(rows[0][1].raw()) < 64 && std::llabs(rows[1][0].raw()) < 64, "yaw 90 leaves no quarter terms");
        expect(std::llabs(rows[0][0].raw() + Fixed::scale) < 64, "yaw 90 maps model +X to -X");
        expect(std::llabs(rows[1][1].raw() + Fixed::scale) < 64, "yaw 90 maps model -Y to +Y, the heading");
        expect(rows[0][3] == one, "translation is carried in the fourth column");
    } else {
        expect(false, "a quarter-turn yaw transform builds");
    }
    // R-ROT-04: the simulation heading is the TED yaw itself (0 along +X), so
    // a model nose on model -Y is drawn along (cos yaw, sin yaw).
    auto heading = eawr::scene::placement_transform(zero, zero, zero, Fixed::from_raw(30 * Fixed::scale), one);
    if (heading) {
        const auto& rows = heading.value().rows;
        const double nose_x = -static_cast<double>(rows[0][1].raw()) / Fixed::scale;
        const double nose_y = -static_cast<double>(rows[1][1].raw()) / Fixed::scale;
        expect(std::abs(nose_x - std::sqrt(3.0) / 2.0) < 1e-5 && std::abs(nose_y - 0.5) < 1e-5,
               "yaw 30 draws a model -Y nose along the simulation heading of 30 degrees");
    } else {
        expect(false, "a yaw-30 placement transform builds");
    }
    auto scaled = eawr::scene::placement_transform(zero, zero, zero, zero, Fixed::from_raw(3 * Fixed::scale / 2));
    expect(scaled && scaled.value().rows[2][2].raw() == 3 * Fixed::scale / 2
               && scaled.value().rows[1][0].raw() == 3 * Fixed::scale / 2,
           "scale is uniform on every axis");
    // #351: a roll turns the model about the heading (its -Y nose): zero roll is the yaw-only
    // form exactly; a -90 roll at yaw 0 keeps the nose on +X and sends the ship's left side
    // (model +X after the quarter turn, source +Y) straight down.
    const Fixed thirty = Fixed::from_raw(30 * Fixed::scale);
    auto unrolled = eawr::scene::placement_transform(one, one, one, thirty, zero, one);
    auto plain = eawr::scene::placement_transform(one, one, one, thirty, one);
    expect(unrolled && plain && unrolled.value() == plain.value(), "a zero roll is exactly the yaw-only transform");
    auto banked = eawr::scene::placement_transform(zero, zero, zero, zero, Fixed::from_raw(-90 * Fixed::scale), one);
    if (banked) {
        const auto& rows = banked.value().rows;
        expect(std::llabs(rows[0][1].raw() + Fixed::scale) < 64 && std::llabs(rows[1][1].raw()) < 64
                   && std::llabs(rows[2][1].raw()) < 64,
               "a roll keeps the model -Y nose on the heading");
        expect(std::llabs(rows[2][0].raw() + Fixed::scale) < 64 && std::llabs(rows[1][0].raw()) < 64,
               "a -90 roll sends the left side (model +X) straight down");
        expect(std::llabs(rows[1][2].raw() - Fixed::scale) < 64, "a -90 roll lays model +Z over to the left");
    } else {
        expect(false, "a rolled placement transform builds");
    }
    // #391: the full triple. A zero pitch is exactly the roll form; a +90 pitch (right-handed
    // about +Y) at yaw 0 tips the model -Y nose from +X straight down, and the quarter-turned
    // model +X (source +Y) stays level. Any triple is a rotation: orthonormal columns.
    auto unpitched = eawr::scene::placement_transform(one, one, one, thirty, zero, thirty, one);
    auto rolled = eawr::scene::placement_transform(one, one, one, thirty, thirty, one);
    expect(unpitched && rolled && unpitched.value() == rolled.value(), "a zero pitch is exactly the roll transform");
    auto pitched = eawr::scene::placement_transform(zero, zero, zero, zero, Fixed::from_raw(90 * Fixed::scale), zero, one);
    if (pitched) {
        const auto& rows = pitched.value().rows;
        expect(std::llabs(rows[2][1].raw() - Fixed::scale) < 64 && std::llabs(rows[0][1].raw()) < 64,
               "a +90 pitch sends model -Y (the nose) to source -Z");
        expect(std::llabs(rows[1][0].raw() - Fixed::scale) < 64, "a +90 pitch keeps model +X on source +Y");
        expect(std::llabs(rows[0][2].raw() - Fixed::scale) < 64, "a +90 pitch lays model +Z onto source +X");
    } else {
        expect(false, "a pitched placement transform builds");
    }
    auto tumbling = eawr::scene::placement_transform(zero, zero, zero, Fixed::from_raw(37 * Fixed::scale),
        Fixed::from_raw(-123 * Fixed::scale), Fixed::from_raw(211 * Fixed::scale), one);
    if (tumbling) {
        const auto& rows = tumbling.value().rows;
        const auto at = [&](const std::size_t row, const std::size_t column) {
            return static_cast<double>(rows[row][column].raw()) / Fixed::scale;
        };
        bool orthonormal = true;
        for (std::size_t a = 0; a < 3; ++a) {
            for (std::size_t b = 0; b < 3; ++b) {
                const double product = at(0, a) * at(0, b) + at(1, a) * at(1, b) + at(2, a) * at(2, b);
                orthonormal = orthonormal && std::abs(product - (a == b ? 1.0 : 0.0)) < 1e-5;
            }
        }
        expect(orthonormal, "a yaw, pitch and roll triple gives orthonormal columns");
    } else {
        expect(false, "a tumbling placement transform builds");
    }
    auto huge = eawr::scene::placement_transform(zero, zero, zero, zero, Fixed::from_raw(std::numeric_limits<std::int64_t>::max()));
    expect(static_cast<bool>(huge) || huge.error().code == eawr::sim::math::diagnostic_codes::overflow,
           "an extreme scale either fits or fails with overflow");
}

void scene_contracts() {
    TempTree tree;
    write_catalog(tree.root);
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "synthetic catalog mounts");
    if (!mounted) return;
    auto loaded = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::eaw);
    expect(static_cast<bool>(loaded), "synthetic catalog loads");
    if (!loaded) return;
    const eawr::data::Catalog& catalog = loaded.value().catalog;
    const auto types = eawr::assets::object_type_catalog(catalog);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<Record> records{
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{40.0F, 60.0F, 0.0F}, {0.0F, 0.0F, 90.0F}, false, 1},  // 0 resolved
        {"EAWR_SCENE_PROP", std::array<float, 3>{-20.0F, 10.5F, 1.0F}, {0.0F, 0.0F, 0.0F}, false, 0},   // 1 effect ok, scale 1.5
        {"EAWR_SCENE_DERIVED", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 45.0F}, false, 2},  // 2 inherits PROP
        {"EAWR_NOT_IN_CATALOG", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}},                  // 3 crc_missing
        {"", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}, false, -1},                           // 4 crc_absent
        {"EAWR_SCENE_NO_MODEL", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}, false, 9},        // 5 undeclared
        {"EAWR_SCENE_LOST_MODEL", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}},                // 6 not in vfs
        {"EAWR_SCENE_ODD_SHADER", std::array<float, 3>{5.0F, 5.0F, 0.0F}, {}, false, 3},      // 7 partial
        {"EAWR_SCENE_PLAIN", std::nullopt, {}},                                                // 8 no position
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {10.0F, 20.0F, 30.0F}},  // 9 three-axis
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{nan, 0.0F, 0.0F}, {}},                      // 10 nonfinite
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{std::ldexp(1.0F, 40), 0.0F, 0.0F}, {}},     // 11 overflow
        {"EAWR_SCENE_BAD_SCALE", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}},                 // 12 bad scale
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}, true},                // 13 no orientation
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {nan, 0.0F, 30.0F}},     // 14 NaN roll
    };
    const auto bytes = ted(records);
    eawr::assets::Source source;
    source.logical_path = "data/art/maps/eawr_scene_synthetic.ted";
    source.stored_size = bytes.size();
    auto map = eawr::assets::load_map(bytes, source, types);
    expect(static_cast<bool>(map), "synthetic TED with placements loads");
    if (!map) return;
    expect(map.value().placements.size() == records.size(), "every record is a placement");

    const Assets assets;
    eawr::scene::BuildInput input;
    input.map = &map.value();
    input.map_sha256 = "synthetic-map-sha";
    input.catalog = &catalog;
    input.access = assets.access();
    {
        // The read-ahead hint names the file the build gives every placement that has a model, and none where it has none.
        const auto built = eawr::scene::build(input);
        auto reconstructed = built;
        reconstructed.placements = eawr::scene::build_placements(input);
        expect(eawr::scene::canonical_text(reconstructed) == eawr::scene::canonical_text(built),
               "placement-only build preserves all authored placement evidence and stable asset IDs");
        auto synthetic = map.value();
        synthetic.placements.resize(1);
        synthetic.placements.front().fields.clear();
        auto live = input;
        live.map = &synthetic;
        live.live_objects = true;
        const auto one = eawr::scene::build(live);
        auto rebuilt = one;
        rebuilt.placements = eawr::scene::build_placements(live);
        expect(rebuilt.placements.size() == 1 && !rebuilt.placements.front().owner_player
               && rebuilt.placements.front().team_colour_status == "owner_absent"
               && eawr::scene::canonical_text(rebuilt) == eawr::scene::canonical_text(one),
               "a live ship without a TED owner retains its pose, surfaces and absent colour");
        // A ship built at one pose and moved to another has the transform a build at that pose gives it, to the bit.
        const auto same = [](const std::optional<eawr::scene::Transform>& left, const std::optional<eawr::scene::Transform>& right) {
            return left && right && left->position_raw == right->position_raw && left->yaw_degrees_raw == right->yaw_degrees_raw
                && left->scale_raw == right->scale_raw && left->matrix == right->matrix;
        };
        expect(same(eawr::scene::transform_at(one.placements.front(), synthetic.placements.front()), one.placements.front().transform),
               "a placement's own pose gives its own transform");
        auto moved = synthetic;
        moved.placements.front().position = eawr::assets::SourceVec3{-4384.21F, 4776.945F, -82.8F};
        moved.placements.front().orientation_degrees = eawr::assets::SourceVec3{0.0F, 0.0F, -147.582F};
        moved.placements.front().orientation_status = eawr::assets::OrientationStatus::yaw_only;
        auto moved_input = live;
        moved_input.map = &moved;
        const auto anew = eawr::scene::build_placements(moved_input);
        expect(anew.size() == 1 && same(eawr::scene::transform_at(one.placements.front(), moved.placements.front()), anew.front().transform)
               && !same(anew.front().transform, one.placements.front().transform),
               "another pose gives the transform of a build at that pose");
        moved.placements.front().position = eawr::assets::SourceVec3{std::numeric_limits<float>::infinity(), 0.0F, 0.0F};
        expect(!eawr::scene::transform_at(one.placements.front(), moved.placements.front()), "a pose that does not convert gives none");
        expect(eawr::scene::build_placements({}).empty(), "a missing map has no transient placements");
        std::size_t named = 0;
        for (const auto& placement : built.placements) {
            const std::string hint = eawr::scene::placement_model_path(catalog, input.access, placement.object_id,
                                                                       map.value().kind);
            if (placement.model_path.empty()) continue;
            ++named;
            expect(hint == placement.model_path, "placement_model_path names the placement's model: " + placement.object_id);
        }
        expect(named > 4, "the hint was compared against several built placements");
        expect(eawr::scene::placement_model_path(catalog, input.access, "EAWR_SCENE_NO_MODEL", eawr::assets::MapKind::space).empty()
            && eawr::scene::placement_model_path(catalog, input.access, "EAWR_SCENE_LOST_MODEL", eawr::assets::MapKind::space).empty()
            && eawr::scene::placement_model_path(catalog, input.access, "EAWR_NOT_IN_CATALOG", eawr::assets::MapKind::space).empty(),
            "placement_model_path is empty for an object with no model, no mounted file or no catalog entry");
    }
    {
        const auto collision_bytes = ted({Record{"SYNTH_OIVRHNPFF4K4", std::array<float, 3>{0, 0, 0}}});
        auto collision_source = source;
        collision_source.stored_size = collision_bytes.size();
        auto collision_map = eawr::assets::load_map(collision_bytes, collision_source, types);
        expect(collision_map && collision_map.value().placements.front().type_resolution
            == eawr::assets::TypeResolution::collision, "colliding authored TED retains the asset diagnostic");
        if (collision_map) {
            auto collision_input = input;
            collision_input.map = &collision_map.value();
            const auto collision_scene = eawr::scene::build(collision_input);
            expect(!collision_scene.placements.empty() && collision_scene.placements.front().object_id == "SYNTH_QLU1MOI5PTT3"
                && has(collision_scene.placements.front(), Cause::crc_collision)
                && collision_scene.placements.front().drawable(),
                "scene binds and draws the first catalog candidate while retaining the collision");
        }
    }
    {
        // WGT-57/101: placements a caller supplies (replacement props of a destroyed target) join the scene after the
        // map's own, keep their order, and are built like authored ones.
        auto first = map.value().placements.front();
        first.key.record_ordinal = 0x40000000U;
        std::vector<eawr::assets::Placement> extras{first, first};
        extras[1].key.record_ordinal = 0x40000001U;
        auto joined_input = input;
        joined_input.extra_placements = &extras;
        const auto plain = eawr::scene::build(input);
        const auto joined = eawr::scene::build(joined_input);
        const auto authored = plain.placements.size();
        expect(joined.placements.size() == authored + 2 && joined.placements[authored].scene_ordinal == authored
            && joined.placements[authored + 1].scene_ordinal == authored + 1
            && joined.placements[authored].object_id == plain.placements.front().object_id
            && joined.placements[authored].drawable() == plain.placements.front().drawable(),
            "extra placements follow the map's placements in order and are built like authored ones");
        for (std::size_t i = 0; i < authored; ++i)
            expect(joined.placements[i].object_id == plain.placements[i].object_id, "extra placements leave the authored ones unchanged");
        expect(eawr::scene::build(input).placements.size() == authored, "without extra placements the scene is the map's alone");
    }
    {
        // BP-70: an invented root particle projectile follows the effect-only route.
        const std::vector<Record> rounds{
            {"EAWR_SCENE_PARTICLE_ROUND", std::array<float, 3>{11, 22, 33}},
            {"EAWR_SCENE_PARTICLE_BAD_SCALE", std::array<float, 3>{11, 22, 33}},
            {"EAWR_SCENE_PARTICLE_PROP", std::array<float, 3>{11, 22, 33}},
            {"EAWR_SCENE_PARTICLE_UNIT", std::array<float, 3>{11, 22, 33}},
        };
        const auto round_bytes = ted(rounds);
        auto round_source = source;
        round_source.stored_size = round_bytes.size();
        auto round_map = eawr::assets::load_map(round_bytes, round_source, types);
        expect(static_cast<bool>(round_map), "root particle fixture map loads");
        if (round_map) {
            round_map.value().kind = eawr::assets::MapKind::space;
            auto round_input = input;
            round_input.map = &round_map.value();
            const auto path = std::string("data/art/models/eawr_scene_particle.alo");
            round_input.access.exists = [&](const std::string_view name) { return name == path; };
            round_input.access.particle_system = [&](const std::string_view name) { return name == path; };
            const auto round_scene = eawr::scene::build(round_input);
            expect(round_scene.placements.size() == 4, "root particle fixtures compose");
            if (round_scene.placements.size() == 4) {
                const auto& round = round_scene.placements[0];
                expect(eawr::scene::drawable_projectile_effects(round) && round_scene.assets.size() == 1
                       && round_scene.assets[0].sha256 == "sha-of:" + path,
                       "root particle projectile has a stable asset identity and drawable effect route");
                expect(round.transform && round.scale_raw == 3 * Fixed::scale,
                       "root particle projectile retains authored pose and scale");
                expect(round.effects.size() == 1 && round.effects[0].resolved == path
                       && has(round, Cause::model_has_no_surface) && !has(round, Cause::model_particle_system),
                       "root particle projectile carries its own effect instead of a model rejection");
                expect(!round_scene.placements[1].transform && has(round_scene.placements[1], Cause::scale_invalid),
                       "invalid root particle scale still blocks drawing");
                expect(has(round_scene.placements[2], Cause::model_particle_system),
                       "other object types retain particle model rejection");
                // A unit on a map record stays on the map particle route (rejected here, not drawn as a mesh).
                expect(has(round_scene.placements[3], Cause::model_particle_system)
                       && !round_scene.placements[3].particle_root
                       && !eawr::scene::drawable_projectile_effects(round_scene.placements[3]),
                       "BP-70: a map-placed unit with a particle root keeps the map particle route");
                // #6572: the same unit placed live (past the map's records) is drawn as its own effect.
                auto live_input = round_input;
                live_input.live_objects = true;
                const auto live_scene = eawr::scene::build(live_input);
                expect(live_scene.placements.size() == 4, "live particle-root fixtures compose");
                if (live_scene.placements.size() == 4) {
                    const auto& unit = live_scene.placements[3];
                    expect(unit.particle_root && eawr::scene::drawable_projectile_effects(unit)
                           && unit.effects.size() == 1 && unit.effects[0].resolved == path
                           && has(unit, Cause::model_has_no_surface) && !has(unit, Cause::model_particle_system)
                           && unit.transform && unit.scale_raw == 2 * Fixed::scale,
                           "BP-70: a live unit with a particle root carries its own effect, pose and scale");
                    // The live route is for units only: a projectile keeps its slot-gated route, unmarked.
                    expect(!live_scene.placements[0].particle_root
                           && eawr::scene::drawable_projectile_effects(live_scene.placements[0])
                           && live_scene.placements[0].effects.size() == 1
                           && has(live_scene.placements[0], Cause::model_has_no_surface),
                           "BP-70: a live particle-root projectile stays effect-only without the unit mark");
                    expect(!round_scene.placements[0].particle_root,
                           "BP-70: a map particle-root projectile carries no unit mark");
                    expect(has(live_scene.placements[2], Cause::model_particle_system)
                           && !live_scene.placements[2].particle_root,
                           "BP-70: live placement does not extend the effect route to other object types");
                }
            }
        }
    }
    {
        // #8526: a skeleton-only model (bones, no mesh) whose object hangs a Model_To_Attach on one of its bones is an
        // attachment owner: no model_has_no_surface rejection, an authored pose, composable. Without such a hardpoint
        // the same model keeps its rejection.
        const std::vector<Record> grids{
            {"EAWR_SCENE_SKELETON_GRID", std::array<float, 3>{7, 8, 9}},
            {"EAWR_SCENE_SKELETON_BARE", std::array<float, 3>{7, 8, 9}},
        };
        const auto grid_bytes = ted(grids);
        auto grid_source = source;
        grid_source.stored_size = grid_bytes.size();
        auto grid_map = eawr::assets::load_map(grid_bytes, grid_source, types);
        expect(static_cast<bool>(grid_map), "#8526 skeleton-owner fixture map loads");
        if (grid_map) {
            grid_map.value().kind = eawr::assets::MapKind::space;
            Assets skeleton_assets;
            eawr::assets::Model skeleton;
            for (const char* name : {"Root", "SAT_01"}) {
                eawr::assets::Bone bone;
                bone.name = name;
                skeleton.bones.push_back(bone);
            }
            skeleton_assets.models.emplace("data/art/models/eawr_scene_skeleton.alo", std::move(skeleton));
            skeleton_assets.files.insert("data/art/models/eawr_scene_skeleton.alo");
            auto grid_input = input;
            grid_input.map = &grid_map.value();
            grid_input.access = skeleton_assets.access();
            for (const bool live : {false, true}) {
                grid_input.live_objects = live;
                const auto grid_scene = eawr::scene::build(grid_input);
                expect(grid_scene.placements.size() == 2, "#8526 skeleton-owner fixtures compose");
                if (grid_scene.placements.size() != 2) continue;
                const auto& grid = grid_scene.placements[0];
                expect(grid.attachment_owner && grid.surfaces.empty() && !has(grid, Cause::model_has_no_surface)
                           && grid.transform && grid.asset_id != 0 && grid.composable() && !grid.drawable(),
                       "#8526: a skeleton-only model hanging a Model_To_Attach is a posed attachment owner");
                const auto& bare = grid_scene.placements[1];
                expect(!bare.attachment_owner && has(bare, Cause::model_has_no_surface) && !bare.transform
                           && !bare.composable(),
                       "#8526: a skeleton-only model without attached art keeps model_has_no_surface");
            }
        }
    }
    {
        const std::vector<Record> targets{
            {"EAWR_SCENE_AIM", std::array<float, 3>{7, 8, 9}},
            {"EAWR_SCENE_PROJECTILE", std::array<float, 3>{1, 2, 3}},
        };
        const auto target_bytes = ted(targets);
        auto target_source = source;
        target_source.stored_size = target_bytes.size();
        auto target_map = eawr::assets::load_map(target_bytes, target_source, types);
        expect(static_cast<bool>(target_map), "#13635 space marker fixture loads");
        if (target_map) {
            target_map.value().kind = eawr::assets::MapKind::space;
            auto target_input = input;
            target_input.map = &target_map.value();
            target_input.live_objects = true;
            expect(eawr::scene::placement_model_path(catalog, input.access, "EAWR_SCENE_AIM", target_map.value().kind).empty(),
                   "#13635 read-ahead skips the space marker's collision model");
            const auto placed = eawr::scene::build_placements(target_input);
            expect(placed.size() == 2, "#13635 both live placements remain");
            if (placed.size() == 2) {
                const auto& aim = placed[0];
                expect(aim.marker && aim.resolved() && aim.transform && aim.transform->scale_raw == 100 * eawr::sim::math::Fixed::scale
                           && aim.model_path.empty() && aim.surfaces.empty() && aim.effects.empty() && !aim.composable(),
                       "#13635 the barrage marker keeps its transform without showing its collision model");
                expect(!placed[1].marker && placed[1].drawable(),
                       "#13635 the same model stays visible for a projectile with only a land marker behaviour");
            }
        }
    }
    {
        // ML-24 (#3631): a blank or TBD variant LandBehavior inherits the parent's list, a real one replaces it.
        const std::vector<Record> lands{
            {"EAWR_SCENE_LAND_BASE", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_LAND_BLANK", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_LAND_TBD", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_LAND_REPLACED", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_LAND_ONLY_BLANK", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_MARKER", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_LAND_MARKER", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_POINT", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_MARKER_BLANK", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_MARKER_TBD", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_MARKER_REPLACED", std::array<float, 3>{1, 2, 3}},
            {"EAWR_SCENE_MARKER_BAD_SCALE", std::array<float, 3>{1, 2, 3}},
        };
        const auto land_bytes = ted(lands);
        auto land_source = source;
        land_source.stored_size = land_bytes.size();
        auto land_map = eawr::assets::load_map(land_bytes, land_source, types);
        expect(static_cast<bool>(land_map), "LandBehavior fixture map loads");
        if (land_map) {
            auto land_input = input;
            land_input.map = &land_map.value();
            const auto land_scene = eawr::scene::build(land_input);
            expect(land_scene.placements.size() == 12, "LandBehavior fixtures compose");
            if (land_scene.placements.size() == 12) {
                const auto& l = land_scene.placements;
                expect(l[0].capture_point && l[1].capture_point && l[2].capture_point,
                       "a blank or TBD variant LandBehavior inherits CAPTURE_POINT from its parent");
                expect(l[0].decoration && l[1].decoration && !l[4].decoration,
                       "Is_Decoration is read from the type and inherited by a variant");
                expect(!l[3].capture_point && !l[4].capture_point,
                       "a real variant LandBehavior replaces the list; a lone blank names nothing");
                for (const std::size_t index : {5U, 6U})
                    expect(l[index].marker && l[index].model_path.empty() && l[index].surfaces.empty() && l[index].effects.empty()
                               && !l[index].drawable() && !l[index].composable() && l[index].resolved()
                               && !l[index].object_id.empty() && l[index].transform,
                           "UDE-05: the MARKER behaviour, general or for land, gives a placed object no model and no effect");
                expect(!l[7].marker && l[7].reinforcement_point && l[7].drawable() && l[7].effects.size() == 2,
                       "a Marker element or Is_Marker without the behaviour keeps its model and its effects");
                constexpr auto twice = 2 * eawr::sim::math::Fixed::scale;
                for (const std::size_t index : {8U, 9U})
                    expect(l[index].marker && l[index].model_path.empty() && !l[index].drawable() && l[index].resolved()
                               && l[index].scale_declared && l[index].scale_raw == twice && l[index].transform
                               && l[index].transform->scale_raw == twice,
                           "a variant with a blank or TBD Behavior stays a marker, and a marker keeps its scale");
                expect(!l[10].marker && l[10].drawable() && l[10].scale_raw == twice,
                       "a real Behavior of a variant replaces the list, and its model is drawn");
                expect(l[11].marker && l[11].model_path.empty() && has(l[11], Cause::scale_invalid),
                       "a marker with an invalid scale still reports it");
            }
        }
    }
    const eawr::scene::Scene scene = eawr::scene::build(input);
    const std::string serial_bytes = eawr::scene::canonical_text(scene);
    eawr::assets::Map reversed_source = map.value();
    std::reverse(reversed_source.placements.begin(), reversed_source.placements.end());
    auto reversed_input = input;
    reversed_input.map = &reversed_source;
    for (const std::size_t workers : {1U, 2U, 4U}) {
        eawr::platform::ThreadWorkerAdapter adapter(workers);
        auto built = eawr::scene::build(input, adapter);
        expect(static_cast<bool>(built), "the real worker adapter builds the scene");
        if (!built) continue;
        expect(eawr::scene::canonical_text(built.value().scene) == serial_bytes,
               "worker lanes preserve exact serial scene bytes");
        const auto& stats = built.value().execution;
        expect(stats.workers_requested == workers && stats.partitions_completed == workers
                   && stats.placement_count == records.size() && stats.observed_worker_threads == workers,
               "all requested worker threads participate");
        std::vector<std::size_t> counts(workers);
        for (std::size_t index = 0; index < records.size(); ++index) ++counts[index % workers];
        expect(stats.partition_placement_counts == counts, "cyclic partitions finalize each placement once");
        auto reversed_source_build = eawr::scene::build(reversed_input, adapter);
        expect(reversed_source_build
                   && eawr::scene::canonical_text(reversed_source_build.value().scene) == serial_bytes,
               "reversed source order preserves every worker lane");
        ReversedExecutor reversed(workers);
        auto alternate = eawr::scene::build(input, reversed);
        expect(alternate && eawr::scene::canonical_text(alternate.value().scene) == serial_bytes,
               "reversed partition schedule preserves scene bytes");
    }
    ReversedExecutor invalid(3);
    expect(!eawr::scene::build(input, invalid), "invalid worker count fails before evidence");
    ReversedExecutor failed(2, true);
    expect(!eawr::scene::build(input, failed), "executor failure emits no build result");
    ReversedExecutor duplicate(2, false, true);
    expect(!eawr::scene::build(input, duplicate), "duplicate partition execution fails");
    bool in_parallel_phase = false;
    bool asset_callback_in_phase = false;
    auto guarded = input;
    const auto access = input.access;
    guarded.access.exists = [&](std::string_view path) {
        asset_callback_in_phase |= in_parallel_phase;
        return access.exists(path);
    };
    guarded.access.model = [&](std::string_view path) {
        asset_callback_in_phase |= in_parallel_phase;
        return access.model(path);
    };
    guarded.access.sha256 = [&](std::string_view path) {
        asset_callback_in_phase |= in_parallel_phase;
        return access.sha256(path);
    };
    guarded.access.particle_system = [&](std::string_view path) {
        asset_callback_in_phase |= in_parallel_phase;
        return access.particle_system(path);
    };
    ReversedExecutor guarded_executor(4, false, false, &in_parallel_phase);
    auto guarded_result = eawr::scene::build(guarded, guarded_executor);
    expect(guarded_result && !asset_callback_in_phase,
           "no asset callback runs during placement finalization");
    eawr::assets::Map empty = map.value();
    empty.placements.clear();
    auto empty_input = input;
    empty_input.map = &empty;
    eawr::platform::ThreadWorkerAdapter four(4);
    auto empty_result = eawr::scene::build(empty_input, four);
    expect(empty_result && empty_result.value().execution.partition_placement_counts
               == std::vector<std::size_t>(4, 0), "empty scene still completes all partitions");
    eawr::assets::Map single = map.value();
    single.placements.resize(1);
    auto single_input = input;
    single_input.map = &single;
    auto single_result = eawr::scene::build(single_input, four);
    expect(single_result && single_result.value().execution.partition_placement_counts
               == std::vector<std::size_t>({1, 0, 0, 0}), "fewer placements than workers are counted");

    scene_issue_contracts(tree, catalog, records, map, input, scene, serial_bytes);

    // SG-CLS-01: the environment claims by model family, even when neither
    // the element nor its ancestry names a SpaceProp. Session candidates use
    // the original record, before their synthetic live-scene identity exists.
    const auto claim_bytes = ted({
        {"EAWR_SCENE_PLANET_PARENT", std::array<float, 3>{0, 0, 0}, {}},
        {"EAWR_SCENE_PLANET_DERIVED", std::array<float, 3>{0, 0, 0}, {}},
        {"EAWR_SCENE_PLANET_UNCLASSED", std::array<float, 3>{0, 0, 0}, {}},
        {"EAWR_SCENE_PLAIN", std::array<float, 3>{0, 0, 0}, {}},
    });
    auto claim_source = source;
    claim_source.stored_size = claim_bytes.size();
    auto claim_map = eawr::assets::load_map(claim_bytes, claim_source, types);
    expect(static_cast<bool>(claim_map), "record-claim TED loads");
    if (claim_map) {
        const auto derived = catalog.resolve("EAWR_SCENE_PLANET_DERIVED");
        const auto unclassed = catalog.resolve("EAWR_SCENE_PLANET_UNCLASSED");
        expect(derived && derived.value().type_name == "SpaceProp"
                   && derived.value().class_origin == "ancestor:SpaceProp",
               "mod label chains to a SpaceProp-class parent");
        expect(unclassed && unclassed.value().type_name == "Props_Backdrop"
                   && unclassed.value().class_origin == "unclassed",
               "arbitrary backdrop label has neither a class nor a SpaceProp prefix");
        Assets claim_assets;
        claim_assets.models.emplace("data/art/models/eawr_scene_planet.alo", model({"Planet.fx"}, "", {}));
        claim_assets.files.insert("data/art/models/eawr_scene_planet.alo");
        auto claim_input = input;
        claim_input.map = &claim_map.value();
        claim_input.access = claim_assets.access();
        const auto claim_scene = eawr::scene::build(claim_input);
        std::vector<std::uint32_t> environment_records;
        const std::vector<std::uint32_t> session_candidates{0, 1, 2, 3};
        for (const auto& placed : claim_scene.placements) {
            const auto found = claim_assets.models.find(placed.model_path);
            if (found != claim_assets.models.end()
                && eawr::presentation::space::environment_family(found->second)
                    != eawr::presentation::space::EnvironmentFamily::none) {
                environment_records.push_back(placed.record_ordinal);
            }
        }
        expect(environment_records == std::vector<std::uint32_t>({0, 1, 2}),
               "actual planet-family models claim all three labels and leave the ordinary model alone");
        using Owner = eawr::scene::SpaceRecordOwner;
        std::vector<std::uint32_t> session_records;
        for (const auto record : session_candidates) {
            if (eawr::scene::space_record_owner(record, environment_records, session_candidates) == Owner::session)
                session_records.push_back(record);
        }
        expect(session_records == std::vector<std::uint32_t>({3}),
               "no planet record is both environment-owned and session-owned");
        expect(eawr::scene::space_record_owner(0, environment_records, {}) == Owner::environment
                   && eawr::scene::space_record_owner(3, environment_records, {}) == Owner::map,
               "environment claims also exclude static population without a session");
        expect(eawr::scene::space_record_owner(std::nullopt, environment_records, session_candidates) == Owner::map,
               "spawned units without a map record are not suppressed, including record zero");
    }

    const auto height_bytes = ted({
        {"EAWR_SCENE_BACKGROUND", std::array<float, 3>{3.0F, 4.0F, -4500.0F}, {336.0F, 336.0F, 0.0F}},
        {"EAWR_SCENE_BAD_HEIGHT", std::array<float, 3>{0.0F, 0.0F, 0.0F}, {}},
        {"EAWR_SCENE_LOW_ORBIT", std::array<float, 3>{3.0F, 4.0F, -4500.0F}, {0.0F, 345.0F, 0.0F}},
    });
    auto height_source = source;
    height_source.stored_size = height_bytes.size();
    auto height_map = eawr::assets::load_map(height_bytes, height_source, types);
    expect(static_cast<bool>(height_map), "SpaceProp height fixture loads");
    if (height_map) {
        height_map.value().kind = eawr::assets::MapKind::space;
        auto height_input = input;
        height_input.map = &height_map.value();
        const auto elevated = eawr::scene::build(height_input);
        const auto& background = elevated.placements[0];
        expect(background.transform && background.transform->matrix.rows[2][3].raw() == -4500 * Fixed::scale
                   && height_map.value().placements[0].position->z == -4500.0F,
               "LZ-05: a SpaceProp stands at its map position; its Layer_Z_Adjust is not added");
        expect(static_cast<bool>(elevated.placements[1].transform),
               "LZ-05: a map prop's Layer_Z_Adjust is not read, so a malformed one does not stop its placement");
        // A backdrop planet is a SpaceProp variant (SpaceProp_LowOrbit): it stands at its map position too and its
        // tilted placement keeps the full three-axis matrix (pitch 345 puts sin(pitch) * scale in row 2, column 1).
        const auto& low_orbit = elevated.placements[2];
        expect(low_orbit.transform && low_orbit.transform->matrix.rows[2][3].raw() == -4500 * Fixed::scale
                   && low_orbit.transform->matrix.rows[2][1].raw() < -Fixed::scale / 2
                   && low_orbit.transform->matrix.rows[2][1].raw() > -Fixed::scale,
               "a SpaceProp_LowOrbit planet stands at its map position and keeps its three-axis tilt");
        height_map.value().kind = eawr::assets::MapKind::land;
        const auto land = eawr::scene::build(height_input);
        expect(land.placements[0].transform
                   && land.placements[0].transform->matrix.rows[2][3].raw() == -4500 * Fixed::scale,
               "the space height rule does not raise a land placement");
    }
}

// WGT-120: the colour of a map object by mode and owner: the type's No_Colorization_Color, then its faction's, then Color.
void no_colorization_contracts() {
    TempTree tree;
    write_catalog(tree.root);
    write(tree.root / "XML" / "eawr_scene_factions.xml", R"xml(<Factions>
<Faction Name="EAWR_OWNED">
  <Color>200, 10, 20, 255</Color>
  <No_Colorization_Color>199, 105, 59, 255</No_Colorization_Color>
  <Is_Neutral>No</Is_Neutral>
</Faction>
<Faction Name="EAWR_NOBODY">
  <Color>100, 100, 100, 255</Color>
  <No_Colorization_Color>250, 251, 252, 255</No_Colorization_Color>
  <Is_Neutral> Yes </Is_Neutral>
</Faction>
<Faction Name="EAWR_BARE">
  <Color>1, 2, 3</Color>
</Faction>
</Factions>)xml");
    write(tree.root / "XML" / "eawr_scene_objects.xml", R"xml(<Objects>
<SpaceProp Name="EAWR_COLOUR_PLAIN"><Model_Name>eawr_scene_plain.alo</Model_Name></SpaceProp>
<SpaceProp Name="EAWR_COLOUR_OWN">
  <Model_Name>eawr_scene_plain.alo</Model_Name>
  <No_Colorization_Color>40, 50, 60, 255</No_Colorization_Color>
</SpaceProp>
<SpaceProp Name="EAWR_COLOUR_INHERITED">
  <Variant_Of_Existing_Type>EAWR_COLOUR_OWN</Variant_Of_Existing_Type>
  <No_Colorization_Color></No_Colorization_Color>
</SpaceProp>
<SpaceProp Name="EAWR_COLOUR_ZERO">
  <Model_Name>eawr_scene_plain.alo</Model_Name>
  <No_Colorization_Color>0, 0, 0, 0</No_Colorization_Color>
</SpaceProp>
</Objects>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "colour catalog mounts");
    if (!mounted) return;
    auto loaded = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::eaw);
    expect(static_cast<bool>(loaded), "colour catalog loads");
    if (!loaded) return;
    const auto& catalog = loaded.value().catalog;
    const std::array<float, 3> at{0.0F, 0.0F, 0.0F};
    const std::vector<Record> records{
        {"EAWR_COLOUR_PLAIN", at, {}, false, 0},      // 0 owned
        {"EAWR_COLOUR_PLAIN", at, {}, false, 1},      // 1 neutral
        {"EAWR_COLOUR_PLAIN", at, {}, false, 2},      // 2 a faction without the tag
        {"EAWR_COLOUR_OWN", at, {}, false, 0},        // 3 the type's colour, owned
        {"EAWR_COLOUR_OWN", at, {}, false, 1},        // 4 the type's colour, neutral
        {"EAWR_COLOUR_INHERITED", at, {}, false, 1},  // 5 a blank variant inherits it
        {"EAWR_COLOUR_ZERO", at, {}, false, 1},       // 6 all zero names none
        {"EAWR_COLOUR_OWN", at, {}},                  // 7 no owner
    };
    const auto bytes = ted(records);
    eawr::assets::Source source;
    source.logical_path = "data/art/maps/eawr_scene_colours.ted";
    source.stored_size = bytes.size();
    const auto map = eawr::assets::load_map(bytes, source, eawr::assets::object_type_catalog(catalog));
    expect(static_cast<bool>(map), "colour TED loads");
    if (!map) return;
    const Assets assets;
    eawr::scene::BuildInput input;
    input.map = &map.value();
    input.map_sha256 = "colour-map-sha";
    input.catalog = &catalog;
    input.access = assets.access();
    using Rgb = std::array<std::uint8_t, 3>;
    const auto check = [&](const std::vector<std::optional<Rgb>>& wanted, const std::string& mode) {
        const auto scene = eawr::scene::build(input);
        expect(scene.placements.size() == wanted.size(), mode + ": every record is a placement");
        for (std::size_t index = 0; index < std::min(scene.placements.size(), wanted.size()); ++index)
            expect(scene.placements[index].team_colour == wanted[index], mode + ": colour of placement " + std::to_string(index));
        return scene;
    };
    const Rgb type{40, 50, 60}, neutral{250, 251, 252}, bare{1, 2, 3};
    const auto off = check({Rgb{199, 105, 59}, neutral, bare, type, type, type, neutral, std::nullopt}, "without team colours");
    input.player_colours = true;
    const auto on = check({Rgb{200, 10, 20}, neutral, bare, Rgb{200, 10, 20}, type, type, neutral, std::nullopt}, "with team colours");
    if (off.placements.size() != records.size() || on.placements.size() != records.size()) return;
    expect(off.placements[0].team_colour_provenance.tag == "No_Colorization_Color"
               && off.placements[0].team_colour_status == "faction_colour"
               && on.placements[0].team_colour_provenance.tag == "Color", "the provenance names the tag the mode reads");
    expect(off.placements[5].team_colour_status == "type_colour"
               && off.placements[5].team_colour_provenance.source_object_id == "EAWR_COLOUR_OWN",
           "an inherited type colour names its parent");
    expect(off.scene_sha256 != on.scene_sha256, "the hash covers the mode's colours");
}

} // namespace eawr::tests::scene_tests
