// def rwkernel networld/proc/_exec(*'[int64]'[]char/utf32 #arguments, *'[int64]'[]char/utf32 #environment) -> (uint8 #code, []uint8|[]char/utf32 #output, []uint8|[]char/utf32 #error)
#include "kvlang_runtime.h"

#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

static int read_arguments(HostCall *call, int column, char ***values) {
    kvspace_anchor_t anchor;
    int status = group_anchor(call->space, call->inputs[column].key, &anchor);
    if (status)
        return status;
    for (unsigned i = 0; ; ++i) {
        char name[32];
        snprintf(name, sizeof name, "[%u]", i);
        HostOperand input = {0};
        status = group_member(call->space, &anchor, name, &input.value);
        if (status == -ENOENT)
            return 0;
        if (status || !slot_string(input.value))
            return -EINVAL;
        char **next = realloc(*values, (i + 2) * sizeof *next);
        if (!next)
            return -ENOMEM;
        *values = next;
        status = decode_text(&input);
        next[i] = input.text;
        next[i + 1] = NULL;
        if (status || strlen(input.text) != input.length)
            return -EINVAL;
    }
}

typedef struct {
    int handles[2];
    uint8_t *data;
    size_t size;
} Capture;

static int collect_streams(Capture *streams) {
    struct pollfd descriptors[2];
    int active = 0;
    for (int i = 0; i < 2; ++i) {
        descriptors[i] = (struct pollfd){streams[i].handles[0], POLLIN, 0};
        active += descriptors[i].fd >= 0;
    }
    while (active) {
        if (poll(descriptors, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        for (int i = 0; i < 2; ++i) {
            if (!descriptors[i].revents)
                continue;
            uint8_t bytes[16384];
            ssize_t count = read(descriptors[i].fd, bytes, sizeof bytes);
            if (count < 0) {
                if (errno == EINTR)
                    continue;
                return -errno;
            }
            if (!count) {
                descriptors[i].fd = -1;
                --active;
                continue;
            }
            Capture *stream = &streams[i];
            if (stream->size + count > UINT32_MAX)
                return -EOVERFLOW;
            uint8_t *data = realloc(stream->data, stream->size + count);
            if (!data)
                return -ENOMEM;
            memcpy(data + stream->size, bytes, count);
            stream->size += count;
            stream->data = data;
        }
    }
    return 0;
}

static int spawn_process(HostCall *call, char **arguments, char **environment) {
    Capture streams[2] = {{.handles = {-1, -1}}, {.handles = {-1, -1}}};
    posix_spawn_file_actions_t actions;
    int status = posix_spawn_file_actions_init(&actions);
    if (status)
        return -status;
    for (int i = 0; !status && i < 2; ++i) {
        if (call->writes <= (unsigned)i + 1 || !call->outputs[i + 1].key[0])
            continue;
        int *handles = streams[i].handles;
        if (pipe(handles))
            status = errno;
        if (!status)
            status = posix_spawn_file_actions_addclose(&actions, handles[0]);
        if (!status)
            status = posix_spawn_file_actions_adddup2(&actions, handles[1], i + 1);
        if (!status)
            status = posix_spawn_file_actions_addclose(&actions, handles[1]);
    }
    pid_t child;
    bool started = !status && arguments && !posix_spawnp(&child, arguments[0], &actions, NULL, arguments,
                                                          environment ? environment : environ);
    posix_spawn_file_actions_destroy(&actions);
    for (int i = 0; i < 2; ++i)
        if (streams[i].handles[1] >= 0)
            close(streams[i].handles[1]);
    status = started ? collect_streams(streams) : -status;
    for (int i = 0; i < 2; ++i)
        if (streams[i].handles[0] >= 0)
            close(streams[i].handles[0]);
    uint8_t code = 127;
    if (started) {
        int result;
        while (waitpid(child, &result, 0) < 0)
            if (errno != EINTR) {
                status = -errno;
                break;
            }
        if (!status)
            code = WIFEXITED(result) ? WEXITSTATUS(result) : 128 + WTERMSIG(result);
    }
    if (!status)
        status = put_result(call, 0, "uint8", &code, 1);
    for (unsigned i = 0; i < 2; ++i) {
        Capture stream = streams[i];
        if (!status && i + 1 < call->writes && call->outputs[i + 1].key[0]) {
            HostOperand *output = &call->outputs[i + 1];
            if (slot_is(output->value.type, "[]char/utf32"))
                status = store_text(call->space, output->key, stream.data ? (char *)stream.data : "", stream.size);
            else
                status = put_result(call, i + 1, "[]uint8", stream.data, stream.size);
        }
        free(stream.data);
    }
    return status;
}

static int rwkernel_networld_proc_exec(HostCall *call) {
    char **vectors[2] = {NULL, NULL};
    int status = read_arguments(call, 0, &vectors[0]);
    if (!status)
        status = read_arguments(call, 1, &vectors[1]);
    if (!status)
        status = spawn_process(call, vectors[0], vectors[1]);
    for (int i = 0; i < 2; ++i) {
        for (char **item = vectors[i]; item && *item; ++item)
            free(*item);
        free(vectors[i]);
    }
    return status;
}
