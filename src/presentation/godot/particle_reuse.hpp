#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// Worker preparations can be superseded before the caller commits. Keep packing into
// the opposite slot until that commit, so a discarded build cannot suppress an upload.
class ParticleRegionCache final {
public:
    [[nodiscard]] std::size_t pending() const noexcept { return committed_ ^ 1U; }
    template<class Buffers>
    [[nodiscard]] bool changed(const Buffers& buffers, const std::uint8_t* data,
                               const std::size_t vertices, const std::size_t stride) const {
        return vertices_ != vertices || vertices == 0
            || std::memcmp(buffers[committed_].ptr(), data, vertices * stride) != 0;
    }
    void commit(const std::size_t vertices) noexcept {
        committed_ = pending();
        vertices_ = vertices;
    }
    void reset() noexcept { vertices_ = 0; }
private:
    std::size_t committed_{};
    std::size_t vertices_{};
};

struct ParticleResidencyPolicy final {
    // An emitter whose draw order never depends on resource identity gets its material, mesh and instance with
    // its first geometry. Many effects end out of view without any. Opaque draws may sort by resource identity,
    // and a fog consumer is registered per material, so both keep creating them at spawn.
    [[nodiscard]] static constexpr bool defer_draw(const bool opaque, const bool fog) noexcept {
        return !opaque && !fog;
    }
    [[nodiscard]] static constexpr bool keep_identity(const bool terminal, const bool opaque,
        const bool fog = false) noexcept {
        return !terminal && (opaque || fog);
    }
    [[nodiscard]] static constexpr std::size_t live_rids(const std::size_t active, const std::size_t pooled,
        const std::size_t retained, const std::size_t shared) noexcept { return (active + pooled + retained) * 3 + shared; }
};

// Reuse only identical material state. Geometry and per-effect simulation state
// are deliberately absent: a new owner uploads its own stream before visibility.
struct ParticleReusePolicy final {
    std::string texture, normal, program;
    std::int32_t priority{};
    friend bool operator==(const ParticleReusePolicy&, const ParticleReusePolicy&) = default;
};

// Resource-failure policy only. It never gates CPU emission or RNG. The first
// failed attempt requests a diagnostic; further failures back off to 120 frames.
class ParticleRestoreRetry final {
public:
    [[nodiscard]] bool admits(const std::uint64_t frame) const noexcept { return frame >= next_; }
    [[nodiscard]] bool failed(const std::uint64_t frame) noexcept {
        const bool first = !reported_;
        reported_ = true;
        next_ = frame > std::numeric_limits<std::uint64_t>::max() - delay_
            ? std::numeric_limits<std::uint64_t>::max() : frame + delay_;
        delay_ = std::min<std::uint64_t>(delay_ * 2, 120);
        return first;
    }
    void succeeded() noexcept { next_ = 0; delay_ = 1; reported_ = false; }
private:
    std::uint64_t next_{}, delay_{1};
    bool reported_{};
};

// The acquisition entry points count unconditionally. Scope identifies restore
// work even if a future implementation accidentally reintroduces an acquisition.
class ParticleAssetWork final {
public:
    class RestoreScope final {
    public:
        explicit RestoreScope(ParticleAssetWork& work) : work_(work) { ++work_.restore_depth_; }
        ~RestoreScope() { --work_.restore_depth_; }
        RestoreScope(const RestoreScope&) = delete;
        RestoreScope& operator=(const RestoreScope&) = delete;
    private:
        ParticleAssetWork& work_;
    };
    [[nodiscard]] RestoreScope restoring() { return RestoreScope{*this}; }
    void acquired() noexcept { ++total_; if (restore_depth_ != 0) ++restores_; }
    [[nodiscard]] std::uint64_t total() const noexcept { return total_; }
    [[nodiscard]] std::uint64_t restores() const noexcept { return restores_; }
private:
    std::size_t restore_depth_{};
    std::uint64_t total_{}, restores_{};
};

// Saturation makes oversized authored resources fail cache admission; it never
// restricts an emitter's live geometry or changes authored particle capacity.
[[nodiscard]] inline std::uint64_t particle_reuse_charge(const std::uint64_t vertices,
    const std::uint64_t vertex_stride, const std::uint64_t attribute_stride,
    const std::uint64_t indices, const std::uint64_t index_stride,
    const std::uint64_t colour_texture, const std::uint64_t normal_texture) noexcept {
    constexpr auto limit = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t bytes{};
    const auto add = [&](const std::uint64_t count, const std::uint64_t stride) {
        if (stride != 0 && count > (limit - bytes) / stride) return false;
        bytes += count * stride;
        return true;
    };
    if (!add(vertices, vertex_stride) || !add(vertices, attribute_stride)
        || !add(indices, index_stride) || !add(1, colour_texture) || !add(1, normal_texture)) return limit;
    return bytes;
}

