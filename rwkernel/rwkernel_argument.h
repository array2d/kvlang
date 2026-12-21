#pragma once

#include <stdint.h>

enum { RWKERNEL_INT64 = 1, RWKERNEL_BOOL = 2, RWKERNEL_FLOAT64 = 4, RWKERNEL_STRING = 8, RWKERNEL_READ_ARRAY = 16, RWKERNEL_INPLACE_ARRAY = 32 };

typedef struct {
    uint64_t bits;
    uint8_t type;
} RWKernelArgument;

static inline double rwkernel_number(RWKernelArgument value) {
    union { uint64_t bits; double number; } scalar = {.bits = value.bits};
    return value.type == RWKERNEL_INT64 ? (double)(int64_t)value.bits : scalar.number;
}
