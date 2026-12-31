# Open water, ice and lava on land maps: how the plane is drawn

## Applicability

The map-wide plane of a land map: its mesh, its waves, its colour, the two extra pictures it reads and what is drawn into
them. Which of the three steps the original picks is in
[terrainwater-technique-selection.md](terrainwater-technique-selection.md). Rivers, roads and other strips
([foc-river-group-selection.md](foc-river-group-selection.md)) and a water effect on a placed model are not covered.

Sources: "effect" is the compiled effect file of the installed game (programs, constants, states), "debug build" is a code
read, "data" is a value in the shipped files, "capture" is a picture of the original. Everything is described in our own
words. Header fields are the minis of the map's water header.

## Rules

### The mesh and its opacity

| Rule | Behaviour | Source |
|---|---|---|
| LWD-01 | The plane is not one quad. It uses the ground's own grid: one vertex per ground vertex, at the water height (field `0x15`). A cell is drawn when at least one of its four ground corners lies below the water or is a hole in the ground. Outside the ground there is no water. | debug build |
| LWD-02 | Opacity per vertex: a = clamp(e + (1 - e) x clamp(d / f)), with d the depth of the ground under the water, f the fade depth (field `0x21`) and e the opacity at the edge (field `0x22`), both clamps to 0..1. It is linear between the vertices. This is the soft shore: with e = 0 the water starts invisible and is full at depth f. | debug build |
| LWD-03 | f is 10 on nearly every shipped map and e is 0 or close to it. A map without the fields gets 10 and 0. | data, debug build |
| LWD-24 | A ground material with field `0x23` = 1 is a hole; the texture that several maps name for it is never drawn. A ground cell is left out when all four of its corners are holes; in a cell with one to three such corners the lowest layer covers the whole cell and the others are blended over it, as anywhere. The opacity of the water does not look at holes: over one, LWD-02 still uses the stored height, and what shows through is the sky or the background. Holes cover about 64 % of the ground points of Kamino, 63 % of Bespin and 24 % of Utapau. | debug build, data |
| LWD-27 | The lowest layer of a cell is found with the holes counted. Where a hole has the lowest number of the four corners, no layer covers the whole cell and the ground fades out towards the hole; a hard-edged material (GND-04 in [land-ground-layers.md](land-ground-layers.md)) still fills it. Seven of the 21 shipped maps with holes have such cells: 1 to 572 per map, most on Mandalore, Muunilinst and two story maps. | debug build, data |
| LWD-04 | The plane is blended by that opacity over what is already drawn, and writes depth. Vertex colour is white. Ice and lava have the same mesh but do not blend. | effect, debug build |

### Waves

| Rule | Behaviour | Source |
|---|---|---|
| LWD-05 | A map stores two scroll records (chunks 7 and 8 beside the header), each with a tile size s, a turn t, a speed r and a direction q (radians). Texture coordinates at world point (x, y) and time T: with c = cos t / s and k = sin t / s, u = c x + k y + T r cos q and v = -k x + c y + T r sin q. The speed is in tiles per second, whatever the tile size. Without a record: s = 150, t = 0, r = 0.05, q = 0. | debug build, data |
| LWD-06 | Water uses the first record only, twice: once with the direction turned by +45 degrees, once by -45 degrees. The second read also swaps its u and v. Both reads use the same wave texture (field `0x1d`). | debug build, effect |
| LWD-07 | Wave vector n = 2 (first + second - 1) per channel, so each part lies in -2..2. The surface direction for the sky is N = normalize(n.x, n.y, 15 n.z). | effect |
| LWD-08 | T is the ground's own clock: it adds every render step, stands still in pause and follows the game speed, like the clouds (MCL-11 in [map-cloud-layer.md](map-cloud-layer.md)). | debug build |

### Colour of the best step (water)