struct ParticleReusePolicyHash final {
    [[nodiscard]] std::size_t operator()(const ParticleReusePolicy& p) const noexcept {
        std::size_t h = std::hash<std::string>{}(p.texture);
        const auto mix = [&](const std::size_t v) noexcept {
            h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6U) + (h >> 2U);
        };
        mix(std::hash<std::string>{}(p.normal));
        mix(std::hash<std::string>{}(p.program));
        mix(static_cast<std::size_t>(p.priority));
        return h;
    }
};

// Retired resources only. Refusal leaves ownership with the caller, which
// uses the ordinary destruction path; there are no deferred-free queues.
template<class Value>
class ParticleReuseCache final {
public:
    static constexpr std::size_t max_emitters = 8192;
    static constexpr std::uint64_t max_bytes = 32U * 1024U * 1024U;

    [[nodiscard]] bool retain(ParticleReusePolicy policy, const std::uint64_t bytes, Value& value,
        const std::uint64_t frame) {
        if (entries_.size() >= max_emitters || bytes > max_bytes - bytes_) {
            ++refusals_;
            return false;
        }
        auto& bucket = by_policy_[policy];
        entries_.push_back({std::move(policy), bytes, std::move(value), frame, {}});
        auto entry_it = std::prev(entries_.end());
        bucket.push_back(entry_it);
        entry_it->bucket_it = std::prev(bucket.end());
        bytes_ += bytes;
        peak_bytes_ = std::max(peak_bytes_, bytes_);
        peak_emitters_ = std::max(peak_emitters_, entries_.size());
        return true;
    }

    [[nodiscard]] std::optional<Value> take(const ParticleReusePolicy& policy) {
        return take(policy, [](const Value&) { return true; });
    }

    // The oldest match whose surface fits the new stream, otherwise the oldest match.
    template<class Fits>
    [[nodiscard]] std::optional<Value> take(const ParticleReusePolicy& policy, const Fits& fits) {
        const auto map_it = by_policy_.find(policy);
        if (map_it == by_policy_.end() || map_it->second.empty()) {
            ++misses_;
            return std::nullopt;
        }
        auto& bucket = map_it->second;
        auto chosen = bucket.begin();
        for (auto it = bucket.begin(); it != bucket.end(); ++it) {
            if (fits((*it)->value)) {
                chosen = it;
                break;
            }
        }
        const auto entry_it = *chosen;
        std::optional<Value> result(std::move(entry_it->value));
        bytes_ -= entry_it->bytes;
        bucket.erase(chosen);
        if (bucket.empty()) by_policy_.erase(map_it);
        entries_.erase(entry_it);
        ++hits_;
        return result;
    }

    template<class Release>
    void expire(const std::uint64_t frame, Release&& release) {
        // Residency policy only: two seconds at 60 Hz, with a bounded retirement
        // burst. Authored emission clocks and live geometry never use this age.
        constexpr std::uint64_t cold_frames = 120;
        constexpr std::size_t retirement_budget = 8;
        for (std::size_t retired = 0; retired < retirement_budget && !entries_.empty(); ++retired) {
            auto& entry = entries_.front();
            if (frame < entry.frame || frame - entry.frame < cold_frames) break;
            if (const auto map_it = by_policy_.find(entry.policy); map_it != by_policy_.end()) {
                map_it->second.erase(entry.bucket_it);
                if (map_it->second.empty()) by_policy_.erase(map_it);
            }
            release(entry.value);
            bytes_ -= entry.bytes;
            entries_.pop_front();
        }
    }

    template<class Visit>
    void for_each(const Visit& visit) {
        for (auto& entry : entries_) visit(entry.value);
    }

    template<class Release>
    void drain(Release&& release) {
        by_policy_.clear();
        for (auto& entry : entries_) release(entry.value);
        entries_.clear();
        bytes_ = 0;
    }

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] std::uint64_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::size_t peak_emitters() const noexcept { return peak_emitters_; }
    [[nodiscard]] std::uint64_t peak_bytes() const noexcept { return peak_bytes_; }
    [[nodiscard]] std::uint64_t hits() const noexcept { return hits_; }
    [[nodiscard]] std::uint64_t misses() const noexcept { return misses_; }
    [[nodiscard]] std::uint64_t refusals() const noexcept { return refusals_; }

private:
    struct Entry;
    using EntryList = std::list<Entry>;
    using BucketList = std::list<typename EntryList::iterator>;
    struct Entry final {
        ParticleReusePolicy policy;
        std::uint64_t bytes;
        Value value;
        std::uint64_t frame;
        typename BucketList::iterator bucket_it;
    };
    EntryList entries_;
    std::unordered_map<ParticleReusePolicy, BucketList, ParticleReusePolicyHash> by_policy_;
    std::uint64_t bytes_{}, peak_bytes_{}, hits_{}, misses_{}, refusals_{};
    std::size_t peak_emitters_{};
};

} // namespace eawr::presentation::godot_backend::detail
