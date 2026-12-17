// The galactic build tray in the build bar's place (docs/ui/galactic-build-tray.md, GBT-15 to GBT-18): two rows at the
// slots' place, only as wide as they need; the handle expands them. The slot controls stay alive but unseen, the controls
// above the bar ride on the tray's top edge with the art under them, and the bar plate ends at a narrowed tray. Every
// change here is undone by restore_bar(); presentation only.

#include "galactic_build_tray.hpp"
#include "galactic_mode_internal.hpp"
#include "../settings_store.hpp"
#include "eawr/mods/discovery.hpp"
#include "eawr/presentation/ui/build_tray_body.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui/hud_icon_text.hpp"
#include "ui/input_routing.hpp"
#include "ui/tactical_hud_internal.hpp"

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace tray = presentation::ui::build_tray;
namespace {

constexpr float kHandleWidthShare = 0.8F;  // the handle between the two queues is narrower than the add-on tray's
constexpr float kRidingMargin = 4.0F;      // reference units of art kept around the controls that ride
constexpr float kBorderReach = 12.0F;      // reference units above the slots within which the bar's art ends in a border

Rect2 rect_of(const tray::Box& box) { return Rect2(box.x, box.y, box.width, box.height); }
tray::Box box_of(const Rect2& rect) { return {rect.position.x, rect.position.y, rect.size.x, rect.size.y}; }

class ShellPicture final : public tray::BarPicture {
public:
    explicit ShellPicture(const EawrTacticalHud& bar) : bar_(bar) {}
    bool solid(const float x, const float y) const override { return bar_.authored_art_solid(x, y); }

private:
    const EawrTacticalHud& bar_;
};

// GBT-26: how far above its slot box (`step` -1) or below it (+1) the bar's plate ends (pixels), where that is a thin
// border: the middle of seven columns across the box. 0 for a bar that paints on past kBorderReach (queue lights, a
// status row, a bar body) or not at all.
float border_height(const EawrTacticalHud& bar, const Rect2& grid, const float ui, const float step = -1.0F) {
    const float reach = kBorderReach * ui;
    std::array<float, 7> heights{};
    for (std::size_t column = 0; column < heights.size(); ++column) {
        const float x = grid.position.x + grid.size.x * static_cast<float>(column + 1) / 8.0F;
        float height = 0.0F;
        const float edge = step < 0.0F ? grid.position.y : grid.get_end().y;
        while (height <= reach && bar.authored_art_solid(x, edge + step * (height + 0.5F))) height += 1.0F;
        heights[column] = height;
    }
    std::sort(heights.begin(), heights.end());
    const float middle = heights[heights.size() / 2];
    return middle <= reach ? middle : 0.0F;
}

std::uint64_t mix(const std::uint64_t seed, const std::uint64_t value) {
    return (seed ^ value) * 0x100000001b3ULL;
}

std::uint64_t mix(const std::uint64_t seed, const float value) {
    return mix(seed, static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(value)));
}

} // namespace

bool GalacticBuildTray::replace_wanted() const {
    // GBT-13: any layout error keeps the original bar.
    if (!layout_ || layout_error_) return false;
    const auto* saved = ActiveSettings::get();
    static const presentation::ui::GameplaySettings untouched{};
    return presentation::ui::galactic_build_tray_mode(saved ? saved->gameplay : untouched, layout_->enabled_by_default,
               layout_->replace_bar_by_default)
        == presentation::ui::BuildTrayMode::replace_bar;
}

