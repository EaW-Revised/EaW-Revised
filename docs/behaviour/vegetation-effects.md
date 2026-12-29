<a id="vegetation-effects-treefx-and-grassfx-p1-32-wind-147"></a>

# Vegetation effects: Tree.fx and Grass.fx (P1 XML unit placement, wind vegetation wind animation)

## Applicability

The EaW `Tree.fx` and `Grass.fx` effects as published for mod tooling (knowledge only; no source
text is reproduced), and the FoC engine's wind feed for them, read from the symbol-bearing FoC
debug build (vegetation wind animation). Rules below are public-source or engine behaviour unless marked project
policy. The consumers are `src/presentation/godot/legacy/tree.hpp` and `grass.hpp`, the
engine-free rule `include/eawr/presentation/lighting/wind.hpp` and the land map mode.

The motion the owner saw on FoC Naboo (vegetation wind animation) is this vertex displacement. It is not a model idle
animation: the trees and ground cover are rigid `Tree.fx` and `Grass.fx` meshes that no idle clip
drives.

## Tree.fx

| Rule | Behaviour |
|---|---|
| T-01 | Render phase `Transparent`, vertex type `alD3dVertNU2`; the DX8/SM1.1 technique `sph_t1`, pass `sph_t1_p0` (a second pass only restores sampler filtering). `sph_t0` is a fixed-function fallback. |
| T-02 | Parameters: Emissive float3 (0,0,0), Diffuse float3 (1,1,1), Specular float3 (1,1,1), Shininess float 32 (unread), BendScale float 1, BaseTexture, NormalTexture (declared, never sampled). |
| T-03 | Vertex colour D = Diffuse × SH irradiance (SPH_LIGHT_ALL quadratic form of the world normal) × LIGHT_SCALE.rgb + Emissive, alpha LIGHT_SCALE.a; specular S = Specular × max(N·H, 0)^16 × light-0 specular (Blinn half vector from the eye). Both are saturated to [0, 1]. |
| T-04 | Pixel RGB = 2 × texel.rgb × D.rgb + 2 × S × texel.a; alpha = texel.a × LIGHT_SCALE.a. |
| T-05 | Alpha test GREATER, reference 128; Z write on, LESSEQUAL; SRCALPHA/INVSRCALPHA blending only while LIGHT_SCALE.a < 1. Cull mode is not set by the effect. |
| T-06 | Base sampler: point min/mag, linear mip. |
| T-07 | Wind: world position += BendScale × WIND_BEND_VECTOR.xyz × z² × WIND_BEND_VECTOR.w, z being the vertex's height in its own mesh space (the pivot at the base, z up). The bent position feeds the specular half vector; the normal is not bent. The effect has no time term: the engine animates WIND_BEND_VECTOR (W-02). |
| T-08 | Project policy: LIGHT_SCALE.a is 1, so the pass is drawn alpha-tested in the opaque pass. It takes no shadow, because the original draws trees after its shadows, and it takes the land fog of war at the tree's own place (FOW-04 and FOW-06 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md)). The wind inputs follow W-09. |
| T-09 | The shadow of a plant stands still while the plant bends. In the original a shadow comes from the shadow volume of the model, and the program of `MeshShadowVolume.fx` reads no wind. That mesh is a flat outline of the whole plant with its leaves, or a trunk with a flat outline of the crown (T-10). We draw shadows with a shadow map: for a placed plant from its shadow mesh, which does not bend. Any other surface that bends casts from itself, with the bend left out (project policy, also for a translated `Tree.fx`). |
| T-10 | The flat outline hangs on a bone with billboard mode 4: the bone turns about its own upright axis (local z) until its local -y axis points to the sun as far as that turn allows (debug build). The sun is the first light of the record in use, also after a script chose another one. Mode 5 does the same with the wind; we leave it alone. Only the meshes on the bone itself turn, not those on its children. An outline drawn in the x-z plane, as in every stock tree, then lies broadside to the sun and its whole crown falls on the ground. One drawn in the y-z plane, as the crowns (`shadow_leaves`) in mod 1770851727, then stands edge-on and leaves hardly more than a line beside the shadow of the trunk. The turned bone gets one scale on all axes, that of its upright one. We turn every piece that draws without a skeleton and whose meshes all hang on one such bone, whatever its effect: once when it is made or moved and once for each new light, and the shared batches still draw it. While a pose has collapsed the bone, the turn waits until it is back. A piece that needs a skeleton keeps the pose of the file. An idle clip that sways the bone carries the turn along instead of facing the light anew in each frame (project policy). In the stock game 94 shadow meshes in 51 models and one glow (`w_kamino_tower_lrg`) have such a bone, in that mod 81 shadow meshes in 33 models. Two stock lamps have a light on one, which shines the same way after any such turn. |

## Grass.fx

