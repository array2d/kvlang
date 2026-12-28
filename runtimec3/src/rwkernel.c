#define _DEFAULT_SOURCE
#include "kvlang_runtime.h"
#include "rwkernel_slot.h"

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

typedef union { uint64_t bits; double number; } Scalar;

typedef int (*Entry)(const uint64_t *, uint64_t *);

typedef void (*MathFunction)(void);
typedef int (*ComputeEntry)(const uint64_t *, uint64_t *, uint8_t *, const MathFunction *, uint64_t *, struct KVLangTrace *, const uint8_t *);

enum { ARCHITECTURE = 3, SIGNATURE = 4, SOURCE_CTIMES = 5, REGION_BINDINGS = 7, MATH_FUNCTIONS = 8, PUBLICATION = 9, FRAME_LAYOUT = 10 };

typedef struct Source {
    struct Source *next;
    int64_t ctime;
    kvspace_anchor_t directory;
    uint32_t index;
    char name[];
} Source;

typedef struct RWKernel {
    const char *name;
    uint16_t read_count;
    uint16_t write_count;
    uint8_t flags;
    Entry entry;
    ComputeEntry compute;
    const uint8_t *image_end;
    uint16_t frame_words, depth_input, recovery;
    MathFunction *math;
    const uint8_t *signature;
    const char *digest;
    RWKernelArgument (*dispatch)(const uint64_t *, const uint8_t *);
    struct RWKernel *next;
    Source *sources;
    kvspace_anchor_t artifacts, definition;
    int64_t publication;
} RWKernel;

typedef struct RWKernelPage {
    uint8_t *bytes;
    size_t used;
    size_t capacity;
    RWKernel *kernels;
    struct RWKernelPage *next;
} RWKernelPage;

static const char prefix[] = "/rwkernel/llvm/";

#include "rwkernel_entries.h"

static void release_kernel(RWKernel *kernel) {
    while (kernel->sources) {
        Source *source = kernel->sources;
        kernel->sources = source->next;
        free(source);
    }
    free(kernel->math);
    free(kernel);
}

#if defined(__aarch64__)
static const char target[] = "cpu/arm/aarch64";
#elif defined(__x86_64__)
static const char target[] = "cpu/x86/x86_64";
#else
#error Unsupported processor
#endif

static int publication(const uint8_t *wire, uint64_t total, int64_t *timestamp) {
    const uint8_t *architecture, *published;
    uint16_t architecture_length, length;
    if (kvspaceXvalueGetAttr(wire, total, ARCHITECTURE, &architecture, &architecture_length) ||
        kvspaceXvalueGetAttr(wire, total, PUBLICATION, &published, &length) || length != sizeof *timestamp)
        return -EBADMSG;
    if (architecture_length != sizeof target - 1 || memcmp(architecture, target, architecture_length))
        return -ENOEXEC;
    memcpy(timestamp, published, length);
    return 0;
}