std::optional<Rect2> GalacticBuildTray::replaced_grid(GalacticMode::State& state, const Vector2& slot_size) {
    if (slots_for_ != state.command_bar->get_instance_id()) {
        slots_.clear();
        slot_names_.clear();
        for (const auto& name : state.choice_buttons) {
            if (name.empty()) continue;
            auto* button = state.command_buttons.at(name);
            slots_.push_back({button, button->get_position(), std::nullopt, nullptr, -1});
            slot_names_.push_back(name);
        }
        slots_for_ = state.command_bar->get_instance_id();
        slot_boxes_.clear();
    }
    // Asked every frame: the box is worked out again only when the bar placed or sized a slot anew.
    bool changed = slot_boxes_.size() != slots_.size() || slot_box_size_ != slot_size;
    slot_boxes_.resize(slots_.size());
    slot_box_size_ = slot_size;
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        auto& slot = slots_[index];
        slot.note();
        const auto box = box_of(Rect2(slot.base, slot.control->get_size()));
        if (box == slot_boxes_[index]) continue;
        slot_boxes_[index] = box;
        changed = true;
    }
    if (changed) {
        const auto grid = tray::slot_grid(slot_boxes_, slot_size.x, slot_size.y);
        slot_box_ = grid ? std::optional<Rect2>(rect_of(*grid)) : std::nullopt;
    }
    return slot_box_;
}

