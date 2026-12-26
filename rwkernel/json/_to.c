// def rwkernel json/_to(*map|int64|float64|bool|[]char/utf32|'[int64]'[]char/utf32|'[int64]'int64|'int64'int64|[]uint8|uint8|[]char/utf8 #value) -> ([]char/utf32 #text)
#include "kvlang_runtime.h"

#include <json-c/json.h>

static int load_json(void *space, HostKey key, KVLangSlot value, struct json_object **out) {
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
    int status = group_anchor(space, key, &anchor, false);
    if (status)
        return status;
    kvspace_listing_t listing = {0};
    status = kvspaceListMembers(space, NULL, 0, &anchor, KVSPACE_KEY_SEGMENTS, &listing);
    if (status)
        return status;
    *out = array ? json_object_new_array() : json_object_new_object();
    if (!listing.count)
        return 0;
    listing.member_capacity = listing.count;
    listing.data_capacity = listing.bytes;
    listing.members = calloc(listing.count, sizeof *listing.members);
    listing.data = malloc(listing.bytes);
    if (!listing.data || !listing.members)
        status = -ENOMEM;
    else
        status = kvspaceListMembers(space, NULL, 0, &anchor, KVSPACE_KEY_SEGMENTS, &listing);
    for (uint64_t i = 0; !status && i < listing.count; ++i) {
        kvspace_segment_t name = listing.members[i];
        if (name.directory)
            continue;
        HostKey member = {.parent = &anchor, .member = name};
        KVLangSlot item;
        status = read_group_member(space, member, &item);
        struct json_object *child = NULL;
        if (!status)
            status = load_json(space, member, item, &child);
        if (!status && name.type == KVSPACE_INT64) {
            int64_t index;
            memcpy(&index, name.data, sizeof index);
            if (array) {
                status = index < 0 || (uint64_t)index >= listing.count ? -EINVAL :
                         json_object_array_put_idx(*out, index, child);
            } else {
                char decimal[32];
                snprintf(decimal, sizeof decimal, "%" PRId64, index);
                status = json_object_object_add(*out, decimal, child);
            }
        } else if (!status && !array && name.type == KVSPACE_STRING) {
            char *label = strndup(name.data, name.length);
            status = label ? json_object_object_add(*out, label, child) : -ENOMEM;
            free(label);
        } else if (!status) {
            status = -EINVAL;
        }
        if (status)
            json_object_put(child);
    }
    free(listing.data);
    free(listing.members);
    return status;
}

static int rwkernel_json_to(HostCall *call) {
    struct json_object *value = NULL;
    int status = load_json(call->space, (HostKey){.root = call->inputs[0].key}, call->inputs[0].value, &value);
    if (!status) {
        const char *text = json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
        status = put_text(call, text, strlen(text));
    }
    json_object_put(value);
    return status;
}
