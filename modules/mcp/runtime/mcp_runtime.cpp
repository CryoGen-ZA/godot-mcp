#include "mcp_runtime.h"

#include "mcp_eval.h"
#include "mcp_json.h"
#include "mcp_log.h"

#include "core/config/engine.h"
#include "core/debugger/engine_debugger.h"
#include "core/debugger/script_debugger.h"
#include "core/input/input.h"
#include "core/input/input_map.h"
#include "core/io/image.h"
#include "core/math/expression.h"
#include "core/object/callable_mp.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "main/performance.h"
#include "scene/debugger/scene_debugger.h"
#include "scene/main/node.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "servers/display/display_server.h"

void MCPRuntime::_reply(int p_id, bool p_ok, const Variant &p_payload) {
	if (EngineDebugger::is_active()) {
		EngineDebugger::get_singleton()->send_message("mcp:response", Array{ p_id, p_ok, p_payload });
	}
}

Node *MCPRuntime::_get_scene() {
	SceneTree *tree = SceneTree::get_singleton();
	if (!tree) {
		return nullptr;
	}
	Node *scene = tree->get_current_scene();
	return scene ? scene : (Node *)tree->get_root();
}

void MCPRuntime::_queue_input(int p_id, const Array &p_events) {
	List<InputStep> added;
	for (const Variant &item : p_events) {
		const Dictionary d = item.get_type() == Variant::DICTIONARY ? (Dictionary)item : Dictionary();
		const String type = d.get("type", "");
		if (type == "wait") {
			InputStep step;
			step.wait_ms = MAX(0, (int64_t)d.get("ms", 0));
			step.wait_frames = MAX(0, (int64_t)d.get("frames", 0));
			added.push_back(step);
			continue;
		}
		if (type == "text") {
			const String text = d.get("text", "");
			for (int i = 0; i < text.length(); i++) {
				Ref<InputEventKey> key;
				key.instantiate();
				key->set_keycode(text[i] == '\n' ? Key::ENTER : (Key)String::char_uppercase(text[i]));
				key->set_unicode(text[i] == '\n' ? 0 : text[i]);
				key->set_pressed(true);
				InputStep press;
				press.event = key;
				added.push_back(press);
				Ref<InputEventKey> release = key->duplicate();
				release->set_pressed(false);
				InputStep up;
				up.event = release;
				added.push_back(up);
			}
			continue;
		}
		if (type == "action") {
			const String action = d.get("action", "");
			if (!InputMap::get_singleton()->has_action(action)) {
				_reply(p_id, false, vformat("There is no input action '%s'.", action));
				return;
			}
		}
		String error;
		InputStep step;
		step.event = MCPJson::make_input_event(item, error);
		if (step.event.is_null()) {
			_reply(p_id, false, error);
			return;
		}
		added.push_back(step);
		// Without an explicit state, buttons are tapped: pressed, held briefly and released.
		if (!d.has("pressed") && type != "mouse_motion" && type != "joy_axis" && !Ref<InputEventJoypadMotion>(step.event).is_valid()) {
			InputStep hold;
			hold.wait_ms = MAX(0, (int64_t)d.get("hold_ms", 60));
			hold.wait_frames = 2;
			added.push_back(hold);
			Dictionary up;
			if (item.get_type() == Variant::DICTIONARY) {
				up = d.duplicate();
				up["pressed"] = false;
			}
			InputStep release;
			if (up.is_empty()) {
				release.event = step.event->duplicate();
				release.event->set("pressed", false);
			} else {
				release.event = MCPJson::make_input_event(up, error);
			}
			added.push_back(release);
		}
	}
	// Give the game a moment to react, so that a following query sees the effect.
	InputStep end;
	end.wait_frames = 2;
	added.push_back(end);
	InputStep done;
	done.request = p_id;
	done.last = true;
	added.push_back(done);

	for (const InputStep &step : added) {
		steps.push_back(step);
	}
	if (!connected) {
		connected = true;
		SceneTree::get_singleton()->connect("process_frame", callable_mp(this, &MCPRuntime::_process_input));
	}
}