| Rule | Behaviour | Source |
|---|---|---|
| LWD-09 | colour = fog of war x sky(R) x (mirror x C p + below x C (1 - p)). C is the water colour (field `0x1a`) and p the mirror share (field `0x17`). Values are stored values, nothing is converted. | effect, debug build |
| LWD-10 | sky(R) reads the scene's sky cube (CEM-23 in [compiled-environment-materials.md](compiled-environment-materials.md)) along R = 2 (V . N) N - V, V being the direction to the eye. The sky multiplies everything, the ground under the water included. It is where the blue comes from. V and N are in the axes of the wave texture, and R is used without turning it back, so a turned scroll record turns the sky with it. | effect |
| LWD-25 | The sky cube holds copies of the environment's sky dome models without any turn: neither the dome's stored tilt and angle nor the quarter turn that every map object has (R-ROT-01, LSD-07). The dome's sun or moon still stands toward the light. | debug build; the quarter turn also from the film of Kamino (best fit at 90 degrees, steps of 5) |
| LWD-11 | The mirror and the below picture are read at the pixel's own place on the screen, moved by n.xy x 4 g / w: g is field `0x18` for the mirror and `0x19` for the below picture, w is the view depth in world units, and the result is a fraction of the picture. Both reads stop at the edge of the picture (the last texel repeats), so nothing wraps at the screen's edge. | effect, debug build |
| LWD-12 | The distance fog comes last, after the fog of war (R-FOG-09). There is no sun highlight: the effect prepares the light's direction and does not use it. The base effect does not read the clouds; a mod's may (MCL-08). | effect |
| LWD-13 | Field `0x20` is not used by the best step. It is the opacity of the two cheaper ones. | debug build |

### The two pictures

| Rule | Behaviour | Source |
|---|---|---|
| LWD-14 | Both are drawn again every frame before the main picture, square, `Water_Render_Target_Resolution` clamped to 256..1024 (512 in the shipped file). They are drawn whenever the map has water and the step reads them, also when no water is in view. | debug build, data |
| LWD-15 | Mirror: the camera mirrored at the water height, with everything below the water cut off. Below: the normal camera with everything above the water cut off. `Water_Clip_Plane_Offset` moves both cuts so that the pictures overlap by it; it is 0 in the shipped file. | debug build |
| LWD-16 | Drawn in both: the ground, ground meshes, opaque and see-through objects. Not drawn: shadows and their darkening, water, fissures, silhouettes behind objects, lasers, bloom, heat, tracks, decals, blob shadows, and the fog of war of the ground. Objects whose effect reads the fog of war still do. The distance fog is on. | debug build |
| LWD-17 | An object takes part only if its type says so: `No_Reflection_Below_Detail_Level` for the mirror, `No_Refraction_Below_Detail_Level` for the below picture. It is drawn when the player's detail level is at least the value. Without the tag the value is 99, which means never. In the shipped data about three quarters of the unit and building types and a quarter to a third of the map prop types take part; no projectile or particle type has the tag. | debug build, data |
| LWD-18 | For water at the best step the mirror picture starts white and the sky domes are hidden: the sky comes in once, by LWD-10. Where nothing is mirrored the factor is therefore 1. In the other cases (the middle step, ice) the domes are left on and the background is the sky background colour. The below picture always starts with that colour. All land sky dome types of the shipped data take part (value 0). | debug build |

### The cheaper steps

| Rule | Behaviour | Source |
|---|---|---|
| LWD-19 | Middle step: one read of the wave texture as a slope moves the mirror picture; colour = mirror x 0.7 C x fog of war, opacity = 0.95 x field `0x20` x LWD-02. No below picture and no sky cube. | effect, debug build |
| LWD-20 | Lowest step: the base texture (field `0x1e`) moved by the second scroll record, times C, with field `0x20` as opacity, times the fog of war. No extra picture; it writes no depth. | effect, debug build |

### Ice and lava at the best step

| Rule | Behaviour | Source |
|---|---|---|
| LWD-21 | Ice is opaque. Lit = ice x C x sun colour x max(0, bump . sun direction), without ambient light. Colour = fog of war x mix(2 lit, mirror, alpha of the ice texture). Ice texture is field `0x1d` with the first scroll record, bump texture field `0x1e` with the second. The mirror read is moved by the bump's xy times field `0x18` itself, as a fraction of the picture, not divided by the depth. | effect, debug build |
| LWD-22 | Lava is opaque and has no mirror. Crust = 2 x crust texture x (fill light + sun colour x bump . sun) + C x sun highlight colour x h^5, with h the bump against the half vector. Colour = fog of war x mix(glow texture, crust, alpha of the crust texture). Glow is field `0x1d` with the first scroll record; crust `0x1e` and its bump `0x1f` use the second. | effect, debug build |
| LWD-23 | Both take the distance fog last. | effect |
| LWD-26 | No step of the three effects cuts its colour at 1 before the fog of war: the product is made first and cut when it is written. So a very bright place out of sight stays brighter than the cut colour times the fog of war. The fill light of lava is a vertex colour and is cut at 1 by itself. The distance fog blends the cut colour. | effect; that the cut comes before the distance fog is assumed |

## Project policy

