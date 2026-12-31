# Texture mip upload

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-01 | A valid multi-level DDS chain may stop before 1x1. Preserve the decoded asset and every authored level; complete only the upload copy through 1x1 because Godot's image API accepts a full-chain boolean rather than an explicit level count. Single-level images remain unmipped, except under MT-02. | Partial-chain upload failure (legacy EAWR-4638): debug-build texture creation requests default mip levels; the referenced texture API defines a complete chain. Synthetic renderer contracts and graphical DXT1/DXT3/DXT5/RGBA uploads cover seven authored levels of a 1024-square image. |

Missing uncompressed levels use a channel-wise box average, including odd edges
and one-pixel axes. Missing compressed levels replicate the nearest source block
on a halved block grid, retaining its encoding and selectors. This is an explicit
approximation for the absent levels, rather than a claim of identical retail
filtering. Existing compressed levels remain byte-identical and compressed,
avoiding a full-image expansion or recompression during loading. The same rule
applies to mesh and normalized particle uploads. GPU accounting includes the
generated tail, including when texture pressure drops authored top levels.

An alpha-only DDS stores one byte per texel. Its upload copy is luminance and alpha, two bytes per texel. The colour depends
on who draws it:

- On models a sample is (0, 0, 0, alpha), as Direct3D 9 gives for this format: black with the stored alpha, at every level,
  the generated tail included, and in the layers of a texture array.
- In the user interface it is white with the stored alpha.

GPU accounting counts the two bytes; the content key and the decoded asset keep the stored one. An opaque diffuse texture may
still not be alpha-only.

The DDS decoder's accepted formats and partial mip counts do not change. Bytes
after the last level of a DDS chain are ignored with a decode notice; they never
become a further level. Levels the header does not declare are kept only when they
fill the rest of the file or run down to 1x1. The generated tail never becomes part of the decoded asset or content
identity. No mod names, file names or retail mip counts drive this adaptation.

## MT-02: chains for the single-level textures of opaque surfaces in the space and land composes (legacy EAWR-5989, EAWR-6723)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-02 | The BaseTexture and the normal-map bindings of every opaque surface the space or land compose draws, ships, stations, props, asteroids and debris alike (every `LegacySelector` that is not a transparent-phase effect; the normal-map bindings are the family's `flat_normal` ones in `legacy/`) are handed to the renderer with their missing mip levels generated down to 1x1, in the texture's own format, when the texture stops above 1x1 (a single level or an authored partial chain). Each new level is a 2x2 box average of the stored 8-bit values, round to nearest, no colour-space conversion; authored levels stay byte for byte. A normal map gets the same plain box average (see below). In the space compose the work runs on the texture read-ahead's reader threads while the initial compose loads; in the land compose it runs on the loading thread while the map composes; never during the battle. | Debug build: the effect texture request asks for a full chain with mip filter 5 (box) in the file's own format (legacy EAWR-5989). Rig arm with retail-style chains on the 20 hull colour and normal maps of one Star Destroyer: blink events 102 to 37, hull brightness 0.99, lights peak 0.88. Repo tests `texture_chain_contracts`, `texture_prefetch_contracts`, `compose_texture_cache_contracts`, `python_presentation_renderer_land_texture_chain`. |

