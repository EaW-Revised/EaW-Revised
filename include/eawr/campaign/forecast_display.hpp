#pragma once

#include <charconv>
#include <map>
#include <string>
#include <string_view>

namespace eawr::vfs { class Vfs; }

namespace eawr::campaign {

// Local presentation only. The reader keeps the layer order, including faction-specific changes.
struct ForecastDisplay {
    int open_ms{250};
    int close_ms{350};
    int fade_in_ms{100};
    int fade_out_ms{90};
    std::string anchor{"droid"};
    std::string trigger{"hover"};
    std::string face{"encyclopedia_header_text"};
    std::string verdict_face{"IDC_TITLE_STATIC"};
    std::string count_face{"encyclopedia_icon"};
    std::string open_sound{"inherit_button_hover"};
    std::string close_sound{"none"};
    std::string play_shell_idle{"true"};
    int unknown_half_pp{20};
    int partial_half_pp{10};
    std::string without_intel{"range"};
    std::string enemy_types{"map"};
    int zone_percent{50};
    int width{500};
    int min_height{224};
    int padding{10};
    int column_step{244};
    int heading_x{13};
    int heading_y{20};
    int verdict_x{157};
    int comment_y{48};
    int strength_width{180};
    int bar_y{65};
    int bar_height{10};
    int loss_y{93};
    int loss_width{170};
    int divider_y{111};
    int divider_height{2};
    int header_y{124};
    int header_height{28};
    int header_inset{8};
    int first_row_y{161};
    int row_step{52};
    int visible_rows{3};
    int cells_across{4};
    int icon_size{49};
    int icon_x{6};
    int cell_step{56};
    int count_width{34};
    int count_height{20};
    int medal_size{21};
    int medal_x{-4};
    int medal_y{25};
    int edge_grow{2};
    int glow_grow{11};
    int body_opacity{100};
    int body_floor{90};
    int unframed_gap{44};
    int reference_height{1080};
    int min_scale_percent{75};
    int safe_inset{8};
    int button_gap{10};
    int offset_x{0};
    int offset_y{0};
    int label_size{16};
    int verdict_size{19};
    int count_size{14};
    int outline{1};
    int muted_percent{75};
    std::string body{"help_back.Blank_Texture_Name[0]"};
    std::string edge{"help_back.Icon_Alternate_Texture_Name[0]"};
    std::string glow{"help_back.Icon_Alternate_Texture_Name[1]"};
    std::string divider{"help_back.Icon_Alternate_Texture_Name[0]"};
    std::string header{"e_topbar2.tga"};
    std::string population{"e_topbar.tga"};
    std::string hero_frame{"g_hero_icon.Selected_Texture_Name[0]"};
    std::string own_hero{"g_hero.Icon_Alternate_Texture_Name[0]"};
    std::string enemy_hero{"g_hero.Icon_Alternate_Texture_Name[1]"};
    std::string track{"st_health_bar.Bar_Texture_Name[0]"};
    std::string stronger{"st_health_bar.Bar_Overlay_Name[10]"};
    std::string even{"st_health_bar.Bar_Overlay_Name[4]"};
    std::string weaker{"st_health_bar.Bar_Overlay_Name[3]"};
    std::string blue{"st_shields_medium.Bar_Overlay_Name[10]"};
    std::string missing{"i_button_temporary.tga"};
    std::string unknown{"i_button_unknown.tga"};

