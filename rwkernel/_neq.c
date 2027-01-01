// def _neq(R int64|bool|float32|float64 #left, R int64|bool|float32|float64 #right) -> (W bool #result)
#include "rwkernel_argument.h"

uint64_t rwkernel_neq(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return UINT64_MAX;
    if (left.type == RWKERNEL_FLOAT32)
        return rwkernel_float32(left.bits) != rwkernel_float32(right.bits);
    if (left.type == RWKERNEL_FLOAT64)
        return rwkernel_number(left) != rwkernel_number(right);
    return (int64_t)left.bits != (int64_t)right.bits;
}
