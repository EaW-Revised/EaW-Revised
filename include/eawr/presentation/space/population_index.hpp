#pragma once

#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/particles/render.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/snapshot.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace eawr::presentation::space {

// Room for `wanted` values. An exact reserve would move every value again each time one is added.
template<class Vector>
void reserve_geometric(Vector& values, const std::size_t wanted) {
    if (wanted > values.capacity()) values.reserve(std::max(wanted, values.capacity() * 2));
}

// The entries of one piece in a list that is ascending by entity, as the composed clip and idle lists are: a piece takes a
// higher id than every piece before it, and a restored ship is sorted back in. A battle lists far more than 100,000.
template<class Entry>
[[nodiscard]] std::span<const Entry> entries_of(const std::vector<Entry>& entries, const sim::EntityId entity) {
    const auto [first, last] = std::ranges::equal_range(entries, entity, {}, &Entry::entity);
    return {first, last};
}

// Dense placed-ship slots, independent of sparse simulation IDs. Rebuild only when
// composition or retirement changes the piece arrays; frame queries visit that ship alone.
class PopulationIndex final {
public:
    struct Work final {
        std::uint64_t rebuilt_pieces{};
        std::uint64_t piece_visits{};
        std::uint64_t entity_visits{};
        std::uint64_t clip_visits{};
        std::uint64_t opacity_changes{};
    };

    template<class Pieces, class Clips, class Hull>
    void rebuild(const std::size_t ships, const Pieces& pieces, const Clips& clips, const Hull& hull) {
        rows_.resize(ships);
        for (auto& row : rows_) {
            row.pieces.clear();
            row.entities.clear();
            row.hull.clear();
            row.clips.clear();
        }
        shipless_.clear();
        for (std::size_t index = 0; index < pieces.size(); ++index) {
            const auto& piece = pieces[index];
            ++work_.rebuilt_pieces;
            if (!piece.live || *piece.live >= ships) {
                shipless_.push_back(index);
                continue;
            }
            auto& row = rows_[*piece.live];
            row.pieces.push_back(index);
            row.entities.push_back(piece.instance.entity_id);
            if (hull(piece)) row.hull.push_back(piece.instance.entity_id);
        }
        for (std::size_t index = 0; index < clips.size(); ++index) {
            if (clips[index].ship < ships) rows_[clips[index].ship].clips.push_back(index);
        }
    }

    // Appending ships changes no earlier ship's row: new pieces and clips (indices from first_piece/first_clip
    // on) belong to ships past the existing rows, so this equals a full rebuild without touching the others.
    template<class Pieces, class Clips, class Hull>
    void append(const std::size_t ships, const Pieces& pieces, const std::size_t first_piece, const Clips& clips,
                const std::size_t first_clip, const Hull& hull) {
        rows_.resize(ships);
        while (!shipless_.empty() && shipless_.back() >= first_piece) shipless_.pop_back();
        for (std::size_t index = first_piece; index < pieces.size(); ++index) {
            const auto& piece = pieces[index];
            ++work_.rebuilt_pieces;
            if (!piece.live || *piece.live >= ships) {
                shipless_.push_back(index);
                continue;
            }
            auto& row = rows_[*piece.live];
            row.pieces.push_back(index);
            row.entities.push_back(piece.instance.entity_id);
            if (hull(piece)) row.hull.push_back(piece.instance.entity_id);
        }
        for (std::size_t index = first_clip; index < clips.size(); ++index) {
            if (clips[index].ship < ships) rows_[clips[index].ship].clips.push_back(index);
        }
    }
    // The pieces a frame has to visit: those of the ships `shown` accepts and every piece without a
    // ship, in ascending piece order (the order a walk over all pieces would meet them). A battle holds
    // a composed piece for every pooled slot, so frame passes visit this list instead of all of them.
    template<class Shown>
    void gather(const std::size_t count, const Shown& shown, std::vector<std::size_t>& out) const {
        out.clear();
        std::size_t next = 0;
        bool ordered = true;
        const auto add = [&](const std::size_t index) {
            if (index >= count) return;
            if (!out.empty() && out.back() > index) ordered = false;
            out.push_back(index);
        };
        for (std::size_t ship = 0; ship < rows_.size(); ++ship) {
            if (!shown(ship) || rows_[ship].pieces.empty()) continue;
            while (next < shipless_.size() && shipless_[next] < rows_[ship].pieces.front()) add(shipless_[next++]);
            for (const std::size_t index : rows_[ship].pieces) add(index);
        }
        while (next < shipless_.size()) add(shipless_[next++]);
        if (!ordered) std::sort(out.begin(), out.end());
    }
    [[nodiscard]] std::size_t ship_count() const noexcept { return rows_.size(); }
    // Drops the rows of ships appended after `ships` (a failed append).
    void truncate(const std::size_t ships) {
        if (rows_.size() > ships) rows_.resize(ships);
    }

