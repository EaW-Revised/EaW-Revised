# Build-tray Lua functions (EawrTray)

A project addition, not part of the original game's Lua. A mod's **galactic story script** can leave types off one
player's build bar and build tray, and light its own filter buttons. Only that player's screen changes: no unit is
locked, nothing is spawned, and the AI, the tech tree and story locks are untouched. It works while the galaxy is
paused. Battles have no build tray, so there is nothing to filter there.

The functions exist only in this engine. Keep the mod's own path behind `if EawrTray then ... else ... end` so the mod
still runs in the original game.

## Functions the mod calls

| Function | Effect |
|---|---|
| `EawrTray.Hide_Types(player, types [, seat])` | Replaces the list of types hidden from `player`'s bar and tray. `types` is a list of type names or type objects; `{}` or `nil` shows everything again. |
| `EawrTray.Set_Selected(player, component, true/false [, seat])` | Draws the command-bar control `component` lit or unlit. |

- `player` is a player object. The optional `seat` is a number a callback received: it names one person's screen, which
  matters in co-op. Without it, everyone playing `player` gets the change. A seat that is not in the game, or an AI
  player, changes nothing.
- Prefer type names. In a galactic story script `Find_Object_Type` gives nil for a type the campaign has not placed yet,
  so a list built from type objects can come out short, or empty, and an empty list shows everything.
- Both are write-only and return nothing. Nothing reads the hidden list or the lit state back.
- A nil, wrong-type or unknown argument makes that call (or that list entry) do nothing and logs one script warning. It
  never ends a script.
- In any other script (AI, object, battle or scoring) the two functions do nothing and log one warning.
- A filter that hides everything keeps the tray's handle; the open tray is then empty.

## Functions the mod defines

| Function | When the engine calls it |
|---|---|
| `EawrTray_On_Click(component, player, seat)` | A player clicked a control that a `STORY_CLICK_GUI` event of the loaded plots names. It runs in the same step as the click, so a paused galaxy needs no second order and no unpause. |
| `EawrTray_On_Refresh(player, seat)` | A person's screen started or came back: a new game, a loaded save, a rejoin or a hot join. Apply the chosen filter again. |

- The engine calls them in every running script of a sub-plot that `player` owns, like that player's story events. A
  script that does not define them is not affected.
- A click raised by `FORCE_CLICK_GUI` is not a player's click and calls nothing.

## Saving, loading and multiplayer

The engine saves neither the hidden list nor the lit state. Keep the choice in an ordinary script variable (it is saved
with the script and is the same on every computer) and apply it again in `EawrTray_On_Refresh`.

The click itself is an ordinary player order, as every mod button is, so all computers run the callback at the same
step. Only the matching screen applies `Hide_Types` and `Set_Selected`; neither takes part in the simulation, a replay,
a save or a state hash.

While a battle is being fought the galactic story scripts wait: a click or refresh of a player who stayed out of it
takes effect when the battle ends, like the mod's other buttons.

The `seat` number belongs to the seat, not to the person: after a save is loaded with different people, a choice kept
per seat follows the seat.

## Sample

```lua
-- In the mod's story filter script; each button already has a STORY_CLICK_GUI event.
units   = require("MyUnitTable")   -- { {name="X", cat="Capital"}, ... }: type names, not type objects
buttons = { b_my_capitals = "Capital", b_my_frigates = "Frigate" }
chosen  = {}                       -- per seat, saved with the script

function Show_Filter(player, seat)
  local hide, cat = {}, chosen[seat]
  if cat then
    for _, u in pairs(units) do if u.cat ~= cat then table.insert(hide, u.name) end end
  end
  EawrTray.Hide_Types(player, hide, seat)
  for button, c in pairs(buttons) do EawrTray.Set_Selected(player, button, c == cat, seat) end
end

function EawrTray_On_Click(component, player, seat)
  local cat = buttons[component]
  if not cat then return end
  if chosen[seat] == cat then chosen[seat] = nil else chosen[seat] = cat end  -- second click clears
  Show_Filter(player, seat)
end

function EawrTray_On_Refresh(player, seat) Show_Filter(player, seat) end
```

`component` is the control's name as the command bar's XML writes it.

## How it is built

- A content whose script modules name `EawrTray` gets the two functions in every script host, doing nothing; the
  galactic story host replaces them (`src/campaign/galactic_story_tray.cpp`). A content that never names it gets no
  binding, so its saves and state hashes are those of a build without the feature. The callbacks and the refresh order
  are likewise used only when a script names them.
- The requests travel with the story's other screen requests (`story::Consumer::tray`) and are applied by
  `apps/viewer/src/galactic/tray_script_state.hpp`.
- The refresh is galactic session opcode 69 (`tray_refresh`, `docs/galactic-replay-format.md`).
- Not offered: sorting the list.
