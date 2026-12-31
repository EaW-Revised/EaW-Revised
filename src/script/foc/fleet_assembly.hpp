#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/session.hpp"

#include <optional>
#include <string>

namespace eawr::script::foc {
// WST-98: what the one rule of Assemble_Fleet asks of the world it works on. The galactic story scripts answer from their story batch,
// the AI's scripts from the private shadow of their native actions. `into`: the fleet in play, 0 before there is one.
class FleetAssemblyWorld {
public:
    using Receipt = sim::galactic::GalacticSession::NativeFleetReceipt;
    virtual ~FleetAssemblyWorld() = default;
    [[nodiscard]] virtual const sim::galactic::CensusObject* object(sim::EntityId, sim::galactic::FleetId into) const = 0;
    // Good until the same fleet is asked for again.
    [[nodiscard]] virtual const sim::galactic::Fleet* fleet(sim::galactic::FleetId, sim::galactic::FleetId into) const = 0;
    [[nodiscard]] virtual bool planet(sim::EntityId) const = 0;
    // A lift of a landed unit into orbit, into the fleet or a new one, and a fleet merge. A refused order changes nothing.
    [[nodiscard]] virtual core::Result<Receipt> lift(sim::galactic::PlayerId, sim::EntityId, sim::galactic::FleetId into) = 0;
    [[nodiscard]] virtual core::Result<Receipt> merge(sim::galactic::PlayerId, const sim::galactic::MergeFleets&) = 0;
};
// The script error of a wrong argument list; nothing for one table with an element.
[[nodiscard]] std::optional<std::string> fleet_assembly_argument_error(const authoritative::ValueList&);
// The fleet that the units end up in; nothing when no element took part. After a failure the caller takes its world back to where
// it stood before the call: earlier elements may have been lifted or merged.
[[nodiscard]] core::Result<std::optional<sim::galactic::FleetId>> assemble_fleet(FleetAssemblyWorld&, const authoritative::ValueList&);
} // namespace eawr::script::foc
