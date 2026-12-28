// The galactic custom-campaign staging model (MNU-34, WGP-29/40/65..67): which campaign entries the
// list shows and in which order, the faction drop-down, the difficulty radios, when Start and the
// options button are available and what Start asks the host for. Engine-free; the facts are synthetic, so a mod's names stand for the stock ones.

#include "eawr/presentation/ui/campaign_setup.hpp"
#include "eawr/presentation/ui/galaxy_extents.hpp"
#include "ui_test_support.hpp"
#include "../../apps/viewer/src/list_row_click.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace ui = eawr::presentation::ui;

void expect(const bool condition, const std::string& message) { eawr::test::ui::expect(condition, message.c_str()); }

ui::CampaignFacts entry(std::string name, std::string set, std::string faction, std::string title, std::int64_t sort) {
    ui::CampaignFacts facts;
    facts.name = std::move(name);
    facts.campaign_set = std::move(set);
    facts.faction = std::move(faction);
    facts.title = std::move(title);
    facts.sort_order = sort;
    return facts;
}

// Three scenarios of three factions each, as the stock data has them, under invented names.
std::vector<ui::CampaignFacts> stock_like() {
    std::vector<ui::CampaignFacts> out;
    for (const auto& [set, title, sort] : std::vector<std::tuple<std::string, std::string, int>>{
             {"Set_Gamma", "Gamma Gateways", 3}, {"Set_Alpha", "alpha Footing", 1}, {"Set_Beta", "Beta Origin", 2}}) {
        for (const char* faction : {"Wardens", "Raiders", "Syndicate"}) {
            out.push_back(entry(set + "_" + faction, set, faction, title, sort));
        }
    }
    return out;
}

std::vector<ui::FactionFacts> factions() {
    return {{"Wardens", "Warden League", true}, {"Raiders", "raider fleet", true},
            {"Syndicate", "The Syndicate", true}, {"Hostile", "Hostile", false}};
}

void listing() {
    ui::CampaignSetupModel model(stock_like(), factions());
    expect(model.rows().size() == 3, "WGP-65: one representative per Campaign_Set, not one per faction");
    expect(model.rows()[0].title == "alpha Footing" && model.rows()[1].title == "Beta Origin"
               && model.rows()[2].title == "Gamma Gateways",
           "WGP-66: ascending Sort_Order");
    expect(model.rows()[0].campaign == 3, "WGP-65: the first entry of the set in the data's order represents it");

    // Equal sort keys compare the localized titles case-insensitively.
    std::vector<ui::CampaignFacts> ties{entry("B", "S_B", "F", "bravo", 5), entry("A", "S_A", "F", "Alpha", 5),
                                         entry("C", "S_C", "F", "charlie", 5)};
    ui::CampaignSetupModel tied(ties, factions());
    expect(tied.rows()[0].title == "Alpha" && tied.rows()[1].title == "bravo" && tied.rows()[2].title == "charlie",
           "WGP-66: equal Sort_Order orders by display name, ignoring case");

    // The unlisted, multiplayer and tutorial entries never show.
    std::vector<ui::CampaignFacts> filtered = stock_like();
    filtered[0].listed = false;
    filtered[1].multiplayer = true;
    filtered.push_back(entry("Tut", "Set_Tut", "Wardens", "Tutorial", 0));
    filtered.back().tutorial = true;
    filtered.push_back(entry("Story", "Set_Story", "Wardens", "Story", 0));
    filtered.back().listed = false;
    ui::CampaignSetupModel visible(filtered, factions());
    // Set_Gamma's first entry is unlisted and its second is multiplayer; the third still represents it.
    expect(visible.rows().size() == 3 && visible.rows()[2].title == "Gamma Gateways",
           "WGP-65: a set is represented by its first admitted entry; tutorial and unlisted entries are excluded");
    expect(visible.campaigns().size() == filtered.size(), "the model keeps every entry for the faction variants");

    ui::CampaignSetupModel none({}, factions());
    expect(none.rows().empty() && !ui::campaign_entry_disabled_reason(none.rows().size(), {}).empty(),
           "data that lists no campaign keeps the entry off with a reason");
    expect(ui::campaign_entry_disabled_reason(3, {}).empty(), "listed campaigns turn the entry on");
    expect(!ui::campaign_entry_disabled_reason(3, "unreadable").empty(), "a data problem keeps the entry off");
}

