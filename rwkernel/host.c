#define _GNU_SOURCE
#include "rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    KVLangSlot value;
    char key[4096];
    char *text;
    size_t length;
} HostOperand;

typedef struct {
    void *space;
    uint64_t identifier;
    const char *connection;
    unsigned reads, writes;
    HostOperand *inputs, *outputs;
} HostCall;

typedef struct {
    const char *name;
    int reads, writes;
    const char **signature;
    int (*execute)(HostCall *);
} HostKernel;

static bool vector_of(KVLangSlice type, const char *element) {
    const uint8_t *end = memchr(type.data, ']', type.length);
    return end && type.data[0] == '[' && slot_is((KVLangSlice){end + 1, type.length - (end + 1 - type.data)}, element);
}

static int decode_text(HostOperand *operand) {
    KVLangSlot value = operand->value;
    size_t capacity = value.body.length + 64;
    operand->text = malloc(capacity);
    if (!operand->text)
        return -ENOMEM;
    if (vector_of(value.type, "uint8") || vector_of(value.type, "char/utf8")) {
        memcpy(operand->text, value.body.data, value.body.length);
        operand->length = value.body.length;
    } else {
        const char *type = (const char *)value.type.data;
        size_t length = value.type.length;
        if (slot_string(value)) {
            type = "[]char/utf32";
            length = strlen(type);
        }
        if (!kvlangXvalueTextFromBytes(type, length, value.body.data, value.body.length,
                                       operand->text, capacity, &operand->length, NULL))
            return -EINVAL;
    }
    operand->text[operand->length] = 0;
    return 0;
}

static int put_result(HostCall *call, unsigned index, const char *type, const void *data, size_t length) {
    if (index >= call->writes || !call->outputs[index].key[0])
        return 0;
    HostOperand *output = &call->outputs[index];
    if (output->value.type.length && !slot_is(output->value.type, type))
        return -EINVAL;
    if (length > UINT32_MAX)
        return -EOVERFLOW;
    return kvlangXvalueNewT(call->space, output->key, data, length, type) ? 0 : -ENOMEM;
}

static int put_integer(HostCall *call, int64_t value) {
    return put_result(call, 0, "int64", &value, sizeof value);
}

static int put_boolean(HostCall *call, uint8_t value) {
    return put_result(call, 0, "bool", &value, 1);
}

typedef struct {
    const char *root;
    const kvspace_anchor_t *parent;
    kvspace_segment_t member;
} HostKey;

static HostKey integer_member(const kvspace_anchor_t *parent, const int64_t *index) {
    return (HostKey){.parent = parent, .member = {index, sizeof *index, KVSPACE_INT64, 0}};
}

static int store_member(void *space, HostKey key, const void *data, size_t length, const char *type) {
    if (length > UINT32_MAX)
        return -EOVERFLOW;
    return kvlangXvalueNewKey(space, key.root ? (const void *)key.root : &key.member,
                              key.root ? strlen(key.root) : 1, key.parent,
                              key.root ? KVSPACE_TEXT_STRICT : KVSPACE_KEY_SEGMENTS,
                              data, length, type) ? 0 : -ENOMEM;
}

static int store_text(void *space, HostKey key, const char *text, size_t length) {
    if (length > UINT32_MAX / 4)
        return -EOVERFLOW;
    uint8_t *bytes = malloc(length * 4 + 1);
    if (!bytes)
        return -ENOMEM;
    size_t size;
    int status = -EILSEQ;
    if (kvlangXvalueCharUtf8ToUtf32((const uint8_t *)text, length, bytes, length * 4, &size))
        status = store_member(space, key, bytes, size, "[]char/utf32");
    free(bytes);
    return status;
}

static int put_text(HostCall *call, const char *text, size_t length) {
    HostOperand *output = call->outputs;
    if (!output->key[0])
        return 0;
    if (output->value.type.length && !slot_is(output->value.type, "[]char/utf32"))
        return -EINVAL;
    return store_text(call->space, (HostKey){.root = output->key}, text, length);
}

static int print_values(HostCall *call, FILE *stream, bool line) {
    for (unsigned i = 0; i < call->reads; ++i) {
        HostOperand *input = &call->inputs[i];
        if (i && line && fputc(' ', stream) == EOF)
            return -EIO;
        if (fwrite(input->text, 1, input->length, stream) != input->length)
            return -EIO;
    }
    return (line && fputc('\n', stream) == EOF) || fflush(stream) ? -EIO : 0;
}

static int write_file(HostCall *call, const char *mode) {
    KVLangSlice data = call->inputs[1].value.body;
    FILE *file = fopen(call->inputs[0].text, mode);
    if (!file)
        return put_integer(call, -1);
    size_t written = fwrite(data.data, 1, data.length, file);
    return put_integer(call, fclose(file) || written != data.length ? -1 : (int64_t)written);
}

static int group_anchor(void *space, HostKey key, kvspace_anchor_t *anchor, bool create) {
    char directory[4096];
    key.member.directory = 1;
    const void *path = &key.member;
    size_t length = 1;
    kvspace_key_format_t format = KVSPACE_KEY_SEGMENTS;
    if (key.root) {
        length = snprintf(directory, sizeof directory, "%s/", key.root);
        if (length >= sizeof directory)
            return -ENAMETOOLONG;
        path = directory;
        format = KVSPACE_TEXT_STRICT;
    }
    if (create) {
        int status = kvspaceDeleteTree(space, path, length, key.parent, format);
        if (status && status != -ENOENT)
            return status;
        status = kvspaceMakeIndex(space, path, length, key.parent, format);
        if (status)
            return status;
    }
    return kvspaceAnchorOf(space, path, length, key.parent, format, anchor);
}