| Rule | Behaviour |
|---|---|
| G-01 | Render phase `Transparent`, vertex processor `Grass`, billboard flag set, Z-sort flag 0 (compiled file; the original does not read this flag, BML-06 in [batch-mesh-light.md](batch-mesh-light.md)); technique `sph_t0` (VS 1.1, PS 2.0), pass `sph_t0_p0`. No fixed-function technique. |
| G-02 | Parameters: Emissive float3 (0,0,0), Diffuse float4 (1,1,1,1) (alpha = base opacity), Diffuse1 float4 (1,1,1,1), BendScale float 1, BaseTexture. A parameter the effect does not declare is ignored. |
| G-03 | The effect turns each card about the vertical axis (+z of its mesh) through the middle of its clump, before the wind moves it. Then the +x side of the mesh points to the right in the picture, so that the front of the card shows, and the card lies parallel to the picture plane. So all cards of an object turn alike, and they do not turn towards the place of the camera. The middle of the clump is a second texture coordinate. The model file stores it in the first two bone weights of each corner; at the load the original copies them, for every effect that asks for the grass kind of vertex, whatever kind the file names. It does not check them: with zeros a card turns about the origin of its mesh. In all 14 stock grass models the point is the middle of the card. |
| G-04 | Wave a = 0.5 + 0.5 × sin(6.28 × frac(ts × TIME + (x + y) / 20)) over the pre-billboard mesh-space position; w = BendScale × wind speed / 10, ts = 0.125 + 0.875 × w. |
| G-05 | The world position moves by (1 − V) × (10w + (10 + 10.5w) × a) along the unit wind direction (V is the first UV's v), after the clump billboard. |
| G-06 | Normal = object +z through the world matrix. Colour = saturate(irradiance × lerp(Diffuse.rgb, Diffuse1.rgb, a) × LIGHT_SCALE.rgb + Emissive); alpha = Diffuse.a × LIGHT_SCALE.a × distance fade. |
| G-07 | Pixel RGB = 2 × texel.rgb × fog-of-war.rgb × colour; alpha = texel.a × colour alpha. |
| G-08 | Alpha test GREATER, reference 8; SRCALPHA/INVSRCALPHA blending without Z write, LESSEQUAL; point min/mag, linear mip. Only the unused `max_viewport` technique writes Z. The order against water and tracks is FOW-04 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md). |
| G-09 | Project policy: live land scenery receives the [LC-87 surface multiplier](walks/land-combat.md) on stored RGB. Cards draw with culling off and without distance fade. They turn as in G-03, in the shader. TIME and the wind follow W-09. |
| G-10 | Project policy: what asks whether a grass object is in the picture (the land map's bounds, the engine's box and margin, the view check, the texture stream) uses one rule. The box holds the circle of each corner about the point it turns about (G-03), through the bone and the placement. The wind (G-05) comes after that, in the world, by the largest push of the BendScale the material draws with and the scene's wind, without a limit. Such a part never joins a draw group, and an object without thickness is always drawn while the wind blows. |
| G-11 | Some mods ship a `Grass.fx` whose programs do the same, but whose settings are others: the pass writes depth, and the word for its phase is one the original does not know, so the grass is drawn with the solid objects (S-42 in [shader-translation.md](shader-translation.md)). Every texel above the alpha limit then hides the cards that are drawn after it, also a nearly transparent one: along the edges of some cards the ground shows as thin straight lines. The ground with its tracks is drawn before the grass, the water after it. It takes the shadows of the units, which stock grass does not (FOW-04). Our own shader is not used for these files (CEV-12 in [checked-effects.md](checked-effects.md)); the translation draws them from the file. With the translation off, our stock grass stands in for them. Read from the compiled files of installed mods and from the original's frame (S-42). Pictures of the original with such a file were compared: the shadow lies on the tufts, and the thin lines are there. They show another plant than the stock game's, so they say nothing about the fullness of the grass. |

<a id="engine-wind-feed-147"></a>

## Engine wind feed

