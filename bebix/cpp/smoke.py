"""Run from the checkout with python3 bebix/cpp/smoke.py [path/to/editor]."""

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent

DIALOG = """@tool
extends SceneTree

var dialog
var menu
var frames = 0
var building = false

func _initialize():
    call_deferred("test")

func _process(_delta):
    if building:
        frames += 1
    return false

func test():
    await create_timer(1.0).timeout
    while EditorInterface.get_resource_filesystem().is_scanning():
        await process_frame
    EditorInterface.open_scene_from_path("res://main.tscn")
    while EditorInterface.get_edited_scene_root() == null:
        await process_frame
    var runner = EditorInterface.get_edited_scene_root().get_node("Runner")
    EditorInterface.get_selection().clear()
    EditorInterface.get_selection().add_node(runner)
    EditorInterface.edit_node(runner)
    await process_frame
    await process_frame
    var base = EditorInterface.get_base_control()
    for button in base.find_children("*", "Button", true, false):
        if button.tooltip_text.begins_with("Attach a new or existing script"):
            button.pressed.emit()
            break
    await process_frame
    await process_frame
    for window in base.find_children("*", "ScriptCreateDialog", true, false):
        if window.visible:
            dialog = window
            break
    if not dialog:
        quit(1)
        return
    menu = dialog.find_children("*", "OptionButton", true, false)[0]
    if menu.text != "C++" or not menu.get_item_icon(menu.selected) or dialog.get_ok_button().disabled:
        quit(1)
        return
    dialog.cpp_class_created.connect(created)
    building = true
    dialog.get_ok_button().pressed.emit()

func created(class_name_cpp):
    var runner = EditorInterface.get_edited_scene_root().get_node("Runner")
    var fs = EditorInterface.get_resource_filesystem()
    if frames < 2 or runner.get_class() != "RunnerScript" or class_name_cpp != "RunnerScript":
        quit(1)
        return
    if runner.position.x != 5 or fs.get_file_type("res://runner.hpp") != "TextFile":
        quit(1)
        return
    print("Saved: ", EditorInterface.save_scene() == OK)
    EditorInterface.get_editor_settings().set_setting("text_editor/behavior/general/default_script_language", "GDScript")
    dialog.config("Node", "res://other", false, false)
    print("Next language: ", menu.text)
    quit()
"""

PICKER = """@tool
extends SceneTree

func _initialize():
    call_deferred("test")

func get_picker():
    return EditorInterface.get_inspector().find_children("*", "EditorScriptPicker", true, false)[0]

func test():
    await create_timer(1.0).timeout
    while EditorInterface.get_resource_filesystem().is_scanning():
        await process_frame
    EditorInterface.open_scene_from_path("res://main.tscn")
    await create_timer(0.4).timeout
    var scene = EditorInterface.get_edited_scene_root()
    var node = scene.get_node("Target")
    EditorInterface.get_selection().clear()
    EditorInterface.get_selection().add_node(node)
    EditorInterface.edit_node(node)
    await create_timer(0.3).timeout
    var base = EditorInterface.get_base_control()
    for button in get_picker().find_children("*", "Button", true, false):
        if button.text == "<empty>":
            base.force_drag({"type": "files", "files": PackedStringArray(["res://runner.hpp"])}, null)
            button.accessibility_drop()
            break
    await create_timer(0.3).timeout
    var picker = get_picker()
    var found_source = false
    for button in picker.find_children("*", "Button", true, false):
        if button.text == "runner.hpp" and button.icon:
            found_source = true
        if button.toggle_mode and button.visible:
            button.pressed.emit()
    if not found_source or scene.get_node("Target").get_class() != "RunnerScript":
        quit(1)
        return
    await process_frame
    for popup in picker.find_children("*", "PopupMenu", true, false):
        for i in popup.item_count:
            if popup.get_item_text(i) == "Clear":
                popup.id_pressed.emit(popup.get_item_id(i))
                popup.hide()
                break
    await create_timer(0.3).timeout
    print("Cleared: ", scene.get_node("Target").get_class())
    quit()
"""

