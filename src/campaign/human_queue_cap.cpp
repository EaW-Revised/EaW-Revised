#include "eawr/campaign/live_setup.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/sim/galactic/production.hpp"

#include <string>

namespace eawr::campaign {
namespace {
core::Result<std::uint32_t> refuse_cap(const std::string& message) {
    core::Diagnostic d;
    d.code = std::string(sim::galactic::diagnostic_codes::invalid_setup);
    d.message = "stock campaign setup: " + message;
    return core::Result<std::uint32_t>::failure(std::move(d));
}
} // namespace
core::Result<std::uint32_t> galactic_human_queue_cap(const std::optional<std::string_view> authored) {
    // PU-14 (debug build, AU-82 / ET-T052): the original's built-in default is 5 and holds whenever the data does not set the
    // constant (stock does not; a mod's GameConstants replaces the stock file, so an omitted tag is the built-in default too).
    // WGEP-27 and WPR-30 carry the same value for the galactic queue.
    constexpr std::uint32_t code_default = 5;
    constexpr std::int32_t supported_maximum = 62; // validate_production rejects 63 and above
    if (!authored || data::retail::is_placeholder(*authored)) return core::Result<std::uint32_t>::success(code_default);
    // The retail signed-integer reader (the one the tactical queue uses, PU-14): blanks, a sign, then digits.
    const auto value = data::retail::integer_constant(*authored);
    if (value < 1 || value > supported_maximum)
        return refuse_cap("Max_Build_Queue " + std::string(*authored) + " is outside the supported galactic queue cap 1.."
            + std::to_string(supported_maximum));
    return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(value));
}
} // namespace eawr::campaign