static int check_sources(void *kvspace, const RWKernel *kernel) {
    if (kernel->definition.node_offset) {
        uint64_t offset;
        int status = kvspaceResolveOffset(kvspace, ".isa", 4, &kernel->definition, KVSPACE_TEXT_LITERAL, &offset);
        if (status) return status == -ENOENT ? -ESTALE : status;
        const uint8_t *wire = kvspaceXvalueInProcessAddress(kvspace) + offset;
        const uint8_t *type;
        if (kvlangXvalueAttrLangtype(wire, &type) != 11 || memcmp(type, "[]char/utf8", 11)) return -EBADMSG;
        if (((const kvspaceXvalueHead *)wire)->bodylen != sizeof target - 1 ||
            memcmp(wire + KVSPACE_XVALUE_HEAD_LEN, target, sizeof target - 1))
            return -ENOEXEC;
    }
    for (const Source *source = kernel->sources; source; source = source->next) {
        uint64_t offset;
        if (!source->ctime) {
            int status = kvspaceResolveOffset(kvspace, source->name, strlen(source->name),
                                              &source->directory, KVSPACE_TEXT_STRICT, &offset);
            if (status != -ENOENT) return status ? status : -ESTALE;
            continue;
        }
        int status = kvspaceResolveOffset(kvspace, "‥ctime", 8, &source->directory, KVSPACE_TEXT_LITERAL, &offset);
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

static int bind_sources(void *space, RWKernel *kernel, const uint8_t *record, size_t length) {
    kvspace_anchor_t library;
    int status = kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library);
    if (status)
        return status;
    const uint8_t *end = record + length;
    const char *name = kernel->name;
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    size_t package_length = symbol - name;
    const char *region = strstr(symbol, ".region.");
    size_t owner_length = region ? (size_t)(region - name) : strlen(name);
    if (!region) {
        char path[owner_length + 1];
        memcpy(path, name, owner_length);
        path[owner_length] = '/';
        status = kvspaceAnchorOf(space, path, sizeof path, &library, KVSPACE_TEXT_STRICT, &kernel->definition);
        if (status) return status == -ENOENT ? -ESTALE : status;
    }
    while (record < end) {
        if ((size_t)(end - record) <= sizeof(int64_t))
            return -ENOEXEC;
        const uint8_t *function = record + sizeof(int64_t);
        const uint8_t *terminator = memchr(function, 0, end - function);
        if (!terminator || terminator == function)
            return -ENOEXEC;
        size_t size = terminator - function;
        if (!kernel->sources) {
            const char suffix[] = "/.implementation/c";
            if (size == owner_length + sizeof suffix - 1 && !memcmp(function, name, owner_length) &&
                !memcmp(function + owner_length, suffix, sizeof suffix - 1)) {
                if (region || terminator + 1 != end || kernel->write_count != 1)
                    return -ENOEXEC;
            } else if (size + 1 != owner_length || memcmp(function, name, package_length) ||
                       memcmp(function + package_length, symbol + 1, size - package_length)) {
                return -ENOEXEC;
            }
        }
        int64_t timestamp;
        memcpy(&timestamp, record, sizeof timestamp);
        kvspace_anchor_t anchor = library;
        if (timestamp) {
            char directory[size + 1];
            memcpy(directory, function, size);
            directory[size] = '/';
            status = kvspaceAnchorOf(space, directory, size + 1, &library, KVSPACE_TEXT_STRICT, &anchor);
            if (status) return status == -ENOENT ? -ESTALE : status;
        } else if (!kernel->sources) return -ENOEXEC;
        Source *source = malloc(sizeof *source + size + 1);
        if (!source) return -ENOMEM;
        source->ctime = timestamp;
        source->index = kernel->sources ? kernel->sources->index + 1 : 1;
        memcpy(source->name, function, size + 1);
        source->directory = anchor;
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
    kernel->compute = (ComputeEntry)entry;
    kernel->image_end = entry + length;
    kernel->next = page->kernels;
    page->kernels = kernel;
    return 0;
}

static int bind_math(RWKernel *kernel, const uint8_t *wire, uint64_t total) {
#define MATH_BINDING(name, count) { #name, (MathFunction)name },
    static const struct { const char *name; MathFunction function; } bindings[] = {
        RWKERNEL_MATH_FUNCTIONS(MATH_BINDING)
    };
#undef MATH_BINDING
    const uint8_t *names;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, total, MATH_FUNCTIONS, &names, &length))
        return 0;
    const size_t count = sizeof bindings / sizeof bindings[0];
    kernel->math = calloc(count, sizeof *kernel->math);
    if (!kernel->math)
        return -ENOMEM;
    const uint8_t *end = names + length;
    for (size_t slot = 0; names < end; ++slot) {
        const uint8_t *next = memchr(names, 0, end - names);
        if (!next || slot >= count)
            return -ENOEXEC;
        for (size_t i = 0; i < count; ++i)
            if (!strcmp((const char *)names, bindings[i].name))
                kernel->math[slot] = bindings[i].function;
        if (!kernel->math[slot])
            return -ENOEXEC;
        names = next + 1;
    }
    return 0;
}

