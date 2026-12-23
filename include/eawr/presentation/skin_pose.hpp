#pragma once

#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/skin_pose_profile.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <span>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eawr::presentation {

// Upload validation records the global palette indices with positive vertex
// weights. The full pose remains cached for attachments and billboard posing.
[[nodiscard]] inline bool mark_skin_bone_usage(const std::span<std::uint8_t> used,
    const std::uint32_t bone, const float weight) {
    if (!std::isfinite(weight) || weight < 0.0F) return false;
    if (weight == 0.0F) return true;
    if (bone >= used.size()) return false;
    used[bone] = 1;
    return true;
}

[[nodiscard]] inline bool filter_skin_palette_changes(const std::span<std::uint8_t> changes,
    const std::span<const std::uint8_t> used) {
    if (changes.size() != used.size()) return false;
    for (std::size_t bone = 0; bone < changes.size(); ++bone) changes[bone] = changes[bone] && used[bone];
    return true;
}

// Validate before touching the retained buffers: a rejected pose must not
// replace any part of the previous palette. Conversion is linear in bones.
inline bool valid_skin_pose(const std::span<const animation::BonePose> bones) {
    return std::all_of(bones.begin(), bones.end(), [](const animation::BonePose& bone) {
        const auto finite = [](const float value) { return std::isfinite(value); };
        return std::all_of(bone.skin_asset.begin(), bone.skin_asset.end(), finite)
            && std::all_of(bone.model_asset.begin(), bone.model_asset.end(), finite);
    });
}

template <typename Transform, typename Convert>
void store_skin_pose(const std::span<const animation::BonePose> bones,
    std::vector<animation::Matrix>& palette, std::vector<Transform>& model_transforms, Convert&& convert,
    std::vector<std::uint8_t>* changes = nullptr, const bool force_changes = false) {
    const bool replaced = force_changes || palette.size() != bones.size();
    if (changes) changes->assign(bones.size(), 0);
    palette.resize(bones.size());
    model_transforms.resize(bones.size());
    for (std::size_t index = 0; index < bones.size(); ++index) {
        // BP-69: bind and animated bone visibility both reach the rendered mesh.
        // A collapsed basis removes the hidden bone's triangles while retaining
        // the source pose, so a later visible sample restores its full palette.
        auto skin = bones[index].skin_asset;
        auto model = bones[index].model_asset;
        if (!bones[index].visible) {
            std::fill_n(skin.begin(), 12, 0.0F);
            std::fill_n(model.begin(), 12, 0.0F);
        }
        const auto next = animation::Player::asset_to_render_transform(skin);
        if (changes && (replaced || std::bit_cast<std::array<std::uint32_t, 16>>(palette[index])
                != std::bit_cast<std::array<std::uint32_t, 16>>(next))) (*changes)[index] = 1;
        palette[index] = next;
        model_transforms[index] = convert(animation::Player::asset_to_render_transform(model));
    }
}

// A batch owns no source bones. Callers keep source spans and the conversion policy immutable until
// clear(); only the prepared palette may outlive the batch through its consumers.
template <typename Transform>
struct SkinPosePalette final {
    std::vector<animation::Matrix> palette;
    std::vector<Transform> model_transforms;
};

// Independent immutable output: conversion must be a pure value operation.
// Unlike SkinPoseBatch, this has no shared cache and can run once per unit on workers.
template <typename Transform, typename Convert>
[[nodiscard]] std::shared_ptr<const SkinPosePalette<Transform>> prepare_skin_palette(
    const std::span<const animation::BonePose> bones, Convert&& convert, SkinPoseWork* work = nullptr) {
    SkinPoseTimer validation(work ? &work->validation_ms : nullptr);
    if (work) ++work->validations;
    if (!valid_skin_pose(bones)) return {};
    validation.finish();
    SkinPoseTimer build(work ? &work->build_ms : nullptr);
    if (work) ++work->builds;
    auto next = std::make_shared<SkinPosePalette<Transform>>();
    store_skin_pose(bones, next->palette, next->model_transforms, convert);
    return next;
}

template <typename Transform>
class SkinPoseBatch final {
public:
    using Palette = SkinPosePalette<Transform>;
    void clear() { palettes_.clear(); }

    template <typename Convert>
    [[nodiscard]] std::shared_ptr<const Palette> prepare(const std::span<const animation::BonePose> bones,
        Convert&& convert, SkinPoseWork* work = nullptr) {
        const auto cached = palettes_.find(bones.data());
        if (cached != palettes_.end() && cached->second->palette.size() == bones.size()) return cached->second;
        auto next = prepare_skin_palette<Transform>(bones, std::forward<Convert>(convert), work);
        if (!next) return {};
        palettes_.insert_or_assign(bones.data(), next);
        return next;
    }
private:
    std::unordered_map<const animation::BonePose*, std::shared_ptr<const Palette>> palettes_;
};

