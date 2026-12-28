#define _DEFAULT_SOURCE
#include "launch.h"
#include "rwkernel_slot.h"

#include <math.h>
#include <sys/mman.h>
#include <unistd.h>

typedef union { uint64_t bits; double number; } Scalar;

#include "rwkernel_entries.h"

typedef struct {
    RWKernelPage page;
    uint8_t *bytes;
    size_t used, capacity;
} NativePage;

const RWKernel *rwkernel_builtin(const char *name) {
    for (size_t index = 0; index < sizeof builtins / sizeof builtins[0]; ++index)
        if (!strcmp(builtins[index].name, name)) return &builtins[index];
    return NULL;
}

static int unload_native(RWKernelPage *image) {
    NativePage *page = (NativePage *)image;
    return munmap(page->bytes, page->capacity) ? -errno : 0;
}

static int place_code(KVLangRuntime *runtime, RWKernel *kernel, const uint8_t *code, size_t length) {
    RWKernelPage **link = &runtime->pages;
    while (*link) {
        NativePage *candidate = (NativePage *)*link;
        if ((*link)->target == &rwkernel_native && candidate->capacity - candidate->used >= length) break;
        link = &(*link)->next;
    }
    NativePage *page = (NativePage *)*link;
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
        page->page.target = &rwkernel_native;
        *link = &page->page;
    } else if (mprotect(page->bytes, page->capacity, PROT_READ | PROT_WRITE)) {
        return -errno;
    }
    uint8_t *entry = page->bytes + page->used;
    memcpy(entry, code, length);
    __builtin___clear_cache((char *)entry, (char *)entry + length);
    if (mprotect(page->bytes, page->capacity, PROT_READ | PROT_EXEC)) {
        int status = -errno;
        rwkernel_release_page(link);
        return status;
    }
    page->used += (length + 15) & ~(size_t)15;
    kernel->compute = (ComputeEntry)entry;
    kernel->image_end = entry + length;
    kernel->page = &page->page;
    kernel->next = page->page.kernels;
    page->page.kernels = kernel;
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
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_MATH_FUNCTIONS, &names, &length))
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

static int prepare_native(KVLangRuntime *runtime, RWKernel *kernel, const RWKernelTarget *target,
                          const uint8_t *wire, uint64_t total, bool load) {
    (void)target;
    const uint8_t *region;
    uint16_t region_length;
    if (!kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_CUDA_LAUNCH, &region, &region_length)) return -ENOEXEC;
    if (!kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_REGION_BINDINGS, &region, &region_length)) {
        if (region_length < 6) {
            return -EBADMSG;
        }
        memcpy(&kernel->recovery, region + 4, sizeof kernel->recovery);
    }
    if (kernel->flags & RWKERNEL_RECURSIVE) {
        const uint8_t *layout;
        uint16_t size;
        if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_FRAME_LAYOUT, &layout, &size) || size != 2 * sizeof(uint16_t) ||
            kernel->write_count != 1 || !(kernel->flags & RWKERNEL_BOUND_FRAME)) {
            return -ENOEXEC;
        }
        memcpy(&kernel->frame_words, layout, sizeof(uint16_t));
        memcpy(&kernel->depth_input, layout + sizeof(uint16_t), sizeof(uint16_t));
        if (!kernel->frame_words || kernel->depth_input > kernel->read_count ||
            (kernel->depth_input && kernel->signature[kernel->depth_input - 1] != RWKERNEL_INT64)) {
            return -EBADMSG;
        }
    }
    int status = bind_math(kernel, wire, total);
    if (status || !load) return status;
    return place_code(runtime, kernel, wire + KVSPACE_XVALUE_HEAD_LEN, ((const kvspaceXvalueHead *)wire)->bodylen);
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

static int execute_native(KVLangRuntime *runtime, const RWKernel *kernel, const uint64_t *reads, uint64_t *writes,
                          size_t rows, uint8_t *types, const KVLangBindings *bindings) {
    const uint16_t read_count = kernel->read_count, write_count = kernel->write_count;
    const bool report = kernel->flags & RWKERNEL_BOUND_FRAME;
    int status = 0;
    if (kernel->dispatch) {
        if (!types)
            return -EINVAL;
        if (kernel->dispatch == entry_div && types[0] == RWKERNEL_INT64 && types[1] == RWKERNEL_INT64 && !reads[1])
            return -EDOM;
        RWKernelArgument result = kernel->dispatch(reads, types);
        if (!rwkernel_accepts(kernel->signature[read_count], result.type, result.bits))
            return -EINVAL;
        types[read_count] = result.type;
        writes[0] = result.bits;
        return 0;
    }
    Entry entry = kernel->entry;
    if (entry == entry_mod)
        for (size_t row = 0; row < rows; ++row)
            if (!reads[row * read_count + 1])
                return -EDOM;
    const uint64_t *input = read_count ? reads : writes;
    size_t size = rows * write_count * sizeof(uint64_t);
    uint8_t ignored[!types && report ? (size_t)read_count + write_count : 1];
    uint8_t *tags = !types && report ? ignored : types;
    if (tags == ignored)
        memset(ignored, 0, sizeof ignored);
    uint64_t *results = rows > 1 && (kernel->flags & RWKERNEL_CAN_FAIL) ? malloc(size) : writes;
    if (!results)
        return -ENOMEM;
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
    return status;
}

const RWKernelTarget rwkernel_native = {
    .architecture = RWKERNEL_CPU_ARCHITECTURE,
    .path = RWKERNEL_CPU_PATH,
    .implementation = "/.implementation/c",
    .prepare = prepare_native,
    .execute = execute_native,
    .unload = unload_native,
};
