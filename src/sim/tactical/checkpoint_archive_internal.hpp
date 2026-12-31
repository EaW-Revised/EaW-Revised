#pragma once

#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/shared_list.hpp"

#include <bit>
#include <array>
#include <concepts>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <tuple>
#include <vector>

namespace eawr::sim::tactical::checkpoint_detail {

inline constexpr std::size_t byte_limit = 64U * 1024U * 1024U;
struct Invalid : std::runtime_error { using std::runtime_error::runtime_error; };
struct Access;

// Explicit field lists below define the wire format; object memory and pointers never do.
template <class T> struct Fields;

class Writer {
public:
    static constexpr bool reading = false;
    bool space_fleet_grouping = false;
    bool parking_sides = true;
    bool fire_range_bonuses = false;
    bool script_invulnerable = false; // TL-03: domains 19 and 20
    bool hold_fire = false; // Prevent_All_Fire: child-state versions 45 and up
    bool suspended_locomotor = false;
    bool script_view = false; // Lua Hide / Set_Selectable: +64 on the domain, each unit then carries its optional view flags
    bool final_facing = false; // MV-40: domains 33 to 36, each order and queued leg then carries its final facing
    bool random_hardpoints = false; // WAD-27: +32 on the domain, each projectile then carries its random-hardpoint flag
    bool combat_mods = false; // +128 on the domain, each projectile then carries its combat modifier
    bool accelerating_projectiles = false; // WPJ-08: +32768 on the domain, each projectile then carries its acceleration
    bool deploy_poses = false; // WDP-02: +8 on the domain, each ability state then carries its optional deploy clip
    bool squadron_group_orders = false; // FM-28: +512 on the domain, each squadron state then carries its optional group order
    bool attack_detours = false; // OR-29: +1024 on the domain, each order then carries its optional detour point
    bool pending_creations = false; // TL-20: +2048 on the domain, the state then carries the waiting script reinforcements
    bool departures = false; // TL-22: +4096 on the domain, the state then carries the units flying out
    bool held_positions = false; // EX-63: +8192 on the domain, each carried object then carries its optional held position
    bool reveal_switches = false; // TL-29: +65536 on the domain, each unit's script flags then carry its reveal disable counter
    bool arrival_holds = false; // TL-16: +262144 on the domain, each arrival then carries its hold
    bool fire_handoffs = false; // T-10: +16384 on the domain, each combat state then carries its weapon handoff and formation flag
    bool sensor_jams = false; // FC-78: +131072 on the domain, the state then carries the jamming stamps
    bool ordered_handoffs = false; // A-02: +524288 on the domain, each combat state then carries its attack order's hardpoint handoff
    bool turret_power_ups = false; // FC-61: +2097152 on the domain, each ordinary turret then carries its power-up wait
    bool beaten_players = false; // PU-06: +67108864 on the domain, the state then carries the accounts beaten on land
    std::vector<std::uint8_t> bytes;
    template <class... T> void operator()(const T&... values) { (value(values), ...); }
    template <std::integral T> void value(T input) {
        if (bytes.size() > byte_limit - sizeof(T)) throw Invalid("state exceeds byte budget");
        if constexpr (std::same_as<T, bool>) bytes.push_back(input ? 1U : 0U);
        else {
            auto bits = static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<T>>(input));
            const auto at = bytes.size();
            bytes.resize(at + sizeof(T));
            for (std::size_t i = 0; i < sizeof(T); ++i) {
                bytes[at + i] = static_cast<std::uint8_t>(bits & 255U);
                bits >>= 8U;
            }
        }
    }
    template <class T> requires std::is_enum_v<T> void value(T input) { value(static_cast<std::underlying_type_t<T>>(input)); }
    void value(math::Fixed input) { value(input.raw()); }
    template <class T> void value(const std::optional<T>& input) { value(input.has_value()); if (input) value(*input); }
    template <class T> void value(const std::shared_ptr<T>& input) { value(static_cast<bool>(input)); if (input) value(*input); }
    template <class... T> void value(const std::tuple<T...>& input) { std::apply([this](const auto&... v) { (*this)(v...); }, input); }
    template <class A, class B> void value(const std::pair<A, B>& input) { (*this)(input.first, input.second); }
    template <class T, std::size_t N> void value(const std::array<T, N>& input) { for (const auto& v : input) value(v); }
    template <class T, std::size_t N> void value(const T (&input)[N]) { for (const auto& v : input) value(v); }
    // Materialize packed bits so the archive never dispatches on a library proxy type.
    void value(const std::vector<bool>& input) { value(static_cast<std::uint64_t>(input.size())); for (const bool v : input) value(v); }
    template <class T> void value(const std::vector<T>& input) { value(static_cast<std::uint64_t>(input.size())); for (const auto& v : input) value(v); }
    // The same bytes as the vector it holds.
    template <class T> void value(const SharedList<T>& input) { value(static_cast<std::uint64_t>(input.size())); for (const auto& v : input) value(v); }
    template <class K, class V, class C, class A> void value(const std::map<K, V, C, A>& input) { value(static_cast<std::uint64_t>(input.size())); for (const auto& v : input) value(v); }
    template <class T> void value(const std::set<T>& input) { value(static_cast<std::uint64_t>(input.size())); for (const auto& v : input) value(v); }
    template <class... T> void value(const std::variant<T...>& input) { value(static_cast<std::uint32_t>(input.index())); std::visit([this](const auto& v) { this->value(v); }, input); }
    void value(const std::string& input) { value(static_cast<std::uint64_t>(input.size())); for (const auto c : input) value(static_cast<std::uint8_t>(c)); }
    template <class T> requires (!std::integral<T> && !std::is_enum_v<T>) void value(const T& input) { Fields<T>::apply(*this, input); }
};

