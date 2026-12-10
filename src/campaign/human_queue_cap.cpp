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
    // Retail honours any cap, but its save format breaks once a planet's queue reaches 63 entries (WGEP-174), so a cap above 62 is
    // refused at setup; validate_production rejects 63 and above for the same reason.
    constexpr std::int32_t supported_maximum = 62;
    if (!authored || data::retail::is_placeholder(*authored)) return core::Result<std::uint32_t>::success(code_default);
    // The retail signed-integer reader (the one the tactical queue uses, PU-14): blanks, a sign, then digits.
    const auto value = data::retail::integer_constant(*authored);
    // Retail compares the queue length with the signed cap before payment, so zero and negative caps refuse every human buy and
    // are accepted here (WGEP-174); the unsigned effective cap represents them as 0, which refuses the same way.
    if (value > supported_maximum)
        return refuse_cap("Max_Build_Queue " + std::string(*authored) + " is above the supported galactic queue cap "
            + std::to_string(supported_maximum) + " (the original's saves break once a queue holds 63 entries)");
    return core::Result<std::uint32_t>::success(value < 0 ? 0u : static_cast<std::uint32_t>(value));
}
} // namespace eawr::campaign
