#pragma once

#include "eawr/presentation/renderer.hpp"
#include "eawr/sim/snapshot.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// #888: the renderer's per-frame submission work, kept between frames so a
// frame pays only for what changed. Godot-free, so the root tests count it.
struct PlannedPiece final {
    std::uint32_t source{}; // index into the snapshot's instances
    RenderPass pass{RenderPass::post};
    bool uploaded{};        // the asset is uploaded; a missing one is routed as post and skipped
};

// Work counters of the submissions so far: deterministic, never wall-clock.
struct SubmitWork final {
    std::uint64_t submits{};
    std::uint64_t pieces{};
    std::uint64_t orders_built{};   // the pass order was rebuilt (the piece list or the uploads changed)
    std::uint64_t order_sorts{};    // pass buckets that needed an entity sort while rebuilding
    std::uint64_t transforms_sent{}; // instance transforms handed to the engine
    std::uint64_t billboard_refreshes{};
    std::uint64_t sweeps{};         // scans of the live instances for pieces that left the snapshot
};

// The same order as order_pass_submissions (pass priority, then EntityId,
// stable), built in linear time: a stable split into the four pass buckets,
// then an entity sort only in a bucket that is not already in entity order.
// Returns the buckets that needed that sort.
inline std::size_t order_planned_pieces(std::span<const sim::RenderInstance> instances,
                                        std::vector<PlannedPiece>& pieces, std::vector<PlannedPiece>& scratch) {
    constexpr auto bucket_of = [](const RenderPass pass) -> std::size_t {
        switch (render_pass_priority(pass)) {
        case -16: return 0;
        case -8: return 1;
        case 0: return 2;
        default: return 3;
        }
    };
    std::array<std::size_t, 5> starts{};
    for (const PlannedPiece& piece : pieces) ++starts[bucket_of(piece.pass) + 1];
    for (std::size_t bucket = 1; bucket < starts.size(); ++bucket) starts[bucket] += starts[bucket - 1];
    scratch.resize(pieces.size());
    std::array<std::size_t, 4> next{starts[0], starts[1], starts[2], starts[3]};
    for (const PlannedPiece& piece : pieces) scratch[next[bucket_of(piece.pass)]++] = piece;
    pieces.swap(scratch);
    const auto by_entity = [instances](const PlannedPiece& left, const PlannedPiece& right) {
        return instances[left.source].entity_id < instances[right.source].entity_id;
    };
    std::size_t sorts{};
    for (std::size_t bucket = 0; bucket < 4; ++bucket) {
        const auto first = pieces.begin() + static_cast<std::ptrdiff_t>(starts[bucket]);
        const auto last = pieces.begin() + static_cast<std::ptrdiff_t>(starts[bucket + 1]);
        if (std::is_sorted(first, last, by_entity)) continue;
        std::stable_sort(first, last, by_entity);
        ++sorts;
    }
    return sorts;
}

// An uploaded resource without a resident mesh still participates in pass
// ordering. Only drawable resources contribute evidence or reach the engine.
template <typename Resource>
struct SubmissionBinding final {
    Resource* drawable{};
    std::optional<RenderPass> pass;
};

