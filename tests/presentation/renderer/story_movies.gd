extends SceneTree
# Drives the viewer through a campaign's opening full-screen movies (WST-73): notes when each movie's picture shows, how big it
# is and how loud its bus is, takes one picture of each, and may skip one with Escape. Writes movies.json once they are over.
#   --movies-out=DIR  --movies-skip=INDEX (0-based)  --movies-skip-after=SECONDS  --movies-shot-after=SECONDS
#   --movies-shots=S,S,... more pictures of every movie at these seconds: movie-<index>-<seconds>.png
const MOVIE_LAYER := 1000
var out := ""
var skip := -1
var skip_after := 1500
var shot_after := 1000
var shots := []
func _initialize():
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--movies-out="): out = arg.trim_prefix("--movies-out=")
        if arg.begins_with("--movies-skip="): skip = int(arg.trim_prefix("--movies-skip="))
        if arg.begins_with("--movies-skip-after="): skip_after = int(float(arg.trim_prefix("--movies-skip-after=")) * 1000)
        if arg.begins_with("--movies-shot-after="): shot_after = int(float(arg.trim_prefix("--movies-shot-after=")) * 1000)
        if arg.begins_with("--movies-shots="):
            for value in arg.trim_prefix("--movies-shots=").split(","): shots.append(value)
    call_deferred("run")
func movie_layer():
    for node in root.find_children("*", "CanvasLayer", true, false):
        if node.layer == MOVIE_LAYER: return node
    return null
func shot(name):
    await RenderingServer.frame_post_draw
    root.get_texture().get_image().save_png(out.path_join(name + ".png"))
func run():
    root.add_child(load("res://main.tscn").instantiate())
    current_scene = root.get_child(root.get_child_count() - 1)
    var began := Time.get_ticks_msec()
    var layer = null
    while layer == null and Time.get_ticks_msec() - began < 240000:
        await process_frame
        layer = movie_layer()
    var movies := []
    var texture := 0
    var ended := 0
    while layer != null and Time.get_ticks_msec() - began < 600000:
        var picture = null
        for black in layer.get_children():
            for child in black.get_children():
                if child is TextureRect and child.texture != null: picture = child
        var now := Time.get_ticks_msec()
        if picture != null and picture.texture.get_instance_id() != texture:
            texture = picture.texture.get_instance_id()
            movies.append({"start_ms": now, "last_ms": now, "peak_db": -200.0, "shot": false, "escape": false, "taken": 0,
                "movie": [picture.texture.get_width(), picture.texture.get_height()]})
        if picture != null:
            var row: Dictionary = movies[movies.size() - 1]
            row["last_ms"] = now
            row["rect"] = [picture.position.x, picture.position.y, picture.size.x, picture.size.y]
            var bus := AudioServer.get_bus_index("EAWR_Movie")
            if bus >= 0:
                row["peak_db"] = max(float(row["peak_db"]), AudioServer.get_bus_peak_volume_left_db(bus, 0), AudioServer.get_bus_peak_volume_right_db(bus, 0))
            if not row["shot"] and now - int(row["start_ms"]) >= shot_after:
                row["shot"] = true
                await shot("movie-%d" % (movies.size() - 1))
            if int(row["taken"]) < shots.size() and now - int(row["start_ms"]) >= int(float(shots[int(row["taken"])]) * 1000):
                row["taken"] = int(row["taken"]) + 1
                await shot("movie-%d-%s" % [movies.size() - 1, shots[int(row["taken"]) - 1]])
            if movies.size() - 1 == skip and not row["escape"] and now - int(row["start_ms"]) >= skip_after:
                row["escape"] = true
                var key := InputEventKey.new()
                key.keycode = KEY_ESCAPE
                key.pressed = true
                Input.parse_input_event(key)
        await process_frame
        layer = movie_layer()
        ended = Time.get_ticks_msec()
    var settle := Time.get_ticks_msec() + 4000
    while Time.get_ticks_msec() < settle: await process_frame
    await shot("after")
    var size := root.get_visible_rect().size
    var file := FileAccess.open(out.path_join("movies.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify({"movies": movies, "ended_ms": ended, "layer_gone": movie_layer() == null, "window": [size.x, size.y]}))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0)
