# Preshader research (legacy EAWR-3824)

Status: qualified. `shader_preshader` (parser and interpreter) and `shader_evaluation` run every preshader whose words are in
the table below; any other word refuses, so that effect stays on the hand adapter (`shader-evaluation.md`). The translated
route follows the translation policy (SAC-12).

A preshader is the part of a stage's arithmetic that depends only on effect parameters (not on vertices or pixels). The
effect compiler lifts it out of the stage and the effect runtime runs it on the CPU once per draw. Its results are written
into the stage's constant registers. A translated material must therefore run the same arithmetic itself before it uploads
the uniforms, or the stage reads constants that were never filled in.

Sources: the installed compiled effects only, plus the public format knowledge that the effect compiler's own output
documents (the section tags, the 4-byte comment framing, the register file layout). Retail code was not consulted for
this note. The numbers below were produced by a
throwaway script over the stock `.fxo` files (the script is not committed).

## SH-PRE-01 Where preshaders occur

Of the 43 stock compiled effects, three carry a nonempty preshader, in four programs in all: the grass effect (two
programs, 46 and 35 instructions), the shadow-volume effect (one program, 1 instruction) and the skinned heat effect (two
programs, 1 instruction each). All four have the same envelope version (`0x46580201`). Every other stock effect has none,
so stock Empire at War meshes are not blocked by preshaders; the grass and heat effects are.

