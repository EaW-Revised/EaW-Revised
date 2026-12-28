#pragma once

#include "gpu_memory_ledger.hpp"
#include "texture_budget.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

[[nodiscard]] inline bool& texture_stream_enabled() {
    static bool enabled = true;
    return enabled;
}

namespace detail {

// Whether a worker completes the mip chain of a texture that is drawn already. It needs the stream's workers, and the shared pool to
// find the texture again. Without either, whoever needs the whole chain makes it before the upload.
[[nodiscard]] inline bool worker_makes_chains() { return texture_stream_enabled() && texture_sharing(); }

// Admission is a property of the unit and its images, independent of which shader draws it.
// Generated mip levels would be missing on a fresh read, so keep that whole set eager.
struct UnitTextures final {
    std::uint64_t bytes{};
    bool generated{};

    void add(const std::uint64_t size, const bool generated_levels) {
        bytes += size;
        generated |= generated_levels;
    }

    [[nodiscard]] bool stream(const bool unit, const bool resident, const bool enabled, const bool shared) const {
        return unit && resident && enabled && shared && !generated && bytes >= (std::uint64_t{1} << 20U);
    }
};

// Retry only the failed sampler, once. Never rerun earlier successful jobs or
// leave an asset in a per-frame retry loop if the source changed after loading.
template <class Result, class Retry, class Publish, class Missing>
bool deliver_streamed_texture(Result made, const Retry& retry, Publish publish, Missing missing) {
    if (!made) made = retry();
    if (!made) return missing();
    publish(std::move(*made));
    return true;
}

// The two passes borrow the same handles. Neither pass owns another reference to the texture pool.
template <class Material, class Bindings, class Bind>
void bind_streamed_samplers(const Material& solid, const Material* second, const Bindings& bindings, Bind bind) {
    for (const auto& [name, texture] : bindings) {
        bind(solid, name, texture);
        if (second) bind(*second, name, texture);
    }
}

// Makes textures on worker threads ahead of their first draw. A job is keyed by the texture's content, so one texture
// is made once however many assets ask. The frame thread requests, asks and takes; `take` never misses: it runs a job
// no worker has started on the caller and waits for one that is running.
template <class Made, class JobFunction>
class TextureStream final : private TextureBudget::OptionalTextures {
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

    struct Candidate final {
        std::uint64_t bytes{};
        Job job;
        std::set<std::uint64_t> assets;
    };
    using Batch = std::map<Key, Candidate>;
    using Inspect = std::uint64_t (*)(const Made&);

    // Reserve all distinct keys before waking a worker. Even an unwanted running
    // job can be taken over, so find() alone cannot prove that a key is new.
    bool prewarm(Batch batch, TextureBudget& budget, const std::uint64_t held, const std::uint64_t frame,
                 Inspect size, void (*release)(const Made&), std::uint64_t (*drawn_frame)()) {
        if (batch.empty() || reserved_) return false;
        std::unique_lock lock(mutex_);
        std::uint64_t bytes{};
        for (const auto& [key, candidate] : batch) {
            if (!candidate.bytes || entries_.contains(key)
                || candidate.bytes > std::numeric_limits<std::uint64_t>::max() - bytes) return false;
            bytes += candidate.bytes;
        }
        if (!budget.reserve(bytes, held, frame)) return false;
        budget_ = &budget;
        reserved_ = bytes;
        size_ = size;
        release_ = release;
        frame_ = drawn_frame;
        budget.on_pressure(*this);
        for (auto& [key, candidate] : batch) {
            optional_.insert(key);
            for (const auto asset : candidate.assets) interested_[asset].push_back(key);
            entries_.emplace(key, Entry{Found::queued, false, std::move(candidate.job), {}, false, candidate.bytes});
            queue_.push_back(key);
        }
        lock.unlock();
        wake_.notify_all();
        return true;
    }

    [[nodiscard]] bool warming() const { return !optional_.empty(); }
    bool demand(const std::uint64_t asset) {
        auto wanted = interested_.extract(asset);
        if (wanted.empty()) return false;
        for (const auto& key : wanted.mapped()) claim(key);
        return true;
    }
    void release_optional_textures() override {
        while (!optional_.empty()) {
            const Key key = *optional_.begin();
            if (auto result = discard(key)) release_(*result);
        }
    }

