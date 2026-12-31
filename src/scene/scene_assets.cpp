#include "eawr/scene/scene.hpp"
#include "eawr/scene/checked_effects.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/prepared_content.hpp"
#include "eawr/diagnostics/owner_census.hpp"

#include "scene_internal.hpp"
#include "eawr/assets/asset_names.hpp"
#include "eawr/assets/effect.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/assets/effect_name.hpp"

#include "eawr/sim/replay.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#include <variant>
#include "eawr/core/stop_thread.hpp"

namespace eawr::scene {

// The asset layer's shared name rules (ANR-01 textures, ANR-02 models), returning the path found. `suffixes` only
// says which kind of name this is.
[[nodiscard]] std::string probe(const AssetAccess& access, const std::string_view root,
                                const std::string_view name,
                                const std::span<const std::string_view> suffixes) {
    if (!access.exists) return {};
    if (std::find(suffixes.begin(), suffixes.end(), ".dds") != suffixes.end()) {
        return assets::resolve_texture_name(root, name, access.exists);
    }
    return assets::resolve_model_name(root, name, access.exists);
}

std::vector<AttachedEffect> model_proxy_effects(const AssetAccess& access, const assets::Model& model) {
    std::vector<AttachedEffect> effects;
    effects.reserve(model.proxies.size());
    for (const assets::Proxy& proxy : model.proxies) {
        AttachedEffect effect;
        effect.proxy_name = proxy.name;
        effect.bone = proxy.bone;
        effect.resolved = probe(access, "data/art/models/", proxy.name, model_suffixes);
        if (effect.resolved.empty()) {
            // Proxy names in the corpus carry an `_ALT<digits>` suffix that
            // distinguishes several proxies of one effect on one model; the
            // effect file is named without it. Only that exact trailing form
            // is removed, and only after the literal name failed.
            const std::string name = canonical(proxy.name);
            const std::size_t marker = name.rfind("_alt");
            if (marker != std::string::npos && marker + 4 < name.size()
                && std::all_of(name.begin() + static_cast<std::ptrdiff_t>(marker + 4), name.end(),
                               [](const char c) { return c >= '0' && c <= '9'; })) {
                effect.resolved = probe(access, "data/art/models/", name.substr(0, marker), model_suffixes);
                if (!effect.resolved.empty()) effect.alternate_suffix_removed = true;
            }
        }
        effects.push_back(std::move(effect));
    }
    return effects;
}

bool missing_material_effect(const AssetAccess& access, const std::string_view program) {
    if (!access.exists || program.empty()) return false;
    // ALDEFAULT-01: a VFS query over the places effect_file_candidates names, never a name allowlist.
    const auto places = assets::effect_file_candidates(program);
    if (std::any_of(places.begin(), places.end(), access.exists)) return false;
    std::string stem = canonical(program); // and the supplied path itself
    const std::size_t slash = stem.find_last_of('/');
    const std::size_t extension = stem.find('.', slash == std::string::npos ? 0 : slash + 1);
    if (extension != std::string::npos) stem.resize(extension);
    return !access.exists(stem + ".fx") && !access.exists(stem + ".fxo");
}

namespace {
// The mounted file an effect name means; the first place it can have when `access` cannot tell.
[[nodiscard]] std::string effect_file(const AssetAccess& access, const std::string_view program) {
    const auto places = assets::effect_file_candidates(program);
    if (access.exists)
        if (const auto found = std::find_if(places.begin(), places.end(), access.exists); found != places.end()) return *found;
    return places.empty() ? std::string() : places.front();
}
} // namespace

std::string compiled_effect_alias(const AssetAccess& access, const std::string_view program) {
    if (assets::same_effect(program, "MeshBumpColorize.fx")) {
        // CEM-32: the strengths of its light lobes, which no other hull effect declares.
        constexpr std::array<std::string_view, 12> lobe_inputs{
            "FillLobeScale", "KeyLobeScale", "EnvLobeScale", "RimLobeScale", "SkyLobeScale", "HorizonLobeScale", "NadirLobeScale",
            "OppFillLobeScale", "OppDomLobeScale", "Azimuth60LobeScale", "AnisoLobeScale", "BentNormalReflectionStrength"};
        return access.effect_declares && access.effect_declares(effect_file(access, program), lobe_inputs)
            ? std::string("MeshBumpLobesColorize.fx") : std::string();
    }
    if (has_checked_forms(program)) {
        const auto content = access.effect_content ? access.effect_content(effect_file(access, program)) : std::nullopt;
        const CheckedEffect* const checked = content ? find_checked_effect(program, *content) : nullptr;
        return checked ? std::string(checked->drawn_as) : std::string();
    }
    // CEM-12F: the shading inputs of the Planet_Deathstar family that the stock Planet effect does not have.
    constexpr std::array<std::string_view, 7> family_inputs{
        "gamma", "pi", "light_factor", "ambient_factor", "fill_factor", "luminance_weights", "saturation_factor"};
    if (!is_planet_effect(program)) return {};
    const std::string planet = effect_file(access, program);
    if (access.effect_declares && access.effect_declares(planet, family_inputs)) return "Planet_Deathstar.fx";
    if (!access.sha256) return {};
    const std::string base = access.sha256(planet);
    if (base.empty()) return {};
    return access.sha256(effect_file(access, "Planet_Deathstar.fx")) == base ? std::string("Planet_Deathstar.fx")
                                                                          : std::string();
}

std::string drawn_program(const AssetAccess& access, const std::string_view program) {
    std::string alias = access.effect_alias ? access.effect_alias(program) : std::string();
    return alias.empty() ? std::string(program) : alias;
}

namespace {

std::atomic<bool> lobe_hulls{true};

[[nodiscard]] bool declares_all(const vfs::Vfs& filesystem, const std::string_view path, const std::span<const std::string_view> names) {
    if (names.empty() || !filesystem.stat(path)) return false;
    const auto bytes = filesystem.open(path);
    if (!bytes) return false;
    const auto effect = assets::read_compiled_effect(bytes.value());
    if (!effect) return false;
    const assets::EffectView& view = effect.value();
    return std::all_of(names.begin(), names.end(), [&view](const std::string_view name) {
        return std::any_of(view.parameters.begin(), view.parameters.end(), [&](const assets::EffectParameter& parameter) {
            const assets::EffectType& type = view.types[view.values[parameter.value].type];
            return type.name == name && type.kind == assets::EffectValueKind::floating;
        });
    });
}

struct MountedAliases final {
    std::mutex mutex;
    std::map<std::string, std::string, std::less<>> found; // the effect's lower-case name -> its alias, also an empty one
};

} // namespace

void set_lobe_hulls(const bool on) noexcept { lobe_hulls.store(on, std::memory_order_relaxed); }

std::string mounted_effect_alias(const vfs::Vfs& filesystem, const std::string_view program) {
    if (!is_planet_effect(program) && !has_checked_forms(program)
        && !(lobe_hulls.load(std::memory_order_relaxed) && assets::same_effect(program, "MeshBumpColorize.fx"))) return {};
    const std::string name = canonical(assets::effect_stem(program));
    const auto aliases = filesystem.attachment<MountedAliases>();
    {
        const std::lock_guard lock(aliases->mutex);
        if (const auto known = aliases->found.find(name); known != aliases->found.end()) return known->second;
    }
    const vfs::Vfs& files = filesystem.display_files();
    AssetAccess access;
    access.exists = [&files](const std::string_view path) { return static_cast<bool>(files.stat(path)); };
    access.sha256 = [&files](const std::string_view path) {
        const auto bytes = files.open(path);
        return bytes ? core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size())) : std::string();
    };
    access.effect_declares = [&files](const std::string_view path, const std::span<const std::string_view> names) {
        return declares_all(files, path, names);
    };
    access.effect_content = [&files](const std::string_view path) -> std::optional<std::uint64_t> {
        const auto file = files.stat(path);
        const auto version = file ? read_effect_version(files, file.value()) : std::nullopt;
        return version ? std::optional(version->content) : std::nullopt;
    };
    std::string alias = compiled_effect_alias(access, program);
    const std::lock_guard lock(aliases->mutex);
    return aliases->found.try_emplace(name, std::move(alias)).first->second;
}

