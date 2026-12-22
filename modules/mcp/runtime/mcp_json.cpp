#include "mcp_json.h"

#include "core/config/engine.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "core/os/keyboard.h"
#include "core/variant/typed_array.h"
#include "core/variant/variant_parser.h"
#include "scene/main/node.h"

static constexpr int MAX_DEPTH = 12;
static constexpr int MAX_ELEMENTS = 1000;

static Variant _whole_numbers_to_int(const Variant &p_value) {
	switch (p_value.get_type()) {
		case Variant::FLOAT: {
			const double d = p_value;
			if (d == Math::floor(d) && Math::abs(d) < 9007199254740992.0) {
				return (int64_t)d;
			}
			return p_value;
		}
		case Variant::ARRAY: {
			Array out;
			for (const Variant &v : (Array)p_value) {
				out.push_back(_whole_numbers_to_int(v));
			}
			return out;
		}
		case Variant::DICTIONARY: {
			Dictionary out;
			const Dictionary in = p_value;
			for (const KeyValue<Variant, Variant> &kv : in) {
				out[kv.key] = _whole_numbers_to_int(kv.value);
			}
			return out;
		}
		default:
			return p_value;
	}
}

bool MCPJson::parse(const String &p_text, Variant &r_value, String &r_error) {
	Ref<JSON> json;
	json.instantiate();
	if (json->parse(p_text) != OK) {
		r_error = vformat("Invalid JSON at line %d: %s", json->get_error_line() + 1, json->get_error_message());
		return false;
	}
	r_value = _whole_numbers_to_int(json->get_data());
	return true;
}

String MCPJson::stringify(const Variant &p_value) {
	return JSON::stringify(p_value, "", false, true);
}

static bool _parse_literal(const String &p_text, Variant &r_value) {
	VariantParser::StreamString ss;
	ss.s = p_text;
	String err;
	int line = 0;
	return VariantParser::parse(&ss, r_value, err, line) == OK;
}

Variant MCPJson::encode(const Variant &p_value, int p_depth) {
	if (p_depth > MAX_DEPTH) {
		return "<nested too deeply>";
	}
	switch (p_value.get_type()) {
		case Variant::NIL:
		case Variant::BOOL:
		case Variant::STRING:
			return p_value;
		case Variant::INT: {
			// JSON readers commonly use doubles, which cannot hold larger integers.
			const int64_t i = p_value;
			return Math::abs(i) < 9007199254740992 ? p_value : Variant(itos(i));
		}
		case Variant::FLOAT: {
			const double d = p_value;
			return Math::is_finite(d) ? p_value : Variant(String::num(d));
		}
		case Variant::STRING_NAME:
		case Variant::NODE_PATH:
			return String(p_value);
		case Variant::OBJECT: {
			Object *obj = p_value.get_validated_object();
			if (!obj) {
				return Variant();
			}
			Dictionary d;
			d["_class"] = obj->get_class();
			if (Node *node = Object::cast_to<Node>(obj)) {
				d["_node"] = node->is_inside_tree() ? String(node->get_path()) : String(node->get_name());
			}
			if (Resource *res = Object::cast_to<Resource>(obj)) {
				if (!res->get_path().is_empty()) {
					d["_resource"] = res->get_path();
				}
			}
			d["_object_id"] = itos((int64_t)(uint64_t)obj->get_instance_id());
			return d;
		}
		case Variant::DICTIONARY: {
			Dictionary out;
			const Dictionary in = p_value;
			int count = 0;
			for (const KeyValue<Variant, Variant> &kv : in) {
				if (count++ >= MAX_ELEMENTS) {
					out["_truncated"] = vformat("%d entries in total", in.size());
					break;
				}
				const Variant key = encode(kv.key, p_depth + 1);
				out[key.get_type() == Variant::STRING ? String(key) : stringify(key)] = encode(kv.value, p_depth + 1);
			}
			return out;
		}
		case Variant::RID:
		case Variant::CALLABLE:
		case Variant::SIGNAL:
			return p_value.stringify();
		default:
			break;
	}
	if (p_value.is_array()) {
		const Array in = p_value;
		Array out;
		for (int i = 0; i < in.size(); i++) {
			if (i >= MAX_ELEMENTS) {
				out.push_back(vformat("<truncated, %d elements in total>", in.size()));
				break;
			}
			out.push_back(encode(in[i], p_depth + 1));
		}
		return out;
	}
	String text;
	VariantWriter::write_to_string(p_value, text);
	return text;
}