The mods (Republic at War, Thrawn's Revenge, Remake and the others) compile their own effects with the same compiler and
carry many more. The shader probe (legacy EAWR-3824) records `preshader_programs` per effect (compiled effects only) so the real count per mod
comes from one probe run, not from this note. Until then, treat the stock numbers as the shape of the data, not its size.

## SH-PRE-02 Envelope (confirmed by the stock data)

A preshader is a comment token (low 16 bits `0xFFFE`, high 15 bits the length in dwords) whose first dword is the tag
`PRES`. A tag-only `PRES` comment (no body) is a marker, not an expression (already handled by the reader). A real body is:

1. one version dword (`0x46580201` in all four stock programs);
2. four length-delimited sections, always in this order: `CTAB`, `PRSI`, `CLIT`, `FXLC`;
3. an `END` token.

Section roles, as far as the data shows:

- `CTAB` is the constant table of the preshader's inputs (name, register set, register index, count, type, default), the
  same layout the reader already parses for stage programs. Inputs are effect parameters.
- `PRSI` is a table of the output-register runs the program writes (vec4 registers). Layout, after the tag, `9 + 2n` dwords:
  dword 0 = first register of the first run; dwords 1, 2, 4, 5 = 0; dword 3 = span from the first run's start to the end of the
  last run; dword 6 = n, the run count; then n (first register, register count) pairs in ascending order with at least one
  unwritten register between two runs; then two zero dwords. A program whose output writes are contiguous has one run (the
  11-dword block of every stock program); a program that leaves a gap has two (13 dwords). Measured on 213 preshaders in the
  stock-derived effect sets of five mods (202 with one run, 11 with two): every header relation above held, and the runs equal
  the set of output registers the instruction stream writes exactly. The evaluator sizes its files from `FXLC` and does not need
  the block; the parser checks the shape and that every written output register lies in a declared run.
- `CLIT` is one count dword followed by that many little-endian doubles. The grass programs carry 100 and 88 literals,
  nearly all `0.0` (they are slots the compiler reserved) with the real constants at the end (for example 0.0875, 0.125,
  1.05, 10.0, 1.0). The two small effects carry zero literals.
- `FXLC` is the instruction stream (next section).

All arithmetic is in doubles on the CPU side; the stage constants are narrowed to float only when the result is written.

## SH-PRE-03 Instruction framing (confirmed: 84 of 84 stock instructions decode with no remainder)

`FXLC` is: one instruction-count dword; then per instruction

- an opcode word;
- an argument-count dword N (the source count: 1, 2 or 3);
- N + 1 operand triples of three dwords each: sources first, the destination last.

After the last instruction come two terminator dwords, `0xF0F0F0F0` and `0x0F0F0F0F`, in every program. Anything else
after the last instruction refuses.

Opcode word (measured, SH-PRE-06):

| Bits | Meaning |
|---|---|
| 31 | scalar-first flag, only ever set on two-source arithmetic (see SH-PRE-05) |
| 30..28 | class: 1 one source, 2 two sources, 3 three sources (select), 5 two sources reduced to one value (dot) |
| 27..16 | operation number inside the class |
| 15..0 | component count of the operation (1..4) |

## SH-PRE-04 Operand triples (confirmed by measurement)

Each operand is `(a, bank, index)`. `a` is `0` everywhere (relative addressing; absent, so a nonzero value refuses). Banks:

| Bank | Role | Index unit |
|---|---|---|
| 1 | literals (`CLIT`) | doubles, from the start of the table |
| 2 | the preshader's inputs | floats of a flat float4 register file: `register * 4 + lane`, registers as in the preshader's own `CTAB` |
| 4 | outputs | the same unit, in the stage's constant register file: element `e` is register `e / 4`, lane `e % 4` |
| 7 | scratch | floats; read and written inside the preshader only, zero at the start of each run |

A scalar input occupies lane 0 of its register. An output register that no stage constant names is a real register the stage
reads (the shadow-volume stage reads c6, which its constant table does not list), so the evaluator exposes it as a hidden
uniform. All arithmetic is in doubles; the one rounding is the narrowing to float when a result is written to its register.

## SH-PRE-05 Scalar flag

With bit 31 set the first source is read at one element and replicated across the component count (`scalar * vector`, the
compiler emits the scalar as the first source whichever side it was written on). It is qualified only on two-source classes;
any other class with the flag refuses.

## SH-PRE-06 Measured opcode table

Method: a throwaway script compiled invented one-line HLSL (uniform arithmetic only, `return c * (<expression>)` in a pixel
shader) through the system effect compiler (`D3DXCreateEffectCompiler` and `CompileEffect`, the same compiler the stock
effects came from), then read the `PRES` body of the result. No retail code or binary was consulted. Each row is the word the
expression produced; the compiler lowers composite expressions to these, which is how the less obvious rows were identified.

| Word (class, number) | Operation | Seen from |
|---|---|---|
| 1, 0x000 | move | `s` copy, swizzles |
| 1, 0x010 | negate | `a - b` is negate then add; `abs` is negate then max |
| 1, 0x030 | reciprocal | `1/a`, `rcp`; `sqrt` is reciprocal square root then reciprocal |
| 1, 0x040 | fraction | `frac`; `floor` is `a - frac(a)`; `sin` and `cos` range reduction |
| 1, 0x050 | exp2 | `exp2`; `exp` multiplies by log2(e) first |
| 1, 0x060 | log2 | `log2`; `pow` is log2, multiply, exp2 |
| 1, 0x070 | reciprocal square root | `rsqrt`, `normalize`, `length` |
| 1, 0x080 | sine | applied after range reduction to `[-pi, pi]` (the reduction literals appear in `CLIT`) |
| 1, 0x090 | cosine | the same |
| 2, 0x000 | minimum | `saturate` is `max(0, x)` then `min(1, .)`, both with a scalar literal first |
| 2, 0x010 | maximum | `abs` is negate then maximum; `saturate` starts with it |
| 2, 0x020 | less | effect-level state expressions only: `a < b` is 1.0 or 0.0; `s > t` swaps the sources (state recorded in preshader_oracle_state_cases.inc) |
| 2, 0x030 | greater or equal | the same: `s >= t`, and `s <= t` swapped; `==` and `!=` are negate, add, multiply, negate then this word or 0x020 |
| 2, 0x040 | add | `a + b` |
| 2, 0x050 | multiply | `a * b` |
| 3, 0x000 | select | per component, `result = source0 >= 0 ? source1 : source2`; `min(a,b)`, `max(a,b)` and `(s > t) ? a : b` are `d = a - b` (or `t - s`) then select |
| 5, 0x000 | dot | width components in, one element out; a matrix product is one dot per output lane |

Every stock word (13 distinct) is in the table: `0xA0500001`, `0xA0500002`, `0xA0500003`, `0xA0500004` (scalar-first multiply),
`0xA0400001` (scalar-first add), `0x10000001` (move), `0x10100001`, `0x10100003` (negate), `0x10700001` (reciprocal square root),
`0x20400003`, `0x20400004` (add), `0x50000003`, `0x50000004` (dot). This corrects the first draft of this note, which read
`0x1070` as a sine and `0x5000` as an unknown three-operand word.

Not measured, therefore refused: any other operation number, ceil, sign, matrix-register words other than
through dot, integer or boolean preshader inputs, relative addressing. `ddx` and the like never occur in a preshader.

Doubles throughout; `fraction` is `x - floor(x)` and `select` tests `>= 0`. Whether the original runtime rounds a
transcendental the same way as the C library is unverified; the rig comparison below is what would catch it.

## SH-PRE-07 Evaluator (implemented)

1. `shader_preshader::parse`: exactly the SH-PRE-02/03 envelope (version, section order and tags, PRSI shape, CLIT count against
   its size, FXLC consumed exactly to the terminator pair), only the SH-PRE-06 words, bank rules (inputs/literals/scratch are
   sources, outputs/scratch destinations), literal reads in range, register files bounded (4096 elements), finite literals.
2. `shader_preshader::evaluate`: no allocation; one result per component, read before write, so an overlapping source and
   destination behave like separate registers.
3. `shader_evaluation::prepare` parses every stage preshader, binds each preshader input like a uniform (its own words),
   checks that every input element the program reads lies in a bound input register, maps each written element to the word of
   the stage constant that owns its register or to a new hidden `ConstantSource::preshader` uniform, and records the update
   domain and dependencies of the inputs on that uniform so the material treats it like any other instance or material value.
4. `update` fills the uniforms, then runs each preshader and overwrites the written elements; a non-finite input or result
   refuses and invalidates the output.

## SH-PRE-08 Comparison with the original runtime

(a) Done. The system effect runtime (`d3dx9_43.dll`, Direct3D 9 hardware device, run on a debug-build host's console desktop with
`tools/rig/Invoke-RigConsoleScript.ps1`; `tests/presentation/renderer/preshader_oracle_cases.py`) evaluated 31 invented parameter-only
expressions for 5 parameter sets each (negative, zero, large and small values; 155 cases). The effect bytes, the parameters and the
runtime's resulting constants are recorded in `tests/presentation/shader_runtime/preshader_oracle_cases.inc` and
`preshader_oracle_tests.cpp` runs `shader_preshader` on the same bytes and values. All cases agree within 4 float ulps except one
finding, now fixed: the reciprocal square root (word `0x1070`) reads the magnitude of its source (`rsq(-3.5)` is `1/sqrt(3.5)`), where
the first evaluator returned NaN. The stock grass, heat and shadow-volume effects are made of the same 13 words (SH-PRE-06), so the
table above covers them; they were not run as whole effects. (b) The mod effects, which the mod probe (`preshader_programs` per
effect) counts and which may carry words outside the table, are still open.

## SH-PRE-09 Zero and negative operands

The runtime works in doubles on the CPU and does not follow the shader model's rules (S-40 in `shader-translation.md`):

| Operation | Operand | Result | What the evaluator does |
|---|---|---|---|
| logarithm | 0 | 0 | the same |
| logarithm | negative | logarithm of the magnitude | the same |
| power (logarithm, product, exponential) | base 0 | 1 | follows from the row above |
| reciprocal | 0 | infinity with the sign of the zero | a non-finite result refuses |
| reciprocal root | 0 | infinity | a non-finite result refuses |
| product | 0 and an infinity | not a number | a non-finite result refuses |

Measured on 2026-12-25 with the system effect runtime, the way SH-PRE-08 describes: every row above comes out as written. The 30
cases of the logarithm, the power and the product are in `preshader_oracle_cases.inc` beside the first 155, which already held the
reciprocal and the reciprocal root. The public conformance tests of the Wine project for this runtime
(`dlls/d3dx9_36/tests/effect.c`, the "log", "exp", "0 * INF", "1 / op", "rcp" and "rsq" cases) expect the same values.
Before, the evaluator returned minus infinity and not a number for them, so a power of 0 was 0 and a power of a negative refused.
