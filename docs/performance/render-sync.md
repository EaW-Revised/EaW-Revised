# Render-thread sync from the presentation thread

With the separate render thread, an engine call that returns a value (a getter such as the surface count of a mesh or
the reflected uniform list of a shader) makes the calling thread wait until the render thread has worked through
every command queued before it. A call made while the render thread is busy with a frame costs that frame's remaining
render time, not the call's own work.

## What the engine warning means

The engine does not warn on the first such call. `Engine::notify_frame_server_synced` counts the consecutive frames in
which the main thread made at least one such call; once more than five frames in a row did, every further call prints
`Call to RenderingServerDefault::<name> causing RenderingServer synchronizations on every frame`. So a log with
thousands of one name does not mean thousands of frames: it means a run of consecutive frames that each contained
calls to it, and one site doing many calls per frame (a mesh upload asks once per surface) fills it quickly.
`viewport_get_measured_render_time_*` is such a call when it is made from the main thread. The perf trace reads its
`render_cpu_ms` and `render_gpu_ms` columns inside a render-thread callback instead
([battle bench](battle-bench.md#render-times-in-the-trace-without-the-sync)), so a default trace adds no sync of its own.
`--eawr-perf-render-timing-sync` restores the per-frame main-thread calls, which keep the streak alive for the whole run.

## Where the viewer made them, and what replaced them

| Site | Call | Now |
|---|---|---|
| Mesh upload, after each added surface and once per mesh | surface count | The adapter creates every surface: `Resource::surface_count` counts them |
| Fog material swap on a mesh | surface count | Reads `Resource::surface_count` |
| Render-category instance bookkeeping (diagnostic mode) | surface count | Reads `Resource::surface_count` |
| Skinned proxy reservation | bone count | Checks the signed 3D palette size before allocation and rolls back on an invalid skeleton RID. Godot records the requested count before allocating the buffer, so the count cannot confirm GPU allocation. |
| Leaving a shared idle skeleton | bone count and per-bone transforms | The last owner takes the existing skeleton. Other owners copy the group's valid matrices and start unused bones at rest. |
| Hardware cursor changes | texture pixels per pointer shape | The OS receives the scaled image. Only a diagnostic overlay needs a texture, created when shown and invalidated on rescale. |
| Compile check, uniform reflection, fog stage contract, particle program probe | reflected uniform list of a shader | Read once per shader RID (`shader_parameter_list.hpp`); an empty list (compile refused) is not kept |
| Fog stage contract, once for each declared fog consumer | text of a shader | Read once per shader RID that passes (same file); a refusal is not kept |
| Registration of a fog material whose shader someone else owns | both of the above | Read at each registration, and nothing is kept afterwards (`ForeignShaderRead`): the owner frees the shader without telling the renderer |

Evidence-only read-backs (`fog_consumer_evidence`, `instance_evidence`, the one-time prewarm check) still ask the engine
on purpose: they exist to compare the adapter's bookkeeping with the engine's state.

The engine's global shader parameter list is an editor-only query: in a game it logs
`This function should never be used outside the editor` and returns nothing. `ensure_distance_fog_globals` used it to
skip a second registration, so every renderer after the first also logged a refused registration per global. It now
remembers the one registration of the process and asks nothing.

Other getters still reach the render thread occasionally, including the report's first eight uploaded light-scale
samples of a battle (`uploaded_instance_parameters`). A run traced with `--eawr-perf-render-timing-sync` can list them among the warnings.

## Measuring it

`render_sync.hpp` counts, per frame and in total, the calls and the wall-clock time the presentation thread spent inside
each site above. The perf trace (`--eawr-perf-trace`) resets the frame sample at the start of a frame and appends
`rsync_<site>_calls` and `rsync_<site>_ms` columns for it. `upload_mesh` encloses a whole model upload (it is not a sync):
the sync share of a frame's uploads is the other `upload_*` sites over it. The columns of sites that no longer call the
engine stay in the header, at zero, so traces from before and after the change line up.
`--eawr-load-detail` reports the same load-time cost as the `mesh_surface_count` and `shader_reflection` phases of
`*.startup.csv`.
