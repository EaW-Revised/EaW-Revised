#include "eawr/checkpoint/game.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "encoding_internal.hpp"
#include "game_session_internal.hpp"
#include "../campaign/checkpoint_owner_internal.hpp"
#include "../sim/galactic/encoding.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <limits>
#include <set>
#include <utility>
#include <stdexcept>
#include <type_traits>

namespace eawr::checkpoint {
namespace gc = sim::galactic;
namespace {
using Bytes = std::vector<std::uint8_t>;
template <class T> core::Result<T> fail(std::string message, std::string_view path = {},
    std::string_view code = diagnostic_codes::section_invalid) {
    return core::Result<T>::failure(detail::diagnostic(code, std::move(message), path));
}
void blob(detail::Writer& out, std::span<const std::uint8_t> value) { out.u64(value.size()); out.raw(value); }
std::span<const std::uint8_t> blob(detail::Reader& in) {
    const auto size = in.u64();
    return in.take(size > in.remaining() ? in.remaining() + 1 : static_cast<std::size_t>(size));
}
void text(detail::Writer& out, const std::string& value) {
    blob(out, std::span(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}
std::string text(detail::Reader& in) {
    const auto value = blob(in);
    return std::string(value.begin(), value.end());
}
namespace auth = script::authoritative;
void script_value(detail::Writer& out, const auth::Value& value, int depth = 0) {
    if (depth > auth::max_value_list_depth) throw std::length_error("script value nesting exceeds limit");
    out.u8(static_cast<std::uint8_t>(value.data.index()));
    std::visit([&](const auto& item) {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, bool>) out.u8(item ? 1 : 0);
        else if constexpr (std::is_same_v<T, script::numeric::LuaNumber>) out.u64(item.repr);
        else if constexpr (std::is_same_v<T, std::string>) text(out, item);
        else if constexpr (std::is_same_v<T, auth::Handle>) { out.u32(item.kind); out.u64(item.id); out.u32(item.aux); }
        else if constexpr (std::is_same_v<T, auth::ValueList>) {
            out.u64(item.size()); for (const auto& child : item) script_value(out, child, depth + 1);
        }
    }, value.data);
}
auth::Value script_value(detail::Reader& in, int depth = 0) {
    const auto reject = [&]() { (void)in.take(in.remaining() + 1); return auth::Value{}; };
    if (depth > auth::max_value_list_depth || in.failed()) return reject();
    switch (in.u8()) {
    case 0: return {};
    case 1: { const auto flag = in.u8(); if (flag > 1) return reject(); return auth::Value{flag != 0}; }
    case 2: return auth::Value::number(script::numeric::LuaNumber::from_repr(in.u64()));
    case 3: return auth::Value::text(text(in));
    case 4: { const auto kind = in.u32(); const auto id = in.u64(); return auth::Value{auth::Handle{kind, id, in.u32()}}; }
    case 5: {
        const auto count = in.u64(); if (count > in.remaining()) return reject();
        auth::ValueList list;
        for (std::uint64_t i = 0; i < count && !in.failed(); ++i) list.push_back(script_value(in, depth + 1));
        return auth::Value{std::move(list)};
    }
    default: return reject();
    }
}
core::Result<Bytes> encode_scripts(const std::optional<auth::GalacticScriptSave>& saved) {
    detail::Writer out; out.u32(saved ? 1 : 0);
    if (!saved) return core::Result<Bytes>::success(std::move(out.bytes()));
    const auto& row = *saved;
    out.u64(row.completed_tick); out.u64(row.galactic_frame);
    text(out, row.world_sha256); text(out, row.scripts_sha256); text(out, row.ai); text(out, row.story);
    out.u64(row.pending.size());
    try {
        for (const auto& command : row.pending) {
            out.u64(command.tick); out.u64(command.issuer); out.u64(command.sequence); text(out, command.verb);
            script_value(out, auth::Value{command.arguments});
            if (out.bytes().size() > max_bytes) return fail<Bytes>("section scripts exceeds limit", {}, diagnostic_codes::resource_limit);
        }
    } catch (const std::length_error& error) { return fail<Bytes>(error.what()); }
    out.u64(row.next_sequence.size());
    for (const auto& [seat, sequence] : row.next_sequence) { out.u32(seat.value); out.u64(sequence); }
    out.u64(row.exhausted_seats.size()); for (const auto seat : row.exhausted_seats) out.u32(seat.value);
    out.u32(row.objects ? 1 : 0);
    if (row.objects) text(out, *row.objects);
    if (out.bytes().size() > max_bytes) return fail<Bytes>("section scripts exceeds limit", {}, diagnostic_codes::resource_limit);
    return core::Result<Bytes>::success(std::move(out.bytes()));
}
core::Result<std::optional<auth::GalacticScriptSave>> decode_scripts(std::span<const std::uint8_t> bytes,
    std::string_view path, std::size_t& consumed) {
    using Save = std::optional<auth::GalacticScriptSave>;
    detail::Reader in(bytes); const auto presence = in.u32();
    if (presence > 1 || in.failed()) return fail<Save>("section scripts: invalid presence", path);
    Save saved;
    if (presence == 1) {
        saved.emplace(); auto& row = *saved;
        row.completed_tick = in.u64(); row.galactic_frame = in.u64();
        row.world_sha256 = text(in); row.scripts_sha256 = text(in); row.ai = text(in); row.story = text(in);
        const auto pending = in.u64();
        if (pending > gc::galactic_max_commands || pending > in.remaining() / 33) return fail<Save>("section scripts: invalid pending count", path);
        for (std::uint64_t i = 0; i < pending && !in.failed(); ++i) {
            auth::ScriptCommand command;
            command.tick = in.u64(); command.issuer = in.u64(); command.sequence = in.u64(); command.verb = text(in);
            auto args = script_value(in);
            const auto* list = std::get_if<auth::ValueList>(&args.data);
            if (!list) return fail<Save>("section scripts: arguments must be a list", path);
            command.arguments = *list; row.pending.push_back(std::move(command));
        }
        const auto cursors = in.u64();
        if (cursors > gc::galactic_max_seats || cursors > in.remaining() / 12) return fail<Save>("section scripts: invalid cursor count", path);
        for (std::uint64_t i = 0; i < cursors; ++i) {
            const auto seat = sim::SeatId{in.u32()}; const auto sequence = in.u64();
            if (!row.next_sequence.emplace(seat, sequence).second) return fail<Save>("section scripts: duplicate cursor", path);
        }
        const auto exhausted = in.u64();
        if (exhausted > gc::galactic_max_seats || exhausted > in.remaining() / 4) return fail<Save>("section scripts: invalid exhaustion count", path);
        for (std::uint64_t i = 0; i < exhausted; ++i)
            if (!row.exhausted_seats.insert(sim::SeatId{in.u32()}).second) return fail<Save>("section scripts: duplicate exhausted seat", path);
        const auto objects = in.u32();
        if (objects > 1) return fail<Save>("section scripts: invalid object host presence", path);
        if (objects) row.objects = text(in);
    }
    if (in.failed()) return fail<Save>("section scripts: malformed lengths", path);
    consumed = bytes.size() - in.remaining();
    auto canonical = encode_scripts(saved);
    if (!canonical || !std::equal(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(consumed), canonical.value().begin(), canonical.value().end()))
        return fail<Save>("section scripts: noncanonical encoding", path);
    return core::Result<Save>::success(std::move(saved));
}
// Coordinator-reserved: optional child-host tail in unreleased galaxy section 9 v1.
// With no child the AI/story section keeps its original bytes exactly.
core::Result<Bytes> encode_child_host(const campaign::BattleCheckpoint& saved) {
    detail::Writer out; out.u32(5); out.u32(static_cast<std::uint32_t>(saved.timeline)); out.u64(saved.timeline_tick);
    out.u64(saved.scripts.completed_tick); text(out, saved.scripts.scheduler);
    out.u32(saved.scripts.native ? 1 : 0);
    if (saved.scripts.native) {
        out.u64(saved.scripts.native->size());
        out.bytes().insert(out.bytes().end(), saved.scripts.native->begin(), saved.scripts.native->end());
    }
    out.u64(saved.scripts.pending.size());
    try {
        for (const auto& command : saved.scripts.pending) {
            out.u64(command.tick); out.u64(command.issuer); out.u64(command.sequence); text(out, command.verb);
            script_value(out, auth::Value{command.arguments});
            if (out.bytes().size() > max_bytes) return fail<Bytes>("child host exceeds limit", {}, diagnostic_codes::resource_limit);
        }
    } catch (const std::length_error& error) { return fail<Bytes>(error.what()); }
    out.u64(saved.scripts.last_keys.size());
    for (const auto& [player, key] : saved.scripts.last_keys) { out.u32(player); out.u64(key.first); out.u64(key.second); }
    out.u64(saved.sequences.size());
    for (const auto& [player, sequence] : saved.sequences) { out.u32(player); out.u64(sequence); }
    out.u64(saved.killers.size());
    for (const auto& [id, killer] : saved.killers) { out.u64(id); out.u32(killer); }
    if (saved.controller_inputs) {
        out.u32(0x4c525443U); out.u32(4); out.u64(saved.controller_inputs->size());
        for (const auto& input : *saved.controller_inputs) {
            out.u64(input.outer.tick); out.u32(input.outer.seat.value); out.u64(input.outer.sequence);
            out.u64(input.producer_sequence); blob(out, input.body);
        }
    }
    if (!saved.story_reinforcements.empty()) { // TL-20: the galactic objects a story battle's reinforcements made
        out.u32(0x46525453U); out.u32(1); out.u64(saved.story_reinforcements.size());
        for (const auto& row : saved.story_reinforcements) { out.u64(row.identity); out.u64(row.object); out.u32(row.kept ? 1 : 0); }
    }
    if (out.bytes().size() > max_bytes) return fail<Bytes>("child host exceeds limit", {}, diagnostic_codes::resource_limit);
    return core::Result<Bytes>::success(std::move(out.bytes()));
}
core::Result<std::optional<campaign::BattleCheckpoint>> decode_child_host(std::span<const std::uint8_t> bytes,
    std::string_view path) {
    using Save = std::optional<campaign::BattleCheckpoint>;
    if (bytes.empty()) return core::Result<Save>::success({});
    detail::Reader in(bytes); campaign::BattleCheckpoint saved;
    if (in.u32() != 5) return fail<Save>("section scripts: invalid child host version", path);
    const auto timeline = in.u32();
    if (timeline > std::numeric_limits<std::int32_t>::max()) return fail<Save>("section scripts: invalid child timeline", path);
    saved.timeline = static_cast<std::int32_t>(timeline);
    saved.timeline_tick = in.u64();
    saved.scripts.completed_tick = in.u64(); saved.scripts.scheduler = text(in);
    const auto native = in.u32();
    if (native > 1) return fail<Save>("section scripts: invalid native child presence", path);
    if (native) {
        const auto size = in.u64();
        if (size > max_bytes || size > in.remaining()) return fail<Save>("section scripts: native child exceeds limit", path);
        const auto payload = in.take(static_cast<std::size_t>(size));
        saved.scripts.native.emplace(payload.begin(), payload.end());
    }
    const auto count = [&](std::uint64_t limit, std::size_t width) {
        const auto value = in.u64();
        if (value > limit || value > in.remaining() / width) { (void)in.take(in.remaining() + 1); return std::uint64_t{}; }
        return value;
    };
    const auto pending = count(gc::galactic_max_commands, 33);
    for (std::uint64_t i = 0; i < pending && !in.failed(); ++i) {
        auth::ScriptCommand command;
        command.tick = in.u64(); command.issuer = in.u64(); command.sequence = in.u64(); command.verb = text(in);
        auto args = script_value(in); const auto* list = std::get_if<auth::ValueList>(&args.data);
        if (!list) return fail<Save>("section scripts: child arguments must be a list", path);
        command.arguments = *list; saved.scripts.pending.push_back(std::move(command));
    }
    const auto keys = count(gc::galactic_max_players, 20);
    for (std::uint64_t i = 0; i < keys; ++i) {
        const auto player = in.u32(); const auto tick = in.u64(); const auto sequence = in.u64();
        if (!saved.scripts.last_keys.emplace(player, std::pair(tick, sequence)).second)
            return fail<Save>("section scripts: duplicate child routing cursor", path);
    }
    const auto sequences = count(gc::galactic_max_players, 12);
    for (std::uint64_t i = 0; i < sequences; ++i) {
        const auto player = in.u32(); const auto sequence = in.u64();
        if (!saved.sequences.emplace(player, sequence).second) return fail<Save>("section scripts: duplicate battle cursor", path);
    }
    const auto killers = count(gc::galactic_max_objects, 12);
    for (std::uint64_t i = 0; i < killers; ++i) {
        const auto id = in.u64(); const auto killer = in.u32();
        if (!saved.killers.emplace(id, killer).second) return fail<Save>("section scripts: duplicate child death", path);
    }
    // Tagged continuations, each at most once and in this order (the canonical re-encoding below checks both).
    while (in.remaining() != 0 && !in.failed()) {
        const auto tag = in.u32(); const auto version = in.u32();
        if (tag == 0x4c525443U && version == 4 && !saved.controller_inputs && saved.story_reinforcements.empty()) {
            const auto inputs = count(gc::galactic_max_commands, 36);
            saved.controller_inputs.emplace();
            for (std::uint64_t i = 0; i < inputs && !in.failed(); ++i) {
                campaign::PendingBattleInput input;
                input.outer.tick = in.u64(); input.outer.seat.value = in.u32(); input.outer.sequence = in.u64();
                input.producer_sequence = in.u64(); const auto body = blob(in);
                input.body.assign(body.begin(), body.end());
                saved.controller_inputs->push_back(std::move(input));
            }
        } else if (tag == 0x46525453U && version == 1 && saved.story_reinforcements.empty()) {
            const auto rows = count(gc::galactic_max_commands, 20);
            for (std::uint64_t i = 0; i < rows && !in.failed(); ++i) {
                campaign::StoryReinforcementObject row;
                row.identity = in.u64(); row.object = in.u64();
                const auto kept = in.u32();
                if (kept > 1) return fail<Save>("section scripts: invalid story reinforcement row", path);
                row.kept = kept == 1; saved.story_reinforcements.push_back(row);
            }
            if (saved.story_reinforcements.empty()) return fail<Save>("section scripts: empty story reinforcement continuation", path);
        } else return fail<Save>("section scripts: unsupported child host continuation", path);
    }
    if (in.failed() || in.remaining() != 0) return fail<Save>("section scripts: malformed child host", path);
    auto canonical = encode_child_host(saved);
    if (!canonical || !std::equal(bytes.begin(), bytes.end(), canonical.value().begin(), canonical.value().end()))
        return fail<Save>("section scripts: noncanonical child host", path);
    return core::Result<Save>::success(std::move(saved));
}
core::Result<Bytes> encode_conflict(const campaign::ConflictRecord& record) {
    sim::tactical::TacticalReplay replay; replay.setup = record.tactical;
    auto tactical = sim::tactical::write_replay(replay);
    if (!tactical) return core::Result<Bytes>::failure(tactical.error());
    detail::Writer out;
    out.u64(record.id); out.u8(record.layer == campaign::BattleLayer::land ? 1 : 0);
    out.u64(record.planet); out.u32(record.invader); out.u32(record.defender);
    for (const auto flag : {record.raid, record.corruption_mission, record.tutorial, record.ai_tactical_credits}) out.u8(flag ? 1 : 0);
    out.u64(record.corruption_request);
    out.u8(record.planet_destroyable_by_tsw ? 1 : 0); out.u8(record.planet_destroyed ? 1 : 0);
    out.u32(static_cast<std::uint32_t>(record.forces.size()));
    for (const auto& row : record.forces) {
        out.u64(row.id); out.u64(row.type); out.u32(row.owner); out.u64(row.parent);
        out.u8(static_cast<std::uint8_t>(row.role));
        out.u8(row.destroy_after_tactical ? 1 : 0); out.u8(row.hero ? 1 : 0);
        out.u64(row.tactical_type); out.u64(row.carrier); out.u64(row.purchase_type);
    }
    out.u32(static_cast<std::uint32_t>(record.seats.size()));
    for (const auto& row : record.seats) { out.u32(row.seat.value); out.u32(row.player); }
    out.u64(record.station); out.u64(record.superweapon); out.u32(record.station_owner); out.u64(record.station_type);
    out.u32(record.station_level); out.u32(record.terrain_index);
    text(out, record.map_identity); text(out, record.story_plot); blob(out, record.linked_mission_options);
    out.u32(static_cast<std::uint32_t>(record.structure_markers.size()));
    for (const auto& [id, marker] : record.structure_markers) { out.u64(id); out.u32(marker); }
    out.u32(static_cast<std::uint32_t>(record.upgrades.size()));
    for (const auto& row : record.upgrades) { out.u64(row.type); out.u64(row.holder); out.u32(row.owner); }
    blob(out, tactical.value());
    if (out.bytes().size() > max_conflict_record_bytes) return fail<Bytes>("section conflicts: record exceeds limit", {}, diagnostic_codes::resource_limit);
    return core::Result<Bytes>::success(std::move(out.bytes()));
}
// recover_checkpoint_history only: the finished battles whose tactical entry came from another build and was replaced by
// an empty setup, so the galaxy part of the save can still load.
struct HistoryRecovery {
    std::set<sim::EntityId> battles;
    bool result_dropped{};
    // The conflicts section the recapture must produce once the setups of the replaced records are set aside: the saved
    // records re-encoded, replaced ones with an empty setup. The loaded game builds a setup of its own for a replaced
    // record from the galaxy state, so those setups cannot be predicted; everything else in the section is compared.
    Bytes conflicts_section;
};
// The conflicts section of a recording: the history entries, then (conflict services only) the admissions.
core::Result<Bytes> encode_conflicts_section(const campaign::GameRecording& recorded) {
    detail::Writer conflicts; conflicts.u32(static_cast<std::uint32_t>(recorded.conflicts.size()));
    for (const auto& entry : recorded.conflicts) {
        auto encoded = encode_conflict(entry.conflict);
        if (!encoded) return core::Result<Bytes>::failure(encoded.error());
        conflicts.u64(entry.entry_tick); blob(conflicts, encoded.value());
    }
    // Opt-in tail preserves the existing FT-08 conflict section for older recordings.
    if (recorded.conflict_services) {
        conflicts.u32(static_cast<std::uint32_t>(recorded.admissions.size()));
        for (const auto& entry : recorded.admissions) {
            auto encoded = encode_conflict(entry.conflict);
            if (!encoded) return core::Result<Bytes>::failure(encoded.error());
            conflicts.u64(entry.entry_tick); blob(conflicts, encoded.value());
            conflicts.u8(static_cast<std::uint8_t>(entry.arbitration.route));
            conflicts.u8(entry.arbitration.forced_tactical ? 1 : 0);
            conflicts.u8(static_cast<std::uint8_t>(entry.arbitration.overrun));
        }
    }
    return core::Result<Bytes>::success(std::move(conflicts.bytes()));
}
core::Result<campaign::ConflictRecord> decode_conflict(std::span<const std::uint8_t> bytes, std::string_view path,
    HistoryRecovery* recovery = nullptr) {
    using Record = campaign::ConflictRecord;
    if (bytes.size() > max_conflict_record_bytes) return fail<Record>("section conflicts: record exceeds limit", path, diagnostic_codes::resource_limit);
    detail::Reader in(bytes); Record record;
    const auto flag = [&]() { const auto value = in.u8(); if (value > 1) (void)in.take(in.remaining() + 1); return value != 0; };
    record.id = in.u64(); record.layer = flag() ? campaign::BattleLayer::land : campaign::BattleLayer::space;
    record.planet = in.u64(); record.invader = in.u32(); record.defender = in.u32();
    record.raid = flag(); record.corruption_mission = flag(); record.tutorial = flag(); record.ai_tactical_credits = flag();
    record.corruption_request = in.u64();
    record.planet_destroyable_by_tsw = flag(); record.planet_destroyed = flag();
    const auto count = [&](std::size_t limit, std::size_t width) {
        const auto value = in.u32();
        if (value > limit || value > in.remaining() / width) { (void)in.take(in.remaining() + 1); return std::uint32_t{}; }
        return value;
    };
    const auto forces = count(gc::galactic_max_objects, 55);
    for (std::uint32_t i = 0; i < forces; ++i) {
        campaign::ConflictForce row;
        row.id = in.u64(); row.type = in.u64(); row.owner = in.u32(); row.parent = in.u64();
        const auto role = in.u8();
        if (role > static_cast<std::uint8_t>(campaign::ForceRole::orbital)) return fail<Record>("section conflicts: invalid force role", path);
        row.role = static_cast<campaign::ForceRole>(role);
        row.destroy_after_tactical = flag(); row.hero = flag(); row.tactical_type = in.u64(); row.carrier = in.u64();
        row.purchase_type = in.u64();
        record.forces.push_back(row);
    }
    const auto seats = count(gc::galactic_max_seats, 8);
    for (std::uint32_t i = 0; i < seats; ++i) { campaign::BattleSeat row; row.seat = sim::SeatId{in.u32()}; row.player = in.u32(); record.seats.push_back(row); }
    record.station = in.u64(); record.superweapon = in.u64(); record.station_owner = in.u32(); record.station_type = in.u64();
    record.station_level = in.u32(); record.terrain_index = in.u32();
    record.map_identity = text(in); record.story_plot = text(in);
    const auto options = blob(in); record.linked_mission_options.assign(options.begin(), options.end());
    const auto markers = count(gc::galactic_max_objects, 12);
    for (std::uint32_t i = 0; i < markers; ++i) {
        const auto id = in.u64(); const auto marker = in.u32(); record.structure_markers.emplace_back(id, marker);
    }
    const auto upgrades = count(gc::galactic_max_objects, 20);
    for (std::uint32_t i = 0; i < upgrades; ++i) {
        campaign::ReturnedUpgrade row; row.type = in.u64(); row.holder = in.u64(); row.owner = in.u32(); record.upgrades.push_back(row);
    }
    const auto replay_bytes = blob(in);
    if (in.failed() || in.remaining() != 0) return fail<Record>("section conflicts: malformed record", path);
    auto replay = sim::tactical::parse_replay(replay_bytes, path);
    const std::string battle = "battle record " + std::to_string(record.id) + " on planet " + std::to_string(record.planet);
    if (!replay && replay.error().code == sim::tactical::diagnostic_codes::older_campaign_setup) {
        if (!recovery) return fail<Record>("section conflicts: " + battle + " was written by another build: " + replay.error().message,
            path, diagnostic_codes::other_build_battle_record);
        recovery->battles.insert(record.id);
        record.tactical = {}; // an empty setup, like a queued entry; the canonical check below cannot hold for it
        return core::Result<Record>::success(std::move(record));
    }
    if (!replay) return fail<Record>("section conflicts: " + battle + " has an invalid tactical entry: " + replay.error().message, path);
    if (!replay.value().commands.empty() || replay.value().final_tick_count != 0)
        return fail<Record>("section conflicts: " + battle + " has an invalid tactical entry: it holds commands or ticks", path);
    record.tactical = std::move(replay).value().setup;
    auto canonical = encode_conflict(record);
    if (!canonical || !std::equal(bytes.begin(), bytes.end(), canonical.value().begin(), canonical.value().end()))
        return fail<Record>("section conflicts: noncanonical record", path);
    return core::Result<Record>::success(std::move(record));
}

Bytes encode_result(const campaign::BattleResult& result) {
    detail::Writer out;
    out.u64(result.conflict); out.u32(result.winner); out.u8(result.retreat_player ? 1 : 0);
    if (result.retreat_player) out.u32(*result.retreat_player);
    out.u32(static_cast<std::uint32_t>(result.forces.size()));
    for (const auto& row : result.forces) {
        out.u64(row.id); out.u8(static_cast<std::uint8_t>(row.disposition));
        out.u32(row.final_blow_player); out.u8(row.hero_defeated ? 1 : 0);
    }
    // Bit 0: the super weapon was destroyed; bit 1 (TSW-10): the tactical super weapon destroyed the planet.
    out.u32(result.station_level); out.u8((result.superweapon_destroyed ? 1 : 0) | (result.planet_destroyed ? 2 : 0)); out.u32(result.superweapon_killer);
    out.u8(result.corruption_success ? 1 : 0); if (result.corruption_success) out.u8(*result.corruption_success ? 1 : 0);
    out.u32(static_cast<std::uint32_t>(result.credits.size()));
    for (const auto& row : result.credits) { out.u32(row.player); out.u64(static_cast<std::uint64_t>(row.credits.raw())); }
    out.u32(static_cast<std::uint32_t>(result.upgrades.size()));
    for (const auto& row : result.upgrades) { out.u64(row.type); out.u64(row.holder); out.u32(row.owner); }
    out.u32(static_cast<std::uint32_t>(result.casualties.size()));
    for (const auto& row : result.casualties) {
        out.u64(row.id); out.u64(row.tactical_type); out.u64(row.original_type); out.u32(row.owner); out.u32(row.final_blow_player);
    }
    out.u32(static_cast<std::uint32_t>(result.invasion_offers.size()));
    for (const auto& row : result.invasion_offers) {
        out.u64(row.planet); out.u64(row.fleet); out.u32(row.player);
        out.u32(static_cast<std::uint32_t>(row.transports.size()));
        for (const auto id : row.transports) out.u64(id);
    }
    out.u32(static_cast<std::uint32_t>(result.bounties.size()));
    for (const auto& row : result.bounties) { out.u32(row.player); out.u64(static_cast<std::uint64_t>(row.credits.raw())); }
    out.u64(result.tactical_frames); blob(out, result.reserved_health); return std::move(out.bytes());
}
core::Result<campaign::BattleResult> decode_result(std::span<const std::uint8_t> bytes, std::string_view path) {
    using Result = campaign::BattleResult;
    detail::Reader in(bytes); Result result;
    const auto flag = [&] { const auto value = in.u8(); if (value > 1) (void)in.take(in.remaining() + 1); return value != 0; };
    const auto count = [&](std::size_t limit, std::size_t width) {
        const auto value = in.u32();
        if (value > limit || value > in.remaining() / width) { (void)in.take(in.remaining() + 1); return std::uint32_t{}; }
        return value;
    };
    result.conflict = in.u64(); result.winner = in.u32(); if (flag()) result.retreat_player = in.u32();
    const auto forces = count(gc::galactic_max_objects, 14);
    for (std::uint32_t i = 0; i < forces; ++i) {
        campaign::ForceResult row; row.id = in.u64(); const auto disposition = in.u8();
        if (disposition > static_cast<std::uint8_t>(campaign::ForceDisposition::despawned))
            return fail<Result>("section tactical return: invalid disposition", path);
        row.disposition = static_cast<campaign::ForceDisposition>(disposition); row.final_blow_player = in.u32();
        row.hero_defeated = flag(); result.forces.push_back(row);
    }
    result.station_level = in.u32();
    const auto weapon_bits = in.u8();
    if (weapon_bits > 3) (void)in.take(in.remaining() + 1);
    result.superweapon_destroyed = (weapon_bits & 1U) != 0; result.planet_destroyed = (weapon_bits & 2U) != 0;
    result.superweapon_killer = in.u32();
    if (flag()) result.corruption_success = flag();
    const auto credits = count(gc::galactic_max_players, 12);
    for (std::uint32_t i = 0; i < credits; ++i) {
        const auto player = in.u32(); const auto raw = std::bit_cast<std::int64_t>(in.u64());
        result.credits.push_back({player, sim::math::Fixed::from_raw(raw)});
    }
    const auto upgrades = count(gc::galactic_max_objects, 20);
    for (std::uint32_t i = 0; i < upgrades; ++i) {
        campaign::ReturnedUpgrade row; row.type = in.u64(); row.holder = in.u64(); row.owner = in.u32(); result.upgrades.push_back(row);
    }
    const auto casualties = count(gc::galactic_max_objects, 32);
    for (std::uint32_t i = 0; i < casualties; ++i) {
        campaign::BattleCasualty row; row.id = in.u64(); row.tactical_type = in.u64(); row.original_type = in.u64();
        row.owner = in.u32(); row.final_blow_player = in.u32(); result.casualties.push_back(row);
    }
    const auto offers = count(gc::galactic_max_objects, 20);
    for (std::uint32_t i = 0; i < offers; ++i) {
        campaign::InvasionOffer row; row.planet = in.u64(); row.fleet = in.u64(); row.player = in.u32();
        for (auto j = count(gc::galactic_max_objects, 8); j > 0; --j) row.transports.push_back(in.u64());
        result.invasion_offers.push_back(std::move(row));
    }
    const auto bounties = count(gc::galactic_max_players, 12);
    for (std::uint32_t i = 0; i < bounties; ++i) {
        const auto player = in.u32(); const auto raw = std::bit_cast<std::int64_t>(in.u64());
        if (!result.bounties.empty() && result.bounties.back().player >= player)
            return fail<Result>("section tactical return: salvage rows out of order", path);
        result.bounties.push_back({player, sim::math::Fixed::from_raw(raw)});
    }
    result.tactical_frames = in.u64(); const auto health = blob(in); result.reserved_health.assign(health.begin(), health.end());
    if (in.failed() || in.remaining() != 0) return fail<Result>("section tactical return: malformed result", path);
    const auto canonical = encode_result(result);
    if (!std::equal(canonical.begin(), canonical.end(), bytes.begin(), bytes.end())) return fail<Result>("section tactical return: noncanonical result", path);
    return core::Result<Result>::success(std::move(result));
}
// Reuse the state owner's bytes; never duplicate galaxy field encodings in this adapter.
std::array<Bytes, gc::state_section_count> galaxy_sections(const campaign::GameSession& session, gc::OfferPool& pool) {
    const auto bytes = session.galaxy().canonical_state_bytes(pool); detail::Reader in(bytes);
    (void)in.take(12); const auto count = in.u32();
    std::array<Bytes, gc::state_section_count> sections;
    for (std::size_t index = 0; index < count; ++index) {
        const auto id = in.u16();
        auto& section = sections.at(id);
        (void)in.u16(); const auto value = blob(in);
        section.assign(value.begin(), value.end());
    }
    return sections;
}
// The checkpoint's offer pool: the one copy of the production offer tables and the income offer basis that the session recording and the owner
// barrier reference by index.
core::Result<gc::OfferPool> read_offer_pool(const Checkpoint& saved, std::string_view path) {
    const auto* section = saved.find(SectionId::offer_pool);
    if (!section || !section->required || section->version != galaxy_section_version)
        return fail<gc::OfferPool>("missing or unsupported offer-pool section", path);
    auto pool = gc::OfferPool::decode(section->bytes);
    if (!pool) return fail<gc::OfferPool>("section offer-pool: malformed", path);
    return core::Result<gc::OfferPool>::success(std::move(*pool));
}
Digest capture_commitment(const Checkpoint& saved) {
    core::work::bump(core::work::Kind::capture_commitment);
    detail::Writer out;
    constexpr std::string_view domain = "eawr-gc-capture-v1";
    out.raw(std::span(reinterpret_cast<const std::uint8_t*>(domain.data()), domain.size()));
    out.u16(saved.header.flags);
    out.u32(saved.header.identities.rules_version); out.u32(saved.header.identities.state_encoding_version);
    out.raw(saved.header.identities.numeric_abi); out.raw(saved.header.identities.lua_save);
    out.raw(saved.header.identities.content); out.raw(saved.header.identities.campaign); out.raw(saved.header.identities.mod_list);
    out.u64(saved.header.seed); out.u64(saved.header.completed_tick); out.u64(saved.header.galactic_frame);
    out.u64(saved.header.frontier.tick); out.u32(saved.header.frontier.seat);
    out.u64(saved.header.frontier.sequence); out.raw(saved.header.frontier.input_digest);
    for (const auto& section : saved.sections) {
        if (section.id >= 0x8000 || section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume)
            || section.id == static_cast<std::uint16_t>(SectionId::mod_list)) continue;
        out.u16(section.id); out.u16(section.version); blob(out, section.bytes);
    }
    return core::sha256(out.bytes());
}
Digest monitor_digest(const Digest& state_digest, std::span<const std::uint8_t> network) {
    if (network.empty() || network.front() == 0) return state_digest;
    constexpr std::string_view domain = "eawr-galactic-lan-clock-v2";
    Bytes bytes(domain.begin(), domain.end());
    const auto state = detail::hex(state_digest); bytes.insert(bytes.end(), state.begin(), state.end());
    bytes.insert(bytes.end(), network.begin(), network.end());
    return core::sha256(bytes);
}
// The digests the resume section binds, handed back so the capturing peer does not parse its own bytes to read them.
struct ResumeDigests { Digest capture_commitment{}, monitor{}, state{}, frontier{}; };
core::Result<Section> resume_section(const campaign::GameSession& session, const Checkpoint& saved,
    const Digest& state_digest, const Digest& frontier_digest, ResumeDigests* digests = nullptr) {
    // Bounded roster metadata is copied only at capture, never on an ordinary tick.
    try {
        gc::checkpoint_detail::Writer roster;
        std::vector<gc::Seat> seats(session.galaxy().seats().begin(), session.galaxy().seats().end());
        roster(seats, session.galaxy().seat_control(), session.producer_sequences());
        detail::Writer out;
        const auto tick = session.completed_tick();
        out.u64(tick); out.u64(tick); out.u64(tick); out.u64(tick);
        const auto commitment = capture_commitment(saved);
        const auto monitor = monitor_digest(state_digest, session.network_resume_state());
        if (digests) *digests = {commitment, monitor, state_digest, frontier_digest};
        out.raw(commitment); out.raw(state_digest); out.raw(frontier_digest);
        out.raw(monitor); blob(out, session.network_resume_state());
        out.u32(0); // MP interactive observer is never part of the canonical save.
        out.u32(static_cast<std::uint32_t>(session.galaxy().setup().players.size()));
        for (const auto& player : session.galaxy().setup().players) {
            out.u32(player.player_id); out.u32(player.faction_id); out.u32(player.flags);
        }
        blob(out, roster.bytes);
        return core::Result<Section>::success({static_cast<std::uint16_t>(SectionId::multiplayer_resume), 1, true, std::move(out.bytes())});
    } catch (const gc::checkpoint_detail::Invalid& error) { return fail<Section>(error.what()); }
}
// Observer-only phase clock for one capture: nothing it reads enters a section, a digest or a byte.
class PhaseClock {
public:
    explicit PhaseClock(GameCaptureTimings* sink) : sink_(sink) { if (sink_) { start_ = last_ = Clock::now(); } }
    void lap(std::uint64_t GameCaptureTimings::*field) {
        if (!sink_) return;
        const auto now = Clock::now();
        sink_->*field += micros(now - last_); last_ = now;
    }
    void finish() { if (sink_) sink_->total_us = micros(Clock::now() - start_); }
private:
    using Clock = std::chrono::steady_clock;
    static std::uint64_t micros(const Clock::duration span) {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(span).count());
    }
    GameCaptureTimings* sink_;
    Clock::time_point start_{}, last_{};
};
// What a capturing peer needs besides the container: the history boundary and the resume digests it already computed.
struct CaptureProbe {
    GameCaptureTimings* timings{};
    campaign::HistoryBoundary* frontier{};
    ResumeDigests* digests{};
};
core::Result<Checkpoint> capture(const campaign::GameSession& session, const Identities& build,
    const mods::ModDescription& description = {}, const CaptureProbe& probe = {},
    std::span<gc::ReplayCommandWindow> queued = {}) {
    core::work::bump(core::work::Kind::game_capture);
    PhaseClock clock(probe.timings);
    if (build.content != session.galaxy().setup().content_identity || build.campaign != session.galaxy().setup().campaign_identity)
        return fail<Checkpoint>("save identities disagree with the galaxy", {}, diagnostic_codes::invalid_save);
    if (build.mod_list != Digest{}) return fail<Checkpoint>("reserved mod-list identity must be zero", {}, diagnostic_codes::invalid_save);
    auto mod_bytes = mods::encode_description(description);
    if (!mod_bytes) return fail<Checkpoint>("mod description is invalid or exceeds its limits", {}, diagnostic_codes::resource_limit);
    auto recorded = session.checkpoint_recording();
    if (!recorded) return core::Result<Checkpoint>::failure(recorded.error());
    clock.lap(&GameCaptureTimings::recording_us);
    // The session section stores the recording in its pooled form: the production offer tables and the income offer basis go to `pool`, written as
    // the offer-pool section once the production state and the owner barrier have added theirs.
    gc::OfferPool pool;
    Bytes standalone_bytes;
    auto replay = gc::write_replay(recorded.value().commands, &pool, &standalone_bytes, queued, session.galaxy().setup().interactive_seat);
    if (!replay) return core::Result<Checkpoint>::failure(replay.error());
    clock.lap(&GameCaptureTimings::replay_us);
    auto state = galaxy_sections(session, pool);
    clock.lap(&GameCaptureTimings::sections_us);
    Checkpoint out; out.header.flags = flag_galaxy;
    out.header.identities = build; out.header.seed = session.galaxy().setup().seed;
    out.header.completed_tick = session.completed_tick(); out.header.galactic_frame = session.galaxy().clock().galactic_frame;
    // #4058: the digest chains the history base through this window; the key is the last sealed command, even when
    // the window holds none.
    // The digest chains the standalone replay bytes (tables inline), exactly what GameSession::history_frontier()
    // seals during play, so a peer or a later save derives the same boundary whatever form its save stores.
    core::work::bump(core::work::Kind::history_frontier);
    auto sealed = campaign::history_frontier_of(recorded.value(), standalone_bytes, session.completed_tick());
    Bytes{}.swap(standalone_bytes);
    if (!sealed) return core::Result<Checkpoint>::failure(sealed.error());
    if (probe.frontier) *probe.frontier = sealed.value();
    clock.lap(&GameCaptureTimings::frontier_us);
    if (const auto& key = sealed.value().last_key) {
        out.header.flags |= flag_frontier;
        out.header.frontier = {key->tick, key->seat.value, key->sequence, sealed.value().digest};
    }
    const auto add = [&](SectionId id, Bytes bytes, std::uint16_t version = galaxy_section_version) {
        out.sections.push_back({static_cast<std::uint16_t>(id), version, true, std::move(bytes)});
    };
    clock.lap(&GameCaptureTimings::other_us);
    detail::Writer context;
    context.u64(session.completed_tick()); Digest hash{};
    if (!detail::from_hex(session.state_sha256(), hash)) return fail<Checkpoint>("invalid game digest", {}, diagnostic_codes::invalid_save);
    clock.lap(&GameCaptureTimings::state_hash_us);
    context.raw(hash); context.u64(static_cast<std::uint64_t>(session.galaxy().clock().strategic_speed.raw()));
    context.u64(static_cast<std::uint64_t>(session.galaxy().clock().tactical_speed.raw()));
    blob(context, state[0]); blob(context, replay.value());
    detail::write_history_base(context, recorded.value().base);
    context.u8(recorded.value().multiplayer_vote_timeout ? 1 : 0);
    if (recorded.value().multiplayer_vote_timeout) context.u64(*recorded.value().multiplayer_vote_timeout);
    // Seats admitted into a loaded save (#7869), departed seats taken back (#7876) and saved human seats left to the AI (#8890) ride a tail after the timelines, so a save
    // that never did either keeps its bytes; only PostLoadFixup rows are in this list.
    const auto admission = [](const gc::GameCommand& command) {
        return std::holds_alternative<gc::SeatAdmit>(command.payload) || std::holds_alternative<gc::SeatRejoin>(command.payload)
            || std::holds_alternative<gc::SeatLeave>(command.payload);
    };
    const auto& fixups = recorded.value().load_fixups;
    context.u32(static_cast<std::uint32_t>(std::count_if(fixups.begin(), fixups.end(), [&](const auto& c) { return !admission(c); })));
    for (const auto& command : fixups) {
        if (admission(command)) continue;
        context.u64(command.key.tick); context.u32(command.key.seat.value); context.u64(command.key.sequence);
        blob(context, gc::encode_payload(command.payload));
    }
    const auto timelines = session.save_timeline();
    context.u32(static_cast<std::uint32_t>(timelines.galaxy));
    context.u8(timelines.historical_child ? 1 : 0);
    if (timelines.historical_child) {
        const auto& row = *timelines.historical_child;
        context.u64(row.mode.conflict); context.u64(row.completed_tick); context.u32(static_cast<std::uint32_t>(row.value));
    }
    if (std::any_of(fixups.begin(), fixups.end(), admission)) {
        context.u32(static_cast<std::uint32_t>(std::count_if(fixups.begin(), fixups.end(), admission)));
        for (const auto& command : fixups) {
            if (!admission(command)) continue;
            context.u64(command.key.tick); context.u32(command.key.seat.value); context.u64(command.key.sequence);
            context.u16(gc::opcode_of(command.payload));
            blob(context, gc::encode_payload(command.payload));
        }
    }
    add(SectionId::session, std::move(context.bytes()));
    clock.lap(&GameCaptureTimings::other_us);
    // The v1 seats DTO stays unchanged; explicit human sides are in the galaxy session bytes.
    std::vector<Seat> seats;
    for (const auto& row : session.galaxy().seats())
        seats.push_back({row.seat_id, row.player, row.kind, row.active, row.lobby_slot});
    auto encoded_seats = encode_seats(seats);
    if (!encoded_seats) return core::Result<Checkpoint>::failure(encoded_seats.error());
    add(SectionId::seats, std::move(encoded_seats).value());
    add(SectionId::players, std::move(state[1]));
    detail::Writer planets; blob(planets, state[2]); blob(planets, state[3]);
    if (session.galaxy().graph()) blob(planets, state[5]);
    if (session.galaxy().setup().control) blob(planets, state[9]);
    if (session.galaxy().setup().observer) blob(planets, state[13]);
    if (session.galaxy().setup().economy_corruption) blob(planets, state[17]);
    blob(planets, state[18]); // conditional hashed native invasion queue, always framed
    blob(planets, state[19]);
    add(SectionId::planets, std::move(planets.bytes()));
    if (session.galaxy().setup().fleet_control) {
        detail::Writer fleets; blob(fleets, state[4]); blob(fleets, state[6]);
        if (session.galaxy().setup().movement) blob(fleets, state[7]);
        add(SectionId::fleets, std::move(fleets.bytes()));
    } else add(SectionId::fleets, std::move(state[4]));
    if (session.galaxy().setup().income) {
        detail::Writer production;
        blob(production, session.galaxy().setup().production ? state[8] : Bytes(4, 0));
        if (session.galaxy().setup().census) blob(production, state[11]);
        blob(production, state[15]);
        add(SectionId::production, std::move(production.bytes()));
    } else if (session.galaxy().setup().census) {
        // Opt-in population inputs/totals travel with the existing production DTO.
        detail::Writer production; blob(production, state[8]); blob(production, state[11]);
        add(SectionId::production, std::move(production.bytes()));
    } else add(SectionId::production, session.galaxy().setup().production ? std::move(state[8]) : Bytes(4, 0));
    auto conflicts = encode_conflicts_section(recorded.value());
    if (!conflicts) return core::Result<Checkpoint>::failure(conflicts.error());
    add(SectionId::conflicts, std::move(conflicts).value());
    clock.lap(&GameCaptureTimings::other_us);
    add(SectionId::victory, session.galaxy().setup().victory ? std::move(state[16]) : Bytes(4, 0));
    auto script_save = session.save_galactic_scripts();
    if (!script_save) return core::Result<Checkpoint>::failure(script_save.error());
    auto script_bytes = encode_scripts(script_save.value());
    if (!script_bytes) return core::Result<Checkpoint>::failure(script_bytes.error());
    auto child_save = session.save_battle_checkpoint();
    if (!child_save) return core::Result<Checkpoint>::failure(child_save.error());
    if (child_save.value()) {
        auto host = encode_child_host(*child_save.value());
        if (!host) return core::Result<Checkpoint>::failure(host.error());
        if (host.value().size() > max_bytes - script_bytes.value().size())
            return fail<Checkpoint>("section scripts exceeds limit", {}, diagnostic_codes::resource_limit);
        script_bytes.value().insert(script_bytes.value().end(), host.value().begin(), host.value().end());
    }
    add(SectionId::scripts, std::move(script_bytes).value());
    clock.lap(&GameCaptureTimings::scripts_us);
    if (session.battle()) {
        out.header.flags |= flag_child;
        auto conflict = encode_conflict(*session.conflict());
        if (!conflict) return core::Result<Checkpoint>::failure(conflict.error());
        ChildLog child; child.completed_tick = session.battle()->completed_tick();
        child.log = *session.battle_record(); child.conflict_record = std::move(conflict).value();
        if (!detail::from_hex(session.battle()->state_sha256(), child.state_sha256)) return fail<Checkpoint>("invalid child hash");
        auto encoded = encode_child_log(child);
        if (!encoded) return core::Result<Checkpoint>::failure(encoded.error());
        add(SectionId::child_log, std::move(encoded).value(), child_log_section_version);
        add(SectionId::child_state, std::move(child_save.value()->state), child_state_section_version);
    }
    add(SectionId::mod_list, std::move(*mod_bytes), mod_list_section_version);
    auto returned = session.save_return_state();
    if (!returned) return core::Result<Checkpoint>::failure(returned.error());
    detail::Writer return_state;
    blob(return_state, returned.value());
    const auto* result = session.latest_tactical_result();
    const auto* result_context = session.latest_tactical_context();
    if ((result != nullptr) != (result_context != nullptr)) return fail<Checkpoint>("incomplete latest tactical result pair");
    return_state.u8(result ? 1 : 0);
    if (result) {
        auto encoded_context = encode_conflict(*result_context);
        if (!encoded_context) return core::Result<Checkpoint>::failure(encoded_context.error());
        blob(return_state, encoded_context.value()); blob(return_state, encode_result(*result));
    }
    out.sections.push_back({static_cast<std::uint16_t>(SectionId::tactical_return), 1, true, std::move(return_state.bytes())});
    clock.lap(&GameCaptureTimings::other_us);
    auto ai_save = session.save_galactic_ai();
    if (!ai_save) return core::Result<Checkpoint>::failure(ai_save.error());
    auto ai_bytes = campaign::encode_galactic_ai_save(ai_save.value());
    if (!ai_bytes) return core::Result<Checkpoint>::failure(ai_bytes.error());
    out.sections.push_back({static_cast<std::uint16_t>(SectionId::galactic_ai), 2, true, std::move(ai_bytes).value()});
    clock.lap(&GameCaptureTimings::ai_us);
    add(SectionId::galactic_abilities, std::move(state[20]));
    add(SectionId::campaign_scoring, std::move(state[21]));
    auto owner = session.save_checkpoint_state(&pool);
    if (!owner) return core::Result<Checkpoint>::failure(owner.error());
    add(SectionId::galactic_owner, std::move(owner).value());
    clock.lap(&GameCaptureTimings::owner_us);
    // The pool is complete now. It joins the capture commitment with every other section, so it is added before the
    // resume section computes that commitment and the resume section is then placed ahead of it (IDs ascend).
    add(SectionId::offer_pool, pool.encode());
    // DC-3 #8377: the debug-used latch is the one optional section after the pool. Absent in every clean game, so a clean
    // save's bytes (and its capture commitment) are exactly what they were before the section existed.
    const auto& latch = session.debug_used();
    if (latch.used()) {
        detail::Writer debug;
        debug.u64(latch.first_tick); debug.u32(latch.count); debug.u16(latch.last_verb);
        // #13445: version 2 adds the factions whose instant build switch is on; with none the section stays version 1.
        const auto& holders = session.galaxy().instant_build_players();
        if (!holders.empty()) {
            debug.u32(static_cast<std::uint32_t>(holders.size()));
            for (const auto player : holders) debug.u32(player);
        }
        out.sections.push_back({static_cast<std::uint16_t>(SectionId::debug_console),
            static_cast<std::uint16_t>(holders.empty() ? 1 : 2), false, std::move(debug.bytes())});
    }
    auto resume = resume_section(session, out, hash, sealed.value().digest, probe.digests);
    if (!resume) return core::Result<Checkpoint>::failure(resume.error());
    out.sections.insert(out.sections.end() - (latch.used() ? 2 : 1), std::move(resume).value());
    clock.lap(&GameCaptureTimings::resume_us);
    // Check total size before the final container allocation.
    std::size_t total = header_size;
    for (const auto& section : out.sections) {
        if (total > max_bytes - section_header_size || section.bytes.size() > max_bytes - total - section_header_size)
            return fail<Checkpoint>("game checkpoint exceeds the byte limit", {}, diagnostic_codes::resource_limit);
        total += section_header_size + section.bytes.size();
    }
    clock.finish();
    return core::Result<Checkpoint>::success(std::move(out));
}
} // namespace

