#include "eawr/platform/model_facts.hpp"

#include "eawr/assets/model_facts.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/host_probe.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <span>

namespace eawr::platform {
namespace {

constexpr std::string_view key_domain = "eawr-model-facts-key/v1";
constexpr std::string_view hash_key_domain = "eawr-file-hash-key/v1";

// The winning source of a path with its key and stamp, or nothing when records for it cannot be trusted (missing file, a
// preparation view that hides native locations).
std::optional<ModelFactsProvider::Resolved> resolve_source(const vfs::Vfs& filesystem, const std::string_view path,
                                                           const std::string_view domain) {
    const auto record = filesystem.stat(path);
    if (!record) return std::nullopt;
    const auto stamp = filesystem.source_stamp(record.value());
    if (!stamp) return std::nullopt;
    ModelFactsProvider::Resolved resolved;
    const std::array<std::string_view, 5> parts{record.value().canonical_path, vfs::to_string(record.value().origin),
        record.value().layer_id, record.value().source_id, stamp->container};
    resolved.key = derived_key(domain, parts);
    resolved.stamp = {stamp->container_size, stamp->container_mtime, stamp->entry_offset, record.value().size};
    resolved.source = assets::source_from(record.value());
    return resolved;
}

std::string hex_of(const std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        text.push_back(digits[byte >> 4U]);
        text.push_back(digits[byte & 15U]);
    }
    return text;
}

// scene::FileHashCache over the process store (kind 3 records). A record is served only for the stamp it was written under AND
// for bytes whose content check equals the one stored beside the digest (the stamp is metadata only: a same-size, same-time
// replacement passes it, not the check); a body of the wrong length is a miss, and the caller hashes the bytes as before.
class StoreFileHashCache final : public scene::FileHashCache {
public:
    explicit StoreFileHashCache(std::shared_ptr<DerivedStore> store) : store_(std::move(store)) {}
    std::string lookup(const vfs::Vfs& filesystem, const std::string_view logical_path,
                       const std::span<const std::byte> bytes) override {
        if (filesystem.has_content_contract()) return {};
        const auto resolved = resolve_source(filesystem, logical_path, hash_key_domain);
        if (!resolved) return {};
        const auto body = store_->lookup(assets::file_hash_kind, resolved->key, resolved->stamp);
        if (!body || body->size() != assets::file_hash_record_bytes) return {};
        std::uint64_t check = 0;
        for (std::size_t i = 0; i < assets::file_hash_check_bytes; ++i)
            check |= static_cast<std::uint64_t>((*body)[assets::file_hash_body_bytes + i]) << (8U * i);
        if (check != assets::file_content_check(bytes)) return {};
        return hex_of(std::span<const std::uint8_t>(body->data(), assets::file_hash_body_bytes));
    }
    void record(const vfs::Vfs& filesystem, const std::string_view logical_path, const std::span<const std::byte> bytes,
                const std::string_view sha256_hex) override {
        if (filesystem.has_content_contract() || sha256_hex.size() != 2 * assets::file_hash_body_bytes) return;
        const auto resolved = resolve_source(filesystem, logical_path, hash_key_domain);
        if (!resolved) return;
        std::array<std::uint8_t, assets::file_hash_record_bytes> body{};
        for (std::size_t i = 0; i < assets::file_hash_body_bytes; ++i) {
            std::uint8_t value = 0;
            for (std::size_t half = 0; half < 2; ++half) {
                const char c = sha256_hex[i * 2 + half];
                if (c >= '0' && c <= '9') value = static_cast<std::uint8_t>((value << 4U) | static_cast<unsigned>(c - '0'));
                else if (c >= 'a' && c <= 'f') value = static_cast<std::uint8_t>((value << 4U) | static_cast<unsigned>(c - 'a' + 10));
                else return; // not a lower-case hex digest: nothing to remember
            }
            body[i] = value;
        }
        const auto check = assets::file_content_check(bytes);
        for (std::size_t i = 0; i < assets::file_hash_check_bytes; ++i)
            body[assets::file_hash_body_bytes + i] = static_cast<std::uint8_t>((check >> (8U * i)) & 0xffU);
        (void)store_->put(assets::file_hash_kind, resolved->key, resolved->stamp, body);
    }
private:
    std::shared_ptr<DerivedStore> store_;
};

} // namespace

struct ModelFactsProvider::Slot final {
    bool resolve_done{};
    std::optional<Resolved> resolved;
    std::unique_ptr<assets::Model> projection;
};

