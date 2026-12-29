#pragma once

#include "eawr/assets/map.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/units/unit_tables.hpp"

#include <cstdint>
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

// WLAB-42/67/68: the clip that holds the caster; a drain plays none.
[[nodiscard]] constexpr std::optional<std::size_t> land_cast_clip(const sim::tactical::AbilityKind kind) noexcept {
    using Kind = sim::tactical::AbilityKind;
    switch (kind) {
    case Kind::force_lightning: return animation::clip_types::force_lightning_attack;
    case Kind::targeted_hack: return animation::clip_types::hacking;
    case Kind::targeted_repair: return animation::clip_types::repairing;
    default: return std::nullopt;
    }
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