core::Result<void> check_galaxy_save_version(const Checkpoint& saved, const std::string_view path) {
    const auto* section = saved.find(SectionId::session);
    if (!section || section->version == galaxy_section_version) return core::Result<void>::success();
    const bool older = section->version < galaxy_section_version;
    core::Diagnostic refusal;
    refusal.code = std::string(diagnostic_codes::version);
    refusal.message = std::string("save version too ") + (older ? "old" : "new") + ": unsupported galaxy section version "
        + std::to_string(section->version) + " (this build reads " + std::to_string(galaxy_section_version) + ")";
    if (!path.empty()) refusal.logical_path = std::string(path);
    refusal.source_id = std::string(older ? source_older_build : source_newer_build);
    return core::Result<void>::failure(std::move(refusal));
}

core::Result<gc::GalacticSetup> inspect_game_setup(const Checkpoint& saved) {
    if (auto version = check_galaxy_save_version(saved); !version)
        return core::Result<gc::GalacticSetup>::failure(version.error());
    const auto* section = saved.find(SectionId::session);
    if (!section || !section->required)
        return fail<gc::GalacticSetup>("missing or unsupported session setup");
    detail::Reader reader(section->bytes);
    const auto prefix = detail::read_session_prefix(reader);
    if (reader.failed()) return fail<gc::GalacticSetup>("truncated session setup");
    auto pool = read_offer_pool(saved, {});
    if (!pool) return core::Result<gc::GalacticSetup>::failure(pool.error());
    auto replay = gc::parse_replay(prefix.replay, {}, &pool.value());
    if (!replay) return core::Result<gc::GalacticSetup>::failure(replay.error());
    return core::Result<gc::GalacticSetup>::success(std::move(replay).value().setup);
}