static int prepare_code(KVLangRuntime *runtime, const char *name, bool load, const RWKernel **result) {
    const char *symbol = strrchr(name, '/');
    symbol = symbol ? symbol + 1 : name;
    if (*name == '/' || *symbol != '_' || !symbol[1] ||
        !strcmp(name, "_return") || !strcmp(name, "_goto") || !strcmp(name, "_branch"))
        return -EINVAL;
    kvspace_anchor_t artifacts;
    int status = kvspaceAnchorOf(runtime->kvspace, prefix, strlen(prefix), NULL, KVSPACE_TEXT_LITERAL, &artifacts);
    if (status)
        return status;
    uint64_t offset;
    status = kvspaceResolveOffset(runtime->kvspace, name, strlen(name), &artifacts, KVSPACE_TEXT_STRICT, &offset);
    if (status)
        return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(runtime->kvspace) + offset;
    const kvspaceXvalueHead *head = (const kvspaceXvalueHead *)wire;
    const uint64_t total = kvspaceXvalueHeadTotalLen(head);
    const size_t code_length = head->bodylen;
    const uint8_t *type, *counts, *sources;
    uint16_t counts_length, sources_length;
    uint16_t type_length = kvlangXvalueAttrLangtype(wire, &type);
    char expected[32];
    int length = snprintf(expected, sizeof expected, "[%zu]uint8", code_length);
    if (!code_length || type_length != length || memcmp(type, expected, type_length) ||
        kvspaceXvalueGetAttr(wire, total, SIGNATURE, &counts, &counts_length) ||
        kvspaceXvalueGetAttr(wire, total, SOURCE_CTIMES, &sources, &sources_length))
        return -EBADMSG;

    int64_t timestamp;
    status = publication(wire, total, &timestamp);
    if (status) return status;
    if (counts_length < 5 || (counts[4] & ~(RWKERNEL_CAN_FAIL | RWKERNEL_BOUND_FRAME | RWKERNEL_RECURSIVE)) || !(counts[2] | counts[3]) ||
        counts_length != 5 + (counts[0] | counts[1] << 8) + (counts[2] | counts[3] << 8))
        return -ENOEXEC;

    size_t name_size = strlen(name) + 1;
    RWKernel *kernel = calloc(1, sizeof *kernel + name_size + counts_length - 5);
    if (!kernel)
        return -ENOMEM;
    kernel->name = strcpy((char *)(kernel + 1), name);
    kernel->artifacts = artifacts;
    kernel->publication = timestamp;
    kernel->read_count = counts[0] | (counts[1] << 8);
    kernel->write_count = counts[2] | (counts[3] << 8);
    kernel->flags = counts[4];
    kernel->signature = memcpy((char *)(kernel + 1) + name_size, counts + 5, counts_length - 5);
    const uint8_t *region;
    uint16_t region_length;
    if (!kvspaceXvalueGetAttr(wire, total, REGION_BINDINGS, &region, &region_length)) {
        if (region_length < 6) {
            release_kernel(kernel);
            return -EBADMSG;
        }
        memcpy(&kernel->recovery, region + 4, sizeof kernel->recovery);
    }
    if (kernel->flags & RWKERNEL_RECURSIVE) {
        const uint8_t *layout;
        uint16_t size;
        if (kvspaceXvalueGetAttr(wire, total, FRAME_LAYOUT, &layout, &size) || size != 2 * sizeof(uint16_t) ||
            kernel->write_count != 1 || !(kernel->flags & RWKERNEL_BOUND_FRAME)) {
            release_kernel(kernel);
            return -ENOEXEC;
        }
        memcpy(&kernel->frame_words, layout, sizeof(uint16_t));
        memcpy(&kernel->depth_input, layout + sizeof(uint16_t), sizeof(uint16_t));
        if (!kernel->frame_words || kernel->depth_input > kernel->read_count ||
            (kernel->depth_input && kernel->signature[kernel->depth_input - 1] != RWKERNEL_INT64)) {
            release_kernel(kernel);
            return -EBADMSG;
        }
    }
    status = bind_sources(runtime->kvspace, kernel, sources, sources_length);
    if (!status)
        status = check_sources(runtime->kvspace, kernel);
    if (!status)
        status = bind_math(kernel, wire, total);
    if (!status && load)
        status = place_code(runtime, kernel, wire + KVSPACE_XVALUE_HEAD_LEN, code_length);
    if (status || !load) {
        release_kernel(kernel);
        return status;
    }
    if (result)
        *result = kernel;
    return 0;
}

