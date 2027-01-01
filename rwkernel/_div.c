// def _div(R int64|float32|float64 #left, R int64|float32|float64 #right) -> (W int64|float32|float64 #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_div(RWKernelArgument left, RWKernelArgument right) {
    if (left.type != right.type)
        return (RWKernelArgument){0};
    if (left.type == RWKERNEL_INT64)
        return (RWKernelArgument){right.bits == UINT64_MAX ? 0 - left.bits : (uint64_t)((int64_t)left.bits / (int64_t)right.bits), RWKERNEL_INT64};
    if (left.type == RWKERNEL_FLOAT32)
        return rwkernel_float32_result(rwkernel_float32(left.bits) / rwkernel_float32(right.bits));
    return rwkernel_float_result(rwkernel_number(left) / rwkernel_number(right));
}
