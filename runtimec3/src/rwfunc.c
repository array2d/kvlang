#include "kvlang_runtime.h"
#include "rwkernel_argument.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

#define REQUIRE_SUCCESS(expression) do { int error = (expression); if (error) return error; } while (0)

enum { MAXIMUM_STACK_DEPTH = 256, KEY_CAPACITY = 4096 };

typedef KVLangSlice Slice;
typedef KVLangSlot Slot;

typedef union {
    struct { uint32_t stack, row; };
    uint64_t word;
} Position;

typedef struct {
    void *space;
    uint64_t identifier;
    Position position;
    char directory[64];
    char function[KEY_CAPACITY];
} Frame;

static bool equals(Slice slice, const char *text) {
    return slice.length == strlen(text) && !memcmp(slice.data, text, slice.length);
}

static int lookup(void *space, const char *key, Slot *out) {
    uint64_t offset;
    REQUIRE_SUCCESS(kvspaceResolveOffset(space, key, NULL, &offset));
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    out->type.length = kvlangXvalueAttrLangtype(wire, &out->type.data);
    out->body = (Slice){wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen};
    return out->type.length ? 0 : -EBADMSG;
}

static int store(void *space, const char *key, const char *type, const void *data, uint32_t length) {
    return kvlangXvalueNewT(space, key, data, length, type) ? 0 : -ENOMEM;
}

static int thread_status(void *space, uint64_t identifier, const char *value) {
    char key[64];
    snprintf(key, sizeof key, "/vthread/%llu/‥status", (unsigned long long)identifier);
    return kvlangXvalueNewChar(space, key, (const uint8_t *)value, strlen(value), "[]char/utf8") ? 0 : -ENOMEM;
}

static int position_at(void *space, const char *key, Position *position) {
    Slot slot;
    REQUIRE_SUCCESS(lookup(space, key, &slot));
    if (!equals(slot.type, "[2]int32") || slot.body.length != sizeof *position)
        return -EBADMSG;
    position->word = __atomic_load_n((const uint64_t *)slot.body.data, __ATOMIC_ACQUIRE);
    return 0;
}

static void locate(Frame *frame, void *space, uint64_t identifier, Position position) {
    frame->space = space;
    frame->identifier = identifier;
    frame->position = position;
    snprintf(frame->directory, sizeof frame->directory, "/vthread/%llu/%u/",
             (unsigned long long)identifier, position.stack);
}

static int open_frame(Frame *frame, void *space, uint64_t identifier, Position position) {
    locate(frame, space, identifier, position);
    char key[96];
    snprintf(key, sizeof key, "%s‥lib", frame->directory);
    Slot link;
    REQUIRE_SUCCESS(lookup(space, key, &link));
    if (!equals(link.type, "*rwfunc") || link.body.length <= 5 ||
        link.body.length >= sizeof frame->function || memcmp(link.body.data, "/lib/", 5))
        return -EBADMSG;
    memcpy(frame->function, link.body.data + 5, link.body.length - 5);
    frame->function[link.body.length - 5] = 0;
    return 0;
}

static int publish(const Frame *frame, Position position) {
    char key[64];
    snprintf(key, sizeof key, "/vthread/%llu/‥pc", (unsigned long long)frame->identifier);
    Slot counter;
    REQUIRE_SUCCESS(lookup(frame->space, key, &counter));
    __atomic_store_n((uint64_t *)counter.body.data, position.word, __ATOMIC_RELEASE);
    return 0;
}

static int slot_at(const Frame *frame, const char *section, unsigned row, int column, Slot *out, char *key) {
    int length = snprintf(key, KEY_CAPACITY, "/lib/%s/%s/[%u,%d]", frame->function, section, row, column);
    if (length < 0 || length >= KEY_CAPACITY)
        return -ENAMETOOLONG;
    return lookup(frame->space, key, out);
}

static int slot(const Frame *frame, const char *section, unsigned row, int column, Slot *out) {
    char key[KEY_CAPACITY];
    return slot_at(frame, section, row, column, out, key);
}

