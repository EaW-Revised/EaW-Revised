# Debug aid: height stalks (legacy EAWR-8454)

Scope: the viewer's battle world UI (space and land). A presentation-only debug aid, not a retail feature and not a game rule.

| Rule | Behaviour |
| --- | --- |
| HS-01 | Off by default. Passing `--eawr-debug-height-stalks` to the viewer after `--` (a Godot user argument: `<godot> --path apps/viewer/project -- --eawr-debug-height-stalks ...`; before the `--` it is ignored) turns it on; it is read once when the world UI is created. With the flag absent the cost is one boolean test per frame. |
| HS-02 | For every unit in the presented unit list (at most 1024 per frame) a one-pixel line is drawn from the unit to the same X/Y at Z = 0, with a small cross where it meets the battle plane. Cyan above the plane, orange below, grey within 10 units of it. Z = 0 is the plane the space order point uses ([battle selection](foc-battle-selection.md) P-3). |
| HS-03 | Units off the plane (10 or more units) get a label next to the unit end: entity id, type name and whole-unit signed height ("#<id> Type_Name Z +119"), at most 160 labels per frame. A squadron's craft shows its own id and type. |
| HS-04 | It reads presented positions only. It sends no command, writes no sim state, replay data or checkpoint and does not enter content identity. |
| HS-05 | Hidden with the battle's world markers (selection circles, squadron icons): in movie mode. The tactical overview hides the command bar and unit brackets but not the stalks. |
| HS-06 | A unit the local player's sensors see but that has no drawn model gets a magenta stalk and always a label, also on the plane, ending in `[hidden]` (a script's `Hide(true)`) or `[not drawn]` (no model slot, or one that is not drawn). Squadron containers, which never have a model, are left out. The 1024 and 160 limits count these too, after the ordinary units. |

Use: a high-oblique camera over a battle (`--eawr-map-camera-config` with a pitch near -60 degrees) shows layerz reinforcement ships at their different heights.
