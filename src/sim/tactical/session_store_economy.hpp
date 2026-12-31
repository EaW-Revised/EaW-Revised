#pragma once

#include "session_types.hpp"

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreIncomeService {
    struct IncomeServiceRef {
        PlayerId owner{};
        EntityId object{};
        std::size_t slot{};
        const IncomeModifier* profile{};
        IncomeModifierState* state{};
        bool residual{};
    };
    std::vector<IncomeServiceRef> income_service_refs;
};

struct SessionStorePads {
    std::map<EntityId, PadState> pads;
    std::map<EntityId, ConstructionState> construction;
    ObjectStage<PadState> pad_stage;
    ObjectStage<ConstructionState> construction_stage;
    std::vector<CaptureJob> capture_jobs; // pad-sized, retained; no world-sized outputs
    std::vector<CaptureCandidate> capture_inputs;
    std::array<CaptureScratch, tick_partition_count> capture_scratch;
};

struct SessionStoreEconomy {
    std::vector<PlayerEconomy> ledgers;             // #530: per economy player, ascending ID
    std::map<EntityId, ArrivalState> arrivals;      // #530: arriving units (PU-35)
    std::map<EntityId, DepartureState> departures;  // TL-22: units flying out of the battle
    std::map<EntityId, std::uint64_t> sensor_jams;  // FC-78: the tick a friendly jammer last reached each unit
    std::map<EntityId, PopulationShare> shares;     // #530: reinforced units' population (PU-21)
    std::vector<std::pair<EntityId, PlayerId>> earners; // #530: live income sources, creation order; a triggered event stream appends (WIS-01)
    std::vector<IncomePayment> income_payments; // retained partition outputs, never canonical state
    std::set<PlayerId> beaten_players; // PU-06: accounts beaten on land, for good; hashed and saved only while there are any
    std::vector<TeamIncome> team_income; // PU-06: retained per-frame scratch, one row per ledger, never canonical state
    std::vector<std::pair<PlayerId, TypeId>> income_upgrade_sources; // retained per-frame scratch: held income upgrades
    std::map<EntityId, RespawnBatch> respawns; // due frame -> creation requests, in death order
    std::vector<PendingCreation> pending_creations; // TL-20: script reinforcements still waiting, creation order
};

} // namespace eawr::sim::tactical::session_detail
