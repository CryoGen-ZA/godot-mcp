#include "mcp_game.h"
#include "mcp_plugin.h"
#include "mcp_tools.h"

#include "../runtime/mcp_eval.h"
#include "../runtime/mcp_json.h"
#include "../runtime/mcp_log.h"

#include "core/config/project_settings.h"
#include "core/io/image.h"
#include "core/os/os.h"
#include "core/version.h"
#include "editor/doc/doc_tools.h"
#include "editor/doc/editor_help.h"
#include "editor/editor_data.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "scene/gui/control.h"
#include "servers/display/display_server.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"

static String _signature(const DocData::MethodDoc &p_method, bool p_signal = false) {
	Vector<String> args;
	for (const DocData::ArgumentDoc &arg : p_method.arguments) {
		args.push_back(arg.name + ": " + (arg.enumeration.is_empty() ? arg.type : arg.enumeration) + (arg.default_value.is_empty() ? String() : " = " + arg.default_value));
	}
	if (p_method.qualifiers.contains("vararg")) {
		args.push_back("...");
	}
	String text = p_method.name + "(" + String(", ").join(args) + ")";
	if (!p_signal) {
		text += " -> " + (p_method.return_type.is_empty() ? String("void") : (p_method.return_enum.is_empty() ? p_method.return_type : p_method.return_enum));
	}
	if (p_method.qualifiers.contains("static") || p_method.qualifiers.contains("virtual")) {
		text += " " + p_method.qualifiers;
	}
	return text;
}

static Dictionary _entry(const String &p_kind, const String &p_signature, const String &p_description, bool p_deprecated) {
	Dictionary d{ { "kind", p_kind }, { "signature", p_signature }, { "description", p_description.dedent().strip_edges() } };
	if (p_deprecated) {
		d["deprecated"] = true;
	}
	return d;
}

static void _tool_docs_class(const Ref<MCPCall> &p_call) {
	const HashMap<String, DocData::ClassDoc> &classes = EditorHelp::get_doc_data()->class_list;
	const String name = p_call->text("class");
	const DocData::ClassDoc *doc = classes.getptr(name);
	if (!doc) {
		for (const KeyValue<String, DocData::ClassDoc> &kv : classes) {
			if (kv.key.nocasecmp_to(name) == 0) {
				doc = &kv.value;
			}
		}
	}
	if (!doc) {
		p_call->fail(vformat("There is no class '%s'. Try docs_search. Global functions are in the classes @GlobalScope and @GDScript.", name));
		return;
	}

	const String member = p_call->text("member").trim_suffix("()");
	if (!member.is_empty()) {
		Array found;
		String owner;
		for (const DocData::ClassDoc *c = doc; c && found.is_empty(); c = classes.getptr(c->inherits)) {
			owner = c->name;
			for (const DocData::MethodDoc &m : c->constructors) {
				if (m.name == member) {
					found.push_back(_entry("constructor", _signature(m), m.description, m.is_deprecated));
				}
			}
			for (const DocData::MethodDoc &m : c->methods) {
				if (m.name == member) {
					found.push_back(_entry("method", _signature(m), m.description, m.is_deprecated));
				}
			}
			for (const DocData::MethodDoc &m : c->signals) {
				if (m.name == member) {
					found.push_back(_entry("signal", _signature(m, true), m.description, m.is_deprecated));
				}
			}
			for (const DocData::MethodDoc &m : c->annotations) {
				if (m.name == member || m.name == "@" + member) {
					found.push_back(_entry("annotation", _signature(m, true), m.description, m.is_deprecated));
				}
			}
			for (const DocData::PropertyDoc &p : c->properties) {
				if (p.name == member) {
					found.push_back(_entry("property", p.name + ": " + (p.enumeration.is_empty() ? p.type : p.enumeration) + " = " + p.default_value, p.description, p.is_deprecated));
				}
			}
			for (const DocData::ConstantDoc &k : c->constants) {
				if (k.name == member || k.enumeration == member) {
					found.push_back(_entry(k.enumeration.is_empty() ? String("constant") : "enum " + k.enumeration, k.name + " = " + k.value, k.description, k.is_deprecated));
				}
			}
			for (const DocData::ThemeItemDoc &t : c->theme_properties) {
				if (t.name == member) {
					found.push_back(_entry("theme " + t.data_type, t.name + ": " + t.type + " = " + t.default_value, t.description, false));
				}
			}
		}
		if (found.is_empty()) {
			p_call->fail(vformat("%s and its parent classes have no member '%s'.", doc->name, member));
			return;
		}
		p_call->succeed(Dictionary{ { "class", owner }, { "members", found } });
		return;
	}

	Dictionary d;
	d["class"] = doc->name;
	if (!doc->inherits.is_empty()) {
		String chain;
		for (const DocData::ClassDoc *c = classes.getptr(doc->inherits); c; c = classes.getptr(c->inherits)) {
			chain += (chain.is_empty() ? "" : " < ") + c->name;
		}
		d["inherits"] = chain;
	}
	d["brief"] = doc->brief_description.dedent().strip_edges();
	d["description"] = doc->description.dedent().strip_edges();
	Array items;
	for (const DocData::PropertyDoc &p : doc->properties) {
		if (!p.overridden) {
			items.push_back(p.name + ": " + (p.enumeration.is_empty() ? p.type : p.enumeration) + (p.default_value.is_empty() ? String() : " = " + p.default_value));
		}
	}
	d["properties"] = items;
	items = Array();
	for (const DocData::MethodDoc &m : doc->constructors) {
		items.push_back(_signature(m));
	}
	for (const DocData::MethodDoc &m : doc->methods) {
		items.push_back(_signature(m));
	}
	d["methods"] = items;
	items = Array();
	for (const DocData::MethodDoc &m : doc->signals) {
		items.push_back(_signature(m, true));
	}
	d["signals"] = items;
	Dictionary enums;
	Array constants;
	for (const DocData::ConstantDoc &k : doc->constants) {
		if (k.enumeration.is_empty()) {
			constants.push_back(k.name + " = " + k.value);
		} else {
			Array values = enums.get(k.enumeration, Array());
			values.push_back(k.name + " = " + k.value);
			enums[k.enumeration] = values;
		}
	}
	d["enums"] = enums;
	d["constants"] = constants;
	p_call->succeed(d);
}

