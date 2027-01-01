#define _GNU_SOURCE
#include "rwkernel_slot.h"
#include <kvlang/layout.h>
#include <kvlang/v9.h>
#include <kvlangxvalue/char_codec.h>
#include <kvlangxvalue/key.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    KVLangSlot value;
    KVLangBinding binding;
    char *text;
    size_t length;
} HostOperand;

typedef struct {
    void *space;
    LayoutLibrary *library;
    const char *connection;
    unsigned reads, writes;
    HostOperand *inputs, *outputs;
    struct HostNetwork *network;
    struct HostWindow *window;
    struct HostMusic *music;
    uint64_t identifier;
    KVLangSlice name;
} HostCall;

typedef struct {
    const char *name;
    int reads, writes;
    const char **signature;
    int (*execute)(HostCall *);
    const char *digest;
} HostKernel;

static bool vector_of(KVLangSlice type, const char *element) {
    const uint8_t *end = memchr(type.data, ']', type.length);
    return end && type.data[0] == '[' && !memchr(type.data, ',', end - type.data) &&
           slot_is((KVLangSlice){end + 1, type.length - (end + 1 - type.data)}, element);
}

static int decode_array(HostOperand *operand) {
    NdarrayShape shape;
    int status = ndarray_inspect(operand->value, NULL, &shape);
    if (status) return status;
    FILE *stream = open_memstream(&operand->text, &operand->length);
    if (!stream) return -errno;
    fputc('[', stream);
    for (size_t index = 0; index < shape.elements; ++index) {
        char text[64];
        size_t length;
        const uint8_t *body = operand->value.body.data + index * shape.width;
        if (!kvlangXvalueTextFromBytes(shape.element, strlen(shape.element), body, shape.width,
                                       text, sizeof text, &length, NULL)) {
            status = -EINVAL;
            break;
        }
        if (index) fputc(',', stream);
        fwrite(text, 1, length, stream);
    }
    fputc(']', stream);
    if (ferror(stream)) status = -EIO;
    return fclose(stream) ? -EIO : status;
}

