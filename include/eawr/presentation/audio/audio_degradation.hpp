#pragma once

// Sounds the mounted data names but does not hold, as rows of the degradation ledger (docs/degradation-ledger.md, #9039).
// Such a sound is silent or falls back to another cue, in the original too; the row only says so. Observation only.

#include "eawr/core/degradation_ledger.hpp"

#include <string_view>

namespace eawr::presentation::audio {

// A tag, speech cue or script names a sound event that no sound file defines.
inline constexpr std::string_view undefined_event_code = "EAWR-AUDIO-0310";
// An event names a sample, speech or music file that is not in the data or cannot be decoded.
inline constexpr std::string_view unusable_file_code = "EAWR-AUDIO-0311";

// `where` is the place that names the event ("Unit: Tag", "speech", "music"). One event named in many places is one object.
inline void record_undefined_event(const std::string_view event, const std::string_view where) {
    core::degradation::record(undefined_event_code, core::degradation::campaign_source(), event, where);
}
inline void record_unusable_file(const std::string_view file, const std::string_view cause) {
    core::degradation::record(unusable_file_code, core::degradation::campaign_source(), file, cause);
}

} // namespace eawr::presentation::audio
