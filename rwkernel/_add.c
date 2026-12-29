// def _add(int64|float64 #left, int64|float64 #right) -> (int64|float64 #result) on cpu
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_add(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return (RWKernelArgument){0};
    if (left.type == RWKERNEL_INT64)
        return (RWKernelArgument){left.bits + right.bits, RWKERNEL_INT64};
    return rwkernel_float_result(rwkernel_number(left) + rwkernel_number(right));
}