ModelFactsProvider::ModelFactsProvider(std::shared_ptr<DerivedStore> store, Backend backend)
    : store_(std::move(store)), backend_(std::move(backend)) {}

ModelFactsProvider::~ModelFactsProvider() = default;

ModelFactsProvider::Slot& ModelFactsProvider::slot(const std::string_view logical_path) {
    auto found = slots_.find(logical_path);
    if (found == slots_.end()) found = slots_.emplace(std::string(logical_path), std::make_unique<Slot>()).first;
    Slot& entry = *found->second;
    if (!entry.resolve_done) {
        entry.resolve_done = true;
        if (store_ && backend_.resolve) {
            // The clock is read only for a detailed load trace (--eawr-load-detail); otherwise this costs nothing.
            const bool timed = core::gc_load::detail.load(std::memory_order_relaxed);
            const auto started = timed ? core::host::monotonic_ns() : 0;
            entry.resolved = backend_.resolve(logical_path);
            if (timed) stats_.resolve_ns += static_cast<std::uint64_t>(core::host::monotonic_ns() - started);
        }
        if (!entry.resolved) ++stats_.unresolved;
    }
    return entry;
}

bool ModelFactsProvider::has_valid(const std::string_view logical_path) {
    std::lock_guard lock(mutex_);
    Slot& entry = slot(logical_path);
    if (entry.projection) return true;
    return entry.resolved && store_->contains(assets::model_facts_kind, entry.resolved->key, entry.resolved->stamp);
}

const assets::Model* ModelFactsProvider::model(const std::string_view logical_path) {
    std::lock_guard lock(mutex_);
    ++stats_.requests;
    Slot& entry = slot(logical_path);
    if (entry.projection) return entry.projection.get();
    if (entry.resolved) {
        const bool timed = core::gc_load::detail.load(std::memory_order_relaxed);
        const auto started = timed ? core::host::monotonic_ns() : 0;
        if (const auto body = store_->lookup(assets::model_facts_kind, entry.resolved->key, entry.resolved->stamp)) {
            if (auto decoded = assets::decode_model_facts(*body, entry.resolved->source)) {
                entry.projection = std::make_unique<assets::Model>(std::move(decoded->model));
                if (timed) stats_.lookup_ns += static_cast<std::uint64_t>(core::host::monotonic_ns() - started);
                ++stats_.hits;
                core::load_profile::count(core::load_profile::Counter::facts_hits);
                return entry.projection.get();
            }
            ++stats_.records_invalid;
        }
        if (timed) stats_.lookup_ns += static_cast<std::uint64_t>(core::host::monotonic_ns() - started);
    }
    ++stats_.misses;
    core::load_profile::count(core::load_profile::Counter::facts_misses);
    const assets::Model* full = backend_.decode(logical_path);
    if (full == nullptr) ++stats_.not_loadable;
    if (full == nullptr || !entry.resolved) return full;
    // Resolve again after the decode and record only when key and stamp are unchanged. The stamp is the container stamp as
    // of the mount (size and time are memoized there), so a file edited mid-session is picked up at the next launch, like
    // every other mounted file the session already read; nothing is stat'ed again on the hot path.
    const auto again = backend_.resolve(logical_path);
    if (!again || again->key != entry.resolved->key || !(again->stamp == entry.resolved->stamp)) {
        ++stats_.stamp_changed;
        return full;
    }
    const std::string sha = backend_.sha256 ? backend_.sha256(logical_path) : std::string{};
    if (auto record = assets::encode_model_facts(*full, sha.size() == 64 ? std::string_view(sha) : std::string_view{})) {
        if (store_->put(assets::model_facts_kind, entry.resolved->key, entry.resolved->stamp, *record)) {
            ++stats_.puts;
            core::load_profile::count(core::load_profile::Counter::facts_puts);
        } else {
            ++stats_.puts_skipped; // refused by the store (over its record size limit): decoded again next time
        }
    } else {
        ++stats_.puts_skipped;
    }
    return full;
}

ModelFactsProvider::Stats ModelFactsProvider::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

void ModelFactsProvider::finish() {
    if (store_) store_->flush();
}

ModelFactsProvider::Backend make_vfs_model_facts_backend(const vfs::Vfs& filesystem, scene::VfsAssetCache& cache) {
    return make_vfs_model_facts_backend(filesystem, [&cache](const std::string_view path) { return cache.model(path); });
}

