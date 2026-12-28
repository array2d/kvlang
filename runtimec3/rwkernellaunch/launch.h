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
    kvspace_anchor_t definition;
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
    const char *implementation;
    int (*prepare)(KVLangRuntime *, RWKernel *, const RWKernelTarget *, const uint8_t *, uint64_t, bool);
    int (*execute)(KVLangRuntime *, const RWKernel *, const uint64_t *, uint64_t *, size_t, uint8_t *, const KVLangBindings *);
    int (*unload)(RWKernelPage *);
};

typedef struct {
    kvspace_anchor_t definition;
    const RWKernelTarget *target;
    const uint8_t *wire;
} RWKernelImage;

extern const RWKernelTarget rwkernel_native;
const RWKernelTarget *rwkernel_cuda_target(void);
const RWKernel *rwkernel_builtin(const char *name);
int rwkernel_release_page(RWKernelPage **link);
int rwkernel_check_scalar_parameters(void *space, const RWKernel *kernel);
int rwkernel_image(void *space, const kvspace_anchor_t *library, const char *name, RWKernelImage *image);

static inline bool rwkernel_accepts(uint8_t allowed, uint8_t actual, uint64_t bits) {
    return (allowed & actual) && (actual == RWKERNEL_INT64 || actual == RWKERNEL_FLOAT64 || actual == RWKERNEL_UTF32 ||
                                  actual == RWKERNEL_UTF8 || actual == RWKERNEL_ASCII ||
                                  (actual == RWKERNEL_BOOL && bits <= 1));
}
