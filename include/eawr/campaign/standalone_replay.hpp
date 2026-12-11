#pragma once

#include "eawr/platform/campaign_battle_view.hpp"
#include "eawr/core/load_note.hpp"

#include <vector>

namespace eawr::campaign {

// The type names a campaign hands its unit load and records in a battle's native scene. Object types ignore case (their id is
// the CRC-32 of the upper-cased name), so each type is listed once, in `catalog`'s declared spelling (without a catalog entry,
// the first spelling met). An empty name, or one no replay can record, names no type. Two spellings of one type and a left-out
// name get a load note in `notes` (when given); neither refuses a battle.
[[nodiscard]] std::vector<std::string> campaign_type_names(const std::vector<std::string>& names, const data::Catalog* catalog,
    std::vector<core::LoadNote>* notes);
// Optional standalone-file metadata; does not alter native actor placement or state.
[[nodiscard]] sim::tactical::ReplayNativeScene native_scene_selection(
    const units::LoadInput& source, const units::UnitTables& battle);
// `story`: a story battle's replay, which also takes the story lookups (WST-45).
[[nodiscard]] core::Result<units::UnitTables> native_scene_tables(
    const units::UnitTables& source, const sim::tactical::ReplayNativeScene&,
    const std::vector<skirmish::MapPlacement>&, bool story = false,
    // the battle permitted debug commands: the types a debug creation may name are bound as lookup-only content too.
    bool debug_types = false);
// SSU-09 in GC battles: keeps in the campaign raw tables' `script_named` (the types the mounted scripts name) only the
// ones whose own closure binds as battle content (strict, as every battle binds); one that cannot is left out of every
// battle's lookups with an EAWR-LOAD-0451 note in `notes` (when given), so a bad Lua-named type never refuses a battle.
void admit_script_lookup_types(units::UnitTables& raw, std::vector<core::LoadNote>* notes);
// DS-10 in GC battles: a battle loads the destruction survivor types of what it loads. A survivor type whose own closure
// cannot bind is taken out of the campaign raw tables' survivor lists (that choice then creates nothing) with an
// EAWR-LOAD-0459 note in `notes` (when given), so it never refuses a battle.
void admit_destruction_survivor_types(units::UnitTables& raw, std::vector<core::LoadNote>* notes);
// WST-45: the declared game object types a solo campaign's story battles also look up (sorted, in the catalog's spelling).
// The original's Find_Object_Type searches its whole type table, so a name a story script builds at run time is found; a
// battle here holds only the types it loads. This list is our cut of that table, not a retail rule: the types a space
// battle can hold as an object, a squadron (its effective object lists Squadron_Units) or a type with a Space_Model_Name
// and a body (a positive Tactical_Health or Max_Speed). A marker (Is_Marker), a projectile or particle (a PROJECTILE or
// PARTICLE behaviour) and a type without a space model (a ground-only type) are left out and stay not found. The campaign
// load takes the candidates no campaign map places; a placed one is a lookup when the tables hold it as a unit anyway.
[[nodiscard]] std::vector<std::string> story_lookup_candidates(const data::Catalog&);
// WST-45: lists in the raw tables' `story_named` the loaded story lookup candidates whose own closure binds as battle content.
void admit_story_lookup_types(units::UnitTables& raw, const std::vector<std::string>& candidates);
[[nodiscard]] core::Result<platform::PreparedCampaignBattle> load_standalone_space_replay(
    const sim::tactical::TacticalReplay&, const vfs::Vfs&, const data::Catalog&);

} // namespace eawr::campaign
