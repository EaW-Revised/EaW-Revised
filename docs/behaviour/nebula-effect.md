# Nebula effect: Nebula.fx on the sky and on ordinary objects

## Applicability

A stock effect for glowing, slowly waving shells. The space maps use it for their nebulae and the galaxy map for its clouds.
Ordinary land objects use it too: the water shell of the Gungan house and the dust devil in the stock game, and city props in
several mods. Read from the compiled effect of the installed game (stages, constants, defaults and pass states) and described
in our own words. The engine-free references are `reference_tint` and `reference_wave` in
`src/presentation/godot/legacy/nebula.hpp`.

## Rules

| Rule | Behaviour |
|---|---|
| NBE-01 | Highest technique t0, one pass (vs_1_1, ps_1_1), vertex type `alD3dVertNU2C`. States: added to the picture (ONE/ONE), both sides drawn, no depth write, depth test LESSEQUAL, no alpha test. The effect names the see-through phase. Its sort flag is set, but the original does not read that flag and sorts everything in this phase (BML-06 in [batch-mesh-light.md](batch-mesh-light.md)). |
| NBE-02 | Parameters and defaults: BaseTexture, UVScrollRate (0, 0), DistortionScale 25, SFreq 0.002, TFreq 0.05. |
| NBE-03 | Wave: each vertex moves along each axis by DistortionScale x sin(6.28 x fraction(SFreq x place + TFreq x time)). The place is the vertex on the map along that axis, before it moves; the offset is added in the mesh's own space, so the object's scale and heading apply to it. |
| NBE-04 | Tint per vertex: vertex colour x light scale colour x light scale alpha x (2 n^8 + 0.1), held to 0..1, where n is the third component of the unit normal seen from the camera. A shell is brightest where it faces the viewer or faces straight away, and faint at its rim. |
| NBE-05 | The texture moves by 3 x time x UVScrollRate. |
| NBE-06 | Pixel: texture colour x tint, on stored values. Texture alpha and vertex alpha have no effect on the picture. |
| NBE-07 | It reads no sun, no ambient or fill light, no shadow, no cloud layer and no fog of war, and it writes a constant "no fog" factor. So on a land map it looks the same by day and by night, in the fog and out of sight. Of what a land map has, only the time and the object's own light scale reach it. |

The rules do not depend on the kind of map: the effect takes no input that says where it is drawn.

What the stock objects make of it:

- **Gungan house**: the round shell of the house in its first three damage states. The wave is small (0.25 units, 1.72 in the
  third state) and the scroll gets faster with the damage. The fourth state has no shell.
- **Dust devil**: the funnel around its particles. SFreq and TFreq are 0, so it does not wave. The texture runs around it three
  times per unit of effect time.

Placed on stock maps of the expansion: two Gungan houses on one Naboo map, one dust devil each on a Ryloth and a Tatooine map.
The base game has the same two houses, and four dust devils on three maps.

## Project policy

- A record of a space map whose model has such a surface belongs to the environment view, as before. The galaxy map keeps its
  own route too. Everything else (land objects, units, hardpoint attachments, objects that arrive in a battle) uses the
  `Nebula.fx` family of the placed-surface route, on the scene's effect clock.
- It is drawn with the other see-through surfaces, sorted by distance, after everything opaque.
- The sky route refuses a surface that leaves out a parameter. The object route takes the default of NBE-02.
- Objects that hide under fog of war follow the project's rule for all objects, whatever their effect reads.

## Limits

- The wave of NBE-03 is added along the model's axes. For a mesh on a turned or scaled bone the original uses that bone's
  axes. The two stock models have no such bone.
- Not compared with a picture of the original.
