#include "renderer_test_support.hpp"
#include "instance_lookup.hpp"

#include <limits>
#include <map>
#include <set>
#include <unordered_map>

namespace eawr_renderer_test {

// Missing-asset waits are reported when they start or change asset, then stay
// silent across churn until the entity recovers or leaves the scene.
void missing_asset_wait_contracts() {
    eawr::presentation::godot_backend::detail::MissingAssetWaits waits;
    waits.begin();
    check(waits.wait(7, 404) && waits.wait(8, 405), "a new wait must be reported");
    waits.end();
    for (int frame = 0; frame < 200; ++frame) {
        waits.begin();
        check(!waits.wait(7, 404) && !waits.wait(8, 405),
            "an unchanged wait must not be reported again during churn");
        waits.end();
    }
    check(waits.size() == 2, "two entities must still be waiting");
    waits.begin();
    check(waits.wait(7, 406), "a wait for a different missing asset must be reported");
    waits.end();
    check(waits.size() == 1, "an entity absent from a submit must stop waiting");
    waits.begin();
    check(!waits.wait(7, 406), "the changed wait must then be quiet");
    check(waits.wait(8, 405), "a returning entity's wait must be reported again");
    waits.end();
    waits.begin();
    waits.end();
    check(waits.size() == 0, "an empty submit must end every wait");
}

void pass_order_contracts() {
    using namespace eawr;

    check(presentation::render_pass_order[0] == presentation::RenderPass::opaque,
        "opaque pass must be first");
    check(presentation::render_pass_order[1] == presentation::RenderPass::alpha_tested,
        "alpha-tested pass must follow opaque");
    check(presentation::render_pass_order[2] == presentation::RenderPass::transparent,
        "transparent pass must follow depth-writing passes");
    check(presentation::render_pass_order[3] == presentation::RenderPass::post,
        "post pass must be last");
    check(presentation::render_pass_priority(presentation::RenderPass::opaque)
            < presentation::render_pass_priority(presentation::RenderPass::alpha_tested)
            && presentation::render_pass_priority(presentation::RenderPass::alpha_tested)
                < presentation::render_pass_priority(presentation::RenderPass::transparent)
            && presentation::render_pass_priority(presentation::RenderPass::transparent)
                < presentation::render_pass_priority(presentation::RenderPass::post),
        "every public pass must have a distinct engine submission priority");
    std::vector<presentation::godot_backend::detail::RoutedTransform> distinguishable_draws{
        {{.entity_id = 30, .asset_id = 3}, presentation::RenderPass::transparent},
        {{.entity_id = 40, .asset_id = 4}, presentation::RenderPass::post},
        {{.entity_id = 20, .asset_id = 2}, presentation::RenderPass::alpha_tested},
        {{.entity_id = 10, .asset_id = 1}, presentation::RenderPass::opaque},
    };
    presentation::godot_backend::detail::order_pass_submissions(distinguishable_draws);
    check(distinguishable_draws[0].transform.entity_id == 10
            && distinguishable_draws[1].transform.entity_id == 20
            && distinguishable_draws[2].transform.entity_id == 30
            && distinguishable_draws[3].transform.entity_id == 40,
        "four distinguishable draws must execute through the public pass sequence");
}

void snapshot_adapter_contracts() {
    using namespace eawr;

    sim::math::Mat3x4 matrix{};
    matrix.rows[0] = {fixed(1), fixed(0), fixed(0), fixed(10)};
    matrix.rows[1] = {fixed(0), fixed(1), fixed(0), fixed(-3)};
    matrix.rows[2] = {fixed(0), fixed(0), fixed(1), fixed(7)};
    const auto snapshot = std::make_shared<const sim::RenderSnapshot>(
        42, std::vector<sim::RenderInstance>{{17, 91, matrix}});
    const auto converted = presentation::adapt_snapshot(*snapshot);
    check(converted.size() == 1, "one immutable snapshot entity must adapt once");
    check(converted[0].entity_id == 17 && converted[0].asset_id == 91,
        "stable entity and asset IDs must survive adaptation");
    check(converted[0].column_major[0] == 1.0F
            && converted[0].column_major[5] == 1.0F
            && converted[0].column_major[10] == 1.0F
            && converted[0].column_major[15] == 1.0F,
        "Q24 identity basis must become a float identity basis");
    check(converted[0].column_major[12] == 10.0F
            && converted[0].column_major[13] == -3.0F
            && converted[0].column_major[14] == 7.0F,
        "Q24 translation must convert only at the presentation boundary");
    check(snapshot->instances()[0].fixed_transform == matrix,
        "snapshot adaptation must not mutate simulation data");
}

// #888: the kept pass order is the order_pass_submissions order, rebuilt only
// when the pieces or the uploads change, and a frame sends only the pieces
// that moved. Counts, never wall-clock time.
void submission_plan_contracts() {
    using namespace eawr;
    namespace detail = presentation::godot_backend::detail;
    using presentation::RenderPass;

    // A one-slot cache forces every pair to collide. Count real map lookups
    // so the test also detects a fallback on every retained submission.
    {
        struct CountedInstances final : std::unordered_map<sim::EntityId, int> {
            std::size_t lookups{};
            iterator find(const sim::EntityId entity) {
                ++lookups;
                return std::unordered_map<sim::EntityId, int>::find(entity);
            }
        } nodes;
        detail::InstanceLookup<CountedInstances, 1> lookup;
        constexpr auto high = std::numeric_limits<sim::EntityId>::max();
        auto* const first = lookup.remember(nodes.emplace(0, 7).first);
        nodes.reserve(512);
        check(lookup.find(nodes, 0) == first && nodes.lookups == 0,
            "a newly created instance must remain cached across reserve");
        check(lookup.find(nodes, high) == nullptr && lookup.find(nodes, 0) == first,
            "a missing colliding ID must never resolve to the cached instance");
        // Proxies can enter the map outside submit without populating the cache.
        auto* const proxy = std::addressof(*nodes.emplace(high, 9).first);
        check(lookup.find(nodes, high) == proxy && lookup.find(nodes, 0) == first,
            "alternating colliding entities must resolve to their own live nodes");
        const auto proxy_entry = nodes.find(high);
        const auto before = nodes.lookups;
        static_cast<void>(lookup.erase(nodes, proxy_entry));
        check(lookup.find(nodes, 0) == first && nodes.lookups == before,
            "retiring a colliding proxy must keep the other cached node");
        first->second = 11;
        const auto* const rebound = lookup.find(nodes, 0);
        check(rebound && rebound->second == 11,
            "a retained instance must reflect in-place replacement");
        const auto next = lookup.erase(nodes, nodes.begin());
        check(next == nodes.end() && lookup.find(nodes, 0) == nullptr,
            "removing a retained duplicate must invalidate its cached node");
        auto* const replacement = std::addressof(*nodes.emplace(0, 17).first);
        check(lookup.find(nodes, 0) == replacement && replacement->second == 17,
            "a recreated entity must resolve to the new instance");
    }

    // Prepared skin poses also use stable nodes, in the ordered resource map.
    {
        struct CountedResources final : std::map<sim::AssetId, int> {
            std::size_t lookups{};
            iterator find(const sim::AssetId asset) {
                ++lookups;
                return std::map<sim::AssetId, int>::find(asset);
            }
        } resources;
        detail::InstanceLookup<CountedResources, 1> lookup;
        resources.emplace(7, 42);
        auto* const initial = lookup.find(resources, 7);
        resources.emplace(8, 24);
        check(initial && lookup.find(resources, 7) == initial && resources.lookups == 1,
            "repeated prepared binds skip the asset tree descent");
        check(lookup.find(resources, 8)->second == 24 && lookup.find(resources, 7)->second == 42,
            "a colliding skin asset still resolves the correct resource");
        static_cast<void>(lookup.erase(resources, resources.begin()));
        check(!lookup.find(resources, 7), "a released asset cannot be bound from a cached node");
        resources.emplace(7, 12);
        check(lookup.find(resources, 7)->second == 12, "a re-uploaded asset binds its new skeleton");
    }

    {
        detail::IdleInstanceMisses<2> misses;
        constexpr auto high = std::numeric_limits<sim::EntityId>::max();
        misses.record(0, 4);
        misses.record(high, 4);
        misses.record(42, 4);
        check(!misses.consume(high, 4) && misses.consume(0, 4) && misses.consume(high, 4),
            "idle misses match only the exact next ID, including zero and the highest entity");
        check(!misses.consume(42, 4) && !misses.consume(high, 4), "overflow and repeat binds require real lookups");
        misses.clear();
        misses.record(7, 4);
        check(!misses.consume(7, 5), "an insertion invalidates a prior idle miss");
        misses.clear();
        check(!misses.consume(7, 4), "no negative lookup survives a batch boundary or instance removal");
    }

    // Pass of an asset: a fixed mix of the four passes; asset 0 is not uploaded.
    const auto pass_of = [](const sim::AssetId asset) -> std::optional<RenderPass> {
        if (asset == 0) return std::nullopt;
        return presentation::render_pass_order[asset % 4];
    };
    const auto matrix_at = [](const std::int64_t x) {
        sim::math::Mat3x4 matrix{};
        matrix.rows[0] = {fixed(1), fixed(0), fixed(0), fixed(x)};
        matrix.rows[1] = {fixed(0), fixed(1), fixed(0), fixed(0)};
        matrix.rows[2] = {fixed(0), fixed(0), fixed(1), fixed(0)};
        return matrix;
    };

    // The linear order equals the reference stable sort on a shuffled list
    // with repeated entities and a missing asset.
    std::vector<sim::RenderInstance> instances;
    std::uint64_t state = 12345U;
    for (std::uint32_t index = 0; index < 1000; ++index) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        const auto entity = static_cast<sim::EntityId>((state >> 33U) % 700U);
        const auto asset = static_cast<sim::AssetId>((state >> 13U) % 9U);
        instances.push_back({entity, asset, matrix_at(index)});
    }
    detail::SubmitWork work;
    detail::SubmissionOrder<sim::AssetId> order;
    std::array<sim::AssetId, 9> uploads{};
    std::size_t lookups{};
    const auto resolve = [&](const sim::AssetId asset) -> detail::SubmissionBinding<sim::AssetId> {
        ++lookups;
        return {asset == 0 ? nullptr : &uploads.at(asset), pass_of(asset)};
    };
    check(order.plan(instances, 1, resolve, work), "the first snapshot must build the order");
    check(lookups == uploads.size(), "repeated assets, including a missing one, must share one lookup per rebuild");
    std::vector<detail::RoutedTransform> reference;
    for (const sim::RenderInstance& instance : instances) {
        reference.push_back({{.entity_id = instance.entity_id, .asset_id = instance.asset_id},
            pass_of(instance.asset_id).value_or(RenderPass::post)});
    }
    detail::order_pass_submissions(reference);
    const auto pieces = order.pieces();
    bool same = pieces.size() == reference.size();
    for (std::size_t index = 0; same && index < pieces.size(); ++index) {
        const sim::RenderInstance& source = instances[pieces[index].source];
        same = source.entity_id == reference[index].transform.entity_id
            && source.asset_id == reference[index].transform.asset_id && pieces[index].pass == reference[index].pass
            && pieces[index].uploaded == (source.asset_id != 0)
            && order.drawable(pieces[index]) == (source.asset_id == 0 ? nullptr : &uploads.at(source.asset_id));
    }
    check(same, "the linear pass order must equal order_pass_submissions, ties by snapshot order");

