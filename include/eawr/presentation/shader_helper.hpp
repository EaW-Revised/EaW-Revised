#pragma once
// The client of the shader translator's own process (docs/behaviour/shader-helper.md). The game never loads the translator
// libraries: a small program of ours loads them, translates one stage at a time and hands the bytes back.
#include "eawr/presentation/shader_stage.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace eawr::presentation::shader_runtime {
struct HelperSettings {
    // Full paths, only handed to the system and the helper; this side opens only the program, and only for `role_build`.
    std::wstring program; // the helper's executable
    std::wstring package; // the translator package, which the helper verifies and loads itself
    // Not empty: `program` is EAWR.exe, which becomes the helper when it is asked to (SHP-10). It is started only when the file
    // itself says that it belongs to the build with this identity (core::build_identity).
    std::string role_build{};
    std::chrono::milliseconds time_limit{20000}; // for the start and for each stage
    std::size_t memory_bytes{1024U * 1024U * 1024U};
    // How many effects one helper serves at most; 0 means every effect of one layer.
    std::size_t effects_per_helper{0};
    // After this many failures without a translated stage in between the helper counts as absent for the rest of the load.
    std::size_t failures_in_a_row{3};
};
// One owner on one thread; busy() may be read from any thread. The helper starts with the first stage that has to be
// translated, never before.
class Helper final : public RemoteTranslator {
public:
    explicit Helper(HelperSettings settings);
    ~Helper() override;
    Helper(const Helper&) = delete;
    Helper& operator=(const Helper&) = delete;
    // The answer is copied out of the shared memory before it is checked, and checked like a stored result.
    [[nodiscard]] StageResult translate(const assets::EffectProgram& program, const PreparedStageRequest& asked,
                                        const std::atomic<bool>* cancelled = nullptr) override;
    // Called before each effect with the layer its file comes from (the stock game, one mod or submod). Another layer gets a
    // new helper: the effects of one mod come from the same hand, those of two mods do not.
    void next_effect(std::string_view layer);
    // True once after a stage that stopped the helper or got an answer that is not valid. Running over the time limit is none.
    [[nodiscard]] bool take_failure() noexcept;
    // One line about the last start or failure, empty when there is nothing new. No text of a mod or the compiler.
    [[nodiscard]] std::string take_note();
    [[nodiscard]] std::size_t starts() const noexcept;
    // Whether the helper program runs right now. Only the thread that translates may ask.
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] bool busy() const noexcept;
    // True when the first helper of this load was needed and did not get ready: the translator cannot run, take_note() says why.
    // A helper lost after that does not count. Only the thread that translates may ask.
    [[nodiscard]] bool cannot_run() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace eawr::presentation::shader_runtime
