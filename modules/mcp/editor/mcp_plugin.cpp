#include "mcp_plugin.h"

#include "../runtime/mcp_eval.h"
#include "../runtime/mcp_json.h"
#include "../runtime/mcp_log.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/version.h"
#include "editor/editor_log.h"
#include "editor/editor_node.h"
#include "editor/settings/editor_settings.h"

enum AccessLevel {
	ACCESS_FULL,
	ACCESS_NO_CODE,
	ACCESS_READ_ONLY,
};

static const char *INSTRUCTIONS =
		"This server controls the Godot editor that is open on the user's computer.\n"
		"- Files use res:// paths. Nodes use paths relative to the scene root; \".\" is the root itself.\n"
		"- Values are plain JSON. Math types can be written as [1, 2] or \"Vector2(1, 2)\", resources as \"res://file.tres\" or {\"_class\": \"BoxMesh\", \"size\": [1, 1, 1]}, nodes by path.\n"
		"- Scene edits happen in the open scene and can be undone; save them with scene_save. Files, settings and deletions cannot be undone.\n"
		"- To test: project_run, then output_read, game_screenshot, game_input and game_tree, and finally project_stop.\n"
		"- Use docs_class for the exact API of this engine version instead of guessing.\n"
		"- Anything without its own tool can be done with object_call or editor_run_code.";

MCPPlugin::MCPPlugin() {
	singleton = this;
	MCPLog::install();
	MCPTools::register_all();

	EDITOR_DEF_BASIC("network/mcp_server/enabled", true);
	EDITOR_DEF_BASIC("network/mcp_server/port", 6015);
	EDITOR_DEF_BASIC("network/mcp_server/access", ACCESS_FULL);
	EditorSettings::get_singleton()->add_property_hint(PropertyInfo(Variant::INT, "network/mcp_server/port", PROPERTY_HINT_RANGE, "1024,65535,1"));
	EditorSettings::get_singleton()->add_property_hint(PropertyInfo(Variant::INT, "network/mcp_server/access", PROPERTY_HINT_ENUM, "Full,No Code Execution,Read Only"));
	set_process_internal(true);
}

MCPPlugin::~MCPPlugin() {
	singleton = nullptr;
}

String MCPPlugin::get_access_name() {
	const char *names[] = { "full", "no_code", "read_only" };
	return singleton ? names[singleton->access] : "";
}

int MCPPlugin::get_server_port() {
	return singleton ? singleton->server.get_port() : 0;
}

void MCPPlugin::_read_settings() {
	enabled = EDITOR_GET("network/mcp_server/enabled");
	port = EDITOR_GET("network/mcp_server/port");
	access = CLAMP((int)EDITOR_GET("network/mcp_server/access"), 0, 2);
	for (const String &arg : OS::get_singleton()->get_cmdline_args()) {
		if (arg.begins_with("--mcp-port=")) {
			port = arg.get_slicec('=', 1).to_int();
		} else if (arg == "--mcp-access=read_only") {
			access = ACCESS_READ_ONLY;
		} else if (arg == "--mcp-access=no_code") {
			access = MAX(access, (int)ACCESS_NO_CODE);
		} else if (arg == "--mcp-disabled") {
			enabled = false;
		}
	}
}

// The same place for every project and editor version, so that the bridge can find it.
String MCPPlugin::_get_directory() {
	const String custom = OS::get_singleton()->get_environment("GODOT_MCP_HOME");
	return custom.is_empty() ? OS::get_singleton()->get_data_path().path_join("godot").path_join("mcp") : custom;
}

static bool _write_private_file(const String &p_path, const String &p_text) {
	{
		Ref<FileAccess> create = FileAccess::open(p_path, FileAccess::WRITE);
		if (create.is_null()) {
			return false;
		}
	}
#ifdef UNIX_ENABLED
	// Restrict access before the content is there.
	if (FileAccess::set_unix_permissions(p_path, FileAccess::UNIX_READ_OWNER | FileAccess::UNIX_WRITE_OWNER) != OK) {
		return false;
	}
#endif
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE);
	return file.is_valid() && file->store_string(p_text);
}

String MCPPlugin::_get_token() {
	const String path = _get_directory().path_join("token");
	if (FileAccess::exists(path)) {
		const String token = FileAccess::get_file_as_string(path).strip_edges();
		if (token.length() >= 32) {
#ifdef UNIX_ENABLED
			FileAccess::set_unix_permissions(path, FileAccess::UNIX_READ_OWNER | FileAccess::UNIX_WRITE_OWNER);
#endif
			return token;
		}
	}
	uint8_t bytes[32];
	if (OS::get_singleton()->get_entropy(bytes, 32) != OK) {
		return String();
	}
	const String token = String::hex_encode_buffer(bytes, 32);
	return _write_private_file(path, token) ? token : String();
}

