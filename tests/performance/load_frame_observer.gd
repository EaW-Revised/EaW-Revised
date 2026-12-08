extends SceneTree
var output = ""
var label = ""
var previous = 0
var frame = 0
var rows = PackedStringArray(["frame,wall_frame_ms,process_ms,render_cpu_ms,render_gpu_ms,draw_calls,engine_max_fps,vsync_mode,primitives"])
var written = false
var started = Time.get_ticks_usec()
var first_draw = 0
var late_started = 0
var last_poll = 0
var tick_column = -1
var last_tick = 0
var stopping = false
var began = false
var process_previous = started
var observed_frame = 0
var process_rows = PackedStringArray(["frame,elapsed_ms,wall_ms,process_ms,loading,ready"])
func find_loading(node):
    if node.is_class("EawrLoadingScreen"): return node
    for child in node.get_children():
        var result = find_loading(child)
        if result != null: return result
    return null
func _process(_delta):
    var now = Time.get_ticks_usec()
    var screen = find_loading(root)
    var shown = screen != null and screen.is_visible()
    var ready = shown and screen.get_meta("loading_ready", false)
    process_rows.append("%d,%f,%f,%f,%d,%d" % [observed_frame, (now - started) / 1000.0, (now - process_previous) / 1000.0 if process_previous else 0.0, Performance.get_monitor(Performance.TIME_PROCESS) * 1000.0, int(shown), int(ready)])
    process_previous = now
    observed_frame += 1
    return false
func _initialize():
    root.tree_exiting.connect(write_trace)
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--bench-output="):
            output = arg.substr(15)
        if arg.begins_with("--bench-label="):
            label = arg.substr(14)
    call_deferred("observe")
func poll_tick():
    var trace = FileAccess.open(output.path_join(label + ".csv"), FileAccess.READ)
    if trace == null:
        return
    if tick_column < 0:
        tick_column = Array(trace.get_line().split(",")).find("sim_completed_tick")
    if tick_column < 0:
        return
    var size = trace.get_length()
    trace.seek(maxi(0, size - 65536))
    var tail = trace.get_buffer(size - trace.get_position()).get_string_from_utf8().split("\n")
    # Last element may be an incomplete buffered CSV row. Read the preceding complete row.
    if tail.size() >= 3:
        var fields = tail[tail.size() - 2].split(",")
        if fields.size() > tick_column:
            last_tick = fields[tick_column].to_int()
func observe():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    while not stopping:
        await RenderingServer.frame_post_draw
        var now = Time.get_ticks_usec()
        if previous == 0:
            first_draw = now
            var first = FileAccess.open(output.path_join(label + ".observer-startup.json"), FileAccess.WRITE)
            first.store_string(JSON.stringify({"first_presented_s": (now - started) / 1000000.0, "backend": {"adapter_name": RenderingServer.get_video_adapter_name()}}))
            first.close()
        rows.append("%d,%f,%f,%f,%f,%d,%d,%d,%d" % [frame, (now - previous) / 1000.0 if previous else 0, Performance.get_monitor(Performance.TIME_PROCESS) * 1000.0, 0.0, 0.0, Performance.get_monitor(Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME), Engine.max_fps, DisplayServer.window_get_vsync_mode(), Performance.get_monitor(Performance.RENDER_TOTAL_PRIMITIVES_IN_FRAME)])
        previous = now
        frame += 1
        if not began:
            var screen = find_loading(root)
            if screen != null and screen.get_meta("loading_ready", false):
                began = true
                for down in [true, false]:
                    var event = InputEventKey.new()
                    event.keycode = KEY_ENTER
                    event.pressed = down
                    Input.parse_input_event(event)
        if now - last_poll >= 1000000:
            last_poll = now
            poll_tick()
            if last_tick >= 120 and late_started == 0:
                late_started = now
        if (late_started > 0 and now - late_started >= 5000000) or now - first_draw > 1800000000:
            stopping = true
            root.get_texture().get_image().save_png(output.path_join(label + ".png"))
            var receipt = FileAccess.open(output.path_join(label + ".observer-end.json"), FileAccess.WRITE)
            receipt.store_string(JSON.stringify({"last_polled_tick": last_tick, "late_tick": 120, "late_wall_seconds": (now - late_started) / 1000000.0 if late_started else 0, "watchdog": late_started == 0, "private_desktop": true, "input_driver": "synthetic Enter after loading_ready"}))
            receipt.close()
            root.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
            await create_timer(1.0).timeout
            write_trace()
            quit(0 if late_started else 2)
func write_trace():
    if written:
        return
    written = true
    var trace = FileAccess.open(output.path_join(label + ".observer.csv"), FileAccess.WRITE)
    trace.store_string("\n".join(rows) + "\n")
    trace.close()
    var process_trace = FileAccess.open(output.path_join(label + ".process-frames.csv"), FileAccess.WRITE)
    process_trace.store_string("\n".join(process_rows) + "\n")
    process_trace.close()
