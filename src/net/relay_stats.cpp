#include "relay_stats.hpp"
#include "relay_protocol.hpp"
#include "eawr/platform/relay_stat_files.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <stdlib.h>
#else
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif

#include <algorithm>
#include <charconv>
#include <span>
#include <utility>

namespace eawr::net::relay {
namespace {
namespace files = platform::relay_stat_files;
using Day = std::chrono::sys_days;
constexpr std::string_view file_prefix = "relay-stats-", file_suffix = ".json";
constexpr std::size_t file_max = 4096;

bool secure_random(std::array<std::uint8_t, 32>& key) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, key.data(), static_cast<ULONG>(key.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
    ::arc4random_buf(key.data(), key.size());
    return true;
#else
    return RAND_bytes(key.data(), static_cast<int>(key.size())) == 1;
#endif
}
void wipe(std::span<std::uint8_t> bytes) {
#ifdef _WIN32
    SecureZeroMemory(bytes.data(), bytes.size());
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
    mbedtls_platform_zeroize(bytes.data(), bytes.size());
#else
    OPENSSL_cleanse(bytes.data(), bytes.size());
#endif
}
// HMAC-SHA256, shortened to 16 bytes.
std::optional<std::array<std::uint8_t, 16>> keyed_hash(const std::array<std::uint8_t, 32>& key, std::string_view text) {
    std::array<std::uint8_t, 32> digest{};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return {};
    const bool hashed = BCryptHash(algorithm, const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()),
        reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()), digest.data(), static_cast<ULONG>(digest.size())) == 0;
    BCryptCloseAlgorithmProvider(algorithm, 0);
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
    const bool hashed = mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key.data(), key.size(),
        reinterpret_cast<const unsigned char*>(text.data()), text.size(), digest.data()) == 0;
#else
    unsigned size{};
    const bool hashed = HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
        reinterpret_cast<const unsigned char*>(text.data()), text.size(), digest.data(), &size) != nullptr && size == digest.size();
#endif
    if (!hashed) return {};
    std::array<std::uint8_t, 16> result{};
    std::copy_n(digest.begin(), result.size(), result.begin());
    return result;
}

std::string padded(std::uint64_t value, std::size_t width) {
    auto text = std::to_string(value);
    return text.size() < width ? std::string(width - text.size(), '0') + text : text;
}
std::string right(std::string text, std::size_t width) { return text.size() < width ? std::string(width - text.size(), ' ') + text : text; }
std::optional<std::uint64_t> digits(std::string_view text) {
    std::uint64_t value{};
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != end) return {};
    return value;
}
std::string file_of(Day day) { return std::string(file_prefix) + day_text(day) + std::string(file_suffix); }
// The day in one of our own file names, or nothing for any other file.
std::optional<Day> day_of(std::string_view name) {
    if (name.size() != file_prefix.size() + 10 + file_suffix.size() || !name.starts_with(file_prefix) || !name.ends_with(file_suffix)) return {};
    const auto date = name.substr(file_prefix.size(), 10);
    const auto year = digits(date.substr(0, 4)), month = digits(date.substr(5, 2)), day = digits(date.substr(8, 2));
    if (!year || !month || !day || date[4] != '-' || date[7] != '-') return {};
    const std::chrono::year_month_day value{std::chrono::year(static_cast<int>(*year)),
        std::chrono::month(static_cast<unsigned>(*month)), std::chrono::day(static_cast<unsigned>(*day))};
    if (!value.ok()) return {};
    return Day{value};
}
std::string megabytes(std::uint64_t bytes) {
    const auto tenths = bytes / 100000 + (bytes % 100000 >= 50000 ? 1 : 0);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}
std::string unique_text(const DayStatistics& day) {
    if (!day.unique_min || !day.unique_max) return "unknown";
    auto text = std::to_string(*day.unique_min);
    if (day.unique_capped) return text + "+";
    if (*day.unique_max != *day.unique_min) text += "-" + std::to_string(*day.unique_max);
    return text;
}
RelayTotals sum(const RelayTotals& a, const RelayTotals& b) {
    return {a.rooms + b.rooms, a.matches + b.matches, a.joins + b.joins, a.reconnects + b.reconnects, a.invitations + b.invitations,
        a.invitations_joined + b.invitations_joined, a.signal_bytes + b.signal_bytes};
}
RelayTotals difference(const RelayTotals& a, const RelayTotals& b) {
    return {a.rooms - b.rooms, a.matches - b.matches, a.joins - b.joins, a.reconnects - b.reconnects, a.invitations - b.invitations,
        a.invitations_joined - b.invitations_joined, a.signal_bytes - b.signal_bytes};
}
}

