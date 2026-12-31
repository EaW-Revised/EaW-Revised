#include "particle_reuse.hpp"
#include "particle_emitter_store.hpp"
#include "particle_submission_cache.hpp"

#include <array>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <random>

namespace {
using namespace eawr::presentation::godot_backend::detail;
using Cache = ParticleReuseCache<std::unique_ptr<int>>;

void check(const bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(EXIT_FAILURE); }
}

void particle_region_commits() {
    struct Region {
        std::array<std::uint8_t, 4> data{};
        const std::uint8_t* ptr() const { return data.data(); }
    };
    ParticleRegionCache history;
    std::array<Region, 2> vertices{}, attributes{};
    const auto changed = [&](const auto& pair) {
        return history.changed(pair, pair[history.pending()].ptr(), 2, 2);
    };
    check(changed(vertices) && changed(attributes), "first upload must submit both regions");
    history.commit(2);
    check(!changed(vertices) && !changed(attributes), "identical packed bytes need no update");
    vertices[history.pending()].data.back() = 1;
    check(changed(vertices) && !changed(attributes), "motion alone keeps the attribute region");
    vertices[history.pending()].data.back() = 0;
    attributes[history.pending()].data.front() = 2;
    check(!changed(vertices) && changed(attributes), "superseded preparation never becomes the reference");
    history.commit(2);
    check(changed(attributes), "reverting to earlier attributes submits them again");
    check(history.changed(vertices, vertices[history.pending()].ptr(), 1, 2), "live count changes refresh regions");
    history.reset();
    check(changed(vertices), "replacement surfaces forget the previous bytes");
}

void instanced_emitter_keys() {
    std::string scratch;
    std::string program(4096, 'p');
    program.append("\nfragment");
    std::string texture = "particle colour";
    const auto canonical = program + '\n' + texture + "\n-8";
    const InstancedEmitterKeys group{program, texture, -8};
    check(InstancedEmitterKeys::compose(scratch, program, texture, -8) == canonical && group.same_split(program),
        "instanced lookup matches the original priority and grouping bytes");
    const auto capacity = scratch.capacity();
    check(InstancedEmitterKeys::compose(scratch, program, texture, 7) != canonical && scratch.capacity() == capacity,
        "distinct priorities stay separate while reusing the lookup buffer");
    // Make the same joined key from a different pair. Group membership is
    // unchanged, but releasing this member must use its own asset names.
    program.resize(4096);
    texture.insert(0, "fragment\n");
    check(InstancedEmitterKeys::compose(scratch, program, texture, -8) == canonical && !group.same_split(program),
        "a grouping collision cannot release another emitter's shader or texture");
    check(group.compose(scratch) == canonical && group.texture == "particle colour",
        "the group retains its exact release and teardown keys after the original plan changes");
}