static uint16_t count(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | (bytes[1] << 8));
}

static const char *const scalar_names[] = {
    [RWKERNEL_INT64] = "int64", [RWKERNEL_BOOL] = "bool", [RWKERNEL_FLOAT64] = "float64"
};

static uint8_t scalar_type(Slice type) {
    for (unsigned kind = 1; kind <= RWKERNEL_FLOAT64; kind <<= 1)
        if (equals(type, scalar_names[kind]))
            return kind;
    return 0;
}

static int store_scalar(void *space, const char *key, uint8_t type, uint64_t value) {
    if (type == RWKERNEL_BOOL && value > 1)
        return -EINVAL;
    return store(space, key, scalar_names[type], &value, type == RWKERNEL_BOOL ? 1 : 8);
}

static int scalar(Slot slot, uint8_t *type, uint64_t *value) {
    *type = scalar_type(slot.type);
    if (!*type)
        return -ENOTSUP;
    if (slot.body.length != (*type == RWKERNEL_BOOL ? 1 : 8))
        return -EBADMSG;
    *value = 0;
    memcpy(value, slot.body.data, slot.body.length);
    return *type == RWKERNEL_BOOL && *value > 1 ? -EINVAL : 0;
}

static int parameter(const Frame *frame, int column, uint8_t *type) {
    Slot declaration;
    REQUIRE_SUCCESS(slot(frame, ".param", 0, column, &declaration));
    *type = scalar_type(declaration.body);
    return equals(declaration.type, "def langtype") && *type ? 0 : -ENOTSUP;
}

static int signature(const Frame *frame, uint16_t *reads, uint16_t *writes) {
    Slot anchor;
    REQUIRE_SUCCESS(slot(frame, ".text", 0, 0, &anchor));
    if (!equals(anchor.type, "rwfunc") || anchor.body.length != 5)
        return -EBADMSG;
    if (anchor.body.data[4])
        return -ENOTSUP;
    *reads = count(anchor.body.data);
    *writes = count(anchor.body.data + 2);
    return 0;
}

static int operand_key(const Frame *frame, int column, Slot operand, char *key, uint8_t *type) {
    if (!equals(operand.type, "rwkernel") || operand.body.length <= 5 ||
        memcmp(operand.body.data, (uint8_t[5]){0}, 5))
        return -EBADMSG;
    const uint8_t *start = operand.body.data + 5;
    const uint8_t *end = operand.body.data + operand.body.length;
    const uint8_t *separator = memchr(start, 0, end - start);
    Slice name = {start, (separator ? separator : end) - start};
    *type = 0;
    if (separator && separator + 1 < end) {
        *type = scalar_type((Slice){separator + 1, end - separator - 1});
        if (!*type)
            return -ENOTSUP;
    }
    if (column > 0 && equals(name, "_")) {
        key[0] = 0;
        return 0;
    }
    if (*start == '*') {
        unsigned index = 0;
        size_t first = column < 0 ? 5 : 4;
        if (name.length < first + 2 || memcmp(start, column < 0 ? "*[0,-" : "*[0,", first) ||
            start[name.length - 1] != ']')
            return -ENOTSUP;
        for (size_t i = first; i < name.length - 1; ++i) {
            unsigned digit = start[i] - '0';
            if (digit > 9 || index * 10 + digit > UINT16_MAX)
                return -EBADMSG;
            index = index * 10 + digit;
        }
        if (!index)
            return -EBADMSG;
        if (column > 0) {
            uint8_t expected;
            REQUIRE_SUCCESS(parameter(frame, index, &expected));
            if (*type && *type != expected)
                return -EINVAL;
            *type = expected;
        }
        ++name.data;
        --name.length;
    } else if (!name.length || memchr(start, '/', name.length) || memchr(start, '*', name.length) ||
               *start == '[' || (name.length >= 3 && !memcmp(start, "‥", 3))) {
        return -ENOTSUP;
    }
    if (name.length + strlen(frame->directory) >= KEY_CAPACITY)
        return -ENAMETOOLONG;
    snprintf(key, KEY_CAPACITY, "%s%.*s", frame->directory, (int)name.length, name.data);
    return 0;
}

