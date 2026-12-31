#include "live_battle_bounty.hpp"
#include "eawr/campaign/forecast_display.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp" // include-guard: keep (auto_resolve_texts English fallback table)
#include "notice_text.hpp"
#include "eawr/battle/start.hpp"
#include "galactic_mode_internal.hpp"
#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/theme.hpp"
#include "eawr/data/retail_values.hpp"
#include "ui/theme_builder.hpp"
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace model = presentation::ui;
bool GalacticMode::State::build_battle_dialog() {
    ++battle_metadata_generation;
    if (!filesystem || !hud || !hud_fonts) return true;
    auto loaded = data::ui::load_dialog_catalog(*filesystem);
    if (!loaded) { failure = core::format_diagnostic(loaded.error()); return false; }
    auto catalog = std::make_shared<data::ui::DialogCatalog>(std::move(loaded).value());
    bool invalid_search_layout{};
    planet_search_layout = galactic_view::load_planet_search_layout(*filesystem, invalid_search_layout);
    if (invalid_search_layout)
        godot::UtilityFunctions::push_warning("EAWR-UI-PLANET-SEARCH: invalid dialog layer; retaining the last valid definition");
    if (planet_search_layout) catalog->script.dialogs.push_back(planet_search_layout->dialog);
    auto loaded_atlas = UiTextures::load_atlas(*filesystem,
        "data/art/textures/" + catalog->skin.texture_file + ".mtd");
    auto atlas = std::make_shared<assets::MegaTextureAtlas>();
    std::shared_ptr<UiTextures> textures;
    if (loaded_atlas) {
        *atlas = std::move(loaded_atlas.value().atlas);
        textures = std::move(loaded_atlas.value().textures);
    } else {
        UtilityFunctions::push_warning(String::utf8(core::format_diagnostic(loaded_atlas.error()).c_str()));
        pending_texture_notes.push_back(galactic_view::unresolved_ui_texture_note(catalog->skin.texture_file));
        textures = std::make_shared<UiTextures>(*atlas, *filesystem);
    }
    textures->set_missing_fallback(missing_shell_texture());
    if (loaded_atlas && !textures->page_failure().empty()) {
        UtilityFunctions::push_warning(String::utf8(textures->page_failure().c_str()));
        pending_texture_notes.push_back(galactic_view::unresolved_ui_texture_note(catalog->skin.texture_file));
    }
    auto loaded_text = data::ui::shared_language_text_database(*filesystem, "english");
    if (!loaded_text) { failure = core::format_diagnostic(loaded_text.error()); return false; }
    const auto database = std::move(loaded_text).value();
    BattleDialog::Style style;
    style.text = [database](std::string_view key) {
        data::ui::TextLookup lookup(*database);
        return data::ui::to_utf8(lookup.text(key));
    };
    battle_text = style.text;
    auto forecast_style = campaign::load_forecast_presentation(*filesystem, galaxy ? galaxy->local.faction : std::string{});
    auto& skin = style.skin;
    skin = std::move(forecast_style.skin);
    const campaign::ForecastDisplay defaults;
    const auto resolve_piece = [this](const std::string& source) -> std::string {
        const auto dot = source.find('.');
        const auto bracket = source.find('[');
        if (bracket == std::string::npos) return source;
        if (dot >= bracket || !source.ends_with(']')) return {};
        const auto* part = command_catalog.find(source.substr(0, dot));
        const auto field = data::ui::field_from_tag(source.substr(dot + 1, bracket - dot - 1));
        if (!part || !field) return {};
        std::size_t index{};
        const auto end = source.data() + source.size() - 1;
        const auto parsed = std::from_chars(source.data() + bracket + 1, end, index);
        const auto list = part->list(*field);
        if (parsed.ec != std::errc{} || parsed.ptr != end || index >= list.size()) return {};
        return list[index];
    };
    // Resolve once per mounted HUD. A missing override must not turn every hover into a warning.
    for (const auto member : {
            &campaign::ForecastDisplay::body,
            &campaign::ForecastDisplay::edge,
            &campaign::ForecastDisplay::glow,
            &campaign::ForecastDisplay::divider,
            &campaign::ForecastDisplay::header,
            &campaign::ForecastDisplay::population,
            &campaign::ForecastDisplay::hero_frame,
            &campaign::ForecastDisplay::own_hero,
            &campaign::ForecastDisplay::enemy_hero,
            &campaign::ForecastDisplay::track,
            &campaign::ForecastDisplay::stronger,
            &campaign::ForecastDisplay::even,
            &campaign::ForecastDisplay::weaker,
            &campaign::ForecastDisplay::blue,
            &campaign::ForecastDisplay::missing,
            &campaign::ForecastDisplay::unknown}) {
        galactic_view::resolve_forecast_piece(skin.*member, defaults.*member, [&](const std::string& source) {
            const auto name = resolve_piece(source);
            return command_texture_optional(name).is_valid() ? name : std::string{};
        }, [](const std::string& source) {
            UtilityFunctions::push_warning(String::utf8(("Forecast asset unavailable: " + source).c_str()));
        });
    }
    // Some replacement atlases retain named, fully transparent slots. Sample
    // the same centre as the HUD tooltip theme, once while mounting the skin.
    const auto centre_alpha = [this](const std::string& name) {
        const auto texture = command_texture_optional(name);
        const auto pixels = texture.is_valid() ? texture->get_image() : Ref<Image>{};
        if (pixels.is_null() || pixels->is_empty()) return 0.0F;
        if (pixels->is_compressed() && pixels->decompress() != godot::OK) return 0.0F;
        return pixels->get_pixel(pixels->get_width() / 2, pixels->get_height() / 2).a;
    };
    if (centre_alpha(skin.divider) == 0) skin.divider = skin.glow;
    style.plain_headers = centre_alpha(skin.header) == 0;
    const auto alpha = centre_alpha(skin.body);
    const auto floor_alpha = skin.body_floor * .01F;
    // At full opacity the second pass reaches the authored popup's dense
    // interior. An explicit opacity reduction disables this compensation.
    if (skin.body_opacity == 100 && alpha > 0 && alpha < floor_alpha)
        style.body_underlay = std::min(1.0F, (floor_alpha - alpha) / (alpha * (1.0F - alpha)));
    const auto* header = command_catalog.find(skin.face);
    if (!header) {
        UtilityFunctions::push_warning("Forecast font component unavailable, using encyclopedia header");
        header = command_catalog.find(defaults.face);
    }
    if (header) {
        const auto face = hud_fonts->resolve({std::string(header->text(data::ui::Field::font_name)),
            header->integer(data::ui::Field::font_point_size).value_or(7)}, "english");
        style.face = hud_fonts->font(face, true);
        if (const auto c = header->color(data::ui::Field::text_color))
            style.ink = Color(c->r / 255.0F, c->g / 255.0F, c->b / 255.0F);
    }
    // Use the effective end-dialog title and the map popup's icon caption, including mod overrides.
    const auto card_font = [&](const std::string& component, const std::string& requested, int points) {
        const auto resolved = hud_fonts->resolve({requested, points}, "english");
        const auto font = requested.empty() || resolved.face.empty() ? Ref<Font>{} : hud_fonts->font(resolved);
        const auto used = font.is_valid() ? resolved.face : std::string("header fallback");
        UtilityFunctions::print(String::utf8(("Forecast font " + component + " requested " +
            (requested.empty() ? "missing component" : requested) + ", using " + used).c_str()));
        return font.is_valid() ? font : style.face;
    };
    model::FontRequest title_font{};
    if (const auto* summary = catalog->script.find("IDD_BATTLE_END_DIALOG")) {
        for (const auto& control : summary->controls) {
            if (control.id_name != skin.verdict_face) continue;
            const auto font = catalog->font(*summary, control);
            if (font.spec && font.spec->face)
                title_font = {*font.spec->face, static_cast<int>(font.spec->size.value_or(12))};
            break;
        }
    }
    style.verdict_face = card_font(skin.verdict_face, title_font.face, title_font.point_size);
    const auto* count_component = command_catalog.find(skin.count_face);
    style.count_face = card_font(skin.count_face,
        count_component ? std::string(count_component->text(data::ui::Field::font_name)) : std::string{},
        count_component ? count_component->integer(data::ui::Field::font_point_size).value_or(6) : 6);
    style.forecast_text = [keys = std::move(forecast_style.text_keys), text = style.text](std::string_view slot) {
        const auto at = keys.find(std::string(slot));
        if (at == keys.end()) return std::string{};
        auto result = text(at->second);
        if (result.empty() || result == at->second)
            for (const auto& entry : data::ui::auto_resolve_texts)
                if (entry.slot == slot) return data::ui::to_utf8(entry.english);
        return result;
    };
    style.advisor_point = [this]() -> std::optional<Vector2> {
        if (!command_bar || !advisor_anchor_present || !command_bar->is_visible_in_tree()) return {};
        const auto point = model::shell_to_screen({encyclopedia_anchor.x, encyclopedia_anchor.y, 0, 0},
            command_bar->placement());
        if (point.x <= 0 || point.y <= 0) return {};
        return Vector2(static_cast<float>(point.x), static_cast<float>(point.y));
    };
    style.card_sound = [this, open = skin.open_sound, close = skin.close_sound, idle = skin.play_shell_idle == "true"](bool opening) {
        if (opening && idle && shell_clip) shell_clip->playback().request();
        const auto& cue = opening ? open : close;
        if (audio && cue != "none" && cue != "inherit_button_hover") audio->ui_sound(cue);
    };

    // WGP-34: the summary picture belongs to the local faction.
    if (audio_catalog && content) for (const auto& [player, faction] : content->factions) {
        auto resolved = audio_catalog->resolve(faction.faction, data::Category::faction);
        if (!resolved) continue;
        auto& pictures = battle_space_pictures[player];
        for (std::size_t index = 0; index < pictures.size(); ++index)
            if (const auto* value = resolved.value().value(index == 0 ? "Space_Win_Image" : "Space_Lose_Image"))
                pictures[index] = value->value.raw_text;
    }
    // WBF-45/46: summary filtering and grouping read original type metadata, which the
    // art pass kept from its own resolve of each type.
    for (const auto& [name, art] : production_art) {
        if (!art.kept_tags) continue;
        galactic_view::CampaignResultType info;
        // The display name in `art.text` is not a key; resolve from the Text_ID.
        info.name = art.text_id.empty() ? name : battle_text(art.text_id);
        if (const auto* text = database->find(art.text_id)) info.lexical_name = text->value;
        else info.lexical_name = galactic_view::campaign_name_units(info.name);
        galactic_view::read_result_number(art.kept_tags->score_cost, info.score_cost);
        info.scored = info.score_cost >= 1;
        info.hero = data::retail::boolean(art.kept_tags->named_hero).value_or(false);
        battle_result_types.emplace(name, std::move(info));
        battle_tactical_types.emplace(battle::type_id(name), name);
    }
    style.texture = [this](std::string_view type) {
        const auto art = production_art.find(std::string(type));
        return command_texture(art == production_art.end() ? std::string(type) : art->second.icon);
    };
    style.dialog = [this, catalog, atlas, textures, database, text = style.text](std::string_view id, Vector2 size) {
        model::ThemeSources sources;
        sources.catalog = catalog.get(); sources.atlas = &atlas->directory;
        sources.standalone = model::vfs_standalone_textures(*filesystem);
        sources.fonts = &hud_fonts->cache(); sources.language = "english";
        const auto& families = hud_fonts->system_families();
        sources.system = [&families](std::string_view face) { return model::match_system_face(face, families).has_value(); };
        const auto space = model::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
        const auto theme = model::build_theme_model(sources, space);
        auto native_theme = build_theme(theme, *textures, *hud_fonts);

        const auto* definition = catalog->script.find(id);
        if (!definition) return BuiltDialog{};
        data::ui::TextLookup lookup(*database);
        // WGP-37: the campaign score is a full-screen dialog like the battle summary.
        const auto placement = id == "IDD_BATTLE_END_DIALOG" ? model::Placement::full_screen_stretched
            : id == "IDD_CAMPAIGN_SCORE_DIALOG" ? model::Placement::full_screen : model::Placement::centre;
        auto built = build_dialog(*definition, theme, &lookup, placement, false,
            [this](std::string_view cue) { if (audio) audio->ui_sound(cue); });
        built.frame->set_theme(native_theme);
        for (auto& gadget : built.gadgets) if (gadget.control &&
            (gadget.id == "IDC_TITLE_STATIC" || gadget.id == "IDC_TIME_STATIC"
                || gadget.id == "IDC_BATTLE_END_PLANET_STATIC")) {
            const String role = gadget.statement == "RTEXT" ? "R_Text"
                : gadget.statement == "LTEXT" ? "L_Text" : "Global_Default";
            gadget.control->add_theme_color_override(role + String("_top"), Color(1, 1, 1, 1));
            gadget.control->add_theme_color_override(role + String("_bottom"), Color(1, 1, 1, 1));
        }
        return built;
    };
    style.pending = [this, texture = style.texture, text = style.text](Vector2 size, bool single, bool passive, bool join, bool land) {
        auto built = build_pending_battle_hud(*filesystem, command_catalog, *hud_fonts, command_faction, size, single, passive, join, land, texture,
            [this](std::string_view name) { return shell_texture(name); }, text,
            [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
        if (built.frame && kit_theme_builder) built.frame->set_theme(kit_theme_builder(size));
        return built;
    };
    style.pending_click_sound = [this](bool single, bool begin) {
        const auto* component = command_catalog.find(begin ? (single ? "attack_button_single" : "choice_button_left")
                                                        : "choice_button_right");
        auto cue = component ? component->text(data::ui::Field::click_sfx) : std::string_view{};
        if (cue.empty()) if (const auto* option_component = command_catalog.find("b_option_g"))
            cue = option_component->text(data::ui::Field::click_sfx);
        if (audio && !cue.empty()) audio->ui_sound(cue);
    };
    battle_dialog_builder = style.dialog;
    // #8803: the same kit theme for the players list, which no retail dialog authors.
    kit_theme_builder = [this, catalog, atlas, textures](Vector2 size) {
        model::ThemeSources sources;
        sources.catalog = catalog.get(); sources.atlas = &atlas->directory;
        sources.standalone = model::vfs_standalone_textures(*filesystem);
        sources.fonts = &hud_fonts->cache(); sources.language = "english";
        const auto& families = hud_fonts->system_families();
        sources.system = [&families](std::string_view face) { return model::match_system_face(face, families).has_value(); };
        const auto space = model::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
        return build_theme(model::build_theme_model(sources, space), *textures, *hud_fonts);
    };
    battle_dialog = std::make_unique<BattleDialog>(*hud, std::move(style),
        [this](std::uint64_t id, galactic_view::BattleChoice choice) {
            if (options.hud_provider) {
                if (const auto result = options.hud_provider->choose_battle(*this, id, choice)) return *result;
            }
            return battle_choice_sink && battle_choice_sink(id, choice);
        });
    battle_dialog->set_refused_press([this](std::uint64_t id, galactic_view::BattleChoice choice, bool already_sent) {
        if (battle_refused_sink) battle_refused_sink(id, choice, already_sent);
    });
    if (options.hud_provider && !options.hud_provider->battle_dialog(*this)) return false;
    return true;
}
void GalacticMode::State::service_battle_dialog(double delta) {
    static_cast<void>(delta);
    if (!battle_dialog) return;
    if (options.hud_provider) options.hud_provider->publish_battle(*this);
    battle_dialog->service_layout(delta, save_controls && save_controls->visible());
    if (audio) {
        const auto& view = battle_dialog->view();
        audio->battle_summary(view.conflict, view.phase == galactic_view::BattleDialogPhase::summary, view.won);
        // DEV-43: Retreat at the prompt loads no battle and shows no summary, so no later step returns the galaxy to its
        // strategic playlist. Fight keeps the pending music for the loading screen (WGP-26): it leaves a conflict behind.
        if (view.phase == galactic_view::BattleDialogPhase::hidden && audio->prompt_music()) {
            const auto frame = battle_dialog_frame();
            if (!frame.pending_conflict && !frame.conflict && frame.summary_hold == 0) audio->battle_prompt_closed();
        }
    }
    if (battle_dialog->visible()) {
        cancel_fleet_drag();
        // WGUI-171: the pending HUD shell leaves keyboard camera input live.
        // #7798: and the middle-mouse / right-button drag, which this per-frame clear used to end.
        // Progress and summary retain their modal input barrier.
        if (battle_dialog->view().phase != galactic_view::BattleDialogPhase::choice) {
            held.clear();
            orbiting = false; scrolling = false;
        }
    }
}
void GalacticMode::State::service_battle_advisor() {
    if (!game || !galaxy || !battle_text || options.hud_provider) return;
    const auto outcome = battle_dialog_frame().auto_resolve_outcome;
    if (!galactic_view::advise_outcome(advised_outcome,
            outcome ? std::optional<std::uint64_t>(outcome->result.conflict) : std::nullopt)) return;
    const auto local = galaxy->local.player;
    const auto planet = static_cast<sim::galactic::PlanetId>(outcome->planet);
    // WGUI-120: an uninvolved observer's result line needs known fleet presence at the planet (read from the
    // publication shown when the outcome arrives). The planet's visibility counts even when no fleet survives there
    // (the original asks the planet, not a fleet), so a land battle between two other factions is announced too.
    const bool presence = std::any_of(fleet_intelligence.presence.begin(), fleet_intelligence.presence.end(),
        [&](const auto& row) { return row.planet == planet; })
        || std::binary_search(fleet_intelligence.presence_planets.begin(), fleet_intelligence.presence_planets.end(), planet);
    std::vector<galactic_view::CampaignRecordEntry> record;
    record.reserve(outcome->record.size());
    for (const auto& row : outcome->record) record.push_back({row.original_type, row.owner});
    const auto faction = [this](std::uint32_t owner) { return faction_display_name(owner); };
    const auto type = [this](std::string_view name) -> const galactic_view::CampaignResultType* {
        const auto at = battle_result_types.find(std::string(name));
        return at == battle_result_types.end() ? nullptr : &at->second;
    };
    const auto lines = galactic_view::auto_resolve_notices(record, local, outcome->invader, outcome->defender,
        outcome->result.winner, outcome->land, presence, faction, planet_notice_name(planet),
        [&](std::string_view name) { const auto* info = type(name); return info && info->hero; },
        [&](std::string_view name) { const auto* info = type(name); return info ? info->name : std::string(name); });
    for (const auto& line : lines) {
        const auto format = battle_text(line.key);
        if (format.empty() || format == line.key) continue; // no text database entry: no invented wording
        AdvisorLine entry;
        entry.text = String::utf8(galactic_view::expand_notice_text(format, line.tokens).c_str());
        entry.colour = {255, 24, 39, 255}; // WAR-64 / WGUI-120: ordinary red entries with no explicit sound (the queue plays the message cue)
        approach_text.push_back(std::move(entry));
    }
}
}