void instanced_group_order() {
    InstancedEmitterList<int> members;
    std::map<std::uint64_t, int*> oracle;
    std::array<int, 513> owners{};
    const auto join = [&](const std::uint64_t id, int& owner) {
        members.join(id, owner);
        oracle.emplace(id, &owner);
    };
    const auto leave = [&](const std::uint64_t id) {
        members.erase(id);
        oracle.erase(id);
    };
    const auto flush = [&] {
        check(members.size() == oracle.size(), "instanced count includes pending arrivals and excludes holes");
        const auto ordered = members.ordered();
        check(ordered.size() == oracle.size() && members.size() == ordered.size(), "instanced flush size");
        std::size_t index = 0;
        for (const auto& [id, emitter] : oracle) {
            check(ordered[index].first == id && ordered[index].second == emitter,
                "instanced flush preserves full ID order and current owner identity");
            ++index;
        }
    };

    // Remove the newest owner while an older arrival is waiting for its first flush.
    // A duplicate must keep the original owner even after the vector compacts.
    constexpr auto high = std::numeric_limits<std::uint64_t>::max();
    join(0, owners[0]);
    join(high, owners[1]);
    join(high - 1, owners[2]);
    leave(high);
    join(high - 1, owners[3]);
    flush();
    leave(0);
    leave(high - 1);
    flush();

    // Rejoin a hole with a different owner before flushing. Remove a queued
    // out-of-order entry before it can enter the packed list.
    join(1, owners[1]);
    join(3, owners[3]);
    join(5, owners[5]);
    leave(3);
    join(3, owners[4]);
    join(2, owners[2]);
    leave(2);
    flush();
    leave(1);
    leave(3);
    leave(5);

    // Hide half the group at once, then re-enter in reverse order. Include
    // an empty flush and a complete re-entry with recycled owner storage.
    for (std::size_t i = 0; i < owners.size(); ++i) join(i, owners[i]);
    flush();
    for (std::size_t i = 0; i < owners.size(); i += 2) leave(i);
    flush();
    for (std::size_t i = owners.size(); i-- > 0;) join(i, owners[owners.size() - 1 - i]);
    flush();
    for (std::size_t i = 0; i < owners.size(); ++i) leave(i);
    flush();
    for (std::size_t i = owners.size(); i-- > 0;) join(i, owners[i]);
    flush();

    std::mt19937_64 generator(0x5badbeefULL);
    for (std::size_t step = 0; step < 20000; ++step) {
        const auto id = (generator() % owners.size()) | ((generator() % 3) << 40);
        if (generator() % 2 == 0) leave(id);
        else join(id, owners[generator() % owners.size()]);
        if (step % 79 == 0) flush();
    }
    flush();
    flush();
}

void instanced_emitter_store() {
    struct Direct final {
        Direct() = default;
        Direct(const Direct&) = delete;
        Direct& operator=(const Direct&) = delete;
        unsigned value{};
    };
    using Store = ParticleEmitterStore<Direct>;
    Store store;
    constexpr std::uint64_t first = 41;
    auto* const initial = &store.emplace_default(first);
    initial->value = 7;
    auto* const wrapped = &store.emplace_default(first + Store::slots);
    check(wrapped->value == 0 && store.lookup_indexed(first) == initial
            && store.lookup_indexed(first + Store::slots) == wrapped,
        "default construction indexes each stable owner across an ID wrap");
    check(&store.emplace_default(first) == initial && initial->value == 7 && store.size() == 2,
        "duplicate insertion preserves the original state");
    store.erase(store.find(first + Store::slots));
    check(store.lookup_indexed(first) == initial && store.lookup(first + Store::slots) == nullptr,
        "retiring a default-constructed emitter promotes the matching old owner");
    store.erase(store.find(first));
    check(store.empty() && store.lookup(first) == nullptr, "no default-constructed node remains after retirement");
}

void emitter_store_lifetimes() {
    using Store = ParticleEmitterStore<std::unique_ptr<int>>;
    Store store;
    constexpr std::uint64_t first = 17;
    constexpr std::uint64_t other = first + Store::slots;
    constexpr std::uint64_t high = first + (std::uint64_t{1} << 40);
    check(store.lookup(first) == nullptr, "a missing ID does not create an emitter");
    auto* const original = &store.insert(first, std::make_unique<int>(1));
    auto* const newer = &store.insert(other, std::make_unique<int>(2));
    check(store.lookup(first) == original && store.lookup(other) == newer && !store.lookup(high),
        "collision preserves both emitters and checks every ID bit");
    store.erase(store.find(first));
    check(!store.lookup(first) && store.lookup(other) == newer,
        "retiring the older emitter leaves the newer occupant live");
    auto* const latest = &store.insert(high, std::make_unique<int>(3));
    store.at(other) = std::make_unique<int>(4);
    check(store.lookup(other) == newer && **newer == 4 && store.lookup(high) == latest,
        "an in-place surface restore preserves the emitter node");
    store.erase(store.find(high));
    check(!store.lookup(high) && store.lookup(other) == newer,
        "discarding the indexed prewarm emitter leaves a colliding owner reachable");
    auto* const replacement = &store.insert(first, std::make_unique<int>(5));
    check(store.size() == 2 && store.begin()->first == first && store.lookup(first) == replacement && **replacement == 5,
        "ID reuse and ordered enumeration see only current owners");
    store.erase(store.find(first));
    store.erase(store.find(other));
    check(store.empty() && !store.lookup(first) && !store.lookup(other), "teardown releases all indexed emitters");
}