ModelFactsProvider::Backend make_vfs_model_facts_backend(const vfs::Vfs& filesystem,
                                                         std::function<const assets::Model*(std::string_view)> decode) {
    ModelFactsProvider::Backend backend;
    // A preparation view (a multiplayer content contract) hides native locations: records are never used there.
    backend.resolve = [&filesystem](const std::string_view path) { return resolve_source(filesystem, path, key_domain); };
    backend.decode = std::move(decode);
    return backend;
}

namespace {
std::mutex store_mutex;
std::shared_ptr<DerivedStore> process_store;
} // namespace

std::string model_facts_epoch_identity() {
    return std::string(core::build_identity()) + "+facts" + model_facts_code_id();
}

std::string model_facts_stats_line() {
    const auto store = model_facts_store();
    return store ? format_derived_store_stats(store->stats()) : std::string{};
}

void configure_model_facts_cache(const std::string& folder_utf8) {
    DerivedStoreOptions options;
    options.folder_utf8 = folder_utf8;
    options.epoch = derived_epoch("eawr-model-facts/v1", model_facts_epoch_identity());
    options.facts_format = assets::model_facts_format;
    auto store = std::make_shared<DerivedStore>(std::move(options));
    store->begin_open();
    std::shared_ptr<DerivedStore> previous;
    {
        std::lock_guard lock(store_mutex);
        previous = std::move(process_store);
        process_store = store;
    }
    // The model receipt hash (kind 3) is served from the same store to every asset cache of the process.
    scene::set_file_hash_cache(std::make_shared<StoreFileHashCache>(std::move(store)));
    if (previous) previous->finish();
}

std::shared_ptr<DerivedStore> model_facts_store() {
    std::lock_guard lock(store_mutex);
    return process_store;
}

void shutdown_model_facts_cache() {
    std::shared_ptr<DerivedStore> store;
    {
        std::lock_guard lock(store_mutex);
        store = std::move(process_store);
    }
    scene::set_file_hash_cache(nullptr);
    if (store) store->finish();
}

ModelFactsScope::ModelFactsScope(const vfs::Vfs& filesystem, scene::VfsAssetCache& cache, const bool use_store)
    : fallback_(cache.access().model) {
    if (!use_store) {
        // A multiplayer load neither reads nor writes any record of the store, the model file hashes included.
        hash_cache_ = &cache;
        hash_cache_was_enabled_ = cache.file_hash_cache_enabled();
        cache.set_file_hash_cache_enabled(false);
        return;
    }
    if (auto store = model_facts_store())
        provider_ = std::make_unique<ModelFactsProvider>(std::move(store), make_vfs_model_facts_backend(filesystem, cache));
}

ModelFactsScope::ModelFactsScope(const vfs::Vfs& filesystem, units::ModelLookup decode, const bool use_store)
    : fallback_(decode) {
    if (!use_store) return;
    if (auto store = model_facts_store())
        provider_ = std::make_unique<ModelFactsProvider>(std::move(store), make_vfs_model_facts_backend(filesystem, std::move(decode)));
}

ModelFactsScope::~ModelFactsScope() {
    finish();
    if (hash_cache_) hash_cache_->set_file_hash_cache_enabled(hash_cache_was_enabled_);
}

units::ModelLookup ModelFactsScope::lookup() {
    if (!provider_) return fallback_;
    return [provider = provider_.get()](const std::string_view path) { return provider->model(path); };
}

void ModelFactsScope::wire_hints(units::LoadInput& input, std::function<void(const std::string&)> offer,
                                 std::function<void(const std::string&)> taken, std::function<void(const std::string&)> skipped) {
    if (!provider_) {
        input.model_hint = std::move(offer);
        input.model_taken = std::move(taken);
        input.model_skipped = std::move(skipped);
        return;
    }
    // A model with a record is not read at all, so it is not offered to the decode-ahead; the later taken/skipped calls
    // only reach what was offered (a record written meanwhile must not turn an offered path into an unoffered one).
    input.model_hint = [this, offer = std::move(offer)](const std::string& path) {
        if (provider_->has_valid(path)) {
            core::load_profile::count(core::load_profile::Counter::facts_hints_skipped);
            return;
        }
        offered_.insert(path);
        offer(path);
    };
    input.model_taken = [this, taken = std::move(taken)](const std::string& path) {
        if (offered_.contains(path)) taken(path);
    };
    input.model_skipped = [this, skipped = std::move(skipped)](const std::string& path) {
        if (offered_.contains(path)) skipped(path);
    };
}

ModelFactsProvider::Stats ModelFactsScope::stats() const { return provider_ ? provider_->stats() : ModelFactsProvider::Stats{}; }

void ModelFactsScope::finish() {
    if (provider_) provider_->finish();
}

} // namespace eawr::platform
