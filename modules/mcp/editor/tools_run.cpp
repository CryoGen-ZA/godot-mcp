#include "mcp_game.h"
#include "mcp_tools.h"

#include "../runtime/mcp_eval.h"
#include "../runtime/mcp_json.h"
#include "../runtime/mcp_log.h"

#include "core/config/project_settings.h"
#include "core/io/file_access.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_uid.h"
#include "core/os/os.h"
#include "editor/debugger/editor_debugger_node.h"
#include "editor/debugger/script_editor_debugger.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/run/editor_run_bar.h"
#include "editor/script/script_editor_plugin.h"

static Array _recent_problems(uint64_t p_since) {
	Array out;
	for (const MCPLogEntry &entry : MCPLog::get_since(p_since)) {
		if (entry.source == "game" && entry.level != "log" && out.size() < 20) {
			out.push_back(entry.to_dictionary());
		}
	}
	return out;
}

static void _tool_project_run(const Ref<MCPCall> &p_call) {
	EditorInterface *editor = EditorInterface::get_singleton();
	if (editor->is_playing_scene()) {
		if (!p_call->flag("restart", true)) {
			p_call->fail("The game is already running.");
			return;
		}
		editor->stop_playing_scene();
	}
	String scene;
	if (p_call->has("scene")) {
		if (p_call->text("scene") == "current") {
			Node *root = MCPTools::scene_root(p_call);
			if (!root) {
				return;
			}
			scene = root->get_scene_file_path();
			if (scene.is_empty()) {
				p_call->fail("The current scene has never been saved.");
				return;
			}
		} else if (!MCPTools::path_arg(p_call, "scene", scene)) {
			return;
		}
	} else {
		scene = ResourceUID::ensure_path(GLOBAL_GET("application/run/main_scene"));
		if (scene.is_empty()) {
			p_call->fail("The project has no main scene. Set application/run/main_scene, or give a scene.");
			return;
		}
	}
	if (!FileAccess::exists(scene)) {
		p_call->fail(vformat("The scene '%s' does not exist.", scene));
		return;
	}
	Vector<String> args;
	for (const Variant &arg : (Array)p_call->args.get("args", Array())) {
		args.push_back(arg);
	}

	const uint64_t since = MCPLog::get_next_seq();
	EditorRunBar::get_singleton()->play_custom_scene(scene, args);
	if (!editor->is_playing_scene()) {
		p_call->fail("The editor could not start the game. See output_read for the reason.");
		return;
	}
	const int64_t timeout = p_call->integer("timeout_ms", 30000);
	p_call->set_timeout(timeout, "The game process started but did not connect to the editor in time.");
	bool asked = false;
	p_call->poll = [since, asked, scene](MCPCall &r_call) mutable {
		ScriptEditorDebugger *debugger = MCPGame::get_active_debugger();
		if (!debugger) {
			if (!EditorInterface::get_singleton()->is_playing_scene()) {
				r_call.fail_with(Dictionary{ { "error", "The game stopped right after starting." }, { "problems", _recent_problems(since) }, { "output_since", since } });
			}
			return;
		}
		if (asked) {
			return;
		}
		asked = true;
		// Its first answer shows that the main loop is running and the scene is loaded.
		MCPGame::get_singleton()->request(Ref<MCPCall>(&r_call), "ping", Dictionary(), [since, scene, call = &r_call](bool p_ok, const Variant &p_payload) {
			Dictionary d = MCPGame::get_state();
			d["scene"] = scene;
			d["problems"] = _recent_problems(since);
			d["output_since"] = since;
			if (p_ok) {
				d["game"] = p_payload;
				call->succeed(d);
			} else {
				d["error"] = p_payload;
				call->fail_with(d);
			}
		});
	};
}

