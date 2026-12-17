#include "eawr/presentation/ui/hud_shell_animation.hpp"
#include "ui_test_support.hpp"

#include <cmath>

// #9289 (WGP-127): the shell's clip starts when an advisor popup is accepted, plays once, and starts again from the
// first frame when another popup is accepted while it plays. Retail capture: out/pw/9289-advisor-droid/retail.md.
namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

assets::Mesh quad(std::string name, float width, float height, int bone) {
    assets::Mesh mesh;
    mesh.name = std::move(name); mesh.bone = bone;
    assets::Submesh sub;
    for (const auto p : std::array<assets::Vec2f,4>{{{0,0},{width,0},{width,height},{0,height}}}) {
        assets::Vertex vertex;
        vertex.position = {p.x,p.y,0};
        vertex.texcoord[0] = {p.x/width,-p.y/height};
        sub.vertices.push_back(vertex);
    }
    sub.indices = {0,1,2,0,2,3};
    sub.parameters.push_back({"BaseTexture",assets::ParameterKind::texture,"droid"});
    mesh.submeshes.push_back(std::move(sub));
    return mesh;
}

// root, the droid bone at (20,30) with its mesh, and a still panel on the root.
assets::Model shell_model() {
    assets::Model out;
    assets::Bone root;
    root.name = "root";
    root.relative_transform = {1,0,0,0, 0,1,0,0, 0,0,1,0};
    out.bones.push_back(root);
    auto droid = root;
    droid.name = "b_Help_Droid_Empire_ALT0"; droid.parent = 0;
    droid.relative_transform = {1,0,0,20, 0,1,0,30, 0,0,1,0};
    out.bones.push_back(droid);
    out.meshes.push_back(quad("b_Help_Droid_Empire_ALT0",10,10,1));
    out.meshes.push_back(quad("faceplate",100,50,0));
    return out;
}

// Two playable frames at 2 frames a second: rest, up by 4 units, rest (the closing sample repeats the first).
assets::Animation clip(const std::string& bone) {
    assets::Animation out;
    out.stored_frame_count = 3; out.playable_frame_count = 2;
    out.frames_per_second = 2; out.duration_seconds = 1;
    assets::AnimationTrack track;
    track.bone_name = bone; track.bone_index = 1;
    track.samples = {{{20,30,0},{1,1,1},{0,0,0,1},true},
                     {{20,34,0},{1,1,1},{0,0,0,1},true},
                     {{20,30,0},{1,1,1},{0,0,0,1},true}};
    out.tracks.push_back(track);
    return out;
}

float droid_y(const ui::ShellAnimation& animation) {
    const auto pose = animation.anchors();
    expect(pose.has_value(),"the shell's anchors sample");
    if (!pose) return -1000.0F;
    const auto* triangles = ui::ShellAnimation::triangles(pose.value().shell,"b_help_droid_empire_alt0");
    expect(triangles && !triangles->empty(),"the droid mesh is found by name, case-insensitively");
    if (!triangles || triangles->empty()) return -1000.0F;
    float low = 1.0e9F;
    for (const auto& triangle : *triangles)
        for (const auto& vertex : triangle.vertices) low = std::min(low,vertex.position.y);
    return low;
}

void clip_path() {
    expect(ui::shell_clip_path("data/art/models/i_galactic_controls.alo") == "data/art/models/i_galactic_controls_idle_00.ala",
        "the clip is the shell model's first idle clip");
    expect(ui::shell_clip_path("data/art/models/I_Mod_Shell.ALO") == "data/art/models/I_Mod_Shell_idle_00.ala",
        "a mod's own shell names its own clip, case kept");
    expect(ui::shell_clip_path("data/art.v2/models/shell") == "data/art.v2/models/shell_idle_00.ala",
        "a dot in a directory is not an extension");
}

void trigger_rules() {
    ui::ShellClipPlayback playback;
    playback.request();
    expect(playback.requests() == 0 && !playback.active(),"a shell without a clip never starts one");
    expect(!playback.advance(1.0),"and never reports a pose change");

    playback.configure(1.0);
    expect(!playback.active() && !playback.advance(0.5),"idle until a popup is accepted: no idle loop");
    playback.request(); // an accepted popup (ordinary and urgent entries make the same request)
    expect(playback.requests() == 1 && playback.active() && playback.time() == 0.0,"a popup starts the clip at its first frame");
    expect(playback.advance(0.0) && playback.time() == 0.0,"the pose at the first frame is drawn the same frame");
    expect(playback.advance(0.4) && std::abs(playback.time() - 0.4) < 1e-9 && playback.active(),"it plays in wall-clock time");
    // A popup accepted while it plays starts it again from its first frame (retail: not ignored, not queued).
    playback.request();
    expect(playback.requests() == 2 && playback.time() == 0.0 && playback.active(),"a popup during the clip restarts it");
    expect(playback.advance(0.9) && playback.active(),"the restarted clip runs its whole length again");
    expect(playback.advance(0.2) && !playback.active() && playback.completed() == 1 && playback.time() == playback.duration(),
        "it plays once and ends: the step that ends it still reports a pose change");
    expect(!playback.advance(1.0) && !playback.advance(1.0),"after the end nothing changes: no loop");
    playback.request();
    expect(playback.requests() == 3 && playback.active(),"the next message plays it again");
}

void shell_pose() {
    auto created = ui::ShellAnimation::bind(shell_model(),clip("b_Help_Droid_Empire_ALT0"),"data/art/models/shell_idle_00.ala");
    expect(created.animation && !created.notice,"a clip that binds to the shell plays");
    if (!created.animation) return;
    auto& animation = *created.animation;
    expect(animation.clip_path() == "data/art/models/shell_idle_00.ala" && animation.playback().duration() == 1.0,
        "the clip's own length");
    const float rest = droid_y(animation);
    expect(std::abs(rest - 30.0F) < 1e-4F,"idle: the model's own pose");
    animation.playback().request();
    animation.playback().advance(0.0);
    expect(std::abs(droid_y(animation) - 30.0F) < 1e-4F,"first frame");
    animation.playback().advance(0.5);
    expect(std::abs(droid_y(animation) - 34.0F) < 1e-4F,"the droid bone's own track moves its mesh");
    const auto pose = animation.anchors();
    const auto* panel = pose ? pose.value().shell.find("faceplate") : nullptr;
    expect(panel && std::abs(panel->rect.y) < 1e-4F,"a mesh whose bone has no track keeps its place");
    animation.playback().advance(0.6);
    expect(!animation.playback().active() && std::abs(droid_y(animation) - rest) < 1e-4F,"after the clip the droid is back at rest");
}

void unusable_clips() {
    auto misfit = clip("b_Help_Droid_Empire_ALT0");
    misfit.tracks.push_back(misfit.tracks.front()); // UA-14: two tracks need a three-bone shell
    auto unbound = ui::ShellAnimation::bind(shell_model(),misfit,"data/art/models/shell_idle_00.ala");
    expect(!unbound.animation && unbound.notice && unbound.notice->code == "EAWR-UI-0324",
        "a clip that does not fit the shell's skeleton leaves the shell static with one notice");
    auto empty_clip = clip("b_Help_Droid_Empire_ALT0");
    empty_clip.playable_frame_count = 0;
    auto empty = ui::ShellAnimation::bind(shell_model(),empty_clip,"data/art/models/shell_idle_00.ala");
    expect(!empty.animation && empty.notice,"a clip without frames is a notice, not an error");
}
} // namespace

void hud_shell_animation_contracts() {
    clip_path();
    trigger_rules();
    shell_pose();
    unusable_clips();
}
