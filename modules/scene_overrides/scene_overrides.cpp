#include "scene_overrides.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/os/time.h"
#include "editor/editor_data.h"
#include "editor/editor_node.h"
#include "editor/file_system/editor_file_system.h"

static const char *BACKUP_DIR = "res://.godot/scene_overrides_backup";
static constexpr int BACKUPS_KEPT = 20;

static bool _is_within(const Node *p_node, const Node *p_branch) {
	return p_node == p_branch || p_branch->is_ancestor_of(p_node);
}

static bool _is_placement(const StringName &p_property) {
	static const char *names[] = { "transform", "position", "rotation", "scale", "skew", "quaternion", "basis", "rotation_edit_mode", "rotation_order", "layout_mode", "anchors_preset", "size", "grow_horizontal", "grow_vertical", "size_flags_horizontal", "size_flags_vertical", "size_flags_stretch_ratio", "pivot_offset" };
	const String property = p_property;
	for (const char *name : names) {
		if (property == name) {
			return true;
		}
	}
	return property.begins_with("offset_") || property.begins_with("anchor_");
}

static bool _is_open_unsaved(const String &p_path) {
	const int index = EditorNode::get_editor_data().get_edited_scene_from_path(p_path);
	return index >= 0 && EditorNode::get_singleton()->is_scene_unsaved(index);
}

static Node *_instantiate_for_edit(const Ref<PackedScene> &p_scene) {
	Node *root = p_scene->instantiate(PackedScene::GEN_EDIT_STATE_MAIN);
	if (root) {
		root->set_scene_instance_state(Ref<SceneState>()); // It is the scene itself, not an instance of it.
	}
	return root;
}

bool SceneOverrides::can_have_overrides(const Node *p_root, const Node *p_node) {
	if (!p_root || !p_node || p_node == p_root || !p_root->is_ancestor_of(p_node)) {
		return false;
	}
	const Node *parent = p_node->get_parent();
	return p_node->is_instance() || p_node->get_owner() != p_root || (parent != p_root && (parent->is_instance() || parent->get_owner() != p_root));
}

bool SceneOverrides::_depends_on(const String &p_scene, const String &p_target, HashSet<String> &r_checked) {
	if (p_scene == p_target) {
		return true;
	}
	if (r_checked.has(p_scene)) {
		return false;
	}
	r_checked.insert(p_scene);
	List<String> dependencies;
	ResourceLoader::get_dependencies(p_scene, &dependencies);
	for (const String &dependency : dependencies) {
		// Written as "uid::type::path", or as only a path.
		const String path = dependency.contains("::") ? dependency.get_slice("::", dependency.get_slice_count("::") - 1) : dependency;
		const String extension = path.get_extension();
		if ((extension == "tscn" || extension == "scn") && _depends_on(path, p_target, r_checked)) {
			return true;
		}
	}
	return false;
}

bool SceneOverrides::_points_outside(const Node *p_node, const Variant &p_value, const Node *p_instance) {
	if (p_value.get_type() == Variant::NODE_PATH) {
		const NodePath path = p_value;
		if (path.is_empty() || path.is_absolute()) {
			return false;
		}
		const Node *target = p_node->get_node_or_null(NodePath(path.get_names(), false));
		return target && !_is_within(target, p_instance);
	}
	if (p_value.get_type() == Variant::ARRAY) {
		const Array array = p_value;
		for (const Variant &element : array) {
			if (_points_outside(p_node, element, p_instance)) {
				return true;
			}
		}
	}
	return false;
}

String SceneOverrides::_check_value(const Node *p_node, const Variant &p_value, bool p_deferred, const Node *p_instance) {
	if (p_deferred && p_value.get_type() == Variant::DICTIONARY) {
		return "Dictionaries of nodes are not supported.";
	}
	if (_points_outside(p_node, p_value, p_instance)) {
		return vformat("Points to a node outside %s.", p_instance->get_scene_file_path().get_file());
	}
	return String();
}

