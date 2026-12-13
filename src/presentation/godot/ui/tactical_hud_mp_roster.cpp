#include "tactical_hud_internal.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"

#include <cmath>

// The multiplayer roster strip and its P panel. Display only: the rows come from the session and snapshot through
// presentation::ui::mp_roster; nothing here reads or changes the simulation. The look is the mod's own production-tray
// family (the entry template's frame art and text, the header template's text), placed by the layered
// Data/XML/RevisedMpRoster.xml; no file, no roster. The drawing itself is the shared MpRosterBoard.
namespace eawr::presentation::godot_backend {

namespace roster = presentation::ui::mp_roster;

Ref<Texture2D> TacticalHud::State::MpRosterHost::texture(const std::string& name) {
    return state_.command_texture(name, "roster frame", true);
}

FontProvider& TacticalHud::State::MpRosterHost::fonts() {
    if (!state_.fonts) state_.fonts = std::make_shared<FontProvider>(std::move(state_.options.font_cache));
    return *state_.fonts;
}

Ref<Texture2D> TacticalHud::State::MpRosterHost::faction_icon(const std::string& faction) {
    if (faction.empty() || !state_.objects) return {};
    const auto cached = state_.mp_roster_icons.find(faction);
    if (cached != state_.mp_roster_icons.end()) return cached->second;
    Ref<Texture2D> icon;
    if (const auto resolved = state_.objects->resolve(faction, data::Category::faction))
        if (const auto* tag = resolved.value().value("Multiplayer_Map_Preview_Icon")) {
            const auto name = core::trim(tag->value.raw_text, core::xml_whitespace);
            if (!name.empty()) icon = state_.command_texture(name, "roster faction icon", true);
        }
    state_.mp_roster_icons.emplace(faction, icon);
    return icon;
}

std::optional<Rect2> TacticalHud::State::MpRosterHost::anchor(const std::string& name) {
    if (name != "team_dock" || !state_.team_dock_group || !state_.team_dock_group->is_visible()) return std::nullopt;
    const float dock_scale = static_cast<float>(state_.hud->space().scale) * state_.team_dock_scale;
    const Vector2 dock_size = state_.team_dock_frames[3].is_valid() ? state_.team_dock_frames[3]->get_size() * dock_scale : Vector2();
    return Rect2(state_.team_dock_group->get_position(), dock_size);
}

void TacticalHud::State::build_mp_roster(const data::ui::CommandBarCatalog& catalog, const vfs::Vfs& filesystem) {
    MpRosterHost host(*this);
    mp_roster_board.open(catalog, filesystem, host, options.language, diagnostics);
}

bool TacticalHud::mp_roster_available() const { return state_->mp_roster_board.available() && state_->hud != nullptr; }

void TacticalHud::set_mp_roster(const std::span<const roster::Row> rows, const bool panel_open, const bool shown) {
    auto& state = *state_;
    if (!state.hud || !state.mp_roster_board.available()) return;
    if (rows.empty() || !shown) {
        state.mp_roster_board.hide();
        return;
    }
    const auto& layout = *state.mp_roster_board.layout();
    const std::size_t shown_rows = std::min(rows.size(), layout.max_rows); // roster::limit_rows keeps the first max_rows
    const auto text = [&](const char* key, const char* fallback) {
        if (state.text_database)
            if (const auto* entry = state.text_database->find(key)) return String::utf8(data::ui::to_utf8(entry->value).c_str());
        return String::utf8(fallback);
    };
    std::vector<presentation::ui::CompactPlayerRow> lines;
    lines.reserve(shown_rows);
    for (std::size_t index = 0; index < shown_rows; ++index) {
        const auto& row = rows[index];
        String name = row.name.empty() ? (row.ai ? text("TEXT_EAWR_ROSTER_COMPUTER", "Computer")
            : text("TEXT_EAWR_ROSTER_PLAYER", "Player") + " " + String::num_int64(row.player)) : String::utf8(row.name.c_str());
        if (row.local) name += " (" + text("TEXT_EAWR_ROSTER_YOU", "You") + ")";
        if (row.host) name += " (" + text("TEXT_EAWR_ROSTER_HOST", "Host") + ")";
        if (row.ai) name += " (" + text("TEXT_EAWR_ROSTER_AI", "AI") + ")";
        if (row.spectator) name += " " + text("TEXT_EAWR_ROSTER_SPECTATOR", "[Spec]");
        const String team = row.has_team ? text("TEXT_EAWR_ROSTER_TEAM", "Team") + " " + String::num_int64(static_cast<std::int64_t>(row.team) + 1) : String();
        String status;
        if (row.link == roster::Link::departed) status = text("TEXT_EAWR_ROSTER_LEFT", "Left");
        else if (row.eliminated) status = text("TEXT_EAWR_ROSTER_OUT", "Out");
        String ping;
        if (panel_open && row.ping_ms) ping = String::num_int64(static_cast<std::int64_t>(std::lround(*row.ping_ms))) + " ms";
        presentation::ui::CompactPlayerRow line;
        // The faction's name is written only while it has no authored icon (the board drops it when the icon loads).
        line.columns = {row.faction, std::string(name.utf8().get_data()),
            std::string(team.utf8().get_data()), std::string(status.utf8().get_data()), std::string(ping.utf8().get_data())};
        line.faction_icon = row.faction;
        line.colour = row.colour;
        line.dimmed = row.eliminated || row.link == roster::Link::departed;
        line.player = static_cast<std::int64_t>(row.player);
        line.has_team = row.has_team;
        lines.push_back(std::move(line));
    }
    MpRosterBoard::Show request;
    request.parent = state.hud;
    request.viewport = state.hud->get_size();
    request.space = state.hud->space();
    request.kind = panel_open ? MpRosterBoard::Kind::panel : MpRosterBoard::Kind::strip;
    request.lines = lines;
    request.max_rows = layout.max_rows;
    request.header = text("TEXT_EAWR_ROSTER_HEADER", "Players");
    TacticalHud::State::MpRosterHost host(state);
    request.host = &host;
    state.mp_roster_board.show(request);
}

std::string TacticalHud::mp_roster_report_json() const { return state_->mp_roster_board.report_json(); }

} // namespace eawr::presentation::godot_backend
