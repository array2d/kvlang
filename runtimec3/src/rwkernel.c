#define _POSIX_C_SOURCE 200809L
#include "kvlang_runtime.h"

#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef void (*Entry)(const uint64_t *, uint64_t *);

typedef struct RWKernel {
    const char *name;
    uint16_t read_count;
    uint16_t write_count;
    Entry entry;
    void *module;
    struct RWKernel *next;
} RWKernel;

static void add(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] + reads[1]; }
static void subtract(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] - reads[1]; }
static void multiply(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] * reads[1]; }
static void copy(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0]; }
static void print_integer(const uint64_t *reads, uint64_t *writes) {
    (void)writes;
    printf("%" PRId64 "\n", (int64_t)reads[0]);
}

static const RWKernel builtins[] = {
    {"_add", 2, 1, add, NULL, NULL},
    {"_copy", 1, 1, copy, NULL, NULL},
    {"_mul", 2, 1, multiply, NULL, NULL},
    {"_println", 1, 0, print_integer, NULL, NULL},
    {"_sub", 2, 1, subtract, NULL, NULL},
};

static const RWKernel *lookup(const KVLangRuntime *runtime, const char *name) {
    for (const RWKernel *kernel = runtime->kernels; kernel; kernel = kernel->next)
        if (strcmp(kernel->name, name) == 0)
            return kernel;
    for (size_t index = 0; index < sizeof builtins / sizeof builtins[0]; ++index)
        if (strcmp(builtins[index].name, name) == 0)
            return &builtins[index];
    return NULL;
}

static int open_image(const uint8_t *image, size_t length, void **module) {
    char path[] = "/tmp/kvlang-kernel-XXXXXX";
    int descriptor = mkstemp(path);
    if (descriptor < 0)
        return -errno;
    int status = 0;
    while (length) {
        ssize_t written = write(descriptor, image, length);
        if (written <= 0) {
            status = written < 0 ? -errno : -EIO;
            break;
        }
        image += written;
        length -= (size_t)written;
    }
    if (close(descriptor) && !status)
        status = -errno;
    if (!status) {
        *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!*module)
            status = -ENOEXEC;
    }
    unlink(path);
    return status;
}

int loadrwkernel(KVLangRuntime *runtime, const char *artifact) {
    const char prefix[] = "/rwkernel/llvm/";
    if (strncmp(artifact, prefix, sizeof prefix - 1))
        return -EINVAL;
    const char *name = artifact + sizeof prefix - 1;
    const char *symbol = strrchr(artifact, '/') + 1;
    if (*symbol != '_' || !symbol[1] || !strcmp(name, "_return"))
        return -EINVAL;
    if (lookup(runtime, name))
        return -EEXIST;

    uint64_t offset;
    int status = kvspaceResolveOffset(runtime->kvspace, artifact, NULL, &offset);
    if (status)
        return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(runtime->kvspace) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    const uint8_t *type;
    uint16_t size = kvlangXvalueAttrLangtype(wire, &type);
    char expected[32];
    int length = snprintf(expected, sizeof expected, "[%" PRIu64 "]uint8", head->bodylen);
    if (size != length || memcmp(type, expected, size))
        return -EBADMSG;

    void *module = NULL;
    status = open_image(wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen, &module);
    if (status)
        return status;
    const uint16_t *parameters = dlsym(module, "kvlang_parameters");
    Entry entry = (Entry)dlsym(module, symbol);
    if (!entry || !parameters || parameters[1] != 1) {
        dlclose(module);
        return -ENOEXEC;
    }
    RWKernel *kernel = malloc(sizeof *kernel + strlen(name) + 1);
    if (!kernel) {
        dlclose(module);
        return -ENOMEM;
    }
    char *owned_name = strcpy((char *)(kernel + 1), name);
    *kernel = (RWKernel){owned_name, parameters[0], parameters[1], entry, module, runtime->kernels};
    runtime->kernels = kernel;
    return 0;
}

void unloadrwkernels(KVLangRuntime *runtime) {
    while (runtime->kernels) {
        RWKernel *kernel = runtime->kernels;
        runtime->kernels = kernel->next;
        dlclose(kernel->module);
        free(kernel);
    }
}

int launchrwkernel(const KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count) {
    const RWKernel *kernel = lookup(runtime, name);
    if (!kernel)
        return -ENOENT;
    if (kernel->read_count != read_count || kernel->write_count != write_count ||
        (read_count && !reads) || (write_count && !writes))
        return -EINVAL;
    kernel->entry(reads, writes);
    return 0;
}
