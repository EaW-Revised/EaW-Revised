# Which compiled effect programs are translated

This page explains one log line. When a mod's compiled effect (`.fxo`) holds a vertex or pixel program with something that
Direct3D 9 does not allow for the program's version, no technique that uses this program is translated. The effect is then drawn
with its next usable technique. Only when none is left does it stay as our own shaders draw it, with this line:

```
EAWR shader gaps: data/art/shaders/<effect> is not translated: malformed_stage
```

With the translation of all effects the line begins with `EAWR shader translation:`. The game goes on; nothing else changes. The
reason `unsupported_profile` in the same place means a program version that is not in the first table.

The check is a list of what is allowed, `check_registers` in `src/presentation/shader_stage/registers.cpp`. Anything that is not
on it is refused before the [translation](shader-stage-translation.md) reads the program. The source is Microsoft's reference of
the Direct3D 9 shader assembler. Effects from Microsoft's effect compiler are expected to pass: all 3,647 compiled programs of
the game and of 17 mods do. A program written by hand, changed after it was compiled, or made with validation switched off can
fail.

## Versions

| Program | Versions |
|---|---|
| Vertex | `vs_1_1`, `vs_2_0`, `vs_3_0` |
| Pixel | `ps_1_1`, `ps_1_2`, `ps_1_3`, `ps_1_4`, `ps_2_0`, `ps_3_0` |

The versions in between (`vs_2_a`, `ps_2_a`, `ps_2_b`, `ps_2_x`) and the software versions are not translated. Compile for
`ps_2_0` or `ps_3_0` instead.

## Registers

A number must be below the count. An empty field means that the version has no such register.

| Register | `vs_1_1` | `vs_2_0` | `vs_3_0` | `ps_1_1` to `1_3` | `ps_1_4` | `ps_2_0` | `ps_3_0` |
|---|---|---|---|---|---|---|---|
| `r#` temporary | 12 | 12 | 32 | 2 | 6 | 32 | 32 |
| `v#` input | 16 | 16 | 16 | 2 | 2 | 2 | 10 |
| `c#` constant | 256 | 256 | 256 | 8 | 8 | 32 | 224 |
| `t#` texture | | | | 4 | 6 | 8 | |
| `a0` address | 1 | 1 | 1 | | | | |
| `i#`, `b#` | | 16 | 16 | | | | 16 |
| `aL` loop counter | | 1 | 1 | | | | 1 |
| `p0` predicate | | | 1 | | | | 1 |
| `s#` sampler | | | 4 | | | 16 | 16 |
| `oPos`, `oFog`, `oPts` | yes | yes | | | | | |
| `oD#` / `oT#` | 2 / 8 | 2 / 8 | | | | | |
| `o#` output | | | 12 | | | | |
| `oC#`, `oDepth` | | | | | | 4, 1 | 4, 1 |
| `vPos`, `vFace` | | | | | | | yes |

- **Declared first:** the inputs of vertex programs and of `ps_3_0`, `v#` and `t#` of `ps_2_0`, `o#` of `vs_3_0`, all samplers
  (2D, cube or volume), `vPos` and `vFace`. Declarations and constants stand before the first instruction. The same part of a
  register, or the same meaning, is declared once only.
- **Relative addressing:** `c#` in vertex programs, `v#` in version 3, and `o#` in `vs_3_0`. The index is `a0` (vertex programs,
  after something wrote it, not for `o#`) or `aL` inside its loop.

## Instructions

| Instructions | Versions |
|---|---|
| `nop`, `mov`, `add`, `sub`, `mad`, `mul`, `dp3`, `def` | all |
| `dp4` | all but `ps_1_1` |
| `rcp`, `rsq`, `min`, `max`, `exp`, `log`, `frc`, `m4x4`, `m4x3`, `m3x4`, `m3x3`, `m3x2`, `dcl` | vertex, `ps_2_0`, `ps_3_0` |
| `slt`, `sge`, `lit`, `dst`, `expp`, `logp` | vertex |
| `lrp` | all but `vs_1_1` |
| `abs`, `pow`, `crs`, `nrm`, `sincos` | versions 2 and 3 |
| `mova`, `sgn`, `ret` as the last instruction | `vs_2_0`, `vs_3_0` |
| `cmp` | pixel, not `ps_1_1` |
| `cnd` | `ps_1_1` to `ps_1_4` |
| `dp2add` | `ps_2_0`, `ps_3_0` |
| `dsx`, `dsy`, `texldd` | `ps_3_0` |
| `bem`, `phase`, `texcrd`, `texdepth` | `ps_1_4` |
| `if b#`, `else`, `endif`, `loop`, `endloop`, `rep`, `endrep`, `defi`, `defb` | `vs_2_0`, version 3 |
| `if` with a comparison, `break`, `break` with a comparison, `breakp`, `setp`, `texldl`, a predicate in front | version 3 |
| `texkill`, `tex` / `texld` | pixel |
| `texldp`, `texldb` | `ps_2_0`, `ps_3_0` |
| `texcoord`, `texbem`, `texbeml`, `texreg2ar`, `texreg2gb`, `texm3x2pad`, `texm3x2tex`, `texm3x3pad`, `texm3x3tex`, `texm3x3spec`, `texm3x3vspec` | `ps_1_1` to `ps_1_3` |
| `texreg2rgb`, `texdp3`, `texdp3tex`, `texm3x3` | `ps_1_2`, `ps_1_3` |
| `texm3x2depth` | `ps_1_3` |