    // Moving pieces keep the order; a new piece, a different asset or a new upload rebuild it.
    for (sim::RenderInstance& instance : instances) instance.fixed_transform = matrix_at(7);
    check(!order.plan(instances, 1, resolve, work) && lookups == uploads.size(),
        "moved pieces must reuse the order and resolved resources");
    check(order.plan(instances, 2, resolve, work) && lookups == 2 * uploads.size(),
        "a changed upload must rebuild the order and re-resolve resources");
    instances[10].asset_id = instances[10].asset_id == 5 ? 6 : 5;
    check(order.plan(instances, 2, resolve, work), "a piece bound to another asset must rebuild the order");
    instances.push_back({900, 1, matrix_at(0)});
    check(order.plan(instances, 2, resolve, work), "an added piece must rebuild the order");
    check(!order.plan(instances, 2, resolve, work), "an unchanged snapshot must reuse the order");
    order.invalidate();
    check(order.plan(instances, 2, resolve, work), "an invalidated order must be rebuilt");
    check(work.orders_built == 5, "five of the seven plans must have built the order");

    // An entity-sorted snapshot needs no sort in any pass bucket.
    std::vector<sim::RenderInstance> sorted;
    for (std::uint32_t entity = 1; entity <= 400; ++entity) {
        sorted.push_back({entity, static_cast<sim::AssetId>(1 + entity % 8), matrix_at(entity)});
    }
    detail::SubmitWork sorted_work;
    detail::SubmissionOrder<sim::AssetId> sorted_order;
    static_cast<void>(sorted_order.plan(sorted, 1, resolve, sorted_work));
    check(sorted_work.order_sorts == 0, "an entity-ordered snapshot must be split without a sort");