const LegacySelector& missing_effect_selector() noexcept {
    static constexpr LegacySelector selector{"eawr_missing_effect", "fallback", "opaque", false, true};
    return selector;
}

bool is_planet_effect(const std::string_view program) noexcept {
    return assets::same_effect(program, "Planet.fx");
}

const LegacySelector* material_selector(const Surface& surface) noexcept {
    if (surface.effect_missing) return &missing_effect_selector();
    const LegacySelector* const own = find_legacy_selector(surface.shader);
    return own ? own : surface.translated ? &translated_material_selector() : nullptr;
}

MountedSelector mounted_selector(const vfs::Vfs& filesystem, const std::string_view shader) {
    const AssetAccess access{
        .exists = [&filesystem](const std::string_view path) { return static_cast<bool>(filesystem.stat(path)); },
        .model = {}, .sha256 = {}, .particle_system = {}};
    if (missing_material_effect(access, shader)) return {&missing_effect_selector(), true};
    const std::string alias = mounted_effect_alias(filesystem, shader);
    return {find_legacy_selector(alias.empty() ? shader : std::string_view(alias)), false};
}

[[nodiscard]] ModelFacts model_facts(const AssetAccess& access, const std::string& path, const bool construction) {
    ModelFacts facts;
    facts.logical_path = path;
    const assets::Model* model = access.model ? access.model(path) : nullptr;
    if (model == nullptr) {
        facts.particle_system = access.particle_system && access.particle_system(path);
        if (facts.particle_system && access.sha256) facts.sha256 = access.sha256(path);
        return facts;
    }
    facts.loaded = true;
    if (access.sha256) facts.sha256 = access.sha256(path);
    for (std::size_t mesh_index = 0; mesh_index < model->meshes.size(); ++mesh_index) {
        const assets::Mesh& mesh = model->meshes[mesh_index];
        facts.highest_lod = std::max(facts.highest_lod, mesh_levels(mesh.name).lod);
        // The renderer draws visible meshes only, so an invisible mesh (a
        // collision or damage-state mesh) is not a surface of the static scene.
        if (construction ? !mesh.visible : !static_mesh_visible(*model, mesh)) continue;
        for (std::size_t submesh_index = 0; submesh_index < mesh.submeshes.size(); ++submesh_index) {
            const assets::Submesh& submesh = mesh.submeshes[submesh_index];
            Surface surface;
            surface.mesh_index = static_cast<std::uint32_t>(mesh_index);
            surface.submesh_index = static_cast<std::uint32_t>(submesh_index);
            surface.mesh_name = mesh.name;
            surface.skinned = mesh.bone >= 0 || !submesh.skin_bones.empty();
            surface.vertices = static_cast<std::uint32_t>(submesh.vertices.size());
            surface.indices = static_cast<std::uint32_t>(submesh.indices.size());
            surface.shader = submesh.shader;
            // The file check is on the authored name: a mod may ship an aliased effect only under that name.
            surface.effect_missing = missing_material_effect(access, submesh.shader);
            if (!surface.effect_missing) surface.shader = drawn_program(access, submesh.shader);
            surface.translated = !material_selector(surface) && access.admitted_shader && access.admitted_shader(submesh);
            if (const LegacySelector* selector = material_selector(surface)) {
                surface.supported = true;
                surface.technique = std::string(selector->technique);
                surface.pass = std::string(selector->pass);
            } else if (!surface.effect_missing && is_planet_effect(surface.shader)) {
                // The environment planet adapter draws the stock planet material on a unit or prop as well; its only
                // implemented technique is the explicitly selected t0 fallback.
                surface.supported = true;
                surface.planet_effect = true;
                surface.technique = "t0";
                surface.pass = "t0_p0";
            }
            if (surface.effect_missing) {
                facts.surfaces.push_back(std::move(surface));
                continue;
            }
            for (const assets::MaterialParameter& parameter : submesh.parameters) {
                if (parameter.kind != assets::ParameterKind::texture) continue;
                const auto* name = std::get_if<std::string>(&parameter.value);
                if (name == nullptr || trimmed(*name).empty()) continue;
                TextureBinding binding;
                binding.parameter = parameter.name;
                binding.declared = *name;
                binding.resolved = probe(access, "data/art/textures/", trimmed(*name), texture_suffixes);
                surface.textures.push_back(std::move(binding));
            }
            facts.surfaces.push_back(std::move(surface));
        }
    }
    facts.effects = model_proxy_effects(access, *model);
    return facts;
}

std::vector<Surface> construction_surfaces(const AssetAccess& access, const std::string& path) {
    return model_facts(access, path, true).surfaces;
}

std::optional<std::uint32_t> mesh_alternate(const std::string_view name) noexcept {
    const int alternate = mesh_levels(name, true).alt;
    if (alternate >= 0) return static_cast<std::uint32_t>(alternate);
    return std::nullopt;
}

std::optional<std::uint32_t> highest_alternate(const assets::Model& model) noexcept {
    std::optional<std::uint32_t> highest;
    const auto count = [&highest](const std::string_view name) {
        if (const auto alternate = mesh_alternate(name)) highest = std::max(highest.value_or(0U), *alternate);
    };
    for (const auto& mesh : model.meshes) count(mesh.name);
    for (const auto& proxy : model.proxies) count(proxy.name);
    return highest;
}

std::optional<std::uint32_t> effect_detail_level(const assets::Model& model, const float detail) noexcept {
    int highest = -1;
    for (const auto& mesh : model.meshes) highest = std::max(highest, mesh_levels(mesh.name).lod);
    for (const auto& proxy : model.proxies) highest = std::max(highest, mesh_levels(proxy.name).lod);
    if (highest < 0) return std::nullopt;
    return static_cast<std::uint32_t>(selected_mesh_lod(highest, detail));
}

