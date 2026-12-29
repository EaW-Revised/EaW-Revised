# Mod lighting scale

Mods may place `Data/XML/RevisedLightScale.xml` in their data layer. The effective
file replaces any lower-layer file as a whole; the optional Revised layer ships an
identity file below mods. This is a render-only EAWR extension.
No such hook is known in retail, although its absence has not been verified in the
debug build. The owner approved this extension on 12-06.

```xml
<Revised_Light_Scale>
  <Sun>1.5</Sun>
  <Fill>0.8</Fill>
  <Ambient>0.9</Ambient>
  <Specular>1.2</Specular>
  <Shadow_Strength>0.7</Shadow_Strength>
</Revised_Light_Scale>
```

Each optional tag is a finite, non-negative number. Missing tags and a missing
file use 1, leaving the original values unchanged. `Sun` scales directional light
0, `Fill` scales lights 1 and 2, `Ambient` scales ambient colour, and `Specular`
scales the sun's specular colour. The sun scale also affects specular intensity,
as it does for the map light. `Shadow_Strength` scales darkness: each shadow
floor channel becomes `clamp(1 - (1 - floor) * strength, 0, 1)`; zero removes
the darkness and one preserves the authored floor exactly. Values apply to land
and space. Tags may appear in any order; the last occurrence wins.

An invalid XML file, root, tag, or value reports `EAWR-LIGHT-0101` and uses
identity scales. The [schema](mod-light-scale.xsd) describes the file. The change
affects rendering only and is not stored in saves or simulation state.

See also [space route boxes](mod-revised-fixes.md).
