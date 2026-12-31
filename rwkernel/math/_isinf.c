// def math/_isinf(R int64|float64 #value) -> (W bool #result)
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isinf(RWKernelArgument value) {
    return !!isinf(rwkernel_number(value));
}
