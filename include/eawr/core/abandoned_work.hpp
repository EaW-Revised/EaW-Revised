#pragma once
// #10067: a quit must not wait for background work that is still reading from disk (a std::async future blocks in its
// destructor, and on a busy disk the menu backdrop's map load took minutes). The owner of everything that work reads is
// left alive instead, and the process is ended at the extension's shutdown while the work still runs, so nothing it
// reads is destroyed under it.
#include <atomic>
#include <memory>
#include <utility>

namespace eawr::core {

class AbandonedWork final {
public:
    // Leaves `owner` and all it holds alive for the rest of the process. Never destroys anything.
    template<class T>
    static void keep(std::unique_ptr<T>& owner) noexcept {
        if (!owner) return;
        static_cast<void>(owner.release());
        left().store(true);
    }
    // The same for shared ownership: one reference is held for the rest of the process.
    template<class T>
    static void keep(std::shared_ptr<T>&& owner) {
        if (!owner) return;
        static_cast<void>(new std::shared_ptr<T>(std::move(owner)));  // never deleted
        left().store(true);
    }
    // Work detached while everything it reads already lasts as long as the process.
    static void note() noexcept { left().store(true); }
    // Something was left alive: the process must be ended without running further destructors.
    [[nodiscard]] static bool any() noexcept { return left().load(); }

private:
    static std::atomic<bool>& left() noexcept {
        static std::atomic<bool> flag{false};
        return flag;
    }
};

} // namespace eawr::core
