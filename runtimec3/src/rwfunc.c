#include "kvlang_runtime.h"
#include "launch.h"
#include "rwkernel_slot.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvspace/kvspace.h>
#include <kvlang/layout.h>
#include <kvlang/v9.h>
#include <kvlangxvalue/key.h>
#include <kvlangxvalue/kvlangxvalue.h>

#define REQUIRE_SUCCESS(expression) do { int error = (expression); if (error) return error; } while (0)

enum { KEY_CAPACITY = KVLANG_PATH_CAPACITY, FRAME_STATE = 3, ERROR_LOCATION = 3, LOCAL_TYPE_PLAN = 3,
       VARIADIC = 1, INDIRECT_BINDINGS = 2, INITIALIZER = 4, FORWARD_READS = 16 };

typedef KVLangSlice Slice;
typedef KVLangSlot Slot;
typedef KVLangBinding Binding;

typedef struct {
    const char *name;
    int (*execute)(const RWKernelCall *);
    const char *digest;
    unsigned writes;
} SlotKernel;

#define KVLANG_SLOT_KERNELS
#include "rwkernel_entries.h"

typedef union {
    struct { uint32_t stack, row; };
    uint64_t word;
} Position;

static const char position_type[] = "[2]uint32";

typedef struct {
    uint8_t scope[2];
    uint8_t variadic_reads[2];
    uint8_t pending[];
} FrameState;

typedef struct {
    int32_t column;
    Slice path, declared;
} BoundParameter;

enum { PARAMETER_CACHE_SIZE = 16 };

typedef struct {
    void *space;
    KVLangDeviceMemory *memory;
    uint64_t identifier;
    uint64_t *program_counter;
    Position position;
    uint32_t rejected_entry;
    bool suspend, interpret_remaining, requires_artifact;
    kvspace_anchor_t thread, stack, text, parameters, definition, library;
    BoundParameter bound_parameters[PARAMETER_CACHE_SIZE];
    FrameState *state;
    KVLangFailure failure;
    uint16_t pending_bytes;
    int forward_column, forward_offset;
    size_t directory_length;
    char directory[96];
    char function[KEY_CAPACITY];
} Frame;

static int lookup_key(void *space, const kvspace_anchor_t *anchor, const void *key, size_t length, kvspace_key_format_t format, Slot *out) {
    uint64_t offset;
    REQUIRE_SUCCESS(kvspaceResolveOffset(space, key, length, anchor, format, &offset));
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    out->type.length = kvlangXvalueAttrLangtype(wire, &out->type.data);
    out->body = (Slice){wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen};
    out->storage = kvspaceXvalueHeadStorage(head);
    return out->type.length && out->storage != KVSPACE_STORAGE_DEVICE_MEMORY ? 0 : -EBADMSG;
}

static int lookup_at(void *space, const kvspace_anchor_t *anchor, const char *key, Slot *out) {
    return lookup_key(space, anchor, key, strlen(key), KVSPACE_TEXT_STRICT, out);
}

static int pointer_path(Slice body, char *key) {
    uint64_t length;
    if (!body.length)
        return -ENOENT;
    return kvspaceKeyToText(body.data, body.length, NULL, KVSPACE_KEY_BINARY, KVSPACE_TEXT_STRICT,
                            key, KEY_CAPACITY, &length);
}

static int lookup(void *space, const char *key, Slot *out) {
    return lookup_at(space, NULL, key, out);
}

static bool same_bytes(Slice left, Slice right) {
    return left.length == right.length && !memcmp(left.data, right.data, left.length);
}

static int type_text(Slice type, char *text) {
    if (type.length >= KEY_CAPACITY || (type.length && memchr(type.data, 0, type.length)))
        return -EBADMSG;
    if (type.length)
        memcpy(text, type.data, type.length);
    text[type.length] = 0;
    return 0;
}

static int store(void *space, const char *key, const char *type, const void *data, uint32_t length) {
    return kvlangXvalueNewT(space, key, data, length, type) ? 0 : -ENOMEM;
}

int vthreadanchor(void *space, uint64_t identifier, kvspace_anchor_t *thread) {
    kvspace_segment_t path[] = {{"vthread", 7, KVSPACE_STRING, 1}, {&identifier, sizeof identifier, KVSPACE_UINT64, 1}};
    return kvspaceAnchorOf(space, path, 2, NULL, KVSPACE_KEY_SEGMENTS, thread);
}

static const char ready_key[] = "‥ready";

int yieldvthread(KVLangRuntime *runtime, uint64_t identifier) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    uint64_t offset;
    return kvspaceRealloc(runtime->kvspace, ready_key, sizeof ready_key - 1, &thread, KVSPACE_TEXT_LITERAL, 0, 0, &offset);
}

int claimvthread(KVLangRuntime *runtime, uint64_t identifier) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    int status = kvspaceFree(runtime->kvspace, ready_key, sizeof ready_key - 1, &thread, KVSPACE_TEXT_LITERAL);
    return status == KVSPACE_MISSING ? -EBUSY : status;
}

static int thread_status(void *space, uint64_t identifier, const char *value) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(space, identifier, &thread));
    return kvlangXvalueNewAt(space, "‥status", &thread, (const uint8_t *)value, strlen(value), "[]char/utf8") ? 0 : -ENOMEM;
}

static int bind_position(void *space, const kvspace_anchor_t *anchor, const char *key, uint64_t **address) {
    Slot slot;
    REQUIRE_SUCCESS(lookup_at(space, anchor, key, &slot));
    if (!slot_is(slot.type, position_type) || slot.body.length != sizeof(Position))
        return -EBADMSG;
    *address = (uint64_t *)slot.body.data;
    return 0;
}

static Position read_position(const uint64_t *address) {
    return (Position){.word = __atomic_load_n(address, __ATOMIC_ACQUIRE)};
}

static void locate(Frame *frame, void *space, uint64_t identifier, Position position) {
    memset(frame->bound_parameters, 0, sizeof frame->bound_parameters);
    frame->space = space;
    frame->identifier = identifier;
    frame->position = position;
    frame->rejected_entry = 0;
    frame->forward_column = 0;
    frame->failure = (KVLangFailure){0};
    frame->suspend = false;
    frame->directory_length = snprintf(frame->directory, sizeof frame->directory, "/vthread/@uint64:%llu/@uint32:%u/",
             (unsigned long long)identifier, position.stack);
}

static int bind_function(Frame *frame) {
    char path[KEY_CAPACITY + 1];
    size_t length = snprintf(path, sizeof path, "%s/", frame->function);
    REQUIRE_SUCCESS(kvspaceAnchorOf(frame->space, path, length, &frame->library, KVSPACE_TEXT_STRICT, &frame->definition));
    Slot target;
    int status = lookup_at(frame->space, &frame->definition, ".target", &target);
    if (status && status != -ENOENT) return status;
    frame->requires_artifact = !status;
    REQUIRE_SUCCESS(kvspaceAnchorOf(frame->space, ".param/", 7, &frame->definition, KVSPACE_TEXT_LITERAL, &frame->parameters));
    return kvspaceAnchorOf(frame->space, ".text/", 6, &frame->definition, KVSPACE_TEXT_LITERAL, &frame->text);
}

static int bind_stack(Frame *frame, bool create) {
    kvspace_segment_t number = {&frame->position.stack, sizeof frame->position.stack, KVSPACE_UINT32, 1};
    if (create)
        REQUIRE_SUCCESS(kvspaceMakeIndex(frame->space, &number, 1, &frame->thread, KVSPACE_KEY_SEGMENTS));
    return kvspaceAnchorOf(frame->space, &number, 1, &frame->thread, KVSPACE_KEY_SEGMENTS, &frame->stack);
}

static int open_stack(Frame *frame, Slot *link) {
    REQUIRE_SUCCESS(bind_stack(frame, false));
    REQUIRE_SUCCESS(lookup_at(frame->space, &frame->stack, "‥lib", link));
    const uint8_t *wire = link->body.data - KVSPACE_XVALUE_HEAD_LEN;
    uint64_t size = kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)wire);
    const uint8_t *state;
    uint16_t bytes;
    if (kvspaceXvalueGetAttr(wire, size, FRAME_STATE, &state, &bytes) || bytes < sizeof(FrameState))
        return -EBADMSG;
    frame->state = (FrameState *)state;
    frame->pending_bytes = bytes - sizeof(FrameState);
    return 0;
}

static int open_frame(Frame *frame, void *space, uint64_t identifier, Position position) {
    locate(frame, space, identifier, position);
    Slot link;
    REQUIRE_SUCCESS(open_stack(frame, &link));
    char path[KEY_CAPACITY];
    REQUIRE_SUCCESS(pointer_path(link.body, path));
    if (!slot_is(link.type, "*rwfunc") || strncmp(path, "/lib/", 5) || !path[5])
        return -EBADMSG;
    strcpy(frame->function, path + 5);
    return bind_function(frame);
}

static int publish(const Frame *frame, Position position) {
    __atomic_store_n(frame->program_counter, position.word, __ATOMIC_RELEASE);
    return 0;
}

static int read_coordinate(const Frame *frame, const kvspace_anchor_t *anchor, int32_t row, int32_t column, Slot *out) {
    kvspace_segment_t key = kvlangCoordinate((int32_t[]){row, column});
    return lookup_key(frame->space, anchor, &key, 1, KVSPACE_KEY_SEGMENTS, out);
}

static bool forwarded(const Frame *frame, int column) {
    return frame->forward_column && column <= frame->forward_column;
}

static int instruction_slot(const Frame *frame, unsigned row, int column, Slot *out) {
    if (row > INT32_MAX) return -EBADMSG;
    if (frame->requires_artifact && column)
        return read_coordinate(frame, &frame->stack, 0, column, out);
    if (row == frame->position.row && forwarded(frame, column))
        return read_coordinate(frame, &frame->stack, 0, column + frame->forward_offset, out);
    return read_coordinate(frame, &frame->text, row, column, out);
}

static int store_argument(const Frame *frame, const kvspace_anchor_t *anchor, int32_t column,
                          const char *type, const void *data, uint32_t length) {
    kvspace_segment_t key = kvlangCoordinate((int32_t[]){0, column});
    return kvlangXvalueNewKey(frame->space, &key, 1, anchor, KVSPACE_KEY_SEGMENTS, data, length, type) ? 0 : -ENOMEM;
}

static uint16_t count(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | (bytes[1] << 8));
}

static const char *const scalar_names[] = {
    [RWKERNEL_INT64] = "int64", [RWKERNEL_BOOL] = "bool", [RWKERNEL_FLOAT64] = "float64", [RWKERNEL_FLOAT32] = "float32"
};

static uint8_t scalar_type(Slice type) {
    for (unsigned kind = 1; kind < sizeof scalar_names / sizeof *scalar_names; kind <<= 1)
        if (slot_is(type, scalar_names[kind]))
            return kind;
    return 0;
}

static const kvspace_anchor_t *frame_anchor(const Frame *frame, const char **key) {
    if (strncmp(frame->directory, *key, frame->directory_length))
        return NULL;
    *key += frame->directory_length;
    return &frame->stack;
}

static int operand_slot(const Frame *frame, const kvspace_anchor_t *anchor, const void *key, size_t length,
                        kvspace_key_format_t format, Slot *value) {
    int status = lookup_key(frame->space, anchor, key, length, format, value);
    if (status != KVSPACE_MANAGED) return status;
    return device_snapshot(frame->memory, frame->space, anchor, key, length, format, value);
}

static int frame_lookup(const Frame *frame, const char *key, Slot *value) {
    const kvspace_anchor_t *anchor = frame_anchor(frame, &key);
    if (!anchor && !strncmp(key, "/lib/", 5)) {
        anchor = &frame->library;
        key += 5;
    }
    return operand_slot(frame, anchor, key, strlen(key), KVSPACE_TEXT_STRICT, value);
}

static int scalar(Slot slot, uint8_t *type, uint64_t *value) {
    *type = scalar_type(slot.type);
    if (!*type)
        return -ENOTSUP;
    if (slot.body.length != rwkernel_scalar_bytes(*type))
        return -EBADMSG;
    *value = 0;
    memcpy(value, slot.body.data, slot.body.length);
    return *type == RWKERNEL_BOOL && *value > 1 ? -EINVAL : 0;
}

static int parameter_declaration(Slot declaration, Slice *type, uint8_t *flags, Slice *fixed) {
    if (!slot_is(declaration.type, "def langtype") || !declaration.body.length)
        return -EBADMSG;
    const uint8_t *start = declaration.body.data + 1;
    const uint8_t *end = memchr(start, 0, declaration.body.length - 1);
    if (!end || end == start)
        return -EBADMSG;
    if (flags) *flags = declaration.body.data[0];
    if (fixed) {
        size_t length = declaration.body.data + declaration.body.length - end - 1;
        *fixed = length && end[1] == '/' ? (Slice){end + 1, length} : (Slice){0};
    }
    *type = (Slice){start, (size_t)(end - start)};
    return 0;
}

int rwkernel_parameters(void *space, const RWKernel *kernel, RWKernelParameter *layout) {
    int slots = kernel->read_count + kernel->write_count;
    kvspace_listing_t listing = {0};
    REQUIRE_SUCCESS(kvspaceListMembers(space, "", 0, &kernel->parameters, KVSPACE_TEXT_LITERAL, &listing));
    if (listing.count != (uint64_t)slots) return -ENOEXEC;
    for (int index = 0; index < slots; ++index) {
        int column = index < kernel->read_count ? -index - 1 : index - kernel->read_count + 1;
        kvspace_segment_t key = kvlangCoordinate((int32_t[]){0, column});
        Slot declaration;
        REQUIRE_SUCCESS(lookup_key(space, &kernel->parameters, &key, 1, KVSPACE_KEY_SEGMENTS, &declaration));
        Slice type;
        uint8_t flags;
        REQUIRE_SUCCESS(parameter_declaration(declaration, &type, &flags, NULL));
        if (!!(flags & KVLANG_PARAMETER_POINTER) != kernel->pointer_parameters) return -ENOEXEC;
        flags &= ~(KVLANG_PARAMETER_REQUIRED_READ | KVLANG_PARAMETER_CONDITIONAL_WRITE | KVLANG_PARAMETER_POINTER);
        uint8_t scalar = scalar_type(type);
        if (scalar) {
            if (flags) return -ENOEXEC;
            layout[index] = (RWKernelParameter){scalar, sizeof(uint64_t), false};
            continue;
        }
        if (flags && (column < 0 || flags != KVLANG_PARAMETER_READ_WRITE)) return -ENOEXEC;
        uint8_t binding = column < 0 ? RWKERNEL_READ_ARRAY :
                          flags ? RWKERNEL_INPLACE_ARRAY : RWKERNEL_WRITE_ARRAY;
        size_t prefix = type.length >= 3 && !memcmp(type.data, "[+]", 3) ? 3 :
                        type.length >= 2 && !memcmp(type.data, "[]", 2) ? 2 : 0;
        NdarrayShape shape;
        int status = prefix ? ndarray_element((Slice){type.data + prefix, type.length - prefix}, &shape)
                            : ndarray_shape(type, NULL, 0, NULL, &shape);
        if (status) return -ENOEXEC;
        layout[index] = (RWKernelParameter){binding, shape.width, prefix != 0};
    }
    return 0;
}

static int parameter_at(const Frame *frame, const kvspace_anchor_t *parameters, int column, Slice *type, uint8_t *flags) {
    Slot declaration;
    REQUIRE_SUCCESS(read_coordinate(frame, parameters, 0, column, &declaration));
    return parameter_declaration(declaration, type, flags, NULL);
}

