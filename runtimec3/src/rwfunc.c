#include "kvlang_runtime.h"
#include "rwkernel_argument.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef struct {
    const uint8_t *data;
    size_t length;
} Slice;

typedef struct {
    Slice type;
    Slice body;
} Slot;

typedef struct {
    uint64_t value;
    uint64_t assigned;
} Result;

enum { MAXIMUM_STACK_DEPTH = 256 };

typedef struct Frame {
    KVLangRuntime *runtime;
    struct Frame *caller;
    unsigned depth;
    unsigned row;
    const char *function;
    uint64_t *reads;
    uint16_t read_count;
    uint16_t write_count;
    char key[96];
    unsigned long long stack;
    Result *results;
    uint64_t *values;
    size_t local_count;
    Slice tail_rows;
    uint64_t *arguments;
    uint8_t *argument_types;
    uint8_t *types;
    size_t capacity;
    Slice locals[];
} Frame;

static bool equals(Slice slice, const char *text) {
    return slice.length == strlen(text) && !memcmp(slice.data, text, slice.length);
}

static int slot(const Frame *frame, const char *section, unsigned row, int column, Slot *out) {
    char key[4096];
    int length = snprintf(key, sizeof key, "/lib/%s/%s/[%u,%d]", frame->function, section, row, column);
    if (length < 0 || (size_t)length >= sizeof key)
        return -ENAMETOOLONG;
    void *space = frame->runtime->kvspace;
    uint64_t offset;
    int status = kvspaceResolveOffset(space, key, NULL, &offset);
    if (status)
        return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    out->type.length = kvlangXvalueAttrLangtype(wire, &out->type.data);
    out->body = (Slice){wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen};
    return out->type.length ? 0 : -EBADMSG;
}

static uint16_t count(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | (bytes[1] << 8));
}

static uint8_t scalar_type(Slice type) {
    if (equals(type, "int64"))
        return RWKERNEL_INT64;
    if (equals(type, "bool"))
        return RWKERNEL_BOOL;
    if (equals(type, "float64"))
        return RWKERNEL_FLOAT64;
    return 0;
}

static int signature(const Frame *frame) {
    Slot anchor;
    int status = slot(frame, ".text", 0, 0, &anchor);
    if (status)
        return status;
    const uint8_t *header = anchor.body.data;
    if (!equals(anchor.type, "rwfunc") || anchor.body.length != 5)
        return -EBADMSG;
    if (header[4])
        return -ENOTSUP;
    if (count(header) != frame->read_count || count(header + 2) != frame->write_count)
        return -EINVAL;
    for (int column = -frame->read_count; column <= frame->write_count; ++column) {
        if (column == 0)
            continue;
        Slot parameter;
        status = slot(frame, ".param", 0, column, &parameter);
        if (status)
            return status;
        uint8_t type = scalar_type(parameter.body);
        if (!equals(parameter.type, "def langtype") || !type)
            return -ENOTSUP;
        int index = column < 0 ? -column - 1 : frame->read_count + column - 1;
        frame->types[index] = type;
        if (column < 0 && frame->caller && type != frame->caller->argument_types[index])
            return -EINVAL;
        if (column < 0 && type == RWKERNEL_BOOL && frame->reads[index] > 1)
            return -EINVAL;
    }
    return 0;
}

static int reference(Slot operand, Slice *name, Slice *type) {
    if (!equals(operand.type, "rwkernel") || operand.body.length <= 5 ||
        memcmp(operand.body.data, (uint8_t[5]){0}, 5))
        return -EBADMSG;
    const uint8_t *start = operand.body.data + 5;
    const uint8_t *end = operand.body.data + operand.body.length;
    const uint8_t *separator = memchr(start, 0, end - start);
    *type = separator ? (Slice){separator + 1, end - separator - 1} : (Slice){0};
    if (type->length && !scalar_type(*type))
        return -ENOTSUP;
    *name = (Slice){start, (separator ? separator : end) - start};
    return name->length ? 0 : -EBADMSG;
}

