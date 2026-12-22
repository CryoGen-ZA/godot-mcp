#include "mcp_tools.h"

#include "../runtime/mcp_json.h"

#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "editor/debugger/editor_debugger_node.h"
#include "editor/docks/scene_tree_dock.h"
#include "editor/editor_data.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "scene/2d/node_2d.h"
#include "scene/3d/node_3d.h"
#include "scene/gui/control.h"
#include "scene/main/node.h"
#include "scene/resources/packed_scene.h"

static String _path_of(Node *p_node) {
	return String(EditorNode::get_singleton()->get_edited_scene()->get_path_to(p_node));
}

// Nodes inside an instanced scene are saved in that scene, so changes to them here would be lost.
static bool _check_editable(const Ref<MCPCall> &p_call, Node *p_node) {
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	Node *owner = p_node->get_owner();
	if (p_node == root || owner == root) {
		return true;
	}
	if (owner && root->is_editable_instance(owner)) {
		return true;
	}
	p_call->fail(vformat("'%s' is inside the instanced scene '%s'. Open that scene to edit it.", _path_of(p_node), owner ? owner->get_scene_file_path() : String()));
	return false;
}

static bool _check_structure(const Ref<MCPCall> &p_call, Node *p_node, const String &p_verb) {
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (p_node == root) {
		p_call->fail(vformat("The root node cannot be %s.", p_verb));
		return false;
	}
	if (p_node->get_owner() != root) {
		p_call->fail(vformat("'%s' belongs to an instanced scene, so it cannot be %s here.", _path_of(p_node), p_verb));
		return false;
	}
	Ref<SceneState> inherited = root->get_scene_inherited_state();
	if (inherited.is_valid() && inherited->find_node_by_path(root->get_path_to(p_node)) >= 0) {
		p_call->fail(vformat("'%s' comes from the inherited scene, so it cannot be %s here.", _path_of(p_node), p_verb));
		return false;
	}
	return true;
}

static Array _owned_nodes(Node *p_node) {
	List<Node *> owned;
	p_node->get_owned_by(p_node->get_owner(), &owned);
	Array out;
	for (Node *node : owned) {
		out.push_back(node);
	}
	return out;
}

