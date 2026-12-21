// def rwkernel json/_to(*map|int64|float64|bool|[]char/utf32|'[int64]'[]char/utf32|'[int64]'int64|'int64'int64|[]uint8|uint8|[]char/utf8 #value) -> ([]char/utf32 #text)
#include "kvlang_runtime.h"

#include <json-c/json.h>

static int load_json(void *space, const char *key, KVLangSlot value, struct json_object **out) {
    if (slot_is(value.type, "None")) {
        *out = NULL;
        return 0;
    }
    if (!slot_is(value.type, "map") && *value.type.data != '\'') {
        HostOperand item = {.value = value};
        int status = 0;
        if (vector_of(value.type, "uint8")) {
            *out = json_object_new_array();
            for (size_t i = 0; i < value.body.length; ++i)
                json_object_array_add(*out, json_object_new_int(value.body.data[i]));
            return 0;
        }
        status = decode_text(&item);
        if (!status) {
            if (slot_string(value) || vector_of(value.type, "char/utf8"))
                *out = json_object_new_string_len(item.text, item.length);
            else
                *out = json_tokener_parse(item.text);
            if (!*out)
                status = -EINVAL;
        }
        free(item.text);
        return status;
    }
    bool array = slot_is(value.type, "map") ? slot_is(value.body, "[") :
                 value.type.length >= 9 && !memcmp(value.type.data, "'[int64]'", 9);
    kvspace_anchor_t anchor;
    int status = group_anchor(space, key, &anchor);
    if (status)
        return status;
    char path[4096];
    status = member_key(path, key, "%s", "");
    uint64_t length;
    if (!status)
        status = kvspaceList(space, path, strlen(path), NULL, KVSPACE_TEXT_LITERAL, NULL, 0, &length, NULL, NULL);
    if (status)
        return status;
    char *names = malloc(length + 1);
    if (!names)
        return -ENOMEM;
    status = kvspaceList(space, path, strlen(path), NULL, KVSPACE_TEXT_LITERAL, names, length, &length, NULL, NULL);
    *out = array ? json_object_new_array() : json_object_new_object();
    for (char *name = names; !status && name < names + length; name += strlen(name) + 1) {
        if (!*name || strchr(name, '/'))
            continue;
        KVLangSlot member;
        status = group_member(space, &anchor, name, &member);
        if (!status)
            status = member_key(path, key, "%s", name);
        struct json_object *child = NULL;
        if (!status)
            status = load_json(space, path, member, &child);
        if (!status && array) {
            size_t index;
            char extra;
            if (sscanf(name, "[%zu]%c", &index, &extra) != 1 || index >= length)
                status = -EINVAL;
            else
                status = json_object_array_put_idx(*out, index, child);
        } else if (!status)
            status = json_object_object_add(*out, name, child);
        if (status)
            json_object_put(child);
    }
    free(names);
    return status;
}

static int rwkernel_json_to(HostCall *call) {
    struct json_object *value = NULL;
    int status = load_json(call->space, call->inputs[0].key, call->inputs[0].value, &value);
    if (!status) {
        const char *text = json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        status = put_text(call, text, strlen(text));
    }
    json_object_put(value);
    return status;
}