static int decode_text(HostOperand *operand) {
    KVLangSlot value = operand->value;
    bool bytes = vector_of(value.type, "uint8") || vector_of(value.type, "char/utf8") || vector_of(value.type, "char/ascii");
    if (*value.type.data == '[' && !bytes && !slot_string(value))
        return decode_array(operand);
    size_t capacity = value.body.length + 64;
    operand->text = malloc(capacity);
    if (!operand->text)
        return -ENOMEM;
    if (bytes) {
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
    if (index >= call->writes || !call->outputs[index].binding.path.length)
        return 0;
    HostOperand *output = &call->outputs[index];
    if (output->value.type.length && !slot_is(output->value.type, type))
        return -EINVAL;
    if (length > UINT32_MAX)
        return -EOVERFLOW;
    KVLangSlice path = output->binding.path;
    return slot_write(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, data, length, type);
}

static int put_integer(HostCall *call, int64_t value) {
    return put_result(call, 0, "int64", &value, sizeof value);
}

static int put_boolean(HostCall *call, uint8_t value) {
    return put_result(call, 0, "bool", &value, 1);
}

typedef struct {
    KVLangSlice root;
    const kvspace_anchor_t *parent;
    kvspace_segment_t member;
} HostKey;

static HostKey integer_member(const kvspace_anchor_t *parent, const int64_t *index) {
    return (HostKey){.parent = parent, .member = {index, sizeof *index, KVSPACE_INT64, 0}};
}

static HostKey string_member(const kvspace_anchor_t *parent, const char *name) {
    return (HostKey){.parent = parent, .member = {name, strlen(name), KVSPACE_STRING, 0}};
}

static int store_member(void *space, HostKey key, const void *data, size_t length, const char *type) {
    if (length > UINT32_MAX)
        return -EOVERFLOW;
    return slot_write(space, key.root.data ? (const void *)key.root.data : &key.member,
                      key.root.data ? key.root.length : 1, key.parent,
                      key.root.data ? KVSPACE_KEY_BINARY : KVSPACE_KEY_SEGMENTS, data, length, type);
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

static int put_text_at(HostCall *call, unsigned index, const char *text, size_t length) {
    HostOperand *output = &call->outputs[index];
    if (!output->binding.path.length)
        return 0;
    if (output->value.type.length && !slot_is(output->value.type, "[]char/utf32"))
        return -EINVAL;
    return store_text(call->space, (HostKey){.root = output->binding.path}, text, length);
}

static int put_text(HostCall *call, const char *text, size_t length) {
    return put_text_at(call, 0, text, length);
}

static KVLangSlice host_payload(const HostOperand *operand) {
    return operand->text ? (KVLangSlice){(const uint8_t *)operand->text, operand->length} : operand->value.body;
}

static int print_values(FILE *stream, const HostCall *call) {
    const HostOperand *separator = call->inputs, *ending = separator + 1;
    flockfile(stream);
    for (unsigned index = 2; index < call->reads; ++index) {
        if (index > 2) fwrite(separator->text, 1, separator->length, stream);
        KVLangSlice payload = host_payload(&call->inputs[index]);
        fwrite(payload.data, 1, payload.length, stream);
    }
    fwrite(ending->text, 1, ending->length, stream);
    int status = fflush(stream) || ferror(stream) ? -EIO : 0;
    funlockfile(stream);
    return status;
}

static bool valid_c_strings(const HostCall *call, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        HostOperand *input = &call->inputs[i];
        if (!input->text && input->value.type.length && vector_of(input->value.type, "uint8") && decode_text(input)) return false;
        if (!input->text || memchr(input->text, 0, input->length)) return false;
    }
    return true;
}

static int write_file(HostCall *call, const char *mode) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    KVLangSlice data = call->inputs[1].value.body;
    FILE *file = fopen(call->inputs[0].text, mode);
    if (!file)
        return put_integer(call, -1);
    size_t written = fwrite(data.data, 1, data.length, file);
    return put_integer(call, fclose(file) || written != data.length ? -1 : (int64_t)written);
}

static int group_anchor(void *space, HostKey key, kvspace_anchor_t *anchor) {
    return kvspaceAnchorOf(space, key.root.data ? (const void *)key.root.data : &key.member,
                           key.root.data ? key.root.length : 1, key.parent,
                           key.root.data ? KVSPACE_KEY_BINARY : KVSPACE_KEY_SEGMENTS, anchor);
}

