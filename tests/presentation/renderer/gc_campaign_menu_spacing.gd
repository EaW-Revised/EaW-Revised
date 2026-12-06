extends SceneTree
func _initialize():
    root.size = Vector2i(1600, 900)
    call_deferred("run")
func frames(n = 4):
    for i in range(n): await process_frame
func control(id):
    for i in range(120000):
        for node in root.find_children(id, "Control", true, false):
            if node.is_visible_in_tree(): return node
        await process_frame
    quit(3)
    return null
func click(point):
    var motion = InputEventMouseMotion.new()
    motion.position = point
    motion.global_position = point
    Input.parse_input_event(motion)
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = point
        event.global_position = point
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
        await frames(2)
    await frames()
func run():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    for id in ["IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", "IDC_CUSTOM_CAMPAIGN_BUTTON"]:
        var button = await control(id)
        if button == null: return
        await click(button.get_global_rect().get_center())
    var list = await control("IDC_STAGING_MAP_LIST")
    if list == null: return
    await create_timer(2.1).timeout
    var chosen = -1
    for i in range(list.item_count):
        if list.get_item_text(i) == "Imperial Web Way Lite": chosen = i
    if chosen < 0: quit(4); return
    list.select(chosen)
    await frames(120)
    await create_timer(3.0).timeout
    await RenderingServer.frame_post_draw
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--menu-shot="):
            root.get_texture().get_image().save_png(arg.trim_prefix("--menu-shot="))
    var desc = await control("IDC_CAMPAIGN_DESCRIPTION")
    print("MENU RECTS list=", list.get_global_rect(), " description=", desc.get_global_rect())
    print("MENU SCROLL TRACK ", list.get_theme_icon("Scroll_Middle").get_size())
    quit(0 if list.get_global_rect().end.x <= desc.get_global_rect().position.x else 5)