void MCPPlugin::_start() {
	_read_settings();
	if (!enabled) {
		return;
	}
	const String instances = _get_directory().path_join("instances");
	DirAccess::make_dir_recursive_absolute(instances);
#ifdef UNIX_ENABLED
	FileAccess::set_unix_permissions(_get_directory(), FileAccess::UNIX_READ_OWNER | FileAccess::UNIX_WRITE_OWNER | FileAccess::UNIX_EXECUTE_OWNER);
#endif
	const String token = _get_token();
	if (token.is_empty()) {
		EditorNode::get_log()->add_message("--- MCP server not started: could not create its token file ---", EditorLog::MSG_TYPE_ERROR);
		return;
	}
	Error err = ERR_CANT_CREATE;
	for (int i = 0; i < 20 && err != OK && port + i <= 65535; i++) {
		err = server.start(port + i, token);
	}
	if (err != OK) {
		EditorNode::get_log()->add_message(vformat("--- MCP server could not start on port %d or the ports after it ---", port), EditorLog::MSG_TYPE_ERROR);
		return;
	}
	Dictionary info;
	info["pid"] = OS::get_singleton()->get_process_id();
	info["port"] = server.get_port();
	info["project_path"] = ProjectSettings::get_singleton()->get_resource_path();
	info["project_name"] = GLOBAL_GET("application/config/name");
	info["godot_version"] = GODOT_VERSION_FULL_CONFIG;
	info["access"] = get_access_name();
	instance_file = instances.path_join(itos(OS::get_singleton()->get_process_id()) + ".json");
	_write_private_file(instance_file, MCPJson::stringify(info));
	EditorNode::get_log()->add_message(vformat("--- MCP server started on port %d (%s access) ---", server.get_port(), get_access_name().replace_char('_', ' ')), EditorLog::MSG_TYPE_EDITOR);
}

void MCPPlugin::_stop() {
	if (server.get_port() == 0) {
		return;
	}
	server.stop();
	active.clear();
	DirAccess::remove_absolute(instance_file);
}

// Imports, exports and similar runs start an editor only to quit again.
static bool _is_one_shot_run() {
	for (const String &arg : OS::get_singleton()->get_cmdline_args()) {
		if (arg == "--import" || arg == "--quit" || arg == "--quit-after" || arg == "--build-solutions" || arg.begins_with("--export-")) {
			return true;
		}
	}
	return false;
}

void MCPPlugin::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_ENTER_TREE: {
			game.instantiate();
			add_debugger_plugin(game);
		} break;
		case NOTIFICATION_EXIT_TREE: {
			_stop();
			MCPEval::cancel_all();
			remove_debugger_plugin(game);
			game.unref();
		} break;
		case NOTIFICATION_INTERNAL_PROCESS: {
			if (!start_attempted) {
				if (_is_one_shot_run()) {
					set_process_internal(false);
				} else if (EditorNode::get_singleton()->is_editor_ready()) {
					start_attempted = true;
					_start();
				}
			} else {
				_poll();
			}
		} break;
		case EditorSettings::NOTIFICATION_EDITOR_SETTINGS_CHANGED: {
			if (start_attempted && EditorSettings::get_singleton()->check_changed_settings_in_group("network/mcp_server")) {
				_stop();
				_start();
			}
		} break;
	}
}

void MCPPlugin::_poll() {
	// Some editor operations run their own main loop to show progress; don't start more work inside them.
	if (dispatching) {
		return;
	}
	dispatching = true;

	MCPServer::Request request;
	while (server.take_request(request)) {
		_handle(request);
	}

	const uint64_t now = OS::get_singleton()->get_ticks_msec();
	List<Ref<MCPCall>>::Element *E = active.front();
	while (E) {
		List<Ref<MCPCall>>::Element *next = E->next();
		const Ref<MCPCall> call = E->get();
		if (!call->finished && call->poll) {
			call->poll(**call);
		}
		if (!call->finished && call->deadline && now > call->deadline) {
			call->fail(call->timeout_message);
		}
		if (call->finished) {
			active.erase(E);
			_finish(call);
		}
		E = next;
	}
	dispatching = false;
}

void MCPPlugin::_reply(uint64_t p_ticket, const Variant &p_id, const Variant &p_result) {
	server.respond(p_ticket, 200, MCPJson::stringify(Dictionary{ { "jsonrpc", "2.0" }, { "id", p_id }, { "result", p_result } }));
}

void MCPPlugin::_reply_error(uint64_t p_ticket, const Variant &p_id, int p_code, const String &p_message) {
	const Dictionary error{ { "code", p_code }, { "message", p_message } };
	server.respond(p_ticket, 200, MCPJson::stringify(Dictionary{ { "jsonrpc", "2.0" }, { "id", p_id }, { "error", error } }));
}

