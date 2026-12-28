# Map cloud layer: the moving cloud shadows of land maps

## Applicability

One tiling cloud texture per map darkens the ground of a land battle while it drifts. This note covers which effects read
it, on which terms it acts and what is still open. The map fields are R-WX-01 and R-WX-02 in
[p1-effective-environment.md](p1-effective-environment.md).

Read from the compiled effect files of the installed game and of six mod chains (vertex and pixel programs, constant
tables, sampler states) and described in our own words. Every effect file declares the three cloud inputs, because they
belong to a shared header. Only a program that uses them counts as a reader below.

## Rules

| Rule | Behaviour |
|---|---|
| MCL-01 | Stock readers: `TerrainRenderBump`, `TerrainRenderBumpDual`, `TerrainMeshBump` and `TerrainMeshGloss`, in every programmable technique that lights the surface. Base game and expansion agree, and so do all six mod chains. No other stock effect with a programmable stage reads the cloud texture: units, buildings, trees, grass, water, ice, lava and particles are not darkened. `Planet` and `Skydome` have a cloud texture of their own material, which is a different thing. |
| MCL-02 | Coordinates: u = U.xyz . P + U.w and v = V.xyz . P + V.w, where P is the vertex position in the world and U and V are the scene inputs `CLOUD_TEX_U` and `CLOUD_TEX_V`. They are computed per vertex, and nothing in the effects scales or moves them further. The terrain effects use their vertex position directly as P. |
| MCL-03 | Terms: the RGB of the texel multiplies the whole lit colour, diffuse and highlight together, after the doubling. The texel's alpha is not used and the surface's own alpha does not change. |
| MCL-04 | Order. Terrain: light, clouds, distance fog, and then the fog of war, which is a second draw of the ground alone, before any object (FOW-03 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md)). `TerrainMeshBump` and `TerrainMeshGloss`: light, then clouds and fog of war in the same pixel stage, and the distance fog last. In both cases the distance fog comes after the clouds, so far ground fades to a fog colour that the clouds do not darken. |
| MCL-05 | The dual terrain effect multiplies each of its two layers by the same texel before it blends them, which equals one multiply of the blended result. |
| MCL-06 | The texture repeats in both directions and is filtered linearly with mipmaps. Some mod chains filter it anisotropically in the terrain effect. The mesh effects and the dual terrain effect set only the texture and leave the other sampler states to the engine. |
| MCL-07 | `TerrainClouds` is a separate overlay: it draws the cloud texture unlit and multiplies the frame behind it, with its own pair of coordinate vectors. It would serve terrain drawn without the readers of MCL-01 (an inference). When the engine draws it was not followed. |
| MCL-08 | Whether an effect reads the clouds belongs to the effect file. One total conversion's `MeshAlphaScroll`, `TerrainWater` (technique `t0`) and `TerrainIce` (technique `t0`) also read them. Its water and ice multiply the whole colour, reflections included. Its `MeshAlphaScroll` multiplies the lit base colour only: the highlight is added afterwards and stays undarkened. Alpha is unchanged in all three. |
| MCL-09 | The terrain object owns the layer: texture and name, one size, a velocity vector and a current position. The size and the velocity are only stored when they are set (debug build). |
| MCL-10 | In a land battle the random draw, the weather pick and the script change of the environment all end in the same step, which hands the mode's render settings over again. That step sets the wind and the cloud layer (R-WX-01, R-WX-02). The cinematic switch changes the environment without that step, so the wind and the clouds stay those of the environment before it (debug build; that the script request reaches the land mode's own step is read from the call order, not observed). |
| MCL-11 | Drift: the position is (0, 0, 0) when the terrain object is made. Every render step adds the velocity times the step's time to it, in the same step and with the same time that advance the scene clock (W-01 in [vegetation-effects.md](vegetation-effects.md)): at most 1 s per step, and nothing while the game is paused (FD-74 in [frame-service-schedule.md](frame-service-schedule.md)). The position is not wrapped, and a change of the environment changes the velocity but keeps the position (debug build). |
| MCL-12 | Coordinates from the layer: after each step the original builds a transform that scales by the size and moves by the position, inverts it, and keeps its first two rows as the two coordinate vectors (debug build). With size s and position p that is u = (x - p.x) / s and v = (y - p.y) / s: the texture repeats every s world units along +X and +Y, is not turned by the heading, does not depend on the height, and the shadows travel with the velocity. |

## Project policy

- One cloud layer per scene: the texture and U and V are shared shader values, set once per scene and, for the drift, once
  per frame. One function holds the coordinates and the read; every reader multiplies by its result.
- The clock of the drift is the admitted frames of a live battle (FD-74), so the clouds stop in pause and follow the game
  speed, with MCL-11's limit of 1 s per drawn frame. Everywhere else it is the scene clock of W-09 in
  [vegetation-effects.md](vegetation-effects.md), which counts the same 0.03 s per frame, so the clouds stand still in a fixed capture.
- The position is computed as velocity times clock, because the viewer keeps one environment per battle. The offsets are
  reduced to 0..1, which a repeating texture does not show. After 8 h the clock wraps and the pattern jumps once.
- A scene without a cloud layer (space, a land map whose texture is missing, or a size of 0) has a factor of exactly 1.
- Coordinates are computed per pixel. They are linear in the position, so this gives the same result as per vertex.

## Unknowns

- MCL-12: the order of the steps was read. That the scaling leaves the position alone follows from other uses of the same
  helper (markers and models that are placed first and scaled afterwards stay where they are); the arithmetic of the
  inversion itself and the hand-over of the two rows to the effects were not read. An original picture of Naboo shows soft patches on the grass, which fits a repeat of some
  hundred units, but no picture was measured against the formula yet.
- What the original binds when the cloud texture name is empty or its file is missing.
- MCL-07: when the overlay is used instead.