void factions_and_start() {
    ui::CampaignSetupModel model(stock_like(), factions());
    expect(model.factions().size() == 3, "WGP-40: only playable factions are offered");
    expect(std::none_of(model.factions().begin(), model.factions().end(), [](const auto& faction) {
        return faction.name == "Hostile";
    }), "an authored non-playable faction is not a selectable side");
    // WGP-40a: the data's own order (Wardens, Raiders, Syndicate), not the display-name order
    // (raider fleet, Warden League, The Syndicate).
    expect(model.factions()[0].name == "Wardens" && model.factions()[1].name == "Raiders"
               && model.factions()[2].name == "Syndicate",
           "WGP-40a: the drop-down lists the playable factions in the faction table's order");
    expect(model.selected_faction() == std::size_t{0} && model.factions()[*model.selected_faction()].name == "Wardens",
           "DEV-52: with nothing chosen the first offered side is selected");
    expect(!model.selected_row() && model.description().empty() && !model.can_start(),
           "WGP-40/66: opening selects no campaign and Start is off");
    expect(!model.start_request() && !model.start_disabled_reason().empty(), "Start without a campaign says why");
    expect(model.difficulty() == ui::CampaignDifficulty::normal, "WGP-40: difficulty is normal on open");

    auto nonplayable_variant = stock_like();
    nonplayable_variant.push_back(entry("Set_Beta_Hostile", "Set_Beta", "Hostile", "Beta Origin", 2));
    ui::CampaignSetupModel with_owner(nonplayable_variant, factions());
    expect(with_owner.campaigns().size() == nonplayable_variant.size()
        && std::none_of(with_owner.factions().begin(), with_owner.factions().end(), [](const auto& faction) {
            return faction.name == "Hostile";
        }), "a campaign variant naming a non-playable owner does not make that owner selectable");
    ui::CampaignSetupModel no_playable(stock_like(), {{"Hostile", "Hostile", false}});
    expect(no_playable.factions().empty() && !no_playable.selected_faction() && !no_playable.start_request(),
        "no playable faction leaves the selector empty and cannot start");

    model.select_row(1);
    expect(model.selected() != nullptr && model.selected()->title == "Beta Origin", "a row selects");
    model.select_faction(0); // Wardens: the list is in table order
    expect(model.can_start(), "WGP-67: a campaign and a faction with a variant enable Start");
    const auto request = model.start_request();
    expect(request && request->campaign == "Set_Beta_Wardens" && request->faction == "Wardens"
               && request->difficulty == "normal" && !request->custom_options
               && request->kind == ui::CampaignStartRequest::Kind::custom,
           "WGP-29: Start asks for the set's entry of the chosen faction at the chosen difficulty");

    model.select_faction(1);
    expect(model.start_request() && model.start_request()->campaign == "Set_Beta_Raiders",
           "WGP-29: another faction starts that faction's entry of the same set");

    // DEV-26: a faction the set has no entry for is absent from the choices.
    std::vector<ui::CampaignFacts> sparse = stock_like();
    sparse.erase(std::remove_if(sparse.begin(), sparse.end(), [](const ui::CampaignFacts& facts) {
                     return facts.campaign_set == "Set_Beta" && facts.faction == "Raiders";
                 }), sparse.end());
    ui::CampaignSetupModel missing(sparse, factions());
    missing.select_row(1);
    expect(missing.factions().size() == 2 && missing.factions()[1].name == "Syndicate",
           "DEV-26: missing variant is filtered, remaining order retained");
    missing.select_faction(1);
    expect(missing.can_start(), "another faction of that set starts");

    // Names are the data's: a faction name case difference still finds its entry.
    std::vector<ui::CampaignFacts> cased = {entry("Only", "S", "WARDENS", "One", 1)};
    ui::CampaignSetupModel folded(cased, factions());
    folded.select_row(0);
    folded.select_faction(0); // Wardens
    expect(folded.can_start(), "faction names compare case-insensitively, as the data's names do");

    // An unlisted set is not selectable by index.
    model.select_row(99);
    expect(!model.selected_row(), "an out-of-range row selects nothing");
    model.reset();
    expect(!model.selected_row() && model.selected_faction() == std::size_t{0} && model.difficulty() == ui::CampaignDifficulty::normal,
           "reopening resets the choices");
}

