#include "eawr/net/galactic_join.hpp"

#include "eawr/net/gns_signalling.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <utility>

namespace eawr::net {
namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t name_limit = 64;

template <class T> core::Result<T> bad(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(reconnect_errors::malformed);
    diagnostic.message = std::move(message);
    return core::Result<T>::failure(std::move(diagnostic));
}
template <class Array> bool zero(const Array& bytes) {
    return std::all_of(bytes.begin(), bytes.end(), [](const auto byte) { return byte == 0; });
}
void put(Bytes& bytes, const std::uint64_t value, const unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i)));
}
void put_text(Bytes& bytes, const std::string& text) {
    put(bytes, text.size(), 1);
    bytes.insert(bytes.end(), text.begin(), text.end());
}
template <class Array> void put_array(Bytes& bytes, const Array& value) { bytes.insert(bytes.end(), value.begin(), value.end()); }

// Every read reports failure through `ok`; the caller checks it once, after `done()`.
struct Reader {
    std::span<const std::uint8_t> bytes;
    bool ok{true};
    std::uint64_t number(const unsigned count) {
        if (!ok || bytes.size() < count) { ok = false; return 0; }
        std::uint64_t value{};
        for (unsigned i = 0; i < count; ++i) value |= static_cast<std::uint64_t>(bytes[i]) << (8U * i);
        bytes = bytes.subspan(count);
        return value;
    }
    bool flag() {
        const auto value = number(1);
        if (value > 1) ok = false;
        return value == 1;
    }
    std::string text() {
        const auto size = static_cast<std::size_t>(number(1));
        if (!ok || bytes.size() < size) { ok = false; return {}; }
        std::string value(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
        bytes = bytes.subspan(size);
        return value;
    }
    template <class Array> void array(Array& value) {
        if (!ok || bytes.size() < value.size()) { ok = false; return; }
        std::copy_n(bytes.begin(), value.size(), value.begin());
        bytes = bytes.subspan(value.size());
    }
    [[nodiscard]] bool done() const { return ok && bytes.empty(); }
};
bool epoch_valid(const std::uint64_t epoch) { return epoch > galactic_pair_epoch && epoch <= max_handover_epoch; }
bool refusal_valid(const GalacticSeatRefusal value) { return value < GalacticSeatRefusal::count; }

bool valid(const GalacticSeatHandover& row) {
    return epoch_valid(row.epoch) && row.tick <= sim::galactic::galactic_max_ticks && row.peer != 0 && row.peer < max_match_seats
        && row.seat.value != 0 && galactic_seat_identity_valid(row.identity) && galactic_seat_name_valid(row.name) && row.take != zero(row.key);
}
bool valid(const GalacticSeatAnswer& row) { return epoch_valid(row.epoch) && row.peer != 0 && row.peer < max_match_seats && refusal_valid(row.refusal); }
bool valid(const GalacticSeatEnd& row) {
    return epoch_valid(row.epoch) && row.peer != 0 && row.peer < max_match_seats && refusal_valid(row.reason);
}
bool valid(const GalacticSeatEntry& entry) {
    const auto count = entry.rows.size();
    if (!epoch_valid(entry.epoch) || count < 2 || count > max_match_seats || entry.room_slots < count || entry.room_slots > max_match_seats
        || entry.self == 0 || entry.self >= count || zero(entry.match_identity) || zero(entry.lineage) || entry.input_delay > 1024) return false;
    for (std::size_t peer = 0; peer < count; ++peer) {
        const auto& row = entry.rows[peer];
        const bool person = !row.identity.empty();
        // The host and the new person are there; everybody the new person connects to comes with a key, nobody else does.
        if (row.slot >= entry.room_slots || row.seat.value == 0 || (person && !galactic_seat_identity_valid(row.identity))
            || (!row.name.empty() && !galactic_seat_name_valid(row.name)) || (!person && (!row.away || peer == 0 || peer == entry.self))
            || (peer == 0 && (row.slot != 0 || row.away)) || (person && peer != entry.self) == zero(row.key)) return false;
        for (std::size_t other = 0; other < peer; ++other) {
            const auto& before = entry.rows[other];
            if (before.slot == row.slot || before.seat == row.seat || (person && before.identity == row.identity)
                || (!zero(row.key) && before.key == row.key)) return false;
        }
    }
    return true;
}
} // namespace

