# Land ground layers: how the textures of a land map meet

## Applicability

Every sample of a land map's grid names one ground texture (a slot of the map's material list). This note says which
textures a cell shows and with which weights. How one texture lies on the ground (tile size, turn, tilt, tint) is in
[asset-formats.md](../asset-formats.md); clouds and fogs over it are in [map-cloud-layer.md](map-cloud-layer.md) and
[p1-effective-environment.md](p1-effective-environment.md), the light on
them in [land-ground-relief.md](land-ground-relief.md).

Read from the debug build (the step that makes the weights of a piece of ground, and the draw of its layers) and from the
compiled ground effects of the installed game, described in our own words, and compared with original pictures of one map.

## Rules

| Rule | Behaviour |
|---|---|
| GND-01 | The ground is cut into patches of 31 x 31 cells, counted from the map's first sample. Each patch is made and drawn on its own; nothing of a neighbour patch enters its weights (debug build). |
| GND-02 | In a patch every slot that at least one sample names is one layer. The layers are drawn in ascending slot order, each blended over what is already there by its own weight. The result is therefore not an even mix of a cell's corners: with weights a, b, c of the layers above the lowest one, the lowest shows (1 - a)(1 - b)(1 - c) (debug build). |
| GND-03 | A layer is drawn on every cell that has it at one or more corners. Its weight is 1 or 0 at each corner and bilinear between them. It is 1 at a corner whose sample names the layer, and at all four corners of a cell in which the layer is the lowest slot (debug build). |
| GND-04 | A material whose field `0x12` is not 0 is hard-edged: its weight is 1 at all four corners of every cell it touches. It therefore ends exactly on the cell line towards lower slots. A higher slot still lies over it with that slot's own weights: softly if it is an ordinary one, and over the whole cell if it is hard-edged too. A material without the field is an ordinary one (debug build). |
| GND-05 | The corner weights are stored per sample, not per cell. A corner that one cell raises to 1 (GND-03, GND-04) also counts as 1 in the other cells of the same patch that show the layer (debug build). |
| GND-06 | A material whose field `0x23` is not 0 is a hole. It is never a layer, but it still counts when a cell looks for its lowest slot (debug build). |

Stock use of `0x12`: 32 of the 135 land maps. On nine of them it covers three quarters of the ground or more (cities such as
Corulag, Coruscant, Manaan and Taris).

## Project policy

- GND-01 to GND-05 are worked out per cell when the map loads: at most four layers, lowest first, with one bit per corner.
  Layers under one that covers the whole cell are left out, so a cell of a paved map reads one texture. The ground program
  computes the weights per pixel; `terrain::blend_weights` is the same arithmetic on the processor.
- Layers whose materials show the same picture share one copy of it on the graphics card; size, turn, tilt and tint stay with
  each layer. Missing files share one grey stand-in. The report names both counts (`layers`, `layer_textures`).
- Those pictures stay block-compressed (BC3), as the relief textures do (`--eawr-ground-colours unpacked` is for checks): a
  BC3 file of the wanted size or larger, with all its smaller levels, is copied, so it shows its own smaller levels as the original
  does; every other file gets levels averaged from its unpacked texels and is compressed once. A map for which that would take longer than unpacking one picture per
  layer keeps them unpacked; `layers_compressed` in the report says which it was. On a GTX 970 a Remake map with 34 of these
  pictures loaded in 14.9 s instead of 17.4 s, and they took 45 instead of 181 MiB.
- GND-06: a hole is no layer here either, and a cell with four holes is not drawn (LWD-24 in [land-water-draw.md](land-water-draw.md)).
  Not followed: a hole does not count when a cell looks for its lowest slot. In the original the ground therefore fades out
  towards a hole with the lowest number (LWD-27); ours stays solid up to the line of the cell, because it is not blended.
  With multisampling a pixel on that line is shaded at a place inside the cell that is not drawn, so in the table of the ground
  program such a cell has the lowest layer of a drawn neighbour.
- With the ground relief off the weights apply to the colour textures. The lit colour is one light term times the blended
  texture, which equals lighting every layer first, except where a lit layer is brighter than white: the original clamps each
  layer. With the relief on, every layer is lit and clamped on its own.

## Checks

On two views of Taris at noon the brightness step across a predicted cell line was measured in the original picture, in a
computed picture and in the remake before this rule: 13.5, 17.7 and 3.7 of 255 in the first view. In the second view the
original's step is as sharp (21.6 against 31.9 and 4.7) but lies 8 pixels beside the prediction, which is what the matching
of the two cameras leaves over. Two of the four places measured match worse: 4.7 in the original against 20.3 by the rule,
though the edge lies straight in the same place by eye (not explained), and 2.0 against 7.1 over only 20 pixels. No
picture of a cell with three layers was measured.