bool static_mesh_visible(const assets::Model& model, const assets::Mesh& mesh) noexcept {
    if (!mesh.visible) return false;
    const bool has_intact_state = std::any_of(model.meshes.begin(), model.meshes.end(), [&](const assets::Mesh& item) {
        return mesh_alternate(item.name) == std::optional<std::uint32_t>{0};
    });
    if (!has_intact_state) return true;
    if (mesh.name.size() >= 6 && ieq(std::string_view(mesh.name).substr(0, 6), "girder")) return false;
    const auto state = mesh_alternate(mesh.name);
    return !state || *state == 0;
}

std::vector<std::uint8_t> capture_variant_bones(
    const assets::Model& model, const std::span<const assets::Animation> idle_clips) {
    std::vector<std::uint8_t> seen_hidden(model.bones.size());
    std::vector<std::uint8_t> seen_visible(model.bones.size());
    for (const assets::Animation& clip : idle_clips) {
        std::vector<std::uint8_t> visible;
        visible.reserve(model.bones.size());
        for (const assets::Bone& bone : model.bones) visible.push_back(bone.visible ? 1U : 0U);
        if (!assets::clip_fits_skeleton(model, clip)) continue; // UA-14: the model keeps its bind pose
        for (std::size_t index = 1; index < visible.size(); ++index) {
            const assets::AnimationTrack& track = clip.tracks[index - 1U];
            if (!track.samples.empty()) visible[index] = track.samples.front().visible ? 1U : 0U;
        }
        for (std::size_t index = 0; index < visible.size(); ++index) {
            if (visible[index]) seen_visible[index] = 1U;
            else seen_hidden[index] = 1U;
        }
    }
    std::vector<std::uint8_t> variant(model.bones.size());
    for (std::size_t index = 0; index < variant.size(); ++index) {
        variant[index] = seen_hidden[index] && seen_visible[index] ? 1U : 0U;
    }
    return variant;
}

bool uncaptured_mesh_visible(const assets::Model& model, const assets::Mesh& mesh,
                             const std::span<const std::uint8_t> variant_bones) noexcept {
    if (!static_mesh_visible(model, mesh)) return false;
    for (std::int32_t bone = mesh.bone; bone >= 0;) {
        const auto index = static_cast<std::size_t>(bone);
        if (index >= model.bones.size() || !model.bones[index].visible
            || (index < variant_bones.size() && variant_bones[index] != 0U)) return false;
        const std::int32_t parent = model.bones[index].parent;
        if (parent == bone) return false;
        bone = parent;
    }
    return true;
}

struct VfsAssetCache::Loaded final {
    std::once_flag once;
    std::shared_ptr<const assets::Model> model;
    std::optional<core::Diagnostic> error;
    bool particle_system{};
    assets::PayloadCapacity capacity;
    bool complete{};
    std::atomic<bool> admitted{false}; // written under the store mutex; false while only a decode-ahead has touched the entry
    enum class Phase { initial, gameplay, battle_load } phase{Phase::initial};
    // SHA-256 of the file bytes the decode read, set only by loads outside gameplay (see the decode below).
    std::string file_sha256;
    bool has_file_sha256{};
    // The digest came from the FileHashCache, not from the bytes of this decode. An identity request (verified view, or the
    // mount's file hash cache off) never takes such an entry as it is: it decodes a fresh one and hashes the bytes.
    bool file_sha256_from_store{};
    // A verified preparation view refused or failed the read itself. The unrestricted presentation cache shares this
    // store and key, so the refusal belongs to the view's request only and is never published to the store.
    bool view_read_failure{};
};
struct VfsAssetCache::ModelStore final {
    std::atomic<bool> file_hash_cache_enabled{true};
    std::atomic<bool> census_enabled{false};
    bool census_coverage_complete{true}; // Late opt-in cannot identify older raw wrappers.
    VfsAssetCache* census_wrappers{};
    using Key = ModelIdentity;
    using Recency = std::list<Key>;
    struct Entry final {
        std::weak_ptr<Loaded> weak;
        std::shared_ptr<Loaded> retained;
        Recency::iterator recent;
        bool in_lru{};
        bool preparation_protected{};
    };
    std::mutex mutex;
    std::map<Key, Entry> models;
    // SHA-256 of a model file, by logical path, for every wrapper of this mount: the compose of each arriving slot makes
    // a fresh wrapper, which would otherwise read and hash the same file again. Only a hash of a file that opened is
    // kept here (a refused read belongs to the wrapper's own view); the mount's files do not change under it.
    std::map<std::string, std::string, std::less<>> file_hashes;
    std::set<std::string, std::less<>> store_hashes; // the paths of file_hashes whose digest came from the FileHashCache
    Recency recency;
    std::uint64_t budget_bytes{std::numeric_limits<std::uint64_t>::max()};
    std::uint64_t retained_bytes{};
    std::uint64_t preparation_protected_bytes{};
    const ModelPreparationScope* preparation_owner{};
    std::uint64_t preparation_entry_budget{};
    std::uint64_t evictions{};
    ModelStats stats;
    bool galactic_gameplay{};
    bool tactical_load_finished{}; // Set by end_model_load; decodes after it are gameplay work.
    unsigned load_depth{};
    std::uint64_t load_entry_budget{};

    enum class Policy { budget, begin_load, end_load, gameplay, preparation };
    struct PolicyChange final { Policy policy; std::uint64_t bytes; };
    std::vector<PolicyChange> deferred_policy;

    // Called under mutex. Keep viewer transitions in arrival order without disrupting the owning consumer.
    void apply_policy(const PolicyChange change, std::vector<std::shared_ptr<Loaded>>& retired) {
        switch (change.policy) {
        case Policy::budget:
        case Policy::begin_load:
        case Policy::end_load:
            if (load_depth != 0) return;
            if (change.policy == Policy::begin_load) {
                tactical_load_finished = false;
                stats.gameplay_loads = 0;
                stats.first_gameplay_model.clear();
            } else if (change.policy == Policy::end_load) tactical_load_finished = true;
            break;
        case Policy::gameplay: galactic_gameplay = true; break;
        case Policy::preparation:
            galactic_gameplay = false;
            tactical_load_finished = false;
            budget_bytes = std::numeric_limits<std::uint64_t>::max();
            stats.gameplay_loads = 0;
            stats.first_gameplay_model.clear();
            stats.battle_loads = 0;
            stats.battle_load_boundaries = 0;
            return;
        }
        budget_bytes = change.bytes;
        trim(retired);
    }