static void _tool_node_add(const Ref<MCPCall> &p_call) {
	Node *parent = MCPTools::node_arg(p_call, "parent");
	if (!parent) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (parent != root && parent->get_owner() != root && !root->is_editable_instance(parent->get_owner())) {
		_check_editable(p_call, parent);
		return;
	}
	Node *node = nullptr;
	if (p_call->has("scene")) {
		String path;
		if (!MCPTools::path_arg(p_call, "scene", path)) {
			return;
		}
		if (path == root->get_scene_file_path()) {
			p_call->fail("A scene cannot contain itself.");
			return;
		}
		Ref<PackedScene> scene = ResourceLoader::exists(path) ? Ref<PackedScene>(ResourceLoader::load(path)) : Ref<PackedScene>();
		if (scene.is_null()) {
			p_call->fail(vformat("'%s' is not a scene.", path));
			return;
		}
		node = scene->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE);
		if (!node) {
			p_call->fail(vformat("'%s' could not be instantiated.", path));
			return;
		}
	} else if (p_call->has("type")) {
		const String type = p_call->text("type");
		Ref<Script> script;
		String native = type;
		if (!ClassDB::class_exists(type) && ScriptServer::is_global_class(type)) {
			script = ResourceLoader::load(ScriptServer::get_global_class_path(type), "Script");
			native = script.is_valid() ? String(script->get_instance_base_type()) : String();
		}
		Object *obj = ClassDB::class_exists(native) && ClassDB::can_instantiate(native) ? ClassDB::instantiate(native) : nullptr;
		node = Object::cast_to<Node>(obj);
		if (!node) {
			if (obj && !Object::cast_to<RefCounted>(obj)) {
				memdelete(obj);
			}
			p_call->fail(vformat("'%s' is not a node type that can be created.", type));
			return;
		}
		node->set_name(type);
		if (script.is_valid()) {
			node->set_script(script);
		}
	} else {
		p_call->fail("Give a type or a scene.");
		return;
	}
	if (p_call->has("name")) {
		node->set_name(p_call->text("name").validate_node_name());
	}
	// Set properties before the node is added, so that adding it with its values is one undo step.
	// Paths to other nodes need the node to be in the tree; those can be set with node_set.
	Dictionary applied;
	String error;
	if (!MCPJson::set_properties(node, p_call->args.get("properties", Dictionary()), root, applied, error)) {
		memdelete(node);
		p_call->fail(error);
		return;
	}
	node->set_name(parent->validate_child_name(node));

	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Add %s", node->get_name()), UndoRedo::MERGE_DISABLE, parent);
	undo->add_do_method(parent, "add_child", node, true);
	if (p_call->has("index")) {
		undo->add_do_method(parent, "move_child", node, (int)CLAMP(p_call->integer("index", 0), 0, parent->get_child_count(false)));
	}
	undo->add_do_method(node, "set_owner", root);
	undo->add_do_reference(node);
	undo->add_undo_method(parent, "remove_child", node);
	EditorDebuggerNode *debugger = EditorDebuggerNode::get_singleton();
	if (p_call->has("scene")) {
		undo->add_do_method(debugger, "live_debug_instantiate_node", root->get_path_to(parent), node->get_scene_file_path(), node->get_name());
	} else {
		undo->add_do_method(debugger, "live_debug_create_node", root->get_path_to(parent), node->get_class(), node->get_name());
	}
	undo->add_undo_method(debugger, "live_debug_remove_node", NodePath(String(root->get_path_to(parent)).path_join(node->get_name())));
	undo->commit_action();

	Dictionary d{ { "path", _path_of(node) }, { "type", node->get_class() } };
	if (!applied.is_empty()) {
		d["properties"] = applied;
	}
	p_call->succeed(d);
}

static void _tool_node_delete(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_structure(p_call, node, "deleted")) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	Node *parent = node->get_parent();
	const String path = _path_of(node);
	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	EditorDebuggerNode *debugger = EditorDebuggerNode::get_singleton();
	undo->create_action(vformat("Delete %s", node->get_name()), UndoRedo::MERGE_DISABLE, node);
	undo->add_do_method(parent, "remove_child", node);
	undo->add_undo_method(parent, "add_child", node, true);
	undo->add_undo_method(parent, "move_child", node, node->get_index(false));
	for (const Variant &owned : _owned_nodes(node)) {
		undo->add_undo_method(Object::cast_to<Node>(owned), "set_owner", root);
	}
	undo->add_undo_reference(node);
	undo->add_do_method(debugger, "live_debug_remove_and_keep_node", root->get_path_to(node), node->get_instance_id());
	undo->add_undo_method(debugger, "live_debug_restore_node", node->get_instance_id(), root->get_path_to(parent), node->get_index(false));

	EditorNode::get_singleton()->get_editor_selection()->clear();
	EditorNode::get_singleton()->push_item(nullptr);
	undo->commit_action();
	p_call->succeed(Dictionary{ { "deleted", path } });
}

