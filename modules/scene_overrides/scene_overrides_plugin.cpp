#include "scene_overrides_plugin.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "editor/editor_node.h"
#include "editor/gui/editor_toaster.h"
#include "editor/themes/editor_scale.h"
#include "scene/gui/box_container.h"
#include "scene/gui/button.h"
#include "scene/gui/dialogs.h"
#include "scene/gui/label.h"
#include "scene/gui/tree.h"

static const char *UNDO_ITEM = "Undo Last Apply Overrides";

void SceneOverridesMenu::get_options(const OptionsData &p_data) {
	const Array nodes = p_data.get("selected_nodes", Array());
	if (nodes.size() == 1 && SceneOverrides::can_have_overrides(EditorNode::get_singleton()->get_edited_scene(), Object::cast_to<Node>(nodes[0]))) {
		add_context_menu_item("Apply Overrides...", callable_mp(SceneOverridesPlugin::get_singleton(), &SceneOverridesPlugin::open_selected), EditorNode::get_singleton()->get_editor_theme()->get_icon(SNAME("PackedScene"), SNAME("EditorIcons")));
	}
}

bool SceneOverridesInspector::can_handle(Object *p_object) {
	const Node *node = Object::cast_to<Node>(p_object);
	return node && node->is_instance() && SceneOverrides::can_have_overrides(EditorNode::get_singleton()->get_edited_scene(), node);
}

void SceneOverridesInspector::parse_begin(Object *p_object) {
	Button *button = memnew(Button("Apply Overrides..."));
	button->set_tooltip_text("Move changes made to this instance into its original scene.");
	button->connect(SceneStringName(pressed), callable_mp(SceneOverridesPlugin::get_singleton(), &SceneOverridesPlugin::open).bind(p_object->get_instance_id()));
	add_custom_control(button);
}

HashSet<String> SceneOverridesPlugin::_get_checked() const {
	HashSet<String> keys;
	for (TreeItem *item = tree->get_root(); item; item = item->get_next_in_tree()) {
		const String key = item->get_metadata(0);
		if (!key.is_empty() && item->is_checked(0)) {
			keys.insert(key);
		}
	}
	return keys;
}

void SceneOverridesPlugin::_update_ok() {
	const int count = _get_checked().size();
	dialog->get_ok_button()->set_disabled(count == 0);
	dialog->set_ok_button_text(count == 0 ? String("Apply") : vformat("Apply %d", count));
}

// A scene row checks or unchecks all of its changes.
void SceneOverridesPlugin::_item_edited() {
	TreeItem *item = tree->get_edited();
	if (!item || updating) {
		return;
	}
	updating = true;
	if (String(item->get_metadata(0)).is_empty()) {
		for (TreeItem *child = item->get_first_child(); child; child = child->get_next()) {
			if (child->is_editable(0)) {
				child->set_checked(0, item->is_checked(0));
			}
		}
	}
	updating = false;
	_update_ok();
}

void SceneOverridesPlugin::open_selected(const Dictionary &p_data) {
	const Array nodes = p_data.get("selected_nodes", Array());
	if (nodes.size() == 1) {
		open(Object::cast_to<Node>(nodes[0])->get_instance_id());
	}
}

void SceneOverridesPlugin::open(ObjectID p_node) {
	Node *node = ObjectDB::get_instance<Node>(p_node);
	Node *root = EditorNode::get_singleton()->get_edited_scene();
	if (!SceneOverrides::can_have_overrides(root, node)) {
		return;
	}
	const Vector<SceneOverride> overrides = SceneOverrides::collect_edited(node);
	if (overrides.is_empty()) {
		EditorToaster::get_singleton()->popup_str(vformat("\"%s\" has no overrides.", node->get_name()));
		return;
	}
	scope = root->get_path_to(node);

	tree->clear();
	TreeItem *top = tree->create_item();
	top->set_metadata(0, String());
	HashMap<String, TreeItem *> scenes;
	const Color disabled = tree->get_theme_color(SNAME("font_disabled_color"), SNAME("Editor"));
	for (const SceneOverride &change : overrides) {
		if (!scenes.has(change.target)) {
			TreeItem *scene = tree->create_item(top);
			scene->set_cell_mode(0, TreeItem::CELL_MODE_CHECK);
			scene->set_editable(0, true);
			scene->set_checked(0, true);
			scene->set_metadata(0, String()); // No key: it stands for all rows below it.
			scene->set_text(0, change.target.get_file());
			scene->set_tooltip_text(0, change.target);
			scene->set_icon(0, EditorNode::get_singleton()->get_editor_theme()->get_icon(SNAME("PackedScene"), SNAME("EditorIcons")));
			scenes[change.target] = scene;
		}
		TreeItem *item = tree->create_item(scenes[change.target]);
		const bool possible = change.blocked.is_empty();
		item->set_cell_mode(0, TreeItem::CELL_MODE_CHECK);
		item->set_editable(0, possible);
		item->set_checked(0, possible && !change.placement);
		item->set_metadata(0, change.key());
		if (change.kind == SceneOverride::NODE) {
			const Node *added = root->get_node_or_null(change.node);
			item->set_text(0, change.node.get_name(change.node.get_name_count() - 1));
			item->set_icon(0, EditorNode::get_singleton()->get_object_icon(added));
			item->set_text(1, "Added node");
		} else {
			item->set_text(0, change.target_node == NodePath(".") ? String(root->get_node(change.node)->get_name()) : String(change.target_node));
			item->set_icon(0, EditorNode::get_singleton()->get_object_icon(root->get_node(change.node)));
			item->set_text(1, change.kind == SceneOverride::GROUP ? vformat("Group \"%s\"", change.name) : String(change.name).capitalize());
		}
		item->set_tooltip_text(0, String(change.node));
		if (!possible) {
			item->set_text(2, change.blocked);
			item->set_custom_color(0, disabled);
			item->set_custom_color(1, disabled);
			item->set_custom_color(2, disabled);
		} else if (change.placement) {
			item->set_text(2, "Placement of this instance. Would move every instance.");
		} else if (change.kind == SceneOverride::PROPERTY) {
			const Ref<Resource> resource = change.value;
			const String text = resource.is_valid() ? (resource->is_built_in() ? resource->get_class() : resource->get_path().get_file()) : String(change.value);
			item->set_text(2, text.length() > 60 ? text.left(60) + "..." : text);
		}
		item->set_tooltip_text(2, item->get_text(2));
	}
	summary->set_text(vformat("Checked changes move from %s into the scenes below, for every instance of them. All of these scenes are saved.", root->get_scene_file_path().get_file()));
	_update_ok();
	dialog->popup_centered_clamped(Size2(820, 520) * EDSCALE, 0.8);
}

