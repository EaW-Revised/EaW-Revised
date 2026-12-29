#pragma once

// Which effects ended an earlier start at the graphics driver (docs/behaviour/shader-activation.md, SAC-23..25).
//
// A marker file exists exactly while a process tries one effect at the graphics driver, and that process holds it locked. The
// operating system releases the lock when the process ends, however it ends. So a marker that can be locked has lost its process:
// that start ended in the trial, and the effect stays refused. A marker that is locked belongs to a game window at work and says
// nothing. Work of the translator has no marker: it runs in a process of its own (SAC-26).

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::platform {

class EffectAttempts final {
public:
    // Reads the folder under `folder_utf8`, made if missing. A folder or a file in it that is a link is never followed.
    explicit EffectAttempts(const std::string& folder_utf8);

    // The key of an effect's content under one translator package, both given as SHA-256 text.
    [[nodiscard]] static std::string key(std::string_view effect_sha256, std::string_view package_sha256);

    // False: the folder takes no file, so nothing is remembered.
    [[nodiscard]] bool usable() const noexcept { return usable_; }
    // Whether a start before this object was made ended in the effect's trial, or remember() was told of it.
    [[nodiscard]] bool failed(std::string_view key) const;
    // The marker of the effect's trial; it goes with the returned object. Null when it could not be written.
    [[nodiscard]] std::shared_ptr<void> begin(std::string_view key) const;
    // Records an effect that failed while this process went on; every later start refuses it.
    void remember(std::string_view key) const;
    // Takes every record and every marker without a process out of the folder; no other file, and nothing through a link. False when
    // one of them may still be there. The marker of a window at work stays and is no such case.
    [[nodiscard]] static bool forget(const std::string& folder_utf8);
    // Takes away what versions up to 0.3.16-kit.7 left in the folder they used, and the folder when nothing else is in it. They also
    // marked an effect while the translator worked, so nothing in it counts. Never waits; what stays does no harm.
    static void discard_old(const std::string& folder_utf8);

private:
    std::string folder_;
    std::vector<std::string> failed_; // sorted
    bool usable_{};
};

} // namespace eawr::platform
