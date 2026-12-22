#include "mcp_tools.h"

#include "../runtime/mcp_json.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/string/regex.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/file_system/editor_file_system.h"
#include "editor/script/script_editor_plugin.h"
#include "scene/resources/packed_scene.h"

static constexpr int64_t MAX_TEXT_FILE = 4 * 1024 * 1024;

static bool _is_text(const Vector<uint8_t> &p_bytes) {
	for (int i = 0; i < MIN(p_bytes.size(), 4096); i++) {
		if (p_bytes[i] == 0) {
			return false;
		}
	}
	return true;
}

static bool _read_text(const String &p_path, String &r_text, String &r_error) {
	if (!FileAccess::exists(p_path)) {
		r_error = vformat("'%s' does not exist.", p_path);
		return false;
	}
	if (FileAccess::get_size(p_path) > MAX_TEXT_FILE) {
		r_error = vformat("'%s' is too large to handle as text.", p_path);
		return false;
	}
	const Vector<uint8_t> bytes = FileAccess::get_file_as_bytes(p_path);
	if (!_is_text(bytes)) {
		r_error = vformat("'%s' is a binary file (%d bytes). Use resource_get for resources.", p_path, bytes.size());
		return false;
	}
	r_text = String::utf8((const char *)bytes.ptr(), bytes.size());
	return true;
}

static bool _is_scene_open(const String &p_path) {
	return EditorInterface::get_singleton()->get_open_scenes().has(p_path);
}

// The user may have edits in the editor that are not on disk yet; those must not be lost.
static bool _has_unsaved_edits(const String &p_path) {
	if (EditorInterface::get_singleton()->get_unsaved_scenes().has(p_path)) {
		return true;
	}
	return ScriptEditor::get_singleton()->get_unsaved_files().has(p_path);
}

// Makes the editor and a running game notice that a file has changed on disk.
static void _refresh(const String &p_path) {
	if (!p_path.begins_with("res://")) {
		return;
	}
	EditorFileSystem::get_singleton()->update_file(p_path);
	if (_is_scene_open(p_path)) {
		EditorInterface::get_singleton()->reload_scene_from_path(p_path);
		return;
	}
	Ref<Resource> cached = ResourceCache::get_ref(p_path);
	if (cached.is_null()) {
		return;
	}
	Ref<Script> script = cached;
	if (script.is_valid()) {
		script->set_source_code(FileAccess::get_file_as_string(p_path));
		script->set_last_modified_time(FileAccess::get_modified_time(p_path));
		script->reload(true);
		script->update_exports();
		ScriptEditor::get_singleton()->reload_scripts();
		ScriptEditor::get_singleton()->trigger_live_script_reload(p_path);
	} else {
		cached->reload_from_file();
	}
}

static bool _write_text(const Ref<MCPCall> &p_call, const String &p_path, const String &p_text) {
	if (_has_unsaved_edits(p_path) && !p_call->flag("discard_unsaved", false)) {
		p_call->fail(vformat("'%s' has unsaved changes in the editor that would be lost. Save it first, or set discard_unsaved.", p_path));
		return false;
	}
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(p_path.get_base_dir()));
	Error err = OK;
	{
		Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE, &err);
		if (file.is_null() || !file->store_string(p_text)) {
			p_call->fail(vformat("Could not write '%s': %s.", p_path, error_names[err == OK ? ERR_FILE_CANT_WRITE : err]));
			return false;
		}
	}
	_refresh(p_path);
	return true;
}

static void _finish_write(const Ref<MCPCall> &p_call, const String &p_path, const String &p_text, Dictionary p_result) {
	p_result["path"] = p_path;
	if (MCPTools::is_script_path(p_path)) {
		p_result["check"] = MCPTools::check_script(p_path, p_text);
	}
	p_call->succeed(p_result);
}