void emitter_store_wrapped_owners() {
    using Store = ParticleEmitterStore<int>;
    Store store;
    constexpr std::uint64_t first = 17;
    constexpr auto second = first + Store::slots;
    constexpr auto third = second + Store::slots;
    constexpr auto alias = first + Store::older_slots; // Different primary, same secondary.
    auto* const engine = &store.insert(first, 1);
    auto* const neighbor = &store.insert(alias, 2);
    auto* const middle = &store.insert(second, 3);
    check(store.lookup_indexed(first) == engine && store.lookup_indexed(second) == middle,
        "both live generations stay indexed after wrapping the resource slots");
    auto* const projectile = &store.insert(third, 4);
    check(store.lookup_indexed(first) == engine && store.lookup_indexed(third) == projectile
        && !store.lookup_indexed(second) && store.lookup(second) == middle,
        "the oldest and latest IDs stay indexed and the middle owner falls back to the map");
    check(&store.insert(first, 5) == engine && *engine == 1 && store.lookup_indexed(third) == projectile,
        "reinserting the old ID cannot alias it across slots or displace the newest owner");
    store.erase(store.find(second));
    check(!store.lookup(second) && store.lookup_indexed(first) == engine && store.lookup_indexed(third) == projectile,
        "removing the fallback owner preserves both indexed generations");

    const auto wrapped_alias = alias + Store::slots;
    auto* const other = &store.insert(wrapped_alias, 6);
    check(store.lookup_indexed(wrapped_alias) == other && !store.lookup_indexed(alias)
        && store.lookup(alias) == neighbor && store.lookup_indexed(first) == engine,
        "a shared secondary slot cannot evict or impersonate an unrelated live ID");
    store.erase(store.find(wrapped_alias));
    check(!store.lookup(wrapped_alias) && store.lookup_indexed(first) == engine && store.lookup(alias) == neighbor,
        "erasing the other primary never moves the engine into the wrong slot");
    store.erase(store.find(third));
    auto* const next = &store.insert(wrapped_alias, 7);
    auto* const latest = &store.insert(wrapped_alias + Store::slots, 8);
    check(!store.lookup(third) && store.lookup_indexed(first) == engine && store.lookup_indexed(wrapped_alias) == next
        && store.lookup_indexed(wrapped_alias + Store::slots) == latest,
        "retiring a projectile promotes its engine and frees the secondary slot for a different pair");
    store.erase(store.find(wrapped_alias));
    check(!store.lookup(wrapped_alias) && store.lookup_indexed(wrapped_alias + Store::slots) == latest,
        "retiring a secondary owner invalidates only its full ID");
    store.erase(store.find(first));
    check(!store.lookup(first) && !store.lookup(first + (std::uint64_t{1} << 40)),
        "neither an erased ID nor a high-bit alias can resolve stale storage");
}

void matching_and_ownership() {
    Cache cache;
    const ParticleReusePolicy policy{"colour", "normal", "program", 8};
    auto first = std::make_unique<int>(17);
    auto second = std::make_unique<int>(23);
    check(cache.retain(policy, 10, first, 0) && !first, "retention transfers ownership");
    check(cache.retain(policy, 20, second, 0) && !second, "duplicate policy retains a second emitter");
    const std::array different{
        ParticleReusePolicy{"other", "normal", "program", 8},
        ParticleReusePolicy{"colour", "other", "program", 8},
        ParticleReusePolicy{"colour", "normal", "other", 8},
        ParticleReusePolicy{"colour", "normal", "program", 9}};
    for (const auto& other : different) check(!cache.take(other), "every material field qualifies reuse");
    check(cache.bytes() == 30 && cache.size() == 2, "misses preserve retained resources");
    auto taken = cache.take(policy);
    check(taken && **taken == 17 && cache.bytes() == 20, "oldest matching resource reused first");
    taken = cache.take(policy);
    check(taken && **taken == 23 && cache.bytes() == 0 && cache.size() == 0, "take releases its charge");
    check(cache.hits() == 2 && cache.misses() == 4, "deterministic reuse work counters");
}

