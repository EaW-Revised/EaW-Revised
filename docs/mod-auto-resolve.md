# Tuning modern auto-resolve

Put `Data/XML/RevisedAutoResolve.xml` in your mod. The [commented example](../tools/revised_auto_resolve/RevisedAutoResolve.xml)
lists every built-in value. Leave the file out to inherit everything. To raise the attack of one
unit by a quarter and disable luck, replace the example name with a unit type from your data.

```xml
<RevisedAutoResolve>
    <Rules luck="0"/>
    <Unit Name="ExampleShip" Attack="1.25"/>
</RevisedAutoResolve>
```

The loader reads the Revised layer first, then the [mod chain](mod-chain-resolution.md) from
lowest to highest priority. Later valid values win, including within a file. Each rule, text
slot, unit attack, unit durability and ordered category pair merges independently.
A submod can set just `<Unit Name="ExampleShip" Durability="1.1"/>` and keep both changes
above. Set a factor to 1 to cancel a lower correction. Copying all defaults resets inherited rules.

## Values

Use the element names shown. Attribute names, types and categories ignore ASCII case.
Use a dot for decimals. The loader converts ratios directly to fixed point with 24 fractional
bits. A fraction ranges from 0 to 1 inclusive.

The table gives the default followed by the allowed range. Counts and times are whole numbers.
A loss for a verdict or casualty label means the fraction of starting unit value lost.

| Rules attribute | Default | Range | Effect |
| --- | --- | --- | --- |
| step_seconds | 1 | 1 to 86400 | Longer steps let units exchange more fire before they can change targets or retreat. |
| default_population | 1 | 1 to 4294967295 | This many population slots are charged for a unit with no population cost. |
| seconds | 600 | 1 to 86400 | Fighting ends after this many seconds even if both fleets survive. |
| recharge_seconds | 3 | 0 to 86400 | When data supplies no interval, each pulse restores the authored amount this often in seconds. Longer intervals slow recharge and zero disables fallback pulses. |
| difficulty | true | true or false | Enable this to apply the battle difficulty adjustments to health, shields and damage when available. |
| focus | 0.50 | Fraction | This share of fire goes directly to the preferred target group before the rest is spread around. |
| quit | 0.40 | Fraction | A weaker side that can retreat may start withdrawing below this share of its starting strength. |
| retreat_fire | 0.50 | Fraction | Attackers keep this share of their fire against a withdrawing fleet. |
| pursuit | 0.50 | Fraction | Higher values make a speed advantage count more when catching retreating transports. |
| catch_threshold | 1 | Above 0 to 100 | Each captured transport uses this much accumulated pursuit, so raising the cost lets more escape. |
| minimum_fire | 0.40 | Fraction | Firepower falls with damage to this floor, which also applies to crippled and pulled-back ships. |
| cripple | 0.10 | Fraction | A ship sharing damage with others can give up hull down to this fraction of its maximum. |
| equal | 0.10 | Fraction | A larger tolerance treats more units as peers for damage sharing and requires a bigger strength gap for retreat. |
| dominance | 2 | Above 1 to 100 | At this stronger-to-weaker strength ratio, luck stops and the stronger fleet tries a reduced-fire battle. |
| trial_fire | 0.75 | Fraction | The stronger fleet uses this fraction of its firepower in the trial. |
| one_sided_loss | 0.20 | Fraction | A trial win with no hero lost counts as one-sided only if the winner loses at most this share of hull. |
| luck | 0.05 | Fraction | This sets the largest random change to each side's firepower. |
| minimum_half_width | 2 | 0 to 1000000 | Smaller half widths are ignored when computing average target sizes. |
| default_cell | 1 | Above 0 to 100 | This damage multiplier fills missing armour or shield table entries. |
| half_width_share | 0.25 | Above 0 to 1 | Larger shares of selection box size make targets wider and easier to hit. |
| default_half_width | 20 | Above 0 to 1000000 | If no type has a usable size, every category uses this half width. Otherwise a category without sizes uses the overall mean. |
| heroic_strength | 0.60 | 0 to 100 | A winner starting at or below this multiple of the opponent's strength qualifies for the heroic loss test. |
| heroic_loss | 0.50 | Fraction | The heroic test accepts losses up to this fraction. |
| upset_strength | 0.80 | 0 to 100 | A winner starting at or below this multiple of enemy strength gets a second chance at a heroic verdict. |
| upset_loss | 0.25 | Fraction | The second heroic test accepts losses up to this fraction. |
| decisive_strength | 1.20 | 0 to 100 | A decisive win requires at least this multiple of enemy starting strength. |
| decisive_loss | 0.25 | Fraction | A decisive win allows losses up to this fraction. |
| pyrrhic_units | 8 | 1 to 4294967295 | A pyrrhic result requires at least this many non-transport units across both sides. |
| pyrrhic_loss | 0.40 | Fraction | Losses above this fraction can make an otherwise close win pyrrhic. |
| low | 0.25 | Fraction | Losses up to this fraction are low. |
| medium | 0.66 | Fraction | Losses above low and up to this fraction are medium, with higher losses labelled high. |
| even_low | 0.45 | Fraction | The player needs at least this share of starting strength for an even bar. |
| even_high | 0.55 | Fraction | The player may have at most this share of starting strength for an even bar. |
| empty_share | 0.50 | Fraction | Each side gets this bar share when both start with zero strength. |

Keep low at or below medium and the even interval inclusive of 0.50.
Both heroic_strength and upset_strength must be strictly below decisive_strength.
A battle allows at most 3600 steps, so seconds cannot exceed 3600 times step_seconds.
The loader checks the combined values after each file. A conflicting pair keeps its
inherited values and the note names both settings.

