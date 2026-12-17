# Stock land skirmish research

The effective Forces of Corruption data exposes **71 distinct upgrade IDs** through
playable land skirmish menus. That includes tech, support purchases and the
capturable outfitter. A single map and faction will expose only a subset.
These counts describe authored content. They do not establish live availability.

## Finding a card

Start with playable factions and land map placements. Resolve team markers for
the faction, then follow the pad's multiplayer group to the unfinished type and
its `Tactical_Buildable_Constructed` target. Read the completed structure's
multiplayer group, resolving variant inheritance on both sides. A placed capture
point can have its own menu. Count a product once by upgrade ID even if several
routes sell it. See [LR4-01–06 and LR4-22–23](R4-land-base-economy.md).

| Producer or route | Empire | Rebel | Underworld |
| --- | ---: | ---: | ---: |
| Command centre or Underworld palace | 2 | 2 | 7 |
| Barracks or mercenary outpost | 2 | 3 | 4 |
| Light factory or droid works | 4 | 4 | 4 |
| Heavy factory or arms depot | 4 | 6 | 2 |
| Research facility | 5 | 5 | 0 |
| Full or small shield | 1 | 1 | 0 |
| Outpost to mining facility | 2 | 2 | 2 |
| Outpost to Hutt palace | 1 | 1 | 1 |
| Captured mercenary outfitter | 2 | 2 | 2 |
| **Unique IDs** | **23** | **26** | **22** |

The 24 stock multiplayer land maps contain 21 with the outpost pad and
14 with the outfitter. The command palace and the Hutt palace have different
menus. Underworld shield variants inherit a Rebel menu with no Underworld group.
The small and full shields of the other two factions share a research ID per
faction. Placement alone says nothing about who can use a structure this frame.

The census used the effective object file index, factions and expansion factions,
multiplayer structure markers, ground skirmish buildables, special structures,
secondary structures and both upgrade files. Map evidence follows the placement
records in the stock multiplayer land maps. Classifying by ID prefix, tooltip or
the presence of a multiplayer price also catches unused and campaign definitions.
Some products are shared across modes. In particular, both Extort Cash tiers also
appear on a space extractor. Campaign menu membership and mod additions are
outside these counts.

## Purchase and lifetime

[WPR-22, 33 and 61–63](../../behaviour/walks/production.md) distinguish queue
reservations from completed ownership. A queued prerequisite cannot satisfy the
purchase. A held allied prerequisite can. Test every listed prerequisite and
follow successor links for visibility. A successor link alone does not offer a
card. For example, the Empire and Rebel tech trees point beyond level three,
but their land menus stop there.

Six command tech cards use the units queue, increment same-faction allied tech
and explicitly keep the previous level. All other cards use the upgrades queue.
The six bombing and orbital permissions each specify a current per-player limit
of one and a matching destroy-after-use behaviour. The other 65 specify a
current allied limit of one. Completion creates a held object at the producer.
Holder loss, transfer and the exact support consumption frame require separate
land evidence (U-R4-06).

All six tech cards also set `Tactical_Destruction_Decrements_Tech_Level` to
`Yes`. The remake does not implement this tag (legacy EAWR-654). In standalone
land play, if the holder disappears or becomes hostile, the simulation looks
for an eligible allied producer offering the same card to the research
owner's faction. It moves the completed object there if possible. Otherwise
the object expires and no longer satisfies prerequisites. Neither path lowers
any player's numeric tech level.

If play continues and a suitable producer becomes available later, the
current allied limit can allow another paid purchase of the expired tier.
Completion can raise tech again up to each same-faction ally's cap. This
requires a new order. Loss alone charges nothing. The stock command centres,
palace and their pads are not capture points. The default victory condition
counts all relevant enemy base components. Under the HQ condition, losing
the last HQ can end the match. A stock repurchase sequence and retail tech
behaviour on loss or transfer remain unverified.

## Effect families

| Cards | Authored effect | Detail that changes implementation |
| ---: | --- | --- |
| 35 | Combat bonuses | Preserve all nonzero fields and target sets per tier. Rebel infantry armour expands to missile infantry. Underworld recharge keeps the same signed value and adds land heroes. |
| 14 | Battlefield modifiers | Six support permissions, three deployment changes, three capture-time changes and two shield upgrades. Deployment also disables reinforcement vulnerability. |
| 7 | Named ability switches | Four vehicle armour cards and three structure cards enable existing target handlers. Check the named handler, its initial state and its own filters. |
| 6 | Tech | Level two and three for each playable faction. A company can require the held object directly. |
| 6 | Income modifiers | The Empire and Rebel selectors name parent mine types. Extort Cash has two source selectors. The land mineral processor and the space extractor are distinct. |
| 2 | Weather immunity | [WLEN-17 and 21](../../behaviour/walks/land-environment.md) establish owner immunity. The authored allied flag leaves actual allied application unresolved. |
| 1 | Faction bounty | Salvage names five target factions. Its amount alone cannot establish the tactical payout. |

## Standalone implementation

[LC-93 and LC-108](../../behaviour/walks/land-combat.md) describe the checks
between a menu entry and a paid purchase. The upper bound is **45 cards**
across all factions and maps. A producer must offer the card, and the buyer
must meet the price, queue, limit and prerequisite checks.

