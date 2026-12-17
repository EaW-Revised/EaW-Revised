# Installed-mod sweep (`mod_sweep.py`)

Runs every installed mod chain against a build, unattended, so a mod that got worse stands out. Headless: it starts
only `eawr_loadcheck`, `eawr_mods_service` and `sim_headless`. It never starts a program shipped in a mod, and writes
nothing to the Workshop or game folders.

## Steps per chain

Each Workshop item and each `Mods` folder mod is a leaf, chained as the launcher chains it (`chain.resolve` with the
known-chain list). Mods the launcher would not launch are listed as skipped with the reason.

1. `loadcheck`: `eawr_loadcheck` on a profile of the chain. Its time is the load time, its warning count the load
   warnings. One unmeasured run first warms the file cache.
2. `campaign`: the first campaign a lobby can host for the chain, started live with the galactic AI for 30 ticks.
3. `battle`: the M2 space skirmish start with the chain mounted, both sides AI (Empire and Rebel), three minutes of
   game time. A mod without those factions fails here on every build; read the before/after column, not the pass.

With a second build the same steps run for both on the same host, and these are flagged: pass->fail, a different
failure, new error lines, warnings up by more than 20 %, load time up by more than 30 % (and more than 2 s).

## Inputs

Build folders hold `sim_headless.exe` and `eawr_loadcheck.exe`; one of them (or `--service`) also holds
`eawr_mods_service.exe`. Get them from a targeted cross build, without compiling here:

```
python tools/offload/linux_cross_build.py --ref <sha> --target sim_headless --target eawr_mods_service --no-test --keep-outputs --no-werror-probe --out out/mod-sweep/builds/after
python tools/validation/mod_sweep.py extract out/mod-sweep/builds/after out/mod-sweep/bin/after --commit <sha>
```

## Run

```
python tools/validation/mod_sweep.py run --host <pool host> --build after=<dir> [--build before=<dir>] [--mods all|id,id] [--out <dir>]
```

* `--host` is a host of `config/build-hosts.json` with the game, the mods and Python. `--local --game-root <install>
  --workshop <.../workshop/content/32470>` runs on this machine instead.
* `--list` prints the chains and stops.
* `--lease` holds a low-priority rig-queue lease for one chain at a time, so the host is free between chains. A busy
  lane is waited out, however long it takes.
* `--sched-url` and `--sched-token-file` (or `SCHED_URL`, `SCHED_TOKEN_FILE`) make the sweep wait while a P1 job is
  queued, and up to `--busy-wait` seconds while the host runs scheduler work.

The same command resumes: a chain with results for the same executables is skipped. A new build in the same `--out`
reruns only that build's steps. `--rescan` redoes the mod list. For a run that outlives the shell, start it detached
with its output in a file.

When a call times out or the controller is interrupted, the host chain it started is ended (its pid file in the work
folder, own PID tree only) before the lease is released, and a retry first ends any leftover of an earlier attempt.
Every host chain also compares the size and modified time of every file under the game folder and the mounted mod
folders before and after its steps; `summary.md` ends with that check ("unchanged" or the first changed file).

## Outputs

`out/mod-sweep/<date>/`: `summary.md`, `summary.json` (rewritten after every chain), `inventory.json` and
`chains/<id>/` with `result.json` and, per build label, the logs and JSON reports of the three steps.
