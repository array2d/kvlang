#pragma once

#include "kvlang_runtime.h"
#include "rwkernel_argument.h"
#include <architecture.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <kvlangxvalue/langtype.h>

typedef struct {
    void *space;
    KVLangSlice source, destination;
    const char *type;
    const KVLangSlot *inputs;
    unsigned count;
    const kvspace_anchor_t *anchor, *library;
    KVLangRuntime *runtime;
    uint64_t thread_identifier;
    uint32_t stack_identifier;
    const char *stack_key;
    const void *types;
    int (*storage_bytes)(const void *, const char *, uint32_t *);
} RWKernelCall;

static inline int slot_read_resource(void *space, const kvspace_anchor_t *anchor, const void *key, size_t length,
                                     kvspace_key_format_t format, KVLangDeviceSnapshot *snapshot,
                                     kvspace_resource_t *resource, KVLangSlice *type) {
    uint64_t size;
    int status = kvspaceReadResource(space, key, length, anchor, format, resource,
                                     snapshot->data, sizeof snapshot->data, &size);
    if (status) return status;
    const uint8_t *record = resource->attributes.data;
    if (resource->attributes.length < 4 || record[0] != KVLANG_XVALUE_ATTR_TAG_LANGTYPE ||
        resource->attributes.length != 3u + record[1] + ((unsigned)record[2] << 8)) return -EBADMSG;
    *type = (KVLangSlice){record + 3, resource->attributes.length - 3};
    return 0;
}

static inline int device_snapshot(KVLangDeviceMemory *memory, void *space, const kvspace_anchor_t *anchor,
                                  const void *key, size_t length, kvspace_key_format_t format, KVLangSlot *slot) {
    if (!memory) return -EXDEV;
    if (!*memory->cursor) {
        *memory->cursor = (KVLangDeviceSnapshot *)malloc(sizeof **memory->cursor);
        if (!*memory->cursor) return -ENOMEM;
        (*memory->cursor)->next = NULL;
    }
    KVLangDeviceSnapshot *snapshot = *memory->cursor;
    kvspace_resource_t resource;
    int status = slot_read_resource(space, anchor, key, length, format, snapshot, &resource, &slot->type);
    if (status) return status;
    kvspace_resource_identity_t identity = resource.identity;
    if (resource.storage != KVSPACE_STORAGE_DEVICE_MEMORY ||
        identity.reclaimer.length != memory->reclaimer.length ||
        memcmp(identity.reclaimer.data, memory->reclaimer.data, memory->reclaimer.length)) return -EXDEV;
    if (resource.descriptor.length != memory->descriptor_size ||
        identity.allocation.length != memory->allocation_size ||
        memcmp(identity.allocation.data, resource.descriptor.data, memory->allocation_size)) return -EBADMSG;
    slot->storage = resource.storage;
    slot->body = (KVLangSlice){(const uint8_t *)resource.descriptor.data, resource.descriptor.length};
    memory->cursor = &snapshot->next;
    return 0;
}

#ifdef KVLANG_CUDA
int rwkernel_cuda_transfer(const RWKernelCall *call, int source_storage);
#else
static inline int rwkernel_cuda_transfer(const RWKernelCall *call, int source_storage) {
    (void)call;
    (void)source_storage;
    return -ENOTSUP;
}
#endif

static inline bool slot_is(KVLangSlice slice, const char *type) {
    return slice.length == strlen(type) && !memcmp(slice.data, type, slice.length);
}

static inline int slot_list_members(void *space, const kvspace_anchor_t *anchor, kvspace_listing_t *listing) {
    int status = kvspaceListMembers(space, NULL, 0, anchor, KVSPACE_KEY_SEGMENTS, listing);
    if (status || !listing->count) return status;
    if (listing->count > (SIZE_MAX - listing->bytes) / sizeof *listing->members) return -EOVERFLOW;
    listing->member_capacity = listing->count;
    listing->data_capacity = listing->bytes;
    listing->members = malloc(listing->count * sizeof *listing->members + listing->bytes);
    if (!listing->members) return -ENOMEM;
    listing->data = (void *)(listing->members + listing->count);
    return kvspaceListMembers(space, NULL, 0, anchor, KVSPACE_KEY_SEGMENTS, listing);
}