std::string_view galactic_seat_refusal_reason(const GalacticSeatRefusal refusal) noexcept {
    switch (refusal) {
    case GalacticSeatRefusal::none: return "none";
    case GalacticSeatRefusal::unavailable: return "unavailable";
    case GalacticSeatRefusal::invalid: return "invalid";
    case GalacticSeatRefusal::wrong_build: return "wrong_build";
    case GalacticSeatRefusal::seat_taken: return "seat_taken";
    case GalacticSeatRefusal::busy: return "busy";
    case GalacticSeatRefusal::no_answer: return "no_answer";
    case GalacticSeatRefusal::no_link: return "no_link";
    case GalacticSeatRefusal::link_lost: return "link_lost";
    case GalacticSeatRefusal::wrong_content: return "wrong_content";
    case GalacticSeatRefusal::timed_out: return "timed_out";
    case GalacticSeatRefusal::cancelled: return "cancelled";
    case GalacticSeatRefusal::entry_refused: return "entry_refused";
    case GalacticSeatRefusal::count: break;
    }
    return "invalid";
}
std::string galactic_content_id(const sim::MatchIdentity& content) {
    const auto at = std::find_if(content.domains.begin(), content.domains.end(), [](const auto& row) { return row.name == galactic_content_domain; });
    if (at == content.domains.end()) return {};
    std::string text;
    for (const auto byte : at->digest) for (const auto part : {static_cast<unsigned>(byte) >> 4U, byte & 15U}) text += "0123456789abcdef"[part];
    return text;
}
bool galactic_seat_identity_valid(const std::string_view identity) noexcept {
    return !identity.empty() && identity.size() <= gns_identity_max_bytes
        && std::all_of(identity.begin(), identity.end(), [](const unsigned char byte) { return byte >= 33 && byte <= 126; });
}
bool galactic_seat_name_valid(const std::string_view name) noexcept {
    return !name.empty() && name.size() <= name_limit
        && std::none_of(name.begin(), name.end(), [](const unsigned char byte) { return byte < 32 || byte == 127; });
}

