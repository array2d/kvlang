// def _neg(int64|float64 #value) -> (int64|float64 #result) on cpu
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_neg(RWKernelArgument value) {
    value.bits = value.type == RWKERNEL_INT64 ? 0 - value.bits : value.bits ^ (UINT64_C(1) << 63);
    return value;
}