Digest game_capture_commitment(const Checkpoint& saved) { return capture_commitment(saved); }

Section encode_seating_record(const std::span<const SeatName> rows) {
    detail::Writer out;
    const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(rows.size(), gc::galactic_max_seats));
    out.u32(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string_view name = rows[i].name;
        if (name.size() > seat_name_limit) {
            auto cut = seat_name_limit;
            while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0U) == 0x80U) --cut; // never inside a character
            name = name.substr(0, cut);
        }
        out.u32(rows[i].seat.value); out.u32(static_cast<std::uint32_t>(name.size()));
        out.raw(std::span(reinterpret_cast<const std::uint8_t*>(name.data()), name.size()));
    }
    return {static_cast<std::uint16_t>(SectionId::seating_record), 1, false, std::move(out.bytes())};
}

std::vector<SeatName> inspect_game_seating(const Checkpoint& saved) {
    const auto* section = saved.find(SectionId::seating_record);
    if (!section || section->version != 1) return {};
    detail::Reader in(section->bytes);
    const auto count = in.u32();
    if (in.failed() || count > gc::galactic_max_seats || count > in.remaining() / 8) return {};
    std::vector<SeatName> rows;
    for (std::uint32_t i = 0; i < count; ++i) {
        SeatName row; row.seat = sim::SeatId{in.u32()};
        const auto size = in.u32();
        if (in.failed() || size > seat_name_limit) return {};
        const auto text = in.take(size);
        if (in.failed()) return {};
        row.name.assign(reinterpret_cast<const char*>(text.data()), text.size());
        rows.push_back(std::move(row));
    }
    if (in.failed() || in.remaining()) return {};
    return rows;
}