typedef struct {
    uint16_t reads, writes;
    bool initializer, variadic;
} FunctionSignature;

static int signature(const Frame *frame, FunctionSignature *result) {
    Slot anchor;
    REQUIRE_SUCCESS(instruction_slot(frame, 0, 0, &anchor));
    if (!slot_is(anchor.type, "rwfunc") || anchor.body.length != 5)
        return -EBADMSG;
    const uint8_t *data = anchor.body.data;
    *result = (FunctionSignature){count(data), count(data + 2), data[4] == INITIALIZER, data[4] == VARIADIC};
    if (result->initializer)
        return frame->position.stack == 1 && !result->reads && !result->writes ? 0 : -EACCES;
    return data[4] && !(result->variadic && result->reads) ? -ENOTSUP : 0;
}

static int current_operation(Frame *frame, Slot *operation, uint16_t *reads) {
    frame->forward_column = 0;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, 0, operation));
    const uint8_t *header = operation->body.data;
    if (operation->body.length <= 5 || memchr(header + 5, 0, operation->body.length - 5)) return -EBADMSG;
    if (header[4] & ~(FORWARD_READS | INDIRECT_BINDINGS)) return -ENOTSUP;
    *reads = count(header);
    if (header[4] & FORWARD_READS) {
        FunctionSignature declaration;
        REQUIRE_SUCCESS(signature(frame, &declaration));
        if (!declaration.variadic || !*reads) return -EBADMSG;
        unsigned expanded = *reads - 1 + count(frame->state->variadic_reads);
        if (expanded > UINT16_MAX) return -EOVERFLOW;
        frame->forward_column = -(int)*reads;
        frame->forward_offset = (int)*reads - declaration.reads;
        *reads = expanded;
    }
    return 0;
}

static int pointer_target(Slot pointer, Slice *declared, Slice *path) {
    if (*pointer.type.data != '*')
        return -EINVAL;
    Slice target = {pointer.type.data + 1, pointer.type.length - 1};
    if (declared) {
        if (!slot_type_matches(*declared, target)) return -EINVAL;
        *declared = target;
    }
    *path = pointer.body;
    return 0;
}

static int satisfy_write(const Frame *frame, int column) {
    if (column < 1 || (column - 1) / 8 >= frame->pending_bytes) return -EBADMSG;
    frame->state->pending[(column - 1) / 8] &= ~(1u << ((column - 1) % 8));
    return 0;
}

static bool group_contains(Slice group, Slice path) {
    return group.length && path.length > group.length && !memcmp(group.data, path.data, group.length);
}

static int satisfy_member(const Frame *frame, Slice path) {
    for (int index = 0; index < frame->pending_bytes; ++index) {
        for (unsigned pending = frame->state->pending[index]; pending; pending &= pending - 1) {
            int column = index * 8 + 1 + __builtin_ctz(pending);
            Slot parameter;
            REQUIRE_SUCCESS(read_coordinate(frame, &frame->stack, 0, column, &parameter));
            if (same_bytes(path, parameter.body) || group_contains(parameter.body, path))
                return satisfy_write(frame, column);
        }
    }
    return 0;
}

static int encode_path(Binding *binding, const void *key, size_t size, const kvspace_anchor_t *anchor) {
    uint64_t length;
    REQUIRE_SUCCESS(kvspaceKeyEncode(key, size, anchor, KVSPACE_TEXT_STRICT,
                                     binding->encoded, sizeof binding->encoded, &length));
    binding->path = (Slice){binding->encoded, length};
    return 0;
}

static int encode_key(Binding *binding, const char *key, const kvspace_anchor_t *anchor) {
    return binding->path.data ? 0 : encode_path(binding, key, strlen(key), anchor);
}

static int match_fixed_path(Slice fixed, Slice path) {
    Binding required;
    REQUIRE_SUCCESS(encode_path(&required, fixed.data, fixed.length, NULL));
    return same_bytes(path, required.path) ? 0 : -EACCES;
}

static size_t type_parent(const void *context, const uint8_t *name, size_t length, const uint8_t **parent) {
    const Frame *frame = context;
    Slot definition;
    Slice type;
    if (lookup_key(frame->space, &frame->library, name, length, KVSPACE_TEXT_STRICT, &definition) ||
        parameter_declaration(definition, &type, NULL, NULL)) return 0;
    *parent = type.data;
    return type.length;
}

static int local_type_plan(Slot operand, Slice *plan) {
    const uint8_t *wire = operand.body.data - KVSPACE_XVALUE_HEAD_LEN;
    const kvspaceXvalueHead *header = (const kvspaceXvalueHead *)wire;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, kvspaceXvalueHeadTotalLen(header), LOCAL_TYPE_PLAN, &plan->data, &length) ||
        length < 2 || !count(plan->data) || count(plan->data) >= KEY_CAPACITY) return -EBADMSG;
    plan->length = length;
    return 0;
}

enum { SHAPE_CAPACITY = 2 * KVLANG_XVALUE_COMPACT_MAX_AXES + sizeof "4294967295" - 1 };
static const uint8_t unused_type_bytes[KEY_CAPACITY + SHAPE_CAPACITY] = {0};

static int reserve_local(Frame *frame, const char *name, Slice type, Slot operand) {
    Slice plan;
    REQUIRE_SUCCESS(local_type_plan(operand, &plan));
    if (!type.length || type.length > count(plan.data)) return -EBADMSG;
    uint64_t offset;
    size_t length = strlen(name);
    int status = kvspaceResolveOffset(frame->space, name, length, &frame->stack, KVSPACE_TEXT_STRICT, &offset);
    if (status != -ENOENT) return status == KVSPACE_MANAGED ? -EXDEV : status;
    uint32_t bytes;
    uint64_t bits;
    if (!kvlangLayoutValueSize(frame, type_parent, type.data, type.length, &bits, &bytes)) return -EBADMSG;
    unsigned capacity = count(plan.data) + 6;
    if (type.data[0] == '[') capacity += SHAPE_CAPACITY;
    REQUIRE_SUCCESS(kvspaceRealloc(frame->space, name, length, &frame->stack, KVSPACE_TEXT_STRICT, bytes, capacity, &offset));
    uint8_t *wire = kvspaceXvalueInProcessAddress(frame->space) + offset;
    kvspaceXvalueHeadSetAttrsLen((kvspaceXvalueHead *)wire, 0);
    uint64_t total = KVSPACE_XVALUE_HEAD_LEN + bytes + capacity;
    uint64_t used;
    REQUIRE_SUCCESS(kvspaceXvalueSetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_LANGTYPE, type.data, type.length, &used));
    return kvspaceXvalueSetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_SHAPE_RESERVE, unused_type_bytes, total - used - 3, &used);
}

enum OperandAccess { READ_OPERAND, BIND_OUTPUT, WRITE_OPERAND };

static int operand_key(Frame *frame, enum OperandAccess access, Slot operand, char *key, Slice *type, Binding *binding) {
    binding->path = (Slice){0};
    int32_t parameter;
    if (!slot_is(operand.type, "rwkernel") || operand.body.length <= 5 ||
        !kvlangSlotColumn(operand.body.data, operand.body.length, &parameter))
        return -EBADMSG;
    const uint8_t *start = operand.body.data + 5;
    const uint8_t *end = operand.body.data + operand.body.length;
    const uint8_t *separator = memchr(start, 0, end - start);
    Slice name = {start, (separator ? separator : end) - start};
    *type = separator ? (Slice){separator + 1, end - separator - 1} : (Slice){0};
    if (parameter && *start != '*') return -EBADMSG;
    if (slot_is(name, "_"))
        return -EINVAL;
    if (*start == '/') {
        FunctionSignature declaration;
        REQUIRE_SUCCESS(signature(frame, &declaration));
        if (!declaration.initializer) return -EACCES;
        if (name.length >= KEY_CAPACITY) return -ENAMETOOLONG;
        memcpy(key, name.data, name.length);
        key[name.length] = 0;
        return 0;
    }
    bool indirect = *start == '*';
    const uint8_t *member = indirect ? memchr(name.data, '/', name.length) : NULL;
    Slice path = {0};
    if (parameter) {
        BoundParameter *bound = &frame->bound_parameters[(uint32_t)parameter % PARAMETER_CACHE_SIZE];
        if (bound->column != parameter) {
            Slot pointer;
            REQUIRE_SUCCESS(read_coordinate(frame, &frame->stack, 0, parameter, &pointer));
            REQUIRE_SUCCESS(parameter_at(frame, &frame->parameters, parameter, &bound->declared, NULL));
            REQUIRE_SUCCESS(pointer_target(pointer, &bound->declared, &bound->path));
            bound->column = parameter;
        }
        if (access == WRITE_OPERAND) REQUIRE_SUCCESS(satisfy_write(frame, parameter));
        path = bound->path;
        if (!member) {
            if (!type->length || slot_type_matches(*type, bound->declared))
                *type = bound->declared;
            else if (!slot_type_matches(bound->declared, *type))
                return -EINVAL;
        }
    } else {
        if (indirect) {
            ++name.data;
            --name.length;
            if (member) name.length = member - name.data;
            if (type->length && *type->data == '*') {
                ++type->data;
                --type->length;
            }
        }
        if (!name.length || name.data[0] == '/' || *name.data == '[' ||
            memchr(name.data, '*', name.length) || (name.length >= 3 && !memcmp(name.data, "‥", 3)))
            return -ENOTSUP;
        size_t length = frame->directory_length + name.length;
        if (length >= KEY_CAPACITY)
            return -ENAMETOOLONG;
        memcpy(key, frame->directory, frame->directory_length);
        memcpy(key + frame->directory_length, name.data, name.length);
        key[length] = 0;
        uint16_t scope = count(frame->state->scope);
        if (scope) {
            char suffix[10];
            size_t bytes = snprintf(suffix, sizeof suffix, "‥%u", scope);
            if (length + bytes >= KEY_CAPACITY) return -ENAMETOOLONG;
            char *boundary = key + frame->directory_length + strcspn(key + frame->directory_length, "/");
            memmove(boundary + bytes, boundary, key + length + 1 - boundary);
            memcpy(boundary, suffix, bytes);
        }
        const kvspaceXvalueHead *header = (const kvspaceXvalueHead *)(operand.body.data - KVSPACE_XVALUE_HEAD_LEN);
        if (access != READ_OPERAND && !indirect && kvspaceXvalueHeadAttrsLen(header) > 3 + operand.type.length)
            REQUIRE_SUCCESS(reserve_local(frame, key + frame->directory_length, *type, operand));
        if (indirect) {
            Slot pointer;
            REQUIRE_SUCCESS(lookup_at(frame->space, &frame->stack, key + frame->directory_length, &pointer));
            REQUIRE_SUCCESS(pointer_target(pointer, NULL, &path));
        }
    }
    if (indirect) {
        if (!path.length)
            return parameter ? -ENOLINK : -ENOENT;
        if (!parameter && access == WRITE_OPERAND) REQUIRE_SUCCESS(satisfy_member(frame, path));
        if (member && member + 1 < (separator ? separator : end)) {
            uint64_t length;
            REQUIRE_SUCCESS(append_member(path, member, (separator ? separator : end) - member, KVSPACE_TEXT_STRICT,
                                          binding->encoded, sizeof binding->encoded, &length));
            path = (Slice){binding->encoded, length};
        }
        binding->path = path;
    }
    return 0;
}

static int argument_key(Frame *frame, int column, enum OperandAccess access, char *key, Slice *type, Binding *binding) {
    Slot operand;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &operand));
    if (!frame->requires_artifact) return operand_key(frame, access, operand, key, type, binding);
    REQUIRE_SUCCESS(pointer_target(operand, NULL, &binding->path));
    *type = (Slice){operand.type.data + 1, operand.type.length - 1};
    return access == WRITE_OPERAND ? satisfy_write(frame, column) : 0;
}

static int instruction_key(Frame *frame, int column, char *key, Slice *type, Binding *binding) {
    return argument_key(frame, column, column > 0 ? WRITE_OPERAND : READ_OPERAND, key, type, binding);
}

static int set_local_langtype(Frame *frame) {
    Slot operand, value;
    Slice plan, target;
    char key[KEY_CAPACITY];
    Binding binding;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, 1, &operand));
    REQUIRE_SUCCESS(local_type_plan(operand, &plan));
    int32_t column;
    if (plan.length <= 2 || operand.body.length <= 5 ||
        !kvlangSlotColumn(operand.body.data, operand.body.length, &column) || column) return -EBADMSG;
    const uint8_t *first = operand.body.data + 5;
    const uint8_t *end = memchr(first, 0, operand.body.length - 5);
    if (!end || end == first || *first == '*' || memchr(first, '/', end - first)) return -EBADMSG;
    REQUIRE_SUCCESS(operand_key(frame, READ_OPERAND, operand, key, &target, &binding));
    const char *name = key + frame->directory_length;
    int status = lookup_at(frame->space, &frame->stack, name, &value);
    if (status == KVSPACE_MANAGED) return -EXDEV;
    if (status) return status;
    if (value.storage != KVSPACE_STORAGE_INLINE) return -EXDEV;
    Slice source = {plan.data + 2, plan.length - 2};
    if (!same_bytes(source, value.type) || target.length > count(plan.data) ||
        !kvlangLayoutCanReinterpret(frame, type_parent, source.data, source.length,
                                    target.data, target.length, value.body.data, value.body.length)) return KVLANG_LANGTYPE_MISMATCH;
    uint8_t *wire = (uint8_t *)value.body.data - KVSPACE_XVALUE_HEAD_LEN;
    kvspaceXvalueHead *header = (kvspaceXvalueHead *)wire;
    uint64_t total = kvspaceXvalueHeadTotalLen(header);
    const uint8_t *reserve;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_SHAPE_RESERVE, &reserve, &length) ||
        source.length + length < count(plan.data) || source.length + length > sizeof unused_type_bytes)
        return -ESTALE;
    uint64_t used;
    REQUIRE_SUCCESS(kvspaceXvalueSetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_SHAPE_RESERVE, NULL, 0, &used));
    REQUIRE_SUCCESS(kvspaceXvalueSetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_LANGTYPE, target.data, target.length, &used));
    return kvspaceXvalueSetAttr(wire, total, KVLANG_XVALUE_ATTR_TAG_SHAPE_RESERVE, unused_type_bytes, total - used - 3, &used);
}

static int absolute_stack_key(Frame *frame) {
    char source[KEY_CAPACITY], output[KEY_CAPACITY], type[KEY_CAPACITY];
    Slice value, pointer;
    Binding input, result;
    REQUIRE_SUCCESS(instruction_key(frame, -1, source, &value, &input));
    if (input.path.data || strncmp(source, frame->directory, frame->directory_length)) return -EINVAL;
    REQUIRE_SUCCESS(encode_key(&input, source, NULL));
    REQUIRE_SUCCESS(instruction_key(frame, 1, output, &pointer, &result));
    if (!value.length || pointer.length != value.length + 1 || pointer.data[0] != '*' ||
        memcmp(pointer.data + 1, value.data, value.length)) return -EINVAL;
    REQUIRE_SUCCESS(type_text(pointer, type));
    const char *suffix = output;
    const kvspace_anchor_t *anchor = result.path.data ? NULL : frame_anchor(frame, &suffix);
    REQUIRE_SUCCESS(encode_key(&result, suffix, anchor));
    return kvlangXvalueNewKey(frame->space, result.path.data, result.path.length, anchor, KVSPACE_KEY_BINARY,
                              input.path.data, input.path.length, type) ? 0 : -ENOMEM;
}