// The pass order of the last snapshot, reused while its (entity, asset)
// sequence and the uploaded assets are unchanged: a frame that only moves
// pieces neither rebuilds nor sorts it.
template <typename Resource>
class SubmissionOrder final {
public:
    // resolve(asset) reads the upload once for both pass and drawable.
    // Upload, release and residency changes advance upload_generation.
    template <typename Resolve>
    bool plan(std::span<const sim::RenderInstance> instances, const std::uint64_t upload_generation,
              Resolve&& resolve, SubmitWork& work) {
        if (valid_ && upload_generation == generation_ && same_sequence(instances)) return false;
        valid_ = false;
        keys_.resize(instances.size());
        pieces_.resize(instances.size());
        drawables_.resize(instances.size());
        // Many ships and projectiles share uploads. Remember a source index
        // plus one per slot for this rebuild only, before sorting the pieces.
        // A collision falls back to the full lookup, including missing assets.
        std::array<std::uint32_t, 1024> recent{};
        for (std::size_t index = 0; index < instances.size(); ++index) {
            const auto source = static_cast<std::uint32_t>(index);
            const sim::AssetId asset = instances[index].asset_id;
            keys_[index] = {instances[index].entity_id, asset};
            auto& previous = recent[asset % recent.size()];
            if (previous != 0 && keys_[previous - 1].second == asset) {
                const PlannedPiece& match = pieces_[previous - 1];
                pieces_[index] = {source, match.pass, match.uploaded};
                drawables_[index] = drawables_[previous - 1];
                continue;
            }
            const SubmissionBinding<Resource> binding = resolve(asset);
            pieces_[index] = {source, binding.pass.value_or(RenderPass::post), binding.pass.has_value()};
            drawables_[index] = binding.drawable;
            previous = source + 1U;
        }
        work.order_sorts += order_planned_pieces(instances, pieces_, scratch_);
        ++work.orders_built;
        generation_ = upload_generation;
        valid_ = true;
        return true;
    }

    [[nodiscard]] std::span<const PlannedPiece> pieces() const noexcept { return pieces_; }
    [[nodiscard]] Resource* drawable(const PlannedPiece& piece) const noexcept { return drawables_[piece.source]; }
    void invalidate() noexcept { valid_ = false; }

private:
    [[nodiscard]] bool same_sequence(std::span<const sim::RenderInstance> instances) const noexcept {
        if (instances.size() != keys_.size()) return false;
        for (std::size_t index = 0; index < instances.size(); ++index) {
            if (keys_[index].first != instances[index].entity_id || keys_[index].second != instances[index].asset_id) {
                return false;
            }
        }
        return true;
    }

    std::vector<std::pair<sim::EntityId, sim::AssetId>> keys_;
    std::vector<Resource*> drawables_; // indexed by source, independent of pass ordering
    std::vector<PlannedPiece> pieces_;
    std::vector<PlannedPiece> scratch_;
    std::uint64_t generation_{};
    bool valid_{};
};

// What a live instance last handed to the engine. A piece whose snapshot
// transform equals the one it last sent is not sent again: a parked unit, a
// static prop or a paused battle costs no engine call, while a piece moving
// by interpolation differs every frame and is sent every frame.
struct PlacedPiece final {
    sim::math::Mat3x4 fixed{};
    bool placed{};
    std::uint32_t slot{}; // compact stamp index, only valid while SubmissionPresence is indexed
    std::uint64_t seen{}; // the submit that last carried this piece
};

// Mirror instance iteration order in compact slots. A projectile pool can
// contain many more parked proxies than visible pieces. Scan slots rather
// than walking every cold map node each time a single piece is created.
// Slot zero anchors a circular list. Only indices and keys survive a submit.
class SubmissionPresence final {
public:
    void begin(const std::uint64_t serial) noexcept {
        serial_ = serial;
        live_ = 0;
    }
    void invalidate() noexcept { indexed_ = false; }
    [[nodiscard]] bool indexed() const noexcept { return indexed_; }

    // The supported unordered_map implementations link the new node without
    // reordering existing nodes unless they rehash. Its successor tells us
    // exactly where to splice, including at the head or tail. A reserve that
    // can rehash must invalidate before insertion, even on a rolled-back grow.
    template <typename Instances>
    void inserted(Instances& instances, const typename Instances::iterator current,
        const std::size_t old_buckets) noexcept {
        if (!indexed_) return;
        // Don't allocate after creating an engine instance. If we exhaust
        // spare slots, grow the index at the next ordinary sweep instead.
        if (instances.bucket_count() != old_buckets || (free_ == 0 &&
            (slots_.size() == slots_.capacity() || slots_.size() >= UINT32_MAX))) {
            invalidate();
            return;
        }
        const auto next = std::next(current);
        const auto before = next == instances.end() ? 0U : next->second.placement.slot;
        // A newly reserved proxy starts hidden. An ordinary new instance
        // is stamped by retain() in this submission.
        link(current->first, current->second.placement, before, 0);
    }

