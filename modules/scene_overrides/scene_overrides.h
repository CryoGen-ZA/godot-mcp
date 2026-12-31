#pragma once

#include "scene/resources/packed_scene.h"

// One change that a scene makes to a scene instanced inside it.
struct SceneOverride {
	enum Kind {
		PROPERTY,
		GROUP,
		NODE, // A node added below the instance, with everything under it.
	};

	Kind kind = PROPERTY;
	NodePath node; // In the scene that holds the override.
	StringName name; // Property or group. Empty for nodes.
	Variant value;
	bool deferred = false; // The value holds paths that stand for nodes.
	String target; // The scene file the change belongs in.
	NodePath target_node; // In the target scene. For an added node, its parent.
	int index = -1;
	bool placement = false; // Where this one instance stands, which is rarely meant for all of them.
	String blocked; // Why it can't be applied. Empty if it can.

	String key() const { return itos(kind) + "|" + String(node) + "|" + String(name); }
};

// Finds the overrides of instanced scenes and moves them into the scenes they override.
class SceneOverrides {
	struct Saved {
		String path;
		String backup;
		String md5_after;
	};
	static inline Vector<Saved> last_apply;

	static bool _depends_on(const String &p_scene, const String &p_target, HashSet<String> &r_checked);
	static bool _points_outside(const Node *p_node, const Variant &p_value, const Node *p_instance);
	static String _check_value(const Node *p_node, const Variant &p_value, bool p_deferred, const Node *p_instance);
	static String _check_added(const Node *p_root, const Ref<SceneState> &p_state, const Node *p_added, const Node *p_instance);
	static Variant _resolve(Node *p_node, const StringName &p_property, const Variant &p_value);
	static String _write_target(const String &p_path, const Vector<SceneOverride> &p_overrides, Node *p_source, const Ref<SceneState> &p_state, Ref<PackedScene> &r_packed);
	static Dictionary _without(const Ref<SceneState> &p_state, const Vector<SceneOverride> &p_overrides);
	static void _refresh(const String &p_path);
	static String _restore(const Vector<Saved> &p_files);

public:
	static bool can_have_overrides(const Node *p_root, const Node *p_node);
	static Vector<SceneOverride> collect(Node *p_root, const Ref<SceneState> &p_state, Node *p_scope);
	// The overrides in the open scene, including unsaved ones.
	static Vector<SceneOverride> collect_edited(Node *p_scope);
	// Saves the open scene and the target scenes. Returns an error message, or nothing on success.
	static String apply(const NodePath &p_scope, const HashSet<String> &p_keys);
	static bool can_undo() { return !last_apply.is_empty(); }
	static String undo();
};