static Object *_instantiate_class(const String &p_class, String &r_error) {
	if (ClassDB::class_exists(p_class)) {
		if (!ClassDB::can_instantiate(p_class)) {
			r_error = vformat("Class '%s' cannot be instantiated.", p_class);
			return nullptr;
		}
		return ClassDB::instantiate(p_class);
	}
	if (ScriptServer::is_global_class(p_class)) {
		Ref<Script> script = ResourceLoader::load(ScriptServer::get_global_class_path(p_class), "Script");
		if (script.is_valid() && script->is_script_valid()) {
			Object *obj = ClassDB::instantiate(script->get_instance_base_type());
			if (obj) {
				obj->set_script(script);
			}
			return obj;
		}
	}
	r_error = vformat("Unknown class '%s'.", p_class);
	return nullptr;
}

static bool _object_matches(Object *p_object, const PropertyInfo &p_target) {
	if (p_target.type != Variant::OBJECT || !p_object) {
		return true;
	}
	String wanted = p_target.hint_string;
	if (wanted.is_empty() || (p_target.hint != PROPERTY_HINT_RESOURCE_TYPE && p_target.hint != PROPERTY_HINT_NODE_TYPE)) {
		wanted = p_target.class_name;
	}
	if (wanted.is_empty()) {
		return true;
	}
	for (const String &name : wanted.split(",", false)) {
		const String class_name = name.strip_edges();
		if (class_name.begins_with("-")) {
			continue;
		}
		// Script classes are checked by the engine when the value is assigned.
		if (!ClassDB::class_exists(class_name) || p_object->is_class(class_name)) {
			return true;
		}
	}
	return false;
}

static bool _enum_from_name(const String &p_name, const String &p_hint, int64_t &r_value) {
	int64_t next = 0;
	const String wanted = p_name.to_lower().replace_char('_', ' ');
	for (const String &option : p_hint.split(",")) {
		const Vector<String> parts = option.rsplit(":", true, 1);
		if (parts.size() == 2 && parts[1].is_valid_int()) {
			next = parts[1].to_int();
		}
		if (parts[0].strip_edges().to_lower().replace_char('_', ' ') == wanted) {
			r_value = next;
			return true;
		}
		next++;
	}
	return false;
}

static bool _decode_math(const Variant &p_json, Variant::Type p_type, Variant &r_value) {
	const String type_name = Variant::get_type_name(p_type);
	if (p_json.get_type() == Variant::STRING) {
		const String text = p_json;
		if (p_type == Variant::COLOR) {
			if (Color::html_is_valid(text)) {
				r_value = Color::html(text);
				return true;
			}
			if (Color::find_named_color(text) != -1) {
				r_value = Color::named(text);
				return true;
			}
		}
		Variant parsed;
		if (!_parse_literal(text, parsed)) {
			return false;
		}
		if (parsed.get_type() == p_type) {
			r_value = parsed;
			return true;
		}
		if (!Variant::can_convert_strict(parsed.get_type(), p_type)) {
			return false;
		}
		Callable::CallError ce;
		const Variant *arg = &parsed;
		Variant::construct(p_type, r_value, &arg, 1, ce);
		return ce.error == Callable::CallError::CALL_OK;
	}

	Array numbers;
	if (p_json.is_array()) {
		numbers = p_json;
	} else if (p_json.get_type() == Variant::DICTIONARY) {
		const Dictionary d = p_json;
		const char *order_xyzw[] = { "x", "y", "z", "w" };
		const char *order_rgba[] = { "r", "g", "b", "a" };
		for (int i = 0; i < 4; i++) {
			const char *key = p_type == Variant::COLOR ? order_rgba[i] : order_xyzw[i];
			if (d.has(key)) {
				numbers.push_back(d[key]);
			}
		}
		if (numbers.size() != d.size()) {
			return false;
		}
	}
	if (numbers.is_empty()) {
		return false;
	}
	String text = type_name + "(";
	bool first = true;
	for (const Variant &row : numbers) {
		Array cells;
		if (row.is_array()) {
			cells = row;
		} else {
			cells.push_back(row);
		}
		for (const Variant &cell : cells) {
			if (!cell.is_num()) {
				return false;
			}
			text += (first ? "" : ", ") + String::num((double)cell, 16);
			first = false;
		}
	}
	if (p_type == Variant::COLOR && numbers.size() == 3) {
		text += ", 1";
	}
	return _parse_literal(text + ")", r_value) && r_value.get_type() == p_type;
}