core::Result<Bytes> encode_galactic_seat_handover(const GalacticSeatHandover& row) {
    if (!valid(row)) return bad<Bytes>("invalid seat handover");
    Bytes bytes{gc_seat_handover_kind};
    put(bytes, row.epoch, 8); put(bytes, row.tick, 8); put(bytes, row.peer, 1); put(bytes, row.seat.value, 4); put(bytes, row.take ? 1 : 0, 1);
    put_text(bytes, row.identity); put_text(bytes, row.name); put(bytes, row.colour, 4); put_array(bytes, row.key); put(bytes, row.player, 4);
    return core::Result<Bytes>::success(std::move(bytes));
}
core::Result<GalacticSeatHandover> decode_galactic_seat_handover(const std::span<const std::uint8_t> bytes) {
    Reader in{bytes};
    GalacticSeatHandover row;
    if (in.number(1) != gc_seat_handover_kind) return bad<GalacticSeatHandover>("not a seat handover");
    row.epoch = in.number(8); row.tick = in.number(8); row.peer = static_cast<PeerIndex>(in.number(1));
    row.seat = sim::SeatId{static_cast<std::uint32_t>(in.number(4))}; row.take = in.flag();
    row.identity = in.text(); row.name = in.text(); row.colour = static_cast<std::uint32_t>(in.number(4)); in.array(row.key);
    row.player = static_cast<sim::galactic::PlayerId>(in.number(4));
    if (!in.done() || !valid(row)) return bad<GalacticSeatHandover>("malformed seat handover");
    return core::Result<GalacticSeatHandover>::success(std::move(row));
}
core::Result<Bytes> encode_galactic_seat_answer(const GalacticSeatAnswer& row) {
    if (!valid(row)) return bad<Bytes>("invalid seat answer");
    Bytes bytes{gc_seat_answer_kind};
    put(bytes, row.epoch, 8); put(bytes, row.peer, 1); put(bytes, row.take ? 1 : 0, 1); put(bytes, static_cast<std::uint8_t>(row.refusal), 1);
    return core::Result<Bytes>::success(std::move(bytes));
}
core::Result<GalacticSeatAnswer> decode_galactic_seat_answer(const std::span<const std::uint8_t> bytes) {
    Reader in{bytes};
    GalacticSeatAnswer row;
    if (in.number(1) != gc_seat_answer_kind) return bad<GalacticSeatAnswer>("not a seat answer");
    row.epoch = in.number(8); row.peer = static_cast<PeerIndex>(in.number(1)); row.take = in.flag();
    row.refusal = static_cast<GalacticSeatRefusal>(in.number(1));
    if (!in.done() || !valid(row)) return bad<GalacticSeatAnswer>("malformed seat answer");
    return core::Result<GalacticSeatAnswer>::success(row);
}
core::Result<Bytes> encode_galactic_seat_end(const GalacticSeatEnd& row) {
    if (!valid(row)) return bad<Bytes>("invalid seat end");
    Bytes bytes{gc_seat_end_kind};
    put(bytes, row.epoch, 8); put(bytes, row.peer, 1); put(bytes, static_cast<std::uint8_t>(row.reason), 1);
    return core::Result<Bytes>::success(std::move(bytes));
}
core::Result<GalacticSeatEnd> decode_galactic_seat_end(const std::span<const std::uint8_t> bytes) {
    Reader in{bytes};
    GalacticSeatEnd row;
    if (in.number(1) != gc_seat_end_kind) return bad<GalacticSeatEnd>("not a seat end");
    row.epoch = in.number(8); row.peer = static_cast<PeerIndex>(in.number(1)); row.reason = static_cast<GalacticSeatRefusal>(in.number(1));
    if (!in.done() || !valid(row)) return bad<GalacticSeatEnd>("malformed seat end");
    return core::Result<GalacticSeatEnd>::success(row);
}
core::Result<Bytes> encode_galactic_seat_entry(const GalacticSeatEntry& entry) {
    if (!valid(entry)) return bad<Bytes>("invalid seat entry");
    Bytes bytes{gc_seat_entry_kind};
    put(bytes, entry.epoch, 8); put(bytes, entry.self, 1); put(bytes, entry.room_slots, 1);
    put_array(bytes, entry.match_identity); put_array(bytes, entry.lineage); put(bytes, entry.input_delay, 8);
    put(bytes, entry.rows.size(), 1);
    for (const auto& row : entry.rows) {
        put(bytes, row.slot, 1); put(bytes, row.seat.value, 4); put(bytes, row.away ? 1 : 0, 1);
        put_text(bytes, row.identity); put_text(bytes, row.name); put(bytes, row.colour, 4); put_array(bytes, row.key); put(bytes, row.player, 4);
    }
    return core::Result<Bytes>::success(std::move(bytes));
}
core::Result<GalacticSeatEntry> decode_galactic_seat_entry(const std::span<const std::uint8_t> bytes) {
    Reader in{bytes};
    GalacticSeatEntry entry;
    if (in.number(1) != gc_seat_entry_kind) return bad<GalacticSeatEntry>("not a seat entry");
    entry.epoch = in.number(8); entry.self = static_cast<PeerIndex>(in.number(1)); entry.room_slots = static_cast<std::uint32_t>(in.number(1));
    in.array(entry.match_identity); in.array(entry.lineage); entry.input_delay = in.number(8);
    const auto count = in.number(1);
    if (count > max_match_seats) return bad<GalacticSeatEntry>("malformed seat entry");
    for (std::uint64_t peer = 0; in.ok && peer < count; ++peer) {
        GalacticSeatRow row;
        row.slot = static_cast<PeerIndex>(in.number(1)); row.seat = sim::SeatId{static_cast<std::uint32_t>(in.number(4))}; row.away = in.flag();
        row.identity = in.text(); row.name = in.text(); row.colour = static_cast<std::uint32_t>(in.number(4)); in.array(row.key);
        row.player = static_cast<sim::galactic::PlayerId>(in.number(4));
        entry.rows.push_back(std::move(row));
    }
    if (!in.done() || !valid(entry)) return bad<GalacticSeatEntry>("malformed seat entry");
    return core::Result<GalacticSeatEntry>::success(std::move(entry));
}
core::Result<GalacticEntryKeys> galactic_entry_keys(const GalacticSeatEntry& entry) {
    if (!valid(entry)) return bad<GalacticEntryKeys>("invalid seat entry");
    GalacticEntryKeys keys;
    keys.pair_epoch = entry.epoch;
    keys.auth.epoch = galactic_pair_epoch;
    keys.auth.match_identity = entry.match_identity;
    keys.auth.seat_tokens.resize(entry.room_slots);
    keys.identities.resize(entry.room_slots);
    for (const auto& row : entry.rows) {
        keys.identities[row.slot] = row.identity;
        keys.auth.seat_tokens[row.slot] = row.key;
    }
    for (PeerIndex slot = 0; slot < entry.room_slots; ++slot) {
        if (slot == entry.rows[entry.self].slot || !zero(keys.auth.seat_tokens[slot])) continue;
        auto filler = make_rejoin_nonce();
        if (!filler) return core::Result<GalacticEntryKeys>::failure(filler.error());
        keys.auth.seat_tokens[slot] = filler.value();
    }
    if (!valid_reconnect_tokens(keys.auth.seat_tokens, entry.rows[entry.self].slot, entry.room_slots)) return bad<GalacticEntryKeys>("invalid keys in the seat entry");
    return core::Result<GalacticEntryKeys>::success(std::move(keys));
}

