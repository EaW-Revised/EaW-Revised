# Space route boxes

Put `Data/XML/RevisedFixes.xml` in your mod to change how ships use their model collision box.
For example, keep positive custom extents for most ships and ignore them for one ship.

```xml
<Revised_Fixes>
  <Space_Route_Box Mode="Missing_Only">
    <Object Name="Some_Ship" Mode="Always"/>
  </Space_Route_Box>
</Revised_Fixes>
```

| Mode | Along the heading | Across the heading |
| --- | --- | --- |
| `Missing_Only` | Positive `Custom_Hard_XExtent`, else model half length | Positive `Custom_Hard_YExtent`, else model half width |
| `Always` | Model half length | Model half width |
| `Off` (original) | Positive custom X, else model half width | Positive custom Y, else model half length |

Length is model Y and width is model X, even on a wide ship. Each axis uses its inherited value
and takes `Scale_Factor` once. Zero and negative custom values count as missing.
The route box affects avoidance, spacing, approach distances, ship arrival checks and multisample fog.
For a squadron arrival, each craft adds its scaled half sizes to its formation offset on each axis.
The squadron uses the largest result on each axis. Craft targeting and flight are unchanged.
Target range, offsets, soft radius, hit testing, drawing and movement rates keep their original rules.
Land units, stations, static objects, space obstacles and units without a model box are unaffected.

The shipped Revised layer sits between the game and mods and sets only `Missing_Only`.
Without a setting the mode is `Off`. Files merge from lowest to highest layer, with the last valid
value winning for each name and for the global mode. An object's own entry takes priority, then
the nearest variant ancestor with an entry, then the global mode, even from a higher layer.
You can omit the global mode to change just one object. Names and mode values ignore case.

Unknown modes, elements and unit names produce load notes and are ignored. Broken XML or a wrong
root skips just that file. Whether the original game ignores the file is unverified.
Players need matching merged settings. Changing them can invalidate a save or replay.

See also [lighting multipliers](mod-light-scale.md).
