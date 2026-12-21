#include "kvlang_runtime.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kvspace/kvspace.h>

int rwkernel_time_now(int64_t *nanoseconds);
int rwkernel_println(KVLangRuntime *runtime, uint64_t identifier, uint16_t reads);

static int service(KVLangRuntime *runtime, uint64_t identifier) {
    KVLangSlot operation;
    int status = readhostoperand(runtime, identifier, 0, &operation);
    if (status)
        return status;
    const uint8_t *header = operation.body.data;
    unsigned reads = header[0] | header[1] << 8;
    unsigned writes = header[2] | header[3] << 8;
    const uint8_t *name = header + 5;
    size_t length = operation.body.length - 5;
    int64_t result;
    if (length == strlen("time/_now") && !memcmp(name, "time/_now", length))
        status = !reads && writes == 1 ? rwkernel_time_now(&result) : -EINVAL;
    else if (length == strlen("_println") && !memcmp(name, "_println", length))
        status = !writes ? rwkernel_println(runtime, identifier, reads) : -EINVAL;
    else
        status = -ENOSYS;
    return completehostcall(runtime, identifier, status, writes ? &result : NULL);
}

static int run(KVLangRuntime *runtime, uint64_t identifier) {
    int status = 0;
    while (!status) {
        status = runvthread(runtime, identifier);
        if (status == KVLANG_HOST)
            status = service(runtime, identifier);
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
        status = run(&runtime, identifier);
    }
    if (status)
        fprintf(stderr, "kvlang %s %s: %s\n", arguments[1], entry, strerror(-status));
    unloadrwkernels(&runtime);
    kvspaceClose(runtime.kvspace);
    return status ? 1 : 0;
}