static int start_group(void *space, HostKey key, const char *type, bool array, kvspace_anchor_t *anchor) {
    int status = group_anchor(space, key, anchor, true);
    return status ? status : store_member(space, key, "[", array, type);
}

static int read_group_member(void *space, HostKey key, KVLangSlot *slot) {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, &key.member, 1, key.parent, KVSPACE_KEY_SEGMENTS, &offset);
    if (status)
        return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    slot->type.length = kvlangXvalueAttrLangtype(wire, &slot->type.data);
    slot->body = (KVLangSlice){wire + KVSPACE_XVALUE_HEAD_LEN, ((const kvspaceXvalueHead *)wire)->bodylen};
    return slot->type.length ? 0 : -EBADMSG;
}

#define KVLANG_HOST_KERNELS
#include "rwkernel_entries.h"

static bool accepts_type(const char *choices, KVLangSlice actual) {
    while (*choices) {
        size_t length = strcspn(choices, "|");
        if (length == actual.length && !memcmp(choices, actual.data, length))
            return true;
        if (length > 2 && !strncmp(choices, "[]", 2) && actual.length && actual.data[0] == '[') {
            const uint8_t *end = memchr(actual.data, ']', actual.length);
            if (end && !memchr(actual.data, ',', end - actual.data) &&
                actual.length - (end + 1 - actual.data) == length - 2 && !memcmp(choices + 2, end + 1, length - 2))
                return true;
        }
        choices += length;
        if (*choices)
            ++choices;
    }
    return false;
}

static int dispatch(HostCall *call, KVLangSlice name) {
    for (size_t i = 0; i < sizeof host_kernels / sizeof *host_kernels; ++i) {
        const HostKernel *kernel = &host_kernels[i];
        if (!slot_is(name, kernel->name))
            continue;
        int reads = call->reads;
        if (kernel->reads < 0 ? reads < -kernel->reads - 1 : reads != kernel->reads)
            return -EINVAL;
        if (call->writes > (unsigned)kernel->writes || (kernel->writes && !call->writes))
            return -EINVAL;
        unsigned count = abs(kernel->reads);
        for (unsigned index = 0; index < call->reads; ++index) {
            const char *type = kernel->signature[index < count ? index : count - 1];
            HostOperand *input = &call->inputs[index];
            if (!accepts_type(type, input->value.type))
                return -EINVAL;
            if (*input->value.type.data != '\'' && !slot_is(input->value.type, "map")) {
                int status = decode_text(input);
                if (status)
                    return status;
            }
        }
        for (unsigned index = 0; index < call->writes; ++index) {
            KVLangSlice type = call->outputs[index].value.type;
            if (type.length && !accepts_type(kernel->signature[count + index], type))
                return -EINVAL;
        }
        return kernel->execute(call);
    }
    return -ENOSYS;
}

static int service(KVLangRuntime *runtime, uint64_t identifier, const char *connection) {
    KVLangSlot operation;
    int status = bindhostoperand(runtime, identifier, 0, &operation, NULL);
    if (status)
        return status;
    const uint8_t *header = operation.body.data;
    unsigned reads = header[0] | header[1] << 8;
    unsigned writes = header[2] | header[3] << 8;
    KVLangSlice name = {header + 5, operation.body.length - 5};
    HostOperand *slots = calloc(reads + writes + 1, sizeof *slots);
    if (!slots)
        return completehostcall(runtime, identifier, -ENOMEM);
    HostCall call = {runtime->kvspace, identifier, connection, reads, writes, slots, slots + reads};
    for (unsigned i = 0; !status && i < reads + writes; ++i) {
        int column = i < reads ? -(int)i - 1 : (int)(i - reads + 1);
        status = bindhostoperand(runtime, identifier, column, &slots[i].value, slots[i].key);
    }
    if (!status)
        status = dispatch(&call, name);
    for (unsigned i = 0; i < reads; ++i)
        free(slots[i].text);
    free(slots);
    return completehostcall(runtime, identifier, status);
}

static int run(KVLangRuntime *runtime, uint64_t identifier, const char *connection) {
    int status = 0;
    while (!status) {
        status = runvthread(runtime, identifier);
        if (status == KVLANG_HOST)
            status = service(runtime, identifier, connection);
    }
    return status == KVLANG_DONE ? 0 : status;
}

int main(int count, char **arguments) {
    if (count != 4 || (strcmp(arguments[1], "run") && strcmp(arguments[1], "resume"))) {
        fprintf(stderr, "usage: kvlang run <connection> /lib/function | kvlang resume <connection> <vid>\n");
        return 2;
    }
    KVLangRuntime runtime = {.kvspace = kvspaceConnect(arguments[2])};
    if (!runtime.kvspace)
        return 1;
    const char *entry = arguments[3];
    uint64_t identifier = 0;
    int status;
    if (!strcmp(arguments[1], "run")) {
        status = strncmp(entry, "/lib/", 5) ? -EINVAL : createvthread(&runtime, entry + 5, NULL, 0, 0, &identifier);
    } else {
        char *end;
        errno = 0;
        identifier = strtoull(entry, &end, 10);
        status = errno || *end || *entry < '1' || *entry > '9' ? -EINVAL : 0;
    }
    if (!status) {
        fprintf(stderr, "vid=%" PRIu64 "\n", identifier);
        status = run(&runtime, identifier, arguments[2]);
    }
    if (status)
        fprintf(stderr, "kvlang %s %s: %s\n", arguments[1], entry, strerror(-status));
    unloadrwkernels(&runtime);
    kvspaceClose(runtime.kvspace);
    return status ? 1 : 0;
}
