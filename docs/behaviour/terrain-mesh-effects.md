# Terrain mesh effects: TerrainMeshBump.fx and TerrainMeshGloss.fx

## Applicability

Two stock effects for models that stand on a land map but are shaded like its ground: mountains, rock formations, cave
doors and arches, city blocks, walls, squares, walkways and tunnels, the wampa cave and the Geonosis towers. The stock
game has 55 visible `TerrainMeshBump` meshes in 46 models and 8 `TerrainMeshGloss` meshes in 5 models; mods add more.
Almost all are land props.

Read from the compiled effect files of the installed game (stages and constant tables) and described in our own words.
The consumer is `src/presentation/godot/legacy/terrain_mesh.hpp`.

## Rules

| Rule | Behaviour |
|---|---|
| TME-01 | Highest-detail techniques: `TerrainMeshBump` sph_t2 (vs_1_1, ps_2_0), vertex type `alD3dVertNU2U3U3`; `TerrainMeshGloss` sph_t1 (vs_1_1, ps_1_1), vertex type `alD3dVertNU2`. Parameters: Emissive (0,0,0), Diffuse (1,1,1), Specular (1,1,1), Shininess (unread), BaseTexture, and NormalTexture for the bump effect. |
| TME-02 | Neither effect multiplies its light by the colour of the object's light scale; only its alpha is written. The other hull effects do. Texture coordinates are the authored ones, with no offset or scroll. |
| TME-03 | `TerrainMeshBump`. Vertex: fill = clamp(Diffuse x fill-light irradiance(world normal) + Emissive); the sun and half vectors are projected on the authored tangent frame and normalized. Pixel, with n = 2 (normal - 0.5) and f = n.L: the sun weight is f when f >= 0 and -f / 4 when f < 0, so relief stays visible on the side turned away from the sun. RGB = 2 base.rgb (weight x Diffuse x sun diffuse + fill) + 2 base.a x sun specular x Specular x clamp(n.H)^16. The gloss mask is the BASE texture's alpha, not the normal map's. |
| TME-04 | `TerrainMeshGloss`. Vertex: D = clamp(Diffuse x full irradiance(world normal) + Emissive), S = clamp(Specular x max(N.H, 0)^16 x sun specular). Pixel: RGB = 2 base.rgb x D + 2 base.a x S. This is the `BatchMeshGloss` program with twice the highlight and without the light scale. |
| TME-05 | Both multiply the result by the fog-of-war texel at the pixel's ground position, and both compute the distance fog factor per vertex. |
| TME-06 | Both also multiply by the cloud-shadow texel at the pixel's ground position. |
| TME-07 | Both passes draw opaque: blending off, depth write on, depth test LESSEQUAL. |

## Project policy

- TME-05 uses the stages the other land props already have: the derived land fog-of-war multiply on stored RGB (LC-87 in
  `walks/land-combat.md`) and the distance fog list.
- TME-06 is drawn by the map's one cloud layer, which the terrain reads too, so props and ground darken together
  ([map-cloud-layer.md](map-cloud-layer.md)).
- The gloss result is clamped before the fog-of-war multiply, as for `BatchMeshGloss`. Whether original hardware clamped
  the ps_1_1 intermediate there is unverified; it only matters for overbright pixels inside partial fog.
- Both receive the scene's shadows, like the other lit land props.
- No original capture has been compared yet.
