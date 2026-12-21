#include "kvlang_runtime.h"

#include <errno.h>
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

typedef struct Frame {
    const KVLangRuntime *runtime;
    const struct Frame *caller;
    const char *function;
    const uint64_t *reads;
    uint16_t read_count;
    uint16_t write_count;
    Local *locals;
    Result *results;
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
        if (!equals(parameter.type, "def langtype") || !equals(parameter.body, "int64"))
            return -ENOTSUP;
    }
    return 0;
}

static int reference(Slot operand, Slice *name) {
    if (!equals(operand.type, "rwkernel") || operand.body.length <= 5 ||
        memcmp(operand.body.data, (uint8_t[5]){0}, 5))
        return -EBADMSG;
    const uint8_t *start = operand.body.data + 5;
    const uint8_t *end = operand.body.data + operand.body.length;
    const uint8_t *separator = memchr(start, 0, end - start);
    if (separator && separator + 1 < end &&
        !equals((Slice){separator + 1, end - separator - 1}, "int64"))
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

static int read_operand(const Frame *frame, unsigned row, int column, uint64_t *value) {
    Slot operand;
    int status = slot(frame, ".text", row, column, &operand);
    if (status)
        return status;
    if (equals(operand.type, "int64") && operand.body.length == sizeof *value) {
        memcpy(value, operand.body.data, sizeof *value);
        return 0;
    }
    Slice name;
    status = reference(operand, &name);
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

static int write_operand(Frame *frame, unsigned row, int column, uint64_t value) {
    Slot operand;
    int status = slot(frame, ".text", row, column, &operand);
    if (status)
        return status;
    Slice name;
    status = reference(operand, &name);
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

static int execute(Frame *frame, uint64_t *writes);

static int instruction(Frame *frame, unsigned row, const char *name, bool function,
                       uint16_t read_count, uint16_t write_count, uint64_t *reads) {
    for (int index = 0; index < read_count; ++index) {
        int status = read_operand(frame, row, -index - 1, &reads[index]);
        if (status)
            return status;
    }
    uint64_t *writes = reads + read_count;
    int status;
    if (function) {
        Frame child = {.runtime = frame->runtime, .caller = frame, .function = name,
                       .reads = reads, .read_count = read_count, .write_count = write_count};
        status = execute(&child, writes);
    } else {
        status = launchrwkernel(frame->runtime, name, reads, read_count, writes, write_count);
    }
    for (int index = 0; !status && index < write_count; ++index)
        status = write_operand(frame, row, index + 1, writes[index]);
    return status;
}

static int interpret(Frame *frame) {
    if (!*frame->function || *frame->function == '/')
        return -EINVAL;
    for (const Frame *caller = frame->caller; caller; caller = caller->caller)
        if (!strcmp(caller->function, frame->function))
            return -ELOOP;
    int status = signature(frame);
    if (status)
        return status;
    if (frame->write_count) {
        frame->results = calloc(frame->write_count, sizeof *frame->results);
        if (!frame->results)
            return -ENOMEM;
    }
    for (unsigned row = 1; ; ++row) {
        Slot operation;
        status = slot(frame, ".text", row, 0, &operation);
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
        if (!function && equals(name, "_return")) {
            for (int index = 0; index < frame->write_count; ++index)
                if (!frame->results[index].assigned)
                    return -EBADMSG;
            return read_count || write_count ? -EBADMSG : 0;
        }
        size_t slots = read_count + write_count;
        uint64_t *reads = malloc(sizeof *reads * slots + name.length + 1);
        if (!reads)
            return -ENOMEM;
        char *target = (char *)(reads + slots);
        memcpy(target, name.data, name.length);
        target[name.length] = 0;
        status = instruction(frame, row, target, function, read_count, write_count, reads);
        free(reads);
        if (status)
            return status;
    }
}

static int execute(Frame *frame, uint64_t *writes) {
    int status = interpret(frame);
    if (!status)
        for (int index = 0; index < frame->write_count; ++index)
            writes[index] = frame->results[index].value;
    free(frame->results);
    while (frame->locals) {
        Local *item = frame->locals;
        frame->locals = item->next;
        free(item);
    }
    return status;
}

int interpretrwfunc(const KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count) {
    if ((read_count && !reads) || (write_count && !writes))
        return -EINVAL;
    Frame frame = {.runtime = runtime, .function = function, .reads = reads,
                   .read_count = read_count, .write_count = write_count};
    return execute(&frame, writes);
}