static int check_entry(void *space, const RWKernel *kernel) {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, kernel->name, strlen(kernel->name), &kernel->artifacts, KVSPACE_TEXT_STRICT, &offset);
    if (status) return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    int64_t timestamp;
    status = publication(wire, kvspaceXvalueHeadTotalLen((const kvspaceXvalueHead *)wire), &timestamp);
    if (status) return status;
    if (timestamp != kernel->publication) return -ESTALE;
    return check_sources(space, kernel);
}

static int bind_kernel(KVLangRuntime *runtime, const char *name, const RWKernel **result) {
    for (RWKernelPage **page = &runtime->pages; *page; page = &(*page)->next) {
        RWKernel **link = &(*page)->kernels;
        while (*link && strcmp((*link)->name, name))
            link = &(*link)->next;
        RWKernel *kernel = *link;
        if (!kernel)
            continue;
        int status = check_entry(runtime->kvspace, kernel);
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
    int status = prepare_code(runtime, name, true, result);
    if (status != -ENOENT || !result)
        return status;
    for (size_t index = 0; index < sizeof builtins / sizeof builtins[0]; ++index) {
        if (!strcmp(builtins[index].name, name)) {
            *result = &builtins[index];
            return 0;
        }
    }
    return status;
}

static int acquire(KVLangRuntime *runtime) {
    return __atomic_exchange_n(&runtime->active, 1, __ATOMIC_ACQUIRE);
}

static int release(KVLangRuntime *runtime, int status) {
    __atomic_store_n(&runtime->active, 0, __ATOMIC_RELEASE);
    return status;
}

int checkrwkernel(KVLangRuntime *runtime, const char *name) {
    return prepare_code(runtime, name, false, NULL);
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

static bool accepts(uint8_t allowed, uint8_t actual, uint64_t bits) {
    return (allowed & actual) && (actual == RWKERNEL_INT64 || actual == RWKERNEL_FLOAT64 || actual == RWKERNEL_UTF32 ||
                                  actual == RWKERNEL_UTF8 || actual == RWKERNEL_ASCII ||
                                  (actual == RWKERNEL_BOOL && bits <= 1));
}

static int recursion_stack(void *space, const RWKernel *kernel, const kvspace_anchor_t *anchor,
                           uint32_t limit, uint32_t row, int suspend, const uint64_t *inputs, uint64_t **stack) {
    if (!limit) return -EOVERFLOW;
    uint32_t header = RWKERNEL_ARGUMENTS + kernel->read_count;
    for (unsigned index = 0; index < kernel->read_count + kernel->write_count; ++index)
        header += !!(kernel->signature[index] & RWKERNEL_OPTIONAL);
    uint64_t offset;
    int status = kvspaceResolveOffset(space, "", 0, anchor, KVSPACE_TEXT_LITERAL, &offset);
    if (status) return status;
    uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    uint32_t previous = ((kvspaceXvalueHead *)wire)->bodylen / sizeof(uint64_t);
    uint64_t *state = (uint64_t *)(wire + KVSPACE_XVALUE_HEAD_LEN);
    bool resume = previous >= header && state[RWKERNEL_PUBLICATION] == (uint64_t)kernel->publication &&
                  state[RWKERNEL_CALL_ROW] == row;
    uint32_t allocated = previous >= header ? (previous - header) / kernel->frame_words : 0;
    uint32_t capacity = allocated;
    if (resume) {
        if (allocated >= limit || state[RWKERNEL_DEPTH] > allocated ||
            previous != header + allocated * kernel->frame_words) return -EBADMSG;
        if (state[RWKERNEL_DEPTH] == allocated) capacity = limit - 1;
    } else {
        enum { INITIAL_STACK_BYTES = 4096 };
        uint64_t estimate = kernel->depth_input ? inputs[kernel->depth_input - 1]
                                                : INITIAL_STACK_BYTES / (kernel->frame_words * sizeof(uint64_t));
        if (estimate >= limit) capacity = limit - 1;
        else if (estimate >= capacity) capacity = estimate + 1;
        if (capacity < 2) capacity = 2;
        if (capacity >= limit) capacity = limit - 1;
    }
    uint32_t words = header + capacity * kernel->frame_words;
    if (previous != words) {
        size_t preserve = resume ? previous * sizeof(uint64_t) : 0;
        uint64_t *saved = NULL;
        if (preserve) {
            saved = malloc(preserve);
            if (!saved) return -ENOMEM;
            memcpy(saved, state, preserve);
        }
        char type[32];
        snprintf(type, sizeof type, "[%u]uint64", words);
        wire = kvlangXvalueNewAt(space, "", anchor, NULL, words * sizeof(uint64_t), type);
        if (wire && saved) memcpy(wire + KVSPACE_XVALUE_HEAD_LEN, saved, preserve);
        free(saved);
        if (!wire) return -ENOMEM;
        state = (uint64_t *)(wire + KVSPACE_XVALUE_HEAD_LEN);
    }
    if (!resume) state[RWKERNEL_DEPTH] = 0;
    state[RWKERNEL_PUBLICATION] = 0;
    state[RWKERNEL_DEPTH_LIMIT] = limit;
    state[RWKERNEL_SUSPEND] = suspend ? 1 : capacity < limit - 1 ? capacity : 0;
    state[RWKERNEL_CALL_ROW] = row;
    *stack = state;
    return 0;
}

static int run_recursive(KVLangRuntime *runtime, const RWKernel *kernel, const KVLangBindings *bindings,
                         const uint64_t *inputs, uint64_t *outputs, uint8_t *tags, size_t rows, uint64_t *failure) {
    uint64_t identifier = 0;
    kvspace_anchor_t temporary;
    uint32_t limit = RWKERNEL_MAXIMUM_DEPTH, row = 0;
    int suspend = 0, status = 0;
    const kvspace_anchor_t *anchor;
    if (bindings) {
        anchor = bindings->stack;
        limit -= bindings->depth;
        row = bindings->row;
        suspend = bindings->suspend;
    } else {
        char owner[strlen(kernel->name) + 1];
        strcpy(owner, kernel->name);
        char *leaf = strrchr(owner, '/');
        leaf = leaf ? leaf + 1 : owner;
        memmove(leaf, leaf + 1, strlen(leaf));
        status = createvthread(runtime, owner, inputs, kernel->read_count, 1, &identifier);
        if (status) return status;
        char path[96];
        int length = snprintf(path, sizeof path, "/vthread/@uint64:%llu/@uint32:1/", (unsigned long long)identifier);
        status = kvspaceAnchorOf(runtime->kvspace, path, length, NULL, KVSPACE_TEXT_STRICT, &temporary);
        anchor = &temporary;
    }
    uint64_t *stack;
    if (!status) status = recursion_stack(runtime->kvspace, kernel, anchor, limit, row, suspend, inputs, &stack);
    for (size_t i = 0; i < rows && !status; ++i) {
        do {
            stack[RWKERNEL_FAILURE] = 0;
            status = kernel->compute(inputs + i * kernel->read_count, outputs + i, tags, kernel->math, stack,
                                     bindings ? bindings->trace : NULL, kernel->image_end);
            *failure = stack[RWKERNEL_FAILURE];
            if (status != RWKERNEL_SUSPENDED) break;
            stack[RWKERNEL_PUBLICATION] = kernel->publication;
            if (suspend) break;
            status = recursion_stack(runtime->kvspace, kernel, anchor, limit, row, suspend, inputs, &stack);
        } while (!status);
    }
    if (!bindings) {
        int cleanup = destroyvthread(runtime, identifier);
        if (!status) status = cleanup;
    }
    return status;
}

static int launch(KVLangRuntime *runtime, const char *name,
                  const uint64_t *reads, uint16_t read_count,
                  uint64_t *writes, uint16_t write_count, size_t rows, uint8_t *types,
                  const KVLangBindings *bindings) {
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
    if (kernel->digest) {
        status = bindings && bindings->implementation
                   ? match_implementation(bindings->implementation, kernel->digest)
                   : check_implementation(runtime->kvspace, name, kernel->digest, true);
        if (status) return release(runtime, status);
    }
    if (kernel->read_count != read_count || kernel->write_count != write_count ||
        (bindings && kernel->recovery != bindings->recovery))
        return release(runtime, -EINVAL);
    bool report = kernel->flags & RWKERNEL_BOUND_FRAME;
    for (int index = 0; index < read_count; ++index) {
        uint8_t allowed = kernel->signature[index];
        if (report && (allowed & RWKERNEL_OPTIONAL)) {
            if (types && types[index] == RWKERNEL_UNBOUND) continue;
            allowed &= ~RWKERNEL_OPTIONAL;
        }
        if (rwkernel_read_view(allowed)) {
            if (!types || !bindings || !bindings->frame || allowed != types[index] || !reads[index])
                return release(runtime, -EINVAL);
        } else if (types) {
            if (allowed == RWKERNEL_ISNULLPTR) allowed = RWKERNEL_BOOL;
            if (!accepts(allowed, types[index], reads[index]))
                return release(runtime, -EINVAL);
        }
    }
    for (int index = 0; index < write_count; ++index) {
        uint8_t output = kernel->signature[read_count + index];
        uint8_t binding = output & ~RWKERNEL_OPTIONAL;
        if (binding == RWKERNEL_INPLACE_ARRAY || binding == RWKERNEL_WRITE_ARRAY ||
            binding == RWKERNEL_WRITE_TEXT || rwkernel_group_binding(binding)) {
            if (!types || !bindings || !bindings->frame) return release(runtime, -EINVAL);
            uint8_t *tag = types + read_count + index;
            if (rwkernel_group_binding(binding)) {
                if (bindings->bind) return release(runtime, -EINVAL);
                if ((output & RWKERNEL_OPTIONAL) && *tag == RWKERNEL_UNBOUND) continue;
                if (*tag != binding || !writes[index]) return release(runtime, -EINVAL);
            } else if (bindings->bind) {
                status = bindings->bind(bindings->frame, index + 1, output, tag, writes + index);
                if (status) return release(runtime, status);
            } else if (!writes[index]) {
                if (*tag != RWKERNEL_UNINITIALIZED && !(*tag == RWKERNEL_UNBOUND && (output & RWKERNEL_OPTIONAL)))
                    return release(runtime, -EINVAL);
            } else if (*tag != output) {
                return release(runtime, -EINVAL);
            }
            continue;
        }
        if (!report || !types || (bindings && !bindings->bind)) continue;
        uint8_t *tag = types + read_count + index;
        if (!bindings && (output & RWKERNEL_OPTIONAL) && *tag == RWKERNEL_UNBOUND) continue;
        *tag = 0;
        if (bindings && bindings->bind && (output & (RWKERNEL_INPLACE_SCALAR | RWKERNEL_OPTIONAL))) {
            status = bindings->bind(bindings->frame, index + 1, output, tag, writes + index);
            if (status) return release(runtime, status);
        }
    }
    if (kernel->dispatch) {
        if (!types)
            return release(runtime, -EINVAL);
        if (kernel->dispatch == entry_div && types[0] == RWKERNEL_INT64 && types[1] == RWKERNEL_INT64 && !reads[1])
            return release(runtime, -EDOM);
        RWKernelArgument result = kernel->dispatch(reads, types);
        if (!accepts(kernel->signature[read_count], result.type, result.bits))
            return release(runtime, -EINVAL);
        types[read_count] = result.type;
        writes[0] = result.bits;
        return release(runtime, 0);
    }
    Entry entry = kernel->entry;
    if (entry == entry_mod)
        for (size_t row = 0; row < rows; ++row)
            if (!reads[row * read_count + 1])
                return release(runtime, -EDOM);
    const uint64_t *input = read_count ? reads : writes;
    size_t size = rows * write_count * sizeof(uint64_t);
    uint8_t ignored[!types && report ? (size_t)read_count + write_count : 1];
    uint8_t *tags = !types && report ? ignored : types;
    if (tags == ignored)
        memset(ignored, 0, sizeof ignored);
    uint64_t *results = rows > 1 && (kernel->flags & RWKERNEL_CAN_FAIL) ? malloc(size) : writes;
    if (!results)
        return release(runtime, -ENOMEM);
    if (results != writes && report)
        memcpy(results, writes, size);
    uint64_t failure = 0;
    if (kernel->frame_words)
        status = run_recursive(runtime, kernel, bindings, input, results, tags, rows, &failure);
    for (size_t row = 0; !kernel->frame_words && row < rows && !status; ++row) {
        const uint64_t *arguments = input + row * read_count;
        uint64_t *output = results + row * write_count;
        status = kernel->compute ? kernel->compute(arguments, output, tags, kernel->math, &failure,
                                                   bindings ? bindings->trace : NULL, kernel->image_end)
                                 : entry(arguments, output);
    }
    if (failure && status != -ENOEXEC && bindings && bindings->failure) {
        const Source *source = kernel->sources;
        while (source && source->index != failure >> 32) source = source->next;
        if (!source) status = -EBADMSG;
        else *bindings->failure = (KVLangFailure){source->name, (int32_t)failure};
    }
    if (results != writes) {
        if (!status)
            memcpy(writes, results, size);
        free(results);
    }
    if (types && !status && !report) {
        for (size_t i = read_count; i < (size_t)read_count + write_count; ++i) {
            uint8_t type = kernel->signature[i];
            if (!(type & (type - 1)))
                types[i] = type;
        }
    }
    return release(runtime, status);
}

int launchrwkernelbound(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types,
                        const KVLangBindings *bindings) {
    if (!types)
        return -EINVAL;
    return launch(runtime, name, reads, read_count, writes, write_count, 1, types, bindings);
}

int launchrwkerneltyped(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, uint8_t *types) {
    return launchrwkernelbound(runtime, name, reads, read_count, writes, write_count, types, NULL);
}

int launchrwkernelbatch(KVLangRuntime *runtime, const char *name,
                        const uint64_t *reads, uint16_t read_count,
                        uint64_t *writes, uint16_t write_count, size_t rows) {
    return launch(runtime, name, reads, read_count, writes, write_count, rows, NULL, NULL);
}

int launchrwkernel(KVLangRuntime *runtime, const char *name,
                   const uint64_t *reads, uint16_t read_count,
                   uint64_t *writes, uint16_t write_count) {
    return launchrwkernelbatch(runtime, name, reads, read_count, writes, write_count, 1);
}