    void change_policy(const Policy policy, const std::uint64_t bytes, std::vector<std::shared_ptr<Loaded>>& retired) {
        // Preserve call-time no-ops: closing a battle before this window must not revive an ignored budget change.
        if (load_depth != 0 && (policy == Policy::budget || policy == Policy::begin_load || policy == Policy::end_load)) return;
        if (preparation_owner) deferred_policy.push_back({policy, bytes});
        else apply_policy({policy, bytes}, retired);
    }

    // The caller holds mutex. A battle skips the window's final trim; queued finite policies still trim as on BASE.
    void finish_preparation(std::vector<std::shared_ptr<Loaded>>& retired, const bool final_trim) {
        for (auto& [key, entry] : models) {
            static_cast<void>(key);
            entry.preparation_protected = false;
        }
        preparation_protected_bytes = 0;
        if (final_trim) trim(retired);
        budget_bytes = preparation_entry_budget;
        preparation_owner = nullptr;
        for (const auto change : deferred_policy) apply_policy(change, retired);
        deferred_policy.clear();
    }

    // Diagnostic replay of the request sequence against LRUs of fixed budgets. Census-only.
    struct Replay final {
        std::uint64_t budget{}, retained{}, decodes{};
        Recency order;
        std::map<Key, std::pair<Recency::iterator, std::uint64_t>> held;
        void request(const Key& key, const std::uint64_t bytes) {
            if (const auto found = held.find(key); found != held.end()) {
                order.splice(order.begin(), order, found->second.first);
                return;
            }
            ++decodes;
            if (bytes > budget) return;
            while (!order.empty() && retained > budget - bytes) {
                const auto victim = held.find(order.back());
                retained -= victim->second.second;
                held.erase(victim);
                order.pop_back();
            }
            order.push_front(key);
            held.emplace(key, std::pair{order.begin(), bytes});
            retained += bytes;
        }
    };
    std::vector<Replay> replays;

    void replay_request(const Key& key, const std::uint64_t bytes) {
        if (replays.empty()) {
            for (const std::uint64_t mib : {128ULL, 256ULL, 512ULL, 1024ULL, 2048ULL}) replays.emplace_back().budget = mib << 20U;
        }
        for (auto& replay : replays) replay.request(key, bytes);
    }

    bool evict_last(std::vector<std::shared_ptr<Loaded>>& retired) {
        auto victim = recency.end();
        while (victim != recency.begin()) {
            --victim;
            if (!models.at(*victim).preparation_protected) break;
        }
        if (victim == recency.end() || models.at(*victim).preparation_protected) return false;
        auto& entry = models.at(*victim);
        retained_bytes -= entry.retained->capacity.total_bytes();
        retired.push_back(std::move(entry.retained));
        entry.in_lru = false;
        recency.erase(victim);
        ++evictions;
        return true;
    }

    void trim(std::vector<std::shared_ptr<Loaded>>& retired) {
        while (!recency.empty() && (budget_bytes == 0 || retained_bytes - preparation_protected_bytes > budget_bytes))
            if (!evict_last(retired)) break;
    }

    void admit(const Key& key, const std::shared_ptr<Loaded>& loaded,
               std::vector<std::shared_ptr<Loaded>>& retired) {
        auto& entry = models.at(key);
        // Keep failures stable for this mount, including particle classification.
        if (!loaded->model) { entry.retained = loaded; return; }
        const auto bytes = loaded->capacity.total_bytes();
        if (budget_bytes == 0 || bytes > budget_bytes) return;
        while (!recency.empty() && retained_bytes - preparation_protected_bytes > budget_bytes - bytes)
            if (!evict_last(retired)) break;
        recency.push_front(key);
        entry.recent = recency.begin();
        entry.in_lru = true;
        entry.retained = loaded;
        retained_bytes += bytes;
    }
};

VfsAssetCache::StoreHandle VfsAssetCache::make_private_store() { return std::make_shared<ModelStore>(); }

VfsAssetCache::VfsAssetCache(const vfs::Vfs& filesystem) : VfsAssetCache(filesystem, StoreHandle{}) {}

