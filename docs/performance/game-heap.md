# The game heap: where C++ memory comes from

On Windows the viewer library and `sim_headless` can take the memory behind C++ `new` from
[mimalloc](../../third_party/mimalloc/README.md) instead of the C runtime. Linux and macOS keep the system allocator.
The code is `include/eawr/platform/game_heap.hpp` and `src/platform/game_heap/`.

## Why

A battle step makes thousands of small allocations in many places; no single caller is above 1.5 % of the thread. Many are
made on a worker and freed on the simulation thread. The Windows heap took 26.5 % (Remake 4.0) and 23.3 % (Thrawn's
Revenge) of the simulation thread's time in an 8-AI battle.

Measured in the real game on a test laptop (RTX 4060), 2026-12-23: 8 AIs, three runs per side in turns, steps 4,500 to 6,950, the same
ships and projectiles in every run of a mod. The build was a test branch with the same allocator and settings.

| | Remake 4.0, before -> after | Thrawn's Revenge, before -> after |
|---|---:|---:|
| step, ms | 14.65 -> 11.94 (-19 %) | 19.72 -> 17.06 (-14 %) |
| slowest 1 % of the steps, ms | 22.2 -> 18.5 | 37.5 -> 34.4 |
| frame, ms | 8.84 -> 8.18 (-7 %) | 8.08 -> 7.41 (-8 %) |
| private memory, peak, MB | 10,468 -> 10,520 | 7,252 -> 7,190 |

The same code without the switch was 1 to 3 % faster than the "before" side in an earlier session on that laptop. The
gain of the step is therefore at least 17 % and 12 %. The camera differs from run to run, so the frame gain is less certain.

The merged code was measured in the bench mode of the next section, in the last of three battles, steps 1,500 to 4,500: the
step went from 10.1 to 8.3 ms in Remake 4.0 (-18 %, a small battle of 76 ships) and from 13.6 to 11.5 ms in Thrawn's
Revenge (-16 %).

### Late in a heavy battle

Test laptop (RTX 4060), 2026-12-23. Remake 4.0 with the submod patch, map Yavin, 8 AIs, 8,000 credits, seed 4645, real time, steps
11,100 to 13,800 (751 to 954 ships, 2,880 to 4,171 projectiles). Three runs per side in turns, the same battle in every run.
Main 374cb4868, before 107ea0623, which makes Remake battles draw more explosions.

| | system heap | mimalloc |
|---|---:|---:|
| step, ms | 31.7 (30.7-32.6) | 25.5 (25.3-25.5), -20 % |
| slowest 1 % of the steps, ms | 44.6 | 37.1 |
| frames per second | 34.4 (33.6-35.3) | 39.2 (38.8-39.5), +14 % |
| slowest 1 % of the frames, ms | 47 | 43 |
| real time for 90 s of battle, s | 90.5-93.0 | 89.1 |
| private memory, MB | 10,740 | 10,910 |

A step may take 33.3 ms. With the system heap the game falls slightly behind real time here, with mimalloc it does not.

### Memory over three battles in one session

Test laptop (RTX 4060), 2026-12-23. The bench mode (`--eawr-skirmish-setup --eawr-setup-test --eawr-setup-eight-player-test
--eawr-load-bench-map auto --eawr-load-bench-starts 3 --eawr-live-ticks 4500`) plays three battles with 8 seats, returns to the
setup screen after each one and quits. Private memory in MB:

| | end of battle 1 / 2 / 3 | at the setup screen after 1 / 2 |
|---|---:|---:|
| Remake 4.0, system heap (2 runs) | 9,581 / 9,607 / 9,628 | 4,197 / 4,367 |
| Remake 4.0, mimalloc (2 runs) | 9,929 / 9,955 / 9,943 | 4,501 / 4,093 |
| Thrawn's Revenge, system heap (1 run) | 5,888 / 5,936 / 6,010 | 3,954 / 3,946 |
| Thrawn's Revenge, mimalloc (1 run) | 5,667 / 5,921 / 5,934 | 4,097 / 4,533 |

