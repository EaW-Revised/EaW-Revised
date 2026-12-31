# Land ground relief: the light on the ground's textures

## Applicability

The ground effect of the land maps (`TerrainRenderBump`): how one texture layer is lit through its relief texture. Which layers
a cell shows is in [land-ground-layers.md](land-ground-layers.md), clouds in [map-cloud-layer.md](map-cloud-layer.md), distance
fog and fog of war in [p1-effective-environment.md](p1-effective-environment.md).

Read from the compiled effect of the installed game (vertex and pixel programs, constant tables, sampler states) and from the
debug build's draw of a layer, described in our own words, and compared with original pictures of three maps.

## Rules

| Rule | Behaviour |
|---|---|
| GRL-01 | Inputs of a layer: colour texture (field `0x0c`), relief texture (`0x13`), tint (`0x0a`) and highlight colour (`0x0b`). The field for the highlight's sharpness (`0x06`) is handed over but no program reads it. |
| GRL-02 | Best technique, one pass per layer. Colour = 2 x texture x (saturate(n . L) x sun colour x tint + saturate(fill light x tint)) + texture alpha x saturate(n . H)^16 x sun highlight colour x highlight colour. All values are stored values. The highlight is not doubled, unlike the one of the rock models (TME-03). The relief side turned away from the sun gets no sun at all. |
| GRL-03 | n is the relief texel times 2 minus 1, read at the colour texture's coordinates and not normalized. A layer without a relief texture uses the flat texture `Generic_Flat_B.tga`, so it keeps the sun, the fill light and the highlight (debug build). |
| GRL-04 | L (toward the sun) and H (halfway between the sun and the eye) are turned into the frame of the layer: the U direction and the V direction of its texture, seen from above, laid on the slope of the ground, and the ground's normal. The frame is not made square on a slope. |
| GRL-05 | The fill light is the environment's light without the sun, taken at the ground's normal. |
| GRL-06 | L, H and the fill light are worked out at the grid's vertices; L and H are normalized there and interpolated without normalizing again. So at a sharp rim, where the normals of two neighbouring corners differ much, the highlight fades between them instead of drawing a bright band. |
| GRL-07 | The pixel program is of shader model 1.4. Constants of that model end at 1, so a sun colour, a tint or a highlight colour above 1 acts as 1, each on its own. This is from the public description of the model; the highlight measured on Mandalore fits it (see Checks). A layer's colour ends at 1 as well, highlight included. |
| GRL-08 | Order: light, clouds (the whole colour, highlight included, before it is limited to 1), distance fog; then the fog of war as a pass of its own. The original's shadows darken the finished ground, highlight included. |
| GRL-09 | Cheaper techniques, chosen by the shader detail setting: one without the relief texture, with all the light and the highlight at the vertices; and a fixed one without a highlight. No distance switches the relief off. The tactical overview and the mirror of the water draw each patch from one picture made at load, lit at the vertices (debug build). |
| GRL-10 | A vertex normal is the slope over the eight samples around it, the straight neighbours counting twice (debug build). |

## Project policy

- GRL-01 to GRL-08 and GRL-10 are the default. `--eawr-ground-relief off` draws the colour texture under the vertex light
  instead, and the environment variable `EAWR_GROUND_RELIEF=off` does the same for a battle that the front end starts. Both are
  for checks; the menu has no option for it. A scene without lights draws no relief.
- Cost on a GTX 970: 0.7 to 0.8 ms per frame at 1920 x 1080. Graphics memory and loading time: 6 MiB and 0.1 s on the stock map
  Mandalore, 176 MiB and 2.8 s on a Remake map whose 33 relief textures of 1024 pixels stay unpacked.
- The normals of GRL-10 are in a table with one texel per grid sample. The layers' values (tile, angles, tint, highlight) stand in
  the rows below, so the relief ground needs four textures and leaves the fifth and last to the live fog of war. The program leans L and H at the three corners of the
  pixel's triangle and blends them (GRL-06).
- Deviation: the eye direction in H is the pixel's own, not the corner's. The ground without relief keeps its vertex
  normal: the slope between the two straight neighbours.
- Each relief texture is on the card once, at one size for all of a map, and stays block-compressed (BC3) as the files are. A file
  with all its smaller levels is copied. One without them, or of another size or format, gets levels averaged from its unpacked
  texels and is then compressed once. When a map has so many of those that it would load slower than with unpacked textures, all
  its relief textures stay unpacked (four times the memory) and load note `EAWR-LOAD-1251` says so.
- The relief textures and the table of normals are used only when the graphics card has both. When it refuses one, both are
  freed, and the map loads and draws its ground without relief, with load note `EAWR-LOAD-1250`. `--eawr-ground-relief refused`
  and `refused-normals` are developer's checks of that way, and `unpacked` one of the other.
- Unpacked, the relief textures took 11 to 24 MiB on six stock maps and 177 MiB on a Remake map with 33 of them at 1024 pixels.

## Checks

The colours were computed by these rules for the camera of an original picture and compared with it in a band of fine detail
(1 is a perfect match). The camera was found from matched points of the ground. The ground was then compared in squares of 56
pixels; every version could move by up to 3 pixels per square, because a small error of the camera hurts fine relief most.

| Picture | Colour texture alone | With relief and highlight | Relief mirrored along U / V | Squares where relief is better |
|---|---|---|---|---|
| Mandalore, noon | 0.62 | 0.92 | 0.73 / 0.42 | 20 of 20 |
| Tatooine, noon | 0.85 | 0.94 | 0.83 / 0.76 | 91 of 96 |
| Naboo, close-up of a cliff, sunrise | 0.69 | 0.77 | 0.57 / 0.66 | 59 of 63 |
| Naboo, cliff from the battle camera, sunrise | 0.79 | 0.81 | 0.73 / 0.76 | 47 of 64 |
| Manaan, paving and pits, noon | 0.41 | 0.59 | 0.55 / 0.52 | 27 of 33 |

On Naboo about half of the light is the fill light, which has no relief. Manaan also shows GRL-06: worked out per pixel, the
rules draw a bright band along the rims of its pits that the original does not have (0.55 instead of 0.59).

The pictures drawn with the switch off and on were compared with the originals in the same way, in areas of open ground:
Mandalore 0.65 and 0.90, Tatooine 0.81 and 0.96, a ribbed panel on Manaan 0.54 and 0.80, paving on Manaan 0.74 and 0.78. On a
Remake map (a compressed film frame, its camera about 40 pixels off) relief is better in the three areas tried, 0.48 and 0.60 in
the best one.

Strength of the highlight, relative to the sun and fill light of the same picture (1 is GRL-02 with GRL-07), in the area of
Mandalore that matches best: 0.8 to 1.2 in red, 0.9 to 1.1 in green and 1.0 to 1.1 in blue. The computed highlight has to stop
where the layer's colour reaches 1; without that the fit gives about half.

## Unknowns

- The strength of the highlight is measured on one map. The other pictures, Manaan included, have too little of it to tell.
