#include "solo_preparation.hpp"

#include "../battle_content.hpp" // include-guard: keep
#include "campaign_seed.hpp"
#include "galactic_lobby_backend.hpp"
#include "galactic_mode_seats.hpp"
#include "scene_content.hpp"

#include "eawr/campaign/preparation_ahead.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/net/galactic_lobby.hpp"

#include <algorithm>

namespace eawr::presentation::godot_backend {

namespace galactic_view = eawr::viewer::galactic;

campaign::CampaignCustomOptions solo_custom_options(const presentation::ui::CampaignStartRequest::Economy& economy) {
    using Options = campaign::CampaignCustomOptions;
    return {economy.credits, economy.starting_tech, economy.maximum_tech, true,
        economy.always_auto_resolve ? Options::auto_resolve_always : Options::auto_resolve_ask};
}

bool SoloRequest::same(const SoloRequest& other) const noexcept {
    const bool economy_equal = economy.has_value() == other.economy.has_value()
        && (!economy || *economy == *other.economy);
    return space_fleet_grouping == other.space_fleet_grouping && content == other.content && campaign == other.campaign && difficulty_level == other.difficulty_level && economy_equal
        && seat == other.seat && coop_preview == other.coop_preview
        && native_ai == other.native_ai && all_ai == other.all_ai && fixed_run == other.fixed_run
        && requested_seed == other.requested_seed;
}

SoloRoster bind_campaign_roster(campaign::CampaignSetupOptions& options, const galactic_view::GalaxySnapshotStub& snapshot,
    const data::galactic::GalacticData& tables, const data::Catalog& catalog, const std::string& campaign, const bool all_ai) {
    SoloRoster roster;
    for (const auto& player : snapshot.players) {
        options.players.push_back({{player.id, player.id, 0}, player.faction, true});
        const auto* faction = tables.faction(player.faction);
        if (faction && faction->is_neutral.value_or(false) && roster.neutral_owner == 0)
            roster.neutral_owner = player.id; // THE neutral: the first
    }
    for (const auto& seat : snapshot.seats) options.seats.push_back({sim::SeatId{seat.id}, seat.player,
        seat.human && !all_ai ? sim::SeatKind::human : sim::SeatKind::ai, seat.id, seat.active,
        seat.human && !all_ai ? seat.player : 0});
    const auto referenced_types = campaign::campaign_referenced_types(tables, campaign);
    roster.types = units::galactic_type_table(catalog, false, referenced_types);
    std::vector<std::string> type_names;
    for (const auto& type : roster.types.types) type_names.push_back(type.name);
    std::sort(type_names.begin(), type_names.end());
    sim::galactic::TypeId next_type = 0;
    for (const auto& name : type_names) {
        options.types.push_back({++next_type, name});
        roster.type_names.emplace(next_type, name);
    }
    return roster;
}

std::optional<SoloPrepared> prepare_solo_campaign(const SoloRequest& request, const std::atomic<bool>* abandoned) {
    const auto dropped = [abandoned] { return abandoned && abandoned->load(std::memory_order_relaxed); };
    if (!request.content || !request.content->filesystem || !request.content->catalog || data::tag_trace::enabled())
        return std::nullopt;
    const core::gc_load::Scope scope("prep.ahead");
    const auto& filesystem = *request.content->filesystem;
    const auto& catalog = *request.content->catalog;
    auto loaded_tables = data::galactic::shared_galactic_data(filesystem, catalog);
    if (!loaded_tables || dropped()) return std::nullopt;
    const auto tables = std::move(loaded_tables).value();
    auto scene = galactic_view::load_scene_content(filesystem, catalog, *tables, request.campaign, std::nullopt);
    if (!scene || dropped()) return std::nullopt;
    auto snapshot = std::move(scene.value().snapshot);
    campaign::CampaignSetupOptions options;
    options.space_fleet_grouping = request.space_fleet_grouping;
    options.debug_spawn_types = true; // as GalacticMode sets it: the console is always there
    options.seed = galactic_view::local_campaign_seed({std::nullopt, request.requested_seed, request.all_ai, request.fixed_run},
        [] { return net::draw_galactic_session_seed(); });
    if (request.economy) options.custom = solo_custom_options(*request.economy);
    const auto observer = galactic_view::configure_campaign_seats(snapshot, request.seat, request.coop_preview);
    if (!observer) return std::nullopt;
    const auto roster = bind_campaign_roster(options, snapshot, *tables, catalog, request.campaign, request.all_ai);
    options.solo_reference_human = observer->player;
    SoloPrepared prepared;
    prepared.seed = options.seed;
    prepared.difficulty = solo_campaign_difficulty(filesystem, *tables, request.campaign, request.difficulty_level);
    if (dropped()) return std::nullopt;
    const campaign::PreparationAhead ahead{abandoned};
    auto created = platform::PreparedLiveCampaign::create(request.content->filesystem, catalog, *tables, roster.types,
        request.campaign, std::move(options), prepared.difficulty, request.native_ai || request.all_ai,
        {300, 1, 3, 3, 300, 1}, false, nullptr, &ahead);
    if (!created || dropped()) return std::nullopt;
    prepared.campaign = std::move(created).value();
    return prepared;
}

SoloPreparation::SoloPreparation() : EarlyPreparation([](const SoloRequest& request, const std::atomic<bool>& cancelled) {
    return prepare_solo_campaign(request, &cancelled);
}) {}

} // namespace eawr::presentation::godot_backend