static bool unbound_argument(Slot argument) {
    if (argument.type.length && *argument.type.data == '*') return !argument.body.length;
    return slot_is(argument.type, "rwkernel") && argument.body.length >= 6 && argument.body.data[5] == '_' &&
           (argument.body.length == 6 || !argument.body.data[6]);
}

static int storage_bytes(const void *context, const char *type, uint32_t *bytes) {
    uint64_t bits;
    return kvlangLayoutValueSize(context, type_parent, (const uint8_t *)type, strlen(type), &bits, bytes);
}

static int measure_input(const Frame *frame, const Slot *input, uint8_t binding, uint64_t *value) {
    if (binding == RWKERNEL_BODY_LENGTH) return xvalue_body_length(input, value);
    uint32_t bytes;
    if (!kvlangLayoutValueSize(frame, type_parent, input->type.data, input->type.length, value, &bytes))
        return -ENOEXEC;
    return input->storage != KVSPACE_STORAGE_INLINE || input->body.length == bytes ? 0 : -ENOEXEC;
}

static int check_read(const Frame *frame, Slice declared, Slot actual) {
    if (slot_type_matches(declared, actual.type)) return 0;
    uint64_t bytes = actual.body.length;
    int match = kvlangLayoutAcceptsRead(frame, type_parent, declared.data, declared.length,
                                        actual.type.data, actual.type.length,
                                        actual.storage == KVSPACE_STORAGE_INLINE ? &bytes : NULL);
    if (match) return 0;
    return declared.length > 5 && !memcmp(declared.data + declared.length - 4, "]bit", 4) ? -EMSGSIZE : -EINVAL;
}

typedef enum { ORIGINAL_VALUE, PARAMETER_VIEW } ReadMode;

static int read_view(const Frame *frame, Slice declared, Slot *operand, ReadMode mode) {
    if (!declared.length || slot_type_matches(declared, operand->type)) return 0;
    REQUIRE_SUCCESS(check_read(frame, declared, *operand));
    if (mode == PARAMETER_VIEW && declared.data[0] != '[') operand->type = declared;
    return 0;
}

static int resolve_reference(Frame *frame, Slot *operand, char *name, Binding *binding, ReadMode mode) {
    Slice annotation;
    REQUIRE_SUCCESS(operand_key(frame, READ_OPERAND, *operand, name, &annotation, binding));
    if (slot_is(annotation, "index")) {
        *operand = (Slot){.type = annotation};
        return encode_key(binding, name, NULL);
    }
    if (!binding->path.data) {
        REQUIRE_SUCCESS(frame_lookup(frame, name, operand));
        if (*operand->type.data == '*') binding->path = operand->body;
    }
    Slice path = binding->path;
    if (path.data) {
        if (!path.length) return -ENOENT;
        REQUIRE_SUCCESS(operand_slot(frame, NULL, path.data, path.length, KVSPACE_KEY_BINARY, operand));
    }
    return read_view(frame, annotation, operand, mode);
}

static int resolve_pointer(Frame *frame, Slot *operand, Binding *binding, ReadMode mode) {
    Slice path;
    REQUIRE_SUCCESS(pointer_target(*operand, NULL, &path));
    Slice declared = {operand->type.data + 1, operand->type.length - 1};
    if (binding) binding->path = path;
    REQUIRE_SUCCESS(operand_slot(frame, NULL, path.data, path.length, KVSPACE_KEY_BINARY, operand));
    return read_view(frame, declared, operand, mode);
}

static int resolve_argument(Frame *frame, int column, Slot *operand, char *key, Binding *binding, ReadMode mode) {
    if (frame->requires_artifact || forwarded(frame, column)) return resolve_pointer(frame, operand, binding, mode);
    if (unbound_argument(*operand)) return key ? -EINVAL : 0;
    if (!slot_is(operand->type, "rwkernel")) {
        if (!key) return 0;
        int length = snprintf(key, KEY_CAPACITY, "/lib/%s/.text/", frame->function);
        if (length >= KEY_CAPACITY) return -ENAMETOOLONG;
        uint64_t prefix, suffix;
        REQUIRE_SUCCESS(kvspaceKeyEncode(key, length, NULL, KVSPACE_TEXT_STRICT,
                                         binding->encoded, sizeof binding->encoded, &prefix));
        kvspace_segment_t member = kvlangCoordinate((int32_t[]){frame->position.row, column});
        REQUIRE_SUCCESS(kvspaceKeyEncode(&member, 1, &frame->text, KVSPACE_KEY_SEGMENTS,
                                         binding->encoded + prefix, sizeof binding->encoded - prefix, &suffix));
        binding->path = (Slice){binding->encoded, prefix + suffix};
        return 0;
    }
    char local[KEY_CAPACITY];
    Binding temporary;
    return resolve_reference(frame, operand, key ? key : local, binding ? binding : &temporary, mode);
}

static int resolve_operand(Frame *frame, int column, Slot *operand, char *key, Binding *binding, ReadMode mode) {
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, operand));
    return resolve_argument(frame, column, operand, key, binding, mode);
}

static uint8_t group_type(Slice type) {
    if (type.length > 6 && !memcmp(type.data, "/lib/", 5) && type.data[type.length - 1] == '/')
        return RWKERNEL_STRUCTURE_VIEW;
    if (slot_is(type, "'int64'int64")) return RWKERNEL_INTEGER_MAP;
    if (slot_is(type, "'[int64]'int64")) return RWKERNEL_POSITION_MAP;
    return 0;
}

static int read_field(const KVLangGroupBinding *group, const void *path, uint64_t length, const char *type, void *value);

static int read_integer_member(const KVLangGroupBinding *mapping, int64_t key, uint64_t *result) {
    kvspace_segment_t member = {&key, sizeof key, KVSPACE_INT64, 0};
    Slot value;
    REQUIRE_SUCCESS(lookup_key(mapping->space, &mapping->directory, &member, 1, KVSPACE_KEY_SEGMENTS, &value));
    if (!slot_is(value.type, "int64") || value.body.length != sizeof *result)
        return -EINVAL;
    memcpy(result, value.body.data, sizeof *result);
    return 0;
}

static int write_integer_member(const KVLangGroupBinding *mapping, int64_t key, uint64_t value) {
    kvspace_segment_t member = {&key, sizeof key, KVSPACE_INT64, 0};
    return kvlangXvalueNewKey(mapping->space, &member, 1, &mapping->directory, KVSPACE_KEY_SEGMENTS,
                              (const uint8_t *)&value, sizeof value, "int64") ? 0 : -ENOMEM;
}

static int bind_group(void *space, const kvspace_anchor_t *anchor, Slice path, uint8_t type,
                      bool writable, KVLangGroupBinding *mapping) {
    REQUIRE_SUCCESS(kvspaceAnchorOf(space, path.data, path.length, anchor, KVSPACE_KEY_BINARY, &mapping->directory));
    mapping->space = space;
    if (type == RWKERNEL_STRUCTURE_VIEW) mapping->field = read_field;
    else mapping->read = read_integer_member;
    mapping->write = writable ? write_integer_member : NULL;
    return 0;
}

static int copy_group_headers(void *space, const kvspace_anchor_t *prototype, const kvspace_anchor_t *destination) {
    kvspace_listing_t fields = {0};
    int status = slot_list_members(space, prototype, &fields);
    for (uint64_t index = 0; !status && index < fields.count; ++index) {
        const kvspace_segment_t *field = &fields.members[index];
        if (!field->directory) continue;
        kvspace_anchor_t source, target;
        status = kvspaceCopy(space, field, 1, prototype, KVSPACE_KEY_SEGMENTS,
                            field, 1, destination, KVSPACE_KEY_SEGMENTS);
        if (!status) status = kvspaceAnchorOf(space, field, 1, prototype, KVSPACE_KEY_SEGMENTS, &source);
        if (!status) status = kvspaceAnchorOf(space, field, 1, destination, KVSPACE_KEY_SEGMENTS, &target);
        if (!status) status = copy_group_headers(space, &source, &target);
    }
    free(fields.members);
    return status;
}

static int prepare_output(const Frame *frame, Slice path, Slice declared, const char *type, Slot *output,
                          KVLangRuntime *device) {
    bool structure = !strncmp(type, "/lib/", 5);
    if (!structure && type[0] != '[') return output ? -EINVAL : 0;
    bool dynamic = type[1] == ']' || type[1] == '+';
    if (!structure && !output) return 0;
    Slot target;
    int status = operand_slot(frame, NULL, path.data, path.length, KVSPACE_KEY_BINARY, &target);
    if (!status) {
        if (!slot_type_matches(declared, target.type)) return -EINVAL;
        if (output) *output = target;
        return 0;
    }
    if (status != -ENOENT || dynamic) return status;
    if (structure) {
        REQUIRE_SUCCESS(slot_struct_prototype(frame->space, &frame->library, type));
        kvspace_anchor_t prototype, destination;
        REQUIRE_SUCCESS(kvspaceAnchorOf(frame->space, type + 5, declared.length - 5, &frame->library,
                                         KVSPACE_TEXT_STRICT, &prototype));
        if (!kvlangXvalueNewKey(frame->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, NULL, 0, type))
            return -ENOMEM;
        REQUIRE_SUCCESS(kvspaceAnchorOf(frame->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, &destination));
        REQUIRE_SUCCESS(copy_group_headers(frame->space, &prototype, &destination));
    } else if (device) {
#ifdef KVLANG_CUDA
        NdarrayShape shape;
        REQUIRE_SUCCESS(ndarray_shape(declared, NULL, 0, NULL, &shape));
        REQUIRE_SUCCESS(rwkernel_cuda_allocate(device, path, type, shape.bytes));
#else
        return -ENOTSUP;
#endif
    } else {
        REQUIRE_SUCCESS(ndarray_create(frame->space, path, NULL, type, NULL, 0));
    }
    return output ? lookup_key(frame->space, NULL, path.data, path.length, KVSPACE_KEY_BINARY, output) : 0;
}

typedef union {
    KVLangGroupBinding group;
    struct {
        KVLangArrayBinding array;
        struct {
            int (*allocate)(void *);
            Frame *frame;
            int column;
            Slice declared;
        } deferred;
    };
    Slice text;
} ArgumentView;

_Static_assert(offsetof(ArgumentView, deferred.allocate) == sizeof(KVLangArrayBinding),
               "array allocation callback must follow the array binding");

static bool needs_view(uint8_t type) {
    type &= ~RWKERNEL_OPTIONAL;
    return rwkernel_group_binding(type) || rwkernel_array_parameter(type) || type == RWKERNEL_WRITE_TEXT;
}

static size_t count_views(const uint8_t *types, size_t slots, bool *groups) {
    size_t views = 0;
    for (size_t i = 0; i < slots; ++i) {
        views += needs_view(types[i]);
        if (groups && rwkernel_group_binding(types[i] & ~RWKERNEL_OPTIONAL)) *groups = true;
    }
    return views;
}

static int bind_array_shape(Slice type, KVLangArrayBinding *array, size_t *bytes) {
    NdarrayShape shape;
    REQUIRE_SUCCESS(ndarray_shape(type, NULL, 0, array->dimensions, &shape));
    array->elements = shape.elements;
    array->rank = shape.rank;
    if (bytes) *bytes = shape.bytes;
    return 0;
}

static int bind_array(Slot operand, KVLangArrayBinding *array, bool device) {
    if (operand.storage != (device ? KVSPACE_STORAGE_DEVICE_MEMORY : KVSPACE_STORAGE_INLINE)) return -EXDEV;
    size_t bytes;
    REQUIRE_SUCCESS(bind_array_shape(operand.type, array, &bytes));
    if (!device && operand.body.length != bytes) return -EBADMSG;
    array->data = operand.body.data;
    return 0;
}

static int read_field(const KVLangGroupBinding *group, const void *path, uint64_t length, const char *type, void *value) {
    Slot field;
    REQUIRE_SUCCESS(lookup_key(group->space, &group->directory, path, length, KVSPACE_KEY_BINARY, &field));
    Slice declared = {(const uint8_t *)type, strlen(type)};
    if (!slot_type_matches(declared, field.type)) return -EINVAL;
    uint8_t kind = group_type(declared);
    if (kind) return bind_group(group->space, &group->directory, (Slice){path, length}, kind, group->write != NULL, value);
    if (slot_string(field)) {
        *(uint64_t *)value = (uintptr_t)(field.body.data - KVSPACE_XVALUE_HEAD_LEN);
        return 0;
    }
    if (*type == '[') return bind_array(field, value, false);
    return scalar(field, &kind, value);
}

static int read_scalar(const Frame *frame, Slot operand, uint8_t *type, uint64_t *value) {
    if (!scalar_type(operand.type) && rwkernel_scalar_bytes(*type)) {
        const char *parent = scalar_names[*type];
        REQUIRE_SUCCESS(read_view(frame, (Slice){(const uint8_t *)parent, strlen(parent)}, &operand, PARAMETER_VIEW));
    }
    return scalar(operand, type, value);
}

static int read_operand(Frame *frame, int column, uint8_t *type, uint64_t *value,
                        ArgumentView *view, const kvspace_anchor_t *parameters, bool device, bool exact) {
    Slot operand;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &operand));
    if (unbound_argument(operand)) {
        *type = RWKERNEL_UNBOUND;
        *value = 0;
        return 0;
    }
    char source[KEY_CAPACITY];
    Binding binding;
    bool reference = frame->requires_artifact || slot_is(operand.type, "rwkernel");
    ReadMode mode = exact ? ORIGINAL_VALUE : PARAMETER_VIEW;
    if (frame->requires_artifact) REQUIRE_SUCCESS(resolve_pointer(frame, &operand, &binding, mode));
    else if (reference) REQUIRE_SUCCESS(resolve_reference(frame, &operand, source, &binding, mode));
    if (exact) {
        Slice declared;
        REQUIRE_SUCCESS(parameter_at(frame, parameters, column, &declared, NULL));
        if (!same_bytes(declared, operand.type)) return -ENOEXEC;
    }
    if (reference) {
        if (view && (*operand.type.data == '\'' || *operand.type.data == '/') && (*type = group_type(operand.type))) {
            if (*type == RWKERNEL_STRUCTURE_VIEW) {
                Slice declared;
                REQUIRE_SUCCESS(parameter_at(frame, parameters, column, &declared, NULL));
                if (!same_bytes(declared, operand.type)) return -EINVAL;
            }
            const char *key = source;
            const kvspace_anchor_t *anchor = binding.path.data ? NULL : frame_anchor(frame, &key);
            REQUIRE_SUCCESS(encode_key(&binding, key, anchor));
            REQUIRE_SUCCESS(bind_group(frame->space, anchor, binding.path, *type, false, &view->group));
            *value = (uintptr_t)&view->group;
            return 0;
        }
    }
    uint8_t encoding = slot_string_encoding(operand);
    if (parameters && encoding == RWKERNEL_UTF32) {
        *type = RWKERNEL_UTF32_VIEW;
        *value = (uintptr_t)(operand.body.data - KVSPACE_XVALUE_HEAD_LEN);
        return 0;
    }
    if (view && !encoding && *operand.type.data == '[') {
        Slice declared;
        REQUIRE_SUCCESS(parameter_at(frame, parameters, column, &declared, NULL));
        REQUIRE_SUCCESS(check_read(frame, declared, operand));
        *type = RWKERNEL_READ_ARRAY;
        *value = (uintptr_t)&view->array;
        return bind_array(operand, &view->array, device);
    }
    if (encoding) {
        *type = encoding;
        *value = operand.body.data - kvspaceXvalueInProcessAddress(frame->space) - KVSPACE_XVALUE_HEAD_LEN;
        return 0;
    }
    if (parameters && !scalar_type(operand.type)) {
        Slice declared;
        REQUIRE_SUCCESS(parameter_at(frame, parameters, column, &declared, NULL));
        REQUIRE_SUCCESS(read_view(frame, declared, &operand, PARAMETER_VIEW));
        return read_scalar(frame, operand, type, value);
    }
    return scalar(operand, type, value);
}