static void _tool_output_read(const Ref<MCPCall> &p_call) {
	const String source = p_call->text("source", "all");
	const String level = p_call->text("level", "all");
	const int limit = CLAMP(p_call->integer("limit", 100), 1, 5000);
	const String filter = p_call->text("filter").to_lower();
	Vector<MCPLogEntry> entries;
	for (const MCPLogEntry &entry : MCPLog::get_since(p_call->integer("since", 0))) {
		if (source != "all" && entry.source != source) {
			continue;
		}
		if ((level == "error" && entry.level != "error") || (level == "warning" && entry.level == "log")) {
			continue;
		}
		if (!filter.is_empty() && !entry.message.to_lower().contains(filter)) {
			continue;
		}
		entries.push_back(entry);
	}
	Array out;
	for (int i = MAX(0, entries.size() - limit); i < entries.size(); i++) {
		out.push_back(entries[i].to_dictionary());
	}
	Dictionary d{ { "entries", out }, { "next", MCPLog::get_next_seq() } };
	if (entries.size() > limit) {
		d["note"] = vformat("%d older entries were left out.", entries.size() - limit);
	}
	p_call->succeed(d);
}

static void _tool_debug_control(const Ref<MCPCall> &p_call) {
	ScriptEditorDebugger *debugger = MCPGame::get_active_debugger();
	if (!debugger) {
		p_call->fail("The game is not running.");
		return;
	}
	const String action = p_call->text("action");
	if (action == "pause") {
		if (debugger->is_breaked()) {
			p_call->fail("The game is already paused.");
			return;
		}
		debugger->debug_break();
		p_call->set_timeout(5000, "The game did not pause. It only pauses while script code is running.");
		p_call->poll = [](MCPCall &r_call) {
			ScriptEditorDebugger *current = MCPGame::get_active_debugger();
			if (!current || current->is_breaked()) {
				r_call.succeed(MCPGame::get_state());
			}
		};
		return;
	}
	if (!debugger->is_breaked()) {
		p_call->fail("The game is not paused.");
		return;
	}
	if (action == "continue") {
		debugger->debug_continue();
	} else if (action == "step_into") {
		debugger->debug_step();
	} else if (action == "step_over") {
		debugger->debug_next();
	} else {
		debugger->debug_out();
	}
	// Report where it stops next, if it stops soon.
	const uint64_t start = OS::get_singleton()->get_ticks_msec();
	bool resumed = false;
	p_call->poll = [start, resumed, action](MCPCall &r_call) mutable {
		ScriptEditorDebugger *current = MCPGame::get_active_debugger();
		if (!current) {
			r_call.succeed(MCPGame::get_state());
			return;
		}
		if (!current->is_breaked()) {
			resumed = true;
		}
		const uint64_t elapsed = OS::get_singleton()->get_ticks_msec() - start;
		if ((current->is_breaked() && (resumed || elapsed > 300)) || (resumed && elapsed > (action == "continue" ? 300 : 1000))) {
			r_call.succeed(MCPGame::get_state());
		}
	};
}

static void _forward(const Ref<MCPCall> &p_call, const String &p_op, bool p_needs_frames = false) {
	ScriptEditorDebugger *debugger = MCPGame::get_active_debugger();
	if (p_needs_frames && debugger && debugger->is_breaked()) {
		p_call->fail("The game is paused in the debugger. Use debug_control to continue first.");
		return;
	}
	Dictionary params = p_call->args.duplicate();
	params.erase("timeout_ms");
	MCPGame::get_singleton()->request(p_call, p_op, params);
}