static void _tool_node_move(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_structure(p_call, node, "moved")) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	Node *old_parent = node->get_parent();
	Node *parent = p_call->has("new_parent") ? MCPTools::node_arg(p_call, "new_parent") : old_parent;
	if (!parent) {
		return;
	}
	if (parent == node || node->is_ancestor_of(parent)) {
		p_call->fail("A node cannot be moved into itself.");
		return;
	}
	if (parent != root && parent->get_owner() != root) {
		_check_editable(p_call, parent);
		if (p_call->finished) {
			return;
		}
	}
	const bool reparent = parent != old_parent;
	const int last = parent->get_child_count(false) - (reparent ? 0 : 1);
	const int index = p_call->has("index") ? (int)CLAMP(p_call->integer("index", 0), 0, last) : last;

	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Move %s", node->get_name()), UndoRedo::MERGE_DISABLE, node);
	if (!reparent) {
		undo->add_do_method(parent, "move_child", node, index);
		undo->add_undo_method(parent, "move_child", node, node->get_index(false));
		undo->commit_action();
		p_call->succeed(Dictionary{ { "path", _path_of(node) }, { "index", node->get_index(false) } });
		return;
	}

	SceneTreeDock *dock = SceneTreeDock::get_singleton();
	HashMap<Node *, NodePath> renames;
	dock->fill_path_renames(node, parent, &renames);
	const Array owned = _owned_nodes(node);
	const StringName old_name = node->get_name();
	const String new_name = parent->validate_child_name(node);

	undo->add_do_method(old_parent, "remove_child", node);
	undo->add_do_method(parent, "add_child", node, true);
	undo->add_do_method(parent, "move_child", node, index);
	for (const Variant &item : owned) {
		undo->add_do_method(Object::cast_to<Node>(item), "set_owner", root);
	}
	const bool keep = p_call->flag("keep_global_transform", true);
	if (keep) {
		if (Node2D *node_2d = Object::cast_to<Node2D>(node)) {
			undo->add_do_method(node, "set_global_transform", node_2d->get_global_transform());
		} else if (Node3D *node_3d = Object::cast_to<Node3D>(node)) {
			undo->add_do_method(node, "set_global_transform", node_3d->get_global_transform());
		} else if (Control *control = Object::cast_to<Control>(node)) {
			undo->add_do_method(node, "set_global_position", control->get_global_position());
		}
	}
	undo->add_undo_method(parent, "remove_child", node);
	undo->add_undo_method(node, "set_name", old_name);
	undo->add_undo_method(old_parent, "add_child", node, true);
	undo->add_undo_method(old_parent, "move_child", node, node->get_index(false));
	for (const Variant &item : owned) {
		undo->add_undo_method(Object::cast_to<Node>(item), "set_owner", root);
	}
	if (keep) {
		if (Node2D *node_2d = Object::cast_to<Node2D>(node)) {
			undo->add_undo_method(node, "set_transform", node_2d->get_transform());
		} else if (Node3D *node_3d = Object::cast_to<Node3D>(node)) {
			undo->add_undo_method(node, "set_transform", node_3d->get_transform());
		} else if (Control *control = Object::cast_to<Control>(node)) {
			undo->add_undo_method(node, "_edit_set_state", control->_edit_get_state());
		}
	}
	if (new_name == String(old_name)) {
		// Keeps exported node references and animation tracks pointing at the node.
		dock->perform_node_renames(nullptr, &renames);
	}
	EditorDebuggerNode *debugger = EditorDebuggerNode::get_singleton();
	undo->add_do_method(debugger, "live_debug_reparent_node", root->get_path_to(node), root->get_path_to(parent), new_name, index);
	undo->add_undo_method(debugger, "live_debug_reparent_node", NodePath(String(root->get_path_to(parent)).path_join(new_name)), root->get_path_to(old_parent), old_name, node->get_index(false));
	undo->commit_action();
	p_call->succeed(Dictionary{ { "path", _path_of(node) }, { "index", node->get_index(false) } });
}

static void _tool_node_rename(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (node != root && !_check_structure(p_call, node, "renamed")) {
		return;
	}
	const String wanted = p_call->text("name").validate_node_name();
	if (wanted.is_empty()) {
		p_call->fail("The name is empty or has only characters that node names cannot contain.");
		return;
	}
	if (node != root) {
		Node *sibling = node->get_parent()->get_node_or_null(NodePath(wanted));
		if (sibling && sibling != node) {
			p_call->fail(vformat("There is already a node named '%s' there.", wanted));
			return;
		}
	}
	const String old_name = node->get_name();
	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Rename %s", old_name), UndoRedo::MERGE_DISABLE, node);
	undo->add_do_method(node, "set_name", wanted);
	undo->add_undo_method(node, "set_name", old_name);
	if (node != root) {
		HashMap<Node *, NodePath> renames;
		node->set_name(wanted);
		SceneTreeDock::get_singleton()->fill_path_renames(node, node->get_parent(), &renames);
		node->set_name(old_name);
		SceneTreeDock::get_singleton()->perform_node_renames(nullptr, &renames);
	}
	undo->commit_action();
	p_call->succeed(Dictionary{ { "path", _path_of(node) } });
}

