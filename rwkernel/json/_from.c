// def rwkernel json/_from([]char/utf32|[]char/utf8 #text) -> (*map|int64|float64|bool|[]char/utf32 #value)
#include "kvlang_runtime.h"

#include <json-c/json.h>

static const char *json_type_name(struct json_object *value) {
    switch (json_object_get_type(value)) {
    case json_type_array:
    case json_type_object: return "map";
    case json_type_string: return "[]char/utf32";
    case json_type_int: return "int64";
    case json_type_boolean: return "bool";
    case json_type_double: return "float64";
    case json_type_null: return "None";
    }
    return NULL;
}

static int store_json(void *space, const char *key, struct json_object *value) {
    const char *type = json_type_name(value);
    char member[4096];
    int status;
    switch (json_object_get_type(value)) {
    case json_type_object:
        status = start_group(space, key, type, false);
        json_object_object_foreach(value, name, child) {
            if (!*name || strchr(name, '/'))
                return -EINVAL;
            if (!status)
                status = member_key(member, key, "%s", name);
            if (!status)
                status = store_json(space, member, child);
        }
        return status;
    case json_type_array:
        status = start_group(space, key, type, true);
        for (size_t i = 0; !status && i < json_object_array_length(value); ++i) {
            status = member_key(member, key, "[%zu]", i);
            if (!status)
                status = store_json(space, member, json_object_array_get_idx(value, i));
        }
        return status;
    case json_type_string:
        return store_text(space, key, json_object_get_string(value), json_object_get_string_len(value));
    case json_type_int:
        return kvlangXvalueNewInt64(space, key, json_object_get_int64(value), type) ? 0 : -ENOMEM;
    case json_type_boolean:
        return kvlangXvalueNewBool(space, key, json_object_get_boolean(value), type) ? 0 : -ENOMEM;
    case json_type_double:
        return kvlangXvalueNewFloat64(space, key, json_object_get_double(value), type) ? 0 : -ENOMEM;
    case json_type_null:
        return kvlangXvalueNewT(space, key, NULL, 0, type) ? 0 : -ENOMEM;
    }
    return -EINVAL;
}

static int rwkernel_json_from(HostCall *call) {
    struct json_tokener *parser = json_tokener_new();
    if (!parser)
        return -ENOMEM;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    struct json_object *value = json_tokener_parse_ex(parser, call->inputs[0].text, -1);
    HostOperand *output = call->outputs;
    int status = -EINVAL;
    if (json_tokener_get_error(parser) == json_tokener_success && call->inputs[0].length == strlen(call->inputs[0].text) &&
        (!output->value.type.length || slot_is(output->value.type, json_type_name(value))))
        status = *output->key ? store_json(call->space, output->key, value) : 0;
    json_object_put(value);
    json_tokener_free(parser);
    return status;
}
