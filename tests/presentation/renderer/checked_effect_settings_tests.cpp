// CEV-12: the drawing settings written into the list of accepted effect versions, against those of the shader of ours that draws
// each of them. No game file is read: a new line that differs turns red here.

#include "eawr/assets/effect_version.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/checked_effects.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "legacy/registry.hpp"
#include "shader_adapter.hpp"
#include "../../../apps/viewer/src/sky_dome_shader.hpp"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace backend = eawr::presentation::godot_backend;
using eawr::presentation::RenderPass;
using eawr::scene::DrawBlend;
using eawr::scene::DrawPhase;
using eawr::scene::DrawSettings;
using eawr::scene::HiddenFaces;

int failures{};

void check(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

// The settings of our shader in the words of the list. A word the list does not have makes the comparison red.
struct Ours final {
    std::string text;
    DrawPhase phase{DrawPhase::solid};
    std::optional<bool> takes_shadows; // none: nothing of the background stands in the shadow of a unit
};

// Where ours is drawn. The render pass alone does not say it: a surface that blends nothing and writes depth looks the same
// wherever it is drawn, so some see-through effects and the ground props go through the solid pass.
[[nodiscard]] DrawPhase our_phase(const std::string_view program, const RenderPass pass) {
    if (pass == RenderPass::transparent) return program == "MeshHeat.fx" ? DrawPhase::heat : DrawPhase::see_through;
    for (const std::string_view ground : {"TerrainMeshBump.fx", "TerrainMeshGloss.fx"}) if (program == ground) return DrawPhase::terrain_mesh;
    for (const std::string_view late : {"Tree.fx", "MeshGlow.fx", "MeshGlowBrightness.fx"}) if (program == late) return DrawPhase::see_through;
    return DrawPhase::solid;
}

[[nodiscard]] std::optional<Ours> our_shader(const std::string& name) {
    if (const auto* selector = eawr::scene::find_legacy_selector(name)) {
        const RenderPass pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
        const DrawPhase phase = our_phase(selector->program, pass);
        if (const auto* family = backend::legacy::find_family(selector->program, selector->technique))
            return Ours{std::string(family->shader(pass)), phase, family->receives_shadows};
        // The three first shaders have no row in the table of families (GodotRenderer::Impl::legacy_shader_source).
        if (selector->program == "MeshGloss.fx") return Ours{std::string(backend::meshgloss_shader_opaque), phase, true};
        if (selector->program == "MeshAlpha.fx") {
            eawr::presentation::MaterialDescription glass;
            glass.program = "MeshAlpha.fx";
            glass.pass = pass;
            return Ours{std::string(backend::fixed_mesh_shader_alpha), phase, backend::legacy::receives_shadows(glass)};
        }
        if (selector->program == "RSkinGloss.fx") return Ours{std::string(backend::rskin_shader_opaque), phase, true};
        return std::nullopt;
    }
    if (eawr::scene::is_planet_effect(name))
        return Ours{std::string(eawr::presentation::space::environment_effect_shader(eawr::presentation::space::planet_route_id, false)),
            DrawPhase::solid, std::nullopt};
    if (name == "skydome.fx") return Ours{std::string(backend::skydome_cloud_shader), DrawPhase::solid, std::nullopt};
    return std::nullopt;
}

[[nodiscard]] std::string word(const DrawPhase phase) {
    switch (phase) {
    case DrawPhase::terrain_mesh: return "terrain_mesh";
    case DrawPhase::solid: return "solid";
    case DrawPhase::see_through: return "see_through";
    case DrawPhase::heat: return "heat";
    }
    return "?";
}

// The words of the render mode, each exactly once.
[[nodiscard]] std::multiset<std::string> modes_of(const std::string& text) {
    std::multiset<std::string> result;
    static const std::regex line("render_mode ([^;]*);"), each("[a-z_]+");
    std::smatch found;
    if (!std::regex_search(text, found, line)) return result;
    const std::string modes = found[1];
    for (auto at = std::sregex_iterator(modes.begin(), modes.end(), each); at != std::sregex_iterator(); ++at) result.insert(at->str());
    return result;
}

// Which one of `words` the modes hold; "nothing" without one, "several" with more.
[[nodiscard]] std::string one_of(std::multiset<std::string>& modes, const std::initializer_list<std::string_view> words) {
    std::string result = "nothing";
    for (const std::string_view candidate : words) {
        const std::size_t count = modes.erase(std::string(candidate));
        if (count != 0U) result = count == 1U && result == "nothing" ? std::string(candidate) : "several";
    }
    return result;
}

// The alpha up to which a texel is thrown away, "0" without a cut. Only the two forms ours are written in count, with their direction.
[[nodiscard]] std::string cut_of(const std::string& text) {
    static const std::regex any("discard|ALPHA_SCISSOR_THRESHOLD"), thrown(R"(if \([a-z_]+ <= ([0-9]+)\.0 / 255\.0\) \{\s*discard;\s*\})"),
        scissor(R"(ALPHA_SCISSOR_THRESHOLD = ([0-9]+)\.5 / 255\.0;)");
    const auto cuts = std::distance(std::sregex_iterator(text.begin(), text.end(), any), std::sregex_iterator());
    if (cuts == 0) return "0";
    std::smatch found;
    if (cuts == 1 && (std::regex_search(text, found, thrown) || std::regex_search(text, found, scissor))) return found[1];
    return "another cut";
}

// Every difference between the settings of a file and those of our shader, with both values; empty when there is none.
[[nodiscard]] std::string differences(const DrawSettings& file, const Ours& ours) {
    std::string result;
    const auto compare = [&result](const std::string_view name, const std::string& wanted, const std::string& found) {
        if (wanted != found) result += (result.empty() ? "" : "; ") + std::string(name) + ": file " + wanted + ", ours " + found;
    };
    auto modes = modes_of(ours.text);
    compare("phase", word(file.phase), word(ours.phase));
    compare("depth", file.writes_depth ? "depth_draw_always" : "depth_draw_never", one_of(modes, {"depth_draw_always", "depth_draw_never", "depth_draw_opaque"}));
    // A solid object that blends and writes depth does so with the strength of the object: at full strength nothing shows through.
    // Our solid surfaces fade through the engine (FW-19), so their text does not blend.
    const bool by_strength = file.blend == DrawBlend::with_strength
        || (file.blend == DrawBlend::mix && file.phase == DrawPhase::solid && file.writes_depth);
    compare("blending", file.blend == DrawBlend::none || by_strength ? "nothing" : file.blend == DrawBlend::add ? "blend_add" : "blend_mix",
        one_of(modes, {"blend_mix", "blend_add", "blend_sub", "blend_mul", "blend_premul_alpha", "blend_disabled"}));
    compare("alpha limit", std::to_string(file.alpha_limit), cut_of(ours.text));
    compare("hidden faces", file.hides == HiddenFaces::back ? "cull_back" : "cull_disabled", one_of(modes, {"cull_back", "cull_front", "cull_disabled"}));
    // What is left changes neither order, depth nor cover: every one of our texts is unlit and tests depth as usual.
    for (const char* usual : {"unshaded", "fog_disabled", "depth_test_default"}) modes.erase(std::string(usual));
    compare("other modes", "none", modes.empty() ? "none" : *modes.begin());
    // The shadows of the units fall on what is drawn before them.
    if (ours.takes_shadows) compare("unit shadows", file.phase == DrawPhase::solid || file.phase == DrawPhase::terrain_mesh ? "yes" : "no", *ours.takes_shadows ? "yes" : "no");
    return result;
}

// The accepted differences, by name and with both values: an entry holds for exactly this difference and for no other. A new one
// belongs here only with its reason; else the version gets no line.
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> accepted{{
    {"grass", "hidden faces: file cull_back, ours cull_disabled"}, // a card turns its front to the camera (G-03), so its back never shows
    // The original draws this glass with the ground props, ours after the solid objects (#12982).
    {"meshadditivereflection", "phase: file terrain_mesh, ours see_through; unit shadows: file yes, ours no"},
    {"skydome", "hidden faces: file cull_back, ours cull_disabled"}, // every dome faces inward and the camera stands inside
    {"stargate3", "unit shadows: file yes, ours no"}, // an object of space maps, where no unit throws a shadow on another
    {"meshglossforstarfields", "not compared"}, // the text of the star sky stands in the viewer; it lies behind everything (BP-75)
}};

[[nodiscard]] std::string_view accepted_for(const std::string_view effect) {
    for (const auto& [name, difference] : accepted) if (name == effect) return difference;
    return {};
}

// What the test says about a line: empty when the line may stand.
[[nodiscard]] std::string verdict(const std::string_view effect, const DrawSettings& draws, const std::optional<Ours>& ours) {
    const std::string found = ours ? differences(draws, *ours) : "not compared";
    const std::string_view expected = accepted_for(effect);
    return found == expected ? std::string() : "found [" + found + "], accepted is [" + std::string(expected) + "]";
}

[[nodiscard]] DrawSettings settings_of(const std::string_view effect) {
    for (const auto& row : eawr::scene::checked_effects()) if (row.effect == effect) return row.draws;
    check(false, std::string(effect) + ": there is a line to try");
    return {};
}

// Wrong shaders and wrong lines: each must be red, also where the effect has an accepted difference.
void wrong_ones_are_red() {
    const auto broken = [](const std::string_view effect, const std::string_view from, const std::string_view to) {
        auto ours = our_shader(std::string(effect) + ".fx");
        const auto at = ours ? ours->text.find(from) : std::string::npos;
        check(at != std::string::npos, std::string(effect) + ": its text holds " + std::string(from));
        if (at == std::string::npos) return;
        ours->text.replace(at, from.size(), to);
        check(!verdict(effect, settings_of(effect), ours).empty(), std::string(effect) + ": " + std::string(to) + " in place of " + std::string(from) + " is red");
    };
    broken("tree", "cull_back", "cull_front");
    broken("grass", "cull_disabled", "cull_front");
    broken("grass", "alpha <= 8.0", "alpha >= 8.0");
    broken("grass", "alpha <= 8.0", "alpha <= 9.0");
    broken("grass", "discard;", "ALPHA = 0.0;");
    broken("tree", "128.5", "127.5");
    broken("meshgloss", "depth_draw_always", "depth_draw_never");
    broken("meshgloss", "depth_test_default", "depth_test_disabled");
    broken("meshalpha", "blend_mix", "blend_add");
    broken("meshalpha", "blend_mix", "blend_mix, blend_add");

    const auto wrong_line = [](const std::string_view effect, const auto change, const std::string& what) {
        auto draws = settings_of(effect);
        change(draws);
        check(!verdict(effect, draws, our_shader(std::string(effect) + ".fx")).empty(), std::string(effect) + ": " + what + " is red");
    };
    wrong_line("grass", [](DrawSettings& line) { line.phase = DrawPhase::heat; }, "heat in place of see_through");
    wrong_line("grass", [](DrawSettings& line) { line.phase = DrawPhase::solid; line.writes_depth = true; }, "a file drawn with the solid objects");
    wrong_line("grass", [](DrawSettings& line) { line.alpha_limit = 32U; }, "another alpha limit");
    wrong_line("meshadditivereflection", [](DrawSettings& line) { line.phase = DrawPhase::solid; }, "solid in place of terrain_mesh");
    wrong_line("terrainmeshbump", [](DrawSettings& line) { line.phase = DrawPhase::solid; }, "solid in place of terrain_mesh");
    wrong_line("meshalpha", [](DrawSettings& line) { line.phase = DrawPhase::heat; }, "heat in place of see_through");
    wrong_line("meshalpha", [](DrawSettings& line) { line.phase = DrawPhase::solid; }, "solid in place of see_through");
    wrong_line("meshheat", [](DrawSettings& line) { line.phase = DrawPhase::see_through; }, "see_through in place of heat");
    wrong_line("meshshield", [](DrawSettings& line) { line.hides = HiddenFaces::back; }, "hidden back faces");
    wrong_line("meshgloss", [](DrawSettings& line) { line.blend = DrawBlend::add; }, "an added surface");
    wrong_line("skydome", [](DrawSettings& line) { line.writes_depth = true; }, "a dome that writes depth");
}

} // namespace

int main() {
    std::array<bool, accepted.size()> used{};
    for (const auto& row : eawr::scene::checked_effects()) {
        const auto ours = our_shader(row.drawn_as.empty() ? std::string(row.effect) + ".fx" : std::string(row.drawn_as));
        const std::string wrong = verdict(row.effect, row.draws, ours);
        check(wrong.empty(), std::string(row.effect) + " " + eawr::assets::to_hex(row.content) + ": " + wrong);
        for (std::size_t i = 0; i < accepted.size(); ++i) used[i] = used[i] || accepted[i].first == row.effect;
    }
    for (std::size_t i = 0; i < accepted.size(); ++i)
        check(used[i], std::string(accepted[i].first) + ": an accepted difference without a line");
    wrong_ones_are_red();
    // Both texts of a dome have the same settings.
    check(verdict("skydome", settings_of("skydome"), Ours{std::string(backend::skydome_sky_shader), DrawPhase::solid, std::nullopt}).empty(),
        "the plain dome has the settings of the one with clouds");

    if (failures == 0) std::cout << "checked effect settings: " << eawr::scene::checked_effects().size() << " versions\n";
    return failures == 0 ? 0 : 1;
}