    // Called at the single physical erase point, including rollback, external
    // eviction and erasure by the sweep callback. Never recycle a parked proxy.
    void erase(const PlacedPiece& piece) noexcept {
        if (!indexed_) return;
        auto& slot = slots_[piece.slot];
        slots_[slot.prev].next = slot.next;
        slots_[slot.next].prev = slot.prev;
        slot.next = free_;
        free_ = piece.slot;
    }

    void activate(const PlacedPiece& piece) noexcept {
        if (indexed_) slots_[piece.slot].stamp = serial_;
    }

    void retain(PlacedPiece& piece) noexcept {
        if (piece.seen == serial_) return;
        piece.seen = serial_;
        activate(piece);
        ++live_;
    }

    // Only the missing-upload path can remove a stamped duplicate mid-submit.
    void remove(const PlacedPiece& piece) noexcept {
        if (piece.seen == serial_) --live_;
    }

    template <typename Instances, typename Remove>
    void sweep(Instances& instances, Remove&& remove_instance, SubmitWork& work) try {
        if (instances.size() == live_) return;
        ++work.sweeps;
        if (!indexed_) {
            if (instances.size() >= UINT32_MAX) {
                for (auto current = instances.begin(); current != instances.end();) {
                    if (current->second.placement.seen == serial_) ++current;
                    else current = remove_instance(current);
                }
                return;
            }
            slots_.clear();
            slots_.reserve(instances.size() + 1 + std::max<std::size_t>(64, instances.size() / 4));
            slots_.emplace_back();
            free_ = 0;
            indexed_ = true;
            for (auto current = instances.begin(); current != instances.end();) {
                auto& piece = current->second.placement;
                const bool carried = piece.seen == serial_;
                link(current->first, piece, 0, carried ? serial_ : 0);
                if (carried) ++current;
                else current = remove_instance(current);
            }
            return;
        }
        for (auto index = slots_[0].next; index != 0;) {
            auto& slot = slots_[index];
            index = slot.next; // erase() can recycle the current slot
            if (slot.stamp == 0 || slot.stamp == serial_) continue;
            slot.stamp = 0;
            const auto current = instances.find(slot.key);
            if (current != instances.end()) static_cast<void>(remove_instance(current));
        }
    } catch (...) {
        // A failed hide or retirement can leave a partly built list or an
        // already cleared stamp. Never reuse that index on a later submit.
        invalidate();
        throw;
    }

private:
    struct Slot final {
        std::uint64_t stamp{}; // zero for parked proxies
        std::uint32_t prev{}, next{};
        sim::EntityId key{};
    };

    // Both callers ensure capacity before linking.
    void link(const sim::EntityId key, PlacedPiece& piece, const std::uint32_t before,
        const std::uint64_t stamp) noexcept {
        if (free_) {
            piece.slot = free_;
            free_ = slots_[free_].next;
        } else {
            piece.slot = static_cast<std::uint32_t>(slots_.size());
            slots_.emplace_back();
        }
        const auto prev = slots_[before].prev;
        slots_[piece.slot] = {stamp, prev, before, key};
        slots_[prev].next = piece.slot;
        slots_[before].prev = piece.slot;
    }

    std::vector<Slot> slots_;
    std::uint32_t free_{};
    std::uint64_t serial_{};
    std::size_t live_{};
    bool indexed_{};
};

// True when the piece must be sent: new, rebound to another asset, or moved.
[[nodiscard]] inline bool place_piece(PlacedPiece& piece, const bool rebound, const sim::math::Mat3x4& fixed) noexcept {
    if (piece.placed && !rebound && piece.fixed == fixed) return false;
    piece.fixed = fixed;
    piece.placed = true;
    return true;
}

} // namespace eawr::presentation::godot_backend::detail
