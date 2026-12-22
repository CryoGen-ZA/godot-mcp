#include "mcp_tools.h"

#include "../runtime/mcp_json.h"

#include "core/config/project_settings.h"
#include "core/input/input_map.h"
#include "core/io/config_file.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/export/editor_export.h"
#include "editor/export/editor_export_platform.h"
#include "editor/export/editor_export_preset.h"
#include "editor/settings/editor_autoload_settings.h"
#include "editor/settings/editor_settings.h"
#include "editor/settings/project_settings_editor.h"

static bool _save_project(const Ref<MCPCall> &p_call) {
	const Error err = ProjectSettings::get_singleton()->save();
	if (err != OK) {
		p_call->fail(vformat("Could not save project.godot: %s.", error_names[err]));
		return false;
	}
	return true;
}

static bool _find_setting(Object *p_settings, const String &p_name, PropertyInfo &r_info) {
	List<PropertyInfo> list;
	p_settings->get_property_list(&list);
	for (const PropertyInfo &pi : list) {
		if (pi.name == p_name) {
			r_info = pi;
			return true;
		}
	}
	return false;
}

static void _list_settings(const Ref<MCPCall> &p_call, Object *p_settings, const std::function<bool(const String &)> &p_changed) {
	const String name = p_call->text("name");
	if (!name.is_empty()) {
		PropertyInfo info;
		if (!_find_setting(p_settings, name, info)) {
			p_call->fail(vformat("There is no setting '%s'. Use the filter argument to search.", name));
			return;
		}
		Dictionary d{ { "name", name }, { "value", info.hint == PROPERTY_HINT_PASSWORD ? Variant("<hidden>") : MCPJson::encode(p_settings->get(name)) }, { "type", Variant::get_type_name(info.type) } };
		if (!info.hint_string.is_empty()) {
			d["hint"] = info.hint_string;
		}
		p_call->succeed(d);
		return;
	}
	const String filter = p_call->text("filter").to_lower();
	const bool changed_only = p_call->flag("changed_only", filter.is_empty());
	Dictionary values;
	List<PropertyInfo> list;
	p_settings->get_property_list(&list);
	for (const PropertyInfo &pi : list) {
		const String setting = pi.name;
		if (!setting.contains_char('/') || (!filter.is_empty() && !setting.to_lower().contains(filter)) || (changed_only && !p_changed(setting))) {
			continue;
		}
		values[setting] = pi.hint == PROPERTY_HINT_PASSWORD ? Variant("<hidden>") : MCPJson::encode(p_settings->get(setting));
	}
	p_call->succeed(Dictionary{ { "count", values.size() }, { "settings", values } });
}

static Dictionary _describe_action(const Dictionary &p_action) {
	Array events;
	for (const Variant &v : (Array)p_action.get("events", Array())) {
		Ref<InputEvent> event = v;
		if (event.is_valid()) {
			events.push_back(event->as_text());
		}
	}
	return Dictionary{ { "deadzone", p_action.get("deadzone", 0.2) }, { "events", events } };
}

static void _tool_input_action_set(const Ref<MCPCall> &p_call) {
	const String name = p_call->text("name");
	if (name.is_empty() || name.contains_char('/') || name.contains_char(':') || name.contains_char('=') || name.contains_char('"') || name.contains_char('\\')) {
		p_call->fail("Action names must not be empty or contain any of / : = \" \\");
		return;
	}
	ProjectSettings *settings = ProjectSettings::get_singleton();
	const String key = "input/" + name;
	Dictionary action;
	if (settings->has_setting(key)) {
		action = ((Dictionary)settings->get_setting(key)).duplicate();
	}
	Array events;
	if (p_call->flag("add", false)) {
		events = ((Array)action.get("events", Array())).duplicate();
	}
	for (const Variant &description : (Array)p_call->args["events"]) {
		String error;
		Ref<InputEvent> event = MCPJson::make_input_event(description, error);
		if (event.is_null()) {
			p_call->fail(error);
			return;
		}
		Ref<InputEventKey> key_event = event;
		if (key_event.is_valid()) {
			// Like the editor: bind the physical position, so that it works on every keyboard layout.
			key_event->set_keycode(Key::NONE);
			key_event->set_key_label(Key::NONE);
		}
		event->set("pressed", false);
		event->set_device(-1);
		events.push_back(event);
	}
	action["events"] = events;
	action["deadzone"] = p_call->has("deadzone") ? (float)p_call->args["deadzone"] : (float)action.get("deadzone", 0.2);
	settings->set_setting(key, action);
	settings->set_restart_if_changed(key, false);
	InputMap::get_singleton()->load_from_project_settings();
	if (_save_project(p_call)) {
		p_call->succeed(Dictionary{ { name, _describe_action(action) } });
	}
}

