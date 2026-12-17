#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// The instanced group owns its asset names. compose() retains the exact
// program/newline/texture/newline/priority key, using owner-thread scratch
// so a hit does not allocate another copy of the complete shader source.
struct InstancedEmitterKeys final {
    const std::string shader;
    const std::string texture;
    const std::int32_t priority;

    static const std::string& compose(std::string& scratch, const std::string& program,
                                      const std::string& colour, const std::int32_t order) {
        scratch.clear();
        scratch.append(program).push_back('\n');
        scratch.append(colour).push_back('\n');
        scratch.append(std::to_string(order));
        return scratch;
    }

    [[nodiscard]] const std::string& compose(std::string& scratch) const {
        return compose(scratch, shader, texture, priority);
    }

    // After an exact key hit, only a different split at an embedded newline
    // could designate a different pair of assets. The priority suffix is unique.
    [[nodiscard]] bool same_split(const std::string& program) const noexcept {
        return shader.size() == program.size();
    }
};

// Instances join in resource order in the common case. Keep the draw list
// contiguous and handle re-entry at an earlier ID without shifting the list on
// every insert. Only the owner thread changes membership; the store owns each
// emitter until it leaves the group. No pointers to vector entries escape a flush.
template<class Emitter>
class InstancedEmitterList final {
    using Entry = std::pair<std::uint64_t, Emitter*>;
    std::vector<Entry> members_;
    std::map<std::uint64_t, Emitter*> earlier_;
    std::size_t holes_{};

    auto lower_bound(const std::uint64_t id) {
        return std::lower_bound(members_.begin(), members_.end(), id,
            [](const Entry& entry, const std::uint64_t key) { return entry.first < key; });
    }

    void compact() {
        if (holes_ == 0) return;
        std::erase_if(members_, [](const Entry& entry) { return entry.second == nullptr; });
        holes_ = 0;
    }

public:
    void join(const std::uint64_t id, Emitter& emitter) {
        if (members_.empty() || id > members_.back().first) {
            // Compaction can move the high end of members_ below an earlier arrival.
            if (earlier_.empty() || !earlier_.contains(id)) members_.emplace_back(id, &emitter);
            return;
        }
        auto& entry = *lower_bound(id);
        if (entry.first != id) {
            earlier_.emplace(id, &emitter);
        } else if (entry.second == nullptr) {
            entry.second = &emitter;
            --holes_;
        }
    }

    void erase(const std::uint64_t id) {
        const auto found = lower_bound(id);
        if (found == members_.end() || found->first != id) {
            earlier_.erase(id);
        } else if (found->second != nullptr) {
            found->second = nullptr;
            // Bound storage by peak membership even with repeated changes between flushes.
            ++holes_;
            if (holes_ * 2 >= members_.size()) compact();
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return members_.size() - holes_ + earlier_.size(); }

    [[nodiscard]] std::span<const Entry> ordered() {
        compact();
        if (!earlier_.empty()) {
            // Merge backward in the expanded vector. Any remaining prefix is in place.
            auto old = members_.size();
            auto out = old + earlier_.size();
            members_.resize(out);
            for (auto it = earlier_.rbegin(); it != earlier_.rend(); ++it) {
                while (old != 0 && members_[old - 1].first > it->first) members_[--out] = members_[--old];
                members_[--out] = *it;
            }
            earlier_.clear();
        }
        return members_;
    }
};

// The map owns stable emitter nodes in resource order. The registry asks about each
// emitter when selecting the stream format, preparing its bytes and submitting them.
// Index those lookups without growing storage with the lifetime resource ID counter.
template<class Emitter>
class ParticleEmitterStore final {
    using Map = std::map<std::uint64_t, Emitter>;
    using Node = typename Map::value_type;
    static constexpr std::size_t page_size = 256;
public:
    // At most 256 KiB of pointers on a 64-bit host, in 2 KiB pages as IDs arrive.
    static constexpr std::size_t slots = 32768;
    // At most another 64 KiB, allocated only when a live ID survives a wrap.
    static constexpr std::size_t older_slots = slots / 4;

    Emitter& insert(const std::uint64_t id, Emitter&& value) {
        const auto count = owners_.size();
        return index_owner(id, count, owners_.emplace_hint(owners_.end(), id, std::move(value)));
    }

    // Row-only emitters have no individual draw resources to stage. Construct
    // their engine containers once, directly in the final stable node.
    Emitter& emplace_default(const std::uint64_t id) {
        const auto count = owners_.size();
        return index_owner(id, count, owners_.try_emplace(owners_.end(), id));
    }

private:
    Emitter& index_owner(const std::uint64_t id, const std::size_t count, const typename Map::iterator found) {
        // The adapter assigns increasing IDs, including during prewarm.
        if (owners_.size() == count) return found->second; // Do not index a duplicate ID twice.
        auto& page = pages_[(id % slots) / page_size];
        if (!page) page.reset(new (std::nothrow) Node*[page_size]{});
        if (page) {
            auto& current = page[id % page_size];
            if (current != nullptr) {
                // Preserve a long-lived engine when short-lived projectiles wrap over it.
                // Keep the first displaced owner. Further collisions use the ordered map.
                if (!older_) older_.reset(new (std::nothrow) Node*[older_slots]{});
                if (older_ && !older_[id % older_slots]) older_[id % older_slots] = current;
            }
            current = &*found;
        }
        return found->second;
    }

public:
    void erase(const typename Map::iterator found) {
        const auto id = found->first;
        auto& page = pages_[(id % slots) / page_size];
        if (page) {
            auto& current = page[id % page_size];
            if (current == &*found) current = nullptr;
            if (older_) {
                auto& older = older_[id % older_slots];
                if (older == &*found) older = nullptr;
                // Four primary slots share this backup, so promote only its matching owner.
                if (!current && older && older->first % slots == id % slots)
                    current = std::exchange(older, nullptr);
            }
        }
        owners_.erase(found);
    }

    // Only the owner inserts and erases, outside worker batches. Workers can read
    // a colliding slot concurrently with another emitter's in-place restore: the
    // node's key is immutable. A miss never writes back from the worker.
    [[nodiscard]] Emitter* lookup_indexed(const std::uint64_t id) noexcept {
        const auto& page = pages_[(id % slots) / page_size];
        if (page) {
            Node* const node = page[id % page_size];
            if (node != nullptr && node->first == id) return &node->second;
        }
        if (older_) {
            Node* const node = older_[id % older_slots];
            if (node != nullptr && node->first == id) return &node->second;
        }
        return nullptr;
    }

    [[nodiscard]] Emitter* lookup(const std::uint64_t id) noexcept {
        if (auto* const indexed = lookup_indexed(id)) return indexed;
        const auto found = owners_.find(id);
        return found == owners_.end() ? nullptr : &found->second;
    }

    [[nodiscard]] auto find(const std::uint64_t id) { return owners_.find(id); }
    [[nodiscard]] Emitter& at(const std::uint64_t id) { return owners_.at(id); }
    [[nodiscard]] auto begin() const { return owners_.begin(); }
    [[nodiscard]] auto end() const { return owners_.end(); }
    [[nodiscard]] bool empty() const { return owners_.empty(); }
    [[nodiscard]] std::size_t size() const { return owners_.size(); }

private:
    Map owners_;
    std::array<std::unique_ptr<Node*[]>, slots / page_size> pages_{};
    std::unique_ptr<Node*[]> older_;
};

} // namespace eawr::presentation::godot_backend::detail