    // `urgent` goes ahead of the queue, also when the job already waits in it.
    void request(const Key& key, Job job, const bool urgent) {
        {
            std::lock_guard lock(mutex_);
            const auto found = entries_.find(key);
            if (found != entries_.end()) {
                claim(key);
                found->second.unwanted = false;
                if (urgent && found->second.state == Found::queued && !found->second.urgent) {
                    found->second.urgent = true;
                    queue_.push_front(key);
                }
                return;
            }
            entries_.emplace(key, Entry{Found::queued, urgent, std::move(job), {}, false});
            if (urgent) queue_.push_front(key);
            else queue_.push_back(key);
        }
        wake_.notify_one();
    }

    [[nodiscard]] Found find(const Key& key) const {
        // Keep speculative results reclaimable until the first ordinary request.
        if (optional_.contains(key)) return Found::absent;
        std::lock_guard lock(mutex_);
        const auto found = entries_.find(key);
        return found == entries_.end() || found->second.unwanted ? Found::absent : found->second.state;
    }

    // Nobody waits for this texture any more, or the shared pool got it another way. A job that has not started is
    // forgotten and a finished texture comes back for the caller to free. One being made is not waited for: it turns up in
    // take_unwanted() once it is done, unless a new request takes it over first.
    [[nodiscard]] std::optional<Made> discard(const Key& key) {
        claim(key);
        std::lock_guard lock(mutex_);
        const auto found = entries_.find(key);
        if (found == entries_.end()) return std::nullopt;
        if (found->second.state == Found::running) {
            found->second.unwanted = true;
            return std::nullopt;
        }
        settle(found->second, true);
        auto made = std::move(found->second.made);
        entries_.erase(found); // its queue rows are skipped
        return made;
    }

    // The textures that were finished after nobody wanted them, for the caller to free. Asked every frame: without one it takes
    // no lock.
    [[nodiscard]] std::vector<Made> take_unwanted() {
        if (!any_unwanted_.load(std::memory_order_acquire)) return {};
        std::lock_guard lock(mutex_);
        any_unwanted_.store(false, std::memory_order_relaxed);
        if (abandoned_) retire(std::exchange(abandoned_, 0), std::exchange(abandoned_ready_, 0), true);
        return std::exchange(unwanted_, {});
    }

    // How many jobs have finished so far (made or failed). It only grows.
    [[nodiscard]] std::uint64_t finished() const {
        std::lock_guard lock(mutex_);
        return finished_;
    }

    // The finished texture, which leaves the stream. `fallback` makes it here when nobody asked before.
    [[nodiscard]] std::optional<Made> take(const Key& key, const Job& fallback) {
        claim(key);
        std::unique_lock lock(mutex_);
        auto found = entries_.find(key);
        if (found == entries_.end()) {
            lock.unlock();
            return fallback();
        }
        if (found->second.state == Found::queued) {
            settle(found->second, false);
            Job job = std::move(found->second.job);
            entries_.erase(found); // its queue rows are skipped
            lock.unlock();
            return job();
        }
        found->second.unwanted = false;
        done_.wait(lock, [&] { return entries_.at(key).state == Found::ready; });
        settle(entries_.at(key), false);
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
        std::vector<Made> left = take_unwanted();
        if (warming()) budget_->forget(*this);
        optional_.clear();
        interested_.clear();
        for (auto& [key, entry] : entries_) {
            settle(entry, true);
            if (entry.made) left.push_back(std::move(*entry.made));
        }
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
        bool unwanted{}; // discarded while it was being made
        std::uint64_t reserved{};
    };

