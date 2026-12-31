#!/usr/bin/env python3
"""End-to-end tests: real editors, real games, real protocol traffic.

Every group gets its own copy of the sample project, its own Godot configuration and its own
port, so nothing here touches the user's projects or settings, and the groups run in parallel.

  run_tests.py               all groups (vision and workflow open windows for a few seconds)
  run_tests.py GROUP ...     only some
"""

import http.client
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
BRIDGE = HERE.parent / "godot-mcp"
used_tools = set()
all_tools = set()


class ToolError(Exception):
    pass


class Editor:
    """An editor with a private project, talking MCP through the stdio bridge."""

    def __init__(self, name, port, flags=(), headless=True, project=True):
        self.port = port
        self.dir = Path(tempfile.mkdtemp(prefix=f"godot-mcp-{name}-"))
        self.project = self.dir / "project"
        self.env = dict(os.environ)
        self.env["GODOT_MCP_HOME"] = str(self.dir / "home")
        # The bridge also reads this, and would otherwise open the installed editor.
        self.env.setdefault("GODOT_BIN", str(max((HERE.parent.parent / "godot" / "bin").glob("godot.*.editor.*"), key=lambda p: p.stat().st_mtime)))
        for kind in ("CONFIG", "DATA", "CACHE"):
            self.env[f"XDG_{kind}_HOME"] = str(self.dir / kind.lower())
            (self.dir / kind.lower()).mkdir()
        self.process = None
        self.bridge = None
        self.lock = threading.Lock()
        self.next_id = 0
        if project:
            shutil.copytree(HERE / "project", self.project)
            self.launch(flags, headless)

    def launch(self, flags=(), headless=True):
        command = [self.env["GODOT_BIN"], "--editor", "--path", str(self.project), f"--mcp-port={self.port}", *flags]
        if headless:
            command.append("--headless")
        self.log = open(self.dir / "editor.log", "wb")
        self.process = subprocess.Popen(command, env=self.env, stdout=self.log, stderr=subprocess.STDOUT, start_new_session=True)
        end = time.monotonic() + 45
        while not self.info():
            assert self.process.poll() is None, "the editor quit: " + (self.dir / "editor.log").read_text()[-2000:]
            assert time.monotonic() < end, "the editor did not start its MCP server"
            time.sleep(0.1)

    def info(self):
        for file in (self.dir / "home" / "instances").glob("*.json"):
            try:
                return json.loads(file.read_text())
            except ValueError:
                pass
        return None

    @property
    def token(self):
        return (self.dir / "home" / "token").read_text()

    def rpc(self, method, params=None):
        with self.lock:
            if not self.bridge:
                self.bridge = subprocess.Popen([str(BRIDGE), "stdio"], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, cwd=self.dir)
            self.next_id += 1
            message = {"jsonrpc": "2.0", "id": self.next_id, "method": method, "params": params or {}}
            self.bridge.stdin.write(json.dumps(message).encode() + b"\n")
            self.bridge.stdin.flush()
            while True:
                line = self.bridge.stdout.readline()
                assert line, "the bridge quit"
                reply = json.loads(line)
                if reply.get("id") == self.next_id:
                    return reply

    def raw_call(self, tool, **args):
        reply = self.rpc("tools/call", {"name": tool, "arguments": args})
        assert "result" in reply, reply
        return reply["result"]

    def call(self, tool, **args):
        result = self.raw_call(tool, **args)
        text = result["content"][-1]["text"]
        if result["isError"]:
            raise ToolError(f"{tool}: {text}")
        used_tools.add(tool)
        try:
            return json.loads(text)
        except ValueError:
            return text

    def fails(self, tool, expected, **args):
        try:
            result = self.call(tool, **args)
        except ToolError as error:
            assert expected.lower() in str(error).lower(), f"wrong message, expected '{expected}': {error}"
            return str(error)
        raise AssertionError(f"{tool}({args}) should have failed but returned {result}")

    def read(self, path):
        return (self.project / path).read_text()

    def http(self, body=b"{}", method="POST", path="/mcp", **headers):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        all_headers = {"Authorization": f"Bearer {self.token}", "Content-Type": "application/json"}
        all_headers.update({k.replace("_", "-"): v for k, v in headers.items()})
        connection.request(method, path, body, {k: v for k, v in all_headers.items() if v is not None})
        response = connection.getresponse()
        data = response.read()
        connection.close()
        return response.status, data.decode()

    def close(self):
        if self.process and self.process.poll() is None:
            try:
                self.raw_call("project_stop")  # A game outlives an editor that is killed.
            except Exception:
                pass
        if self.bridge:
            self.bridge.stdin.close()
            self.bridge.wait(timeout=10)
            self.bridge.stdout.close()
        pids = [self.process.pid] if self.process else [i["pid"] for i in [self.info()] if i]
        for pid in pids:
            try:
                os.killpg(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        if self.process:
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(self.process.pid, signal.SIGKILL)
                self.process.wait()
            self.log.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def equal(actual, expected):
    assert actual == expected, f"expected {expected!r}, got {actual!r}"


def find(tree, *names):
    for name in names:
        tree = next((c for c in tree.get("children", []) if c["name"] == name), None)
        assert tree, f"no node {names}"
    return tree


# --- Groups ----------------------------------------------------------------------------------


def test_protocol(e):
    reply = e.rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
    equal(reply["result"]["protocolVersion"], "2025-06-18")
    equal(reply["result"]["serverInfo"]["name"], "godot")
    equal(e.rpc("ping")["result"], {})
    tools = e.rpc("tools/list")["result"]["tools"]
    all_tools.update(t["name"] for t in tools)
    for tool in tools:
        assert tool["description"] and tool["inputSchema"]["type"] == "object", tool
    equal(e.rpc("nonsense")["error"]["code"], -32601)
    equal(e.rpc("tools/call", {"name": "nonsense"})["error"]["code"], -32602)
    e.fails("file_read", "Missing argument 'path'")
    e.fails("file_read", "Unknown argument 'pth'", pth="x")
    e.fails("file_list", "must be of type integer", limit="many")

    # The same over plain HTTP, with details that clients depend on.
    status, body = e.http(json.dumps({"jsonrpc": "2.0", "id": 7, "method": "ping"}))
    equal((status, json.loads(body)), (200, {"jsonrpc": "2.0", "id": 7, "result": {}}))
    assert '"id":7,' in body or '"id":7}' in body, "the id must stay an integer: " + body
    status, body = e.http(json.dumps({"jsonrpc": "2.0", "id": "a-b", "method": "initialize", "params": {"protocolVersion": "1999-01-01"}}))
    equal((json.loads(body)["id"], json.loads(body)["result"]["protocolVersion"]), ("a-b", "2025-11-25"))
    equal(e.http(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"})), (202, ""))
    equal(json.loads(e.http("{oops")[1])["error"]["code"], -32700)
    equal(json.loads(e.http("[]")[1])["error"]["code"], -32600)
    equal(json.loads(e.http("{}")[1])["error"]["code"], -32600)
    equal(json.loads(e.http('{"jsonrpc":"2.0","id":1,"method":"ping","params":[]}')[1])["error"]["code"], -32602)

    # Several requests on one connection, one of them in pieces.
    connection = http.client.HTTPConnection("127.0.0.1", e.port, timeout=10)
    for i in range(3):
        connection.request("POST", "/mcp", json.dumps({"jsonrpc": "2.0", "id": i, "method": "ping"}), {"Authorization": f"Bearer {e.token}"})
        equal(json.loads(connection.getresponse().read())["id"], i)
    connection.close()
    body = json.dumps({"jsonrpc": "2.0", "id": 9, "method": "ping"})
    with socket.create_connection(("127.0.0.1", e.port), timeout=10) as s:
        s.sendall(f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{e.port}\r\nAuthorization: Bearer {e.token}\r\n".encode())
        time.sleep(0.05)
        s.sendall(f"Content-Length: {len(body)}\r\n\r\n{body[:10]}".encode())
        time.sleep(0.05)
        s.sendall(body[10:].encode())
        assert b'"id":9' in s.recv(4096)
    big = "x" * 3_000_000
    e.call("file_write", path="big.txt", content=big)
    equal((e.project / "big.txt").stat().st_size, len(big))

    # Calls answered while a slow one is still running, and unicode in both directions.
    slow = threading.Thread(target=lambda: e.http(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "editor_run_code", "arguments": {"code": "await tree.create_timer(1.5).timeout"}}})))
    slow.start()
    start = time.monotonic()
    equal(e.call("editor_run_code", code='return "žluťoučký 🐎 " + "日本"')["result"], "žluťoučký 🐎 日本")
    assert time.monotonic() - start < 1.0, "a slow call blocked another one"
    slow.join()


def test_security(e):
    ping = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"})
    equal(e.http(ping)[0], 200)
    equal(e.http(ping, Authorization=None)[0], 401)
    equal(e.http(ping, Authorization="Bearer " + "0" * 64)[0], 401)
    equal(e.http(ping, Authorization="Bearer ")[0], 401)
    equal(e.http(ping, Authorization=f"Bearer {e.token[:-1]}")[0], 401)
    equal(e.http(ping, Origin="https://example.com")[0], 403)
    equal(e.http(ping, Origin=f"http://127.0.0.1:{e.port}")[0], 403)
    equal(e.http(ping, Host="evil.example")[0], 403)
    equal(e.http(ping, Host=f"localhost:{e.port}")[0], 200)
    equal(e.http(b"", method="GET")[0], 405)
    equal(e.http(b"", method="OPTIONS", Origin="https://example.com")[0], 403)
    equal(e.http(ping, path="/")[0], 404)
    equal(e.http(None, Content_Length="999999999999")[0], 413)
    equal(e.http(None, Content_Length="-5")[0], 413)
    with socket.create_connection(("127.0.0.1", e.port), timeout=10) as s:
        s.sendall(b"GET / HTTP/1.1\r\nX: " + b"a" * 70000)
        assert b" 431 " in s.recv(200)
    equal(e.http(ping)[0], 200)

    # Only reachable from this computer.
    listening = subprocess.run(["ss", "-Hltn", f"sport = :{e.port}"], capture_output=True, text=True).stdout
    assert f"127.0.0.1:{e.port}" in listening and len(listening.splitlines()) == 1, listening
    equal(oct((e.dir / "home" / "token").stat().st_mode & 0o777), "0o600")
    equal(oct((e.dir / "home").stat().st_mode & 0o777), "0o700")

    # Tools stay inside the project, and the agent cannot raise its own access.
    for path in ("res://../secret", "/etc/passwd", "../x", "user://../../x", "res://a/../../x"):
        e.fails("file_read", "outside the project", path=path)
        e.fails("file_write", "outside the project", path=path, content="x")
    e.fails("file_write", "cannot be changed directly", path="res://.godot/x", content="x")
    e.fails("file_delete", "cannot be changed directly", path="res://")
    e.fails("file_delete", "destroy the project", path="project.godot")
    e.fails("editor_setting_set", "only be changed by the user", name="network/mcp_server/access", value=0)


def limited(level, allowed, blocked):
    def test(e):
        names = {t["name"] for t in e.rpc("tools/list")["result"]["tools"]}
        assert allowed <= names and not (blocked & names), names
        equal(e.call("editor_status")["access"], level)
        for tool in blocked:
            args = {
                "editor_run_code": {"code": "return 1"},
                "object_call": {"target": "OS", "method": "get_name"},
                "game_call": {"target": ".", "method": "get_name"},
                "game_run_code": {"code": "return 1"},
                "debug_evaluate": {"expression": "1"},
                "file_write": {"path": "x.txt", "content": "x"},
                "scene_open": {"path": "main.tscn"},
                "project_run": {},
            }[tool]
            e.fails(tool, "is turned off", **args)
        assert not (e.project / "x.txt").exists()
        if "file_write" in allowed:
            e.call("file_write", path="ok.txt", content="ok")
            equal(e.read("ok.txt"), "ok")

    return test


CODE_TOOLS = {"editor_run_code", "object_call", "game_call", "game_run_code", "debug_evaluate"}
test_no_code = limited("no_code", {"file_write", "scene_open", "file_read"}, CODE_TOOLS)
test_read_only = limited("read_only", {"file_read", "editor_status", "docs_class"}, CODE_TOOLS | {"file_write", "scene_open", "project_run"})


def test_info(e):
    status = e.call("editor_status")
    equal((status["project_name"], status["headless"], status["game"]["running"]), ("MCP Test", True, False))
    assert any(r["name"] == "CharacterBody2D.move_and_slide" for r in e.call("docs_search", query="move and slide")["results"])
    equal(e.call("docs_search", query="CharacterBody2D.move_and_slide")["results"][0]["name"], "CharacterBody2D.move_and_slide")
    node = e.call("docs_class", **{"class": "node2d"})
    assert "position: Vector2 = Vector2(0, 0)" in node["properties"] and node["inherits"].startswith("CanvasItem"), node
    member = e.call("docs_class", **{"class": "Sprite2D", "member": "add_child"})
    equal((member["class"], member["members"][0]["kind"]), ("Node", "method"))
    assert "clamp" in str(e.call("docs_class", **{"class": "@GlobalScope", "member": "clamp"}))
    e.fails("docs_class", "no class 'Nope'", **{"class": "Nope"})
    e.fails("docs_class", "no member", **{"class": "Node", "member": "nope"})

    equal(e.call("object_get", target="Engine", properties=["max_fps"])["properties"], {"max_fps": 0})
    equal(e.call("object_call", target="OS", method="get_name")["result"], "Linux")
    equal(e.call("object_call", target="Engine", method="get_version_info")["result"]["minor"], 8)
    e.fails("object_call", "Did you mean 'get_name'", target="OS", method="get_nam")
    created = e.call("object_call", target="ClassDB", method="instantiate", args=["Gradient"])["result"]
    equal(created["_class"], "Gradient")
    equal(e.call("object_call", target="id:" + created["_object_id"], method="get_point_count")["result"], 2)

    run = e.call("editor_run_code", code='var a = [1, 2]\nfor i in a:\n\tprint(i)\nreturn {"v": Vector2(1, 2.5), "n": a.size()}')
    equal(run, {"result": {"v": "Vector2(1, 2.5)", "n": 2}, "output": ["1", "2"]})
    equal(e.call("editor_run_code", code="if true:\n    return 5")["result"], 5)
    equal(e.call("editor_run_code", code="await tree.create_timer(0.1).timeout\nreturn 'later'")["result"], "later")
    e.fails("editor_run_code", "(line 2 of the code)", code="var x = 1\nreturn y")
    e.fails("editor_run_code", "(line 2 of the code)", code="var n: Node = null\nn.get_name()")
    e.fails("editor_run_code", "did not finish in time", code="await tree.create_timer(5).timeout", timeout_ms=200)
    equal(e.call("editor_run_code", code="extends RefCounted\nfunc run():\n\treturn helper()\nfunc helper():\n\treturn 3")["result"], 3)
    e.call("editor_run_code", code="push_warning('careful')")
    found = e.call("output_read", source="editor", level="warning", filter="careful")
    equal(found["entries"][0]["level"], "warning")
    equal(e.call("output_read", since=found["next"], source="editor", filter="careful")["entries"], [])
    e.fails("editor_screenshot", "headless")


def test_project(e):
    settings = e.call("project_settings_get")["settings"]
    equal(settings["display/window/size/viewport_width"], 640)
    assert e.call("project_settings_get", filter="physics_ticks")["settings"]
    equal(e.call("project_settings_get", name="application/config/name")["value"], "MCP Test")
    e.fails("project_settings_get", "no setting", name="a/b")
    equal(e.call("project_setting_set", name="display/window/size/viewport_width", value=800)["value"], 800)
    assert "window/size/viewport_width=800" in e.read("project.godot")
    e.call("project_setting_set", name="display/window/size/viewport_width", value=None)
    assert "viewport_width" not in e.read("project.godot")
    equal(e.call("project_setting_set", name="rendering/environment/defaults/default_clear_color", value="#ff0000")["value"], "Color(1, 0, 0, 1)")
    assert "note" in e.call("project_setting_set", name="my_game/lives", value=3)
    e.fails("project_setting_set", "Cannot convert", name="physics/common/physics_ticks_per_second", value="fast")

    result = e.call("input_action_set", name="jump", events=["Space", "Ctrl+J", "mouse_left", "joy_button:0", "joy_axis:0:-1"])
    equal(len(result["jump"]["events"]), 5)
    equal(len(e.call("input_action_set", name="jump", events=["W"], add=True)["jump"]["events"]), 6)
    actions = e.call("input_action_list")
    assert list(actions) == ["jump"] and "Space" in str(actions), actions
    assert "ui_accept" in e.call("input_action_list", include_builtin=True)
    assert "jump={" in e.read("project.godot")
    e.fails("input_action_set", "Unknown key", name="x", events=["Spaace"])
    e.call("input_action_remove", name="jump")
    assert "jump={" not in e.read("project.godot")
    e.fails("input_action_remove", "no input action", name="jump")

    e.call("script_create", path="state.gd", body="var lives := 3")
    e.call("autoload_set", name="GameState", path="state.gd")
    assert "state.gd" in e.call("autoload_list")["GameState"] or "uid://" in e.call("autoload_list")["GameState"]
    assert "GameState=" in e.read("project.godot")
    e.fails("autoload_set", "name of a class", name="Node", path="state.gd")
    e.fails("autoload_set", "does not exist", name="Other", path="nope.gd")
    e.call("autoload_remove", name="GameState")
    equal(e.call("autoload_list"), {})

    equal(e.call("editor_settings_get", name="interface/theme/base_color")["type"], "Color")
    equal(e.call("editor_setting_set", name="interface/theme/base_color", value="Color(0.5, 0.5, 0.5, 1)")["value"], "Color(0.5, 0.5, 0.5, 1)")

    equal([(p["id"], p["enabled"]) for p in e.call("plugin_list")], [("sample", False)])
    equal(e.call("plugin_set_enabled", id="sample", enabled=True)["enabled"], True)
    equal(e.call("plugin_list")[0]["enabled"], True)
    e.call("plugin_set_enabled", id="sample", enabled=False)
    e.fails("plugin_set_enabled", "no plugin", id="nope", enabled=True)

    assert "Linux" in e.call("export_list")["platforms"]
    e.call("export_preset_add", name="Linux build", platform="Linux", path="build/game.x86_64")
    equal(e.call("export_list")["presets"][0]["name"], "Linux build")
    e.call("folder_create", path="build")
    packed = e.call("export_run", preset="Linux build", mode="pack", path="build/game.zip")
    assert packed["size"] > 0 and (e.project / "build/game.zip").read_bytes()[:2] == b"PK", packed
    e.fails("export_run", "templates are missing", preset="Linux build")
    e.fails("export_run", "no export preset", preset="Nope")


def test_files(e):
    files = e.call("file_list")["files"]
    assert "res://main.gd" in files and "res://addons/" in files, files
    equal(e.call("file_list", pattern="*.tscn")["files"], ["res://coin.tscn", "res://main.tscn"])
    e.fails("file_list", "does not exist", path="nope")
    hits = e.call("file_search", query="func _ready", pattern="*.gd")["matches"]
    equal([(h["file"], h["line"]) for h in hits], [("res://main.gd", 11)])
    equal(len(e.call("file_search", query=r"^func \w+score", regex=True)["matches"]), 2)
    e.fails("file_search", "not valid", query="(", regex=True)
    equal(e.call("file_read", path="main.gd"), e.read("main.gd"))
    assert e.call("file_read", path="main.gd", first_line=2, line_count=2).startswith("\nsignal scored")
    e.fails("file_read", "does not exist", path="nope.gd")

    result = e.call("file_write", path="deep/er/thing.gd", content="extends Node\nvar x: int = \"a\"\n")
    equal((result["created"], result["check"]["valid"], result["check"]["errors"][0]["line"]), (True, False, 2))
    result = e.call("file_edit", path="deep/er/thing.gd", old_text='"a"', new_text="5")
    equal(result["check"]["valid"], True)
    equal(e.read("deep/er/thing.gd"), "extends Node\nvar x: int = 5\n")
    e.fails("file_edit", "was not found", path="deep/er/thing.gd", old_text="zzz", new_text="")
    e.fails("file_edit", f"occurs {e.read('main.gd').count('score')} times", path="main.gd", old_text="score", new_text="s")
    equal(e.call("file_edit", path="deep/er/thing.gd", old_text="e", new_text="e", replace_all=True)["replaced"], 3)

    created = e.call("script_create", path="enemy.gd", **{"extends": "CharacterBody2D", "class_name": "Enemy", "body": "@export var speed := 10.0"})
    equal((created["content"], created["check"]["valid"]), ("class_name Enemy\nextends CharacterBody2D\n\n@export var speed := 10.0\n", True))
    e.fails("script_create", "already exists", path="enemy.gd")
    equal(e.call("script_check", path="main.gd")["valid"], True)
    equal(e.call("script_check", source="extends Node\nfunc f():\n\tnope()")["errors"][0]["line"], 3)
    e.fails("script_check", "Give a path or source")

    made = e.call("resource_create", path="mat/red.tres", type="StandardMaterial3D", properties={"albedo_color": "red", "metallic": 0.5, "cull_mode": "Disabled"})
    equal(made["properties"]["albedo_color"], "Color(1, 0, 0, 1)")
    e.fails("resource_create", "Did you mean 'metallic'", path="b.tres", type="StandardMaterial3D", properties={"metalic": 1})
    e.fails("resource_create", "already exists", path="mat/red.tres", type="Gradient")
    e.call("resource_set", path="mat/red.tres", properties={"metallic": 0.25, "albedo_color:g": 1})
    got = e.call("resource_get", path="mat/red.tres")
    equal((got["_class"], got["properties"]["metallic"], got["properties"]["albedo_color"]), ("StandardMaterial3D", 0.25, "Color(1, 1, 0, 1)"))
    e.call("script_create", path="item.gd", **{"extends": "Resource", "class_name": "Item", "body": "@export var price := 1\n@export var tags: Array[String] = []"})
    e.call("resource_create", path="sword.tres", type="Item", properties={"price": 9, "tags": ["sharp", "old"]})
    assert "price = 9" in e.read("sword.tres") and 'Array[String](["sharp", "old"])' in e.read("sword.tres"), e.read("sword.tres")

    (e.project / "new.svg").write_text(e.read("icon.svg"))
    e.call("filesystem_scan")
    equal(e.call("resource_get", path="new.svg")["_class"], "CompressedTexture2D")
    equal(e.call("asset_reimport", paths=["new.svg"]), [{"path": "res://new.svg", "ok": True}])
    e.fails("asset_reimport", "not an imported asset", paths=["main.gd"])
    e.fails("resource_set", "imported asset", path="new.svg", properties={"resource_name": "x"})

    # Moving a scene keeps the scenes that use it working.
    e.call("scene_close")  # The editor starts with the main scene open.
    moved = e.call("file_move", **{"from": "coin.tscn", "to": "items/coin.tscn"})
    assert "res://main.tscn" in moved["updated_references"], moved
    assert "res://items/coin.tscn" in e.read("main.tscn") and "res://coin.tscn" not in e.read("main.tscn")
    e.call("file_move", **{"from": "main.tscn", "to": "start.tscn"})
    assert "start.tscn" in e.read("project.godot")
    e.call("filesystem_scan")
    equal(e.call("scene_open", path="start.tscn")["root"], "Main")
    equal(find(e.call("scene_tree")["tree"], "Coin")["scene"], "res://items/coin.tscn")
    e.fails("file_move", "open in the editor", **{"from": "start.tscn", "to": "x.tscn"})
    e.fails("file_delete", "open in the editor", path="start.tscn")
    e.fails("file_move", "already exists", **{"from": "enemy.gd", "to": "item.gd"})

    # A text edit of an open scene shows up in the editor, but never overwrites unsaved work.
    e.call("file_edit", path="start.tscn", old_text='text = "Hello"', new_text='text = "Changed"')
    equal(e.call("node_get", path="Label")["properties"]["text"], "Changed")
    e.call("node_set", path="Label", properties={"text": "Unsaved"})
    e.fails("file_edit", "unsaved changes", path="start.tscn", old_text="Changed", new_text="Lost")
    equal(e.call("node_get", path="Label")["properties"]["text"], "Unsaved")

    e.call("file_delete", path="deep")
    assert not (e.project / "deep").exists()
    assert (e.dir / "data" / "Trash" / "files" / "deep").exists(), "not in the trash"


def test_scenes(e):
    e.call("scene_close")  # The editor starts with the main scene open.
    e.fails("scene_tree", "No scene is open")
    e.fails("scene_open", "does not exist", path="nope.tscn")
    equal(e.call("scene_open", path="main.tscn")["root_type"], "Node2D")
    tree = e.call("scene_tree")["tree"]
    equal([c["name"] for c in tree["children"]], ["Background", "Coin", "Label"])
    assert "children" not in find(tree, "Coin")
    assert find(e.call("scene_tree", expand_instances=True)["tree"], "Coin", "Shape")

    added = e.call("node_add", type="Sprite2D", name="Hero", properties={"position": [10, 20], "texture": "res://icon.svg"})
    equal((added["path"], added["properties"]["position"]), ("Hero", "Vector2(10, 20)"))
    e.call("node_add", parent="Hero", type="CollisionShape2D", properties={"shape": {"_class": "CircleShape2D", "radius": 8}})
    e.fails("node_add", "not a node type", type="Resource")
    e.fails("node_add", "Did you mean 'position'", type="Node2D", properties={"positon": [1, 2]})
    equal(e.call("node_add", scene="coin.tscn", index=0)["path"], "Coin2")
    equal(e.call("scene_tree")["tree"]["children"][0]["name"], "Coin2")
    e.fails("node_add", "cannot contain itself", scene="main.tscn")

    result = e.call("node_set", path="Hero", properties={"position:x": 99, "modulate": "#ff000080", "scale": {"x": 2, "y": 3}, "texture_filter": "Nearest"})
    equal((result["properties"]["position:x"], result["properties"]["scale"], result["properties"]["texture_filter"]), (99, "Vector2(2, 3)", 1))
    e.fails("node_set", "Nothing was changed", path="Hero", properties={"rotation": 1, "nope": 2})
    assert "rotation" not in e.call("node_get", path="Hero")["properties"]
    equal(e.call("node_get", path="Hero", all=True)["properties"]["rotation"], 0)
    e.call("node_set", path="Hero/CollisionShape2D", properties={"shape:radius": 30})
    equal(e.call("scene_undo")["undone"], "Set radius on CollisionShape2D")
    equal(e.call("object_get", target="Hero/CollisionShape2D", properties=["shape:radius"])["properties"]["shape:radius"], 8)
    e.call("scene_redo")
    equal(e.call("object_get", target="Hero/CollisionShape2D", properties=["shape:radius"])["properties"]["shape:radius"], 30)
    e.fails("node_set", "instanced scene", path="Coin/Shape", properties={"visible": False})
    e.fails("node_set", "Expected Texture2D", path="Hero", properties={"texture": "res://main.gd"})
    e.call("node_set", path=".", properties={"target": "Hero", "score": 5})

    # A move and a rename keep the reference from the root script to the node.
    e.call("node_add", type="Node2D", name="World", properties={"position": [100, 0]})
    equal(e.call("node_move", path="Hero", new_parent="World")["path"], "World/Hero")
    equal(e.call("node_get", path="World/Hero")["properties"]["position"], "Vector2(-1, 20)")
    e.call("scene_undo")
    equal(e.call("node_get", path="Hero")["properties"]["position"], "Vector2(99, 20)")
    assert find(e.call("scene_tree")["tree"], "Hero", "CollisionShape2D")
    e.call("scene_redo")
    e.call("node_rename", path="World/Hero", name="Player")
    e.call("scene_save")
    text = e.read("main.tscn")
    assert 'target = NodePath("World/Player")' in text and '[node name="Player" type="Sprite2D" parent="World"' in text, text
    e.fails("node_move", "into itself", path="World", new_parent="World/Player")
    e.fails("node_rename", "already a node", path="World", name="Label")
    e.fails("node_delete", "root node cannot", path=".")
    equal(e.call("node_move", path="World", index=0)["index"], 0)

    equal(e.call("node_duplicate", path="World", name="World2")["path"], "World2")
    assert find(e.call("scene_tree")["tree"], "World2", "Player", "CollisionShape2D")
    e.call("node_delete", path="World2")
    assert not any(c["name"] == "World2" for c in e.call("scene_tree")["tree"]["children"])
    e.call("scene_undo")
    e.call("scene_save")
    assert 'parent="World2/Player"' in e.read("main.tscn"), "undoing a deletion lost the children"

    e.call("script_create", path="hero.gd", **{"extends": "Sprite2D", "body": "func hit():\n\tpass"})
    e.call("node_set_script", path="World/Player", script="hero.gd")
    e.fails("node_set_script", "extends Sprite2D", path="Label", script="hero.gd")
    e.call("node_set_script", path="World/Player", script="")
    e.call("scene_undo")
    equal(find(e.call("scene_tree")["tree"], "World", "Player")["script"], "res://hero.gd")

    equal(sorted(e.call("node_set_groups", path="Label", add=["ui", "hud"])["groups"]), ["hud", "ui"])
    equal(e.call("node_set_groups", path="Label", remove=["hud"])["groups"], ["ui"])
    e.call("node_select", paths=["Label", "World"])
    equal(sorted(e.call("editor_status")["selected_nodes"]), ["Label", "World"])

    assert "scored(points: int)" in e.call("signal_list", path=".")["signals"]
    e.call("signal_connect", path=".", signal="scored", target=".", method="_on_scored")
    e.fails("signal_connect", "already exists", path=".", signal="scored", target=".", method="_on_scored")
    e.fails("signal_connect", "no method", path=".", signal="scored", target="Label", method="nope")
    e.fails("signal_connect", "no signal", path=".", signal="nope", target=".", method="_on_scored")
    equal(len(e.call("signal_list", path=".")["connections"]), 1)
    e.call("signal_connect", path="Coin", signal="body_entered", target=".", method="add_score")
    e.call("signal_disconnect", path="Coin", signal="body_entered", target=".", method="add_score")
    e.call("scene_save")
    text = e.read("main.tscn")
    assert '[connection signal="scored" from="." to="." method="_on_scored"]' in text and "body_entered" not in text and 'groups=["ui"]' in text, text

    e.call("node_set", path="Label", properties={"text": "temporary"})
    e.fails("scene_close", "unsaved changes")
    e.fails("scene_reload", "unsaved changes")
    e.call("scene_reload", discard_unsaved=True)
    equal(e.call("node_get", path="Label")["properties"]["text"], "Hello")
    e.call("scene_close")

    equal(e.call("scene_new", path="levels/one.tscn", root_type="Node3D")["root"], "One")
    e.call("node_add", type="MeshInstance3D", name="Box", properties={"mesh": {"_class": "BoxMesh", "size": [1, 2, 3]}, "position": [0, 1, 0]})
    e.call("node_set", path="Box", properties={"mesh:material": {"_class": "StandardMaterial3D", "albedo_color": "blue"}})
    e.call("scene_save")
    assert "size = Vector3(1, 2, 3)" in e.read("levels/one.tscn") and "albedo_color = Color(0, 0, 1, 1)" in e.read("levels/one.tscn")
    e.fails("scene_new", "already exists", path="levels/one.tscn")
    e.call("scene_new", path="levels/two.tscn", inherits="levels/one.tscn")
    e.fails("node_delete", "inherited scene", path="Box")
    assert 'instance=ExtResource' in e.read("levels/two.tscn")


def test_run(e):
    e.call("input_action_set", name="jump", events=["Space"])
    e.fails("project_stop", "not running")
    e.fails("game_tree", "not running")
    started = e.call("project_run", args=["--headless"])
    equal((started["scene"], started["problems"], started["connected"]), ("res://main.tscn", [], True))
    assert any(x["message"] == "main is ready" for x in e.call("output_read", source="game")["entries"])
    equal(e.call("project_status")["running"], True)
    tree = e.call("game_tree")
    assert find(tree, "Main", "Coin", "Shape")
    equal(e.call("game_get", target=".", properties=["score"])["properties"]["score"], 0)
    equal(e.call("game_get", target="/root/Main")["properties"]["score"], 0)
    equal(e.call("game_set", target=".", properties={"score": 7})["score"], 7)
    equal(e.call("game_call", target=".", method="add_score", args=[3, 2])["result"], 13)
    e.fails("game_call", "no method", target=".", method="nope")
    equal(e.call("game_run_code", code="scene.score += 1\nawait tree.process_frame\nreturn scene.score")["result"], 14)
    e.fails("game_run_code", "line 1 of the code", code="return nope")
    e.fails("game_run_code", "line 2 of the code", code="var n: Node = null\nreturn n.get_name()")
    equal(e.call("project_status")["paused"], False)

    e.call("game_input", events=["Space", {"type": "action", "action": "jump"}, {"type": "wait", "ms": 50}, {"type": "mouse_button", "button": "left", "position": [30, 40]}])
    got = e.call("game_get", target=".", properties=["jumps", "clicks"])["properties"]
    equal((got["jumps"], got["clicks"]), (2, ["Vector2(30, 40)"]))
    # Losing the window focus must not release what the agent holds, but still works for a player.
    focus_out = "tree.notification(MainLoop.NOTIFICATION_APPLICATION_FOCUS_OUT)\nreturn [Input.is_action_pressed('jump'), Input.is_key_pressed(KEY_SPACE)]"
    e.call("game_input", events=[{"type": "key", "key": "Space", "pressed": True}])
    equal(e.call("game_run_code", code=focus_out)["result"], [True, True])
    e.call("game_input", events=[{"type": "key", "key": "Space", "pressed": False}])
    equal(e.call("game_run_code", code="return Input.is_action_pressed('jump')")["result"], False)
    player_key = "var key := InputEventKey.new()\nkey.physical_keycode = KEY_SPACE\nkey.keycode = KEY_SPACE\nkey.pressed = {}\nInput.parse_input_event(key)\nInput.flush_buffered_events()"
    for editor_focused in (True, False):  # As the editor reports it when its own window gains or loses the focus.
        e.call("editor_run_code", code=f"""var owner: EditorPlugin = root.find_children("*", "EditorPlugin", true, false)[0]
var link := EditorDebuggerPlugin.new()
owner.add_debugger_plugin(link)
link.get_sessions()[0].send_message("scene:report_window_focused", [{str(editor_focused).lower()}])
owner.remove_debugger_plugin(link)""")
        e.call("game_input", events=["Space"])
        e.call("game_run_code", code="tree.notification(MainLoop.NOTIFICATION_APPLICATION_FOCUS_IN)\n" + player_key.format("true"))
        equal(e.call("game_run_code", code=focus_out)["result"], [editor_focused, editor_focused])
        e.call("game_run_code", code=player_key.format("false"))
    e.call("game_input", events=[{"type": "joy_button", "button": 3, "pressed": True}])
    equal(e.call("game_run_code", code="return Input.is_joy_button_pressed(0, JOY_BUTTON_Y)")["result"], True)
    e.call("game_input", events=[{"type": "joy_button", "button": 3, "pressed": False}])
    e.call("game_run_code", code="tree.notification(MainLoop.NOTIFICATION_APPLICATION_FOCUS_IN)")
    e.fails("game_input", "no input action", events=[{"type": "action", "action": "fly"}])
    assert e.call("game_performance"), "no performance numbers"
    e.fails("game_screenshot", "headless")

    # Breakpoints: pause, look around, step, continue.
    line = e.read("main.gd").split("\n").index("\tvar gained := points * factor") + 1
    equal(e.call("debug_breakpoint", path="main.gd", line=line)["breakpoints"], [f"res://main.gd:{line}"])
    e.fails("game_call", "paused before answering", target=".", method="add_score", args=[2])
    stack = e.call("debug_stack")
    equal((stack["frames"][0]["function"], stack["frames"][0]["line"], stack["locals"]["points"], stack["members"]["score"]), ("add_score", line, 2, 14))
    equal(e.call("debug_evaluate", expression="points + score")["result"], 16)
    e.fails("game_input", "paused in the debugger", events=["Space"])
    equal(e.call("debug_control", action="step_over")["paused"], True)
    equal((e.call("debug_stack")["frames"][0]["line"], e.call("debug_stack")["locals"]["gained"]), (line + 1, 2))
    equal(e.call("debug_control", action="continue")["paused"], False)
    e.call("debug_breakpoint", path="main.gd", line=line, enabled=False)
    equal(e.call("game_call", target=".", method="add_score", args=[2])["result"], 18)
    e.fails("debug_stack", "not paused")
    e.fails("debug_control", "not paused", action="continue")

    # Code changes reach the running game.
    e.call("file_edit", path="main.gd", old_text="score += gained", new_text="score += gained * 100")
    end = time.monotonic() + 5
    while e.call("game_call", target=".", method="add_score", args=[0]) and time.monotonic() < end:
        before = e.call("game_get", target=".", properties=["score"])["properties"]["score"]
        if e.call("game_call", target=".", method="add_score", args=[1])["result"] == before + 100:
            break
        time.sleep(0.1)
    else:
        raise AssertionError("the running game did not pick up the changed script")

    # An error in the game's own code pauses it, and says so.
    since = e.call("output_read")["next"]
    e.call("game_run_code", code="scene.break_something.call_deferred()")
    end = time.monotonic() + 5
    while not e.call("project_status")["paused"] and time.monotonic() < end:
        time.sleep(0.05)
    status = e.call("project_status")
    assert status["paused"] and "null" in status["pause_reason"].lower(), status
    assert e.call("output_read", since=since, level="error")["entries"]
    e.call("project_stop")
    equal(e.call("project_status")["running"], False)

    e.call("script_create", path="quits.gd", body="func _ready():\n\tprint('bye')\n\tget_tree().quit()")
    e.call("scene_new", path="quits.tscn", root_type="Node")
    e.call("node_set_script", path=".", script="quits.gd")
    e.call("scene_save")
    try:
        e.call("project_run", scene="current", args=["--headless"])
    except ToolError as error:
        assert "stopped" in str(error), error
    end = time.monotonic() + 5
    while e.call("project_status")["running"] and time.monotonic() < end:
        time.sleep(0.05)
    assert any(x["message"] == "bye" for x in e.call("output_read", source="game")["entries"])


def test_vision(e):
    def png_size(result):
        import base64
        data = base64.b64decode(result["content"][0]["data"])
        equal((result["content"][0]["mimeType"], data[:8]), ("image/png", b"\x89PNG\r\n\x1a\n"))
        return int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big"), data

    e.call("scene_open", path="main.tscn")
    pictures = {}
    for target in ("editor", "2d", "3d"):
        e.call("editor_screenshot", target=target, max_size=1000)
        width, height, pictures[target] = png_size(e.raw_call("editor_screenshot", target=target, max_size=1000))
        assert 0 < max(width, height) <= 1000, (width, height)
        assert len(pictures[target]) > 2000, f"the {target} picture looks empty"
    e.call("project_run")
    e.call("game_screenshot")
    width, height, pictures["game"] = png_size(e.raw_call("game_screenshot"))
    assert width > 100 and height > 50 and len(pictures["game"]) > 500, (width, height)
    color = e.call("game_run_code", code="return root.get_texture().get_image().get_pixel(300, 200).to_html(false)")["result"]
    wanted = (0x1a, 0x4d, 0xcc)  # The background colour of the scene; rounding depends on the GPU.
    assert all(abs(a - b) <= 2 for a, b in zip(bytes.fromhex(color), wanted)), color
    e.call("project_stop")
    keep = os.environ.get("KEEP_PICTURES")
    if keep:
        for name, data in pictures.items():
            (Path(keep) / f"{name}.png").write_bytes(data)


def test_workflow(e):
    """What an agent does in practice: build a small game from nothing, play it and look at it."""
    import base64

    e.call("input_action_set", name="go_right", events=["D", "Right"])
    e.call("script_create", path="player.gd", **{"extends": "CharacterBody2D", "body": """@export var speed := 400.0


func _ready() -> void:
	print("player ready")


func _physics_process(_delta: float) -> void:
	velocity.x = Input.get_action_strength("go_right") * speed
	move_and_slide()"""})
    e.call("scene_new", path="game.tscn", root_type="Node2D")
    e.call("node_add", type="CharacterBody2D", name="Player", properties={"position": [100, 180]})
    e.call("node_add", parent="Player", type="CollisionShape2D", properties={"shape": {"_class": "RectangleShape2D", "size": [40, 40]}})
    e.call("node_add", parent="Player", type="ColorRect", name="Body", properties={"offset_left": -20, "offset_top": -20, "offset_right": 20, "offset_bottom": 20, "color": "orange"})
    e.call("node_set_script", path="Player", script="player.gd")
    e.call("node_set", path="Player", properties={"speed": 300})
    e.call("scene_save")
    e.call("project_setting_set", name="application/run/main_scene", value="res://game.tscn")
    equal(e.call("project_run")["problems"], [])
    assert any(x["message"] == "player ready" for x in e.call("output_read", source="game")["entries"])
    e.call("game_input", events=[{"type": "key", "key": "D", "pressed": True}, {"type": "wait", "ms": 500}, {"type": "key", "key": "D", "pressed": False}])
    x = e.call("game_run_code", code="return scene.get_node('Player').position.x")["result"]
    assert 200 < x < 330, f"half a second at speed 300 should move 150 pixels from 100, but x is {x}"
    picture = base64.b64decode(e.raw_call("game_screenshot")["content"][0]["data"])
    if os.environ.get("KEEP_PICTURES"):
        (Path(os.environ["KEEP_PICTURES"]) / "workflow.png").write_bytes(picture)
        shot = e.raw_call("editor_screenshot", max_size=1400)
        (Path(os.environ["KEEP_PICTURES"]) / "workflow-editor.png").write_bytes(base64.b64decode(shot["content"][0]["data"]))
    e.call("project_stop")
    equal(e.call("output_read", level="warning")["entries"], [])  # Warnings and errors.


def test_bridge(e):
    """The bridge on its own: no editor yet, creating a project, several projects, the command line."""

    def cli(*args, ok=True, **kwargs):
        result = subprocess.run([str(BRIDGE), *args], env=e.env, cwd=e.dir, capture_output=True, text=True, timeout=60, **kwargs)
        assert (result.returncode == 0) == ok, result
        return result.stdout if ok else result.stderr

    reply = e.rpc("initialize", {"protocolVersion": "2025-11-25"})
    equal(reply["result"]["protocolVersion"], "2025-11-25")
    offline = {t["name"] for t in e.rpc("tools/list")["result"]["tools"]}  # Complete, although nothing is open yet.
    e.fails("editor_status", "not running")
    assert "not running" in cli("tools", ok=False)
    cli("status", ok=False)
    e.fails("editor_start", "no Godot project", project=str(e.dir / "one"))
    pids = []
    try:
        started = e.call("editor_start", project=str(e.dir / "one"), create=True, name='A "new" game', headless=True)
        equal(started["started"], True)
        equal(e.call("editor_status")["project_name"], 'A "new" game')
        equal({t["name"] for t in e.rpc("tools/list")["result"]["tools"]}, offline)
        assert len(offline) > 60, offline
        equal(e.call("editor_start", project=str(e.dir / "one"))["started"], False)
        assert "Started" in cli("start", str(e.dir / "two"), "--create", "--headless")
        pids = [x["pid"] for x in e.call("editor_list")["editors"]]
        equal(len(pids), 2)
        assert "Several projects are open" in cli("call", "editor_status", ok=False)
        equal(json.loads(cli("call", "editor_status", "--project", str(e.dir / "two")))["project_name"], "two")
        equal(e.call("editor_status")["project_name"], 'A "new" game')
        e.call("editor_select", project=str(e.dir / "two"))
        equal(e.call("editor_status")["project_name"], "two")

        cli("call", "file_write", "path=a.txt", "content=hi there", "--project", str(e.dir / "two"))
        equal((e.dir / "two" / "a.txt").read_text(), "hi there")
        cli("call", "file_write", "--project", str(e.dir / "two"), "--json", "-", input='{"path": "b.txt", "content": "from stdin"}')
        equal((e.dir / "two" / "b.txt").read_text(), "from stdin")
        assert "does not exist" in cli("call", "file_read", "path=zzz", "--project", str(e.dir / "two"), ok=False)
        assert "(required)" in cli("tools", "file_read", "--project", str(e.dir / "two"))
        assert "Bearer" in cli("http", "--project", str(e.dir / "two"))
    finally:
        for pid in pids or [x["pid"] for x in e.call("editor_list")["editors"]]:
            os.kill(pid, signal.SIGTERM)


GROUPS = {
    # name: (test, port, editor flags, headless, start an editor)
    "protocol": (test_protocol, 6120, (), True, True),
    "security": (test_security, 6140, (), True, True),
    "no_code": (test_no_code, 6160, ("--mcp-access=no_code",), True, True),
    "read_only": (test_read_only, 6180, ("--mcp-access=read_only",), True, True),
    "info": (test_info, 6200, (), True, True),
    "project": (test_project, 6220, (), True, True),
    "files": (test_files, 6240, (), True, True),
    "scenes": (test_scenes, 6260, (), True, True),
    "run": (test_run, 6280, (), True, True),
    "vision": (test_vision, 6300, (), False, True),
    "workflow": (test_workflow, 6310, (), False, True),
    "bridge": (test_bridge, 6320, (), True, False),
}


def run_group(name):
    test, port, flags, headless, project = GROUPS[name]
    start = time.monotonic()
    editor = None
    try:
        editor = Editor(name, port, flags, headless, project)
        test(editor)
        return name, None, time.monotonic() - start
    except Exception:
        error = traceback.format_exc()
        if editor and (editor.dir / "editor.log").exists():
            error += "\n--- editor log ---\n" + (editor.dir / "editor.log").read_text(errors="replace")[-3000:]
        return name, error, time.monotonic() - start
    finally:
        if editor:
            editor.close()


def main():
    names = sys.argv[1:] or list(GROUPS)
    failed = 0
    with ThreadPoolExecutor(max_workers=4) as pool:
        for name, error, seconds in pool.map(run_group, names):
            print(f"{'FAIL' if error else 'ok':<5} {name}  ({seconds:.1f} s)", flush=True)
            if error:
                failed += 1
                print(error)
    if not sys.argv[1:]:
        missing = all_tools - used_tools
        if missing:
            failed += 1
            print(f"FAIL  tools without a successful call: {', '.join(sorted(missing))}")
        else:
            print(f"ok    all {len(all_tools)} tools were called successfully")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