UniqueAddresses::UniqueAddresses(Random random) : random_(random ? random : secure_random) {}
UniqueAddresses::~UniqueAddresses() { forget(); }
void UniqueAddresses::forget() { wipe(key_); seen_.clear(); usable_ = full_ = false; }
void UniqueAddresses::renew() {
    forget();
    usable_ = random_(key_);
    if (!usable_) wipe(key_);
}
void UniqueAddresses::add(std::string_view address) {
    if (!usable_) return;
    const auto hash = keyed_hash(key_, address);
    if (!hash) { forget(); return; } // an incomplete count would read as a real one
    if (seen_.size() < limit) seen_.insert(*hash);
    else if (!seen_.contains(*hash)) full_ = true;
}

std::string day_text(Day day) {
    const std::chrono::year_month_day date{day};
    return padded(static_cast<std::uint64_t>(std::max(0, static_cast<int>(date.year()))), 4) + "-"
        + padded(static_cast<unsigned>(date.month()), 2) + "-" + padded(static_cast<unsigned>(date.day()), 2);
}
std::string encode_day(Day day, const DayStatistics& s) {
    const auto unique = [](const std::optional<std::uint64_t>& value) { return value ? std::to_string(*value) : std::string("null"); };
    std::string text = "{\n  \"format\": 1,\n  \"date_utc\": \"" + day_text(day) + "\"";
    const auto field = [&](const char* name, const std::string& value) { text += std::string(",\n  \"") + name + "\": " + value; };
    field("complete", s.complete ? "true" : "false");
    field("restarts", std::to_string(s.restarts));
    field("rooms", std::to_string(s.totals.rooms));
    field("matches", std::to_string(s.totals.matches));
    field("joins", std::to_string(s.totals.joins));
    field("reconnects", std::to_string(s.totals.reconnects));
    field("invitations", std::to_string(s.totals.invitations));
    field("invitations_joined", std::to_string(s.totals.invitations_joined));
    field("peak_connections", std::to_string(s.peak_connections));
    field("peak_rooms", std::to_string(s.peak_rooms));
    field("signal_bytes", std::to_string(s.totals.signal_bytes));
    field("unique_ips_min", unique(s.unique_min));
    field("unique_ips_max", unique(s.unique_max));
    field("unique_ips_capped", s.unique_capped ? "true" : "false");
    return text + "\n}\n";
}
std::optional<DayStatistics> decode_day(Day day, std::string_view text) {
    // Only this program writes these files, one field per line, so reading a value and encoding the result again proves the
    // whole text: a missing, extra, repeated or reordered field does not give the same bytes back.
    const auto value = [&](std::string_view name) -> std::string_view {
        const auto key = "\n  \"" + std::string(name) + "\": ";
        const auto at = text.find(key);
        if (at == std::string_view::npos) return {};
        const auto rest = text.substr(at + key.size());
        return rest.substr(0, rest.find_first_of(",\n"));
    };
    DayStatistics s;
    bool good = text.size() <= file_max;
    const auto count = [&](std::string_view name, std::uint64_t& out) { const auto parsed = digits(value(name)); good = good && parsed; out = parsed.value_or(0); };
    s.complete = value("complete") == "true";
    count("restarts", s.restarts); count("rooms", s.totals.rooms); count("matches", s.totals.matches); count("joins", s.totals.joins);
    count("reconnects", s.totals.reconnects); count("invitations", s.totals.invitations); count("invitations_joined", s.totals.invitations_joined);
    count("peak_connections", s.peak_connections); count("peak_rooms", s.peak_rooms); count("signal_bytes", s.totals.signal_bytes);
    s.unique_min = digits(value("unique_ips_min")); s.unique_max = digits(value("unique_ips_max"));
    s.unique_capped = value("unique_ips_capped") == "true";
    if (!good || encode_day(day, s) != text) return {};
    return s;
}
std::optional<DayStatistics> read_day(const std::string& directory, Day day) {
    const auto text = files::read(directory, file_of(day), file_max + 1);
    return text ? decode_day(day, *text) : std::nullopt;
}

