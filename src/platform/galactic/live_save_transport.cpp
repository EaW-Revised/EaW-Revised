#include "live_save_transport.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"
#include <algorithm>
#include <bit>
#include <limits>

namespace eawr::platform::save_detail {
namespace {
namespace gc = sim::galactic;
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic d; d.code = std::string(checkpoint::diagnostic_codes::section_invalid);
    d.message = "live input: " + message; return core::Result<T>::failure(std::move(d));
}
void length(std::vector<std::uint8_t>& out, std::uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(n >> (8U * i)));
}
}
core::Result<gc::OfferPool> read_offer_pool(const checkpoint::Checkpoint& saved) {
    const auto* section = saved.find(checkpoint::SectionId::offer_pool);
    auto pool = section ? gc::OfferPool::decode(section->bytes) : std::nullopt;
    if (!pool) return fail<gc::OfferPool>("the checkpoint's offer pool is missing or malformed");
    return core::Result<gc::OfferPool>::success(std::move(*pool));
}
core::Result<InputWindows> input_windows(std::uint64_t frontier, const Input& input) {
    InputWindows windows;
    auto& orders = windows[0].commands;
    orders.reserve(input.orders.size());
    for (std::size_t i = 0; i < input.orders.size(); ++i) {
        const auto& order = input.orders[i];
        orders.push_back({{order.tick.value_or(frontier), order.seat, i + 1}, order.payload});
    }
    windows[1].commands = input.commands;
    for (auto& window : windows) {
        window.final_tick_count = frontier;
        for (const auto& command : window.commands) {
            if (command.key.tick < frontier || command.key.tick >= gc::galactic_max_ticks)
                return fail<InputWindows>("queued command is outside the saved frontier");
            window.final_tick_count = std::max(window.final_tick_count, command.key.tick + 1);
        }
        std::stable_sort(window.commands.begin(), window.commands.end(),
            [](const auto& a, const auto& b) { return a.key < b.key; });
    }
    return core::Result<InputWindows>::success(std::move(windows));
}

core::Result<checkpoint::Section> input_section_from(const InputWindows& windows, bool pooled) {
    checkpoint::Section result{input_section, static_cast<std::uint16_t>(pooled ? 4 : 3), false, {}};
    for (const auto& window : windows) {
        if (result.bytes.size() > checkpoint::max_bytes - 4
            || window.encoded.size() > checkpoint::max_bytes - result.bytes.size() - 4)
            return fail<checkpoint::Section>("queued input exceeds the byte budget");
        length(result.bytes, static_cast<std::uint32_t>(window.encoded.size()));
        result.bytes.insert(result.bytes.end(), window.encoded.begin(), window.encoded.end());
    }
    return core::Result<checkpoint::Section>::success(std::move(result));
}

