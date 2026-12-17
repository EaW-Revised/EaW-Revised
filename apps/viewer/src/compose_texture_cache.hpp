#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "eawr/assets/texture_digest.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace eawr::presentation::godot_backend {

// What the initial compose has a texture read-ahead do to the BaseTexture of a surface drawn with this effect (#5989):
// the opaque, lit materials (every selector that is not a transparent-phase effect; ships, but also stations, props,
// asteroids and debris) get a mip chain when the texture stops above 1x1, because a ship seen from afar otherwise
// samples the full-size hull texture at 16-64 texels per screen pixel and its surface shimmers. Chosen by effect phase
// and by the texture's format and chain state (the reader skips anything it cannot complete), never by file or mod
// name.
//
// Additive ship materials use brightness-compensated chains, keeping the authored top level and the first filtered
// level unchanged. Other transparent effects are unchanged. Processing is load-time beside the read-ahead.
[[nodiscard]] inline scene::TextureProcessing texture_processing_for(const scene::LegacySelector& selector) noexcept {
    if (selector.program == "MeshAdditive.fx" || selector.program == "MeshAdditive2x.fx"
        || selector.program == "MeshAdditiveOffset.fx" || selector.program == "MeshAdditiveVColor.fx"
        || selector.program == "RSkinAdditive.fx") return scene::TextureProcessing::compensated_light_mip_chain;
    return selector.transparent ? scene::TextureProcessing::none : scene::TextureProcessing::colour_mip_chain;
}

// The space compose's own policy for the BaseTexture (legacy #6725): every material gets a chain, the additive ones the
// brightness-compensated one (as above) and the alpha-blended (non-additive transparent) ones the plain chain, as
// retail's request does for every effect texture. texture_processing_for above keeps its #5989 meaning (no chain for the
// alpha-blended effects) for the galaxy scene, which shares it (galactic_texture_chain.hpp).
[[nodiscard]] inline scene::TextureProcessing space_base_processing_for(const scene::LegacySelector& selector) noexcept {
    const scene::TextureProcessing opaque_or_additive = texture_processing_for(selector);
    return opaque_or_additive == scene::TextureProcessing::none ? scene::TextureProcessing::colour_mip_chain
                                                                  : opaque_or_additive;
}

// The processing of a family binding other than BaseTexture (gloss, specular, wave, distortion, cloud, ...): the family's
// flat-normal bindings take the normal chain, every other sampled texture the plain colour chain (legacy #6725).
[[nodiscard]] inline scene::TextureProcessing binding_processing_for(const bool normal_map) noexcept {
    return normal_map ? scene::TextureProcessing::normal_mip_chain : scene::TextureProcessing::colour_mip_chain;
}

// Decodes `path` for a compose that has no read-ahead (the fog-of-war capture path) and completes its chain the way the
// read-ahead's reader would. Load-time only: never called while a battle is being played.
[[nodiscard]] inline core::Result<assets::Texture> load_texture_chained(const vfs::Vfs& filesystem,
    const std::string_view path, const scene::TextureProcessing processing) {
    auto loaded = assets::load_texture(filesystem, path);
    if (!loaded) return loaded;
    switch (processing) {
    case scene::TextureProcessing::colour_mip_chain: assets::extend_mip_chain(loaded.value(), assets::ChainKind::colour); break;
    case scene::TextureProcessing::normal_mip_chain: assets::extend_mip_chain(loaded.value(), assets::ChainKind::normal); break;
    case scene::TextureProcessing::compensated_light_mip_chain:
        assets::extend_mip_chain(loaded.value(), assets::ChainKind::compensated_light);
        break;
    case scene::TextureProcessing::power_of_two_mip_chain:
        assets::extend_mip_chain(loaded.value(), assets::ChainKind::power_of_two_colour);
        break;
    case scene::TextureProcessing::none: break;
    }
    return loaded;
}

// Decoded textures the initial space compose keeps between the surfaces that name them (docs/performance/
// memory-attribution.md, "Compose texture release"). A texture is decoded once per path while it is held; the renderer
// copies what it needs on upload, so the held copy only saves a repeat decode for the next surface naming the same
// path. Bounded by bytes, least recently used first: an unbounded hold (`unbounded_bytes`, the behaviour of earlier
// builds) kept every decoded texture of a 600-texture mod scene (about 2 GB) alive until the compose returned.
// Load-time only: main-thread, no locking.
class ComposeTextureCache final {
public:
    static constexpr std::uint64_t unbounded_bytes = std::numeric_limits<std::uint64_t>::max();

