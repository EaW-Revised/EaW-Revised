#pragma once

#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/campaign/auto_resolve_fingerprint.hpp"
#include "eawr/campaign/auto_resolve_profile_content.hpp"
#include "eawr/core/load_note.hpp"

#include "eawr/campaign/forecast_display.hpp"
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace eawr::vfs { class Vfs; }

namespace eawr::campaign {

struct AutoResolveSettings {
    AutoResolveTuning rules;
    AutoResolveProfileTuning profile_rules;
    AutoResolveLandTuning land_rules;
    AutoResolveLandRules land_battle;
    AutoResolveProfiles profiles;
    AutoResolveProfiles land_profiles; // empty unless the caller supplied them
    std::map<std::string, std::string> text_keys;
    std::vector<ForecastDisplayOverride> display;
    [[nodiscard]] ForecastDisplay forecast_display(std::string_view faction) const;
    std::vector<core::LoadNote> notes;
    std::string fingerprint;
    std::shared_ptr<const struct AutoResolveOverrides> corrections;
};

// Profile sizing precedes the unit and category corrections applied by the full loader.
[[nodiscard]] AutoResolveProfileTuning load_auto_resolve_profile_tuning(const vfs::Vfs& files);
[[nodiscard]] AutoResolveSettings read_auto_resolve_settings(const vfs::Vfs&);
[[nodiscard]] AutoResolveSettings apply_auto_resolve_settings(AutoResolveSettings, AutoResolveProfiles,
    std::span<const std::string> categories, AutoResolveProfiles land = {});
[[nodiscard]] std::uint64_t auto_resolve_file_fingerprint(const AutoResolveSettings&);

// Supply fresh profiles and the loaded category names indexed exactly like profile.category.
// A Unit or Class correction applies to the space and the land profiles alike; a name is unknown only when neither has it.
// Pass the returned profiles and rules together to auto_resolve_exchange.
[[nodiscard]] AutoResolveSettings load_auto_resolve_settings(const vfs::Vfs& files,
    AutoResolveProfiles profiles, std::span<const std::string> categories);

} // namespace eawr::campaign
