#!/usr/bin/env python3
"""Tests Apply Overrides in real headless editors, on a small project made for each test.

Uses the editor driver of run_tests.py, which gives each editor its own settings and port, so
nothing here touches your projects. GODOT_BIN chooses another editor binary.
"""

import sys
import time
from concurrent.futures import ThreadPoolExecutor

from run_tests import Editor

FILES = {
    "ref.gd": "@tool\nextends Node3D\n@export var friend: Node\n@export var friends: Array[Node]\n@export var speed := 1.0\nfunc hit() -> void:\n\tpass\n",
    # Inner <- Middle <- Outer, like a road in an area in the world.
    "inner.tscn": """[gd_scene load_steps=2 format=3 uid="uid://binnertest01"]

[ext_resource type="Script" path="res://ref.gd" id="1"]

[node name="Inner" type="Node3D"]

[node name="A" type="Node3D" parent="."]
script = ExtResource("1")

[node name="Mesh" type="MeshInstance3D" parent="A"]

[node name="B" type="Node3D" parent="."]
""",
    "middle.tscn": """[gd_scene load_steps=2 format=3 uid="uid://bmiddletest1"]

[ext_resource type="PackedScene" path="res://inner.tscn" id="1"]

[node name="Middle" type="Node3D"]

[node name="Inner" parent="." instance=ExtResource("1")]

[node name="B" parent="Inner" index="1"]
visible = false

[editable path="Inner"]
""",
    "outer.tscn": """[gd_scene load_steps=2 format=3 uid="uid://boutertest01"]

[ext_resource type="PackedScene" path="res://middle.tscn" id="1"]

[node name="Outer" type="Node3D"]

[node name="Own" type="Node3D" parent="."]

[node name="Middle" parent="." instance=ExtResource("1")]

[node name="Middle2" parent="." instance=ExtResource("1")]

[editable path="Middle"]
[editable path="Middle/Inner"]
""",
}

PLUGIN = """
var plugin = root.find_children("*", "", true, false).filter(func(n): return n.has_method("apply_overrides"))[0]
"""


class Test:
    def __init__(self, name, port):
        self.editor = Editor(name, port, project=False)
        project = self.editor.project
        project.mkdir(parents=True)
        (project / "project.godot").write_text('config_version=5\n[application]\nconfig/name="overrides"\n')
        for file, text in FILES.items():
            (project / file).write_text(text)
        self.editor.launch()
        self.editor.call("filesystem_scan")
        self.editor.call("scene_open", path="res://outer.tscn")

    def run(self, code):
        result = self.editor.call("editor_run_code", code=PLUGIN + code)
        assert not result.get("errors"), result
        return result.get("result")

    def overrides(self, node):
        return self.run(f'return plugin.get_overrides(scene.get_node("{node}"))')

    def apply(self, node, keys):
        quoted = ", ".join(f'"{key}"' for key in keys)
        return self.run(f'return plugin.apply_overrides(NodePath("{node}"), PackedStringArray([{quoted}]))')


def check(value, expected, what):
    assert value == expected, f"{what}: expected {expected!r}, got {value!r}"


def test_nested(test):
    read = test.editor.read
    test.run("""
var inner = scene.get_node("Middle/Inner")
inner.get_node("A").speed = 5.0
inner.get_node("A").add_to_group("fast", true)
inner.get_node("A/Mesh").mesh = BoxMesh.new()
inner.get_node("A/Mesh").mesh.size = Vector3(2, 3, 4)
inner.get_node("A").friend = inner.get_node("B")
inner.get_node("B").visible = true
inner.position = Vector3(7, 0, 0)
scene.get_node("Middle").position = Vector3(9, 0, 0)
var added = Node3D.new()
added.name = "Added"
added.set_script(load("res://ref.gd"))
inner.add_child(added)
inner.move_child(added, 1)
added.owner = scene
var child = Node3D.new()
child.name = "Child"
added.add_child(child)
child.owner = scene
added.friend = inner.get_node("A")
added.friends = [child, inner.get_node("B")] as Array[Node]
child.visibility_changed.connect(added.hit, CONNECT_PERSIST)
var nested = load("res://ref.tscn") if ResourceLoader.exists("res://ref.tscn") else null
""")
    found = {(o["node"], o["name"]): o for o in test.overrides("Middle")}
    check(found[("Middle/Inner/A", "speed")]["target"], "res://inner.tscn", "property target")
    check(found[("Middle/Inner/B", "visible")]["target"], "res://middle.tscn", "a scene in between that sets it wins")
    check(found[("Middle/Inner", "transform")]["target"], "res://middle.tscn", "placement of a nested instance")
    check(found[("Middle", "transform")]["placement"], True, "placement of the instance")
    check(found[("Middle/Inner/Added", "")]["kind"], "node", "added node")
    check([o["blocked"] for o in found.values() if o["blocked"]], [], "blocked")

    before = {name: read(name) for name in ("inner.tscn", "middle.tscn")}
    keys = [o["key"] for o in found.values() if not o["placement"]]
    check(test.apply("Middle", keys), "", "apply")
    outer = read("outer.tscn")
    for text in ("Added", "speed", "BoxMesh", "fast", "Child", "visible"):
        assert text not in outer, f"{text} is still in outer.tscn:\n{outer}"
    assert "Transform3D(1, 0, 0, 0, 1, 0, 0, 0, 1, 9, 0, 0)" in outer, outer
    assert 'uid="uid://boutertest01"' in outer and 'uid="uid://binnertest01"' in read("inner.tscn"), "UIDs changed"
    values = test.run("""
var out = []
for name in ["Middle", "Middle2"]:
	var inner = scene.get_node(name + "/Inner")
	var a = inner.get_node("A")
	var added = inner.get_node("Added")
	out.append([a.speed, a.is_in_group("fast"), str(a.get_node("Mesh").mesh.size), a.friend == inner.get_node("B"), inner.get_node("B").visible,
		inner.position.x, added.get_index(), added.friend == a, added.friends == [added.get_node("Child"), inner.get_node("B")],
		added.get_node("Child").visibility_changed.is_connected(added.hit), added.owner == inner])
return out
""")
    check(values, [[5.0, True, "(2.0, 3.0, 4.0)", True, True, 7.0, 1, True, True, True, True]] * 2, "values in both instances")
    check([o["name"] for o in test.overrides("Middle")], ["transform"], "what is left")

    check(test.run("return plugin.undo_apply()"), "", "undo")
    for name, text in before.items():
        check(read(name), text, f"{name} after undo")
    check(len(test.overrides("Middle")), len(found), "overrides after undo")


