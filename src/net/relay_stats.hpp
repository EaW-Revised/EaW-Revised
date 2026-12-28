#pragma once

#include "eawr/net/relay_server.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>

// Daily counts for the operator (docs/deploy/relay-server.md, "Daily statistics"). One small file per UTC day holds counts and
// nothing else. A client address is never written, logged or kept: it only marks "seen today" as a keyed hash in memory, and
// the random key and the hashes are dropped when the UTC day ends.
namespace eawr::net::relay {
// Events since the process started; they only grow. The statistics take the difference from one look to the next.
struct RelayTotals {
    std::uint64_t rooms{}, matches{}, joins{}, reconnects{}, invitations{}, invitations_joined{}, signal_bytes{};
};

// How many different addresses used the service since the last renew(). Memory is bounded by `limit`.
class UniqueAddresses {
public:
    static constexpr std::size_t limit = 65536;
    // Fills the key; false means no secure randomness, and then nothing is counted (there is no weaker fallback).
    using Random = bool (*)(std::array<std::uint8_t, 32>&);
    explicit UniqueAddresses(Random random = nullptr);
    ~UniqueAddresses();
    UniqueAddresses(const UniqueAddresses&) = delete;
    UniqueAddresses& operator=(const UniqueAddresses&) = delete;
    void renew();
    void add(std::string_view address);
    // Empty when they could not be counted.
    std::optional<std::uint64_t> count() const { return usable_ ? std::optional<std::uint64_t>(seen_.size()) : std::nullopt; }
    bool full() const { return full_; }
private:
    void forget();
    Random random_;
    std::array<std::uint8_t, 32> key_{};
    std::set<std::array<std::uint8_t, 16>> seen_;
    bool usable_{}, full_{};
};

struct DayStatistics {
    bool complete{};                // the service was running when the day ended
    std::uint64_t restarts{};       // times the counting was taken up again within the day
    RelayTotals totals;
    std::uint64_t peak_connections{}, peak_rooms{};
    // A new key cannot recognise addresses counted under the old one: after a restart the number lies between these two.
    std::optional<std::uint64_t> unique_min, unique_max;
    bool unique_capped{};           // more than UniqueAddresses::limit; the numbers are lower bounds
};
std::string day_text(std::chrono::sys_days day);
std::string encode_day(std::chrono::sys_days day, const DayStatistics&);
// Strict: every field exactly once, for exactly this day, or nothing.
std::optional<DayStatistics> decode_day(std::chrono::sys_days day, std::string_view text);
std::optional<DayStatistics> read_day(const std::string& directory, std::chrono::sys_days day);

class RelayStatistics {
public:
    using Time = RelayServer::Clock::time_point;
    using WallClock = decltype(RelayServerOptions::stats_clock);
    using Warn = decltype(RelayServerOptions::diagnostics);
    static constexpr std::chrono::minutes write_interval{5};
    static constexpr std::chrono::days retention{400};
    RelayStatistics(std::string directory, WallClock wall, Warn warn, Time now, UniqueAddresses::Random random = nullptr);
    ~RelayStatistics(); // a clean stop writes the day so far
    RelayStatistics(const RelayStatistics&) = delete;
    RelayStatistics& operator=(const RelayStatistics&) = delete;
    // Changes with every new key: a connection still open then has to be marked again.
    std::uint64_t period() const { return period_; }
    void seen(std::string_view address) { addresses_.add(address); }
    void update(const RelayTotals& totals, std::size_t connections, std::size_t rooms, Time now);
private:
    void begin(std::chrono::sys_days day, Time now);
    void write(bool complete);
    void remove_expired() const;
    DayStatistics current() const;
    std::chrono::sys_days today() const { return std::chrono::floor<std::chrono::days>(wall_()); }
    std::string directory_;
    WallClock wall_;
    Warn warn_;
    UniqueAddresses addresses_;
    std::chrono::sys_days day_{};
    DayStatistics stored_; // what the file already held when this process took the day up
    RelayTotals mark_, last_;
    std::uint64_t peak_connections_{}, peak_rooms_{}, period_{};
    Time next_write_{};
    bool failing_{};
};

// Read-only reports of the statistics directory.
std::string statistics_table(const std::string& directory, std::chrono::system_clock::time_point now);
std::string statistics_line(const std::string& directory, std::chrono::system_clock::time_point now); // yesterday
} // namespace eawr::net::relay