bool GalacticBuildTray::layout_replaced(GalacticMode::State& state) {
    const auto& layout = *layout_;
    const auto& choices = state.selected_hud.choices;
    const auto found = state.command_buttons.find(layout.entry_template);
    if (found == state.command_buttons.end() || !found->second) return false;
    const auto grid = replaced_grid(state, found->second->get_size());
    if (!grid) return false;
    const auto placement = state.command_bar->placement();
    const float ui = static_cast<float>(placement.scale);

    const auto card = state.planet_info_card_across();
    const LayoutKey key{state.selected_planet, state.selected_hud.space_tab, ui, state.hud->get_size(), *grid,
        card ? Rect2(card->first, card->second, 0.0F, 0.0F) : Rect2(), true, open_};
    if (shown_key_ && *shown_key_ == key && shown_choices_ == choices && (replacing_ ? panel_->is_visible() : bar_kept_))
        return true;
    bar_kept_ = false;
    auto grouping = group_choices(state, tray::replace_header_gap_share);
    if (!grouping) return false;
    shown_key_ = key;
    shown_choices_ = choices;
    grid_ = grid;

    // GBT-16: the normal width is the mod's bar unless the layout names a narrower one for this mod chain.
    std::vector<std::string> mod_keys;
    for (const auto& folder : vfs::mod_chain_folders(state.options.mod_root))
        if (!folder.empty()) mod_keys.push_back(mods::folder_mod_id(folder));
    const auto units = tray::normal_width_units(layout, mod_keys);
    full_width_ = grid->size.x;
    // GBT-24: a bar drawn out under the planet card stops the tray beside it (the card's place in the mod's layout).
    max_width_ = card ? tray::width_beside_card(grid->position.x, full_width_, card->first, card->second, kRidingMargin * ui)
                      : full_width_;
    normal_width_ = units ? std::min(static_cast<float>(*units) * ui, max_width_) : max_width_;
    // GBT-27: with no choices the tray stands empty at the normal width. A tray as wide as the bar has nothing to keep:
    // the original bar shows.
    const bool empty = !state.selected_hud.has_choices;
    if (empty && normal_width_ >= full_width_ - 0.5F) {
        restore_bar();
        if (panel_) panel_->hide();
        if (handle_) handle_->hide();
        handle_docked_ = false;
        bar_kept_ = true;
        return true;
    }
    const bool expanded = open_ && !empty;

    const float bottom = grid->get_end().y;
    border_ = border_height(*state.command_bar, *grid, ui);
    foot_ = border_height(*state.command_bar, *grid, ui, 1.0F);
    const float handle_height = static_cast<float>(layout.handle.height) * ui;
    const float available = std::max(0.0F, free_height(state, bottom) - std::max(strip_height_, handle_height));
    // The class split or the broad rows (GBT-05) is the add-on tray's own choice for this planet (its header gap, width
    // and room above the bar), so both states and both tray modes show the same headings.
    auto addon = group_choices(state, 0.75F);
    if (!addon) return false;
    addon->full.panel_width = addon->compact.panel_width = panel_width(state, *grid);
    const bool broad = tray::fit_with_fallback(addon->fine, addon->broad, addon->full, addon->compact, addon->options,
        free_height(state, grid->position.y - handle_height)).broad;
    const auto& fallback = broad ? grouping->broad : grouping->fine;
    // GBT-16: the width follows the two collapsed rows; expanding keeps it.
    float width = tray::content_width(fallback, grouping->full, normal_width_, max_width_);
    grouping->full.panel_width = grouping->compact.panel_width = width;
    // Every choice stays reachable: an expanded tray that would lose some beside the card takes the bar's width.
    if (expanded && width < full_width_
        && tray::fit_to_height(fallback, grouping->full, grouping->compact, grouping->options, available).packed.omitted != 0) {
        width = full_width_;
        grouping->full.panel_width = grouping->compact.panel_width = width;
    }
    broad_rows_ = broad;
    // GBT-25: on the broad headings, break out the narrow groups this tray still has room for.
    auto groups = !broad ? grouping->fine
        : expanded ? tray::break_out_expanded(grouping->broad, grouping->narrow, grouping->full, grouping->compact,
                      grouping->options, available)
                : tray::break_out_collapsed(grouping->broad, grouping->narrow, grouping->full);
    // Legacy #10296: on the fine headings, what the fold would put in Other keeps its broad heading when that fits (both states).
    if (!broad) {
        const auto fold = tray::fit_to_height(groups, grouping->full, grouping->compact, grouping->options, available);
        if (tray::other_entries(fold.packed) != 0) {
            auto arranged = tray::break_out_expanded(grouping->broad, grouping->narrow, grouping->full, grouping->compact,
                grouping->options, available);
            const auto fit = tray::fit_to_height(arranged, grouping->full, grouping->compact, grouping->options, available);
            if (tray::other_entries(fit.packed) < tray::other_entries(fold.packed)) groups = std::move(arranged);
        }
    }

    tray::TrayGeometry geometry;
    std::vector<tray::Group> shown_groups;
    if (expanded) {
        auto fit = tray::fit_to_height(groups, grouping->full, grouping->compact, grouping->options, available);
        compact_ = fit.compact;
        const auto& metrics = fit.compact ? grouping->compact : grouping->full;
        auto packed = fit.packed;
        if (choices.empty()) packed.height = 2.0F * metrics.padding + metrics.row_height();
        packed.height = std::max(packed.height, grid->size.y + border_);
        geometry = tray::place(packed, metrics, grid->position.x, bottom);
        hidden_ = 0;
        omitted_by_layout_ = fit.packed.omitted;
        report_lost(state);
        rows_shown_ = fit.packed.rows.size();
        shown_groups = std::move(fit.packed.groups);
    } else {
        auto collapsed = tray::pack_collapsed(groups, grouping->full);
        compact_ = false;
        geometry = tray::place(collapsed.packed, grouping->full, grid->position.x, bottom);
        // GBT-27: the empty tray is as tall as two headed rows, so what rides on it does not jump between planets.
        const float blank = empty ? tray::empty_collapsed_height(grouping->full) : 0.0F;
        const float height = std::max({collapsed.packed.height, blank, grid->size.y + border_});
        geometry.panel = {grid->position.x, bottom - height, width, height};
        hidden_ = collapsed.hidden;
        omitted_by_layout_ = 0;
        rows_shown_ = collapsed.packed.rows.size();
        shown_groups = std::move(collapsed.packed.groups);
    }
    groups_shown_ = shown_groups.size();
    entries_shown_ = geometry.entries.size();
    const float entry_scale = static_cast<float>(compact_ ? layout.compact_entry_scale : layout.entry_scale);
    replacing_ = true;
    show_panel(state, rect_of(geometry.panel), *grid);
    show_choices(state, *grouping, geometry, shown_groups, entry_scale);

    place_replaced_handle(state);
    // GBT-27: nothing to open. The handle keeps its place in the layout (the queue strip's gap) but is not there.
    if (empty) {
        handle_->hide();
        handle_docked_ = false;
    }
    return true;
}

