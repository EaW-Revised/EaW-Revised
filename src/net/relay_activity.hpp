#pragma once

#include "eawr/net/relay_server.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

// What the relay tells its operator about its own work (#3738): one line per session or room event, and once a minute the
// nonzero counts of TURN credentials and refused clients. A line holds fixed words and numbers of this process only, never a
// code, name, identity, address, username or secret: sessions and rooms are numbered in the order they opened.
namespace eawr::net::relay {
enum class TurnActivity : std::uint8_t { issued, renewed, revoked, failed, count };
enum class Refusal : std::uint8_t { connections_per_ip, accept_rate, unpaired_sessions, capacity, count };

class ActivityLog {
public:
    using Time = RelayServer::Clock::time_point;
    using Emit = std::function<void(const std::string&)>;
    // Clients cause events, so a flood of them must not fill the operator's disk.
    static constexpr std::size_t events_per_minute = 240;
    ActivityLog(Emit emit, std::string provider, Time now) : emit_(std::move(emit)), provider_(std::move(provider)), window_(now) {}
    void turn(TurnActivity kind) { ++turns_[static_cast<std::size_t>(kind)]; }
    void refused(Refusal kind) { ++refusals_[static_cast<std::size_t>(kind)]; }
    void event(const std::string& line) {
        if (!emit_) return;
        if (++events_ > events_per_minute) ++suppressed_; else emit_(line);
    }
    void refresh(Time now) {
        if (now - window_ < std::chrono::minutes(1)) return;
        flush(); window_ = now;
    }
    void flush() {
        if (emit_ && any(turns_))
            emit_("turn credentials issued=" + std::to_string(turns_[0]) + " renewed=" + std::to_string(turns_[1])
                + " revoked=" + std::to_string(turns_[2]) + " failed=" + std::to_string(turns_[3]) + " (provider " + provider_ + ")");
        if (emit_ && any(refusals_))
            emit_("refused connections_per_ip=" + std::to_string(refusals_[0]) + " accept_rate=" + std::to_string(refusals_[1])
                + " unpaired_sessions=" + std::to_string(refusals_[2]) + " capacity=" + std::to_string(refusals_[3]));
        if (emit_ && suppressed_ != 0) emit_("activity lines suppressed=" + std::to_string(suppressed_));
        turns_ = {}; refusals_ = {}; events_ = 0; suppressed_ = 0;
    }
private:
    template <class Counts> static bool any(const Counts& counts) {
        for (const auto value : counts) if (value != 0) return true;
        return false;
    }
    Emit emit_;
    std::string provider_;
    Time window_;
    std::array<std::uint64_t, static_cast<std::size_t>(TurnActivity::count)> turns_{};
    std::array<std::uint64_t, static_cast<std::size_t>(Refusal::count)> refusals_{};
    std::size_t events_{}, suppressed_{};
};
} // namespace eawr::net::relay