DELETE = """@tool
extends SceneTree

func _initialize():
    call_deferred("test")

func cpp_button(node_name):
    for tree in EditorInterface.get_base_control().find_children("*", "Tree", true, false):
        var item = tree.get_root()
        while item:
            if item.get_text(0) == node_name:
                for index in item.get_button_count(0):
                    if item.get_button(0, index) == EditorInterface.get_editor_theme().get_icon("CppScript", "EditorIcons"):
                        return item.get_button_tooltip_text(0, index)
            item = item.get_next_in_tree()
    return ""

func test():
    await create_timer(1.0).timeout
    EditorInterface.open_scene_from_path("res://main.tscn")
    await create_timer(0.4).timeout
    var scene = EditorInterface.get_edited_scene_root()
    var runner = scene
    if runner.get_class() != "RunnerScript" or not cpp_button("Runner").ends_with("res://runner.hpp"):
        quit(1)
        return
    EditorInterface.edit_node(runner)
    runner.position = Vector2(7, 8)
    DirAccess.remove_absolute("res://runner.hpp")
    EditorInterface.get_resource_filesystem().scan()
    for frame in 1200:
        await process_frame
        if runner.get_class() == "Node2D":
            break
    await process_frame
    if not cpp_button("Runner").is_empty():
        quit(1)
        return
    if EditorInterface.get_edited_scene_root() != runner or runner.position != Vector2(7, 8):
        quit(1)
        return
    print("Detached: ", runner.get_class())
    quit()
"""

SCENE = """[gd_scene format=3]
[node name="Runner" type="RunnerScript"]
[node name="Camera" type="CameraScript" parent="."]
"""


