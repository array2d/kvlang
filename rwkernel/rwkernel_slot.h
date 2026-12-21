#pragma once

#include "kvlang_runtime.h"
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef struct {
    void *space;
    const char *source;
    const char *destination;
    const char *type;
    const KVLangSlot *inputs;
    unsigned count;
    const kvspace_anchor_t *anchor;
    const char *suffix;
} RWKernelCall;

static inline bool slot_is(KVLangSlice slice, const char *type) {
    return slice.length == strlen(type) && !memcmp(slice.data, type, slice.length);
}

static inline int slot_put(const RWKernelCall *call, const char *type, const void *data, uint32_t length) {
    if (*call->type && strcmp(call->type, type))
        return -EINVAL;
    return kvlangXvalueNewAt(call->space, call->suffix, call->anchor, data, length, type) ? 0 : -ENOMEM;
}

static inline bool slot_integer(KVLangSlot slot, int64_t *number) {
    if (!slot_is(slot.type, "int64") || slot.body.length != sizeof *number)
        return false;
    memcpy(number, slot.body.data, sizeof *number);
    return true;
}

static inline bool slot_string(KVLangSlot slot) {
    return slot.type.length >= 12 && slot.type.data[0] == '[' && !(slot.body.length % 4) &&
           !memcmp(slot.type.data + slot.type.length - 11, "]char/utf32", 11) &&
           !memchr(slot.type.data, ',', slot.type.length);
}

static inline const char *indexed_map_pointer(KVLangSlice type) {
    if (slot_is(type, "'[int64]'int64") || slot_is(type, "'int64'int64"))
        return "*int64";
    if (slot_is(type, "'[int64]'[]char/utf32"))
        return "*[]char/utf32";
    return NULL;
}

static inline int compact_shape(KVLangSlice type, const KVLangSlot *indices, unsigned count,
                                size_t *size, size_t *offset, const char **element) {
    const uint8_t *cursor = type.data, *end = cursor + type.length;
    if (cursor == end || *cursor++ != '[')
        return -EINVAL;
    *size = 8;
    *offset = 0;
    unsigned axis = 0;
    for (;;) {
        if (cursor == end || *cursor < '0' || *cursor > '9')
            return -EINVAL;
        uint64_t width = 0;
        while (cursor < end && *cursor >= '0' && *cursor <= '9') {
            width = width * 10 + (*cursor++ - '0');
            if (width > UINT32_MAX)
                return -EOVERFLOW;
        }
        if (cursor == end || axis == 64 || !width)
            return -EINVAL;
        if (width > UINT32_MAX / *size)
            return -EOVERFLOW;
        *size *= width;
        if (indices) {
            int64_t index;
            if (axis >= count || !slot_integer(indices[axis], &index))
                return -EINVAL;
            if (index < 0 || (uint64_t)index >= width)
                return -ERANGE;
            *offset = *offset * width + index;
        }
        ++axis;
        if (*cursor == ']')
            break;
        if (*cursor++ != ',')
            return -EINVAL;
    }
    if (indices && axis != count)
        return -EINVAL;
    ++cursor;
    KVLangSlice base = {cursor, end - cursor};
    *element = slot_is(base, "int64") ? "int64" : slot_is(base, "float64") ? "float64" : NULL;
    return *element ? 0 : -ENOTSUP;
}

static inline int compact_create(void *space, const char *destination, const char *type) {
    size_t size, offset;
    const char *element;
    int status = compact_shape((KVLangSlice){(const uint8_t *)type, strlen(type)}, NULL, 0,
                               &size, &offset, &element);
    if (status)
        return status;
    uint8_t *wire = kvlangXvalueHeadReserve(space, destination, size, type);
    if (!wire)
        return -ENOMEM;
    memset(wire + KVSPACE_XVALUE_HEAD_LEN, 0, size);
    return 0;
}