core::Result<GameResumeMetadata> inspect_game_resume(const Checkpoint& saved) {
    const auto* section = saved.find(SectionId::multiplayer_resume);
    if (!section || !section->required || section->version != 1)
        return fail<GameResumeMetadata>("missing or unsupported required multiplayer-resume section");
    detail::Reader in(section->bytes); GameResumeMetadata value;
    value.completed_tick = in.u64(); value.next_send = in.u64(); value.next_seal = in.u64(); value.hash_tick = in.u64();
    value.capture_commitment = in.digest(); value.state_digest = in.digest(); value.frontier_digest = in.digest();
    value.monitor_digest = in.digest(); const auto network = blob(in);
    if (network.size() > 64U * 1024U) return fail<GameResumeMetadata>("network resume state exceeds its roster budget");
    value.network_state.assign(network.begin(), network.end());
    const auto interactive_seat = in.u32();
    const auto count = in.u32();
    if (count > gc::galactic_max_players || count > in.remaining() / 12)
        return fail<GameResumeMetadata>("invalid resume player count");
    for (std::uint32_t i = 0; i < count; ++i) {
        gc::GalacticPlayer player; player.player_id = in.u32(); player.faction_id = in.u32(); player.flags = in.u32();
        value.players.push_back(player);
    }
    const auto roster = blob(in);
    if (in.failed() || in.remaining() || interactive_seat || value.completed_tick != saved.header.completed_tick
        || value.next_send != value.completed_tick || value.next_seal != value.completed_tick
        || value.hash_tick != value.completed_tick || value.capture_commitment != capture_commitment(saved)
        || value.monitor_digest != monitor_digest(value.state_digest, value.network_state))
        return fail<GameResumeMetadata>("inconsistent multiplayer capture commitment or continuation");
    try {
        gc::checkpoint_detail::Reader rows(roster);
        rows(value.seats, value.control, value.producer_sequences);
        if (rows.remaining() || value.seats.size() > gc::galactic_max_seats || value.players.size() > gc::galactic_max_players
            || value.producer_sequences.size() > gc::galactic_max_seats)
            return fail<GameResumeMetadata>("invalid multiplayer logical roster");
    } catch (const gc::checkpoint_detail::Invalid& error) { return fail<GameResumeMetadata>(error.what()); }
    value.seat_names = inspect_game_seating(saved); // #9796: optional side record
    return core::Result<GameResumeMetadata>::success(std::move(value));
}

Identities game_identities(const gc::GalacticSetup& setup) {
    Identities out; out.rules_version = gc::galactic_rules_version; out.state_encoding_version = gc::detail::state_encoding_version;
    out.content = setup.content_identity; out.campaign = setup.campaign_identity;
    return out;
}
core::Result<mods::ModDescription> inspect_game_mods(const Checkpoint& saved) {
    const auto* section = saved.find(SectionId::mod_list);
    if (!section || !section->required) return fail<mods::ModDescription>("missing required mod-list section");
    if (section->version != mod_list_section_version)
        return fail<mods::ModDescription>("unsupported mod-list section version", {}, diagnostic_codes::version);
    if (!section->bytes.empty() && (section->bytes.front() < mods::kOldestDescriptionVersion || section->bytes.front() > mods::kDescriptionVersion))
        return fail<mods::ModDescription>("mod list version " + std::to_string(section->bytes.front()) + ", this build reads versions "
            + std::to_string(mods::kOldestDescriptionVersion) + " to " + std::to_string(mods::kDescriptionVersion), {}, diagnostic_codes::version);
    auto description = mods::decode_description(section->bytes);
    if (!description) return fail<mods::ModDescription>("malformed mod-list section");
    return core::Result<mods::ModDescription>::success(std::move(*description));
}
core::Result<Checkpoint> capture_save_sections(const campaign::GameSession& session, const Identities& build,
    std::span<const std::uint8_t> hints, const mods::ModDescription& description,
    std::span<gc::ReplayCommandWindow> queued) {
    if (hints.size() > max_bytes) return fail<Checkpoint>("presentation hints exceed the byte limit", {}, diagnostic_codes::resource_limit);
    auto captured = capture(session, build, description, {}, queued);
    if (!captured) return captured;
    if (!hints.empty()) captured.value().sections.push_back({static_cast<std::uint16_t>(SectionId::presentation_hints), 1, false, Bytes(hints.begin(), hints.end())});
    return captured;
}
core::Result<Bytes> save_game_checkpoint(const campaign::GameSession& session, const Identities& build,
    std::span<const std::uint8_t> hints, const mods::ModDescription& description) {
    auto saved = capture_save_sections(session, build, hints, description);
    if (!saved) return core::Result<Bytes>::failure(saved.error());
    return write_checkpoint(saved.value());
}
// The agreed capture: the container, its bytes and the proof digests come from one pass. The digests are the ones the resume
// section binds (the same values inspect_game_resume would read back from the bytes), so the capturing peer neither parses its
// own save nor recomputes the commitment, and the boundary is kept so the commit does not rebuild it.
core::Result<GameCapture> capture_game_agreement(const campaign::GameSession& session, const Identities& build) {
    GameCapture out; ResumeDigests digests;
    auto captured = capture(session, build, {}, CaptureProbe{&out.timings, &out.frontier, &digests});
    if (!captured) return core::Result<GameCapture>::failure(captured.error());
    out.container = std::move(captured).value();
    const auto written_from = std::chrono::steady_clock::now();
    auto bytes = write_checkpoint(out.container);
    if (!bytes) return core::Result<GameCapture>::failure(bytes.error());
    out.timings.write_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - written_from).count());
    out.timings.total_us += out.timings.write_us;
    out.bytes = std::move(bytes).value();
    out.timings.bytes = out.bytes.size();
    out.capture_commitment = digests.capture_commitment; out.monitor_digest = digests.monitor;
    out.state_digest = digests.state; out.frontier_digest = digests.frontier;
    return core::Result<GameCapture>::success(std::move(out));
}