static void _collect_files(const String &p_dir, bool p_recursive, bool p_hidden, const String &p_pattern, int p_limit, Vector<String> &r_files, bool p_with_dirs) {
	Ref<DirAccess> dir = DirAccess::open(p_dir);
	if (dir.is_null()) {
		return;
	}
	dir->set_include_hidden(p_hidden);
	PackedStringArray names = dir->get_files();
	names.sort();
	for (const String &name : names) {
		if (r_files.size() >= p_limit) {
			return;
		}
		if (p_pattern.is_empty() || name.matchn(p_pattern) || p_dir.path_join(name).trim_prefix("res://").matchn(p_pattern)) {
			r_files.push_back(p_dir.path_join(name));
		}
	}
	PackedStringArray dirs = dir->get_directories();
	dirs.sort();
	for (const String &name : dirs) {
		if (r_files.size() >= p_limit) {
			return;
		}
		if (name == ".godot" || name == ".git") {
			continue;
		}
		if (p_with_dirs && p_pattern.is_empty()) {
			r_files.push_back(p_dir.path_join(name) + "/");
		}
		if (p_recursive) {
			_collect_files(p_dir.path_join(name), true, p_hidden, p_pattern, p_limit, r_files, p_with_dirs);
		}
	}
}

static void _tool_file_search(const Ref<MCPCall> &p_call) {
	String path;
	if (!MCPTools::path_arg(p_call, "path", path)) {
		return;
	}
	const String query = p_call->text("query");
	if (query.is_empty()) {
		p_call->fail("The query is empty.");
		return;
	}
	const bool case_sensitive = p_call->flag("case_sensitive", false);
	Ref<RegEx> regex;
	if (p_call->flag("regex", false)) {
		regex.instantiate();
		if (regex->compile((case_sensitive ? "" : "(?i)") + query) != OK) {
			p_call->fail("The regular expression is not valid.");
			return;
		}
	}
	Vector<String> files;
	_collect_files(path, true, false, p_call->text("pattern"), 100000, files, false);
	const int limit = CLAMP(p_call->integer("limit", 100), 1, 1000);
	Array matches;
	bool truncated = false;
	for (const String &file : files) {
		String text;
		String ignored;
		if (file.ends_with(".import") || file.ends_with(".uid") || !_read_text(file, text, ignored)) {
			continue;
		}
		const Vector<String> lines = text.split("\n");
		for (int i = 0; i < lines.size() && !truncated; i++) {
			const bool found = regex.is_valid() ? regex->search(lines[i]).is_valid() : (case_sensitive ? lines[i].contains(query) : lines[i].containsn(query));
			if (found) {
				if (matches.size() >= limit) {
					truncated = true;
					break;
				}
				matches.push_back(Dictionary{ { "file", file }, { "line", i + 1 }, { "text", lines[i].strip_edges().left(300) } });
			}
		}
	}
	Dictionary d{ { "matches", matches } };
	if (truncated) {
		d["note"] = "There are more matches. Raise the limit or narrow the search.";
	}
	p_call->succeed(d);
}

static void _tool_file_edit(const Ref<MCPCall> &p_call) {
	String path;
	String text;
	String error;
	if (!MCPTools::path_arg(p_call, "path", path, true)) {
		return;
	}
	if (!_read_text(path, text, error)) {
		p_call->fail(error);
		return;
	}
	const String old_text = p_call->text("old_text");
	const int count = old_text.is_empty() ? 0 : text.count(old_text);
	if (count == 0) {
		p_call->fail("old_text was not found in the file. It must match exactly, including tabs and spaces.");
		return;
	}
	const bool all = p_call->flag("replace_all", false);
	if (count > 1 && !all) {
		p_call->fail(vformat("old_text occurs %d times. Include more surrounding text, or set replace_all.", count));
		return;
	}
	text = all ? text.replace(old_text, p_call->text("new_text")) : text.replace_first(old_text, p_call->text("new_text"));
	if (_write_text(p_call, path, text)) {
		_finish_write(p_call, path, text, Dictionary{ { "replaced", all ? count : 1 } });
	}
}