static inline int slot_visit_leaves(void *space, const kvspace_anchor_t *directory, const void *context,
                                    int (*visit)(void *, const kvspace_anchor_t *, const kvspace_segment_t *, const void *)) {
    kvspace_listing_t listing = {0};
    int status = slot_list_members(space, directory, &listing);
    for (uint64_t index = 0; !status && index < listing.count; ++index) {
        const kvspace_segment_t *name = &listing.members[index];
        if (name->directory) {
            kvspace_anchor_t child;
            status = kvspaceAnchorOf(space, name, 1, directory, KVSPACE_KEY_SEGMENTS, &child);
            if (!status) status = slot_visit_leaves(space, &child, context, visit);
        } else {
            status = visit(space, directory, name, context);
        }
    }
    free(listing.members);
    return status;
}

static inline int slot_struct_prototype(void *space, const kvspace_anchor_t *library, const char *type) {
    size_t length = strlen(type);
    if (length < 7 || strncmp(type, "/lib/", 5) || type[length - 1] != '/') return -EINVAL;
    uint64_t offset;
    int status = kvspaceResolveOffset(space, type + 5, length - 5, library, KVSPACE_TEXT_STRICT, &offset);
    if (status) return status;
    KVLangSlice kind;
    kind.length = kvlangXvalueAttrLangtype(kvspaceXvalueInProcessAddress(space) + offset, &kind.data);
    return slot_is(kind, "def struct") ? 0 : -EINVAL;
}

static inline int match_implementation(const uint8_t *body, const char *expected) {
    const uint8_t *wire = body - KVSPACE_XVALUE_HEAD_LEN;
    uint64_t total = kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)wire);
    const uint8_t *digest;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_SOURCE_DIGEST, &digest, &length) ||
        length != RWKERNEL_DIGEST_LENGTH) return -EBADMSG;
    return memcmp(digest, expected, length) ? -ESTALE : 0;
}

static inline int check_implementation(void *space, const char *name, const char *digest, bool implicit) {
    kvspace_anchor_t library;
    int status = kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_STRICT, &library);
    if (status) return status;
    uint64_t offset;
    status = kvspaceResolveOffset(space, name, strlen(name), &library, KVSPACE_TEXT_STRICT, &offset);
    if (status) return implicit && status == -ENOENT ? 0 : status;
    char key[RWKERNEL_BINDING_CAPACITY];
    status = rwkernel_implementation(space, &library, name, "c", RWKERNEL_CPU_ARCHITECTURE, key, &offset);
    if (status) return status == -ENOENT ? -ENOEXEC : status;
    return match_implementation(kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN, digest);
}

static inline bool slot_type_matches(KVLangSlice declared, KVLangSlice actual) {
    return kvlangXvalueLangtypeMatches(kvlangXvalueStringViewMake((const char *)declared.data, declared.length),
                                      kvlangXvalueStringViewMake((const char *)actual.data, actual.length));
}

static inline int slot_destination(void *space, const void *key, uint64_t length, const kvspace_anchor_t *anchor,
                                   kvspace_key_format_t format, const char *type, uint32_t size, uint8_t **body) {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, key, length, anchor, format, &offset);
    if (status == KVSPACE_MANAGED) return -EXDEV;
    if (status && status != -ENOENT) return status;
    if (!status) {
        uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
        const kvspaceXvalueHead *header = (const kvspaceXvalueHead *)wire;
        if (kvspaceXvalueHeadStorage(header) != KVSPACE_STORAGE_INLINE) return -EXDEV;
        KVLangSlice current;
        current.length = kvlangXvalueAttrLangtype(wire, &current.data);
        if (header->bodylen == size && slot_is(current, type)) {
            *body = wire + KVSPACE_XVALUE_HEAD_LEN;
            return 0;
        }
    }
    uint8_t *wire = kvlangXvalueNewKey(space, key, length, anchor, format, NULL, size, type);
    if (!wire) return -ENOMEM;
    *body = wire + KVSPACE_XVALUE_HEAD_LEN;
    return 0;
}