Subroutines (`call`, `callnz`, `label`) are not on the list, because the library cannot translate them. The rows of a matrix in
version 1 (`texm...`, `texdp3...`) pass this check, but the library refuses them later with a reason of its own.

A program may hold 128 instructions in `vs_1_1`, 256 in version 2, 32,768 in version 3 and 64 in `ps_1_x`. The count of words an
instruction names from version 2 on must match its operands.

## What an operand may carry

- **Result scale:** `_x2`, `_x4` and `_d2` on arithmetic in `ps_1_1` to `ps_1_3`; also `_x8`, `_d4` and `_d8` in `ps_1_4`. Never on
  a texture instruction, on `bem`, or in another version.
- **Saturate:** arithmetic in pixel programs and in `vs_3_0`, not on `frc`, `sincos`, `bem`, `mova` and `setp`, and in `ps_2_0`
  only on a temporary.
- **Partial precision:** `ps_2_0` and `ps_3_0`. **Centroid:** on their declarations.
- **Source modifiers:** negate in vertex programs and in `ps_2_0`; negate and absolute value in version 3; negate, bias, `_bx2` and
  `1 -` in `ps_1_x`; also `_x2` in `ps_1_4`, where a constant carries none. Divided coordinates (`_dz`, `_dw`) belong to `texld` and
  `texcrd` of `ps_1_4`. A sampler carries none.
- **Write masks:** any part, except `.rgb`, `.a` or all in `ps_1_1` to `ps_1_3`; one part for each row of a matrix; `.x`, `.y` or
  `.xy` for `sincos`; no `w` for `crs`; `.xyz` or all for `nrm`; `.y` or `.xy` for `frc` in `vs_1_1`; everything for a texture read
  before version 3, for `oC#` in `ps_2_0`, and for `oFog`, `oPts` and `oDepth`.
- **Swizzles:** one part repeated for `rcp`, `rsq`, `exp`, `log`, `expp`, `logp`, `pow`, `sincos` and comparisons of a branch, from
  version 2 on; none on the matrix, on `crs`, and on coordinates in `ps_2_0`. Other sources in `ps_2_0` take one repeated part,
  `.yzxw`, `.zxyw` or `.wzyx`.
- **Results and sources:** `crs`, `nrm` and the matrix instructions do not write a register they read, for a matrix none of its
  rows. The registers of a matrix are one for each row, and all of them must exist.
- **Extra operands in version 2:** `sincos` takes two different constants, `sgn` in `vs_2_0` two different temporaries.
- **Not** (`!`) may stand in front of a predicate and of a `b#`.
- **Narrower than the reference:** `bem` may carry a result scale and saturate in `ps_1_4`, and is refused with them here. None of the
  3,647 programs uses that.

## Order and blocks

- `if`, `loop` and `rep` end with their own end, `else` once, at most 24 deep; loops one deep in `vs_2_0` and four in version 3.
- A `break` stands inside a loop. A predicate is used only after `setp` wrote it.
- In `ps_1_x` the texture instructions come before the arithmetic ones, in `ps_1_4` in each phase. Each stage is read once, and an
  instruction that uses another stage's result uses a lower one. Matrix rows stand directly behind each other.
- A pair of instructions in `ps_1_x` is one of colour and one of alpha.
- With two phases in `ps_1_4`, `v#`, `texkill` and `texdepth` belong to the last one, and `texld` reads `r#` only there. `texdepth`
  takes `r5` only.
- Two odd comments cost a valid program its translation; compilers are not known to write them. In `ps_1_4` the word `0x0000fffd` in a
  comment or a number counts as a `phase`. An empty comment directly in front of another one is refused by the library.

## Where compilers go further than the reference

Two forms are allowed because Microsoft's compiler writes them: single parts of `oPos`, and in `ps_3_0` a texture read straight into
`oC#`. When a file from that compiler is refused, the list is wrong, not the file: add the form with a test in
`tests/presentation/shader_runtime/stage_tests.cpp`.