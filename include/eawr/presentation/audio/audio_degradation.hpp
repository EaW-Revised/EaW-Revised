#pragma once

// Sounds the mounted data names but does not hold, as rows of the degradation ledger (docs/degradation-ledger.md, #9039).
// Such a sound is silent or falls back to another cue, in the original too; the row only says so. Observation only.

#include "eawr/core/degradation_ledger.hpp"

#include <string>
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
// How a cause starts when the file is there and the reader refuses it; any other cause means that it could not be opened.
inline constexpr std::string_view refused_prefix = "undecodable: ";
// `file` as the event names it. A refused file is named in the summary with its reason; a missing one is counted. Called once
// where the file is loaded, never from the thread that mixes the sound.
inline void record_unusable_file(const std::string_view file, const std::string_view cause) {
    const auto source = core::degradation::campaign_source();
    if (cause.starts_with(refused_prefix)) core::degradation::record_listed(unusable_file_code, source, file, cause);
    else core::degradation::record(unusable_file_code, source, file, cause);
}
// The same for a loader that holds the reader's own error text; an empty one means that nothing was refused.
inline void record_refused_file(const std::string_view file, const std::string_view error) {
    if (!error.empty()) record_unusable_file(file, std::string(refused_prefix) + std::string(error));
}

} // namespace eawr::presentation::audio
