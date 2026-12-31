# Godot MCP

An MCP server and command line built into the Godot editor. Any AI agent that speaks MCP, or that can
run shell commands, can work with the editor and the running game directly.

```
Agent ── stdio ──> godot-mcp ──┐
Agent ── HTTP ─────────────────┼─> MCP server in the editor ──debugger link──> running game
Shell ── godot-mcp call … ─────┘
```

The server is a C++ engine module, compiled into the editor. See the README at the top of this repository for
building it. The commands below are run from there.

## Start

```sh
./godot-mcp start --project ~/my-game       # open a project; add --create for a new one
./godot-mcp status                          # what is open
```

The server starts with the editor, however you open it, as long as it is a build with this module. An
official Godot download doesn't have it. `godot-mcp` opens `Applications/GodotBinaries/godot` if it exists,
and otherwise the newest editor in `../godot/bin/`. Set `GODOT_BIN` to use another one.

Agents can also open the editor themselves with the `editor_start` tool.

## Connect an agent

Use the full path of `godot-mcp` if it is not on the agent's PATH. No token is needed: the bridge finds it.

**Claude Code**

```sh
claude mcp add --scope user godot -- /full/path/godot-mcp stdio
```

**Codex** (`~/.codex/config.toml`)

```toml
[mcp_servers.godot]
command = "/full/path/godot-mcp"
args = ["stdio"]
startup_timeout_sec = 20
tool_timeout_sec = 300
```

**Cursor** (`~/.cursor/mcp.json`), **Gemini CLI** (`~/.gemini/settings.json`), and most others

```json
{ "mcpServers": { "godot": { "command": "/full/path/godot-mcp", "args": ["stdio"] } } }
```

**VS Code** (`mcp.json`, via the command "MCP: Open User Configuration")

```json
{ "servers": { "godot": { "type": "stdio", "command": "/full/path/godot-mcp", "args": ["stdio"] } } }
```

**HTTP clients**: `./godot-mcp http` shows the address and the token header. The editor must be open.

**Agents without MCP** can use the shell:

```sh
godot-mcp tools                # list the tools
godot-mcp tools node_add       # one tool with its arguments
godot-mcp call node_add type=Sprite2D name=Hero 'properties={"position": [100, 50]}'
godot-mcp call game_screenshot --output shot.png
```

With several projects open, choose one with `--project DIR`, by running inside its folder, or with the
`editor_select` tool.

## Tools

74 tools in the editor, plus `editor_start`, `editor_list` and `editor_select` in the bridge.

| Group | Tools |
|---|---|
| Overview and docs | `editor_status`, `editor_screenshot`, `docs_search`, `docs_class` |
| Project | `project_settings_get`, `project_setting_set`, `input_action_list`, `input_action_set`, `input_action_remove`, `autoload_list`, `autoload_set`, `autoload_remove`, `editor_settings_get`, `editor_setting_set`, `plugin_list`, `plugin_set_enabled`, `export_list`, `export_preset_add`, `export_run` |
| Files | `file_list`, `file_search`, `file_read`, `file_write`, `file_edit`, `file_move`, `file_delete`, `folder_create`, `filesystem_scan`, `asset_reimport` |
| Scenes | `scene_new`, `scene_open`, `scene_save`, `scene_close`, `scene_reload`, `scene_tree`, `scene_undo`, `scene_redo` |
| Nodes and signals | `node_add`, `node_get`, `node_set`, `node_delete`, `node_rename`, `node_move`, `node_duplicate`, `node_set_script`, `node_set_groups`, `node_select`, `signal_list`, `signal_connect`, `signal_disconnect` |
| Resources and scripts | `resource_create`, `resource_get`, `resource_set`, `script_create`, `script_check` |
| Run and debug | `project_run`, `project_stop`, `project_status`, `output_read`, `debug_breakpoint`, `debug_control`, `debug_stack`, `debug_evaluate` |
| Running game | `game_tree`, `game_get`, `game_set`, `game_call`, `game_run_code`, `game_input`, `game_performance`, `game_screenshot` |
| Everything else | `object_get`, `object_call`, `editor_run_code` |

`object_call` and `editor_run_code` reach whatever has no tool of its own: any method of any engine or
editor object, and any GDScript.

## Safety

**With full access, a connected agent can do whatever your user account can**, because it can run code.

- Keep projects in version control. Scene and node changes can be undone with Ctrl+Z. File changes,
  project and editor settings, resource files and anything done by code can't. `file_delete` uses the trash.
- To limit agents, open Editor Settings > Network > MCP Server > Access:
  - **Full**: everything.
  - **No Code Execution**: hides the tools that run code or call methods directly. This is no sandbox, as
    an agent can still write a script and run the project.
  - **Read Only**: only tools that look at things.
- Agents can't change these settings through the settings tools. An agent with full access could still
  do it with code.
- The server listens on 127.0.0.1 only, requires a secret token from a file that only you can read, and
  refuses requests from web pages. Other programs under your user account can read that file too.
- The same settings page turns the server off or changes its port (6015, or the next free one).

For a single run: `--mcp-access=read_only`, `--mcp-access=no_code`, `--mcp-port=N`, `--mcp-disabled`.

## Good to know

- Exporting a game (`export_run`) needs Godot's export templates, except for `mode=pack`. Exported release
  games don't contain the server.
- `editor_screenshot` and `game_screenshot` need a window, so they don't work with `--headless`.
- A headless editor started by `godot-mcp start` or `editor_start` keeps running until you stop it;
  `godot-mcp status` shows its process ID.

## Tests

`python3 tests/run_tests.py` runs real editors and games on copies of a sample project, with their own
settings, and fails if any tool was never called. Two groups open windows for a few seconds; name other
groups to skip them, for example `python3 tests/run_tests.py files scenes`.