- `--eawr-map-water` chooses how the plane is drawn, and the environment variable `EAWR_LAND_WATER` does the same for a battle
  that the menus start. `standard` is the default: water by step `2`, ice and lava by LWD-21 and LWD-22 without a mirror picture (legacy EAWR-13741). The others are
  `stand-in` (one even sheet for all three, the look before that), `none` (no plane, for measuring the ground),
  `0`, `1` and `2`, and `refused`: `2` as if the graphics card had refused the mirror picture. `refused-tile` and
  `refused-setup` refuse the second tile of `2`, before and after its upload. There is no entry in the options menu.
- `0` is LWD-20 with the soft shore. It writes depth, unlike the original's lowest step, so that tracks, grass and units in the
  water keep one order at every step.
- `1` is the best step without its mirror picture: the waves, the sky and the view through the water. The mirror picture counts as
  white, the original's own value where nothing is mirrored (LWD-18). It costs one copy of the screen while water is in view.
  Only this look and `2` read that copy, so only they are cut into tiles of 16 x 16 cells, each an object with its own bounds: the engine
  makes one copy in a frame that draws any tile and none in a frame without one. Neighbours share the places and the opacity of
  their common line, and all tiles share one texture and one clock.
- `2` is `1` with the mirror picture (LWD-14 to LWD-18), for ice too. The camera stands at the eye mirrored at the water and looks
  straight up, with the water as its near plane, so nothing below the water is drawn. The picture is a map of the water surface
  and is read by the place where the moved pixel meets the water. That is the original's picture up to the place of its texels.
  - Drawn: the ground without fog of war, and the objects whose type takes part, each by its own type. No shadows: the picture has a sun of its own
    without them, so the shadow map is not drawn again. No bloom, effects, tracks or markers. The bloom is a pass of the whole scene, so the mirror camera has
    a compositor of its own without it.
  - Unlike LWD-14 it is drawn only while the camera sees a tile of the water; ice is tested by the same tiles.
  - For water the picture starts white and has no empty places (LWD-18). A surface that only adds light, such as a glowing globe, changes
    nothing over white, and a half see-through one mixes with white.
  - For ice the picture starts empty instead, because the sky cube stands where nothing is mirrored, in place of the domes in the
    picture. So a surface that only adds light counts as solid there and is too dark, and a half see-through one is a little too
    dark. This is step `2` for ice, which is not the default.
  - A translated effect that places its vertices as the engine does stands in the picture as it is. One that moves them (a plant in the
    wind) stands still there. The light and the highlight of a translated effect are those of the scene camera's eye, not of the mirrored one.
  - Silhouettes behind objects are left out of the picture (LWD-16).
  - `EAWR_LAND_WATER_MIRROR` sets another size than the game's, for measuring.
- Graphics memory, measured on a GTX 970 at 1920x1080: the copy of the screen and of its depth takes 33 MB, that is 16 bytes per pixel,
  so 133 MB at 3840x2160 by calculation. It is there from the first frame, also without water in view. The mirror picture takes 17 MB at
  the game's size of 512, whatever the size of the screen; 2 MB until water comes into view.
- The view through the water is the picture already drawn, not a second pass. A place that stands above the water is not taken.
  Known differences: shadows on the ground stay visible under the water, and see-through things under it are missing (missing, not dark:
  the picture is copied before they are drawn). The fog of
  war is taken out of that part once, because the picture already holds it.
  LWD-17 is not followed there: rocks and plants under the water that the original leaves out of its below picture are seen (legacy EAWR-12342).
- The sky cube is made once per battle. We do not draw a light change by script, and a battle starts with the map's first light
  instead of a random one.
- A turned sky: the original reads the sky cube in the axes of the wave texture (LWD-10), and so do we.
- Until the sky cube is drawn, and on a light without a drawable sky, the sky background colour of the light (`0x15`) takes its
  place (LWD-18).
- When the graphics card refuses the mirror picture, water is drawn by step `1` and ice as by default. When a program of the plane is
  refused, the next cheaper step takes its place: `2`, `1`, `0`, then the even sheet. Ice at an explicit `2` goes to `0` first; ice at
  the other steps and lava go to the sheet. What the refused step had already uploaded is released. The map loads
  in every case, a mirror picture that nothing reads is given back, and load note `EAWR-LOAD-1243` says what is drawn and why.
- Ice and lava follow LWD-21 and LWD-22 at every step and by default. Without a mirror picture, as by default, ice shows the sky cube along the
  mirrored view, bent by the bump.
- The textures move by the clock of the clouds.
- LWD-25 holds for our sky cube too, for every surface on land that mirrors the sky. Not followed: the stored tilt and angle of the
  dome, which the visible sky does not use either.
- Holes (LWD-24): the ground is left out of the picture and of the shadows. Movement, sight, the mouse and the minimap read the
  stored ground as before; the original's mouse does not look at holes either. Not followed: LWD-27. There our ground stays solid,
  because it is not blended.
