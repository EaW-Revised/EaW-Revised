# Checked versions of an effect file

## Applicability

The original game draws a surface with the effect file that is mounted, whichever mod it comes from. The game's own shaders were
written from certain versions of these files, and a mod may change an effect in any update. So one of our own shaders stands for an
effect file only when that very content was compared with it. Every other version goes to the native translation
(`shader-activation.md`), as far as that is switched on.

This is project policy (owner, 2026-12-26), not a rule of the original. Its base is the compiled effect files of the installed game
and of installed mods (data). Nothing here depends on a mod's name, its version or a file's date.

## The fingerprint of a version

| Rule | Behaviour |
|---|---|
| CEV-01 | `assets::effect_version` describes the technique that is drawn: the first one that is not the editor's (`max_viewport`). `tools/shaders/effect_version.py` computes the same values from the same file on its own; the tests hold both to one number. The value is the first 64 bits of a SHA-256, written as 16 hexadecimal digits. The original draws a lower technique only where the best one does not run. A technique with a note that ties it to the graphics card or a setting (`VENDOR_FILTER_0`, `WaterLOD`, `SWVP`) gives the file no fingerprint, because it depends on the computer what is drawn; no known file of an effect our own shaders draw has one. Where our translation itself falls back to a lower technique, the file was unchecked already (SAC-37). |
| CEV-02 | What counts: the annotations of the technique and its passes, the number of passes, every state with its value, the instructions and literal constants of both programs, their constant tables with the registers, the arithmetic that runs before a program, and every parameter that any of these read, with its type, its meaning and its default; for a texture that is the picture a material gets that names none. Also every parameter the engine asks the file for by name (`_ALAMO_...`), above all the layout of the vertices, which decides how a skinned mesh is read. For a sampler: the texture it reads and its address modes. |
| CEV-03 | What does not count, because it changes no picture: comments, the compiler's name and version, the order of states, constants and parameters, the names of passes, techniques that are not drawn and parameters nobody reads. So a file that was only built again keeps its fingerprint, and a file with one changed number gets another. |
| CEV-04 | The texture filter a sampler asks for is a second value beside the first. It does not decide whether a version is checked. The same read records which texture parameters ask for anisotropic minification (MT-10 in `texture-mip-upload.md`). |

A file that holds something this description has no words for has no fingerprint. The same goes for a file that is damaged, that is
no compiled effect, or that is larger than 4 MiB (our own limit; the largest known one has 60 KB): such a file is not even opened. An effect that is mounted as source text only gets the fingerprint of its text without carriage returns; an
included file does not count.

## The table and what follows from it

| Rule | Behaviour |
|---|---|
| CEV-05 | `src/scene/checked_effects.inc` has one line per checked version: the effect, the fingerprint, what it was compared with, the largest difference in steps of an 8-bit colour channel, and in words any difference that is accepted. The number is that of the formulas or programs; what pictures show beyond it, for instance through the texture filter, stands in the words, with its size. A line may also name the selector of ours that was compared when it is not the effect's own (`scene::compiled_effect_alias` then draws the surface with it). A version that is known to be drawn wrong has no line. |
| CEV-06 | Each start with the `gaps` policy reads the mounted file of every effect that one of our own shaders would draw, and computes its fingerprint from the content. Nothing is kept from the last start, so a file that changed but kept its size and time is noticed too. A file without a fingerprint, and one whose fingerprint has no line, is *not checked*. |
| CEV-07 | An unchecked effect is prepared by the translator with the gaps of the chain, and its surfaces try the translated material first. When the effect or one surface of it is refused, our own shader draws it, as it does with the translation off. Nothing is left out because of this. The galaxy map and the loading screen do not ask the translation: our own shaders always draw there. |
| CEV-08 | The log has one line per unchecked effect: its name, its fingerprint, the layer it comes from and what draws it, with the translator's reason for a refusal. A refusal of single surfaces is named once per effect (SAC-15). The mod's load check names the same effects as `EAWR-LOAD-2001` (`docs/load-notes.md`). |
| CEV-09 | A line can be marked `unproven`: the version was compared and differs, but which of the two the original shows is still open. Our own shader keeps drawing it, so its look does not change when the translation is switched on. Such a line names its ticket and the reason. The test of the table lists each of them by name; the translation goes on by default only when that list is empty or every entry was accepted one by one. |
| CEV-10 | A line marked `known_gap` is no proof either: our own shader differs from the original there, and the translator cannot draw the file, so asking it would only cost time at every start. `MeshHeat` is such a case: the original bends the finished picture, ours one without the glowing layers. The line goes when the translator can draw a heat layer. A version that a mod changed has no line and is named in the log. |
| CEV-11 | One search answers which mounted file an effect name means: the shader folder first, then its `Terrain` folder, over all mounts. A compiled file comes before a source text (decision `Q-L2`; the original tries the source first, RGC-120). The fingerprint, the translator, the choice between our own shaders, the distance fog, the clouds, the planet values and the look for a missing effect all use it. The translator keeps a file under its own path, folder included, and a surface finds it by the name the material says. When both folders have the name, the plain name means the file in the shader folder, and a material that says `Terrain/` the other one. That a mod's shader folder and `Terrain` folder come in this order is read from the original (ML-13); how they are ordered between several mods is assumed: the shader folders of all of them first. |
| CEV-12 | A line also says how the file wants its first pass drawn: the phase (S-42 in [shader-translation.md](shader-translation.md)), whether it writes depth, how it blends, the limit of its alpha test and which faces it hides. What the pass leaves open has the value of its phase. A version whose settings differ from those of our shader gets no line, also when the formula is the same and also not with words: the order, the depth and the shadows are part of the picture. The translation draws such a version from its file. The test `checked_effect_settings_contracts` compares every line with the text of our shader and reads no game file, so a new line that differs turns it red. It compares the exact phase, render modes and alpha limit. It names the few differences that are accepted, each with its reason and with both values: such an entry excuses that difference and no other. It does not judge how a surface fades: ours fades every solid surface through the engine (FW-19), the file only where it blends with the strength of the object. |