namespace {

core::Result<void> validate_checkpoint_sections(const Checkpoint& saved, const Identities& build,
    const GameLoadOptions& options, std::string_view path) {
    if (saved.header.identities.mod_list != Digest{} || build.mod_list != Digest{})
        return fail<void>("reserved mod-list identity must be zero", path, diagnostic_codes::invalid_save);
    // #10814: before the identities, which an older save usually differs in too: the version is the reason to name.
    if ((saved.header.flags & flag_galaxy) != 0)
        if (auto version = check_galaxy_save_version(saved, path); !version) return version;
    if (auto identity = check_identities(saved.header, build, path); !identity) return core::Result<void>::failure(identity.error());
    if (!(saved.header.flags & flag_galaxy)) return fail<void>("not a galaxy checkpoint", path);
    if (saved.header.completed_tick > options.max_restore_ticks || saved.header.completed_tick > gc::galactic_max_ticks)
        return fail<void>("restore tick budget exceeded", path, diagnostic_codes::resource_limit);
    for (const auto id : {SectionId::session, SectionId::seats, SectionId::players, SectionId::planets,
        SectionId::fleets, SectionId::production, SectionId::conflicts, SectionId::victory, SectionId::scripts,
        SectionId::galactic_abilities, SectionId::campaign_scoring, SectionId::galactic_owner, SectionId::offer_pool}) {
        const auto* section = saved.find(id);
        if (!section || !section->required) return fail<void>("missing required section " + std::string(section_name(static_cast<std::uint16_t>(id))), path);
        if (section->version != galaxy_section_version)
            return fail<void>("unsupported galaxy section version " + std::to_string(section->version) + " (this build reads "
                + std::to_string(galaxy_section_version) + ")", path, diagnostic_codes::version);
    }
    if (auto description = inspect_game_mods(saved); !description) return core::Result<void>::failure(description.error());
    auto resume = inspect_game_resume(saved);
    if (!resume) return core::Result<void>::failure(resume.error());
    return core::Result<void>::success();
}

core::Result<void> decode_checkpoint_return_result(detail::Reader& returned, const auto& has_result,
    std::optional<campaign::ConflictRecord>& latest_context,
    std::optional<campaign::BattleResult>& latest_result, std::string_view path, HistoryRecovery* recovery = nullptr) {
    if (has_result == 1) {
        const auto replaced_before = recovery ? recovery->battles.size() : std::size_t{};
        auto decoded_context = decode_conflict(blob(returned), path, recovery);
        if (!decoded_context) return core::Result<void>::failure(decoded_context.error());
        auto decoded_result = decode_result(blob(returned), path);
        if (!decoded_result) return core::Result<void>::failure(decoded_result.error());
        if (recovery && recovery->battles.size() != replaced_before) recovery->result_dropped = true; // the summary is not carried
        else {
            latest_context = std::move(decoded_context).value(); latest_result = std::move(decoded_result).value();
            if (latest_context->id != latest_result->conflict) return fail<void>("tactical result context differs", path);
        }
    }
    if (has_result > 1 || returned.failed() || returned.remaining()) return fail<void>("malformed tactical return section", path);
    return core::Result<void>::success();
}

core::Result<void> decode_checkpoint_child(const auto* child_state, const auto* child_section, auto& child_save,
    const Checkpoint& saved, std::optional<ChildLog>& child_log,
    std::optional<campaign::ConflictRecord>& active_conflict, std::string_view path) {
    if (!child_state->required || !child_section->required || child_state->version != child_state_section_version
        || child_section->version != child_log_section_version) return fail<void>("unsupported or optional child section", path);
    auto log = decode_child_log(child_section->bytes, path);
    if (!log) return core::Result<void>::failure(log.error());
    auto conflict = decode_conflict(log.value().conflict_record, path);
    if (!conflict) return core::Result<void>::failure(conflict.error());
    if (log.value().completed_tick != child_save.value()->scripts.completed_tick
        || log.value().completed_tick > saved.header.completed_tick)
        return fail<void>("child log and host clocks differ", path);
    child_save.value()->state = child_state->bytes;
    child_log = std::move(log).value(); active_conflict = std::move(conflict).value();
    return core::Result<void>::success();
}

core::Result<void> decode_checkpoint_fixups(detail::Reader& context, campaign::GameRecording& recording, std::string_view path) {
    const auto vote_timeout = context.u8();
    if (vote_timeout > 1) return fail<void>("invalid multiplayer vote timeout flag", path);
    if (vote_timeout) {
        const auto ticks = context.u64();
        if (ticks >= gc::galactic_max_ticks) return fail<void>("invalid multiplayer vote timeout", path);
        recording.multiplayer_vote_timeout = ticks;
    }
    const auto fixups = context.u32();
    if (fixups > gc::galactic_max_commands || fixups > context.remaining() / 35) return fail<void>("section session: invalid prologue count", path);
    for (std::uint32_t i = 0; i < fixups; ++i) {
        gc::GameCommand command; command.key.tick = context.u64(); command.key.seat = sim::SeatId{context.u32()}; command.key.sequence = context.u64();
        const auto payload = blob(context);
        auto decoded = gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::post_load_fixup, Bytes(payload.begin(), payload.end()));
        if (!decoded) return fail<void>("section session: malformed load command", path);
        command.payload = *decoded; recording.load_fixups.push_back(std::move(command));
    }
    return core::Result<void>::success();
}

core::Result<void> decode_checkpoint_timelines(detail::Reader& context, campaign::ModeTimelineState& timelines,
    const auto& completed, const Checkpoint& saved, campaign::GameRecording& recording,
    const auto& strategic, const auto& tactical, std::string_view path) {
    const auto galaxy_timeline = context.u32(); const auto historical = context.u8();
    if (galaxy_timeline > std::numeric_limits<std::int32_t>::max() || historical > 1) return fail<void>("invalid saved timeline", path);
    timelines.galaxy = static_cast<std::int32_t>(galaxy_timeline);
    if (historical) {
        const auto conflict = context.u64(); const auto tick = context.u64(); const auto value = context.u32();
        if (value > std::numeric_limits<std::int32_t>::max()) return fail<void>("invalid historical timeline", path);
        timelines.historical_child = campaign::ModeTimelineSnapshot{{campaign::SessionMode::battle, conflict}, tick, static_cast<std::int32_t>(value)};
    }
    if (!context.failed() && context.remaining() != 0) {
        // The tail of seats admitted into a loaded save (#7869): rows after the fixup list, merged back by tick.
        const auto admitted = context.u32();
        if (admitted == 0 || admitted > 3 * gc::galactic_max_human_seats || admitted > context.remaining() / 30) // a rejoin row is the smallest: 30 bytes
            return fail<void>("section session: invalid admitted-seat count", path);
        for (std::uint32_t i = 0; i < admitted; ++i) {
            gc::GameCommand command; command.key.tick = context.u64(); command.key.seat = sim::SeatId{context.u32()}; command.key.sequence = context.u64();
            const auto opcode = context.u16();
            const auto payload = blob(context);
            if (opcode != gc::session_opcodes::seat_admit && opcode != gc::session_opcodes::seat_rejoin
                && opcode != gc::session_opcodes::seat_leave)
                return fail<void>("section session: unknown seat prologue", path);
            auto decoded = gc::decode_payload(gc::CommandLayer::session, opcode, Bytes(payload.begin(), payload.end()));
            if (!decoded) return fail<void>("section session: malformed admitted seat", path);
            command.payload = *decoded; recording.load_fixups.push_back(std::move(command));
        }
        std::stable_sort(recording.load_fixups.begin(), recording.load_fixups.end(),
            [](const auto& a, const auto& b) { return a.key.tick < b.key.tick; });
    }
    if (context.failed() || context.remaining() != 0 || completed != saved.header.completed_tick
        || completed > recording.commands.final_tick_count || strategic == 0 || tactical == 0
        || strategic > static_cast<std::uint64_t>(gc::max_speed_factor_raw) || tactical > static_cast<std::uint64_t>(gc::max_speed_factor_raw))
        return fail<void>("section session: inconsistent clocks or frontier", path, diagnostic_codes::inconsistent);
    return core::Result<void>::success();
}

// The history entries and the opt-in admission tail of a conflicts section, appended to the recording.
core::Result<void> decode_conflicts_section(std::span<const std::uint8_t> bytes, campaign::GameRecording& recording,
    std::string_view path, HistoryRecovery* recovery) {
    detail::Reader conflicts(bytes);
    const auto count = conflicts.u32();
    if (count > gc::galactic_max_objects || count > conflicts.remaining() / 16) return fail<void>("section conflicts: invalid count", path);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto tick = conflicts.u64(); auto conflict = decode_conflict(blob(conflicts), path, recovery);
        if (!conflict) return core::Result<void>::failure(conflict.error());
        recording.conflicts.push_back({tick, std::move(conflict).value()});
    }
    if (!conflicts.failed() && conflicts.remaining()) {
        const auto admissions = conflicts.u32();
        recording.conflict_services = true;
        if (admissions > gc::galactic_max_objects || admissions > conflicts.remaining() / 19)
            return fail<void>("section conflicts: invalid admission count", path);
        for (std::uint32_t i = 0; i < admissions; ++i) {
            campaign::RecordedAdmission entry; entry.entry_tick = conflicts.u64();
            auto conflict = decode_conflict(blob(conflicts), path, recovery);
            if (!conflict) return core::Result<void>::failure(conflict.error());
            entry.conflict = std::move(conflict).value();
            const auto route = conflicts.u8(), forced = conflicts.u8(), overrun = conflicts.u8();
            if (route > static_cast<std::uint8_t>(campaign::ConflictRoute::tactical) || forced > 1
                || overrun > static_cast<std::uint8_t>(campaign::OverrunLoser::invader))
                return fail<void>("section conflicts: invalid admission policy", path);
            entry.arbitration = {static_cast<campaign::ConflictRoute>(route), forced != 0, static_cast<campaign::OverrunLoser>(overrun)};
            recording.admissions.push_back(std::move(entry));
        }
    }
    if (conflicts.failed() || conflicts.remaining() != 0) return fail<void>("section conflicts: malformed", path);
    return core::Result<void>::success();
}

core::Result<void> validate_checkpoint_recording(const Checkpoint& saved, campaign::GameRecording& recording, auto& active_conflict,
    const auto& completed, auto& child_log, const auto& replay_bytes, gc::OfferPool& pool,
    const Identities& build, campaign::HistoryBoundary& boundary, std::string_view path, HistoryRecovery* recovery = nullptr) {
    if (recording.base.at.tick > completed)
        return fail<void>("section session: history base is after the saved tick", path, diagnostic_codes::inconsistent);
    if (auto decoded = decode_conflicts_section(saved.find(SectionId::conflicts)->bytes, recording, path, recovery); !decoded)
        return decoded;
    if (recovery && !recovery->battles.empty()) {
        auto expected = encode_conflicts_section(recording);
        if (!expected) return core::Result<void>::failure(expected.error());
        recovery->conflicts_section = std::move(expected).value();
    }
    if (active_conflict && std::none_of(recording.conflicts.begin(), recording.conflicts.end(), [&](const auto& entry) {
        // WGS-P09: roles/departures evolve only the effective mapping; history keeps
        // the original entry for replay. Readiness and save-only barriers advance only the parent clock.
        // Final recapture below still compares every effective seat and exact saved section.
        auto initial = *active_conflict;
        const bool roles = recording.commands.setup.seat_control.has_value();
        if (roles) {
            initial.seats = entry.conflict.seats;
            // ADR-020: tick-zero roles also evolve the effective controller roster
            // and mobile seat assignments. All other setup/unit facts stay immutable;
            // child restoration validates the saved policy and exact sections below.
            if (initial.tactical.controllers && entry.conflict.tactical.controllers) {
                initial.tactical.controllers = entry.conflict.tactical.controllers;
                if (initial.tactical.units.size() == entry.conflict.tactical.units.size())
                    for (std::size_t i = 0; i < initial.tactical.units.size(); ++i)
                        initial.tactical.units[i].controller_seat = entry.conflict.tactical.units[i].controller_seat;
            }
        }
        if (entry.conflict != initial || entry.entry_tick >= completed) return false;
        const auto elapsed = completed - entry.entry_tick - 1;
        // Agreed multiplayer pauses advance the parent frontier while holding the child clock.
        // Exact saved sections are still checked after direct owner restoration below.
        const auto& setup = recording.commands.setup;
        // Match GalacticSession::multiplayer() before constructing the restored world.
        const bool multiplayer = setup.uses_network_transport();
        if (roles || multiplayer) return elapsed >= child_log->completed_tick;
        // Save barriers before the history base left with their history (#4058): only the upper bound is checkable.
        if (entry.entry_tick < recording.base.at.tick) return elapsed >= child_log->completed_tick;
        std::uint64_t save_barriers{};
        const auto& commands = recording.commands.commands;
        for (auto first = commands.begin(); first != commands.end();) {
            const auto tick = first->key.tick;
            auto last = std::find_if(first, commands.end(), [tick](const auto& command) { return command.key.tick != tick; });
            if (tick > entry.entry_tick && tick < completed && std::all_of(first, last, [](const auto& command) {
                return std::holds_alternative<gc::SaveRequest>(command.payload);
            })) ++save_barriers;
            first = last;
        }
        return elapsed >= save_barriers && elapsed - save_barriers == child_log->completed_tick;
    })) return fail<void>("active child disagrees with conflict history", path);
    // Validate canonical replay and header references before expensive reconstruction.
    // The saved recording must be the canonical pooled form: every table at the index the pool holds it.
    auto canonical = gc::write_replay(recording.commands, &pool);
    if (!canonical || !std::equal(replay_bytes.begin(), replay_bytes.end(), canonical.value().begin(), canonical.value().end())
        || recording.commands.setup.seed != saved.header.seed || recording.commands.setup.content_identity != build.content
        || recording.commands.setup.campaign_identity != build.campaign)
        return fail<void>("section session: inconsistent replay identity", path, diagnostic_codes::inconsistent);
    // The history digest chains the standalone recording bytes (see capture()).
    auto standalone = gc::write_replay(recording.commands);
    if (!standalone) return core::Result<void>::failure(standalone.error());
    auto sealed = campaign::history_frontier_of(recording, standalone.value(), completed);
    if (!sealed) return core::Result<void>::failure(sealed.error());
    InputFrontier frontier{};
    if (const auto& key = sealed.value().last_key) frontier = {key->tick, key->seat.value, key->sequence, sealed.value().digest};
    if (frontier != saved.header.frontier || ((saved.header.flags & flag_frontier) != 0) != sealed.value().last_key.has_value())
        return fail<void>("section session: inconsistent sealed input frontier", path, diagnostic_codes::inconsistent);
    boundary = std::move(sealed).value();
    return core::Result<void>::success();
}

core::Result<void> prepare_checkpoint_runtime(const GameLoadOptions& options, auto& prepared_runtime, std::string_view path) {
    auto prepared = options.prepare_galactic();
    if (!prepared) return core::Result<void>::failure(prepared.error());
    if (!prepared.value().configure_native_ai
        && (!prepared.value().object_scheduler || !prepared.value().configure_world_scripts))
        return fail<void>("prepared galactic runtime has no native or world-script installer", path);
    if (static_cast<bool>(prepared.value().child_scripts) != static_cast<bool>(prepared.value().configure_child))
        return fail<void>("prepared galactic runtime has an incomplete child script pair", path);
    prepared_runtime.emplace(std::move(prepared).value());
    return core::Result<void>::success();
}

core::Result<void> bind_checkpoint_services(campaign::GameSession& session, const GameLoadOptions& options,
    auto& prepared_runtime, const bool direct) {
    if (!direct) session.begin_native_reconstruction();
    session.set_result_applier(options.apply_result); session.set_child_configurator(options.configure_child);
    session.set_auto_resolve_outcome_services(options.auto_resolve_outcomes);
    session.set_auto_resolver(options.auto_resolve);
    // A recording may already have installed the canonical MP policy. An absent
    // legacy callback must not erase it before the saved vote owner is imported.
    if (options.vote_progress) session.set_vote_progress(options.vote_progress);
    session.set_conflict_gate(options.conflict_gate);
    if (options.conflict_service) session.set_conflict_service(options.conflict_service, options.content, options.scripts, options.script_requirement);
    if (options.configure_session) {
        auto configured = options.configure_session(session);
        if (!configured) return core::Result<void>::failure(configured.error());
    }
    if (prepared_runtime && prepared_runtime->child_parent_queries) {
        auto bound = session.add_conflict_parent_queries(campaign::BattleLayer::space, prepared_runtime->child_parent_queries);
        if (!bound) return core::Result<void>::failure(bound.error());
    }
    if (prepared_runtime && prepared_runtime->child_scripts) {
        auto configured = session.set_child_script_services(campaign::BattleLayer::space, prepared_runtime->child_scripts, prepared_runtime->configure_child);
        if (!configured) return core::Result<void>::failure(configured.error());
    }
    return core::Result<void>::success();
}

