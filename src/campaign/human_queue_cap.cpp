#include "eawr/campaign/live_setup.hpp"
#include "eawr/data/retail_values.hpp"

namespace eawr::campaign {
core::Result<std::uint32_t> galactic_human_queue_cap(const std::optional<std::string_view> authored) {
    // PU-14 (debug build, AU-82 / ET-T052): the original's built-in default is 5 and holds whenever the data does not set the
    // constant (stock does not; a mod's GameConstants replaces the stock file, so an omitted tag is the built-in default too).
    // WGEP-27 and WPR-30 carry the same value for the galactic queue.
    constexpr std::uint32_t code_default = 5;
    if (!authored || data::retail::is_placeholder(*authored)) return core::Result<std::uint32_t>::success(code_default);
    // The retail signed-integer reader (the one the tactical queue uses, PU-14): blanks, a sign, then digits.
    const auto value = data::retail::integer_constant(*authored);
    // Retail compares the queue length with the signed cap before payment, so zero and negative caps refuse every human buy and
    // are accepted here (WGEP-174); the unsigned effective cap represents them as 0, which refuses the same way.
    // There is no upper limit: retail uses a cap of 63 or more as it is, and our saves hold a queue that long (WGEP-174).
    return core::Result<std::uint32_t>::success(value < 0 ? 0u : static_cast<std::uint32_t>(value));
}
} // namespace eawr::campaign