    struct Stats final {
        std::uint64_t decodes{};      // loader calls that produced a texture
        std::uint64_t hits{};         // requests served from the held copy
        std::uint64_t evictions{};    // held copies dropped after use or to stay within the budget
        std::uint64_t redecodes{};    // decodes of a path an eviction had dropped earlier
        std::uint64_t held_bytes{};   // mip payload currently held
        std::uint64_t peak_held_bytes{};
        std::uint64_t budget_bytes{unbounded_bytes};
    };

    explicit ComposeTextureCache(const std::uint64_t budget_bytes = unbounded_bytes) { stats_.budget_bytes = budget_bytes; }
    // The index holds iterators into `order_`: a copy or move would point into the other object.
    ComposeTextureCache(const ComposeTextureCache&) = delete;
    ComposeTextureCache& operator=(const ComposeTextureCache&) = delete;
    ComposeTextureCache(ComposeTextureCache&&) = delete;
    ComposeTextureCache& operator=(ComposeTextureCache&&) = delete;

    // Applies to later requests; entries over the new budget leave on the next request.
    void set_budget(const std::uint64_t budget_bytes) { stats_.budget_bytes = budget_bytes; }

    // The key a texture is held under: the path, plus the processing when it changes the result, so one file wanted both
    // plain (by another effect) and with a chain is two held textures.
    [[nodiscard]] static std::string key(const std::string& path, const scene::TextureProcessing processing) {
        switch (processing) {
        case scene::TextureProcessing::colour_mip_chain: return path + "|chain";
        case scene::TextureProcessing::normal_mip_chain: return path + "|normal-chain";
        case scene::TextureProcessing::compensated_light_mip_chain: return path + "|light-chain";
        case scene::TextureProcessing::power_of_two_mip_chain: return path + "|pow2-chain";
        default: return path;
        }
    }

    // During menu loading the read-ahead already walks the drawn surfaces
    // in compose order. Remember the final decision that might need a key.
    // These are eviction hints only. An unplanned request still runs its loader.
    void plan_use(const std::string& path, const scene::TextureProcessing processing, const std::size_t decision) {
        if (!path.empty()) last_use_[core::to_lower(key(path, processing))] = decision;
    }

    void begin_decision(const std::size_t decision) {
        decision_ = decision;
        // The menu can have hundreds of MiB of finished pixels while the
        // renderer builds the rest of the fleet. Periodically drain those,
        // leaving attachments outside the hull plan to the ordinary budget.
        if (last_use_.empty() || decision == 0 || decision % 8 != 0) return;
        const auto tail = stats_.budget_bytes / 8;
        auto cursor = order_.end();
        while (stats_.held_bytes > tail && cursor != order_.begin()) {
            const auto victim = std::prev(cursor);
            cursor = !victim->planned || victim->last_decision >= decision ? victim : evict(victim);
        }
    }

    // The held texture for `path`, decoding it with `load` (returns std::optional<assets::Texture>) on a miss. A load
    // that returns nothing is not held, so the next request tries again. The returned pointer stays valid after the
    // entry is evicted: a caller mid-upload is never affected by the budget.
    template<class Load>
    [[nodiscard]] std::shared_ptr<const assets::Texture> get(const std::string& request, Load&& load) {
        // Match the mounted VFS and the reader's case-insensitive key. Processing
        // suffixes remain distinct. Caches without a menu plan keep exact keys.
        const std::string folded = last_use_.empty() ? std::string{} : core::to_lower(request);
        const auto& path = last_use_.empty() ? request : folded;
        if (const auto found = index_.find(path); found != index_.end()) {
            if (decision_ > found->second->last_decision) found->second->planned = false;
            order_.splice(order_.begin(), order_, found->second);
            ++stats_.hits;
            return found->second->texture;
        }
        std::optional<assets::Texture> decoded = load();
        if (!decoded) return nullptr;
        ++stats_.decodes;
        if (evicted_.erase(path) != 0) ++stats_.redecodes;
        auto texture = std::make_shared<const assets::Texture>(std::move(*decoded));
        const std::uint64_t bytes = payload_bytes(*texture);
        const auto planned = last_use_.find(path);
        order_.push_front({path, texture, bytes, planned == last_use_.end() ? decision_ : planned->second,
                           planned != last_use_.end() && planned->second >= decision_});
        index_.emplace(path, order_.begin());
        stats_.held_bytes += bytes;
        // The newest entry always stays: one texture over the budget is held until the next request replaces it.
        while (stats_.held_bytes > stats_.budget_bytes && order_.size() > 1) {
            auto victim = std::prev(order_.end());
            if (!last_use_.empty()) {
                // Prefer the oldest finished entry. Keep the newest even when
                // oversized and fall back to LRU if all still have consumers.
                for (auto it = victim; it != order_.begin(); --it) {
                    if (it->last_decision < decision_) { victim = it; break; }
                }
            }
            evict(victim);
        }
        if (stats_.held_bytes > stats_.peak_held_bytes) stats_.peak_held_bytes = stats_.held_bytes;
        return texture;
    }