static void _tool_file_move(const Ref<MCPCall> &p_call) {
	String from;
	String to;
	if (!MCPTools::path_arg(p_call, "from", from, true) || !MCPTools::path_arg(p_call, "to", to, true)) {
		return;
	}
	const bool is_dir = DirAccess::dir_exists_absolute(from);
	if (!is_dir && !FileAccess::exists(from)) {
		p_call->fail(vformat("'%s' does not exist.", from));
		return;
	}
	if (FileAccess::exists(to) || DirAccess::dir_exists_absolute(to)) {
		p_call->fail(vformat("'%s' already exists.", to));
		return;
	}
	if (to.begins_with(from + "/")) {
		p_call->fail("A folder cannot be moved into itself.");
		return;
	}
	if (EditorFileSystem::get_singleton()->is_scanning()) {
		p_call->fail("The editor is still scanning files. Try again in a moment.");
		return;
	}
	Vector<String> moved;
	if (is_dir) {
		_collect_files(from, true, true, "", 100000, moved, false);
	} else {
		moved.push_back(from);
	}
	HashMap<String, String> renames;
	for (const String &file : moved) {
		if (_is_scene_open(file) || _has_unsaved_edits(file)) {
			p_call->fail(vformat("'%s' is open in the editor. Close it before moving it.", file));
			return;
		}
		if (!file.ends_with(".import") && !file.ends_with(".uid")) {
			renames[file] = is_dir ? to + file.substr(from.length()) : to;
		}
	}

	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(to.get_base_dir()));
	const Error err = DirAccess::rename_absolute(from, to);
	if (err != OK) {
		p_call->fail(vformat("Could not move '%s': %s.", from, error_names[err]));
		return;
	}
	if (!is_dir) {
		for (const String &extension : { String(".import"), String(".uid") }) {
			if (FileAccess::exists(from + extension)) {
				DirAccess::rename_absolute(from + extension, to + extension);
			}
		}
	}
	for (const KeyValue<String, String> &kv : renames) {
		Ref<Resource> cached = ResourceCache::get_ref(kv.key);
		if (cached.is_valid()) {
			cached->set_path(kv.value, true);
		}
	}

	// Update scenes and resources that refer to the moved files, and report text that may need attention.
	Vector<String> files;
	_collect_files("res://", true, false, "", 100000, files, false);
	Array updated;
	Array mentions;
	for (const String &file : files) {
		const String extension = file.get_extension().to_lower();
		if (extension == "tscn" || extension == "tres" || extension == "scn" || extension == "res") {
			List<String> dependencies;
			ResourceLoader::get_dependencies(file, &dependencies, false);
			bool affected = false;
			for (const String &dependency : dependencies) {
				// "uid::type::path" or just the path.
				const String path = dependency.contains("::") ? dependency.get_slice("::", dependency.get_slice_count("::") - 1) : dependency;
				affected = affected || renames.has(path);
			}
			if (affected) {
				ResourceLoader::rename_dependencies(file, renames);
				updated.push_back(file);
				_refresh(file);
			}
		} else if (MCPTools::is_script_path(file) || extension == "gdshader" || extension == "cfg" || extension == "json") {
			String text;
			String ignored;
			if (!_read_text(file, text, ignored)) {
				continue;
			}
			for (const KeyValue<String, String> &kv : renames) {
				if (text.contains(kv.key)) {
					mentions.push_back(file);
					break;
				}
			}
		}
	}
	ProjectSettings *settings = ProjectSettings::get_singleton();
	List<PropertyInfo> list;
	settings->get_property_list(&list);
	bool settings_changed = false;
	for (const PropertyInfo &pi : list) {
		const Variant value = settings->get(pi.name);
		if (value.get_type() != Variant::STRING) {
			continue;
		}
		const String text = value;
		const String prefix = text.begins_with("*") ? "*" : "";
		if (renames.has(text.trim_prefix(prefix))) {
			settings->set_setting(pi.name, prefix + renames[text.trim_prefix(prefix)]);
			settings_changed = true;
		}
	}
	if (settings_changed) {
		settings->save();
		updated.push_back("res://project.godot");
	}
	EditorFileSystem::get_singleton()->scan();

	Dictionary d{ { "from", from }, { "to", to }, { "updated_references", updated } };
	if (!mentions.is_empty()) {
		d["still_mention_old_path"] = mentions;
	}
	p_call->succeed(d);
}

static void _tool_resource_create(const Ref<MCPCall> &p_call) {
	String path;
	if (!MCPTools::path_arg(p_call, "path", path, true)) {
		return;
	}
	if (FileAccess::exists(path) && !p_call->flag("overwrite", false)) {
		p_call->fail(vformat("'%s' already exists.", path));
		return;
	}
	Dictionary description = ((Dictionary)p_call->args.get("properties", Dictionary())).duplicate();
	description["_class"] = p_call->text("type");
	Variant value;
	String error;
	if (!MCPJson::decode(description, PropertyInfo(Variant::OBJECT, "resource", PROPERTY_HINT_RESOURCE_TYPE, "Resource"), nullptr, value, error)) {
		p_call->fail(error);
		return;
	}
	Ref<Resource> resource = value;
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
	const Error err = ResourceSaver::save(resource, path, ResourceSaver::FLAG_CHANGE_PATH);
	if (err != OK) {
		p_call->fail(vformat("Could not save '%s': %s. Resources normally use the extension .tres or .res.", path, error_names[err]));
		return;
	}
	EditorFileSystem::get_singleton()->update_file(path);
	p_call->succeed(Dictionary{ { "path", path }, { "type", resource->get_class() }, { "properties", MCPJson::get_properties(resource.ptr(), false) } });
}