String SceneOverrides::_check_added(const Node *p_root, const Ref<SceneState> &p_state, const Node *p_added, const Node *p_instance) {
	for (int i = 0; i < p_state->get_node_count(); i++) {
		const Node *node = p_root->get_node_or_null(p_state->get_node_path(i));
		if (!node || !_is_within(node, p_added)) {
			continue;
		}
		HashSet<String> checked;
		if (node->is_instance() && _depends_on(node->get_scene_file_path(), p_instance->get_scene_file_path(), checked)) {
			return vformat("%s would then contain itself.", p_instance->get_scene_file_path().get_file());
		}
		const Vector<String> deferred = p_state->get_node_deferred_nodepath_properties(i);
		for (int j = 0; j < p_state->get_node_property_count(i); j++) {
			const StringName property = p_state->get_node_property_name(i, j);
			const String problem = _check_value(node, p_state->get_node_property_value(i, j), deferred.has(property), p_instance);
			if (!problem.is_empty()) {
				return vformat("%s, %s: %s", node->get_name(), property, problem);
			}
		}
	}
	for (int i = 0; i < p_state->get_connection_count(); i++) {
		const Node *from = p_root->get_node_or_null(p_state->get_connection_source(i));
		const Node *to = p_root->get_node_or_null(p_state->get_connection_target(i));
		if (from && to && _is_within(from, p_added) != _is_within(to, p_added)) {
			return vformat("The signal \"%s\" connects it to a node outside it.", p_state->get_connection_signal(i));
		}
	}
	return String();
}

Vector<SceneOverride> SceneOverrides::collect(Node *p_root, const Ref<SceneState> &p_state, Node *p_scope) {
	Vector<SceneOverride> overrides;
	const Node *added = nullptr;

	for (int i = 1; i < p_state->get_node_count(); i++) {
		const NodePath path = p_state->get_node_path(i);
		Node *node = p_root->get_node_or_null(path);
		if (!node || !_is_within(node, p_scope) || p_state->is_node_instance_placeholder(i) || (added && added->is_ancestor_of(node))) {
			continue;
		}

		const bool own = node->get_owner() == p_root;
		if (own && !(node == p_scope && node->is_instance())) {
			const Node *parent = node->get_parent();
			const Node *instance = parent == p_root ? nullptr : (parent->is_instance() ? parent : (parent->get_owner() != p_root ? parent->get_owner() : nullptr));
			if (instance) {
				added = node;
				SceneOverride change;
				change.kind = SceneOverride::NODE;
				change.node = p_root->get_path_to(node);
				change.target = instance->get_scene_file_path();
				change.target_node = instance->get_path_to(parent);
				change.index = node->get_index();
				change.blocked = _check_added(p_root, p_state, node, instance);
				overrides.push_back(change);
				continue;
			}
		}
		if (own && !node->is_instance()) {
			continue; // A node of this scene, which overrides nothing.
		}

		const Node *nearest = own ? node : node->get_owner();
		const Vector<String> deferred = p_state->get_node_deferred_nodepath_properties(i);
		for (int j = 0; j < p_state->get_node_property_count(i); j++) {
			SceneOverride change;
			change.node = p_root->get_path_to(node);
			change.name = p_state->get_node_property_name(i, j);
			change.value = p_state->get_node_property_value(i, j);
			change.deferred = deferred.has(change.name);
			change.placement = own && _is_placement(change.name);

			// A scene in between that sets the property too would hide a change made further down.
			const Node *instance = nearest;
			for (const Node *outer = nearest->get_owner(); outer && outer != p_root; outer = outer->get_owner()) {
				const Ref<SceneState> state = outer->get_scene_instance_state();
				const int index = state.is_valid() ? state->find_node_by_path(outer->get_path_to(node)) : -1;
				if (index >= 0) {
					bool found = false;
					bool is_node = false;
					state->get_property_value(index, change.name, found, is_node);
					if (found) {
						instance = outer;
					}
				}
			}
			change.target = instance->get_scene_file_path();
			change.target_node = instance->get_path_to(node);
			change.blocked = _check_value(node, change.value, change.deferred, instance);
			overrides.push_back(change);
		}
		for (const StringName &group : p_state->get_node_groups(i)) {
			SceneOverride change;
			change.kind = SceneOverride::GROUP;
			change.node = p_root->get_path_to(node);
			change.name = group;
			change.target = nearest->get_scene_file_path();
			change.target_node = nearest->get_path_to(node);
			overrides.push_back(change);
		}
	}

	for (SceneOverride &change : overrides) {
		const String extension = change.target.get_extension();
		if ((extension != "tscn" && extension != "scn") || FileAccess::exists(change.target + ".import")) {
			change.blocked = vformat("%s is an imported file, which can't be changed.", change.target.get_file());
		}
	}
	return overrides;
}

