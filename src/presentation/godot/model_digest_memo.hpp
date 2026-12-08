#pragma once

#include "eawr/assets/assets.hpp"
#include "model_recipe.hpp"
#include "upload_identity.hpp"
#include "upload_identity_pool.hpp"

#include <algorithm>
#include <cstddef>
#include <future>
#include <memory>
#include <unordered_map>

namespace eawr::presentation::godot_backend::detail {

// The upload digest of each shared model object (#5197): every surface of one model asks for the same digest, so it is
// computed once. An entry holds its model weakly and answers only for the exact object it was made for, so a freed
// model's address being reused by another model recomputes.
class ModelDigestMemo final {
public:
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

    [[nodiscard]] UploadIdentity identity(const std::shared_ptr<const assets::Model>& model) {
        return identity(model, [](const assets::Model& value) { return model_identity(value); });
    }

    // `compute` is model_identity in production; a counting stand-in in the contract test.
    template <class Compute>
    [[nodiscard]] UploadIdentity identity(const std::shared_ptr<const assets::Model>& model, Compute&& compute) {
        if (const auto found = entries_.find(model.get()); found != entries_.end() && found->second.owner.lock() == model) {
            if (found->second.pending.valid()) {
                found->second.identity = found->second.pending.get();
                found->second.pending = {};
            }
            return found->second.identity;
        }
        if (entries_.size() >= prune_above_) {
            std::erase_if(entries_, [](const auto& entry) { return entry.second.owner.expired(); });
            // Live entries stay: the next scan waits until the table has doubled, so a large live set is not rescanned per insert.
            prune_above_ = std::max<std::size_t>(minimum_prune_above, entries_.size() * 2);
        }
        const UploadIdentity result = compute(*model);
        entries_.insert_or_assign(model.get(), Entry{model, result});
        return result;
    }

    // The digest of `model` as a future: ready at once when it is memoised, else computed by a pool worker (which keeps
    // the model alive) and memoised when asked for again. Never waits. `sync` callers of identity() still get the
    // memoised value, waiting for a digest still in flight.
    [[nodiscard]] std::shared_future<UploadIdentity> identity_async(const std::shared_ptr<const assets::Model>& model,
                                                                    UploadIdentityPool& pool) {
        if (const auto found = entries_.find(model.get()); found != entries_.end() && found->second.owner.lock() == model) {
            if (found->second.pending.valid()) return found->second.pending;
            std::promise<UploadIdentity> done;
            done.set_value(found->second.identity);
            return done.get_future().share();
        }
        auto future = pool.submit_job([model] { return model_identity(*model); }, 0U, false);
        entries_.insert_or_assign(model.get(), Entry{model, UploadIdentity{}, future});
        return future;
    }

private:
    struct Entry final {
        std::weak_ptr<const assets::Model> owner;
        UploadIdentity identity{};
        std::shared_future<UploadIdentity> pending{}; // valid while the digest is computed by identity_async
    };
    static constexpr std::size_t minimum_prune_above = 4096;
    std::size_t prune_above_{minimum_prune_above};
    std::unordered_map<const assets::Model*, Entry> entries_;
};

} // namespace eawr::presentation::godot_backend::detail