static inline int slot_write(void *space, const void *key, uint64_t length, const kvspace_anchor_t *anchor,
                             kvspace_key_format_t format, const void *data, uint32_t size, const char *type) {
    uint8_t *body;
    int status = slot_destination(space, key, length, anchor, format, type, size, &body);
    if (!status && size) memmove(body, data, size);
    return status;
}

static inline int slot_put(const RWKernelCall *call, const char *type, const void *data, uint32_t length) {
    KVLangSlice declared = {(const uint8_t *)call->type, strlen(call->type)};
    if (*call->type && !slot_type_matches(declared, (KVLangSlice){(const uint8_t *)type, strlen(type)}))
        return -EINVAL;
    return slot_write(call->space, call->destination.data, call->destination.length, call->anchor,
                      KVSPACE_KEY_BINARY, data, length, type);
}

static inline bool slot_integer(KVLangSlot slot, int64_t *number) {
    if (!slot_is(slot.type, "int64") || slot.body.length != sizeof *number)
        return false;
    memcpy(number, slot.body.data, sizeof *number);
    return true;
}

static inline int slot_convert_number(const RWKernelCall *call, bool to_integer) {
    if (call->count != 1)
        return -EINVAL;
    KVLangSlot input = call->inputs[0];
    kvlangXvalueLangtype type;
    kvlangXvalueLangtypeParse(kvlangXvalueStringViewMake((const char *)input.type.data, input.type.length), &type);
    if (type.form != KVLANG_XVALUE_FORM_SCALAR || type.scalar_width != input.body.length)
        return -EINVAL;
    int64_t integer;
    double number;
    switch (type.scalar) {
    case KVLANG_XVALUE_SCALAR_SIGNED_INTEGER:
    case KVLANG_XVALUE_SCALAR_UNSIGNED_INTEGER: {
        uint64_t bits = 0;
        memcpy(&bits, input.body.data, type.scalar_width);
        if (type.scalar == KVLANG_XVALUE_SCALAR_SIGNED_INTEGER) {
            unsigned shift = 64 - 8 * type.scalar_width;
            integer = (int64_t)(bits << shift) >> shift;
            number = (double)integer;
        } else {
            if (to_integer && bits > INT64_MAX)
                return -ERANGE;
            integer = (int64_t)bits;
            number = (double)bits;
        }
        break;
    }
    case KVLANG_XVALUE_SCALAR_FLOAT:
        if (type.scalar_width == sizeof(float)) {
            float single;
            memcpy(&single, input.body.data, sizeof single);
            number = single;
        } else {
            memcpy(&number, input.body.data, sizeof number);
        }
        if (to_integer) {
            if (!(number >= -0x1p63 && number < 0x1p63))
                return -ERANGE;
            integer = (int64_t)number;
        }
        break;
    default:
        return -EINVAL;
    }
    return to_integer ? slot_put(call, "int64", &integer, sizeof integer)
                      : slot_put(call, "float64", &number, sizeof number);
}

static inline uint8_t slot_string_encoding(KVLangSlot slot) {
    KVLangSlice type = slot.type;
    if (type.length < 2 || type.data[0] != '[')
        return 0;
    size_t index = 1;
    while (index < type.length && type.data[index] >= '0' && type.data[index] <= '9')
        ++index;
    if (index == type.length || type.data[index] != ']')
        return 0;
    KVLangSlice element = {type.data + index + 1, type.length - index - 1};
    if (slot_is(element, "char/utf8"))
        return RWKERNEL_UTF8;
    if (slot_is(element, "char/ascii"))
        return RWKERNEL_ASCII;
    return slot_is(element, "char/utf32") && !(slot.body.length % 4) ? RWKERNEL_UTF32 : 0;
}

static inline const char *string_langtype(uint8_t encoding) {
    switch (encoding) {
    case RWKERNEL_UTF8: return "[]char/utf8";
    case RWKERNEL_UTF32: return "[]char/utf32";
    case RWKERNEL_ASCII: return "[]char/ascii";
    default: return NULL;
    }
}