    bool assign(std::string_view tag, std::string_view key, std::string_view value) {
        if (value.empty() || value.size() > 256) return false;
        const auto number = [value](int& field, int low, int high) {
            int parsed{};
            const auto end = value.data() + value.size();
            const auto result = std::from_chars(value.data(), end, parsed);
            if (result.ec != std::errc{} || result.ptr != end || parsed < low || parsed > high) return false;
            field = parsed;
            return true;
        };
        if (tag == "ForecastMenu") {
            if (key == "open_ms") return number(open_ms, 0, 60000);
            if (key == "close_ms") return number(close_ms, 0, 60000);
            if (key == "fade_in_ms") return number(fade_in_ms, 0, 60000);
            if (key == "fade_out_ms") return number(fade_out_ms, 0, 60000);
            if (key == "anchor" && (value == "droid" || value == "button")) { anchor = value; return true; }
            if (key == "trigger" && (value == "hover" || value == "always")) { trigger = value; return true; }
            if (key == "verdict_face") { verdict_face = value; return true; }
            if (key == "count_face") { count_face = value; return true; }
            if (key == "face") { face = value; return true; }
            if (key == "open_sound") { open_sound = value; return true; }
            if (key == "close_sound") { close_sound = value; return true; }
            if (key == "play_shell_idle" && (value == "true" || value == "false")) { play_shell_idle = value; return true; }
        }
        if (tag == "ForecastIntel") {
            if (key == "unknown_half_pp") return number(unknown_half_pp, 1, 49);
            if (key == "partial_half_pp") return number(partial_half_pp, 1, 49);
            if (key == "without_intel" && (value == "range" || value == "hide_bar")) { without_intel = value; return true; }
            if (key == "enemy_types" && (value == "map" || value == "off")) { enemy_types = value; return true; }
            if (key == "zone_percent") return number(zone_percent, 1, 100);
        }
        if (tag == "ForecastLayout") {
            if (key == "width") return number(width, 1, 4096);
            if (key == "min_height") return number(min_height, 1, 4096);
            if (key == "padding") return number(padding, 0, 4096);
            if (key == "column_step") return number(column_step, 1, 4096);
            if (key == "heading_x") return number(heading_x, 0, 4096);
            if (key == "heading_y") return number(heading_y, 0, 4096);
            if (key == "verdict_x") return number(verdict_x, 0, 4096);
            if (key == "comment_y") return number(comment_y, 0, 4096);
            if (key == "strength_width") return number(strength_width, 1, 4096);
            if (key == "bar_y") return number(bar_y, 0, 4096);
            if (key == "bar_height") return number(bar_height, 1, 4096);
            if (key == "loss_y") return number(loss_y, 0, 4096);
            if (key == "loss_width") return number(loss_width, 1, 4096);
            if (key == "divider_y") return number(divider_y, 0, 4096);
            if (key == "divider_height") return number(divider_height, 1, 4096);
            if (key == "header_y") return number(header_y, 0, 4096);
            if (key == "header_height") return number(header_height, 1, 4096);
            if (key == "header_inset") return number(header_inset, 0, 4096);
            if (key == "first_row_y") return number(first_row_y, 0, 4096);
            if (key == "row_step") return number(row_step, 1, 4096);
            if (key == "visible_rows") return number(visible_rows, 1, 16);
            if (key == "cells_across") return number(cells_across, 1, 16);
            if (key == "icon_size") return number(icon_size, 1, 128);
            if (key == "icon_x") return number(icon_x, 0, 4096);
            if (key == "cell_step") return number(cell_step, 1, 4096);
            if (key == "count_width") return number(count_width, 1, 4096);
            if (key == "count_height") return number(count_height, 1, 4096);
            if (key == "medal_size") return number(medal_size, 1, 128);
            if (key == "medal_x") return number(medal_x, -512, 4096);
            if (key == "medal_y") return number(medal_y, -512, 4096);
            if (key == "edge_grow") return number(edge_grow, 0, 4096);
            if (key == "glow_grow") return number(glow_grow, 0, 4096);
            if (key == "body_floor") return number(body_floor, 0, 100);
            if (key == "unframed_gap") return number(unframed_gap, 0, 4096);
            if (key == "body_opacity") return number(body_opacity, 1, 100);
            if (key == "reference_height") return number(reference_height, 1, 4096);
            if (key == "min_scale_percent") return number(min_scale_percent, 1, 100);
            if (key == "safe_inset") return number(safe_inset, 0, 4096);
            if (key == "button_gap") return number(button_gap, 0, 4096);
            if (key == "offset_x") return number(offset_x, -512, 4096);
            if (key == "offset_y") return number(offset_y, -512, 4096);
            if (key == "label_size") return number(label_size, 1, 128);
            if (key == "verdict_size") return number(verdict_size, 1, 128);
            if (key == "count_size") return number(count_size, 1, 128);
            if (key == "outline") return number(outline, 0, 8);
            if (key == "muted_percent") return number(muted_percent, 1, 100);
        }
        if (tag == "ForecastPiece") {
            if (key == "body") { body = value; return true; }
            if (key == "edge") { edge = value; return true; }
            if (key == "glow") { glow = value; return true; }
            if (key == "divider") { divider = value; return true; }
            if (key == "header") { header = value; return true; }
            if (key == "population") { population = value; return true; }
            if (key == "hero_frame") { hero_frame = value; return true; }
            if (key == "own_hero") { own_hero = value; return true; }
            if (key == "enemy_hero") { enemy_hero = value; return true; }
            if (key == "track") { track = value; return true; }
            if (key == "stronger") { stronger = value; return true; }
            if (key == "even") { even = value; return true; }
            if (key == "weaker") { weaker = value; return true; }
            if (key == "blue") { blue = value; return true; }
            if (key == "missing") { missing = value; return true; }
            if (key == "unknown") { unknown = value; return true; }
        }
        return false;
    }

    [[nodiscard]] bool fits() const {
        return width >= 240 && min_height >= first_row_y + icon_size && row_step >= icon_size
            && width > 2 * heading_x + strength_width && verdict_x > heading_x && verdict_x < width - heading_x
            && width > 2 * (loss_width + heading_x) && width > column_step + 2 * padding
            && header_height + header_y <= first_row_y && column_step >= cells_across * cell_step
            && width >= padding + column_step + icon_x + (cells_across - 1) * cell_step + icon_size
            && partial_half_pp <= unknown_half_pp;
    }
};

// This is the entire viewer-facing result. Profiles, solver content and session
// ownership remain on the campaign side of the loader.
struct ForecastPresentation {
    ForecastDisplay skin;
    std::map<std::string, std::string> text_keys;
};

[[nodiscard]] ForecastPresentation load_forecast_presentation(const vfs::Vfs&, std::string_view faction);

struct ForecastDisplayOverride {
    std::string faction, tag, key, value;
};

} // namespace eawr::campaign
