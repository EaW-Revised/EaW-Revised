#include "session_impl.hpp"
#include "checkpoint_fields_internal.hpp" // include-guard: keep (checkpoint archive definitions)
#include "land_checkpoint_fields_internal.hpp"
#include "session_land_garrison.hpp"
#include "session_land_direct.hpp"
#include "session_land_sites.hpp"
#include "tactical_internal.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/object_type_crc.hpp"

#include <limits>
#include <map>
#include <set>

namespace eawr::sim::tactical {
namespace {
// Coordinator-reserved section 18; the version word inside the section is the container version (one source of truth).
// Also frames the land-only canonical tail.
constexpr auto section_id = static_cast<std::uint16_t>(checkpoint::SectionId::land_state);
constexpr std::uint16_t section_version = checkpoint::land_state_section_version;
using MemberFields = checkpoint_detail::Fields<LandMovingMember>;
}

namespace {
// Appends rows to a retained buffer through the same field lists the whole-section writer uses.
template <class Rows>
void encode_rows(std::vector<std::uint8_t>& buffer, const Rows& rows, const std::size_t begin, const std::size_t end) {
    checkpoint_detail::Writer out;
    out.bytes.swap(buffer);
    for (auto i = begin; i < end; ++i) out(rows[i]);
    out.bytes.swap(buffer);
}
void append_parts(std::vector<std::uint8_t>& bytes, const std::array<std::vector<std::uint8_t>, tick_partition_count>& parts) {
    for (const auto& part : parts) {
        // Same aggregate budget the serial writer enforces byte by byte.
        if (part.size() > checkpoint_detail::byte_limit || bytes.size() > checkpoint_detail::byte_limit - part.size())
            throw checkpoint_detail::Invalid("state exceeds byte budget");
        bytes.insert(bytes.end(), part.begin(), part.end());
    }
}
}

// Worker phase: partition-owned slices of the large land record vectors, in ascending index order.
void TacticalSession::Impl::encode_land_partition(const std::size_t partition) const {
    auto& state = *land;
    const auto rows = state.occupancy.occupations();
    const auto& moving = state.movement.state();
    state.occupation_parts[partition].clear(); state.squad_parts[partition].clear(); state.member_parts[partition].clear();
    auto range = partition_range(partition, rows.size());
    encode_rows(state.occupation_parts[partition], rows, range.begin, range.end);
    range = partition_range(partition, moving.squads.size());
    encode_rows(state.squad_parts[partition], moving.squads, range.begin, range.end);
    range = partition_range(partition, moving.members.size());
    encode_rows(state.member_parts[partition], moving.members, range.begin, range.end);
    checkpoint_detail::Writer walkers;
    auto& part = state.walker_parts[partition];
    part.clear();
    walkers.bytes.swap(part);
    for (auto i = range.begin; i < range.end; ++i) MemberFields::stride(walkers, moving.members[i]);
    walkers.bytes.swap(part);
    // Contacts are the largest vector of the serial tail in a dense fight; same row encoder, same order.
    state.contact_parts[partition].clear();
    range = partition_range(partition, moving.contacts.size());
    encode_rows(state.contact_parts[partition], moving.contacts, range.begin, range.end);
}

// Byte layout is the field list (clear_bit, occupancy{occupations, changed, revision}, movement{...}, requests, searches).
// With `partitioned` the record vectors come from encode_land_partition, concatenated in ascending partition order.
std::vector<std::uint8_t> TacticalSession::Impl::land_bytes(const bool partitioned) const {
    if (!land) return {};
    auto& state = *land;
    const auto rows = state.occupancy.occupations();
    const auto& moving = state.movement.state();
    checkpoint_detail::Writer out;
    checkpoint_detail::configure_land_archive(out);
    out.bytes.reserve(state.canonical_size_hint);
    const auto records = [&](const auto& all, const auto& parts) {
        out(static_cast<std::uint64_t>(all.size()));
        if (partitioned) { append_parts(out.bytes, parts); return; }
        for (const auto& row : all) out(row);
    };
    out(section_id, section_version, state.occupancy.terrain().identity(), state.content.clear_bit, state.domination,
        state.light);
    records(rows, state.occupation_parts);
    const auto changed = state.occupancy.changed_cells();
    out(static_cast<std::uint64_t>(changed.size()));
    for (const auto cell : changed) out(cell);
    out(state.occupancy.revision(), moving.tick);
    records(moving.squads, state.squad_parts);
    records(moving.members, state.member_parts);
    out(moving.contact_settings);
    records(moving.contacts, state.contact_parts);
    out(moving.contact_complexity, moving.last_contact_frame, moving.contacts_serviced, state.requests,
        state.combat_state, state.dynamic_children, state.formations, state.landings, state.landed, state.next_landing,
        state.walking_formations, state.garrison_entries, state.ongoing_effects, state.duels);
    // Section 28 follows the complete section 27 effect list. The earlier rosters
    // determine the counts and order, including occupants detached from movement.
    if (partitioned) append_parts(out.bytes, state.walker_parts);
    else for (const auto& member : moving.members) MemberFields::stride(out, member);
    for (const auto& [id, entry] : state.garrison_entries)
        if (entry.detached) for (const auto& member : entry.detached->members) MemberFields::stride(out, member);
    out(state.force_disable_stamps, state.ability_motion, state.base_shields, state.shield_crossings, state.bombardments,
        state.bombing_runs);
    out(static_cast<std::uint64_t>(state.searches.size()));
    for (const auto& [id, search] : state.searches) out(id, LandPathService::checkpoint(search));
    // Only a map with environment records has this tail; the content identity keeps the two layouts apart.
    if (!state.content.environments.empty()) {
        const auto& weather = state.environment.weather;
        out(state.environment.stream, weather.loaded, weather.pattern, weather.easing,
            weather.timer, weather.elapsed, weather.type, weather.intensity, weather.changes);
    }
    state.canonical_size_hint = out.bytes.size();
    return std::move(out.bytes);
}

core::Result<std::vector<std::uint8_t>> TacticalSession::save_land_checkpoint_state() const {
    try { return core::Result<std::vector<std::uint8_t>>::success(impl_->land_bytes(false)); }
    catch (const checkpoint_detail::Invalid& error) {
        return core::Result<std::vector<std::uint8_t>>::failure(detail::diagnostic(diagnostic_codes::resource_limit, error.what()));
    }
}

core::Result<void> TacticalSession::Impl::restore_land(const std::span<const std::uint8_t> bytes) {
    using checkpoint_detail::Invalid;
    try {
        if (!land || bytes.empty()) throw Invalid("land section and session domain disagree");
        checkpoint_detail::Reader in(bytes);
        checkpoint_detail::configure_land_archive(in);
        std::uint16_t id{}, version{};
        std::array<std::uint8_t, 32> terrain_identity{};
        std::uint32_t clear_bit{};
        std::optional<session_detail::LandDominationHold> domination;
        std::uint32_t light{};
        LandOccupancy::Checkpoint occupancy;
        LandMovement::Checkpoint moving;
        std::map<EntityId, LandPathRequest> requests;
        session_detail::LandCombatState combat_state;
        std::vector<EntityId> dynamic_children;
        std::map<EntityId, LandFormationOrder> formations;
        std::vector<session_detail::LandLanding> landings;
        std::vector<EntityId> landed;
        std::uint64_t next_landing{};
        std::map<EntityId, session_detail::LandWalkingFormation> walking_formations;
        std::map<EntityId, session_detail::LandGarrisonEntry> garrison_entries;
        std::vector<session_detail::LandDuel> duels;
        std::vector<session_detail::LandOngoingEffect> ongoing_effects;
        std::map<EntityId, std::uint64_t> force_disable_stamps;
        std::map<EntityId, session_detail::LandAbilityMotion> ability_motion;
        std::vector<session_detail::LandBaseShield> base_shields;
        std::vector<session_detail::LandShieldCrossing> shield_crossings;
        std::vector<session_detail::LandBombardment> bombardments;
        std::vector<session_detail::LandBombingRun> bombing_runs;
        in(id, version, terrain_identity, clear_bit);
        if (id != section_id || version != section_version || terrain_identity != land->occupancy.terrain().identity()
            || clear_bit != land->content.clear_bit)
            throw Invalid("land section terrain or version disagrees with session");
        in(domination, light, occupancy, moving, requests, combat_state, dynamic_children, formations,
            landings, landed, next_landing, walking_formations, garrison_entries, ongoing_effects, duels);
        for (auto& member : moving.members) MemberFields::stride(in, member);
        for (auto& [object, entry] : garrison_entries)
            if (entry.detached) for (auto& member : entry.detached->members) MemberFields::stride(in, member);
        in(force_disable_stamps, ability_motion, base_shields, shield_crossings, bombardments, bombing_runs);
        if (moving.tick != completed_tick) throw Invalid("land section tick disagrees with session");
        if (light != 0 && light >= land->content.lights.size()) throw Invalid("land section light disagrees with the map");
        // A transfer can nominate a contender with no installed test. Ownership is rechecked only on expiry.
        if (domination && (victory.condition != VictoryCondition::control_point_domination
            || !land->content.domination_services || domination->remaining > *land->content.domination_services
            || (!outcome && domination->remaining <= 0)
            || !std::binary_search(victory.contenders.begin(), victory.contenders.end(), domination->player)
            || std::none_of(snapshot_players.begin(), snapshot_players.end(), [&](const SnapshotPlayer& player) {
                return player.player_id == domination->player && !player.neutral;
            })))
            throw Invalid("land domination hold disagrees with session");
        const auto original = land->movement.checkpoint();
        // Version 11: the landed companies (LC-51) add members and squads to the setup roster; they are named by `landed`.
        if (!std::is_sorted(landed.begin(), landed.end()) || std::adjacent_find(landed.begin(), landed.end()) != landed.end()
            || moving.members.size() > original.members.size() + landed.size()
            || moving.squads.size() > original.squads.size() + landed.size()
            || moving.contact_settings != land->content.contacts || requests.size() != moving.squads.size()
            || combat_state.targets.size() != moving.squads.size())
            throw Invalid("land section roster disagrees with content");
        const auto live = sorted_live();
        for (const auto& [object, clock] : combat_state.weapon_clocks) {
            if (!session_detail::land_live_unit(live, object) || clock.clip >= LandWeaponAnimation::count
                || clock.outgoing >= LandWeaponAnimation::count || clock.last_shot > completed_tick
                || clock.relax_frames > 90U + logical_frames_per_second
                || clock.blend.raw() < 0 || clock.blend.raw() > math::Fixed::scale
                || clock.cursor.raw() < 0 || clock.prior.raw() < 0 || clock.blend_ticks.raw() < 0
                || clock.step.raw() < 0 || clock.prior_step.raw() < 0
                || clock.cursor.floor_to_integer() > std::numeric_limits<std::uint32_t>::max()
                || clock.prior.floor_to_integer() > std::numeric_limits<std::uint32_t>::max()
                || clock.facing.raw() < -math::Fixed::scale || clock.facing.raw() > math::Fixed::scale)
                throw Invalid("invalid land weapon clock");
        }
        const auto alive = [&](EntityId object) {
            const auto unit = std::lower_bound(live.begin(), live.end(), object,
                [](const auto& row, EntityId id) { return row.state.entity_id < id; });
            return unit != live.end() && unit->state.entity_id == object;
        };
        // Version 11 permits deaths and the economy's created children (dynamic_children), never other new identities or rebindings. Slots are mutable (WLPA-84) and are not
        // compared; the authored extents and spacing gap are. Compare the bound squad identity rather than its old index.
        for (const auto& expected : land->content.occupations) {
            const auto saved = std::find_if(occupancy.occupations.begin(), occupancy.occupations.end(),
                [&](const auto& row) { return row.object == expected.object; });
            if (alive(expected.object) ? saved == occupancy.occupations.end() || *saved != expected
                                      : saved != occupancy.occupations.end())
                throw Invalid("land static occupation disagrees with live content");
        }
        // LC-55: the economy's created objects are archived as ids; each must be a live unit that is neither a
        // setup identity nor a member or squad, and carries no occupation of its own (LE-OCCUPY).
        if (!std::is_sorted(dynamic_children.begin(), dynamic_children.end())
            || std::adjacent_find(dynamic_children.begin(), dynamic_children.end()) != dynamic_children.end())
            throw Invalid("land dynamic children are not strictly ascending");
        const auto dynamic = [&](EntityId object) {
            return std::binary_search(dynamic_children.begin(), dynamic_children.end(), object);
        };
        for (const auto child : dynamic_children) {
            const auto member = std::find_if(moving.members.begin(), moving.members.end(),
                [&](const auto& row) { return row.object == child; });
            const auto squad = std::find_if(moving.squads.begin(), moving.squads.end(),
                [&](const auto& row) { return row.object == child; });
            if (!alive(child) || std::binary_search(landed.begin(), landed.end(), child)
                || member != moving.members.end() || squad != moving.squads.end()
                || land->bindings.contains(child) || land->static_roots.contains(child))
                throw Invalid("land dynamic child disagrees with live content");
        }
        for (const auto& saved : occupancy.occupations) {
            const auto member = std::find_if(moving.members.begin(), moving.members.end(),
                [&](const auto& row) { return row.object == saved.object; });
            const auto fixed = std::find_if(land->content.occupations.begin(), land->content.occupations.end(),
                [&](const auto& row) { return row.object == saved.object; });
            if (!alive(saved.object) || dynamic(saved.object)
                || (member == moving.members.end() && fixed == land->content.occupations.end()))
                throw Invalid("land section contains an unbound occupation");
        }
        // Landing records: strictly ascending, owned by a declared player, bound to a company, timed within the session.
        std::uint64_t last_landing{};
        struct PendingObject {
            const session_detail::LandLanding* landing;
            const LandCompanyBinding* binding;
            std::size_t member_limit;
            const UnitState* unit{};
            const LandMovingMember* member{};
        };
        std::map<EntityId, PendingObject> pending_objects;
        session_detail::LandProductionIndex transfers;
        for (const auto& landing : landings) {
            const auto binding = std::find_if(land->content.companies.begin(), land->content.companies.end(),
                [&](const auto& row) { return row.type == landing.company; });
            if (landing.sequence <= last_landing || landing.sequence >= next_landing || !player_of(landing.owner)
                || binding == land->content.companies.end()
                || landing.phase > static_cast<std::uint8_t>(session_detail::LandLandingPhase::departing)
                || landing.phase_frame < landing.created_frame || landing.phase_frame >= moving.tick
                || !std::is_sorted(landing.deployed.begin(), landing.deployed.end()))
                throw Invalid("land landing record disagrees with content");
            if (landing.garrison && std::none_of(setup.free_garrisons.begin(), setup.free_garrisons.end(),
                [&](const auto& row) {
                    return row.player == landing.owner
                        && std::find(row.templates.begin(), row.templates.end(), landing.company) != row.templates.end();
                }))
                throw Invalid("land landing has no matching free-garrison template");
            const auto group = session_detail::land_unload_range(binding->company, landing.next_group);
            const auto phase = landing.phase_of();
            using Phase = session_detail::LandLandingPhase;
            const bool has_group = phase == Phase::unloading && landing.next_group != 0;
            if (!group
                || (phase < Phase::unloading && landing.next_group != 0)
                || (phase == Phase::departing && landing.next_group == 0)
                || (!has_group && !landing.deployed.empty()))
                throw Invalid("land landing cursor disagrees with deployment");
            // LR5-05/10/19: moving.tick is the next frame to run. Waiting retains the creation frame, and the
            // first hold starts on entry to unloading. A zero hold still allows just one group per frame.
            if ((phase == Phase::waiting && landing.phase_frame != landing.created_frame)
                || (phase < Phase::unloading && landing.hold_until != 0))
                throw Invalid("land landing timer started before unloading");
            if (phase == Phase::unloading) {
                const auto hold = land->content.reinforcement.unload_frames;
                const auto elapsed = moving.tick - 1 - landing.phase_frame;
                const auto groups = hold == 0 ? elapsed + 1 : elapsed / hold;
                const auto deadline = hold == 0 ? moving.tick - 1 : landing.phase_frame + (groups + 1) * hold;
                // LR5-10: a held deployment card shortens later waits, so the history is not one fixed step.
                const bool shortened = std::any_of(economy.command_bonuses.begin(), economy.command_bonuses.end(),
                    [](const CommandBonusProfile& row) { return row.deploy_delta.raw() != 0; });
                if (shortened ? landing.next_group > elapsed + 1 || landing.hold_until + 1 < moving.tick
                        || landing.hold_until > moving.tick - 1 + hold
                    : landing.next_group != groups || landing.hold_until != deadline)
                    throw Invalid("land unload timer disagrees with deployment");
            }
            // LR5-11/17: landed includes old deliveries and casualties. Only the deployed prefix of this
            // company can still be waiting for control, population and free-garrison registration.
            if (!landing.deployed.empty()) {
                const auto limit = group->begin;
                for (const auto object : landing.deployed) {
                    // A direct section reload may already have bindings for these arrivals. A setup binding
                    // cannot become an arrival just by inserting its id in the incoming landed list.
                    const bool existing_arrival = std::binary_search(land->landed.begin(), land->landed.end(), object);
                    if (!std::binary_search(landed.begin(), landed.end(), object) || dynamic(object)
                        || (land->bindings.contains(object) && !existing_arrival) || shares.contains(object)
                        || !pending_objects.emplace(object, PendingObject{&landing, &*binding, limit}).second)
                        throw Invalid("land pending object is ineligible or duplicated");
                }
            }
            if (landing.next_group == 0) ++transfers.counts[{landing.owner, landing.company}];
            last_landing = landing.sequence;
        }
        // WLAB-34: validate each replacement against both the occupant's rule
        // and the original vehicle. No other member can acquire a different type.
        std::map<EntityId, TypeId> stolen;
        std::set<EntityId> thieves;
        for (const auto& effect : ongoing_effects) {
            const auto* theft = std::get_if<session_detail::LandVehicleTheft>(&effect);
            if (!theft) continue;
            const auto* thief = session_detail::land_live_unit(live, theft->thief);
            const auto* host = session_detail::land_live_unit(live, theft->vehicle);
            const auto clone = land->content.captured_vehicles.find(theft->original);
            if (!thief || !host || !thief->script_view || !thief->script_view->hidden || !thief->script_view->unselectable
                || thief->state.owner != host->state.owner || !thieves.insert(theft->thief).second
                || clone == land->content.captured_vehicles.end() || clone->second != host->state.type_id
                || !stolen.emplace(theft->vehicle, theft->original).second)
                throw Invalid("invalid captured vehicle or occupant");
            const auto rule = land->content.vehicle_thieves.find(thief->state.type_id);
            if (rule == land->content.vehicle_thieves.end()
                || !std::binary_search(rule->second.targets.begin(), rule->second.targets.end(), theft->original))
                throw Invalid("vehicle outside thief's eligible types");
        }
        // Company expansion describes the purchased types. Check each replacement
        // before using its original type to validate a live or detached roster.
        struct ConversionBinding { TypeId original; const UnitState* current; };
        std::map<EntityId, ConversionBinding> converted;
        for (const auto& effect : ongoing_effects) {
            const auto* change = std::get_if<session_detail::LandConversion>(&effect);
            if (!change) continue;
            const auto* body = session_detail::land_live_unit(live, change->object);
            if (!body) {
                for (const auto& entry : garrison_entries) {
                    body = session_detail::land_live_unit(entry.second.hidden, change->object);
                    if (body) break;
                }
            }
            // The conversion records who took the pad at hack time. Reclamation,
            // capture and scripts can subsequently change its live owner (LC-55).
            if (!body || (body->state.owner != change->owner && !economy.pads.point(body->state.type_id))
                || !player_of(change->owner)
                || (land->content.bribes.empty() && land->content.hacks.empty() && land->content.conversion_blasts.empty())
                || (change->blast && land->content.conversion_blasts.empty())
                || !converted.emplace(change->object, ConversionBinding{change->original, &body->state}).second)
                throw Invalid("invalid land conversion");
            const auto bound = land->bindings.find(change->object);
            if (bound != land->bindings.end() && bound->second.first != change->original && bound->second.first != body->state.type_id)
                throw Invalid("conversion disagrees with setup");
            // Capture can follow conversion. The theft record has already
            // validated the captured clone against its pre-capture type.
            const auto prior = stolen.find(change->object);
            const auto result_type = prior == stolen.end() ? body->state.type_id : prior->second;
            if (result_type != change->original) {
                const auto replacement = land->content.conversion_replacements.find(change->original);
                if (replacement == land->content.conversion_replacements.end() || replacement->second != result_type)
                    throw Invalid("unbound conversion replacement");
            }
        }
        const auto company_type = [&](const UnitState& unit) {
            if (const auto it = converted.find(unit.entity_id); it != converted.end()) return it->second.original;
            if (const auto it = stolen.find(unit.entity_id); it != stolen.end()) return it->second;
            return unit.type_id;
        };
        // WLPA-06: captured and converted types need not appear in the
        // purchased company. Use the original root and member types for
        // both live and garrisoned units before restoring path requests.
        const auto member_widths = session_detail::land_member_widths(land->content);
        if (!member_widths) throw Invalid("ambiguous land member occupation grid within one company");
        std::map<TypeId, std::uint32_t> team_widths;
        for (const auto& binding : land->content.companies)
            team_widths.emplace(binding.type, binding.company.container_occupation_width);
        const auto rebind = [&](const auto& roster, auto& squad, auto& member, LandPathRequest& request) {
            const auto type_of = [&](EntityId object) {
                const auto* unit = session_detail::land_live_unit(roster, object);
                if (!unit) throw Invalid("missing land grid owner");
                return company_type(unit->state);
            };
            const auto company = type_of(squad.object);
            const auto profile = member_widths->find({company, type_of(member.object), member.source.type});
            if (profile == member_widths->end()) throw Invalid("missing land member grid");
            member.profile.occupation_width = profile->second;
            if (squad.has_formation) {
                const auto team = team_widths.find(company);
                if (team == team_widths.end()) throw Invalid("missing land team grid");
                squad.occupation_width = team->second;
            } else squad.occupation_width = profile->second;
            request.occupation_width = squad.occupation_width;
        };
        for (auto& member : moving.members) {
            if (member.squad >= moving.squads.size()) throw Invalid("missing land grid squad");
            auto& squad = moving.squads[member.squad];
            const auto request = requests.find(squad.object);
            if (request == requests.end()) throw Invalid("missing land grid request");
            rebind(live, squad, member, request->second);
        }
        for (auto& [lead, order] : formations)
            if (const auto request = requests.find(lead); request != requests.end())
                order.request.occupation_width = request->second.occupation_width;
        for (auto& pair : garrison_entries) {
            auto& entry = pair.second;
            if (entry.detached)
                for (auto& member : entry.detached->members)
                    rebind(entry.hidden, entry.detached->squad, member, entry.request);
        }
        // A squad and all its surviving members travel together, even inside a garrison host (G-05).
        const auto bind_pending = [&](const LandMovingMember& member, EntityId squad, const auto& roster) {
            if (pending_objects.empty()) return;
            const auto body = pending_objects.find(member.object);
            const auto root = pending_objects.find(squad);
            if (body == pending_objects.end() && root == pending_objects.end()) return;
            if (body == pending_objects.end() || root == pending_objects.end() || body->second.landing != root->second.landing
                || body->second.unit || root->second.member)
                throw Invalid("land pending member and squad disagree on their landing");
            const auto* wrapper = session_detail::land_live_unit(roster, squad);
            const auto* unit = session_detail::land_live_unit(roster, member.object);
            if (!wrapper || !unit || company_type(wrapper->state) != root->second.landing->company)
                throw Invalid("land pending squad disagrees with its company");
            root->second.unit = &wrapper->state;
            body->second.unit = &unit->state;
            body->second.member = &member;
        };
        const auto landed_object = [&](EntityId object) { return std::binary_search(landed.begin(), landed.end(), object); };
        // LC-43: a body can serve several heroes. Match the pair within its purchased company.
        const auto company_member = [&](TypeId company, TypeId body, const units::LandCompanyMember& source)
            -> const LandCompanyBinding* {
            for (const auto& binding : land->content.companies) {
                if (binding.type != company) continue;
                for (std::size_t i = 0; i < binding.members.size(); ++i)
                    if (binding.members[i].type == body && binding.company.members[i] == source) return &binding;
            }
            return nullptr;
        };
        // LR5-13: the passenger is attached at creation, before any garrison occupants.
        // Its reserved id never enters the spatial roster or the landing completion list.
        const auto check_rider = [&](const UnitState& body, const units::LandCompanyMember& source) {
            if (source.unique_ground_unit.empty()) return false;
            CarriedObject expected;
            expected.entity_id = body.entity_id + 1;
            expected.type_id = core::object_type_crc(source.type);
            expected.named_hero = source.named_hero;
            expected.generic_hero = source.generic_hero;
            expected.parent = body.entity_id;
            if (!expected.entity_id || expected.entity_id >= next_id || alive(expected.entity_id)
                || landed_object(expected.entity_id) || land->bindings.contains(expected.entity_id)
                || body.contained.empty() || body.contained.front() != expected)
                throw Invalid("land unique-ground passenger disagrees with its vehicle");
            return true;
        };
        // RCC-031: each block belongs to the first order that reserved it.
        // Later refused attempts can name the same block for another kind.
        std::map<std::uint64_t, const PlayerCommand*> orders;
        std::map<std::uint64_t, EntityId> references;
        const auto creation = [&](std::uint64_t base, const UnitState& unit) -> const ScriptCreateObjectPayload& {
            if (orders.empty()) {
                for (const auto& command : executed)
                    if (const auto* create = std::get_if<ScriptCreateObjectPayload>(&command.payload))
                        orders.emplace(create->identity, &command);
            }
            const auto found = orders.find(base);
            if (found == orders.end()) throw Invalid("land console creation has no reserved order");
            const auto& command = *found->second;
            const auto& create = std::get<ScriptCreateObjectPayload>(command.payload);
            const auto account = economy.player_at(command.key.player_id, command.key.tick);
            if (!command.debug || !local_land_console_permitted(setup, command.key.player_id)
                || !account || account->ai || command.key.sequence >= console_spawn_sequence_limit
                || base != console_spawn_reference(command.key.sequence)
                || create.type != unit.type_id || create.owner != unit.owner)
                throw Invalid("land console object disagrees with its creation order");
            return create;
        };
        std::uint64_t live_riders = 0;
        EntityId last_member{};
        // Only the first live member binds the squad cap, as in LandMovement::set_speed_bonus.
        std::vector<bool> bound_cap(moving.squads.size());
        std::vector<std::uint32_t> lone(moving.squads.size()); // LR11-41: living members per squad
        for (const auto& saved : moving.members) if (saved.squad < lone.size()) ++lone[saved.squad];
        std::set<EntityId> engaged;
        for (const auto& pair : duels) {
            if (pair.rule >= land->content.duels.size() || pair.outcome > 3 || pair.elapsed > completed_tick)
                throw Invalid("invalid duel rule or clock");
            const auto& rule = land->content.duels[pair.rule];
            if (pair.advanced > pair.travel || pair.advanced > completed_tick || pair.settled > duel_settle_ticks
                || (pair.correcting && pair.travel != duel_correction_steps)
                || (pair.settled && pair.advanced != pair.travel)
                || (pair.outcome < 3 && (!pair.travel || pair.settled != duel_settle_ticks)))
                throw Invalid("invalid duel approach");
            if (pair.outcome == 3 ? pair.variant || pair.elapsed || pair.hit
                                  : pair.variant >= rule.exchanges[pair.outcome].size())
                throw Invalid("invalid duel exchange");
            if (pair.outcome < 3) {
                const auto& clip = rule.exchanges[pair.outcome][pair.variant];
                math::Fixed played, duration, scaled, threshold;
                const auto whole_frames = [](std::uint32_t frames) {
                    return math::Fixed::from_raw(static_cast<std::int64_t>(frames) * math::Fixed::scale);
                };
                if (!math::try_multiply(whole_frames(pair.elapsed), clip.fps, played)
                    || !math::try_multiply(whole_frames(clip.frames), whole_frames(logical_frames_per_second), duration)
                    || played >= duration || !math::try_multiply(played, whole_frames(5), scaled)
                    || !math::try_multiply(duration, whole_frames(4), threshold)
                    || pair.hit != (pair.outcome < 2 && scaled >= threshold))
                    throw Invalid("duel damage latch disagrees with clip");
            }
            for (std::size_t i = 0; i < 2; ++i) {
                const auto* body = session_detail::land_live_unit(live, pair.bodies[i]);
                const auto member = std::find_if(moving.members.begin(), moving.members.end(),
                    [&](const auto& row) { return row.object == pair.bodies[i]; });
                if (!body || !body->durability || body->state.type_id != rule.types[i] || pair.health[i] <= math::Fixed{}
                    || member == moving.members.end() || member->squad >= moving.squads.size()
                    || lone[member->squad] != 1 || moving.squads[member->squad].object != pair.roots[i] || !engaged.insert(pair.roots[i]).second)
                    throw Invalid("invalid duel participant");
            }
        }
        for (auto& saved : moving.members) {
            // LC-14: recover the derived limits from the same live rows as the economy commit. Keep the content
            // checks below against the unchanged base, and let movement reject any over-limit saved velocity.
            if (saved.squad >= moving.squads.size()) throw Invalid("land member has no squad");
            auto& squad = moving.squads[saved.squad];
            const auto* member = session_detail::land_live_unit(live, saved.object);
            const auto* team = session_detail::land_live_unit(live, squad.object);
            if (!member || !team || !saved.bind_speed_bonus(land_speed_bonus(*member, member, ongoing_effects, &shield_crossings),
                    bound_cap[saved.squad] ? nullptr : &squad, land_speed_bonus(*team, lone[saved.squad] == 1 ? member : nullptr,
                        ongoing_effects, &shield_crossings),
                    land->rush_speed(saved.object, member->state.type_id, ongoing_effects)))
                throw Invalid("land research speed disagrees with live roster");
            bound_cap[saved.squad] = true;
            const bool mounted = check_rider(member->state, saved.source);
            if (mounted) ++live_riders;
            if (landed_object(saved.object)) {
                const auto source_type = company_type(member->state);
                const auto* binding = company_member(company_type(team->state), source_type, saved.source);
                if (saved.object <= last_member || !landed_object(squad.object) || !binding)
                    throw Invalid("land landed member disagrees with content");
                const auto body_ref = member->script_view ? member->script_view->identity : 0;
                const auto team_ref = team->script_view ? team->script_view->identity : 0;
                if (is_land_console_spawn(body_ref) || is_land_console_spawn(team_ref)) {
                    const auto index = body_ref % script_reference_member_limit;
                    const auto base = body_ref - index;
                    const auto count = binding->members.size();
                    if (!is_land_console_spawn(body_ref) || !land_console_company(land->content, *binding, economy)
                        || index >= count || binding->company.members[index] != saved.source
                        || binding->members[index].type != source_type
                        || member->state.owner != team->state.owner || pending_objects.contains(saved.object)
                        || member->state.purchase_token || member->state.purchase_type
                        || team->state.purchase_token || team->state.purchase_type || shares.contains(squad.object)
                        || (mounted && shares.contains(saved.object + 1)) || !references.emplace(body_ref, saved.object).second)
                        throw Invalid("land console creation disagrees with its member reference");
                    const auto capacity = binding->company.max_squad_size.value_or(static_cast<std::uint32_t>(count));
                    const auto group = binding->company.members.front().create_team ? index / capacity : index;
                    const auto [wrapper, inserted] = references.emplace(team_ref, squad.object);
                    if (team_ref != base + count + group || (!inserted && wrapper->second != squad.object))
                        throw Invalid("land console creation disagrees with its wrapper reference");
                    if (inserted) creation(base, team->state);
                }
                bind_pending(saved, squad.object, live);
                last_member = saved.object;
                continue;
            }
            const auto source = std::lower_bound(original.members.begin(), original.members.end(), saved.object,
                [](const auto& row, EntityId id) { return row.object < id; });
            if (saved.object <= last_member || source == original.members.end() || source->object != saved.object
                || saved.source != source->source || squad.object != original.squads[source->squad].object
                || saved.profile != source->profile || saved.mask != source->mask || saved.hard_x != source->hard_x
                || saved.hard_y != source->hard_y || saved.gap != source->gap)
                throw Invalid("land member binding disagrees with content");
            last_member = saved.object;
        }
        for (const auto& saved : moving.squads) {
            const auto source = std::find_if(original.squads.begin(), original.squads.end(),
                [&](const auto& row) { return row.object == saved.object; });
            const auto request = requests.find(saved.object);
            const auto bound = land->requests.find(saved.object);
            const auto target = combat_state.targets.find(saved.object);
            const auto index = static_cast<std::size_t>(&saved - moving.squads.data());
            if (landed_object(saved.object)) {
                // A landed squad has no setup counterpart; its request is the saved one.
                if (!alive(saved.object) || request == requests.end() || target == combat_state.targets.end()
                    || request->second.entity != saved.object
                    || std::none_of(moving.members.begin(), moving.members.end(),
                        [index](const auto& row) { return row.squad == index; }))
                    throw Invalid("land landed squad disagrees with content");
                continue;
            }
            if (source == original.squads.end() || saved.maximum_speed != source->maximum_speed
                || saved.has_formation != source->has_formation || saved.generic_team != source->generic_team
                || saved.collision_class != source->collision_class || saved.jiggle != source->jiggle
                || request == requests.end() || bound == land->requests.end() || target == combat_state.targets.end()
                || (target->second.first && !land->bindings.contains(target->second.first)
                    && (next_id == invalid_entity_id || target->second.first >= next_id))
                || std::none_of(moving.members.begin(), moving.members.end(),
                    [index](const auto& row) { return row.squad == index; })
                || request->second.entity != saved.object || request->second.mask != bound->second.mask
                || request->second.radius != bound->second.radius || request->second.width != bound->second.width)
                throw Invalid("land squad/path/combat binding disagrees with content");
        }
        // LMF-07: a pending formation names a living lead whose centre request it is, and members that are squads.
        for (const auto& [lead, order] : formations) {
            const auto is_squad = [&](EntityId object) {
                return std::any_of(moving.squads.begin(), moving.squads.end(), [object](const auto& row) { return row.object == object; });
            };
            std::vector<EntityId> slot_ids;
            for (const auto& slot : order.slots) slot_ids.push_back(slot.id);
            std::sort(slot_ids.begin(), slot_ids.end());
            if (order.lead != lead || order.request.entity != lead || order.slots.empty() || !is_squad(lead)
                || std::any_of(order.slots.begin(), order.slots.end(), [&](const auto& slot) { return !is_squad(slot.id); })
                || std::adjacent_find(slot_ids.begin(), slot_ids.end()) != slot_ids.end())
                throw Invalid("land formation order disagrees with its squads");
        }
        // A walking formation can outlive its original lead, but every retained slot must still name its own live squad.
        std::vector<EntityId> walking_ids;
        for (const auto& [lead, formation] : walking_formations) {
            if (!lead || formation.centre.status != LandPathStatus::found || formation.centre.nodes.size() < 2
                || formation.slots.empty()) throw Invalid("invalid walking formation route");
            EntityId previous{};
            for (const auto& entry : formation.slots) {
                const auto& slot = entry.slot;
                const auto squad = std::find_if(moving.squads.begin(), moving.squads.end(),
                    [&](const auto& row) { return row.object == slot.id; });
                if (slot.id <= previous || squad == moving.squads.end() || squad->formation != lead
                    || squad->formation_slot != slot.offset || entry.centre_segments.size() != squad->path.nodes.size()
                    || entry.current_segment >= formation.centre.nodes.size() - 1
                    || !std::is_sorted(entry.centre_segments.begin(), entry.centre_segments.end())
                    || std::any_of(entry.centre_segments.begin(), entry.centre_segments.end(),
                        [&](const auto segment) { return segment >= formation.centre.nodes.size() - 1; }))
                    throw Invalid("walking formation disagrees with its squad");
                previous = slot.id;
                walking_ids.push_back(slot.id);
            }
        }
        std::sort(walking_ids.begin(), walking_ids.end());
        if (std::adjacent_find(walking_ids.begin(), walking_ids.end()) != walking_ids.end())
            throw Invalid("squad belongs to multiple walking formations");
        // Version 16 (G-04..G-09): an entry names a living host that accepts it and an entrant that is either a living squad
        // walking in (moving, fading) or a detached roster whose live rows are kept in the entry (inside, waiting_exit). The
        // members of a resident entry are nested on the host, and the host's committed slots are not exceeded. Version 62
        // (LC-38): only a walking entry carries the tick of a failed walk, no later than the saved tick.
        {
            std::map<EntityId, std::uint64_t> used;
            std::uint64_t hidden_members = 0, carried_roots = 0;
            for (const auto& saved_entry : garrison_entries) {
                const auto entrant = saved_entry.first;
                const auto& entry = saved_entry.second;
                const auto* host_data = session_detail::land_garrison_data(*land, entry.host_type);
                const auto host = std::lower_bound(live.begin(), live.end(), entry.host,
                    [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                const bool host_alive = host != live.end() && host->state.entity_id == entry.host;
                const bool resident = entry.phase == session_detail::LandGarrisonPhase::inside
                    || entry.phase == session_detail::LandGarrisonPhase::waiting_exit;
                if (entrant == invalid_entity_id || entry.entrant != entrant || entrant == entry.host
                    || static_cast<std::uint8_t>(entry.phase) > static_cast<std::uint8_t>(session_detail::LandGarrisonPhase::waiting_exit)
                    || host_data == nullptr || !host_data->host || !host_alive || host->state.type_id != entry.host_type
                    || entry.hovering_host != host_data->hovering || entry.fade_frames > session_detail::land_garrison_fade_frames)
                    throw Invalid("land garrison record disagrees with its host");
                TypeId entrant_type{};
                PlayerId entrant_owner{};
                if (!resident) {
                    const auto unit = std::lower_bound(live.begin(), live.end(), entrant,
                        [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                    const bool squad = std::any_of(moving.squads.begin(), moving.squads.end(),
                        [entrant](const auto& row) { return row.object == entrant; });
                    if (unit == live.end() || unit->state.entity_id != entrant || !squad || !entry.hidden.empty() || entry.detached
                        || !requests.contains(entrant) || (entry.phase == session_detail::LandGarrisonPhase::moving && entry.fade_frames != 0)
                        || (entry.unplanned && (entry.phase != session_detail::LandGarrisonPhase::moving || *entry.unplanned > completed_tick)))
                        throw Invalid("land garrison walker disagrees with its squad");
                    entrant_type = unit->state.type_id; entrant_owner = unit->state.owner;
                } else {
                    if (!entry.detached || entry.detached->squad.object != entrant || entry.detached->members.empty()
                        || entry.hidden.size() != entry.detached->members.size() + 1U || entry.fade_frames != 0 || entry.unplanned
                        || entry.request.entity != entrant || requests.contains(entrant) || combat_state.targets.contains(entrant))
                        throw Invalid("land garrison occupant disagrees with its roster");
                    std::vector<EntityId> expected{entrant};
                    for (const auto& member : entry.detached->members) expected.push_back(member.object);
                    std::sort(expected.begin(), expected.end());
                    for (std::size_t i = 0; i < entry.hidden.size(); ++i) {
                        const auto& view = entry.hidden[i].script_view;
                        if (view && (view->reveal_disable_count < 0 || is_land_console_spawn(view->identity)))
                            throw Invalid("invalid script state for a land garrison occupant");
                        const auto& unit = entry.hidden[i].state;
                        const auto bound = land->bindings.find(unit.entity_id);
                        if (unit.entity_id != expected[i] || (i > 0 && unit.entity_id <= entry.hidden[i - 1].state.entity_id)
                            || alive(unit.entity_id) || unit.owner != entry.hidden.front().state.owner
                            || (bound != land->bindings.end() ? !converted.contains(unit.entity_id)
                                && (bound->second.first != unit.type_id || bound->second.second != unit.owner)
                                                              : !landed_object(unit.entity_id)))
                            throw Invalid("land garrison occupant identity disagrees with content");
                        if (unit.entity_id == entrant) { entrant_type = unit.type_id; entrant_owner = unit.owner; }
                    }
                    const auto* wrapper = session_detail::land_live_unit(entry.hidden, entrant);
                    for (const auto& member : entry.detached->members) {
                        const auto* body = session_detail::land_live_unit(entry.hidden, member.object);
                        if (!wrapper || !body || !company_member(company_type(wrapper->state), company_type(body->state), member.source))
                            throw Invalid("land garrison member disagrees with its company");
                        if (body->state.contained.size() != (check_rider(body->state, member.source) ? 1U : 0U))
                            throw Invalid("land garrison member has unexpected passengers");
                        bind_pending(member, entrant, entry.hidden);
                        const auto carried = std::any_of(host->state.contained.begin(), host->state.contained.end(),
                            [&](const CarriedObject& rider) {
                                return rider.entity_id == member.object && rider.parent == entry.host
                                    && rider.type_id == body->state.type_id && rider.members == body->state.contained;
                            });
                        if (!carried) throw Invalid("land garrison occupant is not carried by its host");
                    }
                    used[entry.host] += entry.value;
                    hidden_members += entry.detached->members.size();
                }
                const auto* entrant_data = session_detail::land_garrison_data(*land, entrant_type);
                if (entrant_data == nullptr || !entrant_data->entrant || entrant_data->value != entry.value
                    || !allied(entrant_owner, host->state.owner) || !units::land_garrison_compatible(*host_data, *entrant_data))
                    throw Invalid("land garrison entrant disagrees with the host rules");
            }
            for (const auto& [host_id, total] : used) {
                const auto host = std::lower_bound(live.begin(), live.end(), host_id,
                    [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                const auto* host_data = session_detail::land_garrison_data(*land, host->state.type_id);
                if (host_data == nullptr || total > host_data->slots) throw Invalid("land garrison host is over capacity");
            }
            for (const auto& unit : live) carried_roots += unit.state.contained.size();
            if (carried_roots != hidden_members + live_riders) throw Invalid("land carried objects disagree with the records");
        }
        if (!pending_objects.empty()) {
            for (const auto& garrison : free_garrisons)
                for (const auto object : garrison.registered)
                    if (pending_objects.contains(object)) throw Invalid("land pending object is already registered");
            for (const auto& landing : landings) {
                // Creation allocates member ids in company order. Placement failures and deaths can leave gaps.
                std::size_t index = 0;
                for (const auto object : landing.deployed) {
                    const auto& claim = pending_objects.at(object);
                    if (!claim.unit) {
                        // G-09: losing a host can destroy hidden occupants after combat prunes the pending ids.
                        const auto* data = session_detail::land_garrison_data(*land, landing.company);
                        if (!data || !data->entrant || alive(object) || !object || object >= next_id)
                            throw Invalid("land pending object has no squad");
                        continue;
                    }
                    if (claim.unit->owner != landing.owner || claim.unit->control != UnitControl::none
                        || claim.unit->controller_seat.value != 0)
                        throw Invalid("land pending object disagrees with landing authority");
                    if (!claim.member) continue;
                    const auto& binding = *claim.binding;
                    while (index < claim.member_limit && (binding.members[index].type != company_type(*claim.unit)
                        || binding.company.members[index] != claim.member->source)) ++index;
                    if (index == claim.member_limit) throw Invalid("land pending member disagrees with deployed company");
                    ++index;
                }
            }
        }
        // Acceptance consumes a token scoped to its owner. Departure retains it and a refund issues a fresh one.
        std::set<std::pair<PlayerId, std::uint64_t>> landing_tokens;
        for (const auto& landing : landings) {
            if (!landing.pool_token) continue;
            const auto* account = ledger_of(ledgers, landing.owner);
            if (!account || landing.pool_token >= account->next_pool_token
                || !landing_tokens.emplace(landing.owner, landing.pool_token).second)
                throw Invalid("land landing has an unissued or duplicate pool token");
        }
        if (!landing_tokens.empty()) {
            for (const auto& account : ledgers)
                for (const auto token : account.pool_tokens)
                    if (landing_tokens.contains({account.player, token}))
                        throw Invalid("land landing token is still in the owner's pool");
        }
        std::set<EntityId> dropping;
        for (const auto& effect : ongoing_effects) {
            if (!std::visit([&](const auto& payload) { return payload.valid(moving.tick); }, effect))
                throw Invalid("invalid ongoing land ability effect");
            const auto* drop = std::get_if<LandTroopDrop>(&effect);
            if (!drop) continue;
            const auto* carrier = session_detail::land_live_unit(live, drop->carrier);
            const auto* profile = carrier ? abilities.find(carrier->state.type_id) : nullptr;
            const auto index = profile ? ability_slot(*profile, AbilityKind::deploy_troopers) : std::nullopt;
            if (!index || !dropping.insert(drop->carrier).second) throw Invalid("invalid troop drop carrier");
            const auto& data = profile->abilities[*index].land_payload;
            if (!data || data->object != drop->company || !data->ropes)
                throw Invalid("troop drop disagrees with carrier ability");
            const auto* team = session_detail::land_live_unit(live, drop->squad);
            if (team && (team->state.type_id != drop->company || std::none_of(ongoing_effects.begin(), ongoing_effects.end(),
                [&](const auto& item) {
                    const auto* link = std::get_if<session_detail::LandDeployment>(&item);
                    return link && link->carrier == drop->carrier && link->squad == drop->squad;
                }))) throw Invalid("troop drop squad is not bound to the carrier");
        }
        // Version 18 (WLAB-08): a stamp is no later than the tick the section was saved at (the map is ascending by
        // construction). A unit killed after the scan keeps its stamp until the next scan drops it, so the roster is not
        // compared. A content without carriers keeps no stamp.
        for (const auto& [stamped, tick] : force_disable_stamps)
            if (stamped == invalid_entity_id || tick > moving.tick || land->content.force_disablers.empty())
                throw Invalid("land Force disabling stamp disagrees with the saved tick or the content");
        // Version 45 (LBS-02/03): ascending objects with a set or unset state no later than the saved tick. A shield killed
        // after the service keeps its row until the next one, so only a live object's type is compared.
        {
            EntityId previous{};
            for (const auto& row : base_shields) {
                const auto* unit = session_detail::land_live_unit(live, row.object);
                if (row.object == invalid_entity_id || (previous != invalid_entity_id && row.object <= previous)
                    || row.state > session_detail::land_shield_down || row.first_tick > moving.tick
                    || row.down_tick > moving.tick || (unit && !land->content.base_shield(unit->state.type_id)))
                    throw Invalid("land base shield disagrees with the saved tick or the content");
                previous = row.object;
            }
        }
        // Version 46 (LBS-07): ascending units, each of an AFFECTED_BY_SHIELD type while it lives, crossing a shield of the list.
        {
            EntityId previous{};
            for (const auto& row : shield_crossings) {
                const auto* unit = session_detail::land_live_unit(live, row.unit);
                if (row.unit == invalid_entity_id || (previous != invalid_entity_id && row.unit <= previous)
                    || (unit && !land->content.affected_by_shield(unit->state.type_id))
                    || !std::any_of(base_shields.begin(), base_shields.end(), [&](const auto& shield) { return shield.object == row.shield; }))
                    throw Invalid("land shield crossing disagrees with the content or the shield states");
                previous = row.unit;
            }
        }
        // Version 19/20 (WLAB-16/17/19): a record is never the default one, names a unit, and keeps a flag only in its range. A
        // dead unit keeps its record, so the roster is not compared. A pending jump keeps its point; no jump keeps a zero one. A
        // projectile index of 1 needs the unit's own type to have more than one projectile type (a row of the content): the type is
        // the unit's binding (dead units keep theirs), else its live row. A unit with neither (a created object that died before
        // the save) cannot be checked, so only the content-wide rule applies to it.
        const auto has_swap_row = [&](const TypeId type) {
            const auto& rows = land->content.weapon_swaps;
            const auto row = std::lower_bound(rows.begin(), rows.end(), type, [](const auto& entry, const TypeId key) { return entry.type < key; });
            return row != rows.end() && row->type == type;
        };
        for (const auto& [unit_id, record] : ability_motion) {
            if (unit_id == invalid_entity_id || record.idle() || record.locomotor > 1 || record.deploy > 1 || record.projectile > 1
                || (record.projectile != 0 && land->content.weapon_swaps.empty())
                || record.jump_phase > 3 || (record.jump_phase != 1 && !(record.jump_point == math::Vec3{}))
                || (record.jump_phase == 2 ? record.jump_frames > 1 : record.jump_phase != 1 && record.jump_frames != 0)
                || (record.jump_phase < 2 && (!(record.jump_speed == math::Fixed{}) || !(record.jump_position == math::Vec3{}))))
                throw Invalid("land ability motion record disagrees with its rules");
            if (record.projectile == 0) continue;
            std::optional<TypeId> type;
            if (const auto bound = land->bindings.find(unit_id); bound != land->bindings.end()) type = bound->second.first;
            else if (const auto unit = std::lower_bound(live.begin(), live.end(), unit_id,
                         [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                     unit != live.end() && unit->state.entity_id == unit_id) type = unit->state.type_id;
            if (type && !has_swap_row(*type)) throw Invalid("land projectile index disagrees with the unit type");
        }
        // LC-64..68: one record per bombardment row, in row order; an active one is inside its own salvo plan.
        const auto& bombard = land->content.bombardment;
        if (bombardments.size() != bombard.players.size()) throw Invalid("land bombardment records disagree with the rules");
        for (std::size_t index = 0; index < bombardments.size(); ++index) {
            const auto& record = bombardments[index];
            const auto& row = bombard.players[index];
            if (record.player != row.player || (record.active && record.available)
                || record.distribution_index > bombard.distribution.size()
                || (record.active && (record.salvo >= std::max<std::uint32_t>(row.salvos, 1)
                    || record.shot >= std::max<std::uint32_t>(row.shots_per_salvo, 1))))
                throw Invalid("land bombardment record disagrees with its rules");
        }
        // LC-58..61: one record per bombing run row, in row order; only a run under way has bombers.
        const auto& bombing = land->content.bombing;
        if (bombing_runs.size() != bombing.players.size()) throw Invalid("land bombing run records disagree with the rules");
        for (std::size_t index = 0; index < bombing_runs.size(); ++index) {
            const auto& run = bombing_runs[index];
            if (run.player != bombing.players[index].player || (run.active && run.available)
                || (!run.active && !run.bombers.empty()) || run.bombers.size() > session_detail::land_bombers_per_run
                || (run.active && !run.last_run_frame)
                || std::any_of(run.bombers.begin(), run.bombers.end(), [](const auto& bomber) {
                       return bomber.state > session_detail::LandBomberState::leaving; }))
                throw Invalid("land bombing run record disagrees with its rules");
        }
        auto field = LandOccupancy::from_checkpoint(land->occupancy.terrain_handle(), clear_bit, occupancy);
        // Terrain is immutable; searches below reference the new stable field, never the old host.
        if (!field) throw Invalid(field.error().message);
        auto restored = std::make_unique<session_detail::LandSession>(land->content, std::move(field).value());
        restored->domination = domination;
        restored->light = light;
        LandMovement::bind_fleeing(moving, land->content.fleeing_speed);
        auto movement = LandMovement::from_checkpoint(std::move(moving));
        if (!movement) throw Invalid("invalid retained land movement or contacts");
        restored->movement = std::move(*movement); restored->movement.set_fleeing_speed(land->content.fleeing_speed); restored->requests = std::move(requests);
        restored->combat_state = std::move(combat_state);
        restored->formations = std::move(formations);
        restored->walking_formations = std::move(walking_formations);
        restored->target_query_margin = land->target_query_margin;
        // A setup wrapper may have died. Reconstruct the markers from the saved links below.
        for (const auto& [id_key, binding] : land->bindings)
            restored->bindings.emplace_hint(restored->bindings.end(), id_key, std::pair{binding.first, binding.second});
        // LC-61: each bomber of a run under way is a live object of the run's player and the row's bomber type, bound nowhere else.
        std::size_t live_bombers = 0;
        for (std::size_t index = 0; index < bombing_runs.size(); ++index)
            for (const auto& bomber : bombing_runs[index].bombers) {
                const auto* unit = session_detail::land_live_unit(live, bomber.object);
                if (!unit || unit->state.type_id != bombing.players[index].bomber.type
                    || unit->state.owner != bombing_runs[index].player || land->static_roots.contains(bomber.object)
                    || !restored->bindings.emplace(bomber.object, std::pair{unit->state.type_id, unit->state.owner}).second)
                    throw Invalid("land bomber disagrees with its run");
                ++live_bombers;
            }
        for (const auto& [object, pose] : land->static_roots)
            if (alive(object)) restored->static_roots.emplace(object, pose);
        for (const auto child : dynamic_children) {
            const auto unit = std::lower_bound(live.begin(), live.end(), child,
                [](const auto& row, EntityId key) { return row.state.entity_id < key; });
            if (unit->script_view && is_land_console_spawn(unit->script_view->identity)) {
                const auto reference = unit->script_view->identity;
                const auto& state = unit->state;
                const auto parent = std::find_if(pads.begin(), pads.end(),
                    [child](const auto& row) { return row.second.constructed == child; });
                if (!setup.debug_permitted || state.purchase_token || state.purchase_type
                    || shares.contains(child) || construction.contains(child))
                    throw Invalid("land console structure has a paid identity");
                if (parent == pads.end()) {
                    // A free-standing structure: the type must be admitted and stand where its order put it.
                    const auto& order = creation(reference, state);
                    if (!land_console_freestanding(land->content, economy, durability, abilities, state.type_id)
                        || order.position.x != state.position.x || order.position.y != state.position.y
                        || !references.emplace(reference, child).second)
                        throw Invalid("land console structure disagrees with creation order");
                    restored->bindings.emplace(child, std::pair{state.type_id, state.owner});
                    restored->static_roots.emplace(child, state);
                    continue;
                }
                if (!restored->static_roots.contains(parent->first) || parent->second.under_construction
                    || std::count_if(pads.begin(), pads.end(), [child](const auto& row) { return row.second.constructed == child; }) != 1)
                    throw Invalid("land console structure has no unique fixed pad");
                const auto* root = session_detail::land_live_unit(live, parent->first);
                const auto* owner = player_of(state.owner);
                const auto* body = root && owner ? land_console_structure(land->content, economy, durability, abilities,
                    root->state.type_id, owner->faction_id, state.type_id) : nullptr;
                // A scripted transfer can change the pad owner independently.
                // The original order below fixes the owner of the finished child.
                if (!body || root->state.rotation != state.rotation
                    || session_detail::land_site_position(root->state, *economy.pads.point(root->state.type_id)) != state.position)
                    throw Invalid("land console structure disagrees with its pad");
                const auto& create = creation(reference, state);
                if (!references.emplace(reference, child).second
                    || !session_detail::land_site_intersects(root->state, *body, {create.position.x, create.position.y}).value_or(false))
                    throw Invalid("land console structure disagrees with creation order");
            }
            restored->bindings.emplace(child, std::pair{unit->state.type_id, unit->state.owner});
            restored->static_roots.emplace(child, unit->state);
        }
        restored->dynamic_children = std::move(dynamic_children);
        // LE-OCCUPY: the pad bodies are derived, never archived; a retained row naming a pad was accepted above as a participant
        // that was not yet a body, and becomes a normal row here.
        if (!session_detail::land_refresh_pads(*restored, pads, live)) throw Invalid("land pad pose is outside the supported range");
        for (const auto object : landed) {
            const auto unit = std::lower_bound(live.begin(), live.end(), object,
                [](const auto& row, EntityId key) { return row.state.entity_id < key; });
            if (unit != live.end() && unit->state.entity_id == object)
                restored->bindings.emplace(object, std::pair{unit->state.type_id, unit->state.owner});
        }
        for (const auto& pair : garrison_entries)
            for (const auto& hidden : pair.second.hidden) {
                restored->bindings.emplace(hidden.state.entity_id, std::pair{hidden.state.type_id, hidden.state.owner});
                ++restored->residents.counts[{hidden.state.owner, purchase_identity(hidden.state)}];
            }
        for (const auto& [object, conversion] : converted) {
            const auto binding = restored->bindings.find(object);
            if (binding == restored->bindings.end()) throw Invalid("unbound land conversion");
            binding->second.first = conversion.current->type_id;
            binding->second.second = conversion.current->owner;
            if (auto root = restored->static_roots.find(object); root != restored->static_roots.end())
                root->second.owner = conversion.current->owner;
        }
        for (const auto& [vehicle, original_type] : stolen) {
            const auto members = restored->movement.members();
            const auto body = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == vehicle; });
            if (body == members.end() || std::count_if(members.begin(), members.end(),
                    [&](const auto& row) { return row.squad == body->squad; }) != 1)
                throw Invalid("captured vehicle requires an independent command");
            const auto root = restored->movement.squads()[body->squad].object;
            const auto* host = session_detail::land_live_unit(live, vehicle);
            const auto* wrapper = session_detail::land_live_unit(live, root);
            auto binding = restored->bindings.find(vehicle);
            auto team = restored->bindings.find(root);
            if (!host || !wrapper || host->state.owner != wrapper->state.owner || binding == restored->bindings.end()
                || team == restored->bindings.end() || (binding->second.first != original_type && binding->second.first != host->state.type_id))
                throw Invalid("captured vehicle binding disagrees with command");
            binding->second.first = host->state.type_id;
            binding->second.second = team->second.second = host->state.owner;
        }
        restored->garrison_entries = std::move(garrison_entries);
        restored->duels = std::move(duels);
        restored->ongoing_effects = std::move(ongoing_effects);
        restored->force_disable_stamps = std::move(force_disable_stamps);
        restored->base_shields = std::move(base_shields);
        restored->shield_crossings = std::move(shield_crossings);
        restored->ability_motion = std::move(ability_motion);
        restored->bombardments = std::move(bombardments);
        restored->bombing_runs = std::move(bombing_runs);
        restored->landings = std::move(landings);
        restored->transfers = std::move(transfers);
        restored->landed = std::move(landed);
        restored->next_landing = next_landing;
        const auto count = in.count();
        EntityId previous{};
        for (std::uint64_t i = 0; i < count; ++i) {
            EntityId object{};
            LandSearch::Checkpoint search;
            in(object, search);
            const auto request = restored->requests.find(object);
            // A formation lead's search is the formation's centre request (LMF-07), not the squad's own request.
            const auto formation = restored->formations.find(object);
            if (object <= previous || request == restored->requests.end())
                throw Invalid("land search has no matching squad request");
            const auto& expected = formation != restored->formations.end() ? formation->second.request : request->second;
            search.request.occupation_width = expected.occupation_width;
            if (search.request != expected)
                throw Invalid("land search has no matching squad request");
            previous = object;
            auto result = LandPathService::restore(restored->occupancy, restored->arena, search);
            if (!result) throw Invalid(result.error().message);
            restored->searches.emplace(object, std::move(result).value());
        }
        if (!restored->content.environments.empty()) {
            auto& weather = restored->environment.weather;
            in(restored->environment.stream, weather.loaded, weather.pattern, weather.easing,
                weather.timer, weather.elapsed, weather.type, weather.intensity, weather.changes);
            const auto* scenario = restored->weather_scenario();
            if (!valid_land_weather(weather, scenario) || (scenario && completed_tick && !weather.loaded))
                throw Invalid("land weather disagrees with its scenario");
        }
        if (in.remaining()) throw Invalid("trailing land section bytes");
        for (const auto& [lead, order] : restored->formations)
            if (!restored->searches.contains(lead)) throw Invalid("land formation order has no centre path search");
        if (live.size() != restored->movement.members().size() + restored->movement.squads().size() + restored->static_roots.size()
                + live_bombers)
            throw Invalid("land section and child-state object counts disagree");
        // LC-71: reject a stale objective roster instead of authorizing a future test against old owners.
        const bool check_points = victory.condition == VictoryCondition::control_point_domination;
        std::size_t point_index{};
        for (const auto& unit : live) {
            const bool point = check_points
                && std::binary_search(victory.starbase_types.begin(), victory.starbase_types.end(), unit.state.type_id);
            if (point) {
                if (point_index == starbases.size() || starbases[point_index] != StarbaseEntry{unit.state.entity_id, unit.state.owner})
                    throw Invalid("land domination point disagrees with live owner");
                ++point_index;
            }
            if (unit.script_view && is_land_console_spawn(unit.script_view->identity)) {
                const auto claim = references.find(unit.script_view->identity);
                if (claim == references.end() || claim->second != unit.state.entity_id)
                    throw Invalid("land console reference has no matching company or fixed pad");
            }
            const auto binding = restored->bindings.find(unit.state.entity_id);
            // LC-55: the pad service moves a pad between players (WBP-28), so a pad row's owner is its own state, not
            // a setup identity; every other object, including each company member, keeps the exact comparison.
            const bool pad = economy.pads.point(unit.state.type_id) != nullptr;
            if (binding == restored->bindings.end() || binding->second.first != unit.state.type_id
                || (!pad && binding->second.second != unit.state.owner))
                throw Invalid("land child-state identity disagrees with company expansion");
            if (const auto source = restored->static_roots.find(unit.state.entity_id); source != restored->static_roots.end()) {
                if (source->second.position != unit.state.position || source->second.rotation != unit.state.rotation)
                    throw Invalid("land static pose disagrees with setup");
                // Match the capture commit's derived owner bindings instead of keeping the setup owner.
                if (point && pad) {
                    source->second.owner = unit.state.owner;
                    binding->second.second = unit.state.owner;
                }
            }
        }
        if (check_points && point_index != starbases.size()) throw Invalid("land domination roster has extra points");
        const auto check_position = [&](const auto& row) {
            const auto unit = std::lower_bound(live.begin(), live.end(), row.object,
                [](const auto& value, EntityId key) { return value.state.entity_id < key; });
            if (unit == live.end() || unit->state.entity_id != row.object) throw Invalid("land section and child-state poses disagree");
            // Version 21 (WLAB-16): a unit that is flying or coming down is where its record says; its movement body already
            // stands at the landing position.
            if (const auto flying = restored->ability_motion.find(row.object);
                flying != restored->ability_motion.end() && flying->second.jump_phase >= 2) {
                if (unit->state.position != flying->second.jump_position) throw Invalid("land section and child-state poses disagree");
                return;
            }
            if (unit->state.position.x != row.position.x || unit->state.position.y != row.position.y)
                throw Invalid("land section and child-state poses disagree");
        };
        // WLAB-17: the slot and order come from the live roster, the modal bit
        // and animation from this section. Neither alone can grant fire or placement.
        const auto check_deployment = [&](const LandMovingMember& member) {
            using math::Fixed;
            const auto& squad = restored->movement.squads()[member.squad];
            const auto* body = session_detail::land_live_unit(live, member.object);
            if (!body) throw Invalid("land deployment has no live member");
            const bool phase = member.state >= LandWalkState::deploying;
            const bool fire = restored->content.combat_deployment(body->state.type_id);
            const auto* clock = restored->content.deployment_clip(body->state.type_id, member.state != LandWalkState::undeploying);
            if (fire && restored->content.fire_deployments.at(body->state.type_id).automatic) {
                // LDA-03. No ability, order timestamp or stationary lock owns an automatic clip.
                const auto& policy = restored->content.fire_deployments.at(body->state.type_id);
                const auto end = clock ? static_cast<std::int64_t>(clock->stored_frames - 2) * Fixed::scale : 0;
                const auto frame = member.deployment_frame.raw();
                const bool ready = phase && clock && end - frame <= policy.clocks->rate.raw();
                if ((phase && !clock) || (!phase && frame != 0) || frame < 0 || frame > end
                    || ready != member.gates.deployment_almost_finished || ready != (member.state == LandWalkState::deployed)
                    || (phase && !ready && member.speed != Fixed{}))
                    throw Invalid("automatic deployment disagrees with clip");
                if (phase) {
                    auto expected = body->state;
                    if (!restored->pose_deployment(expected, member)
                        || expected.rotation != body->state.rotation || expected.position.z != body->state.position.z)
                        throw Invalid("automatic deployment pose disagrees with movement");
                }
                return;
            }
            if (squad.has_formation || squad.generic_team || (!clock && !fire)) {
                if (phase || member.deployment_frame != Fixed{} || member.gates.deployment_almost_finished)
                    throw Invalid("land deployment lacks an independent holder");
                return;
            }
            const auto record = restored->ability_motion.find(member.object);
            const auto* profile = abilities.find(body->state.type_id);
            const auto index = profile ? ability_slot(*profile, AbilityKind::deploy) : std::nullopt;
            const auto* slot = index && body->abilities && *index < body->abilities->slots.size()
                ? &body->abilities->slots[*index] : nullptr;
            const bool on = member.state == LandWalkState::deploying || member.state == LandWalkState::deployed;
            if (!fire && session_detail::builder_has_child(pads, member.object)
                && !restored->builder_attachment(body->state))
                throw Invalid("land builder with a child is not ready");
            // No turret alignment producer is bound for these stationary deployments.
            if (!member.gates.turret_aligned || on != (record != restored->ability_motion.end() && record->second.deploy)
                || on != (slot && slot->active) || phase != member.gates.animation_prevents_movement)
                throw Invalid("land deployment switch disagrees with movement");
            if (!phase) {
                if (member.deployment_frame != Fixed{} || member.gates.deployment_almost_finished)
                    throw Invalid("stowed land member has deployment progress");
                return;
            }
            const auto& order = body->state.order;
            const auto* wrapper = session_detail::land_live_unit(live, squad.object);
            // Combat holders can accept a new attack or stop after deployment starts.
            // Only artillery can keep an earlier attack that triggered deployment on arrival.
            const bool targeting = fire && on;
            // LC-31, WLAB-90: an accepted ground move can own the exit timestamp. The
            // original request stays dormant until that exact clip releases it.
            const bool packing = !on && order.kind == OrderKind::move;
            const bool chasing = !on && fire && order.kind == OrderKind::attack;
            if (packing) {
                const auto& request = restored->requests.at(squad.object);
                const auto& terrain = restored->occupancy.terrain();
                if (request.start != squad.position || request.end != math::Vec2{order.destination.x, order.destination.y}
                    || order.target || order.hardpoint != attack_hull || order.through_hazards || order.final_yaw
                    || !land_cell_of(request.end.x, terrain.spacing(), terrain.width())
                    || !land_cell_of(request.end.y, terrain.spacing(), terrain.height()))
                    throw Invalid("land pack-up has an invalid move request");
            }
            if (!clock || !slot || slot->expires_tick || !wrapper || wrapper->state.order != order
                || (order.kind != OrderKind::stop && !(targeting && order.kind == OrderKind::attack) && !packing && !chasing)
                || order.issued_tick >= completed_tick
                || (on && slot->started_tick >= completed_tick)
                || (on && !targeting && slot->started_tick != order.issued_tick)
                || (targeting && slot->started_tick > order.issued_tick
                    && !(order.kind == OrderKind::attack
                        && restored->order_artillery(squad, body->state.type_id, combat)))
                || (record != restored->ability_motion.end() && record->second.jump_phase)
                || !restored->movement.builder_locked(member.squad) || restored->searches.contains(squad.object)
                || squad.order != LandMoveOrder::dropped || squad.formation || squad.turning || squad.temporary_first
                || !squad.path.nodes.empty() || squad.speed != Fixed{} || member.speed != Fixed{} || member.stop_velocity != Fixed{})
                throw Invalid("land deployment has no stationary transition");
            const auto& clip = *clock;
            const auto start = targeting ? slot->started_tick : order.issued_tick;
            const auto ticks = std::min(completed_tick - 1 - start, clip.held_ticks);
            const bool complete = ticks >= clip.almost_finished_ticks;
            if (member.gates.deployment_almost_finished != complete
                || (member.state == LandWalkState::deployed) != complete
                || member.deployment_frame.raw() != static_cast<std::int64_t>(ticks) * Fixed::scale)
                throw Invalid("land deployment progress disagrees with clip");
            auto expected = body->state;
            if (!restored->pose_deployment(expected, member)
                || expected.rotation != body->state.rotation || expected.position.z != body->state.position.z)
                throw Invalid("land deployment pose disagrees with movement");
        };
        for (const auto& member : restored->movement.members()) {
            check_position(member);
            const auto* body = session_detail::land_live_unit(live, member.object);
            const auto pose = body ? restored->member_clearance.find(body->state.type_id) : restored->member_clearance.end();
            const auto height = pose != restored->member_clearance.end() && !pose->second.flying ? pose->second.height : math::Fixed{};
            if (member.hover < math::Fixed{} || member.hover > height || (member.settling && member.hover == math::Fixed{}))
                throw Invalid("land member hovers outside its height");
            check_deployment(member);
        }
        for (const auto& squad : restored->movement.squads()) check_position(squad);
        // WBP-13/18/27: validate both halves against the candidate roster.
        // No previously published pose or menu can authorize a restored link.
        if (!restored->content.builder_sellers.empty()) {
            std::set<EntityId> linked;
            const auto paid = [&](PlayerId owner, TypeId type) {
                for (const auto& account : ledgers) if (account.player == owner) {
                    const auto found = account.lifetime.find(type);
                    return found != account.lifetime.end() && found->second != 0;
                }
                return false;
            };
            const auto valid_timer = [&](const ConstructionState& timer, const LiveUnit& child,
                                         const LandSessionContent::BuilderOffer& offer) {
                const auto* health = durability.find(offer.product.type);
                return health && child.durability && child.state.owner == timer.builder && timer.start_frame < completed_tick
                    && paid(timer.builder, offer.product.type)
                    && timer == begin_construction(timer.parent, timer.builder, timer.start_frame,
                        offer.product.seconds, health->max_hull);
            };
            for (const auto& [parent_id, site] : pads) {
                const auto* parent = session_detail::land_live_unit(live, parent_id);
                if (!parent) throw Invalid("missing land construction parent");
                for (const auto child : {site.under_construction, site.constructed})
                    if (child && !linked.insert(child).second) throw Invalid("duplicate land construction link");
                const auto* seller = restored->seller(parent->state.type_id);
                if (!seller) {
                    if (!economy.pads.point(parent->state.type_id)) throw Invalid("unbound land construction parent");
                    continue;
                }
                auto socket = restored->build_site(parent->state);
                const auto unfinished = site.under_construction;
                const auto child_id = unfinished ? unfinished : site.constructed;
                const auto* child = session_detail::land_live_unit(live, child_id);
                if (!socket || !child || !child->durability || (unfinished && site.constructed)
                    || site.target != parent->state.owner || site.progress != math::Fixed{} || site.contents_locked
                    || site.cooldown_start || site.cooldown_until || child->state.rotation != parent->state.rotation
                    || !std::binary_search(restored->dynamic_children.begin(), restored->dynamic_children.end(), child_id)
                    || !allied(child->state.owner, parent->state.owner))
                    throw Invalid("invalid mobile construction link");
                const auto* buyer = player_of(child->state.owner);
                if (!buyer) throw Invalid("missing mobile construction player");
                const auto timer = construction.find(child_id);
                if (unfinished) {
                    const auto* offer = seller->find(buyer->faction_id, child->state.type_id);
                    if (!offer || timer == construction.end() || timer->second.parent != parent_id
                        || timer->second.finish_frame < completed_tick || !valid_timer(timer->second, *child, *offer))
                        throw Invalid("invalid mobile construction timer");
                } else {
                    if (timer != construction.end() || std::none_of(seller->offers.begin(), seller->offers.end(),
                        [&](const auto& offer) {
                            return offer.faction == buyer->faction_id && offer.product.constructed == child->state.type_id
                                && paid(child->state.owner, offer.product.type);
                        })) throw Invalid("invalid completed mobile product");
                    socket->z = math::add(socket->z, math::Fixed::from_raw(math::Fixed::scale / 10)).value();
                }
                if (*socket != child->state.position) throw Invalid("mobile child disagrees with socket");
            }
            for (const auto& [child_id, timer] : construction) {
                if (timer.parent) {
                    const auto site = pads.find(timer.parent);
                    if (site == pads.end() || site->second.under_construction != child_id)
                        throw Invalid("missing reciprocal land construction link");
                    continue;
                }
                const auto* child = session_detail::land_live_unit(live, child_id);
                const auto* buyer = player_of(timer.builder);
                if (!buyer || !child || linked.contains(child_id)
                    || !std::binary_search(restored->dynamic_children.begin(), restored->dynamic_children.end(), child_id)
                    || std::none_of(restored->content.builder_sellers.begin(), restored->content.builder_sellers.end(),
                        [&](const auto& entry) {
                            const auto* offer = entry.second.find(buyer->faction_id, child->state.type_id);
                            return offer && valid_timer(timer, *child, *offer);
                        })) throw Invalid("invalid detached mobile construction");
            }
        }
        land_rebuild_direct(*restored, *this, live);
        land = std::move(restored);
        // The child state published its snapshot over the opening land state. Publish again, now that the running casts, passengers,
        // landings and deployed bodies are back. The saved visibility stays: it is part of the save.
        const auto visibility = checkpoint_detail::Access::visibility(*this);
        publish_staged(live, {}, {});
        checkpoint_detail::Access::restore_visibility(*this, visibility);
        return core::Result<void>::success();
    } catch (const Invalid& error) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, error.what()));
    }
}

core::Result<void> TacticalSession::load_land_checkpoint_state(const std::span<const std::uint8_t> bytes) {
    if (impl_->object_turn_running) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
        "land checkpoint restore during object-turn service"));
    return impl_->restore_land(bytes);
}

} // namespace eawr::sim::tactical