bool MCPJson::decode(const Variant &p_json, const PropertyInfo &p_target, Node *p_context, Variant &r_value, String &r_error, const Variant &p_current) {
	const Variant::Type type = p_target.type;

	if (p_json.get_type() == Variant::DICTIONARY) {
		const Dictionary d = p_json;
		Object *obj = nullptr;
		Ref<RefCounted> keep;
		if (d.has("_object_id")) {
			obj = ObjectDB::get_instance(ObjectID((uint64_t)String(d["_object_id"]).to_int()));
			if (!obj) {
				r_error = "The object with that _object_id no longer exists.";
				return false;
			}
		} else if (d.has("_resource")) {
			return decode(d["_resource"], PropertyInfo(Variant::OBJECT, p_target.name, PROPERTY_HINT_RESOURCE_TYPE, p_target.hint_string), p_context, r_value, r_error);
		} else if (d.has("_node")) {
			obj = find_node(d["_node"], p_context, r_error);
			if (!obj) {
				return false;
			}
		} else if (d.has("_class")) {
			obj = _instantiate_class(d["_class"], r_error);
			if (!obj) {
				return false;
			}
			RefCounted *rc = Object::cast_to<RefCounted>(obj);
			if (!rc) {
				memdelete(obj);
				r_error = vformat("'%s' is not a resource, so it cannot be created as a value.", d["_class"]);
				return false;
			}
			keep = Ref<RefCounted>(rc);
			Dictionary properties = d.duplicate();
			properties.erase("_class");
			Dictionary ignored;
			if (!set_properties(obj, properties, p_context, ignored, r_error)) {
				return false;
			}
		} else if (d.has("_var")) {
			if (!_parse_literal(d["_var"], r_value)) {
				r_error = vformat("Could not parse the value '%s'.", d["_var"]);
				return false;
			}
			return true;
		}
		if (obj) {
			if (!_object_matches(obj, p_target)) {
				r_error = vformat("Expected %s, got %s.", p_target.hint_string.is_empty() ? String(p_target.class_name) : p_target.hint_string, obj->get_class());
				return false;
			}
			r_value = Variant(obj);
			return true;
		}
	}

	switch (type) {
		case Variant::NIL: {
			if (p_json.get_type() == Variant::ARRAY) {
				Array out;
				for (const Variant &v : (Array)p_json) {
					Variant item;
					if (!decode(v, PropertyInfo(), p_context, item, r_error)) {
						return false;
					}
					out.push_back(item);
				}
				r_value = out;
			} else if (p_json.get_type() == Variant::DICTIONARY) {
				Dictionary out;
				const Dictionary in = p_json;
				for (const KeyValue<Variant, Variant> &kv : in) {
					Variant item;
					if (!decode(kv.value, PropertyInfo(), p_context, item, r_error)) {
						return false;
					}
					out[kv.key] = item;
				}
				r_value = out;
			} else {
				r_value = p_json;
			}
			return true;
		}
		case Variant::BOOL: {
			if (p_json.get_type() == Variant::BOOL || p_json.is_num()) {
				r_value = (bool)p_json;
				return true;
			}
		} break;
		case Variant::INT: {
			if (p_json.is_num() || p_json.get_type() == Variant::BOOL) {
				r_value = (int64_t)p_json;
				return true;
			}
			if (p_json.get_type() == Variant::STRING) {
				const String text = p_json;
				int64_t value = 0;
				if (p_target.hint == PROPERTY_HINT_ENUM && _enum_from_name(text, p_target.hint_string, value)) {
					r_value = value;
					return true;
				}
				if (text.is_valid_int()) {
					r_value = text.to_int();
					return true;
				}
				if (p_target.hint == PROPERTY_HINT_ENUM) {
					r_error = vformat("'%s' is not one of: %s.", text, p_target.hint_string);
					return false;
				}
			}
		} break;
		case Variant::FLOAT: {
			if (p_json.is_num()) {
				r_value = (double)p_json;
				return true;
			}
			if (p_json.get_type() == Variant::STRING) {
				const String text = p_json;
				if (text.is_valid_float()) {
					r_value = text.to_float();
					return true;
				}
				Variant parsed;
				if (_parse_literal(text, parsed) && parsed.is_num()) { // inf, nan
					r_value = (double)parsed;
					return true;
				}
			}
		} break;
		case Variant::STRING:
		case Variant::STRING_NAME:
		case Variant::NODE_PATH: {
			if (p_json.get_type() == Variant::NIL || p_json.is_array() || p_json.get_type() == Variant::DICTIONARY) {
				break;
			}
			const String text = p_json;
			if (type == Variant::STRING) {
				r_value = text;
			} else if (type == Variant::STRING_NAME) {
				r_value = StringName(text);
			} else {
				r_value = NodePath(text);
			}
			return true;
		}
		case Variant::OBJECT: {
			if (p_json.get_type() == Variant::NIL) {
				r_value = Variant();
				return true;
			}
			if (p_json.get_type() == Variant::STRING) {
				const String text = p_json;
				if (text.is_empty()) {
					r_value = Variant();
					return true;
				}
				Object *obj = nullptr;
				Ref<Resource> res;
				if (text.begins_with("res://") || text.begins_with("uid://") || text.begins_with("user://")) {
					if (!ResourceLoader::exists(text)) {
						r_error = vformat("Resource '%s' does not exist or is not imported yet.", text);
						return false;
					}
					res = ResourceLoader::load(text);
					obj = res.ptr();
					if (!obj) {
						r_error = vformat("Could not load '%s'.", text);
						return false;
					}
				} else {
					obj = find_node(text, p_context, r_error);
					if (!obj) {
						return false;
					}
				}
				if (!_object_matches(obj, p_target)) {
					r_error = vformat("Expected %s, but '%s' is a %s.", p_target.hint_string.is_empty() ? String(p_target.class_name) : p_target.hint_string, text, obj->get_class());
					return false;
				}
				r_value = Variant(obj);
				return true;
			}
		} break;
		case Variant::DICTIONARY: {
			if (p_json.get_type() == Variant::DICTIONARY) {
				Variant decoded;
				if (!decode(p_json, PropertyInfo(), p_context, decoded, r_error)) {
					return false;
				}
				if (p_current.get_type() == Variant::DICTIONARY && ((Dictionary)p_current).is_typed()) {
					Dictionary typed = ((Dictionary)p_current).duplicate();
					typed.clear();
					typed.assign(decoded);
					r_value = typed;
				} else {
					r_value = decoded;
				}
				return true;
			}
		} break;
		case Variant::ARRAY: {
			if (p_json.is_array()) {
				PropertyInfo element;
				Array out;
				if (p_current.get_type() == Variant::ARRAY && ((Array)p_current).is_typed()) {
					const Array current = p_current;
					out.set_typed(current.get_typed_builtin(), current.get_typed_class_name(), current.get_typed_script());
					element.type = (Variant::Type)current.get_typed_builtin();
					element.class_name = current.get_typed_class_name();
				}
				for (const Variant &v : (Array)p_json) {
					Variant item;
					if (!decode(v, element, p_context, item, r_error)) {
						return false;
					}
					out.push_back(item);
				}
				r_value = out;
				return true;
			}
		} break;
		case Variant::RID:
		case Variant::CALLABLE:
		case Variant::SIGNAL: {
			r_error = vformat("A %s cannot be given as JSON; use the code tool instead.", Variant::get_type_name(type));
			return false;
		}
		default: {
			if (type >= Variant::PACKED_BYTE_ARRAY) {
				if (!p_json.is_array()) {
					break;
				}
				PropertyInfo element;
				switch (type) {
					case Variant::PACKED_VECTOR2_ARRAY:
						element.type = Variant::VECTOR2;
						break;
					case Variant::PACKED_VECTOR3_ARRAY:
						element.type = Variant::VECTOR3;
						break;
					case Variant::PACKED_VECTOR4_ARRAY:
						element.type = Variant::VECTOR4;
						break;
					case Variant::PACKED_COLOR_ARRAY:
						element.type = Variant::COLOR;
						break;
					case Variant::PACKED_STRING_ARRAY:
						element.type = Variant::STRING;
						break;
					default:
						element.type = (type == Variant::PACKED_FLOAT32_ARRAY || type == Variant::PACKED_FLOAT64_ARRAY) ? Variant::FLOAT : Variant::INT;
						break;
				}
				Array items;
				for (const Variant &v : (Array)p_json) {
					Variant item;
					if (!decode(v, element, p_context, item, r_error)) {
						return false;
					}
					items.push_back(item);
				}
				const Variant source = items;
				const Variant *arg = &source;
				Callable::CallError ce;
				Variant::construct(type, r_value, &arg, 1, ce);
				if (ce.error == Callable::CallError::CALL_OK) {
					return true;
				}
			} else if (_decode_math(p_json, type, r_value)) {
				return true;
			}
		} break;
	}
	r_error = vformat("Cannot convert %s to %s.", stringify(p_json).left(200), Variant::get_type_name(type));
	return false;
}

