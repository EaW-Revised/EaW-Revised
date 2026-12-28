# The shader translator's own process

Project design. The two translator libraries run in a small program of ours, `project/common/eawr_shader_helper.exe`, not in the
game. The game sends it one compiled shader stage at a time and gets the stored form of the result back
([owned stage translation](shader-stage-translation.md), "Cache envelope").

## When it runs

- **SHP-01:** The game never loads the libraries. It checks every file of the package against the reviewed hashes without loading one
  (`Runtime::verify`); a missing or changed package means that stored results are not used either. No option or setting changes that.
- **SHP-02:** The helper starts with the first stage that is not stored. A start with everything stored starts no helper. It checks the
  package's hashes itself before it loads the libraries. A helper that ended while nothing was asked of it is replaced at the next
  stage.
- **SHP-03:** Effects are worked on layer by layer (the stock game, each mod and submod), and another layer gets a new helper: the
  effects of one mod come from the same hand, those of two mods do not. `effects_per_helper` can limit the number for one helper as
  well; it has no limit by default.

## What it may do

- **SHP-04:** The helper runs at Windows' low integrity level: it reads the package and can write to nothing of the player's. Its job
  allows one process, 1 GiB of memory, no window, no clipboard and no error dialog, and ends it together with the game; the helper is in the job from its first moment. It inherits
  three handles (the shared memory and two events) and gets the package folder, never a path or name of a mod.
- **SHP-05:** One time limit of 20 s holds for its start and for each stage. A skip or a closed window ends it at once.

## What the game accepts

- **SHP-06:** The helper stopped, ran over the time limit or gave an answer that is not valid: it is ended, the effect is left undrawn,
  named in the log and not tried again at later starts (SAC-26). The effect's other stages are not sent; the next effect gets a new
  helper. After three failures without a translated stage in between (a refusal does not count as one) the helper counts as absent for the rest of the load.
- **SHP-09:** Only a request the helper has begun to read is to blame for a failure. A helper that ends before that leaves no record.
- **SHP-07:** The helper is missing, cannot start, refuses the package or has another version of the exchange or of our checks than the
  game: the translator counts as absent (SAC-15) for every stage that
  is not stored, and no effect is recorded as failed. The libraries are not loaded in the game instead.
- **SHP-08:** The size of an answer is checked before anything is copied, and the answer is copied out of the shared memory before it is
  read. A result then passes the same checks as a stored one, against the request the game made itself. A refusal is one of ten reasons
  in five phases; text from the helper is not accepted. The helper cannot say that it was cancelled or that the package is missing: only
  the game knows that.

## The exchange

The shared memory begins with a 40-byte head: mark, version of the exchange, version of our checks, status (four `u32`), then
capacity, request size and answer size (three `u64`). Both sides fill in the versions and refuse the other when one differs: refusals
of an older helper would otherwise be stored as those of this game's checks. The status says ready, package refused, taken (the helper
has begun to read) or answered. A request is `EAWRHQ01`, the size of the options and of the program (`u32` each), the canonical options as asked for and
the program. An answer is `EAWRHA01`, its kind (1 result, 2 refusal), phase and reason (`u32` each, zero for a result) and, for a
result, the stage envelope. All numbers are little endian. `src/presentation/shader_stage/helper_protocol.hpp` holds both sides.

Windows only. On other platforms there is no package and no helper; our own shaders draw.
