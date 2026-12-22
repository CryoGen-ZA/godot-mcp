#pragma once

#include "core/input/input_event.h"
#include "core/object/object.h"
#include "core/variant/variant.h"

class Image;
class Node;

// Conversion between plain JSON, as agents write it, and engine values, plus the
// object helpers that need it. Shared by the editor and the running game.
//
// Engine -> JSON: numbers, strings, arrays and dictionaries map directly; math types become
// their GDScript constructor text ("Vector2(1, 2)"); objects become a small description
// with an "_object_id" that can be passed back in.
// JSON -> engine: converted towards the type that the property or argument expects.
namespace MCPJson {

// Parses JSON and turns whole numbers into integers (Godot's parser yields only floats).
bool parse(const String &p_text, Variant &r_value, String &r_error);
String stringify(const Variant &p_value);

Variant encode(const Variant &p_value, int p_depth = 0);
bool decode(const Variant &p_json, const PropertyInfo &p_target, Node *p_context, Variant &r_value, String &r_error, const Variant &p_current = Variant());

// Target forms: "id:123", an engine singleton name, or a node path relative to p_context.
Object *find_object(const String &p_target, Node *p_context, String &r_error);
Node *find_node(const String &p_path, Node *p_context, String &r_error);

// Finds what "a:b:c" refers to and computes the full new value of the owning property.
bool prepare_set(Object *p_object, const String &p_path, const Variant &p_json, Node *p_context, Object *&r_target, StringName &r_property, Variant &r_value, String &r_error);
bool set_properties(Object *p_object, const Dictionary &p_properties, Node *p_context, Dictionary &r_result, String &r_error);
bool get_property(Object *p_object, const String &p_path, Variant &r_value, String &r_error);
Dictionary get_properties(Object *p_object, bool p_all);
bool call_method(Object *p_object, const StringName &p_method, const Array &p_args, Node *p_context, Variant &r_result, String &r_error);

Dictionary describe_node(Node *p_node, Node *p_root, int p_depth, bool p_instances, int &r_budget);

// Accepts "Ctrl+S", "mouse_left", "joy_button:0", "joy_axis:0:-1" or a dictionary with "type".
Ref<InputEvent> make_input_event(const Variant &p_description, String &r_error);

// Shrinks the image to fit p_max_size (0 keeps it) and encodes it as PNG.
Vector<uint8_t> encode_png(const Ref<Image> &p_image, int p_max_size, Size2i &r_size);

} // namespace MCPJson