void MCPTools::register_run_tools() {
	add("project_run", "run", MCP_EDIT, "Saves and runs the project, and waits until the game is up. Reports errors that happen during the start.",
			{ { "scene", "string", "Scene file to run, or \"current\" for the open scene. Default: the main scene." }, { "args", "string[]", "Extra command line arguments, such as \"--headless\"." }, { "restart", "boolean", "Stop a running game first. Default: true." }, { "timeout_ms", "integer", "Default: 30000." } }, _tool_project_run);

	add("project_stop", "run", MCP_EDIT, "Stops the running game.", {}, [](const Ref<MCPCall> &p_call) {
		if (!EditorInterface::get_singleton()->is_playing_scene()) {
			p_call->fail("The game is not running.");
			return;
		}
		EditorInterface::get_singleton()->stop_playing_scene();
		p_call->succeed();
	});

	add("project_status", "run", MCP_READ, "Tells whether the game is running or paused, and how many errors it reported.", {}, [](const Ref<MCPCall> &p_call) {
		p_call->succeed(MCPGame::get_state());
	});

	add("output_read", "run", MCP_READ, "Reads recent output, warnings and errors of the game and the editor.",
			{ { "source", "all|game|editor", "Default: all." }, { "level", "all|warning|error", "Lowest severity to include. Default: all." }, { "since", "integer", "Only entries from this number on: the \"next\" of an earlier call, or output_since of project_run." }, { "filter", "string", "Only messages that contain this text." }, { "limit", "integer", "Newest entries to return. Default: 100." } }, _tool_output_read);

	add("debug_breakpoint", "debug", MCP_EDIT, "Sets or removes a breakpoint.", { { "path!", "string", "Script file." }, { "line!", "integer", "Line number, starting at 1." }, { "enabled", "boolean", "false removes it. Default: true." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path)) {
					return;
				}
				Ref<Script> script = is_script_path(path) && ResourceLoader::exists(path) ? Ref<Script>(ResourceLoader::load(path)) : Ref<Script>();
				if (script.is_null()) {
					p_call->fail(vformat("'%s' is not a script.", path));
					return;
				}
				const int line = p_call->integer("line", 1);
				if (line < 1 || line > script->get_source_code().get_slice_count("\n")) {
					p_call->fail("The script does not have that line.");
					return;
				}
				// The script editor owns the breakpoints, also those of closed scripts. It listens to this
				// signal of the debugger, counts lines from 0, and informs a running game.
				ScriptEditor::get_singleton()->edit(script, line, 0, false);
				EditorDebuggerNode::get_singleton()->emit_signal("breakpoint_set_in_tree", script, line - 1, p_call->flag("enabled", true));
				List<String> breakpoints;
				ScriptEditor::get_singleton()->get_breakpoints(&breakpoints);
				Array list;
				for (const String &breakpoint : breakpoints) {
					list.push_back(breakpoint);
				}
				p_call->succeed(Dictionary{ { "breakpoints", list } });
			});

	add("debug_control", "debug", MCP_EDIT, "Pauses, continues or steps through the running game.", { { "action!", "pause|continue|step_into|step_over|step_out", "What to do." } }, _tool_debug_control);

	add("debug_stack", "debug", MCP_READ, "Shows the call stack and the variables of a frame while the game is paused at a breakpoint or error.", { { "frame", "integer", "Frame to show the variables of. 0 is the innermost. Default: 0." } },
			[](const Ref<MCPCall> &p_call) {
				ScriptEditorDebugger *debugger = MCPGame::get_active_debugger();
				if (!debugger || !debugger->is_breaked()) {
					p_call->fail("The game is not paused in the debugger.");
					return;
				}
				_forward(p_call, "stack");
			});

	add("debug_evaluate", "debug", MCP_CODE, "Evaluates an expression in a frame of the paused game, with access to its local variables and members.", { { "expression!", "string", "Expression, such as \"velocity.length()\"." }, { "frame", "integer", "Default: 0." } },
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "evaluate"); });

	add("game_tree", "game", MCP_READ, "Shows the live node tree of the running game.", { { "path", "string", "Start at this node. Paths are relative to the current scene; \"/root/...\" works too. Default: /root." }, { "depth", "integer", "Default: 6." } },
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "tree"); });

	add("game_get", "game", MCP_READ, "Reads properties of a node or singleton in the running game.",
			{ { "target!", "string", "Node path, singleton name such as \"Engine\", or \"id:<object id>\"." }, { "properties", "string[]", "Property names. Default: script variables and all that differ from their defaults." }, { "all", "boolean", "Include properties that have their default value." } },
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "get"); });

	add("game_set", "game", MCP_EDIT, "Changes properties in the running game. This does not change the project.", { { "target!", "string", "Node path, singleton name or \"id:<object id>\"." }, { "properties!", "object", "New values by name." } },
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "set"); });

	add("game_call", "game", MCP_CODE, "Calls a method of a node or singleton in the running game.", { { "target!", "string", "Node path, singleton name or \"id:<object id>\"." }, { "method!", "string", "Method name." }, { "args", "any[]", "Arguments in order." } },
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "call"); });

	add("game_run_code", "game", MCP_CODE, "Runs GDScript inside the running game and returns its result, printed output and errors. Write statements and `return` a value; `await` works. Available variables: scene (the current scene), tree, root.",
			{ { "code!", "string", "GDScript statements, or a whole script that extends RefCounted and has a run() function." }, { "timeout_ms", "integer", "How long to wait for awaited code. Default: 30000." } },
			[](const Ref<MCPCall> &p_call) {
				// A script with errors would pause the game, so check it here first.
				int offset = 0;
				const Dictionary check = check_script("", MCPEval::wrap(p_call->text("code"), offset));
				if (!(bool)check["valid"]) {
					Array errors;
					for (const Variant &item : (Array)check["errors"]) {
						const Dictionary error = item;
						errors.push_back(vformat("error: %s (line %d of the code)", error["message"], (int)error["line"] - offset));
					}
					p_call->fail_with(Dictionary{ { "errors", errors } });
					return;
				}
				p_call->set_timeout(p_call->integer("timeout_ms", 30000), "The code did not finish in time. It may still be waiting in the game.");
				_forward(p_call, "eval");
			});

	add("game_input", "game", MCP_EDIT, "Sends input to the running game as if a player did it, and returns when it has been processed. Without \"pressed\", keys and buttons are tapped (hold_ms sets for how long).",
			{ { "events!", "any[]", "In order: \"Space\", {\"type\": \"key\", \"key\": \"W\", \"hold_ms\": 500}, {\"type\": \"action\", \"action\": \"jump\"}, {\"type\": \"mouse_button\", \"button\": \"left\", \"position\": [100, 50]}, {\"type\": \"mouse_motion\", \"position\": [100, 50], \"relative\": [5, 0]}, {\"type\": \"text\", \"text\": \"hi\"}, {\"type\": \"joy_axis\", \"axis\": 0, \"value\": 1}, {\"type\": \"wait\", \"ms\": 200}." }, { "timeout_ms", "integer", "Default: 30000." } },
			[](const Ref<MCPCall> &p_call) {
				p_call->set_timeout(p_call->integer("timeout_ms", 30000), "The input was not processed in time.");
				_forward(p_call, "input", true);
			});

	add("game_performance", "game", MCP_READ, "Reads the performance monitors of the running game: frame rate, frame times, memory, draw calls, physics.", {},
			[](const Ref<MCPCall> &p_call) { _forward(p_call, "performance"); });

	add("game_screenshot", "vision", MCP_READ, "Takes a picture of the running game.", { { "max_size", "integer", "Longest side in pixels; larger pictures are shrunk. 0 keeps the original size. Default: 1280." } },
			[](const Ref<MCPCall> &p_call) {
				const Ref<MCPCall> call = p_call;
				MCPGame::get_singleton()->request(p_call, "screenshot", p_call->args, [call](bool p_ok, const Variant &p_payload) {
					if (!p_ok) {
						call->fail(p_payload);
						return;
					}
					const Dictionary d = p_payload;
					call->succeed_with_image(d["png"], vformat("Picture size %s, window size %s. Mouse positions for game_input use window coordinates.", d["image_size"], d["window_size"]));
				});
			});
}
