#include "mcp_log.h"

Dictionary MCPLogEntry::to_dictionary() const {
	Dictionary d;
	d["seq"] = seq;
	d["source"] = source;
	d["level"] = level;
	d["message"] = message;
	if (!file.is_empty()) {
		d["file"] = file;
		d["line"] = line;
	}
	if (!function.is_empty()) {
		d["function"] = function;
	}
	if (!stack.is_empty()) {
		d["stack"] = stack;
	}
	return d;
}

void MCPLog::_on_error(void *p_self, const char *p_func, const char *p_file, int p_line, const char *p_error, const char *p_explanation, bool p_editor_notify, ErrorHandlerType p_type) {
	MCPLogEntry entry;
	entry.source = "editor";
	entry.level = p_type == ERR_HANDLER_WARNING ? "warning" : "error";
	entry.script_error = p_type == ERR_HANDLER_SCRIPT;
	entry.message = String::utf8(p_explanation && p_explanation[0] ? p_explanation : p_error);
	entry.file = String::utf8(p_file);
	entry.line = p_line;
	entry.function = String::utf8(p_func);
	add(entry);
}

void MCPLog::_on_print(void *p_self, const String &p_text, bool p_error, bool p_rich) {
	MCPLogEntry entry;
	entry.source = "editor";
	entry.level = p_error ? "error" : "log";
	entry.message = p_text;
	add(entry);
}

void MCPLog::install() {
	if (installed) {
		return;
	}
	installed = true;
	error_handler.errfunc = _on_error;
	add_error_handler(&error_handler);
	print_handler.printfunc = _on_print;
	add_print_handler(&print_handler);
}

void MCPLog::uninstall() {
	if (!installed) {
		return;
	}
	installed = false;
	remove_error_handler(&error_handler);
	remove_print_handler(&print_handler);
	MutexLock lock(mutex);
	entries.clear();
}

void MCPLog::add(MCPLogEntry p_entry) {
	MutexLock lock(mutex);
	p_entry.seq = next_seq++;
	p_entry.thread = Thread::get_caller_id();
	entries.push_back(p_entry);
	if (entries.size() > CAPACITY) {
		entries.pop_front();
	}
}

uint64_t MCPLog::get_next_seq() {
	MutexLock lock(mutex);
	return next_seq;
}

Vector<MCPLogEntry> MCPLog::get_since(uint64_t p_seq) {
	MutexLock lock(mutex);
	Vector<MCPLogEntry> out;
	const List<MCPLogEntry>::Element *E = entries.back();
	while (E && E->get().seq >= p_seq) {
		out.push_back(E->get());
		E = E->prev();
	}
	out.reverse();
	return out;
}