void MCPRuntime::_process_input() {
	if (frames_left > 0) {
		frames_left--;
		return;
	}
	if (OS::get_singleton()->get_ticks_msec() < wait_until) {
		return;
	}
	while (!steps.is_empty()) {
		const InputStep step = steps.front()->get();
		steps.pop_front();
		if (step.last) {
			_reply(step.request, true, Dictionary{ { "done", true } });
		} else if (step.event.is_valid()) {
			_send_event(step.event);
		} else {
			wait_until = OS::get_singleton()->get_ticks_msec() + step.wait_ms;
			frames_left = step.wait_frames;
			return;
		}
	}
	if (connected) {
		connected = false;
		SceneTree::get_singleton()->disconnect("process_frame", callable_mp(this, &MCPRuntime::_process_input));
	}
	_update_holding();
}

void MCPRuntime::_send_event(const Ref<InputEvent> &p_event) {
	String id;
	bool pressed = p_event->is_pressed();
	if (const Ref<InputEventKey> key = p_event; key.is_valid()) {
		id = "key:" + itos((int64_t)key->get_keycode());
	} else if (const Ref<InputEventMouseButton> button = p_event; button.is_valid()) {
		id = "mouse:" + itos((int64_t)button->get_button_index());
	} else if (const Ref<InputEventJoypadButton> joy = p_event; joy.is_valid()) {
		id = vformat("joy:%d:%d", joy->get_device(), (int64_t)joy->get_button_index());
	} else if (const Ref<InputEventJoypadMotion> axis = p_event; axis.is_valid()) {
		id = vformat("axis:%d:%d", axis->get_device(), (int64_t)axis->get_axis());
		pressed = !Math::is_zero_approx(axis->get_axis_value());
	} else if (const Ref<InputEventAction> action = p_event; action.is_valid()) {
		id = "action:" + String(action->get_action());
	}
	if (!id.is_empty()) {
		if (pressed) {
			held.insert(id);
		} else {
			held.erase(id);
		}
	}
	_update_holding();
	Input::get_singleton()->parse_input_event(p_event);
}

// A game that loses the focus releases all keys and ignores gamepads. That is right for a player,
// but the user may well work in another window while an agent plays. So while the agent uses the
// input, the game is told that the editor it belongs to has the focus.
void MCPRuntime::_update_holding() {
	const bool now = connected || !held.is_empty();
	if (now != holding) {
		holding = now;
		_set_embedder_focused(holding || embedder_focused);
	}
}

void MCPRuntime::_set_embedder_focused(bool p_focused) {
	bool captured = false;
	SceneDebugger::parse_message(nullptr, "report_window_focused", Array{ p_focused }, captured);
}

Error MCPRuntime::_parse_scene_message(void *p_user, const String &p_msg, const Array &p_args, bool &r_captured) {
	if (p_msg == "report_window_focused" && p_args.size() == 1) {
		singleton->embedder_focused = p_args[0];
		if (singleton->holding) {
			r_captured = true;
			return OK;
		}
	}
	return SceneDebugger::parse_message(p_user, p_msg, p_args, r_captured);
}

Dictionary MCPRuntime::_get_stack(int p_frame) {
	Dictionary out;
	ScriptDebugger *debugger = EngineDebugger::get_script_debugger();
	ScriptLanguage *language = debugger ? debugger->get_break_language() : nullptr;
	if (!language) {
		return out;
	}
	Array frames;
	const int count = language->debug_get_stack_level_count();
	for (int i = 0; i < count; i++) {
		frames.push_back(Dictionary{
				{ "frame", i },
				{ "function", language->debug_get_stack_level_function(i) },
				{ "file", language->debug_get_stack_level_source(i) },
				{ "line", language->debug_get_stack_level_line(i) },
		});
	}
	out["frames"] = frames;
	if (p_frame < 0 || p_frame >= count) {
		return out;
	}
	auto collect = [](const List<String> &p_names, const List<Variant> &p_values) {
		Dictionary d;
		const List<Variant>::Element *V = p_values.front();
		for (const String &name : p_names) {
			if (!V) {
				break;
			}
			d[name] = MCPJson::encode(V->get());
			V = V->next();
		}
		return d;
	};
	List<String> names;
	List<Variant> values;
	language->debug_get_stack_level_locals(p_frame, &names, &values);
	out["frame"] = p_frame;
	out["locals"] = collect(names, values);
	names.clear();
	values.clear();
	language->debug_get_stack_level_members(p_frame, &names, &values);
	out["members"] = collect(names, values);
	if (ScriptInstance *instance = language->debug_get_stack_level_instance(p_frame)) {
		out["self"] = MCPJson::encode(instance->get_owner());
	}
	return out;
}

