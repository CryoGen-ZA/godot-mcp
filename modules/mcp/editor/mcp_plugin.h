#pragma once

#include "mcp_game.h"
#include "mcp_server.h"
#include "mcp_tools.h"

#include "editor/plugins/editor_plugin.h"

// Runs the MCP server while the editor is open and dispatches its requests to the tools.
class MCPPlugin : public EditorPlugin {
	GDSOFTCLASS(MCPPlugin, EditorPlugin);

	MCPServer server;
	Ref<MCPGame> game;
	List<Ref<MCPCall>> active;
	bool start_attempted = false;
	bool dispatching = false;
	String instance_file;

	bool enabled = true;
	int port = 0;
	int access = 0;

	static inline MCPPlugin *singleton = nullptr;

	void _read_settings();
	void _start();
	void _stop();
	void _poll();
	void _handle(const MCPServer::Request &p_request);
	void _call_tool(uint64_t p_ticket, const Variant &p_id, const Dictionary &p_params);
	void _finish(const Ref<MCPCall> &p_call);
	void _reply(uint64_t p_ticket, const Variant &p_id, const Variant &p_result);
	void _reply_error(uint64_t p_ticket, const Variant &p_id, int p_code, const String &p_message);
	static String _get_directory();
	static String _get_token();

protected:
	void _notification(int p_what);

public:
	static String get_access_name();
	static int get_server_port();

	MCPPlugin();
	~MCPPlugin();
};