    // Three assets alias the same slot. A meshless upload keeps its pass,
    // a missing asset goes to post and a resident upload must stay drawable.
    const std::vector<sim::RenderInstance> aliases{
        {6, 0, {}}, {5, 1024, {}}, {4, 1024, {}}, {3, 2048, {}}, {2, 0, {}}, {1, 2048, {}}};
    const auto resolve_alias = [&](const sim::AssetId asset) -> detail::SubmissionBinding<sim::AssetId> {
        if (asset == 0) return {};
        if (asset == 1024) return {nullptr, RenderPass::opaque};
        return {&uploads[1], RenderPass::transparent};
    };
    check(order.plan(aliases, 3, resolve_alias, work), "colliding IDs must be resolved on rebuild");
    for (const auto& piece : order.pieces()) {
        const auto asset = aliases[piece.source].asset_id;
        const auto expected = asset == 0 ? RenderPass::post
            : asset == 1024 ? RenderPass::opaque : RenderPass::transparent;
        check(piece.pass == expected && piece.uploaded == (asset != 0)
                && order.drawable(piece) == (asset == 2048 ? &uploads[1] : nullptr),
            "collisions must preserve residency, missing status and pass independently");
    }
    const auto replace = [&](const sim::AssetId asset) -> detail::SubmissionBinding<sim::AssetId> {
        if (asset == 2048) return {};
        return {&uploads[2], RenderPass::alpha_tested};
    };
    check(order.plan(aliases, 4, replace, work), "residency changes must refresh an identical sequence");
    for (const auto& piece : order.pieces()) {
        const bool present = aliases[piece.source].asset_id != 2048;
        check(piece.uploaded == present && order.drawable(piece) == (present ? &uploads[2] : nullptr)
                && piece.pass == (present ? RenderPass::alpha_tested : RenderPass::post),
            "a released asset must lose its pointer and restored assets must acquire the new one");
    }

