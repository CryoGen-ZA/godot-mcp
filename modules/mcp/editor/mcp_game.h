#pragma once

#include "mcp_tools.h"

#include "editor/debugger/editor_debugger_plugin.h"

// The editor's end of the link to running games: sends requests, collects replies, and
// records the game's output and errors.
class MCPGame : public EditorDebuggerPlugin {
	GDSOFTCLASS(MCPGame, EditorDebuggerPlugin);

public:
	typedef std::function<void(bool p_ok, const Variant &p_payload)> Reply;

private:
	struct Pending {
		Ref<MCPCall> call;
		Reply reply;
	};

	static inline MCPGame *singleton = nullptr;
	HashMap<int, Pending> pending;
	int next_id = 1;
	String break_reason;

	void _debug_data(const String &p_message, const Array &p_data);
	void _stopped();
	void _abandon_pending(const String &p_reason);

public:
	static MCPGame *get_singleton() { return singleton; }

	virtual void setup_session(int p_idx) override;
	virtual bool capture(const String &p_message, const Array &p_data, int p_session) override;
	virtual bool has_capture(const String &p_capture) const override { return p_capture == "mcp"; }

	static ScriptEditorDebugger *get_active_debugger();
	static Dictionary get_state();
	// Sends a request on behalf of a call. Without a reply handler, the result finishes the call.
	void request(const Ref<MCPCall> &p_call, const String &p_op, const Dictionary &p_params, const Reply &p_reply = Reply());

	MCPGame() { singleton = this; }
	~MCPGame() { singleton = nullptr; }
};
