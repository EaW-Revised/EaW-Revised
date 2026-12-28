#pragma once

// One file this process creates or opens for itself alone. Creating refuses a name that is taken, a link included; opening
// refuses a link and anything that is not a plain file. The lock ends with the process. Paths are UTF-8.

#include <cstdint>
#include <string>

namespace eawr::platform {

class ExclusiveFile final {
public:
    enum class State : std::uint8_t { held, busy, absent, refused };
    [[nodiscard]] static ExclusiveFile create(const std::string& path);
    [[nodiscard]] static ExclusiveFile open(const std::string& path, bool create_if_missing = false);
    ExclusiveFile(ExclusiveFile&& other) noexcept;
    ExclusiveFile& operator=(ExclusiveFile&&) = delete;
    ExclusiveFile(const ExclusiveFile&) = delete;
    ExclusiveFile& operator=(const ExclusiveFile&) = delete;
    ~ExclusiveFile();

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool held() const noexcept { return state_ == State::held; }
    [[nodiscard]] bool write_byte();
    // Deletes the file this object holds and lets go of it.
    void remove() noexcept;

private:
    ExclusiveFile(std::string path, State state, std::intptr_t handle);
    void close() noexcept;
    std::string path_;
    State state_{State::refused};
    std::intptr_t handle_{-1};
};

// Sixteen random hexadecimal digits, for a name nobody else uses.
[[nodiscard]] std::string random_name_part();

// `path` itself, not what it points at.
[[nodiscard]] bool plain_directory(const std::string& path);
[[nodiscard]] bool plain_file(const std::string& path);

} // namespace eawr::platform