static size_t local(const Frame *frame, Slice name) {
    for (size_t i = 0; i < frame->local_count; ++i) {
        Slice slot = frame->locals[i];
        if (name.length == slot.length && !memcmp(name.data, slot.data, name.length))
            return i;
    }
    return frame->local_count;
}

static int parameter_index(Slice name, bool input, uint16_t limit) {
    size_t first = input ? 5 : 4;
    if (name.length < first + 2 || memcmp(name.data, input ? "*[0,-" : "*[0,", first) ||
        name.data[name.length - 1] != ']')
        return -ENOTSUP;
    unsigned position = 0;
    for (size_t index = first; index < name.length - 1; ++index) {
        unsigned digit = name.data[index] - '0';
        if (digit > 9 || position * 10 + digit > limit)
            return -EBADMSG;
        position = position * 10 + digit;
    }
    return position ? (int)position - 1 : -EBADMSG;
}

static int read_operand(const Frame *frame, int column, uint8_t *actual, uint64_t *value) {
    Slot operand;
    int status = slot(frame, ".text", frame->row, column, &operand);
    if (status)
        return status;
    Slice type = operand.type;
    *actual = scalar_type(type);
    if (equals(type, "bool") && operand.body.length == 1) {
        *value = operand.body.data[0];
        if (*value > 1)
            return -EBADMSG;
    } else if ((equals(type, "int64") || equals(type, "float64")) && operand.body.length == sizeof *value) {
        memcpy(value, operand.body.data, sizeof *value);
    } else {
        Slice name;
        status = reference(operand, &name, &type);
        if (status)
            return status;
        if (*name.data == '*') {
            int index = parameter_index(name, true, frame->read_count);
            if (index < 0)
                return index;
            *actual = frame->types[index];
            *value = frame->reads[index];
        } else {
            size_t index = local(frame, name);
            if (index == frame->local_count)
                return -ENOENT;
            *actual = frame->types[frame->read_count + frame->write_count + index];
            *value = frame->values[index];
        }
    }
    return type.length && scalar_type(type) != *actual ? -EINVAL : 0;
}

static int write_operand(Frame *frame, int column, uint8_t actual, uint64_t value) {
    Slot operand;
    int status = slot(frame, ".text", frame->row, column, &operand);
    if (status)
        return status;
    Slice name, type;
    status = reference(operand, &name, &type);
    if (status)
        return status;
    if (type.length && scalar_type(type) != actual)
        return -EINVAL;
    if (equals(name, "_"))
        return 0;
    if (*name.data == '*') {
        int index = parameter_index(name, false, frame->write_count);
        if (index < 0)
            return index;
        if (frame->types[frame->read_count + index] != actual)
            return -EINVAL;
        frame->results[index] = (Result){value, true};
        return 0;
    }
    if (memchr(name.data, '/', name.length) || memchr(name.data, '*', name.length))
        return -ENOTSUP;
    size_t index = local(frame, name);
    if (index == frame->local_count)
        frame->locals[frame->local_count++] = name;
    frame->types[frame->read_count + frame->write_count + index] = actual;
    frame->values[index] = value;
    return 0;
}

