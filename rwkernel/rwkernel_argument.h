#pragma once

#include <stdint.h>

#if defined(__aarch64__)
#define RWKERNEL_CPU_ARCHITECTURE "cpu/arm/aarch64"
#define RWKERNEL_CPU_PATH "cpu/aarch64"
#elif defined(__x86_64__)
#define RWKERNEL_CPU_ARCHITECTURE "cpu/x86/x86_64"
#define RWKERNEL_CPU_PATH "cpu/x86_64"
#endif

#define RWKERNEL_MATH_FUNCTIONS(apply) \
    apply(acos, 1) apply(asin, 1) apply(atan, 1) apply(atan2, 2) apply(ceil, 1) \
    apply(cos, 1) apply(cosh, 1) apply(exp, 1) apply(floor, 1) apply(hypot, 2) \
    apply(log, 1) apply(log10, 1) apply(log2, 1) apply(pow, 2) apply(round, 1) \
    apply(sin, 1) apply(sinh, 1) apply(tan, 1) apply(tanh, 1) apply(trunc, 1)

enum {
    RWKERNEL_ATTRIBUTE_ARCHITECTURE = 3,
    RWKERNEL_ATTRIBUTE_SIGNATURE,
    RWKERNEL_ATTRIBUTE_SOURCE_CTIMES,
    RWKERNEL_ATTRIBUTE_TAIL_CALLS,
    RWKERNEL_ATTRIBUTE_REGION_BINDINGS,
    RWKERNEL_ATTRIBUTE_MATH_FUNCTIONS,
    RWKERNEL_ATTRIBUTE_PUBLICATION,
    RWKERNEL_ATTRIBUTE_FRAME_LAYOUT,
    RWKERNEL_ATTRIBUTE_SOURCE_DIGEST,
    RWKERNEL_ATTRIBUTE_COMPILATION_DIGEST = 13,
    RWKERNEL_ATTRIBUTE_CUDA_LAUNCH,
    RWKERNEL_ATTRIBUTE_TYPE_PARENTS,
    RWKERNEL_ATTRIBUTE_EXACT_INPUTS,
};
enum { RWKERNEL_DIGEST_LENGTH = 32 };
enum { RWKERNEL_CAN_FAIL = 1, RWKERNEL_RECURSIVE = 4, RWKERNEL_BOUND_FRAME = 8 };
enum { RWKERNEL_FAILURE, RWKERNEL_PUBLICATION, RWKERNEL_DEPTH_LIMIT, RWKERNEL_DEPTH, RWKERNEL_SUSPEND, RWKERNEL_CALL_ROW, RWKERNEL_ARGUMENTS };
enum { RWKERNEL_SUSPENDED = 4, RWKERNEL_MAXIMUM_DEPTH = 256 };
enum { RWKERNEL_OPTIONAL = 16, RWKERNEL_INPLACE_SCALAR = 32 };
enum { RWKERNEL_INT64 = 1, RWKERNEL_BOOL = 2, RWKERNEL_FLOAT64 = 4, RWKERNEL_FLOAT32 = 8,
       RWKERNEL_UTF32 = 16,
       RWKERNEL_INPLACE_ARRAY = 32, RWKERNEL_UTF8 = 64, RWKERNEL_ASCII = 128,
       RWKERNEL_INTEGER_MAP = 224, RWKERNEL_POSITION_MAP = 225, RWKERNEL_UTF32_VIEW = 226, RWKERNEL_WRITE_ARRAY = 227,
       RWKERNEL_ISNULLPTR = 228, RWKERNEL_READ_ARRAY = 229, RWKERNEL_STRUCTURE_VIEW = 230,
       RWKERNEL_WRITE_TEXT = 231, RWKERNEL_BODY_LENGTH = 232, RWKERNEL_PACKED_BITS = 233, RWKERNEL_XVALUE = 234 };

static inline unsigned rwkernel_scalar_bytes(uint8_t type) {
    switch (type) {
    case RWKERNEL_BOOL: return 1;
    case RWKERNEL_FLOAT32: return 4;
    case RWKERNEL_INT64:
    case RWKERNEL_FLOAT64: return 8;
    default: return 0;
    }
}

static inline int rwkernel_map_binding(uint8_t type) {
    return type == RWKERNEL_INTEGER_MAP || type == RWKERNEL_POSITION_MAP;
}
static inline int rwkernel_group_binding(uint8_t type) {
    return rwkernel_map_binding(type) || type == RWKERNEL_STRUCTURE_VIEW;
}
static inline int rwkernel_measurement(uint8_t type) {
    return type == RWKERNEL_BODY_LENGTH || type == RWKERNEL_PACKED_BITS;
}
static inline int rwkernel_read_view(uint8_t type) {
    return rwkernel_group_binding(type) || type == RWKERNEL_UTF32_VIEW ||
           type == RWKERNEL_READ_ARRAY || rwkernel_measurement(type);
}
enum { RWKERNEL_UNINITIALIZED = 254, RWKERNEL_UNBOUND = 255 };

typedef struct {
    uint64_t bits;
    uint8_t type;
} RWKernelArgument;

static inline float rwkernel_float32(uint64_t bits) {
    union { uint32_t bits; float number; } scalar = {.bits = (uint32_t)bits};
    return scalar.number;
}

static inline RWKernelArgument rwkernel_float32_result(float value) {
    union { uint32_t bits; float number; } scalar = {.number = value};
    return (RWKernelArgument){scalar.bits, RWKERNEL_FLOAT32};
}

static inline RWKernelArgument rwkernel_float_result(double value) {
    union { uint64_t bits; double number; } scalar = {.number = value};
    return (RWKernelArgument){scalar.bits, RWKERNEL_FLOAT64};
}

static inline double rwkernel_number(RWKernelArgument value) {
    union { uint64_t bits; double number; } scalar = {.bits = value.bits};
    return value.type == RWKERNEL_INT64 ? (double)(int64_t)value.bits : scalar.number;
}