void SceneOverridesPlugin::_confirmed() {
	const HashSet<String> keys = _get_checked();
	const String error = SceneOverrides::apply(scope, keys);
	if (error.is_empty()) {
		EditorToaster::get_singleton()->popup_str(vformat("Applied %d overrides. To take it back: Project > Tools > %s.", keys.size(), UNDO_ITEM));
	} else {
		EditorNode::get_singleton()->show_warning(error, "Apply Overrides");
	}
}

void SceneOverridesPlugin::_undo() {
	const String error = SceneOverrides::undo();
	if (error.is_empty()) {
		EditorToaster::get_singleton()->popup_str("Restored the scenes from before the last apply.");
	} else {
		EditorNode::get_singleton()->show_warning(error, UNDO_ITEM);
	}
}

Array SceneOverridesPlugin::get_overrides(Node *p_node) const {
	Array result;
	for (const SceneOverride &change : SceneOverrides::collect_edited(p_node)) {
		Dictionary entry;
		entry["key"] = change.key();
		entry["kind"] = change.kind == SceneOverride::NODE ? "node" : (change.kind == SceneOverride::GROUP ? "group" : "property");
		entry["node"] = change.node;
		entry["name"] = change.name;
		entry["target"] = change.target;
		entry["target_node"] = change.target_node;
		entry["placement"] = change.placement;
		entry["blocked"] = change.blocked;
		result.push_back(entry);
	}
	return result;
}

String SceneOverridesPlugin::apply_overrides(const NodePath &p_node, const PackedStringArray &p_keys) {
	HashSet<String> keys;
	for (const String &key : p_keys) {
		keys.insert(key);
	}
	return SceneOverrides::apply(p_node, keys);
}

String SceneOverridesPlugin::undo_apply() {
	return SceneOverrides::undo();
}

void SceneOverridesPlugin::_bind_methods() {
	ClassDB::bind_method(D_METHOD("get_overrides", "node"), &SceneOverridesPlugin::get_overrides);
	ClassDB::bind_method(D_METHOD("apply_overrides", "node", "keys"), &SceneOverridesPlugin::apply_overrides);
	ClassDB::bind_method(D_METHOD("undo_apply"), &SceneOverridesPlugin::undo_apply);
}

void SceneOverridesPlugin::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_ENTER_TREE: {
			add_context_menu_plugin(EditorContextMenuPlugin::CONTEXT_SLOT_SCENE_TREE, menu);
			add_inspector_plugin(inspector);
			add_tool_menu_item(UNDO_ITEM, callable_mp(this, &SceneOverridesPlugin::_undo));
		} break;
		case NOTIFICATION_EXIT_TREE: {
			remove_context_menu_plugin(menu);
			remove_inspector_plugin(inspector);
			remove_tool_menu_item(UNDO_ITEM);
		} break;
	}
}

SceneOverridesPlugin::SceneOverridesPlugin() {
	singleton = this;
	set_name("SceneOverridesPlugin");
	menu.instantiate();
	inspector.instantiate();

	dialog = memnew(ConfirmationDialog);
	dialog->set_title("Apply Overrides");
	dialog->connect(SceneStringName(confirmed), callable_mp(this, &SceneOverridesPlugin::_confirmed));
	EditorNode::get_singleton()->get_gui_base()->add_child(dialog);

	VBoxContainer *box = memnew(VBoxContainer);
	dialog->add_child(box);
	summary = memnew(Label);
	summary->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	summary->set_custom_minimum_size(Size2(400, 0) * EDSCALE);
	box->add_child(summary);

	tree = memnew(Tree);
	tree->set_hide_root(true);
	tree->set_columns(3);
	tree->set_column_titles_visible(true);
	tree->set_column_title(0, "Node");
	tree->set_column_title(1, "Change");
	tree->set_column_title(2, "Details");
	for (int i = 0; i < 3; i++) {
		tree->set_column_title_alignment(i, HORIZONTAL_ALIGNMENT_LEFT);
	}
	tree->set_v_size_flags(Control::SIZE_EXPAND_FILL);
	tree->set_custom_minimum_size(Size2(0, 260) * EDSCALE);
	tree->connect("item_edited", callable_mp(this, &SceneOverridesPlugin::_item_edited));
	box->add_child(tree);
}

SceneOverridesPlugin::~SceneOverridesPlugin() {
	singleton = nullptr;
}