static int push_frame(Frame **current, KVLangRuntime *runtime, const char *function,
                      const uint64_t *reads, uint16_t read_count, uint16_t write_count) {
    if (!*function || *function == '/')
        return -EINVAL;
    unsigned depth = *current ? (*current)->depth + 1 : 1;
    if (depth > MAXIMUM_STACK_DEPTH)
        return -EOVERFLOW;
    char path[4096];
    if (snprintf(path, sizeof path, "/lib/%s/.text/", function) >= (int)sizeof path)
        return -ENAMETOOLONG;
    int64_t slots;
    uint32_t longest;
    int status = kvspaceListlen(runtime->kvspace, path, &slots, &longest);
    if (status)
        return status;
    Frame *frame = calloc(1, sizeof *frame + slots * sizeof(Slice) + read_count + write_count + slots);
    if (!frame)
        return -ENOMEM;
    static unsigned long long next_stack;
    frame->stack = *current ? (*current)->stack : __atomic_add_fetch(&next_stack, 1, __ATOMIC_RELAXED);
    snprintf(frame->key, sizeof frame->key, "/vthread/stack/[%ld,%llu,%u]", (long)getpid(), frame->stack, depth);
    size_t words = read_count + 2 * write_count + slots;
    char type[64];
    snprintf(type, sizeof type, "[%zu]uint64", words);
    uint8_t *wire = kvlangXvalueHeadReserve(runtime->kvspace, frame->key, words * sizeof(uint64_t), type);
    if (!wire) {
        free(frame);
        return -ENOMEM;
    }
    frame->types = (uint8_t *)(frame->locals + slots);
    frame->runtime = runtime;
    frame->caller = *current;
    frame->depth = depth;
    frame->row = 1;
    frame->function = function;
    frame->read_count = read_count;
    frame->write_count = write_count;
    frame->reads = (uint64_t *)(wire + KVSPACE_XVALUE_HEAD_LEN);
    frame->results = (Result *)(frame->reads + read_count);
    frame->values = (uint64_t *)(frame->results + write_count);
    if (read_count)
        memcpy(frame->reads, reads, read_count * sizeof *reads);
    memset(frame->results, 0, write_count * sizeof(Result));
    *current = frame;
    return signature(frame);
}

static void pop_frame(Frame **current) {
    Frame *frame = *current;
    *current = frame->caller;
    kvspaceFree(frame->runtime->kvspace, frame->key, NULL);
    free(frame->arguments);
    free(frame);
}

static Slice tail_rows(const Frame *frame) {
    void *space = frame->runtime->kvspace;
    const char *name = frame->function;
    const char *leaf = strrchr(name, '/');
    leaf = leaf ? leaf + 1 : name;
    char key[4096];
    snprintf(key, sizeof key, "/rwkernel/llvm/%.*s_%s", (int)(leaf - name), name, leaf);
    uint64_t offset;
    if (kvspaceResolveOffset(space, key, NULL, &offset))
        return (Slice){0};
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    uint64_t size = kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)wire);
    const uint8_t *rows, *sources;
    uint16_t length, source_length;
    if (kvspaceXvalueGetAttr(wire, size, 6, &rows, &length) || length % sizeof(uint32_t) ||
        kvspaceXvalueGetAttr(wire, size, 5, &sources, &source_length) ||
        source_length < sizeof(int64_t) + strlen(name) + 1 ||
        memcmp(sources + sizeof(int64_t), name, strlen(name) + 1))
        return (Slice){0};
    snprintf(key, sizeof key, "/lib/%s/‥ctime", name);
    if (kvspaceResolveOffset(space, key, NULL, &offset))
        return (Slice){0};
    const uint8_t *ctime = kvspaceXvalueInProcessAddress(space) + offset + KVSPACE_XVALUE_HEAD_LEN;
    return memcmp(ctime, sources, sizeof(int64_t)) ? (Slice){0} : (Slice){rows, length};
}

static bool reuse_frame(Frame *frame, const uint64_t *reads) {
    if (!frame->tail_rows.data)
        frame->tail_rows = tail_rows(frame);
    for (size_t i = 0; i < frame->tail_rows.length; i += sizeof(uint32_t)) {
        uint32_t row;
        memcpy(&row, frame->tail_rows.data + i, sizeof row);
        if (row == frame->row) {
            memcpy(frame->reads, reads, frame->read_count * sizeof *reads);
            memset(frame->results, 0, frame->write_count * sizeof(Result));
            frame->local_count = 0;
            frame->row = 1;
            return true;
        }
    }
    return false;
}

