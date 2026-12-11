#pragma once

// The galaxy HUD's overlay layers: the canvas z step of each overlay inside the HUD (#9387, owner 12-03: the droid's
// notification bubble never covers a tooltip or hover card, as in retail). Retail draws components by `Base_Layer`: the
// advisor popup's back (`help_back`) and text (`text_galactic_help`) sit on layer 5, the hover encyclopedia's back
// (`encyclopedia_back`) on 9 and the pointer tooltips' (`tooltip_back`) on 10, so a card or tooltip always covers the
// bubble. The advisor reads its layer from `help_back`; the numbers below are the stock values of the three, used for
// the overlays that take no layer from the data and as the advisor's fallback when a data set has none.
namespace eawr::viewer::galactic::hud_layer {

inline constexpr int advisor_popup = 5;  // the droid's notification bubble (back, edge, glow, connector, text)
inline constexpr int hover_card = 9;     // fleet-stack, queue and planet encyclopedia cards, corruption hover card
inline constexpr int tooltip = 10;       // construction, hero and planet pointer tooltips
// WGUI-189: the battle zoom's black, an absolute depth. It is over the whole galaxy HUD and a drag preview (100), and
// below the battle dialog (110), which it must never hide.
inline constexpr int screen_fade = 105;

// Tooltips and hover cards draw above the notification bubble, whatever order the nodes were added in.
static_assert(advisor_popup < hover_card && hover_card < tooltip, "hover cards and tooltips draw above the advisor bubble");
static_assert(tooltip < screen_fade, "the battle zoom's black covers the HUD overlays");

} // namespace eawr::viewer::galactic::hud_layer
