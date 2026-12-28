#include "eawr/platform/load_note_writer.hpp"

#include <condition_variable>
#include <mutex>
#include <utility>

namespace eawr::platform {
namespace {
struct Pending {
    std::filesystem::path user_data;
    core::LoadNoteHeader header;
    std::vector<core::LoadNote> notes;
};
} // namespace

struct LoadNoteWriter::State {
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::optional<Pending> pending;
    std::vector<PublishReport> reports;
    std::optional<std::chrono::milliseconds> fingerprint_time;
    bool closed = false;     // no more notes come; the worker ends when nothing is pending
    bool done = false;       // the worker has returned from its last write

    void run(const Fingerprint& fingerprint) {
        const auto start = std::chrono::steady_clock::now();
        std::string value;
        try { value = fingerprint(); } catch (...) { value.clear(); }
        std::unique_lock lock(mutex);
        fingerprint_time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        for (;;) {
            changed.wait(lock, [&] { return pending || closed; });
            if (!pending) break;
            auto work = std::move(*pending);
            pending.reset();
            lock.unlock();
            work.header.chain_fingerprint = value;
            PublishReport report;
            try { report = write_load_notes(work.user_data, work.header, work.notes); }
            catch (const std::exception& error) { report.failure = PublishIssue{"", error.what()}; }
            lock.lock();
            reports.push_back(std::move(report));
        }
        done = true;
        changed.notify_all();
    }
};

LoadNoteWriter::LoadNoteWriter(Fingerprint fingerprint) : state_(std::make_shared<State>()) {
    worker_ = std::thread([state = state_, fingerprint = std::move(fingerprint)] { state->run(fingerprint); });
}

LoadNoteWriter::~LoadNoteWriter() { finish(std::chrono::milliseconds{0}); }

void LoadNoteWriter::publish(std::filesystem::path user_data, core::LoadNoteHeader header, std::vector<core::LoadNote> notes) {
    {
        const std::lock_guard lock(state_->mutex);
        if (state_->closed) return;
        state_->pending = Pending{std::move(user_data), std::move(header), std::move(notes)};
    }
    state_->changed.notify_all();
}

std::vector<PublishReport> LoadNoteWriter::take_reports() {
    const std::lock_guard lock(state_->mutex);
    return std::exchange(state_->reports, {});
}

std::optional<std::chrono::milliseconds> LoadNoteWriter::fingerprint_time() const {
    const std::lock_guard lock(state_->mutex);
    return state_->fingerprint_time;
}

bool LoadNoteWriter::finish(const std::chrono::milliseconds wait) {
    if (!worker_.joinable()) return true;
    std::unique_lock lock(state_->mutex);
    state_->closed = true;
    state_->changed.notify_all();
    if (state_->changed.wait_for(lock, wait, [&] { return state_->done; })) {
        lock.unlock();
        worker_.join();
        return true;
    }
    // Taken under the lock, so the worker finds nothing pending and never writes over this copy.
    auto left = std::exchange(state_->pending, std::nullopt);
    lock.unlock();
    worker_.detach();
    if (left) {
        auto report = write_load_notes(left->user_data, left->header, left->notes);
        lock.lock();
        state_->reports.push_back(std::move(report));
    }
    return false;
}

} // namespace eawr::platform