Vector<SceneOverride> SceneOverrides::collect_edited(Node *p_scope) {
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	ERR_FAIL_COND_V(!can_have_overrides(root, p_scope), Vector<SceneOverride>());
	Ref<PackedScene> packed;
	packed.instantiate();
	ERR_FAIL_COND_V(packed->pack(root) != OK, Vector<SceneOverride>());
	return collect(root, packed->get_state(), p_scope);
}

// Turns stored paths back into nodes, the way instantiating a scene does.
Variant SceneOverrides::_resolve(Node *p_node, const StringName &p_property, const Variant &p_value) {
	if (p_value.get_type() == Variant::ARRAY) {
		const Array paths = p_value;
		Array nodes = Array(p_node->get(p_property)).duplicate();
		nodes.resize(paths.size());
		for (int i = 0; i < paths.size(); i++) {
			nodes.set(i, p_node->get_node_or_null(paths[i]));
		}
		return nodes;
	}
	return p_node->get_node_or_null(p_value);
}

// Builds the changed target scene in memory. Added nodes are moved over from p_source.
String SceneOverrides::_write_target(const String &p_path, const Vector<SceneOverride> &p_overrides, Node *p_source, const Ref<SceneState> &p_state, Ref<PackedScene> &r_packed) {
	const Ref<PackedScene> original = ResourceLoader::load(p_path, "PackedScene", ResourceFormatLoader::CACHE_MODE_IGNORE);
	Node *root = original.is_valid() ? _instantiate_for_edit(original) : nullptr;
	if (!root) {
		return vformat("Could not load %s.", p_path);
	}

	struct NodeReference {
		Node *node = nullptr;
		StringName property;
		Variant value;
	};
	Vector<NodeReference> references;
	HashSet<String> written;
	String error;

	for (const SceneOverride &change : p_overrides) {
		const String place = itos(change.kind) + "|" + String(change.target_node) + "|" + (change.kind == SceneOverride::NODE ? change.node.get_name(change.node.get_name_count() - 1) : change.name);
		Node *node = root->get_node_or_null(change.target_node);
		if (!node) {
			error = vformat("%s has no node \"%s\".", p_path.get_file(), change.target_node);
			break;
		}
		if (written.has(place)) {
			error = vformat("Two instances of %s both change \"%s\". Apply one of them at a time.", p_path.get_file(), change.node);
			break;
		}
		written.insert(place);

		if (change.kind == SceneOverride::GROUP) {
			node->add_to_group(change.name, true);
		} else if (change.kind == SceneOverride::PROPERTY) {
			if (change.deferred) {
				references.push_back({ node, change.name, change.value });
			} else {
				bool valid = false;
				node->set(change.name, change.value, &valid);
				if (!valid) {
					error = vformat("Could not set \"%s\" on \"%s\".", change.name, change.target_node);
					break;
				}
			}
		} else {
			Node *added = p_source->get_node_or_null(change.node);
			ERR_FAIL_NULL_V(added, "An added node is missing.");
			if (node->has_node(NodePath(String(added->get_name())))) {
				error = vformat("%s already has a node \"%s\" there.", p_path.get_file(), added->get_name());
				break;
			}

			Vector<Node *> owned;
			for (int i = 0; i < p_state->get_node_count(); i++) {
				Node *inside = p_source->get_node_or_null(p_state->get_node_path(i));
				if (!inside || !_is_within(inside, added)) {
					continue;
				}
				if (inside->get_owner() == p_source) {
					owned.push_back(inside);
				}
				const Vector<String> deferred = p_state->get_node_deferred_nodepath_properties(i);
				for (int j = 0; j < p_state->get_node_property_count(i); j++) {
					const StringName property = p_state->get_node_property_name(i, j);
					if (deferred.has(property)) {
						references.push_back({ inside, property, p_state->get_node_property_value(i, j) });
					}
				}
			}
			for (Node *inside : owned) {
				inside->set_owner(nullptr);
			}
			added->get_parent()->remove_child(added);
			node->add_child(added);
			node->move_child(added, MIN(change.index, node->get_child_count() - 1));
			for (Node *inside : owned) {
				inside->set_owner(root);
			}
		}
	}

	if (error.is_empty()) {
		for (const NodeReference &reference : references) {
			reference.node->set(reference.property, _resolve(reference.node, reference.property, reference.value));
		}
		r_packed.instantiate();
		if (r_packed->pack(root) != OK) {
			error = vformat("Could not pack %s.", p_path);
		}
	}
	memdelete(root);
	return error;
}