// Content-keyed sharing of immutable palettes (#3858). Thousands of entities start from the same bind pose; each used to keep
// its own palette and model-transform vectors (about 7 KB each). The key is the pose's bytes, not a pointer or an owner, so
// nothing it names can go away or be reused under it: a hit means the bytes of every field the conversion reads are equal,
// compared in full against the stored copy of those fields (the hash only picks the bucket). The table holds weak references;
// a palette lives as long as an entity retains it, and its entry is swept once nobody does.
template <typename Transform>
class SkinPoseIntern final {
public:
    using Palette = SkinPosePalette<Transform>;
    struct KeyBone final {
        animation::Matrix skin{};
        animation::Matrix model{};
        bool visible{true};
    };
    using Hasher = std::uint64_t (*)(std::span<const KeyBone>);

    explicit SkinPoseIntern(const Hasher hasher = &content_hash) : hasher_(hasher) {}

    // Null for a pose with a non-finite matrix (nothing is retained then).
    template <typename Convert>
    [[nodiscard]] std::shared_ptr<const Palette> acquire(const std::span<const animation::BonePose> bones, Convert&& convert) {
        if (!valid_skin_pose(bones)) return {};
        scratch_.resize(bones.size());
        for (std::size_t index = 0; index < bones.size(); ++index) {
            scratch_[index].skin = bones[index].skin_asset;
            scratch_[index].model = bones[index].model_asset;
            scratch_[index].visible = bones[index].visible;
        }
        const std::uint64_t hash = hasher_(scratch_);
        auto& bucket = buckets_[hash];
        for (auto entry = bucket.begin(); entry != bucket.end();) {
            const auto held = entry->lock();
            if (!held) {
                entry = bucket.erase(entry);
                continue;
            }
            if (same(held->key, scratch_)) return std::shared_ptr<const Palette>(held, &held->palette);
            ++entry;
        }
        auto next = std::make_shared<Keyed>();
        store_skin_pose(bones, next->palette.palette, next->palette.model_transforms, convert);
        next->key = scratch_;
        bucket.push_back(next);
        if (++inserted_ >= sweep_at_) sweep();
        return std::shared_ptr<const Palette>(next, &next->palette);
    }

    // Entries whose palette nobody retains any more.
    [[nodiscard]] std::size_t live() const {
        std::size_t count = 0;
        for (const auto& [hash, bucket] : buckets_)
            for (const auto& entry : bucket) count += entry.expired() ? 0 : 1;
        return count;
    }
    [[nodiscard]] std::size_t entries() const {
        std::size_t count = 0;
        for (const auto& [hash, bucket] : buckets_) count += bucket.size();
        return count;
    }

private:
    struct Keyed final {
        Palette palette;
        std::vector<KeyBone> key;
    };
    static bool same(const std::vector<KeyBone>& left, const std::vector<KeyBone>& right) {
        if (left.size() != right.size()) return false;
        // Bytes, not ==: -0 and +0 compare equal but convert to different uploads.
        for (std::size_t index = 0; index < left.size(); ++index) {
            using Bits = std::array<std::uint32_t, 16>;
            if (std::bit_cast<Bits>(left[index].skin) != std::bit_cast<Bits>(right[index].skin)
                || std::bit_cast<Bits>(left[index].model) != std::bit_cast<Bits>(right[index].model)
                || left[index].visible != right[index].visible) return false;
        }
        return true;
    }
    static std::uint64_t content_hash(const std::span<const KeyBone> bones) {
        std::uint64_t hash = 0xcbf29ce484222325ULL ^ bones.size();
        const auto mix = [&hash](const float value) {
            hash ^= std::bit_cast<std::uint32_t>(value);
            hash *= 0x100000001b3ULL;
            hash ^= hash >> 29;
        };
        for (const auto& bone : bones) {
            for (const float value : bone.skin) mix(value);
            for (const float value : bone.model) mix(value);
            mix(bone.visible ? 1.0F : 0.0F);
        }
        return hash;
    }
    void sweep() {
        for (auto bucket = buckets_.begin(); bucket != buckets_.end();) {
            std::erase_if(bucket->second, [](const std::weak_ptr<Keyed>& entry) { return entry.expired(); });
            bucket = bucket->second.empty() ? buckets_.erase(bucket) : std::next(bucket);
        }
        inserted_ = 0;
        sweep_at_ = std::max<std::size_t>(4096, 2 * entries());
    }

