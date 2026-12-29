#pragma once

#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/sim/tactical/land_notices.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace eawr::presentation::audio {

// BA-L-04: the local faction's lines for a running Domination hold and for its own contested reinforcement point.
struct LandNoticeCues {
    using Marks = std::array<const SfxEvent*, sim::tactical::domination_marks.size()>; // 60, 30, 15 and 5 seconds
    Marks own{}, ally{}, enemy{};
    const SfxEvent* contested{};
};

template <typename Resolve>
[[nodiscard]] LandNoticeCues bind_land_notice_cues(Resolve&& resolve) {
    LandNoticeCues cues;
    cues.own = {resolve("SFXEvent_HUD_Reinforcement_Point_Owned_60_Seconds"),
                resolve("SFXEvent_HUD_Reinforcement_Point_Owned_30_Seconds"),
                resolve("SFXEvent_HUD_Reinforcement_Point_Owned_15_Seconds"),
                resolve("SFXEvent_HUD_Reinforcement_Point_Owned_05_Seconds")};
    cues.ally = {resolve("SFXEvent_HUD_Reinforcement_Point_Ally_Owned_60_Seconds"),
                 resolve("SFXEvent_HUD_Reinforcement_Point_Ally_Owned_30_Seconds"),
                 resolve("SFXEvent_HUD_Reinforcement_Point_Ally_Owned_15_Seconds"),
                 resolve("SFXEvent_HUD_Reinforcement_Point_Ally_Owned_05_Seconds")};
    cues.enemy = {resolve("SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_60_Seconds"),
                  resolve("SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_30_Seconds"),
                  resolve("SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_15_Seconds"),
                  resolve("SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_05_Seconds")};
    cues.contested = resolve("SFXEvent_HUD_Reinforcement_Point_Contested");
    return cues;
}

// `local`: the notice's player is the listener. `ally`: it is on the listener's side. `reinforcement_point`: the contested
// type has that behaviour; other capture points turn without a line. A missing line is silent, with no fallback.
[[nodiscard]] inline const SfxEvent* land_notice_cue(const sim::tactical::LandNotice& notice, const LandNoticeCues& cues,
    const bool local, const bool ally, const bool reinforcement_point) noexcept {
    if (notice.kind == sim::tactical::LandNotice::Kind::point_contested)
        return local && reinforcement_point ? cues.contested : nullptr;
    const auto& marks = sim::tactical::domination_marks;
    const auto mark = std::find(marks.begin(), marks.end(), notice.seconds);
    if (mark == marks.end()) return nullptr;
    const auto& lines = local ? cues.own : ally ? cues.ally : cues.enemy;
    return lines[static_cast<std::size_t>(mark - marks.begin())];
}

} // namespace eawr::presentation::audio