// The scene without the given overrides. Added nodes stay as references to the node that the target
// scene now has, so that everything in this scene that points to them still does.
Dictionary SceneOverrides::_without(const Ref<SceneState> &p_state, const Vector<SceneOverride> &p_overrides) {
	Dictionary bundle = p_state->get_bundled_scene();
	const Vector<String> names = bundle["names"];
	const Vector<int> nodes = bundle["nodes"];
	const Vector<int> connections = bundle["conns"];
	Array variants = Array(bundle["variants"]).duplicate();

	HashSet<String> removed;
	Vector<String> added;
	for (const SceneOverride &change : p_overrides) {
		removed.insert(change.key());
		if (change.kind == SceneOverride::NODE) {
			added.push_back(String(change.node));
		}
	}

	HashSet<int> used;
	Vector<int> result;
	int read = 0;
	for (int i = 0; i < p_state->get_node_count(); i++) {
		const String path = String(p_state->get_node_path(i)).trim_prefix("./");
		bool moved = false;
		for (const String &branch : added) {
			moved = moved || path == branch || path.begins_with(branch + "/");
		}
		const int parent = nodes[read++];
		const int owner = nodes[read++];
		const int type = nodes[read++];
		const int name = nodes[read++];
		const int instance = nodes[read++];
		result.append_array({ parent, moved ? -1 : owner, moved ? (int)SceneState::TYPE_INSTANTIATED : type, name, moved ? -1 : instance });
		if (!moved && instance >= 0) {
			used.insert(instance & SceneState::FLAG_MASK);
		}

		SceneOverride probe;
		probe.node = NodePath(path);
		Vector<int> kept;
		const int property_count = nodes[read++];
		for (int j = 0; j < property_count; j++) {
			const int property = nodes[read++];
			const int value = nodes[read++];
			probe.name = names[property & SceneState::FLAG_PROP_NAME_MASK];
			if (!moved && !removed.has(probe.key())) {
				kept.append_array({ property, value });
				used.insert(value);
			}
		}
		result.push_back(kept.size() / 2);
		result.append_array(kept);

		probe.kind = SceneOverride::GROUP;
		kept.clear();
		const int group_count = nodes[read++];
		for (int j = 0; j < group_count; j++) {
			const int group = nodes[read++];
			probe.name = names[group];
			if (!moved && !removed.has(probe.key())) {
				kept.push_back(group);
			}
		}
		result.push_back(kept.size());
		result.append_array(kept);
	}
	bundle["nodes"] = result;

	// Connections inside an added branch moved with it.
	Vector<int> kept_connections;
	int kept_count = 0;
	read = 0;
	for (int i = 0; i < p_state->get_connection_count(); i++) {
		const int start = read;
		const int bind_count = connections[start + 5];
		read += 6 + bind_count + 1;
		const String from = String(p_state->get_connection_source(i)).trim_prefix("./");
		bool moved = false;
		for (const String &branch : added) {
			moved = moved || from == branch || from.begins_with(branch + "/");
		}
		if (!moved) {
			kept_connections.append_array(connections.slice(start, read));
			kept_count++;
			for (int j = 0; j < bind_count; j++) {
				used.insert(connections[start + 6 + j]);
			}
		}
	}
	bundle["conns"] = kept_connections;
	bundle["conn_count"] = kept_count;

	if (bundle.has("base_scene")) {
		used.insert(bundle["base_scene"]);
	}
	for (int i = 0; i < variants.size(); i++) {
		if (!used.has(i)) {
			variants[i] = Variant();
		}
	}
	bundle["variants"] = variants;
	return bundle;
}