VfsAssetCache::VfsAssetCache(const vfs::Vfs& filesystem, StoreHandle store)
    : filesystem_(&filesystem), models_(store ? std::move(store) : filesystem.attachment<ModelStore>()) {
    if (!models_->census_enabled.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(models_->mutex);
    census_next_ = models_->census_wrappers;
    if (census_next_) census_next_->census_previous_ = this;
    models_->census_wrappers = this;
    census_registered_ = true;
}

VfsAssetCache::~VfsAssetCache() {
    if (!census_registered_) return;
    std::lock_guard lock(models_->mutex);
    if (census_previous_) census_previous_->census_next_ = census_next_;
    else models_->census_wrappers = census_next_;
    if (census_next_) census_next_->census_previous_ = census_previous_;
}

void VfsAssetCache::enable_owner_census(const vfs::Vfs& filesystem, const bool fresh_mount) {
    const auto store = filesystem.attachment<ModelStore>();
    std::lock_guard lock(store->mutex);
    if (store->census_enabled.load(std::memory_order_relaxed)) return;
    store->census_coverage_complete = fresh_mount && store->stats.calls == 0;
    store->census_enabled.store(true, std::memory_order_relaxed);
}

AssetAccess VfsAssetCache::access() {
    return AssetAccess{
        .exists = [this](const std::string_view path) { return exists(path); },
        .model = [this](const std::string_view path) { return model(path); },
        .sha256 = [this](const std::string_view path) { return sha256(path); },
        .particle_system = [this](const std::string_view path) { return particle_system(path); },
        .admitted_shader = admitted_shader_,
        .effect_alias = [this](const std::string_view program) { return mounted_effect_alias(*filesystem_, program); },
    };
}

bool VfsAssetCache::exists(const std::string_view logical_path) {
    const auto found = exists_.find(logical_path);
    if (found != exists_.end()) return found->second;
    const bool present = static_cast<bool>(filesystem_->stat(logical_path));
    exists_.emplace(std::string(logical_path), present);
    return present;
}

namespace {
// Models at least this large hash on a thread of their own beside the parse; below it the thread costs more than it hides.
constexpr std::size_t beside_sha_min_bytes = 256U * 1024U;

std::mutex file_hash_cache_mutex;
std::shared_ptr<FileHashCache> process_file_hash_cache;

[[nodiscard]] bool is_sha256_hex(const std::string_view text) noexcept {
    if (text.size() != 64) return false;
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

VfsAssetCache::ModelIdentity resolved_model_identity(const std::string_view logical_path,
    const core::Result<vfs::AssetRecord>& record) {
    const auto canonical = vfs::canonicalize(logical_path);
    return record
        ? VfsAssetCache::ModelIdentity{true, record.value().canonical_path, record.value().layer_id,
                                      record.value().source_id, record.value().origin}
        : VfsAssetCache::ModelIdentity{false, canonical ? canonical.value() : std::string(logical_path), {}, {}, {}};
}
} // namespace

void VfsAssetCache::set_file_hash_cache_enabled(const bool enabled) noexcept {
    models_->file_hash_cache_enabled.store(enabled, std::memory_order_relaxed);
}

bool VfsAssetCache::file_hash_cache_enabled() const noexcept {
    return models_->file_hash_cache_enabled.load(std::memory_order_relaxed);
}

bool VfsAssetCache::identity_hashes() const noexcept {
    return filesystem_->has_content_contract() || !file_hash_cache_enabled();
}

void set_file_hash_cache(std::shared_ptr<FileHashCache> cache) {
    const std::lock_guard lock(file_hash_cache_mutex);
    process_file_hash_cache = std::move(cache);
}

std::shared_ptr<FileHashCache> file_hash_cache() {
    const std::lock_guard lock(file_hash_cache_mutex);
    return process_file_hash_cache;
}

VfsAssetCache::ModelIdentity VfsAssetCache::model_identity(const std::string_view logical_path) const {
    return resolved_model_identity(logical_path, filesystem_->stat(logical_path));
}

std::shared_ptr<const VfsAssetCache::Loaded> VfsAssetCache::loaded_model(const std::string_view logical_path, const bool ahead,
    const ModelPreparationScope* preparation, const std::function<bool()>& wanted) {
    core::load_profile::Scope request_scope(core::load_profile::Phase::model_request);
    core::load_profile::model_cost(logical_path, [](core::load_profile::ModelCost& cost) { ++cost.requests; });
    const auto record = filesystem_->stat(logical_path);
    const auto key = resolved_model_identity(logical_path, record);
    const bool verified = filesystem_->has_content_contract();
    std::shared_ptr<Loaded> loaded;
    std::vector<std::shared_ptr<Loaded>> request_retired;
    {
        std::lock_guard lock(models_->mutex);
        auto& entry = models_->models.try_emplace(key).first->second;
        loaded = entry.weak.lock();
        ++models_->stats.calls;
        if (!loaded) {
            loaded = std::make_shared<Loaded>();
            if (models_->load_depth) loaded->phase = Loaded::Phase::battle_load;
            else if (!verified && models_->galactic_gameplay) loaded->phase = Loaded::Phase::gameplay;
            else if (!verified && models_->tactical_load_finished) loaded->phase = Loaded::Phase::gameplay;
            entry.weak = loaded;
            ++models_->stats.misses;
        } else {
            // A decode-ahead must not touch recency or hit counts: LRU admission and order stay the loader's.
            if (!ahead) {
                ++models_->stats.hits;
                if (entry.in_lru) models_->recency.splice(models_->recency.begin(), models_->recency, entry.recent);
                if (entry.preparation_protected && loaded->complete && preparation && models_->preparation_owner == preparation
                    && preparation->models_ == models_) {
                    entry.preparation_protected = false;
                    models_->preparation_protected_bytes -= loaded->capacity.total_bytes();
                    models_->trim(request_retired);
                }
            }
        }
    }
    if (wanted && !wanted()) return nullptr;
    // Different files decode concurrently. The once flag publishes a fully
    // initialized immutable result (including failures) to same-file waiters.
    const auto decode = [&] {
        // The same stat/open/parse as assets::load_model(vfs, path), split so the read and the parse are timed apart
        // and the bytes already read can be hashed once (the hash used to re-read the file).
        std::optional<core::Result<std::vector<std::byte>>> bytes;
        // The file hash of a larger model runs on its own thread beside the parse (both only read `bytes`); the join below
        // is the only place this thread waits for it. Declared after `bytes`, so it is joined before they are released.
        std::string beside_sha;
        core::jthread sha_thread;
        // A hash the store already holds for this exact source: used instead of hashing the bytes (G6). Never in a view with a
        // content contract (a multiplayer preparation view hashes the verified bytes it reads).
        std::string cached_sha;
        const std::shared_ptr<FileHashCache> hash_cache = identity_hashes() ? nullptr : file_hash_cache();
        auto decoded = [&]() -> core::Result<assets::Model> {
            const core::load_profile::ModelScope decode_timer(logical_path, core::load_profile::ModelField::decode);
            core::load_profile::Scope load_scope(core::load_profile::Phase::model);
            if (!record) return core::Result<assets::Model>::failure(record.error());
            {
                core::load_profile::Scope read_scope(core::load_profile::Phase::model_read);
                const core::load_profile::ModelScope read_timer(logical_path, core::load_profile::ModelField::read);
                std::uint64_t io_bytes = 0;
                {
                    const core::load_profile::IoScope io_scope(core::load_profile::Phase::model_read, &io_bytes);
                    // Only an ordered consumer registers this decode's original-byte receipt below. An unused hint
                    // must not make closure membership depend on scheduling; sealed views still verify/refuse here.
                    bytes.emplace(verified ? filesystem_->open_for_prefetch(logical_path) : filesystem_->open(logical_path));
                }
                core::load_profile::model_cost(logical_path, [&](core::load_profile::ModelCost& cost) {
                    cost.io_read_bytes += io_bytes;
                    if (*bytes) cost.file_bytes = bytes->value().size();
                });
                if (*bytes) core::load_profile::count(core::load_profile::Counter::model_read_bytes, bytes->value().size());
            }
            if (!*bytes) return core::Result<assets::Model>::failure(bytes->error());
            if (verified || loaded->phase != Loaded::Phase::gameplay) {
                if (hash_cache) {
                    cached_sha = hash_cache->lookup(*filesystem_, logical_path, bytes->value());
                    if (!is_sha256_hex(cached_sha)) cached_sha.clear();
                    else core::load_profile::count(core::load_profile::Counter::file_hash_hits);
                }
                if (cached_sha.empty() && bytes->value().size() >= beside_sha_min_bytes) {
                    try {
                        sha_thread = core::jthread([&beside_sha, &data = bytes->value()] {
                            beside_sha = sim::sha256_hex(std::span<const std::uint8_t>(
                                reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
                        });
                    } catch (const std::system_error&) {
                        // No thread to be had: the hash runs inline after the parse, as before.
                    }
                }
            }
            core::load_profile::Scope parse_scope(core::load_profile::Phase::model_parse);
            const core::load_profile::ModelScope parse_timer(logical_path, core::load_profile::ModelField::parse);
            return assets::load_model(bytes->value(), assets::source_from(record.value()));
        }();
        // The scene asks for this hash right after the model (model_facts). Hashing the bytes in hand saves the second
        // read of the file. A decode after the load phase (gameplay) hashes nothing, so it adds no work to a battle:
        // sha256() falls back to its own read there, as before.
        loaded->view_read_failure = verified && bytes && !*bytes;
        if (bytes && *bytes && (verified || loaded->phase != Loaded::Phase::gameplay)) {
            // model_sha256 on this thread is what the hash costs the loader: the hash itself when small or inline, else
            // only the wait for the thread started before the parse.
            core::load_profile::Scope sha_scope(core::load_profile::Phase::model_sha256);
            const core::load_profile::ModelScope sha_timer(logical_path, core::load_profile::ModelField::sha);
            if (!cached_sha.empty()) {
                loaded->file_sha256 = std::move(cached_sha);
                loaded->file_sha256_from_store = true;
            } else if (sha_thread.joinable()) {
                core::load_profile::count(core::load_profile::Counter::sha_bytes, bytes->value().size());
                core::load_profile::count(core::load_profile::Counter::sha_reused_bytes, bytes->value().size());
                sha_thread.join();
                loaded->file_sha256 = std::move(beside_sha);
                if (hash_cache) {
                    hash_cache->record(*filesystem_, logical_path, bytes->value(), loaded->file_sha256);
                    core::load_profile::count(core::load_profile::Counter::file_hash_puts);
                }
            } else {
                core::load_profile::count(core::load_profile::Counter::sha_bytes, bytes->value().size());
                core::load_profile::count(core::load_profile::Counter::sha_reused_bytes, bytes->value().size());
                loaded->file_sha256 = sim::sha256_hex(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(bytes->value().data()), bytes->value().size()));
                if (hash_cache) {
                    hash_cache->record(*filesystem_, logical_path, bytes->value(), loaded->file_sha256);
                    core::load_profile::count(core::load_profile::Counter::file_hash_puts);
                }
            }
            loaded->has_file_sha256 = true;
        }
        bytes.reset();
        if (decoded) {
            loaded->model = std::make_shared<const assets::Model>(std::move(decoded.value()));
        } else {
            // The model loader rejects a particle-system root explicitly with
            // `unsupported`; that is a distinct cause, not a decode failure.
            loaded->particle_system = decoded.error().code == assets::diagnostic_codes::unsupported
                && decoded.error().message.find("particle-system") != std::string::npos;
            loaded->error = decoded.error();
        }
        // Walk immutable vector metadata once per successful decode, outside
        // the store lock so distinct identities keep decoding concurrently.
        loaded->capacity = loaded->model ? assets::payload_capacity(*loaded->model) : assets::PayloadCapacity{};
        core::load_profile::model_cost(logical_path, [&](core::load_profile::ModelCost& cost) {
            ++cost.loads;
            cost.bytes = loaded->capacity.total_bytes();
        });
        std::vector<std::shared_ptr<Loaded>> retired;
        {
            std::lock_guard lock(models_->mutex);
            loaded->complete = true;
            ++models_->stats.unique_loads;
            if (loaded->phase == Loaded::Phase::gameplay) {
                if (!models_->stats.gameplay_loads) models_->stats.first_gameplay_model = logical_path;
                ++models_->stats.gameplay_loads;
            }
            else if (loaded->phase == Loaded::Phase::battle_load) ++models_->stats.battle_loads;
            // Successful ahead payloads stay unadmitted. Negative results have no payload/LRU charge: keep them for
            // this mount too, so a failed prefetch cannot be retried by the ordered consumer or another hint.
            if (loaded->view_read_failure) {
                // Waiters of this once-flag still see it; the next request, from any cache, decodes afresh.
                models_->models.at(key).weak.reset();
                loaded->admitted.store(true, std::memory_order_release);
            } else if (!ahead || !loaded->model) {
                auto& entry = models_->models.at(key);
                if (entry.preparation_protected && models_->preparation_owner && loaded->model) {
                    // A non-owning MP consumer refreshed a protected incoming entry. Transfer its protection to the
                    // replacement; only the owning ordered consumer (or the end of its scope) may release it.
                    models_->recency.push_front(key);
                    entry.recent = models_->recency.begin();
                    entry.in_lru = true;
                    entry.retained = loaded;
                    models_->retained_bytes += loaded->capacity.total_bytes();
                    models_->preparation_protected_bytes += loaded->capacity.total_bytes();
                } else {
                    entry.preparation_protected = false;
                    models_->admit(key, loaded, retired);
                }
                loaded->admitted.store(true, std::memory_order_release);
            }
        }
    };
    std::optional<core::load_profile::Clock::time_point> refresh_started;
    for (;;) {
        std::call_once(loaded->once, decode);
        if (refresh_started) {
            filesystem_->record_model_refresh(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                core::load_profile::Clock::now() - *refresh_started).count()));
            refresh_started.reset();
        }
        // A gameplay decode has no original-byte SHA, and an entry an earlier single-player load decoded may carry a digest the
        // FileHashCache supplied. Refresh both only on ordered consumption by an identity request (a verified view, or a mount
        // whose file hash cache is off), after the normal request has released its initial protection if it owns the preparation.
        // Ahead requests retain their ownership policy and never publish unproven data to the simulation. Old raw/shared owners
        // remain immutable and alive on their own references.
        const bool identity = identity_hashes();
        const bool needs_bytes_hash = identity && loaded->has_file_sha256 && loaded->file_sha256_from_store;
        const bool needs_gameplay_hash = verified && !loaded->has_file_sha256 && loaded->phase == Loaded::Phase::gameplay;
        if (ahead || !record || !(needs_bytes_hash || needs_gameplay_hash)) break;
        {
            const std::lock_guard lock(models_->mutex);
            auto& entry = models_->models.at(key);
            if (auto current = entry.weak.lock(); current && current != loaded) {
                loaded = std::move(current); // Another consumer already published the one refresh.
                continue;
            }
            auto fresh = std::make_shared<Loaded>();
            if (entry.in_lru) {
                models_->retained_bytes -= entry.retained->capacity.total_bytes();
                models_->recency.erase(entry.recent);
                entry.in_lru = false;
            }
            if (entry.preparation_protected) {
                models_->preparation_protected_bytes -= loaded->capacity.total_bytes();
                // Leave the flag pending while the replacement decodes. It has no LRU charge until publication.
            }
            if (entry.retained) request_retired.push_back(std::move(entry.retained));
            entry.weak = fresh;
            loaded = std::move(fresh);
            --models_->stats.hits;
            ++models_->stats.misses;
            refresh_started = core::load_profile::Clock::now();
        }
    }
    if (verified && !ahead && preparation) {
        const std::lock_guard lock(models_->mutex);
        auto& entry = models_->models.at(key);
        if (entry.weak.lock() == loaded && entry.preparation_protected && models_->preparation_owner == preparation
            && preparation->models_ == models_) {
            entry.preparation_protected = false;
            models_->preparation_protected_bytes -= loaded->capacity.total_bytes();
            models_->trim(request_retired);
        }
    }
    if (verified && !ahead && record && loaded->has_file_sha256) {
        const core::ContentInputReceipt receipt{record.value().canonical_path, record.value().layer_id, loaded->file_sha256};
        const auto accepted = filesystem_->remember_content_inputs(std::span(&receipt, 1));
        if (!accepted) {
            // A per-request refusal must never poison the unrestricted presentation store's cached model/failure.
            auto refused = std::make_shared<Loaded>();
            refused->error = accepted.error();
            return refused;
        }
        hashes_.insert_or_assign(std::string(logical_path), loaded->file_sha256);
        store_hashes_.erase(std::string(logical_path)); // a verified request's digest is from bytes (the refresh above)
    }
    if (!ahead && !loaded->admitted.load(std::memory_order_acquire)) {
        // First ordinary request for an entry only a decode-ahead has touched: admit it now, in request order.
        std::vector<std::shared_ptr<Loaded>> retired;
        std::lock_guard lock(models_->mutex);
        if (!loaded->admitted.load(std::memory_order_relaxed)) {
            loaded->admitted.store(true, std::memory_order_release);
            const auto found = models_->models.find(key);
            if (found != models_->models.end() && found->second.weak.lock() == loaded) {
                models_->admit(key, loaded, retired);
            }
        }
    }
    if (!ahead && loaded->model && models_->census_enabled.load(std::memory_order_relaxed)) {
        std::lock_guard lock(models_->mutex);
        models_->replay_request(key, loaded->capacity.total_bytes());
    }
    return loaded;
}

void VfsAssetCache::remember_loaded_hash(const std::string_view logical_path, const Loaded& loaded) {
    if (!loaded.has_file_sha256) return;
    const std::string path(logical_path);
    if (!loaded.file_sha256_from_store) {
        hashes_.insert_or_assign(path, loaded.file_sha256); // a digest of the decoded bytes replaces any store-derived one
        store_hashes_.erase(path);
    } else if (!identity_hashes() && hashes_.try_emplace(path, loaded.file_sha256).second) {
        store_hashes_.insert(path);
    }
}

const assets::Model* VfsAssetCache::model(const std::string_view logical_path, const ModelPreparationScope* preparation) {
    const auto loaded = loaded_model(logical_path, false, preparation);
    // A load-phase decode already hashed the bytes it read: remember the hash for sha256() (this wrapper's memo).
    remember_loaded_hash(logical_path, *loaded);
    if (loaded->model) {
        // Ordering: loaded_model() has returned, so the once flag already published the decode (std::call_once
        // happens-before every return from it); the pin is then taken under the store mutex, which also guards
        // the census walk that reads raw_models_.
        std::lock_guard lock(models_->mutex);
        raw_models_.try_emplace(loaded.get(), loaded);
    }
    return loaded->model.get();
}

core::Result<std::shared_ptr<const assets::Model>> VfsAssetCache::shared_model(const std::string_view logical_path) {
    const auto loaded = loaded_model(logical_path);
    using Result = core::Result<std::shared_ptr<const assets::Model>>;
    return loaded->model
        ? Result::success(std::shared_ptr<const assets::Model>(loaded, loaded->model.get()))
        : Result::failure(*loaded->error);
}

core::Result<std::shared_ptr<const assets::Model>> VfsAssetCache::shared_model(const std::string_view logical_path, std::string& digest,
    const ModelPreparationScope* preparation, bool* digest_from_store) {
    const auto loaded = loaded_model(logical_path, false, preparation);
    digest = loaded->has_file_sha256 ? loaded->file_sha256 : std::string{};
    if (digest_from_store) *digest_from_store = loaded->has_file_sha256 && loaded->file_sha256_from_store;
    using Result = core::Result<std::shared_ptr<const assets::Model>>;
    return loaded->model
        ? Result::success(std::shared_ptr<const assets::Model>(loaded, loaded->model.get()))
        : Result::failure(*loaded->error);
}

core::Result<std::shared_ptr<const assets::Model>> VfsAssetCache::shared_model_ahead(const std::string_view logical_path,
    const std::function<bool()>& wanted) {
    const auto loaded = loaded_model(logical_path, true, nullptr, wanted);
    using Result = core::Result<std::shared_ptr<const assets::Model>>;
    if (!loaded) return Result::success(nullptr);
    return loaded->model
        ? Result::success(std::shared_ptr<const assets::Model>(loaded, loaded->model.get()))
        : Result::failure(*loaded->error);
}

bool VfsAssetCache::release_raw_pins() {
    // Destroyed after the lock is released: freeing a decoded model can take a while.
    std::vector<std::shared_ptr<const Loaded>> released;
    {
        std::lock_guard lock(models_->mutex);
        if (models_->tactical_load_finished || (models_->galactic_gameplay && models_->load_depth == 0)) {
            ++models_->stats.raw_pin_release_refused;
            return false;
        }
        released.reserve(raw_models_.size());
        for (auto& [identity, loaded] : raw_models_) released.push_back(std::move(loaded));
        raw_models_.clear();
        ++models_->stats.raw_pin_releases;
        models_->stats.raw_pins_released += released.size();
    }
    return true;
}

VfsAssetCache::ModelStats VfsAssetCache::model_stats() const {
    std::lock_guard lock(models_->mutex);
    auto stats = models_->stats;
    stats.cache_budget_bytes = models_->budget_bytes;
    stats.cache_retained_bytes = models_->retained_bytes;
    stats.cache_evictions = models_->evictions;
    for (const auto& replay : models_->replays) stats.budget_replay.push_back({replay.budget, replay.decodes});
    for (auto entry = models_->models.begin(); entry != models_->models.end();) {
        const auto loaded = entry->second.weak.lock();
        if (!loaded) { entry = models_->models.erase(entry); continue; }
        ++entry;
        if (!loaded->complete) continue;
        ++stats.entries;
        if (loaded->model) {
            ++stats.successful_entries;
            stats.capacity += loaded->capacity;
        } else {
            ++stats.failed_entries;
            if (loaded->particle_system) ++stats.particle_entries;
        }
    }
    return stats;
}

void VfsAssetCache::owner_census(diagnostics::OwnerCensus& output) const {
    using Census = diagnostics::OwnerCensus;
    std::lock_guard lock(models_->mutex);
    for (const auto& [key, entry] : models_->models) {
        if (!output.step(Census::model_vertices)) { output.models_incomplete(); break; }
        static_cast<void>(key);
        const auto loaded = entry.weak.lock();
        if (!loaded) continue;
        if (!loaded->complete) { output.models_incomplete(); continue; }
        output.model(loaded->model.get(), entry.retained ? Census::strong_lru : 0U, nullptr, true);
    }
    if (!models_->census_enabled.load(std::memory_order_relaxed) || !models_->census_coverage_complete)
        output.models_incomplete();
    for (auto* wrapper = models_->census_wrappers; wrapper; wrapper = wrapper->census_next_) {
        if (!output.step(Census::model_vertices)) { output.models_incomplete(); break; }
        for (const auto& [identity, loaded] : wrapper->raw_models_) {
            if (!output.step(Census::model_vertices)) { output.models_incomplete(); break; }
            static_cast<void>(identity);
            output.model(loaded->model.get(), Census::raw_cache, wrapper, true);
        }
    }
}

void VfsAssetCache::set_model_cache_budget(const std::uint64_t bytes) {
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        models_->change_policy(ModelStore::Policy::budget, bytes, retired);
    }
}

