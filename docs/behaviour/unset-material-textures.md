# Texture parameters a material leaves unset

A model material names an effect and sets some of that effect's parameters. This note records what the original draws
for a texture parameter the effect declares and the material does not set, for example an alpha-gloss material
(`MeshAlphaGloss.fx`) with a base texture and no gloss texture (the death-clone models of a large total-conversion mod
author exactly that) (legacy EAWR-9684).

| Rule | Behaviour | Inputs | Evidence |
| --- | --- | --- | --- |
| UMT-01 | Every effect parameter the material does not set still gets an entry on the material instance, built from the effect's own declaration. A texture parameter's entry starts with no texture: a texture parameter carries no default image. A material that names the texture, even by a file that is missing, takes the separate texture-acquisition path (ML-40) instead. | The effect's parameter list; the parameters the material authors. | Debug build: the material-instance constructor, its parameter-creation step and the parameter-default query. |
| UMT-02 | At every draw the instance sets each of its parameters on the effect, in order. An entry without a texture sets a null texture on the effect, so the sampler's stage is unbound. An unset texture is never replaced by the base texture, a placeholder image, or the built-in missing-texture image. | The instance's parameter list, each draw. | Debug build: the texture-parameter apply step. |
| UMT-03 | A stage that samples an unbound texture reads a fixed texel that depends on the pixel-shader model: (1, 1, 1, 1) in a ps_1_x stage (measured for 1_1 and 1_4), (0, 0, 0, 1) in a ps_2_0 stage. The result is the same whether the texture parameter was never set or was set to null, and a black or white texture bound on purpose reads as itself. | The sampling stage's shader model. | Rig: the system effect runtime on two hardware adapters (an older and a newer NVIDIA GPU, different drivers) with an invented effect (`tests/presentation/renderer/unbound_texture_oracle.py`). Both gave identical results on every row. An AMD adapter was not available: unverified there. |
| UMT-04 | The gloss term of an alpha-gloss stage (RGB = 2 D x base + S x gloss.r) therefore adds the whole specular term when the gloss texture is unset, the same colour the gloss-free alpha stage writes. | Diffuse, specular, base texture, the unset gloss parameter. | Rig result of UMT-03 with the invented gloss-shaped stage: grey base 128, 2 D x base = 128, S = (64, 96, 128) over a black gloss texture gave (128, 128, 128) and over an unset one (192, 224, 255). |

## What the project does

A family of the legacy material adapters declares, for each texture parameter besides the base texture, the unset rule of
its pixel stage (`legacy::UnboundSampler`: `white` for ps_1_x, `black_opaque` for ps_2_0). A material that leaves the
parameter unset is admitted and the renderer binds a one-texel texture of the rule's texel to the sampler. A parameter that
is authored twice or as a value that is not a texture is still refused.

| Family (technique) | Parameter | Stage | Unset reads |
| --- | --- | --- | --- |
| MeshAlphaGloss, RSkinAlphaGloss (sph_t0) | GlossTexture | ps_1_1 | (1, 1, 1, 1) |
| MeshGlossColorize (sph_t0) | GlossTexture | ps_1_1 | (1, 1, 1, 1) |
| MeshBumpLight, MeshBumpReflectColorize, MeshBumpReflectColorize1, RSkinBumpReflectColorize (sph_t2) | NormalTexture | ps_1_1 | (1, 1, 1, 1) |
| MeshHeat (t0) | DistortionTexture | ps_1_1 | (1, 1, 1, 1) |
| MeshBumpColorize, RSkinBumpColorize (sph_t2) | NormalTexture | ps_2_0 | (0, 0, 0, 1) |
| MeshBumpSpecGlowColorize (sph_t2) | NormalTexture, SpecularTexture | ps_2_0 | (0, 0, 0, 1) |
| MeshShield (t0) | WaveTexture, DistortionTexture | ps_2_0 | (0, 0, 0, 1) |

The stage model of a stock effect was read from its compiled form; MeshBumpLight's stage is described in its adapter header.
MeshBumpSpecGlowColorize is not in the stock data; its stage model was read from the compiled effect a total-conversion mod
ships (four pixel shaders, all ps_2_0, no ps_1_x) (legacy EAWR-10242).
Families not listed keep refusing an unset texture (EAWR-RENDER-0001): the planet and close-up families, which refuse a missing texture by
design, and every family for the base texture, which the renderer binds itself.

Not verified, on the fidelity list: the draw of an AotCW death-clone hull in the original itself (the rule above is the
engine's binding plus the runtime's unbound-stage result, not a retail picture of that hull), and the unbound-stage result
on an AMD adapter.
