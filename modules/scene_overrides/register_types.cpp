#include "register_types.h"

#include "scene_overrides_plugin.h"

void initialize_scene_overrides_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
		EditorPlugins::add_by_type<SceneOverridesPlugin>();
	}
}

void uninitialize_scene_overrides_module(ModuleInitializationLevel p_level) {
}