static void _tool_autoload_set(const Ref<MCPCall> &p_call) {
	const String name = p_call->text("name");
	String path;
	if (!MCPTools::path_arg(p_call, "path", path)) {
		return;
	}
	// Check first what the editor would otherwise complain about in a dialog.
	if (!name.is_valid_ascii_identifier()) {
		p_call->fail(vformat("'%s' is not a valid name. Use letters, digits and underscores.", name));
		return;
	}
	if (ClassDB::class_exists(name) || ScriptServer::is_global_class(name)) {
		p_call->fail(vformat("'%s' is already the name of a class.", name));
		return;
	}
	if (!path.begins_with("res://") || !FileAccess::exists(path)) {
		p_call->fail(vformat("'%s' does not exist in the project.", path));
		return;
	}
	EditorAutoloadSettings *autoloads = EditorNode::get_singleton()->get_project_settings()->get_autoload_settings();
	if (ProjectSettings::get_singleton()->has_autoload(name)) {
		autoloads->autoload_remove(name);
	}
	if (!autoloads->autoload_add(name, path, false)) {
		p_call->fail(vformat("The editor rejected the autoload '%s'.", name));
		return;
	}
	if (_save_project(p_call)) {
		p_call->succeed(Dictionary{ { "name", name }, { "path", path } });
	}
}

static Ref<EditorExportPreset> _find_preset(const Ref<MCPCall> &p_call) {
	const String name = p_call->text("preset");
	for (int i = 0; i < EditorExport::get_singleton()->get_export_preset_count(); i++) {
		Ref<EditorExportPreset> preset = EditorExport::get_singleton()->get_export_preset(i);
		if (preset->get_name() == name) {
			return preset;
		}
	}
	p_call->fail(vformat("There is no export preset '%s'. See export_list; create one with export_preset_add.", name));
	return Ref<EditorExportPreset>();
}

static void _tool_export_run(const Ref<MCPCall> &p_call) {
	Ref<EditorExportPreset> preset = _find_preset(p_call);
	if (preset.is_null()) {
		return;
	}
	const String mode = p_call->text("mode", "release");
	String path = p_call->text("path", preset->get_export_path());
	if (path.is_empty()) {
		p_call->fail("The preset has no export path. Give one with the path argument.");
		return;
	}
	if (path.begins_with("res://") || path.is_relative_path()) {
		path = ProjectSettings::get_singleton()->get_resource_path().path_join(path.trim_prefix("res://")).simplify_path();
	}
	if (!DirAccess::dir_exists_absolute(path.get_base_dir())) {
		p_call->fail(vformat("The folder '%s' does not exist.", path.get_base_dir()));
		return;
	}
	Ref<EditorExportPlatform> platform = preset->get_platform();
	platform->clear_messages();
	Error err = OK;
	if (mode == "pack") {
		if (path.get_extension() != "zip" && path.get_extension() != "pck") {
			p_call->fail("In pack mode the path must end with .pck or .zip.");
			return;
		}
		err = path.get_extension() == "zip" ? platform->export_zip(preset, false, path) : platform->export_pack(preset, false, path);
	} else {
		String error;
		bool missing_templates = false;
		if (!platform->can_export(preset, error, missing_templates, mode == "debug")) {
			p_call->fail(vformat("Cannot export%s: %s", missing_templates ? String(" because export templates are missing (install them with Editor > Manage Export Templates)") : String(), error.strip_edges()));
			return;
		}
		err = platform->export_project(preset, mode == "debug", path);
	}
	Array messages;
	bool failed = err != OK;
	for (int i = 0; i < platform->get_message_count(); i++) {
		const EditorExportPlatform::ExportMessage message = platform->get_message(i);
		messages.push_back(message.category + ": " + message.text);
		failed = failed || message.msg_type == EditorExportPlatform::EXPORT_MESSAGE_ERROR;
	}
	Dictionary d{ { "path", path }, { "size", FileAccess::exists(path) ? (int64_t)FileAccess::get_size(path) : 0 }, { "messages", messages } };
	if (failed) {
		d["error"] = err != OK ? error_names[err] : "The export reported errors.";
		p_call->fail_with(d);
	} else {
		p_call->succeed(d);
	}
}