core::Result<void> restore_checkpoint_frontier(campaign::GameSession& session, const Checkpoint& saved, const bool direct,
    const auto& completed, auto& active_conflict, auto& child_save, auto& child_log,
    const sim::PartitionExecutor& executor, std::uint64_t& resimulated,
    bool& child_restored, gc::OfferPool& pool, std::string_view path) {
    if (direct) {
        auto restored = session.load_checkpoint_state(saved.find(SectionId::galactic_owner)->bytes, &pool);
        if (!restored) return fail<void>("direct owner restoration failed: " + restored.error().message, path, diagnostic_codes::restore_failed);
        if (session.completed_tick() != completed) return fail<void>("direct owner clock differs", path);
    } else {
    while (session.completed_tick() < completed) {
        if (active_conflict && session.conflict() && session.conflict()->id == active_conflict->id) {
            auto restored = session.restore_battle_checkpoint(*child_save.value(), child_log->log, completed, executor);
            if (!restored) return fail<void>("child restoration failed: " + restored.error().message, path, diagnostic_codes::restore_failed);
            child_restored = true;
            break;
        }
        auto stepped = session.step(executor);
        if (!stepped) return fail<void>("recording reconstruction failed: " + stepped.error().message, path, diagnostic_codes::restore_failed);
        ++resimulated;
    }
    // A save at the activation barrier has a zero-tick child and still needs its host/state.
    if (active_conflict && child_log->completed_tick == 0 && !child_restored) {
        auto restored = session.restore_battle_checkpoint(*child_save.value(), child_log->log, completed, executor);
        if (!restored) return fail<void>("child restoration failed: " + restored.error().message, path, diagnostic_codes::restore_failed);
    }
    if (auto finished = session.finish_native_reconstruction(executor); !finished)
        return fail<void>("native effect reconstruction failed: " + finished.error().message, path, diagnostic_codes::restore_failed);
    // A player-load prologue at the saved barrier has already run and must not run twice.
    if (auto prologue = session.apply_restore_prologue(); !prologue) return core::Result<void>::failure(prologue.error());
    }
    return core::Result<void>::success();
}

core::Result<void> restore_checkpoint_scripts(campaign::GameSession& session, auto& script_save, auto& prepared_runtime,
    const GameLoadOptions& options, auto& prepared_native) {
    if (script_save.value()) {
        auto schedulers = [&]() -> core::Result<GameLoadOptions::GalacticSchedulers> {
            if (!prepared_runtime) return options.galactic_scripts();
            prepared_native = std::move(prepared_runtime->configure_native_ai);
            return core::Result<GameLoadOptions::GalacticSchedulers>::success(std::move(prepared_runtime->schedulers));
        }();
        if (!schedulers) return core::Result<void>::failure(schedulers.error());
        auto installed = session.install_galactic_scripts(std::move(schedulers.value().first), std::move(schedulers.value().second),
            script_save.value(), prepared_runtime ? std::move(prepared_runtime->object_scheduler) : std::nullopt);
        if (!installed) return core::Result<void>::failure(installed.error());
        if (options.configure_galactic) {
            auto configured = options.configure_galactic(*session.galactic_scripts());
            if (!configured) return core::Result<void>::failure(configured.error());
        }
    }
    return core::Result<void>::success();
}

core::Result<void> restore_checkpoint_publication(campaign::GameSession& session, const auto& return_state_bytes,
    auto& latest_context, auto& latest_result, const Checkpoint& saved,
    const bool direct, campaign::ModeTimelineState& timelines, std::string_view path) {
    if (auto restored = session.restore_return_state(return_state_bytes); !restored)
        return core::Result<void>::failure(restored.error());
    if (latest_result) {
        auto restored = session.restore_latest_tactical_result(std::move(*latest_context), std::move(*latest_result));
        if (!restored) return core::Result<void>::failure(restored.error());
    }
    else session.clear_latest_tactical_result();
    // WGA-256: access is restored before any derived AI route/connectivity owner.
    detail::Reader access_reader(saved.find(SectionId::planets)->bytes);
    (void)blob(access_reader); (void)blob(access_reader);
    if (session.galaxy().graph()) (void)blob(access_reader);
    if (session.galaxy().setup().control) (void)blob(access_reader);
    if (session.galaxy().setup().observer) (void)blob(access_reader);
    if (session.galaxy().setup().economy_corruption) (void)blob(access_reader);
    (void)blob(access_reader); // native invasion queue precedes the access component
    const auto access_bytes = blob(access_reader);
    if (access_reader.failed() || access_reader.remaining())
        return fail<void>("malformed planet access boundary", path);
    if (!direct && session.galaxy().snapshot()->planet_access()) {
        auto restored = session.restore_planet_access(access_bytes);
        if (!restored) return core::Result<void>::failure(restored.error());
    } else if (!session.galaxy().snapshot()->planet_access() && !access_bytes.empty()) return fail<void>("unexpected planet access owner", path);
    if (!direct) if (auto restored = session.restore_timeline(timelines); !restored)
        return core::Result<void>::failure(restored.error());
    // WGA-56/139: fixup only after world/child/Lua/return identities exist. No
    // native engine is initialized or serviced while reconstructing the log.
    if (!direct && session.galaxy().setup().census) {
        detail::Reader production(saved.find(SectionId::production)->bytes);
        (void)blob(production);
        const auto census = blob(production);
        if (production.failed()) return fail<void>("malformed saved actor census", path);
        if (auto restored = session.restore_actor_representations(census); !restored)
            return core::Result<void>::failure(restored.error());
    }
    return core::Result<void>::success();
}

// The native AI section is a set of named components; say which of them differ, and where, so a refusal is actionable.
std::string native_ai_difference(const Bytes& saved_bytes, const Bytes& actual_bytes) {
    auto saved = campaign::decode_galactic_ai_save(saved_bytes);
    auto actual = campaign::decode_galactic_ai_save(actual_bytes);
    if (!saved || !actual || !saved.value().state || !actual.value().state) return {};
    std::string out;
    std::set<std::string, std::less<>> names;
    for (const auto& [name, bytes] : saved.value().state->components) names.insert(name);
    for (const auto& [name, bytes] : actual.value().state->components) names.insert(name);
    for (const auto& name : names) {
        const auto left = saved.value().state->components.find(name), right = actual.value().state->components.find(name);
        if (left == saved.value().state->components.end() || right == actual.value().state->components.end()) { out += " component " + name + " only on one side"; continue; }
        if (left->second == right->second) continue;
        std::size_t at{};
        while (at < left->second.size() && at < right->second.size() && left->second[at] == right->second[at]) ++at;
        out += " component " + name + "@" + std::to_string(at) + " (" + std::to_string(left->second.size()) + "/" + std::to_string(right->second.size()) + ")";
        // A difference in a component's head (names and identities, no state): show both heads as text, printable bytes only.
        if (at < 160) {
            const auto head = [&](const std::vector<std::uint8_t>& bytes) {
                std::string text;
                for (std::size_t index = 0; index < bytes.size() && index < 600; ++index)
                    text += bytes[index] >= 32 && bytes[index] < 127 ? static_cast<char>(bytes[index]) : '.';
                return text;
            };
            out += " [saved head: " + head(left->second) + "] [restored head: " + head(right->second) + "]";
        }
    }
    return out;
}

// #8946: a save made with another list of script bindings was restored by binding name, so its Lua graphs carry other binding
// numbers and every hash that covers them differs from the saved one. Everything else must still be exactly the saved bytes:
// the session section may differ only in its state hash (bytes 8..40, which must be the restored session's), the scripts
// section only in what the proved script hosts and their digest hold, and the resume section only in the digests derived from
// them (capture commitment, state digest, monitor digest). The script hosts were already proved equal to their saved bytes
// except for the binding numbers when they were restored.
bool rebased_session_matches(const Section& saved_section, const Section& actual, const Digest& hash) {
    if (saved_section.bytes.size() != actual.bytes.size() || saved_section.bytes.size() < 40) return false;
    if (!std::equal(hash.begin(), hash.end(), actual.bytes.begin() + 8)) return false;
    return std::equal(saved_section.bytes.begin(), saved_section.bytes.begin() + 8, actual.bytes.begin())
        && std::equal(saved_section.bytes.begin() + 40, saved_section.bytes.end(), actual.bytes.begin() + 40);
}
// The resume section keeps its roster, clocks, frontier and network state; `commitment` masks bytes 32..64 (the capture
// commitment, which covers rewritten sections) and `digests` the state digest (64..96) and the monitor digest (128..160).
bool resume_section_matches(const Section& saved_section, const Section& actual, const bool commitment, const bool digests) {
    if (saved_section.id != actual.id || saved_section.version != actual.version || saved_section.required != actual.required) return false;
    if (saved_section.bytes.size() != actual.bytes.size() || saved_section.bytes.size() < 160) return false;
    for (std::size_t at = 0; at < saved_section.bytes.size(); ++at) {
        const bool masked = (commitment && at >= 32 && at < 64) || (digests && ((at >= 64 && at < 96) || (at >= 128 && at < 160)));
        if (!masked && saved_section.bytes[at] != actual.bytes[at]) return false;
    }
    return true;
}
bool rebased_scripts_match(const Section& saved_section, const Section& actual) {
    if (saved_section.id != actual.id || saved_section.version != actual.version || saved_section.required != actual.required) return false;
    std::size_t saved_length{}, actual_length{};
    auto want = decode_scripts(saved_section.bytes, {}, saved_length);
    auto got = decode_scripts(actual.bytes, {}, actual_length);
    if (!want || !got || !want.value() || !got.value()) return false;
    auto expected = *want.value();
    expected.scripts_sha256 = got.value()->scripts_sha256;
    expected.ai = got.value()->ai; expected.story = got.value()->story; expected.objects = got.value()->objects;
    auto encoded = encode_scripts(std::optional<auth::GalacticScriptSave>(std::move(expected)));
    if (!encoded) return false;
    Bytes bytes = std::move(encoded).value();
    bytes.insert(bytes.end(), saved_section.bytes.begin() + static_cast<std::ptrdiff_t>(saved_length), saved_section.bytes.end());
    return bytes == actual.bytes;
}

// The note for one script host: how many bindings each side has, the running bindings the save lacked and the ones whose number moved.
core::LoadNote binding_upgrade_note(const auth::GalacticBindingUpgrade& host) {
    constexpr std::size_t listed = 12;
    const auto& upgrade = host.upgrade;
    const auto list = [&](const std::vector<std::string>& names) {
        std::string text;
        for (std::size_t index = 0; index < names.size() && index < listed; ++index) text += (index ? ", " : "") + names[index];
        if (names.size() > listed) text += ", and " + std::to_string(names.size() - listed) + " more";
        return text.empty() ? std::string("none") : text;
    };
    std::vector<std::string> added, moved;
    for (std::size_t running = 0; running < upgrade.inverse.size(); ++running) {
        if (upgrade.inverse[running] == std::numeric_limits<std::uint32_t>::max()) added.push_back(upgrade.running_names[running]);
        else if (upgrade.inverse[running] != running) moved.push_back(upgrade.running_names[running]);
    }
    core::LoadNote note;
    note.code = "EAWR-LOAD-SCRIPT-BINDINGS";
    note.object = host.host;
    note.message = "This save lists " + std::to_string(upgrade.saved_names.size()) + " script bindings and this game has "
        + std::to_string(upgrade.running_names.size()) + "; the " + host.host + " scripts were matched by binding name. New in this game: "
        + list(added) + ". Moved to another number: " + list(moved) + ".";
    return note;
}

// The note for a restore whose saved goal state names its content groups differently (the content digest, which decides, is equal):
// the groups only this build lists, and the ones both list with another digest.
core::LoadNote goal_identity_note(const campaign::GalacticAiGoalIdentityDetail& words) {
    const auto parse = [](const std::string& text) {
        std::map<std::string, std::string> groups;
        std::size_t at = 0;
        while (at < text.size()) {
            auto end = text.find(' ', at); if (end == std::string::npos) end = text.size();
            const auto item = text.substr(at, end - at); const auto equals = item.find('=');
            if (equals != std::string::npos) groups[item.substr(0, equals)] = item.substr(equals + 1);
            at = end + 1;
        }
        return groups;
    };
    const auto before = parse(words.saved), now = parse(words.current);
    std::string added, changed, removed;
    for (const auto& [name, digest] : now) {
        const auto found = before.find(name);
        if (found == before.end()) added += (added.empty() ? "" : ", ") + name;
        else if (found->second != digest) changed += (changed.empty() ? "" : ", ") + name;
    }
    for (const auto& [name, digest] : before) { static_cast<void>(digest); if (!now.contains(name)) removed += (removed.empty() ? "" : ", ") + name; }
    core::LoadNote note;
    note.code = "EAWR-LOAD-GOAL-GROUPS";
    note.object = "galactic-goals";
    note.message = "The saved AI goal state lists the content groups of its identity differently from this game (the content identity itself is the same, so the save loads). New in this game: "
        + (added.empty() ? std::string("none") : added) + ". Listed with another digest: " + (changed.empty() ? std::string("none") : changed)
        + ". Only in the save: " + (removed.empty() ? std::string("none") : removed) + ".";
    return note;
}