bool MCPRuntime::_evaluate(const String &p_expression, int p_frame, Variant &r_result) {
	ScriptDebugger *debugger = EngineDebugger::get_script_debugger();
	ScriptLanguage *language = debugger ? debugger->get_break_language() : nullptr;
	if (!language || p_frame < 0 || p_frame >= language->debug_get_stack_level_count()) {
		r_result = "The game is not paused in a script, or the frame does not exist.";
		return false;
	}
	List<String> names;
	List<Variant> values;
	language->debug_get_stack_level_locals(p_frame, &names, &values);
	Vector<String> input_names;
	Array inputs;
	const List<Variant>::Element *V = values.front();
	for (const String &name : names) {
		if (!V) {
			break;
		}
		input_names.push_back(name);
		inputs.push_back(V->get());
		V = V->next();
	}
	ScriptInstance *instance = language->debug_get_stack_level_instance(p_frame);
	Ref<Expression> expression;
	expression.instantiate();
	if (expression->parse(p_expression, input_names) != OK) {
		r_result = expression->get_error_text();
		return false;
	}
	const Variant value = expression->execute(inputs, instance ? instance->get_owner() : nullptr, false);
	if (expression->has_execute_failed()) {
		r_result = expression->get_error_text();
		return false;
	}
	r_result = MCPJson::encode(value);
	return true;
}

void MCPRuntime::_handle(int p_id, const String &p_op, const Dictionary &p_params) {
	SceneTree *tree = SceneTree::get_singleton();
	if (!tree || !tree->get_root()) {
		_reply(p_id, false, "The game has not started its scene tree yet.");
		return;
	}
	Node *scene = _get_scene();
	String error;

	if (p_op == "ping") {
		Dictionary d;
		d["pid"] = OS::get_singleton()->get_process_id();
		d["scene"] = scene->get_scene_file_path();
		d["root"] = scene->get_path();
		d["window_size"] = MCPJson::encode(tree->get_root()->get_size());
		_reply(p_id, true, d);
	} else if (p_op == "tree") {
		Node *from = p_params.has("path") ? MCPJson::find_node(p_params["path"], scene, error) : (Node *)tree->get_root();
		if (!from) {
			_reply(p_id, false, error);
			return;
		}
		int budget = 2000;
		Dictionary d = MCPJson::describe_node(from, from, p_params.get("depth", 6), true, budget);
		d["path"] = from->get_path();
		d["current_scene"] = scene->get_path();
		_reply(p_id, true, d);
	} else if (p_op == "get") {
		Object *obj = MCPJson::find_object(p_params["target"], scene, error);
		if (!obj) {
			_reply(p_id, false, error);
			return;
		}
		Dictionary d = MCPJson::encode(obj);
		const Array names = p_params.get("properties", Array());
		if (names.is_empty()) {
			d["properties"] = MCPJson::get_properties(obj, p_params.get("all", false));
		} else {
			Dictionary values;
			for (const Variant &name : names) {
				Variant value;
				if (!MCPJson::get_property(obj, name, value, error)) {
					_reply(p_id, false, error);
					return;
				}
				values[name] = MCPJson::encode(value);
			}
			d["properties"] = values;
		}
		_reply(p_id, true, d);
	} else if (p_op == "set") {
		Object *obj = MCPJson::find_object(p_params["target"], scene, error);
		Dictionary result;
		if (!obj || !MCPJson::set_properties(obj, p_params["properties"], scene, result, error)) {
			_reply(p_id, false, error);
			return;
		}
		_reply(p_id, true, result);
	} else if (p_op == "call") {
		Object *obj = MCPJson::find_object(p_params["target"], scene, error);
		Variant result;
		if (!obj || !MCPJson::call_method(obj, StringName(String(p_params["method"])), p_params.get("args", Array()), scene, result, error)) {
			_reply(p_id, false, error);
			return;
		}
		_reply(p_id, true, Dictionary{ { "result", MCPJson::encode(result) } });
	} else if (p_op == "eval") {
		MCPEval::run(p_params["code"], scene, [p_id](bool p_ok, const Dictionary &p_result) {
			_reply(p_id, p_ok, p_result);
		});
	} else if (p_op == "input") {
		_queue_input(p_id, p_params["events"]);
	} else if (p_op == "performance") {
		Dictionary d;
		Performance *performance = Performance::get_singleton();
		for (int i = 0; i < Performance::MONITOR_MAX; i++) {
			const Performance::Monitor monitor = (Performance::Monitor)i;
			d[performance->get_monitor_name(monitor)] = performance->get_monitor(monitor);
		}
		_reply(p_id, true, d);
	} else if (p_op == "screenshot") {
		Ref<ViewportTexture> texture = tree->get_root()->get_texture();
		Ref<Image> image;
		if (texture.is_valid() && DisplayServer::get_singleton()->get_name() != "headless") {
			image = texture->get_image();
		}
		if (image.is_null() || image->is_empty()) {
			_reply(p_id, false, "The game has no picture to capture. It is probably running headless.");
			return;
		}
		Size2i size;
		const Vector<uint8_t> png = MCPJson::encode_png(image, p_params.get("max_size", 1280), size);
		Dictionary d;
		d["png"] = png;
		d["image_size"] = MCPJson::encode(size);
		d["window_size"] = MCPJson::encode(tree->get_root()->get_size());
		_reply(p_id, true, d);
	} else if (p_op == "stack") {
		_reply(p_id, true, _get_stack(p_params.get("frame", 0)));
	} else if (p_op == "evaluate") {
		Variant result;
		const bool ok = _evaluate(p_params["expression"], p_params.get("frame", 0), result);
		_reply(p_id, ok, ok ? Variant(Dictionary{ { "result", result } }) : result);
	} else {
		_reply(p_id, false, vformat("Unknown request '%s'.", p_op));
	}
}