Node *MCPJson::find_node(const String &p_path, Node *p_context, String &r_error) {
	String path = p_path.strip_edges();
	if (path.begins_with("id:")) {
		Node *node = ObjectDB::get_instance<Node>(ObjectID((uint64_t)path.substr(3).to_int()));
		if (!node) {
			r_error = vformat("No node with %s.", path);
		}
		return node;
	}
	if (!p_context) {
		r_error = "No scene is open.";
		return nullptr;
	}
	if (path.is_empty() || path == ".") {
		return p_context;
	}
	Node *node = p_context->get_node_or_null(NodePath(path));
	if (!node) {
		// Accept paths that start with the name of the root node, as shown in scene trees.
		const String root_name = p_context->get_name();
		if (path == root_name) {
			return p_context;
		}
		if (path.begins_with(root_name + "/")) {
			node = p_context->get_node_or_null(NodePath(path.substr(root_name.length() + 1)));
		}
	}
	if (!node) {
		r_error = vformat("Node '%s' was not found. Paths are relative to the scene root '%s' (use \".\" for the root itself).", path, p_context->get_name());
	}
	return node;
}

Object *MCPJson::find_object(const String &p_target, Node *p_context, String &r_error) {
	if (p_target.begins_with("id:")) {
		Object *obj = ObjectDB::get_instance(ObjectID((uint64_t)p_target.substr(3).to_int()));
		if (!obj) {
			r_error = vformat("No object with %s.", p_target);
		}
		return obj;
	}
	if (Engine::get_singleton()->has_singleton(p_target)) {
		return Engine::get_singleton()->get_singleton_object(p_target);
	}
	Object *node = find_node(p_target, p_context, r_error);
	if (!node) {
		r_error += " A target can also be an engine singleton such as \"Engine\", or \"id:<object id>\".";
	}
	return node;
}