void MCPPlugin::_handle(const MCPServer::Request &p_request) {
	Variant message;
	String error;
	if (!MCPJson::parse(p_request.body, message, error)) {
		_reply_error(p_request.ticket, Variant(), -32700, error);
		return;
	}
	if (message.get_type() != Variant::DICTIONARY) {
		_reply_error(p_request.ticket, Variant(), -32600, "Expected a single JSON-RPC message.");
		return;
	}
	const Dictionary d = message;
	const Variant id = d.get("id", Variant());
	const String method = d.get("method", "");
	if (!d.has("id") || method.is_empty()) {
		// Notifications and replies need no answer.
		if (d.has("method") || d.has("result") || d.has("error")) {
			server.respond(p_request.ticket, 202, "");
		} else {
			_reply_error(p_request.ticket, id, -32600, "Not a JSON-RPC request.");
		}
		return;
	}
	if (d.has("params") && d["params"].get_type() != Variant::DICTIONARY) {
		_reply_error(p_request.ticket, id, -32602, "params must be an object.");
		return;
	}
	const Dictionary params = d.get("params", Dictionary());

	if (method == "initialize") {
		const Array known{ "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };
		const Variant wanted = params.get("protocolVersion", "");
		Dictionary result;
		result["protocolVersion"] = known.has(wanted) ? wanted : known[0];
		result["capabilities"] = Dictionary{ { "tools", Dictionary() } };
		result["serverInfo"] = Dictionary{ { "name", "godot" }, { "title", "Godot Engine" }, { "version", GODOT_VERSION_FULL_CONFIG } };
		result["instructions"] = INSTRUCTIONS;
		_reply(p_request.ticket, id, result);
	} else if (method == "ping") {
		_reply(p_request.ticket, id, Dictionary());
	} else if (method == "tools/list") {
		Array list;
		for (const MCPTool &tool : MCPTools::get_all()) {
			if ((access == ACCESS_READ_ONLY && tool.access != MCP_READ) || (access == ACCESS_NO_CODE && tool.access == MCP_CODE)) {
				continue;
			}
			Dictionary annotations;
			annotations["readOnlyHint"] = tool.access == MCP_READ;
			if (tool.access != MCP_READ) {
				annotations["destructiveHint"] = tool.access == MCP_CODE || tool.name.contains("delete") || tool.name.contains("remove") || tool.name.contains("write");
			}
			annotations["openWorldHint"] = tool.access == MCP_CODE;
			list.push_back(Dictionary{
					{ "name", tool.name },
					{ "description", tool.description },
					{ "inputSchema", tool.schema },
					{ "annotations", annotations },
					{ "_meta", Dictionary{ { "godot/group", tool.group } } },
			});
		}
		_reply(p_request.ticket, id, Dictionary{ { "tools", list } });
	} else if (method == "tools/call") {
		_call_tool(p_request.ticket, id, params);
	} else {
		_reply_error(p_request.ticket, id, -32601, vformat("Unknown method '%s'.", method));
	}
}

void MCPPlugin::_call_tool(uint64_t p_ticket, const Variant &p_id, const Dictionary &p_params) {
	const MCPTool *tool = MCPTools::find(p_params.get("name", ""));
	if (!tool) {
		_reply_error(p_ticket, p_id, -32602, vformat("Unknown tool '%s'.", p_params.get("name", "")));
		return;
	}
	Ref<MCPCall> call;
	call.instantiate();
	call->ticket = p_ticket;
	call->rpc_id = p_id;
	call->tool = tool;
	const Variant args = p_params.get("arguments", Dictionary());
	if (args.get_type() == Variant::DICTIONARY) {
		call->args = ((Dictionary)args).duplicate();
	}

	String error;
	if ((access == ACCESS_READ_ONLY && tool->access != MCP_READ) || (access == ACCESS_NO_CODE && tool->access == MCP_CODE)) {
		call->fail(vformat("%s is turned off: the user limited this server to '%s' access. They can change it in Editor Settings > Network > MCP Server.", tool->name, get_access_name()));
	} else if (!MCPTools::check_arguments(*tool, call->args, error)) {
		call->fail(error);
	} else {
		tool->handler(call);
		if (!call->finished && !call->poll) {
			call->fail("Internal error: the tool gave no result.");
		}
	}
	if (call->finished) {
		_finish(call);
		return;
	}
	if (call->deadline == 0) {
		call->set_timeout(60000, "The operation did not finish in time.");
	}
	active.push_back(call);
}

void MCPPlugin::_finish(const Ref<MCPCall> &p_call) {
	p_call->poll = nullptr;
	_reply(p_call->ticket, p_call->rpc_id, Dictionary{ { "content", p_call->content }, { "isError", p_call->failed } });
}