void GalacticBuildTray::place_replaced_handle(GalacticMode::State& state) {
    // A tab in the middle of the tray's top edge, between the two queues, with an arrow for what a press does, or in
    // its place the number of choices the collapsed rows leave out (legacy #10575).
    const auto& definition = layout_->handle;
    const float ui = static_cast<float>(state.command_bar->placement().scale);
    const Vector2 size(static_cast<float>(definition.width) * ui * kHandleWidthShare,
        static_cast<float>(definition.height) * ui);
    handle_rect_ = Rect2(Vector2(std::round(panel_rect_.get_center().x - size.x * 0.5F), panel_rect_.position.y - size.y), size);
    handle_->set_position(handle_rect_.position);
    handle_->set_size(size);
    handle_->set_hit_rect(Rect2(Vector2(), size));
    handle_text_->hide();
    handle_->show();
    handle_docked_ = true;
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!arrow_item_.is_valid()) {
        arrow_item_ = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(arrow_item_, handle_->get_canvas_item());
    }
    rendering->canvas_item_clear(arrow_item_);
    const Vector2 centre = size * 0.5F;
    const Color face(0.84F, 0.9F, 1.0F, 1.0F);
    const Color dark(0.04F, 0.08F, 0.2F, 1.0F); // the rim keeps the face readable on a mod's bright button
    shown_count_ = tray::handle_count(open_, hidden_);
    const Ref<Font> font = handle_text_->font();
    if (!shown_count_.empty() && font.is_valid()) {
        // The text gets smaller, never the button wider.
        const String text = String::utf8(shown_count_.c_str());
        int pixels = std::max(6, static_cast<int>(std::lround(size.y * 0.65F)));
        const auto width = [&] { return font->get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x; };
        while (pixels > 6 && width() > size.x * 0.66F) --pixels;
        const Vector2 at(std::round(centre.x - width() * 0.5F),
            std::round(centre.y + static_cast<float>(pixels) * 0.39F)); // half the height of the digits
        font->draw_string_outline(arrow_item_, at, text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels,
            std::max(2, pixels / 4), dark);
        font->draw_string(arrow_item_, at, text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels, face);
        return;
    }
    const float half = size.y * 0.3F, rise = size.y * 0.18F;
    const float tip = open_ ? rise : -rise;
    PackedVector2Array points;
    points.push_back(centre + Vector2(-half, -tip));
    points.push_back(centre + Vector2(half, -tip));
    points.push_back(centre + Vector2(0.0F, tip));
    PackedColorArray colour;
    colour.push_back(face);
    rendering->canvas_item_add_polygon(arrow_item_, points, colour);
    points.push_back(points[0]);
    PackedColorArray rim;
    rim.push_back(dark);
    rendering->canvas_item_add_polyline(arrow_item_, points, rim, std::max(1.0F, 1.5F * ui), true);
}

void GalacticBuildTray::follow_slots(GalacticMode::State& state) {
    // The slot controls stay (stories flash and force-click them by name, tutorial arrows point at them), but are not
    // drawn and take no pointer. Each stands where the tray shows its choice.
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        auto& slot = slots_[index];
        slot.note();
        if (slot.control->get_visibility_layer() != 0) {
            slot.control->set_visibility_layer(0);
            slot.control->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        }
        const auto shown = state.displayed_choices.find(slot_names_[index]);
        if (shown == state.displayed_choices.end()) continue;
        const auto stand_on = [&slot](const Control& card) {
            slot.move_to(card.get_position() + (card.get_size() * card.get_scale() - slot.control->get_size()) * 0.5F);
        };
        const auto entry = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& candidate) {
            return candidate.shown && candidate.choice.type_id == shown->second.type_id;
        });
        if (entry == entries_.end()) {
            // A choice the two rows leave out stands on the handle, which shows it: an arrow for it points there.
            if (hidden_ != 0 && handle_) stand_on(*handle_);
            continue;
        }
        stand_on(*entry->button);
        const Color modulate = slot.control->get_modulate();
        if (entry->button->get_modulate() != modulate) entry->button->set_modulate(modulate);
    }
}

float GalacticBuildTray::place_queue_strip(GalacticMode::State& state, const float left, const float right,
    const float edge, const float centre_gap) {
    // GBT-19: the 7 + 7 stacked strip stands on the tray's top edge; the bar's own queue slots are hidden while it does.
    lifts_ = {};
    return queue_strip_.place(state, *tray_layer(state), *layout_,
        {left, right, edge, centre_gap, border_ > 0.0F});
}