    // Where a miss gets its decode: a read-ahead (scene::TexturePrefetch, owned by the caller and outliving its use here)
    // when one is set, else assets::load_texture on the calling thread. Same result either way, except that `processing`
    // (a mip chain, tens of milliseconds for a 2048 texture) is only ever applied beside a read-ahead: without one (a
    // reinforcement composed during the battle, the Safe render thread) the texture is returned as decoded, so no
    // gameplay-time step grows by the chain's cost.
    void set_prefetch(scene::TexturePrefetch* prefetch) noexcept { prefetch_ = prefetch; }
    [[nodiscard]] core::Result<assets::Texture> decode(const vfs::Vfs& filesystem, const std::string_view path,
        const scene::TextureProcessing processing = scene::TextureProcessing::none) const {
        if (prefetch_ == nullptr) return assets::load_texture(filesystem, path);
        auto decoded = prefetch_->acquire(path, processing);
        // Fallback decodes (including cache re-reads) missed the reader's digest pass. Hash the final
        // mip chain once while it is hot, before sharing the immutable pixels across surface uploads.
        if (decoded && !decoded.value().content_digest) {
            core::load_profile::Scope scope(core::load_profile::Phase::texture_hash);
            decoded.value().content_digest = assets::compute_texture_digest(decoded.value());
        }
        return decoded;
    }

    // True when decode() of this texture would now wait for a reader that is decoding it (and the cache does not hold
    // it already): the caller may let a frame pass and ask again, as the wait ends by itself.
    [[nodiscard]] bool would_wait(const std::string& path, const scene::TextureProcessing processing) const {
        if (prefetch_ == nullptr) return false;
        const auto request = key(path, processing);
        if (index_.contains(last_use_.empty() ? request : core::to_lower(request))) return false;
        return prefetch_->decoding(path, processing);
    }

    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }

private:
    struct Entry final {
        std::string path;
        std::shared_ptr<const assets::Texture> texture;
        std::uint64_t bytes{};
        std::size_t last_decision{};
        bool planned{};
    };

    std::list<Entry>::iterator evict(const std::list<Entry>::iterator victim) {
        evicted_.insert(victim->path);
        stats_.held_bytes -= victim->bytes;
        ++stats_.evictions;
        index_.erase(victim->path);
        return order_.erase(victim);
    }

    [[nodiscard]] static std::uint64_t payload_bytes(const assets::Texture& texture) noexcept {
        std::uint64_t bytes = 0;
        for (const assets::MipLevel& mip : texture.mips) bytes += mip.bytes.size();
        return bytes;
    }

    std::list<Entry> order_;  // most recently used first
    std::unordered_map<std::string, std::list<Entry>::iterator> index_;
    std::unordered_set<std::string> evicted_;
    std::unordered_map<std::string, std::size_t> last_use_;
    std::size_t decision_{};
    Stats stats_;
    scene::TexturePrefetch* prefetch_{};
};

// Budget of the initial compose's texture hold: 512 MiB holds the textures of the largest single BFC model (12 x 4096^2
// BC2 = 256 MiB) twice over, and cut the sampled load peak of the BFC skirmish on the GTX 970 by 1.6 GB (docs/performance/
// memory-attribution.md, "Compose texture release").
inline constexpr std::uint64_t compose_texture_default_budget_bytes = 512ULL << 20U;

} // namespace eawr::presentation::godot_backend
