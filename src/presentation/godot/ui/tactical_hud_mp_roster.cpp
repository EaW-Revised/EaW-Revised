#include "tactical_hud_internal.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"

#include <cmath>
#include <sstream>

// The multiplayer roster strip and its P panel. Display only: the rows come from the session and snapshot through
// presentation::ui::mp_roster; nothing here reads or changes the simulation. The look is the mod's own production-tray
// family (the entry template's frame art and text, the header template's text), placed by the layered
// Data/XML/RevisedMpRoster.xml; no file, no roster.
namespace eawr::presentation::godot_backend {

namespace {

namespace roster = presentation::ui::mp_roster;

// One candidate against its anchor rectangle; the position of a box of `size` at the named side, plus the offset.
Vector2 place(const Rect2& anchor, const std::string& side, const Vector2& size, const Vector2& offset) {
    Vector2 position;
    if (side == "left") position = {anchor.position.x - size.x, anchor.position.y};
    else if (side == "right") position = {anchor.position.x + anchor.size.x, anchor.position.y};
    else if (side == "above") position = {anchor.position.x + anchor.size.x - size.x, anchor.position.y - size.y};
    else if (side == "below") position = {anchor.position.x + anchor.size.x - size.x, anchor.position.y + anchor.size.y};
    else if (side == "inside_top_left") position = anchor.position;
    else if (side == "inside_top_right") position = {anchor.position.x + anchor.size.x - size.x, anchor.position.y};
    else if (side == "inside_bottom_left") position = {anchor.position.x, anchor.position.y + anchor.size.y - size.y};
    else position = {anchor.position.x + anchor.size.x - size.x, anchor.position.y + anchor.size.y - size.y};
    return position + offset;
}

EawrHudButton* make_text_cell(Control* parent) {
    auto* cell = memnew(EawrHudButton);
    cell->setup_art({.normal = {}, .hover = {}, .pressed = {}, .disabled = {}, .portrait = HudButtonArt::Portrait{{}, false, true}, .overlays = {}});
    cell->set_action([] {});
    cell->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); // display only: the world keeps every click
    parent->add_child(cell);
    return cell;
}

} // namespace

void TacticalHud::State::build_mp_roster(const data::ui::CommandBarCatalog& catalog, const vfs::Vfs& filesystem) {
    auto loaded = roster::load_layout(filesystem);
    if (loaded.invalid)
        diagnostics.push_back(core::Diagnostic{"EAWR-UI-MPR-001", core::Severity::warning,
            "Revised multiplayer roster definition rejected, keeping the last valid one: " + loaded.first_error, {}, {}, {}, {}});
    if (!loaded.value || !loaded.value->enabled_by_default) return;
    using F = data::ui::Field;
    const auto* entry = catalog.find(loaded.value->entry_template);
    if (!entry) {
        diagnostics.push_back(core::Diagnostic{"EAWR-UI-MPR-002", core::Severity::warning,
            "Multiplayer roster disabled: the mounted command bar has no component " + loaded.value->entry_template, {}, {}, {}, {}});
        return;
    }
    const auto* header = loaded.value->header_template.empty() ? nullptr : catalog.find(loaded.value->header_template);
    const auto text_style_of = [&](const data::ui::CommandBarComponent& component, model::ResolvedFont& face) {
        if (!fonts) fonts = std::make_shared<FontProvider>(std::move(options.font_cache));
        face = fonts->resolve({std::string(component.text(F::font_name)),
            component.integer(F::font_point_size).value_or(6)}, options.language);
        KitTextStyle style;
        style.font = fonts->font(face);
        style.outline = component.flag(F::text_outline);
        style.emboss = component.flag(F::text_emboss);
        if (const auto color = component.color(F::text_color))
            style.top = style.bottom = tactical_hud_detail::colour(*color);
        return style;
    };
    // The back art: Back_Component's last blank texture (the tray family's own panel frame, e.g. the research dock's) when the layer
    // names one the mod has, else the entry template's first. Row and header text share the header template's readable look (the
    // entry template's button text is a price label); the entry template's look is the fallback when the mod has no header template.
    const auto* back = loaded.value->back_component.empty() ? nullptr : catalog.find(loaded.value->back_component);
    const auto frames = (back ? back : entry)->list(F::blank_texture_name);
    if (!frames.empty()) mp_roster_frame = command_texture(back ? frames.back() : frames.front(), "roster frame", true);
    mp_roster_header_text = text_style_of(header ? *header : *entry, mp_roster_header_face);
    mp_roster_entry_text = text_style_of(header ? *header : *entry, mp_roster_entry_face);
    mp_roster_layout = std::move(loaded.value);
}