void fitting_surface_first() {
    Cache cache;
    const ParticleReusePolicy policy{"colour", {}, "program", 0};
    for (const int size : {4, 64, 16, 32}) {
        auto value = std::make_unique<int>(size);
        check(cache.retain(policy, 1, value, 0), "surfaces of one material and several sizes are retained");
    }
    auto other = std::make_unique<int>(100);
    check(cache.retain({"other", {}, "program", 0}, 1, other, 0), "another material is retained");
    const auto holds = [](const int demand) { return [demand](const auto& value) { return *value >= demand; }; };
    auto taken = cache.take(policy, holds(10));
    check(taken && **taken == 64, "the oldest surface that fits is preferred over an older one that does not");
    taken = cache.take(policy, holds(50));
    check(taken && **taken == 4, "without a fit the oldest match still saves its material");
    std::size_t visited{};
    cache.for_each([&](auto& value) { check(*value != 0, "a visit sees retained values"); ++visited; });
    check(visited == 3 && cache.size() == 3 && cache.bytes() == 3, "a visit changes no ownership or charge");
    check(!cache.take({"missing", {}, "program", 0}, holds(1)) && cache.misses() == 1 && cache.hits() == 2,
        "a fit never crosses materials");
    cache.drain([](auto& value) { value.reset(); });
}

void bounds_and_teardown() {
    Cache cache;
    const ParticleReusePolicy policy{"colour", {}, "program", 0};
    auto value = std::make_unique<int>(5);
    check(!cache.retain(policy, std::numeric_limits<std::uint64_t>::max(), value, 0)
        && value && *value == 5, "oversized refusal preserves caller ownership");
    check(cache.retain(policy, Cache::max_bytes, value, 0), "exact byte limit admitted");
    value = std::make_unique<int>(6);
    check(!cache.retain(policy, 1, value, 0) && value, "byte overflow falls back without eviction");
    std::size_t released{};
    cache.drain([&](auto& held) { check(*held == 5, "teardown owns retained value"); held.reset(); ++released; });
    check(released == 1 && cache.size() == 0 && cache.bytes() == 0, "teardown drains ownership and charge");
    cache.drain([&](auto&) { ++released; });
    check(released == 1, "teardown is idempotent");
    for (std::size_t index = 0; index < Cache::max_emitters; ++index) {
        value = std::make_unique<int>(7);
        check(cache.retain(policy, 0, value, 0), "entry limit independent of byte charge");
    }
    value = std::make_unique<int>(8);
    check(!cache.retain(policy, 0, value, 0) && value, "entry cap bounds empty surfaces too");
    check(cache.peak_emitters() == Cache::max_emitters && cache.peak_bytes() == Cache::max_bytes,
        "high-water marks retain bounded lifetime evidence");
    auto taken = cache.take(policy);
    check(taken && cache.retain(policy, 1, value, 0), "reuse restores entry capacity");
    cache.drain([&](auto& held) { held.reset(); ++released; });
    check(released == Cache::max_emitters + 1 && cache.bytes() == 0, "every cached resource released once");
}

void charge_contracts() {
    check(particle_reuse_charge(100, 12, 12, 150, 2, 1024, 2048) == 5772,
        "GPU vertex attribute index and both texture allocations charged");
    constexpr auto limit = std::numeric_limits<std::uint64_t>::max();
    check(particle_reuse_charge(limit, 2, 0, 0, 0, 0, 0) == limit, "product overflow saturates");
    check(particle_reuse_charge(1, 1, 0, 0, 0, limit, 0) == limit, "sum overflow saturates");
    check(particle_reuse_charge(0, limit, limit, 0, limit, 0, 0) == 0, "empty geometry charge is zero");
}

