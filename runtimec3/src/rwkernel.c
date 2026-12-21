#define _DEFAULT_SOURCE
#include "kvlang_runtime.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef void (*Entry)(const uint64_t *, uint64_t *);

typedef struct {
    char architecture[8];
    uint16_t read_count;
    uint16_t write_count;
    uint32_t ctimes_length;
} KernelHeader;

typedef struct RWKernel {
    const char *name;
    uint16_t read_count;
    uint16_t write_count;
    Entry entry;
    size_t code_length;
    struct RWKernel *next;
    uint32_t ctimes_length;
} RWKernel;

static void add(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] + reads[1]; }
static void subtract(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] - reads[1]; }
static void multiply(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] * reads[1]; }
static void copy(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0]; }

static const RWKernel builtins[] = {
    {"_add", 2, 1, add, 0, NULL, 0},
    {"_copy", 1, 1, copy, 0, NULL, 0},
    {"_mul", 2, 1, multiply, 0, NULL, 0},
    {"_sub", 2, 1, subtract, 0, NULL, 0},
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

static int check_ctimes(void *kvspace, const uint8_t *record, size_t length) {
    const uint8_t *end = record + length;
    while (record < end) {
        if ((size_t)(end - record) <= sizeof(int64_t))
            return -ENOEXEC;
        const uint8_t *key = record + sizeof(int64_t);
        const uint8_t *terminator = memchr(key, 0, end - key);
        if (!terminator || terminator == key)
            return -ENOEXEC;
        uint64_t offset;
        int status = kvspaceResolveOffset(kvspace, (const char *)key, NULL, &offset);
        if (status)
            return status == -ENOENT ? -ESTALE : status;
        const uint8_t *wire = kvspaceXvalueInProcessAddress(kvspace) + offset;
        const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
        const uint8_t *type;
        if (head->bodylen != sizeof(int64_t) || kvlangXvalueAttrLangtype(wire, &type) != 5 ||
            memcmp(type, "int64", 5))
            return -EBADMSG;
        if (memcmp(record, wire + KVSPACE_XVALUE_HEAD_LEN, sizeof(int64_t)))
            return -ESTALE;
        record = terminator + 1;
    }
    return 0;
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

#if defined(__aarch64__)
    static const char architecture[8] = "aarch64";
#elif defined(__x86_64__)
    static const char architecture[8] = "x86_64";
#else
#error Unsupported processor
#endif
    const uint8_t *body = wire + KVSPACE_XVALUE_HEAD_LEN;
    KernelHeader header;
    if (head->bodylen <= sizeof header)
        return -ENOEXEC;
    memcpy(&header, body, sizeof header);
    if (memcmp(header.architecture, architecture, sizeof architecture) || !header.write_count)
        return -ENOEXEC;

    const uint8_t *ctimes = body + sizeof header;
    if (!header.ctimes_length || header.ctimes_length >= head->bodylen - sizeof header)
        return -ENOEXEC;
    status = check_ctimes(runtime->kvspace, ctimes, header.ctimes_length);
    if (status)
        return status;
    char source[4096];
    int written = snprintf(source, sizeof source, "/lib/%.*s%s/‥ctime", (int)(symbol - name), name, symbol + 1);
    if (written < 0 || (size_t)written >= sizeof source ||
        strcmp(source, (const char *)ctimes + sizeof(int64_t)))
        return -ENOEXEC;
    const size_t code_length = head->bodylen - sizeof header - header.ctimes_length;
    RWKernel *kernel = malloc(sizeof *kernel + header.ctimes_length + strlen(name) + 1);
    if (!kernel)
        return -ENOMEM;
    void *code = mmap(NULL, code_length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        status = -errno;
        free(kernel);
        return status;
    }
    memcpy(code, ctimes + header.ctimes_length, code_length);
    __builtin___clear_cache(code, (char *)code + code_length);
    if (mprotect(code, code_length, PROT_READ | PROT_EXEC)) {
        status = -errno;
        munmap(code, code_length);
        free(kernel);
        return status;
    }
    memcpy(kernel + 1, ctimes, header.ctimes_length);
    char *owned_name = strcpy((char *)(kernel + 1) + header.ctimes_length, name);
    *kernel = (RWKernel){owned_name, header.read_count, header.write_count, (Entry)code,
                         code_length, runtime->kernels, header.ctimes_length};
    runtime->kernels = kernel;
    return 0;
}

void unloadrwkernels(KVLangRuntime *runtime) {
    while (runtime->kernels) {
        RWKernel *kernel = runtime->kernels;
        runtime->kernels = kernel->next;
        munmap((void *)kernel->entry, kernel->code_length);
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
    int status = check_ctimes(runtime->kvspace, (const uint8_t *)(kernel + 1), kernel->ctimes_length);
    if (status)
        return status;
    kernel->entry(reads, writes);
    return 0;
}
