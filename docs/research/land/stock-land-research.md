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
`Yes`. In standalone land play, if the holder disappears or becomes hostile,
the simulation looks for an eligible allied producer offering the same card to
the research owner's faction. It moves the completed object there if possible,
and no tech is lost. Otherwise the object expires and no longer satisfies
prerequisites. If its holder was destroyed, the owner, but not the allies,
loses one tech level ([WPR-87](../../behaviour/walks/production.md)).

If play continues and a suitable producer becomes available later, the
current allied limit can allow another paid purchase of the expired tier.
Completion then sets every same-faction ally to the buyer's new level, up to
each one's cap. This requires a new order. Loss alone charges nothing. The stock command centres,
palace and their pads are not capture points. The default victory condition
counts all relevant enemy base components. Under the HQ condition, losing
the last HQ can end the match. In the debug build the ownership change of a
producer does not itself destroy its cards or lower tech; its listeners are
unread. A stock repurchase sequence has not been observed in play.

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
between a menu entry and a paid purchase. The upper bound is **63 cards**
across all factions and maps. A producer must offer the card, and the buyer
must meet the price, queue, limit and prerequisite checks.

| Family | Candidates | Disabled | Scope |
| --- | ---: | ---: | --- |
| Technology | 6 | 0 | Same-faction allies take the buyer's level plus one, up to each player's cap. A destroyed card lowers its owner's level (WPR-87). Held objects still gate purchases. |
| Combat | 35 | 0 | Includes 11 movement bonuses and two conditional recharge tiers. |
| Mine income | 6 | 0 | One effective automatic multiplier per card. |
| Battlefield | 6 | 8 | Secure Area requires an owned producer and a separate timed point. Enhanced Deployment shortens the unload wait; its second switch has no effect yet. Shields and support permissions stay disabled. |
| Named switches | 7 | 0 | Both Empire vehicle armour chains and the three Magnetically Sealed Structures cards of the outfitter. |
| Weather and bounty | 3 | 0 | Weather immunity sells only in a battle with weather. Salvage pays on the final blow. |
| **Total** | **63** | **8** | Six outfitter candidates still need a live stock purchase observation. |

### Secure Area

The three faction cards at the mercenary outfitter author an allied capture
multiplier of 0.85 in category three. Each costs 1000 credits and names a
25-second build time. Standalone play admits one enabled, forward ground
capture handler. The placed producer supplies only a menu. Its static row
still determines occupancy, sensors, collision and capture eligibility.
A qualifying map requires an additional table load for the placed menus
and their referenced types. The load-time cost has yet to be measured.
Mixed effects cannot qualify through a partial handler. The normal price,
time, upgrade queue and current allied limit still apply.

`LandLiveGpu.test_naboo_outfitter_secure_area` specifies the Rebel live
check on Naboo. A squad moves into capture range while the camera watches
the placed model. Two clicks in one frame must yield one paid queue entry
and one disabled click. At completion the Outfitter must hold the upgrade
and the buyer must have 1000 fewer credits than the same-tick control.
The case retains the neutral view, enabled and disabled cards, and
`proof.json` for review. Live confirmation is pending.

The following are conservative purchase rules pending land observations.
At start the menu faction needs an admitted producer and another qualifying
point outside its team's control. At debit the buyer must own the producer
and a recipient must still have a living, unoccupied target outside the team. A script that disables capture removes that target from consideration.
The multiplier must save at least one four-frame service on a full claim.
Any nonzero live or held capture modifier in that recipient's category
already occupies it. Even a more negative purchase cannot improve a signed
maximum. Queued and locally pending cards reserve coverage. A second category must save a further service. Another eligible ally
outside that coverage can still benefit. These checks do not predict path
access or whether the target will remain available until completion.

[WBR-02–05](../../behaviour/walks/heroes.md) reduce signed capture deltas
separately from movement and ability recharge. This treatment of shared
category numbers still needs observation on land. [FD-42](../../behaviour/frame-service-schedule.md)
places capture before the economy pass. The service on a completion or
holder-loss frame sees the prior ledger. The next service uses the completed
objects after reassignment or removal. Neutralization uses the neutral
ledger. Restore checks the saved player totals against those objects.

Synthetic cases in `unit_land_static_contracts` and `land_pad_loader_contracts`
cover menu isolation, mixed effects and lookup order. `land_start_contracts`
checks admission, physical rows, identity and simultaneous recharge.
`land_session_contracts` covers ownership, payment, allied deadlines,
simultaneous mobility, holder loss and restore.
The installed `land_combat_stock_map` case uses a controlled owner on Naboo
and checks the queued price, completed holder and player adjustment.
Stock purchase timing, allied sharing and transfer order still need observation.

### Empire Reflective Armor

The light and heavy vehicle factories sell the following research on
`Tactical_Upgrades`. Each card has one current copy per alliance. The
values come from the upgrade objects and the vehicle handlers.