static int resolve_operand(const Frame *frame, int column, Slot *operand, char *key) {
    uint8_t annotation;
    REQUIRE_SUCCESS(slot_at(frame, ".text", frame->position.row, column, operand, key));
    if (!equals(operand->type, "rwkernel"))
        return 0;
    REQUIRE_SUCCESS(operand_key(frame, column, *operand, key, &annotation));
    REQUIRE_SUCCESS(lookup(frame->space, key, operand));
    if (*operand->type.data == '*') {
        if (operand->body.length >= KEY_CAPACITY)
            return -ENAMETOOLONG;
        memcpy(key, operand->body.data, operand->body.length);
        key[operand->body.length] = 0;
        REQUIRE_SUCCESS(lookup(frame->space, key, operand));
    }
    return annotation && annotation != scalar_type(operand->type) ? -EINVAL : 0;
}

static int read_operand(const Frame *frame, int column, uint8_t *type, uint64_t *value, char *source) {
    Slot operand;
    char temporary[KEY_CAPACITY];
    REQUIRE_SUCCESS(resolve_operand(frame, column, &operand, source ? source : temporary));
    return scalar(operand, type, value);
}

static int write_operand(const Frame *frame, int column, uint8_t actual, uint64_t value) {
    Slot operand;
    REQUIRE_SUCCESS(slot(frame, ".text", frame->position.row, column, &operand));
    char key[KEY_CAPACITY];
    uint8_t expected;
    REQUIRE_SUCCESS(operand_key(frame, column, operand, key, &expected));
    if (expected && expected != actual)
        return -EINVAL;
    return *key ? store_scalar(frame->space, key, actual, value) : 0;
}

static int push_frame(Frame *frame, const Frame *caller, const char *function, const uint64_t *arguments,
                      uint16_t read_count, uint16_t write_count) {
    if (!*function || *function == '/')
        return -EINVAL;
    if (frame->position.stack > MAXIMUM_STACK_DEPTH)
        return -EOVERFLOW;
    size_t length = strlen(function);
    if (length + 5 >= KEY_CAPACITY)
        return -ENAMETOOLONG;
    strcpy(frame->function, function);
    uint16_t reads, writes;
    REQUIRE_SUCCESS(signature(frame, &reads, &writes));
    if (reads != read_count || writes != write_count)
        return -EINVAL;
    void *space = frame->space;
    REQUIRE_SUCCESS(kvspaceMkindex(space, frame->directory));
    char key[96], source[KEY_CAPACITY];
    snprintf(key, sizeof key, "%s‥lib", frame->directory);
    memcpy(source, "/lib/", 5);
    memcpy(source + 5, function, length);
    REQUIRE_SUCCESS(store(space, key, "*rwfunc", source, length + 5));
    if (caller) {
        Position position = caller->position;
        snprintf(key, sizeof key, "%s‥callpc", frame->directory);
        REQUIRE_SUCCESS(store(space, key, "[2]int32", &position, sizeof position));
        ++position.row;
        snprintf(key, sizeof key, "%s‥returnpc", frame->directory);
        REQUIRE_SUCCESS(store(space, key, "[2]int32", &position, sizeof position));
    }
    for (int i = 1; i <= reads; ++i) {
        uint8_t type;
        REQUIRE_SUCCESS(parameter(frame, -i, &type));
        snprintf(key, sizeof key, "%s[0,-%d]", frame->directory, i);
        if (caller) {
            uint8_t actual;
            uint64_t value;
            REQUIRE_SUCCESS(read_operand(caller, -i, &actual, &value, source));
            if (actual != type)
                return -EINVAL;
            if (!kvlangXvalueNewPtr(space, key, (const uint8_t *)source, strlen(source), scalar_names[type]))
                return -ENOMEM;
        } else {
            REQUIRE_SUCCESS(store_scalar(space, key, type, arguments[i - 1]));
        }
    }
    for (int i = 1; i <= writes; ++i) {
        uint8_t type;
        REQUIRE_SUCCESS(parameter(frame, i, &type));
    }
    return 0;
}