core::Result<checkpoint::Section> encode_input(const gc::GalacticSetup& setup,
    std::uint64_t frontier, const Input& input, gc::OfferPool* pool) {
    auto windows = input_windows(frontier, input);
    if (!windows) return core::Result<checkpoint::Section>::failure(windows.error());
    const auto held = [&] { return pool ? pool->table_count() + pool->income_table_count() : 0; };
    const auto tables = held();
    for (auto& window : windows.value()) {
        auto bytes = gc::write_replay({setup, window.final_tick_count, window.commands}, pool);
        if (!bytes) return core::Result<checkpoint::Section>::failure(bytes.error());
        // A caller-supplied pool is sealed. A missing table requires both recordings to use inline offers.
        if (held() != tables) return encode_input(setup, frontier, input, nullptr);
        window.encoded = std::move(bytes).value();
    }
    return input_section_from(windows.value(), pool != nullptr);
}
core::Result<Input> decode_input(const checkpoint::Checkpoint& saved) {
    const auto at = std::find_if(saved.sections.begin(), saved.sections.end(), [](const auto& s) { return s.id == input_section; });
    if (at == saved.sections.end()) return core::Result<Input>::success({});
    if (at->version != 3 && at->version != 4) return fail<Input>("unsupported section version");
    std::optional<gc::OfferPool> pool;
    if (at->version == 4) {
        auto read = read_offer_pool(saved);
        if (!read) return core::Result<Input>::failure(read.error());
        pool = std::move(read).value();
    }
    std::size_t cursor{}; Input input;
    for (unsigned i = 0; i < 2; ++i) {
        if (at->bytes.size() - cursor < 4) return fail<Input>("missing replay length");
        std::uint32_t size{};
        for (unsigned b = 0; b < 4; ++b) size |= static_cast<std::uint32_t>(at->bytes[cursor++]) << (8U * b);
        if (size > at->bytes.size() - cursor) return fail<Input>("truncated replay");
        auto replay = gc::parse_replay(std::span(at->bytes).subspan(cursor, size), {}, pool ? &*pool : nullptr); cursor += size;
        if (!replay) return core::Result<Input>::failure(replay.error());
        if (replay.value().setup.content_identity != saved.header.identities.content
            || replay.value().setup.campaign_identity != saved.header.identities.campaign
            || replay.value().setup.seed != saved.header.seed)
            return fail<Input>("queued input identity differs");
        auto& commands = replay.value().commands;
        std::vector<std::size_t> indices;
        for (std::size_t n = 0; n < commands.size(); ++n) indices.push_back(n);
        if (i == 0) std::sort(indices.begin(), indices.end(), [&](auto a, auto b) {
            return commands[a].key.sequence < commands[b].key.sequence;
        });
        for (std::size_t n = 0; n < indices.size(); ++n) {
            auto& command = commands[indices[n]];
            if (command.key.tick < saved.header.completed_tick) return fail<Input>("queued command precedes frontier");
            if (i == 0) {
                if (command.key.sequence != n + 1) return fail<Input>("deferred order indices are not contiguous");
                input.orders.push_back({command.key.seat, std::move(command.payload), command.key.tick});
            }
            else input.commands.push_back(std::move(command));
        }
    }
    if (cursor != at->bytes.size()) return fail<Input>("trailing input bytes");
    return core::Result<Input>::success(std::move(input));
}
std::optional<LiveSaveCampaign> save_campaign(const LiveSaveOptions& options,
    const std::span<const gc::Seat> seats, const gc::SeatId seat) {
    if (!options.campaign) return std::nullopt;
    const auto& source = *options.campaign;
    const auto row = std::find_if(seats.begin(), seats.end(), [&](const auto& s) { return s.seat_id == seat; });
    if (row == seats.end()) return std::nullopt;
    const auto faction = std::find_if(source.factions.begin(), source.factions.end(),
        [&](const auto& f) { return f.player == row->player; });
    if (faction == source.factions.end() || faction->name.empty()) return std::nullopt;
    LiveSaveCampaign result{source.campaign, source.campaign_set, faction->name, source.difficulty,
        seat.value, source.multiplayer, source.custom};
    for (const auto& player : source.factions) result.player_names.emplace_back(player.player, player.display_name);
    return result;
}
std::optional<checkpoint::Section> seating_section(const LiveSaveOptions& options, const std::vector<LiveSaveSeating>& changes) {
    if (options.seating.empty() && changes.empty()) return std::nullopt;
    std::vector<checkpoint::SeatName> rows;
    for (const auto& row : options.seating) rows.push_back({row.seat, row.name});
    for (const auto& change : changes) {
        std::erase_if(rows, [&](const auto& row) { return row.seat == change.seat; });
        rows.push_back({change.seat, change.name});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.seat.value < b.seat.value; });
    return checkpoint::encode_seating_record(rows);
}
checkpoint::Section encode_campaign(const LiveSaveCampaign& campaign) {
    // Version 4 adds the auto-resolve option after the hero flag; it is written only for a campaign that chose it, so other
    // saves keep their bytes and an older build refuses the one it would play differently. Version 5 is a save of one PC
    // (#8876): the option whenever there are custom values, and the mark at the end.
    const bool chose_auto_resolve = campaign.custom
        && campaign.custom->auto_resolve != campaign::CampaignCustomOptions::auto_resolve_ask;
    checkpoint::Section result{static_cast<std::uint16_t>(checkpoint::SectionId::campaign_identity),
        static_cast<std::uint16_t>(campaign.this_pc_only ? 5 : chose_auto_resolve ? 4 : 3), false, {}};
    for (const auto* text : {&campaign.campaign, &campaign.campaign_set, &campaign.faction, &campaign.difficulty}) {
        length(result.bytes, static_cast<std::uint32_t>(text->size()));
        result.bytes.insert(result.bytes.end(), text->begin(), text->end());
    }
    length(result.bytes, campaign.seat);
    result.bytes.push_back(campaign.multiplayer ? 1 : 0);
    result.bytes.push_back(campaign.custom ? 1 : 0);
    if (campaign.custom) {
        for (const auto value : {campaign.custom->credits, campaign.custom->starting_tech, campaign.custom->maximum_tech}) {
            const auto bits = std::bit_cast<std::uint64_t>(value);
            for (unsigned b = 0; b < 8; ++b) result.bytes.push_back(static_cast<std::uint8_t>(bits >> (b * 8U)));
        }
        result.bytes.push_back(campaign.custom->allow_heroes ? 1 : 0);
        if (chose_auto_resolve || campaign.this_pc_only) result.bytes.push_back(campaign.custom->auto_resolve);
    }
    length(result.bytes, static_cast<std::uint32_t>(campaign.player_names.size()));
    for (const auto& [id, name] : campaign.player_names) {
        length(result.bytes, id); length(result.bytes, static_cast<std::uint32_t>(name.size()));
        result.bytes.insert(result.bytes.end(), name.begin(), name.end());
    }
    if (campaign.this_pc_only) result.bytes.push_back(1);
    return result;
}
core::Result<std::optional<LiveSaveCampaign>> decode_campaign(const checkpoint::Checkpoint& saved) {
    using Result = core::Result<std::optional<LiveSaveCampaign>>;
    const auto* at = saved.find(checkpoint::SectionId::campaign_identity);
    if (!at) return Result::success(std::nullopt);
    const auto invalid = [](std::string message) {
        core::Diagnostic d; d.code = std::string(checkpoint::diagnostic_codes::section_invalid);
        d.message = "campaign identity: " + std::move(message); return Result::failure(std::move(d));
    };
    if (at->version < 2 || at->version > 5) return invalid("unsupported section version");
    std::size_t cursor{};
    const auto u32 = [&](std::uint32_t& value) {
        if (at->bytes.size() - cursor < 4) return false;
        value = 0;
        for (unsigned b = 0; b < 4; ++b) value |= static_cast<std::uint32_t>(at->bytes[cursor++]) << (8U * b);
        return true;
    };
    LiveSaveCampaign campaign;
    for (auto* text : {&campaign.campaign, &campaign.campaign_set, &campaign.faction, &campaign.difficulty}) {
        std::uint32_t size{};
        if (!u32(size) || size > at->bytes.size() - cursor) return invalid("truncated name");
        text->assign(at->bytes.begin() + static_cast<std::ptrdiff_t>(cursor),
            at->bytes.begin() + static_cast<std::ptrdiff_t>(cursor + size));
        cursor += size;
    }
    if (!u32(campaign.seat) || cursor == at->bytes.size() || at->bytes[cursor] > 1) return invalid("truncated seat");
    campaign.multiplayer = at->bytes[cursor++] != 0;
    if (cursor == at->bytes.size() || at->bytes[cursor] > 1) return invalid("truncated custom options");
    if (at->bytes[cursor++] != 0) {
        if (at->bytes.size() - cursor < 25) return invalid("truncated custom economy");
        campaign.custom.emplace();
        for (auto* value : {&campaign.custom->credits, &campaign.custom->starting_tech, &campaign.custom->maximum_tech}) {
            std::uint64_t bits{};
            for (unsigned b = 0; b < 8; ++b) bits |= std::uint64_t{at->bytes[cursor++]} << (b * 8U);
            *value = std::bit_cast<std::int64_t>(bits);
        }
        if (at->bytes[cursor] > 1) return invalid("invalid custom hero flag");
        campaign.custom->allow_heroes = at->bytes[cursor++] != 0;
        if (at->version >= 4) {
            using Options = campaign::CampaignCustomOptions;
            if (cursor == at->bytes.size() || (at->bytes[cursor] != Options::auto_resolve_always
                    && (at->version == 4 || at->bytes[cursor] != Options::auto_resolve_ask)))
                return invalid("invalid custom auto-resolve option");
            campaign.custom->auto_resolve = at->bytes[cursor++];
        }
    } else if (at->version == 4) return invalid("auto-resolve option without custom options");
    if (at->version >= 3) {
        std::uint32_t count{};
        if (!u32(count) || count > sim::galactic::galactic_max_players) return invalid("invalid player-name count");
        sim::galactic::PlayerId previous{};
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t id{}, size{};
            if (!u32(id) || id <= previous || !u32(size) || size > at->bytes.size() - cursor)
                return invalid("invalid player name");
            campaign.player_names.emplace_back(id, std::string(at->bytes.begin() + static_cast<std::ptrdiff_t>(cursor),
                at->bytes.begin() + static_cast<std::ptrdiff_t>(cursor + size)));
            cursor += size; previous = id;
        }
    }
    if (at->version == 5) {
        if (cursor == at->bytes.size() || at->bytes[cursor] != 1) return invalid("invalid this-PC-only mark");
        ++cursor; campaign.this_pc_only = true;
    }
    if (cursor != at->bytes.size()) return invalid("trailing bytes");
    if (campaign.campaign.empty() || campaign.faction.empty() || campaign.seat == 0) return invalid("empty campaign, faction or seat");
    return Result::success(std::move(campaign));
}
} // namespace eawr::platform::save_detail
