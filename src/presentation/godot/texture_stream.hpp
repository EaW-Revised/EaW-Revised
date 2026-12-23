#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// Makes textures on worker threads ahead of their first draw. A job is keyed by the texture's content, so one texture
// is made once however many assets ask. The frame thread requests, asks and takes; `take` never misses: it runs a job
// no worker has started on the caller and waits for one that is running.
template <class Made, class JobFunction>
class TextureStream final {
public:
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    using Job = JobFunction; // callable returning std::optional<Made>, empty-constructible
    enum class Found : std::uint8_t { ready, queued, running, absent };

    explicit TextureStream(const std::size_t threads = 2) {
        for (std::size_t index = 0; index < threads; ++index) workers_.emplace_back([this] { run(); });
    }
    ~TextureStream() { stop(); }
    TextureStream(const TextureStream&) = delete;
    TextureStream& operator=(const TextureStream&) = delete;

    // `urgent` goes ahead of the queue, also when the job already waits in it.
    void request(const Key& key, Job job, const bool urgent) {
        {
            std::lock_guard lock(mutex_);
            const auto found = entries_.find(key);
            if (found != entries_.end()) {
                if (urgent && found->second.state == Found::queued && !found->second.urgent) {
                    found->second.urgent = true;
                    queue_.push_front(key);
                }
                return;
            }
            entries_.emplace(key, Entry{Found::queued, urgent, std::move(job), {}});
            if (urgent) queue_.push_front(key);
            else queue_.push_back(key);
        }
        wake_.notify_one();
    }

    [[nodiscard]] Found find(const Key& key) const {
        std::lock_guard lock(mutex_);
        const auto found = entries_.find(key);
        return found == entries_.end() ? Found::absent : found->second.state;
    }

    // The finished texture, which leaves the stream. `fallback` makes it here when nobody asked before.
    [[nodiscard]] std::optional<Made> take(const Key& key, const Job& fallback) {
        std::unique_lock lock(mutex_);
        auto found = entries_.find(key);
        if (found == entries_.end()) {
            lock.unlock();
            return fallback();
        }
        if (found->second.state == Found::queued) {
            Job job = std::move(found->second.job);
            entries_.erase(found); // its queue rows are skipped
            lock.unlock();
            return job();
        }
        done_.wait(lock, [&] { return entries_.at(key).state == Found::ready; });
        auto made = std::move(entries_.at(key).made);
        entries_.erase(key);
        return made;
    }

    // Joins the workers and hands back what nobody took, for the caller to free.
    std::vector<Made> stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (auto& worker : workers_) worker.join();
        workers_.clear();
        std::vector<Made> left;
        for (auto& [key, entry] : entries_) if (entry.made) left.push_back(std::move(*entry.made));
        entries_.clear();
        queue_.clear();
        return left;
    }

private:
    struct Entry final {
        Found state{Found::queued};
        bool urgent{};
        Job job;
        std::optional<Made> made;
    };

    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            const Key key = queue_.front();
            queue_.pop_front();
            const auto found = entries_.find(key);
            if (found == entries_.end() || found->second.state != Found::queued) continue;
            found->second.state = Found::running;
            Job job = std::move(found->second.job);
            lock.unlock();
            std::optional<Made> made;
            try { made = job(); } catch (...) {} // taken as a failed read
            lock.lock();
            if (const auto entry = entries_.find(key); entry != entries_.end()) {
                entry->second.made = std::move(made);
                entry->second.state = Found::ready;
            }
            done_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::map<Key, Entry> entries_;
    std::deque<Key> queue_;
    std::vector<std::thread> workers_;
    bool stopping_{};
};

} // namespace eawr::presentation::godot_backend::detail