| Factory | Tier | Credits | Seconds | Required objects | Block chance | Yaw spread |
| --- | --- | ---: | ---: | --- | ---: | ---: |
| Light | I | 575 | 14 | None | 15% | ±10° |
| Light | II | 850 | 22 | Light I and tech 2 | 30% | ±10° |
| Heavy | I | 550 | 20 | Tech 2 | 15% | ±30° |
| Heavy | II | 825 | 28 | Heavy I and tech 3 | 30% | ±30° |

Each `Enable_Ability` names a disabled `Redirect_Blaster_Ability` on
physical vehicles. Light names TIE Crawler, AT-ST and AT-AA. Heavy names
AT-AT, SPMAT and M1 Repulsor Tank. At start, companies on the field or
available from faction menus must supply both an eligible vehicle and an
opposing member with a matching direct projectile. Later script spawns
do not widen this set. A replacement must raise the chance on the same
eligible bodies with the same shooter filter, arc and scatter angle.

An ordinary factory can also be a capture point. Its vehicle cards
still use the factory menu. A menu discovered only through the placed
capture producer path can offer capture research and a building block alone. Different products
that enable the same allied handler on the same resolved vehicles share
one effective purchase. A local reservation, allied queue or held object
blocks a second debit. A replacement also retires equivalent lower cards.
For mod menus, a different product can still be worth buying when the
same seller offers an available, distinct improvement that requires and
removes that exact product. The buyer must pay for and complete the named
prerequisite. An alias alone never unlocks the improvement. This comparison
covers identical resolved switches only. Partially overlapping recipient
lists can still incur separate charges.

[WRB-03 to WRB-11](../../behaviour/walks/abilities.md) govern impact.
All four use a full circle and zero aimed redirect. The shot checks the
allied holding before that frame's production completes. A successful
roll creates an untargeted return credited to the vehicle's owner.
The original launch profile stays with the return. Moving vehicles
still take direct damage. The blast follows the shared impact rules.
The effect follows a transferred holding and ends when the last eligible
holder is lost. The movement boundary, land audio and holder loss in
the original game remain unverified.

### Magnetically Sealed Structures

The mercenary outfitter sells one card per faction for 1200 credits and 20
seconds, with no required object and one copy per alliance. It switches on a
30% block on the faction's listed base buildings: seven each for the Empire
and the Rebels, four for the Underworld. The handler has a full circle, a
±30° yaw spread and no aimed redirect. The card also names the structure
category, which the original's switch does not read.

The loads are separate, so the card is kept only when a building or vehicle
of the battle authors the named handler. It sells when a listed building
stands or can still be built on a pad for every buyer of that faction, and
an opponent has a matching direct projectile.

### Combat and movement

Every combat bonus needs at least one recipient outside its holder type.
Recharge uses the ability checks below. For ordinary combat stats,
the loader considers starting units, bound company members and constructed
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

The 35 candidate combat cards use stacking category three. For each stat,
the largest nonzero signed contribution in each category wins. Categories
then add. [WHE-55](../../behaviour/walks/heroes.md) caps defence at 0.75
and sets floors of −0.99 for health and movement and −1 for damage, energy
and shields. Range and mixed recharge effects remain unsupported.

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

### Ability recharge

The Underworld barracks lists Recharge Special Abilities I for 900 credits
and II for 1350. The authored durations are 20 and 28 seconds. Both tiers
apply −0.15. I selects Infantry. II requires I and technology level three,
replaces I and adds LandHero. A hero already counted through Infantry
cannot justify the second payment on its own.

[WHE-16](../../behaviour/walks/heroes.md) gives omitted combat bonuses
and category a value of zero. Both cards omit `Initially_Enabled` and use
the loader's enabled default. Explicit ally or reverse switches, unknown
modifiers and mixed effects disable a combat research purchase. Battlefield
handlers have their own owner or allied scope under WBR-01.

The standalone admission check requires a bound ability with a registered
land effect and a timer that actually shortens. Under
[WLAB-03/09](../../behaviour/walks/land-abilities.md), ordinary switches
use the member's own profile. A team switch uses the container's category
or name mapped to the company ID. The timed SPREAD_OUT case is synthetic.
Stock SPREAD_OUT has no timer and cannot justify payment. An authored hero ability
without a land handler cannot unlock II. Each team sharing the seller's
faction menu must have a qualifying starting company or available company
offer. This is a conservative content check. It cannot guarantee that a
producer survives, a company lands, or a particular target order succeeds.

At an instant switch, expiration or early switch-off, the land session
reads completed allied upgrades with live allied holders. The holder type
is excluded. [WAB-05 and WAB-11](../../behaviour/walks/abilities.md) give the
full count as the truncated product of authored seconds, one plus the
combined modifier and logical frames per second. The modifier has a −0.99
floor. Early switch-off then rounds the elapsed share half up. Commands
and expiration precede combat and economy in this session. Completion,
transfer or loss affects subsequent starts. Direct restore keeps the saved
ready tick. A command one tick early is refused and the deadline itself
is eligible. The exact land ordering and allied reach are project readings
of the shared rules. Neither tier has a measured retail cooldown here.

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

Salvage pays the holder and its allies on the final blow against a listed
faction ([WGCH-65 and WGCH-164](../../behaviour/walks/gc-corruption-heroes.md)).
The amounts have not been compared with the original on land.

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
