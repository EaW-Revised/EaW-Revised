#include "../../support/check.hpp"
#include "../../../src/presentation/animation/rigid_vertex.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/self_test.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/land_blend.hpp"
#include "eawr/presentation/animation/player_share.hpp"
#include "eawr/diagnostics/owner_census.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {
using namespace eawr;
namespace playback = eawr::presentation::animation;
using playback::Matrix;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAILED: ");
}
bool close(const float left, const float right) { return std::abs(left - right) < 0.0001F; }

assets::Bone bone(const std::string_view name, const std::int32_t parent, const float x = 0.0F) {
    assets::Bone value;
    value.name = name; value.parent = parent; value.visible = true;
    value.relative_transform = {1.0F, 0.0F, 0.0F, x,
        0.0F, 1.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F};
    return value;
}
assets::Bone bone_with_transform(const std::string_view name, const std::int32_t parent,
    const Matrix& local, const bool visible) {
    assets::Bone value;
    value.name = name; value.parent = parent; value.visible = visible;
    value.relative_transform = {local[0], local[4], local[8], local[12],
        local[1], local[5], local[9], local[13],
        local[2], local[6], local[10], local[14]};
    return value;
}
void expect_matrix_close(const Matrix& actual, const Matrix& expected, const std::string_view message) {
    bool matches = true;
    for (std::size_t index = 0; index < actual.size(); ++index)
        matches = matches && close(actual[index], expected[index]);
    expect(matches, message);
}
assets::AnimationTrack track(const std::uint32_t index, const std::string_view name) {
    assets::AnimationTrack value;
    value.bone_index = index; value.bone_name = name;
    value.translation_interpolation = assets::Interpolation::linear;
    value.scale_interpolation = assets::Interpolation::linear;
    value.rotation_interpolation = assets::Interpolation::spherical;
    value.samples = {
        {{0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 1.0F}, true},
        {{10.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 1.0F, 0.0F}, false},
        {{0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 1.0F}, true},
    };
    return value;
}
assets::Animation animation_data() {
    assets::Animation value;
    value.source.logical_path = "synthetic.ala";
    value.stored_frame_count = 3; value.playable_frame_count = 2;
    value.frames_per_second = 1.0F; value.duration_seconds = 2.0F;
    value.tracks.push_back(track(0, "root"));
    return value;
}
// UA-14: a clip drives every bone but the first, so an animated skeleton sits under an untracked base bone.
assets::Model rig(std::vector<assets::Bone> bones) {
    for (assets::Bone& item : bones) ++item.parent;
    bones.insert(bones.begin(), bone("base", -1));
    assets::Model model;
    model.bones = std::move(bones);
    return model;
}
// Adds a second track that holds a hand on a bind pose at (x, 0, 0).
assets::Animation with_still_hand(assets::Animation value, const float x = 2.0F) {
    assets::AnimationTrack item = track(1, "hand");
    for (assets::AnimationSample& sample : item.samples) sample = {{x, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 1.0F}, true};
    value.tracks.push_back(std::move(item));
    return value;
}

void test_bind_identity_and_missing_tracks() {
    assets::Model model; model.bones = {bone("root", -1), bone("hand", 0, 2.0F)};
    const auto player = playback::Player::create(model);
    expect(static_cast<bool>(player), "bind-only player creates");
    if (!player) return;
    const auto pose = player.value().sample({});
    expect(static_cast<bool>(pose), "bind-only pose samples");
    if (!pose) return;
    expect(close(pose.value().bones[0].model_asset[0], 1.0F) && close(pose.value().bones[0].model_asset[12], 0.0F), "bind root is identity");
    expect(close(pose.value().bones[1].model_asset[12], 2.0F), "missing track keeps child bind pose");
    expect(close(pose.value().bones[1].skin_asset[12], 0.0F), "bind skin palette is identity");
}

void test_rotation_interpolation_hierarchy_loop_and_attachments() {
    const assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const assets::Animation animation = with_still_hand(animation_data());
    const auto player = playback::Player::create(model, &animation);
    expect(static_cast<bool>(player), "animation player accepts matched track");
    if (!player) return;
    const auto pose = player.value().sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    expect(static_cast<bool>(pose), "interpolated pose samples");
    if (!pose) return;
    expect(close(pose.value().sampled_time_seconds, 0.5F), "sample time retained");
    expect(close(pose.value().bones[1].model_asset[12], 5.0F), "translation linearly interpolates");
    expect(close(pose.value().bones[1].model_asset[0], 0.0F) && close(pose.value().bones[1].model_asset[1], 1.0F), "rotation spherically interpolates");
    expect(close(pose.value().bones[2].model_asset[12], 5.0F) && close(pose.value().bones[2].model_asset[13], 2.0F), "a child on its bind pose follows the animated hierarchy");
    expect(pose.value().bones[1].visible, "visibility uses step interpolation");
    expect(close(pose.value().bones[2].skin_asset[12], 5.0F), "skin palette is animated model times inverse bind");
    const auto looped = player.value().sample({2.5F, playback::PlaybackMode::loop, 0.0F});
    expect(looped && close(looped.value().sampled_time_seconds, 0.5F), "loop uses playable duration not stored terminal count");
    const auto attachment = player.value().attachment(pose.value(), "hand", playback::AttachmentSpace::model);
    expect(attachment && close(attachment.value().column_major[12], 5.0F) && close(attachment.value().column_major[14], -2.0F), "model attachment applies one Z-up to Y-up conversion");
    expect(attachment && close(attachment.value().column_major[2], -1.0F)
        && close(attachment.value().column_major[8], 1.0F),
        "model attachment conjugates animated orientation into render basis");
    Matrix world = playback::Player::identity_matrix(); world[13] = 7.0F;
    const auto world_attachment = player.value().attachment(pose.value(), "hand", playback::AttachmentSpace::world, world);
    expect(world_attachment && close(world_attachment.value().column_major[13], 7.0F), "world attachment prepends render world without another conversion");
    const auto missing = player.value().attachment(pose.value(), "absent", playback::AttachmentSpace::model);
    expect(!missing && missing.error().code == playback::diagnostic_codes::missing_attachment, "missing attachment is diagnostic, not identity fallback");
}