static void _tool_docs_search(const Ref<MCPCall> &p_call) {
	const Vector<String> words = p_call->text("query").to_lower().replace_char('.', ' ').split(" ", false);
	if (words.is_empty()) {
		p_call->fail("The query is empty.");
		return;
	}
	struct Hit {
		int score = 0;
		String kind;
		String name;
		String brief;
		bool operator<(const Hit &p_other) const { return score != p_other.score ? score > p_other.score : name < p_other.name; }
	};
	Vector<Hit> hits;
	const String whole = String("_").join(words);
	auto consider = [&](const String &p_kind, const String &p_class, const String &p_member, const String &p_text) {
		const String own = (p_member.is_empty() ? p_class : p_member).to_lower();
		const String full = (p_class + " " + p_member).to_lower();
		const String text = p_text.to_lower();
		int score = 0;
		for (const String &word : words) {
			if (own == word) {
				score += 40;
			} else if (own.contains(word)) {
				score += 20;
			} else if (full.contains(word)) {
				score += 12;
			} else if (text.contains(word)) {
				score += 4;
			} else {
				return;
			}
		}
		if (own == whole) {
			score += 60;
		}
		if (p_member.is_empty()) {
			score += 5;
		}
		const String brief = p_text.dedent().strip_edges().get_slice("\n", 0);
		hits.push_back(Hit{ score, p_kind, p_member.is_empty() ? p_class : p_class + "." + p_member, brief.length() > 160 ? brief.left(157) + "..." : brief });
	};
	for (const KeyValue<String, DocData::ClassDoc> &kv : EditorHelp::get_doc_data()->class_list) {
		const DocData::ClassDoc &c = kv.value;
		consider("class", c.name, "", c.brief_description);
		for (const DocData::MethodDoc &m : c.methods) {
			consider("method", c.name, m.name, m.description);
		}
		for (const DocData::MethodDoc &m : c.signals) {
			consider("signal", c.name, m.name, m.description);
		}
		for (const DocData::MethodDoc &m : c.annotations) {
			consider("annotation", c.name, m.name, m.description);
		}
		for (const DocData::PropertyDoc &p : c.properties) {
			if (!p.overridden) {
				consider("property", c.name, p.name, p.description);
			}
		}
		for (const DocData::ConstantDoc &k : c.constants) {
			consider("constant", c.name, k.name, k.description);
		}
	}
	hits.sort();
	const int limit = CLAMP(p_call->integer("limit", 20), 1, 200);
	Array results;
	for (int i = 0; i < hits.size() && i < limit; i++) {
		results.push_back(Dictionary{ { "name", hits[i].name }, { "kind", hits[i].kind }, { "brief", hits[i].brief } });
	}
	p_call->succeed(Dictionary{ { "total", hits.size() }, { "results", results } });
}

