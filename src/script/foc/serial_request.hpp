#pragma once

// #9731: the request channel between a perception binding and a Script_ evaluator while the partitioned script service runs.
//
// A binding that may be suspended (BindingContext::serial_continuation_eligible()) opens one scope around its scoring. The
// evaluator, which refuses in the partitioned phase (PE-29), then answers nothing and raises the scope instead; the binding
// checks `raised()` after every evaluation and returns request_serial() at once, before it counts, reports, draws or stages
// anything. The scope is per thread (the partitioned phase runs one instance per worker at a time) and is only installed for an
// eligible call, so a call that cannot be suspended never writes it and the evaluator keeps its counted refusal.

namespace eawr::script::foc::detail {

class SerialRequestScope {
public:
    SerialRequestScope() noexcept : previous_(current()) { current() = this; }
    ~SerialRequestScope() { current() = previous_; }
    SerialRequestScope(const SerialRequestScope&) = delete;
    SerialRequestScope& operator=(const SerialRequestScope&) = delete;

    // The scope of the calling thread, null when no eligible call is scoring.
    [[nodiscard]] static SerialRequestScope* active() noexcept { return current(); }
    void raise() noexcept { raised_ = true; }
    [[nodiscard]] bool raised() const noexcept { return raised_; }

private:
    [[nodiscard]] static SerialRequestScope*& current() noexcept {
        static thread_local SerialRequestScope* scope = nullptr;
        return scope;
    }
    SerialRequestScope* previous_;
    bool raised_{};
};

} // namespace eawr::script::foc::detail