    [[nodiscard]] std::span<const std::size_t> pieces(const std::size_t ship) const {
        if (ship >= rows_.size()) return {};
        work_.piece_visits += rows_[ship].pieces.size();
        return rows_[ship].pieces;
    }

    // pieces() without the visit count, for a reader beside the particle lane.
    [[nodiscard]] std::span<const std::size_t> listed(const std::size_t ship) const noexcept {
        return ship < rows_.size() ? std::span<const std::size_t>(rows_[ship].pieces) : std::span<const std::size_t>{};
    }

    [[nodiscard]] std::span<const sim::EntityId> entities(const std::size_t ship, const bool hull = false) const {
        if (ship >= rows_.size()) return {};
        const auto& values = hull ? rows_[ship].hull : rows_[ship].entities;
        work_.entity_visits += values.size();
        return values;
    }
    [[nodiscard]] std::span<const std::size_t> clips(const std::size_t ship) const {
        if (ship >= rows_.size()) return {};
        work_.clip_visits += rows_[ship].clips.size();
        return rows_[ship].clips;
    }
    [[nodiscard]] bool opacity_changed(const std::size_t ship, const float value) {
        if (ship >= rows_.size() || rows_[ship].opacity == value) return false;
        rows_[ship].opacity = value;
        ++work_.opacity_changes;
        return true;
    }
    // The opacity last sent for a ship, 1 before the first.
    [[nodiscard]] float opacity(const std::size_t ship) const noexcept {
        return ship < rows_.size() ? rows_[ship].opacity.value_or(1.0F) : 1.0F;
    }
    // Explicit retirement forgets the renderer parameters while preserving the slot.
    void reset_opacity(const std::size_t ship) {
        if (ship < rows_.size()) rows_[ship].opacity.reset();
    }
    [[nodiscard]] const Work& work() const noexcept { return work_; }
    void clear() { rows_.clear(); shipless_.clear(); work_ = {}; }

private:
    struct Row final {
        std::vector<std::size_t> pieces;
        std::vector<sim::EntityId> entities;
        std::vector<sim::EntityId> hull;
        std::vector<std::size_t> clips;
        // Unknown until offered to the renderer: entity IDs can be reused after
        // release/recompose, while the renderer retains per-entity parameters.
        std::optional<float> opacity;
    };
    std::vector<Row> rows_;
    std::vector<std::size_t> shipless_; // pieces no row holds, ascending
    mutable Work work_;
};

// Reusable hardpoint marks replace a frame-local ordered set. Multiple surfaces
// of one attached model count once, even when pieces are not adjacent.
class AttachmentMarks final {
public:
    template<class States>
    void configure(const States& states) {
        marks_.resize(states.size());
        for (std::size_t index = 0; index < states.size(); ++index) marks_[index].resize(states[index].size());
        clear();
    }
    // Adds the rows of decisions past the existing ones; marks are cleared at the start of every frame.
    template<class States>
    void extend(const States& states) {
        const auto first = marks_.size();
        marks_.resize(states.size());
        for (std::size_t index = first; index < states.size(); ++index) marks_[index].resize(states[index].size());
    }
    [[nodiscard]] std::size_t decisions() const noexcept { return marks_.size(); }
    void truncate(const std::size_t decisions) {
        if (marks_.size() > decisions) marks_.resize(decisions);
    }
    void clear() {
        for (auto& row : marks_) std::fill(row.begin(), row.end(), std::uint8_t{0});
        count_ = 0;
    }
    void mark(const std::size_t decision, const std::size_t hardpoint) {
        auto& value = marks_[decision][hardpoint];
        if (value != 0) return;
        value = 1;
        ++count_;
    }
    [[nodiscard]] std::size_t count() const noexcept { return count_; }
    [[nodiscard]] bool shown(const std::size_t decision, const std::size_t hardpoint) const noexcept {
        return decision < marks_.size() && hardpoint < marks_[decision].size() && marks_[decision][hardpoint] != 0;
    }
private:
    std::vector<std::vector<std::uint8_t>> marks_;
    std::size_t count_{};
};

