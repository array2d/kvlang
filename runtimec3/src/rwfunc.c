#include "kvlang_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

typedef struct Local {
    Slice name;
    uint64_t value;
    struct Local *next;
} Local;

typedef struct {
    uint64_t value;
    bool assigned;
} Result;

enum { MAXIMUM_STACK_DEPTH = 256 };

typedef struct Frame {
    KVLangRuntime *runtime;
    struct Frame *caller;
    unsigned depth;
    unsigned row;
    const char *function;
    const uint64_t *reads;
    uint16_t read_count;
    uint16_t write_count;
    Local *locals;
    uint64_t *arguments;
    size_t capacity;
    Result results[];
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

static bool scalar_type(Slice type) {
    return equals(type, "int64") || equals(type, "bool");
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
        if (!equals(parameter.type, "def langtype") || !scalar_type(parameter.body))
            return -ENOTSUP;
        if (column < 0 && equals(parameter.body, "bool") && frame->reads[-column - 1] > 1)
            return -EINVAL;
    }
    return 0;
}

static int reference(Slot operand, Slice *name, bool condition) {
    if (!equals(operand.type, "rwkernel") || operand.body.length <= 5 ||
        memcmp(operand.body.data, (uint8_t[5]){0}, 5))
        return -EBADMSG;
    const uint8_t *start = operand.body.data + 5;
    const uint8_t *end = operand.body.data + operand.body.length;
    const uint8_t *separator = memchr(start, 0, end - start);
    Slice type = separator ? (Slice){separator + 1, end - separator - 1} : (Slice){0};
    if (condition && !equals(type, "bool"))
        return -EINVAL;
    if (type.length && !scalar_type(type))
        return -ENOTSUP;
    *name = (Slice){start, (separator ? separator : end) - start};
    return name->length ? 0 : -EBADMSG;
}

static Local *local(const Frame *frame, Slice name) {
    for (Local *item = frame->locals; item; item = item->next)
        if (name.length == item->name.length && !memcmp(name.data, item->name.data, name.length))
            return item;
    return NULL;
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

static int read_operand(const Frame *frame, int column, bool condition, uint64_t *value) {
    Slot operand;
    int status = slot(frame, ".text", frame->row, column, &operand);
    if (status)
        return status;
    if (equals(operand.type, "bool") && operand.body.length == 1) {
        *value = operand.body.data[0];
        return *value <= 1 ? 0 : -EBADMSG;
    }
    if (!condition && equals(operand.type, "int64") && operand.body.length == sizeof *value) {
        memcpy(value, operand.body.data, sizeof *value);
        return 0;
    }
    Slice name;
    status = reference(operand, &name, condition);
    if (status)
        return status;
    if (*name.data == '*') {
        int index = parameter_index(name, true, frame->read_count);
        if (index < 0)
            return index;
        *value = frame->reads[index];
        return 0;
    }
    Local *item = local(frame, name);
    if (!item)
        return -ENOENT;
    *value = item->value;
    return 0;
}

static int write_operand(Frame *frame, int column, uint64_t value) {
    Slot operand;
    int status = slot(frame, ".text", frame->row, column, &operand);
    if (status)
        return status;
    Slice name;
    status = reference(operand, &name, false);
    if (status)
        return status;
    if (equals(name, "_"))
        return 0;
    if (*name.data == '*') {
        int index = parameter_index(name, false, frame->write_count);
        if (index < 0)
            return index;
        frame->results[index] = (Result){value, true};
        return 0;
    }
    if (memchr(name.data, '/', name.length) || memchr(name.data, '*', name.length))
        return -ENOTSUP;
    Local *item = local(frame, name);
    if (!item) {
        item = malloc(sizeof *item);
        if (!item)
            return -ENOMEM;
        *item = (Local){name, 0, frame->locals};
        frame->locals = item;
    }
    item->value = value;
    return 0;
}

static int push_frame(Frame **current, KVLangRuntime *runtime, const char *function,
                      const uint64_t *reads, uint16_t read_count, uint16_t write_count) {
    if (!*function || *function == '/')
        return -EINVAL;
    unsigned depth = *current ? (*current)->depth + 1 : 1;
    if (depth > MAXIMUM_STACK_DEPTH)
        return -EOVERFLOW;
    Frame *frame = calloc(1, sizeof *frame + write_count * sizeof(Result));
    if (!frame)
        return -ENOMEM;
    *frame = (Frame){.runtime = runtime, .caller = *current, .depth = depth, .row = 1,
                     .function = function, .reads = reads, .read_count = read_count,
                     .write_count = write_count};
    *current = frame;
    return signature(frame);
}

static void pop_frame(Frame **current) {
    Frame *frame = *current;
    *current = frame->caller;
    while (frame->locals) {
        Local *item = frame->locals;
        frame->locals = item->next;
        free(item);
    }
    free(frame->arguments);
    free(frame);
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
            int status = write_operand(caller, index + 1, value);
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
        status = read_operand(frame, -1, true, &condition);
        if (status)
            return status;
        if (condition > 1)
            return -EBADMSG;
        return jump(frame, condition ? -2 : -3);
    }

    size_t slots = read_count + write_count;
    size_t bytes = slots * sizeof(uint64_t) + name.length + 1;
    if (bytes > frame->capacity) {
        uint64_t *arguments = realloc(frame->arguments, bytes);
        if (!arguments)
            return -ENOMEM;
        frame->arguments = arguments;
        frame->capacity = bytes;
    }
    uint64_t *reads = frame->arguments;
    for (int index = 0; index < read_count; ++index) {
        status = read_operand(frame, -index - 1, false, &reads[index]);
        if (status)
            return status;
    }
    char *target = (char *)(reads + slots);
    memcpy(target, name.data, name.length);
    target[name.length] = 0;
    if (function)
        return push_frame(current, frame->runtime, target, reads, read_count, write_count);

    uint64_t *results = reads + read_count;
    status = launchrwkernel(frame->runtime, target, reads, read_count, results, write_count);
    if (status)
        return status;
    for (int index = 0; index < write_count; ++index) {
        status = write_operand(frame, index + 1, results[index]);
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