Why: a surface far away (a ship's hull, above all) samples a full-size texture at 16-64 texels per screen pixel, so a pixel lands on a
bright or dark texel and the surface speckles and shimmers. A chain averages them. Fine detail is softer at
distance, as in retail.

Formats: BC2 (DXT3), BC3 (DXT5), BC1 (DXT1) without 1-bit alpha, and uncompressed 24- and 32-bit (rgba8, bgra8,
bgr8). Other formats (BC4, BC5, BC7, 8-bit) and BC1 with alpha are left as they are. Block-compressed levels are
re-encoded by this project's own encoder (`src/assets/texture_chain.cpp`, written from the public S3TC block
layout; no third-party code and none of retail's).

Colour space: the images are uploaded as plain 8-bit data and the adapters compute on stored values (docs/rendering.md
colour policy), so the average of stored values is what the sampler's own linear filtering already blends; no sRGB
conversion happens in the chain.

Normal maps: retail's request is a plain box filter with no renormalisation, and the bump adapters do not renormalise
the sampled normal either, so the averaged normals get shorter at distance and the highlights soften. The chain does
the same: a normal map gets the plain box average, as the rig arm measured. Scaling each averaged normal back to unit
length is written (`renormalize_normals`) but off: `renormalize_normal_chains` in `texture_chain.hpp` is the one place
that decides, because unit normals keep their full specular peaks at distance, which is unmeasured and may bring hull
specks back.

The ship window lights are not in the class: the additive effects are transparent-phase selectors, and a chain dims
their far lights (retail's look) while the owner prefers the original brightness. Adding them back is one change in
`texture_processing_for` (`apps/viewer/src/compose_texture_cache.hpp`).

Scope and limits, so nothing here is a hidden rule:
- Selected by effect phase, material slot (from the family table) and format, never by file or mod name. It covers every
  opaque surface the space compose draws, not only ships: stations, map props, asteroids and debris too, and a planet
  family's own normal binding (`Planet_Deathstar`). Alpha-tested foliage (`Tree.fx`) has its alpha averaged, so cut-outs thin
  at distance, as in retail.
- In space, the initial compose builds chains alongside texture read-ahead on the Separate render thread. The loader
  handles reads the workers failed or have yet to start. The Safe render thread has no read-ahead.
  The slots composed with read-ahead at the start (the starting fleet and the
  purchase slots, up to `purchase_slots` per type and player) get chains. A ship composed during the battle starts
  with the authored levels. When the shared texture stream can build a missing chain, its worker completes it later.
  The initial upload stays separate from a completed chain of the same file.
- Land battles get the same chains (legacy EAWR-6723), and those of MT-04 as well: the land compose loads the BaseTexture and every further
  texture of every placed unit, building and prop through one loader that applies the policy of the space compose
  (`space_base_processing_for` and `binding_processing_for`, by effect phase and family slot, never by file or mod name). So the
  see-through effects have theirs too. Grass and bushes need it most: the installed Remake chain ships all four of its grass
  textures and all ten of its bush textures as one level, and without a chain single dark texels stand in the picture. The stock
  files have full chains and look as before. There is no read-ahead on land: the chain is built on the loading thread while the
  map composes, once per path and policy, and never during the battle. A land texture re-admitted after a GPU eviction gets the
  authored levels back, as in space. A translated material reads its textures itself. On a land map and in the unit preview it draws the
  levels of the file first, and a worker of the renderer makes the missing ones and puts them in place, also after an eviction.
- Land water gets the plain chain (legacy EAWR-6764): the water plane texture and the river, track and water-decoration textures are
  sampled with linear mip filtering, so the land compose completes a chain stopping above 1x1 on the loading thread with the plain
  2x2 box average (`ChainKind::colour`, the kind the environment textures take), once per water texture, never during the battle.
  The water shader samples no bump texture, so there is no normal chain. Debug build: the terrain water textures are read with
  the create-mips flag on (mip filter 5, box), as in MT-02. A stock water texture ships a full chain (273 water-class files
  scanned, all complete bar a loading screen), so stock output is unchanged; the gap was mod-only.
- The terrain blend layers need no rule: the renderer keeps only the top level of each layer, resizes the layers to one edge and
  regenerates the whole chain, so a layer is mipped whatever its file holds (`test_land_water_chain.py` pins this).
- A file wanted both by a chained slot and by another effect is held and uploaded twice (chained and plain).
- Under [GM-01](../performance/gpu-memory.md), surfaces sharing an immutable decode reuse its pair of content
  digests. Compute them once after selecting the pending chain, including its kind in the identity. Extending the
  chain invalidates the pair. A direct decode during a live arrival follows the same rule as a read-ahead result.
  The synthetic `compose_texture_cache_contracts` test checks twelve requests, both keys, distinct chain policies
  and invalidation on extension. This is an engine cache rule.
- Odd sizes floor-halve like the level sizes (a last odd row or column drops out of the average).
- The renderer holds only the finished chain: dropping top levels under texture pressure (GM-04) reads the resident
  levels back and never regenerates.
- CPU memory: the texture's CPU snapshot is freed after upload like any other. The recipe verifies the file against the
  authored levels alone (`assets::Source::authored_levels`, `texture_recipe.hpp`), so a chained texture costs no
  system RAM beyond the read-ahead's transient buffers. The exception: an upload that is not eagerly resident (a
  small card under VRAM pressure) keeps its snapshot until its first admission, as it always did; that snapshot is now a
  third larger for a chained texture. A model re-admitted during play (after a GPU eviction) gets
  the authored levels back, not the generated ones: a regeneration costs 16-218 ms a texture on the thread that asks,
  and play does not pay it. That ship looks as it did before this rule until the next load.
- The space renderer is the exception, because ships share it with the sky: its loader (`reload_space_texture`) makes the
  generated levels again, in the way the source records (`assets::Source::generated_chain`: plain, or brightened for a
  glowing surface). The check after the upload compares every level, and a ship re-admitted during play looks the same.
- Re-admission happens only while the resources do not fit the card (GM-05), and it reads in the frame that asks. Then the
  textures with generated levels keep their CPU snapshot. Snapshots already released when a battle runs over budget come back
  on the upload identity pool, a resource leaves the card once its own are here, and until all are the budget lowers no
  detail (GM-04, in any renderer) for room that is about to be free. So play never regenerates a chain
  (`TextureRecipe::keep_generated`).

## MT-03: chains for the single-level textures of particle systems (legacy EAWR-6724)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-03 | The colour texture and the bump normal texture of every particle system (battle effects, unit emitters, debris, land map particles, galactic corruption, the effect probe) are decoded through one loader that completes a chain stopping above 1x1 (a single level or an authored partial chain) with a plain 2x2 box average of the stored 8-bit values (`assets::extend_mip_chain`, `ChainKind::colour`), in the texture's own format. Authored levels stay byte for byte; a complete chain, or a format the generator does not handle, comes back as decoded. The generator covers BC1 without 1-bit alpha, BC2, BC3 and the 24- and 32-bit uncompressed formats; BC4, BC5, BC7, L8, A8 and BC1 with 1-bit alpha stay as authored (a gap, not covered here). The chain is built when the texture is first resolved by an owner: the battle effects, unit emitters and debris resolve every texture their battle can draw at load (the effect prewarm), so no chain is built on a battle frame; the load-time counter `particle_chains` in the startup report (`builds_after_first_frame`) shows it. The land map and galactic corruption owners resolve on the first spawn of an attachment, outside battle play. Additive particles take the plain chain, not the brightness-compensated one: the sprites are smooth, so a box average keeps their mean brightness (a lit battle capture on a large mod, same map, pose and tick, differs from the unchained build in 27 pixels by more than 8 levels and not at all in whole-frame mean luma), and the plain box is what the retail request builds. The normal texture takes the colour kind too, which is the same output while `renormalize_normal_chains` is off (the loader asserts that). | Debug build: a particle system loads its colour and normal textures through the file loader with the create-mips flag on, which asks for a full box-filtered chain whatever the file holds (legacy EAWR-6724). Repo tests `particle_texture_load_contracts`, `python_presentation_renderer_particle_texture_origin`. Cost numbers are recorded in the pull request that added this rule. |

## MT-04: chains for the remaining space compose textures (legacy EAWR-6725)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-04 | The space compose (MT-02), and the land compose for (a) and (b), also completes the chain of (a) the BaseTexture of the alpha-blended (non-additive transparent) materials, with the plain box chain (the additive materials keep their brightness-compensated chain); (b) every texture a material's family samples besides BaseTexture and its normal maps (gloss, specular, wave, distortion, cloud), with the plain box chain; the family's normal maps keep the normal chain; and (c) the BaseTexture and family textures of the fog-of-war unit surfaces, with the same processing the live compose gives the same materials; and (d) the BaseTexture, wave and distortion textures of the shield and cloak shells, with the plain box chain (built by the read-ahead's loader, since nothing offers them ahead). Each uses the same generator, formats and load-time read-ahead as MT-02: authored levels stay byte for byte, a complete chain or an unsupported format comes back as decoded, and a ship or shell composed during the battle (no read-ahead) still keeps its textures single-level. Mid-battle compositions stay out: a chain costs 16-218 ms a texture, which the battle frame cannot pay. | Debug build: every effect texture request asks for a full chain with the box filter, whichever slot or blend phase it belongs to (legacy EAWR-6725). Repo tests `compose_texture_cache_contracts`, `python_presentation_renderer_space_meshgloss_sky`. |
| MT-05 | A mesh texture is uploaded with its first image row on top whatever the file's stored row order: a TGA whose descriptor lacks the top-origin bit stores its rows bottom first, and V = 0 samples the top row of the picture. Evidence covers BaseTexture only (one retail capture of the corvette Engine_Glow, the owner's look check of the Remake star destroyer on 11-24); the upload applies the same rule to every family binding, and for the wave and distortion bindings it is unverified. A 164-model survey (stock and Remake) found no bottom-origin TGA in a normal or gloss binding (every such name resolves to a DDS); the only non-base bottom-origin TGAs are the Remake engine-glow wave and distortion textures (MeshShield). | The loader keeps the stored order and records `source_origin`; the mesh and shared-texture upload (`GodotRenderer::Impl::create_texture`) reverses the rows of an uncompressed bottom-origin level on its upload copy (`texture_rows_top_first`); block-compressed data and top-origin files are untouched. Before this rule such a texture sampled upside down: the corvette's Engine_Glow gradient (`Engine_Glow_Fancy_Yellow.tga`) was bright in the cone centre and dark at the rim, a filled cream disc instead of the retail thin ring (legacy EAWR-8308). Repo test `particle_texture_load_contracts`. |