static void _tool_node_duplicate(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_structure(p_call, node, "duplicated")) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	Node *parent = node->get_parent();
	HashMap<const Node *, Node *> map;
	Node *copy = node->duplicate_from_editor(map);
	if (!copy) {
		p_call->fail("The node could not be duplicated.");
		return;
	}
	if (p_call->has("name")) {
		copy->set_name(p_call->text("name").validate_node_name());
	}
	copy->set_name(parent->validate_child_name(copy));

	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Duplicate %s", node->get_name()), UndoRedo::MERGE_DISABLE, node);
	undo->add_do_method(node, "add_sibling", copy, true);
	for (const Variant &item : _owned_nodes(node)) {
		Node *original = Object::cast_to<Node>(item);
		if (map.has(original)) {
			undo->add_do_method(map[original], "set_owner", root);
		}
	}
	undo->add_do_method(copy, "set_owner", root);
	undo->add_do_reference(copy);
	undo->add_undo_method(parent, "remove_child", copy);
	undo->add_do_method(EditorDebuggerNode::get_singleton(), "live_debug_duplicate_node", root->get_path_to(node), copy->get_name());
	undo->add_undo_method(EditorDebuggerNode::get_singleton(), "live_debug_remove_node", NodePath(String(root->get_path_to(parent)).path_join(copy->get_name())));
	undo->commit_action();
	p_call->succeed(Dictionary{ { "path", _path_of(copy) } });
}

static void _tool_node_set(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_editable(p_call, node)) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	const Dictionary properties = p_call->args["properties"];
	if (properties.has("name")) {
		p_call->fail("Use node_rename to change the name.");
		return;
	}
	if (properties.has("script")) {
		p_call->fail("Use node_set_script to change the script.");
		return;
	}

	struct Change {
		Object *target = nullptr;
		StringName property;
		Variant before;
	};
	// Apply one after the other, as later values may depend on earlier ones, and put everything
	// back if one is wrong. Then record the whole set as a single undo step.
	Vector<Change> changes;
	String error;
	for (const KeyValue<Variant, Variant> &kv : properties) {
		Change change;
		Variant value;
		if (!MCPJson::prepare_set(node, kv.key, kv.value, root, change.target, change.property, value, error)) {
			break;
		}
		change.before = change.target->get(change.property);
		bool valid = false;
		change.target->set(change.property, value, &valid);
		if (!valid) {
			error = vformat("The engine rejected the value for '%s'.", kv.key);
			break;
		}
		changes.push_back(change);
	}
	Vector<Variant> after;
	for (const Change &change : changes) {
		after.push_back(change.target->get(change.property));
	}
	for (int i = changes.size() - 1; i >= 0; i--) {
		changes[i].target->set(changes[i].property, changes[i].before);
	}
	if (!error.is_empty()) {
		p_call->fail(error + " Nothing was changed.");
		return;
	}
	if (changes.is_empty()) {
		p_call->fail("No properties were given.");
		return;
	}

	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Set %s on %s", changes.size() == 1 ? String(changes[0].property) : String("properties"), node->get_name()), UndoRedo::MERGE_DISABLE, node);
	for (int i = 0; i < changes.size(); i++) {
		// Resources saved in their own file have a separate history; keep the change in this scene's.
		if (Resource *resource = Object::cast_to<Resource>(changes[i].target)) {
			if (!resource->is_built_in()) {
				undo->force_fixed_history();
			}
		}
	}
	for (int i = 0; i < changes.size(); i++) {
		undo->add_do_property(changes[i].target, changes[i].property, after[i]);
	}
	for (int i = changes.size() - 1; i >= 0; i--) {
		undo->add_undo_property(changes[i].target, changes[i].property, changes[i].before);
	}
	undo->commit_action();

	Dictionary now;
	for (const KeyValue<Variant, Variant> &kv : properties) {
		Variant value;
		MCPJson::get_property(node, kv.key, value, error);
		now[kv.key] = MCPJson::encode(value);
	}
	p_call->succeed(Dictionary{ { "path", _path_of(node) }, { "properties", now } });
}

