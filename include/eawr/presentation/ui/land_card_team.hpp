#pragma once

#include "eawr/units/land_companies.hpp"

#include <optional>
#include <string>

namespace eawr::presentation::ui {

// L-2: the identity on the one card of a land company's team, or none when the company forms no team:
// each member is then its own unit, and its card, name and description are the member type's own.
// Only Create_Team on the members forms a team; the company's Is_Homogeneous does not split one.
[[nodiscard]] inline std::optional<std::string> land_card_team(const units::LandCompany& company) {
    const auto plan = units::plan_land_company(company);
    if (plan && !plan->members.empty() && !plan->forms_squads) return std::nullopt;
    if (company.team_type_authored && !company.team_type.empty()) return company.team_type;
    if (company.direct_object && !company.members.empty()) return company.members.front().type;
    return company.id;
}

} // namespace eawr::presentation::ui
