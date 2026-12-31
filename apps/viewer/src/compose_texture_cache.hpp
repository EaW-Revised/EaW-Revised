#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "eawr/assets/texture_digest.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/vfs/vfs.hpp"
#include "texture_stream.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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

// The policy of the space and the land compose for the BaseTexture (legacy #6725): every material gets a chain, the additive ones the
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

// How the texture library makes the chain of a processing; empty for none.
[[nodiscard]] inline std::optional<assets::ChainKind> chain_kind(const scene::TextureProcessing processing) noexcept {
    switch (processing) {
    case scene::TextureProcessing::colour_mip_chain: return assets::ChainKind::colour;
    case scene::TextureProcessing::normal_mip_chain: return assets::ChainKind::normal;
    case scene::TextureProcessing::compensated_light_mip_chain: return assets::ChainKind::compensated_light;
    case scene::TextureProcessing::power_of_two_mip_chain: return assets::ChainKind::power_of_two_colour;
    case scene::TextureProcessing::none: break;
    }
    return std::nullopt;
}

// Decodes `path` for a compose that has no read-ahead (the fog-of-war capture path) and completes its chain the way the
// read-ahead's reader would. Load-time only: never called while a battle is being played.
[[nodiscard]] inline core::Result<assets::Texture> load_texture_chained(const vfs::Vfs& filesystem,
    const std::string_view path, const scene::TextureProcessing processing) {
    auto loaded = assets::load_texture(filesystem, path);
    if (const auto kind = chain_kind(processing); loaded && kind) assets::extend_mip_chain(loaded.value(), *kind);
    return loaded;
}

// The same for a caller that can be in a running battle: the texture as its file has it, naming the chain that a worker of the
// renderer makes for it (assets::want_mip_chain). It names none when no worker makes any.
[[nodiscard]] inline core::Result<assets::Texture> load_texture_for_play(const vfs::Vfs& filesystem,
    const std::string_view path, const scene::TextureProcessing processing) {
    auto loaded = assets::load_texture(filesystem, path);
    if (const auto kind = chain_kind(processing); loaded && kind && detail::worker_makes_chains()) assets::want_mip_chain(loaded.value(), *kind);
    return loaded;
}