static Ref<Resource> _load_resource(const Ref<MCPCall> &p_call, String &r_path) {
	if (!MCPTools::path_arg(p_call, "path", r_path)) {
		return Ref<Resource>();
	}
	if (!ResourceLoader::exists(r_path)) {
		p_call->fail(vformat("'%s' does not exist, is not a resource, or is not imported yet (see asset_reimport).", r_path));
		return Ref<Resource>();
	}
	Ref<Resource> resource = ResourceLoader::load(r_path);
	if (resource.is_null()) {
		p_call->fail(vformat("Could not load '%s'. See output_read for the reason.", r_path));
	}
	return resource;
}

void MCPTools::register_file_tools() {
	add("file_list", "files", MCP_READ, "Lists files of the project. Folders end with a slash.",
			{ { "path", "string", "Folder to list. Default: res://." }, { "recursive", "boolean", "Include subfolders. Default: true." }, { "pattern", "string", "Only names that match, such as \"*.tscn\"." }, { "include_hidden", "boolean", "Include hidden files." }, { "limit", "integer", "Default: 1000." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path)) {
					return;
				}
				if (!DirAccess::dir_exists_absolute(path)) {
					p_call->fail(vformat("The folder '%s' does not exist.", path));
					return;
				}
				const int limit = CLAMP(p_call->integer("limit", 1000), 1, 20000);
				Vector<String> files;
				_collect_files(path, p_call->flag("recursive", true), p_call->flag("include_hidden", false), p_call->text("pattern"), limit, files, true);
				Array out;
				for (const String &file : files) {
					if (!file.ends_with(".uid") && !file.ends_with(".import")) {
						out.push_back(file);
					}
				}
				Dictionary d{ { "files", out } };
				if (files.size() >= limit) {
					d["note"] = "The list was cut off at the limit.";
				}
				p_call->succeed(d);
			});

	add("file_search", "files", MCP_READ, "Searches the text of project files.",
			{ { "query!", "string", "Text or regular expression to find in a line." }, { "path", "string", "Folder to search. Default: res://." }, { "pattern", "string", "Only files that match, such as \"*.gd\"." }, { "regex", "boolean", "Treat the query as a regular expression." }, { "case_sensitive", "boolean", "Default: false." }, { "limit", "integer", "Maximum number of matches. Default: 100." } }, _tool_file_search);

	add("file_read", "files", MCP_READ, "Reads a text file of the project, such as a script, scene or shader.",
			{ { "path!", "string", "File to read." }, { "first_line", "integer", "Start at this line. Default: 1." }, { "line_count", "integer", "Number of lines. Default: 2000." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				String text;
				String error;
				if (!path_arg(p_call, "path", path)) {
					return;
				}
				if (!_read_text(path, text, error)) {
					p_call->fail(error);
					return;
				}
				const Vector<String> lines = text.split("\n");
				const int first = MAX((int64_t)1, p_call->integer("first_line", 1));
				const int count = MAX((int64_t)1, p_call->integer("line_count", 2000));
				if (first == 1 && count >= lines.size()) {
					p_call->succeed(text);
					return;
				}
				const int last = MIN(first - 1 + count, lines.size());
				String part = String("\n").join(lines.slice(MIN(first - 1, lines.size()), last));
				if (last < lines.size()) {
					part += vformat("\n[lines %d to %d of %d]", first, last, lines.size());
				}
				p_call->succeed(part);
			});

	add("file_write", "files", MCP_EDIT, "Creates or replaces a text file. Folders are created as needed. Scripts are checked for errors, and the editor and a running game pick up the change. For scenes, prefer the scene and node tools.",
			{ { "path!", "string", "File to write." }, { "content!", "string", "The complete new content." }, { "discard_unsaved", "boolean", "Overwrite even if the editor has unsaved changes to this file." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path, true)) {
					return;
				}
				const String text = p_call->text("content");
				const bool existed = FileAccess::exists(path);
				if (_write_text(p_call, path, text)) {
					_finish_write(p_call, path, text, Dictionary{ { "created", !existed } });
				}
			});

	add("file_edit", "files", MCP_EDIT, "Replaces an exact piece of text in a file. Scripts are checked for errors afterwards.",
			{ { "path!", "string", "File to change." }, { "old_text!", "string", "Text to replace. Must occur exactly once unless replace_all is set." }, { "new_text!", "string", "Replacement." }, { "replace_all", "boolean", "Replace every occurrence." }, { "discard_unsaved", "boolean", "Change the file even if the editor has unsaved changes to it." } }, _tool_file_edit);

	add("file_move", "files", MCP_EDIT, "Moves or renames a file or folder, and updates the scenes, resources and project settings that refer to it.",
			{ { "from!", "string", "Existing path." }, { "to!", "string", "New path, including the name." } }, _tool_file_move);

	add("file_delete", "files", MCP_EDIT, "Moves a file or folder to the system trash.", { { "path!", "string", "What to delete." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path, true)) {
					return;
				}
				const bool is_dir = DirAccess::dir_exists_absolute(path);
				if (!is_dir && !FileAccess::exists(path)) {
					p_call->fail(vformat("'%s' does not exist.", path));
					return;
				}
				if (path == "res://project.godot") {
					p_call->fail("Deleting project.godot would destroy the project.");
					return;
				}
				for (const String &scene : EditorInterface::get_singleton()->get_open_scenes()) {
					if (scene == path || (is_dir && scene.begins_with(path + "/"))) {
						p_call->fail(vformat("'%s' is open in the editor. Close it with scene_close first.", scene));
						return;
					}
				}
				const Error err = OS::get_singleton()->move_to_trash(ProjectSettings::get_singleton()->globalize_path(path));
				if (err != OK) {
					p_call->fail(vformat("Could not move '%s' to the trash: %s.", path, error_names[err]));
					return;
				}
				if (!is_dir) {
					for (const String &extension : { String(".import"), String(".uid") }) {
						if (FileAccess::exists(path + extension)) {
							OS::get_singleton()->move_to_trash(ProjectSettings::get_singleton()->globalize_path(path + extension));
						}
					}
				}
				EditorFileSystem::get_singleton()->scan();
				p_call->succeed(Dictionary{ { "trashed", path } });
			});

	add("folder_create", "files", MCP_EDIT, "Creates a folder, including missing parent folders.", { { "path!", "string", "Folder to create." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path, true)) {
					return;
				}
				const Error err = DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path));
				if (err != OK) {
					p_call->fail(vformat("Could not create '%s': %s.", path, error_names[err]));
					return;
				}
				EditorFileSystem::get_singleton()->scan();
				p_call->succeed(Dictionary{ { "path", path } });
			});

	add("filesystem_scan", "files", MCP_EDIT, "Makes the editor look for new and changed files and import them, and waits until it is done. Use it after adding assets from outside the editor.", {},
			[](const Ref<MCPCall> &p_call) {
				EditorFileSystem::get_singleton()->scan();
				p_call->set_timeout(300000, "The scan is still running.");
				int idle_frames = 0;
				p_call->poll = [idle_frames](MCPCall &r_call) mutable {
					EditorFileSystem *files = EditorFileSystem::get_singleton();
					idle_frames = files->is_scanning() || files->is_importing() ? 0 : idle_frames + 1;
					if (idle_frames > 3) {
						r_call.succeed();
					}
				};
			});

	add("asset_reimport", "files", MCP_EDIT, "Imports assets again, for example after changing their .import settings.", { { "paths!", "string[]", "Source files, such as \"res://icon.svg\"." } },
			[](const Ref<MCPCall> &p_call) {
				Vector<String> paths;
				for (const Variant &item : (Array)p_call->args["paths"]) {
					String path;
					String error;
					if (!normalize_path(item, path, error)) {
						p_call->fail(error);
						return;
					}
					if (!FileAccess::exists(path) || !FileAccess::exists(path + ".import")) {
						p_call->fail(vformat("'%s' is not an imported asset. If it is new, use filesystem_scan.", path));
						return;
					}
					paths.push_back(path);
				}
				EditorFileSystem::get_singleton()->reimport_files(paths);
				Array imported;
				for (const String &path : paths) {
					imported.push_back(Dictionary{ { "path", path }, { "ok", ResourceLoader::exists(path) } });
				}
				p_call->succeed(imported);
			});

	add("resource_create", "resources", MCP_EDIT, "Creates a resource file, such as a material, theme, curve or an instance of a custom Resource class.",
			{ { "path!", "string", "File to create, normally ending with .tres." }, { "type!", "string", "Class, such as \"StandardMaterial3D\", or the class_name of a script." }, { "properties", "object", "Property values." }, { "overwrite", "boolean", "Replace an existing file." } }, _tool_resource_create);

	add("resource_get", "resources", MCP_READ, "Shows the type and properties of a resource file, including imported textures, sounds and models.",
			{ { "path!", "string", "Resource file." }, { "all", "boolean", "Include properties that have their default value." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				Ref<Resource> resource = _load_resource(p_call, path);
				if (resource.is_null()) {
					return;
				}
				Dictionary d = MCPJson::encode(resource);
				d["properties"] = MCPJson::get_properties(resource.ptr(), p_call->flag("all", false));
				List<String> dependencies;
				ResourceLoader::get_dependencies(path, &dependencies, false);
				if (!dependencies.is_empty()) {
					Array list;
					for (const String &dependency : dependencies) {
						list.push_back(dependency.get_slice("::", dependency.get_slice_count("::") - 1));
					}
					d["dependencies"] = list;
				}
				p_call->succeed(d);
			});

	add("resource_set", "resources", MCP_EDIT, "Changes properties of a resource file and saves it. Not undoable.", { { "path!", "string", "Resource file." }, { "properties!", "object", "New values. \"shader:code\" style paths work." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				Ref<Resource> resource = _load_resource(p_call, path);
				if (resource.is_null()) {
					return;
				}
				if (FileAccess::exists(path + ".import")) {
					p_call->fail("This is an imported asset. Change the settings in its .import file and use asset_reimport.");
					return;
				}
				if (Ref<PackedScene>(resource).is_valid() || is_script_path(path)) {
					p_call->fail("Use the scene tools for scenes and file_edit for scripts.");
					return;
				}
				Dictionary result;
				String error;
				if (!MCPJson::set_properties(resource.ptr(), p_call->args["properties"], nullptr, result, error)) {
					p_call->fail(error);
					return;
				}
				const Error err = ResourceSaver::save(resource, path);
				if (err != OK) {
					p_call->fail(vformat("Could not save '%s': %s.", path, error_names[err]));
					return;
				}
				EditorFileSystem::get_singleton()->update_file(path);
				p_call->succeed(Dictionary{ { "path", path }, { "properties", result } });
			});

	add("script_create", "scripts", MCP_EDIT, "Creates a GDScript file, from a small template or from given code, and checks it for errors.",
			{ { "path!", "string", "File to create, ending with .gd." }, { "extends", "string", "Base class. Default: Node." }, { "class_name", "string", "Optional global class name." }, { "body", "string", "Everything after the extends and class_name lines." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				if (!path_arg(p_call, "path", path, true)) {
					return;
				}
				if (path.get_extension() != "gd") {
					p_call->fail("The path must end with .gd. Use file_write for other languages.");
					return;
				}
				if (FileAccess::exists(path)) {
					p_call->fail(vformat("'%s' already exists. Use file_edit or file_write to change it.", path));
					return;
				}
				String text;
				if (p_call->has("class_name")) {
					text += "class_name " + p_call->text("class_name") + "\n";
				}
				text += "extends " + p_call->text("extends", "Node") + "\n\n";
				text += p_call->text("body", "\nfunc _ready() -> void:\n\tpass\n").strip_edges(false, true) + "\n";
				if (_write_text(p_call, path, text)) {
					_finish_write(p_call, path, text, Dictionary{ { "content", text } });
				}
			});

	add("script_check", "scripts", MCP_READ, "Checks a script for errors and warnings, with line numbers. Works on a file, or on code that is not saved yet.",
			{ { "path", "string", "Script file." }, { "source", "string", "Code to check instead of the content of the file." } },
			[](const Ref<MCPCall> &p_call) {
				String path;
				String text = p_call->text("source");
				if (p_call->has("path")) {
					if (!path_arg(p_call, "path", path)) {
						return;
					}
					String error;
					if (!p_call->has("source") && !_read_text(path, text, error)) {
						p_call->fail(error);
						return;
					}
				} else if (!p_call->has("source")) {
					p_call->fail("Give a path or source.");
					return;
				}
				p_call->succeed(check_script(path, text));
			});
}