Error MCPRuntime::parse_message(void *p_user, const String &p_msg, const Array &p_args, bool &r_captured) {
	if (p_msg != "request" || singleton.is_null()) {
		return OK;
	}
	r_captured = true;
	ERR_FAIL_COND_V(p_args.size() != 3, ERR_INVALID_DATA);

	ScriptDebugger *debugger = EngineDebugger::get_script_debugger();
	if (debugger && debugger->get_break_language()) {
		// Paused: nothing else runs until the debugger continues, so answer right here.
		singleton->_run_request(p_args[0], p_args[1], p_args[2]);
	} else {
		// Messages can arrive in the middle of a running script, even while the scene is still
		// being created. Wait until the engine is between two steps.
		callable_mp(singleton.ptr(), &MCPRuntime::_run_request).call_deferred(p_args[0], p_args[1], p_args[2]);
	}
	return OK;
}

void MCPRuntime::_run_request(int p_id, const String &p_op, const Dictionary &p_params) {
	// Report script errors caused by the request instead of freezing the game at them.
	ScriptDebugger *debugger = EngineDebugger::get_script_debugger();
	const bool shield = debugger && (p_op == "eval" || p_op == "call" || p_op == "set") && !debugger->is_ignoring_error_breaks();
	if (shield) {
		debugger->set_ignore_error_breaks(true);
	}
	_handle(p_id, p_op, p_params);
	if (shield) {
		debugger->set_ignore_error_breaks(false);
	}
}

void MCPRuntime::initialize() {
	singleton.instantiate();
	EngineDebugger::register_message_capture("mcp", EngineDebugger::Capture(nullptr, MCPRuntime::parse_message));
	if (EngineDebugger::has_capture("scene")) {
		EngineDebugger::unregister_message_capture("scene");
		EngineDebugger::register_message_capture("scene", EngineDebugger::Capture(nullptr, MCPRuntime::_parse_scene_message));
	}
}

static Error _ignore_message(void *p_user, const String &p_msg, const Array &p_args, bool &r_captured) {
	r_captured = true;
	return OK;
}

void MCPRuntime::deinitialize() {
	EngineDebugger::unregister_message_capture("mcp");
	if (EngineDebugger::is_active()) {
		// The engine drops what the game printed in its last frame. Polling sends it, but would also
		// handle incoming messages, and the scene tree that "scene" messages expect is gone by now.
		if (EngineDebugger::has_capture("scene")) {
			EngineDebugger::unregister_message_capture("scene");
			EngineDebugger::register_message_capture("scene", EngineDebugger::Capture(nullptr, _ignore_message));
		}
		EngineDebugger::get_singleton()->poll_events(false);
		OS::get_singleton()->delay_usec(25000); // The debugger's own thread sends every 7 ms.
	}
	MCPEval::cancel_all();
	MCPLog::uninstall();
	singleton.unref();
}
