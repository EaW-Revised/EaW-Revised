#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_digest.hpp"
#include "upload_identity.hpp"
#include "gpu_memory_ledger.hpp"
#include "upload_identity_pool.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <vector>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// GM-04: limit the additional work between submits even when a whole fleet
// arrives together. Count each new stream job at full size, before mip drops.
// Running out only postpones a request until the ordinary visibility pass.
struct ArrivalTextureWindow final {
    unsigned jobs_left{8};
    std::uint64_t bytes_left{128ULL << 20U};

    [[nodiscard]] bool admit(const std::uint64_t bytes) {
        if (!jobs_left || !bytes || bytes > bytes_left) return false;
        --jobs_left;
        bytes_left -= bytes;
        return true;
    }
};

// The loader's captured content owner must outlive this recipe. A generated or
// transformed texture keeps its snapshot unless the loader reproduces it exactly.
// A texture whose mip chain was generated after loading (assets::Source::authored_levels, #5989) is released too. What the
// loader gives back decides how it is verified:
//  - the file's authored levels alone: those must match. A later read gives them back, never the generated ones, so a
//    re-admission during play does not pay for a new chain (tens of milliseconds a texture on the thread that asks). The
//    generated levels return with the next load.
//  - as many levels as were uploaded (the space renderer's loader completes the chain): every level must match, and a later
//    read gives exactly the uploaded pixels. A chain the loader makes in another way keeps the snapshot.
using TextureLoader = std::function<std::optional<assets::Texture>(const assets::Source&)>;

class TextureRecipe final {
    struct State {
        std::shared_ptr<const assets::Texture> retained;
        TextureLoader loader;
        assets::Source source;
        UploadIdentity identity{};
        std::shared_future<UploadIdentity> verify;
        std::shared_ptr<std::atomic<bool>> verdict;
        bool keep{};                                  // keep_generated()
        std::shared_future<UploadIdentity> restore;   // valid while a released snapshot is on its way back
        std::shared_ptr<std::shared_ptr<const assets::Texture>> restored;
        [[nodiscard]] bool generated() const { return (retained ? retained->source : source).authored_levels != 0; }
    };
public:
    TextureRecipe(const assets::Texture& texture, TextureLoader loader, const GpuItem item,
                  const std::shared_ptr<const assets::Texture>& cached = {})
        : state_(std::make_shared<State>()), item_(item) {
        // Only share the exact immutable input that was hashed for this item.
        state_->retained = cached.get() == &texture ? cached : std::make_shared<const assets::Texture>(texture);
        state_->loader = std::move(loader);
    }

    TextureRecipe(const TextureRecipe&) = delete;
    TextureRecipe& operator=(const TextureRecipe&) = delete;
    ~TextureRecipe() = default;

    // Asynchronous verification runs the post-upload reload/compare/identity on the
    // upload identity pool instead of the uploading thread. The snapshot stays until the verdict is applied.
    [[nodiscard]] static std::atomic<bool>& async_verify_flag() {
        static std::atomic<bool> on{true};
        return on;
    }
    [[nodiscard]] static bool async_verify_enabled() { return async_verify_flag().load(std::memory_order_relaxed); }
    static void set_async_verify(const bool on) { async_verify_flag().store(on, std::memory_order_relaxed); }

    [[nodiscard]] const GpuItem& item() const { return item_; }

    [[nodiscard]] const assets::Texture* retained() const { settle_ready(); return state_->retained.get(); }
    // The retained snapshot, shared, or a copy of `fallback` once the snapshot was released after a verified upload.
    // Never null. One settle only: a verdict applied on a second call would release the snapshot between a null check and
    // its use, so no accessor hands out the retained pointer by reference.
    [[nodiscard]] std::shared_ptr<const assets::Texture> snapshot_or_copy(const assets::Texture& fallback) const {
        settle_ready();
        auto kept = state_->retained;
        return kept ? kept : std::make_shared<const assets::Texture>(fallback);
    }

    // The stored item, but only for the retained snapshot it was made from. A re-read after upload gives the authored
    // levels alone (see above), whose pixels hash differently from a generated chain: it must be keyed by its own item.
    [[nodiscard]] const GpuItem* item_for(const assets::Texture* read) const {
        return read != nullptr && read == state_->retained.get() ? &item_ : nullptr;
    }