static bool _find_property(Object *p_object, const StringName &p_name, PropertyInfo &r_info) {
	List<PropertyInfo> list;
	p_object->get_property_list(&list);
	for (const PropertyInfo &pi : list) {
		if (pi.name == p_name && !(pi.usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP))) {
			r_info = pi;
			return true;
		}
	}
	bool valid = false;
	const Variant value = p_object->get(p_name, &valid);
	if (valid || String(p_name).begins_with("metadata/")) {
		r_info = PropertyInfo(value.get_type(), p_name);
		return true;
	}
	return false;
}

static String _unknown_property(Object *p_object, const String &p_name) {
	List<PropertyInfo> list;
	p_object->get_property_list(&list);
	String best;
	float best_score = 0.4;
	for (const PropertyInfo &pi : list) {
		if (pi.usage & PROPERTY_USAGE_EDITOR) {
			const float score = String(pi.name).similarity(p_name);
			if (score > best_score) {
				best_score = score;
				best = pi.name;
			}
		}
	}
	String message = vformat("%s has no property '%s'.", p_object->get_class(), p_name);
	if (!best.is_empty()) {
		message += vformat(" Did you mean '%s'?", best);
	}
	return message;
}

static bool _set_nested(const Variant &p_base, const Vector<String> &p_names, int p_index, const Variant &p_json, Node *p_context, Variant &r_value, String &r_error) {
	bool valid = false;
	r_value = p_base.duplicate();
	const Variant current = r_value.get_named(p_names[p_index], valid);
	if (!valid) {
		r_error = vformat("%s has no member '%s'.", Variant::get_type_name(p_base.get_type()), p_names[p_index]);
		return false;
	}
	Variant next;
	if (p_index + 1 < p_names.size()) {
		if (!_set_nested(current, p_names, p_index + 1, p_json, p_context, next, r_error)) {
			return false;
		}
	} else if (!MCPJson::decode(p_json, PropertyInfo(current.get_type(), ""), p_context, next, r_error)) {
		return false;
	}
	r_value.set_named(p_names[p_index], next, valid);
	return valid;
}