RelayStatistics::RelayStatistics(std::string directory, WallClock wall, Warn warn, Time now, UniqueAddresses::Random random)
    : directory_(std::move(directory)), wall_(wall ? std::move(wall) : WallClock(std::chrono::system_clock::now)), warn_(std::move(warn)), addresses_(random) {
    begin(today(), now);
}
RelayStatistics::~RelayStatistics() { write(false); }
void RelayStatistics::begin(Day day, Time now) {
    day_ = day; ++period_;
    addresses_.renew();
    mark_ = last_; peak_connections_ = peak_rooms_ = 0;
    stored_ = {};
    if (auto found = read_day(directory_, day)) { stored_ = *found; ++stored_.restarts; }
    else if (files::exists(directory_, file_of(day)) && warn_)
        warn_(error(1560, "Today's statistics file is not readable; the day is counted again from here"));
    remove_expired();
    write(false);
    next_write_ = now + write_interval;
}
DayStatistics RelayStatistics::current() const {
    auto s = stored_;
    s.totals = sum(stored_.totals, difference(last_, mark_));
    s.peak_connections = std::max(stored_.peak_connections, peak_connections_);
    s.peak_rooms = std::max(stored_.peak_rooms, peak_rooms_);
    const auto counted = addresses_.count();
    if (stored_.restarts == 0) s.unique_min = s.unique_max = counted;
    else if (counted && stored_.unique_min && stored_.unique_max) {
        s.unique_min = std::max(*stored_.unique_min, *counted); s.unique_max = *stored_.unique_max + *counted;
    } else s.unique_min = s.unique_max = std::nullopt;
    s.unique_capped = stored_.unique_capped || addresses_.full();
    return s;
}
void RelayStatistics::update(const RelayTotals& totals, std::size_t connections, std::size_t rooms, Time now) {
    last_ = totals;
    // Any other date starts another day, also after the clock was set back: the key never outlives its date.
    if (const auto day = today(); day != day_) { write(true); begin(day, now); }
    peak_connections_ = std::max<std::uint64_t>(peak_connections_, connections);
    peak_rooms_ = std::max<std::uint64_t>(peak_rooms_, rooms);
    if (now >= next_write_) { write(false); next_write_ = now + write_interval; }
}
void RelayStatistics::write(bool complete) {
    auto s = current(); s.complete = complete;
    const bool written = files::replace(directory_, file_of(day_), encode_day(day_, s)); // readers see the old file or the new one
    if (!written && !failing_ && warn_) warn_(error(1560, "Cannot write the statistics file; the service continues without it"));
    failing_ = !written;
}
void RelayStatistics::remove_expired() const {
    for (const auto& name : files::names(directory_))
        if (const auto day = day_of(name); day && day_ - *day > retention) files::remove(directory_, name);
}

std::string statistics_table(const std::string& directory, std::chrono::system_clock::time_point now) {
    const auto today = std::chrono::floor<std::chrono::days>(now);
    std::string text = "date (UTC)   rooms matches  joins reconnects invites joined peak-conn peak-rooms signal-MB  unique-IPs\n";
    for (auto day = today - std::chrono::days(14); day <= today; day += std::chrono::days(1)) {
        const auto s = read_day(directory, day);
        if (!s) continue;
        text += day_text(day) + right(std::to_string(s->totals.rooms), 8) + right(std::to_string(s->totals.matches), 8)
            + right(std::to_string(s->totals.joins), 7) + right(std::to_string(s->totals.reconnects), 11) + right(std::to_string(s->totals.invitations), 8)
            + right(std::to_string(s->totals.invitations_joined), 7) + right(std::to_string(s->peak_connections), 10)
            + right(std::to_string(s->peak_rooms), 11) + right(megabytes(s->totals.signal_bytes), 10) + "  " + unique_text(*s);
        if (s->restarts != 0) text += " (" + std::to_string(s->restarts) + (s->restarts == 1 ? " restart)" : " restarts)");
        if (day == today) text += " (so far)"; else if (!s->complete) text += " (incomplete day)";
        text += "\n";
    }
    return text + "Game traffic and relayed/direct are not visible to this service.\n";
}
std::string statistics_line(const std::string& directory, std::chrono::system_clock::time_point now) {
    const auto day = std::chrono::floor<std::chrono::days>(now) - std::chrono::days(1);
    const auto text = "EAWR relay " + day_text(day) + " (UTC): ";
    const auto s = read_day(directory, day);
    if (!s) return text + "no statistics for this day\n";
    const auto n = [](std::uint64_t value) { return std::to_string(value); };
    return text + n(s->totals.rooms) + " rooms, " + n(s->totals.matches) + " matches, " + n(s->totals.joins) + " joins, "
        + n(s->totals.reconnects) + " reconnects, " + n(s->totals.invitations) + " invitations (" + n(s->totals.invitations_joined) + " joined), peak "
        + n(s->peak_connections) + " connections and " + n(s->peak_rooms) + " rooms, " + megabytes(s->totals.signal_bytes) + " MB signalling, "
        + unique_text(*s) + " unique IPs" + (s->complete ? "" : " (incomplete day)") + "\n";
}
} // namespace eawr::net::relay
