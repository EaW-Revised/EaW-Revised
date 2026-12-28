// The content fingerprint of an effect file (docs/behaviour/checked-effects.md). The effect is invented; no installation is read.

#include "../support/check.hpp"
#include "../support/compiled_effect.hpp"
#include "eawr/assets/effect.hpp"
#include "eawr/assets/effect_version.hpp"

#include <cstddef>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using eawr::assets::EffectVersion;
using eawr::testing::CompiledEffect;

eawr::testing::Checker checks;
void expect(const bool condition, const std::string_view message) { checks.check(condition, message, std::cerr); }

// Of an effect that has one; a zero value stands for none.
EffectVersion version(const CompiledEffect& effect) {
    const auto bytes = effect.bytes();
    const auto parsed = eawr::assets::read_compiled_effect(bytes);
    if (!parsed) { expect(false, "the invented effect parses: " + parsed.error().message); return {}; }
    const auto result = eawr::assets::effect_version(bytes);
    expect(result.has_value(), "the invented effect has a version");
    return result.value_or(EffectVersion{});
}

void picture_contracts() {
    const EffectVersion plain = version({});
    // The values tools/shaders/effect_version.py gives for the same effect (tests/shaders/test_effect_version.py).
    expect(eawr::assets::to_hex(plain.content) == "e8f719f9a6deabb9" && eawr::assets::to_hex(plain.filter) == "e71ee1962ea1525a",
           "CEV-01: the game and the tool compute the same value, here " + eawr::assets::to_hex(plain.content) + " "
               + eawr::assets::to_hex(plain.filter));
    expect(version({.literal = 0.75F}).content != plain.content, "CEV-02: one changed constant in a program is another version");
    expect(version({.tint = 0.5F}).content != plain.content, "so is another default of a parameter that is read");
    expect(version({.blend = 0U}).content != plain.content, "another state of the pass");
    expect(version({.address = 3U}).content != plain.content, "and another address mode");
    CompiledEffect skinned, note, pictured;
    skinned.engine_note = note.engine_note = "_ALAMO_VERTEX_TYPE";
    skinned.engine_text = "SkinnedLayout";
    note.engine_text = "PlainLayout";
    pictured.picture = "invented.tga";
    expect(eawr::assets::to_hex(version(skinned).content) == "1606335ba920ff5a" && version(note).content != version(skinned).content
               && eawr::assets::to_hex(version(pictured).content) == "168f40c95e9442b1",
           "CEV-02: so are the vertex layout the engine reads from the file and a texture's default, with the tool's values");
    CompiledEffect rebuilt;
    rebuilt.compiler = "another compiler, 2.0";
    rebuilt.comment = "a remark";
    expect(rebuilt.bytes() != CompiledEffect{}.bytes(), "the rebuilt file differs");
    expect(version(rebuilt).content == plain.content && version(rebuilt).filter == plain.filter,
           "CEV-03: comments and the compiler's version change nothing");
    CompiledEffect extra;
    extra.unread = "Unread";
    extra.editor_technique = true;
    expect(version(extra).content == plain.content, "nor do a parameter nobody reads and the editor's technique");
    const EffectVersion sharper = version({.filter = 1U});
    expect(sharper.content == plain.content && sharper.filter != plain.filter, "CEV-04: the texture filter is a value of its own");
    const auto filtered = version({.filter = 3U, .filter_state = 170U});
    expect(filtered.content == plain.content && filtered.anisotropic_textures == std::vector<std::string>{"Base"},
           "MT-10: minification names the bound texture, not the sampler");
    expect(version({.filter = 3U}).anisotropic_textures.empty() && version({.filter_state = 170U}).anisotropic_textures.empty(),
           "neither magnification alone nor linear minification changes the adapter");
}

void unreadable_contracts() {
    const auto whole = CompiledEffect{}.bytes();
    for (const std::size_t size : {std::size_t{0U}, std::size_t{4U}, whole.size() / 2U, whole.size() - 4U})
        expect(!eawr::assets::effect_version(std::span(whole).first(size)), "a file cut short has no version");
    expect(!eawr::assets::effect_version(std::as_bytes(std::span(std::string_view("no effect")))), "nor has any other file");
    expect(!eawr::assets::effect_version(std::vector<std::byte>(eawr::assets::max_effect_file + 1U)), "nor one above the limit");
    for (const char* name : {"VENDOR_FILTER_0", "WaterLOD", "SWVP"}) {
        CompiledEffect chosen;
        chosen.technique_note = name;
        expect(!eawr::assets::effect_version(chosen.bytes()), std::string(name) + ": it depends on the computer what is drawn, so there is none");
    }
    CompiledEffect detail;
    detail.technique_note = "LOD";
    expect(version(detail).content != version({}).content, "a detail level is no such note");
    CompiledEffect posed;
    posed.engine_note = "_ALAMO_VERTEX_PROC";
    const auto with = posed.bytes(), without = CompiledEffect{}.bytes();
    const auto one = eawr::assets::read_compiled_effect(with), other = eawr::assets::read_compiled_effect(without);
    expect(one && eawr::assets::prepares_models(one.value()) && other && !eawr::assets::prepares_models(other.value()),
           "an effect for models says how their vertices are prepared");
}

void source_contracts() {
    const auto of = [](const std::string_view text) { return eawr::assets::effect_source_version(std::as_bytes(std::span(text))).value_or(EffectVersion{}); };
    expect(eawr::assets::to_hex(of("invented\nsource\n").content) == "1a95b4c94da7c9ca", "the tool gives the same value for a source text");
    expect(of("invented\r\nsource\r\n").content == of("invented\nsource\n").content, "line ends play no part");
    expect(of("invented\nSource\n").content != of("invented\nsource\n").content, "any other letter does");
    expect(!eawr::assets::effect_source_version(std::vector<std::byte>(eawr::assets::max_effect_file + 1U)), "a text above the limit has none");
    expect(eawr::assets::to_hex(0x0123456789abcdefU) == "0123456789abcdef" && eawr::assets::to_hex(1U) == "0000000000000001", "sixteen digits");
}

} // namespace

int main() {
    picture_contracts();
    unreadable_contracts();
    source_contracts();
    if (checks.failures != 0) { std::cerr << checks.failures << " effect version check(s) failed\n"; return 1; }
    std::cout << "effect version contracts passed\n";
    return 0;
}