static int return_frame(Frame **current, uint64_t *writes) {
    Frame *frame = *current;
    Frame *caller = frame->caller;
    for (int index = 0; index < frame->write_count; ++index)
        if (!frame->results[index].assigned)
            return -EBADMSG;
    for (int index = 0; index < frame->write_count; ++index) {
        uint64_t value = frame->results[index].value;
        if (caller) {
            int status = write_operand(caller, index + 1, frame->types[frame->read_count + index], value);
            if (status)
                return status;
        } else {
            writes[index] = value;
        }
    }
    if (caller)
        ++caller->row;
    pop_frame(current);
    return 0;
}

static int jump(Frame *frame, int column) {
    Slot target;
    int status = slot(frame, ".text", frame->row, column, &target);
    if (status)
        return status;
    int64_t row;
    if (!equals(target.type, "int64") || target.body.length != sizeof row)
        return -EBADMSG;
    memcpy(&row, target.body.data, sizeof row);
    if (row < 1 || row > INT32_MAX)
        return -EBADMSG;
    frame->row = (unsigned)row;
    return 0;
}

static int step(Frame **current, uint64_t *writes) {
    Frame *frame = *current;
    Slot operation;
    int status = slot(frame, ".text", frame->row, 0, &operation);
    if (status)
        return status;
    bool function = equals(operation.type, "rwfunc");
    if (!function && !equals(operation.type, "rwkernel"))
        return -EBADMSG;
    const uint8_t *header = operation.body.data;
    if (operation.body.length <= 5 || memchr(header + 5, 0, operation.body.length - 5))
        return -EBADMSG;
    uint16_t read_count = count(header);
    uint16_t write_count = count(header + 2);
    if (header[4])
        return -ENOTSUP;
    Slice name = {header + 5, operation.body.length - 5};
    if (!function && equals(name, "_return"))
        return read_count || write_count ? -EBADMSG : return_frame(current, writes);
    if (!function && equals(name, "_goto"))
        return read_count != 1 || write_count ? -EBADMSG : jump(frame, -1);
    if (!function && equals(name, "_branch")) {
        if (read_count != 3 || write_count)
            return -EBADMSG;
        uint64_t condition;
        uint8_t type;
        status = read_operand(frame, -1, &type, &condition);
        if (status)
            return status;
        if (type != RWKERNEL_BOOL || condition > 1)
            return -EBADMSG;
        return jump(frame, condition ? -2 : -3);
    }

    size_t slots = read_count + write_count;
    size_t bytes = slots * (sizeof(uint64_t) + 1) + name.length + 1;
    if (bytes > frame->capacity) {
        uint64_t *arguments = realloc(frame->arguments, bytes);
        if (!arguments)
            return -ENOMEM;
        frame->arguments = arguments;
        frame->capacity = bytes;
    }
    uint64_t *reads = frame->arguments;
    uint8_t *types = frame->argument_types = (uint8_t *)(reads + slots);
    char *target = (char *)(types + slots);
    memcpy(target, name.data, name.length);
    target[name.length] = 0;
    for (int index = 0; index < read_count; ++index) {
        status = read_operand(frame, -index - 1, &types[index], &reads[index]);
        if (status)
            return status;
    }
    if (function) {
        if (read_count == frame->read_count && write_count == frame->write_count &&
            equals(name, frame->function) && reuse_frame(frame, reads))
            return 0;
        return push_frame(current, frame->runtime, target, reads, read_count, write_count);
    }

    uint64_t *results = reads + read_count;
    status = launchrwkerneltyped(frame->runtime, target, reads, read_count, results, write_count, types);
    if (status)
        return status;
    for (int index = 0; index < write_count; ++index) {
        status = write_operand(frame, index + 1, types[read_count + index], results[index]);
        if (status)
            return status;
    }
    ++frame->row;
    return 0;
}

int interpretrwfunc(KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count) {
    if ((read_count && !reads) || (write_count && !writes))
        return -EINVAL;
    Frame *current = NULL;
    int status = push_frame(&current, runtime, function, reads, read_count, write_count);
    while (!status && current)
        status = step(&current, writes);
    while (current)
        pop_frame(&current);
    return status;
}
