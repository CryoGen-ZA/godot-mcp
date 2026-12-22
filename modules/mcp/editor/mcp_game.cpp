#include "mcp_game.h"

#include "../runtime/mcp_log.h"

#include "core/debugger/debugger_marshalls.h"
#include "core/debugger/remote_debugger.h"
#include "core/object/callable_mp.h"
#include "editor/debugger/editor_debugger_node.h"
#include "editor/debugger/script_editor_debugger.h"
#include "editor/editor_interface.h"

void MCPGame::setup_session(int p_idx) {
	ScriptEditorDebugger *debugger = EditorDebuggerNode::get_singleton()->get_debugger(p_idx);
	ERR_FAIL_NULL(debugger);
	const Callable on_data = callable_mp(this, &MCPGame::_debug_data);
	if (!debugger->is_connected("debug_data", on_data)) {
		debugger->connect("debug_data", on_data);
		debugger->connect("stopped", callable_mp(this, &MCPGame::_stopped));
	}
}

void MCPGame::_debug_data(const String &p_message, const Array &p_data) {
	if (p_message == "output" && p_data.size() == 2) {
		const PackedStringArray texts = p_data[0];
		const PackedInt32Array types = p_data[1];
		for (int i = 0; i < texts.size() && i < types.size(); i++) {
			MCPLogEntry entry;
			entry.source = "game";
			entry.level = types[i] == RemoteDebugger::MESSAGE_TYPE_ERROR ? "error" : "log";
			entry.message = texts[i];
			MCPLog::add(entry);
		}
	} else if (p_message == "error") {
		DebuggerMarshalls::OutputError error;
		if (!error.deserialize(p_data)) {
			return;
		}
		MCPLogEntry entry;
		entry.source = "game";
		entry.level = error.warning ? "warning" : "error";
		entry.message = error.error_descr.is_empty() ? error.error : error.error_descr;
		entry.file = error.source_file;
		entry.line = error.source_line;
		entry.function = error.source_func;
		for (const ScriptLanguage::StackInfo &info : error.callstack) {
			entry.stack.push_back(vformat("%s:%d in %s()", info.file, info.line, info.func));
		}
		MCPLog::add(entry);
	} else if (p_message == "debug_enter" && p_data.size() >= 2) {
		break_reason = p_data[1];
		if (!break_reason.is_empty() && break_reason != "Breakpoint") {
			MCPLogEntry entry;
			entry.source = "game";
			entry.level = "error";
			entry.message = "Paused: " + break_reason;
			MCPLog::add(entry);
		}
		_abandon_pending(vformat("The game paused before answering (%s). Look at it with debug_stack, then use debug_control to continue.", break_reason.is_empty() ? String("breakpoint") : break_reason));
	} else if (p_message == "debug_exit") {
		break_reason = "";
	}
}

void MCPGame::_stopped() {
	break_reason = "";
	_abandon_pending("The game stopped before answering. Read its last messages with output_read.");
}

void MCPGame::_abandon_pending(const String &p_reason) {
	HashMap<int, Pending> abandoned(pending);
	pending.clear();
	for (KeyValue<int, Pending> &kv : abandoned) {
		if (kv.value.call->finished) {
			continue;
		}
		if (kv.value.reply) {
			kv.value.reply(false, p_reason);
		} else {
			kv.value.call->fail(p_reason);
		}
	}
}

bool MCPGame::capture(const String &p_message, const Array &p_data, int p_session) {
	if (p_message != "mcp:response" || p_data.size() != 3) {
		return false;
	}
	const int id = p_data[0];
	if (!pending.has(id)) {
		return true; // The call timed out in the meantime.
	}
	const Pending entry = pending[id];
	pending.erase(id);
	if (entry.call->finished) {
		return true;
	}
	const bool ok = p_data[1];
	if (entry.reply) {
		entry.reply(ok, p_data[2]);
	} else if (ok) {
		entry.call->succeed(p_data[2]);
	} else if (p_data[2].get_type() == Variant::DICTIONARY) {
		entry.call->fail_with(p_data[2]);
	} else {
		entry.call->fail(p_data[2]);
	}
	return true;
}

ScriptEditorDebugger *MCPGame::get_active_debugger() {
	EditorDebuggerNode *node = EditorDebuggerNode::get_singleton();
	for (int i = 0; node && node->get_debugger(i); i++) {
		if (node->get_debugger(i)->is_session_active()) {
			return node->get_debugger(i);
		}
	}
	return nullptr;
}

Dictionary MCPGame::get_state() {
	Dictionary d;
	ScriptEditorDebugger *debugger = get_active_debugger();
	d["running"] = EditorInterface::get_singleton()->is_playing_scene() || debugger;
	d["connected"] = debugger != nullptr;
	if (EditorInterface::get_singleton()->is_playing_scene()) {
		d["scene"] = EditorInterface::get_singleton()->get_playing_scene();
	}
	if (debugger) {
		d["paused"] = debugger->is_breaked();
		if (debugger->is_breaked() && singleton) {
			d["pause_reason"] = singleton->break_reason;
		}
		d["errors"] = debugger->get_error_count();
		d["warnings"] = debugger->get_warning_count();
	}
	return d;
}

void MCPGame::request(const Ref<MCPCall> &p_call, const String &p_op, const Dictionary &p_params, const Reply &p_reply) {
	ScriptEditorDebugger *debugger = get_active_debugger();
	if (!debugger) {
		p_call->fail("The game is not running. Start it with project_run.");
		return;
	}
	const int id = next_id++;
	pending.insert(id, Pending{ p_call, p_reply });
	debugger->send_message("mcp:request", Array{ id, p_op, p_params });
	if (p_call->deadline == 0) {
		p_call->set_timeout(30000, "The game did not answer in time. It may be frozen; see output_read, or use project_stop.");
	}
	// Stay unfinished until the reply arrives.
	if (!p_call->poll) {
		p_call->poll = [](MCPCall &) {};
	}
}