static int result_at(const Frame *frame, int column, uint8_t *type, uint64_t *value) {
    char key[96];
    snprintf(key, sizeof key, "%s[0,%d]", frame->directory, column);
    Slot result;
    REQUIRE_SUCCESS(lookup(frame->space, key, &result));
    return scalar(result, type, value);
}

static int return_frame(const Frame *frame) {
    bool root = frame->position.stack == 1;
    Frame caller;
    Position resume;
    if (!root) {
        char key[96];
        Position call;
        snprintf(key, sizeof key, "%s‥callpc", frame->directory);
        REQUIRE_SUCCESS(position_at(frame->space, key, &call));
        snprintf(key, sizeof key, "%s‥returnpc", frame->directory);
        REQUIRE_SUCCESS(position_at(frame->space, key, &resume));
        if (call.stack + 1 != frame->position.stack || resume.stack != call.stack || resume.row != call.row + 1)
            return -EBADMSG;
        REQUIRE_SUCCESS(open_frame(&caller, frame->space, frame->identifier, call));
    }
    uint16_t reads, writes;
    REQUIRE_SUCCESS(signature(frame, &reads, &writes));
    for (int i = 1; i <= writes; ++i) {
        uint64_t value;
        uint8_t type;
        REQUIRE_SUCCESS(result_at(frame, i, &type, &value));
        if (!root)
            REQUIRE_SUCCESS(write_operand(&caller, i, type, value));
    }
    if (root)
        return 1;
    REQUIRE_SUCCESS(publish(frame, resume));
    return kvspaceDeltree(frame->space, frame->directory);
}

static const char artifact_prefix[] = "/rwkernel/llvm/";
enum { ARTIFACT_CAPACITY = KEY_CAPACITY + sizeof artifact_prefix + 1 };

static void artifact_key(char *key, const char *name) {
    const char *leaf = strrchr(name, '/');
    leaf = leaf ? leaf + 1 : name;
    snprintf(key, ARTIFACT_CAPACITY, "%s%.*s_%s", artifact_prefix, (int)(leaf - name), name, leaf);
}