void MCPTools::register_project_tools() {
	add("project_settings_get", "project", MCP_READ, "Reads project settings. Without arguments it lists those that were changed from their defaults.",
			{ { "name", "string", "One setting, such as \"display/window/size/viewport_width\"." }, { "filter", "string", "List all settings whose name contains this text." }, { "changed_only", "boolean", "Leave out settings that have their default value." } },
			[](const Ref<MCPCall> &p_call) {
				ProjectSettings *settings = ProjectSettings::get_singleton();
				_list_settings(p_call, settings, [settings](const String &p_name) {
					return !settings->property_can_revert(p_name) || settings->property_get_revert(p_name) != settings->get(p_name);
				});
			});

	add("project_setting_set", "project", MCP_EDIT, "Changes a project setting and saves project.godot.",
			{ { "name!", "string", "Setting name, such as \"application/run/main_scene\"." }, { "value!", "any", "New value. null resets the setting to its default." } },
			[](const Ref<MCPCall> &p_call) {
				ProjectSettings *settings = ProjectSettings::get_singleton();
				const String name = p_call->text("name");
				if (!name.contains_char('/')) {
					p_call->fail("Setting names have the form \"section/name\".");
					return;
				}
				PropertyInfo info;
				const bool known = _find_setting(settings, name, info);
				Variant value;
				if (p_call->args["value"].get_type() == Variant::NIL) {
					value = settings->property_can_revert(name) ? settings->property_get_revert(name) : Variant();
				} else {
					String error;
					if (!MCPJson::decode(p_call->args["value"], known ? info : PropertyInfo(), nullptr, value, error, settings->get(name))) {
						p_call->fail(error);
						return;
					}
				}
				settings->set_setting(name, value);
				if (_save_project(p_call)) {
					Dictionary d{ { "name", name }, { "value", MCPJson::encode(settings->get(name)) } };
					if (!known) {
						d["note"] = "This setting did not exist before. If that is unexpected, check its name.";
					}
					p_call->succeed(d);
				}
			});

	add("input_action_list", "project", MCP_READ, "Lists the input actions of the project with their keys and buttons.", { { "include_builtin", "boolean", "Include Godot's own ui_* actions." } },
			[](const Ref<MCPCall> &p_call) {
				Dictionary actions;
				List<PropertyInfo> list;
				ProjectSettings::get_singleton()->get_property_list(&list);
				for (const PropertyInfo &pi : list) {
					const String name = String(pi.name).trim_prefix("input/");
					if (!String(pi.name).begins_with("input/") || (name.begins_with("ui_") && !p_call->flag("include_builtin", false))) {
						continue;
					}
					actions[name] = _describe_action(ProjectSettings::get_singleton()->get_setting(pi.name));
				}
				p_call->succeed(actions);
			});

	add("input_action_set", "project", MCP_EDIT, "Creates or changes an input action and saves the project.",
			{ { "name!", "string", "Action name, such as \"jump\"." }, { "events!", "any[]", "What triggers it: \"Space\", \"Ctrl+S\", \"mouse_left\", \"joy_button:0\", \"joy_axis:0:-1\"." }, { "deadzone", "number", "Default: 0.2." }, { "add", "boolean", "Keep the existing events and add these." } }, _tool_input_action_set);

	add("input_action_remove", "project", MCP_EDIT, "Removes an input action from the project.", { { "name!", "string", "Action name." } },
			[](const Ref<MCPCall> &p_call) {
				const String key = "input/" + p_call->text("name");
				if (!ProjectSettings::get_singleton()->has_setting(key)) {
					p_call->fail(vformat("There is no input action '%s'.", p_call->text("name")));
					return;
				}
				ProjectSettings::get_singleton()->clear(key);
				InputMap::get_singleton()->load_from_project_settings();
				if (_save_project(p_call)) {
					p_call->succeed();
				}
			});

	add("autoload_list", "project", MCP_READ, "Lists the autoloads (global singletons) of the project.", {}, [](const Ref<MCPCall> &p_call) {
		Dictionary d;
		for (const KeyValue<StringName, ProjectSettings::AutoloadInfo> &kv : ProjectSettings::get_singleton()->get_autoload_list()) {
			d[kv.key] = kv.value.path;
		}
		p_call->succeed(d);
	});

	add("autoload_set", "project", MCP_EDIT, "Adds an autoload (global singleton), or changes its script or scene.",
			{ { "name!", "string", "Global name, such as \"GameState\"." }, { "path!", "string", "Script or scene to load." } }, _tool_autoload_set);

	add("autoload_remove", "project", MCP_EDIT, "Removes an autoload.", { { "name!", "string", "Its global name." } }, [](const Ref<MCPCall> &p_call) {
		if (!ProjectSettings::get_singleton()->has_autoload(p_call->text("name"))) {
			p_call->fail(vformat("There is no autoload '%s'.", p_call->text("name")));
			return;
		}
		EditorNode::get_singleton()->get_project_settings()->get_autoload_settings()->autoload_remove(p_call->text("name"));
		if (_save_project(p_call)) {
			p_call->succeed();
		}
	});

	add("editor_settings_get", "editor", MCP_READ, "Reads the user's editor settings. Without arguments it lists those that were changed.",
			{ { "name", "string", "One setting, such as \"interface/theme/base_color\"." }, { "filter", "string", "List all settings whose name contains this text." }, { "changed_only", "boolean", "Leave out settings that have their default value." } },
			[](const Ref<MCPCall> &p_call) {
				EditorSettings *settings = EditorSettings::get_singleton();
				_list_settings(p_call, settings, [settings](const String &p_name) {
					return !settings->property_can_revert(p_name) || settings->property_get_revert(p_name) != settings->get(p_name);
				});
			});

	add("editor_setting_set", "editor", MCP_EDIT, "Changes one of the user's editor settings. These apply to all projects, so only do this when asked to.",
			{ { "name!", "string", "Setting name." }, { "value!", "any", "New value." } },
			[](const Ref<MCPCall> &p_call) {
				const String name = p_call->text("name");
				EditorSettings *settings = EditorSettings::get_singleton();
				if (name.begins_with("network/mcp_server/")) {
					p_call->fail("The settings of this server, including its access level, can only be changed by the user.");
					return;
				}
				PropertyInfo info;
				if (!_find_setting(settings, name, info)) {
					p_call->fail(vformat("There is no editor setting '%s'.", name));
					return;
				}
				Variant value;
				String error;
				if (!MCPJson::decode(p_call->args["value"], info, nullptr, value, error, settings->get(name))) {
					p_call->fail(error);
					return;
				}
				settings->set_manually(name, value, true);
				settings->notify_changes();
				EditorSettings::save();
				p_call->succeed(Dictionary{ { "name", name }, { "value", MCPJson::encode(settings->get(name)) } });
			});

	add("plugin_list", "project", MCP_READ, "Lists the editor plugins in res://addons and whether they are enabled.", {}, [](const Ref<MCPCall> &p_call) {
		Array plugins;
		Ref<DirAccess> dir = DirAccess::open("res://addons");
		if (dir.is_valid()) {
			for (const String &name : dir->get_directories()) {
				const String config_path = "res://addons/" + name + "/plugin.cfg";
				Ref<ConfigFile> config;
				config.instantiate();
				if (config->load(config_path) != OK) {
					continue;
				}
				plugins.push_back(Dictionary{
						{ "id", name },
						{ "name", config->get_value("plugin", "name", name) },
						{ "version", config->get_value("plugin", "version", "") },
						{ "description", config->get_value("plugin", "description", "") },
						{ "enabled", EditorInterface::get_singleton()->is_plugin_enabled(name) },
				});
			}
		}
		p_call->succeed(plugins);
	});

	add("plugin_set_enabled", "project", MCP_EDIT, "Turns an editor plugin on or off.", { { "id!", "string", "Name of its folder in res://addons." }, { "enabled!", "boolean", "true to enable." } },
			[](const Ref<MCPCall> &p_call) {
				const String id = p_call->text("id");
				if (id.contains_char('/') || id.begins_with(".") || !FileAccess::exists("res://addons/" + id + "/plugin.cfg")) {
					p_call->fail(vformat("There is no plugin in res://addons/%s.", id));
					return;
				}
				EditorInterface::get_singleton()->set_plugin_enabled(id, p_call->flag("enabled", true));
				const bool now = EditorInterface::get_singleton()->is_plugin_enabled(id);
				if (now != p_call->flag("enabled", true)) {
					p_call->fail("The plugin did not change. Its script probably has errors; see output_read.");
					return;
				}
				p_call->succeed(Dictionary{ { "id", id }, { "enabled", now } });
			});

	add("export_list", "export", MCP_READ, "Lists the export presets of the project and the platforms this editor can export to.", {}, [](const Ref<MCPCall> &p_call) {
		Array presets;
		EditorExport *exporter = EditorExport::get_singleton();
		for (int i = 0; i < exporter->get_export_preset_count(); i++) {
			Ref<EditorExportPreset> preset = exporter->get_export_preset(i);
			presets.push_back(Dictionary{ { "name", preset->get_name() }, { "platform", preset->get_platform()->get_name() }, { "path", preset->get_export_path() }, { "runnable", preset->is_runnable() } });
		}
		Array platforms;
		for (int i = 0; i < exporter->get_export_platform_count(); i++) {
			platforms.push_back(exporter->get_export_platform(i)->get_name());
		}
		p_call->succeed(Dictionary{ { "presets", presets }, { "platforms", platforms } });
	});

	add("export_preset_add", "export", MCP_EDIT, "Creates an export preset with the default options of a platform.",
			{ { "name!", "string", "Name of the new preset." }, { "platform!", "string", "A platform from export_list, such as \"Linux\" or \"Web\"." }, { "path", "string", "Export path, relative to the project." } },
			[](const Ref<MCPCall> &p_call) {
				EditorExport *exporter = EditorExport::get_singleton();
				const int index = exporter->get_export_platform_index_by_name(p_call->text("platform"));
				if (index < 0) {
					p_call->fail(vformat("Unknown platform '%s'. See export_list.", p_call->text("platform")));
					return;
				}
				if (p_call->text("name").is_empty() || exporter->has_preset_with_name(p_call->text("name"))) {
					p_call->fail("The name is empty or already used by another preset.");
					return;
				}
				Ref<EditorExportPreset> preset = exporter->get_export_platform(index)->create_preset();
				if (preset.is_null()) {
					p_call->fail("The platform could not create a preset.");
					return;
				}
				preset->set_name(p_call->text("name"));
				preset->set_export_path(p_call->text("path"));
				exporter->add_export_preset(preset);
				p_call->succeed(Dictionary{ { "name", preset->get_name() }, { "platform", preset->get_platform()->get_name() } });
			});

	add("export_run", "export", MCP_EDIT, "Exports the project with a preset. This can take minutes and blocks the editor meanwhile.",
			{ { "preset!", "string", "Preset name." }, { "path", "string", "Output file. Default: the path of the preset." }, { "mode", "release|debug|pack", "pack writes only the project data (.pck or .zip) and needs no export templates. Default: release." } }, _tool_export_run);
}