void test_validation_and_blend() {
    const assets::Model model = rig({bone("root", -1)});
    assets::Animation renamed = animation_data(); renamed.tracks.front().bone_name = "wrong";
    renamed.tracks.front().bone_index = 0;
    expect(static_cast<bool>(playback::Player::create(model, &renamed)), "UA-14: track names and indices are not compared");
    const assets::Animation invalid = with_still_hand(animation_data());
    const auto rejected = playback::Player::create(model, &invalid);
    expect(!rejected && rejected.error().code == playback::diagnostic_codes::invalid_animation, "UA-14: a track count other than one less than the bones is rejected");
    assets::Animation animation = animation_data();
    assets::Animation bad_duration = animation;
    bad_duration.duration_seconds = 3.0F;
    const auto duration_rejected = playback::Player::create(model, &bad_duration);
    expect(!duration_rejected
        && duration_rejected.error().code == playback::diagnostic_codes::invalid_animation,
        "inconsistent duration metadata is rejected");
    const auto player = playback::Player::create(model, &animation);
    if (!player) { expect(false, "blend player creates"); return; }
    const auto blended = player.value().sample({1.0F, playback::PlaybackMode::clamp, 1.0F});
    expect(blended && close(blended.value().bones[1].model_asset[12], 0.0F) && close(blended.value().bones[1].model_asset[0], 1.0F), "blend-to-bind produces idle pose");
    const auto unblended = player.value().sample({1.0F, playback::PlaybackMode::clamp, 0.0F});
    expect(unblended && close(unblended.value().bones[1].model_asset[12], 10.0F)
        && !unblended.value().bones[1].visible, "zero blend retains sampled transform and visibility");
    const auto halfway = player.value().sample({1.0F, playback::PlaybackMode::clamp, 0.5F});
    expect(halfway && close(halfway.value().bones[1].model_asset[12], 5.0F)
        && !halfway.value().bones[1].visible, "midpoint blend retains transform blend and sampled visibility");
    const auto bad_request = player.value().sample({0.0F, playback::PlaybackMode::loop, 1.1F});
    expect(!bad_request && bad_request.error().code == playback::diagnostic_codes::invalid_request, "invalid blend is rejected");
    const auto bad_endpoint_time = player.value().sample({std::numeric_limits<float>::quiet_NaN(),
        playback::PlaybackMode::loop, 1.0F});
    expect(!bad_endpoint_time && bad_endpoint_time.error().code == playback::diagnostic_codes::invalid_request,
        "invalid time remains rejected at the bind endpoint");

    assets::Animation stepped = animation;
    stepped.tracks.front().translation_interpolation = assets::Interpolation::step;
    const auto stepped_player = playback::Player::create(model, &stepped);
    const auto stepped_pose = stepped_player ? stepped_player.value().sample({0.5F})
        : eawr::core::Result<playback::Pose>::failure(stepped_player.error());
    expect(stepped_pose && close(stepped_pose.value().bones[1].model_asset[12], 0.0F),
        "step translation retains the preceding key");

    assets::Model ambiguous; ambiguous.bones = {bone("socket", -1), bone("socket", 0)};
    const auto ambiguous_player = playback::Player::create(ambiguous);
    const auto ambiguous_pose = ambiguous_player ? ambiguous_player.value().sample({})
        : eawr::core::Result<playback::Pose>::failure(ambiguous_player.error());
    const auto ambiguous_attachment = ambiguous_pose
        ? ambiguous_player.value().attachment(
            ambiguous_pose.value(), "socket", playback::AttachmentSpace::model)
        : eawr::core::Result<playback::AttachmentTransform>::failure(ambiguous_pose.error());
    expect(!ambiguous_attachment
        && ambiguous_attachment.error().code == playback::diagnostic_codes::invalid_request,
        "duplicate attachment names are rejected as ambiguous");

    assets::Model singular; singular.bones = {bone("root", -1)};
    singular.bones[0].relative_transform[0] = 0.0F;
    const auto singular_player = playback::Player::create(singular);
    const auto singular_pose = singular_player ? singular_player.value().sample({})
        : eawr::core::Result<playback::Pose>::failure(singular_player.error());
    expect(singular_pose && close(singular_pose.value().bones[0].skin_asset[0], 0.0F)
        && close(singular_pose.value().bones[0].skin_asset[5], 1.0F),
        "zero-scale bind axes use a finite affine pseudoinverse");
}

void test_attachment_finite_validation() {
    assets::Model model; model.bones = {bone("socket", -1)};
    const auto player = playback::Player::create(model);
    expect(static_cast<bool>(player), "attachment finite-validation player creates");
    if (!player) return;
    const auto pose = player.value().sample({});
    expect(static_cast<bool>(pose), "attachment finite-validation pose samples");
    if (!pose) return;

    playback::Pose wrong_count_pose = pose.value();
    wrong_count_pose.bones.clear();
    const auto count_mismatch = player.value().attachment(
        wrong_count_pose, "socket", playback::AttachmentSpace::model);
    expect(!count_mismatch && count_mismatch.error().code == playback::diagnostic_codes::invalid_request,
        "pose bone-count mismatch remains invalid request");

    const Matrix expected_model = playback::Player::asset_to_render_transform(pose.value().bones[0].model_asset);
    const auto model_attachment = player.value().attachment(
        pose.value(), "socket", playback::AttachmentSpace::model);
    expect(model_attachment && model_attachment.value().column_major == expected_model,
        "finite model attachment preserves its converted transform");
    Matrix world = playback::Player::identity_matrix();
    world[12] = 3.0F; world[13] = 5.0F; world[14] = 7.0F;
    const auto world_attachment = player.value().attachment(
        pose.value(), "socket", playback::AttachmentSpace::world, world);
    expect(world_attachment && world_attachment.value().column_major
        == playback::Player::multiply(world, expected_model),
        "finite world attachment prepends the render-world transform");
    Matrix nonfinite_world = world;
    nonfinite_world[12] = std::numeric_limits<float>::infinity();
    const auto invalid_world_attachment = player.value().attachment(
        pose.value(), "socket", playback::AttachmentSpace::world, nonfinite_world);
    expect(!invalid_world_attachment
        && invalid_world_attachment.error().code == playback::diagnostic_codes::invalid_request,
        "non-finite world matrix remains invalid request");

    playback::Pose nonfinite_pose = pose.value();
    nonfinite_pose.bones[0].model_asset[0] = std::numeric_limits<float>::quiet_NaN();
    const auto nan_attachment = player.value().attachment(
        nonfinite_pose, "socket", playback::AttachmentSpace::model);
    expect(!nan_attachment && nan_attachment.error().code == playback::diagnostic_codes::invalid_request,
        "NaN selected-bone model transform is rejected as invalid request");

    nonfinite_pose = pose.value();
    nonfinite_pose.bones[0].model_asset[5] = std::numeric_limits<float>::infinity();
    const auto infinity_attachment = player.value().attachment(
        nonfinite_pose, "socket", playback::AttachmentSpace::world, world);
    expect(!infinity_attachment
        && infinity_attachment.error().code == playback::diagnostic_codes::invalid_request,
        "infinite selected-bone model transform is rejected as invalid request");

    playback::Pose large_finite_pose = pose.value();
    large_finite_pose.bones[0].model_asset[0] = std::numeric_limits<float>::max();
    const auto large_model_attachment = player.value().attachment(
        large_finite_pose, "socket", playback::AttachmentSpace::model);
    expect(static_cast<bool>(large_model_attachment),
        "large finite selected-bone transform remains valid in model space");
    Matrix overflowing_world = playback::Player::identity_matrix();
    overflowing_world[0] = 2.0F;
    const auto overflow_attachment = player.value().attachment(
        large_finite_pose, "socket", playback::AttachmentSpace::world, overflowing_world);
    expect(!overflow_attachment
        && overflow_attachment.error().code == playback::diagnostic_codes::invalid_request,
        "finite operands that overflow during world multiplication are rejected");
}

