#include "mcp_tools.h"

#include "../runtime/mcp_json.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/class_db.h"
#include "editor/debugger/editor_debugger_node.h"
#include "editor/editor_data.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "editor/file_system/editor_file_system.h"
#include "scene/main/node.h"
#include "scene/resources/packed_scene.h"

static bool _open(const Ref<MCPCall> &p_call, const String &p_path) {
	if (EditorNode::get_singleton()->is_changing_scene()) {
		p_call->fail("The editor is busy switching scenes. Try again in a moment.");
		return false;
	}
	EditorNode::get_singleton()->open_scene(p_path);
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (!root || root->get_scene_file_path() != p_path) {
		p_call->fail(vformat("The editor could not open '%s'. See output_read for the reason.", p_path));
		return false;
	}
	return true;
}

static void _tool_scene_new(const Ref<MCPCall> &p_call) {
	String path;
	if (!MCPTools::path_arg(p_call, "path", path, true)) {
		return;
	}
	if (path.get_extension() != "tscn" && path.get_extension() != "scn") {
		p_call->fail("The path of a scene must end with .tscn or .scn.");
		return;
	}
	if (FileAccess::exists(path)) {
		p_call->fail(vformat("'%s' already exists. Open it with scene_open.", path));
		return;
	}
	Node *root = nullptr;
	if (p_call->has("inherits")) {
		String base;
		if (!MCPTools::path_arg(p_call, "inherits", base)) {
			return;
		}
		Ref<PackedScene> scene = ResourceLoader::exists(base) ? Ref<PackedScene>(ResourceLoader::load(base)) : Ref<PackedScene>();
		if (scene.is_null()) {
			p_call->fail(vformat("'%s' is not a scene.", base));
			return;
		}
		root = scene->instantiate(PackedScene::GEN_EDIT_STATE_MAIN_INHERITED);
		if (root) {
			Ref<SceneState> state = scene->get_state();
			state->set_path(base);
			root->set_scene_inherited_state(state);
			root->set_scene_file_path(String());
		}
	} else {
		const String type = p_call->text("root_type", "Node2D");
		Object *obj = ClassDB::class_exists(type) && ClassDB::can_instantiate(type) ? ClassDB::instantiate(type) : nullptr;
		root = Object::cast_to<Node>(obj);
		if (!root) {
			if (obj && !Object::cast_to<RefCounted>(obj)) {
				memdelete(obj);
			}
			p_call->fail(vformat("'%s' is not a node type that can be created.", type));
			return;
		}
	}
	if (!root) {
		p_call->fail("The scene to inherit from could not be instantiated.");
		return;
	}
	root->set_name(p_call->text("root_name", path.get_file().get_basename().to_pascal_case()));
	Ref<PackedScene> packed;
	packed.instantiate();
	Error err = packed->pack(root);
	memdelete(root);
	if (err == OK) {
		DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
		err = ResourceSaver::save(packed, path, ResourceSaver::FLAG_CHANGE_PATH);
	}
	if (err != OK) {
		p_call->fail(vformat("Could not save '%s': %s.", path, error_names[err]));
		return;
	}
	EditorFileSystem::get_singleton()->update_file(path);
	if (_open(p_call, path)) {
		p_call->succeed(MCPTools::scene_state());
	}
}

static void _tool_scene_open(const Ref<MCPCall> &p_call) {
	String path;
	if (!MCPTools::path_arg(p_call, "path", path)) {
		return;
	}
	if (!ResourceLoader::exists(path, "PackedScene")) {
		p_call->fail(vformat("'%s' does not exist or is not a scene.", path));
		return;
	}
	// These would make the editor ask the user something in a dialog.
	if (FileAccess::exists(path + ".import")) {
		p_call->fail("This scene is an imported model, which cannot be edited. Create a scene based on it with scene_new and its inherits argument.");
		return;
	}
	List<String> dependencies;
	ResourceLoader::get_dependencies(path, &dependencies, false);
	Array missing;
	for (const String &dependency : dependencies) {
		if (!ResourceLoader::exists(dependency.get_slice("::", 0)) && !ResourceLoader::exists(dependency.get_slice("::", dependency.get_slice_count("::") - 1))) {
			missing.push_back(dependency.get_slice("::", dependency.get_slice_count("::") - 1));
		}
	}
	if (!missing.is_empty()) {
		p_call->fail_with(Dictionary{ { "error", "The scene refers to files that do not exist." }, { "missing", missing } });
		return;
	}
	if (_open(p_call, path)) {
		p_call->succeed(MCPTools::scene_state());
	}
}