typedef struct {
    Frame *frame;
    const kvspace_anchor_t *parameters;
    ArgumentView **next_view;
    KVLangRuntime *device;
} Invocation;

static int allocate_array_output(void *context) {
    ArgumentView *view = context;
    Frame *frame = view->deferred.frame;
    Slice declared = view->deferred.declared, actual;
    char key[KEY_CAPACITY], type[KEY_CAPACITY];
    Binding binding;
    Slot array;
    REQUIRE_SUCCESS(instruction_key(frame, view->deferred.column, key, &actual, &binding));
    REQUIRE_SUCCESS(encode_key(&binding, key, NULL));
    REQUIRE_SUCCESS(type_text(declared, type));
    REQUIRE_SUCCESS(prepare_output(frame, binding.path, declared, type, &array, NULL));
    return bind_array(array, &view->array, false);
}

static int bind_output(const void *context, int column, uint8_t signature, uint8_t *tag, uint64_t *value) {
    const Invocation *call = context;
    Frame *frame = call->frame;
    if (signature & RWKERNEL_OPTIONAL) {
        signature &= ~RWKERNEL_OPTIONAL;
        Slot argument;
        REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &argument));
        if (unbound_argument(argument)) {
            *tag = RWKERNEL_UNBOUND;
            *value = 0;
            return 0;
        }
    }
    if (signature == RWKERNEL_WRITE_TEXT) {
        *value = (uintptr_t)&(*call->next_view)++->text;
        return 0;
    }
    if (signature == RWKERNEL_WRITE_ARRAY || signature == RWKERNEL_INPLACE_ARRAY) {
        char key[KEY_CAPACITY], type[KEY_CAPACITY];
        Binding binding;
        Slice actual, declared;
        uint8_t flags;
        REQUIRE_SUCCESS(parameter_at(frame, call->parameters, column, &declared, &flags));
        enum OperandAccess access = call->device && !(flags & KVLANG_PARAMETER_CONDITIONAL_WRITE) ? WRITE_OPERAND : BIND_OUTPUT;
        REQUIRE_SUCCESS(argument_key(frame, column, access, key, &actual, &binding));
        if (actual.length && !slot_type_matches(declared, actual)) return -EINVAL;
        if (actual.length) declared = actual;
        REQUIRE_SUCCESS(type_text(declared, type));
        REQUIRE_SUCCESS(encode_key(&binding, key, NULL));
        Slot array;
        int status = call->device && signature == RWKERNEL_WRITE_ARRAY
            ? prepare_output(frame, binding.path, declared, type, &array, call->device)
            : operand_slot(frame, NULL, binding.path.data, binding.path.length, KVSPACE_KEY_BINARY, &array);
        ArgumentView *view = (*call->next_view)++;
        *value = (uintptr_t)view;
        if (status == -ENOENT) {
            if (call->device || type[1] == ']' || type[1] == '+') {
                *value = 0;
            } else {
                REQUIRE_SUCCESS(bind_array_shape(declared, &view->array, NULL));
                view->array.data = NULL;
                view->deferred.allocate = allocate_array_output;
                view->deferred.frame = frame;
                view->deferred.column = column;
                view->deferred.declared = declared;
            }
            *tag = RWKERNEL_UNINITIALIZED;
            return 0;
        }
        if (status) return status;
        if (!slot_type_matches(declared, array.type)) return -EINVAL;
        return bind_array(array, &view->array, call->device != NULL);
    }
    if (!(signature & RWKERNEL_INPLACE_SCALAR)) return 0;
    uint8_t type = 0;
    int status = read_operand(frame, column, &type, value, NULL, NULL, false, false);
    if (status == -ENOENT) {
        *tag = RWKERNEL_UNINITIALIZED;
        return 0;
    }
    if (status) return status;
    return (signature & type) && type != RWKERNEL_UNBOUND ? 0 : -EINVAL;
}

static int write_operand(Frame *frame, int column, uint8_t actual, uint64_t value) {
    char key[KEY_CAPACITY];
    Slice expected;
    Binding binding;
    REQUIRE_SUCCESS(instruction_key(frame, column, key, &expected, &binding));
    if (actual == RWKERNEL_WRITE_ARRAY) return 0;
    const char *suffix = key;
    const kvspace_anchor_t *anchor = binding.path.data ? NULL : frame_anchor(frame, &suffix);
    const void *destination = binding.path.data ? (const void *)binding.path.data : suffix;
    size_t length = binding.path.data ? binding.path.length : strlen(suffix);
    kvspace_key_format_t format = binding.path.data ? KVSPACE_KEY_BINARY : KVSPACE_TEXT_STRICT;
    const char *string_type = actual == RWKERNEL_WRITE_TEXT ? "[]char/utf32" : string_langtype(actual);
    if (string_type) {
        Slice text;
        char concrete[sizeof "[4294967295]char/utf32"];
        if (actual == RWKERNEL_WRITE_TEXT) {
            Slice declared = {(const uint8_t *)string_type, strlen(string_type)};
            if (expected.length && !slot_type_matches(declared, expected)) return -EINVAL;
            text = *(const Slice *)(uintptr_t)value;
        } else {
            const uint8_t *wire = kvspaceXvalueInProcessAddress(frame->space) + value;
            text = (Slice){wire + KVSPACE_XVALUE_HEAD_LEN, ((const kvspaceXvalueHead *)wire)->bodylen};
            if (expected.length && !slot_is(expected, string_type)) {
                uint32_t length = actual == RWKERNEL_UTF32 ? text.length / 4 : text.length;
                snprintf(concrete, sizeof concrete, "[%u]%s", length, string_type + 2);
                if (!slot_is(expected, concrete)) return -EINVAL;
                string_type = concrete;
            }
        }
        return slot_write(frame->space, destination, length, anchor, format, text.data, text.length, string_type);
    }
    if ((expected.length && scalar_type(expected) != actual) || (actual == RWKERNEL_BOOL && value > 1))
        return -EINVAL;
    return slot_write(frame->space, destination, length, anchor, format, &value,
                      rwkernel_scalar_bytes(actual), scalar_names[actual]);
}

static int binding_key(Frame *frame, int column, Binding *binding) {
    Slot operand;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &operand));
    if (forwarded(frame, column)) return pointer_target(operand, NULL, &binding->path);
    binding->path = (Slice){0};
    if (!slot_is(operand.type, "rwkernel") || unbound_argument(operand)) return 0;
    Slice declared;
    char key[KEY_CAPACITY];
    REQUIRE_SUCCESS(operand_key(frame, READ_OPERAND, operand, key, &declared, binding));
    return encode_key(binding, key, NULL);
}

static int distinct_bindings(Frame *frame, int reads, int writes) {
    Binding first, second;
    for (int i = 1; i <= writes; ++i) {
        REQUIRE_SUCCESS(binding_key(frame, i, &first));
        if (!first.path.length) continue;
        for (int j = -reads; j < i; ++j) {
            if (!j) continue;
            REQUIRE_SUCCESS(binding_key(frame, j, &second));
            if (same_bytes(first.path, second.path)) return -EINVAL;
        }
    }
    return 0;
}

static int check_group_outputs(Frame *frame, int column, int writes) {
    Binding group, output;
    REQUIRE_SUCCESS(binding_key(frame, column, &group));
    for (int i = 1; i <= writes; ++i) {
        REQUIRE_SUCCESS(binding_key(frame, i, &output));
        if (group_contains(group.path, output.path)) return -ENOEXEC;
    }
    return 0;
}

static int store_attributes(uint8_t *wire, const uint8_t *type, uint8_t tag, const uint8_t *data,
                            uint16_t size, uint64_t *length) {
    kvspaceXvalueHead *head = (kvspaceXvalueHead *)wire;
    uint64_t capacity = kvspaceXvalueHeadTotalLen(head);
    kvspaceXvalueHeadSetAttrsLen(head, 0);
    REQUIRE_SUCCESS(kvspaceXvalueSetAttr(wire, capacity, KVLANG_XVALUE_ATTR_TAG_LANGTYPE, type,
                                         strlen((const char *)type), length));
    return kvspaceXvalueSetAttr(wire, capacity, tag, data, size, length);
}

static int store_link(Frame *frame, uint16_t writes) {
    char name[KEY_CAPACITY], key[128];
    size_t text_length = snprintf(name, sizeof name, "/lib/%s", frame->function);
    uint64_t length;
    REQUIRE_SUCCESS(kvspaceKeyEncode(name, text_length, NULL, KVSPACE_TEXT_STRICT, NULL, 0, &length));
    frame->pending_bytes = (writes + 7) / 8;
    uint8_t state[sizeof(FrameState) + frame->pending_bytes];
    memset(state, 0, sizeof state);
    static const uint8_t type[] = "*rwfunc";
    snprintf(key, sizeof key, "%s‥lib", frame->directory);
    uint8_t *wire = kvlangxvalueNew(frame->space, key, length, 6 + sizeof type - 1 + sizeof state);
    if (!wire) return -ENOMEM;
    REQUIRE_SUCCESS(kvspaceKeyEncode(name, text_length, NULL, KVSPACE_TEXT_STRICT,
                                     wire + KVSPACE_XVALUE_HEAD_LEN, length, &length));
    REQUIRE_SUCCESS(store_attributes(wire, type, FRAME_STATE, state, sizeof state, &length));
    frame->state = (FrameState *)(wire + length - sizeof state);
    return 0;
}

static void track_write(const Frame *frame, int column) {
    frame->state->pending[(column - 1) / 8] |= 1u << ((column - 1) % 8);
}

static bool pending_write(const Frame *frame, int column) {
    return frame->state->pending[(column - 1) / 8] & (1u << ((column - 1) % 8));
}

static int argument_path(const Frame *frame, int32_t column, bool directory, Binding *binding) {
    kvspace_segment_t path[] = {
        {"vthread", 7, KVSPACE_STRING, 1},
        {&frame->identifier, sizeof frame->identifier, KVSPACE_UINT64, 1},
        kvlangCoordinate((int32_t[]){0, column})
    };
    path[2].directory = directory;
    uint64_t length;
    REQUIRE_SUCCESS(kvspaceKeyEncode(path, 3, NULL, KVSPACE_KEY_SEGMENTS,
                                     binding->encoded, sizeof binding->encoded, &length));
    binding->path = (Slice){binding->encoded, length};
    return 0;
}

static int store_scalar_argument(const Frame *frame, int column, uint8_t type, uint64_t value) {
    if (type == RWKERNEL_BOOL && value > 1) return -EINVAL;
    return store_argument(frame, &frame->thread, column, scalar_names[type], &value, rwkernel_scalar_bytes(type));
}

typedef struct {
    const Slice *paths;
    uint16_t count, used;
} EntryKeys;

typedef struct {
    const uint64_t *scalars;
    EntryKeys reads, writes;
    KVLangEntryBinder bind;
    void *context;
    bool bound;
} EntryArguments;

static bool group_parameter(Slice type) {
    return type.data[0] == '\'' || slot_is(type, "map") || type.data[type.length - 1] == '/';
}

static int check_entry_key(const Frame *frame, Slice path, Slice declared, bool reading) {
    if (slot_is(declared, "index")) {
        kvspace_anchor_t index;
        return kvspaceAnchorOf(frame->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, &index);
    }
    uint64_t count;
    REQUIRE_SUCCESS(kvspaceKeyDecode(path.data, path.length, NULL, KVSPACE_KEY_BINARY, NULL, 0, &count));
    kvspace_segment_t segments[count ? count : 1];
    REQUIRE_SUCCESS(kvspaceKeyDecode(path.data, path.length, NULL, KVSPACE_KEY_BINARY, segments, count, &count));
    bool directory = !count || segments[count - 1].directory;
    if (directory != group_parameter(declared)) return -EINVAL;
    Slot existing;
    int status = lookup_key(frame->space, NULL, path.data, path.length, KVSPACE_KEY_BINARY, &existing);
    if (status == -ENOENT && !reading) return 0;
    KVLangDeviceSnapshot snapshot;
    if (status == KVSPACE_MANAGED) {
        kvspace_resource_t resource;
        status = slot_read_resource(frame->space, NULL, path.data, path.length, KVSPACE_KEY_BINARY,
                                    &snapshot, &resource, &existing.type);
        if (!status) existing = (Slot){.type = existing.type, .storage = resource.storage};
    }
    if (status) return status;
    if (reading) return check_read(frame, declared, existing);
    return slot_type_matches(declared, existing.type) ? 0 : -EINVAL;
}

static int bind_parameter(const Frame *frame, Frame *caller, int column, int parameter_column, EntryArguments *arguments) {
    char source[KEY_CAPACITY], pointer[KEY_CAPACITY + 1];
    char *type = pointer + 1;
    Slice declared, actual;
    Binding binding = {0};
    pointer[0] = '*';
    uint8_t flags;
    Slot parameter;
    Slice fixed;
    REQUIRE_SUCCESS(read_coordinate(frame, &frame->parameters, 0, parameter_column, &parameter));
    REQUIRE_SUCCESS(parameter_declaration(parameter, &declared, &flags, &fixed));
    REQUIRE_SUCCESS(type_text(declared, type));
    if (caller && (flags & KVLANG_PARAMETER_OPTIONAL)) {
        Slot argument;
        REQUIRE_SUCCESS(instruction_slot(caller, caller->position.row, column, &argument));
        if (unbound_argument(argument)) return store_argument(frame, &frame->stack, column, pointer, NULL, 0);
    }
    if (!caller && arguments->bound) {
        if (fixed.length) {
            REQUIRE_SUCCESS(encode_path(&binding, fixed.data, fixed.length, NULL));
            for (int i = -(int)arguments->reads.count; i < arguments->writes.count; ++i) {
                if (i < 0 && column < 0) continue;
                Slice key = i < 0 ? arguments->reads.paths[-i - 1] : arguments->writes.paths[i];
                if (same_bytes(binding.path, key)) return -EINVAL;
            }
        } else if (arguments->bind) {
            REQUIRE_SUCCESS(argument_path(frame, column, group_parameter(declared), &binding));
            REQUIRE_SUCCESS(arguments->bind(arguments->context, column, declared, flags, binding.path));
        } else {
            EntryKeys *keys = column < 0 ? &arguments->reads : &arguments->writes;
            if (keys->used == keys->count) return -EINVAL;
            binding.path = keys->paths[keys->used++];
        }
        if (!binding.path.length) {
            if (!(flags & KVLANG_PARAMETER_OPTIONAL)) return -ENOLINK;
            return store_argument(frame, &frame->stack, column, pointer, NULL, 0);
        }
        REQUIRE_SUCCESS(check_entry_key(frame, binding.path, declared, column < 0));
        actual = declared;
    } else if (!caller) {
        if (fixed.length) return -ENOTSUP;
        REQUIRE_SUCCESS(argument_path(frame, column, false, &binding));
        actual = declared;
        if (column < 0) {
            uint8_t scalar = scalar_type(declared);
            if (!scalar) return -ENOTSUP;
            REQUIRE_SUCCESS(store_scalar_argument(frame, column, scalar, arguments->scalars[-column - 1]));
        }
    } else if (column < 0) {
        Slot input;
        REQUIRE_SUCCESS(resolve_operand(caller, column, &input, source, &binding, ORIGINAL_VALUE));
        REQUIRE_SUCCESS(check_read(frame, declared, input));
    } else {
        Slot destination;
        REQUIRE_SUCCESS(instruction_slot(caller, caller->position.row, column, &destination));
        REQUIRE_SUCCESS(operand_key(caller, BIND_OUTPUT, destination, source, &actual, &binding));
    }
    if (column > 0) {
        track_write(frame, column);
        if (actual.length && !slot_type_matches(declared, actual)) return -EINVAL;
    }
    REQUIRE_SUCCESS(encode_key(&binding, source, NULL));
    Slice path = binding.path;
    if (caller && fixed.length) REQUIRE_SUCCESS(match_fixed_path(fixed, path));
    if (column > 0) {
        if (actual.length && !same_bytes(actual, declared)) {
            declared = actual;
            REQUIRE_SUCCESS(type_text(declared, type));
        }
        REQUIRE_SUCCESS(prepare_output(frame, path, declared, type, NULL, NULL));
    }
    return store_argument(frame, &frame->stack, column, pointer, path.data, path.length);
}

