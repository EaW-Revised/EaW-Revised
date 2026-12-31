#include "galactic/battle_dialog_model.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <limits>
#include <set>
#include <string_view>
#include <utility>
using namespace eawr;
int main() {
    using namespace viewer::galactic;
    {
        using presentation::ui::PixelRect;
        const PixelRect left{10, 10, 20, 10}, right{50, 10, 20, 10};
        // #10375, #10801: "Stay out" and the prompt's Retreat hang under the shell's lowest drawn part, centred between the two join buttons.
        const auto under = stay_out_button_rect(left, right, left, 40, 0);
        assert(under.x == 30 && under.y == 42.5 && under.width == 20 && under.height == 10);
        const auto authored = stay_out_button_rect(left, PixelRect{50, 10, 12, 8}, left, 40, 5);
        // Centre between the join buttons' centres: (20 + 56) / 2 = 38, less half the 20-wide button: 28; 5 below the layout bottom.
        assert(authored.x == 28 && authored.y == 45 && authored.width == 20);
        // #10375: the baked button art: the backdrop cut to the button grown by its side inset (5), moved, UVs interpolated.
        using eawr::data::ui::ShellTriangle;
        const std::vector<ShellTriangle> backdrop{{{{{{0, 0}, {0, 0}}, {{100, 0}, {1, 0}}, {{100, 100}, {1, 1}}}}, "art"},
            {{{{{0, 0}, {0, 0}}, {{100, 100}, {1, 1}}, {{0, 100}, {0, 1}}}}, "art"}};
        const auto art = button_frame_art(backdrop, {0, 0, 100, 100}, {5, 40, 30, 10}, 20, -10);
        assert(!art.empty());
        float low_x = 1000, high_x = -1000, low_y = 1000, high_y = -1000;
        for (const auto& triangle : art) for (const auto& vertex : triangle.vertices) {
            low_x = std::min(low_x, vertex.position.x); high_x = std::max(high_x, vertex.position.x);
            low_y = std::min(low_y, vertex.position.y); high_y = std::max(high_y, vertex.position.y);
            assert(std::abs(vertex.uv.x - (vertex.position.x - 20) / 100) < 1e-5F);
            assert(std::abs(vertex.uv.y - (vertex.position.y + 10) / 100) < 1e-5F);
        }
        assert(low_x == 20 && high_x == 60 && low_y == 25 && high_y == 45);
        assert(button_frame_art(backdrop, {5, 0, 90, 100}, {5, 40, 30, 10}, 0, 0).empty()); // no inset
    }
    // Legacy #9305, WGUI-187: the list, faction icon and graph colour is the resolver result; the name keeps the authored one.
    {
        const std::array<float, 3> authored{0.4F, 0.5F, 0.6F}, resolved{0.0F, 1.0F, 0.0F};
        BattleDialogSide side;
        side.colour = {1, 1, 1};
        assert(side.resolved_colour() == side.colour); // no resolver colour yet: the authored colour (fixtures)
        set_battle_side_colours(side, authored, resolved);
        assert(side.resolved_colour() == resolved && side.colour == authored);
        set_battle_side_colours(side, authored, std::nullopt);
        assert(side.resolved_colour() == authored && side.colour == authored);
    }
    BattleDialogView view; view.involved = view.choice_ready = view.auto_allowed = true;
    view.planet = "Example";
    const auto pending_text = [](std::string_view key) {
        return key == "TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING" ? std::string(": authored space suffix")
            : key == "TEXT_TACTICAL_LAND_BATTLE_IS_PENDING" ? std::string(" - authored land suffix")
            : std::string(key);
    };
    assert(pending_battle_title(view, pending_text) == "Example: authored space suffix");
    view.pending_land = true;
    assert(pending_battle_title(view, pending_text) == "Example - authored land suffix");
    view.pending_multiplayer = true; view.pending_countdown = 7;
    assert(pending_battle_title(view, pending_text) == "Example: TEXT_MP_TACTICAL_LAND_BATTLE_IS_PENDING 7");
    view.waiting_for_opponent = true; view.pending_countdown = 0;
    assert(pending_battle_title(view, pending_text) == "Example: TEXT_WAITING_FOR_OPPONENT 0");
    view.pending_multiplayer = view.waiting_for_opponent = view.pending_land = false;
    // D11 (legacy #8082): the join dialog of a seat whose faction is not in the battle.
    {
        BattleDialogView join; join.join = join.join_allowed = join.join_sides_allowed = true; join.involved = false; join.planet = "Example";
        join.phase = BattleDialogPhase::choice; join.join_sides = {BattleDialogSide{}, BattleDialogSide{}};
        join.join_sides[0].name = "Alpha"; join.join_sides[1].name = "Beta";
        const auto join_text = [](std::string_view key) { return std::string(key); };
        assert(pending_battle_title(join, join_text) == "Example: TEXT_EAWR_BATTLE_JOIN_PENDING");
        join.pending_countdown = 12;
        assert(pending_battle_title(join, join_text) == "Example: TEXT_EAWR_BATTLE_JOIN_PENDING 12");
        assert(battle_join_caption(join, 0, join_text) == "TEXT_EAWR_BATTLE_JOIN Alpha");
        assert(battle_join_caption(join, 1, join_text) == "TEXT_EAWR_BATTLE_JOIN Beta");
        // #9635, #10375: the button that stays out reads "Stay out" in every state.
        assert(battle_stay_out_caption(join_text) == "TEXT_EAWR_STAY_OUT");
        assert(battle_stay_out_tooltip(join_text) == "TEXT_EAWR_STAY_OUT_TIP");
        // #10375: "Stay out" or an agreed watch closes the prompt for this battle.
        {
            BattleDialogView shown = join; shown.conflict = 7;
            assert(!battle_join_prompt_dismissed(shown, 0) && !battle_join_prompt_dismissed(shown, 6) && battle_join_prompt_dismissed(shown, 7));
            shown.join_spectating = true;
            assert(battle_join_prompt_dismissed(shown, 0));
            shown.join = false;
            assert(!battle_join_prompt_dismissed(shown, 7));
        }
        assert(battle_join_enabled(join, false) && !battle_join_enabled(join, true));
        join.join_allowed = false; assert(!battle_join_enabled(join, false));
        join.join_allowed = true; join.join_sides_allowed = false; assert(!battle_join_enabled(join, false, BattleChoice::join_first) && battle_join_enabled(join, false)); join.join_sides_allowed = true;
        join.join_allowed = true; join.phase = BattleDialogPhase::progress; assert(!battle_join_enabled(join, false));
        join.phase = BattleDialogPhase::choice; join.join = false; assert(!battle_join_enabled(join, false));
        // #9966: after the timeout only the third button works; the two join buttons are disabled
        join.join = true; join.join_closed = true;
        {
            BattleDialogView open = join; open.join_closed = false;
            assert(battle_join_latch_clears(open, join));  // the prompt just timed out: a raced, refused click must not keep the dialog latched
            assert(!battle_join_latch_clears(join, join) && !battle_join_latch_clears(open, open));
            BattleDialogView waiting = join; waiting.join_waiting = true;
            assert(!battle_join_latch_clears(open, waiting));
        }
        assert(!battle_join_enabled(join, false, BattleChoice::join_first) && !battle_join_enabled(join, false, BattleChoice::join_second));
        assert(battle_join_enabled(join, false) && battle_join_enabled(join, false, BattleChoice::stay_out));
        // #9966 PR 2: after the start / the deadline the session refuses a fighting join (join_sides_allowed off) but still takes the
        // stay out / spectate switch (join_allowed on): the two side buttons are disabled, the third works, and a press on a side button is dead.
        {
            BattleDialogView started = join; started.join_closed = false; started.join_sides_allowed = false;
            assert(!battle_join_enabled(started, false, BattleChoice::join_first) && !battle_join_enabled(started, false, BattleChoice::join_second));
            assert(battle_join_enabled(started, false) && battle_join_enabled(started, false, BattleChoice::stay_out));
            assert(!battle_join_enabled(started, true, BattleChoice::stay_out));
            // #10803: only staying out is left, so the prompt closes; not while a side is open and not for a waiting seat.
            assert(battle_join_prompt_dismissed(started, 0));
            BattleDialogView sides = started; sides.join_sides_allowed = true;
            assert(!battle_join_prompt_dismissed(sides, 0));
            BattleDialogView waiting = started; waiting.join_waiting = true;
            assert(!battle_join_prompt_dismissed(waiting, 0));
            started.join_allowed = false; assert(!battle_join_enabled(started, false));
        }
        assert(battle_prompt_notice_key(join) == "TEXT_EAWR_BATTLE_JOIN_TIME_UP");
        join.join_closed = false; assert(battle_prompt_notice_key(join).empty());
        // a joiner has no auto-resolve: the fighting side's own button stays gated on involvement
        join.join = true; join.choice_ready = join.auto_allowed = true; assert(!battle_auto_enabled(join, false));
        // #8821: a seat with nothing to choose waits; it can never join and its title says so, with the same countdown
        join.join_waiting = true; join.join_allowed = join.join_sides_allowed = false; join.choice_ready = join.auto_allowed = false;
        assert(pending_battle_title(join, join_text) == "Example: TEXT_EAWR_BATTLE_JOIN_WAITING 12");
        assert(!battle_join_enabled(join, false));
    }
    // An empty or TBD authored number (Thrawn's Revenge: <AI_Combat_Power></AI_Combat_Power>) keeps the default
    // and never refuses; other text reads as the retail float parse (AU-80, AU-82).
    {
        double power = 0, cost = 3;
        read_result_number("", power); read_result_number(" \t\r\n ", cost); read_result_number("TBD", power);
        assert(power == 0 && cost == 3);
        read_result_number("12.5", power); read_result_number("-2f", cost);
        assert(power == 12.5 && cost == -2);
        read_result_number("abc", power);
        assert(power == 0);
    }

    assert(!campaign_bounty_visible(std::nullopt));
    assert(!campaign_bounty_visible(CampaignBounty{false,false,"zero"}));
    assert(campaign_bounty_visible(CampaignBounty{false,true,"zero"}));
    assert(campaign_bounty_visible(CampaignBounty{true,false,"positive"}));

    // #8802: a prompt button that does nothing says why. The four states of the prompt: normal, disabled, refused, timeout.
    {
        BattleDialogView prompt; prompt.phase = BattleDialogPhase::choice; prompt.involved = prompt.choice_ready = true;
        prompt.fight_allowed = prompt.auto_allowed = prompt.tactical_available = true;
        // Normal (voter): both buttons work and the prompt stays silent.
        assert(battle_prompt_notice_key(prompt).empty());
        assert(battle_press_refusal(prompt, BattleChoice::fight, false) == BattleClickRefusal::none);
        assert(battle_press_refusal(prompt, BattleChoice::auto_resolve, false) == BattleClickRefusal::none);
        // A press after a choice was sent meets the dialog's own latch, and the latch is not a standing sentence.
        assert(battle_press_refusal(prompt, BattleChoice::fight, true) == BattleClickRefusal::already_sent);
        assert(battle_prompt_notice_key(prompt).empty());
        // Disabled (forced tactical): Auto-Resolve says why, Begin keeps working.
        prompt.auto_refusal = BattleClickRefusal::forced_tactical; prompt.auto_allowed = false;
        assert(battle_prompt_notice_key(prompt) == "TEXT_EAWR_BATTLE_FORCED_TACTICAL");
        assert(battle_press_refusal(prompt, BattleChoice::auto_resolve, false) == BattleClickRefusal::forced_tactical);
        assert(battle_press_refusal(prompt, BattleChoice::fight, false) == BattleClickRefusal::none);
        // Refused (a co-op teammate after the side's first choice): both buttons carry the vote sentence.
        prompt.fight_refusal = prompt.auto_refusal = BattleClickRefusal::side_voted_begin;
        assert(battle_prompt_notice_key(prompt) == "TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN");
        prompt.fight_refusal = prompt.auto_refusal = BattleClickRefusal::side_voted_auto;
        assert(battle_prompt_notice_key(prompt) == "TEXT_EAWR_BATTLE_SIDE_CHOSE_AUTO");
        assert(battle_press_refusal(prompt, BattleChoice::fight, true) == BattleClickRefusal::side_voted_auto);
        // Timeout: the deadline sentence.
        prompt.fight_refusal = prompt.auto_refusal = BattleClickRefusal::timeout_passed;
        assert(battle_prompt_notice_key(prompt) == "TEXT_EAWR_BATTLE_TIME_UP");
        // Read-only: a bystander's panel.
        prompt.fight_refusal = prompt.auto_refusal = BattleClickRefusal::read_only; prompt.involved = false;
        assert(battle_prompt_notice_key(prompt) == "TEXT_EAWR_BATTLE_NOT_IN_FIGHT");
        // Not ready and unavailable are transient: no standing sentence, the sentence follows a press.
        prompt.fight_refusal = prompt.auto_refusal = BattleClickRefusal::not_ready;
        assert(battle_prompt_notice_key(prompt).empty());
        assert(battle_refusal_text_key(BattleClickRefusal::not_ready) == "TEXT_EAWR_BATTLE_NOT_READY");
        // The sentence belongs to the choice prompt only, and every reason has a distinct trace name and a text key.
        prompt.fight_refusal = BattleClickRefusal::side_voted_begin; prompt.phase = BattleDialogPhase::progress;
        assert(battle_prompt_notice_key(prompt).empty());
        assert(battle_press_refusal(prompt, BattleChoice::fight, false) == BattleClickRefusal::none);
        std::set<std::string_view> names, keys;
        for (auto reason : {BattleClickRefusal::none, BattleClickRefusal::read_only, BattleClickRefusal::not_ready,
                BattleClickRefusal::side_voted_begin, BattleClickRefusal::side_voted_auto, BattleClickRefusal::timeout_passed,
                BattleClickRefusal::forced_tactical, BattleClickRefusal::already_sent, BattleClickRefusal::unavailable}) {
            assert(names.insert(battle_refusal_name(reason)).second);
            if (reason != BattleClickRefusal::none) assert(keys.insert(battle_refusal_text_key(reason)).second);
        }
        assert(battle_refusal_text_key(BattleClickRefusal::none).empty() && names.size() == 9 && keys.size() == 8);
    }
    view.phase = BattleDialogPhase::choice;
    bool submitted{};
    unsigned calls{};
    const std::function<bool(std::uint64_t, BattleChoice)> refuse = [&](auto id, auto choice) {
        ++calls; assert(id == 7 && choice == BattleChoice::auto_resolve); return false;
    };
    assert(battle_auto_enabled(view, submitted));
    assert(!dispatch_battle_choice(submitted, 7, BattleChoice::auto_resolve, refuse));
    assert(!submitted && battle_auto_enabled(view, submitted));
    assert(!dispatch_battle_choice(submitted, 7, BattleChoice::auto_resolve, refuse) && calls == 2);
    assert(dispatch_battle_choice(submitted, 7, BattleChoice::auto_resolve, [](auto, auto) { return true; }));
    assert(!battle_auto_enabled(view, submitted));
    assert(!dispatch_battle_choice(submitted, 7, BattleChoice::auto_resolve, refuse) && calls == 2);
    submitted = false; view.auto_allowed = false;
    assert(!battle_auto_enabled(view, submitted));
    {
        using R = eawr::campaign::PendingRetreatRefusal;
        BattleDialogView view; view.phase = BattleDialogPhase::choice; view.involved = true;
        view.pending_retreat = {true, R::none, 0};
        // DEV-43: a solo prompt needs the local tweak; a multiplayer prompt ignores it and follows the room's rule, which defaults to
        // today's behaviour (the button shown) until the room-rule change fills it from the session.
        assert(view.pending_retreat_room_rule && !view.solo_pending_retreat);
        assert(!pending_retreat_switched_on(view) && !pending_retreat_visible(view) && !pending_retreat_enabled(view, false));
        view.solo_pending_retreat = true; // solo: the local tweak
        assert(pending_retreat_switched_on(view) && pending_retreat_visible(view) && pending_retreat_enabled(view, false));
        view.pending_multiplayer = true; // multiplayer is unchanged by the solo tweak: the button shows whatever the tweak says
        for (const bool tweak : {true, false}) {
            view.solo_pending_retreat = tweak;
            assert(pending_retreat_switched_on(view) && pending_retreat_visible(view) && pending_retreat_enabled(view, false));
        }
        view.pending_retreat_room_rule = false; // a room rule that is off hides it, whatever the tweak says
        for (const bool tweak : {true, false}) {
            view.solo_pending_retreat = tweak;
            assert(!pending_retreat_switched_on(view) && !pending_retreat_visible(view) && !pending_retreat_enabled(view, false));
        }
        view.pending_retreat_room_rule = true; view.solo_pending_retreat = false;
        assert(pending_retreat_enabled(view, false));
        view.pending_multiplayer = false; view.solo_pending_retreat = true; view.pending_retreat_room_rule = false;
        assert(pending_retreat_enabled(view, false));
        view.pending_retreat_room_rule = true; // and the room rule never shows a solo prompt's button
        view.solo_pending_retreat = false;
        assert(!pending_retreat_visible(view));
        view.solo_pending_retreat = true; view.pending_retreat_room_rule = false;
        assert(pending_retreat_enabled(view, false));
        assert(!pending_retreat_enabled(view, true));
        view.pending_retreat = {false, R::enemy_interdict, 9}; view.pending_retreat_source = "Interdictor";
        const auto text = [](std::string_view key) { return std::string(key); };
        assert(!pending_retreat_enabled(view, false));
        assert(pending_retreat_tooltip(view, text) == "TEXT_EAWR_PENDING_RETREAT_INTERDICT Interdictor");
        const std::pair<R, std::string_view> expected_keys[] = {
            {R::none, "TEXT_EAWR_PENDING_RETREAT_TIP"}, {R::unavailable, "TEXT_EAWR_PENDING_RETREAT_UNAVAILABLE"},
            {R::not_pending, "TEXT_EAWR_PENDING_RETREAT_NOT_PENDING"}, {R::not_a_side, "TEXT_EAWR_PENDING_RETREAT_NOT_SIDE"},
            {R::already_chose, "TEXT_EAWR_PENDING_RETREAT_CHOSEN"}, {R::faction, "TEXT_EAWR_PENDING_RETREAT_FACTION"},
            {R::tutorial, "TEXT_EAWR_PENDING_RETREAT_TUTORIAL"}, {R::enemy_interdict, "TEXT_EAWR_PENDING_RETREAT_INTERDICT"},
            {R::own_prevention, "TEXT_EAWR_PENDING_RETREAT_PREVENTION"}, {R::superweapon, "TEXT_EAWR_PENDING_RETREAT_SUPERWEAPON"},
            {R::nothing_to_retreat, "TEXT_EAWR_PENDING_RETREAT_EMPTY"},
            {R::room_off, "TEXT_EAWR_PENDING_RETREAT_ROOM_OFF"}};
        for (const auto& [reason, key] : expected_keys) assert(pending_retreat_text_key(reason) == key);
        view.pending_retreat.offered = true; view.join = true;
        assert(!pending_retreat_enabled(view, false));
    }
    {
        // #14112: the land prompt. "Call off the attack" takes the Retreat button's place for the invader, whatever the solo option or
        // the room rule of space battles says; the defender has Auto-Resolve alone.
        using R = eawr::campaign::PendingRetreatRefusal;
        const auto text = [](std::string_view key) { return std::string(key); };
        BattleDialogView land; land.phase = BattleDialogPhase::choice; land.involved = land.pending_land = land.land_prompt = true;
        land.conflict = 9; land.planet = "Moon"; land.auto_allowed = true; land.local_invader = true; land.pending_retreat = {true, R::none, 0};
        for (const bool multiplayer : {false, true}) for (const bool allowed : {false, true}) {
            land.pending_multiplayer = multiplayer; land.solo_pending_retreat = land.pending_retreat_room_rule = allowed;
            assert(pending_retreat_visible(land) && pending_retreat_enabled(land, false) && !pending_retreat_enabled(land, true));
            assert(battle_auto_enabled(land, false));
            auto defender = land; defender.local_invader = false; defender.pending_retreat = {false, R::unavailable, 0};
            assert(!pending_retreat_visible(defender) && !pending_retreat_enabled(defender, false) && battle_auto_enabled(defender, false));
        }
        assert(pending_retreat_caption_key(true) == "TEXT_EAWR_CALL_OFF_ATTACK");
        assert(pending_retreat_caption_key(false) == "TEXT_EAWR_PENDING_RETREAT");
        assert(pending_retreat_tooltip(land, text) == "TEXT_EAWR_CALL_OFF_ATTACK_TIP");
        land.pending_multiplayer = false;
        assert(pending_battle_title(land, text) == "MoonTEXT_TACTICAL_LAND_BATTLE_IS_PENDING");
        // A side that voted waits as in space; its sentence does not speak of a Begin nobody has.
        auto waiting = land; waiting.pending_multiplayer = waiting.waiting_for_opponent = true; waiting.auto_allowed = false;
        waiting.fight_refusal = waiting.auto_refusal = BattleClickRefusal::side_voted_auto; waiting.pending_retreat = {false, R::already_chose, 0};
        waiting.pending_countdown = 12;
        assert(pending_battle_title(waiting, text) == "Moon: TEXT_WAITING_FOR_OPPONENT 12");
        assert(battle_prompt_notice_key(waiting) == "TEXT_EAWR_BATTLE_LAND_SIDE_CHOSE_AUTO");
        assert(!battle_auto_enabled(waiting, false) && pending_retreat_visible(waiting) && !pending_retreat_enabled(waiting, false));
        assert(pending_retreat_tooltip(waiting, text) == "TEXT_EAWR_PENDING_RETREAT_CHOSEN");
        // Why no fight can start is never the player's business at a land prompt; a space prompt says it, after its own refusal.
        auto silent = land; show_tactical_refusal(silent, "no provider"); assert(silent.refusal.empty());
        auto space = land; space.land_prompt = space.pending_land = false;
        auto told = space; show_tactical_refusal(told, "no provider"); assert(told.refusal == "no provider");
        show_tactical_refusal(told, "another"); assert(told.refusal == "no provider");
        told = space; told.phase = BattleDialogPhase::progress; show_tactical_refusal(told, "no provider"); assert(told.refusal.empty());
        // The answered conflict keeps its prompt until its result; another conflict or phase never takes it over.
        auto answered = land; answered.land_prompt = false; answered.fight_allowed = true; answered.pending_retreat = {false, R::not_pending, 0};
        answered.refusal = answered.tactical_refusal = "no provider";
        auto next = answered; keep_land_prompt(next, land);
        assert(next.land_prompt && !next.fight_allowed && next.refusal.empty() && !pending_retreat_enabled(next, false));
        next = answered; next.conflict = 10; keep_land_prompt(next, land); assert(!next.land_prompt);
        next = answered; next.phase = BattleDialogPhase::progress; keep_land_prompt(next, land); assert(!next.land_prompt);
        next = answered; keep_land_prompt(next, BattleDialogView{}); assert(!next.land_prompt && next.refusal == "no provider");
    }

    assert(auto_resolve_progress(0, 10) == 1);
    assert(auto_resolve_progress(10 * .6666, 10) == 0);
    assert(auto_resolve_progress(-1, 10) == 1);
    assert(auto_resolve_progress(0, 0) == 0);
    assert(auto_resolve_progress(std::numeric_limits<double>::quiet_NaN(), 10) == 0);
    const std::vector<CampaignRecordEntry> records{
        {"ship", 1}, {"ship", 1}, {"hero", 2}, {"ship", 3}, {"unscored", 2}, {"ship", 0}};
    const auto results = campaign_record_results(records, 1, [](auto owner) { return owner == 2; },
        [](std::string_view type) {
            return CampaignResultType{std::string(type), type != "unscored", type == "hero",
                10};
        });
    assert((results.totals == std::array<std::uint64_t, 2>{2, 1}));
    assert(results.losses[0].size() == 1 && results.losses[0][0].count == 2);
    assert(results.heroes[1].size() == 1 && results.heroes[1][0].type == "hero");
    assert(results.elapsed_milliseconds == 0);
    // WGP-115..118: provider order chooses the representative, while resolved
    // names order groups. Named heroes and supplied scoring types stay separate.
    const auto metadata = [](std::string_view type) {
        CampaignResultType info{std::string(type), type != "zero-craft", type == "named", 10};
        if (type == "B" || type == "A" || type == "named" || type == "generic") {
            info.name = "Shared"; info.lexical_name = u"Shared";
        } else if (type == "supplementary") { info.name = "supplementary"; info.lexical_name = u"\U00010000"; }
        else if (type == "bmp") { info.name = "bmp"; info.lexical_name = u"\uE000"; }
        return info;
    };
    std::vector<CampaignRecordEntry> grouped_record{{"B", 1}, {"A", 1}, {"named", 1},
        {"generic", 1}, {"squadron", 1}, {"squadron", 1}, {"zero-craft", 1}, {"positive-craft", 1},
        {"Shared10", 1}, {"Shared2", 1}, {"shared", 1}, {"bmp", 1}, {"supplementary", 1}, {"A", 2}};
    auto grouped = campaign_record_results(grouped_record, 1, [](auto owner) { return owner == 2; }, metadata);
    assert(grouped.losses[0][0].type == "B" && grouped.losses[0][0].count == 3);
    assert(grouped.losses[0][1].name == "Shared10" && grouped.losses[0][2].name == "Shared2");
    assert(grouped.losses[0][grouped.losses[0].size() - 2].type == "supplementary");
    assert(grouped.losses[0].back().type == "bmp"); // UTF-16 units, not UTF-8/code-point order.
    assert(grouped.heroes[0].size() == 1 && grouped.heroes[0][0].count == 1);
    assert(grouped.losses[1].size() == 1 && grouped.losses[1][0].count == 1);
    assert(grouped.totals[0] == 12 && grouped.score_cost[0] == 120);
    const auto squadron = std::find_if(grouped.losses[0].begin(), grouped.losses[0].end(),
        [](const auto& row) { return row.type == "squadron"; });
    assert(squadron != grouped.losses[0].end() && squadron->count == 2);
    std::swap(grouped_record[0], grouped_record[1]);
    grouped = campaign_record_results(grouped_record, 1, [](auto owner) { return owner == 2; }, metadata);
    assert(grouped.losses[0][0].type == "A" && grouped.losses[0][0].count == 3);
    assert(campaign_loss_count(1).empty() && campaign_loss_count(2) == "x2");
    assert(campaign_name_units("\xF0\x90\x80\x80") == u"\U00010000");
    std::vector<CampaignRecordEntry> overflow;
    for (unsigned index = 0; index < 13; ++index) overflow.push_back({"ordinary" + std::to_string(index), 1});
    for (unsigned index = 0; index < 6; ++index) overflow.push_back({"named" + std::to_string(index), 1});
    const auto all_groups = campaign_record_results(overflow, 1, [](auto) { return false; }, [](std::string_view type) {
        return CampaignResultType{std::string(type), true, type.starts_with("named"), 1};
    });
    assert(all_groups.losses[0].size() == 13 && all_groups.heroes[0].size() == 6);
    assert(all_groups.totals[0] == 19 && all_groups.score_cost[0] == 19);
    auto advisor = auto_resolve_advisor(records, 1, 1, false, "Empire", "Coruscant",
        [](auto type) { return type == "hero"; }, [](auto type) { return std::string(type); });
    assert(advisor[0].key == "TEXT_AR_HERO_LOSS");
    assert(advisor.back().key == "TEXT_AR_SPACE_WIN_REGULAR");
    for (std::uint64_t own = 0; own < 5; ++own) for (std::uint64_t other = 0; other < 5; ++other) {
        std::vector<CampaignRecordEntry> sample;
        for (std::uint64_t n = 0; n < own; ++n) sample.push_back({"ship", 1});
        for (std::uint64_t n = 0; n < other; ++n) sample.push_back({"ship", 2});
        for (const auto winner : {1U, 2U}) {
            const auto lines = auto_resolve_advisor(sample, 1, winner, true, "local", "planet",
                [](auto) { return false; }, [](auto type) { return std::string(type); });
            const auto smaller = winner == 1 ? own : other;
            const auto larger = winner == 1 ? other : own;
            const std::string band = smaller * 3 < larger ? "MAJOR" : smaller < larger ? "REGULAR" : "MINOR";
            assert(lines.back().key == std::string("TEXT_AR_LAND_") + (winner == 1 ? "WIN_" : "LOSS_") + band);
        }
    }
    {
        // WAR-64 / WGUI-120: galactic advisor admission of one auto-resolved battle.
        const std::vector<CampaignRecordEntry> fight{{"hero", 2}, {"ship", 2}, {"ship", 3}};
        const auto faction = [](std::uint32_t player) { return "F" + std::to_string(player); };
        const auto hero = [](auto type) { return type == "hero"; };
        const auto name = [](auto type) { return "N:" + std::string(type); };
        // Involved local loser: its own side counts, its faction names the line.
        auto involved = auto_resolve_notices(fight, 2, 2, 3, 3, false, false, faction, "P", hero, name);
        assert(involved.size() == 2 && involved[0].key == "TEXT_AR_HERO_LOSS");
        assert((involved[0].tokens == std::vector<std::string>{"N:hero", "P"}));
        assert(involved[1].key == "TEXT_AR_SPACE_LOSS_REGULAR");
        assert((involved[1].tokens == std::vector<std::string>{"F2", "P", "2"}));
        // Uninvolved observer without presence: hero losses only, no result line.
        auto hidden = auto_resolve_notices(fight, 1, 2, 3, 3, true, false, faction, "P", hero, name);
        assert(hidden.size() == 1 && hidden[0].key == "TEXT_AR_HERO_LOSS");
        // Uninvolved observer with known presence: the winner's side names the result.
        auto seen = auto_resolve_notices(fight, 1, 2, 3, 3, true, true, faction, "P", hero, name);
        assert(seen.size() == 2 && seen[1].key == "TEXT_AR_LAND_WIN_REGULAR");
        assert((seen[1].tokens == std::vector<std::string>{"F3", "P", "1"}));
        // No local player (all-AI view) is never a participant.
        assert(auto_resolve_notices(fight, 0, 0, 3, 3, false, false, faction, "P", hero, name).size() == 1);
    }
    {
        // Stock Text_ID values are padded (" TEXT_FACTION_EMPIRE "); the text database matches keys exactly.
        const auto text = [](std::string_view key) {
            return key == "TEXT_FACTION_EMPIRE" ? std::string("Galactic Empire") : std::string(key);
        };
        assert(authored_display_text(" TEXT_FACTION_EMPIRE ", "EMPIRE", text) == "Galactic Empire");
        assert(authored_display_text("\r\n\tTEXT_FACTION_EMPIRE\r\n", "EMPIRE", text) == "Galactic Empire");
        assert(authored_display_text(" TEXT_MISSING ", "EMPIRE", text) == "EMPIRE");
        assert(authored_display_text("  ", "EMPIRE", text) == "EMPIRE");
        assert(authored_display_text("TEXT_FACTION_EMPIRE", "EMPIRE", {}) == "EMPIRE");
    }
    {
        // WAR-64: one announcement per battle. Battle 5 is shown on the first look (already announced), then battle 6
        // arrives; a load restores battle 5's saved summary (re-primed: not announced again), then the restored game
        // fights a new battle that reuses id 6 and is announced.
        AdvisedOutcome advised;
        assert(!advise_outcome(advised, 5));
        assert(!advise_outcome(advised, 5));
        assert(advise_outcome(advised, 6));
        assert(!advise_outcome(advised, 6)); // the same battle republished (a new outcome object) is not repeated
        assert(!advise_outcome(advised, std::nullopt));
        advised = {}; // an in-game load
        assert(!advise_outcome(advised, 5));
        assert(advise_outcome(advised, 6));
        // A first look with no battle shown announces the first battle that arrives.
        AdvisedOutcome fresh;
        assert(!advise_outcome(fresh, std::nullopt));
        assert(advise_outcome(fresh, 1));
    }
}