core::Result<void> validate_checkpoint_reconstruction(campaign::GameSession& session, const auto& expected_hash, const auto& strategic,
    const auto& tactical, const Checkpoint& saved, const Identities& build,
    const bool direct, std::string_view path, const HistoryRecovery* recovery = nullptr, const bool rebased = false,
    std::vector<core::LoadNote>* notes = nullptr) {
    Digest actual{}; (void)detail::from_hex(session.state_sha256(), actual);
    // A restore by script binding name hashes differently from the saved game; its hash must still equal the saved one in the view
    // the older build had (saved binding list and numbers), so no other part of the saved state can have changed.
    Digest saved_view = actual;
    if (rebased) {
        auto* hosts = session.galactic_scripts();
        hosts->set_pre_upgrade_view(true);
        (void)detail::from_hex(session.state_sha256(), saved_view);
        hosts->set_pre_upgrade_view(false);
    }
    if (saved_view != expected_hash || session.galaxy().clock().strategic_speed.raw() != static_cast<std::int64_t>(strategic)
        || session.galaxy().clock().tactical_speed.raw() != static_cast<std::int64_t>(tactical)) {
        // Name the sections whose canonical bytes differ so a hash mismatch is actionable.
        std::string detail_text;
        if (auto probe = capture(session, build, *mods::decode_description(saved.find(SectionId::mod_list)->bytes))) {
            for (const auto& section : saved.sections) {
                const auto* other = probe.value().find(static_cast<SectionId>(section.id));
                if (!other || *other == section) continue;
                std::size_t at = 0;
                while (at < other->bytes.size() && at < section.bytes.size() && other->bytes[at] == section.bytes[at]) ++at;
                detail_text += " " + std::string(section_name(section.id)) + "@" + std::to_string(at) + "("
                    + std::to_string(section.bytes.size()) + "/" + std::to_string(other->bytes.size()) + ")";
            }
        }
        // The restored session's hash inputs, named: the saved side has only the combined digest, so the message carries the
        // restored components next to the saved total; a test compares them with hash_components() taken at save time.
        detail_text += " restored{" + session.hash_components() + " }; saved total=" + detail::hex(expected_hash).substr(0, 12);
        return fail<void>("reconstructed game state differs" + (detail_text.empty() ? std::string{} : ";" + detail_text),
            path, diagnostic_codes::restore_failed);
    }
    auto recaptured = capture(session, build, *mods::decode_description(saved.find(SectionId::mod_list)->bytes));
    if (!recaptured) return core::Result<void>::failure(recaptured.error());
    if (recaptured.value().header != saved.header) return fail<void>("reconstructed header differs", path, diagnostic_codes::inconsistent);
    // A recovery replaced some battle records. Everything must still be exactly the saved bytes except: the replaced records
    // in the conflicts section (compared against the saved records re-encoded with their empty setups), the latest battle
    // summary when it was dropped (compared against the saved return state without it) and the capture commitment in the
    // resume section (bytes 32..64, which covers the rewritten sections).
    const bool replaced = recovery && !recovery->battles.empty();
    // The recaptured conflicts section must read as an ordinary one (every setup valid, canonical) and equal the saved one
    // once the replaced records' setups are set aside on both sides.
    const auto recovered_conflicts_match = [&](const Bytes& actual) {
        campaign::GameRecording got;
        if (!decode_conflicts_section(actual, got, path, nullptr)) return false;
        for (auto& entry : got.conflicts) if (recovery->battles.contains(entry.conflict.id)) entry.conflict.tactical = {};
        for (auto& entry : got.admissions) if (recovery->battles.contains(entry.conflict.id)) entry.conflict.tactical = {};
        got.conflict_services = got.conflict_services || !got.admissions.empty();
        auto normalized = encode_conflicts_section(got);
        return normalized && normalized.value() == recovery->conflicts_section;
    };
    const auto recovered_section_matches = [&](const Section& saved_section, const Section& actual) {
        if (saved_section.id != actual.id || saved_section.version != actual.version || saved_section.required != actual.required) return false;
        if (saved_section.id == static_cast<std::uint16_t>(SectionId::conflicts)) return recovered_conflicts_match(actual.bytes);
        if (saved_section.id == static_cast<std::uint16_t>(SectionId::tactical_return) && recovery->result_dropped) {
            detail::Reader state(saved_section.bytes);
            const auto size = blob(state).size();
            if (state.failed()) return false;
            Bytes expected(saved_section.bytes.begin(), saved_section.bytes.begin() + static_cast<std::ptrdiff_t>(8 + size));
            expected.push_back(0); // no latest summary
            return actual.bytes == expected;
        }
        if (saved_section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume)) {
            if (rebased) return resume_section_matches(saved_section, actual, true, true);
            if (saved_section.bytes.size() != actual.bytes.size() || saved_section.bytes.size() < 64) return false;
            return std::equal(saved_section.bytes.begin(), saved_section.bytes.begin() + 32, actual.bytes.begin())
                && std::equal(saved_section.bytes.begin() + 64, saved_section.bytes.end(), actual.bytes.begin() + 64);
        }
        return actual == saved_section;
    };
    // #8952: a restore that dropped retained AI state the world no longer holds (noted to the player as EAWR-LOAD-1241) changes
    // exactly that state. The AI section is then compared against the saved one with the same drop applied; it is never skipped:
    // any other difference, or a drop the saved bytes do not contain, still refuses.
    const auto adjusted_ai = session.restored_galactic_ai_components();
    const auto ai_with_documented_drop = [&](const Section& saved_section) -> core::Result<Section> {
        auto decoded = campaign::decode_galactic_ai_save(saved_section.bytes);
        if (!decoded) return core::Result<Section>::failure(decoded.error());
        auto& state = decoded.value().state;
        if (!state) return fail<Section>("the restore reports a native AI change but the saved game has no native AI state", path, diagnostic_codes::inconsistent);
        for (const auto& [name, bytes] : adjusted_ai) {
            const auto found = state->components.find(name);
            if (found == state->components.end())
                return fail<Section>("the restore reports a change to native AI component " + name + ", which the saved game does not hold", path, diagnostic_codes::inconsistent);
            found->second = bytes;
        }
        auto encoded = campaign::encode_galactic_ai_save(decoded.value());
        if (!encoded) return core::Result<Section>::failure(encoded.error());
        Section out = saved_section;
        out.bytes = std::move(encoded).value();
        return core::Result<Section>::success(std::move(out));
    };
    // The multiplayer-resume section commits (bytes 32..64) to every other section's bytes, so it follows the AI section's change:
    // its expected value carries the commitment of the saved sections with the same drop applied. Nothing else of it changes.
    std::optional<Section> dropped_ai, dropped_resume;
    if (!adjusted_ai.empty()) {
        const auto* saved_ai = saved.find(SectionId::galactic_ai);
        if (!saved_ai) return fail<void>("the restore reports a native AI change but the saved game has no native AI section", path, diagnostic_codes::inconsistent);
        auto built = ai_with_documented_drop(*saved_ai);
        if (!built) return core::Result<void>::failure(built.error());
        dropped_ai = std::move(built).value();
        if (const auto* saved_resume = saved.find(SectionId::multiplayer_resume)) {
            if (saved_resume->bytes.size() < 64) return fail<void>("multiplayer-resume section is too short", path, diagnostic_codes::inconsistent);
            Checkpoint adjusted = saved;
            for (auto& part : adjusted.sections) if (part.id == static_cast<std::uint16_t>(SectionId::galactic_ai)) part = *dropped_ai;
            const auto commitment = capture_commitment(adjusted);
            Section resume = *saved_resume;
            std::copy(commitment.begin(), commitment.end(), resume.bytes.begin() + 32);
            dropped_resume = std::move(resume);
        }
    }
    // #8946: the goal state's identity text lists the groups of the content digest (documentation, never decisive). A build that lists
    // other groups recaptures other words after the same restore; with the same digest that is no state change. The saved AI section is
    // then compared with the current words in place, and the resume section's commitment follows it (as for any rewritten section).
    std::optional<Section> goal_ai, goal_resume;
    if (const auto* saved_ai = dropped_ai ? &*dropped_ai : saved.find(SectionId::galactic_ai)) {
        const auto* now_ai = recaptured.value().find(SectionId::galactic_ai);
        campaign::GalacticAiGoalIdentityDetail words;
        if (now_ai && *now_ai != *saved_ai) {
            if (auto adjusted = campaign::galactic_ai_with_current_goal_identity(saved_ai->bytes, now_ai->bytes, &words)) {
                Section changed = *saved_ai; changed.bytes = std::move(*adjusted);
                goal_ai = std::move(changed);
                if (const auto* saved_resume = dropped_resume ? &*dropped_resume : saved.find(SectionId::multiplayer_resume)) {
                    if (saved_resume->bytes.size() < 64) return fail<void>("multiplayer-resume section is too short", path, diagnostic_codes::inconsistent);
                    Checkpoint with_words = saved;
                    for (auto& part : with_words.sections) if (part.id == static_cast<std::uint16_t>(SectionId::galactic_ai)) part = *goal_ai;
                    const auto commitment = capture_commitment(with_words);
                    Section resume = *saved_resume;
                    std::copy(commitment.begin(), commitment.end(), resume.bytes.begin() + 32);
                    goal_resume = std::move(resume);
                }
                if (notes) notes->push_back(goal_identity_note(words));
            }
        }
    }
    for (const auto& section : saved.sections) {
        if (section.id >= 0x8000 || !known_section(section.id)) continue;
        if (!direct && (section.id == static_cast<std::uint16_t>(SectionId::galactic_owner)
            || section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume))) continue;
        const auto* expected = recaptured.value().find(static_cast<SectionId>(section.id));
        if (replaced && (section.id == static_cast<std::uint16_t>(SectionId::conflicts)
            || section.id == static_cast<std::uint16_t>(SectionId::tactical_return)
            || section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume))) {
            if (!expected || !recovered_section_matches(section, *expected)) {
                std::size_t at{};
                const Bytes& want = section.id == static_cast<std::uint16_t>(SectionId::conflicts) ? recovery->conflicts_section : section.bytes;
                if (expected) while (at < expected->bytes.size() && at < want.size() && expected->bytes[at] == want[at]) ++at;
                return fail<void>("reconstructed section differs: " + std::string(section_name(section.id)) + "@" + std::to_string(at)
                    + " (" + std::to_string(want.size()) + "/" + std::to_string(expected ? expected->bytes.size() : 0) + ")",
                    path, diagnostic_codes::inconsistent);
            }
            continue;
        }
        const Section& wanted = section.id == static_cast<std::uint16_t>(SectionId::galactic_ai) && goal_ai ? *goal_ai
            : section.id == static_cast<std::uint16_t>(SectionId::galactic_ai) && dropped_ai ? *dropped_ai
            : section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume) && goal_resume ? *goal_resume
            : section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume) && dropped_resume ? *dropped_resume : section;
        if (rebased && expected) {
            const bool matches = section.id == static_cast<std::uint16_t>(SectionId::session) ? rebased_session_matches(wanted, *expected, actual)
                : section.id == static_cast<std::uint16_t>(SectionId::scripts) ? rebased_scripts_match(wanted, *expected)
                : section.id == static_cast<std::uint16_t>(SectionId::multiplayer_resume) ? resume_section_matches(wanted, *expected, true, true)
                : *expected == wanted;
            if (matches) continue;
        }
        if (!expected || *expected != wanted) {
            std::size_t at{};
            if (expected) while (at < expected->bytes.size() && at < wanted.bytes.size() && expected->bytes[at] == wanted.bytes[at]) ++at;
            return fail<void>("reconstructed section differs: " + std::string(section_name(section.id))
                + "@" + std::to_string(at)
                + (expected && section.id == static_cast<std::uint16_t>(SectionId::galactic_ai) ? native_ai_difference(wanted.bytes, expected->bytes) : std::string{}),
                path, diagnostic_codes::inconsistent);
        }
    }
    for (const auto& section : recaptured.value().sections)
        if (!saved.find(static_cast<SectionId>(section.id))) return fail<void>("missing child section", path);
    return core::Result<void>::success();
}

core::Result<void> apply_checkpoint_player_load(GameRestore& result, campaign::GameRecording& recording, const auto& completed,
    const GameLoadOptions& options, std::string_view path) {
    const auto& setup = result.session.galaxy().setup();
    const auto live_seats = result.session.galaxy().seats();
    const auto human = std::find_if(live_seats.begin(), live_seats.end(), [](const auto& row) { return row.kind == gc::SeatKind::human && row.active; });
    if (human == live_seats.end()) return fail<void>("player load needs an active human seat", path);
    const auto humans = std::count_if(setup.seats.begin(), setup.seats.end(), [](const auto& row) { return row.kind == gc::SeatKind::human; });
    // WGS-43 differs deliberately from runtime/resync pause preservation.
    const auto depth = result.session.galaxy().clock().pause_depth;
    const auto normalized = depth != 0 && (result.session.mode() == campaign::SessionMode::battle
        || result.session.pending_conflict()) ? 1U : 0U;
    const bool pending = result.session.conflict() || result.session.pending_conflict() || std::any_of(recording.conflicts.begin(), recording.conflicts.end(),
        [&](const auto& entry) { return entry.entry_tick >= completed; });
    gc::GameCommand fixup{{completed, human->seat_id, 0}, gc::PostLoadFixup{normalized, humans == 1 && normalized == 0, pending, options.reserved_autosave,
        options.fog_on && result.session.fog_switched_off()}};
    if (auto applied = result.session.apply_load_fixup(fixup); !applied) return core::Result<void>::failure(applied.error());
    result.first_commands.push_back(fixup);
    return core::Result<void>::success();
}

} // namespace

namespace {

// Test oracle for a save whose history starts at an earlier save: import that save's world/game owner (no scripts, AI
// or child; a window is replayed the way a new game's history is) and check it is the boundary the save names.
core::Result<campaign::GameSession> import_oracle_base(std::span<const std::uint8_t> base_bytes, const Identities& build,
    const GameLoadOptions& options, const campaign::GameSession::ScriptFactory& child_scripts, auto& prepared_runtime,
    const campaign::HistoryBoundary& expected, std::string_view path) {
    using Session = campaign::GameSession;
    auto parsed = parse_checkpoint(base_bytes, path);
    if (!parsed) return core::Result<Session>::failure(parsed.error());
    const auto& saved = parsed.value();
    if (auto phase = validate_checkpoint_sections(saved, build, options, path); !phase) return core::Result<Session>::failure(phase.error());
    if ((saved.header.flags & flag_child) != 0) return fail<Session>("the replay oracle cannot start from a save with a battle in progress", path);
    detail::Reader context(saved.find(SectionId::session)->bytes);
    const auto prefix = detail::read_session_prefix(context);
    auto pool = read_offer_pool(saved, path);
    if (!pool) return core::Result<Session>::failure(pool.error());
    auto replay = gc::parse_replay(prefix.replay, path, &pool.value());
    if (context.failed()) return fail<Session>("base save: invalid session prefix at offset " + std::to_string(context.offset()), path);
    if (!replay) return fail<Session>("base save: invalid recording: " + replay.error().message, path);
    campaign::GameRecording recording{std::move(replay).value(), {}, {}};
    recording.base = prefix.base;
    if (auto phase = decode_checkpoint_fixups(context, recording, path); !phase) return core::Result<Session>::failure(phase.error());
    std::optional<ChildLog> no_child;
    std::optional<campaign::ConflictRecord> no_conflict;
    campaign::HistoryBoundary boundary;
    if (auto phase = validate_checkpoint_recording(saved, recording, no_conflict, prefix.completed, no_child, prefix.replay, pool.value(), build, boundary, path); !phase)
        return core::Result<Session>::failure(phase.error());
    if (boundary.tick != expected.tick || boundary.digest != expected.digest || boundary.last_key != expected.last_key)
        return fail<Session>("section session: history base differs from the earlier save it names", path, diagnostic_codes::inconsistent);
    auto created = Session::from_checkpoint_recording(recording, options.content, child_scripts, options.script_requirement);
    if (!created) return created;
    auto session = std::move(created).value();
    if (auto phase = bind_checkpoint_services(session, options, prepared_runtime, true); !phase) return core::Result<Session>::failure(phase.error());
    auto restored = session.load_checkpoint_state(saved.find(SectionId::galactic_owner)->bytes, &pool.value());
    if (!restored) return fail<Session>("base owner restoration failed: " + restored.error().message, path, diagnostic_codes::restore_failed);
    if (session.completed_tick() != prefix.completed) return fail<Session>("base owner clock differs", path);
    session.schedule_history_rebase(std::move(boundary));
    return core::Result<Session>::success(std::move(session));
}

} // namespace

