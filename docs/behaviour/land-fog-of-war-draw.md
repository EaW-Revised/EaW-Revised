# Land fog of war: what it darkens, and the order of a land frame

## Applicability

How the original draws the land fog of war on the ground and on map objects, and in which order it draws the ground, the
map objects, the shadows, the water and what is see-through. Which cells are fogged is not covered here (LC-85, LC-87 in
[land-combat.md](walks/land-combat.md)).

Read from the compiled effect files of the installed game (programs, constant tables, states) and from the debug build's
frame loop, and described in our own words.

## Rules

| Rule | Behaviour |
|---|---|
| FOW-01 | Every reader multiplies its finished lit colour, highlight included, by the colour of the fog texture at its place on the map. The product is on stored values: no effect asks for an sRGB read or write. Alpha does not change. |
| FOW-02 | Which objects darken is up to their effect. Stock readers among the prop effects: `BatchMeshGloss`, `BatchMeshAlpha`, `Grass`, `TerrainMeshBump` and `TerrainMeshGloss`. `TerrainWater`, `TerrainIce` and `TerrainLava` read it too. No other stock effect does: `Tree`, `MeshGloss`, `MeshAlpha`, the colourizing hull effects and the skinned effects do not sample it, so nothing darkens them pixel by pixel. Trees are darkened in another way (FOW-06). |
| FOW-03 | The ground's own fog of war (`TerrainFogOfWar`) is a second draw of the visible ground patches that multiplies what is there. It runs inside the ground phase, before any object is drawn, so it darkens the ground and the tracks, decals and blob shadows on it, and nothing else. It is not a step over the whole frame, and no prop is darkened twice. |
| FOW-04 | Order of a frame: ground (ground, tracks, decals, blob shadows, fog of war), `TerrainMesh` props, fissures, opaque, occluded silhouettes, shadow volumes, the darkening by the shadow colour, water, tracks on the water, see-through objects sorted by distance (each merged object of decorations as one, BML-06 in [batch-mesh-light.md](batch-mesh-light.md)), lasers, bloom, heat. A battle in space has the same order from the `TerrainMesh` props on: both kinds of battle keep their objects in the same kind of scene, one function draws it, and its loop goes through the phases in this order without asking for the kind of battle. The darkening is the end of the shadow phase. Only the background of a space map is a scene of its own. An effect names its own phase in the file (S-42 in [shader-translation.md](shader-translation.md)). The stock `Tree` and `Grass` name the see-through phase; the `Grass` of some mods is drawn with the opaque objects (G-11 in [vegetation-effects.md](vegetation-effects.md)). |
| FOW-05 | Water writes depth in its two better techniques, ice and lava in all, so what lies under the surface and is drawn later stays hidden. Tracks (TT-08 in [foc-river-group-selection.md](foc-river-group-selection.md)) and grass (G-08 in [vegetation-effects.md](vegetation-effects.md)) write none. |
| FOW-06 | A tree takes the same fog of war as the ground (`LandFOWColor` out of sight, nothing in sight), but as a whole: the place of the tree decides, not the place of the pixel. The distance fog is added afterwards and is not darkened. Measured on pictures (below); which step hands the tree its factor was not found. |

FOW-01 to FOW-03 are read from the programs and states. The pictures below agree with them.

Why a tree out of sight looks like 0.65 and not like 0.51: the finished colour is 0.51 x lit colour x (1 - f) + fog colour x f,
where f is the share of the distance fog. The second part is not darkened. On Naboo at noon the fog colour is bluish
(0.72, 0.82, 0.85) and leaves have little blue, so blue seems to darken least. The share f comes from the projected position
(R-FOG-06 in [p1-effective-environment.md](p1-effective-environment.md)), which makes it larger towards the edges of the picture.

## Measured on Naboo

Three captures of the original at the start of a skirmish on `_mp_land_naboo.ted`, soft shadows on: two at noon, one
at dawn. The fog of war was on: the capture log of two of them says so, and the ground of the third shows it. They are
compared with our picture of the same view, which has no fog of war, no shadows and no base shield. The sight of the
player was calculated from the map and the object data alone: 275 around the reinforcement point and 300 around each
start building, drawn on the fog grid. A fourth capture shows the same start at noon without fog of war, from exactly the
camera of one of the noon pictures.