Luck has full spread while both starting shares lie in the even interval.
Outside that band it shrinks linearly with the strength ratio. Dominance always
disables luck, even for an interval spanning 0 to 1.

## Land battles

A campaign on the modern rules solves its invasions with these settings too. All nine are provisional: none is
calibrated yet. The rules above apply to both kinds of battle, except that `seconds` below replaces the one for space.

| Land attribute | Default | Range | Effect |
| --- | --- | --- | --- |
| half_width_share | 1 | Above 0 to 1 | A larger share of a type's authored ground footprint makes it easier to hit. |
| select_box_share | 0.25 | Fraction | The same share of the selection box, for a type that authors no footprint. |
| minimum_half_width | 0.5 | 0 to 1000000 | Smaller half widths are ignored when computing average target sizes. |
| default_half_width | 8 | Above 0 to 1000000 | If no type has a usable size, every category uses this half width. |
| blast_share | 0.50 | Fraction | A shot that harms through its blast alone still hits when it misses by up to this share of the blast radius. |
| seconds | 900 | 1 to 86400 | The longest land battle. If neither side is gone by then, the side with more strength on the ground wins. Troops still in orbit do not count, and a tie leaves the planet to the defender. |
| advance_seconds | 30 | 0 to 86400 | The invader starts with its nearest landing point and takes one more after each of these steps. 0 gives it all of them at once. |
| bombing_seconds | 5 | 0 to 86400 | One bombing run does the damage the bomber would do in this time, once, before the first exchange, with the side's difficulty and bonuses. 0 turns it off. |
| reserve_waves | 4 | Whole number | A building whose garrison is unlimited in the data sends out at most this many times its starting garrison again. A reserve the data limits is used as it stands. |

An invader lands as many companies as the planet's ground maximum and the landing points of its map allow. The others
follow when there is room. A planet without landing points gives the invader the ground maximum at once.
If a side has nobody whose strength can be measured, the original rules settle the battle and a note says why.

Write them in their own element, for example `<Land blast_share="0.25"/>`. `Unit` and `Class` corrections apply to land
profiles too: name the company, or the building or vehicle that fights without one.

## Corrections and panel text

`Unit` multiplies the named profile's attack and durability. Supply either or both. Use the space profile name, including the squadron name for a squadron, or the land profile name, including the company name for a company. Individual fighters without a profile are unknown.
`<Class Attacker="ExampleCategory" Target="OtherCategory" Factor="0.8"/>` multiplies each
attacking weapon's hit share against that target category. The reverse direction is unchanged.
Both category names come from loaded data. All corrections must be greater than 0 and at most 100 and default to 1.

Use `<Texts high="TEXT_MY_MOD_HEAVY"/>` to redirect a forecast slot to a key
in your language database. Use ASCII letters, digits and underscores. The example lists the
three casualty words, four victory and four defeat labels and two comments.
The comments apply when a weaker player wins or a stronger player loses outside the even band.
The forecast supplies the key and an English fallback to the interface.
In a modern space battle, hover over Auto-Resolve to see the verdict,
strength estimate, expected losses and observed fleets. A partly known enemy
gets an uncertain range. Its loss estimate, total and comment stay hidden.
The same card opens at the prompt of an invasion. It shows companies, heroes and buildings. Of the enemy it shows
what the planet view shows you: the garrison and the buildings you have intelligence about. Turrets on build pads,
native units and forces that landed against you are never shown, so the range stays uncertain when they take part.
The `land_` text slots replace the slots that speak of fleets.
In multiplayer, in space and on land, every player whose side fights sees the forecast of that side,
also after the vote. Each machine works it out for itself and the vote never waits for it.

## Forecast menu

Place any of these elements inside `RevisedAutoResolve`. Omitted attributes
inherit earlier layers. Add `Faction="YourFaction"` to limit an element to
one local faction. The [example file](../tools/revised_auto_resolve/RevisedAutoResolve.xml)
lists the defaults and available component names.

- `<ForecastMenu anchor="button" open_ms="400"/>` opens under Auto-Resolve after
  400 milliseconds. The default droid anchor falls back to the button when the
  dashboard has no visible droid. This element also controls fades, fonts and sounds.
- `<ForecastIntel without_intel="hide_bar"/>` hides the uncertain bar. With
  `range`, the unknown and partial half-widths are percentage points. Partial
  width cannot exceed unknown width. The map controls which ships can appear.
- `<ForecastLayout bar_height="16"/>` changes only the bar height in reference
  pixels. Each element is checked before the next one is read. Put dependent
  values in the same element, as in `<ForecastLayout icon_size="60" row_step="64"/>`.
  A later element cannot restore a value rejected earlier. Incompatible
  attributes produce load notes and leave inherited values in place.
- `<ForecastPiece name="body" source="help_back.Blank_Texture_Name[0]"/>`
  takes the background from the mounted command bar. A texture filename can
  also supply a piece. A missing component falls back to the default.

## Loading and compatibility

A malformed file produces a load note and leaves earlier layers intact. An unknown setting,
unit, category or slot, or an invalid value produces a note and leaves that entry unchanged.
With the original rules a load reports only what reading the file found. What needs the unit
data, such as an unknown unit or category, is reported once after a switch to the modern rules.
Modern multiplayer compares rule values and non-neutral correction names and factors before
building profiles. Text keys and translations may differ. Original multiplayer ignores this file.
Solo saves use the current rules and warn if they differ from the recorded selection.
Modern replays, solo or multiplayer, require matching rules. Supply the same mod chain with `--mod-root`.
