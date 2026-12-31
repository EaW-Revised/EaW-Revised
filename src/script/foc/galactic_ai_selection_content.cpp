#include "galactic_ai_selection_content.hpp"
#include "galactic_ai_selection_work.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>

namespace eawr::script::foc::ai {
namespace {
namespace gc = sim::galactic;
thread_local GalacticSelectionWork selection_work;
using ContentTypeRow = std::map<gc::TypeId, GalacticSelectionContentType>::value_type;
struct SelectionContentIndex {
    struct Traits { Real combat_power; std::uint64_t category_bits{}; };
    std::map<std::string, gc::TypeId, std::less<>> names;
    std::map<gc::TypeId, Traits> traits;
    explicit SelectionContentIndex(const GalacticSelectionContent& content) {
        ++selection_work.content_indices_built;
        // Match the original first result: lowest content type ID for names,
        // and first authored AI row for duplicate type IDs. Copied keys and
        // traits let expired cache entries release without retaining content.
        for (const auto& row : content.types) {
            ++selection_work.content_index_rows;
            names.emplace(row.second.name, row.first);
        }
        for (const auto& row : content.ai.types) {
            ++selection_work.trait_index_rows;
            traits.emplace(row.type_id, Traits{row.combat_power, row.category_bits});
        }
    }
};
std::shared_ptr<const SelectionContentIndex> prepare_content_index(
    const std::shared_ptr<const GalacticSelectionContent>& content) {
    if (!content) return {};
    // The runtime reconstructs the provider for every query. Reuse by exact
    // immutable content identity across those bindings, without keeping the
    // content alive. Index values own their data; expired entries are pruned.
    struct Entry {
        std::weak_ptr<const GalacticSelectionContent> owner;
        std::shared_ptr<const SelectionContentIndex> index;
    };
    static std::mutex mutex;
    static std::vector<Entry> entries;
    std::scoped_lock lock(mutex);
    std::shared_ptr<const SelectionContentIndex> retained;
    for (auto at = entries.begin(); at != entries.end();) {
        const auto owner = at->owner.lock();
        if (!owner) { at = entries.erase(at); continue; }
        if (owner.get() == content.get() && !owner.owner_before(content) && !content.owner_before(owner)) retained = at->index;
        ++at;
    }
    if (retained) return retained;
    auto index = std::make_shared<const SelectionContentIndex>(*content);
    entries.push_back({content, index});
    return index;
}
core::Diagnostic unavailable(std::string message) {
    return detail::make_error(authoritative::codes::missing_api, std::move(message));
}
Real distance(const galactic_ai::TargetInput& a, const galactic_ai::TargetInput& b) {
    const auto x = to_single(numeric::from_fixed(a.position.x) - numeric::from_fixed(b.position.x));
    const auto y = to_single(numeric::from_fixed(a.position.y) - numeric::from_fixed(b.position.y));
    const auto z = to_single(numeric::from_fixed(a.position.z) - numeric::from_fixed(b.position.z));
    return to_single(square_root(to_single(to_single(x * x) + to_single(y * y) + to_single(z * z))));
}
}
GalacticSelectionWork galactic_selection_work() noexcept { return selection_work; }

GalacticSelectionContent::CarrierLists galactic_carrier_lists(const GalacticSelectionContent& content,
    const std::map<std::string, gc::TypeId, std::less<>>& identities) {
    GalacticSelectionContent::CarrierLists out;
    for (const auto id : content.registered_types) {
        const auto& row = content.types.at(id);
        if (row.craft) continue;
        for (std::size_t tech = 0; tech < row.original->starting_spawned_units.size(); ++tech)
            for (const auto& spawn : row.original->starting_spawned_units[tech]) {
                const auto spawned = identities.find(upper_case(spawn.type));
                if (spawned == identities.end()) continue;
                auto& list = out[spawned->second][tech];
                if (std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
            }
    }
    return out;
}

std::vector<gc::TypeId> galactic_carrier_types(const GalacticSelectionContent& content, gc::TypeId type, std::uint32_t tech) {
    std::vector<gc::TypeId> out;
    const auto found = content.carriers.find(type);
    if (found == content.carriers.end()) return out;
    // WGA-510: the highest tech level at or below the player's (levels past 5 count as 5) that has a list answers alone.
    for (std::size_t level = std::min<std::size_t>(tech, found->second.size() - 1) + 1; level-- > 0;) {
        if (found->second[level].empty()) continue;
        for (const auto carrier : found->second[level]) {
            const auto row = content.types.find(carrier);
            if (row == content.types.end()) continue;
            if (row->second.starbase || row->second.ground_base || row->second.value.structure || row->second.cinematic_only) continue;
            out.push_back(carrier);
        }
        return out;
    }
    return out;
}

bool galactic_magic_type(const GalacticSelectionContentType& source) noexcept {
    const bool member = source.craft || (source.original
        && (source.original->squadron_member.value_or(false) || source.original->ground_company_member.value_or(false)));
    const bool super = source.original && std::ranges::any_of(source.original->category_mask,
        [](const auto& category) { return core::iequals(category, "Super"); });
    if (member || source.transport || super || source.starbase || source.ground_base) return false;
    if (source.cinematic_only) return false; // WGA-253: the original drops such types when it reads the plan, as carriers too
    if (!source.named_hero && source.value.cost < real(1)) return false;
    if (source.named_hero && source.space_model) return false;
    if (source.value.tech > 5 || !source.required_planets.empty() || !source.required_orbiting.empty()) return false;
    return source.hyperspace_capable || source.company || source.value.structure;
}

bool galactic_magic_unlocked(const gc::ProductionPlayer& player, const gc::TechnologyType& type) noexcept {
    const auto listed = [&](const std::vector<gc::TypeId>& list) { return std::binary_search(list.begin(), list.end(), type.type); };
    return !listed(player.locked) && !listed(player.disabled) && (!type.initially_locked || listed(player.unlocked));
}

core::Result<gc::TypeId> galactic_starbase_proposal(const GalacticSelectionContent& content,
    const gc::PlanetProduction* target, gc::TypeId authored) {
    using Result = core::Result<gc::TypeId>;
    const auto marker = content.types.find(authored);
    if (marker == content.types.end()) return Result::failure(unavailable("base proposal original type missing"));
    if (!marker->second.starbase || !target) return Result::success(authored);
    gc::TypeId next{};
    if (target->starbase_type) {
        const auto current = content.types.find(target->starbase_type);
        if (current == content.types.end() || !current->second.original)
            return Result::failure(unavailable("current base original type missing"));
        next = current->second.next_base;
    } else if (const auto first = content.initial_starbase_types.find(target->target_owner);
        first != content.initial_starbase_types.end()) next = first->second;
    if (!next) return Result::success(authored);
    const auto type = content.types.find(next);
    if (type == content.types.end() || !type->second.original)
        return Result::failure(unavailable("next base proposal facts missing"));
    // WGEP-51/481: queued station work and the live cap govern the next-level
    // query, independently of later faction/tech/blockade production admission.
    auto level = target->target_owner && target->space_level < std::max<std::int64_t>(target->maximum_space_level, 5)
        ? target->starbase_owner ? target->space_level + 1 : std::int64_t{1} : std::int64_t{};
    level = std::min(level, target->maximum_space_level);
    for (const auto& queue : target->queues) for (const auto& entry : queue) {
        const auto queued = content.types.find(entry.type);
        if (queued == content.types.end()) return Result::failure(unavailable("queued base type facts missing"));
        if (queued->second.starbase) level = 0;
    }
    return Result::success(type->second.original->base_level.value_or(0) <= level ? next : authored);
}
core::Result<std::vector<gc::PlanetId>> galactic_force_stages(const PlanDef& plan,
    std::span<const galactic_goals::GalacticForceConstraints> constraints, gc::PlanetId target,
    std::string_view reachability, std::span<const gc::PlanetId> sites) {
    using Result = core::Result<std::vector<gc::PlanetId>>;
    if (constraints.size() != plan.taskforces.size()) return Result::failure(unavailable("force staging requires complete authored constraints"));
    std::vector<gc::PlanetId> stages(plan.taskforces.size());
    if (plan.allow_free_store && !plan.magic && target) for (std::size_t force = 0; force < stages.size(); ++force) {
        const auto& options = constraints[force]; gc::PlanetId selected{};
        if (upper_case(reachability) == "SINGLE_HOP_DISCONNECTED") selected = target;
        else for (const auto site : sites) {
            const auto prior = std::span(stages).first(force);
            if (options.unique_stage && std::find(prior.begin(), prior.end(), site) != prior.end()) continue;
            if (!options.unique_stage && options.matching_stage && std::find(prior.begin(), prior.end(), site) == prior.end()) continue;
            selected = site; break;
        }
        stages[force] = selected ? selected : target;
    }
    return Result::success(std::move(stages));
}
static core::Result<bool> read_allowed_production_site(const galactic_ai::WorldInput& input, tactical::PlayerId player, gc::PlanetId planet) {
    auto rows = input.producers.read(player, planet, {}, true);
    if (!rows) return core::Result<bool>::failure(rows.error());
    return core::Result<bool>::success(!rows.value().empty());
}
bool allowed_production_site(const galactic_ai::WorldInput& input, tactical::PlayerId player, gc::PlanetId planet) {
    auto result = read_allowed_production_site(input, player, planet);
    return result && result.value();
}
struct AllowedProductionSites::State { std::vector<std::int8_t> flags; };
AllowedProductionSites::AllowedProductionSites(std::shared_ptr<const galactic_ai::WorldInput> input, tactical::PlayerId player)
    : input_(std::move(input)), player_(player) {
    if (!input_) return;
    // The runtime asks for the same completed input many times per tick. Reuse by exact input identity, without
    // keeping the input alive; expired entries are pruned.
    struct Entry {
        std::weak_ptr<const galactic_ai::WorldInput> owner;
        tactical::PlayerId player{};
        std::shared_ptr<State> state;
    };
    static std::mutex mutex;
    static std::vector<Entry> entries;
    std::scoped_lock lock(mutex);
    for (auto at = entries.begin(); at != entries.end();) {
        const auto owner = at->owner.lock();
        if (!owner) { at = entries.erase(at); continue; }
        if (owner == input_ && at->player == player_) state_ = at->state;
        ++at;
    }
    if (state_) return;
    state_ = std::make_shared<State>();
    state_->flags.assign(input_->targets.size(), -1);
    entries.push_back({input_, player_, state_});
}
core::Result<bool> AllowedProductionSites::at(std::size_t target) const {
    auto& flag = state_->flags.at(target);
    if (flag >= 0) { ++selection_work.allowed_site_reuses; return core::Result<bool>::success(flag != 0); }
    // Ownership is the first gate of every production admission, and the target row carries the owner the producer
    // catalog reads: a player has no allowed producer at a planet it does not own, so that read is not made.
    if (input_->targets[target].owner != player_) { ++selection_work.allowed_site_unowned; flag = 0; return core::Result<bool>::success(false); }
    auto read = read_allowed_production_site(*input_, player_, input_->targets[target].planet);
    if (!read) return read;
    ++selection_work.allowed_site_reads;
    flag = read.value() ? 1 : 0;
    return read;
}
core::Result<std::vector<GalacticSelectionContrast>> galactic_target_contrast(const GalacticWorld& world,
    const Context& context, std::span<const std::uint64_t> categories, Real classified_scale) {
    using Result = core::Result<std::vector<GalacticSelectionContrast>>;
    std::vector<GalacticSelectionContrast> out;
    for (const auto channel : {gc::ProductionDomain::ground, gc::ProductionDomain::space}) {
        const auto total = world.target_enemy_force(context, channel);
        if (!total) return Result::failure(unavailable("target contrast requires cached enemy force and actual defensive structures"));
        out.push_back({channel, 0, *total, false});
    }
    for (const auto channel : {gc::ProductionDomain::ground, gc::ProductionDomain::space}) {
        const auto total = out[channel == gc::ProductionDomain::ground ? 0U : 1U].force;
        for (const auto category : categories) {
            if (!category) return Result::failure(unavailable("classified target contrast category must be nonzero"));
            Real force{};
            if (Real{} < total) {
                const auto value = world.target_enemy_force(context, channel, category);
                if (!value) return Result::failure(unavailable("classified target contrast force is unavailable"));
                force = *value * classified_scale;
            }
            out.push_back({channel, category, force, false});
        }
    }
    return Result::success(std::move(out));
}
namespace {
core::Result<std::vector<GalacticSelectionGarrison>> proposal_garrisons(
    const GalacticSelectionContent& content, gc::TypeId type, std::uint32_t tech, gc::PlanetId target,
    const SelectionContentIndex* prepared) {
    using Result = core::Result<std::vector<GalacticSelectionGarrison>>;
    const auto source = content.types.find(type);
    if (source == content.types.end() || !source->second.original)
        return Result::failure(unavailable("proposal garrison expansion requires its original type"));
    const auto& levels = source->second.original->starting_spawned_units;
    if (tech >= levels.size()) return Result::failure(unavailable("proposal garrison tech is outside the authored level table"));
    auto level = tech;
    while (level && levels[level].empty()) --level;
    const auto& spawned = levels[level];
    const auto planet = content.planets.find(target);
    if (target && planet == content.planets.end()) return Result::failure(unavailable("proposal garrison target terrain is unavailable"));
    std::vector<GalacticSelectionGarrison> out;
    const auto append = [&](std::string_view name) -> core::Result<void> {
        const auto canonical = upper_case(name);
        const ContentTypeRow* unit{};
        if (prepared) {
            ++selection_work.garrison_name_lookups;
            const auto found = prepared->names.find(canonical);
            if (found != prepared->names.end()) {
                const auto row = content.types.find(found->second);
                if (row != content.types.end()) unit = &*row;
            }
        } else {
            const auto found = std::find_if(content.types.begin(), content.types.end(),
                [&](const auto& row) { return row.second.name == canonical; });
            if (found != content.types.end()) unit = &*found;
        }
        // RGC-24: a starting-spawn or escort name that resolves to no type is a null entry; the expansion adds nothing for it.
        if (!unit) return core::Result<void>::success();
        const Real* combat_power{};
        if (prepared) {
            ++selection_work.garrison_trait_lookups;
            const auto found = prepared->traits.find(unit->first);
            if (found != prepared->traits.end()) combat_power = &found->second.combat_power;
        } else {
            const auto found = std::find_if(content.ai.types.begin(), content.ai.types.end(),
                [&](const auto& row) { return row.type_id == unit->first; });
            if (found != content.ai.types.end()) combat_power = &found->combat_power;
        }
        if (!combat_power) return core::Result<void>::failure(unavailable("proposal garrison combat metric is unavailable"));
        Real terrain = real(1);
        if (planet != content.planets.end()) {
            if (const auto environment = content.terrain.find(planet->second.terrain); environment != content.terrain.end())
                if (const auto movement = environment->second.find(unit->second.movement_class); movement != environment->second.end()) terrain = movement->second;
        }
        const auto fallback = unit->second.company || unit->second.ground_base ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
        out.push_back({unit->first, fallback, to_single(*combat_power), terrain, true, unit->second.value.population,
            unit->second.value.cost});
        return core::Result<void>::success();
    };
    for (const auto& spawn : spawned) {
        // The original count getter selects the first entry for this type,
        // even when the authored list contains the same type again.
        const auto first = std::find_if(spawned.begin(), spawned.end(),
            [&](const auto& row) { return upper_case(row.type) == upper_case(spawn.type); });
        for (std::int32_t count = 0; count < first->count; ++count)
            if (const auto added = append(spawn.type); !added) return Result::failure(added.error());
    }
    for (const auto& escort : source->second.space_escorts)
        if (const auto added = append(escort); !added) return Result::failure(added.error());
    return Result::success(std::move(out));
}
}
core::Result<std::vector<GalacticSelectionGarrison>> galactic_proposal_garrisons(
    const GalacticSelectionContent& content, gc::TypeId type, std::uint32_t tech, gc::PlanetId target) {
    return proposal_garrisons(content, type, tech, target, nullptr);
}
bool galactic_hero_stage_applies(const GalacticSelectionContentType& source) noexcept {
    // WGA-489 / HA-03: without a type script even a named hero uses ordinary scoring, unless its live object runs one.
    return source.value.hero && (source.special_weapon || source.type_script);
}
std::vector<sim::EntityId> hero_script_holders(const GalacticSelectionContent& content,
    std::span<const gc::CensusObject> actors, std::span<const gc::MovementContents> contents,
    const std::function<bool(sim::EntityId)>& running) {
    std::vector<sim::EntityId> holders;
    const auto actor = [&](sim::EntityId id) -> const gc::CensusObject* {
        const auto at = std::lower_bound(actors.begin(), actors.end(), id, [](const auto& row, auto key) { return row.id < key; });
        return at != actors.end() && at->id == id ? &*at : nullptr;
    };
    for (const auto& row : actors) {
        if (row.dead || row.delete_pending) continue;
        const auto type = content.types.find(row.original_type);
        if (type == content.types.end() || !type->second.value.hero || type->second.special_weapon) continue;
        const auto& source = type->second;
        const auto* hero = &row;
        if (source.company || (source.original && !source.original->squadron_units.empty())) {
            const auto held = std::lower_bound(contents.begin(), contents.end(), row.id,
                [](const auto& value, auto id) { return value.container < id; });
            if (held == contents.end() || held->container != row.id || held->children.empty()) continue;
            hero = actor(held->children.front().id);
        }
        if (!hero || hero->dead || hero->delete_pending) continue;
        const auto unit = content.types.find(hero->current_type);
        if (unit == content.types.end() || unit->second.lua_script.empty() || !unit->second.value.hero || unit->second.special_weapon) continue;
        if (running(hero->id)) holders.push_back(row.id);
    }
    return holders;
}
class SelectionInputCache {
public:
    using Key = std::tuple<tactical::PlayerId, gc::PlanetId, const GoalType*, const PlanDef*>;
    [[nodiscard]] std::shared_ptr<const GalacticSelectionInput> find(const std::shared_ptr<const void>& snapshot,
        const std::shared_ptr<const void>& world, const Key& key) const {
        const std::scoped_lock lock(mutex_);
        if (snapshot_ != snapshot || world_ != world) return {};
        const auto at = inputs_.find(key);
        return at == inputs_.end() ? nullptr : at->second;
    }
    void store(const std::shared_ptr<const void>& snapshot, const std::shared_ptr<const void>& world, const Key& key,
        std::shared_ptr<const GalacticSelectionInput> input) {
        const std::scoped_lock lock(mutex_);
        // The kept pointers own the objects, so an address can never be reused while it is compared.
        if (snapshot_ != snapshot || world_ != world) { inputs_.clear(); snapshot_ = snapshot; world_ = world; }
        inputs_[key] = std::move(input);
    }
private:
    mutable std::mutex mutex_;
    std::shared_ptr<const void> snapshot_, world_;
    std::map<Key, std::shared_ptr<const GalacticSelectionInput>> inputs_;
};
std::shared_ptr<SelectionInputCache> make_selection_input_cache() { return std::make_shared<SelectionInputCache>(); }
namespace {
// The facts of a plan the stock input cannot supply; with any of them the input is returned unfinished, before the contrast.
std::vector<std::string> unsupplied_stock_facts(const galactic_goals::GalacticPlanConstraints& authored, const PlanDef& plan,
    gc::PlanetId target, bool freestore_present) {
    std::vector<std::string> missing;
    if (authored.additional_cost.value_or(Real{}) != Real{})
        missing.push_back("stock nonzero AdditionalCost retained roster and paid-cost initialization");
    // WGA-63: a stealing plan takes the player's own units of the type instead of making more. PL-25: a plan that names no unit
    // (a cash drop) has nothing to take.
    if (plan.magic && authored.magic_stealing.value_or(false)
        && std::any_of(plan.taskforces.begin(), plan.taskforces.end(), [](const auto& force) { return !force.teams.empty(); }))
        missing.push_back("stock MagicPlanStealing replacement of the player's own units");
    if (target && !plan.ignore_target && !plan.galactic_contrast_qualified)
        missing.push_back("stock plan-authored target contrast lists");
    if (plan.allow_free_store && !plan.magic && !freestore_present)
        missing.push_back("stock freestore membership, AI usability, loss state and path producer");
    return missing;
}
}
GalacticSelectionProvider stock_selection_provider(std::shared_ptr<const GalacticSelectionContent> content,
    std::shared_ptr<const galactic_goals::MaterializedPlanCatalog> plans, std::shared_ptr<const GalacticWorld> world,
    std::shared_ptr<const Engine> engine, std::function<std::shared_ptr<const gc::GalacticSnapshot>()> snapshot,
    GalacticHeroSelectionProvider heroes, GalacticFreestoreSelectionProvider freestore, std::shared_ptr<SelectionInputCache> cache) {
    auto prepared = prepare_content_index(content);
    return [content = std::move(content), prepared = std::move(prepared), plans = std::move(plans), world = std::move(world),
            engine = std::weak_ptr<const Engine>(engine), snapshot = std::move(snapshot), heroes = std::move(heroes), freestore = std::move(freestore), cache = std::move(cache)]
        (tactical::PlayerId player, gc::PlanetId target, const GoalType& goal, const PlanDef& plan)
        -> core::Result<std::shared_ptr<const GalacticSelectionInput>> {
        using Result = core::Result<std::shared_ptr<const GalacticSelectionInput>>;
        std::optional<gc_profile::Scope> part;
        part.emplace(gc_profile::Phase::sel_world);
        const auto manager = engine.lock(); const auto state = snapshot ? snapshot() : nullptr;
        const auto input = world ? world->copy_input() : nullptr;
        if (!manager || !content || !plans || !world || !state || !input || !state->production() || !state->player_economy())
            return Result::failure(unavailable("stock selection requires completed world, content and production owners"));
        const std::shared_ptr<const void> epoch_snapshot = state, epoch_world = input;
        const SelectionInputCache::Key cache_key{player, target, &goal, &plan};
        if (cache) if (auto kept = cache->find(epoch_snapshot, epoch_world, cache_key)) {
            if (!(plan.allow_free_store && !plan.magic)) return Result::success(std::move(kept)); // nothing live in this input
            auto fresh = std::make_shared<GalacticSelectionInput>(*kept);
            const auto copied = freestore(player, target, plan);
            if (!copied) return Result::failure(copied.error());
            fresh->freestore = copied.value();
            return Result::success(std::move(fresh));
        }
        bool live_weights{};
        auto out = std::make_shared<GalacticSelectionInput>();
        const auto authored = plans->constraints.find(plan.name);
        if (authored == plans->constraints.end()) return Result::failure(unavailable("stock plan constraints missing"));
        out->missing_facts = unsupplied_stock_facts(authored->second, plan, target, static_cast<bool>(freestore));
        if (plan.allow_free_store && !plan.magic) {
            part.emplace(gc_profile::Phase::sel_freestore);
            if (freestore) {
                const auto copied = freestore(player, target, plan);
                if (!copied) return Result::failure(copied.error());
                out->freestore = copied.value();
            }
        }
        if (!out->missing_facts.empty()) return Result::success(std::move(out));
        part.emplace(gc_profile::Phase::sel_contrast);
        if (target && !plan.ignore_target) {
            PlayerAi selected; selected.player = player;
            const auto context = world->goal_context(selected, manager->target_of_object(target));
            const auto contrast = galactic_target_contrast(*world, context, plan.galactic_contrast_order, real(1));
            if (!contrast) return Result::failure(contrast.error());
            out->contrast = contrast.value(); out->unscaled_domain_totals = true;
        }
        out->minimum_cost = authored->second.minimum_cost.value_or(Real{}); out->maximum_cost = Real{}; // No authored maximum-plan-cost global is applied.
        bool hero_attachment{};
        for (std::size_t index = 0; index < authored->second.forces.size(); ++index) {
            const auto& force = authored->second.forces[index];
            out->attachment_allowed.emplace_back(!force.deny_heroes, !force.deny_special_weapons && plan.allow_special_weapons);
            if (index < plan.taskforces.size() && !plan.taskforces[index].teams.empty()) hero_attachment |= !force.deny_heroes;
        }
        const auto account = std::find_if(state->player_economy()->players.begin(), state->player_economy()->players.end(), [&](const auto& row) { return row.player == player; });
        if (account == state->player_economy()->players.end()) return Result::failure(unavailable("stock selection player account missing"));
        out->player_tech = static_cast<std::uint32_t>(account->current_tech);
        if (!content->population_check) return Result::failure(unavailable("stock selection global population gate unqualified"));
        out->population_check = *content->population_check;
        const auto population = std::find_if(state->population().begin(), state->population().end(), [&](const auto& row) { return row.player == player; });
        if (out->population_check && population == state->population().end()) return Result::failure(unavailable("stock selection population census missing"));
        if (population != state->population().end()) out->remaining_population = to_single(numeric::from_fixed(population->capacity) - numeric::from_fixed(population->used));
        const auto destination = std::find_if(input->targets.begin(), input->targets.end(), [&](const auto& row) { return row.planet == target; });
        if (target && destination == input->targets.end()) return Result::failure(unavailable("stock selection target absent"));
        part.emplace(gc_profile::Phase::sel_sites);
        const AllowedProductionSites allowed_sites(input, player);
        std::size_t site_index{};
        for (const auto& site : input->targets) {
            const auto allowed = allowed_sites.at(site_index++);
            if (!allowed) return Result::failure(allowed.error());
            if (!allowed.value()) continue;
            const auto reach = target ? world->goal_reachable(player, target, site.planet, goal.reachability) : std::optional{true};
            if (!reach) return Result::failure(unavailable("stock production reachability owner unavailable"));
            if (*reach) out->production_sites.push_back(site.planet);
        }
        out->reachable = !target || !out->production_sites.empty();
        // WGA-254: the freestore marshaller initializes staging only for an
        // ordinary freestore-enabled plan. Missing staging falls back to target.
        std::vector<gc::PlanetId> stage_sites;
        if (target && upper_case(goal.reachability) != "SINGLE_HOP_DISCONNECTED") {
            auto listed = world->goal_sites(player, target, goal.reachability);
            if (!listed) return Result::failure(unavailable("stock stage site list unavailable"));
            stage_sites = std::move(*listed);
        }
        const auto stages = galactic_force_stages(plan, authored->second.forces, target, goal.reachability, stage_sites);
        if (!stages) { return Result::failure(stages.error()); }
        out->force_stages = stages.value();
        const gc::PlanetProduction* location{};
        for (const auto& row : state->production()->planets) if (row.planet == target) location = &row;
        // Free creation has no producer whose admission could answer for faction and locks, so a magic plan reads the lists that
        // admission reads: the player's build lists, and the complete type registry with affiliation and initial lock.
        const auto& technology = state->production()->technology_types;
        const auto registered = [&](gc::TypeId type) -> const gc::TechnologyType* {
            const auto at = std::lower_bound(technology.begin(), technology.end(), type, [](const auto& row, auto id) { return row.type < id; });
            return at != technology.end() && at->type == type ? &*at : nullptr;
        };
        const gc::ProductionPlayer* builder{};
        for (const auto& row : state->production()->players) if (row.player == player) builder = &row;
        if (plan.magic && !builder) return Result::failure(unavailable("stock selection production player missing"));
        std::set<gc::TypeId> proposals;
        for (const auto& force : plan.taskforces) for (const auto& team : force.teams) for (const auto type : team.types) {
            if (plan.magic) {
                const auto* row = registered(type);
                if (!row || !std::binary_search(row->affiliated_players.begin(), row->affiliated_players.end(), player)) {
                    out->foreign_types.insert(type);
                    continue;
                }
            }
            const auto resolved = galactic_starbase_proposal(*content, location, type);
            if (!resolved) return Result::failure(resolved.error());
            if (resolved.value() != type) out->proposal_substitutions.emplace(type, resolved.value());
            proposals.insert(resolved.value());
            // WGA-510: a squadron or other carried type also proposes the ships that carry it, without an affiliation test.
            if (!out->proposal_carriers.contains(type)) {
                auto carriers = galactic_carrier_types(*content, type, out->player_tech);
                for (const auto carrier : carriers) proposals.insert(carrier);
                out->proposal_carriers.emplace(type, std::move(carriers));
            }
        }
        const std::vector<gc::TypeId> requested(proposals.begin(), proposals.end());
        // Only rows of the player's reachable production sites survive the filter below, so read exactly those
        // planets, in ascending planet order: the same rows, in the order of the player-wide read, without
        // evaluating the admission of every other planet's offers.
        std::vector<gc::PlanetId> site_order = out->production_sites;
        std::sort(site_order.begin(), site_order.end());
        part.emplace(gc_profile::Phase::sel_producers);
        std::vector<galactic_ai::ProducerInput> site_rows;
        if (!requested.empty()) for (const auto site : site_order) {
            auto read = input->producers.read(player, site, requested);
            if (!read) return Result::failure(read.error());
            site_rows.insert(site_rows.end(), read.value().begin(), read.value().end());
        }
        for (auto producer : site_rows) {
            const auto type = content->types.find(producer.type); if (type == content->types.end()) continue;
            producer.reachable = true; // read for a reachable production site only
            if (target) {
                const auto source = std::find_if(input->targets.begin(), input->targets.end(), [&](const auto& row) { return row.planet == producer.planet; });
                if (source == input->targets.end()) return Result::failure(unavailable("stock production source absent"));
                producer.distance = distance(*source, *destination);
            }
            producer.hyperspace_speed = type->second.hyperspace_speed;
            const auto factor = content->faction_speed.find(player);
            if (factor == content->faction_speed.end()) return Result::failure(unavailable("stock production faction speed missing"));
            producer.faction_speed_factor = factor->second;
            if (!content->technology_weight && !type->second.value.structure && producer.base_level != producer.required_level)
                return Result::failure(unavailable("stock production technology estimate constant unqualified"));
            producer.technology_weight = content->technology_weight.value_or(Real{});
            out->producers.push_back(producer);
        }
        if (location) {
            for (std::size_t channel = 0; channel < 2; ++channel) {
                const auto occupied = std::count_if(location->objects.begin(), location->objects.end(), [&](const auto& object) {
                    return object.kind == gc::ProductionKind::structure && static_cast<std::size_t>(object.domain) == channel;
                });
                const auto slots = channel == 0 ? location->ground_slots : location->space_slots;
                out->remaining_structure_slots_by_channel[channel] = static_cast<std::uint32_t>(std::max<std::int64_t>(slots - occupied, 0));
            }
        }
        part.emplace(gc_profile::Phase::sel_facts);
        const auto planet = content->planets.find(target);
        for (const auto id : proposals) {
            const auto original = content->types.find(id);
            if (original == content->types.end()) return Result::failure(unavailable("stock proposal original type missing"));
            const auto& source = original->second;
            auto facts = source.value; facts.survival_type = source.survival_type;
            facts.hero = galactic_hero_stage_applies(source);
            // HA-01/HA-04: a denied extra hero attach leaves an authored team
            // ordinary, with neutral hero weight and no object-script cost/escort gates.
            if (!source.special_weapon && !hero_attachment) facts.hero = false;
            if (plan.magic) {
                const auto* row = registered(id);
                facts.magic_allowed = row && galactic_magic_type(source) && galactic_magic_unlocked(*builder, *row);
                // WGA-63: the original replaces a named hero the player already has. Ours has no such replacement, so that hero is
                // left out instead of being there twice. The creation asks again: the plan may name the hero for several places.
                if (facts.magic_allowed && source.named_hero) facts.magic_allowed = std::none_of(state->actor_records().begin(),
                    state->actor_records().end(), [&](const auto& actor) {
                        return actor.owner == player && actor.original_type == id && !actor.dead && !actor.delete_pending;
                    });
            }
            // WGA-482: both base kinds use target admission/quotes, without
            // the special-structure instance and slot checks.
            facts.base = source.starbase || source.ground_base;
            facts.contrast_fallback_channel = source.company || source.ground_base ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
            // WGA-443: every galactic plan expands them, since they also fill teams; only a contrast plan reads the target's terrain.
            auto garrisons = proposal_garrisons(*content, id, std::min<std::uint32_t>(out->player_tech, 5U),
                plan.ignore_target ? gc::PlanetId{} : target, prepared.get());
            if (!garrisons) return Result::failure(garrisons.error());
            facts.garrisons = std::move(garrisons).value();
            facts.terrain_allowed = true; facts.terrain_effectiveness = real(1);
            ++selection_work.proposal_trait_lookups;
            const auto found_type = prepared->traits.find(id);
            const auto* type = found_type == prepared->traits.end() ? nullptr : &found_type->second;
            if (!type) return Result::failure(unavailable("stock original AI type missing"));
            if (planet != content->planets.end()) {
                facts.terrain_allowed = (planet->second.restricted_categories & type->category_bits) == 0
                    && std::find(planet->second.restricted_types.begin(), planet->second.restricted_types.end(), id) == planet->second.restricted_types.end();
                if (const auto terrain = content->terrain.find(planet->second.terrain); terrain != content->terrain.end())
                    if (const auto movement = terrain->second.find(source.movement_class); movement != terrain->second.end()) facts.terrain_effectiveness = movement->second;
            }
            facts.instance_allowed = true; facts.instance_remaining = std::numeric_limits<std::uint32_t>::max();
            if (facts.structure) {
                facts.instance_allowed = false;
                if (location) for (const auto& offer : location->offers) if (offer.type == id) {
                    const auto count = std::count_if(location->objects.begin(), location->objects.end(), [&](const auto& object) { return object.type == id; });
                    facts.instance_allowed = offer.planet_limit < 0 || count < offer.planet_limit;
                    facts.instance_remaining = offer.planet_limit < 0 ? std::numeric_limits<std::uint32_t>::max()
                        : static_cast<std::uint32_t>(std::max<std::int64_t>(offer.planet_limit - count, 0));
                }
            }
            if (facts.structure || facts.base) for (const auto& producer : out->producers)
                if (producer.type == id && producer.planet == target && producer.admission == gc::ProductionAdmission::allowed) {
                    facts.target_cost = numeric::from_fixed(producer.cost);
                    facts.target_build_seconds = numeric::from_fixed(producer.build_seconds);
                    break;
                }
            if (facts.hero && heroes) {
                gc_profile::Scope hero_scope(gc_profile::Phase::sel_heroes);
                live_weights = true;
                const auto weights = heroes(player, target, id, plan); if (!weights) return Result::failure(weights.error());
                facts.hero_weight = weights.value().target_weight; facts.escort_weight = weights.value().escort_weight;
                facts.hero_minimum_cost = weights.value().minimum_cost; facts.hero_maximum_cost = weights.value().maximum_cost;
                facts.hero_containment_allowed = weights.value().containment_allowed;
            } // Absent hero owner rejects that candidate through containment, never a guessed weight.
            out->types.emplace(id, std::move(facts));
        }
        out->complete = true;
        if (cache && !live_weights) {
            auto pure = std::make_shared<GalacticSelectionInput>(*out);
            pure->freestore.clear();
            cache->store(epoch_snapshot, epoch_world, cache_key, std::move(pure));
        }
        return Result::success(std::move(out));
    };
}
GalacticBuildSiteReader stock_build_site_reader(std::shared_ptr<const GalacticSelectionContent> content,
    std::shared_ptr<const GalacticWorld> world, std::function<std::shared_ptr<const gc::GalacticSnapshot>()> snapshot) {
    return [content = std::move(content), world = std::move(world), snapshot = std::move(snapshot)](tactical::PlayerId player,
        gc::PlanetId target, gc::PlanetId staging, bool synchronized, gc::TypeId type,
        std::span<const gc::PlanetId> planets) -> core::Result<GalacticBuildSites> {
        using Result = core::Result<GalacticBuildSites>;
        const auto state = snapshot ? snapshot() : nullptr;
        const auto input = world ? world->copy_input() : nullptr;
        if (!content || !state || !input || !state->production())
            return Result::failure(unavailable("stock build sites require completed world, content and production owners"));
        const auto object = content->types.find(type);
        if (object == content->types.end()) return Result::failure(unavailable("stock build type missing"));
        const auto& row = object->second;
        GalacticBuildSites out;
        out.forced = target && (row.value.structure || row.ground_base || row.starbase); // WGA-342: without a goal planet any planet may bid
        out.channel = row.value.channel;
        out.build_seconds = row.value.build_seconds;
        // WGA-523: a type that must reach a staging planet and cannot travel gets no planet.
        if (!out.forced && staging && !row.hyperspace_capable && !row.company) return Result::success(std::move(out));
        const auto faction = content->faction_speed.find(player);
        if (faction == content->faction_speed.end() || !content->technology_weight)
            return Result::failure(unavailable("stock build site faction speed or level weight missing"));
        const auto at = [&](gc::PlanetId id) { return std::find_if(input->targets.begin(), input->targets.end(), [&](const auto& entry) { return entry.planet == id; }); };
        const auto stage = at(staging);
        if (staging && stage == input->targets.end()) return Result::failure(unavailable("stock build staging planet missing"));
        // WGA-522: which reach a request needs follows from where the unit has to go, not from the goal type.
        const auto destination = staging ? staging : target;
        const std::string_view policy = row.original && row.original->stealth_company.value_or(false) ? "ANY"
            : synchronized ? "ENEMY_UNDEFENDED" : staging ? "FRIENDLY_ONLY" : "ENEMY_DESTINATION";
        for (const auto& planet : state->production()->planets) {
            if (!std::binary_search(planets.begin(), planets.end(), planet.planet) || (out.forced && planet.planet != target)) continue;
            const auto owned = at(planet.planet);
            if (owned == input->targets.end() || owned->owner != player) continue;
            const auto rows = input->producers.read(player, planet.planet, std::span(&type, 1));
            if (!rows) return Result::failure(rows.error());
            const auto producer = std::find_if(rows.value().begin(), rows.value().end(), [&](const auto& entry) {
                return entry.domain == out.channel && entry.admission == gc::ProductionAdmission::allowed; });
            if (producer == rows.value().end()) continue;
            if (destination && !out.forced) {
                const auto reach = world->goal_reachable(player, destination, planet.planet, policy);
                if (!reach) return Result::failure(unavailable("stock build site reachability owner unavailable"));
                if (!*reach) continue;
            }
            const auto offer = std::find_if(planet.offers.begin(), planet.offers.end(), [&](const auto& entry) { return entry.type == type; });
            if (offer == planet.offers.end()) continue;
            GalacticBuildSite site; site.planet = planet.planet;
            site.build_seconds = numeric::from_fixed(producer->build_seconds); site.price = producer->cost;
            if (staging && !out.forced && Real{} < row.hyperspace_speed) {
                const Real speed = to_single(to_single(row.hyperspace_speed * faction->second) * real(producer->logical_fps));
                site.travel_seconds = to_single(distance(*owned, *stage) / speed);
            }
            const auto levels = offer->required_ground_level == 0 ? planet.space_level - offer->required_space_level
                : planet.ground_level - offer->required_ground_level;
            site.level_factor = to_single(to_single(real(levels) * *content->technology_weight) + real(1));
            site.landing_full = !destination && row.company && planet.maximum_ground_forces <= planet.landed_transports;
            out.sites.push_back(site);
        }
        std::sort(out.sites.begin(), out.sites.end(), [](const auto& a, const auto& b) { return a.planet < b.planet; });
        return Result::success(std::move(out));
    };
}
GalacticFreestoreSelectionProvider stock_freestore_reader(std::shared_ptr<const galactic_goals::MaterializedPlanCatalog> plans,
    std::shared_ptr<const GalacticWorld> world, std::shared_ptr<const Engine> engine, GalacticFreestoreSelectionProvider freestore) {
    return [plans = std::move(plans), world = std::move(world), engine = std::weak_ptr<const Engine>(engine), freestore = std::move(freestore)]
        (tactical::PlayerId player, gc::PlanetId target, const PlanDef& plan) -> core::Result<std::vector<GalacticSelectionObject>> {
        using Result = core::Result<std::vector<GalacticSelectionObject>>;
        const auto manager = engine.lock();
        if (!manager || !plans || !world) return Result::failure(unavailable("stock selection requires completed world, content and production owners"));
        const auto authored = plans->constraints.find(plan.name);
        if (authored == plans->constraints.end()) return Result::failure(unavailable("stock plan constraints missing"));
        const bool has_freestore = plan.allow_free_store && !plan.magic && freestore;
        const auto missing = unsupplied_stock_facts(authored->second, plan, target, static_cast<bool>(freestore));
        std::vector<GalacticSelectionObject> rows;
        if (has_freestore) {
            gc_profile::Scope part(gc_profile::Phase::sel_freestore);
            auto copied = freestore(player, target, plan);
            if (!copied) return Result::failure(copied.error());
            rows = std::move(copied).value();
        }
        if (!missing.empty()) return Result::success(std::move(rows));
        if (target && !plan.ignore_target) {
            // The contrast reads are cached perception reads: they publish the world's cache and visibility rows.
            gc_profile::Scope part(gc_profile::Phase::sel_contrast);
            PlayerAi selected; selected.player = player;
            const auto context = world->goal_context(selected, manager->target_of_object(target));
            const auto contrast = galactic_target_contrast(*world, context, plan.galactic_contrast_order, real(1));
            if (!contrast) return Result::failure(contrast.error());
        }
        return Result::success(std::move(rows));
    };
}
GalacticStageSpeedReader galactic_stage_speed_reader(std::shared_ptr<const GalacticSelectionContent> content) {
    return [content = std::move(content)](tactical::PlayerId player, const sim::galactic::GalacticSnapshot& snapshot,
                                          tactical::TypeId type) -> core::Result<Real> {
        const auto object = content->types.find(type);
        const auto faction = content->faction_speed.find(player);
        if (object == content->types.end() || faction == content->faction_speed.end() || !snapshot.movement())
            return core::Result<Real>::failure(unavailable("synchronized staging type/faction/mode speed"));
        const auto speed = to_single(to_single(to_single(object->second.hyperspace_speed * faction->second)
            * real(sim::tactical::logical_frames_per_second))
            * script::numeric::from_fixed(snapshot.movement()->mode_modifier));
        return core::Result<Real>::success(speed);
    };
}
}
