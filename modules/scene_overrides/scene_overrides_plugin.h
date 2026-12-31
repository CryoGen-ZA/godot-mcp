#pragma once

#include "scene_overrides.h"

#include "editor/inspector/editor_context_menu_plugin.h"
#include "editor/inspector/editor_inspector.h"
#include "editor/plugins/editor_plugin.h"

class ConfirmationDialog;
class Label;
class Tree;

// "Apply Overrides..." in the menu of the scene tree.
class SceneOverridesMenu : public EditorContextMenuPlugin {
	GDSOFTCLASS(SceneOverridesMenu, EditorContextMenuPlugin);

public:
	virtual void get_options(const OptionsData &p_data) override;
};

// The same command as a button at the top of the inspector, for instanced scenes.
class SceneOverridesInspector : public EditorInspectorPlugin {
	GDSOFTCLASS(SceneOverridesInspector, EditorInspectorPlugin);

public:
	virtual bool can_handle(Object *p_object) override;
	virtual void parse_begin(Object *p_object) override;
};

class SceneOverridesPlugin : public EditorPlugin {
	GDCLASS(SceneOverridesPlugin, EditorPlugin);

	static inline SceneOverridesPlugin *singleton = nullptr;

	Ref<SceneOverridesMenu> menu;
	Ref<SceneOverridesInspector> inspector;
	ConfirmationDialog *dialog = nullptr;
	Label *summary = nullptr;
	Tree *tree = nullptr;
	NodePath scope;
	bool updating = false;

	HashSet<String> _get_checked() const;
	void _item_edited();
	void _update_ok();
	void _confirmed();
	void _undo();

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	static SceneOverridesPlugin *get_singleton() { return singleton; }

	void open(ObjectID p_node);
	void open_selected(const Dictionary &p_data);

	// For scripts and tests.
	Array get_overrides(Node *p_node) const;
	String apply_overrides(const NodePath &p_node, const PackedStringArray &p_keys);
	String undo_apply();

	SceneOverridesPlugin();
	~SceneOverridesPlugin();
};
