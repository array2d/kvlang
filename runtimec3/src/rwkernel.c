#define _DEFAULT_SOURCE
#include "kvlang_runtime.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef void (*Entry)(const uint64_t *, uint64_t *);

enum { ARCHITECTURE = 3, ARGUMENT_COUNTS = 4, SOURCE_CTIMES = 5 };

typedef struct Source {
    struct Source *next;
    int64_t ctime;
    char key[];
} Source;

typedef struct RWKernel {
    const char *name;
    uint16_t read_count;
    uint16_t write_count;
    Entry entry;
    size_t code_length;
    struct RWKernel *next;
    Source *sources;
} RWKernel;

static void add(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] + reads[1]; }
static void subtract(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] - reads[1]; }
static void multiply(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] * reads[1]; }
static void copy(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0]; }

static const RWKernel builtins[] = {
    {"_add", 2, 1, add, 0, NULL, NULL},
    {"_copy", 1, 1, copy, 0, NULL, NULL},
    {"_mul", 2, 1, multiply, 0, NULL, NULL},
    {"_sub", 2, 1, subtract, 0, NULL, NULL},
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

static void release_kernel(RWKernel *kernel) {
    while (kernel->sources) {
        Source *source = kernel->sources;
        kernel->sources = source->next;
        free(source);
    }
    free(kernel);
}

static int check_ctimes(void *kvspace, const Source *source) {
    for (; source; source = source->next) {
        uint64_t offset;
        int status = kvspaceResolveOffset(kvspace, source->key, NULL, &offset);
        if (status)
            return status == -ENOENT ? -ESTALE : status;
        const uint8_t *wire = kvspaceXvalueInProcessAddress(kvspace) + offset;
        const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
        const uint8_t *type;
        if (head->bodylen != sizeof(int64_t) || kvlangXvalueAttrLangtype(wire, &type) != 5 ||
            memcmp(type, "int64", 5))
            return -EBADMSG;
        if (memcmp(&source->ctime, wire + KVSPACE_XVALUE_HEAD_LEN, sizeof(int64_t)))
            return -ESTALE;
    }
    return 0;
}

static int bind_sources(RWKernel *kernel, const uint8_t *record, size_t length) {
    const uint8_t *end = record + length;
    const char *name = kernel->name;
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    size_t package_length = symbol - name;
    while (record < end) {
        if ((size_t)(end - record) <= sizeof(int64_t))
            return -ENOEXEC;
        const uint8_t *function = record + sizeof(int64_t);
        const uint8_t *terminator = memchr(function, 0, end - function);
        if (!terminator || terminator == function)
            return -ENOEXEC;
        size_t size = terminator - function;
        if (!kernel->sources && (size + 1 != strlen(name) || memcmp(function, name, package_length) ||
                                 strcmp((const char *)function + package_length, symbol + 1)))
            return -ENOEXEC;
        Source *source = malloc(sizeof *source + size + sizeof "/lib//‥ctime");
        if (!source)
            return -ENOMEM;
        memcpy(&source->ctime, record, sizeof source->ctime);
        snprintf(source->key, size + sizeof "/lib//‥ctime", "/lib/%s/‥ctime", function);
        source->next = kernel->sources;
        kernel->sources = source;
        record = terminator + 1;
    }
    return kernel->sources ? 0 : -ENOEXEC;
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
    const uint64_t total = kvspaceXvalueHeadTotalLen(head);
    const size_t code_length = head->bodylen;
    const uint8_t *type, *architecture, *counts, *sources;
    uint16_t architecture_length, counts_length, sources_length;
    uint16_t type_length = kvlangXvalueAttrLangtype(wire, &type);
    char expected[32];
    int length = snprintf(expected, sizeof expected, "[%zu]uint8", code_length);
    if (!code_length || type_length != length || memcmp(type, expected, type_length) ||
        kvspaceXvalueGetAttr(wire, total, ARCHITECTURE, &architecture, &architecture_length) ||
        kvspaceXvalueGetAttr(wire, total, ARGUMENT_COUNTS, &counts, &counts_length) ||
        kvspaceXvalueGetAttr(wire, total, SOURCE_CTIMES, &sources, &sources_length))
        return -EBADMSG;

#if defined(__aarch64__)
    static const char target[] = "aarch64";
#elif defined(__x86_64__)
    static const char target[] = "x86_64";
#else
#error Unsupported processor
#endif
    if (architecture_length != sizeof target - 1 || memcmp(architecture, target, architecture_length) ||
        counts_length != 4 || !(counts[2] | counts[3]))
        return -ENOEXEC;

    RWKernel *kernel = calloc(1, sizeof *kernel + strlen(name) + 1);
    if (!kernel)
        return -ENOMEM;
    kernel->name = strcpy((char *)(kernel + 1), name);
    kernel->read_count = counts[0] | (counts[1] << 8);
    kernel->write_count = counts[2] | (counts[3] << 8);
    status = bind_sources(kernel, sources, sources_length);
    if (!status)
        status = check_ctimes(runtime->kvspace, kernel->sources);
    if (status) {
        release_kernel(kernel);
        return status;
    }
    void *code = mmap(NULL, code_length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        status = -errno;
        release_kernel(kernel);
        return status;
    }
    memcpy(code, wire + KVSPACE_XVALUE_HEAD_LEN, code_length);
    __builtin___clear_cache(code, (char *)code + code_length);
    if (mprotect(code, code_length, PROT_READ | PROT_EXEC)) {
        status = -errno;
        munmap(code, code_length);
        release_kernel(kernel);
        return status;
    }
    kernel->entry = (Entry)code;
    kernel->code_length = code_length;
    kernel->next = runtime->kernels;
    runtime->kernels = kernel;
    return 0;
}

void unloadrwkernels(KVLangRuntime *runtime) {
    while (runtime->kernels) {
        RWKernel *kernel = runtime->kernels;
        runtime->kernels = kernel->next;
        munmap((void *)kernel->entry, kernel->code_length);
        release_kernel(kernel);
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
    int status = check_ctimes(runtime->kvspace, kernel->sources);
    if (status)
        return status;
    kernel->entry(reads, writes);
    return 0;
}
