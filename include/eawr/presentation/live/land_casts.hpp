#pragma once

#include "eawr/assets/map.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/units/unit_tables.hpp"

#include <cmath>
#include <cstdint>
#include <numbers>
#include <map>
#include <optional>
#include <span>
#include <utility>

// The land abilities that draw lightning (docs/behaviour/walks/land-abilities.md WLAB-87): which authored look a row of
// TacticalSnapshot::land_beams() has, when it starts and which clip its caster plays. Presentation only.
namespace eawr::presentation::live {

enum class LandCastForm : std::uint8_t { drain, directed_drain, lightning, hack, repair };
using LandCastKey = std::pair<sim::tactical::TypeId, LandCastForm>; // the type that authors the handler

[[nodiscard]] constexpr LandCastForm land_cast_form(const sim::tactical::LandBeamView& row) noexcept {
    using Kind = sim::tactical::AbilityKind;
    return row.kind == Kind::force_lightning ? LandCastForm::lightning
        : row.kind == Kind::targeted_hack ? LandCastForm::hack
        : row.kind == Kind::targeted_repair ? LandCastForm::repair
        : row.directed ? LandCastForm::directed_drain : LandCastForm::drain;
}

// The session uses a type's first handler of each form. The looks live as long as the tables.
[[nodiscard]] inline std::map<LandCastKey, const sim::tactical::AbilityLook*> land_cast_looks(const units::UnitTables& tables) {
    using Kind = sim::tactical::AbilityKind;
    std::map<LandCastKey, const sim::tactical::AbilityLook*> looks;
    for (const auto& type : tables.units) for (const auto& attack : type.land_attacks) {
        const auto id = assets::object_type_crc(type.id);
        if (attack.kind == Kind::force_lightning) looks.try_emplace({id, LandCastForm::lightning}, &attack.look);
        else if (attack.kind == Kind::drain_life)
            looks.try_emplace({id, attack.charge_frames != 0 ? LandCastForm::directed_drain : LandCastForm::drain}, &attack.look);
    }
    for (const auto& company : tables.land_companies) {
        const auto id = assets::object_type_crc(company.id);
        if (company.hack) looks.try_emplace({id, LandCastForm::hack}, &company.hack->look);
        for (const auto& special : company.team_special_abilities)
            if (special.kind == sim::tactical::SpecialAbilityKind::repair && special.land_channel)
                looks.try_emplace({id, LandCastForm::repair}, &special.land_channel->look);
    }
    return looks;
}

// The snapshot of a completed tick shows what the service of the tick before it started.
[[nodiscard]] constexpr bool land_bolts_started(const sim::tactical::LandBeamView& row, const std::uint64_t completed) noexcept {
    return completed > row.started;
}

[[nodiscard]] constexpr float land_cast_rate(const sim::tactical::AbilityKind kind) noexcept {
    return kind == sim::tactical::AbilityKind::saber_throw ? sim::tactical::LandAttackProfile::sword_throw_rate : 1.0F;
}

// WLAB-42/56/67/68: the clip that holds the caster; a drain plays none.
[[nodiscard]] constexpr std::optional<std::size_t> land_cast_clip(const sim::tactical::AbilityKind kind) noexcept {
    using Kind = sim::tactical::AbilityKind;
    switch (kind) {
    case Kind::saber_throw: return animation::clip_types::sword_throw;
    case Kind::force_lightning: return animation::clip_types::force_lightning_attack;
    case Kind::targeted_hack: return animation::clip_types::hacking;
    case Kind::targeted_repair: return animation::clip_types::repairing;
    default: return std::nullopt;
    }
}

// The throw owns the body until catch, even after the victim disappears.
// Resolve the direction from the saved aim on the presentation side only.
struct LandCastPose {
    sim::tactical::AbilityKind kind{};
    std::uint64_t started{};
    std::optional<float> yaw{};
    bool released{};
};

[[nodiscard]] inline LandCastPose land_cast_pose(sim::EntityId member,
    std::span<const sim::tactical::LandBeamView> casts, std::span<const sim::tactical::LandAbilityRun> runs) {
    for (const auto& run : runs) {
        if (run.caster != member || !run.saber) continue;
        LandCastPose pose{run.kind, run.started, {}, run.saber->released};
        const auto& bearing = run.saber->bearing;
        if (bearing.x.raw() || bearing.y.raw())
            pose.yaw = static_cast<float>(std::atan2(bearing.y.raw(), bearing.x.raw()) * 180.0 / std::numbers::pi);
        return pose;
    }
    for (const auto& cast : casts) if (cast.caster == member) return {cast.kind, cast.cast};
    return {};
}

// LR11-21: the throw plays once. The control clip owns the remaining flight,
// then the return to an empty run list starts a single catch on the same bearing.
[[nodiscard]] inline std::optional<std::size_t> land_cast_phase(const LandCastPose& cast, std::size_t previous,
    std::optional<std::uint64_t> started, bool released, bool finished) noexcept {
    namespace clips = animation::clip_types;
    using Kind = sim::tactical::AbilityKind;
    if (cast.kind == Kind::saber_throw && started == cast.started
        && (previous == clips::sword_control || (previous == clips::sword_throw && finished)))
        return clips::sword_control;
    if (cast.kind == Kind::none && started
        && (released || (previous == clips::sword_catch && !finished)))
        return clips::sword_catch;
    return land_cast_clip(cast.kind);
}

// Calls `start` once per cast, with the row of its first victim, on the first snapshot that shows its bolts.
class LandCastStarts final {
public:
    template <class Start>
    void visit(const std::span<const sim::tactical::LandBeamView> rows, const std::uint64_t completed, const Start& start) {
        std::map<sim::EntityId, std::uint64_t> running;
        for (const auto& row : rows) {
            if (!land_bolts_started(row, completed) || !running.emplace(row.caster, row.started).second) continue;
            const auto before = running_.find(row.caster);
            if (before == running_.end() || before->second != row.started) start(row);
        }
        running_ = std::move(running);
    }

private:
    std::map<sim::EntityId, std::uint64_t> running_;
};

} // namespace eawr::presentation::live
