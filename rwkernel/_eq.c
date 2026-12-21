// def rwkernel _eq(int64|bool #left, int64|bool #right) -> (bool #result)
#include "rwkernel_argument.h"

uint64_t rwkernel_eq(RWKernelArgument left, RWKernelArgument right) {
    return left.type == right.type && left.bits == right.bits;
}
