#include "register_types.h"

#include "runtime/mcp_runtime.h"

#ifdef TOOLS_ENABLED
#include "editor/mcp_plugin.h"
#endif

void initialize_mcp_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		MCPRuntime::initialize();
	}
#ifdef TOOLS_ENABLED
	if (p_level == MODULE_INITIALIZATION_LEVEL_EDITOR) {
		EditorPlugins::add_by_type<MCPPlugin>();
	}
#endif
}

void uninitialize_mcp_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		MCPRuntime::deinitialize();
	}
}