static void _tool_node_set_script(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_editable(p_call, node)) {
		return;
	}
	Ref<Script> script;
	if (!p_call->text("script").is_empty()) {
		String path;
		if (!MCPTools::path_arg(p_call, "script", path)) {
			return;
		}
		script = ResourceLoader::exists(path) ? Ref<Script>(ResourceLoader::load(path)) : Ref<Script>();
		if (script.is_null()) {
			p_call->fail(vformat("'%s' is not a script.", path));
			return;
		}
		if (!script->is_script_valid()) {
			p_call->fail(vformat("'%s' has errors. See script_check.", path));
			return;
		}
		if (!ClassDB::is_parent_class(node->get_class_name(), script->get_instance_base_type())) {
			p_call->fail(vformat("The script extends %s, but the node is a %s.", script->get_instance_base_type(), node->get_class()));
			return;
		}
	}
	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Set script of %s", node->get_name()), UndoRedo::MERGE_DISABLE, node);
	undo->add_do_method(node, "set_script", script);
	undo->add_undo_method(node, "set_script", node->get_script());
	undo->commit_action();
	p_call->succeed(Dictionary{ { "path", _path_of(node) }, { "script", script.is_valid() ? Variant(script->get_path()) : Variant() } });
}

static void _tool_node_groups(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node || !_check_editable(p_call, node)) {
		return;
	}
	const Array add = p_call->args.get("add", Array());
	const Array remove = p_call->args.get("remove", Array());
	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat("Change groups of %s", node->get_name()), UndoRedo::MERGE_DISABLE, node);
	for (const Variant &group : add) {
		if (!String(group).is_empty() && !node->is_in_group(group)) {
			undo->add_do_method(node, "add_to_group", group, true);
			undo->add_undo_method(node, "remove_from_group", group);
		}
	}
	for (const Variant &group : remove) {
		if (node->is_in_group(group)) {
			undo->add_do_method(node, "remove_from_group", group);
			undo->add_undo_method(node, "add_to_group", group, true);
		}
	}
	undo->commit_action();
	Array groups;
	List<Node::GroupInfo> list;
	node->get_groups(&list);
	for (const Node::GroupInfo &group : list) {
		if (group.persistent) {
			groups.push_back(group.name);
		}
	}
	p_call->succeed(Dictionary{ { "path", _path_of(node) }, { "groups", groups } });
}

static void _tool_signal_list(const Ref<MCPCall> &p_call) {
	Node *node = MCPTools::node_arg(p_call, "path");
	if (!node) {
		return;
	}
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	List<MethodInfo> signals;
	node->get_signal_list(&signals);
	Array names;
	Array connections;
	for (const MethodInfo &signal : signals) {
		Vector<String> args;
		for (const PropertyInfo &arg : signal.arguments) {
			args.push_back(arg.name + ": " + (arg.type == Variant::NIL ? String("Variant") : (arg.type == Variant::OBJECT && !String(arg.class_name).is_empty() ? String(arg.class_name) : Variant::get_type_name(arg.type))));
		}
		names.push_back(signal.name + "(" + String(", ").join(args) + ")");
		List<Object::Connection> list;
		node->get_signal_connection_list(signal.name, &list);
		for (const Object::Connection &connection : list) {
			Node *target = Object::cast_to<Node>(connection.callable.get_object());
			if ((connection.flags & Object::CONNECT_PERSIST) && target && (target == root || root->is_ancestor_of(target))) {
				connections.push_back(Dictionary{ { "signal", signal.name }, { "target", root->get_path_to(target) }, { "method", connection.callable.get_method() } });
			}
		}
	}
	p_call->succeed(Dictionary{ { "signals", names }, { "connections", connections } });
}