void GalacticBuildTray::follow_replaced(GalacticMode::State& state) {
    if (!grid_ || !panel_ || !panel_->is_visible()) return;
    follow_slots(state);
    const float edge = panel_rect_.position.y;
    strip_height_ = place_queue_strip(state, panel_rect_.position.x, panel_rect_.get_end().x, edge, handle_rect_.size.x);
    ride_controls(state, edge - std::max(strip_height_, handle_rect_.size.y));
}

void GalacticBuildTray::list_candidates(GalacticMode::State& state) {
    if (candidates_for_ == state.command_bar->get_instance_id() && candidates_buttons_ == state.command_buttons.size()) return;
    candidates_for_ = state.command_bar->get_instance_id();
    candidates_buttons_ = state.command_buttons.size();
    candidates_.clear();
    // The bar's controls that could be above it: not the slots, the queues or the (never shown) scroll arrows.
    const auto excluded = [&](const std::string& name) {
        if (name == "b_scroll_left" || name == "b_scroll_right") return true;
        if (std::find(slot_names_.begin(), slot_names_.end(), name) != slot_names_.end()) return true;
        for (const auto& queue : state.queue_buttons)
            if (std::find(queue.begin(), queue.end(), name) != queue.end()) return true;
        return false;
    };
    for (const auto& [name, button] : state.command_buttons)
        if (button && !excluded(name)) candidates_.emplace_back(name, button);
    for (const auto& [name, label] : state.command_labels) candidates_.emplace_back(name, label);
    if (state.allegiance_icon) candidates_.emplace_back("Text_Allegiance_A", state.allegiance_icon);
}

void GalacticBuildTray::ride_controls(GalacticMode::State& state, const float strip_top) {
    const auto placement = state.command_bar->placement();
    const float ui = static_cast<float>(placement.scale);
    if (!(ui > 0.0F)) return;
    list_candidates(state);

    // Planned again only when the tray, the bar's placement or what is shown changed.
    std::uint64_t key = 0xcbf29ce484222325ULL;
    for (const float value : {strip_top, panel_rect_.position.x, panel_rect_.size.x, ui, grid_->position.y}) key = mix(key, value);
    for (const auto& candidate : candidates_)
        key = mix(key, static_cast<std::uint64_t>(candidate.second->is_visible() ? 2U : 1U));

    if (key != riding_key_) {
        riding_key_ = key;
        release_riding();
        std::vector<tray::Box> boxes;
        std::vector<std::pair<std::string, Control*>> visible;
        for (const auto& [name, control] : candidates_) {
            const auto* anchor = state.command_anchors.find(name);
            if (!anchor || !control->is_visible()) continue;
            const auto pixels = presentation::ui::shell_to_screen(anchor->rect, placement);
            boxes.push_back({static_cast<float>(pixels.x), static_cast<float>(pixels.y), static_cast<float>(pixels.width),
                static_cast<float>(pixels.height)});
            visible.emplace_back(name, control);
        }
        const tray::Box covered{panel_rect_.position.x, strip_top, panel_rect_.size.x, grid_->get_end().y - strip_top};
        const ShellPicture picture(*state.command_bar);
        const auto plan = tray::plan_riding(boxes, box_of(*grid_), covered, kRidingMargin * ui, 0.0F, &picture);
        riding_dy_ = plan.dy;

        std::vector<Control*> members;
        for (const auto index : plan.members) {
            const auto& [name, control] = visible[index];
            members.push_back(control);
            if (const auto icon = state.command_label_icons.find(name); icon != state.command_label_icons.end())
                members.push_back(icon->second);
            if (name == "Text_Day_Counter")
                for (auto* pip : state.fiscal_pips)
                    if (pip) members.push_back(pip);
        }
        if (!members.empty()) {
            if (!riding_layer_) {
                riding_layer_ = memnew(Control);
                riding_layer_->set_name("GalacticBuildTrayRiding");
                riding_layer_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                // The moved art takes the pointer as it did in the bar: clicks stop on it, the wheel goes on to the
                // map as through the bar's own mask. It lies under the riders, which are picked first.
                riding_art_ = memnew(EawrUiHitMask);
                riding_art_->set_force_pass_scroll_events(true);
                riding_art_->set_hit_test([this](const double x, const double y) {
                    return riding_art_hit(Vector2(static_cast<float>(x), static_cast<float>(y)));
                });
                riding_layer_->add_child(riding_art_);
                tray_layer(state)->add_child(riding_layer_);
            }
            // Remember every place before the first one moves; keep the bar's drawing order among the riders.
            for (auto* control : members)
                riders_.push_back({control, control->get_position(), std::nullopt, control->get_parent(), control->get_index()});
            std::sort(riders_.begin(), riders_.end(), [](const Moved& a, const Moved& b) { return a.index < b.index; });
            for (auto& rider : riders_) {
                rider.parent->remove_child(rider.control);
                riding_layer_->add_child(rider.control);
            }
        }

        // The art under the riders moves with them; its authored place is left open.
        ride_holes_.clear();
        for (const auto& band : plan.art)
            ride_holes_.push_back({static_cast<float>((band.x - placement.left) / placement.scale),
                static_cast<float>((placement.bottom - band.bottom()) / placement.scale),
                static_cast<float>((band.right() - placement.left) / placement.scale),
                static_cast<float>((placement.bottom - band.y) / placement.scale)});
        draw_riding_art(state, ride_holes_, -plan.dy / ui);
        auto holes = ride_holes_;
        // GBT-16: the bar plate is not drawn past a narrowed tray.
        if (panel_rect_.size.x < full_width_ - 0.5F) {
            constexpr float beyond = 1.0e6F;
            holes.push_back({static_cast<float>((panel_rect_.get_end().x - placement.left) / placement.scale), -beyond, beyond, beyond});
        }
        state.command_bar->set_art_holes(std::move(holes));

        // What the planet info button has to clear: the tray with its queue and handle, and the riders and their art in
        // their new place.
        obstacles_.clear();
        obstacles_.push_back(covered);
        for (auto band : plan.art) {
            band.y += plan.dy;
            obstacles_.push_back(band);
        }
        for (const auto index : plan.members) {
            auto box = boxes[index];
            box.y += plan.dy;
            obstacles_.push_back(box);
        }
    }

    for (auto& rider : riders_) {
        rider.note();
        rider.move_to(rider.base + Vector2(0.0F, riding_dy_));
    }

}

