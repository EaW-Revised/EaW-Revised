# FoC mode-6 sunlight glow

The FoC billboard path places a mode-6 bone at its **parent's** origin, turns
its quad toward the pass camera, and shifts it toward directional light 0 in
the quad's plane. The shift is the light vector with its facing-axis component
removed, multiplied by the length of the bone's authored relative translation
and the quad's retained facing-axis scale. The projected vector is not
normalised again. Mode 7 follows a different rule: it places the sun relative
to the camera along light 0. The common reference implementation that groups
modes 6 and 7 does not describe the FoC behaviour.

For `w_planet_urban00.alo`, the Glow bone's authored offset has length
0.656168. The Glow mesh is a square with half-width 6.367527; the opaque
planet's radius is 4.921260. Its material is `MeshAdditive.fx`, with
`BaseTexture=w_glow01`, `UVScrollRate=(0,0,0,0)`, and authored
`Color=(0.623529,0.494118,0.705882,1)`. The texture's alpha is fully opaque,
while its RGB is white in the centre and fades to black at the edge.

The FoC `MeshAdditive.fx` preferred pass uses ONE/ONE additive blending. Its
source RGB is texture RGB multiplied by `Color.rgb` and light-scale RGB and
alpha; texture alpha and authored Color alpha do not attenuate source RGB.
The existing viewer's additive route already follows this product and blend
rule. A prior 1.18 scale multiplier exposed too much of the square's radial
falloff beyond every limb. The viewer now retains the authored mesh dimensions
and uses the environment's light-0 direction for the mode-6 shift.

Evidence: the FoC debug executable's billboard dispatch and light-vector
path, the shipped FoC effect source, and the installed model and texture. The
mode-7 retail distinction is also recorded in
[meshadditive-sun-mode7-retail.md](meshadditive-sun-mode7-retail.md). The debug
path names its input a view-space light vector; the viewer applies the
environment's toward-light direction in object space. An exact match across
all camera orientations remains unverified without a retail frame trace.

## Galactic map and planet view (legacy EAWR-10032)

Planet models carry one: a stock model's `Glow` quad (`MeshAdditive.fx`, `w_glow01`, a per-planet `Color`, bone offset
0.656) and a Remake 4.0 model's `Planet_Atmosphere_Ring` (`MeshAdditive.fxo`, `W_Planet_Atmosphere_<colour>`, `Color` (1,1,1),
bone offset 0.304) hang on a mode-6 bone. The Remake ring is a flat annulus: its inner vertices (v = 1, the white end of the
texture) lie at radius 4.62 to 4.94, inside the planet's silhouette (radius 4.93), its outer vertices (v = 0.53, black) at 5.36
(alternate 1) or about 5.5 (alternate 0). Unshifted, the white band is hidden by the disc; shifted 0.30 toward light 0, it clears
the limb on the lit side: the bright white horizon of the retail galaxy map and planet view, brightest toward the light and a
faint thin ring on the far side. Everything (texture, colour, size, shift length) is the model's.

The galaxy gives light 0 (the same direction the planet is lit by, from the galactic zoom light angles) to every drawn surface
on a mode-6 bone, so the shift is the rule above. Evidence: retail Remake 4.0 debug-build captures of the Imperial Web Way map
and of Thyferra's planet view (1280x720). Luminance (0 to 255) at +4, +8, +14, +20 px past the lit limb in the planet view:
retail 169, 143, 120, 99; ours with the light 169, 145, 122, 101; ours without it 73, 61, 43, 29. The lit-side ring at the map
scale peaks 111 to 125 at 1 px past the limb in retail (Bestine, Thyferra).

At the map scale the ring is about 1.5 px wide and is read from the smallest mip levels of its texture, so those levels must
hold the file's light, and the mod's effect samples them anisotropically: [texture-mip-upload.md](texture-mip-upload.md),
MT-06 and MT-07. With both, the lit-side mean 14 to 15 px from the centre is 69 round Bestine and 105 round Thyferra (player
profile) against retail's 100 and 136 (without the ring: 44 and 63).

Unverified:

- Why our map ring stays at about three quarters of retail's brightness with both rules.
- The stock look: there is no stock retail capture, so the stock `Glow` quads rest on the same rule applied to stock data.