// WGP-66/67: the profile's last campaign.
void last_campaign() {
    ui::CampaignSetupModel model(stock_like(), factions(), ui::CampaignHostSupport{true, true});
    expect(model.selected_name().empty(), "no row, nothing to remember");
    model.select_row(1);
    const std::string remembered(model.selected_name());
    expect(remembered == "Set_Beta_Wardens", "WGP-67: the row's own entry is remembered");
    model.select_faction(2);
    expect(model.selected_name() == remembered, "WGP-67: the side does not change what is remembered");

    model.reset(remembered);
    expect(model.selected_row() == std::size_t{1} && model.can_start() && model.options_visible()
        && model.selected_faction() == std::size_t{0} && model.difficulty() == ui::CampaignDifficulty::normal,
        "WGP-66/40: reopening selects the remembered campaign, with the first side and normal difficulty");
    model.reset("set_beta_WARDENS");
    expect(model.selected_row() == std::size_t{1}, "data names compare without case");
    model.reset("Set_Beta_Raiders");
    expect(!model.selected_row(), "WGP-66: another entry of the set is not the listed one");
    model.reset("Set_Of_Another_Mod");
    expect(!model.selected_row() && !model.can_start() && model.factions().size() == 3,
        "WGP-66: a campaign the data does not list selects nothing");

    // The remembered campaign offers fewer sides than the whole table: the first offered one is selected.
    auto sparse = stock_like();
    std::erase_if(sparse, [](const auto& facts) { return facts.campaign_set == "Set_Beta" && facts.faction == "Wardens"; });
    ui::CampaignSetupModel fewer(sparse, factions());
    fewer.reset("Set_Beta_Raiders");
    expect(fewer.selected_row() == std::size_t{1} && fewer.factions().size() == 2 && fewer.start_request()
        && fewer.start_request()->campaign == "Set_Beta_Raiders", "DEV-26/52: the sides follow the remembered campaign");
}

// WGP-40a: one list for the whole dialog. Every playable faction is a row: the named ones in table order, then the
// factions without display text (blank rows) in table order, also a faction that no campaign offers.
void side_list_is_the_table() {
    std::vector<ui::FactionFacts> table{{"Rebel", "Rebellion", true}, {"Pirates", "Pirates", false},
        {"Empire", "Empire", true}, {"Dummy_1", "", true}, {"Hutts", "Hutts", false},
        {"Zed", "Zed", true}, {"Dummy_2", "", true}};
    std::vector<ui::CampaignFacts> campaigns{entry("Set_A_Rebel", "Set_A", "Rebel", "A", 1),
        entry("Set_A_Empire", "Set_A", "Empire", "A", 1)};
    ui::CampaignSetupModel model(campaigns, table, ui::CampaignHostSupport{true, true});
    expect(model.factions().size() == 5, "WGP-40a: every playable faction is a row, none is capped");
    const std::vector<std::string> order{"Rebel", "Empire", "Zed", "Dummy_1", "Dummy_2"};
    for (std::size_t i = 0; i < order.size(); ++i)
        expect(model.factions()[i].name == order[i], "WGP-40a: named rows follow the table order (not the display names), blank rows come last");
    expect(model.factions()[3].title.empty() && model.factions()[4].title.empty(),
           "WGP-40a: a faction without display text is a row with no caption");
    expect(*model.selected_faction() == 0, "DEV-52: the first playable row is selected on open");

    // DEV-26: choosing a campaign removes sides without an entry in its set.
    model.select_row(0);
    expect(model.factions().size() == 2 && model.factions()[0].name == "Rebel"
               && model.factions()[1].name == "Empire" && model.selected_faction() == 0,
           "DEV-26/52: only campaign variants remain, in table order, the offered side stays selected");
    model.select_faction(1);
    model.select_faction(3);
    expect(model.selected_faction() == 1, "stale side indices cannot select a removed side");
    model.select_faction(0);
    expect(model.can_start() && model.options_available(), "WGP-40b: a side with an entry enables both");
    expect(model.factions().size() == 2, "choosing a side never changes the filtered list");
    model.select_row(std::nullopt);
    expect(model.factions().size() == 5 && model.selected_faction() == 0,
           "clearing the campaign restores every side and preserves its selected identity");
}