    // A battle frame: 1000 pieces, 40 moving by interpolation, the rest parked.
    std::vector<detail::PlacedPiece> placed(1000);
    std::vector<sim::math::Mat3x4> frame(1000);
    for (std::size_t index = 0; index < frame.size(); ++index) frame[index] = matrix_at(static_cast<std::int64_t>(index));
    std::size_t sent{};
    for (std::size_t index = 0; index < frame.size(); ++index) sent += detail::place_piece(placed[index], false, frame[index]);
    check(sent == 1000, "every new piece must be sent once");
    for (int step = 1; step <= 30; ++step) {
        sent = 0;
        for (std::size_t index = 0; index < 40; ++index) frame[index] = matrix_at(static_cast<std::int64_t>(index) + step);
        for (std::size_t index = 0; index < frame.size(); ++index) {
            sent += detail::place_piece(placed[index], false, frame[index]);
        }
        check(sent == 40, "a frame must send only its 40 moving pieces");
    }
    check(detail::place_piece(placed[500], true, frame[500]), "a piece rebound to another asset must be sent");
    check(!detail::place_piece(placed[500], false, frame[500]), "a rebound piece that stays must not be sent again");
}

void submission_presence_contracts() {
    using namespace eawr;
    namespace detail = presentation::godot_backend::detail;
    using presentation::RenderPass;

    // Engine-free resources stand in for RIDs; order, reconciliation and all
    // stamp/count/sweep decisions are the helpers used by production submit.
    struct Instance final {
        sim::AssetId asset_id{};
        std::uint64_t rid{};
        detail::PlacedPiece placement{};
    };
    std::map<sim::EntityId, Instance> instances;
    std::set<std::uint64_t> allocated;
    std::vector<std::uint64_t> freed;
    std::map<sim::AssetId, RenderPass> uploads{{1, RenderPass::opaque}};
    detail::SubmissionOrder<RenderPass> order;
    detail::SubmitWork work;
    std::uint64_t serial{};
    std::uint64_t next_rid{};
    detail::SubmissionPresence presence;
    const auto remove_instance = [&](const auto current) {
        check(allocated.erase(current->second.rid) == 1, "each removed instance resource must be freed once");
        freed.push_back(current->second.rid);
        presence.erase(current->second.placement);
        return instances.erase(current);
    };
    const auto submit = [&](const std::vector<sim::RenderInstance>& snapshot) {
        static_cast<void>(order.plan(snapshot, 1, [&](const sim::AssetId asset) -> detail::SubmissionBinding<RenderPass> {
            const auto found = uploads.find(asset);
            if (found == uploads.end()) return {};
            return {&found->second, found->second};
        }, work));
        presence.begin(++serial);
        for (const detail::PlannedPiece& piece : order.pieces()) {
            const sim::RenderInstance& source = snapshot[piece.source];
            auto instance = instances.find(source.entity_id);
            const auto transition = detail::reconcile_instance(
                instance == instances.end() ? std::nullopt : std::optional{instance->second.asset_id},
                piece.uploaded ? std::optional{source.asset_id} : std::nullopt);
            if (!piece.uploaded) {
                if (transition == detail::InstanceTransition::remove) {
                    presence.remove(instance->second.placement);
                    static_cast<void>(remove_instance(instance));
                }
                continue;
            }
            if (transition == detail::InstanceTransition::create) {
                const std::uint64_t rid = ++next_rid;
                allocated.insert(rid);
                presence.invalidate();
                instance = instances.emplace(source.entity_id, Instance{source.asset_id, rid, {}}).first;
            } else if (transition == detail::InstanceTransition::replace) {
                instance->second.asset_id = source.asset_id;
            }
            presence.retain(instance->second.placement);
        }
        presence.sweep(instances, remove_instance, work);
    };
    sim::math::Mat3x4 identity{};
    for (std::size_t axis = 0; axis < 3; ++axis) identity.rows[axis][axis] = fixed(1);

    submit({{2, 1, identity}});
    const std::uint64_t absent_rid = instances.at(2).rid;
    submit({{1, 1, identity}, {1, 999, identity}});
    check(instances.empty() && allocated.empty(),
        "removing a stamped duplicate must also sweep the absent entity");
    check(freed == std::vector<std::uint64_t>{2, absent_rid} && work.sweeps == 1,
        "the duplicate and absent entity must each free their instance resource");
    submit({{1, 1, identity}, {1, 999, identity}});
    check(instances.empty() && allocated.empty() && work.sweeps == 1,
        "repeating the missing duplicate must leave no resources and need no stale-instance sweep");

    // Missing assets are post-pass entries. A post-pass upload lets the same
    // entity remove, recreate and remove again in stable snapshot order.
    uploads.emplace(3, RenderPass::post);
    submit({{2, 1, identity}});
    const std::uint64_t stale_rid = instances.at(2).rid;
    const std::size_t freed_before = freed.size();
    submit({{1, 3, identity}, {1, 999, identity}, {1, 3, identity}, {1, 998, identity}});
    check(instances.empty() && allocated.empty() && freed.size() == freed_before + 3,
        "remove/recreate/remove must free both new resources and sweep the absent entity");
    check(freed.back() == stale_rid && work.sweeps == 2,
        "multiple stamped removals must not suppress the absent entity's sweep");

    submit({{1, 1, identity}, {2, 1, identity}});
    submit({{1, 1, identity}, {1, 1, identity}, {2, 1, identity}});
    check(instances.size() == 2 && allocated.size() == 2 && work.sweeps == 2,
        "retained duplicates count once and a fully retained snapshot skips the sweep");
    submit({{1, 999, identity}, {2, 1, identity}});
    check(instances.size() == 1 && instances.contains(2) && work.sweeps == 2,
        "removing an instance not yet stamped must not decrement the retained count");
    submit({});
    check(instances.empty() && allocated.empty() && work.sweeps == 3,
        "an empty snapshot must sweep and free all remaining resources");

    // Compare the indexed path to an ordinary full map scan in the exact
    // order of the real container. Hidden proxies stay reserved. They must
    // disappear once, reappear on demand and never hide a second time.
    struct Proxy final {
        detail::PlacedPiece placement{};
        bool visible{};
    };
    std::unordered_map<sim::EntityId, Proxy> proxies;
    detail::SubmissionPresence index;
    detail::SubmitWork costs;
    const auto insert = [&](sim::EntityId id) {
        const auto buckets = proxies.bucket_count();
        const auto [current, fresh] = proxies.try_emplace(id);
        check(fresh, "a retired instance ID must be free for reuse");
        index.inserted(proxies, current, buckets);
        return current;
    };
    constexpr sim::EntityId last_proxy = 130;
    for (sim::EntityId id = 1; id <= last_proxy; ++id) insert(id);
    std::vector<sim::EntityId> visits;
    for (std::uint64_t frame = 1; frame <= 26; ++frame) {
        if (frame == 4) {
            proxies.at(12).visible = true;
            index.activate(proxies.at(12).placement);
        }
        if (frame == 8) {
            index.invalidate();
            proxies.reserve(2048); // even a rolled-back admission may rehash
        }
        if (frame == 11) {
            index.erase(proxies.at(5).placement);
            proxies.erase(5); // external retirement
        }
        if (frame == 15) insert(5);
        index.begin(frame);
        for (auto& [id, proxy] : proxies) {
            if (id > last_proxy) continue;
            if (frame < 5 ? (id != 8 && id != 9) : ((frame * 17 + id) % 7 > 2)) continue;
            proxy.visible = true;
            index.retain(proxy.placement);
            index.retain(proxy.placement);
        }
        // Alternate two sets of short-lived instances. The previous set must
        // be erased in the same sweep that parks the absent pooled proxies.
        if (frame >= 9) {
            if (frame == 24) proxies.max_load_factor(proxies.load_factor());
            const auto buckets = proxies.bucket_count();
            for (sim::EntityId n = 1; n <= 3; ++n) {
                auto& piece = insert(last_proxy + 3 * (frame % 2) + n)->second;
                piece.visible = true;
                index.retain(piece.placement);
            }
            if (frame == 24)
                check(proxies.bucket_count() != buckets && !index.indexed(), "a rehash must fall back to a full sweep");
            else
                check(index.indexed(), "incremental insertions must preserve the compact sweep");
        }
        std::vector<sim::EntityId> expected;
        for (const auto& [id, proxy] : proxies) {
            if (proxy.visible && proxy.placement.seen != frame) expected.push_back(id);
        }
        visits.clear();
        std::size_t lookups = 0;
        const bool indexed = index.indexed();
        index.sweep(proxies, [&](const auto current) {
            ++lookups;
            if (current->second.visible) visits.push_back(current->first);
            if (current->first > last_proxy) {
                index.erase(current->second.placement);
                return proxies.erase(current);
            }
            current->second.visible = false;
            return std::next(current);
        }, costs);
        check(visits == expected, "compact sweep must hide and erase in original map order");
        check(!indexed || lookups == expected.size(), "previously parked proxies must skip the callback");
        const auto pooled = frame >= 11 && frame < 15 ? 129U : 130U;
        check(index.indexed() && proxies.size() == pooled + (frame >= 9 ? 3U : 0U),
            "sweeps retain reserved proxies and only the current transient instances");
    }

    // Interrupt first an indexed sweep and then its rebuild. Neither can
    // leave stale slots available to a later submission.
    struct Interrupted {};
    for (std::uint64_t frame = 27; frame <= 28; ++frame) {
        index.begin(frame);
        try {
            index.sweep(proxies, [](auto) -> decltype(proxies.begin()) {
                throw Interrupted{};
            }, costs);
            check(false, "sweep must propagate callback failures");
        } catch (const Interrupted&) {
            check(!index.indexed(), "interrupted sweep must invalidate the compact list");
        }
    }
    index.begin(29);
    index.sweep(proxies, [&](const auto current) {
        index.erase(current->second.placement);
        return proxies.erase(current);
    }, costs);
    check(index.indexed() && proxies.empty(), "the next sweep must recover every remaining instance");
}

} // namespace eawr_renderer_test
