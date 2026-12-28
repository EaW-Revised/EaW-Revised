# Land sky dome

## Applicability

The primary sky of a land map: the `Skydome.fx` surface of the model its environment names. Consumers: `compose_sky` in
`apps/viewer/src/land_look.cpp` and the dome program in `apps/viewer/src/land_look_shaders.hpp`. LSD-01 to LSD-04 come from the
compiled effect of the installed game, described in our own words. LSD-05 and LSD-06 are project policy. The dome counts come
from the stock sky models.

## Rules

| Rule | Behaviour |
|---|---|
| LSD-01 | Defaults of an unauthored value: Emissive (0, 0, 0), CloudScale 0.0025, CloudScrollRate 0.0025. |
| LSD-02 | Cloud weight = cloud texel alpha x vertex alpha. Layers = base x (1 - weight) + cloud x weight. The vertex alpha fades the clouds out toward the horizon. |
| LSD-03 | Light per vertex: tint = clamp(full irradiance on the reversed vertex normal x vertex colour + Emissive). Colour = clamp(2 x layers x tint). There is no distance fog. |
| LSD-04 | The base layer uses the authored coordinates. The cloud layer reads ((u + seconds x CloudScrollRate) x CloudScale, v x CloudScale). |
| LSD-05 | The dome is open below, so the viewer fills the rest with a mirrored copy. The authored surface is drawn over that copy wherever it exists. The copy's vertex alpha is multiplied by the alpha of the dome's lowest vertex, so clouds that have faded out do not come back below it. |
| LSD-06 | An unlit preview has no scene light and draws both layers as stored. A surface that names no CloudTexture keeps its base texture as stored. A CloudTexture whose file is missing leaves the base layer, lit as in LSD-03, and is named in the report. |
| LSD-07 | The sky is an ordinary map object, so its model gets the fixed quarter turn of R-ROT-01 in [TED environments](p1-effective-environment.md). It applies to every dome surface, whatever its effect. The copy of the dome in the scene's sky cube has no turn (LWD-25 in [land-water-draw.md](land-water-draw.md)); its light is read on the unturned normals. |
| LSD-08 | The eye stands at the model's origin, and the dome keeps the position of its bone. This placement at the eye is project policy (R-SKY-05). |
| LSD-09 | `Skydome.fx` and the star tiles name the phase of the solid objects, `MeshAdditive.fx` the see-through phase (FOW-04 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md)). That phase is drawn later and sorts by the distance to the eye, farthest first. So the dome never covers the sun or moon, and smoke or a faded unit in front of them is drawn over them. We blend the sky before everything else that is blended, a hull that is fading included: the domes, then what is added onto them. An additive dome layer stays behind all see-through objects too; where the original's sort puts it is not known. |

The seconds are those of the other surface effects on the map. In a battle they count its admitted frames (FD-74 in
[frame-service-schedule.md](frame-service-schedule.md)), so the clouds stop in pause and follow the game speed. The menu battle and a
map without a battle use real time. A fixed capture holds them at its last sample.

Most stock land domes share one shape: a shallow cap with a skirt, on a bone that is raised by 360 units (525 on Utapau). Seen from
the model's origin, the vertex alpha is 1 from about 9 degrees above the horizon, one half at about 4 degrees and 0 from about 2 degrees
below it. The skirt ends about 21 degrees below the horizon. Without the bone's height the fade would lie below the horizon, where
the terrain hides it. The original's battle camera on Naboo and Utapau shows the clouds dissolve above the horizon, as these numbers say.

The vertex colour of these domes is black, so the tint is Emissive alone (0.506 or 0.51) and the scene light changes nothing. The
Bespin and interior domes have a bright vertex colour and do take the scene light.

LSD-03 and LSD-07 were compared with the original on Bespin, with the camera facing 0, 45, 90 and 135 degrees clockwise from north (read
from the minimap). Mean error of red, green and blue on a scale of 255, and the mean of their sum over the four views:

| Light | Error | Sum |
|---|---|---|
| Sun, both fill lights, ambient | 11, 21, 15 | 47.1 |
| Sun, second fill light, ambient | 15, 20, 15 | 49.4 |
| Sun, first fill light, ambient | 30, 28, 18 | 76.8 |
| Sun, ambient | 40, 32, 21 | 93.4 |
| Emissive alone | 91, 75, 43 | 209.9 |

The measurement rules out a sky without the second fill light. It does not tell the first two rows apart, so the choice between them
follows the effect, which reads the scene's full irradiance. Without the quarter turn no light choice fits.

## Cases

| Case | Expected |
|---|---|
| LSD-C1 | Vertex alpha 1 above the horizon and 0 below it, an opaque cloud: only cloud at 20 degrees, both layers at 0, only base from -10 to -90 degrees. |
| LSD-C2 | Black vertex colour, Emissive 0.25, lit: the base layer at half its stored value. |
| LSD-C3 | CloudScale 4 and CloudScrollRate 1/192: after 12 s the cloud layer has moved by a quarter of its texture. With a rate of 0 it stands still. |
| LSD-C4 | Clouds only around the model's +X axis: on the map they appear around +Y, in the sky cube around +X and nowhere else. |
| LSD-C5 | The dome of LSD-C1 with a radius of 1000 on a bone raised by 500: no clouds at 15 degrees, only cloud at 40 degrees. |
| LSD-C6 | The same lit dome stored as `Skydome.fx` and as `Skydome.fxo`: the same picture. |
| LSD-C7 | Kamino: the sky cube is nearly white where it looks toward light 0, because the moon stands there. |
| LSD-C8 | An additive dome with one wall on the model's +X side: in the sky cube it appears around +X and nowhere else. |

## Unknowns

- What the original draws below the skirt, where the terrain ends, is not established. One frame of the original on Utapau shows a
  flat grey there. LSD-05 is our choice.
