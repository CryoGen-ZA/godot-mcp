#include "mcp_tools.h"

#include "../runtime/mcp_json.h"

#include "core/config/project_settings.h"
#include "core/io/resource_uid.h"
#include "core/object/editor_language.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/core_bind.h"
#include "editor/editor_data.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "scene/main/node.h"

static Vector<MCPTool> tools;

static String _join(const Array &p_items) {
	String text;
	for (const Variant &item : p_items) {
		text += (text.is_empty() ? "" : ", ") + String(item);
	}
	return text;
}

void MCPCall::succeed(const Variant &p_result) {
	const String result = p_result.get_type() == Variant::STRING ? String(p_result) : MCPJson::stringify(p_result);
	content.push_back(Dictionary{ { "type", "text" }, { "text", result } });
	finished = true;
}

void MCPCall::fail(const String &p_message) {
	if (finished) {
		return;
	}
	succeed(p_message);
	failed = true;
}

void MCPCall::fail_with(const Dictionary &p_result) {
	succeed(p_result);
	failed = true;
}

void MCPCall::succeed_with_image(const Vector<uint8_t> &p_png, const String &p_caption) {
	content.push_back(Dictionary{ { "type", "image" }, { "data", CoreBind::Marshalls::get_singleton()->raw_to_base64(p_png) }, { "mimeType", "image/png" } });
	succeed(p_caption);
}

void MCPCall::set_timeout(int64_t p_msec, const String &p_message) {
	deadline = OS::get_singleton()->get_ticks_msec() + p_msec;
	timeout_message = p_message;
}

const Vector<MCPTool> &MCPTools::get_all() {
	return tools;
}

const MCPTool *MCPTools::find(const String &p_name) {
	for (const MCPTool &tool : tools) {
		if (tool.name == p_name) {
			return &tool;
		}
	}
	return nullptr;
}

void MCPTools::add(const char *p_name, const char *p_group, MCPAccess p_access, const char *p_description, std::initializer_list<MCPParam> p_params, MCPTool::Handler p_handler) {
	MCPTool tool;
	tool.name = p_name;
	tool.group = p_group;
	tool.access = p_access;
	tool.description = String::utf8(p_description);
	tool.handler = p_handler;

	Dictionary properties;
	Array required;
	for (const MCPParam &param : p_params) {
		String name = param.name;
		if (name.ends_with("!")) {
			name = name.trim_suffix("!");
			required.push_back(name);
		}
		const String type = param.type;
		Dictionary property;
		if (type.contains_char('|')) {
			property["type"] = "string";
			Array choices;
			for (const String &choice : type.split("|")) {
				choices.push_back(choice);
			}
			property["enum"] = choices;
		} else if (type.ends_with("[]")) {
			property["type"] = "array";
			const String element = type.trim_suffix("[]");
			property["items"] = element == "any" ? Dictionary() : Dictionary{ { "type", element } };
		} else if (type != "any") {
			property["type"] = type;
		}
		property["description"] = String::utf8(param.description);
		properties[name] = property;
	}
	tool.schema["type"] = "object";
	tool.schema["properties"] = properties;
	if (!required.is_empty()) {
		tool.schema["required"] = required;
	}
	tools.push_back(tool);
}

void MCPTools::register_all() {
	if (!tools.is_empty()) {
		return;
	}
	register_info_tools();
	register_project_tools();
	register_file_tools();
	register_scene_tools();
	register_node_tools();
	register_run_tools();
}

bool MCPTools::check_arguments(const MCPTool &p_tool, Dictionary &r_args, String &r_error) {
	const Dictionary properties = p_tool.schema["properties"];
	const Array names = r_args.keys();
	for (const Variant &name : names) {
		if (!properties.has(name)) {
			r_error = vformat("Unknown argument '%s'. %s accepts: %s.", name, p_tool.name, properties.is_empty() ? String("no arguments") : _join(properties.keys()));
			return false;
		}
		Variant value = r_args[name];
		if (value.get_type() == Variant::NIL) {
			continue;
		}
		const Dictionary property = properties[name];
		const String type = property.get("type", "");
		if (value.get_type() == Variant::STRING && type != "string" && !type.is_empty()) {
			Variant parsed;
			String ignored;
			if (MCPJson::parse(value, parsed, ignored)) {
				value = parsed;
			}
		}
		bool ok = true;
		if (type == "string") {
			ok = value.get_type() == Variant::STRING || value.is_num() || value.get_type() == Variant::BOOL;
			value = ok ? Variant(String(value)) : value;
		} else if (type == "integer" || type == "number") {
			ok = value.is_num();
		} else if (type == "boolean") {
			ok = value.get_type() == Variant::BOOL;
		} else if (type == "object") {
			ok = value.get_type() == Variant::DICTIONARY;
		} else if (type == "array") {
			if (value.get_type() != Variant::ARRAY) {
				value = Array{ value };
			}
		}
		if (!ok) {
			r_error = vformat("Argument '%s' must be of type %s.", name, type);
			return false;
		}
		if (property.has("enum") && !((Array)property["enum"]).has(value)) {
			r_error = vformat("Argument '%s' must be one of: %s.", name, _join(property["enum"]));
			return false;
		}
		r_args[name] = value;
	}
	const Array required = p_tool.schema.get("required", Array());
	for (const Variant &name : required) {
		if (!r_args.has(name)) {
			r_error = vformat("Missing argument '%s': %s", name, ((Dictionary)properties[name])["description"]);
			return false;
		}
	}
	return true;
}