void repeated_retirement_work() {
    Cache cache;
    const ParticleReusePolicy policy{"colour", {}, "program", 0};
    std::size_t creations{}, destructions{};
    for (std::size_t frame = 0; frame < 1000; ++frame) {
        std::array<std::unique_ptr<int>, 8> active;
        for (auto& resource : active) {
            if (auto retained = cache.take(policy)) resource = std::move(*retained);
            else { resource = std::make_unique<int>(1); ++creations; }
        }
        for (auto& resource : active) {
            if (!cache.retain(policy, 4096, resource, 0)) { resource.reset(); ++destructions; }
        }
        check(cache.bytes() == 8 * 4096, "repeated retirement has constant retained storage");
    }
    check(creations == 8 && destructions == 0 && cache.hits() == 999 * 8,
        "repeated lifecycle work needs only the initial resource creations");
    cache.drain([&](auto& resource) { resource.reset(); ++destructions; });
    check(creations == destructions && cache.size() == 0, "final teardown destroys each resource once");
}

void cold_retirement() {
    Cache cache;
    const ParticleReusePolicy policy{"colour", {}, "program", 0};
    for (int index = 0; index < 20; ++index) {
        auto value = std::make_unique<int>(index);
        check(cache.retain(policy, 16, value, 10), "cold retention succeeds");
    }
    std::size_t released{};
    const auto release = [&](auto& value) { value.reset(); ++released; };
    cache.expire(129, release);
    check(released == 0 && cache.size() == 20, "hot pool remains reusable before the boundary");
    auto reused = cache.take(policy);
    check(reused && **reused == 0, "hot reuse preserves oldest-match order");
    cache.expire(130, release);
    check(released == 8 && cache.size() == 11 && cache.bytes() == 176,
        "cold cleanup is bounded to eight resources and removes their byte charge");
    cache.expire(131, release);
    cache.expire(132, release);
    check(released == 19 && cache.size() == 0 && cache.bytes() == 0,
        "cold pool converges to zero without affecting the reused resource");
}

void restore_failure_backoff() {
    ParticleRestoreRetry retry;
    std::size_t attempts{}, diagnostics{};
    for (std::uint64_t frame = 0; frame < 600; ++frame) {
        if (!retry.admits(frame)) continue;
        ++attempts;
        diagnostics += retry.failed(frame) ? 1U : 0U;
    }
    check(attempts == 11 && diagnostics == 1, "persistent restore failure backs off and emits one diagnostic");
    check(!retry.admits(599), "retry does not allocate on every frame after a persistent failure");
    retry.succeeded();
    check(retry.admits(0) && retry.failed(0), "a successful restore resets both backoff and diagnostic lifetime");
}

void acquisition_scope_negative_control() {
    ParticleAssetWork work;
    work.acquired();
    check(work.total() == 1 && work.restores() == 0, "cold allocation counts outside restore");
    {
        [[maybe_unused]] const auto restore = work.restoring();
        work.acquired();
        {
            [[maybe_unused]] const auto nested = work.restoring();
            work.acquired();
        }
        check(work.restores() == 2, "negative control detects acquisitions in a restore scope");
    }
    work.acquired();
    check(work.total() == 4 && work.restores() == 2, "scope teardown restores ordinary acquisition accounting");
}