- Where nothing solid lies below the water, step 1 takes the sky cube in the view direction as the below picture.

## What the stand-in leaves out

- Water: one even opacity (field `0x20`) and one still texture (field `0x1e`), so the shore is a hard line. These are the
  fields of the original's lowest step, without the soft shore of LWD-02.
- The sheet is one quad and reaches past the map. On a map with holes it lies only on the cells where the original's water is seen
  (LWD-01, LWD-02): on the cloud city map, 79 % holes, the plane lies below all stored ground and is never seen.
- Ice: the stand-in draws field `0x1e`, which on every shipped ice map is the bump texture and not the ice (LWD-21).
- Lava: the stand-in draws the crust without light, movement or the glow below it (LWD-22).

## Seen in pictures

- The steps beside the original, 29 December, mean difference per patch of 40 pixels on the water for `0`, `1` and `2`: 22.3, 20.1 and
  13.0 at one house on Naboo, 21.6, 15.6 and 15.4 at the other, 30.8, 11.4 and 8.9 at the lake on Saleucami.
- Step `0` against the even sheet, both beside the original, on the pixels that the water changes: the mean difference per patch
  of 40 pixels falls from 27.6 to 23.0 and from 33.5 to 23.1 of 255 at two places on Naboo, from 15.9 to 8.0 on Kamino and from
  32.7 to 31.2 on Saleucami and from 15.4 to 7.4 on Honoghr. The lake on Saleucami is red in the original because it mirrors the sky; only step `1` has that (10.7).
- Naboo, two places, noon and sunrise: computed from our own picture of the ground without water and the sky cube of sunrise, the
  rules LWD-02 and LWD-09 to LWD-12 give the original's colour to within 11 to 24 of 255 per patch down to a depth of 10.
- LWD-25 seen on Naboo: the mirrored clouds lie where the original has them only with the sky not turned. Water deeper than 10 at
  one house, patches of 40 pixels: mean difference 8 of 255 at sunrise and 8 at noon (with the turned sky 27 and 17), correlation
  0.94 and 0.80 (0.85 and 0.60). At a second place the mirrored cliff that step `1` leaves out hides the effect (LWD-15).
- A battle on Naboo that starts at noon has brown water in the original, as LWD-10 says: 114, 103, 67 and 105, 95, 56 at two
  places, ours 92, 86, 53 and 119, 108, 65 (the waves of the two pictures are not at the same moment). Set by script to noon after
  another start, the same place is 80, 105, 114. The original picks the light of the start at random (R-SEL-03).
- Waves on Naboo (not turned): two patterns at 135 and -132 degrees and equal speed, as LWD-05 and LWD-06 say, both 11 % slower
  than the rule. A control on computed water gives the rule's values exactly, so that is the speed of the game's clock in the film.
- The same measurement on our own pictures of Kamino at step 1 gives the rule exactly (both waves 16 units per second, at 60 and
  -30 degrees).
- Ice on Ilum at noon: 184, 207, 213 on average, the original 183, 205, 212, with the same spread.
- Lava on Mustafar at noon: glow and crust lie where LWD-22 puts them; 195, 42, 2 on average, the original 184, 39, 1.
- Kamino: the rules, computed for the camera of the picture with our own sky, give 25, 32, 51 and a spread of 18; the original has
  23, 30, 49 and 18. Our picture is brighter, 63, 65, 80 where the film has 26, 34, 53, because the ground that we draw in the
  holes shows through (LWD-24): the sea is 7 deep there and so 70 % opaque.
- The bright patch on Kamino is the moon, mirrored: it lies where flat water mirrors the direction to the light, within 8 degrees.
  With holes, with the moon in the sky cube and with the sky not turned (LWD-25), the computed water follows the mean of the film
  within 6 of 255 (correlation 0.96). Our picture without the holes already has the pattern of the film, with a correlation of
  0.94 over patches (0.63 with the sky turned and without the moon).
- The original does not renew the sky cube when a script changes the light: at noon, set by script, the water of Naboo keeps
  another sky (it fits the one of sunrise; the light of that start is not known). The debug build marks it as outdated when a map
  is loaded and when the graphics card has lost it, and draws it with the next frame; a change of the environment does not mark
  it. A battle therefore keeps the sky it starts with.

## Unknowns

- Texture filtering is not set by the effects for these reads; the engine's default was not read.
- LWD-06 on a turned scroll record: on Kamino (turned by -11 degrees) the first wave moves as the rule says, the second at 13.5
  units per second and -20 degrees instead of 16 and -30, the same at four places in two films. The cause is unknown.
