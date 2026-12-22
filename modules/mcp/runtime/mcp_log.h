#pragma once

#include "core/error/error_macros.h"
#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "core/string/print_string.h"
#include "core/string/ustring.h"
#include "core/templates/list.h"
#include "core/variant/array.h"
#include "core/variant/dictionary.h"
#include "core/variant/variant.h"

struct MCPLogEntry {
	uint64_t seq = 0;
	Thread::ID thread = Thread::UNASSIGNED_ID;
	String source; // "editor" or "game"
	String level; // "log", "warning" or "error"
	bool script_error = false; // A GDScript parse or runtime error, as opposed to push_error().
	String message;
	String file;
	int line = 0;
	String function;
	Array stack;

	Dictionary to_dictionary() const;
};

// Keeps recent output and errors, so that agents can read what they would see in the Output panel.
class MCPLog {
	static constexpr int CAPACITY = 5000;

	static inline Mutex mutex;
	static inline List<MCPLogEntry> entries;
	static inline uint64_t next_seq = 1;
	static inline bool installed = false;
	static inline ErrorHandlerList error_handler;
	static inline PrintHandlerList print_handler;

	static void _on_error(void *p_self, const char *p_func, const char *p_file, int p_line, const char *p_error, const char *p_explanation, bool p_editor_notify, ErrorHandlerType p_type);
	static void _on_print(void *p_self, const String &p_text, bool p_error, bool p_rich);

public:
	static void install();
	static void uninstall();
	static void add(MCPLogEntry p_entry);
	static uint64_t get_next_seq();
	static Vector<MCPLogEntry> get_since(uint64_t p_seq);
};
