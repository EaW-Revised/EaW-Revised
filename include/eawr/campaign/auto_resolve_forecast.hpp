#pragma once

#include "eawr/sim/galactic/types.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {

struct ForecastText {
    std::string key;
    std::string_view english;
    friend bool operator==(const ForecastText&, const ForecastText&) = default;
};
inline const ForecastText forecast_changed{"TEXT_AR_CHANGED", "Forces or battle rules changed. Check the new forecast."};
inline const ForecastText forecast_upset{"TEXT_AR_UPSET", "Our fleet will win despite its lower starting strength."};
inline const ForecastText forecast_land_upset{"TEXT_AR_LAND_UPSET", "Our troops will win despite their lower starting strength."};
inline const ForecastText forecast_reversal{"TEXT_AR_REVERSAL", "Our greater starting strength will not be enough."};
inline const ForecastText forecast_wait{"TEXT_AR_WAIT", "Calculating battle outcome..."};
inline const ForecastText forecast_losses[]{
    {"TEXT_AR_LOW", "Low"}, {"TEXT_AR_MEDIUM", "Medium"}, {"TEXT_AR_HIGH", "High"}};
inline const ForecastText forecast_wins[]{
    {"TEXT_AR_HEROIC", "Heroic victory"}, {"TEXT_AR_DECISIVE", "Decisive victory"},
    {"TEXT_AR_PYRRHIC", "Pyrrhic victory"}, {"TEXT_AR_CLOSE", "Close victory"}};
inline const ForecastText forecast_defeats[]{
    {"TEXT_AR_CRUSHED", "Crushing defeat"}, {"TEXT_AR_ROUTED", "Decisive defeat"},
    {"TEXT_AR_VALIANT", "Valiant defeat"}, {"TEXT_AR_BEATEN", "Close defeat"}};

struct ForecastUnit {
    sim::galactic::TypeId type{}; // zero denotes the enemy total, without an icon or hero detail
    std::size_t count{};
    bool hero{}, station{}; // station: the space station, on land a building
    friend bool operator==(const ForecastUnit&, const ForecastUnit&) = default;
};
struct ForecastSide {
    sim::galactic::PlayerId owner{};
    sim::math::Fixed strength_share{};
    ForecastText losses;
    std::vector<ForecastUnit> units;
    friend bool operator==(const ForecastSide&, const ForecastSide&) = default;
};
class ForecastObservation;
struct AutoResolveForecast {
    enum class Status { ready, original, forced, story, land, fallback, unavailable };
    Status status{Status::unavailable};
    ForecastText verdict{}, comment{};
    // Enemy count is the admitted prompt total and can differ from the solved roster. A land forecast gives no count here.
    ForecastSide player{}, enemy{};
    bool even{}, victory{};
    // A session-local projection source, like the poll itself. Saving and reloading
    // rebuilds it with a new identity but must preserve the same forecast values.
    std::shared_ptr<const ForecastObservation> observation;
    friend bool operator==(const AutoResolveForecast& a, const AutoResolveForecast& b) {
        return a.status == b.status && a.verdict == b.verdict && a.comment == b.comment &&
            a.player == b.player && a.enemy == b.enemy && a.even == b.even && a.victory == b.victory;
    }
};
// The published object identifies its exact, private set of inputs within this session.
// Poll returns null while working. Keep the same object on the order the player clicks.
using ForecastTicket = std::shared_ptr<const AutoResolveForecast>;

} // namespace eawr::campaign