static int bind_call(Frame *frame, Frame *caller, EntryArguments *arguments,
                     FunctionSignature declaration, uint16_t read_count) {
    void *space = frame->space;
    REQUIRE_SUCCESS(store_link(frame, declaration.writes));
    char key[128];
    if (caller) {
        Position position = caller->position;
        snprintf(key, sizeof key, "%s‥callpc", frame->directory);
        REQUIRE_SUCCESS(store(space, key, position_type, &position, sizeof position));
        ++position.row;
        snprintf(key, sizeof key, "%s‥returnpc", frame->directory);
        REQUIRE_SUCCESS(store(space, key, position_type, &position, sizeof position));
    }
    int fixed = declaration.reads - declaration.variadic;
    for (int i = 1; i <= fixed; ++i)
        REQUIRE_SUCCESS(bind_parameter(frame, caller, -i, -i, arguments));
    if (declaration.variadic) {
        int tail = read_count - (arguments && arguments->bound ? arguments->reads.used : fixed);
        if (fixed + tail > UINT16_MAX) return -EOVERFLOW;
        frame->state->variadic_reads[0] = tail;
        frame->state->variadic_reads[1] = tail >> 8;
        for (int i = 1; i <= tail; ++i)
            REQUIRE_SUCCESS(bind_parameter(frame, caller, -fixed - i, -declaration.reads, arguments));
    }
    for (int i = 1; i <= declaration.writes; ++i)
        REQUIRE_SUCCESS(bind_parameter(frame, caller, i, i, arguments));
    if (arguments && (arguments->reads.used != arguments->reads.count || arguments->writes.used != arguments->writes.count))
        return -EINVAL;
    return 0;
}

static int push_frame(Frame *frame, Frame *caller, const char *function, EntryArguments *arguments,
                      uint16_t read_count, uint16_t write_count) {
    if (!*function || *function == '/')
        return -EINVAL;
    if (frame->position.stack > RWKERNEL_MAXIMUM_DEPTH)
        return -EOVERFLOW;
    size_t length = strlen(function);
    if (length + 5 >= KEY_CAPACITY)
        return -ENAMETOOLONG;
    strcpy(frame->function, function);
    REQUIRE_SUCCESS(bind_function(frame));
    FunctionSignature declaration;
    REQUIRE_SUCCESS(signature(frame, &declaration));
    if (!caller && arguments->bind && declaration.variadic) return -EINVAL;
    if ((caller || !arguments->bound) && (declaration.writes != write_count ||
        (declaration.variadic ? read_count < declaration.reads - 1 : read_count != declaration.reads)))
        return -EINVAL;
    REQUIRE_SUCCESS(bind_stack(frame, true));
    int status = bind_call(frame, caller, arguments, declaration, read_count);
    if (status) REQUIRE_SUCCESS(kvspaceDeleteTree(frame->space, "", 0, &frame->stack, KVSPACE_TEXT_LITERAL));
    return status;
}

static int read_results(const Frame *frame, uint64_t *writes, uint16_t count, bool partial) {
    for (int column = 1; column <= count; ++column) {
        Slot result;
        Slot binding;
        REQUIRE_SUCCESS(read_coordinate(frame, &frame->stack, 0, column, &binding));
        if (!binding.body.length) continue;
        int status = lookup_key(frame->space, NULL, binding.body.data, binding.body.length, KVSPACE_KEY_BINARY, &result);
        if (status == -ENOENT && (partial || pending_write(frame, column))) continue;
        if (status) return status;
        uint8_t type;
        REQUIRE_SUCCESS(scalar(result, &type, &writes[column - 1]));
    }
    return 0;
}

static int validate_writes(Frame *frame) {
    for (int index = 0; index < frame->pending_bytes; ++index) {
        for (unsigned pending = frame->state->pending[index]; pending; pending &= pending - 1) {
            int column = index * 8 + 1 + __builtin_ctz(pending);
            Slice type;
            uint8_t flags;
            REQUIRE_SUCCESS(parameter_at(frame, &frame->parameters, column, &type, &flags));
            if (!(flags & KVLANG_PARAMETER_CONDITIONAL_WRITE)) {
                frame->failure = (KVLangFailure){frame->function, -column};
                return -ENODATA;
            }
        }
    }
    return 0;
}

static int unmap_devices(KVLangDeviceMemory *memory) {
    return memory && memory->mappings ? memory->unmap(memory) : 0;
}

static int return_frame(Frame *frame) {
    REQUIRE_SUCCESS(validate_writes(frame));
    if (frame->position.stack == 1)
        return KVLANG_DONE;
    uint64_t *origin, *continuation;
    REQUIRE_SUCCESS(bind_position(frame->space, &frame->stack, "‥callpc", &origin));
    REQUIRE_SUCCESS(bind_position(frame->space, &frame->stack, "‥returnpc", &continuation));
    Position call = read_position(origin), resume = read_position(continuation);
    if (call.stack + 1 != frame->position.stack || resume.stack != call.stack || resume.row != call.row + 1)
        return -EBADMSG;
    if (frame->pending_bytes) {
        Frame parent = {.space = frame->space, .thread = frame->thread, .position = call};
        Slot link;
        REQUIRE_SUCCESS(open_stack(&parent, &link));
        if (parent.pending_bytes) {
            FunctionSignature declaration;
            REQUIRE_SUCCESS(signature(frame, &declaration));
            for (int column = 1; column <= declaration.writes; ++column) {
                if (pending_write(frame, column)) continue;
                Slot parameter;
                REQUIRE_SUCCESS(read_coordinate(frame, &frame->stack, 0, column, &parameter));
                if (parameter.body.length) REQUIRE_SUCCESS(satisfy_member(&parent, parameter.body));
            }
        }
    }
    REQUIRE_SUCCESS(unmap_devices(frame->memory));
    publish(frame, resume);
    return kvspaceDeleteTree(frame->space, "", 0, &frame->stack, KVSPACE_TEXT_LITERAL);
}

enum { ARTIFACT_CAPACITY = KEY_CAPACITY + 1 };

static void artifact_name(char *key, const char *name) {
    const char *leaf = strrchr(name, '/');
    leaf = leaf ? leaf + 1 : name;
    size_t prefix = leaf - name;
    size_t length = strlen(leaf);
    memcpy(key, name, prefix);
    key[prefix] = '_';
    memcpy(key + prefix + 1, leaf, length + 1);
}

static bool self_tail(KVLangRuntime *runtime, const Frame *frame, Slice name) {
    if (!slot_is(name, frame->function)) return false;
    char key[ARTIFACT_CAPACITY];
    artifact_name(key, frame->function);
    RWKernelRequest request = {.name = key, .owner = frame->function, .library = &frame->library};
    return rwkernel_tail_call(runtime, request, frame->position.row);
}

typedef struct {
    uint8_t *path;
    size_t length;
    const char *local;
    uint8_t type;
} TailInput;

static int rebind_inputs(Frame *frame, TailInput *inputs, uint16_t reads) {
    char key[KEY_CAPACITY];
    uint8_t prefix[sizeof frame->directory];
    uint64_t length;
    REQUIRE_SUCCESS(kvspaceKeyEncode(frame->directory, frame->directory_length, NULL, KVSPACE_TEXT_STRICT,
                                     prefix, sizeof prefix, &length));
    bool occupied[reads + 1];
    memset(occupied, 0, sizeof occupied);
    for (int i = 0; i < reads; ++i) {
        Slice declared;
        uint8_t flags;
        REQUIRE_SUCCESS(parameter_at(frame, &frame->parameters, -i - 1, &declared, &flags));
        inputs[i].type = scalar_type(declared);
        if (!inputs[i].type) return -ENOTSUP;
        Slot operand;
        if (flags & KVLANG_PARAMETER_OPTIONAL) {
            REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, -i - 1, &operand));
            if (unbound_argument(operand)) continue;
        }
        Binding binding = {0};
        REQUIRE_SUCCESS(resolve_operand(frame, -i - 1, &operand, key, &binding, PARAMETER_VIEW));
        REQUIRE_SUCCESS(read_view(frame, declared, &operand, PARAMETER_VIEW));
        REQUIRE_SUCCESS(encode_key(&binding, key, NULL));
        Slice path = binding.path;
        inputs[i].path = malloc(path.length + 1);
        if (!inputs[i].path) return -ENOMEM;
        memcpy(inputs[i].path, path.data, path.length);
        inputs[i].length = path.length;
        inputs[i].path[path.length] = 0;
        if (path.length > length && !memcmp(path.data, prefix, length)) {
            kvspace_segment_t local;
            uint64_t count;
            REQUIRE_SUCCESS(kvspaceKeyDecode(inputs[i].path + length, path.length - length, &frame->stack,
                                             KVSPACE_KEY_BINARY, &local, 1, &count));
            if (count != 1 || local.type != KVSPACE_STRING || local.directory) return -EBADMSG;
            inputs[i].local = local.data;
            const char *suffix = strstr(inputs[i].local, "‥");
            unsigned long scope = suffix ? strtoul(suffix + 3, NULL, 10) : 0;
            if (scope > reads) return -EBADMSG;
            occupied[scope] = true;
        }
    }
    for (int i = 0; i < reads; ++i) {
        TailInput input = inputs[i];
        char pointer[16];
        snprintf(pointer, sizeof pointer, "*%s", scalar_names[input.type]);
        REQUIRE_SUCCESS(store_argument(frame, &frame->stack, -i - 1, pointer, input.path, input.length));
    }
    uint16_t scope = 0;
    while (occupied[scope]) ++scope;
    frame->state->scope[0] = scope;
    frame->state->scope[1] = scope >> 8;
    return 0;
}

static int release_device(void *space, const kvspace_anchor_t *directory, const kvspace_segment_t *name, const void *context) {
    (void)context;
    kvspace_resource_t resource;
    uint64_t length;
    int status = kvspaceReadResource(space, name, 1, directory, KVSPACE_KEY_SEGMENTS, &resource, NULL, 0, &length);
    if (status == KVSPACE_MISSING) return 0;
    if (status || resource.storage != KVSPACE_STORAGE_DEVICE_MEMORY) return status;
    return kvspaceFree(space, name, 1, directory, KVSPACE_KEY_SEGMENTS);
}

int releasevthreaddevices(KVLangRuntime *runtime, uint64_t identifier) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    return slot_visit_leaves(runtime->kvspace, &thread, NULL, release_device);
}

static int release_locals(const Frame *frame, const TailInput *inputs, uint16_t reads) {
    kvspace_listing_t listing = {0};
    int status = slot_list_members(frame->space, &frame->stack, &listing);
    for (uint64_t index = 0; !status && index < listing.count; ++index) {
        kvspace_segment_t name = listing.members[index];
        int32_t column;
        if (kvlangParameterColumn(name, &column)) continue;
        if (name.type != KVSPACE_STRING) {
            status = -EBADMSG;
            break;
        }
        if (name.length >= 3 && !memcmp(name.data, "‥", 3)) continue;
        if (name.directory) {
            status = kvspaceDeleteTree(frame->space, &name, 1, &frame->stack, KVSPACE_KEY_SEGMENTS);
            continue;
        }
        int i = 0;
        while (i < reads && (!inputs[i].local || strlen(inputs[i].local) != name.length ||
                             memcmp(name.data, inputs[i].local, name.length))) ++i;
        if (i == reads)
            status = kvspaceFree(frame->space, &name, 1, &frame->stack, KVSPACE_KEY_SEGMENTS);
    }
    free(listing.members);
    return status;
}

static int reuse_frame(Frame *frame, uint16_t reads) {
    TailInput *inputs = calloc(reads, sizeof *inputs);
    if (reads && !inputs) return -ENOMEM;
    int status = rebind_inputs(frame, inputs, reads);
    memset(frame->bound_parameters, 0, sizeof frame->bound_parameters);
    if (!status) status = release_locals(frame, inputs, reads);
    for (int i = 0; i < reads; ++i) free(inputs[i].path);
    free(inputs);
    if (status) return status;
    return publish(frame, (Position){.stack = frame->position.stack, .row = 1});
}

static int region_binding(const uint8_t **cursor, const uint8_t *end, Slice *path, Slice *declared) {
    if (end - *cursor < 4) return -EBADMSG;
    uint16_t length = count(*cursor), type_length = count(*cursor + 2);
    const uint8_t *data = *cursor + 4;
    if (!length || !type_length || end - data < length + type_length) return -EBADMSG;
    *path = (Slice){data, length};
    *declared = (Slice){data + length, type_length};
    *cursor = data + length + type_length;
    return 0;
}

typedef struct {
    uint32_t row, count;
    uint64_t locals[];
} SavedFrame;

typedef struct KVLangTrace {
    uint64_t *(*capture)(struct KVLangTrace *, uint32_t, uint32_t, uint32_t, uint32_t);
    SavedFrame **frames;
    uint32_t depth, capacity;
} KVLangTrace;

static uint64_t *capture_frame(KVLangTrace *trace, uint32_t depth, uint32_t row, uint32_t count, uint32_t complete) {
    if (complete && !trace->depth) trace->depth = depth < trace->capacity ? depth + 1 : trace->capacity;
    if (depth >= trace->capacity) return NULL;
    if (!trace->frames) trace->frames = calloc(trace->capacity, sizeof *trace->frames);
    if (!trace->frames) return NULL;
    SavedFrame *saved = trace->frames[depth];
    if (!saved || saved->count != count) {
        free(saved);
        saved = trace->frames[depth] = malloc(sizeof *saved + 2 * (size_t)count * sizeof(uint64_t));
        if (!saved) return NULL;
    }
    *saved = (SavedFrame){row, count};
    return saved->locals;
}

static int restore_locals(Frame *frame, const SavedFrame *saved) {
    for (uint32_t i = 0; i < saved->count; ++i) {
        uint64_t slot = saved->locals[2 * i];
        if (!slot) continue;
        frame->position.row = slot >> 32;
        int column = (uint32_t)slot >> 8;
        uint8_t kind = slot;
        uint64_t value = saved->locals[2 * i + 1];
        if (kind && kind != RWKERNEL_INTEGER_MAP && kind != RWKERNEL_READ_ARRAY && kind != RWKERNEL_UTF32_VIEW) {
            REQUIRE_SUCCESS(write_operand(frame, column, kind, value));
            continue;
        }
        char key[KEY_CAPACITY];
        Slice type;
        Binding binding;
        REQUIRE_SUCCESS(instruction_key(frame, column, key, &type, &binding));
        if (kind == RWKERNEL_UTF32_VIEW) {
            ++i;
            uint64_t length = saved->locals[2 * i];
            if (value) REQUIRE_SUCCESS(store(frame->space, key, "[]char/utf32", (const void *)(uintptr_t)value, length));
        } else if (kind == RWKERNEL_READ_ARRAY) {
            const uint64_t *dimensions = saved->locals + 2 * i + 2;
            i += KVLANG_XVALUE_COMPACT_MAX_AXES / 2;
            if (!value) continue;
            char name[sizeof "[4294967295]int64"];
            snprintf(name, sizeof name, "[%u]int64", (unsigned)value);
            REQUIRE_SUCCESS(store(frame->space, key, name, dimensions, value * sizeof *dimensions));
        } else if (kind == RWKERNEL_INTEGER_MAP) {
            REQUIRE_SUCCESS(binding_key(frame, -1, &binding));
            kvspace_segment_t member = {&value, sizeof value, KVSPACE_INT64, 0};
            uint8_t path[KEY_CAPACITY];
            uint64_t length;
            REQUIRE_SUCCESS(append_member(binding.path, &member, 1, KVSPACE_KEY_SEGMENTS, path, sizeof path, &length));
            REQUIRE_SUCCESS(store(frame->space, key, "*int64", path, length));
        } else {
            REQUIRE_SUCCESS(store(frame->space, key, "char/utf32", &value, 4));
        }
    }
    return 0;
}