static inline bool slot_string(KVLangSlot slot) {
    return slot_string_encoding(slot) == RWKERNEL_UTF32;
}

typedef struct {
    const char *name, *key, *pointer;
    kvspace_key_type_t element;
    unsigned count;
} IndexedMap;

static inline kvspace_key_type_t indexed_segment(const IndexedMap *map) {
    return map->count ? kvspaceArrayType(map->element, map->count) : map->element;
}

static inline const IndexedMap *indexed_map(KVLangSlice type) {
    static const IndexedMap maps[] = {
        {"'[int64]'int64", "int64", "*int64", KVSPACE_INT64, 0},
        {"'int64'int64", "int64", "*int64", KVSPACE_INT64, 0},
        {"'[int64]'[]char/utf32", "int64", "*[]char/utf32", KVSPACE_INT64, 0},
        {"'bool'int64", "bool", "*int64", KVSPACE_BOOL, 0},
        {"'float64'int64", "float64", "*int64", KVSPACE_FLOAT64_E11M52, 0},
        {"'[]char/utf8'int64", "[]char/utf8", "*int64", KVSPACE_STRING, 0},
        {"'[]char/utf32'int64", "[]char/utf32", "*int64", KVSPACE_STRING, 0},
        {"'[]char/ascii'int64", "[]char/ascii", "*int64", KVSPACE_STRING, 0},
        {"'[]char/utf8'[]char/utf32", "[]char/utf8", "*[]char/utf32", KVSPACE_STRING, 0},
        {"'[2]int32'int64", "[2]int32", "*int64", KVSPACE_INT32, 2},
        {"'[2]int64'int64", "[2]int64", "*int64", KVSPACE_INT64, 2},
        {"'[2]int64'[]char/utf32", "[2]int64", "*[]char/utf32", KVSPACE_INT64, 2},
        {"'[2]float32'int64", "[2]float32", "*int64", KVSPACE_FLOAT32_E8M23, 2},
        {"'[2]float64'int64", "[2]float64", "*int64", KVSPACE_FLOAT64_E11M52, 2},
        {"'[2]float64'[]char/utf32", "[2]float64", "*[]char/utf32", KVSPACE_FLOAT64_E11M52, 2},
    };
    for (size_t i = 0; i < sizeof maps / sizeof maps[0]; ++i)
        if (slot_is(type, maps[i].name))
            return &maps[i];
    return NULL;
}

static inline int append_member(KVLangSlice parent, const void *member, uint64_t count, kvspace_key_format_t format,
                                uint8_t *path, uint64_t capacity, uint64_t *length) {
    if (parent.length > capacity) return -ENAMETOOLONG;
    memcpy(path, parent.data, parent.length);
    int status = kvspaceKeyEncode(member, count, NULL, format, path + parent.length, capacity - parent.length, length);
    if (!status) *length += parent.length;
    return status;
}

static inline int ndarray_destination(const RWKernelCall *call, uint8_t **wire, KVLangSlice *type) {
    uint64_t offset;
    int status = kvspaceResolveOffset(call->space, call->destination.data, call->destination.length,
                                      call->anchor, KVSPACE_KEY_BINARY, &offset);
    if (status) return status;
    *wire = kvspaceXvalueInProcessAddress(call->space) + offset;
    type->length = kvlangXvalueAttrLangtype(*wire, &type->data);
    KVLangSlice declared = {(const uint8_t *)call->type, strlen(call->type)};
    return slot_type_matches(declared, *type) ? 0 : -EINVAL;
}

typedef struct {
    size_t elements, bytes, offset;
    unsigned rank, width;
    char element[sizeof "bfloat16"];
} NdarrayShape;

static inline int ndarray_element(KVLangSlice base, NdarrayShape *shape) {
    if (!base.length || base.length >= sizeof shape->element) return -ENOTSUP;
    memcpy(shape->element, base.data, base.length);
    shape->element[base.length] = 0;
    if (slot_is(base, "float16") || slot_is(base, "bfloat16")) {
        shape->width = sizeof(uint16_t);
        return 0;
    }
    if (strspn(shape->element, "abcdefghijklmnopqrstuvwxyz0123456789") != base.length) return -EINVAL;
    kvlangXvalueLangtype element;
    kvlangXvalueLangtypeParse(kvlangXvalueStringViewMake(shape->element, base.length), &element);
    if (element.form != KVLANG_XVALUE_FORM_SCALAR) return -ENOTSUP;
    shape->width = element.scalar_width;
    return 0;
}

