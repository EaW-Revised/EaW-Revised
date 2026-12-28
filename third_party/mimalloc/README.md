# mimalloc 3.7.2

- Source: <https://github.com/microsoft/mimalloc/archive/refs/tags/v3.7.2.tar.gz>, SHA-256
  `17dc88504eeb6afd06608fb3ee9ded73e1b482a8a606fbccf195a0fd3200b7eb`.
- Licence: MIT ([LICENSE](LICENSE)).
- `src/`, `include/` and `LICENSE` are unchanged. Left out: `etw.h`, `etw.man` and `etw-mimalloc.wprp` from `src/prim/windows`,
  an optional event trace that we do not build. `CMakeLists.txt` and this file are ours.
- Used by `src/platform/game_heap` on Windows only, for the C++ `new` and `delete` of the viewer library and `sim_headless`.
  See [docs/performance/game-heap.md](../../docs/performance/game-heap.md).