void GalacticBuildTray::lift_planet_info(GalacticMode::State& state) {
    // GBT-18: the button (the planet view's own shell) is at its authored place here.
    planet_info_lift_ = 0.0F;
    if (auto* button = state.planet_info_button;
        replacing_ && state.command_bar && button && button->is_visible_in_tree()) {
        const Rect2 now = button->get_global_rect();
        const Rect2 authored(now.position - state.command_bar->get_global_position(), now.size);
        planet_info_lift_ = tray::lift_clear(box_of(authored), obstacles_,
            kRidingMargin * static_cast<float>(state.command_bar->placement().scale));
        if (planet_info_lift_ > 0.0F) button->set_position(button->get_position() - Vector2(0.0F, planet_info_lift_));
    }
    // The planet card stands on the button and is drawn over it, so it moves by the same amount (or back to 0).
    if (auto* card = state.planet_info_card) card->set_position(Vector2(0.0F, -planet_info_lift_));
}

bool GalacticBuildTray::riding_art_hit(const Vector2& point) const {
    if (riding_items_.empty() || !state_ || !state_->command_bar) return false;
    const auto placement = state_->command_bar->placement();
    if (!(placement.scale > 0.0)) return false;
    const Vector2 authored = point - Vector2(0.0F, riding_dy_);
    const auto x = static_cast<float>((authored.x - placement.left) / placement.scale);
    const auto y = static_cast<float>((placement.bottom - authored.y) / placement.scale);
    return std::any_of(ride_holes_.begin(), ride_holes_.end(), [&](const auto& band) { return band.contains(x, y); })
        && state_->command_bar->authored_hit(authored.x, authored.y);
}

