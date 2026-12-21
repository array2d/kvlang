#define _DEFAULT_SOURCE
#include "kvlang_runtime.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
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
    struct RWKernel *next;
    Source *sources;
} RWKernel;

typedef struct RWKernelPage {
    uint8_t *bytes;
    size_t used;
    size_t capacity;
    RWKernel *kernels;
    struct RWKernelPage *next;
} RWKernelPage;

static const char prefix[] = "/rwkernel/llvm/";

static void add(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] + reads[1]; }
static void copy(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0]; }
static void multiply(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] * reads[1]; }
static void subtract(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] - reads[1]; }
static void negate(const uint64_t *reads, uint64_t *writes) { writes[0] = 0 - reads[0]; }
static void equal(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] == reads[1]; }
static void not_equal(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] != reads[1]; }
static void less_than(const uint64_t *reads, uint64_t *writes) { writes[0] = (int64_t)reads[0] < (int64_t)reads[1]; }
static void less_or_equal(const uint64_t *reads, uint64_t *writes) { writes[0] = (int64_t)reads[0] <= (int64_t)reads[1]; }
static void greater_than(const uint64_t *reads, uint64_t *writes) { writes[0] = (int64_t)reads[0] > (int64_t)reads[1]; }
static void greater_or_equal(const uint64_t *reads, uint64_t *writes) { writes[0] = (int64_t)reads[0] >= (int64_t)reads[1]; }
static void logical_not(const uint64_t *reads, uint64_t *writes) { writes[0] = !reads[0]; }
static void logical_and(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] && reads[1]; }
static void logical_or(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] || reads[1]; }
static void bitwise_and(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] & reads[1]; }
static void bitwise_or(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] | reads[1]; }
static void bitwise_exclusive_or(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] ^ reads[1]; }
static void shift_left(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[0] << (reads[1] & 63); }
static void shift_right(const uint64_t *reads, uint64_t *writes) { writes[0] = (int64_t)reads[0] >> (reads[1] & 63); }
static void divide(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[1] == UINT64_MAX ? 0 - reads[0] : (int64_t)reads[0] / (int64_t)reads[1]; }
static void modulo(const uint64_t *reads, uint64_t *writes) { writes[0] = reads[1] == UINT64_MAX ? 0 : (int64_t)reads[0] % (int64_t)reads[1]; }

static const RWKernel builtins[] = {
    {"_add", 2, 1, add, NULL, NULL},
    {"_copy", 1, 1, copy, NULL, NULL},
    {"_mul", 2, 1, multiply, NULL, NULL},
    {"_sub", 2, 1, subtract, NULL, NULL},
    {"_neg", 1, 1, negate, NULL, NULL},
    {"_eq", 2, 1, equal, NULL, NULL},
    {"_neq", 2, 1, not_equal, NULL, NULL},
    {"_lt", 2, 1, less_than, NULL, NULL},
    {"_le", 2, 1, less_or_equal, NULL, NULL},
    {"_gt", 2, 1, greater_than, NULL, NULL},
    {"_ge", 2, 1, greater_or_equal, NULL, NULL},
    {"_not", 1, 1, logical_not, NULL, NULL},
    {"_and", 2, 1, logical_and, NULL, NULL},
    {"_or", 2, 1, logical_or, NULL, NULL},
    {"_bitand", 2, 1, bitwise_and, NULL, NULL},
    {"_bitor", 2, 1, bitwise_or, NULL, NULL},
    {"_bitxor", 2, 1, bitwise_exclusive_or, NULL, NULL},
    {"_shl", 2, 1, shift_left, NULL, NULL},
    {"_shr", 2, 1, shift_right, NULL, NULL},
    {"_div", 2, 1, divide, NULL, NULL},
    {"_mod", 2, 1, modulo, NULL, NULL},
};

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

static void release_page(RWKernelPage **link) {
    RWKernelPage *page = *link;
    *link = page->next;
    while (page->kernels) {
        RWKernel *kernel = page->kernels;
        page->kernels = kernel->next;
        release_kernel(kernel);
    }
    munmap(page->bytes, page->capacity);
    free(page);
}

static int place_code(KVLangRuntime *runtime, RWKernel *kernel, const uint8_t *code, size_t length) {
    RWKernelPage **link = &runtime->pages;
    while (*link && (*link)->capacity - (*link)->used < length)
        link = &(*link)->next;
    RWKernelPage *page = *link;
    if (!page) {
        size_t page_size = (size_t)getpagesize();
        page = calloc(1, sizeof *page);
        if (!page)
            return -ENOMEM;
        page->capacity = (length + page_size - 1) / page_size * page_size;
        page->bytes = mmap(NULL, page->capacity, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page->bytes == MAP_FAILED) {
            int status = -errno;
            free(page);
            return status;
        }
        *link = page;
    } else if (mprotect(page->bytes, page->capacity, PROT_READ | PROT_WRITE)) {
        return -errno;
    }
    uint8_t *entry = page->bytes + page->used;
    memcpy(entry, code, length);
    __builtin___clear_cache((char *)entry, (char *)entry + length);
    if (mprotect(page->bytes, page->capacity, PROT_READ | PROT_EXEC)) {
        int status = -errno;
        release_page(link);
        return status;
    }
    page->used += (length + 15) & ~(size_t)15;
    kernel->entry = (Entry)entry;
    kernel->next = page->kernels;
    page->kernels = kernel;
    return 0;
}