    Hasher hasher_;
    std::vector<KeyBone> scratch_;
    std::unordered_map<std::uint64_t, std::vector<std::weak_ptr<Keyed>>> buckets_;
    std::size_t inserted_{};
    std::size_t sweep_at_{4096};
};

inline void skin_palette_changes(const std::span<const animation::Matrix> previous,
    const std::span<const animation::Matrix> next, std::vector<std::uint8_t>& changes, const bool force) {
    const bool replaced = force || previous.size() != next.size();
    changes.assign(next.size(), 0);
    for (std::size_t bone = 0; bone < next.size(); ++bone) {
        if (replaced || std::bit_cast<std::array<std::uint32_t, 16>>(previous[bone])
                != std::bit_cast<std::array<std::uint32_t, 16>>(next[bone])) changes[bone] = 1;
    }
}

template <typename Poses, typename Entity, typename Asset, typename Convert>
bool cache_skin_pose(Poses& poses, const Entity entity, const Asset asset,
    const std::span<const animation::BonePose> bones, Convert&& convert,
    std::vector<std::uint8_t>* changes = nullptr, SkinPoseWork* work = nullptr) {
    SkinPoseTimer validation(work ? &work->validation_ms : nullptr);
    if (work) ++work->validations;
    if (!valid_skin_pose(bones)) return false;
    validation.finish();
    SkinPoseTimer build(work ? &work->build_ms : nullptr);
    if (work) ++work->builds;
    auto& pose = poses[entity];
    const bool replaced = pose.asset_id != asset;
    pose.asset_id = asset;
    store_skin_pose(bones, pose.palette, pose.model_transforms, std::forward<Convert>(convert), changes, replaced);
    return true;
}

// The retention step of a renderer's unbatched pose set (#3858). An entity's first pose is retained shared: `prepared`
// receives it and the caller's bind stores it. Every later pose is written into that entity's own buffers, so no other
// entity can see the change. False for a non-finite pose, which retains nothing.
template <typename Poses, typename Transform, typename Entity, typename Asset, typename Convert>
[[nodiscard]] bool retain_skin_pose(Poses& poses, SkinPoseIntern<Transform>& intern, const Entity entity, const Asset asset,
    const std::span<const animation::BonePose> bones, Convert&& convert,
    std::shared_ptr<const SkinPosePalette<Transform>>& prepared, std::vector<std::uint8_t>* changes = nullptr) {
    const auto retained = poses.find(entity);
    if (retained == poses.end()) {
        prepared = intern.acquire(bones, convert);
        return static_cast<bool>(prepared);
    }
    // A live turret/clip may follow a shared pose. Compare against the palette actually submitted, preserving the
    // ordinary retained buffers.
    if (retained->second.prepared) retained->second.palette = retained->second.active_palette();
    if (!cache_skin_pose(poses, entity, asset, bones, convert, changes)) return false;
    poses.at(entity).prepared.reset();
    return true;
}

// A renderer refreshes billboards serially. Keep scratch at the largest
// uploaded billboard skeleton, and restore it completely for every instance.
template <typename Transform>
struct BillboardPoseScratch final {
    std::vector<Transform> models;
    std::vector<Transform> palettes;

    void prepare(const std::size_t bones) {
        models.reserve(bones);
        palettes.reserve(bones);
    }

    template <typename Convert>
    void reset(const std::span<const Transform> source_models,
        const std::span<const animation::Matrix> source_palette, const Transform& identity, Convert&& convert) {
        models.assign(source_models.begin(), source_models.end());
        palettes.resize(source_models.size());
        for (std::size_t bone = 0; bone < source_models.size(); ++bone)
            palettes[bone] = source_palette.empty() ? identity : convert(source_palette[bone]);
    }
};

// Same parent walk as billboard palette propagation. Counting its steps gives
// a deterministic work bound without changing the order of transform updates.
template <typename Apply>
std::size_t visit_skin_descendants(const std::span<const std::int32_t> parents,
    const std::size_t bone, Apply&& apply) {
    std::size_t steps = 0;
    for (std::size_t child = 0; child < parents.size(); ++child) {
        std::int32_t ancestor = static_cast<std::int32_t>(child);
        while (ancestor >= 0 && ancestor != static_cast<std::int32_t>(bone)) {
            ++steps;
            ancestor = parents[static_cast<std::size_t>(ancestor)];
        }
        if (ancestor == static_cast<std::int32_t>(bone)) apply(child);
    }
    return steps;
}

} // namespace eawr::presentation