// WGP-40b: the options button is hidden with no campaign, follows the entry's custom-settings flag, and a side with no
// entry leaves its visibility alone.
void options_visibility() {
    std::vector<ui::FactionFacts> table{{"Rebel", "Rebellion", true}, {"Empire", "Empire", true},
        {"Zed", "Zed", true}};
    std::vector<ui::CampaignFacts> campaigns{entry("Set_A_Rebel", "Set_A", "Rebel", "A", 1),
        entry("Set_A_Empire", "Set_A", "Empire", "A", 1)};
    campaigns[1].supports_custom_settings = false;
    ui::CampaignSetupModel model(campaigns, table, ui::CampaignHostSupport{true, true});
    expect(!model.options_visible(), "WGP-40b: no campaign selected: the options button is hidden");
    model.select_row(0);
    model.select_faction(0);
    expect(model.options_visible() && model.options_available(), "WGP-40b: a supporting entry shows and enables it");
    model.select_faction(2);
    expect(model.options_visible() && model.options_available(),
           "DEV-26: a removed side index leaves the valid selected variant alone");
    model.select_faction(1);
    expect(!model.options_visible() && !model.options_available(),
           "WGP-40b: an entry that does not support custom settings hides it");
    model.select_faction(2);
    expect(!model.options_visible(), "WGP-40b: a side with no entry leaves it as it was (hidden)");
    model.select_row(std::nullopt);
    expect(!model.options_visible(), "WGP-40b: deselecting the campaign hides it");
}

// DEV-26: campaign-side shapes found in stock, RaW and BFC, with invented identities.
void campaign_side_filter() {
    auto all = factions();
    all.push_back({"Blank", "", true});
    auto campaigns = stock_like(); // stock: every globally playable side has a variant
    campaigns.push_back(entry("Alpha_Blank", "Set_Alpha", "Blank", "alpha Footing", 1));
    campaigns.push_back(entry("Pair_A", "Pair", "WARDENS", "Pair", 4));
    campaigns.push_back(entry("Pair_B", "PAIR", "Raiders", "Pair", 4)); // RaW: two sides
    campaigns.push_back(entry("Solo", "", "Syndicate", "Solo", 5)); // standalone entry
    campaigns.push_back(entry("NoPlayer", "Empty", "Hostile", "Empty", 6));
    ui::CampaignSetupModel model(campaigns, all, {true, true});
    model.select_row(0);
    expect(model.factions().size() == 4 && model.factions().back().name == "Blank"
        && model.factions().back().title.empty(), "all-playable campaign retains every row and blank caption");
    model.select_faction(0);
    model.select_row(3);
    expect(model.factions().size() == 2 && model.factions()[0].name == "Wardens"
        && model.factions()[1].name == "Raiders" && model.selected_faction() == 0,
        "two-side campaign uses case-insensitive set/player identities and retains the chosen identity");
    expect(model.start_request() && model.start_request()->campaign == "Pair_A",
        "filtered row starts its authored player variant");
    model.select_row(1); // BFC also authors sets lacking one of the global sides
    expect(model.factions().size() == 3 && model.selected_faction() == 0,
        "switching to a broader campaign restores sides without losing the selected identity");
    model.select_row(4);
    expect(model.factions().size() == 1 && model.factions()[0].name == "Syndicate"
        && model.can_start(), "standalone campaign matches its own identity and selects its only side");
    model.select_row(3); // Pair offers no Syndicate
    expect(model.factions().size() == 2 && model.selected_faction() == 0,
        "DEV-52: a campaign without the chosen side selects the first offered one");
    model.select_row(5);
    expect(model.factions().empty() && !model.selected_faction() && !model.can_start()
        && !model.options_available(), "campaign with no globally playable variant keeps both gates off");
    model.reset();
    expect(model.factions().size() == 4 && model.selected_faction() == 0 && !model.can_start(),
        "reopening restores the full table and default selection");
}

