// def math/_isfinite(R int64|float64 #value) -> (W bool #result)
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isfinite(RWKernelArgument value) {
    return !!isfinite(rwkernel_number(value));
}
