#pragma once
// Publishes load notes off the calling thread. The chain fingerprint in the notes' header needs a walk of every mod and game
// folder, which can take many seconds on a large mod, so a worker computes it and writes the files once it is known.
#include "eawr/platform/load_notes.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace eawr::platform {

class LoadNoteWriter final {
public:
    using Fingerprint = std::function<std::string()>;
    // Starts the worker at once. `fingerprint` runs on it, once; it must not read anything that can end before the process
    // does (a quit may leave it running). One that throws counts as an unavailable (empty) fingerprint.
    explicit LoadNoteWriter(Fingerprint fingerprint);
    ~LoadNoteWriter();  // finish() without a wait
    LoadNoteWriter(const LoadNoteWriter&) = delete;
    LoadNoteWriter& operator=(const LoadNoteWriter&) = delete;

    // Hands over the complete notes so far and returns without waiting. The header's fingerprint is filled in by the worker.
    // Notes not yet written are replaced: each call carries the whole session's list. Dropped after finish().
    void publish(std::filesystem::path user_data, core::LoadNoteHeader header, std::vector<core::LoadNote> notes);

    // The results of the writes finished since the last call.
    [[nodiscard]] std::vector<PublishReport> take_reports();
    // How long the fingerprint took, once it is known.
    [[nodiscard]] std::optional<std::chrono::milliseconds> fingerprint_time() const;

    // Ends the worker, waiting at most `wait`. When the fingerprint is still not known then, the notes are written here
    // without one (readers treat that report as unverified) and the worker is left running: returns false, and the
    // caller must let the process end without unloading the code it runs (core::AbandonedWork).
    bool finish(std::chrono::milliseconds wait);

private:
    struct State;
    std::shared_ptr<State> state_;  // shared with the worker, which can outlive this object
    std::thread worker_;
};

} // namespace eawr::platform
