#pragma once

#include "notice_text.hpp"
#include "eawr/net/seat_claim.hpp"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::viewer::galactic {
// Hot join: what a new person reads who chooses a faction of a running campaign, as pure text (tests read it without Godot). Our own addition.
struct SeatOfferWords { std::string choose, taken, free_seat, beside, computer; };
inline constexpr std::array<std::string_view, 5> seat_offer_word_keys{
    "TEXT_EAWR_JOIN_PICK", "TEXT_EAWR_JOIN_PICK_TAKEN", "TEXT_EAWR_JOIN_PICK_FREE", "TEXT_EAWR_JOIN_PICK_BESIDE", "TEXT_EAWR_JOIN_PICK_COMPUTER"};
template <class Text>
[[nodiscard]] inline SeatOfferWords seat_offer_words(const Text& text) {
    SeatOfferWords words;
    std::string* const fields[]{&words.choose, &words.taken, &words.free_seat, &words.beside, &words.computer};
    for (std::size_t index = 0; index < seat_offer_word_keys.size(); ++index) {
        std::string value = text(seat_offer_word_keys[index]);
        *fields[index] = value.empty() ? std::string(seat_offer_word_keys[index]) : std::move(value);
    }
    return words;
}
// `faction`: the name as the players of this language read it.
[[nodiscard]] inline std::string seat_offer_caption(const SeatOfferWords& words, const net::SeatOfferKind kind, const std::string& faction) {
    const auto& format = kind == net::SeatOfferKind::free_seat ? words.free_seat : kind == net::SeatOfferKind::beside_players ? words.beside : words.computer;
    return expand_printf_notice(format, std::span<const std::string>(&faction, 1));
}
} // namespace eawr::viewer::galactic