def test_blocked(test):
    read = test.editor.read
    test.run("""
var inner = scene.get_node("Middle/Inner")
inner.get_node("A").friend = scene.get_node("Own")
var loop = load("res://middle.tscn").instantiate(PackedScene.GEN_EDIT_STATE_INSTANCE)
loop.name = "Loop"
inner.add_child(loop)
loop.owner = scene
var wired = Node3D.new()
wired.name = "Wired"
inner.add_child(wired)
wired.owner = scene
wired.visibility_changed.connect(inner.get_node("A").hit, CONNECT_PERSIST)
""")
    found = test.overrides("Middle/Inner")
    blocked = {o["node"].split("/")[-1]: o["blocked"] for o in found}
    assert "outside" in blocked["A"] and "contain itself" in blocked["Loop"] and "signal" in blocked["Wired"], blocked
    before = {name: read(name) for name in ("inner.tscn", "middle.tscn")}
    for o in found:
        assert test.apply("Middle/Inner", [o["key"]]), f"{o} should have failed"
    for name, text in before.items():
        check(read(name), text, f"{name} after refused applies")


def test_unsaved_target(test):
    test.editor.call("scene_open", path="res://inner.tscn")
    test.editor.call("node_set", path="B", properties={"position": [1, 1, 1]})
    test.editor.call("scene_open", path="res://outer.tscn")
    test.run('scene.get_node("Middle/Inner/A").speed = 3.0')
    key = test.overrides("Middle/Inner/A")[0]["key"]
    assert "unsaved" in test.apply("Middle/Inner/A", [key]), "an unsaved target must be refused"
    test.editor.call("scene_open", path="res://inner.tscn")
    test.editor.call("scene_save")
    test.editor.call("scene_open", path="res://outer.tscn")
    check(test.apply("Middle/Inner/A", [key]), "", "apply with the target open")
    test.editor.call("scene_open", path="res://inner.tscn")
    check(test.run('return [scene.get_node("A").speed, scene.get_node("B").position.x]'), [3.0, 1.0], "the open tab")


def test_dialog(test):
    test.run("""
scene.get_node("Middle").position = Vector3(9, 0, 0)
scene.get_node("Middle/Inner/A").speed = 4.0
scene.get_node("Middle/Inner/B").visible = true
EditorInterface.edit_node(scene.get_node("Middle"))
""")
    time.sleep(1)
    test.run("""
root.find_children("*", "Button", true, false).filter(func(n): return n.text == "Apply Overrides...")[0].pressed.emit()
""")
    ok = """
var dialog = root.find_children("*", "ConfirmationDialog", true, false).filter(func(n): return n.title == "Apply Overrides")[0]
"""
    check(test.run(ok + "return dialog.get_ok_button().text"), "Apply 2", "placement starts unchecked")
    test.run(ok + "dialog.get_ok_button().pressed.emit()")
    time.sleep(1)
    check([o["name"] for o in test.overrides("Middle")], ["transform"], "what is left")
    assert "speed = 4.0" in test.editor.read("inner.tscn") and "visible" not in test.editor.read("outer.tscn")


def run_test(function, port):
    test = Test(function.__name__, port)
    try:
        function(test)
        print("ok  ", function.__name__)
        return True
    except Exception as error:
        log = (test.editor.dir / "editor.log").read_text()[-3000:]
        print(f"FAIL {function.__name__} - {error}\n{log}")
        return False
    finally:
        test.editor.close()


if __name__ == "__main__":
    tests = [test_nested, test_blocked, test_unsaved_target, test_dialog]
    with ThreadPoolExecutor(len(tests)) as pool:
        passed = list(pool.map(run_test, tests, range(6700, 6700 + len(tests))))
    sys.exit(0 if all(passed) else 1)
