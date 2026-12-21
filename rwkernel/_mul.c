// def rwkernel _mul(int64|float64 #left, int64|float64 #right) -> (int64|float64 #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_mul(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return (RWKernelArgument){0};
    if (left.type == RWKERNEL_INT64)
        return (RWKernelArgument){left.bits * right.bits, RWKERNEL_INT64};
    union { uint64_t bits; double number; } first = {.bits = left.bits}, second = {.bits = right.bits};
    first.number *= second.number;
    return (RWKernelArgument){first.bits, RWKERNEL_FLOAT64};
}