bool MCPJson::prepare_set(Object *p_object, const String &p_path, const Variant &p_json, Node *p_context, Object *&r_target, StringName &r_property, Variant &r_value, String &r_error) {
	PropertyInfo info;
	r_target = p_object;
	if (_find_property(p_object, p_path, info)) {
		r_property = p_path;
		if (info.usage & PROPERTY_USAGE_READ_ONLY) {
			r_error = vformat("Property '%s' is read-only.", p_path);
			return false;
		}
		if (!decode(p_json, info, p_context, r_value, r_error, p_object->get(p_path))) {
			r_error = vformat("Property '%s': %s", p_path, r_error);
			return false;
		}
		return true;
	}
	Vector<String> names = p_path.split(":");
	if (names.size() < 2 || !_find_property(p_object, names[0], info)) {
		r_error = _unknown_property(p_object, names[0]);
		return false;
	}
	r_property = names[0];
	names.remove_at(0);
	const Variant base = p_object->get(r_property);
	if (base.get_type() == Variant::OBJECT) {
		Object *inner = base.get_validated_object();
		if (!inner) {
			r_error = vformat("Property '%s' is empty, so '%s' cannot be set.", r_property, p_path);
			return false;
		}
		return prepare_set(inner, String(":").join(names), p_json, p_context, r_target, r_property, r_value, r_error);
	}
	if (!_set_nested(base, names, 0, p_json, p_context, r_value, r_error)) {
		r_error = vformat("Property '%s': %s", p_path, r_error);
		return false;
	}
	return true;
}

bool MCPJson::get_property(Object *p_object, const String &p_path, Variant &r_value, String &r_error) {
	bool valid = false;
	r_value = p_object->get(p_path, &valid);
	if (!valid) {
		r_value = p_object->get_indexed(NodePath(p_path).get_as_property_path().get_subnames(), &valid);
	}
	if (!valid) {
		PropertyInfo info;
		if (_find_property(p_object, p_path, info)) {
			r_value = p_object->get(p_path);
			return true;
		}
		r_error = _unknown_property(p_object, p_path);
	}
	return valid;
}

bool MCPJson::set_properties(Object *p_object, const Dictionary &p_properties, Node *p_context, Dictionary &r_result, String &r_error) {
	for (const KeyValue<Variant, Variant> &kv : p_properties) {
		Object *target = nullptr;
		StringName property;
		Variant value;
		if (!prepare_set(p_object, kv.key, kv.value, p_context, target, property, value, r_error)) {
			return false;
		}
		bool valid = false;
		target->set(property, value, &valid);
		if (!valid) {
			r_error = vformat("The engine rejected the value for '%s'.", kv.key);
			return false;
		}
		Variant now;
		String ignored;
		get_property(p_object, kv.key, now, ignored);
		r_result[kv.key] = encode(now);
	}
	return true;
}

Dictionary MCPJson::get_properties(Object *p_object, bool p_all) {
	Dictionary out;
	List<PropertyInfo> list;
	p_object->get_property_list(&list);
	const StringName class_name = p_object->get_class_name();
	for (const PropertyInfo &pi : list) {
		const bool script_variable = pi.usage & PROPERTY_USAGE_SCRIPT_VARIABLE;
		if (!(pi.usage & PROPERTY_USAGE_EDITOR) && !script_variable) {
			continue;
		}
		if (pi.usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP)) {
			continue;
		}
		const Variant value = p_object->get(pi.name);
		if (!p_all && !script_variable) {
			bool valid = false;
			const Variant initial = ClassDB::class_get_default_property_value(class_name, pi.name, &valid);
			if (value.get_type() == Variant::NIL || (valid && value == initial)) {
				continue;
			}
		}
		out[pi.name] = encode(value);
	}
	return out;
}

bool MCPJson::call_method(Object *p_object, const StringName &p_method, const Array &p_args, Node *p_context, Variant &r_result, String &r_error) {
	if (!p_object->has_method(p_method)) {
		List<MethodInfo> methods;
		p_object->get_method_list(&methods);
		String best;
		float best_score = 0.4;
		for (const MethodInfo &mi : methods) {
			const float score = String(mi.name).similarity(p_method);
			if (score > best_score) {
				best_score = score;
				best = mi.name;
			}
		}
		r_error = vformat("%s has no method '%s'.", p_object->get_class(), p_method);
		if (!best.is_empty()) {
			r_error += vformat(" Did you mean '%s'?", best);
		}
		return false;
	}
	MethodInfo method;
	List<MethodInfo> methods;
	p_object->get_method_list(&methods);
	for (const MethodInfo &mi : methods) {
		if (mi.name == p_method) {
			method = mi;
			break;
		}
	}
	Vector<Variant> values;
	values.resize(p_args.size());
	for (int i = 0; i < p_args.size(); i++) {
		const PropertyInfo target = i < method.arguments.size() ? method.arguments[i] : PropertyInfo();
		if (!decode(p_args[i], target, p_context, values.write[i], r_error)) {
			r_error = vformat("Argument %d of %s(): %s", i + 1, p_method, r_error);
			return false;
		}
	}
	Vector<const Variant *> pointers;
	for (int i = 0; i < values.size(); i++) {
		pointers.push_back(&values[i]);
	}
	Callable::CallError ce;
	r_result = p_object->callp(p_method, const_cast<const Variant **>(pointers.ptr()), pointers.size(), ce);
	if (ce.error != Callable::CallError::CALL_OK) {
		r_error = Variant::get_call_error_text(p_object, p_method, const_cast<const Variant **>(pointers.ptr()), pointers.size(), ce);
		return false;
	}
	return true;
}