def smoke(editor, root):
    env = os.environ | {
        "HOME": str(root),
        "LANG": "en_US.UTF-8",
        "XDG_CONFIG_HOME": str(root / ".config"),
        "XDG_DATA_HOME": str(root / ".data"),
        "XDG_CACHE_HOME": str(root / ".cache"),
    }

    def run(*args, success=True):
        result = subprocess.run(
            args, cwd=root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=240
        )
        assert (result.returncode == 0) == success, result.stdout
        return result.stdout

    (root / "project.godot").write_text('config_version=5\n[application]\nrun/main_scene="res://main.tscn"\n')
    (root / "runner.tscn").write_text('[gd_scene format=3]\n[node name="Model" type="Node2D"]\n')
    (root / "main.tscn").write_text(
        '[gd_scene format=3]\n[ext_resource type="PackedScene" path="res://runner.tscn" id="1"]\n[node name="Main" type="Node2D"]\n[node name="Runner" parent="." instance=ExtResource("1")]\nposition = Vector2(5, 0)\n[node name="Target" type="Node2D" parent="."]\n'
    )
    (root / "dialog.gd").write_text(DIALOG)
    output = run(editor, "--headless", "--editor", "--script", "res://dialog.gd")
    assert "Saved: true" in output and "Next language: GDScript" in output, output
    cache = root / ".godot/cpp"
    assert "res://.godot/cpp/game.gdextension" in (root / ".godot/extension_list.cfg").read_text()
    assert (cache / "bin/libgame.linux.so").is_file()
    assert not any((root / name).exists() for name in ("game.cpp.json", "game.gdextension", "cpp_bin"))
    assert 'type="RunnerScript"' in (root / "main.tscn").read_text()
    config = root / ".clangd"
    assert "CompilationDatabase: .godot/cpp" in config.read_text()
    database = root / ".godot/cpp/compile_commands.json"
    assert "runner.hpp" in database.read_text() and "-fno-gnu-unique" not in database.read_text()
    assert not (root / "runner.cpp").exists() and not (root / "runner.h").exists()
    config.write_text("# custom settings\n")
    (root / "picker.gd").write_text(PICKER)
    output = run(editor, "--headless", "--editor", "--script", "res://picker.gd")
    assert "Cleared: Node2D" in output and "while a signal is being emitted" not in output, output
    runner = root / "runner.hpp"
    template = runner.read_text().expandtabs(4)
    assert "namespace godot\n{\n\nclass RunnerScript : public Node2D\n{" in template
    assert "GDCLASS(RunnerScript, Node2D)" in template
    assert "protected:\n    static void _bind_methods()\n    {\n    }" in template
    assert "public:\n    void _ready() override\n    {\n    }" in template
    assert "void _process(double delta) override\n    {\n    }" in template
    assert template.rstrip().endswith("} // namespace godot")
    assert "friend " not in template
    output = run(editor, "--headless", "--quit-after", "3")
    assert "Cannot get class" not in output, output
    runner.write_text(
        "#include <godot_cpp/variant/utility_functions.hpp>\n"
        + template.replace(
            "void _process(double delta) override\n    {",
            'void _process(double delta) override\n    { rotate(delta * 10); if (get_rotation() > 0.5) UtilityFunctions::print("Rotation OK");',
        ).replace(
            "void _ready() override\n    {",
            'void _ready() override\n    { set_position(Vector2(32, 0)); if (get_position().x == 32) UtilityFunctions::print("GDExtension OK");',
        )
    )
    build = (sys.executable, HERE / "build.py", root, "--backend", "ninja")
    run(*build, "--create", "scripts/camera.cpp", "CameraScript", "Camera2D")
    assert "camera.cpp" in database.read_text()
    assert config.read_text() == "# custom settings\n"
    assert "no work to do" in run(*build)
    assert any(
        'type="RunnerScript"' in line and "instance=ExtResource" in line
        for line in (root / "main.tscn").read_text().splitlines()
    )
    output = run(editor, "--headless", "--fixed-fps", "60", "--quit-after", "10")
    assert "Rotation OK" in output, output
    (root / "main.tscn").write_text(SCENE)
    output = run(editor, "--headless", "--quit-after", "3")
    assert "GDExtension OK" in output and "Cannot get class" not in output, output
    runner.write_text("#error intentional_failure\n")
    assert "intentional_failure" in run(*build, success=False)
    retry = (*build, "--create", "runner.hpp", "RunnerScript", "Node2D")
    assert "intentional_failure" in run(*retry, success=False)
    assert runner.read_text() == "#error intentional_failure\n"
    linked = root / "linked.tscn"
    linked.write_text(
        '[gd_scene format=3]\n[node name="Runner" type="RunnerScript" groups=["persist"] instance=ExtResource("1")]\n'
    )
    (root / "delete.gd").write_text(DELETE)
    output = run(editor, "--headless", "--editor", "--script", "res://delete.gd")
    assert "Detached: Node2D" in output and "Cannot get class" not in output, output
    run(*build)
    assert "RunnerScript" not in json.loads((cache / "game.cpp.json").read_text())
    assert not runner.exists()
    assert (
        linked.read_text() == '[gd_scene format=3]\n[node name="Runner" groups=["persist"] instance=ExtResource("1")]\n'
    )
    assert (root / "main.tscn").read_text() == SCENE.replace("RunnerScript", "Node2D")
    assert "Cannot get class" not in run(editor, "--headless", "--quit-after", "3")
    run(*retry)
    assert runner.is_file()
    camera = root / "scripts/camera.cpp"
    camera.unlink()
    run(*build)
    assert "CameraScript" not in json.loads((cache / "game.cpp.json").read_text())
    assert (root / "main.tscn").read_text() == SCENE.replace("RunnerScript", "Node2D").replace(
        "CameraScript", "Camera2D"
    )
    assert camera.with_suffix(".h").is_file() and not camera.exists()
    run(*build, "--create", "scripts/camera.cpp", "CameraScript", "Camera2D", success=False)
    assert not camera.exists()
    camera.with_suffix(".h").unlink()
    run(*build, "--create", "scripts/camera.cpp", "CameraScript", "Camera2D")

    # External editors can add and move scripts without using the creation dialog.
    outside = root / "external.hpp"
    outside.write_text(template.replace("RunnerScript", "Outside"))
    run(*build, "--sync")
    assert json.loads((cache / "game.cpp.json").read_text())["Outside"] == "external.hpp"
    outside = outside.rename(root / "scripts/renamed.hpp")
    run(*build, "--sync")
    assert json.loads((cache / "game.cpp.json").read_text())["Outside"] == "scripts/renamed.hpp"
    outside.unlink()
    standalone = root / "single.cpp"
    standalone.write_text(template.replace("RunnerScript", "Solo").replace("#pragma once", ""))
    run(*build, "--sync")
    registered = json.loads((cache / "game.cpp.json").read_text())
    assert "Outside" not in registered and registered["Solo"] == "single.cpp"
    standalone.unlink()
    run(*build, "--sync")

    # Simulate a project from the previous editor, then a checkout without the manifest.
    manifest = cache / "game.cpp.json"
    classes = json.loads(manifest.read_text())
    manifest.rename(root / "game.cpp.json")
    descriptor = cache / "game.gdextension"
    descriptor.rename(root / descriptor.name)
    legacy = root / descriptor.name
    legacy.write_text(legacy.read_text().replace(".godot/cpp/bin/", "cpp_bin/"))
    (cache / "bin").rename(root / "cpp_bin")
    listing = root / ".godot/extension_list.cfg"
    listing.write_text("res://other.gdextension\nres://game.gdextension\n")
    run(*build, "--prepare")
    assert json.loads(manifest.read_text()) == classes
    assert listing.read_text() == "res://other.gdextension\nres://.godot/cpp/game.gdextension\n"
    assert (cache / "bin/libgame.linux.so").is_file() and not legacy.exists()
    manifest.unlink()
    run(*build, "--prepare")
    assert json.loads(manifest.read_text()) == classes


if __name__ == "__main__":
    editor = (
        Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else HERE.parents[1] / "bin/godot.linuxbsd.editor.x86_64.llvm"
    )
    with tempfile.TemporaryDirectory(prefix="godot cpp test ") as temp:
        smoke(editor, Path(temp))
    print("godot-cpp smoke test passed.")