void VfsAssetCache::begin_model_load(const std::uint64_t bytes) {
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        models_->change_policy(ModelStore::Policy::begin_load, bytes, retired);
    }
}

void VfsAssetCache::end_model_load(const std::uint64_t bytes) {
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        models_->change_policy(ModelStore::Policy::end_load, bytes, retired);
    }
}

void VfsAssetCache::begin_galactic_gameplay(const std::uint64_t bytes) {
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        models_->change_policy(ModelStore::Policy::gameplay, bytes, retired);
    }
}

void VfsAssetCache::begin_galactic_preparation() {
    std::vector<std::shared_ptr<Loaded>> retired;
    std::lock_guard lock(models_->mutex);
    models_->change_policy(ModelStore::Policy::preparation, 0, retired);
}

VfsAssetCache::ModelPreparationScope::ModelPreparationScope(const vfs::Vfs& filesystem, const std::uint64_t bytes, const bool bounded,
    StoreHandle store) {
    if (!store) store = filesystem.attachment<ModelStore>();
    std::lock_guard lock(store->mutex);
    if (store->preparation_owner) throw std::logic_error("model preparation window already owned by another preparation");
    if (!bounded) return;
    if (store->galactic_gameplay || store->tactical_load_finished || store->load_depth)
        fallback_reason_ = "a reused gameplay or tactical load phase requires legacy retention";
    for (const auto& [key, entry] : store->models) {
        static_cast<void>(key);
        const auto loaded = entry.weak.lock();
        if (!loaded) continue;
        // A live external owner or an unfinished decode has no proven initial LRU lifetime.
        if (!loaded->complete || (loaded->model && (!entry.retained || !entry.in_lru)))
            fallback_reason_ = "an unfinished or externally held initial model requires legacy retention";
    }
    if (!fallback_reason_.empty()) return; // Legacy scopes neither own policy nor change it.
    store->preparation_entry_budget = store->budget_bytes;
    initial_bytes_ = store->retained_bytes;
    for (auto& [key, entry] : store->models) {
        static_cast<void>(key);
        entry.preparation_protected = entry.in_lru;
    }
    store->preparation_owner = this;
    store->preparation_protected_bytes = initial_bytes_;
    store->budget_bytes = bytes;
    models_ = std::move(store);
}

