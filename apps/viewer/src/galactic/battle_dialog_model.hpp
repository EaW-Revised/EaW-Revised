#pragma once
#include "eawr/campaign/auto_resolve_forecast.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/campaign/pending_retreat.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

namespace eawr::viewer::galactic {

// #10375, #10801: the "Stay out" button of a join prompt, or the Retreat of a battle prompt, hangs centred between the two join buttons, under everything the shell
// draws (its frame and centre portraits). Without an authored stacked gap, a quarter of the button height.
[[nodiscard]] inline presentation::ui::PixelRect stay_out_button_rect(const presentation::ui::PixelRect& left,
    const presentation::ui::PixelRect& right, const presentation::ui::PixelRect& source, const double layout_bottom,
    const double authored_gap) {
    const auto gap = authored_gap > 0 ? authored_gap : source.height * 0.25;
    const auto centre = ((left.x + left.width / 2) + (right.x + right.width / 2)) / 2;
    return {centre - source.width / 2, layout_bottom + gap, source.width, source.height};
}
// #10375: some shells bake their button art into the backdrop (the FoC join shell does). "Stay out" then draws the piece of
// that backdrop which frames a join button: the button rect grown by the inset it has from the backdrop's nearer side edge
// (the frame abuts that edge). Returns the backdrop triangles cut to that piece, texture coordinates interpolated, moved by
// (dx, dy). Empty when the backdrop gives no inset.
[[nodiscard]] inline std::vector<data::ui::ShellTriangle> button_frame_art(const std::vector<data::ui::ShellTriangle>& backdrop,
    const data::ui::ReferenceRect& back, const data::ui::ReferenceRect& button, const float dx, const float dy) {
    const float inset = std::min(button.x - back.x, back.right() - button.right());
    std::vector<data::ui::ShellTriangle> result;
    if (!(inset > 0.0F)) return result;
    // Each edge keeps the side where sign * (coordinate - limit) >= 0.
    struct Edge { bool vertical; float limit; float sign; };
    const std::array<Edge, 4> edges{{{false, button.x - inset, 1.0F}, {false, button.right() + inset, -1.0F},
        {true, button.y - inset, 1.0F}, {true, button.top() + inset, -1.0F}}};
    for (const auto& triangle : backdrop) {
        std::vector<data::ui::ShellVertex> polygon(triangle.vertices.begin(), triangle.vertices.end());
        for (const auto& edge : edges) {
            std::vector<data::ui::ShellVertex> kept;
            const auto distance = [&](const data::ui::ShellVertex& v) {
                return edge.sign * ((edge.vertical ? v.position.y : v.position.x) - edge.limit);
            };
            for (std::size_t index = 0; index < polygon.size(); ++index) {
                const auto& a = polygon[index];
                const auto& b = polygon[(index + 1) % polygon.size()];
                const float from = distance(a), to = distance(b);
                if (from >= 0.0F) kept.push_back(a);
                if ((from >= 0.0F) == (to >= 0.0F)) continue;
                const float t = from / (from - to);
                auto cut = a;
                cut.position = {a.position.x + (b.position.x - a.position.x) * t, a.position.y + (b.position.y - a.position.y) * t};
                cut.uv = {a.uv.x + (b.uv.x - a.uv.x) * t, a.uv.y + (b.uv.y - a.uv.y) * t};
                kept.push_back(cut);
            }
            polygon = std::move(kept);
        }
        for (std::size_t index = 2; index < polygon.size(); ++index) {
            auto piece = triangle;
            piece.vertices = {polygon[0], polygon[index - 1], polygon[index]};
            for (auto& vertex : piece.vertices) { vertex.position.x += dx; vertex.position.y += dy; }
            result.push_back(std::move(piece));
        }
    }
    return result;
}
enum class BattleDialogPhase { hidden, choice, progress, summary };
// join_first / join_second: the local seat joins the player team (the default side) or the other side (D11). stay_out: the
// third button, "Stay out": the local seat stays on the galaxy (the default, no battle player). #10375: watching
// is not a prompt choice; the galaxy's "Watch battle" button offers it to a seat that stays out while the battle runs.
enum class BattleChoice { fight, auto_resolve, retreat, continue_galaxy, invade, join_first, join_second, stay_out };
// #8802: why a press on the Begin / Auto-Resolve prompt would do nothing. `none` means the press is accepted for dispatch.
// The prompt shows the reason in its own text (battle_refusal_text_key) and the vote trace logs it (battle_refusal_name).
enum class BattleClickRefusal : std::uint8_t {
    none, read_only, not_ready, side_voted_begin, side_voted_auto, timeout_passed, forced_tactical, already_sent, unavailable
};
[[nodiscard]] constexpr std::string_view battle_refusal_name(BattleClickRefusal reason) noexcept {
    switch (reason) {
    case BattleClickRefusal::none: return "none";
    case BattleClickRefusal::read_only: return "read-only";
    case BattleClickRefusal::not_ready: return "not-ready";
    case BattleClickRefusal::side_voted_begin: return "side-already-voted-begin";
    case BattleClickRefusal::side_voted_auto: return "side-already-voted-auto";
    case BattleClickRefusal::timeout_passed: return "timeout-passed";
    case BattleClickRefusal::forced_tactical: return "forced-tactical";
    case BattleClickRefusal::already_sent: return "already-sent";
    case BattleClickRefusal::unavailable: return "unavailable";
    }
    return "unavailable";
}
// The text-table key of a refusal's sentence (project text with an English default; a mounted table overrides it).
[[nodiscard]] constexpr std::string_view battle_refusal_text_key(BattleClickRefusal reason) noexcept {
    switch (reason) {
    case BattleClickRefusal::none: return {};
    case BattleClickRefusal::read_only: return "TEXT_EAWR_BATTLE_NOT_IN_FIGHT";
    case BattleClickRefusal::not_ready: return "TEXT_EAWR_BATTLE_NOT_READY";
    case BattleClickRefusal::side_voted_begin: return "TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN";
    case BattleClickRefusal::side_voted_auto: return "TEXT_EAWR_BATTLE_SIDE_CHOSE_AUTO";
    case BattleClickRefusal::timeout_passed: return "TEXT_EAWR_BATTLE_TIME_UP";
    case BattleClickRefusal::forced_tactical: return "TEXT_EAWR_BATTLE_FORCED_TACTICAL";
    case BattleClickRefusal::already_sent: return "TEXT_EAWR_BATTLE_CHOICE_SENT";
    case BattleClickRefusal::unavailable: return "TEXT_EAWR_BATTLE_CHOICE_UNAVAILABLE";
    }
    return {};
}
// The owner retains the last returned result and the last automatic outcome
// independently. Dismissing one must keep the other slot's dismissal intact.
struct BattleSummaryAcknowledgements {
    std::uint64_t returned{}, automatic{};
    [[nodiscard]] bool contains(std::uint64_t conflict) const noexcept {
        return conflict != 0 && (returned == conflict || automatic == conflict);
    }
    friend bool operator==(const BattleSummaryAcknowledgements&, const BattleSummaryAcknowledgements&) = default;
};
struct BattleDialogSide {
    std::string name, icon;
    std::array<float, 3> colour{1, 1, 1}; // the authored faction colour (the progress dialog's faction name)
    std::vector<std::string> combatants;
    // WGUI-176: the pending shell's centre graph shows this side's best ship (Icon_Name) on a stack
    // texture chosen by its unit count; both come from the conflict's own forces, not from observer filtering.
    std::size_t units{};
    std::string best_icon;
    // Legacy #9305, WGUI-187: the colour of the controls the retail dialogs tint with the faction colour resolver (the
    // combatant list, the faction icon and the pending-battle graph stack); the authored colour while none is set. The
    // faction name is plain text in the original and keeps `colour`.
    std::optional<std::array<float, 3>> resolver_colour{};
    [[nodiscard]] const std::array<float, 3>& resolved_colour() const noexcept { return resolver_colour ? *resolver_colour : colour; }
    friend bool operator==(const BattleDialogSide&, const BattleDialogSide&) = default;
};
// Legacy #9305, WGUI-187: the authored faction colour stays on the faction name; the resolver colour (nullopt: the owner
// has no faction row) is what the list, icon and graph read.
inline void set_battle_side_colours(BattleDialogSide& side, const std::array<float, 3>& authored,
    const std::optional<std::array<float, 3>>& resolved) {
    side.colour = authored;
    side.resolver_colour = resolved;
}
struct CampaignRecordEntry {
    std::string original_type;
    std::uint32_t owner{};
};
struct CampaignResultType {
    std::string name;
    bool scored{}, hero{};
    double score_cost{};
    // WGP-115: resolved UTF-16 display units, before UTF-8 rendering.
    std::u16string lexical_name{};
};
// AU-80, AU-82: a result type's authored score cost. An empty or TBD value leaves the default of zero; any other
// text reads as the retail float parse, never as an error.
inline void read_result_number(const std::string_view raw_text, double& target) {
    if (const auto number = eawr::data::retail::float_value(raw_text))
        target = static_cast<double>(number->value.raw()) / static_cast<double>(eawr::sim::math::Fixed::scale);
}
struct CampaignLoss {
    std::string type, name; // WAR-88 original type name, not tactical numeric ID
    std::uint64_t count{};
    friend bool operator==(const CampaignLoss&, const CampaignLoss&) = default;
};
struct CampaignResults {
    std::array<std::vector<CampaignLoss>, 2> losses, heroes;
    std::array<std::uint64_t, 2> totals{};
    std::array<double, 2> score_cost{};
    std::uint64_t elapsed_milliseconds{};
    friend bool operator==(const CampaignResults&, const CampaignResults&) = default;
};
// WGP-86: copied local tally, never a payment or a cost-derived award.
// The result/scoring host supplies the localized amount caption.
struct CampaignBounty {
    bool positive{}, benefits_from_corruption{};
    std::string caption;
    friend bool operator==(const CampaignBounty&, const CampaignBounty&) = default;
};
inline bool campaign_bounty_visible(const std::optional<CampaignBounty>& bounty) {
    return bounty && (bounty->positive || bounty->benefits_from_corruption);
}
// The conflict owner supplies permissions and elapsed time. This view never
// drives the solver, guesses admission, or adds a simulation delay (GFC-24).
struct ForecastCell {
    std::string icon;
    std::size_t count{};
    bool hero{}, anonymous{}, station{};
    friend bool operator==(const ForecastCell&, const ForecastCell&) = default;
};
struct BattleDialogView {
    campaign::ForecastTicket forecast{};
    bool forecast_waiting{}, forecast_changed{};
    std::vector<std::string> forecast_icons{};
    std::vector<ForecastCell> opposition{};
    int opposing_population{};
    bool incomplete_intel{true};
    std::uint64_t conflict{}, response_revision{}; // owner increments on a new choice response
    BattleDialogPhase phase{BattleDialogPhase::hidden};
    std::string planet;
    bool pending_land{}, pending_multiplayer{};
    // #14112: a waiting land conflict of the modern rules: Auto-Resolve and, for the invader, "Call off the attack"; no Begin.
    bool land_prompt{};
    std::optional<std::uint64_t> pending_countdown;
    std::array<BattleDialogSide, 2> sides; // defender, invader (WAR-67)
    bool pending_visible{true}, single_button{}, waiting_for_opponent{}, roster_complete{};
    bool involved{}, choice_ready{true}, fight_allowed{}, tactical_available{}, auto_allowed{}, retreat_allowed{}, won{};
    // #8353: a multiplayer prompt for a fight the local player is not in. Same panel and content as the pending prompt,
    // view only: no buttons, no answer, nothing reaches the simulation.
    bool passive{};
    bool local_invader{}; // the local player attacks: sides[1] is local (WGUI-176 left graph)
    campaign::PendingRetreatOffer pending_retreat;
    std::string pending_retreat_source;
    // DEV-43: the Retreat button's mode switch. A multiplayer prompt follows the room's agreed rule (`pending_retreat_room_rule`); a
    // solo prompt follows the local Options > Tweaks choice (`solo_pending_retreat`, filled by the dialog from the player settings).
    // The room rule defaults to true here: until the room-rule change fills it from the session, a multiplayer prompt shows the
    // button exactly as it does today (the solo tweak never touches multiplayer).
    bool pending_retreat_room_rule{true}, solo_pending_retreat{}, solo_story_link{};
    std::string refusal;
    // #8802: the reason each prompt button does nothing (none while it works), from the same publication that gates it.
    BattleClickRefusal fight_refusal{}, auto_refusal{};
    double elapsed_seconds{}, display_seconds{}; // validated AutoResolveDisplayTime
    CampaignResults results;
    std::string picture;
    std::optional<CampaignBounty> bounty;
    bool auto_resolved{};
    std::uint64_t invasion_fleet{}, invasion_planet{};
    std::vector<std::string> advisor;
    std::string tactical_refusal_code, tactical_refusal;
    // D11 (owner 11-23, legacy #8082): the local seat's faction is not in the battle, so it chooses a side before the
    // battle starts. join_sides is {the player team (the default for no choice), the other side}; pending_countdown holds
    // the whole seconds left. The two buttons of the pending shell join them.
    // #8821: join is also set for a seat with nothing to choose while another seat still does (a fighter, or a seat that
    // already chose): join_waiting then shows the waiting caption and no buttons; the battle loads for all once decided.
    bool join{}, join_allowed{}, join_waiting{}, join_spectating{};
    // The two fighting-side buttons (#9966): open only inside the side-choice window; join_allowed keeps the stay-out / spectate
    // switch, which stays open for the whole battle.
    bool join_sides_allowed{};
    // #9966 (owner 12-08): the side choice timed out (session tick at or after the agreed deadline, the tick the session itself
    // refuses a fighting join on). The prompt stays up; the two join buttons are disabled and ignore clicks; the third button
    // (stay out / spectate) keeps working until the battle ends.
    bool join_closed{};
    std::array<BattleDialogSide, 2> join_sides;
    // WST-123: the banner of a story land mission waiting for its Begin: its host request (`conflict` holds the same value).
    std::uint64_t story_land_request{};
    friend bool operator==(const BattleDialogView&, const BattleDialogView&) = default;
};

// #8802: the sentence a prompt shows on its own for a button that does nothing, empty when every button works. Reasons that
// are only transient (not ready yet, a choice already sent, any other unavailability) appear after a press instead.
[[nodiscard]] inline std::string_view battle_prompt_notice_key(const BattleDialogView& view) noexcept {
    if (view.phase != BattleDialogPhase::choice) return {};
    if (view.join && view.join_closed && !view.join_waiting) return "TEXT_EAWR_BATTLE_JOIN_TIME_UP";
    for (const auto reason : {view.fight_refusal, view.auto_refusal})
        switch (reason) {
        case BattleClickRefusal::side_voted_auto:
            if (view.land_prompt) return "TEXT_EAWR_BATTLE_LAND_SIDE_CHOSE_AUTO"; // no side can choose Begin there
            [[fallthrough]];
        case BattleClickRefusal::read_only:
        case BattleClickRefusal::side_voted_begin:
        case BattleClickRefusal::timeout_passed:
        case BattleClickRefusal::forced_tactical: return battle_refusal_text_key(reason);
        default: break;
        }
    return {};
}
// The refusal a press meets in this view: the dialog's own latch first, then the button's published reason.
[[nodiscard]] inline BattleClickRefusal battle_press_refusal(const BattleDialogView& view, BattleChoice choice, bool submitted) noexcept {
    if (view.phase != BattleDialogPhase::choice || (choice != BattleChoice::fight && choice != BattleChoice::auto_resolve))
        return BattleClickRefusal::none;
    const auto reason = choice == BattleChoice::fight ? view.fight_refusal : view.auto_refusal;
    if (reason != BattleClickRefusal::none) return reason;
    return submitted ? BattleClickRefusal::already_sent : BattleClickRefusal::none;
}

// GHUD-S75: solo suffixes include their authored punctuation. Multiplayer
// inserts the separator itself and appends the published whole-second timer.
inline std::string pending_battle_title(const BattleDialogView& view,
    const std::function<std::string(std::string_view)>& text) {
    if (view.join) {
        auto value = view.planet + ": " + text(view.join_waiting ? "TEXT_EAWR_BATTLE_JOIN_WAITING" : "TEXT_EAWR_BATTLE_JOIN_PENDING");
        if (view.pending_countdown) value += " " + std::to_string(*view.pending_countdown);
        return value;
    }
    if (!view.pending_multiplayer)
        return view.planet + text(view.pending_land ? "TEXT_TACTICAL_LAND_BATTLE_IS_PENDING"
            : "TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING");
    auto value = view.planet + ": " + text(view.waiting_for_opponent ? "TEXT_WAITING_FOR_OPPONENT"
        : view.pending_land ? "TEXT_MP_TACTICAL_LAND_BATTLE_IS_PENDING" : "TEXT_MP_TACTICAL_SPACE_BATTLE_IS_PENDING");
    if (view.pending_countdown) value += " " + std::to_string(*view.pending_countdown);
    return value;
}

// Both runtime reports use the same observer-scoped admission projection.
inline std::string battle_tactical_report_json(const BattleDialogView& view,
    const std::function<std::string(std::string_view)>& quote) {
    return std::string("{\"available\":") + (view.tactical_available ? "true" : "false")
        + ",\"code\":" + quote(view.tactical_refusal_code)
        + ",\"reason\":" + quote(view.tactical_refusal) + "}";
}

// D11: the caption of one of the two join buttons, "Join <faction>" from the text table.
inline std::string battle_join_caption(const BattleDialogView& view, std::size_t side,
    const std::function<std::string(std::string_view)>& text) {
    return text("TEXT_EAWR_BATTLE_JOIN") + " " + view.join_sides[side < 2 ? side : 0].name;
}
// The caption of the third join button.
inline std::string battle_stay_out_caption(const std::function<std::string(std::string_view)>& text) {
    return text("TEXT_EAWR_STAY_OUT"); // #10375: the button is the action "Stay out" in every state
}
// The tooltip of that button: what a press does (#9635, #10375).
inline std::string battle_stay_out_tooltip(const std::function<std::string(std::string_view)>& text) {
    return text("TEXT_EAWR_STAY_OUT_TIP");
}
// #10375: a join prompt the seat no longer needs: it pressed "Stay out" for this battle, or its
// agreed choice is already to watch (a seat that rejoins, or switched to the galaxy map from its battle view).
// #10803: or joining a side is over (the battle started or the choice deadline passed) and only staying out is left, which the
// seat already does: the prompt closes by itself, from the same published tick on every peer, and "Watch battle" shows.
[[nodiscard]] inline bool battle_join_prompt_dismissed(const BattleDialogView& view, std::uint64_t dismissed_conflict) noexcept {
    return view.join && view.phase == BattleDialogPhase::choice
        && (view.join_spectating || (dismissed_conflict && dismissed_conflict == view.conflict)
            || (view.join_allowed && !view.join_sides_allowed && !view.join_waiting));
}
// D11: a join button is live while the seat's join is open and nothing was sent yet. #9966: after the timeout only the
// third button (stay out / spectate) is live; joining a fighting side is refused by the session too.
inline bool battle_join_enabled(const BattleDialogView& view, bool submitted, BattleChoice choice = BattleChoice::stay_out) {
    const bool fighting = choice == BattleChoice::join_first || choice == BattleChoice::join_second;
    // #9966 PR 2: the two side buttons follow join_sides_allowed (closed from the start / the deadline on); the stay out / spectate
    // switch follows join_allowed, which stays open until the battle ends.
    return view.join && view.phase == BattleDialogPhase::choice && (fighting ? view.join_sides_allowed : view.join_allowed)
        && !submitted && !(fighting && view.join_closed);
}

// #9966: a click that left just before the deadline latches the dialog as "sent"; the session refuses a fighting join from the
// deadline tick on, so nothing ever answers it. When the prompt turns timed-out the latch is cleared, so the third button (stay out /
// spectate), which the session keeps accepting, is not left dead by a refused raced click.
[[nodiscard]] inline bool battle_join_latch_clears(const BattleDialogView& before, const BattleDialogView& after) noexcept {
    return after.join && after.join_closed && !after.join_waiting
        && !(before.join && before.join_closed && before.conflict == after.conflict);
}

inline bool battle_auto_enabled(const BattleDialogView& view, bool submitted) {
    return view.involved && view.phase == BattleDialogPhase::choice
        && view.choice_ready && view.auto_allowed && !submitted;
}

[[nodiscard]] inline std::string_view pending_retreat_text_key(campaign::PendingRetreatRefusal reason) {
    using R = campaign::PendingRetreatRefusal;
    switch (reason) {
    case R::none: return "TEXT_EAWR_PENDING_RETREAT_TIP";
    case R::enemy_interdict: return "TEXT_EAWR_PENDING_RETREAT_INTERDICT";
    case R::own_prevention: return "TEXT_EAWR_PENDING_RETREAT_PREVENTION";
    case R::faction: return "TEXT_EAWR_PENDING_RETREAT_FACTION";
    case R::tutorial: return "TEXT_EAWR_PENDING_RETREAT_TUTORIAL";
    case R::superweapon: return "TEXT_EAWR_PENDING_RETREAT_SUPERWEAPON";
    case R::nothing_to_retreat: return "TEXT_EAWR_PENDING_RETREAT_EMPTY";
    case R::already_chose: return "TEXT_EAWR_PENDING_RETREAT_CHOSEN";
    case R::not_pending: return "TEXT_EAWR_PENDING_RETREAT_NOT_PENDING";
    case R::not_a_side: return "TEXT_EAWR_PENDING_RETREAT_NOT_SIDE";
    case R::unavailable: return "TEXT_EAWR_PENDING_RETREAT_UNAVAILABLE";
    case R::room_off: return "TEXT_EAWR_PENDING_RETREAT_ROOM_OFF";
    }
    return "TEXT_EAWR_PENDING_RETREAT_UNAVAILABLE";
}
// Whether the prompt carries a Retreat button at all: multiplayer reads the room rule, solo the local tweak. "Call off the attack"
// of a land prompt (#14112) takes its place, follows neither of them and belongs to the invader alone.
inline bool pending_retreat_switched_on(const BattleDialogView& view) {
    if (view.land_prompt) return view.local_invader;
    return view.pending_multiplayer ? view.pending_retreat_room_rule : view.solo_pending_retreat;
}
inline bool pending_retreat_visible(const BattleDialogView& view) {
    return !view.join && !view.solo_story_link && view.involved && pending_retreat_switched_on(view);
}
inline bool pending_retreat_enabled(const BattleDialogView& view, bool submitted) {
    return view.phase == BattleDialogPhase::choice && pending_retreat_visible(view) && !view.passive
        && view.pending_retreat.offered && !submitted;
}
inline std::string pending_retreat_tooltip(const BattleDialogView& view,
    const std::function<std::string(std::string_view)>& text) {
    if (view.land_prompt && view.pending_retreat.refusal == campaign::PendingRetreatRefusal::none)
        return text("TEXT_EAWR_CALL_OFF_ATTACK_TIP");
    auto result = text(pending_retreat_text_key(view.pending_retreat.refusal));
    if (view.pending_retreat.refusal == campaign::PendingRetreatRefusal::enemy_interdict && !view.pending_retreat_source.empty())
        result += " " + view.pending_retreat_source;
    return result;
}

[[nodiscard]] constexpr std::string_view pending_retreat_caption_key(bool land_prompt) noexcept {
    return land_prompt ? "TEXT_EAWR_CALL_OFF_ATTACK" : "TEXT_EAWR_PENDING_RETREAT";
}
// The advisor line of a prompt says why its battle cannot be fought, unless it already shows a refusal. A land prompt offers no
// fight (#14112), so that reason is never its business.
inline void show_tactical_refusal(BattleDialogView& view, const std::string_view reason) {
    if (view.phase == BattleDialogPhase::choice && !view.land_prompt && view.refusal.empty()) view.refusal = reason;
}
// #14112: once answered, a land conflict stays published until its result: it keeps the prompt it had, so no Begin flashes up.
inline void keep_land_prompt(BattleDialogView& view, const BattleDialogView& previous) {
    if (view.land_prompt || !previous.land_prompt || view.conflict != previous.conflict || !view.pending_land
        || view.phase != BattleDialogPhase::choice) return;
    view.land_prompt = true;
    view.fight_allowed = false;
    if (view.refusal == view.tactical_refusal) view.refusal.clear();
}

// Latch only accepted dispatches; a click-time refusal permits an immediate retry.
inline bool dispatch_battle_choice(bool& submitted, std::uint64_t conflict, BattleChoice choice,
    const std::function<bool(std::uint64_t, BattleChoice)>& dispatch) {
    if (submitted) return false;
    submitted = true;
    if (!dispatch || !dispatch(conflict, choice)) { submitted = false; return false; }
    return true;
}

// WAR-67: these are identical time bars, never remaining-health graphs.
inline double auto_resolve_progress(double elapsed, double display_seconds) {
    if (!std::isfinite(elapsed) || !std::isfinite(display_seconds) || display_seconds <= 0) return 0;
    return 1.0 - std::clamp(elapsed / (display_seconds * 0.6666), 0.0, 1.0);
}

// WAR-88/WBF-45: consume the confirmed record, not selected lethal requests
// or a before/after fleet diff. Keep original-type identity and separate heroes.
inline std::u16string campaign_name_units(std::string_view name) {
    std::u16string units;
    for (std::size_t index = 0; index < name.size();) {
        const auto first = static_cast<unsigned char>(name[index++]);
        std::uint32_t code = first;
        unsigned remaining = 0;
        if (first >= 0xF0) { code &= 7; remaining = 3; }
        else if (first >= 0xE0) { code &= 15; remaining = 2; }
        else if (first >= 0xC0) { code &= 31; remaining = 1; }
        // Text database values round-trip through valid UTF-8; identifiers
        // missing a translation use the same character-unit adapter.
        for (unsigned count = 0; count < remaining && index < name.size(); ++count)
            code = (code << 6) | (static_cast<unsigned char>(name[index++]) & 63);
        if (code <= 0xFFFF) units.push_back(static_cast<char16_t>(code));
        else {
            code -= 0x10000;
            units.push_back(static_cast<char16_t>(0xD800 + (code >> 10)));
            units.push_back(static_cast<char16_t>(0xDC00 + (code & 1023)));
        }
    }
    return units;
}

inline CampaignResults campaign_record_results(
    std::span<const CampaignRecordEntry> record, std::uint32_t local,
    const std::function<bool(std::uint32_t)>& enemy,
    const std::function<CampaignResultType(std::string_view)>& type_info) {
    CampaignResults result;
    std::array<std::array<std::map<std::u16string, CampaignLoss>, 2>, 2> grouped;
    for (const auto& row : record) {
        if (row.owner != local && !enemy(row.owner)) continue;
        const auto info = type_info(row.original_type);
        if (!info.scored) continue;
        const std::size_t side = row.owner == local ? 0 : 1;
        const auto key = info.lexical_name.empty() ? campaign_name_units(info.name) : info.lexical_name;
        auto [group, inserted] = grouped[side][info.hero ? 1 : 0].try_emplace(key,
            CampaignLoss{row.original_type, info.name, 0});
        static_cast<void>(inserted);
        ++group->second.count; // First provider entry retains its representative.
        ++result.totals[side];
        result.score_cost[side] += info.score_cost;
    }
    for (std::size_t side = 0; side < 2; ++side) for (std::size_t pane = 0; pane < 2; ++pane)
        for (auto& [name, loss] : grouped[side][pane]) {
            static_cast<void>(name);
            (pane ? result.heroes[side] : result.losses[side]).push_back(std::move(loss));
        }
    return result; // WGP-34: auto-resolve time is zero.
}

inline std::string campaign_loss_count(std::uint64_t count) {
    return count > 1 ? "x" + std::to_string(count) : std::string{};
}

struct AdvisorLine {
    std::string key;
    std::vector<std::string> tokens;
};
// WAR-64 counts all record deaths, independently of summary scoring filters.
inline std::vector<AdvisorLine> auto_resolve_advisor(
    std::span<const CampaignRecordEntry> record, std::uint32_t viewer,
    std::uint32_t winner, bool land, std::string faction, std::string planet,
    const std::function<bool(std::string_view)>& named_hero,
    const std::function<std::string(std::string_view)>& display_name) {
    std::vector<AdvisorLine> lines;
    std::uint64_t own{}, other{};
    for (const auto& row : record) {
        if (named_hero(row.original_type)) lines.push_back({"TEXT_AR_HERO_LOSS", {display_name(row.original_type), planet}});
        if (row.owner == viewer) ++own; else ++other;
    }
    const bool won = viewer == winner;
    const auto smaller = won ? own : other;
    const auto larger = won ? other : own;
    const std::string band = smaller < larger / 3 + (larger % 3 != 0 ? 1 : 0)
        ? "MAJOR" : smaller < larger ? "REGULAR" : "MINOR";
    lines.push_back({std::string("TEXT_AR_") + (land ? "LAND_" : "SPACE_") + (won ? "WIN_" : "LOSS_") + band,
        {std::move(faction), std::move(planet), std::to_string(own)}});
    return lines;
}

// WAR-64 / WGUI-120: the galactic advisor lines of one auto-resolved battle, seen by `local`. The viewer side is the local
// player when it took part, else the winner. Hero-loss lines carry no admission; the result line needs the local player to
// be a participant or to know fleet presence at the planet. `faction` names the viewer side's display name.
inline std::vector<AdvisorLine> auto_resolve_notices(std::span<const CampaignRecordEntry> record, std::uint32_t local,
    std::uint32_t invader, std::uint32_t defender, std::uint32_t winner, bool land, bool presence_known,
    const std::function<std::string(std::uint32_t)>& faction, std::string planet,
    const std::function<bool(std::string_view)>& named_hero,
    const std::function<std::string(std::string_view)>& display_name) {
    const bool involved = local != 0 && (local == invader || local == defender);
    const std::uint32_t viewer = involved ? local : winner;
    auto lines = auto_resolve_advisor(record, viewer, winner, land, faction ? faction(viewer) : std::string{},
        std::move(planet), named_hero, display_name);
    if (!involved && !presence_known && !lines.empty()) lines.pop_back();
    return lines;
}

// The display text of an authored Text_ID, else `fallback`. Stock Text_ID values carry padding around the key and the
// text database matches keys exactly, so the key is trimmed first; a key with no entry keeps the fallback.
inline std::string authored_display_text(std::string_view text_id, std::string fallback,
    const std::function<std::string(std::string_view)>& text) {
    constexpr std::string_view blank = " \t\r\n";
    const auto first = text_id.find_first_not_of(blank);
    if (first == std::string_view::npos || !text) return fallback;
    const auto key = text_id.substr(first, text_id.find_last_not_of(blank) - first + 1);
    auto shown = text(key);
    return shown.empty() || shown == key ? fallback : shown;
}

// WAR-64 / WGUI-120: each auto-resolved battle is announced once. The battle shown on the first look (and on the first
// look after a load) is taken as already announced; later battles are keyed by conflict id, so a republication of the
// same battle (a restored summary, a recovered session) is not announced again.
struct AdvisedOutcome {
    bool primed{};
    std::uint64_t conflict{};
};
inline bool advise_outcome(AdvisedOutcome& advised, std::optional<std::uint64_t> conflict) {
    if (!advised.primed) {
        advised = {true, conflict.value_or(0)};
        return false;
    }
    if (!conflict || *conflict == advised.conflict) return false;
    advised.conflict = *conflict;
    return true;
}

} // namespace eawr::viewer::galactic
