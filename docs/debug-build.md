# EaW Revised: debug build

The debug archive (`eaw-revised-<version>-windows-x64-debug.zip`) is the same game as the player zip, built
in the compiler's Debug configuration. Use it to reproduce a crash or a wrong result so that a bug report
can name the exact function; use the normal player zip to play.

## What is different

- **Checks are on.** Internal consistency checks (`assert`) that the normal build compiles out stay active.
  A failed check stops the program with its file and line instead of carrying on with bad data.
- **Symbols are included.** Every program comes with its `.pdb` file in the same folder. Keep each `.pdb`
  next to its `.dll` or `.exe`; a debugger (Visual Studio, WinDbg) then shows function names and source lines
  in a crash dump.
- **The viewer shows its debug menu entries.** The front end exposes the options that the normal build hides.
- **It is much slower and larger.** There is no optimisation, so big battles can run well below the normal
  speed. Do not judge performance with this build.
- **It carries the headless tools.** `tools\` holds the same programs as the tools zip (`sim_headless.exe`,
  the scanners and benchmarks), also in the Debug configuration, each with its `.pdb`.

The folder is laid out like the player zip: double-click `EAWR.exe`, which starts the bundled Godot with the
debug viewer extension in `project\bin`. Everything in [the player guide](player-guide.md) applies, including where
settings and logs are written and that the download is not code-signed.

## Reporting a crash

1. Reproduce it with this build if you can; say that you used the debug build, and which version.
2. Attach `logs\godot.log` from the user data folder named in the player guide. Issues are public and file paths in
   the log can contain your Windows account name: replace it in a copy first.
3. If a debugger caught a failed check or a crash, add the call stack (the top ten frames are enough).
4. A crash dump (`.dmp`) is welcome too, but only attach one after checking that you are happy to share it:
   a dump can contain parts of your computer's memory, including file paths.

## Windows crash writer

The game and `EAWR.exe` use the same kit label and CMake setting, `EAWR_CRASH_WRITER_DEFAULT`.
Leave the cache empty for the [game heap](performance/game-heap.md) label rule. Development builds
(no label) and owner kits (labels ending in `.kit.N` or `-kit.N` with a numeric N) build the
`process` writer. Public previews and releases build `inside` only. An explicit `process` or
`inside` cache value overrides the label rule. Use the same setting for both builds.

**Public builds omit the crash role from the launcher.** The environment cannot enable it.
The public default will change only after an owner kit has run with the process writer without trouble.

In a process-enabled build, set `EAWR_CRASH_WRITER=inside` before launch to skip the helper.
`process`, an empty value or an unknown value keeps the build default. The game logs
`EAWR crash writer: process` or `EAWR crash writer: inside` at startup. The report names the
writer that handled the crash. Both modes support a hung-quit dump and can record up to 31
calling functions after the fault address. The `inside` worker flushes a short report, writes the
dump and logs its name before looking up callers and appending the log tail. The `process`
writer flushes the detailed report before starting the dump.

The engine's own exception handler runs first. These times apply **once our handler is reached**,
assuming Windows can schedule the writer and terminate the process.

| Mode | Time to request termination |
| --- | --- |
| `process` | The windowless helper allows 15 seconds including the report. The game waits at most 20 seconds in parallel. If a fault during the dump reaches the helper’s exception filter, the filter ends the game first. |
| `inside` | No crash helper starts or is waited for. The game's filter waits up to 20 seconds for its worker. A dump can suspend that thread, so there is no guaranteed upper bound on exit time. |

Starting the helper and waiting for readiness share three seconds at startup. If startup fails,
the helper has already exited, or it refuses the request, the game's spare worker takes over.
The same limits and risks as `inside` apply, with only the remaining wait time. A held lock
or failed disk write can prevent a complete report. If another program kills the helper while
the dump has the game's threads suspended, neither deadline can guarantee exit.
The same gap applies if Windows detects heap or stack corruption during the dump and ends
the helper without calling an exception filter.

## Playing with others

Match the build kind of the other players. The simulation is meant to give the same result in both
configurations, but the debug build is slower and may fall behind in a busy online or LAN match.