static Slice tail_rows(const Frame *frame) {
    void *space = frame->space;
    const char *name = frame->function;
    char key[ARTIFACT_CAPACITY];
    artifact_key(key, name);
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

static bool self_tail(const Frame *frame, Slice name) {
    if (!equals(name, frame->function))
        return false;
    Slice rows = tail_rows(frame);
    for (size_t i = 0; i < rows.length; i += sizeof(uint32_t)) {
        uint32_t row;
        memcpy(&row, rows.data + i, sizeof row);
        if (row == frame->position.row)
            return true;
    }
    return false;
}

static int reuse_frame(const Frame *frame, const uint64_t *arguments, const uint8_t *types, uint16_t reads) {
    char key[KEY_CAPACITY];
    for (int i = 0; i < reads; ++i) {
        uint8_t type;
        REQUIRE_SUCCESS(parameter(frame, -i - 1, &type));
        if (type != types[i])
            return -EINVAL;
        snprintf(key, sizeof key, "%s[0,-%d]", frame->directory, i + 1);
        REQUIRE_SUCCESS(store_scalar(frame->space, key, type, arguments[i]));
    }
    uint32_t length;
    REQUIRE_SUCCESS(kvspaceList(frame->space, frame->directory, NULL, 0, &length, NULL, NULL));
    char *names = malloc(length);
    if (!names)
        return -ENOMEM;
    int status = kvspaceList(frame->space, frame->directory, names, length, &length, NULL, NULL);
    for (char *name = names; !status && name < names + length; name += strlen(name) + 1) {
        if (!strncmp(name, "‥", 3) || !strncmp(name, "[0,-", 4))
            continue;
        snprintf(key, sizeof key, "%s%s", frame->directory, name);
        status = kvspaceFree(frame->space, key, NULL);
    }
    free(names);
    return status ? status : publish(frame, (Position){.stack = frame->position.stack, .row = 1});
}

static int jump(const Frame *frame, int column) {
    Slot target;
    REQUIRE_SUCCESS(slot(frame, ".text", frame->position.row, column, &target));
    int64_t row;
    if (!equals(target.type, "int64") || target.body.length != sizeof row)
        return -EBADMSG;
    memcpy(&row, target.body.data, sizeof row);
    if (row < 1 || row > INT32_MAX)
        return -EBADMSG;
    return publish(frame, (Position){.stack = frame->position.stack, .row = row});
}

static int execute(KVLangRuntime *runtime, const Frame *frame, const char *target, bool tail,
                   uint16_t reads, uint16_t writes, uint64_t *arguments) {
    uint64_t *results = arguments + reads;
    uint8_t *types = (uint8_t *)(results + writes);
    for (int i = 0; i < reads; ++i)
        REQUIRE_SUCCESS(read_operand(frame, -i - 1, &types[i], &arguments[i], NULL));
    if (tail)
        return reuse_frame(frame, arguments, types, reads);
    REQUIRE_SUCCESS(launchrwkerneltyped(runtime, target, arguments, reads, results, writes, types));
    for (int i = 0; i < writes; ++i)
        REQUIRE_SUCCESS(write_operand(frame, i + 1, types[reads + i], results[i]));
    Position next = frame->position;
    ++next.row;
    return publish(frame, next);
}

static int invoke(KVLangRuntime *runtime, const Frame *frame, const char *target, bool tail,
                  uint16_t reads, uint16_t writes) {
    size_t slots = reads + writes;
    uint64_t local_arguments[4];
    uint64_t *arguments = slots <= 3 ? local_arguments : malloc(slots * (sizeof(uint64_t) + 1));
    if (!arguments)
        return -ENOMEM;
    int status = execute(runtime, frame, target, tail, reads, writes, arguments);
    if (arguments != local_arguments)
        free(arguments);
    return status;
}

static int step(KVLangRuntime *runtime, const Frame *frame, bool compiled) {
    Slot operation;
    REQUIRE_SUCCESS(slot(frame, ".text", frame->position.row, 0, &operation));
    bool function = equals(operation.type, "rwfunc");
    if (!function && !equals(operation.type, "rwkernel"))
        return -EBADMSG;
    const uint8_t *header = operation.body.data;
    if (operation.body.length <= 5 || memchr(header + 5, 0, operation.body.length - 5))
        return -EBADMSG;
    uint16_t reads = count(header), writes = count(header + 2);
    if (header[4])
        return -ENOTSUP;
    Slice name = {header + 5, operation.body.length - 5};
    if (!function && equals(name, "_return"))
        return reads || writes ? -EBADMSG : return_frame(frame);
    if (!function && equals(name, "_goto"))
        return reads != 1 || writes ? -EBADMSG : jump(frame, -1);
    if (!function && equals(name, "_branch")) {
        if (reads != 3 || writes)
            return -EBADMSG;
        uint64_t condition;
        uint8_t type;
        REQUIRE_SUCCESS(read_operand(frame, -1, &type, &condition, NULL));
        if (type != RWKERNEL_BOOL)
            return -EBADMSG;
        return jump(frame, condition ? -2 : -3);
    }
    char target[KEY_CAPACITY];
    if (name.length >= sizeof target)
        return -ENAMETOOLONG;
    memcpy(target, name.data, name.length);
    target[name.length] = 0;
    if (!function) {
        char binding[KEY_CAPACITY + sizeof "/lib//.implementation/c/target"];
        snprintf(binding, sizeof binding, "/lib/%s/.implementation/c/target", target);
        Slot target_kind;
        int status = lookup(frame->space, binding, &target_kind);
        if (!status && equals(target_kind.body, "host"))
            return KVLANG_HOST;
        if (status && status != -ENOENT)
            return status;
        return invoke(runtime, frame, target, false, reads, writes);
    }
    if (compiled) {
        char key[ARTIFACT_CAPACITY];
        artifact_key(key, target);
        uint64_t offset;
        int status = kvspaceResolveOffset(frame->space, key, NULL, &offset);
        if (!status) {
            status = invoke(runtime, frame, key + sizeof artifact_prefix - 1, false, reads, writes);
            if (status != -ESTALE && status != -ENOEXEC)
                return status;
        } else if (status != -ENOENT) {
            return status;
        }
    }
    if (!self_tail(frame, name)) {
        Frame child;
        locate(&child, frame->space, frame->identifier, (Position){.stack = frame->position.stack + 1, .row = 1});
        REQUIRE_SUCCESS(push_frame(&child, frame, target, NULL, reads, writes));
        return publish(frame, child.position);
    }
    return invoke(runtime, frame, target, true, reads, writes);
}

int destroyvthread(KVLangRuntime *runtime, uint64_t identifier) {
    char directory[64];
    snprintf(directory, sizeof directory, "/vthread/%llu/", (unsigned long long)identifier);
    return kvspaceDeltree(runtime->kvspace, directory);
}

static int initialize(KVLangRuntime *runtime, uint64_t identifier, const char *function,
                      const uint64_t *reads, uint16_t read_count, uint16_t write_count) {
    void *space = runtime->kvspace;
    char key[64];
    snprintf(key, sizeof key, "/vthread/%llu/", (unsigned long long)identifier);
    REQUIRE_SUCCESS(kvspaceMkindex(space, key));
    Frame root;
    locate(&root, space, identifier, (Position){.stack = 1, .row = 1});
    REQUIRE_SUCCESS(push_frame(&root, NULL, function, reads, read_count, write_count));
    snprintf(key, sizeof key, "/vthread/%llu/‥pc", (unsigned long long)identifier);
    REQUIRE_SUCCESS(store(space, key, "[2]int32", &root.position, sizeof root.position));
    return thread_status(space, identifier, "running");
}

int createvthread(KVLangRuntime *runtime, const char *function, const uint64_t *reads,
                  uint16_t read_count, uint16_t write_count, uint64_t *identifier) {
    if (!identifier || (read_count && !reads))
        return -EINVAL;
    Slot sequence;
    REQUIRE_SUCCESS(lookup(runtime->kvspace, "/vthread/‥nextvid", &sequence));
    if (!equals(sequence.type, "int64") || sequence.body.length != sizeof(uint64_t))
        return -EBADMSG;
    uint64_t next = __atomic_fetch_add((uint64_t *)sequence.body.data, 1, __ATOMIC_RELAXED);
    int status = initialize(runtime, next, function, reads, read_count, write_count);
    if (status)
        destroyvthread(runtime, next);
    else
        *identifier = next;
    return status;
}

static int current_frame(KVLangRuntime *runtime, uint64_t identifier, const char *state, Frame *frame) {
    char key[64];
    Slot status;
    snprintf(key, sizeof key, "/vthread/%llu/‥status", (unsigned long long)identifier);
    REQUIRE_SUCCESS(lookup(runtime->kvspace, key, &status));
    if (equals(status.body, "host") && !strcmp(state, "running"))
        return KVLANG_HOST;
    if (!equals(status.body, state))
        return -EINVAL;
    Position position;
    snprintf(key, sizeof key, "/vthread/%llu/‥pc", (unsigned long long)identifier);
    REQUIRE_SUCCESS(position_at(runtime->kvspace, key, &position));
    return open_frame(frame, runtime->kvspace, identifier, position);
}

static int record_step(KVLangRuntime *runtime, uint64_t identifier, int status) {
    if (status < 0) {
        char key[64];
        snprintf(key, sizeof key, "/vthread/%llu/‥error", (unsigned long long)identifier);
        REQUIRE_SUCCESS(store(runtime->kvspace, key, "int32", &status, sizeof status));
        REQUIRE_SUCCESS(thread_status(runtime->kvspace, identifier, "error"));
    } else if (status == KVLANG_DONE) {
        REQUIRE_SUCCESS(thread_status(runtime->kvspace, identifier, "done"));
    } else if (status == KVLANG_HOST) {
        REQUIRE_SUCCESS(thread_status(runtime->kvspace, identifier, "host"));
    }
    return status;
}

static int advance(KVLangRuntime *runtime, uint64_t identifier, bool compiled) {
    Frame frame;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "running", &frame));
    return record_step(runtime, identifier, step(runtime, &frame, compiled));
}