static inline int ndarray_shape(KVLangSlice type, const KVLangSlot *indices, unsigned count,
                                int64_t *dimensions, NdarrayShape *shape) {
    const uint8_t *cursor = type.data, *end = cursor + type.length;
    if (cursor == end || *cursor++ != '[')
        return -EINVAL;
    *shape = (NdarrayShape){.elements = 1};
    for (;;) {
        if (cursor == end || *cursor < '0' || *cursor > '9')
            return -EINVAL;
        uint64_t width = 0;
        while (cursor < end && *cursor >= '0' && *cursor <= '9') {
            width = width * 10 + (*cursor++ - '0');
            if (width > UINT32_MAX)
                return -EOVERFLOW;
        }
        if (cursor == end || shape->rank == KVLANG_XVALUE_COMPACT_MAX_AXES)
            return -EINVAL;
        shape->elements *= width;
        if (shape->elements > UINT32_MAX) return -EOVERFLOW;
        if (dimensions) dimensions[shape->rank] = width;
        if (indices) {
            int64_t index;
            if (shape->rank >= count || !slot_integer(indices[shape->rank], &index))
                return -EINVAL;
            if (index < 0 || (uint64_t)index >= width)
                return -ERANGE;
            shape->offset = shape->offset * width + index;
        }
        ++shape->rank;
        if (*cursor == ']')
            break;
        if (*cursor++ != ',')
            return -EINVAL;
    }
    if (indices && shape->rank != count)
        return -EINVAL;
    ++cursor;
    int status = ndarray_element((KVLangSlice){cursor, end - cursor}, shape);
    if (status) return status;
    shape->bytes = shape->elements * shape->width;
    return shape->bytes > UINT32_MAX ? -EOVERFLOW : 0;
}

static inline int ndarray_inspect(KVLangSlot array, int64_t *dimensions, NdarrayShape *shape) {
    int status = ndarray_shape(array.type, NULL, 0, dimensions, shape);
    if (status) return status;
    return shape->bytes == array.body.length ? 0 : -EBADMSG;
}

static inline int ndarray_vector(const RWKernelCall *call, const uint8_t *data, uint32_t count,
                                 const char *element, uint32_t width) {
    char type[sizeof "[4294967295]char/utf32"];
    snprintf(type, sizeof type, "[%u]%s", count, element);
    return slot_put(call, type, data, count * width);
}

static inline int ndarray_initialize(void *space, const void *key, uint64_t length, const kvspace_anchor_t *anchor,
                                     kvspace_key_format_t format, const char *type, const KVLangSlot *values, unsigned count) {
    NdarrayShape shape;
    int status = ndarray_shape((KVLangSlice){(const uint8_t *)type, strlen(type)}, NULL, 0, NULL, &shape);
    if (status) return status;
    size_t size = shape.bytes;
    if (count > 1 && count != shape.elements) return -EINVAL;
    for (unsigned index = 0; index < count; ++index)
        if (values[index].body.length != shape.width || !slot_is(values[index].type, shape.element)) return -EINVAL;
    uint8_t *body;
    status = slot_destination(space, key, length, anchor, format, type, size, &body);
    if (status) return status;
    if (!count) {
        memset(body, 0, size);
    } else {
        for (size_t index = 0; index < shape.elements; ++index)
            memcpy(body + index * shape.width, values[count == 1 ? 0 : index].body.data, shape.width);
    }
    return 0;
}

static inline int ndarray_create(void *space, KVLangSlice destination, const kvspace_anchor_t *anchor,
                                 const char *type, const KVLangSlot *values, unsigned count) {
    return ndarray_initialize(space, destination.data, destination.length, anchor, KVSPACE_KEY_BINARY, type, values, count);
}