static void _tool_screenshot(const Ref<MCPCall> &p_call) {
	if (DisplayServer::get_singleton()->get_name() == "headless") {
		p_call->fail("The editor is running headless, so it has no picture to capture.");
		return;
	}
	const String target = p_call->text("target", "editor");
	const String screen = target == "2d" ? "2D" : (target == "3d" ? "3D" : "");
	if (!screen.is_empty()) {
		if (!MCPTools::scene_root(p_call)) {
			return;
		}
		// The viewports only redraw while they are visible.
		EditorInterface::get_singleton()->call("set_main_screen_editor", screen);
	}
	const int max_size = p_call->integer("max_size", 1280);
	int frames = 0;
	p_call->poll = [target, max_size, frames](MCPCall &r_call) mutable {
		if (frames++ < 4) {
			EditorNode::get_singleton()->get_gui_base()->queue_redraw();
			return;
		}
		Viewport *viewport = nullptr;
		if (target == "2d") {
			viewport = (Viewport *)EditorInterface::get_singleton()->get_editor_viewport_2d();
		} else if (target == "3d") {
			viewport = (Viewport *)EditorInterface::get_singleton()->get_editor_viewport_3d(0);
		} else {
			viewport = EditorNode::get_singleton()->get_gui_base()->get_viewport();
		}
		Ref<Image> image;
		if (viewport) {
			image = viewport->get_texture()->get_image();
		}
		if (image.is_null() || image->is_empty()) {
			r_call.fail("There is no picture to capture.");
			return;
		}
		const Size2i original = image->get_size();
		Size2i size;
		const Vector<uint8_t> png = MCPJson::encode_png(image, max_size, size);
		r_call.succeed_with_image(png, vformat("%s, %dx%d pixels (original %dx%d)", target, size.x, size.y, original.x, original.y));
	};
}