int stepvthread(KVLangRuntime *runtime, uint64_t identifier) {
    return advance(runtime, identifier, false);
}

int runvthread(KVLangRuntime *runtime, uint64_t identifier) {
    int status;
    do {
        status = advance(runtime, identifier, true);
    } while (!status);
    return status;
}

int readhostoperand(KVLangRuntime *runtime, uint64_t identifier, int column, KVLangSlot *operand) {
    Frame frame;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "host", &frame));
    if (!column)
        return slot(&frame, ".text", frame.position.row, 0, operand);
    if (column > 0)
        return -EINVAL;
    char key[KEY_CAPACITY];
    return resolve_operand(&frame, column, operand, key);
}

int completehostcall(KVLangRuntime *runtime, uint64_t identifier, int status, const int64_t *result) {
    Frame frame;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "host", &frame));
    Slot operation;
    REQUIRE_SUCCESS(slot(&frame, ".text", frame.position.row, 0, &operation));
    if (!status && count(operation.body.data + 2) != (result != NULL))
        status = -EINVAL;
    if (!status && result)
        status = write_operand(&frame, 1, RWKERNEL_INT64, *result);
    if (status)
        return record_step(runtime, identifier, status);
    ++frame.position.row;
    REQUIRE_SUCCESS(publish(&frame, frame.position));
    return thread_status(runtime->kvspace, identifier, "running");
}