core::Result<std::optional<std::uint64_t>> inspect_game_vote_timeout(const Checkpoint& saved) {
    using Result = core::Result<std::optional<std::uint64_t>>;
    if (auto version = check_galaxy_save_version(saved); !version) return Result::failure(version.error());
    const auto* section = saved.find(SectionId::session);
    if (!section || !section->required)
        return fail<std::optional<std::uint64_t>>("missing or unsupported session setup");
    detail::Reader reader(section->bytes);
    static_cast<void>(detail::read_session_prefix(reader));
    if (reader.failed()) return fail<std::optional<std::uint64_t>>("truncated session setup");
    campaign::GameRecording recording;
    if (auto phase = decode_checkpoint_fixups(reader, recording, {}); !phase) return Result::failure(phase.error());
    return Result::success(recording.multiplayer_vote_timeout);
}

static core::Result<GameRestore> load_game_checkpoint_impl(std::span<const std::uint8_t> bytes, const Identities& build,
    const GameLoadOptions& options, const sim::PartitionExecutor& executor, std::string_view path, bool direct,
    std::span<const std::uint8_t> oracle_base = {}, HistoryRecovery* recovery = nullptr) {
    auto parsed = parse_checkpoint(bytes, path);
    if (!parsed) return core::Result<GameRestore>::failure(parsed.error());
    const auto& saved = parsed.value();
    // The active battle's record is part of the live child; it cannot be replaced by an empty setup.
    if (recovery && (saved.header.flags & flag_child) != 0)
        return fail<GameRestore>("this save was made during a battle; load a save from between battles", path, diagnostic_codes::invalid_save);
    if (auto phase = validate_checkpoint_sections(saved, build, options, path); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    const auto& scripts_bytes = saved.find(SectionId::scripts)->bytes;
    const auto* ai_section = saved.find(SectionId::galactic_ai);
    if (!ai_section || !ai_section->required || ai_section->version != 2)
        return fail<GameRestore>("missing or unsupported native AI section", path);
    auto ai_save = campaign::decode_galactic_ai_save(ai_section->bytes);
    if (!ai_save) return core::Result<GameRestore>::failure(ai_save.error());
    if (ai_save.value().completed_tick != saved.header.completed_tick || ai_save.value().galactic_frame != saved.header.galactic_frame)
        return fail<GameRestore>("native AI boundary differs from the whole-game header", path, diagnostic_codes::inconsistent);
    if (ai_save.value().state && !options.configure_native_ai && !options.prepare_galactic)
        return fail<GameRestore>("native AI section needs a fresh state contributor", path);
    const auto* return_section = saved.find(SectionId::tactical_return);
    if (!return_section || !return_section->required || return_section->version != 1)
        return fail<GameRestore>("missing or unsupported tactical return section", path);
    detail::Reader returned(return_section->bytes);
    const auto return_state_bytes = blob(returned);
    const auto has_result = returned.u8();
    std::optional<campaign::ConflictRecord> latest_context;
    std::optional<campaign::BattleResult> latest_result;
    if (auto phase = decode_checkpoint_return_result(returned, has_result, latest_context, latest_result, path, recovery); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    std::size_t script_length{};
    auto script_save = decode_scripts(scripts_bytes, path, script_length);
    if (!script_save) return core::Result<GameRestore>::failure(script_save.error());
    auto child_save = decode_child_host(std::span(scripts_bytes).subspan(script_length), path);
    if (!child_save) return core::Result<GameRestore>::failure(child_save.error());
    const auto* child_state = saved.find(SectionId::child_state);
    const auto* child_section = saved.find(SectionId::child_log);
    const bool has_child = (saved.header.flags & flag_child) != 0;
    if (has_child != child_save.value().has_value() || has_child != (child_state != nullptr) || has_child != (child_section != nullptr))
        return fail<GameRestore>("child flag, host, log and full state must participate together", path);
    std::optional<ChildLog> child_log;
    std::optional<campaign::ConflictRecord> active_conflict;
    if (has_child) {
        if (auto phase = decode_checkpoint_child(child_state, child_section, child_save, saved, child_log, active_conflict, path); !phase)
            return core::Result<GameRestore>::failure(phase.error());
    }
    if (script_save.value() && !options.galactic_scripts && !options.prepare_galactic) return fail<GameRestore>("section scripts needs pinned scheduler resolver", path);
    detail::Reader context(saved.find(SectionId::session)->bytes);
    const auto prefix = detail::read_session_prefix(context);
    const auto completed = prefix.completed; const auto expected_hash = prefix.expected_hash;
    const auto strategic = prefix.strategic; const auto tactical = prefix.tactical;
    const auto replay_bytes = prefix.replay;
    auto offer_pool = read_offer_pool(saved, path);
    if (!offer_pool) return core::Result<GameRestore>::failure(offer_pool.error());
    auto replay = gc::parse_replay(replay_bytes, path, &offer_pool.value());
    if (context.failed()) return fail<GameRestore>("section session: invalid prefix at offset " + std::to_string(context.offset()), path);
    if (!replay) return fail<GameRestore>("section session: invalid recording: " + replay.error().message, path);
    campaign::GameRecording recording{std::move(replay).value(), {}, {}};
    recording.base = prefix.base;
    if (auto phase = decode_checkpoint_fixups(context, recording, path); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    campaign::ModeTimelineState timelines;
    if (auto phase = decode_checkpoint_timelines(context, timelines, completed, saved, recording, strategic, tactical, path); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    campaign::HistoryBoundary boundary;
    if (auto phase = validate_checkpoint_recording(saved, recording, active_conflict, completed, child_log, replay_bytes, offer_pool.value(), build, boundary, path, recovery); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    const bool windowed_oracle = !direct && recording.base.at.tick != 0;
    if (windowed_oracle && (oracle_base.empty() || has_child))
        return fail<GameRestore>(has_child ? "the replay oracle cannot replay a window with a battle in progress"
            : "section session: history starts at an earlier save that the replay oracle needs", path, diagnostic_codes::inconsistent);
    // Prepare parent owners without servicing them. Their child bindings must
    // already exist when reconstructing/restoring a parent-aware Lua graph.
    std::optional<GameLoadOptions::PreparedGalacticScripts> prepared_runtime;
    if (script_save.value() && options.prepare_galactic) {
        if (auto phase = prepare_checkpoint_runtime(options, prepared_runtime, path); !phase)
            return core::Result<GameRestore>::failure(phase.error());
    }
    // A prepared runtime may carry only world-object scripts (an owner with native AI OFF); it is no native AI contributor.
    if (ai_save.value().state && !options.configure_native_ai && !(prepared_runtime && prepared_runtime->configure_native_ai))
        return fail<GameRestore>("native AI section needs a fresh state contributor", path);
    const auto& child_scripts = prepared_runtime && prepared_runtime->child_scripts ? prepared_runtime->child_scripts : options.scripts;
    auto created = windowed_oracle
        ? import_oracle_base(oracle_base, build, options, child_scripts, prepared_runtime, recording.base.at, path)
        : campaign::GameSession::from_checkpoint_recording(recording, options.content, child_scripts, options.script_requirement);
    if (!created) return core::Result<GameRestore>::failure(created.error());
    auto session = std::move(created).value();
    if (windowed_oracle) {
        // The base is imported; the window now replays on top of it exactly as a new game's history does.
        if (auto appended = session.append_recording_window(recording); !appended) return core::Result<GameRestore>::failure(appended.error());
        session.begin_native_reconstruction();
    } else if (auto phase = bind_checkpoint_services(session, options, prepared_runtime, direct); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    std::uint64_t resimulated{};
    bool child_restored{};
    if (has_child) {
        if (auto prepared = session.prepare_saved_battle_ai_types(ai_save.value()); !prepared)
            return core::Result<GameRestore>::failure(prepared.error());
    }
    if (auto phase = restore_checkpoint_frontier(session, saved, direct, completed, active_conflict, child_save, child_log, executor, resimulated, child_restored, offer_pool.value(), path); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    // WGS-57/173: story rewards mutate the active monitor synchronously rather
    // than issuing ordinary replay commands. Restore its sealed owner before
    // script-host world-hash checks, without replaying registration notices.
    if (!direct && session.galaxy().setup().victory) {
        auto monitor = gc::detail::decode_victory(saved.find(SectionId::victory)->bytes);
        if (!monitor) return fail<GameRestore>("malformed saved victory monitor", path);
        if (auto restored = session.restore_victory_state(*monitor); !restored)
            return core::Result<GameRestore>::failure(restored.error());
    }
    std::function<core::Result<void>(campaign::GameSession&)> prepared_native;
    if (auto phase = restore_checkpoint_scripts(session, script_save, prepared_runtime, options, prepared_native); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    if (auto phase = restore_checkpoint_publication(session, return_state_bytes, latest_context, latest_result, saved, direct, timelines, path); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    if (prepared_native || options.configure_native_ai) {
        auto configured = prepared_native ? prepared_native(session) : options.configure_native_ai(session);
        if (!configured) return core::Result<GameRestore>::failure(configured.error());
    }
    if (prepared_runtime && prepared_runtime->configure_world_scripts) {
        auto configured = prepared_runtime->configure_world_scripts(session);
        if (!configured) return core::Result<GameRestore>::failure(configured.error());
    }
    if (auto restored = session.restore_galactic_ai(ai_save.value()); !restored)
        return core::Result<GameRestore>::failure(restored.error());
    if (const auto* debug = saved.find(SectionId::debug_console)) {
        detail::Reader reader(debug->bytes);
        gc::DebugUsedLatch latch;
        latch.first_tick = reader.u64(); latch.count = reader.u32(); latch.last_verb = reader.u16();
        std::vector<gc::PlayerId> holders;
        bool shaped = debug->version == 1 || debug->version == 2;
        if (debug->version == 2) {
            const auto count = reader.u32();
            shaped = count != 0 && count <= gc::galactic_max_players && reader.remaining() == std::size_t{count} * 4;
            const auto& known = session.galaxy().setup().players;
            for (std::uint32_t index = 0; shaped && index < count; ++index) {
                const auto player = reader.u32();
                shaped = (holders.empty() || holders.back() < player)
                    && std::any_of(known.begin(), known.end(), [&](const auto& row) { return row.player_id == player; });
                holders.push_back(player);
            }
        }
        if (!shaped || reader.failed() || reader.remaining() != 0 || latch.count == 0 || gc::find_debug_verb(latch.last_verb) == nullptr)
            return fail<GameRestore>("malformed debug-console section", path, diagnostic_codes::invalid_save);
        // A restore that executed the recorded commands has rebuilt the latch itself: the save must agree with it.
        if (session.debug_used().used() && (!(session.debug_used() == latch) || session.galaxy().instant_build_players() != holders))
            return fail<GameRestore>("debug-console section differs from the recorded commands", path, diagnostic_codes::inconsistent);
        session.restore_debug_used(latch);
        session.restore_instant_build(holders);
    }
    // #8946: script hosts restored by binding name (saved with another binding list) rebase the hash and what derives from it.
    const auto* script_hosts = session.galactic_scripts();
    const std::vector<auth::GalacticBindingUpgrade> binding_upgrades = script_hosts ? script_hosts->binding_upgrades()
                                                                                    : std::vector<auth::GalacticBindingUpgrade>{};
    std::vector<core::LoadNote> restore_notes;
    if (auto phase = validate_checkpoint_reconstruction(session, expected_hash, strategic, tactical, saved, build, direct, path, recovery,
            !binding_upgrades.empty(), &restore_notes); !phase)
        return core::Result<GameRestore>::failure(phase.error());
    // #4058: the loaded save is the new history boundary; the first step drops the window it was restored with.
    session.schedule_history_rebase(std::move(boundary));
    session.clear_auto_resolve_history(true); // WAR-63: discard reconstructed original rows, retain modern records.
    GameRestore result{std::move(session), saved.header, {resimulated, bytes.size()}, {}, {}, {}, {}};
    result.load_notes = std::move(restore_notes);
    for (const auto& host : binding_upgrades) result.load_notes.push_back(binding_upgrade_note(host));
    result.mod_findings = mods::compare_descriptions(*mods::decode_description(saved.find(SectionId::mod_list)->bytes), options.mounted_mods);
    if (const auto* hints = saved.find(SectionId::presentation_hints)) result.presentation_hints = hints->bytes;
    if (options.player_load) {
        if (auto phase = apply_checkpoint_player_load(result, recording, completed, options, path); !phase)
            return core::Result<GameRestore>::failure(phase.error());
    }
    return core::Result<GameRestore>::success(std::move(result));
}
core::Result<GameRestore> load_game_checkpoint(std::span<const std::uint8_t> bytes, const Identities& build,
    const GameLoadOptions& options, const sim::PartitionExecutor& executor, std::string_view path) {
    return load_game_checkpoint_impl(bytes, build, options, executor, path, true);
}
core::Result<GameRestore> replay_game_checkpoint_for_testing(std::span<const std::uint8_t> bytes,
    const Identities& build, const GameLoadOptions& options, const sim::PartitionExecutor& executor,
    std::span<const std::uint8_t> base) {
    return load_game_checkpoint_impl(bytes, build, options, executor, {}, false, base);
}
core::Result<RecoveredCheckpoint> recover_checkpoint_history(std::span<const std::uint8_t> bytes, const Identities& build,
    const GameLoadOptions& options, const sim::PartitionExecutor& executor, std::string_view path) {
    auto parsed = parse_checkpoint(bytes, path);
    if (!parsed) return core::Result<RecoveredCheckpoint>::failure(parsed.error());
    auto description = inspect_game_mods(parsed.value());
    if (!description) return core::Result<RecoveredCheckpoint>::failure(description.error());
    auto plain = options; plain.player_load = false; plain.reserved_autosave = plain.fog_on = false; // a conversion, not a player load
    HistoryRecovery recovery;
    auto loaded = load_game_checkpoint_impl(bytes, build, plain, executor, path, true, {}, &recovery);
    if (!loaded) return core::Result<RecoveredCheckpoint>::failure(loaded.error());
    if (recovery.battles.empty()) return fail<RecoveredCheckpoint>("this save has no battle record from another build", path, diagnostic_codes::invalid_save);
    auto saved = save_game_checkpoint(loaded.value().session, build, loaded.value().presentation_hints, description.value());
    if (!saved) return core::Result<RecoveredCheckpoint>::failure(saved.error());
    RecoveredCheckpoint result;
    result.bytes = std::move(saved).value();
    result.battles.assign(recovery.battles.begin(), recovery.battles.end());
    result.latest_summary_dropped = recovery.result_dropped;
    return core::Result<RecoveredCheckpoint>::success(std::move(result));
}
core::Result<void> restore_game_checkpoint(GameRestore& running, std::span<const std::uint8_t> bytes,
    const Identities& build, const GameLoadOptions& options, const sim::PartitionExecutor& executor, std::string_view path) {
    auto loaded = load_game_checkpoint(bytes, build, options, executor, path);
    if (!loaded) return core::Result<void>::failure(loaded.error());
    running = std::move(loaded).value(); return core::Result<void>::success();
}
std::int64_t local_save_slot(const gc::GalacticEvent& event, const gc::SeatId local_seat) noexcept {
    return event.kind == gc::GalacticEventKind::save_requested && event.producer == local_seat
        ? std::bit_cast<std::int64_t>(event.value) : -1;
}
} // namespace eawr::checkpoint
