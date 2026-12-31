#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/presentation/live/land_casts.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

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

    // UA-07: three death clones come up about equally often, whether one unit or many die, and alike in every view.
    std::array<int, 3> fallen{};
    for (int death = 0; death < shots; ++death) {
        const auto unit = static_cast<eawr::sim::EntityId>(40 + 3 * death);
        const auto draw = death_clone_draw(77, 900, unit);
        ++fallen[static_cast<std::size_t>(draw % fallen.size())];
        expect(death_clone_draw(77, 900, unit) == draw, "the same death draws the same clone in every view");
    }
    for (const int count : fallen) expect(count > shots / 3 - 150 && count < shots / 3 + 150, "the clones are not equally likely");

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

    // WLAB-87: which look and clip a row of the snapshot has.
    using Kind = eawr::sim::tactical::AbilityKind;
    using Row = eawr::sim::tactical::LandBeamView;
    static_assert(land_cast_clip(Kind::saber_throw) == animation::clip_types::sword_throw);
    static_assert(land_cast_rate(Kind::saber_throw) == 3.0F && land_cast_rate(Kind::force_lightning) == 1.0F);
    eawr::sim::tactical::LandAbilityRun saber{7, Kind::saber_throw, 11, 42};
    saber.saber.emplace().bearing.y = eawr::sim::math::Fixed::from_raw(1);
    const std::array casts{saber};
    const auto pose = land_cast_pose(7, {}, casts);
    expect(pose.kind == Kind::saber_throw && pose.started == 42 && pose.yaw == 90.0F
        && !land_cast_pose(8, {}, casts).yaw, "the casting member alone turns to the saved throw direction");
    namespace clips = animation::clip_types;
    saber.saber->released = true;
    const auto flying = land_cast_pose(7, {}, std::span(&saber, 1));
    expect(!pose.released && flying.released
        && land_cast_phase(flying, clips::sword_throw, 42, true, false) == clips::sword_throw
        && land_cast_phase(flying, clips::sword_throw, 42, true, true) == clips::sword_control
        && land_cast_phase(flying, clips::sword_control, 42, true, false) == clips::sword_control
        && land_cast_phase(flying, clips::sword_control, 41, true, false) == clips::sword_throw,
        "only a finished throw enters control, which lasts until the blade returns or a new cast starts");
    expect(land_cast_phase({}, clips::sword_control, 42, true, false) == clips::sword_catch
        && land_cast_phase({}, clips::sword_throw, 42, true, false) == clips::sword_catch
        && land_cast_phase({}, clips::sword_catch, 42, false, false) == clips::sword_catch
        && !land_cast_phase({}, clips::sword_catch, 42, false, true)
        && !land_cast_phase({}, clips::sword_throw, 42, false, false),
        "one catch follows a released flight, even a short one, and no catch follows a cancelled windup");
    static_assert(land_cast_clip(Kind::force_lightning) == animation::clip_types::force_lightning_attack);
    static_assert(land_cast_clip(Kind::targeted_hack) == animation::clip_types::hacking);
    static_assert(land_cast_clip(Kind::targeted_repair) == animation::clip_types::repairing && !land_cast_clip(Kind::drain_life));
    const auto row = [](const std::uint32_t caster, const std::uint32_t victim, const std::uint64_t started, const Kind kind) {
        Row result;
        result.caster = caster; result.victim = victim; result.started = started; result.kind = kind;
        return result;
    };
    auto drain = row(1, 2, 10, Kind::drain_life);
    expect(land_cast_form(drain) == LandCastForm::drain, "a button's drain takes the other drain's look");
    drain.directed = true;
    expect(land_cast_form(drain) == LandCastForm::directed_drain
        && land_cast_form(row(1, 2, 10, Kind::force_lightning)) == LandCastForm::lightning
        && land_cast_form(row(1, 2, 10, Kind::targeted_hack)) == LandCastForm::hack
        && land_cast_form(row(1, 2, 10, Kind::targeted_repair)) == LandCastForm::repair, "a cast takes another ability's look");

    // A cast starts once, on its first victim, in the first snapshot that shows its bolts.
    LandCastStarts starts;
    std::vector<std::uint32_t> heard;
    const auto visit = [&](const std::vector<Row>& rows, const std::uint64_t completed) {
        heard.clear();
        starts.visit(rows, completed, [&](const Row& first) { heard.push_back(static_cast<std::uint32_t>(first.victim)); });
        return heard;
    };
    const std::vector<Row> cast{row(1, 9, 10, Kind::force_lightning), row(1, 4, 10, Kind::force_lightning), row(2, 5, 12, Kind::targeted_hack)};
    using Victims = std::vector<std::uint32_t>;
    expect(visit(cast, 10).empty(), "a cast sounds before its bolts");
    expect(visit(cast, 11) == Victims{9}, "a chain sounds once, on its first victim");
    expect(visit(cast, 12).empty(), "a running cast sounds again");
    expect(visit(cast, 14) == Victims{5}, "a skipped tick loses the start of a cast");
    expect(visit({row(1, 7, 20, Kind::force_lightning)}, 21) == Victims{7}, "a new cast of the same caster is silent");
    expect(visit({}, 22).empty() && visit({row(1, 7, 30, Kind::force_lightning)}, 31) == Victims{7}, "a cast after a rest is silent");
    return failures == 0 ? 0 : 1;
}