bool VfsAssetCache::ModelPreparationScope::active() const {
    if (!models_) return false;
    std::lock_guard lock(models_->mutex);
    return models_->preparation_owner == this;
}

VfsAssetCache::ModelPreparationScope::~ModelPreparationScope() {
    if (!models_) return;
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        if (models_->preparation_owner == this) models_->finish_preparation(retired, true);
    }
}

VfsAssetCache::ModelLoadScope::ModelLoadScope(const vfs::Vfs& filesystem) {
    std::vector<std::shared_ptr<Loaded>> retired;
    auto store = filesystem.attachment<ModelStore>();
    std::lock_guard lock(store->mutex);
    const bool interrupted_preparation = store->preparation_owner != nullptr;
    if (interrupted_preparation) store->finish_preparation(retired, false);
    if (!store->galactic_gameplay && !interrupted_preparation && store->load_depth == 0) return;
    models_ = std::move(store);
    if (models_->load_depth++ == 0) {
        ++models_->stats.battle_load_boundaries;
        models_->load_entry_budget = models_->budget_bytes;
        models_->budget_bytes = std::numeric_limits<std::uint64_t>::max();
    }
}

VfsAssetCache::ModelLoadScope::~ModelLoadScope() {
    if (!models_) return;
    std::vector<std::shared_ptr<Loaded>> retired;
    {
        std::lock_guard lock(models_->mutex);
        if (--models_->load_depth == 0) {
            models_->budget_bytes = models_->load_entry_budget;
            models_->trim(retired);
        }
    }
}

