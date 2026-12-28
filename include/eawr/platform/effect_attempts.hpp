#pragma once

// Which effects an earlier start did not get through (docs/behaviour/shader-activation.md, SAC-23..25).
//
// A marker file exists exactly while a process works on one effect, and that process holds it locked. The operating system
// releases the lock when the process ends, however it ends. So a marker that can be locked has lost its process: that start did
// not finish the effect, and the effect stays refused. A marker that is locked belongs to a game window at work and says nothing.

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
    // Whether a start before this object was made did not finish the effect.
    [[nodiscard]] bool failed(std::string_view key) const;
    // The marker of the effect; it goes with the returned object. Null when it could not be written.
    [[nodiscard]] std::shared_ptr<void> begin(std::string_view key) const;
    // Records an effect that failed while this process went on; every later start refuses it.
    void remember(std::string_view key) const;

private:
    std::string folder_;
    std::vector<std::string> failed_; // sorted
    bool usable_{};
};

} // namespace eawr::platform