| What | Result |
|---|---|
| Ground (FOW-03) | The ratio original to ours falls from 0.95 to 0.55 between 240 and 300 units from the reinforcement point and ends near 0.5. `LandFOWColor` is 130 of 255, or 0.51. With the centre moved by 60 units the fall is no longer at 275. |
| Two rock slabs (`BatchMeshGloss`), dark blue in the original | They stand out of sight, mostly in shadow, behind the wall of the start base's shield. Fog of war x shadow colour + the light of the shield gives (40, 41, 62) on average, the original has (38, 40, 56). Mean error per pixel 8.4 levels with nothing fitted, against 36.7 for the plain lit slab, 19.7 for the shadow alone and 13.0 for the fog of war alone. |
| Rocks under a tree nearby | Out of sight, in front of the shield. 13.4 levels with the fog of war alone, 43.6 with the shadow alone. |
| The shield | `MeshShield` adds its light, tinted by `Shield_Normal_Color` (0.2, 0.2, 0.8). The circle in which its wall meets the ground lies within 11 pixels of the edge of the haze in the noon picture, in the four columns that were free to measure. |
| Trees out of sight (FOW-06) | Two pictures of the original at noon with the same camera, one with and one without fog of war. With the distance fog taken off, the lit part of two trees out of sight changes by (0.51, 0.52, 0.50) and (0.49, 0.49, 0.46). `LandFOWColor` is 0.51. Nothing fitted, the rule misses the picture by 0.7 and 1.1 levels per pixel; a flat 0.65 misses by 2.7, and 0.51 of the whole colour by 3.7 and 8.4. |
| One factor per tree (FOW-06) | The factor is 0.49 to 0.51 everywhere on the canopy that stands out of sight, also where it reaches 20 units into sight. The canopy that stands in sight has 1.0, and 0.91 to 1.0 where it reaches out of sight. |
| Trees and shadows (FOW-04) | Without fog of war the original has (52, 49, 23), (59, 69, 40) and (68, 78, 53) on three trees. Ours without shadows on the trees has (52, 49, 24), (60, 70, 40) and (67, 76, 50); with shadows on them (45, 43, 21), (56, 65, 38) and (65, 74, 48), so 4 to 14 % darker. |
| Grass and shadows (FOW-04) | Two pictures of the original on Mandalore with the same camera, with and without the shadow of a walker. Bare ground in the shadow falls to 56 % (108 to 61). The blades in front of it keep their colour. A dense patch as a whole falls to 87 % (120 to 104), because the dark ground shows between the blades. So grass takes no shadow, like trees. |
| Bushes, glass and shadows (FOW-04) | Three pairs of pictures of the original on Tatooine, with and without the shadow of a walker. Bare ground falls to 0.66 and 0.59; the bush (`BatchMeshAlpha`) that stands in the same shadow keeps 0.93 and 0.95, and the ground between its leaves is part of that number. The hull of a parked speeder falls to 0.57; its window (`MeshAlphaGloss`) keeps 1.00. So these see-through effects take no shadow either. A pair with a plant of `MeshAlpha` on Felucia settles nothing: the shadow missed its see-through shell. |
| Trees at dawn | Other light and another distance fog, one picture with fog of war. The rule gives (50, 49, 33) for the first tree, the original has (49, 48, 32). On the two canopies it is up to 9 % too bright. |

The shadow colour is not the cause of the dark crowns: at dawn it is (0.40, 0.42, 0.60) and misses by 20 levels. At noon it
is (0.65, 0.64, 0.73), which only happens to be close to what the crowns seem to lose. So FOW-04 stands: trees are drawn after
the shadows and take none.

## Project policy

- One calculation for all: every fog of war step multiplies stored values.
- All static scenery takes the ground's multiplier, also props whose effect does not read the fog of war. A tree takes the
  value at its own origin for the whole tree (FOW-06), with the same soft edge and the same fading as the ground there.
- Nothing that is drawn after the shadows takes one (FOW-04), on land and in space: trees, grass, water and everything
  see-through, such as the window of a ship under the shadow of another one. Trees still cast one. Our own shaders say it per effect. A translated effect says it by the phase in its file (S-42), so a mod's file that
  draws bushes or grass among the opaque objects gets the shadows there (G-11).
- The clouds have nothing to do with this. An effect reads the clouds in
  its own program (MCL-08 in [map-cloud-layer.md](map-cloud-layer.md)), whatever its phase. The blob shadows
  are part of the ground and darken nothing else (FOW-03).
- Objects that hide under fog of war, and models shared with one, keep the exact cell mask of LC-87 whatever their effect
  reads. The original hides such an object instead.
- We draw everything blended after everything opaque. Within that, ground tracks come first, then unit silhouettes, the
  water plane, the tracks on the water, and then the rest by distance. Silhouettes stay before the water, so that a unit
  standing in water is not outlined by the depth the water writes.

## Unknowns

- FOW-06: which step hands the tree its factor, whether it fades or switches when sight returns, whether a highlight would be
  darkened too (the trees measured have none), and whether props whose effect does not read the fog of war are treated like
  trees. All trees measured stand at one place on one map.
- How FOW-01 and FOW-02 look in the original at the edge of sight: a picture with props, trees and ground out of sight side
  by side is still needed.
