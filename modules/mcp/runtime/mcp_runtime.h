#pragma once

#include "core/input/input_event.h"
#include "core/object/ref_counted.h"

class Node;

// The part that runs inside the game. It answers "mcp:request" messages that the editor
// sends over the existing debugger connection; it never opens a port itself.
class MCPRuntime : public RefCounted {
	GDSOFTCLASS(MCPRuntime, RefCounted);

	struct InputStep {
		int request = 0;
		Ref<InputEvent> event;
		uint64_t wait_ms = 0;
		int wait_frames = 0;
		bool last = false;
	};

	static inline Ref<MCPRuntime> singleton;

	List<InputStep> steps;
	uint64_t wait_until = 0;
	int frames_left = 0;
	bool connected = false;
	HashSet<String> held; // Keys and buttons that the agent has pressed and not released yet.
	bool holding = false;
	bool embedder_focused = false; // What the editor last reported.

	static void _reply(int p_id, bool p_ok, const Variant &p_payload);
	static Node *_get_scene();
	void _run_request(int p_id, const String &p_op, const Dictionary &p_params);
	void _handle(int p_id, const String &p_op, const Dictionary &p_params);
	void _queue_input(int p_id, const Array &p_events);
	void _process_input();
	void _send_event(const Ref<InputEvent> &p_event);
	void _update_holding();
	static Error _parse_scene_message(void *p_user, const String &p_msg, const Array &p_args, bool &r_captured);
	static void _set_embedder_focused(bool p_focused);
	static Dictionary _get_stack(int p_frame);
	static bool _evaluate(const String &p_expression, int p_frame, Variant &r_result);

public:
	static Error parse_message(void *p_user, const String &p_msg, const Array &p_args, bool &r_captured);
	static void initialize();
	static void deinitialize();
};
