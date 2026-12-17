# Orders of a seat that stays out of a battle (legacy EAWR-9283)

Project design for multiplayer galactic conquest; retail has no co-op galaxy. Ordinary single-player paused behaviour stays the
reference for what a paused galaxy accepts.

## Rule

While a child battle runs, the galaxy keeps its system hold on every peer: no galaxy tick, no income, no movement or production
progress, no AI. A human seat that has no battle side (it chose to stay out) may still give the independent paused-galaxy orders: purchases and
queues, production and sales, fleet and ground moves, hero and Black Market actions, research. Each such order commits at once, in the agreed
session command order, on every peer, whether or not the peer is in the battle. Two co-op partners whose faction is not in the battle both
give these orders and spend their one shared balance; the battle's return leaves it as the orders left it.

The seat's galaxy reads "Battle in progress: <planet>" while the battle runs, with "Watch battle" (DEV-42: a read-only view that changes nothing) and
"Galactic map" back to the orders.

Refused, with a visible reason, in the viewer (nothing is sent) and by the authoritative session for any order that arrives anyway:
anything naming the contested planet, a force of the battle or a fleet holding one, or a path through the contested planet.
A seat inside the battle has no galaxy orders. Orders that need the clock stay refused; the clock belongs to the child.

## Mechanism

- `GalacticSession::apply_held_command` submits the order at the galaxy's own completed tick and commits it with no service, clock or
  discovery; the snapshot republishes and the child's cached galaxy hash is refreshed. The verdict
  (`campaign::stayout_order_verdict`) is a pure function of the galaxy snapshot and the conflict record.
- Identities: in a multiplayer game the child's first free identity is the galaxy's next one plus `galactic_stayout_entity_block`. Held orders
  allocate only below it (an order that could cross it is refused), so a battle never meets an identity the map allocated. On return the
  galaxy's allocator takes the child's. The shift is idempotent, so a recorded conflict replays unchanged.
- Credits: an order debits the galaxy balance when applied, in the agreed order, and the caps clamp at application as ever. The seats that can stay out
  belong to factions that are not in the battle, so their balance is their own and the battle's return leaves it as the order left it. A faction that
  has a ledger in the battle gives no galaxy order while the battle runs (`stayout_treasury_locked`): its money belongs to the battle until the ledger
  lands on the galaxy. A seat of a fighting faction is bound to the battle, so this holds only if a later feature lets a teammate opt out; that
  case needs the battle to see map spending (a debit into its ledger in the same command order) and is not built.