bool TacticalHud::mp_roster_available() const { return state_->mp_roster_layout.has_value() && state_->hud != nullptr; }

void TacticalHud::set_mp_roster(const std::span<const roster::Row> rows, const bool panel_open, const bool shown) {
    auto& state = *state_;
    if (!state.hud || !state.mp_roster_layout) return;
    const auto& layout = *state.mp_roster_layout;
    if (rows.empty() || !shown) {
        if (state.mp_roster_group && state.mp_roster_group->is_visible()) state.mp_roster_group->hide();
        state.mp_roster_drawn.clear(); // the next show redraws
        return;
    }
    const Vector2 viewport = state.hud->get_size();
    const bool same = state.mp_roster_group && state.mp_roster_group->is_visible() && viewport == state.mp_roster_viewport
        && panel_open == state.mp_roster_drawn_panel && std::equal(rows.begin(), rows.end(), state.mp_roster_drawn.begin(), state.mp_roster_drawn.end());
    // A ping or credit change redraws only that text, but the rows are small, so one comparison of the whole list decides.
    if (same) return;
    state.mp_roster_viewport = viewport;
    state.mp_roster_drawn_panel = panel_open;
    state.mp_roster_drawn.assign(rows.begin(), rows.end());

    const float ui = static_cast<float>(state.hud->space().scale);
    const std::size_t shown_rows = std::min(rows.size(), layout.max_rows); // roster::limit_rows keeps the first max_rows
    const auto apply_metrics = [&](KitTextStyle& style, const model::ResolvedFont& face, const double step) {
        // Entry_Scale / Header_Scale scale the authored point size (our own presentation choice, not a retail value).
        const auto points = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<double>(face.point_size) * step)));
        const auto px = model::font_pixels({points, false, 1.0}, model::font_screen_height(state.hud->space()));
        style.size = px.glyph_height;
        const auto cell = model::gdi_text_cell(state.fonts->cache(), face, px.glyph_height);
        style.cell_ascent = cell.ascent;
        style.cell_descent = cell.descent;
    };
    apply_metrics(state.mp_roster_entry_text, state.mp_roster_entry_face, layout.entry_scale);
    apply_metrics(state.mp_roster_header_text, state.mp_roster_header_face, layout.header_scale);
    // A row is as tall as the text's own glyph cell (the font's height when the face has no GDI cell); nothing here invents a height.
    const auto line_height = [](const KitTextStyle& style) {
        const int cell = style.cell_ascent + style.cell_descent;
        return cell > 0 ? static_cast<float>(cell) : style.font.is_valid() ? style.font->get_height(style.size) : static_cast<float>(style.size);
    };
    const float row_height = line_height(state.mp_roster_entry_text);
    const float padding = static_cast<float>(layout.panel_padding) * ui;
    const float gap = static_cast<float>(layout.row_gap) * ui;
    const float header_height = line_height(state.mp_roster_header_text);
    const auto text = [&](const char* key, const char* fallback) {
        if (state.text_database)
            if (const auto* entry = state.text_database->find(key)) return String::utf8(data::ui::to_utf8(entry->value).c_str());
        return String::utf8(fallback);
    };
    const auto faction_icon = [&](const std::string& faction) -> Ref<Texture2D> {
        if (faction.empty() || !state.objects) return {};
        const auto cached = state.mp_roster_icons.find(faction);
        if (cached != state.mp_roster_icons.end()) return cached->second;
        Ref<Texture2D> icon;
        if (const auto resolved = state.objects->resolve(faction, data::Category::faction))
            if (const auto* tag = resolved.value().value("Multiplayer_Map_Preview_Icon")) {
                const auto name = core::trim(tag->value.raw_text, core::xml_whitespace);
                if (!name.empty()) icon = state.command_texture(name, "roster faction icon", true);
            }
        state.mp_roster_icons.emplace(faction, icon);
        return icon;
    };
    std::vector<presentation::ui::CompactPlayerRow> compact;
    compact.reserve(shown_rows);
    float icon_width = 0;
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
        const auto icon = faction_icon(row.faction);
        if (icon.is_valid() && icon->get_height() > 0)
            icon_width = std::max(icon_width, row_height * icon->get_width() / icon->get_height());
        presentation::ui::CompactPlayerRow entry;
        entry.columns = {icon.is_valid() ? std::string() : row.faction, std::string(name.utf8().get_data()),
            std::string(team.utf8().get_data()), std::string(status.utf8().get_data()), std::string(ping.utf8().get_data())};
        entry.faction_icon = row.faction;
        entry.colour = row.colour;
        entry.dimmed = row.eliminated || row.link == roster::Link::departed;
        compact.push_back(std::move(entry));
    }
    const auto measure = [&](const std::string& value) {
        return state.mp_roster_entry_text.font.is_valid()
            ? state.mp_roster_entry_text.font->get_string_size(String::utf8(value.c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, state.mp_roster_entry_text.size).x
            : static_cast<float>(value.size() * static_cast<std::size_t>(state.mp_roster_entry_text.size));
    };
    auto column_widths = presentation::ui::compact_player_widths(std::span<const presentation::ui::CompactPlayerRow>(compact), measure);
    column_widths[0] = std::max(column_widths[0], icon_width);
    // Keep adjoining labels readable even when the authored row gap is zero.
    const float column_gap = std::max(gap, measure(" "));
    for (auto& column_width : column_widths) if (column_width > 0) column_width += column_gap;
    float inner_width = 0;
    for (const auto column_width : column_widths) inner_width += column_width;
    const bool any_colour = std::any_of(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(shown_rows),
        [](const auto& row) { return row.colour.has_value(); });
    const float chip_width = any_colour ? row_height + column_gap : 0.0F;
    const String header = text("TEXT_EAWR_ROSTER_HEADER", "Players");
    const float header_width = state.mp_roster_header_text.font.is_valid()
        ? state.mp_roster_header_text.font->get_string_size(header, HORIZONTAL_ALIGNMENT_LEFT, -1, state.mp_roster_header_text.size).x : 0.0F;
    const float width = std::min(viewport.x, std::max(inner_width + chip_width, header_width) + padding * 2.0F);
    const Vector2 size(width, padding * 2.0F + header_height + static_cast<float>(shown_rows) * (row_height + gap));

    if (!state.mp_roster_group) {
        state.mp_roster_group = memnew(Control);
        state.mp_roster_group->set_name("EawrMpRoster");
        state.mp_roster_group->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        state.hud->add_child(state.mp_roster_group);
        state.mp_roster_back = memnew(NinePatchRect);
        state.mp_roster_back->set_name("EawrMpRosterBack");
        state.mp_roster_back->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        state.mp_roster_group->add_child(state.mp_roster_back);
        state.mp_roster_header = make_text_cell(state.mp_roster_group);
    }
    // Candidates in order; the first whose box lies inside the viewport is used (the team dock anchor needs the dock shown).
    const auto& candidates = panel_open ? layout.panel : layout.strip;
    std::optional<Vector2> position;
    state.mp_roster_candidate.clear();
    for (const auto& candidate : candidates) {
        Rect2 anchor(Vector2(), viewport);
        if (candidate.anchor == "team_dock") {
            if (!state.team_dock_group || !state.team_dock_group->is_visible()) continue;
            const float dock_scale = static_cast<float>(state.hud->space().scale) * state.team_dock_scale;
            const Vector2 dock_size = state.team_dock_frames[3].is_valid() ? state.team_dock_frames[3]->get_size() * dock_scale : Vector2();
            anchor = Rect2(state.team_dock_group->get_position(), dock_size);
        } else if (candidate.anchor != "viewport") {
            continue;
        }
        const Vector2 at = place(anchor, candidate.side, size, Vector2(static_cast<float>(candidate.x), static_cast<float>(candidate.y)) * ui);
        if (at.x < 0.0F || at.y < 0.0F || at.x + size.x > viewport.x || at.y + size.y > viewport.y) continue;
        position = at;
        state.mp_roster_candidate = candidate.anchor + "/" + candidate.side;
        break;
    }
    if (!position) {
        if (state.mp_roster_group->is_visible()) state.mp_roster_group->hide();
        return;
    }
    state.mp_roster_group->set_position(*position);
    state.mp_roster_group->set_size(size);
    state.mp_roster_rect = Rect2(*position, size);
    if (!state.mp_roster_group->is_visible()) state.mp_roster_group->show();

    if (state.mp_roster_frame.is_valid()) {
        const float margin = std::min(static_cast<float>(layout.frame_width) * ui, std::min(size.x, size.y) * 0.5F);
        state.mp_roster_back->set_texture(state.mp_roster_frame);
        for (const auto side : {SIDE_LEFT, SIDE_TOP, SIDE_RIGHT, SIDE_BOTTOM})
            state.mp_roster_back->set_patch_margin(side, static_cast<int>(std::lround(margin)));
        state.mp_roster_back->set_position({});
        state.mp_roster_back->set_size(size);
        state.mp_roster_back->show();
    } else {
        state.mp_roster_back->hide(); // the skin has no frame art: text over the world, nothing invented
    }

    const auto put = [&](EawrHudButton* cell, const KitTextStyle& style, const Rect2& box, const String& value,
                         const HorizontalAlignment align, const float alpha = 1.0F) {
        KitTextStyle shaded = style;
        shaded.top.a *= alpha;
        shaded.bottom.a *= alpha;
        cell->set_position(box.position);
        cell->set_size(box.size);
        cell->set_cell_state_art({.normal = {}, .hover = {}, .pressed = {}, .disabled = {}, .portrait = {}, .overlays = {}}, box.size * 0.5F, ui);
        cell->set_cell_text({shaded, value, Rect2(Vector2(), box.size), align, ui});
        cell->show();
    };

    const float left = padding;
    const float inner = size.x - 2.0F * padding;
    put(state.mp_roster_header, state.mp_roster_header_text, Rect2(Vector2(left, padding), Vector2(inner, header_height)),
        header, HORIZONTAL_ALIGNMENT_LEFT);

    while (state.mp_roster_rows.size() < shown_rows) {
        State::MpRosterRow row;
        row.chip = memnew(ColorRect);
        row.chip->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        state.mp_roster_group->add_child(row.chip);
        for (auto& column : row.columns) column = make_text_cell(state.mp_roster_group);
        state.mp_roster_rows.push_back(row);
    }
    if (inner_width > inner - chip_width && inner_width > 0) {
        const float factor = std::max(0.0F, inner - chip_width) / inner_width;
        for (auto& column_width : column_widths) column_width *= factor;
    }
    const auto fit = [&](const String& value, const float width) {
        Ref<Font> font = state.mp_roster_entry_text.font;
        const int size = state.mp_roster_entry_text.size;
        const std::string utf8 = value.utf8().get_data();
        struct Measure final : roster::TextMeasure {
            Ref<Font> font; int size{};
            double width(const std::string_view part) const override {
                return static_cast<double>(font->get_string_size(String::utf8(std::string(part).c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, size).x);
            }
        } measure;
        measure.font = font;
        measure.size = size;
        return String::utf8(roster::fit_text(utf8, static_cast<double>(width), measure).c_str());
    };
    for (std::size_t index = 0; index < state.mp_roster_rows.size(); ++index) {
        auto& cells = state.mp_roster_rows[index];
        if (index >= shown_rows) {
            for (auto* cell : cells.columns) if (cell->is_visible()) cell->hide();
            cells.chip->hide();
            continue;
        }
        const float top = padding + header_height + gap + static_cast<float>(index) * (row_height + gap);
        // Dimmed like a disabled control: a seat that is out or left. The spectator line is dimmed the same way.
        const auto& entry = compact[index];
        const float alpha = entry.dimmed ? 0.5F : 1.0F;
        if (entry.colour) {
            const auto& colour = *entry.colour;
            cells.chip->set_color(Color(colour[0] / 255.0F, colour[1] / 255.0F, colour[2] / 255.0F, alpha));
            cells.chip->set_position({left, top});
            cells.chip->set_size({row_height, row_height});
            cells.chip->show();
        } else cells.chip->hide();
        const auto& values = entry.columns;
        float x = left + chip_width;
        for (std::size_t column = 0; column < 5; ++column) {
            auto* cell = cells.columns[column];
            if (column == 0) {
                cell->set_meta("eawr_roster_player", static_cast<int64_t>(rows[index].player));
                cell->set_meta("eawr_roster_faction", String::utf8(rows[index].faction.c_str()));
                cell->set_meta("eawr_roster_has_team", rows[index].has_team);
            }
            const float column_width = column_widths[column];
            if (column_width <= 0) { if (cell->is_visible()) cell->hide(); continue; }
            const bool right_aligned = column == 4;
            const float pad = 2.0F * ui;
            const Rect2 box(Vector2(x, top), Vector2(column_width, row_height));
            const Ref<Texture2D> icon = column == 0 ? faction_icon(entry.faction_icon) : Ref<Texture2D>();
            cell->set_modulate(Color(1, 1, 1, icon.is_valid() ? alpha : 1.0F));
            if (icon.is_valid()) {
                cell->set_name("EawrMpRosterFactionIcon");
                // The icon keeps its shape: as tall as the row, cut down to the column when it is wider.
                const Vector2 native = icon->get_size();
                float h = row_height;
                float w = native.y > 0 ? native.x * h / native.y : h;
                if (w > column_width - pad) { h *= (column_width - pad) / w; w = column_width - pad; }
                put(cell, state.mp_roster_entry_text, box, String(), HORIZONTAL_ALIGNMENT_LEFT, alpha);
                cell->set_icon_texture(icon);
                cell->set_cell_portrait_box(Rect2(Vector2(0, (row_height - h) * 0.5F), Vector2(w, h)));
            } else {
                if (column == 0) cell->set_name("EawrMpRosterFactionText");
                cell->set_icon_texture(Ref<Texture2D>());
                put(cell, state.mp_roster_entry_text, box, fit(String::utf8(values[column].c_str()), std::max(1.0F, column_width - pad)),
                    right_aligned ? HORIZONTAL_ALIGNMENT_RIGHT : HORIZONTAL_ALIGNMENT_LEFT, alpha);
            }
            x += column_width;
        }
    }
}

std::string TacticalHud::mp_roster_report_json() const {
    const auto& state = *state_;
    std::ostringstream out;
    out << "{\"available\": " << (state.mp_roster_layout ? "true" : "false")
        << ", \"shown\": " << (state.mp_roster_group && state.mp_roster_group->is_visible() ? "true" : "false")
        << ", \"panel\": " << (state.mp_roster_drawn_panel ? "true" : "false")
        << ", \"rows\": " << state.mp_roster_drawn.size()
        << ", \"candidate\": \"" << state.mp_roster_candidate << "\""
        << ", \"rect\": [" << state.mp_roster_rect.position.x << ", " << state.mp_roster_rect.position.y << ", "
        << state.mp_roster_rect.size.x << ", " << state.mp_roster_rect.size.y << "]}";
    return out.str();
}

} // namespace eawr::presentation::godot_backend
