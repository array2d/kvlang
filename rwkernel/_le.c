// def _le(R int64|float64 #left, R int64|float64 #right) -> (W bool #result)
#include "rwkernel_argument.h"

uint64_t rwkernel_le(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return UINT64_MAX;
    if (left.type == RWKERNEL_FLOAT64)
        return rwkernel_number(left) <= rwkernel_number(right);
    return (int64_t)left.bits <= (int64_t)right.bits;
}