Dictionary MCPJson::describe_node(Node *p_node, Node *p_root, int p_depth, bool p_instances, int &r_budget) {
	r_budget--;
	Dictionary d;
	d["name"] = p_node->get_name();
	d["type"] = p_node->get_class();
	Ref<Script> script = p_node->get_script();
	if (script.is_valid()) {
		d["script"] = script->get_path();
	}
	const bool instance = p_node != p_root && !p_node->get_scene_file_path().is_empty();
	if (instance) {
		d["scene"] = p_node->get_scene_file_path();
	}
	const int count = p_node->get_child_count(false);
	if (count == 0) {
		return d;
	}
	// Children that belong to an instanced scene are normally edited in that scene.
	if (p_depth <= 0 || r_budget <= 0 || (instance && !p_instances && !p_root->is_editable_instance(p_node))) {
		d["child_count"] = count;
		return d;
	}
	Array children;
	for (int i = 0; i < count; i++) {
		if (r_budget <= 0) {
			d["child_count"] = count;
			break;
		}
		children.push_back(describe_node(p_node->get_child(i, false), p_root, p_depth - 1, p_instances, r_budget));
	}
	d["children"] = children;
	return d;
}

Ref<InputEvent> MCPJson::make_input_event(const Variant &p_description, String &r_error) {
	Dictionary d;
	if (p_description.get_type() == Variant::DICTIONARY) {
		d = p_description;
	} else {
		const String text = p_description;
		const Vector<String> parts = text.split(":");
		if (text.begins_with("mouse_")) {
			d["type"] = "mouse_button";
			d["button"] = text.trim_prefix("mouse_");
		} else if (parts[0] == "joy_button" && parts.size() == 2) {
			d["type"] = "joy_button";
			d["button"] = parts[1].to_int();
		} else if (parts[0] == "joy_axis" && parts.size() == 3) {
			d["type"] = "joy_axis";
			d["axis"] = parts[1].to_int();
			d["value"] = parts[2].to_float();
		} else {
			d["type"] = "key";
			d["key"] = text;
		}
	}
	const String type = d.get("type", "key");
	const bool pressed = d.get("pressed", true);

	Ref<InputEvent> event;
	if (type == "key") {
		const String name = d.get("key", "");
		Key code = Key::NONE;
		BitField<KeyModifierMask> modifiers = {};
		const Vector<String> parts = name == "+" ? Vector<String>{ "+" } : name.split("+", false);
		for (int i = 0; i < parts.size(); i++) {
			const String part = parts[i].strip_edges();
			const String lower = part.to_lower();
			if (i < parts.size() - 1) {
				if (lower == "ctrl" || lower == "control") {
					modifiers.set_flag(KeyModifierMask::CTRL);
				} else if (lower == "shift") {
					modifiers.set_flag(KeyModifierMask::SHIFT);
				} else if (lower == "alt") {
					modifiers.set_flag(KeyModifierMask::ALT);
				} else if (lower == "meta" || lower == "cmd" || lower == "super") {
					modifiers.set_flag(KeyModifierMask::META);
				} else {
					r_error = vformat("Unknown modifier '%s'.", part);
					return Ref<InputEvent>();
				}
			} else {
				code = find_keycode(part.length() == 1 ? part.to_upper() : part);
				if (code == Key::NONE && part.length() == 1) {
					code = (Key)(char32_t)part.to_upper()[0];
				}
			}
		}
		if (code == Key::NONE) {
			r_error = vformat("Unknown key '%s'. Use names such as \"Space\", \"Enter\", \"Escape\", \"Left\" or \"A\".", name);
			return Ref<InputEvent>();
		}
		Ref<InputEventKey> key;
		key.instantiate();
		key->set_physical_keycode(code);
		key->set_keycode(code);
		key->set_key_label(code);
		key->set_pressed(pressed);
		key->set_echo(d.get("echo", false));
		key->set_ctrl_pressed(modifiers.has_flag(KeyModifierMask::CTRL) || (bool)d.get("ctrl", false));
		key->set_shift_pressed(modifiers.has_flag(KeyModifierMask::SHIFT) || (bool)d.get("shift", false));
		key->set_alt_pressed(modifiers.has_flag(KeyModifierMask::ALT) || (bool)d.get("alt", false));
		key->set_meta_pressed(modifiers.has_flag(KeyModifierMask::META) || (bool)d.get("meta", false));
		if (code == Key::SPACE) {
			key->set_unicode(' ');
		} else if ((int64_t)code > 32 && (int64_t)code < 127) {
			const char32_t c = (char32_t)code;
			key->set_unicode(key->is_shift_pressed() ? c : String::char_lowercase(c));
		}
		event = key;
	} else if (type == "action") {
		Ref<InputEventAction> action;
		action.instantiate();
		action->set_action(StringName(String(d.get("action", ""))));
		action->set_pressed(pressed);
		action->set_strength(d.get("strength", pressed ? 1.0 : 0.0));
		event = action;
	} else if (type == "mouse_button" || type == "mouse_motion") {
		Ref<InputEventMouse> mouse;
		if (type == "mouse_button") {
			Ref<InputEventMouseButton> button;
			button.instantiate();
			const Variant which = d.get("button", "left");
			MouseButton index = MouseButton::NONE;
			if (which.is_num()) {
				index = (MouseButton)(int)which;
			} else {
				const char *names[] = { "", "left", "right", "middle", "wheel_up", "wheel_down", "wheel_left", "wheel_right", "xbutton1", "xbutton2" };
				for (int i = 1; i < 10; i++) {
					if (String(which) == names[i]) {
						index = (MouseButton)i;
					}
				}
			}
			if (index == MouseButton::NONE) {
				r_error = vformat("Unknown mouse button '%s'.", which);
				return Ref<InputEvent>();
			}
			button->set_button_index(index);
			button->set_pressed(pressed);
			button->set_double_click(d.get("double_click", false));
			if (pressed) {
				button->set_button_mask(mouse_button_to_mask(index));
			}
			mouse = button;
		} else {
			Ref<InputEventMouseMotion> motion;
			motion.instantiate();
			Variant relative = Vector2();
			if (d.has("relative") && !decode(d["relative"], PropertyInfo(Variant::VECTOR2, "relative"), nullptr, relative, r_error)) {
				return Ref<InputEvent>();
			}
			motion->set_relative(relative);
			motion->set_relative_screen_position(relative);
			motion->set_button_mask(BitField<MouseButtonMask>((int64_t)d.get("button_mask", 0)));
			mouse = motion;
		}
		Variant position = Vector2();
		if (d.has("position") && !decode(d["position"], PropertyInfo(Variant::VECTOR2, "position"), nullptr, position, r_error)) {
			return Ref<InputEvent>();
		}
		mouse->set_position(position);
		mouse->set_global_position(position);
		event = mouse;
	} else if (type == "joy_button") {
		Ref<InputEventJoypadButton> button;
		button.instantiate();
		button->set_button_index((JoyButton)(int)d.get("button", 0));
		button->set_pressed(pressed);
		button->set_pressure(pressed ? 1.0 : 0.0);
		event = button;
	} else if (type == "joy_axis") {
		Ref<InputEventJoypadMotion> motion;
		motion.instantiate();
		motion->set_axis((JoyAxis)(int)d.get("axis", 0));
		motion->set_axis_value(d.get("value", 0.0));
		event = motion;
	} else {
		r_error = vformat("Unknown input event type '%s'.", type);
	}
	if (event.is_valid() && d.has("device")) {
		event->set_device(d["device"]);
	}
	return event;
}

Vector<uint8_t> MCPJson::encode_png(const Ref<Image> &p_image, int p_max_size, Size2i &r_size) {
	Ref<Image> image = p_image->duplicate();
	if (image->is_compressed()) {
		image->decompress();
	}
	image->clear_mipmaps();
	image->convert(Image::FORMAT_RGB8);
	const int longest = MAX(image->get_width(), image->get_height());
	if (p_max_size > 0 && longest > p_max_size) {
		const float scale = (float)p_max_size / longest;
		image->resize(MAX(1, (int)(image->get_width() * scale)), MAX(1, (int)(image->get_height() * scale)), Image::INTERPOLATE_LANCZOS);
	}
	r_size = image->get_size();
	return image->save_png_to_buffer();
}