static int load_code(KVLangRuntime *runtime, const char *name, const RWKernel **result) {
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    if (*name == '/' || *symbol != '_' || !symbol[1] ||
        !strcmp(name, "_return") || !strcmp(name, "_goto") || !strcmp(name, "_branch"))
        return -EINVAL;
    char artifact[1024];
    int size = snprintf(artifact, sizeof artifact, "%s%s", prefix, name);
    if (size < 0 || (size_t)size >= sizeof artifact)
        return -ENAMETOOLONG;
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
    if (!status)
        status = place_code(runtime, kernel, wire + KVSPACE_XVALUE_HEAD_LEN, code_length);
    if (status) {
        release_kernel(kernel);
        return status;
    }
    if (result)
        *result = kernel;
    return 0;
}

static int bind_kernel(KVLangRuntime *runtime, const char *name, const RWKernel **result) {
    for (size_t index = 0; index < sizeof builtins / sizeof builtins[0]; ++index) {
        if (!strcmp(builtins[index].name, name)) {
            if (!result)
                return -EEXIST;
            *result = &builtins[index];
            return 0;
        }
    }
    for (RWKernelPage **page = &runtime->pages; *page; page = &(*page)->next) {
        RWKernel **link = &(*page)->kernels;
        while (*link && strcmp((*link)->name, name))
            link = &(*link)->next;
        RWKernel *kernel = *link;
        if (!kernel)
            continue;
        int status = check_ctimes(runtime->kvspace, kernel->sources);
        if (!status) {
            if (!result)
                return -EEXIST;
            *result = kernel;
            return 0;
        }
        *link = kernel->next;
        release_kernel(kernel);
        if (!(*page)->kernels)
            release_page(page);
        if (status != -ESTALE)
            return status;
        break;
    }
    return load_code(runtime, name, result);
}

static int acquire(KVLangRuntime *runtime) {
    return __atomic_exchange_n(&runtime->active, 1, __ATOMIC_ACQUIRE);
}

static int release(KVLangRuntime *runtime, int status) {
    __atomic_store_n(&runtime->active, 0, __ATOMIC_RELEASE);
    return status;
}

int loadrwkernel(KVLangRuntime *runtime, const char *artifact) {
    if (strncmp(artifact, prefix, sizeof prefix - 1))
        return -EINVAL;
    if (acquire(runtime))
        return -EBUSY;
    return release(runtime, bind_kernel(runtime, artifact + sizeof prefix - 1, NULL));
}

int unloadrwkernels(KVLangRuntime *runtime) {
    if (acquire(runtime))
        return -EBUSY;
    while (runtime->pages)
        release_page(&runtime->pages);
    return release(runtime, 0);
}

int launchrwkernelbatch(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, size_t rows) {
    if (!rows || (read_count && !reads) || (write_count && !writes))
        return -EINVAL;
    size_t width = read_count > write_count ? read_count : write_count;
    if (width && rows > SIZE_MAX / sizeof(uint64_t) / width)
        return -EOVERFLOW;
    if (rows > 1 && read_count) {
        uintptr_t input = (uintptr_t)reads, output = (uintptr_t)writes;
        if (input <= output ? output - input < rows * read_count * sizeof *reads
                            : input - output < rows * write_count * sizeof *writes)
            return -EINVAL;
    }
    if (acquire(runtime))
        return -EBUSY;
    const RWKernel *kernel;
    int status = bind_kernel(runtime, name, &kernel);
    if (status)
        return release(runtime, status);
    if (kernel->read_count != read_count || kernel->write_count != write_count)
        return release(runtime, -EINVAL);
    Entry entry = kernel->entry;
    if (entry == divide || entry == modulo)
        for (size_t row = 0; row < rows; ++row)
            if (!reads[row * read_count + 1])
                return release(runtime, -EDOM);
    const uint64_t *input = read_count ? reads : writes;
    for (size_t row = 0; row < rows; ++row)
        entry(input + row * read_count, writes + row * write_count);
    return release(runtime, 0);
}

int launchrwkernel(KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count) {
    return launchrwkernelbatch(runtime, name, reads, read_count, writes, write_count, 1);
}