    // Where the pixels came from, also after the CPU snapshot was released (texture census).
    [[nodiscard]] const assets::Source& source() const { settle_ready(); return state_->retained ? state_->retained->source : state_->source; }

    // Called only after successful GPU admission. Verify once, without retaining
    // the decoded control, then release every mip allocation of the snapshot.
    void uploaded(UploadIdentityPool* pool = nullptr) {
        if (verified_ || !state_->retained) return;
        if (state_->keep && state_->generated()) return;
        verified_ = true;
        if (!state_->loader || state_->retained->source.logical_path.empty()) { state_->loader = {}; return; }
        if (pool != nullptr && async_verify_enabled()) {
            submit_verify(*pool);
            settle_ready();
            return;
        }
        auto decoded = state_->loader(state_->retained->source);
        if (!decoded || !same_content(*state_->retained, *decoded)) { state_->loader = {}; return; }
        state_->source = state_->retained->source;
        state_->identity = identity(*decoded);
        state_->retained.reset();
    }

    // Frame thread. While the resources of a scene do not fit the card they leave it and come back during play
    // (ResourceResidency), and what comes back is read in that frame. Making the smaller levels of a texture again takes far
    // too long for that, so from here on this texture keeps its snapshot. One already released is read back on `pool`:
    // restored() turns true when it is here, and nothing may leave the card before that.
    void keep_generated(UploadIdentityPool& pool) {
        std::lock_guard lock(registry_mutex());
        if (state_->keep) return;
        state_->keep = true; // a verification still under way then ends without the release
        if (state_->retained || !state_->loader || !state_->generated()) return;
        state_->restored = std::make_shared<std::shared_ptr<const assets::Texture>>();
        state_->restore = pool.submit_job([loader = state_->loader, source = state_->source, expected = state_->identity,
                                              restored = state_->restored] {
            auto decoded = loader(source);
            if (!decoded) return UploadIdentity{};
            const UploadIdentity found = identity(*decoded);
            if (found == expected) *restored = std::make_shared<const assets::Texture>(std::move(*decoded));
            return found;
        }, 0U, false);
    }
    [[nodiscard]] bool restored() const {
        if (!state_->restore.valid()) return true;
        if (state_->restore.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        take_restored();
        return true;
    }

    // GM-01: starting a live hull's stream must not wait for verification of its
    // reload recipe. Share the immutable upload while that verdict is pending.
    // Once released, only a normal identity-checked read may supply the pixels.
    [[nodiscard]] std::function<std::shared_ptr<const assets::Texture>()> arrival_reader() const {
        if (state_->verify.valid() && state_->retained) return [kept = state_->retained] { return kept; };
        return reader();
    }

    // Frame thread: what a worker needs to read this texture, after any pending verification; empty when it can no
    // longer be read. The reader touches only its own copies.
    [[nodiscard]] std::function<std::shared_ptr<const assets::Texture>()> reader() const {
        settle_through(this);
        take_restored();
        if (state_->retained) return [kept = state_->retained] { return kept; };
        if (!state_->loader) return {};
        return [loader = state_->loader, source = state_->source, expected = state_->identity]()
                   -> std::shared_ptr<const assets::Texture> {
            auto decoded = loader(source);
            if (!decoded || identity(*decoded) != expected) return {};
            return std::make_shared<const assets::Texture>(std::move(*decoded));
        };
    }

    [[nodiscard]] std::shared_ptr<const assets::Texture> read() const {
        settle_through(this);
        take_restored();
        if (state_->retained) return state_->retained;
        if (!state_->loader) return {};
        auto decoded = state_->loader(state_->source);
        // Loose content can change after loading. Fail admission rather than
        // silently restore different pixels under the original upload identity.
        if (!decoded || identity(*decoded) != state_->identity) return {};
        return std::make_shared<const assets::Texture>(std::move(*decoded));
    }

    // The registry lock protects recipe lifetime and serializes ordered commits, including destruction.
    static void settle_ready() { settle_ordered({}, false); }
    static void settle_all() { settle_ordered({}, true); }

private:
    // Waits for a snapshot that is on its way back. A file that changed meanwhile gives none: the read then refuses it.
    void take_restored() const {
        if (!state_->restore.valid()) return;
        const auto coming = std::exchange(state_->restore, {});
        const auto back = std::exchange(state_->restored, {});
        static_cast<void>(coming.get());
        state_->retained = *back;
    }
    static std::mutex& registry_mutex() { static std::mutex m; return m; }
    static std::vector<std::shared_ptr<State>>& registry() { static std::vector<std::shared_ptr<State>> r; return r; }
    static void settle_through(const TextureRecipe* target) { settle_ordered(target->state_, true); }
    static void settle_ordered(const std::shared_ptr<State>& target, const bool block) {
        std::unique_lock lock(registry_mutex());
        auto& r = registry();
        // If this recipe has no pending verdict, don't wait for unrelated work.
        if (target && std::find(r.begin(), r.end(), target) == r.end()) return;
        while (!r.empty()) {
            auto recipe = r.front();
            if (!block && recipe->verify.wait_for(std::chrono::seconds(0)) != std::future_status::ready) break;
            r.erase(r.begin());
            apply_verdict(*recipe);
            if (recipe == target) break;
        }
    }
    void submit_verify(UploadIdentityPool& pool) {
        std::size_t cost = 0;
        for (const auto& mip : state_->retained->mips) cost += mip.bytes.size();
        state_->verdict = std::make_shared<std::atomic<bool>>(false);
        // Serialize admission and registration so concurrent submissions have the same order in both queues.
        std::lock_guard lock(registry_mutex());
        state_->verify = pool.submit_job([loader = state_->loader, snap = state_->retained, verdict = state_->verdict] {
            auto decoded = loader(snap->source);
            if (!decoded || !same_content(*snap, *decoded)) return UploadIdentity{};
            verdict->store(true, std::memory_order_release);
            return identity(*decoded);
        }, cost, true);
        registry().push_back(state_);
    }
    // Remove the future before get: exceptions propagate without leaving a stale registry entry.
    static void apply_verdict(State& state) {
        auto future = std::move(state.verify);
        const auto verdict = std::move(state.verdict);
        const auto id = future.get();
        if (!verdict->load(std::memory_order_acquire)) { state.loader = {}; return; }
        if (state.keep && state.generated()) return;
        state.source = state.retained->source;
        state.identity = id;
        state.retained.reset();
    }
    // What a later read must still match (loose content can change on disk). The digest pair that already keys the shared GPU
    // textures, over every stored byte, plus the fields it leaves out. Not cryptographic: it notices a changed file, it does
    // not resist a forged one, and nothing outside this process reads it. A SHA-256 here took nearly half of the pool's
    // time in a battle load. Always from the pixels: a digest the texture carries is what this must be able to refute.
    [[nodiscard]] static UploadIdentity identity(const assets::Texture& texture) {
        const assets::TextureDigest pixels = assets::compute_texture_digest(texture);
        assets::ContentDigest layout;
        layout.scalar(texture.has_alpha);
        layout.scalar(texture.source_origin);
        for (const auto& mip : texture.mips) {
            layout.scalar(mip.width);
            layout.scalar(mip.height);
            layout.scalar(mip.row_pitch);
        }
        const std::array<std::uint64_t, 4> words{pixels.key, pixels.check, layout.value(), texture.mips.size()};
        UploadIdentity result{};
        static_assert(sizeof(words) == sizeof(result));
        std::memcpy(result.data(), words.data(), sizeof(words));
        return result;
    }
    // The uploaded texture `a` against the re-read `b`, which must hold either all of a's levels or, when a's chain was
    // generated, exactly the file's authored ones.
    [[nodiscard]] static bool same_content(const assets::Texture& a, const assets::Texture& b) {
        const std::size_t levels = a.source.authored_levels != 0 && b.mips.size() != a.mips.size()
            ? a.source.authored_levels : a.mips.size();
        if (a.width != b.width || a.height != b.height || a.format != b.format
            || a.has_alpha != b.has_alpha || a.source_origin != b.source_origin
            || a.mips.size() < levels || b.mips.size() != levels) return false;
        for (std::size_t i = 0; i < levels; ++i) {
            const auto& x = a.mips[i];
            const auto& y = b.mips[i];
            if (x.width != y.width || x.height != y.height || x.row_pitch != y.row_pitch || x.bytes != y.bytes)
                return false;
        }
        return true;
    }

    std::shared_ptr<State> state_;
    GpuItem item_;
    bool verified_{};
};

} // namespace eawr::presentation::godot_backend::detail