| Family | Candidates | Disabled | Scope |
| --- | ---: | ---: | --- |
| Technology | 6 | 0 | Same-faction allied increments up to each player's cap. Held objects still gate purchases. |
| Combat | 33 | 2 | Includes 11 movement bonuses. Both recharge cards stay disabled. |
| Mine income | 6 | 0 | One effective automatic multiplier per card. |
| Battlefield | 0 | 14 | Includes Secure Area, deployment, shields and support permissions. |
| Named switches | 0 | 7 | Includes both Empire Light Reflective Armor levels. |
| Weather and bounty | 0 | 3 | Weather immunity and Salvage stay disabled. |
| **Total** | **45** | **26** | The six outfitter entries are among the disabled cards. |

### Combat and movement

Every combat bonus needs at least one recipient outside its holder type.
The loader considers starting units, bound company members and constructed
pad products with positive base hull. A body must support every nonzero
field in that bonus. Smuggled Droid Systems II needs both base shields and
a damaging shot with positive range on the same Destroyer Droid. A shield
alone can qualify it for I. Both MDU plating cards affect defence alone.
This filter can omit a partial benefit on a modded body. Binding a type
does not establish that the buyer can field it on this map.

Both turret firepower chains and Rebel combat armour keep the same percentage
at level two and widen the target list. When binding leaves identical bonuses,
the second purchase stays disabled. None of those three cards has a third
level or a dependent in the stock land menus. A longer custom chain requiring
an unavailable middle object remains blocked. Only an actual prerequisite
counts. While an ally holds a replacement, a direct order cannot buy back
the level it removed, even though its current count has fallen to zero.

The 33 candidate combat cards use stacking category three. For each stat,
the largest nonzero signed contribution in each category wins. Categories
then add. [WHE-55](../../behaviour/walks/heroes.md) caps defence at 0.75
and sets floors of −0.99 for health and movement and −1 for damage, energy
and shields. Range and recharge remain unsupported. A card with either
unsupported effect is refused in full.

Nine cards affect speed alone. Improved AT-AT Reactors II and Rancor
Stimulant II also require a damaging shot on the same moving member.
Speed requires positive base movement and hull on a bound member.
A speed-only bonus can also address an explicitly named moving formation
with a team-creating member that passes those checks. Increased Mobility
names both the stormtrooper and its team. Each tracker applies its own
reduced bonus once to its base limit. Generic teams move their members
independently. A direct object's wrapper follows its member's limit.
These checks do not establish that every company or formation is available.

After completion and landings, movement reads the final roster for the
next step. Losing a bonus clamps speeds to the reduced limits. Restore
derives the limits from saved bonuses before checking member velocity.
No new speed limit is stored in the save.

### Mine research

The completed seller must have one initially enabled automatic income stream.
The land selector can match the seller or an ancestor. The resulting profile
targets only the seller's concrete type. The following multipliers are authored
totals for the two successive levels.

| Card | Selector | Completed mine | I | II |
| --- | --- | --- | ---: | ---: |
| Empire Increased Production | `Empire_Ground_Mining_Facility` | `Skirmish_Ground_Mining_Facility_E` | 1.20 | 1.40 |
| Rebel Increased Production | `Rebel_Ground_Mining_Facility` | `Skirmish_Ground_Mining_Facility_R` | 1.20 | 1.40 |
| Underworld Extort Cash | `Skirmish_Ground_Mining_Facility_U` | `Skirmish_Ground_Mining_Facility_U` | 1.15 | 1.45 |

Extort Cash's other selector names a space extractor. Neither that type nor
a sibling processor inherits the land effect. Admission requires a single
matching automatic multiplier with no reverse, additive or interval change.
Handler order does not select the target. Two matching automatic handlers
on one seller or two different eligible seller types for one card disable
the offer. This could hide a card if a map loads both a parent seller and
its variant. A fixed-point payment must improve on the base and any replaced
tier. Level two requires and replaces level one.

The Empire and Rebel power plants separately author a reverse modifier
against the parent mine type, with a 0.80 income multiplier and a 2.0
interval multiplier in category zero. The land research path does not
apply that penalty. Its timing and effect in retail skirmish remain open.
The table gives data values only. Retail mine prices and payouts, including
those with no power plant standing, have not been measured here.

Stock modifiers cover matching allied mines across factions. The stream
still controls distribution and each recipient keeps its own difficulty
adjustment. The six stock cards use income category one. Income precedes
completion, so attached sources pay the new rate on the next frame. Later
mines await discovery. Occupied stock mine pads lock capture. If a custom
source changes hands, a hostile source loses its attachment before payment.
Loss of the last eligible holder ends the modifier. Parent matching and
hostile transfer remain implementation choices pending land observations.

Salvage stays disabled. Its faction list and multiplier do not establish the
victim's reward or which allies should receive it on a land kill. There is
no corresponding payout in the land combat service.

### Observed purchase

In a debug build on Naboo at technology level one, the Rebel light factory
offered T2-B tanks, Enhanced Repulsors I and Light Armor I. One Light Armor
purchase showed 6% queue progress with the card still visible. Credit samples
after allowing for income were consistent with one 550-credit debit. After
completion the card disappeared and a held icon remained. A script read found
one matching object and technology still at one. Level two stayed absent,
consistent with its additional technology prerequisite. The tooltip advertised
25% less damage to tanks and speeders. The data also lists the Rebel pod
walker. Enhanced Repulsors was hovered only. The observation did not measure
damage, speed, the full duration, cancellation, allied reach or holder loss.
