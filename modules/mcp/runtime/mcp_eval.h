#pragma once

#include "core/object/ref_counted.h"

#include <functional>

class Node;

// Runs a snippet of GDScript and reports its return value, printed output and errors.
// Snippets may use `await`; the result is then reported once they finish.
class MCPEval : public RefCounted {
	GDSOFTCLASS(MCPEval, RefCounted);

public:
	typedef std::function<void(bool p_ok, const Dictionary &p_result)> Done;

private:
	static inline HashMap<uint64_t, Ref<MCPEval>> pending;
	static inline uint64_t next_id = 1;

	uint64_t id = 0;
	uint64_t log_start = 0;
	int line_offset = 0;
	Ref<RefCounted> instance;
	Done done;

	void _finish(const Variant &p_value);

public:
	// Turns a snippet into a complete script; r_line_offset is the number of lines put before it.
	static String wrap(const String &p_code, int &r_line_offset);
	static void run(const String &p_code, Node *p_scene, const Done &p_done);
	static void cancel_all();
};
