# Debug aid: height stalks (legacy EAWR-8454)

Scope: the viewer's battle world UI (space and land). A presentation-only debug aid, not a retail feature and not a game rule.

| Rule | Behaviour |
| --- | --- |
| HS-01 | Off by default. Passing `--eawr-debug-height-stalks` to the viewer turns it on; it is read once when the world UI is created. With the flag absent the cost is one boolean test per frame. |
| HS-02 | For every unit in the presented unit list (at most 1024 per frame) a one-pixel line is drawn from the unit to the same X/Y at Z = 0, with a small cross where it meets the battle plane. Cyan above the plane, orange below, grey within 10 units of it. |
| HS-03 | Units off the plane (10 or more units) get a whole-unit signed label ("Z +119", "Z -785") next to the unit end, at most 160 labels per frame. |
| HS-04 | It reads presented positions only. It sends no command, writes no sim state, replay data or checkpoint and does not enter content identity. |
| HS-05 | Hidden with the rest of the world UI (movie mode, no HUD visibility). |

Use: a high-oblique camera over a battle (`--eawr-map-camera-config` with a pitch near -60 degrees) shows layerz reinforcement ships at their different heights.
