# Heap allocation-site profile (legacy EAWR-3858)

Records every live heap block and direct `VirtualAlloc` commit of a Windows run with its call stack. Diagnostic
only: no kit or player build loads it. The viewer cross build produces `eawr_heapprof.dll` and `eawr_heaprun.exe`
with their PDBs in `heap_profile/` of the viewer build tree.

```bat
set EAWR_HEAPPROF_OUT=C:\run\out\heap
set EAWR_HEAPPROF_AT=240
set EAWR_GAME_HEAP=system
eawr_heaprun.exe eawr_heapprof.dll Godot_v4.7.2-stable_win64.exe <godot args> -- <viewer args> --eawr-memory-attribution
```

- Dumps: `heap.<seconds>.txt` at each `EAWR_HEAPPROF_AT` second, and, with `--eawr-memory-attribution`,
  `heap.<load mark>.txt` at each load mark (`stage0`..`stage4`, `pre_trim`, `post_trim`).
- Report: `python -I heap_report.py heap.240.txt --images <folder with the viewer DLL, PDB> --out report.md`;
  add `--base heap.stage3.txt` to see only what was added since that mark.
- Keep `EAWR_GAME_HEAP=system`. With mimalloc (the default of development builds and private kits) our C++ blocks come out of
  mimalloc's own pages, so the report shows only the page commits, not the code that asked for the blocks.
- Read `dropped` in the report's first lines. Above 0 a fixed table was full and the per-owner numbers are incomplete.
- The profiler's own memory (`profiler_bytes`, a few hundred MiB) and its allocation overhead make this run unfit
  for timing or private-byte comparisons. Block sizes are requested bytes, without heap headers or rounding.
- Not seen: memory the graphics driver commits through the kernel (write-combined upload heaps among it), mapped
  files and images. Read those with the region walk and the GPU process memory counters.