// Evaluate immutable visibility inputs on disjoint ranges. Publication still walks
// the original piece order, so filtering never changes draw or diagnostic order.
template<class Visible>
[[nodiscard]] bool prepare_population_visibility(const std::size_t count,
    std::vector<std::uint8_t>& shown, const particles::StepExecutor* executor, const Visible& visible) {
    shown.resize(count);
    constexpr std::size_t batch_size = 64;
    const auto batch = [&](const std::size_t task) {
        const auto end = std::min(count, (task + 1) * batch_size);
        for (std::size_t index = task * batch_size; index < end; ++index) shown[index] = visible(index);
    };
    if (executor && count >= 256) return executor->run((count + batch_size - 1) / batch_size, batch);
    for (std::size_t task = 0; task < (count + batch_size - 1) / batch_size; ++task) batch(task);
    return true;
}

// The bone's model matrix includes its animated ancestors. Its skin matrix
// would also apply the inverse bind transform, displacing a child model.
[[nodiscard]] inline std::optional<sim::math::Mat3x4> posed_attachment_frame(
    const sim::math::Mat3x4& owner, const std::span<const animation::BonePose> pose, const std::size_t bone) {
    if (bone >= pose.size()) return std::nullopt;
    const auto local = particles::fixed_model_frame(pose[bone].model_asset, scene::fixed_from_binary32);
    if (!local) return std::nullopt;
    const auto world = sim::math::compose(owner, *local);
    if (!world) return std::nullopt;
    return world.value();
}

// No renderer calls on workers. Each task reads immutable ship transforms and
// writes only its piece's transform and byte-sized error slot. Exact Q24 is kept
// for attachments, hardpoints, emitter anchors and pick volumes as well as hulls.
// `listed` names the pieces to compose, each once; errors[k] belongs to piece listed[k].
template<class Piece, class Convert>
[[nodiscard]] bool compose_population_pieces(
    const std::span<Piece> pieces, const std::span<const std::size_t> listed,
    const std::span<const std::optional<sim::math::Mat3x4>> transforms,
    std::vector<std::uint8_t>& errors, const particles::StepExecutor* executor,
    const Convert& convert, const std::span<const std::vector<animation::BonePose>> poses = {}) {
    errors.assign(listed.size(), 0);
    constexpr auto identity = sim::math::identity_matrix();
    const auto compose = [&](const std::size_t slot) {
        auto& piece = pieces[listed[slot]];
        if (!piece.live || !transforms[*piece.live]) return;
        const auto& ship = *transforms[*piece.live];
        // A separate model's root replaces its bind placement with the animated
        // socket in owner model space. Its own skin palette stays child-local.
        // Restored slots with no sampled skeleton still have their original bind placement.
        if (const auto bone = piece.attachment_bone(); bone && *piece.live < poses.size() && !poses[*piece.live].empty()) {
            const auto placed = posed_attachment_frame(ship, poses[*piece.live], *bone);
            if (!placed) errors[slot] = 1;
            else piece.instance.fixed_transform = convert(*placed);
            return;
        }
        // Hull surfaces use the ship frame directly. Multiplying by the exact Q24 identity
        // leaves every raw component unchanged, including the translation and extrema.
        if (piece.local == identity) {
            piece.instance.fixed_transform = convert(ship);
            return;
        }
        auto placed = sim::math::compose(ship, piece.local);
        if (!placed) errors[slot] = 1;
        else piece.instance.fixed_transform = convert(placed.value());
    };
    constexpr std::size_t batch_size = 64;
    constexpr std::size_t parallel_threshold = 256;
    if (executor && listed.size() >= parallel_threshold) {
        const auto batch = [&](const std::size_t task) {
            const auto end = std::min(listed.size(), (task + 1) * batch_size);
            for (std::size_t slot = task * batch_size; slot < end; ++slot) compose(slot);
        };
        if (!executor->run((listed.size() + batch_size - 1) / batch_size, batch)) return false;
    } else {
        for (std::size_t slot = 0; slot < listed.size(); ++slot) compose(slot);
    }
    return true;
}

} // namespace eawr::presentation::space
