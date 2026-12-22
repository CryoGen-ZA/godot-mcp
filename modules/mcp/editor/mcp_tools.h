#pragma once

#include "core/object/ref_counted.h"
#include "core/variant/array.h"
#include "core/variant/dictionary.h"

#include <functional>
#include <initializer_list>

class Node;
class MCPCall;

enum MCPAccess {
	MCP_READ, // Only looks at things.
	MCP_EDIT, // Changes the project or runs it.
	MCP_CODE, // Can execute arbitrary code or engine methods.
};

struct MCPParam {
	const char *name; // A trailing "!" marks it as required.
	const char *type; // A JSON type, "any", "string[]", "object[]", "any[]", or choices: "a|b|c".
	const char *description;
};

struct MCPTool {
	typedef void (*Handler)(const Ref<MCPCall> &p_call);

	String name;
	String group;
	String description;
	MCPAccess access = MCP_READ;
	Dictionary schema;
	Handler handler = nullptr;
};

// One running tool call. Handlers finish it right away, or set `poll` to finish it later.
class MCPCall : public RefCounted {
	GDSOFTCLASS(MCPCall, RefCounted);

public:
	uint64_t ticket = 0;
	Variant rpc_id;
	const MCPTool *tool = nullptr;
	Dictionary args;
	uint64_t deadline = 0;
	String timeout_message;
	std::function<void(MCPCall &)> poll; // Called every frame until the call is finished.

	bool finished = false;
	bool failed = false;
	Array content;

	void succeed(const Variant &p_result = "ok");
	void fail(const String &p_message);
	void fail_with(const Dictionary &p_result);
	void succeed_with_image(const Vector<uint8_t> &p_png, const String &p_caption);

	bool has(const char *p_name) const { return args.has(p_name) && args[p_name].get_type() != Variant::NIL; }
	String text(const char *p_name, const String &p_default = String()) const { return has(p_name) ? String(args[p_name]) : p_default; }
	int64_t integer(const char *p_name, int64_t p_default) const { return has(p_name) ? (int64_t)args[p_name] : p_default; }
	bool flag(const char *p_name, bool p_default) const { return has(p_name) ? (bool)args[p_name] : p_default; }
	void set_timeout(int64_t p_msec, const String &p_message);
};

namespace MCPTools {

const Vector<MCPTool> &get_all();
const MCPTool *find(const String &p_name);
// Checks arguments against the schema and tidies up common mistakes, such as JSON sent as text.
bool check_arguments(const MCPTool &p_tool, Dictionary &r_args, String &r_error);

void add(const char *p_name, const char *p_group, MCPAccess p_access, const char *p_description, std::initializer_list<MCPParam> p_params, MCPTool::Handler p_handler);
void register_project_tools();
void register_file_tools();
void register_scene_tools();
void register_node_tools();
void register_run_tools();
void register_info_tools();
void register_all();

// Helpers shared by the tools. Those with an MCPCall fail the call and return nothing on error.
Node *scene_root(const Ref<MCPCall> &p_call);
Node *node_arg(const Ref<MCPCall> &p_call, const char *p_name);
bool normalize_path(const String &p_path, String &r_path, String &r_error);
bool path_arg(const Ref<MCPCall> &p_call, const char *p_name, String &r_path, bool p_writing = false);
Dictionary check_script(const String &p_path, const String &p_source);
bool is_script_path(const String &p_path);
Dictionary scene_state();
bool is_scene_unsaved();

} // namespace MCPTools