static void _change_connection(const Ref<MCPCall> &p_call, bool p_connect) {
	Node *source = MCPTools::node_arg(p_call, "path");
	if (!source || !_check_editable(p_call, source)) {
		return;
	}
	Node *target = MCPTools::node_arg(p_call, "target");
	if (!target) {
		return;
	}
	const StringName signal = p_call->text("signal");
	const StringName method = p_call->text("method");
	if (!source->has_signal(signal)) {
		p_call->fail(vformat("%s has no signal '%s'. See signal_list.", _path_of(source), signal));
		return;
	}
	const Callable callable(target, method);
	const bool connected = source->is_connected(signal, callable);
	if (connected == p_connect) {
		p_call->fail(p_connect ? "This connection already exists." : "There is no such connection.");
		return;
	}
	if (p_connect) {
		// Scripts of the game do not run in the editor, so ask the script itself.
		Ref<Script> script = target->get_script();
		if (!target->has_method(method) && (script.is_null() || !script->has_method(method))) {
			p_call->fail(vformat("%s has no method '%s'. Add it to its script first.", _path_of(target), method));
			return;
		}
	}
	EditorUndoRedoManager *undo = EditorUndoRedoManager::get_singleton();
	undo->create_action(vformat(p_connect ? "Connect %s" : "Disconnect %s", signal), UndoRedo::MERGE_DISABLE, source);
	if (p_connect) {
		undo->add_do_method(source, "connect", signal, callable, (int)Object::CONNECT_PERSIST);
		undo->add_undo_method(source, "disconnect", signal, callable);
	} else {
		undo->add_do_method(source, "disconnect", signal, callable);
		undo->add_undo_method(source, "connect", signal, callable, (int)Object::CONNECT_PERSIST);
	}
	undo->commit_action();
	if (source->is_connected(signal, callable) != p_connect) {
		p_call->fail("The engine rejected the change. See output_read for the reason.");
		return;
	}
	p_call->succeed(Dictionary{ { "from", _path_of(source) }, { "signal", signal }, { "target", _path_of(target) }, { "method", method } });
}