## MT-06: the galaxy's sunlight-glow textures take the original's own request (legacy EAWR-10103)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-06 | The BaseTexture of a galaxy surface on a mode-6 sunlight-glow bone (a planet's glow quad or atmosphere ring, [meshadditive-mode6-glow.md](meshadditive-mode6-glow.md)) is not given the brightness-compensated chain of the other additive surfaces. A single-level uncompressed texture whose width or height is not a power of two is first resampled up to the next power of two of each axis (linear, texel centres, edges clamped), then its chain is the plain box average down to 1x1 (`ChainKind::power_of_two_colour`). A power-of-two texture is not resampled; a texture that ships a full chain (the stock glow) is unchanged. | Debug build: a mesh texture is created with the default width and height, a full chain and the box mip filter; the public Direct3D helper documentation says default dimensions are the file's rounded up to a power of two. Unverified: the original's resample filter and edge handling (ours is linear, clamped), and its resample of a block-compressed file that is not a power of two (ours leaves it). Repo tests `texture_chain_contracts`, `galactic_texture_chain_contracts`, GPU case `GalacticRemakeMapPlanetsHaveARing`. |

| MT-07 | The same surfaces are sampled anisotropically when the mounted `MeshAdditive` effect declares anisotropic minification on its sampler (the Remake 4.0 chain's does, with a maximum of 16; the stock effect declares linear filtering and is unchanged). The level is the render profile's, as for every anisotropic effect sampler (S-31): a player's default profile uses 16x, the retail capture profile none. | The original hands an effect's sampler states to the device unchanged (debug build, S-31); the states are read from the mounted compiled effect. Repo tests `galactic_scene_contracts`, `legacy_registry_contracts`, GPU case `GalacticRemakeMapPlanetsHaveARing`. |

Why: the Remake 4.0 ring texture is 250x500, black over half its height, and each of the ring's 100 segments spans its whole
width, so on the galaxy map (a ring about 1.5 px wide) the sampler reads the smallest levels. The brightness-compensated chain
gives those levels the file's own spread of brightness, and its 1x1 level the median, which is black here: the ring added
nothing. Other textures that are not a power of two are still not resampled, and other additive surfaces keep the compensated
chain (gaps, not covered here).

## MT-08: the cloud map of a galaxy planet's mounted effect (legacy EAWR-10566)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-08 | A galaxy planet surface drawn by the mod's mounted planet effect gets the plain 2x2 box chain for every family texture that is not a normal map (the cloud colour map), as for its base and normal textures. | As MT-02: the debug build's effect texture request asks for a full chain (box). Remake 4.0 ships its map cloud maps (2048 pixels) and its `_gc` planet textures (256 pixels) with one level; without the chain the 25-pixel map discs showed scattered bright points that the retail map at maximum detail (debug build) does not. |

## MT-09: backdrop layers in a space battle are filtered as their own effect declares (legacy EAWR-6779)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-09 | Every surface of the space backdrop that is drawn by one of the sky's own programs (gloss, additive, sky dome, nebula) is sampled anisotropically when the mounted compiled effect it names declares anisotropic minification, and with plain mipmaps when it declares linear. The level is the render profile's, as in MT-07. The planet body asks for anisotropic sampling with every effect (legacy EAWR-9527), also with the stock one, which declares linear. Backdrop surfaces drawn by a unit adapter keep that adapter's sampling: plain mipmaps for `MeshAlpha`, anisotropic for `Planet_Deathstar`. | The original hands an effect's sampler states to the device unchanged (debug build, S-31). Read from the compiled files on 2026-12-24: the stock effects declare linear, and so do Republic at War's apart from its starfield; the Remake, Awakening of the Rebellion, BFC, Thrawn's Revenge and Alliance at War chains declare anisotropic with a maximum of 16 on the additive, gloss, nebula and planet effects. The Remake's Coruscant is a flat disc about 72,000 units in radius seen edge-on, with the city lights on a second layer (`MeshAdditive2x`) that ships one mip level. Repo test `galactic_scene_contracts`. |

## MT-10. Battle textures and the mounted effect (legacy EAWR-12511)

| Rule | Presentation contract | Evidence |
|---|---|---|
| MT-10 | With `gaps`, a battle adapter samples a mipmapped texture anisotropically if the mounted effect's drawn technique requests anisotropic minification for that texture. This includes the fog variant and unit preview. Space installs the requests at population, after the backdrop (MT-09). The mesh names the file even when another adapter draws it. The space battle report counts visible instance surfaces whose material took the filter, before engine culling, in `filtered_battle_surfaces`. The render profile sets the level as in MT-07. Every other texture keeps its adapter's filter. The stock files ask for no change. Translated passes already use their own sampler states. The developer control `off` reads no effect versions. When the translator cannot run, no filter is requested either (SAC-41). | The original passes the sampler states to the device (debug build, S-31). The Remake chain requests 16Ãƒâ€” on ship hulls and tree foliage. CEV-04 and CEV-06 supply the texture names from the same read as the filter fingerprint. Tests `effect_version_contracts`, `shader_routes_contracts` and `legacy_family_contracts`. |