Memory does not grow from battle to battle. In Remake 4.0 mimalloc holds about 340 MB (3.5 %) more from loading on.

The cause is free room in partly filled memory pages. After loading, our C++ code holds about 4,540 MB in mimalloc, and
mimalloc keeps about 4,900 MB for it: each thread has its own pages, and loading uses many threads. The settings of mimalloc
do not solve it. One 8-seat Remake battle per session, private memory (two runs) and step time (steps 300 to 2,700, three
runs in turns):

| setting | private memory against the system heap | step, ms |
|---|---:|---:|
| system heap | | 6.46 |
| mimalloc, defaults | +434 MB | 5.75 |
| `MIMALLOC_PAGE_FULL_RETAIN=0` | +392 MB | not measured |
| `MIMALLOC_PAGE_COMMIT_ON_DEMAND=1` | +367 MB | not measured |
| `MIMALLOC_PURGE_DELAY=0` | +365 MB | not measured |
| all three | +246 MB | 6.85 |

All three together cost the whole gain, so the game keeps mimalloc's defaults.

## The switch

`EAWR_GAME_HEAP=system` or `EAWR_GAME_HEAP=mimalloc` in the environment, before the game starts. Any other text keeps the
build's default:

| build | default |
|---|---|
| development build, tests, replay checks | mimalloc |
| private kit (label `<version>-preview.<p>.kit.<n>`) | mimalloc |
| public preview or release | system |

`-DEAWR_GAME_HEAP_DEFAULT=system|mimalloc` sets another default for a build. The log names the heap once at the start:
`EAWR game heap: mimalloc`. The choice is read at the first allocation and never changes while the game runs. A launch
option would come too late, because the first allocations run while the library loads.

Results do not depend on the choice: nothing in the simulation reads an address, and replay76 compares the bytes.

## No memory crosses the border to the engine

A block must go back to the allocator it came from. On Windows this holds, because each side frees only its own memory:

| memory | taken by | freed by |
|---|---|---|
| engine objects (`memnew`, `memdelete`), also those of our own classes | the engine's `mem_alloc2` | the engine's `mem_free2`. When the engine drops one of our objects it calls the class's free function in our library, which ends in the same `mem_free2` |
| engine strings, arrays and other containers | the engine's `mem_alloc2` | the engine's `mem_free2` |
| C++ `new` and the standard library in our code, in the engine binding and in the libraries we link statically | the game heap | the game heap |
| text from `_dupenv_s` | the C runtime | `std::free`, the C runtime |
| Lua, zlib and other C code that calls `malloc` | the C runtime | the C runtime |
| the movie decoder, the shader libraries, Steam (separate DLLs) | that DLL | that DLL, through its own close or free function |

What makes the third row safe:

- The viewer library contains its own C++ runtime (static). It imports Windows system DLLs only and no C++ runtime DLL, so
  no other module can use its `new` or `delete`, and it cannot use another module's.
- Our code has one hand-written `delete`, `Signal::Release` in `src/net/gns_transport_signalling.cpp`. The object comes from
  `new` in our code, and the network library that calls `Release` is linked into the same library.
- Our viewer code gives the engine no native callback that owns data.

`tests/core/test_game_heap_wiring.py` holds the parts of this that a later change could break.

On Linux and macOS the C++ runtime is a shared library. Memory taken inside it and freed in our code could meet two
allocators. With `malloc` on both sides that does no harm; with mimalloc on one side it would crash. That is why those
systems keep the system allocator until this has been settled.

## Memory that is free

mimalloc returns free memory to Windows by itself, about a second after it became free. After a campaign battle the
viewer asks at once (`EAWR-MEM-0001`, `include/eawr/diagnostics/heap_compaction.hpp`), and that request covers both heaps.
The memory report (`--eawr-memory-attribution`, [memory-attribution.md](memory-attribution.md)) lists mimalloc's memory as
`game_heap`, because none of the Windows heaps contains it.