// The texture that a translated material samples where no compose shares one with it (a land map, the unit preview). It names the
// levels its file lacks and leaves the making to a worker of the renderer, so the calling thread never makes any. Only with the
// stream or the sharing of textures switched off (measurement) are they made here, or the material would never get them.
inline void name_missing_levels(assets::Texture& texture) {
    if (detail::worker_makes_chains()) assets::want_mip_chain(texture, assets::ChainKind::colour);
    else assets::extend_mip_chain(texture, assets::ChainKind::colour);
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
        std::uint64_t redecodes_after_drain{};   // part of redecodes: the entry left in begin_decision's periodic drain
        std::uint64_t redecodes_planned_later{}; // part of redecodes: the plan listed a later use when it was evicted
        std::uint64_t reoffered{};    // evicted textures handed back to the read-ahead for a planned use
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

    // A batch and its read-ahead belong to one immutable mount. Never let a shader
    // resolved against another mount see this batch's entries or its workers.
    [[nodiscard]] ComposeTextureCache* for_mount(const vfs::Vfs& filesystem) noexcept {
        if (!mount_) mount_ = &filesystem;
        return mount_ == &filesystem ? this : nullptr;
    }

    // Without read-ahead the authored levels are held, with a chain still to come.
    // They are not the completed texture that a read-ahead would leave here.
    [[nodiscard]] std::string adapter_key(const std::string& path, scene::TextureProcessing processing) const {
        // Preserve the binding kind even for authored pixels. A failed base
        // request can hold a checkerboard, while a normal needs its flat fallback.
        return prefetch_ ? key(path, processing) : "authored|" + key(path, processing);
    }

    [[nodiscard]] static std::string shader_path(const vfs::Vfs& filesystem, const std::string_view declared) {
        return assets::probe_texture(filesystem, declared); // without a line for a miss, as before
    }

    // The file a translated sampler reads: what the model names for it, otherwise the default of the effect. Empty: none.
    [[nodiscard]] static std::string shader_file(const vfs::Vfs& filesystem,
        const std::span<const scene::TextureBinding> bindings, const std::string_view parameter, std::string_view declared) {
        if (!parameter.empty()) for (const auto& binding : bindings) {
            if (binding.parameter == parameter) { declared = binding.declared; break; }
        }
        return declared.empty() ? std::string{} : shader_path(filesystem, declared);
    }

    // Keep the first choice through the entire load. A later adapter may ask for the
    // same file with a different processing policy after this sampler was planned.
    [[nodiscard]] scene::TextureProcessing shader_processing(const std::string& path) const {
        if (prefetch_ && !shader_chains_.empty()) {
            const auto planned = shader_chains_.find(core::to_lower(path));
            if (planned != shader_chains_.end()) return planned->second;
        }
        return scene::TextureProcessing::colour_mip_chain;
    }

    // Match the exact parameter spelling and authored-over-default choice in bind_variant.
    // Unset texels and engine-owned samplers need no file. Return additional paths for the
    // split loader's wait check. The family has already offered its own bindings.
    [[nodiscard]] std::string plan_shader_sampler(const vfs::Vfs& filesystem,
        const std::span<const scene::TextureBinding> bindings, const std::string_view parameter,
        const std::string_view declared, const std::size_t decision) {
        if (!prefetch_ || !for_mount(filesystem)) return {};
        const auto path = shader_file(filesystem, bindings, parameter, declared);
        if (path.empty()) return {};
        // A translated sampler asks for box-filtered pixels. The family's normal
        // map is identical only while renormalization is disabled. Never substitute
        // compensated light, resized or authored-only pixels for a colour chain.
        using P = scene::TextureProcessing;
        const auto folded = core::to_lower(path);
        const auto [choice, inserted] = shader_chains_.try_emplace(folded, P::colour_mip_chain);
        if (inserted && !assets::renormalize_normal_chains && last_use_.contains(key(folded, P::normal_mip_chain))
            && !last_use_.contains(key(folded, P::colour_mip_chain))) choice->second = P::normal_mip_chain;
        const auto processing = choice->second;
        const auto last = last_use_.find(core::to_lower(key(path, processing)));
        if (last != last_use_.end() && last->second == decision) return {};
        plan_use(path, processing, decision);
        prefetch_->offer(path, decision, processing);
        return path;
    }

    // The base texture of a translated shader: the adapters' own, so both draw the same one. Like theirs it never makes a
    // chain on the calling thread; without a read-ahead a worker of the renderer completes it. Only with the stream or the
    // sharing of textures switched off (measurement) is it made here, or the shader would never get it.
    [[nodiscard]] std::shared_ptr<const assets::Texture> shader_texture(const vfs::Vfs& filesystem,
        const std::string& path) {
        constexpr auto colour = scene::TextureProcessing::colour_mip_chain;
        if (mount_ != &filesystem) {
            auto loaded = detail::worker_makes_chains() ? load_texture_for_play(filesystem, path, colour)
                                                        : load_texture_chained(filesystem, path, colour);
            return loaded ? std::make_shared<const assets::Texture>(std::move(loaded.value())) : nullptr;
        }
        const bool here = prefetch_ == nullptr && !detail::worker_makes_chains();
        const auto processing = shader_processing(path);
        auto held = get(here ? key(path, colour) : adapter_key(path, processing), [&]() -> std::optional<assets::Texture> {
            auto loaded = here ? load_texture_chained(filesystem, path, colour) : decode(filesystem, path, processing);
            if (!loaded) return std::nullopt;
            return std::move(loaded.value());
        });
        // An adapter may cache its missing-texture checkerboard after a failed decode.
        return held && !held->source.logical_path.empty() ? held : nullptr;
    }

    // Decisions ahead of the compose for which an evicted texture goes back to the readers.
    static constexpr std::size_t reoffer_decisions = 32;

    // The read-ahead already walks the drawn surfaces in compose order. Remember
    // every decision that might need a key: which held texture is needed last, and
    // which evicted one the readers should decode again. These are hints only. An
    // unplanned request still runs its loader.
    void plan_use(const std::string& path, const scene::TextureProcessing processing, const std::size_t decision) {
        if (path.empty()) return;
        const auto folded = core::to_lower(key(path, processing));
        last_use_[folded] = decision;
        auto& uses = uses_[folded];
        if (!uses.empty() && uses.back() == decision) return;
        uses.push_back(decision);
        plan_[decision].push_back({path, processing, folded});
    }

    // `drain` (the menu battle) also releases finished pixels before the budget fills.
    void begin_decision(const std::size_t decision, const bool drain = true) {
        decision_ = decision;
        reoffer_upcoming();
        if (!drain) return;
        // The menu can have hundreds of MiB of finished pixels while the
        // renderer builds the rest of the fleet. Periodically drain those,
        // leaving attachments outside the hull plan to the ordinary budget.
        if (last_use_.empty() || decision == 0 || decision % 8 != 0) return;
        const auto tail = stats_.budget_bytes / 8;
        auto cursor = order_.end();
        while (stats_.held_bytes > tail && cursor != order_.begin()) {
            const auto victim = std::prev(cursor);
            cursor = !victim->planned || victim->last_decision >= decision ? victim : evict(victim, 1U);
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
            note_ask(*found->second);
            order_.splice(order_.begin(), order_, found->second);
            ++stats_.hits;
            return found->second->texture;
        }
        std::optional<assets::Texture> decoded = load();
        if (!decoded) return nullptr;
        ++stats_.decodes;
        if (const auto gone = evicted_.find(path); gone != evicted_.end()) {
            ++stats_.redecodes;
            if ((gone->second.flags & 1U) != 0) ++stats_.redecodes_after_drain;
            if ((gone->second.flags & 2U) != 0) ++stats_.redecodes_planned_later;
            evicted_.erase(gone);
        }
        auto texture = std::make_shared<const assets::Texture>(std::move(*decoded));
        const std::uint64_t bytes = payload_bytes(*texture);
        const auto planned = last_use_.find(path);
        order_.push_front({path, texture, bytes, planned == last_use_.end() ? decision_ : planned->second,
                           planned != last_use_.end() && planned->second >= decision_});
        index_.emplace(path, order_.begin());
        note_ask(order_.front());
        stats_.held_bytes += bytes;
        // The newest entry always stays: one texture over the budget is held until the next request replaces it.
        while (stats_.held_bytes > stats_.budget_bytes && order_.size() > 1) {
            evict(last_use_.empty() ? std::prev(order_.end()) : furthest_next_use());
        }
        if (stats_.held_bytes > stats_.peak_held_bytes) stats_.peak_held_bytes = stats_.held_bytes;
        return texture;
    }

    // Where a miss gets its decode: a read-ahead (scene::TexturePrefetch, owned by the caller and outliving its use here)
    // when one is set, else assets::load_texture on the calling thread. Same result either way, except that `processing`
    // (a mip chain, tens of milliseconds for a 2048 texture) is only ever applied beside a read-ahead: without one (a
    // reinforcement composed during the battle, the Safe render thread) the texture is returned as decoded and only names
    // the chain it is to get. The renderer has a worker make that and draws the authored levels meanwhile, so no
    // gameplay-time step grows by the chain's cost.
    void set_prefetch(scene::TexturePrefetch* prefetch) noexcept { prefetch_ = prefetch; }
    [[nodiscard]] core::Result<assets::Texture> decode(const vfs::Vfs& filesystem, const std::string_view path,
        const scene::TextureProcessing processing = scene::TextureProcessing::none) const {
        auto decoded = prefetch_ ? prefetch_->acquire(path, processing) : load_texture_for_play(filesystem, path, processing);
        // GM-01: a live append or fallback decode missed the reader's digest pass. Hash once
        // after choosing the pending chain, before sharing the immutable pixels across surfaces.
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
    const vfs::Vfs* mount_{};
    struct Entry final {
        std::string path;
        std::shared_ptr<const assets::Texture> texture;
        std::uint64_t bytes{};
        std::size_t last_decision{};
        bool planned{};
        std::optional<std::size_t> last_asked{}; // the decision that asked for it last
        std::uint32_t outside_plan{};          // decisions that asked for it although the plan does not list them
    };

    // The first planned use of `path` at or after the current decision, or none.
    [[nodiscard]] std::optional<std::size_t> next_use(const std::string& path) const {
        const auto uses = uses_.find(path);
        if (uses == uses_.end()) return std::nullopt;
        const auto next = std::lower_bound(uses->second.begin(), uses->second.end(), decision_);
        return next == uses->second.end() ? std::nullopt : std::optional(*next);
    }

    void note_ask(Entry& entry) {
        if (entry.last_asked == decision_) return;
        entry.last_asked = decision_;
        if (!last_use_.empty() && next_use(entry.path) != decision_) ++entry.outside_plan;
    }

    // The held entry whose next planned use is furthest away (the plan lists the uses of a texture in compose order), never
    // the newest. A texture the current decision asked for or still draws stays: its later surfaces, damage decals and
    // attached weapon models name the same hull textures. An entry with no use left goes first, the oldest first, unless
    // several decisions asked for it outside the plan (the shield textures every ship type names): the plan cannot say
    // when it is needed again, so it counts as needed some decisions ahead.
    [[nodiscard]] std::list<Entry>::iterator furthest_next_use() {
        constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
        constexpr std::size_t shared_distance = 64;
        auto best = std::prev(order_.end());
        std::size_t best_distance = 0;
        for (auto it = std::prev(order_.end()); it != order_.begin(); --it) { // the newest stays
            std::size_t distance = none;
            if (it->last_asked == decision_) distance = 0;
            else if (const auto next = next_use(it->path)) distance = *next - decision_;
            else if (it->outside_plan >= 2) distance = shared_distance;
            if (distance > best_distance) { best = it; best_distance = distance; }
            if (distance == none) break; // the oldest with no use left
        }
        return best;
    }

    struct PlannedUse final {
        std::string path;
        scene::TextureProcessing processing{};
        std::string key; // as held: lower case with the processing suffix
    };
    struct Evicted final {
        unsigned flags{};
        std::optional<std::size_t> reoffered_for; // the decision the readers were last asked to decode it for
    };

    // An evicted texture the plan names again soon is decoded by the readers beside the compose, not by the compose
    // step that asks. Only the next few decisions: the readers' window is small and nearer textures must not wait.
    void reoffer_upcoming() {
        if (prefetch_ == nullptr || evicted_.empty()) return;
        for (auto at = plan_.lower_bound(decision_); at != plan_.end() && at->first <= decision_ + reoffer_decisions; ++at) {
            for (const PlannedUse& use : at->second) {
                const auto gone = evicted_.find(use.key);
                if (gone == evicted_.end()) continue;
                if (gone->second.reoffered_for && *gone->second.reoffered_for >= decision_) continue;
                gone->second.reoffered_for = at->first;
                prefetch_->offer(use.path, at->first, use.processing);
                ++stats_.reoffered;
            }
        }
    }

    std::list<Entry>::iterator evict(const std::list<Entry>::iterator victim, const unsigned cause = 0U) {
        unsigned flags = cause;
        if (next_use(victim->path)) flags |= 2U;
        evicted_[victim->path] = {flags, std::nullopt};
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
    std::unordered_map<std::string, Evicted> evicted_; // not held now; erased when decoded again
    std::unordered_map<std::string, std::size_t> last_use_;
    std::unordered_map<std::string, scene::TextureProcessing> shader_chains_;
    std::unordered_map<std::string, std::vector<std::size_t>> uses_;
    std::map<std::size_t, std::vector<PlannedUse>> plan_; // by decision, in compose order
    std::size_t decision_{};
    Stats stats_;
    scene::TexturePrefetch* prefetch_{};
};

// Budget of the initial compose's texture hold: 512 MiB holds the textures of the largest single BFC model (12 x 4096^2
// BC2 = 256 MiB) twice over, and cut the sampled load peak of the BFC skirmish on the GTX 970 by 1.6 GB (docs/performance/
// memory-attribution.md, "Compose texture release").
inline constexpr std::uint64_t compose_texture_default_budget_bytes = 512ULL << 20U;

} // namespace eawr::presentation::godot_backend
