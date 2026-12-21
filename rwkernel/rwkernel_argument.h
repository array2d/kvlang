#pragma once

#include <stdint.h>

enum { RWKERNEL_INT64 = 1, RWKERNEL_BOOL = 2, RWKERNEL_FLOAT64 = 4, RWKERNEL_STRING = 8, RWKERNEL_READ_ARRAY = 16, RWKERNEL_INPLACE_ARRAY = 32 };

typedef struct {
    uint64_t bits;
    uint8_t type;
} RWKernelArgument;