GalacticFirstBase::GalacticFirstBase(MessageTransport& stream, const GalacticSeatEntry& entry, AcceptOffer accept)
    : pair_(stream, 0, entry.self), host_seat_(entry.rows.at(0).seat), own_seat_(entry.rows.at(entry.self).seat),
      match_(entry.match_identity), epoch_(galactic_entry_transfer_epoch(entry.epoch)), accept_(std::move(accept)) {
    std::vector<sim::SeatId> seats;
    for (const auto& row : entry.rows) seats.push_back(row.seat);
    transfer_.allow_seats(std::move(seats));
    // The transfer checked the size and the offer against its own digest. It must also be the offer the entry named, for this seat,
    // and one the client can play. Nothing is allocated and the host sends nothing of the game before that.
    transfer_.set_accept_manifest([this](const SaveManifest& manifest) {
        const auto& identity = *manifest.recovery;
        if (manifest.epoch != epoch_ || identity.proof[3] != match_ || identity.source != host_seat_ || identity.target != own_seat_)
            return bad<void>("the first base belongs to another match or seat");
        return accept_ ? accept_(manifest.offer) : core::Result<void>::success();
    });
}
GalacticFirstBase::~GalacticFirstBase() { transfer_.detach(pair_); }
core::Result<void> GalacticFirstBase::receive(const Received& frame, const std::uint64_t now) {
    if (frame.from != 0 || !handles(frame.frame)) return bad<void>("not a frame of the first base");
    if (base_) return core::Result<void>::success(); // late copies
    Received dense = frame;
    return transfer_.receive_recovery(pair_, dense, [this](const SaveManifest& manifest, std::shared_ptr<const Bytes> bytes) {
        base_ = Base{manifest.offer, std::move(bytes), manifest.recovery->initial_tick, manifest.recovery->proof[1]};
        return core::Result<bool>::success(true);
    }, now);
}
core::Result<void> GalacticFirstBase::pump(const std::uint64_t now) {
    return base_ ? core::Result<void>::success() : transfer_.pump(pair_, now);
}
} // namespace eawr::net