    // Claims belong to the render caller. The reservation follows the job
    // through a takeover or a late disposal, even after the last claim leaves.
    void claim(const Key& key) {
        if (!optional_.empty() && optional_.erase(key) && optional_.empty()) {
            interested_.clear();
            budget_->forget(*this);
        }
    }
    void retire(const std::uint64_t bytes, const std::uint64_t ready, const bool released) {
        budget_->unreserve(bytes, ready, released && ready ? std::optional{frame_()} : std::nullopt);
        reserved_ -= bytes;
    }
    void settle(const Entry& entry, const bool released) {
        if (entry.reserved) retire(entry.reserved, entry.made ? size_(*entry.made) : 0, released);
    }
    std::set<Key> optional_;
    std::map<std::uint64_t, std::vector<Key>> interested_;
    TextureBudget* budget_{};
    Inspect size_{};
    void (*release_)(const Made&){};
    std::uint64_t (*frame_)(){};
    std::uint64_t reserved_{}, abandoned_{}, abandoned_ready_{};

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
                const auto bytes = entry->second.reserved;
                const auto ready = bytes && made ? size_(*made) : 0;
                if (ready) budget_->made(ready);
                if (entry->second.unwanted) {
                    abandoned_ += bytes;
                    abandoned_ready_ += ready;
                    if (made) unwanted_.push_back(std::move(*made));
                    if (made || bytes) any_unwanted_.store(true, std::memory_order_release);
                    entries_.erase(entry);
                } else {
                    entry->second.made = std::move(made);
                    entry->second.state = Found::ready;
                }
            }
            ++finished_;
            done_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::map<Key, Entry> entries_;
    std::deque<Key> queue_;
    std::vector<Made> unwanted_;
    std::atomic<bool> any_unwanted_{}; // set under the lock, with the list
    std::vector<std::thread> workers_;
    std::uint64_t finished_{};
    bool stopping_{};
};

// How many waiting assets each texture still has. The renderer asks the stream for a texture on behalf of assets; when the
// last of them is released, evicted or served, nobody would ever take the result.
class TextureWaiters final {
public:
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    void add(const Key& key) { ++count_[key]; }
    [[nodiscard]] bool last(const Key& key) { // one waiter leaves; true when it was the last one
        const auto found = count_.find(key);
        if (found == count_.end() || --found->second != 0) return false;
        count_.erase(found);
        return true;
    }
    [[nodiscard]] bool empty() const noexcept { return count_.empty(); }

private:
    std::map<Key, std::size_t> count_;
};

// The textures in the shared pool that are drawn with their authored levels while a worker makes the smaller ones
// (assets::Source::chain_wanted). The finished texture replaces the contents under the same handle, so nothing waits for it.
class WantedChains final {
public:
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    // The stream's key of the job for `texture`: not the texture's own, which the pool already has.
    [[nodiscard]] static Key job(const Key& texture) noexcept { return {texture.first, ~texture.second}; }
    [[nodiscard]] bool start(const Key& texture) { return waiting_.insert(texture).second; } // false: already under way
    [[nodiscard]] bool drop(const Key& texture) { return waiting_.erase(texture) != 0; }     // the texture left the pool
    // The textures whose job `done(job key)` reports finished. They leave the list.
    template <class Done>
    [[nodiscard]] std::vector<Key> take(const Done& done) {
        std::vector<Key> ready;
        std::erase_if(waiting_, [&](const Key& texture) {
            if (!done(job(texture))) return false;
            ready.push_back(texture);
            return true;
        });
        return ready;
    }
    [[nodiscard]] bool empty() const noexcept { return waiting_.empty(); }

private:
    std::set<Key> waiting_;
};

// Whether a drawn surface hangs on a bone that turns toward the camera, or below one. The turn comes after the pose and swings
// everything below the bone about it, so the pose does not say where such a piece is: its textures are not left to the stream.
template <class Model>
[[nodiscard]] bool turns_with_camera(const Model& model) {
    const auto turns = [&](std::int64_t bone) {
        for (std::size_t step = 0; bone >= 0 && bone < static_cast<std::int64_t>(model.bones.size()) && step < model.bones.size(); ++step) {
            const auto& at = model.bones[static_cast<std::size_t>(bone)];
            if ((at.billboard & 15U) != 0) return true;
            bone = at.parent;
        }
        return false;
    };
    for (const auto& mesh : model.meshes) {
        if (!mesh.visible) continue;
        for (const auto& surface : mesh.submeshes) {
            if (surface.skin_bones.empty() ? turns(mesh.bone)
                    : std::any_of(surface.skin_bones.begin(), surface.skin_bones.end(), turns)) return true;
        }
    }
    return false;
}

// How soon a drawn piece needs the textures its asset still waits for. `now` holds the frame up until they are made.
enum class TextureNeed : std::uint8_t { later, soon, now };

// Whether a shader leaves out texels of a surface by the texture's alpha. Our own effects and the translated ones come out of the
// same upload, so the text that is compiled decides, not where it came from.
[[nodiscard]] inline bool cuts_holes(const std::string_view shader) noexcept {
    return shader.find("ALPHA_SCISSOR") != std::string_view::npos || shader.find("discard;") != std::string_view::npos;
}

