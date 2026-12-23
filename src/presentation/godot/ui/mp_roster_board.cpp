#include "mp_roster_board.hpp"
#include "tactical_hud_internal.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"

#include <cmath>
#include <sstream>

// The player list board shared by the skirmish roster and the galaxy map's Players list: the mod's own production-tray family (the
// entry template's frame art, the header template's text) placed by the layered Data/XML/RevisedMpRoster.xml. No file, no list.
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

bool MpRosterBoard::open(const data::ui::CommandBarCatalog& catalog, const vfs::Vfs& filesystem, Host& host,
    const std::string& language, std::vector<core::Diagnostic>& diagnostics) {
    auto loaded = roster::load_layout(filesystem);
    if (loaded.invalid)
        diagnostics.push_back(core::Diagnostic{"EAWR-UI-MPR-001", core::Severity::warning,
            "Revised multiplayer roster definition rejected, keeping the last valid one: " + loaded.first_error, {}, {}, {}, {}});
    if (!loaded.value || !loaded.value->enabled_by_default) return false;
    using F = data::ui::Field;
    const auto* entry = catalog.find(loaded.value->entry_template);
    if (!entry) {
        diagnostics.push_back(core::Diagnostic{"EAWR-UI-MPR-002", core::Severity::warning,
            "Multiplayer roster disabled: the mounted command bar has no component " + loaded.value->entry_template, {}, {}, {}, {}});
        return false;
    }
    const auto* header = loaded.value->header_template.empty() ? nullptr : catalog.find(loaded.value->header_template);
    fonts_ = &host.fonts();
    const auto text_style_of = [&](const data::ui::CommandBarComponent& component, presentation::ui::ResolvedFont& face) {
        face = fonts_->resolve({std::string(component.text(F::font_name)),
            component.integer(F::font_point_size).value_or(6)}, language);
        KitTextStyle style;
        style.font = fonts_->font(face);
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
    if (!frames.empty()) frame_ = host.texture(std::string(back ? frames.back() : frames.front()));
    header_text_ = text_style_of(header ? *header : *entry, header_face_);
    entry_text_ = text_style_of(header ? *header : *entry, entry_face_);
    layout_ = std::move(loaded.value);
    return true;
}

void MpRosterBoard::hide() {
    if (group_ && group_->is_visible()) group_->hide();
    drawn_.clear(); // the next show redraws
}

std::optional<std::int64_t> MpRosterBoard::take_action() {
    if (!visible()) return std::nullopt;
    for (auto& row : rows_) {
        if (!row.action || !row.action->is_pressed()) continue;
        row.action->set_pressed_no_signal(false);
        if (row.action->is_visible()) return row.action_id;
    }
    return std::nullopt;
}

void MpRosterBoard::show(const Show& request) {
    if (!request.parent || !layout_ || !fonts_) return;
    const auto& layout = *layout_;
    const auto lines = request.lines;
    if (lines.empty()) { hide(); return; }
    const Vector2 viewport = request.viewport;
    const auto& candidates = request.kind == Kind::galaxy ? layout.galaxy : request.kind == Kind::panel ? layout.panel : layout.strip;
    // The anchors a candidate names (the research dock) come and go while the list is up: the list is placed again when one moves.
    std::vector<Rect2> anchors;
    for (const auto& candidate : candidates) {
        const auto found = candidate.anchor != "viewport" && request.host ? request.host->anchor(candidate.anchor) : std::nullopt;
        anchors.push_back(found ? *found : Rect2(Vector2(), Vector2(-1.0F, -1.0F)));
    }
    const bool same = group_ && group_->is_visible() && viewport == viewport_ && request.kind == drawn_kind_
        && request.header == drawn_header_ && anchors == drawn_anchors_ && std::equal(lines.begin(), lines.end(), drawn_.begin(), drawn_.end());
    // A ping or credit change redraws only that text, but the rows are small, so one comparison of the whole list decides.
    if (same) return;
    viewport_ = viewport;
    drawn_kind_ = request.kind;
    drawn_header_ = request.header;
    drawn_anchors_ = anchors;
    drawn_.assign(lines.begin(), lines.end());

    const float ui = static_cast<float>(request.space.scale);
    const std::size_t shown_rows = std::min(lines.size(), request.max_rows);
    const auto apply_metrics = [&](KitTextStyle& style, const presentation::ui::ResolvedFont& face, const double step) {
        // Entry_Scale / Header_Scale scale the authored point size (our own presentation choice, not a retail value).
        const auto points = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<double>(face.point_size) * step)));
        const auto px = presentation::ui::font_pixels({points, false, 1.0}, presentation::ui::font_screen_height(request.space));
        style.size = px.glyph_height;
        const auto cell = presentation::ui::gdi_text_cell(fonts_->cache(), face, px.glyph_height);
        style.cell_ascent = cell.ascent;
        style.cell_descent = cell.descent;
    };
    apply_metrics(entry_text_, entry_face_, layout.entry_scale);
    apply_metrics(header_text_, header_face_, layout.header_scale);
    // A row is as tall as the text's own glyph cell (the font's height when the face has no GDI cell); nothing here invents a height.
    const auto line_height = [](const KitTextStyle& style) {
        const int cell = style.cell_ascent + style.cell_descent;
        return cell > 0 ? static_cast<float>(cell) : style.font.is_valid() ? style.font->get_height(style.size) : static_cast<float>(style.size);
    };
    const float row_height = line_height(entry_text_);
    const float padding = static_cast<float>(layout.panel_padding) * ui;
    const float gap = static_cast<float>(layout.row_gap) * ui;
    const float header_height = line_height(header_text_);
    const float indent = row_height * 0.6F; // a player listed under a faction line (our own presentation choice)

    const auto faction_icon = [&](const std::string& faction) -> Ref<Texture2D> {
        if (faction.empty() || !request.host) return {};
        const auto cached = icons_.find(faction);
        if (cached != icons_.end()) return cached->second;
        auto icon = request.host->faction_icon(faction);
        icons_.emplace(faction, icon);
        return icon;
    };
    const auto measure = [&](const std::string& value) {
        return entry_text_.font.is_valid()
            ? entry_text_.font->get_string_size(String::utf8(value.c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, entry_text_.size).x
            : static_cast<float>(value.size() * static_cast<std::size_t>(entry_text_.size));
    };
    std::vector<Ref<Texture2D>> line_icons(shown_rows);
    std::array<float, 5> column_widths{};
    float icon_width = 0, wide_width = 0;
    for (std::size_t index = 0; index < shown_rows; ++index) {
        const auto& line = lines[index];
        line_icons[index] = faction_icon(line.faction_icon);
        const auto& icon = line_icons[index];
        const bool has_icon = icon.is_valid() && icon->get_height() > 0;
        if (has_icon) icon_width = std::max(icon_width, row_height * icon->get_width() / icon->get_height());
        for (std::size_t column = 0; column < column_widths.size(); ++column) {
            if (line.columns[column].empty() || (column == 0 && has_icon)) continue;
            float width = measure(line.columns[column]);
            if (column == 1) {
                if (line.indented) width += indent;
                if (line.wide) { wide_width = std::max(wide_width, width); continue; }
            }
            column_widths[column] = std::max(column_widths[column], width);
        }
    }
    column_widths[0] = std::max(column_widths[0], icon_width);
    // Keep adjoining labels readable even when the authored row gap is zero.
    const float column_gap = std::max(gap, measure(" "));
    for (auto& column_width : column_widths) if (column_width > 0) column_width += column_gap;
    // A faction line's name runs on through the faction column: that column grows when the name is longer than both.
    if (wide_width > 0) {
        const float span = column_widths[1] + column_widths[2];
        if (span < wide_width + column_gap) column_widths[2] += wide_width + column_gap - span;
    }
    float inner_width = 0;
    for (const auto column_width : column_widths) inner_width += column_width;
    const bool any_colour = std::any_of(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(shown_rows),
        [](const auto& line) { return line.colour.has_value(); });
    const float chip_width = any_colour ? row_height + column_gap : 0.0F;
    float action_width = 0;
    for (std::size_t index = 0; index < shown_rows; ++index)
        if (!lines[index].action.empty()) action_width = std::max(action_width, measure(lines[index].action) + row_height * 1.5F);
    if (action_width > 0) action_width += column_gap;
    const float header_width = header_text_.font.is_valid()
        ? header_text_.font->get_string_size(request.header, HORIZONTAL_ALIGNMENT_LEFT, -1, header_text_.size).x : 0.0F;
    const float width = std::min(viewport.x, std::max(inner_width + chip_width + action_width, header_width) + padding * 2.0F);
    const Vector2 size(width, padding * 2.0F + header_height + static_cast<float>(shown_rows) * (row_height + gap));

    if (!group_) {
        group_ = memnew(Control);
        group_->set_name("EawrMpRoster");
        group_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        request.parent->add_child(group_);
        back_ = memnew(NinePatchRect);
        back_->set_name("EawrMpRosterBack");
        back_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        group_->add_child(back_);
        header_ = make_text_cell(group_);
    }
    // Candidates in order; the first whose box lies inside the viewport is used (the team dock anchor needs the dock shown).
    std::optional<Vector2> position;
    candidate_.clear();
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& candidate = candidates[index];
        Rect2 anchor(Vector2(), viewport);
        if (candidate.anchor != "viewport") {
            if (anchors[index].size.x < 0.0F) continue; // the anchor is not on screen
            anchor = anchors[index];
        }
        const Vector2 at = place(anchor, candidate.side, size, Vector2(static_cast<float>(candidate.x), static_cast<float>(candidate.y)) * ui);
        if (at.x < 0.0F || at.y < 0.0F || at.x + size.x > viewport.x || at.y + size.y > viewport.y) continue;
        position = at;
        candidate_ = candidate.anchor + "/" + candidate.side;
        break;
    }
    if (!position) {
        if (group_->is_visible()) group_->hide();
        return;
    }
    group_->set_position(*position);
    group_->set_size(size);
    rect_ = Rect2(*position, size);
    if (!group_->is_visible()) group_->show();

    if (frame_.is_valid()) {
        const float margin = std::min(static_cast<float>(layout.frame_width) * ui, std::min(size.x, size.y) * 0.5F);
        back_->set_texture(frame_);
        for (const auto side : {SIDE_LEFT, SIDE_TOP, SIDE_RIGHT, SIDE_BOTTOM})
            back_->set_patch_margin(side, static_cast<int>(std::lround(margin)));
        back_->set_position({});
        back_->set_size(size);
        back_->show();
    } else {
        back_->hide(); // the skin has no frame art: text over the world, nothing invented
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
    put(header_, header_text_, Rect2(Vector2(left, padding), Vector2(inner, header_height)), request.header, HORIZONTAL_ALIGNMENT_LEFT);

    while (rows_.size() < shown_rows) {
        Row row;
        row.chip = memnew(ColorRect);
        row.chip->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        group_->add_child(row.chip);
        for (auto& column : row.columns) column = make_text_cell(group_);
        rows_.push_back(row);
    }
    if (inner_width > inner - chip_width - action_width && inner_width > 0) {
        const float factor = std::max(0.0F, inner - chip_width - action_width) / inner_width;
        for (auto& column_width : column_widths) column_width *= factor;
    }
    struct Measure final : roster::TextMeasure {
        Ref<Font> font; int size{};
        double width(const std::string_view part) const override {
            return static_cast<double>(font->get_string_size(String::utf8(std::string(part).c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, size).x);
        }
    } fit_measure;
    fit_measure.font = entry_text_.font;
    fit_measure.size = entry_text_.size;
    const auto fit = [&](const std::string& value, const float room) {
        return String::utf8(roster::fit_text(value, static_cast<double>(room), fit_measure).c_str());
    };
    for (std::size_t index = 0; index < rows_.size(); ++index) {
        auto& cells = rows_[index];
        if (index >= shown_rows) {
            for (auto* cell : cells.columns) if (cell->is_visible()) cell->hide();
            cells.chip->hide();
            if (cells.action) cells.action->hide();
            continue;
        }
        const float top = padding + header_height + gap + static_cast<float>(index) * (row_height + gap);
        // Dimmed like a disabled control: a seat that is out or left. The spectator line is dimmed the same way.
        const auto& line = lines[index];
        const float alpha = line.dimmed ? 0.5F : 1.0F;
        if (line.colour) {
            const auto& colour = *line.colour;
            cells.chip->set_color(Color(colour[0] / 255.0F, colour[1] / 255.0F, colour[2] / 255.0F, alpha));
            cells.chip->set_position({left, top});
            cells.chip->set_size({row_height, row_height});
            cells.chip->show();
        } else cells.chip->hide();
        if (line.action.empty() || !request.action_theme.is_valid()) {
            if (cells.action) cells.action->hide();
        } else {
            if (!cells.action) {
                cells.action = memnew(EawrUiButton);
                cells.action->set_name("EawrMpRosterAction");
                cells.action->set_fit_to_rect(true);
                cells.action->set_toggle_mode(true);
                group_->add_child(cells.action);
            }
            group_->set_theme(request.action_theme);
            group_->set_theme_type_variation("EawrUi");
            cells.action_id = line.action_id;
            cells.action->set_text(String::utf8(line.action.c_str()));
            cells.action->set_pressed_no_signal(false);
            cells.action->set_position({size.x - padding - action_width + column_gap, top});
            cells.action->set_size({action_width - column_gap, row_height + gap});
            cells.action->show();
        }
        float x = left + chip_width;
        for (std::size_t column = 0; column < 5; ++column) {
            auto* cell = cells.columns[column];
            if (column == 0) {
                cell->set_meta("eawr_roster_player", static_cast<int64_t>(line.player));
                cell->set_meta("eawr_roster_faction", String::utf8(line.faction_icon.c_str()));
                cell->set_meta("eawr_roster_has_team", line.has_team);
            }
            const float step = column_widths[column];
            // A faction line's name runs on through the faction column, which then draws nothing of its own.
            float column_width = step;
            if (column == 1 && line.wide) column_width += column_widths[2];
            if (column == 2 && line.wide) column_width = 0;
            if (column_width <= 0) { if (cell->is_visible()) cell->hide(); x += step; continue; }
            const bool right_aligned = column == 4;
            const float pad = 2.0F * ui;
            const float shift = column == 1 && line.indented ? indent : 0.0F;
            const Rect2 box(Vector2(x + shift, top), Vector2(column_width - shift, row_height));
            const Ref<Texture2D> icon = column == 0 ? line_icons[index] : Ref<Texture2D>();
            cell->set_modulate(Color(1, 1, 1, icon.is_valid() ? alpha : 1.0F));
            if (icon.is_valid() && icon->get_height() > 0) {
                cell->set_name("EawrMpRosterFactionIcon");
                // The icon keeps its shape: as tall as the row, cut down to the column when it is wider.
                const Vector2 native = icon->get_size();
                float h = row_height;
                float w = native.y > 0 ? native.x * h / native.y : h;
                if (w > column_width - pad) { h *= (column_width - pad) / w; w = column_width - pad; }
                put(cell, entry_text_, box, String(), HORIZONTAL_ALIGNMENT_LEFT, alpha);
                cell->set_icon_texture(icon);
                cell->set_cell_portrait_box(Rect2(Vector2(0, (row_height - h) * 0.5F), Vector2(w, h)));
            } else {
                if (column == 0) cell->set_name("EawrMpRosterFactionText");
                cell->set_icon_texture(Ref<Texture2D>());
                put(cell, entry_text_, box, fit(line.columns[column], std::max(1.0F, column_width - pad - shift)),
                    right_aligned ? HORIZONTAL_ALIGNMENT_RIGHT : HORIZONTAL_ALIGNMENT_LEFT, alpha);
            }
            x += step;
        }
    }
}

std::string MpRosterBoard::report_json() const {
    std::ostringstream out;
    out << "{\"available\": " << (layout_ ? "true" : "false")
        << ", \"shown\": " << (visible() ? "true" : "false")
        << ", \"panel\": " << (drawn_kind_ == Kind::panel ? "true" : "false")
        << ", \"rows\": " << drawn_.size()
        << ", \"candidate\": \"" << candidate_ << "\""
        << ", \"rect\": [" << rect_.position.x << ", " << rect_.position.y << ", " << rect_.size.x << ", " << rect_.size.y << "]}";
    return out.str();
}

} // namespace eawr::presentation::godot_backend
