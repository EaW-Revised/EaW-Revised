#pragma once

#include "eawr/platform/campaign_battle_view.hpp"
#include "eawr/core/load_note.hpp"

#include <vector>

namespace eawr::campaign {

// Optional standalone-file metadata; does not alter native actor placement or state.
[[nodiscard]] sim::tactical::ReplayNativeScene native_scene_selection(
    const units::LoadInput& source, const units::UnitTables& battle);
[[nodiscard]] core::Result<units::UnitTables> native_scene_tables(
    const units::UnitTables& source, const sim::tactical::ReplayNativeScene&,
    const std::vector<skirmish::MapPlacement>&);
// SSU-09 in GC battles: keeps in the campaign raw tables' `script_named` (the types the mounted scripts name) only the
// ones whose own closure binds as battle content (strict, as every battle binds); one that cannot is left out of every
// battle's lookups with an EAWR-LOAD-0451 note in `notes` (when given), so a bad Lua-named type never refuses a battle.
void admit_script_lookup_types(units::UnitTables& raw, std::vector<core::LoadNote>* notes);
[[nodiscard]] core::Result<platform::PreparedCampaignBattle> load_standalone_space_replay(
    const sim::tactical::TacticalReplay&, const vfs::Vfs&, const data::Catalog&);

} // namespace eawr::campaign