static int reject_region(Frame *frame) {
    frame->rejected_entry = frame->position.row;
    return 0;
}

static int run_region(KVLangRuntime *runtime, Frame *frame, const RWKernel *kernel) {
    Slice bindings = kernel->region_bindings;
    uint16_t reads = kernel->read_count, writes = kernel->write_count, recovery = kernel->recovery;
    size_t parameters = reads + writes, slots = parameters + recovery;
    if (slots > (bindings.length - 6) / 6) return -EBADMSG;
    uint32_t exit_row;
    memcpy(&exit_row, bindings.data, 4);
    if (!exit_row)
        return -EBADMSG;
    uint64_t values[slots];
    uint8_t types[slots];
    bool groups = false;
    size_t next_view = 0, views = count_views(kernel->signature, parameters, &groups);
    ArgumentView arguments[views ? views : 1];
    Slice originals[groups ? parameters : 1];
    if (groups) memset(originals, 0, sizeof originals);
    struct { Slice path; const kvspace_anchor_t *anchor; int parameter; } outputs[writes];
    const uint8_t *cursor = bindings.data + 6, *end = bindings.data + bindings.length;
    for (size_t i = 0; i < parameters; ++i) {
        Slice path, declared;
        REQUIRE_SUCCESS(region_binding(&cursor, end, &path, &declared));
        types[i] = kernel->signature[i];
        if (i >= reads && !rwkernel_group_binding(types[i] & ~RWKERNEL_OPTIONAL)) {
            uint8_t binding = types[i] & ~RWKERNEL_OPTIONAL;
            bool array = binding == RWKERNEL_WRITE_ARRAY || binding == RWKERNEL_INPLACE_ARRAY;
            uint8_t scalar_kind = scalar_type(declared);
            if (!array && (!scalar_kind || scalar_kind != (types[i] & ~(RWKERNEL_INPLACE_SCALAR | RWKERNEL_OPTIONAL))))
                return -EBADMSG;
            const kvspace_anchor_t *anchor = &frame->stack;
            kvspace_segment_t member;
            uint64_t segments;
            REQUIRE_SUCCESS(kvspaceKeyDecode(path.data, path.length, NULL, KVSPACE_KEY_BINARY, &member, 1, &segments));
            if (segments != 1 || !member.length || member.directory) return -EBADMSG;
            int32_t parameter = 0;
            if (member.type != KVSPACE_STRING) {
                if (!kvlangParameterColumn(member, &parameter)) return -EBADMSG;
                if (parameter <= 0) return -EINVAL;
                Slot pointer;
                REQUIRE_SUCCESS(lookup_key(frame->space, anchor, path.data, path.length, KVSPACE_KEY_BINARY, &pointer));
                REQUIRE_SUCCESS(pointer_target(pointer, &declared, &path));
                anchor = NULL;
            }
            if (binding == RWKERNEL_WRITE_ARRAY && !parameter) return -EBADMSG;
            if (!path.length) {
                if (!(types[i] & RWKERNEL_OPTIONAL)) return -ENOLINK;
                types[i] = RWKERNEL_UNBOUND;
                values[i] = 0;
            } else if (array || (types[i] & RWKERNEL_INPLACE_SCALAR)) {
                Slot initial;
                int status = lookup_key(frame->space, anchor, path.data, path.length, KVSPACE_KEY_BINARY, &initial);
                if (array && status == -ENOENT) return reject_region(frame);
                if (status == -ENOENT && parameter) {
                    types[i] = RWKERNEL_UNINITIALIZED;
                    values[i] = 0;
                } else {
                    if (status) return status;
                    if (!slot_type_matches(declared, initial.type)) return -EINVAL;
                    if (array) {
                        KVLangArrayBinding *view = &arguments[next_view++].array;
                        REQUIRE_SUCCESS(bind_array(initial, view, false));
                        values[i] = (uintptr_t)view;
                    } else REQUIRE_SUCCESS(scalar(initial, &types[i], &values[i]));
                }
            }
            if (groups && parameter) originals[i] = path;
            outputs[i - reads].parameter = parameter;
            outputs[i - reads].path = path;
            outputs[i - reads].anchor = anchor;
            continue;
        }
        Slot operand;
        REQUIRE_SUCCESS(lookup_key(frame->space, &frame->stack, path.data, path.length, KVSPACE_KEY_BINARY, &operand));
        if (types[i] == RWKERNEL_ISNULLPTR) {
            if (i >= reads || *operand.type.data != '*' || !slot_is(declared, "bool")) return -EBADMSG;
            types[i] = RWKERNEL_BOOL;
            values[i] = !operand.body.length;
            continue;
        }
        const kvspace_anchor_t *anchor = &frame->stack;
        if (*operand.type.data == '*') {
            path = operand.body;
            anchor = NULL;
            if (!path.length) {
                if (!(types[i] & RWKERNEL_OPTIONAL)) return -ENOLINK;
                types[i] = RWKERNEL_UNBOUND;
                values[i] = 0;
                continue;
            }
            if (groups) originals[i] = path;
            int status = operand_slot(frame, NULL, path.data, path.length, KVSPACE_KEY_BINARY, &operand);
            if (status == -ENOENT) return reject_region(frame);
            if (status) return status;
        }
        if (operand.storage == KVSPACE_STORAGE_DEVICE_MEMORY &&
            !rwkernel_measurement(types[i] & ~RWKERNEL_OPTIONAL)) return reject_region(frame);
        if (i < reads) {
            if (kernel->exact_inputs && kernel->exact_inputs[i] && !same_bytes(declared, operand.type))
                return reject_region(frame);
            REQUIRE_SUCCESS(read_view(frame, declared, &operand, PARAMETER_VIEW));
        } else if (!slot_type_matches(declared, operand.type)) return -EINVAL;
        types[i] &= ~RWKERNEL_OPTIONAL;
        if (rwkernel_group_binding(types[i])) {
            if (group_type(declared) != types[i]) return -EINVAL;
            KVLangGroupBinding *mapping = &arguments[next_view++].group;
            REQUIRE_SUCCESS(bind_group(frame->space, anchor, path, types[i], i >= reads, mapping));
            values[i] = (uintptr_t)mapping;
        } else if (rwkernel_measurement(types[i])) {
            if (i >= reads) return -EINVAL;
            int status = measure_input(frame, &operand, types[i], &values[i]);
            if (status == -ENOEXEC) return reject_region(frame);
            if (status) return status;
        } else if (types[i] == RWKERNEL_UTF32_VIEW) {
            if (i >= reads || !slot_string(operand)) return -EINVAL;
            values[i] = (uintptr_t)(operand.body.data - KVSPACE_XVALUE_HEAD_LEN);
        } else if (types[i] == RWKERNEL_READ_ARRAY) {
            KVLangArrayBinding *view = &arguments[next_view++].array;
            REQUIRE_SUCCESS(bind_array(operand, view, false));
            values[i] = (uintptr_t)view;
        } else
            REQUIRE_SUCCESS(read_scalar(frame, operand, &types[i], &values[i]));
    }
    for (size_t i = 0; groups && i < parameters; ++i) {
        if (!originals[i].length || !rwkernel_group_binding(types[i])) continue;
        for (size_t j = i < reads ? reads : 0; j < parameters; ++j)
            if (group_contains(originals[i], originals[j])) return reject_region(frame);
    }
    if (!recovery && cursor != end) return -EBADMSG;
    SavedFrame *locals = NULL;
    KVLangTrace trace = {.capture = capture_frame, .frames = &locals, .capacity = 1};
    KVLangBindings invocation = {frame, NULL, &frame->stack, frame->position.stack, frame->position.row, false, NULL, recovery, &frame->failure, &trace};
    int status = rwkernel_dispatch(runtime, kernel, values, values + reads, 1, types, &invocation);
    if (trace.depth) {
        uint32_t row = frame->position.row;
        int restored = locals ? restore_locals(frame, locals) : -ENOMEM;
        frame->position.row = row;
        free(locals);
        if (restored) return restored;
    }
    if (status == -ESTALE || status == -ENOEXEC) return reject_region(frame);
    if (status < 0) return status;
    if (status > 0) {
        exit_row = status;
        if (exit_row == frame->position.row) frame->rejected_entry = exit_row;
    }
    if (recovery) {
        for (size_t i = parameters; i < slots; ++i) {
            Slice path, declared;
            REQUIRE_SUCCESS(region_binding(&cursor, end, &path, &declared));
            if (!types[i]) continue;
            uint8_t scalar = scalar_type(declared);
            if (!scalar && !slot_is(declared, "char/utf32")) return -EBADMSG;
            if (!kvlangXvalueNewKey(frame->space, path.data, path.length, &frame->stack, KVSPACE_KEY_BINARY,
                                    (const uint8_t *)&values[i], !scalar ? 4 : rwkernel_scalar_bytes(scalar),
                                    scalar ? scalar_names[scalar] : "char/utf32"))
                return -ENOMEM;
        }
        if (cursor != end) return -EBADMSG;
    }
    for (size_t i = reads; i < parameters; ++i) {
        uint8_t binding = kernel->signature[i] & ~RWKERNEL_OPTIONAL;
        if (!types[i] || types[i] >= RWKERNEL_UNINITIALIZED) continue;
        if (rwkernel_group_binding(binding)) {
            if (originals[i].length) REQUIRE_SUCCESS(satisfy_member(frame, originals[i]));
            continue;
        }
        Slice path = outputs[i - reads].path;
        if (!path.length)
            return -ENOENT;
        if (types[i] != RWKERNEL_WRITE_ARRAY)
            REQUIRE_SUCCESS(slot_write(frame->space, path.data, path.length, outputs[i - reads].anchor,
                                       KVSPACE_KEY_BINARY, &values[i], rwkernel_scalar_bytes(types[i]), scalar_names[types[i]]));
        if (outputs[i - reads].parameter)
            REQUIRE_SUCCESS(satisfy_write(frame, outputs[i - reads].parameter));
    }
    return publish(frame, (Position){.stack = frame->position.stack, .row = exit_row});
}

static int jump(const Frame *frame, int column, bool *enter, KVLangBackedge *backedge) {
    *enter = true;
    Slot target;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &target));
    int64_t row;
    if (!slot_is(target.type, "int64") || target.body.length != sizeof row)
        return -EBADMSG;
    memcpy(&row, target.body.data, sizeof row);
    if (row < 1 || row > INT32_MAX)
        return -EBADMSG;
    publish(frame, (Position){.stack = frame->position.stack, .row = row});
    if (!backedge || row > frame->position.row)
        return 0;
    Slot timestamp;
    REQUIRE_SUCCESS(lookup_at(frame->space, &frame->definition, "‥ctime", &timestamp));
    if (!slot_integer(timestamp, &backedge->ctime))
        return -EBADMSG;
    strcpy(backedge->function, frame->function);
    backedge->row = row;
    return KVLANG_BACKEDGE;
}

static int restore_stack(Frame *caller, const KVLangTrace *trace, const char *source, uint16_t reads, uint16_t writes) {
    if (!trace->frames) return -ENOMEM;
    Frame frames[2] = {0};
    for (uint32_t depth = 0; depth < trace->depth; ++depth) {
        const SavedFrame *saved = trace->frames[depth];
        if (!saved) return -ENOMEM;
        char name[KEY_CAPACITY];
        if (depth) {
            Slot operation;
            REQUIRE_SUCCESS(instruction_slot(caller, caller->position.row, 0, &operation));
            if (!slot_is(operation.type, "rwfunc") || operation.body.length <= 5) return -EBADMSG;
            const uint8_t *header = operation.body.data;
            REQUIRE_SUCCESS(type_text((Slice){header + 5, operation.body.length - 5}, name));
            reads = count(header);
            writes = count(header + 2);
            source = name;
        }
        Frame *frame = &frames[caller->position.stack % 2];
        frame->thread = caller->thread;
        frame->program_counter = caller->program_counter;
        frame->library = caller->library;
        locate(frame, caller->space, caller->identifier, (Position){.stack = caller->position.stack + 1, .row = 1});
        REQUIRE_SUCCESS(push_frame(frame, caller, source, NULL, reads, writes));
        REQUIRE_SUCCESS(restore_locals(frame, saved));
        frame->position.row = saved->row;
        caller = frame;
    }
    return publish(caller, caller->position);
}

typedef struct {
    const uint8_t *source;
    uint8_t *destination;
    uint32_t length;
} ValueCopy;

static int bind_copy(Frame *frame, ValueCopy *copy) {
    Slot source, destination;
    REQUIRE_SUCCESS(resolve_operand(frame, -1, &source, NULL, NULL, ORIGINAL_VALUE));
    if (source.storage != KVSPACE_STORAGE_INLINE) return -EXDEV;
    REQUIRE_SUCCESS(check_read(frame, (Slice){(const uint8_t *)"[]bit", 5}, source));
    char output[KEY_CAPACITY], type[KEY_CAPACITY];
    Slice declared;
    Binding binding;
    REQUIRE_SUCCESS(instruction_key(frame, 1, output, &declared, &binding));
    if (declared.length && !slot_type_matches(declared, source.type)) return -EPROTOTYPE;
    const char *suffix = output;
    const kvspace_anchor_t *anchor = binding.path.data ? NULL : frame_anchor(frame, &suffix);
    REQUIRE_SUCCESS(encode_key(&binding, suffix, anchor));
    Slice key = binding.path;
    int status = lookup_key(frame->space, anchor, key.data, key.length, KVSPACE_KEY_BINARY, &destination);
    if (status == KVSPACE_MANAGED) return -EXDEV;
    if (status && status != -ENOENT) return status;
    if (!status) {
        if (destination.storage != KVSPACE_STORAGE_INLINE) return -EXDEV;
        if (!same_bytes(destination.type, source.type)) return -EPROTOTYPE;
        if (destination.body.data == source.body.data) return -EINVAL;
    }
    copy->source = source.body.data;
    copy->length = source.body.length;
    if (!status && destination.body.length == copy->length) {
        copy->destination = (uint8_t *)destination.body.data;
        return 0;
    }
    REQUIRE_SUCCESS(type_text(source.type, type));
    uint8_t *wire = kvlangXvalueNewKey(frame->space, key.data, key.length, anchor, KVSPACE_KEY_BINARY,
                                       NULL, copy->length, type);
    if (!wire) return -ENOMEM;
    copy->destination = wire + KVSPACE_XVALUE_HEAD_LEN;
    return 0;
}

