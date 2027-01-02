#pragma once

#include "kvlang_runtime.h"
#include "rwkernel_argument.h"
#include <kvspace/kvspace.h>
#include <stdbool.h>

typedef struct RWKernelPage RWKernelPage;
typedef struct RWKernelTarget RWKernelTarget;

typedef int (*Entry)(const uint64_t *, uint64_t *);

typedef void (*MathFunction)(void);
typedef int (*ComputeEntry)(const uint64_t *, uint64_t *, uint8_t *, const MathFunction *, uint64_t *, struct KVLangTrace *, const uint8_t *);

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
    bool pointer_parameters;
    Entry entry;
    ComputeEntry compute;
    const uint8_t *image_end;
    uint16_t frame_words, depth_input, recovery;
    MathFunction *math;
    const uint8_t *signature;
    const uint8_t *exact_inputs;
    KVLangSlice region_bindings;
    KVLangSlice type_parents;
    const char *digest;
    RWKernelArgument (*dispatch)(const uint64_t *, const uint8_t *);
    struct RWKernel *next;
    Source *sources;
    kvspace_anchor_t library;
    kvspace_anchor_t definition;
    kvspace_anchor_t parameters;
    RWKernelPage *page;
    int64_t publication;
} RWKernel;

struct RWKernelPage {
    const RWKernelTarget *target;
    RWKernel *kernels;
    RWKernelPage *next;
};

struct RWKernelTarget {
    const char *architecture;
    const char *path;
    const char *language;
    int (*prepare)(KVLangRuntime *, RWKernel *, const RWKernelTarget *, const uint8_t *, uint64_t, bool);
    int (*execute)(KVLangRuntime *, const RWKernel *, const uint64_t *, uint64_t *, size_t, uint8_t *, const KVLangBindings *);
    int (*unload)(RWKernelPage *);
};

typedef struct {
    uint8_t binding;
    uint8_t element_width;
    bool variable_length;
} RWKernelParameter;

typedef struct {
    const char *name;
    const char *owner;
    const char *path;
    const kvspace_anchor_t *library;
} RWKernelRequest;

extern const RWKernelTarget rwkernel_native;
const RWKernelTarget *rwkernel_cuda_target(void);
#ifdef KVLANG_CUDA
int rwkernel_cuda_allocate(KVLangRuntime *runtime, KVLangSlice path, const char *type, size_t bytes);
#endif
const RWKernel *rwkernel_builtin(const char *name);
int rwkernel_execute_builtin(const RWKernel *kernel, const uint64_t *reads, uint64_t *writes, size_t rows, uint8_t *types);
int rwkernel_acquire(KVLangRuntime *runtime, RWKernelRequest request, const RWKernel **result);
int rwkernel_release(KVLangRuntime *runtime, int status);
int rwkernel_dispatch(KVLangRuntime *runtime, const RWKernel *kernel, const uint64_t *reads,
                      uint64_t *writes, size_t rows, uint8_t *types, const KVLangBindings *bindings);
int rwkernel_release_page(RWKernelPage **link);
int rwkernel_parameters(void *space, const RWKernel *kernel, RWKernelParameter *parameters);
bool rwkernel_tail_call(KVLangRuntime *runtime, RWKernelRequest request, uint32_t row);

static inline bool rwkernel_accepts(uint8_t allowed, uint8_t actual, uint64_t bits) {
    if (actual == RWKERNEL_XVALUE) return allowed == RWKERNEL_XVALUE && bits;
    return (allowed == RWKERNEL_XVALUE || (allowed & actual)) &&
           (actual == RWKERNEL_INT64 || actual == RWKERNEL_FLOAT64 || actual == RWKERNEL_UTF32 ||
            actual == RWKERNEL_UTF8 || actual == RWKERNEL_ASCII ||
            (actual == RWKERNEL_FLOAT32 && bits <= UINT32_MAX) || (actual == RWKERNEL_BOOL && bits <= 1));
}

static inline bool rwkernel_array_parameter(uint8_t type) {
    return type == RWKERNEL_READ_ARRAY || type == RWKERNEL_WRITE_ARRAY || type == RWKERNEL_INPLACE_ARRAY;
}