void GalacticBuildTray::draw_riding_art(GalacticMode::State& state, const std::vector<presentation::ui::ShellRect>& bands,
    const float rise) {
    clear_riding_art();
    if (!riding_art_ || bands.empty() || riders_.empty()) return;
    const auto shell = state.command_bar->placement();
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto alternate = state.command_bar->alternate();
    for (const auto& mesh : state.command_bar->meshes()) {
        if (mesh.texture.is_null() || (mesh.alternate && mesh.alternate != alternate)) continue;
        PackedVector2Array points, uvs;
        PackedColorArray colours;
        PackedInt32Array indices;
        for (const auto& band : bands) {
            for (const auto& triangle : presentation::ui::inside_rect(mesh.triangles, band, 0.0F, rise)) {
                for (const auto& vertex : triangle.vertices) {
                    indices.push_back(static_cast<int32_t>(points.size()));
                    points.push_back(Vector2(static_cast<float>(shell.left + vertex.position.x * shell.scale),
                        static_cast<float>(shell.bottom - vertex.position.y * shell.scale)));
                    uvs.push_back(Vector2(vertex.uv.x, vertex.uv.y));
                    colours.push_back(Color(1, 1, 1, 1));
                }
            }
        }
        if (indices.is_empty()) continue;
        const RID item = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(item, riding_art_->get_canvas_item());
        rendering->canvas_item_set_default_texture_repeat(item, RenderingServer::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
        rendering->canvas_item_set_default_texture_filter(item, RenderingServer::CANVAS_ITEM_TEXTURE_FILTER_LINEAR);
        if (mesh.blend == presentation::ui::ShellBlend::additive) {
            if (additive_.is_null()) {
                additive_.instantiate();
                additive_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
            }
            rendering->canvas_item_set_material(item, additive_->get_rid());
        }
        if (mesh.uv_scroll_rate[0] != 0.0F || mesh.uv_scroll_rate[1] != 0.0F) {
            const Ref<ShaderMaterial> material = state.command_bar->make_scroll_material(mesh.uv_scroll_rate);
            rendering->canvas_item_set_material(item, material->get_rid());
            riding_scroll_.push_back(material);
        }
        rendering->canvas_item_add_triangle_array(item, indices, points, colours, uvs, PackedInt32Array(),
            PackedFloat32Array(), mesh.texture->get_rid());
        riding_items_.push_back(item);
    }
}

void GalacticBuildTray::clear_riding_art() {
    if (RenderingServer* rendering = RenderingServer::get_singleton())
        for (const RID& item : riding_items_) rendering->free_rid(item);
    riding_items_.clear();
    riding_scroll_.clear();
}

void GalacticBuildTray::release_riding() {
    // Back into the bar at their own places, lowest index first so each lands where it was.
    for (auto& rider : riders_) {
        if (rider.applied && rider.control->get_position() == *rider.applied) rider.control->set_position(rider.base);
        riding_layer_->remove_child(rider.control);
        rider.parent->add_child(rider.control);
        rider.parent->move_child(rider.control, std::min(rider.index, rider.parent->get_child_count() - 1));
    }
    riders_.clear();
    clear_riding_art();
    riding_dy_ = 0.0F;
}

void GalacticBuildTray::restore_bar() {
    if (!replacing_) return;
    replacing_ = false;
    for (auto& slot : slots_) {
        slot.control->set_visibility_layer(1);
        slot.control->set_mouse_filter(Control::MOUSE_FILTER_STOP);
        if (slot.applied && slot.control->get_position() == *slot.applied) slot.control->set_position(slot.base);
        slot.applied.reset();
    }
    for (auto& entry : entries_) entry.button->set_modulate(Color(1, 1, 1, 1));
    release_riding();
    riding_key_ = 0;
    ride_holes_.clear();
    if (state_ && state_->command_bar) state_->command_bar->set_art_holes({});
    planet_info_lift_ = 0.0F;
    hidden_ = 0;
    shown_count_.clear();
    grid_.reset();
    if (arrow_item_.is_valid()) RenderingServer::get_singleton()->canvas_item_clear(arrow_item_);
    if (handle_text_) handle_text_->show();
}

} // namespace eawr::presentation::godot_backend
