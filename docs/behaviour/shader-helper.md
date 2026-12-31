# Windows helpers for shaders, films and crash reports

Project design. The two translator libraries run in a process of their own, not in the game. In an installed game that process is
`EAWR.exe`, started a second time in its helper role (SHP-10); a source tree and the graphics hosts have the small program
`project/common/eawr_shader_helper.exe`. Both do the same work (`apps/viewer/shader_helper/serve.cpp`). The game sends it one compiled shader stage at a time and gets the stored form of the result back
([owned stage translation](shader-stage-translation.md), "Cache envelope").

## When it runs

- **SHP-01:** The game never loads the libraries. It checks every file of the package against the reviewed hashes without loading one
  (`Runtime::verify`); a missing or changed package means that stored results are not used either. No option or setting changes that.
- **SHP-02:** The shader helper starts with the first stage that is not stored. It checks the package hashes before loading
  the libraries. If it exits while idle, the next stage gets a new helper. Even with all stages stored, the
  [process crash writer](../debug-build.md#windows-crash-writer) starts at viewer startup when enabled. It uses
  a separate instance of the same program and has three seconds for launch and readiness together.
- **SHP-03:** Effects are worked on layer by layer (the stock game, each mod and submod), and another layer gets a new helper: the
  effects of one mod come from the same hand, those of two mods do not. `effects_per_helper` can limit the number for one helper as
  well; it has no limit by default.

## What it may do

- **SHP-04:** The shader helper runs at Windows' low integrity level. It reads the package and can write to nothing of the player's. Its job
  allows one process, 1 GiB of memory, no window, no clipboard and no error dialog, and ends it together with the game; the helper is in the job from its first moment. It inherits
  three handles (the shared memory and two events) and gets the package folder, never a path or name of a mod.
  The crash helper runs with the viewer's normal rights and a 512 MiB limit so it can write beside the log.
  It has the same job restrictions on processes and UI. It inherits the same kinds of handles. After readiness
  the viewer duplicates a handle to itself into the helper to inspect, dump and terminate the viewer.
- **SHP-05:** One time limit of 20 s holds for the shader helper’s start and for each stage. A skip or a closed window ends it at once.

## Which program it is

- **SHP-10:** Windows keeps a list of the program files it has checked. On one player's computer that list stopped taking new files,
  and every program that had never run there hung at its start. A helper of its own is such a file after each update; `EAWR.exe` has
  run just before. This makes that case rarer and is no cure: when the list stops before a new version was started once, `EAWR.exe`
  hangs as well, the list is short and forgets files, and it is **not shown** that Windows then still loads the two libraries, which are new
  after some updates too. The time limit (SHP-05) and our own shaders remain, and for films the other ways (HMV-03).
- **SHP-11:** The launcher names its own file to the game (`--eawr-helper-program`), and the game starts exactly that path, because
  another spelling or a copy may count as a new file. Started without the launcher, an installed game (a `runtime.json` beside its project
  folder) takes the `EAWR.exe` there. It looks nowhere else, and not for the separate program.
- **SHP-12:** Before each start the game opens the file so that nobody can change, rename or replace it, reads it through that
  handle, and starts it only when it holds the record of this very build: its whole identity (version or kit name, commit) and the versions of the role, the two exchanges and our
  checks (`helper_role.hpp`). The handle stays open until the start call is back, however late, and the reading counts within the time
  limit. An `EAWR.exe` of another version is never started: it could open as the launcher.
- **SHP-13:** `EAWR.exe` decides in its first statement. It is the helper only when both signs are there in their exact form: the first
  argument `--eawr-helper` with the role after its number, and the variable `EAWR_HELPER_ROLE` in the child's environment.
  The roles are `shader`, `film` and, in process-enabled builds only, `crash`. The crash role also requires `crash` as its
  last argument. A missing sign, unsupported role, malformed or unreadable arguments end the helper start with code 2,
  without a window or a file written.
- **SHP-14:** The role needs `kernel32.dll` at its start and nothing of the launcher. The launcher's window and registry libraries are
  loaded at their first use, so the role never has them. What it may do is the same as for the separate program (SHP-04), because
  the game sets it when it makes the process.
- **SHP-15:** The film player's process, which plays a film with the Bink library of the player's own game (HMV-03), is started by the same code
  (`src/presentation/shader_stage/child_start.cpp`): the same choice of the program (a source tree has `project/common/eawr_bink_helper.exe`),
  the same rights and job as in SHP-04, its film in the shared memory and the path of that one library as its argument. The library
  brings its own window and sound libraries along; we give it no sound system, so it plays nothing itself. The start gets 20 s in all, 5 s for the
  first try. A film whose process Windows did not start in that time is played another way or not at all. The first frame and each later one have 3 s.
- **SHP-16:** A start that Windows does not let go keeps a thread and its shared memory, for a film up to 256 MB. So the game never has more than two
  starts under way across shaders, films and the crash writer, also when they were given up after the time limit, a skip or a cancel. One more waits
  for a free place within its own limit; when both places are held by starts that were given up, it is refused at once. A place is free
  again when the start call is back, and a helper that was made too late is ended first. A running crash writer no longer occupies a start place. A cancelled caller starts nothing.

## What the game accepts

- **SHP-06:** The helper stopped, ran over the time limit or gave an answer that is not valid: it is ended, the effect is left undrawn
  and named in the log. It is not tried again at later starts, except after the time limit: that may be the computer's fault
  (SAC-26). The effect's other stages are not sent; the next effect gets a new helper. After three failures without a translated stage in between (a refusal does not count as one) the helper counts as absent for the rest of the load.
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