int readvthreadresults(KVLangRuntime *runtime, uint64_t identifier, uint64_t *writes, uint16_t write_count) {
    if (write_count && !writes)
        return -EINVAL;
    Frame root;
    REQUIRE_SUCCESS(current_frame(runtime, identifier, "done", &root));
    uint16_t inputs, outputs;
    REQUIRE_SUCCESS(signature(&root, &inputs, &outputs));
    if (outputs != write_count)
        return -EINVAL;
    uint64_t *pending = calloc(outputs, sizeof *pending);
    if (outputs && !pending)
        return -ENOMEM;
    int status = 0;
    for (int i = 0; !status && i < outputs; ++i) {
        uint8_t type;
        status = result_at(&root, i + 1, &type, &pending[i]);
    }
    if (!status && outputs)
        memcpy(writes, pending, outputs * sizeof *writes);
    free(pending);
    return status;
}

int interpretrwfunc(KVLangRuntime *runtime, const char *function,
                    const uint64_t *reads, uint16_t read_count,
                    uint64_t *writes, uint16_t write_count) {
    if (write_count && !writes)
        return -EINVAL;
    uint64_t identifier;
    REQUIRE_SUCCESS(createvthread(runtime, function, reads, read_count, write_count, &identifier));
    int status;
    do {
        status = stepvthread(runtime, identifier);
    } while (!status);
    if (status == KVLANG_HOST)
        status = -ENOTSUP;
    if (status == KVLANG_DONE)
        status = readvthreadresults(runtime, identifier, writes, write_count);
    int cleanup = destroyvthread(runtime, identifier);
    return status ? status : cleanup;
}