std::string VfsAssetCache::sha256(const std::string_view logical_path) {
    // An identity request never takes a digest the FileHashCache supplied, from any memo: it hashes the bytes (below).
    const bool identity = identity_hashes();
    const std::string path(logical_path);
    const auto found = hashes_.find(logical_path);
    if (found != hashes_.end() && (!identity || !store_hashes_.contains(logical_path))) return found->second;
    // The mount-wide memo is shared with every view of the mount; a verified preparation view must keep its own read, which
    // enforces and records its content contract (an out-of-closure file hashes to nothing, a read leaves a receipt).
    const bool shared_memo = !filesystem_->has_content_contract();
    if (shared_memo) {
        std::lock_guard lock(models_->mutex);
        const auto shared = models_->file_hashes.find(logical_path);
        if (shared != models_->file_hashes.end()) {
            const bool from_store = models_->store_hashes.contains(logical_path);
            if (!identity || !from_store) {
                hashes_.insert_or_assign(path, shared->second);
                if (from_store) store_hashes_.insert(path); else store_hashes_.erase(path);
                return shared->second;
            }
        }
    }
    std::string hash;
    core::load_profile::Scope sha_scope(core::load_profile::Phase::model_sha256);
    const core::load_profile::ModelScope sha_timer(logical_path, core::load_profile::ModelField::sha);
    const std::shared_ptr<FileHashCache> hash_cache = shared_memo && !identity ? file_hash_cache() : nullptr;
    bool from_store = false;
    bool opened = false;
    if (auto bytes = filesystem_->open(logical_path)) {
        opened = true;
        const std::span<const std::byte> view(bytes.value().data(), bytes.value().size());
        if (hash_cache) {
            hash = hash_cache->lookup(*filesystem_, logical_path, view);
            if (is_sha256_hex(hash)) {
                from_store = true;
                core::load_profile::count(core::load_profile::Counter::file_hash_hits);
            } else {
                hash.clear();
            }
        }
        if (!from_store) {
            core::load_profile::count(core::load_profile::Counter::sha_bytes, bytes.value().size());
            hash = sim::sha256_hex(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size()));
            if (hash_cache) {
                hash_cache->record(*filesystem_, logical_path, view, hash);
                core::load_profile::count(core::load_profile::Counter::file_hash_puts);
            }
        }
    }
    if (opened && shared_memo) {
        std::lock_guard lock(models_->mutex);
        // A digest of bytes read now replaces a store-derived one; a store-derived one never replaces anything.
        if (!from_store) {
            models_->file_hashes.insert_or_assign(path, hash);
            models_->store_hashes.erase(path);
        } else if (models_->file_hashes.try_emplace(path, hash).second) {
            models_->store_hashes.insert(path);
        }
    }
    hashes_.insert_or_assign(path, hash);
    if (from_store) store_hashes_.insert(path); else store_hashes_.erase(path);
    return hash;
}

bool VfsAssetCache::particle_system(const std::string_view logical_path) {
    const auto loaded = loaded_model(logical_path);
    remember_loaded_hash(logical_path, *loaded);
    return loaded->particle_system;
}

} // namespace eawr::scene