static void _tool_scene_save(const Ref<MCPCall> &p_call) {
	Node *root = MCPTools::scene_root(p_call);
	if (!root) {
		return;
	}
	String path = root->get_scene_file_path();
	if (p_call->has("path")) {
		if (!MCPTools::path_arg(p_call, "path", path, true)) {
			return;
		}
		if (path != root->get_scene_file_path() && FileAccess::exists(path)) {
			p_call->fail(vformat("'%s' already exists.", path));
			return;
		}
	}
	if (path.is_empty()) {
		p_call->fail("The scene has never been saved. Give a path.");
		return;
	}
	if (path.get_extension() != "tscn" && path.get_extension() != "scn") {
		p_call->fail("The path of a scene must end with .tscn or .scn.");
		return;
	}
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
	EditorNode::get_singleton()->save_scene_to_path(path, false);
	if (!FileAccess::exists(path) || MCPTools::is_scene_unsaved()) {
		p_call->fail("The editor could not save the scene. See output_read for the reason.");
		return;
	}
	EditorFileSystem::get_singleton()->update_file(path);
	p_call->succeed(Dictionary{ { "saved", path } });
}

void MCPTools::register_scene_tools() {
	add("scene_new", "scenes", MCP_EDIT, "Creates a scene file and opens it in the editor.",
			{ { "path!", "string", "File to create, such as \"res://scenes/player.tscn\"." }, { "root_type", "string", "Type of the root node. Default: Node2D." }, { "root_name", "string", "Default: derived from the file name." }, { "inherits", "string", "Create a scene that inherits from this scene or imported model, instead of using root_type." } }, _tool_scene_new);

	add("scene_open", "scenes", MCP_EDIT, "Opens a scene in the editor, or switches to it if it is already open. The scene and node tools always work on the current scene.", { { "path!", "string", "Scene file." } }, _tool_scene_open);

	add("scene_save", "scenes", MCP_EDIT, "Saves the current scene.", { { "path", "string", "Save it under a new path instead." } }, _tool_scene_save);

	add("scene_close", "scenes", MCP_EDIT, "Closes the current scene.", { { "discard_unsaved", "boolean", "Close it even if there are unsaved changes, which are then lost." } },
			[](const Ref<MCPCall> &p_call) {
				if (!scene_root(p_call)) {
					return;
				}
				if (is_scene_unsaved() && !p_call->flag("discard_unsaved", false)) {
					p_call->fail("The scene has unsaved changes. Use scene_save first, or set discard_unsaved.");
					return;
				}
				EditorInterface::get_singleton()->close_scene();
				p_call->succeed(scene_state());
			});

	add("scene_reload", "scenes", MCP_EDIT, "Loads the current scene again from disk.", { { "discard_unsaved", "boolean", "Reload even if there are unsaved changes, which are then lost." } },
			[](const Ref<MCPCall> &p_call) {
				Node *root = scene_root(p_call);
				if (!root) {
					return;
				}
				if (is_scene_unsaved() && !p_call->flag("discard_unsaved", false)) {
					p_call->fail("The scene has unsaved changes, which would be lost. Set discard_unsaved to reload anyway.");
					return;
				}
				EditorInterface::get_singleton()->reload_scene_from_path(root->get_scene_file_path());
				p_call->succeed(scene_state());
			});

	add("scene_tree", "scenes", MCP_READ, "Shows the nodes of the current scene as a tree with their types, scripts and instanced scenes.",
			{ { "path", "string", "Start at this node. Default: the root." }, { "depth", "integer", "How many levels to show. Default: 10." }, { "expand_instances", "boolean", "Also show the inside of instanced scenes." } },
			[](const Ref<MCPCall> &p_call) {
				Node *node = node_arg(p_call, "path");
				if (!node) {
					return;
				}
				int budget = 3000;
				Dictionary d = MCPJson::describe_node(node, scene_root(p_call), p_call->integer("depth", 10), p_call->flag("expand_instances", false), budget);
				p_call->succeed(Dictionary{ { "scene", scene_state() }, { "tree", d } });
			});

	add("scene_undo", "scenes", MCP_EDIT, "Undoes the last change to the current scene, like Ctrl+Z. This includes changes made by the user.", {},
			[](const Ref<MCPCall> &p_call) {
				if (!scene_root(p_call)) {
					return;
				}
				EditorUndoRedoManager *manager = EditorUndoRedoManager::get_singleton();
				const int history = EditorNode::get_editor_data().get_current_edited_scene_history_id();
				const String action = manager->get_history_undo_redo(history)->get_current_action_name();
				if (!manager->undo_history(history)) {
					p_call->fail("There is nothing to undo.");
					return;
				}
				p_call->succeed(Dictionary{ { "undone", action } });
			});

	add("scene_redo", "scenes", MCP_EDIT, "Repeats the last undone change to the current scene.", {},
			[](const Ref<MCPCall> &p_call) {
				if (!scene_root(p_call)) {
					return;
				}
				EditorUndoRedoManager *manager = EditorUndoRedoManager::get_singleton();
				const int history = EditorNode::get_editor_data().get_current_edited_scene_history_id();
				if (!manager->redo_history(history)) {
					p_call->fail("There is nothing to redo.");
					return;
				}
				p_call->succeed(Dictionary{ { "redone", manager->get_history_undo_redo(history)->get_current_action_name() } });
			});
}
