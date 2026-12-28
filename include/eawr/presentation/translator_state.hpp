#pragma once
// SAC-41: what this run of the game last said about a shader translator that cannot run. Only the line is remembered, never the
// answer: each new mod setup looks again. One owner on the main thread.
#include <string>
#include <utility>

namespace eawr::presentation::shader_activation {
class TranslatorState final {
public:
    // The translator cannot run, for this reason. The same reason as the last time is not said again.
    void off(const std::string& problem) {
        if (problem == said_) return;
        said_ = problem;
        line_ = "off, " + problem + "; our own shaders draw everything they can";
    }
    // A load got what it needed: the next failure is news again.
    void worked() { said_.clear(); }
    // The line for the log, once; empty when there is nothing new.
    [[nodiscard]] std::string take_line() { return std::exchange(line_, {}); }
private:
    std::string said_, line_;
};
} // namespace eawr::presentation::shader_activation
