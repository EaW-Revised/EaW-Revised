#pragma once
// Starts a Windows helper with one shared memory block and two events. Shaders and films run at low integrity.
// The crash writer needs the viewer's rights and has a 512 MiB limit. All three share the same two places
// for starts in progress (docs/behaviour/shader-helper.md).
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::shader_runtime::helper {
class OwnedHandle final {
public:
    OwnedHandle() = default;
    explicit OwnedHandle(void* const value) : value_(value) {}
    ~OwnedHandle() { reset(); }
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    OwnedHandle(OwnedHandle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    OwnedHandle& operator=(OwnedHandle&& other) noexcept {
        if (this != &other) reset(std::exchange(other.value_, nullptr));
        return *this;
    }
    void reset(void* value = nullptr) noexcept;
    [[nodiscard]] void* get() const noexcept { return value_; }
    [[nodiscard]] void** out() noexcept { reset(); return &value_; }
    explicit operator bool() const noexcept;
private:
    void* value_{};
};

struct ChildPlan {
    std::wstring program;    // the full path of the program
    // Not empty: `program` is EAWR.exe, which becomes a helper when it is asked to (SHP-10). It is started only when the file itself
    // says that it belongs to the build with this label.
    std::string role_build;
    std::wstring_view role;  // role_shader, role_film or role_crash; text that lives as long as the program
    std::wstring argument;   // the last argument: the package folder, film library or crash marker
    std::uint64_t shared_bytes{};
    std::size_t memory_bytes{};
    std::vector<std::byte> head;                        // the first bytes of the shared memory
    std::shared_ptr<const std::vector<std::byte>> body; // what follows them, if anything
};

// A running helper and what it shares with this process. It ends with this object.
struct Child {
    Child() = default;
    ~Child() { stop(); }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    // The job is ended and, when its handle closes, killed again, so the helper is gone regardless. Waits only briefly to reap it: a
    // Skip runs this on the frame thread, and it must not stand there for seconds.
    void stop() noexcept;
    [[nodiscard]] bool running() const noexcept;

    OwnedHandle mapping, request, response, job, process;
    void* shared{};
};

struct ChildStart {
    // no_module and no_thread: nothing was started, because this side could not prepare it. busy: nothing was started, because the
    // system still holds `most_starts` earlier starts that were given up.
    enum class Outcome { started, missing, other_build, failed, timed_out, cancelled, busy, no_module, no_thread } outcome{Outcome::failed};
    const char* step{""};    // failed: which step
    unsigned long code{};    // failed and no_module: the Windows error
    std::chrono::steady_clock::duration took{};
};
// Starts the helper on a thread of its own and waits for it only up to `limit`, so the caller never stands in the start call, which
// the system may hold for a while. A start that does not come back in time (or is cancelled) is left to finish on its own and ends
// any helper it creates late; it touches nothing of the caller's. Only `started` fills `child`.
// A start that the system never lets go keeps a thread and its shared memory. So this process has at most `most_starts` starts under way,
// whoever asked for them and also when they were given up: one more waits for a free place within its limit, and is refused at once
// when every place is held by a start that was given up. A cancelled caller starts nothing.
inline constexpr int most_starts = 2;
[[nodiscard]] ChildStart start_child(const ChildPlan& plan, std::chrono::milliseconds limit, const std::atomic<bool>* cancelled, Child& child);
// How many starts are under way now, given up or not.
[[nodiscard]] int starts_under_way() noexcept;
} // namespace eawr::presentation::shader_runtime::helper