With the policy `off` no file is read for this and our own shaders draw as before; only the load check names the unchecked versions.

## How a version is checked

A line is added only after these steps. The files stay in the player's installation: neither they nor their program text may enter
the repository, a ticket or a log.

1. Take the file that is really mounted in the chain (the highest layer wins, also over the same name in an archive) and compute its
   fingerprint: `python tools/shaders/effect_version.py <file>`. If the fingerprint has a line already, nothing is left to do.
2. Compare the states of the pass with those our shader or its material sets: blending, depth test and write, face culling, alpha
   test, and the render phase the effect asks for. The same tool prints them in the words of the list. When one differs, stop:
   the version gets no line (CEV-12).
3. Compare the picture. Run both programs of the file and our own formula in a small calculation on the same surfaces, and take the
   largest difference of any colour channel and of the opacity. Vary the normal, the light, the view and the texture values, the
   vertex colour where the file reads it, and each parameter: its default, its bounds, and the values that models really use. Zero is
   a value of its own: the arithmetic before a program treats some functions of zero in another way than the graphics card does.
   The formula alone is not enough: our shader must also get the same camera, light and clock in the game. Compare a picture of a
   model with that effect, drawn by our shader and from the translated file.
4. A difference below one step of an 8-bit channel is none. A larger one is a fault of our shader: repair it, or, if the difference is
   accepted, say in the line what it is and where it shows. Until then the version gets no line. When it is open which of the two is
   right, and a picture of the original must decide, mark the line `unproven` (CEV-09).
5. Add the line with the settings the tool printed, sorted by effect and fingerprint: `shader` when our formula itself was compared, `stock` when the file was compared
   with the stock file our shader was written from, `origin` when it is that file. The tests refuse an unsorted or repeated line, an
   effect that none of our own shaders draws, a visible difference without words, and settings that are not those of our shader.

A change to one of our own shaders makes the comparisons of its lines out of date: repeat step 3 for each of them.

## Source files

- `src/assets/effect_version.cpp`: the fingerprint; `tools/shaders/effect_version.py`: the independent second computation
- `src/assets/effect_file.cpp`: the file an effect name means
- `src/scene/checked_effects.cpp` and `.inc`: the table and the look at all mounted effects
- `apps/viewer/src/shader_activation_owner.cpp`: what is handed to the translator, and the log lines
- `src/scene/changed_effects.cpp`: the load check
- Tests: `tests/assets/effect_version_tests.cpp`, `tests/shaders/test_effect_version.py`, `tests/scene/shader_routes_tests.cpp`,
  `tests/presentation/renderer/checked_effect_settings_tests.cpp`
