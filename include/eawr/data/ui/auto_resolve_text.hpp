#pragma once

#include <array>
#include <string_view>

namespace eawr::data::ui {

struct AutoResolveText {
    std::string_view slot, key;
    std::u16string_view english;
};

inline constexpr auto auto_resolve_texts = std::to_array<AutoResolveText>({
    {"low", "TEXT_AR_LOW", u"Low"},
    {"medium", "TEXT_AR_MEDIUM", u"Medium"},
    {"high", "TEXT_AR_HIGH", u"High"},
    {"heroic", "TEXT_AR_HEROIC", u"Heroic victory"},
    {"decisive", "TEXT_AR_DECISIVE", u"Decisive victory"},
    {"pyrrhic", "TEXT_AR_PYRRHIC", u"Pyrrhic victory"},
    {"close", "TEXT_AR_CLOSE", u"Close victory"},
    {"crushing_defeat", "TEXT_AR_CRUSHED", u"Crushing defeat"},
    {"decisive_defeat", "TEXT_AR_ROUTED", u"Decisive defeat"},
    {"valiant_defeat", "TEXT_AR_VALIANT", u"Valiant defeat"},
    {"close_defeat", "TEXT_AR_BEATEN", u"Close defeat"},
    {"superior_loss", "TEXT_AR_REVERSAL", u"Our greater starting strength will not be enough."},
    {"inferior_win", "TEXT_AR_UPSET", u"Our fleet will win despite its lower starting strength."},
    {"heading", "TEXT_AR_HEADING", u"If auto-resolved"},
    {"strength", "TEXT_AR_STRENGTH", u"Strength: {word}"},
    {"uncertain", "TEXT_AR_UNCERTAIN", u"Uncertain"},
    {"unknown", "TEXT_AR_UNKNOWN", u"Unknown"},
    {"stronger", "TEXT_AR_STRONGER", u"Stronger"},
    {"even", "TEXT_AR_EVEN", u"Even"},
    {"weaker", "TEXT_AR_WEAKER", u"Weaker"},
    {"own_fleet", "TEXT_AR_OWN_FLEET", u"Your fleet"},
    {"enemy_fleet", "TEXT_AR_ENEMY_FLEET", u"Enemy fleet"},
    {"own_total", "TEXT_AR_OWN_TOTAL", u"Your fleet - {count} units"},
    {"enemy_total", "TEXT_AR_ENEMY_TOTAL", u"Enemy fleet - {count} units"},
    {"own_single", "TEXT_AR_OWN_SINGLE", u"Your fleet - 1 unit"},
    {"enemy_single", "TEXT_AR_ENEMY_SINGLE", u"Enemy fleet - 1 unit"},
    {"land_own_fleet", "TEXT_AR_LAND_OWN", u"Your troops"},
    {"land_enemy_fleet", "TEXT_AR_LAND_ENEMY", u"Enemy troops"},
    {"land_own_total", "TEXT_AR_LAND_OWN_TOTAL", u"Your troops - {count} units"},
    {"land_enemy_total", "TEXT_AR_LAND_ENEMY_TOTAL", u"Enemy troops - {count} units"},
    {"land_own_single", "TEXT_AR_LAND_OWN_SINGLE", u"Your troops - 1 unit"},
    {"land_enemy_single", "TEXT_AR_LAND_ENEMY_SINGLE", u"Enemy troops - 1 unit"},
    {"land_inferior_win", "TEXT_AR_LAND_UPSET", u"Our troops will win despite their lower starting strength."},
    {"multiplier", "TEXT_AR_MULTIPLIER", u"x{count}"},
    {"more", "TEXT_AR_MORE", u"+{count} more"},
    {"expected_losses", "TEXT_AR_EXPECTED_LOSSES", u"Expected losses"},
    {"yours", "TEXT_AR_YOURS", u"Yours: {band}"},
    {"enemy", "TEXT_AR_ENEMY", u"Enemy: {band}"},
    {"wait", "TEXT_AR_WAIT", u"Calculating battle outcome..."},
    {"changed", "TEXT_AR_CHANGED", u"Forces or battle rules changed. Check the new forecast."},
});

} // namespace eawr::data::ui
