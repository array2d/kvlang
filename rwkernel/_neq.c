// def _neq(int64|bool|float64 #left, int64|bool|float64 #right) -> (bool #result) on cpu
#include "rwkernel_argument.h"

uint64_t rwkernel_neq(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return 1;
    if (left.type == RWKERNEL_FLOAT64)
        return rwkernel_number(left) != rwkernel_number(right);
    return (int64_t)left.bits != (int64_t)right.bits;
}