void MCPTools::register_node_tools() {
	add("node_add", "nodes", MCP_EDIT, "Adds a node, or an instance of another scene, to the current scene.",
			{ { "parent", "string", "Parent node. Default: the root." }, { "type", "string", "Node class, such as \"Sprite2D\", or the class_name of a script." }, { "scene", "string", "Scene file to instance, instead of a type." }, { "name", "string", "Default: the type." }, { "properties", "object", "Initial property values, such as {\"position\": [10, 20], \"shape\": {\"_class\": \"CircleShape2D\", \"radius\": 8}}." }, { "index", "integer", "Position among the children. Default: last." } }, _tool_node_add);

	add("node_get", "nodes", MCP_READ, "Shows the properties and groups of a node in the current scene.",
			{ { "path!", "string", "Node path relative to the root." }, { "all", "boolean", "Include properties that have their default value." } },
			[](const Ref<MCPCall> &p_call) {
				Node *node = node_arg(p_call, "path");
				if (!node) {
					return;
				}
				Dictionary d{ { "path", _path_of(node) }, { "type", node->get_class() }, { "properties", MCPJson::get_properties(node, p_call->flag("all", false)) } };
				Array groups;
				List<Node::GroupInfo> list;
				node->get_groups(&list);
				for (const Node::GroupInfo &group : list) {
					if (group.persistent) {
						groups.push_back(group.name);
					}
				}
				d["groups"] = groups;
				d["unique_name"] = node->is_unique_name_in_owner();
				p_call->succeed(d);
			});

	add("node_set", "nodes", MCP_EDIT, "Changes properties of a node as one undoable step. If one value is wrong, nothing is changed.",
			{ { "path!", "string", "Node path." }, { "properties!", "object", "New values by name. Parts work too: \"position:x\", \"material:albedo_color\"." } }, _tool_node_set);

	add("node_delete", "nodes", MCP_EDIT, "Deletes a node and its children from the current scene.", { { "path!", "string", "Node path." } }, _tool_node_delete);

	add("node_rename", "nodes", MCP_EDIT, "Renames a node and updates references to it within the scene. Paths written in scripts are not changed.", { { "path!", "string", "Node path." }, { "name!", "string", "New name." } }, _tool_node_rename);

	add("node_move", "nodes", MCP_EDIT, "Moves a node to another parent, or to another position among its siblings.",
			{ { "path!", "string", "Node path." }, { "new_parent", "string", "Default: keep the parent." }, { "index", "integer", "Position among the children. Default: last." }, { "keep_global_transform", "boolean", "Stay at the same place in the world. Default: true." } }, _tool_node_move);

	add("node_duplicate", "nodes", MCP_EDIT, "Duplicates a node with its children, next to the original.", { { "path!", "string", "Node path." }, { "name", "string", "Name of the copy." } }, _tool_node_duplicate);

	add("node_set_script", "nodes", MCP_EDIT, "Attaches a script to a node, or removes it.", { { "path!", "string", "Node path." }, { "script!", "string", "Script file. Empty to remove the script." } }, _tool_node_set_script);

	add("node_set_groups", "nodes", MCP_EDIT, "Adds a node to groups or removes it from groups.", { { "path!", "string", "Node path." }, { "add", "string[]", "Groups to add." }, { "remove", "string[]", "Groups to remove." } }, _tool_node_groups);

	add("node_select", "nodes", MCP_EDIT, "Selects nodes in the editor, for example to show them to the user.", { { "paths!", "string[]", "Node paths. Empty to clear the selection." } },
			[](const Ref<MCPCall> &p_call) {
				Node *root = scene_root(p_call);
				if (!root) {
					return;
				}
				Vector<Node *> nodes;
				for (const Variant &path : (Array)p_call->args["paths"]) {
					String error;
					Node *node = MCPJson::find_node(path, root, error);
					if (!node) {
						p_call->fail(error);
						return;
					}
					nodes.push_back(node);
				}
				EditorSelection *selection = EditorNode::get_singleton()->get_editor_selection();
				selection->clear();
				for (Node *node : nodes) {
					selection->add_node(node);
				}
				if (nodes.size() == 1) {
					EditorNode::get_singleton()->push_item(nodes[0]);
				}
				p_call->succeed(Dictionary{ { "selected", nodes.size() } });
			});

	add("signal_list", "nodes", MCP_READ, "Lists the signals of a node and the connections saved in the scene.", { { "path!", "string", "Node path." } }, _tool_signal_list);

	add("signal_connect", "nodes", MCP_EDIT, "Connects a signal of a node to a method of another node. The connection is saved in the scene.",
			{ { "path!", "string", "Node that emits the signal." }, { "signal!", "string", "Signal name." }, { "target!", "string", "Node that receives it." }, { "method!", "string", "Method of the target's script." } },
			[](const Ref<MCPCall> &p_call) { _change_connection(p_call, true); });

	add("signal_disconnect", "nodes", MCP_EDIT, "Removes a signal connection from the scene.",
			{ { "path!", "string", "Node that emits the signal." }, { "signal!", "string", "Signal name." }, { "target!", "string", "Node that receives it." }, { "method!", "string", "Method name." } },
			[](const Ref<MCPCall> &p_call) { _change_connection(p_call, false); });
}
