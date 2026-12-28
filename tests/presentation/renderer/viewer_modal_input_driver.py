"""Shared input driver of the graphical suites that click through a modal: one GDScript text (#2904).

The script presses the given controls with real input events and saves a picture. In held mode it first proves that
held input moves the camera, then opens the modal and proves that the camera stands still while the modal is open and
after it closes; the result is written and closed before the viewer quits, so the suite never reads half a file.
How the camera is observed differs per mode, so the caller passes that GDScript function in. There is no default: the
galaxy, for one, has no root Camera3D to ask.
"""
import json
import re

# The observation of the galactic map: a camera_projection() function that returns a comparable value.
GALAXY_CAMERA = '''func camera_projection():
    # The galaxy uses RenderingServer cameras, rather than a root Camera3D.
    # Sample the world-anchored labels that its actual camera projects.
    var pose = {}
    for label in root.find_children("planet_name_*", "Label", true, false):
        pose[str(label.name)] = [label.global_position.x, label.global_position.y]
    assert(not pose.is_empty())
    return pose
'''

_SCRIPT = '''extends SceneTree
var frame = 0
var actions = JSON.parse_string(@ACTIONS@)
var points = JSON.parse_string(@POINTS@)
var capture_path = @CAPTURE@
var held_mode = @HELD@
var evidence_path = @EVIDENCE@
@HOVER_PATH@var origin_pose
var modal_pose
var held_moved = false
@HOVER_STATE@@OBSERVE@func key(code, down, ctrl=false):
    var event = InputEventKey.new()
    event.keycode = code
    event.pressed = down
    event.ctrl_pressed = ctrl
    Input.parse_input_event(event)
func right(down):
    var event = InputEventMouseButton.new()
    event.position = Vector2(100,100)
    event.global_position = event.position
    event.button_index = MOUSE_BUTTON_RIGHT
    event.pressed = down
    Input.parse_input_event(event)
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func click(name, down):
@HOVER_NAME@    if name != "world":
        var target = root.find_child(name, true, false)
        assert(target != null and target.is_visible_in_tree())
    var point = Vector2(points[name][0], points[name][1])
    var motion = InputEventMouseMotion.new()
    motion.position = point
    motion.global_position = point
    Input.parse_input_event(motion)
@HOVER_STOP@    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = point
    event.global_position = point
    Input.parse_input_event(event)
func _process(_delta):
    frame += 1
    if held_mode:
        var modal = root.find_child("@MODAL@",true,false)
        if frame == 30:
            assert(modal != null)
            modal.hide()
            origin_pose = camera_projection()
        if frame == 35:
            key(KEY_RIGHT,true)
            right(true)
        if frame == 50:
            held_moved = camera_projection() != origin_pose
            modal.show()
        if frame == 55: modal_pose = camera_projection()
        if frame == 60: key(KEY_PAGEDOWN,true)
        if frame == 61: key(KEY_PAGEDOWN,false)
        if frame == 70: key(KEY_HOME,true,true)
        if frame == 71: key(KEY_HOME,false,true)
        if frame == 80: key(KEY_SPACE,true)
        if frame == 81: key(KEY_SPACE,false)
        if frame == 90:
            var motion = InputEventMouseMotion.new()
            motion.position = Vector2(140,140)
            motion.relative = Vector2(40,40)
            Input.parse_input_event(motion)
        if frame == 100: click("@CLOSE@",true)
        if frame == 101: click("@CLOSE@",false)
        if frame == 130:
            var evidence = FileAccess.open(evidence_path,FileAccess.WRITE)
            assert(evidence != null)
            evidence.store_string(JSON.stringify({"held_moved":held_moved,"camera_unchanged":camera_projection() == modal_pose}))
            evidence.close()
    for index in range(actions.size()):
        if frame == 40 + index * 20: click(actions[index], true)
        if frame == 41 + index * 20: click(actions[index], false)
@FINISH@        root.get_texture().get_image().save_png(capture_path)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''

# Only for a suite that waits for a tooltip pane: an action named hover_<control> rests the pointer on that control.
_HOVER_STATE = '''var hover_target = ""
var hover_started_msec = -1
'''
_HOVER_NAME = '''    var hover_only = name.begins_with("hover_")
    if hover_only:
        hover_target = name
        if hover_started_msec < 0: hover_started_msec = Time.get_ticks_msec()
    if hover_only: name = name.substr(6)
'''
_HOVER_STOP = '''    if hover_only: return
'''
_HOVER_WAIT = '''        if hover_target != "":
            # Encyclopedia_Delay and fade use wall time, not rendered frames.
            # Keep the pointer admitted and await the pane, with a bounded timeout.
            click(hover_target, false)
            var pane = root.find_child("@PANE@",true,false)
            var visible = pane != null and pane.is_visible_in_tree() and pane.modulate.a >= 0.99
            var elapsed = Time.get_ticks_msec() - hover_started_msec
            if not visible and elapsed < 5000: return false
            var evidence = FileAccess.open(hover_evidence_path,FileAccess.WRITE)
            assert(evidence != null)
            evidence.store_string(JSON.stringify({"elapsed_msec":elapsed,"visible":visible}))
            evidence.close()
'''


def modal_input_script(directory, actions, points, *, held, camera, modal, close, hover_pane=None):
    """The driver text. `camera` is the GDScript of a camera_projection() function, `modal` the node name of the modal,
    `close` the control that closes it. It writes native.png, held.json (held mode) and hover.json (after a hover_<control>
    action, once `hover_pane` shows) into `directory`."""
    if "func camera_projection():" not in camera:
        raise ValueError("the camera observation must define camera_projection()")

    def path(name):
        return json.dumps((directory / name).as_posix())

    hover = hover_pane is not None
    values = {
        "ACTIONS": repr(json.dumps(actions)), "POINTS": repr(json.dumps(points)), "CAPTURE": path("native.png"),
        "HELD": "true" if held else "false", "EVIDENCE": path("held.json"), "OBSERVE": camera,
        "MODAL": modal, "CLOSE": close,
        "HOVER_PATH": "var hover_evidence_path = " + path("hover.json") + "\n" if hover else "",
        "HOVER_STATE": _HOVER_STATE if hover else "", "HOVER_NAME": _HOVER_NAME if hover else "",
        "HOVER_STOP": _HOVER_STOP if hover else "",
        "FINISH": "    if frame " + (">=" if hover else "==") + " (140 if held_mode else 80 + actions.size() * 20):\n"
                  + (_HOVER_WAIT.replace("@PANE@", hover_pane) if hover else ""),
    }
    return re.sub("@([A-Z_]+)@", lambda match: values[match[1]], _SCRIPT)