| Rule | Behaviour |
|---|---|
| W-01 | Scene clock: 0 s when the scene is created. Every render think advances it by 0.03 s for each logical frame the game admitted since the last one (A-12 in [meshadditive-sun-billboard.md](meshadditive-sun-billboard.md), FD-74 in [frame-service-schedule.md](frame-service-schedule.md)), capped at 1 s, and subtracts 28800 s once it exceeds 28800 s. At 30 logical frames a second it runs at 0.9 of real time, and it stands still in pause. The effect `TIME` parameter is a scene time the scene hands the graphics driver before it renders; it is taken to be this clock. |
| W-02 | WIND_BEND_VECTOR.xyz = wind × 0.5 × (1 + sin(2π t / P + 2π sin(2π x / D) sin(2π y / D))), with the scene wind (W-05), the scene clock t, the period P = 3 s and the phase dimension D = 1000 (both fixed at scene creation; no writer changes them). (x, y) is the centre of the placed model's world box (W-04). WIND_BEND_VECTOR.w = 1 / H², H being that box's height. 2π is 6.2831855. |
| W-03 | The bend inputs are taken once per placed top-level model and shared by every mesh of it: each render task copies the model's (centre x, centre y, box bottom z, box height). A model attached to another model (not to the scene) sets none of its own. |
| W-04 | The model's object box is the union of every sub-object's own box moved by its bone's reference pose; every mesh counts, hidden, shadow-volume and collision meshes included, and an optional user box is added. One sub-object type is left out (not identified; meshes are not it). A box moves by transforming its centre and summing its half extents through the absolute rotation-scale matrix; the world box is the object box moved so by the placement. |
| W-05 | Land mode sets the scene wind to speed × (cos h, sin h, 0) with the current environment's speed (`0x2c`) and heading (`0x2b`, degrees) whenever it updates its render settings (R-WX-01); nothing else writes it. A scene starts with no wind, so space scenes have none. The same heading turns the cloud-shadow velocity. |
| W-06 | WIND_GRASS_PARAMS = (wind / \|wind\|, \|wind\|) of the scene wind, the direction being 0 when the length is 0. So G-04's w uses \|wind\|, and G-05 moves along the unit direction. |
| W-07 | Consequences. With no wind neither effect moves geometry (the bend vector is 0; the grass direction is 0), but the grass colour lerp still follows the clock at ts = 0.125. A tree's top moves by at most BendScale × \|wind\| × (z_max / H)², back and forth along the wind every 3 s, the phase set per model by where it stands. A grass tip moves between 10w and 20.5w + 10 (w as in G-04) along the wind with period 1 / ts, the phase set per vertex. |
| W-08 | Consequence for Naboo (FoC `_mp_land_naboo.ted`): environment 0 (`Sunrise_Clear`) blows at 5.06 and environment 1 (`Noon_Clear`) at 2.0, both along +X. Its ground cover has BendScale 0.07 (0.25 on one model) and its trees 0.5 to 0.68. At 2.0 the ground cover waves with a 7.3 s period and moves its tips about 10 units; the tree tops swing by up to about 1 unit every 3 s. At 5.06 the ground cover period is 6.4 s. None of these models has an idle clip. |
| W-09 | Project policy: the wind is the one of the environment record the viewer's lighting uses (`--eawr-environment map`: record 0); without a map environment there is no wind. The scene clock is the one all other moving surfaces read, 0.03 s per frame: the admitted frames of a live battle, so grass and trees stop in pause and follow the game speed; in a capture the held sample; in a map view 30 samples a second; each plus `--eawr-map-idle-offset`. So a fixed-offset capture repeats, and our own shader and a translated one read the same time. Both effects use it for TIME and for W-02's t. |

## Cases

| Case | Input | Expected |
|---|---|---|
| C-W1 | Wind (2, −1, 0), model box centre (0, 0), t = 0.75 s | Bend (2, −1, 0): a quarter period puts the sine at 1. At t = 0 it is (1, −0.5, 0). |
| C-W2 | Centre (125, 250), t = 0 | Phase 2π sin(π/4) × 1; bend = wind × 0.01805. |
| C-W3 | Tree vertex at mesh z 24, box height 48, BendScale 0.6, bend (1, 2, 0) | World offset (0.15, 0.3, 0). At z −24 the same; with box height 0 none. |
| C-W4 | Grass tip (v = 0) at mesh (0, 0), BendScale 1, wind (0, 4, 0), t = 0 | w = 0.4, ts = 0.475, a = 0.5; offset (0, 11.1, 0). At v = 1 no offset; with no wind no offset. |
| C-W5 | Two meshes: box (−1, −1, 0)–(1, 1, 10) on an identity bone, a hidden box (0, 0, 0)–(2, 2, 4) on a bone raised by 8 | Object box (−1, −1, 0)–(2, 2, 12). |
| C-W6 | Clock at 28799.5 s, frame of 1 s; clock at 2 s, frame of 3 s | 0.5 s; 3 s. |

## Seen in films and pictures

- The speed of W-01's clock: in a film of the original on Naboo two wave patterns of the water, which read the same clock
  (LWD-08 in [land-water-draw.md](land-water-draw.md)), both ran 11 % slower than their rule in real time. 0.03 s per frame
  at 30 frames a second gives 10 %.
- Our own grass against the translated `Grass.fx`, Naboo, six patches: with the same time in both the pictures agree
  (correlation 0.998 to 1.000). With 3.47 s against 3.12 s, the clocks of before (legacy EAWR-12955), it was 0.86 to 0.98.

## Unknowns

- The sub-object type W-04 leaves out of the model box, and the user box (not modelled).
- That the effect `TIME` is exactly W-01's clock (the scene hands over one of its fields; the
  field was matched by position, not by name).
- Unit wind disturbances: the scene keeps a list of wind disturbances that units with a wind
  disturbance behaviour add. In the debug build only particle systems read that list; the tree and
  grass shaders do not, so a passing unit does not bend vegetation. The land particle feed is
  WLEN-44 (walks/land-environment.md).
- The distance-fade constants (G-09).
