#pragma once

#include "eawr/platform/live_session.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The battle scripts' presentation commands (ScriptedTick::presentation) read back as the requests a battle viewer takes. A skirmish
// session and a campaign's child battle publish the same requests; a command that does not read back is dropped.
namespace eawr::platform::script_presentation {

// legacy #6634: Letter_Box_In / Letter_Box_Out, the seconds as finite, non-negative text.
[[nodiscard]] std::vector<LiveLetterboxRequest> letterbox(std::span<const script::authoritative::ScriptCommand> commands, std::uint64_t tick);
// The story cinematic, fade and environment calls (the three story verbs) and Point_Camera_At (OPC-13), in script order: one camera
// queue, so a hand-back and a camera move reach the viewer in the order the script made them.
[[nodiscard]] std::vector<LiveStoryRequest> story(std::span<const script::authoritative::ScriptCommand> commands, std::uint64_t tick);
// Lock_Controls.
[[nodiscard]] std::vector<LiveStoryPresentationRequest> lock_controls(std::span<const script::authoritative::ScriptCommand> commands,
    std::uint64_t tick);
// The object-presentation calls (verb_presentation_call): the call name, then its words. Point_Camera_At is a story request instead,
// and Remove_All_Text a story text request (story_battle).
[[nodiscard]] std::vector<LivePresentationCall> calls(std::span<const script::authoritative::ScriptCommand> commands, std::uint64_t tick);
// A story battle's text and objective rewards (campaign::verb_story_presentation: the reward type, then its parameters) as the
// story events the galactic HUD reads (WST-47/48): objectives through `goals`, the battle's own objective list (made on first use),
// SCREEN_TEXT and the screen text of MULTIMEDIA (its parameters 1..7) as screen-text requests. Other rewards are not shown. A script's
// Remove_All_Text (OPC-17) becomes a text request of that name, in command order with the rewards.
[[nodiscard]] std::vector<LiveStoryPresentationRequest> story_battle(std::span<const script::authoritative::ScriptCommand> commands,
    std::optional<sim::galactic::story::Goals>& goals, std::uint64_t tick);

} // namespace eawr::platform::script_presentation