// What a piece is now. Whether a group of equal pieces draws it or its own instance makes no difference: its place and its
// shadow are the same.
struct PieceNow final {
    bool shown{true};     // not hidden, whatever hides it
    bool may_cast{true};  // the asset's and the scene's permission
    float opacity{1.0F};
    bool cutout{};        // cuts_holes() of the material it is drawn with

    [[nodiscard]] bool visible() const noexcept { return shown && opacity > 0.0F; }
    [[nodiscard]] bool casts() const noexcept { return visible() && may_cast && opacity >= 1.0F; } // a fading piece has no shadow
};

// The place of a piece whose asset waits for its textures, checked where the piece is really drawn: a bone moves it away from
// the bounds of its mesh, and its shadow can reach the view although the piece itself does not. Both cost work per bone, so
// they are kept and checked only while the asset waits; an asset that has its textures leaves nothing behind here.
template <class Box>
class StreamedPlaces final {
public:
    // A surface: the box of the vertices each of its bones moves. A vertex between two bones lies between their two places,
    // so the bones of one surface share one box around all of them.
    static constexpr std::uint32_t no_bone = std::numeric_limits<std::uint32_t>::max();
    // Never empty.
    using Surface = std::vector<std::pair<std::uint32_t, Box>>;
    using Shape = std::vector<Surface>;

    void wait(const std::uint64_t asset, Shape shape) { shapes_.insert_or_assign(asset, std::move(shape)); }
    void ready(const std::uint64_t asset) { shapes_.erase(asset); }
    [[nodiscard]] std::size_t waiting() const noexcept { return shapes_.size(); }
    [[nodiscard]] std::uint64_t checks() const noexcept { return checks_; }

    // `place(bone, box)` gives the world box. `seen(centre, radius, with shadow)` asks the view, `close_by` the wider one.
    // A solid caster has the right shadow without its texture, so the frame does not wait for one that is out of view itself.
    template <class Place, class Seen, class CloseBy>
    [[nodiscard]] TextureNeed need(const std::uint64_t asset, const PieceNow& piece, const Place& place,
        const Seen& seen, const CloseBy& close_by) {
        const auto found = shapes_.find(asset);
        if (found == shapes_.end() || !piece.visible()) return TextureNeed::later;
        const Shape& shape = found->second;
        if (shape.empty()) return TextureNeed::now; // its place is not known
        auto result = TextureNeed::later;
        for (const Surface& surface : shape) {
            Box all = place(surface.front().first, surface.front().second);
            for (const auto& [bone, box] : std::span(surface).subspan(1)) all = all.merge(place(bone, box));
            checks_ += surface.size();
            const auto middle = all.position + all.size * 0.5F;
            const std::array<float, 3> centre{static_cast<float>(middle.x), static_cast<float>(middle.y), static_cast<float>(middle.z)};
            const float radius = static_cast<float>(all.size.length()) * 0.5F;
            if (seen(centre, radius, false)) return TextureNeed::now;
            if (piece.casts() && seen(centre, radius, true)) {
                if (piece.cutout) return TextureNeed::now;
                result = TextureNeed::soon;
            } else if (close_by(centre, radius)) result = TextureNeed::soon;
        }
        return result;
    }

private:
    std::map<std::uint64_t, Shape> shapes_;
    std::uint64_t checks_{};
};

// Whether a frame has to look at the assets that wait for their textures. An asset can only become ready after a texture
// arrived (a job finished, or the shared pool gained one) or after it started to wait, and one in the view is served at
// once. A frame with none of these finds what the last pass left, so it skips the pass; a big battle keeps hundreds of
// assets waiting that nothing draws. Ask before the pass: what arrives during it counts for the next frame.
class PendingTextureGate final {
public:
    void note() noexcept { ++noted_; } // the pool gained a texture, or an asset started to wait
    [[nodiscard]] bool due(const std::uint64_t finished, const bool in_view) noexcept {
        if (!in_view && finished == passed_finished_ && noted_ == passed_noted_) return false;
        passed_finished_ = finished;
        passed_noted_ = noted_;
        return true;
    }

private:
    std::uint64_t noted_{1}, passed_noted_{}, passed_finished_{};
};

} // namespace detail
} // namespace eawr::presentation::godot_backend
