extends SceneTree
var viewport: SubViewport
var frame = 0
var start = Vector2.ZERO
var badge_name = ""
var output = ""
func _initialize():
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--move-badge="): badge_name = arg.trim_prefix("--move-badge=")
        if arg.begins_with("--move-shot="): output = arg.trim_prefix("--move-shot=")
    viewport = SubViewport.new()
    viewport.size = Vector2i(1600, 900)
    viewport.handle_input_locally = true
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    viewport.add_child(load("res://main.tscn").instantiate())
    viewport.notify_mouse_entered()
    current_scene = viewport
func motion(pos, held):
    var e = InputEventMouseMotion.new()
    e.position = pos
    e.global_position = pos
    e.button_mask = MOUSE_BUTTON_MASK_LEFT if held else 0
    e.relative = Vector2(24, 0)
    viewport.push_input(e, true)
func mouse(pos, down):
    var e = InputEventMouseButton.new()
    e.button_index = MOUSE_BUTTON_LEFT
    e.pressed = down
    e.position = pos
    e.global_position = pos
    viewport.push_input(e, true)
func _process(_delta):
    if frame == 0:
        var badge = current_scene.find_child(badge_name, true, false)
        if badge == null or not badge.is_visible_in_tree(): return false
        start = badge.get_global_rect().get_center()
    frame += 1
    if frame == 10: motion(start, false); mouse(start, true)
    if frame == 12: motion(start + Vector2(24, 0), true)
    if frame == 15: motion(Vector2(900, 350), true)
    if frame == 22: mouse(Vector2(900, 350), false)
    if frame == 30 or frame == 45:
        viewport.get_texture().get_image().save_png(output + str(frame) + ".png")
    if frame == 50:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit(0)
    return false