static int start_group(void *space, HostKey key, const char *type, bool array, kvspace_anchor_t *anchor) {
    key.member.directory = 1;
    int status = kvspaceDeleteTree(space, key.root.data ? (const void *)key.root.data : &key.member,
                                   key.root.data ? key.root.length : 1, key.parent,
                                   key.root.data ? KVSPACE_KEY_BINARY : KVSPACE_KEY_SEGMENTS);
    if (!status) status = store_member(space, key, "[", array, type);
    return status ? status : group_anchor(space, key, anchor);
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

#include "net/connection.h"
#include "opengl/context.h"
#include "device/events.h"
#include "device/music.h"

#define KVLANG_HOST_KERNELS
#include "rwkernel_entries.h"

static bool accepts_type(const char *choices, KVLangSlice actual) {
    while (*choices) {
        size_t length = strcspn(choices, "|");
        if (slot_type_matches((KVLangSlice){(const uint8_t *)choices, length}, actual))
            return true;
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
        int status = check_implementation(call->space, kernel->name, kernel->digest, false);
        if (status) return status;
        int reads = call->reads;
        if (kernel->reads < 0 ? reads < -kernel->reads - 1 : reads != kernel->reads)
            return -EINVAL;
        if (call->writes != (unsigned)kernel->writes)
            return -EINVAL;
        unsigned count = abs(kernel->reads);
        for (unsigned index = 0; index < call->reads; ++index) {
            const char *type = kernel->signature[index < count ? index : count - 1];
            HostOperand *input = &call->inputs[index];
            if (!input->binding.path.length)
                continue;
            if (strcmp(type, "[]bit") && !accepts_type(type, input->value.type))
                return -EINVAL;
            if (*input->value.type.data == '[' && !slot_string_encoding(input->value) &&
                (strcmp(type, "[]bit") || vector_of(input->value.type, "uint8"))) continue;
            if (*input->value.type.data != '\'' && !slot_is(input->value.type, "map") && !slot_is(input->value.type, "index")) {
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

static int bind_operands(void *context, KVLangHostRequest *request, KVLangSlice name, uint16_t reads, uint16_t writes) {
    HostCall *call = context;
    call->name = name;
    call->inputs = calloc(reads + writes + 1, sizeof(HostOperand));
    if (!call->inputs) return -ENOMEM;
    call->outputs = call->inputs + reads;
    call->reads = reads;
    call->writes = writes;
    for (unsigned index = 0; index < call->reads + call->writes; ++index) {
        int column = index < reads ? -(int)index - 1 : (int)(index - reads + 1);
        HostOperand *slot = &call->inputs[index];
        int status = bindhostoperand(request, column, &slot->value, &slot->binding);
        if (status) return status;
    }
    return 0;
}

static int service(KVLangRuntime *runtime, HostCall call) {
    int status = bindhostcall(runtime, call.identifier, bind_operands, &call);
    if (!status) status = dispatch(&call, call.name);
    for (unsigned index = 0; index < call.reads; ++index) free(call.inputs[index].text);
    free(call.inputs);
    return completehostcall(runtime, call.identifier, status);
}

enum { PROGRAM_SIGNATURE = -4098 };

typedef struct {
    void *space;
    char *const *arguments;
    int32_t exit_column;
} Program;

static int bind_program(void *context, int32_t column, KVLangSlice type, uint8_t flags, KVLangSlice path) {
    Program *program = context;
    if (flags & KVLANG_PARAMETER_OPTIONAL) return PROGRAM_SIGNATURE;
    if (column > 0) {
        if (program->exit_column || !slot_is(type, "uint8") ||
            (flags & (KVLANG_PARAMETER_READ_WRITE | KVLANG_PARAMETER_CONDITIONAL_WRITE))) return PROGRAM_SIGNATURE;
        program->exit_column = column;
        return 0;
    }
    static const char argument_type[] = "'[int64]'[]char/utf32";
    if (!program->arguments || !slot_is(type, argument_type)) return PROGRAM_SIGNATURE;
    HostKey group = {.root = path};
    kvspace_anchor_t anchor;
    int status = store_member(program->space, group, NULL, 0, argument_type);
    if (!status) status = group_anchor(program->space, group, &anchor);
    for (int64_t i = 0; !status && program->arguments[i]; ++i) {
        const char *argument = program->arguments[i];
        status = store_text(program->space, integer_member(&anchor, &i), argument, strlen(argument));
    }
    program->arguments = NULL;
    return status;
}

static const char exit_column_key[] = "‥exitcolumn";

static int start_program(KVLangRuntime *runtime, const char *function, char *const *arguments, uint64_t *identifier) {
    Program program = {.space = runtime->kvspace, .arguments = arguments};
    int status = createvthreadwithbinder(runtime, function, bind_program, &program, identifier);
    if (status) return status;
    if (program.arguments && *program.arguments) status = PROGRAM_SIGNATURE;
    if (!status && program.exit_column) {
        kvspace_anchor_t thread;
        status = vthreadanchor(program.space, *identifier, &thread);
        if (!status) status = store_member(program.space, string_member(&thread, exit_column_key),
                                          &program.exit_column, sizeof program.exit_column, "int32");
    }
    if (status) destroyvthread(runtime, *identifier);
    return status;
}

static int program_result(void *space, uint64_t identifier, uint8_t *exit_code) {
    kvspace_anchor_t thread;
    int status = vthreadanchor(space, identifier, &thread);
    if (status) return status;
    KVLangSlot slot;
    status = read_group_member(space, string_member(&thread, exit_column_key), &slot);
    if (status == KVSPACE_MISSING) return 0;
    if (status) return status;
    int32_t column;
    if (!slot_is(slot.type, "int32") || slot.body.length != sizeof column) return -EBADMSG;
    memcpy(&column, slot.body.data, sizeof column);
    if (column <= 0 || !kvlangValidParameterColumn(column)) return -EBADMSG;
    HostKey result = {.parent = &thread, .member = kvlangCoordinate((int32_t[]){0, column})};
    status = read_group_member(space, result, &slot);
    if (status) return status;
    if (!slot_is(slot.type, "uint8") || slot.body.length != 1) return -EBADMSG;
    *exit_code = *slot.body.data;
    return 0;
}

typedef struct LoopCount {
    struct LoopCount *next;
    int64_t ctime;
    uint64_t count;
    uint32_t row;
    char function[];
} LoopCount;

static void compiled_artifact(void *context, const char *path) {
    fprintf(context, "%s\n", path);
}

static void compiler_diagnostic(void *context, const char *level, const char *code,
                                const char *location, const char *message) {
    fprintf(context, "%s: %s: %s [%s]\n", location, level, message, code);
}

static int observe(LoopCount **head, const KVLangV9Compiler *compiler, uint64_t threshold, const KVLangBackedge *backedge) {
    LoopCount *loop = *head;
    while (loop && (loop->row != backedge->row || loop->ctime != backedge->ctime ||
                    strcmp(loop->function, backedge->function)))
        loop = loop->next;
    if (!loop) {
        loop = malloc(sizeof *loop + strlen(backedge->function) + 1);
        if (!loop)
            return -ENOMEM;
        *loop = (LoopCount){.next = *head, .ctime = backedge->ctime, .row = backedge->row};
        strcpy(loop->function, backedge->function);
        *head = loop;
    }
    return ++loop->count == threshold ? compilevthreadloop(compiler, backedge) : 0;
}

typedef struct {
    char **arguments;
    char *const *program_arguments;
    KVLangV9Compiler compiler;
    const char **keys;
    uint16_t reads, writes;
    uint64_t threshold, instruction_limit;
    int channel, report;
    bool call, discard, statistics, limited;
} Invocation;

enum { CHANNEL_LINE = sizeof "-18446744073709551615\n" };

static bool cancelled(int channel, uint64_t identifier) {
    char message[CHANNEL_LINE];
    ssize_t length = recv(channel, message, sizeof message, MSG_PEEK | MSG_DONTWAIT);
    if (length < 3 || message[0] != '-') return false;
    char expected[CHANNEL_LINE];
    int size = snprintf(expected, sizeof expected, "-%" PRIu64 "\n", identifier);
    return length >= size && !memcmp(message, expected, size);
}

static int run(KVLangRuntime *runtime, uint64_t identifier, const Invocation *invocation) {
    char **arguments = invocation->arguments;
    uint64_t remaining_instructions = invocation->instruction_limit;
    int status = 0;
    LoopCount *head = NULL;
    KVLangBackedge backedge;
    HostNetwork network = {0};
    HostWindow window = {0};
    HostMusic music = {0};
    HostCall call = {.space = runtime->kvspace, .library = invocation->compiler.library, .connection = arguments[2],
                     .network = &network, .window = &window, .music = &music, .identifier = identifier};
    while (!status) {
        if (remaining_instructions)
            status = stepvthread(runtime, identifier);
        else if (invocation->threshold || invocation->statistics)
            status = runvthreaduntilbackedge(runtime, identifier, &backedge);
        else
            status = runvthread(runtime, identifier);
#ifdef KVLANG_CUDA_HOST
        if (status == KVLANG_DEVICE) {
            status = kvlang_cuda_service(runtime, arguments[2]);
            if (status) status = interruptvthread(runtime, identifier, status);
            continue;
        }
#endif
        if (status == KVLANG_HOST) {
            status = invocation->channel && cancelled(invocation->channel, identifier) ?
                     completehostcall(runtime, identifier, -ECANCELED) :
                     service(runtime, call);
        } else if (status == KVLANG_BACKEDGE)
            status = observe(&head, &invocation->compiler, invocation->threshold, &backedge);
        if (!status && remaining_instructions && !--remaining_instructions) status = KVLANG_SUSPENDED;
    }
    if (status == KVLANG_SUSPENDED && network.sockets) status = interruptvthread(runtime, identifier, ACTIVE_NETWORK);
    if (status == KVLANG_SUSPENDED && window.handle) status = interruptvthread(runtime, identifier, ACTIVE_WINDOW);
    if (status == KVLANG_SUSPENDED && music_state(&music) != SDL_AUDIO_STOPPED)
        status = interruptvthread(runtime, identifier, ACTIVE_MUSIC);
    int close_status = window_finish(&window, runtime->kvspace);
    if (status == KVLANG_DONE && close_status) status = close_status;
    close_status = music_finish(&music, runtime->kvspace);
    if (status == KVLANG_DONE && close_status) status = close_status;
    network_finish(&network);
    while (head) {
        LoopCount *loop = head;
        head = loop->next;
        if (invocation->statistics)
            fprintf(stderr, "/lib/%s/.text/[%u,0] ctime=%" PRId64 " backedges=%" PRIu64 "\n",
                    loop->function, loop->row, loop->ctime, loop->count);
        free(loop);
    }
    return status == KVLANG_DONE ? 0 : status;
}

static uint64_t positive_integer(const char *value) {
    char *end;
    errno = 0;
    uint64_t number = strtoull(value, &end, 10);
    return errno || *end || *value < '1' || *value > '9' ? 0 : number;
}

static int start_call(KVLangRuntime *runtime, const char *function, const char **keys,
                      uint16_t reads, uint16_t writes, uint64_t *identifier) {
    size_t count = (size_t)reads + writes;
    if (!count) return createvthreadbound(runtime, function, NULL, 0, NULL, 0, identifier);
    KVLangSlice *paths = calloc(count, sizeof *paths + KVLANG_PATH_CAPACITY);
    if (!paths) return -ENOMEM;
    uint8_t *encoded = (uint8_t *)(paths + count);
    int status = 0;
    for (size_t index = 0; index < count; ++index) {
        const char *key = keys[index];
        if (!strcmp(key, "_")) continue;
        if (*key != '/') {
            status = -EINVAL;
            break;
        }
        uint64_t length;
        status = kvspaceKeyEncode(key, strlen(key), NULL, KVSPACE_TEXT_STRICT, encoded,
                                  KVLANG_PATH_CAPACITY, &length);
        if (status) break;
        paths[index] = (KVLangSlice){encoded, length};
        encoded += length;
    }
    if (!status) status = createvthreadbound(runtime, function, paths, reads, paths + reads, writes, identifier);
    free(paths);
    return status;
}

static int execution_report(int descriptor, uint64_t identifier, const char *event, const uint8_t *exit_code) {
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, &previous)) return -errno;
    int written = event ? dprintf(descriptor, "%s %" PRIu64 "\n", event, identifier)
                        : dprintf(descriptor, "done %" PRIu64 " %u\n", identifier, (unsigned)*exit_code);
    int status = written < 0 ? -errno : 0;
    if (sigaction(SIGPIPE, &previous, NULL)) return -errno;
    return status;
}

static int execute(KVLangRuntime *runtime, const Invocation *invocation, const char *entry, uint8_t *exit_code) {
    uint64_t identifier = 0;
    int status;
#ifdef KVLANG_CUDA_HOST
    KVLangDeviceMemory memory;
    kvlang_cuda_attach(runtime, &memory);
#endif
    if (invocation->program_arguments) {
        status = start_program(runtime, entry + 5, invocation->program_arguments, &identifier);
    } else if (invocation->call) {
        status = start_call(runtime, entry + 5, invocation->keys, invocation->reads, invocation->writes, &identifier);
    } else {
        identifier = positive_integer(entry);
        status = identifier ? claimvthread(runtime, identifier) : -EINVAL;
    }
    bool starting = invocation->program_arguments || invocation->call;
    if (!status && invocation->report) {
        status = execution_report(invocation->report, identifier, "started", NULL);
        if (status) {
            int released = starting ? destroyvthread(runtime, identifier) : yieldvthread(runtime, identifier);
            if (released) status = released;
        }
    }
    bool owned = !status;
    if (owned && invocation->discard) {
        status = destroyvthread(runtime, identifier);
    } else if (owned) {
        status = invocation->limited && !invocation->instruction_limit ? KVLANG_SUSPENDED : run(runtime, identifier, invocation);
        if (!status && !invocation->call && !invocation->channel)
            status = program_result(runtime->kvspace, identifier, exit_code);
    }
#ifdef KVLANG_CUDA_HOST
    bool finished = owned && !invocation->discard && status != KVLANG_SUSPENDED &&
                    (memory.mappings || memory.key.path.length || !starting);
    int released = kvlang_cuda_detach(runtime);
    if (finished) {
        int retired = releasevthreaddevices(runtime, identifier);
        if (!released) released = retired;
    }
    if (status >= 0 && released) status = released;
#endif
    if (status == KVLANG_SUSPENDED)
        status = interruptvthread(runtime, identifier, KVLANG_SUSPENDED);
    char location[4096];
    if (status < 0) {
        const char *reason = strerror(-status);
        switch (status) {
            case ACTIVE_WINDOW: reason = "cannot pause with an open window [active-window]"; break;
            case ACTIVE_MUSIC: reason = "cannot suspend a thread with active music [active-music]"; break;
            case ACTIVE_NETWORK: reason = "cannot pause with open network handles [active-network]"; break;
            case PROGRAM_SIGNATURE:
                reason = "run accepts at most one *'[int64]'[]char/utf32 input and one W *uint8 output. "
                         "Use kvlang call for key bindings [program-signature]";
                break;
            case -ENOTCONN: reason = "start kvlang holder for this KVSpace [device-holder]"; break;
            case -EIDRM: reason = "the CUDA allocation is no longer held [stale-device-memory]"; break;
            case -EBUSY: reason = "virtual thread is in use [vthread-busy]"; break;
            case -EMSGSIZE: reason = "input encoding width does not match [n]bit [bit-width]"; break;
            case -EILSEQ: reason = "invalid character encoding [invalid-encoding]"; break;
            case KVLANG_LANGTYPE_MISMATCH: reason = "xvalue/_setlangtype requires matching local storage and a valid target encoding [langtype-mismatch]"; break;
            case -EPROTOTYPE: reason = "_copy requires identical concrete types and shapes [copy-type]"; break;
            case -EXDEV: reason = "tensor storage mismatch, use cuda/_h2d for CUDA or cuda/_d2h for CPU [tensor-storage]"; break;
            case -ENODATA: reason = "required output was not written before return [missing-write]"; break;
            case KVLANG_ASSERTION_FAILED: reason = "_assert condition is false [assertion-failed]"; break;
            case -ENOLINK: reason = "cannot dereference an unbound parameter [unbound-parameter]"; break;
            case -ESTALE: reason = "KVSpace binding or compiled dependency changed. Check that the registered rwkernel sources and headers match this build [stale-entry]"; break;
            case KVLANG_MISSING_ARTIFACT: reason = "function requires a compiled rwkernel for its declared architecture [missing-target-artifact]"; break;
            case -ENOEXEC: reason = "incompatible rwkernel entry or target architecture [invalid-entry]"; break;
        }
        if (owned && !invocation->report && !invocation->channel) fprintf(stderr, "vid=%" PRIu64 "\n", identifier);
        if (owned && !vthreaderrorlocation(runtime, identifier, location))
            fprintf(stderr, "%s: error: %s\n", location, reason);
        else
            fprintf(stderr, "kvlang %s %s: %s\n", invocation->arguments[1], entry, reason);
    }
    if (owned && (!invocation->discard || status)) {
        int handoff = yieldvthread(runtime, identifier);
        if (handoff) {
            fprintf(stderr, "kvlang handoff: %s\n", strerror(-handoff));
            status = handoff;
        }
    }
    if (invocation->report && owned) {
        const char *event = !status ? NULL : status == KVLANG_SUSPENDED ? "paused" : "error";
        int result = execution_report(invocation->report, identifier, event, exit_code);
        if (result) {
            fprintf(stderr, "kvlang execution report vid=%" PRIu64 ": %s\n", identifier, strerror(-result));
            return result;
        }
    } else if (status == KVLANG_SUSPENDED) {
        fprintf(stderr, "paused vid=%" PRIu64 "\n", identifier);
    }
    return status;
}

static int resume_channel(KVLangRuntime *runtime, Invocation *invocation, uint64_t descriptor) {
    if (descriptor < 3 || descriptor > INT_MAX) return -EINVAL;
    if (fcntl((int)descriptor, F_SETFD, FD_CLOEXEC) < 0) return -errno;
    FILE *requests = fdopen((int)descriptor, "r");
    if (!requests) return -errno;
    invocation->channel = (int)descriptor;
    setvbuf(requests, NULL, _IONBF, 0);
    char entry[CHANNEL_LINE];
    uint64_t previous = 0;
    int status = 0;
    while (fgets(entry, sizeof entry, requests)) {
        size_t length = strcspn(entry, "\n");
        if (entry[length] != '\n') {
            status = -EINVAL;
            break;
        }
        entry[length] = 0;
        if (entry[0] == '-' && previous && positive_integer(entry + 1) == previous) {
            previous = 0;
            continue;
        }
        previous = positive_integer(entry);
        if (!previous) {
            status = -EINVAL;
            break;
        }
        int result = execute(runtime, invocation, entry, NULL);
        if (dprintf((int)descriptor, "%s %d\n", entry, result) < 0) {
            status = -errno;
            break;
        }
    }
    if (ferror(requests)) status = -EIO;
    fclose(requests);
    return status;
}

static int report_descriptor(const char *number) {
    uint64_t descriptor = positive_integer(number);
    if (descriptor < 3 || descriptor > INT_MAX) return 0;
    int flags = fcntl((int)descriptor, F_GETFL);
    if (flags < 0 || (flags & O_ACCMODE) == O_RDONLY) return 0;
    return fcntl((int)descriptor, F_SETFD, FD_CLOEXEC) ? 0 : (int)descriptor;
}

int main(int count, char **arguments) {
    static const char pause_option[] = "--pauseafterinstructions=";
    static const char report_option[] = "--executionreportdescriptor=";
    for (int descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; ++descriptor) {
        if (fcntl(descriptor, F_GETFD) < 0) {
            fprintf(stderr, "kvlang: standard descriptor %d is closed [closed-standard-stream]\n", descriptor);
            return 2;
        }
    }
#ifdef KVLANG_CUDA_HOST
    if (count >= 5 && !strcmp(arguments[1], "holder") && !strcmp(arguments[3], "--check")) {
        for (int index = 4; index < count; ++index) {
            int status = kvlang_cuda_check(arguments[2], arguments[index]);
            if (status) {
                fprintf(stderr, "kvlang holder: %s: %s\n", arguments[index], strerror(-status));
                return 1;
            }
        }
        return 0;
    }
    if ((count == 3 || (count == 4 && !strcmp(arguments[3], "--statistics"))) && !strcmp(arguments[1], "holder")) {
        int status = kvlang_cuda_holder(arguments[2], count == 4);
        if (status) fprintf(stderr, "kvlang holder: %s\n", strerror(-status));
        return status ? 1 : 0;
    }
#endif
    bool program = count >= 4 && !strcmp(arguments[1], "run");
    bool call = count >= 4 && !strcmp(arguments[1], "call");
    bool resume = count >= 4 && !strcmp(arguments[1], "resume");
    const char *keys[call ? count : 1];
    Invocation invocation = {.arguments = arguments, .keys = keys, .call = call,
                             .discard = count == 4 && !strcmp(arguments[1], "discard")};
    const char *entry = program || count < 4 ? NULL : arguments[3];
    for (int i = program ? 3 : 4; i < count; ++i) {
        const char *option = arguments[i];
        if (program && !strncmp(option, "/lib/", 5)) {
            entry = option;
            invocation.program_arguments = arguments + i + 1;
            break;
        }
        if (call && !strncmp(option, "--read=", 7) && !invocation.writes && invocation.reads < UINT16_MAX) {
            keys[invocation.reads++] = option + 7;
            continue;
        }
        if (call && !strncmp(option, "--write=", 8) && invocation.writes < UINT16_MAX) {
            keys[invocation.reads + invocation.writes++] = option + 8;
            continue;
        }
        if (!strncmp(option, pause_option, sizeof pause_option - 1) && !invocation.limited &&
            !invocation.threshold && !invocation.statistics) {
            const char *value = option + sizeof pause_option - 1;
            invocation.instruction_limit = positive_integer(value);
            invocation.limited = invocation.instruction_limit || ((program || call) && !strcmp(value, "0"));
            if (invocation.limited) continue;
        }
        if (!strcmp(option, "--statistics") && !invocation.statistics && !invocation.limited) {
            invocation.statistics = true;
            continue;
        }
        if (!strncmp(option, "--hot=", 6) && !invocation.threshold && !invocation.limited) {
            invocation.threshold = positive_integer(option + 6);
            if (invocation.threshold) continue;
        }
        if (!strncmp(option, report_option, sizeof report_option - 1) && !invocation.report) {
            invocation.report = report_descriptor(option + sizeof report_option - 1);
            if (invocation.report) continue;
        }
        fprintf(stderr, "invalid option: %s\n", option);
        return 2;
    }
    if (!entry || (!program && !call && !resume && !invocation.discard) ||
        ((program || call) && (strncmp(entry, "/lib/", 5) || !entry[5]))) {
        fprintf(stderr, "usage: kvlang run <connection> [options] /lib/function [arguments ...]\n"
                        "       kvlang call <connection> /lib/function [--read=<key> ...] [--write=<key> ...] [options]\n"
                        "       kvlang resume <connection> <vid> [options]\n"
                        "       kvlang resume <connection> --channel=<descriptor>\n"
                        "       kvlang discard <connection> <vid>\n"
                        "options: [%s<count> | --hot=<count> --statistics] [%s<number>]\n", pause_option, report_option);
#ifdef KVLANG_CUDA_HOST
        fprintf(stderr, "       kvlang holder <connection> [--statistics | --check <key> ...]\n");
#endif
        return 2;
    }
    setbuf(stdin, NULL);
    KVLangRuntime runtime = {0};
    invocation.compiler = (KVLangV9Compiler){
        .library = kvlangLayoutOpenLibrary(arguments[2], &runtime.kvspace),
        .context = stderr,
        .artifact = compiled_artifact,
        .diagnostic = compiler_diagnostic
    };
    if (!invocation.compiler.library) return 1;
    SDL_SetMainReady();
    int status;
    uint8_t exit_code = 0;
    if (resume && !strncmp(entry, "--channel=", 10)) {
        status = count == 4 ? resume_channel(&runtime, &invocation, positive_integer(entry + 10)) : -EINVAL;
        if (status) fprintf(stderr, "kvlang channel: %s\n", strerror(-status));
    } else {
        status = execute(&runtime, &invocation, entry, &exit_code);
    }
    SDL_Quit();
    int released = unloadrwkernels(&runtime);
    kvlangLayoutCloseLibrary(invocation.compiler.library);
    return status < 0 || released ? 1 : exit_code;
}