void difficulty_and_options() {
    ui::CampaignSetupModel model(stock_like(), factions());
    expect(model.difficulty_available(ui::CampaignDifficulty::normal)
               && !model.difficulty_available(ui::CampaignDifficulty::easy)
               && !model.difficulty_available(ui::CampaignDifficulty::hard),
           "a host without difficulty levels offers normal only");
    expect(!model.select_difficulty(ui::CampaignDifficulty::hard) && model.difficulty() == ui::CampaignDifficulty::normal,
           "an unavailable level is refused and the choice stays");
    expect(!model.difficulty_reason(ui::CampaignDifficulty::hard).empty()
               && model.difficulty_reason(ui::CampaignDifficulty::normal).empty(),
           "an unavailable level has its reason, the available one has none");
    model.select_row(0);
    expect(!model.options_available() && !model.options_disabled_reason().empty(),
           "a host that applies no options keeps the options button off with its reason");

    ui::CampaignSetupModel capable(stock_like(), factions(), ui::CampaignHostSupport{true, true});
    capable.select_row(0);
    expect(capable.select_difficulty(ui::CampaignDifficulty::hard) && capable.start_request()
               && capable.start_request()->difficulty == "hard",
           "a capable host takes the other levels, and Start carries the level");
    expect(capable.select_difficulty(ui::CampaignDifficulty::easy) && capable.start_request()
               && capable.start_request()->difficulty == "easy",
           "#7017 easy is taken and carried like hard");
    capable.reset();
    capable.select_row(0);
    expect(capable.difficulty() == ui::CampaignDifficulty::normal && capable.start_request()
               && capable.start_request()->difficulty == "normal",
           "WGP-40: reopening the screen starts at normal again");
    expect(capable.options_available(), "WGP-67: a supporting campaign with a variant enables options");

    std::vector<ui::CampaignFacts> unsupported = stock_like();
    for (auto& facts : unsupported) facts.supports_custom_settings = false;
    ui::CampaignSetupModel plain(unsupported, factions(), ui::CampaignHostSupport{true, true});
    plain.select_row(0);
    expect(plain.can_start() && !plain.options_available() && !plain.options_disabled_reason().empty(),
           "WGP-67: Supports_Custom_Settings false turns options off but not Start");
    ui::CampaignSetupModel unselected(stock_like(), factions(), ui::CampaignHostSupport{true, true});
    expect(!unselected.options_available(), "WGP-67: no campaign, no options");
}

void technology_options() {
    auto campaigns = stock_like();
    for (auto& row : campaigns) { row.starting_credits = 12000; row.starting_tech = 1; row.maximum_tech = 4; }
    auto fs = factions(); fs[0].displayed_tech_adjustment = 1;
    ui::CampaignSetupModel model(campaigns, fs, {false, true}); model.select_row(0); model.select_faction(0);
    expect(model.open_options() && model.tech_options().starting == 2 && model.tech_options().maximum == 5,
        "WGP-190 authored defaults are displayed with the selected faction adjustment");
    model.close_options(true);
    expect(!model.start_request()->economy && !model.start_request()->custom_options,
        "opening and accepting defaults preserves authored creation for every faction");
    model.open_options(); model.select_maximum_tech(5); model.close_options(true);
    expect(model.start_request()->economy.has_value(), "touching the unchanged maximum enables custom options");
    model.open_options(); model.default_options(); model.close_options(true);
    for (const auto level : {1, 2, 3, 4, 5}) {
        expect(model.open_options() && model.select_starting_tech(level), "each retail level can be selected");
        model.close_options(true);
        // WGP-68/70: reopening the page with custom options on clamps the authored 12000 to the slider's upper limit.
        expect(model.start_request()->economy->starting_tech == level
            && model.start_request()->economy->maximum_tech == 5
            && model.start_request()->economy->credits == (level == 1 ? 12000 : 10000), "launch uses the visible level once, not a second display adjustment");
    }
    model.open_options(); model.select_maximum_tech(1);
    expect(model.tech_options().maximum == 5, "maximum cannot fall below starting");
    model.select_starting_tech(2); model.select_maximum_tech(3); model.select_starting_tech(5);
    expect(model.tech_options().starting == 3 && model.tech_options().maximum == 3, "starting cannot exceed maximum");
    model.close_options(false);
    expect(model.start_request()->economy->starting_tech == 5, "cancel discards edits");
    model.open_options(); model.default_options(); model.close_options(false);
    expect(model.start_request()->economy->starting_tech == 5, "cancel after Defaults keeps accepted options");
    model.open_options(); model.default_options(); model.close_options(true);
    expect(!model.start_request()->economy, "accept Defaults restores authored creation");
    model.open_options(); model.select_starting_tech(4); model.close_options(true); model.select_faction(1);
    expect(!model.start_request()->economy, "faction change clears custom options");
    campaigns[3].minimum_custom_tech = 2; campaigns[3].maximum_custom_tech = 9;
    campaigns[3].maximum_tech = 8; fs[0].displayed_tech_adjustment = 7;
    ui::CampaignSetupModel mod(campaigns, fs, {false, true}); mod.select_row(0); mod.select_faction(0);
    expect(mod.open_options() && mod.minimum_tech() == 2 && mod.maximum_tech() == 9,
        "mod campaign bounds are not pinned to the stock five levels");
    mod.select_maximum_tech(9); mod.select_starting_tech(8); mod.close_options(true);
    expect(mod.start_request()->economy->starting_tech == 8, "full mod display offset cancels exactly once at launch");
}

