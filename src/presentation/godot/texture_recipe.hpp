#pragma once

#include "eawr/assets/assets.hpp"
#include "upload_identity.hpp"
#include "gpu_memory_ledger.hpp"
#include "upload_identity_pool.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <future>
#include <mutex>
#include <vector>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// The loader's captured content owner must outlive this recipe. A generated or
// transformed texture keeps its snapshot unless the loader reproduces it exactly.
// One exception: a texture whose mip chain was generated after loading (assets::Source::authored_levels, #5989) is
// verified against its file's authored levels alone and then released like any other. A later read gives those authored
// levels back, never the generated ones: regenerating a chain costs tens of milliseconds a texture on the thread that
// asks, which a re-admission during play must not pay. The generated levels return with the next load.
using TextureLoader = std::function<std::optional<assets::Texture>(const assets::Source&)>;

class TextureRecipe final {
    struct State {
        std::shared_ptr<const assets::Texture> retained;
        TextureLoader loader;
        assets::Source source;
        UploadIdentity identity{};
        std::shared_future<UploadIdentity> verify;
        std::shared_ptr<std::atomic<bool>> verdict;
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
        verified_ = true;
        if (!state_->loader || state_->retained->source.logical_path.empty()) { state_->loader = {}; return; }
        if (pool != nullptr && async_verify_enabled()) {
            submit_verify(*pool);
            settle_ready();
            return;
        }
        auto decoded = state_->loader(state_->retained->source);
        const std::size_t levels = state_->retained->source.authored_levels != 0 ? state_->retained->source.authored_levels : state_->retained->mips.size();
        if (!decoded || !same_content(*state_->retained, *decoded, levels)) { state_->loader = {}; return; }
        state_->source = state_->retained->source;
        state_->identity = identity(*decoded);
        state_->retained.reset();
    }

    // Frame thread: what a worker needs to read this texture, after any pending verification; empty when it can no
    // longer be read. The reader touches only its own copies.
    [[nodiscard]] std::function<std::shared_ptr<const assets::Texture>()> reader() const {
        settle_through(this);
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
        const std::size_t levels = state_->retained->source.authored_levels != 0 ? state_->retained->source.authored_levels : state_->retained->mips.size();
        std::size_t cost = 0;
        for (const auto& mip : state_->retained->mips) cost += mip.bytes.size();
        state_->verdict = std::make_shared<std::atomic<bool>>(false);
        // Serialize admission and registration so concurrent submissions have the same order in both queues.
        std::lock_guard lock(registry_mutex());
        state_->verify = pool.submit_job([loader = state_->loader, snap = state_->retained, verdict = state_->verdict, levels] {
            auto decoded = loader(snap->source);
            if (!decoded || !same_content(*snap, *decoded, levels)) return UploadIdentity{};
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
        state.source = state.retained->source;
        state.identity = id;
        state.retained.reset();
    }
    [[nodiscard]] static UploadIdentity identity(const assets::Texture& texture) {
        UploadIdentityWriter writer;
        write_texture(writer, texture);
        writer.scalar(texture.has_alpha);
        writer.scalar(texture.source_origin);
        for (const auto& mip : texture.mips) {
            writer.scalar(mip.width);
            writer.scalar(mip.height);
            writer.scalar(mip.row_pitch);
        }
        return writer.digest();
    }
    // The first `levels` levels of `a` against all of `b`, which must hold exactly that many.
    [[nodiscard]] static bool same_content(const assets::Texture& a, const assets::Texture& b, const std::size_t levels) {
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