// Updates the loaded copy of a scene file and its tab, if it has one.
void SceneOverrides::_refresh(const String &p_path) {
	const Ref<PackedScene> loaded = ResourceLoader::load(p_path, "PackedScene", ResourceFormatLoader::CACHE_MODE_REPLACE);
	const Ref<PackedScene> cached = ResourceCache::get_ref(p_path);
	if (loaded.is_valid() && cached.is_valid() && cached != loaded) {
		cached->replace_state(loaded->get_state());
		cached->set_last_modified_time(loaded->get_last_modified_time());
	}
	if (EditorNode::get_editor_data().get_edited_scene_from_path(p_path) >= 0) {
		EditorNode::get_singleton()->reload_scene(p_path);
	}
	EditorFileSystem::get_singleton()->update_file(p_path);
}

String SceneOverrides::_restore(const Vector<Saved> &p_files) {
	String error;
	for (const Saved &file : p_files) {
		if (DirAccess::copy_absolute(file.backup, file.path) != OK) {
			error += vformat("Could not restore %s. Its backup is %s.\n", file.path, file.backup);
		}
	}
	for (const Saved &file : p_files) {
		_refresh(file.path);
	}
	return error.strip_edges();
}

static String _new_backup_dir() {
	const String base = ProjectSettings::get_singleton()->globalize_path(BACKUP_DIR);
	Ref<DirAccess> dir = DirAccess::create(DirAccess::ACCESS_FILESYSTEM);
	if (dir->change_dir(base) == OK) {
		PackedStringArray old = dir->get_directories(); // Named by time, so sorting puts the oldest first.
		old.sort();
		for (int i = 0; i <= old.size() - BACKUPS_KEPT; i++) {
			if (dir->change_dir(base.path_join(old[i])) == OK) {
				dir->erase_contents_recursive();
				dir->change_dir(base);
				dir->remove(old[i]);
			}
		}
	}
	const String stamp = Time::get_singleton()->get_datetime_string_from_system().replace_char(':', '-');
	String path = base.path_join(stamp);
	for (int i = 2; DirAccess::exists(path); i++) {
		path = base.path_join(vformat("%s_%02d", stamp, i));
	}
	return DirAccess::make_dir_recursive_absolute(path) == OK ? path : String();
}