// WGP-68/70: the credits slider of the advanced options.
void credits_options() {
    auto campaigns = stock_like();
    for (auto& row : campaigns) { row.starting_credits = 12000; row.starting_tech = 1; row.maximum_tech = 4; }
    ui::CampaignSetupModel model(campaigns, factions(), {false, true});
    expect(!model.select_credits(3000.0), "credits need the open options page");
    model.select_row(0); model.select_faction(0); model.open_options();
    expect(model.minimum_credits() == 0 && model.maximum_credits() == 10000, "WGP-74: the default limits are 0 and 10000");
    expect(model.tech_options().credits == 12000 && model.shown_credits() == 10000,
        "WGP-70: an authored value above the limit stays the working value while the thumb stands at the limit");
    model.close_options(true);
    expect(!model.start_request()->economy, "an untouched credits slider leaves the authored start alone");

    model.open_options();
    // Any part of a step counts as the whole step, the ends stay the limits.
    for (const auto& [edit, taken] : std::vector<std::pair<double, std::int64_t>>{
             {0.0, 0}, {0.4, 0}, {0.5, 1000}, {1000.0, 1000}, {1001.0, 2000}, {4999.6, 5000}, {10000.0, 10000}, {99999.0, 10000}, {-5.0, 0}}) {
        expect(model.select_credits(edit) && model.tech_options().credits == taken,
            "WGP-68: " + std::to_string(edit) + " is taken as " + std::to_string(taken));
    }
    model.select_credits(4600.0); model.close_options(true);
    expect(model.start_request()->custom_options && model.start_request()->economy->credits == 5000
        && model.start_request()->economy->starting_tech == 1 && model.start_request()->economy->maximum_tech == 4,
        "accepted credits reach the start request, with the authored tech levels");
    model.open_options(); model.select_credits(9000.0); model.close_options(false);
    expect(model.start_request()->economy->credits == 5000, "Cancel discards a credits edit");
    model.open_options(); model.default_options();
    expect(model.tech_options().credits == 12000 && !model.tech_options().custom, "WGP-70: Defaults reloads the authored credits");
    model.close_options(true);
    expect(!model.start_request()->economy, "accepted Defaults starts with the authored credits");
    model.open_options(); model.select_credits(2000.0); model.close_options(true); model.select_faction(1);
    expect(!model.start_request()->economy, "WGP-67: a side change clears the chosen credits");

    // A campaign with its own limits: the steps count from its lower limit.
    for (auto& row : campaigns) { row.minimum_custom_credits = 500; row.maximum_custom_credits = 3500; }
    ui::CampaignSetupModel bounded(campaigns, factions(), {false, true});
    bounded.select_row(0); bounded.select_faction(0); bounded.open_options();
    expect(bounded.select_credits(501.0) && bounded.tech_options().credits == 1500, "WGP-68: steps start at the lower limit");
    expect(bounded.select_credits(0.0) && bounded.tech_options().credits == 500, "WGP-68: nothing below the lower limit");
    expect(bounded.credits_button_step() == 1000.0, "the arrow step is one credit step");
}

