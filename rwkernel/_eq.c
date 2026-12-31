// def _eq(R int64|bool|float64 #left, R int64|bool|float64 #right) -> (W bool #result)
#include "rwkernel_argument.h"

uint64_t rwkernel_eq(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return 0;
    if (left.type == RWKERNEL_FLOAT64)
        return rwkernel_number(left) == rwkernel_number(right);
    return (int64_t)left.bits == (int64_t)right.bits;
}