void empty_residency_lifetime() {
    using Policy = ParticleResidencyPolicy;
    check(Policy::defer_draw(false, false), "a transparent emitter owns no draw before its first geometry");
    check(!Policy::defer_draw(true, false) && !Policy::defer_draw(false, true) && !Policy::defer_draw(true, true),
        "opaque sorting identities and fog registrations keep their creation at spawn");
    check(Policy::keep_identity(false, true), "opaque dwell preserves sorting identities");
    check(Policy::keep_identity(false, false, true),
        "resumable fog owners preserve their material registration without geometry");
    check(!Policy::keep_identity(true, false, true),
        "terminal fog owners release their material registration and empty identities");
    check(Policy::live_rids(0, 0, 1, 2) == 5,
        "a suspended opaque owner still owns three identity RIDs plus two shared RIDs");
    check(!Policy::keep_identity(true, true),
        "opaque terminal upgrade releases the retained sorting identities");
    check(Policy::live_rids(0, 0, 0, 2) == 2 && Policy::live_rids(0, 0, 0, 0) == 0,
        "terminal retirement leaves shared pins and owner release leaves no RIDs");
    check(!Policy::keep_identity(false, false) && !Policy::keep_identity(true, false),
        "nonopaque retirement releases identities after its dwell");
}
void exact_submission_and_lifetimes() {
    using Bounds = std::array<float, 6>;
    ParticleSubmissionCache<Bounds> cache;
    ParticleCallCounts bounds, visibility;
    std::vector<Bounds> submitted_bounds;
    std::vector<bool> submitted_visibility;
    const auto send_bounds = [&](const Bounds& value) { submitted_bounds.push_back(value); };
    const auto send_visibility = [&](const bool value) { submitted_visibility.push_back(value); };
    const Bounds initial{1, 2, 3, 4, 5, 6};
    cache.bounds.apply(initial, send_bounds, &bounds);
    cache.visibility.apply(true, send_visibility, &visibility);
    for (unsigned frame = 0; frame < 100; ++frame) {
        cache.bounds.apply(initial, send_bounds, &bounds);
        cache.visibility.apply(true, send_visibility, &visibility);
    }
    check(submitted_bounds.size() == 1 && submitted_visibility.size() == 1,
        "stationary rendered geometry sends bounds and visibility once");
    auto moved = initial;
    moved[0] = std::nextafter(moved[0], 2.0F);
    cache.bounds.apply(moved, send_bounds, &bounds);
    check(submitted_bounds.size() == 2 && submitted_bounds.back() == moved,
        "one representable float step must not be treated as approximately equal");
    cache.visibility.apply(false, send_visibility, &visibility); // culled/empty
    cache.visibility.apply(false, send_visibility, &visibility);
    cache.bounds.apply(initial, send_bounds, &bounds); // re-entry at a different bound
    cache.visibility.apply(true, send_visibility, &visibility);
    cache.visibility.apply(true, send_visibility, &visibility); // registry after first upload
    check(submitted_visibility == std::vector<bool>({true, false, true}),
        "cull/empty/re-entry publishes every transition but no duplicate state");
    check(submitted_bounds.back() == initial, "re-entry restores the exact current live bound");
    // Each resource/surface lifecycle invalidates both actual observations.
    for (unsigned lifecycle = 0; lifecycle < 4; ++lifecycle) {
        const auto old_bounds = submitted_bounds.size(), old_visibility = submitted_visibility.size();
        cache.reset(); // allocation/reuse, detach, restore, surface replacement
        cache.bounds.apply(initial, send_bounds, &bounds);
        cache.visibility.apply(true, send_visibility, &visibility);
        check(submitted_bounds.size() == old_bounds + 1 && submitted_visibility.size() == old_visibility + 1,
            "new resource or surface identity resends unchanged values before visibility");
    }
    auto invalid = initial;
    invalid[0] = std::numeric_limits<float>::quiet_NaN();
    const auto before_nan = submitted_bounds.size();
    cache.bounds.apply(invalid, send_bounds, &bounds);
    cache.bounds.apply(invalid, send_bounds, &bounds);
    check(submitted_bounds.size() == before_nan + 2, "unordered bounds never produce an equality-cache hit");
    check(bounds.attempted == bounds.sent + bounds.skipped && bounds.sent == submitted_bounds.size(),
        "bounds counters partition every attempted command");
    check(visibility.attempted == visibility.sent + visibility.skipped
        && visibility.sent == submitted_visibility.size(), "visibility counters partition every attempted command");
    check(bounds.skipped == 100 && visibility.skipped == 102,
        "deterministic skip counts distinguish stable geometry from real transitions");
    cache.visibility.apply(false, send_visibility); // profiling disabled
    check(!submitted_visibility.back(), "disabled counters do not disable a real visibility transition");
}

} // namespace

int main() {
    particle_region_commits();
    instanced_emitter_keys();
    instanced_group_order();
    instanced_emitter_store();
    emitter_store_lifetimes();
    emitter_store_wrapped_owners();
    matching_and_ownership();
    fitting_surface_first();
    bounds_and_teardown();
    charge_contracts();
    repeated_retirement_work();
    cold_retirement();
    restore_failure_backoff();
    acquisition_scope_negative_control();
    empty_residency_lifetime();
    exact_submission_and_lifetimes();
}
