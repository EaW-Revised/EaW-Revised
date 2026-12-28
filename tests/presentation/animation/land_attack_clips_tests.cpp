#include "eawr/presentation/live/land_attack_clips.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string_view>

namespace {
int failures{};
void expect(const bool condition, const std::string_view message) {
    if (!condition) { std::cerr << message << '\n'; ++failures; }
}
} // namespace

int main() {
    using namespace eawr::presentation;
    using namespace eawr::presentation::live;
    constexpr auto attack = animation::clip_types::attack;

    // A selector names the plain type at index zero and keeps type and index apart after it.
    static_assert(clip_variant(attack, 0) == attack);
    static_assert(clip_variant_type(clip_variant(attack, 7)) == attack && clip_variant_index(clip_variant(attack, 7)) == 7);
    static_assert(clip_variant(attack, 1) >= animation::clip_type_names.size());
    // LR7-14: a duel clip is neither a clip type nor a variant of one, and an ATTACK variant is no duel clip.
    static_assert(is_duel_clip(duel_clip(0)) && !is_duel_clip(clip_variant(attack, 99)) && !is_duel_clip(attack));
    static_assert(clip_variant_index(duel_clip(5)) == 5);
    for (std::size_t row = 0; row < 2 * animation::clip_type_names.size(); ++row)
        expect(clip_variant_type(duel_clip(row)) == animation::clip_type_names.size(), "a duel clip passes for a clip type");

    // UA-16: with three clips every one comes up about equally often, and a clip can follow itself (a cycle never does).
    std::array<int, 3> drawn{};
    int repeats{}, apart{};
    std::optional<std::size_t> last;
    constexpr int shots = 3000;
    for (int shot = 0; shot < shots; ++shot) {
        const auto tick = static_cast<std::uint64_t>(100 + 30 * shot);
        const auto variant = land_attack_variant(77, tick, 1200, 3);
        if (variant >= drawn.size()) { expect(false, "a variant past the last clip"); break; }
        ++drawn[variant];
        if (last == variant) ++repeats;
        last = variant;
        if (land_attack_variant(77, tick, 1201, 3) != variant) ++apart;
        expect(land_attack_variant(77, tick, 1200, 3) == variant, "the same shot draws the same clip in every view");
    }
    for (const int count : drawn) expect(count > shots / 3 - 150 && count < shots / 3 + 150, "the clips are not equally likely");
    expect(repeats > shots / 3 - 150 && repeats < shots / 3 + 150, "a repeat is not a one in three chance");
    expect(apart > shots * 2 / 3 - 150 && apart < shots * 2 / 3 + 150, "two soldiers firing together share their draws");
    expect(land_attack_variant(77, 5, 9, 1) == 0 && land_attack_variant(77, 5, 9, 0) == 0, "a single clip needs no draw");

    // UA-15: a 21-frame clip at 30 fps, fired in step 50. Tick 51 completes that step, first shows the bolt and is
    // already three frames in, as measured on the original's AT-ST.
    const auto frame = [](const std::uint64_t tick) -> std::optional<double> {
        const auto position = land_attack_layer(tick, 50, 20, 30.0F);
        if (!position) return std::nullopt;
        return static_cast<double>(*position) / animation::land_clip_subdivisions;
    };
    expect(!frame(50), "a layer before its shot");
    for (std::uint64_t step = 1; step < 7; ++step)
        expect(frame(50 + step) == static_cast<double>(3 * step), "the layer does not run at three times its clip's rate");
    expect(!frame(57), "the layer outlives its clip");
    // A Barrage volley fires every second tick: each shot starts the layer over, so it shows 3 and 6 by turns and only
    // the last shot plays out.
    std::uint64_t latest = 50;
    constexpr std::array volley{3, 6, 3, 6, 3, 6, 3, 6, 9, 12, 15, 18};
    for (std::uint64_t tick = 51; tick <= 50 + volley.size(); ++tick) {
        const auto position = land_attack_layer(tick, latest, 20, 30.0F);
        expect(position == static_cast<std::uint64_t>(volley[tick - 51]) * animation::land_clip_subdivisions,
            "a shot during a Barrage does not start the layer over");
        if (tick <= 56 && tick % 2 == 0) latest = tick;
    }
    expect(!land_attack_layer(63, latest, 20, 30.0F), "the last shot of a volley outlives its clip");
    expect(!land_attack_layer(51, 50, 0, 30.0F) && !land_attack_layer(51, 50, 20, 0.0F), "an empty clip layers");
    return failures == 0 ? 0 : 1;
}
