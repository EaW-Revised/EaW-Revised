# Galactic production and temporary build filters

## GPF-01. Keep an admitted human order when its menu filter moves

**Evidence.** Mod data and scripts, a sandboxed script check using mock planets,
and an isolated reproduction on the 0.3.16-preview.2 public source.
A campaign changes its build menu by creating
invisible structures at the selected planet. It removes the old markers on a
planet or category change. A product can require either of two such markers
and, separately, a real facility. In the reproduction, removing the marker
after payment triggers WGEP-35 and removes the order without a refund.
Changing the HUD selection alone leaves the same build ID running.

**Compatibility rule.** Treat an OR pair of distinct, invisible, script-only
orbital markers as an admission check for a human orbital order. Both alternatives
must be DummyStructure types with only DUMMY_ORBITAL_STRUCTURE behaviour,
Is_Dummy enabled, zero authored cost, time and per-planet limit, and no
effective Text_ID or Icon_Name. Require the pair as usual for the menu and at
purchase. Only the subsequent human queue sweep may ignore that pair.
Keep ground production, single requirements, mixed alternatives, other
groups, base levels, orbiting units, AI revalidation, ownership and payment
rules intact.

This is a narrow compatibility decision. Retail handling of this pattern is
**unverified**. The data has no explicit flag for a moving filter. A mod
using the same pattern as a permanent condition would receive the same
treatment. Existing unmarked recordings retain their original rules.
The offer stores a marked pair as a leading zero followed by two distinct
nonzero type IDs. Zero cannot be a structure identity. This retains the
existing group container and its inline and pooled encodings. Builds that
predate the change can reject marked recordings during setup validation.

## Test cases

1. Submit a ground building and an orbital order. Compare retaining the
   marker with removing it through script despawn. Both orders should keep
   their identities, progress, charges and completion ticks.
2. While the marker is gone, reject another purchase. Remove a real
   requirement instead and verify the normal cancellation without refund.
3. Keep named, buildable, single and mixed requirements subject to service.
   Preserve the classification through a recording round trip.
4. Pause with two paid orders, then resume. A stale cancellation must have no
   effect. An explicit cancellation of the front refunds it once and starts
   the next order.