void test_exact_bind_fade_endpoint() {
    const Matrix root_bind{
        0.0F, -2.0F, 0.0F, 0.0F,
        -3.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 4.0F, 0.0F,
        5.0F, 6.0F, 7.0F, 1.0F};
    const Matrix child_bind{
        0.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 2.0F, 0.0F, 0.0F,
        -3.0F, 0.0F, 0.0F, 0.0F,
        2.0F, 1.0F, -4.0F, 1.0F};
    const assets::Model model = rig({bone_with_transform("root", -1, root_bind, true),
        bone_with_transform("hand", 0, child_bind, false)});
    const assets::Animation animation = with_still_hand(animation_data());
    const auto player = playback::Player::create(model, &animation);
    expect(static_cast<bool>(player), "exact bind endpoint player creates");
    if (!player) return;

    const auto pose = player.value().sample({1.0F, playback::PlaybackMode::clamp, 1.0F});
    expect(static_cast<bool>(pose), "exact bind endpoint samples");
    if (!pose) return;
    expect(close(pose.value().sampled_time_seconds, 1.0F), "bind endpoint retains clamped sample time");

    const Matrix child_model = playback::Player::multiply(root_bind, child_bind);
    expect(pose.value().bones[1].local_asset == root_bind,
        "mirrored, rotated nonuniform root local matrix is preserved exactly");
    expect(pose.value().bones[1].model_asset == root_bind,
        "mirrored, rotated nonuniform root model matrix is preserved exactly");
    expect_matrix_close(pose.value().bones[1].skin_asset, playback::Player::identity_matrix(),
        "mirrored root bind skin matrix is initialized");
    expect(pose.value().bones[2].local_asset == child_bind,
        "collapsed child local matrix is preserved exactly");
    expect(pose.value().bones[2].model_asset == child_model,
        "child model matrix follows exact parent and child bind matrices");
    Matrix collapsed_skin = playback::Player::identity_matrix();
    collapsed_skin[10] = 0.0F;
    collapsed_skin[14] = -9.0F;
    expect_matrix_close(pose.value().bones[2].skin_asset, collapsed_skin,
        "collapsed child bind skin matrix is initialized with its collapsed axis");
    expect(pose.value().bones[1].visible,
        "tracked root uses original bind visibility at full blend despite animated visibility");
    expect(!pose.value().bones[2].visible,
        "child retains original bind visibility at full blend");

    const Matrix expected_attachment = playback::Player::asset_to_render_transform(child_model);
    const auto model_attachment = player.value().attachment(pose.value(), "hand", playback::AttachmentSpace::model);
    expect(model_attachment && model_attachment.value().column_major == expected_attachment,
        "model attachment uses the exact bind model matrix");
    Matrix render_world = playback::Player::identity_matrix();
    render_world[12] = 11.0F; render_world[13] = 13.0F; render_world[14] = 17.0F;
    const auto world_attachment = player.value().attachment(
        pose.value(), "hand", playback::AttachmentSpace::world, render_world);
    expect(world_attachment && world_attachment.value().column_major
        == playback::Player::multiply(render_world, expected_attachment),
        "world attachment prepends render world to the exact bind transform");

    const auto looped = player.value().sample({2.5F, playback::PlaybackMode::loop, 1.0F});
    expect(looped && close(looped.value().sampled_time_seconds, 0.5F),
        "bind endpoint retains looped sample time");
}

// P1-03 intermediate bind blend: the supported domain is a proper TRS bind on
// every tracked bone and a positive animated scale. Expected matrices are
// closed-form literals, not recomputed by the player's own compose().
constexpr std::string_view unsupported_bind_blend = "EAWR-ANIMATION-0005";

assets::Animation constant_root_animation(const assets::Vec3f translation, const assets::Vec3f scale) {
    assets::Animation value = animation_data();
    for (auto& sample : value.tracks.front().samples) {
        sample.translation = translation; sample.scale = scale;
        sample.rotation = {0.0F, 0.0F, 0.0F, 1.0F}; sample.visible = true;
    }
    return value;
}
Matrix trs_matrix(const float x0, const float x1, const float y0, const float y1, const float z2,
    const float tx, const float ty, const float tz) {
    return {x0, x1, 0.0F, 0.0F, y0, y1, 0.0F, 0.0F, 0.0F, 0.0F, z2, 0.0F, tx, ty, tz, 1.0F};
}

void test_supported_intermediate_bind_blend() {
    // Bind: translation (4, -2, 6), rotation 90 degrees about +Z, scale (2, 3, 0.5).
    const Matrix root_bind = trs_matrix(0.0F, 2.0F, -3.0F, 0.0F, 0.5F, 4.0F, -2.0F, 6.0F);
    // The child holds its bind pose, one unit along the root's X.
    const Matrix child_bind{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F};
    const assets::Model model = rig({bone_with_transform("root", -1, root_bind, true),
        bone_with_transform("hand", 0, child_bind, true)});
    // Animated: translation (8, 0, -4), identity rotation, scale (1, 2, 1).
    const assets::Animation root_clip = constant_root_animation({8.0F, 0.0F, -4.0F}, {1.0F, 2.0F, 1.0F});
    const assets::Animation animation = with_still_hand(root_clip, 1.0F);
    const auto player = playback::Player::create(model, &animation);
    expect(static_cast<bool>(player), "supported intermediate blend player creates");
    if (!player) return;

    // blend t: T = lerp, S = lerp, R = Rz(90 t). Columns are S.x (cos, sin, 0),
    // S.y (-sin, cos, 0), S.z (0, 0, 1); the child translation is T + column 0.
    struct Expected final { float blend; Matrix root; Matrix hand_model; };
    const Expected cases[] = {
        {0.25F, trs_matrix(1.1548494F, 0.4783543F, -0.8610377F, 2.0787289F, 0.875F, 7.0F, -0.5F, -1.5F),
            {1.1548494F, 0.4783543F, 0.0F, 0.0F, -0.8610377F, 2.0787289F, 0.0F, 0.0F,
             0.0F, 0.0F, 0.875F, 0.0F, 8.1548494F, -0.0216457F, -1.5F, 1.0F}},
        {0.75F, trs_matrix(0.6696960F, 1.6167892F, -2.5406687F, 1.0523794F, 0.625F, 5.0F, -1.5F, 3.5F),
            {0.6696960F, 1.6167892F, 0.0F, 0.0F, -2.5406687F, 1.0523794F, 0.0F, 0.0F,
             0.0F, 0.0F, 0.625F, 0.0F, 5.6696960F, 0.1167892F, 3.5F, 1.0F}},
    };
    for (const Expected& item : cases) {
        const std::string name = "supported blend " + std::to_string(item.blend);
        const auto pose = player.value().sample({0.5F, playback::PlaybackMode::clamp, item.blend});
        expect(static_cast<bool>(pose), name + ": samples");
        if (!pose) continue;
        expect_matrix_close(pose.value().bones[1].local_asset, item.root, name + ": root local matches closed form");
        expect_matrix_close(pose.value().bones[1].model_asset, item.root, name + ": root model matches closed form");
        expect_matrix_close(pose.value().bones[2].local_asset, child_bind, name + ": the child keeps its bind");
        expect_matrix_close(pose.value().bones[2].model_asset, item.hand_model, name + ": child model matches closed form");
        const auto attachment = player.value().attachment(pose.value(), "hand", playback::AttachmentSpace::model);
        expect(attachment && attachment.value().column_major
            == playback::Player::asset_to_render_transform(pose.value().bones[2].model_asset),
            name + ": attachment converts the blended child model");
    }

    const auto zero = player.value().sample({0.5F, playback::PlaybackMode::clamp, 0.0F});
    expect(zero && zero.value().bones[1].local_asset
        == trs_matrix(1.0F, 0.0F, 0.0F, 2.0F, 1.0F, 8.0F, 0.0F, -4.0F),
        "supported blend 0 is the exact animated local");
    const auto one = player.value().sample({0.5F, playback::PlaybackMode::clamp, 1.0F});
    expect(one && one.value().bones[1].local_asset == root_bind, "supported blend 1 is the exact bind local");

    // A binary32-rounded 30 degree bind rotation is within the shear tolerance.
    const float c = 0.8660254F, s = 0.5F;
    const assets::Model rounded = rig({bone_with_transform("root", -1,
        trs_matrix(c, s, -s, c, 1.0F, 0.0F, 0.0F, 0.0F), true)});
    const auto rounded_player = playback::Player::create(rounded, &root_clip);
    const auto rounded_pose = rounded_player
        ? rounded_player.value().sample({0.5F, playback::PlaybackMode::clamp, 0.5F})
        : eawr::core::Result<playback::Pose>::failure(rounded_player.error());
    expect(static_cast<bool>(rounded_pose), "binary32-rounded proper bind rotation is supported");
}

