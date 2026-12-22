#include "mcp_eval.h"

#include "mcp_json.h"
#include "mcp_log.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "scene/main/node.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"

String MCPEval::wrap(const String &p_code, int &r_line_offset) {
	const Vector<String> lines = p_code.replace("\r\n", "\n").split("\n");
	for (const String &line : lines) {
		// Already a whole script with its own entry point. Only tool scripts run in the editor;
		// adding the annotation to the first line keeps the line numbers right.
		if (line.begins_with("func run(")) {
			r_line_offset = 0;
			return p_code.contains("@tool") ? p_code : "@tool " + p_code;
		}
	}
	// GDScript does not allow mixing tabs and spaces, so indent the way the snippet does.
	String indent = "\t";
	for (const String &line : lines) {
		if (line.begins_with(" ")) {
			indent = "    ";
			break;
		}
		if (line.begins_with("\t")) {
			break;
		}
	}
	String source = "@tool\nextends RefCounted\nvar tree: SceneTree\nvar root: Window\nvar scene: Node\n@warning_ignore_start(\"unused_variable\", \"unused_parameter\", \"redundant_await\")\nfunc run():\n" + indent + "pass\n"; // Last in the function, it would be unreachable after a return.
	r_line_offset = 8;
	for (const String &line : lines) {
		source += line.strip_edges().is_empty() ? String("\n") : indent + line + "\n";
	}
	return source;
}

void MCPEval::_finish(const Variant &p_value) {
	Ref<MCPEval> self(this); // Removing the pending entry may drop the last other reference.
	pending.erase(id);

	Dictionary result;
	result["result"] = MCPJson::encode(p_value);
	Array output;
	Array errors;
	bool ok = true;
	for (const MCPLogEntry &entry : MCPLog::get_since(log_start)) {
		if (entry.thread != Thread::get_caller_id() || entry.source != "editor") {
			continue;
		}
		if (entry.level == "log") {
			output.push_back(entry.message);
			continue;
		}
		String text = entry.message;
		if (entry.script_error) {
			ok = false;
			const bool in_snippet = !entry.file.begins_with("res://");
			text += in_snippet ? vformat(" (line %d of the code)", entry.line - line_offset) : vformat(" (%s:%d)", entry.file, entry.line);
		}
		errors.push_back(entry.level + ": " + text);
	}
	if (!output.is_empty()) {
		result["output"] = output;
	}
	if (!errors.is_empty()) {
		result["errors"] = errors;
	}
	instance.unref();
	const Done callback = done;
	done = nullptr;
	if (callback) {
		callback(ok, result);
	}
}

void MCPEval::run(const String &p_code, Node *p_scene, const Done &p_done) {
	MCPLog::install();

	Ref<MCPEval> eval;
	eval.instantiate();
	eval->id = next_id++;
	eval->log_start = MCPLog::get_next_seq();
	eval->done = p_done;
	pending.insert(eval->id, eval);

	Ref<Script> script = Ref<Script>(Object::cast_to<Script>(ClassDB::instantiate("GDScript")));
	if (script.is_null()) {
		pending.erase(eval->id);
		Dictionary result;
		result["errors"] = Array{ "This engine was built without GDScript." };
		p_done(false, result);
		return;
	}
	script->set_source_code(wrap(p_code, eval->line_offset));
	if (script->reload() != OK || !script->is_script_valid()) {
		eval->_finish(Variant());
		return;
	}
	Object *obj = ClassDB::instantiate(script->get_instance_base_type());
	RefCounted *rc = Object::cast_to<RefCounted>(obj);
	if (!rc) {
		if (obj) {
			memdelete(obj);
		}
		ERR_PRINT("A script with its own run() function must extend RefCounted.");
		eval->_finish(Variant());
		return;
	}
	eval->instance = Ref<RefCounted>(rc);
	rc->set_script(script);
	SceneTree *tree = SceneTree::get_singleton();
	rc->set("tree", tree);
	Window *root = nullptr;
	if (tree) {
		root = tree->get_root();
	}
	rc->set("root", root);
	rc->set("scene", p_scene);

	Callable::CallError ce;
	const Variant value = rc->callp("run", nullptr, 0, ce);
	Object *state = value.get_validated_object();
	if (state && state->is_class("GDScriptFunctionState") && state->has_signal("completed")) {
		state->connect("completed", callable_mp(eval.ptr(), &MCPEval::_finish), CONNECT_ONE_SHOT);
		return;
	}
	eval->_finish(value);
}

void MCPEval::cancel_all() {
	pending.clear();
}