// WGP-70/71: the auto-resolve drop-down.
void auto_resolve_option() {
    ui::CampaignSetupModel model(stock_like(), factions(), {false, true});
    expect(!model.select_always_auto_resolve(true), "auto-resolve needs the open options page");
    model.select_row(0); model.select_faction(0); model.open_options();
    expect(!model.tech_options().always_auto_resolve, "WGP-70: Ask is the default");
    model.select_always_auto_resolve(true); model.close_options(true);
    expect(model.start_request()->custom_options && model.start_request()->economy->always_auto_resolve,
        "WGP-71: an accepted Always reaches the start request as a custom option");
    model.open_options(); model.select_always_auto_resolve(false); model.close_options(false);
    expect(model.start_request()->economy->always_auto_resolve, "Cancel discards the edit");
    model.open_options(); model.default_options();
    expect(!model.tech_options().always_auto_resolve, "WGP-70: Defaults sets Ask");
    model.close_options(true);
    expect(!model.start_request()->economy, "accepted Defaults leaves custom options off");
}

// FES-15: the tutorial picker lists the tutorial sets, listed or not, sorted by title, opens on the first and plays one as
// the side its entry names.
void tutorial_picker() {
    std::vector<ui::CampaignFacts> data = stock_like();
    data.push_back(entry("Menu_Rebel", "Set_Menu", "Wardens", "Selection Menu", 1));
    data.back().tutorial = true;
    data.push_back(entry("Basics_Raiders", "Set_Basics", "Raiders", "basics", 0));
    data.back().tutorial = true;
    data.back().description = "Basics description";
    // Stock's EaW tutorials are flagged Is_Listed false and still listed by the original's picker.
    data.push_back(entry("Hidden_Raiders", "Set_Hidden", "Raiders", "Hidden", 0));
    data.back().tutorial = true;
    data.back().listed = false;
    // A lower Sort_Order does not move a tutorial row: the picker sorts by title alone.
    data.push_back(entry("Zeta_Raiders", "Set_Zeta", "Raiders", "Zeta Course", -5));
    data.back().tutorial = true;
    data.push_back(entry("Mp_Raiders", "Set_Mp", "Raiders", "Multiplayer Lesson", 0));
    data.back().tutorial = true;
    data.back().multiplayer = true;
    // A stock-shaped tutorial set: listed and flagged tutorial, played as the faction its entry names.
    data.push_back(entry("Tutorial_Syndicate", "Set_Tutorial", "Syndicate", "Syndicate Tutorial", 2000));
    data.back().tutorial = true;
    ui::CampaignSetupModel picker(data, factions(), {}, ui::CampaignListKind::tutorial);
    expect(picker.rows().size() == 5, "FES-15: every tutorial set, listed or not, none of the custom or multiplayer ones");
    expect(picker.rows()[0].title == "basics" && picker.rows()[1].title == "Hidden"
               && picker.rows()[2].title == "Selection Menu" && picker.rows()[3].title == "Syndicate Tutorial"
               && picker.rows()[4].title == "Zeta Course",
           "FES-15: the picker sorts by title alone, case-insensitive");
    expect(picker.selected_row() == std::optional<std::size_t>(0) && picker.description() == "Basics description"
               && picker.can_start(),
           "FES-15: the picker opens on its first row, its description shown and Start on");
    picker.select_row(3);
    {
        const auto stock = picker.start_request();
        expect(stock && stock->campaign == "Tutorial_Syndicate" && stock->faction == "Syndicate"
                   && !picker.options_visible(),
               "FES-15: a stock-shaped set starts as its entry's side and shows no options button");
    }
    picker.reset();
    expect(picker.selected_row() == std::optional<std::size_t>(0), "FES-15: reopening the picker selects the first row again");
    picker.select_row(std::nullopt);
    expect(!picker.can_start() && !picker.start_disabled_reason().empty(), "FES-15: Start is off with no row");
    picker.select_row(2);
    expect(picker.can_start() && picker.start_disabled_reason().empty(), "FES-15: a row is enough to start");
    const auto request = picker.start_request();
    expect(request && request->campaign == "Menu_Rebel" && request->faction == "Wardens"
               && request->difficulty == "normal" && !request->custom_options,
           "FES-15: the set is played as its entry's own side at normal difficulty");
    expect(!picker.options_available() && !picker.options_disabled_reason().empty() && !picker.options_visible(),
           "FES-15: a tutorial has no custom options");
    // The main-menu gadget: off with no tutorial set, on with one.
    ui::CampaignSetupModel none_listed(stock_like(), factions(), {}, ui::CampaignListKind::tutorial);
    expect(none_listed.rows().empty() && !none_listed.selected_row()
               && !ui::tutorial_entry_disabled_reason(none_listed.rows().size(), {}).empty(),
           "FES-15: no tutorial set turns the gadget off with its reason");
    expect(ui::tutorial_entry_disabled_reason(picker.rows().size(), {}).empty(),
           "FES-15: a tutorial set turns the gadget on");
    // The custom list still leaves tutorial sets out.
    ui::CampaignSetupModel custom(data, factions());
    expect(custom.rows().size() == 3, "WGP-65: the custom list is unchanged by the tutorial sets");
    expect(!ui::tutorial_entry_disabled_reason(0, {}).empty() && ui::tutorial_entry_disabled_reason(2, {}).empty()
               && !ui::tutorial_entry_disabled_reason(2, "bad data").empty(),
           "FES-15: the main menu gadget is off with no tutorial set or unreadable data");
}
} // namespace