Node *MCPTools::scene_root(const Ref<MCPCall> &p_call) {
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (!root) {
		p_call->fail("No scene is open. Use scene_open or scene_new first.");
	}
	return root;
}

Node *MCPTools::node_arg(const Ref<MCPCall> &p_call, const char *p_name) {
	Node *root = scene_root(p_call);
	if (!root) {
		return nullptr;
	}
	String error;
	Node *node = MCPJson::find_node(p_call->text(p_name, "."), root, error);
	if (node && node != root && !root->is_ancestor_of(node)) {
		error = vformat("'%s' is not part of the edited scene.", p_call->text(p_name));
		node = nullptr;
	}
	if (!node) {
		p_call->fail(error);
	}
	return node;
}

bool MCPTools::normalize_path(const String &p_path, String &r_path, String &r_error) {
	String path = p_path.strip_edges();
	if (path.begins_with("uid://")) {
		path = ResourceUID::ensure_path(path);
	}
	if (path.is_absolute_path() && !path.begins_with("res://") && !path.begins_with("user://")) {
		path = ProjectSettings::get_singleton()->localize_path(path);
	} else if (!path.begins_with("res://") && !path.begins_with("user://")) {
		path = "res://" + path;
	}
	const String prefix = path.begins_with("user://") ? "user://" : "res://";
	const String rest = path.trim_prefix(prefix).simplify_path().trim_prefix("/");
	if (!path.begins_with(prefix) || rest == ".." || rest.begins_with("../")) {
		r_error = vformat("'%s' is outside the project. Use paths that start with res:// or user://.", p_path);
		return false;
	}
	r_path = prefix + (rest == "." ? String() : rest);
	return true;
}

bool MCPTools::path_arg(const Ref<MCPCall> &p_call, const char *p_name, String &r_path, bool p_writing) {
	String error;
	if (!normalize_path(p_call->text(p_name, "res://"), r_path, error)) {
		p_call->fail(error);
		return false;
	}
	if (p_writing && (r_path == "res://" || r_path == "user://" || r_path == "res://.godot" || r_path.begins_with("res://.godot/"))) {
		p_call->fail(vformat("'%s' cannot be changed directly.", r_path));
		return false;
	}
	return true;
}

bool MCPTools::is_script_path(const String &p_path) {
	const String extension = p_path.get_extension().to_lower();
	for (int i = 0; i < ScriptServer::get_language_count(); i++) {
		if (ScriptServer::get_language(i)->get_extension() == extension) {
			return true;
		}
	}
	return false;
}

Dictionary MCPTools::check_script(const String &p_path, const String &p_source) {
	Dictionary result;
	ScriptLanguage *language = nullptr;
	const String extension = p_path.is_empty() ? String("gd") : p_path.get_extension().to_lower();
	for (int i = 0; i < ScriptServer::get_language_count(); i++) {
		if (ScriptServer::get_language(i)->get_extension() == extension) {
			language = ScriptServer::get_language(i);
		}
	}
	if (!language) {
		result["valid"] = false;
		result["errors"] = Array{ Dictionary{ { "line", 0 }, { "message", vformat("No script language uses the extension '%s'.", extension) } } };
		return result;
	}
	List<EditorLanguage::ScriptError> errors;
	List<EditorLanguage::Warning> warnings;
	const bool valid = language->get_editor_language()->validate(p_source, p_path, &errors, &warnings, nullptr, nullptr);
	result["valid"] = valid && errors.is_empty();
	Array error_list;
	for (const EditorLanguage::ScriptError &error : errors) {
		Dictionary d{ { "line", error.start_line }, { "column", error.start_column }, { "message", error.message } };
		if (!error.path.is_empty() && error.path != p_path) {
			d["file"] = error.path;
		}
		error_list.push_back(d);
	}
	Array warning_list;
	for (const EditorLanguage::Warning &warning : warnings) {
		warning_list.push_back(Dictionary{ { "line", warning.start_line }, { "code", warning.string_code }, { "message", warning.message } });
	}
	result["errors"] = error_list;
	result["warnings"] = warning_list;
	return result;
}

bool MCPTools::is_scene_unsaved() {
	EditorData &data = EditorNode::get_editor_data();
	return EditorNode::get_singleton()->get_edited_scene() && EditorUndoRedoManager::get_singleton()->is_history_unsaved(data.get_current_edited_scene_history_id());
}

Dictionary MCPTools::scene_state() {
	Dictionary d;
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	d["current_scene"] = root ? Variant(root->get_scene_file_path()) : Variant();
	if (root) {
		d["root"] = root->get_name();
		d["root_type"] = root->get_class();
		d["unsaved_changes"] = is_scene_unsaved();
	}
	return d;
}
