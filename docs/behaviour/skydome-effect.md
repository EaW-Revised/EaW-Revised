# Sky dome effect: Skydome.fx

## Applicability

The stock effect of a sky that surrounds the scene: most land skies, the Bespin sky of space maps, and sky spheres in mods.
Read from the compiled effect of the installed game (stages, constants, defaults and pass states) and described in our own
words. Consumers: `apps/viewer/src/sky_dome_shader.hpp` for the space sky;
`space::skydome_irradiance`, `space::skydome_vertex` and `space::skydome_fragment` are the engine-free reference.

## Rules

| Rule | Behaviour |
|---|---|
| SKD-01 | Highest technique sph_t2 (vs_1_1, ps_1_1), vertex type `alD3dVertNU2C`. Parameters and defaults: Emissive (0,0,0), CloudScrollRate 0.0025, CloudScale 0.0025, BaseTexture, CloudTexture. |
| SKD-02 | Light per vertex on the negated normal: tint = clamp(irradiance(-world normal) x vertex colour + Emissive). The irradiance of a space sky holds the sun (light 0) and the ambient colour; fill lights 1 and 2 do not reach it (measured on two maps, see below). The domes that were read (Bespin, and the star sphere of one mod) have normals that point to the inside, so the light is taken for the outward direction and the sky is brightest around the sun. The object's light scale is not read. |
| SKD-03 | The base layer uses the authored coordinates. The cloud layer uses ((u + time x CloudScrollRate) x CloudScale, v x CloudScale): the scroll moves only the first coordinate and is scaled too. A CloudScale of 0 reads one fixed texel for the whole dome. |
| SKD-04 | Cloud weight a = cloud texel alpha x vertex alpha. Layers = base x (1 - a) + cloud x a. The vertex alpha lets a model fade the clouds in and out over the dome, for example toward the horizon or at the poles. |
| SKD-05 | RGB = clamp(2 x layers x tint). |
| SKD-06 | States: opaque, blending off, depth write off, depth test LESSEQUAL. The fog output is constant, so there is no distance fog. |
| SKD-07 | A material that sets no CloudTexture samples an unbound texture, which a ps_1_1 stage reads as (1, 1, 1, 1) (UMT-03): the cloud layer would be plain white where the vertex alpha is 1. |

Stock Bespin space sky (`w_sky_bespin.alo`): base and cloud name the same file, CloudScale is 0 and Emissive is 0.42. The vertex
alpha is 0 on the visible band and 0.8 to 1 at both ends of the dome. So the "clouds" are one flat colour that closes the ends,
and the light of SKD-02 and SKD-05 changes the look more than the cloud layer does. The vertex colour is white on the band, falls
to about 0.2 to 0.5 at 40 to 50 degrees below the dome's horizon and is black further down, so a view from high above shows Emissive
almost alone.

**Evidence for the lights of SKD-02 (measured).** The effect file gives the arithmetic, not the lights the game puts into the
irradiance. Original captures of Bespin in the stock game and in Alliance at War (same model and texture, different map lights and sky
rotation) were compared with a calculation of these rules. Pitch and field of view were fitted separately for each variant. Median
error in colour levels (0 to 255):

| Original capture | Sun and ambient | Sun, ambient and both fill lights |
|---|---|---|
| Stock, start view | 2.6 | 12.4 |
| Alliance at War, start view | 6.9 | 13.4 |
| Alliance at War, zoomed out | 3.8 | 6.8 |
| Stock, tactical overview | 6.1 | 4.8 |

In the first three captures sun and ambient also fits better than fill lights from other directions, one fill light alone, or no light. The
overview lies under the fog of war and looks at the dark lower part of the dome, so it does not separate the variants. The reason for
the missing fill lights is not known. A guess: the original draws the background as a scene of its own
([BP-75](battle-presentation.md)), and that scene may get no fill lights, as the galaxy view gives lights 1 and 2 the intensity 0
([WGP-01](walks/gc-presentation.md)).

The nine copies of the effect in the stock game and the installed mods hold two compiled programs. They differ only in where time x
CloudScrollRate is multiplied; the arithmetic, the defaults and the pass states are the same.

Skies this rule changes (every one names a CloudTexture): the two stock space maps with the Bespin sky, 8 maps of Republic at War,
4 of Thrawn's Revenge, 12 of Alliance at War and 8 of Battlefront Commander. Awakening of the Rebellion and the Remake chain have
no such space sky.

Galaxy map, not changed yet: only the Halo mod's galaxy model has such a star sphere. Its vertex colour and alpha are 1, Emissive is 0.6 and its cloud
file is fully transparent, so by these rules it would show no clouds and only gain brightness. Under the galaxy light (WGP-01) the factor 2 x tint is
about 1.25 on the side turned away from the light and 2 around the light. The part at the full factor grows from about 14% of
the sphere in the overview to about 25% at that mod's zoomed-in light level of 0.75.

## Project policy

- The space sky draws SKD-02 to SKD-06 for a surface that names a CloudTexture, under the sun and
  the ambient colour of the scene. Other background surfaces keep their light rules. An unlit preview has no such light and draws both layers as stored.
- A surface that names no CloudTexture keeps the older unlit base program. By SKD-07 the original would differ. No capture shows
  such a sky.
- A CloudTexture whose file is missing leaves the base layer, lit as above, and is noted in the report. What the original draws
  for the missing file is not established.
- The scroll uses the clock of the other sky effects, which stands still in fixed captures.
- The star sphere of the galaxy map keeps the plain unlit base program, also when it names a CloudTexture. Its present look was
  approved by the owner, so the change waits for a before and after picture.
- The land view has its own dome program with the same layers and scroll, but all three lights: its rules and the measurement are in
  [land-sky-dome.md](land-sky-dome.md).