// WGP-73 with WGUI-177: the preview window keeps its authored size for planets inside it and grows, per axis with a
// 5 % margin, to hold planets outside it, so none of them is squashed onto an edge.
void preview_fits_the_galaxy() {
    namespace ui = eawr::presentation::ui;
    using Points = std::vector<std::pair<float, float>>;
    const auto fit = [](const Points& points) {
        return ui::fit_galaxy_extents(ui::campaign_preview_extents, points,
            [](const std::pair<float, float>& point) { return point; });
    };
    const auto inside = fit({{100.0F, -200.0F}, {-220.0F, 260.0F}});
    expect(inside.x == 220.0F && inside.y == 260.0F, "planets inside the window leave it as authored");
    const auto wide = fit({{-570.0F, 10.0F}, {100.0F, 0.0F}});
    expect(wide.x == 570.0F / 0.95F && wide.y == 260.0F, "one axis grows with the margin, the other is kept");
    const auto unit = ui::galaxy_window_point(wide, {-570.0F, 10.0F});
    expect(unit.first > 0.02F && unit.first < 0.03F, "the farthest planet keeps a margin from the edge");
    const auto top = ui::galaxy_window_point(ui::campaign_preview_extents, {0.0F, 260.0F});
    expect(top.first == 0.5F && top.second == 0.0F, "the galaxy's Y runs up the picture");
}

// #11012: the campaign walk clicks the asked row at any list height. Rows are 20 high in a list of 40; a click at list height y with
// the list scrolled by s picks row (y + s) / 20.
void walk_clicks_the_asked_row() {
    using namespace eawr::presentation::godot_backend;
    constexpr float row_height = 20.0F;
    constexpr int rows = 40;
    constexpr float content_height = 800.0F;
    for (const float list_height : {110.0F, 187.0F, 333.0F, 900.0F}) {
        const float last_scroll = std::max(0.0F, content_height - list_height);
        for (int row = 0; row < rows; ++row) {
            const float top = static_cast<float>(row) * row_height;
            const float scroll = std::min(list_row_scroll(top, row_height, list_height), last_scroll); // as the scroll bar limits it
            const float y = list_row_click_y(top, row_height, scroll);
            expect(scroll >= 0.0F, "#11012: the list never scrolls above its first row");
            expect(y > 0.0F && y < list_height, "#11012: the click lands inside the list");
            expect(static_cast<int>((y + scroll) / row_height) == row, "#11012: the click lands on the asked row");
        }
    }
}

int main() {
    walk_clicks_the_asked_row();
    listing();
    factions_and_start();
    last_campaign();
    side_list_is_the_table();
    options_visibility();
    campaign_side_filter();
    difficulty_and_options();
    technology_options();
    credits_options();
    auto_resolve_option();
    tutorial_picker();
    preview_fits_the_galaxy();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " campaign setup contract(s) failed\n";
        return 1;
    }
    std::cout << "campaign setup contracts passed\n";
    return 0;
}
