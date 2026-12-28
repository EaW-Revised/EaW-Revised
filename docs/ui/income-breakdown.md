# Planet income breakdown

Status: implemented (legacy EAWR-6680). A project addition, not a fidelity fix: the original game shows only the number.

Hovering the selected planet's income on the galactic command bar (`Text_Planetary_Income`) shows where the planet's
income comes from: one row per mechanism and per income object, then the total. It shows what our economy computes,
never a second calculation, so it doubles as the economy debug tool: a row that looks wrong is a real engine result.

| ID | Rule |
|---|---|
| GIB-01 | The rows come from the same per-planet contribution the fiscal cycle adds to the owner's aggregate (WGEP-05..10): base income, the black market / corruption factor's difference from base, one row per income source object (mining percentage and `Absolute_Income_Modifier` structures and stations, in the order they are summed), one per gambling income source, alignment, political control and trade routes. A blocked planet has one `Blocked` row and earns zero. |
| GIB-02 | The rows sum exactly to the planet's income. Whatever the named rows do not explain is an `Other` row. It is never hidden while nonzero: an `Other` row is a lead for the economy audit, not noise. |
| GIB-03 | Facts outside the planet sum are footer lines, never rows: the view player's positive-net credit multiplier (difficulty; it scales the faction's positive aggregate, not one planet) and the credits the view player's own siphon takes from this planet (WGSI-11). There is no upkeep row: the economy has no planet upkeep (WGEP-03/15/16). Script and story credit grants are player-level account writes, not planet income, so they are not part of this tooltip. |
| GIB-04 | Rows are published only for planets whose income breakdown the view player knows (WGUI-13 `income_breakdown` knowledge), like the trade and modifier components, whoever owns the planet. Otherwise the panel is the original's header alone, with the player's own corruption and piracy lines (WGUI-192). An active siphon is listed and taken off the total as in the original (WGUI-191), in place of a siphon footer on the planet panel. |
| GIB-05 | `Data/XML/RevisedIncomeBreakdown.xml` in the Revised layer (`tools/revised_income_breakdown/`) defines the tooltip. Layers are tried lowest first; a valid file replaces what is below it whole; an invalid file is skipped with one `EAWR-UI-INCOME-BREAKDOWN` warning and keeps the last valid definition. No valid file in any layer: the authored tooltip only. The file is presentation-only and stays out of the simulation identity. |
| GIB-06 | Rows appear in the file's `Line` order; a source the file does not list has no row of its own and its income counts in the `Other` row, so the rows still add up to the total (GIB-02). `Other` and `Blocked` need no `Line`. Object rows are labelled with the object's display name (`%s` in the `Object` / `Gambling` text) unless an `Object_Label` overrides it, so a mod's own income objects appear under their own names with no new tag. `Merge_Same_Type` folds objects shown under the same label into one row (`x2`; mods often give several variants one display name); `Hide_Zero_Rows` hides zero rows. Amounts are signed and rounded to `Decimals` places, so the shown rows can differ from the total by the rounding of each row. |
| GIB-07 | The rows show in the readout's hover panel, the same panel the build choices use (legacy EAWR-9399), not in a native tooltip. It is rebuilt only when the displayed publication, the selected planet or the window size changes. |
| GIB-08 | The total income readout's panel (`Text_Day_Credits`) shows the APPLIED income, not a sum of everything the view knows: only the view player's own planets are added (the economy pays owned planets; an enemy planet known through intelligence is never income, whatever the intelligence reveals), then a `Corruption` row (what the corruption rules add on top of the planets' own rows, `EconomyForecast::corruption`) and an `Adjustment` row (the positive credit multiplier and the credit cap), so the total row equals the credits paid per month (`EconomyForecast::adjusted_payment`). A zero row is hidden (legacy EAWR-9399). Both rows take their text from the file's `Corruption` / `Adjustment` keys (defaults `TEXT_EAWR_INCOME_CORRUPTION`, `TEXT_EAWR_INCOME_ADJUSTMENT`). |
| GIB-09 | Income hover panels list the published rows in their published order; the planet panel skips zeros. The total groups by source text key in first-seen order across owned planets; its order is a presentation choice because the debug build's grouping order is a hash iteration. The positive planet total has no plus sign. The row source with no `Specific_Mod_Source_Text` uses its object's `Text_ID`. A gambling row always does, and shows the name alone (WGEP-178); a planet that carries an income ability itself is named by its own `Text_ID`. |

## The file

```xml
<Revised_Income_Breakdown>
    <Enabled>True</Enabled>                       <!-- False: the authored tooltip only -->
    <Header>TEXT_EAWR_INCOME_BREAKDOWN_HEADER</Header> <!-- omitted: the readout's Tooltip_Text -->
    <Line Source="Base">TEXT_EAWR_INCOME_BASE</Line>   <!-- Base, Black_Market, Object, Gambling, Alignment,
                                                            Political, Trade, Other, Blocked; each at most once -->
    <Total>TEXT_EAWR_INCOME_TOTAL</Total>
    <Multiplier>TEXT_EAWR_INCOME_MULTIPLIER</Multiplier>
    <Siphon>TEXT_EAWR_INCOME_SIPHON</Siphon>
    <Corruption>TEXT_EAWR_INCOME_CORRUPTION</Corruption> <!-- faction panel: corruption row -->
    <Adjustment>TEXT_EAWR_INCOME_ADJUSTMENT</Adjustment> <!-- faction panel: multiplier / cap row -->
    <Object_Label Name="Some_Mod_Trade_Station">TEXT_MY_LABEL</Object_Label>
    <Hide_Zero_Rows>True</Hide_Zero_Rows>
    <Merge_Same_Type>True</Merge_Same_Type>
    <Decimals>0</Decimals>                        <!-- 0 to 3 -->
</Revised_Income_Breakdown>
```

A file with no `Line` element uses the shipped row order. Text keys resolve through the game's text database, with
the `TEXT_EAWR_INCOME_*` English fallbacks built in.