static int execute(KVLangRuntime *runtime, Frame *frame, const RWKernel *kernel, uint64_t *arguments,
                   ArgumentView *views, const uint8_t *implementation, KVLangTrace *trace) {
    const char *target = kernel->name;
    uint16_t reads = kernel->read_count, writes = kernel->write_count;
    bool device = kernel->page && kernel->page->target != &rwkernel_native;
    uint64_t *results = arguments + reads;
    uint8_t *types = (uint8_t *)(results + writes);
    ValueCopy copy;
    bool copying = writes == 1 && kernel->signature[reads] == RWKERNEL_XVALUE;
    bool presence = false;
    if (reads == 2 && (!strcmp(target, "_eq") || !strcmp(target, "_neq"))) {
        Slot right;
        REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, -2, &right));
        presence = !right.body.length && *right.type.data == '*';
    }
    if (copying) {
        REQUIRE_SUCCESS(bind_copy(frame, &copy));
        arguments[0] = copy.source - kvspaceXvalueInProcessAddress(frame->space) - KVSPACE_XVALUE_HEAD_LEN;
        types[0] = RWKERNEL_XVALUE;
    } else if (presence) {
        Slot left;
        int status = resolve_operand(frame, -1, &left, NULL, NULL, ORIGINAL_VALUE);
        if (status && status != -ENOENT)
            return status;
        types[0] = types[1] = RWKERNEL_BOOL;
        arguments[0] = !status;
        arguments[1] = 0;
    } else {
        for (int i = 0; i < reads; ++i) {
            uint8_t expected = kernel->signature[i];
            if (kernel->flags & RWKERNEL_BOUND_FRAME) expected &= ~RWKERNEL_OPTIONAL;
            if (rwkernel_measurement(expected)) {
                Slot input;
                REQUIRE_SUCCESS(resolve_operand(frame, -i - 1, &input, NULL, NULL, ORIGINAL_VALUE));
                if (unbound_argument(input)) {
                    arguments[i] = 0;
                    types[i] = RWKERNEL_UNBOUND;
                    continue;
                }
                Slice declared;
                REQUIRE_SUCCESS(parameter_at(frame, &kernel->parameters, -i - 1, &declared, NULL));
                REQUIRE_SUCCESS(check_read(frame, declared, input));
                REQUIRE_SUCCESS(measure_input(frame, &input, expected, &arguments[i]));
                types[i] = expected;
                continue;
            }
            const kvspace_anchor_t *parameters = (kernel->flags & RWKERNEL_BOUND_FRAME) || rwkernel_read_view(expected)
                                                    ? &kernel->parameters : NULL;
            ArgumentView *view = needs_view(expected) ? views++ : NULL;
            types[i] = expected;
            int status = read_operand(frame, -i - 1, &types[i], &arguments[i], view, parameters, device,
                                      kernel->exact_inputs && kernel->exact_inputs[i]);
            if (status == -EXDEV && (kernel->flags & RWKERNEL_BOUND_FRAME) && !device) return -ENOEXEC;
            if (status) return status;
            if (rwkernel_group_binding(types[i])) REQUIRE_SUCCESS(check_group_outputs(frame, -i - 1, writes));
        }
    }
    memset(types + reads, 0, writes);
    Invocation call = {frame, &kernel->parameters, &views, device ? runtime : NULL};
    KVLangBindings bindings = {&call, bind_output, &frame->stack, frame->position.stack, frame->position.row, frame->suspend,
                               implementation, 0, &frame->failure, trace};
    int status = rwkernel_dispatch(runtime, kernel, arguments, results, 1, types, &bindings);
    if (kernel->page && status == -ENOENT && !frame->failure.function) return -ENOEXEC;
    if (copying) {
        if (status) return status;
        if (types[1] != RWKERNEL_XVALUE || results[0] != arguments[0]) return -EINVAL;
        memcpy(copy.destination, copy.source, copy.length);
    } else {
        for (int i = 0; i < writes; ++i)
            if (types[reads + i] && types[reads + i] < RWKERNEL_UNINITIALIZED)
                REQUIRE_SUCCESS(write_operand(frame, i + 1, types[reads + i], results[i]));
    }
    if (status)
        return status;
    if (frame->requires_artifact) return return_frame(frame);
    return publish(frame, (Position){.stack = frame->position.stack, .row = frame->position.row + 1});
}

static int invoke(KVLangRuntime *runtime, Frame *frame, const RWKernel *kernel, const uint8_t *implementation) {
    size_t slots = kernel->read_count + kernel->write_count;
    size_t count = count_views(kernel->signature, slots, NULL);
    uint64_t local_arguments[8];
    ArgumentView local_views[2];
    size_t bytes = slots * (sizeof(uint64_t) + 1);
    ArgumentView *views = count <= 2 && bytes <= sizeof local_arguments ? local_views : malloc(count * sizeof *views + bytes);
    if (!views) return -ENOMEM;
    uint64_t *arguments = views == local_views ? local_arguments : (uint64_t *)(views + count);
    KVLangTrace trace = {.capture = capture_frame, .capacity = RWKERNEL_MAXIMUM_DEPTH - frame->position.stack};
    int status = execute(runtime, frame, kernel, arguments, views, implementation, kernel->page ? &trace : NULL);
    if (views != local_views) free(views);
    int restored = trace.depth ? restore_stack(frame, &trace, kernel->sources->name, kernel->read_count, kernel->write_count) : 0;
    if (trace.frames) {
        for (uint32_t i = 0; i < trace.capacity; ++i) free(trace.frames[i]);
        free(trace.frames);
    }
    return restored ? restored : status;
}

static int host_destination(void *space, const kvspace_anchor_t *anchor, Slice path, Slice type) {
    if (type.length < 2 || type.data[0] != '[') return 0;
    Slot existing;
    int status = lookup_key(space, anchor, path.data, path.length, KVSPACE_KEY_BINARY, &existing);
    if (status == KVSPACE_MANAGED) return -EXDEV;
    if (status) return status == -ENOENT ? 0 : status;
    return existing.storage == KVSPACE_STORAGE_INLINE ? 0 : -EXDEV;
}

static int execute_slots(KVLangRuntime *runtime, Frame *frame, const SlotKernel *kernel, Slot *inputs, unsigned reads) {
    char source[KEY_CAPACITY], output[KEY_CAPACITY], type[KEY_CAPACITY];
    Binding input = {0}, result = {0};
    bool metadata = kernel->execute == rwkernel_xvalue_langtype || kernel->execute == rwkernel_xvalue_bodylen;
    for (unsigned index = 0; index < reads; ++index) {
        REQUIRE_SUCCESS(resolve_operand(frame, -(int)index - 1, &inputs[index], index ? NULL : source,
                                        index ? NULL : &input, metadata ? ORIGINAL_VALUE : PARAMETER_VIEW));
        if (!metadata && kernel->execute != rwkernel_cuda_d2h && inputs[index].storage != KVSPACE_STORAGE_INLINE)
            return -EXDEV;
    }
    if (reads && indexed_map(inputs[0].type)) REQUIRE_SUCCESS(encode_key(&input, source, NULL));
    const kvspace_anchor_t *anchor = NULL;
    if (kernel->writes) {
        Slice declared;
        REQUIRE_SUCCESS(instruction_key(frame, 1, output, &declared, &result));
        REQUIRE_SUCCESS(type_text(declared, type));
        const char *suffix = output;
        bool device = kernel->execute == rwkernel_cuda_h2d;
        if (!result.path.data && !device) anchor = frame_anchor(frame, &suffix);
        REQUIRE_SUCCESS(encode_key(&result, suffix, anchor));
        if (!device) REQUIRE_SUCCESS(host_destination(frame->space, anchor, result.path, declared));
    }
    RWKernelCall call = {frame->space, input.path, result.path, kernel->writes ? type : NULL, inputs, reads, anchor, &frame->library, runtime,
                         frame->identifier, frame->position.stack, frame->directory, frame, storage_bytes};
    REQUIRE_SUCCESS(kernel->execute(&call));
    return publish(frame, (Position){.stack = frame->position.stack, .row = frame->position.row + 1});
}

static int invoke_slots(KVLangRuntime *runtime, Frame *frame, const char *target,
                        unsigned reads, unsigned writes, const uint8_t *implementation) {
    Slot local[4];
    for (size_t i = 0; i < sizeof slot_kernels / sizeof *slot_kernels; ++i) {
        const SlotKernel *kernel = &slot_kernels[i];
        if (strcmp(kernel->name, target)) continue;
        if (writes != kernel->writes) return -EINVAL;
        REQUIRE_SUCCESS(match_implementation(implementation, kernel->digest));
        Slot *inputs = reads <= sizeof local / sizeof *local ? local : malloc(reads * sizeof *inputs);
        if (!inputs) return -ENOMEM;
        int status = execute_slots(runtime, frame, kernel, inputs, reads);
        if (inputs != local) free(inputs);
        return status;
    }
    return -ENOENT;
}

static int step(KVLangRuntime *runtime, Frame *frame, bool compiled, bool *enter, KVLangBackedge *backedge) {
    if (frame->memory) frame->memory->cursor = &frame->memory->snapshots;
    if (frame->requires_artifact) {
        if (frame->position.row != 1) return -ESTALE;
        FunctionSignature declaration;
        REQUIRE_SUCCESS(signature(frame, &declaration));
        char name[ARTIFACT_CAPACITY];
        artifact_name(name, frame->function);
        RWKernelRequest request = {.name = name, .owner = frame->function, .library = &frame->library};
        const RWKernel *kernel;
        int status = rwkernel_acquire(runtime, request, &kernel);
        if (status) return status == -ENOENT ? KVLANG_MISSING_ARTIFACT : status;
        status = kernel->read_count == declaration.reads && kernel->write_count == declaration.writes
                     ? invoke(runtime, frame, kernel, NULL) : -ENOEXEC;
        return rwkernel_release(runtime, status);
    }
    if (compiled && *enter && frame->position.row != frame->rejected_entry) {
        *enter = false;
        char key[ARTIFACT_CAPACITY + 20];
        snprintf(key, sizeof key, "%s/.region/%u", frame->function, frame->position.row);
        RWKernelRequest request = {.name = key, .owner = frame->function, .library = &frame->library};
        const RWKernel *kernel;
        int status = rwkernel_acquire(runtime, request, &kernel);
        if (!status) {
            status = run_region(runtime, frame, kernel);
            *enter = frame->rejected_entry != frame->position.row;
            return rwkernel_release(runtime, status);
        }
        if (status != -ENOENT && status != -ESTALE && status != -ENOEXEC) return status;
    }
    Slot operation;
    uint16_t reads;
    REQUIRE_SUCCESS(current_operation(frame, &operation, &reads));
    bool function = slot_is(operation.type, "rwfunc");
    if (!function && !slot_is(operation.type, "rwkernel"))
        return -EBADMSG;
    const uint8_t *header = operation.body.data;
    uint16_t writes = count(header + 2);
    Slice name = {header + 5, operation.body.length - 5};
    if (!function && slot_is(name, "xvalue/_setlangtype")) {
        if (reads || writes != 1) return -EBADMSG;
        REQUIRE_SUCCESS(set_local_langtype(frame));
        return publish(frame, (Position){.stack = frame->position.stack, .row = frame->position.row + 1});
    }
    if (!function && slot_is(name, "vthread/_abskey")) {
        if (reads != 1 || writes != 1) return -EBADMSG;
        REQUIRE_SUCCESS(absolute_stack_key(frame));
        return publish(frame, (Position){.stack = frame->position.stack, .row = frame->position.row + 1});
    }
    if (!function && slot_is(name, "_isnullptr")) {
        if (reads != 1 || writes != 1) return -EBADMSG;
        Slot operand, binding;
        REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, -1, &operand));
        int32_t parameter;
        if (!slot_is(operand.type, "rwkernel") || operand.body.length != 5 ||
            !kvlangSlotColumn(operand.body.data, operand.body.length, &parameter))
            return -EBADMSG;
        REQUIRE_SUCCESS(read_coordinate(frame, &frame->stack, 0, parameter, &binding));
        REQUIRE_SUCCESS(write_operand(frame, 1, RWKERNEL_BOOL, !binding.body.length));
        return publish(frame, (Position){.stack = frame->position.stack, .row = frame->position.row + 1});
    }
    if (!function && slot_is(name, "_return")) {
        return reads || writes ? -EBADMSG : return_frame(frame);
    }
    if (!function && slot_is(name, "_goto"))
        return reads != 1 || writes ? -EBADMSG : jump(frame, -1, enter, backedge);
    if (!function && slot_is(name, "_branch")) {
        if (reads != 3 || writes)
            return -EBADMSG;
        uint64_t condition;
        uint8_t type;
        REQUIRE_SUCCESS(read_operand(frame, -1, &type, &condition, NULL, NULL, false, false));
        if (type != RWKERNEL_BOOL)
            return -EBADMSG;
        return jump(frame, condition ? -2 : -3, enter, backedge);
    }
    if ((header[4] & INDIRECT_BINDINGS) && writes && reads + writes > 1)
        REQUIRE_SUCCESS(distinct_bindings(frame, reads, writes));
    char target[KEY_CAPACITY];
    if (name.length >= sizeof target)
        return -ENAMETOOLONG;
    memcpy(target, name.data, name.length);
    target[name.length] = 0;
    const uint8_t *implementation = NULL;
    if (!function) {
        char binding[RWKERNEL_BINDING_CAPACITY];
        uint64_t offset;
        int status = rwkernel_implementation(frame->space, &frame->library, target, rwkernel_native.language,
                                              rwkernel_native.architecture, binding, &offset);
        if (status && status != -ENOENT) return status;
        if (!status) {
            const uint8_t *wire = kvspaceXvalueInProcessAddress(frame->space) + offset;
            implementation = wire + KVSPACE_XVALUE_HEAD_LEN;
            Slice kind = {implementation, ((const kvspaceXvalueHead *)wire)->bodylen};
            if (!slot_is(kind, "compute")) {
                char selected[KEY_CAPACITY + sizeof "/.isa"];
                int length = snprintf(selected, sizeof selected, "%s/.isa", target);
                status = kvspaceResolveOffset(frame->space, selected, length, &frame->library, KVSPACE_TEXT_STRICT, &offset);
                if (status == -ENOENT) {
                    if (slot_is(kind, "host")) return KVLANG_HOST;
                    if (!slot_is(kind, "slot")) return -ENOEXEC;
                    *enter = true;
                    return invoke_slots(runtime, frame, target, reads, writes, implementation);
                }
                if (status) return status;
            }
        }
    }
    if (compiled || !function) {
        char artifact[ARTIFACT_CAPACITY];
        if (function) artifact_name(artifact, target);
        RWKernelRequest request = {.name = function ? artifact : target, .owner = function ? target : NULL, .library = &frame->library};
        const RWKernel *kernel;
        int status = rwkernel_acquire(runtime, request, &kernel);
        if (!status) {
            bool recursive = kernel->flags & RWKERNEL_RECURSIVE;
            if (kernel->read_count != reads || kernel->write_count != writes)
                status = kernel->page ? -ENOEXEC : -EINVAL;
            else
                status = invoke(runtime, frame, kernel, implementation);
            rwkernel_release(runtime, status);
            if (!function) return status;
            if (status == -EOVERFLOW && recursive)
                frame->interpret_remaining = true;
            else if (status != -ESTALE && status != -ENOEXEC)
                return status;
        } else if (!function || (status != -ENOENT && status != -ENOEXEC && status != -ESTALE)) {
            return status;
        }
    }
    if (!compiled && self_tail(runtime, frame, name)) {
        REQUIRE_SUCCESS(unmap_devices(runtime->device_memory));
        return reuse_frame(frame, reads);
    }
    Frame child = {.thread = frame->thread, .library = frame->library, .memory = frame->memory};
    locate(&child, frame->space, frame->identifier, (Position){.stack = frame->position.stack + 1, .row = 1});
    REQUIRE_SUCCESS(push_frame(&child, frame, target, NULL, reads, writes));
    return publish(frame, child.position);
}