void test_unsupported_intermediate_bind_blend() {
    const Matrix identity = playback::Player::identity_matrix();
    Matrix mirrored = identity; mirrored[0] = -1.0F; mirrored[12] = 1.0F; mirrored[13] = 2.0F; mirrored[14] = 3.0F;
    const Matrix mirrored_rotated{0.0F, -2.0F, 0.0F, 0.0F, -3.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 4.0F, 0.0F, 5.0F, 6.0F, 7.0F, 1.0F};
    Matrix sheared = identity; sheared[4] = 0.5F;
    Matrix collapsed = identity; collapsed[0] = 0.0F;
    Matrix overflowing = identity; overflowing[0] = 3.0e38F;
    Matrix distant = identity; distant[12] = 3.0e38F;
    struct Fixture final { std::string_view name; Matrix bind; assets::Vec3f translation; assets::Vec3f scale; std::string_view rule; };
    const Fixture fixtures[] = {
        {"mirrored bind", mirrored, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "mirrored"},
        {"mirrored rotated nonuniform bind", mirrored_rotated, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "mirrored"},
        {"sheared bind", sheared, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "sheared"},
        {"collapsed bind", collapsed, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "collapsed"},
        {"overflowing bind", overflowing, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "non-finite"},
        {"mirrored animated scale", identity, {0.0F, 0.0F, 0.0F}, {-1.0F, 1.0F, 1.0F}, "animated scale"},
        {"collapsed animated scale", identity, {0.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 1.0F}, "animated scale"},
        {"overflowing blended translation", distant, {-3.0e38F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, "non-finite"},
    };
    for (const Fixture& fixture : fixtures) {
        const std::string name(fixture.name);
        const assets::Model model = rig({bone_with_transform("root", -1, fixture.bind, true)});
        const assets::Animation animation = constant_root_animation(fixture.translation, fixture.scale);
        const auto player = playback::Player::create(model, &animation);
        expect(static_cast<bool>(player), name + ": player still creates");
        if (!player) continue;
        const auto zero = player.value().sample({0.5F, playback::PlaybackMode::clamp, 0.0F});
        expect(static_cast<bool>(zero), name + ": blend 0 is unaffected");
        const auto one = player.value().sample({0.5F, playback::PlaybackMode::clamp, 1.0F});
        expect(one && one.value().bones[1].local_asset == fixture.bind, name + ": blend 1 keeps the exact bind");
        expect(static_cast<bool>(player.value().sample_tick(1U, 2U)), name + ": sample_tick is unaffected");
        for (const float blend : {0.25F, 0.5F}) {
            const auto pose = player.value().sample({0.5F, playback::PlaybackMode::clamp, blend});
            const std::string label = name + " at blend " + std::to_string(blend);
            expect(!pose, label + ": intermediate blend fails closed");
            if (pose) continue;
            expect(pose.error().code == unsupported_bind_blend, label + ": uses the unsupported bind-blend code");
            expect(pose.error().message.find("'root'") != std::string::npos, label + ": names the bone");
            expect(pose.error().message.find(fixture.rule) != std::string::npos, label + ": names the failed rule");
        }
    }
}

bool rejects_origin(const playback::Player& player, const playback::Pose& pose, const std::string_view name) {
    const auto result = player.attachment(pose, name, playback::AttachmentSpace::model);
    return !result && result.error().code == playback::diagnostic_codes::invalid_request;
}
bool accepts_origin(const playback::Player& player, const playback::Pose& pose, const std::string_view name) {
    return static_cast<bool>(player.attachment(pose, name, playback::AttachmentSpace::model));
}

void test_attachment_pose_origin() {
    const assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const assets::Animation animation = with_still_hand(animation_data());
    auto owner_result = playback::Player::create(model, &animation);
    auto twin_result = playback::Player::create(model, &animation);
    auto clipless_result = playback::Player::create(model);
    auto clipless_twin_result = playback::Player::create(model);
    expect(owner_result && twin_result && clipless_result && clipless_twin_result, "pose-origin players create");
    if (!owner_result || !twin_result || !clipless_result || !clipless_twin_result) return;
    const playback::Player& owner = owner_result.value();
    const playback::Player& twin = twin_result.value();
    const playback::Player& clipless = clipless_result.value();
    const playback::Player& clipless_twin = clipless_twin_result.value();

    // Every sampling route stamps the creating player's origin; an
    // independently created player of the same model rejects it.
    struct Route final { std::string_view name; eawr::core::Result<playback::Pose> pose; const playback::Player* own; const playback::Player* other; };
    Route routes[] = {
        {"sample interpolated", owner.sample({0.5F, playback::PlaybackMode::loop, 0.0F}), &owner, &twin},
        {"sample blend-to-bind endpoint", owner.sample({1.0F, playback::PlaybackMode::clamp, 1.0F}), &owner, &twin},
        {"sample_tick clip", owner.sample_tick(3U, 2U), &owner, &twin},
        {"sample clipless bind", clipless.sample({}), &clipless, &clipless_twin},
        {"sample_tick clipless bind", clipless.sample_tick(7U, 30U), &clipless, &clipless_twin},
    };
    for (const Route& route : routes) {
        const std::string name(route.name);
        expect(static_cast<bool>(route.pose), name + ": pose samples");
        if (!route.pose) continue;
        expect(accepts_origin(*route.own, route.pose.value(), "hand"), name + ": creating player accepts its pose");
        expect(rejects_origin(*route.other, route.pose.value(), "hand"), name + ": identical independent player rejects the pose");
    }

    const auto pose = owner.sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    if (!pose) { expect(false, "pose-origin reference pose samples"); return; }

    const playback::Pose copied = pose.value();
    expect(accepts_origin(owner, copied, "hand"), "copied pose retains its origin");
    expect(rejects_origin(twin, copied, "hand"), "copied pose remains foreign to an identical twin");
    playback::Pose assigned; assigned = copied;
    expect(accepts_origin(owner, assigned, "hand"), "copy-assigned pose retains its origin");
    expect(copied.bones[2].model_asset == pose.value().bones[2].model_asset, "copied pose matrices remain public values");

    playback::Pose fabricated; fabricated.bones.resize(model.bones.size());
    for (auto& entry : fabricated.bones) entry.model_asset = playback::Player::identity_matrix();
    expect(rejects_origin(owner, fabricated, "hand"), "fabricated equal-size pose is rejected");
    expect(rejects_origin(clipless, fabricated, "hand"), "fabricated equal-size pose is rejected by a clipless player");
    playback::Pose defaulted;
    expect(rejects_origin(owner, defaulted, "hand"), "default pose is rejected");
    playback::Pose resized_default; resized_default.bones.resize(model.bones.size());
    expect(rejects_origin(owner, resized_default, "hand"), "default pose resized to the bone count is rejected");

    const assets::Model reversed = rig({bone("hand", -1), bone("root", 0, 2.0F)});
    const auto reversed_player = playback::Player::create(reversed);
    const auto reversed_pose = reversed_player ? reversed_player.value().sample({})
        : eawr::core::Result<playback::Pose>::failure(reversed_player.error());
    expect(static_cast<bool>(reversed_pose), "reversed-name skeleton samples");
    if (reversed_pose) {
        expect(accepts_origin(reversed_player.value(), reversed_pose.value(), "hand"), "reversed skeleton accepts its own pose");
        expect(rejects_origin(owner, reversed_pose.value(), "hand"), "same-size reversed skeleton pose is rejected");
        expect(rejects_origin(clipless, reversed_pose.value(), "hand"), "same-size reversed skeleton pose is rejected by a bind player");
    }

    // Move construction transfers the origin: the destination accepts the
    // source's earlier poses and the moved-from player no longer does.
    auto source_result = playback::Player::create(model, &animation);
    if (!source_result) { expect(false, "move-construction source creates"); return; }
    const auto source_pose = source_result.value().sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    if (!source_pose) { expect(false, "move-construction source pose samples"); return; }
    playback::Player moved(std::move(source_result.value()));
    expect(accepts_origin(moved, source_pose.value(), "hand"), "move construction transfers the origin");
    expect(rejects_origin(twin, source_pose.value(), "hand"), "moved origin remains foreign to a twin");
    expect(rejects_origin(source_result.value(), source_pose.value(), "hand"), "moved-from player no longer accepts the pose");
    const auto moved_pose = moved.sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    expect(moved_pose && accepts_origin(moved, moved_pose.value(), "hand")
        && rejects_origin(twin, moved_pose.value(), "hand"), "moved player stamps the transferred origin");

    // Move assignment replaces the destination origin with the source origin.
    auto target_result = playback::Player::create(model, &animation);
    auto assigned_source_result = playback::Player::create(model, &animation);
    if (!target_result || !assigned_source_result) { expect(false, "move-assignment players create"); return; }
    playback::Player& target = target_result.value();
    const auto old_target_pose = target.sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    const auto assigned_source_pose = assigned_source_result.value().sample({1.0F, playback::PlaybackMode::clamp, 1.0F});
    if (!old_target_pose || !assigned_source_pose) { expect(false, "move-assignment poses sample"); return; }
    expect(accepts_origin(target, old_target_pose.value(), "hand"), "target accepts its own pose before assignment");
    target = std::move(assigned_source_result.value());
    expect(accepts_origin(target, assigned_source_pose.value(), "hand"), "move assignment transfers the source origin");
    expect(rejects_origin(target, old_target_pose.value(), "hand"), "move assignment retires the destination's old origin");

    // Returned values own their data after the Player is destroyed.
    playback::AttachmentTransform retained;
    playback::Pose retained_pose;
    Matrix expected{};
    {
        auto scoped = playback::Player::create(model, &animation);
        if (!scoped) { expect(false, "scoped player creates"); return; }
        const auto scoped_pose = scoped.value().sample({0.5F, playback::PlaybackMode::loop, 0.0F});
        if (!scoped_pose) { expect(false, "scoped pose samples"); return; }
        retained_pose = scoped_pose.value();
        expected = playback::Player::asset_to_render_transform(scoped_pose.value().bones[2].model_asset);
        const auto scoped_attachment = scoped.value().attachment(scoped_pose.value(), "hand", playback::AttachmentSpace::model);
        if (!scoped_attachment) { expect(false, "scoped attachment resolves"); return; }
        retained = scoped_attachment.value();
    }
    expect(retained.space == playback::AttachmentSpace::model && retained.column_major == expected,
        "attachment transform is retained after player destruction");
    expect(close(retained_pose.bones[2].model_asset[12], 5.0F), "pose matrices remain readable after player destruction");
    expect(rejects_origin(owner, retained_pose, "hand"), "pose from a destroyed player is foreign to a live player");
}

// A rigid ALO mesh stores its vertices in its bone's space; the palette maps
// bind model space. Moving the vertex to bind space first must place it by its
// bone's bind transform at rest and by the animated transform under a clip.
void test_rigid_vertex_to_bind() {
    // Bind = T(5,0,0) * Rz(90) * S(2,1,1): columns (0,2,0), (-1,0,0), (0,0,1).
    const Matrix bind{0.0F, 2.0F, 0.0F, 0.0F, -1.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F, 5.0F, 0.0F, 0.0F, 1.0F};
    assets::Vertex vertex;
    vertex.position = {1.0F, 1.0F, 1.0F};
    vertex.normal = {1.0F, 1.0F, 0.0F};
    vertex.tangent = {1.0F, -1.0F, 0.0F};
    vertex.binormal = {0.0F, 0.0F, 1.0F};
    vertex.texcoord[0] = {0.25F, 0.75F};
    const assets::Vertex placed = playback::Player::rigid_vertex_to_bind(bind, vertex);
    expect(close(placed.position.x, 4.0F) && close(placed.position.y, 2.0F) && close(placed.position.z, 1.0F),
        "rigid vertex position takes the full bind transform");
    expect(close(placed.tangent.x, 1.0F) && close(placed.tangent.y, 2.0F) && close(placed.tangent.z, 0.0F),
        "rigid tangent takes the linear part only");
    const auto dot = [](const assets::Vec3f a, const assets::Vec3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    expect(close(dot(placed.normal, placed.tangent), 0.0F) && close(dot(placed.normal, placed.binormal), 0.0F),
        "rigid normal stays perpendicular to the transformed surface under non-uniform scale");
    expect(dot(placed.normal, {-1.0F, 2.0F, 0.0F}) > 0.0F, "rigid normal keeps its outward side");
    expect(close(placed.texcoord[0].x, 0.25F) && close(placed.texcoord[0].y, 0.75F), "non-geometric attributes pass through");

    const Matrix mirror{-1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F};
    assets::Vertex facing;
    facing.normal = {1.0F, 0.0F, 0.0F};
    const assets::Vertex mirrored = playback::Player::rigid_vertex_to_bind(mirror, facing);
    expect(close(mirrored.normal.x, -1.0F) && close(mirrored.normal.y, 0.0F), "a mirrored bind keeps the normal outward");

    const Matrix shear{-2, 0, 0, 0, 1, 3, 0, 0, 0, 2, 4, 0, 5, -1, 9, 1};
    const playback::detail::RigidBasis surface(shear);
    const auto point = surface.point({1, 2, -1});
    const auto direction = surface.direction({1, 2, -1});
    const auto normal = surface.normal({1, 2, -1});
    expect(point.x == 5 && point.y == 3 && point.z == 5 && direction.x == 0 && direction.y == 4 && direction.z == -4,
        "one rigid basis applies translation only to positions");
    expect(normal.x == -12 && normal.y == 20 && normal.z == -16,
        "mirrored shear keeps the signed cofactor normal");
    const Matrix singular{0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1};
    const auto collapsed = playback::detail::RigidBasis(singular).normal({1, 2, 3});
    expect(collapsed.x == 6 && collapsed.y == 0 && collapsed.z == 0,
        "a collapsed axis keeps the finite cofactor without dividing by the determinant");

    // Through the player: the hand bone binds at x = 2 and the clip moves the
    // root, so a rigid vertex near the hand's origin must stay on the hand.
    const assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const assets::Animation animation = with_still_hand(animation_data());
    const auto player = playback::Player::create(model, &animation);
    expect(static_cast<bool>(player), "rigid placement player creates");
    if (!player) return;
    const auto rest = player.value().sample({});
    const auto moved = player.value().sample({0.5F, playback::PlaybackMode::loop, 0.0F});
    expect(rest && moved, "rigid placement poses sample");
    if (!rest || !moved) return;
    assets::Vertex local;
    local.position = {0.5F, 0.0F, 0.0F};
    const assets::Vertex bind_space = playback::Player::rigid_vertex_to_bind(rest.value().bones[2].model_asset, local);
    expect(close(bind_space.position.x, 2.5F), "rest: a rigid vertex draws at its bone, not at the model origin");
    const auto apply = [](const Matrix& m, const assets::Vec3f p) {
        return assets::Vec3f{m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                             m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    };
    const assets::Vec3f through_palette = apply(moved.value().bones[2].skin_asset, bind_space.position);
    const assets::Vec3f through_bone = apply(moved.value().bones[2].model_asset, local.position);
    expect(close(through_palette.x, through_bone.x) && close(through_palette.y, through_bone.y)
        && close(through_palette.z, through_bone.z), "animated: the palette places a bind-space rigid vertex on the animated bone");
}

void test_rigid_instance_routes() {
    assets::Model model;
    model.bones = {bone("root", -1), bone("attached", 0, 5.0F)};
    assets::Mesh rigid;
    rigid.bone = 1;
    assets::Vertex local;
    local.position = {2.0F, 0.0F, 0.0F};
    rigid.submeshes.push_back({});
    rigid.submeshes.front().vertices.push_back(local);
    model.meshes.push_back(rigid);
    const auto rest = playback::Player::create(model).value().sample({});
    const float instance_x = 10.0F;
    const float rigid_draw_x = instance_x + playback::Player::rigid_vertex_to_bind(
        rest.value().bones[1].model_asset, local).position.x;
    expect(close(rigid_draw_x, 17.0F),
        "bone-space rigid mesh takes its non-identity bind once through a map instance");

    // A skin-mapped vertex is already in bind-model space. At rest its skin
    // matrix is identity, even when the same non-identity bone owns the mesh.
    model.meshes.front().submeshes.front().skin_bones = {1};
    assets::Vertex bind_model;
    bind_model.position = {7.0F, 0.0F, 0.0F};
    const float skinned_draw_x = instance_x + bind_model.position.x *
        rest.value().bones[1].skin_asset[0] + rest.value().bones[1].skin_asset[12];
    expect(close(skinned_draw_x, 17.0F),
        "model-space skinned mesh takes no extra bind through a map instance");
}
void test_sample_position() {
    const assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const assets::Animation animation = with_still_hand(animation_data());
    const auto player = playback::Player::create(model, &animation);
    expect(static_cast<bool>(player), "position player creates");
    if (!player) return;
    const playback::Player& clip = player.value();
    expect(clip.playable_frames() == 2U && clip.frames_per_second() == 1.0F, "clip length and rate are exposed");
    const auto x_at = [&](const std::uint64_t position, const std::uint32_t subdivisions) -> std::optional<float> {
        const auto pose = clip.sample_position(position, subdivisions);
        if (!pose) return std::nullopt;
        return pose.value().bones[1].model_asset[12];
    };
    expect(x_at(0U, 4U) && close(*x_at(0U, 4U), 0.0F), "position 0 is frame 0");
    expect(x_at(2U, 4U) && close(*x_at(2U, 4U), 5.0F), "a quarter-frame subdivision interpolates");
    expect(x_at(4U, 4U) && close(*x_at(4U, 4U), 10.0F), "position 4/4 is frame 1");
    expect(x_at(8U, 4U) && close(*x_at(8U, 4U), 0.0F), "the end position is the last stored frame");
    expect(!clip.sample_position(9U, 4U), "a position past the end fails");
    expect(!clip.sample_position(1U, 0U), "zero subdivisions fail");
    const auto sampled = clip.sample_position(2U, 4U);
    expect(sampled && clip.sampled(sampled.value()) && close(sampled.value().sampled_time_seconds, 0.5F),
           "a position pose carries this player's origin and its clip time");
    bool matches = true;
    for (std::uint64_t tick = 0; tick < 130U; ++tick) {
        const auto by_tick = clip.sample_tick(tick, 30U);
        const auto by_position = x_at(tick % 60U, 30U);
        matches = matches && by_tick && by_position && close(by_tick.value().bones[1].model_asset[12], *by_position);
    }
    expect(matches, "a reduced tick position samples exactly as sample_tick");
    const auto bind_only = playback::Player::create(model);
    expect(bind_only && bind_only.value().sample_position(0U, 30U), "a clipless player samples its bind pose");
}
void test_interrupted_land_blend() {
    const auto model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const auto clip = with_still_hand(animation_data());
    const auto bound = playback::Player::create(model, &clip);
    expect(static_cast<bool>(bound), "stance rig binds");
    if (!bound) return;
    const auto& player = bound.value();
    // Sample distinct, fixed poses on the same rig to isolate the discontinuity.
    // The root translates 10 units across one frame, so even a full stance
    // change over 15 ticks can move it by at most 10/15 units per tick.
    constexpr std::uint64_t stand = 0, cover = playback::land_clip_subdivisions, step = cover * 3 / 4;
    const auto run = [&](std::uint64_t start, std::uint64_t from, std::uint64_t to,
                         std::uint64_t delay, std::uint64_t next, bool interrupt_again) {
        playback::LandBlend blend;
        playback::Pose pose, scratch;
        auto current = from, outgoing = from;
        const auto change = [&](std::uint64_t tick, std::uint64_t target) {
            blend.begin(tick, 15, &player, current, &player, outgoing, scratch);
            outgoing = current;
            current = target;
        };
        const auto sample = [&](std::uint64_t tick, double fraction) {
            const auto weight = blend.weight(tick, fraction);
            const bool ok = weight > 0 ? blend.sample(player, current, &player, outgoing, weight, pose)
                : static_cast<bool>(player.sample_position(current, playback::land_clip_subdivisions, pose));
            expect(ok, "interrupted stance samples");
            return ok ? pose.bones[1].local_asset[12] : -100.0F;
        };
        change(start, to);
        float previous = sample(start, 0), max_delta = 0;
        for (auto tick = start + 1; tick <= start + delay + 16; ++tick) {
            const float edge = sample(tick - 1, 0.999);
            if (tick == start + delay) {
                // Negative control: the old switch started at the unblended
                // target. Each sequence must expose that jump at this edge.
                const auto old = player.sample_position(current, playback::land_clip_subdivisions);
                expect(old && std::abs(old.value().bones[1].local_asset[12] - previous) > 10.0F / 15,
                    "the discarded outgoing stance would exceed the per-frame limit");
                change(tick, next);
            }
            if (interrupt_again && tick == start + delay + 1) change(tick, to);
            const float now = sample(tick, 0);
            expect(std::abs(now - edge) < 0.001F, "fractional pose joins the next committed frame");
            const float delta = std::abs(now - previous);
            if (delta > max_delta) max_delta = delta;
            previous = now;
        }
        expect(max_delta <= 10.0F / 15 + 0.0001F, "redirecting a stance never skips a frame of motion");
        const auto target = interrupt_again ? to : next;
        expect(close(previous, 10.0F * static_cast<float>(target) / static_cast<float>(cover)),
            "redirected blend reaches its destination");
    };
    run(112, stand, cover, 3, step, true); // 1737: starts stepping at 115 and stops at 116
    run(112, stand, cover, 3, stand, false); // cancel while lowering
    run(187, cover, stand, 1, step, false); // 1733: return step at 188
}

void test_clip_blend() {
    assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const auto clip = with_still_hand(animation_data());
    const auto first = playback::Player::create(model, &clip);
    const auto second = playback::Player::create(model, &clip);
    expect(first && second, "blend players create");
    if (!first || !second) return;
    const auto mixed = first.value().sample_blend(0, second.value(), 1, 1, 0.5F);
    expect(static_cast<bool>(mixed), "two clip positions blend");
    if (mixed) {
        expect(close(mixed.value().bones[1].local_asset[12], 5.0F), "blend interpolates local translation");
        expect(close(mixed.value().bones[1].local_asset[0], 0.0F), "blend normalizes interpolated rotation");
        expect(mixed.value().bones[1].visible, "blend keeps a bone visible if either clip shows it");
        expect(close(mixed.value().bones[2].model_asset[13], 2.0F), "blend rebuilds child hierarchy");
        expect(first.value().sampled(mixed.value()), "blend retains the first player's pose origin");
    }
    expect(first.value().blend_compatible(second.value()), "matching skeletons bind for blending");
    playback::Pose reused;
    const auto initial = first.value().sample_blend(0, second.value(), 1, 1, 0.5F, reused);
    const auto* storage = reused.bones.data();
    const auto again = first.value().sample_blend(0, second.value(), 1, 1, 0.5F, reused);
    expect(initial && again && storage == reused.bones.data() && mixed
        && close(reused.bones[1].local_asset[12], mixed.value().bones[1].local_asset[12]),
        "reusable blend preserves its storage and matches the value overload");
    expect(!first.value().sample_blend(0, second.value(), 1, 1, -0.1F), "blend rejects invalid weight");
    auto reflected = clip;
    reflected.tracks[0].samples[0].scale.x = -1.0F;
    const auto reflected_player = playback::Player::create(model, &reflected);
    expect(static_cast<bool>(reflected_player), "reflected animation player creates");
    if (reflected_player) {
        const auto reflected_blend = reflected_player.value().sample_blend(0, second.value(), 0, 1, 0.5F);
        expect(reflected_blend && close(reflected_blend.value().bones[1].local_asset[0], 0.0F),
            "clip blend interpolates signed animated scale without decomposing its matrix");
    }
    // UA-15: over a stride, a firing clip moves the bones it owns and leaves the ones it marks as resting.
    auto firing = clip;
    firing.tracks[0].rests_in_base_pose = true; // the hull: its own samples would move it to 10
    for (auto& sample : firing.tracks[1].samples) { sample.translation.x = 7.0F; sample.visible = false; }
    const auto gun = playback::Player::create(model, &firing);
    expect(static_cast<bool>(gun), "firing clip binds");
    auto stride = first.value().sample_position(1, 2); // halfway to the second frame: the hull at 5, a quarter turn
    if (gun && stride) {
        const auto before = stride.value();
        expect(static_cast<bool>(gun.value().layer_position(1, 1, stride.value())), "a firing clip layers over a stride");
        const auto& posed = stride.value().bones;
        expect(posed[1].local_asset == before.bones[1].local_asset, "a resting bone keeps the stride below");
        expect_matrix_close(posed[1].model_asset, before.bones[1].model_asset, "a resting bone keeps its place");
        expect(close(posed[2].local_asset[12], 7.0F), "the fired bone takes the firing clip");
        expect(close(posed[2].model_asset[12], 5.0F) && close(posed[2].model_asset[13], 7.0F),
            "the fired bone still rides on the striding hull");
        expect(close(posed[2].skin_asset[12], 5.0F) && close(posed[2].skin_asset[13], 5.0F), "the layer rebuilds the skin palette");
        expect(!posed[2].visible && !posed[1].visible, "the layer hides a bone it hides against the model");
        expect(first.value().sampled(stride.value()), "the layered pose still belongs to the clip below");
        auto kept = before;
        expect(!gun.value().layer_position(9, 1, kept) && kept.bones[2].local_asset == before.bones[2].local_asset,
            "a layer past its last frame changes nothing");
    }
    model.bones[1].name = "other";
    const auto incompatible = playback::Player::create(model);
    expect(incompatible && !first.value().blend_compatible(incompatible.value())
        && !first.value().sample_blend(0, incompatible.value(), 0, 1, 0.5F),
        "blend rejects a different skeleton");
}
} // namespace

// pf-mem-9: one shared bind Player per model key; poses stay byte-identical to an independent Player's.
void test_player_share() {
    assets::Model model; model.bones = {bone("root", -1), bone("hand", 0, 2.0F)};
    assets::Model other; other.bones = {bone("root", -1)};
    playback::PlayerShare share;
    const auto first = share.bind("ships/a.alo", model);
    const auto second = share.bind("ships/a.alo", model);
    const auto third = share.bind("ships/b.alo", other);
    expect(first && first == second, "one model key shares one Player by address");
    expect(third && third != first && share.size() == 2U, "another model key gets its own Player");
    assets::Model broken; broken.bones = {bone("root", 5)};
    expect(!share.bind("ships/broken.alo", broken) && share.size() == 2U, "a failed create is not cached");
    const auto independent = playback::Player::create(model);
    if (!first || !independent) return;
    const auto shared_pose = first->sample({});
    const auto own_pose = independent.value().sample({});
    expect(shared_pose && own_pose && shared_pose.value().bones.size() == own_pose.value().bones.size()
        && std::memcmp(shared_pose.value().bones.data(), own_pose.value().bones.data(),
            own_pose.value().bones.size() * sizeof(playback::BonePose)) == 0,
        "a shared Player samples byte-identical bone poses");
    // Two bindings sharing the Player each keep their own pose storage.
    auto pose_a = first->sample({}); auto pose_b = second->sample({});
    expect(pose_a && pose_b && pose_a.value().bones.data() != pose_b.value().bones.data(), "poses are per binding");
    // The census reaches the shared Player twice but counts it once.
    diagnostics::OwnerCensus census(1U << 10, 1U << 4);
    first->owner_census(census); second->owner_census(census);
    const auto& parts = census.player_parts();
    expect(parts.references == 2U && parts.players == 1U && parts.bones == 2U && parts.bone_bytes > 0U,
        "census counts a shared Player once and reports references separately");
    share.clear();
    expect(share.size() == 0U && first->bone_count() == 2U, "clear() keeps held Players alive");
}

namespace {
// pf-anim-elide: a channel whose stored frames are bit-equal keeps one value; poses stay byte-identical to the
// per-frame layout. Clip B differs from clip A only in its last stored frame (never sampled below), which turns
// every channel non-constant, so A takes the elided path and B the full per-frame path over the same sampled values.
assets::Animation elide_clip(const bool vary_last_frame) {
    assets::Animation value;
    value.source.logical_path = vary_last_frame ? "elide_full.ala" : "elide_const.ala";
    value.stored_frame_count = 6; value.playable_frame_count = 4;
    value.frames_per_second = 1.0F; value.duration_seconds = 4.0F;
    for (std::uint32_t index = 0; index < 2U; ++index) {
        assets::AnimationTrack item = track(index, index == 0U ? "root" : "hand");
        item.samples.clear();
        for (std::uint32_t frame = 0; frame < 6U; ++frame) {
            const float moving = index == 0U ? static_cast<float>(frame) * 1.5F + 0.25F : 3.0F;
            assets::AnimationSample sample{{moving, 2.0F, -1.0F}, {1.0F, 1.5F, 1.0F},
                {0.0F, 0.70710678F, 0.0F, 0.70710678F}, true};
            if (vary_last_frame && frame == 5U) {
                sample.translation.y += 1.0F; sample.scale.x += 0.5F; sample.rotation.x = 0.1F; sample.visible = false;
            }
            item.samples.push_back(sample);
        }
        value.tracks.push_back(std::move(item));
    }
    return value;
}

void test_channel_elision() {
    const assets::Model model = rig({bone("root", -1), bone("hand", 0, 2.0F)});
    const assets::Animation constant_clip = elide_clip(false), full_clip = elide_clip(true);
    const auto elided = playback::Player::create(model, &constant_clip);
    const auto full = playback::Player::create(model, &full_clip);
    expect(elided && full, "elision clips create");
    if (!elided || !full) return;
    bool identical = true;
    for (int step = 0; step <= 28; ++step) {
        const playback::SampleRequest request{static_cast<float>(step) * 0.125F, playback::PlaybackMode::loop, 0.0F};
        const auto left = elided.value().sample(request), right = full.value().sample(request);
        identical = identical && left && right && left.value().bones.size() == right.value().bones.size()
            && std::memcmp(left.value().bones.data(), right.value().bones.data(),
                right.value().bones.size() * sizeof(playback::BonePose)) == 0;
    }
    expect(identical, "elided channels sample byte-identical poses to the per-frame layout");
    diagnostics::OwnerCensus census_a(1U << 10, 1U << 4), census_b(1U << 10, 1U << 4);
    elided.value().owner_census(census_a); full.value().owner_census(census_b);
    const auto& a = census_a.player_parts();
    const auto& b = census_b.player_parts();
    expect(a.tracks == 2U && a.constant_translation == 1U && a.constant_scale == 2U && a.constant_rotation == 2U
        && a.constant_visible == 2U, "census counts constant channels per track");
    expect(b.constant_translation == 0U && b.constant_scale == 0U && b.constant_rotation == 0U
        && b.constant_visible == 0U, "a varying last frame defeats every elision");
    expect(a.unelided_sample_bytes == b.unelided_sample_bytes
        && a.unelided_sample_bytes == 12U * sizeof(assets::AnimationSample)
        && a.sample_bytes < b.sample_bytes, "elision stores fewer sample bytes than the per-frame layout");
}
} // namespace

int main() {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    test_sample_position();
    test_clip_blend();
    test_interrupted_land_blend();
    test_channel_elision();
    test_rigid_vertex_to_bind();
    test_rigid_instance_routes();
    test_bind_identity_and_missing_tracks();
    test_rotation_interpolation_hierarchy_loop_and_attachments();
    test_validation_and_blend();
    test_attachment_finite_validation();
    test_exact_bind_fade_endpoint();
    test_supported_intermediate_bind_blend();
    test_unsupported_intermediate_bind_blend();
    test_attachment_pose_origin();
    test_player_share();
    if (failures != 0) return EXIT_FAILURE;
    std::cout << "animation CPU contracts passed\n";
    return EXIT_SUCCESS;
}
