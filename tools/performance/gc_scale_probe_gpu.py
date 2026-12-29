"""The measuring driver of the galaxy scale probe and the summary of its samples (#4286).

DRIVER is a Godot main loop that starts the production viewer, warms up, then samples every frame (frame time, process
time, draw calls, memory) for a fixed time. The caller replaces __WARMUP__ and __MEASURE__ (microseconds), and __SAMPLES__
and __SHOT__ (quoted paths of the sample file and of the closing picture).
"""
from __future__ import annotations

import statistics

DRIVER = '''extends SceneTree
var frame = 0
var started = 0
var warmup_started = 0
var previous = 0
var samples = []
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    frame += 1
    if frame in [10, 11]:
        var event = InputEventKey.new()
        event.keycode = KEY_HOME
        event.pressed = frame == 10
        Input.parse_input_event(event)
    var now = Time.get_ticks_usec()
    if not warmup_started: warmup_started = now
    if not started and frame >= 120 and now - warmup_started >= __WARMUP__:
        started = now
    if started and now > started:
        samples.append({"t_ms": (now - started) / 1000.0, "frame_ms": (now - previous) / 1000.0,
            "process_ms": Performance.get_monitor(Performance.TIME_PROCESS) * 1000.0,
            "draw_calls": Performance.get_monitor(Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME),
            "objects": Performance.get_monitor(Performance.RENDER_TOTAL_OBJECTS_IN_FRAME),
            "primitives": Performance.get_monitor(Performance.RENDER_TOTAL_PRIMITIVES_IN_FRAME),
            "nodes": Performance.get_monitor(Performance.OBJECT_NODE_COUNT),
            "vram": Performance.get_monitor(Performance.RENDER_VIDEO_MEM_USED),
            "texture_mem": Performance.get_monitor(Performance.RENDER_TEXTURE_MEM_USED),
            "buffer_mem": Performance.get_monitor(Performance.RENDER_BUFFER_MEM_USED),
            "static_mem": Performance.get_monitor(Performance.MEMORY_STATIC)})
    previous = now
    if started and now - started >= __MEASURE__:
        var file = FileAccess.open(__SAMPLES__, FileAccess.WRITE)
        file.store_string(JSON.stringify(samples))
        file.close()
        root.get_viewport().get_texture().get_image().save_png(__SHOT__)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


def summarize(values: list[float]) -> dict:
    ordered = sorted(values)
    return {"avg": statistics.mean(ordered), "p50": ordered[len(ordered) // 2],
            "p95": ordered[int((len(ordered) - 1) * .95)], "p99": ordered[int((len(ordered) - 1) * .99)],
            "max": ordered[-1], "samples": len(ordered)}