int destroyvthread(KVLangRuntime *runtime, uint64_t identifier) {
    REQUIRE_SUCCESS(unmap_devices(runtime->device_memory));
    kvspace_segment_t path[] = {{"vthread", 7, KVSPACE_STRING, 1}, {&identifier, sizeof identifier, KVSPACE_UINT64, 1}};
    return kvspaceDeleteTree(runtime->kvspace, path, 2, NULL, KVSPACE_KEY_SEGMENTS);
}

static int initialize(KVLangRuntime *runtime, uint64_t identifier, const char *function,
                      EntryArguments *arguments, uint16_t read_count, uint16_t write_count) {
    void *space = runtime->kvspace;
    kvspace_segment_t path[] = {{"vthread", 7, KVSPACE_STRING, 1}, {&identifier, sizeof identifier, KVSPACE_UINT64, 1}};
    REQUIRE_SUCCESS(kvspaceMakeIndex(space, path, 2, NULL, KVSPACE_KEY_SEGMENTS));
    Frame root = {.memory = runtime->device_memory};
    REQUIRE_SUCCESS(vthreadanchor(space, identifier, &root.thread));
    REQUIRE_SUCCESS(kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_STRICT, &root.library));
    locate(&root, space, identifier, (Position){.stack = 1, .row = 1});
    if (root.memory) root.memory->cursor = &root.memory->snapshots;
    REQUIRE_SUCCESS(push_frame(&root, NULL, function, arguments, read_count, write_count));
    if (!kvlangXvalueNewAt(space, "‥pc", &root.thread, (const uint8_t *)&root.position, sizeof root.position, position_type))
        return -ENOMEM;
    return thread_status(space, identifier, "running");
}

static int create_thread(KVLangRuntime *runtime, const char *function, EntryArguments *arguments,
                         uint16_t read_count, uint16_t write_count, uint64_t *identifier) {
    if (!identifier) return -EINVAL;
    Slot sequence;
    REQUIRE_SUCCESS(lookup(runtime->kvspace, "/vthread/‥nextvid", &sequence));
    if (!slot_is(sequence.type, "uint64") || sequence.body.length != sizeof(uint64_t))
        return -EBADMSG;
    uint64_t *counter = (uint64_t *)sequence.body.data;
    uint64_t next = __atomic_load_n(counter, __ATOMIC_RELAXED);
    do {
        if (!next) return -EOVERFLOW;
    } while (!__atomic_compare_exchange_n(counter, &next, next + 1, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    int status = initialize(runtime, next, function, arguments, read_count, write_count);
    if (status)
        destroyvthread(runtime, next);
    else
        *identifier = next;
    return status;
}

int createvthread(KVLangRuntime *runtime, const char *function, const uint64_t *reads,
                  uint16_t read_count, uint16_t write_count, uint64_t *identifier) {
    if (read_count && !reads) return -EINVAL;
    EntryArguments arguments = {.scalars = reads};
    return create_thread(runtime, function, &arguments, read_count, write_count, identifier);
}

int createvthreadwithbinder(KVLangRuntime *runtime, const char *function, KVLangEntryBinder bind,
                            void *context, uint64_t *identifier) {
    if (!bind) return -EINVAL;
    EntryArguments arguments = {.bound = true, .bind = bind, .context = context};
    return create_thread(runtime, function, &arguments, 0, 0, identifier);
}

int createvthreadbound(KVLangRuntime *runtime, const char *function, const Slice *reads, uint16_t read_count,
                       const Slice *writes, uint16_t write_count, uint64_t *identifier) {
    if ((read_count && !reads) || (write_count && !writes)) return -EINVAL;
    for (int index = -read_count; index < write_count; ++index) {
        Slice key = index < 0 ? reads[-index - 1] : writes[index];
        if (!key.length) continue;
        if (!key.data || key.length > KEY_CAPACITY) return -EINVAL;
        if (index < 0) continue;
        for (int other = -read_count; other < index; ++other) {
            Slice previous = other < 0 ? reads[-other - 1] : writes[other];
            if (same_bytes(key, previous)) return -EINVAL;
        }
    }
    EntryArguments arguments = {.bound = true, .reads = {reads, read_count, 0}, .writes = {writes, write_count, 0}};
    return create_thread(runtime, function, &arguments, read_count, write_count, identifier);
}

static int current_frame(KVLangRuntime *runtime, uint64_t identifier, const char *state, Frame *frame) {
    Slot status;
    frame->memory = runtime->device_memory;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &frame->thread));
    REQUIRE_SUCCESS(lookup_at(runtime->kvspace, &frame->thread, "‥status", &status));
    if (!slot_is(status.body, state)) {
        if (strcmp(state, "running")) return -EINVAL;
        if (slot_is(status.body, "host")) return KVLANG_HOST;
        if (!slot_is(status.body, "paused")) return -EINVAL;
        REQUIRE_SUCCESS(thread_status(runtime->kvspace, identifier, "running"));
    }
    REQUIRE_SUCCESS(bind_position(runtime->kvspace, &frame->thread, "‥pc", &frame->program_counter));
    REQUIRE_SUCCESS(kvspaceAnchorOf(runtime->kvspace, "/lib/", 5, NULL, KVSPACE_TEXT_STRICT, &frame->library));
    return open_frame(frame, runtime->kvspace, identifier, read_position(frame->program_counter));
}

static int format_location(char *key, const char *function, int32_t coordinate) {
    int length = coordinate < 0 ? snprintf(key, KEY_CAPACITY, "/lib/%s/.param/[0,%d]", function, -coordinate)
                                : snprintf(key, KEY_CAPACITY, "/lib/%s/.text/[%d,0]", function, coordinate);
    return length < KEY_CAPACITY ? 0 : -ENAMETOOLONG;
}

int vthreaderrorlocation(KVLangRuntime *runtime, uint64_t identifier, char key[4096]) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    Slot failure;
    REQUIRE_SUCCESS(lookup_at(runtime->kvspace, &thread, "‥error", &failure));
    const uint8_t *wire = failure.body.data - KVSPACE_XVALUE_HEAD_LEN, *location;
    uint64_t size = kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)wire);
    uint16_t length;
    REQUIRE_SUCCESS(kvspaceXvalueGetAttr(wire, size, ERROR_LOCATION, &location, &length));
    return type_text((Slice){location, length}, key);
}

static int record_step(const Frame *frame, int status) {
    if (status < 0) {
        char key[96], location[KEY_CAPACITY];
        KVLangFailure failure = frame->failure;
        if (!failure.function)
            failure = (KVLangFailure){frame->function, (int32_t)frame->position.row};
        REQUIRE_SUCCESS(format_location(location, failure.function, failure.coordinate));
        snprintf(key, sizeof key, "/vthread/@uint64:%llu/‥error", (unsigned long long)frame->identifier);
        uint16_t size = strlen(location);
        static const uint8_t type[] = "int32";
        uint8_t *wire = kvlangxvalueNew(frame->space, key, sizeof status, 6 + sizeof type - 1 + size);
        if (!wire) return -ENOMEM;
        memcpy(wire + KVSPACE_XVALUE_HEAD_LEN, &status, sizeof status);
        uint64_t length;
        REQUIRE_SUCCESS(store_attributes(wire, type, ERROR_LOCATION, (const uint8_t *)location, size, &length));
        REQUIRE_SUCCESS(thread_status(frame->space, frame->identifier, "error"));
    } else if (status == KVLANG_DONE) {
        REQUIRE_SUCCESS(thread_status(frame->space, frame->identifier, "done"));
    } else if (status == KVLANG_HOST) {
        REQUIRE_SUCCESS(thread_status(frame->space, frame->identifier, "host"));
    } else if (status == KVLANG_SUSPENDED) {
        REQUIRE_SUCCESS(thread_status(frame->space, frame->identifier, "paused"));
    }
    return status;
}

int interruptvthread(KVLangRuntime *runtime, uint64_t identifier, int status) {
    if (status >= 0 && status != KVLANG_SUSPENDED) return -EINVAL;
    Frame frame = {0};
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "running", &frame));
    return record_step(&frame, status);
}

static int advance(KVLangRuntime *runtime, uint64_t identifier, bool compiled, bool suspend, KVLangBackedge *backedge) {
    Frame frame = {0};
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "running", &frame));
    bool enter = true;
    for (;;) {
        frame.suspend = suspend;
        int status = step(runtime, &frame, compiled && !frame.interpret_remaining, &enter, backedge);
        if (status)
            return record_step(&frame, status);
        Position next = read_position(frame.program_counter);
        if (next.stack != frame.position.stack) {
            enter = true;
            REQUIRE_SUCCESS(open_frame(&frame, frame.space, identifier, next));
        } else
            frame.position = next;
    }
}

int stepvthread(KVLangRuntime *runtime, uint64_t identifier) {
    Frame frame;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "running", &frame));
    return record_step(&frame, step(runtime, &frame, false, &(bool){false}, NULL));
}

int runvthread(KVLangRuntime *runtime, uint64_t identifier) {
    return advance(runtime, identifier, true, false, NULL);
}

int runvthreaduntilcall(KVLangRuntime *runtime, uint64_t identifier) {
    return advance(runtime, identifier, true, true, NULL);
}

int compilevthreadloop(const KVLangV9Compiler *compiler, const KVLangBackedge *backedge) {
    if (!backedge->row || !backedge->ctime) return -EINVAL;
    char path[sizeof backedge->function + 5];
    snprintf(path, sizeof path, "/lib/%s", backedge->function);
    int status = kvlangV9Compile(compiler, path, backedge->row, backedge->ctime);
    return status == -ENOTSUP ? 0 : status;
}

int runvthreaduntilbackedge(KVLangRuntime *runtime, uint64_t identifier, KVLangBackedge *backedge) {
    return advance(runtime, identifier, true, false, backedge);
}

struct KVLangHostRequest {
    Frame frame;
    kvspace_anchor_t parameters;
    uint16_t reads, writes;
    int first_column;
};

int bindhostcall(KVLangRuntime *runtime, uint64_t identifier, KVLangHostBinder bind, void *context) {
    KVLangHostRequest request;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "host", &request.frame));
    Slot operation;
    REQUIRE_SUCCESS(current_operation(&request.frame, &operation, &request.reads));
    request.writes = count(operation.body.data + 2);
    Slice name = {operation.body.data + 5, operation.body.length - 5};
    Frame *frame = &request.frame;
    Slot declaration;
    REQUIRE_SUCCESS(lookup_key(frame->space, &frame->library, name.data, name.length, KVSPACE_TEXT_STRICT, &declaration));
    if (declaration.body.length < 5) return -EBADMSG;
    request.first_column = -(int)count(declaration.body.data);
    if (!(declaration.body.data[4] & 1) && request.reads != -request.first_column) return -EINVAL;
    if (request.writes != count(declaration.body.data + 2)) return -EINVAL;
    static const char suffix[] = "/.param/";
    char directory[KEY_CAPACITY];
    if (name.length > sizeof directory - sizeof suffix) return -ENAMETOOLONG;
    memcpy(directory, name.data, name.length);
    memcpy(directory + name.length, suffix, sizeof suffix);
    REQUIRE_SUCCESS(kvspaceAnchorOf(frame->space, directory, name.length + sizeof suffix - 1,
                                   &frame->library, KVSPACE_TEXT_STRICT, &request.parameters));
    return bind(context, &request, name, request.reads, request.writes);
}

int bindhostoperand(KVLangHostRequest *request, int column, KVLangSlot *operand, Binding *binding) {
    if (!binding || !column || column < -(int)request->reads || column > request->writes) return -EINVAL;
    Frame *frame = &request->frame;
    binding->path = (Slice){0};
    char key[KEY_CAPACITY];
    Slot argument;
    REQUIRE_SUCCESS(instruction_slot(frame, frame->position.row, column, &argument));
    uint8_t flags;
    Slice declared, fixed;
    Slot parameter;
    int position = column < request->first_column ? request->first_column : column;
    REQUIRE_SUCCESS(read_coordinate(frame, &request->parameters, 0, position, &parameter));
    REQUIRE_SUCCESS(parameter_declaration(parameter, &declared, &flags, &fixed));
    if (unbound_argument(argument)) {
        if (!(flags & KVLANG_PARAMETER_OPTIONAL)) return -EINVAL;
        *operand = (Slot){0};
        return 0;
    }
    if (column < 0) {
        bool original = slot_is(declared, "[]bit");
        *operand = argument;
        REQUIRE_SUCCESS(resolve_argument(frame, column, operand, key, binding, original ? ORIGINAL_VALUE : PARAMETER_VIEW));
        if (operand->storage != KVSPACE_STORAGE_INLINE) return -EXDEV;
        if (original) REQUIRE_SUCCESS(check_read(frame, declared, *operand));
    } else {
        REQUIRE_SUCCESS(operand_key(frame, flags & KVLANG_PARAMETER_CONDITIONAL_WRITE ? BIND_OUTPUT : WRITE_OPERAND, argument, key, &operand->type, binding));
    }
    REQUIRE_SUCCESS(encode_key(binding, key, NULL));
    if (fixed.length) REQUIRE_SUCCESS(match_fixed_path(fixed, binding->path));
    return column > 0 ? host_destination(frame->space, NULL, binding->path, operand->type) : 0;
}

int completehostcall(KVLangRuntime *runtime, uint64_t identifier, int status) {
    Frame frame;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "host", &frame));
    if (status)
        return record_step(&frame, status);
    ++frame.position.row;
    publish(&frame, frame.position);
    return thread_status(runtime->kvspace, identifier, "running");
}

int readvthreadresults(KVLangRuntime *runtime, uint64_t identifier, uint64_t *writes, uint16_t write_count) {
    if (write_count && !writes)
        return -EINVAL;
    Frame root;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "done", &root));
    FunctionSignature declaration;
    REQUIRE_SUCCESS(signature(&root, &declaration));
    if (declaration.writes != write_count)
        return -EINVAL;
    return read_results(&root, writes, write_count, false);
}

static int interpret(KVLangRuntime *runtime, uint64_t identifier, uint64_t *writes, uint16_t count) {
    Frame frame;
    if (count) REQUIRE_SUCCESS(current_frame(runtime, identifier, "running", &frame));
    for (int column = 1; column <= count; ++column) {
        Slice declared;
        uint8_t flags;
        REQUIRE_SUCCESS(parameter_at(&frame, &frame.parameters, column, &declared, &flags));
        if (!(flags & KVLANG_PARAMETER_READ_WRITE)) continue;
        uint8_t type = scalar_type(declared);
        if (!type) return -ENOTSUP;
        REQUIRE_SUCCESS(store_scalar_argument(&frame, column, type, writes[column - 1]));
    }
    int status = advance(runtime, identifier, false, false, NULL);
    if (count) REQUIRE_SUCCESS(read_results(&frame, writes, count, status != KVLANG_DONE));
    if (status == KVLANG_HOST || status == KVLANG_DEVICE) return -ENOTSUP;
    return status == KVLANG_DONE ? 0 : status;
}

int interpretrwfunc(KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count) {
    if (write_count && !writes)
        return -EINVAL;
    uint64_t identifier;
    REQUIRE_SUCCESS(createvthread(runtime, function, reads, read_count, write_count, &identifier));
    int status = interpret(runtime, identifier, writes, write_count);
    int cleanup = destroyvthread(runtime, identifier);
    return status ? status : cleanup;
}