String SceneOverrides::apply(const NodePath &p_scope, const HashSet<String> &p_keys) {
	EditorNode *editor = EditorNode::get_singleton();
	Node *edited = editor->get_edited_scene();
	if (!edited || p_keys.is_empty()) {
		return "Nothing to apply.";
	}
	const String source_path = edited->get_scene_file_path();
	if (source_path.is_empty()) {
		return "Save this scene first.";
	}
	if (!can_have_overrides(edited, edited->get_node_or_null(p_scope))) {
		return "The selected node is gone.";
	}

	editor->save_scene_to_path(source_path, false);
	if (editor->is_scene_unsaved(EditorNode::get_editor_data().get_edited_scene())) {
		return vformat("Could not save %s.", source_path);
	}

	// Work on private copies, so that nothing changes in the editor or on disk until all of it succeeded.
	const Ref<PackedScene> source = ResourceLoader::load(source_path, "PackedScene", ResourceFormatLoader::CACHE_MODE_IGNORE);
	Node *root = source.is_valid() ? _instantiate_for_edit(source) : nullptr;
	if (!root) {
		return vformat("Could not load %s.", source_path);
	}

	String error;
	Vector<SceneOverride> chosen;
	HashMap<String, Vector<SceneOverride>> by_target;
	Node *scope = root->get_node_or_null(p_scope);
	if (scope) {
		for (const SceneOverride &change : collect(root, source->get_state(), scope)) {
			if (!p_keys.has(change.key())) {
				continue;
			}
			if (!change.blocked.is_empty()) {
				error = vformat("%s: %s", change.node, change.blocked);
			} else if (_is_open_unsaved(change.target)) {
				error = vformat("%s is open with unsaved changes. Save or close it first.", change.target.get_file());
			}
			chosen.push_back(change);
			by_target[change.target].push_back(change);
		}
	}
	if (error.is_empty() && chosen.size() != (int)p_keys.size()) {
		error = "The scene changed in the meantime. Try again.";
	}

	HashMap<String, Ref<PackedScene>> results;
	Dictionary remaining;
	if (error.is_empty()) {
		remaining = _without(source->get_state(), chosen); // Before added nodes leave the tree.
		for (const KeyValue<String, Vector<SceneOverride>> &E : by_target) {
			Ref<PackedScene> packed;
			error = _write_target(E.key, E.value, root, source->get_state(), packed);
			if (!error.is_empty()) {
				break;
			}
			results[E.key] = packed;
		}
	}
	memdelete(root);
	if (!error.is_empty()) {
		return error;
	}

	const String backup_dir = _new_backup_dir();
	if (backup_dir.is_empty()) {
		return "Could not create a backup folder, so nothing was changed.";
	}
	Vector<Saved> files;
	Vector<String> paths;
	for (const KeyValue<String, Ref<PackedScene>> &E : results) {
		paths.push_back(E.key);
	}
	paths.push_back(source_path);
	for (const String &path : paths) {
		Saved file;
		file.path = path;
		file.backup = backup_dir.path_join(path.trim_prefix("res://").replace_char('/', '+'));
		if (DirAccess::copy_absolute(path, file.backup) != OK) {
			return vformat("Could not back up %s, so nothing was changed.", path);
		}
		files.push_back(file);
	}

	for (const KeyValue<String, Ref<PackedScene>> &E : results) {
		if (ResourceSaver::save(E.value, E.key) != OK) {
			return vformat("Could not save %s, so the scenes were restored.\n%s", E.key, _restore(files)).strip_edges();
		}
	}
	Ref<PackedScene> reduced;
	reduced.instantiate();
	reduced->get_state()->set_bundled_scene(remaining);
	if (ResourceSaver::save(reduced, source_path) != OK) {
		return vformat("Could not save %s, so the scenes were restored.\n%s", source_path, _restore(files)).strip_edges();
	}
	reduced.unref();
	results.clear();

	for (const String &path : paths) {
		_refresh(path);
	}
	// Saving once more drops the references that were only needed to load it.
	editor->save_scene_to_path(source_path, false);

	Node *reloaded = editor->get_edited_scene();
	scope = reloaded ? reloaded->get_node_or_null(p_scope) : nullptr;
	int left = 0;
	if (scope && can_have_overrides(reloaded, scope)) {
		for (const SceneOverride &change : collect_edited(scope)) {
			left += p_keys.has(change.key()) ? 1 : 0;
		}
	}
	if (!scope || left > 0) {
		return vformat("The result did not match, so the scenes were restored.\n%s", _restore(files)).strip_edges();
	}

	for (Saved &file : files) {
		file.md5_after = FileAccess::get_md5(file.path);
	}
	last_apply = files;
	return String();
}

String SceneOverrides::undo() {
	if (last_apply.is_empty()) {
		return "Nothing to undo.";
	}
	for (const Saved &file : last_apply) {
		if (_is_open_unsaved(file.path) || FileAccess::get_md5(file.path) != file.md5_after) {
			return vformat("%s has changed since then. Its backup is %s.", file.path.get_file(), file.backup);
		}
	}
	const String error = _restore(last_apply);
	last_apply.clear();
	return error;
}
