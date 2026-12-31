// def _neg(R int64|float64 #value) -> (W int64|float64 #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_neg(RWKernelArgument value) {
    value.bits = value.type == RWKERNEL_INT64 ? 0 - value.bits : value.bits ^ (UINT64_C(1) << 63);
    return value;
}