class Reader {
public:
    static constexpr bool reading = true;
    bool space_fleet_grouping = false;
    bool parking_sides = true;
    bool fire_range_bonuses = false;
    bool script_invulnerable = false; // TL-03: domains 19 and 20
    bool hold_fire = false; // Prevent_All_Fire: child-state versions 45 and up
    bool suspended_locomotor = false;
    bool script_view = false; // Lua Hide / Set_Selectable: +64 on the domain, each unit then carries its optional view flags
    bool final_facing = false; // MV-40: domains 33 to 36, each order and queued leg then carries its final facing
    bool random_hardpoints = false; // WAD-27: +32 on the domain, each projectile then carries its random-hardpoint flag
    bool combat_mods = false; // +128 on the domain, each projectile then carries its combat modifier
    bool accelerating_projectiles = false; // WPJ-08: +32768 on the domain, each projectile then carries its acceleration
    bool deploy_poses = false; // WDP-02: +8 on the domain, each ability state then carries its optional deploy clip
    bool squadron_group_orders = false; // FM-28: +512 on the domain, each squadron state then carries its optional group order
    bool attack_detours = false; // OR-29: +1024 on the domain, each order then carries its optional detour point
    bool pending_creations = false; // TL-20: +2048 on the domain, the state then carries the waiting script reinforcements
    bool departures = false; // TL-22: +4096 on the domain, the state then carries the units flying out
    bool held_positions = false; // EX-63: +8192 on the domain, each carried object then carries its optional held position
    bool reveal_switches = false; // TL-29: +65536 on the domain, each unit's script flags then carry its reveal disable counter
    bool arrival_holds = false; // TL-16: +262144 on the domain, each arrival then carries its hold
    bool fire_handoffs = false; // T-10: +16384 on the domain, each combat state then carries its weapon handoff and formation flag
    bool sensor_jams = false; // FC-78: +131072 on the domain, the state then carries the jamming stamps
    bool ordered_handoffs = false; // A-02: +524288 on the domain, each combat state then carries its attack order's hardpoint handoff
    bool turret_power_ups = false; // FC-61: +2097152 on the domain, each ordinary turret then carries its power-up wait
    bool beaten_players = false; // PU-06: +67108864 on the domain, the state then carries the accounts beaten on land
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) { if (bytes.size() > byte_limit) throw Invalid("state exceeds byte budget"); }
    template <class... T> void operator()(T&... values) { (value(values), ...); }
    [[nodiscard]] std::size_t remaining() const { return bytes_.size() - cursor_; }
    template <std::integral T> void value(T& output) {
        if (remaining() < sizeof(T)) throw Invalid("truncated state field");
        if constexpr (std::same_as<T, bool>) {
            const auto bit = bytes_[cursor_++];
            if (bit > 1U) throw Invalid("noncanonical boolean");
            output = bit != 0U;
        } else {
            std::uint64_t bits = 0;
            for (std::size_t i = 0; i < sizeof(T); ++i) bits |= static_cast<std::uint64_t>(bytes_[cursor_++]) << (8U * i);
            output = std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(bits));
        }
    }
    template <class T> requires std::is_enum_v<T> void value(T& output) { std::underlying_type_t<T> bits{}; value(bits); output = static_cast<T>(bits); }
    void value(math::Fixed& output) { std::int64_t bits{}; value(bits); output = math::Fixed::from_raw(bits); }
    template <class T> void value(std::optional<T>& output) { bool present{}; value(present); if (present) { output.emplace(T{}); value(*output); } else output.reset(); }
    template <class T> void value(std::shared_ptr<T>& output) { bool present{}; value(present); if (present) { allocation(1U, sizeof(T) + 32U); auto v = std::make_shared<std::remove_const_t<T>>(); value(*v); output = std::move(v); } else output.reset(); }
    template <class... T> void value(std::tuple<T...>& output) { std::apply([this](auto&... v) { (*this)(v...); }, output); }
    template <class A, class B> void value(std::pair<A, B>& output) { (*this)(output.first, output.second); }
    template <class T, std::size_t N> void value(std::array<T, N>& output) { for (auto& v : output) value(v); }
    template <class T, std::size_t N> void value(T (&output)[N]) { for (auto& v : output) value(v); }
    // Byte-wide elements (u8 blobs, strings) may use the whole byte budget; wider rows are bounded by an eighth of it.
    std::uint64_t count(std::size_t limit = byte_limit / 8U) { std::uint64_t n{}; value(n); if (n > remaining() || n > limit) throw Invalid("state count exceeds remaining byte budget"); return n; }
    void value(std::vector<bool>& output) { const auto n = count(byte_limit); allocation(n, sizeof(bool)); output.clear(); for (std::uint64_t i = 0; i < n; ++i) { bool v{}; value(v); output.push_back(v); } }
    template <class T> void value(std::vector<T>& output) { const auto n = count(sizeof(T) == 1U ? byte_limit : byte_limit / 8U); allocation(n, sizeof(T)); output.clear(); for (std::uint64_t i = 0; i < n; ++i) { T v{}; value(v); output.push_back(std::move(v)); } }
    template <class T> void value(SharedList<T>& output) { std::vector<T> rows; value(rows); output = std::move(rows); }
    template <class K, class V, class C, class A> void value(std::map<K, V, C, A>& output) { const auto n = count(); allocation(n, sizeof(K) + sizeof(V) + 32U); output.clear(); for (std::uint64_t i = 0; i < n; ++i) { K k{}; V v{}; (*this)(k, v); if (!output.empty() && !output.key_comp()(output.rbegin()->first, k)) throw Invalid("unordered state map"); output.emplace(std::move(k), std::move(v)); } }
    template <class T> void value(std::set<T>& output) { const auto n = count(); allocation(n, sizeof(T) + 32U); output.clear(); for (std::uint64_t i = 0; i < n; ++i) { T v{}; value(v); if (!output.empty() && !(*output.rbegin() < v)) throw Invalid("unordered state set"); output.insert(std::move(v)); } }
    template <std::size_t I = 0, class... T> void alternative(std::uint32_t tag, std::variant<T...>& output) { if constexpr (I < sizeof...(T)) { if (tag == I) { output.template emplace<I>(); value(std::get<I>(output)); } else alternative<I + 1>(tag, output); } else throw Invalid("unknown state variant"); }
    template <class... T> void value(std::variant<T...>& output) { std::uint32_t tag{}; value(tag); alternative(tag, output); }
    void value(std::string& output) { const auto n = count(byte_limit); allocation(n, sizeof(char)); output.clear(); for (std::uint64_t i = 0; i < n; ++i) { std::uint8_t c{}; value(c); output.push_back(static_cast<char>(c)); } }
    template <class T> requires (!std::integral<T> && !std::is_enum_v<T>) void value(T& output) {
        if (++depth_ > 64U) throw Invalid("state nesting exceeds depth budget");
        Fields<T>::apply(*this, output);
        --depth_;
    }
private:
    void allocation(std::uint64_t count, std::size_t width) {
        if (count > (4U * byte_limit - allocated_) / width) throw Invalid("decoded state exceeds memory budget");
        allocated_ += static_cast<std::size_t>(count) * width;
    }
    std::span<const std::uint8_t> bytes_;
    std::size_t cursor_{};
    std::size_t allocated_{}, depth_{};
};

} // namespace eawr::sim::tactical::checkpoint_detail