void MCPTools::register_info_tools() {
	add("editor_status", "editor", MCP_READ, "Overview of the open project and editor: version, open scenes, selection, and whether the game is running. A good first call.", {}, [](const Ref<MCPCall> &p_call) {
		Dictionary d;
		d["godot_version"] = GODOT_VERSION_FULL_CONFIG;
		d["project_name"] = GLOBAL_GET("application/config/name");
		d["project_path"] = ProjectSettings::get_singleton()->get_resource_path();
		d["main_scene"] = GLOBAL_GET("application/run/main_scene");
		d["renderer"] = OS::get_singleton()->get_current_rendering_method();
		d["headless"] = DisplayServer::get_singleton()->get_name() == "headless";
		d["access"] = MCPPlugin::get_access_name();
		d["scene"] = scene_state();
		PackedStringArray open_scenes = EditorInterface::get_singleton()->get_open_scenes();
		open_scenes.erase(""); // The empty tab that is there when nothing is open.
		d["open_scenes"] = open_scenes;
		Array selection;
		Node *root = EditorNode::get_singleton()->get_edited_scene();
		for (Node *node : EditorNode::get_singleton()->get_editor_selection()->get_full_selected_node_list()) {
			selection.push_back(root ? String(root->get_path_to(node)) : String(node->get_name()));
		}
		d["selected_nodes"] = selection;
		d["game"] = MCPGame::get_state();
		p_call->succeed(d);
	});

	add("editor_screenshot", "vision", MCP_READ, "Takes a picture of the whole editor window, or of the 2D or 3D view of the open scene. A running game appears empty in it, because it is a separate window: use game_screenshot for that.",
			{ { "target", "editor|2d|3d", "What to capture. Default: editor." }, { "max_size", "integer", "Longest side in pixels; larger pictures are shrunk. 0 keeps the original size. Default: 1280." } }, _tool_screenshot);

	add("docs_search", "docs", MCP_READ, "Searches the API reference built into this engine version: classes, methods, properties, signals and constants.",
			{ { "query!", "string", "Words that must all match, such as \"tilemap set cell\" or \"CharacterBody2D.move_and_slide\"." }, { "limit", "integer", "Maximum number of results. Default: 20." } }, _tool_docs_search);

	add("docs_class", "docs", MCP_READ, "Shows the API of a class with all signatures, or the full documentation of one member (inherited members included).",
			{ { "class!", "string", "Class name, such as \"Node2D\", \"Vector2\", \"@GlobalScope\" or \"@GDScript\"." }, { "member", "string", "A method, property, signal, constant, enum or annotation." } }, _tool_docs_class);

	add("object_get", "engine", MCP_READ, "Reads properties of any object: a node of the open scene, an engine or editor singleton, or an object by ID.",
			{ { "target!", "string", "A node path, a singleton such as \"EditorInterface\" or \"Engine\", or \"id:<object id>\"." }, { "properties", "string[]", "Property names. \"position:x\" style paths work. Default: all that differ from their defaults." }, { "all", "boolean", "Include properties that have their default value." } },
			[](const Ref<MCPCall> &p_call) {
				String error;
				Object *obj = MCPJson::find_object(p_call->text("target"), EditorNode::get_singleton()->get_edited_scene(), error);
				if (!obj) {
					p_call->fail(error);
					return;
				}
				Dictionary d = MCPJson::encode(obj);
				const Array names = p_call->args.get("properties", Array());
				Dictionary values;
				for (const Variant &name : names) {
					Variant value;
					if (!MCPJson::get_property(obj, name, value, error)) {
						p_call->fail(error);
						return;
					}
					values[name] = MCPJson::encode(value);
				}
				d["properties"] = names.is_empty() ? MCPJson::get_properties(obj, p_call->flag("all", false)) : values;
				p_call->succeed(d);
			});

	add("object_call", "engine", MCP_CODE, "Calls any method of any engine or editor object. Reaches everything that has no tool of its own. Changes made this way skip undo unless the method supports it.",
			{ { "target!", "string", "A node path, a singleton such as \"EditorInterface\" or \"RenderingServer\", or \"id:<object id>\"." }, { "method!", "string", "Method name." }, { "args", "any[]", "Arguments in order." } },
			[](const Ref<MCPCall> &p_call) {
				String error;
				Node *scene = EditorNode::get_singleton()->get_edited_scene();
				Object *obj = MCPJson::find_object(p_call->text("target"), scene, error);
				Variant result;
				if (!obj || !MCPJson::call_method(obj, StringName(p_call->text("method")), p_call->args.get("args", Array()), scene, result, error)) {
					p_call->fail(error);
					return;
				}
				// Keep a returned resource alive for a moment, so that its ID can be used in the next calls.
				static List<Variant> recent;
				recent.push_back(result);
				if (recent.size() > 100) {
					recent.pop_front();
				}
				p_call->succeed(Dictionary{ { "result", MCPJson::encode(result) } });
			});

	add("editor_run_code", "engine", MCP_CODE, "Runs GDScript inside the editor and returns its result, printed output and errors. Write statements and `return` a value; `await` works. Available variables: scene (root of the open scene), tree, root. Use EditorInterface for editor features.",
			{ { "code!", "string", "GDScript statements, or a whole script that extends RefCounted and has a run() function." }, { "timeout_ms", "integer", "How long to wait for awaited code. Default: 30000." } },
			[](const Ref<MCPCall> &p_call) {
				p_call->set_timeout(p_call->integer("timeout_ms", 30000), "The code did not finish in time. It may still be waiting in the background.");
				p_call->poll = [](MCPCall &) {};
				const Ref<MCPCall> call = p_call;
				MCPEval::run(p_call->text("code"), EditorNode::get_singleton()->get_edited_scene(), [call](bool p_ok, const Dictionary &p_result) {
					if (call->finished) {
						return;
					}
					if (p_ok) {
						call->succeed(p_result);
					} else {
						call->fail_with(p_result);
					}
				});
			});
}
